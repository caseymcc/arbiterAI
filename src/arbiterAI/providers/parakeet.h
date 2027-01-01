#ifndef _ARBITERAI_PROVIDERS_PARAKEET_H_
#define _ARBITERAI_PROVIDERS_PARAKEET_H_

#include "arbiterAI/providers/baseProvider.h"
#include "arbiterAI/modelManager.h"

#include <mutex>
#include <string>
#include <vector>

struct parakeet_ctx;

namespace arbiterAI
{

/**
 * @class Parakeet
 * @brief Local NVIDIA Parakeet speech-to-text provider, backed by parakeet.cpp
 *
 * Handles models configured with `"provider": "parakeet"` and
 * `"mode": "transcription"`. Audio is a 16-bit PCM WAV of any sample rate.
 *
 * The engine takes the first GPU; the environment variable PARAKEET_DEVICE=cpu
 * keeps it on the CPU. Its buffers grow with the length of the audio and are
 * kept, so long audio is transcribed in parts that are cut at quiet moments.
 */
class Parakeet : public BaseProvider
{
public:
    Parakeet();
    ~Parakeet() override;

    ErrorCode completion(const CompletionRequest &request,
        const ModelInfo &model,
        CompletionResponse &response) override;

    ErrorCode streamingCompletion(const CompletionRequest &request,
        std::function<void(const std::string &)> callback) override;

    ErrorCode getEmbeddings(const EmbeddingRequest &request,
        EmbeddingResponse &response) override;

    ErrorCode loadModel(const ModelInfo &model) override;

    ErrorCode transcribe(const AudioTranscriptionRequest &request,
        const ModelInfo &model,
        AudioTranscriptionResponse &response) override;

    /// The end of each part of 16 kHz audio, in samples. No part is longer than a minute.
    static std::vector<size_t> findParts(const std::vector<float> &samples);

private:
    std::string findModel(const ModelInfo &model);
    ErrorCode load(const ModelInfo &model, const std::string &path);
    void unload();
    ErrorCode transcribePart(const float *samples, size_t count, double offset,
        bool wantWords, AudioTranscriptionResponse &response);

    std::mutex m_mutex; ///< Guards everything below and serializes the engine
    parakeet_ctx *m_context=nullptr;
    std::string m_loadedPath;
    std::string m_loadedModelName;
};

} // namespace arbiterAI

#endif//_ARBITERAI_PROVIDERS_PARAKEET_H_
