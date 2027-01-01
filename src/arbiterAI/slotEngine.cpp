#include "arbiterAI/slotEngine.h"
#include "arbiterAI/cacheReusePolicy.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/llamaSpeculative.h"
#include "arbiterAI/providers/llama.h"
#include "arbiterAI/requestScheduling.h"

#include <llama.h>
#include <mtmd.h>
#include <mtmd-helper.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>

namespace arbiterAI
{

namespace
{

double msSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()-start).count();
}

/// The position after the first \p cells of \p job's prompt.
int promptPosition(const SlotJob &job, int cells)
{
    return job.multimodal&&job.multimodal->valid()?job.multimodal->position(cells):cells;
}

class CacheOperationTimer {
public:
    CacheOperationTimer(SessionCache *cache, SessionCache::Operation operation, size_t stops=0):
        m_cache(cache), m_operation(operation), m_stops(stops) {}
    ~CacheOperationTimer()
    {
        if(m_cache)
            m_cache->recordOperation(m_operation, msSince(m_start), m_stops);
    }
private:
    SessionCache *m_cache;
    SessionCache::Operation m_operation;
    size_t m_stops;
    std::chrono::steady_clock::time_point m_start=std::chrono::steady_clock::now();
};

const char *captureSource(SessionCache::CaptureReason reason)
{
    switch(reason)
    {
    case SessionCache::CaptureReason::InitialSystem: return "initial_system";
    case SessionCache::CaptureReason::MessageEnd: return "message_end";
    case SessionCache::CaptureReason::InitialSystemAndMessageEnd: return "initial_system+message_end";
    default: return "completed_session";
    }
}

} // namespace

std::vector<bool> yieldingPrompts(const std::vector<int> &remaining, bool generating)
{
    constexpr int farLess=4;
    std::vector<bool> yielding(remaining.size(), false);
    if(remaining.empty())
        return yielding;
    const int shortest=*std::min_element(remaining.begin(), remaining.end());
    for(size_t i=0; i<remaining.size(); ++i)
        yielding[i]=remaining[i]>=LongPromptTokens&&(generating||remaining[i]/farLess>=shortest);
    return yielding;
}

SlotEngine::SlotEngine(llama_model *model, llama_context *ctx, std::timed_mutex &gpuLock,
    std::unique_ptr<LlamaSpeculative> speculative, const CheckpointConfig &checkpoints, int prefillYield,
    std::shared_ptr<SessionCache> sessionCache, int affinityProtectionSeconds, std::shared_ptr<ModelDemand> demand):
    m_model(model),
    m_ctx(ctx),
    m_speculative(std::move(speculative)),
    m_batch(llama_batch_ext_init(ctx)),
    m_prefillYield(std::clamp(prefillYield, 0, 90)),
    m_affinityProtectionSeconds(std::max(0, affinityProtectionSeconds)),
    m_checkpointConfig(checkpoints),
    m_sessionCache(std::move(sessionCache)),
    m_sessionScope(SessionCache::newGeneration()),
    m_gpuLock(gpuLock)
{
    if(m_sessionCache)
        m_sessionCache->setProtection(m_sessionScope, m_affinityProtectionSeconds, m_affinityNow);
    const bool recurrent=llama_model_is_recurrent(model)||llama_model_is_hybrid(model);
    const int nSwa=checkpoints.swaFull?0:std::max(0, llama_model_n_swa(model));
    m_swaReuse=recurrent?0:nSwa;
    m_limitedRollback=recurrent||nSwa>0;
    m_checkpointing=m_limitedRollback&&checkpoints.maxPerSlot>0;
    m_checkpointConfig.minStep=std::max(1, checkpoints.minStep);
    m_slots.resize(std::max<uint32_t>(1, llama_n_seq_max(ctx)));
    m_demand=std::make_shared<EngineDemand>(std::move(demand), m_slots.size());
    m_slotContext=static_cast<int>(llama_n_ctx(ctx)/m_slots.size());
    for(size_t i=0; i<m_slots.size(); ++i)
        m_slots[i].id=static_cast<int>(i);
    publishStatus();
    m_thread=std::thread(&SlotEngine::workerLoop, this);
}

SlotEngine::SlotEngine(int capacity, std::timed_mutex &gpuLock, std::shared_ptr<ModelDemand> demand):
    m_model(nullptr), m_ctx(nullptr), m_batch(nullptr), m_slotContext(0), m_prefillYield(0),
    m_gpuLock(gpuLock), m_slots(capacity), m_demand(std::make_shared<EngineDemand>(std::move(demand), capacity))
{
}

SlotEngine::~SlotEngine()
{
    stop();
}

std::vector<int> SlotEngine::checkpointCells(int slot) const
{
    std::vector<int> cells;
    if(slot<0||slot>=slotCount())
        return cells;
    std::lock_guard<std::mutex> lock(m_recordMutex);
    for(const Checkpoint &checkpoint:m_slots[slot].checkpoints)
        cells.push_back(checkpoint.cells);
    return cells;
}

std::vector<int32_t> SlotEngine::kvRecord(int slot) const
{
    if(slot<0||slot>=slotCount())
        return {};
    std::lock_guard<std::mutex> lock(m_recordMutex);
    return m_slots[slot].record;
}

ErrorCode SlotEngine::submit(std::shared_ptr<SlotJob> job)
{
    const bool multimodal=job->multimodal&&job->multimodal->valid();
    if(multimodal?job->multimodal->kvRecord().empty():(!job->promptTokens||job->promptTokens->empty()))
    {
        job->errorDetail="the prompt is empty";
        if(job->scheduling)
            job->scheduling->finish();
        return ErrorCode::InvalidRequest;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_stopping)
        {
            job->errorDetail="the model was unloaded";
            if(job->scheduling)
                job->scheduling->finish();
            return ErrorCode::ModelNotLoaded;
        }
        const std::string profile=schedulingProfile(*job);
        if(!job->scheduling||job->scheduling->libraryFinished())
            job->scheduling=m_demand->accept(profile);
        else if(!job->scheduling->handOff(m_demand, profile))
        {
            job->scheduling->finish();
            return ErrorCode::Cancelled;
        }
        m_queue.push_back(std::move(job));
    }
    m_cv.notify_all();
    return ErrorCode::Success;
}

ErrorCode SlotEngine::run(SlotJob &job, const std::function<void()> &waitCallback, std::chrono::milliseconds startTimeout)
{
    struct Wait {
        std::mutex mutex;
        std::condition_variable cv;
        bool started=false;
        bool done=false;
        bool retired=false;
        ErrorCode result=ErrorCode::Success;
    };
    std::shared_ptr<Wait> wait=std::make_shared<Wait>();
    std::function<void()> onStart=std::move(job.onStart);
    std::function<void(ErrorCode)> onFinish=std::move(job.onFinish);
    job.onStart=[wait, onStart]()
    {
        if(onStart)
            onStart();
        std::lock_guard<std::mutex> lock(wait->mutex);
        wait->started=true;
    };
    job.onFinish=[wait, onFinish](ErrorCode code)
    {
        if(onFinish)
            onFinish(code);
        std::lock_guard<std::mutex> lock(wait->mutex);
        wait->result=code;
        wait->done=true;
        wait->cv.notify_all();
    };

    struct Detach {
        SlotJob &job;
        std::function<void()> &onStart;
        std::function<void(ErrorCode)> &onFinish;
        ~Detach()
        {
            job.onStart=std::move(onStart);
            job.onFinish=std::move(onFinish);
        }
    } detach{job, onStart, onFinish};

    // All engine-local aliases must retire, including finish/queue callback
    // frames, before the caller destroys a stack job or its borrowed inputs.
    ErrorCode submitted=submit(std::shared_ptr<SlotJob>(&job, [wait](SlotJob *)
    {
        std::lock_guard<std::mutex> lock(wait->mutex);
        wait->retired=true;
        wait->cv.notify_all();
    }));
    if(submitted!=ErrorCode::Success)
        return submitted;

    const std::chrono::steady_clock::time_point waitStart=std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lock(wait->mutex);
    while(!wait->done||!wait->retired)
    {
        if(wait->cv.wait_for(lock, std::chrono::milliseconds(500), [&]() { return wait->done&&wait->retired; }))
            break;
        if(wait->started||wait->done)
            continue;
        if(startTimeout.count()>0&&std::chrono::steady_clock::now()-waitStart>=startTimeout)
        {
            lock.unlock();
            bool withdrawn=withdraw(&job);
            lock.lock();
            if(withdrawn)
            {
                wait->cv.wait(lock, [&]() { return wait->retired; });
                job.errorDetail="no slot of the model came free in "+std::to_string(startTimeout.count()/1000)+" s";
                return ErrorCode::ServerOverloaded;
            }
            continue;
        }
        if(waitCallback)
        {
            lock.unlock();
            waitCallback();
            lock.lock();
        }
    }
    return wait->result;
}

bool SlotEngine::withdraw(const SlotJob *job)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::deque<std::shared_ptr<SlotJob>>::iterator it=std::find_if(m_queue.begin(), m_queue.end(),
        [job](const std::shared_ptr<SlotJob> &queued) { return queued.get()==job; });
    if(it==m_queue.end())
        return false;
    (*it)->scheduling->finish();
    m_queue.erase(it);
    return true;
}

void SlotEngine::stop()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_stopping&&!m_thread.joinable())
            return;
        m_stopping=true;
        m_demand->stop();
        m_cacheObservations.invalidate(true);
    }
    m_cv.notify_all();
    if(!m_thread.joinable()||m_thread.get_id()==std::this_thread::get_id())
        return;
    m_thread.join();
    if(m_sessionCache)
        m_sessionCache->invalidate(m_sessionScope);

    // the context goes now, while its model still exists: a request may
    // hold the engine after its model is freed
    llama_batch_ext_free(m_batch);
    m_batch=nullptr;
    m_speculative.reset();
    llama_free(m_ctx);
    m_ctx=nullptr;
}

bool SlotEngine::busy() const
{
    return std::any_of(m_slots.begin(), m_slots.end(),
        [](const Slot &slot) { return slot.state!=SlotState::Idle; });
}

bool SlotEngine::runExclusive(const std::function<void()> &task)
{
    struct Completion {
        std::mutex mutex;
        std::condition_variable cv;
        bool done=false;
    };
    struct Call {
        std::shared_ptr<Completion> completion;
        std::function<void()> task;
        ~Call()
        {
            // Destroy captured dependencies before waking their owner. The
            // engine's local task function can outlive its invocation.
            task=nullptr;
            std::lock_guard<std::mutex> lock(completion->mutex);
            completion->done=true;
            completion->cv.notify_all();
        }
    };
    std::shared_ptr<Completion> completion=std::make_shared<Completion>();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_stopping)
            return false;
        std::shared_ptr<Call> call=std::make_shared<Call>();
        call->completion=completion;
        call->task=task;
        m_demand->beginExclusive();
        m_tasks.push_back([this, call=std::move(call)]()
        {
            call->task();
            m_demand->endExclusive();
        });
    }
    m_cv.notify_all();

    std::unique_lock<std::mutex> lock(completion->mutex);
    completion->cv.wait(lock, [&]() { return completion->done; });
    return true;
}

void SlotEngine::finishQueued(const std::shared_ptr<SlotJob> &job, ErrorCode result)
{
    if(job->progress)
        job->progress->finish(0.0);
    if(job->scheduling)
        job->scheduling->finish();
    if(result==ErrorCode::ModelNotLoaded)
        job->errorDetail="the model was unloaded while the request waited for a slot";
    std::function<void(ErrorCode)> onFinish=std::move(job->onFinish);
    if(onFinish)
        onFinish(result);
}

void SlotEngine::workerLoop()
{
    detail::WaitingRequestCycle admissionCycle;
    for(;;)
    {
        std::vector<std::shared_ptr<SlotJob>> aborted;
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this]()
            {
                return m_stopping||busy()||!m_queue.empty()||!m_tasks.empty();
            });
            if(m_stopping)
                break;

            // a request that left while it waited gives its place up at once
            for(std::deque<std::shared_ptr<SlotJob>>::iterator it=m_queue.begin(); it!=m_queue.end();)
            {
                if((*it)->shouldAbort&&(*it)->shouldAbort())
                {
                    aborted.push_back(*it);
                    it=m_queue.erase(it);
                }
                else
                    ++it;
            }

            if(!m_tasks.empty())
            {
                // a task waits for the busy slots, and no job starts before it
                if(!busy())
                {
                    task=std::move(m_tasks.front());
                    m_tasks.pop_front();
                }
            }
        }

        for(const std::shared_ptr<SlotJob> &job:aborted)
            finishQueued(job, ErrorCode::Cancelled);

        // quiet mode: running slots pause between steps with their KV intact
        if(!ComputeGate::instance().waitOpen([this]() { return m_stopping.load(); }))
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if(task)
                m_tasks.push_front(std::move(task));
            continue;
        }

        std::unique_lock<std::timed_mutex> gpu(m_gpuLock, std::defer_lock);
        if(!gpu.try_lock())
        {
            m_demand->computeBlocked(true);
            gpu.lock();
            m_demand->computeBlocked(false);
        }
        if(task)
        {
            m_cacheObservations.invalidate();
            task();
            publishStatus();
            continue;
        }
        while(detail::serveWaitingRequest(m_queue, m_mutex, admissionCycle,
            [](const std::shared_ptr<SlotJob> &job) { return job->priority; },
            [this]()
            {
                return !m_stopping.load()&&m_tasks.empty()
                    &&std::any_of(m_slots.begin(), m_slots.end(),
                        [](const Slot &slot) { return slot.state==SlotState::Idle; });
            },
            [this](const std::shared_ptr<SlotJob> &job)
            {
                if(job->shouldAbort&&job->shouldAbort())
                {
                    finishQueued(job, ErrorCode::Cancelled);
                    return false;
                }
                m_cacheObservations.invalidate();
                if(!assign(job))
                {
                    publishStatus();
                    return false;
                }
                publishStatus();
                if(job->onStart)
                    job->onStart();
                return true;
            })) {}
        if(busy())
            step();
        publishStatus();
    }

    m_demand->stop();
    // No completion may expose records detached from the stopping context.
    invalidateRecords();
    // stopping: every job ends, those on a slot after the step they were in
    for(Slot &slot:m_slots)
    {
        if(slot.state==SlotState::Idle)
            continue;
        slot.job->errorDetail="the model was unloaded while the request ran";
        finish(slot, ErrorCode::ModelNotLoaded);
    }
    std::deque<std::shared_ptr<SlotJob>> queued;
    std::deque<std::function<void()>> tasks;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        queued.swap(m_queue);
        tasks.swap(m_tasks);
    }
    for(const std::shared_ptr<SlotJob> &job:queued)
        finishQueued(job, ErrorCode::ModelNotLoaded);
    // a task's waiter returns once it ran; with the engine stopped it does nothing
    for(std::function<void()> &pending:tasks)
        pending();
    publishStatus();
}

std::vector<SlotStatus> SlotEngine::slotStatus() const
{
    std::lock_guard<std::mutex> lock(m_recordMutex);
    return m_status;
}

void SlotEngine::publishStatus()
{
    detail::CacheObservation observation;
    observation.slotContext=m_slotContext;
    observation.affinityProtectionSeconds=m_affinityProtectionSeconds;
    observation.affinityNow=m_affinityNow;
    observation.resume={m_limitedRollback, m_swaReuse, m_checkpointing,
        m_speculative!=nullptr, m_speculative&&m_speculative->requiresBoundaryState()};
    observation.slots.reserve(m_slots.size());
    std::lock_guard<std::mutex> lock(m_recordMutex);
    m_status.resize(m_slots.size());
    for(size_t i=0; i<m_slots.size(); ++i)
    {
        const Slot &slot=m_slots[i];
        SlotStatus &status=m_status[i];
        status.id=slot.id;
        status.state=slot.state==SlotState::Prefill?"prefill":slot.state==SlotState::Generating?"generating":"idle";
        status.jobId=slot.job?slot.job->jobId:0;
        status.tokens=slot.state==SlotState::Idle?static_cast<int>(slot.record.size()):slot.nPast;
        SlotCheckpointStatus checkpoints;
        checkpoints.applicable=m_limitedRollback;
        checkpoints.enabled=m_checkpointing;
        checkpoints.maxPerSlot=m_checkpointConfig.maxPerSlot;
        checkpoints.count=slot.checkpoints.size();
        for(const Checkpoint &checkpoint:slot.checkpoints)
            checkpoints.payloadBytes+=checkpoint.bytes();
        status.checkpoints=checkpoints;
        status.reuse=slot.reuse;
        detail::CacheSlotObservation observed;
        observed.id=slot.id;
        observed.state=slot.state==SlotState::Prefill?detail::CacheSlotObservation::State::Prefill:
            slot.state==SlotState::Generating?detail::CacheSlotObservation::State::Generating:
            detail::CacheSlotObservation::State::Idle;
        observed.jobId=status.jobId;
        observed.tokens=status.tokens;
        observed.recordCells=slot.record.size();
        observed.affinity=slot.affinity;
        observed.lastUsed=slot.lastUsed;
        if(slot.state==SlotState::Idle&&!m_stopping)
        {
            observed.record=m_slots[i].publishedRecord.share(slot.record);
            observed.promptCells=slot.recordPromptCells;
            observed.text=slot.recordText;
            observed.draftInSync=slot.draftInSync;
            observed.draftValid=!m_speculative||m_speculative->valid(slot.id);
            observed.posMin=llama_memory_seq_pos_min(llama_get_memory(m_ctx), slot.id);
            observed.posMax=llama_memory_seq_pos_max(llama_get_memory(m_ctx), slot.id);
            for(size_t j=0; j<slot.recordLora.adapters.size(); ++j)
                observed.adapters.push_back({reinterpret_cast<uintptr_t>(slot.recordLora.adapters[j]),
                    slot.recordLora.scales[j]});
            for(const Checkpoint &checkpoint:slot.checkpoints)
                observed.checkpoints.push_back({checkpoint.cells, checkpoint.posMin, checkpoint.posMax});
        }
        observation.slots.push_back(std::move(observed));
    }
    m_cacheObservations.publish(std::move(observation));
}

std::shared_ptr<const detail::CacheObservation> SlotEngine::cacheObservation() const
{
    return m_cacheObservations.read();
}

SessionCache::Observation SlotEngine::observeSession(const detail::CacheObservation &observation,
    const std::vector<int32_t> &prompt, const std::vector<SessionCache::Adapter> &adapters,
    std::string_view preferredKey) const
{
    const std::shared_ptr<const detail::CacheObservation> current=m_cacheObservations.read();
    if(!current||current->incarnation!=observation.incarnation||current->version!=observation.version
        ||current->transitioning||current->stopped)
        return {};
    if(!m_sessionCache)
        return {0, 0, true, 0, 0};
    uint64_t residentOrder=0;
    std::vector<std::string_view> keys;
    for(const detail::CacheSlotObservation &slot:observation.slots)
    {
        keys.push_back(slot.affinity.key);
        if(slot.recordCells>0&&slot.affinity.key==preferredKey)
            residentOrder=std::max(residentOrder, slot.affinity.order);
    }
    return m_sessionCache->observe(m_sessionScope, adapters.data(), adapters.size(), prompt.data(), prompt.size(),
        [&observation](const SessionCache::Entry &entry, size_t cells)
        {
            return sessionReuseLength(entry, cells, observation.slotContext, observation.resume.limitedRollback,
                observation.resume.swaReuse, observation.resume.requiresBoundaryState);
        }, preferredKey, residentOrder, keys);
}

bool SlotEngine::sessionObservationCurrent(const SessionCache::Observation &observation, size_t adapterCount) const
{
    return !m_sessionCache||m_sessionCache->observationCurrent(m_sessionScope, observation, adapterCount);
}

int SlotEngine::reuseLength(const Slot &slot, const SlotJob &job) const
{
    // the cells hold what the record's adapters made of it
    if(!job.cachePrompt||slot.record.empty()||slot.recordLora!=job.lora)
        return 0;
    if(job.multimodal&&job.multimodal->valid())
        return multimodalReuseLength(slot.record, job.multimodal->kvRecord(), job.multimodal->imageSpans());
    return kvPrefixReuseLength(slot.record, *job.promptTokens);
}

int SlotEngine::residentReuseLength(const Slot &slot, const SlotJob &job, int cells) const
{
    if(cells<0)
        cells=reuseLength(slot, job);
    const bool multimodal=job.multimodal&&job.multimodal->valid();
    const detail::ResumePolicy policy{m_limitedRollback, m_swaReuse, m_checkpointing,
        m_speculative!=nullptr, m_speculative&&m_speculative->requiresBoundaryState()};
    const detail::ResumeState state{cells, slot.record.size(),
        m_limitedRollback&&cells>0?llama_memory_seq_pos_min(llama_get_memory(m_ctx), slot.id):0,
        slot.draftInSync, !m_speculative||multimodal||m_speculative->valid(slot.id), multimodal,
        promptPosition(job, std::max(cells, 0))};
    return detail::resumableCells(policy, state, slot.checkpoints.size(),
        [&slot](size_t i) -> const Checkpoint & { return slot.checkpoints[i]; });
}

void SlotEngine::recordReuse(Slot &slot, ReuseSource source)
{
    const auto now=m_reuseNow();
    auto record=[now](SlotReuseEventStatus &event)
    {
        ++event.count;
        event.lastSuccess=now;
    };
    if(source==ReuseSource::HostSession)
        record(slot.reuse.hostSession);
    else
    {
        record(slot.reuse.resident);
        if(source==ReuseSource::ResidentCheckpoint)
            record(slot.reuse.checkpoint);
    }
}

int SlotEngine::keepResident(Slot &slot, const SlotJob &job, int cells, ReuseSource *source)
{
    if(cells<=0)
        return 0;
    const bool multimodal=job.multimodal&&job.multimodal->valid();
    const bool rewindDrafter=m_speculative&&!multimodal&&m_speculative->requiresBoundaryState()
        &&cells<static_cast<int>(slot.record.size());
    bool kept=false;
    bool checkpoint=false;
    if(!rewindDrafter&&(!m_limitedRollback||rollbackReaches(slot.id, promptPosition(job, cells))))
        kept=removeCells(slot.id, promptPosition(job, cells), -1);
    else
    {
        cells=restoreCheckpoint(slot, job, cells);
        kept=cells>0;
        checkpoint=kept;
        if(kept)
            spdlog::info("[llama] cache_prompt: restored the context checkpoint at {} cells on slot {}", cells, slot.id);
    }
    if(!kept||(!multimodal
        &&(llama_memory_seq_pos_max(llama_get_memory(m_ctx), slot.id)!=cells-1
            ||(m_speculative&&!m_speculative->sessionSynchronized(slot.id)))))
    {
        discardSession(slot);
        return 0;
    }
    if(source)
        *source=checkpoint?ReuseSource::ResidentCheckpoint:ReuseSource::Resident;
    return cells;
}

uint64_t SlotEngine::newestResidentOrder(std::string_view key) const
{
    uint64_t order=0;
    if(!key.empty())
    {
        for(const Slot &slot:m_slots)
        {
            if(!slot.record.empty()&&slot.affinity.key==key)
                order=std::max(order, slot.affinity.order);
        }
    }
    return order;
}

void SlotEngine::setAffinity(Slot &slot, SessionCache::Affinity affinity)
{
    SessionCache::Affinity previous=std::move(slot.affinity);
    slot.affinity=std::move(affinity);
    if(!m_sessionCache)
        return;
    if(previous)
        m_sessionCache->residentChanged(m_sessionScope, previous.key, newestResidentOrder(previous.key));
    if(slot.affinity&&slot.affinity.key!=previous.key)
        m_sessionCache->residentChanged(m_sessionScope, slot.affinity.key, newestResidentOrder(slot.affinity.key));
}

SlotEngine::Slot *SlotEngine::preferredResident(const SlotJob &job)
{
    if(!job.cachePrompt||!job.promptCacheKey||job.promptCacheKey->empty())
        return nullptr;
    const size_t promptCells=job.multimodal&&job.multimodal->valid()
        ?job.multimodal->kvRecord().size():job.promptTokens->size();
    if(promptCells>static_cast<size_t>(m_slotContext))
        return nullptr;
    Slot *preferred=nullptr;
    for(Slot &slot:m_slots)
    {
        if(slot.record.empty()||slot.affinity.key!=*job.promptCacheKey||!slot.affinity)
            continue;
        if(!preferred||slot.affinity.preferredTo(preferred->affinity))
            preferred=&slot;
    }
    if(preferred&&m_sessionCache
        &&m_sessionCache->newestAffinityOrder(m_sessionScope, *job.promptCacheKey)>preferred->affinity.order)
        return nullptr;
    return preferred&&preferred->state==SlotState::Idle&&residentReuseLength(*preferred, job)>0
        ?preferred:nullptr;
}

bool SlotEngine::residentProtected(const Slot &slot, std::chrono::steady_clock::time_point now) const
{
    if(slot.record.empty()||!slot.affinity.protectedAt(now, m_affinityProtectionSeconds))
        return false;
    if(m_sessionCache&&m_sessionCache->newestAffinityOrder(m_sessionScope, slot.affinity.key)>slot.affinity.order)
        return false;
    for(const Slot &other:m_slots)
    {
        if(!other.record.empty()&&(other.affinity.preferredTo(slot.affinity)
            ||(other.id<slot.id&&other.affinity.key==slot.affinity.key&&other.affinity.order==slot.affinity.order)))
            return false;
    }
    return true;
}

bool SlotEngine::eligibleDestination(const Slot &slot, const Slot &replacement,
    std::chrono::steady_clock::time_point now) const
{
    return slot.state==SlotState::Idle&&(&slot==&replacement
        ||(!residentProtected(replacement, now)&&!residentProtected(slot, now)));
}

SlotEngine::Slot &SlotEngine::replacementSlot(std::chrono::steady_clock::time_point now)
{
    Slot *oldest=nullptr;
    Slot *unprotected=nullptr;
    for(Slot &slot:m_slots)
    {
        if(slot.state!=SlotState::Idle)
            continue;
        if(!oldest||slot.lastUsed<oldest->lastUsed)
            oldest=&slot;
        if(residentProtected(slot, now))
            continue;
        if(slot.record.empty())
            return slot;
        if(!unprotected||slot.lastUsed<unprotected->lastUsed)
            unprotected=&slot;
    }
    return unprotected?*unprotected:*oldest;
}

detail::ReuseSelection SlotEngine::reuseSelection(const SlotJob &job)
{
    const int promptCells=static_cast<int>(job.multimodal&&job.multimodal->valid()
        ?job.multimodal->kvRecord().size():job.promptTokens->size());
    detail::ReuseSelection selection(promptCells);
    const auto now=m_affinityNow();
    const Slot &replacement=replacementSlot(now);
    for(const Slot &slot:m_slots)
    {
        if(!eligibleDestination(slot, replacement, now))
            continue;
        const int sharedCells=reuseLength(slot, job);
        selection.consider(slot.id, true, slot.record.size(), slot.recordPromptCells,
            sharedCells, residentReuseLength(slot, job, sharedCells), slot.lastUsed);
    }
    return selection;
}

bool SlotEngine::assign(const std::shared_ptr<SlotJob> &job)
{
    if(m_beforeAssignForTest)
        m_beforeAssignForTest(*job);
    if(Slot *preferred=preferredResident(*job))
    {
        if(m_sessionCache&&m_sessionCache->snapshot().capBytes>0)
            saveSession(*preferred, *m_sessionCache, m_sessionScope);
        ReuseSource source=ReuseSource::Resident;
        const int kept=keepResident(*preferred, *job, residentReuseLength(*preferred, *job), &source);
        if(kept>0)
            return start(*preferred, job, kept, source);
    }
    const bool multimodal=job->multimodal&&job->multimodal->valid();
    if(!m_sessionCache||m_sessionCache->snapshot().capBytes==0||!job->cachePrompt||multimodal
        ||job->promptTokens->size()>static_cast<size_t>(m_slotContext))
        return start(chooseSlot(*job), job);

    if(job->lora.adapters.size()!=job->lora.scales.size()
        ||job->lora.adapters.size()>std::numeric_limits<size_t>::max()/sizeof(SessionCache::Adapter))
        return start(chooseSlot(*job), job);
    SessionCache::Workspace keyScratch=m_sessionCache->workspace(
        job->lora.adapters.size()*sizeof(SessionCache::Adapter));
    if(!keyScratch)
        return start(chooseSlot(*job), job);
    std::vector<SessionCache::Adapter> adapters;
    try
    {
        adapters.resize(job->lora.adapters.size());
    }
    catch(const std::bad_alloc &)
    {
        return start(chooseSlot(*job), job);
    }
    for(size_t i=0; i<job->lora.adapters.size(); ++i)
        adapters[i]={reinterpret_cast<uintptr_t>(job->lora.adapters[i]), job->lora.scales[i]};
    const std::string_view preferredKey=job->promptCacheKey?std::string_view(*job->promptCacheKey):std::string_view();
    const uint64_t residentOrder=newestResidentOrder(preferredKey);
    for(;;)
    {
        const detail::ReuseSelection selection=reuseSelection(*job);
        // The pin survives outgoing admission, which can evict any other entry.
        SessionCache::Pin incoming=m_sessionCache->findBest(m_sessionScope, adapters.data(), adapters.size(),
            job->promptTokens->data(), job->promptTokens->size(),
            [this](const SessionCache::Entry &entry, size_t cells) { return sessionReuseLength(entry, cells); },
            preferredKey, residentOrder);
        const bool named=incoming&&!preferredKey.empty()&&incoming.entry()->affinityKey()==preferredKey
            &&incoming.entry()->affinityOrder()>=residentOrder
            &&incoming.entry()->affinityOrder()==m_sessionCache->newestAffinityOrder(m_sessionScope, preferredKey);
        const detail::ReuseDecision decision=selection.choose(true, incoming.cells(), named);
        if(decision.source==detail::ReuseSource::Resident)
        {
            Slot &resident=m_slots[decision.slot];
            saveSession(resident, *m_sessionCache, m_sessionScope);
            ReuseSource source=ReuseSource::Resident;
            const int kept=keepResident(resident, *job, static_cast<int>(decision.cells), &source);
            if(kept>0)
                return start(resident, job, kept, source);
            continue;
        }
        Slot &destination=m_slots[decision.slot];
        if(!incoming)
            return start(destination, job);
        saveSession(destination, *m_sessionCache, m_sessionScope);
        const int kept=restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
        if(kept>0)
        {
            const bool started=start(destination, job, kept, ReuseSource::HostSession);
            if(started)
            {
                incoming.restored();
                recordReuse(destination, ReuseSource::HostSession);
                spdlog::info("[llama] cache_prompt: restored host {} from slot {} snapshot endpoint {} at {} cells on slot {} ({} payload bytes)",
                    captureSource(incoming.entry()->captureReason), incoming.entry()->sourceSlot,
                    incoming.entry()->layout().tokens, kept, destination.id, incoming.entry()->layout().stateBytes);
            }
            return started;
        }
        incoming.failed();
    }
}

SlotEngine::Slot &SlotEngine::chooseSlot(const SlotJob &job)
{
    if(Slot *preferred=preferredResident(job))
        return *preferred;
    return m_slots[reuseSelection(job).choose().slot];
}

bool SlotEngine::acquire(const std::shared_ptr<SlotJob> &shared)
{
    SlotJob &job=*shared;
    if((job.shouldAbort&&job.shouldAbort())||!job.scheduling->acquire())
    {
        finishQueued(shared, ErrorCode::Cancelled);
        return false;
    }
    return true;
}

std::string SlotEngine::schedulingProfile(const SlotJob &job) const
{
    // Reuse, adapters, images and speculative work have costs this small
    // duration model cannot describe. An enabled host cache can export a prior
    // session even when this request disables reuse.
    if(job.cachePrompt||job.multimodal||!job.lora.adapters.empty()||m_speculative||m_prefillYield
        ||!job.promptTokens||job.maxTokens<0||(m_sessionCache&&m_sessionCache->snapshot().capBytes>0))
        return "";
    const std::string sampler=job.sampler?job.sampler->schedulingProfile():"no-sampler";
    if(sampler.empty())
        return "";
    return std::to_string(job.priority)+":"+std::to_string(job.promptTokens->size())
        +":"+std::to_string(job.maxTokens)+":"+sampler;
}

bool SlotEngine::start(Slot &slot, const std::shared_ptr<SlotJob> &shared, int preparedCells, ReuseSource source)
{
    if(!acquire(shared))
        return false;
    SlotJob &job=*shared;
    const bool multimodal=job.multimodal&&job.multimodal->valid();
    const std::vector<int32_t> &prompt=multimodal?job.multimodal->kvRecord():*job.promptTokens;

    if(static_cast<int>(prompt.size())>m_slotContext)
    {
        job.errorDetail="the prompt's "+std::to_string(prompt.size())+" cells exceed the context of a request ("
            +std::to_string(m_slotContext)+")";
        spdlog::error("[llama] slot {}: {}", slot.id, job.errorDetail);
        finishQueued(shared, ErrorCode::GenerationError);
        return false;
    }

    const bool speculating=m_speculative&&!multimodal;
    const int sharedCells=reuseLength(slot, job);
    int reused=preparedCells;
    if(preparedCells<0)
    {
        if(m_sessionCache&&m_sessionCache->snapshot().capBytes>0)
            saveSession(slot, *m_sessionCache, m_sessionScope);
        reused=keepResident(slot, job, residentReuseLength(slot, job, sharedCells), &source);
    }
    const bool kept=reused>0;
    if(kept)
    {
        if(multimodal)
        {
            const std::vector<ImageSpan> &spans=job.multimodal->imageSpans();
            size_t imagesReused=std::count_if(spans.begin(), spans.end(),
                [reused](const ImageSpan &span) { return span.second<=reused; });
            spdlog::info("[llama] cache_prompt: reusing {} of {} prompt cells from KV cache ({} of {} images) on slot {}",
                reused, prompt.size(), imagesReused, spans.size(), slot.id);
        }
        else
        {
            spdlog::info("[llama] cache_prompt: reusing {} of {} prompt tokens from KV cache on slot {}", reused, prompt.size(), slot.id);
        }
    }
    else
    {
        if(sharedCells>0)
            spdlog::info("[llama] cache_prompt: no reachable state within {} shared cells on slot {} — full prefill",
                sharedCells, slot.id);
        if(multimodal&&job.cachePrompt)
            spdlog::info("[llama] cache_prompt: no KV prefix to reuse for this multimodal prompt");
        spdlog::debug("[llama] clearing slot {}'s KV cells, prompt cells={}", slot.id, prompt.size());
        // alone, the slot takes the whole cache: its prompt starts at cell 0
        // again, where a seq_rm would leave it after the freed cells
        if(slotCount()==1)
            clearCells();
        else
            removeCells(slot.id, -1, -1);
        if(m_speculative)
            m_speculative->clearSequence(slot.id);
        reused=0;
    }

    dropCheckpoints(slot, reused);
    {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        slot.record.clear();
        slot.publishedRecord.invalidate();
        slot.recordPromptCells=0;
        slot.recordLora=LoraSet();
        setAffinity(slot, {});
    }
    slot.recordText=false;
    slot.promptRecord=prompt;
    slot.confirmed.reset(reused);
    slot.nPast=promptPosition(job, reused);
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

    slot.job=shared;
    slot.state=SlotState::Prefill;
    slot.hasPending=false;
    slot.outputIndex=-1;
    slot.generated=0;
    slot.generatedInKv.clear();
    slot.lastDecode=0;
    slot.service.admit(m_activeCycle);
    slot.speculating=speculating;
    slot.draftInSync=speculating;
    slot.draftAttempted=false;
    slot.history.clear();
    slot.draft.clear();
    slot.draftIndices.clear();
    slot.startTime=m_phaseNow();
    slot.lastUsed=slot.startTime;
    slot.jobSerial=++m_jobSerial;
    slot.checkpointAt.clear();
    slot.portableAt.clear();
    if(job.cachePrompt)
    {
        planCheckpoints(slot, job, static_cast<int>(prompt.size()));
        if(!multimodal)
            planPortableCheckpoints(slot);
    }

    job.promptCells=static_cast<int>(prompt.size());
    job.cachedCells=reused;
    job.stopped=false;
    job.promptTimeMs=0.0;
    job.generationTimeMs=0.0;
    job.draftTokens=0;
    job.acceptedTokens=0;
    job.errorDetail.clear();
    if(kept&&source!=ReuseSource::HostSession)
        recordReuse(slot, source);
    return true;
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
        slot.confirmed.attemptedPromptCells=static_cast<int>(mtmd_input_chunk_get_n_tokens(chunk));
        int32_t evaluated=m_backendFailureForTest?m_backendFailureForTest(BackendCall::Image):0;
        if(evaluated==0)
            evaluated=mtmd_helper_eval_chunk_single(job.multimodal->context(), m_ctx, chunk, slot.nPast, slot.id,
                nBatch, slot.chunk+1==chunkCount, &newPast);
        if(evaluated!=0)
        {
            slot.confirmed.invalidate();
            slot.job->errorDetail="the image encoder or llama_decode failed on an image (mtmd_helper_eval_chunk_single result="
                +std::to_string(evaluated)+", "+std::to_string(mtmd_input_chunk_get_n_tokens(chunk))
                +" image tokens at position "+std::to_string(slot.nPast)+")";
            spdlog::error("[llama] {}", slot.job->errorDetail);
            finish(slot, ErrorCode::GenerationError);
            return false;
        }
        slot.confirmed.confirmPrompt();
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

    // a checkpoint holds the state after exactly its cells
    const int done=promptCellsDone(slot);
    // an image chunk decodes whole, so it may carry the prompt past a checkpoint
    while(multimodal&&!slot.checkpointAt.empty()&&slot.checkpointAt.front()<done)
        slot.checkpointAt.erase(slot.checkpointAt.begin());
    if(!slot.checkpointAt.empty())
        budget=std::min(budget, slot.checkpointAt.front()-done);
    if(!multimodal&&!slot.portableAt.empty())
        budget=std::min(budget, static_cast<int>(slot.portableAt.front().offset)-slot.nPast);

    int added=0;
    while(added<budget&&slot.chunkPos<nTokens)
    {
        int32_t index=llama_batch_ext_add_token(m_batch, slot.id, tokens[slot.chunkPos]);
        if(index<0)
            break;
        llama_pos pos=slot.nPast;
        llama_batch_ext_set_pos(m_batch, index, &pos);
        if(slot.speculating)
            m_speculative->add(tokens[slot.chunkPos], pos, slot.id);
        if(lastChunk&&slot.chunkPos+1==nTokens)
        {
            llama_batch_ext_set_output_logits(m_batch, index, true);
            slot.outputIndex=index;
        }
        ++slot.nPast;
        ++slot.chunkPos;
        ++added;
        ++slot.confirmed.attemptedPromptCells;
    }

    if(multimodal&&slot.chunkPos>=nTokens)
    {
        ++slot.chunk;
        slot.chunkPos=0;
    }
    return added;
}

void SlotEngine::applyLora(const LoraSet &lora)
{
    if(lora==m_lora)
        return;
    llama_set_adapters_lora(m_ctx, const_cast<llama_adapter_lora **>(lora.adapters.data()), lora.adapters.size(),
        const_cast<float *>(lora.scales.data()));
    m_lora=lora;
}

bool SlotEngine::removeCells(int seq, int p0, int p1)
{
    const bool removed=llama_memory_seq_rm(llama_get_memory(m_ctx), seq, p0, p1);
    const bool draftRemoved=!m_speculative||m_speculative->removeCells(seq, p0, p1);
    return removed&&draftRemoved;
}

void SlotEngine::clearCells()
{
    llama_memory_clear(llama_get_memory(m_ctx), true);
    if(m_speculative)
        m_speculative->clearCells();
}

bool SlotEngine::rollbackReaches(int slot, int position) const
{
    const llama_pos posMin=llama_memory_seq_pos_min(llama_get_memory(m_ctx), slot);
    return detail::rollbackReachable(posMin, position, m_swaReuse);
}

int SlotEngine::promptCellsDone(const Slot &slot) const
{
    if(slot.job&&slot.job->multimodal&&slot.job->multimodal->valid())
        return slot.confirmed.promptCells+slot.confirmed.attemptedPromptCells;
    return slot.nPast;
}

int SlotEngine::restoreCheckpoint(Slot &slot, const SlotJob &job, int cells)
{
    const int index=detail::reusableCheckpoint(slot.checkpoints.size(),
        [&slot](size_t i) -> const Checkpoint & { return slot.checkpoints[i]; }, cells,
        promptPosition(job, cells), m_swaReuse);
    if(index>=0)
    {
        const Checkpoint &checkpoint=slot.checkpoints[index];
        const int keep=std::min(cells, checkpoint.cells);
        if(keep<=0)
            return 0;
        if(llama_state_seq_set_data_ext(m_ctx, checkpoint.context.data(), checkpoint.context.size(), slot.id,
            LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY)==0)
        {
            spdlog::warn("[llama] slot {}: the context checkpoint at {} cells did not restore", slot.id, checkpoint.cells);
            return 0;
        }
        // a prompt with images never speculates, so its checkpoints hold no draft state
        const bool multimodal=job.multimodal&&job.multimodal->valid();
        if(m_speculative&&!multimodal&&!m_speculative->loadState(slot.id, checkpoint.draftContext, checkpoint.drafter))
        {
            spdlog::warn("[llama] slot {}: the draft context's checkpoint at {} cells did not restore", slot.id, checkpoint.cells);
            return 0;
        }
        if(!removeCells(slot.id, promptPosition(job, keep), -1))
            return 0;
        return keep;
    }
    return 0;
}

void SlotEngine::dropCheckpoints(Slot &slot, int cells)
{
    std::lock_guard<std::mutex> lock(m_recordMutex);
    slot.checkpoints.erase(std::remove_if(slot.checkpoints.begin(), slot.checkpoints.end(),
        [cells](const Checkpoint &checkpoint) { return checkpoint.cells>cells; }), slot.checkpoints.end());
}

void SlotEngine::planCheckpoints(Slot &slot, const SlotJob &job, int promptCells)
{
    if(!m_checkpointing)
        return;
    const int start=promptCellsDone(slot);
    const int ubatch=static_cast<int>(llama_n_ubatch(m_ctx));
    const int nearEnd=promptCells-4-ubatch;
    const int last=slot.checkpoints.empty()?0:slot.checkpoints.back().cells;
    auto plan=[&](int cells)
    {
        // never in or right after an image: a checkpoint's last cell is a text token
        if(job.multimodal&&job.multimodal->valid())
        {
            const std::vector<ImageSpan> &spans=job.multimodal->imageSpans();
            for(auto span=spans.rbegin(); span!=spans.rend(); ++span)
            {
                if(cells>span->first&&cells<=span->second)
                    cells=span->first;
            }
        }
        if(cells>start&&(slot.checkpointAt.empty()||cells>slot.checkpointAt.back()))
            slot.checkpointAt.push_back(cells);
    };
    for(int cells=std::max(last, start)+m_checkpointConfig.minStep; cells<nearEnd; cells+=m_checkpointConfig.minStep)
        plan(cells);
    plan(nearEnd);
    plan(promptCells-4);
}

void SlotEngine::saveCheckpoint(Slot &slot)
{
    llama_memory_t memory=llama_get_memory(m_ctx);
    Checkpoint checkpoint;
    checkpoint.cells=slot.confirmed.promptCells;
    checkpoint.posMin=llama_memory_seq_pos_min(memory, slot.id);
    checkpoint.posMax=llama_memory_seq_pos_max(memory, slot.id);
    checkpoint.jobSerial=slot.jobSerial;
    if(checkpoint.posMin<0)
        return;
    checkpoint.context.resize(llama_state_seq_get_size_ext(m_ctx, slot.id, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY));
    const size_t written=llama_state_seq_get_data_ext(m_ctx, checkpoint.context.data(), checkpoint.context.size(),
        slot.id, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY);
    if(written==0)
    {
        spdlog::warn("[llama] slot {}: could not save a context checkpoint at {} cells", slot.id, checkpoint.cells);
        return;
    }
    checkpoint.context.resize(written);
    if(slot.speculating&&!m_speculative->saveState(slot.id, checkpoint.draftContext, checkpoint.drafter))
        return;

    std::lock_guard<std::mutex> lock(m_recordMutex);
    std::vector<Checkpoint> &list=slot.checkpoints;
    list.erase(std::remove_if(list.begin(), list.end(),
        [&checkpoint](const Checkpoint &other) { return other.cells==checkpoint.cells; }), list.end());
    // when full, those close behind an older one go first, then the oldest;
    // never this job's
    for(size_t i=1; i<list.size()&&static_cast<int>(list.size())>=m_checkpointConfig.maxPerSlot;)
    {
        if(list[i].jobSerial!=slot.jobSerial&&list[i].cells-list[i-1].cells<m_checkpointConfig.minStep)
            list.erase(list.begin()+i);
        else
            ++i;
    }
    while(!list.empty()&&static_cast<int>(list.size())>=m_checkpointConfig.maxPerSlot)
        list.erase(list.begin());
    list.push_back(std::move(checkpoint));
    size_t bytes=0;
    for(const Checkpoint &kept:list)
        bytes+=kept.bytes();
    spdlog::debug("[llama] slot {}: context checkpoint at {} cells ({:.1f} MiB; {} kept, {:.1f} MiB)", slot.id,
        list.back().cells, list.back().bytes()/1048576.0, list.size(), bytes/1048576.0);
}

bool SlotEngine::saveSession(Slot &slot, SessionCache &cache, const SessionCache::Scope &scope)
{
    if(slot.state!=SlotState::Idle||slot.record.empty()||!slot.recordText
        ||(m_speculative&&!slot.draftInSync)||slot.recordLora.adapters.size()!=slot.recordLora.scales.size()
        ||llama_memory_seq_pos_max(llama_get_memory(m_ctx), slot.id)!=static_cast<int>(slot.record.size())-1)
        return false;
    return saveSequence(slot, cache, scope, slot.record.data(), slot.record.size(), slot.recordPromptCells,
        slot.recordLora, SessionCache::CaptureReason::CompletedSession, true);
}

bool SlotEngine::hasPortableCheckpoint(const Slot &slot, size_t cells) const
{
    return m_sessionCache&&m_sessionCache->containsExact(m_sessionScope, slot.promptRecord.data(), cells,
        [&slot](const SessionCache::Entry &entry)
        {
            const LoraSet &lora=slot.job->lora;
            if(entry.layout().adapters!=lora.adapters.size())
                return false;
            for(size_t i=0; i<lora.adapters.size(); ++i)
            {
                const SessionCache::Adapter adapter{reinterpret_cast<uintptr_t>(lora.adapters[i]), lora.scales[i]};
                if(!(entry.adapters()[i]==adapter))
                    return false;
            }
            return true;
        });
}

void SlotEngine::planPortableCheckpoints(Slot &slot)
{
    if(!m_sessionCache||m_sessionCache->snapshot().capBytes==0
        ||slot.job->promptCheckpoints.endpoints.size()>kMaxMessageCheckpoints+1
        ||slot.job->lora.adapters.size()!=slot.job->lora.scales.size())
        return;
    CacheOperationTimer timer(m_sessionCache.get(), SessionCache::Operation::Boundary);
    for(const PromptCheckpoint &endpoint:slot.job->promptCheckpoints.endpoints)
    {
        if(endpoint.offset>static_cast<size_t>(slot.nPast)&&endpoint.offset<slot.promptRecord.size()
            &&(endpoint.initialSystem||endpoint.explicitHint)&&!hasPortableCheckpoint(slot, endpoint.offset))
            slot.portableAt.push_back(endpoint);
    }
    std::sort(slot.portableAt.begin(), slot.portableAt.end(),
        [](const PromptCheckpoint &a, const PromptCheckpoint &b) { return a.offset<b.offset; });
    for(size_t i=1; i<slot.portableAt.size();)
    {
        PromptCheckpoint &previous=slot.portableAt[i-1];
        const PromptCheckpoint &current=slot.portableAt[i];
        if(previous.offset!=current.offset)
        {
            ++i;
            continue;
        }
        previous.initialSystem|=current.initialSystem;
        previous.explicitHint|=current.explicitHint;
        slot.portableAt.erase(slot.portableAt.begin()+i);
    }
}

void SlotEngine::savePortableCheckpoint(Slot &slot, const PromptCheckpoint &endpoint)
{
    CacheOperationTimer timer(m_sessionCache.get(), SessionCache::Operation::Boundary, 1);
    if(!m_sessionCache||!slot.job->cachePrompt||slot.state!=SlotState::Prefill
        ||(slot.job->multimodal&&slot.job->multimodal->valid())||!slot.confirmed.valid
        ||slot.nPast!=slot.confirmed.promptCells||endpoint.offset!=static_cast<size_t>(slot.nPast)
        ||endpoint.offset==0||endpoint.offset>=slot.promptRecord.size()
        ||(slot.speculating&&(!slot.draftInSync||!m_speculative->sessionSynchronized(slot.id)))
        ||m_stopping||(slot.job->shouldAbort&&slot.job->shouldAbort())||hasPortableCheckpoint(slot, endpoint.offset))
        return;
    const SessionCache::CaptureReason reason=endpoint.initialSystem
        ?(endpoint.explicitHint?SessionCache::CaptureReason::InitialSystemAndMessageEnd:SessionCache::CaptureReason::InitialSystem)
        :SessionCache::CaptureReason::MessageEnd;
    saveSequence(slot, *m_sessionCache, m_sessionScope, slot.promptRecord.data(), endpoint.offset,
        endpoint.offset, slot.job->lora, reason, false);
}

bool SlotEngine::saveSequence(Slot &slot, SessionCache &cache, const SessionCache::Scope &scope,
    const int32_t *tokens, size_t count, size_t promptCells, const LoraSet &lora,
    SessionCache::CaptureReason reason, bool includeAnchors)
{
    CacheOperationTimer timer(&cache, SessionCache::Operation::Save);
    if(count==0||lora.adapters.size()!=lora.scales.size()
        ||llama_memory_seq_pos_max(llama_get_memory(m_ctx), slot.id)!=static_cast<int>(count)-1)
        return false;
    const auto saveStart=std::chrono::steady_clock::now();
    SessionCache::Layout layout;
    layout.tokens=count;
    layout.adapters=lora.adapters.size();
    layout.anchors=includeAnchors?slot.checkpoints.size():0;
    layout.affinityBytes=slot.affinity?slot.affinity.key.size():0;
    const size_t targetBytes=llama_state_seq_get_size_ext(m_ctx, slot.id, LLAMA_STATE_SEQ_FLAGS_NONE);
    size_t draftBytes=0, drafterBytes=0;
    if(targetBytes==0||(m_speculative&&!m_speculative->sessionSizes(slot.id, draftBytes, drafterBytes)))
        return false;
    layout.stateBytes=targetBytes;
    auto addBytes=[&layout](size_t bytes)
    {
        if(bytes>std::numeric_limits<size_t>::max()-layout.stateBytes)
            return false;
        layout.stateBytes+=bytes;
        return true;
    };
    if(!addBytes(draftBytes)||!addBytes(drafterBytes))
        return false;
    for(size_t i=0; i<layout.anchors; ++i)
    {
        const Checkpoint &checkpoint=slot.checkpoints[i];
        if(!addBytes(checkpoint.context.size())||!addBytes(checkpoint.draftContext.size())
            ||!addBytes(checkpoint.drafter.size()))
            return false;
    }
    const int posMin=llama_memory_seq_pos_min(llama_get_memory(m_ctx), slot.id);
    const auto compatible=[&](const SessionCache::Entry &entry)
    {
        if(entry.promptCells!=promptCells||entry.posMin!=posMin
            ||entry.posMax!=static_cast<int>(count)-1||entry.layout().adapters!=layout.adapters
            ||entry.layout().anchors!=layout.anchors||entry.layout().stateBytes!=layout.stateBytes
            ||entry.target.size!=targetBytes||entry.draft.size!=draftBytes||entry.drafter.size!=drafterBytes
            ||entry.affinityKey()!=slot.affinity.key||entry.affinityOrder()!=slot.affinity.order)
            return false;
        for(size_t i=0; i<layout.adapters; ++i)
            if(!(entry.adapters()[i]==SessionCache::Adapter{reinterpret_cast<uintptr_t>(lora.adapters[i]), lora.scales[i]}))
                return false;
        for(size_t i=0; i<layout.anchors; ++i)
        {
            const Checkpoint &checkpoint=slot.checkpoints[i];
            const SessionCache::Anchor &anchor=entry.anchors()[i];
            if(anchor.cells!=static_cast<size_t>(checkpoint.cells)||anchor.posMin!=checkpoint.posMin
                ||anchor.posMax!=checkpoint.posMax||anchor.target.size!=checkpoint.context.size()
                ||anchor.draft.size!=checkpoint.draftContext.size()||anchor.drafter.size!=checkpoint.drafter.size())
                return false;
        }
        return true;
    };
    if(cache.containsExact(scope, tokens, count, std::cref(compatible)))
        return true;
    const size_t bytes=SessionCache::ownedBytes(layout);
    const size_t scratchBytes=m_speculative?m_speculative->sessionScratchBytes():0;
    const size_t cap=cache.snapshot().capBytes;
    if(bytes==0||bytes>cap||scratchBytes>cap-bytes)
        return false;
    // Upstream exposes the MTP carry-over row through a vector-only API.
    // Charge its bounded scratch before either it or the full payload allocates.
    SessionCache::Workspace scratch=cache.workspace(scratchBytes);
    if(!scratch)
        return false;
    SessionCache::Reservation reservation=cache.reserve(scope, layout, slot.affinity,
        newestResidentOrder(slot.affinity.key));
    if(!reservation)
        return false;
    SessionCache::Entry &entry=*reservation.entry();
    entry.promptCells=promptCells;
    entry.captureReason=reason;
    entry.sourceSlot=slot.id;
    entry.posMin=posMin;
    entry.posMax=llama_memory_seq_pos_max(llama_get_memory(m_ctx), slot.id);
    std::copy(tokens, tokens+count, entry.tokens());
    for(size_t i=0; i<layout.adapters; ++i)
        entry.adapters()[i]={reinterpret_cast<uintptr_t>(lora.adapters[i]), lora.scales[i]};
    size_t offset=0;
    auto blob=[&offset](size_t bytes)
    {
        SessionCache::Blob result{offset, bytes};
        offset+=bytes;
        return result;
    };
    entry.target=blob(targetBytes);
    entry.draft=blob(draftBytes);
    entry.drafter=blob(drafterBytes);
    if(llama_state_seq_get_data_ext(m_ctx, entry.state()+entry.target.offset, targetBytes, slot.id,
        LLAMA_STATE_SEQ_FLAGS_NONE)!=targetBytes)
    {
        reservation.fail();
        return false;
    }
    try
    {
        if(m_speculative&&!m_speculative->saveSession(slot.id, entry.state()+entry.draft.offset, draftBytes,
            entry.state()+entry.drafter.offset, drafterBytes))
        {
            reservation.fail();
            return false;
        }
    }
    catch(const std::bad_alloc &)
    {
        reservation.fail();
        return false;
    }
    for(size_t i=0; i<layout.anchors; ++i)
    {
        const Checkpoint &checkpoint=slot.checkpoints[i];
        SessionCache::Anchor &anchor=entry.anchors()[i];
        anchor.cells=checkpoint.cells;
        anchor.posMin=checkpoint.posMin;
        anchor.posMax=checkpoint.posMax;
        anchor.jobSerial=checkpoint.jobSerial;
        auto copy=[&](const std::vector<uint8_t> &data)
        {
            SessionCache::Blob result=blob(data.size());
            if(!data.empty())
                std::memcpy(entry.state()+result.offset, data.data(), data.size());
            return result;
        };
        anchor.target=copy(checkpoint.context);
        anchor.draft=copy(checkpoint.draftContext);
        anchor.drafter=copy(checkpoint.drafter);
    }
    if(reason!=SessionCache::CaptureReason::CompletedSession
        &&(m_stopping||(slot.job->shouldAbort&&slot.job->shouldAbort())))
        return false;
    const bool saved=reservation.commit();
    if(saved)
        spdlog::debug("[llama] session cache: saved slot {} endpoint {} reason {} ({} owned bytes, {} payload bytes, {:.3f} ms)",
            slot.id, count, captureSource(reason), bytes, layout.stateBytes, msSince(saveStart));
    return saved;
}

int SlotEngine::sessionReuseLength(const SessionCache::Entry &entry, size_t verifiedCells) const
{
    return sessionReuseLength(entry, verifiedCells, m_slotContext, m_limitedRollback, m_swaReuse,
        m_speculative&&m_speculative->requiresBoundaryState());
}

int SlotEngine::sessionReuseLength(const SessionCache::Entry &entry, size_t verifiedCells,
    int slotContext, bool limitedRollback, int swaReuse, bool requiresBoundaryState)
{
    const int cells=static_cast<int>(std::min({verifiedCells, entry.layout().tokens,
        static_cast<size_t>(slotContext)}));
    if(cells<=0)
        return 0;
    const detail::ResumePolicy policy{limitedRollback, swaReuse, true, requiresBoundaryState, requiresBoundaryState};
    const detail::ResumeState state{cells, entry.layout().tokens, entry.posMin};
    return detail::resumableCells(policy, state, entry.layout().anchors,
        [&entry](size_t i) -> const SessionCache::Anchor & { return entry.anchors()[i]; });
}

void SlotEngine::discardSession(Slot &slot)
{
    llama_memory_seq_rm(llama_get_memory(m_ctx), slot.id, -1, -1);
    if(m_speculative)
        m_speculative->clearSequence(slot.id);
    std::lock_guard<std::mutex> lock(m_recordMutex);
    const int id=slot.id;
    const auto lastUsed=slot.lastUsed;
    const SlotReuseStatus reuse=slot.reuse;
    setAffinity(slot, {});
    slot=Slot();
    slot.id=id;
    slot.lastUsed=lastUsed;
    slot.reuse=reuse;
    slot.draftInSync=false;
}

int SlotEngine::restoreSession(Slot &slot, const SessionCache::Entry &entry, size_t cells, SessionCache &cache)
{
    CacheOperationTimer timer(&cache, SessionCache::Operation::Restore);
    if(slot.state!=SlotState::Idle)
        return 0;
    discardSession(slot);
    auto valid=[&entry](SessionCache::Blob blob)
    {
        return blob.offset<=entry.layout().stateBytes&&blob.size<=entry.layout().stateBytes-blob.offset;
    };
    const int keep=sessionReuseLength(entry, cells);
    if(keep<=0||entry.layout().tokens>static_cast<size_t>(m_slotContext)
        ||entry.promptCells>entry.layout().tokens||!valid(entry.target)||entry.target.size==0
        ||!valid(entry.draft)||!valid(entry.drafter))
        return 0;
    size_t workspaceBytes=m_speculative?m_speculative->sessionScratchBytes():0;
    auto charge=[&workspaceBytes](size_t count, size_t bytes)
    {
        if(count>(std::numeric_limits<size_t>::max()-workspaceBytes)/bytes)
            return false;
        workspaceBytes+=count*bytes;
        return true;
    };
    // Charge new resident buffers until publication. Final KV is never copied.
    if(!charge(entry.layout().affinityBytes, sizeof(char))
        ||(entry.layout().affinityBytes>0&&!charge(1, sizeof(char))) // resident string terminator
        ||!charge(keep, sizeof(int32_t))
        ||!charge(entry.layout().adapters, sizeof(llama_adapter_lora *)+sizeof(float)))
        return 0;
    size_t keptAnchors=0;
    for(size_t i=0; i<entry.layout().anchors; ++i)
    {
        const SessionCache::Anchor &anchor=entry.anchors()[i];
        if(anchor.cells>entry.layout().tokens||!valid(anchor.target)||!valid(anchor.draft)||!valid(anchor.drafter))
            return 0;
        if(anchor.cells<=static_cast<size_t>(keep))
        {
            ++keptAnchors;
            if(!charge(1, sizeof(Checkpoint))||!charge(anchor.target.size, 1)
                ||!charge(anchor.draft.size, 1)||!charge(anchor.drafter.size, 1))
                return 0;
        }
    }
    SessionCache::Workspace scratch=cache.workspace(workspaceBytes);
    if(!scratch)
        return 0;
    auto positionMatches=[&](int position)
    {
        return llama_memory_seq_pos_max(llama_get_memory(m_ctx), slot.id)==position;
    };
    auto target=[&](SessionCache::Blob blob, bool partial)
    {
        return blob.size>0&&llama_state_seq_set_data_ext(m_ctx, entry.state()+blob.offset, blob.size, slot.id,
            partial?LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY:LLAMA_STATE_SEQ_FLAGS_NONE)==blob.size
            &&(partial||positionMatches(entry.posMax));
    };
    auto draft=[&](SessionCache::Blob context, SessionCache::Blob drafter, bool partial)
    {
        if(!m_speculative)
            return context.size==0&&drafter.size==0;
        return partial?m_speculative->loadCheckpoint(slot.id, entry.state()+context.offset, context.size,
            entry.state()+drafter.offset, drafter.size)
            :m_speculative->loadSession(slot.id, entry.state()+context.offset, context.size,
                entry.state()+drafter.offset, drafter.size);
    };
    try
    {
        bool restored=target(entry.target, false)&&draft(entry.draft, entry.drafter, false);
        const bool rewindDrafter=m_speculative&&m_speculative->requiresBoundaryState()
            &&static_cast<size_t>(keep)<entry.layout().tokens;
        if(restored&&(rewindDrafter||(m_limitedRollback&&!detail::rollbackReachable(entry.posMin, keep, m_swaReuse))))
        {
            restored=false;
            const int index=detail::reusableCheckpoint(entry.layout().anchors,
                [&entry](size_t i) -> const SessionCache::Anchor & { return entry.anchors()[i]; }, keep, m_swaReuse);
            if(index>=0)
            {
                const SessionCache::Anchor &anchor=entry.anchors()[index];
                restored=target(anchor.target, true)&&draft(anchor.draft, anchor.drafter, true);
            }
        }
        if(!restored||!removeCells(slot.id, keep, -1)||!positionMatches(keep-1)
            ||(m_speculative&&!m_speculative->sessionSynchronized(slot.id)))
        {
            discardSession(slot);
            return 0;
        }
        // Only rollback blobs become ordinary resident checkpoints. Final KV is
        // read directly from the pinned cache entry into llama.cpp's memory.
        std::lock_guard<std::mutex> lock(m_recordMutex);
        slot.record.assign(entry.tokens(), entry.tokens()+keep);
        slot.publishedRecord.invalidate();
        slot.recordPromptCells=static_cast<int>(std::min(entry.promptCells, static_cast<size_t>(keep)));
        slot.recordLora.adapters.reserve(entry.layout().adapters);
        slot.recordLora.scales.reserve(entry.layout().adapters);
        slot.checkpoints.reserve(keptAnchors);
        for(size_t i=0; i<entry.layout().adapters; ++i)
        {
            slot.recordLora.adapters.push_back(reinterpret_cast<llama_adapter_lora *>(entry.adapters()[i].identity));
            slot.recordLora.scales.push_back(entry.adapters()[i].scale);
        }
        for(size_t i=0; i<entry.layout().anchors; ++i)
        {
            const SessionCache::Anchor &anchor=entry.anchors()[i];
            if(anchor.cells>static_cast<size_t>(keep))
                continue;
            Checkpoint checkpoint;
            checkpoint.cells=static_cast<int>(anchor.cells);
            checkpoint.posMin=anchor.posMin;
            checkpoint.posMax=anchor.posMax;
            checkpoint.jobSerial=anchor.jobSerial;
            auto copy=[&entry](SessionCache::Blob blob)
            {
                return std::vector<uint8_t>(entry.state()+blob.offset, entry.state()+blob.offset+blob.size);
            };
            checkpoint.context=copy(anchor.target);
            checkpoint.draftContext=copy(anchor.draft);
            checkpoint.drafter=copy(anchor.drafter);
            slot.checkpoints.push_back(std::move(checkpoint));
        }
        slot.recordText=true;
        slot.draftInSync=true;
        slot.nPast=keep;
        setAffinity(slot, entry.affinity());
    }
    catch(const std::bad_alloc &)
    {
        discardSession(slot);
        return 0;
    }
    return keep;
}

int SlotEngine::yieldShare(const LoraSet &lora)
{
    std::vector<Slot *> prefilling;
    std::vector<int> remaining;
    bool generating=false;
    for(Slot &slot:m_slots)
    {
        slot.yielding=false;
        if(slot.state==SlotState::Idle||slot.job->lora!=lora)
            continue;
        generating=generating||(slot.state==SlotState::Generating&&slot.hasPending);
        if(slot.state!=SlotState::Prefill||prefillDone(slot))
            continue;
        prefilling.push_back(&slot);
        remaining.push_back(slot.job->promptCells-slot.nPast);
    }

    int count=0;
    if(m_prefillYield>0)
    {
        const std::vector<bool> yielding=yieldingPrompts(remaining, generating);
        for(size_t i=0; i<prefilling.size(); ++i)
        {
            prefilling[i]->yielding=yielding[i];
            count+=yielding[i]?1:0;
        }
    }
    if(count==0)
    {
        m_yieldedMs=0.0;
        return -1;
    }
    return m_yieldedMs>0.0?0:std::max(1, YieldingPieceTokens/count);
}

void SlotEngine::step()
{
    const int nBatch=static_cast<int>(llama_n_batch(m_ctx));
    ++m_steps;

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

    const auto runnable=[this](const Slot &slot)
    {
        return slot.state!=SlotState::Idle&&((slot.state==SlotState::Prefill&&!prefillDone(slot))
            ||(slot.state==SlotState::Generating&&slot.hasPending));
    };
    const auto text=[](const Slot &slot) { return !(slot.job->multimodal&&slot.job->multimodal->valid()); };
    const auto runnableText=[&](const Slot &slot) { return runnable(slot)&&text(slot); };
    const auto priority=[](const Slot &slot) { return slot.job->priority; };
    const bool mixed=detail::mixedActivePriorities(m_slots.begin(), m_slots.end(), runnableText, priority);
    std::vector<Slot>::iterator longest=detail::selectActiveRequest(m_slots.begin(), m_slots.end(),
        [](const Slot &slot) { return slot.state!=SlotState::Idle; },
        [](const Slot &slot) { return slot.lastDecode; });
    if(mixed)
        longest=detail::selectMixedActiveAnchor(m_slots.begin(), m_slots.end(), m_activeCycle, runnable, text, priority,
            [](const Slot &slot) { return slot.service.last(); },
            [](const Slot &slot) { return slot.jobSerial; });
    if(longest==m_slots.end())
        return;
    Slot *anchor=&*longest;
    const int32_t anchorPriority=anchor->job->priority;
    const LoraSet lora=longest->job->lora;
    applyLora(lora);

    // images are evaluated alone; one that ends the prompt leaves the
    // slot's logits as the last output
    for(Slot &slot:m_slots)
    {
        if(slot.state!=SlotState::Prefill||slot.job->lora!=lora)
            continue;
        if(!evalImages(slot, nBatch)||!prefillDone(slot))
            continue;
        beginGeneration(slot);
        if(slot.state==SlotState::Generating)
            sample(slot, -1);
    }

    const int share=detail::activePrefillShare(mixed, m_yieldedMs, [this, &lora]() { return yieldShare(lora); });
    const bool generate=share<=0;
    const std::chrono::steady_clock::time_point stepStart=std::chrono::steady_clock::now();
    for(Slot &slot:m_slots)
        slot.draftAttempted=false;
    if(m_speculative&&generate)
        draftSlots(nBatch);
    for(Slot &slot:m_slots)
    {
        if(slot.state!=SlotState::Idle&&slot.speculating&&!m_speculative->valid(slot.id))
        {
            slot.confirmed.invalidate();
            slot.job->errorDetail="the draft context failed to remove an unverified suffix";
            finish(slot, ErrorCode::GenerationError);
        }
    }

    llama_batch_ext_clear(m_batch);
    if(m_speculative)
        m_speculative->clearBatch();
    std::vector<Slot *> ordered=detail::compatibleSlotOrder(m_slots, anchor, mixed,
        [](const Slot &slot) { return slot.state!=SlotState::Idle; },
        [&lora](const Slot &slot) { return slot.job->lora==lora; });
    std::vector<detail::SlotBatchRequest> requests;
    for(Slot *slot:ordered)
    {
        detail::SlotBatchRequest request;
        request.anchor=slot==anchor;
        request.speculating=slot->speculating;
        request.generating=slot->state==SlotState::Generating&&slot->hasPending;
        request.prefilling=slot->state==SlotState::Prefill&&!prefillDone(*slot);
        request.yielding=slot->yielding;
        request.priority=slot->job->priority;
        request.draftTokens=static_cast<int>(slot->draft.size());
        requests.push_back(std::move(request));
    }
    std::vector<Slot *> decoded;
    detail::assembleSlotBatch(requests, nBatch, YieldingPieceTokens, mixed,
        m_activeCycle.priorityTurn(), anchorPriority, share,
        [&](size_t i)
        {
            Slot &slot=*ordered[i];
            if(static_cast<int>(slot.promptRecord.size()+slot.generatedInKv.size())>=m_slotContext)
            {
                // it ends alone, before a decode that would fail its neighbours too
                if(slot.draftAttempted||(slot.speculating&&!slot.draftInSync))
                    slot.confirmed.invalidate();
                slot.job->errorDetail="the request's context is full ("+std::to_string(m_slotContext)
                    +" cells) after "+std::to_string(slot.generated)+" generated tokens";
                spdlog::error("[llama] slot {}: {}", slot.id, slot.job->errorDetail);
                finish(slot, ErrorCode::GenerationError);
                return -1;
            }
            const int32_t index=llama_batch_ext_add_token(m_batch, slot.id, slot.pending);
            if(index>=0)
            {
                llama_pos pos=slot.nPast;
                llama_batch_ext_set_pos(m_batch, index, &pos);
                llama_batch_ext_set_output_logits(m_batch, index, true);
                if(slot.speculating)
                    m_speculative->add(slot.pending, pos, slot.id);
                decoded.push_back(&slot);
            }
            return index;
        },
        [&](size_t i, int j)
        {
            Slot &slot=*ordered[i];
            const int32_t index=llama_batch_ext_add_token(m_batch, slot.id, slot.draft[j]);
            if(index>=0)
            {
                llama_pos pos=slot.nPast+1+j;
                llama_batch_ext_set_pos(m_batch, index, &pos);
                llama_batch_ext_set_output_logits(m_batch, index, true);
                m_speculative->add(slot.draft[j], pos, slot.id);
            }
            return index;
        },
        [&](size_t i, int room)
        {
            Slot &slot=*ordered[i];
            slot.outputIndex=-1;
            const int added=addPrefill(slot, room);
            if(added>0)
                decoded.push_back(&slot);
            return added;
        });
    for(size_t i=0; i<requests.size(); ++i)
    {
        Slot &slot=*ordered[i];
        const detail::SlotBatchRequest &request=requests[i];
        detail::retainBatchDraft(slot.draft, slot.draftIndices, request.indices);
        if(!request.indices.empty())
        {
            slot.outputIndex=request.indices.front();
            ++slot.nPast;
        }
    }
    if(decoded.empty())
        return;
    for(Slot *slot:decoded)
        slot->lastDecode=m_steps;

    int32_t result=m_backendFailureForTest?m_backendFailureForTest(BackendCall::Target):0;
    if(result==0)
        result=llama_process(m_ctx, LLAMA_PROCESS_TYPE_DECODE, m_batch);
    if(result!=0)
    {
        for(Slot *slot:decoded)
        {
            slot->confirmed.rejectTarget(result, !slot->speculating||(!slot->draftAttempted&&slot->draftInSync));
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

    // the draft model decodes what the model did
    if(m_speculative&&((m_backendFailureForTest&&m_backendFailureForTest(BackendCall::Draft)!=0)||!m_speculative->process()))
    {
        for(Slot *slot:decoded)
        {
            if(!slot->speculating)
                continue;
            slot->confirmed.invalidate();
            slot->job->errorDetail="the draft model failed to decode the batch (at position "+std::to_string(slot->nPast-1)+")";
            spdlog::error("[llama] slot {}: {}", slot->id, slot->job->errorDetail);
            finish(*slot, ErrorCode::GenerationError);
        }
    }

    const bool priorityTurn=m_activeCycle.priorityTurn();
    const bool productive=detail::recordUsefulBatch(m_activeCycle, mixed, decoded.begin(), decoded.end(),
        [](const Slot *slot) { return slot->state!=SlotState::Idle; },
        [](Slot *slot, uint64_t service) { slot->service.served(service); });

    decltype(m_serviceObserver) observer;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        observer=m_serviceObserver;
    }
    if(productive&&observer)
    {
        llama_synchronize(m_ctx);
        std::vector<ServiceObservation> observations;
        for(const Slot &slot:m_slots)
        {
            if(slot.state==SlotState::Idle)
                continue;
            ServiceObservation observation;
            observation.jobId=slot.job->jobId;
            observation.priority=slot.job->priority;
            observation.cells=slot.nPast;
            observation.promptCells=slot.job->promptCells;
            observation.prefilling=slot.state==SlotState::Prefill;
            observation.anchor=&slot==anchor;
            for(size_t i=0; i<ordered.size(); ++i)
            {
                if(ordered[i]!=&slot)
                    continue;
                observation.prefillTokens=requests[i].prefillTokens;
                observation.decodeTokens=static_cast<int>(requests[i].indices.size());
            }
            observations.push_back(observation);
        }
        observer(mixed, priorityTurn, observations);
    }

    if(share>=0)
    {
        llama_synchronize(m_ctx);
        const double ms=msSince(stepStart);
        m_yieldedMs+=share>0?ms*m_prefillYield/(100-m_prefillYield):-ms;
    }

    for(Slot *slot:decoded)
    {
        if(slot->state==SlotState::Idle)
            continue;
        if(slot->state==SlotState::Prefill)
        {
            slot->confirmed.confirmPrompt();
            if(!slot->portableAt.empty()&&slot->portableAt.front().offset==static_cast<size_t>(slot->nPast))
            {
                savePortableCheckpoint(*slot, slot->portableAt.front());
                slot->portableAt.erase(slot->portableAt.begin());
            }
        }
        if(slot->state==SlotState::Generating&&!slot->draft.empty())
        {
            verifyDraft(*slot);
        }
        else if(slot->state==SlotState::Generating)
        {
            slot->generatedInKv.push_back(slot->pending);
            if(slot->speculating)
                slot->history.push_back(slot->pending);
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
        else if(!slot->checkpointAt.empty()&&promptCellsDone(*slot)==slot->checkpointAt.front())
        {
            slot->checkpointAt.erase(slot->checkpointAt.begin());
            saveCheckpoint(*slot);
        }
    }
}

void SlotEngine::beginGeneration(Slot &slot)
{
    const auto now=m_phaseNow();
    slot.job->promptTimeMs=std::chrono::duration<double, std::milli>(now-slot.startTime).count();
    slot.generationStart=now;
    if(slot.job->progress)
        slot.job->progress->beginGeneration(slot.job->promptCells, slot.job->cachedCells,
            slot.job->promptTimeMs, now);
    slot.state=SlotState::Generating;
    if(slot.speculating)
    {
        slot.history=slot.promptRecord;
        m_speculative->begin(slot.id, slot.history);
    }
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

void SlotEngine::draftSlots(int budget)
{
    const int generating=static_cast<int>(std::count_if(m_slots.begin(), m_slots.end(),
        [this](const Slot &slot)
        {
            return slot.state==SlotState::Generating&&slot.hasPending&&slot.job->lora==m_lora;
        }));
    bool drafting=false;
    for(Slot &slot:m_slots)
    {
        if(!slot.speculating||slot.state!=SlotState::Generating||!slot.hasPending||slot.job->lora!=m_lora
            ||!m_speculative->valid(slot.id))
            continue;
        // the draft fits the slot's context and the request's max_tokens, past
        // the pending token, and the context can drop it again
        const int cells=static_cast<int>(slot.promptRecord.size()+slot.generatedInKv.size());
        int nMax=detail::draftTokenBudget(m_slotContext-cells, slot.job->maxTokens-slot.generated,
            budget, generating, m_speculative->maxDraft(), slot.job->draftMax);
        slot.draft.clear();
        slot.draftIndices.clear();
        if(nMax<=0)
            continue;
        slot.draftAttempted=true;
        m_speculative->request(slot.id, &slot.history, slot.pending, slot.nPast, nMax, &slot.draft);
        drafting=true;
    }
    if(!drafting)
        return;
    m_speculative->draft();
    for(Slot &slot:m_slots)
    {
        if(slot.speculating&&slot.state==SlotState::Generating&&slot.job->lora==m_lora
            &&static_cast<int>(slot.draft.size())<slot.job->draftMin)
            slot.draft.clear();
    }
}

void SlotEngine::verifyDraft(Slot &slot)
{
    SlotJob &job=*slot.job;
    std::vector<int32_t> tokens=job.sampler->sampleAndAccept(m_ctx, slot.draftIndices, slot.draft);
    const int kept=static_cast<int>(tokens.size())-1;
    job.draftTokens+=static_cast<int>(slot.draft.size());
    job.acceptedTokens+=kept;
    slot.draft.clear();
    slot.draftIndices.clear();

    // nPast is past the pending token; the kept draft tokens follow it
    // Report the boundary the caller actually kept, including an early stop
    // inside the verified block. MTP's deferred row must describe that boundary.
    int committed=0;
    const auto completeDraft=[&]()
    {
        if(!removeCells(slot.id, slot.nPast, -1))
            slot.confirmed.invalidate();
        m_speculative->accept(slot.id, committed);
    };

    slot.generatedInKv.push_back(slot.pending);
    slot.history.push_back(slot.pending);
    slot.hasPending=false;
    if(++slot.generated>=job.maxTokens)
    {
        completeDraft();
        finish(slot, ErrorCode::Success);
        return;
    }
    for(int i=0; i<kept; ++i)
    {
        if(job.onToken(tokens[i]))
        {
            // the cells end with the last token the generation keeps
            completeDraft();
            job.stopped=true;
            finish(slot, ErrorCode::Success);
            return;
        }
        slot.generatedInKv.push_back(tokens[i]);
        slot.history.push_back(tokens[i]);
        ++slot.nPast;
        ++committed;
        if(++slot.generated>=job.maxTokens)
        {
            completeDraft();
            finish(slot, ErrorCode::Success);
            return;
        }
    }

    completeDraft();
    const int32_t next=tokens.back();
    if(job.onToken(next))
    {
        job.stopped=true;
        finish(slot, ErrorCode::Success);
        return;
    }
    slot.pending=next;
    slot.hasPending=true;
}

void SlotEngine::finish(Slot &slot, ErrorCode result)
{
    SlotJob &job=*slot.job;
    const auto now=m_phaseNow();
    if(slot.state==SlotState::Generating)
        job.generationTimeMs=std::chrono::duration<double, std::milli>(now-slot.generationStart).count();
    else
        job.promptTimeMs=std::chrono::duration<double, std::milli>(now-slot.startTime).count();
    if(job.progress)
        job.progress->finish(job.generationTimeMs);
    if(slot.speculating)
        spdlog::info("[llama] slot {}: speculative decoding kept {} of {} drafted tokens", slot.id,
            job.acceptedTokens, job.draftTokens);

    const bool retain=(result==ErrorCode::Success||result==ErrorCode::Cancelled||result==ErrorCode::GenerationError)
        &&slot.confirmed.valid&&(!slot.speculating||m_speculative->valid(slot.id));
    std::vector<int32_t> record;
    const int promptCells=retain?slot.confirmed.promptCells:0;
    if(retain)
    {
        slot.promptRecord.resize(promptCells);
        record=std::move(slot.promptRecord);
        record.insert(record.end(), slot.generatedInKv.begin(), slot.generatedInKv.end());
    }
    {
        std::lock_guard<std::mutex> lock(m_recordMutex);
        slot.record.swap(record);
        slot.publishedRecord.invalidate();
        slot.recordPromptCells=promptCells;
        slot.recordLora=slot.record.empty()?LoraSet():job.lora;
        const int cells=static_cast<int>(slot.record.size());
        slot.checkpoints.erase(std::remove_if(slot.checkpoints.begin(), slot.checkpoints.end(),
            [retain, cells](const Checkpoint &checkpoint) { return !retain||checkpoint.cells>cells; }), slot.checkpoints.end());
        slot.recordText=retain&&result==ErrorCode::Success&&!(job.multimodal&&job.multimodal->valid());
        setAffinity(slot, SessionCache::Affinity::completed(job.promptCacheKey, slot.jobSerial,
            job.cachePrompt, result==ErrorCode::Success, retain&&!slot.record.empty(), m_affinityNow()));
    }
    if(!retain)
        slot.draftInSync=false;
    slot.clearWork();

    std::shared_ptr<SlotJob> ended=std::move(slot.job);
    ended->scheduling->finish(result==ErrorCode::Success);
    publishStatus();
    std::function<void(ErrorCode)> onFinish=std::move(ended->onFinish);
    if(onFinish)
        onFinish(result);
}

void SlotEngine::Slot::clearWork()
{
    confirmed.reset(0);
    confirmed.invalidate();
    promptRecord.clear();
    generatedInKv.clear();
    history.clear();
    draft.clear();
    draftIndices.clear();
    draftAttempted=false;
    checkpointAt.clear();
    portableAt.clear();
    hasPending=false;
    pending=-1;
    outputIndex=-1;
    yielding=false;
    speculating=false;
    state=SlotState::Idle;
    service.clear();
}

ErrorCode SlotEngine::embed(const std::vector<int32_t> &tokens, std::vector<float> &embedding, std::string &errorDetail,
    const std::function<void()> &onStart, const std::function<void()> &onFinish)
{
    ErrorCode code=ErrorCode::ModelNotLoaded;
    errorDetail="the model was unloaded";
    runExclusive([&]()
    {
        if(m_stopping)
            return;
        if(onStart)
            onStart();
        errorDetail.clear();
        code=embedNow(tokens, embedding, errorDetail);
        if(onFinish)
            onFinish();
    });
    return code;
}

void SlotEngine::invalidateRecords()
{
    std::lock_guard<std::mutex> lock(m_recordMutex);
    for(Slot &slot:m_slots)
    {
        slot.record.clear();
        slot.publishedRecord.invalidate();
        slot.recordPromptCells=0;
        slot.recordLora=LoraSet();
        slot.recordText=false;
        setAffinity(slot, {});
        slot.confirmed.invalidate();
        slot.draftInSync=false;
        slot.checkpoints.clear();
    }
}

ErrorCode SlotEngine::embedNow(const std::vector<int32_t> &tokens, std::vector<float> &embedding, std::string &errorDetail)
{
    const int32_t injected=m_backendFailureForTest?m_backendFailureForTest(BackendCall::Embedding):0;
    if(injected!=0)
    {
        errorDetail="embedding backend failed (result="+std::to_string(injected)+")";
        return ErrorCode::GenerationError;
    }
    if(m_sessionCache&&m_sessionCache->snapshot().capBytes>0)
    {
        for(Slot &slot:m_slots)
            saveSession(slot, *m_sessionCache, m_sessionScope);
    }
    // the embedding batches overwrite the cells the slots' records describe
    invalidateRecords();
    clearCells();
    applyLora(LoraSet());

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
