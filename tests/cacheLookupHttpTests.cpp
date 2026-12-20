#include "chatRequest.h"
#include "completionTestProvider.h"
#include "configTestSupport.h"
#include "routes.h"
#include "arbiterAI/modelManager.h"
#ifdef ARBITERAI_ENABLE_LLAMA
#include "arbiterAI/modelRuntime.h"
#endif

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

namespace arbiterAI
{
namespace server
{
namespace
{

nlohmann::json lookupBody(const std::string &model="lookup-http")
{
    return {{"model", model}, {"messages", {{{"role", "user"}, {"content", "hello"}}}}};
}

class CacheLookupHttpTest: public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelManager::reset();
#ifdef ARBITERAI_ENABLE_LLAMA
        ModelRuntime::reset();
#endif
        wasInitialized=ArbiterAI::instance().initialized;
        ArbiterAI::instance().initialized=true;
        ModelInfo local;
        local.model="lookup-http";
        local.provider="llama";
        local.variants.resize(2);
        local.variants[0].quantization="Q4_K_M";
        local.variants[1].quantization="Q8_0";
        ModelManager::instance().addModel(local);
        ModelInfo cloud;
        cloud.model="lookup-cloud";
        cloud.provider="openai";
        ModelManager::instance().addModel(cloud);
        ModelInfo nonChat=local;
        nonChat.model="lookup-embedding";
        nonChat.mode="embedding";
        ModelManager::instance().addModel(nonChat);

        server.new_task_queue=[]() { return new httplib::ThreadPool(2); };
        server.set_read_timeout(2, 0);
        server.set_write_timeout(2, 0);
        const OriginPolicyParseResult policy=parseOriginPolicy({{"allowed_origins", {"https://allowed.example"}}});
        ASSERT_TRUE(policy.policy)<<policy.error;
        registerRoutes(server, *policy.policy, 4096);
        port=server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        listener=std::thread([this]() { server.listen_after_bind(); exited=true; });
        const std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!server.is_running()&&!exited&&std::chrono::steady_clock::now()<deadline)
            std::this_thread::yield();
        ASSERT_TRUE(server.is_running());
        client=std::make_unique<httplib::Client>("127.0.0.1", port);
        client->set_connection_timeout(2, 0);
        client->set_read_timeout(3, 0);
        client->set_write_timeout(2, 0);
    }
    void TearDown() override
    {
        server.stop();
        if(listener.joinable())
            listener.join();
        ArbiterAI::instance().initialized=wasInitialized;
#ifdef ARBITERAI_ENABLE_LLAMA
        ModelRuntime::reset();
#endif
        ModelManager::reset();
    }
    httplib::Result post(const nlohmann::json &body)
    {
        return client->Post("/v1/cache/lookup", body.dump(), "application/json");
    }
    RequestLimitsServer server;
    int port=0;
    bool wasInitialized=false;
    std::atomic<bool> exited{false};
    std::thread listener;
    std::unique_ptr<httplib::Client> client;
};

TEST_F(CacheLookupHttpTest, UnloadedVariantAndUnsupportedProviderAreObservationsWithoutLoading)
{
    for(const std::string &model:{"lookup-http:Q8_0", "lookup-cloud", "lookup-embedding"})
    {
        SCOPED_TRACE(model);
        httplib::Result response=post(lookupBody(model));
        ASSERT_TRUE(response);
        ASSERT_EQ(response->status, 200)<<response->body;
        EXPECT_EQ(response->get_header_value("Content-Type"), "application/json");
        const nlohmann::json body=nlohmann::json::parse(response->body);
        EXPECT_EQ(body["model"], model=="lookup-http:Q8_0"?"lookup-http":model);
        EXPECT_EQ(body["requested_variant"], model=="lookup-http:Q8_0"?"Q8_0":"");
#ifdef ARBITERAI_ENABLE_LLAMA
        if(model=="lookup-http:Q8_0")
        {
            EXPECT_EQ(body["status"], "not_loaded");
            EXPECT_EQ(body["reason"], "model_not_loaded");
            EXPECT_EQ(body["estimated_reusable_tokens"], 0);
        }
        else
#endif
        {
            EXPECT_EQ(body["status"], "unsupported");
            EXPECT_TRUE(body["estimated_reusable_tokens"].is_null());
        }
        EXPECT_TRUE(body["prompt_tokens"].is_null());
        EXPECT_TRUE(body["remaining_prompt_tokens"].is_null());
        EXPECT_TRUE(body["incarnation"].is_null());
        EXPECT_TRUE(body["slot_id"].is_null());
        EXPECT_EQ(body["source"], "none");
#ifdef ARBITERAI_ENABLE_LLAMA
        EXPECT_FALSE(ModelRuntime::instance().getModelState("lookup-http"));
#endif
    }
}

TEST_F(CacheLookupHttpTest, UnsupportedModalitiesRemainObservableInsteadOfTextOnlyHits)
{
    const nlohmann::json parts=nlohmann::json::array({
        {{"type", "input_audio"}, {"input_audio", {{"data", "AA=="}, {"format", "wav"}}}},
        {{"type", "future_modality"}},
        {{"type", "image_url"}, {"image_url", {{"url", "data:image/png;base64,AQ=="}}}}
    });
    for(const nlohmann::json &part:parts)
    {
        SCOPED_TRACE(part.dump());
        nlohmann::json request=lookupBody();
        request["messages"][0]["content"]=nlohmann::json::array({{{"type", "text"}, {"text", "hello"}}, part});
        httplib::Result response=post(request);
        ASSERT_TRUE(response);
        ASSERT_EQ(response->status, 200)<<response->body;
        const nlohmann::json body=nlohmann::json::parse(response->body);
        EXPECT_EQ(body["status"], "unsupported");
        EXPECT_EQ(body["reason"], "unsupported_modality");
        EXPECT_TRUE(body["prompt_tokens"].is_null());
        EXPECT_TRUE(body["estimated_reusable_tokens"].is_null());
        EXPECT_TRUE(body["remaining_prompt_tokens"].is_null());
    }
}

TEST_F(CacheLookupHttpTest, AffinityValidationAndHeaderPrecedenceMatchCompletion)
{
    for(const char *endpoint:{"/v1/cache/lookup", "/v1/chat/completions"})
    {
        SCOPED_TRACE(endpoint);
        for(const nlohmann::json &key:nlohmann::json::array({nullptr, 7, std::string(257, 'x')}))
        {
            nlohmann::json body=lookupBody("lookup-http:Q8_0");
            body["prompt_cache_key"]=key;
            const auto response=client->Post(endpoint, body.dump(), "application/json");
            ASSERT_TRUE(response);
            EXPECT_EQ(response->status, 400)<<response->body;
            EXPECT_EQ(nlohmann::json::parse(response->body)["error"]["param"], "prompt_cache_key");
        }
        const httplib::Headers headers={{"x-session-affinity", std::string(257, 'x')}};
        const auto response=client->Post(endpoint, headers, lookupBody().dump(), "application/json");
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 400)<<response->body;
    }
    nlohmann::json body=lookupBody();
    body["prompt_cache_key"]="";
    const auto response=client->Post("/v1/cache/lookup", {{"x-session-affinity", std::string(257, 'x')}},
        body.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200)<<response->body;
    CompletionRequest request;
    RequestError error;
    body["prompt_cache_key"]="A";
    ASSERT_TRUE(parseChatRequest(body, request, error, true));
    EXPECT_EQ(request.prompt_cache_key, "A");
#ifdef ARBITERAI_ENABLE_LLAMA
    EXPECT_FALSE(ModelRuntime::instance().getModelState("lookup-http"));
#endif
}

TEST_F(CacheLookupHttpTest, ThinkingOverridesUseSharedTypedParsingBeforeLoading)
{
    for(const nlohmann::json &kwargs:nlohmann::json::array({
        nullptr, false, "false", {{"enable_thinking", nullptr}}, {{"enable_thinking", 0}}
    }))
    {
        nlohmann::json request=lookupBody("lookup-http:Q8_0");
        request["chat_template_kwargs"]=kwargs;
        for(const char *endpoint:{"/v1/cache/lookup", "/v1/chat/completions"})
        {
            SCOPED_TRACE(std::string(endpoint)+" "+kwargs.dump());
            const httplib::Result response=client->Post(endpoint, request.dump(), "application/json");
            ASSERT_TRUE(response);
            ASSERT_EQ(response->status, 400)<<response->body;
            const nlohmann::json body=nlohmann::json::parse(response->body);
            EXPECT_EQ(body["error"]["param"], kwargs.is_object()
                ?"chat_template_kwargs.enable_thinking":"chat_template_kwargs");
        }
    }
    for(bool enabled:{false, true})
    {
        nlohmann::json body=lookupBody();
        body["chat_template_kwargs"]={{"enable_thinking", enabled}};
        CompletionRequest request;
        RequestError error;
        ASSERT_TRUE(parseChatRequest(body, request, error, true))<<error.message;
        EXPECT_EQ(request.enable_thinking, enabled);
    }
#ifdef ARBITERAI_ENABLE_LLAMA
    EXPECT_FALSE(ModelRuntime::instance().getModelState("lookup-http"));
#endif
}

TEST_F(CacheLookupHttpTest, MalformedRequestsAndUnknownIdentitiesUseOpenAiErrors)
{
    for(const nlohmann::json &patch:nlohmann::json::array({
        {{"messages", nlohmann::json::array()}}, {{"messages", "hello"}}, {{"messages", {{{"content", "hi"}}}}},
        {{"model", ""}}, {{"stop", 42}}, {{"cache_prompt", "false"}}, {{"lora", {{{"id", 0}}}}},
        {{"tool_choice", 1}}, {{"tools", 1}}, {{"grammar", false}}, {{"max_tokens", -1}},
        {{"speculative.p_min", 0.5}}, {{"speculative.n_max", -1}}, {{"logit_bias", {{"bad", 1}}}},
        {{"priority", 0.5}}, {{"stream", "true"}}
    }))
    {
        SCOPED_TRACE(patch.dump());
        nlohmann::json request=lookupBody("lookup-http:Q4_K_M");
        request.update(patch);
        httplib::Result response=post(request);
        ASSERT_TRUE(response);
        ASSERT_EQ(response->status, 400)<<response->body;
        const nlohmann::json body=nlohmann::json::parse(response->body);
        EXPECT_EQ(body["error"]["type"], "invalid_request_error");
        EXPECT_FALSE(body["error"]["message"].get<std::string>().empty());
        EXPECT_FALSE(response->has_header("Transfer-Encoding"));
    }
    for(const std::string &model:{"missing-model", "lookup-http:Q2_missing"})
    {
        httplib::Result response=post(lookupBody(model));
        ASSERT_TRUE(response);
        ASSERT_EQ(response->status, 404)<<response->body;
        const nlohmann::json body=nlohmann::json::parse(response->body);
        EXPECT_EQ(body["error"]["code"], "model_not_found");
        EXPECT_EQ(body["error"]["param"], "model");
    }
    for(const std::string &request:{std::string("{"), std::string(R"({"model":"lookup-http","priority":)")+std::string(400, '9')+"}"})
    {
        httplib::Result response=client->Post("/v1/cache/lookup", request, "application/json");
        ASSERT_TRUE(response);
        ASSERT_EQ(response->status, 400)<<response->body;
        const nlohmann::json body=nlohmann::json::parse(response->body);
        EXPECT_EQ(body["error"]["code"], request=="{"?"parse_error":"invalid_request");
    }
#ifdef ARBITERAI_ENABLE_LLAMA
    EXPECT_FALSE(ModelRuntime::instance().getModelState("lookup-http"));
#endif
}

TEST_F(CacheLookupHttpTest, RegisteredLookupRetainsOriginAndRequestBodyBoundary)
{
    httplib::Result accepted=client->Post("/v1/cache/lookup", {{"Origin", "https://allowed.example"}},
        lookupBody().dump(), "application/json");
    ASSERT_TRUE(accepted);
    EXPECT_EQ(accepted->status, 200)<<accepted->body;
    EXPECT_EQ(accepted->get_header_value("Access-Control-Allow-Origin"), "https://allowed.example");
    httplib::Result denied=client->Post("/v1/cache/lookup", {{"Origin", "https://denied.example"}},
        lookupBody().dump(), "application/json");
    ASSERT_TRUE(denied);
    EXPECT_EQ(denied->status, 403);
    httplib::Result oversized=client->Post("/v1/cache/lookup", std::string(4097, ' '), "application/json");
    ASSERT_TRUE(oversized);
    EXPECT_EQ(oversized->status, 413);
}

TEST(CacheLookupResponseTest, SerializesEveryStatusAndOnlyPublicScalarMetadata)
{
    CacheLookupResult result;
    result.model="local";
    result.requestedVariant="Q4";
    for(const auto &entry:std::vector<std::pair<CacheLookupResult::Status, std::string>>{
        {CacheLookupResult::Status::Estimated, "estimated"}, {CacheLookupResult::Status::NotLoaded, "not_loaded"},
        {CacheLookupResult::Status::Unsupported, "unsupported"}, {CacheLookupResult::Status::Indeterminate, "indeterminate"}})
    {
        result.status=entry.first;
        const nlohmann::json body=cacheLookupResultJson(result);
        EXPECT_EQ(body["status"], entry.second);
        EXPECT_TRUE(body["estimated_reusable_tokens"].is_null());
        EXPECT_TRUE(body["remaining_prompt_tokens"].is_null());
        EXPECT_EQ(body.size(), 14u);
    }
    result.status=CacheLookupResult::Status::Estimated;
    result.residentVariant="Q4";
    result.reason="cache_hit";
    result.incarnation="engine-distinct-id";
    result.snapshotVersion=9;
    result.hostRevision=5;
    result.capturedAtMs=123456789;
    result.promptTokens=11;
    result.estimatedReusableTokens=10;
    result.remainingPromptTokens=1;
    result.source=CacheLookupResult::Source::Host;
    result.slotId=0;
    nlohmann::json body=cacheLookupResultJson(result);
    EXPECT_EQ(body, (nlohmann::json{{"model", "local"}, {"requested_variant", "Q4"}, {"resident_variant", "Q4"},
        {"status", "estimated"}, {"reason", "cache_hit"}, {"incarnation", "engine-distinct-id"},
        {"snapshot_version", 9}, {"host_revision", 5}, {"captured_at_ms", 123456789}, {"prompt_tokens", 11},
        {"estimated_reusable_tokens", 10}, {"remaining_prompt_tokens", 1}, {"source", "host"}, {"slot_id", 0}}));
    result.source=CacheLookupResult::Source::Resident;
    result.estimatedReusableTokens=0;
    EXPECT_EQ(cacheLookupResultJson(result)["source"], "resident");
    EXPECT_EQ(cacheLookupResultJson(result)["estimated_reusable_tokens"], 0);
}

TEST(CacheLookupParsingTest, SharedPromptAndCompatibilityFieldsReachCompletion)
{
    ModelManager::reset();
    ModelInfo model;
    model.model="lookup-parser";
    model.provider="mock";
    ModelManager::instance().addModel(model);
    ArbiterAI &ai=ArbiterAI::instance();
    struct Restore {
        ArbiterAI &ai;
        bool initialized;
        std::map<std::string, std::unique_ptr<BaseProvider>> providers;
        ~Restore() { ai.providers=std::move(providers); ai.initialized=initialized; ModelManager::reset(); }
    } restore{ai, ai.initialized, std::move(ai.providers)};
    ai.initialized=true;
    auto provider=std::make_unique<test::CompletionTestProvider>();
    test::CompletionTestProvider *observed=provider.get();
    ai.providers["mock"]=std::move(provider);
    nlohmann::json request=lookupBody(model.model);
    request.update({{"tools", {{{"type", "function"}, {"function", {{"name", "weather"}, {"description", "forecast"},
        {"parameters", {{"type", "object"}}}}}}}}, {"lora", {{{"id", 2}, {"scale", 0.25}}}},
        {"cache_prompt", false}, {"grammar", "root ::= \"x\""}, {"response_format", {{"type", "json_object"}}},
        {"json_schema", {{"type", "object"}}}, {"speculative.n_max", 3}, {"speculative.n_min", 1},
        {"temperature", 0.25}, {"top_p", 0.9}, {"seed", 7}, {"presence_penalty", 0.1}, {"frequency_penalty", 0.2},
        {"max_completion_tokens", 9}, {"priority", -2}, {"top_k", 12}, {"logit_bias", {{"42", 1.5}}}});
    request["messages"]=nlohmann::json::array({
        {{"role", "assistant"}, {"content", nullptr}, {"tool_calls", {{{"id", "call1"},
            {"function", {{"name", "weather"}, {"arguments", "{\"city\":\"Paris\"}"}}}}}}},
        {{"role", "tool"}, {"name", "weather"}, {"tool_call_id", "call1"}, {"content", "sunny"}}
    });
    for(const nlohmann::json &choice:nlohmann::json::array({"auto", {{"type", "function"}, {"function", {{"name", "weather"}}}}}))
    {
        for(const nlohmann::json &stop:nlohmann::json::array({"END", nlohmann::json::array({"END", "STOP"})}))
        {
            request["tool_choice"]=choice;
            request["stop"]=stop;
            CompletionRequest parsed;
            RequestError error;
            ASSERT_TRUE(parseChatRequest(request, parsed, error, true))<<error.message;
            httplib::Request http;
            http.body=request.dump();
            httplib::Response response;
            response.status=200;
            handleChatCompletions(http, response);
            ASSERT_EQ(response.status, 200)<<response.body;
            const CompletionRequest &actual=observed->lastRequest;
            EXPECT_EQ(actual.tool_choice, parsed.tool_choice);
            EXPECT_EQ(actual.tool_choice, choice.is_string()?choice.get<std::string>():choice.dump());
            ASSERT_TRUE(actual.tools);
            ASSERT_EQ(actual.tools->size(), 1u);
            EXPECT_EQ(actual.tools->at(0).name, "weather");
            EXPECT_EQ(actual.tools->at(0).description, "forecast");
            EXPECT_EQ(actual.tools->at(0).parametersSchema, request["tools"][0]["function"]["parameters"]);
            EXPECT_EQ(actual.stop, parsed.stop);
            EXPECT_EQ(actual.stop->size(), stop.is_string()?1u:2u);
            ASSERT_TRUE(actual.lora);
            EXPECT_EQ(actual.lora->at(0).id, 2);
            EXPECT_DOUBLE_EQ(actual.lora->at(0).scale, 0.25);
            EXPECT_EQ(actual.cache_prompt, false);
            EXPECT_EQ(actual.grammar, request["grammar"].get<std::string>());
            EXPECT_EQ(actual.response_format, request["response_format"]);
            EXPECT_EQ(actual.json_schema, request["json_schema"]);
            EXPECT_EQ(actual.speculative_n_max, 3);
            EXPECT_EQ(actual.speculative_n_min, 1);
            EXPECT_EQ(actual.max_tokens, 9);
            EXPECT_EQ(actual.priority, -2);
            EXPECT_EQ(actual.top_k, 12);
            EXPECT_EQ(actual.seed, 7);
            EXPECT_EQ(actual.temperature, 0.25);
            EXPECT_EQ(actual.top_p, 0.9);
            EXPECT_EQ(actual.presence_penalty, 0.1);
            EXPECT_EQ(actual.frequency_penalty, 0.2);
            EXPECT_EQ(actual.logit_bias->at("42"), 1.5);
            ASSERT_EQ(actual.messages.size(), 2u);
            EXPECT_EQ(actual.messages[0].toolCalls->at(0).arguments["city"], "Paris");
            EXPECT_EQ(actual.messages[1].toolCallId, "call1");
            EXPECT_EQ(actual.messages[1].name, "weather");
        }
    }
    EXPECT_EQ(observed->completionCalls, 4);
    CompletionRequest defaults;
    RequestError error;
    ASSERT_TRUE(parseChatRequest(lookupBody(model.model), defaults, error, true));
    EXPECT_FALSE(defaults.cache_prompt);
    EXPECT_FALSE(defaults.lora);
    EXPECT_FALSE(defaults.tools);
    EXPECT_FALSE(defaults.speculative_n_max);
}

} // namespace
} // namespace server
} // namespace arbiterAI
