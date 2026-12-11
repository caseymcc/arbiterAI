#include <gtest/gtest.h>

#include "arbiterAI/computeGate.h"
#include "arbiterAI/hostLockWatcher.h"
#include "arbiterAI/quietMode.h"

#include <nlohmann/json.hpp>

#include <sys/socket.h>
#include <sys/un.h>
#include <poll.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace arbiterAI
{

namespace
{

nlohmann::json lockStatus(bool quietHeld, bool quietWaiting)
{
    nlohmann::json quiet={
        {"name", "quiet"}, {"kind", "quiet"}, {"capacity", nullptr}, {"used", quietHeld?1:0},
        {"holders", nlohmann::json::array()}, {"waiters", nlohmann::json::array()}, {"blocked_by", ""}
    };
    if(quietHeld)
        quiet["holders"].push_back({{"lease", "abc"}, {"run_id", 7}, {"amount", 1}, {"since", 1.0},
            {"scope", "command"}, {"label", "perf run"}});
    if(quietWaiting)
        quiet["waiters"].push_back({{"run_id", 8}, {"amount", 1}, {"since", 2.0}, {"priority", 0},
            {"label", "next perf run"}});

    nlohmann::json gpu={
        {"name", "gpu"}, {"kind", "pool"}, {"capacity", 4}, {"used", 2},
        {"holders", {{{"lease", "def"}, {"run_id", 3}, {"amount", 2}, {"since", 1.0}, {"scope", "run"}, {"label", ""}}}},
        {"waiters", {{{"run_id", 4}, {"amount", 4}, {"since", 1.0}, {"priority", 0}, {"label", ""}}}},
        {"blocked_by", "gpu: 2/4 in use"}
    };
    return {{"resources", {gpu, quiet}}};
}

// Answers lock_status like a master-mind worker's host lock socket.
class FakeLockSocket {
public:
    FakeLockSocket()
    {
        m_path=(std::filesystem::temp_directory_path()/
            ("arbiterai-locks-"+std::to_string(::getpid())+"-"+std::to_string(s_counter++)+".sock")).string();
        std::filesystem::remove(m_path);

        m_fd=::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un addr{};
        addr.sun_family=AF_UNIX;
        std::strncpy(addr.sun_path, m_path.c_str(), sizeof(addr.sun_path)-1);
        ::bind(m_fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
        ::listen(m_fd, 8);

        m_thread=std::thread([this]() { serve(); });
    }

    ~FakeLockSocket()
    {
        m_running=false;
        m_thread.join();
        ::close(m_fd);
        std::filesystem::remove(m_path);
    }

    void setResponse(const nlohmann::json &response)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_response=response;
    }

    const std::string &path() const { return m_path; }

private:
    void serve()
    {
        while(m_running)
        {
            pollfd pfd{m_fd, POLLIN, 0};
            if(::poll(&pfd, 1, 50)<=0)
                continue;

            int client=::accept(m_fd, nullptr, nullptr);
            if(client<0)
                continue;

            std::string line;
            char buffer[512];
            while(line.find('\n')==std::string::npos)
            {
                ssize_t n=::recv(client, buffer, sizeof(buffer), 0);
                if(n<=0)
                    break;
                line.append(buffer, static_cast<size_t>(n));
            }

            std::string reply;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                reply=m_response.dump()+"\n";
            }
            ::send(client, reply.data(), reply.size(), MSG_NOSIGNAL);
            ::close(client);
        }
    }

    static inline std::atomic<int> s_counter{0};

    std::string m_path;
    int m_fd=-1;
    std::thread m_thread;
    std::atomic<bool> m_running{true};
    std::mutex m_mutex;
    nlohmann::json m_response=nlohmann::json::object();
};

bool waitFor(const std::function<bool()> &condition, std::chrono::milliseconds timeout=std::chrono::milliseconds(3000))
{
    auto deadline=std::chrono::steady_clock::now()+timeout;
    while(std::chrono::steady_clock::now()<deadline)
    {
        if(condition())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return condition();
}

} // namespace

class ComputeGateTest : public ::testing::Test {
protected:
    void TearDown() override
    {
        ComputeGate::instance().open();
    }
};

TEST_F(ComputeGateTest, OpenByDefaultDoesNotBlock)
{
    EXPECT_FALSE(ComputeGate::instance().isClosed());
    EXPECT_TRUE(ComputeGate::instance().waitOpen());
}

TEST_F(ComputeGateTest, WaitBlocksUntilOpened)
{
    ComputeGate::instance().close("test");
    EXPECT_TRUE(ComputeGate::instance().isClosed());
    EXPECT_EQ(ComputeGate::instance().reason(), "test");

    std::atomic<bool> passed{false};
    std::thread waiter([&passed]()
    {
        ComputeGate::instance().waitOpen(nullptr, nullptr, std::chrono::milliseconds(20));
        passed=true;
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_FALSE(passed.load());

    ComputeGate::instance().open();
    waiter.join();
    EXPECT_TRUE(passed.load());
    EXPECT_TRUE(ComputeGate::instance().reason().empty());
}

TEST_F(ComputeGateTest, StopPredicateEndsWait)
{
    ComputeGate::instance().close("test");

    std::atomic<bool> stop{false};
    int ticks=0;
    bool result=true;
    std::thread waiter([&]()
    {
        result=ComputeGate::instance().waitOpen([&stop]() { return stop.load(); },
            [&ticks]() { ticks++; }, std::chrono::milliseconds(10));
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    stop=true;
    waiter.join();

    EXPECT_FALSE(result);
    EXPECT_GT(ticks, 0);
    EXPECT_TRUE(ComputeGate::instance().isClosed());
}

TEST(HostLockWatcherTest, ParseIgnoresNonQuietLocks)
{
    QuietLockState state=HostLockWatcher::parseQuietState(lockStatus(false, false));
    EXPECT_FALSE(state.held);
    EXPECT_FALSE(state.pending);
}

TEST(HostLockWatcherTest, ParseHeldQuiet)
{
    QuietLockState state=HostLockWatcher::parseQuietState(lockStatus(true, false));
    EXPECT_TRUE(state.held);
    EXPECT_FALSE(state.pending);
    EXPECT_EQ(state.label, "perf run");
}

TEST(HostLockWatcherTest, ParsePendingQuiet)
{
    QuietLockState state=HostLockWatcher::parseQuietState(lockStatus(false, true));
    EXPECT_FALSE(state.held);
    EXPECT_TRUE(state.pending);
    EXPECT_EQ(state.label, "next perf run");
}

TEST(HostLockWatcherTest, ParseMalformedStatus)
{
    EXPECT_FALSE(HostLockWatcher::parseQuietState(nlohmann::json::object()).held);
    EXPECT_FALSE(HostLockWatcher::parseQuietState({{"resources", "nope"}}).held);
}

TEST(HostLockWatcherTest, QueryLockStatusOverSocket)
{
    FakeLockSocket socket;
    socket.setResponse({{"id", 1}, {"result", lockStatus(true, false)}});

    nlohmann::json status;
    std::string error;
    ASSERT_EQ(HostLockWatcher::queryLockStatus(socket.path(), status, error), ErrorCode::Success) << error;
    EXPECT_TRUE(HostLockWatcher::parseQuietState(status).held);
}

TEST(HostLockWatcherTest, QueryLockStatusReportsErrors)
{
    FakeLockSocket socket;
    socket.setResponse({{"id", 1}, {"error", "boom"}});

    nlohmann::json status;
    std::string error;
    EXPECT_EQ(HostLockWatcher::queryLockStatus(socket.path(), status, error), ErrorCode::InvalidResponse);
    EXPECT_EQ(error, "boom");

    EXPECT_EQ(HostLockWatcher::queryLockStatus("/nonexistent/locks.sock", status, error), ErrorCode::NetworkError);
}

TEST(HostLockWatcherTest, WatcherFollowsQuietMode)
{
    FakeLockSocket socket;
    socket.setResponse({{"id", 1}, {"result", lockStatus(false, false)}});

    HostLockWatcherConfig config;
    config.socketPath=socket.path();
    config.pollInterval=std::chrono::milliseconds(100);

    HostLockWatcher watcher(config);
    watcher.start();

    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    EXPECT_FALSE(ComputeGate::instance().isClosed());

    socket.setResponse({{"id", 1}, {"result", lockStatus(false, true)}});
    EXPECT_TRUE(waitFor([]() { return ComputeGate::instance().isClosed(); }));

    socket.setResponse({{"id", 1}, {"result", lockStatus(true, false)}});
    EXPECT_TRUE(waitFor([]() { return ComputeGate::instance().reason().find("perf run")!=std::string::npos; }));

    socket.setResponse({{"id", 1}, {"result", lockStatus(false, false)}});
    EXPECT_TRUE(waitFor([]() { return !ComputeGate::instance().isClosed(); }));

    watcher.stop();
}

TEST(HostLockWatcherTest, PendingIgnoredWhenConfigured)
{
    FakeLockSocket socket;
    socket.setResponse({{"id", 1}, {"result", lockStatus(false, true)}});

    HostLockWatcherConfig config;
    config.socketPath=socket.path();
    config.pollInterval=std::chrono::milliseconds(100);
    config.pauseOnPending=false;

    HostLockWatcher watcher(config);
    watcher.start();

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_FALSE(ComputeGate::instance().isClosed());

    watcher.stop();
}

TEST(HostLockWatcherTest, StopReleasesGate)
{
    FakeLockSocket socket;
    socket.setResponse({{"id", 1}, {"result", lockStatus(true, false)}});

    HostLockWatcherConfig config;
    config.socketPath=socket.path();
    config.pollInterval=std::chrono::milliseconds(100);

    {
        HostLockWatcher watcher(config);
        watcher.start();
        EXPECT_TRUE(waitFor([]() { return ComputeGate::instance().isClosed(); }));
    }
    EXPECT_FALSE(ComputeGate::instance().isClosed());
}

TEST(HostLockWatcherTest, LostSocketReopensGate)
{
    auto socket=std::make_unique<FakeLockSocket>();
    socket->setResponse({{"id", 1}, {"result", lockStatus(true, false)}});

    HostLockWatcherConfig config;
    config.socketPath=socket->path();
    config.pollInterval=std::chrono::milliseconds(100);

    HostLockWatcher watcher(config);
    watcher.start();
    EXPECT_TRUE(waitFor([]() { return ComputeGate::instance().isClosed(); }));

    socket.reset();
    EXPECT_TRUE(waitFor([]() { return !ComputeGate::instance().isClosed(); }));

    watcher.stop();
}

TEST(HostLockWatcherTest, StartReflectsQuietBeforeReturning)
{
    FakeLockSocket socket;
    socket.setResponse({{"id", 1}, {"result", lockStatus(true, false)}});

    HostLockWatcherConfig config;
    config.socketPath=socket.path();
    config.pollInterval=std::chrono::milliseconds(60000);

    HostLockWatcher watcher(config);
    watcher.start();
    EXPECT_TRUE(ComputeGate::instance().isClosed());

    watcher.stop();
    EXPECT_FALSE(ComputeGate::instance().isClosed());
}

namespace
{

nlohmann::json quietConfig(bool enabled, const std::string &socketPath)
{
    return {
        {"port", 8080},
        {"mastermind_quiet", {
            {"enabled", enabled},
            {"socket", socketPath},
            {"poll_interval_ms", 50},
            {"pause_on_pending", true}
        }}
    };
}

void writeConfig(const std::filesystem::path &path, const nlohmann::json &config, int generation)
{
    {
        std::ofstream file(path);
        file<<config.dump(4);
    }
    // Distinct mtimes even on coarse-timestamp filesystems.
    std::filesystem::last_write_time(path,
        std::filesystem::file_time_type::clock::now()+std::chrono::seconds(generation));
}

} // namespace

TEST(QuietModeTest, ParseConfig)
{
    HostLockWatcherConfig config;
    EXPECT_FALSE(QuietMode::parseConfig(nlohmann::json::object(), config));
    EXPECT_FALSE(QuietMode::parseConfig(quietConfig(false, "/x.sock"), config));

    ASSERT_TRUE(QuietMode::parseConfig(quietConfig(true, "/x.sock"), config));
    EXPECT_EQ(config.socketPath, "/x.sock");
    EXPECT_EQ(config.pollInterval, std::chrono::milliseconds(50));
    EXPECT_TRUE(config.pauseOnPending);
}

TEST(QuietModeTest, ApplyStartsAndStopsWatcher)
{
    FakeLockSocket socket;
    socket.setResponse({{"id", 1}, {"result", lockStatus(true, false)}});

    QuietMode quiet;
    quiet.apply(quietConfig(true, socket.path()));
    EXPECT_TRUE(quiet.isWatching());
    EXPECT_TRUE(ComputeGate::instance().isClosed());

    quiet.apply(quietConfig(true, socket.path()));
    EXPECT_TRUE(ComputeGate::instance().isClosed());

    quiet.apply(quietConfig(false, socket.path()));
    EXPECT_FALSE(quiet.isWatching());
    EXPECT_FALSE(ComputeGate::instance().isClosed());
}

TEST(QuietModeTest, FollowsConfigFile)
{
    FakeLockSocket socket;
    socket.setResponse({{"id", 1}, {"result", lockStatus(true, false)}});

    std::filesystem::path path=std::filesystem::temp_directory_path()/
        ("arbiterai-quiet-config-"+std::to_string(::getpid())+".json");
    writeConfig(path, nlohmann::json{{"port", 8080}}, 0);

    QuietMode quiet;
    quiet.apply(nlohmann::json{{"port", 8080}});
    quiet.watchConfigFile(path.string(), std::chrono::milliseconds(50));
    EXPECT_FALSE(quiet.isWatching());

    writeConfig(path, quietConfig(true, socket.path()), 1);
    EXPECT_TRUE(waitFor([&quiet]() { return quiet.isWatching()&&ComputeGate::instance().isClosed(); }));

    {
        std::ofstream file(path);
        file<<"{ not json";
    }
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now()+std::chrono::seconds(2));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_TRUE(quiet.isWatching());

    writeConfig(path, quietConfig(false, socket.path()), 3);
    EXPECT_TRUE(waitFor([&quiet]() { return !quiet.isWatching()&&!ComputeGate::instance().isClosed(); }));

    quiet.stop();
    std::filesystem::remove(path);
}

} // namespace arbiterAI
