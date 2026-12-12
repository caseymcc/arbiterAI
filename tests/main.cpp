#include "gtest/gtest.h"
#include "configTestSupport.h"

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    arbiterAI::test::installConfigIsolation();
    return RUN_ALL_TESTS();
}
