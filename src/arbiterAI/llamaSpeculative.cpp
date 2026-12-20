#include "arbiterAI/llamaSpeculative.h"
#include "arbiterAI/llamaParams.h"

#include <common.h>
#include <speculative.h>
#include <llama.h>
#include <gguf.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <limits>
#include <cstring>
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

bool speculationUsesDraftModel(const RuntimeOptions &options)
{
    const std::vector<std::string> types=options.specTypes.value_or(std::vector<std::string>{});
    return std::find(types.begin(), types.end(), "draft")!=types.end();
}

bool speculationUsesMtp(const RuntimeOptions &options)
{
    const std::vector<std::string> types=options.specTypes.value_or(std::vector<std::string>{});
    return std::find(types.begin(), types.end(), "mtp")!=types.end();
}

bool ggufHasMtpLayers(const std::string &path)
{
    const std::vector<common_speculative_type> types=common_speculative_types_from_gguf(path);
    if(!types.empty())
        return std::find(types.begin(), types.end(), COMMON_SPECULATIVE_TYPE_DRAFT_MTP)!=types.end();

    // a split model's primary shard has the metadata, but its MTP tensors
    // are in the shard that holds the last block
    std::unique_ptr<gguf_context, decltype(&gguf_free)> metadata(
        gguf_init_from_file(path.c_str(), {true, nullptr}), gguf_free);
    if(!metadata)
        return false;
    const int64_t arch=gguf_find_key(metadata.get(), "general.architecture");
    if(arch<0||gguf_get_kv_type(metadata.get(), arch)!=GGUF_TYPE_STRING)
        return false;
    const std::string key=std::string(gguf_get_val_str(metadata.get(), arch))+".nextn_predict_layers";
    const int64_t layers=gguf_find_key(metadata.get(), key.c_str());
    return layers>=0&&gguf_get_kv_type(metadata.get(), layers)==GGUF_TYPE_UINT32
        &&gguf_get_val_u32(metadata.get(), layers)>0;
}

int speculativeRollbackCells(const RuntimeOptions &options)
{
    common_params_speculative params;
    std::string error;
    if(!speculationEnabled(options)||!speculativeParams(options, params, error))
        return 0;
    return static_cast<int>(params.need_n_rs_seq());
}

bool draftVocabCompatible(const llama_model *target, const llama_model *draft)
{
    return common_speculative_are_compatible(target, draft);
}

std::unique_ptr<LlamaSpeculative> LlamaSpeculative::create(const RuntimeOptions &options, llama_model *model,
    llama_context *ctx, llama_model *draftModel, std::string &error)
{
    error.clear();
    if(!speculationEnabled(options))
        return nullptr;

    common_params_speculative params;
    if(!speculativeParams(options, params, error))
        return nullptr;
    const bool usesDraft=speculationUsesDraftModel(options);
    const bool usesMtp=speculationUsesMtp(options);
    if(usesDraft&&usesMtp)
    {
        error="speculative.types: draft and mtp cannot be combined (each drafts on a context of its own)";
        return nullptr;
    }
    if(usesDraft&&!draftModel)
    {
        error="speculative.types: draft needs speculative.draft_model";
        return nullptr;
    }
    if(usesMtp&&llama_model_n_layer_nextn(model)<=0)
    {
        error="speculative.types: the model has no MTP layers for mtp";
        return nullptr;
    }

    // a rejected draft's cells are dropped from the sequence: any of them,
    // or a hybrid model's last n_rs_seq
    int maxDraft=std::numeric_limits<int>::max();
    const common_context_seq_rm_type removal=common_context_can_seq_rm(ctx);
    if(removal==COMMON_CONTEXT_SEQ_RM_TYPE_RS)
    {
        maxDraft=static_cast<int>(llama_n_rs_seq(ctx));
    }
    else if(removal!=COMMON_CONTEXT_SEQ_RM_TYPE_PART)
    {
        spdlog::warn("[llama] speculative decoding is off: the model's memory cannot drop the cells of a rejected draft"
            " (a recurrent or hybrid model speculates with mtp only)");
        return nullptr;
    }

    llama_context *draftCtx=nullptr;
    if(usesDraft||usesMtp)
    {
        // as many cells per sequence as the model's, one output per sequence
        const uint32_t sequences=llama_n_seq_max(ctx);
        llama_context_params draftParams=buildContextParams(options, llama_n_ctx(ctx)/sequences);
        draftParams.n_outputs_max=sequences;
        draftParams.n_outputs_max_per_seq=1;
        draftParams.n_rs_seq=0;
        // mtp keeps the model's cache types (buildContextParams set them); a draft model f16
        if(!usesMtp)
        {
            draftParams.type_k=GGML_TYPE_F16;
            draftParams.type_v=GGML_TYPE_F16;
        }
        if(options.specCacheTypeK.has_value()&&kvCacheType(options.specCacheTypeK.value())!=GGML_TYPE_COUNT)
            draftParams.type_k=kvCacheType(options.specCacheTypeK.value());
        if(options.specCacheTypeV.has_value()&&kvCacheType(options.specCacheTypeV.value())!=GGML_TYPE_COUNT)
            draftParams.type_v=kvCacheType(options.specCacheTypeV.value());
        if(usesMtp)
        {
            // the MTP layers of the model, reading its hidden states
            draftParams.ctx_type=LLAMA_CONTEXT_TYPE_MTP;
            draftParams.ctx_other=ctx;
        }
        draftCtx=llama_init_from_model(usesMtp?model:draftModel, draftParams);
        if(!draftCtx)
        {
            error=std::string("speculative decoding: llama.cpp could not create the ")+(usesMtp?"MTP":"draft model's")
                +" context ("+std::to_string(draftParams.n_ctx)+" cells)";
            return nullptr;
        }
        if(common_context_can_seq_rm(draftCtx)!=COMMON_CONTEXT_SEQ_RM_TYPE_PART)
        {
            llama_free(draftCtx);
            error=std::string("speculative decoding: the ")+(usesMtp?"MTP":"draft model's")
                +" context's memory cannot drop the cells of a rejected draft";
            return nullptr;
        }
        params.draft.ctx_tgt=ctx;
        params.draft.ctx_dft=draftCtx;
    }

    common_speculative *speculative=nullptr;
    try
    {
        speculative=common_speculative_init(params, llama_n_seq_max(ctx));
    }
    catch(const std::exception &e)
    {
        error=std::string("speculative decoding: ")+e.what();
    }
    if(!speculative&&error.empty())
        error="speculative decoding: llama.cpp built no proposer of "+common_speculative_type_name_str(params.types);
    if(!speculative)
    {
        if(draftCtx)
            llama_free(draftCtx);
        return nullptr;
    }
    spdlog::info("[llama] speculative decoding: {} (at most {} tokens drafted per step)",
        common_speculative_type_name_str(params.types), common_speculative_n_max(speculative));
    return std::unique_ptr<LlamaSpeculative>(new LlamaSpeculative(speculative, ctx, draftCtx, maxDraft,
        usesMtp?static_cast<size_t>(llama_model_n_embd_out(model))*sizeof(float):0));
}

LlamaSpeculative::LlamaSpeculative(common_speculative *speculative, llama_context *target, llama_context *draft,
    int maxDraft, size_t drafterBytes):
    m_speculative(speculative),
    m_targetCtx(target),
    m_draftCtx(draft),
    m_maxDraft(maxDraft),
    m_drafterBytes(drafterBytes),
    m_emptyDrafter(drafterBytes, 0),
    m_batch(std::make_unique<common_batch>(target)),
    m_valid(llama_n_seq_max(target), true),
    m_inBatch(llama_n_seq_max(target), false),
    m_requiresDrafterState(drafterBytes>0)
{
}

LlamaSpeculative::~LlamaSpeculative()
{
    // the drafter uses the draft context
    common_speculative_free(m_speculative);
    if(m_draftCtx)
        llama_free(m_draftCtx);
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
    m_requested.emplace_back(seq, pos);
}

void LlamaSpeculative::draft()
{
    common_speculative_draft(m_speculative);
    // drafting decoded the draft on the draft context: it is decoded again
    // with the model's batch, from the pending token on
    for(const std::pair<int, int> &requested:m_requested)
        removeCells(requested.first, requested.second, -1);
    m_requested.clear();
}

void LlamaSpeculative::accept(int seq, int accepted)
{
    common_speculative_accept(m_speculative, seq, static_cast<uint16_t>(accepted));
}

void LlamaSpeculative::clearBatch()
{
    m_batch->clear();
    std::fill(m_inBatch.begin(), m_inBatch.end(), false);
}

void LlamaSpeculative::add(int32_t token, int pos, int seq)
{
    m_batch->add(token, pos, seq, false);
    m_inBatch.at(seq)=true;
}

bool LlamaSpeculative::process()
{
    for(size_t seq=0; seq<m_valid.size(); ++seq)
    {
        if(m_inBatch[seq]&&!m_valid[seq])
            return false;
    }
    if(m_batch->size()==0||common_speculative_process(m_speculative, *m_batch))
        return true;
    for(size_t seq=0; seq<m_valid.size(); ++seq)
    {
        if(m_inBatch[seq])
            m_valid[seq]=false;
    }
    return false;
}

bool LlamaSpeculative::removeCells(int seq, int p0, int p1)
{
    const bool removed=!(m_removeFailureForTest&&m_removeFailureForTest(seq, p0, p1))
        &&(!m_draftCtx||llama_memory_seq_rm(llama_get_memory(m_draftCtx), seq, p0, p1));
    if(!removed)
        m_valid.at(seq)=false;
    else if(p0<=0&&p1<0)
    {
        m_valid.at(seq)=true;
        resetBoundaryState(seq);
    }
    return removed;
}

void LlamaSpeculative::clearCells()
{
    if(m_draftCtx)
        llama_memory_clear(llama_get_memory(m_draftCtx), true);
    std::fill(m_valid.begin(), m_valid.end(), true);
    for(size_t seq=0; seq<m_valid.size(); ++seq)
        resetBoundaryState(static_cast<int>(seq));
    m_requested.clear();
}

void LlamaSpeculative::resetBoundaryState(int seq)
{
    if(!m_requiresDrafterState)
        return;
    if(!common_speculative_get_state(m_speculative, seq, m_emptyDrafter)||m_emptyDrafter.size()!=m_drafterBytes)
    {
        m_valid.at(seq)=false;
        return;
    }
    std::fill(m_emptyDrafter.begin(), m_emptyDrafter.end(), 0);
    common_speculative_set_state(m_speculative, seq, m_emptyDrafter);
}

bool LlamaSpeculative::saveState(int seq, std::vector<uint8_t> &context, std::vector<uint8_t> &drafter) const
{
    context.clear();
    drafter.clear();
    if(!valid(seq))
        return false;
    if(m_draftCtx)
    {
        const size_t size=llama_state_seq_get_size_ext(m_draftCtx, seq, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY);
        context.resize(size);
        if(size==0||llama_state_seq_get_data_ext(m_draftCtx, context.data(), size, seq,
            LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY)!=size)
        {
            context.clear();
            return false;
        }
    }
    const bool saved=common_speculative_get_state(m_speculative, seq, drafter);
    return !m_requiresDrafterState||(saved&&!drafter.empty());
}

bool LlamaSpeculative::loadState(int seq, const std::vector<uint8_t> &context, const std::vector<uint8_t> &drafter)
{
    // PARTIAL_ONLY cannot repair arbitrary damage to the ordinary KV prefix.
    if(!valid(seq)||(m_draftCtx&&context.empty())||(!m_draftCtx&&!context.empty())
        ||(m_requiresDrafterState&&drafter.empty()))
    {
        m_valid.at(seq)=false;
        return false;
    }
    if(m_draftCtx&&llama_state_seq_set_data_ext(m_draftCtx, context.data(), context.size(), seq,
        LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY)!=context.size())
    {
        m_valid.at(seq)=false;
        return false;
    }
    common_speculative_set_state(m_speculative, seq, drafter);
    if(m_requiresDrafterState)
    {
        std::vector<uint8_t> restored;
        if(!common_speculative_get_state(m_speculative, seq, restored)||restored!=drafter)
        {
            m_valid.at(seq)=false;
            return false;
        }
    }
    return true;
}

bool LlamaSpeculative::sessionSizes(int seq, size_t &contextBytes, size_t &drafterBytes) const
{
    contextBytes=m_draftCtx?llama_state_seq_get_size_ext(m_draftCtx, seq, LLAMA_STATE_SEQ_FLAGS_NONE):0;
    drafterBytes=m_drafterBytes;
    if(!sessionSynchronized(seq))
        return false;
    return !m_draftCtx||contextBytes>0;
}

bool LlamaSpeculative::sessionSynchronized(int seq) const
{
    return valid(seq)&&(!m_draftCtx
        ||llama_memory_seq_pos_max(llama_get_memory(m_targetCtx), seq)
            ==llama_memory_seq_pos_max(llama_get_memory(m_draftCtx), seq));
}

bool LlamaSpeculative::saveSession(int seq, uint8_t *context, size_t contextBytes,
    uint8_t *drafter, size_t drafterBytes) const
{
    size_t expectedContext=0, expectedDrafter=0;
    if(!sessionSizes(seq, expectedContext, expectedDrafter)
        ||contextBytes!=expectedContext||drafterBytes!=expectedDrafter)
        return false;
    if(m_draftCtx&&llama_state_seq_get_data_ext(m_draftCtx, context, contextBytes, seq,
        LLAMA_STATE_SEQ_FLAGS_NONE)!=contextBytes)
        return false;
    if(drafterBytes)
    {
        std::vector<uint8_t> state(drafterBytes);
        if(!common_speculative_get_state(m_speculative, seq, state)||state.size()!=drafterBytes)
            return false;
        std::memcpy(drafter, state.data(), drafterBytes);
    }
    return true;
}

bool LlamaSpeculative::loadPayload(int seq, const uint8_t *context, size_t contextBytes,
    const uint8_t *drafter, size_t drafterBytes, bool partial)
{
    if(!valid(seq)||(m_draftCtx?contextBytes==0:contextBytes!=0)||drafterBytes!=m_drafterBytes)
    {
        m_valid.at(seq)=false;
        return false;
    }
    if(m_draftCtx&&llama_state_seq_set_data_ext(m_draftCtx, context, contextBytes, seq,
        partial?LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY:LLAMA_STATE_SEQ_FLAGS_NONE)!=contextBytes)
    {
        m_valid.at(seq)=false;
        return false;
    }
    if(drafterBytes)
    {
        std::vector<uint8_t> state(drafter, drafter+drafterBytes);
        common_speculative_set_state(m_speculative, seq, state);
        std::vector<uint8_t> restored(drafterBytes);
        if(!common_speculative_get_state(m_speculative, seq, restored)||restored!=state)
        {
            m_valid.at(seq)=false;
            return false;
        }
    }
    return true;
}

bool LlamaSpeculative::loadSession(int seq, const uint8_t *context, size_t contextBytes,
    const uint8_t *drafter, size_t drafterBytes)
{
    if(loadPayload(seq, context, contextBytes, drafter, drafterBytes, false)&&sessionSynchronized(seq))
        return true;
    m_valid.at(seq)=false;
    return false;
}

bool LlamaSpeculative::loadCheckpoint(int seq, const uint8_t *context, size_t contextBytes,
    const uint8_t *drafter, size_t drafterBytes)
{
    return loadPayload(seq, context, contextBytes, drafter, drafterBytes, true);
}

void LlamaSpeculative::clearSequence(int seq)
{
    removeCells(seq, -1, -1);
    common_speculative_get_draft_params(m_speculative, seq)=common_speculative_draft_params{};
    common_speculative_begin(m_speculative, seq, {});
    if(m_drafterBytes)
        common_speculative_set_state(m_speculative, seq, m_emptyDrafter);
    m_requested.erase(std::remove_if(m_requested.begin(), m_requested.end(),
        [seq](const std::pair<int, int> &request) { return request.first==seq; }), m_requested.end());
}

} // namespace arbiterAI
