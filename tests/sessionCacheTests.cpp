#include "arbiterAI/sessionCache.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <thread>
#include <vector>

namespace
{
using Cache=arbiterAI::SessionCache;

size_t allCells(const Cache::Entry &, size_t common) { return common; }
uint64_t collisionHash(const int32_t *, size_t) { return 1; }

class SessionCacheTest: public ::testing::Test {
protected:
    Cache::Scope scope=Cache::newGeneration();
    std::vector<int32_t> tokens(size_t count, int32_t base=0)
    {
        std::vector<int32_t> result(count);
        for(size_t i=0; i<count; ++i)
            result[i]=base+static_cast<int32_t>(i);
        return result;
    }
    Cache::Reservation prepare(Cache &cache, const Cache::Scope &generation,
        const std::vector<int32_t> &record, size_t stateBytes=32,
        const std::vector<Cache::Adapter> &adapters={}, size_t anchors=0)
    {
        Cache::Reservation reservation=cache.reserve(generation,
            {record.size(), adapters.size(), anchors, stateBytes});
        if(reservation)
        {
            std::copy(record.begin(), record.end(), reservation.entry()->tokens());
            std::copy(adapters.begin(), adapters.end(), reservation.entry()->adapters());
            reservation.entry()->promptCells=record.size();
            reservation.entry()->target={0, stateBytes};
            std::fill_n(reservation.entry()->state(), stateBytes, uint8_t(42));
        }
        return reservation;
    }
    bool put(Cache &cache, const std::vector<int32_t> &record,
        const Cache::Scope &generation={}, const std::vector<Cache::Adapter> &adapters={})
    {
        return prepare(cache, generation?generation:scope, record, 32, adapters).commit();
    }
    Cache::Pin find(Cache &cache, const std::vector<int32_t> &prompt,
        const Cache::Scope &generation={}, const std::vector<Cache::Adapter> &adapters={},
        const Cache::Eligibility &eligibility=allCells)
    {
        return cache.findBest(generation?generation:scope, adapters.data(), adapters.size(),
            prompt.data(), prompt.size(), eligibility);
    }
};

TEST_F(SessionCacheTest, ReservationsPinsAndCapReductionStayCharged)
{
    const Cache::Layout layout{8, 0, 0, 32};
    const size_t bytes=Cache::ownedBytes(layout);
    EXPECT_EQ(bytes, sizeof(Cache::Entry)+8*sizeof(int32_t)+sizeof(uint64_t)+32);
    const Cache::Layout rich{Cache::ChunkTokens*2+7, 2, 3, 1234};
    const size_t richBytes=sizeof(Cache::Entry)+rich.tokens*sizeof(int32_t)
        +2*sizeof(Cache::Adapter)+3*sizeof(Cache::Anchor)+3*sizeof(uint64_t)+1234;
    EXPECT_EQ(Cache::ownedBytes(rich), richBytes);
    const std::vector<int32_t> record=tokens(8);
    Cache cache;
    EXPECT_FALSE(cache.reserve(scope, layout));
    cache.setCap(bytes-1);
    EXPECT_FALSE(cache.reserve(scope, layout));
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);
    EXPECT_EQ(cache.snapshot().saveFailures, 0u);
    cache.setCap(bytes);
    Cache::Reservation pending=prepare(cache, scope, record);
    ASSERT_TRUE(pending);
    EXPECT_EQ(cache.snapshot().reservedBytes, bytes);
    EXPECT_EQ(cache.snapshot().retainedBytes, 0u);
    EXPECT_FALSE(cache.reserve(scope, layout));
    ASSERT_TRUE(pending.commit());
    Cache::Pin pin=find(cache, tokens(9));
    ASSERT_TRUE(pin);
    EXPECT_EQ(cache.snapshot().hits, 0u);
    EXPECT_EQ(pin.entry()->ownedBytes(), bytes);
    EXPECT_EQ(pin.entry()->state()[31], 42);
    cache.setCap(0);
    EXPECT_EQ(cache.snapshot().retainedBytes, bytes);
    EXPECT_FALSE(find(cache, tokens(9)));
    EXPECT_FALSE(cache.reserve(scope, layout));
    pin={};
    EXPECT_EQ(cache.snapshot().retainedBytes, 0u);
    EXPECT_EQ(cache.snapshot().entries, 0u);
    EXPECT_EQ(cache.snapshot().peakOwnedBytes, bytes);
    EXPECT_EQ(cache.snapshot().evictions, 1u);

    cache.setCap(bytes);
    pending=prepare(cache, scope, record);
    ASSERT_TRUE(pending);
    cache.setCap(0);
    EXPECT_EQ(cache.snapshot().reservedBytes, bytes);
    EXPECT_FALSE(pending.commit());
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);

    EXPECT_EQ(Cache::ownedBytes({std::numeric_limits<size_t>::max(), 0, 0, 1}), 0u);
    EXPECT_EQ(Cache::ownedBytes({1, std::numeric_limits<size_t>::max(), 0, 1}), 0u);
    EXPECT_EQ(Cache::ownedBytes({1, 0, std::numeric_limits<size_t>::max(), 1}), 0u);
    EXPECT_EQ(Cache::ownedBytes({1, 0, 0, std::numeric_limits<size_t>::max()}), 0u);
    EXPECT_FALSE(cache.reserve(scope, {8, 0, 0, 0}));
    EXPECT_FALSE(cache.reserve({}, layout));
}

TEST_F(SessionCacheTest, PrefixIndexVerifiesCollisionsMismatchesAndIncompleteTails)
{
    for(Cache::Hash hash:{Cache::Hash(nullptr), collisionHash})
    {
        Cache cache(1<<20, hash);
        const std::vector<int32_t> record=tokens(Cache::ChunkTokens*2+7);
        ASSERT_TRUE(put(cache, record));
        std::vector<int32_t> prompt=record;
        prompt.push_back(1234);
        EXPECT_EQ(find(cache, prompt).cells(), record.size());
        EXPECT_EQ(find(cache, record).cells(), record.size()-1); // fresh logits
        for(size_t mismatch:{size_t(0), size_t(13), Cache::ChunkTokens+3, record.size()-2})
        {
            prompt=record;
            prompt.push_back(1234);
            prompt[mismatch]=-7;
            EXPECT_EQ(find(cache, prompt).cells(), mismatch) << "mismatch=" << mismatch;
        }
        prompt=tokens(17);
        EXPECT_EQ(find(cache, prompt).cells(), 16u);
        EXPECT_FALSE(find(cache, {0}));
        EXPECT_FALSE(find(cache, {}));
        EXPECT_EQ(cache.snapshot().hits, 0u);
    }
}

TEST_F(SessionCacheTest, ChoosesLongestActuallyEligibleCompatiblePrefix)
{
    Cache cache(1<<20);
    const Cache::Scope other=Cache::newGeneration();
    const std::vector<Cache::Adapter> adapters={{17, 0.5f}};
    ASSERT_TRUE(put(cache, tokens(100), other, adapters));
    ASSERT_TRUE(put(cache, tokens(90), scope, {{17, 0.75f}}));
    ASSERT_TRUE(put(cache, tokens(80), scope, {{18, 0.5f}}));
    ASSERT_TRUE(put(cache, tokens(70), scope, adapters));
    ASSERT_TRUE(put(cache, tokens(30), scope, adapters));
    const Cache::Eligibility anchors=[](const Cache::Entry &entry, size_t common)
    {
        // A final recurrent snapshot alone cannot reach an earlier divergence.
        return entry.layout().tokens==70?size_t(10):common;
    };
    Cache::Pin pin=find(cache, tokens(110), scope, adapters, anchors);
    ASSERT_TRUE(pin);
    EXPECT_EQ(pin.cells(), 30u);
    EXPECT_EQ(pin.entry()->layout().tokens, 30u);
    EXPECT_EQ(find(cache, tokens(110), other, adapters).cells(), 100u);
    EXPECT_FALSE(find(cache, tokens(110), scope, {{17, 1.0f}}));
    EXPECT_FALSE(find(cache, tokens(110), scope, adapters,
        [](const Cache::Entry &, size_t common) { return common+1; }));

    const float nan=std::numeric_limits<float>::quiet_NaN();
    ASSERT_TRUE(put(cache, tokens(40), scope, {{99, nan}}));
    EXPECT_EQ(find(cache, tokens(110), scope, {{99, nan}}).cells(), 40u);
}

TEST_F(SessionCacheTest, LruUsesAdmissionsAndConfirmedRestoresAcrossEngines)
{
    const size_t bytes=Cache::ownedBytes({8, 0, 0, 32});
    Cache cache(bytes*2);
    const Cache::Scope other=Cache::newGeneration();
    ASSERT_TRUE(put(cache, tokens(8)));
    ASSERT_TRUE(put(cache, tokens(8, 100), other));
    { Cache::Pin attempted=find(cache, tokens(9)); ASSERT_TRUE(attempted); }
    ASSERT_TRUE(put(cache, tokens(8, 200)));
    EXPECT_FALSE(find(cache, tokens(9))); // unsuccessful lookup did not refresh A
    EXPECT_TRUE(find(cache, tokens(9, 100), other));
    {
        Cache::Pin restored=find(cache, tokens(9, 100), other);
        ASSERT_TRUE(restored);
        restored.restored();
        restored.restored(); // one hit per restoration handle
    }
    ASSERT_TRUE(put(cache, tokens(8, 300)));
    EXPECT_FALSE(find(cache, tokens(9, 200)));
    EXPECT_TRUE(find(cache, tokens(9, 100), other));
    EXPECT_EQ(cache.snapshot().hits, 1u);
    EXPECT_EQ(cache.snapshot().misses, 2u);
    EXPECT_EQ(cache.snapshot().evictions, 2u);
    EXPECT_EQ(cache.snapshot().entries, 2u);
    EXPECT_EQ(cache.snapshot().retainedBytes, bytes*2);
}

TEST_F(SessionCacheTest, InvalidationRetiresEntriesAndCancelsInflightPublication)
{
    Cache cache(1<<20);
    const Cache::Scope other=Cache::newGeneration();
    ASSERT_TRUE(put(cache, tokens(8)));
    ASSERT_TRUE(put(cache, tokens(8, 100), other));
    Cache::Pin pin=find(cache, tokens(9));
    ASSERT_TRUE(pin);
    Cache::Reservation pending=prepare(cache, scope, tokens(8, 200));
    ASSERT_TRUE(pending);
    const size_t bytes=pin.entry()->ownedBytes();
    cache.invalidate(scope);
    EXPECT_FALSE(pin);
    EXPECT_FALSE(pending.commit());
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);
    EXPECT_FALSE(put(cache, tokens(8)));
    EXPECT_FALSE(find(cache, tokens(9)));
    EXPECT_EQ(cache.snapshot().entries, 1u);
    EXPECT_EQ(cache.snapshot().retainedBytes, bytes*2); // invalid pin still owns its buffers
    pin.restored();
    EXPECT_EQ(cache.snapshot().hits, 0u);
    pin={};
    EXPECT_EQ(cache.snapshot().retainedBytes, bytes);
    EXPECT_TRUE(find(cache, tokens(9, 100), other));
    cache.invalidate(other);
    EXPECT_EQ(cache.snapshot().retainedBytes, 0u);
    EXPECT_EQ(cache.snapshot().evictions, 0u);
    EXPECT_EQ(cache.snapshot().entries, 0u);
}

TEST_F(SessionCacheTest, InvalidPayloadsAndFailedRestoresFallBackWithoutHits)
{
    Cache cache(1<<20);
    Cache::Reservation bad=prepare(cache, scope, tokens(8));
    ASSERT_TRUE(bad);
    bad.entry()->draft={31, 2};
    EXPECT_FALSE(bad.commit());
    bad=prepare(cache, scope, tokens(8), 32, {}, 1);
    ASSERT_TRUE(bad);
    bad.entry()->anchors()[0].cells=9;
    bad.entry()->anchors()[0].target={0, 8};
    EXPECT_FALSE(bad.commit());
    bad=prepare(cache, scope, tokens(8));
    ASSERT_TRUE(bad);
    bad.fail();
    EXPECT_EQ(cache.snapshot().saveFailures, 3u);
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);
    EXPECT_EQ(cache.snapshot().entries, 0u);

    Cache::Reservation anchored=prepare(cache, scope, tokens(8), 48, {}, 1);
    ASSERT_TRUE(anchored);
    anchored.entry()->target={0, 16};
    anchored.entry()->draft={16, 8};
    anchored.entry()->drafter={24, 8};
    Cache::Anchor &anchor=anchored.entry()->anchors()[0];
    anchor.cells=4;
    anchor.target={32, 8};
    anchor.draft={40, 4};
    anchor.drafter={44, 4};
    ASSERT_TRUE(anchored.commit());
    ASSERT_TRUE(put(cache, tokens(20)));
    {
        Cache::Pin best=find(cache, tokens(21));
        ASSERT_TRUE(best);
        EXPECT_EQ(best.cells(), 20u);
        best.failed();
        best.failed();
        Cache::Pin fallback=find(cache, tokens(21));
        ASSERT_TRUE(fallback);
        EXPECT_EQ(fallback.cells(), 8u);
        EXPECT_EQ(fallback.entry()->anchors()[0].cells, 4u);
        fallback.restored();
    }
    EXPECT_EQ(cache.snapshot().hits, 1u);
    EXPECT_EQ(cache.snapshot().restoreFailures, 1u);
    EXPECT_EQ(cache.snapshot().entries, 1u);
}

TEST_F(SessionCacheTest, MoveAndAbandonReleaseEachChargeExactlyOnce)
{
    Cache cache(1<<20);
    const size_t bytes=Cache::ownedBytes({8, 0, 0, 32});
    Cache::Reservation first=prepare(cache, scope, tokens(8));
    ASSERT_TRUE(first);
    Cache::Reservation second=prepare(cache, scope, tokens(8, 100));
    ASSERT_TRUE(second);
    EXPECT_EQ(cache.snapshot().reservedBytes, bytes*2);
    second=std::move(first);
    EXPECT_FALSE(first);
    EXPECT_EQ(cache.snapshot().reservedBytes, bytes);
    Cache::Reservation third(std::move(second));
    EXPECT_FALSE(second);
    ASSERT_TRUE(third.commit());
    Cache::Pin pin=find(cache, tokens(9));
    Cache::Pin moved(std::move(pin));
    EXPECT_FALSE(pin);
    ASSERT_TRUE(moved);
    Cache::Pin assigned=find(cache, tokens(9));
    assigned=std::move(moved);
    EXPECT_FALSE(moved);
    cache.setCap(0);
    EXPECT_EQ(cache.snapshot().retainedBytes, bytes);
    assigned={};
    EXPECT_EQ(cache.snapshot().retainedBytes, 0u);
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);
}

TEST_F(SessionCacheTest, ConcurrentEnginesCannotOverreserveTheSharedBudget)
{
    const Cache::Layout layout{8, 0, 0, 32};
    const size_t bytes=Cache::ownedBytes(layout);
    Cache cache(bytes*3);
    constexpr size_t workers=12;
    std::atomic<size_t> ready{0};
    std::atomic<bool> release{false};
    std::vector<std::thread> threads;
    std::vector<Cache::Reservation> held(workers);
    for(size_t i=0; i<workers; ++i)
    {
        threads.emplace_back([&, i]()
        {
            held[i]=cache.reserve(Cache::newGeneration(), layout);
            ++ready;
            while(!release.load())
                std::this_thread::yield();
        });
    }
    while(ready.load()!=workers)
        std::this_thread::yield();
    const size_t admitted=std::count_if(held.begin(), held.end(),
        [](const Cache::Reservation &reservation) { return bool(reservation); });
    const Cache::Snapshot stats=cache.snapshot();
    release=true;
    for(std::thread &thread:threads)
        thread.join();
    EXPECT_EQ(admitted, 3u);
    EXPECT_EQ(stats.reservedBytes, bytes*3);
    EXPECT_LE(stats.peakOwnedBytes, stats.capBytes);
    cache.setCap(0);
    held.clear();
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);
}
}

TEST(SessionCacheWorkspaceTest, ScratchReservationsCompeteWithEntriesAndSurviveCapReduction)
{
    arbiterAI::SessionCache cache(100);
    auto first=cache.workspace(60);
    ASSERT_TRUE(first);
    EXPECT_EQ(cache.snapshot().reservedBytes, 60u);
    EXPECT_FALSE(cache.workspace(41));
    auto second=cache.workspace(40);
    ASSERT_TRUE(second);
    EXPECT_EQ(cache.snapshot().peakOwnedBytes, 100u);
    cache.setCap(0);
    EXPECT_FALSE(cache.workspace(1));
    EXPECT_EQ(cache.snapshot().reservedBytes, 100u);
    first=std::move(second);
    EXPECT_EQ(cache.snapshot().reservedBytes, 40u);
    first={};
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);
}
