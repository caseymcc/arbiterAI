#include "arbiterAI/providers/loom.h"

namespace arbiterAI
{

Loom::Loom():BaseProvider("loom")
{
}

// Configuration/factory seam only. Native ownership and modality translation
// are subsequent implementation steps; never report successful inference here.
ErrorCode Loom::completion(const CompletionRequest &, const ModelInfo &, CompletionResponse &)
{
    return ErrorCode::NotImplemented;
}

ErrorCode Loom::streamingCompletion(const CompletionRequest &,
    std::function<void(const std::string &)>)
{
    return ErrorCode::NotImplemented;
}

ErrorCode Loom::getEmbeddings(const EmbeddingRequest &, EmbeddingResponse &)
{
    return ErrorCode::NotImplemented;
}

}
