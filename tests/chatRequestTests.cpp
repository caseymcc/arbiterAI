#include "chatRequest.h"
#include "imageHeaderFixtures.h"

#include "arbiterAI/base64.h"
#include "arbiterAI/modelManager.h"

#include <gtest/gtest.h>

#include <string>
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
