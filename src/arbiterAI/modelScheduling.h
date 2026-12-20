#ifndef _ARBITERAI_MODELSCHEDULING_H_
#define _ARBITERAI_MODELSCHEDULING_H_

#include <cstdint>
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
    EngineDemand(std::shared_ptr<ModelDemand> model, uint64_t capacity);
    SchedulingSnapshot snapshot() const;
    std::shared_ptr<SchedulingRequest> accept();

private:
    friend class SchedulingRequest;
    std::shared_ptr<ModelDemand> m_model;
    uint64_t m_capacity;
    uint64_t m_waiting=0;
    uint64_t m_busy=0;
};

/// Shared across scheduler and engine ownership; independent of scheduler IDs.
/// Destruction is a final safety net, but terminal paths release explicitly.
class SchedulingRequest {
public:
    static std::shared_ptr<SchedulingRequest> accept(const std::string &model);
    ~SchedulingRequest();
    bool handOff(const std::shared_ptr<EngineDemand> &engine);
    bool acquire();
    void cancelWaiting();
    void finish();
    bool libraryFinished() const;

private:
    friend class EngineDemand;
    explicit SchedulingRequest(std::shared_ptr<ModelDemand> model, std::shared_ptr<EngineDemand> engine=nullptr);
    enum class Phase { Early, Waiting, Running, Terminal };
    void removeLocked();
    std::shared_ptr<ModelDemand> m_model;
    std::shared_ptr<EngineDemand> m_engine;
    bool m_library;
    Phase m_phase=Phase::Early;
};

/// Weak registry: no request counts or engine history survive their owners.
std::shared_ptr<ModelDemand> modelDemand(const std::string &model);

} // namespace arbiterAI

#endif//_ARBITERAI_MODELSCHEDULING_H_
