#include "configTestSupport.h"
#include "modelPartialUpdateSupport.h"
#include "server/startupModels.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/modelManager.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>

namespace arbiterAI
{
namespace server
{

class StartupModelsTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelManager::setDefaultClientVersion("0.1.17");
        ModelManager::reset();
        m_root=test::configTestRoot()/"startup";
        std::filesystem::create_directories(m_root/"repo/models");
        m_models=nlohmann::json::array();
        for(const std::string &name:{"saved-harmony", "saved-think", "empty", "absent"})
        {
            nlohmann::json model=test::partialUpdateModel(name);
            if(name=="saved-think"||name=="empty")
                model["api_format"]="harmony";
            m_models.push_back(model);
        }
        std::ofstream(m_root/"repo/models/models.json")<<nlohmann::json{{"models", m_models}};
        ModelManager::instance().initialize({m_root/"repo"});
        m_sink=std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(100);
        m_sink->set_pattern("%l: %v");
        spdlog::default_logger()->sinks().push_back(m_sink);
    }

    void TearDown() override
    {
        ComputeGate::instance().open();
        std::vector<spdlog::sink_ptr> &sinks=spdlog::default_logger()->sinks();
        sinks.erase(std::remove(sinks.begin(), sinks.end(), m_sink), sinks.end());
        ModelManager::setDefaultClientVersion(std::nullopt);
        ModelManager::reset();
    }

    std::map<std::string, std::string> injectedBytes() const
    {
        std::map<std::string, std::string> bytes;
        for(const auto &entry:std::filesystem::directory_iterator(m_root/"injected"))
        {
            std::ifstream file(entry.path());
            bytes[entry.path().filename().string()]=std::string(
                std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        }
        return bytes;
    }

    std::filesystem::path m_root;
    nlohmann::json m_models;
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> m_sink;
};

TEST_F(StartupModelsTest, SavedFormatsOverrideRepoAfterInjectedRestoreWithoutPersistence)
{
    ModelManager &first=ModelManager::instance();
    first.setInjectedConfigDir(m_root/"injected");
    std::string error;
    ASSERT_TRUE(first.updateModelFromJson({{"model", "saved-harmony"}, {"api_format", "harmony"}}, error))<<error;
    ASSERT_TRUE(first.updateModelFromJson({{"model", "saved-think"}, {"api_format", "think_tags"}}, error))<<error;
    for(const std::string &name:{"saved-harmony", "saved-think"})
        std::ofstream(m_root/"injected"/(name+".json"), std::ios::app)<<"\n\n";
    const auto bytes=injectedBytes();
    ASSERT_EQ(bytes.size(), 2u);

    ModelManager::reset();
    ModelManager &restarted=ModelManager::instance();
    restarted.initialize({m_root/"repo"});
    restarted.setInjectedConfigDir(m_root/"injected");
    EXPECT_EQ(restarted.loadInjectedConfigs(), 0);
    EXPECT_EQ(injectedBytes(), bytes);
    EXPECT_EQ(restarted.getModelInfo("saved-harmony")->apiFormat, "think_tags");
    EXPECT_EQ(restarted.getModelInfo("saved-think")->apiFormat, "harmony");
    std::map<std::string, ModelInfo> before;
    for(const nlohmann::json &model:m_models)
        before.emplace(model["model"].get<std::string>(), *restarted.getModelInfo(model["model"]));
    const uint64_t revision=restarted.modelRevision();

    ComputeGate::instance().close("startup test: compute held");
    const auto entries=parseAndApplyStartupModels({{"startup_models", {
        {{"model", "saved-harmony"}, {"api_format", "harmony"}},
        {{"model", "saved-think"}, {"api_format", "think_tags"}},
        {{"model", "empty"}, {"api_format", ""}},
        {{"model", "absent"}}
    }}}, restarted);
    ASSERT_EQ(entries.size(), 4u);
    EXPECT_TRUE(ComputeGate::instance().isClosed());
    EXPECT_GT(restarted.modelRevision(), revision);
    EXPECT_FALSE(restarted.modelRevisionCurrent(revision));
    for(size_t i=0; i<m_models.size(); ++i)
    {
        const std::string name=m_models[i]["model"];
        const ModelInfo after=*restarted.getModelInfo(name);
        nlohmann::json expected=ModelManager::modelInfoToJson(before.at(name));
        if(name=="saved-harmony")
            expected["api_format"]="harmony";
        if(name=="saved-think")
            expected["api_format"]="think_tags";
        EXPECT_EQ(ModelManager::modelInfoToJson(after), expected)<<name;
        EXPECT_EQ(restarted.getProvider(name), std::optional<std::string>("mock"));
    }
    EXPECT_EQ(injectedBytes(), bytes);
    ASSERT_TRUE(restarted.saveOverrides(m_root/"overrides.json"));
    EXPECT_FALSE(std::filesystem::exists(m_root/"overrides.json"));
}

TEST_F(StartupModelsTest, SetterValidatesFormatsAndInvalidatesRevisionOnlyOnChange)
{
    ModelManager &manager=ModelManager::instance();
    const nlohmann::json before=ModelManager::modelInfoToJson(*manager.getModelInfo("empty"));
    const uint64_t revision=manager.modelRevision();
    std::string error;
    EXPECT_FALSE(manager.setModelApiFormat("missing", "harmony", error));
    EXPECT_NE(error.find("missing"), std::string::npos);
    EXPECT_NE(error.find("not found"), std::string::npos);
    EXPECT_FALSE(manager.getModelInfo("missing").has_value());
    EXPECT_EQ(manager.modelRevision(), revision);
    error.clear();
    EXPECT_FALSE(manager.setModelApiFormat("empty", "openai", error));
    EXPECT_NE(error.find("schema"), std::string::npos);
    EXPECT_EQ(ModelManager::modelInfoToJson(*manager.getModelInfo("empty")), before);
    EXPECT_EQ(manager.getProvider("empty"), std::optional<std::string>("mock"));
    EXPECT_EQ(manager.modelRevision(), revision);
    ASSERT_TRUE(manager.setModelApiFormat("empty", "", error))<<error;
    EXPECT_EQ(manager.getModelInfo("empty")->apiFormat, "");
    EXPECT_GT(manager.modelRevision(), revision);
    const uint64_t clearedRevision=manager.modelRevision();
    ASSERT_TRUE(manager.setModelApiFormat("empty", "", error))<<error;
    EXPECT_EQ(manager.modelRevision(), clearedRevision);
}

TEST_F(StartupModelsTest, ApplicationErrorsLogModelAndReasonAndContinue)
{
    ModelManager &manager=ModelManager::instance();
    const uint64_t revision=manager.modelRevision();
    const auto entries=parseAndApplyStartupModels({{"startup_models", {
        {{"model", "missing"}, {"api_format", "harmony"}},
        {{"model", "empty"}, {"api_format", "openai"}},
        {{"model", "saved-harmony"}, {"api_format", "harmony"}}
    }}}, manager);
    EXPECT_EQ(entries.size(), 3u);
    EXPECT_FALSE(manager.getModelInfo("missing").has_value());
    EXPECT_EQ(manager.getModelInfo("empty")->apiFormat, "harmony");
    EXPECT_EQ(manager.getModelInfo("saved-harmony")->apiFormat, "harmony");
    EXPECT_EQ(manager.modelRevision(), revision+1);
    std::vector<std::string> warnings;
    for(const std::string &line:m_sink->last_formatted())
    {
        if(line.find("warning: Failed to apply startup API format")!=std::string::npos)
            warnings.push_back(line);
    }
    ASSERT_EQ(warnings.size(), 2u);
    EXPECT_NE(warnings[0].find("'missing'"), std::string::npos);
    EXPECT_NE(warnings[0].find("not found"), std::string::npos);
    EXPECT_NE(warnings[1].find("'empty'"), std::string::npos);
    EXPECT_NE(warnings[1].find("schema"), std::string::npos);
}

TEST_F(StartupModelsTest, ParsingPreservesStartupLoadSelections)
{
    const auto entries=parseAndApplyStartupModels({{"startup_models", {
        {{"model", "empty"}, {"variant", "Q8_0"}, {"context_size", 8192}, {"locked", true},
            {"devices", {2, "ignored", 0}}, {"runtime_options", {
                {"n_threads", 7}, {"sampling", {{"temperature", 0.2}}},
                {"speculative", {{"n_max", 6}}}}}},
        {{"model", "absent"}, {"context_size", -1}, {"locked", "ignored"}},
        nlohmann::json::object(), 12, {{"model", ""}}
    }}}, ModelManager::instance());
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].model, "empty");
    EXPECT_EQ(entries[0].variant, "Q8_0");
    EXPECT_TRUE(entries[0].apiFormat.empty());
    EXPECT_EQ(entries[0].contextSize, 8192);
    EXPECT_TRUE(entries[0].locked);
    EXPECT_EQ(entries[0].devices, (std::vector<int>{2, 0}));
    RuntimeOptions expected;
    std::vector<std::string> errors;
    ASSERT_TRUE(parseRuntimeOptions({{"n_threads", 7}, {"sampling", {{"temperature", 0.2}}},
        {"speculative", {{"n_max", 6}}}}, expected, errors));
    EXPECT_EQ(runtimeOptionsToJson(entries[0].runtimeOptions), runtimeOptionsToJson(expected));
    EXPECT_EQ(entries[1].contextSize, 0);
    EXPECT_FALSE(entries[1].locked);
    EXPECT_TRUE(entries[1].devices.empty());
    EXPECT_TRUE(parseAndApplyStartupModels(nlohmann::json::object(), ModelManager::instance()).empty());
    EXPECT_TRUE(parseAndApplyStartupModels({{"startup_models", 7}}, ModelManager::instance()).empty());
    EXPECT_TRUE(parseAndApplyStartupModels({{"startup_models", nlohmann::json::array()}},
        ModelManager::instance()).empty());
    EXPECT_THROW(parseAndApplyStartupModels({{"startup_models", {{{"model", 7}}}}},
        ModelManager::instance()), nlohmann::json::type_error);
}

}
}
