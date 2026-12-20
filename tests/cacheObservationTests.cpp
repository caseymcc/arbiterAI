#include "arbiterAI/cacheObservation.h"

#include <gtest/gtest.h>

#include <atomic>
#include <condition_variable>
#include <thread>

namespace
{
using namespace arbiterAI::detail;

CacheObservation captured(int cells, PublishedTokenRecord &record)
{
    CacheObservation observation;
    observation.slotContext=1024;
    observation.resume={true, 16, true, true, true};
    CacheSlotObservation slot;
    slot.id=2;
    slot.promptCells=cells;
    slot.tokens=cells;
    slot.record=record.share(std::vector<int32_t>(cells, cells));
    slot.text=true;
    slot.adapters={{123, 0.5f}};
    slot.draftInSync=true;
    slot.draftValid=true;
    slot.posMin=cells-1;
    slot.posMax=cells-1;
    slot.checkpoints={{cells, cells-1, cells-1}};
    slot.lastUsed=std::chrono::steady_clock::time_point(std::chrono::seconds(cells));
    observation.slots.push_back(std::move(slot));
    return observation;
}

TEST(CacheObservationTest, ImmutableVersionsShareIdleRecordsAndDistinguishIncarnations)
{
    CacheObservationPublisher publisher;
    PublishedTokenRecord record;
    const auto before=std::chrono::system_clock::now();
    publisher.publish(captured(4, record));
    const auto first=publisher.read();
    ASSERT_TRUE(first);
    EXPECT_FALSE(first->incarnation.empty());
    EXPECT_EQ(first->version, 1u);
    EXPECT_GE(first->capturedAt, before);
    EXPECT_LE(first->capturedAt, std::chrono::system_clock::now());
    publisher.publish(captured(4, record));
    const auto second=publisher.read();
    EXPECT_EQ(second->version, first->version+1);
    EXPECT_EQ(second->incarnation, first->incarnation);
    EXPECT_EQ(second->slots[0].record, first->slots[0].record);
    record.invalidate();
    publisher.publish(captured(7, record));
    const auto third=publisher.read();
    EXPECT_NE(third->slots[0].record, first->slots[0].record);
    EXPECT_EQ(*first->slots[0].record, std::vector<int32_t>(4, 4));
    EXPECT_EQ(*third->slots[0].record, std::vector<int32_t>(7, 7));
    EXPECT_EQ(first->slots[0].promptCells, 4);
    EXPECT_EQ(first->slots[0].checkpoints[0].posMax, 3);
    CacheObservationPublisher reloaded;
    reloaded.publish(captured(7, record));
    EXPECT_EQ(reloaded.read()->version, 1u);
    EXPECT_NE(reloaded.read()->incarnation, first->incarnation);
}

TEST(CacheObservationTest, TransitionsAndStopCannotPublishUsableState)
{
    CacheObservationPublisher publisher;
    PublishedTokenRecord record;
    publisher.publish(captured(4, record));
    const auto idle=publisher.read();
    publisher.invalidate();
    EXPECT_TRUE(publisher.read()->transitioning);
    EXPECT_FALSE(publisher.read()->stopped);
    EXPECT_EQ(publisher.read()->version, idle->version+1);
    EXPECT_FALSE(idle->transitioning);
    publisher.publish(captured(4, record));
    EXPECT_FALSE(publisher.read()->transitioning);
    publisher.invalidate(true);
    // An in-flight worker can finish publishing after stop invalidates it.
    publisher.publish(captured(4, record));
    EXPECT_TRUE(publisher.read()->stopped);
    EXPECT_TRUE(publisher.read()->transitioning);
    publisher.invalidate(false);
    EXPECT_TRUE(publisher.read()->stopped);
}

TEST(CacheObservationTest, ConcurrentPollingSeesWholeObservationsAndDoesNotPublish)
{
    CacheObservationPublisher publisher;
    PublishedTokenRecord record;
    publisher.publish(captured(1, record));
    std::mutex mutex;
    std::condition_variable cv;
    int ready=0;
    std::atomic<int> inconsistent{0};
    std::atomic<bool> done{false};
    auto reader=[&]()
    {
        auto observation=publisher.read();
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++ready;
            cv.notify_all();
        }
        do
        {
            const auto &slot=observation->slots[0];
            if(slot.record->size()!=static_cast<size_t>(slot.promptCells)
                ||(*slot.record)[0]!=slot.promptCells||slot.posMin!=slot.promptCells-1
                ||slot.checkpoints[0].cells!=slot.promptCells||slot.adapters[0].identity!=123
                ||!slot.draftInSync||!slot.draftValid||!observation->resume.requiresBoundaryState
                ||slot.lastUsed.time_since_epoch()!=std::chrono::seconds(slot.promptCells))
                ++inconsistent;
            observation=publisher.read();
        } while(!done);
    };
    std::thread a(reader);
    std::thread b(reader);
    bool started=false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        started=cv.wait_for(lock, std::chrono::seconds(5), [&]() { return ready==2; });
    }
    for(int i=2; i<=200; ++i)
    {
        record.invalidate();
        publisher.publish(captured(i, record));
    }
    done=true;
    a.join();
    b.join();
    ASSERT_TRUE(started);
    EXPECT_EQ(inconsistent.load(), 0);
    const auto final=publisher.read();
    for(int i=0; i<100; ++i)
        EXPECT_EQ(publisher.read(), final);
    EXPECT_EQ(final->version, 200u);
}
}
