#include "configTestSupport.h"
#include "llamaSlotEngineTestAccess.h"
#include <gtest/gtest.h>

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/providers/llama.h"
#include "imageHeaderFixtures.h"
#include "smallImageFixtures.h"
#include "arbiterAI/cacheReusePolicy.h"
#include "arbiterAI/slotEngine.h"
#include "arbiterAI/telemetryCollector.h"

#include <spdlog/spdlog.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <nlohmann/json.hpp>
#include <llama.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace arbiterAI
{

namespace
{

CompletionRequest invalidImageRequest()
{
    CompletionRequest request;
    request.model="image-validation-unregistered-model";
    request.messages={imageFixtures::message({imageFixtures::png(8193, 1)})};
    return request;
}

const char *kSideLimitDetail="Image #1 dimensions 8193×1 exceed the 8192 pixel limit per side";

} // namespace

TEST(LlamaImageValidation, CompletionRejectsBeforeLoading)
{
    Llama provider;
    CompletionResponse response;
    EXPECT_EQ(provider.completion(invalidImageRequest(), ModelInfo{}, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider.lastErrorDetail(), kSideLimitDetail);
}

TEST(LlamaImageValidation, StreamingRejectsBeforeLoading)
{
    Llama provider;
    int callbacks=0;
    EXPECT_EQ(provider.streamingCompletion(invalidImageRequest(),
        [&callbacks](const std::string &) { ++callbacks; }), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider.lastErrorDetail(), kSideLimitDetail);
    EXPECT_EQ(callbacks, 0);
}

TEST(LlamaImageValidation, StreamingWithWaitRejectsBeforeLoading)
{
    Llama provider;
    int callbacks=0;
    int waits=0;
    EXPECT_EQ(provider.streamingCompletion(invalidImageRequest(),
        [&callbacks](const std::string &) { ++callbacks; }, [&waits]() { ++waits; }), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider.lastErrorDetail(), kSideLimitDetail);
    EXPECT_EQ(callbacks, 0);
    EXPECT_EQ(waits, 0);
}

TEST(LlamaImageValidation, TokenizerRejectsBeforeLookingForAProjector)
{
    CompletionRequest request=invalidImageRequest();
    std::string detail;
    ASSERT_FALSE(checkImageParts(request.messages, detail));
    ASSERT_EQ(detail, kSideLimitDetail);

    Llama provider;
    ModelInfo info;
    MultimodalPrompt prompt;
    std::string formattedPrompt;
    EXPECT_EQ(provider.tokenizeMultimodalPrompt(nullptr, nullptr, request, info, std::nullopt,
        prompt, formattedPrompt), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider.lastErrorDetail(), detail);
    EXPECT_TRUE(formattedPrompt.empty());
    EXPECT_FALSE(prompt.valid());
}

// The real-model tests take their GGUFs from environment variables and skip
// when one is unset or its file is missing:
// TINYGEMMA3_PATH: tinygemma3-Q8_0.gguf, with mmproj-tinygemma3.gguf and the
//   labelled CIFAR-10 test/*.png beside it (mm ref tinygemma3-vision-test);
// QWEN35_VL_PATH: Qwen3.5-0.8B-Q8_0.gguf, with mmproj-Qwen3.5-0.8B-Q8_0.gguf
//   beside it (mm ref qwen35-0.8b-vision-test).

namespace
{

std::filesystem::path modelFileFromEnv(const char *variable)
{
    const char *path=std::getenv(variable);
    if(!path||!std::filesystem::exists(path))
        return {};
    return std::filesystem::path(path);
}

/// Registers \p file and its projector \p mmproj (same directory) as vision
/// model \p name with variant "test".
bool registerVisionModel(const std::filesystem::path &file, const std::string &mmproj, const std::string &name)
{
    nlohmann::json modelJson={
        {"model", name},
        {"provider", "llama"},
        {"ranking", 1},
        {"input_modalities", {"text", "image"}},
        {"context_window", 4096},
        {"max_tokens", 2048},
        {"max_output_tokens", 512},
        {"hardware_requirements", {{"min_system_ram_mb", 1024}, {"parameter_count", "1B"}}},
        {"variants", nlohmann::json::array({{
            {"quantization", "test"},
            {"file_size_mb", static_cast<int>(std::filesystem::file_size(file)/(1024*1024))},
            {"min_vram_mb", 256},
            {"recommended_vram_mb", 1024},
            {"download", {{"url", ""}, {"sha256", ""}, {"filename", file.filename().string()}}},
            {"mmproj", {{"url", ""}, {"filename", mmproj}}}
        }})}
    };
    std::string error;
    if(!ModelManager::instance().addModelFromJson(modelJson, error))
    {
        ADD_FAILURE()<<"addModelFromJson failed: "<<error;
        return false;
    }
    ModelRuntime::instance().setModelsDir(file.parent_path().string());
    return true;
}

std::vector<uint8_t> readFile(const std::filesystem::path &path)
{
    std::ifstream file(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

uint32_t crc32(const uint8_t *data, size_t size, uint32_t crc=0)
{
    crc=~crc;
    for(size_t i=0; i<size; ++i)
    {
        crc^=data[i];
        for(int bit=0; bit<8; ++bit)
            crc=(crc>>1)^(0xEDB88320u&(0u-(crc&1u)));
    }
    return ~crc;
}

void appendBe32(std::vector<uint8_t> &out, uint32_t value)
{
    for(int shift=24; shift>=0; shift-=8)
        out.push_back(static_cast<uint8_t>(value>>shift));
}

void appendChunk(std::vector<uint8_t> &png, const char *type, const std::vector<uint8_t> &data)
{
    appendBe32(png, static_cast<uint32_t>(data.size()));
    std::vector<uint8_t> typed(type, type+4);
    typed.insert(typed.end(), data.begin(), data.end());
    png.insert(png.end(), typed.begin(), typed.end());
    appendBe32(png, crc32(typed.data(), typed.size()));
}

/// A \p size x \p size PNG of one colour (zlib stored blocks, no compression).
std::vector<uint8_t> solidPng(int size, uint8_t r, uint8_t g, uint8_t b)
{
    std::vector<uint8_t> raw;
    for(int y=0; y<size; ++y)
    {
        raw.push_back(0);
        for(int x=0; x<size; ++x)
        {
            raw.push_back(r);
            raw.push_back(g);
            raw.push_back(b);
        }
    }

    std::vector<uint8_t> zlib={0x78, 0x01};
    for(size_t at=0; at<raw.size(); at+=65535)
    {
        uint16_t length=static_cast<uint16_t>(std::min<size_t>(65535, raw.size()-at));
        zlib.push_back(at+length>=raw.size()?1:0);
        zlib.push_back(static_cast<uint8_t>(length));
        zlib.push_back(static_cast<uint8_t>(length>>8));
        zlib.push_back(static_cast<uint8_t>(~length));
        zlib.push_back(static_cast<uint8_t>(~length>>8));
        zlib.insert(zlib.end(), raw.begin()+at, raw.begin()+at+length);
    }
    uint32_t a=1, s=0;
    for(uint8_t byte:raw)
    {
        a=(a+byte)%65521;
        s=(s+a)%65521;
    }
    appendBe32(zlib, (s<<16)|a);

    std::vector<uint8_t> png={0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    std::vector<uint8_t> header;
    appendBe32(header, static_cast<uint32_t>(size));
    appendBe32(header, static_cast<uint32_t>(size));
    header.insert(header.end(), {8, 2, 0, 0, 0});
    appendChunk(png, "IHDR", header);
    appendChunk(png, "IDAT", zlib);
    appendChunk(png, "IEND", {});
    return png;
}

Message imageMessage(const std::string &text, const std::vector<uint8_t> &image)
{
    Message message;
    message.role="user";
    message.content=text;

    ContentPart imagePart;
    imagePart.type="image";
    imagePart.mimeType="image/png";
    imagePart.imageData=image;
    message.parts.push_back(imagePart);

    ContentPart textPart;
    textPart.type="text";
    textPart.text=text;
    message.parts.push_back(textPart);
    return message;
}

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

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
            all+=line+"\n";
        return all;
    }

private:
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> m_sink;
};

} // namespace

// ─── the KV record of images ─────────────────────────────────────────────

TEST(ImageRecordIds, TheSameHashGivesTheSameIdsAndAnotherHashOthers)
{
    const std::string hashA(64, 'a');
    std::string hashB=hashA;
    hashB[3]='b';

    std::vector<int32_t> a=imageRecordIds(hashA, 16);
    ASSERT_EQ(a.size(), 16u);
    EXPECT_EQ(a, imageRecordIds(hashA, 16));
    for(int32_t id:a)
        EXPECT_LT(id, 0);

    // the hash's first piece differs, so every 8th id does
    std::vector<int32_t> b=imageRecordIds(hashB, 16);
    EXPECT_NE(a[0], b[0]);
    EXPECT_NE(a[8], b[8]);
    EXPECT_EQ(a[1], b[1]);
}

TEST(ImageRecordIds, WithoutAHashTheIdsNeverMatch)
{
    std::vector<int32_t> first=imageRecordIds("", 4);
    std::vector<int32_t> second=imageRecordIds("", 4);
    for(size_t i=0; i<first.size(); ++i)
        EXPECT_NE(first[i], second[i]);
}

TEST(MultimodalReuse, AnotherImageStopsTheReuseAtItsStart)
{
    // 3 text tokens, an image of 4 cells, 2 text tokens
    std::vector<int32_t> cached={1, 2, 3, -5, -5, -5, -5, 7, 8};
    std::vector<int32_t> other={1, 2, 3, -6, -6, -6, -6, 7, 8};
    std::vector<ImageSpan> spans={{3, 7}};

    EXPECT_EQ(multimodalReuseLength(cached, other, spans), 3);
    // the same image is kept whole, the text after it too
    EXPECT_EQ(multimodalReuseLength(cached, cached, spans), 8);
}

TEST(MultimodalReuse, AReuseEndingInsideAnImageStartsAtTheImage)
{
    std::vector<int32_t> cached={1, 2, 3, -5, -5};
    std::vector<int32_t> record={1, 2, 3, -5, -5, -5, -5, 7, 8};
    EXPECT_EQ(multimodalReuseLength(cached, record, {{3, 7}}), 3);
}

// with M-RoPE an image of 4 cells may take 2 positions
TEST(MultimodalReuse, AnImagesPositionsMoveTheTextAfterIt)
{
    const std::vector<ImageSpan> spans={{3, 7}, {9, 15}};
    const std::vector<int> positions={2, 3};
    EXPECT_EQ(multimodalPosition(0, spans, positions), 0);
    EXPECT_EQ(multimodalPosition(3, spans, positions), 3);
    EXPECT_EQ(multimodalPosition(7, spans, positions), 5);
    EXPECT_EQ(multimodalPosition(9, spans, positions), 7);
    EXPECT_EQ(multimodalPosition(15, spans, positions), 10);
    EXPECT_EQ(multimodalPosition(20, spans, positions), 15);
    // without it a cell is a position
    EXPECT_EQ(multimodalPosition(20, spans, {4, 6}), 20);
}

TEST(SlotChoice, AConversationContinuesPastAnotherReplyOpening)
{
    // the next turn writes the reply's opening otherwise, or only its end
    EXPECT_TRUE(detail::continuesConversation(84793, 84793, 85478));
    EXPECT_TRUE(detail::continuesConversation(84791, 84793, 85478));
    // the same prompt again
    EXPECT_TRUE(detail::continuesConversation(84792, 84793, 84793));
    // only a system prompt in common
    EXPECT_FALSE(detail::continuesConversation(12000, 84793, 85478));
    // a short prompt's chat template is not a conversation
    EXPECT_FALSE(detail::continuesConversation(10, 16, 24));
}

// ─── tinygemma3: CIFAR-10 classes ────────────────────────────────────────

class LlamaVisionTest : public ::testing::Test {
protected:
    static constexpr const char *Model="vision-test";
    static constexpr const char *Prompt="What is in this image?";

    void SetUp() override
    {
        ModelRuntime::reset();
        ArbiterAI::instance().initialize({test::emptyLocalConfig()});
    }

    void TearDown() override
    {
        InferenceScheduler::instance().shutdown();
        ModelRuntime::reset();
    }

    bool useTinyGemma()
    {
        m_file=modelFileFromEnv("TINYGEMMA3_PATH");
        return !m_file.empty()&&registerVisionModel(m_file, "mmproj-tinygemma3.gguf", Model);
    }

    std::vector<uint8_t> testImage(const std::string &name) const
    {
        std::vector<uint8_t> image=readFile(m_file.parent_path()/"test"/(name+".png"));
        EXPECT_FALSE(image.empty())<<name;
        return image;
    }

    CompletionRequest request(const std::vector<uint8_t> &image, const char *prompt=Prompt) const
    {
        CompletionRequest request;
        request.model=Model;
        request.max_tokens=16;
        request.temperature=0.0;
        request.messages={imageMessage(prompt, image)};
        request.cache_prompt=false; // the tests compare replies word for word
        return request;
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

    std::string scheduleStreaming(const CompletionRequest &request)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        if(!scheduler.isRunning())
            scheduler.initialize({});
        std::shared_ptr<InferenceJob> job=scheduler.submit(request, true);
        std::string text;
        ChatDelta delta;
        while(job->channel->pop(delta, std::chrono::milliseconds(500)))
        {
            text+=delta.content;
            delta=ChatDelta();
        }
        EXPECT_EQ(job->channel->getResult(), ErrorCode::Success)<<job->errorDetail;
        return text;
    }

    std::filesystem::path m_file;
};

// tinygemma3 is a pipeline test model: it names 13 of its 100 test images
// right (near chance, mostly "cat"), so these are 4 of those 13, of 4 classes
const std::vector<std::string> TinyGemmaImages={"8_cat", "10_airplane", "6_automobile", "29_frog"};

std::string classOf(const std::string &image)
{
    return image.substr(image.find('_')+1);
}

TEST_F(LlamaVisionTest, WideImageCompletionIsRefusedBeforeLoading)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";

    CompletionRequest wide=request(imageFixtures::widePng().imageData);
    Llama provider;
    CompletionResponse response;
    ModelInfo info=ModelManager::instance().getModelInfo(Model).value();
    EXPECT_EQ(provider.completion(wide, info, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider.lastErrorDetail(), kSideLimitDetail);
    EXPECT_FALSE(ModelRuntime::instance().getModelState(Model).has_value());
}

TEST_F(LlamaVisionTest, WideImageStreamingIsRefusedBeforeLoading)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";

    CompletionRequest wide=request(imageFixtures::widePng().imageData);
    Llama provider;
    int callbacks=0;
    EXPECT_EQ(provider.streamingCompletion(wide,
        [&](const std::string &) { ++callbacks; }), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider.lastErrorDetail(), kSideLimitDetail);
    EXPECT_FALSE(ModelRuntime::instance().getModelState(Model).has_value());
    EXPECT_EQ(callbacks, 0);
}

TEST_F(LlamaVisionTest, WideImageStreamingWithWaitIsRefusedBeforeLoading)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";

    CompletionRequest wide=request(imageFixtures::widePng().imageData);
    Llama provider;
    int callbacks=0, waits=0;
    EXPECT_EQ(provider.streamingCompletion(wide,
        [&](const std::string &) { ++callbacks; }, [&]() { ++waits; }), ErrorCode::InvalidRequest);
    EXPECT_EQ(provider.lastErrorDetail(), kSideLimitDetail);
    EXPECT_FALSE(ModelRuntime::instance().getModelState(Model).has_value());
    EXPECT_EQ(callbacks, 0);
    EXPECT_EQ(waits, 0);
}

TEST_F(LlamaVisionTest, TheLoadLogShowsTheProjector)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";
    LogCapture log;
    ASSERT_EQ(ModelRuntime::instance().loadModel(Model, "test"), ErrorCode::Success);
    EXPECT_NE(log.text().find("Model 'vision-test' projector loaded: "), std::string::npos)<<log.text();
    EXPECT_NE(ModelRuntime::instance().getMtmdContext(Model), nullptr);
}

TEST_F(LlamaVisionTest, NamesTheClassOfEachImage)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";

    for(const std::string &image:TinyGemmaImages)
    {
        CompletionResponse response;
        ASSERT_EQ(ArbiterAI::instance().completion(request(testImage(image)), response), ErrorCode::Success);
        EXPECT_NE(lower(response.text).find(classOf(image)), std::string::npos)<<image<<": "<<response.text;
    }
}

TEST_F(LlamaVisionTest, StreamedAnswersNameTheClass)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";

    for(const std::string &image:TinyGemmaImages)
    {
        std::string text;
        ASSERT_EQ(ArbiterAI::instance().streamingCompletion(request(testImage(image)),
            [&text](const std::string &chunk) { text+=chunk; }), ErrorCode::Success);
        EXPECT_NE(lower(text).find(classOf(image)), std::string::npos)<<image<<": "<<text;
    }
}

TEST_F(LlamaVisionTest, StreamedWithAWaitCallbackNamesTheClass)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";

    for(const std::string &image:TinyGemmaImages)
    {
        std::string text;
        ASSERT_EQ(ArbiterAI::instance().streamingCompletion(request(testImage(image)),
            [&text](const std::string &chunk) { text+=chunk; }, []() {}), ErrorCode::Success);
        EXPECT_NE(lower(text).find(classOf(image)), std::string::npos)<<image<<": "<<text;
    }
}

TEST_F(LlamaVisionTest, TheServerPathNamesTheClassStreamedAndNot)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";

    for(const std::string &image:TinyGemmaImages)
    {
        std::shared_ptr<InferenceJob> job=schedule(request(testImage(image)));
        ASSERT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
        EXPECT_NE(lower(job->reply.content).find(classOf(image)), std::string::npos)<<image<<": "<<job->resultText;

        std::string streamed=scheduleStreaming(request(testImage(image)));
        EXPECT_NE(lower(streamed).find(classOf(image)), std::string::npos)<<image<<": "<<streamed;
    }
}

TEST_F(LlamaVisionTest, AChatClientSendsTheImage)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";

    ChatConfig config;
    config.model=Model;
    config.temperature=0.0;
    std::shared_ptr<ChatClient> client=ArbiterAI::instance().createChatClient(config);
    ASSERT_NE(client, nullptr);

    for(const std::string &image:{std::string("8_cat"), std::string("10_airplane")})
    {
        CompletionResponse response;
        ASSERT_EQ(client->completion(request(testImage(image)), response), ErrorCode::Success);
        EXPECT_NE(lower(response.text).find(classOf(image)), std::string::npos)<<image<<": "<<response.text;
        client->clearHistory();
    }
}

TEST_F(LlamaVisionTest, CachePromptNeverReusesAnotherImagesCells)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";

    CompletionRequest cat=request(testImage("8_cat"));
    CompletionRequest airplane=request(testImage("10_airplane"));
    cat.cache_prompt=true;
    airplane.cache_prompt=true;

    std::shared_ptr<InferenceJob> first=schedule(cat);
    ASSERT_EQ(first->result, ErrorCode::Success)<<first->errorDetail;
    EXPECT_NE(lower(first->reply.content).find("cat"), std::string::npos)<<first->resultText;

    // the same text, another image: the cells of the cat are not kept
    LogCapture other;
    std::shared_ptr<InferenceJob> second=schedule(airplane);
    ASSERT_EQ(second->result, ErrorCode::Success)<<second->errorDetail;
    EXPECT_NE(lower(second->reply.content).find("airplane"), std::string::npos)<<second->resultText;
    EXPECT_EQ(lower(second->reply.content).find("cat"), std::string::npos)<<second->resultText;
    EXPECT_NE(other.text().find("(0 of 1 images)"), std::string::npos)<<other.text();

    // the same image again keeps it
    LogCapture same;
    std::shared_ptr<InferenceJob> third=schedule(airplane);
    ASSERT_EQ(third->result, ErrorCode::Success)<<third->errorDetail;
    EXPECT_EQ(third->reply.content, second->reply.content);
    EXPECT_NE(same.text().find("(1 of 1 images)"), std::string::npos)<<same.text();
}

TEST_F(LlamaVisionTest, AffinityCannotReuseChangedImageCellsAndMatchesColdControl)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";
    ModelRuntime &runtime=ModelRuntime::instance();
    runtime.setSessionCacheRamCap(128*1024*1024);
    RuntimeOptions options;
    options.nParallel=1;
    options.nGpuLayers=0;
    options.nThreads=4;
    options.nThreadsBatch=4;
    options.specTypes=std::vector<std::string>{"none"};
    ASSERT_EQ(runtime.loadModel(Model, "test", 1024, options), ErrorCode::Success);
    auto engine=runtime.getSlotEngine(Model);
    CompletionRequest cat=request(testImage("8_cat")), airplane=request(testImage("10_airplane"));
    cat.prompt_cache_key="same conversation";
    airplane.prompt_cache_key=cat.prompt_cache_key;
    cat.cache_prompt=true;
    airplane.cache_prompt=true;
    cat.max_tokens=1;
    airplane.max_tokens=1;
    auto warm=schedule(cat);
    ASSERT_EQ(warm->result, ErrorCode::Success)<<warm->errorDetail;
    ASSERT_EQ(SlotEngineTestAccess::affinity(*engine).key, *cat.prompt_cache_key);
    LogCapture log;
    auto changed=schedule(airplane);
    ASSERT_EQ(changed->result, ErrorCode::Success)<<changed->errorDetail;
    EXPECT_LT(changed->cachedPromptTokens, changed->promptTokens-1);
    EXPECT_NE(log.text().find("(0 of 1 images)"), std::string::npos)<<log.text();
    EXPECT_EQ(runtime.getSessionCacheSnapshot().entries, 0u)<<"keyed images still cannot enter the text-only host cache";
    airplane.cache_prompt=false;
    auto cold=schedule(airplane);
    ASSERT_EQ(cold->result, ErrorCode::Success)<<cold->errorDetail;
    EXPECT_EQ(cold->cachedPromptTokens, 0);
    EXPECT_EQ(changed->promptTokens, cold->promptTokens);
    EXPECT_EQ(changed->completionTokens.load(), cold->completionTokens.load());
    EXPECT_EQ(changed->reply.content, cold->reply.content);
    EXPECT_FALSE(SlotEngineTestAccess::affinity(*engine));
}

TEST_F(LlamaVisionTest, SessionCacheExcludesImagesWhileResidentImageReuseStillWorks)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";
    ModelRuntime &runtime=ModelRuntime::instance();
    runtime.setSessionCacheRamCap(128*1024*1024);
    RuntimeOptions options;
    options.nParallel=1;
    options.nGpuLayers=0;
    options.nThreads=4;
    options.nThreadsBatch=4;
    options.specTypes=std::vector<std::string>{"none"};
    ASSERT_EQ(runtime.loadModel(Model, "test", 1024, options), ErrorCode::Success);
    CompletionRequest image=request(testImage("8_cat"));
    image.max_tokens=1;
    image.cache_prompt=true;
    auto first=schedule(image);
    ASSERT_EQ(first->result, ErrorCode::Success)<<first->errorDetail;
    EXPECT_EQ(first->cachedPromptTokens, 0);
    auto resident=schedule(image);
    ASSERT_EQ(resident->result, ErrorCode::Success)<<resident->errorDetail;
    EXPECT_GT(resident->cachedPromptTokens, 0);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().entries, 0u);
    // A text-only request replaces the sole image sequence. Neither its
    // resident truncation nor replacement may admit an image-derived record.
    CompletionRequest text=image;
    text.messages={{"user", "Once upon a time there was a lighthouse."}};
    auto displaced=schedule(text);
    ASSERT_EQ(displaced->result, ErrorCode::Success)<<displaced->errorDetail;
    EXPECT_EQ(runtime.getSessionCacheSnapshot().entries, 0u);
    EXPECT_EQ(runtime.getSessionCacheSnapshot().retainedBytes, 0u);
    auto again=schedule(image);
    ASSERT_EQ(again->result, ErrorCode::Success)<<again->errorDetail;
    EXPECT_EQ(runtime.getSessionCacheSnapshot().hits, 0u);
    // The outgoing successful text is eligible, unlike the preceding images.
    EXPECT_GT(runtime.getSessionCacheSnapshot().entries, 0u);
    EXPECT_GT(runtime.getSessionCacheSnapshot().retainedBytes, 0u);
}

// n_parallel 4: another image goes to a slot of its own, so the first
// image's cells are still there when it comes back
TEST_F(LlamaVisionTest, OnFourSlotsAnImageComesBackToTheSlotThatHoldsIt)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";
    RuntimeOptions options;
    options.nParallel=4;
    ASSERT_EQ(ModelRuntime::instance().loadModel(Model, "test", 4096, options), ErrorCode::Success);

    CompletionRequest cat=request(testImage("8_cat"));
    CompletionRequest airplane=request(testImage("10_airplane"));
    cat.cache_prompt=true;
    airplane.cache_prompt=true;

    std::shared_ptr<InferenceJob> first=schedule(cat);
    ASSERT_EQ(first->result, ErrorCode::Success)<<first->errorDetail;

    LogCapture other;
    std::shared_ptr<InferenceJob> second=schedule(airplane);
    ASSERT_EQ(second->result, ErrorCode::Success)<<second->errorDetail;
    EXPECT_NE(lower(second->reply.content).find("airplane"), std::string::npos)<<second->resultText;
    EXPECT_EQ(other.text().find("(1 of 1 images)"), std::string::npos)<<other.text();

    LogCapture same;
    std::shared_ptr<InferenceJob> third=schedule(cat);
    ASSERT_EQ(third->result, ErrorCode::Success)<<third->errorDetail;
    EXPECT_EQ(third->reply.content, first->reply.content);
    EXPECT_NE(same.text().find("(1 of 1 images)"), std::string::npos)<<same.text();
}

TEST_F(LlamaVisionTest, SpeculativePrefillKeepsBothImageStreamsGenerating)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";
    RuntimeOptions options;
    options.nParallel=3;
    options.nBatch=64;
    options.specTypes=std::vector<std::string>{"ngram_cache"};
    ASSERT_EQ(ModelRuntime::instance().loadModel(Model, "test", 1024, options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Model);
    ASSERT_NE(engine, nullptr);
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(Model);
    ASSERT_TRUE(info.has_value());

    CompletionRequest vision=request(testImage("8_cat"));
    vision.ignore_eos=true;
    MultimodalPrompt prompt;
    std::string formatted;
    Llama provider;
    ASSERT_EQ(provider.tokenizeMultimodalPrompt(engine->model(), ModelRuntime::instance().getMtmdContext(Model),
        vision, info.value(), std::nullopt, prompt, formatted), ErrorCode::Success);
    ASSERT_FALSE(prompt.textTokens().empty());

    std::array<int, 2> imageTokens{};
    std::vector<std::array<int, 2>> tokensBeforePrefill;
    bool textQueued=false;
    bool textStarted=false;
    bool textFinished=false;
    ErrorCode textResult=ErrorCode::GenerationError;
    std::vector<int32_t> textTokens(4*llama_n_batch(engine->context()), prompt.textTokens().front());
    std::shared_ptr<SlotJob> textJob=std::make_shared<SlotJob>();
    textJob->promptTokens=&textTokens;
    textJob->maxTokens=0;
    textJob->onStart=[&]() { textStarted=true; };
    textJob->shouldAbort=[&]()
    {
        if(!textStarted)
            return false;
        tokensBeforePrefill.push_back(imageTokens);
        return tokensBeforePrefill.size()==4;
    };
    textJob->onFinish=[&](ErrorCode code)
    {
        textResult=code;
        textFinished=true;
    };

    std::mutex mutex;
    std::condition_variable cv;
    int finished=0;
    std::array<ErrorCode, 2> results{};
    std::array<std::unique_ptr<LlamaSampler>, 2> samplers;
    std::array<std::shared_ptr<SlotJob>, 2> images;
    for(size_t i=0; i<images.size(); ++i)
    {
        samplers[i]=std::make_unique<LlamaSampler>(engine->model(), vision, options);
        ASSERT_TRUE(samplers[i]->valid())<<samplers[i]->error();
        for(int32_t token:prompt.textTokens())
            samplers[i]->accept(token, false);
        images[i]=std::make_shared<SlotJob>();
        images[i]->multimodal=&prompt;
        images[i]->sampler=samplers[i].get();
        images[i]->maxTokens=32;
        images[i]->onToken=[&, i](int32_t)
        {
            ++imageTokens[i];
            if(!textQueued&&imageTokens[0]>0&&imageTokens[1]>0)
            {
                textQueued=true;
                EXPECT_EQ(engine->submit(textJob), ErrorCode::Success);
            }
            return textFinished;
        };
        images[i]->onFinish=[&, i](ErrorCode code)
        {
            std::lock_guard<std::mutex> lock(mutex);
            results[i]=code;
            ++finished;
            cv.notify_all();
        };
    }
    for(const std::shared_ptr<SlotJob> &image:images)
        ASSERT_EQ(engine->submit(image), ErrorCode::Success);
    {
        std::unique_lock<std::mutex> lock(mutex);
        EXPECT_TRUE(cv.wait_for(lock, std::chrono::minutes(2), [&]() { return finished==2; }));
    }
    engine->stop();

    EXPECT_EQ(results[0], ErrorCode::Success);
    EXPECT_EQ(results[1], ErrorCode::Success);
    EXPECT_EQ(textResult, ErrorCode::Cancelled);
    ASSERT_EQ(tokensBeforePrefill.size(), 4u);
    for(size_t step=1; step<tokensBeforePrefill.size(); ++step)
        for(size_t image=0; image<imageTokens.size(); ++image)
            EXPECT_EQ(tokensBeforePrefill[step][image], tokensBeforePrefill[0][image]+static_cast<int>(step))
                <<"image "<<image<<" after prefill step "<<step;
}

TEST_F(LlamaVisionTest, CancellationRetainsCompleteImagesAndRespectsMRope)
{
    if(modelFileFromEnv("QWEN35_VL_PATH").empty())
        GTEST_SKIP()<<"QWEN35_VL_PATH not set or file missing";
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";
    const std::vector<uint8_t> image=testImage("8_cat");
    for(bool mRope:{false, true})
    {
        SCOPED_TRACE(mRope);
        ModelRuntime::instance().unloadModel(Model);
        if(mRope)
        {
            m_file=modelFileFromEnv("QWEN35_VL_PATH");
            ASSERT_FALSE(m_file.empty())<<"QWEN35_VL_PATH required for M-RoPE coverage";
            ASSERT_TRUE(ModelManager::instance().removeModel(Model));
            ASSERT_TRUE(registerVisionModel(m_file, "mmproj-Qwen3.5-0.8B-Q8_0.gguf", Model));
        }
        RuntimeOptions options;
        options.nBatch=16;
        options.nUbatch=16;
        ASSERT_EQ(ModelRuntime::instance().loadModel(Model, "test", 1024, options), ErrorCode::Success);
        std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Model);
        std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(Model);
        ASSERT_TRUE(info.has_value());
        CompletionRequest vision=request(image);
        vision.messages[0].parts.back().text=std::string(400, 'a');
        MultimodalPrompt prompt;
        std::string formatted;
        Llama provider;
        ASSERT_EQ(provider.tokenizeMultimodalPrompt(engine->model(), ModelRuntime::instance().getMtmdContext(Model),
            vision, info.value(), std::nullopt, prompt, formatted), ErrorCode::Success);
        ASSERT_EQ(prompt.imageSpans().size(), 1u);
        const ImageSpan span=prompt.imageSpans().front();
        ASSERT_GT(prompt.kvRecord().size(), span.second+16);
        for(bool afterImage:{false, true})
        {
            SCOPED_TRACE(afterImage);
            int confirmed=0;
            SlotJob job;
            job.multimodal=&prompt;
            job.shouldAbort=[&]()
            {
                SlotEngineTestAccess::Snapshot progress=SlotEngineTestAccess::progress(*engine);
                if(progress.prompt<(afterImage?span.second:span.first))
                    return false;
                confirmed=progress.prompt;
                if(mRope&&afterImage)
                    EXPECT_NE(progress.position, confirmed);
                return true;
            };
            ASSERT_EQ(engine->run(job), ErrorCode::Cancelled);
            EXPECT_TRUE(confirmed<=span.first||confirmed>=span.second);
            EXPECT_EQ(engine->kvRecord(0), std::vector<int32_t>(prompt.kvRecord().begin(),
                prompt.kvRecord().begin()+confirmed));
            EXPECT_EQ(SlotEngineTestAccess::recordPromptCells(*engine), confirmed);
            SlotJob retry;
            retry.multimodal=&prompt;
            retry.cachePrompt=true;
            ASSERT_EQ(engine->run(retry), ErrorCode::Success);
            EXPECT_EQ(retry.cachedCells, mRope&&afterImage?0:confirmed);
            EXPECT_EQ(engine->kvRecord(0), prompt.kvRecord());
        }
    }
}

TEST_F(LlamaVisionTest, OpaqueImageFailureInvalidatesConfirmedPrefixAndCheckpoints)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";
    RuntimeOptions options;
    options.nBatch=16;
    options.nUbatch=16;
    ASSERT_EQ(ModelRuntime::instance().loadModel(Model, "test", 1024, options), ErrorCode::Success);
    std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Model);
    ASSERT_NE(engine, nullptr);
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(Model);
    ASSERT_TRUE(info.has_value());
    CompletionRequest vision=request(testImage("8_cat"));
    MultimodalPrompt prompt;
    std::string formatted;
    Llama provider;
    ASSERT_EQ(provider.tokenizeMultimodalPrompt(engine->model(), ModelRuntime::instance().getMtmdContext(Model),
        vision, info.value(), std::nullopt, prompt, formatted), ErrorCode::Success);
    ASSERT_FALSE(prompt.textTokens().empty());
    for(bool mutate:{false, true})
    {
        SCOPED_TRACE(mutate);
        SlotJob job;
        job.multimodal=&prompt;
        int failures=0;
        job.shouldAbort=[&]()
        {
            SlotEngineTestAccess::inject(*engine, [&](SlotEngineTestAccess::BackendCall call)
            {
                if(call!=SlotEngineTestAccess::BackendCall::Image)
                    return 0;
                ++failures;
                SlotEngineTestAccess::Snapshot progress=SlotEngineTestAccess::progress(*engine);
                EXPECT_GT(progress.prompt, 0);
                EXPECT_GT(progress.attempted, 0);
                SlotEngineTestAccess::addCheckpoint(*engine, progress.prompt);
                if(mutate)
                {
                    // Simulate an opaque helper error after one real KV cell was written.
                    llama_batch_ext *partial=llama_batch_ext_init(engine->context());
                    int index=llama_batch_ext_add_token(partial, 0, prompt.textTokens().front());
                    llama_pos pos=progress.position;
                    llama_batch_ext_set_pos(partial, index, &pos);
                    EXPECT_EQ(llama_process(engine->context(), LLAMA_PROCESS_TYPE_DECODE, partial), 0);
                    llama_batch_ext_free(partial);
                    EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(engine->context()), 0), pos);
                }
                return 1;
            });
            return false;
        };
        EXPECT_EQ(engine->run(job), ErrorCode::GenerationError);
        EXPECT_EQ(failures, 1);
        EXPECT_NE(job.errorDetail.find("mtmd_helper_eval_chunk_single result=1"), std::string::npos);
        EXPECT_TRUE(engine->kvRecord(0).empty());
        EXPECT_TRUE(engine->checkpointCells(0).empty());
        EXPECT_EQ(SlotEngineTestAccess::recordPromptCells(*engine), 0);
        SlotJob retry;
        retry.multimodal=&prompt;
        retry.cachePrompt=true;
        retry.shouldAbort=[&]() { SlotEngineTestAccess::inject(*engine, {}); return false; };
        ASSERT_EQ(engine->run(retry), ErrorCode::Success);
        EXPECT_EQ(retry.cachedCells, 0);
        EXPECT_EQ(engine->kvRecord(0), prompt.kvRecord());
    }
}

TEST_F(LlamaVisionTest, AnImageThatDoesNotDecodeIsRefused)
{
    if(!useTinyGemma())
        GTEST_SKIP()<<"TINYGEMMA3_PATH not set or file missing";

    CompletionResponse response;
    EXPECT_EQ(ArbiterAI::instance().completion(request({'n', 'o', 't', ' ', 'a', 'n', ' ', 'i', 'm', 'a', 'g', 'e'}), response),
        ErrorCode::InvalidRequest);
}

// ─── real small VLMs: the colour of an image ─────────────────────────────

class LlamaVisionColourTest : public LlamaVisionTest {
protected:
    /// Each of red, green and blue images gets its colour named, through the
    /// scheduler with cache_prompt; \return the log.
    std::string namesColours(const char *variable, const std::string &mmproj, bool thinkingOff)
    {
        m_file=modelFileFromEnv(variable);
        if(m_file.empty())
            return {};
        EXPECT_TRUE(registerVisionModel(m_file, mmproj, Model));
        LogCapture log;
        RuntimeOptions options;
        if(thinkingOff)
            options.reasoningBudget=0;
        EXPECT_EQ(ModelRuntime::instance().loadModel(Model, "test", 4096, options), ErrorCode::Success);

        const std::vector<std::pair<std::string, std::vector<uint8_t>>> colours={
            {"red", solidPng(64, 230, 20, 20)},
            {"green", solidPng(64, 20, 200, 20)},
            {"blue", solidPng(64, 20, 20, 230)}};
        for(const std::pair<std::string, std::vector<uint8_t>> &colour:colours)
        {
            CompletionRequest colourRequest=request(colour.second, "What colour is this image? Answer with one word.");
            colourRequest.max_tokens=32;
            colourRequest.cache_prompt=true;
            std::shared_ptr<InferenceJob> job=schedule(colourRequest);
            EXPECT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
            EXPECT_NE(lower(job->reply.content).find(colour.first), std::string::npos)<<colour.first<<": "<<job->resultText;
        }
        return log.text();
    }
};

// Qwen3.5-0.8B: M-RoPE, a hybrid model; each image differs, so none is reused
TEST_F(LlamaVisionColourTest, Qwen35NamesTheColourOfAnImage)
{
    std::string log=namesColours("QWEN35_VL_PATH", "mmproj-Qwen3.5-0.8B-Q8_0.gguf", true);
    if(m_file.empty())
        GTEST_SKIP()<<"QWEN35_VL_PATH not set or file missing";
    EXPECT_NE(log.find("M-RoPE yes"), std::string::npos);
    EXPECT_EQ(log.find(" 1 of 1 images)"), std::string::npos)<<log;
}

// A hybrid model with M-RoPE, as Qwen4: a follow-up turn resumes past the
// images from a checkpoint, on the slot of its conversation, and writes what a
// full prefill writes
TEST_F(LlamaVisionTest, AFollowUpTurnResumesPastTheImages)
{
    m_file=modelFileFromEnv("QWEN35_VL_PATH");
    if(m_file.empty())
        GTEST_SKIP()<<"QWEN35_VL_PATH not set or file missing";
    ASSERT_TRUE(registerVisionModel(m_file, "mmproj-Qwen3.5-0.8B-Q8_0.gguf", Model));
    auto load=[this](bool speculate)
    {
        ModelRuntime::instance().unloadModel(Model);
        RuntimeOptions options;
        options.nParallel=2;
        options.reasoningBudget=0;
        options.specTypes=std::vector<std::string>{speculate?"mtp":"none"};
        ASSERT_EQ(ModelRuntime::instance().loadModel(Model, "test", 2048, options), ErrorCode::Success);
    };
    auto ask=[this](const std::vector<Message> &messages, CompletionResponse &response)
    {
        CompletionRequest request;
        request.model=Model;
        request.max_tokens=24;
        request.temperature=0.0;
        request.messages=messages;
        ASSERT_EQ(ArbiterAI::instance().completion(request, response), ErrorCode::Success);
    };

    for(bool speculate:{false, true})
    {
        SCOPED_TRACE(speculate?"mtp":"no speculation");
        ASSERT_NO_FATAL_FAILURE(load(speculate));
        std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Model);
        ASSERT_NE(engine, nullptr);
        ASSERT_TRUE(engine->checkpointing());

        std::vector<Message> messages={
            imageMessage("This is the first square. What colour is it?", solidPng(256, 230, 20, 20))};
        const std::vector<Message> laterTurns={
            {"user", "Say the colour again, in one word."},
            imageMessage("This is the second square. What colour is it?", solidPng(192, 20, 20, 230)),
            {"user", "What colour was the first square, and what colour was the second?"}};
        CompletionResponse reply;
        ASSERT_NO_FATAL_FAILURE(ask(messages, reply));
        for(size_t turn=0; turn<laterTurns.size(); ++turn)
        {
            SCOPED_TRACE("turn "+std::to_string(turn+2));
            const std::vector<int> cells=engine->checkpointCells(0);
            ASSERT_FALSE(cells.empty());
            EXPECT_TRUE(engine->checkpointCells(1).empty());
            const int previousPrompt=reply.usage.prompt_tokens;

            messages.push_back({"assistant", reply.text});
            messages.push_back(laterTurns[turn]);
            LogCapture log;
            ASSERT_NO_FATAL_FAILURE(ask(messages, reply));
            std::cout<<"turn "<<turn+2<<": "<<reply.text<<std::endl;
            EXPECT_EQ(log.text().find("full prefill"), std::string::npos)<<log.text();
            std::vector<InferenceStats> history=TelemetryCollector::instance().getHistory(std::chrono::minutes(5));
            ASSERT_FALSE(history.empty());
            EXPECT_GE(history.back().cachedPromptTokens, cells.back());
            EXPECT_GT(reply.usage.prompt_tokens, previousPrompt);
        }

        const std::string resumed=reply.text;
        ASSERT_NO_FATAL_FAILURE(load(speculate));
        ASSERT_NO_FATAL_FAILURE(ask(messages, reply));
        EXPECT_EQ(resumed, reply.text);
    }
}

TEST_F(LlamaVisionColourTest, RequestThinkingBudgetIsSharedByMultimodalRenderingAndSampling)
{
    m_file=modelFileFromEnv("QWEN35_VL_PATH");
    if(m_file.empty())
        GTEST_SKIP()<<"QWEN35_VL_PATH not set or file missing";
    ASSERT_TRUE(registerVisionModel(m_file, "mmproj-Qwen3.5-0.8B-Q8_0.gguf", Model));
    RuntimeOptions options;
    options.reasoningBudget=32;
    ASSERT_EQ(ModelRuntime::instance().loadModel(Model, "test", 4096, options), ErrorCode::Success);
    const std::shared_ptr<SlotEngine> engine=ModelRuntime::instance().getSlotEngine(Model);
    for(const std::optional<bool> enabled:{std::optional<bool>(false), std::optional<bool>(true), std::optional<bool>()})
    {
        SCOPED_TRACE(enabled.has_value()?(*enabled?"true":"false"):"omitted");
        CompletionRequest question=request(solidPng(64, 230, 20, 20),
            "What colour is this image? Answer with one word.");
        question.enable_thinking=enabled;
        question.max_tokens=128;
        CompletionResponse direct;
        ASSERT_EQ(ArbiterAI::instance().completion(question, direct), ErrorCode::Success);
        EXPECT_FALSE(direct.text.empty());
        EXPECT_EQ(direct.text.find("think>"), std::string::npos)<<direct.text;
        if(enabled==false)
        {
            EXPECT_TRUE(direct.reasoningContent.empty())<<direct.reasoningContent;
            EXPECT_LT(direct.usage.completion_tokens, 40);
        }
        std::string streamed;
        ASSERT_EQ(ArbiterAI::instance().streamingCompletion(question,
            [&streamed](const std::string &chunk) { streamed+=chunk; }), ErrorCode::Success);
        EXPECT_EQ(streamed, direct.text);
        streamed.clear();
        ASSERT_EQ(ArbiterAI::instance().streamingCompletion(question,
            [&streamed](const std::string &chunk) { streamed+=chunk; }, []() {}), ErrorCode::Success);
        EXPECT_EQ(streamed, direct.text);
        const std::shared_ptr<InferenceJob> job=schedule(question);
        ASSERT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
        EXPECT_TRUE(job->multimodal.valid());
        EXPECT_EQ(job->reasoningBudget, enabled==false?std::optional<int>(0):std::optional<int>(32));
        EXPECT_EQ(job->reply.content, direct.text);
        EXPECT_EQ(job->reply.reasoningContent, direct.reasoningContent);
        EXPECT_EQ(scheduleStreaming(question), direct.text);
        EXPECT_EQ(ModelRuntime::instance().getActiveOptions(Model).reasoningBudget, 32);
        EXPECT_EQ(ModelRuntime::instance().getSlotEngine(Model), engine);
    }
}

// M-RoPE: an image takes fewer positions than cells, so its slot fills its
// cells before its positions; it ends alone, and its neighbour goes on
TEST_F(LlamaVisionTest, AnImageSlotThatFillsItsCellsEndsAlone)
{
    m_file=modelFileFromEnv("QWEN35_VL_PATH");
    if(m_file.empty())
        GTEST_SKIP()<<"QWEN35_VL_PATH not set or file missing";
    ASSERT_TRUE(registerVisionModel(m_file, "mmproj-Qwen3.5-0.8B-Q8_0.gguf", Model));
    RuntimeOptions options;
    options.nParallel=2;
    options.reasoningBudget=0;
    ASSERT_EQ(ModelRuntime::instance().loadModel(Model, "test", 512, options), ErrorCode::Success);

    CompletionRequest vision=request(solidPng(512, 230, 20, 20), "Describe this image in detail.");
    vision.max_tokens=2000;
    vision.ignore_eos=true;
    CompletionRequest text;
    text.model=Model;
    text.temperature=0.0;
    text.max_tokens=400;
    text.ignore_eos=true;
    text.messages={{"user", "Tell me a long story about a lighthouse."}};

    InferenceScheduler &scheduler=InferenceScheduler::instance();
    if(!scheduler.isRunning())
        scheduler.initialize({});
    std::shared_ptr<InferenceJob> overflowing=scheduler.submit(vision, true);
    std::shared_ptr<InferenceJob> neighbour=scheduler.submit(text, true);
    auto wait=[](const std::shared_ptr<InferenceJob> &job)
    {
        std::unique_lock<std::mutex> lock(job->completionMutex);
        return job->completionCv.wait_for(lock, std::chrono::minutes(2), [&job]() { return job->complete.load(); });
    };

    ASSERT_TRUE(wait(overflowing));
    EXPECT_EQ(overflowing->result, ErrorCode::GenerationError);
    EXPECT_NE(overflowing->errorDetail.find("context is full"), std::string::npos)<<overflowing->errorDetail;
    ASSERT_TRUE(wait(neighbour));
    EXPECT_EQ(neighbour->result, ErrorCode::Success)<<neighbour->errorDetail;
    EXPECT_EQ(neighbour->completionTokens.load(), 400);
}

// SmolVLM-256M-Instruct (SMOLVLM_PATH, with mmproj-SmolVLM-256M-Instruct-Q8_0.gguf
// beside it; mm ref smolvlm-256m-vision-test): positions are cells, and each
// image differs from the one before, so none is reused
TEST_F(LlamaVisionColourTest, SmolVlmNamesTheColourOfAnImage)
{
    std::string log=namesColours("SMOLVLM_PATH", "mmproj-SmolVLM-256M-Instruct-Q8_0.gguf", false);
    if(m_file.empty())
        GTEST_SKIP()<<"SMOLVLM_PATH not set or file missing";
    EXPECT_EQ(log.find(" 1 of 1 images)"), std::string::npos)<<log;
}

// ─── the default configs' entries (arbiterAI_config) ─────────────────────
// The files are the configs' own downloads (over mm ref's 2 GB limit):
// QWEN3VL_32B_DIR: a directory with the Q4_K_M variant's Qwen3VL-32B-Thinking-Q4_K_M.gguf
//   and mmproj-Qwen3VL-32B-Thinking-Q8_0.gguf (huggingface Qwen/Qwen3-VL-32B-Thinking-GGUF);
// GPTOSS_MODEL_PATH: gpt-oss-20b-Q4_K_M.gguf (huggingface unsloth/gpt-oss-20b-GGUF).

class LlamaDefaultConfigTest : public LlamaVisionTest {
protected:
    void SetUp() override
    {
        ModelRuntime::reset();
        ModelManager::reset();
        ModelManager::instance().setConfigSync(false);
        ASSERT_EQ(ArbiterAI::instance().initialize({test::copiedPinnedDefaults()}),
            ErrorCode::Success);
    }

    void TearDown() override
    {
        LlamaVisionTest::TearDown();
        ModelManager::reset();
    }
};

TEST_F(LlamaDefaultConfigTest, Qwen3Vl32bThinkingLoadsItsProjectorAndAnswersAboutAnImage)
{
    const char *dir=std::getenv("QWEN3VL_32B_DIR");
    if(!dir||!std::filesystem::exists(std::filesystem::path(dir)/"Qwen3VL-32B-Thinking-Q4_K_M.gguf"))
        GTEST_SKIP()<<"QWEN3VL_32B_DIR not set or its files missing";
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo("Qwen3-VL-32B-Thinking");
    ASSERT_TRUE(info.has_value());
    EXPECT_TRUE(info->supportsImageInput());
    ModelRuntime::instance().setModelsDir(dir);

    LogCapture log;
    ASSERT_EQ(ModelRuntime::instance().loadModel("Qwen3-VL-32B-Thinking", "Q4_K_M", 16384), ErrorCode::Success);
    EXPECT_NE(log.text().find("Model 'Qwen3-VL-32B-Thinking' projector loaded: "), std::string::npos);
    EXPECT_NE(log.text().find("image tokens 1024.."), std::string::npos);

    CompletionRequest colour;
    colour.model="Qwen3-VL-32B-Thinking";
    colour.temperature=0.0;
    colour.max_tokens=4096;
    colour.messages={imageMessage("What colour is this image? Answer with one word.", solidPng(64, 230, 20, 20))};
    std::shared_ptr<InferenceJob> job=schedule(colour);
    ASSERT_EQ(job->result, ErrorCode::Success)<<job->errorDetail;
    std::cout<<"QWEN3VL reasoning: "<<job->reply.reasoningContent<<"\nQWEN3VL content: "<<job->reply.content<<std::endl;
    EXPECT_FALSE(job->reply.reasoningContent.empty());
    EXPECT_NE(lower(job->reply.content).find("red"), std::string::npos)<<job->resultText;
}

TEST_F(LlamaDefaultConfigTest, GptOss20bWithoutApiFormatReasonsAndCallsTools)
{
    std::filesystem::path file=modelFileFromEnv("GPTOSS_MODEL_PATH");
    if(file.empty())
        GTEST_SKIP()<<"GPTOSS_MODEL_PATH not set or file missing";
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo("gpt-oss-20b");
    ASSERT_TRUE(info.has_value());
    EXPECT_TRUE(info->apiFormat.empty());
    ModelRuntime::instance().setModelsDir(file.parent_path().string());
    ASSERT_EQ(ModelRuntime::instance().loadModel("gpt-oss-20b", "Q4_K_M", 8192), ErrorCode::Success);

    CompletionRequest question;
    question.model="gpt-oss-20b";
    question.temperature=0.0;
    question.max_tokens=2048;
    question.messages={{"user", "What is 17 times 23? Answer with the number."}};
    std::shared_ptr<InferenceJob> answer=schedule(question);
    ASSERT_EQ(answer->result, ErrorCode::Success)<<answer->errorDetail;
    std::cout<<"GPTOSS reasoning: "<<answer->reply.reasoningContent<<"\nGPTOSS content: "<<answer->reply.content<<std::endl;
    EXPECT_FALSE(answer->reply.reasoningContent.empty());
    EXPECT_NE(answer->reply.content.find("391"), std::string::npos)<<answer->resultText;
    EXPECT_EQ(answer->reply.content.find("<|"), std::string::npos)<<answer->reply.content;

    ToolDefinition weather;
    weather.name="get_weather";
    weather.description="Get the current weather of a city";
    weather.parametersSchema={{"type", "object"}, {"properties", {{"city", {{"type", "string"}}}}}, {"required", {"city"}}};
    CompletionRequest call=question;
    call.messages={{"user", "What is the weather in Paris right now?"}};
    call.tools=std::vector<ToolDefinition>{weather};
    std::shared_ptr<InferenceJob> called=schedule(call);
    ASSERT_EQ(called->result, ErrorCode::Success)<<called->errorDetail;
    std::cout<<"GPTOSS tool call: "<<(called->reply.toolCalls.empty()?std::string("none"):called->reply.toolCalls[0].arguments.dump())<<std::endl;
    ASSERT_EQ(called->reply.toolCalls.size(), 1u)<<called->resultText;
    EXPECT_EQ(called->reply.toolCalls[0].name, "get_weather");
    EXPECT_EQ(called->reply.toolCalls[0].arguments.value("city", std::string()).find("Paris"), 0u);
    EXPECT_FALSE(called->reply.reasoningContent.empty());
    EXPECT_EQ(called->finishReason, "tool_calls");
}

} // namespace arbiterAI

