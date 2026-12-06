#ifndef _ARBITERAI_PROVIDERS_LLAMA_H_
#define _ARBITERAI_PROVIDERS_LLAMA_H_

#include "arbiterAI/providers/baseProvider.h"

#include <vector>
#include <string>
#include <functional>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

// Forward declarations for llama.cpp types
struct llama_model;
struct llama_context;
struct mtmd_context;
struct mtmd_input_chunks;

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

/// A KV record entry range [first, second) that holds one image.
using ImageSpan=std::pair<int, int>;

/// The KV record entries of an image of \p nTokens cells: negative ids (never
/// a token) taken from the image's SHA-256 \p hashHex in turns, so a record
/// matches across a whole image only when the images are the same.  Without
/// a hash the ids are unique and never match.
std::vector<int32_t> imageRecordIds(const std::string &hashHex, size_t nTokens);

/// How many leading entries of a multimodal prompt's \p record can be kept
/// from \p cached: kvPrefixReuseLength, cut back to the start of an image it
/// ends inside (an image is evaluated whole), and with M-RoPE to the first
/// image (there positions after an image are not record indices).
int multimodalReuseLength(const std::vector<int32_t> &cached, const std::vector<int32_t> &record,
    const std::vector<ImageSpan> &imageSpans, bool mrope);

/// A prompt with images, tokenized by libmtmd into text and image chunks.
class MultimodalPrompt {
public:
    MultimodalPrompt()=default;
    ~MultimodalPrompt();

    MultimodalPrompt(const MultimodalPrompt &)=delete;
    MultimodalPrompt &operator=(const MultimodalPrompt &)=delete;

    /// Take ownership of \p chunks (mtmd_tokenize's) and build the KV record.
    void reset(mtmd_context *ctx, mtmd_input_chunks *chunks);

    mtmd_context *context() const { return m_ctx; }
    mtmd_input_chunks *chunks() const { return m_chunks; }
    bool valid() const { return m_ctx!=nullptr&&m_chunks!=nullptr; }

    /// One entry per KV cell: a text chunk's tokens, an image chunk's imageRecordIds.
    const std::vector<int32_t> &kvRecord() const { return m_kvRecord; }
    const std::vector<ImageSpan> &imageSpans() const { return m_imageSpans; }
    /// The text chunks' tokens, for the sampler.
    const std::vector<int32_t> &textTokens() const { return m_textTokens; }

private:
    mtmd_context *m_ctx=nullptr;            // not owned
    mtmd_input_chunks *m_chunks=nullptr;    // owned
    std::vector<int32_t> m_kvRecord;
    std::vector<ImageSpan> m_imageSpans;
    std::vector<int32_t> m_textTokens;
};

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

    /// Tokenize the prompt outside of the inference mutex.
    /// Only reads llama_model/vocab (thread-safe without context lock).
    /// The prompt is rendered by the model's chat template, which starts the
    /// request's \p session (the parser of its reply); with api_format harmony
    /// it is our harmony prompt and there is no session.  \p reasoningBudget
    /// 0 renders the template with thinking off (enable_thinking false).
    ErrorCode tokenizePrompt(llama_model *model,
        const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
        std::vector<int32_t> &tokens, std::string &formattedPrompt,
        std::shared_ptr<ChatSession> *session=nullptr);

    /// Tokenize a prompt with images into \p prompt's chunks, on the
    /// tokenizer thread like tokenizePrompt (mtmd_tokenize is thread-safe on a
    /// shared context).  Each image part becomes the projector's media marker
    /// in its message, and the prompt is rendered like tokenizePrompt's.
    ErrorCode tokenizeMultimodalPrompt(llama_model *model, mtmd_context *mtmdCtx,
        const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
        MultimodalPrompt &prompt, std::string &formattedPrompt,
        std::shared_ptr<ChatSession> *session=nullptr);

    /// The reply of a request without a ChatSession (an api_format override):
    /// \p result as its content, split on <think> tags with api_format think_tags.
    static ChatParseResult rawReply(const std::string &result, const ModelInfo &modelInfo);

    /// Run inference with pre-tokenized prompt (requires inference lock held).
    /// The reply goes through \p session (tokenizePrompt's) into \p deltaCallback;
    /// without a session it goes out as raw content.  \p result is the raw
    /// generated text.  \p reasoningBudget (runtime_options.reasoning_budget,
    /// read when the request started) caps the session's reasoning block.
    /// With \p multimodal the prompt is prefilled from its chunks, and
    /// \p promptTokens are its text tokens.
    ErrorCode runInferenceWithTokens(llama_model *model, llama_context *ctx,
        const CompletionRequest &request, const ModelInfo &modelInfo,
        const std::vector<int32_t> &promptTokens, std::optional<int> reasoningBudget, ChatSession *session,
        std::string &result, int &promptTokenCount, int &completionTokens,
        double &promptTimeMs, double &generationTimeMs,
        std::function<void(const ChatDelta &)> deltaCallback,
        std::function<bool()> shouldAbort=nullptr,
        const MultimodalPrompt *multimodal=nullptr);

private:
    /// Render the request's prompt: the chat template's (starting \p session),
    /// or our harmony prompt.
    ErrorCode renderPrompt(const CompletionRequest &request, const ModelInfo &modelInfo,
        std::optional<int> reasoningBudget, std::string &formattedPrompt, std::shared_ptr<ChatSession> *session);

    /// Prefill \p prompt's chunks on \p seqId, keeping the KV prefix
    /// multimodalReuseLength allows; \p nPast receives the next position.
    ErrorCode prefillMultimodal(llama_context *ctx, const CompletionRequest &request,
        const MultimodalPrompt &prompt, std::vector<int32_t> *kvRecord, int32_t seqId,
        const std::function<bool()> &shouldAbort, int &nPast);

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
