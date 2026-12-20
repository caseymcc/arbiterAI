#include "arbiterAI/slotEngine.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/llamaSpeculative.h"
#include "llamaSlotEngineTestAccess.h"

#include <gtest/gtest.h>
#include <llama.h>
#include <ggml-backend.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>

namespace arbiterAI
{

// One invocation is one locked measurement job. No performance threshold in CI.
class ColdPrefillBenchmarkTest : public ::testing::Test {
protected:
    using Clock=std::chrono::steady_clock;
    std::unique_ptr<llama_model, decltype(&llama_model_free)> m_model{nullptr, llama_model_free};
    std::unique_ptr<SlotEngine> m_engine;
    std::timed_mutex m_inference;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    Clock::time_point m_epoch=Clock::now();
    int m_coldCells=120000;
    int m_generatorCells=4096;
    int m_burst=128;
    int m_layers=99;
    int m_yield=50;
    int m_trial=1;
    bool m_baseline=false;
    bool m_traceTiming=false;
    struct TimedStep {
        double start;
        double cpu;
        double debt;
        int remaining;
        int attempted;
        int generators;
        double firstDelivery=-1;
        double lastDelivery=-1;
        double firstDeliveryCpu=-1;
        double lastDeliveryCpu=-1;
        double deliveryDebt=0;
    };
    std::vector<TimedStep> m_timedSteps;

    static double cpuNow() { return 1000.0*std::clock()/CLOCKS_PER_SEC; }

    struct Stream {
        std::vector<int32_t> prompt;
        std::unique_ptr<LlamaSampler> sampler;
        std::shared_ptr<SlotJob> job;
        std::vector<double> delivery;
        std::vector<int32_t> output;
        double submitted=-1;
        double started=-1;
        double finished=-1;
        bool retire=false;
        ErrorCode result=ErrorCode::Success;
    };

    // Jobs' callbacks reference these; the engine must stop before they die.
    std::array<Stream, 6> m_streams;
    double m_entry=-1;

    void TearDown() override { m_engine.reset(); }

    double now() const
    {
        return std::chrono::duration<double, std::milli>(Clock::now()-m_epoch).count();
    }

    void setting(const char *name, int &value, int minimum, int maximum)
    {
        const char *text=std::getenv(name);
        if(!text)
            return;
        const char *end=text+std::char_traits<char>::length(text);
        const auto parsed=std::from_chars(text, end, value);
        ASSERT_EQ(parsed.ec, std::errc())<<name;
        ASSERT_EQ(parsed.ptr, end)<<name;
        ASSERT_GE(value, minimum)<<name;
        ASSERT_LE(value, maximum)<<name;
    }

    bool waitFor(const std::function<bool()> &condition)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_cv.wait_for(lock, std::chrono::minutes(30), condition);
    }

    std::vector<int32_t> prompt(int cells, int stream)
    {
        std::string text="User: Read the station notes, then write a very long story about the river.\n";
        for(int i=0; i<cells; ++i)
            text+="Station "+std::to_string(stream)+" note "+std::to_string(i)
                +": silver clouds drifted over the quiet river today.\n";
        std::vector<int32_t> tokens(text.size()+16);
        const int count=llama_tokenize(llama_model_get_vocab(m_model.get()), text.data(),
            static_cast<int>(text.size()), tokens.data(), static_cast<int>(tokens.size()), true, true);
        EXPECT_GE(count, cells);
        if(count<cells)
            return {};
        tokens.resize(cells);
        return tokens;
    }

    void prepare(Stream &stream, int cells, int id, int count,
        const std::vector<int32_t> *tokens=nullptr)
    {
        stream.prompt=tokens?*tokens:prompt(cells, id);
        CompletionRequest sampling;
        sampling.temperature=0.0;
        sampling.seed=1234;
        sampling.ignore_eos=true;
        stream.sampler=std::make_unique<LlamaSampler>(m_model.get(), sampling, RuntimeOptions());
        ASSERT_TRUE(stream.sampler->valid())<<stream.sampler->error();
        for(int32_t token:stream.prompt)
            stream.sampler->accept(token, false);
        stream.job=std::make_shared<SlotJob>();
        stream.job->jobId=id+1;
        stream.job->priority=0;
        stream.job->promptTokens=&stream.prompt;
        stream.job->sampler=stream.sampler.get();
        stream.job->cachePrompt=false;
        stream.job->maxTokens=count;
        stream.job->onStart=[this, &stream]()
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            stream.started=now();
            m_cv.notify_all();
        };
        stream.job->onToken=[this, &stream, count](int32_t token)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            stream.delivery.push_back(now());
            if(m_traceTiming&&!m_timedSteps.empty())
            {
                TimedStep &step=m_timedSteps.back();
                step.lastDelivery=stream.delivery.back();
                step.lastDeliveryCpu=cpuNow();
                if(step.firstDelivery<0)
                {
                    step.firstDelivery=step.lastDelivery;
                    step.firstDeliveryCpu=step.lastDeliveryCpu;
                    step.deliveryDebt=SlotEngineTestAccess::yieldDebt(*m_engine);
                }
            }
            stream.output.push_back(token);
            m_cv.notify_all();
            return stream.retire||stream.delivery.size()>=static_cast<size_t>(count);
        };
        stream.job->onFinish=[this, &stream](ErrorCode result)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            stream.finished=now();
            stream.result=result;
            m_cv.notify_all();
        };
    }

    void submit(Stream &stream)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            stream.submitted=now();
        }
        ASSERT_EQ(m_engine->submit(stream.job), ErrorCode::Success);
    }

    static double percentile(std::vector<double> values, double fraction)
    {
        if(values.empty())
            return 0;
        std::sort(values.begin(), values.end());
        return values[static_cast<size_t>(std::ceil(fraction*values.size()))-1];
    }

    nlohmann::json describe(const Stream &stream)
    {
        return {{"submitted_ms", stream.submitted}, {"started_ms", stream.started},
            {"finished_ms", stream.finished}, {"delivery_ms", stream.delivery},
            {"output_tokens", stream.output}, {"prompt_cells", stream.job->promptCells},
            {"cache_prompt", stream.job->cachePrompt},
            {"max_tokens", stream.job->maxTokens},
            {"cached_cells", stream.job->cachedCells},
            {"engine_prompt_ms", stream.job->promptTimeMs},
            {"engine_generation_ms", stream.job->generationTimeMs},
            {"result", static_cast<int>(stream.result)}, {"error", stream.job->errorDetail}};
    }

    void measure(bool transitions=false)
    {
        setting("COLD_PREFILL_CELLS", m_coldCells, 4096, 120000);
        setting("COLD_PREFILL_GENERATOR_CELLS", m_generatorCells, 128, 32768);
        setting("COLD_PREFILL_BURST", m_burst, 8, 1024);
        setting("COLD_PREFILL_GPU_LAYERS", m_layers, 0, 999);
        setting("COLD_PREFILL_YIELD", m_yield, 0, 90);
        setting("COLD_PREFILL_TRIAL", m_trial, 1, 100);
        ASSERT_FALSE(HasFatalFailure());
        const char *mode=std::getenv("COLD_PREFILL_MODE");
        ASSERT_NE(mode, nullptr);
        ASSERT_TRUE(std::string(mode)=="baseline"||std::string(mode)=="cold");
        m_baseline=std::string(mode)=="baseline";
        const char *trace=std::getenv("COLD_PREFILL_TRACE_TIMING");
        m_traceTiming=trace&&std::string(trace)=="1";
        ASSERT_FALSE(transitions&&m_baseline);
        const char *path=std::getenv("COLD_PREFILL_MODEL_PATH");
        ASSERT_NE(path, nullptr);
        ASSERT_TRUE(std::filesystem::is_regular_file(path));
        const char *output=std::getenv("COLD_PREFILL_OUTPUT");
        ASSERT_NE(output, nullptr)<<"raw measurement output is mandatory";
        ggml_backend_load_all();
        llama_backend_init();
        nlohmann::json devices=nlohmann::json::array();
        int gpuDevices=0;
        for(size_t i=0; i<ggml_backend_dev_count(); ++i)
        {
            const auto device=ggml_backend_dev_get(i);
            devices.push_back({{"name", ggml_backend_dev_name(device)},
                {"description", ggml_backend_dev_description(device)}});
            if(ggml_backend_dev_type(device)==GGML_BACKEND_DEVICE_TYPE_GPU
                ||ggml_backend_dev_type(device)==GGML_BACKEND_DEVICE_TYPE_IGPU)
                ++gpuDevices;
        }
        if(m_layers>0)
            ASSERT_GT(gpuDevices, 0)<<"requested GPU placement must actually be available";
        llama_model_params modelParams=llama_model_default_params();
        modelParams.n_gpu_layers=m_layers;
        m_model.reset(llama_model_load_from_file(path, modelParams));
        ASSERT_NE(m_model, nullptr);
        const int context=std::max(m_coldCells+4096, m_generatorCells+16384);
        ASSERT_GE(llama_model_n_ctx_train(m_model.get()), context)
            <<"reference requires native context, not an unvalidated RoPE extension";
        llama_context_params params=llama_context_default_params();
        params.n_ctx=context*4;
        params.n_seq_max=4;
        params.n_batch=512;
        params.n_ubatch=512;
        params.n_threads=8;
        params.n_threads_batch=8;
        params.type_k=GGML_TYPE_F16;
        params.type_v=GGML_TYPE_F16;
        params.kv_unified=true;
        params.offload_kqv=m_layers>0;
        params.op_offload=m_layers>0;
        params.flash_attn_type=LLAMA_FLASH_ATTN_TYPE_ENABLED;
        llama_context *ctx=llama_init_from_model(m_model.get(), params);
        ASSERT_NE(ctx, nullptr);
        CheckpointConfig checkpoints;
        checkpoints.maxPerSlot=0;
        m_engine=std::make_unique<SlotEngine>(m_model.get(), ctx, m_inference,
            nullptr, checkpoints, m_yield);
        ASSERT_EQ(m_engine->slotCount(), 4);
        const uint32_t actualContext=llama_n_ctx(ctx);

        // Warm the backend with a separate request before preparing the comparison streams.
        Stream &warm=m_streams[4];
        prepare(warm, m_generatorCells, 9, 16);
        ASSERT_FALSE(HasFatalFailure());
        submit(warm);
        ASSERT_TRUE(waitFor([&]() { return warm.finished>=0; }));
        ASSERT_EQ(warm.result, ErrorCode::Success)<<warm.job->errorDetail;
        std::cout<<"cold prefill phase=backend-warmed ms="<<now()<<std::endl;
        nlohmann::json prefillTrace=nlohmann::json::array();
        if(transitions||m_traceTiming)
        {
            ASSERT_TRUE(SlotEngineTestAccess::exclusive(*m_engine, [&]()
            {
                SlotEngineTestAccess::inject(*m_engine, [&](SlotEngineTestAccess::BackendCall call)
                {
                    if(call==SlotEngineTestAccess::BackendCall::Target&&m_traceTiming)
                    {
                        TimedStep timed{now(), cpuNow(), SlotEngineTestAccess::yieldDebt(*m_engine), 0, 0, 0};
                        for(const SlotEngineTestAccess::PrefillStep &step:SlotEngineTestAccess::prefillSteps(*m_engine))
                        {
                            timed.remaining=std::max(timed.remaining, step.remaining);
                            timed.attempted+=step.attempted;
                            timed.generators=std::max(timed.generators, step.generators);
                        }
                        m_timedSteps.push_back(timed);
                    }
                    if(call==SlotEngineTestAccess::BackendCall::Target&&m_streams[3].started>=0)
                        for(const SlotEngineTestAccess::PrefillStep &step:SlotEngineTestAccess::prefillSteps(*m_engine))
                            if(step.remaining>=LongPromptTokens)
                                prefillTrace.push_back({{"target_start_ms", now()},
                                    {"remaining_cells", step.remaining}, {"attempted_cells", step.attempted},
                                    {"generators", step.generators}});
                    return 0;
                });
            }));
        }
        // Clear the observer before local trace storage dies, including assertion exits.
        struct ClearObserver {
            SlotEngine *engine;
            ~ClearObserver()
            {
                engine->stop();
                SlotEngineTestAccess::inject(*engine, {});
            }
        } clearObserver{m_engine.get()};
        for(int i=0; i<3; ++i)
            prepare(m_streams[i], m_generatorCells, i, context-m_generatorCells-1);
        prepare(m_streams[3], m_coldCells, 3, 16);
        ASSERT_FALSE(HasFatalFailure());
        for(int i=0; i<3; ++i)
            submit(m_streams[i]);
        ASSERT_TRUE(waitFor([&]()
        {
            for(int i=0; i<3; ++i)
                if(m_streams[i].delivery.size()<32&&m_streams[i].finished<0)
                    return false;
            return true;
        }));
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for(int i=0; i<3; ++i)
            {
                ASSERT_GE(m_streams[i].delivery.size(), 32u);
                ASSERT_LT(m_streams[i].finished, 0);
            }
            m_entry=now();
        }
        std::cout<<"cold prefill phase=generators-ready ms="<<now()<<std::endl;
        if(!m_baseline)
            submit(m_streams[3]);
        // The cold start callback is after actual slot admission. Use it, rather
        // than submit time, as the overlap boundary; token indices are in the log.
        ASSERT_TRUE(waitFor([&]()
        {
            const double entry=m_baseline?m_entry:m_streams[3].started;
            if(entry<0)
                return false;
            for(int i=0; i<3; ++i)
            {
                const Stream &stream=m_streams[i];
                const auto begin=std::lower_bound(stream.delivery.begin(), stream.delivery.end(), entry);
                if(stream.delivery.end()-begin<m_burst+1&&stream.finished<0)
                    return false;
            }
            return true;
        }));
        std::cout<<"cold prefill phase=burst-finished ms="<<now()<<std::endl;
        double retirement=-1;
        double loneObservation=-1;
        if(transitions)
        {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                ASSERT_TRUE(m_streams[3].delivery.empty())<<"retirement must follow the sustained burst during prefill";
                for(int i=0; i<3; ++i)
                    ASSERT_LT(m_streams[i].finished, 0)<<"all comparison generators must remain active through every burst";
                retirement=now();
                m_streams[0].retire=true;
            }
            ASSERT_TRUE(waitFor([&]() { return m_streams[0].finished>=0; }));
            std::vector<int32_t> returning=m_streams[0].prompt;
            // The terminating onToken delivery is intentionally not decoded.
            returning.insert(returning.end(), m_streams[0].output.begin(), m_streams[0].output.end()-1);
            const std::vector<int32_t> suffix=prompt(32, 7);
            returning.insert(returning.end(), suffix.begin(), suffix.end());
            prepare(m_streams[5], 0, 5, 16, &returning);
            m_streams[5].job->cachePrompt=true;
            ASSERT_FALSE(HasFatalFailure());
            submit(m_streams[5]);
            ASSERT_TRUE(waitFor([&]() { return m_streams[5].finished>=0; }));
            std::cout<<"cold prefill phase=return-finished ms="<<now()<<std::endl;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                ASSERT_TRUE(m_streams[3].delivery.empty())<<"returning turn must complete during cold prefill";
                m_streams[1].retire=true;
                m_streams[2].retire=true;
            }
            ASSERT_TRUE(waitFor([&]() { return m_streams[1].finished>=0&&m_streams[2].finished>=0; }));
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                ASSERT_TRUE(m_streams[3].delivery.empty())<<"cold prefill must still have lone work";
                loneObservation=now();
            }
        }
        if(!m_baseline)
            ASSERT_TRUE(waitFor([&]() { return m_streams[3].finished>=0; }));
        std::cout<<"cold prefill phase=cold-finished ms="<<now()<<std::endl;
        // Keep generators active through cold completion; measure the return to
        // no-cold service for another fixed burst before retiring them.
        double exit;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            exit=now();
        }
        if(!transitions)
        {
            ASSERT_TRUE(waitFor([&]()
            {
                for(int i=0; i<3; ++i)
                {
                    const Stream &stream=m_streams[i];
                    const auto begin=std::lower_bound(stream.delivery.begin(), stream.delivery.end(), exit);
                    if(stream.delivery.end()-begin<m_burst+1&&stream.finished<0)
                        return false;
                }
                return true;
            }));
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                for(int i=0; i<3; ++i)
                    m_streams[i].retire=true;
            }
            ASSERT_TRUE(waitFor([&]()
            {
                return m_streams[0].finished>=0&&m_streams[1].finished>=0&&m_streams[2].finished>=0;
            }));
        }
        m_engine->stop();
        const double entry=m_baseline?m_entry:m_streams[3].started;
        nlohmann::json streams=nlohmann::json::array();
        bool valid=true;
        for(int i=0; i<3; ++i)
        {
            const Stream &stream=m_streams[i];
            nlohmann::json row=describe(stream);
            const auto begin=std::lower_bound(stream.delivery.begin(), stream.delivery.end(), entry);
            const bool enough=stream.delivery.end()-begin>=m_burst+1;
            EXPECT_TRUE(enough)<<"generator "<<i<<" ended before fixed burst";
            valid=valid&&enough;
            if(enough)
            {
                const auto end=begin+m_burst;
                const bool overlap=m_baseline||(!m_streams[3].delivery.empty()
                    &&*end<m_streams[3].delivery.front());
                EXPECT_TRUE(overlap)<<"generator "<<i<<" burst end "<<*end
                    <<" ms extends past cold first delivery "
                    <<(m_streams[3].delivery.empty()?-1:m_streams[3].delivery.front())<<" ms";
                valid=valid&&overlap;
                std::vector<double> gaps;
                for(auto it=begin+1; it<=end; ++it)
                    gaps.push_back(*it-*(it-1));
                row["burst"]={{"start_index", begin-stream.delivery.begin()},
                    {"end_index", end-stream.delivery.begin()}, {"tokens", m_burst},
                    {"start_ms", *begin}, {"end_ms", *end}, {"duration_ms", *end-*begin},
                    {"gap_p50_ms", percentile(gaps, 0.50)}, {"gap_p95_ms", percentile(gaps, 0.95)},
                    {"gap_max_ms", *std::max_element(gaps.begin(), gaps.end())},
                    {"overlap_valid", overlap}};
            }
            const auto after=std::lower_bound(stream.delivery.begin(), stream.delivery.end(), exit);
            if(stream.delivery.end()-after>=m_burst+1)
                row["exit_burst"]={{"start_ms", *after}, {"end_ms", *(after+m_burst)},
                    {"duration_ms", *(after+m_burst)-*after}, {"tokens", m_burst}};
            EXPECT_EQ(stream.result, ErrorCode::Success)<<stream.job->errorDetail;
            EXPECT_EQ(stream.job->cachedCells, 0);
            EXPECT_EQ(stream.job->promptCells, m_generatorCells);
            if(!m_baseline&&!transitions)
                EXPECT_GT(stream.finished, m_streams[3].finished)
                    <<"all comparison generators must remain active through cold completion";
            valid=valid&&stream.result==ErrorCode::Success&&stream.job->cachedCells==0
                &&(m_baseline||transitions||stream.finished>m_streams[3].finished);
            streams.push_back(std::move(row));
        }
        nlohmann::json cold=nullptr;
        if(!m_baseline)
        {
            const Stream &stream=m_streams[3];
            EXPECT_EQ(stream.delivery.size(), 16u)<<"cold request must deliver its fixed completion";
            EXPECT_EQ(stream.job->cachedCells, 0)<<"cold prefix reuse must be absent";
            EXPECT_EQ(stream.job->promptCells, m_coldCells);
            EXPECT_EQ(stream.result, ErrorCode::Success)<<stream.job->errorDetail;
            valid=valid&&stream.delivery.size()==16&&stream.job->cachedCells==0
                &&stream.result==ErrorCode::Success;
            cold=describe(stream);
            if(!stream.delivery.empty())
            {
                cold["ttft_ms"]=stream.delivery.front()-stream.submitted;
                cold["completion_ms"]=stream.finished-stream.submitted;
                cold["prefill_cells_per_second"]=1000.0*m_coldCells/(stream.delivery.front()-stream.started);
            }
        }
        char description[256]={};
        llama_model_desc(m_model.get(), description, sizeof(description));
        const auto version=getVersion();
        const char *revision=std::getenv("COLD_PREFILL_REVISION");
#ifdef NDEBUG
        const bool cppAssertions=false;
#else
        const bool cppAssertions=true;
#endif
        nlohmann::json report={{"format_version", 1}, {"valid", valid&&!HasFailure()},
            {"scenario", transitions?"returning-and-lone":"sustained"},
            {"cpp_assertions", cppAssertions},
            {"reference_size", m_coldCells==120000&&m_generatorCells==4096&&m_burst==128},
            {"revision", revision?revision:"UNDECLARED"}, {"library_version", version.toString()},
            {"llama_cpp", version.llamaCppBuild}, {"build_time", version.buildTime},
            {"system_info", llama_print_system_info()}, {"devices", devices},
            {"model_path", path}, {"model_description", description},
            {"model_bytes", std::filesystem::file_size(path)},
            {"native_context", llama_model_n_ctx_train(m_model.get())},
            {"mode", mode}, {"trial", m_trial}, {"prefill_yield", m_yield}, {"slots", 4},
            {"requested_total_context", context*4}, {"actual_total_context", actualContext},
            {"per_slot_context", actualContext/4},
            {"generator_prompt_cells", m_generatorCells}, {"cold_prompt_cells", m_coldCells},
            {"batch", 512}, {"ubatch", 512}, {"threads", 8}, {"threads_batch", 8},
            {"kv_type_k", "f16"}, {"kv_type_v", "f16"}, {"kv_unified", true},
            {"flash_attention", true}, {"gpu_layers", m_layers},
            {"checkpoint_max_per_slot", 0}, {"checkpoint_min_step", checkpoints.minStep},
            {"swa_full", params.swa_full}, {"speculation", "none"}, {"adapters", nlohmann::json::array()},
            {"temperature", 0.0}, {"seed", 1234}, {"ignore_eos", true},
            {"cache_prompt", false}, {"host_session_cache", false}, {"equal_priority", 0},
            {"timestamp_clock", "steady_clock milliseconds since harness creation"},
            {"timestamp_boundary", "SlotJob onToken delivery on engine thread"},
            {"entry_ms", entry}, {"exit_observation_ms", exit},
            {"warmup", describe(warm)}, {"generators", streams}, {"cold", cold}};
        if(transitions)
        {
            const Stream &returning=m_streams[5];
            EXPECT_EQ(returning.result, ErrorCode::Success)<<returning.job->errorDetail;
            EXPECT_EQ(returning.delivery.size(), 16u);
            ASSERT_FALSE(returning.delivery.empty());
            ASSERT_FALSE(m_streams[3].delivery.empty());
            EXPECT_GE(returning.job->cachedCells, m_generatorCells)<<"returning turn must reuse the retired resident prefix";
            EXPECT_LE(returning.job->promptCells-returning.job->cachedCells, 33)
                <<"only the new short suffix should require prefill";
            EXPECT_LT(returning.finished, m_streams[3].delivery.front());
            int contended=0;
            int lone=0;
            int firstLoneRemaining=0;
            int lastLoneRemaining=0;
            for(const nlohmann::json &step:prefillTrace)
            {
                if(step["generators"].get<int>()>0)
                {
                    ++contended;
                    EXPECT_LE(step["attempted_cells"].get<int>(), YieldingPieceTokens);
                }
                else if(step["target_start_ms"].get<double>()>=loneObservation)
                {
                    if(lone==0)
                        firstLoneRemaining=step["remaining_cells"].get<int>();
                    lastLoneRemaining=step["remaining_cells"].get<int>();
                    ++lone;
                }
            }
            EXPECT_GT(contended, 0);
            EXPECT_GT(lone, 1)<<"lone prefill must make repeated real backend steps";
            EXPECT_GT(firstLoneRemaining, lastLoneRemaining)<<"confirmed uncached work must decrease while alone";
            report["returning"]=describe(returning);
            report["returning"]["ttft_ms"]=returning.delivery.front()-returning.submitted;
            report["returning"]["completion_ms"]=returning.finished-returning.submitted;
            report["retirement_requested_ms"]=retirement;
            report["lone_observation_ms"]=loneObservation;
            report["prefill_steps"]=std::move(prefillTrace);
            report["valid"]=valid&&!HasFailure();
        }
        if(m_traceTiming)
        {
            nlohmann::json steps=nlohmann::json::array();
            double prefillAccounted=0;
            double generationAccounted=0;
            for(size_t i=0; i<m_timedSteps.size(); ++i)
            {
                const TimedStep &step=m_timedSteps[i];
                nlohmann::json row={{"target_start_ms", step.start}, {"process_cpu_ms", step.cpu},
                    {"debt_before_ms", step.debt}, {"remaining_cells", step.remaining},
                    {"attempted_cells", step.attempted}, {"generators", step.generators},
                    {"first_delivery_ms", step.firstDelivery}, {"last_delivery_ms", step.lastDelivery},
                    {"first_delivery_cpu_ms", step.firstDeliveryCpu},
                    {"last_delivery_cpu_ms", step.lastDeliveryCpu}};
                // Only consecutive long-prefill/three-generator steps have no
                // yieldShare reset. Read actual engine debt, not a fixture timer.
                if(i+1<m_timedSteps.size()&&step.remaining>=LongPromptTokens&&step.generators==3
                    &&m_timedSteps[i+1].remaining>=LongPromptTokens&&m_timedSteps[i+1].generators==3
                    &&m_yield>0)
                {
                    const double after=step.firstDelivery>=0?step.deliveryDebt:m_timedSteps[i+1].debt;
                    const double delta=after-step.debt;
                    const double accounted=step.attempted>0?delta*(100-m_yield)/m_yield:-delta;
                    EXPECT_GE(accounted, 0);
                    row["accounted_ms"]=accounted;
                    row["debt_after_ms"]=after;
                    if(step.attempted>0)
                        prefillAccounted+=accounted;
                    else
                        generationAccounted+=accounted;
                }
                steps.push_back(std::move(row));
            }
            if(!m_baseline&&m_yield>0)
            {
                EXPECT_GT(prefillAccounted, 0)<<"trace must observe actual prefill debt accrual";
                EXPECT_GT(generationAccounted, 0)<<"trace must observe actual generation debt repayment";
            }
            report["timing_steps"]=std::move(steps);
            report["timing_epoch_ms"]=std::chrono::duration<double, std::milli>(m_epoch.time_since_epoch()).count();
            report["timing_trace_boundary"]="before target decode; CPU is process CPU; accounted time inferred from actual debt without a reset";
            report["valid"]=valid&&!HasFailure();
        }
        std::ofstream file(output);
        ASSERT_TRUE(file.good())<<output;
        file<<report.dump(2)<<'\n';
        file.close();
        ASSERT_FALSE(file.fail());
        std::cout<<"cold prefill benchmark valid="<<report["valid"]<<" output="<<output<<std::endl;
    }
};

TEST_F(ColdPrefillBenchmarkTest, ThreeGeneratorsAndOneColdTextPrefill)
{
    const char *enabled=std::getenv("COLD_PREFILL_BENCHMARK");
    if(!enabled||std::string(enabled)!="1")
        GTEST_SKIP()<<"set COLD_PREFILL_BENCHMARK=1; see docs/cold-prefill-benchmark.md";
    measure();
}

TEST_F(ColdPrefillBenchmarkTest, ReturningShortTurnThenLoneColdPrefill)
{
    const char *enabled=std::getenv("COLD_PREFILL_BENCHMARK");
    if(!enabled||std::string(enabled)!="1")
        GTEST_SKIP()<<"set COLD_PREFILL_BENCHMARK=1; see docs/cold-prefill-benchmark.md";
    measure(true);
}

} // namespace arbiterAI
