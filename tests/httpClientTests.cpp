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

} // namespace
} // namespace arbiterAI
