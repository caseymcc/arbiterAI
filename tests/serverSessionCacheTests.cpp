#include "sessionCacheConfig.h"
#include "serverSettings.h"
#include "routes.h"
#include "configTestSupport.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/storageManager.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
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

TEST(ServerSessionCacheTest, SerializesSnapshotCountersAndOperationTimes)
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
    snapshot.saves=111;
    snapshot.portableSaves=112;
    snapshot.savedBytes=113;
    snapshot.restoredBytes=114;
    snapshot.saveAttempts=115;
    snapshot.restoreAttempts=116;
    snapshot.boundaryStops=117;
    snapshot.saveMs=1.25;
    snapshot.restoreMs=2.5;
    snapshot.boundaryMs=3.75;
    const nlohmann::json expected={
        {"cap_bytes", 101}, {"retained_bytes", 102}, {"reserved_bytes", 103},
        {"peak_owned_bytes", std::numeric_limits<size_t>::max()}, {"entries", 105},
        {"hits", 106}, {"misses", 107}, {"evictions", 108},
        {"save_failures", 109}, {"restore_failures", 110},
        {"saves", 111}, {"portable_saves", 112}, {"saved_bytes", 113},
        {"restored_bytes", 114}, {"save_attempts", 115}, {"restore_attempts", 116},
        {"boundary_stops", 117}, {"save_ms", 1.25}, {"restore_ms", 2.5}, {"boundary_ms", 3.75}
    };
    EXPECT_EQ(sessionCacheToJson(snapshot), expected);
    EXPECT_EQ(nlohmann::json::parse(sessionCacheToJson(snapshot).dump()), expected);
}

TEST(ServerSessionCacheTest, ServerConfigSavesAndAppliesTheCapAndRejectsInvalidOnes)
{
    ModelRuntime::reset();
    const std::filesystem::path path=std::filesystem::temp_directory_path()/"arbiterai_session_cache_config.json";
    {
        std::ofstream file(path);
        file<<R"({"port": 8080, "startup_models": []})";
    }
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup()
        {
            setServerConfigPath("");
            std::filesystem::remove(path);
            ModelRuntime::reset();
        }
    } cleanup{path};
    setServerConfigPath(path.string());

    httplib::Response got;
    handleGetServerConfig(httplib::Request(), got);
    nlohmann::json body=nlohmann::json::parse(got.body);
    EXPECT_EQ(body.at("session_cache_ram_mb"), 0);
    EXPECT_EQ(body.at("session_cache").at("cap_bytes"), 0);

    httplib::Request put;
    put.body=R"({"session_cache_ram_mb": 64})";
    httplib::Response saved;
    handleSetServerConfig(put, saved);
    ASSERT_LT(saved.status, 300)<<saved.body; // -1: the handler left the default
    body=nlohmann::json::parse(saved.body);
    EXPECT_EQ(body.at("session_cache_ram_mb"), 64);
    EXPECT_EQ(body.at("session_cache").at("cap_bytes"), size_t(64)*1024*1024);
    EXPECT_EQ(ModelRuntime::instance().getSessionCacheSnapshot().capBytes, size_t(64)*1024*1024);
    std::ifstream file(path);
    const nlohmann::json written=nlohmann::json::parse(file);
    EXPECT_EQ(written.at("session_cache_ram_mb"), 64);
    EXPECT_EQ(written.at("port"), 8080);

    for(const char *invalid:{R"({"session_cache_ram_mb": -1})", R"({"session_cache_ram_mb": 1.5})",
        R"({"session_cache_ram_mb": "64"})", R"({"session_cache_ram_mb": true})"})
    {
        httplib::Request bad;
        bad.body=invalid;
        httplib::Response refused;
        handleSetServerConfig(bad, refused);
        EXPECT_EQ(refused.status, 400)<<invalid;
        EXPECT_EQ(ModelRuntime::instance().getSessionCacheSnapshot().capBytes, size_t(64)*1024*1024)<<invalid;
    }

    put.body=R"({"session_cache_ram_mb": 0})";
    httplib::Response off;
    handleSetServerConfig(put, off);
    ASSERT_LT(off.status, 300)<<off.body;
    EXPECT_EQ(ModelRuntime::instance().getSessionCacheSnapshot().capBytes, 0u);
}

TEST(ServerSessionCacheTest, ServerSettingsAreListedSavedAppliedAndValidated)
{
    ModelRuntime::reset();
    const std::filesystem::path path=std::filesystem::temp_directory_path()/"arbiterai_server_settings_config.json";
    {
        std::ofstream file(path);
        file<<R"({"port": 8080, "storage": {"cleanup_enabled": true}, "startup_models": []})";
    }
    StorageManager &storage=StorageManager::instance();
    struct Cleanup {
        std::filesystem::path path;
        int64_t limit;
        CleanupPolicy policy;
        spdlog::level::level_enum level;
        ~Cleanup()
        {
            setServerConfigPath("");
            setStartupServerConfig(nlohmann::json::object());
            std::filesystem::remove(path);
            StorageManager::instance().setStorageLimit(limit);
            StorageManager::instance().setCleanupPolicy(policy);
            spdlog::set_level(level);
            spdlog::default_logger()->set_level(level);
            ModelRuntime::reset();
        }
    } cleanup{path, storage.getStorageLimit(), storage.getCleanupPolicy(), spdlog::get_level()};
    setServerConfigPath(path.string());
    setStartupServerConfig(nlohmann::json{{"port", 8080}});

    httplib::Response got;
    handleGetServerConfig(httplib::Request(), got);
    nlohmann::json body=nlohmann::json::parse(got.body);
    ASSERT_TRUE(body.at("settings").is_array());
    std::map<std::string, nlohmann::json> settings;
    for(const nlohmann::json &setting:body.at("settings"))
        settings[setting.at("key").get<std::string>()]=setting;
    ASSERT_EQ(settings.size(), serverSettings().size());
    EXPECT_EQ(settings.at("port").at("value"), 8080);
    EXPECT_EQ(settings.at("port").at("applies"), "restart");
    EXPECT_EQ(settings.at("port").at("restart_pending"), false);
    EXPECT_EQ(settings.at("storage.limit").at("value"), "0");
    EXPECT_EQ(settings.at("logging.level").at("type"), "choice");
    EXPECT_EQ(settings.at("session_cache_ram_mb").at("in_use"), "off");

    httplib::Request put;
    put.body=R"({"settings": {"session_cache_ram_mb": 64, "max_concurrent_downloads": 5, "storage.limit": "2G",
        "storage.cleanup_enabled": false, "storage.cleanup_max_age_days": 9, "logging.level": "debug", "port": 8090,
        "ram_budget_mb": 4096}})";
    httplib::Response saved;
    handleSetServerConfig(put, saved);
    ASSERT_LT(saved.status, 300)<<saved.body;
    EXPECT_EQ(ModelRuntime::instance().getSessionCacheSnapshot().capBytes, size_t(64)*1024*1024);
    EXPECT_EQ(ModelRuntime::instance().getMaxConcurrentDownloads(), 5);
    EXPECT_EQ(ModelRuntime::instance().getReadyRamBudget(), 4096);
    EXPECT_EQ(storage.getStorageLimit(), int64_t(2)*1024*1024*1024);
    EXPECT_FALSE(storage.getCleanupPolicy().enabled);
    EXPECT_EQ(storage.getCleanupPolicy().maxAge, std::chrono::hours(9*24));
    EXPECT_EQ(spdlog::get_level(), spdlog::level::debug);

    body=nlohmann::json::parse(saved.body);
    for(const nlohmann::json &setting:body.at("settings"))
        settings[setting.at("key").get<std::string>()]=setting;
    EXPECT_EQ(settings.at("port").at("value"), 8090);
    EXPECT_EQ(settings.at("port").at("in_use"), "8080");
    EXPECT_EQ(settings.at("port").at("restart_pending"), true);
    EXPECT_EQ(settings.at("max_concurrent_downloads").at("in_use"), "5");

    std::ifstream file(path);
    const nlohmann::json written=nlohmann::json::parse(file);
    EXPECT_EQ(written.at("port"), 8090);
    EXPECT_EQ(written.at("session_cache_ram_mb"), 64);
    EXPECT_EQ(written.at("storage").at("limit"), "2G");
    EXPECT_EQ(written.at("storage").at("cleanup_enabled"), false);
    EXPECT_EQ(written.at("storage").at("cleanup_max_age_days"), 9);
    EXPECT_EQ(written.at("logging").at("level"), "debug");
    EXPECT_EQ(written.at("startup_models"), nlohmann::json::array());

    for(const char *invalid:{R"({"settings": {"port": 0}})", R"({"settings": {"port": 70000}})", R"({"settings": {"port": "8081"}})",
        R"({"settings": {"storage.limit": "lots"}})", R"({"settings": {"logging.level": "loud"}})",
        R"({"settings": {"host": ""}})", R"({"settings": {"storage.cleanup_enabled": 1}})",
        R"({"settings": {"no_such_setting": 1}})", R"({"settings": [1]})",
        R"({"settings": {"max_concurrent_downloads": 3, "port": -1}})"})
    {
        httplib::Request bad;
        bad.body=invalid;
        httplib::Response refused;
        handleSetServerConfig(bad, refused);
        EXPECT_EQ(refused.status, 400)<<invalid;
    }
    // a refused body changes nothing, not even its valid settings
    EXPECT_EQ(ModelRuntime::instance().getMaxConcurrentDownloads(), 5);
    std::ifstream again(path);
    EXPECT_EQ(nlohmann::json::parse(again).at("port"), 8090);
}

TEST(ServerSessionCacheTest, StorageLimitsParseSizesAndRefuseTheRest)
{
    int64_t bytes=-1;
    EXPECT_TRUE(parseStorageLimit("0", bytes));
    EXPECT_EQ(bytes, 0);
    EXPECT_TRUE(parseStorageLimit("", bytes));
    EXPECT_EQ(bytes, 0);
    EXPECT_TRUE(parseStorageLimit("500G", bytes));
    EXPECT_EQ(bytes, int64_t(500)*1024*1024*1024);
    EXPECT_TRUE(parseStorageLimit("1.5m", bytes));
    EXPECT_EQ(bytes, int64_t(1572864));
    EXPECT_TRUE(parseStorageLimit("4096", bytes));
    EXPECT_EQ(bytes, 4096);
    for(const char *invalid:{"G", "lots", "-5G", "5T", "1e9", "5 G"})
        EXPECT_FALSE(parseStorageLimit(invalid, bytes))<<invalid;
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

TEST(ServerSlotTelemetryTest, SerializesExactBoundedMetadataAndPreservesLegacySlotFields)
{
    const auto now=std::chrono::steady_clock::time_point(std::chrono::seconds(100));
    LoadedModel model;
    model.slots={{3, "idle", 0, 128}};
    model.slots[0].checkpoints=SlotCheckpointStatus{true, true, 7, 2,
        std::numeric_limits<size_t>::max()};
    SlotReuseStatus reuse;
    reuse.resident={std::numeric_limits<uint64_t>::max(), now-std::chrono::milliseconds(1234)};
    reuse.hostSession={3, now-std::chrono::milliseconds(5678)};
    reuse.checkpoint={2, now-std::chrono::milliseconds(9012)};
    model.slots[0].reuse=reuse;
    const nlohmann::json expected={
        {"id", 3}, {"state", "idle"}, {"job_id", nullptr}, {"tokens_used", 128},
        {"checkpoints", {{"applicable", true}, {"enabled", true}, {"max_per_slot", 7},
            {"count", 2}, {"payload_bytes", std::numeric_limits<size_t>::max()}}},
        {"reuse", {
            {"resident", {{"events", std::numeric_limits<uint64_t>::max()}, {"last_success_age_ms", 1234}}},
            {"host_session", {{"events", 3}, {"last_success_age_ms", 5678}}},
            {"checkpoint", {{"events", 2}, {"last_success_age_ms", 9012}}}
        }}
    };
    const nlohmann::json actual=loadedModelToJson(model, now).at("slots").at(0);
    EXPECT_EQ(actual, expected);
    EXPECT_EQ(nlohmann::json::parse(actual.dump()), expected);
    ASSERT_TRUE(actual.contains("checkpoints"));
    EXPECT_TRUE(actual.at("checkpoints").at("payload_bytes").is_number_unsigned());
    EXPECT_TRUE(actual.at("reuse").at("resident").at("events").is_number_unsigned());
}

TEST(ServerSlotTelemetryTest, DistinguishesUnavailableInapplicableDisabledEmptyAndNeverUsed)
{
    LoadedModel model;
    model.slots={{0, "idle", 0, 0}};
    nlohmann::json slot=loadedModelToJson(model).at("slots").at(0);
    ASSERT_TRUE(slot.contains("checkpoints"));
    EXPECT_TRUE(slot.at("checkpoints").is_null());
    ASSERT_TRUE(slot.contains("reuse"));
    EXPECT_TRUE(slot.at("reuse").is_null());
    for(const SlotCheckpointStatus status:{
        SlotCheckpointStatus{false, false, 8, 0, 0},
        SlotCheckpointStatus{true, false, 0, 0, 0},
        SlotCheckpointStatus{true, true, 8, 0, 0}})
    {
        model.slots[0].checkpoints=status;
        model.slots[0].reuse=SlotReuseStatus{};
        slot=loadedModelToJson(model).at("slots").at(0);
        EXPECT_EQ(slot.at("checkpoints"), (nlohmann::json{
            {"applicable", status.applicable}, {"enabled", status.enabled},
            {"max_per_slot", status.maxPerSlot}, {"count", 0}, {"payload_bytes", 0}}));
        for(const std::string path:{"resident", "host_session", "checkpoint"})
            EXPECT_EQ(slot.at("reuse").at(path), (nlohmann::json{
                {"events", 0}, {"last_success_age_ms", nullptr}}));
    }
    model.slots[0].reuse->resident.count=4;
    slot=loadedModelToJson(model).at("slots").at(0);
    EXPECT_EQ(slot.at("reuse").at("resident").at("events"), 4);
    EXPECT_TRUE(slot.at("reuse").at("resident").at("last_success_age_ms").is_null());
    model.slots.clear();
    EXPECT_FALSE(loadedModelToJson(model).contains("slots"));
}

TEST(ServerSlotTelemetryTest, IdleAgesAdvanceOnReadsWithoutChangingPublishedEvents)
{
    const auto last=std::chrono::steady_clock::time_point(std::chrono::seconds(100));
    LoadedModel model;
    model.slots={{0, "idle", 0, 8}};
    model.slots[0].reuse=SlotReuseStatus{};
    model.slots[0].reuse->resident={5, last};
    const nlohmann::json first=loadedModelToJson(model, last+std::chrono::milliseconds(1250));
    const nlohmann::json second=loadedModelToJson(model, last+std::chrono::milliseconds(3250));
    ASSERT_TRUE(first.at("slots").at(0).contains("reuse"));
    EXPECT_EQ(first.at("slots").at(0).at("reuse").at("resident").at("last_success_age_ms"), 1250);
    EXPECT_EQ(second.at("slots").at(0).at("reuse").at("resident").at("last_success_age_ms"), 3250);
    EXPECT_EQ(loadedModelToJson(model, last+std::chrono::milliseconds(3250)), second);
    EXPECT_EQ(loadedModelToJson(model, last-std::chrono::milliseconds(1))
        .at("slots").at(0).at("reuse").at("resident").at("last_success_age_ms"), 0);
    EXPECT_EQ(model.slots[0].reuse->resident.count, 5u);
    EXPECT_EQ(model.slots[0].reuse->resident.lastSuccess, last);
    EXPECT_FALSE(model.slots[0].reuse->hostSession.lastSuccess);
}

#if !defined(_WIN32) && defined(ARBITERAI_SERVER_TEST_BINARY)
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
