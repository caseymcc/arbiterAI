#include "routes.h"
#include "dashboard.h"
#include "dashboardAssets.h"
#include "dashboardConfig.h"
#include "logBuffer.h"
#include "updateRoutes.h"
#include "chatRequest.h"
#include "chatCompletionResponse.h"
#include "sessionCacheConfig.h"

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/modelFitCalculator.h"
#include "arbiterAI/hardwareDetector.h"
#include "arbiterAI/telemetryCollector.h"
#include "arbiterAI/storageManager.h"
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/huggingFace.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <ctime>
#include <fstream>
#include <random>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <mutex>
#include <thread>

namespace arbiterAI
{
namespace server
{

namespace
{

std::string g_overridePath;
DrainController *g_drainController=nullptr;
std::string g_serverConfigPath;
std::mutex g_serverConfigMutex;
constexpr const char *STARTUP_ACCELERATOR_CPU="cpu";
constexpr const char *STARTUP_ACCELERATOR_CUDA="cuda";
constexpr const char *STARTUP_ACCELERATOR_VULKAN="vulkan";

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

    if(lower==STARTUP_ACCELERATOR_CPU)
    {
        return STARTUP_ACCELERATOR_CPU;
    }
    if(lower==STARTUP_ACCELERATOR_CUDA)
    {
        return STARTUP_ACCELERATOR_CUDA;
    }
    if(lower==STARTUP_ACCELERATOR_VULKAN)
    {
        return STARTUP_ACCELERATOR_VULKAN;
    }

    return "";
}

nlohmann::json defaultStartupDefaultsJson()
{
    return {
        {STARTUP_ACCELERATOR_CPU, {{"model", ""}, {"variant", ""}, {"context_size", 0}, {"runtime_options", nlohmann::json::object()}}},
        {STARTUP_ACCELERATOR_CUDA, {{"model", ""}, {"variant", ""}, {"context_size", 0}, {"runtime_options", nlohmann::json::object()}}},
        {STARTUP_ACCELERATOR_VULKAN, {{"model", ""}, {"variant", ""}, {"context_size", 0}, {"runtime_options", nlohmann::json::object()}}}
    };
}

nlohmann::json sanitizeStartupDefaults(const nlohmann::json &startupDefaults)
{
    nlohmann::json sanitized=defaultStartupDefaultsJson();

    if(!startupDefaults.is_object())
    {
        return sanitized;
    }

    for(auto it=startupDefaults.begin(); it!=startupDefaults.end(); ++it)
    {
        std::string key=normalizeAcceleratorKey(it.key());
        if(key.empty())
        {
            continue;
        }

        if(it.value().is_string())
        {
            sanitized[key]={
                {"model", it.value().get<std::string>()},
                {"variant", ""},
                {"context_size", 0},
                {"runtime_options", nlohmann::json::object()}
            };
            continue;
        }

        if(!it.value().is_object())
        {
            continue;
        }

        sanitized[key]={
            {"model", it.value().value("model", "")},
            {"variant", it.value().value("variant", "")},
            {"context_size", sanitizeContextSize(it.value().value("context_size", 0))},
            {"runtime_options", it.value().value("runtime_options", nlohmann::json::object())}
        };
    }

    return sanitized;
}

bool hasAccelerator(const SystemInfo &hw, const std::string &accelerator);

int defaultStartupContextSize(const ModelInfo &model)
{
    if(model.contextScaling.has_value()&&model.contextScaling->baseContext>0)
    {
        return model.contextScaling->baseContext;
    }

    return model.contextWindow>0?model.contextWindow:0;
}

int effectiveStartupContextSize(const ModelInfo &model, int requestedContextSize)
{
    if(requestedContextSize>0)
    {
        return requestedContextSize;
    }

    return defaultStartupContextSize(model);
}

SystemInfo filterSystemInfoForAccelerator(const SystemInfo &hw, const std::string &accelerator)
{
    SystemInfo filtered=hw;
    filtered.gpus.clear();

    if(accelerator==STARTUP_ACCELERATOR_CPU)
    {
        return filtered;
    }

    for(const GpuInfo &gpu:hw.gpus)
    {
        if(accelerator==STARTUP_ACCELERATOR_CUDA&&gpu.backend==GpuBackend::CUDA)
        {
            filtered.gpus.push_back(gpu);
        }
        else if(accelerator==STARTUP_ACCELERATOR_VULKAN&&gpu.backend==GpuBackend::Vulkan)
        {
            filtered.gpus.push_back(gpu);
        }
    }

    return filtered;
}

int sumEffectiveFreeMemoryMb(const SystemInfo &hw)
{
    int total=0;

    for(const GpuInfo &gpu:hw.gpus)
    {
        if(gpu.unifiedMemory&&gpu.gpuAccessibleRamFreeMb>0)
        {
            total+=gpu.gpuAccessibleRamFreeMb;
        }
        else
        {
            total+=gpu.vramFreeMb;
        }
    }

    return total;
}

int sumEffectiveTotalMemoryMb(const SystemInfo &hw)
{
    int total=0;

    for(const GpuInfo &gpu:hw.gpus)
    {
        if(gpu.unifiedMemory&&gpu.gpuAccessibleRamMb>0)
        {
            total+=gpu.gpuAccessibleRamMb;
        }
        else
        {
            total+=gpu.vramTotalMb;
        }
    }

    return total;
}

SystemInfo asStartupSystemInfo(const SystemInfo &hw)
{
    SystemInfo startup=hw;
    startup.freeRamMb=hw.totalRamMb;

    for(GpuInfo &gpu:startup.gpus)
    {
        gpu.vramFreeMb=gpu.vramTotalMb;

        if(gpu.unifiedMemory&&gpu.gpuAccessibleRamMb>0)
        {
            gpu.gpuAccessibleRamFreeMb=gpu.gpuAccessibleRamMb;
        }
    }

    return startup;
}

int estimateStartupRequiredVramMb(
    const ModelInfo &model,
    const ModelVariant &variant,
    int requestedContextSize)
{
    int requiredVramMb=variant.minVramMb;

    if(model.contextScaling.has_value()&&model.contextScaling->vramPer1kContextMb>0)
    {
        int effectiveContext=effectiveStartupContextSize(model, requestedContextSize);
        int baseContext=model.contextScaling->baseContext;
        if(effectiveContext<baseContext)
        {
            effectiveContext=baseContext;
        }

        int extraContext=effectiveContext-baseContext;
        if(extraContext>0)
        {
            int extraChunks=(extraContext+1023)/1024;
            requiredVramMb+=extraChunks*model.contextScaling->vramPer1kContextMb;
        }
    }

    return requiredVramMb;
}

int estimateStartupRequiredRamMb(
    const ModelInfo &model,
    const ModelVariant &variant,
    int requestedContextSize)
{
    int requiredRamMb=std::max(
        model.hardwareRequirements.has_value()?model.hardwareRequirements->minSystemRamMb:0,
        variant.fileSizeMb);

    if(model.contextScaling.has_value()&&model.contextScaling->vramPer1kContextMb>0)
    {
        int effectiveContext=effectiveStartupContextSize(model, requestedContextSize);
        int baseContext=model.contextScaling->baseContext;
        if(effectiveContext<baseContext)
        {
            effectiveContext=baseContext;
        }

        int extraContext=effectiveContext-baseContext;
        if(extraContext>0)
        {
            int extraChunks=(extraContext+1023)/1024;
            requiredRamMb+=extraChunks*model.contextScaling->vramPer1kContextMb;
        }
    }

    return requiredRamMb;
}

std::string startupCompatibilityLabel(const std::string &compatibility)
{
    if(compatibility=="likely")
    {
        return "Likely";
    }
    if(compatibility=="tight")
    {
        return "Tight fit";
    }
    if(compatibility=="cloud")
    {
        return "Cloud";
    }
    if(compatibility=="undetected")
    {
        return "No device";
    }

    return "Unlikely";
}

int startupCompatibilitySortRank(const std::string &compatibility)
{
    if(compatibility=="likely")
    {
        return 0;
    }
    if(compatibility=="tight")
    {
        return 1;
    }
    if(compatibility=="cloud")
    {
        return 2;
    }
    if(compatibility=="unlikely")
    {
        return 3;
    }

    return 4;
}

nlohmann::json buildStartupOptionJson(
    const std::string &accelerator,
    const SystemInfo &hw,
    const ModelInfo &model,
    const std::string &variantName,
    int requestedContextSize)
{
    SystemInfo startupHw=asStartupSystemInfo(hw);

    nlohmann::json option={
        {"model", model.model},
        {"variant", variantName},
        {"provider", model.provider},
        {"requested_context_size", sanitizeContextSize(requestedContextSize)},
        {"effective_context_size", effectiveStartupContextSize(model, requestedContextSize)},
        {"max_context_size", 0},
        {"required_vram_mb", 0},
        {"required_ram_mb", 0},
        {"available_vram_mb", 0},
        {"available_ram_mb", startupHw.freeRamMb},
        {"can_run", true},
        {"compatibility", "cloud"},
        {"compatibility_label", "Cloud"},
        {"compatibility_reason", "Provider-managed model; no local download or VRAM requirement."},
        {"sort_rank", startupCompatibilitySortRank("cloud")},
        {"api_format", model.apiFormat}
    };
    if(!model.loraAdapters.empty())
        option["lora_adapters"]=loraAdaptersToJson(model.loraAdapters);

    if(model.variants.empty())
    {
        return option;
    }

    const ModelVariant *selectedVariant=nullptr;
    for(const ModelVariant &candidate:model.variants)
    {
        if(candidate.quantization==variantName)
        {
            selectedVariant=&candidate;
            break;
        }
    }

    if(!selectedVariant)
    {
        option["can_run"]=false;
        option["compatibility"]="unlikely";
        option["compatibility_label"]=startupCompatibilityLabel("unlikely");
        option["compatibility_reason"]="Variant metadata is missing from the live model catalog.";
        option["sort_rank"]=startupCompatibilitySortRank("unlikely");
        return option;
    }

    SystemInfo acceleratorHw=filterSystemInfoForAccelerator(startupHw, accelerator);
    bool acceleratorDetected=hasAccelerator(hw, accelerator);
    int availableVramMb=sumEffectiveTotalMemoryMb(acceleratorHw);
    int requiredVramMb=estimateStartupRequiredVramMb(model, *selectedVariant, requestedContextSize);
    int requiredRamMb=estimateStartupRequiredRamMb(model, *selectedVariant, requestedContextSize);
    int desiredContextSize=effectiveStartupContextSize(model, requestedContextSize);

    option["required_vram_mb"]=requiredVramMb;
    option["required_ram_mb"]=requiredRamMb;
    option["available_vram_mb"]=availableVramMb;
    option["available_ram_mb"]=startupHw.freeRamMb;
    option["base_memory_mb"]=static_cast<int>(selectedVariant->minVramMb);
    option["base_context_size"]=model.contextScaling.has_value()?model.contextScaling->baseContext:0;
    option["memory_per_1k_context_mb"]=model.contextScaling.has_value()?model.contextScaling->vramPer1kContextMb:0;

    if(accelerator==STARTUP_ACCELERATOR_CPU)
    {
        int maxContextSize=model.contextScaling.has_value()
            ? model.contextScaling->maxContext
            : model.contextWindow;
        bool contextFits=maxContextSize<=0||desiredContextSize<=0||desiredContextSize<=maxContextSize;
        bool canRun=requiredRamMb<=startupHw.freeRamMb&&contextFits;
        std::string compatibility=canRun
            ? (requiredRamMb>=static_cast<int>(startupHw.freeRamMb*0.85f)?"tight":"likely")
            : "unlikely";
        std::string reason;

        if(canRun)
        {
            reason="Fits in total system RAM for CPU startup.";
        }
        else if(!contextFits)
        {
            reason="Requested context exceeds the CPU startup limit.";
        }
        else
        {
            reason="Needs more system RAM than the device has for CPU startup.";
        }

        option["max_context_size"]=maxContextSize;
        option["can_run"]=canRun;
        option["compatibility"]=compatibility;
        option["compatibility_label"]=startupCompatibilityLabel(compatibility);
        option["compatibility_reason"]=reason;
        option["sort_rank"]=startupCompatibilitySortRank(compatibility);
        return option;
    }

    ModelFit fit=ModelFitCalculator::calculateModelFit(model, *selectedVariant, acceleratorHw);
    bool contextFits=fit.maxContextSize<=0||desiredContextSize<=0||desiredContextSize<=fit.maxContextSize;
    bool wouldFallbackToCpu=fit.canRun&&fit.gpuIndices.empty();
    bool canRun=acceleratorDetected&&fit.canRun&&!wouldFallbackToCpu&&contextFits&&requiredVramMb<=availableVramMb;
    std::string compatibility;
    std::string reason;

    if(!acceleratorDetected)
    {
        compatibility="undetected";
        reason="No compatible accelerator is currently detected for this startup slot.";
    }
    else if(wouldFallbackToCpu)
    {
        compatibility="unlikely";
        reason="Total VRAM would force a CPU fallback instead of using this accelerator.";
    }
    else if(!fit.canRun)
    {
        compatibility="unlikely";
        if(fit.limitingFactor=="ram")
        {
            reason="Insufficient system RAM for this model on the device.";
        }
        else
        {
            reason="Insufficient total VRAM on the device.";
        }
    }
    else if(!contextFits)
    {
        compatibility="unlikely";
        reason="Requested context is higher than the model can sustain on the device.";
    }
    else if(requiredVramMb>=static_cast<int>(availableVramMb*0.85f))
    {
        compatibility="tight";
        reason="Fits, but VRAM is tight for the requested context.";
    }
    else
    {
        compatibility="likely";
        reason="Fits comfortably on the device for the requested context.";
    }

    option["max_context_size"]=fit.maxContextSize;
    option["can_run"]=canRun;
    option["compatibility"]=compatibility;
    option["compatibility_label"]=startupCompatibilityLabel(compatibility);
    option["compatibility_reason"]=reason;
    option["sort_rank"]=startupCompatibilitySortRank(compatibility);
    return option;
}

std::vector<std::string> parseDefaultBackendPriority(const nlohmann::json &cfg)
{
    std::vector<std::string> priority;

    nlohmann::json hardwareCfg=cfg.value("hardware", nlohmann::json::object());
    if(hardwareCfg.contains("default_backend_priority")&&hardwareCfg["default_backend_priority"].is_array())
    {
        for(const nlohmann::json &backend:hardwareCfg["default_backend_priority"])
        {
            if(backend.is_string())
            {
                priority.push_back(toLowerCopy(backend.get<std::string>()));
            }
        }
    }

    return priority;
}

bool hasAccelerator(const SystemInfo &hw, const std::string &accelerator)
{
    if(accelerator==STARTUP_ACCELERATOR_CPU)
    {
        return true;
    }

    for(const GpuInfo &gpu:hw.gpus)
    {
        if(accelerator==STARTUP_ACCELERATOR_CUDA&&gpu.backend==GpuBackend::CUDA)
        {
            return true;
        }
        if(accelerator==STARTUP_ACCELERATOR_VULKAN&&gpu.backend==GpuBackend::Vulkan)
        {
            return true;
        }
    }

    return false;
}

std::vector<std::string> buildStartupAcceleratorOrder(
    const SystemInfo &hw,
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

    appendIfAvailable(STARTUP_ACCELERATOR_CUDA);
    appendIfAvailable(STARTUP_ACCELERATOR_VULKAN);
    appendIfAvailable(STARTUP_ACCELERATOR_CPU);

    return order;
}

nlohmann::json resolveEffectiveStartupDefault(const nlohmann::json &cfg, const SystemInfo &hw)
{
    nlohmann::json startupDefaults=sanitizeStartupDefaults(cfg.value("startup_defaults", nlohmann::json::object()));
    std::vector<std::string> acceleratorOrder=buildStartupAcceleratorOrder(hw, parseDefaultBackendPriority(cfg));

    for(const std::string &accelerator:acceleratorOrder)
    {
        nlohmann::json entry=startupDefaults.value(accelerator, nlohmann::json::object());
        std::string model=entry.value("model", "");
        if(!model.empty())
        {
            return {
                {"accelerator", accelerator},
                {"model", model},
                {"variant", entry.value("variant", "")},
                {"context_size", sanitizeContextSize(entry.value("context_size", 0))},
                {"runtime_options", entry.value("runtime_options", nlohmann::json::object())}
            };
        }
    }

    return {
        {"accelerator", "legacy"},
        {"model", cfg.value("default_model", "")},
        {"variant", cfg.value("default_variant", "")},
        {"context_size", 0}
    };
}

bool loadServerConfigJson(nlohmann::json &cfg, std::string &error)
{
    if(g_serverConfigPath.empty())
    {
        error="Server config path is not set";
        return false;
    }

    std::ifstream file(g_serverConfigPath);
    if(!file.is_open())
    {
        error="Cannot open server config file";
        return false;
    }

    try
    {
        cfg=nlohmann::json::parse(file, nullptr, true, true);
    }
    catch(const std::exception &e)
    {
        error=e.what();
        return false;
    }

    if(!cfg.is_object())
    {
        error="Server config root must be a JSON object";
        return false;
    }

    return true;
}

bool saveServerConfigJson(const nlohmann::json &cfg, std::string &error)
{
    if(g_serverConfigPath.empty())
    {
        error="Server config path is not set";
        return false;
    }

    std::ofstream file(g_serverConfigPath, std::ios::trunc);
    if(!file.is_open())
    {
        error="Cannot open server config file for writing";
        return false;
    }

    file<<cfg.dump(4)<<std::endl;
    if(!file.good())
    {
        error="Failed to write server config file";
        return false;
    }

    return true;
}

nlohmann::json buildServerConfigResponse(const nlohmann::json &cfg)
{
    HardwareDetector::instance().refresh();
    SystemInfo hw=HardwareDetector::instance().getSystemInfo();

    nlohmann::json detectedAccelerators=nlohmann::json::array();
    for(const std::string &accelerator:buildStartupAcceleratorOrder(hw, parseDefaultBackendPriority(cfg)))
    {
        detectedAccelerators.push_back(accelerator);
    }

    nlohmann::json response={
        {"default_model", cfg.value("default_model", "")},
        {"default_variant", cfg.value("default_variant", "")},
        {"startup_defaults", sanitizeStartupDefaults(cfg.value("startup_defaults", nlohmann::json::object()))},
        {"detected_accelerators", detectedAccelerators},
        {"effective_startup_default", resolveEffectiveStartupDefault(cfg, hw)}
    };

    std::string updatesError;
    UpdatePolicy updatePolicy=configUpdatePolicy(cfg, updatesError);
    response["updates"]=updatePolicyJson(updatePolicy);

    if(cfg.contains("startup_models")&&cfg["startup_models"].is_array())
    {
        response["startup_models"]=cfg["startup_models"];
    }

    return response;
}

/// Serialize a JSON body that may contain model-generated text. Model output can
/// contain invalid UTF-8 — a multi-byte character clipped at a token/length
/// boundary, or a llama.cpp byte-fallback token — and nlohmann's default (strict)
/// dump() throws json.exception.type_error.316 on that. Uncaught, it terminates
/// the whole server (SIGABRT), killing every in-flight request. Serialize with the
/// 'replace' error handler and never let a serialization error escape.
std::string safeDump(const nlohmann::json &j)
{
    try
    {
        return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    }
    catch(const std::exception &e)
    {
        spdlog::error("safeDump: failed to serialize response body: {}", e.what());
        return "{}";
    }
}

/// Generate a unique ID with the given prefix (e.g., "chatcmpl-").
std::string generateId(const std::string &prefix="chatcmpl-")
{
    static std::mt19937_64 rng(std::random_device{}());
    std::uniform_int_distribution<uint64_t> dist;

    std::ostringstream ss;
    ss<<prefix<<std::hex<<std::setfill('0')<<std::setw(16)<<dist(rng);
    return ss.str();
}

nlohmann::json errorJson(const std::string &message, const std::string &type="server_error",
    const std::string &param="", const std::string &code="")
{
    nlohmann::json err={
        {"message", message},
        {"type", type}
    };
    if(!param.empty()) err["param"]=param;
    else err["param"]=nullptr;
    if(!code.empty()) err["code"]=code;
    else err["code"]=nullptr;
    return {{"error", err}};
}

/// A request a locked model blocked: 409, model_locked, and the models that
/// can serve it now in error.available_models
void respondModelLocked(httplib::Response &res, const std::string &message)
{
    nlohmann::json body=errorJson(message, "invalid_request_error", "model", "model_locked");
    body["error"]["available_models"]=ModelRuntime::instance().getAvailableModels();
    res.status=409;
    res.set_content(body.dump(), "application/json");
}

bool waitForChatPreparation(const httplib::Request &request, const std::shared_ptr<InferenceJob> &job)
{
    std::unique_lock<std::mutex> lock(job->completionMutex);
    while(!job->prepared&&!job->complete.load())
    {
        job->completionCv.wait_for(lock, std::chrono::milliseconds(100));
        if(request.is_connection_closed())
        {
            lock.unlock();
            InferenceScheduler::instance().cancel(job->id);
            return false;
        }
    }
    return true;
}

std::string gpuBackendToString(GpuBackend backend)
{
    switch(backend)
    {
        case GpuBackend::CUDA:   return "CUDA";
        case GpuBackend::Vulkan: return "Vulkan";
        default:                 return "None";
    }
}

nlohmann::json gpuInfoToJson(const GpuInfo &gpu)
{
    nlohmann::json j={
        {"index", gpu.index},
        {"name", gpu.name},
        {"backend", gpuBackendToString(gpu.backend)},
        {"vram_total_mb", gpu.vramTotalMb},
        {"vram_free_mb", gpu.vramFreeMb},
        {"compute_capability", gpu.computeCapability},
        {"utilization_percent", gpu.utilizationPercent},
        {"unified_memory", gpu.unifiedMemory},
        {"vram_overridden", gpu.vramOverridden}
    };

    if(gpu.unifiedMemory&&gpu.gpuAccessibleRamMb>0)
    {
        j["gpu_accessible_ram_mb"]=gpu.gpuAccessibleRamMb;
        j["gpu_accessible_ram_free_mb"]=gpu.gpuAccessibleRamFreeMb;
    }

    if(!gpu.memoryHeaps.empty())
    {
        nlohmann::json heaps=nlohmann::json::array();
        for(const MemoryHeapInfo &heap:gpu.memoryHeaps)
        {
            nlohmann::json h={
                {"index", heap.index},
                {"device_local", heap.deviceLocal},
                {"size_mb", heap.sizeMb}
            };
            if(gpu.hasMemoryBudget)
            {
                h["budget_mb"]=heap.budgetMb;
                h["usage_mb"]=heap.usageMb;
            }
            heaps.push_back(h);
        }
        j["memory_heaps"]=heaps;
        j["has_memory_budget"]=gpu.hasMemoryBudget;
    }

    return j;
}

nlohmann::json systemInfoToJson(const SystemInfo &hw)
{
    nlohmann::json gpus=nlohmann::json::array();
    for(const GpuInfo &gpu:hw.gpus)
    {
        nlohmann::json gpuJson=gpuInfoToJson(gpu);

        // Attach matched architecture rule (if any)
        std::optional<GpuBackendRule> rule=ModelManager::instance().findGpuBackendRule(gpu.name);
        if(rule)
        {
            nlohmann::json ruleJson={
                {"name", rule->name}
            };
            if(!rule->disabledBackends.empty())
                ruleJson["disabled_backends"]=rule->disabledBackends;
            if(!rule->backendPriority.empty())
                ruleJson["backend_priority"]=rule->backendPriority;
            gpuJson["architecture_rule"]=ruleJson;
        }

        gpus.push_back(gpuJson);
    }

    return {
        {"total_ram_mb", hw.totalRamMb},
        {"free_ram_mb", hw.freeRamMb},
        {"cpu_cores", hw.cpuCores},
        {"cpu_utilization_percent", hw.cpuUtilizationPercent},
        {"gpus", gpus}
    };
}

std::string modelStateToString(ModelState state)
{
    switch(state)
    {
        case ModelState::Unloaded:    return "Unloaded";
        case ModelState::Downloading: return "Downloading";
        case ModelState::Ready:       return "Ready";
        case ModelState::Loaded:      return "Loaded";
        case ModelState::Unloading:   return "Unloading";
        case ModelState::Loading:     return "Loading";
        default:                      return "Unknown";
    }
}

} // anonymous namespace

nlohmann::json loadedModelToJson(const LoadedModel &m)
{
    nlohmann::json gpuIndices=nlohmann::json::array();
    for(int idx:m.gpuIndices)
    {
        gpuIndices.push_back(idx);
    }

    nlohmann::json j={
        {"model", m.modelName},
        {"variant", m.variant},
        {"state", modelStateToString(m.state)},
        {"vram_usage_mb", m.vramUsageMb},
        {"ram_usage_mb", m.ramUsageMb},
        {"estimated_vram_mb", m.estimatedVramUsageMb},
        {"context_size", m.contextSize},
        {"max_context_size", m.maxContextSize},
        {"gpu_indices", gpuIndices},
        {"pinned", m.pinned},
        {"locked", m.locked},
        {"graph_splits", m.graphSplits},
        {"cpu_mapped_buffer_mb", m.cpuMappedBufferMb}
    };

    if(!m.provider.empty())
    {
        j["provider"]=m.provider;
    }
    if(!m.mode.empty())
    {
        j["mode"]=m.mode;
    }
    if(m.providerManaged)
    {
        // Held in the provider's own cache: no VRAM figures, and it cannot be
        // unloaded through the model-management endpoints.
        j["provider_managed"]=true;
    }

    if(!m.perGpuVramMb.empty())
    {
        nlohmann::json perGpuJson=nlohmann::json::object();
        for(const auto &pair:m.perGpuVramMb)
        {
            perGpuJson[std::to_string(pair.first)]=pair.second;
        }
        j["per_gpu_vram_mb"]=perGpuJson;
    }

    if(!m.deviceAllocations.empty())
    {
        nlohmann::json allocations=nlohmann::json::object();
        for(const auto &pair:m.deviceAllocations)
        {
            allocations[pair.first]={
                {"device_name", pair.second.deviceName},
                {"model_buffer_mb", pair.second.modelBufferMb},
                {"kv_cache_buffer_mb", pair.second.kvCacheBufferMb},
                {"rs_buffer_mb", pair.second.recurrentStateBufferMb},
                {"compute_buffer_mb", pair.second.computeBufferMb},
                {"total_mb", pair.second.totalMb}
            };
        }
        j["device_allocations"]=allocations;
    }

    nlohmann::json activeOpts=runtimeOptionsToJson(m.activeOptions);
    if(!activeOpts.empty())
    {
        j["runtime_options"]=activeOpts;
    }

    if(m.scheduling)
    {
        const SchedulingSnapshot &scheduling=*m.scheduling;
        j["scheduling"]={
            {"capacity", scheduling.capacity},
            {"busy_slots", scheduling.busySlots},
            {"waiting_requests", scheduling.waitingRequests},
            {"estimated_wait_ms", scheduling.estimatedWaitMs
                ?nlohmann::json(*scheduling.estimatedWaitMs):nlohmann::json(nullptr)}
        };
    }

    if(!m.slots.empty())
    {
        nlohmann::json slots=nlohmann::json::array();
        for(const SlotStatus &slot:m.slots)
        {
            slots.push_back({
                {"id", slot.id},
                {"state", slot.state},
                {"job_id", slot.jobId>0?nlohmann::json(slot.jobId):nlohmann::json()},
                {"tokens_used", slot.tokens}
            });
        }
        j["slots"]=slots;
    }

    if(!m.loraAdapters.empty())
    {
        nlohmann::json adapters=nlohmann::json::array();
        for(size_t i=0; i<m.loraAdapters.size(); ++i)
        {
            adapters.push_back({
                {"id", static_cast<int>(i)},
                {"name", m.loraAdapters[i].name},
                {"scale", m.loraAdapters[i].scale}
            });
        }
        j["lora_adapters"]=adapters;
    }

    return j;
}

namespace
{

nlohmann::json inferenceStatsToJson(const InferenceStats &s)
{
    return {
        {"model", s.model},
        {"variant", s.variant},
        {"job_id", s.jobId},
        {"cancelled", s.cancelled},
        {"tokens_per_second", s.tokensPerSecond},
        {"prompt_tokens_per_second", s.promptTokensPerSecond},
        {"generation_tokens_per_second", s.generationTokensPerSecond},
        {"prompt_tokens", s.promptTokens},
        {"cached_prompt_tokens", s.cachedPromptTokens},
        {"completion_tokens", s.completionTokens},
        {"latency_ms", s.latencyMs},
        {"total_time_ms", s.totalTimeMs},
        {"prompt_time_ms", s.promptTimeMs},
        {"generation_time_ms", s.generationTimeMs},
        {"draft_tokens", s.draftTokens},
        {"draft_accepted_tokens", s.draftAcceptedTokens},
        // Modality-aware fields (non-token engines). Clients group by
        // (model, variant, hardware) to benchmark/normalize STT/image speed.
        {"modality", s.modality},
        {"images_generated", s.imagesGenerated},
        {"image_steps", s.imageSteps},
        {"audio_seconds", s.audioSeconds},
        {"audio_characters", s.audioCharacters},
        {"realtime_factor", s.realtimeFactor},
        {"steps_per_second", s.stepsPerSecond},
        {"cost", s.cost}
    };
}

/// llama-server's timings object of a finished job of a local model: prompt_n
/// the prompt tokens processed, cache_n those cache_prompt reused; draft_n
/// and draft_n_accepted when it speculated
nlohmann::json jobTimingsJson(const InferenceJob &job)
{
    const int predicted=job.completionTokens.load();
    nlohmann::json j={
        {"cache_n", job.cachedPromptTokens},
        {"prompt_n", job.promptTokens-job.cachedPromptTokens},
        {"prompt_ms", job.promptTimeMs},
        {"prompt_per_second", InferenceStats::promptRate(job.promptTokens, job.cachedPromptTokens, job.promptTimeMs)},
        {"predicted_n", predicted},
        {"predicted_ms", job.generationTimeMs},
        {"predicted_per_second", job.generationTimeMs>0.0?predicted/(job.generationTimeMs/1000.0):0.0}
    };
    if(job.draftTokens>0)
    {
        j["draft_n"]=job.draftTokens;
        j["draft_n_accepted"]=job.draftAcceptedTokens;
    }
    return j;
}

void addCachedPromptTokens(nlohmann::json &usage, const nlohmann::json &timings)
{
    if(timings.contains("cache_n"))
    {
        usage["prompt_tokens_details"]={{"cached_tokens", timings.at("cache_n")}};
    }
}

nlohmann::json swapEventToJson(const SwapEvent &e)
{
    return {
        {"from", e.from},
        {"to", e.to},
        {"time_ms", e.timeMs}
    };
}

nlohmann::json modelFitToJson(const ModelFit &f)
{
    nlohmann::json gpuIndices=nlohmann::json::array();
    for(int idx:f.gpuIndices)
    {
        gpuIndices.push_back(idx);
    }

    return {
        {"model", f.model},
        {"variant", f.variant},
        {"can_run", f.canRun},
        {"max_context_size", f.maxContextSize},
        {"limiting_factor", f.limitingFactor},
        {"estimated_vram_mb", f.estimatedVramUsageMb},
        {"gpu_indices", gpuIndices}
    };
}

std::string errorCodeToString(ErrorCode code)
{
    switch(code)
    {
        case ErrorCode::Success:             return "success";
        case ErrorCode::ModelNotFound:       return "model_not_found";
        case ErrorCode::ModelNotLoaded:      return "model_not_loaded";
        case ErrorCode::ModelLoadError:      return "model_load_error";
        case ErrorCode::ModelDownloading:    return "model_downloading";
        case ErrorCode::ModelDownloadFailed: return "model_download_failed";
        case ErrorCode::InsufficientStorage: return "insufficient_storage";
        case ErrorCode::UnknownModel:        return "unknown_model";
        case ErrorCode::UnsupportedProvider: return "unsupported_provider";
        case ErrorCode::InvalidRequest:      return "invalid_request";
        case ErrorCode::NetworkError:        return "network_error";
        case ErrorCode::InvalidResponse:     return "invalid_response";
        case ErrorCode::NotImplemented:      return "not_implemented";
        case ErrorCode::GenerationError:     return "generation_error";
        case ErrorCode::ApiKeyNotFound:      return "api_key_not_found";
        case ErrorCode::ServerOverloaded:    return "server_overloaded";
        case ErrorCode::Cancelled:           return "cancelled";
        case ErrorCode::ModelLocked:         return "model_locked";
        default:                             return "unknown_error";
    }
}

void respondCompletionError(httplib::Response &res, ErrorCode error, const std::string &detail,
    const CompletionRequest &request)
{
    if(error==ErrorCode::ModelLocked)
    {
        respondModelLocked(res, detail);
        return;
    }
    int status=500;
    std::string type="server_error";
    if(error==ErrorCode::UnknownModel||error==ErrorCode::ModelNotFound)
    {
        status=404;
        type="invalid_request_error";
    }
    else if(error==ErrorCode::InvalidRequest)
    {
        status=400;
        type="invalid_request_error";
    }
    else if(error==ErrorCode::ServerOverloaded||error==ErrorCode::ModelDownloading)
        status=503;
    const std::string code=errorCodeToString(error);
    const std::string message="Completion failed: "+code+(detail.empty()?"":" — "+detail);
    const std::string param=error==ErrorCode::InvalidRequest&&request.enable_thinking.has_value()
        &&detail.find("enable_thinking")!=std::string::npos
        ?"chat_template_kwargs.enable_thinking":"";
    res.status=status;
    res.set_content(errorJson(message, type, param, code).dump(), "application/json");
}

/// Parse a model identifier that may contain a ":variant" suffix.
/// Examples:
///   "Qwen3.5-27B:Q4_K_M" → ("Qwen3.5-27B", "Q4_K_M")
///   "gpt-4"               → ("gpt-4", "")
///   "gpt-oss-120b:Q8_0"   → ("gpt-oss-120b", "Q8_0")
/// Uses rfind to handle model names that may themselves contain colons.
std::pair<std::string, std::string> parseModelVariant(const std::string &modelId)
{
    // Only split on ':' if the suffix looks like a quantization variant
    // (starts with Q, F, IQ, or BF — e.g. Q4_K_M, F16, IQ4_XS, BF16).
    // This avoids breaking model names that contain colons for other reasons.
    size_t pos=modelId.rfind(':');
    if(pos!=std::string::npos&&pos+1<modelId.size())
    {
        std::string suffix=modelId.substr(pos+1);
        char first=suffix[0];

        if(first=='Q'||first=='q'||first=='F'||first=='f'
            ||(suffix.size()>=2&&(suffix.substr(0, 2)=="IQ"||suffix.substr(0, 2)=="iq"
                ||suffix.substr(0, 2)=="BF"||suffix.substr(0, 2)=="bf")))
        {
            return {modelId.substr(0, pos), suffix};
        }
    }
    return {modelId, ""};
}

/// A single tool call extracted from harmony output.
struct HarmonyToolCall {
    std::string name;       // Function name (e.g. "get_current_weather")
    std::string arguments;  // JSON arguments string
};

/// Result of parsing harmony format text into separate channels.
struct HarmonyParseResult {
    std::string content;                    // "final" channel → assistant content
    std::string reasoningContent;           // "analysis" channel → reasoning/thinking
    std::vector<HarmonyToolCall> toolCalls; // tool calls from commentary channel
    bool hasToolCall=false;                 // Whether output ended with <|call|>
};

/// Parse the header portion of a harmony message to extract channel and recipient.
/// Header format: "channel_name" or "channel_name to=recipient"
/// Also handles <|constrain|> before <|message|>.
struct HarmonyHeader {
    std::string channel;
    std::string recipient; // e.g. "functions.get_current_weather"
};

HarmonyHeader parseHarmonyHeader(const std::string &headerStr)
{
    HarmonyHeader header;
    std::string str=headerStr;

    // Strip trailing <|constrain|>... portion (everything after space+<|constrain|>)
    size_t constrainPos=str.find("<|constrain|>");
    if(constrainPos!=std::string::npos)
    {
        str=str.substr(0, constrainPos);
    }

    // Trim trailing whitespace
    while(!str.empty()&&(str.back()==' '||str.back()=='\t'))
        str.pop_back();

    // Check for "to=" in the header
    size_t toPos=str.find(" to=");
    if(toPos!=std::string::npos)
    {
        header.channel=str.substr(0, toPos);
        header.recipient=str.substr(toPos+4);
    }
    else
    {
        // Check if recipient is specified without space: "commentary to=functions.x"
        toPos=str.find("to=");
        if(toPos!=std::string::npos&&toPos>0)
        {
            header.channel=str.substr(0, toPos);
            // Trim trailing space from channel
            while(!header.channel.empty()&&header.channel.back()==' ')
                header.channel.pop_back();
            header.recipient=str.substr(toPos+3);
        }
        else
        {
            header.channel=str;
        }
    }

    return header;
}

/// Parse harmony format output into separate content channels and tool calls.
/// Harmony format uses tags like:
///   <|channel|>analysis<|message|>...reasoning...<|end|>
///   <|channel|>final<|message|>...response...<|return|>
///   <|channel|>commentary to=functions.name <|constrain|>json<|message|>{"args"}<|call|>
HarmonyParseResult parseHarmonyFormat(const std::string &text)
{
    HarmonyParseResult result;
    std::string remaining=text;

    // Check if output ended with <|call|>
    if(remaining.size()>=8&&remaining.substr(remaining.size()-8)=="<|call|>")
    {
        result.hasToolCall=true;
        remaining=remaining.substr(0, remaining.size()-8);
    }

    // Parse all channel blocks
    while(!remaining.empty())
    {
        // Find channel tag
        size_t channelPos=remaining.find("<|channel|>");
        if(channelPos==std::string::npos)
        {
            // No more channels; if we haven't extracted anything yet, treat as plain content
            if(result.content.empty()&&result.reasoningContent.empty()&&result.toolCalls.empty())
            {
                result.content=remaining;
            }
            break;
        }

        size_t channelNameStart=channelPos+11; // length of "<|channel|>"
        size_t messagePos=remaining.find("<|message|>", channelNameStart);
        if(messagePos==std::string::npos)
        {
            break;
        }

        // Extract header between <|channel|> and <|message|>
        std::string headerStr=remaining.substr(channelNameStart, messagePos-channelNameStart);
        HarmonyHeader header=parseHarmonyHeader(headerStr);

        size_t contentStart=messagePos+11; // length of "<|message|>"

        // Find end of this message block — could be <|end|>, <|call|>, or next <|start|>
        size_t endPos=remaining.find("<|end|>", contentStart);
        size_t callPos=remaining.find("<|call|>", contentStart);
        size_t nextStartPos=remaining.find("<|start|>", contentStart);

        std::string messageContent;
        size_t nextBlockStart;
        bool isCallEnd=false;

        // Find the nearest end marker
        size_t nearestEnd=std::string::npos;
        if(endPos!=std::string::npos) nearestEnd=endPos;
        if(callPos!=std::string::npos&&(nearestEnd==std::string::npos||callPos<nearestEnd))
        {
            nearestEnd=callPos;
            isCallEnd=true;
        }

        if(nearestEnd!=std::string::npos&&(nextStartPos==std::string::npos||nearestEnd<nextStartPos))
        {
            messageContent=remaining.substr(contentStart, nearestEnd-contentStart);
            if(isCallEnd)
                nextBlockStart=nearestEnd+8; // length of "<|call|>"
            else
                nextBlockStart=nearestEnd+7; // length of "<|end|>"
        }
        else if(nextStartPos!=std::string::npos)
        {
            messageContent=remaining.substr(contentStart, nextStartPos-contentStart);
            nextBlockStart=nextStartPos;
        }
        else
        {
            messageContent=remaining.substr(contentStart);
            nextBlockStart=remaining.size();
        }

        // Route to appropriate field based on channel name
        if(header.channel=="final")
        {
            if(!result.content.empty())
                result.content+=messageContent;
            else
                result.content=messageContent;
        }
        else if(header.channel=="analysis")
        {
            if(!result.reasoningContent.empty())
                result.reasoningContent+="\n"+messageContent;
            else
                result.reasoningContent=messageContent;
        }
        else if(header.channel=="commentary")
        {
            // Commentary with a recipient = tool call
            if(!header.recipient.empty())
            {
                // Extract function name from "functions.{name}"
                std::string funcName=header.recipient;
                size_t dotPos=funcName.find('.');
                if(dotPos!=std::string::npos)
                {
                    funcName=funcName.substr(dotPos+1);
                }

                HarmonyToolCall tc;
                tc.name=funcName;
                tc.arguments=messageContent;
                result.toolCalls.push_back(std::move(tc));
                result.hasToolCall=true;
            }
            else
            {
                // Commentary without recipient = preamble (show to user as content)
                if(!result.content.empty())
                    result.content+=messageContent;
                else
                    result.content=messageContent;
            }
        }

        remaining=remaining.substr(nextBlockStart);
    }

    return result;
}

/// Streaming harmony format parser. Buffers tokens and emits content as channels are identified.
/// Handles tool calls by accumulating them internally.
class HarmonyStreamParser {
public:
    /// Feed a new token chunk. Returns content to emit to the client (final channel text only).
    /// Reasoning content and tool calls are accumulated internally.
    std::string feed(const std::string &chunk)
    {
        m_buffer+=chunk;
        std::string output;

        while(true)
        {
            if(m_inMessage)
            {
                // Look for end-of-message markers
                size_t endPos=m_buffer.find("<|end|>");
                size_t callPos=m_buffer.find("<|call|>");
                size_t startPos=m_buffer.find("<|start|>");

                // Find nearest end marker
                size_t endOfContent=std::string::npos;
                bool isCallEnd=false;

                if(endPos!=std::string::npos)
                    endOfContent=endPos;
                if(callPos!=std::string::npos&&(endOfContent==std::string::npos||callPos<endOfContent))
                {
                    endOfContent=callPos;
                    isCallEnd=true;
                }
                if(startPos!=std::string::npos&&(endOfContent==std::string::npos||startPos<endOfContent))
                {
                    endOfContent=startPos;
                    isCallEnd=false;
                }

                if(endOfContent!=std::string::npos)
                {
                    std::string content=m_buffer.substr(0, endOfContent);
                    routeContent(content, output);

                    // If this was a tool call ending
                    if(isCallEnd&&!m_currentRecipient.empty())
                    {
                        std::string funcName=m_currentRecipient;
                        size_t dotPos=funcName.find('.');
                        if(dotPos!=std::string::npos)
                            funcName=funcName.substr(dotPos+1);

                        HarmonyToolCall tc;
                        tc.name=funcName;
                        tc.arguments=m_currentContent;
                        m_toolCalls.push_back(std::move(tc));
                        m_hasToolCall=true;
                        m_currentContent.clear();
                    }

                    m_inMessage=false;
                    m_currentChannel.clear();
                    m_currentRecipient.clear();

                    if(endOfContent==callPos)
                        m_buffer=m_buffer.substr(endOfContent+8);
                    else if(endOfContent==endPos)
                        m_buffer=m_buffer.substr(endOfContent+7);
                    else
                        m_buffer=m_buffer.substr(endOfContent); // <|start|> — don't consume it
                }
                else
                {
                    // Check if buffer might contain a partial tag
                    size_t possibleTag=m_buffer.find("<|");
                    if(possibleTag!=std::string::npos&&possibleTag>0)
                    {
                        // Emit everything before the potential tag
                        std::string safe=m_buffer.substr(0, possibleTag);
                        routeContent(safe, output);
                        m_buffer=m_buffer.substr(possibleTag);
                    }
                    else if(possibleTag==std::string::npos&&!m_buffer.empty())
                    {
                        // No potential tag at all — emit everything
                        routeContent(m_buffer, output);
                        m_buffer.clear();
                    }
                    break;
                }
            }
            else
            {
                // Look for channel start
                size_t channelPos=m_buffer.find("<|channel|>");
                if(channelPos==std::string::npos)
                {
                    // Skip past <|start|> tags and role text
                    size_t startTag=m_buffer.find("<|start|>");
                    if(startTag!=std::string::npos)
                    {
                        m_buffer=m_buffer.substr(startTag+9);
                        // Skip role text (e.g. "assistant")
                        size_t nextTag=m_buffer.find("<|");
                        if(nextTag!=std::string::npos)
                            m_buffer=m_buffer.substr(nextTag);
                        else
                            break;
                        continue;
                    }
                    break;
                }

                // Skip anything before <|channel|> (e.g. role text after <|start|>)
                size_t channelNameStart=channelPos+11;
                size_t messagePos=m_buffer.find("<|message|>", channelNameStart);
                if(messagePos==std::string::npos)
                {
                    break; // Wait for more data
                }

                // Parse header
                std::string headerStr=m_buffer.substr(channelNameStart, messagePos-channelNameStart);
                HarmonyHeader header=parseHarmonyHeader(headerStr);

                m_currentChannel=header.channel;
                m_currentRecipient=header.recipient;
                m_currentContent.clear();
                m_inMessage=true;
                m_buffer=m_buffer.substr(messagePos+11);
            }
        }

        return output;
    }

    /// Get accumulated reasoning content after streaming completes.
    const std::string &getReasoningContent() const { return m_reasoning; }

    /// Get tool calls extracted during streaming.
    const std::vector<HarmonyToolCall> &getToolCalls() const { return m_toolCalls; }

    /// Whether the output contained a tool call.
    bool hasToolCall() const { return m_hasToolCall; }

private:
    void routeContent(const std::string &content, std::string &output)
    {
        if(content.empty()) return;

        if(m_currentChannel=="final")
        {
            output+=content;
        }
        else if(m_currentChannel=="analysis")
        {
            m_reasoning+=content;
        }
        else if(m_currentChannel=="commentary")
        {
            if(!m_currentRecipient.empty())
            {
                // Accumulate tool call arguments
                m_currentContent+=content;
            }
            else
            {
                // Preamble commentary — show to user
                output+=content;
            }
        }
    }

    std::string m_buffer;
    std::string m_currentChannel;
    std::string m_currentRecipient;
    std::string m_currentContent; // Current tool call content being accumulated
    std::string m_reasoning;
    std::vector<HarmonyToolCall> m_toolCalls;
    bool m_inMessage=false;
    bool m_hasToolCall=false;
};

/// Check if a model uses harmony API format.
bool isHarmonyFormat(const std::string &modelName)
{
    ModelInfo info;
    if(ArbiterAI::instance().getModelInfo(modelName, info)==ErrorCode::Success)
    {
        return info.apiFormat=="harmony";
    }
    return false;
}

bool isLocalModel(const std::string &modelName)
{
    ModelInfo info;
    if(ArbiterAI::instance().getModelInfo(modelName, info)==ErrorCode::Success)
    {
        return info.provider=="llama";
    }
    return false;
}

} // anonymous namespace

nlohmann::json localChatCompletionAccounting(const InferenceJob &job)
{
    Usage usage;
    usage.prompt_tokens=job.promptTokens;
    usage.completion_tokens=job.completionTokens.load();
    usage.total_tokens=job.promptTokens+job.completionTokens.load();
    usage.draft_tokens=job.draftTokens;
    usage.draft_accepted_tokens=job.draftAcceptedTokens;
    nlohmann::json accounting={{"usage", nlohmann::json(usage)}, {"timings", jobTimingsJson(job)}};
    addCachedPromptTokens(accounting["usage"], accounting.at("timings"));
    return accounting;
}

ErrorCode readLocalChatCompletionStreamResult(const InferenceJob &job,
    int &promptTokens, int &completionTokens, std::string &finishReason,
    nlohmann::json &timings)
{
    ErrorCode err=ErrorCode::Cancelled;
    if(job.channel->isDone())
    {
        err=job.streamedResult(promptTokens, finishReason);
        timings=jobTimingsJson(job);
    }
    completionTokens=job.completionTokens.load();
    return err;
}

bool chatCompletionIncludesUsage(const nlohmann::json &request)
{
    bool includeUsage=false;
    if(request.contains("stream_options") && request.at("stream_options").is_object())
    {
        includeUsage=request.at("stream_options").value("include_usage", false);
    }
    return includeUsage;
}

void writeChatCompletionStreamEnd(httplib::DataSink &sink,
    const std::string &requestId, std::time_t created, const std::string &model,
    const std::string &finishReason, bool includeUsage, int promptTokens,
    int completionTokens, const nlohmann::json &timings)
{
    // Send final chunk with finish_reason
    nlohmann::json finishChunk={
        {"id", requestId},
        {"object", "chat.completion.chunk"},
        {"created", created},
        {"model", model},
        {"system_fingerprint", nullptr},
        {"choices", {{
            {"index", 0},
            {"delta", nlohmann::json::object()},
            {"finish_reason", finishReason}
        }}}
    };
    if(!timings.is_null())
        finishChunk["timings"]=timings;
    std::string finishLine="data: "+finishChunk.dump()+"\n\n";
    sink.write(finishLine.c_str(), finishLine.length());

    // Send usage chunk if requested
    if(includeUsage)
    {
        nlohmann::json usageChunk={
            {"id", requestId},
            {"object", "chat.completion.chunk"},
            {"created", created},
            {"model", model},
            {"system_fingerprint", nullptr},
            {"choices", nlohmann::json::array()},
            {"usage", {
                {"prompt_tokens", promptTokens},
                {"completion_tokens", completionTokens},
                {"total_tokens", promptTokens+completionTokens}
            }}
        };
        addCachedPromptTokens(usageChunk["usage"], timings);
        if(timings.contains("draft_n"))
        {
            usageChunk["usage"]["draft_tokens"]=timings["draft_n"];
            usageChunk["usage"]["draft_accepted_tokens"]=timings["draft_n_accepted"];
        }
        std::string usageLine="data: "+usageChunk.dump()+"\n\n";
        sink.write(usageLine.c_str(), usageLine.length());
    }

    std::string done="data: [DONE]\n\n";
    sink.write(done.c_str(), done.length());
}

// ========== Override Path ==========

void setServerConfigPath(const std::string &path)
{
    std::lock_guard<std::mutex> lock(g_serverConfigMutex);
    g_serverConfigPath=path;
}

void setOverridePath(const std::string &path)
{
    g_overridePath=path;
}

// ========== Route Registration ==========

void handleGetSchedulerJobs(const httplib::Request &, httplib::Response &res);

void setDrainController(DrainController *drainController)
{
    g_drainController=drainController;
}

void registerRoutes(RequestLimitsServer &server, const OriginPolicy &originPolicy,
    size_t requestBodyLimit, DrainController *drainController)
{
    configureRequestLimits(server, requestBodyLimit, drainController, originPolicy);

    server.Options(R"(.*)", [originPolicy](const httplib::Request &req, httplib::Response &res)
    {
        handleOriginPreflight(originPolicy, req, res);
    });

    server.set_post_routing_handler([originPolicy](const httplib::Request &req, httplib::Response &res)
    {
        applyCorsHeaders(originPolicy, req, res);
    });

    // Health check
    server.Get("/health", handleHealth);
    server.Get("/v1/health", handleHealth);

    // Version
    server.Get("/api/version", handleGetVersion);
    registerUpdateRoutes(server);

    // Server config
    server.Get("/api/server/config", handleGetServerConfig);
    server.Put("/api/server/config", handleSetServerConfig);
    server.Get("/api/server/startup-options", handleGetStartupOptions);

    // Chat completions (OpenAI-compatible)
    server.Post("/v1/chat/completions", handleChatCompletions);
    server.Get("/v1/models", handleListModelsV1);
    server.Get(R"(/v1/models/([^/]+))", handleGetModelV1);

    // Embeddings (OpenAI-compatible)
    server.Post("/v1/embeddings", handleEmbeddings);

    // Multimodal: audio / image (OpenAI-compatible)
    server.Post("/v1/audio/transcriptions", handleAudioTranscriptions);
    server.Post("/v1/audio/embeddings", handleAudioEmbeddings);
    server.Post("/v1/audio/classify", handleAudioClassify);
    server.Post("/v1/audio/speech", handleAudioSpeech);
    server.Post("/v1/images/generations", handleImageGenerations);

    // Model management
    server.Get("/api/models", handleGetModels);
    server.Get("/api/models/loaded", handleGetLoadedModels);
    server.Post(R"(/api/models/([^/]+)/load)", handleLoadModel);
    server.Post(R"(/api/models/([^/]+)/unload)", handleUnloadModel);
    server.Post(R"(/api/models/([^/]+)/pin)", handlePinModel);
    server.Post(R"(/api/models/([^/]+)/unpin)", handleUnpinModel);
    server.Post(R"(/api/models/([^/]+)/lock)", handleLockModel);
    server.Post(R"(/api/models/([^/]+)/unlock)", handleUnlockModel);
    server.Post(R"(/api/models/([^/]+)/download)", handleDownloadModel);
    server.Get(R"(/api/models/([^/]+)/download)", handleGetDownloadStatus);
    server.Delete(R"(/api/models/([^/]+)/download)", handleCancelDownload);
    server.Get(R"(/api/models/([^/]+)/lora)", handleGetLora);
    server.Post(R"(/api/models/([^/]+)/lora)", handleSetLora);

    // Model config injection
    server.Post("/api/models/config", handleAddModelConfig);
    server.Put("/api/models/config", handleUpdateModelConfig);
    server.Get(R"(/api/models/config/([^/]+))", handleGetModelConfig);
    server.Delete(R"(/api/models/config/([^/]+))", handleDeleteModelConfig);

    // Add models from Hugging Face
    server.Get("/api/huggingface/inspect", handleInspectHuggingFace);
    server.Post("/api/huggingface/add", handleAddHuggingFace);

    // Telemetry
    server.Get("/api/stats", handleGetStats);
    server.Get("/api/stats/history", handleGetStatsHistory);
    server.Get("/api/stats/swaps", handleGetStatsSwaps);
    server.Get("/api/scheduler/jobs", handleGetSchedulerJobs);
    server.Get("/api/hardware", handleGetHardware);
    server.Post("/api/hardware/vram-override", handleSetVramOverride);
    server.Delete(R"(/api/hardware/vram-override/(\d+))", handleClearVramOverride);

    // Logs
    server.Get("/api/logs", handleGetLogs);

    // Runtime options
    server.Get("/api/runtime-options", handleGetRuntimeOptions);

    // Storage management
    server.Get("/api/storage", handleGetStorage);
    server.Get("/api/storage/models", handleGetStorageModels);
    server.Get(R"(/api/storage/models/([^/]+)/([^/]+))", handleGetStorageModelVariant);
    server.Get(R"(/api/storage/models/([^/]+))", handleGetStorageModel);
    server.Post("/api/storage/limit", handleSetStorageLimit);
    server.Delete(R"(/api/models/([^/]+)/files)", handleDeleteModelFiles);
    server.Post(R"(/api/models/([^/]+)/variants/([^/]+)/hot-ready)", handleSetHotReady);
    server.Delete(R"(/api/models/([^/]+)/variants/([^/]+)/hot-ready)", handleClearHotReady);
    server.Post(R"(/api/models/([^/]+)/variants/([^/]+)/protected)", handleSetProtected);
    server.Delete(R"(/api/models/([^/]+)/variants/([^/]+)/protected)", handleClearProtected);
    server.Get("/api/storage/cleanup/preview", handleGetCleanupPreview);
    server.Post("/api/storage/cleanup/run", handleRunCleanup);
    server.Get("/api/storage/cleanup/config", handleGetCleanupConfig);
    server.Put("/api/storage/cleanup/config", handleSetCleanupConfig);
    server.Get("/api/downloads", handleGetActiveDownloads);

    // Dashboard
    registerDashboardRoutes(server);

    // The HTML pages the web dashboard replaced, kept for what it lacks so far
    server.Get("/dashboard/classic", [](const httplib::Request &, httplib::Response &res) { res.set_content(DASHBOARD_HTML, "text/html"); });
    server.Get("/dashboard/classic/config", [](const httplib::Request &, httplib::Response &res) { res.set_content(DASHBOARD_CONFIG_HTML, "text/html"); });
    server.Get("/dashboard/classic/storage", [](const httplib::Request &, httplib::Response &res) { res.set_content(DASHBOARD_STORAGE_HTML, "text/html"); });

    spdlog::info("Registered all HTTP routes");
}

// ========== Chat Completions ==========

void handleChatCompletions(const httplib::Request &req, httplib::Response &res)
{
    nlohmann::json requestJson;
    bool parsingPriority=false;

    try
    {
        // Numeric overflow throws before a value reaches normal field validation.
        requestJson=nlohmann::json::parse(req.body,
            [&parsingPriority](int depth, nlohmann::json::parse_event_t event, nlohmann::json &value)
            {
                if(depth==1 && event==nlohmann::json::parse_event_t::key)
                    parsingPriority=value=="priority";
                return true;
            });
    }
    catch(const nlohmann::json::parse_error &e)
    {
        res.status=400;
        res.set_content(errorJson("Failed to parse JSON body", "invalid_request_error", "", "parse_error").dump(), "application/json");
        return;
    }
    catch(const nlohmann::json::out_of_range &)
    {
        res.status=400;
        if(parsingPriority)
            res.set_content(errorJson("priority must be an integer in [-2147483648, 2147483647]",
                "invalid_request_error", "priority", "invalid_request").dump(), "application/json");
        else
            res.set_content(errorJson("Failed to parse JSON body", "invalid_request_error", "", "parse_error").dump(),
                "application/json");
        return;
    }

    CompletionRequest arbiterRequest;

    try
    {
        std::optional<std::string> affinityHeader;
        if(!requestJson.contains("prompt_cache_key") && req.has_header("x-session-affinity"))
            affinityHeader=req.get_header_value("x-session-affinity");
        RequestError affinityError;
        if(!parsePromptCacheKey(requestJson, affinityHeader, arbiterRequest.prompt_cache_key, affinityError))
        {
            res.status=400;
            res.set_content(errorJson(affinityError.message, "invalid_request_error",
                affinityError.param, affinityError.code).dump(), "application/json");
            return;
        }

        std::string thinkingErrorParam;
        if(parseCompletionEnableThinking(requestJson, arbiterRequest.enable_thinking, thinkingErrorParam)!=ErrorCode::Success)
        {
            res.status=400;
            const std::string detail=thinkingErrorParam+" must be a JSON "
                +(thinkingErrorParam=="chat_template_kwargs"?"object":"boolean");
            res.set_content(errorJson(detail, "invalid_request_error", thinkingErrorParam, "invalid_request").dump(),
                "application/json");
            return;
        }
        if(parseCompletionPriority(requestJson, arbiterRequest.priority)!=ErrorCode::Success)
        {
            res.status=400;
            res.set_content(errorJson("priority must be an integer in [-2147483648, 2147483647]",
                "invalid_request_error", "priority", "invalid_request").dump(), "application/json");
            return;
        }
        arbiterRequest.model=requestJson.at("model");
        spdlog::info("Chat completion from {} ({}): model='{}' stream={}",
            req.remote_addr, req.get_header_value("User-Agent"), arbiterRequest.model,
            requestJson.value("stream", false));

        // Parse "model:variant" syntax (e.g. "Qwen3.5-27B:Q4_K_M")
        // Strip the variant from the model name so the core API gets the bare
        // model name.  If a variant was specified, pre-load it so the llama
        // provider uses the right quantization.
        auto [baseName, requestedVariant]=parseModelVariant(arbiterRequest.model);
        arbiterRequest.model=baseName;

        // Validate the selected limit before variant loading or SSE headers.
        if(requestJson.contains("max_tokens"))
            arbiterRequest.max_tokens=requestJson.at("max_tokens").get<int>();
        else if(requestJson.contains("max_completion_tokens"))
            arbiterRequest.max_tokens=requestJson.at("max_completion_tokens").get<int>();
        const std::optional<ModelInfo> limitModel=ModelManager::instance().getModelInfo(baseName);
        std::string thinkingModeError;
        if(limitModel&&!validCompletionThinking(arbiterRequest, limitModel->provider,
            limitModel->apiFormat, &thinkingModeError))
        {
            respondCompletionError(res, ErrorCode::InvalidRequest, thinkingModeError, arbiterRequest);
            return;
        }
        if(!validCompletionOutputLimit(arbiterRequest, limitModel?limitModel->provider:""))
        {
            const std::string field=requestJson.contains("max_tokens")?"max_tokens":"max_completion_tokens";
            const std::string detail=arbiterRequest.max_tokens.value()<0
                ?field+" must be nonnegative"
                :field+": 0 is supported only by local llama.cpp models";
            res.status=400;
            res.set_content(errorJson(detail, "invalid_request_error", field, "invalid_request").dump(),
                "application/json");
            return;
        }

        // Images are checked before a variant is loaded for them
        RequestError messagesError;
        if(!parseChatMessages(requestJson.at("messages"), arbiterRequest.messages, messagesError)
            || !checkImageInput(arbiterRequest.messages, baseName, messagesError))
        {
            res.status=400;
            res.set_content(errorJson(messagesError.message, "invalid_request_error",
                messagesError.param, messagesError.code).dump(), "application/json");
            return;
        }

        if(!requestedVariant.empty())
        {
            ErrorCode loadErr=ArbiterAI::instance().loadModel(baseName, requestedVariant);
            if(loadErr==ErrorCode::ModelDownloading)
            {
                res.status=503;
                res.set_content(errorJson("Model '"+baseName+"' variant '"+requestedVariant
                    +"' is still downloading", "server_error", "model", "model_downloading").dump(),
                    "application/json");
                return;
            }
            if(loadErr!=ErrorCode::Success)
            {
                spdlog::warn("Failed to pre-load model '{}' variant '{}' (error={})",
                    baseName, requestedVariant, errorCodeToString(loadErr));
            }
        }

        if(requestJson.contains("temperature"))
            arbiterRequest.temperature=requestJson.at("temperature").get<double>();
        if(requestJson.contains("seed"))
            arbiterRequest.seed=requestJson.at("seed").get<int64_t>();

        if(requestJson.contains("top_p"))
            arbiterRequest.top_p=requestJson.at("top_p").get<double>();
        if(requestJson.contains("presence_penalty"))
            arbiterRequest.presence_penalty=requestJson.at("presence_penalty").get<double>();
        if(requestJson.contains("frequency_penalty"))
            arbiterRequest.frequency_penalty=requestJson.at("frequency_penalty").get<double>();
        if(requestJson.contains("stop"))
        {
            if(requestJson.at("stop").is_string())
                arbiterRequest.stop=std::vector<std::string>{requestJson.at("stop").get<std::string>()};
            else
                arbiterRequest.stop=requestJson.at("stop").get<std::vector<std::string>>();
        }

        // llama.cpp extension: reuse the KV cache for the common prompt prefix
        if(requestJson.contains("cache_prompt"))
            arbiterRequest.cache_prompt=requestJson.at("cache_prompt").get<bool>();

        // llama-server's per-request LoRA scales: [{id, scale}]
        if(requestJson.contains("lora"))
        {
            std::vector<LoraRequest> lora;
            std::string loraError;
            if(!parseLoraList(requestJson.at("lora"), lora, loraError))
            {
                res.status=400;
                res.set_content(errorJson(loraError, "invalid_request_error", "lora", "invalid_request").dump(), "application/json");
                return;
            }
            arbiterRequest.lora=lora;
        }

        // llama-server's sampling fields; logit_bias is OpenAI's map of token id to bias
        samplingFieldsFromJson(requestJson, arbiterRequest);
        if(arbiterRequest.logit_bias.has_value())
        {
            for(const std::pair<const std::string, double> &entry:*arbiterRequest.logit_bias)
            {
                if(entry.first.empty()||entry.first.find_first_not_of("0123456789")!=std::string::npos)
                {
                    res.status=400;
                    res.set_content(errorJson("logit_bias key '"+entry.first+"' is not a token id", "invalid_request_error", "logit_bias", "invalid_request").dump(), "application/json");
                    return;
                }
            }
        }
        // llama-server's per-request speculative fields; p_min is the drafter's load-time value
        if(requestJson.contains("speculative.p_min"))
        {
            res.status=400;
            res.set_content(errorJson("speculative.p_min cannot be set per request: llama.cpp reads it when the model loads "
                "(runtime_options.speculative.p_min)", "invalid_request_error", "speculative.p_min", "invalid_request").dump(), "application/json");
            return;
        }
        speculativeFieldsFromJson(requestJson, arbiterRequest);
        nlohmann::json speculativeFields;
        if(arbiterRequest.speculative_n_max.has_value())
            speculativeFields["n_max"]=arbiterRequest.speculative_n_max.value();
        if(arbiterRequest.speculative_n_min.has_value())
            speculativeFields["n_min"]=arbiterRequest.speculative_n_min.value();
        nlohmann::json samplingFields;
        samplingFieldsToJson(samplingFields, arbiterRequest);
        std::vector<std::string> samplingErrors;
        if(!checkSamplingFields(samplingFields, samplingErrors)
            ||!checkSamplingFields(speculativeFields, samplingErrors, SpeculativeGroup))
        {
            res.status=400;
            res.set_content(errorJson(samplingErrors.front(), "invalid_request_error", "", "invalid_request").dump(), "application/json");
            return;
        }

        // Parse tools in OpenAI format: [{type: "function", function: {...}}]
        if(requestJson.contains("tools"))
        {
            std::vector<ToolDefinition> tools;
            for(const nlohmann::json &toolJson:requestJson.at("tools"))
            {
                if(!toolJson.contains("function")) continue;
                const nlohmann::json &fn=toolJson.at("function");

                ToolDefinition tool;
                tool.name=fn.at("name").get<std::string>();
                if(fn.contains("description"))
                    tool.description=fn.at("description").get<std::string>();
                if(fn.contains("parameters"))
                    tool.parametersSchema=fn.at("parameters");
                tools.push_back(std::move(tool));
            }
            arbiterRequest.tools=std::move(tools);
        }

        if(requestJson.contains("tool_choice"))
        {
            if(requestJson.at("tool_choice").is_string())
                arbiterRequest.tool_choice=requestJson.at("tool_choice").get<std::string>();
            else if(requestJson.at("tool_choice").is_object())
                arbiterRequest.tool_choice=requestJson.at("tool_choice").dump();
        }

        // structured output: OpenAI's response_format, llama-server's json_schema and grammar
        if(requestJson.contains("response_format")&&!requestJson.at("response_format").is_null())
            arbiterRequest.response_format=requestJson.at("response_format");
        if(requestJson.contains("json_schema")&&!requestJson.at("json_schema").is_null())
            arbiterRequest.json_schema=requestJson.at("json_schema");
        if(requestJson.contains("grammar")&&!requestJson.at("grammar").is_null())
            arbiterRequest.grammar=requestJson.at("grammar").get<std::string>();

        // n, logprobs, user: accepted but not used for inference
        // (prevents client-side errors from unrecognized parameters)
    }
    catch(const nlohmann::json::exception &e)
    {
        res.status=400;
        res.set_content(errorJson(std::string("JSON validation error: ")+e.what(), "invalid_request_error", "", "invalid_request").dump(), "application/json");
        return;
    }

    // Reject unknown models before streaming starts; once SSE headers are sent
    // the client only sees a bare finish_reason "error" with no explanation.
    if(!ModelManager::instance().getModelInfo(arbiterRequest.model))
    {
        spdlog::warn("Chat completion for unknown model '{}'", arbiterRequest.model);
        res.status=404;
        res.set_content(errorJson("Model '"+arbiterRequest.model+"' not found", "invalid_request_error", "model", "model_not_found").dump(), "application/json");
        return;
    }

    bool stream=requestJson.value("stream", false);
    std::string requestId=generateId("chatcmpl-");
    auto created=std::time(nullptr);
    std::string responseModelId=requestJson.at("model").get<std::string>();

    bool includeUsage=chatCompletionIncludesUsage(requestJson);

    bool harmonyMode=isHarmonyFormat(arbiterRequest.model);
    bool useScheduler=isLocalModel(arbiterRequest.model)&&InferenceScheduler::instance().isRunning();

    if(!useScheduler&&arbiterRequest.enable_thinking.has_value())
    {
        Llama provider;
        const ModelInfo model=ModelManager::instance().getModelInfo(arbiterRequest.model).value();
        const ErrorCode result=provider.validateThinkingRequest(arbiterRequest, model);
        if(result!=ErrorCode::Success)
        {
            const std::string detail=provider.lastErrorDetail().empty()
                ?ModelRuntime::instance().getLastLoadError().summary:provider.lastErrorDetail();
            respondCompletionError(res, result, detail, arbiterRequest);
            return;
        }
    }

    if(stream)
    {
        // Submit before the event stream commits to a 200, so a request a
        // locked model refuses gets its HTTP status
        std::shared_ptr<InferenceJob> streamJob;
        if(useScheduler)
        {
            streamJob=InferenceScheduler::instance().submit(arbiterRequest, true);
            if(!waitForChatPreparation(req, streamJob))
                return;
            if(streamJob->complete.load()&&streamJob->result!=ErrorCode::Success)
            {
                respondCompletionError(res, streamJob->result, streamJob->errorDetail, arbiterRequest);
                return;
            }
        }

        res.set_chunked_content_provider(
            "text/event-stream",
            [arbiterRequest, requestId, created, includeUsage, responseModelId, harmonyMode, useScheduler, streamJob](size_t, httplib::DataSink &sink)
            {
                // Send initial chunk with role
                nlohmann::json roleChunk={
                    {"id", requestId},
                    {"object", "chat.completion.chunk"},
                    {"created", created},
                    {"model", responseModelId},
                    {"system_fingerprint", nullptr},
                    {"choices", {{
                        {"index", 0},
                        {"delta", {{"role", "assistant"}}},
                        {"finish_reason", nullptr}
                    }}}
                };
                std::string roleLine="data: "+roleChunk.dump()+"\n\n";
                sink.write(roleLine.c_str(), roleLine.length());

                HarmonyStreamParser harmonyParser;
                bool sawToolCall=false;
                ErrorCode err=ErrorCode::Success;
                int usagePromptTokens=0;
                int usageCompletionTokens=0;
                nlohmann::json timings;
                std::string finishReason;

                if(useScheduler)
                {
                    std::shared_ptr<InferenceJob> job=streamJob;

                    // Read tokens from the channel, sending keepalive while queued
                    while(true)
                    {
                        ChatDelta delta;
                        bool alive=job->channel->pop(delta, std::chrono::milliseconds(500));

                        if(!alive)
                        {
                            // Channel finished
                            break;
                        }

                        if(delta.empty())
                        {
                            // Timeout — send keepalive based on current stage
                            InferenceStage stage=job->stage.load();
                            std::string comment;
                            if(ComputeGate::instance().isClosed())
                            {
                                comment=": status: paused - "+ComputeGate::instance().reason()+"\n\n";
                            }
                            else if(stage==InferenceStage::Queued||stage==InferenceStage::Tokenizing)
                            {
                                comment=": status: tokenizing prompt\n\n";
                            }
                            else if(stage==InferenceStage::WaitingAccelerator)
                            {
                                int pos=job->queuePosition.load();
                                comment=": status: queued for inference (position "+std::to_string(pos)+")\n\n";
                            }
                            else if(stage==InferenceStage::Inferring)
                            {
                                comment=": status: generating\n\n";
                            }
                            else
                            {
                                comment=": status: processing\n\n";
                            }
                            if(!sink.write(comment.c_str(), comment.length()))
                            {
                                // Client disconnected — cancel the job
                                InferenceScheduler::instance().cancel(job->id);
                                sink.done();
                                return true;
                            }
                            continue;
                        }

                        // Emit the delta via SSE: the chat template's parser split
                        // reasoning from content; with api_format harmony the
                        // content is raw and parsed here
                        nlohmann::json deltaJson=nlohmann::json::object();
                        if(harmonyMode)
                        {
                            std::string emitContent=harmonyParser.feed(delta.content);
                            if(emitContent.empty()) continue;
                            deltaJson["content"]=emitContent;
                        }
                        else
                        {
                            if(!delta.reasoningContent.empty())
                                deltaJson["reasoning_content"]=delta.reasoningContent;
                            if(!delta.content.empty())
                                deltaJson["content"]=delta.content;
                            if(delta.toolCallIndex.has_value())
                            {
                                // a call's first delta names it, the later ones extend its arguments
                                nlohmann::json call={{"index", delta.toolCallIndex.value()},
                                    {"function", {{"arguments", delta.toolCallArguments}}}};
                                if(!delta.toolCallId.empty())
                                {
                                    call["id"]=delta.toolCallId;
                                    call["type"]="function";
                                    call["function"]["name"]=delta.toolCallName;
                                }
                                deltaJson["tool_calls"]=nlohmann::json::array({call});
                                sawToolCall=true;
                            }
                            if(deltaJson.empty()) continue;
                        }

                        nlohmann::json sseChunk={
                            {"id", requestId},
                            {"object", "chat.completion.chunk"},
                            {"created", created},
                            {"model", responseModelId},
                            {"system_fingerprint", nullptr},
                            {"choices", {{
                                {"index", 0},
                                {"delta", deltaJson},
                                {"finish_reason", nullptr}
                            }}}
                        };
                        std::string line="data: "+safeDump(sseChunk)+"\n\n";
                        if(!sink.write(line.c_str(), line.length()))
                        {
                            // Client disconnected — cancel the job
                            InferenceScheduler::instance().cancel(job->id);
                            sink.done();
                            return true;
                        }
                    }

                    err=readLocalChatCompletionStreamResult(*job, usagePromptTokens,
                        usageCompletionTokens, finishReason, timings);
                }
                else
                {
                    // Remote provider — use direct streaming callback
                    auto callback=[&](const std::string &chunk)
                    {
                        if(chunk.empty()) return;

                        std::string emitContent;
                        if(harmonyMode)
                        {
                            emitContent=harmonyParser.feed(chunk);
                            if(emitContent.empty()) return;
                        }
                        else
                        {
                            emitContent=chunk;
                        }

                        nlohmann::json sseChunk={
                            {"id", requestId},
                            {"object", "chat.completion.chunk"},
                            {"created", created},
                            {"model", responseModelId},
                            {"system_fingerprint", nullptr},
                            {"choices", {{
                                {"index", 0},
                                {"delta", {{"content", emitContent}}},
                                {"finish_reason", nullptr}
                            }}}
                        };
                        std::string line="data: "+safeDump(sseChunk)+"\n\n";
                        sink.write(line.c_str(), line.length());
                    };

                    auto waitCallback=[&]()
                    {
                        std::string comment=": queued - waiting for model availability\n\n";
                        sink.write(comment.c_str(), comment.length());
                    };

                    err=ArbiterAI::instance().streamingCompletion(arbiterRequest, callback, waitCallback);
                }

                if(err!=ErrorCode::Success)
                    finishReason="error";
                else if(sawToolCall)
                    finishReason="tool_calls";
                else if(finishReason.empty())
                    finishReason="stop";

                if(err!=ErrorCode::Success)
                {
                    spdlog::error("Streaming completion failed: {}", errorCodeToString(err));
                }

                // For harmony mode, check if tool calls were detected and emit them
                if(harmonyMode&&harmonyParser.hasToolCall())
                {
                    if(err==ErrorCode::Success)
                        finishReason="tool_calls";
                    const std::vector<HarmonyToolCall> &toolCalls=harmonyParser.getToolCalls();
                    for(size_t i=0; i<toolCalls.size(); i++)
                    {
                        std::string callId="call_"+generateId("");
                        nlohmann::json toolCallChunk={
                            {"id", requestId},
                            {"object", "chat.completion.chunk"},
                            {"created", created},
                            {"model", responseModelId},
                            {"system_fingerprint", nullptr},
                            {"choices", {{
                                {"index", 0},
                                {"delta", {
                                    {"tool_calls", {{
                                        {"index", static_cast<int>(i)},
                                        {"id", callId},
                                        {"type", "function"},
                                        {"function", {
                                            {"name", toolCalls[i].name},
                                            {"arguments", toolCalls[i].arguments}
                                        }}
                                    }}}
                                }},
                                {"finish_reason", nullptr}
                            }}}
                        };
                        std::string tcLine="data: "+toolCallChunk.dump()+"\n\n";
                        sink.write(tcLine.c_str(), tcLine.length());
                    }
                }

                writeChatCompletionStreamEnd(sink, requestId, created, responseModelId,
                    finishReason, includeUsage, usagePromptTokens, usageCompletionTokens, timings);
                sink.done();
                return true;
            }
        );
    }
    else if(useScheduler)
    {
        // Submit before committing to a chunked response (whose status is
        // locked at 200) so fast failures — missing model file, load errors,
        // tokenize errors — can still return a proper HTTP status.
        auto job=InferenceScheduler::instance().submit(arbiterRequest, false);

        if(!waitForChatPreparation(req, job))
            return;

        if(job->complete.load()&&job->result!=ErrorCode::Success)
        {
            respondCompletionError(res, job->result, job->errorDetail, arbiterRequest);
            return;
        }

        // Non-streaming scheduler path: use chunked encoding with heartbeat
        // newlines every ~30s to keep the client alive while queued/inferring.
        res.set_chunked_content_provider(
            "application/json",
            [job, arbiterRequest, requestId, created, responseModelId, harmonyMode](size_t, httplib::DataSink &sink)
            {
                // Poll for completion, sending heartbeat newlines every ~30s
                constexpr auto heartbeatInterval=std::chrono::seconds(30);
                {
                    std::unique_lock<std::mutex> lock(job->completionMutex);
                    while(!job->complete.load())
                    {
                        if(job->completionCv.wait_for(lock, heartbeatInterval, [&job]()
                        {
                            return job->complete.load();
                        }))
                        {
                            break;
                        }

                        // Send heartbeat newline to keep connection alive
                        if(!sink.write("\n", 1))
                        {
                            // Client disconnected — cancel the job
                            InferenceScheduler::instance().cancel(job->id);
                            sink.done();
                            return true;
                        }
                    }
                }

                CompletionResponse arbiterResponse;
                ErrorCode err=job->result;

                if(err==ErrorCode::Success)
                {
                    arbiterResponse.text=job->reply.content;
                    arbiterResponse.reasoningContent=job->reply.reasoningContent;
                    arbiterResponse.toolCalls=job->reply.toolCalls;
                    arbiterResponse.provider="llama";
                    arbiterResponse.model=arbiterRequest.model;
                    arbiterResponse.finishReason=job->finishReason.empty()?"stop":job->finishReason;
                }

                if(err!=ErrorCode::Success)
                {
                    std::string errCode=errorCodeToString(err);
                    std::string errMsg="Completion failed: "+errCode;
                    if(!job->errorDetail.empty())
                    {
                        errMsg+=" — "+job->errorDetail;
                    }
                    std::string errBody=errorJson(errMsg, "server_error", "", errCode).dump();
                    sink.write(errBody.c_str(), errBody.length());
                    sink.done();
                    return true;
                }

                std::string finishReason=arbiterResponse.finishReason.empty()?"stop":arbiterResponse.finishReason;

                if(harmonyMode&&!arbiterResponse.text.empty())
                {
                    HarmonyParseResult parsed=parseHarmonyFormat(arbiterResponse.text);
                    arbiterResponse.text=parsed.content;
                    if(!parsed.reasoningContent.empty())
                        arbiterResponse.reasoningContent=parsed.reasoningContent;

                    if(!parsed.toolCalls.empty())
                    {
                        for(size_t i=0; i<parsed.toolCalls.size(); i++)
                        {
                            ToolCall tc;
                            tc.id="call_"+generateId("");
                            tc.name=parsed.toolCalls[i].name;
                            try
                            {
                                tc.arguments=nlohmann::json::parse(parsed.toolCalls[i].arguments);
                            }
                            catch(...)
                            {
                                tc.arguments=parsed.toolCalls[i].arguments;
                            }
                            arbiterResponse.toolCalls.push_back(std::move(tc));
                        }
                        finishReason="tool_calls";
                    }
                    else if(parsed.hasToolCall)
                    {
                        finishReason="tool_calls";
                    }
                }

                nlohmann::json messageJson={{"role", "assistant"}};

                if(!arbiterResponse.toolCalls.empty())
                {
                    messageJson["content"]=nullptr;
                    nlohmann::json toolCallsJson=nlohmann::json::array();
                    for(const ToolCall &tc:arbiterResponse.toolCalls)
                    {
                        std::string argsStr;
                        if(tc.arguments.is_string())
                            argsStr=tc.arguments.get<std::string>();
                        else
                            argsStr=tc.arguments.dump();

                        toolCallsJson.push_back({
                            {"id", tc.id},
                            {"type", "function"},
                            {"function", {
                                {"name", tc.name},
                                {"arguments", argsStr}
                            }}
                        });
                    }
                    messageJson["tool_calls"]=toolCallsJson;
                    if(!arbiterResponse.reasoningContent.empty())
                        messageJson["reasoning_content"]=arbiterResponse.reasoningContent;
                    if(finishReason=="stop") finishReason="tool_calls";
                }
                else
                {
                    messageJson["content"]=arbiterResponse.text;
                    if(!arbiterResponse.reasoningContent.empty())
                        messageJson["reasoning_content"]=arbiterResponse.reasoningContent;
                    messageJson["tool_calls"]=nullptr;
                }

                nlohmann::json responseJson={
                    {"id", requestId},
                    {"object", "chat.completion"},
                    {"created", created},
                    {"model", responseModelId},
                    {"system_fingerprint", nullptr},
                    {"choices", {{
                        {"index", 0},
                        {"message", messageJson},
                        {"finish_reason", finishReason}
                    }}}
                };
                responseJson.update(localChatCompletionAccounting(*job));

                std::string body=safeDump(responseJson);
                sink.write(body.c_str(), body.length());
                sink.done();
                return true;
            }
        );
    }
    else
    {
        // Non-streaming remote provider path (synchronous, no heartbeat needed)
        CompletionResponse arbiterResponse;
        ErrorCode err=ArbiterAI::instance().completion(arbiterRequest, arbiterResponse);

        if(err!=ErrorCode::Success)
        {
            int status=500;
            std::string errType="server_error";
            std::string errCode=errorCodeToString(err);

            if(err==ErrorCode::UnknownModel || err==ErrorCode::ModelNotFound)
            {
                status=404;
                errType="invalid_request_error";
            }
            else if(err==ErrorCode::InvalidRequest)
            {
                status=400;
                errType="invalid_request_error";
            }
            else if(err==ErrorCode::ServerOverloaded)
            {
                status=503;
                errType="server_error";
            }
            else if(err==ErrorCode::ModelLocked)
            {
                respondModelLocked(res, ModelRuntime::instance().getLastLoadError().summary);
                return;
            }

            res.status=status;
            res.set_content(errorJson("Completion failed: "+errCode, errType, "", errCode).dump(), "application/json");
            return;
        }

        std::string finishReason=arbiterResponse.finishReason.empty()?"stop":arbiterResponse.finishReason;

        // Convert harmony format to standard OpenAI format if needed
        if(harmonyMode&&!arbiterResponse.text.empty())
        {
            HarmonyParseResult parsed=parseHarmonyFormat(arbiterResponse.text);
            arbiterResponse.text=parsed.content;
            if(!parsed.reasoningContent.empty())
                arbiterResponse.reasoningContent=parsed.reasoningContent;

            // Convert harmony tool calls to OpenAI format
            if(!parsed.toolCalls.empty())
            {
                for(size_t i=0; i<parsed.toolCalls.size(); i++)
                {
                    ToolCall tc;
                    tc.id="call_"+generateId("");
                    tc.name=parsed.toolCalls[i].name;
                    try
                    {
                        tc.arguments=nlohmann::json::parse(parsed.toolCalls[i].arguments);
                    }
                    catch(...)
                    {
                        tc.arguments=parsed.toolCalls[i].arguments;
                    }
                    arbiterResponse.toolCalls.push_back(std::move(tc));
                }
                finishReason="tool_calls";
            }
            else if(parsed.hasToolCall)
            {
                finishReason="tool_calls";
            }
        }

        // Build the message object
        nlohmann::json messageJson={
            {"role", "assistant"}
        };

        // If model made tool calls, set content to null and include tool_calls
        if(!arbiterResponse.toolCalls.empty())
        {
            messageJson["content"]=nullptr;
            nlohmann::json toolCallsJson=nlohmann::json::array();
            for(const ToolCall &tc:arbiterResponse.toolCalls)
            {
                std::string argsStr;
                if(tc.arguments.is_string())
                    argsStr=tc.arguments.get<std::string>();
                else
                    argsStr=tc.arguments.dump();

                toolCallsJson.push_back({
                    {"id", tc.id},
                    {"type", "function"},
                    {"function", {
                        {"name", tc.name},
                        {"arguments", argsStr}
                    }}
                });
            }
            messageJson["tool_calls"]=toolCallsJson;
            if(!arbiterResponse.reasoningContent.empty())
                messageJson["reasoning_content"]=arbiterResponse.reasoningContent;
            if(finishReason=="stop") finishReason="tool_calls";
        }
        else
        {
            messageJson["content"]=arbiterResponse.text;
            if(!arbiterResponse.reasoningContent.empty())
                messageJson["reasoning_content"]=arbiterResponse.reasoningContent;
            messageJson["tool_calls"]=nullptr;
        }

        nlohmann::json responseJson={
            {"id", requestId},
            {"object", "chat.completion"},
            {"created", created},
            {"model", responseModelId},
            {"system_fingerprint", nullptr},
            {"choices", {{
                {"index", 0},
                {"message", messageJson},
                {"finish_reason", finishReason}
            }}},
            {"usage", nlohmann::json(arbiterResponse.usage)}
        };

        res.set_content(safeDump(responseJson), "application/json");
    }
}

nlohmann::json modelInputModalities(const ModelInfo &info)
{
    if(info.inputModalities.empty())
        return nlohmann::json::array({"text"});
    return info.inputModalities;
}

void handleListModelsV1(const httplib::Request &, httplib::Response &res)
{
    // Return only currently loaded models (OpenAI-compatible: models ready for inference)
    std::vector<LoadedModel> states=ModelRuntime::instance().getModelStates();

    auto created=static_cast<int64_t>(std::time(nullptr));

    nlohmann::json data=nlohmann::json::array();
    for(const LoadedModel &m:states)
    {
        if(m.state!=ModelState::Loaded)
            continue;

        // Get model config for token limits
        ModelInfo info;
        ArbiterAI::instance().getModelInfo(m.modelName, info);
        int contextLength=m.contextSize>0?m.contextSize:info.contextWindow;

        // Emit bare model name
        nlohmann::json modelObj={
            {"id", m.modelName},
            {"object", "model"},
            {"created", created},
            {"owned_by", "arbiterai"},
            {"permission", nlohmann::json::array()},
            {"context_length", contextLength},
            {"max_completion_tokens", info.maxOutputTokens},
            {"input_modalities", modelInputModalities(info)},
            {"capabilities", {{"vision", info.supportsImageInput()}}}
        };
        data.push_back(modelObj);

        // Also emit "model:variant" if a variant is loaded
        if(!m.variant.empty())
        {
            nlohmann::json variantObj=modelObj;
            variantObj["id"]=m.modelName+":"+m.variant;
            data.push_back(variantObj);
        }
    }

    nlohmann::json response={
        {"object", "list"},
        {"data", data}
    };

    res.set_content(response.dump(), "application/json");
}

void handleGetModelV1(const httplib::Request &req, httplib::Response &res)
{
    std::string modelId=req.matches[1];
    auto [baseName, variantName]=parseModelVariant(modelId);

    ModelInfo info;
    bool found=(ArbiterAI::instance().getModelInfo(baseName, info)==ErrorCode::Success);

    // If a variant was specified, verify it exists on this model
    if(found&&!variantName.empty()&&!info.variants.empty())
    {
        bool variantFound=false;
        for(const ModelVariant &v:info.variants)
        {
            if(v.quantization==variantName)
            {
                variantFound=true;
                break;
            }
        }
        if(!variantFound) found=false;
    }
    else if(!variantName.empty()&&info.variants.empty())
    {
        // Variant requested but model has no variants
        found=false;
    }

    if(!found)
    {
        res.status=404;
        res.set_content(errorJson("Model '"+modelId+"' not found", "invalid_request_error", "model", "model_not_found").dump(), "application/json");
        return;
    }

    // Get context size from loaded model state if available, otherwise from config
    int contextLength=info.contextWindow;
    std::vector<LoadedModel> states=ModelRuntime::instance().getModelStates();
    for(const LoadedModel &lm:states)
    {
        if(lm.modelName==baseName&&lm.state==ModelState::Loaded&&lm.contextSize>0)
        {
            contextLength=lm.contextSize;
            break;
        }
    }

    nlohmann::json response={
        {"id", modelId},
        {"object", "model"},
        {"created", static_cast<int64_t>(std::time(nullptr))},
        {"owned_by", "arbiterai"},
        {"permission", nlohmann::json::array()},
        {"context_length", contextLength},
        {"max_completion_tokens", info.maxOutputTokens},
        {"input_modalities", modelInputModalities(info)},
        {"capabilities", {{"vision", info.supportsImageInput()}}}
    };

    res.set_content(response.dump(), "application/json");
}

// ========== Embeddings ==========

void handleEmbeddings(const httplib::Request &req, httplib::Response &res)
{
    nlohmann::json requestJson;

    try
    {
        requestJson=nlohmann::json::parse(req.body);
    }
    catch(const nlohmann::json::parse_error &e)
    {
        res.status=400;
        res.set_content(errorJson("Failed to parse JSON body", "invalid_request_error", "", "parse_error").dump(), "application/json");
        return;
    }

    EmbeddingRequest embeddingRequest;

    try
    {
        embeddingRequest.model=requestJson.at("model").get<std::string>();

        if(requestJson.at("input").is_string())
            embeddingRequest.input=requestJson.at("input").get<std::string>();
        else if(requestJson.at("input").is_array())
            embeddingRequest.input=requestJson.at("input").get<std::vector<std::string>>();
        else
        {
            res.status=400;
            res.set_content(errorJson("'input' must be a string or array of strings", "invalid_request_error", "input", "invalid_type").dump(), "application/json");
            return;
        }
    }
    catch(const nlohmann::json::exception &e)
    {
        res.status=400;
        res.set_content(errorJson(std::string("JSON validation error: ")+e.what(), "invalid_request_error", "", "invalid_request").dump(), "application/json");
        return;
    }

    EmbeddingResponse embeddingResponse;
    ErrorCode err=ArbiterAI::instance().getEmbeddings(embeddingRequest, embeddingResponse);

    if(err!=ErrorCode::Success)
    {
        res.status=500;
        res.set_content(errorJson("Embedding failed: "+errorCodeToString(err), "server_error", "", errorCodeToString(err)).dump(), "application/json");
        return;
    }

    nlohmann::json data=nlohmann::json::array();
    for(const Embedding &emb:embeddingResponse.data)
    {
        data.push_back({
            {"object", "embedding"},
            {"index", emb.index},
            {"embedding", emb.embedding}
        });
    }

    nlohmann::json responseJson={
        {"object", "list"},
        {"data", data},
        {"model", embeddingResponse.model},
        {"usage", {
            {"prompt_tokens", embeddingResponse.usage.prompt_tokens},
            {"total_tokens", embeddingResponse.usage.total_tokens}
        }}
    };

    res.set_content(safeDump(responseJson), "application/json");
}

// ========== Multimodal: Audio / Image (OpenAI-compatible) ==========

namespace
{

/// Map an audio container/codec name to a MIME type for the response body.
std::string audioMimeType(const std::string &format)
{
    if(format=="mp3")  return "audio/mpeg";
    if(format=="opus") return "audio/opus";
    if(format=="aac")  return "audio/aac";
    if(format=="flac") return "audio/flac";
    if(format=="wav")  return "audio/wav";
    if(format=="pcm")  return "audio/L16";
    return "application/octet-stream";
}

/// Verify the requested model exists and is configured for the expected
/// modality (ModelInfo::mode). On mismatch, fills res with an error and returns
/// false. This is where mode is authoritative: it prevents e.g. pointing the
/// transcription endpoint at a chat model.
bool requireModelMode(const std::string &model, const char *expectedMode, httplib::Response &res)
{
    auto info=ModelManager::instance().getModelInfo(model);
    if(!info)
    {
        res.status=404;
        res.set_content(errorJson("Model '"+model+"' not found", "invalid_request_error", "model", "model_not_found").dump(), "application/json");
        return false;
    }
    if(info->mode!=expectedMode)
    {
        res.status=400;
        res.set_content(errorJson("Model '"+model+"' has mode '"+info->mode
            +"', but this endpoint requires mode '"+expectedMode+"'",
            "invalid_request_error", "model", "wrong_mode").dump(), "application/json");
        return false;
    }
    return true;
}

/// Translate a multimodal ErrorCode into an OpenAI-style HTTP status.
int multimodalHttpStatus(ErrorCode err)
{
    switch(err)
    {
        case ErrorCode::UnknownModel:
        case ErrorCode::InvalidRequest:
        case ErrorCode::InvalidResponse:
            return 400;
        case ErrorCode::NotImplemented:
        case ErrorCode::UnsupportedProvider:
            return 501;
        case ErrorCode::ApiKeyNotFound:
            return 401;
        default:
            return 500;
    }
}

/// Format seconds as an SRT (HH:MM:SS,mmm) or WebVTT (HH:MM:SS.mmm) timestamp.
std::string formatTimestamp(double seconds, bool vtt)
{
    if(seconds<0) seconds=0;
    int ms=static_cast<int>((seconds-static_cast<long>(seconds))*1000.0+0.5);
    long total=static_cast<long>(seconds);
    long h=total/3600, m=(total%3600)/60, s=total%60;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02ld:%02ld:%02ld%c%03d", h, m, s, vtt?'.':',', ms);
    return buf;
}

/// OpenAI-compatible verbose_json "segments"/"words" arrays.
nlohmann::json transcriptionSegmentsToJson(const std::vector<TranscriptionSegment> &segments)
{
    nlohmann::json arr=nlohmann::json::array();
    for(const TranscriptionSegment &seg:segments)
    {
        nlohmann::json j={
            {"id", seg.id},
            {"start", seg.start},
            {"end", seg.end},
            {"text", seg.text}
        };
        if(seg.speaker.has_value())
            j["speaker"]=seg.speaker.value();
        if(!seg.words.empty())
        {
            nlohmann::json words=nlohmann::json::array();
            for(const TranscriptionWord &w:seg.words)
            {
                nlohmann::json wj={{"word", w.word}, {"start", w.start}, {"end", w.end}};
                if(w.speaker.has_value()) wj["speaker"]=w.speaker.value();
                words.push_back(wj);
            }
            j["words"]=words;
        }
        arr.push_back(j);
    }
    return arr;
}

/// Build an SRT (vtt=false) or WebVTT (vtt=true) document from segments.
std::string transcriptionToSubtitles(const std::vector<TranscriptionSegment> &segments,
    const std::string &fallbackText, bool vtt)
{
    if(segments.empty())
        return fallbackText;
    std::string out;
    if(vtt) out+="WEBVTT\n\n";
    int idx=1;
    for(const TranscriptionSegment &seg:segments)
    {
        if(!vtt) out+=std::to_string(idx++)+"\n";
        out+=formatTimestamp(seg.start, vtt)+" --> "+formatTimestamp(seg.end, vtt)+"\n";
        std::string line=seg.text;
        if(seg.speaker.has_value())
            line="[Speaker "+std::to_string(seg.speaker.value())+"] "+line;
        out+=line+"\n\n";
    }
    return out;
}

} // namespace

void handleAudioTranscriptions(const httplib::Request &req, httplib::Response &res)
{
    if(!req.has_file("file"))
    {
        res.status=400;
        res.set_content(errorJson("Missing 'file' in multipart form data", "invalid_request_error", "file", "missing_field").dump(), "application/json");
        return;
    }

    const auto &file=req.get_file_value("file");

    AudioTranscriptionRequest request;
    request.audio.assign(file.content.begin(), file.content.end());
    if(!file.filename.empty())
        request.filename=file.filename;

    if(req.has_file("model"))
        request.model=req.get_file_value("model").content;
    if(request.model.empty())
    {
        res.status=400;
        res.set_content(errorJson("Missing 'model' in multipart form data", "invalid_request_error", "model", "missing_field").dump(), "application/json");
        return;
    }

    if(!requireModelMode(request.model, modes::Transcription, res))
        return;

    if(req.has_file("language"))
        request.language=req.get_file_value("language").content;
    if(req.has_file("prompt"))
        request.prompt=req.get_file_value("prompt").content;
    if(req.has_file("response_format"))
        request.responseFormat=req.get_file_value("response_format").content;
    if(req.has_file("temperature"))
    {
        try { request.temperature=std::stod(req.get_file_value("temperature").content); }
        catch(const std::exception &) {}
    }

    const std::string format=request.responseFormat.value_or("json");
    auto flag=[&](const char *key)
    {
        if(!req.has_file(key)) return false;
        std::string v=req.get_file_value(key).content;
        return v=="1"||v=="true"||v=="True"||v=="yes";
    };
    // Word timestamps: verbose_json/srt/vtt need segment timing; verbose_json (or
    // timestamp_granularities[]=word) also gets per-word timing.
    bool wantSegments=(format=="verbose_json"||format=="srt"||format=="vtt");
    bool wantWords=(format=="verbose_json")||flag("word_timestamps");
    if(req.has_file("timestamp_granularities[]")
        && req.get_file_value("timestamp_granularities[]").content=="word")
        wantWords=true;
    if(wantSegments||wantWords)
        request.wordTimestamps=wantWords;
    if(flag("diarize"))
        request.diarize=true;

    AudioTranscriptionResponse response;
    ErrorCode err=ArbiterAI::instance().transcribe(request, response);
    if(err!=ErrorCode::Success)
    {
        res.status=multimodalHttpStatus(err);
        res.set_content(errorJson("Transcription failed: "+errorCodeToString(err), "server_error", "", errorCodeToString(err)).dump(), "application/json");
        return;
    }

    if(format=="text")
    {
        res.set_content(response.text, "text/plain");
        return;
    }
    if(format=="srt" || format=="vtt")
    {
        res.set_content(transcriptionToSubtitles(response.segments, response.text, format=="vtt"),
            "text/plain");
        return;
    }

    nlohmann::json responseJson={{"text", response.text}};
    if(!response.language.empty())
        responseJson["language"]=response.language;
    if(response.duration>0.0)
        responseJson["duration"]=response.duration;
    if(format=="verbose_json")
    {
        responseJson["task"]="transcribe";
        if(!response.segments.empty())
            responseJson["segments"]=transcriptionSegmentsToJson(response.segments);
    }
    res.set_content(safeDump(responseJson), "application/json");
}

void handleAudioEmbeddings(const httplib::Request &req, httplib::Response &res)
{
    if(!req.has_file("file"))
    {
        res.status=400;
        res.set_content(errorJson("Missing 'file' in multipart form data", "invalid_request_error", "file", "missing_field").dump(), "application/json");
        return;
    }

    const auto &file=req.get_file_value("file");

    AudioEmbeddingRequest request;
    request.audio.assign(file.content.begin(), file.content.end());
    if(!file.filename.empty())
        request.filename=file.filename;

    if(req.has_file("model"))
        request.model=req.get_file_value("model").content;
    if(request.model.empty())
    {
        res.status=400;
        res.set_content(errorJson("Missing 'model' in multipart form data", "invalid_request_error", "model", "missing_field").dump(), "application/json");
        return;
    }

    if(!requireModelMode(request.model, modes::AudioEmbedding, res))
        return;

    AudioEmbeddingResponse response;
    ErrorCode err=ArbiterAI::instance().embedAudio(request, response);
    if(err!=ErrorCode::Success)
    {
        res.status=multimodalHttpStatus(err);
        res.set_content(errorJson("Audio embedding failed: "+errorCodeToString(err), "server_error", "", errorCodeToString(err)).dump(), "application/json");
        return;
    }

    // OpenAI-style embeddings envelope (data[0].embedding), plus voice metadata.
    nlohmann::json data=nlohmann::json::array();
    data.push_back({{"object", "embedding"}, {"index", 0}, {"embedding", response.embedding}});
    nlohmann::json responseJson={
        {"object", "list"},
        {"model", response.model},
        {"provider", response.provider},
        {"duration", response.duration},
        {"data", data}
    };
    res.set_content(safeDump(responseJson), "application/json");
}

void handleAudioClassify(const httplib::Request &req, httplib::Response &res)
{
    if(!req.has_file("file"))
    {
        res.status=400;
        res.set_content(errorJson("Missing 'file' in multipart form data", "invalid_request_error", "file", "missing_field").dump(), "application/json");
        return;
    }

    const auto &file=req.get_file_value("file");

    AudioClassificationRequest request;
    request.audio.assign(file.content.begin(), file.content.end());
    if(!file.filename.empty())
        request.filename=file.filename;

    if(req.has_file("model"))
        request.model=req.get_file_value("model").content;
    if(request.model.empty())
    {
        res.status=400;
        res.set_content(errorJson("Missing 'model' in multipart form data", "invalid_request_error", "model", "missing_field").dump(), "application/json");
        return;
    }
    if(req.has_file("top_k"))
    {
        try { request.topK=std::stoi(req.get_file_value("top_k").content); }
        catch(const std::exception &) {}
    }

    if(!requireModelMode(request.model, modes::AudioClassification, res))
        return;

    AudioClassificationResponse response;
    ErrorCode err=ArbiterAI::instance().classifyAudio(request, response);
    if(err!=ErrorCode::Success)
    {
        res.status=multimodalHttpStatus(err);
        res.set_content(errorJson("Audio classification failed: "+errorCodeToString(err), "server_error", "", errorCodeToString(err)).dump(), "application/json");
        return;
    }

    nlohmann::json tags=nlohmann::json::array();
    for(const auto &t:response.tags)
        tags.push_back({{"label", t.label}, {"score", t.score}});
    nlohmann::json responseJson={
        {"model", response.model},
        {"provider", response.provider},
        {"duration", response.duration},
        {"tags", tags}
    };
    res.set_content(safeDump(responseJson), "application/json");
}

void handleAudioSpeech(const httplib::Request &req, httplib::Response &res)
{
    nlohmann::json requestJson;
    try
    {
        requestJson=nlohmann::json::parse(req.body);
    }
    catch(const nlohmann::json::parse_error &)
    {
        res.status=400;
        res.set_content(errorJson("Failed to parse JSON body", "invalid_request_error", "", "parse_error").dump(), "application/json");
        return;
    }

    SpeechRequest request;
    try
    {
        request.model=requestJson.at("model").get<std::string>();
        request.input=requestJson.at("input").get<std::string>();
        if(requestJson.contains("voice"))
            request.voice=requestJson.at("voice").get<std::string>();
        if(requestJson.contains("response_format"))
            request.responseFormat=requestJson.at("response_format").get<std::string>();
        if(requestJson.contains("speed"))
            request.speed=requestJson.at("speed").get<double>();
    }
    catch(const nlohmann::json::exception &e)
    {
        res.status=400;
        res.set_content(errorJson(std::string("JSON validation error: ")+e.what(), "invalid_request_error", "", "invalid_request").dump(), "application/json");
        return;
    }

    if(!requireModelMode(request.model, modes::Speech, res))
        return;

    SpeechResponse response;
    ErrorCode err=ArbiterAI::instance().synthesizeSpeech(request, response);
    if(err!=ErrorCode::Success)
    {
        res.status=multimodalHttpStatus(err);
        res.set_content(errorJson("Speech synthesis failed: "+errorCodeToString(err), "server_error", "", errorCodeToString(err)).dump(), "application/json");
        return;
    }

    res.set_content(reinterpret_cast<const char *>(response.audio.data()),
        response.audio.size(), audioMimeType(response.format));
}

void handleImageGenerations(const httplib::Request &req, httplib::Response &res)
{
    nlohmann::json requestJson;
    try
    {
        requestJson=nlohmann::json::parse(req.body);
    }
    catch(const nlohmann::json::parse_error &)
    {
        res.status=400;
        res.set_content(errorJson("Failed to parse JSON body", "invalid_request_error", "", "parse_error").dump(), "application/json");
        return;
    }

    ImageGenerationRequest request;
    try
    {
        request.model=requestJson.at("model").get<std::string>();
        request.prompt=requestJson.at("prompt").get<std::string>();
        if(requestJson.contains("negative_prompt"))
            request.negativePrompt=requestJson.at("negative_prompt").get<std::string>();
        if(requestJson.contains("n"))
            request.n=requestJson.at("n").get<int>();
        if(requestJson.contains("size"))
            request.size=requestJson.at("size").get<std::string>();
        if(requestJson.contains("steps"))
            request.steps=requestJson.at("steps").get<int>();
        if(requestJson.contains("seed"))
            request.seed=requestJson.at("seed").get<int64_t>();
        if(requestJson.contains("response_format"))
            request.responseFormat=requestJson.at("response_format").get<std::string>();
    }
    catch(const nlohmann::json::exception &e)
    {
        res.status=400;
        res.set_content(errorJson(std::string("JSON validation error: ")+e.what(), "invalid_request_error", "", "invalid_request").dump(), "application/json");
        return;
    }

    if(!requireModelMode(request.model, modes::Image, res))
        return;

    ImageGenerationResponse response;
    ErrorCode err=ArbiterAI::instance().generateImage(request, response);
    if(err!=ErrorCode::Success)
    {
        res.status=multimodalHttpStatus(err);
        res.set_content(errorJson("Image generation failed: "+errorCodeToString(err), "server_error", "", errorCodeToString(err)).dump(), "application/json");
        return;
    }

    nlohmann::json data=nlohmann::json::array();
    for(const GeneratedImage &image:response.images)
    {
        nlohmann::json item=nlohmann::json::object();
        if(!image.url.empty())
            item["url"]=image.url;
        if(!image.b64Json.empty())
            item["b64_json"]=image.b64Json;
        if(!image.revisedPrompt.empty())
            item["revised_prompt"]=image.revisedPrompt;
        data.push_back(item);
    }

    nlohmann::json responseJson={
        {"created", std::time(nullptr)},
        {"data", data}
    };
    res.set_content(safeDump(responseJson), "application/json");
}

// ========== Health ==========

nlohmann::json computeGateToJson()
{
    ComputeGate &gate=ComputeGate::instance();
    if(!gate.isClosed())
        return {{"paused", false}};

    std::chrono::system_clock::time_point since=gate.closedSince();
    return {
        {"paused", true},
        {"reason", gate.reason()},
        {"since", std::chrono::duration_cast<std::chrono::seconds>(since.time_since_epoch()).count()},
        {"paused_seconds", std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now()-since).count()}
    };
}

void handleHealth(const httplib::Request &, httplib::Response &res)
{
    auto ver=arbiterAI::getVersion();
    nlohmann::json response={
        {"status", "ok"},
        {"version", ver.toString()}
    };

    nlohmann::json compute=computeGateToJson();
    if(compute["paused"].get<bool>())
    {
        compute.erase("paused");
        response["compute_paused"]=compute;
    }
    res.set_content(response.dump(), "application/json");
}

// ========== Version ==========

void handleGetVersion(const httplib::Request &, httplib::Response &res)
{
    auto ver=arbiterAI::getVersion();
    nlohmann::json j={
        {"version", ver.toString()},
        {"major", ver.major},
        {"minor", ver.minor},
        {"patch", ver.patch},
        {"build", ver.build},
        {"buildTime", ver.buildTime},
        {"llamaCppBuild", ver.llamaCppBuild}
    };
    res.set_content(j.dump(), "application/json");
}

// ========== Server Config ==========

void handleGetServerConfig(const httplib::Request &, httplib::Response &res)
{
    std::lock_guard<std::mutex> lock(g_serverConfigMutex);

    nlohmann::json cfg;
    std::string error;
    if(!loadServerConfigJson(cfg, error))
    {
        res.status=500;
        res.set_content(errorJson("Failed to load server config: "+error).dump(), "application/json");
        return;
    }

    res.set_content(buildServerConfigResponse(cfg).dump(), "application/json");
}

void handleSetServerConfig(const httplib::Request &req, httplib::Response &res)
{
    nlohmann::json body;
    try
    {
        body=nlohmann::json::parse(req.body);
    }
    catch(const std::exception &)
    {
        res.status=400;
        res.set_content(errorJson("Invalid JSON body", "invalid_request_error", "", "parse_error").dump(), "application/json");
        return;
    }

    std::lock_guard<std::mutex> lock(g_serverConfigMutex);

    nlohmann::json cfg;
    std::string error;
    if(!loadServerConfigJson(cfg, error))
    {
        res.status=500;
        res.set_content(errorJson("Failed to load server config: "+error).dump(), "application/json");
        return;
    }

    if(body.contains("default_model"))
    {
        if(!body["default_model"].is_string())
        {
            res.status=400;
            res.set_content(errorJson("'default_model' must be a string", "invalid_request_error", "default_model", "invalid_type").dump(), "application/json");
            return;
        }
        cfg["default_model"]=body["default_model"].get<std::string>();
    }

    if(body.contains("default_variant"))
    {
        if(!body["default_variant"].is_string())
        {
            res.status=400;
            res.set_content(errorJson("'default_variant' must be a string", "invalid_request_error", "default_variant", "invalid_type").dump(), "application/json");
            return;
        }
        cfg["default_variant"]=body["default_variant"].get<std::string>();
    }

    if(body.contains("startup_defaults"))
    {
        if(!body["startup_defaults"].is_object())
        {
            res.status=400;
            res.set_content(errorJson("'startup_defaults' must be an object", "invalid_request_error", "startup_defaults", "invalid_type").dump(), "application/json");
            return;
        }

        cfg["startup_defaults"]=sanitizeStartupDefaults(body["startup_defaults"]);
    }

    if(body.contains("startup_models"))
    {
        if(!body["startup_models"].is_array())
        {
            res.status=400;
            res.set_content(errorJson("'startup_models' must be an array", "invalid_request_error", "startup_models", "invalid_type").dump(), "application/json");
            return;
        }

        cfg["startup_models"]=body["startup_models"];
    }

    UpdatePolicy updatePolicy;
    if(body.contains("updates"))
    {
        if(!mergeUpdatesConfig(cfg, body["updates"], updatePolicy, error))
        {
            res.status=400;
            res.set_content(errorJson(error, "invalid_request_error", "updates", "invalid_value").dump(), "application/json");
            return;
        }
    }

    if(!saveServerConfigJson(cfg, error))
    {
        res.status=500;
        res.set_content(errorJson("Failed to save server config: "+error).dump(), "application/json");
        return;
    }

    UpdateManager *updates=updateManager();
    if(body.contains("updates") && updates)
        updates->setPolicy(updatePolicy);

    res.set_content(buildServerConfigResponse(cfg).dump(), "application/json");
}

void handleGetStartupOptions(const httplib::Request &req, httplib::Response &res)
{
    std::string accelerator=normalizeAcceleratorKey(req.has_param("accelerator")
        ? req.get_param_value("accelerator")
        : "");
    if(accelerator.empty())
    {
        res.status=400;
        res.set_content(errorJson("Missing or invalid 'accelerator' query parameter", "invalid_request_error", "accelerator", "invalid_value").dump(), "application/json");
        return;
    }

    int contextSize=0;
    if(req.has_param("context_size"))
    {
        try
        {
            contextSize=sanitizeContextSize(std::stoi(req.get_param_value("context_size")));
        }
        catch(const std::exception &)
        {
            res.status=400;
            res.set_content(errorJson("'context_size' must be an integer", "invalid_request_error", "context_size", "invalid_value").dump(), "application/json");
            return;
        }
    }

    HardwareDetector::instance().refresh();
    SystemInfo hw=HardwareDetector::instance().getSystemInfo();

    std::vector<ModelInfo> models=ModelManager::instance().getModelsByRanking();
    std::vector<nlohmann::json> options;
    options.reserve(models.size());

    for(const ModelInfo &model:models)
    {
        if(model.variants.empty())
        {
            options.push_back(buildStartupOptionJson(accelerator, hw, model, "", contextSize));
            continue;
        }

        for(const ModelVariant &variant:model.variants)
        {
            options.push_back(buildStartupOptionJson(accelerator, hw, model, variant.quantization, contextSize));
        }
    }

    std::sort(options.begin(), options.end(), [](const nlohmann::json &left, const nlohmann::json &right)
    {
        int leftRank=left.value("sort_rank", 99);
        int rightRank=right.value("sort_rank", 99);
        if(leftRank!=rightRank)
        {
            return leftRank<rightRank;
        }

        std::string leftKey=toLowerCopy(left.value("model", ""))+"\u0000"+toLowerCopy(left.value("variant", ""));
        std::string rightKey=toLowerCopy(right.value("model", ""))+"\u0000"+toLowerCopy(right.value("variant", ""));
        return leftKey<rightKey;
    });

    SystemInfo startupHw=asStartupSystemInfo(hw);

    nlohmann::json response={
        {"accelerator", accelerator},
        {"detected", hasAccelerator(hw, accelerator)},
        {"context_size", contextSize},
        {"available_vram_mb", sumEffectiveTotalMemoryMb(filterSystemInfoForAccelerator(startupHw, accelerator))},
        {"available_ram_mb", startupHw.freeRamMb},
        {"options", options}
    };

    res.set_content(response.dump(), "application/json");
}

// ========== Model Management ==========

void handleGetModels(const httplib::Request &, httplib::Response &res)
{
    std::vector<ModelFit> fits=ArbiterAI::instance().getLocalModelCapabilities();
    std::vector<std::string> allNames;
    ArbiterAI::instance().getAvailableModels(allNames);

    nlohmann::json models=nlohmann::json::array();

    // Add models with hardware fit info
    for(const ModelFit &f:fits)
    {
        nlohmann::json modelJson=modelFitToJson(f);

        // Include runtime_options and backend_priority from model config
        ModelInfo info;
        if(ArbiterAI::instance().getModelInfo(f.model, info)==ErrorCode::Success)
        {
            nlohmann::json opts=runtimeOptionsToJson(info.runtimeOptions);
            if(!opts.empty())
            {
                modelJson["runtime_options"]=opts;
            }
            if(!info.backendPriority.empty())
            {
                modelJson["backend_priority"]=info.backendPriority;
            }
            if(!info.apiFormat.empty())
            {
                modelJson["api_format"]=info.apiFormat;
            }
        }

        models.push_back(modelJson);
    }

    // Add cloud models (no fit data)
    std::set<std::string> fitModels;
    for(const ModelFit &f:fits)
    {
        fitModels.insert(f.model);
    }

    for(const std::string &name:allNames)
    {
        if(fitModels.find(name)==fitModels.end())
        {
            nlohmann::json modelJson={
                {"model", name},
                {"variant", ""},
                {"can_run", true},
                {"max_context_size", 0},
                {"limiting_factor", ""},
                {"estimated_vram_mb", 0},
                {"gpu_indices", nlohmann::json::array()}
            };

            ModelInfo info;
            if(ArbiterAI::instance().getModelInfo(name, info)==ErrorCode::Success)
            {
                nlohmann::json opts=runtimeOptionsToJson(info.runtimeOptions);
                if(!opts.empty())
                {
                    modelJson["runtime_options"]=opts;
                }
                if(!info.backendPriority.empty())
                {
                    modelJson["backend_priority"]=info.backendPriority;
                }
                if(!info.apiFormat.empty())
                {
                    modelJson["api_format"]=info.apiFormat;
                }
            }

            models.push_back(modelJson);
        }
    }

    res.set_content(nlohmann::json{{"models", models}}.dump(), "application/json");
}

void handleGetLoadedModels(const httplib::Request &, httplib::Response &res)
{
    std::vector<LoadedModel> loaded=ArbiterAI::instance().getLoadedModels();

    nlohmann::json models=nlohmann::json::array();
    for(const LoadedModel &m:loaded)
    {
        models.push_back(loadedModelToJson(m));
    }

    res.set_content(nlohmann::json{{"models", models}}.dump(), "application/json");
}

nlohmann::json loadedModelsSnapshot()
{
    // Ready (RAM-only) models first: the reload goes in this order, and a
    // model loaded later can evict one loaded before it
    std::vector<LoadedModel> loaded=ArbiterAI::instance().getLoadedModels();
    std::stable_partition(loaded.begin(), loaded.end(), [](const LoadedModel &m) { return m.state == ModelState::Ready; });

    nlohmann::json models=nlohmann::json::array();
    for(const LoadedModel &m:loaded)
    {
        if(m.state != ModelState::Loaded && m.state != ModelState::Ready)
            continue;
        if(m.providerManaged)
            continue;

        models.push_back({
            {"model", m.modelName},
            {"variant", m.variant},
            {"context", m.contextSize},
            {"runtime_options", runtimeOptionsToJson(m.activeOptions)},
            {"devices", m.gpuIndices},
            {"pinned", m.pinned},
            {"locked", m.locked}
        });
    }
    return models;
}

void handleLoadModel(const httplib::Request &req, httplib::Response &res)
{
    try
    {
        std::string modelName=req.matches[1];
        std::string variant;
        int contextSize=0;
        RuntimeOptions optionsOverride;
        std::vector<int> targetDevices;
        std::optional<bool> locked;

        // Accept parameters from query string
        if(req.has_param("variant"))
            variant=req.get_param_value("variant");
        if(req.has_param("context"))
            contextSize=std::stoi(req.get_param_value("context"));

        // Also accept from JSON body (body takes precedence)
        if(!req.body.empty())
        {
            try
            {
                nlohmann::json body=nlohmann::json::parse(req.body);
                if(body.contains("variant")&&body["variant"].is_string())
                    variant=body["variant"].get<std::string>();
                if(body.contains("context")&&body["context"].is_number_integer())
                    contextSize=body["context"].get<int>();
                if(body.contains("context_size")&&body["context_size"].is_number_integer())
                    contextSize=body["context_size"].get<int>();
                if(body.contains("runtime_options"))
                {
                    std::vector<std::string> errors;
                    if(!parseRuntimeOptions(body["runtime_options"], optionsOverride, errors))
                    {
                        res.status=400;
                        res.set_content(errorJson(errors.front(), "invalid_request_error", "runtime_options", "invalid_runtime_option").dump(), "application/json");
                        return;
                    }
                }
                if(body.contains("locked")&&body["locked"].is_boolean())
                    locked=body["locked"].get<bool>();
                if(body.contains("devices")&&body["devices"].is_array())
                {
                    for(const auto &d:body["devices"])
                    {
                        if(d.is_number_integer())
                            targetDevices.push_back(d.get<int>());
                    }
                }
            }
            catch(const nlohmann::json::parse_error &)
            {
                // Not JSON body — ignore, use query params
            }
        }

        spdlog::info("Load request: model='{}' variant='{}' context={} devices={}", modelName, variant, contextSize, targetDevices.size());

        // a load call that names the lock is the explicit one that may reload a
        // locked model; a failed one leaves the lock as it was
        bool wasLocked=false;
        if(locked.has_value())
        {
            std::optional<LoadedModel> before=ModelRuntime::instance().getModelState(modelName);
            wasLocked=before.has_value()&&before->locked;
            if(wasLocked)
                ArbiterAI::instance().unlockModel(modelName);
        }

        ErrorCode err=ArbiterAI::instance().loadModel(modelName, variant, contextSize, &optionsOverride, targetDevices);

        if(locked.has_value()&&(err==ErrorCode::Success?locked.value():wasLocked))
            ArbiterAI::instance().lockModel(modelName);

        if(err==ErrorCode::Success)
        {
            // Include the actual context info in the response
            nlohmann::json response={{"status", "loaded"}, {"model", modelName}};

            std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(modelName);
            if(state.has_value())
            {
                response["context_size"]=state->contextSize;
                response["max_context_size"]=state->maxContextSize;
                response["locked"]=state->locked;

                nlohmann::json activeOpts=runtimeOptionsToJson(state->activeOptions);
                if(!activeOpts.empty())
                {
                    response["runtime_options"]=activeOpts;
                }
            }

            res.set_content(response.dump(), "application/json");
        }
        else if(err==ErrorCode::ModelDownloading)
        {
            res.status=202;
            res.set_content(nlohmann::json{{"status", "downloading"}, {"model", modelName}}.dump(), "application/json");
        }
        else if(err==ErrorCode::InsufficientStorage)
        {
            StorageInfo storageInfo=StorageManager::instance().getStorageInfo();
            nlohmann::json details={
                {"available_bytes", storageInfo.availableForModelsBytes},
                {"storage_limit_bytes", storageInfo.storageLimitBytes},
                {"used_by_models_bytes", storageInfo.usedByModelsBytes},
                {"suggestion", "Delete unused models or increase the storage limit"}
            };
            res.status=507;
            res.set_content(nlohmann::json{
                {"error", {
                    {"message", "Insufficient storage to load model"},
                    {"type", "insufficient_storage"},
                    {"details", details}
                }}
            }.dump(), "application/json");
        }
        else
        {
            std::string errCode=errorCodeToString(err);
            std::string reason;

            switch(err)
            {
                case ErrorCode::ModelNotFound:
                    reason="Model '"+modelName+"' is not defined in any loaded configuration file. "
                        "Check that the model name matches a config entry and that the config path is correct.";
                    break;
                case ErrorCode::ModelLoadError:
                {
                    LoadErrorDetail detail=ModelRuntime::instance().getLastLoadError();
                    reason=detail.summary;
                    if(reason.empty())
                    {
                        reason="Failed to load model '"+modelName+"'";
                        if(!variant.empty()) reason+=" variant '"+variant+"'";
                        reason+=". Check the server log for details.";
                    }
                    break;
                }
                case ErrorCode::ModelDownloadFailed:
                    reason="Download failed for model '"+modelName+"'";
                    if(!variant.empty()) reason+=" variant '"+variant+"'";
                    reason+=". The download URL may be unreachable or the SHA256 hash did not match.";
                    break;
                case ErrorCode::InvalidRequest:
                    reason="Invalid request for model '"+modelName+"'. "
                        "The model may be a local provider without variants defined.";
                    break;
                case ErrorCode::UnsupportedProvider:
                    reason="The provider for model '"+modelName+"' is not supported or not enabled in this build.";
                    break;
                case ErrorCode::ServerOverloaded:
                case ErrorCode::ModelLocked:
                    reason=ModelRuntime::instance().getLastLoadError().summary;
                    break;
                default:
                    reason="Unexpected error loading model '"+modelName+"': "+errCode;
                    break;
            }

            spdlog::warn("Load failed: model='{}' variant='{}' error={} — {}", modelName, variant, errCode, reason);

            // Build detail payload; include structured error fields for programmatic handling
            LoadErrorDetail loadDetail=ModelRuntime::instance().getLastLoadError();

            nlohmann::json details={
                {"model", modelName},
                {"variant", variant.empty()?nlohmann::json(nullptr):nlohmann::json(variant)},
                {"context_requested", contextSize},
                {"error_code", errCode},
                {"reason", loadFailureReasonToString(loadDetail.reason)},
                {"recoverable", loadDetail.recoverable}
            };

            if(!loadDetail.action.empty())
            {
                details["action"]=loadDetail.action;
            }
            if(!loadDetail.suggestion.empty())
            {
                details["suggestion"]=loadDetail.suggestion;
            }
            if(!loadDetail.llamaLog.empty())
            {
                // Trim to a reasonable size for the response
                std::string logSnippet=loadDetail.llamaLog;
                if(logSnippet.size()>2000)
                {
                    logSnippet=logSnippet.substr(logSnippet.size()-2000);
                }
                details["llama_log"]=logSnippet;
            }

            nlohmann::json body={
                {"error", {
                    {"message", reason},
                    {"type", "invalid_request_error"},
                    {"code", errCode},
                    {"param", "model"},
                    {"details", details}
                }}
            };
            // Busy or locked: the request is valid, the model just can't be (re)loaded now.
            if(err==ErrorCode::ModelLocked)
                body["error"]["available_models"]=ModelRuntime::instance().getAvailableModels();
            res.status=(err==ErrorCode::ServerOverloaded||err==ErrorCode::ModelLocked)?409:400;
            res.set_content(body.dump(), "application/json");
        }
    }
    catch(const std::exception &e)
    {
        spdlog::error("Exception in handleLoadModel: {}", e.what());
        res.status=500;
        res.set_content(errorJson(std::string("Internal error: ")+e.what(), "server_error").dump(), "application/json");
    }
}

void handleGetLora(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(modelName);
    if(!info.has_value())
    {
        res.status=404;
        res.set_content(errorJson("Model '"+modelName+"' not found", "invalid_request_error", "model", "model_not_found").dump(), "application/json");
        return;
    }
    res.set_content(loraAdaptersJson(modelName, info.value(), ModelRuntime::instance().getLoraAdapters(modelName)).dump(), "application/json");
}

void handleSetLora(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(modelName);
    if(!info.has_value())
    {
        res.status=404;
        res.set_content(errorJson("Model '"+modelName+"' not found", "invalid_request_error", "model", "model_not_found").dump(), "application/json");
        return;
    }

    nlohmann::json body=nlohmann::json::parse(req.body, nullptr, false);
    std::vector<LoraRequest> scales;
    std::string error;
    if(body.is_discarded())
    {
        res.status=400;
        res.set_content(errorJson("Failed to parse JSON body", "invalid_request_error", "", "parse_error").dump(), "application/json");
        return;
    }
    // llama-server's POST /lora-adapters body, or the same list under "lora"
    if(!parseLoraList(body.is_object()&&body.contains("lora")?body["lora"]:body, scales, error))
    {
        res.status=400;
        res.set_content(errorJson(error, "invalid_request_error", "lora", "invalid_request").dump(), "application/json");
        return;
    }

    ErrorCode err=ModelRuntime::instance().setLoraScales(modelName, scales, error);
    if(err!=ErrorCode::Success)
    {
        res.status=err==ErrorCode::ModelNotLoaded?409:400;
        res.set_content(errorJson(error, "invalid_request_error", "lora", errorCodeToString(err)).dump(), "application/json");
        return;
    }
    res.set_content(loraAdaptersJson(modelName, info.value(), ModelRuntime::instance().getLoraAdapters(modelName)).dump(), "application/json");
}

void handleUnloadModel(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];

    ErrorCode err=ArbiterAI::instance().unloadModel(modelName);

    if(err==ErrorCode::Success)
    {
        res.set_content(nlohmann::json{{"status", "unloaded"}, {"model", modelName}}.dump(), "application/json");
    }
    else if(err==ErrorCode::ModelLocked)
    {
        res.status=409;
        res.set_content(errorJson("Model '"+modelName+"' is locked; unlock it to unload it", "invalid_request_error", "model",
            errorCodeToString(err)).dump(), "application/json");
    }
    else
    {
        res.status=400;
        res.set_content(errorJson("Failed to unload model: "+errorCodeToString(err), "invalid_request_error", "model", errorCodeToString(err)).dump(), "application/json");
    }
}

void handlePinModel(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];

    ErrorCode err=ArbiterAI::instance().pinModel(modelName);

    if(err==ErrorCode::Success)
    {
        res.set_content(nlohmann::json{{"status", "pinned"}, {"model", modelName}}.dump(), "application/json");
    }
    else
    {
        res.status=400;
        res.set_content(errorJson("Failed to pin model: "+errorCodeToString(err), "invalid_request_error", "model", errorCodeToString(err)).dump(), "application/json");
    }
}

void handleLockModel(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];

    ErrorCode err=ArbiterAI::instance().lockModel(modelName);

    if(err==ErrorCode::Success)
    {
        res.set_content(nlohmann::json{{"status", "locked"}, {"model", modelName}}.dump(), "application/json");
    }
    else
    {
        res.status=(err==ErrorCode::ModelNotFound)?404:400;
        std::string message=(err==ErrorCode::ModelNotLoaded)
            ?"Model '"+modelName+"' is not loaded; load it before locking it"
            :"Failed to lock model: "+errorCodeToString(err);
        res.set_content(errorJson(message, "invalid_request_error", "model", errorCodeToString(err)).dump(), "application/json");
    }
}

void handleUnlockModel(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];

    ErrorCode err=ArbiterAI::instance().unlockModel(modelName);

    if(err==ErrorCode::Success)
    {
        res.set_content(nlohmann::json{{"status", "unlocked"}, {"model", modelName}}.dump(), "application/json");
    }
    else
    {
        res.status=(err==ErrorCode::ModelNotFound)?404:400;
        res.set_content(errorJson("Failed to unlock model: "+errorCodeToString(err), "invalid_request_error", "model",
            errorCodeToString(err)).dump(), "application/json");
    }
}

void handleUnpinModel(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];

    ErrorCode err=ArbiterAI::instance().unpinModel(modelName);

    if(err==ErrorCode::Success)
    {
        res.set_content(nlohmann::json{{"status", "unpinned"}, {"model", modelName}}.dump(), "application/json");
    }
    else
    {
        res.status=400;
        res.set_content(errorJson("Failed to unpin model: "+errorCodeToString(err), "invalid_request_error", "model", errorCodeToString(err)).dump(), "application/json");
    }
}

void handleCancelDownload(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];

    ErrorCode err=ArbiterAI::instance().cancelDownload(modelName);

    if(err==ErrorCode::Success)
    {
        res.set_content(nlohmann::json{{"status", "cancelled"}, {"model", modelName}}.dump(),
            "application/json");
    }
    else if(err==ErrorCode::ModelNotFound)
    {
        res.status=404;
        res.set_content(errorJson("No active download for model '"+modelName+"'",
            "not_found_error", "model", "no_active_download").dump(), "application/json");
    }
    else
    {
        res.status=400;
        res.set_content(errorJson("Failed to cancel download: "+errorCodeToString(err),
            "invalid_request_error", "model", errorCodeToString(err)).dump(), "application/json");
    }
}

void handleDownloadModel(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];

    // Variant may come as ?variant=... or in a JSON body; accept both so a
    // body-style request doesn't silently download the auto-selected variant.
    std::string variant;
    if(req.has_param("variant"))
    {
        variant=req.get_param_value("variant");
    }
    else if(!req.body.empty())
    {
        try
        {
            nlohmann::json body=nlohmann::json::parse(req.body);
            if(body.is_object()&&body.contains("variant")&&body["variant"].is_string())
                variant=body["variant"].get<std::string>();
        }
        catch(const std::exception &)
        {
            res.status=400;
            res.set_content(errorJson("Invalid JSON body", "invalid_request_error", "", "invalid_json").dump(),
                "application/json");
            return;
        }
    }

    ErrorCode err=ArbiterAI::instance().downloadModel(modelName, variant);

    if(err==ErrorCode::ModelDownloading)
    {
        res.status=202;
        res.set_content(nlohmann::json{{"status", "downloading"}, {"model", modelName}}.dump(), "application/json");
    }
    else if(err==ErrorCode::Success)
    {
        res.set_content(nlohmann::json{{"status", "already_available"}, {"model", modelName}}.dump(), "application/json");
    }
    else
    {
        if(err==ErrorCode::InsufficientStorage)
        {
            StorageInfo storageInfo=StorageManager::instance().getStorageInfo();
            std::vector<CleanupCandidate> cleanupCandidates=StorageManager::instance().previewCleanup();

            nlohmann::json candidatesJson=nlohmann::json::array();
            for(const CleanupCandidate &c:cleanupCandidates)
            {
                candidatesJson.push_back({
                    {"model", c.modelName},
                    {"variant", c.variant},
                    {"file_size_bytes", c.fileSizeBytes},
                    {"usage_count", c.usageCount}
                });
            }

            nlohmann::json details={
                {"available_bytes", storageInfo.availableForModelsBytes},
                {"storage_limit_bytes", storageInfo.storageLimitBytes},
                {"used_by_models_bytes", storageInfo.usedByModelsBytes},
                {"cleanup_candidates", candidatesJson},
                {"suggestion", "Delete unused models or increase the storage limit"}
            };
            res.status=507;
            res.set_content(nlohmann::json{
                {"error", {
                    {"message", "Insufficient storage to download model"},
                    {"type", "insufficient_storage"},
                    {"details", details}
                }}
            }.dump(), "application/json");
        }
        else
        {
            res.status=400;
            res.set_content(errorJson("Download failed: "+errorCodeToString(err), "invalid_request_error", "model", errorCodeToString(err)).dump(), "application/json");
        }
    }
}

void handleGetDownloadStatus(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];
    std::string error;

    ArbiterAI::instance().getDownloadStatus(modelName, error);

    std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(modelName);

    nlohmann::json response={
        {"model", modelName},
        {"state", state.has_value()?modelStateToString(state->state):"unknown"}
    };

    if(!error.empty())
    {
        response["error"]=error;
    }

    // Include speed/ETA snapshot if download is active
    std::optional<DownloadProgressSnapshot> snap=ModelRuntime::instance().getDownloadSnapshot(modelName);
    if(snap.has_value())
    {
        response["bytes_downloaded"]=snap->bytesDownloaded;
        response["total_bytes"]=snap->totalBytes;
        response["percent_complete"]=snap->percentComplete;
        response["speed_mbps"]=snap->speedMbps;
        response["eta_seconds"]=snap->etaSeconds;
    }

    res.set_content(response.dump(), "application/json");
}

// ========== Model Config Injection ==========

void handleAddModelConfig(const httplib::Request &req, httplib::Response &res)
{
    nlohmann::json requestJson;

    try
    {
        requestJson=nlohmann::json::parse(req.body);
    }
    catch(const nlohmann::json::parse_error &e)
    {
        res.status=400;
        res.set_content(errorJson("Invalid JSON: "+std::string(e.what()), "invalid_request_error").dump(), "application/json");
        return;
    }

    // Normalize: single model or array
    std::vector<nlohmann::json> modelJsons;
    if(requestJson.contains("models")&&requestJson["models"].is_array())
    {
        for(const nlohmann::json &m:requestJson["models"])
        {
            modelJsons.push_back(m);
        }
    }
    else if(requestJson.contains("model"))
    {
        modelJsons.push_back(requestJson);
    }
    else
    {
        res.status=400;
        res.set_content(errorJson("Request must contain 'model' field or 'models' array", "invalid_request_error").dump(), "application/json");
        return;
    }

    ModelManager &mm=ModelManager::instance();
    std::vector<std::string> added;

    for(const nlohmann::json &modelJson:modelJsons)
    {
        std::string error;
        if(!mm.addModelFromJson(modelJson, error))
        {
            // Rollback models added in this request
            for(const std::string &name:added)
            {
                mm.removeModel(name);
            }

            int status=400;
            if(error.rfind("Model already exists: ", 0)==0)
                status=409;

            res.status=status;
            res.set_content(errorJson(error, "invalid_request_error").dump(), "application/json");
            return;
        }
        added.push_back(modelJson["model"].get<std::string>());
    }

    // Legacy: persist to single override file if configured
    if(!g_overridePath.empty())
    {
        mm.saveOverrides(g_overridePath);
    }

    res.status=201;
    res.set_content(nlohmann::json{{"added", added}}.dump(), "application/json");
}

// ========== Hugging Face ==========

namespace
{

int sizeMb(int64_t bytes)
{
    return static_cast<int>((bytes+1024*1024-1)/(1024*1024));
}

/// The projector to offer by default: F16, then BF16, then Q8_0, else the first.
std::string defaultProjector(const huggingface::RepoInfo &info)
{
    for(const char *preferred:{"F16", "BF16", "Q8_0"})
    {
        for(const huggingface::RepoFile &file:info.projectors)
        {
            if(huggingface::quantizationFromPath(file.path)==preferred)
                return file.path;
        }
    }
    return info.projectors.empty()?"":info.projectors.front().path;
}

void sendInspectError(httplib::Response &res, ErrorCode code, const std::string &message)
{
    res.status=(code==ErrorCode::NetworkError)?502:400;
    res.set_content(errorJson(message, "invalid_request_error").dump(), "application/json");
}

} // namespace

void handleInspectHuggingFace(const httplib::Request &req, httplib::Response &res)
{
    std::string reference=req.has_param("repo")?req.get_param_value("repo"):"";

    huggingface::RepoInfo info;
    std::string error;
    ErrorCode code=huggingface::inspectRepo(reference, info, error);
    if(code!=ErrorCode::Success)
    {
        sendInspectError(res, code, error);
        return;
    }

    std::string projector=defaultProjector(info);

    nlohmann::json variants=nlohmann::json::array();
    for(const huggingface::GgufVariant &variant:info.variants)
    {
        variants.push_back({
            {"quantization", variant.quantization},
            {"size_mb", sizeMb(variant.totalBytes())},
            {"files", variant.files.size()},
            {"min_vram_mb", {
                {"f16", huggingface::minimumVramMb(info, variant, projector, "f16")},
                {"q8_0", huggingface::minimumVramMb(info, variant, projector, "q8_0")},
                {"q4_0", huggingface::minimumVramMb(info, variant, projector, "q4_0")}
            }}
        });
    }

    nlohmann::json projectors=nlohmann::json::array();
    for(const huggingface::RepoFile &file:info.projectors)
        projectors.push_back({{"path", file.path}, {"size_mb", sizeMb(file.sizeBytes)}});

    auto kvPer1k=[&info](double bytesPerElement)
    {
        return static_cast<int>(std::ceil(info.gguf.kvBytesPerToken(bytesPerElement)*1024/(1024.0*1024.0)));
    };

    nlohmann::json response={
        {"repo", info.repo},
        {"revision", info.revision},
        {"gated", info.gated},
        {"token_configured", !huggingface::accessToken().empty()},
        {"architecture", info.architecture},
        {"context_length", info.contextLength},
        {"parameter_count", info.parameterCount},
        {"suggested_name", info.suggestedName},
        {"name_taken", ModelManager::instance().getModelInfo(info.suggestedName).has_value()},
        {"kv_mb_per_1k", {{"f16", kvPer1k(2.0)}, {"q8_0", kvPer1k(34.0/32.0)}, {"q4_0", kvPer1k(18.0/32.0)}}},
        {"variants", variants},
        {"projectors", projectors},
        {"default_projector", projector},
        {"persisted", ModelManager::instance().hasInjectedConfigDir()||!g_overridePath.empty()}
    };
    res.set_content(response.dump(), "application/json");
}

void handleAddHuggingFace(const httplib::Request &req, httplib::Response &res)
{
    nlohmann::json body=nlohmann::json::parse(req.body, nullptr, false);
    if(!body.is_object())
    {
        res.status=400;
        res.set_content(errorJson("Invalid JSON body", "invalid_request_error").dump(), "application/json");
        return;
    }

    huggingface::AddRequest request;
    request.modelName=body.value("model", "");
    request.projector=body.value("projector", "");
    request.kvCacheType=body.value("kv_cache_type", "f16");
    request.defaultContext=body.value("default_context", 0);
    if(body.contains("quantizations")&&body["quantizations"].is_array())
    {
        for(const nlohmann::json &q:body["quantizations"])
        {
            if(q.is_string())
                request.quantizations.push_back(q.get<std::string>());
        }
    }
    bool replace=body.value("replace", false);
    bool download=body.value("download", false);

    // Re-read the repo here rather than trusting a file list from the page.
    huggingface::RepoInfo info;
    std::string error;
    ErrorCode code=huggingface::inspectRepo(body.value("repo", ""), info, error);
    if(code!=ErrorCode::Success)
    {
        sendInspectError(res, code, error);
        return;
    }

    nlohmann::json modelJson;
    if(!huggingface::buildModelConfig(info, request, modelJson, error))
    {
        res.status=400;
        res.set_content(errorJson(error, "invalid_request_error").dump(), "application/json");
        return;
    }

    ModelManager &mm=ModelManager::instance();
    std::string name=modelJson["model"].get<std::string>();
    bool exists=mm.getModelInfo(name).has_value();
    if(exists&&!replace)
    {
        res.status=409;
        res.set_content(errorJson("A model named '"+name+"' already exists. Choose another name or replace it.",
            "invalid_request_error").dump(), "application/json");
        return;
    }

    bool ok=exists?mm.updateModelFromJson(modelJson, error):mm.addModelFromJson(modelJson, error);
    if(!ok)
    {
        res.status=400;
        res.set_content(errorJson("The generated config was rejected: "+error, "invalid_request_error").dump(), "application/json");
        return;
    }
    if(!g_overridePath.empty())
        mm.saveOverrides(g_overridePath);

    spdlog::info("[huggingface] {} model '{}' from {} ({} variant(s))", exists?"replaced":"added", name, info.repo,
        request.quantizations.size());

    nlohmann::json downloads=nlohmann::json::array();
    if(download)
    {
        // A model downloads one variant at a time; the rest queue behind it.
        bool started=false;
        for(const std::string &quantization:request.quantizations)
        {
            ErrorCode dl=ArbiterAI::instance().downloadModel(name, quantization);
            std::string status;
            if(dl==ErrorCode::ModelDownloading)
                status=started?"queued":"started";
            else if(dl==ErrorCode::Success)
                status="already_downloaded";
            else
                status=errorCodeToString(dl);
            started|=(dl==ErrorCode::ModelDownloading);
            downloads.push_back({{"variant", quantization}, {"status", status}});
        }
    }

    res.status=exists?200:201;
    res.set_content(nlohmann::json{
        {"model", name},
        {"replaced", exists},
        {"persisted", mm.hasInjectedConfigDir()||!g_overridePath.empty()},
        {"downloads", downloads},
        {"config", modelJson}
    }.dump(), "application/json");
}

void handleUpdateModelConfig(const httplib::Request &req, httplib::Response &res)
{
    nlohmann::json requestJson;

    try
    {
        requestJson=nlohmann::json::parse(req.body);
    }
    catch(const nlohmann::json::parse_error &e)
    {
        res.status=400;
        res.set_content(errorJson("Invalid JSON: "+std::string(e.what()), "invalid_request_error").dump(), "application/json");
        return;
    }

    // Normalize: single model or array
    std::vector<nlohmann::json> modelJsons;
    if(requestJson.contains("models")&&requestJson["models"].is_array())
    {
        for(const nlohmann::json &m:requestJson["models"])
        {
            modelJsons.push_back(m);
        }
    }
    else if(requestJson.contains("model"))
    {
        modelJsons.push_back(requestJson);
    }
    else
    {
        res.status=400;
        res.set_content(errorJson("Request must contain 'model' field or 'models' array", "invalid_request_error").dump(), "application/json");
        return;
    }

    ModelManager &mm=ModelManager::instance();
    std::vector<std::string> updated;
    std::vector<std::string> created;

    for(const nlohmann::json &modelJson:modelJsons)
    {
        std::string modelName=modelJson["model"].get<std::string>();
        bool existed=mm.getModelInfo(modelName).has_value();

        std::string error;
        if(!mm.updateModelFromJson(modelJson, error))
        {
            res.status=400;
            res.set_content(errorJson(error, "invalid_request_error").dump(), "application/json");
            return;
        }

        if(existed)
            updated.push_back(modelName);
        else
            created.push_back(modelName);
    }

    // Legacy: persist to single override file if configured
    if(!g_overridePath.empty())
    {
        mm.saveOverrides(g_overridePath);
    }

    res.set_content(nlohmann::json{{"updated", updated}, {"added", created}}.dump(), "application/json");
}

void handleGetModelConfig(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];

    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(modelName);
    if(!info.has_value())
    {
        res.status=404;
        res.set_content(errorJson("Model not found: "+modelName, "not_found_error").dump(), "application/json");
        return;
    }

    res.set_content(ModelManager::modelInfoToJson(info.value()).dump(), "application/json");
}

void handleDeleteModelConfig(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];

    // Unload from ModelRuntime if loaded
    std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(modelName);
    if(state.has_value()&&state->locked)
    {
        res.status=409;
        res.set_content(errorJson("Model '"+modelName+"' is locked; unlock it to remove its config", "invalid_request_error",
            "model", "model_locked").dump(), "application/json");
        return;
    }
    if(state.has_value()&&state->state!=ModelState::Unloaded)
    {
        ArbiterAI::instance().unloadModel(modelName);
    }

    ModelManager &mm=ModelManager::instance();
    if(!mm.removeModel(modelName))
    {
        res.status=404;
        res.set_content(errorJson("Model not found: "+modelName, "not_found_error").dump(), "application/json");
        return;
    }
    ModelRuntime::instance().forgetLoadConfiguration(modelName);

    // Legacy: persist to single override file if configured
    if(!g_overridePath.empty())
    {
        mm.saveOverrides(g_overridePath);
    }

    res.set_content(nlohmann::json{{"status", "removed"}, {"model", modelName}}.dump(), "application/json");
}

// ========== Telemetry ==========

void handleGetStats(const httplib::Request &, httplib::Response &res)
{
    SystemSnapshot snapshot=ArbiterAI::instance().getTelemetrySnapshot();

    nlohmann::json models=nlohmann::json::array();
    for(const LoadedModel &m:snapshot.models)
    {
        models.push_back(loadedModelToJson(m));
    }

    nlohmann::json response={
        {"hardware", systemInfoToJson(snapshot.hardware)},
        {"models", models},
        {"avg_tokens_per_second", snapshot.avgTokensPerSecond},
        {"avg_prompt_tokens_per_second", snapshot.avgPromptTokensPerSecond},
        {"avg_generation_tokens_per_second", snapshot.avgGenerationTokensPerSecond},
        {"active_requests", snapshot.activeRequests},
        {"session_cache", sessionCacheToJson(ModelRuntime::instance().getSessionCacheSnapshot())},
        {"compute", computeGateToJson()},
        {"modality", {
            {"requests_by_modality", snapshot.requestsByModality},
            {"images_generated", snapshot.imagesGenerated},
            {"audio_seconds_transcribed", snapshot.audioSecondsTranscribed},
            {"characters_synthesized", snapshot.charactersSynthesized}
        }}
    };

    res.set_content(response.dump(), "application/json");
}

void handleGetStatsHistory(const httplib::Request &req, httplib::Response &res)
{
    int minutes=5;
    if(req.has_param("minutes"))
    {
        minutes=std::stoi(req.get_param_value("minutes"));
        if(minutes<=0) minutes=5;
        if(minutes>60) minutes=60;
    }

    std::vector<InferenceStats> history=ArbiterAI::instance().getInferenceHistory(std::chrono::minutes(minutes));

    nlohmann::json arr=nlohmann::json::array();
    for(const InferenceStats &s:history)
    {
        arr.push_back(inferenceStatsToJson(s));
    }

    res.set_content(arr.dump(), "application/json");
}

void handleGetStatsSwaps(const httplib::Request &, httplib::Response &res)
{
    std::vector<SwapEvent> swaps=TelemetryCollector::instance().getSwapHistory();

    nlohmann::json arr=nlohmann::json::array();
    for(const SwapEvent &e:swaps)
    {
        arr.push_back(swapEventToJson(e));
    }

    res.set_content(arr.dump(), "application/json");
}

void handleGetSchedulerJobs(const httplib::Request &, httplib::Response &res)
{
    if(!InferenceScheduler::instance().isRunning())
    {
        res.set_content("[]", "application/json");
        return;
    }

    std::vector<JobSnapshot> jobs=InferenceScheduler::instance().getActiveJobs();

    nlohmann::json arr=nlohmann::json::array();
    for(const JobSnapshot &j:jobs)
    {
        std::string stageStr;
        switch(j.stage)
        {
            case InferenceStage::Queued:            stageStr="queued"; break;
            case InferenceStage::Tokenizing:        stageStr="tokenizing"; break;
            case InferenceStage::WaitingAccelerator: stageStr="waiting"; break;
            case InferenceStage::Inferring:         stageStr="inferring"; break;
            case InferenceStage::Complete:          stageStr="complete"; break;
            case InferenceStage::Cancelled:         stageStr="cancelled"; break;
        }

        arr.push_back({
            {"id", j.id},
            {"model", j.model},
            {"stage", stageStr},
            {"streaming", j.streaming},
            {"prompt_tokens", j.promptTokens},
            {"completion_tokens", j.completionTokens},
            {"queue_position", j.queuePosition},
            {"elapsed_ms", j.elapsedMs}
        });
    }

    res.set_content(arr.dump(), "application/json");
}

void handleGetHardware(const httplib::Request &, httplib::Response &res)
{
    HardwareDetector::instance().refresh();
    SystemInfo hw=HardwareDetector::instance().getSystemInfo();

    nlohmann::json j=systemInfoToJson(hw);

    std::vector<std::string> defaultBP=ModelRuntime::instance().getDefaultBackendPriority();
    if(!defaultBP.empty())
    {
        j["default_backend_priority"]=defaultBP;
    }

    res.set_content(j.dump(), "application/json");
}

void handleSetVramOverride(const httplib::Request &req, httplib::Response &res)
{
    nlohmann::json body;

    try
    {
        body=nlohmann::json::parse(req.body);
    }
    catch(const std::exception &)
    {
        res.status=400;
        res.set_content(R"({"error":"Invalid JSON body"})", "application/json");
        return;
    }

    if(!body.contains("gpu_index")||!body.contains("vram_mb"))
    {
        res.status=400;
        res.set_content(R"({"error":"Missing required fields: gpu_index, vram_mb"})", "application/json");
        return;
    }

    int gpuIndex=body["gpu_index"].get<int>();
    int vramMb=body["vram_mb"].get<int>();

    if(vramMb<=0)
    {
        res.status=400;
        res.set_content(R"({"error":"vram_mb must be positive"})", "application/json");
        return;
    }

    HardwareDetector::instance().setVramOverride(gpuIndex, vramMb);

    nlohmann::json result={
        {"status", "ok"},
        {"gpu_index", gpuIndex},
        {"vram_mb", vramMb}
    };

    res.set_content(result.dump(), "application/json");
}

void handleClearVramOverride(const httplib::Request &req, httplib::Response &res)
{
    int gpuIndex=std::stoi(req.matches[1]);

    HardwareDetector::instance().clearVramOverride(gpuIndex);

    // Refresh to restore detected values
    HardwareDetector::instance().refresh();

    nlohmann::json result={
        {"status", "ok"},
        {"gpu_index", gpuIndex}
    };

    res.set_content(result.dump(), "application/json");
}

// ========== Storage Management ==========

namespace
{

std::string formatBytesDisplay(int64_t bytes)
{
    if(bytes>=1073741824)
    {
        double gb=static_cast<double>(bytes)/1073741824.0;
        std::ostringstream ss;
        ss<<std::fixed<<std::setprecision(1)<<gb<<" GB";
        return ss.str();
    }
    if(bytes>=1048576)
    {
        double mb=static_cast<double>(bytes)/1048576.0;
        std::ostringstream ss;
        ss<<std::fixed<<std::setprecision(1)<<mb<<" MB";
        return ss.str();
    }
    return std::to_string(bytes)+" B";
}

std::string timePointToIsoStr(const std::chrono::system_clock::time_point &tp)
{
    std::time_t t=std::chrono::system_clock::to_time_t(tp);
    std::tm tm{};
    gmtime_r(&t, &tm);

    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return std::string(buf);
}

nlohmann::json downloadedModelToJson(const DownloadedModelFile &f)
{
    nlohmann::json j={
        {"model", f.modelName},
        {"variant", f.variant},
        {"filename", f.filename},
        {"file_size_bytes", f.fileSizeBytes},
        {"file_size_display", formatBytesDisplay(f.fileSizeBytes)},
        {"downloaded_at", timePointToIsoStr(f.downloadedAt)},
        {"last_used_at", timePointToIsoStr(f.lastUsedAt)},
        {"usage_count", f.usageCount},
        {"hot_ready", f.hotReady},
        {"protected", f.isProtected},
        {"runtime_state", f.runtimeState},
        {"file_count", 1+static_cast<int>(f.additionalFiles.size())}
    };
    if(!f.additionalFiles.empty())
    {
        j["additional_files"]=f.additionalFiles;
    }
    return j;
}

} // anonymous namespace

void handleGetStorage(const httplib::Request &, httplib::Response &res)
{
    StorageInfo info=StorageManager::instance().getStorageInfo();

    nlohmann::json response={
        {"models_directory", info.modelsDirectory.string()},
        {"total_disk_bytes", info.totalDiskBytes},
        {"free_disk_bytes", info.freeDiskBytes},
        {"used_by_models_bytes", info.usedByModelsBytes},
        {"storage_limit_bytes", info.storageLimitBytes},
        {"available_for_models_bytes", info.availableForModelsBytes},
        {"model_count", info.modelCount},
        {"cleanup_enabled", info.cleanupEnabled}
    };

    res.set_content(response.dump(), "application/json");
}

void handleGetStorageModels(const httplib::Request &req, httplib::Response &res)
{
    std::vector<DownloadedModelFile> models=StorageManager::instance().getDownloadedModels();

    // Sorting
    std::string sortField=req.has_param("sort")?req.get_param_value("sort"):"last_used";
    std::string sortOrder=req.has_param("order")?req.get_param_value("order"):"desc";

    bool ascending=(sortOrder=="asc");

    auto compare=[&](const DownloadedModelFile &a, const DownloadedModelFile &b) -> bool
    {
        // For descending, swap a and b so strict weak ordering is maintained.
        const DownloadedModelFile &lhs=ascending?a:b;
        const DownloadedModelFile &rhs=ascending?b:a;

        if(sortField=="name") return lhs.modelName<rhs.modelName;
        if(sortField=="size") return lhs.fileSizeBytes<rhs.fileSizeBytes;
        if(sortField=="usage_count") return lhs.usageCount<rhs.usageCount;
        return lhs.lastUsedAt<rhs.lastUsedAt; // default: last_used
    };

    std::sort(models.begin(), models.end(), compare);

    int64_t totalSize=0;
    nlohmann::json modelsJson=nlohmann::json::array();
    for(const DownloadedModelFile &f:models)
    {
        modelsJson.push_back(downloadedModelToJson(f));
        totalSize+=f.fileSizeBytes;
    }

    nlohmann::json response={
        {"models", modelsJson},
        {"total_size_bytes", totalSize},
        {"total_size_display", formatBytesDisplay(totalSize)}
    };

    res.set_content(response.dump(), "application/json");
}

void handleGetStorageModel(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];

    std::vector<DownloadedModelFile> variants=StorageManager::instance().getModelStats(modelName);

    if(variants.empty())
    {
        res.status=404;
        res.set_content(errorJson("No downloaded files found for model: "+modelName, "not_found_error").dump(), "application/json");
        return;
    }

    nlohmann::json variantsJson=nlohmann::json::array();
    int64_t totalSize=0;
    for(const DownloadedModelFile &f:variants)
    {
        variantsJson.push_back(downloadedModelToJson(f));
        totalSize+=f.fileSizeBytes;
    }

    nlohmann::json response={
        {"model", modelName},
        {"variants", variantsJson},
        {"total_size_bytes", totalSize},
        {"total_size_display", formatBytesDisplay(totalSize)}
    };

    res.set_content(response.dump(), "application/json");
}

void handleGetStorageModelVariant(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];
    std::string variant=req.matches[2];

    std::optional<DownloadedModelFile> stats=StorageManager::instance().getVariantStats(modelName, variant);

    if(!stats.has_value())
    {
        res.status=404;
        res.set_content(errorJson("Variant not found: "+modelName+" "+variant, "not_found_error").dump(), "application/json");
        return;
    }

    res.set_content(downloadedModelToJson(stats.value()).dump(), "application/json");
}

void handleSetStorageLimit(const httplib::Request &req, httplib::Response &res)
{
    try
    {
        nlohmann::json body=nlohmann::json::parse(req.body);
        int64_t limitBytes=body.value("limit_bytes", int64_t(0));

        StorageManager::instance().setStorageLimit(limitBytes);

        res.set_content(nlohmann::json{
            {"status", "updated"},
            {"storage_limit_bytes", limitBytes}
        }.dump(), "application/json");
    }
    catch(const std::exception &e)
    {
        res.status=400;
        res.set_content(errorJson("Invalid request: "+std::string(e.what()), "invalid_request_error").dump(), "application/json");
    }
}

void handleDeleteModelFiles(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];
    std::string variant;
    if(req.has_param("variant"))
    {
        variant=req.get_param_value("variant");
    }

    // Check if guarded
    if(!variant.empty()&&StorageManager::instance().isGuarded(modelName, variant))
    {
        std::optional<DownloadedModelFile> stats=StorageManager::instance().getVariantStats(modelName, variant);
        bool hotReady=stats.has_value()?stats->hotReady:false;
        bool isProtected=stats.has_value()?stats->isProtected:false;

        res.status=409;
        res.set_content(nlohmann::json{
            {"error", {
                {"message", "Cannot delete variant '"+variant+"' of model '"+modelName+"': variant is "+(isProtected?"protected":"hot_ready")},
                {"type", "invalid_request_error"},
                {"details", {
                    {"hot_ready", hotReady},
                    {"protected", isProtected}
                }}
            }}
        }.dump(), "application/json");
        return;
    }

    // Reject deletion of models that are currently downloading
    std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(modelName);
    if(state.has_value()&&state->state==ModelState::Downloading)
    {
        if(variant.empty()||state->variant==variant)
        {
            res.status=409;
            res.set_content(nlohmann::json{
                {"error", {
                    {"message", "Cannot delete model '"+modelName+"': download is in progress"},
                    {"type", "invalid_request_error"}
                }}
            }.dump(), "application/json");
            return;
        }
    }

    // Unload from ModelRuntime if loaded
    if(state.has_value()&&(state->state==ModelState::Loaded||state->state==ModelState::Ready))
    {
        if(variant.empty()||state->variant==variant)
        {
            if(state->locked)
            {
                res.status=409;
                res.set_content(errorJson("Model '"+modelName+"' is locked; unlock it to delete its files",
                    "invalid_request_error", "model", "model_locked").dump(), "application/json");
                return;
            }
            ArbiterAI::instance().unloadModel(modelName);
        }
    }

    // Storage deletion can partly succeed (including before returning false).
    // Only files that actually disappear invalidate the saved load request.
    std::vector<std::string> existingFiles;
    for(const DownloadedModelFile &file:StorageManager::instance().getModelStats(modelName))
    {
        if(!variant.empty()&&file.variant!=variant)
            continue;
        std::vector<std::string> filenames=file.additionalFiles;
        filenames.push_back(file.filename);
        for(const std::string &filename:filenames)
        {
            std::error_code ec;
            if(std::filesystem::exists(StorageManager::instance().getModelsDir()/filename, ec)&&!ec)
                existingFiles.push_back(filename);
        }
    }

    int64_t freedBytes=0;
    bool deleted=StorageManager::instance().deleteModelFile(modelName, variant, freedBytes);
    std::vector<std::string> deletedFiles;
    for(const std::string &filename:existingFiles)
    {
        std::error_code ec;
        if(!std::filesystem::exists(StorageManager::instance().getModelsDir()/filename, ec)&&!ec)
            deletedFiles.push_back(filename);
    }
    ModelRuntime::instance().forgetLoadConfigurationForFiles(modelName, deletedFiles);

    if(!deleted)
    {
        if(freedBytes==0)
        {
            res.status=404;
            res.set_content(errorJson("Model files not found: "+modelName, "not_found_error").dump(), "application/json");
        }
        else
        {
            res.status=409;
            res.set_content(errorJson("Cannot delete: variant is hot_ready or protected", "invalid_request_error").dump(), "application/json");
        }
        return;
    }

    nlohmann::json response={
        {"status", "deleted"},
        {"model", modelName},
        {"freed_bytes", freedBytes}
    };
    if(!variant.empty())
    {
        response["variant"]=variant;
    }

    res.set_content(response.dump(), "application/json");
}

void handleSetHotReady(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];
    std::string variant=req.matches[2];

    if(!StorageManager::instance().setHotReady(modelName, variant, true))
    {
        res.status=404;
        res.set_content(errorJson("Variant not found in downloaded inventory", "not_found_error").dump(), "application/json");
        return;
    }

    res.set_content(nlohmann::json{
        {"status", "hot_ready_set"},
        {"model", modelName},
        {"variant", variant}
    }.dump(), "application/json");
}

void handleClearHotReady(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];
    std::string variant=req.matches[2];

    if(!StorageManager::instance().setHotReady(modelName, variant, false))
    {
        res.status=404;
        res.set_content(errorJson("Variant not found", "not_found_error").dump(), "application/json");
        return;
    }

    res.set_content(nlohmann::json{
        {"status", "hot_ready_cleared"},
        {"model", modelName},
        {"variant", variant}
    }.dump(), "application/json");
}

void handleSetProtected(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];
    std::string variant=req.matches[2];

    if(!StorageManager::instance().setProtected(modelName, variant, true))
    {
        res.status=404;
        res.set_content(errorJson("Variant not found in downloaded inventory", "not_found_error").dump(), "application/json");
        return;
    }

    res.set_content(nlohmann::json{
        {"status", "protected_set"},
        {"model", modelName},
        {"variant", variant}
    }.dump(), "application/json");
}

void handleClearProtected(const httplib::Request &req, httplib::Response &res)
{
    std::string modelName=req.matches[1];
    std::string variant=req.matches[2];

    if(!StorageManager::instance().setProtected(modelName, variant, false))
    {
        res.status=404;
        res.set_content(errorJson("Variant not found", "not_found_error").dump(), "application/json");
        return;
    }

    res.set_content(nlohmann::json{
        {"status", "protected_cleared"},
        {"model", modelName},
        {"variant", variant}
    }.dump(), "application/json");
}

void handleGetCleanupPreview(const httplib::Request &, httplib::Response &res)
{
    std::vector<CleanupCandidate> candidates=StorageManager::instance().previewCleanup();

    int64_t totalFreeable=0;
    nlohmann::json candidatesJson=nlohmann::json::array();
    for(const CleanupCandidate &c:candidates)
    {
        candidatesJson.push_back({
            {"model", c.modelName},
            {"variant", c.variant},
            {"filename", c.filename},
            {"file_size_bytes", c.fileSizeBytes},
            {"file_size_display", formatBytesDisplay(c.fileSizeBytes)},
            {"last_used_at", timePointToIsoStr(c.lastUsedAt)},
            {"usage_count", c.usageCount}
        });
        totalFreeable+=c.fileSizeBytes;
    }

    nlohmann::json response={
        {"candidates", candidatesJson},
        {"candidate_count", static_cast<int>(candidates.size())},
        {"total_freeable_bytes", totalFreeable},
        {"total_freeable_display", formatBytesDisplay(totalFreeable)}
    };

    res.set_content(response.dump(), "application/json");
}

void handleRunCleanup(const httplib::Request &, httplib::Response &res)
{
    int64_t freed=StorageManager::instance().runCleanup();

    res.set_content(nlohmann::json{
        {"status", "completed"},
        {"freed_bytes", freed},
        {"freed_display", formatBytesDisplay(freed)}
    }.dump(), "application/json");
}

void handleGetCleanupConfig(const httplib::Request &, httplib::Response &res)
{
    CleanupPolicy policy=StorageManager::instance().getCleanupPolicy();

    res.set_content(nlohmann::json{
        {"enabled", policy.enabled},
        {"max_age_days", policy.maxAge.count()/24},
        {"check_interval_hours", policy.checkInterval.count()},
        {"target_free_percent", policy.targetFreePercent},
        {"respect_hot_ready", policy.respectHotReady},
        {"respect_protected", policy.respectProtected}
    }.dump(), "application/json");
}

void handleSetCleanupConfig(const httplib::Request &req, httplib::Response &res)
{
    try
    {
        nlohmann::json body=nlohmann::json::parse(req.body);

        CleanupPolicy policy=StorageManager::instance().getCleanupPolicy();

        if(body.contains("enabled")) policy.enabled=body["enabled"].get<bool>();
        if(body.contains("max_age_days")) policy.maxAge=std::chrono::hours(body["max_age_days"].get<int>()*24);
        if(body.contains("check_interval_hours")) policy.checkInterval=std::chrono::hours(body["check_interval_hours"].get<int>());
        if(body.contains("target_free_percent")) policy.targetFreePercent=body["target_free_percent"].get<double>();

        StorageManager::instance().setCleanupPolicy(policy);

        res.set_content(nlohmann::json{
            {"status", "updated"},
            {"enabled", policy.enabled},
            {"max_age_days", policy.maxAge.count()/24},
            {"check_interval_hours", policy.checkInterval.count()},
            {"target_free_percent", policy.targetFreePercent}
        }.dump(), "application/json");
    }
    catch(const std::exception &e)
    {
        res.status=400;
        res.set_content(errorJson("Invalid request: "+std::string(e.what()), "invalid_request_error").dump(), "application/json");
    }
}

void handleGetActiveDownloads(const httplib::Request &, httplib::Response &res)
{
    // Get snapshots with speed and ETA from ModelRuntime
    std::vector<DownloadProgressSnapshot> snapshots=ModelRuntime::instance().getActiveDownloadSnapshots();

    nlohmann::json downloads=nlohmann::json::array();
    for(const DownloadProgressSnapshot &snap:snapshots)
    {
        nlohmann::json dl={
            {"model", snap.modelName},
            {"variant", snap.variant},
            {"state", "Downloading"},
            {"bytes_downloaded", snap.bytesDownloaded},
            {"total_bytes", snap.totalBytes},
            {"percent_complete", snap.percentComplete},
            {"speed_mbps", snap.speedMbps},
            {"eta_seconds", snap.etaSeconds}
        };
        downloads.push_back(dl);
    }

    // Also include any models in Downloading state that don't have snapshots
    // (e.g. download hasn't started sending data yet)
    std::vector<LoadedModel> models=ModelRuntime::instance().getModelStates();
    for(const LoadedModel &m:models)
    {
        if(m.state!=ModelState::Downloading)
        {
            continue;
        }

        bool alreadyIncluded=false;
        for(const DownloadProgressSnapshot &snap:snapshots)
        {
            if(snap.modelName==m.modelName)
            {
                alreadyIncluded=true;
                break;
            }
        }

        if(!alreadyIncluded)
        {
            nlohmann::json dl={
                {"model", m.modelName},
                {"variant", m.variant},
                {"state", "Downloading"},
                {"bytes_downloaded", 0},
                {"total_bytes", 0},
                {"percent_complete", 0.0},
                {"speed_mbps", 0.0},
                {"eta_seconds", 0}
            };
            downloads.push_back(dl);
        }
    }

    res.set_content(nlohmann::json{{"downloads", downloads}}.dump(), "application/json");
}

// ========== Runtime Options ==========

void handleGetRuntimeOptions(const httplib::Request &, httplib::Response &res)
{
    // Return a schema describing all available runtime options, their types,
    // defaults, and valid values — so callers know what can be set.
    nlohmann::json options=runtimeOptionCatalog();

    nlohmann::json backendPriorityInfo={
        {"name", "backend_priority"},
        {"type", "array of strings"},
        {"description", "Ordered preference for GPU backends. First available backend is used."},
        {"valid_values", {"vulkan", "rocm", "cuda"}}
    };

    res.set_content(nlohmann::json{
        {"runtime_options", options},
        {"backend_priority", backendPriorityInfo}
    }.dump(), "application/json");
}

// ========== Logs ==========

void handleGetLogs(const httplib::Request &req, httplib::Response &res)
{
    auto &sink=logBufferSinkInstance();
    if(!sink)
    {
        res.set_content(nlohmann::json{{"logs", nlohmann::json::array()}}.dump(), "application/json");
        return;
    }

    size_t count=200;
    std::string levelFilter;

    if(req.has_param("count"))
    {
        count=static_cast<size_t>(std::stoi(req.get_param_value("count")));
        if(count>1000) count=1000;
    }
    if(req.has_param("level"))
    {
        levelFilter=req.get_param_value("level");
    }

    std::deque<LogEntry> entries=sink->getEntries(count);

    nlohmann::json logs=nlohmann::json::array();
    for(const LogEntry &entry:entries)
    {
        if(!levelFilter.empty()&&entry.level!=levelFilter)
            continue;

        auto epochMs=std::chrono::duration_cast<std::chrono::milliseconds>(
            entry.timestamp.time_since_epoch()).count();

        // Format ISO timestamp
        std::time_t t=std::chrono::system_clock::to_time_t(entry.timestamp);
        std::tm tm{};
        gmtime_r(&t, &tm);

        auto ms=epochMs%1000;
        char buf[32];
        std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tm);

        std::ostringstream ts;
        ts<<buf<<"."<<std::setfill('0')<<std::setw(3)<<ms<<"Z";

        logs.push_back({
            {"timestamp", ts.str()},
            {"epoch_ms", epochMs},
            {"level", entry.level},
            {"message", entry.message}
        });
    }

    res.set_content(nlohmann::json{{"logs", logs}}.dump(), "application/json");
}

} // namespace server
} // namespace arbiterAI
