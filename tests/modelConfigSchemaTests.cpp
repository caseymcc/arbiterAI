#include "configTestSupport.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/runtimeOptions.h"
#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <string>

namespace arbiterAI
{

namespace
{

nlohmann::json envelope(const nlohmann::json &model)
{
    return {{"schema_version", "1.1.0"}, {"models", nlohmann::json::array({model})}};
}

} // namespace

TEST(ModelConfigSchemaTest, EveryDefaultConfigValidates)
{
    std::filesystem::path modelsDir=test::copiedPinnedDefaults()/"models";
    ASSERT_TRUE(std::filesystem::is_directory(modelsDir))<<modelsDir;

    int checked=0;
    for(const std::filesystem::directory_entry &entry:std::filesystem::directory_iterator(modelsDir))
    {
        if(entry.path().extension()!=".json")
            continue;

        std::ifstream file(entry.path());
        nlohmann::json config=nlohmann::json::parse(file);
        std::string error;
        EXPECT_TRUE(ModelManager::validateConfig(config, error))<<entry.path().filename().string()<<": "<<error;
        ++checked;
    }
    EXPECT_GT(checked, 0);
}

TEST(ModelConfigSchemaTest, SchemaRuntimeOptionsMatchRegistry)
{
    const nlohmann::json &schema=ModelManager::modelConfigSchema();
    const nlohmann::json &fileSection=schema["properties"]["models"]["items"]["properties"]["runtime_options"];
    nlohmann::json registrySection=runtimeOptionsSchema();

    EXPECT_EQ(fileSection, registrySection)
        <<"schemas/model_config.schema.json's runtime_options differs from the registry; it should read:\n"
        <<registrySection.dump(2);
}

TEST(ModelConfigSchemaTest, SchemaViolationIsReported)
{
    std::string error;
    EXPECT_FALSE(ModelManager::validateConfig(envelope({{"model", "m"}, {"provider", "mock"}, {"ranking", 101}}), error));
    EXPECT_FALSE(error.empty());
}

TEST(ModelConfigSchemaTest, ValidationNeedsNoSchemaFileOnDisk)
{
    std::filesystem::path cwd=std::filesystem::current_path();
    std::filesystem::path empty=test::configTestRoot()/"schema-cwd";
    std::filesystem::create_directories(empty);
    std::filesystem::current_path(empty);

    std::string error;
    bool valid=ModelManager::validateConfig(envelope({{"model", "m"}, {"provider", "mock"}}), error);

    std::filesystem::current_path(cwd);
    std::filesystem::remove_all(empty);
    EXPECT_TRUE(valid)<<error;
}

class ModelConfigEnforcementTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ModelManager::reset();
        std::filesystem::create_directories(test::configPath("schema_enforce_cfg/models"));
        std::ofstream(test::configPath("schema_enforce_cfg/models/models.json"))<<R"({
            "schema_version": "1.1.0",
            "models": [
                {"model": "good-model", "provider": "mock"},
                {"model": "bad-model", "provider": "mock", "runtime_options": {"unlisted_option": true}}
            ]
        })";
        ModelManager::instance().setConfigSync(false);
    }

    void TearDown() override
    {
        std::filesystem::remove_all(test::configPath("schema_enforce_cfg"));
        ModelManager::reset();
    }
};

TEST_F(ModelConfigEnforcementTest, InvalidEntryIsSkippedAtStartupLoad)
{
    EXPECT_TRUE(ModelManager::instance().initialize({test::configPath("schema_enforce_cfg")}));
    EXPECT_TRUE(ModelManager::instance().getModelInfo("good-model").has_value());
    EXPECT_FALSE(ModelManager::instance().getModelInfo("bad-model").has_value());
}

TEST_F(ModelConfigEnforcementTest, AddModelFromJsonRefusesSchemaViolation)
{
    ModelManager::instance().initialize({test::configPath("schema_enforce_cfg")});

    std::string error;
    nlohmann::json model={{"model", "injected"}, {"provider", "mock"}, {"runtime_options", {{"kv_cache_type_k", "q9_9"}}}};
    EXPECT_FALSE(ModelManager::instance().addModelFromJson(model, error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(ModelManager::instance().getModelInfo("injected").has_value());
}

} // namespace arbiterAI
