#ifndef _ARBITERAI_PROVIDERS_LLAMA_H_
#define _ARBITERAI_PROVIDERS_LLAMA_H_

#include "arbiterAI/providers/baseProvider.h"
#include "arbiterAI/providers/reasoningBudget.h"

#include <vector>
#include <string>
#include <functional>
#include <cstdint>
#include <memory>

// Forward declarations for llama.cpp types
struct llama_model;
struct llama_context;

namespace arbiterAI
{

class ChatSession;
struct ChatDelta;
struct ChatParseResult;

/// How many leading tokens of promptTokens are already present in the KV
/// cache (per cachedTokens) and can skip prefill.  Always leaves at least
/// one prompt token to decode so the final position has fresh logits.
int kvPrefixReuseLength(const std::vector<int32_t> &cachedTokens,
    const std::vector<int32_t> &promptTokens);

/// The model's <think> / </think> token ids, when each tag is a single token
/// in its vocabulary; invalid otherwise.
ThinkTokens detectThinkTokens(llama_model *model);

class Llama : public BaseProvider {
public:
    Llama();
    ~Llama();

    ErrorCode completion(const CompletionRequest &request,
        const ModelInfo &model,
        CompletionResponse &response) override;

    ErrorCode streamingCompletion(const CompletionRequest &request,
        std::function<void(const std::string &)> callback) override;

    ErrorCode streamingCompletion(const CompletionRequest &request,
        std::function<void(const std::string &)> callback,
        std::function<void()> waitCallback) override;

    ErrorCode getEmbeddings(const EmbeddingRequest &request,
        EmbeddingResponse &response) override;

    DownloadStatus getDownloadStatus(const std::string &modelName,
        std::string &error) override;

    ErrorCode getAvailableModels(std::vector<std::string> &models) override;

    /// Human-readable detail for the most recent failure on this instance.
    /// Set alongside a returned error code so callers can report *why* a
    /// generation failed rather than just the error code. Empty on success.
    const std::string &lastErrorDetail() const { return m_lastErrorDetail; }

    /// Why the last successful generation on this instance ended: "length"
    /// when it reached max_tokens, "stop" otherwise (an end-of-generation
    /// token or a stop sequence).
    const std::string &lastFinishReason() const { return m_lastFinishReason; }

    /// The reasoning_budget that applies to a request on request.model, read
    /// once when the request starts.  A no-op for harmony models and models
    /// without think tokens.
    static ReasoningBudget reasoningBudgetFor(const CompletionRequest &request,
        const ModelInfo &modelInfo);

    /// Tokenize the prompt outside of the inference mutex.
    /// Only reads llama_model/vocab (thread-safe without context lock).
    /// The prompt is rendered by the model's chat template, which starts the
    /// request's \p session (the parser of its reply); with api_format harmony
    /// it is our harmony prompt and there is no session.
    /// A budget of 0 appends the empty thinking block; the budget is shown
    /// the final prompt so it knows whether generation starts inside a block.
    ErrorCode tokenizePrompt(llama_model *model,
        const CompletionRequest &request, const ModelInfo &modelInfo,
        ReasoningBudget &budget,
        std::vector<int32_t> &tokens, std::string &formattedPrompt,
        std::shared_ptr<ChatSession> *session=nullptr);

    /// Run inference with pre-tokenized prompt (requires inference lock held).
    /// The reply goes through \p session (tokenizePrompt's) into \p deltaCallback;
    /// without a session it goes out as raw content.  \p result is the raw
    /// generated text.
    ErrorCode runInferenceWithTokens(llama_model *model, llama_context *ctx,
        const CompletionRequest &request, const ModelInfo &modelInfo,
        const std::vector<int32_t> &promptTokens, ReasoningBudget budget, ChatSession *session,
        std::string &result, int &promptTokenCount, int &completionTokens,
        double &promptTimeMs, double &generationTimeMs,
        std::function<void(const ChatDelta &)> deltaCallback,
        std::function<bool()> shouldAbort=nullptr);

private:
    /// Format messages into harmony special token format for gpt-oss models.
    std::string formatHarmonyPrompt(const CompletionRequest &request,
        const ModelInfo &modelInfo) const;

    /// Run the inference loop (shared by completion and streaming); \p reply
    /// is the parsed reply, or \p result as its content with api_format harmony.
    ErrorCode runInference(llama_model *model, llama_context *ctx,
        const CompletionRequest &request, const ModelInfo &modelInfo,
        std::string &result, ChatParseResult &reply, int &promptTokens, int &completionTokens,
        double &promptTimeMs, double &generationTimeMs,
        std::function<void(const ChatDelta &)> deltaCallback);

    /// Detail for the most recent failure (see lastErrorDetail()).
    std::string m_lastErrorDetail;
    std::string m_lastFinishReason;
};

} // namespace arbiterAI

#endif//_ARBITERAI_PROVIDERS_LLAMA_H_
