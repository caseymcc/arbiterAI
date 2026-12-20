#ifndef _ARBITERAI_MODELSCHEDULING_H_
#define _ARBITERAI_MODELSCHEDULING_H_

#include <cstdint>
#include <chrono>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace arbiterAI
{

/// One coherent observation; contains no live engine or scheduler handles.
struct SchedulingSnapshot {
    uint64_t capacity=0;
    uint64_t busySlots=0;
    uint64_t waitingRequests=0;
    std::optional<uint64_t> estimatedWaitMs;
};

struct ModelDemand;
class SchedulingRequest;

/// Accounting for one engine generation. Earlier scheduler work belongs to
/// the model, while submitted/running work belongs to this specific engine.
class EngineDemand : public std::enable_shared_from_this<EngineDemand> {
public:
    using Clock=std::chrono::steady_clock;
    using Now=std::function<Clock::time_point()>;
    EngineDemand(std::shared_ptr<ModelDemand> model, uint64_t capacity, Now now=Clock::now);
    SchedulingSnapshot snapshot() const;
    std::shared_ptr<SchedulingRequest> accept(const std::string &profile="");
    /// Includes queued and in-flight exclusive work. No queue/compute lock is taken.
    void beginExclusive();
    void endExclusive();
    void stop();
    /// Live setting changes invalidate history, waiting profiles and in-flight samples.
    void invalidate();
    /// An unmodelled compute-lock wait invalidates history and active samples.
    void computeBlocked(bool blocked);

private:
    friend class SchedulingRequest;
    void invalidateLocked();
    void profileLocked(const std::string &profile);
    struct Sample {
        Clock::time_point ended;
        double durationMs;
        uint64_t peak;
        uint64_t pause;
        uint64_t shared;
    };
    std::shared_ptr<ModelDemand> m_model;
    uint64_t m_capacity;
    uint64_t m_waiting=0;
    uint64_t m_busy=0;
    Now m_now;
    std::list<SchedulingRequest *> m_execution;
    std::list<SchedulingRequest *> m_active;
    std::deque<Sample> m_history;
    std::string m_profile;
    uint64_t m_epoch=0;
    uint64_t m_exclusive=0;
    bool m_computeBlocked=false;
    bool m_stopped=false;
};

/// Shared across scheduler and engine ownership; independent of scheduler IDs.
/// Destruction is a final safety net, but terminal paths release explicitly.
class SchedulingRequest {
public:
    static std::shared_ptr<SchedulingRequest> accept(const std::string &model);
    ~SchedulingRequest();
    bool handOff(const std::shared_ptr<EngineDemand> &engine, const std::string &profile="");
    bool acquire();
    void cancelWaiting();
    void finish(bool successful=false);
    bool libraryFinished() const;

private:
    friend class EngineDemand;
    explicit SchedulingRequest(std::shared_ptr<ModelDemand> model, std::shared_ptr<EngineDemand> engine=nullptr,
        const std::string &profile="");
    enum class Phase { Early, Waiting, Running, Terminal };
    void removeLocked();
    std::shared_ptr<ModelDemand> m_model;
    std::shared_ptr<EngineDemand> m_engine;
    bool m_library;
    Phase m_phase=Phase::Early;
    std::string m_profile;
    std::list<SchedulingRequest *>::iterator m_position;
    EngineDemand::Clock::time_point m_started;
    uint64_t m_epoch=0;
    uint64_t m_pause=0;
    uint64_t m_shared=0;
    uint64_t m_peak=0;
    bool m_incomparableAtStart=false;
};

/// Weak registry: no request counts or engine history survive their owners.
std::shared_ptr<ModelDemand> modelDemand(const std::string &model);

} // namespace arbiterAI

#endif//_ARBITERAI_MODELSCHEDULING_H_
