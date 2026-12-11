#ifndef _ARBITERAI_HOSTLOCKWATCHER_H_
#define _ARBITERAI_HOSTLOCKWATCHER_H_

#include "arbiterAI/arbiterAI.h"

#include <nlohmann/json.hpp>

#include <string>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <chrono>

namespace arbiterAI
{

/// Quiet-mode state read from a master-mind worker's lock_status.
struct QuietLockState {
    bool held=false;
    bool pending=false;
    std::string label;      // who holds (or, if not held, first waits for) quiet mode
};

struct HostLockWatcherConfig {
    /// master-mind worker host lock socket (worker.yaml `host_lock_socket`).
    std::string socketPath="/run/mastermind/locks.sock";
    std::chrono::milliseconds pollInterval{1000};
    /// Pause as soon as quiet mode is requested, not only once granted, so
    /// the host is already idle when the perf run starts.
    bool pauseOnPending=true;
};

/// Polls a master-mind worker's host lock socket and closes the ComputeGate
/// while the host is in (or about to enter) quiet mode. Other locks (gpu,
/// mem_gb, ...) are ignored. If the socket can't be reached the gate is left
/// open, so a stopped worker never stalls inference.
class HostLockWatcher {
public:
    explicit HostLockWatcher(const HostLockWatcherConfig &config);
    ~HostLockWatcher();

    HostLockWatcher(const HostLockWatcher &)=delete;
    HostLockWatcher &operator=(const HostLockWatcher &)=delete;

    /// Polls once before returning, then keeps polling on a thread.
    void start();
    void stop();

    /// One lock_status round trip on the socket. status receives the
    /// response's "result" object.
    static ErrorCode queryLockStatus(const std::string &socketPath, nlohmann::json &status,
        std::string &error, std::chrono::milliseconds timeout=std::chrono::milliseconds(2000));

    /// Quiet-mode state from a lock_status result (resources of kind "quiet").
    static QuietLockState parseQuietState(const nlohmann::json &status);

private:
    void run();
    void pollOnce();
    void setClosed(bool closed, const std::string &reason);

    HostLockWatcherConfig m_config;

    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_running=false;

    bool m_closedGate=false;
    bool m_reachable=true;
};

} // namespace arbiterAI

#endif//_ARBITERAI_HOSTLOCKWATCHER_H_
