#include "arbiterAI/llamaSampler.h"

#include <sampling.h>
#include <spdlog/spdlog.h>

#include <cmath>
#include <cstdlib>

namespace arbiterAI
{

namespace
{

/// The request's sampling fields over llama.cpp's defaults (llama-server's);
/// a temperature that is 0 or unset samples greedily.
common_params_sampling samplingParams(const llama_model *model, const CompletionRequest &request)
{
    common_params_sampling params;
    const llama_vocab *vocab=llama_model_get_vocab(model);
    int32_t vocabSize=llama_vocab_n_tokens(vocab);

    params.temp=request.temperature.has_value()&&*request.temperature>0.0
        ?static_cast<float>(*request.temperature):0.0f;
    if(request.seed.has_value())
        params.seed=static_cast<uint32_t>(*request.seed);
    if(request.top_p.has_value())
        params.top_p=static_cast<float>(*request.top_p);
    if(request.frequency_penalty.has_value())
        params.penalty_freq=static_cast<float>(*request.frequency_penalty);
    if(request.presence_penalty.has_value())
        params.penalty_present=static_cast<float>(*request.presence_penalty);

    if(request.top_k.has_value())
        params.top_k=*request.top_k;
    if(request.min_p.has_value())
        params.min_p=static_cast<float>(*request.min_p);
    if(request.typical_p.has_value())
        params.typ_p=static_cast<float>(*request.typical_p);
    if(request.top_n_sigma.has_value())
        params.top_n_sigma=static_cast<float>(*request.top_n_sigma);
    if(request.min_keep.has_value())
        params.min_keep=*request.min_keep;
    if(request.repeat_penalty.has_value())
        params.penalty_repeat=static_cast<float>(*request.repeat_penalty);
    if(request.repeat_last_n.has_value())
        params.penalty_last_n=*request.repeat_last_n==-1?llama_model_n_ctx_train(model):*request.repeat_last_n;
    if(request.dry_multiplier.has_value())
        params.dry_multiplier=static_cast<float>(*request.dry_multiplier);
    if(request.dry_base.has_value())
        params.dry_base=static_cast<float>(*request.dry_base);
    if(request.dry_allowed_length.has_value())
        params.dry_allowed_length=*request.dry_allowed_length;
    if(request.dry_penalty_last_n.has_value())
        params.dry_penalty_last_n=*request.dry_penalty_last_n==-1?llama_model_n_ctx_train(model):*request.dry_penalty_last_n;
    if(request.dry_sequence_breakers.has_value())
        params.dry_sequence_breakers=*request.dry_sequence_breakers;
    if(request.xtc_probability.has_value())
        params.xtc_probability=static_cast<float>(*request.xtc_probability);
    if(request.xtc_threshold.has_value())
        params.xtc_threshold=static_cast<float>(*request.xtc_threshold);
    if(request.mirostat.has_value())
        params.mirostat=*request.mirostat;
    if(request.mirostat_tau.has_value())
        params.mirostat_tau=static_cast<float>(*request.mirostat_tau);
    if(request.mirostat_eta.has_value())
        params.mirostat_eta=static_cast<float>(*request.mirostat_eta);
    if(request.dynatemp_range.has_value())
        params.dynatemp_range=static_cast<float>(*request.dynatemp_range);
    if(request.dynatemp_exponent.has_value())
        params.dynatemp_exponent=static_cast<float>(*request.dynatemp_exponent);

    if(request.samplers.has_value())
    {
        params.samplers=common_sampler_types_from_names(*request.samplers);
        if(params.samplers.size()!=request.samplers->size())
            spdlog::warn("[llama] samplers: {} of {} names are unknown and were left out",
                request.samplers->size()-params.samplers.size(), request.samplers->size());
    }

    if(request.logit_bias.has_value())
    {
        for(const std::pair<const std::string, double> &entry:*request.logit_bias)
        {
            char *end=nullptr;
            long token=std::strtol(entry.first.c_str(), &end, 10);
            if(entry.first.empty()||*end!='\0'||token<0||token>=vocabSize)
            {
                spdlog::warn("[llama] logit_bias: '{}' is not a token id of this model, ignored", entry.first);
                continue;
            }
            params.logit_bias.push_back({static_cast<llama_token>(token), static_cast<float>(entry.second)});
        }
    }

    if(request.ignore_eos.value_or(false))
    {
        params.ignore_eos=true;
        for(llama_token token=0; token<vocabSize; ++token)
        {
            if(llama_vocab_is_eog(vocab, token))
                params.logit_bias.push_back({token, -INFINITY});
        }
    }

    params.no_perf=true;
    return params;
}

} // namespace

LlamaSampler::LlamaSampler(const llama_model *model, const CompletionRequest &request)
{
    common_params_sampling params=samplingParams(model, request);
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
