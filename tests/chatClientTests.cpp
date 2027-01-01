#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/cacheManager.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/providers/mock.h"
#include "completionTestProvider.h"
#include <gtest/gtest.h>
#include <gmock/gmock.h>

namespace arbiterAI
{

TEST(ChatClientCheckpointTest, PreservesHintsThroughHistoryAndBothCompletionModes)
{
    ChatConfig config;
    config.model="owned-local";
    config.systemPrompt="instructions";
    ModelInfo model;
    model.model=config.model;
    model.provider="llama";
    std::shared_ptr<test::CompletionTestProvider> provider=std::make_shared<test::CompletionTestProvider>();
    ChatClient client(config, provider, model);
    Message guidelines{"user", "stable guidelines"};
    guidelines.cacheCheckpoint=true;
    ASSERT_EQ(client.addMessage(guidelines), ErrorCode::Success);
    CompletionRequest request;
    request.messages={{"user", "first task"}};
    request.messages.back().cacheCheckpoint=true;
    CompletionResponse response;
    ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
    ASSERT_EQ(provider->lastRequest.messages.size(), 3u);
    EXPECT_FALSE(provider->lastRequest.messages[0].cacheCheckpoint);
    EXPECT_TRUE(provider->lastRequest.messages[1].cacheCheckpoint);
    EXPECT_TRUE(provider->lastRequest.messages[2].cacheCheckpoint);
    request.messages={{"user", "next task"}};
    ASSERT_EQ(client.streamingCompletion(request, [](const std::string &, bool) {}), ErrorCode::Success);
    ASSERT_EQ(provider->lastRequest.messages.size(), 5u);
    EXPECT_TRUE(provider->lastRequest.messages[1].cacheCheckpoint);
    EXPECT_TRUE(provider->lastRequest.messages[2].cacheCheckpoint);
    EXPECT_FALSE(provider->lastRequest.messages[3].cacheCheckpoint);
    EXPECT_FALSE(provider->lastRequest.messages[4].cacheCheckpoint);
    const std::vector<Message> history=client.getHistory();
    ASSERT_EQ(history.size(), 6u);
    EXPECT_TRUE(history[1].cacheCheckpoint);
    EXPECT_TRUE(history[2].cacheCheckpoint);
    EXPECT_FALSE(history.back().cacheCheckpoint);
}

TEST(ChatClientCheckpointTest, RejectsExcessHintsIncludingHistoryBeforeDispatch)
{
    ChatConfig config;
    config.model="owned-local";
    ModelInfo model;
    model.model=config.model;
    model.provider="llama";
    std::shared_ptr<test::CompletionTestProvider> provider=std::make_shared<test::CompletionTestProvider>();
    ChatClient client(config, provider, model);
    Message marked{"user", "guidelines"};
    marked.cacheCheckpoint=true;
    for(size_t i=0; i<kMaxMessageCheckpoints; ++i)
        ASSERT_EQ(client.addMessage(marked), ErrorCode::Success);
    CompletionRequest request;
    request.messages={marked};
    CompletionResponse response;
    EXPECT_EQ(client.completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(client.streamingCompletion(request, [](const std::string &, bool) {}), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
    EXPECT_EQ(client.getHistory().size(), kMaxMessageCheckpoints);
}

class ChatClientTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ModelManager::reset();
        
        // Add a test model
        ModelManager &mm = ModelManager::instance();
        ModelInfo model;
        model.model = "test-model";
        model.provider = "openai";
        mm.addModel(model);
    }
    
    void TearDown() override
    {
        ModelManager::reset();
    }
};

TEST_F(ChatClientTest, CreateChatClient)
{
    ArbiterAI ai;
    ChatConfig config;
    config.model = "test-model";
    config.maxTokens = 1000;
    config.temperature = 0.7;
    
    auto client = ai.createChatClient(config);
    
    // Should return nullptr since provider can't be initialized without API key
    // but the factory method itself should work
    // In a real scenario with mock providers, this would succeed
    EXPECT_EQ(client, nullptr);
}

TEST_F(ChatClientTest, ChatConfigDefaults)
{
    ChatConfig config;
    
    EXPECT_TRUE(config.model.empty());
    EXPECT_FALSE(config.maxTokens.has_value());
    EXPECT_FALSE(config.temperature.has_value());
    EXPECT_FALSE(config.systemPrompt.has_value());
    EXPECT_FALSE(config.enableCache);
}

TEST_F(ChatClientTest, ToolDefinitionConstruction)
{
    ToolDefinition tool;
    tool.name = "search";
    tool.description = "Search the web";
    
    ToolParameter param;
    param.name = "query";
    param.type = "string";
    param.description = "Search query";
    param.required = true;
    tool.parameters.push_back(param);
    
    EXPECT_EQ(tool.name, "search");
    EXPECT_EQ(tool.description, "Search the web");
    ASSERT_EQ(tool.parameters.size(), 1);
    EXPECT_EQ(tool.parameters[0].name, "query");
    EXPECT_TRUE(tool.parameters[0].required);
}

TEST_F(ChatClientTest, DownloadProgressDefaults)
{
    DownloadProgress progress;
    
    EXPECT_EQ(progress.status, DownloadStatus::NotApplicable);
    EXPECT_EQ(progress.bytesDownloaded, 0);
    EXPECT_EQ(progress.totalBytes, 0);
    EXPECT_FLOAT_EQ(progress.percentComplete, 0.0f);
    EXPECT_TRUE(progress.errorMessage.empty());
}

TEST_F(ChatClientTest, UsageStatsDefaults)
{
    UsageStats stats;
    
    EXPECT_EQ(stats.promptTokens, 0);
    EXPECT_EQ(stats.completionTokens, 0);
    EXPECT_EQ(stats.totalTokens, 0);
    EXPECT_DOUBLE_EQ(stats.estimatedCost, 0.0);
    EXPECT_EQ(stats.cachedResponses, 0);
    EXPECT_EQ(stats.completionCount, 0);
}

TEST_F(ChatClientTest, ToolCallConstruction)
{
    ToolCall toolCall;
    toolCall.id = "call_123";
    toolCall.name = "get_weather";
    toolCall.arguments = {{"location", "New York"}};
    
    EXPECT_EQ(toolCall.id, "call_123");
    EXPECT_EQ(toolCall.name, "get_weather");
    EXPECT_EQ(toolCall.arguments["location"], "New York");
}

TEST_F(ChatClientTest, CompletionResponseWithToolCalls)
{
    CompletionResponse response;
    response.text = "";
    
    ToolCall call1;
    call1.id = "call_1";
    call1.name = "search";
    call1.arguments = {{"query", "test"}};
    
    response.toolCalls.push_back(call1);
    
    ASSERT_EQ(response.toolCalls.size(), 1);
    EXPECT_EQ(response.toolCalls[0].name, "search");
}

TEST_F(ChatClientTest, CompletionRequestWithTools)
{
    CompletionRequest request;
    request.model = "test-model";
    request.messages = {{"user", "What's the weather?"}};
    
    ToolDefinition tool;
    tool.name = "get_weather";
    tool.description = "Get weather for a location";
    
    ToolParameter param;
    param.name = "location";
    param.type = "string";
    tool.parameters.push_back(param);
    
    std::vector<ToolDefinition> tools;
    tools.push_back(tool);
    request.tools = tools;
    
    EXPECT_EQ(request.model, "test-model");
    ASSERT_TRUE(request.tools.has_value());
    ASSERT_EQ(request.tools->size(), 1);
    EXPECT_EQ(request.tools->at(0).name, "get_weather");
}

TEST(ChatConfigJson, CachePromptDecodesExplicitBooleans)
{
    for(bool value:{false, true})
    {
        SCOPED_TRACE(value);
        const ChatConfig config=nlohmann::json{{"model", "local"}, {"cache_prompt", value}}.get<ChatConfig>();
        EXPECT_TRUE(config.cachePrompt.has_value());
        if(config.cachePrompt.has_value())
            EXPECT_EQ(config.cachePrompt.value(), value);
    }
}

TEST(ChatConfigJson, CachePromptRoundTripsAllStates)
{
    for(const std::optional<bool> &value:std::vector<std::optional<bool>>{std::nullopt, false, true})
    {
        SCOPED_TRACE(::testing::PrintToString(value));
        ChatConfig config;
        config.model="local";
        config.cachePrompt=value;
        const nlohmann::json encoded=config;
        EXPECT_EQ(encoded.contains("cache_prompt"), value.has_value());
        if(value.has_value() && encoded.contains("cache_prompt"))
            EXPECT_EQ(encoded.at("cache_prompt"), nlohmann::json(value.value()));
        const ChatConfig decoded=encoded.get<ChatConfig>();
        EXPECT_EQ(decoded.cachePrompt.has_value(), value.has_value());
        if(value.has_value() && decoded.cachePrompt.has_value())
            EXPECT_EQ(decoded.cachePrompt.value(), value.value());
    }
}

TEST(ChatConfigJson, CachePromptReplacesExistingBooleans)
{
    for(bool value:{false, true})
    {
        SCOPED_TRACE(value);
        ChatConfig config;
        config.cachePrompt=!value;
        nlohmann::json{{"model", "local"}, {"cache_prompt", value}}.get_to(config);
        ASSERT_TRUE(config.cachePrompt.has_value());
        EXPECT_EQ(config.cachePrompt.value(), value);
    }
}

TEST(ChatConfigJson, CachePromptOmissionRetainsExistingBooleans)
{
    for(bool value:{false, true})
    {
        SCOPED_TRACE(value);
        ChatConfig config;
        config.cachePrompt=value;
        nlohmann::json{{"model", "local"}}.get_to(config);
        ASSERT_TRUE(config.cachePrompt.has_value());
        EXPECT_EQ(config.cachePrompt.value(), value);
    }
}

TEST(ChatConfigJson, CachePromptRejectsNonBooleans)
{
    for(const nlohmann::json &value:std::vector<nlohmann::json>{nullptr, "false", 0, 1, 1.5,
        nlohmann::json::array(), nlohmann::json::object()})
    {
        SCOPED_TRACE(value.dump());
        const nlohmann::json input={{"model", "local"}, {"cache_prompt", value}};
        EXPECT_THROW(input.get<ChatConfig>(), nlohmann::json::type_error);
    }
}

TEST(ChatConfigJson, PromptCacheKeyRetainsAbsentEmptyAndOpaqueValues)
{
    const nlohmann::json base={{"model", "local"}, {"enable_cache", false}, {"cache_ttl", 3600}};
    for(const std::optional<std::string> &key:
        std::vector<std::optional<std::string>>{std::nullopt, "", "Task/A aB"})
    {
        SCOPED_TRACE(key.value_or("<absent>"));
        nlohmann::json input=base;
        if(key.has_value())
            input["prompt_cache_key"]=*key;
        ChatConfig decoded=input.get<ChatConfig>();
        EXPECT_EQ(decoded.promptCacheKey, key);
        ChatConfig config;
        config.model="local";
        config.promptCacheKey=key;
        EXPECT_EQ(nlohmann::json(config), input);
        decoded.promptCacheKey="stale";
        base.get_to(decoded);
        EXPECT_FALSE(decoded.promptCacheKey.has_value());
    }
    for(const nlohmann::json &invalid:std::vector<nlohmann::json>{nullptr, false, 7, 1.5,
        nlohmann::json::array(), nlohmann::json::object()})
    {
        nlohmann::json input=base;
        input["prompt_cache_key"]=invalid;
        EXPECT_THROW(input.get<ChatConfig>(), nlohmann::json::type_error);
    }
}

TEST(ChatClientAffinityTest, RequestOverridesConfiguredKeyInBothModesWithoutExportingSessionId)
{
    const std::vector<std::optional<std::string>> keys={std::nullopt, "", "Task/A aB"};
    for(const std::optional<std::string> &configured:keys)
    {
        SCOPED_TRACE(configured.value_or("<absent>"));
        ChatConfig config;
        config.model="owned-affinity";
        config.promptCacheKey=configured;
        ModelInfo model;
        model.model=config.model;
        model.provider="llama";
        std::shared_ptr<test::CompletionTestProvider> provider=std::make_shared<test::CompletionTestProvider>();
        ChatClient client(config, provider, model);
        ASSERT_FALSE(client.getSessionId().empty());
        for(const std::optional<std::string> &override:
            std::vector<std::optional<std::string>>{std::nullopt, "", "request-key"})
        {
            SCOPED_TRACE(override.value_or("<absent>"));
            CompletionRequest request;
            request.messages={{"user", "continue"}};
            request.prompt_cache_key=override;
            const std::optional<std::string> expected=override.has_value()?override:configured;
            CompletionResponse response{};
            ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
            EXPECT_EQ(provider->lastRequest.prompt_cache_key, expected);
            EXPECT_NE(provider->lastRequest.prompt_cache_key, std::optional<std::string>(client.getSessionId()));
            ASSERT_EQ(client.streamingCompletion(request, [](const std::string &, bool) {}), ErrorCode::Success);
            EXPECT_EQ(provider->lastRequest.prompt_cache_key, expected);
            EXPECT_NE(provider->lastRequest.prompt_cache_key, std::optional<std::string>(client.getSessionId()));
            client.clearHistory();
        }
        EXPECT_EQ(provider->completionCalls, 3);
        EXPECT_EQ(provider->streamCalls, 3);
    }
}

TEST(ChatClientAffinityTest, ResponseCacheHitIgnoresKeyWithoutProviderDispatch)
{
    ChatConfig config;
    config.model="owned-affinity-cache";
    config.promptCacheKey="configured";
    config.enableCache=true;
    ModelInfo model;
    model.model=config.model;
    model.provider="llama";
    std::shared_ptr<test::CompletionTestProvider> provider=std::make_shared<test::CompletionTestProvider>();
    ChatClient client(config, provider, model);
    test::SessionCacheCleanup cacheCleanup(client.getSessionId());
    CompletionRequest request;
    request.messages={{"user", "same conversation"}};
    CompletionResponse original{};
    ASSERT_EQ(client.completion(request, original), ErrorCode::Success);
    ASSERT_EQ(provider->completionCalls, 1);
    for(const std::optional<std::string> &key:
        std::vector<std::optional<std::string>>{std::nullopt, "", "another-key", "Another-Key"})
    {
        SCOPED_TRACE(key.value_or("<absent>"));
        client.clearHistory();
        request.prompt_cache_key=key;
        CompletionResponse response{};
        ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
        EXPECT_TRUE(response.fromCache);
        EXPECT_EQ(response.text, original.text);
        EXPECT_EQ(provider->completionCalls, 1);
        EXPECT_EQ(provider->streamCalls, 0);
    }
    EXPECT_EQ(client.getCachedResponseCount(), 4);
}

class ChatClientCachePromptTest : public ::testing::Test
{
protected:
    void checkDispatch(bool streaming)
    {
        const std::vector<std::optional<bool>> states={std::nullopt, false, true};
        for(const std::optional<bool> &configured:states)
        {
            SCOPED_TRACE("configured="+::testing::PrintToString(configured));
            for(const std::optional<bool> &override:states)
            {
                SCOPED_TRACE("request="+::testing::PrintToString(override));
                nlohmann::json input={{"model", "owned-cache-prompt"}, {"enable_cache", false}};
                if(configured.has_value())
                    input["cache_prompt"]=configured.value();
                const ChatConfig config=input.get<ChatConfig>();
                ModelInfo model;
                model.model=config.model;
                model.provider="llama";
                std::shared_ptr<test::CompletionTestProvider> provider=
                    std::make_shared<test::CompletionTestProvider>();
                ChatClient client(config, provider, model);
                CompletionRequest request;
                request.messages={{"user", "continue"}};
                request.cache_prompt=override;
                const std::optional<bool> expected=override.has_value()?override:configured;
                if(streaming)
                {
                    ASSERT_EQ(client.streamingCompletion(request, [](const std::string &, bool) {}),
                        ErrorCode::Success);
                    ASSERT_EQ(provider->streamCalls, 1);
                    EXPECT_EQ(provider->completionCalls, 0);
                }
                else
                {
                    CompletionResponse response{};
                    ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
                    ASSERT_EQ(provider->completionCalls, 1);
                    EXPECT_EQ(provider->streamCalls, 0);
                }
                EXPECT_EQ(provider->lastRequest.cache_prompt.has_value(), expected.has_value());
                if(expected.has_value() && provider->lastRequest.cache_prompt.has_value())
                    EXPECT_EQ(provider->lastRequest.cache_prompt.value(), expected.value());
            }
        }
    }
};

TEST_F(ChatClientCachePromptTest, CompletionUsesConfiguredDefaultAndRequestOverride)
{
    checkDispatch(false);
}

TEST_F(ChatClientCachePromptTest, StreamingUsesConfiguredDefaultAndRequestOverride)
{
    checkDispatch(true);
}

TEST(ChatClientThinkingTest, PreservesOverrideInCompletionAndStreamingRequests)
{
    ChatConfig config;
    config.model="owned-local";
    ModelInfo model;
    model.model=config.model;
    model.provider="llama";
    std::shared_ptr<test::CompletionTestProvider> provider=std::make_shared<test::CompletionTestProvider>();
    ChatClient client(config, provider, model);
    CompletionRequest request;
    request.messages={{"user", "What is 17 * 23?"}};
    for(const std::optional<bool> override:{std::optional<bool>(false), std::optional<bool>(true), std::optional<bool>()})
    {
        SCOPED_TRACE(override.has_value()?(override.value()?"true":"false"):"omitted");
        request.enable_thinking=override;
        CompletionResponse response;
        ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
        EXPECT_EQ(provider->lastRequest.enable_thinking, override);
        ASSERT_EQ(client.streamingCompletion(request, [](const std::string &, bool) {}), ErrorCode::Success);
        EXPECT_EQ(provider->lastRequest.enable_thinking, override);
    }
    EXPECT_EQ(provider->completionCalls, 3);
    EXPECT_EQ(provider->streamCalls, 3);
}

TEST(ChatClientThinkingTest, RejectsUnsupportedProviderAndFormatBeforeDispatch)
{
    for(const std::string &mode:{"openai", "harmony", "think_tags"})
    {
        SCOPED_TRACE(mode);
        ChatConfig config;
        config.model="owned-thinking";
        ModelInfo model;
        model.model=config.model;
        model.provider=mode=="openai"?"openai":"llama";
        model.apiFormat=mode=="openai"?"":mode;
        std::shared_ptr<test::CompletionTestProvider> provider=std::make_shared<test::CompletionTestProvider>();
        ChatClient client(config, provider, model);
        for(bool enabled:{false, true})
        {
            CompletionRequest request;
            request.messages={{"user", "answer"}};
            request.enable_thinking=enabled;
            CompletionResponse response;
            EXPECT_EQ(client.completion(request, response), ErrorCode::InvalidRequest);
            EXPECT_EQ(client.streamingCompletion(request, [](const std::string &, bool) {}), ErrorCode::InvalidRequest);
        }
        EXPECT_EQ(provider->completionCalls, 0);
        EXPECT_EQ(provider->streamCalls, 0);
    }
}

TEST(ChatClientWarmTest, ZeroOverridePreservesHistoryAndBypassesSessionCache)
{
    ChatConfig config;
    config.model="owned-local";
    config.systemPrompt="Keep the answer brief.";
    config.maxTokens=37;
    config.enableCache=true;
    ModelInfo model;
    model.model=config.model;
    model.provider="llama";
    std::shared_ptr<test::CompletionTestProvider> provider=std::make_shared<test::CompletionTestProvider>();
    ChatClient client(config, provider, model);
    test::SessionCacheCleanup cacheCleanup(client.getSessionId());
    CompletionRequest request;
    request.messages={{"user", "new question"}};
    request.max_tokens=0;
    ToolDefinition tool;
    tool.name="lookup";
    request.tools=std::vector<ToolDefinition>{tool};
    request.tool_choice="auto";
    const nlohmann::json history=client.getHistory();
    CompletionResponse response;

    ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(nlohmann::json(client.getHistory()), history);
    ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(provider->completionCalls, 2);
    EXPECT_EQ(nlohmann::json(client.getHistory()), history);
    ASSERT_EQ(provider->lastRequest.messages.size(), 2u);
    EXPECT_EQ(provider->lastRequest.max_tokens, 0);
    ASSERT_TRUE(provider->lastRequest.tools.has_value());
    ASSERT_EQ(provider->lastRequest.tools->size(), 1u);
    EXPECT_EQ(provider->lastRequest.tools->front().name, "lookup");

    request.max_tokens.reset();
    ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(provider->lastRequest.max_tokens, 37);
    ASSERT_EQ(provider->lastRequest.messages.size(), 2u);
    EXPECT_EQ(provider->lastRequest.messages.back().content, "new question");
}

TEST(ChatClientWarmTest, StreamingZeroOverridePreservesHistoryIncludingFailure)
{
    ChatConfig config;
    config.model="owned-local";
    config.systemPrompt="Keep the answer brief.";
    config.maxTokens=37;
    ModelInfo model;
    model.model=config.model;
    model.provider="llama";
    std::shared_ptr<test::CompletionTestProvider> provider=std::make_shared<test::CompletionTestProvider>();
    ChatClient client(config, provider, model);
    CompletionRequest request;
    request.messages={{"user", "new question"}};
    request.max_tokens=0;
    const nlohmann::json history=client.getHistory();
    int doneCount=0;
    std::string content;
    const auto callback=[&](const std::string &chunk, bool done)
    {
        content+=chunk;
        if(done)
            ++doneCount;
    };
    ASSERT_EQ(client.streamingCompletion(request, callback), ErrorCode::Success);
    EXPECT_EQ(doneCount, 1);
    EXPECT_TRUE(content.empty());
    EXPECT_EQ(nlohmann::json(client.getHistory()), history);
    provider->result=ErrorCode::GenerationError;
    EXPECT_EQ(client.streamingCompletion(request, callback), ErrorCode::GenerationError);
    EXPECT_EQ(nlohmann::json(client.getHistory()), history);
    EXPECT_EQ(doneCount, 1);

    provider->result=ErrorCode::Success;
    request.max_tokens.reset();
    ASSERT_EQ(client.streamingCompletion(request, callback), ErrorCode::Success);
    EXPECT_EQ(provider->lastRequest.max_tokens, 37);
    EXPECT_EQ(provider->lastRequest.messages.size(), 2u);
}

TEST(ChatClientWarmTest, SeededSessionResponseCannotAcknowledgeWarmConversation)
{
    ChatConfig config;
    config.model="owned-local";
    config.systemPrompt="Keep the answer brief.";
    config.maxTokens=37;
    config.cachePrompt=true;
    config.enableCache=true;
    ModelInfo model;
    model.model=config.model;
    model.provider="llama";
    std::shared_ptr<test::CompletionTestProvider> provider=std::make_shared<test::CompletionTestProvider>();
    ChatClient client(config, provider, model);
    test::SessionCacheCleanup cacheCleanup(client.getSessionId());
    ASSERT_EQ(client.addMessage({"user", "earlier question"}), ErrorCode::Success);
    ASSERT_EQ(client.addMessage({"assistant", "earlier answer"}), ErrorCode::Success);
    ToolDefinition tool;
    tool.name="lookup";
    ASSERT_EQ(client.setTools({tool}), ErrorCode::Success);

    CompletionRequest request;
    request.messages={{"user", "new question"}, {"assistant", "Answer prefix:"}};
    request.max_tokens=0;
    request.tool_choice="auto";
    request.lora=std::vector<LoraRequest>{{3, 0.5}};
    const std::vector<Message> history=client.getHistory();
    CompletionRequest built=request;
    built.model=config.model;
    built.messages=history;
    built.messages.insert(built.messages.end(), request.messages.begin(), request.messages.end());
    built.tools=std::vector<ToolDefinition>{tool};
    built.cache_prompt=true;
    CacheManager cache(std::filesystem::temp_directory_path()/"arbiterai_cache"/client.getSessionId(),
        config.cacheTTL);
    CompletionResponse stale;
    stale.model="old-empty-warm";
    stale.finishReason="length";
    stale.usage={0, 0, 0};
    cache.put(built, stale);

    CompletionResponse response;
    ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(provider->completionCalls, 1);
    EXPECT_EQ(response.model, config.model);
    EXPECT_FALSE(response.fromCache);
    EXPECT_EQ(nlohmann::json(client.getHistory()), nlohmann::json(history));
    UsageStats stats;
    ASSERT_EQ(client.getUsageStats(stats), ErrorCode::Success);
    EXPECT_EQ(stats.cachedResponses, 0);
    ASSERT_TRUE(cache.get(built).has_value());
    EXPECT_EQ(cache.get(built)->model, stale.model);

    cache.clear();
    ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(provider->completionCalls, 2);
    EXPECT_FALSE(cache.get(built).has_value());
    EXPECT_EQ(nlohmann::json(client.getHistory()), nlohmann::json(history));
    int doneCount=0;
    std::string content;
    const auto callback=[&](const std::string &chunk, bool done)
    {
        content+=chunk;
        if(done)
            ++doneCount;
    };
    ASSERT_EQ(client.streamingCompletion(request, callback), ErrorCode::Success);
    EXPECT_EQ(provider->streamCalls, 1);
    EXPECT_EQ(doneCount, 1);
    EXPECT_TRUE(content.empty());
    EXPECT_EQ(nlohmann::json(provider->lastRequest.messages), nlohmann::json(built.messages));
    ASSERT_TRUE(provider->lastRequest.tools.has_value());
    ASSERT_EQ(provider->lastRequest.tools->size(), 1u);
    EXPECT_EQ(provider->lastRequest.tools->front().name, "lookup");
    EXPECT_EQ(provider->lastRequest.tool_choice, request.tool_choice);
    ASSERT_TRUE(provider->lastRequest.lora.has_value());
    ASSERT_EQ(provider->lastRequest.lora->size(), 1u);
    EXPECT_EQ(provider->lastRequest.lora->front().id, 3);
    EXPECT_EQ(provider->lastRequest.lora->front().scale, 0.5);
    EXPECT_EQ(provider->lastRequest.cache_prompt, true);
    EXPECT_FALSE(cache.get(built).has_value());

    provider->result=ErrorCode::GenerationError;
    EXPECT_EQ(client.completion(request, response), ErrorCode::GenerationError);
    EXPECT_EQ(client.streamingCompletion(request, callback), ErrorCode::GenerationError);
    EXPECT_EQ(doneCount, 1);
    EXPECT_EQ(nlohmann::json(client.getHistory()), nlohmann::json(history));
    EXPECT_FALSE(cache.get(built).has_value());
    EXPECT_EQ(client.setMaxTokens(0), ErrorCode::InvalidRequest);
    EXPECT_EQ(client.setMaxTokens(-1), ErrorCode::InvalidRequest);
    EXPECT_EQ(client.getMaxTokens(), 37);

    provider->result=ErrorCode::Success;
    request.max_tokens=5;
    ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(provider->lastRequest.max_tokens, 5);
    EXPECT_EQ(nlohmann::json(provider->lastRequest.messages), nlohmann::json(built.messages));
    const CompletionRequest positive=provider->lastRequest;
    ASSERT_TRUE(cache.get(positive).has_value());
    EXPECT_EQ(cache.get(positive)->text, "reply");
    const int calls=provider->completionCalls;
    client.clearHistory();
    client.addMessage(history[1]);
    client.addMessage(history[2]);
    ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
    EXPECT_TRUE(response.fromCache);
    EXPECT_EQ(provider->completionCalls, calls);
    EXPECT_EQ(client.getMaxTokens(), 37);
}

TEST(ChatClientWarmTest, InvalidLimitsRejectBeforeOwnedProviderDispatch)
{
    ChatConfig config;
    config.model="owned-cloud";
    config.maxTokens=37;
    config.enableCache=true;
    ModelInfo model;
    model.model=config.model;
    model.provider="openai";
    std::shared_ptr<test::CompletionTestProvider> provider=std::make_shared<test::CompletionTestProvider>();
    ChatClient client(config, provider, model);
    test::SessionCacheCleanup cacheCleanup(client.getSessionId());
    CompletionRequest request;
    request.messages={{"user", "new question"}};
    CompletionResponse response;
    for(int limit:{0, -1})
    {
        SCOPED_TRACE(limit);
        request.max_tokens=limit;
        EXPECT_EQ(client.completion(request, response), ErrorCode::InvalidRequest);
        EXPECT_EQ(client.streamingCompletion(request, [](const std::string &, bool) {}), ErrorCode::InvalidRequest);
    }
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
    EXPECT_TRUE(client.getHistory().empty());
}

namespace
{

Message imageMessage(const std::string &text)
{
    Message message;
    message.role="user";
    message.content=text;

    ContentPart textPart;
    textPart.type="text";
    textPart.text=text;
    message.parts.push_back(textPart);

    ContentPart imagePart;
    imagePart.type="image";
    imagePart.mimeType="image/png";
    imagePart.imageData={0x89, 'P', 'N', 'G'};
    message.parts.push_back(imagePart);
    return message;
}

ModelInfo mockModel(const std::vector<std::string> &inputModalities)
{
    ModelInfo info;
    info.model="mock-model";
    info.provider="mock";
    info.inputModalities=inputModalities;
    return info;
}

} // namespace

TEST(ChatClientImageTest, RefusesImagesForTextOnlyModel)
{
    ChatConfig config;
    config.model="mock-model";
    ChatClient client(config, std::make_shared<Mock>(), mockModel({}));

    CompletionRequest request;
    request.messages={imageMessage("<echo>seen</echo>")};

    CompletionResponse response;
    EXPECT_EQ(client.completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(client.streamingCompletion(request, [](const std::string &, bool) {}), ErrorCode::InvalidRequest);
    EXPECT_TRUE(client.getHistory().empty());
}

TEST(ChatClientImageTest, SendsImagesToVisionModelAndKeepsThemInHistory)
{
    ChatConfig config;
    config.model="mock-model";
    ChatClient client(config, std::make_shared<Mock>(), mockModel({"text", "image"}));

    CompletionRequest request;
    request.messages={imageMessage("<echo>seen</echo>")};

    CompletionResponse response;
    ASSERT_EQ(client.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(response.text, "seen");

    std::vector<Message> history=client.getHistory();
    ASSERT_GE(history.size(), 1u);
    EXPECT_TRUE(history.front().hasImageParts());
}

} // namespace arbiterAI
