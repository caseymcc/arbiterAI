#include "arbiterAI/requestScheduling.h"
#include "arbiterAI/slotBatch.h"
#include "arbiterAI/slotEngine.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <vector>

namespace arbiterAI
{

#ifdef ARBITERAI_ENABLE_LLAMA
class SchedulingSlotEngineTestAccess {
public:
    static void expectRetiredSlotIsClean()
    {
        detail::ActiveRequestCycle cycle;
        SlotEngine::Slot slot;
        slot.state=SlotEngine::SlotState::Generating;
        slot.service.admit(cycle);
        slot.promptRecord={1, 2};
        slot.generatedInKv={3};
        slot.history={1, 2, 3};
        slot.draft={4, 5};
        slot.draftIndices={6, 7, 8};
        slot.hasPending=true;
        slot.speculating=true;
        slot.yielding=true;
        slot.outputIndex=6;
        slot.record={9, 10};
        slot.recordLora.scales={0.5f};
        slot.checkpoints.emplace_back();
        slot.checkpoints.back().cells=2;
        slot.clearWork();
        EXPECT_EQ(slot.state, SlotEngine::SlotState::Idle);
        EXPECT_EQ(slot.service.last(), 0u);
        EXPECT_TRUE(slot.promptRecord.empty());
        EXPECT_TRUE(slot.generatedInKv.empty());
        EXPECT_TRUE(slot.history.empty());
        EXPECT_TRUE(slot.draft.empty());
        EXPECT_TRUE(slot.draftIndices.empty());
        EXPECT_FALSE(slot.hasPending);
        EXPECT_FALSE(slot.speculating);
        EXPECT_FALSE(slot.yielding);
        EXPECT_EQ(slot.outputIndex, -1);
        EXPECT_EQ(slot.record, (std::vector<int32_t>{9, 10}));
        EXPECT_EQ(slot.recordLora.scales, (std::vector<float>{0.5f}));
        ASSERT_EQ(slot.checkpoints.size(), 1u);
        EXPECT_EQ(slot.checkpoints[0].cells, 2);
        slot.service.admit(cycle);
        EXPECT_EQ(slot.service.last(), 2u);
    }
};

#endif

namespace
{

struct Request {
    int id=0;
    std::optional<int32_t> priority;
    uint64_t lastDecode=0;
    bool runnable=true;
    uint64_t arrival=0;
};

Request serveRequest(std::deque<Request> &queue, detail::WaitingRequestCycle &cycle)
{
    std::mutex mutex;
    Request selected;
    EXPECT_TRUE(detail::serveWaitingRequest(queue, mutex, cycle,
        [](const Request &request) { return request.priority.value_or(0); },
        []() { return true; },
        [&selected](const Request &request) { selected=request; return true; }));
    return selected;
}

std::vector<Request>::iterator activeRequest(std::vector<Request> &requests)
{
    return detail::selectActiveRequest(requests.begin(), requests.end(),
        [](const Request &request) { return request.runnable; },
        [](const Request &request) { return request.lastDecode; });
}

std::vector<Request>::iterator activeAnchor(std::vector<Request> &requests, const detail::ActiveRequestCycle &cycle)
{
    return detail::selectActiveAnchor(requests.begin(), requests.end(), cycle,
        [](const Request &request) { return request.runnable; },
        [](const Request &request) { return request.priority.value_or(0); },
        [](const Request &request) { return request.lastDecode; },
        [](const Request &request) { return request.arrival; });
}

struct BatchHarness {
    std::vector<detail::SlotBatchRequest> requests;
    std::vector<std::pair<size_t, int>> target;
    std::vector<std::pair<size_t, int>> draft;
    std::vector<int> work;
    int failedPending=-1;
    int failedDraft=-1;

    int append(size_t slot, int token)
    {
        const int index=static_cast<int>(target.size());
        target.emplace_back(slot, token);
        if(requests[slot].speculating)
        {
            EXPECT_EQ(draft.size(), static_cast<size_t>(index));
            draft.emplace_back(slot, token);
        }
        return index;
    }

    void build(int capacity, bool mixed=true, bool priorityTurn=true, int share=-1, int32_t anchorPriority=0)
    {
        detail::assembleSlotBatch(requests, capacity, YieldingPieceTokens, mixed, priorityTurn, anchorPriority, share,
            [&](size_t i) { return static_cast<int>(i)==failedPending?-1:append(i, -1); },
            [&](size_t i, int j) { return j==failedDraft?-1:append(i, j); },
            [&](size_t i, int room)
            {
                const int count=std::min(work[i], room);
                for(int j=0; j<count; ++j)
                    append(i, j);
                work[i]-=count;
                return count;
            });
        EXPECT_LE(target.size(), static_cast<size_t>(capacity));
        EXPECT_TRUE(std::equal(draft.begin(), draft.end(), target.begin()));
    }
};

detail::SlotBatchRequest batchRequest(bool anchor, bool speculating, bool generating,
    int32_t priority=0, int drafts=0)
{
    detail::SlotBatchRequest request;
    request.anchor=anchor;
    request.speculating=speculating;
    request.generating=generating;
    request.prefilling=!generating;
    request.priority=priority;
    request.draftTokens=drafts;
    return request;
}

}

TEST(RequestSchedulingTest, WaitingUsesStageArrivalOrder)
{
    std::deque<Request> tokenizer{{90}, {2}, {45}};
    std::deque<Request> admission{{45}, {90}, {2}};
    detail::WaitingRequestCycle tokenizerCycle;
    detail::WaitingRequestCycle admissionCycle;

    EXPECT_EQ(serveRequest(tokenizer, tokenizerCycle).id, 90);
    EXPECT_EQ(serveRequest(tokenizer, tokenizerCycle).id, 2);
    EXPECT_EQ(serveRequest(tokenizer, tokenizerCycle).id, 45);
    EXPECT_TRUE(tokenizer.empty());
    EXPECT_EQ(serveRequest(admission, admissionCycle).id, 45);
    EXPECT_EQ(serveRequest(admission, admissionCycle).id, 90);
    EXPECT_EQ(serveRequest(admission, admissionCycle).id, 2);
    EXPECT_TRUE(admission.empty());
}

TEST(RequestSchedulingTest, ActiveUsesLeastRecentServiceWithStableTies)
{
    std::vector<Request> requests{{90, 0, 0, false}, {2, 0, 8}, {45, 0, 3}, {7, 0, 3}};

    ASSERT_NE(activeRequest(requests), requests.end());
    EXPECT_EQ(activeRequest(requests)->id, 45);
    requests[2].lastDecode=9;
    EXPECT_EQ(activeRequest(requests)->id, 7);
    requests[3].runnable=false;
    EXPECT_EQ(activeRequest(requests)->id, 2);
    for(Request &request:requests)
        request.runnable=false;
    EXPECT_EQ(activeRequest(requests), requests.end());
}

TEST(RequestSchedulingTest, PrefillPreservesDecodeReservationAndConfiguredShare)
{
    EXPECT_EQ(detail::prefillTokenBudget(1024, 2, -1), 1022);
    EXPECT_EQ(detail::prefillTokenBudget(1024, 2, 512), 512);
    EXPECT_EQ(detail::prefillTokenBudget(8, 2, 512), 6);
    EXPECT_EQ(detail::prefillTokenBudget(2, 2, -1), 0);
    EXPECT_EQ(detail::prefillTokenBudget(1, 2, 512), -1);
    EXPECT_EQ(detail::prefillTokenBudget(1024, 0, -1), 1024);
}

TEST(RequestSchedulingTest, DraftCapacityReservesPendingTokensAndRespectsLimits)
{
    EXPECT_EQ(detail::draftTokenBudget(100, 100, 8, 2, 32, -1), 3);
    EXPECT_EQ(detail::draftTokenBudget(4, 100, 64, 2, 32, -1), 2);
    EXPECT_EQ(detail::draftTokenBudget(100, 3, 64, 2, 32, -1), 2);
    EXPECT_EQ(detail::draftTokenBudget(100, 100, 64, 2, 4, -1), 4);
    EXPECT_EQ(detail::draftTokenBudget(100, 100, 64, 2, 32, 2), 2);
    EXPECT_EQ(detail::draftTokenBudget(100, 100, 1, 2, 32, -1), -1);
}

TEST(RequestSchedulingTest, WaitingUrgency)
{
    std::deque<Request> requests{{1, 10}, {2, 0}, {3, std::numeric_limits<int32_t>::min()},
        {4, std::numeric_limits<int32_t>::max()}, {5, -1}, {6}, {7, 0}};
    detail::WaitingRequestCycle cycle;

    for(int expected:{3, 5, 2, 1, 6, 7, 4})
        EXPECT_EQ(serveRequest(requests, cycle).id, expected);
}

TEST(RequestSchedulingTest, WaitingBoundsSurviveSustainedUrgentArrivals)
{
    for(int older=0; older<9; ++older)
    {
        SCOPED_TRACE(older);
        detail::WaitingRequestCycle cycle;
        std::deque<Request> requests;
        for(int i=0; i<older; ++i)
            requests.push_back({100+i, 10});
        requests.push_back({1, std::numeric_limits<int32_t>::max()});
        int selectedAt=0;
        const int bound=4*(older+1);
        for(int turn=1; turn<=bound; ++turn)
        {
            requests.push_back({-turn, std::numeric_limits<int32_t>::min()});
            const Request selected=serveRequest(requests, cycle);
            if(selected.id==1)
            {
                selectedAt=turn;
                break;
            }
            if(turn%4==0)
                EXPECT_EQ(selected.id, 100+turn/4-1);
            else
                EXPECT_LT(selected.id, 0);
        }
        EXPECT_EQ(selectedAt, bound);
    }
}

TEST(RequestSchedulingTest, WaitingCyclesAreIndependentAndChargeEveryFreeSlot)
{
    detail::WaitingRequestCycle tokenizerCycle;
    detail::WaitingRequestCycle firstModelCycle;
    detail::WaitingRequestCycle secondModelCycle;
    std::deque<Request> tokenizer{{90, 10}, {2, 0}, {45, 0}, {7, 0}};
    std::deque<Request> firstModel{{45, 10}, {90, 0}, {2, 0}, {7, 0}, {6, 0}};
    std::deque<Request> secondModel{{2, 10}, {45, 0}};
    EXPECT_EQ(serveRequest(tokenizer, tokenizerCycle).id, 2);
    EXPECT_EQ(serveRequest(firstModel, firstModelCycle).id, 90);
    EXPECT_EQ(serveRequest(firstModel, firstModelCycle).id, 2);
    EXPECT_EQ(serveRequest(secondModel, secondModelCycle).id, 45);
    EXPECT_EQ(serveRequest(tokenizer, tokenizerCycle).id, 45);

    std::mutex mutex;
    int freeSlots=2;
    std::vector<int> admitted;
    while(detail::serveWaitingRequest(firstModel, mutex, firstModelCycle,
        [](const Request &request) { return request.priority.value_or(0); },
        [&freeSlots]() { return freeSlots>0; },
        [&](const Request &request) { admitted.push_back(request.id); --freeSlots; return true; })) {}
    EXPECT_EQ(admitted, (std::vector<int>{7, 45}));
    ASSERT_EQ(firstModel.size(), 1u);
    EXPECT_EQ(firstModel.front().id, 6);
    EXPECT_EQ(serveRequest(tokenizer, tokenizerCycle).id, 7);
    tokenizer.push_back({8, -10});
    EXPECT_EQ(serveRequest(tokenizer, tokenizerCycle).id, 90);
    secondModel.push_back({8, -10});
    EXPECT_EQ(serveRequest(secondModel, secondModelCycle).id, 8);
}

TEST(RequestSchedulingTest, WaitingFailuresAndCancellationDoNotConsumeSelections)
{
    detail::WaitingRequestCycle cycle;
    std::deque<Request> requests{{100, 10}, {101, 10}, {1, 0}, {2, 0}, {3, 0}};
    EXPECT_EQ(serveRequest(requests, cycle).id, 1);
    EXPECT_EQ(serveRequest(requests, cycle).id, 2);
    requests.push_back({4, -1, 0, false});
    requests.push_back({5, -1}); // invalid/failed admission
    std::mutex mutex;
    std::vector<int> attempted;
    for(int i=0; i<3; ++i)
    {
        ASSERT_TRUE(detail::serveWaitingRequest(requests, mutex, cycle,
            [](const Request &request) { return request.priority.value_or(0); },
            []() { return true; },
            [&](const Request &request)
            {
                attempted.push_back(request.id);
                return request.runnable&&request.id!=5;
            }));
    }
    EXPECT_EQ(attempted, (std::vector<int>{4, 5, 3}));
    requests.push_back({6, -10});
    // A failed oldest admission must leave the fairness turn available.
    ASSERT_TRUE(detail::serveWaitingRequest(requests, mutex, cycle,
        [](const Request &request) { return request.priority.value_or(0); },
        []() { return true; },
        [](const Request &request) { EXPECT_EQ(request.id, 100); return false; }));
    EXPECT_EQ(serveRequest(requests, cycle).id, 101);
    EXPECT_EQ(serveRequest(requests, cycle).id, 6);
}

TEST(RequestSchedulingTest, WaitingPauseKeepsArrivalsAndCycleUntilServiceIsAvailable)
{
    detail::WaitingRequestCycle cycle;
    std::deque<Request> requests{{90, 10}, {1, 0}, {2, 0}};
    EXPECT_EQ(serveRequest(requests, cycle).id, 1);
    EXPECT_EQ(serveRequest(requests, cycle).id, 2);
    std::mutex mutex;
    bool ready=false;
    int selected=0;
    const auto serve=[&]()
    {
        return detail::serveWaitingRequest(requests, mutex, cycle,
            [](const Request &request) { return request.priority.value_or(0); },
            [&]() { return ready; },
            [&](const Request &request) { selected=request.id; return true; });
    };
    EXPECT_FALSE(serve());
    ASSERT_EQ(requests.size(), 1u);
    EXPECT_EQ(requests.front().id, 90);
    requests.push_back({3, -10});
    requests.push_back({4, -10});
    EXPECT_FALSE(serve());
    EXPECT_EQ(requests.size(), 3u);
    EXPECT_EQ(selected, 0);
    ready=true;
    ASSERT_TRUE(serve());
    EXPECT_EQ(selected, 3);
    ASSERT_TRUE(serve());
    EXPECT_EQ(selected, 90);
    EXPECT_EQ(serveRequest(requests, cycle).id, 4);
}

TEST(RequestSchedulingTest, ActiveUrgency)
{
    std::vector<Request> requests{{1, 10, 1}, {2, 0, 2}};
    detail::ActiveRequestCycle cycle;

    ASSERT_NE(activeAnchor(requests, cycle), requests.end());
    EXPECT_EQ(activeAnchor(requests, cycle)->id, 2);
    requests.push_back({3, std::numeric_limits<int32_t>::min(), 9});
    requests.push_back({4, std::numeric_limits<int32_t>::max(), 0});
    EXPECT_EQ(activeAnchor(requests, cycle)->id, 3);
}

TEST(RequestSchedulingTest, ActiveTurnsUseServiceThenAdmissionOrder)
{
    detail::ActiveRequestCycle cycle;
    std::vector<Request> requests{{90, -1, 0, false, 1}, {7, 0, 3, true, 4},
        {45, std::nullopt, 3, true, 2}, {2, 0, 8, true, 3}, {1, 10, 1, true, 5}};
    EXPECT_EQ(activeAnchor(requests, cycle)->id, 45);
    requests[2].lastDecode=9;
    EXPECT_EQ(activeAnchor(requests, cycle)->id, 7);
    requests[1].runnable=false;
    EXPECT_EQ(activeAnchor(requests, cycle)->id, 2);
    for(int i=0; i<3; ++i)
        cycle.complete(true);
    EXPECT_FALSE(cycle.priorityTurn());
    EXPECT_EQ(activeAnchor(requests, cycle)->id, 1);
    for(Request &request:requests)
        request.runnable=false;
    EXPECT_EQ(activeAnchor(requests, cycle), requests.end());
}

TEST(RequestSchedulingTest, ActiveBoundsSurviveSustainedUrgentArrivals)
{
    for(int slots=2; slots<=12; ++slots)
    {
        SCOPED_TRACE(slots);
        detail::ActiveRequestCycle cycle;
        std::vector<Request> requests;
        for(int i=0; i<slots; ++i)
            requests.push_back({i, i==0?0:10, cycle.admitted(), true, static_cast<uint64_t>(i+1)});
        std::vector<int> lastServed(slots, 0);
        for(int turn=1; turn<=slots*16; ++turn)
        {
            // Replace the urgent request with a newly admitted one every turn.
            // Its fairness position must follow the background waiters.
            requests[0].lastDecode=cycle.admitted();
            requests[0].arrival=slots+turn;
            std::vector<Request>::iterator selected=activeAnchor(requests, cycle);
            ASSERT_NE(selected, requests.end());
            if(turn%4!=0)
                EXPECT_EQ(selected->id, 0);
            else if(turn==4)
                EXPECT_EQ(selected->id, 1);
            EXPECT_LE(turn-lastServed[selected->id], 4*slots);
            lastServed[selected->id]=turn;
            selected->lastDecode=cycle.complete(true);
            for(int i=1; i<slots; ++i)
                EXPECT_LT(turn-lastServed[i], 4*slots);
        }
    }
}

TEST(RequestSchedulingTest, MixedBatchCapsAggregatePrefillAndFiltersPriorityPeers)
{
    for(int capacity:{1, 17, 511, 512, 513, 1024})
    {
        SCOPED_TRACE(capacity);
        detail::ActiveBatchBudget budget(capacity, 512, 0, true);
        EXPECT_EQ(budget.prefill(false, 10), 0);
        const int first=std::min(7, budget.prefill(true, 0));
        ASSERT_GT(first, 0);
        budget.consume(first, true, true);
        const int second=budget.prefill(false, -1);
        budget.consume(second, true, false);
        EXPECT_EQ(first+second, std::min(512, capacity));
        EXPECT_EQ(budget.prefill(false, 0), 0);
        EXPECT_EQ(budget.available(false), capacity-std::min(512, capacity));

        detail::ActiveBatchBudget fairness(capacity, 512, -10, false);
        EXPECT_EQ(fairness.prefill(true, -10), std::min(512, capacity));
        const int anchor=1;
        fairness.consume(anchor, true, true);
        EXPECT_EQ(fairness.prefill(false, 10), std::min(512, capacity)-anchor);
    }
}

TEST(RequestSchedulingTest, MixedBatchReservesAnchorAgainstPeersAndDrafts)
{
    for(int capacity=1; capacity<=9; ++capacity)
    {
        SCOPED_TRACE(capacity);
        for(bool prefill:{false, true})
        {
            detail::ActiveBatchBudget budget(capacity, 512, 0, false);
            const int peers=budget.available(false);
            EXPECT_EQ(peers, capacity-1);
            budget.consume(peers, false, false);
            EXPECT_EQ(budget.available(false), 0);
            EXPECT_EQ(budget.available(true), 1);
            EXPECT_EQ(budget.prefill(true, 0), 1);
            budget.consume(1, prefill, true);
            EXPECT_EQ(budget.available(true), 0);
            EXPECT_EQ(budget.available(false), 0);
        }
    }
}

TEST(RequestSchedulingTest, MixedPriorityDetectionEntersExitsAndReenters)
{
    for(int prefillYield:{0, 50})
    {
        SCOPED_TRACE(prefillYield);
        std::vector<Request> requests{{1, std::nullopt}, {2, 0}, {3, 10, 0, false}};
        const auto mixed=[&]()
        {
            return detail::mixedActivePriorities(requests.begin(), requests.end(),
                [](const Request &request) { return request.runnable; },
                [](const Request &request) { return request.priority.value_or(0); });
        };
        double debt=13.0;
        int legacyCalls=0;
        const auto share=[&]()
        {
            return detail::activePrefillShare(mixed(), debt, [&]()
            {
                ++legacyCalls;
                return prefillYield==0?-1:0;
            });
        };
        const auto check=[&](bool expectedMixed)
        {
            EXPECT_EQ(mixed(), expectedMixed);
            const int before=legacyCalls;
            EXPECT_EQ(share(), expectedMixed||prefillYield==0?-1:0);
            EXPECT_EQ(legacyCalls-before, expectedMixed?0:1);
            if(expectedMixed)
                EXPECT_EQ(debt, 0.0);
        };
        check(false);
        requests[1].priority=10;
        check(true);
        requests[0].runnable=false;
        check(false);
        requests[0].runnable=true;
        debt=20.0;
        check(true);
        requests[0].priority=10;
        check(false);
        requests[0].priority=std::numeric_limits<int32_t>::min();
        check(true);
    }
}

TEST(RequestSchedulingTest, BatchPreservesSpeculativeIndicesAndAnchorCapacity)
{
    for(int capacity:{1, 2, 9, 17, 511, 512, 513, 1024})
    {
        SCOPED_TRACE(capacity);
        for(bool generating:{false, true})
        {
            BatchHarness batch;
            batch.requests={batchRequest(true, false, generating),
                batchRequest(false, true, true, 0, 20), batchRequest(false, true, true, 0, 20)};
            batch.work={1000, 0, 0};
            batch.build(capacity);
            if(generating)
                ASSERT_EQ(batch.requests[0].indices.size(), 1u);
            else
                EXPECT_GT(batch.requests[0].prefillTokens, 0);
            EXPECT_LE(batch.requests[0].prefillTokens, 512);
            for(size_t i=1; i<batch.requests.size(); ++i)
            {
                const std::vector<int> &indices=batch.requests[i].indices;
                for(size_t j=0; j<indices.size(); ++j)
                {
                    ASSERT_LT(static_cast<size_t>(indices[j]), batch.target.size());
                    EXPECT_EQ(batch.target[indices[j]], (std::pair<size_t, int>{i, static_cast<int>(j)-1}));
                }
            }
        }
    }
    BatchHarness rejected;
    rejected.requests={batchRequest(true, true, true, 0, 8), batchRequest(false, false, true)};
    rejected.work={0, 0};
    rejected.failedDraft=2;
    rejected.build(8);
    EXPECT_EQ(rejected.requests[0].indices, (std::vector<int>{0, 1, 2}));
    EXPECT_EQ(rejected.requests[1].indices, (std::vector<int>{3}));
}

TEST(RequestSchedulingTest, BatchClearsSkippedAndTruncatedDrafts)
{
    BatchHarness batch;
    batch.requests={batchRequest(true, true, true, 0, 5),
        batchRequest(false, true, true, 0, 5), batchRequest(false, true, true, 0, 5)};
    batch.work={0, 0, 0};
    batch.failedPending=1;
    batch.build(4);
    EXPECT_EQ(batch.requests[0].indices, (std::vector<int>{0, 1, 2, 3}));
    EXPECT_TRUE(batch.requests[1].indices.empty());
    EXPECT_TRUE(batch.requests[2].indices.empty());
    for(size_t i=0; i<batch.requests.size(); ++i)
    {
        std::vector<int32_t> draft{10, 11, 12, 13, 14};
        std::vector<int> indices{99, 100};
        detail::retainBatchDraft(draft, indices, batch.requests[i].indices);
        EXPECT_EQ(draft, i==0?(std::vector<int32_t>{10, 11, 12}):std::vector<int32_t>{});
        EXPECT_EQ(indices, batch.requests[i].indices);
        // No draft budget on the next turn: no stale proposal or indices.
        detail::retainBatchDraft(draft, indices, {});
        EXPECT_TRUE(draft.empty());
        EXPECT_TRUE(indices.empty());
    }
    BatchHarness failed;
    failed.requests={batchRequest(true, true, true), batchRequest(false, true, true)};
    failed.work={0, 0};
    failed.failedPending=0;
    failed.build(1);
    EXPECT_TRUE(failed.requests[0].indices.empty());
    EXPECT_EQ(failed.requests[1].indices, (std::vector<int>{0}));
    BatchHarness failedPrefill;
    failedPrefill.requests={batchRequest(true, true, false), batchRequest(false, true, false)};
    failedPrefill.work={0, 1};
    failedPrefill.build(1);
    EXPECT_EQ(failedPrefill.requests[0].prefillTokens, 0);
    EXPECT_EQ(failedPrefill.requests[1].prefillTokens, 1);
}

TEST(RequestSchedulingTest, BatchCapsPrefillAcrossPeersAndPreservesEqualPriorityShare)
{
    for(int capacity:{1, 17, 511, 512, 513, 1024})
    {
        SCOPED_TRACE(capacity);
        BatchHarness batch;
        batch.requests={batchRequest(true, true, false),
            batchRequest(false, true, false), batchRequest(false, false, false, 10)};
        batch.work={7, 2000, 2000};
        batch.build(capacity);
        const int first=std::min(7, capacity);
        EXPECT_EQ(batch.requests[0].prefillTokens, first);
        EXPECT_EQ(batch.requests[1].prefillTokens, std::min(512, capacity)-first);
        EXPECT_EQ(batch.requests[2].prefillTokens, 0);
        EXPECT_EQ(batch.target.size(), static_cast<size_t>(std::min(512, capacity)));
    }
    BatchHarness fairness;
    fairness.requests={batchRequest(true, true, false), batchRequest(false, true, false, 10)};
    fairness.work={7, 2000};
    fairness.build(1024, true, false);
    EXPECT_EQ(fairness.requests[0].prefillTokens, 7);
    EXPECT_EQ(fairness.requests[1].prefillTokens, 505);
    for(int share:{-1, 0, 50})
    {
        SCOPED_TRACE(share);
        BatchHarness equal;
        equal.requests={batchRequest(false, true, false), batchRequest(false, false, true)};
        equal.requests[0].yielding=share>=0;
        equal.work={2000, 0};
        equal.build(1024, false, true, share);
        EXPECT_EQ(equal.requests[0].prefillTokens, share<0?1023:share);
        EXPECT_EQ(equal.requests[1].indices.size(), share>0?0u:1u);
    }
}

TEST(RequestSchedulingTest, SpeculativePrefillPeersPreserveAnchorAllowance)
{
    for(int capacity:{1, 511, 512, 513, 2048})
    {
        for(bool generating:{false, true})
        {
            for(bool priorityTurn:{false, true})
            {
                SCOPED_TRACE(::testing::Message()<<capacity<<", generating="<<generating
                    <<", priorityTurn="<<priorityTurn);
                BatchHarness batch;
                batch.requests={batchRequest(true, false, generating),
                    batchRequest(false, true, false), batchRequest(false, true, false, 10)};
                batch.work={2000, 2000, 2000};
                batch.build(capacity, true, priorityTurn);
                if(generating)
                    EXPECT_EQ(batch.requests[0].indices.size(), 1u);
                else
                    EXPECT_GE(batch.requests[0].prefillTokens, 1);
                const int prefill=batch.requests[0].prefillTokens+batch.requests[1].prefillTokens
                    +batch.requests[2].prefillTokens;
                EXPECT_EQ(prefill, std::min(512, capacity-(generating?1:0)));
                if(priorityTurn)
                    EXPECT_EQ(batch.requests[2].prefillTokens, 0);
            }
        }
    }
    BatchHarness equal;
    equal.requests={batchRequest(true, false, false), batchRequest(false, true, false)};
    equal.work={2000, 2000};
    equal.build(2048, false);
    EXPECT_EQ(equal.requests[0].prefillTokens, 48);
    EXPECT_EQ(equal.requests[1].prefillTokens, 2000);
}

TEST(RequestSchedulingTest, CompatibleSpeculativePrefillsPreserveMixedFairnessBound)
{
    struct ModelRequest {
        int id;
        int32_t priority;
        bool text;
        detail::ActiveService service;
        int services=0;
        int lastTurn=0;
        int maxGap=0;
    };
    detail::ActiveRequestCycle cycle;
    std::vector<ModelRequest> requests{{0, 0, true}, {1, 10, true}, {2, 0, false}};
    for(ModelRequest &request:requests)
        request.service.admit(cycle);
    for(int turn=1; turn<=100; ++turn)
    {
        ASSERT_TRUE(detail::mixedActivePriorities(requests.begin(), requests.end(),
            [](const ModelRequest &request) { return request.text; },
            [](const ModelRequest &request) { return request.priority; }));
        const auto anchor=detail::selectMixedActiveAnchor(requests.begin(), requests.end(), cycle,
            [](const ModelRequest &) { return true; },
            [](const ModelRequest &request) { return request.text; },
            [](const ModelRequest &request) { return request.priority; },
            [](const ModelRequest &request) { return request.service.last(); },
            [](const ModelRequest &request) { return request.id; });
        ASSERT_NE(anchor, requests.end());
        std::vector<ModelRequest *> ordered=detail::compatibleSlotOrder(requests, &*anchor, true,
            [](const ModelRequest &) { return true; }, [](const ModelRequest &) { return true; });
        BatchHarness batch;
        for(ModelRequest *request:ordered)
        {
            batch.requests.push_back(batchRequest(request==&*anchor, request->text, false, request->priority));
            batch.work.push_back(2000);
        }
        batch.build(2048, true, cycle.priorityTurn(), -1, anchor->priority);
        std::vector<ModelRequest *> served;
        int prefill=0;
        for(size_t i=0; i<ordered.size(); ++i)
        {
            prefill+=batch.requests[i].prefillTokens;
            if(batch.requests[i].prefillTokens==0)
                continue;
            ModelRequest &request=*ordered[i];
            ++request.services;
            request.maxGap=std::max(request.maxGap, turn-request.lastTurn);
            request.lastTurn=turn;
            served.push_back(&request);
        }
        EXPECT_EQ(prefill, 512);
        ASSERT_TRUE(detail::recordUsefulBatch(cycle, true, served.begin(), served.end(),
            [](const ModelRequest *) { return true; },
            [](ModelRequest *request, uint64_t service) { request->service.served(service); }));
    }
    for(const ModelRequest &request:requests)
    {
        SCOPED_TRACE(request.id);
        EXPECT_GT(request.services, 0);
        EXPECT_LE(std::max(request.maxGap, 100-request.lastTurn), 12);
    }
}

TEST(RequestSchedulingTest, UsefulBatchChargesPeersAndClearsLifecycle)
{
#ifdef ARBITERAI_ENABLE_LLAMA
    SchedulingSlotEngineTestAccess::expectRetiredSlotIsClean();
#endif
    detail::ActiveRequestCycle cycle;
    std::vector<detail::ActiveService> services(3);
    for(detail::ActiveService &service:services)
        service.admit(cycle);
    std::vector<int> decoded{0, 1, 2};
    std::vector<bool> useful{false, false, false};
    const auto record=[&](bool mixed=true)
    {
        return detail::recordUsefulBatch(cycle, mixed, decoded.begin(), decoded.end(),
            [&](int i) { return useful[i]; },
            [&](int i, uint64_t service) { services[i].served(service); });
    };
    // Failed target work, or a failed draft with no surviving peer.
    EXPECT_FALSE(record());
    EXPECT_EQ(services[0].last(), 1u);
    EXPECT_TRUE(cycle.priorityTurn());
    useful={false, true, true}; // anchor failed; compatible peers succeeded
    EXPECT_TRUE(record());
    EXPECT_EQ(services[0].last(), 1u);
    EXPECT_EQ(services[1].last(), 4u);
    EXPECT_EQ(services[2].last(), 4u);
    services[0].clear(); // cancel, completion or unload finishes the slot
    EXPECT_EQ(services[0].last(), 0u);
    services[0].admit(cycle); // reused slot starts behind existing fairness waiters
    EXPECT_GT(services[0].last(), services[1].last());
    EXPECT_TRUE(record());
    EXPECT_TRUE(record(false)); // equal-priority work stamps peers without a mixed choice
    EXPECT_TRUE(cycle.priorityTurn());
    EXPECT_TRUE(record());
    EXPECT_FALSE(cycle.priorityTurn());
    useful={false, false, false};
    EXPECT_FALSE(record());
    EXPECT_FALSE(cycle.priorityTurn());
    for(detail::ActiveService &service:services)
    {
        service.clear();
        EXPECT_EQ(service.last(), 0u);
    }
    detail::ActiveRequestCycle reloaded;
    EXPECT_TRUE(reloaded.priorityTurn());
    services[0].admit(reloaded);
    EXPECT_EQ(services[0].last(), 1u);
}

TEST(RequestSchedulingTest, AdapterAnchorsKeepCompatibleTurnsAndFairness)
{
    struct AdapterRequest {
        int id;
        int32_t priority;
        uint64_t arrival;
        detail::ActiveService service;
        LoraSet lora;
        bool active=true;
    };
    detail::ActiveRequestCycle cycle;
    const LoraSet first{{nullptr}, {0.5f}};
    const LoraSet second{{nullptr}, {1.0f}};
    std::vector<AdapterRequest> requests{{0, 10, 1, {}, first}, {1, 0, 2, {}, second},
        {2, 0, 3, {}, second}, {3, -1, 4, {}, first, false}};
    for(AdapterRequest &request:requests)
        request.service.admit(cycle);
    std::vector<int> selected;
    for(int turn=0; turn<8; ++turn)
    {
        const auto anchor=detail::selectActiveAnchor(requests.begin(), requests.end(), cycle,
            [](const AdapterRequest &request) { return request.active; },
            [](const AdapterRequest &request) { return request.priority; },
            [](const AdapterRequest &request) { return request.service.last(); },
            [](const AdapterRequest &request) { return request.arrival; });
        ASSERT_NE(anchor, requests.end());
        selected.push_back(anchor->id);
        std::vector<AdapterRequest *> ordered=detail::compatibleSlotOrder(requests, &*anchor, true,
            [](const AdapterRequest &request) { return request.active; },
            [&](const AdapterRequest &request) { return request.lora==anchor->lora; });
        ASSERT_FALSE(ordered.empty());
        EXPECT_EQ(ordered.front(), &*anchor);
        EXPECT_EQ(ordered.size(), anchor->id==0?1u:2u);
        for(AdapterRequest *request:ordered)
            EXPECT_EQ(request->lora, anchor->lora);
        EXPECT_TRUE(detail::recordUsefulBatch(cycle, true, ordered.begin(), ordered.end(),
            [](const AdapterRequest *) { return true; },
            [](AdapterRequest *request, uint64_t service) { request->service.served(service); }));
    }
    EXPECT_EQ(selected, (std::vector<int>{1, 1, 1, 0, 1, 1, 1, 0}));
    std::vector<AdapterRequest *> equal=detail::compatibleSlotOrder(requests, &requests[2], false,
        [](const AdapterRequest &request) { return request.active; },
        [&](const AdapterRequest &request) { return request.lora==second; });
    ASSERT_EQ(equal.size(), 2u);
    EXPECT_EQ(equal[0]->id, 1);
    EXPECT_EQ(equal[1]->id, 2);
}

TEST(RequestSchedulingTest, MixedTextFairnessPreservesMultimodalAdapterProgress)
{
    struct ModelRequest {
        int id;
        int32_t priority;
        bool text;
        LoraSet lora;
        detail::ActiveService service;
        int services=0;
        int lastTurn=0;
        bool runnable=true;
    };
    for(bool generating:{false, true})
    {
        SCOPED_TRACE(generating);
        detail::ActiveRequestCycle cycle;
        const LoraSet textLora{{nullptr}, {0.5f}};
        const LoraSet imageLora{{nullptr}, {1.0f}};
        std::vector<ModelRequest> requests{{0, 0, true, textLora}, {1, 10, true, textLora},
            {2, std::numeric_limits<int32_t>::min(), false, imageLora}};
        for(ModelRequest &request:requests)
            request.service.admit(cycle);
        const auto runnable=[](const ModelRequest &request) { return request.runnable; };
        const auto priority=[](const ModelRequest &request) { return request.priority; };
        for(int turn=1; turn<=100; ++turn)
        {
            ASSERT_TRUE(detail::mixedActivePriorities(requests.begin(), requests.end(),
                [&](const ModelRequest &request) { return runnable(request)&&request.text; }, priority));
            const auto anchor=detail::selectMixedActiveAnchor(requests.begin(), requests.end(), cycle,
                runnable, [](const ModelRequest &request) { return request.text; }, priority,
                [](const ModelRequest &request) { return request.service.last(); },
                [](const ModelRequest &request) { return request.id; });
            ASSERT_NE(anchor, requests.end());
            if(cycle.priorityTurn())
                EXPECT_EQ(anchor->id, 0);
            std::vector<ModelRequest *> ordered=detail::compatibleSlotOrder(requests, &*anchor, true,
                runnable, [&](const ModelRequest &request) { return request.lora==anchor->lora; });
            ASSERT_FALSE(ordered.empty());
            EXPECT_EQ(ordered.front(), &*anchor);
            BatchHarness batch;
            for(ModelRequest *request:ordered)
            {
                batch.requests.push_back(batchRequest(request==&*anchor, false, generating, request->priority));
                batch.work.push_back(2000);
            }
            batch.build(1, true, cycle.priorityTurn(), -1, anchor->priority);
            std::vector<ModelRequest *> served;
            for(size_t i=0; i<ordered.size(); ++i)
            {
                if(batch.requests[i].indices.empty()&&batch.requests[i].prefillTokens==0)
                    continue;
                ++ordered[i]->services;
                EXPECT_LE(turn-ordered[i]->lastTurn, 4*static_cast<int>(requests.size()));
                ordered[i]->lastTurn=turn;
                served.push_back(ordered[i]);
            }
            ASSERT_TRUE(detail::recordUsefulBatch(cycle, true, served.begin(), served.end(),
                [](const ModelRequest *) { return true; },
                [](ModelRequest *request, uint64_t service) { request->service.served(service); }));
        }
        EXPECT_GT(requests[2].services, 0);
        EXPECT_LE(100-requests[2].lastTurn, 12);
        EXPECT_GT(requests[1].services, 0);
        EXPECT_GT(requests[0].services, requests[2].services);
    }
}

} // namespace arbiterAI
