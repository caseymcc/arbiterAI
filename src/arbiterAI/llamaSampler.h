#ifndef _arbiterAI_llamaSampler_h_
#define _arbiterAI_llamaSampler_h_

#include "arbiterAI/arbiterAI.h"

#include <llama.h>

struct common_sampler;

namespace arbiterAI
{

/// The sampler both llama generation loops use: llama.cpp's common_sampler,
/// built from a CompletionRequest.  llama-common stays behind this class: its
/// headers are included by llamaSampler.cpp only.
class LlamaSampler {
public:
    LlamaSampler(const llama_model *model, const CompletionRequest &request);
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
