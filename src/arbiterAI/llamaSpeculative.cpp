#include "arbiterAI/llamaSpeculative.h"

#include <common.h>
#include <speculative.h>
#include <llama.h>
#include <spdlog/spdlog.h>

#include <map>
#include <stdexcept>

namespace arbiterAI
{

namespace
{

// runtime_options.speculative.types' names of upstream's types
const std::map<std::string, common_speculative_type> speculativeTypes={
    {"none", COMMON_SPECULATIVE_TYPE_NONE},
    {"draft", COMMON_SPECULATIVE_TYPE_DRAFT_SIMPLE},
    {"mtp", COMMON_SPECULATIVE_TYPE_DRAFT_MTP},
    {"ngram_simple", COMMON_SPECULATIVE_TYPE_NGRAM_SIMPLE},
    {"ngram_map_k", COMMON_SPECULATIVE_TYPE_NGRAM_MAP_K},
    {"ngram_map_k4v", COMMON_SPECULATIVE_TYPE_NGRAM_MAP_K4V},
    {"ngram_mod", COMMON_SPECULATIVE_TYPE_NGRAM_MOD},
    {"ngram_cache", COMMON_SPECULATIVE_TYPE_NGRAM_CACHE}
};

/// upstream's parameters of \p options; false with \p error for a type it lacks
bool speculativeParams(const RuntimeOptions &options, common_params_speculative &params, std::string &error)
{
    params.types.clear();
    for(const std::string &name:options.specTypes.value_or(std::vector<std::string>{}))
    {
        std::map<std::string, common_speculative_type>::const_iterator type=speculativeTypes.find(name);
        if(type==speculativeTypes.end())
        {
            error="speculative.types: unknown type '"+name+"'";
            return false;
        }
        if(type->second!=COMMON_SPECULATIVE_TYPE_NONE)
            params.types.push_back(type->second);
    }
    if(params.types.empty())
        params.types.push_back(COMMON_SPECULATIVE_TYPE_NONE);

    if(options.specNMax.has_value())
        params.draft.n_max=options.specNMax.value();
    if(options.specNMin.has_value())
        params.draft.n_min=options.specNMin.value();
    if(options.specPMin.has_value())
        params.draft.p_min=static_cast<float>(options.specPMin.value());
    return true;
}

} // namespace

bool speculationEnabled(const RuntimeOptions &options)
{
    for(const std::string &type:options.specTypes.value_or(std::vector<std::string>{}))
    {
        if(type!="none")
            return true;
    }
    return false;
}

int speculativeDraftMax(const RuntimeOptions &options)
{
    common_params_speculative params;
    std::string error;
    if(!speculationEnabled(options)||!speculativeParams(options, params, error))
        return 0;
    return common_speculative_n_max(&params);
}

std::unique_ptr<LlamaSpeculative> LlamaSpeculative::create(const RuntimeOptions &options, llama_context *ctx,
    std::string &error)
{
    error.clear();
    if(!speculationEnabled(options))
        return nullptr;

    common_params_speculative params;
    if(!speculativeParams(options, params, error))
        return nullptr;
    for(common_speculative_type type:params.types)
    {
        if(type==COMMON_SPECULATIVE_TYPE_DRAFT_SIMPLE||type==COMMON_SPECULATIVE_TYPE_DRAFT_MTP)
        {
            error="speculative.types: '"+common_speculative_type_to_str(type)+"' is not supported yet";
            return nullptr;
        }
    }

    // a rejected draft's cells are dropped from the sequence
    if(common_context_can_seq_rm(ctx)!=COMMON_CONTEXT_SEQ_RM_TYPE_PART)
    {
        spdlog::warn("[llama] speculative decoding is off: the model's memory cannot drop the cells of a rejected draft");
        return nullptr;
    }

    common_speculative *speculative=nullptr;
    try
    {
        speculative=common_speculative_init(params, llama_n_seq_max(ctx));
    }
    catch(const std::exception &e)
    {
        error=std::string("speculative decoding: ")+e.what();
        return nullptr;
    }
    if(!speculative)
    {
        error="speculative decoding: llama.cpp built no proposer of "+common_speculative_type_name_str(params.types);
        return nullptr;
    }
    spdlog::info("[llama] speculative decoding: {} (at most {} tokens drafted per step)",
        common_speculative_type_name_str(params.types), common_speculative_n_max(speculative));
    return std::unique_ptr<LlamaSpeculative>(new LlamaSpeculative(speculative));
}

LlamaSpeculative::LlamaSpeculative(common_speculative *speculative):
    m_speculative(speculative)
{
}

LlamaSpeculative::~LlamaSpeculative()
{
    common_speculative_free(m_speculative);
}

void LlamaSpeculative::begin(int seq, const std::vector<int32_t> &prompt)
{
    common_speculative_begin(m_speculative, seq, prompt);
}

void LlamaSpeculative::request(int seq, const std::vector<int32_t> *history, int32_t last, int pos, int nMax,
    std::vector<int32_t> *result)
{
    common_speculative_draft_params &params=common_speculative_get_draft_params(m_speculative, seq);
    params=common_speculative_draft_params{};
    params.drafting=true;
    params.n_max=nMax;
    params.pos0=pos;
    params.id_last=last;
    params.prompt=history;
    params.result=result;
}

void LlamaSpeculative::draft()
{
    common_speculative_draft(m_speculative);
}

void LlamaSpeculative::accept(int seq, int accepted)
{
    common_speculative_accept(m_speculative, seq, static_cast<uint16_t>(accepted));
}

} // namespace arbiterAI
