#include "configTestSupport.h"
#include "routes.h"
#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/modelManager.h"

#include <gtest/gtest.h>

#include <chrono>
#include <fstream>
#include <thread>

namespace arbiterAI
{
namespace server
{
namespace
{

class VoiceHttpTest: public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelManager::reset();
        wasInitialized=ArbiterAI::instance().initialized;
        ArbiterAI::instance().initialized=true;
        addModel("voice-mock", "mock", modes::Speech);
        addModel("voice-chat", "mock", modes::Chat);

        registerRoutes(server);
        port=server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        listener=std::thread([this]() { server.listen_after_bind(); });
        server.wait_until_ready();
        client=std::make_unique<httplib::Client>("127.0.0.1", port);
    }

    void TearDown() override
    {
        server.stop();
        if(listener.joinable())
        {
            listener.join();
        }
        ArbiterAI::instance().initialized=wasInitialized;
        ModelManager::reset();
    }

    void addModel(const std::string &name, const std::string &provider, const char *mode)
    {
        ModelInfo model;

        model.model=name;
        model.provider=provider;
        model.mode=mode;
        ModelManager::instance().addModel(model);
    }

    httplib::Result create(const std::string &model, const std::string &name, const std::string &audio)
    {
        return client->Post("/v1/audio/voices", httplib::MultipartFormDataItems{
            {"model", model, "", ""}, {"name", name, "", ""}, {"file", audio, "clip.wav", "audio/wav"}});
    }

    RequestLimitsServer server;
    int port=0;
    bool wasInitialized=false;
    std::thread listener;
    std::unique_ptr<httplib::Client> client;
};

TEST_F(VoiceHttpTest, RequestsAreValidatedBeforeTheProvider)
{
    httplib::Result response=create("voice-mock", "", "x");

    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);
    EXPECT_EQ(nlohmann::json::parse(response->body)["error"]["param"], "name");

    response=create("voice-absent", "casey", "x");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 404);

    response=create("voice-chat", "casey", "x");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);

    response=client->Get("/v1/audio/voices");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 404);
}

TEST_F(VoiceHttpTest, ProvidersWithoutVoicesAreNotImplemented)
{
    httplib::Result response=create("voice-mock", "casey", "x");

    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 501);
    response=client->Get("/v1/audio/voices?model=voice-mock");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 501);
    response=client->Delete("/v1/audio/voices/casey?model=voice-mock");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 501);
}

#ifdef ARBITERAI_ENABLE_QWEN_TTS
TEST_F(VoiceHttpTest, ListsAndDeletesSavedVoices)
{
    const std::filesystem::path directory=test::configTestRoot()/"voiceHttp";
    ModelInfo model;

    std::filesystem::create_directories(directory/"voices");
    std::ofstream(directory/"talker.gguf")<<"x";
    std::ofstream(directory/"voices/casey.wav")<<"x";
    std::ofstream(directory/"voices/casey.txt")<<"hello";
    model.model="voice-qwen";
    model.provider="qwen-tts";
    model.mode=modes::Speech;
    model.filePath=(directory/"talker.gguf").string();
    ModelManager::instance().addModel(model);

    httplib::Result response=client->Get("/v1/audio/voices?model=voice-qwen");

    ASSERT_TRUE(response);
    ASSERT_EQ(response->status, 200)<<response->body;
    EXPECT_EQ(nlohmann::json::parse(response->body), (nlohmann::json{{"object", "list"},
        {"data", {{{"name", "casey"}, {"cloned", true}, {"transcript", "hello"}}}}}));

    // the provider looks for the model's codec, which llama.cpp would not
    EXPECT_EQ(ArbiterAI::instance().loadModel("voice-qwen"), ErrorCode::ModelNotFound);
    std::ofstream(directory/"qwen-tokenizer.gguf")<<"x";
    EXPECT_EQ(ArbiterAI::instance().loadModel("voice-qwen"), ErrorCode::ModelLoadError);

    response=create("voice-qwen", "casey", "not a wav");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);
    EXPECT_TRUE(std::filesystem::exists(directory/"voices/casey.wav"));

    response=client->Delete("/v1/audio/voices/casey?model=voice-qwen");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_FALSE(std::filesystem::exists(directory/"voices/casey.wav"));
    response=client->Delete("/v1/audio/voices/casey?model=voice-qwen");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 404);
}
#endif

} // namespace
} // namespace server
} // namespace arbiterAI
