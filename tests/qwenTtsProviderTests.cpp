/**
 * @file qwenTtsProviderTests.cpp
 * @brief Unit tests for the local Qwen3-TTS provider (qwentts.cpp).
 *
 * The end-to-end test runs the engine. It skips unless QWEN_TTS_MODEL_PATH is a base
 * talker GGUF with its codec beside it, QWEN_TTS_CLIP_PATH a 16-bit WAV of one
 * speaker and QWEN_TTS_CLIP_TEXT the words of that clip. With QWEN_TTS_OUTPUT_PATH
 * the cloned speech is written there, to listen to or transcribe.
 */

#include "arbiterAI/providers/qwenTts.h"
#include "arbiterAI/wavAudio.h"
#include "configTestSupport.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>

namespace arbiterAI
{
namespace
{

void writeText(const std::filesystem::path &path, const std::string &text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary)<<text;
}

std::vector<uint8_t> silence(double seconds)
{
    const std::vector<float> samples(static_cast<size_t>(seconds*24000));

    return encodeWav(samples.data(), samples.size(), 24000);
}

} // namespace

class QwenTtsProviderTest: public ::testing::Test {
protected:
    void SetUp() override
    {
        directory=test::configTestRoot()/"qwenTts";
        writeText(directory/"talker.gguf", "not a model");
        model.model="qwen-tts-local";
        model.provider="qwen-tts";
        model.mode=modes::Speech;
        model.filePath=(directory/"talker.gguf").string();
    }

    std::filesystem::path directory;
    QwenTts provider;
    ModelInfo model;
};

TEST_F(QwenTtsProviderTest, TextMethodsNotImplemented)
{
    CompletionResponse completion;
    EmbeddingResponse embedding;

    EXPECT_EQ(provider.completion({}, model, completion), ErrorCode::NotImplemented);
    EXPECT_EQ(provider.getEmbeddings({}, embedding), ErrorCode::NotImplemented);
}

TEST_F(QwenTtsProviderTest, MissingFilesReported)
{
    SpeechRequest request;
    SpeechResponse response;

    request.input="hello";
    // talker without a codec
    EXPECT_EQ(provider.synthesizeSpeech(request, model, response), ErrorCode::ModelNotFound);
    model.filePath=(directory/"absent.gguf").string();
    EXPECT_EQ(provider.synthesizeSpeech(request, model, response), ErrorCode::ModelNotFound);
}

TEST_F(QwenTtsProviderTest, UnreadableModelIsALoadError)
{
    SpeechRequest request;
    SpeechResponse response;

    request.input="hello";
    writeText(directory/"qwen-tokenizer-12hz-Q8_0.gguf", "not a model");
    EXPECT_EQ(provider.synthesizeSpeech(request, model, response), ErrorCode::ModelLoadError);
}

TEST_F(QwenTtsProviderTest, FindsTheConfiguredCodecBeforeAnyOther)
{
    const std::string talker=model.filePath.value();

    EXPECT_EQ(QwenTts::findCodec(model, talker), "");
    writeText(directory/"tokenizer.gguf", "VibeVoice's");
    EXPECT_EQ(QwenTts::findCodec(model, talker), "");
    writeText(directory/"qwen-tokenizer-12hz-F32.gguf", "x");
    writeText(directory/"qwen-tokenizer-12hz-Q8_0.gguf", "x");
    EXPECT_EQ(QwenTts::findCodec(model, talker), (directory/"qwen-tokenizer-12hz-F32.gguf").string());

    model.variants.resize(1);
    model.variants[0].files={{"", "", "talker.gguf"}, {"", "", "qwen-tokenizer-12hz-Q8_0.gguf"}};
    EXPECT_EQ(QwenTts::findCodec(model, talker), (directory/"qwen-tokenizer-12hz-Q8_0.gguf").string());
}

TEST_F(QwenTtsProviderTest, VoiceNamesCannotLeaveTheVoicesDirectory)
{
    EXPECT_TRUE(QwenTts::isValidVoiceName("casey_2-b"));
    for(const std::string &name:{std::string(), std::string("../talker"), std::string("a/b"), std::string("a.b"),
        std::string("a b"), std::string("\xC3\xA9"), std::string("a\0b", 3), std::string(65, 'a')})
    {
        SCOPED_TRACE(name);

        VoiceRequest request;
        VoiceInfo voice;

        request.name=name;
        request.audio=silence(2.0);
        EXPECT_FALSE(QwenTts::isValidVoiceName(name));
        EXPECT_EQ(provider.createVoice(request, model, voice), ErrorCode::InvalidRequest);
        EXPECT_EQ(provider.deleteVoice(name, model), ErrorCode::InvalidRequest);
    }
    EXPECT_TRUE(std::filesystem::exists(directory/"talker.gguf"));
}

TEST_F(QwenTtsProviderTest, UnusableClipsAreRejectedAndNotSaved)
{
    for(const std::vector<uint8_t> &audio:{std::vector<uint8_t>{1, 2, 3}, silence(0.5), silence(61.0)})
    {
        VoiceRequest request;
        VoiceInfo voice;

        request.name="casey";
        request.audio=audio;
        EXPECT_EQ(provider.createVoice(request, model, voice), ErrorCode::InvalidRequest);
    }
    EXPECT_FALSE(std::filesystem::exists(directory/"voices"));
}

TEST_F(QwenTtsProviderTest, ListsAndDeletesSavedVoices)
{
    std::vector<VoiceInfo> voices;

    EXPECT_EQ(provider.listVoices(model, voices), ErrorCode::Success);
    EXPECT_TRUE(voices.empty());

    writeText(directory/"voices/zoe.wav", "x");
    writeText(directory/"voices/casey.wav", "x");
    writeText(directory/"voices/casey.txt", "hello there\n");
    writeText(directory/"voices/casey.wav.tmp", "x");
    ASSERT_EQ(provider.listVoices(model, voices), ErrorCode::Success);
    ASSERT_EQ(voices.size(), 2u);
    EXPECT_EQ(voices[0].name, "casey");
    EXPECT_EQ(voices[0].transcript, "hello there");
    EXPECT_TRUE(voices[0].cloned);
    EXPECT_EQ(voices[1].name, "zoe");
    EXPECT_EQ(voices[1].transcript, "");

    EXPECT_EQ(provider.deleteVoice("casey", model), ErrorCode::Success);
    EXPECT_FALSE(std::filesystem::exists(directory/"voices/casey.wav"));
    EXPECT_FALSE(std::filesystem::exists(directory/"voices/casey.txt"));
    EXPECT_EQ(provider.deleteVoice("casey", model), ErrorCode::InvalidRequest);
}

TEST_F(QwenTtsProviderTest, SpeechLengthIsBounded)
{
    EXPECT_EQ(QwenTts::maxFrames("hello"), 150);
    EXPECT_EQ(QwenTts::maxFrames(std::string(100000, 'a')), 2048);
}

TEST_F(QwenTtsProviderTest, ClonesAVoiceThatSurvivesARestart)
{
    const char *talker=std::getenv("QWEN_TTS_MODEL_PATH");
    const char *clip=std::getenv("QWEN_TTS_CLIP_PATH");
    const char *text=std::getenv("QWEN_TTS_CLIP_TEXT");

    if(!talker || !clip || !text)
    {
        GTEST_SKIP()<<"QWEN_TTS_MODEL_PATH, QWEN_TTS_CLIP_PATH or QWEN_TTS_CLIP_TEXT not set";
    }

    // Links keep the voices this test saves out of the real model directory.
    const std::string codec=QwenTts::findCodec(model, talker);

    ASSERT_FALSE(codec.empty());
    std::filesystem::remove(directory/"talker.gguf");
    std::filesystem::create_symlink(talker, directory/"talker.gguf");
    std::filesystem::create_symlink(codec, directory/"codec.gguf");

    std::ifstream file(clip, std::ios::binary);
    VoiceRequest voiceRequest;
    VoiceInfo voice;

    voiceRequest.name="clone";
    voiceRequest.audio.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    voiceRequest.transcript=text;

    SpeechRequest request;
    SpeechResponse response;

    request.input="The quick brown fox jumps over the lazy dog, and then it goes home.";
    request.voice="clone";
    {
        QwenTts first;

        EXPECT_EQ(first.synthesizeSpeech(request, model, response), ErrorCode::InvalidRequest);
        ASSERT_EQ(first.createVoice(voiceRequest, model, voice), ErrorCode::Success);
        EXPECT_EQ(voice.name, "clone");
        ASSERT_EQ(first.synthesizeSpeech(request, model, response), ErrorCode::Success);
    }

    for(const std::string &label:{"first", "repeated"})
    {
        const std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();

        ASSERT_EQ(provider.synthesizeSpeech(request, model, response), ErrorCode::Success);

        const double elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
        std::vector<float> samples;
        std::string error;

        ASSERT_TRUE(decodeWav(response.audio, 24000, samples, error))<<error;

        const double seconds=samples.size()/24000.0;

        std::cout<<label<<" request: "<<seconds<<" s of speech in "<<elapsed<<" s\n";
        EXPECT_GT(seconds, 2.0);
        EXPECT_LT(seconds, 15.0);
        EXPECT_EQ(response.format, "wav");
        EXPECT_EQ(response.provider, "qwen-tts");
    }
    if(const char *output=std::getenv("QWEN_TTS_OUTPUT_PATH"))
    {
        std::ofstream(output, std::ios::binary).write(
            reinterpret_cast<const char *>(response.audio.data()), static_cast<std::streamsize>(response.audio.size()));
    }

    request.responseFormat="pcm";
    ASSERT_EQ(provider.synthesizeSpeech(request, model, response), ErrorCode::Success);
    EXPECT_EQ(response.format, "pcm");
    EXPECT_NE(std::string(response.audio.begin(), response.audio.begin()+4), "RIFF");
}

} // namespace arbiterAI
