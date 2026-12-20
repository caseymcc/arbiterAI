#include "arbiterAI/computeGate.h"

#include <spdlog/spdlog.h>

namespace arbiterAI
{

ComputeGate &ComputeGate::instance()
{
    static ComputeGate gate;
    return gate;
}

void ComputeGate::close(const std::string &reason)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    if(m_closed)
    {
        m_reason=reason;
        return;
    }

    m_closed=true;
    ++m_epoch;
    m_reason=reason;
    m_closedSince=std::chrono::system_clock::now();
    spdlog::info("[compute-gate] compute paused: {}", reason);
}

void ComputeGate::open()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        if(!m_closed)
            return;

        double pausedS=std::chrono::duration<double>(std::chrono::system_clock::now()-m_closedSince).count();
        spdlog::info("[compute-gate] compute resumed after {:.1f}s", pausedS);
        m_closed=false;
        m_reason.clear();
    }
    m_cv.notify_all();
}

bool ComputeGate::isClosed() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_closed;
}

std::pair<bool, uint64_t> ComputeGate::observation() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return {m_closed, m_epoch};
}

std::string ComputeGate::reason() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_reason;
}

std::chrono::system_clock::time_point ComputeGate::closedSince() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_closedSince;
}

bool ComputeGate::waitOpen(const std::function<bool()> &shouldStop,
    const std::function<void()> &onWaiting,
    std::chrono::milliseconds tick)
{
    std::unique_lock<std::mutex> lock(m_mutex);

    while(m_closed)
    {
        if(shouldStop)
        {
            lock.unlock();
            bool stop=shouldStop();
            lock.lock();

            if(stop)
                return false;
            if(!m_closed)
                break;
        }

        if(onWaiting)
        {
            lock.unlock();
            onWaiting();
            lock.lock();
        }

        m_cv.wait_for(lock, tick, [this]() { return !m_closed; });
    }
    return true;
}

} // namespace arbiterAI
