#include "configTestSupport.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/runtimeOptions.h"
#include <gtest/gtest.h>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <cmath>
#include <limits>

namespace arbiterAI
{

namespace
{

nlohmann::json envelope(const nlohmann::json &model)
{
    return {{"schema_version", "1.1.0"}, {"models", nlohmann::json::array({model})}};
}

class ConfigLogCapture {
public:
    ConfigLogCapture():m_sink(std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(1000))
    {
        m_sink->set_level(spdlog::level::warn);
        m_sink->set_pattern("%v");
        spdlog::default_logger()->sinks().push_back(m_sink);
    }

    ~ConfigLogCapture()
    {
        std::vector<spdlog::sink_ptr> &sinks=spdlog::default_logger()->sinks();
        sinks.erase(std::remove(sinks.begin(), sinks.end(), m_sink), sinks.end());
    }

    std::vector<std::string> forFile(const std::filesystem::path &path) const
    {
        std::vector<std::string> result;
        for(const std::string &line:m_sink->last_formatted())
        {
            if(line.find(path.string())!=std::string::npos)
                result.push_back(line);
        }
        return result;
    }

private:
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> m_sink;
};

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

TEST(ModelConfigSchemaTest, EveryExampleConfigValidates)
{
    std::filesystem::path examples=std::filesystem::path(ARBITERAI_SOURCE_DIR)/"examples";
    ASSERT_TRUE(std::filesystem::is_directory(examples))<<examples;

    int checked=0;
    for(const std::filesystem::directory_entry &entry:std::filesystem::recursive_directory_iterator(examples))
    {
        if(!entry.is_regular_file() || entry.path().extension()!=".json")
            continue;

        SCOPED_TRACE(entry.path().string());
        std::ifstream file(entry.path());
        nlohmann::json config=nlohmann::json::parse(file);
        if(!config.is_object() || !config.contains("models") || !config["models"].is_array())
            continue;

        std::string error;
        EXPECT_TRUE(ModelManager::validateConfig(config, error))<<error;
        ++checked;
    }
    EXPECT_GT(checked, 0);
}

TEST(ModelConfigSchemaTest, ExampleDirectoryLoadsMockModelsAndEcho)
{
    ModelManager &manager=ModelManager::instance();
    manager.setConfigSync(false);
    ArbiterAI ai;
    ASSERT_EQ(ai.initialize({std::filesystem::path(ARBITERAI_SOURCE_DIR)/"examples/config"}), ErrorCode::Success);

    for(const std::string &name:{"mock-model", "mock-chat"})
    {
        SCOPED_TRACE(name);
        ASSERT_EQ(manager.getProvider(name), std::optional<std::string>("mock"));
        ChatConfig config;
        config.model=name;
        std::shared_ptr<ChatClient> client=ai.createChatClient(config);
        ASSERT_NE(client, nullptr);
        CompletionRequest request;
        request.messages={{"user", "What is 2 + 2? <echo>4</echo>"}};
        CompletionResponse response;
        ASSERT_EQ(client->completion(request, response), ErrorCode::Success);
        EXPECT_EQ(response.text, "4");

        std::string streamed;
        bool done=false;
        ASSERT_EQ(client->streamingCompletion(request, [&](const std::string &chunk, bool finished)
        {
            streamed+=chunk;
            done=finished;
        }), ErrorCode::Success);
        EXPECT_EQ(streamed, "4");
        EXPECT_TRUE(done);
    }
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

TEST(ModelConfigSchemaTest, SnakeCaseClientBoundsRequireNumericTriples)
{
    for(const std::string &bound:{"min_client_version", "max_client_version"})
    {
        for(const nlohmann::json &value:{nlohmann::json("v0.1.17"), nlohmann::json("0.1"), nlohmann::json(17)})
        {
            SCOPED_TRACE(bound+"="+value.dump());
            std::string error;
            EXPECT_FALSE(ModelManager::validateConfig(envelope({
                {"model", "m"}, {"provider", "mock"}, {"compatibility", {{bound, value}}}}), error));
            EXPECT_NE(error.find(bound), std::string::npos)<<error;
        }
        for(const std::string &value:std::vector<std::string>{"0.1.17", "1.10.200", std::string(100, '9')+".0.0"})
        {
            std::string error;
            EXPECT_TRUE(ModelManager::validateConfig(envelope({
                {"model", "m"}, {"provider", "mock"}, {"compatibility", {{bound, value}}}}), error))<<error;
        }
    }
}

TEST(ModelConfigSchemaTest, LoraDefaultsAcceptNegativeFractionalZeroAndInclusiveFloatBounds)
{
    const double limit=std::numeric_limits<float>::max();
    for(double scale:{-1.5, 0.0, 0.25, -limit, limit})
    {
        SCOPED_TRACE(scale);
        std::string error;
        EXPECT_TRUE(ModelManager::validateConfig(envelope({{"model", "lora"}, {"provider", "llama"},
            {"lora_adapters", {{{"download", {{"url", ""}, {"filename", "adapter.gguf"}}}, {"scale", scale}}}}}), error))<<error;
    }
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

TEST_F(ModelConfigEnforcementTest, MalformedEntriesWarnOnceAndPreservePrefixAndSuffix)
{
    std::filesystem::path path=test::configPath("schema_enforce_cfg/models/models.json");
    nlohmann::json models=nlohmann::json::array({
        {{"model", "before"}, {"provider", "mock"}},
        "a string",
        {{"model", 5}, {"provider", "mock"}},
        {{"model", "good"}, {"provider", "mock"}},
        {{"model", "after"}, {"provider", "mock"}}
    });
    std::ofstream(path)<<nlohmann::json({{"schema_version", "1.1.0"}, {"models", models}});
    ConfigLogCapture logs;

    EXPECT_TRUE(ModelManager::instance().initialize({test::configPath("schema_enforce_cfg")}));
    for(const std::string &name:{"before", "good", "after"})
    {
        EXPECT_TRUE(ModelManager::instance().getModelInfo(name).has_value())<<name;
        EXPECT_EQ(ModelManager::instance().getProvider(name), std::optional<std::string>("mock"));
    }
    EXPECT_EQ(ModelManager::instance().getModelsByRanking().size(), 3u);
    std::vector<std::string> warnings=logs.forFile(path);
    ASSERT_EQ(warnings.size(), 2u);
    for(size_t i=0; i<warnings.size(); ++i)
    {
        std::string error;
        ASSERT_FALSE(ModelManager::validateConfig(envelope(models[i+1]), error));
        EXPECT_EQ(warnings[i], "Skipping model '?' in "+path.string()+
            ": it does not match the schema: "+error+"\n");
    }
}

TEST_F(ModelConfigEnforcementTest, InvalidFilesWarnWithReasonsAndOtherFilesStillLoad)
{
    struct InvalidFile {
        std::string contents;
        std::string reason;
    };
    const std::vector<InvalidFile> cases={
        {"{ invalid json", "parse_error"},
        {"[]", "the root must be an object"},
        {"{}", "the root has no models list"},
        {R"({"models":{}})", "models must be an array"},
        {R"({"schema_version":5,"models":[]})", "type_error"}
    };
    std::filesystem::path path=test::configPath("schema_enforce_cfg/models/invalid.json");
    for(const InvalidFile &invalid:cases)
    {
        SCOPED_TRACE(invalid.contents);
        std::ofstream(path)<<invalid.contents;
        ConfigLogCapture logs;
        EXPECT_TRUE(ModelManager::instance().initialize({test::configPath("schema_enforce_cfg")}));
        EXPECT_TRUE(ModelManager::instance().getModelInfo("good-model").has_value());
        std::vector<std::string> warnings=logs.forFile(path);
        EXPECT_EQ(warnings.size(), 1u);
        if(warnings.size()!=1)
            continue;
        EXPECT_EQ(warnings.front().find("Cannot load model config "+path.string()+": "), 0u);
        EXPECT_NE(warnings.front().find(invalid.reason), std::string::npos)<<warnings.front();
    }
}

TEST_F(ModelConfigEnforcementTest, UnreadableFileWarnsAndOtherFilesStillLoad)
{
    std::filesystem::path path=test::configPath("schema_enforce_cfg/models/unreadable.json");
    std::error_code error;
    std::filesystem::create_symlink(path.parent_path()/"absent-target", path, error);
    if(error)
        GTEST_SKIP()<<"Creating an unreadable config symlink is unavailable: "<<error.message();
    ConfigLogCapture logs;

    EXPECT_TRUE(ModelManager::instance().initialize({test::configPath("schema_enforce_cfg")}));
    EXPECT_TRUE(ModelManager::instance().getModelInfo("good-model").has_value());
    std::vector<std::string> warnings=logs.forFile(path);
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_EQ(warnings.front(), "Cannot load model config "+path.string()+": cannot open file for reading\n");
}

TEST_F(ModelConfigEnforcementTest, OutOfRangeLoraDefaultsAreSkippedWithSchemaErrorsAndValidSiblingsLoad)
{
    nlohmann::json models=nlohmann::json::array({{{"model", "valid-sibling"}, {"provider", "mock"}}});
    const double limit=std::numeric_limits<float>::max();
    int index=0;
    for(double scale:{1e300, -1e300, std::nextafter(limit, INFINITY), std::nextafter(-limit, -INFINITY)})
    {
        models.push_back({{"model", "invalid-lora-"+std::to_string(index++)}, {"provider", "llama"},
            {"lora_adapters", {{{"download", {{"url", ""}, {"filename", "adapter.gguf"}}}, {"scale", scale}}}}});
    }
    std::ofstream(test::configPath("schema_enforce_cfg/models/models.json"))<<nlohmann::json({{"models", models}});
    std::shared_ptr<spdlog::logger> previous=spdlog::default_logger();
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> sink=std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(100);
    spdlog::set_default_logger(std::make_shared<spdlog::logger>("lora-schema", sink));
    const bool initialized=ModelManager::instance().initialize({test::configPath("schema_enforce_cfg")});
    spdlog::set_default_logger(previous);
    EXPECT_TRUE(initialized);
    EXPECT_TRUE(ModelManager::instance().getModelInfo("valid-sibling").has_value());
    std::string log;
    for(const std::string &line:sink->last_formatted())
        log+=line;
    for(int i=0; i<index; ++i)
    {
        const std::string name="invalid-lora-"+std::to_string(i);
        EXPECT_FALSE(ModelManager::instance().getModelInfo(name).has_value());
        EXPECT_NE(log.find("Skipping model '"+name+"'"), std::string::npos)<<log;
    }
    EXPECT_NE(log.find("does not match the schema"), std::string::npos)<<log;
    EXPECT_NE(log.find("scale"), std::string::npos)<<log;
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
