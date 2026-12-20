#include "configTestSupport.h"
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/modelScheduling.h"
#include "arbiterAI/slotEngine.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/providers/llama.h"
#include "routes.h"

#include <gtest/gtest.h>
#include <gguf.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <future>
#include <thread>

namespace arbiterAI
{

struct SchedulingTestAccess {
    static void vocabulary(SlotEngine &engine, llama_model *model) { engine.m_model=model; }

    static void runtimeSessionCache(SlotEngine &engine)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        engine.m_sessionCache=runtime.m_sessionCache;
    }

    static void leaveTokenizer(const std::shared_ptr<InferenceJob> &job)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        {
            std::lock_guard<std::mutex> lock(scheduler.m_tokenizerMutex);
            std::deque<std::shared_ptr<InferenceJob>> &jobs=scheduler.m_tokenizerQueue;
            jobs.erase(std::find(jobs.begin(), jobs.end(), job));
        }
        job->stage=InferenceStage::WaitingAccelerator;
    }

    static void handOff(AcceleratorQueue &queue, const std::shared_ptr<InferenceJob> &job)
    {
        leaveTokenizer(job);
        InferenceScheduler::instance().handOff(queue, job);
    }

    static void completeHanded(AcceleratorQueue &queue)
    {
        std::vector<std::pair<uint64_t, ErrorCode>> ended;
        {
            std::lock_guard<std::mutex> lock(queue.mutex);
            ended.swap(queue.ended);
        }
        for(const std::pair<uint64_t, ErrorCode> &end:ended)
            InferenceScheduler::instance().completeHanded(queue, end.first, end.second);
    }

    static void acceptWithoutWorkers()
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        std::lock_guard<std::mutex> lock(scheduler.m_tokenizerMutex);
        scheduler.m_running=true;
    }

    static std::unique_ptr<SlotEngine> engine(int slots, std::timed_mutex &gpu, const std::string &model,
        EngineDemand::Now now=EngineDemand::Clock::now)
    {
        std::unique_ptr<SlotEngine> result(new SlotEngine(slots, gpu, modelDemand(model)));
        result->m_demand=std::make_shared<EngineDemand>(modelDemand(model), slots, std::move(now));
        return result;
    }

    static std::shared_ptr<SlotJob> dequeue(SlotEngine &engine)
    {
        std::lock_guard<std::mutex> lock(engine.m_mutex);
        std::shared_ptr<SlotJob> job=engine.m_queue.front();
        engine.m_queue.pop_front();
        return job;
    }

    static bool withdraw(SlotEngine &engine, const SlotJob *job) { return engine.withdraw(job); }
    static void endQueued(const std::shared_ptr<SlotJob> &job, ErrorCode result)
    {
        SlotEngine::finishQueued(job, result);
    }

    static bool startOversized(SlotEngine &engine, const std::shared_ptr<SlotJob> &job)
    {
        return engine.start(engine.m_slots[0], job);
    }

    // No backend calls: model only the successful preparation's resulting slot.
    static void occupy(SlotEngine &engine, const std::shared_ptr<SlotJob> &job, int slot=0)
    {
        ASSERT_TRUE(engine.acquire(job));
        engine.m_slots[slot].job=job;
        engine.m_slots[slot].state=SlotEngine::SlotState::Prefill;
        engine.m_slots[slot].startTime=std::chrono::steady_clock::now();
    }

    static void release(SlotEngine &engine, ErrorCode result)
    {
        engine.finish(engine.m_slots[0], result);
    }

    static bool exclusive(SlotEngine &engine, const std::function<void()> &task)
    {
        return engine.runExclusive(task);
    }

    static std::function<void()> takeExclusive(SlotEngine &engine)
    {
        std::unique_lock<std::mutex> lock(engine.m_mutex);
        engine.m_cv.wait(lock, [&]() { return !engine.m_tasks.empty(); });
        std::function<void()> task=std::move(engine.m_tasks.front());
        engine.m_tasks.pop_front();
        return task;
    }

    static std::string profile(SlotEngine &engine, const SlotJob &job)
    {
        return engine.schedulingProfile(job);
    }

    static void stopWorker(SlotEngine &engine)
    {
        engine.m_stopping=true;
        engine.workerLoop();
    }

    static void launchWorker(SlotEngine &engine)
    {
        engine.m_thread=std::thread(&SlotEngine::workerLoop, &engine);
    }

    static void launchTokenizer()
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        scheduler.m_tokenizerThread=std::thread(&InferenceScheduler::tokenizerLoop, &scheduler);
    }

    static void handOffWithoutEngine(const std::shared_ptr<InferenceJob> &job)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        {
            std::lock_guard<std::mutex> lock(scheduler.m_tokenizerMutex);
            scheduler.m_tokenizerQueue.clear();
        }
        AcceleratorQueue queue;
        job->stage=InferenceStage::WaitingAccelerator;
        scheduler.handOff(queue, job);
    }

    static bool queueEmpty(SlotEngine &engine)
    {
        std::lock_guard<std::mutex> lock(engine.m_mutex);
        return engine.m_queue.empty();
    }

    static void install(const std::string &model, const std::shared_ptr<SlotEngine> &engine)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        LoadedModel &entry=runtime.m_models[model];
        entry.modelName=model;
        entry.provider="llama";
        entry.state=ModelState::Loaded;
        entry.engine=engine;
    }

    static void publish(SlotEngine &engine) { engine.publishStatus(); }

    static void finishScheduler(const std::shared_ptr<InferenceJob> &job, ErrorCode result)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        {
            std::lock_guard<std::mutex> lock(scheduler.m_tokenizerMutex);
            scheduler.m_tokenizerQueue.clear();
        }
        scheduler.finishJob(job, result);
    }
};

// Only a deadlock watchdog: assertions never depend on elapsed wall time.
template<typename Predicate>
bool rendezvous(Predicate ready)
{
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(!ready())
    {
        if(std::chrono::steady_clock::now()>=deadline)
            return false;
        std::this_thread::yield();
    }
    return true;
}

struct StopScheduler {
    ~StopScheduler() { InferenceScheduler::instance().shutdown(); }
};

// A generated vocabulary only: real sampler/preparation, no weights or decode.
std::unique_ptr<llama_model, decltype(&llama_model_free)> schedulingVocabulary()
{
    std::unique_ptr<gguf_context, decltype(&gguf_free)> metadata(gguf_init_empty(), gguf_free);
    gguf_set_val_str(metadata.get(), "general.architecture", "llama");
    gguf_set_val_u32(metadata.get(), "llama.context_length", 128);
    gguf_set_val_u32(metadata.get(), "llama.embedding_length", 32);
    gguf_set_val_u32(metadata.get(), "llama.block_count", 1);
    gguf_set_val_u32(metadata.get(), "llama.feed_forward_length", 64);
    gguf_set_val_u32(metadata.get(), "llama.attention.head_count", 1);
    gguf_set_val_f32(metadata.get(), "llama.attention.layer_norm_rms_epsilon", 1e-5f);
    gguf_set_val_str(metadata.get(), "tokenizer.ggml.model", "llama");
    const char *tokens[]={"<unk>", "<s>", "</s>", "a", "b", "\n", "▁"};
    const float scores[]={0, 0, 0, 0, 0, 0, 0};
    const int32_t types[]={2, 3, 3, 1, 1, 1, 1};
    gguf_set_arr_str(metadata.get(), "tokenizer.ggml.tokens", tokens, 7);
    gguf_set_arr_data(metadata.get(), "tokenizer.ggml.scores", GGUF_TYPE_FLOAT32, scores, 7);
    gguf_set_arr_data(metadata.get(), "tokenizer.ggml.token_type", GGUF_TYPE_INT32, types, 7);
    gguf_set_val_u32(metadata.get(), "tokenizer.ggml.bos_token_id", 1);
    gguf_set_val_u32(metadata.get(), "tokenizer.ggml.eos_token_id", 2);
    const std::string path=test::configPath("scheduling-vocabulary.gguf");
    if(!gguf_write_to_file(metadata.get(), path.c_str(), true))
        return {nullptr, llama_model_free};
    llama_model_params params=llama_model_default_params();
    ggml_backend_dev_t devices[]={nullptr};
    params.devices=devices;
    params.vocab_only=true;
    params.n_gpu_layers=0;
    std::unique_ptr<llama_model, decltype(&llama_model_free)> model(
        llama_model_load_from_file(path.c_str(), params), llama_model_free);
    std::filesystem::remove(path);
    return model;
}

TEST(ModelSchedulingTest, MixedDemandTransfersCoherentlyAndModelsStayIndependent)
{
    std::shared_ptr<EngineDemand> engine=std::make_shared<EngineDemand>(modelDemand("mixed"), 4);
    std::shared_ptr<EngineDemand> other=std::make_shared<EngineDemand>(modelDemand("other"), 2);
    std::vector<std::shared_ptr<SchedulingRequest>> running;
    for(int i=0; i<4; ++i)
    {
        running.push_back(engine->accept());
        ASSERT_TRUE(running.back()->acquire());
    }
    std::shared_ptr<SchedulingRequest> scheduler=SchedulingRequest::accept("mixed");
    std::shared_ptr<SchedulingRequest> library=engine->accept();
    EXPECT_EQ(engine->snapshot().capacity, 4u);
    EXPECT_EQ(engine->snapshot().busySlots, 4u);
    EXPECT_EQ(engine->snapshot().waitingRequests, 2u);
    ASSERT_TRUE(scheduler->handOff(engine));
    EXPECT_EQ(engine->snapshot().waitingRequests, 2u);
    running.back()->finish();
    ASSERT_TRUE(scheduler->acquire());
    EXPECT_EQ(engine->snapshot().busySlots, 4u);
    EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
    EXPECT_EQ(other->snapshot().busySlots, 0u);
    EXPECT_EQ(other->snapshot().waitingRequests, 0u);
    library->cancelWaiting();
    EXPECT_FALSE(library->acquire());
    scheduler->cancelWaiting(); // Running work keeps its slot until release.
    EXPECT_EQ(engine->snapshot().busySlots, 4u);
    scheduler->finish();
    scheduler->finish();
    running.clear();
    EXPECT_EQ(engine->snapshot().busySlots, 0u);
    EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingTest, ReplacementEngineKeepsEarlyDemandAndExcludesOldEngineWork)
{
    std::shared_ptr<ModelDemand> model=modelDemand("reload");
    std::shared_ptr<EngineDemand> old=std::make_shared<EngineDemand>(model, 4);
    std::shared_ptr<SchedulingRequest> submitted=old->accept();
    std::shared_ptr<SchedulingRequest> early=SchedulingRequest::accept("reload");
    std::shared_ptr<EngineDemand> replacement=std::make_shared<EngineDemand>(model, 2);
    EXPECT_EQ(old->snapshot().waitingRequests, 2u);
    EXPECT_EQ(replacement->snapshot().capacity, 2u);
    EXPECT_EQ(replacement->snapshot().waitingRequests, 1u);
    submitted->finish();
    ASSERT_TRUE(early->handOff(replacement));
    EXPECT_EQ(old->snapshot().waitingRequests, 0u);
    EXPECT_EQ(replacement->snapshot().waitingRequests, 1u);
    early.reset();
    EXPECT_EQ(replacement->snapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingTest, EngineSubmissionTransitWithdrawalAndRejectionReleaseDemand)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(4, gpu, "transit");
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> library=std::make_shared<SlotJob>();
    library->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(library), ErrorCode::Success);
    EXPECT_EQ(library->jobId, 0u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
    std::shared_ptr<SlotJob> transit=SchedulingTestAccess::dequeue(*engine);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    SchedulingTestAccess::endQueued(transit, ErrorCode::Cancelled);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);

    std::shared_ptr<SlotJob> timeout=std::make_shared<SlotJob>();
    timeout->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(timeout), ErrorCode::Success);
    EXPECT_TRUE(SchedulingTestAccess::withdraw(*engine, timeout.get()));
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    EXPECT_FALSE(SchedulingTestAccess::withdraw(*engine, timeout.get()));

    std::shared_ptr<SlotJob> rejected=std::make_shared<SlotJob>();
    rejected->scheduling=SchedulingRequest::accept("transit");
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
    EXPECT_EQ(engine->submit(rejected), ErrorCode::InvalidRequest);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    engine->stop();
    rejected->promptTokens=&prompt;
    rejected->scheduling=SchedulingRequest::accept("transit");
    EXPECT_EQ(engine->submit(rejected), ErrorCode::ModelNotLoaded);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingTest, EnginePreparationFailureAndSlotReleaseFinishBeforeCallbacks)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "failure");
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    SchedulingTestAccess::dequeue(*engine);
    bool callback=false;
    job->onFinish=[&](ErrorCode result)
    {
        callback=true;
        EXPECT_EQ(result, ErrorCode::GenerationError);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
        EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    };
    EXPECT_FALSE(SchedulingTestAccess::startOversized(*engine, job));
    EXPECT_TRUE(callback);

    job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    SchedulingTestAccess::dequeue(*engine);
    SchedulingTestAccess::occupy(*engine, job);
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    SchedulingTestAccess::release(*engine, ErrorCode::GenerationError);
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingTest, LibraryJobCanBeSubmittedAgainAfterRelease)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "reuse");
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    SchedulingTestAccess::dequeue(*engine);
    SchedulingTestAccess::endQueued(job, ErrorCode::Cancelled);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
    EXPECT_TRUE(SchedulingTestAccess::withdraw(*engine, job.get()));
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingTest, SchedulerBothResponsePathsCountEarlyStagesAndCancelOrFinish)
{
    ModelManager::reset();
    std::string error;
    nlohmann::json config={
        {"model", "scheduler-demand"}, {"provider", "llama"}, {"ranking", 1},
        {"context_window", 4096}, {"max_tokens", 16},
        {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
    };
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    std::shared_ptr<EngineDemand> engine=std::make_shared<EngineDemand>(modelDemand("scheduler-demand"), 4);
    SchedulingTestAccess::acceptWithoutWorkers();
    StopScheduler cleanup;
    for(bool streaming:{false, true})
    {
        CompletionRequest request;
        request.model="scheduler-demand";
        request.max_tokens=1;
        std::shared_ptr<InferenceJob> job=InferenceScheduler::instance().submit(request, streaming);
        EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
        for(InferenceStage stage:{InferenceStage::Queued, InferenceStage::Tokenizing, InferenceStage::WaitingAccelerator})
        {
            job->stage=stage;
            EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
            EXPECT_EQ(engine->snapshot().busySlots, 0u);
        }
        InferenceScheduler::instance().cancel(job->id);
        EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
        SchedulingTestAccess::finishScheduler(job, ErrorCode::Cancelled);
        EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
        job=InferenceScheduler::instance().submit(request, streaming);
        EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
        SchedulingTestAccess::finishScheduler(job, ErrorCode::InvalidRequest);
        EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
    }
    ModelManager::reset();
}

TEST(ModelSchedulingTest, StoppedSchedulerRejectsWithoutDemandAndShutdownDrainsAcceptedWork)
{
    ModelManager::reset();
    std::string error;
    nlohmann::json config={
        {"model", "stopped-demand"}, {"provider", "llama"}, {"ranking", 1},
        {"context_window", 4096}, {"max_tokens", 16},
        {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
    };
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    std::shared_ptr<EngineDemand> engine=std::make_shared<EngineDemand>(modelDemand("stopped-demand"), 4);
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    scheduler.shutdown();
    StopScheduler cleanup;
    for(bool streaming:{false, true})
    {
        CompletionRequest request;
        request.model="stopped-demand";
        request.max_tokens=1;
        std::shared_ptr<InferenceJob> rejected=scheduler.submit(request, streaming);
        EXPECT_TRUE(rejected->complete.load());
        EXPECT_EQ(rejected->result, ErrorCode::Cancelled);
        EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
        // Also clean up the pre-fix accepted request during the red run.
        SchedulingTestAccess::finishScheduler(rejected, ErrorCode::Cancelled);
        SchedulingTestAccess::acceptWithoutWorkers();
        std::shared_ptr<InferenceJob> accepted=scheduler.submit(request, streaming);
        EXPECT_FALSE(accepted->complete.load());
        EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
        scheduler.shutdown();
        EXPECT_TRUE(accepted->complete.load());
        EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
        EXPECT_TRUE(scheduler.getActiveJobs().empty());
    }
    ModelManager::reset();
}

TEST(ModelSchedulingTest, WorkerShutdownDrainsEngineDemandAndPreservesEarlierSchedulerWork)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "shutdown");
    std::shared_ptr<SchedulingRequest> early=SchedulingRequest::accept("shutdown");
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> running=std::make_shared<SlotJob>();
    running->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(running), ErrorCode::Success);
    SchedulingTestAccess::dequeue(*engine);
    SchedulingTestAccess::occupy(*engine, running);
    std::shared_ptr<SlotJob> waiting=std::make_shared<SlotJob>();
    waiting->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(waiting), ErrorCode::Success);
    int ended=0;
    running->onFinish=waiting->onFinish=[&](ErrorCode code)
    {
        ++ended;
        EXPECT_EQ(code, ErrorCode::ModelNotLoaded);
    };
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 2u);
    SchedulingTestAccess::stopWorker(*engine);
    EXPECT_EQ(ended, 2);
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
    std::unique_ptr<SlotEngine> replacement=SchedulingTestAccess::engine(2, gpu, "shutdown");
    EXPECT_EQ(replacement->schedulingSnapshot().capacity, 2u);
    EXPECT_EQ(replacement->schedulingSnapshot().waitingRequests, 1u);
    early->cancelWaiting();
    EXPECT_EQ(replacement->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingLifecycleTest, BothSchedulerResponsePathsShareEngineOwnershipAndCancellation)
{
    ModelManager::reset();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({
        {"model", "handoff-paths"}, {"provider", "llama"}, {"ranking", 1},
        {"context_window", 4096}, {"max_tokens", 16},
        {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
    }, error))<<error;
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "handoff-paths");
    std::unique_ptr<SlotEngine> other=SchedulingTestAccess::engine(2, gpu, "handoff-other");
    SchedulingTestAccess::acceptWithoutWorkers();
    StopScheduler cleanup;
    std::vector<int32_t> prompt{1};
    for(bool streaming:{false, true})
    {
        CompletionRequest request;
        request.model="handoff-paths";
        request.max_tokens=1;
        std::shared_ptr<InferenceJob> job=InferenceScheduler::instance().submit(request, streaming);
        std::shared_ptr<SlotJob> generation=std::make_shared<SlotJob>();
        generation->promptTokens=&prompt;
        generation->jobId=job->id;
        generation->scheduling=job->scheduling;
        std::shared_ptr<SlotJob> library=std::make_shared<SlotJob>();
        library->promptTokens=&prompt;
        SchedulingTestAccess::leaveTokenizer(job);
        ASSERT_EQ(engine->submit(library), ErrorCode::Success);
        ASSERT_EQ(engine->submit(generation), ErrorCode::Success);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 2u);
        EXPECT_EQ(SchedulingTestAccess::dequeue(*engine), library);
        SchedulingTestAccess::occupy(*engine, library);
        EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
        SchedulingTestAccess::release(*engine, ErrorCode::Success);
        EXPECT_EQ(SchedulingTestAccess::dequeue(*engine), generation);
        SchedulingTestAccess::occupy(*engine, generation);
        InferenceScheduler::instance().cancel(job->id);
        // Cancellation of running work cannot advertise a free slot early.
        EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
        SchedulingTestAccess::release(*engine, ErrorCode::Cancelled);
        SchedulingTestAccess::finishScheduler(job, ErrorCode::Cancelled);
        EXPECT_TRUE(job->complete.load());
        EXPECT_EQ(job->result, ErrorCode::Cancelled);
        if(streaming)
        {
            EXPECT_TRUE(job->channel->isDone());
            EXPECT_EQ(job->channel->getResult(), ErrorCode::Cancelled);
        }
        EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);

        job=InferenceScheduler::instance().submit(request, streaming);
        generation=std::make_shared<SlotJob>();
        generation->promptTokens=&prompt;
        generation->scheduling=job->scheduling;
        InferenceScheduler::instance().cancel(job->id);
        EXPECT_EQ(engine->submit(generation), ErrorCode::Cancelled);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
        SchedulingTestAccess::finishScheduler(job, ErrorCode::Cancelled);
        EXPECT_EQ(other->schedulingSnapshot().waitingRequests, 0u);
        EXPECT_EQ(other->schedulingSnapshot().busySlots, 0u);
    }
    ModelManager::reset();
}

TEST(ModelSchedulingLifecycleTest, ProductionHandoffTransfersDemandForBothResponsePaths)
{
    ModelRuntime::reset();
    std::unique_ptr<llama_model, decltype(&llama_model_free)> vocabulary=schedulingVocabulary();
    ASSERT_TRUE(vocabulary);
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({
        {"model", "production-handoff"}, {"provider", "llama"}, {"mode", "chat"}, {"ranking", 1},
        {"context_window", 128}, {"max_tokens", 8},
        {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
    }, error))<<error;
    std::timed_mutex gpu;
    std::shared_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "production-handoff");
    SchedulingTestAccess::vocabulary(*engine, vocabulary.get());
    SchedulingTestAccess::install("production-handoff", engine);
    struct ResetRuntime {
        ~ResetRuntime() { ModelRuntime::reset(); }
    } resetRuntime;
    SchedulingTestAccess::acceptWithoutWorkers();
    StopScheduler cleanup;
    AcceleratorQueue queue;
    for(bool streaming:{false, true})
    {
        for(ErrorCode result:{ErrorCode::Success, ErrorCode::Cancelled})
        {
            SCOPED_TRACE(streaming);
            SCOPED_TRACE(static_cast<int>(result));
            CompletionRequest request;
            request.model="production-handoff";
            request.max_tokens=8;
            request.cache_prompt=false;
            std::shared_ptr<InferenceJob> job=InferenceScheduler::instance().submit(request, streaming);
            job->tokens={3};
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
            SchedulingTestAccess::handOff(queue, job);
            ASSERT_EQ(queue.handed.size(), 1u)<<job->errorDetail;
            std::shared_ptr<LlamaGeneration> generation=queue.handed.front().generation;
            EXPECT_EQ(generation->scheduling, job->scheduling);
            EXPECT_EQ(generation->jobId, job->id);
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
            EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
            EXPECT_EQ(job->stage.load(), InferenceStage::WaitingAccelerator);

            std::shared_ptr<SlotJob> library=std::make_shared<SlotJob>();
            library->promptTokens=&job->tokens;
            EXPECT_EQ(engine->submit(library), ErrorCode::Success);
            EXPECT_EQ(library->jobId, 0u);
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 2u);
            EXPECT_EQ(SchedulingTestAccess::dequeue(*engine), generation);
            SchedulingTestAccess::occupy(*engine, generation);
            generation->onStart();
            EXPECT_EQ(job->stage.load(), InferenceStage::Inferring);
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
            EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
            if(result==ErrorCode::Cancelled)
            {
                InferenceScheduler::instance().cancel(job->id);
                EXPECT_TRUE(generation->shouldAbort());
                EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
            }
            else
                EXPECT_FALSE(generation->onToken(3));
            SchedulingTestAccess::release(*engine, result);
            EXPECT_FALSE(job->complete.load());
            SchedulingTestAccess::completeHanded(queue);
            EXPECT_TRUE(queue.handed.empty());
            EXPECT_TRUE(job->complete.load());
            EXPECT_EQ(job->result, result);
            if(result==ErrorCode::Success)
                EXPECT_EQ(job->reply.content, "a");
            if(streaming)
            {
                EXPECT_TRUE(job->channel->isDone());
                EXPECT_EQ(job->channel->getResult(), result);
                ChatDelta delta;
                std::string content;
                while(job->channel->pop(delta))
                    content+=delta.content;
                EXPECT_EQ(content, result==ErrorCode::Success?"a":"");
            }
            EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
            EXPECT_TRUE(SchedulingTestAccess::withdraw(*engine, library.get()));
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
        }
    }
}

TEST(ModelSchedulingLifecycleTest, RealWorkerKeepsPausedWaitingDemandUntilCancelled)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "paused-worker");
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> inspected{false};
    job->shouldAbort=[&]()
    {
        inspected=true;
        return cancelled.load();
    };
    std::promise<ErrorCode> ended;
    job->onFinish=[&](ErrorCode code)
    {
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
        EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
        ended.set_value(code);
    };
    ComputeGate::instance().close("worker admission rendezvous");
    EXPECT_EQ(engine->submit(job), ErrorCode::Success);
    SchedulingTestAccess::launchWorker(*engine);
    EXPECT_TRUE(rendezvous([&]() { return inspected.load(); }));
    // Admission now selects requests after the gate and compute lock open.
    EXPECT_FALSE(SchedulingTestAccess::queueEmpty(*engine));
    SchedulingSnapshot paused=engine->schedulingSnapshot();
    EXPECT_EQ(paused.waitingRequests, 1u);
    EXPECT_EQ(paused.busySlots, 0u);
    EXPECT_FALSE(paused.estimatedWaitMs.has_value());
    cancelled=true;
    ComputeGate::instance().open();
    std::future<ErrorCode> result=ended.get_future();
    EXPECT_EQ(result.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    engine->stop();
    EXPECT_EQ(result.get(), ErrorCode::Cancelled);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingLifecycleTest, TokenizerLoadFailureAndUnavailableHandoffReleaseAcceptedDemand)
{
    ModelRuntime::reset();
    ModelManager::reset();
    const nlohmann::json config={
        {"model", "scheduler-failures"}, {"provider", "llama"}, {"ranking", 1},
        {"context_window", 4096}, {"max_tokens", 16},
        {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
    };
    std::shared_ptr<EngineDemand> observed=std::make_shared<EngineDemand>(modelDemand("scheduler-failures"), 1);
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    StopScheduler cleanup;
    for(bool streaming:{false, true})
    {
        std::string error;
        ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
        SchedulingTestAccess::acceptWithoutWorkers();
        CompletionRequest request;
        request.model="scheduler-failures";
        request.max_tokens=1;
        std::shared_ptr<InferenceJob> job=scheduler.submit(request, streaming);
        EXPECT_EQ(observed->snapshot().waitingRequests, 1u);
        // Disappear before the real tokenizer's load, without model/backend work.
        ASSERT_TRUE(ModelManager::instance().removeModel(request.model));
        SchedulingTestAccess::launchTokenizer();
        {
            std::unique_lock<std::mutex> lock(job->completionMutex);
            EXPECT_TRUE(job->completionCv.wait_for(lock, std::chrono::seconds(5),
                [&]() { return job->complete.load(); }));
        }
        scheduler.shutdown();
        EXPECT_EQ(job->result, ErrorCode::ModelNotFound);
        EXPECT_EQ(observed->snapshot().waitingRequests, 0u);
        EXPECT_EQ(observed->snapshot().busySlots, 0u);
        if(streaming)
        {
            EXPECT_TRUE(job->channel->isDone());
            EXPECT_EQ(job->channel->getResult(), ErrorCode::ModelNotFound);
        }

        ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
        SchedulingTestAccess::acceptWithoutWorkers();
        job=scheduler.submit(request, streaming);
        EXPECT_EQ(observed->snapshot().waitingRequests, 1u);
        SchedulingTestAccess::handOffWithoutEngine(job);
        EXPECT_TRUE(job->complete.load());
        EXPECT_EQ(job->result, ErrorCode::ModelNotLoaded);
        EXPECT_EQ(observed->snapshot().waitingRequests, 0u);
        scheduler.shutdown();
        ModelManager::reset();
    }
    ModelRuntime::reset();
}

TEST(ModelSchedulingLifecycleTest, RealWorkerAccountsComputeTransitAndPreparationFailures)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(4, gpu, "blocked-worker");
    std::vector<int32_t> prompt{1};
    std::atomic<int> ended{0};
    for(int i=0; i<2; ++i)
    {
        std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
        job->promptTokens=&prompt; // zero test context forces real start() rejection
        job->onFinish=[&](ErrorCode code)
        {
            EXPECT_EQ(code, ErrorCode::GenerationError);
            EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
            ++ended;
        };
        ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    }
    gpu.lock();
    SchedulingTestAccess::launchWorker(*engine);
    // Spare slots would otherwise permit zero without history. Rendezvous on
    // the real worker observing the held compute mutex, not elapsed time.
    EXPECT_TRUE(rendezvous([&]() { return !engine->schedulingSnapshot().estimatedWaitMs.has_value(); }));
    EXPECT_FALSE(SchedulingTestAccess::queueEmpty(*engine));
    SchedulingSnapshot blocked=engine->schedulingSnapshot();
    EXPECT_EQ(blocked.capacity, 4u);
    EXPECT_EQ(blocked.busySlots, 0u);
    EXPECT_EQ(blocked.waitingRequests, 2u);
    EXPECT_FALSE(blocked.estimatedWaitMs.has_value());
    gpu.unlock();
    EXPECT_TRUE(rendezvous([&]() { return ended.load()==2; }));
    engine->stop();
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingLifecycleTest, DirectRunTimeoutAndCompletionReleaseDemandAndDetachCallbacks)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "run-lifecycle");
    std::vector<int32_t> prompt{1};
    SlotJob job;
    job.promptTokens=&prompt;
    std::future<ErrorCode> result=std::async(std::launch::async, [&]()
    {
        return engine->run(job, nullptr, std::chrono::milliseconds(1));
    });
    EXPECT_EQ(result.get(), ErrorCode::ServerOverloaded);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    EXPECT_FALSE(job.onStart);
    EXPECT_FALSE(job.onFinish);

    result=std::async(std::launch::async, [&]() { return engine->run(job); });
    const bool queued=rendezvous([&]() { return !SchedulingTestAccess::queueEmpty(*engine); });
    EXPECT_TRUE(queued);
    if(queued)
    {
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
        std::shared_ptr<SlotJob> submitted=SchedulingTestAccess::dequeue(*engine);
        SchedulingTestAccess::endQueued(submitted, ErrorCode::Cancelled);
    }
    EXPECT_EQ(result.get(), ErrorCode::Cancelled);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    EXPECT_FALSE(job.onStart);
    EXPECT_FALSE(job.onFinish);
}

TEST(ModelSchedulingLifecycleTest, ConcurrentHandoffAndAcquisitionSnapshotsConserveAcceptedDemand)
{
    constexpr uint64_t count=32;
    std::shared_ptr<EngineDemand> engine=std::make_shared<EngineDemand>(modelDemand("concurrent"), count);
    std::vector<std::shared_ptr<SchedulingRequest>> requests;
    for(uint64_t i=0; i<count; ++i)
        requests.push_back(SchedulingRequest::accept("concurrent"));
    std::promise<void> proceed;
    std::shared_future<void> ready=proceed.get_future().share();
    std::atomic<bool> acquired{false};
    std::thread worker([&]()
    {
        ready.wait();
        for(const std::shared_ptr<SchedulingRequest> &request:requests)
        {
            EXPECT_TRUE(request->handOff(engine));
            EXPECT_TRUE(request->acquire());
        }
        acquired=true;
    });
    EXPECT_EQ(engine->snapshot().waitingRequests, count);
    // Observe throughout both transitions; the final state is checked as well.
    size_t observations=0;
    proceed.set_value();
    do
    {
        SchedulingSnapshot snapshot=engine->snapshot();
        EXPECT_EQ(snapshot.capacity, count);
        EXPECT_LE(snapshot.busySlots, count);
        EXPECT_EQ(snapshot.busySlots+snapshot.waitingRequests, count);
        ++observations;
    } while(!acquired.load());
    worker.join();
    EXPECT_GT(observations, 0u);
    EXPECT_EQ(engine->snapshot().busySlots, count);
    EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
    requests.clear();
    EXPECT_EQ(engine->snapshot().busySlots, 0u);
}

TEST(ModelSchedulingLifecycleTest, RuntimeSnapshotsCopyLiveGenerationAndUnloadOmitsScheduling)
{
    ModelRuntime::reset();
    ModelManager::reset();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({
        {"model", "runtime-scheduling"}, {"provider", "llama"}, {"mode", "chat"},
        {"context_window", 4096}, {"max_tokens", 16}
    }, error))<<error;
    std::timed_mutex gpu;
    int64_t timeMs=0;
    auto now=[&]() { return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs)); };
    std::shared_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "runtime-scheduling", now);
    SchedulingTestAccess::install("runtime-scheduling", engine);
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> active;
    for(int i=0; i<4; ++i)
    {
        active=std::make_shared<SlotJob>();
        active->promptTokens=&prompt;
        ASSERT_EQ(engine->submit(active), ErrorCode::Success);
        SchedulingTestAccess::dequeue(*engine);
        SchedulingTestAccess::occupy(*engine, active);
        if(i<3)
        {
            timeMs+=100;
            SchedulingTestAccess::release(*engine, ErrorCode::Success);
        }
    }
    std::shared_ptr<SchedulingRequest> early=SchedulingRequest::accept("runtime-scheduling");
    std::optional<LoadedModel> single=ModelRuntime::instance().getModelState("runtime-scheduling");
    std::vector<LoadedModel> all=ModelRuntime::instance().getModelStates();
    ASSERT_TRUE(single.has_value());
    ASSERT_TRUE(single->scheduling.has_value());
    ASSERT_EQ(all.size(), 1u);
    ASSERT_TRUE(all[0].scheduling.has_value());
    EXPECT_FALSE(single->engine);
    EXPECT_FALSE(all[0].engine);
    EXPECT_EQ(single->scheduling->capacity, 1u);
    EXPECT_EQ(single->scheduling->busySlots, 1u);
    EXPECT_EQ(single->scheduling->waitingRequests, 1u);
    EXPECT_EQ(single->scheduling->estimatedWaitMs, 100u);
    EXPECT_EQ(all[0].scheduling->capacity, 1u);
    EXPECT_EQ(all[0].scheduling->busySlots, 1u);
    EXPECT_EQ(all[0].scheduling->waitingRequests, 1u);
    EXPECT_EQ(all[0].scheduling->estimatedWaitMs, 100u);
    SchedulingTestAccess::stopWorker(*engine);
    EXPECT_EQ(ModelRuntime::instance().unloadModel("runtime-scheduling"), ErrorCode::Success);
    EXPECT_FALSE(ModelRuntime::instance().getModelState("runtime-scheduling")->scheduling.has_value());
    EXPECT_FALSE(ModelRuntime::instance().getModelStates()[0].scheduling.has_value());
    EXPECT_EQ(single->scheduling->busySlots, 1u); // earlier observations remain plain values

    std::shared_ptr<SlotEngine> replacement=SchedulingTestAccess::engine(2, gpu, "runtime-scheduling", now);
    SchedulingTestAccess::install("runtime-scheduling", replacement);
    std::optional<LoadedModel> reloaded=ModelRuntime::instance().getModelState("runtime-scheduling");
    ASSERT_TRUE(reloaded->scheduling.has_value());
    EXPECT_EQ(reloaded->scheduling->capacity, 2u);
    EXPECT_EQ(reloaded->scheduling->busySlots, 0u);
    EXPECT_EQ(reloaded->scheduling->waitingRequests, 1u);
    EXPECT_EQ(reloaded->scheduling->estimatedWaitMs, 0u);
    for(int i=0; i<2; ++i)
    {
        active=std::make_shared<SlotJob>();
        active->promptTokens=&prompt;
        ASSERT_EQ(replacement->submit(active), ErrorCode::Success);
        SchedulingTestAccess::dequeue(*replacement);
        SchedulingTestAccess::occupy(*replacement, active, i);
    }
    EXPECT_FALSE(ModelRuntime::instance().getModelState("runtime-scheduling")->scheduling->estimatedWaitMs.has_value());
    SchedulingTestAccess::stopWorker(*replacement);
    EXPECT_EQ(replacement->schedulingSnapshot().waitingRequests, 1u);
    early->cancelWaiting();
    EXPECT_EQ(replacement->schedulingSnapshot().waitingRequests, 0u);
    ModelRuntime::reset();
}

TEST(ModelSchedulingLifecycleTest, LiveEmbeddingEngineOmitsSchedulingAndPreservesLegacySlots)
{
    ModelRuntime::reset();
    ModelManager::reset();
    std::timed_mutex gpu;
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({
        {"model", "embedding-scheduling"}, {"provider", "llama"}, {"mode", "embedding"},
        {"context_window", 4096}, {"max_tokens", 16}
    }, error))<<error;
    std::shared_ptr<SlotEngine> engine=SchedulingTestAccess::engine(2, gpu, "embedding-scheduling");
    SchedulingTestAccess::install("embedding-scheduling", engine);
    SchedulingTestAccess::publish(*engine);

    const std::optional<LoadedModel> single=ModelRuntime::instance().getModelState("embedding-scheduling");
    const std::vector<LoadedModel> all=ModelRuntime::instance().getModelStates();
    ASSERT_TRUE(single.has_value());
    ASSERT_EQ(all.size(), 1u);
    for(const LoadedModel *snapshot:{&*single, &all[0]})
    {
        EXPECT_FALSE(snapshot->scheduling.has_value());
        EXPECT_FALSE(snapshot->engine);
        EXPECT_EQ(snapshot->slots.size(), 2u);
        const nlohmann::json json=server::loadedModelToJson(*snapshot);
        EXPECT_FALSE(json.contains("scheduling"));
        ASSERT_TRUE(json.contains("slots"));
        ASSERT_EQ(json.at("slots").size(), 2u);
        EXPECT_EQ(json.at("slots").at(0).at("state"), "idle");
        EXPECT_TRUE(json.at("slots").at(0).at("job_id").is_null());
        EXPECT_EQ(json.at("slots").at(0).at("tokens_used"), 0);
    }
    EXPECT_EQ(engine->schedulingSnapshot().capacity, 2u);
    ModelRuntime::reset();
    ModelManager::reset();
}

// A monotonic clock controlled by the test; no sleeping or backend timing.
class ModelSchedulingEstimatorTest : public ::testing::Test {
protected:
    int64_t timeMs=0;
    std::shared_ptr<EngineDemand> engine;

    void SetUp() override
    {
        ComputeGate::instance().open();
        engine=makeEngine("estimate", 1);
    }

    void TearDown() override { ComputeGate::instance().open(); }

    std::shared_ptr<EngineDemand> makeEngine(const std::string &model, uint64_t capacity)
    {
        return std::make_shared<EngineDemand>(modelDemand(model), capacity, [this]()
        {
            return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
        });
    }

    std::shared_ptr<SchedulingRequest> start(const std::string &profile="plain")
    {
        std::shared_ptr<SchedulingRequest> job=engine->accept(profile);
        EXPECT_TRUE(job->acquire());
        return job;
    }

    void train(int samples=3, int duration=100, bool success=true)
    {
        for(int i=0; i<samples; ++i)
        {
            std::shared_ptr<SchedulingRequest> job=start();
            timeMs+=duration;
            job->finish(success);
        }
    }
};

TEST_F(ModelSchedulingEstimatorTest, IdleColdAndEarlyStagesHaveDistinctMeaning)
{
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 0u);
    std::shared_ptr<SchedulingRequest> early=SchedulingRequest::accept("estimate");
    EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 0u);
    std::shared_ptr<SchedulingRequest> running=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    std::shared_ptr<SchedulingRequest> queued=engine->accept("plain");
    EXPECT_EQ(engine->snapshot().waitingRequests, 2u);
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    queued->cancelWaiting();
    running->finish();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 0u);
    early->cancelWaiting();
    engine=makeEngine("zero-capacity", 0);
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
}

TEST_F(ModelSchedulingEstimatorTest, ParallelQueueSimulationAndLateActiveRequestsStayPositive)
{
    engine=makeEngine("parallel-estimate", 4);
    std::vector<std::shared_ptr<SchedulingRequest>> running;
    for(int i=0; i<4; ++i)
        running.push_back(start());
    timeMs+=100;
    for(const std::shared_ptr<SchedulingRequest> &job:running)
        job->finish(true);
    running.clear();
    for(int i=0; i<4; ++i)
        running.push_back(start());
    timeMs+=25;
    std::vector<std::shared_ptr<SchedulingRequest>> queued;
    for(int i=0; i<2; ++i)
        queued.push_back(engine->accept("plain"));
    SchedulingSnapshot snapshot=engine->snapshot();
    EXPECT_EQ(snapshot.capacity, 4u);
    EXPECT_EQ(snapshot.busySlots, 4u);
    EXPECT_EQ(snapshot.waitingRequests, 2u);
    EXPECT_EQ(snapshot.estimatedWaitMs, 75u);
    for(int i=0; i<2; ++i)
        queued.push_back(engine->accept("plain"));
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 175u);
    timeMs+=125; // age 150 > historical mean 100: residual floor is 25.
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 125u);
    queued.back()->cancelWaiting();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 25u);
    running.back()->finish();
    EXPECT_TRUE(queued.front()->acquire());
    EXPECT_EQ(engine->snapshot().busySlots, 4u);
    EXPECT_EQ(engine->snapshot().waitingRequests, 2u);
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 25u);
}

TEST_F(ModelSchedulingEstimatorTest, MinimumSuccessfulSamplesBoundAndFreshness)
{
    train(2, 10);
    train(3, 10, false); // failed/cancelled service is not a normal sample.
    std::shared_ptr<SchedulingRequest> active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    timeMs+=10;
    active->finish(true);
    active=start();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 10u);
    active->finish();
    train(40, 100); // all earlier durations must fall out of the 32-entry bound.
    active=start();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 100u);
    timeMs+=60001;
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    train(2, 100); // only two fresh samples remain.
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
}

TEST_F(ModelSchedulingEstimatorTest, PauseExclusiveContentionAndStopInvalidateService)
{
    ComputeGate::instance().close("idle admission paused");
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    ComputeGate::instance().open();
    train();
    std::shared_ptr<SchedulingRequest> active=start();
    ComputeGate::instance().close("deterministic estimator test");
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    ComputeGate::instance().open(); // no worker step/poll required during pause.
    timeMs+=100;
    active->finish(true);
    train(2);
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    timeMs+=100;
    active->finish(true);
    active=start();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 100u);
    engine->beginExclusive();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    engine->endExclusive();
    timeMs+=100;
    active->finish(true);
    train(2);
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    engine->computeBlocked(true);
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    engine->computeBlocked(false);
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 0u);
    // Gate can close between worker's waitOpen and slot acquisition.
    ComputeGate::instance().close("admission race");
    active=start();
    ComputeGate::instance().open();
    timeMs+=100;
    active->finish(true);
    train(2);
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    engine->stop();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
}

TEST_F(ModelSchedulingEstimatorTest, ProfilesBatchOccupancyAndReplacementRequireComparableHistory)
{
    train();
    std::shared_ptr<SchedulingRequest> active=start();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 100u);
    std::shared_ptr<SchedulingRequest> changed=engine->accept("different prompt or sampling settings");
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    changed->cancelWaiting();
    active->finish();
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    train();
    active=start(""); // unsupported cost profile invalidates historical settings.
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    train();
    std::shared_ptr<ModelDemand> model=modelDemand("estimate");
    engine=std::make_shared<EngineDemand>(model, 1, [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    engine=makeEngine("mixed-cost-batch", 2);
    std::shared_ptr<SchedulingRequest> unsupported=start("");
    std::shared_ptr<SchedulingRequest> comparable=start();
    timeMs+=100;
    unsupported->finish();
    comparable->finish(true); // its service overlapped an unsupported cost profile.
    std::vector<std::shared_ptr<SchedulingRequest>> cleanBatch{start(), start()};
    timeMs+=100;
    for(const std::shared_ptr<SchedulingRequest> &job:cleanBatch)
        job->finish(true);
    cleanBatch={start(), start()};
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value()); // only two comparable samples.
    cleanBatch.clear();
    engine=makeEngine("batch-occupancy", 4);
    train(); // solo history cannot predict saturated continuous batching.
    std::vector<std::shared_ptr<SchedulingRequest>> batch;
    for(int i=0; i<4; ++i)
        batch.push_back(start());
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    batch.clear();
    engine=makeEngine("bounded-queue", 1);
    train();
    active=start();
    std::vector<std::shared_ptr<SchedulingRequest>> backlog;
    for(int i=0; i<257; ++i)
        backlog.push_back(engine->accept("plain"));
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    backlog.back()->cancelWaiting();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 25700u);
}

TEST_F(ModelSchedulingEstimatorTest, OtherEnginesInvalidateSharedComputeSamples)
{
    train();
    std::shared_ptr<SchedulingRequest> active=start();
    std::shared_ptr<EngineDemand> other=makeEngine("other-shared", 1);
    EXPECT_FALSE(other->snapshot().estimatedWaitMs.has_value());
    std::shared_ptr<SchedulingRequest> overlap=other->accept("plain");
    EXPECT_TRUE(overlap->acquire());
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    timeMs+=100;
    active->finish(true);
    overlap->finish(true); // started during contention, finishes after the other engine.
    // Train the second engine, whose acquisition observed the new overlap epoch.
    engine=other;
    train(2);
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    timeMs+=100;
    active->finish(true);
    active=start();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 100u);
}

TEST_F(ModelSchedulingEstimatorTest, ActualEngineLifecycleSamplesLibraryAndSchedulerService)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "engine-service", [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    std::vector<int32_t> prompt{1, 2};
    std::shared_ptr<SlotJob> active;
    for(int i=0; i<4; ++i)
    {
        active=std::make_shared<SlotJob>();
        active->promptTokens=&prompt;
        if(i%2)
            active->scheduling=SchedulingRequest::accept("engine-service");
        ASSERT_EQ(local->submit(active), ErrorCode::Success);
        timeMs+=1000; // submission/queue time must never become slot-service time.
        EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active); // in transit still queued.
        if(i==3)
        {
            EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 100u);
            break;
        }
        SchedulingTestAccess::occupy(*local, active);
        timeMs+=100;
        SchedulingTestAccess::release(*local, ErrorCode::Success);
    }
    SchedulingTestAccess::occupy(*local, active);
    timeMs+=20;
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 80u);
    // A job can be removed from m_queue before slot acquisition; simulation keeps it.
    std::shared_ptr<SlotJob> transit=std::make_shared<SlotJob>();
    transit->promptTokens=&prompt;
    ASSERT_EQ(local->submit(transit), ErrorCode::Success);
    SchedulingTestAccess::dequeue(*local);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 180u);
    SchedulingTestAccess::endQueued(transit, ErrorCode::Cancelled);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 80u);
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);

    std::future<bool> exclusive=std::async(std::launch::async, [&]()
    {
        return SchedulingTestAccess::exclusive(*local, [&]()
        {
            EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
        });
    });
    std::function<void()> task=SchedulingTestAccess::takeExclusive(*local);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    task();
    EXPECT_TRUE(exclusive.get());
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 0u);
    local->stop();
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
}

TEST_F(ModelSchedulingEstimatorTest, ActualRequestProfilesRejectUnmodelledCostsAndSettingsChanges)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "profiles");
    std::vector<int32_t> prompt{1, 2};
    SlotJob job;
    job.promptTokens=&prompt;
    const std::string plain=SchedulingTestAccess::profile(*local, job);
    ASSERT_FALSE(plain.empty());
    job.cachePrompt=true;
    EXPECT_TRUE(SchedulingTestAccess::profile(*local, job).empty());
    job.cachePrompt=false;
    job.lora.adapters.push_back(nullptr);
    EXPECT_TRUE(SchedulingTestAccess::profile(*local, job).empty());
    job.lora.adapters.clear();
    MultimodalPrompt multimodal;
    job.multimodal=&multimodal;
    EXPECT_TRUE(SchedulingTestAccess::profile(*local, job).empty());
    job.multimodal=nullptr;
    job.maxTokens=20;
    EXPECT_NE(SchedulingTestAccess::profile(*local, job), plain);
    job.maxTokens=0;
    prompt.push_back(3);
    EXPECT_NE(SchedulingTestAccess::profile(*local, job), plain);
}

TEST_F(ModelSchedulingEstimatorTest, ActualPrioritiesInvalidateMixedExecutionHistory)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "priority-service", [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    std::vector<int32_t> prompt{1, 2};
    auto submit=[&](int32_t priority)
    {
        std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
        job->promptTokens=&prompt;
        job->priority=priority;
        EXPECT_EQ(local->submit(job), ErrorCode::Success);
        return job;
    };
    auto train=[&](int count)
    {
        for(int i=0; i<count; ++i)
        {
            std::shared_ptr<SlotJob> job=submit(7);
            EXPECT_EQ(SchedulingTestAccess::dequeue(*local), job);
            SchedulingTestAccess::occupy(*local, job);
            timeMs+=100;
            SchedulingTestAccess::release(*local, ErrorCode::Success);
        }
    };
    train(3);
    std::shared_ptr<SlotJob> active=submit(7);
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    timeMs+=20;
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 80u);
    std::shared_ptr<SlotJob> urgent=submit(-5);
    EXPECT_EQ(local->schedulingSnapshot().waitingRequests, 1u);
    EXPECT_EQ(local->schedulingSnapshot().busySlots, 1u);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    EXPECT_TRUE(SchedulingTestAccess::withdraw(*local, urgent.get()));
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    SchedulingTestAccess::release(*local, ErrorCode::Success);
    train(2);
    active=submit(7);
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
    train(1);
    active=submit(7);
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 100u);
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
}

TEST_F(ModelSchedulingEstimatorTest, LiveHostCacheChangesInvalidateExecutionHistory)
{
    ModelRuntime::reset();
    ModelRuntime &runtime=ModelRuntime::instance();
    std::timed_mutex gpu;
    std::shared_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "cache-service", [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    SchedulingTestAccess::runtimeSessionCache(*local);
    SchedulingTestAccess::install("cache-service", local);
    struct ResetRuntime {
        ~ResetRuntime() { ModelRuntime::reset(); }
    } resetRuntime;
    std::vector<int32_t> prompt{1, 2};
    auto submit=[&]()
    {
        std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
        job->promptTokens=&prompt;
        EXPECT_EQ(local->submit(job), ErrorCode::Success);
        return job;
    };
    auto train=[&](int count)
    {
        for(int i=0; i<count; ++i)
        {
            std::shared_ptr<SlotJob> job=submit();
            EXPECT_EQ(SchedulingTestAccess::dequeue(*local), job);
            SchedulingTestAccess::occupy(*local, job);
            timeMs+=100;
            SchedulingTestAccess::release(*local, ErrorCode::Success);
        }
    };
    train(3);
    std::shared_ptr<SlotJob> active=submit();
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 100u);
    // Enable and disable between polls and admissions: old and active samples
    // must remain invalid even though the setting is back to its original value.
    runtime.setSessionCacheRamCap(1024);
    runtime.setSessionCacheRamCap(0);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    timeMs+=100;
    SchedulingTestAccess::release(*local, ErrorCode::Success);
    train(2);
    active=submit();
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
    train(1);
    active=submit();
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 100u);
    runtime.setSessionCacheRamCap(0); // No change preserves comparable history.
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 100u);
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
    runtime.setSessionCacheRamCap(1024);
    train(3);
    active=submit();
    EXPECT_TRUE(SchedulingTestAccess::profile(*local, *active).empty());
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    EXPECT_EQ(local->schedulingSnapshot().busySlots, 1u);
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
}

TEST_F(ModelSchedulingEstimatorTest, QueuedBeforeHostCacheEnableCannotTrainSupportedHistory)
{
    ModelRuntime::reset();
    ModelRuntime &runtime=ModelRuntime::instance();
    std::timed_mutex gpu;
    std::shared_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "queued-cache-service", [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    SchedulingTestAccess::runtimeSessionCache(*local);
    SchedulingTestAccess::install("queued-cache-service", local);
    struct ResetRuntime {
        ~ResetRuntime() { ModelRuntime::reset(); }
    } resetRuntime;
    std::vector<int32_t> prompt{1, 2};
    std::vector<std::shared_ptr<SlotJob>> accepted;
    for(int i=0; i<4; ++i)
    {
        std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
        job->promptTokens=&prompt;
        ASSERT_EQ(local->submit(job), ErrorCode::Success);
        accepted.push_back(job);
    }
    runtime.setSessionCacheRamCap(1024);
    EXPECT_TRUE(SchedulingTestAccess::profile(*local, *accepted.front()).empty());
    for(int i=0; i<3; ++i)
    {
        EXPECT_EQ(SchedulingTestAccess::dequeue(*local), accepted[i]);
        SchedulingTestAccess::occupy(*local, accepted[i]);
        EXPECT_EQ(local->schedulingSnapshot().waitingRequests, static_cast<uint64_t>(3-i));
        EXPECT_EQ(local->schedulingSnapshot().busySlots, 1u);
        timeMs+=100;
        SchedulingTestAccess::release(*local, ErrorCode::Success);
    }
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), accepted[3]);
    SchedulingTestAccess::occupy(*local, accepted[3]);
    const SchedulingSnapshot snapshot=local->schedulingSnapshot();
    EXPECT_EQ(snapshot.waitingRequests, 0u);
    EXPECT_EQ(snapshot.busySlots, 1u);
    EXPECT_FALSE(snapshot.estimatedWaitMs.has_value())
        <<"enabled host cache must keep delayed estimates unknown; got "<<snapshot.estimatedWaitMs.value_or(0);
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
    EXPECT_EQ(local->schedulingSnapshot().busySlots, 0u);
}

TEST_F(ModelSchedulingEstimatorTest, ProductionSamplerProfilesEnablePositiveServiceEstimate)
{
    std::unique_ptr<llama_model, decltype(&llama_model_free)> vocabulary=schedulingVocabulary();
    ASSERT_TRUE(vocabulary);
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "sampler-service", [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    SchedulingTestAccess::vocabulary(*local, vocabulary.get());
    CompletionRequest request;
    request.model="sampler-service";
    request.max_tokens=8;
    request.cache_prompt=false;
    request.temperature=0.5;
    ModelInfo info;
    info.maxOutputTokens=8;
    std::vector<int32_t> prompt{3};
    std::string output;
    Llama provider;
    auto prepare=[&]()
    {
        std::shared_ptr<LlamaGeneration> generation;
        EXPECT_EQ(provider.prepareGeneration(*local, request, info, prompt, std::nullopt, nullptr,
            output, nullptr, nullptr, nullptr, generation), ErrorCode::Success)<<provider.lastErrorDetail();
        return generation;
    };
    for(int i=0; i<3; ++i)
    {
        std::shared_ptr<LlamaGeneration> generation=prepare();
        ASSERT_TRUE(generation);
        ASSERT_TRUE(generation->sampler);
        EXPECT_TRUE(generation->sampler->valid());
        ASSERT_EQ(local->submit(generation), ErrorCode::Success);
        timeMs+=1000; // Only the controlled 100ms slot-service interval is a sample.
        EXPECT_EQ(SchedulingTestAccess::dequeue(*local), generation);
        SchedulingTestAccess::occupy(*local, generation);
        timeMs+=100;
        SchedulingTestAccess::release(*local, ErrorCode::Success);
    }
    std::shared_ptr<LlamaGeneration> active=prepare();
    ASSERT_TRUE(active);
    ASSERT_EQ(local->submit(active), ErrorCode::Success);
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    timeMs+=20;
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 80u);
    std::shared_ptr<LlamaGeneration> waiting=prepare();
    ASSERT_TRUE(waiting);
    ASSERT_EQ(local->submit(waiting), ErrorCode::Success);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 180u);
    EXPECT_EQ(local->schedulingSnapshot().waitingRequests, 1u);
    EXPECT_TRUE(SchedulingTestAccess::withdraw(*local, waiting.get()));

    // The constructor's resolved sampling settings participate in comparability.
    request.temperature=0.9;
    std::shared_ptr<LlamaGeneration> changed=prepare();
    ASSERT_TRUE(changed);
    EXPECT_NE(SchedulingTestAccess::profile(*local, *active),
        SchedulingTestAccess::profile(*local, *changed));
    ASSERT_EQ(local->submit(changed), ErrorCode::Success);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    EXPECT_TRUE(SchedulingTestAccess::withdraw(*local, changed.get()));
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
    EXPECT_EQ(local->schedulingSnapshot().waitingRequests, 0u);
    EXPECT_EQ(local->schedulingSnapshot().busySlots, 0u);
}

} // namespace arbiterAI
