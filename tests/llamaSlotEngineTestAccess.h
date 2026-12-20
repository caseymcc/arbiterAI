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
    static void checkpointStep(SlotEngine &engine, int cells) { engine.m_checkpointConfig.minStep=cells; }
    static bool exclusive(SlotEngine &engine, const std::function<void()> &task) { return engine.runExclusive(task); }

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
    static Snapshot progress(const SlotEngine &engine)
    {
        const SlotEngine::Slot &slot=engine.m_slots[0];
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
