#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/chatFormat.h"

#include <sampling.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace arbiterAI
{

namespace
{

template<typename T>
void fallBack(std::optional<T> &value, const std::optional<T> &fallback)
{
    if(!value.has_value())
        value=fallback;
}

std::optional<double> parseNumber(const std::optional<std::string> &text)
{
    if(!text.has_value()||text->empty())
        return std::nullopt;
    char *end=nullptr;
    double value=std::strtod(text->c_str(), &end);
    if(*end!='\0')
        return std::nullopt;
    return value;
}

std::optional<int> parseInteger(const std::optional<std::string> &text)
{
    std::optional<double> value=parseNumber(text);
    if(!value.has_value()||*value!=static_cast<double>(static_cast<int>(*value)))
        return std::nullopt;
    return static_cast<int>(*value);
}

const std::vector<common_sampler_type> &chainSamplerTypes()
{
    static const std::vector<common_sampler_type> types={
        COMMON_SAMPLER_TYPE_PENALTIES, COMMON_SAMPLER_TYPE_DRY, COMMON_SAMPLER_TYPE_TOP_N_SIGMA,
        COMMON_SAMPLER_TYPE_TOP_K, COMMON_SAMPLER_TYPE_TYPICAL_P, COMMON_SAMPLER_TYPE_TOP_P,
        COMMON_SAMPLER_TYPE_MIN_P, COMMON_SAMPLER_TYPE_XTC, COMMON_SAMPLER_TYPE_TEMPERATURE,
    };
    return types;
}

/// The request's sampling fields over llama.cpp's defaults (llama-server's);
/// a temperature of 0 or less samples greedily, an unset one takes llama.cpp's
/// default (0.8).
common_params_sampling samplingParams(const llama_model *model, const CompletionRequest &request)
{
    common_params_sampling params;
    const llama_vocab *vocab=llama_model_get_vocab(model);
    int32_t vocabSize=llama_vocab_n_tokens(vocab);

    if(request.temperature.has_value())
        params.temp=std::max(static_cast<float>(*request.temperature), 0.0f);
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
        params.penalty_last_n=historyWindow(*request.repeat_last_n, llama_model_n_ctx_train(model));
    if(request.dry_multiplier.has_value())
        params.dry_multiplier=static_cast<float>(*request.dry_multiplier);
    if(request.dry_base.has_value())
        params.dry_base=static_cast<float>(*request.dry_base);
    if(request.dry_allowed_length.has_value())
        params.dry_allowed_length=*request.dry_allowed_length;
    if(request.dry_penalty_last_n.has_value())
        params.dry_penalty_last_n=historyWindow(*request.dry_penalty_last_n, llama_model_n_ctx_train(model));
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

RuntimeOptions ggufSamplingDefaults(const std::function<std::optional<std::string>(const std::string &key)> &metadata)
{
    auto value=[&metadata](llama_model_meta_key key) { return metadata(llama_model_meta_key_str(key)); };

    RuntimeOptions defaults;
    defaults.temperature=parseNumber(value(LLAMA_MODEL_META_KEY_SAMPLING_TEMP));
    defaults.topK=parseInteger(value(LLAMA_MODEL_META_KEY_SAMPLING_TOP_K));
    defaults.topP=parseNumber(value(LLAMA_MODEL_META_KEY_SAMPLING_TOP_P));
    defaults.minP=parseNumber(value(LLAMA_MODEL_META_KEY_SAMPLING_MIN_P));
    defaults.xtcProbability=parseNumber(value(LLAMA_MODEL_META_KEY_SAMPLING_XTC_PROBABILITY));
    defaults.xtcThreshold=parseNumber(value(LLAMA_MODEL_META_KEY_SAMPLING_XTC_THRESHOLD));
    defaults.repeatPenalty=parseNumber(value(LLAMA_MODEL_META_KEY_SAMPLING_PENALTY_REPEAT));
    defaults.repeatLastN=parseInteger(value(LLAMA_MODEL_META_KEY_SAMPLING_PENALTY_LAST_N));
    defaults.mirostat=parseInteger(value(LLAMA_MODEL_META_KEY_SAMPLING_MIROSTAT));
    defaults.mirostatTau=parseNumber(value(LLAMA_MODEL_META_KEY_SAMPLING_MIROSTAT_TAU));
    defaults.mirostatEta=parseNumber(value(LLAMA_MODEL_META_KEY_SAMPLING_MIROSTAT_ETA));

    RuntimeOptions checked;
    std::vector<std::string> errors;
    if(!parseRuntimeOptions(runtimeOptionsToJson(defaults), checked, errors))
    {
        for(const std::string &error:errors)
            spdlog::warn("[llama] GGUF general.sampling: {}, left out", error);
    }

    std::optional<std::string> sequence=value(LLAMA_MODEL_META_KEY_SAMPLING_SEQUENCE);
    if(sequence.has_value()&&!sequence->empty())
        checked.samplers=string_split<std::string>(*sequence, ';');
    return checked;
}

RuntimeOptions ggufSamplingDefaults(const llama_model *model)
{
    return ggufSamplingDefaults([model](const std::string &key) -> std::optional<std::string>
    {
        char buffer[512];
        if(llama_model_meta_val_str(model, key.c_str(), buffer, sizeof(buffer))<0)
            return std::nullopt;
        return std::string(buffer);
    });
}

CompletionRequest withSamplingDefaults(const CompletionRequest &request, const RuntimeOptions &config,
    const RuntimeOptions &gguf)
{
    RuntimeOptions defaults=gguf;
    defaults.mergeFrom(config);

    CompletionRequest resolved=request;
    fallBack(resolved.temperature, defaults.temperature);
    fallBack(resolved.top_k, defaults.topK);
    fallBack(resolved.top_p, defaults.topP);
    fallBack(resolved.min_p, defaults.minP);
    fallBack(resolved.typical_p, defaults.typicalP);
    fallBack(resolved.top_n_sigma, defaults.topNSigma);
    fallBack(resolved.min_keep, defaults.minKeep);
    fallBack(resolved.repeat_penalty, defaults.repeatPenalty);
    fallBack(resolved.repeat_last_n, defaults.repeatLastN);
    fallBack(resolved.presence_penalty, defaults.presencePenalty);
    fallBack(resolved.frequency_penalty, defaults.frequencyPenalty);
    fallBack(resolved.dry_multiplier, defaults.dryMultiplier);
    fallBack(resolved.dry_base, defaults.dryBase);
    fallBack(resolved.dry_allowed_length, defaults.dryAllowedLength);
    fallBack(resolved.dry_penalty_last_n, defaults.dryPenaltyLastN);
    fallBack(resolved.dry_sequence_breakers, defaults.drySequenceBreakers);
    fallBack(resolved.xtc_probability, defaults.xtcProbability);
    fallBack(resolved.xtc_threshold, defaults.xtcThreshold);
    fallBack(resolved.mirostat, defaults.mirostat);
    fallBack(resolved.mirostat_tau, defaults.mirostatTau);
    fallBack(resolved.mirostat_eta, defaults.mirostatEta);
    fallBack(resolved.dynatemp_range, defaults.dynatempRange);
    fallBack(resolved.dynatemp_exponent, defaults.dynatempExponent);
    fallBack(resolved.samplers, defaults.samplers);
    return resolved;
}

int32_t historyWindow(int window, int32_t trainContext)
{
    if(window==-1||window>trainContext)
        return trainContext;
    return window;
}

nlohmann::json llamaSamplingDefaults()
{
    const common_params_sampling params;
    std::vector<std::string> samplers;
    for(common_sampler_type type:params.samplers)
        samplers.push_back(common_sampler_type_to_str(type));

    return {
        {"temperature", params.temp}, {"top_k", params.top_k}, {"top_p", params.top_p}, {"min_p", params.min_p},
        {"typical_p", params.typ_p}, {"top_n_sigma", params.top_n_sigma}, {"min_keep", params.min_keep},
        {"repeat_penalty", params.penalty_repeat}, {"repeat_last_n", params.penalty_last_n},
        {"presence_penalty", params.penalty_present}, {"frequency_penalty", params.penalty_freq},
        {"dry_multiplier", params.dry_multiplier}, {"dry_base", params.dry_base},
        {"dry_allowed_length", params.dry_allowed_length}, {"dry_penalty_last_n", params.dry_penalty_last_n},
        {"dry_sequence_breakers", params.dry_sequence_breakers},
        {"xtc_probability", params.xtc_probability}, {"xtc_threshold", params.xtc_threshold},
        {"mirostat", params.mirostat}, {"mirostat_tau", params.mirostat_tau}, {"mirostat_eta", params.mirostat_eta},
        {"dynatemp_range", params.dynatemp_range}, {"dynatemp_exponent", params.dynatemp_exponent},
        {"samplers", samplers}
    };
}

bool isLlamaSamplerName(const std::string &name)
{
    std::vector<common_sampler_type> types=common_sampler_types_from_names({name});
    return types.size()==1&&std::find(chainSamplerTypes().begin(), chainSamplerTypes().end(), types[0])!=chainSamplerTypes().end();
}

LlamaSampler::LlamaSampler(const llama_model *model, const CompletionRequest &request, const RuntimeOptions &config,
    const ChatSession *session, std::optional<int> reasoningBudget):
    m_sampler(nullptr)
{
    nlohmann::json fields;
    samplingFieldsToJson(fields, request);
    std::vector<std::string> errors;
    if(!checkSamplingFields(fields, errors))
    {
        m_error=errors.front();
        return;
    }

    const CompletionRequest resolved=withSamplingDefaults(request, config, ggufSamplingDefaults(model));
    common_params_sampling params=samplingParams(model, resolved);
    // llama-common throws for a grammar that does not parse, a banned EOG
    // token with a grammar, or a grammar the generation prompt does not fit
    try
    {
        if(session)
        {
            session->applySampling(params);
            // as llama-server: the tags whenever the template has a reasoning
            // block, so a lazy grammar stays off inside it with no budget set
            if(session->supportsThinking()&&!session->thinkingStartTag().empty()&&!session->thinkingEndTags().empty())
            {
                const llama_vocab *vocab=llama_model_get_vocab(model);
                params.reasoning_budget_tokens=reasoningBudget.value_or(-1);
                params.reasoning_budget_start=common_tokenize(vocab, session->thinkingStartTag(), false, true);
                for(const std::string &tag:session->thinkingEndTags())
                    params.reasoning_budget_end.push_back(common_tokenize(vocab, tag, false, true));
                params.reasoning_budget_forced=params.reasoning_budget_end.front();
                if(session->generationPromptOpensReasoning())
                {
                    // The sampler is fed the generation prompt: with budget 0 its
                    // start tag starts the forcing, and the prompt's text after the
                    // tag would count as the forced tokens. The forced sequence
                    // starts with that text, so the end tag is still generated.
                    const std::string &prompt=session->generationPrompt();
                    std::string tail=prompt.substr(prompt.rfind(session->thinkingStartTag())+session->thinkingStartTag().size());
                    if(reasoningBudget.value_or(-1)==0&&!tail.empty())
                    {
                        llama_tokens forced=common_tokenize(vocab, tail, false, true);
                        forced.insert(forced.end(), params.reasoning_budget_forced.begin(), params.reasoning_budget_forced.end());
                        params.reasoning_budget_forced=forced;
                    }
                }
            }
        }
        if(params.grammar.empty()&&params.reasoning_budget_start.empty())
        {
            nlohmann::json profile=nlohmann::json::object();
            samplingFieldsToJson(profile, resolved);
            if(resolved.temperature) profile["temperature"]=*resolved.temperature;
            if(resolved.top_p) profile["top_p"]=*resolved.top_p;
            if(resolved.presence_penalty) profile["presence_penalty"]=*resolved.presence_penalty;
            if(resolved.frequency_penalty) profile["frequency_penalty"]=*resolved.frequency_penalty;
            m_schedulingProfile=profile.dump();
            if(m_schedulingProfile.size()>8192)
                m_schedulingProfile.clear();
        }
        m_sampler=common_sampler_init(model, params);
    }
    catch(const std::exception &e)
    {
        m_error=std::string("llama.cpp refused the request's sampling parameters: ")+e.what();
        return;
    }
    if(!m_sampler)
        m_error="llama.cpp refused the request's sampling parameters";
    else
        spdlog::debug("[llama] sampler chain: {}", common_sampler_print(m_sampler));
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

std::vector<llama_token> LlamaSampler::sampleAndAccept(llama_context *ctx, const std::vector<int> &indices,
    const std::vector<llama_token> &draft)
{
    return common_sampler_sample_and_accept_n(m_sampler, ctx, indices, draft);
}

void LlamaSampler::accept(llama_token token, bool generated)
{
    common_sampler_accept(m_sampler, token, generated);
}

bool LlamaSampler::forceReasoningEnd()
{
    return common_sampler_reasoning_budget_force(m_sampler);
}

} // namespace arbiterAI
