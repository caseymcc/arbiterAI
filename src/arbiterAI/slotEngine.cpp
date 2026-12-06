#include "arbiterAI/slotEngine.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/providers/llama.h"

#include <llama.h>
#include <mtmd.h>
#include <mtmd-helper.h>
#include <spdlog/spdlog.h>

#include <algorithm>

namespace arbiterAI
{

namespace
{

double msSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()-start).count();
}

} // namespace

SlotEngine::SlotEngine(llama_model *model, llama_context *ctx):
    m_model(model),
    m_ctx(ctx),
    m_batch(llama_batch_ext_init(ctx))
{
    m_slots.resize(std::max<uint32_t>(1, llama_n_seq_max(ctx)));
    for(size_t i=0; i<m_slots.size(); ++i)
        m_slots[i].id=static_cast<int>(i);
}

SlotEngine::~SlotEngine()
{
    if(m_batch)
        llama_batch_ext_free(m_batch);
    if(m_ctx)
        llama_free(m_ctx);
}

std::vector<int32_t> *SlotEngine::kvRecord(int slot)
{
    if(slot<0||slot>=slotCount())
        return nullptr;
    return &m_slots[slot].record;
}

ErrorCode SlotEngine::run(SlotJob &job)
{
    std::vector<Slot>::iterator slot=std::find_if(m_slots.begin(), m_slots.end(),
        [](const Slot &candidate) { return candidate.state==SlotState::Idle; });
    if(slot==m_slots.end())
    {
        job.errorDetail="every slot of the model is busy";
        return ErrorCode::InvalidRequest;
    }
    const bool multimodal=job.multimodal&&job.multimodal->valid();
    if(multimodal?job.multimodal->kvRecord().empty():(!job.promptTokens||job.promptTokens->empty()))
    {
        job.errorDetail="the prompt is empty";
        return ErrorCode::InvalidRequest;
    }

    start(*slot, job);
    while(slot->job==&job)
        step();
    return slot->result;
}

void SlotEngine::start(Slot &slot, SlotJob &job)
{
    llama_memory_t mem=llama_get_memory(m_ctx);
    const bool multimodal=job.multimodal&&job.multimodal->valid();
    const std::vector<int32_t> &prompt=multimodal?job.multimodal->kvRecord():*job.promptTokens;

    int reused=0;
    if(job.cachePrompt&&!slot.record.empty())
    {
        reused=multimodal
            ?multimodalReuseLength(slot.record, prompt, job.multimodal->imageSpans(), mtmd_decode_use_mrope(job.multimodal->context()))
            :kvPrefixReuseLength(slot.record, prompt);
    }

    if(reused>0&&llama_memory_seq_rm(mem, slot.id, reused, -1))
    {
        if(multimodal)
        {
            const std::vector<ImageSpan> &spans=job.multimodal->imageSpans();
            size_t imagesReused=std::count_if(spans.begin(), spans.end(),
                [reused](const ImageSpan &span) { return span.second<=reused; });
            spdlog::info("[llama] cache_prompt: reusing {} of {} prompt cells from KV cache ({} of {} images)",
                reused, prompt.size(), imagesReused, spans.size());
        }
        else
        {
            spdlog::info("[llama] cache_prompt: reusing {} of {} prompt tokens from KV cache", reused, prompt.size());
        }
    }
    else
    {
        if(reused>0)
            spdlog::warn("[llama] cache_prompt: partial KV erase unsupported — full prefill");
        else if(multimodal&&job.cachePrompt)
            spdlog::info("[llama] cache_prompt: no KV prefix to reuse for this multimodal prompt");
        spdlog::debug("[llama] clearing slot {}'s KV cells, prompt cells={}", slot.id, prompt.size());
        // alone, the slot takes the whole cache: its prompt starts at cell 0
        // again, where a seq_rm would leave it after the freed cells
        if(slotCount()==1)
            llama_memory_clear(mem, true);
        else
            llama_memory_seq_rm(mem, slot.id, -1, -1);
        reused=0;
    }

    // an error or a cancel leaves the record empty: the next request on the
    // slot starts from clean cells
    slot.record.clear();
    slot.promptRecord=prompt;
    slot.nPast=reused;
    slot.chunk=0;
    slot.chunkPos=reused;
    if(multimodal)
    {
        // multimodalReuseLength never ends inside an image
        mtmd_input_chunks *chunks=job.multimodal->chunks();
        int offset=0;
        for(slot.chunk=0; slot.chunk<mtmd_input_chunks_size(chunks); ++slot.chunk)
        {
            int nTokens=static_cast<int>(mtmd_input_chunk_get_n_tokens(mtmd_input_chunks_get(chunks, slot.chunk)));
            if(offset+nTokens>reused)
                break;
            offset+=nTokens;
        }
        slot.chunkPos=reused-offset;
    }

    slot.job=&job;
    slot.result=ErrorCode::Success;
    slot.state=SlotState::Prefill;
    slot.hasPending=false;
    slot.outputIndex=-1;
    slot.generated=0;
    slot.generatedInKv.clear();
    slot.startTime=std::chrono::steady_clock::now();

    job.promptCells=static_cast<int>(prompt.size());
    job.stopped=false;
    job.promptTimeMs=0.0;
    job.generationTimeMs=0.0;
    job.errorDetail.clear();
}

bool SlotEngine::prefillDone(const Slot &slot) const
{
    const SlotJob &job=*slot.job;
    if(job.multimodal&&job.multimodal->valid())
        return slot.chunk>=mtmd_input_chunks_size(job.multimodal->chunks());
    return slot.chunkPos>=static_cast<int>(job.promptTokens->size());
}

bool SlotEngine::evalImages(Slot &slot, int nBatch)
{
    const SlotJob &job=*slot.job;
    if(!job.multimodal||!job.multimodal->valid())
        return true;

    mtmd_input_chunks *chunks=job.multimodal->chunks();
    const size_t chunkCount=mtmd_input_chunks_size(chunks);
    while(slot.chunk<chunkCount)
    {
        const mtmd_input_chunk *chunk=mtmd_input_chunks_get(chunks, slot.chunk);
        if(mtmd_input_chunk_get_type(chunk)==MTMD_INPUT_CHUNK_TYPE_TEXT)
            break;

        llama_pos newPast=0;
        int32_t evaluated=mtmd_helper_eval_chunk_single(job.multimodal->context(), m_ctx, chunk, slot.nPast, slot.id,
            nBatch, slot.chunk+1==chunkCount, &newPast);
        if(evaluated!=0)
        {
            slot.job->errorDetail="the image encoder or llama_decode failed on an image (mtmd_helper_eval_chunk_single result="
                +std::to_string(evaluated)+", "+std::to_string(mtmd_input_chunk_get_n_tokens(chunk))
                +" image tokens at position "+std::to_string(slot.nPast)+")";
            spdlog::error("[llama] {}", slot.job->errorDetail);
            finish(slot, ErrorCode::GenerationError);
            return false;
        }
        slot.nPast=static_cast<int>(newPast);
        ++slot.chunk;
        slot.chunkPos=0;
    }
    return true;
}

int SlotEngine::addPrefill(Slot &slot, int budget)
{
    const SlotJob &job=*slot.job;
    const bool multimodal=job.multimodal&&job.multimodal->valid();

    const llama_token *tokens=nullptr;
    int nTokens=0;
    bool lastChunk=true;
    if(multimodal)
    {
        mtmd_input_chunks *chunks=job.multimodal->chunks();
        const mtmd_input_chunk *chunk=mtmd_input_chunks_get(chunks, slot.chunk);
        if(mtmd_input_chunk_get_type(chunk)!=MTMD_INPUT_CHUNK_TYPE_TEXT)
            return 0;
        size_t count=0;
        tokens=mtmd_input_chunk_get_tokens_text(chunk, &count);
        nTokens=static_cast<int>(count);
        lastChunk=slot.chunk+1==mtmd_input_chunks_size(chunks);
    }
    else
    {
        tokens=job.promptTokens->data();
        nTokens=static_cast<int>(job.promptTokens->size());
    }

    int added=0;
    while(added<budget&&slot.chunkPos<nTokens)
    {
        int32_t index=llama_batch_ext_add_token(m_batch, slot.id, tokens[slot.chunkPos]);
        if(index<0)
            break;
        llama_pos pos=slot.nPast;
        llama_batch_ext_set_pos(m_batch, index, &pos);
        if(lastChunk&&slot.chunkPos+1==nTokens)
        {
            llama_batch_ext_set_output_logits(m_batch, index, true);
            slot.outputIndex=index;
        }
        ++slot.nPast;
        ++slot.chunkPos;
        ++added;
    }

    if(multimodal&&slot.chunkPos>=nTokens)
    {
        ++slot.chunk;
        slot.chunkPos=0;
    }
    return added;
}

void SlotEngine::step()
{
    const int nBatch=static_cast<int>(llama_n_batch(m_ctx));

    for(Slot &slot:m_slots)
    {
        if(slot.state==SlotState::Idle||!slot.job->shouldAbort||!slot.job->shouldAbort())
            continue;
        if(slot.state==SlotState::Prefill)
            spdlog::info("[llama] inference aborted during prompt processing (slot {}, {} of {} cells)",
                slot.id, slot.nPast, slot.job->promptCells);
        else
            spdlog::info("[llama] inference aborted during generation (slot {}, after {} tokens)", slot.id, slot.generated);
        finish(slot, ErrorCode::Cancelled);
    }

    // images are evaluated alone; one that ends the prompt leaves the
    // slot's logits as the last output
    for(Slot &slot:m_slots)
    {
        if(slot.state!=SlotState::Prefill||!evalImages(slot, nBatch)||!prefillDone(slot))
            continue;
        beginGeneration(slot);
        if(slot.state==SlotState::Generating)
            sample(slot, -1);
    }

    llama_batch_ext_clear(m_batch);
    int budget=nBatch;
    std::vector<Slot *> decoded;
    for(Slot &slot:m_slots)
    {
        if(slot.state!=SlotState::Generating||!slot.hasPending||budget<=0)
            continue;
        int32_t index=llama_batch_ext_add_token(m_batch, slot.id, slot.pending);
        if(index<0)
            break;
        llama_pos pos=slot.nPast;
        llama_batch_ext_set_pos(m_batch, index, &pos);
        llama_batch_ext_set_output_logits(m_batch, index, true);
        slot.outputIndex=index;
        ++slot.nPast;
        --budget;
        decoded.push_back(&slot);
    }
    for(Slot &slot:m_slots)
    {
        if(slot.state!=SlotState::Prefill||budget<=0||prefillDone(slot))
            continue;
        slot.outputIndex=-1;
        int added=addPrefill(slot, budget);
        if(added>0)
        {
            budget-=added;
            decoded.push_back(&slot);
        }
    }
    if(decoded.empty())
        return;

    int32_t result=llama_process(m_ctx, LLAMA_PROCESS_TYPE_DECODE, m_batch);
    if(result!=0)
    {
        for(Slot *slot:decoded)
        {
            if(slot->state==SlotState::Prefill)
            {
                slot->job->errorDetail="llama backend failed to process the prompt (llama_process result="
                    +std::to_string(result)+" at position "+std::to_string(slot->nPast)+", "
                    +std::to_string(slot->job->promptCells)
                    +" prompt cells) — the context may exceed the model/hardware limit or the GPU backend errored";
            }
            else
            {
                slot->job->errorDetail="llama backend failed during token generation (llama_process result="
                    +std::to_string(result)+" at position "+std::to_string(slot->nPast-1)
                    +") — likely a GPU/backend error or the context was exhausted";
            }
            spdlog::error("[llama] slot {}: {}", slot->id, slot->job->errorDetail);
            finish(*slot, ErrorCode::GenerationError);
        }
        return;
    }

    for(Slot *slot:decoded)
    {
        if(slot->state==SlotState::Generating)
        {
            slot->generatedInKv.push_back(slot->pending);
            slot->hasPending=false;
            if(++slot->generated>=slot->job->maxTokens)
                finish(*slot, ErrorCode::Success);
            else
                sample(*slot, slot->outputIndex);
        }
        else if(prefillDone(*slot))
        {
            int index=slot->outputIndex;
            beginGeneration(*slot);
            if(slot->state==SlotState::Generating)
                sample(*slot, index);
        }
    }
}

void SlotEngine::beginGeneration(Slot &slot)
{
    slot.job->promptTimeMs=msSince(slot.startTime);
    slot.generationStart=std::chrono::steady_clock::now();
    slot.state=SlotState::Generating;
    if(slot.job->maxTokens<=0)
        finish(slot, ErrorCode::Success);
}

void SlotEngine::sample(Slot &slot, int index)
{
    SlotJob &job=*slot.job;
    int32_t token=job.sampler->sample(m_ctx, index);
    job.sampler->accept(token, true);
    if(job.onToken(token))
    {
        job.stopped=true;
        finish(slot, ErrorCode::Success);
        return;
    }
    slot.pending=token;
    slot.hasPending=true;
}

void SlotEngine::finish(Slot &slot, ErrorCode result)
{
    SlotJob &job=*slot.job;
    if(slot.state==SlotState::Generating)
        job.generationTimeMs=msSince(slot.generationStart);
    else
        job.promptTimeMs=msSince(slot.startTime);

    if(result==ErrorCode::Success)
    {
        // what now sits in the slot's KV cells, for the next cache_prompt request
        slot.record=std::move(slot.promptRecord);
        slot.record.insert(slot.record.end(), slot.generatedInKv.begin(), slot.generatedInKv.end());
    }
    slot.promptRecord.clear();
    slot.generatedInKv.clear();
    slot.hasPending=false;
    slot.result=result;
    slot.state=SlotState::Idle;
    slot.job=nullptr;
}

ErrorCode SlotEngine::embed(const std::vector<int32_t> &tokens, std::vector<float> &embedding, std::string &errorDetail)
{
    // the embedding batches overwrite the cells the slots' records describe
    for(Slot &slot:m_slots)
        slot.record.clear();
    llama_memory_clear(llama_get_memory(m_ctx), true);

    const int nTokens=static_cast<int>(tokens.size());
    const int nBatch=static_cast<int>(llama_n_batch(m_ctx));
    for(int start=0; start<nTokens; start+=nBatch)
    {
        const int count=std::min(nBatch, nTokens-start);
        llama_batch_ext_clear(m_batch);
        for(int i=0; i<count; ++i)
        {
            int32_t index=llama_batch_ext_add_token(m_batch, 0, tokens[start+i]);
            if(index<0)
            {
                errorDetail="the embedding batch is full at "+std::to_string(i)+" of "+std::to_string(count)+" tokens";
                return ErrorCode::GenerationError;
            }
            llama_pos pos=start+i;
            llama_batch_ext_set_pos(m_batch, index, &pos);
            if(start+i+1==nTokens)
                llama_batch_ext_set_output_embd(m_batch, index, true);
        }

        int32_t result=llama_process(m_ctx, LLAMA_PROCESS_TYPE_DECODE, m_batch);
        if(result!=0)
        {
            errorDetail="llama_process failed for embeddings (result="+std::to_string(result)
                +", chunk at offset "+std::to_string(start)+")";
            return ErrorCode::GenerationError;
        }
    }

    const float *values=llama_get_embeddings(m_ctx);
    if(!values)
    {
        errorDetail="llama_get_embeddings returned null";
        return ErrorCode::GenerationError;
    }
    embedding.assign(values, values+llama_model_n_embd(m_model));
    return ErrorCode::Success;
}

} // namespace arbiterAI
