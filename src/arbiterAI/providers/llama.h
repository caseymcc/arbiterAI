#ifndef _ARBITERAI_PROVIDERS_LLAMA_H_
#define _ARBITERAI_PROVIDERS_LLAMA_H_

#include "arbiterAI/providers/baseProvider.h"
#include "arbiterAI/slotEngine.h"

#include <vector>
#include <string>
#include <chrono>
#include <functional>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

// Forward declarations for llama.cpp types
struct llama_model;
struct mtmd_context;
struct mtmd_input_chunks;

namespace arbiterAI
{

class ChatSession;
class ChatFormat;
struct ChatDelta;
struct ChatParseResult;
struct LoadedModel;

/// How many leading tokens of promptTokens are already present in the KV
/// cache (per cachedTokens) and can skip prefill.  Always leaves at least
/// one prompt token to decode so the final position has fresh logits.
int kvPrefixReuseLength(const std::vector<int32_t> &cachedTokens,
    const std::vector<int32_t> &promptTokens);

/// Remove every occurrence of the given literal strings from text.
/// Keeps control-token markup out of message content: the rendered prompt is
/// tokenized with special-token parsing, so a control token inside user text
/// would otherwise be tokenized as the real thing and forge turn boundaries.
std::string stripTokenStrings(const std::string &text,
    const std::vector<std::string> &tokenStrings);

/// A KV record entry range [first, second) that holds one image.
using ImageSpan=std::pair<int, int>;

/// The KV record entries of an image of \p nTokens cells: negative ids (never
/// a token) taken from the image's SHA-256 \p hashHex in turns, so a record
/// matches across a whole image only when the images are the same.  Without
/// a hash the ids are unique and never match.
std::vector<int32_t> imageRecordIds(const std::string &hashHex, size_t nTokens);

/// How many leading entries of a multimodal prompt's \p record can be kept
/// from \p cached: kvPrefixReuseLength, cut back to the start of an image it
/// ends inside (an image is evaluated whole).
int multimodalReuseLength(const std::vector<int32_t> &cached, const std::vector<int32_t> &record,
    const std::vector<ImageSpan> &imageSpans);

/// The position after the first \p cells KV record entries, which end in no
/// image: an image of \p imageSpans takes as many positions as its entry in
/// \p imagePositions says, with M-RoPE fewer than its cells.
int multimodalPosition(int cells, const std::vector<ImageSpan> &imageSpans, const std::vector<int> &imagePositions);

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
    /// The position after the first \p cells record entries (multimodalPosition).
    int position(int cells) const { return multimodalPosition(cells, m_imageSpans, m_imagePositions); }
    /// The text chunks' tokens, for the sampler.
    const std::vector<int32_t> &textTokens() const { return m_textTokens; }

private:
    mtmd_context *m_ctx=nullptr;            // not owned
    mtmd_input_chunks *m_chunks=nullptr;    // owned
    std::vector<int32_t> m_kvRecord;
    std::vector<ImageSpan> m_imageSpans;
    std::vector<int> m_imagePositions;      // how many positions each image takes
    std::vector<int32_t> m_textTokens;
};

/// One request's generation, the SlotJob a Llama hands to a SlotEngine: it
/// owns the request's sampler, its reply writer and the token handling of
/// its format.  Llama::prepareGeneration makes it.
class LlamaGeneration : public SlotJob {
public:
    LlamaGeneration();
    ~LlamaGeneration();

    /// The reply's tokens; read it once the job ended.
    int completionTokens() const;

    /// Ends the reply once the job ended (after its onFinish, off the
    /// engine's thread): with Success the writer sends what it held back,
    /// except for explicit zero-token warming, which has no reply.
    void complete(ErrorCode result);

    /// "stop" or "length", once complete(Success) ran.
    const std::string &finishReason() const;

    /// Keep the exact load and request storage alive through engine-local
    /// references after onFinish. Declared before State for destructor ordering.
    std::shared_ptr<void> resourceOwner;
    std::shared_ptr<void> requestOwner;
    std::shared_ptr<ChatSession> sessionOwner;

private:
    friend class Llama;
    struct State;
    std::unique_ptr<State> m_state;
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
    std::string lastErrorDetail() const;

    /// Validate an explicit thinking override against the loaded template.
    /// May load an unloaded model normally; never changes runtime options.
    /// Cache hits and direct HTTP streaming use this before acknowledging work.
    ErrorCode validateThinkingRequest(const CompletionRequest &request, const ModelInfo &modelInfo);

    /// Why the last successful generation on this instance ended: "length"
    /// when it reached max_tokens, "stop" otherwise (an end-of-generation
    /// token or a stop sequence).
    const std::string &lastFinishReason() const { return m_lastFinishReason; }

    /// Borrowed-input helpers require the caller to protect the exact load
    /// through output session/chunk destruction. Convenience overloads validate
    /// supplied handles against an atomic lease; metadata alone grants no ownership.
    /// Tokenize the prompt before the request waits for a slot.
    /// Only reads llama_model/vocab (thread-safe without context lock).
    /// The prompt is rendered by the model's chat template, which starts the
    /// request's \p session (the parser of its reply); with api_format harmony
    /// it is our harmony prompt and there is no session.  \p reasoningBudget
    /// 0 renders the template with thinking off (enable_thinking false).
    /// \p checkpoints receives verified nonterminal endpoints in actual tokens,
    /// skip reasons and preparation time, independently of the reply parser.
    ErrorCode tokenizePrompt(llama_model *model,
        const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
        std::vector<int32_t> &tokens, std::string &formattedPrompt,
        std::shared_ptr<ChatSession> *session=nullptr, PromptCheckpointPlan *checkpoints=nullptr);

    /// Same preparation with captured inputs; performs no runtime getter calls.
    /// Caller protects model/vocab/template lifetime, e.g. with ResidentRead.
    ErrorCode tokenizePrompt(llama_model *model, const std::shared_ptr<ChatFormat> &format,
        const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
        std::vector<int32_t> &tokens, std::string &formattedPrompt,
        std::shared_ptr<ChatSession> *session=nullptr, PromptCheckpointPlan *checkpoints=nullptr);

    /// Tokenize a prompt with images into \p prompt's chunks, on the
    /// tokenizer thread like tokenizePrompt (mtmd_tokenize is thread-safe on a
    /// shared context).  Each image part becomes the projector's media marker
    /// in its message, and the prompt is rendered like tokenizePrompt's.
    /// Image validation runs before context checks, request copies or decoding;
    /// failures return InvalidRequest with checkImageParts' diagnostic.
    ErrorCode tokenizeMultimodalPrompt(llama_model *model, mtmd_context *mtmdCtx,
        const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
        MultimodalPrompt &prompt, std::string &formattedPrompt,
        std::shared_ptr<ChatSession> *session=nullptr);

    /// Captured resource overload; caller owns model/projector/template lifetime.
    ErrorCode tokenizeMultimodalPrompt(llama_model *model, mtmd_context *mtmdCtx,
        const std::shared_ptr<ChatFormat> &format,
        const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
        MultimodalPrompt &prompt, std::string &formattedPrompt,
        std::shared_ptr<ChatSession> *session=nullptr);

    /// The reply of a request without a ChatSession (an api_format override):
    /// \p result as its content, split on <think> tags with api_format think_tags.
    static ChatParseResult rawReply(const std::string &result, const ModelInfo &modelInfo);

    /// The generation of a pre-tokenized prompt, for SlotEngine::submit:
    /// InvalidRequest (with lastErrorDetail) when a sampling field is invalid.
    /// \p request, \p promptTokens, \p session, \p multimodal and \p result
    /// outlive it.  See runInferenceWithTokens for the rest.
    /// \p checkpoints must belong to this exact tokenization; the generation
    /// owns a copy. Text-only cache_prompt requests carry it to the slot.
    /// The runtime-input overload also owns a lease on the generation. Borrowed
    /// request/session/prompt/result storage must still outlive the generation;
    /// sessionOwner/requestOwner may carry that storage through engine callbacks.
    ErrorCode prepareGeneration(SlotEngine &engine,
        const CompletionRequest &request, const ModelInfo &modelInfo,
        const std::vector<int32_t> &promptTokens, std::optional<int> reasoningBudget, ChatSession *session,
        std::string &result, std::function<void(const ChatDelta &)> deltaCallback,
        std::function<bool()> shouldAbort, const MultimodalPrompt *multimodal,
        std::shared_ptr<LlamaGeneration> &generation, const PromptCheckpointPlan *checkpoints=nullptr);

    /// Uses only this load's captured adapters/options, without runtime getters.
    ErrorCode prepareGeneration(SlotEngine &engine, const LoadedModel &resources,
        const CompletionRequest &request, const ModelInfo &modelInfo,
        const std::vector<int32_t> &promptTokens, std::optional<int> reasoningBudget, ChatSession *session,
        std::string &result, std::function<void(const ChatDelta &)> deltaCallback,
        std::function<bool()> shouldAbort, const MultimodalPrompt *multimodal,
        std::shared_ptr<LlamaGeneration> &generation, const PromptCheckpointPlan *checkpoints=nullptr);

    /// Run inference with pre-tokenized prompt on a slot of \p engine, and
    /// wait for it (SlotEngine::run: \p waitCallback while it waits for a
    /// slot, ServerOverloaded after \p startTimeout).  The reply goes through \p session (tokenizePrompt's) into \p deltaCallback;
    /// without a session it goes out as raw content.  \p result is the raw
    /// generated text.  \p reasoningBudget (runtime_options.reasoning_budget,
    /// read when the request started) caps the session's reasoning block.
    /// With \p multimodal the prompt is prefilled from its chunks, and
    /// \p promptTokens are its text tokens. The runtime-input overload acquires
    /// an exact-engine lease through generation/sampler cleanup. Caller protects
    /// earlier tokenization and any session/chunks surviving this call.
    ErrorCode runInferenceWithTokens(SlotEngine &engine,
        const CompletionRequest &request, const ModelInfo &modelInfo,
        const std::vector<int32_t> &promptTokens, std::optional<int> reasoningBudget, ChatSession *session,
        std::string &result, int &promptTokenCount, int &completionTokens,
        double &promptTimeMs, double &generationTimeMs,
        std::function<void(const ChatDelta &)> deltaCallback,
        std::function<bool()> shouldAbort=nullptr,
        const MultimodalPrompt *multimodal=nullptr,
        const std::function<void()> &waitCallback=nullptr,
        std::chrono::milliseconds startTimeout=std::chrono::milliseconds(0),
        const PromptCheckpointPlan *checkpoints=nullptr);

    /// Captured inputs; caller holds the load through this call and cleanup.
    ErrorCode runInferenceWithTokens(SlotEngine &engine, const LoadedModel &resources,
        const CompletionRequest &request, const ModelInfo &modelInfo,
        const std::vector<int32_t> &promptTokens, std::optional<int> reasoningBudget, ChatSession *session,
        std::string &result, int &promptTokenCount, int &completionTokens,
        double &promptTimeMs, double &generationTimeMs,
        std::function<void(const ChatDelta &)> deltaCallback,
        std::function<bool()> shouldAbort=nullptr,
        const MultimodalPrompt *multimodal=nullptr,
        const std::function<void()> &waitCallback=nullptr,
        std::chrono::milliseconds startTimeout=std::chrono::milliseconds(0),
        const PromptCheckpointPlan *checkpoints=nullptr);

private:
    bool validateImageParts(const std::vector<Message> &messages);
    bool validateMessageCheckpoints(const std::vector<Message> &messages);
    bool validateThinkingMode(const CompletionRequest &request, const ModelInfo &modelInfo);
    void setLastErrorDetail(std::string detail);

    /// Render the request's prompt: the chat template's (starting \p session),
    /// or our harmony prompt.
    ErrorCode renderPrompt(llama_model *model, const std::shared_ptr<ChatFormat> &format,
        const CompletionRequest &request, const ModelInfo &modelInfo,
        std::optional<int> reasoningBudget, std::string &formattedPrompt, std::shared_ptr<ChatSession> *session,
        PromptCheckpointPlan *checkpoints=nullptr);

    /// Format messages into harmony special token format for gpt-oss models.
    std::string formatHarmonyPrompt(const CompletionRequest &request,
        const ModelInfo &modelInfo) const;

    /// Run the inference loop (shared by completion and streaming); \p reply
    /// is the parsed reply, or \p result as its content with api_format harmony.
    ErrorCode runInference(SlotEngine &engine, const LoadedModel &resources,
        const CompletionRequest &request, const ModelInfo &modelInfo,
        std::string &result, ChatParseResult &reply, int &promptTokens, int &completionTokens,
        double &promptTimeMs, double &generationTimeMs,
        std::function<void(const ChatDelta &)> deltaCallback,
        const std::function<void()> &waitCallback, std::chrono::milliseconds startTimeout);

    /// Detail for the most recent failure (see lastErrorDetail()).
    mutable std::mutex m_errorMutex;
    std::string m_lastErrorDetail;
    std::string m_lastFinishReason;
    // speculative decoding of the last generation: tokens drafted and kept
    int m_lastDraftTokens=0;
    int m_lastDraftAcceptedTokens=0;
    int m_lastCachedPromptTokens=0;
};

} // namespace arbiterAI

#endif//_ARBITERAI_PROVIDERS_LLAMA_H_
