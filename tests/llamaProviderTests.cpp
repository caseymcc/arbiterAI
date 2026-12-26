#include "configTestSupport.h"
#include "completionTestProvider.h"
#include "llamaSlotEngineTestAccess.h"
#include <gtest/gtest.h>
#include <thread>
#include <atomic>

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/cacheManager.h"
#include "arbiterAI/chatBoundaryTemplates.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/providers/llama.h"
#include "arbiterAI/telemetryCollector.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/llamaParams.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/slotEngine.h"
#include "server/routes.h"
#include "server/chatCompletionResponse.h"

#include <llama.h>
#include <ggml-backend.h>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <spdlog/sinks/base_sink.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <thread>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <sstream>
#include <iostream>
#include <regex>
#include <set>
#include <string>
#include <cmath>
#include <limits>
#include <cstring>

namespace arbiterAI
{

TEST(LlamaCheckpointMetadataTest, ExcessHintsRejectBeforeModelLoadInEveryCompletionMode)
{
    Llama provider;
    CompletionRequest request;
    request.model="no-such-checkpoint-model";
    request.messages.resize(kMaxMessageCheckpoints+1, Message{"user", "guidelines"});
    for(Message &message:request.messages)
        message.cacheCheckpoint=true;
    ModelInfo model;
    model.model=request.model;
    model.provider="llama";
    CompletionResponse response;
    EXPECT_EQ(provider.completion(request, model, response), ErrorCode::InvalidRequest);
    EXPECT_NE(provider.lastErrorDetail().find("messages[16].cache_checkpoint"), std::string::npos);
    EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) {}), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) {}, []() {}), ErrorCode::InvalidRequest);
    EXPECT_NE(provider.lastErrorDetail().find("16 explicit checkpoints"), std::string::npos);
}

// The real-model tests take their GGUFs from environment variables and skip
// when one is unset or its file is missing (mm ref qwen-gguf-reasoning-test):
// NOTHINK_MODEL_PATH: Qwen2.5-1.5B-Instruct-Q4_K_M; THINK_MODEL_PATH: a model
// with single-token <think>/</think> (Qwen3-0.6B-Q8_0).
static const std::string MODEL_NAME="provider-test";
static const std::string SMALL_MODEL_NAME="provider-test-small";

/// Registers the GGUF at \p path as llama model \p name with one variant
/// \p quantization, and points the runtime's models dir at its directory.
static bool registerModelFile(const std::filesystem::path &file, const std::string &name,
    const std::string &quantization, const nlohmann::json &extra=nlohmann::json::object())
{
    nlohmann::json modelJson={
        {"model", name},
        {"provider", "llama"},
        {"ranking", 1},
        {"version", "1.1.0"},
        {"context_window", 4096},
        {"max_tokens", 2048},
        {"max_output_tokens", 1024},
        {"hardware_requirements", {{"min_system_ram_mb", 1024}, {"parameter_count", "1B"}}},
        {"context_scaling", {{"base_context", 4096}, {"max_context", 32768}, {"vram_per_1k_context_mb", 32}}},
        {"variants", nlohmann::json::array({{
            {"quantization", quantization},
            {"file_size_mb", static_cast<int>(std::filesystem::file_size(file)/(1024*1024))},
            {"min_vram_mb", 1024},
            {"recommended_vram_mb", 2048},
            {"download", {{"url", ""}, {"sha256", ""}, {"filename", file.filename().string()}}}
        }})}
    };
    modelJson.update(extra);
    std::string error;
    if(!ModelManager::instance().addModelFromJson(modelJson, error))
    {
        ADD_FAILURE()<<"addModelFromJson failed: "<<error;
        return false;
    }
    ModelRuntime::instance().setModelsDir(file.parent_path().string());
    return true;
}

/// The file named by environment variable \p variable; empty when it is unset
/// or the file is missing.
static std::filesystem::path modelFileFromEnv(const char *variable)
{
    const char *path=std::getenv(variable);
    if(!path||!std::filesystem::exists(path))
        return {};
    return std::filesystem::path(path);
}

class LlamaProviderTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelRuntime::reset();
        TelemetryCollector::reset();

        ArbiterAI &ai=ArbiterAI::instance();
        ai.initialize({test::emptyLocalConfig()});

        std::filesystem::path file=modelFileFromEnv("NOTHINK_MODEL_PATH");
        if(file.empty())
            GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
        ASSERT_TRUE(registerModelFile(file, MODEL_NAME, "Q4_K_M"));
    }

    void TearDown() override
    {
        ModelRuntime::reset();
        TelemetryCollector::reset();
    }
};

TEST_F(LlamaProviderTest, ColdWarmRequestCannotBeAcknowledgedByOldEmptyResponse)
{
    const std::filesystem::path cacheDir=test::configTestRoot()/"cold-warm-cache";
    ArbiterAI ai(true, cacheDir, std::chrono::hours(1));
    ai.initialized=true;
    CompletionRequest request;
    request.model=MODEL_NAME;
    request.max_tokens=0;
    request.messages={{"user", "Remember that the orchard has seven apple trees."}};
    CompletionResponse old{};
    old.model=MODEL_NAME;
    old.provider="llama";
    old.finishReason="length";
    CacheManager cache(cacheDir, std::chrono::hours(1));
    cache.put(request, old);
    ASSERT_EQ(ModelRuntime::instance().getSlotEngine(MODEL_NAME), nullptr);

    CompletionResponse response;
    ASSERT_EQ(ai.completion(request, response), ErrorCode::Success);
    EXPECT_TRUE(response.text.empty());
    EXPECT_TRUE(response.reasoningContent.empty());
    EXPECT_TRUE(response.toolCalls.empty());
    EXPECT_EQ(response.finishReason, "length");
    EXPECT_EQ(response.usage.completion_tokens, 0);
    EXPECT_GT(response.usage.prompt_tokens, 0);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(MODEL_NAME);
    ASSERT_NE(engine, nullptr)<<"an empty response-cache entry must not acknowledge a cold warm request";
    EXPECT_FALSE(engine->kvRecord(0).empty());
    ASSERT_FALSE(engine->slotStatus().empty());
    const std::chrono::steady_clock::time_point until=std::chrono::steady_clock::now()+std::chrono::seconds(1);
    while(engine->slotStatus().front().state!="idle" && std::chrono::steady_clock::now()<until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    EXPECT_EQ(engine->slotStatus().front().state, "idle");
}

TEST_F(LlamaProviderTest, HarmonyPreparationPreservesExplicitZeroLimit)
{
    ASSERT_EQ(ArbiterAI::instance().loadModel(MODEL_NAME, "Q4_K_M", 512), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    ModelInfo model=ModelManager::instance().getModelInfo(MODEL_NAME).value();
    model.apiFormat="harmony";
    CompletionRequest request;
    request.model=MODEL_NAME;
    request.max_tokens=0;
    request.messages={{"user", "Hello"}};
    Llama provider;
    std::string formatted, result;
    std::vector<int32_t> tokens;
    ASSERT_EQ(provider.tokenizePrompt(engine->model(), request, model, std::nullopt, tokens, formatted), ErrorCode::Success);
    ASSERT_FALSE(tokens.empty());
    std::shared_ptr<LlamaGeneration> generation;
    ASSERT_EQ(provider.prepareGeneration(*engine, request, model, tokens, std::nullopt, nullptr,
        result, nullptr, nullptr, nullptr, generation), ErrorCode::Success);
    ASSERT_NE(generation, nullptr);
    EXPECT_EQ(generation->maxTokens, 0);
}

TEST_F(LlamaProviderTest, NegativeLimitRejectsDirectAndScheduledRequests)
{
    CompletionRequest request;
    request.model=MODEL_NAME;
    request.max_tokens=-1;
    request.messages={{"user", "Hello"}};
    Llama provider;
    const ModelInfo model=ModelManager::instance().getModelInfo(MODEL_NAME).value();
    CompletionResponse response;
    EXPECT_EQ(provider.completion(request, model, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) {}), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) {}, []() {}), ErrorCode::InvalidRequest);
    EXPECT_EQ(ModelRuntime::instance().getSlotEngine(MODEL_NAME), nullptr);

    struct SchedulerCleanup {
        ~SchedulerCleanup() { InferenceScheduler::instance().shutdown(); }
    } cleanup;
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    scheduler.initialize({});
    for(bool streaming:{false, true})
    {
        SCOPED_TRACE(streaming);
        const std::shared_ptr<InferenceJob> job=scheduler.submit(request, streaming);
        std::unique_lock<std::mutex> lock(job->completionMutex);
        ASSERT_TRUE(job->completionCv.wait_for(lock, std::chrono::seconds(30),
            [&job]() { return job->complete.load(); }));
        EXPECT_EQ(job->result, ErrorCode::InvalidRequest);
        EXPECT_EQ(job->promptTokens, 0);
    }
}

TEST_F(LlamaProviderTest, ZeroGenerationDoesNotFlushParserBufferedReply)
{
    ASSERT_EQ(ArbiterAI::instance().loadModel(MODEL_NAME, "Q4_K_M", 512), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    const ModelInfo model=ModelManager::instance().getModelInfo(MODEL_NAME).value();
    CompletionRequest request;
    request.model=MODEL_NAME;
    request.max_tokens=0;
    request.messages={{"user", "Hello"}};
    request.stop=std::vector<std::string>{"held suffix"};
    Llama provider;
    std::string formatted, result;
    std::vector<int32_t> tokens;
    std::shared_ptr<ChatSession> session;
    ASSERT_EQ(provider.tokenizePrompt(engine->model(), request, model, std::nullopt, tokens, formatted, &session),
        ErrorCode::Success);
    ASSERT_NE(session, nullptr);
    // Model a parser holding a partial stop string: finishing would release it.
    ASSERT_TRUE(session->feed("held").empty());
    std::vector<ChatDelta> deltas;
    std::shared_ptr<LlamaGeneration> generation;
    ASSERT_EQ(provider.prepareGeneration(*engine, request, model, tokens, std::nullopt, session.get(),
        result, [&deltas](const ChatDelta &delta) { deltas.push_back(delta); }, nullptr, nullptr, generation),
        ErrorCode::Success);
    generation->complete(ErrorCode::Success);
    EXPECT_TRUE(deltas.empty());
    EXPECT_TRUE(session->result().content.empty());
    EXPECT_EQ(generation->finishReason(), "length");
    EXPECT_EQ(generation->completionTokens(), 0);
}

TEST(LlamaOutputLimitHttpTest, RejectsInvalidLimitsBeforeSseHeadersAndCloudDispatch)
{
    ModelRuntime::reset();
    ArbiterAI &ai=ArbiterAI::instance();
    struct ProviderRestore {
        ArbiterAI &ai;
        std::unique_ptr<BaseProvider> previous;
        ~ProviderRestore()
        {
            if(previous)
                ai.providers["openai"]=std::move(previous);
            else
                ai.providers.erase("openai");
        }
    } restore{ai, std::move(ai.providers["openai"])};
    ASSERT_EQ(ai.initialize({test::emptyLocalConfig()}), ErrorCode::Success);
    ModelInfo model;
    model.model="owned-cloud-output-limits";
    model.provider="openai";
    ModelManager::instance().addModel(model);
    std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
    test::CompletionTestProvider *provider=owned.get();
    ai.providers["openai"]=std::move(owned);
    struct HttpHarness {
        server::RequestLimitsServer server;
        std::thread thread;
        ~HttpHarness()
        {
            server.stop();
            if(thread.joinable())
                thread.join();
            InferenceScheduler::instance().shutdown();
        }
    } harness;
    server::registerRoutes(harness.server);
    const int port=harness.server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    harness.thread=std::thread([&harness]() { harness.server.listen_after_bind(); });
    harness.server.wait_until_ready();
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(5);
    for(const std::string field:{"max_tokens", "max_completion_tokens"})
    {
        for(int limit:{0, -1})
        {
            for(bool stream:{false, true})
            {
                SCOPED_TRACE(field+"="+std::to_string(limit)+" stream="+std::to_string(stream));
                nlohmann::json body={{"model", model.model}, {field, limit}, {"stream", stream},
                    {"messages", {{{"role", "user"}, {"content", "Hello"}}}}};
                const httplib::Result response=client.Post("/v1/chat/completions", body.dump(), "application/json");
                ASSERT_TRUE(response)<<response.error();
                EXPECT_EQ(response->status, 400)<<response->body;
                EXPECT_EQ(response->get_header_value("Content-Type"), "application/json");
            }
        }
    }
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
}

class LlamaThinkingControlHttpTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        InferenceScheduler::instance().shutdown();
        ModelRuntime::reset();
        ArbiterAI &ai=ArbiterAI::instance();
        previousProvider=std::move(ai.providers["openai"]);
        ASSERT_EQ(ai.initialize({test::emptyLocalConfig()}), ErrorCode::Success);
        ModelInfo model;
        model.model=modelName;
        model.provider="openai";
        ModelManager::instance().addModel(model);
        std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
        provider=owned.get();
        ai.providers["openai"]=std::move(owned);
        server::registerRoutes(httpServer);
        port=httpServer.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        httpThread=std::thread([this]() { httpServer.listen_after_bind(); });
        httpServer.wait_until_ready();
    }

    void TearDown() override
    {
        httpServer.stop();
        if(httpThread.joinable())
            httpThread.join();
        InferenceScheduler::instance().shutdown();
        ModelRuntime::reset();
        ArbiterAI &ai=ArbiterAI::instance();
        if(previousProvider)
            ai.providers["openai"]=std::move(previousProvider);
        else
            ai.providers.erase("openai");
    }

    nlohmann::json request(bool streaming) const
    {
        return {{"model", modelName}, {"stream", streaming},
            {"messages", {{{"role", "user"}, {"content", "What is 17 * 23?"}}}}};
    }

    void expectInvalid(const nlohmann::json &body, const std::string &param)
    {
        httplib::Client client("127.0.0.1", port);
        client.set_read_timeout(5);
        const httplib::Result response=client.Post("/v1/chat/completions", body.dump(), "application/json");
        ASSERT_TRUE(response)<<response.error();
        EXPECT_EQ(response->status, 400)<<response->body;
        EXPECT_EQ(response->get_header_value("Content-Type"), "application/json");
        const nlohmann::json parsed=nlohmann::json::parse(response->body, nullptr, false);
        ASSERT_TRUE(parsed.is_object()&&parsed.contains("error"))<<response->body;
        const nlohmann::json &error=parsed.at("error");
        EXPECT_EQ(error.value("type", ""), "invalid_request_error");
        EXPECT_EQ(error.at("param"), nlohmann::json(param));
        EXPECT_FALSE(error.value("message", "").empty());
    }

    const std::string modelName="owned-cloud-thinking-control";
    server::RequestLimitsServer httpServer;
    std::thread httpThread;
    int port=0;
    test::CompletionTestProvider *provider=nullptr;
    std::unique_ptr<BaseProvider> previousProvider;
};

TEST_F(LlamaThinkingControlHttpTest, RejectsMalformedContainerBeforeDispatchAndSse)
{
    for(const nlohmann::json &value:std::vector<nlohmann::json>{
        nullptr, false, 1, 1.5, "false", nlohmann::json::array()})
    {
        for(bool streaming:{false, true})
        {
            SCOPED_TRACE("chat_template_kwargs="+value.dump()+" stream="+std::to_string(streaming));
            nlohmann::json body=request(streaming);
            body["chat_template_kwargs"]=value;
            expectInvalid(body, "chat_template_kwargs");
        }
    }
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
}

TEST_F(LlamaThinkingControlHttpTest, RejectsNonBooleanMemberBeforeDispatchAndSse)
{
    for(const nlohmann::json &value:std::vector<nlohmann::json>{
        nullptr, 0, 1, 1.5, "false", nlohmann::json::array(), nlohmann::json::object()})
    {
        for(bool streaming:{false, true})
        {
            SCOPED_TRACE("enable_thinking="+value.dump()+" stream="+std::to_string(streaming));
            nlohmann::json body=request(streaming);
            body["chat_template_kwargs"]={{"enable_thinking", value}};
            expectInvalid(body, "chat_template_kwargs.enable_thinking");
        }
    }
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
}

TEST_F(LlamaThinkingControlHttpTest, RejectsMalformedOverrideBeforeRequestedVariantLoad)
{
    for(bool streaming:{false, true})
    {
        for(bool invalidContainer:{false, true})
        {
            SCOPED_TRACE("stream="+std::to_string(streaming)+" container="+std::to_string(invalidContainer));
            ModelRuntime::reset();
            ASSERT_FALSE(ModelRuntime::instance().getModelState(modelName).has_value());
            nlohmann::json body=request(streaming);
            body["model"]=modelName+":Q8_0";
            body["chat_template_kwargs"]=invalidContainer
                ?nlohmann::json("invalid"):nlohmann::json{{"enable_thinking", "false"}};
            expectInvalid(body, invalidContainer?"chat_template_kwargs":"chat_template_kwargs.enable_thinking");
            EXPECT_FALSE(ModelRuntime::instance().getModelState(modelName).has_value())
                <<"invalid thinking input must be rejected before the observable cloud variant load";
        }
    }
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
}

TEST_F(LlamaThinkingControlHttpTest, RejectsExplicitOverridesForUnsupportedProvider)
{
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(5);
    for(const nlohmann::json &kwargs:std::vector<nlohmann::json>{
        nullptr, nlohmann::json::object(), {{"unrelated_keyword", true}}})
    {
        for(bool streaming:{false, true})
        {
            SCOPED_TRACE("omitted override kwargs="+kwargs.dump()+" stream="+std::to_string(streaming));
            nlohmann::json body=request(streaming);
            if(!kwargs.is_null())
                body["chat_template_kwargs"]=kwargs;
            const httplib::Result response=client.Post("/v1/chat/completions", body.dump(), "application/json");
            ASSERT_TRUE(response)<<response.error();
            EXPECT_EQ(response->status, 200)<<response->body;
        }
    }
    EXPECT_EQ(provider->completionCalls, 3);
    EXPECT_EQ(provider->streamCalls, 3);
    provider->completionCalls=0;
    provider->streamCalls=0;
    for(bool enabled:{false, true})
    {
        for(bool streaming:{false, true})
        {
            SCOPED_TRACE("enable_thinking="+std::to_string(enabled)+" stream="+std::to_string(streaming));
            nlohmann::json body=request(streaming);
            body["chat_template_kwargs"]={{"enable_thinking", enabled}};
            expectInvalid(body, "chat_template_kwargs.enable_thinking");
        }
    }
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
}

TEST_F(LlamaThinkingControlHttpTest, RejectsUnsupportedModesBeforeVariantLoad)
{
    for(const std::string &format:{"cloud", "harmony", "think_tags"})
    {
        ModelInfo model=ModelManager::instance().getModelInfo(modelName).value();
        model.provider=format=="cloud"?"openai":"llama";
        model.apiFormat=format=="cloud"?"":format;
        ASSERT_TRUE(ModelManager::instance().removeModel(modelName));
        ModelManager::instance().addModel(model);
        for(bool enabled:{false, true})
        {
            for(bool streaming:{false, true})
            {
                SCOPED_TRACE(format+" enabled="+std::to_string(enabled)+" stream="+std::to_string(streaming));
                ModelRuntime::reset();
                nlohmann::json body=request(streaming);
                body["model"]=modelName+":Q8_0";
                body["chat_template_kwargs"]={{"enable_thinking", enabled}};
                expectInvalid(body, "chat_template_kwargs.enable_thinking");
                EXPECT_FALSE(ModelRuntime::instance().getModelState(modelName).has_value());
            }
        }
    }
    EXPECT_EQ(provider->completionCalls, 0);
    EXPECT_EQ(provider->streamCalls, 0);
}

class LlamaWarmIntegrationTest : public LlamaProviderTest {
protected:
    void TearDown() override
    {
        InferenceScheduler::instance().shutdown();
        LlamaProviderTest::TearDown();
    }

    static CompletionRequest warmRequest()
    {
        CompletionRequest request;
        request.model=MODEL_NAME;
        request.max_tokens=0;
        request.cache_prompt=false;
        request.temperature=0;
        request.ignore_eos=true;
        request.messages={{"system", "Remember the orchard inventory."},
            {"user", "There are seven apple trees and three pear trees."}};
        return request;
    }

    static void expectIdlePrompt(const std::shared_ptr<SlotEngine> &engine,
        const std::vector<int32_t> &tokens)
    {
        ASSERT_NE(engine, nullptr);
        EXPECT_EQ(engine->kvRecord(0), tokens);
        const std::chrono::steady_clock::time_point until=std::chrono::steady_clock::now()+std::chrono::seconds(1);
        while(engine->slotStatus().front().state!="idle" && std::chrono::steady_clock::now()<until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const std::vector<SlotStatus> slots=engine->slotStatus();
        ASSERT_EQ(slots.size(), 1u);
        EXPECT_EQ(slots.front().state, "idle");
        EXPECT_EQ(slots.front().jobId, 0u);
        EXPECT_EQ(slots.front().tokens, tokens.size());
    }
};

TEST_F(LlamaWarmIntegrationTest, ScheduledWarmClosesEmptyChannelAfterRetainingPrompt)
{
    ASSERT_EQ(ArbiterAI::instance().loadModel(MODEL_NAME, "Q4_K_M", 512), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    scheduler.initialize({});
    for(bool streaming:{false, true})
    {
        SCOPED_TRACE(streaming);
        CompletionRequest request=warmRequest();
        request.ignore_eos=false;
        request.tool_choice="required";
        request.tools=std::vector<ToolDefinition>{{"inventory", "Look up the orchard inventory", {},
            {{"type", "object"}, {"properties", nlohmann::json::object()}}}};
        const std::shared_ptr<InferenceJob> job=scheduler.submit(request, streaming);
        {
            std::unique_lock<std::mutex> lock(job->completionMutex);
            ASSERT_TRUE(job->completionCv.wait_for(lock, std::chrono::seconds(30),
                [&job]() { return job->complete.load(); }));
        }
        ASSERT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
        EXPECT_EQ(job->stage, InferenceStage::Complete);
        EXPECT_FALSE(job->formattedPrompt.empty());
        EXPECT_NE(job->formattedPrompt.find("inventory"), std::string::npos);
        EXPECT_NE(job->formattedPrompt.find("seven apple"), std::string::npos);
        EXPECT_GT(job->promptTokens, 0);
        EXPECT_EQ(job->promptTokens, job->tokens.size());
        EXPECT_EQ(job->cachedPromptTokens, 0);
        EXPECT_EQ(job->completionTokens, 0);
        EXPECT_EQ(job->draftTokens, 0);
        EXPECT_EQ(job->draftAcceptedTokens, 0);
        EXPECT_TRUE(job->resultText.empty());
        EXPECT_TRUE(job->reply.content.empty());
        EXPECT_TRUE(job->reply.reasoningContent.empty());
        EXPECT_TRUE(job->reply.toolCalls.empty());
        EXPECT_EQ(job->finishReason, "length");
        expectIdlePrompt(engine, job->tokens);
        if(streaming)
        {
            ASSERT_NE(job->channel, nullptr);
            ChatDelta delta;
            EXPECT_FALSE(job->channel->pop(delta, std::chrono::milliseconds(100)));
            EXPECT_TRUE(delta.empty());
            EXPECT_TRUE(job->channel->isDone());
            EXPECT_EQ(job->channel->getResult(), ErrorCode::Success);
            int prompt=-1, completion=-1;
            std::string finish;
            nlohmann::json timings;
            EXPECT_EQ(server::readLocalChatCompletionStreamResult(*job, prompt, completion, finish, timings),
                ErrorCode::Success);
            EXPECT_EQ(prompt, job->promptTokens);
            EXPECT_EQ(completion, 0);
            EXPECT_EQ(finish, "length");
            EXPECT_EQ(timings.at("prompt_n"), prompt);
            EXPECT_EQ(timings.at("cache_n"), 0);
            EXPECT_EQ(timings.at("predicted_n"), 0);
        }
        std::cout<<"scheduled warm streaming="<<streaming<<" prompt="<<job->promptTokens
            <<" cached="<<job->cachedPromptTokens<<" generated="<<job->completionTokens
            <<" retained="<<engine->kvRecord(0).size()<<std::endl;
    }
}

TEST_F(LlamaWarmIntegrationTest, HttpWarmProtocolAndTokenLimitPrecedence)
{
    nlohmann::json model=ModelManager::modelInfoToJson(ModelManager::instance().getModelInfo(MODEL_NAME).value());
    model["max_output_tokens"]=2;
    std::string modelError;
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(model, modelError))<<modelError;
    ASSERT_EQ(ArbiterAI::instance().loadModel(MODEL_NAME, "Q4_K_M", 512), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    CompletionRequest request=warmRequest();
    Llama provider;
    std::vector<int32_t> tokens;
    std::string formatted;
    ASSERT_EQ(provider.tokenizePrompt(engine->model(), request,
        ModelManager::instance().getModelInfo(MODEL_NAME).value(), std::nullopt, tokens, formatted),
        ErrorCode::Success);
    ASSERT_FALSE(tokens.empty());
    EXPECT_TRUE(engine->kvRecord(0).empty());
    InferenceScheduler::instance().initialize({});
    struct HttpHarness {
        server::RequestLimitsServer server;
        std::thread thread;
        ~HttpHarness()
        {
            server.stop();
            if(thread.joinable())
                thread.join();
        }
    } harness;
    server::registerRoutes(harness.server);
    const int port=harness.server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    harness.thread=std::thread([&harness]() { harness.server.listen_after_bind(); });
    harness.server.wait_until_ready();
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(30);
    const nlohmann::json base={{"model", MODEL_NAME}, {"cache_prompt", false},
        {"temperature", 0}, {"ignore_eos", true},
        {"messages", {{{"role", "system"}, {"content", request.messages[0].content}},
            {{"role", "user"}, {"content", request.messages[1].content}}}}};
    const auto expectUsage=[&tokens](const nlohmann::json &usage)
    {
        EXPECT_EQ(usage.at("prompt_tokens"), tokens.size());
        EXPECT_EQ(usage.at("completion_tokens"), 0);
        EXPECT_EQ(usage.at("total_tokens"), tokens.size());
        EXPECT_EQ(usage.at("prompt_tokens_details").at("cached_tokens"), 0);
    };
    const auto expectTimings=[&tokens](const nlohmann::json &timings)
    {
        EXPECT_EQ(timings.at("cache_n"), 0);
        EXPECT_EQ(timings.at("prompt_n"), tokens.size());
        EXPECT_EQ(timings.at("predicted_n"), 0);
        EXPECT_FALSE(timings.contains("draft_n"));
    };
    // Include a conflicting alias: the established max_tokens precedence wins.
    const std::vector<nlohmann::json> limits={{{"max_tokens", 0}},
        {{"max_completion_tokens", 0}}, {{"max_tokens", 0}, {"max_completion_tokens", -1}}};
    for(const nlohmann::json &limit:limits)
    {
        for(bool stream:{false, true})
        {
            for(bool includeUsage:{false, true})
            {
                if(!stream && includeUsage)
                    continue;
                SCOPED_TRACE(limit.dump()+" stream="+std::to_string(stream)
                    +" include_usage="+std::to_string(includeUsage));
                nlohmann::json body=base;
                body.update(limit);
                body["stream"]=stream;
                body["stream_options"]={{"include_usage", includeUsage}};
                const httplib::Result response=client.Post("/v1/chat/completions", body.dump(), "application/json");
                ASSERT_TRUE(response)<<response.error();
                ASSERT_EQ(response->status, 200)<<response->body;
                if(!stream)
                {
                    EXPECT_EQ(response->get_header_value("Content-Type"), "application/json");
                    const nlohmann::json reply=nlohmann::json::parse(response->body);
                    EXPECT_EQ(reply.at("object"), "chat.completion");
                    EXPECT_EQ(reply.at("model"), MODEL_NAME);
                    EXPECT_FALSE(reply.at("id").get<std::string>().empty());
                    EXPECT_TRUE(reply.at("created").is_number());
                    ASSERT_EQ(reply.at("choices").size(), 1u);
                    const nlohmann::json &choice=reply.at("choices").front();
                    EXPECT_EQ(choice.at("finish_reason"), "length");
                    EXPECT_EQ(choice.at("message").at("role"), "assistant");
                    EXPECT_EQ(choice.at("message").at("content"), "");
                    EXPECT_FALSE(choice.at("message").contains("reasoning_content"));
                    EXPECT_TRUE(choice.at("message").at("tool_calls").is_null());
                    expectUsage(reply.at("usage"));
                    expectTimings(reply.at("timings"));
                }
                else
                {
                    EXPECT_EQ(response->get_header_value("Content-Type"), "text/event-stream");
                    std::istringstream lines(response->body);
                    std::string line, id;
                    int roles=0, finishes=0, usages=0, done=0, chunks=0;
                    while(std::getline(lines, line))
                    {
                        if(line.rfind("data: ", 0)!=0)
                            continue;
                        EXPECT_EQ(done, 0)<<"data after [DONE]";
                        const std::string data=line.substr(6);
                        if(data=="[DONE]")
                        {
                            ++done;
                            continue;
                        }
                        const nlohmann::json chunk=nlohmann::json::parse(data);
                        ++chunks;
                        EXPECT_EQ(chunk.at("object"), "chat.completion.chunk");
                        EXPECT_EQ(chunk.at("model"), MODEL_NAME);
                        EXPECT_TRUE(chunk.at("created").is_number());
                        if(id.empty())
                            id=chunk.at("id").get<std::string>();
                        EXPECT_EQ(chunk.at("id"), id);
                        EXPECT_FALSE(id.empty());
                        if(chunk.contains("usage"))
                        {
                            ++usages;
                            EXPECT_TRUE(chunk.at("choices").empty());
                            expectUsage(chunk.at("usage"));
                            continue;
                        }
                        ASSERT_EQ(chunk.at("choices").size(), 1u);
                        const nlohmann::json &choice=chunk.at("choices").front();
                        const nlohmann::json &delta=choice.at("delta");
                        EXPECT_FALSE(delta.contains("content"));
                        EXPECT_FALSE(delta.contains("reasoning_content"));
                        EXPECT_FALSE(delta.contains("tool_calls"));
                        if(delta.contains("role"))
                        {
                            ++roles;
                            EXPECT_EQ(delta.at("role"), "assistant");
                            EXPECT_TRUE(choice.at("finish_reason").is_null());
                        }
                        if(!choice.at("finish_reason").is_null())
                        {
                            ++finishes;
                            EXPECT_EQ(choice.at("finish_reason"), "length");
                            EXPECT_TRUE(delta.empty());
                            expectTimings(chunk.at("timings"));
                        }
                    }
                    EXPECT_EQ(roles, 1);
                    EXPECT_EQ(finishes, 1);
                    EXPECT_EQ(usages, includeUsage?1:0);
                    EXPECT_EQ(chunks, includeUsage?3:2);
                    EXPECT_EQ(done, 1);
                }
                expectIdlePrompt(engine, tokens);
                std::cout<<"HTTP warm "<<limit.dump()<<" streaming="<<stream
                    <<" include_usage="<<includeUsage<<" expected_prompt="<<tokens.size()
                    <<" expected_cached=0 expected_generated=0 retained="<<engine->kvRecord(0).size()<<std::endl;
            }
        }
    }

    for(bool stream:{false, true})
    {
        for(const std::string field:{"max_tokens", "max_completion_tokens"})
        {
            nlohmann::json body=base;
            body[field]=-1;
            if(field=="max_tokens")
                body["max_completion_tokens"]=0;
            body["stream"]=stream;
            const httplib::Result response=client.Post("/v1/chat/completions", body.dump(), "application/json");
            ASSERT_TRUE(response)<<response.error();
            EXPECT_EQ(response->status, 400)<<response->body;
            EXPECT_EQ(response->get_header_value("Content-Type"), "application/json");
            const nlohmann::json error=nlohmann::json::parse(response->body).at("error");
            EXPECT_EQ(error.at("param"), field);
            EXPECT_EQ(error.at("type"), "invalid_request_error");
            EXPECT_NE(error.at("message").get<std::string>().find("nonnegative"), std::string::npos);
            expectIdlePrompt(engine, tokens);
        }
    }
    // A positive selected limit and an omitted limit still sample normally.
    for(const nlohmann::json &limit:std::vector<nlohmann::json>{
        {{"max_tokens", 1}, {"max_completion_tokens", -1}}, {{"max_completion_tokens", 1}},
        nlohmann::json::object()})
    {
        nlohmann::json body=base;
        body.update(limit);
        body["temperature"]=0;
        body["ignore_eos"]=true;
        const httplib::Result response=client.Post("/v1/chat/completions", body.dump(), "application/json");
        ASSERT_TRUE(response)<<response.error();
        ASSERT_EQ(response->status, 200)<<response->body;
        const nlohmann::json reply=nlohmann::json::parse(response->body);
        ASSERT_TRUE(reply.contains("usage"))<<reply.dump();
        EXPECT_GT(reply.at("usage").at("completion_tokens").get<int>(), 0);
        EXPECT_EQ(reply.at("usage").at("completion_tokens"), limit.empty()?2:1);
        EXPECT_FALSE(reply.at("choices").front().at("message").at("content").get<std::string>().empty());
    }
}

TEST_F(LlamaProviderTest, BasicCompletion)
{
    ChatConfig config;
    config.model=MODEL_NAME;
    config.maxTokens=64;

    std::shared_ptr<ChatClient> client=ArbiterAI::instance().createChatClient(config);
    ASSERT_NE(client, nullptr);

    CompletionRequest request;
    request.model=MODEL_NAME;
    request.max_tokens=64;
    request.messages={{"user", "What is 2+2? Answer with just the number."}};

    CompletionResponse response;
    ErrorCode result=client->completion(request, response);

    EXPECT_EQ(result, ErrorCode::Success);
    EXPECT_FALSE(response.text.empty());
    EXPECT_EQ(response.provider, "llama");
    EXPECT_EQ(response.model, MODEL_NAME);
}

TEST_F(LlamaProviderTest, StreamingCompletion)
{
    ChatConfig config;
    config.model=MODEL_NAME;
    config.maxTokens=64;

    std::shared_ptr<ChatClient> client=ArbiterAI::instance().createChatClient(config);
    ASSERT_NE(client, nullptr);

    CompletionRequest request;
    request.model=MODEL_NAME;
    request.max_tokens=64;
    request.messages={{"user", "Say hello in one sentence."}};

    std::string accumulated;
    int chunkCount=0;

    auto callback=[&](const std::string &chunk, bool done)
    {
        if(!done)
        {
            accumulated+=chunk;
            chunkCount++;
        }
    };

    ErrorCode result=client->streamingCompletion(request, callback);

    EXPECT_EQ(result, ErrorCode::Success);
    EXPECT_FALSE(accumulated.empty());
    EXPECT_GT(chunkCount, 0);
}

TEST_F(LlamaProviderTest, TokenUsageReported)
{
    ChatConfig config;
    config.model=MODEL_NAME;
    config.maxTokens=32;

    std::shared_ptr<ChatClient> client=ArbiterAI::instance().createChatClient(config);
    ASSERT_NE(client, nullptr);

    CompletionRequest request;
    request.model=MODEL_NAME;
    request.max_tokens=32;
    request.messages={{"user", "Hi"}};

    CompletionResponse response;
    ErrorCode result=client->completion(request, response);

    EXPECT_EQ(result, ErrorCode::Success);
    EXPECT_GT(response.usage.prompt_tokens, 0);
    EXPECT_GT(response.usage.completion_tokens, 0);
    EXPECT_GT(response.usage.total_tokens, 0);
}

TEST_F(LlamaProviderTest, ModelRuntimeTracksState)
{
    // Load the model via ModelRuntime
    ErrorCode loadResult=ModelRuntime::instance().loadModel(MODEL_NAME, "Q4_K_M", 4096);
    EXPECT_EQ(loadResult, ErrorCode::Success);

    std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(MODEL_NAME);
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
    EXPECT_EQ(state->variant, "Q4_K_M");
    EXPECT_NE(state->llamaModel, nullptr);
    EXPECT_NE(ModelRuntime::instance().getSlotEngine(MODEL_NAME), nullptr);

    // Unload
    ErrorCode unloadResult=ModelRuntime::instance().unloadModel(MODEL_NAME);
    EXPECT_EQ(unloadResult, ErrorCode::Success);

    state=ModelRuntime::instance().getModelState(MODEL_NAME);
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Unloaded);
    EXPECT_EQ(state->llamaModel, nullptr);
    EXPECT_EQ(ModelRuntime::instance().getSlotEngine(MODEL_NAME), nullptr);
}

TEST_F(LlamaProviderTest, TelemetryRecorded)
{
    ChatConfig config;
    config.model=MODEL_NAME;
    config.maxTokens=16;

    std::shared_ptr<ChatClient> client=ArbiterAI::instance().createChatClient(config);
    ASSERT_NE(client, nullptr);

    CompletionRequest request;
    request.model=MODEL_NAME;
    request.max_tokens=16;
    request.messages={{"user", "Hello"}};

    CompletionResponse response;
    client->completion(request, response);

    std::vector<InferenceStats> history=TelemetryCollector::instance().getHistory(std::chrono::minutes(1));
    EXPECT_GE(history.size(), 1);
    if(!history.empty())
    {
        EXPECT_EQ(history.back().model, MODEL_NAME);
        EXPECT_GT(history.back().completionTokens, 0);
        EXPECT_GT(history.back().tokensPerSecond, 0.0);
    }
}

TEST_F(LlamaProviderTest, SystemPromptApplied)
{
    ChatConfig config;
    config.model=MODEL_NAME;
    config.maxTokens=64;
    config.systemPrompt="You are a calculator. Only output numbers.";

    std::shared_ptr<ChatClient> client=ArbiterAI::instance().createChatClient(config);
    ASSERT_NE(client, nullptr);

    CompletionRequest request;
    request.model=MODEL_NAME;
    request.max_tokens=64;
    request.messages={
        {"system", "You are a calculator. Only output numbers."},
        {"user", "What is 5+3?"}
    };

    CompletionResponse response;
    ErrorCode result=client->completion(request, response);

    EXPECT_EQ(result, ErrorCode::Success);
    EXPECT_FALSE(response.text.empty());
}

TEST_F(LlamaProviderTest, ModelSwitching)
{
    std::filesystem::path smallFile=modelFileFromEnv("THINK_MODEL_PATH");
    if(smallFile.empty())
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";

    // Create a client with the first model
    ChatConfig config;
    config.model=MODEL_NAME;
    config.maxTokens=32;

    std::shared_ptr<ChatClient> client=ArbiterAI::instance().createChatClient(config);
    ASSERT_NE(client, nullptr);
    EXPECT_EQ(client->getModel(), MODEL_NAME);

    // Run a prompt on the first model
    CompletionRequest request1;
    request1.model=MODEL_NAME;
    request1.max_tokens=32;
    request1.messages={{"user", "What is 2+2? Answer with just the number."}};

    CompletionResponse response1;
    ErrorCode result1=client->completion(request1, response1);

    EXPECT_EQ(result1, ErrorCode::Success);
    EXPECT_FALSE(response1.text.empty());
    EXPECT_EQ(response1.provider, "llama");
    EXPECT_EQ(response1.model, MODEL_NAME);

    // Switch to the second model; registered only now because it points the
    // models dir at its own directory.
    ASSERT_TRUE(registerModelFile(smallFile, SMALL_MODEL_NAME, "Q8_0"));
    ErrorCode switchResult=client->switchModel(SMALL_MODEL_NAME);
    EXPECT_EQ(switchResult, ErrorCode::Success);
    EXPECT_EQ(client->getModel(), SMALL_MODEL_NAME);

    // Run a prompt on the second model
    CompletionRequest request2;
    request2.model=SMALL_MODEL_NAME;
    request2.max_tokens=32;
    request2.messages={{"user", "What is 3+5? Answer with just the number."}};

    CompletionResponse response2;
    ErrorCode result2=client->completion(request2, response2);

    // Qwen3 may still be thinking at 32 tokens: its reply is then all reasoning
    EXPECT_EQ(result2, ErrorCode::Success);
    EXPECT_FALSE(response2.text.empty()&&response2.reasoningContent.empty());
    EXPECT_EQ(response2.provider, "llama");
    EXPECT_EQ(response2.model, SMALL_MODEL_NAME);

    // Verify both models produced different responses from different models
    EXPECT_NE(response1.model, response2.model);
}

// ─── Config injection tests ──────────────────────────────────────────────

static const std::string INJECTED_MODEL_NAME="injected-qwen-test";

/// The server log lines (ours and llama.cpp's, which are forwarded as
/// "[llama] ...") while it lives.
class LogCapture {
public:
    LogCapture():m_sink(std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(20000))
    {
        m_sink->set_pattern("%v");
        spdlog::default_logger()->sinks().push_back(m_sink);
    }
    ~LogCapture()
    {
        std::vector<spdlog::sink_ptr> &sinks=spdlog::default_logger()->sinks();
        sinks.erase(std::remove(sinks.begin(), sinks.end(), m_sink), sinks.end());
    }
    std::string text() const
    {
        std::string all;
        for(const std::string &line:m_sink->last_formatted())
            all+=line;
        return all;
    }
    /// how many times \p needle occurs
    size_t count(const std::string &needle) const
    {
        const std::string all=text();
        size_t found=0;
        for(size_t at=all.find(needle); at!=std::string::npos; at=all.find(needle, at+1))
            ++found;
        return found;
    }

private:
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> m_sink;
};

class LlamaLoadOptionsTest : public LlamaProviderTest {};

TEST_F(LlamaLoadOptionsTest, UnpinnedCompletionAndSchedulerReplayNonBestVariantAndOptions)
{
    ModelRuntime &rt=ModelRuntime::instance();
    const std::filesystem::path file=modelFileFromEnv("NOTHINK_MODEL_PATH");
    const std::string name="load-replay-completion";
    nlohmann::json variants=nlohmann::json::array();
    // Aliases share real weights to expose a wrong variant without another
    // download. The preferred variant has the higher fit ranking and comes
    // first even on hosts where neither fits on a GPU.
    for(const std::string &quant:{"Q8_0", "Q4_K_M"})
        variants.push_back({{"quantization", quant},
            {"file_size_mb", static_cast<int>(std::filesystem::file_size(file)/(1024*1024))},
            {"recommended_vram_mb", quant=="Q8_0"?2:1},
            {"download", {{"filename", file.filename().string()}, {"url", ""}}}});
    ASSERT_TRUE(registerModelFile(file, name, "Q4_K_M", {{"variants", variants}}));
    // Prove auto-selection would make a different choice with this fixture.
    ASSERT_EQ(rt.loadModel(name, "", 1024), ErrorCode::Success);
    ASSERT_EQ(rt.getModelState(name)->variant, "Q8_0");
    ASSERT_EQ(rt.unloadModel(name), ErrorCode::Success);
    RuntimeOptions options;
    options.kvCacheTypeK="q8_0";
    ASSERT_EQ(ArbiterAI::instance().loadModel(name, "Q4_K_M", 1024, &options), ErrorCode::Success);
    ASSERT_FALSE(rt.getModelState(name)->pinned);
    auto checkState=[&]()
    {
        std::optional<LoadedModel> state=rt.getModelState(name);
        ASSERT_TRUE(state.has_value());
        EXPECT_EQ(state->state, ModelState::Loaded);
        EXPECT_EQ(state->variant, "Q4_K_M");
        EXPECT_EQ(state->requestedContextSize, 1024);
        EXPECT_EQ(state->contextSize, 1024);
        EXPECT_EQ(state->activeOptions.kvCacheTypeK, "q8_0");
        ASSERT_NE(rt.getSlotEngine(name), nullptr);
        EXPECT_EQ(llama_n_ctx(rt.getSlotEngine(name)->context()), 1024u);
    };
    CompletionRequest request;
    request.model=name;
    request.max_tokens=8;
    request.messages={{"user", "What is 2+2?"}};
    ASSERT_EQ(rt.unloadModel(name), ErrorCode::Success);
    CompletionResponse response;
    LogCapture log;
    ASSERT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::Success);
    EXPECT_FALSE(response.text.empty());
    checkState();
    EXPECT_GT(log.count("K (q8_0)"), 0u);

    ASSERT_EQ(rt.unloadModel(name), ErrorCode::Success);
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    std::shared_ptr<void> stopScheduler(nullptr, [&scheduler](void *) { scheduler.shutdown(); });
    if(!scheduler.isRunning())
        scheduler.initialize({});
    std::shared_ptr<InferenceJob> job=scheduler.submit(request, false);
    {
        std::unique_lock<std::mutex> lock(job->completionMutex);
        ASSERT_TRUE(job->completionCv.wait_for(lock, std::chrono::minutes(5), [&job]() { return job->complete.load(); }));
    }
    EXPECT_EQ(job->result, ErrorCode::Success);
    EXPECT_GT(job->completionTokens.load(), 0);
    checkState();
}

TEST_F(LlamaLoadOptionsTest, EveryLoadOptionShowsInRuntimeOptionsAndTheLoadLog)
{
    RuntimeOptions options;
    options.nBatch=1024;
    options.nUbatch=256;
    options.nThreads=3;
    options.nThreadsBatch=5;
    options.loadMode="mmap";
    options.noKvOffload=true;
    options.splitMode="none";
    options.mainGpu=0;
    options.tensorSplit=std::vector<double>{1.0};
    options.flashAttn=true;
    options.kvCacheTypeK="q8_0";
    options.kvCacheTypeV="q8_0";

    LogCapture log;
    ASSERT_EQ(ModelRuntime::instance().loadModel(MODEL_NAME, "Q4_K_M", 4096, options), ErrorCode::Success);
    std::cout<<log.text()<<std::endl;

    std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(MODEL_NAME);
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(runtimeOptionsToJson(state->activeOptions), runtimeOptionsToJson(options));

    // our load line
    EXPECT_EQ(log.count("ngl=99, load_mode=mmap, lazy_mode=auto, split_mode=none, main_gpu=0, tensor_split=[1], tensor_overrides=[], n_ctx=4096, n_batch=1024, "
        "n_ubatch=256, n_threads=3, n_threads_batch=5, flash_attn=enabled, type_k=q8_0, type_v=q8_0, swa_full=true, kv_offload=false"), 1u);
    EXPECT_EQ(log.count("runtime_options="+runtimeOptionsToJson(options).dump()), 1u);
    // llama.cpp's own
    EXPECT_EQ(log.count("(load_mode = mmap)"), 1u);
    EXPECT_EQ(log.count("n_batch               = 1024"), 1u);
    EXPECT_EQ(log.count("n_ubatch              = 256"), 1u);
    EXPECT_EQ(log.count("flash_attn            = enabled"), 1u);
    EXPECT_EQ(log.count("K (q8_0)"), 1u);
    EXPECT_EQ(log.count("V (q8_0)"), 1u);
    EXPECT_EQ(log.count("llama_kv_cache:        CPU KV buffer size"), 1u);
}

TEST_F(LlamaLoadOptionsTest, PinnedUnloadAndLoadKeepFlashAttnAndKvTypes)
{
    RuntimeOptions options;
    options.flashAttn=true;
    options.kvCacheTypeK="q8_0";
    options.kvCacheTypeV="q8_0";
    options.nUbatch=256;

    LogCapture log;
    ASSERT_EQ(ModelRuntime::instance().loadModel(MODEL_NAME, "Q4_K_M", 4096, options), ErrorCode::Success);
    ASSERT_EQ(ModelRuntime::instance().pinModel(MODEL_NAME), ErrorCode::Success);
    ASSERT_EQ(ModelRuntime::instance().unloadModel(MODEL_NAME), ErrorCode::Success);
    ASSERT_EQ(ModelRuntime::instance().getModelState(MODEL_NAME)->state, ModelState::Ready);

    ASSERT_EQ(ModelRuntime::instance().loadModel(MODEL_NAME, "Q4_K_M", 4096), ErrorCode::Success);
    std::cout<<log.text()<<std::endl;
    std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(MODEL_NAME);
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
    EXPECT_EQ(runtimeOptionsToJson(state->activeOptions), runtimeOptionsToJson(options));

    // the first context and the recreated one alike
    EXPECT_EQ(log.count("Recreating the llama context of model '"+MODEL_NAME+"'"), 1u);
    EXPECT_EQ(log.count("flash_attn            = enabled"), 2u);
    EXPECT_EQ(log.count("n_ubatch              = 256"), 2u);
    EXPECT_EQ(log.count("K (q8_0)"), 2u);
    EXPECT_EQ(log.count("V (q8_0)"), 2u);
    EXPECT_EQ(log.count("flash_attn=enabled, type_k=q8_0, type_v=q8_0"), 2u);
    ModelRuntime::instance().unpinModel(MODEL_NAME);
}

// Each listed type loads, or, where the GPU cannot write it (f8_e4m3 on Vulkan,
// which llama.cpp would abort the process on), is refused; with the KV cache on
// the CPU it loads.
TEST_F(LlamaLoadOptionsTest, EveryKvCacheTypeLoadsOrIsRefused)
{
    const RuntimeOptionSpec *spec=findRuntimeOption("kv_cache_type_k");
    ASSERT_NE(spec, nullptr);
    int refused=0;
    for(const std::string &type:spec->validValues)
    {
        RuntimeOptions options;
        options.flashAttn=true;
        options.kvCacheTypeK=type;
        options.kvCacheTypeV=type;
        const bool gpuWrites=deviceWithoutKvCacheType(kvCacheType(type), nullptr).empty();

        LogCapture log;
        ErrorCode result=ModelRuntime::instance().loadModel(MODEL_NAME, "Q4_K_M", 2048, options);
        if(gpuWrites)
        {
            EXPECT_EQ(result, ErrorCode::Success)<<type;
            EXPECT_EQ(log.count("K ("+type+")"), 1u)<<type;
        }
        else
        {
            ++refused;
            EXPECT_EQ(result, ErrorCode::ModelLoadError)<<type;
            EXPECT_EQ(ModelRuntime::instance().getLastLoadError().reason, LoadFailureReason::UnsupportedOption)<<type;
            std::cout<<type<<": "<<ModelRuntime::instance().getLastLoadError().summary<<std::endl;

            options.noKvOffload=true;
            EXPECT_EQ(ModelRuntime::instance().loadModel(MODEL_NAME, "Q4_K_M", 2048, options), ErrorCode::Success)<<type;
            EXPECT_EQ(log.count("K ("+type+")"), 1u)<<type;
        }
        ModelRuntime::instance().unloadModel(MODEL_NAME);
    }
    std::cout<<refused<<" of "<<spec->validValues.size()<<" types refused on the GPU"<<std::endl;
}

/// The MiB of model weights llama.cpp put in GPU memory, from its
/// "<buffer> model buffer size = N MiB" lines: every buffer but the CPU's and
/// the host-pinned ones (e.g. Vulkan_Host), which are system RAM.
static double gpuModelMib(const std::string &log)
{
    static const std::regex bufferRe(R"(load_tensors:\s+(\S+) model buffer size\s*=\s*([\d.]+) MiB)");
    double total=0.0;
    for(std::sregex_iterator it(log.begin(), log.end(), bufferRe), end; it!=end; ++it)
    {
        const std::string buffer=(*it)[1].str();
        if(buffer.find("CPU")==std::string::npos&&buffer.find("_Host")==std::string::npos)
            total+=std::stod((*it)[2].str());
    }
    return total;
}

// stories15M_MOE (MOE_MODEL_PATH; ggml-org/stories15M_MOE, mm ref stories15m-moe):
// 6 layers of 4 experts, each with ffn_gate_exps, ffn_up_exps and ffn_down_exps.
class LlamaMoeOverrideTest : public ::testing::Test {
protected:
    static constexpr const char *Model="moe-test";

    void SetUp() override
    {
        ModelRuntime::reset();
        ArbiterAI::instance().initialize({test::emptyLocalConfig()});
        std::filesystem::path file=modelFileFromEnv("MOE_MODEL_PATH");
        if(file.empty())
            GTEST_SKIP()<<"MOE_MODEL_PATH not set or file missing";
        ASSERT_TRUE(registerModelFile(file, Model, "Q8_0"));
    }

    void TearDown() override
    {
        ModelRuntime::reset();
    }

    /// loads with \p options, \return the load's log; unloads after
    std::string load(const RuntimeOptions &options)
    {
        LogCapture log;
        EXPECT_EQ(ModelRuntime::instance().loadModel(Model, "Q8_0", 256, options), ErrorCode::Success);
        std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(Model);
        if(state.has_value())
            EXPECT_EQ(runtimeOptionsToJson(state->activeOptions), runtimeOptionsToJson(options));
        ModelRuntime::instance().unloadModel(Model);
        return log.text();
    }
};

TEST_F(LlamaMoeOverrideTest, CpuMoeMovesEveryExpertTensorOffTheGpu)
{
    const std::string baseline=load(RuntimeOptions());
    RuntimeOptions options;
    options.cpuMoe=true;
    const std::string moved=load(options);
    std::cout<<moved<<std::endl;

    EXPECT_EQ(baseline.find("tensors on overridden buffer types"), std::string::npos);
    EXPECT_NE(moved.find("Model 'moe-test': 18 tensors on overridden buffer types: "), std::string::npos);
    for(const char *tensor:{"blk.0.ffn_gate_exps.weight", "blk.5.ffn_up_exps.weight", "blk.5.ffn_down_exps.weight"})
        EXPECT_NE(moved.find(std::string(tensor)+" ("), std::string::npos)<<tensor;
    EXPECT_NE(moved.find("tensor_overrides=[\\.ffn_(up|down|gate|gate_up)_(ch|)exps=CPU]"), std::string::npos);
    // the fit check read where the weights go from the file
    EXPECT_NE(moved.find("Fit check of 'moe-test' variant 'Q8_0' with weights off the GPU (from the GGUF tensor table): needs "), std::string::npos);
    EXPECT_EQ(baseline.find("Fit check of 'moe-test'"), std::string::npos);

    std::cout<<"GPU model buffers: "<<gpuModelMib(baseline)<<" MiB without, "<<gpuModelMib(moved)<<" MiB with cpu_moe"<<std::endl;
    EXPECT_LT(gpuModelMib(moved), gpuModelMib(baseline)*0.6);
}

TEST_F(LlamaMoeOverrideTest, NCpuMoeMovesTheFirstLayersExperts)
{
    const std::string baseline=load(RuntimeOptions());
    RuntimeOptions options;
    options.nCpuMoe=2;
    const std::string moved=load(options);

    EXPECT_NE(moved.find("Model 'moe-test': 6 tensors on overridden buffer types: "), std::string::npos);
    EXPECT_NE(moved.find("blk.1.ffn_down_exps.weight ("), std::string::npos);
    EXPECT_EQ(moved.find("blk.2.ffn_down_exps.weight ("), std::string::npos);
    EXPECT_LT(gpuModelMib(moved), gpuModelMib(baseline));

    RuntimeOptions all;
    all.cpuMoe=true;
    EXPECT_GT(gpuModelMib(moved), gpuModelMib(load(all)));
}

TEST_F(LlamaMoeOverrideTest, OverrideTensorMovesTheMatchingTensors)
{
    RuntimeOptions options;
    options.overrideTensor="blk\\.0\\.attn_.*=CPU";
    const std::string moved=load(options);

    EXPECT_NE(moved.find("blk.0.attn_q.weight ("), std::string::npos);
    EXPECT_NE(moved.find("blk.0.attn_output.weight ("), std::string::npos);
    EXPECT_EQ(moved.find("blk.1.attn_q.weight ("), std::string::npos);
    EXPECT_EQ(moved.find("ffn_up_exps.weight ("), std::string::npos);
}

TEST_F(LlamaMoeOverrideTest, AnUnknownBufferTypeIsRefused)
{
    RuntimeOptions options;
    options.overrideTensor="blk\\.0\\..*=NoSuchBuffer0";
    EXPECT_EQ(ModelRuntime::instance().loadModel(Model, "Q8_0", 256, options), ErrorCode::ModelLoadError);
    LoadErrorDetail error=ModelRuntime::instance().getLastLoadError();
    EXPECT_EQ(error.reason, LoadFailureReason::UnsupportedOption);
    EXPECT_NE(error.summary.find("unknown buffer type 'NoSuchBuffer0'"), std::string::npos)<<error.summary;
}

// stories15M_MOE with its LoRA adapter moe_shakespeare15M.gguf (MOE_MODEL_PATH
// and MOE_LORA_PATH; mm ref stories15m-moe and stories15m-moe-shakespeare-lora).
// Both files are linked into one models dir, as a download puts them.
class LlamaLoraTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelRuntime::reset();
        ArbiterAI::instance().initialize({test::emptyLocalConfig()});
        m_modelFile=modelFileFromEnv("MOE_MODEL_PATH");
        m_loraFile=modelFileFromEnv("MOE_LORA_PATH");
        if(m_modelFile.empty()||m_loraFile.empty())
            GTEST_SKIP()<<"MOE_MODEL_PATH or MOE_LORA_PATH not set or file missing";
        m_dir=std::filesystem::temp_directory_path()/"arbiterai_lora_test";
        std::filesystem::remove_all(m_dir);
        std::filesystem::create_directories(m_dir);
        std::filesystem::create_symlink(std::filesystem::absolute(m_modelFile), m_dir/m_modelFile.filename());
        std::filesystem::create_symlink(std::filesystem::absolute(m_loraFile), m_dir/m_loraFile.filename());
    }

    void TearDown() override
    {
        ModelRuntime::reset();
        if(!m_dir.empty())
            std::filesystem::remove_all(m_dir);
    }

    /// Registers the model as \p name, with the adapter at \p scale unless it is unset.
    void registerModel(const std::string &name, std::optional<double> scale)
    {
        nlohmann::json extra=nlohmann::json::object();
        if(scale.has_value())
            extra["lora_adapters"]={{{"name", "shakespeare"}, {"scale", scale.value()},
                {"download", {{"url", ""}, {"filename", m_loraFile.filename().string()}}}}};
        ASSERT_TRUE(registerModelFile(m_dir/m_modelFile.filename(), name, "Q8_0", extra));
    }

    /// A greedy continuation of a story's start on \p model, at \p lora's scales when it is set.
    static CompletionRequest story(const std::string &model, std::optional<std::vector<LoraRequest>> lora=std::nullopt)
    {
        CompletionRequest request;
        request.model=model;
        request.max_tokens=48;
        request.temperature=0.0;
        request.messages={{"user", "Once upon a time"}};
        request.lora=std::move(lora);
        request.cache_prompt=false; // the tests compare replies word for word
        return request;
    }

    static std::string generate(const CompletionRequest &request)
    {
        CompletionResponse response;
        EXPECT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::Success);
        std::cout<<request.model<<(request.lora.has_value()?" (request lora "+nlohmann::json(request.lora.value()).dump()+")":"")
            <<": "<<response.text<<std::endl;
        return response.text;
    }

    /// \p model's story; unloads after.
    std::string complete(const std::string &model)
    {
        EXPECT_EQ(ModelRuntime::instance().loadModel(model, "Q8_0", 256), ErrorCode::Success);
        std::string text=generate(story(model));
        ModelRuntime::instance().unloadModel(model);
        return text;
    }

    /// The stories without the adapter and with it at scale 1, from a model of their own.
    void references(std::string &base, std::string &styled)
    {
        registerModel("lora-reference-0", 0.0);
        registerModel("lora-reference-1", 1.0);
        base=complete("lora-reference-0");
        styled=complete("lora-reference-1");
        ASSERT_FALSE(base.empty());
        ASSERT_NE(base, styled);
    }

    static std::vector<double> invalidScales()
    {
        const double limit=std::numeric_limits<float>::max();
        const double infinity=std::numeric_limits<double>::infinity();
        return {std::numeric_limits<double>::quiet_NaN(), infinity, -infinity, 1e300, -1e300,
            std::nextafter(limit, infinity), std::nextafter(-limit, -infinity)};
    }

    std::filesystem::path m_modelFile;
    std::filesystem::path m_loraFile;
    std::filesystem::path m_dir;
};

TEST_F(LlamaLoraTest, TheConfigScaleAppliesTheAdapter)
{
    registerModel("lora-none", std::nullopt);
    registerModel("lora-scale-0", 0.0);
    registerModel("lora-scale-1", 1.0);
    const std::string base=complete("lora-none");
    ASSERT_FALSE(base.empty());

    EXPECT_EQ(complete("lora-scale-0"), base);

    LogCapture log;
    const std::string styled=complete("lora-scale-1");
    EXPECT_FALSE(styled.empty());
    EXPECT_NE(styled, base);
    EXPECT_NE(log.text().find("Model 'lora-scale-1' LoRA adapters loaded: 'shakespeare' ("+(m_dir/m_loraFile.filename()).string()+", scale 1)"),
        std::string::npos)<<log.text();
}

TEST_F(LlamaLoraTest, InvalidHttpScalesReturn400AndPreserveLiveAndConfigDefaults)
{
    const std::string model="lora-http";
    registerModel(model, 0.5);
    ASSERT_EQ(ModelRuntime::instance().loadModel(model, "Q8_0", 256), ErrorCode::Success);
    const nlohmann::json previousConfig=ModelManager::modelInfoToJson(ModelManager::instance().getModelInfo(model).value());
    struct HttpHarness {
        server::RequestLimitsServer server;
        std::thread thread;
        ~HttpHarness()
        {
            server.stop();
            if(thread.joinable())
                thread.join();
            InferenceScheduler::instance().shutdown();
        }
    } harness;
    server::registerRoutes(harness.server);
    const int port=harness.server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    harness.thread=std::thread([&harness]() { harness.server.listen_after_bind(); });
    harness.server.wait_until_ready();
    httplib::Client client("127.0.0.1", port);
    client.set_connection_timeout(2);
    client.set_read_timeout(5);
    client.set_write_timeout(2);

    const auto expectRuntimeError=[](const httplib::Result &result)
    {
        ASSERT_TRUE(result)<<result.error();
        EXPECT_EQ(result->status, 400)<<result->body;
        const nlohmann::json body=nlohmann::json::parse(result->body);
        const std::string error=body["error"]["message"];
        EXPECT_NE(error.find("id 0"), std::string::npos)<<error;
        EXPECT_NE(error.find("1e+300"), std::string::npos)<<error;
        EXPECT_NE(error.find("finite"), std::string::npos)<<error;
        EXPECT_NE(error.find("float range"), std::string::npos)<<error;
    };
    expectRuntimeError(client.Post("/api/models/"+model+"/lora", R"([{"id":0,"scale":1e300}])", "application/json"));
    ASSERT_TRUE(ModelRuntime::instance().getLoraAdapters(model).has_value());
    ASSERT_EQ(ModelRuntime::instance().getLoraAdapters(model)->size(), 1u);
    EXPECT_FLOAT_EQ(ModelRuntime::instance().getLoraAdapters(model)->at(0).scale, 0.5f);

    nlohmann::json request={{"model", model}, {"stream", false}, {"max_tokens", 0},
        {"messages", {{{"role", "user"}, {"content", "Once upon a time"}}}},
        {"lora", {{{"id", 0}, {"scale", 1e300}}}}};
    InferenceScheduler::instance().initialize({});
    expectRuntimeError(client.Post("/v1/chat/completions", request.dump(), "application/json"));
    EXPECT_FLOAT_EQ(ModelRuntime::instance().getLoraAdapters(model)->at(0).scale, 0.5f);

    nlohmann::json invalidConfig=previousConfig;
    invalidConfig["lora_adapters"][0]["scale"]=-1e300;
    httplib::Result result=client.Put("/api/models/config", invalidConfig.dump(), "application/json");
    ASSERT_TRUE(result)<<result.error();
    EXPECT_EQ(result->status, 400)<<result->body;
    EXPECT_NE(result->body.find("schema"), std::string::npos)<<result->body;
    EXPECT_NE(result->body.find("scale"), std::string::npos)<<result->body;
    EXPECT_EQ(ModelManager::modelInfoToJson(ModelManager::instance().getModelInfo(model).value()), previousConfig);
    EXPECT_FLOAT_EQ(ModelRuntime::instance().getLoraAdapters(model)->at(0).scale, 0.5f);
}

TEST_F(LlamaLoraTest, TheRequestLoraFieldAppliesToThatRequestOnly)
{
    std::string base, styled;
    references(base, styled);

    registerModel("lora-request", 0.0);
    ASSERT_EQ(ModelRuntime::instance().loadModel("lora-request", "Q8_0", 256), ErrorCode::Success);
    EXPECT_EQ(generate(story("lora-request", std::vector<LoraRequest>{{0, 1.0}})), styled);
    // the next request without the field has the model's scale again
    EXPECT_EQ(generate(story("lora-request")), base);
    EXPECT_EQ(generate(story("lora-request", std::vector<LoraRequest>{{0, 0.0}})), base);
    ModelRuntime::instance().unloadModel("lora-request");

    // an adapter the field leaves out gets 0, as llama-server's
    registerModel("lora-request-1", 1.0);
    ASSERT_EQ(ModelRuntime::instance().loadModel("lora-request-1", "Q8_0", 256), ErrorCode::Success);
    EXPECT_EQ(generate(story("lora-request-1", std::vector<LoraRequest>{})), base);
    EXPECT_EQ(generate(story("lora-request-1")), styled);

    CompletionResponse response;
    EXPECT_EQ(ArbiterAI::instance().completion(story("lora-request-1", std::vector<LoraRequest>{{1, 1.0}}), response),
        ErrorCode::InvalidRequest);
}

TEST_F(LlamaLoraTest, LiveScalesChangeWithoutAReload)
{
    std::string base, styled;
    references(base, styled);

    registerModel("lora-live", 0.0);
    std::string error;
    EXPECT_EQ(ModelRuntime::instance().setLoraScales("lora-live", {{0, 1.0}}, error), ErrorCode::ModelNotLoaded);
    ASSERT_EQ(ModelRuntime::instance().loadModel("lora-live", "Q8_0", 256), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine("lora-live");
    EXPECT_EQ(generate(story("lora-live")), base);

    ASSERT_EQ(ModelRuntime::instance().setLoraScales("lora-live", {{0, 1.0}}, error), ErrorCode::Success)<<error;
    EXPECT_FLOAT_EQ(ModelRuntime::instance().getLoraAdapters("lora-live").value().at(0).scale, 1.0f);
    EXPECT_EQ(generate(story("lora-live")), styled);
    // a request's field still wins
    EXPECT_EQ(generate(story("lora-live", std::vector<LoraRequest>{{0, 0.0}})), base);

    ASSERT_EQ(ModelRuntime::instance().setLoraScales("lora-live", {}, error), ErrorCode::Success)<<error;
    EXPECT_EQ(generate(story("lora-live")), base);
    EXPECT_EQ(ModelRuntime::instance().getSlotEngine("lora-live"), engine);

    EXPECT_EQ(ModelRuntime::instance().setLoraScales("lora-live", {{3, 1.0}}, error), ErrorCode::InvalidRequest);
    EXPECT_NE(error.find("lora id 3"), std::string::npos)<<error;
}

TEST_F(LlamaLoraTest, InvalidRequestScalesAreRejectedBeforeSubmissionAndValidWorkContinues)
{
    registerModel("lora-invalid-request", 0.0);
    ModelRuntime &runtime=ModelRuntime::instance();
    ASSERT_EQ(runtime.loadModel("lora-invalid-request", "Q8_0", 256), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=runtime.getSlotEngine("lora-invalid-request");
    ASSERT_NE(engine, nullptr);
    const ModelInfo model=ModelManager::instance().getModelInfo("lora-invalid-request").value();
    Llama provider;
    const std::vector<int32_t> tokens={1};
    for(double value:invalidScales())
    {
        SCOPED_TRACE(fmt::format("scale {}", value));
        CompletionRequest request=story(model.model, std::vector<LoraRequest>{{0, value}});
        std::string result;
        std::shared_ptr<LlamaGeneration> generation;
        // Never submit the invalid job, even when testing the old resolver:
        // its NaN set can otherwise prevent the engine from making progress.
        ASSERT_EQ(provider.prepareGeneration(*engine, request, model, tokens, std::nullopt, nullptr,
            result, nullptr, nullptr, nullptr, generation), ErrorCode::InvalidRequest);
        EXPECT_EQ(generation, nullptr);
        EXPECT_NE(provider.lastErrorDetail().find("lora id 0"), std::string::npos)<<provider.lastErrorDetail();
        EXPECT_NE(provider.lastErrorDetail().find(fmt::format("{}", value)), std::string::npos)<<provider.lastErrorDetail();
        EXPECT_NE(provider.lastErrorDetail().find("finite"), std::string::npos)<<provider.lastErrorDetail();
        EXPECT_NE(provider.lastErrorDetail().find("float range"), std::string::npos)<<provider.lastErrorDetail();
        CompletionResponse response;
        EXPECT_EQ(provider.completion(request, model, response), ErrorCode::InvalidRequest);
        EXPECT_NE(provider.lastErrorDetail().find(fmt::format("{}", value)), std::string::npos)<<provider.lastErrorDetail();
    }
    EXPECT_FALSE(generate(story(model.model, std::vector<LoraRequest>{{0, 0.0}})).empty());
    EXPECT_EQ(runtime.getSlotEngine(model.model), engine);
}

TEST_F(LlamaLoraTest, InvalidLiveScalesLeaveAllDefaultsUnchangedAndValidWorkContinues)
{
    const std::string name="lora-invalid-live";
    nlohmann::json adapters=nlohmann::json::array();
    for(const std::string &adapter:{"first", "second"})
        adapters.push_back({{"name", adapter}, {"scale", adapter=="first"?0.5:0.0},
            {"download", {{"url", ""}, {"filename", m_loraFile.filename().string()}}}});
    ASSERT_TRUE(registerModelFile(m_dir/m_modelFile.filename(), name, "Q8_0", {{"lora_adapters", adapters}}));
    ModelRuntime &runtime=ModelRuntime::instance();
    ASSERT_EQ(runtime.loadModel(name, "Q8_0", 256), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=runtime.getSlotEngine(name);
    const std::string expected=generate(story(name));
    ASSERT_FALSE(expected.empty());
    for(double value:invalidScales())
    {
        SCOPED_TRACE(fmt::format("scale {}", value));
        for(const std::vector<LoraRequest> &update:{
            std::vector<LoraRequest>{{0, value}}, std::vector<LoraRequest>{{0, -1.5}, {1, value}}})
        {
            std::string error;
            ASSERT_EQ(runtime.setLoraScales(name, update, error), ErrorCode::InvalidRequest)<<error;
            EXPECT_NE(error.find("lora id "+std::to_string(update.back().id)), std::string::npos)<<error;
            EXPECT_NE(error.find(fmt::format("{}", value)), std::string::npos)<<error;
            EXPECT_NE(error.find("finite"), std::string::npos)<<error;
            EXPECT_NE(error.find("float range"), std::string::npos)<<error;
            const std::vector<LoadedLora> stored=runtime.getLoraAdapters(name).value();
            ASSERT_EQ(stored.size(), 2u);
            EXPECT_EQ(stored[0].scale, 0.5f);
            EXPECT_EQ(stored[1].scale, 0.0f);
        }
    }
    EXPECT_EQ(generate(story(name)), expected);
    EXPECT_EQ(runtime.getSlotEngine(name), engine);
}

TEST_F(LlamaLoraTest, RequestAndLiveScalesAcceptNegativeFractionalZeroAndInclusiveFloatBounds)
{
    registerModel("lora-valid-scales", 0.0);
    ModelRuntime &runtime=ModelRuntime::instance();
    ASSERT_EQ(runtime.loadModel("lora-valid-scales", "Q8_0", 256), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=runtime.getSlotEngine("lora-valid-scales");
    ASSERT_NE(engine, nullptr);
    const ModelInfo model=ModelManager::instance().getModelInfo("lora-valid-scales").value();
    const double limit=std::numeric_limits<float>::max();
    const std::vector<int32_t> tokens={1};
    Llama provider;
    for(double value:{-limit, -1.5, -0.1, 0.0, 0.1, 0.5, limit})
    {
        SCOPED_TRACE(value);
        CompletionRequest request=story(model.model, std::vector<LoraRequest>{{0, value}});
        std::string result;
        std::shared_ptr<LlamaGeneration> generation;
        ASSERT_EQ(provider.prepareGeneration(*engine, request, model, tokens, std::nullopt, nullptr,
            result, nullptr, nullptr, nullptr, generation), ErrorCode::Success)<<provider.lastErrorDetail();
        ASSERT_NE(generation, nullptr);
        const std::vector<float> expected=value==0.0?std::vector<float>{}:std::vector<float>{static_cast<float>(value)};
        EXPECT_EQ(generation->lora.scales, expected);

        std::string error;
        ASSERT_EQ(runtime.setLoraScales(model.model, {{0, value}}, error), ErrorCode::Success)<<error;
        EXPECT_EQ(runtime.getLoraAdapters(model.model).value().at(0).scale, static_cast<float>(value));
        CompletionRequest defaults=story(model.model);
        std::shared_ptr<LlamaGeneration> defaultGeneration;
        ASSERT_EQ(provider.prepareGeneration(*engine, defaults, model, tokens, std::nullopt, nullptr,
            result, nullptr, nullptr, nullptr, defaultGeneration), ErrorCode::Success)<<provider.lastErrorDetail();
        EXPECT_EQ(defaultGeneration->lora, generation->lora);
    }
}

TEST_F(LlamaLoraTest, CachePromptDoesNotReuseCellsAnotherAdapterSetMade)
{
    std::string base, styled;
    references(base, styled);

    registerModel("lora-cache", 0.0);
    ASSERT_EQ(ModelRuntime::instance().loadModel("lora-cache", "Q8_0", 256), ErrorCode::Success);
    CompletionRequest plain=story("lora-cache");
    plain.cache_prompt=true;
    CompletionRequest adapted=story("lora-cache", std::vector<LoraRequest>{{0, 1.0}});
    adapted.cache_prompt=true;
    EXPECT_EQ(generate(plain), base);
    LogCapture log;
    EXPECT_EQ(generate(adapted), styled);
    EXPECT_EQ(log.text().find("cache_prompt: reusing"), std::string::npos)<<log.text();
    // the same set again does reuse them (its text is not compared: with the
    // adapter, the last prompt token decoded alone instead of in the prompt's
    // batch moves the greedy text some tokens in, on the CPU too)
    generate(adapted);
    EXPECT_NE(log.text().find("cache_prompt: reusing 31 of 32 prompt tokens"), std::string::npos)<<log.text();
}

TEST_F(LlamaLoraTest, CancelledRecordsKeepTheirProducingAdapterSet)
{
    registerModel("lora-cancel", 1.0);
    RuntimeOptions options;
    options.nBatch=16;
    options.nUbatch=16;
    ASSERT_EQ(ModelRuntime::instance().loadModel("lora-cancel", "Q8_0", 256, options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine("lora-cancel");
    std::optional<std::vector<LoadedLora>> adapters=ModelRuntime::instance().getLoraAdapters("lora-cancel");
    ASSERT_TRUE(adapters.has_value());
    const LoraSet producing=loraSet(adapters.value(), {1.0f});
    const LoraSet other=loraSet(adapters.value(), {0.0f});
    std::vector<int32_t> prompt(96, 42);
    for(const LoraSet &retrySet:{producing, other})
    {
        SlotJob job;
        job.promptTokens=&prompt;
        job.lora=producing;
        job.shouldAbort=[&]() { return SlotEngineTestAccess::progress(*engine).prompt>=32; };
        ASSERT_EQ(engine->run(job), ErrorCode::Cancelled);
        EXPECT_EQ(engine->kvRecord(0), std::vector<int32_t>(prompt.begin(), prompt.begin()+32));
        SlotJob retry;
        retry.promptTokens=&prompt;
        retry.lora=retrySet;
        retry.cachePrompt=true;
        ASSERT_EQ(engine->run(retry), ErrorCode::Success);
        EXPECT_EQ(retry.cachedCells, retrySet==producing?32:0);
    }
}

TEST_F(LlamaLoraTest, DirectNaNJobDecodesAndCompletesThenValidWorkCompletesOnTheSameEngine)
{
    const std::string name="lora-direct-nan";
    registerModel(name, 1.0);
    ModelRuntime &runtime=ModelRuntime::instance();
    ASSERT_EQ(runtime.loadModel(name, "Q8_0", 256), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=runtime.getSlotEngine(name);
    ASSERT_NE(engine, nullptr);
    ASSERT_EQ(engine->slotCount(), 1);
    const std::optional<std::vector<LoadedLora>> adapters=runtime.getLoraAdapters(name);
    ASSERT_TRUE(adapters.has_value());
    ASSERT_EQ(adapters->size(), 1u);
    const llama_vocab *vocab=llama_model_get_vocab(engine->model());

    for(bool withNaN:{true, false})
    {
        SCOPED_TRACE(withNaN?"direct NaN job":"subsequent valid job on the same engine");
        const std::string text=withNaN?"Once upon a time":"Another story begins";
        std::vector<int32_t> prompt(64);
        const int count=llama_tokenize(vocab, text.c_str(), static_cast<int>(text.size()),
            prompt.data(), static_cast<int>(prompt.size()), true, false);
        ASSERT_GT(count, 0);
        ASSERT_LE(count, static_cast<int>(prompt.size()));
        prompt.resize(count);

        const std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
        job->promptTokens=&prompt;
        // Bypass resolveLoraScales deliberately. Prefill decodes the NaN-bearing
        // set without sampling from its activations.
        job->lora={{adapters->at(0).adapter},
            {withNaN?std::numeric_limits<float>::quiet_NaN():-1.5f}};
        job->maxTokens=0;
        const std::shared_ptr<std::promise<ErrorCode>> finished=std::make_shared<std::promise<ErrorCode>>();
        std::future<ErrorCode> result=finished->get_future();
        job->onFinish=[finished](ErrorCode code) { finished->set_value(code); };
        ASSERT_EQ(engine->submit(job), ErrorCode::Success);
        const bool completed=result.wait_for(std::chrono::seconds(5))==std::future_status::ready;
        if(!completed)
            engine->stop(); // join before the prompt/callback lifetimes end, even with broken equality
        ASSERT_TRUE(completed)<<"the selected job was excluded from its copied batch set";
        ASSERT_EQ(result.get(), ErrorCode::Success)<<job->errorDetail;
        EXPECT_EQ(job->promptCells, count);
        EXPECT_EQ(job->cachedCells, 0);
        EXPECT_EQ(engine->kvRecord(0), prompt)<<"success must include actual prompt decode";
    }
}

TEST_F(LlamaLoraTest, TwoConcurrentRequestsWithDifferentSetsEachGetTheirOwn)
{
    registerModel("lora-parallel", 0.0);
    RuntimeOptions options;
    options.nParallel=2;
    ASSERT_EQ(ModelRuntime::instance().loadModel("lora-parallel", "Q8_0", 256, options), ErrorCode::Success);
    ASSERT_EQ(ModelRuntime::instance().getSlotEngine("lora-parallel")->slotCount(), 2);

    // long enough to overlap: neither ends at its end-of-story token
    CompletionRequest plain=story("lora-parallel", std::vector<LoraRequest>{{0, 0.0}});
    CompletionRequest adapted=story("lora-parallel", std::vector<LoraRequest>{{0, 1.0}});
    plain.ignore_eos=true;
    adapted.ignore_eos=true;
    const std::string base=generate(plain);
    const std::string styled=generate(adapted);
    ASSERT_NE(base, styled);

    std::atomic<int> busy{0};
    std::atomic<int> mostBusy{0};
    std::string texts[2];
    std::vector<std::thread> threads;
    for(int i=0; i<2; ++i)
    {
        threads.emplace_back([&, i]()
        {
            bool counted=false;
            ArbiterAI::instance().streamingCompletion(i==0?plain:adapted, [&](const std::string &chunk)
            {
                if(!counted)
                {
                    counted=true;
                    mostBusy=std::max(mostBusy.load(), ++busy);
                }
                texts[i]+=chunk;
            });
            --busy;
        });
    }
    for(std::thread &thread:threads)
        thread.join();

    EXPECT_EQ(mostBusy.load(), 2)<<"the two requests did not run at once";
    EXPECT_EQ(texts[0], base);
    EXPECT_EQ(texts[1], styled);
}

TEST_F(LlamaLoraTest, AnAdapterThatIsMissingFailsTheLoad)
{
    registerModel("lora-missing", 1.0);
    std::filesystem::remove(m_dir/m_loraFile.filename());
    EXPECT_EQ(ModelRuntime::instance().loadModel("lora-missing", "Q8_0", 256), ErrorCode::ModelLoadError);
    LoadErrorDetail error=ModelRuntime::instance().getLastLoadError();
    EXPECT_EQ(error.reason, LoadFailureReason::FileNotFound);
    EXPECT_NE(error.summary.find("'shakespeare'"), std::string::npos)<<error.summary;
}

TEST_F(LlamaLoraTest, SpeculationKeepsConcurrentLoraSetsSeparate)
{
    registerModel("lora-spec-draft", std::nullopt);
    registerModel("lora-spec-parallel", 0.0);
    RuntimeOptions options;
    options.nParallel=2;
    options.nGpuLayers=0;
    options.nThreads=1;
    options.specTypes=std::vector<std::string>{"draft"};
    options.specDraftModel="lora-spec-draft";
    options.specNMax=4;
    ASSERT_EQ(ModelRuntime::instance().loadModel("lora-spec-parallel", "Q8_0", 256, options), ErrorCode::Success);

    CompletionRequest requests[2]={
        story("lora-spec-parallel", std::vector<LoraRequest>{{0, 0.0}}),
        story("lora-spec-parallel", std::vector<LoraRequest>{{0, 1.0}})
    };
    std::string expected[2];
    for(int i=0; i<2; ++i)
    {
        requests[i].ignore_eos=true;
        CompletionResponse response;
        ASSERT_EQ(ArbiterAI::instance().completion(requests[i], response), ErrorCode::Success);
        ASSERT_GT(response.usage.draft_tokens, 0);
        expected[i]=response.text;
    }
    ASSERT_NE(expected[0], expected[1]);

    std::string texts[2];
    ErrorCode results[2]={ErrorCode::GenerationError, ErrorCode::GenerationError};
    std::atomic<int> busy{0};
    std::atomic<bool> overlapped{false};
    std::vector<std::thread> threads;
    for(int i=0; i<2; ++i)
    {
        threads.emplace_back([&, i]()
        {
            bool counted=false;
            results[i]=ArbiterAI::instance().streamingCompletion(requests[i], [&](const std::string &chunk)
            {
                if(!counted)
                {
                    counted=true;
                    if(++busy==2)
                        overlapped=true;
                }
                texts[i]+=chunk;
            });
            if(counted)
                --busy;
        });
    }
    for(std::thread &thread:threads)
        thread.join();
    EXPECT_TRUE(overlapped.load());
    for(int i=0; i<2; ++i)
    {
        EXPECT_EQ(results[i], ErrorCode::Success);
        EXPECT_EQ(texts[i], expected[i])<<"adapter set "<<i;
    }
}

/// free memory of every GPU ggml sees, in MiB
static double gpuFreeMib()
{
    double total=0.0;
    for(size_t i=0; i<ggml_backend_dev_count(); ++i)
    {
        ggml_backend_dev_t device=ggml_backend_dev_get(i);
        if(ggml_backend_dev_type(device)!=GGML_BACKEND_DEVICE_TYPE_GPU&&ggml_backend_dev_type(device)!=GGML_BACKEND_DEVICE_TYPE_IGPU)
            continue;
        size_t free=0, all=0;
        ggml_backend_dev_memory(device, &free, &all);
        total+=static_cast<double>(free)/(1024.0*1024.0);
    }
    return total;
}

// A real MoE from the default configs (GPTOSS_MODEL_PATH: unsloth gpt-oss-20b
// Q4_K_M, mm ref gpt-oss-20b-q4km): the VRAM its weights take with every
// expert on the GPU, with those of the first 12 of 24 layers on the CPU, and
// with all of them there.
TEST(LlamaGptOssMoeTest, ExpertsOnTheCpuCutTheVram)
{
    ModelRuntime::reset();
    ArbiterAI::instance().initialize({test::emptyLocalConfig()});
    std::filesystem::path file=modelFileFromEnv("GPTOSS_MODEL_PATH");
    if(file.empty())
        GTEST_SKIP()<<"GPTOSS_MODEL_PATH not set or file missing";
    ASSERT_TRUE(registerModelFile(file, "gpt-oss-moe-test", "Q4_K_M"));

    RuntimeOptions half;
    half.nCpuMoe=12;
    RuntimeOptions all;
    all.cpuMoe=true;
    std::vector<double> buffers;
    std::vector<double> used;
    for(const RuntimeOptions &options:{RuntimeOptions(), half, all})
    {
        const double freeBefore=gpuFreeMib();
        LogCapture log;
        ASSERT_EQ(ModelRuntime::instance().loadModel("gpt-oss-moe-test", "Q4_K_M", 4096, options), ErrorCode::Success);
        used.push_back(freeBefore-gpuFreeMib());
        buffers.push_back(gpuModelMib(log.text()));
        const std::string text=log.text();
        const size_t moved=text.find("tensors on overridden buffer types");
        std::cout<<"MOE "<<runtimeOptionsToJson(options).dump()<<": GPU model buffers "<<buffers.back()
            <<" MiB, GPU memory used by the load "<<used.back()<<" MiB; "
            <<(moved==std::string::npos?std::string("no overrides"):text.substr(text.rfind("Model '", moved), 160))<<std::endl;
        ModelRuntime::instance().unloadModel("gpt-oss-moe-test");
    }
    EXPECT_LT(buffers[1], buffers[0]);
    EXPECT_LT(buffers[2], buffers[1]);
    EXPECT_LT(buffers[2], buffers[0]*0.3);
    // the device's free memory is printed but not checked: on a unified-memory
    // GPU the host-pinned buffers the experts move to come out of it as well
    ModelRuntime::reset();
}

TEST_F(LlamaLoadOptionsTest, ADefaultContextIsUsedWhenTheLoadGivesNone)
{
    const std::string name="default-context-test";
    std::filesystem::path file=modelFileFromEnv("NOTHINK_MODEL_PATH");
    ASSERT_TRUE(registerModelFile(file, name, "Q4_K_M", {{"default_context", 3072}}));

    LogCapture log;
    ASSERT_EQ(ModelRuntime::instance().loadModel(name, "Q4_K_M"), ErrorCode::Success);
    EXPECT_EQ(ModelRuntime::instance().getModelState(name)->contextSize, 3072);
    EXPECT_EQ(log.count("n_ctx                 = 3072"), 1u);
    ModelRuntime::instance().unloadModel(name);

    // a context the load gives wins
    ASSERT_EQ(ModelRuntime::instance().loadModel(name, "Q4_K_M", 2048), ErrorCode::Success);
    EXPECT_EQ(ModelRuntime::instance().getModelState(name)->contextSize, 2048);
    ModelRuntime::instance().unloadModel(name);
}

class LlamaConfigInjectionTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelRuntime::reset();
        TelemetryCollector::reset();

        ArbiterAI &ai=ArbiterAI::instance();
        ai.initialize({test::emptyLocalConfig()});

        modelFile=modelFileFromEnv("NOTHINK_MODEL_PATH");
        if(modelFile.empty())
            GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
        ModelRuntime::instance().setModelsDir(modelFile.parent_path().string());
    }

    void TearDown() override
    {
        ModelRuntime::instance().unloadModel(INJECTED_MODEL_NAME);
        ModelRuntime::reset();
        TelemetryCollector::reset();
    }

    nlohmann::json buildInjectedModelJson() const
    {
        return nlohmann::json{
            {"model", INJECTED_MODEL_NAME},
            {"provider", "llama"},
            {"ranking", 1},
            {"version", "1.1.0"},
            {"context_window", 4096},
            {"max_tokens", 2048},
            {"max_output_tokens", 1024},
            {"hardware_requirements", {
                {"min_system_ram_mb", 2048},
                {"parameter_count", "1.5B"}
            }},
            {"context_scaling", {
                {"base_context", 4096},
                {"max_context", 32768},
                {"vram_per_1k_context_mb", 32}
            }},
            {"variants", nlohmann::json::array({
                {
                    {"quantization", "Q4_K_M"},
                    {"file_size_mb", 941},
                    {"min_vram_mb", 1536},
                    {"recommended_vram_mb", 2048},
                    {"download", {
                        {"url", ""},
                        {"sha256", ""},
                        {"filename", modelFile.filename().string()}
                    }}
                }
            })}
        };
    }

    std::filesystem::path modelFile;
};

TEST_F(LlamaConfigInjectionTest, InjectAndLoad)
{
    nlohmann::json modelJson=buildInjectedModelJson();

    std::string error;
    bool added=ModelManager::instance().addModelFromJson(modelJson, error);
    ASSERT_TRUE(added) << "addModelFromJson failed: " << error;

    // Verify it was registered
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(INJECTED_MODEL_NAME);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->provider, "llama");
    EXPECT_EQ(info->variants.size(), 1u);
    EXPECT_EQ(info->variants[0].quantization, "Q4_K_M");
    EXPECT_EQ(info->variants[0].download.filename, modelFile.filename().string());

    // Load the injected model via ModelRuntime
    ErrorCode loadResult=ModelRuntime::instance().loadModel(INJECTED_MODEL_NAME, "Q4_K_M", 4096);
    EXPECT_EQ(loadResult, ErrorCode::Success);

    // Verify model state
    std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(INJECTED_MODEL_NAME);
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
    EXPECT_EQ(state->variant, "Q4_K_M");
    EXPECT_NE(state->llamaModel, nullptr);
    EXPECT_NE(ModelRuntime::instance().getSlotEngine(INJECTED_MODEL_NAME), nullptr);
}

TEST_F(LlamaConfigInjectionTest, InjectAndRunCompletion)
{
    nlohmann::json modelJson=buildInjectedModelJson();

    std::string error;
    bool added=ModelManager::instance().addModelFromJson(modelJson, error);
    ASSERT_TRUE(added) << "addModelFromJson failed: " << error;

    // Create a ChatClient with the injected model
    ChatConfig config;
    config.model=INJECTED_MODEL_NAME;
    config.maxTokens=32;

    std::shared_ptr<ChatClient> client=ArbiterAI::instance().createChatClient(config);
    ASSERT_NE(client, nullptr) << "Failed to create ChatClient for injected model";
    EXPECT_EQ(client->getModel(), INJECTED_MODEL_NAME);

    CompletionRequest request;
    request.model=INJECTED_MODEL_NAME;
    request.max_tokens=32;
    request.messages={{"user", "What is 1+1? Answer with just the number."}};

    CompletionResponse response;
    ErrorCode result=client->completion(request, response);

    EXPECT_EQ(result, ErrorCode::Success);
    EXPECT_FALSE(response.text.empty());
    EXPECT_EQ(response.provider, "llama");
    EXPECT_EQ(response.model, INJECTED_MODEL_NAME);
    EXPECT_GT(response.usage.total_tokens, 0);
}

TEST_F(LlamaConfigInjectionTest, InjectDuplicateFails)
{
    nlohmann::json modelJson=buildInjectedModelJson();

    std::string error;
    bool added=ModelManager::instance().addModelFromJson(modelJson, error);
    ASSERT_TRUE(added) << "First injection failed: " << error;

    // Try to inject same model name again
    bool addedAgain=ModelManager::instance().addModelFromJson(modelJson, error);
    EXPECT_FALSE(addedAgain);
    EXPECT_NE(error.find("already exists"), std::string::npos);
}

TEST_F(LlamaConfigInjectionTest, InjectWithoutVariantsFails)
{
    nlohmann::json modelJson={
        {"model", "no-variants-llama"},
        {"provider", "llama"},
        {"ranking", 1},
        {"version", "1.1.0"}
    };

    std::string error;
    bool added=ModelManager::instance().addModelFromJson(modelJson, error);
    ASSERT_TRUE(added) << "addModelFromJson failed: " << error;

    // Loading a llama model without variants should fail
    ErrorCode loadResult=ModelRuntime::instance().loadModel("no-variants-llama");
    EXPECT_EQ(loadResult, ErrorCode::InvalidRequest);
}

// ── cache_prompt prefix reuse ────────────────────────────────────────────

TEST(YieldingPrompts, ALongPromptAloneDoesNotYield)
{
    EXPECT_TRUE(yieldingPrompts({}, true).empty());
    EXPECT_EQ(yieldingPrompts({100000}, false), std::vector<bool>({false}));
}

TEST(YieldingPrompts, ALongPromptYieldsToAGeneratingSlot)
{
    EXPECT_EQ(yieldingPrompts({100000}, true), std::vector<bool>({true}));
    // what is left of it counts
    EXPECT_EQ(yieldingPrompts({2048}, true), std::vector<bool>({true}));
    EXPECT_EQ(yieldingPrompts({2047}, true), std::vector<bool>({false}));
}

TEST(YieldingPrompts, ALongPromptYieldsToAMuchShorterOne)
{
    EXPECT_EQ(yieldingPrompts({100000, 500}, false), std::vector<bool>({true, false}));
    EXPECT_EQ(yieldingPrompts({100000, 25000}, false), std::vector<bool>({true, false}));
    // prompts of similar length do not slow each other down
    EXPECT_EQ(yieldingPrompts({100000, 60000}, false), std::vector<bool>({false, false}));
}

TEST(KvPrefixReuse, EmptyCacheReusesNothing)
{
    EXPECT_EQ(kvPrefixReuseLength({}, {1, 2, 3}), 0);
}

TEST(KvPrefixReuse, GrowingPromptReusesWholeCache)
{
    // Typical agent turn: previous prompt + generated reply + new tool result
    EXPECT_EQ(kvPrefixReuseLength({1, 2, 3, 4}, {1, 2, 3, 4, 5, 6, 7}), 4);
}

TEST(KvPrefixReuse, IdenticalPromptLeavesOneTokenToDecode)
{
    // The last position must be re-decoded so sampling has fresh logits
    EXPECT_EQ(kvPrefixReuseLength({1, 2, 3, 4}, {1, 2, 3, 4}), 3);
}

TEST(KvPrefixReuse, DivergenceTruncatesAtMismatch)
{
    EXPECT_EQ(kvPrefixReuseLength({1, 2, 3, 4}, {1, 2, 9, 4, 5}), 2);
}

TEST(KvPrefixReuse, ShorterPromptCapsBelowPromptLength)
{
    EXPECT_EQ(kvPrefixReuseLength({1, 2, 3, 4, 5, 6}, {1, 2, 3}), 2);
}

TEST(KvPrefixReuse, SingleTokenPromptNeverReuses)
{
    EXPECT_EQ(kvPrefixReuseLength({1, 2, 3}, {1}), 0);
}

TEST(KvPrefixReuse, CompletelyDifferentPromptReusesNothing)
{
    EXPECT_EQ(kvPrefixReuseLength({7, 8, 9}, {1, 2, 3}), 0);
}

TEST(KvPrefixReuse, KvCacheTokensRequiresLoadedModel)
{
    ModelRuntime::reset();
    EXPECT_EQ(ModelRuntime::instance().kvCacheTokens("not-loaded"), std::nullopt);
}

// ─── Control-token stripping ─────────────────────────────────────────────

TEST(StripTokenStrings, RemovesEveryOccurrence)
{
    EXPECT_EQ(stripTokenStrings("a<|im_end|>b<|im_end|>c", {"<|im_end|>"}), "abc");
}

TEST(StripTokenStrings, LeavesInnocentTextAlone)
{
    const std::string text="a < b and c |> d, im_end is fine";
    EXPECT_EQ(stripTokenStrings(text, {"<|im_end|>", "<|im_start|>"}), text);
}

TEST(StripTokenStrings, HandlesMultipleTokensAndEmptyInputs)
{
    EXPECT_EQ(stripTokenStrings("<|im_start|>user<|im_end|>", {"<|im_start|>", "<|im_end|>"}), "user");
    EXPECT_EQ(stripTokenStrings("unchanged", {}), "unchanged");
    EXPECT_EQ(stripTokenStrings("", {"<|im_end|>"}), "");
    // An empty token string must not spin forever.
    EXPECT_EQ(stripTokenStrings("text", {""}), "text");
}

TEST(StripTokenStrings, RemovesAdjacentAndNestedOccurrences)
{
    // Deleting the outer pair must not leave a re-formed marker behind unnoticed;
    // document whatever the pass actually does.
    EXPECT_EQ(stripTokenStrings("<|a|><|a|>", {"<|a|>"}), "");
    EXPECT_EQ(stripTokenStrings("xx<|a|>yy", {"<|a|>"}), "xxyy");
}

// ─── Vision-language model tests ─────────────────────────────────────────
//
// These exercise the libmtmd path end to end (projector load → mtmd_tokenize →
// chunked prefill → generation).  They need both GGUF files staged in /models;
// fetch them with:
//   huggingface-cli download Qwen/Qwen3-VL-2B-Instruct-GGUF \
//       Qwen3VL-2B-Instruct-Q4_K_M.gguf mmproj-Qwen3VL-2B-Instruct-Q8_0.gguf \
//       --local-dir model_cache

static const std::string VISION_MODEL_NAME="injected-qwen3vl-test";
static const std::string VISION_MODEL_FILE="Qwen3VL-2B-Instruct-Q4_K_M.gguf";
static const std::string VISION_MMPROJ_FILE="mmproj-Qwen3VL-2B-Instruct-Q8_0.gguf";

class VisionModelLoadTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelRuntime::reset();
        TelemetryCollector::reset();

        ArbiterAI::instance().initialize({test::emptyLocalConfig()});

        if(!std::filesystem::exists("/models/"+VISION_MODEL_FILE))
        {
            GTEST_SKIP() << "Vision model file not found at /models/" << VISION_MODEL_FILE;
        }
        if(!std::filesystem::exists("/models/"+VISION_MMPROJ_FILE))
        {
            GTEST_SKIP() << "Projector file not found at /models/" << VISION_MMPROJ_FILE;
        }

        // other suites leave their own models dir set
        ModelRuntime::instance().setModelsDir("/models/");

        std::string error;
        ASSERT_TRUE(ModelManager::instance().addModelFromJson(buildVisionModelJson(), error))<<error;
    }

    void TearDown() override
    {
        ModelRuntime::instance().unloadModel(VISION_MODEL_NAME);
        ModelRuntime::reset();
        TelemetryCollector::reset();
    }

    nlohmann::json buildVisionModelJson() const
    {
        return nlohmann::json{
            {"model", VISION_MODEL_NAME},
            {"provider", "llama"},
            {"ranking", 1},
            {"version", "1.1.0"},
            {"input_modalities", nlohmann::json::array({"text", "image"})},
            {"context_window", 8192},
            {"max_tokens", 2048},
            {"max_output_tokens", 256},
            {"hardware_requirements", {
                {"min_system_ram_mb", 4096},
                {"parameter_count", "2B"}
            }},
            {"context_scaling", {
                {"base_context", 4096},
                {"max_context", 32768},
                {"vram_per_1k_context_mb", 32}
            }},
            {"variants", nlohmann::json::array({
                {
                    {"quantization", "Q4_K_M"},
                    {"file_size_mb", 1056},
                    {"min_vram_mb", 2048},
                    {"recommended_vram_mb", 3072},
                    {"download", {
                        {"url", ""},
                        {"sha256", ""},
                        {"filename", VISION_MODEL_FILE}
                    }},
                    {"mmproj", {
                        {"url", ""},
                        {"sha256", ""},
                        {"filename", VISION_MMPROJ_FILE},
                        {"file_size_mb", 425}
                    }}
                }
            })}
        };
    }

    /// A 448x448 image split into a red left half and a blue right half, PNG-encoded.
    static std::vector<uint8_t> makeTestImagePng()
    {
        static const std::string kPngBase64=
            "iVBORw0KGgoAAAANSUhEUgAAAcAAAAHACAIAAAC6Ry8kAAAGyElEQVR42u3UMQ0AAAzDsPInvZHo0cOSEeRILoFZGjBNAwwU"
            "DBQDBQMFA8VAwUAxUDBQMFAMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQMFAMFA8VAwUDBQDFQ"
            "MFAMFAwUDBQDBQPFQMFAwUAxUDBQDBQMFAwUAwUDxUDBQMFAMVAwUNAAAwUDxUDBQMFAMVAwUAwUDBQMFAMFA8VAwUDBQDFQ"
            "MFAMFAwUDBQDBQPFQMFAwUAxUDBQDBQMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQDBQMFA8VA"
            "wUAxUDBQMFAMFAwUBMBAwUAxUDBQMFAMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQDBQMFA8VA"
            "wUDBQDFQMFAMFAwUDBQDBQPFQMFAwUAxUDBQDBQMFAwUAwUDxUDBQMFAMVAwUAwUDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQD"
            "BQMFA8VAwUAxUDBQMFAMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQMFAMVAwUAwUDBQMFAMFA8VAwUDBQDFQMFAM"
            "FAwUDBQDBQPFQMFAwUAxUDBQDBQMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQDBQMFA8VAwUAx"
            "UDBQMFAMFAwUAwUDBQPFQMFAwUAxUDBQDBQMFAwUAwUDxUDBQMFAMVAwUAwUDBQMFAMFA8VAwUDBQDFQMFAMFAwUDBQDBQMF"
            "A8VAwUAxUDBQMFAMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQD1QADBQPFQMFAwUAxUDBQDBQM"
            "FAwUAwUDxUDBQMFAMVAwUAwUDBQMFAMFA8VAwUDBQDFQMFAMFAwUDBQDBQMFA8VAwUAxUDBQMFAMFAwUAwUDBQPFQMFAMVAw"
            "UDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQD1QADBQPFQMFAwUAxUDBQDBQMFAwUAwUDxUDBQMFAMVAwUAwUDBQMFAMFA8VA"
            "wUDBQDFQMFAMFAwUDBQDBQMFA8VAwUAxUDBQMFAMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQD"
            "1QADBQPFQMFAwUAxUDBQDBQMFAwUAwUDxUDBQMFAMVAwUAwUDBQMFAMFA8VAwUDBQDFQMFAMFAwUDBQDBQMFA8VAwUAxUDBQ"
            "MFAMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQ0wEDBQDFQMFAwUAwUDBQDBQMFA8VAwUAxUDBQ"
            "MFAMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQMFAMVAwUAwUDBQMFAMFA8VAwUDBQDFQMFAMFAwUDBQDBQPFQMFA"
            "wUAxUDBQDBQMFAwUAwUDBQ0wUDBQDBQMFAwUAwUDxUDBQMFAMVAwUAwUDBQMFAMFA8VAwUDBQDFQMFAMFAwUDBQDBQPFQMFA"
            "wUAxUDBQMFAMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQDBQMFA8VAwUBBAAwUDBQDBQMFA8VA"
            "wUAxUDBQMFAMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQMFAMFA8VAwUDBQDFQMFAMFAwUDBQD"
            "BQPFQMFAwUAxUDBQDBQMFAwUAwUDxUDBQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQDBQMFA8VAwUAxUDBQMFAM"
            "FAwUAwUDBQPFQMFAMVAwUDBQDBQMFAwUAwUDxUDBQMFAMVAwUAwUDBQMFAMFA8VAwUDBQDFQMFAMFAwUDBQDBQPFQMFAwUAx"
            "UDBQMFAMFAwUAwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQMFAwUAwUDBQDBQMFA8VAwUAxUDBQMFAMFAwUDBQDBQPF"
            "QMFAwUAxUDBQDBQMFAwUAwUDxUDBQMFAMVAwUAwUDBQMFAMFA8VAwUDBQDFQMFAwUAwUDBQDBQMFA8VAwUAxUDBQMFAMFAwU"
            "AwUDBQPFQMFAMVAwUDBQDBQMFAMFAwUDxUDBQDFQDTBQMFAMFAwUDBQDBQPFQMFAwUAxUDBQDBQMFAwUAwUDxUDBQMFAMVAw"
            "UAwUDBQMFAMFA8VAwUDBQDFQMFAwUAwUDBQDBQMFA8VAwUAxUDBQMFAMFHoeCa0dxJXzMXgAAAAASUVORK5CYII=";

        std::vector<uint8_t> png;
        base64Decode(kPngBase64, png);
        return png;
    }
};

TEST_F(VisionModelLoadTest, StatusStaysResponsiveWhileLoading)
{
    ModelRuntime &rt=ModelRuntime::instance();
    std::atomic<bool> done{false};
    ErrorCode result=ErrorCode::GenerationError;

    std::thread loader([&]()
    {
        result=rt.loadModel(VISION_MODEL_NAME, "Q4_K_M", 4096);
        done=true;
    });

    // The weights load without the runtime lock held: status queries answer
    // promptly and show the model as Loading instead of blocking until done.
    bool sawLoading=false;
    double slowestMs=0.0;
    while(!done)
    {
        auto start=std::chrono::steady_clock::now();
        std::vector<LoadedModel> states=rt.getModelStates();
        double ms=std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()-start).count();
        slowestMs=std::max(slowestMs, ms);

        for(const LoadedModel &state:states)
        {
            if(state.modelName==VISION_MODEL_NAME&&state.state==ModelState::Loading)
                sawLoading=true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    loader.join();

    ASSERT_EQ(result, ErrorCode::Success);
    EXPECT_TRUE(sawLoading);
    EXPECT_LT(slowestMs, 500.0);

    std::optional<LoadedModel> state=rt.getModelState(VISION_MODEL_NAME);
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
    EXPECT_NE(rt.getSlotEngine(VISION_MODEL_NAME), nullptr);
    EXPECT_NE(state->mtmdCtx, nullptr);
}

TEST_F(VisionModelLoadTest, ProjectorLoadsWithModel)
{
    ErrorCode loadResult=ModelRuntime::instance().loadModel(VISION_MODEL_NAME, "Q4_K_M", 8192);
    ASSERT_EQ(loadResult, ErrorCode::Success);

    std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(VISION_MODEL_NAME);
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
    EXPECT_NE(state->llamaModel, nullptr);
    EXPECT_NE(ModelRuntime::instance().getSlotEngine(VISION_MODEL_NAME), nullptr);
    EXPECT_NE(state->mtmdCtx, nullptr)<<"multimodal projector was not loaded";
    EXPECT_NE(ModelRuntime::instance().getMtmdContext(VISION_MODEL_NAME), nullptr);
}

TEST_F(VisionModelLoadTest, DescribesAnImage)
{
    ASSERT_EQ(ModelRuntime::instance().loadModel(VISION_MODEL_NAME, "Q4_K_M", 8192), ErrorCode::Success);

    std::vector<uint8_t> png=makeTestImagePng();
    ASSERT_FALSE(png.empty());

    ContentPart textPart;
    textPart.type="text";
    textPart.text="What colors are in this image? Answer in a few words.";

    ContentPart imagePart;
    imagePart.type="image";
    imagePart.mimeType="image/png";
    imagePart.imageData=png;

    Message message;
    message.role="user";
    message.content=textPart.text;
    message.parts={textPart, imagePart};

    CompletionRequest request;
    request.model=VISION_MODEL_NAME;
    request.max_tokens=48;
    request.temperature=0.0;
    request.messages={message};

    Llama provider;
    CompletionResponse response;
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(VISION_MODEL_NAME);
    ASSERT_TRUE(info.has_value());

    ErrorCode result=provider.completion(request, *info, response);
    ASSERT_EQ(result, ErrorCode::Success)<<provider.lastErrorDetail();

    EXPECT_FALSE(response.text.empty());
    // The image expands to far more tokens than the short text prompt.
    EXPECT_GT(response.usage.prompt_tokens, 100);

    // The image is half red, half blue — a model that actually saw it says so.
    std::string lower=response.text;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    EXPECT_NE(lower.find("red"), std::string::npos)<<"response: "<<response.text;
    EXPECT_NE(lower.find("blue"), std::string::npos)<<"response: "<<response.text;
}

TEST_F(VisionModelLoadTest, TextOnlyRequestStillWorks)
{
    ASSERT_EQ(ModelRuntime::instance().loadModel(VISION_MODEL_NAME, "Q4_K_M", 8192), ErrorCode::Success);

    CompletionRequest request;
    request.model=VISION_MODEL_NAME;
    request.max_tokens=32;
    request.temperature=0.0;
    request.messages={{"user", "What is 2+2? Answer with just the number."}};

    Llama provider;
    CompletionResponse response;
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(VISION_MODEL_NAME);
    ASSERT_TRUE(info.has_value());

    ASSERT_EQ(provider.completion(request, *info, response), ErrorCode::Success)
        <<provider.lastErrorDetail();
    EXPECT_FALSE(response.text.empty());
}

// ─── reasoning_budget on real models ─────────────────────────────────────
// THINK_MODEL_PATH: a GGUF of a model with single-token <think>/</think> (Qwen3
// family, e.g. Qwen3-0.6B-Q8_0); NOTHINK_MODEL_PATH: one without (Qwen2.5).
// Each test skips when its variable is unset or the file is missing.

static const std::string THINK_MODEL_NAME="reasoning-think-test";
static const std::string NOTHINK_MODEL_NAME="reasoning-nothink-test";
static const std::string BUDGET_PROMPT="What is 17 times 23? Reply with just the number.";

class LlamaReasoningBudgetTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelRuntime::reset();
        TelemetryCollector::reset();
        ArbiterAI::instance().initialize({test::emptyLocalConfig()});
    }

    void TearDown() override
    {
        InferenceScheduler::instance().shutdown();
        ModelRuntime::reset();
        TelemetryCollector::reset();
    }

    /// Registers the model in the env variable's file as \p name; false when
    /// the variable is unset or the file is missing.
    bool useModel(const char *variable, const std::string &name)
    {
        std::filesystem::path file=modelFileFromEnv(variable);
        return !file.empty()&&registerModelFile(file, name, "test");
    }

    /// An explicit load, as POST /api/models/{name}/load makes it: on a loaded
    /// model it applies the budget live.
    ErrorCode load(const std::string &name, std::optional<int> budget)
    {
        RuntimeOptions options;
        options.reasoningBudget=budget;
        return ArbiterAI::instance().loadModel(name, "test", 4096, &options);
    }

    CompletionRequest request(const std::string &name) const
    {
        CompletionRequest request;
        request.model=name;
        request.max_tokens=400;
        request.temperature=0.0;
        request.messages={{"user", BUDGET_PROMPT}};
        request.cache_prompt=false; // the tests compare replies word for word
        return request;
    }

    CompletionResponse complete(const std::string &name)
    {
        CompletionResponse response;
        EXPECT_EQ(ArbiterAI::instance().completion(request(name), response), ErrorCode::Success);
        return response;
    }

    std::string stream(const std::string &name)
    {
        std::string text;
        EXPECT_EQ(ArbiterAI::instance().streamingCompletion(request(name),
            [&text](const std::string &chunk) { text+=chunk; }), ErrorCode::Success);
        return text;
    }

    /// Runs the request through the server's pipeline (tokenizer and
    /// accelerator stages).
    std::shared_ptr<InferenceJob> schedule(const std::string &name)
    {
        return schedule(request(name));
    }

    std::shared_ptr<InferenceJob> schedule(const CompletionRequest &request)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        if(!scheduler.isRunning())
            scheduler.initialize({});
        std::shared_ptr<InferenceJob> job=scheduler.submit(request, false);
        std::unique_lock<std::mutex> lock(job->completionMutex);
        EXPECT_TRUE(job->completionCv.wait_for(lock, std::chrono::minutes(5), [&job]() { return job->complete.load(); }));
        return job;
    }

    /// The session the request on \p name starts, as the scheduler's tokenizer starts it.
    std::shared_ptr<ChatSession> startSession(const std::string &name)
    {
        std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(name);
        EXPECT_TRUE(info.has_value());
        Llama llama;
        std::vector<int32_t> tokens;
        std::string formatted;
        std::shared_ptr<ChatSession> session;
        EXPECT_EQ(llama.tokenizePrompt(ModelRuntime::instance().getLlamaModel(name), request(name), *info,
            ModelRuntime::instance().getActiveOptions(name).reasoningBudget, tokens, formatted, &session), ErrorCode::Success);
        return session;
    }

    int tokenCount(const std::string &name, const std::string &text)
    {
        const llama_vocab *vocab=llama_model_get_vocab(ModelRuntime::instance().getLlamaModel(name));
        return -llama_tokenize(vocab, text.c_str(), text.size(), nullptr, 0, false, true);
    }
};

class LlamaThinkingHttpIntegrationTest : public LlamaReasoningBudgetTest {
protected:
    void SetUp() override
    {
        LlamaReasoningBudgetTest::SetUp();
        server::registerRoutes(httpServer);
        port=httpServer.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        httpThread=std::thread([this]() { httpServer.listen_after_bind(); });
        httpServer.wait_until_ready();
    }

    void TearDown() override
    {
        httpServer.stop();
        if(httpThread.joinable())
            httpThread.join();
        LlamaReasoningBudgetTest::TearDown();
    }

    httplib::Result post(const std::string &name, bool streaming, std::optional<bool> enabled,
        int limit=2048)
    {
        CompletionRequest question=request(name);
        question.max_tokens=limit;
        question.enable_thinking=enabled;
        nlohmann::json body=question;
        body["stream"]=streaming;
        body["stream_options"]={{"include_usage", true}};
        httplib::Client client("127.0.0.1", port);
        client.set_read_timeout(120);
        return client.Post("/v1/chat/completions", body.dump(), "application/json");
    }

    void expectUnsupported(const httplib::Result &response)
    {
        ASSERT_TRUE(response)<<response.error();
        EXPECT_EQ(response->status, 400)<<response->body;
        EXPECT_EQ(response->get_header_value("Content-Type"), "application/json");
        const nlohmann::json body=nlohmann::json::parse(response->body, nullptr, false);
        ASSERT_TRUE(body.is_object()&&body.contains("error"))<<response->body;
        EXPECT_EQ(body["error"].value("type", ""), "invalid_request_error");
        EXPECT_EQ(body["error"].at("param"), nlohmann::json("chat_template_kwargs.enable_thinking"));
        EXPECT_NE(body["error"].value("message", "").find("enable_thinking"), std::string::npos);
        EXPECT_EQ(response->body.find("data: "), std::string::npos);
    }

    server::RequestLimitsServer httpServer;
    std::thread httpThread;
    int port=0;
};

// Delay the real load's final log, before preparation can validate the template.
// This exercises the route's old two-second deadline without a production test hook.
class ThinkingLoadDelay : public spdlog::sinks::base_sink<std::mutex> {
public:
    std::atomic<int> delays{0};
protected:
    void sink_it_(const spdlog::details::log_msg &message) override
    {
        const std::string text(message.payload.data(), message.payload.size());
        if(text.find("Loaded model '"+THINK_MODEL_NAME+"' variant")!=std::string::npos)
        {
            ++delays;
            std::this_thread::sleep_for(std::chrono::milliseconds(2300));
        }
    }
    void flush_() override {}
};

TEST_F(LlamaThinkingHttpIntegrationTest, LookupAffinityMatchesNamedResidentHostAndProtectedSelection)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(120);
    auto &runtime=ModelRuntime::instance();
    for(int scenario=0; scenario<3; ++scenario)
    {
        SCOPED_TRACE(scenario);
        runtime.setSessionCacheRamCap(scenario==2?128*1024*1024:0);
        RuntimeOptions options;
        options.nParallel=2;
        options.nGpuLayers=0;
        options.nThreads=4;
        options.nThreadsBatch=4;
        options.specTypes=std::vector<std::string>{"none"};
        options.promptCacheAffinityProtectionSeconds=scenario==1?300:0;
        ASSERT_EQ(ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "test", 1024, &options), ErrorCode::Success);
        InferenceScheduler::instance().initialize({});
        auto engine=runtime.getSlotEngine(NOTHINK_MODEL_NAME);
        ASSERT_TRUE(engine);
        nlohmann::json a={{"model", NOTHINK_MODEL_NAME}, {"max_tokens", 0}, {"prompt_cache_key", "A"},
            {"messages", {{{"role", "user"}, {"content", "Name three colours."}}}}};
        nlohmann::json b=a;
        b.erase("prompt_cache_key");
        b["messages"][0]["content"]="Name three animals.";
        b["cache_prompt"]=false;
        for(const auto &body:{a, b})
        {
            const auto seeded=client.Post("/v1/chat/completions", body.dump(), "application/json");
            ASSERT_TRUE(seeded);
            ASSERT_EQ(seeded->status, 200)<<seeded->body;
        }
        ASSERT_TRUE(SlotEngineTestAccess::settle(*engine));
        if(scenario==2)
        {
            ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 0));
            SlotEngineTestAccess::discardResident(*engine, 0);
            ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 1));
            ASSERT_TRUE(SlotEngineTestAccess::settle(*engine));
        }
        b["cache_prompt"]=true;
        const auto unkeyed=client.Post("/v1/cache/lookup", b.dump(), "application/json");
        ASSERT_TRUE(unkeyed);
        ASSERT_EQ(unkeyed->status, 200)<<unkeyed->body;
        const auto ordinary=nlohmann::json::parse(unkeyed->body);
        EXPECT_EQ(ordinary["slot_id"], 1);
        const httplib::Headers headers={{"x-session-affinity", "A"}};
        const auto lookup=client.Post("/v1/cache/lookup", headers, b.dump(), "application/json");
        ASSERT_TRUE(lookup);
        ASSERT_EQ(lookup->status, 200)<<lookup->body;
        const auto estimate=nlohmann::json::parse(lookup->body);
        ASSERT_EQ(estimate["status"], "estimated")<<estimate;
        EXPECT_EQ(estimate["slot_id"], 0);
        EXPECT_EQ(estimate["source"], scenario==2?"host":"resident");
        EXPECT_GT(estimate["estimated_reusable_tokens"].get<int>(), 0);
        EXPECT_LT(estimate["estimated_reusable_tokens"].get<int>(), ordinary["estimated_reusable_tokens"].get<int>());
        // The named candidate deliberately has a shorter prefix than slot 1.
        const auto completion=client.Post("/v1/chat/completions", headers, b.dump(), "application/json");
        ASSERT_TRUE(completion);
        ASSERT_EQ(completion->status, 200)<<completion->body;
        const auto measured=nlohmann::json::parse(completion->body);
        EXPECT_EQ(estimate["estimated_reusable_tokens"], measured["timings"]["cache_n"]);
        EXPECT_EQ(estimate["prompt_tokens"], measured["usage"]["prompt_tokens"]);
        ASSERT_TRUE(SlotEngineTestAccess::settle(*engine));
        if(scenario==1)
        {
            nlohmann::json miss=b;
            miss["messages"][0]["content"]="Different topic: mathematics.";
            const auto protectedLookup=client.Post("/v1/cache/lookup", miss.dump(), "application/json");
            ASSERT_TRUE(protectedLookup);
            const auto protectedEstimate=nlohmann::json::parse(protectedLookup->body);
            EXPECT_EQ(protectedEstimate["slot_id"], 1)<<protectedEstimate;
            const auto completed=client.Post("/v1/chat/completions", miss.dump(), "application/json");
            ASSERT_TRUE(completed);
            ASSERT_EQ(completed->status, 200)<<completed->body;
            EXPECT_EQ(protectedEstimate["estimated_reusable_tokens"],
                nlohmann::json::parse(completed->body)["timings"]["cache_n"]);
        }
        InferenceScheduler::instance().shutdown();
        ASSERT_EQ(runtime.unloadModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
    }
}

TEST_F(LlamaThinkingHttpIntegrationTest, LookupMatchesRequestThinkingBudgetAndMeasuredCacheReuse)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(120);
    for(const std::optional<int> configured:{std::optional<int>(0), std::optional<int>()})
    {
        ASSERT_EQ(load(THINK_MODEL_NAME, configured), ErrorCode::Success);
        for(bool scheduled:{false, true})
        {
            if(scheduled)
                InferenceScheduler::instance().initialize({});
            for(bool enabled:{false, true})
            {
                SCOPED_TRACE("configured="+std::to_string(configured.value_or(-1))
                    +" scheduled="+std::to_string(scheduled)+" enabled="+std::to_string(enabled));
                CompletionRequest question=request(THINK_MODEL_NAME);
                question.enable_thinking=enabled;
                question.cache_prompt=true;
                question.max_tokens=0;
                nlohmann::json body=question;
                const httplib::Result warm=client.Post("/v1/chat/completions", body.dump(), "application/json");
                ASSERT_TRUE(warm);
                ASSERT_EQ(warm->status, 200)<<warm->body;
                if(scheduled)
                    InferenceScheduler::instance().shutdown();
                const httplib::Result lookup=client.Post("/v1/cache/lookup", body.dump(), "application/json");
                ASSERT_TRUE(lookup);
                ASSERT_EQ(lookup->status, 200)<<lookup->body;
                const nlohmann::json estimate=nlohmann::json::parse(lookup->body);
                ASSERT_EQ(estimate["status"], "estimated")<<estimate;
                EXPECT_EQ(estimate["prompt_tokens"], nlohmann::json::parse(warm->body)["usage"]["prompt_tokens"]);
                EXPECT_EQ(estimate["remaining_prompt_tokens"], 1);
                body["max_tokens"]=1;
                if(scheduled)
                    InferenceScheduler::instance().initialize({});
                const httplib::Result completion=client.Post("/v1/chat/completions", body.dump(), "application/json");
                ASSERT_TRUE(completion);
                ASSERT_EQ(completion->status, 200)<<completion->body;
                const nlohmann::json measured=nlohmann::json::parse(completion->body);
                EXPECT_EQ(estimate["prompt_tokens"], measured["usage"]["prompt_tokens"]);
                if(scheduled)
                {
                    ASSERT_TRUE(measured.contains("timings"))<<measured;
                    EXPECT_EQ(estimate["estimated_reusable_tokens"], measured["timings"]["cache_n"]);
                }
                else
                {
                    const std::vector<InferenceStats> history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
                    ASSERT_FALSE(history.empty());
                    EXPECT_EQ(estimate["estimated_reusable_tokens"], history.back().cachedPromptTokens);
                }
                EXPECT_EQ(ModelRuntime::instance().getActiveOptions(THINK_MODEL_NAME).reasoningBudget, configured);
                if(scheduled)
                {
                    InferenceScheduler::instance().shutdown();
                    InferenceScheduler::instance().initialize({});
                }
            }
            InferenceScheduler::instance().shutdown();
        }
    }
}

TEST_F(LlamaThinkingHttpIntegrationTest, SlowUnknownTemplateReturns400BeforeJsonOrSse)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ModelInfo unknown=ModelManager::instance().getModelInfo(THINK_MODEL_NAME).value();
    unknown.runtimeOptions.chatTemplate="{% for message in messages %}{{ message.content }}{% endfor %}"
        "{% if add_generation_prompt %}assistant: {% endif %}";
    ASSERT_TRUE(ModelManager::instance().removeModel(THINK_MODEL_NAME));
    ModelManager::instance().addModel(unknown);
    const std::shared_ptr<ThinkingLoadDelay> delay=std::make_shared<ThinkingLoadDelay>();
    spdlog::default_logger()->sinks().push_back(delay);
    struct RemoveDelay {
        std::shared_ptr<ThinkingLoadDelay> sink;
        ~RemoveDelay()
        {
            InferenceScheduler::instance().shutdown();
            std::vector<spdlog::sink_ptr> &sinks=spdlog::default_logger()->sinks();
            sinks.erase(std::remove(sinks.begin(), sinks.end(), sink), sinks.end());
        }
    } removeDelay{delay};
    for(bool scheduled:{false, true})
    {
        if(scheduled)
            InferenceScheduler::instance().initialize({});
        for(bool streaming:{false, true})
        {
            SCOPED_TRACE("scheduled="+std::to_string(scheduled)+" stream="+std::to_string(streaming));
            if(ModelRuntime::instance().getLlamaModel(THINK_MODEL_NAME))
                ASSERT_EQ(ModelRuntime::instance().unloadModel(THINK_MODEL_NAME), ErrorCode::Success);
            const int previousDelays=delay->delays.load();
            const std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
            const httplib::Result response=post(THINK_MODEL_NAME, streaming, false, 0);
            EXPECT_EQ(delay->delays.load(), previousDelays+1);
            EXPECT_GE(std::chrono::steady_clock::now()-start, std::chrono::milliseconds(2300));
            expectUnsupported(response);
            const httplib::Result omitted=post(THINK_MODEL_NAME, streaming, std::nullopt, 0);
            ASSERT_TRUE(omitted)<<omitted.error();
            EXPECT_EQ(omitted->status, 200)<<omitted->body;
        }
    }
}

TEST_F(LlamaThinkingHttpIntegrationTest, KnownNonReasoningTemplateRejectsOverridesAndKeepsOmitted)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    for(bool scheduled:{false, true})
    {
        if(scheduled)
            InferenceScheduler::instance().initialize({});
        for(bool streaming:{false, true})
        {
            SCOPED_TRACE("scheduled="+std::to_string(scheduled)+" stream="+std::to_string(streaming));
            for(bool enabled:{false, true})
                expectUnsupported(post(NOTHINK_MODEL_NAME, streaming, enabled, 0));
            const httplib::Result omitted=post(NOTHINK_MODEL_NAME, streaming, std::nullopt, 0);
            ASSERT_TRUE(omitted)<<omitted.error();
            EXPECT_EQ(omitted->status, 200)<<omitted->body;
        }
    }
}

TEST_F(LlamaThinkingHttpIntegrationTest, JsonAndSseHonorAlternatingOverridesWithoutChangingRuntime)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    for(const std::optional<int> configured:{std::optional<int>(), std::optional<int>(0)})
    {
        SCOPED_TRACE("configured budget="+std::to_string(configured.value_or(-1)));
        InferenceScheduler::instance().shutdown();
        ASSERT_EQ(load(THINK_MODEL_NAME, configured), ErrorCode::Success);
        const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
        for(bool scheduled:{false, true})
        {
            if(scheduled)
                InferenceScheduler::instance().initialize({});
            for(bool streaming:{false, true})
            {
                for(const std::optional<bool> enabled:{std::optional<bool>(false), std::optional<bool>(true),
                    std::optional<bool>()})
                {
                    SCOPED_TRACE("scheduled="+std::to_string(scheduled)+" stream="+std::to_string(streaming)
                        +" override="+(enabled.has_value()?(*enabled?"true":"false"):"omitted"));
                    std::unique_ptr<LogCapture> log;
                    if(!scheduled&&streaming)
                        log=std::make_unique<LogCapture>();
                    const httplib::Result response=post(THINK_MODEL_NAME, streaming, enabled);
                    ASSERT_TRUE(response)<<response.error();
                    ASSERT_EQ(response->status, 200)<<response->body;
                    std::string content, reasoning;
                    int tokens=0;
                    if(streaming)
                    {
                        EXPECT_NE(response->get_header_value("Content-Type").find("text/event-stream"), std::string::npos);
                        EXPECT_NE(response->body.find("data: [DONE]"), std::string::npos);
                        std::istringstream lines(response->body);
                        std::string line;
                        while(std::getline(lines, line))
                        {
                            if(line.rfind("data: ", 0)!=0||line=="data: [DONE]")
                                continue;
                            const nlohmann::json chunk=nlohmann::json::parse(line.substr(6));
                            if(chunk.contains("usage")&&chunk["usage"].is_object())
                                tokens=chunk["usage"].value("completion_tokens", 0);
                            if(!chunk["choices"].empty())
                            {
                                const nlohmann::json &delta=chunk["choices"][0]["delta"];
                                content+=delta.value("content", "");
                                reasoning+=delta.value("reasoning_content", "");
                            }
                        }
                    }
                    else
                    {
                        const nlohmann::json body=nlohmann::json::parse(response->body);
                        const nlohmann::json &message=body["choices"][0]["message"];
                        content=message.value("content", "");
                        reasoning=message.value("reasoning_content", "");
                        tokens=body["usage"].value("completion_tokens", 0);
                    }
                    EXPECT_NE(content.find("391"), std::string::npos)<<content;
                    EXPECT_EQ(content.find("think>"), std::string::npos)<<content;
                    EXPECT_EQ(content.find("<|"), std::string::npos)<<content;
                    const bool off=enabled.has_value()?!*enabled:configured==0;
                    if(scheduled||!streaming||off)
                        EXPECT_EQ(reasoning.empty(), off)<<reasoning;
                    if(!scheduled&&streaming)
                    {
                        // The string callback exposes final content only. Its log counts
                        // actual generated tokens, including reasoning and structural closure.
                        const std::string captured=log->text();
                        std::smatch count;
                        ASSERT_TRUE(std::regex_search(captured, count, std::regex("gen=([0-9]+) tokens")))
                            <<captured;
                        tokens=std::stoi(count[1]);
                    }
                    if(off)
                    {
                        EXPECT_GT(tokens, 0);
                        EXPECT_LT(tokens, 40);
                    }
                    else
                        EXPECT_GT(tokens, 40);
                    EXPECT_EQ(ModelRuntime::instance().getActiveOptions(THINK_MODEL_NAME).reasoningBudget, configured);
                    EXPECT_EQ(ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME), engine);
                }
            }
        }
    }
}

TEST_F(LlamaReasoningBudgetTest, TheBlocksTagsComeFromTheTemplate)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    std::shared_ptr<ChatSession> session=startSession(THINK_MODEL_NAME);
    ASSERT_NE(session, nullptr);
    EXPECT_TRUE(session->supportsThinking());
    EXPECT_EQ(session->thinkingStartTag(), "<think>");
}

TEST_F(LlamaReasoningBudgetTest, ZeroTurnsThinkingOffOnALoadedModel)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    CompletionResponse thinking=complete(THINK_MODEL_NAME);
    EXPECT_FALSE(thinking.reasoningContent.empty())<<thinking.text;

    // applied live: no reload between the two requests
    ASSERT_EQ(load(THINK_MODEL_NAME, 0), ErrorCode::Success);
    CompletionResponse off=complete(THINK_MODEL_NAME);
    EXPECT_TRUE(off.reasoningContent.empty())<<off.reasoningContent;
    EXPECT_EQ(off.text.find("</think>"), std::string::npos)<<off.text;
    EXPECT_NE(off.text.find("391"), std::string::npos)<<off.text;
    EXPECT_LT(off.usage.completion_tokens*4, thinking.usage.completion_tokens)
        <<"off: "<<off.usage.completion_tokens<<", unset: "<<thinking.usage.completion_tokens;

    EXPECT_EQ(stream(THINK_MODEL_NAME), off.text);
}

TEST_F(LlamaReasoningBudgetTest, ZeroTurnsThinkingOffOnTheSchedulerPath)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, 0), ErrorCode::Success);

    std::shared_ptr<InferenceJob> job=schedule(THINK_MODEL_NAME);
    EXPECT_EQ(job->result, ErrorCode::Success);
    EXPECT_TRUE(job->reply.reasoningContent.empty())<<job->resultText;
    EXPECT_EQ(job->reply.content.find("</think>"), std::string::npos)<<job->resultText;
    EXPECT_NE(job->reply.content.find("391"), std::string::npos)<<job->resultText;
    EXPECT_LT(job->completionTokens.load(), 40);
}

TEST_F(LlamaReasoningBudgetTest, RequestOverridesStayLocalAcrossDirectAndScheduledPaths)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    for(const std::optional<int> configured:{std::optional<int>(0), std::optional<int>(32), std::optional<int>()})
    {
        ASSERT_EQ(load(THINK_MODEL_NAME, configured), ErrorCode::Success);
        const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
        for(const std::optional<bool> enabled:{std::optional<bool>(), std::optional<bool>(false),
            std::optional<bool>(true), std::optional<bool>()})
        {
            SCOPED_TRACE("budget="+std::to_string(configured.value_or(-1))+
                ", override="+(enabled.has_value()?(*enabled?"true":"false"):"omitted"));
            CompletionRequest question=request(THINK_MODEL_NAME);
            question.max_tokens=2048;
            question.enable_thinking=enabled;
            question.cache_prompt=true;
            const bool off=enabled.has_value()?!*enabled:configured==0;
            // Issue #1121 tracks late tags after a short positive cap.
            const bool expectNoTags=off||configured!=32;
            CompletionResponse direct;
            ASSERT_EQ(ArbiterAI::instance().completion(question, direct), ErrorCode::Success);
            EXPECT_EQ(direct.reasoningContent.empty(), off)<<direct.reasoningContent;
            EXPECT_NE(direct.text.find("391"), std::string::npos)<<direct.text;
            if(expectNoTags)
                EXPECT_EQ(direct.text.find("think>"), std::string::npos)<<direct.text;
            if(off)
                EXPECT_LT(direct.usage.completion_tokens, 40);
            else if(configured==32)
                EXPECT_NEAR(tokenCount(THINK_MODEL_NAME, direct.reasoningContent), 32, 4);
            else
                EXPECT_GT(direct.usage.completion_tokens, 40);

            std::string streamed;
            ASSERT_EQ(ArbiterAI::instance().streamingCompletion(question,
                [&streamed](const std::string &chunk) { streamed+=chunk; }), ErrorCode::Success);
            EXPECT_NE(streamed.find("391"), std::string::npos)<<streamed;
            if(expectNoTags)
                EXPECT_EQ(streamed.find("think>"), std::string::npos)<<streamed;
            streamed.clear();
            ASSERT_EQ(ArbiterAI::instance().streamingCompletion(question,
                [&streamed](const std::string &chunk) { streamed+=chunk; }, []() {}), ErrorCode::Success);
            EXPECT_NE(streamed.find("391"), std::string::npos)<<streamed;
            if(expectNoTags)
                EXPECT_EQ(streamed.find("think>"), std::string::npos)<<streamed;

            InferenceScheduler &scheduler=InferenceScheduler::instance();
            if(!scheduler.isRunning())
                scheduler.initialize({});
            std::shared_ptr<InferenceJob> normal=scheduler.submit(question, false);
            CompletionRequest opposite=question;
            opposite.enable_thinking=off;
            // Queue both requests before either finishes to expose shared-state changes.
            std::shared_ptr<InferenceJob> interleaved=scheduler.submit(opposite, true);
            for(const std::shared_ptr<InferenceJob> &job:{normal, interleaved})
            {
                std::unique_lock<std::mutex> lock(job->completionMutex);
                ASSERT_TRUE(job->completionCv.wait_for(lock, std::chrono::minutes(5),
                    [&job]() { return job->complete.load(); }));
                ASSERT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
            }
            EXPECT_NE(normal->reply.content.find("391"), std::string::npos)<<normal->reply.content;
            if(expectNoTags)
                EXPECT_EQ(normal->reply.content.find("think>"), std::string::npos)<<normal->reply.content;
            EXPECT_EQ(normal->reply.reasoningContent.empty(), off);
            if(off)
                EXPECT_LT(normal->completionTokens.load(), 40);
            else if(configured==32)
                EXPECT_NEAR(tokenCount(THINK_MODEL_NAME, normal->reply.reasoningContent), 32, 4);
            EXPECT_EQ(normal->reasoningBudget, completionReasoningBudget(question, configured));
            EXPECT_EQ(interleaved->reasoningBudget, completionReasoningBudget(opposite, configured));
            ASSERT_NE(normal->chatSession, nullptr);
            ASSERT_NE(interleaved->chatSession, nullptr);
            EXPECT_EQ(normal->chatSession->generationPrompt().find("</think>")!=std::string::npos, off);
            EXPECT_EQ(interleaved->chatSession->generationPrompt().find("</think>")!=std::string::npos, !off);
            EXPECT_NE(normal->tokens, interleaved->tokens);
            EXPECT_EQ(interleaved->reply.reasoningContent.empty(), !off);
            std::string content, reasoning;
            ChatDelta delta;
            while(interleaved->channel->pop(delta, std::chrono::milliseconds(10)))
            {
                content+=delta.content;
                reasoning+=delta.reasoningContent;
                delta=ChatDelta();
            }
            EXPECT_EQ(content, interleaved->reply.content);
            EXPECT_EQ(reasoning, interleaved->reply.reasoningContent);
            EXPECT_NE(content.find("391"), std::string::npos)<<content;
            if(!off||configured!=32)
                EXPECT_EQ(content.find("think>"), std::string::npos)<<content;
            EXPECT_EQ(ModelRuntime::instance().getActiveOptions(THINK_MODEL_NAME).reasoningBudget, configured);
            EXPECT_EQ(ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME), engine);
        }
    }
}

TEST_F(LlamaReasoningBudgetTest, ExplicitOverridesRejectKnownNonReasoningTemplate)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    for(bool enabled:{false, true})
    {
        CompletionRequest question=request(NOTHINK_MODEL_NAME);
        question.enable_thinking=enabled;
        CompletionResponse response;
        EXPECT_EQ(ArbiterAI::instance().completion(question, response), ErrorCode::InvalidRequest);
        EXPECT_EQ(schedule(question)->result, ErrorCode::InvalidRequest);
    }
}

TEST_F(LlamaReasoningBudgetTest, ResponseCacheSeparatesOverridesAndChecksLoadedTemplate)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    const std::filesystem::path directory=test::configTestRoot()/"thinking-responses";
    ArbiterAI ai(true, directory, std::chrono::hours(1));
    ai.initialized=true;
    CacheManager cache(directory, std::chrono::hours(1));
    ChatConfig config;
    config.model=THINK_MODEL_NAME;
    config.enableCache=true;
    const ModelInfo model=ModelManager::instance().getModelInfo(THINK_MODEL_NAME).value();
    ChatClient client(config, std::make_shared<Llama>(), model);
    const std::filesystem::path clientDirectory=std::filesystem::temp_directory_path()
        /"arbiterai_cache"/client.getSessionId();
    CacheManager clientCache(clientDirectory, config.cacheTTL);
    for(const std::optional<bool> enabled:{std::optional<bool>(), std::optional<bool>(true), std::optional<bool>(false)})
    {
        CompletionRequest question=request(THINK_MODEL_NAME);
        question.enable_thinking=enabled;
        CompletionResponse cached{};
        cached.text=enabled.has_value()?(*enabled?"on":"off"):"default";
        cache.put(question, cached);
        clientCache.put(question, cached);
    }
    for(int pass=0; pass<2; ++pass)
    {
        SCOPED_TRACE(pass);
        for(const std::optional<bool> enabled:{std::optional<bool>(false), std::optional<bool>(true), std::optional<bool>()})
        {
            SCOPED_TRACE(enabled.has_value()?(*enabled?"true":"false"):"omitted");
            CompletionRequest question=request(THINK_MODEL_NAME);
            question.enable_thinking=enabled;
            const std::string expected=enabled.has_value()?(*enabled?"on":"off"):"default";
            const bool unsupported=pass==1&&enabled.has_value();
            CompletionResponse response;
            EXPECT_EQ(ai.completion(question, response),
                unsupported?ErrorCode::InvalidRequest:ErrorCode::Success);
            EXPECT_EQ(response.text, unsupported?"":expected);
            const std::vector<CompletionResponse> batch=ai.batchCompletion({question});
            ASSERT_EQ(batch.size(), 1u);
            EXPECT_EQ(batch.front().text, unsupported?"":expected);
            response={};
            EXPECT_EQ(client.completion(question, response),
                unsupported?ErrorCode::InvalidRequest:ErrorCode::Success);
            EXPECT_EQ(response.text, unsupported?"":expected);
        }
        if(pass==0)
        {
            RuntimeOptions unknown;
            unknown.chatTemplate="{% for message in messages %}{{ message.content }}{% endfor %}"
                "{% if add_generation_prompt %}assistant: {% endif %}";
            ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 4096, &unknown),
                ErrorCode::Success);
        }
    }
    clientCache.clear();
    std::filesystem::remove_all(clientDirectory);
}

TEST_F(LlamaReasoningBudgetTest, UnsupportedFormatsRejectBeforeLoadAndMultimodalPreparation)
{
    for(const std::string &mode:{"harmony", "think_tags"})
    {
        SCOPED_TRACE(mode);
        ModelInfo model;
        model.model="owned-unsupported-"+mode;
        model.provider="llama";
        model.apiFormat=mode;
        ModelManager::instance().addModel(model);
        for(bool enabled:{false, true})
        {
            CompletionRequest question=request(model.model);
            question.enable_thinking=enabled;
            Llama provider;
            CompletionResponse response;
            EXPECT_EQ(provider.completion(question, model, response), ErrorCode::InvalidRequest);
            EXPECT_NE(provider.lastErrorDetail().find("enable_thinking"), std::string::npos);
            EXPECT_EQ(provider.streamingCompletion(question, [](const std::string &) {}), ErrorCode::InvalidRequest);
            EXPECT_NE(provider.lastErrorDetail().find("enable_thinking"), std::string::npos);
            EXPECT_EQ(provider.streamingCompletion(question, [](const std::string &) {}, []() {}), ErrorCode::InvalidRequest);
            EXPECT_NE(provider.lastErrorDetail().find("enable_thinking"), std::string::npos);
            EXPECT_EQ(InferenceScheduler::instance().submit(question, true)->result, ErrorCode::InvalidRequest);
            EXPECT_FALSE(ModelRuntime::instance().getModelState(model.model).has_value());
            MultimodalPrompt multimodal;
            std::string formatted;
            EXPECT_EQ(provider.tokenizeMultimodalPrompt(nullptr, nullptr, question, model, 0,
                multimodal, formatted), ErrorCode::InvalidRequest);
            EXPECT_NE(provider.lastErrorDetail().find("enable_thinking"), std::string::npos)
                <<provider.lastErrorDetail();
        }
    }
}

TEST_F(LlamaReasoningBudgetTest, CapClosesTheBlockThenAnswers)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    const int cap=32;
    ASSERT_EQ(load(THINK_MODEL_NAME, cap), ErrorCode::Success);

    // the template's parser splits the capped block from the answer
    CompletionResponse capped=complete(THINK_MODEL_NAME);
    EXPECT_NEAR(tokenCount(THINK_MODEL_NAME, capped.reasoningContent), cap, 4)<<capped.reasoningContent;
    EXPECT_FALSE(capped.text.empty())<<capped.reasoningContent;
    EXPECT_EQ(capped.text.find("</think>"), std::string::npos)<<capped.text;

    // the forced end tag is counted: completion tokens are what the KV cache
    // holds beyond the prompt
    std::optional<std::vector<int32_t>> kv=ModelRuntime::instance().kvCacheTokens(THINK_MODEL_NAME);
    ASSERT_TRUE(kv.has_value());
    EXPECT_EQ(capped.usage.completion_tokens, static_cast<int>(kv->size())-capped.usage.prompt_tokens);

    EXPECT_EQ(stream(THINK_MODEL_NAME), capped.text);

    // the scheduler runs the other generation loop (runInferenceWithTokens)
    std::shared_ptr<InferenceJob> job=schedule(THINK_MODEL_NAME);
    EXPECT_EQ(job->reply.content, capped.text);
    EXPECT_EQ(job->reply.reasoningContent, capped.reasoningContent);
}

TEST_F(LlamaReasoningBudgetTest, TemplateMarkersAreTokenizedAsControlTokens)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    llama_model *model=ModelRuntime::instance().getLlamaModel(NOTHINK_MODEL_NAME);
    const llama_vocab *vocab=llama_model_get_vocab(model);
    llama_token imStart=0;
    ASSERT_EQ(llama_tokenize(vocab, "<|im_start|>", 12, &imStart, 1, false, true), 1);

    Llama llama;
    std::vector<int32_t> tokens;
    std::string formatted;
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(NOTHINK_MODEL_NAME);
    ASSERT_TRUE(info.has_value());
    ASSERT_EQ(llama.tokenizePrompt(model, request(NOTHINK_MODEL_NAME), *info, std::nullopt, tokens, formatted), ErrorCode::Success);
    EXPECT_NE(std::find(tokens.begin(), tokens.end(), imStart), tokens.end())<<formatted;

    CompletionResponse response=complete(NOTHINK_MODEL_NAME);
    EXPECT_EQ(response.text.find("<|im_end|>"), std::string::npos)<<response.text;
    EXPECT_NE(response.text.find("391"), std::string::npos)<<response.text;
}

TEST_F(LlamaReasoningBudgetTest, ATemplateWithoutAReasoningBlockIgnoresTheBudget)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    std::shared_ptr<ChatSession> session=startSession(NOTHINK_MODEL_NAME);
    ASSERT_NE(session, nullptr);
    EXPECT_FALSE(session->supportsThinking());
    CompletionResponse unset=complete(NOTHINK_MODEL_NAME);

    for(int budget:{0, 8})
    {
        ASSERT_EQ(load(NOTHINK_MODEL_NAME, budget), ErrorCode::Success);
        CompletionResponse response=complete(NOTHINK_MODEL_NAME);
        EXPECT_EQ(response.text, unset.text)<<"budget "<<budget;
        EXPECT_EQ(response.usage.prompt_tokens, unset.usage.prompt_tokens)<<"budget "<<budget;
        EXPECT_EQ(response.usage.completion_tokens, unset.usage.completion_tokens)<<"budget "<<budget;
    }
}

// #917: a template whose generation prompt already opens the block (as
// llama.cpp's bailing-think does). Qwen3's own template with "<think>\n" at the
// end of its generation prompt: the budget sampler starts counting at the
// first generated token, and budget 0 closes that block instead of nesting another.

class LlamaOpenBlockBudgetTest : public LlamaReasoningBudgetTest {
protected:
    ErrorCode loadOpenBlock(std::optional<int> budget)
    {
        std::ifstream file(std::string(ARBITERAI_TEST_DATA_DIR)+"/chatTemplates/Qwen-Qwen3-0.6B.jinja");
        std::stringstream text;
        text<<file.rdbuf();
        std::string jinja=text.str();
        const std::string assistant="{{- '<|im_start|>assistant\\n' }}";
        size_t at=jinja.find(assistant);
        EXPECT_NE(at, std::string::npos);
        jinja.replace(at, assistant.size(), "{{- '<|im_start|>assistant\\n<think>\\n' }}");

        RuntimeOptions options;
        options.chatTemplate=jinja;
        options.reasoningBudget=budget;
        return ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 4096, &options);
    }
};

TEST_F(LlamaOpenBlockBudgetTest, TheGenerationPromptOpensTheBlock)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadOpenBlock(std::nullopt), ErrorCode::Success);

    std::shared_ptr<ChatSession> session=startSession(THINK_MODEL_NAME);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->generationPrompt(), "<|im_start|>assistant\n<think>\n");
    EXPECT_TRUE(session->supportsThinking());

    // unlimited: the model thinks inside the block the prompt opened
    CompletionResponse response=complete(THINK_MODEL_NAME);
    EXPECT_GT(tokenCount(THINK_MODEL_NAME, response.reasoningContent), 40)<<response.reasoningContent;
    EXPECT_EQ(response.text.find("think>"), std::string::npos)<<response.text;
}

TEST_F(LlamaOpenBlockBudgetTest, ZeroClosesTheBlockThePromptOpened)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadOpenBlock(0), ErrorCode::Success);

    // the block the generation prompt opened is not nested in another
    std::shared_ptr<ChatSession> session=startSession(THINK_MODEL_NAME);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->generationPrompt(), "<|im_start|>assistant\n<think>\n");

    CompletionResponse off=complete(THINK_MODEL_NAME);
    EXPECT_TRUE(off.reasoningContent.find_first_not_of(" \n")==std::string::npos)<<off.reasoningContent;
    EXPECT_EQ(off.text.find("think>"), std::string::npos)<<off.text;
    EXPECT_NE(off.text.find("391"), std::string::npos)<<off.text;
    EXPECT_LT(off.usage.completion_tokens, 40);
}

TEST_F(LlamaOpenBlockBudgetTest, RequestFalseClosesTheExistingPrefixWithoutChangingDefault)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadOpenBlock(std::nullopt), ErrorCode::Success);
    CompletionRequest question=request(THINK_MODEL_NAME);
    question.enable_thinking=false;
    CompletionResponse off;
    ASSERT_EQ(ArbiterAI::instance().completion(question, off), ErrorCode::Success);
    EXPECT_EQ(off.reasoningContent.find_first_not_of(" \n"), std::string::npos)<<off.reasoningContent;
    EXPECT_EQ(off.text.find("think>"), std::string::npos)<<off.text;
    EXPECT_NE(off.text.find("391"), std::string::npos)<<off.text;
    EXPECT_LT(off.usage.completion_tokens, 40);
    std::shared_ptr<InferenceJob> job=schedule(question);
    ASSERT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
    ASSERT_NE(job->chatSession, nullptr);
    EXPECT_EQ(job->chatSession->generationPrompt(), "<|im_start|>assistant\n<think>\n");
    EXPECT_EQ(job->reply.content, off.text);
    EXPECT_LT(job->completionTokens.load(), 40);
    EXPECT_FALSE(ModelRuntime::instance().getActiveOptions(THINK_MODEL_NAME).reasoningBudget.has_value());
}

TEST_F(LlamaOpenBlockBudgetTest, TheCapCountsFromTheFirstGeneratedToken)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    const int cap=32;
    ASSERT_EQ(loadOpenBlock(cap), ErrorCode::Success);

    CompletionResponse capped=complete(THINK_MODEL_NAME);
    EXPECT_NEAR(tokenCount(THINK_MODEL_NAME, capped.reasoningContent), cap, 4)<<capped.reasoningContent;
    EXPECT_FALSE(capped.text.empty())<<capped.reasoningContent;
    EXPECT_EQ(capped.text.find("think>"), std::string::npos)<<capped.text;
}

// ─── chat templates on a real model ─────────────────────────────────────
// THINK_MODEL_PATH (Qwen3-0.6B): the GGUF's jinja template renders the prompt
// and its parser splits the <think> block into reasoning_content.

class LlamaChatTemplateTest : public LlamaReasoningBudgetTest {
protected:
    /// BUDGET_PROMPT with room for Qwen3's whole thought and the answer.
    CompletionRequest thinkRequest() const
    {
        CompletionRequest request=LlamaReasoningBudgetTest::request(THINK_MODEL_NAME);
        request.max_tokens=2048;
        request.cache_prompt=false; // the tests compare replies word for word
        return request;
    }

    CompletionResponse completeThinking()
    {
        CompletionResponse response;
        EXPECT_EQ(ArbiterAI::instance().completion(thinkRequest(), response), ErrorCode::Success);
        return response;
    }

    /// The deltas of a streaming job, as the server's SSE path reads them.
    std::vector<ChatDelta> streamJob(const CompletionRequest &request)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        if(!scheduler.isRunning())
            scheduler.initialize({});
        std::shared_ptr<InferenceJob> job=scheduler.submit(request, true);
        std::vector<ChatDelta> deltas;
        ChatDelta delta;
        while(job->channel->pop(delta, std::chrono::milliseconds(500)))
        {
            if(!delta.empty())
                deltas.push_back(delta);
            delta=ChatDelta();
        }
        EXPECT_EQ(job->channel->getResult(), ErrorCode::Success);
        return deltas;
    }
};

TEST_F(LlamaChatTemplateTest, ThinkingArrivesAsReasoningContent)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    CompletionResponse response=completeThinking();
    EXPECT_FALSE(response.reasoningContent.empty());
    EXPECT_EQ(response.reasoningContent.find("<think>"), std::string::npos)<<response.reasoningContent;
    EXPECT_EQ(response.text.find("think>"), std::string::npos)<<response.text;
    EXPECT_NE(response.text.find("391"), std::string::npos)<<response.text;

    std::shared_ptr<InferenceJob> job=schedule(thinkRequest());
    EXPECT_NE(job->resultText.find("</think>"), std::string::npos)<<"the raw reply: "<<job->resultText;
    EXPECT_EQ(job->reply.reasoningContent, response.reasoningContent);
    EXPECT_EQ(job->reply.content, response.text);
}

TEST_F(LlamaChatTemplateTest, StreamedThinkingArrivesAsReasoningDeltas)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    CompletionResponse whole=completeThinking();

    std::vector<ChatDelta> deltas=streamJob(thinkRequest());
    std::string reasoning, content;
    int reasoningDeltas=0;
    size_t firstContent=deltas.size();
    for(size_t i=0; i<deltas.size(); ++i)
    {
        reasoning+=deltas[i].reasoningContent;
        content+=deltas[i].content;
        if(!deltas[i].reasoningContent.empty())
            ++reasoningDeltas;
        if(!deltas[i].content.empty()&&firstContent==deltas.size())
            firstContent=i;
    }
    EXPECT_GT(reasoningDeltas, 10)<<"the reasoning is streamed as it is generated";
    EXPECT_EQ(reasoning, whole.reasoningContent);
    EXPECT_EQ(content, whole.text);
    ASSERT_LT(firstContent, deltas.size());
    EXPECT_TRUE(deltas[firstContent].reasoningContent.empty()&&firstContent>0&&!deltas[0].reasoningContent.empty())
        <<"the reasoning comes first";
}

namespace
{

ToolDefinition cityTool(const std::string &name, const std::string &description)
{
    ToolDefinition tool;
    tool.name=name;
    tool.description=description;
    tool.parametersSchema={
        {"type", "object"},
        {"properties", {{"city", {{"type", "string"}, {"description", "The city's name"}}}}},
        {"required", {"city"}}
    };
    return tool;
}

const std::string WEATHER_PROMPT="What is the weather in Paris right now?";

} // namespace

class LlamaToolCallTest : public LlamaChatTemplateTest {
protected:
    void SetUp() override
    {
        LlamaChatTemplateTest::SetUp();
        if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
            GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
        ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    }

    CompletionRequest toolRequest(const std::string &prompt, std::optional<std::string> toolChoice=std::nullopt) const
    {
        CompletionRequest request=thinkRequest();
        request.messages={{"user", prompt}};
        request.tools=std::vector<ToolDefinition>{cityTool("get_weather", "Get the current weather of a city"),
            cityTool("get_traffic", "Get the current road traffic of a city")};
        request.tool_choice=toolChoice;
        request.cache_prompt=false; // the tests compare replies word for word
        return request;
    }

    CompletionResponse completeRequest(const CompletionRequest &request)
    {
        CompletionResponse response;
        EXPECT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::Success);
        return response;
    }

    static bool asksForParis(const ToolCall &call)
    {
        return call.arguments.is_object()&&call.arguments.contains("city")&&call.arguments["city"].is_string()
            &&call.arguments["city"].get<std::string>().find("Paris")!=std::string::npos;
    }
};

TEST_F(LlamaToolCallTest, ToolsGiveToolCallsWithParsedArguments)
{
    CompletionResponse response=completeRequest(toolRequest(WEATHER_PROMPT));
    ASSERT_EQ(response.toolCalls.size(), 1u)<<response.text;
    EXPECT_EQ(response.toolCalls[0].name, "get_weather");
    EXPECT_TRUE(asksForParis(response.toolCalls[0]))<<response.toolCalls[0].arguments.dump();
    EXPECT_EQ(response.toolCalls[0].id.rfind("call_", 0), 0u)<<response.toolCalls[0].id;
    EXPECT_EQ(response.finishReason, "tool_calls");
    EXPECT_EQ(response.text.find("<tool_call>"), std::string::npos)<<response.text;

    std::shared_ptr<InferenceJob> job=schedule(toolRequest(WEATHER_PROMPT));
    ASSERT_EQ(job->reply.toolCalls.size(), 1u)<<job->resultText;
    EXPECT_EQ(job->reply.toolCalls[0].name, "get_weather");
    EXPECT_EQ(job->reply.toolCalls[0].arguments, response.toolCalls[0].arguments);
    EXPECT_EQ(job->finishReason, "tool_calls");
}

TEST_F(LlamaToolCallTest, AStreamedToolCallIsNamedOnceThenItsArguments)
{
    CompletionResponse whole=completeRequest(toolRequest(WEATHER_PROMPT));
    ASSERT_EQ(whole.toolCalls.size(), 1u)<<whole.text;

    std::vector<ChatDelta> deltas=streamJob(toolRequest(WEATHER_PROMPT));
    std::vector<ChatDelta> calls;
    for(const ChatDelta &delta:deltas)
    {
        if(delta.toolCallIndex.has_value())
            calls.push_back(delta);
    }
    ASSERT_FALSE(calls.empty());
    EXPECT_EQ(calls.front().toolCallName, "get_weather");
    EXPECT_EQ(calls.front().toolCallId.rfind("call_", 0), 0u)<<calls.front().toolCallId;

    std::string arguments;
    for(size_t i=0; i<calls.size(); ++i)
    {
        EXPECT_EQ(calls[i].toolCallIndex, 0u);
        if(i>0)
            EXPECT_TRUE(calls[i].toolCallName.empty()&&calls[i].toolCallId.empty())<<"delta "<<i<<" names the call again";
        arguments+=calls[i].toolCallArguments;
    }
    EXPECT_EQ(nlohmann::json::parse(arguments, nullptr, false), whole.toolCalls[0].arguments)<<arguments;
}

TEST_F(LlamaToolCallTest, ToolChoiceNoneAnswersWithoutACall)
{
    CompletionResponse response=completeRequest(toolRequest(WEATHER_PROMPT, "none"));
    EXPECT_TRUE(response.toolCalls.empty())<<response.toolCalls.size()<<" calls";
    EXPECT_FALSE(response.text.empty());
    EXPECT_EQ(response.text.find("<tool_call>"), std::string::npos)<<response.text;
    EXPECT_NE(response.finishReason, "tool_calls");
}

// required, as llama-server's (and OpenAI's) allows some content before the
// calls, but the reply cannot end without one: Qwen3-0.6B, which answers this
// itself with auto, then never stops talking and runs to max_tokens.
TEST_F(LlamaToolCallTest, ToolChoiceRequiredKeepsTheReplyFromEndingWithoutACall)
{
    const std::string question="Is Paris a nice city?";
    CompletionRequest request=toolRequest(question, "auto");
    request.max_tokens=600;
    CompletionResponse automatic=completeRequest(request);
    EXPECT_TRUE(automatic.toolCalls.empty())<<"the model calls a tool unasked: "<<automatic.toolCalls[0].name;
    EXPECT_EQ(automatic.finishReason, "stop");

    request.tool_choice="required";
    CompletionResponse required=completeRequest(request);
    if(required.toolCalls.empty())
        EXPECT_EQ(required.finishReason, "length")<<"the reply ended without a tool call: "<<required.text;
    else
        EXPECT_EQ(required.finishReason, "tool_calls");
    EXPECT_NE(required.finishReason, "stop");
}

TEST_F(LlamaToolCallTest, ANamedToolChoiceCallsThatTool)
{
    CompletionResponse automatic=completeRequest(toolRequest(WEATHER_PROMPT));
    ASSERT_EQ(automatic.toolCalls.size(), 1u);
    ASSERT_EQ(automatic.toolCalls[0].name, "get_weather")<<"unconstrained, the model asks for the weather";

    CompletionResponse named=completeRequest(toolRequest(WEATHER_PROMPT, "get_traffic"));
    ASSERT_EQ(named.toolCalls.size(), 1u)<<named.text;
    EXPECT_EQ(named.toolCalls[0].name, "get_traffic");
    EXPECT_TRUE(asksForParis(named.toolCalls[0]))<<named.toolCalls[0].arguments.dump();

    // the server keeps OpenAI's object form as its JSON text
    CompletionResponse object=completeRequest(toolRequest(WEATHER_PROMPT,
        nlohmann::json({{"type", "function"}, {"function", {{"name", "get_traffic"}}}}).dump()));
    ASSERT_EQ(object.toolCalls.size(), 1u)<<object.text;
    EXPECT_EQ(object.toolCalls[0].name, "get_traffic");
}

TEST_F(LlamaToolCallTest, AToolChoiceNamingNoToolIsRefused)
{
    CompletionResponse response;
    EXPECT_EQ(ArbiterAI::instance().completion(toolRequest(WEATHER_PROMPT, "get_time"), response), ErrorCode::InvalidRequest);
}

TEST_F(LlamaToolCallTest, AToolChoiceNameThatIsNotAStringIsRefused)
{
    CompletionRequest request=toolRequest(WEATHER_PROMPT, R"({"type":"function","function":{"name":123}})");
    CompletionResponse response;
    EXPECT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::InvalidRequest);

    std::shared_ptr<InferenceJob> job=schedule(request);
    EXPECT_EQ(job->result, ErrorCode::InvalidRequest);
}

TEST_F(LlamaToolCallTest, ToolsWithoutABudgetKeepTheGrammarOffInsideTheReasoningBlock)
{
    CompletionRequest request=toolRequest(WEATHER_PROMPT);
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(THINK_MODEL_NAME);
    ASSERT_TRUE(info.has_value());
    llama_model *model=ModelRuntime::instance().getLlamaModel(THINK_MODEL_NAME);
    RuntimeOptions options=ModelRuntime::instance().getActiveOptions(THINK_MODEL_NAME);
    ASSERT_FALSE(options.reasoningBudget.has_value());

    Llama llama;
    std::vector<int32_t> tokens;
    std::string formatted;
    std::shared_ptr<ChatSession> session;
    ASSERT_EQ(llama.tokenizePrompt(model, request, *info, options.reasoningBudget, tokens, formatted, &session), ErrorCode::Success);
    ASSERT_NE(session, nullptr);

    // the reasoning-budget sampler tracks the block that suppresses the lazy
    // tool-call grammar: inside <think> it can be forced, so it exists
    LlamaSampler sampler(model, request, options, session.get(), options.reasoningBudget);
    ASSERT_TRUE(sampler.valid())<<sampler.error();
    const llama_vocab *vocab=llama_model_get_vocab(model);
    llama_token think;
    ASSERT_EQ(llama_tokenize(vocab, "<think>", 7, &think, 1, false, true), 1);
    sampler.accept(think, true);
    EXPECT_TRUE(sampler.forceReasoningEnd());
}

// ─── structured output on a real model ──────────────────────────────────
// THINK_MODEL_PATH (Qwen3-0.6B): response_format, json_schema and grammar
// become the sampler's grammar.

namespace
{

/// A schema unrelated to the question, so the model cannot follow it unconstrained.
nlohmann::json codeSchema()
{
    return {
        {"type", "object"},
        {"properties", {
            {"zx_code", {{"type", "string"}, {"enum", {"ALPHA-7", "OMEGA-3"}}}},
            {"count", {{"type", "integer"}, {"minimum", 100}, {"maximum", 200}}}
        }},
        {"required", {"zx_code", "count"}},
        {"additionalProperties", false}
    };
}

/// Whether \p text is a JSON object codeSchema() accepts.
bool followsCodeSchema(const std::string &text)
{
    nlohmann::json value=nlohmann::json::parse(text, nullptr, false);
    if(!value.is_object()||value.size()!=2||!value.contains("zx_code")||!value.contains("count"))
        return false;
    const nlohmann::json &code=value["zx_code"];
    const nlohmann::json &count=value["count"];
    return code.is_string()&&(code=="ALPHA-7"||code=="OMEGA-3")
        &&count.is_number_integer()&&count.get<int>()>=100&&count.get<int>()<=200;
}

} // namespace

class LlamaStructuredOutputTest : public LlamaChatTemplateTest {
protected:
    void SetUp() override
    {
        LlamaChatTemplateTest::SetUp();
        if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
            GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
        ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    }

    CompletionRequest ask(const std::string &prompt) const
    {
        CompletionRequest request=thinkRequest();
        request.messages={{"user", prompt}};
        request.cache_prompt=false; // the tests compare replies word for word
        return request;
    }

    CompletionResponse completeRequest(const CompletionRequest &request)
    {
        CompletionResponse response;
        EXPECT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::Success);
        return response;
    }
};

TEST_F(LlamaStructuredOutputTest, JsonObjectOutputAlwaysParses)
{
    for(const std::string prompt:{"Describe a cat.", "List three fruits.", "What is 17 times 23?"})
    {
        CompletionRequest request=ask(prompt);
        request.response_format=nlohmann::json{{"type", "json_object"}};
        CompletionResponse response=completeRequest(request);
        nlohmann::json value=nlohmann::json::parse(response.text, nullptr, false);
        EXPECT_TRUE(value.is_object())<<prompt<<": "<<response.text;
    }
}

TEST_F(LlamaStructuredOutputTest, JsonSchemaOutputFollowsASchemaTheModelWouldNot)
{
    const std::string prompt="Name a fruit.";
    CompletionResponse free=completeRequest(ask(prompt));
    ASSERT_FALSE(followsCodeSchema(free.text))<<"the model follows the schema unconstrained: "<<free.text;

    CompletionRequest request=ask(prompt);
    request.response_format=nlohmann::json{{"type", "json_schema"},
        {"json_schema", {{"name", "code"}, {"schema", codeSchema()}}}};
    CompletionResponse constrained=completeRequest(request);
    EXPECT_TRUE(followsCodeSchema(constrained.text))<<constrained.text;

    // llama-server's top-level json_schema, through the scheduler
    CompletionRequest direct=ask(prompt);
    direct.json_schema=codeSchema();
    std::shared_ptr<InferenceJob> job=schedule(direct);
    EXPECT_TRUE(followsCodeSchema(job->reply.content))<<job->resultText;
}

TEST_F(LlamaStructuredOutputTest, StreamedSchemaOutputJoinsToTheSameObject)
{
    CompletionRequest request=ask("Name a fruit.");
    request.json_schema=codeSchema();
    CompletionResponse whole=completeRequest(request);
    ASSERT_TRUE(followsCodeSchema(whole.text))<<whole.text;

    std::string content;
    for(const ChatDelta &delta:streamJob(request))
        content+=delta.content;
    EXPECT_EQ(content, whole.text);
}

TEST_F(LlamaStructuredOutputTest, ARawGrammarConstrainsTheReply)
{
    const std::string prompt="Is the sky green? Explain your answer at length.";
    CompletionResponse free=completeRequest(ask(prompt));
    ASSERT_NE(free.text, "yes");
    ASSERT_NE(free.text, "no");

    CompletionRequest request=ask(prompt);
    request.grammar="root ::= \"yes\" | \"no\"";
    CompletionResponse constrained=completeRequest(request);
    EXPECT_TRUE(constrained.text=="yes"||constrained.text=="no")<<constrained.text;
}

TEST_F(LlamaStructuredOutputTest, ConflictingConstraintsAreRefused)
{
    CompletionResponse response;

    CompletionRequest unknownType=ask("hi");
    unknownType.response_format=nlohmann::json{{"type", "xml"}};
    EXPECT_EQ(ArbiterAI::instance().completion(unknownType, response), ErrorCode::InvalidRequest);

    CompletionRequest both=ask("hi");
    both.json_schema=codeSchema();
    both.grammar="root ::= \"yes\"";
    EXPECT_EQ(ArbiterAI::instance().completion(both, response), ErrorCode::InvalidRequest);

    CompletionRequest withTools=ask("hi");
    withTools.response_format=nlohmann::json{{"type", "json_object"}};
    withTools.tools=std::vector<ToolDefinition>{cityTool("get_weather", "Get the current weather of a city")};
    EXPECT_EQ(ArbiterAI::instance().completion(withTools, response), ErrorCode::InvalidRequest);
}

TEST_F(LlamaStructuredOutputTest, AGrammarThatDoesNotParseIsRefused)
{
    CompletionRequest request=ask("hi");
    request.grammar="root ::= (";
    CompletionResponse response;
    EXPECT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::InvalidRequest);

    std::shared_ptr<InferenceJob> job=schedule(request);
    EXPECT_EQ(job->result, ErrorCode::InvalidRequest);
}

TEST_F(LlamaStructuredOutputTest, AResponseFormatTypeThatIsNotAStringIsRefused)
{
    CompletionRequest request=ask("hi");
    request.response_format=nlohmann::json{{"type", 1}};
    CompletionResponse response;
    EXPECT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::InvalidRequest);

    std::shared_ptr<InferenceJob> job=schedule(request);
    EXPECT_EQ(job->result, ErrorCode::InvalidRequest);
}

// ─── gpt-oss: the chat template against api_format harmony ──────────────
// GPTOSS_MODEL_PATH: unsloth gpt-oss-20b-Q4_K_M.gguf (the default config's
// Q4_K_M variant; huggingface.co/unsloth/gpt-oss-20b-GGUF, sha256
// c27536640e410032865dc68781d80a08b98f8db5e93575919af8ccc0568aeb4f; at 11.6 GB
// it is over mm ref's size limit). The same prompts, once through the GGUF's
// template and once through api_format harmony, must give the same answer and
// the same tool call.

class LlamaGptOssTemplateTest : public LlamaChatTemplateTest {
protected:
    static constexpr const char *TEMPLATE_NAME="gpt-oss-template-test";
    static constexpr const char *HARMONY_NAME="gpt-oss-harmony-test";

    void SetUp() override
    {
        LlamaChatTemplateTest::SetUp();
        std::filesystem::path file=modelFileFromEnv("GPTOSS_MODEL_PATH");
        if(file.empty())
            GTEST_SKIP()<<"GPTOSS_MODEL_PATH not set or file missing";
        ASSERT_TRUE(registerModelFile(file, TEMPLATE_NAME, "Q4_K_M", {{"max_output_tokens", 8192}}));
        ASSERT_TRUE(registerModelFile(file, HARMONY_NAME, "Q4_K_M", {{"max_output_tokens", 8192}, {"api_format", "harmony"}}));
    }

    /// Runs \p request on \p name alone (the other model is unloaded first).
    std::shared_ptr<InferenceJob> run(const std::string &name, CompletionRequest request)
    {
        ModelRuntime::instance().unloadModel(name==TEMPLATE_NAME?HARMONY_NAME:TEMPLATE_NAME);
        EXPECT_EQ(ArbiterAI::instance().loadModel(name, "Q4_K_M", 8192), ErrorCode::Success);
        request.model=name;
        request.max_tokens=2048;
        std::shared_ptr<InferenceJob> job=schedule(request);
        EXPECT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
        std::cout<<"GPTOSS "<<name<<" raw: "<<job->resultText<<std::endl;
        return job;
    }

    static CompletionRequest weatherRequest()
    {
        CompletionRequest request;
        request.temperature=0.0;
        request.messages={{"user", WEATHER_PROMPT}};
        request.tools=std::vector<ToolDefinition>{cityTool("get_weather", "Get the current weather of a city")};
        request.cache_prompt=false; // the tests compare replies word for word
        return request;
    }
};

TEST_F(LlamaGptOssTemplateTest, ReasoningAndAnswerMatchHarmony)
{
    CompletionRequest request;
    request.temperature=0.0;
    request.messages={{"user", BUDGET_PROMPT}};

    std::shared_ptr<InferenceJob> templated=run(TEMPLATE_NAME, request);
    EXPECT_FALSE(templated->reply.reasoningContent.empty())<<templated->resultText;
    EXPECT_NE(templated->reply.content.find("391"), std::string::npos)<<templated->resultText;
    EXPECT_EQ(templated->reply.content.find("<|"), std::string::npos)<<templated->reply.content;
    EXPECT_EQ(templated->reply.reasoningContent.find("<|"), std::string::npos)<<templated->reply.reasoningContent;

    // harmony keeps the raw channels for routes.cpp's parser: the same
    // analysis (reasoning) and final answer
    std::shared_ptr<InferenceJob> harmony=run(HARMONY_NAME, request);
    const std::string &raw=harmony->resultText;
    size_t finalAt=raw.find("<|channel|>final<|message|>");
    ASSERT_NE(raw.find("<|channel|>analysis<|message|>"), std::string::npos)<<raw;
    ASSERT_NE(finalAt, std::string::npos)<<raw;
    EXPECT_NE(raw.find("391", finalAt), std::string::npos)<<raw;
}

TEST_F(LlamaGptOssTemplateTest, ToolCallMatchesHarmony)
{
    std::shared_ptr<InferenceJob> templated=run(TEMPLATE_NAME, weatherRequest());
    ASSERT_EQ(templated->reply.toolCalls.size(), 1u)<<templated->resultText;
    EXPECT_EQ(templated->reply.toolCalls[0].name, "get_weather");
    EXPECT_EQ(templated->reply.toolCalls[0].arguments.value("city", std::string()).find("Paris"), 0u)
        <<templated->reply.toolCalls[0].arguments.dump();
    EXPECT_EQ(templated->reply.toolCalls[0].id.rfind("call_", 0), 0u);
    EXPECT_FALSE(templated->reply.reasoningContent.empty());
    EXPECT_EQ(templated->finishReason, "tool_calls");

    std::shared_ptr<InferenceJob> harmony=run(HARMONY_NAME, weatherRequest());
    const std::string &raw=harmony->resultText;
    size_t call=raw.find("to=functions.get_weather");
    ASSERT_NE(call, std::string::npos)<<raw;
    size_t message=raw.find("<|message|>", call);
    ASSERT_NE(message, std::string::npos)<<raw;
    std::string arguments=raw.substr(message+11, raw.find("<|call|>", message)-message-11);
    EXPECT_EQ(nlohmann::json::parse(arguments, nullptr, false), templated->reply.toolCalls[0].arguments)<<arguments;
}

TEST_F(LlamaGptOssTemplateTest, StreamedDeltasJoinToTheWholeReply)
{
    std::shared_ptr<InferenceJob> whole=run(TEMPLATE_NAME, weatherRequest());
    ASSERT_EQ(whole->reply.toolCalls.size(), 1u)<<whole->resultText;

    CompletionRequest request=weatherRequest();
    request.model=TEMPLATE_NAME;
    request.max_tokens=2048;
    std::string reasoning, arguments, name;
    for(const ChatDelta &delta:streamJob(request))
    {
        reasoning+=delta.reasoningContent;
        arguments+=delta.toolCallArguments;
        name+=delta.toolCallName;
    }
    EXPECT_EQ(reasoning, whole->reply.reasoningContent);
    EXPECT_EQ(name, "get_weather");
    EXPECT_EQ(nlohmann::json::parse(arguments, nullptr, false), whole->reply.toolCalls[0].arguments)<<arguments;
}

// api_format think_tags: the template renders the prompt, and the reply is
// split on <think> tags instead of by the template's parser.
TEST_F(LlamaChatTemplateTest, TheThinkTagsOverrideSplitsTheReplyOnItsTags)
{
    std::filesystem::path file=modelFileFromEnv("THINK_MODEL_PATH");
    if(file.empty())
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    const std::string name="think-tags-test";
    ASSERT_TRUE(registerModelFile(file, name, "test", {{"api_format", "think_tags"}}));
    ASSERT_EQ(ArbiterAI::instance().loadModel(name, "test", 4096), ErrorCode::Success);
    EXPECT_EQ(startSession(name), nullptr)<<"the override parses without the template's session";

    CompletionRequest request=thinkRequest();
    request.model=name;
    CompletionResponse response;
    ASSERT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::Success);
    EXPECT_GT(tokenCount(name, response.reasoningContent), 40)<<response.text;
    EXPECT_EQ(response.text.find("think>"), std::string::npos)<<response.text;
    EXPECT_NE(response.text.find("391"), std::string::npos)<<response.text;

    std::string reasoning, content;
    int reasoningDeltas=0;
    for(const ChatDelta &delta:streamJob(request))
    {
        reasoning+=delta.reasoningContent;
        content+=delta.content;
        reasoningDeltas+=delta.reasoningContent.empty()?0:1;
    }
    EXPECT_GT(reasoningDeltas, 10);
    EXPECT_EQ(reasoning.find("think>"), std::string::npos)<<reasoning;
    EXPECT_NE(content.find("391"), std::string::npos)<<content;
}

TEST_F(LlamaChatTemplateTest, AConfigChatTemplateRendersThePrompt)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.chatTemplate="{% for message in messages %}<|im_start|>{{ message.role }}\nQ: {{ message.content }}<|im_end|>\n{% endfor %}"
        "{% if add_generation_prompt %}<|im_start|>assistant\n<think>\n\n</think>\n\n{% endif %}";
    ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 4096, &options), ErrorCode::Success);

    llama_model *model=ModelRuntime::instance().getLlamaModel(THINK_MODEL_NAME);
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(THINK_MODEL_NAME);
    ASSERT_TRUE(info.has_value());
    Llama llama;
    std::vector<int32_t> tokens;
    std::string formatted;
    ASSERT_EQ(llama.tokenizePrompt(model, request(THINK_MODEL_NAME), *info, std::nullopt, tokens, formatted), ErrorCode::Success);
    EXPECT_EQ(formatted, "<|im_start|>user\nQ: "+BUDGET_PROMPT+"<|im_end|>\n<|im_start|>assistant\n<think>\n\n</think>\n\n");

    // the config's template closes the block, so the model answers without thinking
    CompletionResponse response=complete(THINK_MODEL_NAME);
    EXPECT_TRUE(response.reasoningContent.empty())<<response.reasoningContent;
    EXPECT_NE(response.text.find("391"), std::string::npos)<<response.text;
}

TEST_F(LlamaChatTemplateTest, AChatTemplateThatDoesNotCompileRefusesTheLoad)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.chatTemplate="{% for message in messages %}";
    EXPECT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 4096, &options), ErrorCode::ModelLoadError);

    LoadErrorDetail detail=ModelRuntime::instance().getLastLoadError();
    EXPECT_EQ(detail.reason, LoadFailureReason::UnsupportedOption);
    EXPECT_NE(detail.summary.find("chat_template"), std::string::npos)<<detail.summary;
    EXPECT_EQ(ModelRuntime::instance().getLlamaModel(THINK_MODEL_NAME), nullptr);
}

// ─── sampling on a real model ────────────────────────────────────────────
// NOTHINK_MODEL_PATH (Qwen2.5-1.5B-Instruct): temperature and seed must reach
// the sampler on both generation loops.

static const std::string SAMPLING_PROMPT="Write one sentence about a cat.";

class LlamaSamplingTest : public LlamaReasoningBudgetTest {
protected:
    CompletionRequest samplingRequest(double temperature, int64_t seed) const
    {
        CompletionRequest request;
        request.model=NOTHINK_MODEL_NAME;
        request.max_tokens=24;
        request.temperature=temperature;
        request.seed=seed;
        request.messages={{"user", SAMPLING_PROMPT}};
        request.cache_prompt=false; // the tests compare replies word for word
        return request;
    }

    std::string complete(double temperature, int64_t seed)
    {
        CompletionResponse response;
        EXPECT_EQ(ArbiterAI::instance().completion(samplingRequest(temperature, seed), response), ErrorCode::Success);
        return response.text;
    }

    /// A fresh ChatClient per call: it copies the request's seed into the
    /// request it builds.
    std::string chat(double temperature, int64_t seed)
    {
        ChatConfig config;
        config.model=NOTHINK_MODEL_NAME;
        std::shared_ptr<ChatClient> client=ArbiterAI::instance().createChatClient(config);
        CompletionRequest request=samplingRequest(temperature, seed);
        CompletionResponse response;
        EXPECT_EQ(client->completion(request, response), ErrorCode::Success);
        return response.text;
    }

    std::string scheduled(double temperature, int64_t seed)
    {
        std::shared_ptr<InferenceJob> job=schedule(samplingRequest(temperature, seed));
        EXPECT_EQ(job->result, ErrorCode::Success);
        return job->resultText;
    }
};

TEST_F(LlamaSamplingTest, SeedsGiveDifferentCompletionsAtTemperatureOne)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    std::set<std::string> direct;
    std::set<std::string> viaChatClient;
    std::set<std::string> viaScheduler;
    for(int64_t seed:{1, 2, 3, 4, 5})
    {
        direct.insert(complete(1.0, seed));
        viaChatClient.insert(chat(1.0, seed));
        viaScheduler.insert(scheduled(1.0, seed));
    }
    EXPECT_GE(direct.size(), 2u)<<*direct.begin();
    EXPECT_GE(viaChatClient.size(), 2u)<<*viaChatClient.begin();
    EXPECT_GE(viaScheduler.size(), 2u)<<*viaScheduler.begin();
}

TEST_F(LlamaSamplingTest, SameSeedGivesSameCompletion)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    EXPECT_EQ(complete(1.0, 42), complete(1.0, 42));
    EXPECT_EQ(chat(1.0, 42), complete(1.0, 42));
    EXPECT_EQ(scheduled(1.0, 42), scheduled(1.0, 42));
}

TEST_F(LlamaSamplingTest, TemperatureZeroIgnoresTheSeed)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    const std::string greedy=complete(0.0, 1);
    for(int64_t seed:{2, 3, 4})
    {
        EXPECT_EQ(complete(0.0, seed), greedy)<<"seed "<<seed;
        EXPECT_EQ(scheduled(0.0, seed), greedy)<<"seed "<<seed;
    }
}

// ─── llama-server's sampling fields ──────────────────────────────────────
// NOTHINK_MODEL_PATH (Qwen2.5-1.5B-Instruct): each field changes what the
// sampler picks, on both generation loops.

static const std::string REPETITION_PROMPT="Write the sentence \"the cat sat on the mat\" thirty times on one line, separated by commas.";
static const std::string REPEATED_PHRASE="the cat sat on the mat";

class LlamaSamplingFieldsTest : public LlamaSamplingTest {
protected:
    void SetUp() override
    {
        LlamaSamplingTest::SetUp();
        if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
            GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
        ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    }

    CompletionResponse completeRequest(const CompletionRequest &request)
    {
        CompletionResponse response;
        EXPECT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::Success);
        return response;
    }

    std::string chatRequest(const CompletionRequest &request)
    {
        ChatConfig config;
        config.model=NOTHINK_MODEL_NAME;
        std::shared_ptr<ChatClient> client=ArbiterAI::instance().createChatClient(config);
        CompletionRequest copy=request;
        CompletionResponse response;
        EXPECT_EQ(client->completion(copy, response), ErrorCode::Success);
        return response.text;
    }

    std::string scheduledRequest(const CompletionRequest &request)
    {
        std::shared_ptr<InferenceJob> job=schedule(request);
        EXPECT_EQ(job->result, ErrorCode::Success);
        return job->resultText;
    }

    CompletionRequest repetitionRequest() const
    {
        CompletionRequest request=samplingRequest(0.0, 1);
        request.max_tokens=200;
        request.messages={{"user", REPETITION_PROMPT}};
        request.cache_prompt=false; // the tests compare replies word for word
        return request;
    }

    static int occurrences(const std::string &text, const std::string &phrase)
    {
        std::string lower=text;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
        int count=0;
        for(size_t at=lower.find(phrase); at!=std::string::npos; at=lower.find(phrase, at+phrase.size()))
            ++count;
        return count;
    }
};

TEST_F(LlamaSamplingFieldsTest, TopKOneMatchesTemperatureZero)
{
    const std::string greedy=complete(0.0, 1);
    for(int64_t seed:{1, 2, 3})
    {
        CompletionRequest request=samplingRequest(1.5, seed);
        request.top_k=1;
        EXPECT_EQ(completeRequest(request).text, greedy)<<"seed "<<seed;
        EXPECT_EQ(chatRequest(request), greedy)<<"seed "<<seed;
        EXPECT_EQ(scheduledRequest(request), greedy)<<"seed "<<seed;
    }
}

TEST_F(LlamaSamplingFieldsTest, LogitBiasOnTheGreedyFirstTokenChangesIt)
{
    CompletionRequest request=samplingRequest(0.0, 1);
    request.max_tokens=1;
    const std::string first=completeRequest(request).text;
    llama_token token=0;
    const llama_vocab *vocab=llama_model_get_vocab(ModelRuntime::instance().getLlamaModel(NOTHINK_MODEL_NAME));
    ASSERT_EQ(llama_tokenize(vocab, first.c_str(), first.size(), &token, 1, false, false), 1)<<first;

    request.logit_bias=std::map<std::string, double>{{std::to_string(token), -100.0}};
    std::string biased=completeRequest(request).text;
    EXPECT_NE(biased, first);
    EXPECT_EQ(scheduledRequest(request), biased);
    EXPECT_EQ(chatRequest(request), biased);
}

/// llama.cpp aborts on a mirostat other than 0, 1 or 2: the request is refused first.
TEST_F(LlamaSamplingFieldsTest, MirostatOutsideItsRangeIsRefused)
{
    CompletionRequest request=samplingRequest(0.0, 1);
    request.mirostat=3;
    CompletionResponse response;
    EXPECT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(schedule(request)->result, ErrorCode::InvalidRequest);
}

/// completion_tokens leaves out control tokens, which print nothing: the KV
/// cache past the prompt holds every token generated.
TEST_F(LlamaSamplingFieldsTest, IgnoreEosRunsToMaxTokens)
{
    CompletionRequest request=samplingRequest(0.0, 1);
    request.max_tokens=40;
    request.messages={{"user", "Reply with just the word yes."}};
    ASSERT_TRUE(ModelRuntime::instance().kvCacheTokens(NOTHINK_MODEL_NAME).has_value());
    auto kvSize=[]() { return static_cast<int>(ModelRuntime::instance().kvCacheTokens(NOTHINK_MODEL_NAME).value_or(std::vector<int32_t>()).size()); };

    CompletionResponse stopped=completeRequest(request);
    ASSERT_LT(kvSize()-stopped.usage.prompt_tokens, 40)<<stopped.text;

    request.ignore_eos=true;
    CompletionResponse full=completeRequest(request);
    EXPECT_EQ(kvSize()-full.usage.prompt_tokens, 40)<<full.text;
    EXPECT_EQ(scheduledRequest(request), full.text);
    EXPECT_EQ(kvSize()-full.usage.prompt_tokens, 40);
}

/// llama.cpp's chain always ends in a seeded dist sampler: an order without
/// temperature samples at temperature 1, whatever the request's temperature.
TEST_F(LlamaSamplingFieldsTest, SamplersWithoutTemperatureIgnoreTheTemperature)
{
    std::set<std::string> outputs;
    for(int64_t seed:{1, 2, 3, 4, 5})
    {
        CompletionRequest cold=samplingRequest(0.3, seed);
        cold.samplers=std::vector<std::string>{"top_k", "top_p", "min_p"};
        CompletionRequest hot=cold;
        hot.temperature=2.0;
        std::string text=completeRequest(cold).text;
        EXPECT_EQ(completeRequest(hot).text, text)<<"seed "<<seed;
        EXPECT_EQ(scheduledRequest(hot), text)<<"seed "<<seed;
        outputs.insert(text);
    }
    EXPECT_GE(outputs.size(), 2u)<<*outputs.begin();
}

TEST_F(LlamaSamplingFieldsTest, RepeatPenaltyReducesRepetition)
{
    CompletionRequest request=repetitionRequest();
    int plain=occurrences(completeRequest(request).text, REPEATED_PHRASE);

    request.repeat_penalty=1.5;
    std::string penalized=completeRequest(request).text;
    EXPECT_LT(occurrences(penalized, REPEATED_PHRASE), plain)<<penalized;
    EXPECT_EQ(scheduledRequest(request), penalized);
}

TEST_F(LlamaSamplingFieldsTest, DryReducesRepetition)
{
    CompletionRequest request=repetitionRequest();
    int plain=occurrences(completeRequest(request).text, REPEATED_PHRASE);

    request.dry_multiplier=0.8;
    std::string penalized=completeRequest(request).text;
    EXPECT_LT(occurrences(penalized, REPEATED_PHRASE), plain)<<penalized;
    EXPECT_EQ(scheduledRequest(request), penalized);
}

TEST_F(LlamaSamplingFieldsTest, FinishReasonIsLengthAtTheCapAndStopOtherwise)
{
    CompletionRequest request=samplingRequest(0.0, 1);
    request.messages={{"user", "Reply with just the word yes."}};
    request.max_tokens=40;
    ASSERT_EQ(completeRequest(request).finishReason, "stop");

    std::shared_ptr<InferenceJob> stopped=schedule(request);
    EXPECT_EQ(stopped->finishReason, "stop");

    request.max_tokens=1;
    EXPECT_EQ(completeRequest(request).finishReason, "length");
    std::shared_ptr<InferenceJob> capped=schedule(request);
    EXPECT_EQ(capped->finishReason, "length");

    // the streaming job, as the server's SSE path runs it
    std::shared_ptr<InferenceJob> streamed=InferenceScheduler::instance().submit(request, true);
    ChatDelta token;
    while(streamed->channel->pop(token, std::chrono::milliseconds(500)))
        ;
    EXPECT_EQ(streamed->channel->getResult(), ErrorCode::Success);
    EXPECT_EQ(streamed->finishReason, "length");

    request.max_tokens=40;
    request.ignore_eos=true;
    EXPECT_EQ(completeRequest(request).finishReason, "length");
}

// ─── per-model sampling defaults ─────────────────────────────────────────
// NOTHINK_MODEL_PATH: runtime_options.sampling of a load call applies to the
// requests that leave a field unset; the request's field wins.

class LlamaSamplingDefaultsModelTest : public LlamaSamplingFieldsTest {
protected:
    ErrorCode loadSampling(const nlohmann::json &sampling)
    {
        RuntimeOptions options;
        std::vector<std::string> errors;
        EXPECT_TRUE(parseRuntimeOptions({{"sampling", sampling}}, options, errors));
        return ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "test", 4096, &options);
    }
};

TEST_F(LlamaSamplingDefaultsModelTest, ConfigTopKAppliesUntilTheRequestSetsIt)
{
    const std::string greedy=complete(0.0, 1);
    ASSERT_EQ(loadSampling({{"top_k", 1}}), ErrorCode::Success);

    std::set<std::string> ownTopK;
    for(int64_t seed:{1, 2, 3, 4, 5})
    {
        CompletionRequest request=samplingRequest(1.5, seed);
        EXPECT_EQ(completeRequest(request).text, greedy)<<"seed "<<seed;
        EXPECT_EQ(scheduledRequest(request), greedy)<<"seed "<<seed;

        request.top_k=40;
        ownTopK.insert(completeRequest(request).text);
    }
    EXPECT_GE(ownTopK.size(), 2u)<<*ownTopK.begin();
}

TEST_F(LlamaSamplingDefaultsModelTest, UnsetTemperatureSamplesUnlessTheConfigSetsOne)
{
    std::set<std::string> unset;
    for(int64_t seed:{1, 2, 3, 4, 5})
    {
        CompletionRequest request=samplingRequest(0.0, seed);
        request.temperature.reset();
        unset.insert(completeRequest(request).text);
    }
    EXPECT_GE(unset.size(), 2u)<<*unset.begin();

    const std::string greedy=complete(0.0, 1);
    ASSERT_EQ(loadSampling({{"temperature", 0.0}}), ErrorCode::Success);
    for(int64_t seed:{1, 2, 3})
    {
        CompletionRequest request=samplingRequest(0.0, seed);
        request.temperature.reset();
        EXPECT_EQ(completeRequest(request).text, greedy)<<"seed "<<seed;
        EXPECT_EQ(scheduledRequest(request), greedy)<<"seed "<<seed;
    }
}

// ─── an architecture newer than b9204 ────────────────────────────────────
// LFM3_MODEL_PATH: LFM3-1.7B-Q4_K_M (mm ref lfm3-1.7b-gguf), architecture
// lfm3, which llama.cpp b9204 rejects as unsupported_arch.

static const std::string NEW_ARCH_MODEL_NAME="new-arch-test";

class LlamaNewArchitectureTest : public LlamaReasoningBudgetTest {};

TEST_F(LlamaNewArchitectureTest, Lfm3Loads)
{
    if(!useModel("LFM3_MODEL_PATH", NEW_ARCH_MODEL_NAME))
        GTEST_SKIP()<<"LFM3_MODEL_PATH not set or file missing";
    ErrorCode loaded=load(NEW_ARCH_MODEL_NAME, std::nullopt);
    LoadErrorDetail error=ModelRuntime::instance().getLastLoadError();
    ASSERT_EQ(loaded, ErrorCode::Success)<<loadFailureReasonToString(error.reason)<<": "<<error.summary;
}

TEST_F(LlamaNewArchitectureTest, Lfm3LoadsAndAnswers)
{
    if(!useModel("LFM3_MODEL_PATH", NEW_ARCH_MODEL_NAME))
        GTEST_SKIP()<<"LFM3_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NEW_ARCH_MODEL_NAME, std::nullopt), ErrorCode::Success);

    CompletionRequest request;
    request.model=NEW_ARCH_MODEL_NAME;
    request.max_tokens=256;
    request.temperature=0.0;
    request.messages={{"user", "What is 2+2? Answer with just the number."}};
    CompletionResponse response;
    ErrorCode completed=ArbiterAI::instance().completion(request, response);
    SCOPED_TRACE(::testing::Message()<<"text: ["<<response.text<<"]\n"
        <<"reasoningContent: ["<<response.reasoningContent<<"]\n"
        <<"finishReason: ["<<response.finishReason<<"]\n"
        <<"completion_tokens: "<<response.usage.completion_tokens);
    ASSERT_EQ(completed, ErrorCode::Success);
    std::cout<<"lfm3 text: ["<<response.text<<"]\n"
             <<"lfm3 reasoningContent: ["<<response.reasoningContent<<"]\n"
             <<"lfm3 finishReason: ["<<response.finishReason<<"]\n"
             <<"lfm3 completion_tokens: "<<response.usage.completion_tokens<<"\n"
             <<"lfm3 reasoning_tokens: "<<tokenCount(NEW_ARCH_MODEL_NAME, response.reasoningContent)<<std::endl;
    EXPECT_EQ(response.finishReason, "stop");
    EXPECT_NE(response.text.find('4'), std::string::npos);
    EXPECT_EQ(response.text.find("<think>"), std::string::npos);
    EXPECT_EQ(response.text.find("</think>"), std::string::npos);
    EXPECT_FALSE(response.reasoningContent.empty());
}

TEST_F(LlamaNewArchitectureTest, Lfm3AnswersWithoutThinking)
{
    if(!useModel("LFM3_MODEL_PATH", NEW_ARCH_MODEL_NAME))
        GTEST_SKIP()<<"LFM3_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NEW_ARCH_MODEL_NAME, 0), ErrorCode::Success);

    CompletionRequest request;
    request.model=NEW_ARCH_MODEL_NAME;
    request.max_tokens=256;
    request.temperature=0.0;
    request.messages={{"user", "What is 2+2? Answer with just the number."}};

    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(NEW_ARCH_MODEL_NAME);
    ASSERT_TRUE(info.has_value());
    Llama llama;
    std::vector<int32_t> tokens;
    std::string formatted;
    std::shared_ptr<ChatSession> session;
    ASSERT_EQ(llama.tokenizePrompt(ModelRuntime::instance().getLlamaModel(NEW_ARCH_MODEL_NAME), request, *info,
        ModelRuntime::instance().getActiveOptions(NEW_ARCH_MODEL_NAME).reasoningBudget, tokens, formatted, &session),
        ErrorCode::Success);
    ASSERT_NE(session, nullptr);
    EXPECT_TRUE(std::regex_search(session->generationPrompt(), std::regex(R"(<think>\s*</think>)")))
        <<"generationPrompt: ["<<session->generationPrompt()<<"]";
    EXPECT_FALSE(session->generationPromptOpensReasoning())
        <<"generationPrompt: ["<<session->generationPrompt()<<"]";

    CompletionResponse response;
    ErrorCode completed=ArbiterAI::instance().completion(request, response);
    SCOPED_TRACE(::testing::Message()<<"text: ["<<response.text<<"]\n"
        <<"reasoningContent: ["<<response.reasoningContent<<"]\n"
        <<"finishReason: ["<<response.finishReason<<"]\n"
        <<"completion_tokens: "<<response.usage.completion_tokens);
    ASSERT_EQ(completed, ErrorCode::Success);
    EXPECT_EQ(response.finishReason, "stop");
    EXPECT_NE(response.text.find('4'), std::string::npos);
    EXPECT_EQ(response.text.find("<think>"), std::string::npos);
    EXPECT_EQ(response.text.find("</think>"), std::string::npos);
    EXPECT_TRUE(response.reasoningContent.empty());
}

// ─── the slot engine ────────────────────────────────────────────────────
// THINK_MODEL_PATH: each loaded model's SlotEngine runs its requests on its
// own thread; the tests below need a generation long enough to act on.


TEST(SlotKvProgressTest, ConfirmsContributionsWithoutUsingAttemptedPositions)
{
    SlotEngineTestAccess::Progress progress;
    progress.reset(17);
    progress.attemptedPromptCells=5;
    EXPECT_EQ(progress.promptCells, 17);
    progress.confirmPrompt();
    EXPECT_EQ(progress.promptCells, 22);
    EXPECT_EQ(progress.attemptedPromptCells, 0);
    // A whole image contributes record cells independently of its M-RoPE positions.
    progress.attemptedPromptCells=128;
    progress.confirmPrompt();
    EXPECT_EQ(progress.promptCells, 150);
    progress.confirmPrompt();
    EXPECT_EQ(progress.promptCells, 150);
}

TEST(SlotKvProgressTest, InvalidStateCannotConfirmUntilResetToRetainedBoundary)
{
    SlotEngineTestAccess::Progress progress;
    progress.reset(17);
    progress.attemptedPromptCells=5;
    progress.invalidate();
    EXPECT_FALSE(progress.valid);
    EXPECT_EQ(progress.attemptedPromptCells, 0);
    EXPECT_EQ(progress.promptCells, 17);
    progress.attemptedPromptCells=3;
    progress.confirmPrompt();
    EXPECT_EQ(progress.promptCells, 17);
    progress.reset(8);
    EXPECT_TRUE(progress.valid);
    EXPECT_EQ(progress.promptCells, 8);
    EXPECT_EQ(progress.attemptedPromptCells, 0);
    progress.attemptedPromptCells=4;
    progress.confirmPrompt();
    EXPECT_EQ(progress.promptCells, 12);
}

TEST(SlotKvProgressTest, TargetFailureRequiresNonmutatingResultAndUnchangedAuxiliaryState)
{
    for(int code:{-1, 1, 2, -2, 17})
    {
        for(bool auxiliaryUnchanged:{false, true})
        {
            SCOPED_TRACE("result="+std::to_string(code)+", unchanged="+std::to_string(auxiliaryUnchanged));
            SlotEngineTestAccess::Progress progress;
            progress.reset(17);
            progress.attemptedPromptCells=32;
            progress.rejectTarget(code, auxiliaryUnchanged);
            EXPECT_EQ(progress.valid, (code==-1||code==1)&&auxiliaryUnchanged);
            EXPECT_EQ(progress.promptCells, 17);
            EXPECT_EQ(progress.attemptedPromptCells, 0);
            progress.invalidate();
            progress.rejectTarget(code, auxiliaryUnchanged);
            EXPECT_FALSE(progress.valid);
        }
    }
}

class LlamaSlotEngineTest : public LlamaReasoningBudgetTest {
protected:
    /// A request that generates \p tokens tokens whatever the model says.
    CompletionRequest longRequest(int tokens) const
    {
        CompletionRequest request=LlamaReasoningBudgetTest::request(THINK_MODEL_NAME);
        request.max_tokens=tokens;
        request.ignore_eos=true;
        return request;
    }

    /// Submits \p request to the scheduler as a streaming job and waits for
    /// its first delta.
    std::shared_ptr<InferenceJob> streamUntilFirstDelta(const CompletionRequest &request)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        if(!scheduler.isRunning())
            scheduler.initialize({});
        std::shared_ptr<InferenceJob> job=scheduler.submit(request, true);
        ChatDelta delta;
        std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::minutes(2);
        while(job->completionTokens.load()==0&&!job->channel->isDone()&&std::chrono::steady_clock::now()<deadline)
            job->channel->pop(delta, std::chrono::milliseconds(50));
        return job;
    }

    static bool waitForJob(const std::shared_ptr<InferenceJob> &job, std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(job->completionMutex);
        return job->completionCv.wait_for(lock, timeout, [&job]() { return job->complete.load(); });
    }
};

TEST_F(LlamaSlotEngineTest, SafeTargetFailuresRetainOnlyConfirmedPrefill)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.nBatch=32;
    options.nUbatch=16;
    ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 512, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    std::vector<int32_t> prompt(160, 14990);
    for(int code:{-1, 1})
    {
        for(int reused:{0, 64})
        {
            SCOPED_TRACE("result="+std::to_string(code)+", reused="+std::to_string(reused));
            std::vector<int32_t> prefix(prompt.begin(), prompt.begin()+64);
            SlotJob warm;
            warm.promptTokens=&prefix;
            ASSERT_EQ(engine->run(warm), ErrorCode::Success);
            std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
            job->promptTokens=&prompt;
            job->cachePrompt=reused>0;
            int calls=0;
            int completions=0;
            job->onStart=[&]()
            {
                SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
                {
                    return call==SlotEngineTestAccess::BackendCall::Target&&++calls==2?code:0;
                });
            };
            std::promise<ErrorCode> done;
            std::future<ErrorCode> result=done.get_future();
            const std::vector<int32_t> expected(prompt.begin(), prompt.begin()+reused+32);
            job->onFinish=[&](ErrorCode value)
            {
                ++completions;
                SlotEngineTestAccess::inject(*engine, {});
                EXPECT_EQ(engine->kvRecord(0), expected);
                EXPECT_EQ(SlotEngineTestAccess::recordPromptCells(*engine), reused+32);
                done.set_value(value);
            };
            ASSERT_EQ(engine->submit(job), ErrorCode::Success);
            if(result.wait_for(std::chrono::seconds(30))!=std::future_status::ready)
                engine->stop();
            ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
            EXPECT_EQ(result.get(), ErrorCode::GenerationError);
            EXPECT_EQ(completions, 1);
            EXPECT_EQ(calls, 2);
            EXPECT_EQ(job->cachedCells, reused);
            EXPECT_NE(job->errorDetail.find("llama_process result="+std::to_string(code)), std::string::npos);
            SlotJob retry;
            retry.promptTokens=&prompt;
            retry.cachePrompt=true;
            ASSERT_EQ(engine->run(retry), ErrorCode::Success);
            EXPECT_EQ(retry.cachedCells, reused+32);
        }
    }
}

TEST_F(LlamaSlotEngineTest, SafeGenerationFailureExcludesAttemptedPendingToken)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    std::vector<int32_t> prompt(8, 14990);
    CompletionRequest request;
    request.temperature=0.0;
    RuntimeOptions options;
    LlamaSampler sampler(engine->model(), request, options, nullptr, std::nullopt);
    ASSERT_TRUE(sampler.valid())<<sampler.error();
    std::vector<int32_t> sampled;
    SlotJob job;
    job.promptTokens=&prompt;
    job.sampler=&sampler;
    job.maxTokens=8;
    job.onToken=[&](int32_t token) { sampled.push_back(token); return false; };
    job.shouldAbort=[&]()
    {
        SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
        {
            return call==SlotEngineTestAccess::BackendCall::Target&&sampled.size()==3?1:0;
        });
        return false;
    };
    EXPECT_EQ(engine->run(job), ErrorCode::GenerationError);
    ASSERT_EQ(sampled.size(), 3u);
    std::vector<int32_t> expected=prompt;
    expected.insert(expected.end(), sampled.begin(), sampled.begin()+2);
    EXPECT_EQ(engine->kvRecord(0), expected);
    EXPECT_EQ(SlotEngineTestAccess::recordPromptCells(*engine), 8);
    SlotJob retry;
    retry.promptTokens=&expected;
    retry.cachePrompt=true;
    // Reconfigure on the engine thread before its next decode.
    retry.shouldAbort=[&]() { SlotEngineTestAccess::inject(*engine, {}); return false; };
    ASSERT_EQ(engine->run(retry), ErrorCode::Success);
    EXPECT_EQ(retry.cachedCells, 9);
}

TEST_F(LlamaSlotEngineTest, ContextFullRetainsCommittedPrefix)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.nBatch=32;
    options.nUbatch=16;
    ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 512, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    std::vector<int32_t> prompt(508, 14990);
    CompletionRequest request;
    request.temperature=0.0;
    LlamaSampler sampler(engine->model(), request, options, nullptr, std::nullopt);
    ASSERT_TRUE(sampler.valid())<<sampler.error();
    std::vector<int32_t> sampled;
    SlotJob job;
    job.promptTokens=&prompt;
    job.sampler=&sampler;
    job.maxTokens=8;
    job.onToken=[&](int32_t token) { sampled.push_back(token); return false; };
    EXPECT_EQ(engine->run(job), ErrorCode::GenerationError);
    EXPECT_EQ(job.errorDetail, "the request's context is full (512 cells) after 4 generated tokens");
    ASSERT_EQ(sampled.size(), 5u);
    std::vector<int32_t> expected=prompt;
    expected.insert(expected.end(), sampled.begin(), sampled.begin()+4);
    EXPECT_EQ(engine->kvRecord(0), expected);
    EXPECT_EQ(SlotEngineTestAccess::recordPromptCells(*engine), 508);
    SlotJob retry;
    retry.promptTokens=&prompt;
    retry.cachePrompt=true;
    ASSERT_EQ(engine->run(retry), ErrorCode::Success);
    EXPECT_EQ(retry.cachedCells, 507);
}

TEST_F(LlamaSlotEngineTest, UncertainTargetFailureInvalidatesPartiallyMutatedSequence)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.nBatch=32;
    options.nUbatch=16;
    ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 512, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    std::vector<int32_t> prompt(160, 14990);
    for(int code:{2, -2, 17})
    {
        SCOPED_TRACE(code);
        SlotJob job;
        job.promptTokens=&prompt;
        int calls=0;
        int completions=0;
        job.shouldAbort=[&]()
        {
            SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
            {
                if(call!=SlotEngineTestAccess::BackendCall::Target||++calls!=2)
                    return 0;
                SlotEngineTestAccess::Snapshot progress=SlotEngineTestAccess::progress(*engine);
                EXPECT_EQ(progress.prompt, 32);
                EXPECT_EQ(progress.attempted, 32);
                EXPECT_EQ(progress.position, 64);
                llama_batch_ext *partial=llama_batch_ext_init(engine->context());
                for(int i=0; i<16; ++i)
                {
                    int index=llama_batch_ext_add_token(partial, 0, prompt[32+i]);
                    llama_pos pos=32+i;
                    llama_batch_ext_set_pos(partial, index, &pos);
                }
                EXPECT_EQ(llama_process(engine->context(), LLAMA_PROCESS_TYPE_DECODE, partial), 0);
                llama_batch_ext_free(partial);
                EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(engine->context()), 0), 47);
                SlotEngineTestAccess::addCheckpoint(*engine, 32);
                return code;
            });
            return false;
        };
        // run() owns onFinish; inspect the published result after its bounded wait below.
        std::shared_ptr<SlotJob> shared=std::make_shared<SlotJob>(job);
        std::promise<ErrorCode> done;
        std::future<ErrorCode> result=done.get_future();
        shared->onFinish=[&](ErrorCode value)
        {
            ++completions;
            SlotEngineTestAccess::inject(*engine, {});
            EXPECT_TRUE(engine->kvRecord(0).empty());
            EXPECT_TRUE(engine->checkpointCells(0).empty());
            EXPECT_EQ(SlotEngineTestAccess::recordPromptCells(*engine), 0);
            done.set_value(value);
        };
        ASSERT_EQ(engine->submit(shared), ErrorCode::Success);
        if(result.wait_for(std::chrono::seconds(30))!=std::future_status::ready)
            engine->stop();
        ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
        EXPECT_EQ(result.get(), ErrorCode::GenerationError);
        EXPECT_EQ(completions, 1);
        EXPECT_EQ(calls, 2);
        EXPECT_NE(shared->errorDetail.find("llama_process result="+std::to_string(code)), std::string::npos);
        SlotJob retry;
        retry.promptTokens=&prompt;
        retry.cachePrompt=true;
        retry.shouldAbort=[&]() { SlotEngineTestAccess::inject(*engine, {}); return false; };
        ASSERT_EQ(engine->run(retry), ErrorCode::Success);
        EXPECT_EQ(retry.cachedCells, 0);
    }
}

TEST_F(LlamaSlotEngineTest, ConfirmedPrefillIncludesReusedAndCompletedBatches)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.nBatch=32;
    options.nUbatch=16;
    ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 512, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    std::vector<int32_t> one(16);
    ASSERT_EQ(llama_tokenize(llama_model_get_vocab(engine->model()), " hello", 6, one.data(), one.size(), false, false), 1);
    std::vector<int32_t> prompt(160, one.front());
    std::vector<int32_t> prefix(prompt.begin(), prompt.begin()+64);
    SlotJob warm;
    warm.promptTokens=&prefix;
    ASSERT_EQ(engine->run(warm), ErrorCode::Success);

    std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    job->cachePrompt=true;
    int polls=0;
    bool started=false;
    job->onStart=[&]() { started=true; };
    job->shouldAbort=[&]()
    {
        if(!started)
            return false;
        SlotEngineTestAccess::Snapshot progress=SlotEngineTestAccess::progress(*engine);
        EXPECT_EQ(progress.prompt, 64+32*polls);
        EXPECT_EQ(progress.attempted, 0);
        EXPECT_TRUE(progress.valid);
        return ++polls==3;
    };
    std::promise<ErrorCode> finished;
    std::future<ErrorCode> result=finished.get_future();
    job->onFinish=[&](ErrorCode code) { finished.set_value(code); };
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    if(result.wait_for(std::chrono::seconds(30))!=std::future_status::ready)
        engine->stop();
    ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(result.get(), ErrorCode::Cancelled);
    EXPECT_EQ(job->cachedCells, 64);
    EXPECT_EQ(polls, 3);
}

TEST_F(LlamaSlotEngineTest, ConfirmedGenerationExcludesSampledPendingToken)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    std::vector<int32_t> prompt(64);
    const std::string text="Write a story about a lighthouse.";
    const int count=llama_tokenize(llama_model_get_vocab(engine->model()), text.c_str(), text.size(),
        prompt.data(), prompt.size(), true, false);
    ASSERT_GT(count, 0);
    prompt.resize(count);
    CompletionRequest request;
    request.temperature=0.0;
    RuntimeOptions options;
    LlamaSampler sampler(engine->model(), request, options, nullptr, std::nullopt);
    ASSERT_TRUE(sampler.valid())<<sampler.error();
    for(int32_t token:prompt)
        sampler.accept(token, false);
    SlotJob job;
    job.promptTokens=&prompt;
    job.sampler=&sampler;
    job.maxTokens=8;
    int sampled=0;
    job.onToken=[&](int32_t)
    {
        SlotEngineTestAccess::Snapshot progress=SlotEngineTestAccess::progress(*engine);
        EXPECT_EQ(progress.prompt, static_cast<int>(prompt.size()));
        EXPECT_EQ(progress.attempted, 0);
        EXPECT_EQ(progress.generated, sampled);
        EXPECT_TRUE(progress.valid);
        ++sampled;
        return false;
    };
    job.shouldAbort=[&]()
    {
        if(sampled<3)
            return false;
        SlotEngineTestAccess::Snapshot progress=SlotEngineTestAccess::progress(*engine);
        EXPECT_EQ(progress.generated, 2);
        EXPECT_EQ(progress.position, static_cast<int>(prompt.size())+2);
        EXPECT_TRUE(progress.pending);
        return true;
    };
    EXPECT_EQ(engine->run(job), ErrorCode::Cancelled);
    EXPECT_EQ(sampled, 3);
}

TEST_F(LlamaSlotEngineTest, CancelledPrefillRetainsConfirmedPrefixIncludingReuse)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.nBatch=32;
    options.nUbatch=16;
    ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 512, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    std::vector<int32_t> one(16);
    ASSERT_EQ(llama_tokenize(llama_model_get_vocab(engine->model()), " hello", 6, one.data(), one.size(), false, false), 1);
    const std::vector<int32_t> prompt(160, one.front());
    for(const std::pair<int, int> &boundary:std::vector<std::pair<int, int>>{{0, 0}, {0, 2}, {64, 0}, {64, 2}})
    {
        SCOPED_TRACE("reused="+std::to_string(boundary.first)+", decoded batches="+std::to_string(boundary.second));
        // A different first token prevents the previous iteration from supplying a prefix.
        std::vector<int32_t> clearPrompt{one.front()+1};
        SlotJob clear;
        clear.promptTokens=&clearPrompt;
        ASSERT_EQ(engine->run(clear), ErrorCode::Success);
        if(boundary.first>0)
        {
            std::vector<int32_t> prefix(prompt.begin(), prompt.begin()+boundary.first);
            SlotJob warm;
            warm.promptTokens=&prefix;
            ASSERT_EQ(engine->run(warm), ErrorCode::Success);
        }
        std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
        job->promptTokens=&prompt;
        job->cachePrompt=true;
        bool started=false;
        int polls=0;
        int finishes=0;
        std::vector<int32_t> atFinish;
        int promptCellsAtFinish=-1;
        job->onStart=[&]() { started=true; };
        job->shouldAbort=[&]() { return started&&++polls>boundary.second; };
        std::promise<ErrorCode> finished;
        std::future<ErrorCode> result=finished.get_future();
        job->onFinish=[&](ErrorCode code)
        {
            ++finishes;
            atFinish=engine->kvRecord(0);
            promptCellsAtFinish=SlotEngineTestAccess::recordPromptCells(*engine);
            finished.set_value(code);
        };
        ASSERT_EQ(engine->submit(job), ErrorCode::Success);
        if(result.wait_for(std::chrono::seconds(30))!=std::future_status::ready)
            engine->stop();
        ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
        EXPECT_EQ(result.get(), ErrorCode::Cancelled);
        EXPECT_EQ(finishes, 1);
        EXPECT_EQ(job->cachedCells, boundary.first);
        const int retained=boundary.first+32*boundary.second;
        EXPECT_EQ(atFinish, std::vector<int32_t>(prompt.begin(), prompt.begin()+retained));
        EXPECT_EQ(promptCellsAtFinish, retained);
        EXPECT_EQ(engine->kvRecord(0), atFinish);
        SlotJob retry;
        retry.promptTokens=&prompt;
        retry.cachePrompt=true;
        ASSERT_EQ(engine->run(retry), ErrorCode::Success);
        EXPECT_EQ(retry.cachedCells, retained);
        EXPECT_EQ(retry.promptCells-retry.cachedCells, 160-retained);
        // Even a fully retained prompt needs a fresh final decode for logits.
        SlotJob same;
        same.promptTokens=&prompt;
        same.cachePrompt=true;
        ASSERT_EQ(engine->run(same), ErrorCode::Success);
        EXPECT_EQ(same.cachedCells, 159);
        SlotJob cold;
        cold.promptTokens=&prompt;
        cold.cachePrompt=false;
        ASSERT_EQ(engine->run(cold), ErrorCode::Success);
        EXPECT_EQ(cold.cachedCells, 0);
    }
}

TEST_F(LlamaSlotEngineTest, CancelledGenerationPublishesCommittedTokensBeforeCompletion)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    std::vector<int32_t> prompt(64);
    const std::string text="Write a story about a lighthouse.";
    const int count=llama_tokenize(llama_model_get_vocab(engine->model()), text.c_str(), text.size(),
        prompt.data(), prompt.size(), true, false);
    ASSERT_GT(count, 0);
    prompt.resize(count);
    CompletionRequest request;
    request.temperature=0.0;
    RuntimeOptions options;
    LlamaSampler sampler(engine->model(), request, options, nullptr, std::nullopt);
    ASSERT_TRUE(sampler.valid())<<sampler.error();
    for(int32_t token:prompt)
        sampler.accept(token, false);
    std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    job->sampler=&sampler;
    job->maxTokens=8;
    std::vector<int32_t> samples;
    job->onToken=[&](int32_t token) { samples.push_back(token); return false; };
    job->shouldAbort=[&]() { return samples.size()==3; };
    int finishes=0;
    std::vector<int32_t> atFinish;
    int promptCellsAtFinish=-1;
    std::promise<ErrorCode> finished;
    std::future<ErrorCode> result=finished.get_future();
    job->onFinish=[&](ErrorCode code)
    {
        ++finishes;
        atFinish=engine->kvRecord(0);
        promptCellsAtFinish=SlotEngineTestAccess::recordPromptCells(*engine);
        finished.set_value(code);
    };
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    if(result.wait_for(std::chrono::seconds(30))!=std::future_status::ready)
        engine->stop();
    ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(result.get(), ErrorCode::Cancelled);
    EXPECT_EQ(finishes, 1);
    ASSERT_EQ(samples.size(), 3);
    std::vector<int32_t> expected=prompt;
    expected.insert(expected.end(), samples.begin(), samples.begin()+2);
    EXPECT_EQ(atFinish, expected);
    EXPECT_EQ(promptCellsAtFinish, count);
    EXPECT_EQ(engine->kvRecord(0), expected);
    // Continue the retained cells as a new request; the final cell is decoded again.
    SlotJob retry;
    retry.promptTokens=&expected;
    retry.cachePrompt=true;
    ASSERT_EQ(engine->run(retry), ErrorCode::Success);
    EXPECT_EQ(retry.cachedCells, static_cast<int>(expected.size())-1);
}

TEST_F(LlamaSlotEngineTest, StoppedAndUnloadedEnginesCannotExposeDetachedRecords)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    for(bool unload:{false, true})
    {
        SCOPED_TRACE(unload?"runtime unload":"engine stop");
        ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
        std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
        ASSERT_NE(engine, nullptr);
        const std::vector<int32_t> prompt(64, 100);
        SlotJob warm;
        warm.promptTokens=&prompt;
        ASSERT_EQ(engine->run(warm), ErrorCode::Success);
        ASSERT_EQ(engine->kvRecord(0), prompt);
        if(unload)
            ASSERT_EQ(ModelRuntime::instance().unloadModel(THINK_MODEL_NAME), ErrorCode::Success);
        else
            engine->stop();
        EXPECT_EQ(engine->context(), nullptr);
        EXPECT_TRUE(engine->kvRecord(0).empty());
        EXPECT_EQ(SlotEngineTestAccess::recordPromptCells(*engine), 0);
        EXPECT_TRUE(engine->checkpointCells(0).empty());
        ASSERT_EQ(engine->slotStatus().size(), 1);
        EXPECT_EQ(engine->slotStatus()[0].tokens, 0);
        SlotJob retry;
        retry.promptTokens=&prompt;
        retry.cachePrompt=true;
        EXPECT_EQ(engine->run(retry), ErrorCode::ModelNotLoaded);
        engine->stop();
        // A reloaded context cannot inherit the previous engine's record.
        ASSERT_EQ(ModelRuntime::instance().unloadModel(THINK_MODEL_NAME), ErrorCode::Success);
        ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
        std::shared_ptr<SlotEngine> reloaded=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
        ASSERT_NE(reloaded, engine);
        ASSERT_TRUE(reloaded->kvRecord(0).empty());
        ASSERT_EQ(reloaded->run(retry), ErrorCode::Success);
        EXPECT_EQ(retry.cachedCells, 0);
        ASSERT_EQ(ModelRuntime::instance().unloadModel(THINK_MODEL_NAME), ErrorCode::Success);
    }
}

TEST_F(LlamaSlotEngineTest, EmbeddingOverwriteInvalidatesRetainedRecords)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    const std::vector<int32_t> prompt(64, 100);
    SlotJob warm;
    warm.promptTokens=&prompt;
    ASSERT_EQ(engine->run(warm), ErrorCode::Success);
    ASSERT_EQ(engine->kvRecord(0), prompt);
    std::vector<float> embedding;
    std::string error;
    // The generation context may not emit embeddings; invalidation must precede even that failure.
    engine->embed({101, 102}, embedding, error);
    EXPECT_TRUE(engine->kvRecord(0).empty());
    EXPECT_EQ(SlotEngineTestAccess::recordPromptCells(*engine), 0);
    EXPECT_TRUE(engine->checkpointCells(0).empty());
    SlotJob retry;
    retry.promptTokens=&prompt;
    retry.cachePrompt=true;
    ASSERT_EQ(engine->run(retry), ErrorCode::Success);
    EXPECT_EQ(retry.cachedCells, 0);
}

TEST_F(LlamaSlotEngineTest, StopInvalidatesIdleRecordsBeforeRunningCompletion)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.nParallel=2;
    options.nBatch=32;
    options.nUbatch=16;
    ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 512, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    const std::vector<int32_t> warmPrompt(64, 100);
    SlotJob warm;
    warm.promptTokens=&warmPrompt;
    ASSERT_EQ(engine->run(warm), ErrorCode::Success);
    ASSERT_EQ(engine->kvRecord(0), warmPrompt);
    const std::vector<int32_t> prompt(160, 101);
    std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    // stop() on the engine thread requests shutdown and returns without joining itself.
    job->onStart=[&]() { engine->stop(); };
    int finishes=0;
    std::promise<ErrorCode> finished;
    std::future<ErrorCode> result=finished.get_future();
    job->onFinish=[&](ErrorCode code)
    {
        ++finishes;
        EXPECT_TRUE(engine->kvRecord(0).empty());
        EXPECT_TRUE(engine->kvRecord(1).empty());
        EXPECT_EQ(SlotEngineTestAccess::recordPromptCells(*engine), 0);
        finished.set_value(code);
    };
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    if(result.wait_for(std::chrono::seconds(30))!=std::future_status::ready)
        engine->stop();
    ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(result.get(), ErrorCode::ModelNotLoaded);
    EXPECT_EQ(finishes, 1);
    engine->stop();
    ASSERT_EQ(engine->slotStatus().size(), 2);
    EXPECT_EQ(engine->slotStatus()[0].tokens, 0);
    EXPECT_EQ(engine->slotStatus()[1].tokens, 0);
}

TEST_F(LlamaSlotEngineTest, UnloadingTheModelEndsItsRunningRequest)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    const int maxTokens=4000;
    std::atomic<int> chunks{0};
    std::thread unloader([&chunks]()
    {
        while(chunks.load()<5)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ModelRuntime::instance().unloadModel(THINK_MODEL_NAME);
    });
    ErrorCode code=ArbiterAI::instance().streamingCompletion(longRequest(maxTokens),
        [&chunks](const std::string &) { chunks.fetch_add(1); });
    unloader.join();

    EXPECT_EQ(code, ErrorCode::ModelNotLoaded);
    EXPECT_LT(chunks.load(), maxTokens/2);
    EXPECT_EQ(ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME), nullptr);
}

TEST_F(LlamaSlotEngineTest, ACancelledQueuedJobLeavesWhileTheSlotIsBusy)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    std::shared_ptr<InferenceJob> running=streamUntilFirstDelta(longRequest(4000));
    ASSERT_GT(running->completionTokens.load(), 0);

    // one slot: the second job waits in the engine's queue
    std::shared_ptr<InferenceJob> queued=InferenceScheduler::instance().submit(request(THINK_MODEL_NAME), false);
    std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    while(queued->stage.load()!=InferenceStage::WaitingAccelerator&&std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    ASSERT_EQ(queued->stage.load(), InferenceStage::WaitingAccelerator);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    InferenceScheduler::instance().cancel(queued->id);
    ASSERT_TRUE(waitForJob(queued, std::chrono::seconds(3)));
    EXPECT_EQ(queued->result, ErrorCode::Cancelled);
    EXPECT_FALSE(running->complete.load());

    InferenceScheduler::instance().cancel(running->id);
    EXPECT_TRUE(waitForJob(running, std::chrono::seconds(30)));
}

TEST_F(LlamaSlotEngineTest, ShutdownEndsTheRunningJob)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    const int maxTokens=4000;
    std::shared_ptr<InferenceJob> running=streamUntilFirstDelta(longRequest(maxTokens));
    ASSERT_GT(running->completionTokens.load(), 0);

    InferenceScheduler::instance().shutdown();
    ASSERT_TRUE(running->complete.load());
    EXPECT_EQ(running->result, ErrorCode::Cancelled);
    EXPECT_LT(running->completionTokens.load(), maxTokens/2);
}

TEST_F(LlamaSlotEngineTest, AJobWithoutASlotInTimeIsOverloaded)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(THINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    std::shared_ptr<InferenceJob> running=streamUntilFirstDelta(longRequest(4000));
    ASSERT_GT(running->completionTokens.load(), 0);

    // the library path waits for the same engine's one slot
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    std::optional<ModelInfo> info=ModelRuntime::instance().getLoadedModelInfo(THINK_MODEL_NAME);
    ASSERT_TRUE(info.has_value());
    CompletionRequest waiting=request(THINK_MODEL_NAME);
    Llama llama;
    std::vector<int32_t> tokens;
    std::string formatted;
    ASSERT_EQ(llama.tokenizePrompt(engine->model(), waiting, *info, std::nullopt, tokens, formatted), ErrorCode::Success);

    std::string result;
    int promptTokens=0;
    int completionTokens=0;
    double promptMs=0.0;
    double generationMs=0.0;
    int waitCalls=0;
    std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
    ErrorCode code=llama.runInferenceWithTokens(*engine, waiting, *info, tokens, std::nullopt, nullptr,
        result, promptTokens, completionTokens, promptMs, generationMs, nullptr, nullptr, nullptr,
        [&waitCalls]() { ++waitCalls; }, std::chrono::milliseconds(1200));
    double waitedMs=std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()-start).count();

    EXPECT_EQ(code, ErrorCode::ServerOverloaded);
    EXPECT_GE(waitCalls, 1);
    EXPECT_LT(waitedMs, 5000.0);
    EXPECT_TRUE(result.empty())<<result;
    EXPECT_FALSE(running->complete.load());

    InferenceScheduler::instance().cancel(running->id);
    EXPECT_TRUE(waitForJob(running, std::chrono::seconds(30)));
}

// ─── parallel slots ─────────────────────────────────────────────────────
// NOTHINK_MODEL_PATH, loaded with n_parallel 4: one engine serves four
// requests at once, from the library path and the scheduler alike.

class LlamaParallelSlotsTest : public LlamaSlotEngineTest {
protected:
    using Clock=std::chrono::steady_clock;

    struct StepGate {
        std::mutex mutex;
        std::condition_variable cv;
        bool entered=false;
        bool released=false;

        ~StepGate() { release(); }
        void pause()
        {
            std::unique_lock<std::mutex> lock(mutex);
            entered=true;
            cv.notify_all();
            EXPECT_TRUE(cv.wait_for(lock, std::chrono::seconds(30), [&]() { return released; }));
        }
        bool wait()
        {
            std::unique_lock<std::mutex> lock(mutex);
            return cv.wait_for(lock, std::chrono::seconds(30), [&]() { return entered; });
        }
        void release()
        {
            std::lock_guard<std::mutex> lock(mutex);
            released=true;
            cv.notify_all();
        }
    };

    static bool eventually(const std::function<bool()> &condition)
    {
        const Clock::time_point deadline=Clock::now()+std::chrono::seconds(30);
        while(!condition())
        {
            if(Clock::now()>=deadline)
                return false;
            std::this_thread::yield();
        }
        return true;
    }

    /// One streamed request: its text, when its first piece came and when it ended.
    struct Streamed {
        std::string text;
        Clock::time_point first;
        Clock::time_point end;
        ErrorCode result=ErrorCode::Success;
        int pieces=0;
    };

    ErrorCode loadParallel(int slots, int context=4096, std::optional<bool> kvUnified=std::nullopt)
    {
        RuntimeOptions options;
        options.nParallel=slots;
        options.kvUnified=kvUnified;
        return ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "test", context, &options);
    }

    CompletionRequest repeatRequest(const std::string &number) const
    {
        CompletionRequest request=LlamaReasoningBudgetTest::request(NOTHINK_MODEL_NAME);
        request.max_tokens=16;
        request.messages={{"user", "Repeat this number exactly and say nothing else: "+number}};
        return request;
    }

    CompletionRequest longRequest(int tokens) const
    {
        CompletionRequest request=LlamaReasoningBudgetTest::request(NOTHINK_MODEL_NAME);
        request.max_tokens=tokens;
        request.ignore_eos=true;
        request.messages={{"user", "Tell me a long story about a lighthouse."}};
        return request;
    }

    /// Streams \p request through the library path (ArbiterAI::streamingCompletion).
    static void streamLibrary(const CompletionRequest &request, Streamed &out)
    {
        out.result=ArbiterAI::instance().streamingCompletion(request, [&out](const std::string &chunk)
        {
            if(out.pieces++==0)
                out.first=Clock::now();
            out.text+=chunk;
        });
        out.end=Clock::now();
    }

    /// Reads \p job's stream to its end, as the server's SSE path does.
    static void readStream(const std::shared_ptr<InferenceJob> &job, Streamed &out)
    {
        ChatDelta delta;
        while(job->channel->pop(delta, std::chrono::milliseconds(50)))
        {
            if(delta.content.empty())
                continue;
            if(out.pieces++==0)
                out.first=Clock::now();
            out.text+=delta.content;
            delta.content.clear();
        }
        out.end=Clock::now();
        out.result=job->channel->getResult();
    }

    std::shared_ptr<InferenceJob> submitStreaming(const CompletionRequest &request)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        if(!scheduler.isRunning())
            scheduler.initialize({});
        return scheduler.submit(request, true);
    }

    static bool waitFor(const std::function<bool()> &condition, std::chrono::milliseconds timeout)
    {
        Clock::time_point deadline=Clock::now()+timeout;
        while(!condition())
        {
            if(Clock::now()>deadline)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return true;
    }
};

TEST_F(LlamaParallelSlotsTest, QueuedCancellationPreservesOccupiedAndIdleRecords)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.nParallel=2;
    options.nBatch=32;
    options.nUbatch=16;
    ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 512, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    std::vector<int32_t> warmPrompt(32, 14990);
    SlotJob warm;
    warm.promptTokens=&warmPrompt;
    ASSERT_EQ(engine->run(warm), ErrorCode::Success);
    ASSERT_EQ(engine->kvRecord(0), warmPrompt);

    StepGate gate;
    StepGate nextStep;
    std::atomic<bool> cancelRunning{false};
    CompletionRequest settings;
    settings.temperature=0.0;
    LlamaSampler sampler(engine->model(), settings, options, nullptr, std::nullopt);
    ASSERT_TRUE(sampler.valid());
    std::vector<int32_t> prompt(16, 14991);
    std::shared_ptr<SlotJob> running=std::make_shared<SlotJob>();
    running->promptTokens=&prompt;
    running->sampler=&sampler;
    running->maxTokens=16;
    int samples=0;
    running->shouldAbort=[&]() { if(samples>=3) nextStep.pause(); return cancelRunning.load(); };
    running->onToken=[&](int32_t) { if(++samples==3) gate.pause(); return false; };
    std::promise<ErrorCode> ended;
    std::future<ErrorCode> result=ended.get_future();
    running->onFinish=[&](ErrorCode code) { ended.set_value(code); };
    ASSERT_EQ(engine->submit(running), ErrorCode::Success);
    const bool paused=gate.wait();
    std::vector<std::vector<int32_t>> before;
    for(int id=0; id<2; ++id)
        before.push_back(engine->kvRecord(id));
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    if(!scheduler.isRunning())
        scheduler.initialize({});
    std::shared_ptr<InferenceJob> queued=scheduler.submit(request(THINK_MODEL_NAME), false);
    const bool handed=eventually([&]() { return SlotEngineTestAccess::queued(*engine, queued->id); });
    scheduler.cancel(queued->id);
    gate.release();
    const bool completed=waitForJob(queued, std::chrono::seconds(30));
    EXPECT_TRUE(paused);
    EXPECT_TRUE(handed);
    EXPECT_TRUE(completed);
    EXPECT_EQ(queued->result, ErrorCode::Cancelled);
    EXPECT_EQ(queued->promptTokens, 0);
    EXPECT_EQ(queued->cachedPromptTokens, 0);
    EXPECT_EQ(queued->completionTokens.load(), 0);
    for(int id=0; id<2; ++id)
        EXPECT_EQ(engine->kvRecord(id), before[id])<<id;
    EXPECT_EQ(before[0], warmPrompt);
    EXPECT_TRUE(before[1].empty()); // occupied slot
    cancelRunning.store(true);
    nextStep.release();
    if(result.wait_for(std::chrono::seconds(30))!=std::future_status::ready)
        engine->stop();
    ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(result.get(), ErrorCode::Cancelled);
    EXPECT_EQ(engine->kvRecord(0), warmPrompt);
}

TEST_F(LlamaParallelSlotsTest, CancelledSchedulerRetriesMatchColdOutputAndReportAvoidedPrefill)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.nBatch=32;
    options.nUbatch=16;
    options.reasoningBudget=0;
    ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 2048, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    scheduler.initialize({});
    CompletionRequest input=request(THINK_MODEL_NAME);
    input.max_tokens=16;
    input.ignore_eos=true;
    std::string text;
    for(int i=0; i<128; ++i)
        text+="The lighthouse keeper watches the sea. ";
    input.messages={{"user", text+"Continue with one sentence."}};

    for(bool duringGeneration:{false, true})
    {
        SCOPED_TRACE(duringGeneration?"generation":"prefill");
        std::atomic<uint64_t> jobId{0};
        bool cancelled=false;
        int processed=0;
        ASSERT_TRUE(SlotEngineTestAccess::exclusive(*engine, [&]()
        {
            SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
            {
                if(call!=SlotEngineTestAccess::BackendCall::Target)
                    return 0;
                const SlotEngineTestAccess::Snapshot progress=SlotEngineTestAccess::progress(*engine);
                processed+=progress.attempted;
                if(!cancelled&&(duringGeneration?progress.generated>=3:progress.prompt>=64))
                {
                    EXPECT_TRUE(eventually([&]() { return jobId.load()!=0; }));
                    scheduler.cancel(jobId.load());
                    cancelled=true;
                }
                return 0;
            });
        }));
        input.cache_prompt=false;
        std::shared_ptr<InferenceJob> interrupted=scheduler.submit(input, false);
        jobId.store(interrupted->id);
        ASSERT_TRUE(waitForJob(interrupted, std::chrono::seconds(60)));
        EXPECT_EQ(interrupted->result, ErrorCode::Cancelled);
        EXPECT_TRUE(cancelled);
        const int retained=static_cast<int>(engine->kvRecord(0).size());
        EXPECT_GT(retained, 0);
        EXPECT_EQ(retained, processed+(duringGeneration?interrupted->completionTokens.load()-1:0));
        if(!duringGeneration)
            EXPECT_EQ(retained, 96);
        EXPECT_GT(interrupted->promptTokens, 512);
        const int expectedCached=std::min(retained, interrupted->promptTokens-1);
        ASSERT_TRUE(SlotEngineTestAccess::exclusive(*engine, [&]() { processed=0; cancelled=true; }));
        input.cache_prompt=true;
        LogCapture log;
        std::shared_ptr<InferenceJob> retry=scheduler.submit(input, false);
        ASSERT_TRUE(waitForJob(retry, std::chrono::seconds(60)));
        ASSERT_EQ(retry->result, ErrorCode::Success)<<retry->errorDetail;
        EXPECT_EQ(retry->cachedPromptTokens, expectedCached);
        EXPECT_EQ(processed, retry->promptTokens-expectedCached);
        const int retryProcessed=processed;
        EXPECT_NE(log.text().find("cache_prompt: reusing "+std::to_string(expectedCached)), std::string::npos);
        std::vector<InferenceStats> history;
        ASSERT_TRUE(eventually([&]()
        {
            history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
            return std::any_of(history.begin(), history.end(),
                [&](const InferenceStats &stats) { return stats.jobId==retry->id; });
        }));
        const InferenceStats &stats=*std::find_if(history.begin(), history.end(),
            [&](const InferenceStats &entry) { return entry.jobId==retry->id; });
        EXPECT_EQ(stats.cachedPromptTokens, expectedCached);
        EXPECT_EQ(stats.promptTokens, retry->promptTokens);
        EXPECT_EQ(stats.completionTokens, retry->completionTokens.load());
        EXPECT_FALSE(stats.cancelled);
        EXPECT_NE(log.text().find("prompt="+std::to_string(retry->promptTokens)
            +" ("+std::to_string(expectedCached)+" cached"), std::string::npos);
        EXPECT_EQ(std::count_if(history.begin(), history.end(),
            [&](const InferenceStats &entry) { return entry.jobId==interrupted->id&&entry.cancelled; }), 1);
        ASSERT_TRUE(SlotEngineTestAccess::exclusive(*engine, [&]() { processed=0; }));
        input.cache_prompt=false;
        std::shared_ptr<InferenceJob> cold=scheduler.submit(input, false);
        ASSERT_TRUE(waitForJob(cold, std::chrono::seconds(60)));
        ASSERT_EQ(cold->result, ErrorCode::Success)<<cold->errorDetail;
        EXPECT_EQ(cold->cachedPromptTokens, 0);
        EXPECT_EQ(processed, cold->promptTokens);
        EXPECT_EQ(retry->resultText, cold->resultText);
        EXPECT_EQ(retry->completionTokens.load(), cold->completionTokens.load());
        ASSERT_TRUE(eventually([&]()
        {
            history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
            return std::any_of(history.begin(), history.end(),
                [&](const InferenceStats &entry) { return entry.jobId==cold->id; });
        }));
        const InferenceStats &coldStats=*std::find_if(history.begin(), history.end(),
            [&](const InferenceStats &entry) { return entry.jobId==cold->id; });
        EXPECT_EQ(coldStats.cachedPromptTokens, 0);
        EXPECT_EQ(coldStats.promptTokens, cold->promptTokens);
        // Also exercise the synchronous library provider on the same engine/settings.
        CompletionResponse library;
        ASSERT_EQ(ArbiterAI::instance().completion(input, library), ErrorCode::Success);
        EXPECT_EQ(library.text, cold->reply.content);
        EXPECT_EQ(library.usage.prompt_tokens, cold->promptTokens);
        std::cout<<(duringGeneration?"generation":"prefill")<<" cancellation: retained="<<retained
            <<", prompt="<<retry->promptTokens<<", cached="<<retry->cachedPromptTokens
            <<", retry processed="<<retryProcessed<<", cold processed="<<cold->promptTokens
            <<", output=["<<retry->resultText<<"]"<<std::endl;
        ASSERT_TRUE(SlotEngineTestAccess::exclusive(*engine, [&]() { SlotEngineTestAccess::inject(*engine, {}); }));
    }
}

TEST_F(LlamaParallelSlotsTest, CancellationAndContextFullRetainRecordsWhileANeighbourCompletes)
{
    if(!useModel("THINK_MODEL_PATH", THINK_MODEL_NAME))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    for(bool overflow:{false, true})
    {
        SCOPED_TRACE(overflow?"context full":"cancellation");
        RuntimeOptions options;
        options.nParallel=3;
        options.nBatch=32;
        options.nUbatch=16;
        ASSERT_EQ(ArbiterAI::instance().loadModel(THINK_MODEL_NAME, "test", 512, &options), ErrorCode::Success);
        {
            std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(THINK_MODEL_NAME);
            std::vector<int32_t> idlePrompt(32, 14989);
            SlotJob warm;
            warm.promptTokens=&idlePrompt;
            ASSERT_EQ(engine->run(warm), ErrorCode::Success);
            StepGate gate;
            int targetCalls=0;
            ASSERT_TRUE(SlotEngineTestAccess::exclusive(*engine, [&]()
            {
                SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
                {
                    if(call==SlotEngineTestAccess::BackendCall::Target&&++targetCalls==1)
                        gate.pause();
                    return 0;
                });
            }));
            CompletionRequest settings;
            settings.temperature=0.0;
            LlamaSampler affectedSampler(engine->model(), settings, options, nullptr, std::nullopt);
            LlamaSampler neighbourSampler(engine->model(), settings, options, nullptr, std::nullopt);
            ASSERT_TRUE(affectedSampler.valid());
            ASSERT_TRUE(neighbourSampler.valid());
            std::vector<int32_t> affectedPrompt(overflow?508:64, 14990);
            std::vector<int32_t> neighbourPrompt(16, 14991);
            std::vector<int32_t> affectedTokens;
            std::vector<int32_t> neighbourTokens;
            std::vector<int32_t> atFinish;
            int finishes=0;
            bool neighbourFinished=false;
            std::shared_ptr<SlotJob> affected=std::make_shared<SlotJob>();
            affected->promptTokens=&affectedPrompt;
            affected->sampler=&affectedSampler;
            affected->maxTokens=32;
            affected->onToken=[&](int32_t token) { affectedTokens.push_back(token); return false; };
            affected->shouldAbort=[&]() { return !overflow&&affectedTokens.size()==3; };
            std::promise<ErrorCode> affectedEnded;
            std::future<ErrorCode> affectedResult=affectedEnded.get_future();
            affected->onFinish=[&](ErrorCode code)
            {
                ++finishes;
                atFinish=engine->kvRecord(1);
                EXPECT_EQ(engine->kvRecord(0), idlePrompt);
                EXPECT_FALSE(neighbourFinished);
                EXPECT_GT(neighbourTokens.size(), 0u);
                EXPECT_LT(neighbourTokens.size(), 64u);
                EXPECT_TRUE(engine->kvRecord(2).empty());
                affectedEnded.set_value(code);
            };
            std::shared_ptr<SlotJob> neighbour=std::make_shared<SlotJob>();
            neighbour->promptTokens=&neighbourPrompt;
            neighbour->sampler=&neighbourSampler;
            // Enough work to remain live through the affected slot's prefill.
            neighbour->maxTokens=64;
            neighbour->onToken=[&](int32_t token) { neighbourTokens.push_back(token); return false; };
            std::promise<ErrorCode> neighbourEnded;
            std::future<ErrorCode> neighbourResult=neighbourEnded.get_future();
            neighbour->onFinish=[&](ErrorCode code)
            {
                neighbourFinished=true;
                neighbourEnded.set_value(code);
            };
            ASSERT_EQ(engine->submit(affected), ErrorCode::Success);
            const bool paused=gate.wait();
            const ErrorCode submitted=engine->submit(neighbour);
            gate.release();
            EXPECT_TRUE(paused);
            EXPECT_EQ(submitted, ErrorCode::Success);
            if(affectedResult.wait_for(std::chrono::seconds(60))!=std::future_status::ready
                ||neighbourResult.wait_for(std::chrono::seconds(60))!=std::future_status::ready)
                engine->stop();
            ASSERT_EQ(affectedResult.wait_for(std::chrono::seconds(1)), std::future_status::ready);
            ASSERT_EQ(neighbourResult.wait_for(std::chrono::seconds(1)), std::future_status::ready);
            EXPECT_EQ(affectedResult.get(), overflow?ErrorCode::GenerationError:ErrorCode::Cancelled);
            EXPECT_EQ(neighbourResult.get(), ErrorCode::Success)<<neighbour->errorDetail;
            EXPECT_EQ(finishes, 1);
            ASSERT_EQ(affectedTokens.size(), overflow?5u:3u);
            std::vector<int32_t> expected=affectedPrompt;
            expected.insert(expected.end(), affectedTokens.begin(), affectedTokens.end()-1);
            EXPECT_EQ(atFinish, expected);
            EXPECT_EQ(engine->kvRecord(1), expected);
            EXPECT_EQ(engine->kvRecord(0), idlePrompt);
            if(overflow)
                EXPECT_EQ(affected->errorDetail, "the request's context is full (512 cells) after 4 generated tokens");
            ASSERT_EQ(neighbourTokens.size(), 64u);
            std::vector<int32_t> healthy=neighbourPrompt;
            healthy.insert(healthy.end(), neighbourTokens.begin(), neighbourTokens.end());
            EXPECT_EQ(engine->kvRecord(2), healthy);
            ASSERT_TRUE(eventually([&]()
            {
                const std::vector<SlotStatus> status=engine->slotStatus();
                return std::all_of(status.begin(), status.end(),
                    [](const SlotStatus &slot) { return slot.state=="idle"; });
            }));
            for(const SlotStatus &slot:engine->slotStatus())
                EXPECT_EQ(slot.tokens, static_cast<int>(engine->kvRecord(slot.id).size()));
            ASSERT_TRUE(SlotEngineTestAccess::exclusive(*engine, [&]() { SlotEngineTestAccess::inject(*engine, {}); }));
            SlotJob retry;
            retry.promptTokens=&affectedPrompt;
            retry.cachePrompt=true;
            ASSERT_EQ(engine->run(retry), ErrorCode::Success);
            EXPECT_EQ(retry.cachedCells, static_cast<int>(affectedPrompt.size())-1);
            EXPECT_EQ(engine->kvRecord(0), idlePrompt);
            EXPECT_EQ(engine->kvRecord(2), healthy);
        }
        ASSERT_EQ(ArbiterAI::instance().unloadModel(THINK_MODEL_NAME), ErrorCode::Success);
    }
}

TEST_F(LlamaParallelSlotsTest, FourConcurrentRequestsEachGetTheirOwnNumber)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadParallel(4), ErrorCode::Success);
    ASSERT_EQ(ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME)->slotCount(), 4);

    const std::vector<std::string> numbers={"4817", "9236", "5150", "7703"};
    std::vector<Streamed> runs(numbers.size());
    // two on the server path (the scheduler) and two on the library path, at once
    std::vector<std::shared_ptr<InferenceJob>> jobs={submitStreaming(repeatRequest(numbers[0])),
        submitStreaming(repeatRequest(numbers[1]))};
    std::vector<std::thread> threads;
    threads.emplace_back(readStream, jobs[0], std::ref(runs[0]));
    threads.emplace_back(readStream, jobs[1], std::ref(runs[1]));
    threads.emplace_back(streamLibrary, repeatRequest(numbers[2]), std::ref(runs[2]));
    threads.emplace_back(streamLibrary, repeatRequest(numbers[3]), std::ref(runs[3]));
    for(std::thread &thread:threads)
        thread.join();

    Clock::time_point lastFirst=Clock::time_point::min();
    Clock::time_point firstEnd=Clock::time_point::max();
    for(size_t i=0; i<numbers.size(); ++i)
    {
        EXPECT_EQ(runs[i].result, ErrorCode::Success)<<numbers[i];
        EXPECT_NE(runs[i].text.find(numbers[i]), std::string::npos)<<numbers[i]<<": "<<runs[i].text;
        for(size_t other=0; other<numbers.size(); ++other)
        {
            if(other!=i)
                EXPECT_EQ(runs[i].text.find(numbers[other]), std::string::npos)<<numbers[i]<<": "<<runs[i].text;
        }
        lastFirst=std::max(lastFirst, runs[i].first);
        firstEnd=std::min(firstEnd, runs[i].end);
    }
    // they ran at once: every request had its first piece before any ended
    EXPECT_LT(lastFirst, firstEnd);
}

TEST_F(LlamaParallelSlotsTest, FourStreamsEachGetTheirFirstTokenBeforeAnyFinishes)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadParallel(4), ErrorCode::Success);

    const int tokens=96;
    std::vector<std::shared_ptr<InferenceJob>> jobs;
    for(int i=0; i<4; ++i)
        jobs.push_back(submitStreaming(longRequest(tokens)));
    std::vector<Streamed> runs(jobs.size());
    std::vector<std::thread> readers;
    for(size_t i=0; i<jobs.size(); ++i)
        readers.emplace_back(readStream, jobs[i], std::ref(runs[i]));
    for(std::thread &reader:readers)
        reader.join();

    Clock::time_point lastFirst=Clock::time_point::min();
    Clock::time_point firstEnd=Clock::time_point::max();
    for(size_t i=0; i<jobs.size(); ++i)
    {
        EXPECT_EQ(runs[i].result, ErrorCode::Success)<<i;
        EXPECT_EQ(jobs[i]->completionTokens.load(), tokens)<<i;
        lastFirst=std::max(lastFirst, runs[i].first);
        firstEnd=std::min(firstEnd, runs[i].end);
    }
    EXPECT_LT(lastFirst, firstEnd)<<"the last first token came "
        <<std::chrono::duration<double, std::milli>(lastFirst-firstEnd).count()<<" ms after a stream ended";
}

TEST_F(LlamaParallelSlotsTest, ADisconnectFreesItsSlotForAQueuedRequest)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadParallel(4), ErrorCode::Success);

    std::vector<std::shared_ptr<InferenceJob>> running;
    for(int i=0; i<4; ++i)
        running.push_back(submitStreaming(longRequest(4000)));
    ASSERT_TRUE(waitFor([&running]()
    {
        return std::all_of(running.begin(), running.end(),
            [](const std::shared_ptr<InferenceJob> &job) { return job->completionTokens.load()>0; });
    }, std::chrono::seconds(60)));

    // every slot is busy: the fifth waits
    std::shared_ptr<InferenceJob> fifth=submitStreaming(longRequest(8));
    ASSERT_TRUE(waitFor([&fifth]() { return fifth->stage.load()==InferenceStage::WaitingAccelerator; },
        std::chrono::seconds(30)));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_EQ(fifth->completionTokens.load(), 0);

    // the client of the first goes away, as the server cancels on a disconnect
    InferenceScheduler::instance().cancel(running[0]->id);
    EXPECT_TRUE(waitFor([&fifth]() { return fifth->complete.load(); }, std::chrono::seconds(10)));
    EXPECT_EQ(fifth->result, ErrorCode::Success);
    EXPECT_EQ(fifth->completionTokens.load(), 8);
    EXPECT_EQ(running[0]->result, ErrorCode::Cancelled);
    for(size_t i=1; i<running.size(); ++i)
        EXPECT_FALSE(running[i]->complete.load())<<i;

    for(const std::shared_ptr<InferenceJob> &job:running)
        InferenceScheduler::instance().cancel(job->id);
    for(const std::shared_ptr<InferenceJob> &job:running)
        EXPECT_TRUE(waitForJob(job, std::chrono::seconds(30)));
}

// cache_prompt per slot: each slot keeps the record of its own cells, and a
// request goes to the slot whose record it continues
TEST_F(LlamaParallelSlotsTest, AFollowUpTurnReusesItsSlotsPrefix)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadParallel(4), ErrorCode::Success);

    auto turn=[](const std::string &question)
    {
        CompletionRequest request;
        request.model=NOTHINK_MODEL_NAME;
        request.max_tokens=24;
        request.temperature=0.0;
        request.cache_prompt=true;
        request.messages={{"user", question}};
        return request;
    };
    CompletionRequest colours=turn("Name three colours.");
    CompletionRequest animals=turn("Name three animals.");
    CompletionResponse coloursReply;
    CompletionResponse animalsReply;
    ASSERT_EQ(ArbiterAI::instance().completion(colours, coloursReply), ErrorCode::Success);
    ASSERT_EQ(ArbiterAI::instance().completion(animals, animalsReply), ErrorCode::Success);

    const std::regex reuse(R"(reusing (\d+) of (\d+) prompt tokens)");
    for(std::pair<CompletionRequest *, CompletionResponse *> conversation:{std::make_pair(&colours, &coloursReply),
        std::make_pair(&animals, &animalsReply)})
    {
        CompletionRequest followUp=*conversation.first;
        followUp.messages.push_back({"assistant", conversation.second->text});
        followUp.messages.push_back({"user", "Now name one more."});
        LogCapture log;
        CompletionResponse reply;
        ASSERT_EQ(ArbiterAI::instance().completion(followUp, reply), ErrorCode::Success);
        std::string text=log.text();
        std::smatch match;
        ASSERT_TRUE(std::regex_search(text, match, reuse))<<conversation.first->messages[0].content<<":\n"<<text;
        std::cout<<conversation.first->messages[0].content<<" follow-up: "<<match[0]<<std::endl;
        // the whole first prompt is still in its slot's cells
        EXPECT_GE(std::stoi(match[1]), conversation.second->usage.prompt_tokens)<<match[0];
    }
}

// as llama-server: a request that does not name cache_prompt reuses, one that
// says false does not
TEST_F(LlamaParallelSlotsTest, CachePromptIsOnUnlessTheRequestSaysFalse)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    CompletionRequest request=repeatRequest("4817");
    request.cache_prompt.reset();
    CompletionResponse reply;
    ASSERT_EQ(ArbiterAI::instance().completion(request, reply), ErrorCode::Success);
    {
        LogCapture log;
        ASSERT_EQ(ArbiterAI::instance().completion(request, reply), ErrorCode::Success);
        EXPECT_NE(log.text().find("cache_prompt: reusing"), std::string::npos)<<log.text();
        EXPECT_NE(reply.text.find("4817"), std::string::npos)<<reply.text;
    }

    request.cache_prompt=false;
    LogCapture log;
    ASSERT_EQ(ArbiterAI::instance().completion(request, reply), ErrorCode::Success);
    EXPECT_EQ(log.text().find("reusing"), std::string::npos)<<log.text();
    EXPECT_NE(reply.text.find("4817"), std::string::npos)<<reply.text;
}

// prefill_yield: the generating slot goes on between the pieces of a long
// prompt, and neither reply suffers
TEST_F(LlamaParallelSlotsTest, ALongPromptTakesTurnsWithAGeneratingSlot)
{
    const std::string Hybrid="yield-hybrid-test";
    if(!useModel("MTP_MODEL_PATH", Hybrid))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";

    for(bool speculate:{false, true})
    {
        SCOPED_TRACE(speculate?"mtp":"no speculation");
        ModelRuntime::instance().unloadModel(Hybrid);
        RuntimeOptions options;
        options.specTypes=speculate?std::vector<std::string>{"mtp"}:std::vector<std::string>{"none"};
        options.nParallel=2;
        options.prefillYield=50;
        ASSERT_EQ(ArbiterAI::instance().loadModel(Hybrid, "test", 8192, &options), ErrorCode::Success);

        CompletionRequest story=longRequest(4000);
        story.model=Hybrid;
        std::shared_ptr<InferenceJob> generating=submitStreaming(story);
        ASSERT_TRUE(waitFor([&generating]() { return generating->completionTokens.load()>5; }, std::chrono::seconds(60)));

        std::string notes;
        for(int i=0; i<260; ++i)
            notes+="Note "+std::to_string(i)+": the lamp was checked and found clean. ";
        CompletionRequest question=LlamaReasoningBudgetTest::request(Hybrid);
        question.max_tokens=40;
        question.messages={{"user", "The secret number is 4817. "+notes+"What is the secret number? Answer with the number only."}};
        const int before=generating->completionTokens.load();
        std::shared_ptr<InferenceJob> asked=submitStreaming(question);
        ASSERT_TRUE(waitFor([&asked]() { return asked->completionTokens.load()>0||asked->complete.load(); }, std::chrono::seconds(180)));
        const int during=generating->completionTokens.load()-before;
        std::cout<<during<<" deltas while "<<asked->tokens.size()<<" prompt tokens were decoded"<<std::endl;
        EXPECT_GE(asked->tokens.size(), 2500u);
        EXPECT_GT(during, 15)<<"one or two a step without prefill_yield";

        EXPECT_TRUE(waitForJob(asked, std::chrono::seconds(60)));
        EXPECT_NE(asked->resultText.find("4817"), std::string::npos)<<asked->resultText;
        EXPECT_FALSE(generating->complete.load());
        InferenceScheduler::instance().cancel(generating->id);
        EXPECT_TRUE(waitForJob(generating, std::chrono::seconds(30)));
    }
}

class LlamaColdPrefillLifecycleTest : public LlamaParallelSlotsTest {
protected:
    static constexpr const char *Hybrid="cold-prefill-lifecycle";

    struct PrefillTrace {
        std::shared_ptr<SlotEngine> engine;
        std::atomic<int> contendedSteps{0};
        std::atomic<int> maxContendedPiece{0};
        std::atomic<int> maxLonePiece{0};

        explicit PrefillTrace(std::shared_ptr<SlotEngine> value):engine(std::move(value))
        {
            EXPECT_TRUE(SlotEngineTestAccess::exclusive(*engine, [&]()
            {
                SlotEngineTestAccess::inject(*engine, [this](SlotEngineTestAccess::BackendCall call)
                {
                    if(call!=SlotEngineTestAccess::BackendCall::Target)
                        return 0;
                    for(const SlotEngineTestAccess::PrefillStep &step:SlotEngineTestAccess::prefillSteps(*engine))
                    {
                        if(step.remaining<LongPromptTokens||step.attempted==0)
                            continue;
                        if(step.generators>0)
                        {
                            maxContendedPiece.store(std::max(maxContendedPiece.load(), step.attempted));
                            ++contendedSteps;
                        }
                        else
                            maxLonePiece.store(std::max(maxLonePiece.load(), step.attempted));
                    }
                    return 0;
                });
            }));
        }

        ~PrefillTrace()
        {
            SlotEngineTestAccess::exclusive(*engine, [&]() { SlotEngineTestAccess::inject(*engine, {}); });
        }
    };

    void loadContention(bool speculate, bool recreate)
    {
        RuntimeOptions options;
        options.nParallel=4;
        options.prefillYield=50;
        options.specTypes=speculate?std::vector<std::string>{"mtp"}:std::vector<std::string>{"none"};
        options.reasoningBudget=0;
        options.nBatch=1024;
        options.nUbatch=512;
        options.nThreads=8;
        options.nThreadsBatch=8;
        options.ctxCheckpoints=0;
        ASSERT_EQ(ArbiterAI::instance().loadModel(Hybrid, "test", 65536, &options), ErrorCode::Success);
        if(recreate)
        {
            ASSERT_EQ(ModelRuntime::instance().pinModel(Hybrid), ErrorCode::Success);
            ASSERT_EQ(ModelRuntime::instance().unloadModel(Hybrid), ErrorCode::Success);
            ASSERT_EQ(ModelRuntime::instance().getModelState(Hybrid)->state, ModelState::Ready);
            // No override: the original active load options must build the new engine.
            ASSERT_EQ(ArbiterAI::instance().loadModel(Hybrid, "test", 65536), ErrorCode::Success);
            ASSERT_EQ(ModelRuntime::instance().unpinModel(Hybrid), ErrorCode::Success);
        }
        const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Hybrid);
        ASSERT_NE(engine, nullptr);
        EXPECT_EQ(engine->slotCount(), 4);
        EXPECT_EQ(SlotEngineTestAccess::prefillYield(*engine), 50);
        EXPECT_EQ(SlotEngineTestAccess::hasSpeculation(*engine), speculate);
    }

    CompletionRequest coldRequest() const
    {
        CompletionRequest cold=LlamaReasoningBudgetTest::request(Hybrid);
        std::string notes;
        for(int i=0; i<650; ++i)
            notes+="Note "+std::to_string(i)+": the lamp was checked and found clean. ";
        cold.messages={{"user", "The secret number is 4817. "+notes+
            "What is the secret number? Answer with the number only."}};
        cold.max_tokens=16;
        return cold;
    }

    std::vector<std::shared_ptr<InferenceJob>> generators()
    {
        std::vector<std::shared_ptr<InferenceJob>> jobs;
        for(int i=0; i<3; ++i)
        {
            CompletionRequest story=longRequest(4000);
            story.model=Hybrid;
            jobs.push_back(submitStreaming(story));
        }
        EXPECT_TRUE(waitFor([&]()
        {
            return std::all_of(jobs.begin(), jobs.end(),
                [](const std::shared_ptr<InferenceJob> &job) { return job->completionTokens.load()>5; });
        }, std::chrono::seconds(60)));
        return jobs;
    }
};

TEST_F(LlamaColdPrefillLifecycleTest, EmbeddedColdPrefillSurvivesRetirementDisconnectAndReadyRecreation)
{
    if(!useModel("MTP_MODEL_PATH", Hybrid))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing (Qwen3.5 with nextn layers required)";
    for(bool speculate:{false, true})
    {
        SCOPED_TRACE(speculate?"mtp, recreated":"no speculation, fresh");
        ASSERT_NO_FATAL_FAILURE(loadContention(speculate, speculate));
        const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Hybrid);
        PrefillTrace trace(engine);
        const std::vector<std::shared_ptr<InferenceJob>> jobs=generators();
        std::vector<int> before;
        for(const std::shared_ptr<InferenceJob> &job:jobs)
            before.push_back(job->completionTokens.load());
        std::atomic<bool> firstCold{false};
        std::future<Streamed> cold=std::async(std::launch::async, [&]()
        {
            Streamed out;
            out.result=ArbiterAI::instance().streamingCompletion(coldRequest(), [&](const std::string &chunk)
            {
                firstCold=true;
                out.text+=chunk;
                ++out.pieces;
            });
            return out;
        });
        const bool overlap=waitFor([&]() { return trace.contendedSteps.load()>=2; }, std::chrono::seconds(60));
        EXPECT_TRUE(overlap);
        EXPECT_FALSE(firstCold.load());
        EXPECT_LE(trace.maxContendedPiece.load(), YieldingPieceTokens);

        // A client disconnect retires one generator while its neighbours and the cold prefill continue.
        InferenceScheduler::instance().cancel(jobs[0]->id);
        EXPECT_TRUE(waitForJob(jobs[0], std::chrono::seconds(30)));
        EXPECT_EQ(jobs[0]->result, ErrorCode::Cancelled);
        struct HttpHarness {
            server::RequestLimitsServer server;
            std::thread thread;
            ~HttpHarness()
            {
                server.stop();
                if(thread.joinable())
                    thread.join();
            }
        } harness;
        server::registerRoutes(harness.server);
        const int port=harness.server.bind_to_any_port("127.0.0.1");
        EXPECT_GT(port, 0);
        if(port>0)
        {
            harness.thread=std::thread([&]() { harness.server.listen_after_bind(); });
            harness.server.wait_until_ready();
            httplib::Client client("127.0.0.1", port);
            client.set_read_timeout(60);
            const nlohmann::json body={{"model", Hybrid}, {"messages", {{{"role", "user"},
                {"content", "Repeat this number exactly and say nothing else: 9236"}}}},
                {"max_tokens", 16}, {"temperature", 0}, {"cache_prompt", false}};
            const httplib::Result response=client.Post("/v1/chat/completions", body.dump(), "application/json");
            EXPECT_TRUE(response)<<response.error();
            if(response)
            {
                EXPECT_EQ(response->status, 200)<<response->body;
                const nlohmann::json value=nlohmann::json::parse(response->body, nullptr, false);
                EXPECT_TRUE(value.contains("choices"))<<response->body;
                if(value.contains("choices"))
                {
                    EXPECT_NE(value["choices"][0]["message"]["content"].get<std::string>().find("9236"),
                        std::string::npos)<<response->body;
                    EXPECT_EQ(value.value("timings", nlohmann::json::object()).value("cache_n", -1), 0);
                }
            }
        }
        EXPECT_FALSE(firstCold.load())<<"the HTTP request must retire while cold prefill is still active";
        for(size_t i=1; i<jobs.size(); ++i)
        {
            EXPECT_FALSE(jobs[i]->complete.load());
            EXPECT_GT(jobs[i]->completionTokens.load(), before[i]);
            InferenceScheduler::instance().cancel(jobs[i]->id);
        }
        for(size_t i=1; i<jobs.size(); ++i)
        {
            EXPECT_TRUE(waitForJob(jobs[i], std::chrono::seconds(30)));
            EXPECT_EQ(jobs[i]->result, ErrorCode::Cancelled);
        }
        for(const std::shared_ptr<InferenceJob> &job:jobs)
        {
            EXPECT_FALSE(job->resultText.empty());
            if(speculate)
                EXPECT_GT(job->draftTokens, 0)<<"the MTP path must actually draft tokens";
            else
                EXPECT_EQ(job->draftTokens, 0);
        }
        const bool completed=cold.wait_for(std::chrono::seconds(120))==std::future_status::ready;
        if(!completed)
            engine->stop();
        EXPECT_TRUE(completed);
        const Streamed out=cold.get();
        EXPECT_EQ(out.result, ErrorCode::Success);
        EXPECT_NE(out.text.find("4817"), std::string::npos)<<out.text;
        EXPECT_GT(trace.maxLonePiece.load(), YieldingPieceTokens)<<"a lone prefill stops yielding";
        std::cout<<"COLD_LIFECYCLE mtp="<<speculate<<" contended_steps="<<trace.contendedSteps.load()
            <<" max_contended_piece="<<trace.maxContendedPiece.load()
            <<" max_lone_piece="<<trace.maxLonePiece.load()<<std::endl;
        EXPECT_TRUE(waitFor([&]()
        {
            const std::vector<SlotStatus> status=engine->slotStatus();
            return std::all_of(status.begin(), status.end(), [](const SlotStatus &slot) { return slot.state=="idle"; });
        }, std::chrono::seconds(10)));
        ASSERT_EQ(ModelRuntime::instance().unloadModel(Hybrid), ErrorCode::Success);
    }
}

TEST_F(LlamaColdPrefillLifecycleTest, CancellationAndUnloadReleaseContendedSchedulerSlots)
{
    if(!useModel("MTP_MODEL_PATH", Hybrid))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing (Qwen3.5 with nextn layers required)";
    for(bool speculate:{false, true})
    {
        SCOPED_TRACE(speculate?"mtp":"no speculation");
        ASSERT_NO_FATAL_FAILURE(loadContention(speculate, false));
        const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Hybrid);
        PrefillTrace trace(engine);
        std::vector<std::shared_ptr<InferenceJob>> jobs=generators();
        const std::shared_ptr<InferenceJob> cancelled=submitStreaming(coldRequest());
        ASSERT_TRUE(waitFor([&]() { return trace.contendedSteps.load()>=2; }, std::chrono::seconds(60)));
        EXPECT_EQ(cancelled->completionTokens.load(), 0);
        InferenceScheduler::instance().cancel(cancelled->id);
        ASSERT_TRUE(waitForJob(cancelled, std::chrono::seconds(30)));
        EXPECT_EQ(cancelled->result, ErrorCode::Cancelled);
        Streamed disconnected;
        readStream(cancelled, disconnected);
        EXPECT_EQ(disconnected.result, ErrorCode::Cancelled);
        for(const std::shared_ptr<InferenceJob> &job:jobs)
            EXPECT_FALSE(job->complete.load());
        const int previousSteps=trace.contendedSteps.load();
        // Reoccupy the cancelled prefill's slot, then unload the entire contention group.
        jobs.push_back(submitStreaming(coldRequest()));
        ASSERT_TRUE(waitFor([&]() { return trace.contendedSteps.load()>=previousSteps+2; }, std::chrono::seconds(60)));
        EXPECT_LE(trace.maxContendedPiece.load(), YieldingPieceTokens);
        EXPECT_EQ(jobs.back()->completionTokens.load(), 0);
        for(const std::shared_ptr<InferenceJob> &job:jobs)
            EXPECT_FALSE(job->complete.load());
        ASSERT_EQ(ModelRuntime::instance().unloadModel(Hybrid), ErrorCode::Success);
        for(const std::shared_ptr<InferenceJob> &job:jobs)
        {
            EXPECT_TRUE(waitForJob(job, std::chrono::seconds(30)));
            EXPECT_EQ(job->result, ErrorCode::ModelNotLoaded);
            Streamed out;
            readStream(job, out);
            EXPECT_EQ(out.result, ErrorCode::ModelNotLoaded);
        }
        EXPECT_EQ(engine->context(), nullptr);
        EXPECT_EQ(ModelRuntime::instance().getSlotEngine(Hybrid), nullptr);
        for(int i=0; i<4; ++i)
            EXPECT_TRUE(engine->kvRecord(i).empty());
    }
}

// #916: a model unloaded to Ready and loaded again gets a new context, and
// its slots start without a record of the old one's cells
TEST_F(LlamaParallelSlotsTest, AReloadedModelStartsFromEmptySlots)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    ASSERT_EQ(ModelRuntime::instance().pinModel(NOTHINK_MODEL_NAME), ErrorCode::Success);

    CompletionRequest request=repeatRequest("4817");
    request.cache_prompt=true;
    CompletionResponse first;
    ASSERT_EQ(ArbiterAI::instance().completion(request, first), ErrorCode::Success);

    ASSERT_EQ(ModelRuntime::instance().unloadModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
    ASSERT_EQ(ModelRuntime::instance().getModelState(NOTHINK_MODEL_NAME)->state, ModelState::Ready);
    ASSERT_EQ(load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);

    LogCapture log;
    CompletionResponse again;
    ASSERT_EQ(ArbiterAI::instance().completion(request, again), ErrorCode::Success);
    EXPECT_EQ(log.text().find("reusing"), std::string::npos)<<log.text();
    EXPECT_NE(again.text.find("4817"), std::string::npos)<<again.text;
}

// AFFINITY_MODEL_PATH can be any small text GGUF, e.g. mm ref stories15m-moe-restored.
class LlamaSessionAffinityTest : public LlamaReasoningBudgetTest {
protected:
    static constexpr const char *Name="session-affinity-publication";

    void SetUp() override
    {
        LlamaReasoningBudgetTest::SetUp();
        if(!useModel("AFFINITY_MODEL_PATH", Name))
            GTEST_SKIP()<<"AFFINITY_MODEL_PATH not set or file missing";
    }

    ErrorCode loadAffinity(std::optional<int> seconds=std::nullopt, int parallel=1)
    {
        RuntimeOptions options;
        options.nParallel=parallel;
        options.nGpuLayers=0;
        options.nThreads=4;
        options.nThreadsBatch=4;
        options.nBatch=128;
        options.nUbatch=64;
        options.noKvOffload=true;
        options.flashAttn=false;
        options.specTypes=std::vector<std::string>{"none"};
        options.promptCacheAffinityProtectionSeconds=seconds;
        return ArbiterAI::instance().loadModel(Name, "test", 512, &options);
    }

    int prefill(const std::shared_ptr<SlotEngine> &engine, const std::vector<int32_t> &tokens,
        std::optional<std::string> key=std::nullopt, bool cachePrompt=true)
    {
        SlotJob job;
        job.promptTokens=&tokens;
        job.promptCacheKey=std::move(key);
        job.cachePrompt=cachePrompt;
        EXPECT_EQ(engine->run(job), ErrorCode::Success)<<job.errorDetail;
        EXPECT_EQ(job.promptCells, static_cast<int>(tokens.size()));
        return job.cachedCells;
    }

    int selected(const std::shared_ptr<SlotEngine> &engine, const std::vector<int32_t> &tokens,
        std::optional<std::string> key=std::nullopt, bool cachePrompt=true)
    {
        SlotJob job;
        job.promptTokens=&tokens;
        job.promptCacheKey=std::move(key);
        job.cachePrompt=cachePrompt;
        return SlotEngineTestAccess::selectedSlot(*engine, job);
    }
};

TEST_F(LlamaSessionAffinityTest, DisabledPinnedHostCannotHideResidentAffinity)
{
    auto &runtime=ModelRuntime::instance();
    runtime.setSessionCacheRamCap(128*1024*1024);
    ASSERT_EQ(loadAffinity(300, 2), ErrorCode::Success);
    auto engine=runtime.getSlotEngine(Name);
    const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    SlotEngineTestAccess::affinityClock(*engine, [now]() { return now; });
    const std::vector<int32_t> a{1, 10, 11, 12, 20, 21}, b{1, 10, 11, 12, 30, 31, 32};
    const std::vector<int32_t> newer{2, 20, 21, 22};
    auto follow=b;
    follow.push_back(33);
    ASSERT_EQ(prefill(engine, a, "A"), 0);
    // Protection sends the newer same-key entry to the other slot.
    ASSERT_EQ(prefill(engine, newer, "A"), 0);
    ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 1));
    auto hostFollow=newer;
    hostFollow.push_back(23);
    auto pin=SlotEngineTestAccess::pinBest(*engine, hostFollow);
    ASSERT_TRUE(pin);
    SlotEngineTestAccess::discardResident(*engine, 1);
    runtime.setSessionCacheRamCap(0);
    ASSERT_GT(runtime.getSessionCacheSnapshot().retainedBytes, 0u)<<"the in-use snapshot remains charged";
    ASSERT_EQ(prefill(engine, b, std::nullopt, false), 0);
    EXPECT_EQ(SlotEngineTestAccess::newestSharedOrder(*engine, "A"), 0u)<<"disabled host state is unavailable";
    EXPECT_TRUE(SlotEngineTestAccess::residentProtected(*engine, 0));
    EXPECT_EQ(selected(engine, follow, "A"), 0);
    EXPECT_EQ(prefill(engine, follow, "A"), 4);
    pin={};
    EXPECT_EQ(runtime.getSessionCacheSnapshot().retainedBytes, 0u);
}

TEST_F(LlamaSessionAffinityTest, SameKeyRequestOrderSurvivesReverseCompletionAndFailedNewerWork)
{
    auto &runtime=ModelRuntime::instance();
    for(const size_t cap:{size_t(0), size_t(1), size_t(128*1024*1024)})
    for(const bool cancelNewer:{false, true})
    {
        SCOPED_TRACE(cap);
        SCOPED_TRACE(cancelNewer);
        runtime.setSessionCacheRamCap(cap);
        ASSERT_EQ(loadAffinity(300, 2), ErrorCode::Success);
        auto engine=runtime.getSlotEngine(Name);
        auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
        SlotEngineTestAccess::affinityClock(*engine, [&]() { return now; });
        const std::vector<int32_t> a{1, 10, 11, 12, 20, 21}, b{1, 10, 11, 12, 30, 31, 32};
        CompletionRequest settings;
        settings.temperature=0;
        RuntimeOptions options;
        LlamaSampler sampler(engine->model(), settings, options, nullptr, std::nullopt);
        ASSERT_TRUE(sampler.valid());
        for(const int32_t token:a)
            sampler.accept(token, false);
        auto older=std::make_shared<SlotJob>(), newer=std::make_shared<SlotJob>();
        older->promptTokens=&a;
        older->promptCacheKey="A";
        older->cachePrompt=true;
        older->maxTokens=3;
        older->sampler=&sampler;
        older->onToken=[](int32_t) { return false; };
        newer->promptTokens=&b;
        newer->promptCacheKey="A";
        newer->cachePrompt=true;
        bool newerStarted=false, newerFinished=false;
        uint64_t newerOrder=0;
        newer->onStart=[&]() { newerStarted=true; };
        newer->shouldAbort=[&]() { return cancelNewer&&newerStarted; };
        newer->onFinish=[&](ErrorCode result)
        {
            EXPECT_EQ(result, cancelNewer?ErrorCode::Cancelled:ErrorCode::Success);
            newerFinished=true;
            newerOrder=SlotEngineTestAccess::affinity(*engine, 1).order;
            now+=std::chrono::seconds(20);
        };
        older->onStart=[&]()
        {
            // Submit while the preferred execution location really is busy.
            EXPECT_EQ(engine->submit(newer), ErrorCode::Success);
        };
        std::promise<ErrorCode> done;
        auto result=done.get_future();
        older->onFinish=[&](ErrorCode code)
        {
            EXPECT_TRUE(newerFinished)<<"the older inference must finish last";
            done.set_value(code);
        };
        ASSERT_EQ(engine->submit(older), ErrorCode::Success);
        if(result.wait_for(std::chrono::seconds(30))!=std::future_status::ready)
            engine->stop();
        ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
        ASSERT_EQ(result.get(), ErrorCode::Success);
        ASSERT_TRUE(newerStarted);
        EXPECT_EQ(older->cachedCells, 0);
        EXPECT_EQ(newer->cachedCells, 0)<<"busy mutable state is never copied";
        const auto old=SlotEngineTestAccess::affinity(*engine, 0);
        const auto recent=SlotEngineTestAccess::affinity(*engine, 1);
        EXPECT_EQ(old.successfulUse, now);
        EXPECT_EQ(recent.order, newerOrder);
        auto follow=b;
        follow.push_back(33);
        SlotJob lookup;
        lookup.promptTokens=&follow;
        lookup.promptCacheKey="A";
        lookup.cachePrompt=true;
        EXPECT_EQ(SlotEngineTestAccess::preferredResident(*engine, lookup), cancelNewer?0:1);
        EXPECT_EQ(SlotEngineTestAccess::residentProtected(*engine, 0), cancelNewer);
        EXPECT_EQ(SlotEngineTestAccess::residentProtected(*engine, 1), !cancelNewer);
        if(cancelNewer)
        {
            EXPECT_FALSE(recent);
            // A subsequent failed newer request has a separate valid survivor.
            const std::vector<int32_t> unrelated{2, 20, 21, 22};
            auto failed=std::make_shared<SlotJob>();
            failed->promptTokens=&unrelated;
            failed->promptCacheKey="A";
            failed->cachePrompt=true;
            bool started=false;
            failed->onStart=[&]() { started=true; };
            failed->shouldAbort=[&]() { return started; };
            std::promise<ErrorCode> failedDone;
            auto failedResult=failedDone.get_future();
            failed->onFinish=[&](ErrorCode code) { failedDone.set_value(code); };
            ASSERT_EQ(engine->submit(failed), ErrorCode::Success);
            if(failedResult.wait_for(std::chrono::seconds(30))!=std::future_status::ready)
                engine->stop();
            ASSERT_EQ(failedResult.wait_for(std::chrono::seconds(1)), std::future_status::ready);
            EXPECT_EQ(failedResult.get(), ErrorCode::Cancelled);
            EXPECT_EQ(SlotEngineTestAccess::affinity(*engine, 0).order, old.order);
            EXPECT_EQ(SlotEngineTestAccess::affinity(*engine, 0).successfulUse, old.successfulUse);
            EXPECT_EQ(SlotEngineTestAccess::preferredResident(*engine, lookup), 0);
        }
        else
        {
            EXPECT_GT(recent.order, old.order);
            EXPECT_EQ(recent.successfulUse, now-std::chrono::seconds(20));
        }
        ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
    }
}

TEST_F(LlamaSessionAffinityTest, CancelledConfirmedStateAndEmbeddingFollowExistingRetention)
{
    auto &runtime=ModelRuntime::instance();
    for(const size_t cap:{size_t(0), size_t(128*1024*1024)})
    {
        SCOPED_TRACE(cap);
        runtime.setSessionCacheRamCap(cap);
        ASSERT_EQ(loadAffinity(300), ErrorCode::Success);
        auto engine=runtime.getSlotEngine(Name);
        const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
        SlotEngineTestAccess::affinityClock(*engine, [now]() { return now; });
        const std::vector<int32_t> prefix(16, 100), prompt(200, 100);
        ASSERT_EQ(prefill(engine, prefix, "A"), 0);
        SlotJob cancelled;
        cancelled.promptTokens=&prompt;
        cancelled.promptCacheKey="A";
        cancelled.cachePrompt=true;
        cancelled.shouldAbort=[&]() { return SlotEngineTestAccess::progress(*engine).prompt>=128; };
        ASSERT_EQ(engine->run(cancelled), ErrorCode::Cancelled);
        EXPECT_EQ(cancelled.cachedCells, 16);
        EXPECT_EQ(engine->kvRecord(0).size(), 144u);
        EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine))<<"retained cancelled cells grant no affinity";
        const auto before=runtime.getSessionCacheSnapshot();
        EXPECT_EQ(prefill(engine, prompt, "A", false), 0);
        EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, before.hits)<<"cache_prompt:false bypasses host lookup";
        EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine));
        ASSERT_EQ(prefill(engine, prefix, "A"), 15);
        const auto owner=SlotEngineTestAccess::affinity(*engine);
        std::vector<float> embedding;
        std::string error;
        engine->embed({101, 102}, embedding, error);
        EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine));
        EXPECT_TRUE(engine->kvRecord(0).empty());
        EXPECT_EQ(SlotEngineTestAccess::newestSharedOrder(*engine, "A"), cap?owner.order:0u);
        auto follow=prefix;
        follow.push_back(101);
        EXPECT_EQ(prefill(engine, follow, "A"), cap?16:0);
        ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
        EXPECT_EQ(runtime.getSessionCacheSnapshot().retainedBytes, 0u);
        ASSERT_EQ(loadAffinity(300), ErrorCode::Success);
        engine=runtime.getSlotEngine(Name);
        EXPECT_EQ(prefill(engine, follow, "A"), 0)<<"no binding survives engine replacement";
        ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
    }
}

TEST_F(LlamaSessionAffinityTest, ResponseCacheHitsDoNotCreateOrRefreshKvAffinity)
{
    ASSERT_EQ(loadAffinity(300), ErrorCode::Success);
    auto engine=ModelRuntime::instance().getSlotEngine(Name);
    auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    SlotEngineTestAccess::affinityClock(*engine, [&]() { return now; });
    const std::filesystem::path dir=test::configTestRoot()/"affinity-response-cache";
    ArbiterAI ai(true, dir, std::chrono::hours(1));
    ai.initialized=true;
    CompletionRequest request;
    request.model=Name;
    request.messages={{"user", "Once upon a time"}};
    request.max_tokens=1;
    request.temperature=0;
    request.prompt_cache_key="A";
    CompletionResponse response;
    ASSERT_EQ(ai.completion(request, response), ErrorCode::Success);
    const auto owner=SlotEngineTestAccess::affinity(*engine);
    ASSERT_EQ(owner.key, "A");
    now+=std::chrono::seconds(299);
    for(const std::optional<std::string> key:{std::optional<std::string>(), std::optional<std::string>(""),
        std::optional<std::string>("B"), std::optional<std::string>("A")})
    {
        request.prompt_cache_key=key;
        ASSERT_EQ(ai.completion(request, response), ErrorCode::Success);
        const auto after=SlotEngineTestAccess::affinity(*engine);
        EXPECT_EQ(after.key, owner.key);
        EXPECT_EQ(after.order, owner.order)<<"a response-cache hit cannot run local inference";
        EXPECT_EQ(after.successfulUse, owner.successfulUse);
    }
    now+=std::chrono::seconds(1);
    EXPECT_FALSE(SlotEngineTestAccess::residentProtected(*engine, 0));
    SlotEngineTestAccess::discardResident(*engine, 0);
    ASSERT_EQ(ai.completion(request, response), ErrorCode::Success);
    EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine))<<"a response hit cannot create a binding";
    EXPECT_TRUE(engine->kvRecord(0).empty());
}

TEST_F(LlamaSessionAffinityTest, ScheduledNamedSelectionUsesActualPrefixAndMatchesDirectColdControl)
{
    auto &runtime=ModelRuntime::instance();
    for(const size_t cap:{size_t(0), size_t(128*1024*1024)})
    {
        SCOPED_TRACE(cap);
        runtime.setSessionCacheRamCap(cap);
        ASSERT_EQ(loadAffinity(0, 2), ErrorCode::Success);
        auto engine=runtime.getSlotEngine(Name);
        CompletionRequest request;
        request.model=Name;
        request.messages={{"user", "Once upon a time there was a little bird."}};
        request.max_tokens=1;
        request.temperature=0;
        request.prompt_cache_key="A";
        std::vector<int32_t> prompt;
        std::string formatted;
        Llama provider;
        const auto model=ModelManager::instance().getModelInfo(Name).value();
        ASSERT_EQ(provider.tokenizePrompt(engine->model(), request, model, std::nullopt, prompt, formatted),
            ErrorCode::Success);
        ASSERT_GT(prompt.size(), 8u);
        auto a=prompt;
        const size_t shared=prompt.size()/2;
        a[shared]=(a[shared]+1)%llama_vocab_n_tokens(llama_model_get_vocab(engine->model()));
        ASSERT_EQ(prefill(engine, a, "A"), 0);
        ASSERT_EQ(prefill(engine, prompt, std::nullopt, false), 0);
        EXPECT_EQ(selected(engine, prompt), 1)<<"ordinary selection prefers the complete prompt";
        auto warm=schedule(request);
        ASSERT_EQ(warm->result, ErrorCode::Success)<<warm->errorDetail;
        EXPECT_EQ(warm->cachedPromptTokens, static_cast<int>(shared));
        EXPECT_EQ(SlotEngineTestAccess::affinity(*engine, 0).key, "A");
        EXPECT_EQ(engine->kvRecord(1), prompt)<<"named selection leaves the better ordinary candidate intact";
        request.cache_prompt=false;
        int decoded=0;
        SlotEngineTestAccess::exclusive(*engine, [&]()
        {
            SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
            {
                if(call==SlotEngineTestAccess::BackendCall::Target)
                    for(int id=0; id<engine->slotCount(); ++id)
                        decoded+=SlotEngineTestAccess::progress(*engine, id).attempted;
                return 0;
            });
        });
        CompletionResponse cold;
        ASSERT_EQ(ArbiterAI::instance().completion(request, cold), ErrorCode::Success);
        EXPECT_EQ(cold.usage.prompt_tokens, warm->promptTokens);
        EXPECT_EQ(decoded, warm->promptTokens)<<"the direct cold control decodes every prompt cell";
        EXPECT_EQ(cold.usage.completion_tokens, warm->completionTokens.load());
        EXPECT_EQ(cold.text, warm->reply.content);
        SlotEngineTestAccess::exclusive(*engine, [&]() { SlotEngineTestAccess::inject(*engine, {}); });
        ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
    }
}

TEST_F(LlamaSessionAffinityTest, KeyedTokenAndAdapterMismatchesMatchColdPrefill)
{
    const auto adapterPath=modelFileFromEnv("AFFINITY_LORA_PATH");
    if(adapterPath.empty())
        GTEST_SKIP()<<"AFFINITY_LORA_PATH not set or file missing";
    auto &runtime=ModelRuntime::instance();
    for(const size_t cap:{size_t(0), size_t(1), size_t(128*1024*1024)})
    {
        SCOPED_TRACE(cap);
        runtime.setSessionCacheRamCap(cap);
        ASSERT_EQ(loadAffinity(300), ErrorCode::Success);
        auto engine=runtime.getSlotEngine(Name);
        std::unique_ptr<llama_adapter_lora, decltype(&llama_adapter_lora_free)> adapter(
            llama_adapter_lora_init(engine->model(), adapterPath.string().c_str()), llama_adapter_lora_free);
        ASSERT_NE(adapter, nullptr);
        const std::vector<int32_t> a{1, 10, 11, 12, 20, 21};
        for(const bool changeAdapter:{false, true})
        {
            SCOPED_TRACE(changeAdapter);
            ASSERT_EQ(prefill(engine, a, "A", false), 0);
            ASSERT_EQ(prefill(engine, a, "A"), 5);
            auto changed=a;
            if(!changeAdapter)
                changed[0]=2;
            int processed=0;
            SlotEngineTestAccess::exclusive(*engine, [&]()
            {
                SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
                {
                    if(call==SlotEngineTestAccess::BackendCall::Target)
                        processed+=SlotEngineTestAccess::progress(*engine).attempted;
                    return 0;
                });
            });
            std::vector<int32_t> output;
            for(const bool cachePrompt:{true, false})
            {
                processed=0;
                CompletionRequest settings;
                settings.temperature=0;
                RuntimeOptions options;
                LlamaSampler sampler(engine->model(), settings, options, nullptr, std::nullopt);
                ASSERT_TRUE(sampler.valid());
                for(const int32_t token:changed)
                    sampler.accept(token, false);
                SlotJob job;
                job.promptTokens=&changed;
                job.promptCacheKey="A";
                job.cachePrompt=cachePrompt;
                if(changeAdapter)
                {
                    job.lora.adapters={adapter.get()};
                    job.lora.scales={1.0f};
                }
                job.sampler=&sampler;
                job.maxTokens=1;
                job.onToken=[&](int32_t token) { output.push_back(token); return true; };
                ASSERT_EQ(engine->run(job), ErrorCode::Success)<<job.errorDetail;
                EXPECT_EQ(job.cachedCells, 0)<<"a key cannot make changed tokens/adapters reusable";
                EXPECT_EQ(processed, static_cast<int>(changed.size()))<<"every incompatible cell is decoded";
                EXPECT_EQ(engine->kvRecord(0), changed);
            }
            ASSERT_EQ(output.size(), 2u);
            EXPECT_GE(output.front(), 0);
            EXPECT_EQ(output.front(), output.back())<<"this full-prefill CPU control has the same first greedy token";
            SlotEngineTestAccess::exclusive(*engine, [&]() { SlotEngineTestAccess::inject(*engine, {}); });
        }
        engine->stop();
        adapter.reset();
        ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
    }
}

TEST_F(LlamaSessionAffinityTest, NamedHostBeatsLongerResidentAndHostPrefixesAfterRelocation)
{
    auto &runtime=ModelRuntime::instance();
    for(const int seconds:{0, 300})
    {
        SCOPED_TRACE(seconds);
        runtime.setSessionCacheRamCap(128*1024*1024);
        ASSERT_EQ(loadAffinity(seconds, 2), ErrorCode::Success);
        auto engine=runtime.getSlotEngine(Name);
        auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
        SlotEngineTestAccess::affinityClock(*engine, [&]() { return now; });
        const std::vector<int32_t> a{1, 10, 11, 12, 20, 21}, b{1, 10, 11, 12, 30, 31, 32}, c{2, 20, 21};
        auto follow=b;
        follow.push_back(33);
        ASSERT_EQ(prefill(engine, a, "A"), 0);
        const auto original=SlotEngineTestAccess::affinity(*engine, 0);
        ASSERT_EQ(prefill(engine, b, std::nullopt, false), 0);
        ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 0));
        SlotEngineTestAccess::discardResident(*engine, 0);
        ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 1));
        ASSERT_EQ(prefill(engine, c), 0);
        now+=std::chrono::seconds(300); // expiry leaves lookup intact
        const size_t hits=runtime.getSessionCacheSnapshot().hits;
        EXPECT_EQ(prefill(engine, follow, "A"), 4)<<"named host A beats both seven-cell B copies";
        EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, hits+1);
        EXPECT_EQ(SlotEngineTestAccess::affinity(*engine, 1).key, "A");
        EXPECT_GT(SlotEngineTestAccess::affinity(*engine, 1).order, original.order);
        ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
        EXPECT_EQ(runtime.getSessionCacheSnapshot().retainedBytes, 0u);
    }
}

TEST_F(LlamaSessionAffinityTest, FailedPreferredHostFallsBackWithoutFalseHits)
{
    auto &runtime=ModelRuntime::instance();
    runtime.setSessionCacheRamCap(128*1024*1024);
    ASSERT_EQ(loadAffinity(0, 2), ErrorCode::Success);
    auto engine=runtime.getSlotEngine(Name);
    const std::vector<int32_t> a{1, 10, 11, 12, 20, 21}, b{1, 10, 11, 12, 30, 31, 32}, c{2, 20, 21};
    auto followA=a, followB=b;
    followA.push_back(22);
    followB.push_back(33);
    ASSERT_EQ(prefill(engine, a, "A"), 0);
    ASSERT_EQ(prefill(engine, b, std::nullopt, false), 0);
    ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 0));
    SlotEngineTestAccess::discardResident(*engine, 0);
    ASSERT_EQ(prefill(engine, c), 0);
    ASSERT_TRUE(SlotEngineTestAccess::refuseSharedTarget(*engine, followA));
    const auto before=runtime.getSessionCacheSnapshot();
    EXPECT_EQ(prefill(engine, followB, "A"), 7)<<"failed named restore must fall back to outgoing B saved before destruction";
    EXPECT_EQ(runtime.getSessionCacheSnapshot().restoreFailures, before.restoreFailures+1);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, before.hits+1);
    EXPECT_EQ(engine->kvRecord(1), followB);
    // A new key with no shared prefix cannot trigger an unnecessary restore.
    ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 1));
    SlotEngineTestAccess::discardResident(*engine, 1);
    auto followC=c;
    followC.push_back(22);
    const auto unusable=runtime.getSessionCacheSnapshot();
    EXPECT_EQ(prefill(engine, followC, "A"), 3);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, unusable.hits);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().restoreFailures, unusable.restoreFailures);
    ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
}

TEST_F(LlamaSessionAffinityTest, NewerResidentReleasesOldAndDuplicateHostProtection)
{
    auto &runtime=ModelRuntime::instance();
    for(const int owner:{0, 1, 2}) // host only, newer resident, duplicate resident
    {
        SCOPED_TRACE(owner);
        runtime.setSessionCacheRamCap(128*1024*1024);
        ASSERT_EQ(loadAffinity(300, 2), ErrorCode::Success);
        auto engine=runtime.getSlotEngine(Name);
        const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
        SlotEngineTestAccess::affinityClock(*engine, [now]() { return now; });
        const std::vector<int32_t> a{1, 10, 11, 12}, b{2, 20, 21, 22}, newer{3, 30, 31, 32};
        ASSERT_EQ(prefill(engine, a, "A"), 0);
        ASSERT_EQ(prefill(engine, b), 0);
        const auto old=SlotEngineTestAccess::affinity(*engine, 0);
        ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 0));
        ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 1));
        if(owner!=2)
        {
            SlotEngineTestAccess::discardResident(*engine, 0);
            if(owner==1)
            {
                ASSERT_EQ(prefill(engine, newer, "A"), 0);
                ASSERT_GT(SlotEngineTestAccess::affinity(*engine, 0).order, old.order);
            }
        }
        ASSERT_EQ(SlotEngineTestAccess::newestSharedOrder(*engine, "A"), old.order);
        const auto before=runtime.getSessionCacheSnapshot();
        runtime.setSessionCacheRamCap(before.retainedBytes);
        auto replacement=b;
        ++replacement.back();
        ASSERT_EQ(prefill(engine, replacement, std::nullopt, false), 0);
        const int replacementSlot=engine->kvRecord(0)==replacement?0:1;
        ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, replacementSlot));
        EXPECT_EQ(SlotEngineTestAccess::newestSharedOrder(*engine, "A"), owner==0?old.order:0u)
            <<"a resident owner suppresses protection of both older and equal host copies";
        EXPECT_EQ(runtime.getSessionCacheSnapshot().evictions, before.evictions+1);
        EXPECT_EQ(SlotEngineTestAccess::residentProtected(*engine, 0), owner!=0);
        if(owner!=0)
            EXPECT_EQ(SlotEngineTestAccess::affinity(*engine, 0).successfulUse, now);
        ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
    }
}

TEST_F(LlamaSessionAffinityTest, SharedAdmissionAndRelocationPreserveSuccessfulPublication)
{
    auto &runtime=ModelRuntime::instance();
    runtime.setSessionCacheRamCap(128*1024*1024);
    ASSERT_EQ(loadAffinity(0, 2), ErrorCode::Success);
    auto engine=runtime.getSlotEngine(Name);
    auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    SlotEngineTestAccess::affinityClock(*engine, [&]() { return now; });
    const std::vector<int32_t> a{1, 10, 11, 12, 20, 21}, b{2, 20, 21}, c{3, 30, 31};
    ASSERT_EQ(prefill(engine, a, "A"), 0);
    const auto original=SlotEngineTestAccess::affinity(*engine, 0);
    ASSERT_TRUE(original);
    ASSERT_EQ(prefill(engine, b), 0);
    now+=std::chrono::seconds(299);
    ASSERT_EQ(prefill(engine, c), 0); // A is displaced into the existing shared store.
    EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine, 0));
    auto follow=a;
    follow.push_back(22);
    const size_t hits=runtime.getSessionCacheSnapshot().hits;
    ASSERT_EQ(SlotEngineTestAccess::restoreBest(*engine, 1, follow), 6);
    const auto relocated=SlotEngineTestAccess::affinity(*engine, 1);
    EXPECT_EQ(relocated.key, original.key);
    EXPECT_EQ(relocated.order, original.order);
    EXPECT_EQ(relocated.successfulUse, original.successfulUse);
    EXPECT_TRUE(relocated.protectedAt(now, 300));
    now+=std::chrono::seconds(1);
    EXPECT_FALSE(relocated.protectedAt(now, 300));
    EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, hits+1);
    ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 1));
    SlotEngineTestAccess::discardResident(*engine, 1);
    ASSERT_EQ(SlotEngineTestAccess::restoreBest(*engine, 0, follow), 6);
    const auto copied=SlotEngineTestAccess::affinity(*engine, 0);
    EXPECT_EQ(copied.key, original.key);
    EXPECT_EQ(copied.order, original.order);
    EXPECT_EQ(copied.successfulUse, original.successfulUse);
    runtime.setSessionCacheRamCap(0);
    EXPECT_EQ(selected(engine, follow, "A"), 0)<<"resident copy survives last host eviction";
    SlotEngineTestAccess::discardResident(*engine, 0);
    EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine, 0));
    EXPECT_EQ(SlotEngineTestAccess::restoreBest(*engine, 1, follow), 0);
    ASSERT_EQ(ModelRuntime::instance().unloadModel(Name), ErrorCode::Success);
}

TEST_F(LlamaSessionAffinityTest, IdenticalSnapshotsPreserveNewNamedPublication)
{
    auto &runtime=ModelRuntime::instance();
    runtime.setSessionCacheRamCap(128*1024*1024);
    ASSERT_EQ(loadAffinity(0), ErrorCode::Success);
    auto engine=runtime.getSlotEngine(Name);
    const std::vector<int32_t> tokens{1, 10, 11, 12, 20, 21};
    ASSERT_EQ(prefill(engine, tokens, "A"), 0);
    ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 0));
    ASSERT_GT(prefill(engine, tokens, "B"), 0);
    const auto owner=SlotEngineTestAccess::affinity(*engine);
    ASSERT_EQ(owner.key, "B");
    ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 0));
    EXPECT_EQ(SlotEngineTestAccess::newestSharedOrder(*engine, "B"), owner.order)
        <<"identical token/state payloads cannot discard a new named publication";
    const auto saved=runtime.getSessionCacheSnapshot();
    ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 0));
    EXPECT_EQ(runtime.getSessionCacheSnapshot().saves, saved.saves)
        <<"an identical copy of the same publication still deduplicates";
    SlotEngineTestAccess::discardResident(*engine, 0);
    auto follow=tokens;
    follow.push_back(22);
    ASSERT_EQ(SlotEngineTestAccess::restoreBest(*engine, 0, follow), tokens.size());
    const auto restored=SlotEngineTestAccess::affinity(*engine);
    EXPECT_EQ(restored.key, owner.key);
    EXPECT_EQ(restored.order, owner.order);
    EXPECT_EQ(restored.successfulUse, owner.successfulUse);
    ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
}

TEST_F(LlamaSessionAffinityTest, RestoreReservesAffinityStringTerminatorAtExactCap)
{
    auto &runtime=ModelRuntime::instance();
    for(const bool includeTerminator:{false, true})
    {
        SCOPED_TRACE(includeTerminator);
        runtime.setSessionCacheRamCap(128*1024*1024);
        ASSERT_EQ(loadAffinity(0), ErrorCode::Success);
        auto engine=runtime.getSlotEngine(Name);
        const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
        SlotEngineTestAccess::affinityClock(*engine, [now]() { return now; });
        const std::string key(256, 'A');
        const std::vector<int32_t> a{1, 10, 11, 12, 20, 21};
        ASSERT_EQ(prefill(engine, a, key), 0);
        const auto original=SlotEngineTestAccess::affinity(*engine);
        ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 0));
        SlotEngineTestAccess::discardResident(*engine, 0);
        const auto saved=runtime.getSessionCacheSnapshot();
        ASSERT_EQ(saved.entries, 1u);
        // The pinned host entry and new resident buffers must fit together,
        // including the long string's terminating byte.
        runtime.setSessionCacheRamCap(saved.retainedBytes+key.size()+a.size()*sizeof(int32_t)
            +(includeTerminator?1:0));
        auto follow=a;
        follow.push_back(22);
        EXPECT_EQ(SlotEngineTestAccess::restoreBest(*engine, 0, follow), includeTerminator?6:0);
        const auto restored=runtime.getSessionCacheSnapshot();
        EXPECT_EQ(restored.hits, saved.hits+(includeTerminator?1:0));
        EXPECT_EQ(restored.restoreFailures, saved.restoreFailures+(includeTerminator?0:1));
        EXPECT_EQ(restored.reservedBytes, 0u);
        EXPECT_LE(restored.peakOwnedBytes, restored.capBytes);
        if(includeTerminator)
        {
            EXPECT_EQ(engine->kvRecord(0), a);
            const auto relocated=SlotEngineTestAccess::affinity(*engine);
            EXPECT_EQ(relocated.key, key);
            EXPECT_EQ(relocated.order, original.order);
            EXPECT_EQ(relocated.successfulUse, original.successfulUse);
        }
        else
        {
            EXPECT_TRUE(engine->kvRecord(0).empty());
            EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine));
        }
        ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
        EXPECT_EQ(runtime.getSessionCacheSnapshot().retainedBytes, 0u);
    }
}

TEST_F(LlamaSessionAffinityTest, NewestSharedOwnerAndDuplicateResidentLocationsStaySingular)
{
    auto &runtime=ModelRuntime::instance();
    constexpr size_t cap=128*1024*1024;
    runtime.setSessionCacheRamCap(cap);
    ASSERT_EQ(loadAffinity(300, 2), ErrorCode::Success);
    auto engine=runtime.getSlotEngine(Name);
    const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    SlotEngineTestAccess::affinityClock(*engine, [now]() { return now; });
    const std::vector<int32_t> a{1, 10, 11, 12}, b{2, 20, 21, 22};
    auto followA=a, followB=b;
    followA.push_back(13);
    followB.push_back(23);
    SlotJob lookup;
    lookup.promptTokens=&followA;
    lookup.promptCacheKey="A";
    lookup.cachePrompt=true;
    ASSERT_EQ(prefill(engine, a, "A"), 0);
    const auto older=SlotEngineTestAccess::affinity(*engine, 0);
    ASSERT_EQ(prefill(engine, b, "A"), 0);
    ASSERT_GT(SlotEngineTestAccess::affinity(*engine, 1).order, older.order);
    ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 1));
    SlotEngineTestAccess::discardResident(*engine, 1);
    EXPECT_EQ(SlotEngineTestAccess::preferredResident(*engine, lookup), -1);
    EXPECT_FALSE(SlotEngineTestAccess::residentProtected(*engine, 0));
    runtime.setSessionCacheRamCap(0);
    EXPECT_EQ(SlotEngineTestAccess::preferredResident(*engine, lookup), 0)<<"last-copy eviction reveals the older survivor";
    EXPECT_TRUE(SlotEngineTestAccess::residentProtected(*engine, 0));
    runtime.setSessionCacheRamCap(cap);
    ASSERT_EQ(prefill(engine, b, "A"), 0);
    const auto newest=SlotEngineTestAccess::affinity(*engine, 1);
    ASSERT_TRUE(SlotEngineTestAccess::saveResident(*engine, 1));
    SlotEngineTestAccess::discardResident(*engine, 1);
    ASSERT_EQ(SlotEngineTestAccess::restoreBest(*engine, 0, followB), 4);
    ASSERT_EQ(SlotEngineTestAccess::restoreBest(*engine, 1, followB), 4);
    lookup.promptTokens=&followB;
    EXPECT_EQ(SlotEngineTestAccess::preferredResident(*engine, lookup), 0);
    EXPECT_TRUE(SlotEngineTestAccess::residentProtected(*engine, 0));
    EXPECT_FALSE(SlotEngineTestAccess::residentProtected(*engine, 1));
    for(const int id:{0, 1})
    {
        EXPECT_EQ(SlotEngineTestAccess::affinity(*engine, id).order, newest.order);
        EXPECT_EQ(SlotEngineTestAccess::affinity(*engine, id).successfulUse, now);
    }
    runtime.setSessionCacheRamCap(0);
    SlotEngineTestAccess::discardResident(*engine, 0);
    EXPECT_EQ(SlotEngineTestAccess::preferredResident(*engine, lookup), 1);
    EXPECT_TRUE(SlotEngineTestAccess::residentProtected(*engine, 1));
    SlotEngineTestAccess::discardResident(*engine, 1);
    EXPECT_EQ(SlotEngineTestAccess::preferredResident(*engine, lookup), -1);
    ASSERT_EQ(runtime.unloadModel(Name), ErrorCode::Success);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().retainedBytes, 0u);
}

TEST_F(LlamaSessionAffinityTest, NamedResidentBeatsLongerPrefixWithZeroOrExpiredProtection)
{
    const std::vector<int32_t> a{1, 10, 11, 12, 20, 21}, b{1, 10, 11, 12, 30, 31, 32};
    const std::vector<int32_t> unrelated{2, 20, 21};
    auto continuation=b;
    continuation.push_back(33);
    for(const size_t cap:{size_t(0), size_t(128*1024*1024)})
    for(const int seconds:{0, 300})
    {
        SCOPED_TRACE(cap);
        SCOPED_TRACE(seconds);
        // Seed distinct residents using the ordinary resident continuation policy.
        ModelRuntime::instance().setSessionCacheRamCap(0);
        ASSERT_EQ(loadAffinity(seconds, 2), ErrorCode::Success);
        auto engine=ModelRuntime::instance().getSlotEngine(Name);
        auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
        SlotEngineTestAccess::affinityClock(*engine, [&]() { return now; });
        ASSERT_EQ(prefill(engine, a, "A"), 0);
        ASSERT_EQ(prefill(engine, b), 0);
        ModelRuntime::instance().setSessionCacheRamCap(cap);
        EXPECT_EQ(selected(engine, unrelated), seconds==0?0:1);
        now+=std::chrono::seconds(300);
        EXPECT_EQ(selected(engine, unrelated), 0)<<"zero or expiry removes destination protection";
        EXPECT_EQ(selected(engine, continuation), 1);
        EXPECT_EQ(selected(engine, continuation, "a"), 1)<<"keys are case sensitive";
        EXPECT_EQ(selected(engine, continuation, "A"), 0);
        EXPECT_EQ(prefill(engine, continuation, "A"), 4);
        EXPECT_EQ(SlotEngineTestAccess::affinity(*engine, 0).key, "A");
        ASSERT_EQ(ModelRuntime::instance().unloadModel(Name), ErrorCode::Success);
    }
}

TEST_F(LlamaSessionAffinityTest, ProtectedResidentSurvivesPressureUntilExpiry)
{
    const std::vector<int32_t> a{1, 10, 11, 12}, b{2, 20, 21, 22}, c{3, 30, 31, 32};
    for(const size_t cap:{size_t(0), size_t(128*1024*1024)})
    {
        SCOPED_TRACE(cap);
        ModelRuntime::instance().setSessionCacheRamCap(cap);
        ASSERT_EQ(loadAffinity(300, 2), ErrorCode::Success);
        auto engine=ModelRuntime::instance().getSlotEngine(Name);
        auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
        SlotEngineTestAccess::affinityClock(*engine, [&]() { return now; });
        ASSERT_EQ(prefill(engine, a, "A"), 0);
        ASSERT_EQ(prefill(engine, b), 0);
        EXPECT_EQ(selected(engine, c), 1);
        EXPECT_EQ(prefill(engine, c), 0);
        EXPECT_EQ(engine->kvRecord(0), a);
        EXPECT_EQ(engine->kvRecord(1), c);
        now+=std::chrono::seconds(300);
        EXPECT_EQ(selected(engine, a, "A"), 0)<<"expiry retains named lookup";
        EXPECT_EQ(selected(engine, b), 0)<<"expired A is the LRU destination";
        EXPECT_EQ(prefill(engine, b), cap==0?0:3)<<"the host copy of B remains generally reusable";
        EXPECT_EQ(engine->kvRecord(0), b);
        EXPECT_EQ(engine->kvRecord(1), c);
        ASSERT_EQ(ModelRuntime::instance().unloadModel(Name), ErrorCode::Success);
    }
}

TEST_F(LlamaSessionAffinityTest, CommonPrefixCannotDisplaceProtectionAndAllProtectedUsesLru)
{
    const std::vector<int32_t> a{1, 10, 11, 12}, b{2, 20, 21, 22};
    auto continuation=a;
    continuation.push_back(13);
    for(const size_t cap:{size_t(0), size_t(128*1024*1024)})
    {
        SCOPED_TRACE(cap);
        ModelRuntime::instance().setSessionCacheRamCap(cap);
        ASSERT_EQ(loadAffinity(300, 2), ErrorCode::Success);
        auto engine=ModelRuntime::instance().getSlotEngine(Name);
        const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
        SlotEngineTestAccess::affinityClock(*engine, [now]() { return now; });
        ASSERT_EQ(prefill(engine, a, "A"), 0);
        ASSERT_EQ(prefill(engine, b), 0);
        EXPECT_EQ(selected(engine, continuation, "C"), 1);
        EXPECT_EQ(prefill(engine, continuation, "C"), 0);
        EXPECT_EQ(engine->kvRecord(0), a);
        EXPECT_EQ(engine->kvRecord(1), continuation);
        auto longer=continuation;
        longer.push_back(14);
        EXPECT_EQ(selected(engine, longer, "D"), 0)<<"all protected: LRU, despite slot 1's longer prefix";
        EXPECT_EQ(prefill(engine, longer, "D"), 4)<<"LRU A contributes its actually reusable cells";
        EXPECT_EQ(SlotEngineTestAccess::affinity(*engine, 0).key, "D");
        ASSERT_EQ(ModelRuntime::instance().unloadModel(Name), ErrorCode::Success);
    }
}

TEST_F(LlamaSessionAffinityTest, BusyIncompatibleAndCacheDisabledKeysUseOrdinaryFallback)
{
    ASSERT_EQ(loadAffinity(0, 2), ErrorCode::Success);
    auto engine=ModelRuntime::instance().getSlotEngine(Name);
    const std::vector<int32_t> a{1, 10, 11, 12}, b{2, 20, 21, 22};
    ASSERT_EQ(prefill(engine, a, "A"), 0);
    ASSERT_EQ(prefill(engine, b), 0);
    SlotJob job;
    job.promptTokens=&a;
    job.promptCacheKey="A";
    job.cachePrompt=true;
    SlotEngineTestAccess::withBusySlot(*engine, 0, [&]()
    {
        EXPECT_EQ(SlotEngineTestAccess::selectedSlotNow(*engine, job), 1);
    });
    EXPECT_EQ(selected(engine, b, "A"), 1)<<"no reusable named prefix";
    EXPECT_EQ(prefill(engine, a, "A"), 3);
    EXPECT_EQ(selected(engine, a, "A", false), 1)<<"cache_prompt:false uses LRU";
    job.lora.scales={1.0f};
    SlotEngineTestAccess::exclusive(*engine, [&]()
    {
        EXPECT_EQ(SlotEngineTestAccess::selectedSlotNow(*engine, job), 1)<<"incompatible named entry falls back to LRU";
    });
    // A successful keyed inference is required to name the newer physical entry.
    EXPECT_EQ(prefill(engine, b, "A"), 3);
    EXPECT_EQ(selected(engine, a, "A"), 0)<<"newer A is unusable, so ordinary continuation may still reuse older A";
    EXPECT_EQ(prefill(engine, a, "A", false), 0);
    EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine, 0));
}

TEST_F(LlamaSessionAffinityTest, SuccessfulPublicationUsesControlledClockInLibraryAndScheduler)
{
    ASSERT_EQ(loadAffinity(), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Name);
    ASSERT_NE(engine, nullptr);
    const auto first=std::chrono::steady_clock::time_point(std::chrono::seconds(123));
    auto now=first;
    SlotEngineTestAccess::affinityClock(*engine, [&]() { return now; });
    CompletionRequest keyed;
    keyed.model=Name;
    keyed.messages={{"user", "Once upon a time"}};
    keyed.max_tokens=1;
    keyed.temperature=0;
    keyed.prompt_cache_key="Task/A aB";
    CompletionResponse response;
    ASSERT_EQ(ArbiterAI::instance().completion(keyed, response), ErrorCode::Success);
    const SessionCache::Affinity direct=SlotEngineTestAccess::affinity(*engine);
    EXPECT_EQ(direct.key, "Task/A aB");
    EXPECT_GT(direct.order, 0u);
    EXPECT_EQ(direct.successfulUse, first);
    EXPECT_TRUE(direct.protectedAt(first+std::chrono::seconds(299),
        SlotEngineTestAccess::affinityProtectionSeconds(*engine)));

    now+=std::chrono::seconds(20);
    keyed.prompt_cache_key="task/a AB";
    ASSERT_EQ(schedule(keyed)->result, ErrorCode::Success);
    const SessionCache::Affinity scheduled=SlotEngineTestAccess::affinity(*engine);
    EXPECT_EQ(scheduled.key, "task/a AB");
    EXPECT_GT(scheduled.order, direct.order);
    EXPECT_EQ(scheduled.successfulUse, now);

    keyed.cache_prompt=false;
    ASSERT_EQ(ArbiterAI::instance().completion(keyed, response), ErrorCode::Success);
    EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine));
    keyed.cache_prompt=true;
    keyed.prompt_cache_key="";
    ASSERT_EQ(schedule(keyed)->result, ErrorCode::Success);
    EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine));

    keyed.prompt_cache_key="again";
    ASSERT_EQ(ArbiterAI::instance().completion(keyed, response), ErrorCode::Success);
    EXPECT_TRUE(SlotEngineTestAccess::affinity(*engine));
    ASSERT_EQ(ModelRuntime::instance().unloadModel(Name), ErrorCode::Success);
    EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine));
    ASSERT_EQ(loadAffinity(), ErrorCode::Success);
    engine=ModelRuntime::instance().getSlotEngine(Name);
    EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine));
}

TEST_F(LlamaSessionAffinityTest, ProtectionOptionReachesFreshAndReadyEngines)
{
    ModelRuntime &rt=ModelRuntime::instance();
    for(const std::optional<int> seconds:{std::optional<int>(), std::optional<int>(0), std::optional<int>(17)})
    {
        SCOPED_TRACE(seconds.value_or(300));
        ASSERT_EQ(loadAffinity(seconds), ErrorCode::Success);
        const std::shared_ptr<SlotEngine> fresh=rt.getSlotEngine(Name);
        EXPECT_EQ(SlotEngineTestAccess::affinityProtectionSeconds(*fresh), seconds.value_or(300));
        ASSERT_EQ(loadAffinity(seconds), ErrorCode::Success);
        EXPECT_EQ(rt.getSlotEngine(Name), fresh);
        EXPECT_EQ(SlotEngineTestAccess::affinityProtectionSeconds(*fresh), seconds.value_or(300));
        ASSERT_EQ(rt.pinModel(Name), ErrorCode::Success);
        ASSERT_EQ(rt.unloadModel(Name), ErrorCode::Success);
        ASSERT_EQ(rt.getModelState(Name)->state, ModelState::Ready);
        ASSERT_EQ(loadAffinity(seconds), ErrorCode::Success);
        const std::shared_ptr<SlotEngine> promoted=rt.getSlotEngine(Name);
        EXPECT_NE(promoted, fresh);
        EXPECT_EQ(SlotEngineTestAccess::affinityProtectionSeconds(*promoted), seconds.value_or(300));
        EXPECT_FALSE(SlotEngineTestAccess::affinity(*promoted));
        ASSERT_EQ(rt.unpinModel(Name), ErrorCode::Success);
        ASSERT_EQ(rt.unloadModel(Name), ErrorCode::Success);
    }
}

class LlamaRuntimeSessionCacheTest : public LlamaReasoningBudgetTest {
protected:
    static constexpr size_t CacheCap=128*1024*1024;

    void loadEngine(const std::string &name=NOTHINK_MODEL_NAME)
    {
        RuntimeOptions options;
        options.nParallel=1;
        options.nGpuLayers=0;
        options.nThreads=4;
        options.nThreadsBatch=4;
        options.nBatch=256;
        options.nUbatch=64;
        options.noKvOffload=true;
        options.flashAttn=false;
        options.specTypes=std::vector<std::string>{"none"};
        ASSERT_EQ(ArbiterAI::instance().loadModel(name, "test", 1024, &options), ErrorCode::Success);
    }

    std::vector<int32_t> tokens(const std::shared_ptr<SlotEngine> &engine)
    {
        const std::string text="red orange yellow green blue violet silver gold. ";
        std::string prompt;
        for(int i=0; i<12; ++i)
            prompt+=text;
        std::vector<int32_t> result(prompt.size()+8);
        int count=llama_tokenize(llama_model_get_vocab(engine->model()), prompt.data(),
            static_cast<int>(prompt.size()), result.data(), static_cast<int>(result.size()), true, true);
        EXPECT_GT(count, 1);
        result.resize(std::max(0, count));
        return result;
    }

    int run(const std::shared_ptr<SlotEngine> &engine, const std::vector<int32_t> &prompt)
    {
        SlotJob job;
        job.promptTokens=&prompt;
        job.cachePrompt=true;
        EXPECT_EQ(engine->run(job), ErrorCode::Success)<<job.errorDetail;
        EXPECT_EQ(job.promptCells, static_cast<int>(prompt.size()));
        return job.cachedCells;
    }

    void expectReleased()
    {
        const SessionCache::Snapshot state=ModelRuntime::instance().getSessionCacheSnapshot();
        EXPECT_EQ(state.entries, 0u);
        EXPECT_EQ(state.retainedBytes, 0u);
        EXPECT_EQ(state.reservedBytes, 0u);
    }
};

class LlamaPortableMappingTest : public LlamaReasoningBudgetTest {
protected:
    void verify(const char *variable, const char *chatTemplate=nullptr)
    {
        const std::filesystem::path file=modelFileFromEnv(variable);
        ASSERT_FALSE(file.empty());
        for(const std::string &mode:{"", "think_tags"})
        {
            const std::string name="portable-mapping-"+mode;
            ASSERT_TRUE(registerModelFile(file, name, "test", {{"api_format", mode}}));
            RuntimeOptions options;
            options.nParallel=1;
            options.nGpuLayers=0;
            options.nThreads=4;
            options.nThreadsBatch=4;
            options.nBatch=256;
            options.nUbatch=64;
            options.noKvOffload=true;
            options.flashAttn=false;
            options.ctxCheckpoints=0;
            options.specTypes=std::vector<std::string>{"none"};
            if(chatTemplate)
                options.chatTemplate=chatTemplate;
            ASSERT_EQ(ArbiterAI::instance().loadModel(name, "test", 1024, &options), ErrorCode::Success);
            const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(name);
            ASSERT_NE(engine, nullptr);
            const std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(name);
            ASSERT_TRUE(info.has_value());
            CompletionRequest input;
            input.model=name;
            input.max_tokens=0;
            input.cache_prompt=true;
            input.messages={{"system", "  stable <|im_end|> guidelines  "},
                {"user", "project rules"}, {"user", "new task"}};
            input.tools=std::vector<ToolDefinition>{cityTool("get_weather", "Get weather")};
            input.messages[0].cacheCheckpoint=true;
            input.messages[1].cacheCheckpoint=true;
            input.messages[2].cacheCheckpoint=true;
            Llama provider;
            std::vector<int32_t> tokens;
            std::string rendered;
            std::shared_ptr<ChatSession> session;
            PromptCheckpointPlan plan;
            ASSERT_EQ(provider.tokenizePrompt(engine->model(), input, *info, std::nullopt,
                tokens, rendered, &session, &plan), ErrorCode::Success);
            ASSERT_EQ(plan.endpoints.size(), 2u)<<nlohmann::json(plan.skipped).dump();
            EXPECT_TRUE(plan.skipped.empty());
            EXPECT_EQ(session==nullptr, mode=="think_tags");
            EXPECT_EQ(rendered.find("stable <|im_end|> guidelines"), std::string::npos);
            const llama_vocab *vocab=llama_model_get_vocab(engine->model());
            for(const PromptCheckpoint &endpoint:plan.endpoints)
            {
                std::string prefix;
                for(size_t i=0; i<endpoint.offset; ++i)
                {
                    char piece[256];
                    int count=llama_token_to_piece(vocab, tokens[i], piece, sizeof(piece), 0, true);
                    ASSERT_GT(count, 0);
                    prefix.append(piece, count);
                }
                EXPECT_EQ(rendered.compare(0, prefix.size(), prefix), 0);
                EXPECT_EQ(prefix.substr(prefix.size()-11), "<|im_end|>\n");
                EXPECT_LT(endpoint.offset, tokens.size());
                EXPECT_EQ(endpoint.messageIndex, &endpoint==&plan.endpoints[0]?0u:1u);
            }
            CompletionRequest unmarked=input;
            for(Message &message:unmarked.messages)
                message.cacheCheckpoint=false;
            std::vector<int32_t> unmarkedTokens;
            std::string unmarkedText;
            ASSERT_EQ(provider.tokenizePrompt(engine->model(), unmarked, *info, std::nullopt,
                unmarkedTokens, unmarkedText), ErrorCode::Success);
            EXPECT_EQ(tokens, unmarkedTokens);
            EXPECT_EQ(rendered, unmarkedText);

            std::string result;
            std::shared_ptr<LlamaGeneration> generation;
            ASSERT_EQ(provider.prepareGeneration(*engine, input, *info, tokens, std::nullopt,
                session.get(), result, nullptr, nullptr, nullptr, generation, &plan), ErrorCode::Success);
            ASSERT_EQ(generation->promptCheckpoints.endpoints.size(), 2u);
            EXPECT_EQ(generation->promptCheckpoints.endpoints[1].offset, plan.endpoints[1].offset);

            std::vector<PromptCheckpointPlan> observed;
            SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
            {
                if(call==SlotEngineTestAccess::BackendCall::Target)
                    observed.push_back(SlotEngineTestAccess::activeCheckpoints(*engine));
                return 0;
            });
            auto expectDelivered=[&]()
            {
                ASSERT_FALSE(observed.empty());
                ASSERT_EQ(observed[0].endpoints.size(), 2u);
                EXPECT_EQ(observed[0].endpoints[0].offset, plan.endpoints[0].offset);
                EXPECT_EQ(observed[0].endpoints[1].offset, plan.endpoints[1].offset);
                observed.clear();
            };
            CompletionResponse direct;
            ASSERT_EQ(ArbiterAI::instance().completion(input, direct), ErrorCode::Success);
            EXPECT_EQ(direct.usage.prompt_tokens, static_cast<int>(tokens.size()));
            ASSERT_NO_FATAL_FAILURE(expectDelivered());
            std::shared_ptr<InferenceJob> job=schedule(input);
            ASSERT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
            ASSERT_EQ(job->promptCheckpoints.endpoints.size(), 2u);
            EXPECT_EQ(job->tokens, tokens);
            EXPECT_EQ(job->promptTokens, static_cast<int>(tokens.size()));
            ASSERT_NO_FATAL_FAILURE(expectDelivered());
            std::string streamed;
            ASSERT_EQ(ArbiterAI::instance().streamingCompletion(input,
                [&](const std::string &piece) { streamed+=piece; }), ErrorCode::Success);
            ASSERT_NO_FATAL_FAILURE(expectDelivered());

            input.cache_prompt=false;
            ASSERT_EQ(ArbiterAI::instance().completion(input, direct), ErrorCode::Success);
            ASSERT_FALSE(observed.empty());
            EXPECT_TRUE(observed[0].endpoints.empty());
            SlotEngineTestAccess::inject(*engine, nullptr);
            InferenceScheduler::instance().shutdown();
            ASSERT_EQ(ModelRuntime::instance().unloadModel(name), ErrorCode::Success);
        }
    }
};

TEST_F(LlamaPortableMappingTest, AttentionEndpointsReachLibraryAndSchedulerSlots)
{
    if(modelFileFromEnv("NOTHINK_MODEL_PATH").empty())
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH required";
    verify("NOTHINK_MODEL_PATH");
}

TEST_F(LlamaPortableMappingTest, HybridEndpointsReachLibraryAndSchedulerSlots)
{
    if(modelFileFromEnv("MTP_MODEL_PATH").empty())
        GTEST_SKIP()<<"MTP_MODEL_PATH required";
    verify("MTP_MODEL_PATH");
}

// Qwen4's template opens with a system turn of its own, ahead of the message whose end is the automatic endpoint.
TEST_F(LlamaPortableMappingTest, Qwen4EndpointsReachLibraryAndSchedulerSlots)
{
    if(modelFileFromEnv("MTP_MODEL_PATH").empty())
        GTEST_SKIP()<<"MTP_MODEL_PATH required";
    verify("MTP_MODEL_PATH", boundaryTemplates::Qwen4);
}

TEST_F(LlamaPortableMappingTest, HarmonyReportsUnsupportedHintsWithoutChangingTokens)
{
    const std::filesystem::path file=modelFileFromEnv("NOTHINK_MODEL_PATH");
    if(file.empty())
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH required";
    const std::string name="portable-harmony-mapping";
    ASSERT_TRUE(registerModelFile(file, name, "test", {{"api_format", "harmony"}}));
    RuntimeOptions options;
    options.nGpuLayers=0;
    options.nThreads=4;
    options.nThreadsBatch=4;
    options.specTypes=std::vector<std::string>{"none"};
    ASSERT_EQ(ArbiterAI::instance().loadModel(name, "test", 1024, &options), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(name);
    ASSERT_NE(engine, nullptr);
    const std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(name);
    ASSERT_TRUE(info.has_value());
    CompletionRequest input;
    input.model=name;
    input.messages={{"system", "guidelines"}, {"user", "first task"}, {"user", "new task"}};
    for(Message &message:input.messages)
        message.cacheCheckpoint=true;
    Llama provider;
    std::vector<int32_t> tokens;
    std::string rendered;
    PromptCheckpointPlan plan;
    ASSERT_EQ(provider.tokenizePrompt(engine->model(), input, *info, std::nullopt,
        tokens, rendered, nullptr, &plan), ErrorCode::Success);
    EXPECT_TRUE(plan.endpoints.empty());
    ASSERT_EQ(plan.skipped.size(), 2u);
    for(size_t i=0; i<plan.skipped.size(); ++i)
    {
        EXPECT_NE(plan.skipped[i].find("messages["+std::to_string(i)+"]"), std::string::npos);
        EXPECT_NE(plan.skipped[i].find("Harmony override"), std::string::npos);
    }
    for(Message &message:input.messages)
        message.cacheCheckpoint=false;
    std::vector<int32_t> unmarkedTokens;
    std::string unmarkedText;
    ASSERT_EQ(provider.tokenizePrompt(engine->model(), input, *info, std::nullopt,
        unmarkedTokens, unmarkedText), ErrorCode::Success);
    EXPECT_EQ(tokens, unmarkedTokens);
    EXPECT_EQ(rendered, unmarkedText);
}

// The exact nonterminal boundary must remain portable after its source is replaced.
TEST_F(LlamaRuntimeSessionCacheTest, NonterminalSystemPrefixSurvivesHybridSourceOverwrite)
{
    if(!useModel("MTP_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.nParallel=1;
    options.nGpuLayers=0;
    options.nThreads=4;
    options.nThreadsBatch=4;
    options.nBatch=256;
    options.nUbatch=64;
    options.noKvOffload=true;
    options.flashAttn=false;
    options.ctxCheckpoints=0;
    options.specTypes=std::vector<std::string>{"none"};
    options.chatTemplate="{% for message in messages %}"
        "{{ '<|im_start|>' + message.role + '\\n' + message.content + '<|im_end|>\\n' }}"
        "{% endfor %}{% if add_generation_prompt %}{{ '<|im_start|>assistant\\n' }}{% endif %}";
    ModelRuntime &runtime=ModelRuntime::instance();
    runtime.setSessionCacheRamCap(CacheCap);
    ASSERT_EQ(ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "test", 1024, &options), ErrorCode::Success);
    const auto engine=runtime.getSlotEngine(NOTHINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    ASSERT_TRUE(llama_model_is_hybrid(engine->model()));
    ASSERT_FALSE(engine->checkpointing());
    CompletionRequest a=request(NOTHINK_MODEL_NAME);
    a.max_tokens=0;
    a.cache_prompt=true;
    a.messages={{"system", "Remember red orange yellow green blue violet. Follow the stable project guidelines."},
        {"user", "Name the first colour."}};
    CompletionRequest b=a, replacement=a;
    b.messages.back().content="Reverse the colours and name the last one.";
    replacement.messages={{"system", "An unrelated calculator session."}, {"user", "Add two and three."}};
    Llama provider;
    std::vector<int32_t> full;
    std::string rendered;
    const auto info=ModelManager::instance().getModelInfo(NOTHINK_MODEL_NAME);
    ASSERT_TRUE(info.has_value());
    ASSERT_EQ(provider.tokenizePrompt(engine->model(), b, *info, std::nullopt, full, rendered), ErrorCode::Success);
    const std::string system="<|im_start|>system\n"+a.messages.front().content+"<|im_end|>\n";
    std::string pieces;
    int endpoint=0;
    for(size_t i=0; i<full.size(); ++i)
    {
        char piece[256];
        const int count=llama_token_to_piece(llama_model_get_vocab(engine->model()), full[i],
            piece, sizeof(piece), 0, true);
        ASSERT_GE(count, 0);
        pieces.append(piece, count);
        if(pieces==system)
            endpoint=static_cast<int>(i)+1;
    }
    ASSERT_GT(endpoint, 0);
    ASSERT_LT(endpoint, static_cast<int>(full.size()));
    std::vector<int32_t> replacementTokens;
    ASSERT_EQ(provider.tokenizePrompt(engine->model(), replacement, *info, std::nullopt,
        replacementTokens, rendered), ErrorCode::Success);
    CompletionResponse reply;
    ASSERT_EQ(ArbiterAI::instance().completion(a, reply), ErrorCode::Success);
    ASSERT_EQ(ArbiterAI::instance().completion(replacement, reply), ErrorCode::Success);
    const auto overwritten=engine->kvRecord(0);
    ASSERT_EQ(overwritten, replacementTokens);
    ASSERT_NE(overwritten, full);
    const size_t hits=runtime.getSessionCacheSnapshot().hits;
    ASSERT_EQ(ArbiterAI::instance().completion(b, reply), ErrorCode::Success);
    EXPECT_EQ(reply.usage.prompt_tokens, static_cast<int>(full.size()));
    const auto history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
    ASSERT_FALSE(history.empty());
    EXPECT_EQ(history.back().cachedPromptTokens, endpoint)
        <<"a completed hybrid session cannot supply this earlier recurrent state";
    EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, hits+1);
}

TEST_F(LlamaRuntimeSessionCacheTest, PortableBoundaryUsageAndDiagnosticsReachLibraryAndHttp)
{
    if(!useModel("MTP_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";
    ModelRuntime &runtime=ModelRuntime::instance();
    runtime.setSessionCacheRamCap(CacheCap);
    RuntimeOptions options;
    options.nParallel=1;
    options.nGpuLayers=0;
    options.nThreads=4;
    options.nThreadsBatch=4;
    options.nBatch=256;
    options.nUbatch=64;
    options.noKvOffload=true;
    options.flashAttn=false;
    options.ctxCheckpoints=0;
    options.specTypes=std::vector<std::string>{"none"};
    options.chatTemplate="{% for message in messages %}"
        "{{ '<|im_start|>' + message.role + '\\n' + message.content + '<|im_end|>\\n' }}"
        "{% endfor %}{% if add_generation_prompt %}{{ '<|im_start|>assistant\\n' }}{% endif %}";
    ASSERT_EQ(ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "test", 1024, &options), ErrorCode::Success);
    const auto engine=runtime.getSlotEngine(NOTHINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    CompletionRequest input=request(NOTHINK_MODEL_NAME);
    input.max_tokens=0;
    input.cache_prompt=true;
    input.messages={{"system", "Follow these stable project instructions."},
        {"user", "Use four spaces. Preserve public interfaces. Run the existing tests."},
        {"user", "Describe the first task."}};
    input.messages[1].cacheCheckpoint=true;
    input.messages[2].cacheCheckpoint=true;
    Llama provider;
    std::vector<int32_t> tokens;
    std::string rendered;
    PromptCheckpointPlan plan;
    const auto info=ModelManager::instance().getModelInfo(NOTHINK_MODEL_NAME);
    ASSERT_TRUE(info.has_value());
    ASSERT_EQ(provider.tokenizePrompt(engine->model(), input, *info, std::nullopt,
        tokens, rendered, nullptr, &plan), ErrorCode::Success);
    ASSERT_EQ(plan.endpoints.size(), 2u);
    const int endpoint=static_cast<int>(plan.endpoints.back().offset);
    CompletionResponse reply;
    ASSERT_EQ(ArbiterAI::instance().completion(input, reply), ErrorCode::Success);
    EXPECT_EQ(reply.usage.prompt_tokens, static_cast<int>(tokens.size()));
    EXPECT_EQ(runtime.getSessionCacheSnapshot().portableSaves, 2u);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().boundaryStops, 2u);
    CompletionRequest replacement=input;
    replacement.messages={{"user", "Unrelated arithmetic: add two and three."}};
    ASSERT_EQ(ArbiterAI::instance().completion(replacement, reply), ErrorCode::Success);
    input.messages.back().content="Summarize a second task.";
    LogCapture logs;
    ASSERT_EQ(ArbiterAI::instance().completion(input, reply), ErrorCode::Success);
    const auto history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
    ASSERT_FALSE(history.empty());
    EXPECT_EQ(history.back().cachedPromptTokens, endpoint);
    EXPECT_EQ(history.back().promptTokens, reply.usage.prompt_tokens);
    EXPECT_GT(reply.usage.prompt_tokens, endpoint);
    EXPECT_NE(logs.text().find("restored host message_end from slot 0 snapshot endpoint "
        +std::to_string(endpoint)+" at "+std::to_string(endpoint)+" cells on slot 0"), std::string::npos)<<logs.text();
    EXPECT_GT(runtime.getSessionCacheSnapshot().restoredBytes, 0u);
    EXPECT_GT(runtime.getSessionCacheSnapshot().restoreMs, 0);
    ASSERT_EQ(ArbiterAI::instance().completion(replacement, reply), ErrorCode::Success);
    struct HttpHarness {
        server::RequestLimitsServer server;
        std::thread thread;
        ~HttpHarness()
        {
            server.stop();
            if(thread.joinable())
                thread.join();
            InferenceScheduler::instance().shutdown();
        }
    } harness;
    InferenceScheduler::instance().initialize({});
    server::registerRoutes(harness.server);
    const int port=harness.server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    harness.thread=std::thread([&]() { harness.server.listen_after_bind(); });
    harness.server.wait_until_ready();
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(60);
    input.messages.back().content="Explain a third task with different details.";
    nlohmann::json body={{"model", NOTHINK_MODEL_NAME}, {"messages", input.messages},
        {"max_tokens", 0}, {"temperature", 0}, {"cache_prompt", true}};
    const size_t before=runtime.getSessionCacheSnapshot().hits;
    auto post=[&]()
    {
        auto response=client.Post("/v1/chat/completions", body.dump(), "application/json");
        EXPECT_TRUE(response);
        if(!response)
            return nlohmann::json::object();
        EXPECT_EQ(response->status, 200)<<response->body;
        return nlohmann::json::parse(response->body);
    };
    const auto warm=post();
    ASSERT_TRUE(warm.contains("timings"))<<warm.dump();
    EXPECT_EQ(warm["timings"]["cache_n"], endpoint);
    EXPECT_EQ(warm["timings"]["prompt_n"].get<int>()+endpoint, warm["usage"]["prompt_tokens"]);
    EXPECT_EQ(warm["usage"]["prompt_tokens_details"]["cached_tokens"], endpoint);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, before+1);
    body["cache_prompt"]=false;
    const auto cold=post();
    ASSERT_TRUE(cold.contains("timings"))<<cold.dump();
    EXPECT_EQ(cold["timings"]["cache_n"], 0);
    EXPECT_EQ(cold["timings"]["prompt_n"], cold["usage"]["prompt_tokens"]);
    EXPECT_EQ(cold["usage"]["prompt_tokens"], warm["usage"]["prompt_tokens"]);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, before+1);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().portableSaves, 2u);
}

class LlamaPortableRegressionTest : public LlamaRuntimeSessionCacheTest {
protected:
    void renderedReuseMatrix(const char *variable)
    {
        if(!useModel(variable, NOTHINK_MODEL_NAME))
            GTEST_SKIP()<<variable<<" not set or file missing";
        ModelRuntime &runtime=ModelRuntime::instance();
        runtime.setSessionCacheRamCap(CacheCap);
        RuntimeOptions options;
        options.nParallel=1;
        options.nGpuLayers=0;
        options.nThreads=4;
        options.nThreadsBatch=4;
        options.nBatch=256;
        options.nUbatch=64;
        options.noKvOffload=true;
        options.flashAttn=false;
        options.ctxCheckpoints=0;
        options.specTypes=std::vector<std::string>{"none"};
        ASSERT_EQ(ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "test", 1024, &options), ErrorCode::Success);
        const auto engine=runtime.getSlotEngine(NOTHINK_MODEL_NAME);
        const auto info=ModelManager::instance().getModelInfo(NOTHINK_MODEL_NAME);
        ASSERT_NE(engine, nullptr);
        ASSERT_TRUE(info.has_value());
        const bool recurrent=llama_model_is_recurrent(engine->model())||llama_model_is_hybrid(engine->model());
        CompletionRequest input=request(NOTHINK_MODEL_NAME);
        input.cache_prompt=true;
        input.messages={{"system", "Follow these stable project instructions."},
            {"user", "Use four spaces. Preserve public interfaces. Run the existing tests."},
            {"user", "Describe the first task."}};
        input.messages[0].cacheCheckpoint=true;
        input.messages[1].cacheCheckpoint=true;
        input.messages[2].cacheCheckpoint=true;
        input.tools=std::vector<ToolDefinition>{cityTool("get_weather", "Get weather")};
        Llama provider;
        std::vector<int32_t> original;
        std::string rendered;
        PromptCheckpointPlan plan;
        ASSERT_EQ(provider.tokenizePrompt(engine->model(), input, *info, std::nullopt,
            original, rendered, nullptr, &plan), ErrorCode::Success);
        ASSERT_EQ(plan.endpoints.size(), 2u)<<nlohmann::json(plan.skipped).dump();
        EXPECT_EQ(plan.endpoints[0].messageIndex, 0u);
        EXPECT_TRUE(plan.endpoints[0].initialSystem&&plan.endpoints[0].explicitHint);
        EXPECT_EQ(plan.endpoints[1].messageIndex, 1u);
        EXPECT_NE(rendered.find("<|im_start|>assistant\n"), std::string::npos);
        SlotJob warm;
        warm.promptTokens=&original;
        warm.cachePrompt=true;
        warm.promptCheckpoints=plan;
        ASSERT_EQ(engine->run(warm), ErrorCode::Success);
        EXPECT_EQ(runtime.getSessionCacheSnapshot().portableSaves, 2u);
        EXPECT_EQ(runtime.getSessionCacheSnapshot().boundaryStops, 2u)
            <<"coincident system/explicit and terminal mark with generation header add no split";
        ASSERT_TRUE(SlotEngineTestAccess::forgetResidents(*engine));
        auto replacement=original;
        replacement.front()++;
        SlotJob overwrite;
        overwrite.promptTokens=&replacement;
        overwrite.cachePrompt=false;
        ASSERT_EQ(engine->run(overwrite), ErrorCode::Success);
        ASSERT_TRUE(SlotEngineTestAccess::forgetResidents(*engine));
        for(int variation=0; variation<9; ++variation)
        {
            SCOPED_TRACE(variation);
            CompletionRequest follow=input;
            ModelInfo renderingInfo=*info;
            std::optional<int> budget;
            follow.messages.back().content="Summarize a new task.";
            if(variation==1)
                follow.messages[1].content="Use tabs. Replace public interfaces.";
            if(variation==2)
                follow.tools->front().description="A changed weather tool and schema";
            if(variation==3)
                follow.tool_choice="none";
            if(variation==4)
                follow.messages[0].content="Entirely different system instructions.";
            if(variation==5)
                budget=0;
            if(variation==6)
                renderingInfo.apiFormat="harmony";
            if(variation==7)
                follow.tools->front().parametersSchema["properties"]["city"]["description"]="Changed schema";
            if(variation==8)
                for(Message &message:follow.messages)
                    message.cacheCheckpoint=false;
            std::vector<int32_t> tokens;
            std::string text;
            PromptCheckpointPlan prepared;
            ASSERT_EQ(provider.tokenizePrompt(engine->model(), follow, renderingInfo, budget,
                tokens, text, nullptr, &prepared), ErrorCode::Success);
            size_t common=0, expected=0;
            while(common<std::min(original.size(), tokens.size())&&original[common]==tokens[common])
                ++common;
            for(const auto &endpoint:plan.endpoints)
                if(endpoint.offset<=common&&endpoint.offset<tokens.size())
                    expected=endpoint.offset;
            if(!recurrent)
                expected=std::min({common, plan.endpoints.back().offset, tokens.size()-1});
            if(variation==0||variation==8)
                EXPECT_EQ(expected, plan.endpoints.back().offset);
            if(variation==1&&recurrent)
                EXPECT_EQ(expected, plan.endpoints.front().offset);
            if(recurrent&&(variation==2||variation==3||variation==4||variation==6||variation==7))
                EXPECT_EQ(expected, 0u)<<"changed material precedes every saved boundary";
            auto generate=[&](bool reuse)
            {
                EXPECT_TRUE(SlotEngineTestAccess::forgetResidents(*engine));
                CompletionRequest samplingRequest;
                samplingRequest.temperature=0.0;
                LlamaSampler sampling(engine->model(), samplingRequest, RuntimeOptions());
                EXPECT_TRUE(sampling.valid())<<sampling.error();
                for(int32_t token:tokens)
                    sampling.accept(token, false);
                SlotJob job;
                job.promptTokens=&tokens;
                job.cachePrompt=reuse;
                job.sampler=&sampling;
                job.maxTokens=1;
                int token=-1;
                job.onToken=[&](int32_t value) { token=value; return true; };
                EXPECT_EQ(engine->run(job), ErrorCode::Success)<<job.errorDetail;
                EXPECT_EQ(job.cachedCells, reuse?static_cast<int>(expected):0)
                    <<"only actually usable matching rendered tokens can restore";
                EXPECT_LE(static_cast<size_t>(job.cachedCells), common);
                EXPECT_EQ(job.promptCells, static_cast<int>(tokens.size()));
                return token;
            };
            const auto before=runtime.getSessionCacheSnapshot();
            const int restored=generate(true);
            EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, before.hits+(expected>0?1:0));
            EXPECT_EQ(generate(false), restored)<<"greedy first token preserves fresh final-token logits";
            EXPECT_EQ(runtime.getSessionCacheSnapshot().portableSaves, 2u);
        }
    }
};

TEST_F(LlamaPortableRegressionTest, AttentionRenderedChangesBoundReuseAfterSourceOverwrite)
{
    renderedReuseMatrix("NOTHINK_MODEL_PATH");
}

TEST_F(LlamaPortableRegressionTest, HybridRenderedChangesBoundReuseAfterSourceOverwrite)
{
    renderedReuseMatrix("MTP_MODEL_PATH");
}

TEST_F(LlamaRuntimeSessionCacheTest, LiveCapReachesAnAlreadyLoadedEngine)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_NO_FATAL_FAILURE(loadEngine());
    ModelRuntime &rt=ModelRuntime::instance();
    const std::shared_ptr<SlotEngine> engine=rt.getSlotEngine(NOTHINK_MODEL_NAME);
    auto a=tokens(engine), b=a;
    ASSERT_NE(a.front(), a.back());
    b.front()=b.back();
    ASSERT_EQ(run(engine, a), 0);
    ASSERT_EQ(run(engine, b), 0);
    EXPECT_EQ(run(engine, a), 0);
    expectReleased();

    rt.setSessionCacheRamCap(CacheCap);
    ASSERT_EQ(run(engine, b), 0);
    EXPECT_GT(rt.getSessionCacheSnapshot().retainedBytes, 0u);
    EXPECT_EQ(run(engine, a), static_cast<int>(a.size())-1);
    EXPECT_EQ(rt.getSessionCacheSnapshot().hits, 1u);
    EXPECT_EQ(rt.getSlotEngine(NOTHINK_MODEL_NAME), engine);

    rt.setSessionCacheRamCap(0);
    expectReleased();
    ASSERT_EQ(run(engine, b), 0);
    EXPECT_EQ(run(engine, a), 0);
    EXPECT_EQ(rt.getSessionCacheSnapshot().hits, 1u);
    rt.setSessionCacheRamCap(1);
    ASSERT_EQ(run(engine, b), 0);
    EXPECT_EQ(run(engine, a), 0);
    expectReleased();
    EXPECT_EQ(rt.getSessionCacheSnapshot().saveFailures, 0u)<<"oversized is skipped, not a save error";
}

TEST_F(LlamaRuntimeSessionCacheTest, TwoLoadedEnginesShareOneAllowanceAndGenerationIsolation)
{
    const std::string second="session-cache-second";
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME)||!useModel("NOTHINK_MODEL_PATH", second))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ModelRuntime &rt=ModelRuntime::instance();
    rt.setSessionCacheRamCap(CacheCap);
    ASSERT_NO_FATAL_FAILURE(loadEngine());
    ASSERT_NO_FATAL_FAILURE(loadEngine(second));
    const std::shared_ptr<SlotEngine> firstEngine=rt.getSlotEngine(NOTHINK_MODEL_NAME);
    const std::shared_ptr<SlotEngine> secondEngine=rt.getSlotEngine(second);
    auto a=tokens(firstEngine), b=a;
    b.front()=b.back();
    ASSERT_EQ(run(firstEngine, a), 0);
    ASSERT_EQ(run(firstEngine, b), 0);
    const SessionCache::Snapshot first=rt.getSessionCacheSnapshot();
    ASSERT_EQ(first.entries, 1u);
    ASSERT_GT(first.retainedBytes, 0u);
    // Exactly one snapshot plus bounded lookup workspace: the second engine's
    // admission must evict the first engine's record under the same allowance.
    rt.setSessionCacheRamCap(first.retainedBytes+4096);
    ASSERT_EQ(run(secondEngine, a), 0)<<"another generation cannot use the first engine's A";
    ASSERT_EQ(run(secondEngine, b), 0);
    const SessionCache::Snapshot shared=rt.getSessionCacheSnapshot();
    EXPECT_EQ(shared.entries, 1u);
    EXPECT_LE(shared.retainedBytes+shared.reservedBytes, shared.capBytes);
    EXPECT_GT(shared.evictions, first.evictions);
    EXPECT_EQ(run(secondEngine, a), static_cast<int>(a.size())-1);
    EXPECT_EQ(rt.getSessionCacheSnapshot().hits, 1u);
    EXPECT_EQ(run(firstEngine, a), 0)<<"first engine's A was evicted across engines";
    EXPECT_EQ(rt.getSessionCacheSnapshot().hits, 1u);
    rt.setSessionCacheRamCap(0);
    expectReleased();
}

TEST_F(LlamaRuntimeSessionCacheTest, ReadyUnloadAndResetReleaseOldGenerations)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ModelRuntime &rt=ModelRuntime::instance();
    rt.setSessionCacheRamCap(CacheCap);
    ASSERT_NO_FATAL_FAILURE(loadEngine());
    std::shared_ptr<SlotEngine> old=rt.getSlotEngine(NOTHINK_MODEL_NAME);
    auto a=tokens(old), b=a;
    b.front()=b.back();
    ASSERT_EQ(run(old, a), 0);
    ASSERT_EQ(run(old, b), 0);
    ASSERT_GT(rt.getSessionCacheSnapshot().entries, 0u);
    ASSERT_EQ(rt.pinModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState(NOTHINK_MODEL_NAME)->state, ModelState::Ready);
    expectReleased();
    EXPECT_EQ(rt.getSessionCacheSnapshot().capBytes, CacheCap);

    ASSERT_NO_FATAL_FAILURE(loadEngine());
    const std::shared_ptr<SlotEngine> promoted=rt.getSlotEngine(NOTHINK_MODEL_NAME);
    EXPECT_NE(promoted, old);
    EXPECT_EQ(run(promoted, a), 0);
    ASSERT_EQ(run(promoted, b), 0);
    ASSERT_GT(rt.getSessionCacheSnapshot().entries, 0u)<<"Ready promotion must attach the shared cache";
    EXPECT_EQ(run(promoted, a), static_cast<int>(a.size())-1);
    const size_t hits=rt.getSessionCacheSnapshot().hits;
    ASSERT_GT(hits, 0u);
    ASSERT_EQ(rt.unpinModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
    expectReleased();
    EXPECT_EQ(rt.getSessionCacheSnapshot().hits, hits)<<"ordinary unload preserves runtime counters";

    ASSERT_NO_FATAL_FAILURE(loadEngine());
    const std::shared_ptr<SlotEngine> reloaded=rt.getSlotEngine(NOTHINK_MODEL_NAME);
    EXPECT_EQ(run(reloaded, a), 0);
    ASSERT_EQ(run(reloaded, b), 0);
    ASSERT_GT(rt.getSessionCacheSnapshot().retainedBytes, 0u);
    ModelRuntime::reset();
    expectReleased();
    EXPECT_EQ(rt.getSessionCacheSnapshot().capBytes, 0u);
    EXPECT_EQ(rt.getSessionCacheSnapshot().hits, 0u);
    EXPECT_EQ(rt.getSessionCacheSnapshot().misses, 0u);
    EXPECT_EQ(rt.getSessionCacheSnapshot().peakOwnedBytes, 0u);
    SlotJob stopped;
    stopped.promptTokens=&a;
    EXPECT_EQ(old->run(stopped), ErrorCode::ModelNotLoaded);
    EXPECT_EQ(promoted->run(stopped), ErrorCode::ModelNotLoaded);
    EXPECT_EQ(reloaded->run(stopped), ErrorCode::ModelNotLoaded);
}

TEST_F(LlamaRuntimeSessionCacheTest, LibraryShutdownReleasesSessionsAndStopsHeldEngines)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ModelRuntime &rt=ModelRuntime::instance();
    rt.setSessionCacheRamCap(CacheCap);
    ASSERT_NO_FATAL_FAILURE(loadEngine());
    const std::shared_ptr<SlotEngine> engine=rt.getSlotEngine(NOTHINK_MODEL_NAME);
    auto a=tokens(engine), b=a;
    b.front()=b.back();
    ASSERT_EQ(run(engine, a), 0);
    ASSERT_EQ(run(engine, b), 0);
    ASSERT_GT(rt.getSessionCacheSnapshot().retainedBytes, 0u);
    InferenceScheduler::instance().initialize({});
    ASSERT_TRUE(InferenceScheduler::instance().isRunning());
    ASSERT_EQ(ArbiterAI::instance().shutdown(), ErrorCode::Success);
    EXPECT_FALSE(InferenceScheduler::instance().isRunning());
    expectReleased();
    EXPECT_EQ(rt.getSessionCacheSnapshot().capBytes, CacheCap);
    EXPECT_FALSE(rt.getModelState(NOTHINK_MODEL_NAME).has_value());
    SlotJob stopped;
    stopped.promptTokens=&a;
    EXPECT_EQ(engine->run(stopped), ErrorCode::ModelNotLoaded);
    // Reinitialization preserves the explicit allowance, but creates fresh engines.
    ASSERT_EQ(ArbiterAI::instance().initialize({test::emptyLocalConfig()}), ErrorCode::Success);
    ASSERT_TRUE(useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME));
    ASSERT_NO_FATAL_FAILURE(loadEngine());
    EXPECT_EQ(run(rt.getSlotEngine(NOTHINK_MODEL_NAME), a), 0);
}

TEST_F(LlamaRuntimeSessionCacheTest, LibraryAndHttpReportOnlyActuallyRestoredPromptCells)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ModelRuntime &runtime=ModelRuntime::instance();
    runtime.setSessionCacheRamCap(CacheCap);
    ASSERT_NO_FATAL_FAILURE(loadEngine());
    CompletionRequest a=request(NOTHINK_MODEL_NAME), b=a;
    a.cache_prompt.reset();
    b.cache_prompt.reset();
    a.max_tokens=1;
    b.max_tokens=1;
    a.messages={{"system", "Remember the red orange yellow green blue violet list."},
        {"user", "Name one colour."}};
    b.messages={{"system", "You are a calculator. Use only numbers."}, {"user", "What is two plus two?"}};
    // Leave cache_prompt unset: both entry points must use its normal default.
    CompletionResponse reply;
    ASSERT_EQ(ArbiterAI::instance().completion(a, reply), ErrorCode::Success);
    const int promptTokens=reply.usage.prompt_tokens;
    ASSERT_GT(promptTokens, 1);
    ASSERT_EQ(ArbiterAI::instance().completion(b, reply), ErrorCode::Success);
    const size_t hits=runtime.getSessionCacheSnapshot().hits;
    ASSERT_EQ(ArbiterAI::instance().completion(a, reply), ErrorCode::Success);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, hits+1);
    const auto history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
    ASSERT_FALSE(history.empty());
    EXPECT_EQ(history.back().cachedPromptTokens, promptTokens-1);
    ASSERT_EQ(ArbiterAI::instance().completion(b, reply), ErrorCode::Success);
    const size_t beforeHttp=runtime.getSessionCacheSnapshot().hits;
    struct HttpHarness {
        server::RequestLimitsServer server;
        std::thread thread;
        ~HttpHarness()
        {
            server.stop();
            if(thread.joinable())
                thread.join();
            InferenceScheduler::instance().shutdown();
        }
    } harness;
    InferenceScheduler::instance().initialize({});
    server::registerRoutes(harness.server);
    const int port=harness.server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    harness.thread=std::thread([&harness]() { harness.server.listen_after_bind(); });
    harness.server.wait_until_ready();
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(60);
    nlohmann::json body={{"model", NOTHINK_MODEL_NAME}, {"messages", a.messages}, {"max_tokens", 1},
        {"temperature", 0}};
    const auto restored=client.Post("/v1/chat/completions", body.dump(), "application/json");
    ASSERT_TRUE(restored)<<restored.error();
    ASSERT_EQ(restored->status, 200)<<restored->body;
    const auto restoredJson=nlohmann::json::parse(restored->body);
    ASSERT_TRUE(restoredJson.contains("timings"))<<restored->body;
    EXPECT_EQ(restoredJson["timings"]["cache_n"], promptTokens-1);
    EXPECT_EQ(restoredJson["timings"]["prompt_n"], 1);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, beforeHttp+1);
    body["cache_prompt"]=false;
    const auto cold=client.Post("/v1/chat/completions", body.dump(), "application/json");
    ASSERT_TRUE(cold)<<cold.error();
    ASSERT_EQ(cold->status, 200)<<cold->body;
    const auto coldJson=nlohmann::json::parse(cold->body);
    ASSERT_TRUE(coldJson.contains("timings"))<<cold->body;
    EXPECT_EQ(coldJson["timings"]["cache_n"], 0);
    EXPECT_EQ(coldJson["timings"]["prompt_n"], promptTokens);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, beforeHttp+1);
}

// GET /api/models/loaded and /api/stats show LoadedModel::slots
TEST_F(LlamaParallelSlotsTest, TheLoadedModelShowsItsSlots)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadParallel(4), ErrorCode::Success);
    auto slots=[]() { return ModelRuntime::instance().getModelState(NOTHINK_MODEL_NAME)->slots; };

    std::vector<SlotStatus> idle=slots();
    ASSERT_EQ(idle.size(), 4u);
    for(const SlotStatus &slot:idle)
    {
        EXPECT_EQ(slot.state, "idle");
        EXPECT_EQ(slot.jobId, 0u);
        EXPECT_EQ(slot.tokens, 0);
    }

    std::vector<std::shared_ptr<InferenceJob>> running={submitStreaming(longRequest(4000)), submitStreaming(longRequest(4000))};
    ASSERT_TRUE(waitFor([&running]()
    {
        return running[0]->completionTokens.load()>8&&running[1]->completionTokens.load()>8;
    }, std::chrono::seconds(60)));

    std::vector<SlotStatus> busy=slots();
    std::set<uint64_t> jobs;
    int generating=0;
    for(const SlotStatus &slot:busy)
    {
        if(slot.state=="generating")
        {
            ++generating;
            jobs.insert(slot.jobId);
            EXPECT_GT(slot.tokens, 8)<<slot.id;
        }
        else
        {
            EXPECT_EQ(slot.state, "idle")<<slot.id;
            EXPECT_EQ(slot.tokens, 0)<<slot.id;
        }
    }
    EXPECT_EQ(generating, 2);
    EXPECT_EQ(jobs, std::set<uint64_t>({running[0]->id, running[1]->id}));

    for(const std::shared_ptr<InferenceJob> &job:running)
        InferenceScheduler::instance().cancel(job->id);
    for(const std::shared_ptr<InferenceJob> &job:running)
        ASSERT_TRUE(waitForJob(job, std::chrono::seconds(30)));

    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME);
    ASSERT_NE(engine, nullptr);
    std::vector<std::vector<int32_t>> cancelled;
    for(int id=0; id<engine->slotCount(); ++id)
        cancelled.push_back(engine->kvRecord(id));
    EXPECT_EQ(std::count_if(cancelled.begin(), cancelled.end(),
        [](const std::vector<int32_t> &record) { return !record.empty(); }), 2);

    // Completion precedes the eventual status snapshot (#1068).
    CompletionResponse reply;
    ASSERT_EQ(ArbiterAI::instance().completion(repeatRequest("4817"), reply), ErrorCode::Success);
    ASSERT_TRUE(waitFor([&]()
    {
        const std::vector<SlotStatus> current=slots();
        return std::all_of(current.begin(), current.end(),
            [](const SlotStatus &slot) { return slot.state=="idle"; });
    }, std::chrono::seconds(5)));
    int replies=0;
    for(const SlotStatus &slot:slots())
    {
        EXPECT_EQ(slot.state, "idle")<<slot.id;
        const std::vector<int32_t> record=engine->kvRecord(slot.id);
        EXPECT_EQ(slot.tokens, static_cast<int>(record.size()))<<slot.id;
        if(!cancelled[slot.id].empty())
            EXPECT_EQ(record, cancelled[slot.id])<<slot.id;
        else if(slot.tokens==reply.usage.prompt_tokens+reply.usage.completion_tokens)
            ++replies;
    }
    EXPECT_EQ(replies, 1);
}

// a slot that fills its context ends alone: its neighbour, generating in the
// same steps, goes on to its end
TEST_F(LlamaParallelSlotsTest, ASlotThatFillsItsContextEndsAlone)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadParallel(2, 512), ErrorCode::Success);

    std::shared_ptr<InferenceJob> overflowing=submitStreaming(longRequest(2000));
    ASSERT_TRUE(waitFor([&overflowing]() { return overflowing->completionTokens.load()>=300; },
        std::chrono::seconds(60)));
    std::shared_ptr<InferenceJob> neighbour=submitStreaming(longRequest(300));

    ASSERT_TRUE(waitForJob(overflowing, std::chrono::seconds(60)));
    EXPECT_EQ(overflowing->result, ErrorCode::GenerationError);
    EXPECT_LT(overflowing->completionTokens.load(), 512);
    EXPECT_FALSE(neighbour->complete.load())<<"the neighbour ended before the overflow";
    ASSERT_TRUE(waitForJob(neighbour, std::chrono::seconds(60)));
    EXPECT_EQ(neighbour->result, ErrorCode::Success)<<neighbour->errorDetail;
    EXPECT_EQ(neighbour->completionTokens.load(), 300);
}

// with kv_unified, context_size stays one request's, and a model promoted
// from Ready gets back the cache it loaded with
TEST_F(LlamaParallelSlotsTest, AUnifiedCacheKeepsTheContextOfOneRequest)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadParallel(4, 1024, true), ErrorCode::Success);
    auto cells=[]() { return llama_n_ctx(ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME)->context()); };
    EXPECT_EQ(ModelRuntime::instance().getModelState(NOTHINK_MODEL_NAME)->contextSize, 1024);
    EXPECT_EQ(cells(), 4096u);

    ASSERT_EQ(ModelRuntime::instance().pinModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
    ASSERT_EQ(ModelRuntime::instance().unloadModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
    ASSERT_EQ(ModelRuntime::instance().getModelState(NOTHINK_MODEL_NAME)->state, ModelState::Ready);
    ASSERT_EQ(loadParallel(4, 1024, true), ErrorCode::Success);
    EXPECT_EQ(ModelRuntime::instance().getModelState(NOTHINK_MODEL_NAME)->contextSize, 1024);
    EXPECT_EQ(cells(), 4096u);
}

// A measurement, not a check: SLOTS_BENCH=1 runs it. The same 8 requests
// (128 tokens each, at once through the scheduler) on 1 and on 4 slots;
// aggregate throughput is every generated token over the wall time.
TEST_F(LlamaParallelSlotsTest, AggregateThroughputOnOneAndFourSlots)
{
    if(!std::getenv("SLOTS_BENCH"))
        GTEST_SKIP()<<"SLOTS_BENCH not set";
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";

    const std::vector<std::string> topics={"a lighthouse", "a dragon", "the sea", "a city at night",
        "a robot", "a forest", "a train journey", "a mountain"};
    const int tokens=128;
    for(int slots:{1, 4})
    {
        ModelRuntime::instance().unloadModel(NOTHINK_MODEL_NAME);
        ASSERT_EQ(loadParallel(slots), ErrorCode::Success);
        CompletionResponse warm;
        ASSERT_EQ(ArbiterAI::instance().completion(repeatRequest("1"), warm), ErrorCode::Success);

        Clock::time_point start=Clock::now();
        std::vector<std::shared_ptr<InferenceJob>> jobs;
        for(const std::string &topic:topics)
        {
            CompletionRequest request=longRequest(tokens);
            request.messages={{"user", "Tell me a story about "+topic+"."}};
            jobs.push_back(submitStreaming(request));
        }
        std::vector<Streamed> runs(jobs.size());
        std::vector<std::thread> readers;
        for(size_t i=0; i<jobs.size(); ++i)
            readers.emplace_back(readStream, jobs[i], std::ref(runs[i]));
        for(std::thread &reader:readers)
            reader.join();
        double seconds=std::chrono::duration<double>(Clock::now()-start).count();

        int generated=0;
        for(const std::shared_ptr<InferenceJob> &job:jobs)
        {
            EXPECT_EQ(job->completionTokens.load(), tokens);
            generated+=job->completionTokens.load();
        }
        std::cout<<"n_parallel "<<slots<<": "<<jobs.size()<<" requests, "<<generated<<" tokens in "
            <<seconds<<" s = "<<generated/seconds<<" tok/s aggregate"<<std::endl;
        InferenceScheduler::instance().shutdown();
    }
}

// ─── speculative decoding ───────────────────────────────────────────────
// At temperature 0 a model that speculates writes what it writes alone:
// NOTHINK_MODEL_PATH (Qwen2.5-1.5B) with the n-gram types; with a draft
// model, DRAFT_TARGET_MODEL_PATH (Qwen3-1.7B-Q8_0, mm ref qwen3-1.7b-q8-gguf)
// drafted for by THINK_MODEL_PATH (Qwen3-0.6B); MOE_MODEL_PATH
// (stories15M_MOE) is a draft model of another vocabulary; with mtp,
// MTP_MODEL_PATH (Qwen3.5-0.8B-Q8_0, mm ref qwen35-0.8b-vision-test), a
// hybrid model with one MTP layer.

static const std::string SPECULATIVE_CODE=
    "def summarize(orders):\n"
    "    total = 0\n"
    "    count = 0\n"
    "    for order in orders:\n"
    "        if order.status == \"paid\":\n"
    "            total += order.amount\n"
    "            count += 1\n"
    "    average = total / count if count else 0\n"
    "    return {\"total\": total, \"count\": count, \"average\": average}\n";

class LlamaSpeculativeTest : public LlamaReasoningBudgetTest {
protected:
    static constexpr const char *DraftTarget="speculative-target-test";
    static constexpr const char *Draft="speculative-draft-test";

    static ErrorCode runWithCallbacks(SlotEngine &engine, SlotJob &job)
    {
        std::promise<ErrorCode> done;
        std::future<ErrorCode> result=done.get_future();
        const std::function<void(ErrorCode)> callback=job.onFinish;
        job.onFinish=[&](ErrorCode code)
        {
            if(callback)
                callback(code);
            done.set_value(code);
        };
        const ErrorCode submitted=engine.submit(std::shared_ptr<SlotJob>(&job, [](SlotJob *) {}));
        if(submitted!=ErrorCode::Success)
            return submitted;
        if(result.wait_for(std::chrono::seconds(30))!=std::future_status::ready)
            engine.stop();
        EXPECT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
        return result.wait_for(std::chrono::seconds(0))==std::future_status::ready?result.get():ErrorCode::GenerationError;
    }

    ErrorCode loadSpeculative(const std::vector<std::string> &types, int slots=1,
        const std::string &model=NOTHINK_MODEL_NAME, const std::string &draft="",
        std::optional<int> reasoningBudget=std::nullopt)
    {
        ModelRuntime::instance().unloadModel(model);
        RuntimeOptions options;
        options.specTypes=types;
        options.nParallel=slots;
        options.reasoningBudget=reasoningBudget;
        if(!draft.empty())
            options.specDraftModel=draft;
        return ArbiterAI::instance().loadModel(model, "test", 4096, &options);
    }

    /// Registers the GGUFs of \p variables as \p names, linked into one
    /// models dir; false when a variable is unset or its file is missing.
    bool useModels(const std::vector<std::pair<const char *, std::string>> &models)
    {
        std::filesystem::path dir=std::filesystem::temp_directory_path()/"arbiterai_speculative_models";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        for(const std::pair<const char *, std::string> &model:models)
        {
            std::filesystem::path file=modelFileFromEnv(model.first);
            if(file.empty())
                return false;
            std::filesystem::path link=dir/(model.second+".gguf");
            std::filesystem::create_symlink(std::filesystem::absolute(file), link);
            if(!registerModelFile(link, model.second, "test"))
                return false;
        }
        return true;
    }

    /// A model that speculates, and how.
    struct Setup {
        std::string name;
        std::string model;
        std::vector<std::string> types;
        std::string draft;
    };

    /// Registers, linked into one models dir, the GGUFs of every setup whose
    /// variables are set: n-gram on NOTHINK_MODEL_PATH, draft with
    /// DRAFT_TARGET_MODEL_PATH and THINK_MODEL_PATH, mtp on MTP_MODEL_PATH.
    std::vector<Setup> availableSetups()
    {
        std::filesystem::path dir=std::filesystem::temp_directory_path()/"arbiterai_speculative_setups";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        auto use=[&dir](const char *variable, const std::string &name)
        {
            std::filesystem::path file=modelFileFromEnv(variable);
            if(file.empty())
                return false;
            std::filesystem::path link=dir/(name+".gguf");
            std::filesystem::create_symlink(std::filesystem::absolute(file), link);
            return registerModelFile(link, name, "test");
        };

        std::vector<Setup> setups;
        if(use("NOTHINK_MODEL_PATH", "spec-ngram"))
            setups.push_back({"ngram_cache", "spec-ngram", {"ngram_cache"}, ""});
        if(!modelFileFromEnv("THINK_MODEL_PATH").empty()&&use("DRAFT_TARGET_MODEL_PATH", "spec-draft-target")
            &&use("THINK_MODEL_PATH", "spec-draft"))
            setups.push_back({"draft", "spec-draft-target", {"draft"}, "spec-draft"});
        if(use("MTP_MODEL_PATH", "spec-mtp"))
            setups.push_back({"mtp", "spec-mtp", {"mtp"}, ""});
        return setups;
    }

    ErrorCode load(const Setup &setup, bool speculate, int slots=1, std::optional<int> reasoningBudget=std::nullopt)
    {
        return loadSpeculative(speculate?setup.types:std::vector<std::string>{"none"}, slots, setup.model, setup.draft,
            reasoningBudget);
    }

    /// A code edit: the reply repeats most of the prompt, as n-gram lookup wants.
    CompletionRequest editRequest(const std::string &model=NOTHINK_MODEL_NAME) const
    {
        CompletionRequest request=LlamaReasoningBudgetTest::request(model);
        request.max_tokens=200;
        request.messages={{"user", "Rename the variable `total` to `paid_total` in this Python function and reply "
            "with the whole function only:\n```python\n"+SPECULATIVE_CODE+"```"}};
        request.cache_prompt=false; // the tests compare replies word for word
        return request;
    }

    /// The drafted and kept tokens of the last request in \p log; -1, -1 for none.
    static std::pair<int, int> draftStats(const std::string &log)
    {
        static const std::regex statsRe(R"(speculative decoding kept (\d+) of (\d+) drafted tokens)");
        std::pair<int, int> stats{-1, -1};
        for(std::sregex_iterator it(log.begin(), log.end(), statsRe), end; it!=end; ++it)
            stats={std::stoi((*it)[2].str()), std::stoi((*it)[1].str())};
        return stats;
    }
};

TEST_F(LlamaSpeculativeTest, SafeTargetFailureAfterDraftingDisablesReuse)
{
    if(!useModels({{"THINK_MODEL_PATH", DraftTarget}, {"THINK_MODEL_PATH", Draft}}))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    for(const std::string type:{"ngram_cache", "draft"})
    {
        SCOPED_TRACE(type);
        ModelRuntime::instance().unloadModel(DraftTarget);
        RuntimeOptions options;
        options.nBatch=32;
        options.nUbatch=16;
        options.specTypes={type};
        options.specDraftModel=Draft;
        ASSERT_EQ(ArbiterAI::instance().loadModel(DraftTarget, "test", 512, &options), ErrorCode::Success);
        std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(DraftTarget);
        ASSERT_NE(engine, nullptr);
        std::vector<int32_t> prompt(64, 14990);
        CompletionRequest request;
        request.temperature=0.0;
        LlamaSampler sampler(engine->model(), request, options, nullptr, std::nullopt);
        ASSERT_TRUE(sampler.valid())<<sampler.error();
        SlotJob job;
        job.promptTokens=&prompt;
        job.sampler=&sampler;
        job.maxTokens=8;
        int sampled=0;
        job.onToken=[&](int32_t) { ++sampled; return false; };
        job.shouldAbort=[&]()
        {
            SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
            {
                return call==SlotEngineTestAccess::BackendCall::Target&&sampled==1?1:0;
            });
            return false;
        };
        EXPECT_EQ(engine->run(job), ErrorCode::GenerationError);
        EXPECT_EQ(sampled, 1);
        EXPECT_TRUE(engine->kvRecord(0).empty());
        EXPECT_TRUE(engine->checkpointCells(0).empty());
        EXPECT_NE(job.errorDetail.find("llama_process result=1"), std::string::npos);
        SlotJob retry;
        retry.promptTokens=&prompt;
        retry.cachePrompt=true;
        retry.shouldAbort=[&]() { SlotEngineTestAccess::inject(*engine, {}); return false; };
        ASSERT_EQ(engine->run(retry), ErrorCode::Success);
        EXPECT_EQ(retry.cachedCells, 0);
    }
}

TEST_F(LlamaSpeculativeTest, OpaqueDraftFailureInvalidatesConfirmedPrefix)
{
    if(!useModels({{"THINK_MODEL_PATH", DraftTarget}, {"THINK_MODEL_PATH", Draft}}))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    for(const std::string type:{"ngram_cache", "draft"})
    {
        SCOPED_TRACE(type);
        ModelRuntime::instance().unloadModel(DraftTarget);
        RuntimeOptions options;
        options.nBatch=32;
        options.nUbatch=16;
        options.specTypes={type};
        options.specDraftModel=Draft;
        ASSERT_EQ(ArbiterAI::instance().loadModel(DraftTarget, "test", 512, &options), ErrorCode::Success);
        std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(DraftTarget);
        ASSERT_NE(engine, nullptr);
        std::vector<int32_t> prompt(160, 14990);
        SlotJob job;
        job.promptTokens=&prompt;
        int draftCalls=0;
        job.shouldAbort=[&]()
        {
            SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
            {
                if(call!=SlotEngineTestAccess::BackendCall::Draft||++draftCalls!=2)
                    return 0;
                EXPECT_EQ(SlotEngineTestAccess::progress(*engine).prompt, 32);
                EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(engine->context()), 0), 63);
                SlotEngineTestAccess::addCheckpoint(*engine, 32);
                return 1;
            });
            return false;
        };
        EXPECT_EQ(engine->run(job), ErrorCode::GenerationError);
        EXPECT_EQ(draftCalls, 2);
        EXPECT_EQ(job.errorDetail, "the draft model failed to decode the batch (at position 63)");
        EXPECT_TRUE(engine->kvRecord(0).empty());
        EXPECT_TRUE(engine->checkpointCells(0).empty());
        EXPECT_EQ(SlotEngineTestAccess::recordPromptCells(*engine), 0);
        SlotJob retry;
        retry.promptTokens=&prompt;
        retry.cachePrompt=true;
        retry.shouldAbort=[&]() { SlotEngineTestAccess::inject(*engine, {}); return false; };
        ASSERT_EQ(engine->run(retry), ErrorCode::Success);
        EXPECT_EQ(retry.cachedCells, 0);
    }
}

TEST_F(LlamaSpeculativeTest, FailedDraftCleanupDisablesReuseEvenBelowMinimum)
{
    if(!useModels({{"THINK_MODEL_PATH", DraftTarget}, {"THINK_MODEL_PATH", Draft}}))
        GTEST_SKIP()<<"THINK_MODEL_PATH not set or file missing";
    for(int minimum:{0, 100})
    {
        SCOPED_TRACE(minimum);
        ModelRuntime::instance().unloadModel(DraftTarget);
        RuntimeOptions options;
        options.nBatch=32;
        options.nUbatch=16;
        options.specTypes={"draft"};
        options.specDraftModel=Draft;
        ASSERT_EQ(ArbiterAI::instance().loadModel(DraftTarget, "test", 512, &options), ErrorCode::Success);
        std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(DraftTarget);
        std::vector<int32_t> prompt(64, 14990);
        CompletionRequest request;
        request.temperature=0.0;
        LlamaSampler sampler(engine->model(), request, options, nullptr, std::nullopt);
        ASSERT_TRUE(sampler.valid())<<sampler.error();
        SlotJob job;
        job.promptTokens=&prompt;
        job.sampler=&sampler;
        job.maxTokens=8;
        job.draftMin=minimum;
        int sampled=0, failures=0, targetCallsAfterDrafting=0;
        job.onToken=[&](int32_t) { ++sampled; return false; };
        job.shouldAbort=[&]()
        {
            SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
            {
                if(call==SlotEngineTestAccess::BackendCall::Target&&failures>0)
                    ++targetCallsAfterDrafting;
                return 0;
            });
            SlotEngineTestAccess::failDraftRemoval(*engine, [&](int, int p0, int)
            {
                if(sampled!=1||p0!=64||failures!=0)
                    return false;
                ++failures;
                // The real draft call has populated an unverified suffix;
                // simulate a removal refusal, leaving those cells in place.
                EXPECT_GE(llama_memory_seq_pos_max(llama_get_memory(SlotEngineTestAccess::draftContext(*engine)), 0), p0);
                return true;
            });
            return false;
        };
        EXPECT_EQ(engine->run(job), ErrorCode::GenerationError);
        EXPECT_EQ(failures, 1);
        EXPECT_EQ(targetCallsAfterDrafting, 0);
        EXPECT_EQ(job.errorDetail, "the draft context failed to remove an unverified suffix");
        EXPECT_EQ(sampled, 1);
        EXPECT_TRUE(engine->kvRecord(0).empty());
        EXPECT_TRUE(engine->checkpointCells(0).empty());
        SlotJob retry;
        retry.promptTokens=&prompt;
        retry.cachePrompt=true;
        retry.shouldAbort=[&]()
        {
            SlotEngineTestAccess::inject(*engine, {});
            SlotEngineTestAccess::failDraftRemoval(*engine, {});
            return false;
        };
        ASSERT_EQ(engine->run(retry), ErrorCode::Success);
        EXPECT_EQ(retry.cachedCells, 0);
    }
}

TEST_F(LlamaSpeculativeTest, CancelledSpeculationRetainsOnlyCommittedTokens)
{
    const std::vector<Setup> setups=availableSetups();
    if(setups.empty())
        GTEST_SKIP()<<"no speculative model fixtures";
    for(const Setup &setup:setups)
    {
        SCOPED_TRACE(setup.name);
        ASSERT_EQ(load(setup, true), ErrorCode::Success);
        std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(setup.model);
        CompletionRequest request=editRequest(setup.model);
        RuntimeOptions options;
        LlamaSampler sampler(engine->model(), request, options, nullptr, std::nullopt);
        ASSERT_TRUE(sampler.valid())<<sampler.error();
        std::vector<int32_t> prompt, sampled, expected;
        Llama provider;
        std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(setup.model);
        ASSERT_TRUE(info.has_value());
        std::string formatted;
        ASSERT_EQ(provider.tokenizePrompt(engine->model(), request, info.value(), std::nullopt, prompt, formatted),
            ErrorCode::Success);
        SlotJob job;
        job.promptTokens=&prompt;
        job.sampler=&sampler;
        job.maxTokens=128;
        job.onToken=[&](int32_t token) { sampled.push_back(token); return false; };
        job.shouldAbort=[&]()
        {
            if(sampled.size()<32)
                return false;
            SlotEngineTestAccess::Snapshot progress=SlotEngineTestAccess::progress(*engine);
            EXPECT_EQ(progress.generated+1, sampled.size());
            expected=prompt;
            expected.insert(expected.end(), sampled.begin(), sampled.begin()+progress.generated);
            return true;
        };
        int completions=0;
        job.onFinish=[&](ErrorCode code)
        {
            ++completions;
            EXPECT_EQ(code, ErrorCode::Cancelled);
            EXPECT_EQ(engine->kvRecord(0), expected);
        };
        ASSERT_EQ(runWithCallbacks(*engine, job), ErrorCode::Cancelled);
        EXPECT_EQ(completions, 1);
        EXPECT_EQ(engine->kvRecord(0), expected);
        EXPECT_GT(job.draftTokens, 0);
        std::vector<int32_t> continuation=expected;
        continuation.push_back(sampled.back());
        SlotJob retry;
        retry.promptTokens=&continuation;
        retry.cachePrompt=true;
        ASSERT_EQ(engine->run(retry), ErrorCode::Success);
        EXPECT_GT(retry.cachedCells, 0);
        EXPECT_LE(retry.cachedCells, expected.size());
    }
}

TEST_F(LlamaSpeculativeTest, MtpEarlyStopKeepsTheCommittedBoundaryHiddenState)
{
    if(!useModels({{"MTP_MODEL_PATH", DraftTarget}}))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.specTypes={"mtp"};
    options.specNMax=4;
    options.specPMin=0.0;
    ASSERT_EQ(ArbiterAI::instance().loadModel(DraftTarget, "test", 512, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(DraftTarget);
    CompletionRequest request;
    request.temperature=0.0;
    LlamaSampler sampler(engine->model(), request, options, nullptr, std::nullopt);
    ASSERT_TRUE(sampler.valid())<<sampler.error();
    std::vector<int32_t> prompt(64, 14990);
    std::vector<float> expected(llama_model_n_embd(engine->model()));
    SlotJob job;
    job.promptTokens=&prompt;
    job.sampler=&sampler;
    job.maxTokens=64;
    bool stoppedInBlock=false;
    int completions=0;
    job.onToken=[&](int32_t)
    {
        // acceptedTokens is set before callbacks for a verified block;
        // stop at its first accepted token, which is excluded from the record.
        if(job.acceptedTokens==0)
            return false;
        stoppedInBlock=true;
        EXPECT_TRUE(llama_get_embeddings_nextn_rows(engine->context(), SlotEngineTestAccess::outputIndex(*engine),
            1, expected.data()));
        return true;
    };
    job.onFinish=[&](ErrorCode)
    {
        ++completions;
        std::vector<uint8_t> context, drafter;
        ASSERT_TRUE(SlotEngineTestAccess::speculative(*engine).saveState(0, context, drafter));
        ASSERT_EQ(drafter.size(), expected.size()*sizeof(float));
        std::vector<uint8_t> bytes(drafter.size());
        std::memcpy(bytes.data(), expected.data(), bytes.size());
        EXPECT_EQ(drafter, bytes);
    };
    ASSERT_EQ(runWithCallbacks(*engine, job), ErrorCode::Success);
    EXPECT_EQ(completions, 1);
    EXPECT_TRUE(stoppedInBlock);
    EXPECT_TRUE(job.stopped);
    EXPECT_GT(job.acceptedTokens, 0);
    EXPECT_GT(engine->kvRecord(0).size(), prompt.size());
}

TEST_F(LlamaSpeculativeTest, CheckpointRestoreRejectsMissingOrMalformedAuxiliaryState)
{
    if(!useModels({{"MTP_MODEL_PATH", DraftTarget}}))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.specTypes={"mtp"};
    ASSERT_EQ(ArbiterAI::instance().loadModel(DraftTarget, "test", 512, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(DraftTarget);
    std::vector<int32_t> prompt(64, 14990);
    for(int missing=0; missing<3; ++missing)
    {
        SCOPED_TRACE(missing);
        SlotJob job;
        job.promptTokens=&prompt;
        ASSERT_EQ(engine->run(job), ErrorCode::Success);
        SlotEngineTestAccess::exclusive(*engine, [&]()
        {
            LlamaSpeculative &spec=SlotEngineTestAccess::speculative(*engine);
            std::vector<uint8_t> context, drafter;
            ASSERT_TRUE(spec.saveState(0, context, drafter));
            ASSERT_FALSE(context.empty());
            ASSERT_FALSE(drafter.empty());
            ASSERT_TRUE(spec.loadState(0, context, drafter));
            if(missing==0)
                context.clear();
            else if(missing==1)
                drafter.clear();
            else
                drafter.push_back(0);
            EXPECT_FALSE(spec.loadState(0, context, drafter));
            EXPECT_FALSE(spec.valid(0));
            EXPECT_FALSE(spec.saveState(0, context, drafter));
        });
        SlotJob retry;
        retry.promptTokens=&prompt;
        retry.cachePrompt=true;
        bool cleared=false;
        retry.onStart=[&]()
        {
            std::vector<uint8_t> context, drafter;
            ASSERT_TRUE(SlotEngineTestAccess::speculative(*engine).saveState(0, context, drafter));
            EXPECT_FALSE(drafter.empty());
            EXPECT_TRUE(std::all_of(drafter.begin(), drafter.end(), [](uint8_t value) { return value==0; }));
            cleared=true;
        };
        ASSERT_EQ(runWithCallbacks(*engine, retry), ErrorCode::Success);
        EXPECT_TRUE(cleared);
        EXPECT_EQ(retry.cachedCells, 0);
    }
}

TEST_F(LlamaSpeculativeTest, EachNgramTypeWritesWhatTheModelWritesAlone)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";

    ASSERT_EQ(loadSpeculative({"none"}), ErrorCode::Success);
    CompletionResponse alone;
    ASSERT_EQ(ArbiterAI::instance().completion(editRequest(), alone), ErrorCode::Success);
    ASSERT_NE(alone.text.find("paid_total"), std::string::npos)<<alone.text;

    for(const std::string type:{"ngram_simple", "ngram_map_k", "ngram_map_k4v", "ngram_mod", "ngram_cache"})
    {
        LogCapture log;
        ASSERT_EQ(loadSpeculative({type}), ErrorCode::Success)<<type;
        CompletionResponse speculated;
        ASSERT_EQ(ArbiterAI::instance().completion(editRequest(), speculated), ErrorCode::Success)<<type;
        EXPECT_EQ(speculated.text, alone.text)<<type;
        EXPECT_EQ(speculated.usage.completion_tokens, alone.usage.completion_tokens)<<type;

        // the drafts were decoded and checked, and some held
        std::pair<int, int> stats=draftStats(log.text());
        std::cout<<type<<": kept "<<stats.second<<" of "<<stats.first<<" drafted tokens, "
            <<alone.usage.completion_tokens<<" generated"<<std::endl;
        EXPECT_GT(stats.first, 0)<<type;
        EXPECT_GT(stats.second, 0)<<type;
    }
}

TEST_F(LlamaSpeculativeTest, ADraftModelWritesWhatTheModelWritesAlone)
{
    if(!useModels({{"DRAFT_TARGET_MODEL_PATH", DraftTarget}, {"THINK_MODEL_PATH", Draft}}))
        GTEST_SKIP()<<"DRAFT_TARGET_MODEL_PATH or THINK_MODEL_PATH not set or file missing";

    ASSERT_EQ(loadSpeculative({"none"}, 1, DraftTarget), ErrorCode::Success);
    CompletionResponse alone;
    ASSERT_EQ(ArbiterAI::instance().completion(editRequest(DraftTarget), alone), ErrorCode::Success);

    LogCapture log;
    ASSERT_EQ(loadSpeculative({"draft"}, 1, DraftTarget, Draft), ErrorCode::Success);
    EXPECT_NE(log.text().find("draft model loaded: 'speculative-draft-test'"), std::string::npos);
    CompletionResponse speculated;
    ASSERT_EQ(ArbiterAI::instance().completion(editRequest(DraftTarget), speculated), ErrorCode::Success);
    EXPECT_EQ(speculated.text, alone.text);
    EXPECT_EQ(speculated.reasoningContent, alone.reasoningContent);
    EXPECT_EQ(speculated.usage.completion_tokens, alone.usage.completion_tokens);

    std::pair<int, int> stats=draftStats(log.text());
    std::cout<<"draft: kept "<<stats.second<<" of "<<stats.first<<" drafted tokens, "
        <<alone.usage.completion_tokens<<" generated"<<std::endl;
    EXPECT_GT(stats.first, 0);
    EXPECT_GT(stats.second, 0);
}

TEST_F(LlamaSpeculativeTest, ADraftLoadPreservesTheTargetsDeviceAllocations)
{
    if(!useModels({{"DRAFT_TARGET_MODEL_PATH", DraftTarget}, {"THINK_MODEL_PATH", Draft}}))
        GTEST_SKIP()<<"DRAFT_TARGET_MODEL_PATH or THINK_MODEL_PATH not set or file missing";

    for(int layers:{0, 99})
    {
        SCOPED_TRACE("n_gpu_layers="+std::to_string(layers));
        RuntimeOptions options;
        options.nGpuLayers=layers;
        options.specTypes=std::vector<std::string>{"none"};
        ASSERT_EQ(ArbiterAI::instance().loadModel(DraftTarget, "test", 4096, &options), ErrorCode::Success);
        std::optional<LoadedModel> alone=ModelRuntime::instance().getModelState(DraftTarget);
        ASSERT_TRUE(alone.has_value());
        int modelMb=alone->cpuMappedBufferMb;
        for(const std::pair<const std::string, DeviceAllocation> &device:alone->deviceAllocations)
            modelMb+=device.second.modelBufferMb;
        ASSERT_GT(modelMb, 0);
        ASSERT_EQ(ModelRuntime::instance().unloadModel(DraftTarget), ErrorCode::Success);

        options.specTypes=std::vector<std::string>{"draft"};
        options.specDraftModel=Draft;
        options.specDraftNGpuLayers=layers;
        ASSERT_EQ(ArbiterAI::instance().loadModel(DraftTarget, "test", 4096, &options), ErrorCode::Success);
        std::optional<LoadedModel> withDraft=ModelRuntime::instance().getModelState(DraftTarget);
        ASSERT_TRUE(withDraft.has_value());
        EXPECT_EQ(withDraft->cpuMappedBufferMb, alone->cpuMappedBufferMb);
        ASSERT_EQ(withDraft->deviceAllocations.size(), alone->deviceAllocations.size());
        for(const std::pair<const std::string, DeviceAllocation> &device:alone->deviceAllocations)
        {
            ASSERT_EQ(withDraft->deviceAllocations.count(device.first), 1u)<<device.first;
            EXPECT_EQ(withDraft->deviceAllocations.at(device.first).modelBufferMb, device.second.modelBufferMb)<<device.first;
        }
        ASSERT_EQ(ModelRuntime::instance().unloadModel(DraftTarget), ErrorCode::Success);
    }
}

TEST_F(LlamaSpeculativeTest, ADraftModelOfAnotherVocabularyFailsTheLoad)
{
    if(!useModels({{"THINK_MODEL_PATH", DraftTarget}, {"MOE_MODEL_PATH", Draft}}))
        GTEST_SKIP()<<"THINK_MODEL_PATH or MOE_MODEL_PATH not set or file missing";

    EXPECT_EQ(loadSpeculative({"draft"}, 1, DraftTarget, Draft), ErrorCode::ModelLoadError);
    LoadErrorDetail error=ModelRuntime::instance().getLastLoadError();
    EXPECT_EQ(error.reason, LoadFailureReason::DraftVocabMismatch);
    EXPECT_STREQ(loadFailureReasonToString(error.reason), "draft_vocab_mismatch");
    EXPECT_EQ(error.summary, "The draft model 'speculative-draft-test' does not share the vocabulary of "
        "'speculative-target-test': speculative decoding needs the same tokenizer in both");
    EXPECT_FALSE(ModelRuntime::instance().getModelState(DraftTarget).has_value());

    // without speculation the same model loads
    EXPECT_EQ(loadSpeculative({"none"}, 1, DraftTarget), ErrorCode::Success);
}

TEST_F(LlamaSpeculativeTest, MtpWritesWhatTheModelWritesAlone)
{
    if(!useModels({{"MTP_MODEL_PATH", DraftTarget}}))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";

    ASSERT_EQ(loadSpeculative({"none"}, 1, DraftTarget), ErrorCode::Success);
    CompletionResponse alone;
    ASSERT_EQ(ArbiterAI::instance().completion(editRequest(DraftTarget), alone), ErrorCode::Success);

    LogCapture log;
    ASSERT_EQ(loadSpeculative({"mtp"}, 1, DraftTarget), ErrorCode::Success);
    EXPECT_NE(log.text().find("load_mtp=true"), std::string::npos);
    EXPECT_NE(log.text().find("[llama] speculative decoding: draft-mtp"), std::string::npos);
    CompletionResponse speculated;
    ASSERT_EQ(ArbiterAI::instance().completion(editRequest(DraftTarget), speculated), ErrorCode::Success);
    EXPECT_EQ(speculated.text, alone.text);
    EXPECT_EQ(speculated.reasoningContent, alone.reasoningContent);
    EXPECT_EQ(speculated.usage.completion_tokens, alone.usage.completion_tokens);

    std::pair<int, int> stats=draftStats(log.text());
    std::cout<<"mtp: kept "<<stats.second<<" of "<<stats.first<<" drafted tokens, "
        <<alone.usage.completion_tokens<<" generated"<<std::endl;
    EXPECT_GT(stats.first, 0);
    EXPECT_GT(stats.second, 0);
}

TEST_F(LlamaSpeculativeTest, MtpOnAModelWithoutMtpLayersFailsTheLoad)
{
    if(!useModels({{"NOTHINK_MODEL_PATH", DraftTarget}}))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";

    EXPECT_EQ(loadSpeculative({"mtp"}, 1, DraftTarget), ErrorCode::ModelLoadError);
    LoadErrorDetail error=ModelRuntime::instance().getLastLoadError();
    EXPECT_EQ(error.reason, LoadFailureReason::UnsupportedOption);
    EXPECT_EQ(error.summary, "Model 'speculative-target-test' has no MTP (multi-token prediction) layers: "
        "speculative type mtp needs a GGUF with them");
    EXPECT_FALSE(ModelRuntime::instance().getModelState(DraftTarget).has_value());
}

// The counts of drafted and kept tokens reach the response's usage, the
// scheduler's job and telemetry.
TEST_F(LlamaSpeculativeTest, TheDraftCountsReachTheResponseTheJobAndTelemetry)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadSpeculative({"ngram_cache"}), ErrorCode::Success);

    LogCapture log;
    CompletionResponse response;
    ASSERT_EQ(ArbiterAI::instance().completion(editRequest(), response), ErrorCode::Success);
    std::pair<int, int> logged=draftStats(log.text());
    EXPECT_GT(logged.second, 0);
    EXPECT_EQ(response.usage.draft_tokens, logged.first);
    EXPECT_EQ(response.usage.draft_accepted_tokens, logged.second);
    nlohmann::json usage=response.usage;
    EXPECT_EQ(usage.value("draft_tokens", -1), logged.first);
    EXPECT_EQ(usage.value("draft_accepted_tokens", -1), logged.second);

    // the n-gram cache learns from each request, so the second one drafts otherwise
    std::pair<int, int> scheduledLogged;
    {
        LogCapture scheduledLog;
        std::shared_ptr<InferenceJob> job=schedule(editRequest());
        ASSERT_EQ(job->result, ErrorCode::Success);
        scheduledLogged=draftStats(scheduledLog.text());
        EXPECT_GT(scheduledLogged.second, 0);
        EXPECT_EQ(job->draftTokens, scheduledLogged.first);
        EXPECT_EQ(job->draftAcceptedTokens, scheduledLogged.second);
    }

    std::vector<InferenceStats> history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
    ASSERT_EQ(history.size(), 2u);
    EXPECT_EQ(history[0].draftTokens, logged.first);
    EXPECT_EQ(history[0].draftAcceptedTokens, logged.second);
    EXPECT_EQ(history[1].draftTokens, scheduledLogged.first);
    EXPECT_EQ(history[1].draftAcceptedTokens, scheduledLogged.second);

    // without speculation the counts are 0 and usage leaves them out
    ASSERT_EQ(loadSpeculative({"none"}), ErrorCode::Success);
    ASSERT_EQ(ArbiterAI::instance().completion(editRequest(), response), ErrorCode::Success);
    EXPECT_EQ(response.usage.draft_tokens, 0);
    EXPECT_FALSE(nlohmann::json(response.usage).contains("draft_tokens"));
}

// speculative.n_max and speculative.n_min of a request bound its drafts; the
// output stays the model's own.
TEST_F(LlamaSpeculativeTest, ARequestsNMaxAndNMinBoundItsDrafts)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadSpeculative({"ngram_cache"}), ErrorCode::Success);

    CompletionResponse unbounded;
    ASSERT_EQ(ArbiterAI::instance().completion(editRequest(), unbounded), ErrorCode::Success);
    // ngram_cache drafts up to 8 tokens a step: more than one per generated token
    ASSERT_GT(unbounded.usage.draft_tokens, unbounded.usage.completion_tokens);

    CompletionRequest one=editRequest();
    one.speculative_n_max=1;
    CompletionResponse capped;
    ASSERT_EQ(ArbiterAI::instance().completion(one, capped), ErrorCode::Success);
    EXPECT_EQ(capped.text, unbounded.text);
    EXPECT_GT(capped.usage.draft_tokens, 0);
    EXPECT_LE(capped.usage.draft_tokens, capped.usage.completion_tokens);

    CompletionRequest none=editRequest();
    none.speculative_n_max=0;
    CompletionResponse off;
    ASSERT_EQ(ArbiterAI::instance().completion(none, off), ErrorCode::Success);
    EXPECT_EQ(off.text, unbounded.text);
    EXPECT_EQ(off.usage.draft_tokens, 0);

    CompletionRequest longer=editRequest();
    longer.speculative_n_min=9;
    CompletionResponse dropped;
    ASSERT_EQ(ArbiterAI::instance().completion(longer, dropped), ErrorCode::Success);
    EXPECT_EQ(dropped.text, unbounded.text);
    EXPECT_EQ(dropped.usage.draft_tokens, 0);
}

// Four requests at once on four slots: each speculates, and with n-gram each
// writes what the model writes alone. The draft and mtp setups' Qwen3 models
// are only held to speculating on every slot: on Vulkan their greedy text
// changes with the batch's size without any speculation (ten requests at once
// without it: 0 and 1 of 10 replies are the text alone, Qwen2.5's 10 of 10),
// so their text is counted, not compared.
TEST_F(LlamaSpeculativeTest, OnFourSlotsEachRequestWritesWhatTheModelWritesAlone)
{
    std::vector<Setup> setups=availableSetups();
    if(setups.empty())
        GTEST_SKIP()<<"none of NOTHINK_MODEL_PATH, DRAFT_TARGET_MODEL_PATH+THINK_MODEL_PATH, MTP_MODEL_PATH set";

    for(const Setup &setup:setups)
    {
        ASSERT_EQ(load(setup, false, 4), ErrorCode::Success)<<setup.name;
        CompletionResponse alone;
        ASSERT_EQ(ArbiterAI::instance().completion(editRequest(setup.model), alone), ErrorCode::Success)<<setup.name;

        ASSERT_EQ(load(setup, true, 4), ErrorCode::Success)<<setup.name;
        std::vector<CompletionResponse> responses(4);
        std::vector<ErrorCode> results(4, ErrorCode::Success);
        std::vector<std::thread> threads;
        for(size_t i=0; i<responses.size(); ++i)
        {
            threads.emplace_back([&, i]()
            {
                results[i]=ArbiterAI::instance().completion(editRequest(setup.model), responses[i]);
            });
        }
        for(std::thread &thread:threads)
            thread.join();

        const bool heldToAlone=setup.name=="ngram_cache";
        int same=0;
        for(size_t i=0; i<responses.size(); ++i)
        {
            ASSERT_EQ(results[i], ErrorCode::Success)<<setup.name<<" #"<<i;
            EXPECT_FALSE(responses[i].text.empty()&&responses[i].reasoningContent.empty())<<setup.name<<" #"<<i;
            EXPECT_GT(responses[i].usage.draft_accepted_tokens, 0)<<setup.name<<" #"<<i;
            if(heldToAlone)
            {
                EXPECT_EQ(responses[i].text, alone.text)<<setup.name<<" #"<<i;
                EXPECT_EQ(responses[i].reasoningContent, alone.reasoningContent)<<setup.name<<" #"<<i;
            }
            same+=responses[i].text==alone.text&&responses[i].reasoningContent==alone.reasoningContent?1:0;
        }
        std::cout<<setup.name<<" on 4 slots: kept "<<responses[0].usage.draft_accepted_tokens<<" of "
            <<responses[0].usage.draft_tokens<<" drafted tokens (first request); "<<same
            <<" of 4 replies are the text alone"<<std::endl;
    }
}

// A json_schema's grammar constrains the drafts' verification as it does the
// model alone: the reply is the same, and valid JSON of the schema.
TEST_F(LlamaSpeculativeTest, WithAJsonSchemaEachSetupWritesWhatTheModelWritesAlone)
{
    std::vector<Setup> setups=availableSetups();
    if(setups.empty())
        GTEST_SKIP()<<"none of NOTHINK_MODEL_PATH, DRAFT_TARGET_MODEL_PATH+THINK_MODEL_PATH, MTP_MODEL_PATH set";

    const nlohmann::json schema={
        {"type", "object"},
        {"properties", {{"function", {{"type", "string"}}}, {"renamed", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
        {"required", {"function", "renamed"}}
    };
    for(const Setup &setup:setups)
    {
        CompletionRequest request=editRequest(setup.model);
        request.messages={{"user", "Rename the variable `total` to `paid_total` in this Python function. Reply with JSON: "
            "\"function\" is the whole new function, \"renamed\" the names you changed.\n```python\n"+SPECULATIVE_CODE+"```"}};
        request.json_schema=schema;
        request.max_tokens=400;

        // without reasoning, so the tokens go to the JSON
        ASSERT_EQ(load(setup, false, 1, 0), ErrorCode::Success)<<setup.name;
        CompletionResponse alone;
        ASSERT_EQ(ArbiterAI::instance().completion(request, alone), ErrorCode::Success)<<setup.name;

        ASSERT_EQ(load(setup, true, 1, 0), ErrorCode::Success)<<setup.name;
        CompletionResponse speculated;
        ASSERT_EQ(ArbiterAI::instance().completion(request, speculated), ErrorCode::Success)<<setup.name;
        EXPECT_EQ(speculated.text, alone.text)<<setup.name;
        EXPECT_GT(speculated.usage.draft_accepted_tokens, 0)<<setup.name;
        std::cout<<setup.name<<" with a json_schema: kept "<<speculated.usage.draft_accepted_tokens<<" of "
            <<speculated.usage.draft_tokens<<" drafted tokens"<<std::endl;

        nlohmann::json reply=nlohmann::json::parse(speculated.text, nullptr, false);
        ASSERT_FALSE(reply.is_discarded())<<setup.name<<": "<<speculated.text<<" REASONING "<<speculated.reasoningContent<<" FINISH "<<speculated.finishReason;
        EXPECT_TRUE(reply.contains("function")&&reply["function"].is_string())<<setup.name<<": "<<speculated.text;
        EXPECT_TRUE(reply.contains("renamed")&&reply["renamed"].is_array())<<setup.name<<": "<<speculated.text;
    }
}

// Generation tok/s with and without speculation on the code-edit prompt: the
// median of 3 runs after a warm-up, from telemetry. A measurement, not a check:
// it runs only when SPECULATIVE_BENCH names the setups ("all", or a comma list
// of ngram_simple, ngram_map_k, ngram_map_k4v, ngram_mod, ngram_cache, draft,
// mtp), one per `mm run --lock gpu` for a quiet GPU.
TEST_F(LlamaSpeculativeTest, BenchGenerationSpeedWithAndWithoutSpeculation)
{
    const char *only=std::getenv("SPECULATIVE_BENCH");
    if(!only)
        GTEST_SKIP()<<"SPECULATIVE_BENCH not set";
    std::vector<Setup> setups;
    for(const Setup &setup:availableSetups())
    {
        if(setup.name!="ngram_cache")
        {
            setups.push_back(setup);
            continue;
        }
        for(const char *type:{"ngram_simple", "ngram_map_k", "ngram_map_k4v", "ngram_mod", "ngram_cache"})
            setups.push_back({type, setup.model, {type}, ""});
    }
    const std::string wanted=std::string(",")+only+",";
    auto speed=[this](const Setup &setup, CompletionResponse &last)
    {
        std::vector<double> runs;
        for(int i=0; i<4; ++i)
        {
            EXPECT_EQ(ArbiterAI::instance().completion(editRequest(setup.model), last), ErrorCode::Success);
            if(i>0)
                runs.push_back(TelemetryCollector::instance().getHistory(std::chrono::minutes(60)).back().generationTokensPerSecond);
        }
        std::sort(runs.begin(), runs.end());
        return runs[runs.size()/2];
    };
    int measured=0;
    for(const Setup &setup:setups)
    {
        if(wanted!=",all,"&&wanted.find(","+setup.name+",")==std::string::npos)
            continue;
        ASSERT_EQ(load(setup, false), ErrorCode::Success)<<setup.name;
        CompletionResponse alone;
        const double without=speed(setup, alone);
        ASSERT_EQ(load(setup, true), ErrorCode::Success)<<setup.name;
        CompletionResponse speculated;
        const double with=speed(setup, speculated);
        ++measured;
        std::cout<<"BENCH "<<setup.name<<" ("<<setup.model<<(setup.draft.empty()?"":" drafted by "+setup.draft)<<"): "
            <<std::fixed<<std::setprecision(1)<<without<<" tok/s without, "<<with<<" tok/s with ("
            <<std::setprecision(2)<<(without>0.0?with/without:0.0)<<"x); kept "<<speculated.usage.draft_accepted_tokens
            <<" of "<<speculated.usage.draft_tokens<<" drafted; "<<speculated.usage.completion_tokens<<" tokens; same text: "
            <<(speculated.text==alone.text&&speculated.reasoningContent==alone.reasoningContent?"yes":"no")<<std::endl;
    }
    if(measured==0)
        GTEST_SKIP()<<"no setup of SPECULATIVE_BENCH='"<<only<<"' has its model";
}

TEST_F(LlamaSpeculativeTest, TheMtpCacheTakesTheModelsCacheTypes)
{
    if(!useModels({{"MTP_MODEL_PATH", DraftTarget}}))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";

    auto loadLog=[this](const std::optional<std::string> &draftK)
    {
        ModelRuntime::instance().unloadModel(DraftTarget);
        RuntimeOptions options;
        options.specTypes=std::vector<std::string>{"mtp"};
        options.kvCacheTypeK="q8_0";
        options.kvCacheTypeV="q8_0";
        options.specCacheTypeK=draftK;
        LogCapture log;
        EXPECT_EQ(ArbiterAI::instance().loadModel(DraftTarget, "test", 4096, &options), ErrorCode::Success);
        return log.text();
    };

    std::string inherited=loadLog(std::nullopt);
    EXPECT_NE(inherited.find("K (q8_0)"), std::string::npos)<<inherited;
    EXPECT_EQ(inherited.find("K (f16)"), std::string::npos)<<inherited;

    std::string explicitType=loadLog(std::string("f16"));
    EXPECT_NE(explicitType.find("K (f16)"), std::string::npos)<<explicitType;
    ModelRuntime::instance().unloadModel(DraftTarget);
}

// ─── context checkpoints ────────────────────────────────────────────────
// A hybrid model's recurrent state cannot drop the end of a sequence: a
// follow-up turn that shares only part of the slot's cells resumes from the
// checkpoint its first turn saved 4 tokens before the prompt's end, and
// writes what a full prefill writes.

class LlamaCheckpointTest : public LlamaSpeculativeTest {
protected:
    static constexpr const char *Hybrid="checkpoint-hybrid-test";

    ErrorCode loadHybrid(bool speculate, std::optional<int> checkpoints=std::nullopt)
    {
        ModelRuntime::instance().unloadModel(Hybrid);
        RuntimeOptions options;
        options.specTypes=speculate?std::vector<std::string>{"mtp"}:std::vector<std::string>{"none"};
        options.ctxCheckpoints=checkpoints;
        return ArbiterAI::instance().loadModel(Hybrid, "test", 4096, &options);
    }

    CompletionRequest turn(const std::vector<Message> &messages) const
    {
        CompletionRequest request=LlamaReasoningBudgetTest::request(Hybrid);
        request.max_tokens=40;
        request.cache_prompt=true;
        request.messages=messages;
        return request;
    }

    std::vector<Message> firstTurn() const
    {
        return {{"user", "Here is a Python function:\n```python\n"+SPECULATIVE_CODE+"```\nWhat does it return? One sentence."}};
    }
};

TEST_F(LlamaCheckpointTest, CancelledPrefillRestoresAnEarlierCheckpointOrPrefillsAgain)
{
    if(!useModels({{"MTP_MODEL_PATH", Hybrid}}))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";
    for(bool speculate:{false, true})
    {
        for(int checkpoints:{0, 8})
        {
            for(int shared:{80, 95})
            {
                SCOPED_TRACE(shared);
                SCOPED_TRACE(speculate);
                SCOPED_TRACE(checkpoints);
                ModelRuntime::instance().unloadModel(Hybrid);
                RuntimeOptions options;
                options.specTypes=speculate?std::vector<std::string>{"mtp"}:std::vector<std::string>{"none"};
                options.nBatch=16;
                options.nUbatch=16;
                options.ctxCheckpoints=checkpoints;
                ASSERT_EQ(ArbiterAI::instance().loadModel(Hybrid, "test", 512, &options), ErrorCode::Success);
                std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Hybrid);
                SlotEngineTestAccess::exclusive(*engine, [&]() { SlotEngineTestAccess::checkpointStep(*engine, 32); });
                std::vector<int32_t> prompt(160, 14990);
                SlotJob job;
                job.promptTokens=&prompt;
                job.cachePrompt=true;
                job.shouldAbort=[&]() { return SlotEngineTestAccess::progress(*engine).prompt>=96; };
                ASSERT_EQ(engine->run(job), ErrorCode::Cancelled);
                EXPECT_EQ(engine->kvRecord(0), std::vector<int32_t>(prompt.begin(), prompt.begin()+96));
                std::vector<int> saved=engine->checkpointCells(0);
                if(checkpoints>0)
                {
                    ASSERT_FALSE(saved.empty());
                    EXPECT_LE(saved.back(), 96);
                }
                else
                    EXPECT_TRUE(saved.empty());
                // Diverge before the confirmed boundary. Reusing fewer cells
                // also requires the matching MTP hidden row from a checkpoint.
                std::vector<int32_t> retryPrompt=prompt;
                retryPrompt[shared]=14991;
                SlotJob retry;
                retry.promptTokens=&retryPrompt;
                retry.cachePrompt=true;
                LogCapture log;
                ASSERT_EQ(engine->run(retry), ErrorCode::Success);
                EXPECT_EQ(retry.cachedCells, checkpoints>0?64:0);
                if(checkpoints>0)
                    EXPECT_NE(log.text().find("restored the context checkpoint at 64 cells"), std::string::npos);
                else
                    EXPECT_NE(log.text().find("full prefill"), std::string::npos);
            }
        }
    }
}

TEST_F(LlamaCheckpointTest, AFollowUpTurnResumesFromACheckpoint)
{
    if(!useModels({{"MTP_MODEL_PATH", Hybrid}}))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";

    for(bool speculate:{false, true})
    {
        SCOPED_TRACE(speculate?"mtp":"no speculation");
        ASSERT_EQ(loadHybrid(speculate), ErrorCode::Success);
        std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Hybrid);
        ASSERT_NE(engine, nullptr);
        EXPECT_TRUE(engine->checkpointing());

        CompletionResponse first;
        ASSERT_EQ(ArbiterAI::instance().completion(turn(firstTurn()), first), ErrorCode::Success);
        std::vector<int> cells=engine->checkpointCells(0);
        ASSERT_FALSE(cells.empty());
        EXPECT_EQ(cells.back(), first.usage.prompt_tokens-4);

        std::vector<Message> messages=firstTurn();
        messages.push_back({"assistant", first.text});
        messages.push_back({"user", "Now rename `count` to `paid_count`. Just say which lines change."});

        LogCapture log;
        CompletionResponse resumed;
        ASSERT_EQ(ArbiterAI::instance().completion(turn(messages), resumed), ErrorCode::Success);
        EXPECT_NE(log.text().find("cache_prompt: restored the context checkpoint at "+std::to_string(cells.back())+" cells"),
            std::string::npos)<<log.text();
        EXPECT_EQ(log.text().find("full prefill"), std::string::npos)<<log.text();
        // the reused cells count in the request's prompt, not in its prompt speed
        std::vector<InferenceStats> history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
        ASSERT_FALSE(history.empty());
        EXPECT_EQ(history.back().promptTokens, resumed.usage.prompt_tokens);
        EXPECT_EQ(history.back().cachedPromptTokens, cells.back());
        EXPECT_DOUBLE_EQ(history.back().promptTokensPerSecond, InferenceStats::promptRate(history.back().promptTokens,
            cells.back(), history.back().promptTimeMs));

        ASSERT_EQ(loadHybrid(speculate), ErrorCode::Success);
        CompletionResponse fresh;
        ASSERT_EQ(ArbiterAI::instance().completion(turn(messages), fresh), ErrorCode::Success);
        EXPECT_EQ(resumed.text, fresh.text);
    }
    ModelRuntime::instance().unloadModel(Hybrid);
}

TEST_F(LlamaCheckpointTest, WithoutCheckpointsAFollowUpTurnPrefillsAgain)
{
    if(!useModels({{"MTP_MODEL_PATH", Hybrid}}))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";

    ASSERT_EQ(loadHybrid(false, 0), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Hybrid);
    ASSERT_NE(engine, nullptr);
    EXPECT_FALSE(engine->checkpointing());

    CompletionResponse first;
    ASSERT_EQ(ArbiterAI::instance().completion(turn(firstTurn()), first), ErrorCode::Success);
    EXPECT_TRUE(engine->checkpointCells(0).empty());

    std::vector<Message> messages=firstTurn();
    messages.push_back({"assistant", first.text});
    messages.push_back({"user", "Thanks."});
    LogCapture log;
    CompletionResponse second;
    ASSERT_EQ(ArbiterAI::instance().completion(turn(messages), second), ErrorCode::Success);
    EXPECT_NE(log.text().find("full prefill"), std::string::npos)<<log.text();
    ModelRuntime::instance().unloadModel(Hybrid);
}

class LlamaCacheLookupAgreementTest : public LlamaCheckpointTest {
protected:
    void compare(const CompletionRequest &request, CacheLookupResult &estimate, CompletionResponse &response,
        bool scheduled=false)
    {
        ASSERT_EQ(ArbiterAI::instance().lookupCache(request, estimate, "test"), ErrorCode::Success);
        ASSERT_EQ(estimate.status, CacheLookupResult::Status::Estimated)<<estimate.reason;
        ASSERT_TRUE(estimate.promptTokens);
        ASSERT_TRUE(estimate.estimatedReusableTokens);
        ASSERT_TRUE(estimate.remainingPromptTokens);
        EXPECT_EQ(*estimate.remainingPromptTokens, *estimate.promptTokens-*estimate.estimatedReusableTokens);
        EXPECT_LT(*estimate.estimatedReusableTokens, *estimate.promptTokens);
        if(scheduled)
        {
            const std::shared_ptr<InferenceJob> job=schedule(request);
            ASSERT_TRUE(job->complete);
            ASSERT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
            EXPECT_EQ(*estimate.promptTokens, job->tokens.size());
            EXPECT_EQ(*estimate.estimatedReusableTokens, job->cachedPromptTokens);
            EXPECT_EQ(*estimate.remainingPromptTokens, job->tokens.size()-job->cachedPromptTokens);
            response.text=job->reply.content;
            response.usage.prompt_tokens=job->tokens.size();
            // complete is published before telemetry's final runtime read.
            // Joining the idle workers makes the next observation stable.
            InferenceScheduler::instance().shutdown();
        }
        else
        {
            ASSERT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::Success);
            const std::vector<InferenceStats> history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
            ASSERT_FALSE(history.empty());
            EXPECT_EQ(*estimate.promptTokens, response.usage.prompt_tokens);
            EXPECT_EQ(*estimate.estimatedReusableTokens, history.back().cachedPromptTokens);
            EXPECT_EQ(*estimate.remainingPromptTokens, history.back().promptTokens-history.back().cachedPromptTokens);
        }
        std::cout<<"lookup agreement model="<<request.model<<" scheduled="<<scheduled
            <<" source="<<static_cast<int>(estimate.source)<<" prompt="<<*estimate.promptTokens
            <<" reuse="<<*estimate.estimatedReusableTokens<<" remaining="<<*estimate.remainingPromptTokens<<std::endl;
    }
};

TEST_F(LlamaCacheLookupAgreementTest, OrdinaryMultiSlotContinuationIdenticalAndDisabledMatchMeasuredReuse)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    for(bool speculate:{false, true})
    {
        SCOPED_TRACE(speculate);
        ASSERT_EQ(loadSpeculative({speculate?"ngram_cache":"none"}, 4), ErrorCode::Success);
        CompletionRequest a=request(NOTHINK_MODEL_NAME);
        a.cache_prompt.reset(); // exercise generation's default
        a.max_tokens=16;
        a.messages={{"user", "Name three colours."}};
        CompletionRequest b=a;
        b.messages={{"user", "Name three animals."}};
        CacheLookupResult aEstimate, bEstimate;
        CompletionResponse aReply, bReply;
        ASSERT_NO_FATAL_FAILURE(compare(a, aEstimate, aReply));
        ASSERT_NO_FATAL_FAILURE(compare(b, bEstimate, bReply));
        EXPECT_EQ(*aEstimate.estimatedReusableTokens, 0u);
        EXPECT_EQ(*bEstimate.estimatedReusableTokens, 0u);
        ASSERT_TRUE(aEstimate.slotId);
        ASSERT_TRUE(bEstimate.slotId);
        EXPECT_NE(aEstimate.slotId, bEstimate.slotId);
        for(const auto &conversation:{std::make_pair(a, aReply), std::make_pair(b, bReply)})
        {
            CompletionRequest followUp=conversation.first;
            followUp.messages.push_back({"assistant", conversation.second.text});
            followUp.messages.push_back({"user", "Now name one more."});
            CacheLookupResult estimate;
            CompletionResponse reply;
            ASSERT_NO_FATAL_FAILURE(compare(followUp, estimate, reply, true));
            EXPECT_GE(*estimate.estimatedReusableTokens, conversation.second.usage.prompt_tokens);
            EXPECT_EQ(estimate.slotId, conversation.first.messages[0].content==a.messages[0].content
                ?aEstimate.slotId:bEstimate.slotId);
            ASSERT_NO_FATAL_FAILURE(compare(followUp, estimate, reply));
            EXPECT_EQ(*estimate.estimatedReusableTokens, *estimate.promptTokens-1);
            EXPECT_EQ(*estimate.remainingPromptTokens, 1u);
            followUp.cache_prompt=false;
            ASSERT_NO_FATAL_FAILURE(compare(followUp, estimate, reply, true));
            EXPECT_EQ(*estimate.estimatedReusableTokens, 0u);
            EXPECT_EQ(estimate.reason, "cache_disabled");
        }
    }
}

TEST_F(LlamaCacheLookupAgreementTest, HybridCheckpointAndMtpResumeMatchMeasuredReuse)
{
    if(!useModels({{"MTP_MODEL_PATH", Hybrid}}))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";
    for(bool speculate:{false, true})
    {
        SCOPED_TRACE(speculate);
        ASSERT_EQ(loadHybrid(speculate, 8), ErrorCode::Success);
        CompletionResponse first;
        CacheLookupResult estimate;
        ASSERT_NO_FATAL_FAILURE(compare(turn(firstTurn()), estimate, first));
        EXPECT_EQ(*estimate.estimatedReusableTokens, 0u);
        if(speculate)
            EXPECT_GT(TelemetryCollector::instance().getHistory(std::chrono::minutes(5)).back().draftTokens, 0);
        const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Hybrid);
        const std::vector<int> checkpoints=engine->checkpointCells(0);
        ASSERT_FALSE(checkpoints.empty());
        std::vector<Message> messages=firstTurn();
        messages.push_back({"assistant", first.text});
        messages.push_back({"user", "Now rename count to paid_count. One sentence."});
        CompletionResponse next;
        ASSERT_NO_FATAL_FAILURE(compare(turn(messages), estimate, next, true));
        EXPECT_EQ(*estimate.estimatedReusableTokens, checkpoints.back());
        EXPECT_GT(*estimate.estimatedReusableTokens, 0u);
        // Rewinding an identical hybrid prompt still needs a resumable boundary.
        ASSERT_NO_FATAL_FAILURE(compare(turn(messages), estimate, next));
        EXPECT_GT(*estimate.estimatedReusableTokens, 0u);
    }
}

TEST_F(LlamaCacheLookupAgreementTest, HybridWithoutCheckpointReportsZeroDespiteMatchingPrefix)
{
    if(!useModels({{"MTP_MODEL_PATH", Hybrid}}))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";
    for(bool speculate:{false, true})
    {
        SCOPED_TRACE(speculate);
        ASSERT_EQ(loadHybrid(speculate, 0), ErrorCode::Success);
        CompletionResponse first;
        CacheLookupResult estimate;
        ASSERT_NO_FATAL_FAILURE(compare(turn(firstTurn()), estimate, first));
        if(speculate)
            EXPECT_GT(TelemetryCollector::instance().getHistory(std::chrono::minutes(5)).back().draftTokens, 0);
        EXPECT_TRUE(ModelRuntime::instance().getSlotEngine(Hybrid)->checkpointCells(0).empty());
        std::vector<Message> messages=firstTurn();
        messages.push_back({"assistant", first.text});
        messages.push_back({"user", "Thanks. What is the variable named?"});
        CompletionResponse next;
        ASSERT_NO_FATAL_FAILURE(compare(turn(messages), estimate, next, true));
        EXPECT_EQ(*estimate.estimatedReusableTokens, 0u);
        EXPECT_EQ(*estimate.remainingPromptTokens, *estimate.promptTokens);
        ASSERT_NO_FATAL_FAILURE(compare(turn(messages), estimate, next));
        EXPECT_EQ(*estimate.estimatedReusableTokens, 0u);
    }
}

TEST_F(LlamaCacheLookupAgreementTest, HostRestoreIntoReplacementSlotMatchesMeasuredReuse)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ModelRuntime::instance().setSessionCacheRamCap(128*1024*1024);
    ASSERT_EQ(loadSpeculative({"none"}), ErrorCode::Success);
    CompletionRequest a=request(NOTHINK_MODEL_NAME);
    a.cache_prompt=true;
    a.max_tokens=16;
    a.messages={{"user", "Name three colours."}};
    CompletionRequest b=a;
    b.messages={{"user", "Name three animals."}};
    CompletionResponse reply;
    CacheLookupResult estimate;
    ASSERT_NO_FATAL_FAILURE(compare(a, estimate, reply));
    ASSERT_NO_FATAL_FAILURE(compare(b, estimate, reply));
    ASSERT_GT(ModelRuntime::instance().getSessionCacheSnapshot().entries, 0u);
    ASSERT_NO_FATAL_FAILURE(compare(a, estimate, reply, true));
    EXPECT_EQ(estimate.source, CacheLookupResult::Source::Host);
    EXPECT_EQ(estimate.slotId, 0);
    EXPECT_EQ(*estimate.estimatedReusableTokens, *estimate.promptTokens-1);
    EXPECT_GT(ModelRuntime::instance().getSessionCacheSnapshot().hits, 0u);
}

TEST_F(LlamaCacheLookupAgreementTest, RegisteredHttpLookupMatchesCompletionCacheN)
{
    const std::filesystem::path file=modelFileFromEnv("NOTHINK_MODEL_PATH");
    if(file.empty())
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_TRUE(registerModelFile(file, NOTHINK_MODEL_NAME, "Q4_K_M"));
    RuntimeOptions options;
    options.nParallel=2;
    options.specTypes=std::vector<std::string>{"none"};
    ASSERT_EQ(ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "Q4_K_M", 4096, &options), ErrorCode::Success);
    server::RequestLimitsServer http;
    http.new_task_queue=[]() { return new httplib::ThreadPool(2); };
    const server::OriginPolicyParseResult policy=server::parseOriginPolicy(nlohmann::json::object());
    ASSERT_TRUE(policy.policy)<<policy.error;
    server::registerRoutes(http, *policy.policy, 64*1024);
    const int port=http.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    std::atomic<bool> exited{false};
    std::thread listener([&]() { http.listen_after_bind(); exited=true; });
    struct Stop {
        httplib::Server &http;
        std::thread &thread;
        ~Stop() { http.stop(); if(thread.joinable()) thread.join(); }
    } stop{http, listener};
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!http.is_running()&&!exited&&std::chrono::steady_clock::now()<deadline)
        std::this_thread::yield();
    ASSERT_TRUE(http.is_running());
    httplib::Client client("127.0.0.1", port);
    client.set_connection_timeout(3);
    client.set_read_timeout(120);
    nlohmann::json body={{"model", NOTHINK_MODEL_NAME+":Q4_K_M"}, {"max_tokens", 16}, {"temperature", 0.0},
        {"messages", {{{"role", "user"}, {"content", "Name three colours."}}}},
        {"tool_choice", "none"}, {"stop", {"END"}}, {"lora", nlohmann::json::array()},
        {"speculative.n_max", 3}, {"cache_prompt", true}};
    const nlohmann::json parameters={{"type", "object"}, {"properties", {{"city", {{"type", "string"}}}}}};
    const nlohmann::json function={{"name", "weather"}, {"parameters", parameters}};
    body["tools"]=nlohmann::json::array({{{"type", "function"}, {"function", function}}});
    body["messages"]=nlohmann::json::array({
        {{"role", "user"}, {"content", "What is the weather in Paris?"}},
        {{"role", "assistant"}, {"content", nullptr}, {"tool_calls", {{{"id", "call1"}, {"type", "function"},
            {"function", {{"name", "weather"}, {"arguments", "{\"city\":\"Paris\"}"}}}}}}},
        {{"role", "tool"}, {"name", "weather"}, {"tool_call_id", "call1"}, {"content", "Sunny."}},
        {{"role", "user"}, {"content", "Name three colours."}}
    });
    for(int turn=0; turn<4; ++turn)
    {
        SCOPED_TRACE(turn);
        const httplib::Result lookup=client.Post("/v1/cache/lookup", body.dump(), "application/json");
        ASSERT_TRUE(lookup);
        ASSERT_EQ(lookup->status, 200)<<lookup->body;
        const nlohmann::json estimate=nlohmann::json::parse(lookup->body);
        ASSERT_EQ(estimate["status"], "estimated")<<estimate;
        EXPECT_EQ(estimate["requested_variant"], "Q4_K_M");
        EXPECT_EQ(estimate["resident_variant"], "Q4_K_M");
        InferenceScheduler::instance().initialize({});
        const httplib::Result completion=client.Post("/v1/chat/completions", body.dump(), "application/json");
        ASSERT_TRUE(completion);
        ASSERT_EQ(completion->status, 200)<<completion->body;
        const nlohmann::json measured=nlohmann::json::parse(completion->body);
        ASSERT_TRUE(measured.contains("timings"))<<measured;
        EXPECT_EQ(estimate["estimated_reusable_tokens"], measured["timings"]["cache_n"]);
        EXPECT_EQ(estimate["prompt_tokens"], measured["usage"]["prompt_tokens"]);
        EXPECT_EQ(estimate["remaining_prompt_tokens"],
            measured["usage"]["prompt_tokens"].get<int>()-measured["timings"]["cache_n"].get<int>());
        EXPECT_EQ(estimate["estimated_reusable_tokens"], measured["usage"]["prompt_tokens_details"]["cached_tokens"]);
        InferenceScheduler::instance().shutdown();
        std::cout<<"HTTP lookup="<<estimate<<" measured timings="<<measured["timings"]<<std::endl;
        if(turn==0)
        {
            EXPECT_EQ(estimate["estimated_reusable_tokens"], 0);
            body["messages"].push_back(measured["choices"][0]["message"]);
            body["messages"].push_back({{"role", "user"}, {"content", "Now name one more."}});
        }
        else if(turn==1)
            EXPECT_GT(estimate["estimated_reusable_tokens"].get<int>(), 0);
        else if(turn==2)
        {
            EXPECT_EQ(estimate["remaining_prompt_tokens"], 1);
            body["cache_prompt"]=false;
        }
        else
            EXPECT_EQ(estimate["estimated_reusable_tokens"], 0);
    }
}

static void expectWarmSlotIdle(const std::shared_ptr<SlotEngine> &engine)
{
    const std::chrono::steady_clock::time_point until=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while(engine->slotStatus().front().state!="idle"&&std::chrono::steady_clock::now()<until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    EXPECT_EQ(engine->slotStatus().front().state, "idle");
    EXPECT_EQ(engine->slotStatus().front().jobId, 0u);
}

class LlamaResidentWarmTest : public LlamaCheckpointTest {
protected:
    static void expectRetained(const std::shared_ptr<SlotEngine> &engine, const std::shared_ptr<InferenceJob> &job)
    {
        ASSERT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
        EXPECT_EQ(job->completionTokens.load(), 0);
        EXPECT_EQ(job->draftTokens, 0);
        EXPECT_EQ(job->draftAcceptedTokens, 0);
        EXPECT_EQ(job->finishReason, "length");
        EXPECT_TRUE(job->resultText.empty());
        EXPECT_TRUE(job->reply.content.empty());
        EXPECT_TRUE(job->reply.reasoningContent.empty());
        EXPECT_TRUE(job->reply.toolCalls.empty());
        EXPECT_EQ(engine->kvRecord(0), job->tokens);
        expectWarmSlotIdle(engine);
    }
};

TEST_F(LlamaResidentWarmTest, AttentionAndHybridWarmReuseWithAndWithoutSpeculation)
{
    if(!useModels({{"NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME}, {"MTP_MODEL_PATH", Hybrid}}))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH and MTP_MODEL_PATH required";
    for(bool hybrid:{false, true})
    {
        const std::string name=hybrid?Hybrid:NOTHINK_MODEL_NAME;
        for(bool speculate:{false, true})
        {
            SCOPED_TRACE(name+" speculate="+std::to_string(speculate));
            RuntimeOptions options;
            options.specTypes={speculate?(hybrid?"mtp":"ngram_cache"):"none"};
            options.ctxCheckpoints=8;
            auto reload=[&]()
            {
                ModelRuntime::instance().unloadModel(name);
                return ArbiterAI::instance().loadModel(name, "test", 4096, &options);
            };
            ASSERT_EQ(reload(), ErrorCode::Success);
            std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(name);
            EXPECT_EQ(engine->checkpointing(), hybrid);
            EXPECT_TRUE(engine->kvRecord(0).empty());
            CompletionRequest warm=editRequest(name);
            warm.max_tokens=0;
            warm.cache_prompt=true;
            const std::shared_ptr<InferenceJob> warmed=schedule(warm);
            expectRetained(engine, warmed);
            EXPECT_EQ(warmed->cachedPromptTokens, 0);
            EXPECT_GT(warmed->promptTokens, 100);
            if(hybrid)
                EXPECT_FALSE(engine->checkpointCells(0).empty());
            CompletionRequest generate=warm;
            generate.max_tokens=16;
            const std::shared_ptr<InferenceJob> reused=schedule(generate);
            ASSERT_EQ(reused->result, ErrorCode::Success)<<reused->errorDetail;
            EXPECT_GT(reused->cachedPromptTokens, 0);
            EXPECT_LT(reused->cachedPromptTokens, reused->promptTokens);
            EXPECT_GT(reused->completionTokens.load(), 0);
            ASSERT_EQ(reload(), ErrorCode::Success);
            const std::shared_ptr<InferenceJob> cold=schedule(generate);
            ASSERT_EQ(cold->result, ErrorCode::Success)<<cold->errorDetail;
            EXPECT_EQ(cold->cachedPromptTokens, 0);
            EXPECT_EQ(reused->resultText, cold->resultText);
            EXPECT_EQ(reused->completionTokens.load(), cold->completionTokens.load());
            std::cout<<"WARM_REUSE "<<name<<" speculate="<<speculate<<" warm="<<warmed->promptTokens
                <<"/"<<warmed->cachedPromptTokens<<"/"<<warmed->completionTokens.load()
                <<" reuse="<<reused->promptTokens<<"/"<<reused->cachedPromptTokens<<"/"<<reused->completionTokens.load()
                <<" cold="<<cold->promptTokens<<"/"<<cold->cachedPromptTokens<<"/"<<cold->completionTokens.load()<<std::endl;
            ModelRuntime::instance().unloadModel(name);
        }
    }
}

TEST_F(LlamaResidentWarmTest, HttpReuseChangedPrefixDisplacementAndVariantReload)
{
    const std::filesystem::path file=modelFileFromEnv("NOTHINK_MODEL_PATH");
    if(file.empty())
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH required";
    nlohmann::json variants=nlohmann::json::array();
    for(const std::string quant:{"Q4_K_M", "Q8_0"})
        variants.push_back({{"quantization", quant}, {"file_size_mb", 1000},
            {"download", {{"filename", file.filename().string()}, {"url", ""}}}});
    ASSERT_TRUE(registerModelFile(file, NOTHINK_MODEL_NAME, "Q4_K_M", {{"variants", variants}}));
    ASSERT_EQ(ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "Q4_K_M", 1024), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME);
    InferenceScheduler::instance().initialize({});
    struct Harness {
        server::RequestLimitsServer server;
        std::thread thread;
        ~Harness()
        {
            server.stop();
            if(thread.joinable())
                thread.join();
        }
    } harness;
    server::registerRoutes(harness.server);
    const int port=harness.server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    harness.thread=std::thread([&]() { harness.server.listen_after_bind(); });
    harness.server.wait_until_ready();
    httplib::Client client("127.0.0.1", port);
    client.set_read_timeout(60);
    nlohmann::json body={{"model", NOTHINK_MODEL_NAME}, {"temperature", 0}, {"cache_prompt", true},
        {"max_tokens", 0}, {"messages", {{{"role", "system"}, {"content", "You remember the following Python code: "+SPECULATIVE_CODE}},
            {{"role", "user"}, {"content", "Say hello."}}}}};
    auto post=[&](const nlohmann::json &input)
    {
        const httplib::Result response=client.Post("/v1/chat/completions", input.dump(), "application/json");
        EXPECT_TRUE(response);
        if(!response)
            return nlohmann::json::object();
        EXPECT_EQ(response->status, 200)<<response->body;
        return nlohmann::json::parse(response->body);
    };
    const nlohmann::json warmed=post(body);
    ASSERT_TRUE(warmed.contains("timings"));
    EXPECT_EQ(warmed["timings"]["cache_n"], 0);
    EXPECT_GT(warmed["timings"]["prompt_n"].get<int>(), 0);
    const std::vector<int32_t> record=engine->kvRecord(0);
    EXPECT_EQ(record.size(), warmed["usage"]["prompt_tokens"].get<size_t>());
    expectWarmSlotIdle(engine);
    body["max_tokens"]=8;
    const nlohmann::json reused=post(body);
    EXPECT_GT(reused["timings"]["cache_n"].get<int>(), 0);
    EXPECT_EQ(reused["timings"]["cache_n"].get<int>()+reused["timings"]["prompt_n"].get<int>(),
        reused["usage"]["prompt_tokens"].get<int>());
    EXPECT_EQ(reused["usage"]["prompt_tokens_details"]["cached_tokens"], reused["timings"]["cache_n"]);
    body["max_tokens"]=0;
    body["messages"][1]["content"]="Say goodbye instead.";
    const nlohmann::json changed=post(body);
    EXPECT_GT(changed["timings"]["cache_n"].get<int>(), 0);
    EXPECT_LT(changed["timings"]["cache_n"].get<int>(), changed["usage"]["prompt_tokens"].get<int>());
    nlohmann::json displaced=body;
    displaced["messages"]={{{"role", "user"}, {"content", "Completely unrelated: the ocean is blue."}}};
    post(displaced);
    body["max_tokens"]=8;
    const nlohmann::json fallback=post(body);
    EXPECT_LT(fallback["timings"]["cache_n"].get<int>(), changed["timings"]["cache_n"].get<int>());
    ASSERT_EQ(ModelRuntime::instance().unloadModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
    ASSERT_EQ(ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "Q8_0", 1024), ErrorCode::Success);
    engine=ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME);
    EXPECT_TRUE(engine->kvRecord(0).empty());
    const nlohmann::json fresh=post(body);
    EXPECT_EQ(fresh["timings"]["cache_n"], 0);
    EXPECT_EQ(fallback["choices"], fresh["choices"]);
    EXPECT_EQ(ModelRuntime::instance().getModelState(NOTHINK_MODEL_NAME)->variant, "Q8_0");
    std::cout<<"HTTP_REUSE cold="<<warmed["timings"]<<" reused="<<reused["timings"]
        <<" changed="<<changed["timings"]<<" displaced="<<fallback["timings"]<<" reload="<<fresh["timings"]<<std::endl;
}

TEST_F(LlamaResidentWarmTest, DirectStreamingAndLocalBatchRetainWarmState)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH required";
    ASSERT_EQ(LlamaReasoningBudgetTest::load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME);
    CompletionRequest warm=editRequest(NOTHINK_MODEL_NAME);
    warm.max_tokens=0;
    warm.cache_prompt=true;
    Llama provider;
    const ModelInfo info=ModelManager::instance().getModelInfo(NOTHINK_MODEL_NAME).value();
    std::vector<int32_t> tokens;
    std::string formatted;
    ASSERT_EQ(provider.tokenizePrompt(engine->model(), warm, info, std::nullopt, tokens, formatted), ErrorCode::Success);
    for(bool waitCallback:{false, true})
    {
        int chunks=0;
        const auto callback=[&](const std::string &) { ++chunks; };
        ASSERT_EQ(waitCallback?provider.streamingCompletion(warm, callback, []() {}):
            provider.streamingCompletion(warm, callback), ErrorCode::Success);
        EXPECT_EQ(chunks, 0);
        const std::vector<InferenceStats> history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
        ASSERT_FALSE(history.empty());
        EXPECT_EQ(history.back().completionTokens, 0);
        EXPECT_EQ(history.back().draftTokens, 0);
        EXPECT_EQ(history.back().promptTokens, tokens.size());
        EXPECT_EQ(engine->kvRecord(0), tokens);
    }
    const std::vector<CompletionResponse> responses=ArbiterAI::instance().batchCompletion({warm, warm});
    ASSERT_EQ(responses.size(), 2u);
    for(const CompletionResponse &response:responses)
    {
        EXPECT_EQ(response.model, NOTHINK_MODEL_NAME);
        EXPECT_EQ(response.provider, "llama");
        EXPECT_EQ(response.finishReason, "length");
        EXPECT_EQ(response.usage.prompt_tokens, tokens.size());
        EXPECT_EQ(response.usage.completion_tokens, 0);
        EXPECT_TRUE(response.text.empty());
        EXPECT_TRUE(response.reasoningContent.empty());
        EXPECT_TRUE(response.toolCalls.empty());
    }
    EXPECT_EQ(engine->kvRecord(0), tokens);
    expectWarmSlotIdle(engine);
    CompletionRequest generate=warm;
    generate.max_tokens=8;
    const std::shared_ptr<InferenceJob> reused=schedule(generate);
    EXPECT_EQ(reused->result, ErrorCode::Success);
    EXPECT_GT(reused->cachedPromptTokens, 0);
}

TEST_F(LlamaResidentWarmTest, CancelTimeoutContextAndUnloadNeverAcknowledgeWarmSuccess)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH required";
    ASSERT_EQ(LlamaReasoningBudgetTest::load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME);
    CompletionRequest warm=editRequest(NOTHINK_MODEL_NAME);
    warm.max_tokens=0;
    warm.cache_prompt=true;
    Llama provider;
    const ModelInfo info=ModelManager::instance().getModelInfo(NOTHINK_MODEL_NAME).value();
    // A real rendered long prompt takes more than one n_batch step.
    warm.messages={{"user", std::string()}};
    for(int i=0; i<3200; ++i)
        warm.messages.front().content+=" apple";
    std::vector<int32_t> tokens;
    std::string formatted;
    ASSERT_EQ(provider.tokenizePrompt(engine->model(), warm, info, std::nullopt, tokens, formatted), ErrorCode::Success);
    ASSERT_GT(tokens.size(), llama_n_batch(engine->context()));
    CompletionRequest invalidTools=warm;
    invalidTools.tools=std::vector<ToolDefinition>{cityTool("get_weather", "Get weather")};
    invalidTools.tool_choice="get_time";
    CompletionResponse invalidReply;
    EXPECT_EQ(ArbiterAI::instance().completion(invalidTools, invalidReply), ErrorCode::InvalidRequest);
    EXPECT_TRUE(engine->kvRecord(0).empty());
    std::string result;
    std::shared_ptr<LlamaGeneration> cancelled;
    std::atomic<int> decoded{0};
    ASSERT_EQ(provider.prepareGeneration(*engine, warm, info, tokens, std::nullopt, nullptr, result, nullptr,
        [&]()
        {
            decoded=engine->slotStatus().front().tokens;
            return decoded.load()>0;
        }, nullptr, cancelled), ErrorCode::Success);
    const ErrorCode cancelledCode=engine->run(*cancelled);
    cancelled->complete(cancelledCode);
    EXPECT_EQ(cancelledCode, ErrorCode::Cancelled);
    ASSERT_GT(decoded.load(), 0);
    ASSERT_LT(decoded.load(), tokens.size());
    EXPECT_EQ(cancelled->completionTokens(), 0);
    EXPECT_TRUE(result.empty());
    const std::vector<int32_t> retained(tokens.begin(), tokens.begin()+decoded.load());
    EXPECT_EQ(engine->kvRecord(0), retained);

    CompletionRequest tooLong=warm;
    tooLong.messages.front().content=std::string(50000, 'x');
    const std::shared_ptr<InferenceJob> contextFailure=schedule(tooLong);
    EXPECT_NE(contextFailure->result, ErrorCode::Success);
    EXPECT_EQ(contextFailure->completionTokens.load(), 0);
    EXPECT_TRUE(contextFailure->finishReason.empty());
    EXPECT_EQ(engine->kvRecord(0), retained);

    // Exercise the remaining lifecycle cases with an independent cold prefill.
    warm.cache_prompt=false;
    // Hold an active prefill at onStart so the timeout and unload are
    // deterministic and do not depend on the speed of this GPU.
    std::promise<void> started;
    std::promise<void> release;
    std::shared_future<void> released=release.get_future().share();
    std::promise<ErrorCode> ended;
    std::shared_ptr<LlamaGeneration> held;
    ASSERT_EQ(provider.prepareGeneration(*engine, warm, info, tokens, std::nullopt, nullptr, result, nullptr,
        nullptr, nullptr, held), ErrorCode::Success);
    held->onStart=[&]() { started.set_value(); released.wait(); };
    held->onFinish=[&](ErrorCode code) { ended.set_value(code); };
    ASSERT_EQ(engine->submit(held), ErrorCode::Success);
    started.get_future().wait();
    int promptCount=0, completionCount=0;
    double promptMs=0, generationMs=0;
    const ErrorCode timeout=provider.runInferenceWithTokens(*engine, warm, info, tokens, std::nullopt,
        nullptr, result, promptCount, completionCount, promptMs, generationMs, nullptr, nullptr,
        nullptr, nullptr, std::chrono::milliseconds(1));
    EXPECT_EQ(timeout, ErrorCode::ServerOverloaded);
    EXPECT_EQ(completionCount, 0);
    std::future<ErrorCode> unload=std::async(std::launch::async, [&]() { return ModelRuntime::instance().unloadModel(NOTHINK_MODEL_NAME); });
    // stop() rejects submissions before it waits for the active engine step.
    ErrorCode submitted=ErrorCode::Success;
    const std::chrono::steady_clock::time_point until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(submitted==ErrorCode::Success&&std::chrono::steady_clock::now()<until)
    {
        std::shared_ptr<SlotJob> probe=std::make_shared<SlotJob>();
        probe->promptTokens=&tokens;
        probe->shouldAbort=[]() { return true; };
        submitted=engine->submit(probe);
        if(submitted==ErrorCode::Success)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(submitted, ErrorCode::ModelNotLoaded);
    release.set_value();
    const ErrorCode unloaded=ended.get_future().get();
    held->complete(unloaded);
    EXPECT_EQ(unloaded, ErrorCode::ModelNotLoaded);
    EXPECT_EQ(unload.get(), ErrorCode::Success);
    EXPECT_TRUE(engine->kvRecord(0).empty());
    EXPECT_TRUE(result.empty());
    EXPECT_EQ(held->completionTokens(), 0);
    EXPECT_EQ(ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME), nullptr);
    ASSERT_EQ(LlamaReasoningBudgetTest::load(NOTHINK_MODEL_NAME, std::nullopt), ErrorCode::Success);
    const std::shared_ptr<InferenceJob> recovered=schedule(editRequest(NOTHINK_MODEL_NAME));
    EXPECT_EQ(recovered->result, ErrorCode::Success);
    EXPECT_EQ(recovered->cachedPromptTokens, 0);
    EXPECT_GT(recovered->completionTokens.load(), 0);
    std::cout<<"WARM_FAILURES prompt="<<tokens.size()<<" decoded_before_cancel="<<decoded.load()
        <<" cancel="<<static_cast<int>(cancelledCode)<<" context="<<static_cast<int>(contextFailure->result)
        <<" timeout="<<static_cast<int>(timeout)<<" unload="<<static_cast<int>(unloaded)<<std::endl;
}

class LlamaWarmLoraTest : public LlamaLoraTest {};

TEST_F(LlamaWarmLoraTest, WarmAdapterIdentityControlsPrefixReuse)
{
    TelemetryCollector::reset();
    registerModel("warm-lora", 0.0);
    ASSERT_EQ(ModelRuntime::instance().loadModel("warm-lora", "Q8_0", 256), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine("warm-lora");
    CompletionRequest warm=story("warm-lora");
    warm.cache_prompt=true;
    warm.max_tokens=0;
    CompletionResponse response;
    ASSERT_EQ(ArbiterAI::instance().completion(warm, response), ErrorCode::Success);
    EXPECT_FALSE(engine->kvRecord(0).empty());
    EXPECT_EQ(engine->kvRecord(0).size(), response.usage.prompt_tokens);
    EXPECT_EQ(response.usage.completion_tokens, 0);
    EXPECT_TRUE(response.text.empty());
    EXPECT_EQ(response.finishReason, "length");
    expectWarmSlotIdle(engine);
    CompletionRequest adapted=warm;
    adapted.lora=std::vector<LoraRequest>{{0, 1.0}};
    ASSERT_EQ(ArbiterAI::instance().completion(adapted, response), ErrorCode::Success);
    std::vector<InferenceStats> history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
    ASSERT_FALSE(history.empty());
    EXPECT_EQ(history.back().cachedPromptTokens, 0);
    EXPECT_EQ(response.usage.completion_tokens, 0);
    EXPECT_TRUE(response.text.empty());
    EXPECT_FALSE(engine->kvRecord(0).empty());
    adapted.max_tokens=8;
    ASSERT_EQ(ArbiterAI::instance().completion(adapted, response), ErrorCode::Success);
    history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
    ASSERT_FALSE(history.empty());
    EXPECT_GT(history.back().cachedPromptTokens, 0);
    EXPECT_LT(history.back().cachedPromptTokens, history.back().promptTokens);
    std::cout<<"WARM_LORA same_adapter="<<history.back().promptTokens<<"/"<<history.back().cachedPromptTokens
        <<"/"<<history.back().completionTokens<<std::endl;
    EXPECT_GT(response.usage.completion_tokens, 0);
    adapted.cache_prompt=false;
    CompletionResponse cold;
    ASSERT_EQ(ArbiterAI::instance().completion(adapted, cold), ErrorCode::Success);
    // As in CachePromptDoesNotReuseCellsAnotherAdapterSetMade, tail-only
    // decoding with this adapter can change greedy text even on the CPU.
    EXPECT_EQ(response.usage.completion_tokens, cold.usage.completion_tokens);
    EXPECT_FALSE(cold.text.empty());
}

class LlamaHarmonyWarmTest : public LlamaGptOssTemplateTest {};

TEST_F(LlamaHarmonyWarmTest, RealHarmonyAndTemplateWarmWithoutReplyAndReuseResidentState)
{
    for(const std::string name:{TEMPLATE_NAME, HARMONY_NAME})
    for(bool speculate:{false, true})
    {
        SCOPED_TRACE(name+" speculate="+std::to_string(speculate));
        nlohmann::json model=ModelManager::modelInfoToJson(ModelManager::instance().getModelInfo(name).value());
        model["max_output_tokens"]=16;
        std::string error;
        ASSERT_TRUE(ModelManager::instance().updateModelFromJson(model, error))<<error;
        RuntimeOptions options;
        options.specTypes={speculate?"ngram_cache":"none"};
        ASSERT_EQ(ArbiterAI::instance().loadModel(name, "Q4_K_M", 4096, &options), ErrorCode::Success);
        const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(name);
        CompletionRequest warm=weatherRequest();
        warm.model=name;
        warm.max_tokens=0;
        warm.cache_prompt=true;
        warm.tool_choice="required";
        const std::shared_ptr<InferenceJob> warmed=schedule(warm);
        ASSERT_EQ(warmed->result, ErrorCode::Success)<<warmed->errorDetail;
        EXPECT_EQ(warmed->completionTokens.load(), 0);
        EXPECT_EQ(warmed->draftTokens, 0);
        EXPECT_EQ(warmed->finishReason, "length");
        EXPECT_TRUE(warmed->resultText.empty());
        EXPECT_TRUE(warmed->reply.content.empty());
        EXPECT_TRUE(warmed->reply.reasoningContent.empty());
        EXPECT_TRUE(warmed->reply.toolCalls.empty());
        EXPECT_EQ(engine->kvRecord(0), warmed->tokens);
        expectWarmSlotIdle(engine);
        EXPECT_EQ(warmed->cachedPromptTokens, 0);
        EXPECT_GT(warmed->promptTokens, 0);
        EXPECT_TRUE(streamJob(warm).empty());
        EXPECT_EQ(engine->kvRecord(0), warmed->tokens);
        warm.max_tokens=8;
        const std::shared_ptr<InferenceJob> reused=schedule(warm);
        EXPECT_EQ(reused->result, ErrorCode::Success);
        EXPECT_GT(reused->cachedPromptTokens, 0);
        EXPECT_GT(reused->completionTokens.load(), 0);
        std::cout<<"HARMONY_WARM "<<name<<" speculate="<<speculate<<" warm="<<warmed->promptTokens<<"/"<<warmed->cachedPromptTokens
            <<"/"<<warmed->completionTokens.load()<<" reuse="<<reused->promptTokens<<"/"<<reused->cachedPromptTokens
            <<"/"<<reused->completionTokens.load()<<std::endl;
        ModelRuntime::instance().unloadModel(name);
    }
}

class SlotEngineProgressTestAccess {
public:
    using Observation=SlotEngine::ServiceObservation;
    using Observer=std::function<void(bool, bool, const std::vector<Observation> &)>;

    static void observe(SlotEngine &engine, Observer observer)
    {
        std::lock_guard<std::mutex> lock(engine.m_mutex);
        engine.m_serviceObserver=std::move(observer);
    }

    static size_t queued(SlotEngine &engine)
    {
        std::lock_guard<std::mutex> lock(engine.m_mutex);
        return engine.m_queue.size();
    }
};

// A bounded barrier after actual backend service, before sampling. It lets a
// second public request reach admission without racing a fast first prefill.
class SlotServiceTrace {
public:
    using Clock=std::chrono::steady_clock;
    using Observation=SlotEngineProgressTestAccess::Observation;
    struct Turn {
        bool mixed=false;
        bool priority=false;
        std::vector<Observation> slots;
        double ms=0.0;
    };

    explicit SlotServiceTrace(std::shared_ptr<SlotEngine> engine, size_t barrierTurns=1)
        :m_engine(std::move(engine)), m_barrierTurns(barrierTurns)
    {
        SlotEngineProgressTestAccess::observe(*m_engine,
            [this](bool mixed, bool priority, const std::vector<Observation> &slots)
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_turns.push_back({mixed, priority, slots,
                    std::chrono::duration<double, std::milli>(Clock::now()-m_start).count()});
                m_cv.notify_all();
                if(m_turns.size()<=m_barrierTurns
                    &&!m_cv.wait_for(lock, std::chrono::seconds(30), [this]() { return m_released>=m_turns.size(); }))
                    m_barrierTimedOut=true;
            });
    }

    ~SlotServiceTrace()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_released=std::numeric_limits<size_t>::max();
            m_cv.notify_all();
        }
        m_engine->stop();
        SlotEngineProgressTestAccess::observe(*m_engine, nullptr);
    }

    bool first()
    {
        return waitForTurn(1);
    }

    bool waitForTurn(size_t count)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_cv.wait_for(lock, std::chrono::seconds(30), [this, count]() { return m_turns.size()>=count; });
    }

    void release()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_released;
        m_cv.notify_all();
    }

    std::vector<Turn> turns()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        EXPECT_FALSE(m_barrierTimedOut);
        return m_turns;
    }

    static void checkMixedProgress(const std::vector<Turn> &turns, int32_t urgentPriority=0)
    {
        int mixedTurns=0;
        int urgentPrefill=0;
        int urgentDecode=0;
        int backgroundPrefill=0;
        int progressWhileGenerating=0;
        int lastBackgroundService=0;
        double firstUrgentPrefill=-1.0, firstUrgentDecode=-1.0, firstFairPrefill=-1.0;
        size_t turnIndex=0;
        for(const Turn &turn:turns)
        {
            for(const Observation &slot:turn.slots)
            {
                std::ostringstream line;
                line<<"PRIORITY_TURN turn="<<turnIndex<<" mixed="<<turn.mixed
                    <<" priority_turn="<<turn.priority<<" job="<<slot.jobId<<" rank="<<slot.priority
                    <<" anchor="<<slot.anchor<<" prefill="<<slot.prefilling<<" cells="<<slot.cells
                    <<"/"<<slot.promptCells<<" prefill_added="<<slot.prefillTokens
                    <<" decode_added="<<slot.decodeTokens<<" ms="<<turn.ms;
                std::cout<<line.str()<<std::endl;
            }
            ++turnIndex;
            if(!turn.mixed)
                continue;
            ++mixedTurns;
            const Observation *background=nullptr, *urgent=nullptr;
            int prefill=0, anchors=0;
            for(const Observation &slot:turn.slots)
            {
                prefill+=slot.prefillTokens;
                if(slot.anchor)
                {
                    ++anchors;
                    EXPECT_GT(slot.prefillTokens+slot.decodeTokens, 0);
                }
                if(slot.priority==10)
                    background=&slot;
                if(slot.priority==urgentPriority)
                    urgent=&slot;
            }
            ASSERT_NE(background, nullptr);
            ASSERT_NE(urgent, nullptr);
            EXPECT_EQ(anchors, 1);
            EXPECT_LE(prefill, 512);
            if(background->prefilling&&background->cells<background->promptCells)
            {
                if(urgent->prefillTokens>0)
                {
                    ++urgentPrefill;
                    if(firstUrgentPrefill<0)
                        firstUrgentPrefill=turn.ms;
                }
                if(urgent->decodeTokens>0)
                {
                    ++urgentDecode;
                    if(firstUrgentDecode<0)
                        firstUrgentDecode=turn.ms;
                }
                if(background->prefillTokens>0)
                {
                    ++backgroundPrefill;
                    if(firstFairPrefill<0)
                        firstFairPrefill=turn.ms;
                    if(!urgent->prefilling)
                        ++progressWhileGenerating;
                }
                if(background->prefillTokens>0)
                    lastBackgroundService=mixedTurns;
                EXPECT_LE(mixedTurns-lastBackgroundService, 8);
                if(turn.priority&&urgent->anchor)
                    EXPECT_EQ(background->prefillTokens, 0);
            }
        }
        EXPECT_GT(urgentPrefill, 0)<<"urgent request's own prefill must precede background prefill completion";
        EXPECT_GT(urgentDecode, 0)<<"urgent decode must precede background prefill completion";
        EXPECT_GT(backgroundPrefill, 0)<<"unfinished background prefill must receive useful service";
        EXPECT_GT(progressWhileGenerating, 1)<<"background must continue while urgent decode remains runnable";
        std::cout<<"PRIORITY_SERVICE mixed_turns="<<mixedTurns<<" urgent_prefill_turns="<<urgentPrefill
            <<" urgent_decode_while_background_unfinished="<<urgentDecode
            <<" background_unfinished_prefill_turns="<<backgroundPrefill
            <<" background_progress_while_urgent_generates="<<progressWhileGenerating
            <<" first_urgent_prefill_ms="<<firstUrgentPrefill<<" first_urgent_decode_ms="<<firstUrgentDecode
            <<" first_fair_prefill_ms="<<firstFairPrefill<<std::endl;
    }

private:
    std::shared_ptr<SlotEngine> m_engine;
    Clock::time_point m_start=Clock::now();
    std::mutex m_mutex;
    std::condition_variable m_cv;
    size_t m_released=0;
    size_t m_barrierTurns=1;
    bool m_barrierTimedOut=false;
    std::vector<Turn> m_turns;
};

class LlamaPriorityWorkloadTest : public LlamaParallelSlotsTest, public ::testing::WithParamInterface<int> {};

TEST_P(LlamaPriorityWorkloadTest, InteractiveAndBackgroundBothAdvance)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    const int setting=GetParam();
    const bool scheduled=(setting&2)!=0, streaming=(setting&1)!=0;
    RuntimeOptions options;
    options.nParallel=2;
    options.nBatch=512;
    options.nUbatch=512;
    options.prefillYield=setting>=4?50:0;
    options.specTypes=streaming?std::vector<std::string>{"ngram_simple"}:std::vector<std::string>{"none"};
    ASSERT_EQ(ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "test", 8192, &options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME);

    CompletionRequest urgent=longRequest(64);
    urgent.priority=scheduled?0:-5;
    std::string notes;
    for(int i=0; i<100; ++i)
        notes+="The lighthouse keeper checked the lamp. ";
    urgent.messages={{"user", notes+"Tell a story about the keeper."}};
    CompletionResponse alone;
    ASSERT_EQ(ArbiterAI::instance().completion(urgent, alone), ErrorCode::Success);
    ASSERT_FALSE(alone.text.empty());

    CompletionRequest background=longRequest(1000);
    background.priority=10;
    notes.clear();
    for(int i=0; i<650; ++i)
        notes+="The background ledger records another inspected lamp. ";
    background.messages={{"user", notes+"Summarize the ledger."}};
    SlotServiceTrace trace(engine);
    std::shared_ptr<InferenceJob> running=submitStreaming(background);
    const bool first=trace.first();
    if(!first)
        trace.release();
    ASSERT_TRUE(first);

    std::future<Streamed> direct;
    std::shared_ptr<InferenceJob> asked;
    if(scheduled)
        asked=InferenceScheduler::instance().submit(urgent, streaming);
    else
        direct=std::async(std::launch::async, [urgent, streaming]()
        {
            Streamed out;
            if(streaming)
                streamLibrary(urgent, out);
            else
            {
                CompletionResponse response;
                out.result=ArbiterAI::instance().completion(urgent, response);
                out.text=response.text;
            }
            return out;
        });
    const bool queued=waitFor([&engine]() { return SlotEngineProgressTestAccess::queued(*engine)==1; },
        std::chrono::seconds(30));
    trace.release();
    // Always join direct work, even after a bounded failure.
    if(!queued)
        engine->stop();
    EXPECT_TRUE(queued);
    std::string text;
    if(scheduled)
    {
        const bool completed=waitForJob(asked, std::chrono::seconds(120));
        if(!completed)
            engine->stop();
        ASSERT_TRUE(completed);
        EXPECT_EQ(asked->result, ErrorCode::Success);
        if(streaming)
        {
            Streamed out;
            readStream(asked, out);
            EXPECT_EQ(out.result, ErrorCode::Success);
            text=out.text;
        }
        else
            text=asked->resultText;
    }
    else
    {
        const bool completed=direct.wait_for(std::chrono::seconds(120))==std::future_status::ready;
        if(!completed)
            engine->stop();
        Streamed out=direct.get();
        EXPECT_TRUE(completed);
        EXPECT_EQ(out.result, ErrorCode::Success);
        text=out.text;
    }
    InferenceScheduler::instance().cancel(running->id);
    EXPECT_TRUE(waitForJob(running, std::chrono::seconds(30)));
    EXPECT_EQ(running->result, ErrorCode::Cancelled);
    EXPECT_EQ(text, alone.text);
    const std::vector<SlotServiceTrace::Turn> turns=trace.turns();
    ASSERT_FALSE(turns.empty());
    ASSERT_EQ(turns.front().slots.size(), 1u);
    EXPECT_GT(turns.front().slots.front().promptCells, 5000);
    SlotServiceTrace::checkMixedProgress(turns, urgent.priority.value());
    std::cout<<"PRIORITY_CONFIG yield="<<options.prefillYield.value()<<" path="<<(scheduled?"scheduler":"direct")
        <<" streaming="<<streaming<<" priority="<<urgent.priority.value()
        <<" slots=2 n_batch="<<llama_n_batch(engine->context())
        <<" speculation="<<options.specTypes.value().front()<<" prompt_cells="<<turns.front().slots.front().promptCells
        <<" background_result=Cancelled output_matches_solo=true"<<std::endl;
}

INSTANTIATE_TEST_SUITE_P(LocalPriority, LlamaPriorityWorkloadTest, ::testing::Range(0, 8),
    [](const ::testing::TestParamInfo<int> &info)
    {
        return std::string(info.param>=4?"Yield50":"Yield0")+((info.param&2)?"Scheduler":"Direct")
            +((info.param&1)?"Streaming":"Ordinary");
    });

class LlamaPriorityLoraTest : public LlamaLoraTest, public ::testing::WithParamInterface<int> {
protected:
    void TearDown() override
    {
        InferenceScheduler::instance().shutdown();
        LlamaLoraTest::TearDown();
    }
};

TEST_P(LlamaPriorityLoraTest, DifferentAdaptersAndDraftsKeepMakingUsefulProgress)
{
    registerModel("priority-draft", std::nullopt);
    registerModel("priority-lora", 0.0);
    RuntimeOptions options;
    options.nParallel=2;
    options.nBatch=128;
    options.nUbatch=128;
    options.nGpuLayers=0;
    options.nThreads=1;
    options.nThreadsBatch=1;
    options.prefillYield=GetParam();
    options.specTypes=std::vector<std::string>{"draft"};
    options.specDraftModel="priority-draft";
    options.specNMax=4;
    ASSERT_EQ(ModelRuntime::instance().loadModel("priority-lora", "Q8_0", 4096, options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine("priority-lora");
    CompletionRequest urgent=story("priority-lora", std::vector<LoraRequest>{{0, 1.0}});
    urgent.priority=0;
    urgent.ignore_eos=true;
    urgent.max_tokens=64;
    urgent.messages={{"user", std::string(160, ' ')+"Once upon a time, a lighthouse keeper"}};
    CompletionResponse alone;
    ASSERT_EQ(ArbiterAI::instance().completion(urgent, alone), ErrorCode::Success);
    ASSERT_GT(alone.usage.draft_tokens, 0);
    ASSERT_FALSE(alone.text.empty());
    CompletionRequest plain=urgent;
    plain.lora=std::vector<LoraRequest>{{0, 0.0}};
    CompletionResponse unadapted;
    ASSERT_EQ(ArbiterAI::instance().completion(plain, unadapted), ErrorCode::Success);
    ASSERT_NE(alone.text, unadapted.text);

    CompletionRequest background=story("priority-lora", std::vector<LoraRequest>{{0, 0.0}});
    background.priority=10;
    background.ignore_eos=true;
    background.max_tokens=1000;
    std::string notes;
    for(int i=0; i<400; ++i)
        notes+="The lamp was bright. ";
    background.messages={{"user", notes}};
    SlotServiceTrace trace(engine);
    InferenceScheduler::instance().initialize({});
    std::shared_ptr<InferenceJob> running=InferenceScheduler::instance().submit(background, false);
    ASSERT_TRUE(trace.first());
    std::future<std::pair<ErrorCode, std::string>> direct=std::async(std::launch::async, [urgent]()
    {
        std::string text;
        const ErrorCode result=ArbiterAI::instance().streamingCompletion(urgent,
            [&text](const std::string &chunk) { text+=chunk; });
        return std::make_pair(result, text);
    });
    const SlotServiceTrace::Clock::time_point deadline=SlotServiceTrace::Clock::now()+std::chrono::seconds(30);
    while(SlotEngineProgressTestAccess::queued(*engine)==0&&SlotServiceTrace::Clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const bool queued=SlotEngineProgressTestAccess::queued(*engine)==1;
    trace.release();
    if(!queued)
        engine->stop();
    EXPECT_TRUE(queued);
    const bool complete=direct.wait_for(std::chrono::seconds(60))==std::future_status::ready;
    if(!complete)
        engine->stop();
    const std::pair<ErrorCode, std::string> result=direct.get();
    EXPECT_TRUE(complete);
    EXPECT_EQ(result.first, ErrorCode::Success);
    EXPECT_EQ(result.second, alone.text);
    InferenceScheduler::instance().cancel(running->id);
    {
        std::unique_lock<std::mutex> lock(running->completionMutex);
        EXPECT_TRUE(running->completionCv.wait_for(lock, std::chrono::seconds(30),
            [&running]() { return running->complete.load(); }));
    }
    EXPECT_EQ(running->result, ErrorCode::Cancelled);
    const std::vector<SlotServiceTrace::Turn> turns=trace.turns();
    SlotServiceTrace::checkMixedProgress(turns);
    int speculativeTurns=0;
    for(const SlotServiceTrace::Turn &turn:turns)
    {
        if(!turn.mixed)
            continue;
        int useful=0;
        for(const SlotServiceTrace::Observation &slot:turn.slots)
        {
            if(slot.prefillTokens+slot.decodeTokens>0)
                ++useful;
            if(slot.decodeTokens>1)
                ++speculativeTurns;
        }
        EXPECT_EQ(useful, 1)<<"different adapters require separate compatible backend batches";
    }
    EXPECT_GT(speculativeTurns, 0);
    std::cout<<"PRIORITY_LORA yield="<<GetParam()<<" slots=2 n_batch=128 speculation=draft n_max=4"
        <<" adapters=0,1 speculative_turns="<<speculativeTurns<<" output_matches_solo=true"<<std::endl;
}

INSTANTIATE_TEST_SUITE_P(LocalPriority, LlamaPriorityLoraTest, ::testing::Values(0, 50));

class LlamaPriorityOccupiedSlotTest : public LlamaParallelSlotsTest {};

TEST_F(LlamaPriorityOccupiedSlotTest, PriorityWaitsForAnOccupiedSlotAndCancellationFreesIt)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadParallel(1), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME);
    SlotServiceTrace trace(engine, 2);
    CompletionRequest background=longRequest(1000);
    background.priority=std::numeric_limits<int32_t>::max();
    std::shared_ptr<InferenceJob> running=submitStreaming(background);
    ASSERT_TRUE(trace.first());
    CompletionRequest urgent=repeatRequest("4817");
    urgent.priority=std::numeric_limits<int32_t>::min();
    std::shared_ptr<InferenceJob> waiting=InferenceScheduler::instance().submit(urgent, false);
    const bool queued=waitFor([&engine]() { return SlotEngineProgressTestAccess::queued(*engine)==1; },
        std::chrono::seconds(30));
    EXPECT_TRUE(queued);
    EXPECT_FALSE(waiting->complete.load());
    trace.release();
    ASSERT_TRUE(trace.waitForTurn(2));
    EXPECT_EQ(SlotEngineProgressTestAccess::queued(*engine), 1u);
    EXPECT_EQ(waiting->stage.load(), InferenceStage::WaitingAccelerator);
    const std::vector<SlotServiceTrace::Turn> before=trace.turns();
    ASSERT_EQ(before.size(), 2u);
    ASSERT_EQ(before.back().slots.size(), 1u);
    EXPECT_EQ(before.back().slots.front().jobId, running->id);
    EXPECT_GT(before.back().slots.front().decodeTokens, 0);
    InferenceScheduler::instance().cancel(running->id);
    trace.release();
    EXPECT_TRUE(waitForJob(running, std::chrono::seconds(30)));
    EXPECT_EQ(running->result, ErrorCode::Cancelled);
    ASSERT_TRUE(waitForJob(waiting, std::chrono::seconds(30)));
    EXPECT_EQ(waiting->result, ErrorCode::Success);
    EXPECT_NE(waiting->resultText.find("4817"), std::string::npos);
    bool served=false;
    for(const SlotServiceTrace::Turn &turn:trace.turns())
    {
        EXPECT_FALSE(turn.mixed);
        for(const SlotServiceTrace::Observation &slot:turn.slots)
        {
            if(slot.jobId==waiting->id)
            {
                EXPECT_EQ(slot.priority, std::numeric_limits<int32_t>::min());
                served=true;
            }
        }
    }
    EXPECT_TRUE(served);
}

class LlamaCacheLookupConcurrencyTest : public LlamaParallelSlotsTest {
protected:
    CacheLookupResult lookup(const CompletionRequest &request, StepGate *first=nullptr, StepGate *second=nullptr)
    {
        std::future<CacheLookupResult> probe=std::async(std::launch::async, [request]()
        {
            CacheLookupResult result;
            EXPECT_EQ(ArbiterAI::instance().lookupCache(request, result, "test"), ErrorCode::Success);
            return result;
        });
        const std::future_status status=probe.wait_for(std::chrono::seconds(2));
        EXPECT_EQ(status, std::future_status::ready)<<"lookup waited for engine work";
        if(status!=std::future_status::ready)
        {
            if(first) first->release();
            if(second) second->release();
        }
        return probe.get();
    }

    CompletionRequest cachedRequest(const std::string &text) const
    {
        CompletionRequest result=repeatRequest(text);
        result.cache_prompt=true;
        result.max_tokens=8;
        return result;
    }
};

TEST_F(LlamaCacheLookupConcurrencyTest, BusyAndQueuedWorkRemainObservableWithoutWaitingOrReservation)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ASSERT_EQ(loadParallel(2), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME);
    const CompletionRequest request=cachedRequest("4817");
    const std::vector<int32_t> prompt(16, 100);
    CompletionRequest sampling=request;
    sampling.ignore_eos=true;
    LlamaSampler sampler(engine->model(), sampling, RuntimeOptions(), nullptr, std::nullopt);
    ASSERT_TRUE(sampler.valid());
    StepGate decoding, assigned;
    std::promise<ErrorCode> finishedA, finishedB, finishedC;
    std::future<ErrorCode> a=finishedA.get_future(), b=finishedB.get_future(), c=finishedC.get_future();
    struct Join {
        SlotEngine &engine;
        StepGate &decoding;
        StepGate &assigned;
        ~Join() { decoding.release(); assigned.release(); engine.stop(); }
    } join{*engine, decoding, assigned};
    std::shared_ptr<SlotJob> first=std::make_shared<SlotJob>();
    first->promptTokens=&prompt;
    first->sampler=&sampler;
    first->maxTokens=2;
    first->onToken=[&](int32_t) { decoding.pause(); return false; };
    first->onFinish=[&](ErrorCode code) { finishedA.set_value(code); };
    ASSERT_EQ(engine->submit(first), ErrorCode::Success);
    ASSERT_TRUE(decoding.wait());
    CacheLookupResult oneBusy=lookup(request, &decoding, &assigned);
    EXPECT_EQ(oneBusy.status, CacheLookupResult::Status::Estimated)<<oneBusy.reason;
    EXPECT_EQ(oneBusy.slotId, 1);
    EXPECT_EQ(oneBusy.estimatedReusableTokens, 0u);
    std::shared_ptr<SlotJob> second=std::make_shared<SlotJob>();
    second->promptTokens=&prompt;
    second->onStart=[&]() { assigned.pause(); };
    second->onFinish=[&](ErrorCode code) { finishedB.set_value(code); };
    ASSERT_EQ(engine->submit(second), ErrorCode::Success);
    decoding.release();
    ASSERT_TRUE(assigned.wait());
    const std::shared_ptr<const detail::CacheObservation> busy=engine->cacheObservation();
    ASSERT_EQ(busy->slots.size(), 2u);
    for(const detail::CacheSlotObservation &slot:busy->slots)
    {
        EXPECT_NE(slot.state, detail::CacheSlotObservation::State::Idle);
        EXPECT_FALSE(slot.record);
        EXPECT_TRUE(slot.checkpoints.empty());
    }
    std::shared_ptr<SlotJob> third=std::make_shared<SlotJob>();
    third->jobId=876543;
    third->promptTokens=&prompt;
    third->onFinish=[&](ErrorCode code) { finishedC.set_value(code); };
    ASSERT_EQ(engine->submit(third), ErrorCode::Success);
    ASSERT_TRUE(SlotEngineTestAccess::queued(*engine, third->jobId));
    for(int poll=0; poll<8; ++poll)
    {
        CacheLookupResult result=lookup(request, &decoding, &assigned);
        EXPECT_EQ(result.status, CacheLookupResult::Status::Indeterminate);
        EXPECT_EQ(result.reason, "all_slots_busy");
        EXPECT_FALSE(result.estimatedReusableTokens);
        EXPECT_FALSE(result.remainingPromptTokens);
        EXPECT_FALSE(result.slotId);
        EXPECT_EQ(engine->cacheObservation(), busy);
        EXPECT_TRUE(SlotEngineTestAccess::queued(*engine, third->jobId));
    }
    CompletionRequest disabled=request;
    disabled.cache_prompt=false;
    CacheLookupResult zero=lookup(disabled, &decoding, &assigned);
    EXPECT_EQ(zero.status, CacheLookupResult::Status::Estimated);
    EXPECT_EQ(zero.estimatedReusableTokens, 0u);
    EXPECT_EQ(zero.remainingPromptTokens, zero.promptTokens);
    EXPECT_FALSE(zero.slotId);
    assigned.release();
    for(std::future<ErrorCode> *done:{&a, &b, &c})
    {
        ASSERT_EQ(done->wait_for(std::chrono::seconds(30)), std::future_status::ready);
        EXPECT_EQ(done->get(), ErrorCode::Success);
    }
}

TEST_F(LlamaCacheLookupConcurrencyTest, PollingPreservesRecordsRecencyAccountingAndNextLruSelection)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ModelRuntime &runtime=ModelRuntime::instance();
    ASSERT_EQ(loadParallel(2), ErrorCode::Success);
    CompletionRequest a=cachedRequest("4817"), b=cachedRequest("9206"), miss=cachedRequest("7315");
    CompletionResponse response;
    ASSERT_EQ(ArbiterAI::instance().completion(a, response), ErrorCode::Success);
    ASSERT_EQ(ArbiterAI::instance().completion(b, response), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=runtime.getSlotEngine(NOTHINK_MODEL_NAME);
    ASSERT_TRUE(SlotEngineTestAccess::settle(*engine));
    const std::shared_ptr<const detail::CacheObservation> before=engine->cacheObservation();
    ASSERT_FALSE(before->transitioning);
    ASSERT_EQ(before->slots.size(), 2u);
    ASSERT_LT(before->slots[0].lastUsed, before->slots[1].lastUsed);
    const auto lastUsed=runtime.getModelState(NOTHINK_MODEL_NAME)->lastUsed;
    const SessionCache::Snapshot accounting=runtime.getSessionCacheSnapshot();
    CacheLookupResult expected=lookup(miss);
    ASSERT_EQ(expected.slotId, 0);
    for(int poll=0; poll<32; ++poll)
    {
        CacheLookupResult hit=lookup(a);
        EXPECT_GT(hit.estimatedReusableTokens.value_or(0), 0u);
        EXPECT_EQ(hit.slotId, 0);
        CacheLookupResult result=lookup(miss);
        EXPECT_EQ(result.slotId, expected.slotId);
        EXPECT_EQ(result.estimatedReusableTokens, expected.estimatedReusableTokens);
        EXPECT_EQ(result.incarnation, expected.incarnation);
        EXPECT_EQ(result.snapshotVersion, expected.snapshotVersion);
        EXPECT_EQ(result.capturedAtMs, expected.capturedAtMs);
        EXPECT_EQ(engine->cacheObservation(), before);
        EXPECT_EQ(runtime.getModelState(NOTHINK_MODEL_NAME)->lastUsed, lastUsed);
        EXPECT_FALSE(runtime.isInferenceActive(NOTHINK_MODEL_NAME));
    }
    const SessionCache::Snapshot after=runtime.getSessionCacheSnapshot();
    EXPECT_EQ(after.entries, accounting.entries);
    EXPECT_EQ(after.hits, accounting.hits);
    EXPECT_EQ(after.misses, accounting.misses);
    EXPECT_EQ(after.evictions, accounting.evictions);
    EXPECT_EQ(after.saveFailures, accounting.saveFailures);
    EXPECT_EQ(after.restoreFailures, accounting.restoreFailures);
    EXPECT_EQ(after.retainedBytes, accounting.retainedBytes);
    EXPECT_EQ(after.reservedBytes, accounting.reservedBytes);
    EXPECT_EQ(after.peakOwnedBytes, accounting.peakOwnedBytes);
    EXPECT_EQ(after.revision, accounting.revision);
    ASSERT_EQ(ArbiterAI::instance().completion(miss, response), ErrorCode::Success);
    ASSERT_TRUE(SlotEngineTestAccess::settle(*engine));
    const std::shared_ptr<const detail::CacheObservation> completed=engine->cacheObservation();
    EXPECT_NE(completed->slots[0].record, before->slots[0].record);
    EXPECT_EQ(completed->slots[1].record, before->slots[1].record);
    EXPECT_EQ(completed->slots[1].lastUsed, before->slots[1].lastUsed);
    EXPECT_EQ(TelemetryCollector::instance().getHistory(std::chrono::minutes(5)).back().cachedPromptTokens,
        expected.estimatedReusableTokens);
}

TEST_F(LlamaCacheLookupConcurrencyTest, HybridExclusiveAndEmbeddingPublishWholeInvalidatedObservations)
{
    if(!useModel("MTP_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"MTP_MODEL_PATH not set or file missing";
    RuntimeOptions options;
    options.ctxCheckpoints=8;
    options.specTypes=std::vector<std::string>{"mtp"};
    ASSERT_EQ(ArbiterAI::instance().loadModel(NOTHINK_MODEL_NAME, "test", 512, &options), ErrorCode::Success);
    const CompletionRequest request=cachedRequest("4817");
    CompletionResponse response;
    ASSERT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(NOTHINK_MODEL_NAME);
    ASSERT_TRUE(SlotEngineTestAccess::settle(*engine));
    const std::shared_ptr<const detail::CacheObservation> warm=engine->cacheObservation();
    ASSERT_FALSE(warm->slots[0].checkpoints.empty());
    ASSERT_GT(lookup(request).estimatedReusableTokens.value_or(0), 0u);
    StepGate exclusive;
    std::future<bool> task=std::async(std::launch::async, [&]()
    {
        return SlotEngineTestAccess::exclusive(*engine, [&]() { exclusive.pause(); });
    });
    struct Join {
        StepGate &gate;
        std::future<bool> &task;
        ~Join() { gate.release(); if(task.valid()) task.wait(); }
    } join{exclusive, task};
    ASSERT_TRUE(exclusive.wait());
    const std::shared_ptr<const detail::CacheObservation> transition=engine->cacheObservation();
    EXPECT_TRUE(transition->transitioning);
    EXPECT_EQ(transition->incarnation, warm->incarnation);
    EXPECT_GT(transition->version, warm->version);
    CacheLookupResult unknown=lookup(request, &exclusive);
    EXPECT_EQ(unknown.status, CacheLookupResult::Status::Indeterminate);
    EXPECT_EQ(unknown.reason, "engine_transition");
    EXPECT_FALSE(unknown.estimatedReusableTokens);
    EXPECT_FALSE(unknown.remainingPromptTokens);
    exclusive.release();
    ASSERT_EQ(task.wait_for(std::chrono::seconds(30)), std::future_status::ready);
    EXPECT_TRUE(task.get());
    std::vector<float> embedding;
    std::string error;
    // Generation contexts may not emit embeddings; invalidation also applies on failure.
    const ErrorCode embedded=engine->embed({100, 101}, embedding, error);
    EXPECT_TRUE(embedded==ErrorCode::Success||embedded==ErrorCode::GenerationError)<<error;
    ASSERT_TRUE(SlotEngineTestAccess::settle(*engine));
    const std::shared_ptr<const detail::CacheObservation> invalidated=engine->cacheObservation();
    EXPECT_EQ(invalidated->incarnation, warm->incarnation);
    EXPECT_GT(invalidated->version, transition->version);
    ASSERT_EQ(invalidated->slots.size(), 1u);
    EXPECT_TRUE(invalidated->slots[0].record->empty());
    EXPECT_EQ(invalidated->slots[0].promptCells, 0);
    EXPECT_TRUE(invalidated->slots[0].checkpoints.empty());
    EXPECT_FALSE(invalidated->slots[0].draftInSync);
    EXPECT_FALSE(warm->slots[0].record->empty());
    EXPECT_FALSE(warm->slots[0].checkpoints.empty());
    CacheLookupResult cold=lookup(request);
    EXPECT_EQ(cold.status, CacheLookupResult::Status::Estimated)<<cold.reason;
    EXPECT_EQ(cold.estimatedReusableTokens, 0u);
    EXPECT_EQ(cold.remainingPromptTokens, cold.promptTokens);
}

TEST_F(LlamaCacheLookupConcurrencyTest, ResidentGuardSerializesUpdatesReadyEvictionUnloadAndVariantReload)
{
    if(!useModel("NOTHINK_MODEL_PATH", NOTHINK_MODEL_NAME))
        GTEST_SKIP()<<"NOTHINK_MODEL_PATH not set or file missing";
    ModelRuntime &runtime=ModelRuntime::instance();
    ASSERT_EQ(loadParallel(1), ErrorCode::Success);
    const CompletionRequest request=cachedRequest("4817");
    ModelInfo info=*ModelManager::instance().getModelInfo(NOTHINK_MODEL_NAME);
    ModelVariant alternate=info.variants[0];
    alternate.quantization="alternate";
    info.variants.push_back(alternate);
    std::string error;
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(ModelManager::modelInfoToJson(info), error))<<error;
    std::string previous;
    for(const std::string phase:{"options", "adapters", "ready", "eviction", "unload", "variant"})
    {
        SCOPED_TRACE(phase);
        CompletionResponse response;
        ASSERT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::Success);
        const std::shared_ptr<SlotEngine> engine=runtime.getSlotEngine(NOTHINK_MODEL_NAME);
        ASSERT_TRUE(SlotEngineTestAccess::settle(*engine));
        CacheLookupResult warm=lookup(request);
        ASSERT_EQ(warm.status, CacheLookupResult::Status::Estimated);
        ASSERT_TRUE(warm.incarnation);
        if(!previous.empty()) EXPECT_NE(*warm.incarnation, previous);
        const auto before=engine->cacheObservation();
        if(phase=="ready") ASSERT_EQ(runtime.pinModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
        std::promise<void> started;
        std::future<ErrorCode> writer;
        {
            ModelRuntime::ResidentRead read=runtime.readResident(NOTHINK_MODEL_NAME);
            ASSERT_TRUE(read.acquired());
            ASSERT_NE(read.get(), nullptr);
            EXPECT_EQ(read.get()->engine, engine);
            writer=std::async(std::launch::async, [&]()
            {
                started.set_value();
                if(phase=="options")
                {
                    RuntimeOptions options;
                    options.nParallel=1;
                    options.reasoningBudget=0;
                    return runtime.loadModel(NOTHINK_MODEL_NAME, "test", 4096, options, {}, true);
                }
                if(phase=="adapters")
                {
                    std::string error;
                    return runtime.setLoraScales(NOTHINK_MODEL_NAME, {}, error);
                }
                if(phase=="eviction")
                {
                    runtime.evictIfNeeded(std::numeric_limits<int>::max()/2);
                    return ErrorCode::Success;
                }
                if(phase=="variant")
                    return runtime.loadModel(NOTHINK_MODEL_NAME, "alternate");
                return runtime.unloadModel(NOTHINK_MODEL_NAME);
            });
            ASSERT_EQ(started.get_future().wait_for(std::chrono::seconds(2)), std::future_status::ready);
            EXPECT_EQ(writer.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout)
                <<"writer bypassed resident lifetime mutex";
            EXPECT_EQ(engine->cacheObservation(), before);
            EXPECT_FALSE(before->stopped);
        }
        ASSERT_EQ(writer.wait_for(std::chrono::seconds(30)), std::future_status::ready);
        ASSERT_EQ(writer.get(), ErrorCode::Success);
        CacheLookupResult observed=lookup(request);
        if(phase=="options"||phase=="adapters")
        {
            EXPECT_EQ(observed.status, CacheLookupResult::Status::Estimated);
            EXPECT_EQ(observed.incarnation, warm.incarnation);
            EXPECT_FALSE(engine->cacheObservation()->stopped);
            if(phase=="options")
                EXPECT_EQ(runtime.getModelState(NOTHINK_MODEL_NAME)->activeOptions.reasoningBudget, 0);
            previous.clear();
        }
        else
        {
            EXPECT_EQ(observed.status, CacheLookupResult::Status::NotLoaded);
            EXPECT_EQ(observed.estimatedReusableTokens, 0u);
            EXPECT_FALSE(observed.promptTokens);
            EXPECT_TRUE(engine->cacheObservation()->stopped);
            EXPECT_FALSE(before->stopped);
            if(phase=="ready")
            {
                EXPECT_EQ(runtime.getModelState(NOTHINK_MODEL_NAME)->state, ModelState::Ready);
                ASSERT_EQ(runtime.unpinModel(NOTHINK_MODEL_NAME), ErrorCode::Success);
            }
            if(phase=="variant")
            {
                EXPECT_EQ(observed.reason, "variant_not_loaded");
                EXPECT_EQ(observed.residentVariant, "alternate");
                CacheLookupResult alternateResult;
                ASSERT_EQ(ArbiterAI::instance().lookupCache(request, alternateResult, "alternate"), ErrorCode::Success);
                EXPECT_EQ(alternateResult.status, CacheLookupResult::Status::Estimated);
                EXPECT_EQ(alternateResult.estimatedReusableTokens, 0u);
                EXPECT_NE(alternateResult.incarnation, warm.incarnation);
            }
            previous=*warm.incarnation;
            ASSERT_EQ(loadParallel(1), ErrorCode::Success);
            CacheLookupResult reloaded=lookup(request);
            EXPECT_EQ(reloaded.status, CacheLookupResult::Status::Estimated);
            EXPECT_NE(reloaded.incarnation, warm.incarnation);
            EXPECT_EQ(reloaded.estimatedReusableTokens, 0u);
        }
    }
    const std::shared_ptr<SlotEngine> engine=runtime.getSlotEngine(NOTHINK_MODEL_NAME);
    const auto live=engine->cacheObservation();
    StepGate teardown;
    std::future<bool> task=std::async(std::launch::async, [&]()
    {
        return SlotEngineTestAccess::exclusive(*engine, [&]() { teardown.pause(); });
    });
    std::future<ErrorCode> unloading;
    struct Join {
        StepGate &gate;
        std::future<bool> &task;
        std::future<ErrorCode> &unloading;
        ~Join()
        {
            gate.release();
            if(task.valid()) task.wait();
            if(unloading.valid()) unloading.wait();
        }
    } join{teardown, task, unloading};
    ASSERT_TRUE(teardown.wait());
    unloading=std::async(std::launch::async, [&]() { return runtime.unloadModel(NOTHINK_MODEL_NAME); });
    // stop publishes while unload holds the runtime mutex, before joining this gate.
    ASSERT_TRUE(eventually([&]() { return engine->cacheObservation()->stopped; }));
    CacheLookupResult stopping=lookup(request, &teardown);
    EXPECT_EQ(stopping.status, CacheLookupResult::Status::Indeterminate);
    EXPECT_EQ(stopping.reason, "runtime_transition");
    EXPECT_FALSE(stopping.estimatedReusableTokens);
    EXPECT_FALSE(live->stopped);
    teardown.release();
    ASSERT_EQ(unloading.wait_for(std::chrono::seconds(30)), std::future_status::ready);
    EXPECT_EQ(unloading.get(), ErrorCode::Success);
    ASSERT_EQ(task.wait_for(std::chrono::seconds(30)), std::future_status::ready);
    EXPECT_TRUE(task.get());
    EXPECT_EQ(lookup(request).status, CacheLookupResult::Status::NotLoaded);
}

} // namespace arbiterAI
