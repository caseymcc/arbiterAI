#include "routes.h"
#include "logBuffer.h"

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/hardwareDetector.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/storageManager.h"
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/quietMode.h"
#include "arbiterAI/computeGate.h"

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/daily_file_sink.h>

#include <iostream>
#include <memory>
#include <chrono>
#include <atomic>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#include <filesystem>
#include <map>
#include <csignal>
#include <cstdlib>

namespace
{

struct StartupDefaultSelection {
    std::string model;
    std::string variant;
    int contextSize=0;
    arbiterAI::RuntimeOptions runtimeOptions;
};

struct StartupModelEntry {
    std::string model;
    std::string variant;
    int contextSize=0;
    arbiterAI::RuntimeOptions runtimeOptions;
    std::vector<int> devices;
};

arbiterAI::RuntimeOptions parseStartupRuntimeOptions(const nlohmann::json &j)
{
    arbiterAI::RuntimeOptions opts;
    if(!j.is_object()) return opts;
    if(j.contains("flash_attn")&&j["flash_attn"].is_boolean())
        opts.flashAttn=j["flash_attn"].get<bool>();
    if(j.contains("kv_cache_type_k")&&j["kv_cache_type_k"].is_string())
        opts.kvCacheTypeK=j["kv_cache_type_k"].get<std::string>();
    if(j.contains("kv_cache_type_v")&&j["kv_cache_type_v"].is_string())
        opts.kvCacheTypeV=j["kv_cache_type_v"].get<std::string>();
    if(j.contains("no_mmap")&&j["no_mmap"].is_boolean())
        opts.noMmap=j["no_mmap"].get<bool>();
    if(j.contains("reasoning_budget")&&j["reasoning_budget"].is_number_integer())
        opts.reasoningBudget=j["reasoning_budget"].get<int>();
    if(j.contains("swa_full")&&j["swa_full"].is_boolean())
        opts.swaFull=j["swa_full"].get<bool>();
    if(j.contains("n_gpu_layers")&&j["n_gpu_layers"].is_number_integer())
        opts.nGpuLayers=j["n_gpu_layers"].get<int>();
    if(j.contains("override_tensor")&&j["override_tensor"].is_string())
        opts.overrideTensor=j["override_tensor"].get<std::string>();
    if(j.contains("vulkan_no_host_visible_vram")&&j["vulkan_no_host_visible_vram"].is_boolean())
        opts.vulkanNoHostVisibleVram=j["vulkan_no_host_visible_vram"].get<bool>();
    return opts;
}

int sanitizeContextSize(int contextSize)
{
    return contextSize>0?contextSize:0;
}

std::string toLowerCopy(const std::string &value)
{
    std::string lower=value;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c)
    {
        return static_cast<char>(std::tolower(c));
    });
    return lower;
}

std::string normalizeAcceleratorKey(const std::string &value)
{
    std::string lower=toLowerCopy(value);

    if(lower=="cpu"||lower=="cuda"||lower=="vulkan")
    {
        return lower;
    }

    return "";
}

std::map<std::string, StartupDefaultSelection> parseStartupDefaults(const nlohmann::json &cfg)
{
    std::map<std::string, StartupDefaultSelection> startupDefaults={
        {"cpu", StartupDefaultSelection{}},
        {"cuda", StartupDefaultSelection{}},
        {"vulkan", StartupDefaultSelection{}}
    };

    nlohmann::json defaultsJson=cfg.value("startup_defaults", nlohmann::json::object());
    if(!defaultsJson.is_object())
    {
        return startupDefaults;
    }

    for(auto it=defaultsJson.begin(); it!=defaultsJson.end(); ++it)
    {
        std::string key=normalizeAcceleratorKey(it.key());
        if(key.empty())
        {
            continue;
        }

        if(it.value().is_string())
        {
            startupDefaults[key].model=it.value().get<std::string>();
            startupDefaults[key].variant.clear();
            startupDefaults[key].contextSize=0;
            continue;
        }

        if(!it.value().is_object())
        {
            continue;
        }

        startupDefaults[key].model=it.value().value("model", "");
        startupDefaults[key].variant=it.value().value("variant", "");
        startupDefaults[key].contextSize=sanitizeContextSize(it.value().value("context_size", 0));
        if(it.value().contains("runtime_options"))
        {
            startupDefaults[key].runtimeOptions=parseStartupRuntimeOptions(it.value()["runtime_options"]);
        }
    }

    return startupDefaults;
}

std::vector<StartupModelEntry> parseStartupModels(const nlohmann::json &cfg)
{
    std::vector<StartupModelEntry> entries;

    if(!cfg.contains("startup_models")||!cfg["startup_models"].is_array())
    {
        return entries;
    }

    for(const nlohmann::json &item:cfg["startup_models"])
    {
        if(!item.is_object()||!item.contains("model"))
            continue;

        StartupModelEntry entry;
        entry.model=item.value("model", "");
        entry.variant=item.value("variant", "");
        entry.contextSize=sanitizeContextSize(item.value("context_size", 0));

        if(item.contains("runtime_options"))
        {
            entry.runtimeOptions=parseStartupRuntimeOptions(item["runtime_options"]);
        }

        if(item.contains("devices")&&item["devices"].is_array())
        {
            for(const nlohmann::json &d:item["devices"])
            {
                if(d.is_number_integer())
                {
                    entry.devices.push_back(d.get<int>());
                }
            }
        }

        if(!entry.model.empty())
        {
            entries.push_back(std::move(entry));
        }
    }

    return entries;
}

bool hasAccelerator(const arbiterAI::SystemInfo &hw, const std::string &accelerator)
{
    if(accelerator=="cpu")
    {
        return true;
    }

    for(const arbiterAI::GpuInfo &gpu:hw.gpus)
    {
        if(accelerator=="cuda"&&gpu.backend==arbiterAI::GpuBackend::CUDA)
        {
            return true;
        }
        if(accelerator=="vulkan"&&gpu.backend==arbiterAI::GpuBackend::Vulkan)
        {
            return true;
        }
    }

    return false;
}

std::vector<std::string> buildStartupAcceleratorOrder(
    const arbiterAI::SystemInfo &hw,
    const std::vector<std::string> &defaultBackendPriority)
{
    std::vector<std::string> order;

    auto appendIfAvailable=[&order, &hw](const std::string &accelerator)
    {
        if(accelerator.empty()||!hasAccelerator(hw, accelerator))
        {
            return;
        }
        if(std::find(order.begin(), order.end(), accelerator)==order.end())
        {
            order.push_back(accelerator);
        }
    };

    for(const std::string &backend:defaultBackendPriority)
    {
        appendIfAvailable(normalizeAcceleratorKey(backend));
    }

    appendIfAvailable("cuda");
    appendIfAvailable("vulkan");
    appendIfAvailable("cpu");

    return order;
}

StartupDefaultSelection selectStartupDefault(
    const arbiterAI::SystemInfo &hw,
    const std::map<std::string, StartupDefaultSelection> &startupDefaults,
    const std::vector<std::string> &defaultBackendPriority,
    const std::string &legacyDefaultModel,
    const std::string &legacyDefaultVariant,
    std::string &selectedAccelerator)
{
    for(const std::string &accelerator:buildStartupAcceleratorOrder(hw, defaultBackendPriority))
    {
        auto it=startupDefaults.find(accelerator);
        if(it!=startupDefaults.end()&&!it->second.model.empty())
        {
            selectedAccelerator=accelerator;
            return it->second;
        }
    }

    selectedAccelerator.clear();
    return {legacyDefaultModel, legacyDefaultVariant, 0};
}

void scheduleStartupLoadAfterDownload(
    const StartupDefaultSelection &selection,
    const std::string &accelerator)
{
    std::thread([selection, accelerator]()
    {
        std::string variant=selection.variant;

        for(int attempt=0; attempt<300; ++attempt)
        {
            std::this_thread::sleep_for(std::chrono::seconds(2));

            std::optional<arbiterAI::LoadedModel> state=
                arbiterAI::ModelRuntime::instance().getModelState(selection.model);
            if(!state.has_value())
            {
                spdlog::warn("Startup default model '{}' disappeared while waiting for download to finish", selection.model);
                return;
            }

            if(!state->variant.empty())
            {
                variant=state->variant;
            }

            if(state->state==arbiterAI::ModelState::Downloading)
            {
                continue;
            }

            if(state->state==arbiterAI::ModelState::Loaded||state->state==arbiterAI::ModelState::Ready)
            {
                spdlog::info("Startup default model '{}' is ready after background download for {}",
                    selection.model,
                    accelerator.empty()?"legacy startup":accelerator);
                return;
            }

            if(state->state!=arbiterAI::ModelState::Unloaded)
            {
                spdlog::warn("Startup default model '{}' ended in unexpected state {} after download",
                    selection.model,
                    static_cast<int>(state->state));
                return;
            }

            spdlog::info("Startup default model '{}' finished downloading; loading now for {}",
                selection.model,
                accelerator.empty()?"legacy startup":accelerator);

            arbiterAI::ComputeGate::instance().waitOpen();

            arbiterAI::RuntimeOptions opts=selection.runtimeOptions;
            arbiterAI::ErrorCode loadErr=arbiterAI::ArbiterAI::instance().loadModel(
                selection.model,
                variant,
                selection.contextSize,
                &opts);

            if(loadErr==arbiterAI::ErrorCode::Success)
            {
                spdlog::info("Startup default model '{}' loaded successfully after download", selection.model);
                return;
            }

            if(loadErr==arbiterAI::ErrorCode::ModelDownloading)
            {
                continue;
            }

            spdlog::warn("Failed to load startup default model '{}' after download (error={})",
                selection.model,
                static_cast<int>(loadErr));
            return;
        }

        spdlog::warn("Timed out waiting for startup default model '{}' to finish downloading", selection.model);
    }).detach();
}

void scheduleStartupModelLoadAfterDownload(const StartupModelEntry &entry)
{
    std::thread([entry]()
    {
        std::string variant=entry.variant;

        for(int attempt=0; attempt<300; ++attempt)
        {
            std::this_thread::sleep_for(std::chrono::seconds(2));

            std::optional<arbiterAI::LoadedModel> state=
                arbiterAI::ModelRuntime::instance().getModelState(entry.model);
            if(!state.has_value())
            {
                spdlog::warn("Startup model '{}' disappeared while waiting for download", entry.model);
                return;
            }

            if(!state->variant.empty())
                variant=state->variant;

            if(state->state==arbiterAI::ModelState::Downloading)
                continue;

            if(state->state==arbiterAI::ModelState::Loaded||state->state==arbiterAI::ModelState::Ready)
            {
                spdlog::info("Startup model '{}' is ready after background download", entry.model);
                return;
            }

            if(state->state!=arbiterAI::ModelState::Unloaded)
            {
                spdlog::warn("Startup model '{}' ended in unexpected state {}", entry.model, static_cast<int>(state->state));
                return;
            }

            spdlog::info("Startup model '{}' finished downloading; loading now", entry.model);

            arbiterAI::ComputeGate::instance().waitOpen();

            arbiterAI::RuntimeOptions opts=entry.runtimeOptions;
            arbiterAI::ErrorCode loadErr=arbiterAI::ArbiterAI::instance().loadModel(
                entry.model, variant, entry.contextSize, &opts, entry.devices);

            if(loadErr==arbiterAI::ErrorCode::Success)
            {
                spdlog::info("Startup model '{}' loaded successfully after download", entry.model);
                return;
            }
            if(loadErr==arbiterAI::ErrorCode::ModelDownloading)
                continue;

            spdlog::warn("Failed to load startup model '{}' after download (error={})", entry.model, static_cast<int>(loadErr));
            return;
        }

        spdlog::warn("Timed out waiting for startup model '{}' to finish downloading", entry.model);
    }).detach();
}

int64_t parseStorageLimit(const std::string &str)
{
    if(str.empty()||str=="0") return 0;

    char suffix=str.back();
    std::string numStr=str;

    if(suffix=='G'||suffix=='g')
    {
        numStr.pop_back();
        return static_cast<int64_t>(std::stod(numStr)*1073741824);
    }
    if(suffix=='M'||suffix=='m')
    {
        numStr.pop_back();
        return static_cast<int64_t>(std::stod(numStr)*1048576);
    }
    if(suffix=='K'||suffix=='k')
    {
        numStr.pop_back();
        return static_cast<int64_t>(std::stod(numStr)*1024);
    }
    return std::stoll(str);
}

void printUsage()
{
    std::cout<<"Usage: arbiterAI-server [options]\n"
        "\n"
        "Options:\n"
        "  -c, --config <path>   Path to server configuration JSON file (required)\n"
        "  -h, --help            Print this help message\n"
        "\n"
        "See examples/server_config.json for the configuration file format.\n";
}

} // anonymous namespace

int main(int argc, char *argv[])
{
    // ── Parse CLI — only --config and --help ──────────────────────
    std::string configPath;

    for(int i=1; i<argc; ++i)
    {
        std::string arg=argv[i];

        if(arg=="-h"||arg=="--help")
        {
            printUsage();
            return 0;
        }
        if((arg=="-c"||arg=="--config")&&i+1<argc)
        {
            configPath=argv[++i];
        }
        else if(arg.rfind("--config=", 0)==0)
        {
            configPath=arg.substr(9);
        }
        else
        {
            std::cerr<<"Unknown argument: "<<arg<<"\n";
            printUsage();
            return 1;
        }
    }

    if(configPath.empty())
    {
        std::cerr<<"Error: --config <path> is required.\n\n";
        printUsage();
        return 1;
    }

    // ── Load config file ─────────────────────────────────────────
    nlohmann::json cfg;

    try
    {
        std::ifstream file(configPath);

        if(!file.is_open())
        {
            std::cerr<<"Error: cannot open config file: "<<configPath<<"\n";
            return 1;
        }

        cfg=nlohmann::json::parse(file, nullptr, true, true);
    }
    catch(const std::exception &e)
    {
        std::cerr<<"Error parsing config file: "<<e.what()<<"\n";
        return 1;
    }

    // ── Extract settings with defaults ───────────────────────────
    std::string host=cfg.value("host", "0.0.0.0");
    int port=cfg.value("port", 8080);

    std::vector<std::string> modelConfigPaths;
    if(cfg.contains("model_config_paths")&&cfg["model_config_paths"].is_array())
    {
        for(const nlohmann::json &p:cfg["model_config_paths"])
        {
            modelConfigPaths.push_back(p.get<std::string>());
        }
    }
    if(modelConfigPaths.empty())
    {
        modelConfigPaths.push_back("config");
    }

    std::string modelsDir=cfg.value("models_dir", "/models");
    std::string defaultModel=cfg.value("default_model", "");
    std::string defaultVariant=cfg.value("default_variant", "");
    std::map<std::string, StartupDefaultSelection> startupDefaults=parseStartupDefaults(cfg);
    std::string overridePath=cfg.value("override_path", "");
    std::string injectedConfigDir=cfg.value("injected_config_dir", "");
    int ramBudget=cfg.value("ram_budget_mb", 0);
    int maxDownloads=cfg.value("max_concurrent_downloads", 2);

    // Storage
    nlohmann::json storageCfg=cfg.value("storage", nlohmann::json::object());
    std::string storageLimitStr=storageCfg.value("limit", "0");
    bool cleanupEnabled=storageCfg.value("cleanup_enabled", true);
    int cleanupMaxAgeDays=storageCfg.value("cleanup_max_age_days", 30);
    int cleanupIntervalHours=storageCfg.value("cleanup_interval_hours", 24);

    // Hardware
    nlohmann::json hwCfg=cfg.value("hardware", nlohmann::json::object());
    nlohmann::json vramOverrides=hwCfg.value("vram_overrides", nlohmann::json::object());

    std::vector<std::string> defaultBackendPriority;
    if(hwCfg.contains("default_backend_priority")&&hwCfg["default_backend_priority"].is_array())
    {
        for(const nlohmann::json &bp:hwCfg["default_backend_priority"])
        {
            defaultBackendPriority.push_back(bp.get<std::string>());
        }
    }

    // Logging
    nlohmann::json logCfg=cfg.value("logging", nlohmann::json::object());
    std::string logLevel=logCfg.value("level", "info");
    std::string logDir=logCfg.value("directory", "");
    int logRotateHour=logCfg.value("rotate_hour", 0);
    int logRetainDays=logCfg.value("retain_days", 7);

    if(logRotateHour<0||logRotateHour>23) logRotateHour=0;
    if(logRetainDays<1) logRetainDays=1;

    // ── Configure logging ────────────────────────────────────────
    if(logLevel=="trace")       spdlog::set_level(spdlog::level::trace);
    else if(logLevel=="debug")  spdlog::set_level(spdlog::level::debug);
    else if(logLevel=="info")   spdlog::set_level(spdlog::level::info);
    else if(logLevel=="warn")   spdlog::set_level(spdlog::level::warn);
    else if(logLevel=="error")  spdlog::set_level(spdlog::level::err);
    else                        spdlog::set_level(spdlog::level::info);

    auto consoleSink=std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    auto bufferSink=std::make_shared<arbiterAI::server::LogBufferSink>(1000);
    arbiterAI::server::logBufferSinkInstance()=bufferSink;

    std::vector<spdlog::sink_ptr> sinks{consoleSink, bufferSink};

    if(!logDir.empty())
    {
        std::filesystem::create_directories(logDir);
        std::string logPath=logDir+"/arbiterAI-server.log";

        auto fileSink=std::make_shared<spdlog::sinks::daily_file_sink_mt>(
            logPath, logRotateHour, 0, false,
            static_cast<uint16_t>(logRetainDays));
        sinks.push_back(fileSink);
    }

    auto logger=std::make_shared<spdlog::logger>("arbiterAI",
        sinks.begin(), sinks.end());
    logger->set_level(spdlog::get_level());
    spdlog::set_default_logger(logger);

    // Install crash signal handlers for better diagnostics
    auto crashHandler=[](int sig)
    {
        spdlog::critical("FATAL SIGNAL {} ({}) received — aborting",
            sig, (sig==SIGABRT?"SIGABRT":sig==SIGSEGV?"SIGSEGV":"OTHER"));
        spdlog::default_logger()->flush();
        std::signal(sig, SIG_DFL);
        std::raise(sig);
    };
    std::signal(SIGABRT, crashHandler);
    std::signal(SIGSEGV, crashHandler);

    arbiterAI::VersionInfo version=arbiterAI::getVersion();
    spdlog::info("arbiterAI-server {} (built {})", version.toString(), version.buildTime);
    spdlog::info("Loaded config from: {}", configPath);

    if(!logDir.empty())
    {
        spdlog::info("File logging enabled: dir={}, rotate at {:02d}:00, retain {} days",
            logDir, logRotateHour, logRetainDays);
    }

    // ── Initialize ArbiterAI ─────────────────────────────────────
    std::vector<std::filesystem::path> fsPaths;
    for(const std::string &s:modelConfigPaths)
    {
        fsPaths.push_back(s);
    }

    spdlog::info("Initializing ArbiterAI...");

    arbiterAI::ArbiterAI &ai=arbiterAI::ArbiterAI::instance();
    arbiterAI::ErrorCode err=ai.initialize(fsPaths);

    if(err!=arbiterAI::ErrorCode::Success)
    {
        spdlog::error("Failed to initialize ArbiterAI (error={})", static_cast<int>(err));
        return 1;
    }

    spdlog::info("ArbiterAI initialized successfully");

    // ── Restore injected model configs ───────────────────────────
    if(!injectedConfigDir.empty())
    {
        arbiterAI::ModelManager::instance().setInjectedConfigDir(injectedConfigDir);
        int restored=arbiterAI::ModelManager::instance().loadInjectedConfigs();
        if(restored>0)
        {
            spdlog::info("Restored {} injected model config(s)", restored);
        }
    }

    // ── Apply VRAM overrides ─────────────────────────────────────
    for(auto it=vramOverrides.begin(); it!=vramOverrides.end(); ++it)
    {
        int gpuIndex=std::stoi(it.key());
        int vramMb=it.value().get<int>();

        if(vramMb>0)
        {
            arbiterAI::HardwareDetector::instance().setVramOverride(gpuIndex, vramMb);
            spdlog::info("VRAM override set for GPU {}: {} MB", gpuIndex, vramMb);
        }
    }

    // ── Configure StorageManager ─────────────────────────────────
    int64_t storageLimitBytes=parseStorageLimit(storageLimitStr);

    arbiterAI::StorageManager &storage=arbiterAI::StorageManager::instance();
    storage.initialize(modelsDir);

    // ── Models directory for ModelRuntime ─────────────────────────
    arbiterAI::ModelRuntime::instance().setModelsDir(modelsDir);

    if(storageLimitBytes>0)
    {
        storage.setStorageLimit(storageLimitBytes);
        spdlog::info("Storage limit set to {} bytes", storageLimitBytes);
    }

    arbiterAI::CleanupPolicy cleanupPolicy;
    cleanupPolicy.enabled=cleanupEnabled;
    cleanupPolicy.maxAge=std::chrono::hours(cleanupMaxAgeDays*24);
    cleanupPolicy.checkInterval=std::chrono::hours(cleanupIntervalHours);
    storage.setCleanupPolicy(cleanupPolicy);
    spdlog::info("Cleanup policy: enabled={}, maxAge={}d, interval={}h",
        cleanupEnabled, cleanupMaxAgeDays, cleanupIntervalHours);

    // ── RAM budget ───────────────────────────────────────────────
    if(ramBudget>0)
    {
        arbiterAI::ModelRuntime::instance().setReadyRamBudget(ramBudget);
        spdlog::info("Ready model RAM budget set to {} MB", ramBudget);
    }

    // ── Default backend priority ─────────────────────────────────
    if(!defaultBackendPriority.empty())
    {
        arbiterAI::ModelRuntime::instance().setDefaultBackendPriority(defaultBackendPriority);
    }

    // ── Concurrent download limit ────────────────────────────────
    if(maxDownloads>0)
    {
        arbiterAI::ModelRuntime::instance().setMaxConcurrentDownloads(maxDownloads);
        spdlog::info("Max concurrent downloads set to {}", maxDownloads);
    }

    // ── master-mind quiet mode (optional) ────────────────────────
    // Applied before startup loads so they wait while the host must stay
    // quiet. The section is re-read whenever the config file changes.
    arbiterAI::QuietMode quietMode;
    quietMode.apply(cfg);
    quietMode.watchConfigFile(configPath);

    // ── Load startup models ─────────────────────────────────────
    auto loadStartupModels=[&]()
    {
        // A previous server process (e.g. a redeploy) may still be handing its
        // VRAM back; sizing startup models against that reading clamps them.
        arbiterAI::HardwareDetector::instance().refreshUntilVramSettles(std::chrono::seconds(15));
        arbiterAI::SystemInfo startupHardware=arbiterAI::HardwareDetector::instance().getSystemInfo();

        // New format: startup_models array (preferred). Present but empty
        // means "load nothing", not "fall back to startup_defaults".
        std::vector<StartupModelEntry> startupModels=parseStartupModels(cfg);
        bool useStartupModels=cfg.contains("startup_models")&&cfg["startup_models"].is_array();

        if(useStartupModels)
        {
            for(const StartupModelEntry &entry:startupModels)
            {
                std::string devicesStr;
                if(!entry.devices.empty())
                {
                    for(size_t i=0; i<entry.devices.size(); ++i)
                    {
                        if(i>0) devicesStr+=", ";
                        devicesStr+=std::to_string(entry.devices[i]);
                    }
                }
                else
                {
                    devicesStr="auto";
                }

                spdlog::info("Loading startup model: {} (variant: {}, devices: [{}])",
                    entry.model, entry.variant.empty()?"auto":entry.variant, devicesStr);

                arbiterAI::RuntimeOptions startupOpts=entry.runtimeOptions;
                arbiterAI::ErrorCode loadErr=ai.loadModel(
                    entry.model, entry.variant, entry.contextSize, &startupOpts, entry.devices);

                if(loadErr==arbiterAI::ErrorCode::Success)
                {
                    spdlog::info("Startup model '{}' loaded successfully", entry.model);
                }
                else if(loadErr==arbiterAI::ErrorCode::ModelDownloading)
                {
                    spdlog::info("Startup model '{}' is downloading...", entry.model);
                    scheduleStartupModelLoadAfterDownload(entry);
                }
                else
                {
                    spdlog::warn("Failed to load startup model '{}' (error={})", entry.model, static_cast<int>(loadErr));
                }
            }
        }
        else
        {
            // Legacy format: startup_defaults keyed by accelerator
            std::string selectedAccelerator;
            StartupDefaultSelection startupSelection=selectStartupDefault(
                startupHardware,
                startupDefaults,
                defaultBackendPriority,
                defaultModel,
                defaultVariant,
                selectedAccelerator);

            if(!startupSelection.model.empty())
            {
                if(selectedAccelerator.empty())
                {
                    spdlog::info("Loading legacy default model: {} (variant: {})", startupSelection.model, startupSelection.variant.empty()?"auto":startupSelection.variant);
                }
                else
                {
                    spdlog::info("Loading startup default model for {}: {} (variant: {})", selectedAccelerator, startupSelection.model, startupSelection.variant.empty()?"auto":startupSelection.variant);
                }

                arbiterAI::RuntimeOptions startupOpts=startupSelection.runtimeOptions;
                arbiterAI::ErrorCode loadErr=ai.loadModel(
                    startupSelection.model,
                    startupSelection.variant,
                    startupSelection.contextSize,
                    &startupOpts);

                if(loadErr==arbiterAI::ErrorCode::Success)
                {
                    spdlog::info("Startup default model '{}' loaded successfully", startupSelection.model);
                }
                else if(loadErr==arbiterAI::ErrorCode::ModelDownloading)
                {
                    spdlog::info("Startup default model '{}' is downloading...", startupSelection.model);
                    scheduleStartupLoadAfterDownload(startupSelection, selectedAccelerator);
                }
                else
                {
                    spdlog::warn("Failed to load startup default model '{}' (error={})", startupSelection.model, static_cast<int>(loadErr));
                }
            }
        }
    };

    // Startup models load in the background so the server and dashboard come
    // up at once (a big model can take minutes after a cold boot); they show
    // as Loading until ready. While compute is held they wait for it.
    std::atomic<bool> stopping{false};

    if(arbiterAI::ComputeGate::instance().isClosed())
    {
        spdlog::info("Startup model loads deferred until compute resumes ({})",
            arbiterAI::ComputeGate::instance().reason());
    }
    std::thread startupLoad([&loadStartupModels, &stopping]()
    {
        if(arbiterAI::ComputeGate::instance().waitOpen([&stopping]() { return stopping.load(); }))
            loadStartupModels();
    });

    // ── Inference Scheduler ─────────────────────────────────────────
    {
        std::vector<int> gpuIndices;
        auto gpus=arbiterAI::HardwareDetector::instance().getGpus();
        for(const auto &gpu:gpus)
        {
            gpuIndices.push_back(gpu.index);
        }
        arbiterAI::InferenceScheduler::instance().initialize(gpuIndices);
    }


    // ── HTTP server ──────────────────────────────────────────────
    httplib::Server server;

    arbiterAI::server::registerRoutes(server);
    arbiterAI::server::setServerConfigPath(configPath);

    if(!overridePath.empty())
    {
        arbiterAI::server::setOverridePath(overridePath);
        spdlog::info("Runtime model config overrides will be saved to: {}", overridePath);
    }

    spdlog::info("Server endpoints:");
    spdlog::info("  GET  /health                - Health check");
    spdlog::info("  POST /v1/chat/completions   - Chat completions (OpenAI-compatible)");
    spdlog::info("  GET  /v1/models             - List models (OpenAI-compatible)");
    spdlog::info("  GET  /v1/models/:id         - Get model info (OpenAI-compatible)");
    spdlog::info("  POST /v1/embeddings         - Embeddings (OpenAI-compatible)");
    spdlog::info("  GET  /api/models            - Available models + hardware fit");
    spdlog::info("  GET  /api/models/loaded      - Currently loaded models");
    spdlog::info("  POST /api/models/:name/load  - Load a model");
    spdlog::info("  POST /api/models/:name/unload - Unload a model");
    spdlog::info("  POST /api/models/:name/pin     - Pin a model");
    spdlog::info("  POST /api/models/:name/unpin   - Unpin a model");
    spdlog::info("  POST /api/models/config        - Add model config(s)");
    spdlog::info("  PUT  /api/models/config        - Add/update model config(s)");
    spdlog::info("  GET  /api/models/config/:name  - Get model config");
    spdlog::info("  DEL  /api/models/config/:name  - Remove model config");
    spdlog::info("  GET  /api/stats             - System snapshot");
    spdlog::info("  GET  /api/stats/history      - Inference history");
    spdlog::info("  GET  /api/stats/swaps        - Swap history");
    spdlog::info("  GET  /api/scheduler/jobs     - Active scheduler jobs");
    spdlog::info("  GET  /api/hardware           - Hardware info");
    spdlog::info("  POST /api/hardware/vram-override  - Set VRAM override");
    spdlog::info("  DEL  /api/hardware/vram-override/:idx - Clear VRAM override");
    spdlog::info("  GET  /api/storage            - Storage overview");
    spdlog::info("  GET  /api/storage/models     - Downloaded models");
    spdlog::info("  GET  /api/storage/models/:n  - Model storage stats");
    spdlog::info("  POST /api/storage/limit       - Set storage limit");
    spdlog::info("  DEL  /api/models/:n/files     - Delete model files");
    spdlog::info("  POST /api/models/:n/variants/:v/hot-ready    - Set hot ready");
    spdlog::info("  DEL  /api/models/:n/variants/:v/hot-ready    - Clear hot ready");
    spdlog::info("  POST /api/models/:n/variants/:v/protected    - Set protected");
    spdlog::info("  DEL  /api/models/:n/variants/:v/protected    - Clear protected");
    spdlog::info("  GET  /api/storage/cleanup/preview - Preview cleanup");
    spdlog::info("  POST /api/storage/cleanup/run     - Run cleanup");
    spdlog::info("  GET  /api/downloads          - Active downloads");
    spdlog::info("  GET  /dashboard              - Live dashboard");
    spdlog::info("  GET  /dashboard/config       - Startup configuration");

    spdlog::info("Starting server on {}:{}", host, port);
    spdlog::info("Dashboard: http://{}:{}/dashboard", host=="0.0.0.0"?"localhost":host, port);

    bool listenOk=server.listen(host, port);

    stopping=true;
    if(startupLoad.joinable())
        startupLoad.join();
    quietMode.stop();

    // Stop scheduler worker threads before static destruction tears down
    // the singletons (ModelRuntime, TelemetryCollector) they depend on.
    arbiterAI::InferenceScheduler::instance().shutdown();

    if(!listenOk)
    {
        spdlog::error("Failed to start server on {}:{}", host, port);
        return 1;
    }

    return 0;
}
