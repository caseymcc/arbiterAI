#include "arbiterAI/cacheReusePolicy.h"

#include <gtest/gtest.h>

#include <array>

namespace
{
using arbiterAI::detail::ResumePolicy;
using arbiterAI::detail::ResumeState;
using arbiterAI::detail::ReuseSelection;
using arbiterAI::detail::ReuseSource;
using arbiterAI::detail::resumableCells;
using arbiterAI::detail::reusableCheckpoint;
using arbiterAI::detail::rollbackReachable;
using arbiterAI::detail::textPrefixReuse;
using Time=std::chrono::steady_clock::time_point;

struct Anchor {
    size_t cells;
    int posMin;
    int posMax;
};

TEST(CacheReusePolicyTest, PrefixLeavesFinalTokenToDecode)
{
    const std::vector<int32_t> record{1, 2, 3, 4};
    EXPECT_EQ(textPrefixReuse(record, record), 3);
    EXPECT_EQ(textPrefixReuse(record, {1, 2, 3, 4, 5}), 4);
    EXPECT_EQ(textPrefixReuse(record, {1, 2, 7, 4}), 2);
    EXPECT_EQ(textPrefixReuse(record, {1}), 0);
    EXPECT_EQ(textPrefixReuse(record, {}), 0);
    EXPECT_EQ(textPrefixReuse({}, record), 0);
}

TEST(CacheReusePolicyTest, ContinuationEmptyLruAndTiesPreserveSlotOrder)
{
    ReuseSelection selection(101);
    selection.consider(0, true, 100, 90, 80, 80, Time(std::chrono::seconds(1)));
    selection.consider(1, true, 50, 40, 50, 32, Time(std::chrono::seconds(3)));
    selection.consider(2, true, 50, 40, 50, 32, Time(std::chrono::seconds(2)));
    selection.consider(3, true, 0, 0, 0, 0, Time());
    EXPECT_EQ(selection.choose().slot, 1); // longest prefix is not a continuation
    EXPECT_EQ(selection.choose().cells, 32u);
    EXPECT_EQ(selection.replacement(), 3);

    ReuseSelection empty(101);
    empty.consider(0, true, 100, 90, 80, 80, Time());
    empty.consider(1, true, 0, 0, 0, 0, Time());
    empty.consider(2, true, 0, 0, 0, 0, Time());
    EXPECT_EQ(empty.choose().slot, 1);

    ReuseSelection lru(101);
    lru.consider(0, true, 100, 90, 80, 0, Time(std::chrono::seconds(2)));
    lru.consider(1, true, 100, 90, 80, 0, Time());
    lru.consider(2, true, 100, 90, 80, 0, Time());
    EXPECT_EQ(lru.choose().slot, 1);
    ReuseSelection partial(101);
    partial.consider(0, true, 100, 90, 80, 16, Time());
    EXPECT_EQ(partial.choose().slot, 0);
    EXPECT_EQ(partial.choose().cells, 16u); // fallback slot can still reuse a partial prefix
}

TEST(CacheReusePolicyTest, HostComparesUsablePrefixesAndPrefersResidentTies)
{
    ReuseSelection selection(101);
    selection.consider(0, true, 100, 90, 90, 16, Time());
    selection.consider(1, true, 80, 70, 75, 64, Time(std::chrono::seconds(1)));
    selection.consider(2, true, 0, 0, 0, 0, Time());
    EXPECT_EQ(selection.choose(true, 64).source, ReuseSource::Resident);
    EXPECT_EQ(selection.choose(true, 64).slot, 1);
    EXPECT_EQ(selection.choose(true, 64).cells, 64u);
    EXPECT_EQ(selection.choose(true, 65).source, ReuseSource::Host);
    EXPECT_EQ(selection.choose(true, 65).slot, 2);
    EXPECT_EQ(selection.choose(true, 65).cells, 65u);
    EXPECT_EQ(selection.choose(false, 99).slot, 1);

    ReuseSelection miss(101);
    miss.consider(0, true, 100, 90, 0, 0, Time());
    miss.consider(1, true, 100, 90, 0, 0, Time());
    EXPECT_EQ(miss.choose(true).source, ReuseSource::None);
    EXPECT_EQ(miss.choose(true).slot, 0);
    EXPECT_EQ(miss.choose(true, 10).slot, 0); // host destination uses strict LRU
}

TEST(CacheReusePolicyTest, BusySlotsNeverSupplyOrReceiveCandidates)
{
    ReuseSelection selection(101);
    selection.consider(0, false, 100, 80, 100, 100, Time());
    selection.consider(1, false, 0, 0, 0, 0, Time());
    EXPECT_EQ(selection.choose().slot, -1);
    EXPECT_EQ(selection.choose(true, 100).slot, -1);
    EXPECT_EQ(selection.choose(true, 100).source, ReuseSource::None);
    EXPECT_EQ(selection.replacement(), -1);
    selection.consider(2, true, 100, 80, 0, 0, Time(std::chrono::seconds(1)));
    EXPECT_EQ(selection.choose().slot, 2);
    EXPECT_EQ(selection.choose(true, 50).slot, 2);
}

TEST(CacheReusePolicyTest, CheckpointsRespectBoundsStrictWindowAndNewestOrder)
{
    const std::array<Anchor, 5> anchors{{{16, 0, 16}, {24, 9, 24}, {28, 10, 28},
        {30, 0, 33}, {33, 0, 31}}};
    const auto at=[&](size_t i) -> const Anchor & { return anchors[i]; };
    // threshold = 32 - 24 + 2 = 10; posMin==threshold cannot resume.
    EXPECT_EQ(reusableCheckpoint(anchors.size(), at, 32, 24), 1);
    EXPECT_EQ(reusableCheckpoint(anchors.size(), at, 32, 0), 2);
    EXPECT_EQ(reusableCheckpoint(anchors.size(), at, 15, 0), -1);
    EXPECT_TRUE(rollbackReachable(0, 2, 128));
    EXPECT_FALSE(rollbackReachable(10, 32, 24));
    EXPECT_TRUE(rollbackReachable(9, 32, 24));
}

TEST(CacheReusePolicyTest, DraftSynchronizationAndBoundaryStateRestrictResume)
{
    const std::array<Anchor, 1> anchors{{{16, 0, 16}}};
    const auto at=[&](size_t i) -> const Anchor & { return anchors[i]; };
    ResumePolicy policy{false, 0, true, true, true};
    ResumeState state{32, 40, 0, true, true, false};
    EXPECT_EQ(resumableCells(policy, state, anchors.size(), at), 16);
    state.draftInSync=false;
    EXPECT_EQ(resumableCells(policy, state, anchors.size(), at), 0);
    state.draftInSync=true;
    state.draftValid=false;
    EXPECT_EQ(resumableCells(policy, state, anchors.size(), at), 0);
    state.draftValid=true;
    state.recordCells=32;
    EXPECT_EQ(resumableCells(policy, state, anchors.size(), at), 32);
    state.recordCells=40;
    state.multimodal=true;
    EXPECT_EQ(resumableCells(policy, state, anchors.size(), at), 32);
}

TEST(CacheReusePolicyTest, UnreachableStateIsColdWithoutEligibleCheckpoints)
{
    const std::array<Anchor, 1> anchors{{{16, 16, 16}}};
    const auto at=[&](size_t i) -> const Anchor & { return anchors[i]; };
    ResumePolicy policy{true, 0, false, false, false};
    ResumeState state{32, 40, 40};
    EXPECT_EQ(resumableCells(policy, state, anchors.size(), at), 0);
    policy.checkpointing=true;
    EXPECT_EQ(resumableCells(policy, state, anchors.size(), at), 16);
    EXPECT_EQ(resumableCells(policy, state, 0, at), 0);
    state.posMin=0;
    EXPECT_EQ(resumableCells(policy, state, 0, at), 32);
    state.sharedCells=0; // disabled caching, incompatible adapters or a miss
    EXPECT_EQ(resumableCells(policy, state, anchors.size(), at), 0);
}
} // namespace
