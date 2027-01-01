/**
 * @file sherpaOnnxProviderTests.cpp
 * @brief Unit tests for the sherpa-onnx speech-to-text provider.
 *
 * Only compiled when ARBITERAI_ENABLE_SHERPA is on. RealCpuInference requires
 * SHERPA_MODEL_DIR to name the identified NeMo CTC small fixture documented in
 * docs/sherpa-onnx-stack-evidence.md; deterministic tests need no model.
 */

#include "arbiterAI/providers/sherpaOnnx.h"
#include "arbiterAI/modelManager.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>

namespace arbiterAI
{

class SherpaOnnxProviderTest : public ::testing::Test
{
protected:
    SherpaOnnx provider;
    ModelInfo model;

    void SetUp() override
    {
        model.model="sherpa-stt";
        model.provider="sherpa-onnx";
        model.mode=modes::Transcription;
    }
};

// sherpa-onnx here is STT-only: text methods must report NotImplemented.
TEST_F(SherpaOnnxProviderTest, TextMethodsNotImplemented)
{
    CompletionRequest creq;
    CompletionResponse cresp;
    EXPECT_EQ(provider.completion(creq, model, cresp), ErrorCode::NotImplemented);

    EmbeddingRequest ereq;
    EmbeddingResponse eresp;
    EXPECT_EQ(provider.getEmbeddings(ereq, eresp), ErrorCode::NotImplemented);
}

// A valid 16 kHz mono WAV with no sherpa_options → decode ok, then ModelLoadError
// (no recognizer can be built).
TEST_F(SherpaOnnxProviderTest, MissingConfigReportsModelLoadError)
{
    // 0.1s of silence, 16 kHz mono 16-bit
    std::vector<uint8_t> wav;
    auto put32=[&](uint32_t v){ for(int i=0;i<4;++i) wav.push_back(uint8_t((v>>(8*i))&0xFF)); };
    auto put16=[&](uint16_t v){ for(int i=0;i<2;++i) wav.push_back(uint8_t((v>>(8*i))&0xFF)); };
    auto put=[&](const char*s){ wav.insert(wav.end(), s, s+4); };
    const uint32_t n=1600, dataBytes=n*2;
    put("RIFF"); put32(36+dataBytes); put("WAVE");
    put("fmt "); put32(16); put16(1); put16(1); put32(16000); put32(32000); put16(2); put16(16);
    put("data"); put32(dataBytes);
    for(uint32_t i=0;i<n;++i) put16(0);

    AudioTranscriptionRequest req;
    req.model=model.model;
    req.audio=wav;

    AudioTranscriptionResponse resp;
    EXPECT_EQ(provider.transcribe(req, model, resp), ErrorCode::ModelLoadError);
}

// Non-WAV bytes are rejected before touching the model.
TEST_F(SherpaOnnxProviderTest, RejectsNonWav)
{
    AudioTranscriptionRequest req;
    req.model=model.model;
    req.audio={'n','o','p','e'};

    AudioTranscriptionResponse resp;
    EXPECT_EQ(provider.transcribe(req, model, resp), ErrorCode::InvalidRequest);
}

TEST_F(SherpaOnnxProviderTest, RealCpuInference)
{
    const char *modelDir=std::getenv("SHERPA_MODEL_DIR");
    if(!modelDir || !*modelDir)
        GTEST_SKIP() << "Set SHERPA_MODEL_DIR to the documented NeMo CTC small fixture";

    const std::filesystem::path root=std::filesystem::absolute(modelDir);
    ASSERT_TRUE(std::filesystem::is_regular_file(root/"model.int8.onnx"));
    ASSERT_TRUE(std::filesystem::is_regular_file(root/"tokens.txt"));
    std::ifstream audio(root/"test_wavs"/"0.wav", std::ios::binary);
    ASSERT_TRUE(audio.is_open());
    AudioTranscriptionRequest req;
    req.model=model.model;
    req.audio=std::vector<uint8_t>(std::istreambuf_iterator<char>(audio),
        std::istreambuf_iterator<char>());
    ASSERT_FALSE(req.audio.empty());
    model.sherpaOptions={
        {"model_type", "nemo_ctc"},
        {"tokens", (root/"tokens.txt").string()},
        {"num_threads", 2},
        {"nemo_ctc", {{"model", (root/"model.int8.onnx").string()}}}
    };

    AudioTranscriptionResponse resp;
    ASSERT_EQ(provider.transcribe(req, model, resp), ErrorCode::Success);
    std::string text=resp.text;
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    EXPECT_NE(text.find("THE YELLOW LAMPS WOULD LIGHT UP HERE AND THERE"), std::string::npos)
        << "Actual transcription: " << resp.text;
    EXPECT_NE(text.find("THE SQUALID QUARTER OF THE"), std::string::npos)
        << "Actual transcription: " << resp.text;
    EXPECT_EQ(resp.provider, "sherpa-onnx");
    EXPECT_EQ(resp.model, model.model);
    EXPECT_GT(resp.duration, 1.0);
    ASSERT_EQ(resp.segments.size(), 1u);
    EXPECT_EQ(resp.segments.front().text, resp.text);
    std::cout << "CPU Sherpa transcription (" << resp.duration << "s): " << resp.text << "\n";
}

} // namespace arbiterAI
