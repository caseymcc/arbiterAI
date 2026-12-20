#include "httpTestServer.h"

#include "arbiterAI/providers/openai.h"

#include <cpr/cpr.h>
#include <gtest/gtest.h>

namespace arbiterAI
{
namespace
{

class HttpClientTest:public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(m_server.start())<<"Loopback fixture did not become ready";
    }

    tests::HttpTestServer m_server;
};

TEST_F(HttpClientTest, HealthAndLoadedModelRoutes)
{
    cpr::Response health=cpr::Get(cpr::Url{m_server.url()+"/health"}, cpr::Timeout{2000});
    ASSERT_EQ(health.status_code, 200);
    nlohmann::json body=nlohmann::json::parse(health.text);
    EXPECT_EQ(body.at("status"), "ok");
    EXPECT_EQ(body.at("version"), "test-fixture");

    cpr::Response loaded=cpr::Get(cpr::Url{m_server.url()+"/api/models/loaded"}, cpr::Timeout{2000});
    ASSERT_EQ(loaded.status_code, 200);
    body=nlohmann::json::parse(loaded.text);
    ASSERT_EQ(body.at("models").size(), 1u);
    EXPECT_EQ(body.at("models").at(0).at("model"), tests::HttpTestServer::model);
    EXPECT_EQ(body.at("models").at(0).at("state"), "Loaded");

    std::vector<tests::HttpTestRequest> requests=m_server.requests();
    ASSERT_EQ(requests.size(), 2u);
    EXPECT_EQ(requests[0].path, "/health");
    EXPECT_EQ(requests[1].path, "/api/models/loaded");
    for(const tests::HttpTestRequest &request:requests)
    {
        EXPECT_EQ(request.method, "GET");
        EXPECT_EQ(request.host, m_server.host());
    }
}

TEST_F(HttpClientTest, OpenAIModelDiscoveryUsesConfiguredEndpointAndKey)
{
    OpenAI provider;
    provider.setApiUrl(m_server.url()+"/v1");
    provider.setApiKey("discovery-key");
    provider.initialize({});
    std::vector<std::string> models;

    ASSERT_EQ(provider.getAvailableModels(models), ErrorCode::Success);
    EXPECT_EQ(models, (std::vector<std::string>{tests::HttpTestServer::model}));
    std::vector<tests::HttpTestRequest> requests=m_server.requests();
    ASSERT_EQ(requests.size(), 1u);
    EXPECT_EQ(requests[0].method, "GET");
    EXPECT_EQ(requests[0].path, "/v1/models");
    EXPECT_EQ(requests[0].host, m_server.host());
    EXPECT_EQ(requests[0].authorization, "Bearer discovery-key");
}

TEST_F(HttpClientTest, OpenAIPromptCacheKeyUsesBodyInBothModesIncludingExplicitEmpty)
{
    OpenAI provider;
    provider.setApiUrl(m_server.url()+"/v1");
    provider.setApiKey("affinity-key");
    provider.initialize({});
    ModelInfo model;
    model.model=tests::HttpTestServer::model;
    CompletionRequest request;
    request.model=model.model;
    request.messages={{"user", "continue"}};
    size_t sent=0;
    for(const std::optional<std::string> &key:
        std::vector<std::optional<std::string>>{std::nullopt, "", "Task/A aB"})
    {
        SCOPED_TRACE(key.value_or("<absent>"));
        request.prompt_cache_key=key;
        CompletionResponse response{};
        ASSERT_EQ(provider.completion(request, model, response), ErrorCode::Success);
        EXPECT_EQ(response.text, tests::HttpTestServer::completionText);
        std::string streamed;
        ASSERT_EQ(provider.streamingCompletion(request, [&streamed](const std::string &text)
        {
            streamed+=text;
        }), ErrorCode::Success);
        EXPECT_EQ(streamed, tests::HttpTestServer::completionText);
        const std::vector<tests::HttpTestRequest> captured=m_server.requests();
        ASSERT_EQ(captured.size(), sent+2);
        for(size_t i=sent; i<captured.size(); ++i)
        {
            const tests::HttpTestRequest &wire=captured[i];
            EXPECT_EQ(wire.method, "POST");
            EXPECT_EQ(wire.path, "/v1/chat/completions");
            EXPECT_EQ(wire.body.at("stream"), i==sent+1);
            EXPECT_FALSE(wire.hasSessionAffinity);
            ASSERT_EQ(wire.body.contains("prompt_cache_key"), key.has_value());
            if(key.has_value())
                EXPECT_EQ(wire.body.at("prompt_cache_key"), *key);
        }
        sent+=2;
    }
}

TEST_F(HttpClientTest, OpenAIForwardsExplicitCheckpointHintsInBothModes)
{
    OpenAI provider;
    provider.setApiUrl(m_server.url()+"/v1");
    provider.initialize({});
    CompletionRequest request;
    request.model=tests::HttpTestServer::model;
    request.api_key="owned-loopback";
    request.messages={{"system", "instructions"}, {"user", "guidelines"}, {"user", "task"}};
    request.messages[1].cacheCheckpoint=true;
    ModelInfo model;
    model.model=request.model;
    model.provider="openai";
    CompletionResponse response;
    ASSERT_EQ(provider.completion(request, model, response), ErrorCode::Success);
    ASSERT_EQ(provider.streamingCompletion(request, [](const std::string &) {}), ErrorCode::Success);
    const std::vector<tests::HttpTestRequest> sent=m_server.requests();
    ASSERT_EQ(sent.size(), 2u);
    for(const tests::HttpTestRequest &wire:sent)
    {
        EXPECT_EQ(wire.body["messages"][1].value("cache_checkpoint", false), true);
        EXPECT_FALSE(wire.body["messages"][0].contains("cache_checkpoint"));
        EXPECT_FALSE(wire.body["messages"][2].contains("cache_checkpoint"));
        EXPECT_EQ(wire.body["messages"][1]["content"], "guidelines");
    }
}

} // namespace
} // namespace arbiterAI
