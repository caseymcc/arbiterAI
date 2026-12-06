#ifndef _arbiterAI_llamaSampler_h_
#define _arbiterAI_llamaSampler_h_

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/runtimeOptions.h"

#include <llama.h>

#include <functional>
#include <optional>
#include <string>

struct common_sampler;

namespace arbiterAI
{

/// The sampling group of the GGUF's general.sampling.* values, the ones
/// llama.cpp reads: temperature, top_k, top_p, min_p, xtc_probability,
/// xtc_threshold, repeat_penalty, repeat_last_n, mirostat, mirostat_tau,
/// mirostat_eta and samplers (general.sampling.sequence, ';'-separated).
/// \p metadata returns a key's value as llama_model_meta_val_str prints it,
/// nullopt when the GGUF lacks it; a value that does not parse is left out.
RuntimeOptions ggufSamplingDefaults(const std::function<std::optional<std::string>(const std::string &key)> &metadata);
RuntimeOptions ggufSamplingDefaults(const llama_model *model);

/// \p request with each sampling field it leaves unset taken from \p config's
/// sampling group, else from \p gguf's; what all three leave unset gets
/// llama.cpp's default when the sampler is built.
CompletionRequest withSamplingDefaults(const CompletionRequest &request, const RuntimeOptions &config,
    const RuntimeOptions &gguf);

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
    /// holds the model's defaults.
    LlamaSampler(const llama_model *model, const CompletionRequest &request, const RuntimeOptions &config);
    ~LlamaSampler();

    LlamaSampler(const LlamaSampler &)=delete;
    LlamaSampler &operator=(const LlamaSampler &)=delete;

    /// false when common_sampler_init refused the parameters
    bool valid() const { return m_sampler!=nullptr; }

    /// Samples the next token from the logits at \p idx of the last decode.
    llama_token sample(llama_context *ctx, int idx=-1);

    /// Records \p token in the sampler's history (penalties, DRY); a prompt
    /// token is not \p generated.
    void accept(llama_token token, bool generated);

private:
    common_sampler *m_sampler;
};

} // namespace arbiterAI

#endif//_arbiterAI_llamaSampler_h_
