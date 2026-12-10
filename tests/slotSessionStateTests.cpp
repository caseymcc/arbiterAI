#include "arbiterAI/slotEngine.h"
#include "arbiterAI/llamaSpeculative.h"
#include "arbiterAI/llamaSampler.h"

#include <gtest/gtest.h>
#include <llama.h>

#include <algorithm>
#include <array>
#include <cmath>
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

    void load(const char *variable, const std::string &speculation="none", int slots=4, bool automatic=false,
        bool requireSpeculation=true, int contextCells=2048, int checkpointLimit=32)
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
        params.n_ctx=contextCells;
        params.n_seq_max=slots;
        params.n_rs_seq=speculation=="mtp"?4:0;
        params.n_batch=256;
        params.n_ubatch=64;
        params.n_threads=4;
        params.n_threads_batch=4;
        params.offload_kqv=false;
        params.op_offload=false;
        params.flash_attn_type=LLAMA_FLASH_ATTN_TYPE_DISABLED;
        params.swa_full=false;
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
        if(speculation!="none"&&requireSpeculation)
            ASSERT_NE(speculative, nullptr);
        if(!requireSpeculation)
            ASSERT_EQ(speculative, nullptr);
        CheckpointConfig checkpoints;
        checkpoints.minStep=16;
        checkpoints.maxPerSlot=checkpointLimit;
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

    std::vector<SlotStatus> publishedSlots()
    {
        std::vector<SlotStatus> result;
        // A following task reads after the previous task's worker publication.
        exclusive([&]() { result=m_engine->slotStatus(); });
        return result;
    }

    void checkpointAvailability()
    {
        EXPECT_FALSE(SlotStatus().checkpoints.has_value());
        load("NOTHINK_MODEL_PATH");
        if(!m_engine)
            return;
        const auto attention=publishedSlots();
        ASSERT_EQ(attention.size(), 4u);
        for(const SlotStatus &slot:attention)
        {
            ASSERT_TRUE(slot.checkpoints.has_value());
            EXPECT_FALSE(slot.checkpoints->applicable);
            EXPECT_FALSE(slot.checkpoints->enabled);
            EXPECT_EQ(slot.checkpoints->maxPerSlot, 32);
            EXPECT_EQ(slot.checkpoints->count, 0u);
            EXPECT_EQ(slot.checkpoints->payloadBytes, 0u);
        }
        m_engine.reset();
        load("MTP_MODEL_PATH", "none", 4, false, true, 2048, 0);
        if(!m_engine)
            return;
        const auto disabled=publishedSlots();
        ASSERT_EQ(disabled.size(), 4u);
        for(const SlotStatus &slot:disabled)
        {
            ASSERT_TRUE(slot.checkpoints.has_value());
            EXPECT_TRUE(slot.checkpoints->applicable);
            EXPECT_FALSE(slot.checkpoints->enabled);
            EXPECT_EQ(slot.checkpoints->maxPerSlot, 0);
            EXPECT_EQ(slot.checkpoints->count, 0u);
            EXPECT_EQ(slot.checkpoints->payloadBytes, 0u);
        }
    }

    void checkpointPayloadLifecycle()
    {
        load("MTP_MODEL_PATH", "mtp", 4, false, true, 2048, 3);
        if(!m_engine)
            return;
        const auto empty=publishedSlots();
        ASSERT_EQ(empty.size(), 4u);
        ASSERT_TRUE(empty[0].checkpoints.has_value());
        EXPECT_TRUE(empty[0].checkpoints->applicable);
        EXPECT_TRUE(empty[0].checkpoints->enabled);
        EXPECT_EQ(empty[0].checkpoints->maxPerSlot, 3);
        EXPECT_EQ(empty[0].checkpoints->count, 0u);
        EXPECT_EQ(empty[0].checkpoints->payloadBytes, 0u);

        const auto tokens=prompt();
        bool publishedWhilePrefilling=false;
        exclusive([&]()
        {
            m_engine->m_serviceObserver=[&](bool, bool, const std::vector<SlotEngine::ServiceObservation> &)
            {
                for(const SlotStatus &slot:m_engine->slotStatus())
                {
                    if(slot.state=="prefill"&&slot.checkpoints&&slot.checkpoints->count>0)
                    {
                        EXPECT_GT(slot.checkpoints->payloadBytes, 0u);
                        publishedWhilePrefilling=true;
                    }
                }
            };
        });
        const int source=completePrompt(tokens);
        exclusive([&]() { m_engine->m_serviceObserver={}; });
        ASSERT_GE(source, 0);
        EXPECT_TRUE(publishedWhilePrefilling);
        size_t bytes=0;
        size_t draftBytes=0;
        exclusive([&]()
        {
            const auto &checkpoints=m_engine->m_slots[source].checkpoints;
            ASSERT_EQ(checkpoints.size(), 3u);
            for(const auto &checkpoint:checkpoints)
            {
                EXPECT_GT(checkpoint.context.size(), 0u);
                EXPECT_GT(checkpoint.draftContext.size(), 0u);
                EXPECT_GT(checkpoint.drafter.size(), 0u);
                bytes+=checkpoint.context.size()+checkpoint.draftContext.size()+checkpoint.drafter.size();
                draftBytes+=checkpoint.draftContext.size()+checkpoint.drafter.size();
            }
        });
        ASSERT_GT(bytes, draftBytes);
        ASSERT_GT(draftBytes, 0u);
        auto saved=publishedSlots();
        ASSERT_TRUE(saved[source].checkpoints.has_value());
        EXPECT_EQ(saved[source].checkpoints->count, 3u);
        EXPECT_EQ(saved[source].checkpoints->payloadBytes, bytes);

        // Repeated readers copy scalars and neither touch backend state nor
        // republish routing observations, host recency, or cache accounting.
        exclusive([&]()
        {
            const auto observation=m_engine->cacheObservation();
            const auto hostBefore=m_cache.snapshot();
            for(int i=0; i<64; ++i)
            {
                auto copy=m_engine->slotStatus();
                ASSERT_TRUE(copy[source].checkpoints.has_value());
                EXPECT_EQ(copy[source].checkpoints->count, 3u);
                EXPECT_EQ(copy[source].checkpoints->payloadBytes, bytes);
                copy[source].checkpoints->payloadBytes=1;
            }
            EXPECT_EQ(m_engine->cacheObservation(), observation);
            const auto hostAfter=m_cache.snapshot();
            EXPECT_EQ(hostAfter.retainedBytes, hostBefore.retainedBytes);
            EXPECT_EQ(hostAfter.reservedBytes, hostBefore.reservedBytes);
            EXPECT_EQ(hostAfter.hits, hostBefore.hits);
            EXPECT_EQ(hostAfter.misses, hostBefore.misses);
        });

        // Replace an equal boundary, prune to one, then save the same
        // boundary again. No duplicate payloads should survive replacement.
        int boundary=0;
        size_t onePayload=0;
        exclusive([&]()
        {
            auto &slot=m_engine->m_slots[source];
            boundary=slot.checkpoints.front().cells;
            onePayload=slot.checkpoints.front().bytes();
            m_engine->dropCheckpoints(slot, boundary);
        });
        auto pruned=publishedSlots();
        EXPECT_EQ(pruned[source].checkpoints->count, 1u);
        EXPECT_EQ(pruned[source].checkpoints->payloadBytes, onePayload);
        exclusive([&]()
        {
            auto &slot=m_engine->m_slots[source];
            slot.confirmed.promptCells=static_cast<int>(tokens.size());
            slot.speculating=true;
            m_engine->saveCheckpoint(slot);
            m_engine->saveCheckpoint(slot);
            slot.speculating=false;
            ASSERT_EQ(slot.checkpoints.size(), 2u);
            bytes=0;
            for(const auto &checkpoint:slot.checkpoints)
                bytes+=checkpoint.bytes();
            ASSERT_TRUE(m_engine->saveSession(slot, m_cache, m_scope));
        });
        auto replaced=publishedSlots();
        EXPECT_EQ(replaced[source].checkpoints->count, 2u);
        EXPECT_EQ(replaced[source].checkpoints->payloadBytes, bytes);

        auto follow=tokens;
        follow.push_back(tokens.back());
        auto pin=find(follow);
        ASSERT_TRUE(pin);
        ASSERT_EQ(pin.cells(), tokens.size());
        const int destination=(source+1)%4;
        exclusive([&]()
        {
            m_engine->discardSession(m_engine->m_slots[source]);
            ASSERT_EQ(m_engine->restoreSession(m_engine->m_slots[destination], *pin.entry(), pin.cells(), m_cache),
                static_cast<int>(pin.cells()));
        });
        const auto transferred=publishedSlots();
        EXPECT_EQ(transferred[source].checkpoints->count, 0u);
        EXPECT_EQ(transferred[source].checkpoints->payloadBytes, 0u);
        EXPECT_EQ(transferred[destination].checkpoints->count, 2u);
        EXPECT_EQ(transferred[destination].checkpoints->payloadBytes, bytes);
        // Previously returned status remains a value copy after clear/transfer.
        EXPECT_EQ(saved[source].checkpoints->count, 3u);
        EXPECT_GT(saved[source].checkpoints->payloadBytes, bytes);

        // A failed request may retain confirmed prompt cells, while finish
        // removes anchors beyond that confirmed boundary.
        exclusive([&]()
        {
            auto &slot=m_engine->m_slots[destination];
            slot.job=std::make_shared<SlotJob>();
            slot.job->cachePrompt=true;
            slot.job->scheduling=m_engine->m_demand->accept(m_engine->schedulingProfile(*slot.job));
            slot.state=SlotEngine::SlotState::Prefill;
            slot.startTime=std::chrono::steady_clock::now();
            slot.promptRecord.assign(tokens.begin(), tokens.begin()+boundary);
            slot.confirmed.reset(boundary);
            m_engine->finish(slot, ErrorCode::GenerationError);
        });
        const auto finished=publishedSlots();
        EXPECT_EQ(finished[destination].checkpoints->count, 1u);
        EXPECT_EQ(finished[destination].checkpoints->payloadBytes, onePayload);

        exclusive([&]() { m_engine->invalidateRecords(); });
        const auto cleared=publishedSlots();
        for(const SlotStatus &slot:cleared)
        {
            ASSERT_TRUE(slot.checkpoints.has_value());
            EXPECT_EQ(slot.checkpoints->count, 0u);
            EXPECT_EQ(slot.checkpoints->payloadBytes, 0u);
            EXPECT_TRUE(slot.checkpoints->enabled);
        }
        exclusive([&]()
        {
            ASSERT_EQ(m_engine->restoreSession(m_engine->m_slots[destination], *pin.entry(), pin.cells(), m_cache),
                static_cast<int>(pin.cells()));
        });
        ASSERT_EQ(publishedSlots()[destination].checkpoints->count, 2u);
        m_engine->stop();
        for(const SlotStatus &slot:m_engine->slotStatus())
        {
            ASSERT_TRUE(slot.checkpoints.has_value());
            EXPECT_EQ(slot.checkpoints->count, 0u);
            EXPECT_EQ(slot.checkpoints->payloadBytes, 0u);
        }
        m_engine.reset();
        load("MTP_MODEL_PATH", "mtp", 4, false, true, 2048, 3);
        ASSERT_NE(m_engine, nullptr);
        for(const SlotStatus &slot:publishedSlots())
        {
            ASSERT_TRUE(slot.checkpoints.has_value());
            EXPECT_TRUE(slot.checkpoints->enabled);
            EXPECT_EQ(slot.checkpoints->count, 0u);
            EXPECT_EQ(slot.checkpoints->payloadBytes, 0u);
        }
    }

    SessionCache::Pin find(const std::vector<int32_t> &tokens)
    {
        return m_cache.findBest(m_scope, nullptr, 0, tokens.data(), tokens.size(),
            [this](const SessionCache::Entry &entry, size_t cells)
            { return m_engine->sessionReuseLength(entry, cells); });
    }

    SlotReuseStatus reuseStatus(int id=0)
    {
        const auto slots=publishedSlots();
        EXPECT_LT(static_cast<size_t>(id), slots.size());
        if(static_cast<size_t>(id)>=slots.size()||!slots[id].reuse)
        {
            ADD_FAILURE()<<"reuse telemetry unavailable";
            return {};
        }
        return *slots[id].reuse;
    }

    int directPrompt(const std::vector<int32_t> &tokens)
    {
        auto done=std::make_shared<std::promise<ErrorCode>>();
        auto result=done->get_future();
        auto job=std::make_shared<SlotJob>();
        job->promptTokens=&tokens;
        job->cachePrompt=true;
        job->maxTokens=0;
        job->onFinish=[done](ErrorCode code) { done->set_value(code); };
        exclusive([&]()
        {
            job->scheduling=m_engine->m_demand->accept(m_engine->schedulingProfile(*job));
            ASSERT_TRUE(m_engine->start(m_engine->m_slots[0], job));
        });
        const auto status=result.wait_for(std::chrono::seconds(30));
        if(status!=std::future_status::ready)
            m_engine->stop();
        EXPECT_EQ(status, std::future_status::ready);
        if(status==std::future_status::ready)
            EXPECT_EQ(result.get(), ErrorCode::Success);
        return job->cachedCells;
    }

    void residentReuseHistory()
    {
        EXPECT_FALSE(SlotStatus().reuse.has_value());
        m_cache.setCap(0);
        load("NOTHINK_MODEL_PATH", "none", 1, true);
        if(!m_engine)
            return;
        auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(100));
        exclusive([&]() { m_engine->m_reuseNow=[&]() { return now; }; });
        const auto never=reuseStatus();
        EXPECT_EQ(never.resident.count, 0u);
        EXPECT_FALSE(never.resident.lastSuccess);
        EXPECT_FALSE(never.hostSession.lastSuccess);
        EXPECT_FALSE(never.checkpoint.lastSuccess);
        auto tokens=prompt();
        ASSERT_EQ(completePrompt(tokens), 0);
        ASSERT_GT(directPrompt(tokens), 0);
        auto direct=reuseStatus();
        EXPECT_EQ(direct.resident.count, 1u);
        EXPECT_EQ(direct.resident.lastSuccess, now);
        EXPECT_EQ(direct.checkpoint.count, 0u);
        EXPECT_EQ(direct.hostSession.count, 0u);
        now+=std::chrono::seconds(7);
        // Enable the host-selection path: this prepares a resident prefix in
        // assign(), whereas directPrompt() prepares it inside start().
        m_cache.setCap(512*1024*1024);
        ASSERT_GT(runPrompt(tokens), 0);
        auto prepared=reuseStatus();
        EXPECT_EQ(prepared.resident.count, 2u);
        EXPECT_EQ(prepared.resident.lastSuccess, now);
        const auto last=prepared.resident.lastSuccess;
        exclusive([&]()
        {
            const auto observation=m_engine->cacheObservation();
            const auto host=m_cache.snapshot();
            for(int i=0; i<32; ++i)
            {
                const auto copy=m_engine->slotStatus();
                ASSERT_TRUE(copy[0].reuse);
                EXPECT_EQ(copy[0].reuse->resident.count, 2u);
                EXPECT_EQ(copy[0].reuse->resident.lastSuccess, last);
                EXPECT_EQ(m_engine->cacheObservation(), observation);
            }
            EXPECT_EQ(m_cache.snapshot().hits, host.hits);
            EXPECT_EQ(m_cache.snapshot().misses, host.misses);
            EXPECT_EQ(m_cache.snapshot().retainedBytes, host.retainedBytes);
            now+=std::chrono::seconds(13);
        });
        const auto idle=reuseStatus();
        EXPECT_EQ(idle.resident.lastSuccess, last);
        ASSERT_TRUE(last);
        EXPECT_EQ(std::chrono::duration_cast<std::chrono::seconds>(now-*last).count(), 13);
        EXPECT_EQ(direct.resident.count, 1u); // earlier copies remain independent
        exclusive([&]()
        {
            auto cancelled=std::make_shared<SlotJob>();
            cancelled->promptTokens=&tokens;
            cancelled->cachePrompt=true;
            cancelled->shouldAbort=[]() { return true; };
            cancelled->scheduling=m_engine->m_demand->accept(m_engine->schedulingProfile(*cancelled));
            EXPECT_FALSE(m_engine->assign(cancelled));
        });
        EXPECT_EQ(reuseStatus().resident.count, 2u);
        EXPECT_EQ(reuseStatus().resident.lastSuccess, last);
        const auto host=m_cache.snapshot();
        exclusive([&]()
        {
            m_engine->discardSession(m_engine->m_slots[0]);
            m_engine->invalidateRecords();
        });
        EXPECT_EQ(reuseStatus().resident.count, 2u);
        EXPECT_EQ(reuseStatus().resident.lastSuccess, last);
        m_engine->stop();
        ASSERT_TRUE(m_engine->slotStatus()[0].reuse);
        EXPECT_EQ(m_engine->slotStatus()[0].reuse->resident.count, 2u);
        EXPECT_EQ(m_cache.snapshot().hits, host.hits);
        EXPECT_EQ(m_cache.snapshot().peakOwnedBytes, host.peakOwnedBytes);
        m_engine.reset();
        load("NOTHINK_MODEL_PATH", "none", 1, true);
        ASSERT_NE(m_engine, nullptr);
        EXPECT_EQ(reuseStatus().resident.count, 0u);
        EXPECT_FALSE(reuseStatus().resident.lastSuccess);
        EXPECT_EQ(m_cache.snapshot().peakOwnedBytes, host.peakOwnedBytes);
    }

    void checkpointReuseHistory()
    {
        m_cache.setCap(0);
        load("MTP_MODEL_PATH", "mtp", 1, true);
        if(!m_engine)
            return;
        auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(200));
        exclusive([&]() { m_engine->m_reuseNow=[&]() { return now; }; });
        auto tokens=prompt();
        ASSERT_EQ(completePrompt(tokens), 0);
        ASSERT_FALSE(m_engine->checkpointCells(0).empty());
        ASSERT_GT(directPrompt(tokens), 0);
        const auto direct=reuseStatus();
        EXPECT_EQ(direct.resident.count, 1u);
        EXPECT_EQ(direct.checkpoint.count, 1u);
        EXPECT_EQ(direct.resident.lastSuccess, now);
        EXPECT_EQ(direct.checkpoint.lastSuccess, now);
        now+=std::chrono::seconds(9);
        // An affinity match prepares resident state before start(), even with
        // host snapshots disabled.
        exclusive([&]()
        {
            m_engine->m_slots[0].affinity.key="resident";
            m_engine->m_slots[0].affinity.order=1;
        });
        SlotJob job;
        job.promptTokens=&tokens;
        job.promptCacheKey="resident";
        job.cachePrompt=true;
        job.maxTokens=0;
        ASSERT_EQ(m_engine->run(job), ErrorCode::Success);
        ASSERT_GT(job.cachedCells, 0);
        const auto prepared=reuseStatus();
        EXPECT_EQ(prepared.resident.count, 2u);
        EXPECT_EQ(prepared.checkpoint.count, 2u);
        EXPECT_EQ(prepared.checkpoint.lastSuccess, now);
        EXPECT_EQ(prepared.hostSession.count, 0u);
        EXPECT_FALSE(prepared.hostSession.lastSuccess);
        EXPECT_EQ(m_cache.snapshot().capBytes, 0u);
        EXPECT_EQ(m_cache.snapshot().hits, 0u);
        EXPECT_EQ(m_cache.snapshot().entries, 0u);
        exclusive([&]() { m_engine->invalidateRecords(); });
        EXPECT_EQ(reuseStatus().checkpoint.count, 2u);
        EXPECT_EQ(publishedSlots()[0].checkpoints->count, 0u);
    }

    void hostReuseHistory()
    {
        load("MTP_MODEL_PATH", "mtp", 1, true);
        if(!m_engine)
            return;
        auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(300));
        exclusive([&]() { m_engine->m_reuseNow=[&]() { return now; }; });
        const auto a=prompt();
        auto b=a;
        b.front()=b.back();
        ASSERT_EQ(runPrompt(a), 0);
        ASSERT_EQ(runPrompt(b), 0);
        auto follow=a;
        follow[follow.size()-12]++;
        ASSERT_GT(runPrompt(follow), 0); // host snapshot uses an embedded anchor
        auto restored=reuseStatus();
        EXPECT_EQ(restored.hostSession.count, 1u);
        EXPECT_EQ(restored.hostSession.lastSuccess, now);
        EXPECT_EQ(restored.resident.count, 0u);
        EXPECT_EQ(restored.checkpoint.count, 0u);
        EXPECT_FALSE(restored.checkpoint.lastSuccess);
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        ASSERT_GT(publishedSlots()[0].checkpoints->count, 0u);
        // Failed target, draft and embedded-anchor restores must remain misses
        // of success telemetry, even when assign retries and prefills cold.
        for(int failure=0; failure<3; ++failure)
        {
            SCOPED_TRACE(failure);
            m_cache.setCap(0);
            exclusive([&]() { m_engine->discardSession(m_engine->m_slots[0]); });
            m_cache.setCap(512*1024*1024);
            ASSERT_EQ(runPrompt(a), 0);
            ASSERT_EQ(runPrompt(b), 0);
            {
                auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, follow.data(), follow.size(),
                    [this](const SessionCache::Entry &entry, size_t cells)
                    { return m_engine->sessionReuseLength(entry, cells); });
                ASSERT_TRUE(pin);
                auto &entry=const_cast<SessionCache::Entry &>(*pin.entry());
                if(failure==0)
                    --entry.target.size;
                else if(failure==1)
                    --entry.draft.size;
                else
                    for(size_t i=0; i<entry.layout().anchors; ++i)
                        entry.anchors()[i].target.size=0;
            }
            const auto before=m_cache.snapshot();
            now+=std::chrono::seconds(5);
            EXPECT_EQ(runPrompt(follow), 0);
            EXPECT_EQ(m_cache.snapshot().restoreFailures, before.restoreFailures+1);
            EXPECT_EQ(m_cache.snapshot().hits, before.hits);
            const auto failed=reuseStatus();
            EXPECT_EQ(failed.hostSession.count, 1u);
            EXPECT_EQ(failed.hostSession.lastSuccess, restored.hostSession.lastSuccess);
            EXPECT_EQ(failed.resident.count, 0u);
            EXPECT_EQ(failed.checkpoint.count, 0u);
        }
    }

    void rejectedCheckpointReuse()
    {
        m_cache.setCap(0);
        load("MTP_MODEL_PATH", "mtp", 1, true);
        if(!m_engine)
            return;
        const auto tokens=prompt();
        ASSERT_EQ(completePrompt(tokens), 0);
        ASSERT_GT(directPrompt(tokens), 0);
        const auto used=reuseStatus();
        EXPECT_EQ(used.resident.count, 1u);
        EXPECT_EQ(used.checkpoint.count, 1u);
        for(int failure=0; failure<4; ++failure)
        {
            SCOPED_TRACE(failure);
            bool draftInvalidated=false;
            exclusive([&]() { m_engine->discardSession(m_engine->m_slots[0]); });
            ASSERT_EQ(runPrompt(tokens), 0);
            exclusive([&]()
            {
                auto &slot=m_engine->m_slots[0];
                ASSERT_GE(slot.checkpoints.size(), 2u);
                auto checkpoint=slot.checkpoints.back();
                if(failure==0)
                    checkpoint.context.pop_back();
                else if(failure==1)
                    checkpoint.draftContext.pop_back();
                else if(failure==2)
                    ++checkpoint.cells; // valid payload, incorrect target position
                slot.checkpoints={std::move(checkpoint)};
                const int cells=slot.checkpoints.back().cells;
                // The latter candidates restore successfully but must still be
                // rejected by keepResident's final position/synchronization checks.
                const int restored=m_engine->restoreCheckpoint(slot, SlotJob(), cells);
                if(failure<2)
                    EXPECT_EQ(restored, 0);
                else
                    EXPECT_EQ(restored, cells);
                if(failure==3)
                {
                    // Removal succeeds, but final synchronization must reject
                    // a draft whose state was invalidated during that removal.
                    m_engine->m_speculative->m_removeFailureForTest=[&](int seq, int, int)
                    {
                        if(!draftInvalidated)
                        {
                            draftInvalidated=true;
                            m_engine->m_speculative->m_valid.at(seq)=false;
                        }
                        return false;
                    };
                }
            });
            EXPECT_EQ(directPrompt(tokens), 0);
            exclusive([&]() { m_engine->m_speculative->m_removeFailureForTest={}; });
            if(failure==3)
                EXPECT_TRUE(draftInvalidated);
            const auto failed=reuseStatus();
            EXPECT_EQ(failed.resident.count, 1u);
            EXPECT_EQ(failed.checkpoint.count, 1u);
            EXPECT_EQ(failed.resident.lastSuccess, used.resident.lastSuccess);
            EXPECT_EQ(failed.checkpoint.lastSuccess, used.checkpoint.lastSuccess);
            EXPECT_EQ(failed.hostSession.count, 0u);
            EXPECT_EQ(m_cache.snapshot().hits, 0u);
        }
    }

    void hostRetryHistory()
    {
        automaticFallback();
        if(!m_engine)
            return;
        const auto restored=reuseStatus();
        EXPECT_EQ(restored.hostSession.count, 1u);
        EXPECT_TRUE(restored.hostSession.lastSuccess);
        EXPECT_EQ(restored.resident.count, 1u);
        EXPECT_TRUE(restored.resident.lastSuccess);
        EXPECT_EQ(restored.checkpoint.count, 0u);
        EXPECT_FALSE(restored.checkpoint.lastSuccess);
        EXPECT_EQ(m_cache.snapshot().restoreFailures, 1u);
        EXPECT_EQ(m_cache.snapshot().hits, restored.hostSession.count);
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
        exclusive([&]()
        {
            follow->scheduling=m_engine->m_demand->accept(m_engine->schedulingProfile(*follow));
            ASSERT_TRUE(m_engine->start(m_engine->m_slots[2], follow));
        });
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

    void invalidDraftCannotBeCached()
    {
        load("NOTHINK_MODEL_PATH", "draft");
        if(!m_engine)
            return;
        auto tokens=prompt();
        const int source=completePrompt(tokens);
        ASSERT_GE(source, 0);
        tokens.push_back(tokens.back());
        exclusive([&]()
        {
            auto &slot=m_engine->m_slots[source];
            auto &spec=*m_engine->m_speculative;
            // A refused removal marks draft state invalid even if its position
            // still matches the target. Position equality cannot certify it.
            spec.m_removeFailureForTest=[](int, int, int) { return true; };
            EXPECT_FALSE(spec.removeCells(source, static_cast<int>(slot.record.size()), -1));
            spec.m_removeFailureForTest={};
            ASSERT_FALSE(spec.valid(source));
            SlotJob follow;
            follow.promptTokens=&tokens;
            follow.cachePrompt=true;
            EXPECT_EQ(m_engine->residentReuseLength(slot, follow), 0);
            EXPECT_FALSE(m_engine->saveSession(slot, m_cache, m_scope));
            EXPECT_EQ(m_cache.snapshot().entries, 0u);
            spec.clearSequence(source);
            EXPECT_TRUE(spec.valid(source));
        });
    }

    void mtpBoundaryRequiresAnchor()
    {
        load("MTP_MODEL_PATH", "mtp");
        if(!m_engine)
            return;
        auto tokens=prompt();
        const int source=completePrompt(tokens);
        ASSERT_GE(source, 0);
        exclusive([&]()
        {
            auto &slot=m_engine->m_slots[source];
            ASSERT_FALSE(slot.checkpoints.empty());
            ASSERT_TRUE(m_engine->saveSession(slot, m_cache, m_scope));
            auto pin=find(tokens);
            ASSERT_TRUE(pin);
            const int expected=slot.checkpoints.back().cells;
            ASSERT_LT(expected, static_cast<int>(tokens.size())-1);
            // Exercise the drafter boundary rule independently of whether the
            // target's memory advertises a rollback restriction.
            m_engine->m_limitedRollback=false;
            SlotJob follow;
            follow.promptTokens=&tokens;
            follow.cachePrompt=true;
            EXPECT_EQ(m_engine->residentReuseLength(slot, follow), expected);
            EXPECT_EQ(m_engine->sessionReuseLength(*pin.entry(), tokens.size()-1), expected);
            EXPECT_EQ(m_engine->restoreSession(m_engine->m_slots[(source+1)%4],
                *pin.entry(), tokens.size()-1, m_cache), expected);
            EXPECT_EQ(m_engine->keepResident(slot, follow, expected), expected);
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

    std::unique_ptr<LlamaSampler> sampler(const std::vector<int32_t> &tokens)
    {
        CompletionRequest request;
        request.temperature=0.0f;
        auto result=std::make_unique<LlamaSampler>(m_model.get(), request, RuntimeOptions());
        EXPECT_TRUE(result->valid())<<result->error();
        for(int32_t token:tokens)
            result->accept(token, false);
        return result;
    }

    int firstToken(const std::vector<int32_t> &tokens, bool reuse, int &cached)
    {
        auto sampling=sampler(tokens);
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=reuse;
        job.maxTokens=1;
        job.sampler=sampling.get();
        int emitted=-1;
        job.onToken=[&](int32_t token) { emitted=token; return true; };
        EXPECT_EQ(m_engine->run(job), ErrorCode::Success)<<job.errorDetail;
        EXPECT_TRUE(job.stopped);
        cached=job.cachedCells;
        return emitted;
    }

    void automaticHybridDivergence(const std::string &speculation, bool anchors=true)
    {
        const bool supported=speculation=="none"||speculation=="mtp";
        load("MTP_MODEL_PATH", speculation, 1, true, supported);
        if(!m_engine)
            return;
        if(!anchors)
            exclusive([&]() { m_engine->m_checkpointing=false; });
        auto a=prompt(), b=a, follow=a;
        b.front()=b.back();
        const int shared=static_cast<int>(a.size())-12;
        follow[shared]++;
        ASSERT_EQ(runPrompt(a), 0);
        const auto checkpoints=m_engine->checkpointCells(0);
        if(anchors)
            ASSERT_FALSE(checkpoints.empty());
        else
            ASSERT_TRUE(checkpoints.empty());
        ASSERT_EQ(runPrompt(b), 0);
        int expected=0;
        for(int cells:checkpoints)
        {
            if(cells<=shared)
                expected=cells;
        }
        if(anchors)
            ASSERT_GT(expected, 0);
        else
        {
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0,
                follow.data(), follow.size(), [this](const SessionCache::Entry &entry, size_t cells)
                { return m_engine->sessionReuseLength(entry, cells); });
            EXPECT_FALSE(pin)<<"a final recurrent state cannot reach this divergence";
        }
        int reused=-1, cold=-1;
        const int restoredToken=firstToken(follow, true, reused);
        EXPECT_EQ(reused, expected);
        EXPECT_EQ(m_cache.snapshot().hits, anchors?1u:0u);
        EXPECT_EQ(m_engine->kvRecord(0), follow)<<"emitted token has no decoded KV cell";
        EXPECT_EQ(firstToken(follow, false, cold), restoredToken);
        EXPECT_EQ(cold, 0);
        EXPECT_LE(m_cache.snapshot().peakOwnedBytes, m_cache.snapshot().capBytes);
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
    }

    void fiveConversationsWithActiveNeighbors(const std::string &variable, const std::string &speculation)
    {
        if(speculation=="mtp")
            m_cache.setCap(size_t(2)*1024*1024*1024);
        load(variable.c_str(), speculation, 4, true);
        if(!m_engine)
            return;
        auto a=prompt();
        std::array<std::vector<int32_t>, 4> resident={a, a, a, a};
        // E displaces A through a partial continuation on sequence 0; B,C,D
        // occupy 1,2,3. These are five independently resumable conversations.
        resident[0][48]++;
        for(int i=1; i<4; ++i)
            resident[i][0]=a.back()+i;
        const int source=completePrompt(a);
        ASSERT_EQ(source, 0);
        ASSERT_GT(runPrompt(resident[0]), 0);
        for(int i=1; i<4; ++i)
            ASSERT_EQ(runPrompt(resident[i]), 0);
        ASSERT_GT(m_cache.snapshot().entries, 0u);
        a.push_back(a.back());
        {
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, a.data(), a.size(),
                [this](const SessionCache::Entry &entry, size_t cells)
                { return m_engine->sessionReuseLength(entry, cells); });
            ASSERT_TRUE(pin);
            ASSERT_EQ(pin.cells(), a.size()-1)<<"fixture allowance must retain the full A session";
            RecordProperty("a_snapshot_bytes", std::to_string(pin.entry()->ownedBytes()));
        }
        std::array<std::vector<int32_t>, 3> active={resident[0], resident[2], resident[3]};
        std::array<int, 3> ids={0, 2, 3};
        std::array<std::unique_ptr<LlamaSampler>, 3> samplers;
        std::array<std::shared_ptr<SlotJob>, 3> jobs;
        std::array<std::future<ErrorCode>, 3> results;
        std::array<int, 3> pieces={0, 0, 0}, before={0, 0, 0}, positions={0, 0, 0};
        std::array<std::vector<int32_t>, 3> emitted;
        std::array<std::vector<int>, 3> checkpointCells;
        std::array<int, 3> draftPositions={0, 0, 0};
        std::array<std::vector<uint8_t>, 3> targetStates, draftStates, drafterStates;
        std::array<std::vector<SlotEngine::Checkpoint>, 3> checkpoints;
        auto targetState=[&](int id)
        {
            std::vector<uint8_t> state(llama_state_seq_get_size_ext(m_engine->m_ctx, id,
                LLAMA_STATE_SEQ_FLAGS_NONE));
            EXPECT_EQ(llama_state_seq_get_data_ext(m_engine->m_ctx, state.data(), state.size(), id,
                LLAMA_STATE_SEQ_FLAGS_NONE), state.size());
            return state;
        };
        auto draftState=[&](int id, std::vector<uint8_t> &context, std::vector<uint8_t> &drafter)
        {
            if(!m_engine->m_speculative)
                return;
            size_t contextBytes=0, drafterBytes=0;
            ASSERT_TRUE(m_engine->m_speculative->sessionSizes(id, contextBytes, drafterBytes));
            context.resize(contextBytes);
            drafter.resize(drafterBytes);
            ASSERT_TRUE(m_engine->m_speculative->saveSession(id,
                context.data(), contextBytes, drafter.data(), drafterBytes));
        };
        auto incoming=std::make_shared<SlotJob>();
        auto completed=std::make_shared<std::promise<ErrorCode>>();
        auto restored=completed->get_future();
        incoming->promptTokens=&a;
        incoming->cachePrompt=true;
        incoming->onFinish=[completed](ErrorCode code) { completed->set_value(code); };
        bool queued=false, observed=false;
        int destination=-1;
        incoming->onStart=[&]()
        {
            observed=true;
            for(int i=0; i<3; ++i)
            {
                auto &neighbor=m_engine->m_slots[ids[i]];
                EXPECT_NE(neighbor.state, SlotEngine::SlotState::Idle);
                EXPECT_EQ(neighbor.job, jobs[i]);
                EXPECT_EQ(neighbor.nPast, positions[i]);
                EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), ids[i]), positions[i]-1);
                EXPECT_EQ(targetState(ids[i]), targetStates[i]);
                std::vector<uint8_t> draft, drafter;
                draftState(ids[i], draft, drafter);
                EXPECT_EQ(draft, draftStates[i]);
                EXPECT_EQ(drafter, drafterStates[i]);
                std::vector<int> cells;
                for(const auto &checkpoint:neighbor.checkpoints)
                    cells.push_back(checkpoint.cells);
                EXPECT_EQ(cells, checkpointCells[i]);
                ASSERT_EQ(neighbor.checkpoints.size(), checkpoints[i].size());
                for(size_t j=0; j<neighbor.checkpoints.size(); ++j)
                {
                    EXPECT_EQ(neighbor.checkpoints[j].context, checkpoints[i][j].context);
                    EXPECT_EQ(neighbor.checkpoints[j].draftContext, checkpoints[i][j].draftContext);
                    EXPECT_EQ(neighbor.checkpoints[j].drafter, checkpoints[i][j].drafter);
                }
                if(m_engine->m_speculative&&m_engine->m_speculative->m_draftCtx)
                    EXPECT_EQ(llama_memory_seq_pos_max(
                        llama_get_memory(m_engine->m_speculative->m_draftCtx), ids[i]), draftPositions[i]);
                before[i]=pieces[i];
            }
            for(const auto &slot:m_engine->m_slots)
            {
                if(slot.job==incoming)
                    destination=slot.id;
            }
            EXPECT_EQ(destination, 1);
            EXPECT_NE(destination, source);
        };
        for(int i=0; i<3; ++i)
        {
            active[i].push_back(active[i].back());
            samplers[i]=sampler(active[i]);
            auto done=std::make_shared<std::promise<ErrorCode>>();
            results[i]=done->get_future();
            jobs[i]=std::make_shared<SlotJob>();
            jobs[i]->promptTokens=&active[i];
            jobs[i]->cachePrompt=true;
            jobs[i]->maxTokens=12;
            jobs[i]->sampler=samplers[i].get();
            jobs[i]->onFinish=[done](ErrorCode code) { done->set_value(code); };
            jobs[i]->onToken=[&, i](int32_t token)
            {
                ++pieces[i];
                emitted[i].push_back(token);
                if(!queued&&pieces[0]>0&&pieces[1]>0&&pieces[2]>0)
                {
                    queued=true;
                    EXPECT_EQ(m_engine->submit(incoming), ErrorCode::Success);
                }
                return false;
            };
        }
        // The queue's abort poll runs before assignment and decode. Capture
        // neighboring state at that boundary, then check it in onStart.
        incoming->shouldAbort=[&]()
        {
            for(int i=0; i<3; ++i)
            {
                const auto &neighbor=m_engine->m_slots[ids[i]];
                positions[i]=neighbor.nPast;
                targetStates[i]=targetState(ids[i]);
                draftState(ids[i], draftStates[i], drafterStates[i]);
                checkpoints[i]=neighbor.checkpoints;
                checkpointCells[i].clear();
                for(const auto &checkpoint:neighbor.checkpoints)
                    checkpointCells[i].push_back(checkpoint.cells);
                if(m_engine->m_speculative&&m_engine->m_speculative->m_draftCtx)
                    draftPositions[i]=llama_memory_seq_pos_max(
                        llama_get_memory(m_engine->m_speculative->m_draftCtx), ids[i]);
            }
            return false;
        };
        // All three jobs enter the same assignment pass.
        {
            std::lock_guard<std::timed_mutex> lock(m_inference);
            for(const auto &job:jobs)
                ASSERT_EQ(m_engine->submit(job), ErrorCode::Success);
        }
        for(auto &result:results)
        {
            const auto status=result.wait_for(std::chrono::seconds(60));
            if(status!=std::future_status::ready)
                m_engine->stop();
            ASSERT_EQ(status, std::future_status::ready);
            EXPECT_EQ(result.get(), ErrorCode::Success);
        }
        ASSERT_TRUE(queued);
        const auto status=restored.wait_for(std::chrono::seconds(60));
        if(status!=std::future_status::ready)
            m_engine->stop();
        ASSERT_EQ(status, std::future_status::ready);
        EXPECT_EQ(restored.get(), ErrorCode::Success);
        EXPECT_TRUE(observed);
        EXPECT_EQ(incoming->cachedCells, static_cast<int>(a.size())-1);
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        EXPECT_EQ(m_engine->kvRecord(destination), a);
        for(int i=0; i<3; ++i)
        {
            EXPECT_GT(pieces[i], before[i])<<"neighbor must keep generating after A's restore";
            EXPECT_EQ(pieces[i], 12);
            const auto record=m_engine->kvRecord(ids[i]);
            ASSERT_GE(record.size(), active[i].size());
            EXPECT_TRUE(std::equal(active[i].begin(), active[i].end(), record.begin()));
        }
        int cold=-1, reused=-1;
        const int token=firstToken(a, true, reused);
        EXPECT_GT(reused, 0);
        EXPECT_EQ(firstToken(a, false, cold), token);
        EXPECT_EQ(cold, 0);
        for(int i=0; i<3; ++i)
        {
            ASSERT_FALSE(emitted[i].empty());
            EXPECT_EQ(firstToken(active[i], false, cold), emitted[i].front())
                <<"neighbor "<<i<<" first token must match its independent cold reference";
            EXPECT_EQ(cold, 0);
        }
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
        EXPECT_LE(m_cache.snapshot().peakOwnedBytes, m_cache.snapshot().capBytes);
        RecordProperty("cache_peak_owned_bytes", std::to_string(m_cache.snapshot().peakOwnedBytes));
    }

    void automaticFailureRecovery()
    {
        load("MTP_MODEL_PATH", "mtp", 1, true);
        if(!m_engine)
            return;
        const auto a=prompt();
        auto b=a;
        b.front()=b.back();
        for(int failure=0; failure<3; ++failure)
        {
            SCOPED_TRACE(failure);
            m_cache.setCap(0);
            exclusive([&]() { m_engine->discardSession(m_engine->m_slots[0]); });
            m_cache.setCap(512*1024*1024);
            ASSERT_EQ(runPrompt(a), 0);
            ASSERT_EQ(runPrompt(b), 0);
            auto follow=a;
            if(failure==2)
                follow[follow.size()-12]++;
            else
                follow.push_back(follow.back());
            {
                auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0,
                    follow.data(), follow.size(), [this](const SessionCache::Entry &entry, size_t cells)
                    { return m_engine->sessionReuseLength(entry, cells); });
                ASSERT_TRUE(pin);
                auto &entry=const_cast<SessionCache::Entry &>(*pin.entry());
                if(failure==0)
                    --entry.target.size;
                else if(failure==1)
                    --entry.draft.size;
                else
                {
                    ASSERT_GT(entry.layout().anchors, 0u);
                    for(size_t i=0; i<entry.layout().anchors; ++i)
                        entry.anchors()[i].target.size=0;
                }
            }
            const auto before=m_cache.snapshot();
            int reused=-1, cold=-1;
            const int token=firstToken(follow, true, reused);
            EXPECT_EQ(reused, 0);
            EXPECT_EQ(m_cache.snapshot().restoreFailures, before.restoreFailures+1);
            EXPECT_EQ(m_cache.snapshot().hits, before.hits);
            EXPECT_EQ(m_engine->kvRecord(0), follow);
            exclusive([&]()
            {
                EXPECT_TRUE(m_engine->m_speculative->sessionSynchronized(0));
                EXPECT_TRUE(m_engine->m_slots[0].draftInSync);
                EXPECT_EQ(m_engine->m_slots[0].recordPromptCells, static_cast<int>(follow.size()));
            });
            EXPECT_EQ(firstToken(follow, false, cold), token);
            EXPECT_EQ(cold, 0);
            EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
        }
    }

    void completedPublication()
    {
        load("NOTHINK_MODEL_PATH", "none", 1, true);
        if(!m_engine)
            return;
        auto a=prompt(), b=a;
        b.front()=b.back();
        auto sampling=sampler(a);
        SlotJob job;
        job.promptTokens=&a;
        job.cachePrompt=true;
        job.maxTokens=16;
        job.sampler=sampling.get();
        std::vector<int32_t> emitted;
        job.onToken=[&](int32_t token)
        {
            emitted.push_back(token);
            return emitted.size()==4;
        };
        ASSERT_EQ(m_engine->run(job), ErrorCode::Success);
        ASSERT_EQ(emitted.size(), 4u);
        EXPECT_TRUE(job.stopped);
        auto expected=a;
        expected.insert(expected.end(), emitted.begin(), emitted.end()-1);
        EXPECT_EQ(m_engine->kvRecord(0), expected);
        ASSERT_EQ(runPrompt(b), 0);
        auto follow=expected;
        follow.push_back(emitted.back());
        EXPECT_EQ(runPrompt(follow), static_cast<int>(expected.size()));
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        // An active job has no completed record. Cancellation can retain
        // confirmed resident cells, but cannot make them host-cache eligible.
        m_cache.setCap(0);
        m_cache.setCap(512*1024*1024);
        bool cancel=false;
        auto cancelledSampling=sampler(b);
        SlotJob cancelled;
        cancelled.promptTokens=&b;
        cancelled.cachePrompt=true;
        cancelled.maxTokens=16;
        cancelled.sampler=cancelledSampling.get();
        cancelled.shouldAbort=[&]() { return cancel; };
        cancelled.onToken=[&](int32_t)
        {
            EXPECT_TRUE(m_engine->m_slots[0].record.empty());
            EXPECT_FALSE(m_engine->saveSession(m_engine->m_slots[0], m_cache, m_engine->m_sessionScope));
            cancel=true;
            return false;
        };
        ASSERT_EQ(m_engine->run(cancelled), ErrorCode::Cancelled);
        EXPECT_EQ(m_engine->kvRecord(0), b);
        exclusive([&]()
        {
            EXPECT_FALSE(m_engine->m_slots[0].recordText);
            EXPECT_FALSE(m_engine->saveSession(m_engine->m_slots[0], m_cache, m_engine->m_sessionScope));
        });
        const size_t entries=m_cache.snapshot().entries;
        EXPECT_EQ(runPrompt(a, false), 0);
        EXPECT_EQ(m_cache.snapshot().entries, entries)<<"cancelled state cannot be admitted on reuse";
        auto tooLong=a;
        tooLong.resize(2049, a.back());
        SlotJob failed;
        failed.promptTokens=&tooLong;
        failed.cachePrompt=true;
        EXPECT_EQ(m_engine->run(failed), ErrorCode::GenerationError);
        EXPECT_EQ(m_engine->kvRecord(0), a)<<"rejected prompt leaves completed state intact";
        exclusive([&]()
        {
            // A decode failure after a request starts must not publish its
            // partially decoded cells, even when the prior request succeeded.
            auto failing=std::make_shared<SlotJob>();
            failing->promptTokens=&b;
            failing->cachePrompt=true;
            failing->scheduling=m_engine->m_demand->accept(m_engine->schedulingProfile(*failing));
            ASSERT_TRUE(m_engine->start(m_engine->m_slots[0], failing));
            m_engine->finish(m_engine->m_slots[0], ErrorCode::GenerationError);
            EXPECT_TRUE(m_engine->m_slots[0].record.empty());
            EXPECT_FALSE(m_engine->saveSession(m_engine->m_slots[0], m_cache, m_engine->m_sessionScope));
        });
        EXPECT_EQ(runPrompt(a), static_cast<int>(a.size())-1);
    }

    void adapterCompatibility()
    {
        const char *path=std::getenv("MOE_LORA_PATH");
        if(!path||!std::filesystem::is_regular_file(path))
            GTEST_SKIP()<<"MOE_LORA_PATH not set or file missing";
        load("MOE_MODEL_PATH", "none", 1, true);
        if(!m_engine)
            return;
        std::unique_ptr<llama_adapter_lora, decltype(&llama_adapter_lora_free)> adapter{
            llama_adapter_lora_init(m_model.get(), path), llama_adapter_lora_free};
        ASSERT_NE(adapter, nullptr);
        auto a=prompt(), b=a;
        b.front()=b.back();
        auto run=[&](const std::vector<int32_t> &tokens, float scale, bool reuse)
        {
            auto sampling=sampler(tokens);
            SlotJob job;
            job.promptTokens=&tokens;
            job.cachePrompt=reuse;
            job.lora.adapters={adapter.get()};
            job.lora.scales={scale};
            job.maxTokens=1;
            job.sampler=sampling.get();
            int token=-1;
            job.onToken=[&](int32_t value) { token=value; return true; };
            EXPECT_EQ(m_engine->run(job), ErrorCode::Success);
            return std::make_pair(job.cachedCells, token);
        };
        EXPECT_EQ(run(a, 0.5f, true).first, 0);
        EXPECT_EQ(run(b, 0.5f, true).first, 0);
        const size_t hits=m_cache.snapshot().hits;
        const auto changed=run(a, 1.0f, true);
        EXPECT_EQ(changed.first, 0)<<"same adapter identity with a new scale is incompatible";
        EXPECT_EQ(m_cache.snapshot().hits, hits);
        EXPECT_EQ(changed.second, run(a, 1.0f, false).second);
        const auto restored=run(a, 0.5f, true);
        EXPECT_EQ(restored.first, static_cast<int>(a.size())-1);
        EXPECT_EQ(m_cache.snapshot().hits, hits+1);
        EXPECT_EQ(restored.second, run(a, 0.5f, false).second);
        // Stop/invalidate while the adapter's generation-local identity lives.
        m_engine->stop();
        EXPECT_EQ(m_cache.snapshot().retainedBytes, 0u);
    }

    void keyedValidity(bool draft)
    {
        load(draft?"MOE_MODEL_PATH":"TINYGEMMA3_PATH", draft?"draft":"none", 1, true, true, draft?2048:8192);
        if(!m_engine)
            return;
        auto a=prompt();
        if(!draft)
        {
            ASSERT_GT(m_engine->m_swaReuse, 100);
            const auto part=a;
            while(a.size()<static_cast<size_t>(m_engine->m_swaReuse+256))
                a.insert(a.end(), part.begin(), part.end());
            ASSERT_LT(a.size(), 8192u);
            exclusive([&]() { m_engine->m_checkpointing=false; });
        }
        SlotJob warm;
        warm.promptTokens=&a;
        warm.promptCacheKey="A";
        warm.cachePrompt=true;
        ASSERT_EQ(m_engine->run(warm), ErrorCode::Success);
        auto follow=a;
        if(draft)
        {
            follow.push_back(a.back());
            exclusive([&]()
            {
                m_engine->m_slots[0].draftInSync=false;
                EXPECT_FALSE(m_engine->saveSession(m_engine->m_slots[0], m_cache, m_engine->m_sessionScope));
            });
        }
        else
        {
            follow.resize(32);
            follow[16]++;
            auto displaced=a;
            displaced.resize(32);
            displaced.front()=a.back();
            SlotJob other;
            other.promptTokens=&displaced;
            other.cachePrompt=true;
            ASSERT_EQ(m_engine->run(other), ErrorCode::Success);
            ASSERT_GT(m_cache.snapshot().entries, 0u);
            EXPECT_TRUE(m_engine->checkpointCells(0).empty());
        }
        const auto before=m_cache.snapshot();
        if(draft)
        {
            SlotJob lookup;
            lookup.promptTokens=&follow;
            lookup.promptCacheKey="A";
            lookup.cachePrompt=true;
            exclusive([&]() { EXPECT_EQ(m_engine->preferredResident(lookup), nullptr); });
        }
        std::vector<int32_t> output;
        for(const bool reuse:{true, false})
        {
            auto sampling=sampler(follow);
            SlotJob job;
            job.promptTokens=&follow;
            job.promptCacheKey="A";
            job.cachePrompt=reuse;
            job.sampler=sampling.get();
            job.maxTokens=1;
            job.onToken=[&](int32_t token) { output.push_back(token); return true; };
            ASSERT_EQ(m_engine->run(job), ErrorCode::Success)<<job.errorDetail;
            EXPECT_EQ(job.cachedCells, 0)<<"a name cannot repair draft synchronization or a missing rollback window";
            EXPECT_EQ(job.promptCells, static_cast<int>(follow.size()));
        }
        ASSERT_EQ(output.size(), 2u);
        EXPECT_EQ(output.front(), output.back())<<"both paths fully prefill this CPU control";
        EXPECT_EQ(m_cache.snapshot().hits, before.hits);
        EXPECT_EQ(m_cache.snapshot().restoreFailures, before.restoreFailures)<<"unusable hosts are not attempted";
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
    }

    void shortSlidingWindow(bool checkpoints)
    {
        load("TINYGEMMA3_PATH", "none", 1, true, true, 8192);
        if(!m_engine)
            return;
        ASSERT_GT(m_engine->m_swaReuse, 18);
        exclusive([&]() { m_engine->m_checkpointing=checkpoints; });
        auto a=prompt();
        a.resize(18);
        auto b=a, follow=a;
        b.front()=b.back();
        follow.push_back(a.back());
        ASSERT_EQ(runPrompt(a), 0);
        if(checkpoints)
            ASSERT_FALSE(m_engine->checkpointCells(0).empty());
        else
            ASSERT_TRUE(m_engine->checkpointCells(0).empty());
        ASSERT_EQ(runPrompt(b), 0);
        {
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0,
                follow.data(), follow.size(),
                [](const SessionCache::Entry &, size_t cells) { return cells; });
            ASSERT_TRUE(pin);
            ASSERT_EQ(pin.entry()->posMin, 0);
            ASSERT_EQ(pin.entry()->layout().anchors>0, checkpoints);
            EXPECT_EQ(pin.cells(), a.size());
        }
        int reused=-1, cold=-1;
        const int token=firstToken(follow, true, reused);
        EXPECT_EQ(reused, static_cast<int>(a.size()))<<"the complete short window is restorable";
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        EXPECT_EQ(m_cache.snapshot().restoreFailures, 0u);
        EXPECT_EQ(firstToken(follow, false, cold), token);
        EXPECT_EQ(cold, 0);

        // A zero cap forces the resident eligibility and rollback path.
        m_cache.setCap(0);
        firstToken(a, false, cold);
        const int residentToken=firstToken(a, true, reused);
        EXPECT_EQ(reused, static_cast<int>(a.size())-1)<<"resident reuse leaves fresh logits";
        EXPECT_EQ(firstToken(a, false, cold), residentToken);
        EXPECT_EQ(cold, 0);
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
    }

    void slidingWindowDivergence()
    {
        load("TINYGEMMA3_PATH", "none", 1, true, true, 8192);
        if(!m_engine)
            return;
        ASSERT_GT(m_engine->m_swaReuse, 0)<<"fixture must use a limited SWA cache";
        exclusive([&]() { m_engine->m_checkpointConfig.minStep=1024; });
        auto a=prompt();
        const auto part=a;
        while(a.size()<static_cast<size_t>(m_engine->m_swaReuse+256))
            a.insert(a.end(), part.begin(), part.end());
        ASSERT_LT(a.size(), 8192u);
        auto b=a, follow=a;
        b.front()=b.back();
        const int shared=m_engine->m_swaReuse-100;
        follow[shared]++;
        ASSERT_EQ(runPrompt(a), 0);
        ASSERT_EQ(runPrompt(b), 0);
        size_t expected=0;
        {
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0,
                follow.data(), follow.size(), [this](const SessionCache::Entry &entry, size_t cells)
                { return m_engine->sessionReuseLength(entry, cells); });
            ASSERT_TRUE(pin);
            EXPECT_GT(pin.entry()->posMin, 0)<<"the final window must have dropped earlier cells";
            expected=pin.cells();
            EXPECT_GT(expected, 0u);
            EXPECT_LT(expected, static_cast<size_t>(shared));
        }
        int reused=-1, cold=-1;
        const int token=firstToken(follow, true, reused);
        EXPECT_EQ(reused, static_cast<int>(expected));
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        EXPECT_EQ(firstToken(follow, false, cold), token);
        EXPECT_EQ(cold, 0);
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
    }

    void queuedPriorityRestoresHostSession()
    {
        load("NOTHINK_MODEL_PATH", "none", 1, true);
        if(!m_engine)
            return;
        const auto a=prompt();
        auto b=a, follow=a;
        b.front()=b.back();
        follow.push_back(a.back());
        ASSERT_EQ(runPrompt(a), 0);
        ASSERT_EQ(runPrompt(b), 0);
        ASSERT_GT(m_cache.snapshot().entries, 0u);

        std::vector<int> started;
        std::promise<ErrorCode> urgentDone, backgroundDone;
        auto urgent=std::make_shared<SlotJob>();
        urgent->promptTokens=&follow;
        urgent->cachePrompt=true;
        urgent->maxTokens=0;
        urgent->priority=-10;
        urgent->onStart=[&]() { started.push_back(-10); };
        urgent->onFinish=[&](ErrorCode result) { urgentDone.set_value(result); };
        auto background=std::make_shared<SlotJob>();
        background->promptTokens=&b;
        background->cachePrompt=true;
        background->maxTokens=0;
        background->priority=10;
        background->onStart=[&]() { started.push_back(10); };
        background->onFinish=[&](ErrorCode result) { backgroundDone.set_value(result); };
        const auto hits=m_cache.snapshot().hits;
        {
            // Both arrivals must be visible before the next admission decision.
            std::lock_guard<std::timed_mutex> lock(m_inference);
            ASSERT_EQ(m_engine->submit(background), ErrorCode::Success);
            ASSERT_EQ(m_engine->submit(urgent), ErrorCode::Success);
        }
        auto urgentResult=urgentDone.get_future(), backgroundResult=backgroundDone.get_future();
        const bool urgentReady=urgentResult.wait_for(std::chrono::seconds(30))==std::future_status::ready;
        const bool backgroundReady=backgroundResult.wait_for(std::chrono::seconds(30))==std::future_status::ready;
        if(!urgentReady||!backgroundReady)
            m_engine->stop();
        ASSERT_TRUE(urgentReady);
        ASSERT_TRUE(backgroundReady);
        EXPECT_EQ(urgentResult.get(), ErrorCode::Success);
        EXPECT_EQ(backgroundResult.get(), ErrorCode::Success);
        EXPECT_EQ(started, (std::vector<int>{-10, 10}));
        EXPECT_EQ(urgent->cachedCells, static_cast<int>(a.size()));
        EXPECT_EQ(background->cachedCells, static_cast<int>(b.size())-1);
        EXPECT_EQ(m_cache.snapshot().hits, hits+2);
        EXPECT_EQ(m_cache.snapshot().restoreFailures, 0u);
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
    }
    void portableLongestHybridBoundary()
    {
        load("MTP_MODEL_PATH", "none", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        const auto tokens=prompt();
        SlotJob warm;
        warm.promptTokens=&tokens;
        warm.cachePrompt=true;
        warm.promptCheckpoints.endpoints={{0, 17, true, false}, {1, 65, false, true}, {2, 97, false, true}};
        ASSERT_EQ(m_engine->run(warm), ErrorCode::Success);
        ASSERT_EQ(m_cache.snapshot().entries, 3u);
        // Overwrite every resident without admitting a completed session: only
        // the three immutable exact-boundary entries can answer these requests.
        auto replacement=tokens;
        replacement.front()++;
        exclusive([&]()
        {
            for(auto &slot:m_engine->m_slots)
                m_engine->discardSession(slot);
        });
        ASSERT_EQ(runPrompt(replacement, false), 0);
        const std::array<int, 8> lengths={110, 80, 40, 10, static_cast<int>(tokens.size()), 97, 65, 17};
        const std::array<int, 8> expected={97, 65, 17, 0, 97, 65, 17, 0};
        for(size_t i=0; i<lengths.size(); ++i)
        {
            SCOPED_TRACE(lengths[i]);
            auto follow=tokens;
            if(i<4)
                follow[lengths[i]]++;
            else
                follow.resize(lengths[i]);
            exclusive([&]()
            {
                for(auto &slot:m_engine->m_slots)
                    m_engine->discardSession(slot);
            });
            const size_t hits=m_cache.snapshot().hits;
            int cached=-1;
            const int token=firstToken(follow, true, cached);
            EXPECT_EQ(cached, expected[i])<<"select the longest saved boundary strictly before prompt end";
            EXPECT_EQ(m_cache.snapshot().hits, hits+(expected[i]>0?1:0));
            int cold=-1;
            EXPECT_EQ(firstToken(follow, false, cold), token)<<"fresh final-token logits match cold sampling";
            EXPECT_EQ(cold, 0);
        }
        EXPECT_EQ(m_cache.snapshot().restoreFailures, 0u);
    }

    void portableResidentCompetition(bool reachable)
    {
        load(reachable?"NOTHINK_MODEL_PATH":"MTP_MODEL_PATH", "none", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        const auto tokens=prompt();
        SlotJob warm;
        warm.promptTokens=&tokens;
        warm.cachePrompt=true;
        warm.promptCheckpoints.endpoints={{0, 33, true, false}};
        ASSERT_EQ(m_engine->run(warm), ErrorCode::Success);
        ASSERT_EQ(m_engine->kvRecord(0), tokens);
        auto follow=tokens;
        const int common=static_cast<int>(tokens.size())-12;
        follow[common]++;
        // A completed hybrid session cannot replace the earlier recurrent state.
        exclusive([&]()
        {
            if(!reachable)
                ASSERT_TRUE(m_engine->saveSession(m_engine->m_slots[0], m_cache, m_engine->m_sessionScope));
            SlotJob probe;
            probe.promptTokens=&follow;
            probe.cachePrompt=true;
            EXPECT_EQ(m_engine->reuseLength(m_engine->m_slots[0], probe), common);
            EXPECT_EQ(m_engine->residentReuseLength(m_engine->m_slots[0], probe), reachable?common:0);
            auto candidate=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, follow.data(), follow.size(),
                [this](const SessionCache::Entry &entry, size_t cells)
                { return m_engine->sessionReuseLength(entry, cells); });
            ASSERT_TRUE(candidate);
            EXPECT_EQ(candidate.cells(), 33u)<<"a later hybrid state cannot rank at an unsaved earlier boundary";
        });
        const size_t hits=m_cache.snapshot().hits;
        EXPECT_EQ(runPrompt(follow), reachable?common:33);
        EXPECT_EQ(m_cache.snapshot().hits, hits+(reachable?0:1));
        if(reachable)
            EXPECT_EQ(m_engine->kvRecord(0), follow)<<"longer eligible resident wins over the shorter portable boundary";
        else
        {
            EXPECT_EQ(m_engine->kvRecord(0), tokens)<<"unreachable resident must remain untouched";
            EXPECT_EQ(m_engine->kvRecord(1), follow)<<"portable boundary restores to an available different slot";
        }
        EXPECT_EQ(m_cache.snapshot().restoreFailures, 0u);
    }

    void portableBusySource(const char *variable, const std::string &speculation)
    {
        load(variable, speculation, 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        const auto tokens=prompt();
        auto neighbor=tokens, follow=tokens;
        neighbor.front()++;
        follow[80]++;
        const std::array<const std::vector<int32_t> *, 2> prompts={&tokens, &neighbor};
        std::array<std::unique_ptr<LlamaSampler>, 2> samplers;
        std::array<std::shared_ptr<SlotJob>, 2> active;
        std::array<std::future<ErrorCode>, 2> results;
        std::array<std::vector<int32_t>, 2> emitted;
        std::array<std::vector<uint8_t>, 2> states, drafts, drafters;
        std::array<int, 2> positions={0, 0}, before={0, 0};
        auto targetState=[&](int seq)
        {
            std::vector<uint8_t> state(llama_state_seq_get_size_ext(m_engine->m_ctx, seq, LLAMA_STATE_SEQ_FLAGS_NONE));
            EXPECT_EQ(llama_state_seq_get_data_ext(m_engine->m_ctx, state.data(), state.size(), seq,
                LLAMA_STATE_SEQ_FLAGS_NONE), state.size());
            return state;
        };
        auto draftState=[&](int seq, std::vector<uint8_t> &context, std::vector<uint8_t> &drafter)
        {
            if(!m_engine->m_speculative)
                return;
            size_t contextBytes=0, drafterBytes=0;
            ASSERT_TRUE(m_engine->m_speculative->sessionSizes(seq, contextBytes, drafterBytes));
            context.resize(contextBytes);
            drafter.resize(drafterBytes);
            ASSERT_TRUE(m_engine->m_speculative->saveSession(seq, context.data(), contextBytes,
                drafter.data(), drafterBytes));
        };
        auto incoming=std::make_shared<SlotJob>();
        std::promise<ErrorCode> done;
        auto result=done.get_future();
        auto incomingSampler=sampler(follow);
        std::vector<int32_t> incomingTokens;
        incoming->promptTokens=&follow;
        incoming->cachePrompt=true;
        incoming->sampler=incomingSampler.get();
        incoming->maxTokens=6;
        incoming->onToken=[&](int32_t token) { incomingTokens.push_back(token); return false; };
        incoming->onFinish=[&](ErrorCode code) { done.set_value(code); };
        bool queued=false, observed=false, snapshotTaken=false;
        m_engine->m_beforeAssignForTest=[&](const SlotJob &job)
        {
            if(&job!=incoming.get())
                return;
            EXPECT_FALSE(snapshotTaken);
            EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), 2), -1);
            snapshotTaken=true;
            for(int i=0; i<2; ++i)
            {
                positions[i]=m_engine->m_slots[i].nPast;
                states[i]=targetState(i);
                draftState(i, drafts[i], drafters[i]);
            }
        };
        incoming->onStart=[&]()
        {
            observed=true;
            EXPECT_TRUE(snapshotTaken);
            EXPECT_EQ(incoming->cachedCells, 65)<<"active source must supply its longest portable boundary";
            EXPECT_EQ(m_engine->m_slots[2].job, incoming);
            for(int i=0; i<2; ++i)
            {
                EXPECT_EQ(m_engine->m_slots[i].job, active[i]);
                EXPECT_NE(m_engine->m_slots[i].state, SlotEngine::SlotState::Idle);
                EXPECT_EQ(m_engine->m_slots[i].nPast, positions[i]);
                EXPECT_EQ(targetState(i), states[i]);
                std::vector<uint8_t> draft, drafter;
                draftState(i, draft, drafter);
                EXPECT_EQ(draft, drafts[i]);
                EXPECT_EQ(drafter, drafters[i]);
                before[i]=static_cast<int>(emitted[i].size());
            }
            if(m_engine->m_speculative)
                EXPECT_TRUE(m_engine->m_speculative->sessionSynchronized(2));
        };
        for(int i=0; i<2; ++i)
        {
            samplers[i]=sampler(*prompts[i]);
            auto completed=std::make_shared<std::promise<ErrorCode>>();
            results[i]=completed->get_future();
            active[i]=std::make_shared<SlotJob>();
            active[i]->promptTokens=prompts[i];
            active[i]->cachePrompt=true;
            active[i]->maxTokens=10;
            active[i]->sampler=samplers[i].get();
            if(i==0)
                active[i]->promptCheckpoints.endpoints={{0, 33, true, false}, {1, 65, false, true}};
            active[i]->onFinish=[completed](ErrorCode code) { completed->set_value(code); };
            active[i]->onToken=[&, i](int32_t token)
            {
                emitted[i].push_back(token);
                if(!queued&&!emitted[0].empty()&&!emitted[1].empty())
                {
                    queued=true;
                    EXPECT_EQ(m_engine->submit(incoming), ErrorCode::Success);
                }
                return false;
            };
        }
        {
            std::lock_guard<std::timed_mutex> lock(m_inference);
            for(const auto &job:active)
                ASSERT_EQ(m_engine->submit(job), ErrorCode::Success);
        }
        for(auto &future:results)
        {
            const auto status=future.wait_for(std::chrono::seconds(60));
            if(status!=std::future_status::ready)
                m_engine->stop();
            ASSERT_EQ(status, std::future_status::ready);
            EXPECT_EQ(future.get(), ErrorCode::Success);
        }
        const auto status=result.wait_for(std::chrono::seconds(60));
        if(status!=std::future_status::ready)
            m_engine->stop();
        ASSERT_EQ(status, std::future_status::ready);
        EXPECT_EQ(result.get(), ErrorCode::Success);
        ASSERT_TRUE(queued);
        ASSERT_TRUE(observed);
        EXPECT_EQ(incoming->cachedCells, 65);
        const auto restoredRecord=m_engine->kvRecord(2);
        ASSERT_GE(restoredRecord.size(), follow.size());
        EXPECT_TRUE(std::equal(follow.begin(), follow.end(), restoredRecord.begin()));
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        ASSERT_EQ(incomingTokens.size(), 6u);
        RecordProperty("incoming_drafted_tokens", incoming->draftTokens);
        RecordProperty("incoming_accepted_tokens", incoming->acceptedTokens);
        if(speculation=="draft"||speculation=="mtp")
            EXPECT_GT(incoming->draftTokens, 0)<<"restored generation executes speculative verification";
        int incomingCold=-1;
        EXPECT_EQ(firstToken(follow, false, incomingCold), incomingTokens.front())<<"restored generation cold first token";
        EXPECT_EQ(incomingCold, 0);
        for(int i=0; i<2; ++i)
        {
            EXPECT_GT(static_cast<int>(emitted[i].size()), before[i])<<"active neighbor continues after restore";
            EXPECT_EQ(emitted[i].size(), 10u);
            int cached=-1;
            EXPECT_EQ(firstToken(*prompts[i], false, cached), emitted[i].front())<<"neighbor cold first token";
            EXPECT_EQ(cached, 0);
        }
        EXPECT_EQ(m_cache.snapshot().restoreFailures, 0u);
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
        exclusive([&]() { m_engine->m_beforeAssignForTest={}; });
    }

    void portableBoundaryCapture(const char *variable, const std::string &speculation)
    {
        load(variable, speculation, 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        std::vector<int32_t> tokens=prompt();
        const size_t boundary=33;
        auto sampling=sampler(tokens);
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=true;
        job.maxTokens=1;
        job.sampler=sampling.get();
        job.promptCheckpoints.endpoints={{0, boundary, true, false}, {0, boundary, false, true},
            {1, tokens.size(), false, true}};
        SessionCache::Pin captured;
        int source=-1;
        job.onToken=[&](int32_t)
        {
            for(const auto &slot:m_engine->m_slots)
                if(slot.state==SlotEngine::SlotState::Generating)
                    source=slot.id;
            captured=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, tokens.data(), tokens.size(),
                [boundary](const SessionCache::Entry &entry, size_t common)
                { return entry.layout().tokens==boundary&&common>=boundary?boundary:0; });
            EXPECT_TRUE(captured)<<"complete portable boundary must exist while the source is still active";
            EXPECT_EQ(m_cache.snapshot().entries, 1u)<<"coincident automatic/explicit endpoints coalesce";
            return true;
        };
        ASSERT_EQ(m_engine->run(job), ErrorCode::Success);
        ASSERT_TRUE(captured);
        EXPECT_EQ(job.promptCells, static_cast<int>(tokens.size()));
        EXPECT_EQ(job.cachedCells, 0);
        ASSERT_GE(source, 0);
        const auto &entry=*captured.entry();
        EXPECT_EQ(entry.layout().tokens, boundary);
        EXPECT_EQ(entry.promptCells, boundary);
        EXPECT_EQ(entry.posMax, static_cast<int>(boundary)-1);
        EXPECT_GT(entry.target.size, 8u);
        EXPECT_EQ(entry.layout().anchors, 0u);
        EXPECT_EQ(entry.captureReason, SessionCache::CaptureReason::InitialSystemAndMessageEnd);
        EXPECT_TRUE(std::equal(tokens.begin(), tokens.begin()+boundary, entry.tokens()));
        if(speculation=="draft"||speculation=="mtp")
            EXPECT_GT(entry.draft.size, 8u);
        if(speculation=="mtp")
            EXPECT_GT(entry.drafter.size, 0u);
        RecordProperty("boundary_tokens", static_cast<int>(boundary));
        RecordProperty("snapshot_owned_bytes", std::to_string(entry.ownedBytes()));
        RecordProperty("snapshot_target_bytes", std::to_string(entry.target.size));
        RecordProperty("snapshot_draft_bytes", std::to_string(entry.draft.size));
        RecordProperty("snapshot_drafter_bytes", std::to_string(entry.drafter.size));
        exclusive([&]()
        {
            auto decode=[&](int seq, const std::vector<int32_t> &input, int begin, int end)
            {
                std::unique_ptr<llama_batch_ext, decltype(&llama_batch_ext_free)> batch(
                    llama_batch_ext_init(m_engine->m_ctx), llama_batch_ext_free);
                ASSERT_NE(batch, nullptr);
                for(int i=begin; i<end; ++i)
                {
                    const int index=llama_batch_ext_add_token(batch.get(), seq, input[i]);
                    ASSERT_GE(index, 0);
                    const llama_pos pos=i;
                    ASSERT_TRUE(llama_batch_ext_set_pos(batch.get(), index, &pos));
                    ASSERT_TRUE(llama_batch_ext_set_output_logits(batch.get(), index, i==end-1));
                }
                const int result=llama_process(m_engine->m_ctx, LLAMA_PROCESS_TYPE_DECODE, batch.get());
                ASSERT_EQ(result, 0);
            };
            auto state=[&](int seq)
            {
                std::vector<uint8_t> bytes(llama_state_seq_get_size_ext(m_engine->m_ctx, seq, LLAMA_STATE_SEQ_FLAGS_NONE));
                EXPECT_EQ(llama_state_seq_get_data_ext(m_engine->m_ctx, bytes.data(), bytes.size(), seq,
                    LLAMA_STATE_SEQ_FLAGS_NONE), bytes.size());
                return bytes;
            };
            m_engine->discardSession(m_engine->m_slots[source]);
            const int destination=(source+1)%4;
            const int cold=(source+2)%4;
            const int neighbor=(source+3)%4;
            std::vector<int32_t> replacement(tokens.rbegin(), tokens.rend());
            ASSERT_NO_FATAL_FAILURE(decode(source, replacement, 0, 13));
            ASSERT_NO_FATAL_FAILURE(decode(neighbor, tokens, 0, 15));
            const auto sourceState=state(source), neighborState=state(neighbor);
            ASSERT_EQ(m_engine->restoreSession(m_engine->m_slots[destination], entry, boundary, m_cache),
                static_cast<int>(boundary));
            EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), destination),
                static_cast<int>(boundary)-1);
            if(m_engine->m_speculative)
            {
                EXPECT_TRUE(m_engine->m_speculative->sessionSynchronized(destination));
                std::vector<uint8_t> draft(entry.draft.size), drafter(entry.drafter.size);
                ASSERT_TRUE(m_engine->m_speculative->saveSession(destination, draft.data(), draft.size(),
                    drafter.data(), drafter.size()));
                EXPECT_TRUE(std::equal(drafter.begin(), drafter.end(), entry.state()+entry.drafter.offset));
            }
            std::vector<int32_t> changed=tokens;
            changed[boundary+2]=tokens[boundary+7];
            ASSERT_NO_FATAL_FAILURE(decode(destination, changed, static_cast<int>(boundary), static_cast<int>(changed.size())));
            const int vocabSize=llama_vocab_n_tokens(llama_model_get_vocab(m_model.get()));
            const float *warm=llama_get_logits_ith(m_engine->m_ctx, -1);
            ASSERT_NE(warm, nullptr);
            const std::vector<float> expected(warm, warm+vocabSize);
            ASSERT_NO_FATAL_FAILURE(decode(cold, changed, 0, static_cast<int>(boundary)));
            ASSERT_NO_FATAL_FAILURE(decode(cold, changed, static_cast<int>(boundary), static_cast<int>(changed.size())));
            const float *actual=llama_get_logits_ith(m_engine->m_ctx, -1);
            ASSERT_NE(actual, nullptr);
            float maxError=0;
            for(int i=0; i<vocabSize; ++i)
            {
                ASSERT_TRUE(std::isfinite(expected[i]));
                ASSERT_TRUE(std::isfinite(actual[i]));
                maxError=std::max(maxError, std::abs(expected[i]-actual[i]));
            }
            RecordProperty("max_logit_error", std::to_string(maxError));
            EXPECT_LT(maxError, 0.002f)<<"matched-boundary cold/restored target logits";
            EXPECT_EQ(state(source), sourceState);
            EXPECT_EQ(state(neighbor), neighborState);
        });
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
    }

    void portableDisabledPolicy(bool reuse, bool enabled)
    {
        load("NOTHINK_MODEL_PATH", "none", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        if(!enabled)
            m_cache.setCap(0);
        std::vector<int32_t> tokens=prompt();
        int splits=0;
        m_engine->m_serviceObserver=[&](bool, bool, const std::vector<SlotEngine::ServiceObservation> &observations)
        {
            for(const auto &observation:observations)
                if(observation.prefilling&&observation.cells==33)
                    ++splits;
        };
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=reuse;
        job.promptCheckpoints.endpoints={{0, 33, true, true}};
        ASSERT_EQ(m_engine->run(job), ErrorCode::Success);
        EXPECT_EQ(splits, 0)<<"disabled portable policy must not force a prefill split";
        EXPECT_EQ(job.promptCells, static_cast<int>(tokens.size()));
        EXPECT_EQ(job.cachedCells, 0);
        EXPECT_EQ(m_cache.snapshot().entries, 0u);
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
    }

    void portableDeduplication()
    {
        load("NOTHINK_MODEL_PATH", "none", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        std::vector<int32_t> tokens=prompt();
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=true;
        job.promptCheckpoints.endpoints={{0, 33, true, true}};
        ASSERT_EQ(m_engine->run(job), ErrorCode::Success);
        auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, tokens.data(), tokens.size(),
            [](const SessionCache::Entry &entry, size_t common)
            { return entry.layout().tokens==33&&common>=33?33:0; });
        ASSERT_TRUE(pin);
        exclusive([&]()
        {
            auto &slot=m_engine->m_slots[0];
            m_engine->discardSession(slot);
            ASSERT_EQ(m_engine->restoreSession(slot, *pin.entry(), 33, m_cache), 33);
            slot.job=std::make_shared<SlotJob>(job);
            slot.state=SlotEngine::SlotState::Prefill;
            slot.nPast=0;
            slot.promptRecord=tokens;
            m_engine->planPortableCheckpoints(slot);
            EXPECT_TRUE(slot.portableAt.empty())<<"existing compatible tokens must avoid another split";
            slot.nPast=33;
            slot.confirmed.reset(33);
            m_engine->savePortableCheckpoint(slot, job.promptCheckpoints.endpoints.front());
            m_engine->savePortableCheckpoint(slot, job.promptCheckpoints.endpoints.front());
            EXPECT_EQ(m_cache.snapshot().entries, 1u)<<"do not serialize an already cached boundary again";
            slot.promptRecord[0]=tokens[0]+1;
            m_engine->planPortableCheckpoints(slot); // nPast still 33 excludes an earlier endpoint.
            slot.nPast=0;
            m_engine->planPortableCheckpoints(slot);
            EXPECT_EQ(slot.portableAt.size(), 1u)<<"actual token divergence must reject deduplication";
            slot.clearWork();
            slot.job.reset();
        });
    }

    void portableRepeatedSessionAdmission()
    {
        load("NOTHINK_MODEL_PATH", "none", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        const auto tokens=prompt();
        const int source=completePrompt(tokens);
        exclusive([&]()
        {
            auto &slot=m_engine->m_slots[source];
            ASSERT_TRUE(m_engine->saveSession(slot, m_cache, m_engine->m_sessionScope));
            const auto before=m_cache.snapshot();
            // Exact admission must be checked before requesting another payload.
            m_cache.setCap(before.retainedBytes);
            auto extended=tokens;
            extended.push_back(tokens.back());
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, extended.data(), extended.size(),
                [](const SessionCache::Entry &, size_t common) { return common; });
            ASSERT_TRUE(pin);
            EXPECT_TRUE(m_engine->saveSession(slot, m_cache, m_engine->m_sessionScope))
                <<"an already cached compatible session needs no second reservation";
            EXPECT_EQ(m_cache.snapshot().entries, before.entries);
            EXPECT_EQ(m_cache.snapshot().retainedBytes, before.retainedBytes);
            EXPECT_EQ(m_cache.snapshot().peakOwnedBytes, before.peakOwnedBytes);
            EXPECT_EQ(m_cache.snapshot().evictions, before.evictions);
        });
    }

    void portableOversizeScratchAdmission(bool payloadFits=false)
    {
        load("MTP_MODEL_PATH", "mtp", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        const auto tokens=prompt();
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=true;
        job.promptCheckpoints.endpoints={{0, 33, true, true}};
        ASSERT_EQ(m_engine->run(job), ErrorCode::Success);
        size_t bytes=0;
        {
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, tokens.data(), tokens.size(),
                [](const SessionCache::Entry &, size_t common) { return common; });
            ASSERT_TRUE(pin);
            bytes=pin.entry()->ownedBytes();
        }
        size_t fullBytes=0, scratchBytes=0;
        exclusive([&]()
        {
            size_t draft=0, drafter=0;
            ASSERT_TRUE(m_engine->m_speculative->sessionSizes(0, draft, drafter));
            const size_t target=llama_state_seq_get_size_ext(m_engine->m_ctx, 0, LLAMA_STATE_SEQ_FLAGS_NONE);
            fullBytes=SessionCache::ownedBytes({tokens.size(), 0, 0, target+draft+drafter});
            scratchBytes=m_engine->m_speculative->sessionScratchBytes();
        });
        ASSERT_GT(fullBytes, bytes);
        ASSERT_GT(scratchBytes, 0u);
        m_cache.setCap(payloadFits?fullBytes:bytes);
        const auto before=m_cache.snapshot();
        exclusive([&]()
        {
            // The completed payload and its MTP scratch cannot fit together.
            // A doomed save must not evict the useful prefix.
            auto &slot=m_engine->m_slots[0];
            EXPECT_FALSE(m_engine->saveSession(slot, m_cache, m_engine->m_sessionScope));
        });
        EXPECT_EQ(m_cache.snapshot().entries, 1u);
        EXPECT_EQ(m_cache.snapshot().retainedBytes, bytes);
        EXPECT_EQ(m_cache.snapshot().evictions, before.evictions)<<"oversize admission must precede scratch eviction";
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
        EXPECT_LE(m_cache.snapshot().peakOwnedBytes, 512u*1024*1024);
        if(payloadFits)
        {
            // With scratch now allowed, a completed session competes with the
            // boundary in the same LRU and evicts it under the same allowance.
            m_cache.setCap(fullBytes+scratchBytes);
            exclusive([&]()
            {
                ASSERT_TRUE(m_engine->saveSession(m_engine->m_slots[0], m_cache, m_engine->m_sessionScope));
            });
            EXPECT_EQ(m_cache.snapshot().entries, 1u);
            EXPECT_EQ(m_cache.snapshot().retainedBytes, fullBytes);
            EXPECT_EQ(m_cache.snapshot().evictions, before.evictions+1);
            EXPECT_LE(m_cache.snapshot().peakOwnedBytes, fullBytes+scratchBytes);
            EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
            EXPECT_FALSE(m_cache.containsExact(m_engine->m_sessionScope, tokens.data(), 33,
                [](const SessionCache::Entry &) { return true; }));
            auto follow=tokens;
            follow.push_back(tokens.back());
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, follow.data(), follow.size(),
                [](const SessionCache::Entry &, size_t common) { return common; });
            ASSERT_TRUE(pin);
            EXPECT_EQ(pin.entry()->captureReason, SessionCache::CaptureReason::CompletedSession);
            m_cache.setCap(0);
            EXPECT_EQ(m_cache.snapshot().retainedBytes, fullBytes)<<"pin stays charged after cap shrink";
            EXPECT_FALSE(m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, follow.data(), follow.size(),
                [](const SessionCache::Entry &, size_t common) { return common; }));
            pin={};
            EXPECT_EQ(m_cache.snapshot().retainedBytes, 0u);
        }
    }

    void portableCancellationDuringSave()
    {
        load("MTP_MODEL_PATH", "mtp", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        const auto tokens=prompt();
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=true;
        job.promptCheckpoints.endpoints={{0, 33, true, true}};
        bool cancelled=false;
        job.shouldAbort=[&]()
        {
            cancelled|=m_cache.snapshot().reservedBytes>0;
            return cancelled;
        };
        EXPECT_EQ(m_engine->run(job), ErrorCode::Cancelled);
        EXPECT_TRUE(cancelled)<<"cancellation is observed after serialization but before publication";
        EXPECT_EQ(m_cache.snapshot().entries, 0u)<<"cancelled snapshot must never be searchable";
        EXPECT_EQ(m_cache.snapshot().retainedBytes, 0u);
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
        EXPECT_EQ(m_cache.snapshot().hits, 0u);
        exclusive([&]()
        {
            for(auto &slot:m_engine->m_slots)
            {
                EXPECT_FALSE(slot.recordText);
                EXPECT_FALSE(m_engine->saveSession(slot, m_cache, m_engine->m_sessionScope));
            }
        });
    }

    void portableRestoreFailureCleanup()
    {
        load("MTP_MODEL_PATH", "mtp", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        auto tokens=prompt();
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=true;
        job.promptCheckpoints.endpoints={{0, 33, true, true}};
        ASSERT_EQ(m_engine->run(job), ErrorCode::Success);
        auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, tokens.data(), tokens.size(),
            [](const SessionCache::Entry &, size_t common) { return common; });
        ASSERT_TRUE(pin);
        auto &entry=const_cast<SessionCache::Entry &>(*pin.entry());
        exclusive([&]()
        {
            auto state=[&](int seq)
            {
                std::vector<uint8_t> bytes(llama_state_seq_get_size_ext(m_engine->m_ctx, seq, LLAMA_STATE_SEQ_FLAGS_NONE));
                EXPECT_EQ(llama_state_seq_get_data_ext(m_engine->m_ctx, bytes.data(), bytes.size(), seq,
                    LLAMA_STATE_SEQ_FLAGS_NONE), bytes.size());
                return bytes;
            };
            const auto source=state(0);
            auto &destination=m_engine->m_slots[2];
            const auto target=entry.target, draft=entry.draft;
            for(int failure=0; failure<3; ++failure)
            {
                SCOPED_TRACE(failure);
                ASSERT_EQ(m_engine->restoreSession(destination, entry, 33, m_cache), 33);
                ASSERT_TRUE(m_engine->m_speculative->sessionSynchronized(2));
                if(failure==0)
                    --entry.target.size;
                else if(failure==1)
                    --entry.draft.size;
                else
                    m_cache.setCap(entry.ownedBytes()); // pin fits, restore workspace does not
                EXPECT_EQ(m_engine->restoreSession(destination, entry, 33, m_cache), 0);
                EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), 2), -1);
                EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_speculative->m_draftCtx), 2), -1);
                EXPECT_TRUE(destination.record.empty());
                EXPECT_TRUE(destination.checkpoints.empty());
                EXPECT_FALSE(destination.draftInSync);
                EXPECT_EQ(destination.nPast, 0);
                EXPECT_EQ(destination.recordPromptCells, 0);
                EXPECT_TRUE(destination.recordLora.adapters.empty());
                EXPECT_FALSE(destination.hasPending);
                size_t contextBytes=0, drafterBytes=0;
                ASSERT_TRUE(m_engine->m_speculative->sessionSizes(2, contextBytes, drafterBytes));
                std::vector<uint8_t> context(contextBytes), drafter(drafterBytes);
                ASSERT_TRUE(m_engine->m_speculative->saveSession(2, context.data(), context.size(),
                    drafter.data(), drafter.size()));
                EXPECT_EQ(drafter, m_engine->m_speculative->m_emptyDrafter)<<"failed restore resets MTP carry-over";
                EXPECT_EQ(state(0), source);
                EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
                entry.target=target;
                entry.draft=draft;
                m_cache.setCap(512*1024*1024);
            }
        });
        EXPECT_EQ(m_cache.snapshot().hits, 0u);
        pin={};
        const auto generation=m_engine->m_sessionScope;
        m_engine.reset();
        EXPECT_EQ(m_cache.snapshot().entries, 0u)<<"engine generation invalidation releases portable entries";
        EXPECT_EQ(m_cache.snapshot().retainedBytes, 0u);
        EXPECT_FALSE(m_cache.reserve(generation, {33, 0, 0, 32}));
    }

    void portableWarmOptOut()
    {
        load("NOTHINK_MODEL_PATH", "none", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        const auto tokens=prompt();
        SlotJob warm;
        warm.promptTokens=&tokens;
        warm.cachePrompt=true;
        warm.promptCheckpoints.endpoints={{0, 33, true, true}};
        ASSERT_EQ(m_engine->run(warm), ErrorCode::Success);
        const auto before=m_cache.snapshot();
        auto follow=tokens;
        follow[80]=tokens[85];
        SlotJob disabled;
        disabled.promptTokens=&follow;
        disabled.cachePrompt=false;
        disabled.promptCheckpoints.endpoints={{0, 33, true, true}, {1, 65, false, true}};
        ASSERT_EQ(m_engine->run(disabled), ErrorCode::Success);
        EXPECT_EQ(disabled.cachedCells, 0);
        EXPECT_EQ(disabled.promptCells, static_cast<int>(follow.size()));
        EXPECT_EQ(m_cache.snapshot().hits, before.hits);
        EXPECT_EQ(m_cache.snapshot().misses, before.misses)<<"opt-out must bypass portable lookup";
        EXPECT_FALSE(m_cache.containsExact(m_engine->m_sessionScope, follow.data(), 65,
            [](const SessionCache::Entry &) { return true; }));
        // Ordinary completed records remain available independently of portable policy.
        EXPECT_EQ(runPrompt(follow), static_cast<int>(follow.size())-1);
        EXPECT_EQ(m_cache.snapshot().reservedBytes, 0u);
    }

    void portableMultipleBoundaries()
    {
        load("MTP_MODEL_PATH", "none", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        std::vector<int32_t> tokens=prompt();
        SlotJob job;
        job.promptTokens=&tokens;
        job.cachePrompt=true;
        job.promptCheckpoints.endpoints={{0, 17, true, false}, {1, 65, false, true}, {2, 97, false, true}};
        ASSERT_EQ(m_engine->run(job), ErrorCode::Success);
        ASSERT_EQ(m_cache.snapshot().entries, 3u);
        for(size_t boundary:{17u, 65u, 97u})
        {
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, tokens.data(), tokens.size(),
                [boundary](const SessionCache::Entry &entry, size_t common)
                { return entry.layout().tokens==boundary&&common>=boundary?boundary:0; });
            ASSERT_TRUE(pin)<<boundary;
            EXPECT_EQ(pin.entry()->captureReason, boundary==17?SessionCache::CaptureReason::InitialSystem
                :SessionCache::CaptureReason::MessageEnd);
            exclusive([&]()
            {
                m_engine->discardSession(m_engine->m_slots[0]);
                ASSERT_EQ(m_engine->restoreSession(m_engine->m_slots[1], *pin.entry(), boundary, m_cache),
                    static_cast<int>(boundary));
                EXPECT_EQ(llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), 1),
                    static_cast<int>(boundary)-1);
            });
        }
    }

    void portableUnsupportedSpeculation(const std::string &speculation)
    {
        load("MTP_MODEL_PATH", speculation, 4, true, false);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        const auto tokens=prompt();
        SlotJob warm;
        warm.promptTokens=&tokens;
        warm.cachePrompt=true;
        warm.promptCheckpoints.endpoints={{0, 33, true, false}, {1, 65, false, true}};
        ASSERT_EQ(m_engine->run(warm), ErrorCode::Success);
        ASSERT_EQ(m_cache.snapshot().portableSaves, 2u);
        auto follow=tokens, replacement=tokens;
        follow[80]++;
        replacement.front()++;
        exclusive([&]()
        {
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, follow.data(), follow.size(),
                [this](const SessionCache::Entry &entry, size_t cells)
                { return m_engine->sessionReuseLength(entry, cells); });
            ASSERT_TRUE(pin);
            EXPECT_EQ(pin.cells(), 65u);
            EXPECT_EQ(pin.entry()->draft.size, 0u);
            EXPECT_EQ(pin.entry()->drafter.size, 0u);
            m_engine->discardSession(m_engine->m_slots[0]);
        });
        ASSERT_EQ(runPrompt(replacement, false), 0);
        int cached=-1, cold=-1;
        const int token=firstToken(follow, true, cached);
        EXPECT_EQ(cached, 65)<<"unsupported hybrid proposer uses a complete target-only boundary";
        EXPECT_EQ(m_cache.snapshot().hits, 1u);
        EXPECT_EQ(m_engine->kvRecord(1), follow);
        EXPECT_EQ(firstToken(follow, false, cold), token);
        EXPECT_EQ(cold, 0);
    }

    void portableNgramProposals()
    {
        const std::string code="def summarize(orders):\n"
            "    total = 0\n    count = 0\n    for order in orders:\n"
            "        if order.status == \"paid\":\n"
            "            total += order.amount\n            count += 1\n"
            "    average = total / count if count else 0\n"
            "    return {\"total\": total, \"count\": count, \"average\": average}\n";
        const std::string prefix="<|im_start|>system\nEdit Python code accurately.<|im_end|>\n";
        const std::string text=prefix+"<|im_start|>user\nRename the variable `total` to `paid_total` "
            "in this Python function and reply with the whole function only:\n```python\n"+code
            +"```<|im_end|>\n<|im_start|>assistant\n";
        for(const std::string type:{"ngram_simple", "ngram_map_k", "ngram_map_k4v", "ngram_mod", "ngram_cache"})
        {
            SCOPED_TRACE(type);
            m_engine.reset();
            m_cache.setCap(0);
            m_cache.setCap(512*1024*1024);
            load("NOTHINK_MODEL_PATH", type, 4, true);
            if(!m_engine)
                return;
            const size_t hits=m_cache.snapshot().hits;
            m_engine->m_checkpointing=false;
            const llama_vocab *vocab=llama_model_get_vocab(m_model.get());
            auto tokenize=[&](const std::string &input)
            {
                std::vector<int32_t> result(input.size()+8);
                const int count=llama_tokenize(vocab, input.data(), input.size(),
                    result.data(), result.size(), true, true);
                EXPECT_GT(count, 0);
                result.resize(std::max(0, count));
                return result;
            };
            const auto tokens=tokenize(text), prefixTokens=tokenize(prefix);
            ASSERT_TRUE(std::equal(prefixTokens.begin(), prefixTokens.end(), tokens.begin()));
            SlotJob warm;
            warm.promptTokens=&tokens;
            warm.cachePrompt=true;
            warm.promptCheckpoints.endpoints={{0, prefixTokens.size(), true, false}};
            ASSERT_EQ(m_engine->run(warm), ErrorCode::Success);
            exclusive([&]() { m_engine->discardSession(m_engine->m_slots[0]); });
            auto replacement=tokens;
            replacement.front()++;
            ASSERT_EQ(runPrompt(replacement, false), 0);
            auto generate=[&](bool reuse, std::vector<int32_t> &output)
            {
                auto sampling=sampler(tokens);
                SlotJob job;
                job.promptTokens=&tokens;
                job.cachePrompt=reuse;
                job.maxTokens=64;
                job.sampler=sampling.get();
                job.onToken=[&](int32_t token) { output.push_back(token); return false; };
                EXPECT_EQ(m_engine->run(job), ErrorCode::Success)<<job.errorDetail;
                EXPECT_EQ(job.cachedCells, reuse?static_cast<int>(prefixTokens.size()):0);
                EXPECT_GT(job.draftTokens, 0)<<"restored/reset ngram proposer must execute";
                EXPECT_GT(job.acceptedTokens, 0)<<"target must verify and accept proposals";
                RecordProperty(type+(reuse?"_warm_drafted":"_cold_drafted"), job.draftTokens);
                RecordProperty(type+(reuse?"_warm_accepted":"_cold_accepted"), job.acceptedTokens);
            };
            std::vector<int32_t> warmOutput, coldOutput;
            generate(true, warmOutput);
            if(HasFailure())
                return;
            ASSERT_FALSE(warmOutput.empty());
            EXPECT_EQ(m_cache.snapshot().hits, hits+1);
            exclusive([&]()
            {
                for(auto &slot:m_engine->m_slots)
                    m_engine->discardSession(slot);
            });
            generate(false, coldOutput);
            EXPECT_EQ(warmOutput, coldOutput)<<"single-request greedy output after proposer reinitialization";
            EXPECT_EQ(m_cache.snapshot().restoreFailures, 0u);
            if(HasFailure())
                return;
        }
    }

    void portableDiagnostics(const char *variable)
    {
        load(variable, "none", 4, true);
        if(!m_engine)
            return;
        m_engine->m_checkpointing=false;
        const auto tokens=prompt();
        SlotJob warm;
        warm.promptTokens=&tokens;
        warm.cachePrompt=true;
        warm.promptCheckpoints.endpoints={{0, 33, true, true}, {1, 65, false, true},
            {2, tokens.size(), false, true}};
        ASSERT_EQ(m_engine->run(warm), ErrorCode::Success);
        const auto saved=m_cache.snapshot();
        EXPECT_EQ(saved.saves, 2u);
        EXPECT_EQ(saved.portableSaves, 2u);
        EXPECT_EQ(saved.saveAttempts, 2u);
        EXPECT_EQ(saved.boundaryStops, 2u)<<"terminal hint creates no boundary stop";
        EXPECT_GT(saved.saveMs, 0);
        EXPECT_GE(saved.boundaryMs, saved.saveMs)<<"endpoint handling includes serialization";
        size_t payload=0;
        exclusive([&]()
        {
            auto pin=m_cache.findBest(m_engine->m_sessionScope, nullptr, 0, tokens.data(), tokens.size(),
                [this](const SessionCache::Entry &entry, size_t cells)
                { return m_engine->sessionReuseLength(entry, cells); });
            ASSERT_TRUE(pin);
            ASSERT_EQ(pin.cells(), 65u);
            EXPECT_EQ(pin.entry()->sourceSlot, 0);
            payload=pin.entry()->layout().stateBytes;
            m_engine->discardSession(m_engine->m_slots[0]);
        });
        auto unrelated=tokens, follow=tokens;
        unrelated.front()++;
        follow[80]++;
        ASSERT_EQ(runPrompt(unrelated, false), 0);
        ASSERT_EQ(m_engine->kvRecord(0), unrelated);
        SlotJob incoming;
        incoming.promptTokens=&follow;
        incoming.cachePrompt=true;
        incoming.promptCheckpoints=warm.promptCheckpoints;
        ASSERT_EQ(m_engine->run(incoming), ErrorCode::Success);
        EXPECT_EQ(incoming.cachedCells, 65);
        EXPECT_EQ(incoming.promptCells, static_cast<int>(follow.size()));
        EXPECT_EQ(m_engine->kvRecord(1), follow);
        const auto restored=m_cache.snapshot();
        EXPECT_EQ(restored.hits, 1u);
        EXPECT_EQ(restored.restoreAttempts, 1u);
        EXPECT_GT(restored.restoreMs, 0);
        EXPECT_EQ(restored.restoredBytes, payload);
        EXPECT_EQ(restored.portableSaves, 2u)<<"cached endpoints neither split nor copy again";
        EXPECT_EQ(restored.boundaryStops, saved.boundaryStops);
        exclusive([&]()
        {
            auto &slot=m_engine->m_slots[1];
            ASSERT_TRUE(m_engine->saveSession(slot, m_cache, m_engine->m_sessionScope));
            const auto first=m_cache.snapshot();
            ASSERT_TRUE(m_engine->saveSession(slot, m_cache, m_engine->m_sessionScope));
            const auto duplicate=m_cache.snapshot();
            EXPECT_EQ(duplicate.saves, first.saves);
            EXPECT_EQ(duplicate.savedBytes, first.savedBytes);
            EXPECT_EQ(duplicate.saveAttempts, first.saveAttempts+1);
            EXPECT_GT(duplicate.saveMs, first.saveMs)<<"deduplication probe overhead is still measured";
            m_engine->discardSession(slot);
        });
        const auto beforeCancel=m_cache.snapshot();
        SlotJob cancelled;
        cancelled.promptTokens=&tokens;
        cancelled.cachePrompt=true;
        cancelled.shouldAbort=[&]()
        {
            // Destination sequence 1 is empty until the host restore succeeds.
            return llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), 1)>=0;
        };
        EXPECT_EQ(m_engine->run(cancelled), ErrorCode::Cancelled);
        exclusive([]() {}); // completion notification precedes assignment cleanup
        EXPECT_GT(m_cache.snapshot().restoreAttempts, beforeCancel.restoreAttempts);
        EXPECT_GT(m_cache.snapshot().restoreMs, beforeCancel.restoreMs);
        EXPECT_EQ(cancelled.cachedCells, 0)<<"cancelled before start never reports request reuse";
        EXPECT_EQ(m_cache.snapshot().hits, beforeCancel.hits);
        EXPECT_EQ(m_cache.snapshot().restoredBytes, beforeCancel.restoredBytes);
    }
};

class SlotCheckpointStatusTest : public SlotSessionStateTest {};
class SlotReuseStatusTest : public SlotSessionStateTest {};

TEST_F(SlotReuseStatusTest, ResidentStartsPreserveHistoryAndPublishReadOnlyTimestamps)
{
    residentReuseHistory();
}

TEST_F(SlotReuseStatusTest, ZeroHostCapCountsDirectAndPreparedResidentCheckpointStarts)
{
    checkpointReuseHistory();
}

TEST_F(SlotReuseStatusTest, HostHitsExcludeEmbeddedAnchorsAndFailedRestoreRetries)
{
    hostReuseHistory();
}

TEST_F(SlotReuseStatusTest, RejectsTargetDraftAndPostRestoreValidationFailures)
{
    rejectedCheckpointReuse();
}

TEST_F(SlotReuseStatusTest, RetriesFailedHostCandidateWithoutCountingIt)
{
    hostRetryHistory();
}

TEST_F(SlotCheckpointStatusTest, DistinguishesUnavailableInapplicableAndDisabled)
{
    checkpointAvailability();
}

TEST_F(SlotCheckpointStatusTest, PublishesPayloadAcrossSaveReplacePruneTransferAndClear)
{
    checkpointPayloadLifecycle();
}

class SlotSessionSelectionTest : public SlotSessionStateTest {};
class SlotSessionPortableParallelTest : public SlotSessionStateTest {};
class SlotSessionBudgetFailureTest : public SlotSessionStateTest {};
class SlotSessionDiagnosticsTest : public SlotSessionStateTest {};
class SlotSessionPortableFallbackTest : public SlotSessionStateTest {};
class SlotSessionNgramTest : public SlotSessionStateTest {};

TEST_F(SlotSessionPortableFallbackTest, HybridSeparateDraftFallbackRestoresPortableTargetBoundary)
{
    portableUnsupportedSpeculation("draft");
}

TEST_F(SlotSessionPortableFallbackTest, HybridNgramFallbackRestoresPortableTargetBoundary)
{
    portableUnsupportedSpeculation("ngram_simple");
}

TEST_F(SlotSessionNgramTest, EveryNgramProposerExecutesAfterPortableRestoreAndMatchesCold)
{
    portableNgramProposals();
}

TEST_F(SlotSessionDiagnosticsTest, AttentionCountsCopiesBoundaryStopsDedupAndCancelledAdmission)
{
    portableDiagnostics("NOTHINK_MODEL_PATH");
}

TEST_F(SlotSessionDiagnosticsTest, HybridCountsCopiesBoundaryStopsDedupAndCancelledAdmission)
{
    portableDiagnostics("MTP_MODEL_PATH");
}

TEST_F(SlotSessionBudgetFailureTest, RepeatedCompatibleSessionAvoidsAnotherReservation)
{
    portableRepeatedSessionAdmission();
}

TEST_F(SlotSessionBudgetFailureTest, OversizeMtpSavePreservesExistingPortableEntry)
{
    portableOversizeScratchAdmission();
}

TEST_F(SlotSessionBudgetFailureTest, MtpScratchAndSessionPayloadCompeteWithPortableEntries)
{
    portableOversizeScratchAdmission(true);
}

TEST_F(SlotSessionBudgetFailureTest, CancellationDuringBoundarySaveAbandonsPublication)
{
    portableCancellationDuringSave();
}

TEST_F(SlotSessionBudgetFailureTest, PartialTargetDraftAndWorkspaceFailuresClearDestination)
{
    portableRestoreFailureCleanup();
}

TEST_F(SlotSessionBudgetFailureTest, WarmOptOutBypassesLookupAndBoundaryPublication)
{
    portableWarmOptOut();
}

TEST_F(SlotSessionSelectionTest, HybridChoosesLongestSavedBoundaryAfterOverwriteAndBeforeFinalToken)
{
    portableLongestHybridBoundary();
}

TEST_F(SlotSessionSelectionTest, LongerResidentContinuationBeatsPortableBoundary)
{
    portableResidentCompetition(true);
}

TEST_F(SlotSessionSelectionTest, PortableBoundaryBeatsUnreachableHybridResidentAndLaterSession)
{
    portableResidentCompetition(false);
}

TEST_F(SlotSessionPortableParallelTest, AttentionRestoresWhileSourceAndNeighborGenerate)
{
    portableBusySource("NOTHINK_MODEL_PATH", "none");
}

TEST_F(SlotSessionPortableParallelTest, HybridRestoresWhileSourceAndNeighborGenerate)
{
    portableBusySource("MTP_MODEL_PATH", "none");
}

TEST_F(SlotSessionPortableParallelTest, SeparateDraftRestoresWhileSourceAndNeighborGenerate)
{
    portableBusySource("NOTHINK_MODEL_PATH", "draft");
}

TEST_F(SlotSessionPortableParallelTest, MtpRestoresWhileSourceAndNeighborGenerate)
{
    portableBusySource("MTP_MODEL_PATH", "mtp");
}

TEST_F(SlotSessionPortableParallelTest, NgramRestoresWhileSourceAndNeighborGenerate)
{
    portableBusySource("NOTHINK_MODEL_PATH", "ngram_simple");
}

class SlotSessionBoundaryTest : public SlotSessionStateTest {};

TEST_F(SlotSessionBoundaryTest, AttentionCapturesCompleteStateWhileSourceIsActive)
{
    portableBoundaryCapture("NOTHINK_MODEL_PATH", "none");
}

TEST_F(SlotSessionBoundaryTest, HybridCapturesExactRecurrentBoundaryWithoutPartialCheckpoints)
{
    portableBoundaryCapture("MTP_MODEL_PATH", "none");
}

TEST_F(SlotSessionBoundaryTest, SeparateDraftCapturesSynchronizedCompleteBoundary)
{
    portableBoundaryCapture("NOTHINK_MODEL_PATH", "draft");
}

TEST_F(SlotSessionBoundaryTest, MtpCapturesSynchronizedDraftAndCarryOverBoundary)
{
    portableBoundaryCapture("MTP_MODEL_PATH", "mtp");
}

TEST_F(SlotSessionBoundaryTest, NgramCapturesCompleteTargetBoundary)
{
    portableBoundaryCapture("NOTHINK_MODEL_PATH", "ngram_simple");
}

TEST_F(SlotSessionBoundaryTest, OptOutDoesNotSplitOrPublishBoundaries)
{
    portableDisabledPolicy(false, true);
}

TEST_F(SlotSessionBoundaryTest, ZeroCapDoesNotSplitOrPublishBoundaries)
{
    portableDisabledPolicy(true, false);
}

TEST_F(SlotSessionBoundaryTest, ExistingCompatibleBoundarySkipsSplittingAndReserialization)
{
    portableDeduplication();
}

TEST_F(SlotSessionBoundaryTest, HybridCapturesEachAutomaticAndExplicitBoundary)
{
    portableMultipleBoundaries();
}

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

TEST_F(SlotSessionStateTest, NamedAffinityRejectsUnsynchronizedDraftAndMatchesCold)
{
    keyedValidity(true);
}

TEST_F(SlotSessionStateTest, NamedAffinityRejectsUnreachableRollbackWindowAndMatchesCold)
{
    keyedValidity(false);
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

TEST_F(SlotSessionStateTest, InvalidDraftCannotRankOrEnterHostCache)
{
    invalidDraftCannotBeCached();
}

TEST_F(SlotSessionStateTest, MtpRewindRequiresMatchingAnchorEvenWithUnrestrictedTarget)
{
    mtpBoundaryRequiresAnchor();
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

class SlotSessionParallelTest : public SlotSessionStateTest {};
class SlotSessionRollbackTest : public SlotSessionStateTest {};
class SlotSessionRecoveryTest : public SlotSessionStateTest {};
class SlotSessionPublicationTest : public SlotSessionStateTest {};
class SlotSessionAdapterTest : public SlotSessionStateTest {};
class SlotSessionPriorityTest : public SlotSessionStateTest {};

TEST_F(SlotSessionPriorityTest, PriorityAdmissionRestoresDisplacedSessions)
{
    queuedPriorityRestoresHostSession();
}

TEST_F(SlotSessionParallelTest, FiveConversationsRestoreAcrossSequencesWhileThreeNeighborsGenerate)
{
    fiveConversationsWithActiveNeighbors("NOTHINK_MODEL_PATH", "none");
}

TEST_F(SlotSessionParallelTest, SeparateDraftNeighborsSurviveAutomaticCrossSequenceRestore)
{
    fiveConversationsWithActiveNeighbors("NOTHINK_MODEL_PATH", "draft");
}

TEST_F(SlotSessionParallelTest, MtpNeighborsSurviveAutomaticCrossSequenceRestore)
{
    fiveConversationsWithActiveNeighbors("MTP_MODEL_PATH", "mtp");
}

TEST_F(SlotSessionRollbackTest, AutomaticHybridDivergenceMatchesColdFirstToken)
{
    automaticHybridDivergence("none");
}

TEST_F(SlotSessionRollbackTest, HybridUnsupportedSeparateDraftFallsBackToTargetOnlyHostRestore)
{
    automaticHybridDivergence("draft");
}

TEST_F(SlotSessionRollbackTest, AutomaticMtpHybridDivergenceMatchesColdFirstToken)
{
    automaticHybridDivergence("mtp");
}

TEST_F(SlotSessionRollbackTest, HybridUnsupportedNgramFallsBackToTargetOnlyHostRestore)
{
    automaticHybridDivergence("ngram_simple");
}

TEST_F(SlotSessionRollbackTest, HybridFinalSnapshotWithoutReachableAnchorFallsBackCold)
{
    automaticHybridDivergence("none", false);
}

TEST_F(SlotSessionRecoveryTest, AutomaticTargetDraftAndAnchorFailuresRecoverColdWithoutFalseHits)
{
    automaticFailureRecovery();
}

TEST_F(SlotSessionPublicationTest, OnlyCompletedDecodedTextIsPublishedAndAdmitted)
{
    completedPublication();
}

TEST_F(SlotSessionAdapterTest, AutomaticHostReuseRequiresMatchingAdapterIdentityAndScale)
{
    adapterCompatibility();
}

TEST_F(SlotSessionRollbackTest, SlidingWindowDivergenceRestoresAnEarlierWindowAndMatchesCold)
{
    slidingWindowDivergence();
}

TEST_F(SlotSessionRollbackTest, ShortIntactSlidingWindowRestoresWithoutCheckpoints)
{
    shortSlidingWindow(false);
}

TEST_F(SlotSessionRollbackTest, ShortIntactSlidingWindowPrefersFullSnapshotOverEarlierCheckpoint)
{
    shortSlidingWindow(true);
}

} // namespace arbiterAI
