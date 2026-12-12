#include <gtest/gtest.h>

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/providers/openai.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>
#include <cstdlib>
#include <string>
#include <vector>

namespace arbiterAI
{

// Helper: check whether the remote server is reachable.
static bool isServerReachable(const std::string &serverUrl)
{
    auto response=cpr::Get(
        cpr::Url{serverUrl+"/health"},
        cpr::Timeout{3000});

    if(response.error || response.status_code!=200)
        return false;

    try
    {
        auto j=nlohmann::json::parse(response.text);
        return j.value("status", "")=="ok";
    }
    catch(...)
    {
        return false;
    }
}

// Helper: find a model that is currently loaded and ready for inference
// on the remote server.  Returns empty string if none.
static std::string getLoadedModel(const std::string &serverUrl)
{
    auto response=cpr::Get(
        cpr::Url{serverUrl+"/api/models/loaded"},
        cpr::Timeout{5000});

    if(response.error || response.status_code!=200)
        return "";

    try
    {
        auto j=nlohmann::json::parse(response.text);
        if(!j.contains("models") || !j["models"].is_array())
            return "";

        for(const auto &m : j["models"])
        {
            std::string state=m.value("state", "");
            if(state=="Loaded")
            {
                return m.value("model", "");
            }
        }
    }
    catch(...)
    {
    }
    return "";
}

class ServerConnectTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        const char *configuredUrl=std::getenv("ARBITERAI_TEST_SERVER_URL");
        if(!configuredUrl || !*configuredUrl)
        {
            GTEST_SKIP()<<"Set ARBITERAI_TEST_SERVER_URL to opt into live-server checks";
        }
        m_serverUrl=configuredUrl;
        while(!m_serverUrl.empty() && m_serverUrl.back()=='/')
            m_serverUrl.pop_back();
        if(!isServerReachable(m_serverUrl))
        {
            GTEST_SKIP()<<"Requested arbiterAI server not reachable or unhealthy at "<<m_serverUrl;
        }
    }

    std::string m_serverUrl;
};

// These tests require a loaded model on the explicitly requested server.
class ServerCompletionTest : public ServerConnectTest {
protected:
    void SetUp() override
    {
        ServerConnectTest::SetUp();
        if(IsSkipped())
            return;

        m_remoteModel=getLoadedModel(m_serverUrl);
        if(m_remoteModel.empty())
        {
            GTEST_SKIP()<<"No loaded model found at "<<m_serverUrl<<"/api/models/loaded";
        }

        ModelManager::reset();
        m_librarySetup=true;
        ModelManager::instance().setConfigSync(false);
        ModelInfo info;
        info.model=m_remoteModel;
        info.provider="openai";
        info.contextWindow=131072;
        info.maxTokens=4096;
        ModelManager::instance().addModel(info);

        auto provider=std::make_unique<OpenAI>();
        provider->setApiUrl(m_serverUrl+"/v1");
        provider->setApiKey("not-needed");
        provider->initialize(ModelManager::instance().getModels("openai"));
        m_ai.providers["openai"]=std::move(provider);
        m_ai.initialized=true;
    }

    void TearDown() override
    {
        if(m_librarySetup)
            ModelManager::reset();
    }

    std::string m_remoteModel;
    ArbiterAI m_ai;
    bool m_librarySetup=false;
};

// ── Health ────────────────────────────────────────────────────

TEST_F(ServerConnectTest, HealthEndpointReturnsOk)
{
    auto response=cpr::Get(
        cpr::Url{m_serverUrl+"/health"},
        cpr::Timeout{5000});

    ASSERT_EQ(response.status_code, 200);

    auto j=nlohmann::json::parse(response.text);
    EXPECT_EQ(j.value("status", ""), "ok");
    EXPECT_FALSE(j.value("version", "").empty());
}

// ── Model Listing ────────────────────────────────────────────

TEST_F(ServerConnectTest, ListModelsReturnsNonEmpty)
{
    auto response=cpr::Get(
        cpr::Url{m_serverUrl+"/v1/models"},
        cpr::Timeout{5000});

    ASSERT_EQ(response.status_code, 200);

    auto j=nlohmann::json::parse(response.text);
    ASSERT_TRUE(j.contains("data"));
    ASSERT_TRUE(j["data"].is_array());
    EXPECT_GT(j["data"].size(), 0u);

    // Each entry should have an "id"
    for(const auto &model : j["data"])
    {
        EXPECT_TRUE(model.contains("id"));
        EXPECT_FALSE(model["id"].get<std::string>().empty());
    }
}

// ── Library Completion via OpenAI Provider ────────────────────

TEST_F(ServerCompletionTest, CompletionThroughLibrary)
{
    CompletionRequest request;
    request.model=m_remoteModel;
    request.messages={{"user", "Say hello in exactly one word."}};
    request.max_tokens=32;
    request.temperature=0.0;
    request.api_key="not-needed";
    request.timeout_ms=10000;

    CompletionResponse response;
    ErrorCode result=m_ai.completion(request, response);

    ASSERT_EQ(result, ErrorCode::Success)
        <<"Completion failed for model: "<<m_remoteModel;

    EXPECT_FALSE(response.text.empty())
        <<"Response text should not be empty";
    EXPECT_GT(response.usage.total_tokens, 0)
        <<"Token usage should be reported";
}

// ── Library Streaming Completion ──────────────────────────────

TEST_F(ServerCompletionTest, StreamingCompletionThroughLibrary)
{
    CompletionRequest request;
    request.model=m_remoteModel;
    request.messages={{"user", "Count from 1 to 3."}};
    request.max_tokens=64;
    request.temperature=0.0;
    request.api_key="not-needed";
    request.timeout_ms=10000;

    std::string accumulated;
    int chunkCount=0;

    auto callback=[&](const std::string &chunk)
    {
        accumulated+=chunk;
        chunkCount++;
    };

    ErrorCode result=m_ai.streamingCompletion(request, callback);

    ASSERT_EQ(result, ErrorCode::Success)
        <<"Streaming completion failed for model: "<<m_remoteModel;

    EXPECT_FALSE(accumulated.empty())
        <<"Accumulated streaming text should not be empty";
    EXPECT_GT(chunkCount, 0)
        <<"Should have received at least one chunk";
}

// ── ChatClient Session ────────────────────────────────────────

TEST_F(ServerCompletionTest, ChatClientSessionCompletion)
{
    ChatConfig config;
    config.model=m_remoteModel;
    config.maxTokens=64;
    config.temperature=0.0;
    config.apiKey="not-needed";

    auto client=m_ai.createChatClient(config);
    ASSERT_NE(client, nullptr)
        <<"Failed to create ChatClient for model: "<<m_remoteModel;

    CompletionRequest request;
    request.messages={{"user", "What is 2 + 2? Answer with just the number."}};
    request.max_tokens=16;
    request.timeout_ms=10000;
    request.temperature=0.0;

    CompletionResponse response;
    ErrorCode result=client->completion(request, response);

    ASSERT_EQ(result, ErrorCode::Success);
    EXPECT_FALSE(response.text.empty());

    // Verify the history was updated
    auto history=client->getHistory();
    EXPECT_GE(history.size(), 2u)
        <<"History should contain at least the user message and assistant response";

    // Verify usage stats
    UsageStats stats;
    client->getUsageStats(stats);
    EXPECT_GT(stats.totalTokens, 0);
    EXPECT_EQ(stats.completionCount, 1);
}

// ── Multi-turn Conversation ───────────────────────────────────

TEST_F(ServerCompletionTest, MultiTurnConversation)
{
    ChatConfig config;
    config.model=m_remoteModel;
    config.maxTokens=64;
    config.temperature=0.0;
    config.apiKey="not-needed";

    auto client=m_ai.createChatClient(config);
    ASSERT_NE(client, nullptr);

    // Turn 1
    CompletionRequest req1;
    req1.messages={{"user", "Remember the number 42."}};
    req1.max_tokens=64;
    req1.timeout_ms=10000;
    req1.temperature=0.0;

    CompletionResponse resp1;
    ASSERT_EQ(client->completion(req1, resp1), ErrorCode::Success);
    EXPECT_FALSE(resp1.text.empty());

    // Turn 2 — references turn 1
    CompletionRequest req2;
    req2.messages={{"user", "What number did I ask you to remember?"}};
    req2.max_tokens=32;
    req2.timeout_ms=10000;
    req2.temperature=0.0;

    CompletionResponse resp2;
    ASSERT_EQ(client->completion(req2, resp2), ErrorCode::Success);
    EXPECT_FALSE(resp2.text.empty());

    // History should contain system (if any) + 4 messages (2 user + 2 assistant)
    auto history=client->getHistory();
    EXPECT_GE(history.size(), 4u);

    // Usage should reflect both completions
    UsageStats stats;
    client->getUsageStats(stats);
    EXPECT_EQ(stats.completionCount, 2);
}

} // namespace arbiterAI
