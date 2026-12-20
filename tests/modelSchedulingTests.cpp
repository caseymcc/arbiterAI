#include "configTestSupport.h"
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelScheduling.h"
#include "arbiterAI/slotEngine.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

namespace arbiterAI
{

struct SchedulingTestAccess {
    static void acceptWithoutWorkers()
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        std::lock_guard<std::mutex> lock(scheduler.m_tokenizerMutex);
        scheduler.m_running=true;
    }

    static std::unique_ptr<SlotEngine> engine(int slots, std::timed_mutex &gpu, const std::string &model)
    {
        return std::unique_ptr<SlotEngine>(new SlotEngine(slots, gpu, modelDemand(model)));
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
    static void occupy(SlotEngine &engine, const std::shared_ptr<SlotJob> &job)
    {
        ASSERT_TRUE(engine.acquire(job));
        engine.m_slots[0].job=job;
        engine.m_slots[0].state=SlotEngine::SlotState::Prefill;
        engine.m_slots[0].startTime=std::chrono::steady_clock::now();
    }

    static void release(SlotEngine &engine, ErrorCode result)
    {
        engine.finish(engine.m_slots[0], result);
    }

    static void stopWorker(SlotEngine &engine)
    {
        engine.m_stopping=true;
        engine.workerLoop();
    }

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

struct StopScheduler {
    ~StopScheduler() { InferenceScheduler::instance().shutdown(); }
};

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

} // namespace arbiterAI
