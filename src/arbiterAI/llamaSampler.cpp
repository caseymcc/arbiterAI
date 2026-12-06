#include "arbiterAI/llamaSampler.h"

#include <sampling.h>

namespace arbiterAI
{

namespace
{

/// The chain #956 built by hand: penalties over the last 64 tokens, top_p and
/// temperature; temperature 0 or unset samples greedily.
common_params_sampling samplingParams(const CompletionRequest &request)
{
    common_params_sampling params;

    params.samplers={
        COMMON_SAMPLER_TYPE_PENALTIES,
        COMMON_SAMPLER_TYPE_TOP_P,
        COMMON_SAMPLER_TYPE_TEMPERATURE,
    };
    params.penalty_last_n=64;
    params.penalty_repeat=1.0f;
    params.penalty_freq=static_cast<float>(request.frequency_penalty.value_or(0.0));
    params.penalty_present=static_cast<float>(request.presence_penalty.value_or(0.0));
    params.top_p=static_cast<float>(request.top_p.value_or(1.0));
    params.temp=request.temperature.has_value()&&*request.temperature>0.0
        ?static_cast<float>(*request.temperature):0.0f;
    if(request.seed.has_value())
        params.seed=static_cast<uint32_t>(*request.seed);
    params.no_perf=true;
    return params;
}

} // namespace

LlamaSampler::LlamaSampler(const llama_model *model, const CompletionRequest &request)
{
    common_params_sampling params=samplingParams(request);
    m_sampler=common_sampler_init(model, params);
}

LlamaSampler::~LlamaSampler()
{
    if(m_sampler)
        common_sampler_free(m_sampler);
}

llama_token LlamaSampler::sample(llama_context *ctx, int idx)
{
    return common_sampler_sample(m_sampler, ctx, idx);
}

void LlamaSampler::accept(llama_token token, bool generated)
{
    common_sampler_accept(m_sampler, token, generated);
}

} // namespace arbiterAI
