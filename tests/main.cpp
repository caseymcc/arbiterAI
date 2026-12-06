#include "gtest/gtest.h"
#include "arbiterAI/modelManager.h"

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    arbiterAI::ModelManager::setDefaultConfigSync(false);
    return RUN_ALL_TESTS();
}