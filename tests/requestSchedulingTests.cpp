#include "arbiterAI/requestScheduling.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <deque>
#include <vector>

namespace arbiterAI
{
namespace
{

struct Request {
    int id=0;
    int32_t priority=0;
    uint64_t lastDecode=0;
    bool runnable=true;
};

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

    EXPECT_EQ(detail::takeWaitingRequest(tokenizer).id, 90);
    EXPECT_EQ(detail::takeWaitingRequest(tokenizer).id, 2);
    EXPECT_EQ(detail::takeWaitingRequest(tokenizer).id, 45);
    EXPECT_TRUE(tokenizer.empty());
    EXPECT_EQ(detail::takeWaitingRequest(admission).id, 45);
    EXPECT_EQ(detail::takeWaitingRequest(admission).id, 90);
    EXPECT_EQ(detail::takeWaitingRequest(admission).id, 2);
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

// Baseline failures recorded in step 1. Enable when steps 3 and 4 supply
// the priority-aware waiting and active policies, respectively.
TEST(RequestSchedulingTest, DISABLED_WaitingUrgency)
{
    std::deque<Request> requests{{1, 10}, {2, 0}};

    EXPECT_EQ(detail::takeWaitingRequest(requests).id, 2);
}

TEST(RequestSchedulingTest, DISABLED_ActiveUrgency)
{
    std::vector<Request> requests{{1, 10, 1}, {2, 0, 2}};

    ASSERT_NE(activeRequest(requests), requests.end());
    EXPECT_EQ(activeRequest(requests)->id, 2);
}

} // namespace arbiterAI
