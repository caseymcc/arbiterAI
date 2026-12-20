#include "httpTestServer.h"

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/providers/baseProvider.h"
#include "arbiterAI/providers/openai.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>

namespace arbiterAI
{
namespace
{

class RejectingProvider:public BaseProvider {
public:
    explicit RejectingProvider(int &calls):BaseProvider("openai"), m_calls(calls) {}

    ErrorCode completion(const CompletionRequest &, const ModelInfo &, CompletionResponse &) override
    {
        ++m_calls;
        return ErrorCode::InvalidRequest;
    }

    ErrorCode streamingCompletion(const CompletionRequest &,
        std::function<void(const std::string &)>) override
    {
        ++m_calls;
        return ErrorCode::InvalidRequest;
    }

    ErrorCode getEmbeddings(const EmbeddingRequest &, EmbeddingResponse &) override
    {
        ++m_calls;
        return ErrorCode::InvalidRequest;
    }

private:
    int &m_calls;
};

class ClientInstanceTest:public ::testing::Test {
protected:
    void SetUp() override
    {
        ArbiterAI &singleton=ArbiterAI::instance();
        m_savedInitialized=singleton.initialized;
        m_savedProviders=std::move(singleton.providers);
        m_savedConnections=std::move(singleton.connectionModels);
        singleton.providers.clear();
        singleton.connectionModels.clear();
        singleton.initialized=false;
        singleton.providers["openai"]=rejectingProvider();

        ModelManager::reset();
        ModelManager::instance().setConfigSync(false);
        m_previousCwd=std::filesystem::current_path();
        m_tempDir=std::filesystem::temp_directory_path()/
            ("arbiterClientInstance_"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ASSERT_TRUE(std::filesystem::create_directory(m_tempDir));
        std::filesystem::current_path(m_tempDir);
        ASSERT_TRUE(m_server.start())<<"Loopback fixture did not become ready";

        ModelInfo info;
        info.model=tests::HttpTestServer::model;
        info.provider="openai";
        info.contextWindow=4096;
        info.maxTokens=64;
        ASSERT_FALSE(info.apiBase.has_value());
        ModelManager::instance().addModel(info);

        m_client.providers["openai"]=httpProvider();
        m_client.initialized=true;
    }

    void TearDown() override
    {
        m_server.stop();
        std::filesystem::current_path(m_previousCwd);
        if(!m_tempDir.empty())
            std::filesystem::remove_all(m_tempDir);
        ModelManager::reset();

        ArbiterAI &singleton=ArbiterAI::instance();
        singleton.providers=std::move(m_savedProviders);
        singleton.connectionModels=std::move(m_savedConnections);
        singleton.initialized=m_savedInitialized;
    }

    std::unique_ptr<BaseProvider> rejectingProvider()
    {
        return std::make_unique<RejectingProvider>(m_wrongProviderCalls);
    }

    std::unique_ptr<OpenAI> httpProvider()
    {
        std::unique_ptr<OpenAI> provider=std::make_unique<OpenAI>();
        provider->setApiUrl(m_server.url()+"/v1");
        provider->setApiKey("fixture-key");
        provider->initialize(ModelManager::instance().getModels("openai"));
        return provider;
    }

    CompletionRequest request() const
    {
        CompletionRequest request;
        request.model=tests::HttpTestServer::model;
        request.messages={{"system", "Be precise."}, {"user", "Say hello."}};
        request.max_tokens=32;
        request.timeout_ms=2000;
        return request;
    }

    void expectRequest(bool streaming)
    {
        std::vector<tests::HttpTestRequest> requests=m_server.requests();
        ASSERT_EQ(requests.size(), 1u);
        EXPECT_EQ(requests[0].method, "POST");
        EXPECT_EQ(requests[0].path, "/v1/chat/completions");
        EXPECT_EQ(requests[0].host, m_server.host());
        EXPECT_EQ(requests[0].authorization, "Bearer fixture-key");
        EXPECT_EQ(requests[0].body.at("model"), tests::HttpTestServer::model);
        EXPECT_EQ(requests[0].body.at("messages"), nlohmann::json(request().messages));
        EXPECT_EQ(requests[0].body.at("stream"), streaming);
        EXPECT_FALSE(ModelManager::instance().getModelInfo(tests::HttpTestServer::model)->apiBase.has_value());
    }

    tests::HttpTestServer m_server;
    int m_wrongProviderCalls=0;
    ArbiterAI m_client;
    bool m_savedInitialized=false;
    std::map<std::string, std::unique_ptr<BaseProvider>> m_savedProviders;
    std::map<std::string, std::string> m_savedConnections;
    std::filesystem::path m_previousCwd;
    std::filesystem::path m_tempDir;
};

TEST_F(ClientInstanceTest, CompletionUsesConstructedClientWithSingletonUninitialized)
{
    CompletionResponse response;
    ErrorCode result=m_client.completion(request(), response);

    ASSERT_EQ(result, ErrorCode::Success)<<"Constructed client must use its own initialized flag; HTTP requests: "
        <<m_server.requests().size();
    EXPECT_FALSE(ArbiterAI::instance().initialized);
    EXPECT_EQ(response.text, tests::HttpTestServer::completionText);
    EXPECT_EQ(response.model, tests::HttpTestServer::model);
    EXPECT_EQ(response.usage.prompt_tokens, 7);
    EXPECT_EQ(response.usage.completion_tokens, 3);
    EXPECT_EQ(response.usage.total_tokens, 10);
    EXPECT_EQ(m_wrongProviderCalls, 0);
    expectRequest(false);
}

TEST_F(ClientInstanceTest, StreamingUsesConstructedClientWithSingletonUninitialized)
{
    std::vector<std::string> chunks;
    ErrorCode result=m_client.streamingCompletion(request(),
        [&chunks](const std::string &chunk) { chunks.push_back(chunk); });

    ASSERT_EQ(result, ErrorCode::Success)<<"Constructed stream must use its own initialized flag; HTTP requests: "
        <<m_server.requests().size();
    EXPECT_FALSE(ArbiterAI::instance().initialized);
    EXPECT_EQ(chunks, (std::vector<std::string>{"Hello ", "from ", "loopback."}));
    EXPECT_EQ(m_wrongProviderCalls, 0);
    expectRequest(true);
}

TEST_F(ClientInstanceTest, InitializeMarksOnlyConstructedClient)
{
    std::filesystem::create_directories(m_tempDir/"models");
    std::ofstream(m_tempDir/"models"/"fixture.json")<<nlohmann::json{
        {"models", {{{"model", tests::HttpTestServer::model}, {"provider", "openai"}}}}
    };
    std::ofstream(m_tempDir/"connections.json")<<nlohmann::json{
        {"connections", {{{"name", "fixture-connection"}, {"provider", "openai"},
            {"api_url", m_server.url()+"/v1"}, {"api_key", "fixture-key"},
            {"models", {tests::HttpTestServer::model}}}}}
    };
    ArbiterAI client;

    ASSERT_EQ(client.initialize({m_tempDir}), ErrorCode::Success);
    EXPECT_TRUE(client.initialized);
    EXPECT_FALSE(ArbiterAI::instance().initialized);
    EXPECT_EQ(client.connectionModels.at(tests::HttpTestServer::model), "fixture-connection");
    EXPECT_EQ(client.providers.count("fixture-connection"), 1u);
    EXPECT_TRUE(m_server.requests().empty());
    EXPECT_FALSE(std::filesystem::exists(m_tempDir/"arbiterAI_config"));
}

TEST_F(ClientInstanceTest, ProviderIsIndependentOfInitializedSingleton)
{
    ArbiterAI::instance().initialized=true;
    CompletionResponse response;

    ErrorCode result=m_client.completion(request(), response);

    EXPECT_EQ(m_wrongProviderCalls, 0)<<"Singleton provider must never receive this request";
    ASSERT_EQ(result, ErrorCode::Success);
    EXPECT_EQ(response.text, tests::HttpTestServer::completionText);
    expectRequest(false);
}

TEST_F(ClientInstanceTest, NamedConnectionIsIndependentOfInitializedSingleton)
{
    ArbiterAI &singleton=ArbiterAI::instance();
    singleton.initialized=true;
    singleton.connectionModels[tests::HttpTestServer::model]="singleton-connection";
    singleton.providers["singleton-connection"]=rejectingProvider();
    singleton.providers["client-connection"]=rejectingProvider();
    m_client.connectionModels[tests::HttpTestServer::model]="client-connection";
    m_client.providers["client-connection"]=httpProvider();
    m_client.providers["openai"]=rejectingProvider();
    m_client.providers["singleton-connection"]=rejectingProvider();
    CompletionResponse response;

    ErrorCode result=m_client.completion(request(), response);

    EXPECT_EQ(m_wrongProviderCalls, 0)<<"Neither singleton routing nor a default provider is valid";
    ASSERT_EQ(result, ErrorCode::Success);
    EXPECT_EQ(response.text, tests::HttpTestServer::completionText);
    expectRequest(false);
}

TEST_F(ClientInstanceTest, ChatSessionRecordsHistoryAndUsage)
{
    ChatConfig config;
    config.model=tests::HttpTestServer::model;
    config.systemPrompt="Be precise.";
    config.maxTokens=32;
    std::shared_ptr<ChatClient> client=m_client.createChatClient(config);
    ASSERT_NE(client, nullptr);
    CompletionRequest chatRequest=request();
    chatRequest.messages={{"user", "Say hello."}};
    CompletionResponse response;

    ASSERT_EQ(client->completion(chatRequest, response), ErrorCode::Success);
    EXPECT_EQ(response.text, tests::HttpTestServer::completionText);
    std::vector<Message> expectedHistory=request().messages;
    expectedHistory.push_back({"assistant", tests::HttpTestServer::completionText});
    EXPECT_EQ(nlohmann::json(client->getHistory()), nlohmann::json(expectedHistory));
    UsageStats stats;
    ASSERT_EQ(client->getUsageStats(stats), ErrorCode::Success);
    EXPECT_EQ(stats.promptTokens, 7);
    EXPECT_EQ(stats.completionTokens, 3);
    EXPECT_EQ(stats.totalTokens, 10);
    EXPECT_EQ(stats.completionCount, 1);
    EXPECT_EQ(stats.cachedResponses, 0);
    EXPECT_FALSE(ArbiterAI::instance().initialized);
    EXPECT_EQ(m_wrongProviderCalls, 0);
    expectRequest(false);
}

TEST_F(ClientInstanceTest, FacadeForwardsOnlyExplicitPriorityInBothModes)
{
    for(bool streaming:{false, true})
    {
        for(std::optional<int32_t> priority:{std::optional<int32_t>{}, {0}, {-10}, {10}, {INT32_MIN}, {INT32_MAX}})
        {
            SCOPED_TRACE(std::to_string(streaming)+"/"+(priority?std::to_string(*priority):"absent"));
            CompletionRequest sent=request();
            sent.priority=priority;
            CompletionResponse response;
            std::string text;
            if(streaming)
            {
                ASSERT_EQ(m_client.streamingCompletion(sent, [&](const std::string &chunk) { text+=chunk; }),
                    ErrorCode::Success);
                EXPECT_EQ(text, tests::HttpTestServer::completionText);
            }
            else
            {
                ASSERT_EQ(m_client.completion(sent, response), ErrorCode::Success);
                EXPECT_EQ(response.text, tests::HttpTestServer::completionText);
            }
            nlohmann::json expected={{"model", sent.model}, {"messages", sent.messages},
                {"max_tokens", 32}, {"stream", streaming}};
            if(priority)
                expected["priority"]=*priority;
            EXPECT_EQ(m_server.requests().back().body, expected);
        }
    }
    EXPECT_EQ(m_server.requests().size(), 12u);
    EXPECT_EQ(m_wrongProviderCalls, 0);
}

TEST_F(ClientInstanceTest, ChatForwardsOnlyExplicitPriorityInBothModes)
{
    for(bool streaming:{false, true})
    {
        for(std::optional<int32_t> priority:{std::optional<int32_t>{}, {0}, {-10}, {10}, {INT32_MIN}, {INT32_MAX}})
        {
            SCOPED_TRACE(std::to_string(streaming)+"/"+(priority?std::to_string(*priority):"absent"));
            ChatConfig config;
            config.model=tests::HttpTestServer::model;
            config.maxTokens=32;
            std::shared_ptr<ChatClient> client=m_client.createChatClient(config);
            ASSERT_NE(client, nullptr);
            CompletionRequest sent=request();
            sent.priority=priority;
            CompletionResponse response;
            std::string text;
            if(streaming)
            {
                ASSERT_EQ(client->streamingCompletion(sent, [&](const std::string &chunk, bool) { text+=chunk; }),
                    ErrorCode::Success);
                EXPECT_EQ(text, tests::HttpTestServer::completionText);
            }
            else
            {
                ASSERT_EQ(client->completion(sent, response), ErrorCode::Success);
                EXPECT_EQ(response.text, tests::HttpTestServer::completionText);
            }
            nlohmann::json expected={{"model", sent.model}, {"messages", sent.messages},
                {"max_tokens", 32}, {"stream", streaming}};
            if(priority)
                expected["priority"]=*priority;
            EXPECT_EQ(m_server.requests().back().body, expected);
        }
    }
    EXPECT_EQ(m_server.requests().size(), 12u);
    EXPECT_EQ(m_wrongProviderCalls, 0);
}

TEST_F(ClientInstanceTest, ChatSecondTurnSendsPriorContext)
{
    ChatConfig config;
    config.model=tests::HttpTestServer::model;
    config.systemPrompt="Be precise.";
    std::shared_ptr<ChatClient> client=m_client.createChatClient(config);
    ASSERT_NE(client, nullptr);
    CompletionRequest first=request();
    first.messages={{"user", "Remember the number 42."}};
    CompletionResponse response;
    ASSERT_EQ(client->completion(first, response), ErrorCode::Success);
    EXPECT_EQ(response.text, tests::HttpTestServer::completionText);

    CompletionRequest second=request();
    second.messages={{"user", "What number did I ask you to remember?"}};
    ASSERT_EQ(client->completion(second, response), ErrorCode::Success);
    EXPECT_EQ(response.text, tests::HttpTestServer::completionText);

    std::vector<Message> firstContext={{"system", "Be precise."}, first.messages[0]};
    std::vector<Message> secondContext=firstContext;
    secondContext.push_back({"assistant", tests::HttpTestServer::completionText});
    secondContext.push_back(second.messages[0]);
    std::vector<tests::HttpTestRequest> requests=m_server.requests();
    ASSERT_EQ(requests.size(), 2u);
    EXPECT_EQ(requests[0].body.at("messages"), nlohmann::json(firstContext));
    EXPECT_EQ(requests[1].body.at("messages"), nlohmann::json(secondContext));
    for(const tests::HttpTestRequest &sent:requests)
    {
        EXPECT_EQ(sent.method, "POST");
        EXPECT_EQ(sent.path, "/v1/chat/completions");
        EXPECT_EQ(sent.host, m_server.host());
        EXPECT_EQ(sent.authorization, "Bearer fixture-key");
        EXPECT_EQ(sent.body.at("model"), tests::HttpTestServer::model);
        EXPECT_EQ(sent.body.at("stream"), false);
    }
    secondContext.push_back({"assistant", tests::HttpTestServer::completionText});
    EXPECT_EQ(nlohmann::json(client->getHistory()), nlohmann::json(secondContext));
    UsageStats stats;
    ASSERT_EQ(client->getUsageStats(stats), ErrorCode::Success);
    EXPECT_EQ(stats.promptTokens, 14);
    EXPECT_EQ(stats.completionTokens, 6);
    EXPECT_EQ(stats.totalTokens, 20);
    EXPECT_EQ(stats.completionCount, 2);
    EXPECT_FALSE(ArbiterAI::instance().initialized);
    EXPECT_EQ(m_wrongProviderCalls, 0);
}

} // namespace
} // namespace arbiterAI
