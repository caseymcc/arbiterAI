#ifndef _ARBITERAI_PROVIDERS_QWENTTS_H_
#define _ARBITERAI_PROVIDERS_QWENTTS_H_

#include "arbiterAI/providers/baseProvider.h"
#include "arbiterAI/modelManager.h"

#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

struct qt_context;

namespace arbiterAI
{

/**
 * @class QwenTts
 * @brief Local Qwen3-TTS provider with voice cloning, backed by qwentts.cpp
 *
 * Handles models configured with `"provider": "qwen-tts"` and `"mode": "speech"`.
 * The model file is the talker GGUF. The codec GGUF is the configured download
 * whose name contains "tokenizer" or "codec", or else such a file beside the talker.
 *
 * Cloned voices are kept in a `voices` directory beside the talker, as
 * `<name>.wav` and, when the words spoken in the clip are known, `<name>.txt`.
 * Encoding a clip is the slowest part of a request, so its result is kept in
 * memory while the model stays loaded.
 */
class QwenTts : public BaseProvider
{
public:
    QwenTts();
    ~QwenTts() override;

    ErrorCode completion(const CompletionRequest &request,
        const ModelInfo &model,
        CompletionResponse &response) override;

    ErrorCode streamingCompletion(const CompletionRequest &request,
        std::function<void(const std::string &)> callback) override;

    ErrorCode getEmbeddings(const EmbeddingRequest &request,
        EmbeddingResponse &response) override;

    ErrorCode loadModel(const ModelInfo &model) override;

    ErrorCode synthesizeSpeech(const SpeechRequest &request,
        const ModelInfo &model,
        SpeechResponse &response) override;

    ErrorCode createVoice(const VoiceRequest &request,
        const ModelInfo &model,
        VoiceInfo &voice) override;

    ErrorCode listVoices(const ModelInfo &model,
        std::vector<VoiceInfo> &voices) override;

    ErrorCode deleteVoice(const std::string &name,
        const ModelInfo &model) override;

    /// Voice names become file names: 1-64 letters, digits, '-' or '_'.
    static bool isValidVoiceName(const std::string &name);

    /// The codec GGUF that goes with a talker, empty when there is none.
    static std::string findCodec(const ModelInfo &model, const std::string &talkerPath);

    /// Most audio frames (12.5 per second) a text may take. Bounds a clone that
    /// never stops, which a transcript that does not match its clip can cause.
    static int maxFrames(const std::string &text);

private:
    struct EncodedVoice
    {
        std::vector<float> speaker;
        std::vector<int32_t> codes;
        int codeFrames=0;
        std::string transcript;
    };

    std::string findTalker(const ModelInfo &model);
    ErrorCode load(const ModelInfo &model, const std::string &talkerPath);
    void unload();
    ErrorCode encodeVoice(const std::vector<float> &samples, const std::string &transcript,
        EncodedVoice &voice);
    ErrorCode loadVoice(const std::filesystem::path &directory, const std::string &name,
        const EncodedVoice *&voice);

    std::mutex m_mutex; ///< Guards everything below and serializes the engine
    qt_context *m_context=nullptr;
    std::string m_loadedTalker;
    std::string m_loadedModelName;
    std::map<std::string, EncodedVoice> m_voices;
};

} // namespace arbiterAI

#endif//_ARBITERAI_PROVIDERS_QWENTTS_H_
