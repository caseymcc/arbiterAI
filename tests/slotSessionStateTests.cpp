#include "arbiterAI/slotEngine.h"
#include "arbiterAI/llamaSpeculative.h"

#include <gtest/gtest.h>
#include <llama.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <memory>

namespace arbiterAI
{

class SlotSessionStateTest : public ::testing::Test {
protected:
    std::unique_ptr<llama_model, decltype(&llama_model_free)> m_model{nullptr, llama_model_free};
    std::unique_ptr<SlotEngine> m_engine;
    std::timed_mutex m_inference;
    void TearDown() override { m_engine.reset(); }
    SessionCache m_cache{512*1024*1024};
    SessionCache::Scope m_scope=SessionCache::newGeneration();

    void load(const char *variable, const std::string &speculation="none", int slots=4, bool automatic=false)
    {
        const char *path=std::getenv(variable);
        if(!path||!std::filesystem::is_regular_file(path))
            GTEST_SKIP()<<variable<<" not set or file missing";
        llama_backend_init();
        llama_model_params modelParams=llama_model_default_params();
        modelParams.n_gpu_layers=0;
        modelParams.load_mtp=speculation=="mtp";
        m_model.reset(llama_model_load_from_file(path, modelParams));
        ASSERT_NE(m_model, nullptr);
        llama_context_params params=llama_context_default_params();
        params.n_ctx=2048;
        params.n_seq_max=slots;
        params.n_rs_seq=speculation=="mtp"?4:0;
        params.n_batch=256;
        params.n_ubatch=64;
        params.n_threads=4;
        params.n_threads_batch=4;
        params.offload_kqv=false;
        params.op_offload=false;
        params.flash_attn_type=LLAMA_FLASH_ATTN_TYPE_DISABLED;
        llama_context *context=llama_init_from_model(m_model.get(), params);
        ASSERT_NE(context, nullptr);
        RuntimeOptions options;
        options.specTypes=std::vector<std::string>{speculation};
        options.specNMax=3;
        options.nParallel=slots;
        options.nThreads=4;
        options.nThreadsBatch=4;
        options.nBatch=256;
        options.nUbatch=64;
        options.noKvOffload=true;
        options.flashAttn=false;
        // Separate-draft transfer can use the target's weights: identical vocab,
        // independent draft context. It exercises the same full draft state path.
        std::string error;
        auto speculative=LlamaSpeculative::create(options, m_model.get(), context,
            speculation=="draft"?m_model.get():nullptr, error);
        ASSERT_TRUE(error.empty())<<error;
        if(speculation!="none")
            ASSERT_NE(speculative, nullptr);
        CheckpointConfig checkpoints;
        checkpoints.minStep=16;
        m_engine=std::make_unique<SlotEngine>(m_model.get(), context, m_inference,
            std::move(speculative), checkpoints, 0,
            automatic?std::shared_ptr<SessionCache>(&m_cache, [](SessionCache *) {}):nullptr);
    }

    std::vector<int32_t> prompt()
    {
        std::string text="User: Remember this ordered list.\n";
        for(int i=0; i<12; ++i)
            text+="red orange yellow green blue violet silver gold.\n";
        text+="Assistant: I remember every item in order.";
        const llama_vocab *vocab=llama_model_get_vocab(m_model.get());
        std::vector<int32_t> tokens(text.size()+8);
        int count=llama_tokenize(vocab, text.data(), static_cast<int>(text.size()), tokens.data(),
            static_cast<int>(tokens.size()), true, true);
        EXPECT_GT(count, 0);
        tokens.resize(std::max(0, count));
        return tokens;
    }

    int completePrompt(const std::vector<int32_t> &tokens)
    {
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=true;
        job.maxTokens=0;
        EXPECT_EQ(m_engine->run(job), ErrorCode::Success);
        int source=-1;
        for(int i=0; i<m_engine->slotCount(); ++i)
        {
            if(m_engine->kvRecord(i)==tokens)
                source=i;
        }
        EXPECT_GE(source, 0);
        return source;
    }

    void exclusive(const std::function<void()> &action)
    {
        ASSERT_TRUE(m_engine->runExclusive(action));
    }

    SessionCache::Pin find(const std::vector<int32_t> &tokens)
    {
        return m_cache.findBest(m_scope, nullptr, 0, tokens.data(), tokens.size(),
            [this](const SessionCache::Entry &entry, size_t cells)
            { return m_engine->sessionReuseLength(entry, cells); });
    }

    void proveTransfer(const std::string &speculation)
    {
        std::vector<int32_t> tokens=prompt();
        const int source=completePrompt(tokens);
        ASSERT_GE(source, 0);
        const int destination=(source+2)%4;
        const int neighbor=(source+1)%4;
        exclusive([&]()
        {
            auto &slot=m_engine->m_slots[source];
            ASSERT_TRUE(slot.recordText);
            ASSERT_TRUE(m_engine->saveSession(slot, m_cache, m_scope));
        });
        tokens.push_back(tokens.back());
        auto pin=find(tokens);
        ASSERT_TRUE(pin);
        EXPECT_EQ(pin.cells(), tokens.size()-1);
        const auto &entry=*pin.entry();
        EXPECT_EQ(entry.promptCells, tokens.size()-1);
        EXPECT_GT(entry.target.size, 8u);
        if(speculation=="mtp"||speculation=="draft")
            EXPECT_GT(entry.draft.size, 8u);
        if(speculation=="mtp")
            EXPECT_EQ(entry.drafter.size, static_cast<size_t>(llama_model_n_embd_out(m_model.get()))*sizeof(float));
        exclusive([&]()
        {
            // Install a real neighboring sequence and a checkpoint; restoration
            // must leave both intact even when its destination ID differs.
            const size_t bytes=llama_state_seq_set_data_ext(m_engine->m_ctx,
                entry.state()+entry.target.offset, entry.target.size, neighbor, LLAMA_STATE_SEQ_FLAGS_NONE);
            ASSERT_EQ(bytes, entry.target.size);
            auto &other=m_engine->m_slots[neighbor];
            other.nPast=static_cast<int>(tokens.size())-1;
            other.speculating=speculation!="none";
            // saveCheckpoint includes draft state, so keep this neighbor target-only.
            other.speculating=false;
            m_engine->saveCheckpoint(other);
            const auto neighborState=other.checkpoints.front().context;
            const int neighborPos=llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), neighbor);
            llama_context *draftContext=m_engine->m_speculative?m_engine->m_speculative->m_draftCtx:nullptr;
            const int draftMin=draftContext?llama_memory_seq_pos_min(llama_get_memory(draftContext), source):-1;
            const int draftMax=draftContext?llama_memory_seq_pos_max(llama_get_memory(draftContext), source):-1;
            if(draftContext)
            {
                ASSERT_TRUE(llama_memory_seq_rm(llama_get_memory(draftContext), source, -1, -1));
                EXPECT_FALSE(m_engine->saveSession(m_engine->m_slots[source], m_cache, m_scope));
            }
            m_engine->discardSession(m_engine->m_slots[source]);
            ASSERT_EQ(m_engine->restoreSession(m_engine->m_slots[destination], entry, pin.cells(), m_cache),
                static_cast<int>(tokens.size())-1);
            EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), destination),
                static_cast<int>(tokens.size())-2);
            if(m_engine->m_speculative)
            {
                size_t contextBytes=0, drafterBytes=0;
                ASSERT_TRUE(m_engine->m_speculative->sessionSizes(destination, contextBytes, drafterBytes));
                EXPECT_EQ(contextBytes, entry.draft.size);
                EXPECT_EQ(drafterBytes, entry.drafter.size);
                std::vector<uint8_t> context(contextBytes), drafter(drafterBytes);
                ASSERT_TRUE(m_engine->m_speculative->saveSession(destination,
                    context.data(), contextBytes, drafter.data(), drafterBytes));
                if(draftContext)
                {
                    EXPECT_EQ(llama_memory_seq_pos_min(llama_get_memory(draftContext), destination), draftMin);
                    EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(draftContext), destination), draftMax);
                }
                EXPECT_EQ(drafter, std::vector<uint8_t>(entry.state()+entry.drafter.offset,
                    entry.state()+entry.drafter.offset+entry.drafter.size));
            }
            EXPECT_EQ(m_engine->m_slots[destination].record.size(), tokens.size()-1);
            EXPECT_EQ(m_engine->m_slots[destination].recordPromptCells, static_cast<int>(entry.promptCells));
            EXPECT_TRUE(m_engine->m_slots[destination].draftInSync);
            EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), neighbor), neighborPos);
            EXPECT_EQ(other.checkpoints.front().context, neighborState);
        });
        pin.restored();
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
        // Use the restored record via the ordinary start/prefill path.
        SlotJob follow;
        follow.promptTokens=&tokens;
        follow.cachePrompt=true;
        EXPECT_EQ(m_engine->run(follow), ErrorCode::Success);
        EXPECT_EQ(follow.cachedCells, static_cast<int>(tokens.size())-1);
        EXPECT_TRUE(follow.errorDetail.empty());
    }

    void proveHybrid(const std::string &speculation="none")
    {
        load("MTP_MODEL_PATH", speculation);
        if(!m_engine)
            return;
        std::vector<int32_t> tokens=prompt();
        const int source=completePrompt(tokens);
        ASSERT_GE(source, 0);
        exclusive([&]()
        {
            ASSERT_FALSE(m_engine->m_slots[source].checkpoints.empty());
            ASSERT_TRUE(m_engine->saveSession(m_engine->m_slots[source], m_cache, m_scope));
        });
        const int shared=static_cast<int>(tokens.size())-12;
        tokens[shared]=tokens[shared]+1;
        auto pin=find(tokens);
        ASSERT_TRUE(pin);
        EXPECT_GT(pin.cells(), 0u);
        EXPECT_LT(pin.cells(), static_cast<size_t>(shared));
        exclusive([&]()
        {
            const auto &entry=*pin.entry();
            ASSERT_GT(entry.layout().anchors, 0u);
            EXPECT_GE(entry.posMin, shared);
            m_engine->discardSession(m_engine->m_slots[source]);
            ASSERT_EQ(m_engine->restoreSession(m_engine->m_slots[2], entry, pin.cells(), m_cache),
                static_cast<int>(pin.cells()));
            EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), 2),
                static_cast<int>(pin.cells())-1);
        });
        pin.restored();
        SlotJob follow;
        follow.promptTokens=&tokens;
        follow.cachePrompt=true;
        ASSERT_EQ(m_engine->run(follow), ErrorCode::Success);
        EXPECT_EQ(follow.cachedCells, static_cast<int>(pin.cells()));
    }

    void proveFailures()
    {
        load("MTP_MODEL_PATH", "mtp");
        if(!m_engine)
            return;
        std::vector<int32_t> tokens=prompt();
        const int source=completePrompt(tokens);
        ASSERT_GE(source, 0);
        exclusive([&]()
        {
            ASSERT_TRUE(m_engine->saveSession(m_engine->m_slots[source], m_cache, m_scope));
        });
        tokens.push_back(tokens.back());
        auto pin=find(tokens);
        ASSERT_TRUE(pin);
        // This fixture owns its otherwise immutable entry: change only lengths to
        // exercise API refusal without passing a corrupt binary envelope to llama.
        auto &entry=const_cast<SessionCache::Entry &>(*pin.entry());
        exclusive([&]()
        {
            const int sourcePos=llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), source);
            auto &destination=m_engine->m_slots[2];
            std::vector<uint8_t> emptyState(llama_state_seq_get_size_ext(m_engine->m_ctx, 3,
                LLAMA_STATE_SEQ_FLAGS_NONE));
            ASSERT_GT(emptyState.size(), 0u);
            ASSERT_LE(emptyState.size(), entry.target.size);
            ASSERT_EQ(llama_state_seq_get_data_ext(m_engine->m_ctx, emptyState.data(), emptyState.size(), 3,
                LLAMA_STATE_SEQ_FLAGS_NONE), emptyState.size());
            const std::vector<uint8_t> originalHeader(entry.state()+entry.target.offset,
                entry.state()+entry.target.offset+emptyState.size());
            llama_context *draftContext=m_engine->m_speculative->m_draftCtx;
            std::vector<uint8_t> emptyDraft(llama_state_seq_get_size_ext(draftContext, 3,
                LLAMA_STATE_SEQ_FLAGS_NONE));
            ASSERT_GT(emptyDraft.size(), 0u);
            ASSERT_LE(emptyDraft.size(), entry.draft.size);
            ASSERT_EQ(llama_state_seq_get_data_ext(draftContext, emptyDraft.data(), emptyDraft.size(), 3,
                LLAMA_STATE_SEQ_FLAGS_NONE), emptyDraft.size());
            const std::vector<uint8_t> originalDraftHeader(entry.state()+entry.draft.offset,
                entry.state()+entry.draft.offset+emptyDraft.size());
            for(int failure=0; failure<6; ++failure)
            {
                auto target=entry.target;
                auto drafter=entry.drafter;
                auto draft=entry.draft;
                auto anchorTarget=entry.anchors()[0].target;
                size_t cells=pin.cells();
                if(failure==0)
                    --entry.target.size;
                else if(failure==1)
                    --entry.draft.size;
                else if(failure==2)
                    --entry.drafter.size;
                else if(failure==3)
                {
                    cells=entry.anchors()[0].cells;
                    --entry.anchors()[0].target.size;
                }
                else if(failure==4)
                {
                    entry.target.size=emptyState.size();
                    std::memcpy(entry.state()+entry.target.offset, emptyState.data(), emptyState.size());
                }
                else
                {
                    entry.draft.size=emptyDraft.size();
                    std::memcpy(entry.state()+entry.draft.offset, emptyDraft.data(), emptyDraft.size());
                }
                EXPECT_EQ(m_engine->restoreSession(destination, entry, cells, m_cache), 0)<<failure;
                EXPECT_TRUE(destination.record.empty())<<failure;
                EXPECT_TRUE(destination.checkpoints.empty())<<failure;
                EXPECT_FALSE(destination.draftInSync)<<failure;
                EXPECT_EQ(destination.nPast, 0)<<failure;
                EXPECT_EQ(destination.recordPromptCells, 0)<<failure;
                EXPECT_TRUE(destination.recordLora.adapters.empty())<<failure;
                EXPECT_FALSE(destination.hasPending)<<failure;
                EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_speculative->m_draftCtx), 2), -1)<<failure;
                EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), 2), -1)<<failure;
                EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), source), sourcePos)<<failure;
                std::memcpy(entry.state()+entry.target.offset, originalHeader.data(), originalHeader.size());
                std::memcpy(entry.state()+entry.draft.offset, originalDraftHeader.data(), originalDraftHeader.size());
                entry.target=target;
                entry.drafter=drafter;
                entry.draft=draft;
                entry.anchors()[0].target=anchorTarget;
            }
            ASSERT_GT(m_engine->restoreSession(destination, entry, pin.cells(), m_cache), 0);
            destination.state=SlotEngine::SlotState::Generating;
            const auto record=destination.record;
            EXPECT_EQ(m_engine->restoreSession(destination, entry, pin.cells(), m_cache), 0);
            EXPECT_EQ(destination.record, record);
            destination.state=SlotEngine::SlotState::Idle;
        });
        EXPECT_EQ(m_cache.snapshot().hits, 0u);
        auto completed=std::make_shared<std::promise<ErrorCode>>();
        auto result=completed->get_future();
        auto follow=std::make_shared<SlotJob>();
        follow->promptTokens=&tokens;
        follow->cachePrompt=false;
        follow->onFinish=[completed](ErrorCode code) { completed->set_value(code); };
        exclusive([&]() { ASSERT_TRUE(m_engine->start(m_engine->m_slots[2], follow)); });
        const std::future_status status=result.wait_for(std::chrono::seconds(30));
        if(status!=std::future_status::ready)
            m_engine->stop();
        ASSERT_EQ(status, std::future_status::ready);
        EXPECT_EQ(result.get(), ErrorCode::Success);
        EXPECT_EQ(follow->cachedCells, 0);
        EXPECT_EQ(m_engine->kvRecord(2), tokens);
    }

    void proveWindowEligibility()
    {
        auto reservation=m_cache.reserve(m_scope, {512, 0, 1, 16});
        ASSERT_TRUE(reservation);
        auto &entry=*reservation.entry();
        entry.posMin=384;
        entry.posMax=511;
        entry.anchors()[0].cells=256;
        entry.anchors()[0].posMin=128;
        entry.anchors()[0].posMax=255;
        // A checkpoint after 256 decoded tokens retains [128,255]. The
        // boundary 255 would require the missing cell 127 of a 128-cell window.
        EXPECT_EQ(SlotEngine::sessionReuseLength(entry, 300, 512, true, 128), 256);
        EXPECT_EQ(SlotEngine::sessionReuseLength(entry, 256, 512, true, 128), 256);
        EXPECT_EQ(SlotEngine::sessionReuseLength(entry, 255, 512, true, 128), 0);
    }

    void proveIneligible()
    {
        load("NOTHINK_MODEL_PATH", "ngram_simple");
        if(!m_engine)
            return;
        auto tokens=prompt();
        const int source=completePrompt(tokens);
        ASSERT_GE(source, 0);
        exclusive([&]()
        {
            auto &slot=m_engine->m_slots[source];
            slot.recordText=false;
            EXPECT_FALSE(m_engine->saveSession(slot, m_cache, m_scope));
            slot.recordText=true;
            slot.draftInSync=false;
            EXPECT_FALSE(m_engine->saveSession(slot, m_cache, m_scope));
            slot.draftInSync=true;
            slot.state=SlotEngine::SlotState::Prefill;
            EXPECT_FALSE(m_engine->saveSession(slot, m_cache, m_scope));
            slot.state=SlotEngine::SlotState::Idle;
            m_cache.setCap(1);
            EXPECT_FALSE(m_engine->saveSession(slot, m_cache, m_scope));
            EXPECT_EQ(m_cache.snapshot().entries, 0u);
            EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
            EXPECT_EQ(slot.record, tokens);
            m_cache.setCap(512*1024*1024);
            ASSERT_TRUE(llama_memory_seq_rm(llama_get_memory(m_engine->m_ctx), source, -1, -1));
            EXPECT_FALSE(m_engine->saveSession(slot, m_cache, m_scope));
            EXPECT_EQ(m_cache.snapshot().entries, 0u);
        });
    }

    int runPrompt(const std::vector<int32_t> &tokens, bool reuse=true)
    {
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=reuse;
        EXPECT_EQ(m_engine->run(job), ErrorCode::Success)<<job.errorDetail;
        EXPECT_EQ(job.promptCells, static_cast<int>(tokens.size()));
        return job.cachedCells;
    }

    void automaticDisplacement()
    {
        load("NOTHINK_MODEL_PATH", "none", 1, true);
        if(!m_engine)
            return;
        auto a=prompt(), b=a;
        b[0]=b.back();
        ASSERT_EQ(runPrompt(a), 0);
        ASSERT_EQ(runPrompt(b), 0);
        EXPECT_GT(m_cache.snapshot().retainedBytes, 0u);
        // Only the incoming payload plus small restore bookkeeping fits. Saving
        // outgoing B must not evict A between selection and restoration.
        m_cache.setCap(m_cache.snapshot().retainedBytes+4096);
        a.push_back(a.back());
        EXPECT_EQ(runPrompt(a), static_cast<int>(a.size())-1);
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        a.push_back(a.back());
        EXPECT_EQ(runPrompt(a, false), 0);
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        EXPECT_EQ(m_engine->kvRecord(0), a);
        m_cache.setCap(0);
        ASSERT_EQ(runPrompt(b), 0);
        EXPECT_EQ(runPrompt(a), 0);
        EXPECT_EQ(m_cache.snapshot().entries, 0u);
        EXPECT_EQ(m_cache.snapshot().retainedBytes, 0u);
    }

    void automaticPartialAdmission()
    {
        load("NOTHINK_MODEL_PATH", "none", 1, true);
        if(!m_engine)
            return;
        auto a=prompt(), divergent=a;
        const int common=static_cast<int>(a.size())-12;
        divergent[common]++;
        ASSERT_EQ(runPrompt(a), 0);
        EXPECT_EQ(runPrompt(divergent), common);
        a.push_back(a.back());
        EXPECT_EQ(runPrompt(a), static_cast<int>(a.size())-1);
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
    }

    void automaticDecoy()
    {
        load("NOTHINK_MODEL_PATH", "none", 4, true);
        if(!m_engine)
            return;
        auto a=prompt(), b=a;
        b[12]++;
        const int original=completePrompt(a);
        ASSERT_GE(original, 0);
        ASSERT_EQ(runPrompt(b), 12);
        ASSERT_EQ(m_engine->kvRecord(original), b);
        a.push_back(a.back());
        EXPECT_EQ(runPrompt(a), static_cast<int>(a.size())-1);
        EXPECT_EQ(m_engine->kvRecord(original), b);
        int destination=-1;
        for(int i=0; i<4; ++i)
        {
            if(m_engine->kvRecord(i)==a)
                destination=i;
        }
        EXPECT_GE(destination, 0);
        EXPECT_NE(destination, original);
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
    }

    void automaticFallback()
    {
        load("NOTHINK_MODEL_PATH", "none", 1, true);
        if(!m_engine)
            return;
        auto a=prompt(), shorter=a, b=a;
        shorter.resize(a.size()-20);
        b[0]=b.back();
        ASSERT_EQ(runPrompt(a), 0);
        ASSERT_EQ(runPrompt(shorter), static_cast<int>(shorter.size())-1);
        ASSERT_EQ(runPrompt(b), 0);
        a.push_back(a.back());
        {
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, a.data(), a.size(),
                [this](const SessionCache::Entry &entry, size_t cells)
                { return m_engine->sessionReuseLength(entry, cells); });
            ASSERT_TRUE(pin);
            ASSERT_EQ(pin.cells(), a.size()-1);
            const_cast<SessionCache::Entry *>(pin.entry())->target.size=0;
        }
        EXPECT_EQ(runPrompt(a), static_cast<int>(shorter.size()));
        EXPECT_EQ(m_cache.snapshot().restoreFailures, 1u);
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        EXPECT_EQ(m_engine->kvRecord(0), a);
    }

    void automaticHybridRanking()
    {
        load("MTP_MODEL_PATH", "mtp", 4, true);
        if(!m_engine)
            return;
        auto a=prompt(), b=a;
        const int source=completePrompt(a);
        ASSERT_GE(source, 0);
        exclusive([&]()
        {
            ASSERT_TRUE(m_engine->saveSession(m_engine->m_slots[source], m_cache, m_engine->m_sessionScope));
            // A resident with a long verified prefix but no reachable recurrent
            // anchor must not hide the cached version of the same conversation.
            m_engine->m_slots[source].checkpoints.clear();
        });
        const int shared=static_cast<int>(a.size())-12;
        b[shared]++;
        auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, b.data(), b.size(),
            [this](const SessionCache::Entry &entry, size_t cells)
            { return m_engine->sessionReuseLength(entry, cells); });
        ASSERT_TRUE(pin);
        const int expected=static_cast<int>(pin.cells());
        ASSERT_GT(expected, 0);
        ASSERT_LT(expected, shared);
        EXPECT_EQ(runPrompt(b), expected);
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        EXPECT_EQ(m_engine->kvRecord(source), a);
    }

    void automaticEmbeddingAdmission()
    {
        load("NOTHINK_MODEL_PATH", "none", 1, true);
        if(!m_engine)
            return;
        auto a=prompt();
        ASSERT_EQ(runPrompt(a), 0);
        // Request embeddings from the same context; their exclusive clear is
        // destructive even when an embedding head is unavailable.
        std::vector<float> embedding;
        std::string error;
        m_engine->embed({a.front(), a.back()}, embedding, error);
        EXPECT_TRUE(m_engine->kvRecord(0).empty());
        EXPECT_GT(m_cache.snapshot().entries, 0u);
        a.push_back(a.back());
        EXPECT_EQ(runPrompt(a), static_cast<int>(a.size())-1);
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
    }

    void zeroCapResidentAnchor()
    {
        m_cache.setCap(0);
        load("MTP_MODEL_PATH", "none", 4, true);
        if(!m_engine)
            return;
        auto a=prompt();
        const int source=completePrompt(a);
        ASSERT_GE(source, 0);
        const auto anchors=m_engine->checkpointCells(source);
        ASSERT_FALSE(anchors.empty());
        const int expected=anchors.back();
        ASSERT_GT(expected, 0);
        ASSERT_LT(expected, static_cast<int>(a.size())-1);
        EXPECT_EQ(runPrompt(a), expected);
        EXPECT_EQ(m_cache.snapshot().entries, 0u);
        EXPECT_EQ(m_cache.snapshot().hits, 0u);
        EXPECT_EQ(m_cache.snapshot().misses, 0u);
    }
};

TEST_F(SlotSessionStateTest, AttentionRestoresCompletedStateToAnotherSequence)
{
    load("NOTHINK_MODEL_PATH");
    if(m_engine)
        proveTransfer("none");
}

TEST_F(SlotSessionStateTest, SeparateDraftRestoresItsFullSequence)
{
    load("NOTHINK_MODEL_PATH", "draft");
    if(m_engine)
        proveTransfer("draft");
}

TEST_F(SlotSessionStateTest, NgramOnlyRestoresWithoutDraftContext)
{
    load("NOTHINK_MODEL_PATH", "ngram_simple");
    if(m_engine)
        proveTransfer("ngram_simple");
}

TEST_F(SlotSessionStateTest, MtpRestoresDraftAndCarryOverRow)
{
    load("MTP_MODEL_PATH", "mtp");
    if(m_engine)
        proveTransfer("mtp");
}

TEST_F(SlotSessionStateTest, HybridDivergenceUsesTransferredRollbackAnchor)
{
    proveHybrid();
}

TEST_F(SlotSessionStateTest, HybridMtpDivergenceUsesTransferredRollbackAnchor)
{
    proveHybrid("mtp");
}

TEST_F(SlotSessionStateTest, FailedTargetDraftAndAnchorRestoreClearOnlyIdleDestination)
{
    proveFailures();
}

TEST_F(SlotSessionStateTest, WindowAnchorEligibilityKeepsItsDecodedBoundary)
{
    proveWindowEligibility();
}

TEST_F(SlotSessionStateTest, IneligibleAndOversizedSessionsNeverPublish)
{
    proveIneligible();
}

TEST_F(SlotSessionStateTest, AutomaticDisplacementRestoresAndCachePromptFalseBypasses)
{
    automaticDisplacement();
}

TEST_F(SlotSessionStateTest, AutomaticPartialResidentReuseAdmitsOriginalBeforeTruncation)
{
    automaticPartialAdmission();
}

TEST_F(SlotSessionStateTest, AutomaticCachedContinuationBeatsResidentDecoyAndChangesSequence)
{
    automaticDecoy();
}

TEST_F(SlotSessionStateTest, AutomaticFailedBestCandidateRetriesShorterState)
{
    automaticFallback();
}

TEST_F(SlotSessionStateTest, AutomaticHybridRankingUsesReachableMtpAnchors)
{
    automaticHybridRanking();
}

TEST_F(SlotSessionStateTest, AutomaticEmbeddingsAdmitBeforeExclusiveClear)
{
    automaticEmbeddingAdmission();
}

TEST_F(SlotSessionStateTest, ZeroCapHybridRepeatStillReusesResidentAnchor)
{
    zeroCapResidentAnchor();
}

} // namespace arbiterAI
