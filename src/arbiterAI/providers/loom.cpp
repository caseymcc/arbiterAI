#include "arbiterAI/providers/loom.h"
#include "arbiterAI/computeGate.h"

namespace arbiterAI
{

Loom::Loom():BaseProvider("loom")
{
}

// Configuration/factory seam only. Native ownership and modality translation
// are subsequent implementation steps; never report successful inference here.
ErrorCode Loom::completion(const CompletionRequest &request, const ModelInfo &, CompletionResponse &)
{
    if(ComputeGate::instance().isClosed())
        return ErrorCode::ServerOverloaded;
    if(!validCompletionProviderControls(request, "loom") ||
        !validCompletionOutputLimit(request, "loom"))
        return ErrorCode::InvalidRequest;
    return ErrorCode::NotImplemented;
}

ErrorCode Loom::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)>)
{
    if(ComputeGate::instance().isClosed())
        return ErrorCode::ServerOverloaded;
    if(!validCompletionProviderControls(request, "loom") ||
        !validCompletionOutputLimit(request, "loom"))
        return ErrorCode::InvalidRequest;
    return ErrorCode::NotImplemented;
}

ErrorCode Loom::getEmbeddings(const EmbeddingRequest &, EmbeddingResponse &)
{
    if(ComputeGate::instance().isClosed())
        return ErrorCode::ServerOverloaded;
    return ErrorCode::NotImplemented;
}

ErrorCode Loom::transcribe(const AudioTranscriptionRequest &, const ModelInfo &, AudioTranscriptionResponse &)
{
    return ComputeGate::instance().isClosed() ? ErrorCode::ServerOverloaded : ErrorCode::NotImplemented;
}

ErrorCode Loom::synthesizeSpeech(const SpeechRequest &, const ModelInfo &, SpeechResponse &)
{
    return ComputeGate::instance().isClosed() ? ErrorCode::ServerOverloaded : ErrorCode::NotImplemented;
}

ErrorCode Loom::generateImage(const ImageGenerationRequest &, const ModelInfo &, ImageGenerationResponse &)
{
    return ComputeGate::instance().isClosed() ? ErrorCode::ServerOverloaded : ErrorCode::NotImplemented;
}

}
