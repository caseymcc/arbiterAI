#include "sessionCacheConfig.h"
#include "routes.h"
#include "configTestSupport.h"
#include "arbiterAI/modelRuntime.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace arbiterAI
{
namespace server
{

TEST(ServerSessionCacheTest, AbsentAndZeroCapsDisableWithoutUsingReadyBudget)
{
    for(const nlohmann::json &config:{nlohmann::json::object(),
        nlohmann::json{{"ram_budget_mb", 4096}},
        nlohmann::json{{"ram_budget_mb", 4096}, {"session_cache_ram_mb", 0}},
        nlohmann::json{{"session_cache_ram_mb", uint64_t(0)}}})
    {
        SCOPED_TRACE(config.dump());
        size_t bytes=123;
        std::string error="stale";
        ASSERT_TRUE(parseSessionCacheRamCap(config, bytes, error));
        EXPECT_EQ(bytes, 0u);
        EXPECT_TRUE(error.empty());
    }
}

TEST(ServerSessionCacheTest, ConvertsPositiveCapsToBytesWithoutOverflow)
{
    const uint64_t largest=std::numeric_limits<size_t>::max()/(1024*1024);
    for(uint64_t megabytes:{uint64_t(1), uint64_t(7), largest})
    {
        SCOPED_TRACE(megabytes);
        size_t bytes=0;
        std::string error="stale";
        ASSERT_TRUE(parseSessionCacheRamCap({{"session_cache_ram_mb", megabytes}}, bytes, error));
        EXPECT_EQ(bytes, megabytes*1024*1024);
        EXPECT_TRUE(error.empty());
    }
    size_t bytes=0;
    std::string error;
    ASSERT_TRUE(parseSessionCacheRamCap({{"session_cache_ram_mb", int64_t(3)}}, bytes, error));
    EXPECT_EQ(bytes, size_t(3)*1024*1024);
}

TEST(ServerSessionCacheTest, RejectsNegativeNonintegerAndOverflowCapsWithoutChangingOutput)
{
    const uint64_t firstOverflow=std::numeric_limits<size_t>::max()/(1024*1024)+uint64_t(1);
    const nlohmann::json invalid={-1, std::numeric_limits<int64_t>::min(), true, false, "4",
        0.0, 1.5, nullptr, nlohmann::json::array(), nlohmann::json::object(),
        firstOverflow, std::numeric_limits<uint64_t>::max(),
        nlohmann::json::parse("18446744073709551616")};
    for(const nlohmann::json &value:invalid)
    {
        SCOPED_TRACE(value.dump());
        size_t bytes=123;
        std::string error;
        EXPECT_FALSE(parseSessionCacheRamCap({{"session_cache_ram_mb", value}}, bytes, error));
        EXPECT_EQ(bytes, 123u);
        EXPECT_NE(error.find("session_cache_ram_mb"), std::string::npos);
    }
    size_t bytes=123;
    std::string error;
    EXPECT_FALSE(parseSessionCacheRamCap(nlohmann::json::array(), bytes, error));
    EXPECT_EQ(bytes, 123u);
    EXPECT_NE(error.find("session_cache_ram_mb"), std::string::npos);
}

TEST(ServerSessionCacheTest, SerializesEverySnapshotFieldAsAnExactInteger)
{
    SessionCache::Snapshot snapshot;
    snapshot.capBytes=101;
    snapshot.retainedBytes=102;
    snapshot.reservedBytes=103;
    snapshot.peakOwnedBytes=std::numeric_limits<size_t>::max();
    snapshot.entries=105;
    snapshot.hits=106;
    snapshot.misses=107;
    snapshot.evictions=108;
    snapshot.saveFailures=109;
    snapshot.restoreFailures=110;
    const nlohmann::json expected={
        {"cap_bytes", 101}, {"retained_bytes", 102}, {"reserved_bytes", 103},
        {"peak_owned_bytes", std::numeric_limits<size_t>::max()}, {"entries", 105},
        {"hits", 106}, {"misses", 107}, {"evictions", 108},
        {"save_failures", 109}, {"restore_failures", 110}
    };
    EXPECT_EQ(sessionCacheToJson(snapshot), expected);
    EXPECT_EQ(nlohmann::json::parse(sessionCacheToJson(snapshot).dump()), expected);
}

TEST(ServerSessionCacheTest, StatsReadsTheLiveSharedRuntimeSnapshotWithoutResettingIt)
{
    ModelRuntime::reset();
    struct ResetRuntime {
        ~ResetRuntime() { ModelRuntime::reset(); }
    } reset;
    ModelRuntime &runtime=ModelRuntime::instance();
    runtime.setReadyRamBudget(123);
    for(size_t cap:{size_t(0), size_t(7)*1024*1024, size_t(0)})
    {
        runtime.setSessionCacheRamCap(cap);
        for(int read=0; read<2; ++read)
        {
            httplib::Response response;
            handleGetStats(httplib::Request(), response);
            ASSERT_EQ(response.get_header_value("Content-Type"), "application/json");
            const nlohmann::json body=nlohmann::json::parse(response.body);
            ASSERT_TRUE(body.contains("session_cache"));
            EXPECT_EQ(body.at("session_cache"), sessionCacheToJson(runtime.getSessionCacheSnapshot()));
            EXPECT_EQ(body.at("session_cache").at("cap_bytes"), cap);
            EXPECT_EQ(runtime.getReadyRamBudget(), 123);
            EXPECT_TRUE(body.contains("hardware"));
            EXPECT_TRUE(body.contains("models"));
        }
    }
}

#ifndef _WIN32
namespace
{

struct StartupResult {
    bool exited=false;
    int exitCode=-1;
    std::string output;
};

StartupResult runStartup(const std::filesystem::path &root, const nlohmann::json &config, bool selfTest)
{
    const std::string configPath=(root/"server.json").string();
    const std::string outputPath=(root/"startup.log").string();
    std::ofstream(configPath)<<config.dump();
    posix_spawn_file_actions_t actions;
    if(posix_spawn_file_actions_init(&actions)!=0)
        return {};
    int setup=posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, outputPath.c_str(),
        O_WRONLY|O_CREAT|O_TRUNC, 0600);
    if(setup==0)
        setup=posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);
    std::string binary=ARBITERAI_SERVER_TEST_BINARY;
    std::vector<char *> args={binary.data(), const_cast<char *>("-c"), const_cast<char *>(configPath.c_str())};
    if(selfTest)
        args.push_back(const_cast<char *>("--self-test"));
    args.push_back(nullptr);
    pid_t child=0;
    int spawned=setup==0?posix_spawn(&child, binary.c_str(), &actions, nullptr, args.data(), environ):setup;
    posix_spawn_file_actions_destroy(&actions);
    if(spawned!=0)
        return {};
    int status=0;
    pid_t waited=0;
    const std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while((waited=waitpid(child, &status, WNOHANG))==0 && std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if(waited==0)
    {
        kill(child, SIGKILL);
        waitpid(child, &status, 0);
    }
    StartupResult result;
    result.exited=waited==child && WIFEXITED(status);
    if(result.exited)
        result.exitCode=WEXITSTATUS(status);
    std::ifstream outputFile(outputPath);
    result.output.assign(std::istreambuf_iterator<char>(outputFile), std::istreambuf_iterator<char>());
    return result;
}

nlohmann::json startupConfig(const std::filesystem::path &root)
{
    std::filesystem::create_directories(root/"local"/"models");
    std::ofstream(root/"local"/"models"/"mock.json")
        <<R"({"models":[{"model":"fixture-mock","provider":"mock"}]})";
    return {
        {"host", "127.0.0.1"}, {"port", 0},
        {"models_dir", (root/"models-must-not-exist").string()},
        {"model_config_paths", {(root/"local").string()}},
        {"updates", {{"check", false}}},
        {"remote_config", {{"enabled", false}, {"local_path", (root/"cache-must-not-exist").string()}}},
        {"logging", {{"directory", (root/"logs-must-not-exist").string()}}}
    };
}

}

TEST(ServerSessionCacheTest, InvalidStartupCapFailsBeforeInitializationInNormalAndSelfTestModes)
{
    const std::filesystem::path root=test::configTestRoot();
    nlohmann::json config=startupConfig(root);
    config["session_cache_ram_mb"]=-1;
    for(bool selfTest:{false, true})
    {
        SCOPED_TRACE(selfTest);
        const StartupResult result=runStartup(root, config, selfTest);
        EXPECT_TRUE(result.exited)<<result.output;
        EXPECT_NE(result.exitCode, 0)<<result.output;
        EXPECT_NE(result.output.find("Error: session_cache_ram_mb"), std::string::npos)<<result.output;
        EXPECT_EQ(result.output.find("Loaded config from:"), std::string::npos)<<result.output;
        EXPECT_EQ(result.output.find("Starting server on"), std::string::npos)<<result.output;
        EXPECT_FALSE(std::filesystem::exists(root/"models-must-not-exist"));
        EXPECT_FALSE(std::filesystem::exists(root/"cache-must-not-exist"));
        EXPECT_FALSE(std::filesystem::exists(root/"logs-must-not-exist"));
    }
}

TEST(ServerSessionCacheTest, SelfTestAppliesTheConfiguredCapAndDefaultsOff)
{
    const std::filesystem::path root=test::configTestRoot();
    const nlohmann::json base=startupConfig(root);
    for(int megabytes:{-1, 0, 7})
    {
        SCOPED_TRACE(megabytes);
        nlohmann::json config=base;
        if(megabytes>=0)
            config["session_cache_ram_mb"]=megabytes;
        config["ram_budget_mb"]=4096;
        const StartupResult result=runStartup(root, config, true);
        EXPECT_TRUE(result.exited)<<result.output;
        EXPECT_EQ(result.exitCode, 0)<<result.output;
        const size_t bytes=megabytes>0?size_t(megabytes)*1024*1024:0;
        EXPECT_NE(result.output.find("Shared session cache RAM cap: "+std::to_string(bytes)+" bytes (0 = off)"),
            std::string::npos)<<result.output;
        EXPECT_FALSE(std::filesystem::exists(root/"models-must-not-exist"));
        EXPECT_FALSE(std::filesystem::exists(root/"cache-must-not-exist"));
        EXPECT_FALSE(std::filesystem::exists(root/"logs-must-not-exist"));
    }
}
#endif

}
}
