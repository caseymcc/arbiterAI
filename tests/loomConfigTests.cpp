#include "configTestSupport.h"
#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/providers/baseProvider.h"
#include <gtest/gtest.h>
#include <fstream>

namespace arbiterAI
{
namespace
{

nlohmann::json loomModel()
{
    return {
        {"model", "owned-loom"}, {"provider", "loom"}, {"mode", "embedding"},
        {"loom_options", {
            {"package_path", (test::configTestRoot()/"prepared").string()},
            {"card_path", "model.json"}, {"service", "embed"},
            {"preset", "embedding"}, {"variant", "bfp16ebs8"}, {"programs", "source"},
            {"device", "xdna://0?columns=8"},
            {"bounds", {
                {"context_tokens", 128}, {"max_concurrency", 1}, {"max_queue", 2},
                {"max_resident_packages", 1}, {"workers", 2},
                {"host_memory_mb", 2048}, {"device_memory_mb", 1024}
            }}
        }}
    };
}

class LoomConfigTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(ModelManager::instance().initialize({test::emptyLocalConfig()}));
    }
};

TEST_F(LoomConfigTest, InjectionPersistsCompleteSelectionAndBounds)
{
    ModelManager &manager=ModelManager::instance();
    manager.setInjectedConfigDir(test::configTestRoot()/"injected");
    nlohmann::json model=loomModel();
    std::string error;
    ASSERT_TRUE(manager.addModelFromJson(model, error))<<error;
    EXPECT_EQ(manager.getProvider("owned-loom"), std::optional<std::string>("loom"));
    ModelInfo info=manager.getModelInfo("owned-loom").value();
    ASSERT_TRUE(info.loomOptions);
    EXPECT_EQ(info.loomOptions->packagePath, model["loom_options"]["package_path"]);
    EXPECT_EQ(info.loomOptions->cardPath, "model.json");
    EXPECT_EQ(info.loomOptions->service, "embed");
    EXPECT_EQ(info.loomOptions->preset, std::optional<std::string>("embedding"));
    EXPECT_EQ(info.loomOptions->variant, "bfp16ebs8");
    EXPECT_EQ(info.loomOptions->programs, "source");
    EXPECT_EQ(info.loomOptions->device, "xdna://0?columns=8");
    EXPECT_EQ(info.loomOptions->bounds.contextTokens, 128);
    EXPECT_EQ(info.loomOptions->bounds.maxConcurrency, 1);
    EXPECT_EQ(info.loomOptions->bounds.maxQueue, 2);
    EXPECT_EQ(info.loomOptions->bounds.maxResidentPackages, 1);
    EXPECT_EQ(info.loomOptions->bounds.workers, 2);
    EXPECT_EQ(info.loomOptions->bounds.hostMemoryMb, 2048);
    EXPECT_EQ(info.loomOptions->bounds.deviceMemoryMb, 1024);
    nlohmann::json encoded=ModelManager::modelInfoToJson(info);
    EXPECT_EQ(encoded["loom_options"], model["loom_options"]);
    EXPECT_FALSE(encoded.contains("runtime_options"));
    ModelManager::reset();
    ModelManager &restored=ModelManager::instance();
    ASSERT_TRUE(restored.initialize({test::emptyLocalConfig()}));
    restored.setInjectedConfigDir(test::configTestRoot()/"injected");
    restored.loadInjectedConfigs();
    ASSERT_TRUE(restored.getModelInfo("owned-loom"));
    EXPECT_EQ(ModelManager::modelInfoToJson(restored.getModelInfo("owned-loom").value())["loom_options"],
        model["loom_options"]);
}

TEST_F(LoomConfigTest, RejectsMalformedSelectionsWithoutChangingRevisionOrModel)
{
    ModelManager &manager=ModelManager::instance();
    nlohmann::json model=loomModel();
    std::string error;
    ASSERT_TRUE(manager.addModelFromJson(model, error))<<error;
    uint64_t revision=manager.modelRevision();
    const nlohmann::json previous=ModelManager::modelInfoToJson(manager.getModelInfo("owned-loom").value());
    const std::vector<std::pair<std::string, nlohmann::json>> invalid={
        {"/package_path", ""}, {"/package_path", "relative/package"},
        {"/package_path", std::string("/tmp/invalid\0package", 20)},
        {"/card_path", "../model.json"}, {"/card_path", "/tmp/model.json"},
        {"/card_path", "nested/../model.json"}, {"/card_path", "nested//model.json"},
        {"/card_path", "./model.json"}, {"/card_path", "nested\\model.json"},
        {"/card_path", std::string("invalid\0card", 12)},
        {"/service", ""}, {"/variant", ""}, {"/programs", ""}, {"/preset", ""},
        {"/device", "auto"}, {"/device", "cpu://0"},
        {"/bounds/context_tokens", 0}, {"/bounds/context_tokens", 2147483648ULL},
        {"/bounds/max_concurrency", 0}, {"/bounds/max_concurrency", 65}, {"/bounds/max_concurrency", 1.5},
        {"/bounds/max_queue", -1}, {"/bounds/max_queue", 1025},
        {"/bounds/max_resident_packages", 2}, {"/bounds/workers", 65},
        {"/bounds/host_memory_mb", 0}, {"/bounds/device_memory_mb", 0},
        {"/bounds/typo", 1}, {"/unknown", true}, {"/bounds", nullptr}
    };
    for(const auto &entry:invalid)
    {
        SCOPED_TRACE(entry.first+"="+entry.second.dump());
        nlohmann::json update=model;
        update["loom_options"][nlohmann::json::json_pointer(entry.first)]=entry.second;
        error.clear();
        EXPECT_FALSE(manager.updateModelFromJson(update, error));
        EXPECT_FALSE(error.empty());
        EXPECT_EQ(manager.modelRevision(), revision);
        EXPECT_EQ(ModelManager::modelInfoToJson(manager.getModelInfo("owned-loom").value()), previous);
    }
    for(const std::string &key:{"package_path", "card_path", "service", "variant", "programs", "device", "bounds"})
    {
        SCOPED_TRACE(key);
        nlohmann::json update=model;
        update["loom_options"].erase(key);
        EXPECT_FALSE(manager.updateModelFromJson(update, error));
        EXPECT_EQ(manager.modelRevision(), revision);
    }
    for(const std::string &key:{"context_tokens", "max_concurrency", "max_queue",
        "max_resident_packages", "workers", "host_memory_mb", "device_memory_mb"})
    {
        SCOPED_TRACE(key);
        nlohmann::json update=model;
        update["loom_options"]["bounds"].erase(key);
        EXPECT_FALSE(manager.updateModelFromJson(update, error));
        EXPECT_EQ(manager.modelRevision(), revision);
    }
    for(const std::string &field:{"loom_options", "runtime_options", "variants", "file_path",
        "download", "lora_adapters", "backend_priority", "api_format"})
    {
        SCOPED_TRACE(field);
        nlohmann::json invalidModel=model;
        invalidModel["model"]="invalid-new";
        if(field=="loom_options")
            invalidModel.erase(field);
        else if(field=="runtime_options")
            invalidModel[field]={{"n_gpu_layers", 1}};
        else if(field=="variants"||field=="lora_adapters"||field=="backend_priority")
            invalidModel[field]=nlohmann::json::array();
        else if(field=="download")
            invalidModel[field]={{"url", ""}, {"sha256", ""}};
        else
            invalidModel[field]="";
        EXPECT_FALSE(manager.addModelFromJson(invalidModel, error));
        EXPECT_FALSE(manager.getModelInfo("invalid-new"));
        EXPECT_EQ(manager.modelRevision(), revision);
    }
    nlohmann::json foreign=model;
    foreign["provider"]="mock";
    EXPECT_FALSE(manager.addModelFromJson(foreign, error));
}

TEST_F(LoomConfigTest, UpdatesPreserveOrReplaceOptionsAtomicallyAndClearOnProviderChange)
{
    ModelManager &manager=ModelManager::instance();
    nlohmann::json model=loomModel();
    std::string error;
    ASSERT_TRUE(manager.addModelFromJson(model, error))<<error;
    uint64_t revision=manager.modelRevision();
    ASSERT_TRUE(manager.updateModelFromJson({{"model", "owned-loom"}, {"provider", "loom"}, {"ranking", 90}}, error))<<error;
    EXPECT_GT(manager.modelRevision(), revision);
    EXPECT_EQ(ModelManager::modelInfoToJson(manager.getModelInfo("owned-loom").value())["loom_options"], model["loom_options"]);
    nlohmann::json replacement=model["loom_options"];
    replacement["device"]="amdgpu://0";
    replacement["bounds"]["max_queue"]=0;
    replacement.erase("preset");
    ASSERT_TRUE(manager.updateModelFromJson({{"model", "owned-loom"}, {"provider", "loom"},
        {"loom_options", replacement}}, error))<<error;
    EXPECT_EQ(ModelManager::modelInfoToJson(manager.getModelInfo("owned-loom").value())["loom_options"], replacement);
    nlohmann::json incomplete=replacement;
    incomplete.erase("service");
    EXPECT_FALSE(manager.updateModelFromJson({{"model", "owned-loom"}, {"provider", "loom"},
        {"loom_options", incomplete}}, error));
    EXPECT_EQ(ModelManager::modelInfoToJson(manager.getModelInfo("owned-loom").value())["loom_options"], replacement);
    ASSERT_TRUE(manager.updateModelFromJson({{"model", "owned-loom"}, {"provider", "mock"}}, error))<<error;
    EXPECT_FALSE(ModelManager::modelInfoToJson(manager.getModelInfo("owned-loom").value()).contains("loom_options"));
    EXPECT_FALSE(manager.updateModelFromJson({{"model", "owned-loom"}, {"provider", "loom"}}, error));
}

TEST_F(LoomConfigTest, FileOverridesUseTheSameValidatedMergeAndKeepLegacySchema)
{
    std::filesystem::path first=test::configTestRoot()/"first"/"models";
    std::filesystem::path second=test::configTestRoot()/"second"/"models";
    std::filesystem::create_directories(first);
    std::filesystem::create_directories(second);
    nlohmann::json model=loomModel();
    model["mode"]="chat";
    model["input_modalities"]={"text", "image"};
    model["loom_options"]["service"]="vision-chat";
    std::ofstream(first/"models.json")<<nlohmann::json{
        {"schema_version", "1.0.0"}, {"models", nlohmann::json::array({
            model, {{"model", "legacy"}, {"provider", "mock"}}
        })}};
    nlohmann::json invalid=model;
    invalid["loom_options"]["bounds"]["max_concurrency"]=0;
    std::ofstream(second/"models.json")<<nlohmann::json{{"models", nlohmann::json::array({
        {{"model", "owned-loom"}, {"provider", "loom"}, {"ranking", 91}}, invalid
    })}};
    ModelManager::reset();
    ModelManager &manager=ModelManager::instance();
    ASSERT_TRUE(manager.initialize({first.parent_path(), second.parent_path()}));
    ASSERT_TRUE(manager.getModelInfo("owned-loom"));
    EXPECT_EQ(manager.getModelInfo("owned-loom")->ranking, 91);
    EXPECT_TRUE(manager.getModelInfo("owned-loom")->supportsImageInput());
    EXPECT_EQ(ModelManager::modelInfoToJson(manager.getModelInfo("owned-loom").value())["loom_options"], model["loom_options"]);
    EXPECT_TRUE(manager.getModelInfo("legacy"));
    EXPECT_STREQ(MODEL_CONFIG_SCHEMA_VERSION, "1.2.0");
}

TEST_F(LoomConfigTest, FactoryIsAvailableOnlyInEnabledBuilds)
{
    ArbiterAI ai;
    ASSERT_EQ(ai.initialize({test::emptyLocalConfig()}), ErrorCode::Success);
    nlohmann::json model=loomModel();
    model["mode"]="chat";
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(model, error))<<error;
    std::shared_ptr<ChatClient> client=ai.createChatClient("owned-loom");
#ifdef ARBITERAI_ENABLE_LOOM
    ASSERT_NE(client, nullptr);
    EXPECT_EQ(client->getProvider(), "loom");
    std::shared_ptr<BaseProvider> provider=ai.getSharedProvider("loom");
    ASSERT_NE(provider, nullptr);
    EXPECT_EQ(provider->getProviderName(), "loom");
#else
    EXPECT_EQ(client, nullptr);
    EXPECT_EQ(ai.getSharedProvider("loom"), nullptr);
    CompletionRequest request;
    request.model="owned-loom";
    request.messages={{"user", "test"}};
    CompletionResponse response;
    EXPECT_EQ(ai.completion(request, response), ErrorCode::UnsupportedProvider);
#endif
    EXPECT_FALSE(ai.supportModelDownload("loom"));
    EXPECT_EQ(ai.shutdown(), ErrorCode::Success);
}

}
}
