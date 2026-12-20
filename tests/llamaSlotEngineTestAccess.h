#ifndef _ARBITERAI_LLAMA_SLOT_ENGINE_TEST_ACCESS_H_
#define _ARBITERAI_LLAMA_SLOT_ENGINE_TEST_ACCESS_H_

#include "arbiterAI/slotEngine.h"
#include "arbiterAI/llamaSpeculative.h"
#include <algorithm>

namespace arbiterAI
{

struct SlotEngineTestAccess {
    using Progress=SlotEngine::KvProgress;
    using BackendCall=SlotEngine::BackendCall;

    // A published scalar fixture, with no worker, backend or inference.
    static std::shared_ptr<SlotEngine> telemetryEngine(std::timed_mutex &gpuLock)
    {
        return std::shared_ptr<SlotEngine>(new SlotEngine(1, gpuLock, nullptr));
    }

    static void publishedStatus(SlotEngine &engine, const std::vector<SlotStatus> &status)
    {
        std::lock_guard<std::mutex> lock(engine.m_recordMutex);
        engine.m_status=status;
    }

    static void inject(SlotEngine &engine, std::function<int32_t(BackendCall)> failure)
    {
        engine.m_backendFailureForTest=std::move(failure);
    }

    static LlamaSpeculative &speculative(SlotEngine &engine) { return *engine.m_speculative; }
    static llama_context *draftContext(SlotEngine &engine) { return engine.m_speculative->m_draftCtx; }

    static void failDraftRemoval(SlotEngine &engine, std::function<bool(int, int, int)> failure)
    {
        engine.m_speculative->m_removeFailureForTest=std::move(failure);
    }

    static int outputIndex(const SlotEngine &engine) { return engine.m_slots[0].outputIndex; }
    static int prefillYield(const SlotEngine &engine) { return engine.m_prefillYield; }
    static double yieldDebt(const SlotEngine &engine) { return engine.m_yieldedMs; }
    static bool hasSpeculation(const SlotEngine &engine) { return engine.m_speculative!=nullptr; }

    struct PrefillStep {
        int remaining;
        int attempted;
        int generators;
    };

    // Called only by callbacks on the engine thread, before target decode.
    static std::vector<PrefillStep> prefillSteps(const SlotEngine &engine)
    {
        std::vector<PrefillStep> result;
        for(const SlotEngine::Slot &slot:engine.m_slots)
        {
            if(slot.state!=SlotEngine::SlotState::Prefill)
                continue;
            int generators=0;
            for(const SlotEngine::Slot &other:engine.m_slots)
                generators+=other.state==SlotEngine::SlotState::Generating&&other.hasPending
                    &&other.job->lora==slot.job->lora?1:0;
            result.push_back({slot.job->promptCells-slot.confirmed.promptCells,
                slot.confirmed.attemptedPromptCells, generators});
        }
        return result;
    }

    // Called by backend callbacks on the engine thread.
    static PromptCheckpointPlan activeCheckpoints(const SlotEngine &engine)
    {
        return engine.m_slots[0].job?engine.m_slots[0].job->promptCheckpoints:PromptCheckpointPlan{};
    }
    static void checkpointStep(SlotEngine &engine, int cells) { engine.m_checkpointConfig.minStep=cells; }
    static bool exclusive(SlotEngine &engine, const std::function<void()> &task) { return engine.runExclusive(task); }
    static bool forgetResidents(SlotEngine &engine)
    {
        return engine.runExclusive([&]()
        {
            for(auto &slot:engine.m_slots)
                engine.discardSession(slot);
        });
    }

    static SessionCache::Affinity affinity(const SlotEngine &engine, int slot=0)
    {
        std::lock_guard<std::mutex> lock(engine.m_recordMutex);
        return engine.m_slots[slot].affinity;
    }

    static int affinityProtectionSeconds(const SlotEngine &engine) { return engine.m_affinityProtectionSeconds; }
    static int preferredResident(SlotEngine &engine, const SlotJob &job)
    {
        int id=-1;
        engine.runExclusive([&]()
        {
            const auto *slot=engine.preferredResident(job);
            if(slot)
                id=slot->id;
        });
        return id;
    }

    static bool residentProtected(SlotEngine &engine, int id)
    {
        bool protectedEntry=false;
        engine.runExclusive([&]()
        {
            protectedEntry=engine.residentProtected(engine.m_slots[id], engine.m_affinityNow());
        });
        return protectedEntry;
    }

    static bool saveResident(SlotEngine &engine, int id)
    {
        bool saved=false;
        engine.runExclusive([&]()
        {
            saved=engine.saveSession(engine.m_slots[id], *engine.m_sessionCache, engine.m_sessionScope);
        });
        return saved;
    }

    static uint64_t newestSharedOrder(SlotEngine &engine, std::string_view key)
    {
        return engine.m_sessionCache->newestAffinityOrder(engine.m_sessionScope, key);
    }

    static SessionCache::Pin pinBest(SlotEngine &engine, const std::vector<int32_t> &prompt)
    {
        SessionCache::Pin pin;
        engine.runExclusive([&]()
        {
            pin=engine.m_sessionCache->findBest(engine.m_sessionScope, nullptr, 0,
                prompt.data(), prompt.size(), [&](const SessionCache::Entry &entry, size_t cells)
                { return engine.sessionReuseLength(entry, cells); });
        });
        return pin;
    }

    static void discardResident(SlotEngine &engine, int id)
    {
        engine.runExclusive([&]() { engine.discardSession(engine.m_slots[id]); });
    }

    static bool refuseSharedTarget(SlotEngine &engine, const std::vector<int32_t> &prompt)
    {
        bool found=false;
        engine.runExclusive([&]()
        {
            auto pin=engine.m_sessionCache->findBest(engine.m_sessionScope, nullptr, 0,
                prompt.data(), prompt.size(), [&](const SessionCache::Entry &entry, size_t cells)
                { return engine.sessionReuseLength(entry, cells); });
            if(pin)
            {
                // Refuse before passing any malformed envelope to llama.cpp.
                const_cast<SessionCache::Entry *>(pin.entry())->target.size=0;
                found=true;
            }
        });
        return found;
    }

    static int restoreBest(SlotEngine &engine, int id, const std::vector<int32_t> &prompt)
    {
        int kept=0;
        engine.runExclusive([&]()
        {
            auto pin=engine.m_sessionCache->findBest(engine.m_sessionScope, nullptr, 0,
                prompt.data(), prompt.size(), [&](const SessionCache::Entry &entry, size_t cells)
                { return engine.sessionReuseLength(entry, cells); });
            if(!pin)
                return;
            kept=engine.restoreSession(engine.m_slots[id], *pin.entry(), pin.cells(), *engine.m_sessionCache);
            if(kept>0)
                pin.restored();
            else
                pin.failed();
        });
        return kept;
    }

    static int selectedSlot(SlotEngine &engine, const SlotJob &job)
    {
        int selected=-1;
        engine.runExclusive([&]() { selected=engine.chooseSlot(job).id; });
        return selected;
    }

    static void withBusySlot(SlotEngine &engine, int id, const std::function<void()> &check)
    {
        engine.runExclusive([&]()
        {
            engine.m_slots[id].state=SlotEngine::SlotState::Generating;
            check();
            engine.m_slots[id].state=SlotEngine::SlotState::Idle;
        });
    }

    // Called inside exclusive(), without nesting another engine-thread task.
    static int selectedSlotNow(SlotEngine &engine, const SlotJob &job)
    {
        return engine.chooseSlot(job).id;
    }

    static void affinityClock(SlotEngine &engine, std::function<std::chrono::steady_clock::time_point()> clock)
    {
        engine.runExclusive([&]()
        {
            engine.m_affinityNow=std::move(clock);
            if(engine.m_sessionCache)
                engine.m_sessionCache->setProtection(engine.m_sessionScope,
                    engine.m_affinityProtectionSeconds, engine.m_affinityNow);
        });
    }

    // A completion/exclusive callback precedes the final publication in its
    // engine turn. With no queued work, joining that turn makes polling stable.
    static bool settle(SlotEngine &engine)
    {
        std::unique_lock<std::timed_mutex> lock(engine.m_gpuLock, std::defer_lock);
        return lock.try_lock_for(std::chrono::seconds(30));
    }

    static bool queued(SlotEngine &engine, uint64_t jobId)
    {
        std::lock_guard<std::mutex> lock(engine.m_mutex);
        return std::any_of(engine.m_queue.begin(), engine.m_queue.end(),
            [jobId](const std::shared_ptr<SlotJob> &job) { return job->jobId==jobId; });
    }

    static void addCheckpoint(SlotEngine &engine, int cells)
    {
        std::lock_guard<std::mutex> lock(engine.m_recordMutex);
        SlotEngine::Checkpoint checkpoint;
        checkpoint.cells=cells;
        engine.m_slots[0].checkpoints.push_back(std::move(checkpoint));
    }

    struct Snapshot {
        int prompt;
        int attempted;
        int generated;
        int position;
        bool pending;
        bool valid;
    };

    // Called only by callbacks on the engine thread.
    static Snapshot progress(const SlotEngine &engine, int id=0)
    {
        const SlotEngine::Slot &slot=engine.m_slots[id];
        return {slot.confirmed.promptCells, slot.confirmed.attemptedPromptCells,
            static_cast<int>(slot.generatedInKv.size()), slot.nPast, slot.hasPending, slot.confirmed.valid};
    }

    static int recordPromptCells(const SlotEngine &engine)
    {
        std::lock_guard<std::mutex> lock(engine.m_recordMutex);
        return engine.m_slots[0].recordPromptCells;
    }
};

} // namespace arbiterAI

#endif
