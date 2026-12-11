#include "arbiterAI/quietMode.h"

#include <spdlog/spdlog.h>

#include <fstream>

namespace arbiterAI
{

QuietMode::~QuietMode()
{
    stop();
}

bool QuietMode::parseConfig(const nlohmann::json &serverConfig, HostLockWatcherConfig &config)
{
    if(!serverConfig.is_object()||!serverConfig.contains("mastermind_quiet")
        ||!serverConfig["mastermind_quiet"].is_object())
        return false;

    const nlohmann::json &section=serverConfig["mastermind_quiet"];

    if(!section.value("enabled", false))
        return false;

    config=HostLockWatcherConfig();
    config.socketPath=section.value("socket", config.socketPath);
    config.pollInterval=std::chrono::milliseconds(section.value("poll_interval_ms", 1000));
    config.pauseOnPending=section.value("pause_on_pending", true);
    return true;
}

void QuietMode::apply(const nlohmann::json &serverConfig)
{
    HostLockWatcherConfig config;
    bool enabled=parseConfig(serverConfig, config);

    std::lock_guard<std::mutex> lock(m_mutex);

    if(m_watcher&&enabled&&config.socketPath==m_config.socketPath
        &&config.pollInterval==m_config.pollInterval&&config.pauseOnPending==m_config.pauseOnPending)
        return;
    if(!m_watcher&&!enabled)
        return;

    if(m_watcher)
    {
        m_watcher->stop();
        m_watcher.reset();
        if(!enabled)
            spdlog::info("[quiet-mode] mastermind_quiet disabled");
    }

    if(enabled)
    {
        m_config=config;
        m_watcher=std::make_unique<HostLockWatcher>(config);
        m_watcher->start();
    }
}

bool QuietMode::isWatching() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_watcher!=nullptr;
}

void QuietMode::watchConfigFile(const std::string &configPath, std::chrono::milliseconds interval)
{
    std::lock_guard<std::mutex> lock(m_fileMutex);

    if(m_fileRunning)
        return;

    std::error_code ec;
    m_configPath=configPath;
    m_fileInterval=interval;
    m_lastWrite=std::filesystem::last_write_time(configPath, ec);
    m_fileRunning=true;
    m_fileThread=std::thread(&QuietMode::fileLoop, this);
}

void QuietMode::stop()
{
    {
        std::lock_guard<std::mutex> lock(m_fileMutex);
        m_fileRunning=false;
    }
    m_fileCv.notify_all();

    if(m_fileThread.joinable())
        m_fileThread.join();

    std::lock_guard<std::mutex> lock(m_mutex);
    if(m_watcher)
    {
        m_watcher->stop();
        m_watcher.reset();
    }
}

void QuietMode::fileLoop()
{
    std::unique_lock<std::mutex> lock(m_fileMutex);

    while(true)
    {
        m_fileCv.wait_for(lock, m_fileInterval, [this]() { return !m_fileRunning; });
        if(!m_fileRunning)
            break;

        lock.unlock();
        reloadFile();
        lock.lock();
    }
}

void QuietMode::reloadFile()
{
    std::error_code ec;
    std::filesystem::file_time_type writeTime=std::filesystem::last_write_time(m_configPath, ec);

    if(ec||writeTime==m_lastWrite)
        return;

    std::ifstream file(m_configPath);
    nlohmann::json config=nlohmann::json::parse(file, nullptr, false, true);

    if(config.is_discarded())
    {
        // Possibly caught mid-write: retried every tick until it parses.
        if(writeTime!=m_badWrite)
            spdlog::warn("[quiet-mode] {} changed but is not valid JSON; keeping the current setting", m_configPath);
        m_badWrite=writeTime;
        return;
    }

    m_lastWrite=writeTime;
    apply(config);
}

} // namespace arbiterAI
