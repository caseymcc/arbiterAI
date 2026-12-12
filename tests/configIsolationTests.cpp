#include "configTestSupport.h"
#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/providers/baseProvider.h"
#include <gtest/gtest.h>
#include <fstream>

namespace arbiterAI
{

class ConfigIsolationTest : public ::testing::Test
{
protected:
    std::filesystem::path m_previousCwd;

    void SetUp() override
    {
        m_previousCwd=std::filesystem::current_path();
        std::filesystem::path ambient=test::configTestRoot()/"ambient-cwd";
        std::filesystem::path defaults=ambient/"arbiterAI_config"/"configs"/"defaults";
        std::filesystem::create_directories(defaults/"models");
        std::filesystem::create_directories(defaults/"backends");
        std::ofstream(defaults/"models"/"ambient.json")<<R"({"models":[{"model":"ambient-model","provider":"mock"}]})";
        std::ofstream(defaults/"backends"/"gpu_backends.json")<<R"({
            "gpu_backends":[{"name":"Ambient GPU","match":["ambient-gpu"],"backend_priority":["rocm"]}]
        })";
        // Simulate an ambient cache without reading the repository's submodule.
        std::filesystem::current_path(ambient);
    }

    void TearDown() override
    {
        std::filesystem::current_path(m_previousCwd);
    }
};

TEST_F(ConfigIsolationTest, DefaultSourceStaysEmptyAcrossResetAndLibraryInitialization)
{
    std::filesystem::path cwd=std::filesystem::current_path();
    std::filesystem::path local=test::configTestRoot()/"local";
    std::filesystem::create_directories(local/"models");
    std::ofstream(local/"models"/"models.json")<<R"({"models":[{"model":"owned-model","provider":"mock"}]})";

    EXPECT_FALSE(ModelManager::instance().initialize());
    EXPECT_TRUE(ModelManager::instance().getModelProviderMap().empty());
    ASSERT_TRUE(ModelManager::instance().initialize({std::filesystem::relative(local, cwd)}));
    EXPECT_EQ(ModelManager::instance().getModelProviderMap(),
        (std::map<std::string, std::string>{{"owned-model", "mock"}}));
    EXPECT_TRUE(ModelManager::instance().getGpuBackendRules().empty());

    ModelManager::reset();
    EXPECT_FALSE(ModelManager::instance().initialize());
    EXPECT_TRUE(ModelManager::instance().getModelProviderMap().empty());
    ASSERT_EQ(ArbiterAI::instance().initialize({local}), ErrorCode::Success);
    EXPECT_EQ(ModelManager::instance().getModelProviderMap(),
        (std::map<std::string, std::string>{{"owned-model", "mock"}}));
    EXPECT_TRUE(ModelManager::instance().getGpuBackendRules().empty());
    EXPECT_FALSE(std::filesystem::exists(test::configTestRoot()/"absent-cache"));
    EXPECT_EQ(std::filesystem::current_path(), cwd);
}

class ExplicitConfigPathTest : public ::testing::TestWithParam<bool> {};

TEST_P(ExplicitConfigPathTest, LoadsOnlySelectedModelsGpuRulesAndConnections)
{
    std::filesystem::path local=test::configTestRoot()/"explicit";
    std::filesystem::create_directories(local/"models");
    std::filesystem::create_directories(local/"backends");
    std::ofstream(local/"models"/"model.json")<<R"({"models":[{"model":"explicit-model","provider":"mock"}]})";
    std::ofstream(local/"backends"/"gpu_backends.json")<<R"({
        "gpu_backends":[{"name":"Owned GPU","match":["owned-gpu"],"disabled_backends":["rocm"],"backend_priority":["vulkan"]}]
    })";
    std::ofstream(local/"connections.json")<<R"({
        "connections":[{"name":"owned-connection","provider":"mock","api_key":"owned-key","models":["explicit-model"]}]
    })";
    std::filesystem::path selected=GetParam()?std::filesystem::relative(local):local;
    ASSERT_EQ(selected.is_relative(), GetParam());
    RemoteConfigOptions source;
    source.enabled=false;
    source.url=(test::configTestRoot()/"unused-local-remote").string();
    source.localPath=test::configTestRoot()/"selected-absent-cache";

    ArbiterAI &ai=ArbiterAI::instance();
    ai.connectionModels.erase("explicit-model");
    ai.providers.erase("owned-connection");
    ASSERT_EQ(ai.initialize({selected}, source), ErrorCode::Success);
    EXPECT_EQ(ModelManager::instance().getModelProviderMap(),
        (std::map<std::string, std::string>{{"explicit-model", "mock"}}));
    ASSERT_EQ(ModelManager::instance().getGpuBackendRules().size(), 1u);
    std::optional<GpuBackendRule> rule=ModelManager::instance().findGpuBackendRule("OWNED-GPU");
    ASSERT_TRUE(rule.has_value());
    EXPECT_EQ(rule->backendPriority, (std::vector<std::string>{"vulkan"}));
    EXPECT_EQ(rule->disabledBackends, (std::vector<std::string>{"rocm"}));
    ASSERT_EQ(ai.connectionModels.count("explicit-model"), 1u);
    EXPECT_EQ(ai.connectionModels.at("explicit-model"), "owned-connection");
    ASSERT_EQ(ai.providers.count("owned-connection"), 1u);
    EXPECT_FALSE(std::filesystem::exists(source.localPath));
    ai.connectionModels.erase("explicit-model");
    ai.providers.erase("owned-connection");
}

INSTANTIATE_TEST_SUITE_P(OwnedPaths, ExplicitConfigPathTest, ::testing::Bool(),
    [](const ::testing::TestParamInfo<bool> &info) { return info.param?"Relative":"Absolute"; });

}
