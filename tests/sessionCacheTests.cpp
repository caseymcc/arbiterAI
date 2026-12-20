#include "arbiterAI/sessionCache.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <thread>
#include <vector>

namespace
{
using Cache=arbiterAI::SessionCache;

TEST(SessionAffinityTest, OnlySuccessfulKeyedReusableStatePublishes)
{
    const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    const Cache::Affinity published=Cache::Affinity::completed("Task/A aB", 7, true, true, true, now);
    ASSERT_TRUE(published);
    EXPECT_EQ(published.key, "Task/A aB");
    EXPECT_EQ(published.order, 7u);
    EXPECT_EQ(published.successfulUse, now);
    EXPECT_FALSE(Cache::Affinity::completed(std::nullopt, 7, true, true, true, now));
    EXPECT_FALSE(Cache::Affinity::completed("", 7, true, true, true, now));
    EXPECT_FALSE(Cache::Affinity::completed("A", 0, true, true, true, now));
    EXPECT_FALSE(Cache::Affinity::completed("A", 7, false, true, true, now));
    EXPECT_FALSE(Cache::Affinity::completed("A", 7, true, false, true, now));
    EXPECT_FALSE(Cache::Affinity::completed("A", 7, true, true, false, now));
}

TEST(SessionAffinityTest, SuccessfulUseExpiresWithoutErasingIdentityOrRefreshingCopies)
{
    const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    const Cache::Affinity original=Cache::Affinity::completed("A", 7, true, true, true, now);
    const Cache::Affinity moved=original;
    EXPECT_TRUE(moved.protectedAt(now, 300));
    EXPECT_TRUE(moved.protectedAt(now+std::chrono::seconds(299), 300));
    EXPECT_FALSE(moved.protectedAt(now+std::chrono::seconds(300), 300));
    EXPECT_FALSE(moved.protectedAt(now, 0));
    EXPECT_FALSE(Cache::Affinity().protectedAt(now, 300));
    EXPECT_EQ(moved.successfulUse, now);
    EXPECT_EQ(moved.order, original.order);
    EXPECT_EQ(moved.key, "A");
    EXPECT_TRUE(moved);
}

TEST(SessionAffinityTest, RequestOrderWinsRegardlessOfCompletionOrderWithoutTombstones)
{
    const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    const Cache::Affinity newer=Cache::Affinity::completed("A", 8, true, true, true, now);
    const Cache::Affinity older=Cache::Affinity::completed("A", 7, true, true, true, now+std::chrono::seconds(9));
    EXPECT_TRUE(newer.preferredTo(older));
    EXPECT_FALSE(older.preferredTo(newer));
    EXPECT_FALSE(newer.preferredTo(newer));
    EXPECT_FALSE(Cache::Affinity().preferredTo(newer));
    const Cache::Affinity failed=Cache::Affinity::completed("A", 9, true, false, true, now);
    EXPECT_TRUE(newer.preferredTo(failed));
    EXPECT_FALSE(failed.preferredTo(newer));
    // Once the newer entry has no surviving copies, the older valid entry can win.
    EXPECT_TRUE(older.preferredTo(Cache::Affinity()));
    const Cache::Affinity other=Cache::Affinity::completed("a", 10, true, true, true, now);
    EXPECT_FALSE(other.preferredTo(newer));
}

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
        const std::vector<Cache::Adapter> &adapters={}, size_t anchors=0, const Cache::Affinity &affinity={})
    {
        Cache::Reservation reservation=cache.reserve(generation,
            {record.size(), adapters.size(), anchors, stateBytes}, affinity);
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

TEST_F(SessionCacheTest, NamedHostUsesNewestUsableOwnerBeforeLongerPrefixes)
{
    Cache cache(1<<20);
    const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    const auto older=Cache::Affinity::completed("A", 7, true, true, true, now);
    const auto newer=Cache::Affinity::completed("A", 8, true, true, true, now);
    auto a=tokens(8), b=tokens(10);
    a[4]=99;
    ASSERT_TRUE(prepare(cache, scope, a, 32, {}, 0, newer).commit());
    ASSERT_TRUE(prepare(cache, scope, b, 32, {}, 0, older).commit());
    ASSERT_TRUE(put(cache, b));
    const auto prompt=tokens(11);
    auto named=[&](const Cache::Eligibility &eligible=allCells, uint64_t floor=0)
    {
        return cache.findBest(scope, nullptr, 0, prompt.data(), prompt.size(), eligible, "A", floor);
    };
    {
        auto pin=named();
        ASSERT_TRUE(pin);
        EXPECT_EQ(pin.cells(), 4u);
        EXPECT_EQ(pin.entry()->affinityOrder(), 8u);
        EXPECT_EQ(cache.snapshot().hits, 0u);
    }
    // The newest binding cannot be replaced by an older same-key prefix.
    auto rejected=named([](const Cache::Entry &entry, size_t cells)
    {
        return entry.affinityOrder()==8?0:cells;
    });
    ASSERT_TRUE(rejected);
    EXPECT_EQ(rejected.cells(), 10u);
    EXPECT_EQ(rejected.entry()->affinityOrder(), 0u);
    rejected={};
    {
        auto pin=named(allCells, 9);
        ASSERT_TRUE(pin);
        EXPECT_EQ(pin.cells(), 10u)<<"newer resident order suppresses host preference";
    }
    {
        auto pin=named();
        ASSERT_TRUE(pin);
        pin.failed();
    }
    EXPECT_EQ(cache.snapshot().restoreFailures, 1u);
    auto fallback=named();
    ASSERT_TRUE(fallback);
    EXPECT_EQ(fallback.entry()->affinityOrder(), 7u);
    EXPECT_EQ(fallback.cells(), 10u);
    EXPECT_EQ(cache.snapshot().hits, 0u);
}

TEST_F(SessionCacheTest, SharedProtectionIsSoftExpiresAndPreservesPinnedAccounting)
{
    auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    const size_t bytes=Cache::ownedBytes({8, 0, 0, 32, 1});
    for(const int seconds:{0, 300})
    {
        for(const bool expired:{false, true})
        {
            SCOPED_TRACE(::testing::Message()<<"seconds="<<seconds<<" expired="<<expired);
            now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
            Cache cache(bytes*2);
            cache.setProtection(scope, seconds, [&]() { return now; });
            const auto a=Cache::Affinity::completed("A", 1, true, true, true, now);
            const auto b=Cache::Affinity::completed("B", 2, true, true, true, now-std::chrono::seconds(300));
            ASSERT_TRUE(prepare(cache, scope, tokens(8), 32, {}, 0, a).commit());
            ASSERT_TRUE(prepare(cache, scope, tokens(8, 100), 32, {}, 0, b).commit());
            if(expired)
                now+=std::chrono::seconds(300);
            ASSERT_TRUE(put(cache, tokens(8, 200)));
            const bool protectedA=seconds>0&&!expired;
            EXPECT_EQ(cache.newestAffinityOrder(scope, "A"), protectedA?1u:0u);
            EXPECT_EQ(cache.newestAffinityOrder(scope, "B"), protectedA?0u:2u);
            EXPECT_EQ(cache.snapshot().evictions, 1u);
            EXPECT_LE(cache.snapshot().retainedBytes+cache.snapshot().reservedBytes, bytes*2);
        }
    }
    now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    Cache cache(bytes*2);
    cache.setProtection(scope, 300, [&]() { return now; });
    const auto a=Cache::Affinity::completed("A", 1, true, true, true, now);
    const auto b=Cache::Affinity::completed("B", 2, true, true, true, now);
    ASSERT_TRUE(prepare(cache, scope, tokens(8), 32, {}, 0, a).commit());
    ASSERT_TRUE(prepare(cache, scope, tokens(8, 100), 32, {}, 0, b).commit());
    auto pin=find(cache, tokens(9)); // pins beat either protection class
    ASSERT_TRUE(pin);
    ASSERT_TRUE(put(cache, tokens(8, 200)));
    EXPECT_EQ(cache.newestAffinityOrder(scope, "A"), 1u);
    EXPECT_EQ(cache.newestAffinityOrder(scope, "B"), 0u);
    EXPECT_EQ(pin.entry()->affinity().successfulUse, now);
    pin={};
    cache.setCap(bytes);
    EXPECT_EQ(cache.newestAffinityOrder(scope, "A"), 1u)<<"unprotected C evicted before A during shrink";
    // All protected: the existing LRU order wins and capacity is reclaimed.
    cache.setCap(bytes*2);
    ASSERT_TRUE(prepare(cache, scope, tokens(8, 100), 32, {}, 0, b).commit());
    ASSERT_TRUE(prepare(cache, scope, tokens(8, 300), 32, {}, 0,
        Cache::Affinity::completed("D", 3, true, true, true, now)).commit());
    EXPECT_EQ(cache.newestAffinityOrder(scope, "A"), 0u);
    EXPECT_EQ(cache.newestAffinityOrder(scope, "B"), 2u);
    EXPECT_EQ(cache.newestAffinityOrder(scope, "D"), 3u);
    cache.setCap(0);
    EXPECT_EQ(cache.snapshot().retainedBytes, 0u);
}

TEST_F(SessionCacheTest, AffinityStorageIsChargedBeforeAdmissionAndUntilFinalPinRelease)
{
    const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    std::string key(256, 'A');
    key[17]='\0'; // opaque bytes, no terminating sentinel in shared storage
    const auto affinity=Cache::Affinity::completed(key, 7, true, true, true, now);
    const Cache::Layout plain{8, 0, 0, 32};
    const size_t bytes=Cache::ownedBytes(plain)+key.size();
    EXPECT_EQ(Cache::ownedBytes({8, 0, 0, 32, key.size()}), bytes);
    EXPECT_EQ(Cache::ownedBytes({8, 0, 0, 32, std::numeric_limits<size_t>::max()}), 0u);
    Cache cache(bytes-1);
    EXPECT_FALSE(prepare(cache, scope, tokens(8), 32, {}, 0, affinity));
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);
    cache.setCap(bytes);
    auto pending=prepare(cache, scope, tokens(8), 32, {}, 0, affinity);
    ASSERT_TRUE(pending);
    EXPECT_EQ(cache.snapshot().reservedBytes, bytes);
    EXPECT_EQ(pending.entry()->ownedBytes(), bytes);
    EXPECT_EQ(pending.entry()->layout().affinityBytes, key.size());
    ASSERT_TRUE(pending.commit());
    EXPECT_EQ(cache.newestAffinityOrder(scope, key), 7u);
    auto pin=find(cache, tokens(9));
    ASSERT_TRUE(pin);
    EXPECT_EQ(pin.entry()->affinityKey(), key);
    const auto restored=pin.entry()->affinity();
    EXPECT_EQ(restored.key, key);
    EXPECT_EQ(restored.order, 7u);
    EXPECT_EQ(restored.successfulUse, now);
    pin.restored();
    EXPECT_EQ(pin.entry()->affinity().successfulUse, now);
    auto failed=find(cache, tokens(9));
    ASSERT_TRUE(failed);
    cache.setCap(0);
    EXPECT_EQ(cache.snapshot().retainedBytes, bytes);
    EXPECT_FALSE(prepare(cache, scope, tokens(8), 32, {}, 0, affinity));
    failed.failed();
    EXPECT_EQ(cache.newestAffinityOrder(scope, key), 0u);
    EXPECT_EQ(cache.snapshot().entries, 0u);
    EXPECT_EQ(cache.snapshot().retainedBytes, bytes);
    failed={};
    EXPECT_EQ(cache.snapshot().retainedBytes, bytes);
    pin={};
    EXPECT_EQ(cache.snapshot().retainedBytes, 0u);
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);
    EXPECT_EQ(cache.snapshot().peakOwnedBytes, bytes);
}

TEST_F(SessionCacheTest, AffinityOwnerFollowsSurvivingCopiesFailuresEvictionAndGeneration)
{
    Cache cache(1<<20);
    const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    const auto older=Cache::Affinity::completed("A", 7, true, true, true, now);
    const auto newer=Cache::Affinity::completed("A", 8, true, true, true, now);
    const auto other=Cache::newGeneration();
    ASSERT_TRUE(prepare(cache, scope, tokens(8), 32, {}, 0, older).commit());
    ASSERT_TRUE(prepare(cache, scope, tokens(8, 100), 32, {}, 0, newer).commit());
    ASSERT_TRUE(prepare(cache, scope, tokens(8, 200), 32, {}, 0, newer).commit());
    ASSERT_TRUE(prepare(cache, other, tokens(8), 32, {}, 0, newer).commit());
    EXPECT_EQ(cache.newestAffinityOrder(scope, "A"), 8u);
    EXPECT_EQ(cache.newestAffinityOrder(scope, "a"), 0u);
    EXPECT_EQ(cache.newestAffinityOrder(scope, ""), 0u);
    auto failed=prepare(cache, scope, tokens(8, 300), 32, {}, 0,
        Cache::Affinity::completed("A", 9, true, true, true, now));
    ASSERT_TRUE(failed);
    failed.fail();
    EXPECT_EQ(cache.newestAffinityOrder(scope, "A"), 8u);
    auto first=find(cache, tokens(9, 100));
    ASSERT_TRUE(first);
    first.failed();
    EXPECT_EQ(cache.newestAffinityOrder(scope, "A"), 8u)<<"duplicate surviving copy still owns the binding";
    auto second=find(cache, tokens(9, 200));
    ASSERT_TRUE(second);
    second.failed();
    EXPECT_EQ(cache.newestAffinityOrder(scope, "A"), 7u)<<"retired pinned copies cannot remain preferred";
    auto pending=prepare(cache, scope, tokens(8, 300), 32, {}, 0, newer);
    ASSERT_TRUE(pending);
    cache.invalidate(scope);
    EXPECT_FALSE(pending.commit());
    EXPECT_EQ(cache.newestAffinityOrder(scope, "A"), 0u);
    EXPECT_EQ(cache.newestAffinityOrder(other, "A"), 8u);
    first={};
    second={};
    cache.invalidate(other);
    EXPECT_EQ(cache.snapshot().retainedBytes, 0u);

    scope=Cache::newGeneration();
    const size_t bytes=Cache::ownedBytes({8, 0, 0, 32, 32});
    cache.setCap(bytes);
    std::string previous;
    for(uint64_t i=1; i<=128; ++i)
    {
        const std::string key=std::string(32-std::to_string(i).size(), 'K')+std::to_string(i);
        const auto owner=Cache::Affinity::completed(key, i, true, true, true, now);
        ASSERT_TRUE(prepare(cache, scope, tokens(8), 32, {}, 0, owner).commit());
        EXPECT_EQ(cache.newestAffinityOrder(scope, key), i);
        EXPECT_EQ(cache.newestAffinityOrder(scope, previous), 0u);
        EXPECT_EQ(cache.snapshot().entries, 1u);
        EXPECT_EQ(cache.snapshot().retainedBytes, bytes);
        previous=key;
    }
    cache.setCap(0);
    EXPECT_EQ(cache.newestAffinityOrder(scope, previous), 0u);
    EXPECT_EQ(cache.snapshot().retainedBytes, 0u);
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);
}

TEST_F(SessionCacheTest, ReadOnlyObservationMatchesEligibilityWithoutPinsOrCounters)
{
    Cache cache(1<<20, collisionHash);
    const std::vector<Cache::Adapter> adapters={{17, 0.5f}};
    ASSERT_TRUE(put(cache, tokens(100), scope, adapters));
    ASSERT_TRUE(put(cache, tokens(70), scope, adapters));
    const std::vector<int32_t> prompt=tokens(110);
    const Cache::Eligibility eligible=[](const Cache::Entry &entry, size_t common)
    {
        return entry.layout().tokens==100?size_t(10):common;
    };
    auto observe=[&](const Cache::Scope &generation, const std::vector<Cache::Adapter> &lora,
        const std::vector<int32_t> &text)
    {
        return cache.observe(generation, lora.data(), lora.size(), text.data(), text.size(), eligible);
    };
    const Cache::Snapshot before=cache.snapshot();
    const Cache::Observation match=observe(scope, adapters, prompt);
    EXPECT_TRUE(match.valid);
    EXPECT_EQ(match.cells, 70u);
    EXPECT_NE(match.entryId, 0u);
    EXPECT_EQ(observe(scope, adapters, tokens(70)).cells, 69u);
    EXPECT_EQ(observe(scope, {{17, 1.0f}}, prompt).cells, 0u);
    EXPECT_EQ(observe(Cache::newGeneration(), adapters, prompt).cells, 0u);
    EXPECT_EQ(observe(scope, adapters, {0}).cells, 0u);
    const Cache::Snapshot after=cache.snapshot();
    EXPECT_EQ(after.misses, before.misses);
    EXPECT_EQ(after.hits, before.hits);
    EXPECT_EQ(after.reservedBytes, before.reservedBytes);
    EXPECT_EQ(after.peakOwnedBytes, before.peakOwnedBytes);
    EXPECT_EQ(after.revision, before.revision);
    EXPECT_EQ(find(cache, prompt, scope, adapters, eligible).cells(), match.cells);
    // Observation holds no pin, even while its scalar result remains alive.
    cache.setCap(0);
    EXPECT_EQ(cache.snapshot().retainedBytes, 0u);
    EXPECT_EQ(observe(scope, adapters, prompt).cells, 0u);
    cache.invalidate(scope);
    EXPECT_FALSE(observe(scope, adapters, prompt).valid);
}

TEST_F(SessionCacheTest, ObservationRevisionTracksChangesAndPollingPreservesLru)
{
    const size_t bytes=Cache::ownedBytes({8, 0, 0, 32});
    Cache cache(bytes*2);
    const auto observe=[&](int base)
    {
        const std::vector<int32_t> prompt=tokens(9, base);
        return cache.observe(scope, nullptr, 0, prompt.data(), prompt.size(), allCells);
    };
    ASSERT_TRUE(put(cache, tokens(8)));
    const Cache::Observation first=observe(0);
    ASSERT_TRUE(put(cache, tokens(8, 100)));
    const Cache::Observation second=observe(100);
    EXPECT_GT(second.revision, first.revision);
    EXPECT_NE(second.entryId, first.entryId);
    for(int i=0; i<100; ++i)
    {
        EXPECT_EQ(observe(0).entryId, first.entryId);
        EXPECT_EQ(observe(900).cells, 0u);
    }
    EXPECT_EQ(observe(0).revision, second.revision);
    ASSERT_TRUE(put(cache, tokens(8, 200)));
    EXPECT_EQ(observe(0).cells, 0u); // polling did not make the oldest entry recent
    EXPECT_EQ(observe(100).cells, 8u);
    EXPECT_GT(observe(100).revision, second.revision);
    const uint64_t beforeRestore=observe(100).revision;
    { Cache::Pin pin=find(cache, tokens(9, 100)); ASSERT_TRUE(pin); pin.restored(); }
    EXPECT_GT(observe(100).revision, beforeRestore);
    const uint64_t beforeCap=observe(100).revision;
    cache.setCap(bytes);
    EXPECT_GT(observe(100).revision, beforeCap);
    EXPECT_EQ(observe(100).capBytes, bytes);
    const uint64_t beforeInvalidation=observe(100).revision;
    cache.invalidate(scope);
    EXPECT_GT(observe(100).revision, beforeInvalidation);
    EXPECT_FALSE(observe(100).valid);
    EXPECT_EQ(cache.snapshot().misses, 0u);
}

TEST_F(SessionCacheTest, ObservationChecksKeyWorkspacePressureWithoutEvictionAndRevalidates)
{
    const std::vector<Cache::Adapter> adapters={{17, 0.5f}};
    const std::vector<int32_t> record=tokens(8);
    const std::vector<int32_t> prompt=tokens(9);
    const size_t bytes=Cache::ownedBytes({8, 1, 0, 32});
    Cache cache(bytes);
    ASSERT_TRUE(put(cache, record, scope, adapters));
    const Cache::Snapshot before=cache.snapshot();
    Cache::Observation observation=cache.observe(scope, adapters.data(), adapters.size(),
        prompt.data(), prompt.size(), allCells);
    EXPECT_EQ(observation.cells, 8u);
    EXPECT_FALSE(observation.workspaceAvailable);
    EXPECT_TRUE(cache.observationCurrent(scope, observation, adapters.size()));
    EXPECT_EQ(cache.snapshot().evictions, before.evictions);
    EXPECT_EQ(cache.snapshot().retainedBytes, before.retainedBytes);
    EXPECT_EQ(cache.snapshot().revision, before.revision);
    cache.setCap(bytes+sizeof(Cache::Adapter));
    EXPECT_FALSE(cache.observationCurrent(scope, observation, adapters.size()));
    observation=cache.observe(scope, adapters.data(), adapters.size(), prompt.data(), prompt.size(), allCells);
    EXPECT_TRUE(observation.workspaceAvailable);
    EXPECT_TRUE(cache.observationCurrent(scope, observation, adapters.size()));
    {
        Cache::Workspace scratch=cache.workspace(sizeof(Cache::Adapter));
        ASSERT_TRUE(scratch);
        // Workspace accounting alone changes eligibility without a searchable revision.
        EXPECT_EQ(cache.snapshot().revision, observation.revision);
        EXPECT_FALSE(cache.observationCurrent(scope, observation, adapters.size()));
    }
    EXPECT_TRUE(cache.observationCurrent(scope, observation, adapters.size()));
    {
        Cache::Workspace scratch=cache.workspace(sizeof(Cache::Adapter));
        ASSERT_TRUE(scratch);
        observation=cache.observe(scope, adapters.data(), adapters.size(), prompt.data(), prompt.size(), allCells);
        EXPECT_FALSE(observation.workspaceAvailable);
    }
    EXPECT_FALSE(cache.observationCurrent(scope, observation, adapters.size()));
    cache.invalidate(scope);
    EXPECT_FALSE(cache.observationCurrent(scope, observation, adapters.size()));
}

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

TEST_F(SessionCacheTest, DiagnosticsCountOnlyPublishedSnapshotsAndConfirmedRestores)
{
    Cache cache(1<<20);
    const auto record=tokens(8);
    auto abandoned=prepare(cache, scope, record);
    abandoned.fail();
    EXPECT_EQ(cache.snapshot().saves, 0u);
    auto pending=prepare(cache, scope, record);
    ASSERT_TRUE(pending);
    pending.entry()->captureReason=Cache::CaptureReason::InitialSystemAndMessageEnd;
    const size_t bytes=pending.entry()->ownedBytes();
    ASSERT_TRUE(pending.commit());
    EXPECT_EQ(cache.snapshot().saves, 1u);
    EXPECT_EQ(cache.snapshot().portableSaves, 1u);
    EXPECT_EQ(cache.snapshot().savedBytes, bytes);
    auto pin=find(cache, tokens(9));
    ASSERT_TRUE(pin);
    EXPECT_EQ(cache.snapshot().restoredBytes, 0u)<<"candidate matches are not restores";
    pin.restored();
    pin.restored();
    EXPECT_EQ(cache.snapshot().hits, 1u);
    EXPECT_EQ(cache.snapshot().restoredBytes, 32u)<<"one confirmed snapshot payload";
    pin={};
    auto failed=find(cache, tokens(9));
    ASSERT_TRUE(failed);
    failed.failed();
    EXPECT_EQ(cache.snapshot().restoredBytes, 32u);
    EXPECT_EQ(cache.snapshot().restoreFailures, 1u);
    ASSERT_TRUE(put(cache, tokens(12)));
    EXPECT_EQ(cache.snapshot().saves, 2u);
    EXPECT_EQ(cache.snapshot().portableSaves, 1u)<<"ordinary sessions share the same counters";
    cache.recordOperation(Cache::Operation::Save, 1.25);
    cache.recordOperation(Cache::Operation::Restore, 2.5);
    cache.recordOperation(Cache::Operation::Boundary, 3.75, 2);
    cache.setCap(0);
    const auto stats=cache.snapshot();
    EXPECT_EQ(stats.saveAttempts, 1u);
    EXPECT_EQ(stats.restoreAttempts, 1u);
    EXPECT_EQ(stats.boundaryStops, 2u);
    EXPECT_DOUBLE_EQ(stats.saveMs, 1.25);
    EXPECT_DOUBLE_EQ(stats.restoreMs, 2.5);
    EXPECT_DOUBLE_EQ(stats.boundaryMs, 3.75);
    EXPECT_EQ(stats.saves, 2u)<<"eviction does not reset cumulative diagnostics";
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

TEST_F(SessionCacheTest, EqualPrefixesUseAdmissionAndConfirmedRestoreOrder)
{
    Cache cache(1<<20);
    std::vector<int32_t> a=tokens(8), b=a, divergent=tokens(9);
    a[6]=101;
    b[6]=202;
    divergent[6]=303;
    ASSERT_TRUE(put(cache, a));
    ASSERT_TRUE(put(cache, b));
    {
        Cache::Pin candidate=find(cache, divergent);
        ASSERT_TRUE(candidate);
        EXPECT_EQ(candidate.cells(), 6u);
        EXPECT_EQ(candidate.entry()->tokens()[6], 202);
    }
    EXPECT_EQ(cache.snapshot().hits, 0u);
    std::vector<int32_t> follow=a;
    follow.push_back(999);
    {
        Cache::Pin restored=find(cache, follow);
        ASSERT_TRUE(restored);
        ASSERT_EQ(restored.cells(), a.size());
        restored.restored();
    }
    Cache::Pin candidate=find(cache, divergent);
    ASSERT_TRUE(candidate);
    EXPECT_EQ(candidate.cells(), 6u);
    EXPECT_EQ(candidate.entry()->tokens()[6], 101);
    EXPECT_EQ(cache.snapshot().hits, 1u);
}

TEST_F(SessionCacheTest, IncomingPinSurvivesOutgoingAdmissionAndFailedRestore)
{
    const size_t bytes=Cache::ownedBytes({8, 0, 0, 32});
    Cache cache(bytes*2);
    ASSERT_TRUE(put(cache, tokens(8)));
    ASSERT_TRUE(put(cache, tokens(8, 100)));
    Cache::Pin incoming=find(cache, tokens(9));
    ASSERT_TRUE(incoming);
    ASSERT_TRUE(put(cache, tokens(8, 200)));
    EXPECT_EQ(incoming.entry()->tokens()[0], 0);
    EXPECT_FALSE(find(cache, tokens(9, 100)));
    EXPECT_TRUE(find(cache, tokens(9, 200)));
    EXPECT_EQ(cache.snapshot().evictions, 1u);
    EXPECT_EQ(cache.snapshot().hits, 0u);
    incoming.failed();
    EXPECT_FALSE(find(cache, tokens(9)));
    EXPECT_TRUE(find(cache, tokens(9, 200)));
    EXPECT_EQ(cache.snapshot().restoreFailures, 1u);
    EXPECT_EQ(cache.snapshot().entries, 1u);
    EXPECT_EQ(cache.snapshot().retainedBytes, bytes*2);
    incoming={};
    EXPECT_EQ(cache.snapshot().retainedBytes, bytes);
    EXPECT_EQ(cache.snapshot().reservedBytes, 0u);
    EXPECT_LE(cache.snapshot().peakOwnedBytes, cache.snapshot().capBytes);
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
