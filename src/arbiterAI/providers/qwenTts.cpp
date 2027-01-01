#include "arbiterAI/providers/qwenTts.h"

#include "arbiterAI/providers/ggmlDevice.h"
#include "arbiterAI/wavAudio.h"

#include <qwentts/qwen.h>

#include <spdlog/spdlog.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>

namespace arbiterAI
{
namespace
{

constexpr int SampleRate=24000;
constexpr int SamplesPerFrame=1920;
constexpr double MinVoiceSeconds=1.0;
constexpr double MaxVoiceSeconds=60.0;
const char *const ApiDefaultVoice="alloy";
const char *const DefaultVoice="default";

void forwardLog(qt_log_level level, const char *message, void *)
{
    if(level==QT_LOG_ERROR)
    {
        spdlog::error("qwentts: {}", message);
    }
    else if(level==QT_LOG_WARN)
    {
        spdlog::warn("qwentts: {}", message);
    }
    else
    {
        spdlog::debug("qwentts: {}", message);
    }
}

std::string toLower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool isCodecName(const std::string &filename)
{
    const std::string name=toLower(filename);

    return name.find("tokenizer")!=std::string::npos || name.find("codec")!=std::string::npos;
}

std::filesystem::path voicesDirectory(const std::string &talkerPath)
{
    return std::filesystem::path(talkerPath).parent_path()/"voices";
}

bool readFile(const std::filesystem::path &path, std::vector<uint8_t> &bytes)
{
    std::ifstream file(path, std::ios::binary);

    if(!file)
    {
        return false;
    }
    bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return !file.bad();
}

bool writeFile(const std::filesystem::path &path, const char *data, size_t size)
{
    std::filesystem::path temporary=path;
    std::error_code error;

    temporary+=".tmp";
    {
        std::ofstream file(temporary, std::ios::binary|std::ios::trunc);

        file.write(data, static_cast<std::streamsize>(size));
        file.close();
        if(!file)
        {
            std::filesystem::remove(temporary, error);
            return false;
        }
    }
    std::filesystem::rename(temporary, path, error);
    return !error;
}

std::string readTranscript(const std::filesystem::path &path)
{
    std::vector<uint8_t> bytes;

    if(!readFile(path, bytes))
    {
        return {};
    }

    std::string text(bytes.begin(), bytes.end());
    const size_t last=text.find_last_not_of(" \t\r\n");

    return last==std::string::npos ? std::string() : text.substr(0, last+1);
}

ErrorCode toErrorCode(qt_status status)
{
    switch(status)
    {
        case QT_STATUS_OK:
            return ErrorCode::Success;
        case QT_STATUS_INVALID_PARAMS:
        case QT_STATUS_MODE_INVALID:
            return ErrorCode::InvalidRequest;
        case QT_STATUS_CANCELLED:
            return ErrorCode::Cancelled;
        default:
            return ErrorCode::GenerationError;
    }
}

bool isModelType(const qt_context *context, const char *type)
{
    return std::string(qt_model_type(context))==type;
}

} // namespace

QwenTts::QwenTts()
    : BaseProvider("qwen-tts")
{
    qt_log_set(forwardLog, nullptr);
}

QwenTts::~QwenTts()
{
    std::lock_guard<std::mutex> lock(m_mutex);

    unload();
}

ErrorCode QwenTts::completion(const CompletionRequest &request,
    const ModelInfo &model,
    CompletionResponse &response)
{
    return ErrorCode::NotImplemented;
}

ErrorCode QwenTts::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback)
{
    return ErrorCode::NotImplemented;
}

ErrorCode QwenTts::getEmbeddings(const EmbeddingRequest &request,
    EmbeddingResponse &response)
{
    return ErrorCode::NotImplemented;
}

bool QwenTts::isValidVoiceName(const std::string &name)
{
    return !name.empty() && name.size()<=64
        && std::all_of(name.begin(), name.end(),
            [](unsigned char c) { return c<128 && (std::isalnum(c) || c=='-' || c=='_'); });
}

std::string QwenTts::findCodec(const ModelInfo &model, const std::string &talkerPath)
{
    const std::filesystem::path directory=std::filesystem::path(talkerPath).parent_path();
    std::error_code error;

    if(!model.variants.empty())
    {
        for(const VariantDownload &file:model.variants.front().getAllFiles())
        {
            const std::filesystem::path path=directory/std::filesystem::path(file.filename).filename();

            if(isCodecName(file.filename) && std::filesystem::exists(path, error))
            {
                return path.string();
            }
        }
    }

    std::vector<std::string> candidates;

    for(const std::filesystem::directory_entry &entry:std::filesystem::directory_iterator(directory, error))
    {
        const std::filesystem::path &path=entry.path();

        // VibeVoice's text tokenizer is called tokenizer.gguf
        if(path.extension()==".gguf" && path.filename()!="tokenizer.gguf"
            && isCodecName(path.filename().string()))
        {
            candidates.push_back(path.string());
        }
    }
    return candidates.empty() ? std::string() : *std::min_element(candidates.begin(), candidates.end());
}

int QwenTts::maxFrames(const std::string &text)
{
    constexpr size_t EngineLimit=2048;

    return static_cast<int>(std::min(EngineLimit, 125+text.size()*5));
}

std::string QwenTts::findTalker(const ModelInfo &model)
{
    const std::string path=resolveDownloadableModelFile(model);
    std::error_code error;

    if(path.empty() || !std::filesystem::exists(path, error))
    {
        spdlog::warn("qwen-tts provider: no model file for '{}' ('{}')", model.model, path);
        return {};
    }
    return path;
}

void QwenTts::unload()
{
    if(m_context)
    {
        qt_free(m_context);
        m_context=nullptr;
        notifyModelReleased(m_loadedModelName);
    }
    m_loadedTalker.clear();
    m_loadedModelName.clear();
    m_voices.clear();
}

ErrorCode QwenTts::load(const ModelInfo &model, const std::string &talkerPath)
{
    if(m_context && m_loadedTalker==talkerPath)
    {
        return ErrorCode::Success;
    }

    const std::string codecPath=findCodec(model, talkerPath);

    if(codecPath.empty())
    {
        spdlog::warn("qwen-tts provider: no codec GGUF (qwen-tokenizer-*.gguf) beside '{}'", talkerPath);
        return ErrorCode::ModelNotFound;
    }

    unload();

    qt_init_params params;

    qt_init_default_params(&params);
    params.talker_path=talkerPath.c_str();
    params.codec_path=codecPath.c_str();
    m_context=qt_init(&params);
    if(!m_context)
    {
        spdlog::warn("qwen-tts provider: loading '{}' failed: {}", talkerPath, qt_last_error());
        return ErrorCode::ModelLoadError;
    }
    if(!isModelType(m_context, "base") && !isModelType(m_context, "custom_voice"))
    {
        spdlog::warn("qwen-tts provider: '{}' is a {} model, which is not supported", talkerPath,
            qt_model_type(m_context));
        qt_free(m_context);
        m_context=nullptr;
        return ErrorCode::ModelLoadError;
    }

    std::error_code error;
    const uintmax_t bytes=std::filesystem::file_size(talkerPath, error)
        +std::filesystem::file_size(codecPath, error);

    const int sizeMb=error ? 0 : static_cast<int>(bytes/(1024*1024));
    const bool onGpu=hasGgmlGpu();

    m_loadedTalker=talkerPath;
    m_loadedModelName=model.model;
    notifyModelLoaded(model.model, onGpu ? 0 : sizeMb, onGpu ? sizeMb : 0);
    return ErrorCode::Success;
}

ErrorCode QwenTts::encodeVoice(const std::vector<float> &samples, const std::string &transcript,
    EncodedVoice &voice)
{
    qt_voice_ref reference={};
    const qt_status status=qt_extract_voice_ref(m_context, samples.data(),
        static_cast<int>(samples.size()), &reference);

    if(status!=QT_STATUS_OK)
    {
        spdlog::warn("qwen-tts provider: encoding the voice clip failed: {}", qt_last_error());
        return toErrorCode(status);
    }

    voice.speaker.assign(reference.ref_spk_emb, reference.ref_spk_emb+reference.ref_spk_dim);
    voice.codes.assign(reference.ref_codes,
        reference.ref_codes+static_cast<size_t>(reference.num_codebooks)*reference.ref_T);
    voice.codeFrames=reference.ref_T;
    voice.transcript=transcript;
    qt_voice_ref_free(&reference);
    return ErrorCode::Success;
}

ErrorCode QwenTts::loadVoice(const std::filesystem::path &directory, const std::string &name,
    const EncodedVoice *&voice)
{
    std::map<std::string, EncodedVoice>::const_iterator known=m_voices.find(name);

    if(known==m_voices.end())
    {
        std::vector<uint8_t> bytes;
        std::vector<float> samples;
        std::string error;
        EncodedVoice encoded;

        if(!readFile(directory/(name+".wav"), bytes))
        {
            return ErrorCode::InvalidRequest;
        }
        if(!decodeWav(bytes, SampleRate, samples, error))
        {
            spdlog::warn("qwen-tts provider: voice '{}': {}", name, error);
            return ErrorCode::InvalidRequest;
        }

        const ErrorCode result=encodeVoice(samples, readTranscript(directory/(name+".txt")), encoded);

        if(result!=ErrorCode::Success)
        {
            return result;
        }
        known=m_voices.emplace(name, std::move(encoded)).first;
    }
    voice=&known->second;
    return ErrorCode::Success;
}

ErrorCode QwenTts::loadModel(const ModelInfo &model)
{
    const std::string talkerPath=findTalker(model);

    if(talkerPath.empty())
    {
        return ErrorCode::ModelNotFound;
    }

    std::lock_guard<std::mutex> lock(m_mutex);

    return load(model, talkerPath);
}

ErrorCode QwenTts::synthesizeSpeech(const SpeechRequest &request,
    const ModelInfo &model,
    SpeechResponse &response)
{
    if(request.input.empty())
    {
        return ErrorCode::InvalidRequest;
    }

    const std::string talkerPath=findTalker(model);

    if(talkerPath.empty())
    {
        return ErrorCode::ModelNotFound;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    ErrorCode result=load(model, talkerPath);

    if(result!=ErrorCode::Success)
    {
        return result;
    }

    qt_tts_params params;

    qt_tts_default_params(&params);
    params.text=request.input.c_str();
    params.max_new_tokens=maxFrames(request.input);

    const bool anyVoice=request.voice.empty() || request.voice==ApiDefaultVoice;

    if(isModelType(m_context, "custom_voice"))
    {
        for(int i=0; i<qt_n_speakers(m_context) && !params.speaker; ++i)
        {
            const char *speaker=qt_speaker_name(m_context, i);

            if(anyVoice || toLower(speaker)==toLower(request.voice))
            {
                params.speaker=speaker;
            }
        }
        if(!params.speaker)
        {
            spdlog::warn("qwen-tts provider: '{}' has no speaker '{}'", model.model, request.voice);
            return ErrorCode::InvalidRequest;
        }
    }
    else
    {
        const std::filesystem::path directory=voicesDirectory(talkerPath);
        std::error_code error;
        std::string name=request.voice;

        if(anyVoice && !(isValidVoiceName(name) && std::filesystem::exists(directory/(name+".wav"), error)))
        {
            name=std::filesystem::exists(directory/(std::string(DefaultVoice)+".wav"), error) ? DefaultVoice : "";
        }
        if(!name.empty())
        {
            const EncodedVoice *voice=nullptr;

            result=isValidVoiceName(name) ? loadVoice(directory, name, voice) : ErrorCode::InvalidRequest;
            if(result!=ErrorCode::Success)
            {
                spdlog::warn("qwen-tts provider: voice '{}' is not available", name);
                return result;
            }
            params.ref_spk_emb=voice->speaker.data();
            params.ref_spk_dim=static_cast<int>(voice->speaker.size());
            if(!voice->transcript.empty())
            {
                params.ref_codes=voice->codes.data();
                params.ref_T=voice->codeFrames;
                params.ref_text=voice->transcript.c_str();
            }
        }
    }

    qt_audio audio={};
    const qt_status status=qt_synthesize(m_context, &params, &audio);

    if(status!=QT_STATUS_OK || audio.n_samples<=0)
    {
        spdlog::warn("qwen-tts provider: synthesis failed: {}", qt_last_error());
        qt_audio_free(&audio);
        return status==QT_STATUS_OK ? ErrorCode::GenerationError : toErrorCode(status);
    }
    if(audio.n_samples/SamplesPerFrame>=params.max_new_tokens)
    {
        spdlog::warn("qwen-tts provider: speech for voice '{}' was cut at {} s; check that the voice's "
            "transcript matches its clip", request.voice, audio.n_samples/SampleRate);
    }

    const size_t count=static_cast<size_t>(audio.n_samples);
    const bool raw=request.responseFormat.value_or("wav")=="pcm";

    response.audio=raw ? encodePcm16(audio.samples, count)
        : encodeWav(audio.samples, count, audio.sample_rate);
    response.format=raw ? "pcm" : "wav";
    response.duration=static_cast<double>(count)/audio.sample_rate;
    response.model=model.model;
    response.provider="qwen-tts";
    qt_audio_free(&audio);
    return ErrorCode::Success;
}

ErrorCode QwenTts::createVoice(const VoiceRequest &request,
    const ModelInfo &model,
    VoiceInfo &voice)
{
    std::vector<float> samples;
    std::string reason;

    if(!isValidVoiceName(request.name))
    {
        spdlog::warn("qwen-tts provider: invalid voice name");
        return ErrorCode::InvalidRequest;
    }
    if(!decodeWav(request.audio, SampleRate, samples, reason))
    {
        spdlog::warn("qwen-tts provider: voice '{}': {}", request.name, reason);
        return ErrorCode::InvalidRequest;
    }

    const double duration=static_cast<double>(samples.size())/SampleRate;

    if(duration<MinVoiceSeconds || duration>MaxVoiceSeconds)
    {
        spdlog::warn("qwen-tts provider: voice '{}': the clip is {:.1f} s, expected {} to {} s",
            request.name, duration, MinVoiceSeconds, MaxVoiceSeconds);
        return ErrorCode::InvalidRequest;
    }

    const std::string talkerPath=findTalker(model);

    if(talkerPath.empty())
    {
        return ErrorCode::ModelNotFound;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    ErrorCode result=load(model, talkerPath);

    if(result!=ErrorCode::Success)
    {
        return result;
    }
    if(!isModelType(m_context, "base"))
    {
        spdlog::warn("qwen-tts provider: '{}' has fixed speakers; cloning needs a base model", model.model);
        return ErrorCode::InvalidRequest;
    }

    EncodedVoice encoded;

    result=encodeVoice(samples, request.transcript, encoded);
    if(result!=ErrorCode::Success)
    {
        return result;
    }

    const std::filesystem::path directory=voicesDirectory(talkerPath);
    const std::filesystem::path transcriptPath=directory/(request.name+".txt");
    std::error_code error;

    std::filesystem::create_directories(directory, error);
    // A new clip must never be paired with the old words, so those go first.
    std::filesystem::remove(transcriptPath, error);
    m_voices.erase(request.name);
    if(!writeFile(directory/(request.name+".wav"),
            reinterpret_cast<const char *>(request.audio.data()), request.audio.size())
        || (!request.transcript.empty()
            && !writeFile(transcriptPath, request.transcript.data(), request.transcript.size())))
    {
        spdlog::error("qwen-tts provider: could not save voice '{}' in '{}'", request.name, directory.string());
        return ErrorCode::InsufficientStorage;
    }

    m_voices.emplace(request.name, std::move(encoded));
    voice.name=request.name;
    voice.transcript=request.transcript;
    voice.cloned=true;
    return ErrorCode::Success;
}

ErrorCode QwenTts::listVoices(const ModelInfo &model, std::vector<VoiceInfo> &voices)
{
    const std::string talkerPath=findTalker(model);

    if(talkerPath.empty())
    {
        return ErrorCode::ModelNotFound;
    }

    std::lock_guard<std::mutex> lock(m_mutex);

    voices.clear();
    if(m_context && m_loadedTalker==talkerPath && isModelType(m_context, "custom_voice"))
    {
        for(int i=0; i<qt_n_speakers(m_context); ++i)
        {
            VoiceInfo voice;

            voice.name=qt_speaker_name(m_context, i);
            voices.push_back(voice);
        }
        return ErrorCode::Success;
    }

    const std::filesystem::path directory=voicesDirectory(talkerPath);
    std::error_code error;

    for(const std::filesystem::directory_entry &entry:std::filesystem::directory_iterator(directory, error))
    {
        VoiceInfo voice;

        voice.name=entry.path().stem().string();
        if(entry.path().extension()!=".wav" || !isValidVoiceName(voice.name))
        {
            continue;
        }
        voice.transcript=readTranscript(directory/(voice.name+".txt"));
        voice.cloned=true;
        voices.push_back(voice);
    }
    std::sort(voices.begin(), voices.end(),
        [](const VoiceInfo &a, const VoiceInfo &b) { return a.name<b.name; });
    return ErrorCode::Success;
}

ErrorCode QwenTts::deleteVoice(const std::string &name, const ModelInfo &model)
{
    if(!isValidVoiceName(name))
    {
        return ErrorCode::InvalidRequest;
    }

    const std::string talkerPath=findTalker(model);

    if(talkerPath.empty())
    {
        return ErrorCode::ModelNotFound;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    const std::filesystem::path directory=voicesDirectory(talkerPath);
    std::error_code error;
    const bool removed=std::filesystem::remove(directory/(name+".wav"), error);

    if(error)
    {
        spdlog::error("qwen-tts provider: could not delete voice '{}': {}", name, error.message());
        return ErrorCode::GenerationError;
    }
    std::filesystem::remove(directory/(name+".txt"), error);
    m_voices.erase(name);
    return removed ? ErrorCode::Success : ErrorCode::InvalidRequest;
}

} // namespace arbiterAI
