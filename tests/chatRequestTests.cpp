#include "chatRequest.h"
#include "imageHeaderFixtures.h"
#include "priorityTestSupport.h"
#include "completionTestProvider.h"
#include "routes.h"
#ifdef ARBITERAI_ENABLE_LLAMA
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/modelRuntime.h"
#endif

#include "arbiterAI/base64.h"
#include "arbiterAI/modelManager.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace arbiterAI
{
namespace server
{

namespace
{

const char *kTinyPngBase64=
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==";

nlohmann::json imageRequestMessages(const std::string &url)
{
    return nlohmann::json::array({
        {{"role", "user"}, {"content", nlohmann::json::array({
            {{"type", "text"}, {"text", "What is this?"}},
            {{"type", "image_url"}, {"image_url", {{"url", url}}}}
        })}}
    });
}

class ChatRequestTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelManager::reset();

        ModelInfo textModel;
        textModel.model="text-model";
        textModel.provider="mock";
        ModelManager::instance().addModel(textModel);

        ModelInfo visionModel;
        visionModel.model="vision-model";
        visionModel.provider="mock";
        visionModel.inputModalities={"text", "image"};
        ModelManager::instance().addModel(visionModel);
    }

    void TearDown() override
    {
        ModelManager::reset();
    }
};

} // namespace

class ChatAffinityHttpTest : public ChatRequestTest {
protected:
    void SetUp() override
    {
        ChatRequestTest::SetUp();
        ArbiterAI &ai=ArbiterAI::instance();
        m_initialized=ai.initialized;
        m_providers=std::move(ai.providers);
        ai.providers.clear();
        ai.initialized=true;
        std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
        m_provider=owned.get();
        ai.providers["mock"]=std::move(owned);
#ifdef ARBITERAI_ENABLE_LLAMA
        ModelRuntime::reset();
        InferenceScheduler::instance().initialize({});
        ModelInfo local;
        local.model="affinity-local";
        local.provider="llama";
        ModelManager::instance().addModel(local);
#endif
        m_server.new_task_queue=[]() { return new httplib::ThreadPool(2); };
        registerRoutes(m_server);
        m_port=m_server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(m_port, 0);
        m_listener=std::thread([this]() { m_server.listen_after_bind(); });
        m_server.wait_until_ready();
    }

    void TearDown() override
    {
        m_server.stop();
        if(m_listener.joinable())
            m_listener.join();
#ifdef ARBITERAI_ENABLE_LLAMA
        InferenceScheduler::instance().shutdown();
        ModelRuntime::reset();
#endif
        ArbiterAI &ai=ArbiterAI::instance();
        ai.providers=std::move(m_providers);
        ai.initialized=m_initialized;
        ChatRequestTest::TearDown();
    }

    RequestLimitsServer m_server;
    std::thread m_listener;
    int m_port=0;
    bool m_initialized=false;
    std::map<std::string, std::unique_ptr<BaseProvider>> m_providers;
    test::CompletionTestProvider *m_provider=nullptr;
};

TEST_F(ChatAffinityHttpTest, PromptCacheKeyPrecedenceReachesProviderInBothModes)
{
    struct Case {
        std::optional<std::string> body;
        std::optional<std::string> header;
        std::optional<std::string> expected;
    };
    const std::string limit(256, 'x');
    std::string utf8Limit;
    for(int i=0; i<128; ++i)
        utf8Limit+="é";
    const std::vector<Case> cases={
        {{}, {}, {}}, {{}, "", ""}, {{}, "Task/A aB", "Task/A aB"},
        {{}, "task/a ab", "task/a ab"}, {{}, limit, limit},
        {"", "ignored", ""}, {"", std::string(257, 'x'), ""},
        {"Body/A aB", "fallback", "Body/A aB"},
        {"Body/A aB", std::string(257, 'x'), "Body/A aB"},
        {limit, {}, limit}, {utf8Limit, {}, utf8Limit},
        {std::string("A\0b", 3), {}, std::string("A\0b", 3)},
        {" aB/ \t", {}, " aB/ \t"}
    };
    httplib::Client client("127.0.0.1", m_port);
    client.set_read_timeout(3);
    for(bool streaming:{false, true})
    {
        for(size_t i=0; i<cases.size(); ++i)
        {
            SCOPED_TRACE(std::to_string(i)+"/stream="+std::to_string(streaming));
            const Case &item=cases[i];
            nlohmann::json body={{"model", "text-model"}, {"messages", {{{"role", "user"},
                {"content", "Hello"}}}}, {"stream", streaming}};
            if(item.body)
                body["prompt_cache_key"]=*item.body;
            httplib::Headers headers;
            if(item.header)
                headers.emplace(i%2?"X-Session-Affinity":"x-SeSsIoN-aFfInItY", *item.header);
            httplib::Result response=client.Post("/v1/chat/completions", headers, body.dump(), "application/json");
            ASSERT_TRUE(response);
            ASSERT_EQ(response->status, 200)<<response->body;
            EXPECT_EQ(m_provider->lastRequest.prompt_cache_key, item.expected);
            if(streaming)
                EXPECT_NE(response->body.find("data: [DONE]"), std::string::npos);
            else
                EXPECT_EQ(nlohmann::json::parse(response->body)["choices"][0]["message"]["content"], "reply");
        }
    }
    EXPECT_EQ(m_provider->completionCalls, cases.size());
    EXPECT_EQ(m_provider->streamCalls, cases.size());
}

#ifdef ARBITERAI_ENABLE_LLAMA
TEST_F(ChatAffinityHttpTest, InvalidPromptCacheKeyRefusesBeforeVariantLoadQueueOrSse)
{
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    CompletionRequest sentinel;
    sentinel.model="unregistered-affinity-sentinel";
    std::shared_ptr<InferenceJob> before=scheduler.submit(sentinel, false);
    struct Case {
        nlohmann::json field;
        bool hasBody;
        std::optional<std::string> header;
    };
    std::string utf8Over;
    for(int i=0; i<129; ++i)
        utf8Over+="é";
    const std::vector<Case> cases={
        {nullptr, true, "valid-header"}, {true, true, {}}, {42, true, {}},
        {1.5, true, {}}, {nlohmann::json::array(), true, {}},
        {nlohmann::json::object(), true, {}}, {std::string(257, 'x'), true, "short"},
        {utf8Over, true, {}}, {nullptr, false, std::string(257, 'x')}
    };
    httplib::Client client("127.0.0.1", m_port);
    client.set_read_timeout(3);
    for(bool streaming:{false, true})
    {
        for(const std::string &model:{"text-model:Q8_0", "affinity-local"})
        {
            for(size_t i=0; i<cases.size(); ++i)
            {
                SCOPED_TRACE(model+"/case="+std::to_string(i)+"/stream="+std::to_string(streaming));
                const Case &item=cases[i];
                nlohmann::json body={{"model", model}, {"messages", {{{"role", "user"},
                    {"content", "Hello"}}}}, {"stream", streaming}};
                if(item.hasBody)
                    body["prompt_cache_key"]=item.field;
                httplib::Headers headers;
                if(item.header)
                    headers.emplace("X-sEsSiOn-AfFiNiTy", *item.header);
                httplib::Result response=client.Post("/v1/chat/completions", headers, body.dump(), "application/json");
                ASSERT_TRUE(response);
                EXPECT_EQ(response->status, 400)<<response->body;
                EXPECT_EQ(response->get_header_value("Content-Type"), "application/json");
                EXPECT_FALSE(response->has_header("Transfer-Encoding"));
                const nlohmann::json error=nlohmann::json::parse(response->body, nullptr, false);
                ASSERT_TRUE(error.is_object())<<response->body;
                EXPECT_TRUE(error.contains("error"))<<response->body;
                if(error.contains("error"))
                {
                    EXPECT_EQ(error["error"]["type"], "invalid_request_error");
                    EXPECT_EQ(error["error"]["code"], "invalid_request");
                    EXPECT_EQ(error["error"]["param"], "prompt_cache_key");
                    EXPECT_NE(error["error"]["message"].get<std::string>().find(
                        i>=6?"256 bytes":"string"), std::string::npos);
                }
                EXPECT_FALSE(ModelRuntime::instance().getModelState("text-model").has_value());
                EXPECT_FALSE(ModelRuntime::instance().getModelState("affinity-local").has_value());
            }
        }
    }
    std::shared_ptr<InferenceJob> after=scheduler.submit(sentinel, false);
    EXPECT_EQ(after->id, before->id+1);
    EXPECT_EQ(m_provider->completionCalls, 0);
    EXPECT_EQ(m_provider->streamCalls, 0);
    httplib::Result health=client.Get("/health");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);
}
#endif

TEST_F(ChatRequestTest, CheckpointHintsReachProviderInBothModes)
{
    ArbiterAI &ai=ArbiterAI::instance();
    struct Restore {
        ArbiterAI &ai;
        bool initialized;
        std::map<std::string, std::unique_ptr<BaseProvider>> providers;
        ~Restore()
        {
            ai.providers=std::move(providers);
            ai.initialized=initialized;
        }
    } restore{ai, ai.initialized, std::move(ai.providers)};
    ai.providers.clear();
    ai.initialized=true;
    std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
    test::CompletionTestProvider *provider=owned.get();
    ai.providers["mock"]=std::move(owned);
    for(bool streaming:{false, true})
    {
        httplib::Request http;
        http.body=nlohmann::json{{"model", "text-model"}, {"stream", streaming}, {"messages", {
            {{"role", "system"}, {"content", "instructions"}, {"cache_checkpoint", false}},
            {{"role", "user"}, {"content", "guidelines"}, {"cache_checkpoint", true}},
            {{"role", "user"}, {"content", "task"}, {"cache_checkpoint", true}}
        }}}.dump();
        httplib::Response response;
        response.status=200;
        handleChatCompletions(http, response);
        ASSERT_EQ(response.status, 200)<<response.body;
        if(streaming)
        {
            ASSERT_TRUE(response.content_provider_);
            httplib::DataSink sink;
            sink.write=[](const char *, size_t) { return true; };
            sink.done=[]() {};
            ASSERT_TRUE(response.content_provider_(0, 0, sink));
        }
        ASSERT_EQ(provider->lastRequest.messages.size(), 3u);
        EXPECT_FALSE(provider->lastRequest.messages[0].cacheCheckpoint);
        EXPECT_TRUE(provider->lastRequest.messages[1].cacheCheckpoint);
        EXPECT_TRUE(provider->lastRequest.messages[2].cacheCheckpoint);
        EXPECT_EQ(provider->lastRequest.messages[1].content, "guidelines");
    }
    EXPECT_EQ(provider->completionCalls, 1);
    EXPECT_EQ(provider->streamCalls, 1);
}

TEST_F(ChatRequestTest, InvalidCheckpointMetadataRefusesBeforeVariantLoadingOrSse)
{
    std::vector<nlohmann::json> cases;
    for(const nlohmann::json &invalid:{nlohmann::json(nullptr), nlohmann::json(1),
        nlohmann::json("true"), nlohmann::json::array(), nlohmann::json::object()})
    {
        cases.push_back(nlohmann::json::array({
            {{"role", "user"}, {"content", "task"}, {"cache_checkpoint", invalid}}}));
    }
    nlohmann::json excess=nlohmann::json::array();
    for(size_t i=0; i<kMaxMessageCheckpoints+1; ++i)
        excess.push_back({{"role", "user"}, {"content", "guidelines"}, {"cache_checkpoint", true}});
    cases.push_back(excess);
    for(bool streaming:{false, true})
    {
        for(const nlohmann::json &messages:cases)
        {
            SCOPED_TRACE(messages.dump());
            httplib::Request http;
            http.body=nlohmann::json{{"model", "text-model:unavailable"},
                {"stream", streaming}, {"messages", messages}}.dump();
            httplib::Response response;
            response.status=200;
            handleChatCompletions(http, response);
            ASSERT_EQ(response.status, 400)<<response.body;
            ASSERT_FALSE(response.content_provider_);
            const nlohmann::json error=nlohmann::json::parse(response.body)["error"];
            const std::string field=messages.size()>1?"messages[16].cache_checkpoint":"messages[0].cache_checkpoint";
            EXPECT_EQ(error["param"], field);
            EXPECT_EQ(error["code"], "invalid_cache_checkpoint");
            EXPECT_NE(error["message"].get<std::string>().find(field), std::string::npos);
        }
    }
}

TEST_F(ChatRequestTest, ValidPriorityReachesProviderInBothModes)
{
    ArbiterAI &ai=ArbiterAI::instance();
    struct Restore {
        ArbiterAI &ai;
        bool initialized;
        std::map<std::string, std::unique_ptr<BaseProvider>> providers;
        ~Restore()
        {
            ai.providers=std::move(providers);
            ai.initialized=initialized;
        }
    } restore{ai, ai.initialized, std::move(ai.providers)};
    ai.providers.clear();
    ai.initialized=true;
    std::unique_ptr<test::CompletionTestProvider> owned=std::make_unique<test::CompletionTestProvider>();
    test::CompletionTestProvider *provider=owned.get();
    ai.providers["mock"]=std::move(owned);
    for(bool streaming:{false, true})
    {
        for(std::optional<int32_t> priority:{std::optional<int32_t>{}, {0}, {-10}, {10}, {INT32_MIN}, {INT32_MAX}})
        {
            SCOPED_TRACE(std::to_string(streaming)+"/"+(priority?std::to_string(*priority):"absent"));
            nlohmann::json body={{"model", "text-model"}, {"messages", {{{"role", "user"},
                {"content", "Hello"}}}}, {"stream", streaming}};
            if(priority)
                body["priority"]=*priority;
            httplib::Request http;
            http.body=body.dump();
            httplib::Response response;
            response.status=200;
            handleChatCompletions(http, response);
            ASSERT_EQ(response.status, 200)<<response.body;
            if(streaming)
            {
                ASSERT_TRUE(response.content_provider_);
                std::string wire;
                httplib::DataSink sink;
                sink.write=[&wire](const char *data, size_t length)
                {
                    wire.append(data, length);
                    return true;
                };
                sink.done=[]() {};
                ASSERT_TRUE(response.content_provider_(0, 0, sink));
                EXPECT_NE(wire.find("reply"), std::string::npos);
            }
            else
                EXPECT_EQ(nlohmann::json::parse(response.body)["choices"][0]["message"]["content"], "reply");
            EXPECT_EQ(provider->lastRequest.priority, priority);
        }
    }
    EXPECT_EQ(provider->completionCalls, 6);
    EXPECT_EQ(provider->streamCalls, 6);
}

#ifdef ARBITERAI_ENABLE_LLAMA
TEST_F(ChatRequestTest, OverflowingPriorityRefusesBeforeVariantLoadQueueOrSse)
{
    ModelRuntime::reset();
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    scheduler.initialize({});
    httplib::Server server;
    server.new_task_queue=[]() { return new httplib::ThreadPool(2); };
    server.set_read_timeout(2, 0);
    server.set_write_timeout(2, 0);
    server.Post("/v1/chat/completions", handleChatCompletions);
    const int port=server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    std::atomic<bool> exited{false};
    std::thread listener([&]()
    {
        server.listen_after_bind();
        exited=true;
    });
    struct Restore {
        httplib::Server &server;
        std::thread &listener;
        std::atomic<bool> &exited;
        ~Restore()
        {
            while(!server.is_running() && !exited)
                std::this_thread::yield();
            server.stop();
            listener.join();
            InferenceScheduler::instance().shutdown();
            ModelRuntime::reset();
        }
    } restore{server, listener, exited};
    const std::chrono::steady_clock::time_point deadline=
        std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(!server.is_running() && !exited && std::chrono::steady_clock::now()<deadline)
        std::this_thread::yield();
    ASSERT_TRUE(server.is_running());
    httplib::Client client("127.0.0.1", port);
    client.set_connection_timeout(2, 0);
    client.set_read_timeout(3, 0);
    client.set_write_timeout(2, 0);
    CompletionRequest sentinel;
    sentinel.model="unregistered-priority-sentinel";
    std::shared_ptr<InferenceJob> before=scheduler.submit(sentinel, false);
    for(bool streaming:{false, true})
    {
        for(const std::string &literal:{std::string(400, '9'), "-"+std::string(400, '9'), std::string("1e400")})
        {
            for(const std::string &key:{std::string("priority"), std::string(R"(prior\u0069ty)")})
            {
                SCOPED_TRACE(key+"/"+literal+"/stream="+std::to_string(streaming));
                const std::string body=std::string(R"({"model":"text-model:Q8_0","stream":)")+
                    (streaming?"true":"false")+R"(,"messages":[{"role":"user","content":"Hello"}],")"+
                    key+"\":"+literal+"}";
                httplib::Result response=client.Post("/v1/chat/completions", body, "application/json");
                ASSERT_TRUE(response);
                EXPECT_EQ(response->status, 400)<<response->body;
                EXPECT_EQ(response->get_header_value("Content-Type"), "application/json");
                EXPECT_FALSE(response->has_header("Transfer-Encoding"));
                nlohmann::json error=nlohmann::json::parse(response->body, nullptr, false);
                EXPECT_TRUE(error.is_object())<<response->body;
                if(error.is_object())
                {
                    EXPECT_EQ(error["error"]["type"], "invalid_request_error");
                    EXPECT_EQ(error["error"]["code"], "invalid_request");
                    EXPECT_EQ(error["error"]["param"], "priority");
                    EXPECT_NE(error["error"]["message"].get<std::string>().find("priority"), std::string::npos);
                }
                EXPECT_FALSE(ModelRuntime::instance().getModelState("text-model").has_value());
            }
        }
        // An overflow in another field must not inherit an earlier priority key.
        const std::string body=std::string(R"({"model":"text-model:Q8_0","priority":0,"stream":)")+
            (streaming?"true":"false")+R"(,"metadata":{"priority":0,"number":)"+std::string(400, '9')+"}}";
        httplib::Result response=client.Post("/v1/chat/completions", body, "application/json");
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 400);
        nlohmann::json error=nlohmann::json::parse(response->body, nullptr, false);
        EXPECT_TRUE(error.is_object())<<response->body;
        if(error.is_object())
        {
            EXPECT_TRUE(error["error"]["param"].is_null());
            EXPECT_EQ(error["error"]["code"], "parse_error");
        }
        EXPECT_FALSE(ModelRuntime::instance().getModelState("text-model").has_value());
    }
    std::shared_ptr<InferenceJob> after=scheduler.submit(sentinel, false);
    EXPECT_EQ(after->id, before->id+1);
}

TEST_F(ChatRequestTest, InvalidPriorityRefusesBeforeVariantLoadQueueOrSse)
{
    ModelRuntime::reset();
    ModelInfo local;
    local.model="priority-local";
    local.provider="llama";
    ModelManager::instance().addModel(local);
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    scheduler.initialize({});
    struct Restore {
        ~Restore()
        {
            InferenceScheduler::instance().shutdown();
            ModelRuntime::reset();
        }
    } restore;
    CompletionRequest sentinel;
    sentinel.model="unregistered-priority-sentinel";
    std::shared_ptr<InferenceJob> before=scheduler.submit(sentinel, false);
    for(bool streaming:{false, true})
    {
        for(const nlohmann::json &priority:tests::invalidPriorities())
        {
            for(const std::string &model:{"text-model:Q8_0", "priority-local"})
            {
                SCOPED_TRACE(model+"/"+priority.dump()+"/stream="+std::to_string(streaming));
                httplib::Request http;
                // Mock variant loads are observable; the local model has no files to infer with.
                http.body=nlohmann::json{{"model", model}, {"messages", {{{"role", "user"},
                    {"content", "Hello"}}}}, {"priority", priority}, {"stream", streaming}}.dump();
                httplib::Response response;
                handleChatCompletions(http, response);
                EXPECT_EQ(response.status, 400)<<response.body;
                EXPECT_EQ(response.get_header_value("Content-Type"), "application/json");
                EXPECT_FALSE(response.content_provider_);
                EXPECT_FALSE(response.is_chunked_content_provider_);
                nlohmann::json body=nlohmann::json::parse(response.body, nullptr, false);
                EXPECT_TRUE(body.is_object())<<response.body;
                if(body.is_object())
                {
                    EXPECT_EQ(body["error"]["type"], "invalid_request_error");
                    EXPECT_EQ(body["error"]["code"], "invalid_request");
                    EXPECT_EQ(body["error"]["param"], "priority");
                    EXPECT_NE(body["error"]["message"].get<std::string>().find("priority"), std::string::npos);
                }
                EXPECT_FALSE(ModelRuntime::instance().getModelState("text-model").has_value());
                EXPECT_FALSE(ModelRuntime::instance().getModelState(local.model).has_value());
            }
        }
    }
    std::shared_ptr<InferenceJob> after=scheduler.submit(sentinel, false);
    EXPECT_EQ(after->id, before->id+1);
}
#endif

TEST_F(ChatRequestTest, AcceptsDataUriImageForVisionModel)
{
    std::vector<Message> messages;
    RequestError error;
    ASSERT_TRUE(parseChatMessages(imageRequestMessages(std::string("data:image/png;base64,")+kTinyPngBase64),
        messages, error))<<error.message;

    ASSERT_EQ(messages.size(), 1u);
    EXPECT_EQ(messages[0].content, "What is this?");
    ASSERT_EQ(messages[0].parts.size(), 2u);
    EXPECT_EQ(messages[0].parts[1].type, "image");
    EXPECT_EQ(messages[0].parts[1].mimeType, "image/png");

    EXPECT_TRUE(checkImageInput(messages, "vision-model", error))<<error.message;
}

TEST_F(ChatRequestTest, TextOnlyContentArrayHasNoParts)
{
    nlohmann::json messagesJson=nlohmann::json::array({
        {{"role", "user"}, {"content", nlohmann::json::array({{{"type", "text"}, {"text", "hi"}}})}}
    });

    std::vector<Message> messages;
    RequestError error;
    ASSERT_TRUE(parseChatMessages(messagesJson, messages, error))<<error.message;
    EXPECT_EQ(messages[0].content, "hi");
    EXPECT_TRUE(messages[0].parts.empty());
    EXPECT_TRUE(checkImageInput(messages, "text-model", error));
}

TEST_F(ChatRequestTest, RefusesRemoteImageUrl)
{
    std::vector<Message> messages;
    RequestError error;
    EXPECT_FALSE(parseChatMessages(imageRequestMessages("https://example.com/cat.png"), messages, error));
    EXPECT_EQ(error.code, "invalid_content");
    EXPECT_NE(error.message.find("remote image URLs are not fetched"), std::string::npos)<<error.message;
}

TEST_F(ChatRequestTest, RefusesImageForTextOnlyModel)
{
    std::vector<Message> messages;
    RequestError error;
    ASSERT_TRUE(parseChatMessages(imageRequestMessages(std::string("data:image/png;base64,")+kTinyPngBase64),
        messages, error))<<error.message;

    EXPECT_FALSE(checkImageInput(messages, "text-model", error));
    EXPECT_EQ(error.code, "unsupported_content");
    EXPECT_NE(error.message.find("does not accept image input"), std::string::npos)<<error.message;

    EXPECT_FALSE(checkImageInput(messages, "unknown-model", error));
    EXPECT_EQ(error.code, "unsupported_content");
}

TEST_F(ChatRequestTest, RefusesOversizedImage)
{
    std::vector<uint8_t> atLimit(kMaxImagePartBytes, 0x42);
    std::vector<Message> messages;
    RequestError error;
    EXPECT_TRUE(parseChatMessages(imageRequestMessages("data:image/png;base64,"+base64Encode(atLimit)),
        messages, error))<<error.message;

    std::vector<uint8_t> overLimit(kMaxImagePartBytes+1, 0x42);
    messages.clear();
    EXPECT_FALSE(parseChatMessages(imageRequestMessages("data:image/png;base64,"+base64Encode(overLimit)),
        messages, error));
    EXPECT_EQ(error.code, "invalid_content");
    EXPECT_NE(error.message.find("maximum accepted size"), std::string::npos)<<error.message;
}

// These fixtures go only through parsing and the header validator, never inference.
#ifdef ARBITERAI_ENABLE_LLAMA
TEST_F(ChatRequestTest, RefusesSideLimitWithCommonDiagnostic)
{
    std::vector<Message> original={imageFixtures::message({imageFixtures::png(8193, 1)})};
    std::vector<Message> parsed;
    RequestError error;
    ASSERT_TRUE(parseChatMessages(nlohmann::json(original), parsed, error));
    std::string detail;
    ASSERT_FALSE(checkImageParts(original, detail));
    for(const char *model:{"vision-model", "text-model"})
    {
        EXPECT_FALSE(checkImageInput(parsed, model, error));
        EXPECT_EQ(error.code, "invalid_content");
        EXPECT_EQ(error.param, "messages");
        EXPECT_EQ(error.message, detail);
        EXPECT_EQ(error.message, "Image #1 dimensions 8193×1 exceed the 8192 pixel limit per side");
    }
}

TEST_F(ChatRequestTest, RefusesAggregateLimitAcrossParsedMessages)
{
    std::vector<Message> original={imageFixtures::message({imageFixtures::png(8192, 8192)}),
        imageFixtures::message({imageFixtures::jpeg(1, 1)})};
    std::vector<Message> parsed;
    RequestError error;
    ASSERT_TRUE(parseChatMessages(nlohmann::json(original), parsed, error));
    std::string detail;
    ASSERT_FALSE(checkImageParts(original, detail));
    EXPECT_FALSE(checkImageInput(parsed, "vision-model", error));
    EXPECT_EQ(error.code, "invalid_content");
    EXPECT_EQ(error.param, "messages");
    EXPECT_EQ(error.message, detail);
    EXPECT_EQ(error.message, "Image #2 exceeds the request total of 67108864 declared image pixels");
}

TEST_F(ChatRequestTest, RefusesCountLimitAcrossParsedMessages)
{
    std::vector<Message> original(33, imageFixtures::message({imageFixtures::png(1, 1)}));
    std::vector<Message> parsed;
    RequestError error;
    ASSERT_TRUE(parseChatMessages(nlohmann::json(original), parsed, error));
    std::string detail;
    ASSERT_FALSE(checkImageParts(original, detail));
    EXPECT_FALSE(checkImageInput(parsed, "vision-model", error));
    EXPECT_EQ(error.code, "invalid_content");
    EXPECT_EQ(error.param, "messages");
    EXPECT_EQ(error.message, detail);
    EXPECT_EQ(error.message, "Image #33 exceeds the request limit of 32 images");
}

TEST_F(ChatRequestTest, RefusesUnsupportedBytesWithCommonDiagnostic)
{
    for(const std::vector<uint8_t> &bytes:std::vector<std::vector<uint8_t>>{
        {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E'},
        {'G', 'I', 'F', '8', '9', 'a'}, {'B', 'M'}, {0, 1, 2}})
    {
        std::vector<Message> parsed;
        RequestError error;
        ASSERT_TRUE(parseChatMessages(imageRequestMessages("data:image/png;base64,"+base64Encode(bytes)),
            parsed, error));
        std::string detail;
        ASSERT_FALSE(checkImageParts(parsed, detail));
        EXPECT_FALSE(checkImageInput(parsed, "vision-model", error));
        EXPECT_EQ(error.code, "invalid_content");
        EXPECT_EQ(error.param, "messages");
        EXPECT_EQ(error.message, detail);
        EXPECT_EQ(error.message, "Image #1 has unsupported format: only PNG or JPEG image bytes are allowed");
    }
}
#endif

TEST(ChatRequestLora, ParseLoraListReadsIdsAndScales)
{
    std::vector<LoraRequest> lora;
    std::string error;
    ASSERT_TRUE(parseLoraList(nlohmann::json::parse(R"([{"id": 0, "scale": 1}, {"id": 2, "scale": 0.25}])"), lora, error))<<error;
    ASSERT_EQ(lora.size(), 2u);
    EXPECT_EQ(lora[1].id, 2);
    EXPECT_DOUBLE_EQ(lora[1].scale, 0.25);

    for(const char *bad:{R"({"id": 0, "scale": 1})", R"([{"id": 0}])", R"([{"id": "0", "scale": 1}])", R"([{"id": 0.5, "scale": 1}])", R"([{"scale": 1}])"})
    {
        std::vector<LoraRequest> refused;
        EXPECT_FALSE(parseLoraList(nlohmann::json::parse(bad), refused, error))<<bad;
    }
}

TEST(ChatRequestLora, ALoadedModelListsItsLoadedAdaptersNotTheEditedConfig)
{
    // the config was edited after the load: an adapter added in front, the loaded one's default changed
    ModelInfo info;
    info.loraAdapters.resize(2);
    info.loraAdapters[0].name="new";
    info.loraAdapters[0].download.filename="new.gguf";
    info.loraAdapters[1].name="shakespeare";
    info.loraAdapters[1].download.filename="shakespeare.gguf";
    info.loraAdapters[1].scale=0.5;
    std::vector<LoadedLora> loaded(1);
    loaded[0].name="shakespeare";
    loaded[0].filename="shakespeare.gguf";
    loaded[0].path="/models/shakespeare.gguf";
    loaded[0].scale=0.25f;

    nlohmann::json body=loraAdaptersJson("m", info, loaded);
    EXPECT_TRUE(body["loaded"].get<bool>());
    ASSERT_EQ(body["adapters"].size(), 1u);
    EXPECT_EQ(body["adapters"][0]["id"], 0);
    EXPECT_EQ(body["adapters"][0]["name"], "shakespeare");
    EXPECT_EQ(body["adapters"][0]["path"], "/models/shakespeare.gguf");
    EXPECT_DOUBLE_EQ(body["adapters"][0]["scale"].get<double>(), 0.25);
    EXPECT_DOUBLE_EQ(body["adapters"][0]["default_scale"].get<double>(), 0.5);

    // loaded without adapters is still loaded
    EXPECT_TRUE(loraAdaptersJson("m", info, std::vector<LoadedLora>())["loaded"].get<bool>());

    nlohmann::json unloaded=loraAdaptersJson("m", info, std::nullopt);
    EXPECT_FALSE(unloaded["loaded"].get<bool>());
    ASSERT_EQ(unloaded["adapters"].size(), 2u);
    EXPECT_EQ(unloaded["adapters"][1]["name"], "shakespeare");
    EXPECT_FALSE(unloaded["adapters"][1].contains("path"));
}

} // namespace server
} // namespace arbiterAI
