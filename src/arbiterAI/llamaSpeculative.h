#ifndef _arbiterAI_llamaSpeculative_h_
#define _arbiterAI_llamaSpeculative_h_

#include "arbiterAI/runtimeOptions.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct common_speculative;
struct llama_context;

namespace arbiterAI
{

/// Whether \p options' speculative.types turn speculative decoding on.
bool speculationEnabled(const RuntimeOptions &options);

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
class LlamaSpeculative {
public:
    /// The speculative decoding \p options ask for on \p ctx, for each of its
    /// sequences; null with speculation off, and then a non-empty
    /// \p error says why the options cannot be applied.  A context whose
    /// memory cannot drop the cells of a rejected draft gets none, with a
    /// warning.  It clears \p ctx's memory: create it before the context is used.
    static std::unique_ptr<LlamaSpeculative> create(const RuntimeOptions &options, llama_context *ctx,
        std::string &error);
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

    /// Drafts every sequence request() asked for.
    void draft();

    /// The model kept \p accepted tokens of \p seq's last draft.
    void accept(int seq, int accepted);

private:
    explicit LlamaSpeculative(common_speculative *speculative);

    common_speculative *m_speculative;
};

} // namespace arbiterAI

#endif//_arbiterAI_llamaSpeculative_h_
