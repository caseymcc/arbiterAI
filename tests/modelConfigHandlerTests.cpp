#include "configTestSupport.h"
#include "modelPartialUpdateSupport.h"
#include "completionTestProvider.h"
#include "arbiterAI/modelManager.h"
#include "routes.h"
#include <gtest/gtest.h>
#include <fstream>
#include <regex>
#include <cstdlib>
#include <iostream>

namespace arbiterAI
{
namespace server
{

class ModelConfigHandlerTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        setOverridePath("");
        ModelManager::setDefaultClientVersion("0.1.17");
        ModelManager::reset();
        ASSERT_TRUE(ModelManager::instance().initialize({test::emptyLocalConfig()}));
        m_dir=test::configTestRoot()/"injected";
        ModelManager::instance().setInjectedConfigDir(m_dir);
    }

    void TearDown() override
    {
        ModelManager::setDefaultClientVersion(std::nullopt);
        ModelManager::reset();
    }

    static nlohmann::json model(const std::string &name, const nlohmann::json &range=nullptr)
    {
        nlohmann::json entry={{"model", name}, {"provider", "mock"}};
        if(!range.is_null())
            entry["compatibility"]=range;
        return entry;
    }

    static httplib::Response call(void (*handler)(const httplib::Request &, httplib::Response &), const nlohmann::json &body)
    {
        httplib::Request request;
        request.body=body.dump();
        httplib::Response response;
        response.status=200;
        handler(request, response);
        return response;
    }

    nlohmann::json persisted(const std::string &name) const
    {
        std::ifstream file(m_dir/(name+".json"));
        return nlohmann::json::parse(file);
    }

    std::string persistedBytes(const std::string &name) const
    {
        std::ifstream file(m_dir/(name+".json"));
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }

    void expectInvalidUpdate(const nlohmann::json &body)
    {
        httplib::Response response;
        ASSERT_NO_THROW(response=call(handleUpdateModelConfig, body));
        EXPECT_EQ(response.status, 400);
        EXPECT_EQ(nlohmann::json::parse(response.body)["error"]["type"], "invalid_request_error");
        EXPECT_TRUE(std::filesystem::is_empty(m_dir));
    }

    std::filesystem::path m_dir;
};

TEST_F(ModelConfigHandlerTest, SinglePostAndPutRefuseInvalidRanges)
{
    for(auto handler:{handleAddModelConfig, handleUpdateModelConfig})
    {
        for(const nlohmann::json &range:{nlohmann::json{{"min_client_version", "0.1.18"}},
            nlohmann::json{{"max_client_version", "0.1.16"}},
            nlohmann::json{{"min_client_version", std::string(100, '9')+".0.0"}}})
        {
            httplib::Response response=call(handler, model("rejected", range));
            EXPECT_EQ(response.status, 400);
            nlohmann::json error=nlohmann::json::parse(response.body);
            const std::string message=error.value("error", nlohmann::json::object()).value("message", "");
            EXPECT_NE(message.find("model 'rejected'"), std::string::npos);
            EXPECT_NE(message.find("client version 0.1.17"), std::string::npos);
            EXPECT_NE(message.find(range.contains("min_client_version")
                ?"["+range["min_client_version"].get<std::string>()+", unbounded]":"[unbounded, 0.1.16]"), std::string::npos);
            EXPECT_FALSE(ModelManager::instance().getModelInfo("rejected"));
            EXPECT_TRUE(std::filesystem::is_empty(m_dir));
            ModelManager::instance().removeModel("rejected");
        }
        for(const std::string &bound:{"min_client_version", "max_client_version"})
        {
            for(const std::string &bad:{"v0.1.17", "0.1"})
            {
                httplib::Response response=call(handler, model("malformed", {{bound, bad}}));
                EXPECT_EQ(response.status, 400);
                EXPECT_NE(response.body.find(bound), std::string::npos);
                EXPECT_FALSE(ModelManager::instance().getModelInfo("malformed"));
                EXPECT_TRUE(std::filesystem::is_empty(m_dir));
            }
        }
    }
}

TEST_F(ModelConfigHandlerTest, SingleAndBatchFormatOnlyPutPreserveExistingCatalog)
{
    for(bool batch:{false, true})
    {
        SCOPED_TRACE(batch);
        const std::string name=batch?"batch-partial":"single-partial";
        ASSERT_EQ(call(handleAddModelConfig, test::partialUpdateModel(name)).status, 201);
        nlohmann::json expected=persisted(name);
        const nlohmann::json patch={{"model", name}, {"api_format", "harmony"}};
        const httplib::Response response=call(handleUpdateModelConfig,
            batch?nlohmann::json{{"models", nlohmann::json::array({patch})}}:patch);
        EXPECT_EQ(response.status, 200)<<response.body;
        EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"updated", {name}}, {"added", nlohmann::json::array()}}));
        expected["api_format"]="harmony";
        const ModelInfo info=*ModelManager::instance().getModelInfo(name);
        EXPECT_EQ(info.apiFormat, "harmony");
        EXPECT_EQ(info.ranking, 92);
        EXPECT_EQ(info.provider, "mock");
        EXPECT_EQ(ModelManager::instance().getProvider(name), std::optional<std::string>("mock"));
        EXPECT_EQ(ModelManager::modelInfoToJson(info), expected);
        EXPECT_EQ(persisted(name), expected);
    }
}

TEST_F(ModelConfigHandlerTest, FormatPutSplitsNextChatHarmonyWithoutReinitializingProvider)
{
    const std::string raw=
        "[im_start]assistant[meta_sep]analysis[im_sep]Let me reason.[im_end]"
        "[im_start]assistant[meta_sep]final[im_sep]The answer is 4.[im_end]";
    class HarmonyProvider : public test::CompletionTestProvider {
    public:
        std::string raw;
        ErrorCode completion(const CompletionRequest &request, const ModelInfo &model,
            CompletionResponse &response) override
        {
            const ErrorCode result=CompletionTestProvider::completion(request, model, response);
            response.text=raw;
            return result;
        }
    };
    ArbiterAI &ai=ArbiterAI::instance();
    struct Restore {
        ArbiterAI &ai;
        bool initialized;
        std::map<std::string, std::unique_ptr<BaseProvider>> providers;
        ~Restore()
        {
            ai.providers=std::move(providers);
            ai.initialized=initialized;
        }
    } restore{ai, ai.initialized, std::move(ai.providers)};
    ai.providers.clear();
    ai.initialized=true;
    auto owned=std::make_unique<HarmonyProvider>();
    HarmonyProvider *provider=owned.get();
    provider->raw=raw;
    ai.providers["mock"]=std::move(owned);
    ASSERT_EQ(call(handleAddModelConfig, model("live-format")).status, 201);
    const nlohmann::json chat={{"model", "live-format"},
        {"messages", {{{"role", "user"}, {"content", "What is 2+2?"}}}}};
    const httplib::Response before=call(handleChatCompletions, chat);
    ASSERT_EQ(before.status, 200)<<before.body;
    EXPECT_EQ(nlohmann::json::parse(before.body)["choices"][0]["message"]["content"], raw);

    const httplib::Response updated=call(handleUpdateModelConfig,
        {{"model", "live-format"}, {"api_format", "harmony"}});
    ASSERT_EQ(updated.status, 200)<<updated.body;
    const httplib::Response after=call(handleChatCompletions, chat);
    ASSERT_EQ(after.status, 200)<<after.body;
    const nlohmann::json message=nlohmann::json::parse(after.body)["choices"][0]["message"];
    EXPECT_EQ(message.value("reasoning_content", ""), "Let me reason.");
    EXPECT_EQ(message["content"], "The answer is 4.");
    EXPECT_EQ(message["content"].get<std::string>().find("[meta_sep]"), std::string::npos);
    EXPECT_EQ(message["content"].get<std::string>().find("[im_"), std::string::npos);
    EXPECT_EQ(provider->completionCalls, 2);
    EXPECT_EQ(ai.providers.at("mock").get(), provider);
}

// A malformed item currently asserts inside const JSON subscripting. Keep it in
// a child so an abort is reported as a failed normal-exit assertion by the runner.
TEST_F(ModelConfigHandlerTest, MissingBatchModelReturnsStructured400WithoutAborting)
{
    EXPECT_EXIT({
        const httplib::Response response=call(handleUpdateModelConfig,
            {{"models", nlohmann::json::array({nlohmann::json{{"api_format", "harmony"}}})}});
        const nlohmann::json body=nlohmann::json::parse(response.body);
        const bool valid=response.status==400&&body["error"]["type"]=="invalid_request_error";
        std::cerr<<"expected structured 400, got "<<response.status<<" "<<response.body;
        std::_Exit(valid?0:1);
    }, ::testing::ExitedWithCode(0), "");
}

TEST_F(ModelConfigHandlerTest, NonStringModelReturnsStructured400WithoutThrowing)
{
    for(bool batch:{false, true})
    {
        SCOPED_TRACE(batch);
        const nlohmann::json item={{"model", 17}, {"provider", "mock"}};
        expectInvalidUpdate(batch?nlohmann::json{{"models", nlohmann::json::array({item})}}:item);
    }
}

TEST_F(ModelConfigHandlerTest, NonObjectBatchItemsReturnStructured400WithoutThrowing)
{
    for(const nlohmann::json &item:{nlohmann::json(nullptr), nlohmann::json(17),
        nlohmann::json("invalid"), nlohmann::json::array()})
    {
        SCOPED_TRACE(item.dump());
        expectInvalidUpdate({{"models", nlohmann::json::array({item})}});
    }
}

TEST_F(ModelConfigHandlerTest, PutCreationRequiresProvider)
{
    ModelManager &manager=ModelManager::instance();
    for(bool batch:{false, true})
    {
        SCOPED_TRACE(batch);
        const std::string name=batch?"batch-created":"single-created";
        nlohmann::json entry={{"model", name}, {"api_format", "harmony"}};
        const uint64_t revision=manager.modelRevision();
        const httplib::Response rejected=call(handleUpdateModelConfig,
            batch?nlohmann::json{{"models", nlohmann::json::array({entry})}}:entry);
        EXPECT_EQ(rejected.status, 400)<<rejected.body;
        EXPECT_EQ(nlohmann::json::parse(rejected.body)["error"]["type"], "invalid_request_error");
        EXPECT_NE(rejected.body.find("provider"), std::string::npos);
        EXPECT_FALSE(manager.getModelInfo(name));
        EXPECT_FALSE(manager.getProvider(name));
        EXPECT_EQ(manager.modelRevision(), revision);
        EXPECT_FALSE(std::filesystem::exists(m_dir/(name+".json")));

        entry["provider"]="mock";
        const httplib::Response created=call(handleUpdateModelConfig,
            batch?nlohmann::json{{"models", nlohmann::json::array({entry})}}:entry);
        EXPECT_EQ(created.status, 200)<<created.body;
        EXPECT_EQ(nlohmann::json::parse(created.body),
            nlohmann::json({{"updated", nlohmann::json::array()}, {"added", {name}}}));
        ASSERT_TRUE(manager.getModelInfo(name));
        EXPECT_EQ(manager.getModelInfo(name)->apiFormat, "harmony");
        EXPECT_EQ(persisted(name)["provider"], "mock");
    }
    const httplib::Response post=call(handleAddModelConfig, {{"model", "post-without-provider"}});
    EXPECT_EQ(post.status, 400)<<post.body;
    EXPECT_FALSE(manager.getModelInfo("post-without-provider"));
    std::string error;
    EXPECT_FALSE(ModelManager::validateConfig(
        {{"models", nlohmann::json::array({nlohmann::json{{"model", "file-without-provider"}}})}}, error));
}

TEST_F(ModelConfigHandlerTest, RejectedPartialUpdatesPreserveCatalogRevisionAndPersistedBytes)
{
    ModelManager &manager=ModelManager::instance();
    ASSERT_EQ(call(handleAddModelConfig, test::partialUpdateModel("unchanged")).status, 201);
    const nlohmann::json before=ModelManager::modelInfoToJson(*manager.getModelInfo("unchanged"));
    const std::string bytes=persistedBytes("unchanged");
    const uint64_t revision=manager.modelRevision();
    for(const nlohmann::json &invalid:{
        nlohmann::json{{"api_format", "unsupported"}},
        nlohmann::json{{"runtime_options", {{"sampling", {{"top_p", 2}}}}}},
        nlohmann::json{{"compatibility", {{"min_client_version", "0.1.18"}}}}})
    {
        SCOPED_TRACE(invalid.dump());
        nlohmann::json entry=invalid;
        entry["model"]="unchanged";
        entry["provider"]="openai";
        entry["ranking"]=12;
        const httplib::Response rejected=call(handleUpdateModelConfig, entry);
        EXPECT_EQ(rejected.status, 400)<<rejected.body;
        const nlohmann::json body=nlohmann::json::parse(rejected.body);
        EXPECT_EQ(body["error"]["type"], "invalid_request_error");
        EXPECT_NE(body["error"]["message"].get<std::string>().find(
            invalid.contains("compatibility")?"client version":"schema"), std::string::npos);
        EXPECT_EQ(ModelManager::modelInfoToJson(*manager.getModelInfo("unchanged")), before);
        EXPECT_EQ(manager.getProvider("unchanged"), std::optional<std::string>("mock"));
        EXPECT_EQ(manager.modelRevision(), revision);
        EXPECT_EQ(persistedBytes("unchanged"), bytes);
    }
}

TEST_F(ModelConfigHandlerTest, PostDistinguishesCompatibilityErrorsFromDuplicates)
{
    const std::string name="already exists";
    httplib::Response rejected=call(handleAddModelConfig,
        model(name, {{"min_client_version", "0.1.18"}}));
    EXPECT_EQ(rejected.status, 400);
    const std::string message=nlohmann::json::parse(rejected.body)["error"]["message"];
    EXPECT_NE(message.find("model '"+name+"'"), std::string::npos);
    EXPECT_NE(message.find("[0.1.18, unbounded]"), std::string::npos);
    EXPECT_NE(message.find("client version 0.1.17"), std::string::npos);
    EXPECT_FALSE(ModelManager::instance().getModelInfo(name));
    EXPECT_TRUE(std::filesystem::is_empty(m_dir));

    ASSERT_EQ(call(handleAddModelConfig, model(name)).status, 201);
    const nlohmann::json before=persisted("already_exists");
    httplib::Response duplicate=call(handleAddModelConfig, model(name));
    EXPECT_EQ(duplicate.status, 409);
    EXPECT_EQ(nlohmann::json::parse(duplicate.body)["error"]["message"], "Model already exists: "+name);
    EXPECT_EQ(persisted("already_exists"), before);
}

TEST_F(ModelConfigHandlerTest, PostRollsBackEarlierAdditionsWhilePutKeepsEarlierUpdates)
{
    nlohmann::json request={{"models", {model("first"), model("later", {{"min_client_version", "0.1.18"}})}}};
    httplib::Response post=call(handleAddModelConfig, request);
    EXPECT_EQ(post.status, 400);
    EXPECT_NE(post.body.find("client version 0.1.17"), std::string::npos);
    EXPECT_FALSE(ModelManager::instance().getModelInfo("first"));
    EXPECT_FALSE(ModelManager::instance().getProvider("first"));
    EXPECT_FALSE(ModelManager::instance().getModelInfo("later"));
    EXPECT_TRUE(std::filesystem::is_empty(m_dir));
    ModelManager::instance().removeModel("first");
    ModelManager::instance().removeModel("later");

    ASSERT_EQ(call(handleAddModelConfig, model("first")).status, 201);
    request["models"][0]["ranking"]=73;
    httplib::Response put=call(handleUpdateModelConfig, request);
    EXPECT_EQ(put.status, 400);
    ASSERT_TRUE(ModelManager::instance().getModelInfo("first"));
    EXPECT_EQ(ModelManager::instance().getModelInfo("first")->ranking, 73);
    EXPECT_EQ(persisted("first")["ranking"], 73);
    EXPECT_FALSE(ModelManager::instance().getModelInfo("later"));
    EXPECT_FALSE(std::filesystem::exists(m_dir/"later.json"));
}

TEST_F(ModelConfigHandlerTest, GetAndPersistenceRoundTripMergedRanges)
{
    nlohmann::json original=model("roundtrip", {{"min_client_version", "0.1.10"}, {"max_client_version", "0.1.20"}});
    original["runtime_options"]={{"n_batch", 128}};
    original["backend_priority"]={"vulkan"};
    original["api_format"]="harmony";
    ASSERT_EQ(call(handleAddModelConfig, original).status, 201);
    for(const nlohmann::json &range:{nlohmann::json(nullptr), nlohmann::json{{"min_client_version", "0.1.17"}},
        nlohmann::json{{"max_client_version", "0.1.17"}}, nlohmann::json::object()})
    {
        ASSERT_EQ(call(handleUpdateModelConfig, model("roundtrip", range)).status, 200);
        httplib::Request request;
        const std::string path="/api/models/config/roundtrip";
        const std::regex route("/api/models/config/(.+)");
        ASSERT_TRUE(std::regex_match(path, request.matches, route));
        httplib::Response response;
        response.status=200;
        handleGetModelConfig(request, response);
        ASSERT_EQ(response.status, 200);
        const nlohmann::json actual=nlohmann::json::parse(response.body);
        const nlohmann::json expected=range.is_null()?original["compatibility"]:range;
        if(expected.empty())
            EXPECT_FALSE(actual.contains("compatibility"));
        else
            EXPECT_EQ(actual.value("compatibility", nlohmann::json()), expected);
        EXPECT_EQ(persisted("roundtrip"), actual);
        EXPECT_EQ(actual["runtime_options"], original["runtime_options"]);
        EXPECT_EQ(actual["backend_priority"], original["backend_priority"]);
        EXPECT_EQ(actual["api_format"], "harmony");
    }
}

}
}
