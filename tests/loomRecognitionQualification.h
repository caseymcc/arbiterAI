#ifndef _ARBITERAI_LOOMRECOGNITIONQUALIFICATION_H_
#define _ARBITERAI_LOOMRECOGNITIONQUALIFICATION_H_

#include <arbiterAI/arbiterAI.h>
#include <arbiterAI/modelManager.h>
#include <arbiterAI/telemetryCollector.h>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace arbiterAI
{
namespace test
{
inline void recognitionRequire(bool condition, const std::string &message)
{
    if(!condition) throw std::runtime_error(message);
}

inline std::vector<uint8_t> loomRecognitionWave(const std::vector<uint8_t> &pcm)
{
    std::vector<uint8_t> bytes;
    auto tag=[&](const char *s) { bytes.insert(bytes.end(), s, s+4); };
    auto integer=[&](uint32_t value, int count)
    { for(int i=0; i < count; ++i) bytes.push_back((value >> (8*i)) & 255); };
    tag("RIFF"); integer(36 + pcm.size(), 4); tag("WAVE");
    tag("fmt "); integer(16, 4); integer(1, 2); integer(1, 2);
    integer(16000, 4); integer(32000, 4); integer(2, 2); integer(16, 2);
    tag("data"); integer(pcm.size(), 4);
    bytes.insert(bytes.end(), pcm.begin(), pcm.end());
    return bytes;
}

// Shared by the isolated opt-in fixture and the installed C++17 consumer.
inline void qualifyLoomRecognition(ArbiterAI &ai, const std::filesystem::path &package,
    const std::filesystem::path &referencePath)
{
    std::ifstream referenceFile(referencePath);
    const nlohmann::json reference=nlohmann::json::parse(referenceFile);
    std::ifstream recording(referencePath.parent_path()/reference.at("audio").at("path").get<std::string>(), std::ios::binary);
    const std::vector<uint8_t> pcm((std::istreambuf_iterator<char>(recording)), {});
    recognitionRequire(pcm.size() == reference.at("audio").at("byte_length") && pcm.size() == 122880 &&
        reference.at("audio").at("frames") == 61440, "missing or mismatched reference recording");
    const std::string expected=reference.at("transcript").at("text").get<std::string>();
    ModelInfo model;
    model.model="loom-recognition-qualification";
    model.provider="loom";
    model.mode="transcription";
    LoomOptions options;
    options.packagePath=std::filesystem::absolute(package).string();
    options.cardPath="model.json";
    options.service="transcription";
    options.preset="streaming";
    options.variant="original";
    options.programs="source";
    options.device="amdgpu://0";
    options.bounds={512, 1, 1, 1, 4, 4, 2048};
    model.loomOptions=options;
    std::string error;
    recognitionRequire(ModelManager::instance().addModelFromJson(ModelManager::modelInfoToJson(model), error), error);
    AudioTranscriptionRequest request;
    request.model=model.model;
    request.audio=pcm;
    request.filename="short.pcm";
    AudioTranscriptionResponse response;
    for(int cycle=0; cycle < 2; ++cycle)
    {
        request.audio=pcm; request.filename="short.pcm";
        request.language.reset(); request.responseFormat.reset();
        recognitionRequire(ai.transcribe(request, response) == ErrorCode::Success, "native PCM reference call failed");
        std::cout<<"recognition cycle="<<cycle<<" text="<<response.text<<" duration="<<response.duration<<'\n';
        recognitionRequire(response.text == expected, "reference transcript mismatch: expected '" + expected + "', got '" + response.text + "'");
        recognitionRequire(response.duration == 3.84 && response.model == model.model && response.provider == "loom" &&
            response.segments.empty() && response.language.empty(), "recognition clock/metadata contract mismatch");
        request.audio=loomRecognitionWave(pcm); request.filename="short.wav";
        request.language="en"; request.responseFormat="text"; request.temperature=0;
        recognitionRequire(ai.transcribe(request, response) == ErrorCode::Success && response.text == expected && response.duration == 3.84,
            "WAV conversion/reference mismatch");
        request.audio.assign(642, 0); request.filename="tail.pcm";
        recognitionRequire(ai.transcribe(request, response) == ErrorCode::Success && response.duration == 321.0/16000,
            "non-quantum input EOF failed or input clock padded");
        request.audio.assign(655360*2, 0);
        recognitionRequire(ai.transcribe(request, response) == ErrorCode::Success && response.duration == 40.96,
            "exact source sample-limit input failed or input clock changed");
        request.audio=pcm; request.language="fr";
        recognitionRequire(ai.transcribe(request, response) == ErrorCode::InvalidRequest && response.text.empty(),
            "unsupported language was admitted");
        request.language="en";
        request.audio.resize(655361*2);
        recognitionRequire(ai.transcribe(request, response) == ErrorCode::InvalidRequest, "over-duration recording was admitted");
        request.audio=pcm;
        recognitionRequire(ai.transcribe(request, response) == ErrorCode::Success && response.text == expected,
            "reference replay after rejected input failed");
        recognitionRequire(ai.getLoadedModels().size() == 1, "successful native recognition residency unreported");
        recognitionRequire(ai.unloadModel(model.model) == ErrorCode::Success && ai.getLoadedModels().empty(),
            "native recognition retirement/report removal failed");
    }
    model.loomOptions->device="amdgpu://999";
    recognitionRequire(ModelManager::instance().updateModelFromJson(ModelManager::modelInfoToJson(model), error), error);
    recognitionRequire(ai.transcribe(request, response) != ErrorCode::Success && ai.getLoadedModels().empty(),
        "unavailable GPU selected successfully or left a loaded report");
    model.loomOptions->device="amdgpu://0";
    recognitionRequire(ModelManager::instance().updateModelFromJson(ModelManager::modelInfoToJson(model), error), error);
    recognitionRequire(ai.transcribe(request, response) == ErrorCode::Success && response.text == expected,
        "recovery after unavailable GPU failed");
    recognitionRequire(ai.unloadModel(model.model) == ErrorCode::Success && ai.getLoadedModels().empty(), "final native retirement failed");
}
}
}
#endif
