#include <gtest/gtest.h>

#include <adapter.h>

TEST(LoomNativePackagingTests, ReportsPinnedIdentity)
{
    EXPECT_EQ(arbiter_loom_abi_version(), 1u);
    EXPECT_STREQ(arbiter_loom_system_revision(), "0c6717c6e97a6c8a319599f48f15f7f888c1558f");
    EXPECT_STREQ(arbiter_loom_library_revision(), "8966651c36f2895cd53ac904e32954f9213a4c55");
}

TEST(LoomNativePackagingTests, HostLifecycle)
{
    for(int iteration=0; iteration < 3; ++iteration)
    {
        arbiter_loom_host *host=nullptr;
        char error[512]="stale";
        ASSERT_EQ(arbiter_loom_host_create(1, &host, error, sizeof(error)), 0) << error;
        EXPECT_NE(host, nullptr);
        EXPECT_STREQ(error, "");
        arbiter_loom_host_release(host);
    }
    arbiter_loom_host_release(nullptr);
}

TEST(LoomNativePackagingTests, RejectsInvalidWorkerBounds)
{
    for(uint32_t workers : {0u, 65u})
    {
        arbiter_loom_host *host=nullptr;
        char error[128]={};
        EXPECT_EQ(arbiter_loom_host_create(workers, &host, error, sizeof(error)), 1);
        EXPECT_EQ(host, nullptr);
        EXPECT_STREQ(error, "Loom worker count must be in [1, 64]");
        arbiter_loom_host_release(host);
    }
}

TEST(LoomNativePackagingTests, RejectsMissingOutputWithBoundedDiagnostic)
{
    char error[5]={'x', 'x', 'x', 'x', 'x'};
    EXPECT_EQ(arbiter_loom_host_create(1, nullptr, error, sizeof(error)), 1);
    EXPECT_STREQ(error, "Loom");
    EXPECT_EQ(arbiter_loom_host_create(1, nullptr, nullptr, 0), 1);
}
