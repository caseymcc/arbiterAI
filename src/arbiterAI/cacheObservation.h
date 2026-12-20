#ifndef _ARBITERAI_CACHEOBSERVATION_H_
#define _ARBITERAI_CACHEOBSERVATION_H_

#include "arbiterAI/cacheReusePolicy.h"
#include "arbiterAI/sessionCache.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace arbiterAI
{
struct CacheLookupResult;
namespace detail
{

/// Engine-private metadata, never a public cache inventory or llama memory view.
struct CacheCheckpointObservation {
    int cells=0;
    int posMin=0;
    int posMax=0;
};

struct CacheSlotObservation {
    enum class State { Idle, Prefill, Generating };
    int id=0;
    State state=State::Idle;
    uint64_t jobId=0;
    int tokens=0;
    size_t recordCells=0;
    SessionCache::Affinity affinity;
    std::shared_ptr<const std::vector<int32_t>> record;
    int promptCells=0;
    bool text=false;
    std::vector<SessionCache::Adapter> adapters;
    bool draftInSync=false;
    bool draftValid=false;
    int posMin=0;
    int posMax=-1;
    std::vector<CacheCheckpointObservation> checkpoints;
    std::chrono::steady_clock::time_point lastUsed;
};

struct CacheObservation {
    std::string incarnation;
    uint64_t version=0;
    std::chrono::system_clock::time_point capturedAt;
    bool transitioning=false;
    bool stopped=false;
    int slotContext=0;
    ResumePolicy resume;
    int affinityProtectionSeconds=0;
    SessionCache::Clock affinityNow=[]() { return std::chrono::steady_clock::now(); };
    std::vector<CacheSlotObservation> slots;
};

/// Applies the shared generation policy to metadata only, including zero/unknown semantics.
void estimateCacheObservation(const CacheObservation &observation, const std::vector<int32_t> &prompt,
    const std::vector<SessionCache::Adapter> &adapters, bool cachePrompt,
    const SessionCache::Observation &host, CacheLookupResult &result, std::string_view preferredKey={});

/// A slot invalidates this only when its record changes, never per decode/poll.
class PublishedTokenRecord {
public:
    std::shared_ptr<const std::vector<int32_t>> share(const std::vector<int32_t> &record);
    void invalidate() { m_value.reset(); }
private:
    std::shared_ptr<const std::vector<int32_t>> m_value;
};

/// The writer captures on the engine thread, under its GPU lock. Readers only
/// copy a shared pointer, never access llama memory or wait for exclusive work.
/// stop invalidation is terminal, including if it races an in-flight publication.
class CacheObservationPublisher {
public:
    CacheObservationPublisher();
    void publish(CacheObservation observation);
    void invalidate(bool stopped=false);
    std::shared_ptr<const CacheObservation> read() const;
private:
    void store(CacheObservation observation);
    const std::string m_incarnation;
    mutable std::mutex m_mutex;
    uint64_t m_version=0;
    bool m_stopped=false;
    std::shared_ptr<const CacheObservation> m_observation;
};

} // namespace detail
} // namespace arbiterAI
#endif
