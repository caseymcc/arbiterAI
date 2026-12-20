#include "arbiterAI/requestScheduling.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <vector>

namespace arbiterAI
{
namespace
{

struct Request {
    int id=0;
    std::optional<int32_t> priority;
    uint64_t lastDecode=0;
    bool runnable=true;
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

// Active urgency remains a recorded baseline for step 4.
TEST(RequestSchedulingTest, DISABLED_ActiveUrgency)
{
    std::vector<Request> requests{{1, 10, 1}, {2, 0, 2}};

    ASSERT_NE(activeRequest(requests), requests.end());
    EXPECT_EQ(activeRequest(requests)->id, 2);
}

} // namespace arbiterAI
