#ifndef _ARBITERAI_QUIETMODE_H_
#define _ARBITERAI_QUIETMODE_H_

#include "arbiterAI/hostLockWatcher.h"

#include <nlohmann/json.hpp>

#include <string>
#include <memory>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <filesystem>

namespace arbiterAI
{

/// Owns the HostLockWatcher for the `mastermind_quiet` section of a server
/// config, and can follow the config file so the section takes effect
/// without a restart.
class QuietMode {
public:
    QuietMode()=default;
    ~QuietMode();

    QuietMode(const QuietMode &)=delete;
    QuietMode &operator=(const QuietMode &)=delete;

    /// Parse `mastermind_quiet` from a server config. Returns false when the
    /// section is absent or disabled.
    static bool parseConfig(const nlohmann::json &serverConfig, HostLockWatcherConfig &config);

    /// Start, stop or reconfigure the watcher to match serverConfig. A change
    /// to a running watcher restarts it; an unchanged section is a no-op.
    /// When this returns, the ComputeGate reflects the host's quiet state.
    void apply(const nlohmann::json &serverConfig);

    /// Re-read configPath whenever its modification time changes and apply it.
    void watchConfigFile(const std::string &configPath,
        std::chrono::milliseconds interval=std::chrono::milliseconds(2000));

    /// Stop following the file and stop the watcher (the gate is reopened).
    void stop();

    bool isWatching() const;

private:
    void fileLoop();
    void reloadFile();

    mutable std::mutex m_mutex;
    std::unique_ptr<HostLockWatcher> m_watcher;
    HostLockWatcherConfig m_config;

    std::mutex m_fileMutex;
    std::condition_variable m_fileCv;
    std::thread m_fileThread;
    bool m_fileRunning=false;
    std::string m_configPath;
    std::chrono::milliseconds m_fileInterval{2000};
    std::filesystem::file_time_type m_lastWrite{};
    std::filesystem::file_time_type m_badWrite{};
};

} // namespace arbiterAI

#endif//_ARBITERAI_QUIETMODE_H_
