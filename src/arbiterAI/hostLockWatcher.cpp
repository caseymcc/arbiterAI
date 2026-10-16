#include "arbiterAI/hostLockWatcher.h"
#include "arbiterAI/computeGate.h"

#include <spdlog/spdlog.h>

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace arbiterAI
{

HostLockWatcher::HostLockWatcher(const HostLockWatcherConfig &config)
    :m_config(config)
{
    if(m_config.pollInterval<std::chrono::milliseconds(100))
        m_config.pollInterval=std::chrono::milliseconds(100);
}

HostLockWatcher::~HostLockWatcher()
{
    stop();
}

void HostLockWatcher::start()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        if(m_running)
            return;
        m_running=true;
    }
    spdlog::info("[host-locks] watching master-mind quiet mode on {} (every {}ms, pause on pending: {})",
        m_config.socketPath, m_config.pollInterval.count(), m_config.pauseOnPending);

    // First poll before returning, so the gate already reflects the host when
    // the caller goes on (e.g. to load startup models).
    pollOnce();
    m_thread=std::thread(&HostLockWatcher::run, this);
}

void HostLockWatcher::stop()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        if(!m_running)
            return;
        m_running=false;
    }
    m_cv.notify_all();

    if(m_thread.joinable())
        m_thread.join();

    setClosed(false, "");
}

void HostLockWatcher::run()
{
    std::unique_lock<std::mutex> lock(m_mutex);

    while(true)
    {
        m_cv.wait_for(lock, m_config.pollInterval, [this]() { return !m_running; });
        if(!m_running)
            break;

        lock.unlock();
        pollOnce();
        lock.lock();
    }
}

void HostLockWatcher::pollOnce()
{
    nlohmann::json status;
    std::string error;

    if(queryLockStatus(m_config.socketPath, status, error)!=ErrorCode::Success)
    {
        if(m_reachable)
        {
            spdlog::warn("[host-locks] cannot read lock status from {}: {} (inference not held)",
                m_config.socketPath, error);
            m_reachable=false;
        }
        setClosed(false, "");
        return;
    }

    if(!m_reachable)
    {
        spdlog::info("[host-locks] lock status available again on {}", m_config.socketPath);
        m_reachable=true;
    }

    QuietLockState quiet=parseQuietState(status);
    std::string who=quiet.label.empty()?"":" ("+quiet.label+")";

    if(quiet.held)
        setClosed(true, "master-mind quiet mode"+who);
    else if(quiet.pending&&m_config.pauseOnPending)
        setClosed(true, "master-mind quiet mode requested"+who);
    else
        setClosed(false, "");
}

void HostLockWatcher::setClosed(bool closed, const std::string &reason)
{
    if(closed)
    {
        ComputeGate::instance().close(reason);
        m_closedGate=true;
    }
    else if(m_closedGate)
    {
        ComputeGate::instance().open();
        m_closedGate=false;
    }
}

ErrorCode HostLockWatcher::queryLockStatus(const std::string &socketPath, nlohmann::json &status,
    std::string &error, std::chrono::milliseconds timeout)
{
    sockaddr_un addr{};

    if(socketPath.size()>=sizeof(addr.sun_path))
    {
        error="socket path too long";
        return ErrorCode::InvalidRequest;
    }
    addr.sun_family=AF_UNIX;
    std::strncpy(addr.sun_path, socketPath.c_str(), sizeof(addr.sun_path)-1);

    int fd=::socket(AF_UNIX, SOCK_STREAM|SOCK_CLOEXEC, 0);
    if(fd<0)
    {
        error=std::strerror(errno);
        return ErrorCode::NetworkError;
    }

    timeval tv{};
    tv.tv_sec=static_cast<time_t>(timeout.count()/1000);
    tv.tv_usec=static_cast<suseconds_t>((timeout.count()%1000)*1000);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if(::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr))<0)
    {
        error=std::strerror(errno);
        ::close(fd);
        return ErrorCode::NetworkError;
    }

    std::string request="{\"id\": 1, \"method\": \"lock_status\", \"params\": {}}\n";
    size_t sent=0;

    while(sent<request.size())
    {
        ssize_t n=::send(fd, request.data()+sent, request.size()-sent, MSG_NOSIGNAL);
        if(n<0)
        {
            if(errno==EINTR)
                continue;
            error=std::strerror(errno);
            ::close(fd);
            return ErrorCode::NetworkError;
        }
        sent+=static_cast<size_t>(n);
    }

    std::string line;
    char buffer[4096];

    while(line.find('\n')==std::string::npos)
    {
        ssize_t n=::recv(fd, buffer, sizeof(buffer), 0);
        if(n<0)
        {
            if(errno==EINTR)
                continue;
            error=(errno==EAGAIN||errno==EWOULDBLOCK)?"timed out":std::strerror(errno);
            ::close(fd);
            return ErrorCode::NetworkError;
        }
        if(n==0)
            break;
        line.append(buffer, static_cast<size_t>(n));
    }
    ::close(fd);

    line=line.substr(0, line.find('\n'));
    nlohmann::json response=nlohmann::json::parse(line, nullptr, false);

    if(response.is_discarded()||!response.is_object())
    {
        error="malformed response";
        return ErrorCode::InvalidResponse;
    }
    if(response.contains("error"))
    {
        error=response["error"].is_string()?response["error"].get<std::string>():response["error"].dump();
        return ErrorCode::InvalidResponse;
    }
    if(!response.contains("result")||!response["result"].is_object())
    {
        error="response has no result";
        return ErrorCode::InvalidResponse;
    }

    status=response["result"];
    return ErrorCode::Success;
}

QuietLockState HostLockWatcher::parseQuietState(const nlohmann::json &status)
{
    QuietLockState state;

    if(!status.contains("resources")||!status["resources"].is_array())
        return state;

    for(const nlohmann::json &resource:status["resources"])
    {
        if(!resource.is_object()||resource.value("kind", "")!="quiet")
            continue;

        if(resource.contains("holders")&&resource["holders"].is_array()&&!resource["holders"].empty())
        {
            state.held=true;
            state.label=resource["holders"][0].value("label", "");
        }
        if(resource.contains("waiters")&&resource["waiters"].is_array()&&!resource["waiters"].empty())
        {
            state.pending=true;
            if(!state.held)
                state.label=resource["waiters"][0].value("label", "");
        }
    }
    return state;
}

} // namespace arbiterAI
