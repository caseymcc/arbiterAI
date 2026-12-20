#include "arbiterAI/modelScheduling.h"
#include "arbiterAI/computeGate.h"

#include <map>
#include <algorithm>
#include <cmath>
#include <queue>

namespace arbiterAI
{

namespace
{

// Leaf lock after ModelDemand::mutex; never calls back into model/engine locks.
// Conservatively treat every local engine as sharing compute, including CPU ones.
struct SharedExecution {
    std::mutex mutex;
    uint64_t engines=0;
    uint64_t exclusive=0;
    uint64_t epoch=0;
};
SharedExecution sharedExecution;

} // namespace

struct ModelDemand {
    // Lock order: runtime/scheduler/engine queue -> model -> shared execution
    // -> ComputeGate observation. Gate callbacks run with its mutex released.
    // No accounting operation takes earlier locks or invokes client callbacks.
    std::mutex mutex;
    uint64_t early=0;
};

std::shared_ptr<ModelDemand> modelDemand(const std::string &model)
{
    static std::mutex mutex;
    static std::map<std::string, std::weak_ptr<ModelDemand>> models;
    std::lock_guard<std::mutex> lock(mutex);
    std::shared_ptr<ModelDemand> demand=models[model].lock();
    if(!demand)
    {
        demand=std::make_shared<ModelDemand>();
        models[model]=demand;
    }
    return demand;
}

EngineDemand::EngineDemand(std::shared_ptr<ModelDemand> model, uint64_t capacity, Now now):
    m_model(model?std::move(model):std::make_shared<ModelDemand>()), m_capacity(capacity), m_now(std::move(now))
{
}

SchedulingSnapshot EngineDemand::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    std::lock_guard<std::mutex> sharedLock(sharedExecution.mutex);
    SchedulingSnapshot result;
    result.capacity=m_capacity;
    result.busySlots=m_busy;
    result.waitingRequests=m_model->early+m_waiting;
    const std::pair<bool, uint64_t> gate=ComputeGate::instance().observation();
    if(m_stopped||gate.first||m_exclusive||m_computeBlocked||sharedExecution.exclusive
        ||sharedExecution.engines>(m_busy?1u:0u)||m_busy>m_capacity||!m_capacity)
        return result;
    // Earlier scheduler work has no known execution-arrival order and is not simulated.
    if(m_capacity-m_busy>m_waiting)
    {
        result.estimatedWaitMs=0;
        return result;
    }
    // Bound polling work as well as retained history. Unknown is never rounded to zero.
    if(m_waiting>256||m_profile.empty())
        return result;
    for(const SchedulingRequest *request:m_execution)
        if(request->m_profile!=m_profile)
            return result;
    for(const SchedulingRequest *request:m_active)
        if(request->m_profile!=m_profile||request->m_epoch!=m_epoch||request->m_incomparableAtStart
            ||request->m_pause!=gate.second
            ||request->m_shared!=sharedExecution.epoch)
            return result;

    const Clock::time_point now=m_now();
    const uint64_t peak=std::min(m_capacity, m_busy+m_waiting+1);
    double total=0.0;
    size_t samples=0;
    for(const Sample &sample:m_history)
    {
        if(sample.peak==peak&&sample.pause==gate.second&&sample.shared==sharedExecution.epoch
            &&now>=sample.ended&&now-sample.ended<=std::chrono::seconds(60))
        {
            total+=sample.durationMs;
            ++samples;
        }
    }
    if(samples<3)
        return result;
    const double mean=total/samples;
    if(!std::isfinite(mean)||mean<=0.0)
        return result;
    // Same engine capacity and peak batch occupancy as the historical cohort.
    // The residual floor avoids asserting that an overdue busy slot is free.
    std::priority_queue<double, std::vector<double>, std::greater<double>> available;
    for(uint64_t i=m_busy; i<m_capacity; ++i)
        available.push(0.0);
    for(const SchedulingRequest *request:m_active)
    {
        const double age=std::chrono::duration<double, std::milli>(now-request->m_started).count();
        available.push(std::max({1.0, mean/4.0, mean-std::max(0.0, age)}));
    }
    // Comparable jobs have equal priority and service cost, so queue reordering
    // cannot change these availability times. Selected, not-yet-started jobs remain included.
    for(const SchedulingRequest *request:m_execution)
    {
        (void)request;
        const double next=available.top()+mean;
        available.pop();
        available.push(next);
    }
    const double wait=std::ceil(available.top());
    // A deliberately conservative range check also avoids floating->integer overflow.
    if(std::isfinite(wait)&&wait>=0.0&&wait<static_cast<double>(INT64_MAX))
        result.estimatedWaitMs=static_cast<uint64_t>(wait);
    return result;
}

void EngineDemand::invalidateLocked()
{
    ++m_epoch;
    m_history.clear();
}

void EngineDemand::invalidate()
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    invalidateLocked();
    // Waiting profiles were captured under the old execution settings. Do not
    // let acquisition stamp them with the new epoch and rebuild usable history.
    for(SchedulingRequest *request:m_execution)
        request->m_profile.clear();
}

void EngineDemand::profileLocked(const std::string &profile)
{
    if(m_profile!=profile||profile.empty())
        invalidateLocked();
    m_profile=profile;
}

void EngineDemand::beginExclusive()
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    std::lock_guard<std::mutex> sharedLock(sharedExecution.mutex);
    ++m_exclusive;
    ++sharedExecution.exclusive;
    ++sharedExecution.epoch;
    invalidateLocked();
}

void EngineDemand::endExclusive()
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    std::lock_guard<std::mutex> sharedLock(sharedExecution.mutex);
    --m_exclusive;
    --sharedExecution.exclusive;
}

void EngineDemand::computeBlocked(bool blocked)
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    m_computeBlocked=blocked;
    if(blocked)
        invalidateLocked();
}

void EngineDemand::stop()
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    m_stopped=true;
    invalidateLocked();
}

SchedulingRequest::SchedulingRequest(std::shared_ptr<ModelDemand> model, std::shared_ptr<EngineDemand> engine,
    const std::string &profile):
    m_model(std::move(model)), m_engine(std::move(engine)), m_library(m_engine!=nullptr), m_profile(profile)
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    if(m_engine)
    {
        m_engine->profileLocked(profile);
        ++m_engine->m_waiting;
        m_position=m_engine->m_execution.insert(m_engine->m_execution.end(), this);
        m_phase=Phase::Waiting;
    }
    else
        ++m_model->early;
}

std::shared_ptr<SchedulingRequest> SchedulingRequest::accept(const std::string &model)
{
    return std::shared_ptr<SchedulingRequest>(new SchedulingRequest(modelDemand(model)));
}

std::shared_ptr<SchedulingRequest> EngineDemand::accept(const std::string &profile)
{
    // Direct library requests never enter the scheduler's early stages.
    return std::shared_ptr<SchedulingRequest>(new SchedulingRequest(m_model, shared_from_this(), profile));
}

SchedulingRequest::~SchedulingRequest()
{
    finish();
}

bool SchedulingRequest::handOff(const std::shared_ptr<EngineDemand> &engine, const std::string &profile)
{
    if(engine->m_model!=m_model)
        return false;
    std::lock_guard<std::mutex> lock(m_model->mutex);
    if(m_phase!=Phase::Early)
        return false;
    --m_model->early;
    m_engine=engine;
    m_profile=profile;
    m_engine->profileLocked(profile);
    m_position=m_engine->m_execution.insert(m_engine->m_execution.end(), this);
    ++m_engine->m_waiting;
    m_phase=Phase::Waiting;
    return true;
}

bool SchedulingRequest::acquire()
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    if(m_phase!=Phase::Waiting)
        return false;
    std::lock_guard<std::mutex> sharedLock(sharedExecution.mutex);
    if(!m_engine->m_busy)
    {
        if(sharedExecution.engines)
            ++sharedExecution.epoch;
        ++sharedExecution.engines;
    }
    --m_engine->m_waiting;
    ++m_engine->m_busy;
    m_engine->m_active.splice(m_engine->m_active.end(), m_engine->m_execution, m_position);
    m_started=m_engine->m_now();
    m_epoch=m_engine->m_epoch;
    const std::pair<bool, uint64_t> gate=ComputeGate::instance().observation();
    m_pause=gate.second;
    m_shared=sharedExecution.epoch;
    m_incomparableAtStart=gate.first||sharedExecution.engines>1||sharedExecution.exclusive>0;
    for(SchedulingRequest *request:m_engine->m_active)
    {
        request->m_peak=std::max(request->m_peak, m_engine->m_busy);
        if(request!=this&&(request->m_profile!=m_profile||request->m_epoch!=m_epoch))
            m_incomparableAtStart=true;
    }
    m_phase=Phase::Running;
    return true;
}

void SchedulingRequest::removeLocked()
{
    switch(m_phase)
    {
        case Phase::Early: --m_model->early; break;
        case Phase::Waiting:
            --m_engine->m_waiting;
            m_engine->m_execution.erase(m_position);
            break;
        case Phase::Running:
        {
            std::lock_guard<std::mutex> sharedLock(sharedExecution.mutex);
            if(!--m_engine->m_busy)
                --sharedExecution.engines;
            m_engine->m_active.erase(m_position);
            break;
        }
        case Phase::Terminal: break;
    }
    m_phase=Phase::Terminal;
}

void SchedulingRequest::cancelWaiting()
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    if(m_phase!=Phase::Running)
        removeLocked();
}

void SchedulingRequest::finish(bool successful)
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    if(successful&&m_phase==Phase::Running&&!m_incomparableAtStart&&!m_profile.empty()
        &&m_profile==m_engine->m_profile
        &&m_epoch==m_engine->m_epoch&&!m_engine->m_stopped&&!m_engine->m_exclusive&&!m_engine->m_computeBlocked)
    {
        std::lock_guard<std::mutex> sharedLock(sharedExecution.mutex);
        const std::pair<bool, uint64_t> gate=ComputeGate::instance().observation();
        const EngineDemand::Clock::time_point now=m_engine->m_now();
        const double duration=std::chrono::duration<double, std::milli>(now-m_started).count();
        if(!gate.first&&m_pause==gate.second&&m_shared==sharedExecution.epoch
            &&sharedExecution.engines==1&&!sharedExecution.exclusive&&std::isfinite(duration)&&duration>0.0)
        {
            m_engine->m_history.push_back({now, duration, m_peak, m_pause, m_shared});
            if(m_engine->m_history.size()>32)
                m_engine->m_history.pop_front();
        }
    }
    removeLocked();
}

bool SchedulingRequest::libraryFinished() const
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    return m_library&&m_phase==Phase::Terminal;
}

} // namespace arbiterAI
