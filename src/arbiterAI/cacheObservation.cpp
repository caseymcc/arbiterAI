#include "arbiterAI/cacheObservation.h"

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
