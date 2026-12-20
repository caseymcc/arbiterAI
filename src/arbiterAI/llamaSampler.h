#ifndef _arbiterAI_llamaSampler_h_
#define _arbiterAI_llamaSampler_h_

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/runtimeOptions.h"

#include <llama.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

struct common_sampler;

namespace arbiterAI
{

class ChatSession;

/// The sampling group of the GGUF's general.sampling.* values, the ones
/// llama.cpp reads: temperature, top_k, top_p, min_p, xtc_probability,
/// xtc_threshold, repeat_penalty, repeat_last_n, mirostat, mirostat_tau,
/// mirostat_eta and samplers (general.sampling.sequence, ';'-separated).
/// \p metadata returns a key's value as llama_model_meta_val_str prints it,
/// nullopt when the GGUF lacks it; a value that does not parse, or is outside
/// the registry's range, is left out.
RuntimeOptions ggufSamplingDefaults(const std::function<std::optional<std::string>(const std::string &key)> &metadata);
RuntimeOptions ggufSamplingDefaults(const llama_model *model);

/// \p request with each sampling field it leaves unset taken from \p config's
/// sampling group, else from \p gguf's; what all three leave unset gets
/// llama.cpp's default when the sampler is built.
CompletionRequest withSamplingDefaults(const CompletionRequest &request, const RuntimeOptions &config,
    const RuntimeOptions &gguf);

/// A penalty window (repeat_last_n, dry_penalty_last_n): -1, and anything past
/// \p trainContext, is \p trainContext; llama.cpp allocates the window up front.
int32_t historyWindow(int window, int32_t trainContext);

/// llama.cpp's defaults of the sampling group, by the registry's names.
nlohmann::json llamaSamplingDefaults();

/// Whether llama.cpp knows \p name as a sampler of the chain.
bool isLlamaSamplerName(const std::string &name);

/// The sampler both llama generation loops use: llama.cpp's common_sampler,
/// built from a CompletionRequest over the model's sampling defaults
/// (withSamplingDefaults).  llama-common stays behind this class: its headers
/// are included by llamaSampler.cpp only.
class LlamaSampler {
public:
    /// \p config: the loaded model's runtime options, whose sampling group
    /// holds the model's defaults.  \p session (the request's, null with an
    /// api_format override) adds its grammar and generation prompt; on a
    /// template with a reasoning block, the block's tags reach llama.cpp's
    /// reasoning-budget sampler, which keeps a lazy grammar off inside the
    /// block, and \p reasoningBudget 0 or more caps the block: counting
    /// starts at the template's start tag (already in the generation prompt,
    /// or generated) and, at the cap, the first end tag is forced.
    LlamaSampler(const llama_model *model, const CompletionRequest &request, const RuntimeOptions &config,
        const ChatSession *session=nullptr, std::optional<int> reasoningBudget=std::nullopt);
    ~LlamaSampler();

    LlamaSampler(const LlamaSampler &)=delete;
    LlamaSampler &operator=(const LlamaSampler &)=delete;

    /// false when a request field is outside its range or valid values, or
    /// common_sampler_init refused the parameters; error() says which
    bool valid() const { return m_sampler!=nullptr; }
    const std::string &error() const { return m_error; }
    /// Empty for grammars/reasoning or an excessively large sampling profile.
    const std::string &schedulingProfile() const { return m_schedulingProfile; }

    /// Samples the next token from the logits at \p idx of the last decode.
    llama_token sample(llama_context *ctx, int idx=-1);

    /// Verifies \p draft against the logits at \p indices of the last decode:
    /// the pending token's, then each draft token's.  Samples and accepts each
    /// token, as sample and accept do, until one differs from the draft (or
    /// ends the generation); returns them: the draft tokens the model kept,
    /// then its own next token.
    std::vector<llama_token> sampleAndAccept(llama_context *ctx, const std::vector<int> &indices,
        const std::vector<llama_token> &draft);

    /// Records \p token in the sampler's history (penalties, DRY); a prompt
    /// token is not \p generated.
    void accept(llama_token token, bool generated);

    /// Starts forcing the reasoning block's end tag now; false when there is
    /// no reasoning-budget sampler or it is not inside a block.
    bool forceReasoningEnd();

private:
    common_sampler *m_sampler;
    std::string m_error;
    std::string m_schedulingProfile;
};

} // namespace arbiterAI

#endif//_arbiterAI_llamaSampler_h_
