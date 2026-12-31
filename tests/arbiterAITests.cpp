#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/telemetryCollector.h"
#include "arbiterAI/cacheManager.h"
#include "arbiterAI/costManager.h"
#include "configTestSupport.h"
#include "completionTestProvider.h"
#include "priorityTestSupport.h"
#include "arbiterAI/providers/openai.h"
#include "arbiterAI/providers/anthropic.h"
#include "arbiterAI/providers/deepseek.h"
#include "arbiterAI/providers/openrouter.h"
#ifdef ARBITERAI_ENABLE_ONNX_GENAI
#include "arbiterAI/providers/onnxGenai.h"
#endif
#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <fstream>
#include <type_traits>

namespace arbiterAI
{

namespace
{

void expectUsage(const Usage &usage, int prompt, int completion, int total,
    int draft=0, int accepted=0)
{
    EXPECT_EQ(usage.prompt_tokens, prompt);
    EXPECT_EQ(usage.completion_tokens, completion);
    EXPECT_EQ(usage.total_tokens, total);
    EXPECT_EQ(usage.draft_tokens, draft);
    EXPECT_EQ(usage.draft_accepted_tokens, accepted);
}

void expectBasicUsageJson(const nlohmann::json &encoded, int prompt, int completion, int total)
{
    for(const char *key:{"prompt_tokens", "completion_tokens", "total_tokens"})
    {
        ASSERT_TRUE(encoded.contains(key))<<key;
        EXPECT_TRUE(encoded.at(key).is_number_integer())<<key;
    }
    EXPECT_EQ(encoded.at("prompt_tokens"), prompt);
    EXPECT_EQ(encoded.at("completion_tokens"), completion);
    EXPECT_EQ(encoded.at("total_tokens"), total);
}

void expectStoredUsage(const std::filesystem::path &cacheDir, int prompt, int completion, int total)
{
    std::vector<std::filesystem::path> entries;
    for(const std::filesystem::directory_entry &entry:std::filesystem::directory_iterator(cacheDir))
        entries.push_back(entry.path());
    ASSERT_EQ(entries.size(), 1u);
    std::ifstream file(entries.front());
    ASSERT_TRUE(file.is_open());
    nlohmann::json stored;
    file>>stored;
    ASSERT_TRUE(stored.contains("response"));
    ASSERT_TRUE(stored.at("response").contains("usage"));
    expectBasicUsageJson(stored.at("response").at("usage"), prompt, completion, total);
}

}

TEST(UsageTest, OrdinaryDefaultConstructionZerosAllCounters)
{
    Usage usage;
    CompletionResponse completion;
    EmbeddingResponse embedding;
    {
        SCOPED_TRACE("Usage usage;");
        expectUsage(usage, 0, 0, 0);
    }
    {
        SCOPED_TRACE("CompletionResponse completion;");
        expectUsage(completion.usage, 0, 0, 0);
    }
    {
        SCOPED_TRACE("EmbeddingResponse embedding;");
        expectUsage(embedding.usage, 0, 0, 0);
    }
}

TEST(UsageTest, FreshJsonContainsIntegerZeros)
{
    Usage usage;
    CompletionResponse response;
    const nlohmann::json usageJson=usage;
    const nlohmann::json responseJson=response;
    expectBasicUsageJson(usageJson, 0, 0, 0);
    expectBasicUsageJson(responseJson.at("usage"), 0, 0, 0);
    EXPECT_EQ(usageJson.size(), 3u);
    EXPECT_EQ(responseJson.at("usage"), usageJson);
}

TEST(UsageTest, SpeculativeJsonFieldsFollowDraftTokens)
{
    Usage usage{11, 7, 18};
    usage.draft_accepted_tokens=5;
    const nlohmann::json withoutDrafts=usage;
    EXPECT_FALSE(withoutDrafts.contains("draft_tokens"));
    EXPECT_FALSE(withoutDrafts.contains("draft_accepted_tokens"));
    EXPECT_EQ(withoutDrafts.size(), 3u);

    usage.draft_tokens=9;
    const nlohmann::json withDrafts=usage;
    EXPECT_EQ(withDrafts, (nlohmann::json{{"prompt_tokens", 11}, {"completion_tokens", 7},
        {"total_tokens", 18}, {"draft_tokens", 9}, {"draft_accepted_tokens", 5}}));
    expectUsage(withDrafts.get<Usage>(), 11, 7, 18, 9, 5);
}

TEST(UsageTest, ExplicitCountsSurviveJsonRoundTripsAndAggregateInitialization)
{
    static_assert(std::is_aggregate<Usage>::value, "Usage must remain a C++17 aggregate");
    Usage usage{11, 7, 18};
    expectUsage(usage, 11, 7, 18);
    const nlohmann::json usageJson=usage;
    expectBasicUsageJson(usageJson, 11, 7, 18);
    expectUsage(usageJson.get<Usage>(), 11, 7, 18);

    CompletionResponse response;
    response.usage=usage;
    const nlohmann::json responseJson=response;
    expectBasicUsageJson(responseJson.at("usage"), 11, 7, 18);
    expectUsage(responseJson.get<CompletionResponse>().usage, 11, 7, 18);
}

TEST(UsageTest, JsonRequiresEachBasicCounter)
{
    const nlohmann::json valid={{"prompt_tokens", 11}, {"completion_tokens", 7}, {"total_tokens", 18}};
    for(const char *key:{"prompt_tokens", "completion_tokens", "total_tokens"})
    {
        SCOPED_TRACE(key);
        nlohmann::json missing=valid;
        missing.erase(key);
        EXPECT_THROW(missing.get<Usage>(), nlohmann::json::out_of_range);
    }
}

TEST(UsageTest, FreshCompletionCachePersistsIntegerZeros)
{
    const std::filesystem::path cacheDir=test::configTestRoot()/"fresh-usage-cache";
    CompletionRequest request;
    request.model="owned-usage";
    request.messages={{"user", "offline cache fixture"}};
    CompletionResponse response;
    response.text="cached text";
    response.model=request.model;
    response.provider="mock";
    response.finishReason="stop";
    {
        CacheManager writer(cacheDir, std::chrono::hours(1));
        writer.put(request, response);
    }
    expectStoredUsage(cacheDir, 0, 0, 0);
    CacheManager reader(cacheDir, std::chrono::hours(1));
    const std::optional<CompletionResponse> restored=reader.get(request);
    ASSERT_TRUE(restored.has_value());
    expectUsage(restored->usage, 0, 0, 0);
    EXPECT_EQ(restored->text, response.text);
    EXPECT_EQ(restored->model, response.model);
    EXPECT_EQ(restored->provider, response.provider);
    EXPECT_EQ(restored->finishReason, response.finishReason);
}

TEST(UsageTest, ExplicitCompletionCachePreservesCounts)
{
    const std::filesystem::path cacheDir=test::configTestRoot()/"explicit-usage-cache";
    CompletionRequest request;
    request.model="owned-explicit-usage";
    CompletionResponse response;
    response.usage=Usage{23, 13, 36};
    {
        CacheManager writer(cacheDir, std::chrono::hours(1));
        writer.put(request, response);
    }
    expectStoredUsage(cacheDir, 23, 13, 36);
    CacheManager reader(cacheDir, std::chrono::hours(1));
    const std::optional<CompletionResponse> restored=reader.get(request);
    ASSERT_TRUE(restored.has_value());
    expectUsage(restored->usage, 23, 13, 36);
}

TEST(UsageTest, UninitializedCompletionFailureLeavesFreshZeroUsage)
{
    ArbiterAI ai(false);
    CompletionRequest request;
    request.model="unused-offline-model";
    CompletionResponse response;
    ASSERT_EQ(ai.completion(request, response), ErrorCode::InvalidRequest);
    expectUsage(response.usage, 0, 0, 0);
}

TEST(MessageCheckpointTest, JsonRoundTripsExplicitHintsWithoutChangingMessageData)
{
    CompletionRequest request;
    request.model="owned-local";
    request.messages={{"system", "instructions"}, {"user", "guidelines"}, {"tool", "result"}};
    request.messages[1].cacheCheckpoint=true;
    request.messages[2].cacheCheckpoint=true;
    request.messages[2].toolCallId="call-1";
    request.messages[2].name="lookup";
    nlohmann::json encoded=request;
    EXPECT_FALSE(encoded["messages"][0].contains("cache_checkpoint"));
    EXPECT_EQ(encoded["messages"][1].value("cache_checkpoint", false), true);
    CompletionRequest restored=encoded.get<CompletionRequest>();
    ASSERT_EQ(restored.messages.size(), 3u);
    EXPECT_FALSE(restored.messages[0].cacheCheckpoint);
    EXPECT_TRUE(restored.messages[1].cacheCheckpoint);
    EXPECT_TRUE(restored.messages[2].cacheCheckpoint);
    EXPECT_EQ(restored.messages[1].content, "guidelines");
    EXPECT_EQ(restored.messages[2].toolCallId, request.messages[2].toolCallId);
    EXPECT_EQ(restored.messages[2].name, request.messages[2].name);
    Message reused=restored.messages[1];
    from_json(nlohmann::json{{"role", "user"}, {"content", "next"}}, reused);
    EXPECT_FALSE(reused.cacheCheckpoint);
    from_json(nlohmann::json{{"role", "user"}, {"cache_checkpoint", false}}, reused);
    EXPECT_FALSE(reused.cacheCheckpoint);
    for(const nlohmann::json &invalid:{nlohmann::json(nullptr), nlohmann::json(1),
        nlohmann::json("true"), nlohmann::json::array(), nlohmann::json::object()})
    {
        EXPECT_THROW((nlohmann::json{{"role", "user"}, {"cache_checkpoint", invalid}}.get<Message>()),
            nlohmann::json::type_error);
    }
}

TEST(MessageCheckpointTest, LimitsExplicitHintsAcrossTheWholeConversation)
{
    CompletionRequest request;
    request.model="owned-local";
    request.messages.resize(kMaxMessageCheckpoints, Message{"user", "guidelines"});
    for(Message &message:request.messages)
        message.cacheCheckpoint=true;
    std::string error="stale";
    EXPECT_TRUE(checkMessageCheckpoints(request.messages, error));
    EXPECT_TRUE(error.empty());
    EXPECT_NO_THROW(nlohmann::json(request).get<CompletionRequest>());
    request.messages.push_back(Message{"user", "terminal"});
    request.messages.back().cacheCheckpoint=true;
    EXPECT_FALSE(checkMessageCheckpoints(request.messages, error));
    EXPECT_NE(error.find("messages[16].cache_checkpoint"), std::string::npos);
    EXPECT_NE(error.find("16 explicit checkpoints"), std::string::npos);
    EXPECT_THROW(nlohmann::json(request).get<CompletionRequest>(), nlohmann::json::type_error);
    request.messages.back().cacheCheckpoint=false;
    EXPECT_TRUE(checkMessageCheckpoints(request.messages, error));
    EXPECT_TRUE(error.empty());
}

class ArbiterAITest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ModelManager::reset();
    }
};

TEST_F(ArbiterAITest, CheckpointLimitRejectsBeforeCacheAndProviderDispatch)
{
    const std::filesystem::path cacheDir=test::configTestRoot()/"checkpoint-dispatch";
    ArbiterAI ai(true, cacheDir, std::chrono::hours(1));
    ai.initialized=true;
    ModelInfo model;
    model.model="owned-local-checkpoints";
    model.provider="llama";
    ModelManager::instance().addModel(model);
    std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
    test::CompletionTestProvider *provider=owned.get();
    ai.providers["llama"]=std::move(owned);
    CompletionRequest request;
    request.model=model.model;
    request.messages.resize(kMaxMessageCheckpoints+1, Message{"user", "guidelines"});
    for(Message &message:request.messages)
        message.cacheCheckpoint=true;
    CompletionResponse stale{};
    stale.model="stale";
    CacheManager cache(cacheDir, std::chrono::hours(1));
    cache.put(request, stale);
    CompletionResponse response;
    EXPECT_EQ(ai.completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_NE(response.model, "stale");
    EXPECT_EQ(ai.streamingCompletion(request, [](const std::string &) {}), ErrorCode::InvalidRequest);
    EXPECT_EQ(ai.streamingCompletion(request, [](const std::string &) {}, []() {}), ErrorCode::InvalidRequest);
    EXPECT_TRUE(ai.batchCompletion({request}).front().model.empty());
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
}

TEST(CompletionThinking, BudgetPrecedence)
{
    CompletionRequest request;
    for(const std::optional<int> configured:{std::optional<int>(), std::optional<int>(-1),
        std::optional<int>(0), std::optional<int>(32)})
    {
        SCOPED_TRACE(configured.value_or(-99));
        request.enable_thinking.reset();
        EXPECT_EQ(completionReasoningBudget(request, configured), configured);
        request.enable_thinking=false;
        EXPECT_EQ(completionReasoningBudget(request, configured), std::optional<int>(0));
        request.enable_thinking=true;
        EXPECT_EQ(completionReasoningBudget(request, configured),
            configured==0?std::optional<int>():configured);
    }
}

TEST_F(ArbiterAITest, ThinkingRejectsUnsupportedDispatchBeforeCache)
{
    const std::filesystem::path cacheDir=test::configTestRoot()/"thinking-dispatch";
    ArbiterAI ai(true, cacheDir, std::chrono::hours(1));
    ai.initialized=true;
    ModelInfo model;
    model.model="owned-cloud";
    model.provider="openai";
    ModelManager::instance().addModel(model);
    std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
    test::CompletionTestProvider *provider=owned.get();
    ai.providers["openai"]=std::move(owned);
    CacheManager cache(cacheDir, std::chrono::hours(1));
    for(const std::string &name:{model.model, std::string("owned-unregistered-thinking")})
    {
        for(bool enabled:{false, true})
        {
            SCOPED_TRACE(name);
            CompletionRequest request;
            request.model=name;
            request.messages={{"user", "answer"}};
            request.enable_thinking=enabled;
            CompletionResponse stale{};
            stale.model="stale";
            cache.put(request, stale);
            CompletionResponse response;
            EXPECT_EQ(ai.completion(request, response), ErrorCode::InvalidRequest);
            EXPECT_NE(response.model, stale.model);
            EXPECT_EQ(ai.streamingCompletion(request, [](const std::string &) {}), ErrorCode::InvalidRequest);
            EXPECT_EQ(ai.streamingCompletion(request, [](const std::string &) {}, []() {}), ErrorCode::InvalidRequest);
            EXPECT_TRUE(ai.batchCompletion({request}).front().model.empty());
        }
    }
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
}

TEST_F(ArbiterAITest, DirectProvidersRejectThinkingBeforeAuthentication)
{
    std::vector<std::unique_ptr<BaseProvider>> providers;
    providers.push_back(std::make_unique<OpenAI>());
    providers.push_back(std::make_unique<Anthropic>());
    providers.push_back(std::make_unique<Deepseek>());
    providers.push_back(std::make_unique<OpenRouter_LLM>());
#ifdef ARBITERAI_ENABLE_ONNX_GENAI
    providers.push_back(std::make_unique<OnnxGenai>());
#endif
    providers.push_back(std::make_unique<Mock>());
    for(const std::unique_ptr<BaseProvider> &provider:providers)
    {
        SCOPED_TRACE(provider->getProviderName());
        ModelInfo model;
        model.model="owned-thinking-"+provider->getProviderName();
        model.provider=provider->getProviderName();
        ModelManager::instance().addModel(model);
        for(bool enabled:{false, true})
        {
            CompletionRequest request;
            request.model=model.model;
            request.messages={{"user", "answer"}};
            request.enable_thinking=enabled;
            CompletionResponse response;
            EXPECT_EQ(provider->completion(request, model, response), ErrorCode::InvalidRequest);
            EXPECT_EQ(provider->streamingCompletion(request, [](const std::string &) {}), ErrorCode::InvalidRequest);
            EXPECT_TRUE(provider->batchCompletion({request}).front().model.empty());
        }
    }
}

TEST_F(ArbiterAITest, InvalidOutputLimitsRejectBeforeCacheAndProviderDispatch)
{
    const std::filesystem::path cacheDir=test::configTestRoot()/"output-limits";
    ArbiterAI ai(true, cacheDir, std::chrono::hours(1));
    ai.initialized=true;
    ModelInfo model;
    model.model="owned-cloud";
    model.provider="openai";
    ModelManager::instance().addModel(model);
    std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
    test::CompletionTestProvider *provider=owned.get();
    ai.providers["openai"]=std::move(owned);
    CacheManager cache(cacheDir, std::chrono::hours(1));

    for(int limit:{0, -1})
    {
        SCOPED_TRACE(limit);
        CompletionRequest request;
        request.model=model.model;
        request.messages={{"user", "prepare this prompt"}};
        request.max_tokens=limit;
        CompletionResponse stale{};
        stale.model="stale-response";
        stale.finishReason="length";
        cache.put(request, stale);

        CompletionResponse response;
        EXPECT_EQ(ai.completion(request, response), ErrorCode::InvalidRequest);
        EXPECT_NE(response.model, stale.model);
        EXPECT_EQ(ai.streamingCompletion(request, [](const std::string &) {}), ErrorCode::InvalidRequest);
        EXPECT_EQ(ai.streamingCompletion(request, [](const std::string &) {}, []() {}), ErrorCode::InvalidRequest);
        const std::vector<CompletionResponse> batch=ai.batchCompletion({request});
        ASSERT_EQ(batch.size(), 1u);
        EXPECT_TRUE(batch.front().model.empty());
    }
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
}

TEST_F(ArbiterAITest, DirectUnsupportedProvidersRejectLimitsBeforeAuthenticationOrLoading)
{
    std::vector<std::unique_ptr<BaseProvider>> providers;
    providers.push_back(std::make_unique<OpenAI>());
    providers.push_back(std::make_unique<Anthropic>());
    providers.push_back(std::make_unique<Deepseek>());
    providers.push_back(std::make_unique<OpenRouter_LLM>());
#ifdef ARBITERAI_ENABLE_ONNX_GENAI
    providers.push_back(std::make_unique<OnnxGenai>());
#endif
    providers.push_back(std::make_unique<Mock>());
    for(const std::unique_ptr<BaseProvider> &provider:providers)
    {
        SCOPED_TRACE(provider->getProviderName());
        ModelInfo model;
        model.model="owned-direct-"+provider->getProviderName();
        model.provider=provider->getProviderName();
        model.apiBase="http://127.0.0.1:1";
        provider->setApiUrl(model.apiBase.value());
        ModelManager::instance().addModel(model);
        for(int limit:{0, -1})
        {
            SCOPED_TRACE(limit);
            CompletionRequest request;
            request.model=model.model;
            request.max_tokens=limit;
            request.messages={{"user", "<echo>must not generate</echo>"}};
            CompletionResponse response{};
            EXPECT_EQ(provider->completion(request, model, response), ErrorCode::InvalidRequest);
            int chunks=0;
            EXPECT_EQ(provider->streamingCompletion(request, [&chunks](const std::string &) { ++chunks; }),
                ErrorCode::InvalidRequest);
            EXPECT_EQ(provider->streamingCompletion(request, [&chunks](const std::string &) { ++chunks; }, []() {}),
                ErrorCode::InvalidRequest);
            EXPECT_EQ(chunks, 0);
            const std::vector<CompletionResponse> batch=provider->batchCompletion({request});
            ASSERT_EQ(batch.size(), 1u);
            EXPECT_TRUE(batch.front().model.empty());
            EXPECT_TRUE(batch.front().text.empty());
        }
    }
}

TEST_F(ArbiterAITest, InheritedBatchRejectsInvalidLimitsBeforeDispatch)
{
    ModelInfo model;
    model.model="owned-batch-cloud";
    model.provider="openai";
    ModelManager::instance().addModel(model);
    test::CompletionTestProvider provider;
    for(int limit:{0, -1})
    {
        SCOPED_TRACE(limit);
        CompletionRequest request;
        request.model=model.model;
        request.max_tokens=limit;
        request.messages={{"user", "prepare this prompt"}};
        const std::vector<CompletionResponse> batch=provider.batchCompletion({request});
        ASSERT_EQ(batch.size(), 1u);
        EXPECT_TRUE(batch.front().model.empty());
        EXPECT_EQ(provider.completionCalls, 0);
    }
}

TEST_F(ArbiterAITest, LocalWarmCompletionBypassesResponseCacheReadAndWrite)
{
    const std::filesystem::path cacheDir=test::configTestRoot()/"warm-responses";
    ArbiterAI ai(true, cacheDir, std::chrono::hours(1));
    ai.initialized=true;
    ModelInfo model;
    model.model="owned-local";
    model.provider="llama";
    ModelManager::instance().addModel(model);
    std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
    test::CompletionTestProvider *provider=owned.get();
    ai.providers["llama"]=std::move(owned);
    CacheManager cache(cacheDir, std::chrono::hours(1));
    CompletionRequest request;
    request.model=model.model;
    request.messages={{"user", "prepare this prompt"}};
    request.max_tokens=0;
    CompletionResponse stale{};
    stale.model="stale-response";
    stale.finishReason="length";
    cache.put(request, stale);

    CompletionResponse response;
    ASSERT_EQ(ai.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(provider->completionCalls, 1);
    EXPECT_EQ(response.model, model.model);
    EXPECT_EQ(response.usage.prompt_tokens, 17);
    cache.clear();
    ASSERT_EQ(ai.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(provider->completionCalls, 2);
    EXPECT_FALSE(cache.get(request).has_value());

    cache.put(request, stale);
    const std::vector<CompletionResponse> batch=ai.batchCompletion({request});
    ASSERT_EQ(batch.size(), 1u);
    EXPECT_EQ(provider->completionCalls, 3);
    EXPECT_EQ(batch.front().model, model.model);
    EXPECT_EQ(batch.front().finishReason, "length");
    EXPECT_EQ(batch.front().usage.prompt_tokens, 17);
}

TEST_F(ArbiterAITest, MixedWarmBatchRetainsMetadataAndAccountsForEmptySuccess)
{
    const std::filesystem::path cacheDir=test::configTestRoot()/"mixed-warm-batch";
    const std::filesystem::path costFile=test::configTestRoot()/"mixed-warm-cost.json";
    ArbiterAI ai(true, cacheDir, std::chrono::hours(1), 100.0, costFile);
    ai.initialized=true;
    ModelInfo model;
    model.model="owned-mixed-local";
    model.provider="llama";
    model.pricing.prompt_token_cost=0.25;
    model.pricing.completion_token_cost=0.5;
    ModelManager::instance().addModel(model);
    std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
    test::CompletionTestProvider *provider=owned.get();
    ai.providers["llama"]=std::move(owned);
    CacheManager cache(cacheDir, std::chrono::hours(1));
    CompletionRequest warm;
    warm.model=model.model;
    warm.messages={{"user", "prepare this prompt"}};
    warm.max_tokens=0;
    CompletionRequest cached=warm;
    cached.max_tokens=2;
    CompletionResponse old{};
    old.model="old-empty-warm";
    old.finishReason="length";
    cache.put(warm, old);
    CompletionResponse positive{};
    positive.model="cached-positive";
    positive.text="cached reply";
    positive.finishReason="stop";
    cache.put(cached, positive);

    const std::vector<CompletionResponse> batch=ai.batchCompletion({cached, warm});
    ASSERT_EQ(batch.size(), 2u);
    EXPECT_EQ(batch[0].model, positive.model);
    EXPECT_EQ(batch[0].text, positive.text);
    EXPECT_EQ(provider->completionCalls, 1);
    EXPECT_EQ(batch[1].model, model.model);
    EXPECT_EQ(batch[1].provider, "llama");
    EXPECT_TRUE(batch[1].text.empty());
    EXPECT_TRUE(batch[1].reasoningContent.empty());
    EXPECT_TRUE(batch[1].toolCalls.empty());
    EXPECT_EQ(batch[1].finishReason, "length");
    EXPECT_EQ(batch[1].usage.prompt_tokens, 17);
    EXPECT_EQ(batch[1].usage.completion_tokens, 0);
    EXPECT_EQ(batch[1].usage.total_tokens, 17);
    EXPECT_DOUBLE_EQ(batch[1].cost, 4.25);
    EXPECT_DOUBLE_EQ(CostManager(costFile, 100.0).getTotalCost(), 4.25);
    ASSERT_TRUE(cache.get(warm).has_value());
    EXPECT_EQ(cache.get(warm)->model, old.model);

    cache.clear();
    const std::vector<CompletionResponse> fresh=ai.batchCompletion({warm});
    ASSERT_EQ(fresh.size(), 1u);
    EXPECT_EQ(fresh[0].model, model.model);
    EXPECT_FALSE(cache.get(warm).has_value());
    EXPECT_DOUBLE_EQ(CostManager(costFile, 100.0).getTotalCost(), 8.5);

    // Positive batch and single completions still populate and consume the cache.
    const std::vector<CompletionResponse> generated=ai.batchCompletion({cached});
    ASSERT_EQ(generated.size(), 1u);
    EXPECT_EQ(generated[0].text, "reply");
    EXPECT_EQ(provider->completionCalls, 3);
    ASSERT_TRUE(cache.get(cached).has_value());
    CompletionResponse response{};
    EXPECT_EQ(ai.completion(cached, response), ErrorCode::Success);
    EXPECT_EQ(response.text, "reply");
    EXPECT_EQ(provider->completionCalls, 3);
    cache.clear();
    EXPECT_EQ(ai.completion(cached, response), ErrorCode::Success);
    EXPECT_EQ(provider->completionCalls, 4);
    EXPECT_TRUE(cache.get(cached).has_value());

    provider->result=ErrorCode::GenerationError;
    const double beforeFailure=CostManager(costFile, 100.0).getTotalCost();
    const std::vector<CompletionResponse> failed=ai.batchCompletion({warm});
    ASSERT_EQ(failed.size(), 1u);
    EXPECT_TRUE(failed[0].model.empty());
    EXPECT_TRUE(failed[0].finishReason.empty());
    EXPECT_FALSE(cache.get(warm).has_value());
    EXPECT_DOUBLE_EQ(CostManager(costFile, 100.0).getTotalCost(), beforeFailure);
}

TEST_F(ArbiterAITest, PromptCacheKeysShareResponseCacheWithoutProviderDispatch)
{
    const std::filesystem::path cacheDir=test::configTestRoot()/"affinity-responses";
    ArbiterAI ai(true, cacheDir, std::chrono::hours(1));
    ai.initialized=true;
    ModelInfo model;
    model.model="owned-affinity-local";
    model.provider="llama";
    ModelManager::instance().addModel(model);
    std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
    test::CompletionTestProvider *provider=owned.get();
    ai.providers["llama"]=std::move(owned);
    CacheManager cache(cacheDir, std::chrono::hours(1));
    CompletionRequest request;
    request.model=model.model;
    request.messages={{"user", "same conversation"}};
    CompletionResponse cached{};
    cached.model=model.model;
    cached.text="cached without inference";

    const std::vector<std::optional<std::string>> keys={std::nullopt, "", "Task-A", "task-a"};
    for(const std::optional<std::string> &stored:keys)
    {
        SCOPED_TRACE(stored.value_or("<absent>"));
        cache.clear();
        request.prompt_cache_key=stored;
        cache.put(request, cached);
        for(const std::optional<std::string> &lookup:keys)
        {
            SCOPED_TRACE(lookup.value_or("<absent>"));
            request.prompt_cache_key=lookup;
            CompletionResponse response{};
            ASSERT_EQ(ai.completion(request, response), ErrorCode::Success);
            EXPECT_EQ(response.text, cached.text);
            EXPECT_EQ(provider->completionCalls, 0);
            const std::vector<CompletionResponse> batch=ai.batchCompletion({request});
            ASSERT_EQ(batch.size(), 1u);
            EXPECT_EQ(batch.front().text, cached.text);
            EXPECT_EQ(provider->completionCalls, 0);
        }
    }
    request.messages.front().content="different conversation";
    EXPECT_FALSE(cache.get(request).has_value());
}

TEST(CompletionRequestJson, PromptCacheKeyRetainsAbsentEmptyAndOpaqueValues)
{
    const nlohmann::json base={{"model", "local"}, {"messages", nlohmann::json::array()}};
    for(const std::optional<std::string> &key:
        std::vector<std::optional<std::string>>{std::nullopt, "", "Task/A aB"})
    {
        SCOPED_TRACE(key.value_or("<absent>"));
        nlohmann::json input=base;
        if(key.has_value())
            input["prompt_cache_key"]=*key;
        CompletionRequest decoded=input.get<CompletionRequest>();
        EXPECT_EQ(decoded.prompt_cache_key, key);
        CompletionRequest request;
        request.model="local";
        request.prompt_cache_key=key;
        EXPECT_EQ(nlohmann::json(request), input);
        decoded.prompt_cache_key="stale";
        base.get_to(decoded);
        EXPECT_FALSE(decoded.prompt_cache_key.has_value());
    }
    for(const nlohmann::json &invalid:std::vector<nlohmann::json>{nullptr, false, 7, 1.5,
        nlohmann::json::array(), nlohmann::json::object()})
    {
        nlohmann::json input=base;
        input["prompt_cache_key"]=invalid;
        EXPECT_THROW(input.get<CompletionRequest>(), nlohmann::json::type_error);
    }
}

TEST(CompletionRequestJson, SeedRoundTrips)
{
    CompletionRequest request;
    request.model="m";
    request.seed=-7;
    nlohmann::json requestJson=request;
    EXPECT_EQ(requestJson.at("seed"), -7);
    EXPECT_EQ(requestJson.get<CompletionRequest>().seed, std::optional<int64_t>(-7));

    request.seed.reset();
    requestJson=request;
    EXPECT_FALSE(requestJson.contains("seed"));
    EXPECT_FALSE(requestJson.get<CompletionRequest>().seed.has_value());
}

TEST(CompletionRequestJson, PriorityRoundTripsAndClearsWhenAbsent)
{
    CompletionRequest request;
    request.model="m";
    for(int32_t priority:{INT32_MIN, -10, 0, 10, INT32_MAX})
    {
        SCOPED_TRACE(priority);
        request.priority=priority;
        nlohmann::json encoded=request;
        EXPECT_EQ(encoded.value("priority", nlohmann::json()), nlohmann::json(priority));
        EXPECT_EQ(encoded.get<CompletionRequest>().priority, request.priority);
        // Positive integers parsed from a wire body have unsigned JSON representation.
        EXPECT_EQ(nlohmann::json::parse(encoded.dump()).get<CompletionRequest>().priority, request.priority);
    }
    request.priority.reset();
    nlohmann::json encoded=request;
    EXPECT_FALSE(encoded.contains("priority"));
    request.priority=10;
    encoded.get_to(request);
    EXPECT_FALSE(request.priority.has_value());
    EXPECT_FALSE(encoded.get<CompletionRequest>().priority.has_value());
}

TEST(CompletionRequestJson, PriorityRejectsNonInt32JsonBeforeNarrowing)
{
    for(const nlohmann::json &priority:tests::invalidPriorities())
    {
        SCOPED_TRACE(priority.dump());
        nlohmann::json encoded={{"model", "m"}, {"messages", nlohmann::json::array()}, {"priority", priority}};
        try
        {
            encoded.get<CompletionRequest>();
            ADD_FAILURE()<<"expected priority validation to reject "<<priority.dump();
        }
        catch(const nlohmann::json::exception &error)
        {
            EXPECT_NE(std::string(error.what()).find("priority"), std::string::npos);
        }
    }
}

TEST(CompletionRequestJson, ThinkingOverrideRoundTripsOnlyAsNestedBoolean)
{
    CompletionRequest request;
    request.model="m";
    for(const std::optional<bool> override:{std::optional<bool>(), std::optional<bool>(false), std::optional<bool>(true)})
    {
        SCOPED_TRACE(override.has_value()?(override.value()?"true":"false"):"omitted");
        request.enable_thinking=override;
        const nlohmann::json encoded=request;
        EXPECT_FALSE(encoded.contains("enable_thinking"));
        if(override.has_value())
        {
            ASSERT_TRUE(encoded.contains("chat_template_kwargs"))<<encoded.dump();
            EXPECT_EQ(encoded.at("chat_template_kwargs"), (nlohmann::json{{"enable_thinking", override.value()}}));
        }
        else
            EXPECT_FALSE(encoded.contains("chat_template_kwargs"));
        EXPECT_EQ(nlohmann::json::parse(encoded.dump()).get<CompletionRequest>().enable_thinking, override);
    }
}

TEST(CompletionRequestJson, ThinkingOverrideClearsReusedDestinationWhenAbsent)
{
    for(const nlohmann::json &kwargs:std::vector<nlohmann::json>{
        nullptr, nlohmann::json::object(), {{"unrelated_keyword", true}}})
    {
        for(bool previous:{false, true})
        {
            SCOPED_TRACE(kwargs.dump()+" previous="+std::to_string(previous));
            CompletionRequest request;
            request.enable_thinking=previous;
            nlohmann::json encoded={{"model", "m"}, {"messages", nlohmann::json::array()},
                {"enable_thinking", true}};
            if(!kwargs.is_null())
                encoded["chat_template_kwargs"]=kwargs;
            encoded.get_to(request);
            EXPECT_FALSE(request.enable_thinking.has_value());
            EXPECT_FALSE(nlohmann::json(request).contains("chat_template_kwargs"));
        }
    }
}

TEST(CompletionRequestJson, ThinkingOverrideRejectsMalformedContainerAndMember)
{
    for(bool container:{false, true})
    {
        for(const nlohmann::json &value:std::vector<nlohmann::json>{
            nullptr, 0, 1, 1.5, "false", nlohmann::json::array(), nlohmann::json::object(), false})
        {
            if((container && value.is_object()) || (!container && value.is_boolean()))
                continue;
            SCOPED_TRACE("container="+std::to_string(container)+" value="+value.dump());
            nlohmann::json encoded={{"model", "m"}, {"messages", nlohmann::json::array()}};
            encoded["chat_template_kwargs"]=container?value:nlohmann::json{{"enable_thinking", value}};
            try
            {
                encoded.get<CompletionRequest>();
                ADD_FAILURE()<<"expected strict thinking validation to reject "<<encoded.dump();
            }
            catch(const nlohmann::json::type_error &error)
            {
                const std::string param=container?"chat_template_kwargs":"chat_template_kwargs.enable_thinking";
                EXPECT_NE(std::string(error.what()).find(param), std::string::npos);
            }
        }
    }
}

TEST(CompletionRequestJson, SamplingFieldsRoundTrip)
{
    CompletionRequest request;
    request.model="m";
    request.logit_bias=std::map<std::string, double>{{"15", -100.0}, {"7", 2.5}};
    request.top_k=1;
    request.min_p=0.1;
    request.typical_p=0.9;
    request.top_n_sigma=1.5;
    request.min_keep=3;
    request.repeat_penalty=1.3;
    request.repeat_last_n=-1;
    request.ignore_eos=true;
    request.dry_multiplier=0.8;
    request.dry_base=1.5;
    request.dry_allowed_length=4;
    request.dry_penalty_last_n=128;
    request.dry_sequence_breakers=std::vector<std::string>{"\n", "."};
    request.xtc_probability=0.5;
    request.xtc_threshold=0.2;
    request.mirostat=2;
    request.mirostat_tau=4.0;
    request.mirostat_eta=0.2;
    request.dynatemp_range=0.5;
    request.dynatemp_exponent=1.5;
    request.samplers=std::vector<std::string>{"top_k", "temperature"};

    nlohmann::json requestJson=request;
    nlohmann::json expected={
        {"logit_bias", {{"15", -100.0}, {"7", 2.5}}},
        {"top_k", 1}, {"min_p", 0.1}, {"typical_p", 0.9}, {"top_n_sigma", 1.5}, {"min_keep", 3},
        {"repeat_penalty", 1.3}, {"repeat_last_n", -1}, {"ignore_eos", true},
        {"dry_multiplier", 0.8}, {"dry_base", 1.5}, {"dry_allowed_length", 4}, {"dry_penalty_last_n", 128},
        {"dry_sequence_breakers", {"\n", "."}},
        {"xtc_probability", 0.5}, {"xtc_threshold", 0.2},
        {"mirostat", 2}, {"mirostat_tau", 4.0}, {"mirostat_eta", 0.2},
        {"dynatemp_range", 0.5}, {"dynatemp_exponent", 1.5},
        {"samplers", {"top_k", "temperature"}}
    };
    for(const auto &[key, value]:expected.items())
        EXPECT_EQ(requestJson.value(key, nlohmann::json()), value)<<key;

    CompletionRequest back=requestJson.get<CompletionRequest>();
    nlohmann::json backJson=back;
    EXPECT_EQ(backJson, requestJson);

    nlohmann::json unsetJson=CompletionRequest{"m", {}};
    for(const auto &[key, value]:expected.items())
        EXPECT_FALSE(unsetJson.contains(key))<<key;
}

//TEST_F(ArbiterAITest, GetDownloadStatus)
//{
//    arbiterAI ai;
//    ai.initialize({});
//    std::string error;
//
//    // Initialize ModelManager so the model can be found.
//    ModelManager &mm = ModelManager::instance();
//    ModelInfo model;
//    model.model = "non-existent-model";
//    model.provider = "llama";
//    mm.addModel(model);
//
//    EXPECT_EQ(ai.getDownloadStatus("non-existent-model", error), DownloadStatus::NotStarted);
//}

TEST_F(ArbiterAITest, SupportModelDownload)
{
    ArbiterAI ai;
    ModelManager &mm = ModelManager::instance();

    ModelInfo localModel;
    localModel.model = "local-model";
    localModel.provider = "llama"; // Llama provider supports downloads
    mm.addModel(localModel);

    ModelInfo remoteModel;
    remoteModel.model = "remote-model";
    remoteModel.provider = "openai"; // OpenAI provider does not support downloads
    mm.addModel(remoteModel);

#ifdef ARBITERAI_ENABLE_LLAMA
    EXPECT_TRUE(ai.supportModelDownload("llama"));
#else
    EXPECT_FALSE(ai.supportModelDownload("llama"));
#endif
    EXPECT_FALSE(ai.supportModelDownload("openai"));
    EXPECT_FALSE(ai.supportModelDownload("unknown-provider"));
}

// --- Multimodal dispatch + modality-aware pricing ---

class ArbiterAIMultimodalTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ModelManager::reset();
        m_wasInitialized=ArbiterAI::instance().initialized;
        ArbiterAI::instance().initialized=true;
    }

    void TearDown() override
    {
        ArbiterAI::instance().initialized=m_wasInitialized;
    }

    bool m_wasInitialized=false;
};

TEST_F(ArbiterAIMultimodalTest, GenerateImageComputesCost)
{
    ModelInfo model;
    model.model="mock-image";
    model.provider="mock";
    model.mode=modes::Image;
    model.pricing.image_cost=0.04;
    ModelManager::instance().addModel(model);

    ImageGenerationRequest request;
    request.model="mock-image";
    request.prompt="a blue sphere";
    request.n=3;

    ImageGenerationResponse response;
    ErrorCode err=ArbiterAI::instance().generateImage(request, response);

    EXPECT_EQ(err, ErrorCode::Success);
    ASSERT_EQ(response.images.size(), 3u);
    EXPECT_DOUBLE_EQ(response.cost, 3*0.04);
}

TEST_F(ArbiterAIMultimodalTest, SynthesizeSpeechComputesCost)
{
    ModelInfo model;
    model.model="mock-speech";
    model.provider="mock";
    model.mode=modes::Speech;
    model.pricing.audio_output_cost_per_character=0.001;
    ModelManager::instance().addModel(model);

    SpeechRequest request;
    request.model="mock-speech";
    request.input="hello"; // 5 characters

    SpeechResponse response;
    ErrorCode err=ArbiterAI::instance().synthesizeSpeech(request, response);

    EXPECT_EQ(err, ErrorCode::Success);
    EXPECT_DOUBLE_EQ(response.cost, 5*0.001);
}

TEST_F(ArbiterAIMultimodalTest, TranscribeSucceeds)
{
    ModelInfo model;
    model.model="mock-transcribe";
    model.provider="mock";
    model.mode=modes::Transcription;
    ModelManager::instance().addModel(model);

    AudioTranscriptionRequest request;
    request.model="mock-transcribe";
    request.audio={0x01, 0x02, 0x03};

    AudioTranscriptionResponse response;
    ErrorCode err=ArbiterAI::instance().transcribe(request, response);

    EXPECT_EQ(err, ErrorCode::Success);
    EXPECT_FALSE(response.text.empty());
}

TEST_F(ArbiterAIMultimodalTest, UnknownModelRejected)
{
    ImageGenerationRequest request;
    request.model="does-not-exist";
    request.prompt="x";

    ImageGenerationResponse response;
    EXPECT_EQ(ArbiterAI::instance().generateImage(request, response), ErrorCode::UnknownModel);
}

TEST_F(ArbiterAIMultimodalTest, DispatchRecordsModalityTelemetry)
{
    TelemetryCollector::reset();

    ModelInfo model;
    model.model="mock-image-tel";
    model.provider="mock";
    model.mode=modes::Image;
    ModelManager::instance().addModel(model);

    ImageGenerationRequest request;
    request.model="mock-image-tel";
    request.prompt="a green triangle";
    request.n=2;

    ImageGenerationResponse response;
    ASSERT_EQ(ArbiterAI::instance().generateImage(request, response), ErrorCode::Success);

    SystemSnapshot snap=TelemetryCollector::instance().getSnapshot();
    EXPECT_EQ(snap.requestsByModality["image"], 1);
    EXPECT_EQ(snap.imagesGenerated, 2);
}

TEST(VersionInfoTest, ReleaseBuildIsPlainVersion)
{
    VersionInfo version{0, 1, 15, "b1", "", ""};
    EXPECT_EQ(version.toString(), "0.1.15");
}

TEST(VersionInfoTest, TestBuildCarriesBuildId)
{
    VersionInfo version{0, 1, 15, "b1", "22.9149379.dirty", "2026-10-16T17:50:49Z"};
    EXPECT_EQ(version.toString(), "0.1.15+22.9149379.dirty");
}

TEST(VersionInfoTest, CompiledVersionHasBuildTime)
{
    VersionInfo version=getVersion();
    EXPECT_FALSE(version.buildTime.empty());
    EXPECT_EQ(version.toString().rfind(std::to_string(version.major)+".", 0), 0u);
}

} // namespace arbiterAI
