#ifndef _ARBITERAI_COMPUTEGATE_H_
#define _ARBITERAI_COMPUTEGATE_H_

#include <string>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <chrono>
#include <cstdint>
#include <utility>

namespace arbiterAI
{

/// Host-wide switch that holds local compute (inference, model loads for a
/// request) while something else needs the machine quiet. Loaded models stay
/// resident; only work that would use the CPU/GPU waits. Open by default.
class ComputeGate {
public:
    static ComputeGate &instance();

    /// Hold compute. Work already running pauses at its next check point.
    void close(const std::string &reason);

    /// Release compute; waiters resume.
    void open();

    bool isClosed() const;
    /// Every open->closed transition changes the epoch, including pauses
    /// entirely between two engine steps or telemetry polls.
    std::pair<bool, uint64_t> observation() const;

    /// Why the gate is closed (empty when open).
    std::string reason() const;

    /// When the gate was last closed (only meaningful while closed).
    std::chrono::system_clock::time_point closedSince() const;

    /// Block while the gate is closed. shouldStop is polled every tick and
    /// onWaiting is called once per tick while waiting (e.g. a keepalive).
    /// Returns true once the gate is open, false if shouldStop returned true.
    bool waitOpen(const std::function<bool()> &shouldStop=nullptr,
        const std::function<void()> &onWaiting=nullptr,
        std::chrono::milliseconds tick=std::chrono::milliseconds(1000));

private:
    ComputeGate()=default;

    ComputeGate(const ComputeGate &)=delete;
    ComputeGate &operator=(const ComputeGate &)=delete;

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_closed=false;
    uint64_t m_epoch=0;
    std::string m_reason;
    std::chrono::system_clock::time_point m_closedSince;
};

} // namespace arbiterAI

#endif//_ARBITERAI_COMPUTEGATE_H_
