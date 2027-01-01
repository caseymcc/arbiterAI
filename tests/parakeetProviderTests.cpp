/**
 * @file parakeetProviderTests.cpp
 * @brief Unit tests for the local Parakeet speech-to-text provider (parakeet.cpp).
 *
 * The end-to-end test runs the engine. It skips unless PARAKEET_MODEL_PATH is a
 * Parakeet GGUF, PARAKEET_AUDIO_PATH a 16-bit WAV of up to a minute and
 * PARAKEET_AUDIO_TEXT the transcript the model gives for it.
 */

#include "arbiterAI/providers/parakeet.h"
#include "arbiterAI/wavAudio.h"
#include "configTestSupport.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>

namespace arbiterAI
{
namespace
{

constexpr int Rate=16000;

std::vector<uint8_t> silence(double seconds)
{
    const std::vector<float> samples(static_cast<size_t>(seconds*Rate));

    return encodeWav(samples.data(), samples.size(), Rate);
}

} // namespace

class ParakeetProviderTest: public ::testing::Test {
protected:
    void SetUp() override
    {
        const std::filesystem::path directory=test::configTestRoot()/"parakeet";

        std::filesystem::create_directories(directory);
        model.model="parakeet-local";
        model.provider="parakeet";
        model.mode=modes::Transcription;
        model.filePath=(directory/"model.gguf").string();
        std::ofstream(model.filePath.value())<<"not a model";
    }

    Parakeet provider;
    ModelInfo model;
    AudioTranscriptionRequest request;
    AudioTranscriptionResponse response;
};

TEST_F(ParakeetProviderTest, TextMethodsNotImplemented)
{
    CompletionResponse completion;
    EmbeddingResponse embedding;

    EXPECT_EQ(provider.completion({}, model, completion), ErrorCode::NotImplemented);
    EXPECT_EQ(provider.getEmbeddings({}, embedding), ErrorCode::NotImplemented);
}

TEST_F(ParakeetProviderTest, ReportsWhatIsWrong)
{
    request.audio={1, 2, 3};
    EXPECT_EQ(provider.transcribe(request, model, response), ErrorCode::InvalidRequest);
    request.audio=silence(1.0);
    EXPECT_EQ(provider.transcribe(request, model, response), ErrorCode::ModelLoadError);
    EXPECT_EQ(provider.loadModel(model), ErrorCode::ModelLoadError);
    model.filePath="/nonexistent/model.gguf";
    EXPECT_EQ(provider.loadModel(model), ErrorCode::ModelNotFound);
    EXPECT_EQ(provider.transcribe(request, model, response), ErrorCode::ModelNotFound);
}

TEST_F(ParakeetProviderTest, LongAudioIsCutWhereItIsQuiet)
{
    std::vector<float> samples(150*Rate);

    for(size_t i=0; i<samples.size(); ++i)
    {
        samples[i]=0.3f*std::sin(0.1f*static_cast<float>(i));
    }
    // a pause too early to use, and one in the last 15 s of the first minute
    std::fill(samples.begin()+30*Rate, samples.begin()+31*Rate, 0.0f);
    std::fill(samples.begin()+50*Rate, samples.begin()+51*Rate, 0.0f);

    const std::vector<size_t> ends=Parakeet::findParts(samples);

    ASSERT_EQ(ends.size(), 3u);
    EXPECT_GE(ends[0], 50u*Rate);
    EXPECT_LE(ends[0], 51u*Rate);
    EXPECT_EQ(ends.back(), samples.size());
    for(size_t i=0, begin=0; i<ends.size(); begin=ends[i++])
    {
        EXPECT_GT(ends[i], begin);
        EXPECT_LE(ends[i]-begin, 60u*Rate);
    }

    EXPECT_EQ(Parakeet::findParts(std::vector<float>(60*Rate)), std::vector<size_t>{60u*Rate});
    EXPECT_TRUE(Parakeet::findParts({}).empty());
}

TEST_F(ParakeetProviderTest, TranscribesShortLongAndSilentAudio)
{
    const char *path=std::getenv("PARAKEET_MODEL_PATH");
    const char *audio=std::getenv("PARAKEET_AUDIO_PATH");
    const char *text=std::getenv("PARAKEET_AUDIO_TEXT");

    if(!path || !audio || !text)
    {
        GTEST_SKIP()<<"PARAKEET_MODEL_PATH, PARAKEET_AUDIO_PATH or PARAKEET_AUDIO_TEXT not set";
    }

    std::ifstream file(audio, std::ios::binary);

    model.filePath=path;
    request.audio.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    request.wordTimestamps=true;
    EXPECT_EQ(provider.loadModel(model), ErrorCode::Success);
    for(int i=0; i<3; ++i)
    {
        response={};

        const std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();

        ASSERT_EQ(provider.transcribe(request, model, response), ErrorCode::Success);
        std::cout<<"request "<<i+1<<": "<<response.duration<<" s of audio in "
            <<std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count()<<" s\n";
        EXPECT_EQ(response.text, text);
    }
    ASSERT_FALSE(response.segments.empty());
    ASSERT_FALSE(response.segments[0].words.empty());
    EXPECT_LE(response.segments.back().end, response.duration+0.1);

    // the same speech before and after a pause of more than a minute
    std::vector<float> samples;
    std::string error;

    ASSERT_TRUE(decodeWav(request.audio, Rate, samples, error));

    std::vector<float> spaced=samples;

    spaced.resize(samples.size()+70*Rate);
    spaced.insert(spaced.end(), samples.begin(), samples.end());

    AudioTranscriptionResponse longer;

    request.audio=encodeWav(spaced.data(), spaced.size(), Rate);
    ASSERT_EQ(provider.transcribe(request, model, longer), ErrorCode::Success);
    EXPECT_EQ(longer.text, std::string(text)+" "+text);
    ASSERT_EQ(longer.segments.size(), 2*response.segments.size());
    EXPECT_NEAR(longer.segments[response.segments.size()].start-response.segments[0].start,
        response.duration+70.0, 0.25);

    for(double seconds:{0.0, 0.05, 0.1, 0.3, 2.0})
    {
        SCOPED_TRACE(seconds);

        AudioTranscriptionResponse quiet;

        request.audio=silence(seconds);

        const ErrorCode result=provider.transcribe(request, model, quiet);

        EXPECT_TRUE(result==ErrorCode::Success || (seconds==0.0 && result==ErrorCode::InvalidRequest));
        EXPECT_EQ(quiet.text, "");
    }
}

} // namespace arbiterAI
