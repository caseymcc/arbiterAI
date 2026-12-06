#ifndef _ARBITERAI_SLOTENGINE_H_
#define _ARBITERAI_SLOTENGINE_H_

#include "arbiterAI/arbiterAI.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct llama_model;
struct llama_context;
struct llama_batch_ext;

namespace arbiterAI
{

class LlamaSampler;
class MultimodalPrompt;

/// One generation on a slot of a SlotEngine: what the caller gives it, and
/// what it reports back once SlotEngine::run returns.
struct SlotJob {
    /// The prompt's tokens; with \p multimodal it is prefilled from its chunks instead.
    const std::vector<int32_t> *promptTokens=nullptr;
    const MultimodalPrompt *multimodal=nullptr;
    /// Keep the KV prefix the slot's record shares with the prompt (cache_prompt).
    bool cachePrompt=false;
    int maxTokens=0;
    /// Samples the slot's tokens; the caller has accepted the prompt into it.
    LlamaSampler *sampler=nullptr;
    /// Each sampled token, before it is decoded; true ends the generation
    /// (the token is not decoded).
    std::function<bool(int32_t token)> onToken;
    /// Polled before each decode of the slot; true cancels the job.
    std::function<bool()> shouldAbort;

    /// KV cells of the prompt (an image takes several).
    int promptCells=0;
    /// onToken ended the generation; false: it reached maxTokens.
    bool stopped=false;
    double promptTimeMs=0.0;
    double generationTimeMs=0.0;
    /// Why the job failed; empty on success.
    std::string errorDetail;
};

/// The inference engine of one loaded model: it owns the model's
/// llama_context and serves its slots, one sequence (seq_id) of the context
/// each.  A step gathers the prefill chunks and one token of every generating
/// slot into one llama_batch_ext within n_batch, decodes it, and samples each
/// slot from its own output.  An image chunk is evaluated alone, into its
/// slot's sequence.  Each slot keeps the record of the tokens its KV cells
/// hold, for cache_prompt.
class SlotEngine {
public:
    /// Takes ownership of \p ctx, which serves llama_n_seq_max(ctx) slots.
    SlotEngine(llama_model *model, llama_context *ctx);
    ~SlotEngine();

    SlotEngine(const SlotEngine &)=delete;
    SlotEngine &operator=(const SlotEngine &)=delete;

    llama_model *model() const { return m_model; }
    llama_context *context() const { return m_ctx; }
    int slotCount() const { return static_cast<int>(m_slots.size()); }

    /// Runs \p job on a free slot until it ends: Success, Cancelled,
    /// InvalidRequest (no free slot, a prompt that does not fit) or
    /// GenerationError.  The caller holds the model's inference lock.
    ErrorCode run(SlotJob &job);

    /// The tokens \p slot's KV cells hold, an image's as MultimodalPrompt
    /// records it; nullptr for a slot that does not exist.  Read it under the
    /// inference lock.
    std::vector<int32_t> *kvRecord(int slot);

    /// The embedding of \p tokens, decoded on sequence 0 after every slot's
    /// KV cells are cleared.  The caller holds the inference lock.
    ErrorCode embed(const std::vector<int32_t> &tokens, std::vector<float> &embedding, std::string &errorDetail);

private:
    enum class SlotState {
        Idle,
        Prefill,
        Generating
    };

    struct Slot {
        int id=0;
        SlotState state=SlotState::Idle;
        SlotJob *job=nullptr;
        ErrorCode result=ErrorCode::Success;
        std::vector<int32_t> record;        // the tokens the slot's KV cells hold
        std::vector<int32_t> promptRecord;  // the record the prompt leaves behind it

        // prefill: the next chunk (multimodal) and the next token in it
        size_t chunk=0;
        int chunkPos=0;
        int nPast=0;                        // position of the next cell

        int32_t pending=-1;                 // sampled, waiting to be decoded
        bool hasPending=false;
        int outputIndex=-1;                 // batch index of the slot's logits in the last decode
        int generated=0;
        std::vector<int32_t> generatedInKv;

        std::chrono::steady_clock::time_point startTime;
        std::chrono::steady_clock::time_point generationStart;
    };

    /// Places \p job on \p slot: keeps the KV prefix cache_prompt allows and
    /// clears the rest of the slot's sequence.
    void start(Slot &slot, SlotJob &job);

    /// One decode of every active slot.
    void step();

    /// Evaluates the image chunks \p slot's prefill has reached; false when it failed.
    bool evalImages(Slot &slot, int nBatch);

    /// Adds \p slot's next prefill tokens, at most \p budget; returns how many.
    int addPrefill(Slot &slot, int budget);

    /// True when \p slot has no prompt left to decode.
    bool prefillDone(const Slot &slot) const;

    /// Samples \p slot from the logits at \p index of the last decode.
    void sample(Slot &slot, int index);

    /// The prompt is decoded: start generating, or end at maxTokens 0.
    void beginGeneration(Slot &slot);

    void finish(Slot &slot, ErrorCode result);

    llama_model *m_model;
    llama_context *m_ctx;
    llama_batch_ext *m_batch;
    std::vector<Slot> m_slots;
};

} // namespace arbiterAI

#endif//_ARBITERAI_SLOTENGINE_H_
