#ifndef _arbiterAI_llamaSpeculative_h_
#define _arbiterAI_llamaSpeculative_h_

#include "arbiterAI/runtimeOptions.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct common_batch;
struct common_speculative;
struct llama_context;
struct llama_model;

namespace arbiterAI
{

/// Whether \p options' speculative.types turn speculative decoding on.
bool speculationEnabled(const RuntimeOptions &options);

/// Whether \p options' speculative.types include draft, which runs draft_model.
bool speculationUsesDraftModel(const RuntimeOptions &options);

/// Whether \p options' speculative.types include mtp, which drafts with the
/// model's own multi-token-prediction layers.
bool speculationUsesMtp(const RuntimeOptions &options);

/// Whether the GGUF at \p path has MTP layers: common_speculative_types_from_gguf,
/// or the primary shard's nextn_predict_layers metadata for a split model.
bool ggufHasMtpLayers(const std::string &path);

/// The recurrent-state snapshots per sequence the model's context keeps for
/// \p options (n_rs_seq), so a hybrid model can drop a rejected draft: the
/// mtp draft length; 0 without mtp.
int speculativeRollbackCells(const RuntimeOptions &options);

/// Whether \p draft can draft for \p target: their vocabularies match
/// (common_speculative_are_compatible).
bool draftVocabCompatible(const llama_model *target, const llama_model *draft);

/// The most tokens one step drafts for a slot with \p options
/// (common_speculative_n_max); 0 with speculation off.
int speculativeDraftMax(const RuntimeOptions &options);

/// The speculative decoding of one llama_context: llama.cpp's
/// common_speculative, which keeps the draft state of each of the context's
/// sequences (a SlotEngine's slots).  llama-common stays behind this class:
/// its headers are included by llamaSpeculative.cpp only.
///
/// Each step a slot that generates asks for a draft (request), the engine
/// drafts every asked slot at once (draft), decodes the slot's pending token
/// with the draft, verifies it (LlamaSampler::sampleAndAccept) and reports how
/// many draft tokens the model kept (accept).
///
/// With a draft model or MTP the draft context follows the model's: every
/// token the engine decodes for a speculating slot is added (add) and decoded
/// on it too (process), and every cell the engine drops from a sequence is
/// dropped from it (removeCells, clearCells).  MTP reads the model's hidden
/// state of each token by its index in the decoded batch: the speculating
/// slots' tokens must come first in it, in the order they were added.
class LlamaSpeculative {
public:
    /// The speculative decoding \p options ask for on \p ctx, for each of its
    /// sequences; null with speculation off, and then a non-empty
    /// \p error says why the options cannot be applied.  The draft type
    /// drafts with \p draftModel (draftVocabCompatible with \p model, ctx's
    /// model), on a context of its own with \p ctx's size; mtp with \p model's
    /// MTP layers (loaded with load_mtp), on an MTP context of its own.  A
    /// context whose memory cannot drop the cells of a rejected draft gets
    /// none, with a warning; a hybrid model's can drop as many as its n_rs_seq
    /// (speculativeRollbackCells).  It clears \p ctx's memory: create it
    /// before the context is used.
    static std::unique_ptr<LlamaSpeculative> create(const RuntimeOptions &options, llama_model *model,
        llama_context *ctx, llama_model *draftModel, std::string &error);
    ~LlamaSpeculative();

    LlamaSpeculative(const LlamaSpeculative &)=delete;
    LlamaSpeculative &operator=(const LlamaSpeculative &)=delete;

    /// \p seq starts a generation after \p prompt.
    void begin(int seq, const std::vector<int32_t> &prompt);

    /// Asks for a draft of at most \p nMax tokens for \p seq, at the next
    /// draft(): \p history holds the tokens in the sequence's cells, \p last
    /// the token decoded next, at position \p pos.  \p result receives the
    /// draft; both must live until draft() returns.
    void request(int seq, const std::vector<int32_t> *history, int32_t last, int pos, int nMax,
        std::vector<int32_t> *result);

    /// The most tokens a draft may hold: what the context can drop again.
    int maxDraft() const { return m_maxDraft; }

    /// Drafts every sequence request() asked for.
    void draft();

    /// The model kept \p accepted tokens of \p seq's last draft.
    void accept(int seq, int accepted);

    /// Starts the batch of the next decode.
    void clearBatch();
    /// \p token goes into the next decode, at \p pos of \p seq.
    void add(int32_t token, int pos, int seq);
    /// The engine decoded the batch: the draft context decodes it too; false
    /// when it failed.
    bool process();

    /// Drop \p seq's draft cells from \p p0 to \p p1 (-1: the end).
    /// A refusal disables reuse until a full sequence clear succeeds.
    bool removeCells(int seq, int p0, int p1);
    bool valid(int seq) const { return m_valid.at(seq); }
    bool requiresBoundaryState() const { return m_requiresDrafterState; }
    /// The engine dropped every cell.
    void clearCells();

    /// For a context checkpoint of \p seq: the draft context's state that its
    /// memory cannot roll back, and the drafter's own; false if required
    /// state is unavailable or the sequence is inconsistent.
    bool saveState(int seq, std::vector<uint8_t> &context, std::vector<uint8_t> &drafter) const;
    /// Restore a complete saveState snapshot, checking the drafter's readback.
    /// PARTIAL_ONLY snapshots cannot repair an inconsistent ordinary KV prefix.
    bool loadState(int seq, const std::vector<uint8_t> &context, const std::vector<uint8_t> &drafter);

    /// Full host draft-sequence state, distinct from partial rollback checkpoints.
    /// Call on the engine thread under its inference mutex. Size queries allocate no full-state payload.
    bool sessionSizes(int seq, size_t &contextBytes, size_t &drafterBytes) const;
    bool sessionSynchronized(int seq) const;
    /// Upstream's vector-only drafter API needs at most this much charged scratch.
    size_t sessionScratchBytes() const { return 2*m_drafterBytes; }
    bool saveSession(int seq, uint8_t *context, size_t contextBytes, uint8_t *drafter, size_t drafterBytes) const;
    bool loadSession(int seq, const uint8_t *context, size_t contextBytes,
        const uint8_t *drafter, size_t drafterBytes);
    bool loadCheckpoint(int seq, const uint8_t *context, size_t contextBytes,
        const uint8_t *drafter, size_t drafterBytes);
    /// Clears only this destination, including the MTP carry-over row.
    void clearSequence(int seq);

private:
    friend class SlotSessionStateTest;

    bool loadPayload(int seq, const uint8_t *context, size_t contextBytes,
        const uint8_t *drafter, size_t drafterBytes, bool partial);
    LlamaSpeculative(common_speculative *speculative, llama_context *target, llama_context *draft, int maxDraft, size_t drafterBytes);
    void resetBoundaryState(int seq);

    friend struct SlotEngineTestAccess;
    common_speculative *m_speculative;
    llama_context *m_targetCtx;        // borrowed; the engine destroys the proposer before its target
    llama_context *m_draftCtx;          // owned: the draft model's or the MTP context; null for n-gram types
    int m_maxDraft;
    size_t m_drafterBytes; // b12977 MTP: one n_embd_out float row; other supported types: zero
    std::vector<uint8_t> m_emptyDrafter; // fixed engine state, for allocation-free failure cleanup
    std::unique_ptr<common_batch> m_batch;
    std::vector<std::pair<int, int>> m_requested; // the sequences of the next draft(), with their pos
    std::vector<bool> m_valid;
    std::vector<bool> m_inBatch;
    bool m_requiresDrafterState;
    std::function<bool(int, int, int)> m_removeFailureForTest;
};

} // namespace arbiterAI

#endif//_arbiterAI_llamaSpeculative_h_
