#include "arbiterAI/modelScheduling.h"

#include <map>

namespace arbiterAI
{

// Lock order: runtime/scheduler/engine queue locks may precede this mutex.
// Accounting never calls back into them, nor holds its mutex during callbacks,
// decode, tokenization, or serialization. Every counter transition and snapshot
// for a model uses this one mutex, including handoff and slot acquisition.
struct ModelDemand {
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

EngineDemand::EngineDemand(std::shared_ptr<ModelDemand> model, uint64_t capacity):
    m_model(model?std::move(model):std::make_shared<ModelDemand>()), m_capacity(capacity)
{
}

SchedulingSnapshot EngineDemand::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    SchedulingSnapshot result;
    result.capacity=m_capacity;
    result.busySlots=m_busy;
    result.waitingRequests=m_model->early+m_waiting;
    return result;
}

SchedulingRequest::SchedulingRequest(std::shared_ptr<ModelDemand> model, std::shared_ptr<EngineDemand> engine):
    m_model(std::move(model)), m_engine(std::move(engine)), m_library(m_engine!=nullptr)
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    if(m_engine)
    {
        ++m_engine->m_waiting;
        m_phase=Phase::Waiting;
    }
    else
        ++m_model->early;
}

std::shared_ptr<SchedulingRequest> SchedulingRequest::accept(const std::string &model)
{
    return std::shared_ptr<SchedulingRequest>(new SchedulingRequest(modelDemand(model)));
}

std::shared_ptr<SchedulingRequest> EngineDemand::accept()
{
    // Direct library requests never enter the scheduler's early stages.
    return std::shared_ptr<SchedulingRequest>(new SchedulingRequest(m_model, shared_from_this()));
}

SchedulingRequest::~SchedulingRequest()
{
    finish();
}

bool SchedulingRequest::handOff(const std::shared_ptr<EngineDemand> &engine)
{
    if(engine->m_model!=m_model)
        return false;
    std::lock_guard<std::mutex> lock(m_model->mutex);
    if(m_phase!=Phase::Early)
        return false;
    --m_model->early;
    m_engine=engine;
    ++m_engine->m_waiting;
    m_phase=Phase::Waiting;
    return true;
}

bool SchedulingRequest::acquire()
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    if(m_phase!=Phase::Waiting)
        return false;
    --m_engine->m_waiting;
    ++m_engine->m_busy;
    m_phase=Phase::Running;
    return true;
}

void SchedulingRequest::removeLocked()
{
    switch(m_phase)
    {
        case Phase::Early: --m_model->early; break;
        case Phase::Waiting: --m_engine->m_waiting; break;
        case Phase::Running: --m_engine->m_busy; break;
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

void SchedulingRequest::finish()
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    removeLocked();
}

bool SchedulingRequest::libraryFinished() const
{
    std::lock_guard<std::mutex> lock(m_model->mutex);
    return m_library&&m_phase==Phase::Terminal;
}

} // namespace arbiterAI
