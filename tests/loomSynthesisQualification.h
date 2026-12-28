#ifndef _ARBITERAI_LOOMSYNTHESISQUALIFICATION_H_
#define _ARBITERAI_LOOMSYNTHESISQUALIFICATION_H_

#include <arbiterAI/arbiterAI.h>
#include <arbiterAI/modelManager.h>
#include <arbiterAI/telemetryCollector.h>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace arbiterAI
{
namespace test
{
inline void synthesisRequire(bool condition, const std::string &message)
{
    if(!condition) throw std::runtime_error(message);
}

// Independent RIFF/PCM decoder, deliberately separate from provider encoding.
inline std::vector<uint8_t> synthesisDecode(const SpeechResponse &response)
{
    synthesisRequire(response.format == "wav", "expected declared WAV response");
    const auto &bytes=response.audio;
    auto integer=[&](size_t offset, int count)
    {
        synthesisRequire(offset + count <= bytes.size(), "truncated WAV field");
        uint32_t value=0;
        for(int i=0; i < count; ++i) value|=static_cast<uint32_t>(bytes[offset+i]) << (8*i);
        return value;
    };
    auto tag=[&](size_t offset, const char *value)
    { return offset + 4 <= bytes.size() && std::equal(bytes.begin()+offset, bytes.begin()+offset+4, value); };
    synthesisRequire(bytes.size() >= 44 && tag(0, "RIFF") && tag(8, "WAVE") && tag(12, "fmt ") &&
        integer(4,4) + 8 == bytes.size() && integer(16,4) == 16 && integer(20,2) == 1 &&
        integer(22,2) == 1 && integer(24,4) == 24000 && integer(28,4) == 48000 &&
        integer(32,2) == 2 && integer(34,2) == 16 && tag(36, "data") &&
        integer(40,4) == bytes.size()-44 && (bytes.size()-44) % 2 == 0, "invalid declared 24kHz mono PCM16 WAV geometry");
    return {bytes.begin()+44, bytes.end()};
}

inline std::string synthesisWords(std::string input)
{
    std::string words;
    for(unsigned char c:input)
    {
        if(std::isalnum(c)) words.push_back(std::tolower(c));
        else if(std::isspace(c) && !words.empty() && words.back() != ' ') words.push_back(' ');
    }
    if(!words.empty() && words.back() == ' ') words.pop_back();
    return words;
}

// Complete native facade exercise shared with the installed C++17 consumer.
// Text references are the publisher preset sentence and a changed sentence;
// intelligibility is measured by a second, independent prepared ASR package.
inline void qualifyLoomSynthesis(ArbiterAI &ai, const std::filesystem::path &package,
    const std::filesystem::path &recognitionPackage)
{
    ModelInfo model;
    model.model="loom-synthesis-qualification"; model.provider="loom"; model.mode="speech";
    LoomOptions options;
    options.packagePath=std::filesystem::absolute(package).string();
    options.cardPath="model.json"; options.service="speech"; options.preset="streaming";
    options.variant="english-three-voices"; options.programs="source"; options.device="amdgpu://0";
    options.bounds={512, 1, 1, 1, 4, 8, 2048};
    model.loomOptions=options;
    std::string error;
    synthesisRequire(ModelManager::instance().addModelFromJson(ModelManager::modelInfoToJson(model), error), error);
    SpeechRequest request;
    request.model=model.model; request.voice="alba";
    request.input="The library is open on Saturday.";
    SpeechResponse response;
    std::vector<std::vector<uint8_t>> utterances;
    for(int cycle=0; cycle < 2; ++cycle)
    {
        request.input="The library is open on Saturday."; request.responseFormat.reset(); request.speed.reset();
        synthesisRequire(ai.synthesizeSpeech(request, response) == ErrorCode::Success, "native stock-voice synthesis failed");
        std::vector<uint8_t> pcm=synthesisDecode(response);
        synthesisRequire(response.model == model.model && response.provider == "loom", "synthesis response identity mismatch");
        const double duration=pcm.size()/48000.0;
        double squared=0, peak=0; size_t clipped=0;
        for(size_t i=0; i < pcm.size(); i+=2)
        {
            const int value=pcm[i] | (static_cast<int>(pcm[i+1]) << 8);
            const double sample=(value >= 32768 ? value - 65536 : value)/32768.0;
            squared+=sample*sample; peak=std::max(peak, std::abs(sample)); clipped+=std::abs(sample) >= 0.999;
        }
        const double rms=std::sqrt(squared/(pcm.size()/2));
        std::cout<<"synthesis cycle="<<cycle<<" frames="<<pcm.size()/2<<" seconds="<<duration
            <<" rms="<<rms<<" peak="<<peak<<" clipped="<<clipped<<'\n';
        synthesisRequire(duration >= 1 && duration <= 8 && rms >= 0.01 && rms <= 0.4 && peak >= 0.05 &&
            clipped < pcm.size()/200, "stock-voice acoustic reference tolerance failed");
        if(cycle == 0) utterances.push_back(pcm);
        else synthesisRequire(pcm == utterances.front(), "seed-zero audio changed after full retirement/reload");
        request.responseFormat="pcm"; request.speed=1;
        synthesisRequire(ai.synthesizeSpeech(request, response) == ErrorCode::Success && response.format == "pcm" &&
            response.audio == pcm, "PCM replay differs from decoded WAV");
        request.voice="alloy";
        synthesisRequire(ai.synthesizeSpeech(request, response) == ErrorCode::InvalidRequest && response.audio.empty(),
            "facade default alloy silently substituted");
        request.voice="jean";
        synthesisRequire(ai.synthesizeSpeech(request, response) == ErrorCode::InvalidRequest, "noncommercial voice admitted");
        request.voice="alba"; request.speed=1.25;
        synthesisRequire(ai.synthesizeSpeech(request, response) == ErrorCode::InvalidRequest, "unsupported speed admitted");
        request.speed=1; request.responseFormat="mp3";
        synthesisRequire(ai.synthesizeSpeech(request, response) == ErrorCode::InvalidRequest, "unsupported codec admitted");
        request.responseFormat="wav";
        request.input.clear();
        for(int i=0; i < 60; ++i) request.input+="word ";
        synthesisRequire(ai.synthesizeSpeech(request, response) == ErrorCode::InvalidRequest && response.audio.empty(),
            "native 50-token unbroken chunk bound was not enforced");
        request.input.clear();
        for(int i=0; i < 4200; ++i) request.input+="a. ";
        synthesisRequire(ai.synthesizeSpeech(request, response) == ErrorCode::InvalidRequest && response.audio.empty(),
            "native 4096-token complete input bound was not enforced");
        request.input="The library is closed on Sunday.";
        synthesisRequire(ai.synthesizeSpeech(request, response) == ErrorCode::Success, "changed-sentence synthesis failed");
        const auto changed=synthesisDecode(response);
        synthesisRequire(changed != pcm, "changing the spoken sentence did not change the audio");
        if(cycle == 0) utterances.push_back(changed);
        else synthesisRequire(changed == utterances[1], "changed sentence replay differs after retirement");
        synthesisRequire(ai.getLoadedModels().size() == 1, "speech residency unreported");
        synthesisRequire(ai.unloadModel(model.model) == ErrorCode::Success && ai.getLoadedModels().empty(),
            "speech native retirement/report removal failed");
    }
    // Sequential residency suffices. Decode then resample 24kHz -> 16kHz using
    // linear interpolation; ASR checks words, not the TTS model's own metadata.
    ModelInfo recognition=model;
    recognition.model="loom-synthesis-asr-check"; recognition.mode="transcription";
    recognition.loomOptions->packagePath=std::filesystem::absolute(recognitionPackage).string();
    recognition.loomOptions->service="transcription"; recognition.loomOptions->variant="original";
    synthesisRequire(ModelManager::instance().addModelFromJson(ModelManager::modelInfoToJson(recognition), error), error);
    for(size_t n=0; n < utterances.size(); ++n)
    {
        const auto &pcm=utterances[n];
        auto sample=[&](size_t index)
        {
            index=std::min(index, pcm.size()/2-1);
            int value=pcm[2*index] | (static_cast<int>(pcm[2*index+1]) << 8);
            return value >= 32768 ? value - 65536 : value;
        };
        AudioTranscriptionRequest audio;
        audio.model=recognition.model; audio.filename="synthesis-quality.pcm";
        for(size_t i=0; i < (pcm.size()/2)*2/3; ++i)
        {
            const size_t source=(i*3)/2;
            const int value=i % 2 ? (sample(source) + sample(source+1))/2 : sample(source);
            audio.audio.push_back(value & 255); audio.audio.push_back((value >> 8) & 255);
        }
        AudioTranscriptionResponse transcript;
        synthesisRequire(ai.transcribe(audio, transcript) == ErrorCode::Success, "native independent intelligibility ASR failed");
        const std::string expected=n == 0 ? "the library is open on saturday" : "the library is closed on sunday";
        std::cout<<"synthesis independent ASR="<<transcript.text<<'\n';
        synthesisRequire(synthesisWords(transcript.text) == expected,
            "synthesis intelligibility mismatch: expected '" + expected + "', got '" + synthesisWords(transcript.text) + "'");
        if(const char *directory=std::getenv("ARBITERAI_LOOM_SYNTHESIS_OUTPUT"))
        {
            std::ofstream file(std::filesystem::path(directory)/("alba-" + std::to_string(n) + ".pcm"), std::ios::binary);
            file.write(reinterpret_cast<const char *>(pcm.data()), pcm.size());
            synthesisRequire(file.good(), "could not save synthesis evidence");
        }
    }
    synthesisRequire(ai.unloadModel(recognition.model) == ErrorCode::Success && ai.getLoadedModels().empty(),
        "quality ASR retirement failed");
    model.loomOptions->device="amdgpu://999";
    synthesisRequire(ModelManager::instance().updateModelFromJson(ModelManager::modelInfoToJson(model), error), error);
    request.responseFormat="wav"; request.input="The library is open on Saturday.";
    synthesisRequire(ai.synthesizeSpeech(request, response) != ErrorCode::Success && ai.getLoadedModels().empty(),
        "unavailable speech device admitted or leaked report");
    model.loomOptions->device="amdgpu://0";
    synthesisRequire(ModelManager::instance().updateModelFromJson(ModelManager::modelInfoToJson(model), error), error);
    synthesisRequire(ai.synthesizeSpeech(request, response) == ErrorCode::Success && synthesisDecode(response) == utterances[0],
        "speech recovery/replay after unavailable device failed");
    synthesisRequire(ai.unloadModel(model.model) == ErrorCode::Success && ai.getLoadedModels().empty(), "final speech retirement failed");
}
}
}
#endif
