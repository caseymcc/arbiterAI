#include "arbiterAI/cacheObservation.h"
#include "arbiterAI/arbiterAI.h"

#include <atomic>
#include <random>
#include <sstream>
#include <utility>

namespace arbiterAI
{
namespace detail
{
namespace
{
std::string newIncarnation()
{
    static const std::string process=[]()
    {
        std::random_device random;
        std::ostringstream value;
        value<<std::hex<<random()<<'-'<<random()<<'-'
            <<std::chrono::system_clock::now().time_since_epoch().count();
        return value.str();
    }();
    static std::atomic<uint64_t> serial{0};
    return process+'-'+std::to_string(++serial);
}
}

CacheObservationPublisher::CacheObservationPublisher():m_incarnation(newIncarnation()) {}

void estimateCacheObservation(const CacheObservation &observation, const std::vector<int32_t> &prompt,
    const std::vector<SessionCache::Adapter> &adapters, bool cachePrompt,
    const SessionCache::Observation &host, CacheLookupResult &result, std::string_view preferredKey)
{
    result.status=CacheLookupResult::Status::Indeterminate;
    result.reason="engine_transition";
    result.incarnation=observation.incarnation;
    result.snapshotVersion=observation.version;
    result.capturedAtMs=std::chrono::duration_cast<std::chrono::milliseconds>(
        observation.capturedAt.time_since_epoch()).count();
    result.promptTokens=prompt.size();
    result.estimatedReusableTokens.reset();
    result.remainingPromptTokens.reset();
    result.slotId.reset();
    result.source=CacheLookupResult::Source::None;
    result.hostRevision.reset();
    if(!cachePrompt)
    {
        result.status=CacheLookupResult::Status::Estimated;
        result.reason="cache_disabled";
        result.estimatedReusableTokens=0;
        result.remainingPromptTokens=prompt.size();
        return;
    }
    if(observation.transitioning||observation.stopped)
        return;
    const auto now=observation.affinityNow();
    auto recordCells=[](const CacheSlotObservation &slot)
    {
        return slot.record?slot.record->size():slot.recordCells;
    };
    auto hostOrder=[&host](size_t index)
    {
        return index<host.newestOrders.size()?host.newestOrders[index]:uint64_t(0);
    };
    auto protectedSlot=[&](size_t index)
    {
        const CacheSlotObservation &slot=observation.slots[index];
        if(recordCells(slot)==0||!slot.affinity.protectedAt(now, observation.affinityProtectionSeconds)
            ||hostOrder(index)>slot.affinity.order)
            return false;
        for(const CacheSlotObservation &other:observation.slots)
        {
            if(recordCells(other)>0&&(other.affinity.preferredTo(slot.affinity)
                ||(other.id<slot.id&&other.affinity.key==slot.affinity.key&&other.affinity.order==slot.affinity.order)))
                return false;
        }
        return true;
    };
    int oldest=-1, unprotected=-1, empty=-1, preferred=-1;
    for(size_t i=0; i<observation.slots.size(); ++i)
    {
        const CacheSlotObservation &slot=observation.slots[i];
        if(recordCells(slot)>0&&slot.affinity&&slot.affinity.key==preferredKey
            &&(preferred<0||slot.affinity.preferredTo(observation.slots[preferred].affinity)))
            preferred=static_cast<int>(i);
        if(slot.state!=CacheSlotObservation::State::Idle||!slot.record)
            continue;
        if(oldest<0||slot.lastUsed<observation.slots[oldest].lastUsed)
            oldest=static_cast<int>(i);
        if(protectedSlot(i))
            continue;
        if(empty<0&&slot.record->empty())
            empty=static_cast<int>(i);
        if(unprotected<0||slot.lastUsed<observation.slots[unprotected].lastUsed)
            unprotected=static_cast<int>(i);
    }
    const int replacement=empty>=0?empty:unprotected>=0?unprotected:oldest;
    const bool replacementProtected=replacement>=0&&protectedSlot(replacement);
    ReuseSelection selection(static_cast<int>(prompt.size()));
    ReuseDecision preferredDecision;
    for(size_t i=0; i<observation.slots.size(); ++i)
    {
        const CacheSlotObservation &slot=observation.slots[i];
        if(slot.state!=CacheSlotObservation::State::Idle||!slot.record)
            continue;
        const int shared=slot.adapters==adapters?textPrefixReuse(*slot.record, prompt):0;
        const ResumeState state{shared, slot.record->size(), slot.posMin,
            slot.draftInSync, slot.draftValid, false};
        const int usable=slot.posMax<0?0:resumableCells(observation.resume, state, slot.checkpoints.size(),
            [&slot](size_t j) -> const CacheCheckpointObservation & { return slot.checkpoints[j]; });
        if(static_cast<int>(i)==preferred&&hostOrder(i)<=slot.affinity.order&&usable>0)
            preferredDecision={ReuseSource::Resident, slot.id, static_cast<size_t>(usable)};
        const bool eligible=static_cast<int>(i)==replacement||(!replacementProtected&&!protectedSlot(i));
        selection.consider(slot.id, eligible, slot.record->size(), slot.promptCells, shared, usable, slot.lastUsed);
    }
    if(selection.replacement()<0)
    {
        result.reason="all_slots_busy";
        return;
    }
    if(!host.valid||!host.workspaceAvailable)
    {
        result.reason=host.valid?"host_workspace_pressure":"cache_changed";
        return;
    }
    result.hostRevision=host.revision;
    const ReuseDecision decision=preferredDecision.slot>=0?preferredDecision:
        selection.choose(host.capBytes>0, host.cells, host.named);
    result.status=CacheLookupResult::Status::Estimated;
    result.reason=decision.cells?"prefix_reusable":"cache_miss";
    result.source=decision.source==ReuseSource::Host?CacheLookupResult::Source::Host:
        decision.source==ReuseSource::Resident?CacheLookupResult::Source::Resident:CacheLookupResult::Source::None;
    result.slotId=decision.slot;
    result.estimatedReusableTokens=decision.cells;
    result.remainingPromptTokens=prompt.size()-decision.cells;
}

std::shared_ptr<const std::vector<int32_t>> PublishedTokenRecord::share(const std::vector<int32_t> &record)
{
    if(!m_value)
        m_value=std::make_shared<const std::vector<int32_t>>(record);
    return m_value;
}

void CacheObservationPublisher::store(CacheObservation observation)
{
    observation.incarnation=m_incarnation;
    observation.version=++m_version;
    observation.capturedAt=std::chrono::system_clock::now();
    observation.stopped=m_stopped;
    observation.transitioning=observation.transitioning||m_stopped;
    m_observation=std::make_shared<const CacheObservation>(std::move(observation));
}

void CacheObservationPublisher::publish(CacheObservation observation)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    store(std::move(observation));
}

void CacheObservationPublisher::invalidate(bool stopped)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_stopped=m_stopped||stopped;
    CacheObservation observation=m_observation?*m_observation:CacheObservation();
    observation.transitioning=true;
    store(std::move(observation));
}

std::shared_ptr<const CacheObservation> CacheObservationPublisher::read() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_observation;
}
} // namespace detail
} // namespace arbiterAI
