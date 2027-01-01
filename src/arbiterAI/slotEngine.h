#ifndef _ARBITERAI_SLOTENGINE_H_
#define _ARBITERAI_SLOTENGINE_H_

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/requestScheduling.h"
#include "arbiterAI/slotBatch.h"
#include "arbiterAI/sessionCache.h"
#include "arbiterAI/modelScheduling.h"
#include "arbiterAI/cacheObservation.h"
#include "arbiterAI/inferenceProgress.h"
#include "arbiterAI/promptCheckpoint.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct llama_model;
struct llama_context;
struct llama_batch_ext;
struct llama_adapter_lora;

namespace arbiterAI
{

class LlamaSampler;
class LlamaSpeculative;
class MultimodalPrompt;
namespace detail
{
class ReuseSelection;
}

/// Serialized resident rollback payloads, excluding live KV and host snapshots.
struct SlotCheckpointStatus {
    /// Applicable to memory with limited rollback, independently of the count limit.
    bool applicable=false;
    bool enabled=false;
    /// Configured count limit for this slot, not a shared byte capacity.
    int maxPerSlot=0;
    size_t count=0;
    /// Target + draft context + drafter vector sizes; not allocator usage.
    size_t payloadBytes=0;
};

/// Successful events during one engine incarnation, not uses of saved objects.
struct SlotReuseEventStatus {
    uint64_t count=0;
    /// Monotonic timestamp; readers calculate age without republishing idle slots.
    /// Absent with count zero means never used, not an unknown timestamp.
    std::optional<std::chrono::steady_clock::time_point> lastSuccess;
};

struct SlotReuseStatus {
    /// Validated resident prefix starts, including resident checkpoint restores.
    SlotReuseEventStatus resident;
    /// Confirmed host restores, at the shared host-cache hit boundary.
    SlotReuseEventStatus hostSession;
    /// Subset of resident events that restored a resident rollback checkpoint.
    /// Host snapshots' embedded rollback anchors do not count here.
    SlotReuseEventStatus checkpoint;
};

/// One slot of a loaded model, as GET /api/models/loaded shows it.
struct SlotStatus {
    int id=0;
    /// "idle", "prefill" or "generating"
    std::string state;
    /// The scheduler's job on the slot; 0 when idle, or for a library request.
    uint64_t jobId=0;
    /// The KV cells the slot holds; an idle slot keeps its last request's for cache_prompt.
    int tokens=0;
    /// Absent when telemetry was not published; present even if disabled or empty.
    std::optional<SlotCheckpointStatus> checkpoints;
    /// Absent means unavailable telemetry; present zeros mean never used.
    std::optional<SlotReuseStatus> reuse;
};

/// The LoRA adapters a decode applies, at their scales; empty: none.
struct LoraSet {
    std::vector<llama_adapter_lora *> adapters;
    std::vector<float> scales;

    /// A selected job must match its copied batch set, even with NaN scales,
    /// so it remains eligible to advance or finish.
    bool operator==(const LoraSet &other) const
    {
        if(adapters!=other.adapters||scales.size()!=other.scales.size())
            return false;
        for(size_t i=0; i<scales.size(); ++i)
        {
            if(!(scales[i]==other.scales[i]||(std::isnan(scales[i])&&std::isnan(other.scales[i]))))
                return false;
        }
        return true;
    }
    bool operator!=(const LoraSet &other) const { return !(*this==other); }
};

/// Which of the prompts in prefill, by the tokens each has left
/// (\p remaining), take turns with a request that has far less to do: one
/// that is \p generating, or a prompt at most a quarter as long.  Only
/// prompts of LongPromptTokens or more do.
std::vector<bool> yieldingPrompts(const std::vector<int> &remaining, bool generating);
constexpr int LongPromptTokens=2048;
/// How many tokens of the yielding prompts one step decodes, all together.
constexpr int YieldingPieceTokens=512;

/// Context checkpoints (llama-server's --ctx-checkpoints) of a model whose
/// memory cannot drop the end of a sequence (a hybrid or recurrent one).
struct CheckpointConfig {
    /// The most a slot keeps; 0: none.
    int maxPerSlot=32;
    /// The fewest prompt tokens between two checkpoints in the middle of a prompt.
    int minStep=8192;
    /// The context keeps the whole SWA cache (swa_full): its SWA layers roll back.
    bool swaFull=false;
};

/// One generation on a slot of a SlotEngine: what the caller gives it, and
/// what it reports back once SlotEngine::run returns.
struct SlotJob {
    /// Attached before submit, shared with the scheduler; absent for library work.
    std::shared_ptr<InferenceProgress> progress;
    /// Shared with the scheduler before handoff; created at submit for library work.
    std::shared_ptr<SchedulingRequest> scheduling;
    /// The scheduler's job id, shown in the slot's status; 0 for none.
    uint64_t jobId=0;
    /// Lower ranks go first; absence in CompletionRequest is effective priority 0.
    int32_t priority=0;
    /// The prompt's tokens; with \p multimodal it is prefilled from its chunks instead.
    const std::vector<int32_t> *promptTokens=nullptr;
    PromptCheckpointPlan promptCheckpoints;
    const MultimodalPrompt *multimodal=nullptr;
    /// Keep the KV prefix the slot's record shares with the prompt (cache_prompt).
    bool cachePrompt=false;
    /// Caller-supplied conversation name; absent or empty disables affinity.
    std::optional<std::string> promptCacheKey;
    /// The adapters every decode of the job applies.
    LoraSet lora;
    int maxTokens=0;
    /// Samples the slot's tokens; the caller has accepted the prompt into it.
    LlamaSampler *sampler=nullptr;
    /// Each sampled token, before it is decoded; true ends the generation
    /// (the token is not decoded).
    std::function<bool(int32_t token)> onToken;
    /// Polled before each decode of the slot, and while the job waits for
    /// one; true cancels the job.
    std::function<bool()> shouldAbort;
    /// Called on the engine's thread when the job gets its slot.
    std::function<void()> onStart;
    /// Called once when the job ends, with its result: on the engine's thread,
    /// or on stop()'s.  It must not wait for the engine or take the model
    /// runtime's locks (an unload stops the engine under them).
    std::function<void(ErrorCode)> onFinish;

    /// KV cells of the prompt (an image takes several).
    int promptCells=0;
    /// Of those, the cells cache_prompt actually reused from resident or host state.
    int cachedCells=0;
    /// onToken ended the generation; false: it reached maxTokens.
    bool stopped=false;
    double promptTimeMs=0.0;
    double generationTimeMs=0.0;
    /// Speculative decoding: the most tokens a draft of the job holds (-1: the
    /// load-time n_max), and the fewest a draft must hold to be checked.
    int draftMax=-1;
    int draftMin=0;

    /// Speculative decoding: the tokens drafted, and those of them the model kept.
    int draftTokens=0;
    int acceptedTokens=0;
    /// Why the job failed; empty on success.
    std::string errorDetail;
};

/// The inference engine of one loaded model: it owns the model's
/// llama_context and serves its slots, one sequence (seq_id) of the context
/// each, on a thread of its own.  Jobs wait in its queue for a free slot.
/// The thread holds the GPU lock for each step, so the engines of different
/// models take turns on the GPU while one model's jobs share its steps.  A
/// step gathers the prefill chunks and one token of every generating
/// slot into one llama_batch_ext within n_batch, decodes it, and samples each
/// slot from its own output.  A batch holds only slots with the same LoRA
/// set: mixed-priority text requests choose a priority/fairness anchor;
/// otherwise a step takes the set of the slot that waited longest for a decode.
/// An image chunk is evaluated alone, into its slot's sequence.  Each slot
/// keeps the record of the tokens its KV cells hold, and the LoRA set they
/// were decoded with, for cache_prompt.  With speculative decoding a generating
/// slot decodes its pending token with a draft of the next ones, and keeps
/// the draft tokens the model would have sampled itself.  A model whose
/// memory cannot drop the end of a sequence keeps context checkpoints of
/// each slot's prompt, so a cache_prompt request that shares only part of
/// the slot's cells resumes from one instead of decoding its whole prompt.
class SlotEngine {
public:
    /// Takes ownership of \p ctx, which serves llama_n_seq_max(ctx) slots, and
    /// of \p speculative (null: no speculative decoding), built on \p ctx;
    /// \p gpuLock is held for each step (ModelRuntime's inference mutex);
    /// \p prefillYield is the percentage of the time the other requests get
    /// while a long prompt yields to them (yieldingPrompts); 0: it never does.
    /// Optional shared host allowance; null or a zero cap disables admission
    /// and host reuse. Entries belong to this engine's unique generation.
    SlotEngine(llama_model *model, llama_context *ctx, std::timed_mutex &gpuLock,
        std::unique_ptr<LlamaSpeculative> speculative=nullptr, const CheckpointConfig &checkpoints=CheckpointConfig(),
        int prefillYield=0, std::shared_ptr<SessionCache> sessionCache=nullptr,
        int affinityProtectionSeconds=300, std::shared_ptr<ModelDemand> demand=nullptr);
    ~SlotEngine();

    SlotEngine(const SlotEngine &)=delete;
    SlotEngine &operator=(const SlotEngine &)=delete;

    llama_model *model() const { return m_model; }
    llama_context *context() const { return m_ctx; }
    int slotCount() const { return static_cast<int>(m_slots.size()); }

    /// Queues \p job for a slot and returns: Success, or InvalidRequest (an
    /// empty prompt) and ModelNotLoaded (the engine stopped) with the job's
    /// errorDetail, and then its onFinish is not called.  Otherwise onFinish
    /// is called exactly once: Success, Cancelled, ModelNotLoaded (stop()) or
    /// GenerationError.
    ErrorCode submit(std::shared_ptr<SlotJob> job);

    /// Submits \p job and waits for it to end. While it waits for a slot,
    /// \p waitCallback is called
    /// every 500 ms; a job that has no slot after \p startTimeout (0: no
    /// limit) leaves the queue with ServerOverloaded.
    /// Preserves caller callbacks and waits for all engine job references to
    /// retire, including callback frames, before borrowed inputs may be freed.
    ErrorCode run(SlotJob &job, const std::function<void()> &waitCallback=nullptr,
        std::chrono::milliseconds startTimeout=std::chrono::milliseconds(0));

    /// Ends every job (ModelNotLoaded, the running ones after their current
    /// step), stops the thread and frees the context; the engine takes no
    /// jobs after it.
    void stop();

    /// A copy of the confirmed cells the idle slot keeps for cache_prompt, including after
    /// cancellation or a safe error; an image's as MultimodalPrompt records it. Empty while
    /// the slot is running, after stop(), or for a slot that does not exist.
    std::vector<int32_t> kvRecord(int slot) const;

    /// The embedding of \p tokens, decoded on sequence 0 after every slot's
    /// KV cells are cleared, once no slot is busy. Execution callbacks run only
    /// during the exclusive work, with the same no-runtime-lock/no-wait contract
    /// as SlotJob callbacks. Returns after captured task dependencies retire.
    ErrorCode embed(const std::vector<int32_t> &tokens, std::vector<float> &embedding, std::string &errorDetail,
        const std::function<void()> &onStart=nullptr, const std::function<void()> &onFinish=nullptr);

    /// Each slot's state as of the engine's last step.
    std::vector<SlotStatus> slotStatus() const;
    SchedulingSnapshot schedulingSnapshot() const { return m_demand->snapshot(); }
    void invalidateSchedulingHistory() { m_demand->invalidate(); }

    /// Coherent, immutable engine-thread metadata. No live context access,
    /// reservation, record copying, counters or recency changes on the reader.
    std::shared_ptr<const detail::CacheObservation> cacheObservation() const;
    /// Metadata-only host candidate for this engine's generation and captured
    /// resume policy. Callers validate both observation versions before use.
    SessionCache::Observation observeSession(const detail::CacheObservation &observation,
        const std::vector<int32_t> &prompt, const std::vector<SessionCache::Adapter> &adapters,
        std::string_view preferredKey={}) const;
    bool sessionObservationCurrent(const SessionCache::Observation &observation, size_t adapterCount) const;

    /// Whether the engine keeps context checkpoints: its model's memory
    /// cannot drop the end of a sequence and the config asks for some.
    bool checkpointing() const { return m_checkpointing; }
    /// The record prefixes \p slot has checkpoints of, oldest first.
    std::vector<int> checkpointCells(int slot) const;

private:
    friend struct SlotEngineTestAccess;
    friend struct SchedulingTestAccess;
    // Backend-free constructor for deterministic lifecycle tests; starts no worker.
    SlotEngine(int capacity, std::timed_mutex &gpuLock, std::shared_ptr<ModelDemand> demand);

    enum class BackendCall { Target, Draft, Image, Embedding };
    // Tests can return an error, optionally after doing partial backend work.
    std::function<int32_t(BackendCall)> m_backendFailureForTest;
    // Runs on the worker under the GPU lock, before assignment changes any sequence.
    std::function<void(const SlotJob &)> m_beforeAssignForTest;

    // Record cells, not model positions: an image may advance these differently.
    struct KvProgress {
        int promptCells=0;
        int attemptedPromptCells=0;
        bool valid=true;

        void reset(int retained)
        {
            promptCells=retained;
            attemptedPromptCells=0;
            valid=true;
        }

        void confirmPrompt()
        {
            if(valid)
                promptCells+=attemptedPromptCells;
            attemptedPromptCells=0;
        }

        void invalidate()
        {
            valid=false;
            attemptedPromptCells=0;
        }

        void rejectTarget(int32_t result, bool auxiliaryUnchanged)
        {
            // Only these pinned llama_process errors restore pre-call memory.
            attemptedPromptCells=0;
            if((result!=-1&&result!=1)||!auxiliaryUnchanged)
                invalidate();
        }
    };
    friend class SchedulingSlotEngineTestAccess;
    friend class SlotEngineProgressTestAccess;

    struct ServiceObservation {
        uint64_t jobId=0;
        int32_t priority=0;
        int cells=0;
        int promptCells=0;
        int prefillTokens=0;
        int decodeTokens=0;
        bool prefilling=false;
        bool anchor=false;
    };

    // Internal synchronization seam: called only after successful backend work.
    std::function<void(bool mixed, bool priorityTurn, const std::vector<ServiceObservation> &)> m_serviceObserver;
    friend class SlotSessionStateTest;
    friend class SessionCacheBenchmarkTest;

    enum class SlotState {
        Idle,
        Prefill,
        Generating
    };

    /// The state of a slot's sequence after its first \p cells record
    /// entries, where the memory cannot roll back to (LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY).
    struct Checkpoint {
        int cells=0;
        int posMin=0;                   // the positions the sequence's memory held
        int posMax=0;
        uint64_t jobSerial=0;           // the job that made it
        std::vector<uint8_t> context;
        std::vector<uint8_t> draftContext;
        std::vector<uint8_t> drafter;

        size_t bytes() const { return context.size()+draftContext.size()+drafter.size(); }
    };

    struct Slot {
        void clearWork();

        int id=0;
        SlotState state=SlotState::Idle;
        std::shared_ptr<SlotJob> job;
        std::vector<int32_t> record;        // the tokens the slot's KV cells hold; written under m_recordMutex
        detail::PublishedTokenRecord publishedRecord;
        std::vector<int32_t> promptRecord;  // the record the prompt leaves behind it
        int recordPromptCells=0;            // how much of record is the last prompt
        bool recordText=false;             // successful text only; images never enter the host cache
        SessionCache::Affinity affinity;    // generation-scoped publication, not a slot identity
        LoraSet recordLora;                 // the adapters record was decoded with
        KvProgress confirmed;              // completed prompt work; generatedInKv holds committed output

        // prefill: the next chunk (multimodal) and the next token in it
        size_t chunk=0;
        int chunkPos=0;
        int nPast=0;                        // position of the next cell

        int32_t pending=-1;                 // sampled, waiting to be decoded
        bool hasPending=false;
        bool yielding=false;                // its prompt takes turns with the other slots
        int outputIndex=-1;                 // batch index of the slot's logits in the last decode
        int generated=0;
        std::vector<int32_t> generatedInKv;
        uint64_t lastDecode=0;              // the step that last decoded the slot
        detail::ActiveService service;

        // speculative decoding, for a text prompt
        bool speculating=false;
        std::vector<int32_t> history;       // the tokens in the slot's cells: the prompt and generatedInKv
        std::vector<int32_t> draft;         // decoded with pending, not yet verified
        std::vector<int> draftIndices;      // batch indices of pending and of each draft token
        bool draftInSync=true;              // the draft context holds the slot's cells (a draft model's)
        bool draftAttempted=false;          // this step may have changed draft/auxiliary state before target decode

        // context checkpoints, oldest first; written under m_recordMutex
        std::vector<Checkpoint> checkpoints;
        std::vector<int> checkpointAt;      // the prompt positions this job's prefill saves one at, ascending
        std::vector<PromptCheckpoint> portableAt; // verified full-state boundaries, independent of rollback
        uint64_t jobSerial=0;
        SlotReuseStatus reuse;

        std::chrono::steady_clock::time_point startTime;
        std::chrono::steady_clock::time_point generationStart;
        std::chrono::steady_clock::time_point lastUsed; // when its last job started
    };

    /// The engine's thread: starts queued jobs on free slots, runs the
    /// exclusive tasks once every slot is idle, and steps while a slot is busy.
    void workerLoop();

    /// Removes \p job from the queue; false when it is not there (it started).
    bool withdraw(const SlotJob *job);

    /// Runs \p task on the engine's thread under the GPU lock, once no slot
    /// is busy, and waits through destruction of its captured task; false when
    /// the engine stopped. Caller protects the engine and all borrowed inputs.
    bool runExclusive(const std::function<void()> &task);

    /// How many cells of \p slot's record \p job keeps with cache_prompt
    /// (kvPrefixReuseLength, multimodalReuseLength with images); 0 without.
    int reuseLength(const Slot &slot, const SlotJob &job) const;
    enum class ReuseSource { Resident, ResidentCheckpoint, HostSession };
    void recordReuse(Slot &slot, ReuseSource source);

    /// Metadata eligibility first; keepResident performs and validates rollback.
    int residentReuseLength(const Slot &slot, const SlotJob &job, int sharedCells=-1) const;
    /// Classifies validated preparation; start records the admitted resident event.
    int keepResident(Slot &slot, const SlotJob &job, int cells, ReuseSource *source=nullptr);
    uint64_t newestResidentOrder(std::string_view key) const;
    void setAffinity(Slot &slot, SessionCache::Affinity affinity);
    Slot *preferredResident(const SlotJob &job);
    bool residentProtected(const Slot &slot, std::chrono::steady_clock::time_point now) const;
    bool eligibleDestination(const Slot &slot, const Slot &replacement,
        std::chrono::steady_clock::time_point now) const;
    Slot &replacementSlot(std::chrono::steady_clock::time_point now);
    detail::ReuseSelection reuseSelection(const SlotJob &job);
    bool assign(const std::shared_ptr<SlotJob> &job);

    /// Prefer a usable named resident, then continuation/empty/LRU among
    /// unprotected idle destinations. All-protected pressure reclaims idle LRU.
    Slot &chooseSlot(const SlotJob &job);

    /// Places \p job on \p slot: keeps the KV prefix cache_prompt allows and
    /// clears the rest of the slot's sequence.  A prompt larger than a slot's
    /// context ends the job (GenerationError) instead: false.
    bool start(Slot &slot, const std::shared_ptr<SlotJob> &job, int preparedCells=-1,
        ReuseSource source=ReuseSource::Resident);
    bool acquire(const std::shared_ptr<SlotJob> &job);
    std::string schedulingProfile(const SlotJob &job) const;

    /// Drops \p seq's cells from \p p0 to \p p1 (-1: the end), from the
    /// draft context too; false when the context cannot.
    bool removeCells(int seq, int p0, int p1);
    /// Drops every cell, from the draft context too.
    void clearCells();

    /// Whether \p slot's memory still holds what decoding at \p position
    /// needs: a recurrent state holds only its last position, a SWA cache
    /// only the window before it.
    bool rollbackReaches(int slot, int position) const;
    /// The prompt cells of \p slot's job decoded or reused so far; with
    /// images record cells, not positions.
    int promptCellsDone(const Slot &slot) const;
    /// Restores the newest of \p slot's checkpoints within the first
    /// \p cells of \p job's prompt and drops the cells after it; returns the
    /// cells it keeps, 0 when none could be restored.
    int restoreCheckpoint(Slot &slot, const SlotJob &job, int cells);
    /// Drops \p slot's checkpoints of more than \p cells.
    void dropCheckpoints(Slot &slot, int cells);
    /// The prompt cells the prefill of \p slot for \p job saves checkpoints
    /// at: n_ubatch + 4 and 4 before the prompt's end, and minStep apart
    /// before those; one in or right after an image moves before it.
    void planCheckpoints(Slot &slot, const SlotJob &job, int promptCells);
    /// Saves the state of \p slot's sequence as it is now, after its prompt's first confirmed cells.
    void saveCheckpoint(Slot &slot);

    /// Engine-thread-only host-state plumbing; callers hold the inference mutex.
    bool saveSession(Slot &slot, SessionCache &cache, const SessionCache::Scope &scope);
    bool saveSequence(Slot &slot, SessionCache &cache, const SessionCache::Scope &scope,
        const int32_t *tokens, size_t count, size_t promptCells, const LoraSet &lora,
        SessionCache::CaptureReason reason, bool includeAnchors);
    bool hasPortableCheckpoint(const Slot &slot, size_t cells) const;
    void planPortableCheckpoints(Slot &slot);
    void savePortableCheckpoint(Slot &slot, const PromptCheckpoint &endpoint);
    int sessionReuseLength(const SessionCache::Entry &entry, size_t verifiedCells) const;
    static int sessionReuseLength(const SessionCache::Entry &entry, size_t verifiedCells,
        int slotContext, bool limitedRollback, int swaReuse, bool requiresBoundaryState=false);
    /// Restores full state and an eligible rollback anchor, then publishes metadata.
    /// Failure clears only the idle destination, including all reuse bookkeeping.
    int restoreSession(Slot &slot, const SessionCache::Entry &entry, size_t cells, SessionCache &cache);
    void discardSession(Slot &slot);

    /// Splits \p lora's slots between the yielding prompts and the rest: a
    /// step decodes one or the other.  Sets each slot's yielding; returns the
    /// tokens each yielding prompt may add (0: it is the others' turn), -1 when none yields.
    int yieldShare(const LoraSet &lora);

    /// One decode of the active slots compatible with the selected anchor.
    void step();

    /// Sets \p lora on the context unless it is the one set.
    void applyLora(const LoraSet &lora);

    /// Evaluates the image chunks \p slot's prefill has reached; false when it failed.
    bool evalImages(Slot &slot, int nBatch);

    /// Adds \p slot's next prefill tokens, at most \p budget; returns how many.
    int addPrefill(Slot &slot, int budget);

    /// True when \p slot has no prompt left to decode.
    bool prefillDone(const Slot &slot) const;

    /// Samples \p slot from the logits at \p index of the last decode.
    void sample(Slot &slot, int index);

    /// Drafts the next tokens of every generating slot of the step's LoRA set
    /// that speculates, each within its share of \p budget batch entries.
    void draftSlots(int budget);

    /// Verifies the draft \p slot decoded with its pending token: keeps the
    /// draft tokens the model samples too, drops the rest from its cells.
    void verifyDraft(Slot &slot);

    /// The prompt is decoded: start generating, or end at maxTokens 0.
    void beginGeneration(Slot &slot);

    void finish(Slot &slot, ErrorCode result);

    /// Invalidates every record and checkpoint before context teardown or overwrite.
    void invalidateRecords();

    /// embed's work, on the engine's thread under the GPU lock.
    ErrorCode embedNow(const std::vector<int32_t> &tokens, std::vector<float> &embedding, std::string &errorDetail);

    /// Ends a job that never got a slot.
    static void finishQueued(const std::shared_ptr<SlotJob> &job, ErrorCode result);

    bool busy() const;

    /// Publishes the slots' state for slotStatus().
    void publishStatus();

    llama_model *m_model;
    llama_context *m_ctx;
    std::unique_ptr<LlamaSpeculative> m_speculative;
    llama_batch_ext *m_batch;
    int m_slotContext; // the cells one slot may hold: one request's context
    int m_prefillYield;
    int m_affinityProtectionSeconds;
    std::function<std::chrono::steady_clock::time_point()> m_reuseNow=[]()
    {
        return std::chrono::steady_clock::now();
    };
    std::function<std::chrono::steady_clock::time_point()> m_affinityNow=[]()
    {
        return std::chrono::steady_clock::now();
    };
    /// Phase boundaries only; independent of scheduling and cache-protection clocks.
    std::function<std::chrono::steady_clock::time_point()> m_phaseNow=[]()
    {
        return std::chrono::steady_clock::now();
    };
    double m_yieldedMs=0.0;       // what the yielding prompts still owe the other requests
    CheckpointConfig m_checkpointConfig;
    bool m_limitedRollback=false; // the memory cannot drop the end of a sequence (recurrent, hybrid or SWA)
    bool m_checkpointing=false;
    int m_swaReuse=0;             // the SWA window a reuse needs; 0 with a recurrent state
    uint64_t m_jobSerial=0;
    LoraSet m_lora;    // the set on the context
    uint64_t m_steps=0;
    detail::ActiveRequestCycle m_activeCycle;
    std::shared_ptr<SessionCache> m_sessionCache;
    SessionCache::Scope m_sessionScope;
    std::timed_mutex &m_gpuLock;
    std::vector<Slot> m_slots; // the engine's thread's alone
    std::shared_ptr<EngineDemand> m_demand;

    std::mutex m_mutex; // guards the queue, the tasks and m_stopping
    mutable std::mutex m_recordMutex; // guards the slots' records and m_status against their readers
    std::vector<SlotStatus> m_status;
    // Writer: GPU -> record -> publication; stop: queue -> publication.
    // Runtime readers: runtime -> publication, release publication before host
    // cache inspection. Publication/cache callbacks never take runtime locks.
    detail::CacheObservationPublisher m_cacheObservations;
    std::condition_variable m_cv;
    std::deque<std::shared_ptr<SlotJob>> m_queue;
    std::deque<std::function<void()>> m_tasks;
    std::atomic<bool> m_stopping{false}; // set under m_mutex
    std::thread m_thread;
};

} // namespace arbiterAI

#endif//_ARBITERAI_SLOTENGINE_H_
