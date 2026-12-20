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
