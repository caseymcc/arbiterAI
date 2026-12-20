#include "arbiterAI/slotEngine.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/llamaSpeculative.h"
#include "arbiterAI/providers/llama.h"
#include "arbiterAI/chatFormat.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/modelManager.h"
#include "configTestSupport.h"
#include "llamaSlotEngineTestAccess.h"

#include <gtest/gtest.h>
#include <llama.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>

namespace arbiterAI
{

// Opt-in, assertion-bearing performance fixture, built in the ordinary gate.
// No latency threshold: correctness gates each measurement before publication.
class SessionCacheBenchmarkTest : public ::testing::Test {
protected:
    using Clock=std::chrono::steady_clock;
    std::unique_ptr<llama_model, decltype(&llama_model_free)> m_model{nullptr, llama_model_free};
    std::unique_ptr<SlotEngine> m_engine;
    std::shared_ptr<SessionCache> m_cache;
    std::timed_mutex m_inference;
    int m_cells=8192;
    int m_repetitions=3;
    int m_layers=0;
    static constexpr size_t Cap=512*1024*1024;

    void TearDown() override { m_engine.reset(); }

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

    static double milliseconds(Clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(Clock::now()-start).count();
    }

    std::vector<int32_t> tokenize(const std::string &text, bool special=false)
    {
        const llama_vocab *vocab=llama_model_get_vocab(m_model.get());
        std::vector<int32_t> tokens(text.size()+16);
        const int count=llama_tokenize(vocab, text.data(), static_cast<int>(text.size()),
            tokens.data(), static_cast<int>(tokens.size()), special, true);
        EXPECT_GT(count, 0);
        tokens.resize(std::max(count, 0));
        return tokens;
    }

    void engine(bool enabled)
    {
        m_engine.reset();
        m_cache=std::make_shared<SessionCache>(enabled?Cap:0);
        llama_context_params params=llama_context_default_params();
        params.n_ctx=m_cells+1024;
        params.n_seq_max=1;
        params.n_batch=512;
        params.n_ubatch=128;
        params.n_threads=4;
        params.n_threads_batch=4;
        params.type_k=GGML_TYPE_F16;
        params.type_v=GGML_TYPE_F16;
        params.offload_kqv=m_layers>0;
        params.op_offload=m_layers>0;
        params.flash_attn_type=LLAMA_FLASH_ATTN_TYPE_DISABLED;
        llama_context *context=llama_init_from_model(m_model.get(), params);
        ASSERT_NE(context, nullptr);
        m_engine=std::make_unique<SlotEngine>(m_model.get(), context, m_inference,
            nullptr, CheckpointConfig(), 0, m_cache);
    }

    nlohmann::json snapshot()
    {
        const auto stats=m_cache->snapshot();
        EXPECT_EQ(stats.reservedBytes, 0u);
        EXPECT_LE(stats.peakOwnedBytes, stats.capBytes);
        EXPECT_EQ(stats.saveFailures, 0u);
        EXPECT_EQ(stats.restoreFailures, 0u);
        return {{"cap_bytes", stats.capBytes}, {"retained_bytes", stats.retainedBytes},
            {"peak_owned_bytes", stats.peakOwnedBytes},
            {"entries", stats.entries}, {"hits", stats.hits}, {"misses", stats.misses},
            {"evictions", stats.evictions}, {"reserved_bytes", stats.reservedBytes},
            {"save_failures", stats.saveFailures}, {"restore_failures", stats.restoreFailures}};
    }

    void request(const std::vector<int32_t> &tokens, bool reuse, int count,
        nlohmann::json &result, std::vector<int32_t> &emitted, Clock::time_point cycleStart=Clock::time_point())
    {
        const auto called=Clock::now();
        CompletionRequest sampling;
        sampling.temperature=0.0f;
        LlamaSampler sampler(m_model.get(), sampling, RuntimeOptions());
        ASSERT_TRUE(sampler.valid())<<sampler.error();
        for(int32_t token:tokens)
            sampler.accept(token, false);
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=reuse;
        job.maxTokens=count;
        job.sampler=&sampler;
        emitted.clear();
        double firstMs=-1, callFirstMs=-1, cycleFirstMs=-1;
        const auto started=Clock::now();
        job.onToken=[&](int32_t token)
        {
            if(emitted.empty())
            {
                firstMs=milliseconds(started);
                callFirstMs=milliseconds(called);
                if(cycleStart!=Clock::time_point())
                    cycleFirstMs=milliseconds(cycleStart);
            }
            emitted.push_back(token);
            return emitted.size()==static_cast<size_t>(count);
        };
        ASSERT_EQ(m_engine->run(job), ErrorCode::Success)<<job.errorDetail;
        const double totalMs=milliseconds(started);
        ASSERT_EQ(emitted.size(), static_cast<size_t>(count));
        EXPECT_TRUE(job.stopped);
        EXPECT_GE(firstMs, 0);
        EXPECT_GE(totalMs, firstMs);
        result={{"request_to_first_token_ms", firstMs}, {"request_to_finish_ms", totalMs},
            {"call_to_first_token_ms", callFirstMs}, {"return_cycle_to_first_token_ms", cycleFirstMs},
            {"engine_prompt_ms", job.promptTimeMs}, {"engine_generation_ms", job.generationTimeMs},
            {"prompt_cells", job.promptCells}, {"cached_cells", job.cachedCells},
            {"prefilled_cells", job.promptCells-job.cachedCells}, {"emitted_tokens", emitted.size()},
            {"first_token", emitted.front()}};
        EXPECT_EQ(job.promptCells, static_cast<int>(tokens.size()));
    }

    void transferProbe(const std::vector<int32_t> &a, const std::vector<int32_t> &follow,
        nlohmann::json &row)
    {
        engine(true);
        ASSERT_NE(m_engine, nullptr);
        nlohmann::json initial;
        std::vector<int32_t> emitted;
        request(a, true, 8, initial, emitted);
        ASSERT_FALSE(HasFatalFailure());
        const auto record=m_engine->kvRecord(0);
        // Direct timings exclude exclusive-task queue wait, include allocation,
        // token/index publication, and destination cleanup/rollback respectively.
        bool saved=false;
        double saveMs=0, restoreMs=0;
        int restored=0;
        size_t payload=0, target=0, anchors=0;
        ASSERT_TRUE(m_engine->runExclusive([&]()
        {
            const auto start=Clock::now();
            saved=m_engine->saveSession(m_engine->m_slots[0], *m_cache, m_engine->m_sessionScope);
            saveMs=milliseconds(start);
            if(!saved)
                return;
            auto pin=m_cache->findBest(m_engine->m_sessionScope, nullptr, 0,
                follow.data(), follow.size(), [this](const SessionCache::Entry &entry, size_t cells)
                { return m_engine->sessionReuseLength(entry, cells); });
            ASSERT_TRUE(pin);
            payload=pin.entry()->ownedBytes();
            target=pin.entry()->target.size;
            anchors=pin.entry()->layout().anchors;
            const auto restoreStart=Clock::now();
            restored=m_engine->restoreSession(m_engine->m_slots[0], *pin.entry(), pin.cells(), *m_cache);
            restoreMs=milliseconds(restoreStart);
            if(restored>0)
                pin.restored();
        }));
        ASSERT_TRUE(saved);
        EXPECT_GT(saveMs, 0);
        EXPECT_GT(restoreMs, 0);
        ASSERT_EQ(restored, static_cast<int>(record.size()));
        EXPECT_EQ(m_engine->kvRecord(0), record);
        EXPECT_EQ(m_cache->snapshot().hits, 1u);
        row={{"save_ms", saveMs}, {"restore_ms", restoreMs}, {"owned_entry_bytes", payload},
            {"target_snapshot_bytes", target}, {"rollback_anchors", anchors},
            {"saved_record_cells", record.size()}, {"restored_cells", restored}, {"cache", snapshot()}};
    }

    void measure()
    {
        setting("SESSION_CACHE_BENCHMARK_TOKENS", m_cells, 1024, 64000);
        setting("SESSION_CACHE_BENCHMARK_REPETITIONS", m_repetitions, 1, 20);
        setting("SESSION_CACHE_BENCHMARK_GPU_LAYERS", m_layers, 0, 999);
        ASSERT_FALSE(HasFatalFailure());
        const char *path=std::getenv("NOTHINK_MODEL_PATH");
        ASSERT_NE(path, nullptr)<<"benchmark opt-in requires NOTHINK_MODEL_PATH";
        ASSERT_TRUE(std::filesystem::is_regular_file(path));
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
            ASSERT_GT(gpuDevices, 0)<<"GPU requested but unavailable";
        llama_model_params params=llama_model_default_params();
        params.n_gpu_layers=m_layers;
        m_model.reset(llama_model_load_from_file(path, params));
        ASSERT_NE(m_model, nullptr);
        char description[256]={};
        llama_model_desc(m_model.get(), description, sizeof(description));
        std::string text="User: Read these numbered project notes and remember their order.\n";
        for(int i=0; i<m_cells; ++i)
            text+="Note "+std::to_string(i)+": The river station recorded silver clouds and calm water today.\n";
        auto a=tokenize(text, true);
        ASSERT_GE(a.size(), static_cast<size_t>(m_cells));
        a.resize(m_cells);
        const auto suffix=tokenize("\nUser: Summarize the station notes in three sentences.\nAssistant:");
        auto b=tokenize("A separate conversation about baking bread. Explain how yeast works.\nAssistant:");
        ASSERT_FALSE(b.empty());
        // Ensure displacement has no reusable first token, even with a shared BOS.
        if(b.front()==a.front())
            b.front()=b.back();
        ASSERT_NE(b.front(), a.front());
        const auto version=arbiterAI::getVersion();
        nlohmann::json report={{"format_version", 1}, {"model_path", path},
            {"model_description", description}, {"model_file_bytes", std::filesystem::file_size(path)},
            {"llama_cpp", version.llamaCppBuild}, {"library_version", version.toString()},
            {"build_time", version.buildTime},
            {"system_info", llama_print_system_info()}, {"devices", devices},
            {"gpu_layers", m_layers}, {"context_cells", m_cells+1024}, {"slots", 1},
            {"batch", 512}, {"ubatch", 128}, {"threads", 4}, {"threads_batch", 4},
            {"flash_attention", false}, {"kv_type_k", "f16"}, {"kv_type_v", "f16"},
            {"adapters", nlohmann::json::array()}, {"speculation", "none"}, {"temperature", 0.0},
            {"initial_prompt_cells", a.size()}, {"initial_output_tokens", 8},
            {"continuation_output_tokens", 16}, {"displacer_prompt_cells", b.size()},
            {"cap_bytes_when_enabled", Cap}, {"warmup_trials", 1}, {"measured_trials", m_repetitions},
            {"trials", nlohmann::json::array()}};
        // A full warmup trial is retained in the artifact but excluded from summaries.
        for(int trial=-1; trial<m_repetitions; ++trial)
        {
            nlohmann::json item={{"trial", trial}, {"warmup", trial<0}};
            std::vector<int32_t> referenceFollow;
            int coldToken=-1;
            // Rotate order to avoid assigning one mode every first/last position.
            const std::array<std::string, 3> modes={"cold", "resident", "displaced"};
            for(int j=0; j<3; ++j)
            {
                const std::string &mode=modes[(j+trial+1)%3];
                SCOPED_TRACE(mode+" trial "+std::to_string(trial));
                engine(mode!="cold");
                ASSERT_NE(m_engine, nullptr);
                nlohmann::json row;
                std::vector<int32_t> output;
                request(a, true, 8, row["initial"], output);
                ASSERT_FALSE(HasFatalFailure());
                const auto completed=m_engine->kvRecord(0);
                ASSERT_EQ(completed.size(), a.size()+7);
                auto follow=a;
                follow.insert(follow.end(), output.begin(), output.end());
                follow.insert(follow.end(), suffix.begin(), suffix.end());
                if(referenceFollow.empty())
                    referenceFollow=follow;
                ASSERT_EQ(follow, referenceFollow)<<"all modes must measure identical continuation tokens";
                const auto returnStart=Clock::now();
                if(mode=="displaced")
                {
                    std::vector<int32_t> unrelated;
                    request(b, true, 1, row["displacement"], unrelated);
                    ASSERT_FALSE(HasFatalFailure());
                    EXPECT_EQ(row["displacement"]["cached_cells"], 0);
                    ASSERT_GT(m_cache->snapshot().entries, 0u);
                    row["cache_after_displacement"]=snapshot();
                }
                request(follow, mode!="cold", 16, row["continuation"], output, returnStart);
                ASSERT_FALSE(HasFatalFailure());
                if(mode=="cold")
                    coldToken=output.front();
                const int expected=mode=="cold"?0:static_cast<int>(completed.size());
                ASSERT_EQ(row["continuation"]["cached_cells"], expected);
                EXPECT_EQ(m_cache->snapshot().hits, mode=="displaced"?1u:0u);
                row["cache_after_continuation"]=snapshot();
                item[mode]=std::move(row);
            }
            for(const std::string &mode:{"resident", "displaced"})
                EXPECT_EQ(item[mode]["continuation"]["first_token"], coldToken)
                    <<"compare first token to independent cold prefill, not whole GPU text";
            transferProbe(a, referenceFollow, item["transfer_probe"]);
            ASSERT_FALSE(HasFatalFailure());
            report["trials"].push_back(std::move(item));
            std::cout<<"session cache benchmark trial "<<trial<<" finished"<<std::endl;
        }
        ASSERT_FALSE(HasFailure())<<"refusing to publish invalid measurements";
        const char *output=std::getenv("SESSION_CACHE_BENCHMARK_OUTPUT");
        if(output)
        {
            std::ofstream stream(output);
            ASSERT_TRUE(stream.good())<<output;
            stream<<report.dump(2)<<'\n';
            stream.close();
            ASSERT_FALSE(stream.fail())<<output;
        }
        else
            std::cout<<report.dump(2)<<std::endl;
    }
};

TEST_F(SessionCacheBenchmarkTest, LongContinuationColdResidentAndDisplaced)
{
    const char *enabled=std::getenv("SESSION_CACHE_BENCHMARK");
    if(!enabled||std::string(enabled)!="1")
        GTEST_SKIP()<<"set SESSION_CACHE_BENCHMARK=1; see docs/session-cache-benchmark.md";
    measure();
}


// Uses the provider's real render/tokenize/prepare path. Model loading and
// fresh context creation precede each timing interval; no timing threshold.
class PortablePrefixBenchmarkTest : public ::testing::Test {
protected:
    using Clock=std::chrono::steady_clock;
    static constexpr size_t Cap=1024ull*1024*1024;
    const std::string m_name="portable-prefix-benchmark";
    int m_cells=22000;
    int m_repetitions=3;
    int m_layers=99;
    ModelInfo m_info;
    RuntimeOptions m_options;
    Llama m_provider;
    std::shared_ptr<SlotEngine> m_engine;

    void TearDown() override
    {
        m_engine.reset();
        ModelRuntime::reset();
    }

    static double elapsed(Clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(Clock::now()-start).count();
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

    nlohmann::json stats()
    {
        const SessionCache::Snapshot s=ModelRuntime::instance().getSessionCacheSnapshot();
        EXPECT_EQ(s.reservedBytes, 0u);
        EXPECT_LE(s.peakOwnedBytes, Cap);
        EXPECT_EQ(s.saveFailures, 0u);
        EXPECT_EQ(s.restoreFailures, 0u);
        return {{"cap_bytes", s.capBytes}, {"retained_bytes", s.retainedBytes},
            {"peak_owned_bytes", s.peakOwnedBytes}, {"reserved_bytes", s.reservedBytes},
            {"entries", s.entries}, {"hits", s.hits}, {"misses", s.misses},
            {"evictions", s.evictions}, {"saves", s.saves}, {"portable_saves", s.portableSaves},
            {"saved_bytes", s.savedBytes}, {"restored_bytes", s.restoredBytes},
            {"save_attempts", s.saveAttempts}, {"restore_attempts", s.restoreAttempts},
            {"save_ms", s.saveMs}, {"restore_ms", s.restoreMs},
            {"boundary_ms", s.boundaryMs}, {"boundary_stops", s.boundaryStops},
            {"save_failures", s.saveFailures}, {"restore_failures", s.restoreFailures}};
    }

    void fresh(bool enabled)
    {
        m_engine.reset();
        // Reset gives each mode independent counters and an empty allowance.
        // All modes load the same model/configuration outside the TTFT interval.
        ModelRuntime::reset();
        ModelRuntime &runtime=ModelRuntime::instance();
        runtime.setSessionCacheRamCap(enabled?Cap:0);
        ASSERT_EQ(ArbiterAI::instance().loadModel(m_name, "test", m_cells+2048, &m_options), ErrorCode::Success);
        m_engine=runtime.getSlotEngine(m_name);
        ASSERT_NE(m_engine, nullptr);
        EXPECT_FALSE(m_engine->checkpointing());
        EXPECT_EQ(runtime.getSessionCacheSnapshot().entries, 0u);
    }

    struct Prepared {
        std::vector<int32_t> tokens;
        std::string rendered;
        std::shared_ptr<ChatSession> session;
        PromptCheckpointPlan plan;
    };

    void prepare(const CompletionRequest &request, Prepared &p)
    {
        ASSERT_EQ(m_provider.tokenizePrompt(m_engine->model(), request, m_info, 0,
            p.tokens, p.rendered, &p.session, &p.plan), ErrorCode::Success)<<m_provider.lastErrorDetail();
        ASSERT_TRUE(p.plan.skipped.empty());
    }

    void request(const CompletionRequest &input, nlohmann::json &row)
    {
        row["cache_before"]=stats();
        const auto start=Clock::now();
        Prepared p;
        prepare(input, p);
        ASSERT_FALSE(HasFatalFailure());
        const double preparation=elapsed(start);
        std::string result;
        std::shared_ptr<LlamaGeneration> job;
        ASSERT_EQ(m_provider.prepareGeneration(*m_engine, input, m_info, p.tokens, 0,
            p.session.get(), result, nullptr, nullptr, nullptr, job, &p.plan), ErrorCode::Success);
        const double ready=elapsed(start);
        int first=-1;
        double firstMs=-1;
        const auto original=job->onToken;
        job->onToken=[&](int32_t token)
        {
            first=token;
            firstMs=elapsed(start);
            original(token);
            return true;
        };
        ASSERT_EQ(m_engine->run(*job), ErrorCode::Success)<<job->errorDetail;
        job->complete(ErrorCode::Success);
        ASSERT_GE(first, 0);
        ASSERT_GE(firstMs, ready);
        EXPECT_EQ(job->promptCells, static_cast<int>(p.tokens.size()));
        row["end_to_end_first_token_ms"]=firstMs;
        row["end_to_end_finish_ms"]=elapsed(start);
        row["render_tokenize_ms"]=preparation;
        row["boundary_mapping_ms"]=p.plan.preparationMs;
        row["generation_prepare_ms"]=ready-preparation;
        row["engine_prompt_ms"]=job->promptTimeMs;
        row["engine_generation_ms"]=job->generationTimeMs;
        row["prompt_tokens"]=job->promptCells;
        row["cached_tokens"]=job->cachedCells;
        row["decoded_tokens"]=job->promptCells-job->cachedCells;
        row["first_token"]=first;
        row["endpoints"]=nlohmann::json::array();
        for(const PromptCheckpoint &endpoint:p.plan.endpoints)
            row["endpoints"].push_back(endpoint.offset);
        row["cache_after"]=stats();
        for(const char *key:{"save_ms", "restore_ms", "boundary_ms", "boundary_stops",
            "save_attempts", "restore_attempts", "saved_bytes", "restored_bytes", "saves",
            "portable_saves", "hits", "misses", "evictions"})
            row["cache_delta"][key]=row["cache_after"][key].get<double>()-row["cache_before"][key].get<double>();
    }

    void measure()
    {
        setting("PORTABLE_PREFIX_BENCHMARK_TOKENS", m_cells, 1024, 30000);
        setting("PORTABLE_PREFIX_BENCHMARK_REPETITIONS", m_repetitions, 1, 20);
        setting("PORTABLE_PREFIX_BENCHMARK_GPU_LAYERS", m_layers, 0, 999);
        ASSERT_FALSE(HasFatalFailure());
        const char *path=std::getenv("PORTABLE_PREFIX_BENCHMARK_MODEL");
        ASSERT_NE(path, nullptr);
        ASSERT_TRUE(std::filesystem::is_regular_file(path));
        const char *scenarioEnv=std::getenv("PORTABLE_PREFIX_BENCHMARK_SCENARIO");
        const std::string scenario=scenarioEnv?scenarioEnv:"long_system";
        ASSERT_TRUE(scenario=="long_system"||scenario=="marked_guidelines");
        ModelRuntime::reset();
        ASSERT_EQ(ArbiterAI::instance().initialize({test::emptyLocalConfig()}), ErrorCode::Success);
        const std::filesystem::path file(path);
        const nlohmann::json config={
            {"model", m_name}, {"provider", "llama"}, {"ranking", 1}, {"version", "1.1.0"},
            {"context_window", 32768}, {"max_tokens", 16}, {"max_output_tokens", 16},
            {"hardware_requirements", {{"min_system_ram_mb", 1024}, {"parameter_count", "1B"}}},
            {"context_scaling", {{"base_context", 4096}, {"max_context", 32768}, {"vram_per_1k_context_mb", 32}}},
            {"variants", nlohmann::json::array({{{"quantization", "test"},
                {"file_size_mb", static_cast<int>(std::filesystem::file_size(file)/(1024*1024))},
                {"min_vram_mb", 1024}, {"recommended_vram_mb", 2048},
                {"download", {{"url", ""}, {"sha256", ""}, {"filename", file.filename().string()}}}}})}};
        std::string error;
        ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
        ModelRuntime::instance().setModelsDir(file.parent_path().string());
        m_info=ModelManager::instance().getModelInfo(m_name).value();
        m_options.nParallel=1;
        m_options.nGpuLayers=m_layers;
        m_options.nThreads=4;
        m_options.nThreadsBatch=4;
        m_options.nBatch=512;
        m_options.nUbatch=128;
        m_options.noKvOffload=m_layers==0;
        m_options.flashAttn=false;
        m_options.ctxCheckpoints=0;
        m_options.specTypes=std::vector<std::string>{"none"};
        m_options.chatTemplate="{% for message in messages %}"
            "{{ '<|im_start|>' + message.role + '\\n' + message.content + '<|im_end|>\\n' }}"
            "{% endfor %}{% if add_generation_prompt %}{{ '<|im_start|>assistant\\n' }}{% endif %}";
        fresh(true);
        ASSERT_FALSE(HasFatalFailure());
        if(m_layers>0)
            ASSERT_TRUE(llama_supports_gpu_offload());
        CompletionRequest a;
        a.model=m_name;
        a.cache_prompt=true;
        a.temperature=0.0f;
        a.max_tokens=1;
        a.messages={{"system", "Follow the stable project guidelines. Answer the final task briefly."}};
        if(scenario=="marked_guidelines")
        {
            a.messages.push_back({"user", "Project guidelines:\n"});
            a.messages.back().cacheCheckpoint=true;
            a.messages.push_back({"assistant", "I will follow these guidelines."});
        }
        const size_t stable=scenario=="long_system"?0:1;
        a.messages.push_back({"user", "Task A: Output exactly OK."});
        // Build to a measured minimum in whole-prompt tokens, never truncate
        // tokenized messages to manufacture a checkpoint boundary.
        Prepared sized;
        for(int i=0; ; ++i)
        {
            a.messages[stable].content+="\nGuideline "+std::to_string(i)+": Keep changes focused, validate inputs, preserve public behavior and run relevant checks.";
            if(i%16!=15)
                continue;
            prepare(a, sized);
            ASSERT_FALSE(HasFatalFailure());
            if(sized.plan.endpoints.back().offset>=static_cast<size_t>(m_cells))
                break;
        }
        CompletionRequest b=a;
        b.messages.back().content="Task B: Output exactly OK.";
        Prepared aTokens, bTokens;
        prepare(a, aTokens);
        prepare(b, bTokens);
        ASSERT_FALSE(HasFatalFailure());
        const size_t endpoint=bTokens.plan.endpoints.back().offset;
        ASSERT_EQ(aTokens.plan.endpoints.back().offset, endpoint);
        ASSERT_TRUE(std::equal(aTokens.tokens.begin(), aTokens.tokens.begin()+endpoint, bTokens.tokens.begin()));
        const int common=kvPrefixReuseLength(aTokens.tokens, bTokens.tokens);
        CompletionRequest unrelated=a;
        unrelated.messages={{"system", "An unrelated calculator conversation."}, {"user", "Add two and three."}};
        unrelated.cache_prompt=false;
        char description[256]={};
        llama_model_desc(m_engine->model(), description, sizeof(description));
        const auto version=getVersion();
        nlohmann::json report={{"format_version", 1}, {"scenario", scenario}, {"model_path", path},
            {"model_description", description}, {"model_file_bytes", std::filesystem::file_size(file)},
            {"llama_cpp", version.llamaCppBuild}, {"library_version", version.toString()},
            {"system_info", llama_print_system_info()}, {"hybrid", llama_model_is_hybrid(m_engine->model())},
            {"context_cells", m_cells+2048}, {"slots", 1}, {"batch", 512}, {"ubatch", 128},
            {"threads", 4}, {"gpu_layers_requested", m_layers}, {"flash_attention", false},
            {"kv", "f16"}, {"speculation", "none"}, {"adapters", nlohmann::json::array()},
            {"template", m_options.chatTemplate.value()}, {"temperature", 0},
            {"requested_stable_tokens", m_cells}, {"stable_endpoint", endpoint},
            {"prompt_tokens", bTokens.tokens.size()}, {"resident_common_tokens", common},
            {"cap_bytes", Cap}, {"warmup_trials", 1}, {"measured_trials", m_repetitions},
            {"trials", nlohmann::json::array()}};
        const std::array<std::string, 5> modes={"cold", "first_save", "resident", "portable", "pressure"};
        for(int trial=-1; trial<m_repetitions; ++trial)
        {
            nlohmann::json item={{"trial", trial}, {"warmup", trial<0}};
            for(size_t j=0; j<modes.size(); ++j)
            {
                const std::string &mode=modes[(j+trial+1)%modes.size()];
                SCOPED_TRACE(mode+" trial "+std::to_string(trial));
                fresh(mode!="cold");
                ASSERT_FALSE(HasFatalFailure());
                nlohmann::json row;
                if(mode=="resident"||mode=="portable"||mode=="pressure")
                {
                    request(a, row["warmup_request"]);
                    ASSERT_FALSE(HasFatalFailure());
                    EXPECT_EQ(row["warmup_request"]["cached_tokens"], 0);
                    ASSERT_EQ(row["warmup_request"]["cache_delta"]["portable_saves"], scenario=="long_system"?1:2);
                    if(mode!="resident")
                    {
                        if(mode=="portable")
                        {
                            const auto discarded=Clock::now();
                            ASSERT_TRUE(SlotEngineTestAccess::forgetResidents(*m_engine));
                            row["source_discard_ms"]=elapsed(discarded);
                            ASSERT_TRUE(m_engine->kvRecord(0).empty());
                        }
                        request(unrelated, row["overwrite"]);
                        ASSERT_FALSE(HasFatalFailure());
                        EXPECT_EQ(row["overwrite"]["cached_tokens"], 0);
                        ASSERT_LT(m_engine->kvRecord(0).size(), endpoint);
                        EXPECT_GT(row["overwrite"]["cache_after"]["entries"], 0);
                    }
                    if(mode=="pressure")
                    {
                        // Portable and completed-session entries compete in the
                        // existing allowance. Shrink only this stress control.
                        const size_t retained=ModelRuntime::instance().getSessionCacheSnapshot().retainedBytes;
                        const size_t pressureCap=std::min(Cap, retained*2+1024*1024);
                        ModelRuntime::instance().setSessionCacheRamCap(pressureCap);
                        row["pressure_cap_bytes"]=pressureCap;
                        row["competition"]=nlohmann::json::array();
                        for(int k=0; k<2; ++k)
                        {
                            CompletionRequest unique=a;
                            unique.messages.front().content="Unique project "+std::to_string(k)+". "+unique.messages.front().content;
                            nlohmann::json competed;
                            request(unique, competed);
                            ASSERT_FALSE(HasFatalFailure());
                            row["competition"].push_back(std::move(competed));
                        }
                        ASSERT_GT(ModelRuntime::instance().getSessionCacheSnapshot().evictions, 0u);
                    }
                }
                CompletionRequest measured=b;
                measured.cache_prompt=mode!="cold";
                request(measured, row["measured"]);
                ASSERT_FALSE(HasFatalFailure());
                const auto &r=row["measured"];
                if(mode=="cold"||mode=="first_save")
                {
                    EXPECT_EQ(r["cached_tokens"], 0);
                    EXPECT_EQ(r["cache_delta"]["boundary_stops"], mode=="cold"?0:scenario=="long_system"?1:2);
                    EXPECT_EQ(r["cache_delta"]["portable_saves"], mode=="cold"?0:scenario=="long_system"?1:2);
                }
                if(mode=="portable")
                {
                    ASSERT_EQ(r["cached_tokens"], endpoint)<<"source overwritten: require actual portable reuse";
                    ASSERT_EQ(r["cache_delta"]["hits"], 1);
                    EXPECT_GT(r["cache_delta"]["restored_bytes"], 0);
                    EXPECT_EQ(r["cache_delta"]["boundary_stops"], 0);
                }
                if(mode=="resident")
                    EXPECT_GE(r["cached_tokens"].get<int>(), static_cast<int>(endpoint));
                if(mode=="pressure")
                    EXPECT_LT(r["cached_tokens"].get<int>(), static_cast<int>(endpoint));
                item[mode]=std::move(row);
            }
            // No text equality requirement across different GPU decode splits.
            // The raw first token is retained for inspection, with state/logit
            // correctness covered by the matched-layout regression suites.
            report["trials"].push_back(std::move(item));
            std::cout<<"portable prefix benchmark "<<scenario<<" trial "<<trial<<" finished"<<std::endl;
        }
        ASSERT_FALSE(HasFailure())<<"refusing to publish invalid measurements";
        const char *output=std::getenv("PORTABLE_PREFIX_BENCHMARK_OUTPUT");
        ASSERT_NE(output, nullptr);
        std::ofstream stream(output);
        ASSERT_TRUE(stream.good());
        stream<<report.dump(2)<<'\n';
        stream.close();
        ASSERT_FALSE(stream.fail());
    }
};

TEST_F(PortablePrefixBenchmarkTest, PreparationFirstSaveResidentPortableAndPressure)
{
    const char *enabled=std::getenv("PORTABLE_PREFIX_BENCHMARK");
    if(!enabled||std::string(enabled)!="1")
        GTEST_SKIP()<<"set PORTABLE_PREFIX_BENCHMARK=1; see docs/portable-prefix-benchmark.md";
    measure();
}

} // namespace arbiterAI
