#ifndef _ARBITERAI_PROVIDERS_LOOM_H_
#define _ARBITERAI_PROVIDERS_LOOM_H_

#include "arbiterAI/providers/baseProvider.h"
#include <mutex>

namespace arbiterAI
{

// CPU-only prepared capability and codec checks, also used before cache lookup.
bool checkLoomImageParts(const CompletionRequest &request, const ModelInfo &model,
    std::string &error);

class Loom : public BaseProvider
{
public:
    Loom();

    ErrorCode completion(const CompletionRequest &request, const ModelInfo &model,
        CompletionResponse &response) override;
    ErrorCode streamingCompletion(const CompletionRequest &request,
        std::function<void(const std::string &)> callback) override;
    ErrorCode streamingCompletion(const CompletionRequest &request,
        std::function<void(const std::string &)> callback,
        std::function<void()> waitCallback) override;
    ErrorCode getEmbeddings(const EmbeddingRequest &request,
        EmbeddingResponse &response) override;
    ErrorCode transcribe(const AudioTranscriptionRequest &request, const ModelInfo &model,
        AudioTranscriptionResponse &response) override;
    ErrorCode synthesizeSpeech(const SpeechRequest &request, const ModelInfo &model, SpeechResponse &response) override;
    ErrorCode generateImage(const ImageGenerationRequest &request, const ModelInfo &model, ImageGenerationResponse &response) override;
    std::string lastErrorDetail() const;

private:
    ErrorCode text(const CompletionRequest &request, const ModelInfo &model,
        CompletionResponse &response, const std::function<void(const std::string &)> &callback,
        const std::function<void()> &waitCallback, bool streaming);
    ErrorCode result(ErrorCode code, std::string diagnostic={});
    mutable std::mutex m_diagnosticMutex;
    std::string m_diagnostic;
};

}

#endif
