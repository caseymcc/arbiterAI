#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/cacheManager.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/providers/mock.h"
#include "smallImageFixtures.h"
#include "routes.h"

#ifdef ARBITERAI_ENABLE_LLAMA
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/modelRuntime.h"
#endif

#include <gtest/gtest.h>

#ifdef ARBITERAI_ENABLE_LLAMA
namespace arbiterAI
{
namespace
{

const char *kSideDetail="Image #1 dimensions 8193×1 exceed the 8192 pixel limit per side";

class ImageEntrySpy : public Mock {
public:
    int completions=0;
    int streams=0;
    ErrorCode completion(const CompletionRequest &, const ModelInfo &, CompletionResponse &response) override
    {
        ++completions;
        response.text="spy response";
        return ErrorCode::Success;
    }
    ErrorCode streamingCompletion(const CompletionRequest &, std::function<void(const std::string &)> callback) override
    {
        ++streams;
        callback("spy response");
        return ErrorCode::Success;
    }
    ErrorCode streamingCompletion(const CompletionRequest &request, std::function<void(const std::string &)> callback,
        std::function<void()>) override
    {
        return streamingCompletion(request, callback);
    }
};

class LocalImageEntryTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelManager::reset();
        info.model="local-image-entry";
        info.provider="llama";
        info.inputModalities={"text", "image"};
        ModelVariant variant;
        variant.quantization="test";
        variant.download.filename="missing-image-entry-test.gguf";
        info.variants={variant};
        ModelManager::instance().addModel(info);
        request.model=info.model;
        request.messages={imageFixtures::message({imageFixtures::widePng()}), {"user", "Next turn"}};
        cachePath=std::filesystem::temp_directory_path()/"arbiterai-image-entry-test";
        std::filesystem::remove_all(cachePath);
    }
    void TearDown() override
    {
        std::filesystem::remove_all(cachePath);
        ModelManager::reset();
    }
    ModelInfo info;
    CompletionRequest request;
    std::filesystem::path cachePath;
};

TEST_F(LocalImageEntryTest, FacadeCompletionRefusesBeforeCacheAndProvider)
{
    CacheManager cache(cachePath, std::chrono::seconds(60));
    CompletionResponse cached;
    cached.text="cached invalid image";
    cache.put(request, cached);
    ASSERT_TRUE(cache.get(request).has_value());
    ArbiterAI ai(true, cachePath, std::chrono::seconds(60));
    ai.initialized=true;
    auto spy=std::make_unique<ImageEntrySpy>();
    ImageEntrySpy *observed=spy.get();
    ai.providers["llama"]=std::move(spy);
    CompletionResponse response;
    EXPECT_EQ(ai.completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_TRUE(response.text.empty());
    EXPECT_EQ(observed->completions, 0);
    cache.clear();
    response={};
    EXPECT_EQ(ai.completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_TRUE(response.text.empty());
    EXPECT_EQ(observed->completions, 0);
    std::string detail;
    EXPECT_FALSE(checkImageParts(request.messages, detail));
    EXPECT_EQ(detail, kSideDetail);
}

TEST_F(LocalImageEntryTest, FacadeBothStreamingFormsRefuseBeforeProvider)
{
    ArbiterAI ai;
    ai.initialized=true;
    auto spy=std::make_unique<ImageEntrySpy>();
    ImageEntrySpy *observed=spy.get();
    ai.providers["llama"]=std::move(spy);
    int callbacks=0, waits=0;
    auto callback=[&](const std::string &) { ++callbacks; };
    EXPECT_EQ(ai.streamingCompletion(request, callback), ErrorCode::InvalidRequest);
    EXPECT_EQ(ai.streamingCompletion(request, callback, [&]() { ++waits; }), ErrorCode::InvalidRequest);
    EXPECT_EQ(observed->streams, 0);
    EXPECT_EQ(callbacks, 0);
    EXPECT_EQ(waits, 0);
}

TEST_F(LocalImageEntryTest, ChatCompletionRefusesHistoryBeforeCacheAndProvider)
{
    ChatConfig config;
    config.model=info.model;
    config.enableCache=true;
    auto spy=std::make_shared<ImageEntrySpy>();
    ChatClient client(config, spy, info);
    ASSERT_EQ(client.addMessage(request.messages[0]), ErrorCode::Success);
    CompletionRequest next;
    next.messages={request.messages[1]};
    std::filesystem::path sessionCache=std::filesystem::temp_directory_path()/"arbiterai_cache"/client.getSessionId();
    CacheManager cache(sessionCache, config.cacheTTL);
    CompletionResponse cached;
    cached.text="cached invalid history";
    cache.put(request, cached);
    ASSERT_TRUE(cache.get(request).has_value());
    CompletionResponse response;
    EXPECT_EQ(client.completion(next, response), ErrorCode::InvalidRequest);
    EXPECT_TRUE(response.text.empty());
    EXPECT_EQ(spy->completions, 0);
    EXPECT_EQ(client.getHistorySize(), 1u);
    UsageStats stats;
    ASSERT_EQ(client.getUsageStats(stats), ErrorCode::Success);
    EXPECT_EQ(stats.cachedResponses, 0);
    next.messages[0].content="Uncached next turn";
    response={};
    EXPECT_EQ(client.completion(next, response), ErrorCode::InvalidRequest);
    EXPECT_TRUE(response.text.empty());
    EXPECT_EQ(spy->completions, 0);
    EXPECT_EQ(client.getHistorySize(), 1u);
    cache.clear();
    std::filesystem::remove_all(sessionCache);
}

TEST_F(LocalImageEntryTest, ChatStreamingRefusesHistoryBeforeProvider)
{
    ChatConfig config;
    config.model=info.model;
    auto spy=std::make_shared<ImageEntrySpy>();
    ChatClient client(config, spy, info);
    ASSERT_EQ(client.addMessage(request.messages[0]), ErrorCode::Success);
    CompletionRequest next;
    next.messages={request.messages[1]};
    int callbacks=0;
    EXPECT_EQ(client.streamingCompletion(next, [&](const std::string &, bool) { ++callbacks; }), ErrorCode::InvalidRequest);
    EXPECT_EQ(spy->streams, 0);
    EXPECT_EQ(callbacks, 0);
    EXPECT_EQ(client.getHistorySize(), 1u);
}

TEST_F(LocalImageEntryTest, CloudPathsKeepExistingImageBehavior)
{
    ASSERT_TRUE(ModelManager::instance().removeModel(info.model));
    info.provider="openai";
    ModelManager::instance().addModel(info);
    ArbiterAI ai;
    ai.initialized=true;
    auto spy=std::make_unique<ImageEntrySpy>();
    ImageEntrySpy *observed=spy.get();
    ai.providers["openai"]=std::move(spy);
    CompletionResponse response;
    EXPECT_EQ(ai.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(observed->completions, 1);
    int callbacks=0;
    EXPECT_EQ(ai.streamingCompletion(request, [&](const std::string &) { ++callbacks; }), ErrorCode::Success);
    EXPECT_EQ(callbacks, 1);

    ChatConfig config;
    config.model=info.model;
    auto chatSpy=std::make_shared<ImageEntrySpy>();
    ChatClient client(config, chatSpy, info);
    EXPECT_EQ(client.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(client.streamingCompletion(request, [&](const std::string &, bool) { ++callbacks; }), ErrorCode::Success);
    EXPECT_EQ(chatSpy->completions, 1);
    EXPECT_EQ(chatSpy->streams, 1);
}

#ifdef ARBITERAI_ENABLE_LLAMA
TEST_F(LocalImageEntryTest, RealHandlerRefusesBeforeVariantLoadQueueOrSse)
{
    ModelRuntime::reset();
    // The local model has no files to load or download if the route guard is removed.
    ASSERT_TRUE(ModelManager::instance().removeModel(info.model));
    info.variants.clear();
    ModelManager::instance().addModel(info);
    // The real runtime tracks a mock model load deterministically, without a GGUF or GPU.
    ModelInfo variantModel=info;
    variantModel.model="image-entry-variant";
    variantModel.provider="mock";
    ModelManager::instance().addModel(variantModel);
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    scheduler.initialize({});
    CompletionRequest sentinel;
    sentinel.model="unregistered-image-entry-sentinel";
    std::shared_ptr<InferenceJob> before=scheduler.submit(sentinel, false);
    for(bool streaming:{false, true})
    {
        for(const std::string &model:{info.model, info.model+":Q8_0", variantModel.model+":Q8_0"})
        {
            SCOPED_TRACE(model+(streaming?" stream":" completion"));
            httplib::Request http;
            http.body=nlohmann::json{{"model", model}, {"messages", request.messages}, {"stream", streaming}}.dump();
            httplib::Response response;
            server::handleChatCompletions(http, response);
            EXPECT_EQ(response.status, 400);
            EXPECT_EQ(response.get_header_value("Content-Type"), "application/json");
            EXPECT_FALSE(response.content_provider_);
            EXPECT_FALSE(response.is_chunked_content_provider_);
            nlohmann::json body=nlohmann::json::parse(response.body, nullptr, false);
            EXPECT_TRUE(body.is_object())<<response.body;
            if(body.is_object())
            {
                EXPECT_EQ(body["error"]["type"], "invalid_request_error");
                EXPECT_EQ(body["error"]["code"], "invalid_content");
                EXPECT_EQ(body["error"]["param"], "messages");
                EXPECT_EQ(body["error"]["message"], kSideDetail);
            }
            EXPECT_FALSE(ModelRuntime::instance().getModelState(info.model).has_value());
            EXPECT_FALSE(ModelRuntime::instance().getModelState(variantModel.model).has_value());
        }
    }
    std::shared_ptr<InferenceJob> after=scheduler.submit(sentinel, false);
    EXPECT_EQ(after->id, before->id+1)<<"the real handler must not submit any image job";
    scheduler.shutdown();
    ModelRuntime::reset();
}
#endif

} // namespace
} // namespace arbiterAI

#endif
