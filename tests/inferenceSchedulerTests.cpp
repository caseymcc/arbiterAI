#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelRuntime.h"

#include <gtest/gtest.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <string>
#include <thread>

namespace arbiterAI
{

// ── TokenChannel ──────────────────────────────────────────────

TEST(TokenChannelTest, PushPopOrder)
{
    TokenChannel channel;

    channel.push(ChatDelta{"alpha"});
    channel.push(ChatDelta{"beta"});

    ChatDelta token;
    ASSERT_TRUE(channel.pop(token, std::chrono::milliseconds(100)));
    EXPECT_EQ(token.content, "alpha");

    ASSERT_TRUE(channel.pop(token, std::chrono::milliseconds(100)));
    EXPECT_EQ(token.content, "beta");
}

TEST(TokenChannelTest, PopDrainsAfterFinish)
{
    TokenChannel channel;

    channel.push(ChatDelta{"alpha"});
    channel.push(ChatDelta{"beta"});
    channel.finish(ErrorCode::Success);

    ChatDelta token;
    ASSERT_TRUE(channel.pop(token, std::chrono::milliseconds(100)));
    EXPECT_EQ(token.content, "alpha");

    ASSERT_TRUE(channel.pop(token, std::chrono::milliseconds(100)));
    EXPECT_EQ(token.content, "beta");

    EXPECT_FALSE(channel.pop(token, std::chrono::milliseconds(100)));
    EXPECT_TRUE(channel.isDone());
    EXPECT_EQ(channel.getResult(), ErrorCode::Success);
}

TEST(TokenChannelTest, PopTimeoutKeepsAlive)
{
    TokenChannel channel;

    // No tokens and not finished — pop times out but reports the
    // channel as still alive (caller uses this to send keepalives).
    ChatDelta token;
    EXPECT_TRUE(channel.pop(token, std::chrono::milliseconds(50)));
    EXPECT_TRUE(token.empty());
    EXPECT_FALSE(channel.isDone());
}

TEST(TokenChannelTest, FinishStoresResult)
{
    TokenChannel channel;

    channel.finish(ErrorCode::NetworkError);

    ChatDelta token;
    EXPECT_FALSE(channel.pop(token, std::chrono::milliseconds(100)));
    EXPECT_TRUE(channel.isDone());
    EXPECT_EQ(channel.getResult(), ErrorCode::NetworkError);
}

TEST(TokenChannelTest, CancelWakesConsumer)
{
    TokenChannel channel;

    std::thread canceller([&channel]()
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        channel.cancel();
    });

    ChatDelta token;
    bool alive=channel.pop(token, std::chrono::seconds(5));
    canceller.join();

    EXPECT_FALSE(alive);
    EXPECT_TRUE(channel.isCancelled());
}

TEST(TokenChannelTest, PushAfterCancelIsDropped)
{
    TokenChannel channel;

    channel.cancel();
    channel.push(ChatDelta{"alpha"});

    ChatDelta token;
    EXPECT_FALSE(channel.pop(token, std::chrono::milliseconds(100)));
}

TEST(TokenChannelTest, ConcurrentProducerConsumer)
{
    TokenChannel channel;
    constexpr int tokenCount=200;

    std::thread producer([&channel]()
    {
        for(int i=0; i<tokenCount; i++)
        {
            channel.push(ChatDelta{"tok"+std::to_string(i)});
        }
        channel.finish(ErrorCode::Success);
    });

    int received=0;
    int idlePolls=0;

    while(idlePolls<100)
    {
        ChatDelta token;
        if(!channel.pop(token, std::chrono::milliseconds(100)))
        {
            break;
        }
        if(token.empty())
        {
            idlePolls++;
            continue;
        }
        received++;
    }
    producer.join();

    EXPECT_EQ(received, tokenCount);
    EXPECT_EQ(channel.getResult(), ErrorCode::Success);
}

namespace
{

// A lost wakeup does not change what pop() returns: once its timeout ends it
// sees the flag and returns false, only late. So each pop is timed (#985).
template<typename EndChannel>
void raceEndAgainstPop(EndChannel endChannel)
{
    constexpr int rounds=50000;

    for(int i=0; i<rounds; i++)
    {
        TokenChannel channel;
        std::atomic<int> ready{0};
        bool alive=true;
        std::chrono::steady_clock::duration took{};

        std::thread consumer([&]()
        {
            ready++;
            while(ready.load()<2) {}
            if(i%2==1)
                std::this_thread::yield();

            ChatDelta token;
            std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
            alive=channel.pop(token, std::chrono::seconds(5));
            took=std::chrono::steady_clock::now()-start;
        });

        ready++;
        while(ready.load()<2) {}
        if(i%2==0)
            std::this_thread::yield();
        endChannel(channel);
        consumer.join();

        long long tookMs=std::chrono::duration_cast<std::chrono::milliseconds>(took).count();
        ASSERT_FALSE(alive)<<"round "<<i;
        ASSERT_LT(tookMs, 1000)<<"round "<<i<<": pop took "<<tookMs<<" ms";
    }
}

}

TEST(TokenChannelTest, FinishRacingPopNeverWaitsOutTheTimeout)
{
    raceEndAgainstPop([](TokenChannel &channel)
    {
        channel.finish(ErrorCode::Success);
    });
}

TEST(TokenChannelTest, CancelRacingPopNeverWaitsOutTheTimeout)
{
    raceEndAgainstPop([](TokenChannel &channel)
    {
        channel.cancel();
    });
}

TEST(InferenceJobTest, StreamedResultReadsOnlyFinishedChannel)
{
    InferenceJob job;
    job.channel=std::make_shared<TokenChannel>();
    job.finishReason="length";
    job.promptTokens=42;
    job.channel->cancel();

    int promptTokens=0;
    std::string finishReason;
    EXPECT_EQ(job.streamedResult(promptTokens, finishReason), ErrorCode::Cancelled);
    EXPECT_EQ(promptTokens, 0);
    EXPECT_EQ(finishReason, "");

    job.channel->finish(ErrorCode::Success);
    promptTokens=0;
    finishReason.clear();
    EXPECT_TRUE(job.channel->isCancelled());
    EXPECT_EQ(job.streamedResult(promptTokens, finishReason), ErrorCode::Success);
    EXPECT_EQ(promptTokens, 42);
    EXPECT_EQ(finishReason, "length");
}

// ── InferenceScheduler ────────────────────────────────────────

namespace
{

bool waitForComplete(const std::shared_ptr<InferenceJob> &job,
    std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(job->completionMutex);
    return job->completionCv.wait_for(lock, timeout, [&job]()
    {
        return job->complete.load();
    });
}

} // anonymous namespace

class InferenceSchedulerTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ModelRuntime::reset();
        ModelManager::reset();

        // No GPUs — the scheduler falls back to a single CPU queue.
        InferenceScheduler::instance().initialize({});
    }

    void TearDown() override
    {
        InferenceScheduler::instance().shutdown();
    }
};

TEST_F(InferenceSchedulerTest, InitializeCreatesCpuQueueWhenNoGpus)
{
    EXPECT_TRUE(InferenceScheduler::instance().isRunning());
    EXPECT_EQ(InferenceScheduler::instance().getTotalQueueDepth(), 0);
    EXPECT_TRUE(InferenceScheduler::instance().getActiveJobs().empty());
}

TEST_F(InferenceSchedulerTest, CheckpointLimitRejectsBeforeTokenizationInBothModes)
{
    CompletionRequest request;
    request.model="no-such-checkpoint-model";
    request.messages.resize(kMaxMessageCheckpoints+1, Message{"user", "guidelines"});
    for(Message &message:request.messages)
        message.cacheCheckpoint=true;
    for(bool streaming:{false, true})
    {
        std::shared_ptr<InferenceJob> job=InferenceScheduler::instance().submit(request, streaming);
        ASSERT_TRUE(waitForComplete(job, std::chrono::seconds(5)));
        EXPECT_EQ(job->result, ErrorCode::InvalidRequest);
        EXPECT_NE(job->errorDetail.find("messages[16].cache_checkpoint"), std::string::npos);
        if(streaming)
        {
            ASSERT_TRUE(job->channel);
            EXPECT_TRUE(job->channel->isDone());
            EXPECT_EQ(job->channel->getResult(), ErrorCode::InvalidRequest);
        }
    }
}

TEST_F(InferenceSchedulerTest, SubmitUnknownModelFailsAndSignalsCompletion)
{
    CompletionRequest request;
    request.model="no-such-model";
    request.messages={{"user", "hello"}};

    auto job=InferenceScheduler::instance().submit(request, false);
    ASSERT_TRUE(job!=nullptr);

    ASSERT_TRUE(waitForComplete(job, std::chrono::seconds(10)));
    EXPECT_NE(job->result, ErrorCode::Success);

    // Terminal jobs must be removed from active tracking
    EXPECT_EQ(InferenceScheduler::instance().getJobStage(job->id), InferenceStage::Complete);
    EXPECT_TRUE(InferenceScheduler::instance().getActiveJobs().empty());
}

TEST_F(InferenceSchedulerTest, StreamingFailureFinishesChannel)
{
    CompletionRequest request;
    request.model="no-such-model";
    request.messages={{"user", "hello"}};

    auto job=InferenceScheduler::instance().submit(request, true);
    ASSERT_TRUE(job!=nullptr);
    ASSERT_TRUE(job->channel!=nullptr);

    // Pop until the channel reports finished — a failed job must
    // always finish its channel so the HTTP thread is not left hanging.
    int idlePolls=0;
    bool finished=false;

    while(idlePolls<100)
    {
        ChatDelta token;
        if(!job->channel->pop(token, std::chrono::milliseconds(100)))
        {
            finished=true;
            break;
        }
        if(token.empty())
        {
            idlePolls++;
        }
    }

    ASSERT_TRUE(finished);
    EXPECT_TRUE(job->channel->isDone());
    EXPECT_NE(job->channel->getResult(), ErrorCode::Success);
}

TEST_F(InferenceSchedulerTest, CancelledJobSignalsCompletion)
{
    CompletionRequest request;
    request.model="no-such-model";
    request.messages={{"user", "hello"}};

    auto job=InferenceScheduler::instance().submit(request, false);
    InferenceScheduler::instance().cancel(job->id);

    // The job either gets cancelled or fails at load — but it must
    // always reach a terminal state and wake any waiter.
    ASSERT_TRUE(waitForComplete(job, std::chrono::seconds(10)));
    EXPECT_NE(job->result, ErrorCode::Success);
    EXPECT_TRUE(InferenceScheduler::instance().getActiveJobs().empty());
}

TEST_F(InferenceSchedulerTest, PausedTokenizerKeepsJobsCancellableAndShutdownDrainsQueue)
{
    ComputeGate::instance().close("waiting priority test");
    struct ResumeCompute {
        ~ResumeCompute() { ComputeGate::instance().open(); }
    } resume;
    CompletionRequest request;
    request.model="no-such-model";
    request.messages={{"user", "hello"}};
    request.priority=10;
    std::shared_ptr<InferenceJob> ordinary=InferenceScheduler::instance().submit(request, false);
    request.priority=0;
    std::shared_ptr<InferenceJob> streaming=InferenceScheduler::instance().submit(request, true);
    request.priority=-10;
    std::shared_ptr<InferenceJob> remaining=InferenceScheduler::instance().submit(request, true);
    EXPECT_EQ(InferenceScheduler::instance().getTotalQueueDepth(), 3);

    InferenceScheduler::instance().cancel(ordinary->id);
    InferenceScheduler::instance().cancel(streaming->id);
    EXPECT_TRUE(waitForComplete(ordinary, std::chrono::seconds(2)));
    EXPECT_TRUE(waitForComplete(streaming, std::chrono::seconds(2)));
    EXPECT_EQ(ordinary->result, ErrorCode::Cancelled);
    EXPECT_EQ(streaming->result, ErrorCode::Cancelled);
    EXPECT_TRUE(streaming->channel->isDone());
    EXPECT_EQ(InferenceScheduler::instance().getTotalQueueDepth(), 1);
    EXPECT_EQ(remaining->stage.load(), InferenceStage::Queued);
    EXPECT_FALSE(remaining->complete.load());

    InferenceScheduler::instance().shutdown();
    EXPECT_TRUE(remaining->complete.load());
    EXPECT_EQ(remaining->result, ErrorCode::Cancelled);
    EXPECT_TRUE(remaining->channel->isDone());
    EXPECT_EQ(InferenceScheduler::instance().getTotalQueueDepth(), 0);
    EXPECT_TRUE(InferenceScheduler::instance().getActiveJobs().empty());
}

TEST_F(InferenceSchedulerTest, CancelUnknownJobIsNoop)
{
    InferenceScheduler::instance().cancel(987654321);
    EXPECT_TRUE(InferenceScheduler::instance().isRunning());
}

TEST_F(InferenceSchedulerTest, JobIdsAreUnique)
{
    CompletionRequest request;
    request.model="no-such-model";
    request.messages={{"user", "hello"}};

    auto job1=InferenceScheduler::instance().submit(request, false);
    auto job2=InferenceScheduler::instance().submit(request, false);

    EXPECT_NE(job1->id, job2->id);

    EXPECT_TRUE(waitForComplete(job1, std::chrono::seconds(10)));
    EXPECT_TRUE(waitForComplete(job2, std::chrono::seconds(10)));
}

TEST_F(InferenceSchedulerTest, GetJobStageUnknownReturnsComplete)
{
    EXPECT_EQ(InferenceScheduler::instance().getJobStage(123456789), InferenceStage::Complete);
}

// #915: a shutdown right after initialize, while the accelerator thread
// reaches its first wait, must not lose the wake-up.  A hang aborts the run
// with this test's name instead of blocking it.
TEST(InferenceSchedulerShutdownTest, ShutdownRightAfterInitializeNeverHangs)
{
    ModelRuntime::reset();
    ModelManager::reset();
    std::atomic<bool> done{false};
    std::thread watchdog([&done]()
    {
        std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::seconds(60);
        while(!done.load())
        {
            if(std::chrono::steady_clock::now()>deadline)
            {
                fprintf(stderr, "ShutdownRightAfterInitializeNeverHangs: shutdown hung\n");
                std::abort();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });

    CompletionRequest request;
    request.model="no-such-model";
    request.messages={{"user", "hello"}};
    for(int i=0; i<200; ++i)
    {
        InferenceScheduler::instance().initialize({});
        std::shared_ptr<InferenceJob> job=InferenceScheduler::instance().submit(request, false);
        InferenceScheduler::instance().shutdown();
        EXPECT_TRUE(job->complete.load())<<"round "<<i;
    }
    done.store(true);
    watchdog.join();
}

TEST_F(InferenceSchedulerTest, ShutdownIsIdempotent)
{
    InferenceScheduler::instance().shutdown();
    EXPECT_FALSE(InferenceScheduler::instance().isRunning());

    InferenceScheduler::instance().shutdown();
    EXPECT_FALSE(InferenceScheduler::instance().isRunning());
}

} // namespace arbiterAI
