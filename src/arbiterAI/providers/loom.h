#ifndef _ARBITERAI_PROVIDERS_LOOM_H_
#define _ARBITERAI_PROVIDERS_LOOM_H_

#include "arbiterAI/providers/baseProvider.h"

namespace arbiterAI
{

class Loom : public BaseProvider
{
public:
    Loom();

    ErrorCode completion(const CompletionRequest &request, const ModelInfo &model,
        CompletionResponse &response) override;
    ErrorCode streamingCompletion(const CompletionRequest &request,
        std::function<void(const std::string &)> callback) override;
    ErrorCode getEmbeddings(const EmbeddingRequest &request,
        EmbeddingResponse &response) override;
    ErrorCode transcribe(const AudioTranscriptionRequest &request, const ModelInfo &model,
        AudioTranscriptionResponse &response) override;
    ErrorCode synthesizeSpeech(const SpeechRequest &request, const ModelInfo &model, SpeechResponse &response) override;
    ErrorCode generateImage(const ImageGenerationRequest &request, const ModelInfo &model, ImageGenerationResponse &response) override;
};

}

#endif
