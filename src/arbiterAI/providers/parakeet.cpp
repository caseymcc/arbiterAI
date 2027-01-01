#include "arbiterAI/providers/parakeet.h"

#include "arbiterAI/providers/ggmlDevice.h"
#include "arbiterAI/wavAudio.h"

#include <parakeet_capi.h>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <limits>

namespace arbiterAI
{
namespace
{

constexpr int SampleRate=16000;
constexpr size_t MaxPart=60*SampleRate;
constexpr size_t CutWindow=15*SampleRate; ///< A part is cut within its last 15 s
constexpr size_t QuietSpan=SampleRate/5;
constexpr size_t MinSamples=SampleRate/10;
constexpr size_t PaddedSamples=SampleRate; ///< The models invent words for shorter clips

bool onGpu()
{
    const char *device=std::getenv("PARAKEET_DEVICE");
    const std::string name=device ? device : "";

    return name!="cpu" && name!="CPU" && hasGgmlGpu();
}

bool endsSentence(const std::string &word)
{
    return !word.empty() && (word.back()=='.' || word.back()=='?' || word.back()=='!');
}

} // namespace

Parakeet::Parakeet()
    : BaseProvider("parakeet")
{
}

Parakeet::~Parakeet()
{
    std::lock_guard<std::mutex> lock(m_mutex);

    unload();
}

ErrorCode Parakeet::completion(const CompletionRequest &request,
    const ModelInfo &model,
    CompletionResponse &response)
{
    return ErrorCode::NotImplemented;
}

ErrorCode Parakeet::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback)
{
    return ErrorCode::NotImplemented;
}

ErrorCode Parakeet::getEmbeddings(const EmbeddingRequest &request,
    EmbeddingResponse &response)
{
    return ErrorCode::NotImplemented;
}

std::vector<size_t> Parakeet::findParts(const std::vector<float> &samples)
{
    constexpr size_t Step=QuietSpan/4;
    std::vector<size_t> ends;
    size_t begin=0;

    while(samples.size()-begin>MaxPart)
    {
        const size_t limit=begin+MaxPart;
        size_t cut=limit;
        double quietest=std::numeric_limits<double>::max();

        for(size_t start=limit-CutWindow; start+QuietSpan<=limit; start+=Step)
        {
            double energy=0.0;

            for(size_t i=start; i<start+QuietSpan; ++i)
            {
                energy+=static_cast<double>(samples[i])*samples[i];
            }
            if(energy<quietest)
            {
                quietest=energy;
                cut=start+QuietSpan/2;
            }
        }
        ends.push_back(cut);
        begin=cut;
    }
    if(begin<samples.size())
    {
        ends.push_back(samples.size());
    }
    return ends;
}

std::string Parakeet::findModel(const ModelInfo &model)
{
    const std::string path=resolveDownloadableModelFile(model);
    std::error_code error;

    if(path.empty() || !std::filesystem::exists(path, error))
    {
        spdlog::warn("parakeet provider: no model file for '{}' ('{}')", model.model, path);
        return {};
    }
    return path;
}

ErrorCode Parakeet::loadModel(const ModelInfo &model)
{
    const std::string path=findModel(model);

    if(path.empty())
    {
        return ErrorCode::ModelNotFound;
    }

    std::lock_guard<std::mutex> lock(m_mutex);

    return load(model, path);
}

void Parakeet::unload()
{
    if(m_context)
    {
        parakeet_capi_free(m_context);
        m_context=nullptr;
        notifyModelReleased(m_loadedModelName);
    }
    m_loadedPath.clear();
    m_loadedModelName.clear();
}

ErrorCode Parakeet::load(const ModelInfo &model, const std::string &path)
{
    if(m_context && m_loadedPath==path)
    {
        return ErrorCode::Success;
    }
    unload();
    m_context=parakeet_capi_load(path.c_str());
    if(!m_context)
    {
        spdlog::warn("parakeet provider: loading '{}' failed: {}", path, parakeet_capi_load_error());
        return ErrorCode::ModelLoadError;
    }

    std::error_code error;
    const uintmax_t bytes=std::filesystem::file_size(path, error);
    const int sizeMb=error ? 0 : static_cast<int>(bytes/(1024*1024));
    const bool gpu=onGpu();

    m_loadedPath=path;
    m_loadedModelName=model.model;
    notifyModelLoaded(model.model, gpu ? 0 : sizeMb, gpu ? sizeMb : 0);
    return ErrorCode::Success;
}

ErrorCode Parakeet::transcribePart(const float *samples, size_t count, double offset,
    bool wantWords, AudioTranscriptionResponse &response)
{
    const int length=static_cast<int>(count);
    char *result=parakeet_capi_transcribe_pcm_batch_json(m_context, samples, &length, 1, SampleRate, 0);

    if(!result)
    {
        spdlog::warn("parakeet provider: transcription failed: {}", parakeet_capi_last_error(m_context));
        return ErrorCode::GenerationError;
    }

    const nlohmann::json clips=nlohmann::json::parse(result, nullptr, false);

    parakeet_capi_free_string(result);
    if(!clips.is_array() || clips.size()!=1 || !clips[0].is_object())
    {
        spdlog::warn("parakeet provider: unexpected result from the engine");
        return ErrorCode::GenerationError;
    }

    const std::string text=clips[0].value("text", std::string());

    if(text.empty())
    {
        return ErrorCode::Success;
    }
    response.text+=(response.text.empty() ? "" : " ")+text;

    bool open=false;

    for(const nlohmann::json &item:clips[0].value("words", nlohmann::json::array()))
    {
        TranscriptionWord word;

        word.word=item.value("w", std::string());
        word.start=offset+item.value("start", 0.0);
        word.end=offset+item.value("end", 0.0);
        if(!open)
        {
            TranscriptionSegment segment;

            segment.id=static_cast<int>(response.segments.size());
            segment.start=word.start;
            response.segments.push_back(segment);
        }

        TranscriptionSegment &segment=response.segments.back();

        segment.text+=(segment.text.empty() ? "" : " ")+word.word;
        segment.end=word.end;
        open=!endsSentence(word.word);
        if(wantWords)
        {
            segment.words.push_back(word);
        }
    }
    return ErrorCode::Success;
}

ErrorCode Parakeet::transcribe(const AudioTranscriptionRequest &request,
    const ModelInfo &model,
    AudioTranscriptionResponse &response)
{
    const std::string path=findModel(model);

    if(path.empty())
    {
        return ErrorCode::ModelNotFound;
    }

    std::vector<float> samples;
    std::string reason;
    double duration=0.0;

    if(!decodeWav(request.audio, SampleRate, samples, reason))
    {
        spdlog::warn("parakeet provider: {}", reason);
        return ErrorCode::InvalidRequest;
    }
    duration=static_cast<double>(samples.size())/SampleRate;
    if(samples.size()>=MinSamples && samples.size()<PaddedSamples)
    {
        samples.resize(PaddedSamples);
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    ErrorCode result=load(model, path);

    if(result!=ErrorCode::Success)
    {
        return result;
    }

    size_t begin=0;

    for(size_t end:findParts(samples))
    {
        if(end-begin>=MinSamples)
        {
            result=transcribePart(samples.data()+begin, end-begin, static_cast<double>(begin)/SampleRate,
                request.wordTimestamps.value_or(false), response);
            if(result!=ErrorCode::Success)
            {
                return result;
            }
        }
        begin=end;
    }

    response.model=model.model;
    response.provider="parakeet";
    response.duration=duration;
    return ErrorCode::Success;
}

} // namespace arbiterAI
