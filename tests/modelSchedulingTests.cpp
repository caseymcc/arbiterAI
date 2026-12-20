#include "configTestSupport.h"
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/modelScheduling.h"
#include "arbiterAI/slotEngine.h"
#include "arbiterAI/providers/llama.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <future>

namespace arbiterAI
{

struct SchedulingTestAccess {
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

} // namespace arbiterAI
