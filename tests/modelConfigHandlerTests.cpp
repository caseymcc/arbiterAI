#include "configTestSupport.h"
#include "arbiterAI/modelManager.h"
#include "routes.h"
#include <gtest/gtest.h>
#include <fstream>
#include <regex>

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
