#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/hardwareDetector.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/telemetryCollector.h"
#include "arbiterAI/storageManager.h"
#include "arbiterAI/providers/llama.h"
#include "arbiterAI/llamaParams.h"
#include "arbiterAI/chatFormat.h"
#include "arbiterAI/slotEngine.h"
#include "arbiterAI/llamaSpeculative.h"

#include <llama.h>
#include <mtmd.h>
#include <ggml.h>
#include <ggml-backend.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <thread>
#include <regex>
#include <cassert>
#include <utility>

namespace arbiterAI
{

/// The context checkpoints \p options ask a slot engine for.
static CheckpointConfig checkpointConfig(const RuntimeOptions &options)
{
    CheckpointConfig config;
    config.maxPerSlot=options.ctxCheckpoints.value_or(config.maxPerSlot);
    config.minStep=options.checkpointMinStep.value_or(config.minStep);
    config.swaFull=options.swaFull.value_or(llama_context_default_params().swa_full);
    return config;
}

/// Re-resolves the live options (the registry's RuntimeOptionApply::Live) on
/// a model that is already loaded: the model config merged with this load
/// call's override.  Load-time options keep the values the model loaded with.
static void refreshInferenceOptions(const std::string &model, LoadedModel &entry,
    const RuntimeOptions &optionsOverride)
{
    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(model);
    if(!modelInfo.has_value())
        return;

    RuntimeOptions resolved=modelInfo->runtimeOptions;
    resolved.mergeFrom(optionsOverride);

    RuntimeOptions updated=entry.activeOptions;
    updated.takeLiveOptions(resolved);
    if(runtimeOptionsToJson(updated)!=runtimeOptionsToJson(entry.activeOptions))
        spdlog::info("Model '{}': runtime_options are now {}", model, runtimeOptionsToJson(updated).dump());
    entry.activeOptions=updated;
    entry.requestedOptions.takeLiveOptions(optionsOverride);
}

/// llama.cpp names each tensor a buffer override moved at debug level
/// ("tensor blk.0.ffn_up_exps.weight (2 MiB q8_0) buffer type overridden to
/// CPU_REPACK"); the server log gets them at info, in one line.
static void logOverriddenTensors(const std::string &model, const std::string &logOutput)
{
    static const std::regex overriddenRe(R"(tensor (\S+) \(([^)]*)\) buffer type overridden to (\S+))");
    std::string moved;
    int count=0;
    for(std::sregex_iterator it(logOutput.begin(), logOutput.end(), overriddenRe), end; it!=end; ++it)
    {
        moved+=(moved.empty()?"":", ")+(*it)[1].str()+" ("+(*it)[2].str()+") -> "+(*it)[3].str();
        ++count;
    }
    if(count>0)
        spdlog::info("Model '{}': {} tensors on overridden buffer types: {}", model, count, moved);
}

ModelRuntime &ModelRuntime::instance()
{
    static ModelRuntime runtime;
    return runtime;
}

ModelRuntime::ModelLease::~ModelLease()
{
    reset();
}

ModelRuntime::ModelLease::ModelLease(ModelLease &&other) noexcept
    :m_runtime(std::exchange(other.m_runtime, nullptr)),
     m_engine(std::exchange(other.m_engine, nullptr)), m_resources(std::move(other.m_resources))
{
}

ModelRuntime::ModelLease &ModelRuntime::ModelLease::operator=(ModelLease &&other) noexcept
{
    if(this!=&other)
    {
        reset();
        m_resources=std::move(other.m_resources);
        m_engine=std::exchange(other.m_engine, nullptr);
        m_runtime=std::exchange(other.m_runtime, nullptr);
    }
    return *this;
}

void ModelRuntime::ModelLease::reset()
{
    if(!m_runtime)
        return;
    ModelRuntime *runtime=std::exchange(m_runtime, nullptr);
    const std::string model=std::move(m_resources.modelName);
    const uint64_t loadId=m_resources.loadId;
    m_engine=nullptr;
    // Shared template references must disappear while the load is pinned.
    m_resources=LoadedModel{};
    runtime->releaseModelLease(model, loadId);
}

ErrorCode ModelRuntime::acquireModel(const std::string &model, ModelLease &lease)
{
    if(lease)
        return ErrorCode::InvalidRequest;
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it=m_models.find(model);
    if(m_shuttingDown||it==m_models.end()||it->second.state!=ModelState::Loaded||it->second.providerManaged)
        return ErrorCode::ModelNotLoaded;
    LoadedModel &entry=it->second;
    if(entry.loadId==0)
        entry.loadId=m_nextLoadId++;
    lease.m_resources=entry;
    lease.m_engine=entry.engine.get();
    // The lease count pins the runtime's engine. A queued generation may own
    // this lease without making engine -> generation -> engine a shared cycle.
    lease.m_resources.engine.reset();
    lease.m_runtime=this;
    ++entry.leaseCount;
    entry.lastUsed=std::chrono::steady_clock::now();
    return ErrorCode::Success;
}

ErrorCode ModelRuntime::loadAndAcquireModel(const std::string &model, ModelLease &lease)
{
    if(lease)
        return ErrorCode::InvalidRequest;
    for(int attempt=0; attempt<3; ++attempt)
    {
        ErrorCode result=loadModel(model);
        if(result!=ErrorCode::Success)
            return result;
        result=acquireModel(model, lease);
        if(result!=ErrorCode::ModelNotLoaded)
            return result;
    }
    return ErrorCode::ModelNotLoaded;
}

size_t ModelRuntime::getModelLeaseCount(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it=m_models.find(model);
    return it==m_models.end()?0:it->second.leaseCount;
}

void ModelRuntime::releaseModelLease(const std::string &model, uint64_t loadId)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it=m_models.find(model);
    assert(it!=m_models.end()&&it->second.loadId==loadId&&it->second.leaseCount>0);
    --it->second.leaseCount;
    m_lifetimeCv.notify_all();
}

bool ModelRuntime::modelBusyLocked(const LoadedModel &entry) const
{
    return entry.leaseCount>0||isInferenceActive(entry.modelName);
}

bool ModelRuntime::anyModelBusyLocked() const
{
    return anyModelLeasedLocked()||isInferenceActive();
}

bool ModelRuntime::anyModelLeasedLocked() const
{
    for(const auto &pair:m_models)
    {
        if(pair.second.leaseCount>0)
            return true;
    }
    return false;
}

void ModelRuntime::reset()
{
    ModelRuntime &rt=instance();
    rt.shutdown();
    std::lock_guard<std::mutex> lock(rt.m_mutex);
    rt.m_sessionCache=std::make_shared<SessionCache>();

    // Reset RAM budget to default (50% of system RAM)
    SystemInfo hw=HardwareDetector::instance().getSystemInfo();
    rt.m_readyRamBudgetMb=hw.totalRamMb/2;
}

void ModelRuntime::shutdown()
{
    stopDownloadThreads();

    std::lock_guard<std::mutex> loadLock(m_loadMutex);
    std::unique_lock<std::mutex> lock(m_mutex);
    // Release needs m_mutex. Never wait while retaining it; m_loadMutex blocks
    // new loads, and m_shuttingDown blocks acquisition during this interval.
    m_lifetimeCv.wait(lock, [this]() { return !anyModelLeasedLocked(); });

    m_downloadThreads.clear();
    m_queuedDownloads.clear();
    m_activeVariantDownloads.clear();
    m_activeDownloadCount=0;
    m_maxConcurrentDownloads=2;

    // Free all llama.cpp resources
    for(auto &pair:m_models)
    {
        freeLlamaModel(pair.second);
    }

    m_models.clear();
    m_loadRequests.clear();
    m_vramReturnsUntil={};
    {
        std::lock_guard<std::mutex> activeLock(m_activeInferenceMutex);
        m_activeInference.clear();
    }
    while(!m_pendingSwaps.empty())
    {
        m_pendingSwaps.pop();
    }
    m_shuttingDown=false;
    m_lifetimeCv.notify_all();
}

ModelRuntime::ModelRuntime()
{
    // Default ready RAM budget: 50% of total system RAM
    SystemInfo hw=HardwareDetector::instance().getSystemInfo();
    m_readyRamBudgetMb=hw.totalRamMb/2;
    m_swapWorker=std::thread(&ModelRuntime::swapWorkerLoop, this);
}

ModelRuntime::~ModelRuntime()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopSwapWorker=true;
        m_lifetimeCv.notify_all();
    }
    m_swapWorker.join();
    // Stop engines and invalidate snapshots while contexts, adapters and the
    // inference mutex still exist, rather than relying on member destruction order.
    shutdown();
}

void ModelRuntime::stopDownloadThreads()
{
    // Wake queued downloads so they give up waiting for a slot.
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_shuttingDown=true;
        m_downloadCv.notify_all();
        m_lifetimeCv.notify_all();
    }

    for(std::thread &t:m_downloadThreads)
    {
        if(t.joinable())
        {
            t.join();
        }
    }
}

// ---- llama.cpp log capture ------------------------------------------------

// Thread-local pointer to the active ModelRuntime capturing logs.
// Only one load happens at a time (under m_mutex), so this is safe.
static ModelRuntime *s_capturingInstance=nullptr;

static void llamaLogCallback(enum ggml_log_level level, const char *text, void *userData)
{
    (void)userData;
    ModelRuntime *rt=s_capturingInstance;
    if(rt)
    {
        rt->appendLlamaLog(text);
    }

    // Also forward to spdlog so logs still appear in the server log
    if(text)
    {
        std::string msg(text);
        // Strip trailing newline for spdlog
        while(!msg.empty()&&(msg.back()=='\n'||msg.back()=='\r'))
        {
            msg.pop_back();
        }
        if(msg.empty()) return;

        switch(level)
        {
            case GGML_LOG_LEVEL_ERROR:
                spdlog::error("[llama] {}", msg);
                break;
            case GGML_LOG_LEVEL_WARN:
                spdlog::warn("[llama] {}", msg);
                break;
            case GGML_LOG_LEVEL_DEBUG:
                spdlog::debug("[llama] {}", msg);
                break;
            default:
                spdlog::info("[llama] {}", msg);
                break;
        }
    }
}

void ModelRuntime::appendLlamaLog(const char *text)
{
    if(m_capturingLlamaLog&&text)
    {
        m_llamaLogCapture<<text;
    }
}

void ModelRuntime::beginLlamaLogCapture()
{
    m_llamaLogCapture.str("");
    m_llamaLogCapture.clear();
    m_capturingLlamaLog=true;
    s_capturingInstance=this;
    llama_log_set(llamaLogCallback, nullptr);
}

void ModelRuntime::endLlamaLogCapture()
{
    m_capturingLlamaLog=false;
    s_capturingInstance=nullptr;
    llama_log_set(llamaLogCallback, nullptr); // keep forwarding to spdlog
}

const char *loadFailureReasonToString(LoadFailureReason reason)
{
    switch(reason)
    {
        case LoadFailureReason::FileNotFound:     return "file_not_found";
        case LoadFailureReason::FileCorrupt:       return "file_corrupt";
        case LoadFailureReason::InsufficientVram:  return "insufficient_vram";
        case LoadFailureReason::InsufficientRam:   return "insufficient_ram";
        case LoadFailureReason::ContextTooLarge:   return "context_too_large";
        case LoadFailureReason::UnsupportedArch:   return "unsupported_arch";
        case LoadFailureReason::BackendError:      return "backend_error";
        case LoadFailureReason::VulkanDeviceLost:  return "vulkan_device_lost";
        case LoadFailureReason::UnsupportedOption: return "unsupported_option";
        case LoadFailureReason::DraftVocabMismatch: return "draft_vocab_mismatch";
        default:                                   return "unknown";
    }
}

LoadErrorDetail ModelRuntime::classifyLoadFailure(
    const std::string &llamaLog,
    const std::string &model,
    const std::string &filePath,
    int contextSize) const
{
    LoadErrorDetail detail;
    detail.llamaLog=llamaLog;

    std::string logLower=llamaLog;
    std::transform(logLower.begin(), logLower.end(), logLower.begin(), ::tolower);

    // Check for file-not-found / failed-to-open
    if(logLower.find("failed to open")!=std::string::npos||
        logLower.find("no such file")!=std::string::npos)
    {
        detail.reason=LoadFailureReason::FileNotFound;
        detail.summary="Model file not found: "+filePath;
        detail.suggestion="The GGUF file does not exist at the expected path. "
            "Re-download the model or verify the file path in the model configuration.";
        detail.action="redownload";
        detail.recoverable=true;
        return detail;
    }

    // Check for corrupt / truncated GGUF
    if(logLower.find("invalid magic")!=std::string::npos||
        logLower.find("gguf_init")!=std::string::npos&&logLower.find("fail")!=std::string::npos||
        logLower.find("unexpected end")!=std::string::npos||
        logLower.find("truncated")!=std::string::npos||
        logLower.find("invalid header")!=std::string::npos||
        logLower.find("bad magic")!=std::string::npos||
        logLower.find("corrupted or incomplete")!=std::string::npos)
    {
        detail.reason=LoadFailureReason::FileCorrupt;
        detail.summary="Model file appears corrupt or truncated: "+filePath;
        detail.suggestion="Delete the file and re-download it. "
            "The download may have been interrupted or the file was partially written.";
        detail.action="delete_and_redownload";
        detail.recoverable=true;
        return detail;
    }

    // Check for Vulkan device lost (GPU driver reset or hung pipeline)
    if(logLower.find("errordevicelost")!=std::string::npos||
        logLower.find("error_device_lost")!=std::string::npos||
        logLower.find("device lost")!=std::string::npos||
        logLower.find("vk_error_device_lost")!=std::string::npos||
        logLower.find("vk::queue::submit")!=std::string::npos&&logLower.find("lost")!=std::string::npos)
    {
        detail.reason=LoadFailureReason::VulkanDeviceLost;
        detail.summary="Vulkan device lost during model load — the GPU driver may have reset";
        detail.suggestion="The Vulkan backend will be reinitialized automatically. "
            "If this persists, restart the server. Possible causes: GPU overheating, "
            "driver bug, or another process crashing the GPU.";
        detail.action="reinit_backend";
        detail.recoverable=true;
        return detail;
    }

    // A context beyond the model's training context that then fails to
    // allocate: llama.cpp only warns "n_ctx_seq (N) > n_ctx_train (M)".
    if(logLower.find("> n_ctx_train")!=std::string::npos&&
        logLower.find("failed to allocate")!=std::string::npos)
    {
        detail.reason=LoadFailureReason::ContextTooLarge;
        detail.summary="Requested context size "+std::to_string(contextSize)+" exceeds model or hardware limits";
        detail.suggestion="Use a smaller context size. The model may support a maximum context window smaller "
            "than what was requested.";
        detail.action="reduce_context";
        detail.recoverable=true;
        return detail;
    }

    // Check for VRAM / GPU memory allocation failures
    if(logLower.find("out of memory")!=std::string::npos||
        logLower.find("cuda error")!=std::string::npos||
        logLower.find("cudamalloc")!=std::string::npos||
        logLower.find("not enough vram")!=std::string::npos||
        logLower.find("vk_error_out_of_device_memory")!=std::string::npos||
        logLower.find("failed to allocate")!=std::string::npos&&logLower.find("buffer")!=std::string::npos||
        logLower.find("ggml_backend_cuda")!=std::string::npos&&logLower.find("error")!=std::string::npos||
        logLower.find("ggml_cuda_error")!=std::string::npos)
    {
        detail.reason=LoadFailureReason::InsufficientVram;
        detail.summary="Insufficient GPU memory to load model with context size "+std::to_string(contextSize);
        detail.suggestion="Try reducing the context size, use a smaller quantization variant, "
            "or unload other models to free VRAM.";
        detail.action="reduce_context";
        detail.recoverable=true;
        return detail;
    }

    // Check for RAM allocation failures
    if(logLower.find("bad_alloc")!=std::string::npos||
        logLower.find("cannot allocate memory")!=std::string::npos||
        logLower.find("enomem")!=std::string::npos)
    {
        detail.reason=LoadFailureReason::InsufficientRam;
        detail.summary="Insufficient system RAM to load model";
        detail.suggestion="Close other applications, unload other models, or use a smaller quantization variant.";
        detail.action="reduce_context";
        detail.recoverable=true;
        return detail;
    }

    // Check for CLIP / multimodal projection file loaded as main model
    if(logLower.find("clip cannot be used as main model")!=std::string::npos||
        logLower.find("mmproj")!=std::string::npos&&logLower.find("clip")!=std::string::npos)
    {
        detail.reason=LoadFailureReason::UnsupportedArch;
        detail.summary="File is a CLIP/mmproj multimodal projection, not a standalone model: "+filePath;
        detail.suggestion="This file is a vision encoder projection used with --mmproj, not a model. "
            "Remove this variant from the model config and use the correct GGUF model file instead.";
        detail.action="fix_config";
        detail.recoverable=false;
        return detail;
    }

    // Check for unsupported architecture
    if(logLower.find("unknown model architecture")!=std::string::npos||
        logLower.find("unsupported model")!=std::string::npos||
        logLower.find("unknown arch")!=std::string::npos)
    {
        detail.reason=LoadFailureReason::UnsupportedArch;
        detail.summary="Model architecture is not supported by this llama.cpp build";
        detail.suggestion="Update the server to a newer version that supports this model architecture, "
            "or use a different model.";
        detail.action="update_server";
        detail.recoverable=false;
        return detail;
    }

    // Generic model load failure — still include the log for debugging
    if(logLower.find("failed to load model")!=std::string::npos)
    {
        detail.reason=LoadFailureReason::BackendError;
        detail.summary="llama.cpp failed to load the model from: "+filePath;
        detail.suggestion="Check the llama.cpp log output above for specific error details. "
            "Common causes include corrupt files, insufficient memory, or unsupported model formats.";
        detail.action="check_logs";
        detail.recoverable=false;
        return detail;
    }

    // Fallback: generic context creation failure
    detail.reason=LoadFailureReason::Unknown;
    detail.summary="Model load failed for '"+model+"'";
    detail.suggestion="Check the server log for llama.cpp error output.";
    detail.action="check_logs";
    detail.recoverable=false;
    return detail;
}

LoadErrorDetail ModelRuntime::getLastLoadError() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastLoadError;
}

void ModelRuntime::setMaxConcurrentDownloads(int max)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_maxConcurrentDownloads=std::max(1, max);
    m_downloadCv.notify_all();
}

int ModelRuntime::getMaxConcurrentDownloads() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_maxConcurrentDownloads;
}

void ModelRuntime::setModelsDir(const std::string &dir)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_modelsDir=dir;
    // Ensure trailing slash for path concatenation
    if(!m_modelsDir.empty()&&m_modelsDir.back()!='/')
    {
        m_modelsDir+='/';
    }
}

std::string ModelRuntime::getModelsDir() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_modelsDir;
}

bool ModelRuntime::loadRequestDiffers(const LoadedModel &entry, const std::string &variant, int contextSize,
    const RuntimeOptions &optionsOverride, const std::vector<int> &targetDevices, bool applyToLoaded)
{
    if(!variant.empty()&&variant!=entry.variant)
        return true;
    // Compared with both the last request and the result, so a request the
    // fit calculator clamped does not reload again on every repeat.
    if(contextSize>0&&contextSize!=entry.requestedContextSize&&contextSize!=entry.contextSize)
        return true;
    // An empty override asks for the config's options only from an explicit
    // load; before an inference it just means "as loaded". Live options are
    // applied by refreshInferenceOptions, so they never need a reload.
    if(applyToLoaded||!runtimeOptionsToJson(optionsOverride).empty())
    {
        RuntimeOptions requested=optionsOverride;
        requested.takeLiveOptions(entry.requestedOptions);
        if(runtimeOptionsToJson(requested)!=runtimeOptionsToJson(entry.requestedOptions))
            return true;
    }
    if(!targetDevices.empty())
    {
        std::vector<int> requested=targetDevices;
        std::vector<int> current=entry.gpuIndices;
        std::sort(requested.begin(), requested.end());
        std::sort(current.begin(), current.end());
        if(requested!=current)
            return true;
    }
    return false;
}

void ModelRuntime::rememberLoadRequestLocked(const std::string &model, const LoadRequest &request,
    const std::string &selectedVariant, bool awaitingDownload)
{
    LoadRequest saved=request;
    saved.selectedVariant=selectedVariant;
    saved.awaitingDownload=awaitingDownload;
    saved.selectedFiles.clear();
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(model);
    if(info.has_value())
    {
        for(const ModelVariant &variant:info->variants)
        {
            if(variant.quantization==selectedVariant)
            {
                for(const VariantDownload &file:info->downloadFiles(variant))
                    saved.selectedFiles.push_back(file.filename);
                break;
            }
        }
    }
    m_loadRequests[model]=std::move(saved);
}

void ModelRuntime::forgetLoadConfiguration(const std::string &model)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_loadRequests.erase(model);
}

void ModelRuntime::forgetLoadConfigurationForFiles(const std::string &model,
    const std::vector<std::string> &deletedFiles)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto saved=m_loadRequests.find(model);
    if(saved==m_loadRequests.end())
        return;
    for(const std::string &filename:deletedFiles)
    {
        if(std::find(saved->second.selectedFiles.begin(), saved->second.selectedFiles.end(), filename)
            !=saved->second.selectedFiles.end())
        {
            m_loadRequests.erase(saved);
            return;
        }
    }
}

ErrorCode ModelRuntime::loadModel(
    const std::string &model,
    const std::string &variant,
    int contextSize,
    const RuntimeOptions &optionsOverride,
    const std::vector<int> &targetDevices,
    bool applyToLoaded)
{
    std::lock_guard<std::mutex> loadLock(m_loadMutex);
    std::unique_lock<std::mutex> lock(m_mutex);
    return loadModelRequestLocked(lock, model, variant, contextSize, optionsOverride, targetDevices, applyToLoaded);
}

ErrorCode ModelRuntime::loadModelRequestLocked(std::unique_lock<std::mutex> &lock,
    const std::string &model, const std::string &variant, int contextSize,
    const RuntimeOptions &optionsOverride, const std::vector<int> &targetDevices, bool applyToLoaded)
{
    if(m_shuttingDown)
        return ErrorCode::ServerOverloaded;
    LoadRequest request;
    auto saved=m_loadRequests.find(model);
    if(saved!=m_loadRequests.end())
        request=saved->second;
    if(!variant.empty())
    {
        request.variant=variant;
        request.awaitingDownload=false;
    }
    if(contextSize>0)
        request.contextSize=contextSize;
    if(!targetDevices.empty())
        request.targetDevices=targetDevices;
    if(applyToLoaded||!runtimeOptionsToJson(optionsOverride).empty())
        request.optionsOverride=optionsOverride;
    const std::string resolvedVariant=request.awaitingDownload?request.selectedVariant:request.variant;

    auto it=m_models.find(model);
    bool resident=it!=m_models.end()&&!it->second.providerManaged
        &&(it->second.state==ModelState::Loaded||it->second.state==ModelState::Ready);

    if(!resident)
    {
        ErrorCode result=loadModelLocked(lock, model, resolvedVariant, request.contextSize,
            request.optionsOverride, request.targetDevices, applyToLoaded, &request);
        if(result==ErrorCode::Success)
            rememberLoadRequestLocked(model, request, m_models.at(model).variant, false);
        return result;
    }

    if(!loadRequestDiffers(it->second, variant, contextSize, request.optionsOverride, targetDevices, applyToLoaded))
    {
        // Matching explicit selections still establish caller intent. Omitted
        // fields retain their provenance, and only Live options change here.
        LoadRequest original;
        if(saved!=m_loadRequests.end())
            original=saved->second;
        else
        {
            original.variant=it->second.variant;
            original.contextSize=it->second.requestedContextSize;
            original.optionsOverride=it->second.requestedOptions;
            original.targetDevices=it->second.gpuIndices;
        }
        ErrorCode result=loadModelLocked(lock, model, variant, contextSize,
            request.optionsOverride, targetDevices, applyToLoaded);
        if(result==ErrorCode::Success
            &&(applyToLoaded||!variant.empty()||contextSize>0||!targetDevices.empty()))
        {
            if(!variant.empty())
                original.variant=variant;
            if(contextSize>0)
                original.contextSize=contextSize;
            if(!targetDevices.empty())
                original.targetDevices=targetDevices;
            if(applyToLoaded)
                original.optionsOverride.takeLiveOptions(optionsOverride);
            if(saved!=m_loadRequests.end())
                m_loadRequests[model]=std::move(original);
            else
                rememberLoadRequestLocked(model, original, m_models.at(model).variant, false);
        }
        return result;
    }

    if(modelBusyLocked(it->second))
    {
        m_lastLoadError=LoadErrorDetail{};
        m_lastLoadError.summary="Model '"+model+"' is in use; retry after requests finish";
        m_lastLoadError.recoverable=true;
        return ErrorCode::ServerOverloaded;
    }

    if(it->second.locked)
    {
        m_lastLoadError=LoadErrorDetail{};
        m_lastLoadError.summary="Model '"+model+"' is locked; unlock it to reload it with new settings";
        m_lastLoadError.recoverable=true;
        spdlog::warn("Not reloading '{}' with new settings: it is locked", model);
        return ErrorCode::ModelLocked;
    }

    LoadedModel &entry=it->second;
    std::string previousVariant=entry.variant;
    int previousContext=entry.requestedContextSize>0?entry.requestedContextSize:entry.contextSize;
    RuntimeOptions previousOptions=entry.requestedOptions;
    std::vector<int> previousDevices=entry.gpuIndices;
    bool pinned=entry.pinned;

    spdlog::info("Reloading model '{}' with new settings (variant '{}' -> '{}', context {} -> {})",
        model, previousVariant, variant.empty()?previousVariant:variant, entry.contextSize,
        contextSize>0?std::to_string(contextSize):"default");

    // Free VRAM before the release, so the wait below can tell when the
    // driver has actually handed the model's memory back.
    std::map<int, int> expectFreeMb;
    bool onGpu=!previousDevices.empty();
    if(onGpu)
    {
        HardwareDetector::instance().refresh();
        for(const GpuInfo &gpu:HardwareDetector::instance().getGpus())
        {
            if(std::find(previousDevices.begin(), previousDevices.end(), gpu.index)!=previousDevices.end())
                expectFreeMb[gpu.index]=gpu.vramFreeMb+1024;
        }
    }

    freeLlamaModel(entry);
    entry.state=ModelState::Unloaded;
    entry.vramUsageMb=0;
    entry.ramUsageMb=0;
    entry.perGpuVramMb.clear();
    if(onGpu)
        HardwareDetector::instance().refreshUntilVramSettles(std::chrono::seconds(15), expectFreeMb);

    ErrorCode result=loadModelLocked(lock, model, resolvedVariant, request.contextSize,
        request.optionsOverride, request.targetDevices, false, &request);

    if(result==ErrorCode::Success)
        rememberLoadRequestLocked(model, request, m_models.at(model).variant, false);

    if(result!=ErrorCode::Success&&result!=ErrorCode::ModelDownloading)
    {
        LoadErrorDetail failure=m_lastLoadError;
        spdlog::warn("Reload of '{}' failed; restoring the previous settings", model);

        if(onGpu)
            HardwareDetector::instance().refreshUntilVramSettles(std::chrono::seconds(15));
        if(loadModelLocked(lock, model, previousVariant, previousContext, previousOptions, previousDevices)!=ErrorCode::Success)
            spdlog::error("Could not restore '{}' with its previous settings; it is unloaded", model);
        m_lastLoadError=failure;
    }

    auto reloaded=m_models.find(model);
    if(reloaded!=m_models.end())
        reloaded->second.pinned=pinned;

    return result;
}

ErrorCode ModelRuntime::loadModelLocked(
    std::unique_lock<std::mutex> &lock,
    const std::string &model,
    const std::string &variant,
    int contextSize,
    const RuntimeOptions &optionsOverride,
    const std::vector<int> &targetDevices,
    bool applyToLoaded,
    const LoadRequest *request)
{
    // Clear previous load error
    m_lastLoadError=LoadErrorDetail{};

    // Check if already loaded
    auto it=m_models.find(model);
    if(it!=m_models.end())
    {
        if(it->second.state==ModelState::Loaded)
        {
            it->second.lastUsed=std::chrono::steady_clock::now();
            if(applyToLoaded)
                refreshInferenceOptions(model, it->second, optionsOverride);
            return ErrorCode::Success;
        }
        if(it->second.state==ModelState::Downloading&&(variant.empty()||variant==it->second.variant))
        {
            if(request)
                rememberLoadRequestLocked(model, *request, it->second.variant, true);
            return ErrorCode::ModelDownloading;
        }
        if(it->second.state==ModelState::Ready)
        {
            // Promote from Ready to Loaded
            // If llama model is in RAM but context was freed, recreate context
            if(it->second.llamaModel&&!it->second.engine)
            {
                // the options the model loaded with, as a fresh load builds them
                llama_context_params cparams=buildContextParams(it->second.activeOptions,
                    static_cast<uint32_t>(it->second.contextSize));
                spdlog::info("Recreating the llama context of model '{}' ({})", model,
                    describeContextParams(cparams));

                llama_context *llamaCtx=llama_init_from_model(it->second.llamaModel, cparams);
                if(!llamaCtx)
                {
                    spdlog::error("Failed to recreate llama context for model: {}", model);
                    return ErrorCode::ModelLoadError;
                }
                // the options loaded once, so they build again
                std::string speculativeError;
                std::unique_ptr<LlamaSpeculative> speculative=LlamaSpeculative::create(it->second.activeOptions,
                    it->second.llamaModel, llamaCtx, it->second.draftModel, speculativeError);
                it->second.engine=std::make_shared<SlotEngine>(it->second.llamaModel, llamaCtx, m_inferenceMutex,
                    std::move(speculative), checkpointConfig(it->second.activeOptions),
                    it->second.activeOptions.prefillYield.value_or(0), m_sessionCache,
                    it->second.activeOptions.promptCacheAffinityProtectionSeconds.value_or(300), modelDemand(model));
            }
            it->second.state=ModelState::Loaded;
            it->second.lastUsed=std::chrono::steady_clock::now();
            if(applyToLoaded)
                refreshInferenceOptions(model, it->second, optionsOverride);
            spdlog::info("Promoted model '{}' from Ready to Loaded", model);
            return ErrorCode::Success;
        }
    }

    // Look up model info from ModelManager
    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(model);
    if(!modelInfo.has_value())
    {
        spdlog::error("Model '{}' not found in ModelManager", model);
        return ErrorCode::ModelNotFound;
    }

    // Determine which variant to use
    std::string selectedVariant=variant;
    if(selectedVariant.empty()&&!modelInfo->variants.empty())
    {
        selectedVariant=selectBestVariant(modelInfo.value());
    }

    // Determine context size
    // For llama provider models, contextSize=0 means "use model's native
    // training context from GGUF metadata" — resolved in loadLlamaModel after
    // loading model weights.  For cloud models, fall back to the config value.
    int resolvedContext=contextSize;

    // A config's default_context stands in for a load that gives none, so the
    // load does not take the largest KV cache that fits
    if(resolvedContext<=0&&modelInfo->defaultContext>0)
    {
        resolvedContext=modelInfo->defaultContext;
        spdlog::info("Using the configured default context {} for model '{}'", resolvedContext, model);
    }

    bool useNativeContext=(resolvedContext<=0&&modelInfo->provider=="llama");

    if(resolvedContext<=0&&!useNativeContext)
    {
        resolvedContext=modelInfo->contextWindow;
    }

    // Check hardware fit
    if(!modelInfo->variants.empty())
    {
        // Fit against VRAM the eviction below can reclaim; fitting against
        // only what is free now falls back to CPU whenever another model holds
        // the GPU, and never evicts it. The cached reading may be older than
        // the models loaded since, and a load past the real free VRAM can
        // lose the device.
        HardwareDetector::instance().refresh();
        for(const GpuInfo &gpu:HardwareDetector::instance().getGpus())
            spdlog::info("Fit check of '{}': GPU {} has {} of {} MiB free", model, gpu.index, gpu.vramFreeMb, gpu.vramTotalMb);
        SystemInfo hw=hardwareWithReclaimableVramLocked();

        // Find the selected variant
        const ModelVariant *selectedVar=nullptr;
        for(const ModelVariant &v:modelInfo->variants)
        {
            if(v.quantization==selectedVariant)
            {
                selectedVar=&v;
                break;
            }
        }

        if(selectedVar)
        {
            // options that keep weights off the GPU, and the KV cache types,
            // change what fits: once the files are on disk their tensor tables
            // say by how much
            RuntimeOptions fitOptions=modelInfo->runtimeOptions;
            fitOptions.mergeFrom(optionsOverride);
            std::optional<WeightPlacement> placement;
            if(fitOptions.movesWeightsOffGpu()||fitOptions.nGpuLayers.has_value()
                ||fitOptions.kvCacheTypeK.has_value()||fitOptions.kvCacheTypeV.has_value())
            {
                std::vector<std::string> paths;
                for(const VariantDownload &file:selectedVar->getAllFiles())
                    paths.push_back(m_modelsDir+file.filename);
                const bool onDisk=!paths.empty()&&std::all_of(paths.begin(), paths.end(),
                    [](const std::string &path) { return std::filesystem::exists(path); });
                WeightPlacement read;
                std::string error;
                if(onDisk&&readWeightPlacement(paths, fitOptions, read, error))
                    placement=read;
                else if(onDisk)
                    spdlog::warn("Model '{}': {}; the fit check counts every weight on the GPU", model, error);
            }

            std::optional<DraftModel> draft;
            if(modelInfo->provider=="llama")
            {
                ErrorCode resolved=resolveDraftModel(model, fitOptions, draft);
                if(resolved!=ErrorCode::Success)
                    return resolved;
            }

            // the draft model loads beside the model: its VRAM counts too
            int draftVramMb=0;
            int draftVramPer1k=0;
            if(draft.has_value())
            {
                RuntimeOptions draftFitOptions;
                draftFitOptions.nParallel=fitOptions.nParallel;
                ModelFit draftFit=ModelFitCalculator::calculateModelFit(draft->info, draft->variant, hw, draftFitOptions);
                if(fitOptions.specDraftNGpuLayers.value_or(-1)!=0)
                {
                    draftVramMb=draftFit.minVramMb;
                    if(draft->info.contextScaling.has_value())
                    {
                        const ContextScaling &draftScaling=draft->info.contextScaling.value();
                        draftVramPer1k=draftScaling.vramPer1kContextMb;
                        const int targetBase=modelInfo->contextScaling.has_value()
                            ?modelInfo->contextScaling->baseContext:modelInfo->contextWindow;
                        const int slots=std::max(1, fitOptions.nParallel.value_or(1));
                        draftVramMb=std::max(0, draftVramMb+
                            ((targetBase-draftScaling.baseContext)/1024)*draftVramPer1k*slots);
                    }
                }
                spdlog::info("Fit check of '{}' variant '{}' counts its draft model '{}' variant '{}': {} MiB of VRAM"
                    " at the target's base context, plus {} MiB per 1K context tokens per slot",
                    model, selectedVariant, draft->info.model, draft->variant.quantization, draftVramMb, draftVramPer1k);
            }

            ModelFit fit=ModelFitCalculator::calculateModelFit(modelInfo.value(), *selectedVar, hw, fitOptions, placement,
                draftVramMb, draftVramPer1k);
            if(modelInfo->contextScaling.has_value()&&fit.vramPer1kContextMb!=modelInfo->contextScaling->vramPer1kContextMb)
            {
                spdlog::info("Fit check of '{}' variant '{}': {} MiB per 1K context tokens with KV cache k={} v={}"
                    " (vram_per_1k_context_mb {} at f16, of which the attention layers' KV {:.1f})",
                    model, selectedVariant, fit.vramPer1kContextMb, fitOptions.kvCacheTypeK.value_or("f16"),
                    fitOptions.kvCacheTypeV.value_or("f16"), modelInfo->contextScaling->vramPer1kContextMb,
                    placement->kvBytesPerTokenF16*1024.0/(1024.0*1024.0));
            }
            if(fitOptions.movesWeightsOffGpu()||(placement.has_value()&&placement->layersOffGpu))
            {
                spdlog::info("Fit check of '{}' variant '{}' with weights off the GPU ({}): needs {} MiB of VRAM and {} MiB of RAM for the moved weights: {}",
                    model, selectedVariant,
                    placement.has_value()?"from the GGUF tensor table":"before the download: free VRAM and RAM against min_vram_mb",
                    fit.minVramMb, fit.cpuWeightsMb, fit.canRun?"fits":"does not fit ("+fit.limitingFactor+")");
            }

            // Devices the caller names: the fit is theirs alone
            bool forcedOntoDevices=false;
            if(!targetDevices.empty())
            {
                SystemInfo targetHw=hw;
                for(GpuInfo &gpu:targetHw.gpus)
                {
                    if(std::find(targetDevices.begin(), targetDevices.end(), gpu.index)==targetDevices.end())
                    {
                        gpu.vramFreeMb=0;
                        gpu.vramTotalMb=0;
                    }
                }
                ModelFit targetFit=ModelFitCalculator::calculateModelFit(modelInfo.value(), *selectedVar, targetHw, fitOptions,
                    placement, draftVramMb, draftVramPer1k);
                if(targetFit.canRun&&targetFit.maxContextSize>0)
                {
                    fit=targetFit;
                }
                else if(ModelFitCalculator::sumFreeVram(hw, targetDevices)>0)
                {
                    // asked for, the devices load it even when the estimate says
                    // no, at the config's base context: an unresolved context
                    // would be the model's training context, which a GPU the
                    // estimate already rejects cannot hold
                    fit.canRun=true;
                    forcedOntoDevices=true;
                    fit.limitingFactor.clear();
                    fit.maxContextSize=modelInfo->contextScaling.has_value()
                        ?modelInfo->contextScaling->baseContext:std::min(modelInfo->contextWindow, 4096);
                    spdlog::warn("Model '{}' variant '{}' does not fit devices {} by the estimate; loading there as asked, "
                        "at context {}", model, selectedVariant, nlohmann::json(targetDevices).dump(), fit.maxContextSize);
                }
                fit.gpuIndices=targetDevices;
            }

            const bool shortOfVram=!hw.gpus.empty()&&(!fit.canRun||fit.gpuIndices.empty()||forcedOntoDevices
                ||(resolvedContext>0&&fit.maxContextSize<resolvedContext));
            if(shortOfVram&&std::chrono::steady_clock::now()<m_vramReturnsUntil)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                return loadModelLocked(lock, model, variant, contextSize, optionsOverride, targetDevices, applyToLoaded, request);
            }

            std::vector<std::string> locks=lockedModelsLocked(model);
            if(!locks.empty()&&lockBlocksLoad(fit, !hw.gpus.empty(), forcedOntoDevices, fitOptions))
            {
                std::string lockedNames;
                for(const std::string &name:locks)
                    lockedNames+=(lockedNames.empty()?"'":", '")+name+"'";
                std::string available;
                for(const std::string &name:availableModelsLocked())
                    available+=(available.empty()?"":", ")+name;
                m_lastLoadError.reason=LoadFailureReason::InsufficientVram;
                m_lastLoadError.summary="Model '"+model+"' does not fit on the GPU beside the locked model"
                    +(locks.size()>1?"s ":" ")+lockedNames+"; available models: "+(available.empty()?"none":available);
                m_lastLoadError.suggestion="Use one of the available models, or unlock "+lockedNames+" to load this one.";
                m_lastLoadError.recoverable=true;
                spdlog::warn("{}", m_lastLoadError.summary);
                return ErrorCode::ModelLocked;
            }

            if(!fit.canRun)
            {
                m_lastLoadError.reason=(fit.limitingFactor=="ram")
                    ?LoadFailureReason::InsufficientRam
                    :LoadFailureReason::InsufficientVram;
                m_lastLoadError.summary="Model '"+model+"' variant '"+selectedVariant+
                    "' cannot run on this hardware: "+fit.limitingFactor;
                m_lastLoadError.suggestion=(fit.limitingFactor=="ram")
                    ?"Insufficient system RAM. Try a smaller quantization variant or close other applications."
                    :"Insufficient VRAM. Try a smaller quantization variant, reduce context size, or unload other models.";
                m_lastLoadError.action="use_smaller_variant";
                m_lastLoadError.recoverable=true;
                spdlog::error("Model '{}' variant '{}' cannot run: {}", model, selectedVariant, fit.limitingFactor);
                return ErrorCode::ModelLoadError;
            }

            // Evict if needed to make room on each assigned GPU
            for(int gpuIdx:fit.gpuIndices)
            {
                int perGpuVram=fit.minVramMb/static_cast<int>(fit.gpuIndices.size());
                evictIfNeededLocked(perGpuVram, gpuIdx);
            }

            // Check if all model files exist (the draft model's too), initiate
            // async download for any missing ones
            std::vector<VariantDownload> allFiles=modelInfo->downloadFiles(*selectedVar);
            std::string primaryFilename=selectedVar->getPrimaryFilename();

            if(!allFiles.empty())
            {
                const bool draftMissing=draft.has_value()&&missingFiles(draft->info, draft->variant);
                bool anyMissing=missingFiles(*modelInfo, *selectedVar)||draftMissing;

                if(anyMissing)
                {
                    // Check storage quota for total missing file size
                    int64_t totalDownloadBytes=modelInfo->expectedDownloadBytes(*selectedVar);
                    if(draftMissing)
                        totalDownloadBytes+=draft->info.expectedDownloadBytes(draft->variant);
                    if(!StorageManager::instance().canDownload(totalDownloadBytes))
                    {
                        // m_mutex is held here, so pass the busy set directly:
                        // the argument-less runCleanup() would call back into
                        // ModelRuntime and re-enter this same mutex.
                        cleanupStorageLocked();
                        if(!StorageManager::instance().canDownload(totalDownloadBytes))
                        {
                            spdlog::error("Insufficient storage to download '{}' variant '{}' ({} MB)",
                                model, selectedVariant, totalDownloadBytes/(1024*1024));
                            return ErrorCode::InsufficientStorage;
                        }
                    }

                    // Another variant of this model is downloading: queue this one behind it.
                    if(m_activeVariantDownloads.count(model))
                    {
                        ErrorCode result=downloadModelLocked(model, selectedVariant);
                        if(result==ErrorCode::ModelDownloading&&request)
                            rememberLoadRequestLocked(model, *request, selectedVariant, true);
                        return result;
                    }

                    spdlog::info("Model '{}' variant '{}' needs download — launching async download",
                        model, selectedVariant);
                    // the entry's options name the draft model the download fetches too
                    if(request)
                        rememberLoadRequestLocked(model, *request, selectedVariant, true);
                    launchDownloadLocked(model, selectedVariant, modelInfo.value(), fitOptions, draft);
                    return ErrorCode::ModelDownloading;
                }
            }

            // All files present — create/update loaded model entry
            LoadedModel &entry=m_models[model];
            entry.modelName=model;
            entry.variant=selectedVariant;
            entry.requestedContextSize=contextSize;
            entry.requestedOptions=optionsOverride;
            entry.activeOptions=modelInfo->runtimeOptions;
            entry.activeOptions.mergeFrom(optionsOverride);
            entry.backingFiles.clear();
            auto rememberFiles=[&](const ModelInfo &info, const ModelVariant &selected)
            {
                for(const VariantDownload &file:info.downloadFiles(selected))
                    entry.backingFiles.push_back(std::filesystem::absolute(
                        m_modelsDir+file.filename).lexically_normal().string());
            };
            rememberFiles(*modelInfo, *selectedVar);
            if(draft)
                rememberFiles(draft->info, draft->variant);
            entry.contextSize=useNativeContext?0:std::min(resolvedContext, fit.maxContextSize);
            entry.estimatedVramUsageMb=fit.estimatedVramUsageMb;
            entry.gpuIndices=fit.gpuIndices;
            entry.lastUsed=std::chrono::steady_clock::now();

            // Distribute estimated VRAM usage across assigned GPUs
            entry.perGpuVramMb.clear();
            if(!fit.gpuIndices.empty())
            {
                int perGpu=fit.estimatedVramUsageMb/static_cast<int>(fit.gpuIndices.size());
                int remainder=fit.estimatedVramUsageMb%static_cast<int>(fit.gpuIndices.size());

                for(size_t i=0; i<fit.gpuIndices.size(); ++i)
                {
                    entry.perGpuVramMb[fit.gpuIndices[i]]=perGpu+(static_cast<int>(i)<remainder?1:0);
                }
            }

            // Actually load llama.cpp model for local providers
            if(modelInfo->provider=="llama")
            {
                // Resolve runtime options: model config defaults + API override
                RuntimeOptions resolvedOptions=entry.activeOptions;

                // No GPU selected means the fit fell back to CPU. Without a
                // device list llama.cpp would otherwise offload n_gpu_layers to
                // every GPU, including ones another model has filled.
                if(fit.gpuIndices.empty()&&!hw.gpus.empty())
                {
                    spdlog::warn("Model '{}' variant '{}' does not fit in available VRAM; loading on CPU only",
                        model, selectedVariant);
                    resolvedOptions.nGpuLayers=0;
                }
                entry.activeOptions=resolvedOptions;

                // Resolve backend priority: model config > architecture rule > server default
                std::vector<std::string> effectiveBackendPriority=resolveBackendPriority(*modelInfo);

                std::string filePath=m_modelsDir+primaryFilename;
                std::string mmprojPath=selectedVar->hasMmproj()?m_modelsDir+selectedVar->mmproj->filename:"";
                // Load without holding m_mutex: this takes minutes for a big
                // model. Loading keeps the entry from being unloaded, evicted
                // or turned into a download placeholder meanwhile.
                entry.state=ModelState::Loading;
                int loadContext=entry.contextSize;
                std::vector<int> loadGpus=entry.gpuIndices;

                lock.unlock();
                ErrorCode loadResult=loadLlamaModel(model, filePath, loadContext, loadGpus,
                    fit.maxContextSize, resolvedOptions, effectiveBackendPriority, mmprojPath,
                    modelInfo->loraAdapters, draft.has_value()?&draft.value():nullptr);
                lock.lock();
                if(loadResult!=ErrorCode::Success)
                {
                    // Another variant still downloading keeps the model's placeholder.
                    auto active=m_activeVariantDownloads.find(model);
                    if(active!=m_activeVariantDownloads.end())
                    {
                        LoadedModel placeholder;
                        placeholder.modelName=model;
                        placeholder.variant=active->second;
                        placeholder.state=ModelState::Downloading;
                        placeholder.lastUsed=std::chrono::steady_clock::now();
                        m_models[model]=placeholder;
                    }
                    else
                    {
                        m_models.erase(model);
                    }
                    return loadResult;
                }

                if(resolvedOptions.reasoningBudget.has_value()&&modelInfo->apiFormat=="harmony")
                    spdlog::info("reasoning_budget is ignored for model '{}': it has no effect with api_format harmony", model);
            }

            entry.state=ModelState::Loaded;

            spdlog::info("Loaded model '{}' variant '{}' (context={}, vram={}MB, gpus={})",
                model, selectedVariant, entry.contextSize, entry.estimatedVramUsageMb,
                entry.gpuIndices.size());
        }
        else if(!selectedVariant.empty())
        {
            spdlog::error("Variant '{}' not found for model '{}'", selectedVariant, model);
            return ErrorCode::ModelNotFound;
        }
    }
    else if(modelInfo->provider=="llama")
    {
        // Local llama models require variants for download/VRAM info
        spdlog::error("Model '{}' is a llama provider model but has no variants defined. "
            "Add a 'variants' array with quantization, download, and VRAM requirements.", model);
        return ErrorCode::InvalidRequest;
    }
    else
    {
        // Cloud model without variants — just track it
        LoadedModel &entry=m_models[model];
        entry.modelName=model;
        entry.state=ModelState::Loaded;
        entry.contextSize=resolvedContext;
        entry.requestedContextSize=contextSize;
        entry.requestedOptions=optionsOverride;
        entry.activeOptions=modelInfo->runtimeOptions;
        entry.activeOptions.mergeFrom(optionsOverride);
        entry.lastUsed=std::chrono::steady_clock::now();
    }

    return ErrorCode::Success;
}

ErrorCode ModelRuntime::downloadModel(
    const std::string &model,
    const std::string &variant)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return downloadModelLocked(model, variant);
}

void ModelRuntime::startQueuedDownloadLocked(const std::string &model)
{
    auto it=m_queuedDownloads.find(model);
    if(it==m_queuedDownloads.end())
        return;

    while(!m_shuttingDown&&!it->second.empty())
    {
        std::string next=it->second.front();
        it->second.pop_front();
        if(downloadModelLocked(model, next)==ErrorCode::ModelDownloading)
            break;
    }
    if(it->second.empty()||m_shuttingDown)
        m_queuedDownloads.erase(it);
}

ErrorCode ModelRuntime::downloadModelLocked(
    const std::string &model,
    const std::string &variant)
{
    // One variant downloads at a time per model; queue a different one.
    auto active=m_activeVariantDownloads.find(model);
    if(active!=m_activeVariantDownloads.end())
    {
        if(!variant.empty()&&variant!=active->second)
        {
            std::deque<std::string> &queue=m_queuedDownloads[model];
            if(std::find(queue.begin(), queue.end(), variant)==queue.end())
            {
                queue.push_back(variant);
                spdlog::info("downloadModel: '{}' variant '{}' queued behind '{}'", model, variant, active->second);
            }
        }
        return ErrorCode::ModelDownloading;
    }

    auto it=m_models.find(model);
    if(it!=m_models.end()&&(it->second.state==ModelState::Loaded||it->second.state==ModelState::Ready)
        &&(variant.empty()||variant==it->second.variant))
    {
        return ErrorCode::Success;
    }

    // Look up model info from ModelManager
    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(model);
    if(!modelInfo.has_value())
    {
        spdlog::error("downloadModel: model '{}' not found in ModelManager", model);
        return ErrorCode::ModelNotFound;
    }

    if(modelInfo->variants.empty())
    {
        // Cloud model — nothing to download
        return ErrorCode::Success;
    }

    // Determine which variant to use
    std::string selectedVariant=variant;
    if(selectedVariant.empty())
    {
        selectedVariant=selectBestVariant(modelInfo.value());
    }

    // Find the selected variant
    const ModelVariant *selectedVar=nullptr;
    for(const ModelVariant &v:modelInfo->variants)
    {
        if(v.quantization==selectedVariant)
        {
            selectedVar=&v;
            break;
        }
    }

    if(!selectedVar)
    {
        spdlog::error("downloadModel: variant '{}' not found for model '{}'", selectedVariant, model);
        return ErrorCode::ModelNotFound;
    }

    // the config's draft model downloads with it
    std::optional<DraftModel> draft;
    if(modelInfo->provider=="llama"&&resolveDraftModel(model, modelInfo->runtimeOptions, draft)!=ErrorCode::Success)
        draft.reset();

    // Check if all files are already present
    const bool draftMissing=draft.has_value()&&missingFiles(draft->info, draft->variant);
    if(!missingFiles(*modelInfo, *selectedVar)&&!draftMissing)
    {
        return ErrorCode::Success;
    }

    // Check storage quota
    int64_t totalDownloadBytes=modelInfo->expectedDownloadBytes(*selectedVar);
    if(draftMissing)
        totalDownloadBytes+=draft->info.expectedDownloadBytes(draft->variant);
    if(!StorageManager::instance().canDownload(totalDownloadBytes))
    {
        // m_mutex is held here — see the note in loadModel().
        cleanupStorageLocked();
        if(!StorageManager::instance().canDownload(totalDownloadBytes))
        {
            spdlog::error("Insufficient storage to download '{}' variant '{}' ({} MB)",
                model, selectedVariant, totalDownloadBytes/(1024*1024));
            return ErrorCode::InsufficientStorage;
        }
    }

    spdlog::info("downloadModel: launching async download for '{}' variant '{}'",
        model, selectedVariant);
    launchDownloadLocked(model, selectedVariant, modelInfo.value(), modelInfo->runtimeOptions, draft);
    return ErrorCode::ModelDownloading;
}

void ModelRuntime::launchDownloadLocked(const std::string &model, const std::string &variant, const ModelInfo &info,
    const RuntimeOptions &options, std::optional<DraftModel> draft)
{
    m_activeVariantDownloads[model]=variant;

    LoadedModel &entry=m_models[model];
    if(entry.state!=ModelState::Loaded&&entry.state!=ModelState::Ready&&entry.state!=ModelState::Loading)
    {
        entry.modelName=model;
        entry.variant=variant;
        entry.state=ModelState::Downloading;
        entry.lastUsed=std::chrono::steady_clock::now();
        // names the draft model the download fetches too
        entry.activeOptions=options;
    }

    m_downloadThreads.emplace_back(&ModelRuntime::runBackgroundDownload, this, model, variant, info, draft);
}

ErrorCode ModelRuntime::resolveDraftModel(const std::string &model, const RuntimeOptions &options,
    std::optional<DraftModel> &draft)
{
    draft.reset();
    if(!speculationUsesDraftModel(options))
        return ErrorCode::Success;

    auto refuse=[&](const std::string &summary)
    {
        m_lastLoadError=LoadErrorDetail{};
        m_lastLoadError.reason=LoadFailureReason::UnsupportedOption;
        m_lastLoadError.summary=summary;
        m_lastLoadError.suggestion="Set runtime_options.speculative.draft_model (and draft_variant) to the config of a "
            "smaller llama model with the same vocabulary, or remove draft from speculative.types.";
        m_lastLoadError.action="change_runtime_options";
        spdlog::error("Model '{}': {}", model, summary);
        return ErrorCode::ModelLoadError;
    };

    if(!options.specDraftModel.has_value()||options.specDraftModel->empty())
        return refuse("speculative.types has draft, but speculative.draft_model names no model");
    const std::string &name=options.specDraftModel.value();
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(name);
    if(!info.has_value())
        return refuse("speculative.draft_model '"+name+"' is not a model config");
    if(info->provider!="llama")
        return refuse("speculative.draft_model '"+name+"' is a "+info->provider+" model, not a local llama model");

    const std::string variant=options.specDraftVariant.value_or(selectBestVariant(info.value()));
    for(const ModelVariant &candidate:info->variants)
    {
        if(candidate.quantization==variant)
        {
            draft=DraftModel{info.value(), candidate};
            return ErrorCode::Success;
        }
    }
    return refuse("speculative.draft_variant '"+variant+"' is not a variant of '"+name+"'");
}

bool ModelRuntime::missingFiles(const ModelInfo &info, const ModelVariant &variant) const
{
    for(const VariantDownload &file:info.downloadFiles(variant))
    {
        if(!std::filesystem::exists(m_modelsDir+file.filename)&&!file.url.empty())
            return true;
    }
    return false;
}

bool ModelRuntime::downloadMissingFiles(const ModelInfo &info, const ModelVariant &variant)
{
    const std::string &model=info.model;
    std::vector<VariantDownload> allFiles=info.downloadFiles(variant);

    // Collect files that need downloading
    std::vector<const VariantDownload *> missing;
    for(const VariantDownload &file:allFiles)
    {
        std::string filePath=m_modelsDir+file.filename;
        if(!std::filesystem::exists(filePath)&&!file.url.empty())
        {
            missing.push_back(&file);
        }
    }

    if(missing.size()>1||allFiles.size()>1)
    {
        spdlog::info("Downloading model '{}' variant '{}' ({} files, {} missing)",
            model, variant.quantization, allFiles.size(), missing.size());
    }
    else
    {
        spdlog::info("Downloading model '{}' variant '{}'", model, variant.quantization);
    }

    // Download each missing file (no mutex held); the progress is the
    // variant's, the projector included
    DownloadSpan span;
    for(const VariantDownload *file:missing)
    {
        span.bytesAfter+=info.expectedBytes(variant, *file);
    }

    for(const VariantDownload *file:missing)
    {
        std::string filePath=m_modelsDir+file->filename;
        span.bytesAfter-=info.expectedBytes(variant, *file);
        span.bytesAfter=std::max<int64_t>(span.bytesAfter, 0);
        bool downloadOk=downloadModelFile(
            file->url,
            filePath,
            file->sha256,
            model,
            variant.quantization,
            span);

        std::error_code sizeEc;
        uintmax_t fileSize=std::filesystem::file_size(filePath, sizeEc);
        if(!sizeEc)
        {
            span.bytesBefore+=static_cast<int64_t>(fileSize);
        }

        if(!downloadOk)
        {
            spdlog::error("Failed to download shard '{}' for model '{}' variant '{}'",
                file->filename, model, variant.quantization);
            return false;
        }
    }
    return true;
}

void ModelRuntime::registerVariantFiles(const ModelInfo &info, const ModelVariant &variant)
{
    const std::string &model=info.model;
    std::vector<VariantDownload> allFiles=info.downloadFiles(variant);
    int64_t totalActualSize=0;
    std::vector<std::string> extraFiles;
    for(size_t i=0; i<allFiles.size(); ++i)
    {
        std::string filePath=m_modelsDir+allFiles[i].filename;
        int64_t actualSize=0;
        std::error_code ec;
        if(std::filesystem::exists(filePath, ec))
        {
            actualSize=static_cast<int64_t>(std::filesystem::file_size(filePath, ec));
        }
        totalActualSize+=actualSize;
        if(i>0)
        {
            extraFiles.push_back(allFiles[i].filename);
        }
    }
    StorageManager::instance().registerDownload(
        model, variant.quantization, variant.getPrimaryFilename(), totalActualSize, extraFiles);
}

void ModelRuntime::runBackgroundDownload(
    const std::string &model,
    const std::string &variant,
    const ModelInfo &info,
    std::optional<DraftModel> draft)
{
    // Wait for a download slot (respects concurrent download limit)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_downloadCv.wait(lock, [this]()
        {
            return m_shuttingDown||m_activeDownloadCount<m_maxConcurrentDownloads;
        });

        if(m_shuttingDown)
        {
            m_activeVariantDownloads.erase(model);
            return;
        }

        ++m_activeDownloadCount;
    }

    // Find the selected variant from the ModelInfo
    const ModelVariant *selectedVar=nullptr;
    for(const ModelVariant &v:info.variants)
    {
        if(v.quantization==variant)
        {
            selectedVar=&v;
            break;
        }
    }

    if(!selectedVar)
    {
        spdlog::error("runBackgroundDownload: variant '{}' not found for model '{}'", variant, model);
        std::lock_guard<std::mutex> lock(m_mutex);
        auto entry=m_models.find(model);
        if(entry!=m_models.end()&&entry->second.state==ModelState::Downloading)
            m_models.erase(entry);
        m_activeVariantDownloads.erase(model);
        --m_activeDownloadCount;
        m_downloadCv.notify_one();
        startQueuedDownloadLocked(model);
        return;
    }

    // the draft model downloads with the model it drafts for
    bool allDownloadsOk=downloadMissingFiles(info, *selectedVar);
    if(allDownloadsOk&&draft.has_value())
        allDownloadsOk=downloadMissingFiles(draft->info, draft->variant);

    // Release the download slot
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        --m_activeDownloadCount;
        m_downloadCv.notify_one();
    }

    // Update model state under lock
    std::lock_guard<std::mutex> lock(m_mutex);
    m_activeVariantDownloads.erase(model);

    if(!allDownloadsOk)
    {
        // Only the download placeholder goes; a model loaded meanwhile stays.
        auto entry=m_models.find(model);
        if(entry!=m_models.end()&&entry->second.state==ModelState::Downloading)
            m_models.erase(entry);
        spdlog::error("Download failed for model '{}' variant '{}'", model, variant);
        startQueuedDownloadLocked(model);
        return;
    }

    // Register all files with StorageManager
    registerVariantFiles(info, *selectedVar);
    if(draft.has_value())
        registerVariantFiles(draft->info, draft->variant);

    // Transition to Unloaded (downloaded, not yet loaded into VRAM)
    auto it=m_models.find(model);
    if(it!=m_models.end()&&it->second.state==ModelState::Downloading)
    {
        it->second.state=ModelState::Unloaded;
        spdlog::info("Download complete for model '{}' variant '{}' — state is now Unloaded", model, variant);
    }

    startQueuedDownloadLocked(model);
}

ErrorCode ModelRuntime::unloadModel(const std::string &model)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it==m_models.end())
    {
        return ErrorCode::ModelNotFound;
    }

    LoadedModel &entry=it->second;

    if(entry.state==ModelState::Loading)
    {
        spdlog::warn("Model '{}' is still loading and can't be unloaded yet", model);
        return ErrorCode::ServerOverloaded;
    }

    if(entry.providerManaged)
    {
        // The model lives in its provider's cache, not here, so there is
        // nothing for ModelRuntime to free.  Reporting success would claim the
        // memory was released when it was not.
        spdlog::warn("Model '{}' is held by the '{}' provider and cannot be unloaded through ModelRuntime",
            model, entry.provider);
        return ErrorCode::NotImplemented;
    }

    if(entry.state==ModelState::Unloaded)
    {
        return ErrorCode::Success;
    }

    if(entry.locked)
    {
        spdlog::warn("Model '{}' is locked; unlock it to unload it", model);
        return ErrorCode::ModelLocked;
    }

    if(modelBusyLocked(entry))
    {
        spdlog::warn("Model '{}' is in use; retry after requests finish", model);
        return ErrorCode::ServerOverloaded;
    }

    if(entry.pinned)
    {
        // Move pinned model to Ready (keep in RAM)
        // Free context but keep model weights
        if(entry.engine)
            entry.engine->stop();
        entry.engine.reset();
        entry.loadId=0;
        entry.state=ModelState::Ready;
        entry.ramUsageMb=entry.estimatedVramUsageMb; // approximate
        entry.vramUsageMb=0;
        spdlog::info("Model '{}' moved to Ready (pinned)", model);

        evictReadyModels();
    }
    else
    {
        freeLlamaModel(entry);
        entry.state=ModelState::Unloaded;
        entry.vramUsageMb=0;
        entry.ramUsageMb=0;
        entry.perGpuVramMb.clear();
        spdlog::info("Model '{}' unloaded", model);
    }

    return ErrorCode::Success;
}

ErrorCode ModelRuntime::removalConflictLocked(const LoadedModel &entry) const
{
    if(entry.locked)
        return ErrorCode::ModelLocked;
    if(entry.state==ModelState::Loading||entry.state==ModelState::Downloading
        ||m_activeVariantDownloads.count(entry.modelName)||m_queuedDownloads.count(entry.modelName)
        ||modelBusyLocked(entry))
        return ErrorCode::ServerOverloaded;
    if(entry.providerManaged)
        return ErrorCode::NotImplemented;
    return ErrorCode::Success;
}

void ModelRuntime::releaseForRemovalLocked(LoadedModel &entry)
{
    freeLlamaModel(entry);
    entry.state=ModelState::Unloaded;
    entry.vramUsageMb=0;
    entry.ramUsageMb=0;
    entry.perGpuVramMb.clear();
    entry.deviceAllocations.clear();
    entry.cpuMappedBufferMb=0;
    entry.graphSplits=0;
    entry.slots.clear();
    entry.scheduling.reset();
}

ErrorCode ModelRuntime::removeModelConfig(const std::string &model, const std::string &overridePath)
{
    // Loading releases m_mutex, but owns m_loadMutex. Refuse rather than wait
    // for an in-progress load to finish and unexpectedly remove its result.
    std::unique_lock<std::mutex> loadLock(m_loadMutex, std::try_to_lock);
    if(!loadLock.owns_lock())
        return ErrorCode::ServerOverloaded;
    std::lock_guard<std::mutex> lock(m_mutex);
    if(m_shuttingDown)
        return ErrorCode::ServerOverloaded;
    ModelManager &manager=ModelManager::instance();
    if(!manager.getModelInfo(model))
        return ErrorCode::ModelNotFound;
    std::vector<LoadedModel *> affected;
    for(auto &[name, entry]:m_models)
    {
        if(name!=model&&!(speculationUsesDraftModel(entry.activeOptions)
            &&entry.activeOptions.specDraftModel.value_or("")==model))
            continue;
        ErrorCode conflict=removalConflictLocked(entry);
        if(conflict!=ErrorCode::Success)
            return conflict;
        affected.push_back(&entry);
    }
    for(LoadedModel *entry:affected)
        releaseForRemovalLocked(*entry);
    if(!manager.removeModelMetadata(model))
        return ErrorCode::InvalidRequest;
    m_loadRequests.erase(model);
    if(!overridePath.empty()&&!manager.saveOverrides(overridePath))
        return ErrorCode::InvalidRequest;
    return ErrorCode::Success;
}

ErrorCode ModelRuntime::deleteModelFiles(const std::string &model, const std::string &variant,
    int64_t &freedBytes)
{
    freedBytes=0;
    std::unique_lock<std::mutex> loadLock(m_loadMutex, std::try_to_lock);
    if(!loadLock.owns_lock())
        return ErrorCode::ServerOverloaded;
    std::lock_guard<std::mutex> lock(m_mutex);
    if(m_shuttingDown)
        return ErrorCode::ServerOverloaded;
    StorageManager &storage=StorageManager::instance();
    std::lock_guard<std::mutex> storageLock(storage.m_mutex);
    auto active=m_activeVariantDownloads.find(model);
    if(active!=m_activeVariantDownloads.end()&&(variant.empty()||active->second==variant))
        return ErrorCode::ServerOverloaded;
    auto queued=m_queuedDownloads.find(model);
    if(queued!=m_queuedDownloads.end()&&(variant.empty()
        ||std::find(queued->second.begin(), queued->second.end(), variant)!=queued->second.end()))
        return ErrorCode::ServerOverloaded;
    std::vector<std::string> candidates;
    bool found=false;
    for(const auto &file:storage.m_entries)
    {
        if(file.modelName!=model||(!variant.empty()&&file.variant!=variant))
            continue;
        found=true;
        if(file.hotReady||file.isProtected)
            return ErrorCode::ModelLocked;
        for(const std::filesystem::path &path:storage.entryFilePaths(file))
        {
            // Files retained by an untargeted inventory entry cannot disappear.
            bool retained=false;
            for(const auto &other:storage.m_entries)
            {
                if(other.modelName==model&&(variant.empty()||other.variant==variant))
                    continue;
                const auto paths=storage.entryFilePaths(other);
                if(std::find(paths.begin(), paths.end(), path)!=paths.end())
                    retained=true;
            }
            if(!retained)
                candidates.push_back(std::filesystem::absolute(path).lexically_normal().string());
        }
    }
    // Even a download not yet present in inventory must refuse deletion.
    auto target=m_models.find(model);
    if(target!=m_models.end()&&(variant.empty()||target->second.variant==variant))
    {
        ErrorCode conflict=removalConflictLocked(target->second);
        if(conflict!=ErrorCode::Success)
            return conflict;
    }
    if(!found)
        return ErrorCode::ModelNotFound;
    std::vector<LoadedModel *> affected;
    for(auto &[name, entry]:m_models)
    {
        bool usesFiles=name==model&&(variant.empty()||entry.variant==variant);
        // Downloads can depend on draft files before they have a loaded-path
        // snapshot. Refuse those transfers before touching their backing files.
        if(entry.state==ModelState::Downloading&&speculationUsesDraftModel(entry.activeOptions)
            &&entry.activeOptions.specDraftModel.value_or("")==model
            &&(variant.empty()||!entry.activeOptions.specDraftVariant
                ||entry.activeOptions.specDraftVariant.value()==variant))
            usesFiles=true;
        for(const std::string &path:entry.backingFiles)
            usesFiles=usesFiles||std::find(candidates.begin(), candidates.end(), path)!=candidates.end();
        if(!usesFiles)
            continue;
        ErrorCode conflict=removalConflictLocked(entry);
        if(conflict!=ErrorCode::Success)
            return conflict;
        affected.push_back(&entry);
    }
    for(LoadedModel *entry:affected)
        releaseForRemovalLocked(*entry);
    std::vector<std::string> existed;
    for(const std::string &path:candidates)
    {
        std::error_code ec;
        if(std::filesystem::exists(path, ec)&&!ec)
            existed.push_back(path);
    }
    bool deleted=storage.deleteModelFileLocked(model, variant, freedBytes);
    for(const std::string &path:existed)
    {
        std::error_code ec;
        if(std::filesystem::exists(path, ec)||ec)
            continue;
        for(auto saved=m_loadRequests.begin(); saved!=m_loadRequests.end();)
        {
            bool invalid=false;
            for(const std::string &file:saved->second.selectedFiles)
                invalid=invalid||std::filesystem::absolute(m_modelsDir+file)
                    .lexically_normal().string()==path;
            if(invalid)
                saved=m_loadRequests.erase(saved);
            else
                ++saved;
        }
    }
    return deleted?ErrorCode::Success:ErrorCode::InvalidRequest;
}

int64_t ModelRuntime::cleanupStorage()
{
    std::unique_lock<std::mutex> loadLock(m_loadMutex, std::try_to_lock);
    if(!loadLock.owns_lock())
        return 0;
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_shuttingDown?0:cleanupStorageLocked();
}

int64_t ModelRuntime::cleanupStorageLocked()
{
    StorageManager &storage=StorageManager::instance();
    std::lock_guard<std::mutex> storageLock(storage.m_mutex);
    RuntimeStateMap states=snapshotRuntimeStateLocked();
    for(const auto &file:storage.m_entries)
    {
        for(const auto &[name, entry]:m_models)
        {
            if(!states[name].busy)
                continue;
            for(const std::filesystem::path &path:storage.entryFilePaths(file))
            {
                const std::string absolute=std::filesystem::absolute(path).lexically_normal().string();
                if(std::find(entry.backingFiles.begin(), entry.backingFiles.end(), absolute)!=entry.backingFiles.end())
                    states[file.modelName].busy=true;
            }
        }
    }
    return storage.runCleanupLocked(states);
}

ErrorCode ModelRuntime::pinModel(const std::string &model)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it==m_models.end())
    {
        return ErrorCode::ModelNotFound;
    }

    it->second.pinned=true;
    spdlog::info("Model '{}' pinned", model);
    return ErrorCode::Success;
}

ErrorCode ModelRuntime::unpinModel(const std::string &model)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it==m_models.end())
    {
        return ErrorCode::ModelNotFound;
    }

    it->second.pinned=false;
    spdlog::info("Model '{}' unpinned", model);
    return ErrorCode::Success;
}

ErrorCode ModelRuntime::lockModel(const std::string &model)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it==m_models.end())
        return ErrorCode::ModelNotFound;
    if(it->second.state!=ModelState::Loaded&&it->second.state!=ModelState::Loading)
        return ErrorCode::ModelNotLoaded;

    it->second.locked=true;
    spdlog::info("Model '{}' locked", model);
    return ErrorCode::Success;
}

ErrorCode ModelRuntime::unlockModel(const std::string &model)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it==m_models.end())
        return ErrorCode::ModelNotFound;

    it->second.locked=false;
    spdlog::info("Model '{}' unlocked", model);
    return ErrorCode::Success;
}

std::vector<std::string> ModelRuntime::getAvailableModels() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return availableModelsLocked();
}

std::vector<std::string> ModelRuntime::availableModelsLocked() const
{
    std::vector<std::string> models;
    for(const auto &pair:m_models)
    {
        if(pair.second.state==ModelState::Loaded)
            models.push_back(pair.first);
    }
    return models;
}

std::vector<std::string> ModelRuntime::lockedModelsLocked(const std::string &except) const
{
    std::vector<std::string> models;
    for(const auto &pair:m_models)
    {
        const ModelState state=pair.second.state;
        if(pair.second.locked&&pair.first!=except
            &&(state==ModelState::Loaded||state==ModelState::Loading||state==ModelState::Ready))
            models.push_back(pair.first);
    }
    return models;
}

bool ModelRuntime::lockBlocksLoad(const ModelFit &fit, bool hasGpus, bool forcedOntoDevices, const RuntimeOptions &options)
{
    if(!fit.canRun||forcedOntoDevices)
        return true;
    const bool asksForGpu=options.nGpuLayers.value_or(-1)!=0;
    return hasGpus&&asksForGpu&&fit.gpuIndices.empty();
}

ErrorCode ModelRuntime::swapModel(
    const std::string &newModel,
    const std::string &variant,
    int contextSize,
    const RuntimeOptions &optionsOverride)
{
    std::lock_guard<std::mutex> loadLock(m_loadMutex);
    std::unique_lock<std::mutex> lock(m_mutex);
    return swapModelLocked(lock, {newModel, variant, contextSize, optionsOverride});
}

ErrorCode ModelRuntime::swapModelLocked(std::unique_lock<std::mutex> &lock, const SwapRequest &request)
{
    const std::string &newModel=request.model;
    if(m_shuttingDown)
        return ErrorCode::ServerOverloaded;
    std::vector<std::string> locks=lockedModelsLocked(newModel);
    if(!locks.empty())
        return ErrorCode::ModelLocked;
    if(anyModelBusyLocked())
    {
        // Latest pending only, under the same mutex that protects acquisition.
        while(!m_pendingSwaps.empty())
            m_pendingSwaps.pop();
        m_pendingSwaps.push(request);
        m_lifetimeCv.notify_all();
        return ErrorCode::ModelDownloading;
    }
    while(!m_pendingSwaps.empty())
        m_pendingSwaps.pop();

    std::chrono::steady_clock::time_point swapStart=std::chrono::steady_clock::now();

    // Identify current loaded model for telemetry
    std::string fromModel;

    // Unload all currently Loaded models. Acquisition remains excluded through
    // the transition and target selection; backend loading marks Loading first.
    {
        for(auto &pair:m_models)
        {
            if(pair.second.state==ModelState::Loaded)
            {
                if(fromModel.empty())
                {
                    fromModel=pair.first;
                }

                if(pair.second.pinned)
                {
                    pair.second.loadId=0;
                    pair.second.state=ModelState::Ready;
                    pair.second.ramUsageMb=pair.second.estimatedVramUsageMb;
                    pair.second.vramUsageMb=0;
                }
                else
                {
                    pair.second.loadId=0;
                    pair.second.state=ModelState::Unloaded;
                    pair.second.vramUsageMb=0;
                    pair.second.ramUsageMb=0;
                    pair.second.perGpuVramMb.clear();
                }
            }
        }
    }

    ErrorCode result=loadModelRequestLocked(lock, newModel, request.variant, request.contextSize,
        request.optionsOverride, {}, false);

    // Record swap telemetry
    std::chrono::steady_clock::time_point swapEnd=std::chrono::steady_clock::now();
    double swapTimeMs=std::chrono::duration<double, std::milli>(swapEnd-swapStart).count();
    // Collector snapshots take collector -> runtime. Do not invert that order.
    lock.unlock();
    TelemetryCollector::instance().recordModelSwap(fromModel, newModel, swapTimeMs);
    lock.lock();

    return result;
}

// Caller holds the runtime mutex, as for other runtime-to-model-manager lookups.
// Copy engine observations before dropping the handle; serialization takes no locks.
static void snapshotExecutionState(LoadedModel &state)
{
    state.scheduling.reset();
    state.slots.clear();
    if(state.engine)
    {
        state.slots=state.engine->slotStatus();
        const std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(state.modelName);
        if(!state.providerManaged&&info&&info->provider=="llama"&&info->mode=="chat")
            state.scheduling=state.engine->schedulingSnapshot();
    }
    state.engine.reset();
}

std::vector<LoadedModel> ModelRuntime::getModelStates() const
{
    std::lock_guard<std::mutex> lock(m_mutex);

    std::vector<LoadedModel> result;
    result.reserve(m_models.size());
    for(const auto &pair:m_models)
    {
        result.push_back(pair.second);
        snapshotExecutionState(result.back());
    }
    return result;
}

std::optional<LoadedModel> ModelRuntime::getModelState(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it!=m_models.end())
    {
        LoadedModel state=it->second;
        snapshotExecutionState(state);
        return state;
    }
    return std::nullopt;
}

RuntimeStateMap ModelRuntime::snapshotRuntimeStateLocked() const
{
    // NOTE: caller must hold m_mutex — deliberately does NOT lock.

    RuntimeStateMap states;

    for(const auto &pair:m_models)
    {
        const LoadedModel &m=pair.second;

        RuntimeModelState rs;
        rs.variant=m.variant;

        switch(m.state)
        {
            case ModelState::Loaded:      rs.state="Loaded"; break;
            case ModelState::Ready:       rs.state="Ready"; break;
            case ModelState::Downloading: rs.state="Downloading"; break;
            case ModelState::Unloading:   rs.state="Unloading"; break;
            case ModelState::Loading:     rs.state="Loading"; break;
            default:                      rs.state="Unloaded"; break;
        }

        rs.busy=(m.state==ModelState::Loaded||m.state==ModelState::Ready||m.state==ModelState::Loading
            ||m.state==ModelState::Downloading);

        states[pair.first]=rs;
    }

    // a draft model is in use while the model it drafts for is
    for(const auto &pair:m_models)
    {
        if(states[pair.first].busy&&speculationUsesDraftModel(pair.second.activeOptions))
            states[pair.second.activeOptions.specDraftModel.value_or("")].busy=true;
    }

    return states;
}

bool ModelRuntime::isDraftModelInUse(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for(const auto &[name, entry]:m_models)
    {
        if(entry.state!=ModelState::Loaded&&entry.state!=ModelState::Ready&&entry.state!=ModelState::Downloading)
            continue;
        if(speculationUsesDraftModel(entry.activeOptions)&&entry.activeOptions.specDraftModel.value_or("")==model)
            return true;
    }
    return false;
}

RuntimeOptions ModelRuntime::getActiveOptions(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it==m_models.end())
        return RuntimeOptions();
    return it->second.activeOptions;
}

std::vector<ModelFit> ModelRuntime::getLocalModelCapabilities() const
{
    SystemInfo hw=HardwareDetector::instance().getSystemInfo();
    std::vector<ModelInfo> allModels=ModelManager::instance().getModelsByRanking();
    return ModelFitCalculator::calculateFittableModels(allModels, hw);
}

std::vector<DownloadProgressSnapshot> ModelRuntime::getActiveDownloadSnapshots()
{
    return m_downloader.getActiveSnapshots();
}

std::optional<DownloadProgressSnapshot> ModelRuntime::getDownloadSnapshot(const std::string &modelName)
{
    return m_downloader.getProgressSnapshot(modelName);
}

bool ModelRuntime::getDownloadFailure(const std::string &modelName, std::string &error)
{
    std::shared_ptr<ActiveDownload> state=m_downloader.getDownloadState(modelName);
    if(!state||state->status!=DownloadStatus::Failed)
    {
        return false;
    }

    error=state->error;
    return true;
}

void ModelRuntime::setReadyRamBudget(int mb)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_readyRamBudgetMb=mb;
}

int ModelRuntime::getReadyRamBudget() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_readyRamBudgetMb;
}

void ModelRuntime::setSessionCacheRamCap(size_t bytes)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const bool changed=m_sessionCache->snapshot().capBytes!=bytes;
    m_sessionCache->setCap(bytes);
    if(changed)
        for(const auto &entry:m_models)
            if(entry.second.engine)
                entry.second.engine->invalidateSchedulingHistory();
}

SessionCache::Snapshot ModelRuntime::getSessionCacheSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_sessionCache->snapshot();
}

void ModelRuntime::setDefaultBackendPriority(const std::vector<std::string> &priority)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_defaultBackendPriority=priority;

    if(!priority.empty())
    {
        std::string joined;
        for(const std::string &p:priority)
        {
            if(!joined.empty()) joined+=", ";
            joined+=p;
        }
        spdlog::info("Default backend priority set to [{}]", joined);
    }
    else
    {
        spdlog::info("Default backend priority cleared (all backends)");
    }
}

std::vector<std::string> ModelRuntime::getDefaultBackendPriority() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_defaultBackendPriority;
}

std::vector<std::string> ModelRuntime::resolveBackendPriority(const ModelInfo &model) const
{
    // Layered resolution:
    //   1. Model config backend_priority (highest priority)
    //   2. GPU architecture rule from config repo (matched by GPU name)
    //   3. Server default_backend_priority (lowest priority)
    //
    // disabled_backends are collected from all layers (union) and removed
    // from the final priority list.

    std::vector<std::string> priority;
    std::vector<std::string> disabled;

    // Collect disabled backends from model config
    for(const std::string &d:model.disabledBackends)
    {
        std::string lower=d;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
        disabled.push_back(lower);
    }

    // Look up architecture rule based on detected GPU names
    std::optional<GpuBackendRule> archRule;
    std::vector<GpuInfo> gpus=HardwareDetector::instance().getGpus();

    for(const GpuInfo &gpu:gpus)
    {
        archRule=ModelManager::instance().findGpuBackendRule(gpu.name);
        if(archRule)
        {
            spdlog::debug("GPU '{}' matched architecture rule '{}'", gpu.name, archRule->name);
            break;
        }
    }

    // Collect disabled backends from architecture rule
    if(archRule)
    {
        for(const std::string &d:archRule->disabledBackends)
        {
            std::string lower=d;
            std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
            if(std::find(disabled.begin(), disabled.end(), lower)==disabled.end())
                disabled.push_back(lower);
        }
    }

    // Determine priority: model config > architecture rule > server default
    if(!model.backendPriority.empty())
    {
        priority=model.backendPriority;
    }
    else if(archRule&&!archRule->backendPriority.empty())
    {
        priority=archRule->backendPriority;
    }
    else
    {
        priority=m_defaultBackendPriority;
    }

    // Remove disabled backends from the priority list
    if(!disabled.empty()&&!priority.empty())
    {
        std::vector<std::string> filtered;

        for(const std::string &p:priority)
        {
            std::string lower=p;
            std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);

            // Also check rocm/hip aliasing
            bool isDisabled=false;
            for(const std::string &d:disabled)
            {
                if(lower==d) { isDisabled=true; break; }
                if((lower=="rocm"||lower=="hip")&&(d=="rocm"||d=="hip")) { isDisabled=true; break; }
            }

            if(!isDisabled)
                filtered.push_back(p);
        }

        priority=filtered;
    }

    if(!priority.empty()||!disabled.empty())
    {
        spdlog::info("Backend resolution for '{}': priority=[{}], disabled=[{}], source={}",
            model.model,
            [&]()
            {
                std::string s;
                for(const std::string &p:priority) { if(!s.empty()) s+=", "; s+=p; }
                return s.empty()?"(all)":s;
            }(),
            [&]()
            {
                std::string s;
                for(const std::string &d:disabled) { if(!s.empty()) s+=", "; s+=d; }
                return s.empty()?"(none)":s;
            }(),
            !model.backendPriority.empty()?"model config":
                (archRule?"architecture rule '"+archRule->name+"'":"server default"));
    }

    return priority;
}

void ModelRuntime::evictIfNeeded(int requiredVramMb, int gpuIndex)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    evictIfNeededLocked(requiredVramMb, gpuIndex);
}

void ModelRuntime::evictIfNeededLocked(int requiredVramMb, int gpuIndex)
{
    if(gpuIndex>=0)
    {
        // Per-GPU eviction: only consider models on this specific GPU
        int committedOnGpu=getCommittedVramMb(gpuIndex);
        int estimatedFree=getEstimatedFreeVramMb(gpuIndex);

        if(estimatedFree>=requiredVramMb)
        {
            return; // enough VRAM on this GPU
        }

        int needToFree=requiredVramMb-estimatedFree;

        struct EvictCandidate {
            std::string model;
            int vramOnGpu;
            std::chrono::steady_clock::time_point lastUsed;
        };

        std::vector<EvictCandidate> candidates;
        for(const auto &pair:m_models)
        {
            if(pair.second.state==ModelState::Loaded&&
                !pair.second.pinned&&!pair.second.locked&&
                !modelBusyLocked(pair.second))
            {
                auto gpuIt=pair.second.perGpuVramMb.find(gpuIndex);
                if(gpuIt!=pair.second.perGpuVramMb.end()&&gpuIt->second>0)
                {
                    candidates.push_back({pair.first, gpuIt->second, pair.second.lastUsed});
                }
            }
        }

        std::sort(candidates.begin(), candidates.end(),
            [](const EvictCandidate &a, const EvictCandidate &b)
            {
                return a.lastUsed<b.lastUsed;
            });

        int freed=0;
        for(const EvictCandidate &candidate:candidates)
        {
            if(freed>=needToFree)
            {
                break;
            }

            auto it=m_models.find(candidate.model);
            if(it!=m_models.end())
            {
                freeLlamaModel(it->second);
                it->second.state=ModelState::Unloaded;
                it->second.vramUsageMb=0;
                it->second.ramUsageMb=0;
                it->second.perGpuVramMb.clear();
                freed+=candidate.vramOnGpu;
                spdlog::info("Evicted model '{}' to free {}MB VRAM on GPU {}", candidate.model, candidate.vramOnGpu, gpuIndex);
            }
        }
        return;
    }

    // Global eviction (legacy path): sum across all GPUs
    int currentVramUsage=0;
    for(const auto &pair:m_models)
    {
        if(pair.second.state==ModelState::Loaded)
        {
            currentVramUsage+=pair.second.estimatedVramUsageMb;
        }
    }

    int totalFreeVram=HardwareDetector::instance().getTotalFreeVramMb();
    int available=totalFreeVram-currentVramUsage;

    if(available>=requiredVramMb)
    {
        return; // enough VRAM already
    }

    int needToFree=requiredVramMb-available;

    // Collect eviction candidates: loaded, non-pinned, not currently in inference
    struct EvictCandidate {
        std::string model;
        int vramMb;
        std::chrono::steady_clock::time_point lastUsed;
    };

    std::vector<EvictCandidate> candidates;
    for(const auto &pair:m_models)
    {
        if(pair.second.state==ModelState::Loaded&&
            !pair.second.pinned&&!pair.second.locked&&
            !modelBusyLocked(pair.second))
        {
            candidates.push_back({pair.first, pair.second.estimatedVramUsageMb, pair.second.lastUsed});
        }
    }

    // Sort by LRU (oldest first)
    std::sort(candidates.begin(), candidates.end(),
        [](const EvictCandidate &a, const EvictCandidate &b)
        {
            return a.lastUsed<b.lastUsed;
        });

    int freed=0;
    for(const EvictCandidate &candidate:candidates)
    {
        if(freed>=needToFree)
        {
            break;
        }

        auto it=m_models.find(candidate.model);
        if(it!=m_models.end())
        {
            freeLlamaModel(it->second);
            it->second.state=ModelState::Unloaded;
            it->second.vramUsageMb=0;
            it->second.ramUsageMb=0;
            it->second.perGpuVramMb.clear();
            freed+=candidate.vramMb;
            spdlog::info("Evicted model '{}' to free {}MB VRAM", candidate.model, candidate.vramMb);
        }
    }
}

void ModelRuntime::beginInference(const std::string &model)
{
    executionStarted(model);

    std::lock_guard<std::mutex> lock(m_mutex);
    auto it=m_models.find(model);
    if(it!=m_models.end())
    {
        it->second.lastUsed=std::chrono::steady_clock::now();
    }
}

void ModelRuntime::endInference(const std::string &model)
{
    // Record usage for storage tracking
    if(!model.empty())
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it=m_models.find(model);
        if(it!=m_models.end())
        {
            StorageManager::instance().recordUsage(model, it->second.variant);
        }
    }

    executionFinished(model);
    // A callback may run on an engine thread. Never stop/join an engine here.
    std::lock_guard<std::mutex> lock(m_mutex);
    m_lifetimeCv.notify_all();
}

void ModelRuntime::executionStarted(const std::string &model)
{
    std::lock_guard<std::mutex> lock(m_activeInferenceMutex);
    ++m_activeInference[model];
}

void ModelRuntime::executionFinished(const std::string &model)
{
    std::lock_guard<std::mutex> lock(m_activeInferenceMutex);
    auto it=m_activeInference.find(model);
    if(it!=m_activeInference.end()&&--it->second<=0)
        m_activeInference.erase(it);
}

bool ModelRuntime::isInferenceActive() const
{
    std::lock_guard<std::mutex> lock(m_activeInferenceMutex);
    return !m_activeInference.empty();
}

bool ModelRuntime::isInferenceActive(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_activeInferenceMutex);
    return m_activeInference.count(model)>0;
}

int ModelRuntime::getActiveInferenceCount() const
{
    std::lock_guard<std::mutex> lock(m_activeInferenceMutex);
    int count=0;
    for(const auto &pair:m_activeInference)
        count+=pair.second;
    return count;
}

int ModelRuntime::getCommittedVramMb(int gpuIndex) const
{
    int committed=0;
    for(const auto &pair:m_models)
    {
        if(pair.second.state!=ModelState::Loaded)
        {
            continue;
        }

        auto gpuIt=pair.second.perGpuVramMb.find(gpuIndex);
        if(gpuIt!=pair.second.perGpuVramMb.end())
        {
            committed+=gpuIt->second;
        }
    }
    return committed;
}

int ModelRuntime::getEstimatedFreeVramMb(int gpuIndex) const
{
    SystemInfo hw=HardwareDetector::instance().getSystemInfo();

    if(gpuIndex<0||gpuIndex>=static_cast<int>(hw.gpus.size()))
    {
        return 0;
    }

    const GpuInfo &gpu=hw.gpus[gpuIndex];
    int totalVram=gpu.unifiedMemory&&gpu.gpuAccessibleRamMb>0
        ?gpu.gpuAccessibleRamMb:gpu.vramTotalMb;
    int committed=getCommittedVramMb(gpuIndex);

    return std::max(0, totalVram-committed);
}

SystemInfo ModelRuntime::hardwareWithReclaimableVramLocked() const
{
    SystemInfo hw=HardwareDetector::instance().getSystemInfo();
    addReclaimableVramLocked(hw);
    return hw;
}

void ModelRuntime::addReclaimableVramLocked(SystemInfo &hw) const
{
    for(const auto &pair:m_models)
    {
        const LoadedModel &entry=pair.second;
        if(entry.state!=ModelState::Loaded||entry.pinned||entry.locked||modelBusyLocked(entry))
            continue;

        for(const auto &[gpuIndex, vramMb]:entry.perGpuVramMb)
        {
            if(gpuIndex<0||gpuIndex>=static_cast<int>(hw.gpus.size()))
                continue;

            GpuInfo &gpu=hw.gpus[gpuIndex];
            gpu.vramFreeMb=std::min(gpu.vramTotalMb, gpu.vramFreeMb+vramMb);
            if(gpu.unifiedMemory&&gpu.gpuAccessibleRamFreeMb>0)
                gpu.gpuAccessibleRamFreeMb=std::min(gpu.gpuAccessibleRamMb, gpu.gpuAccessibleRamFreeMb+vramMb);
        }
    }
}

std::string ModelRuntime::selectBestVariant(const ModelInfo &model) const
{
    if(model.variants.empty())
    {
        return "";
    }

    SystemInfo hw=HardwareDetector::instance().getSystemInfo();

    // Prefer the highest-quality variant that fits
    // Variants are typically ordered by quality (lower quant = smaller file = lower quality)
    // So iterate in reverse to find the best that fits
    std::string bestVariant;
    int bestVram=0;

    for(const ModelVariant &v:model.variants)
    {
        ModelFit fit=ModelFitCalculator::calculateModelFit(model, v, hw);
        if(fit.canRun&&v.recommendedVramMb>bestVram)
        {
            bestVariant=v.quantization;
            bestVram=v.recommendedVramMb;
        }
    }

    // If no variant fits at recommended, try minimum
    if(bestVariant.empty())
    {
        for(const ModelVariant &v:model.variants)
        {
            ModelFit fit=ModelFitCalculator::calculateModelFit(model, v, hw);
            if(fit.canRun)
            {
                bestVariant=v.quantization;
                break;
            }
        }
    }

    // Fallback to first variant
    if(bestVariant.empty())
    {
        bestVariant=model.variants[0].quantization;
    }

    return bestVariant;
}

void ModelRuntime::swapWorkerLoop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    while(true)
    {
        m_lifetimeCv.wait(lock, [this]()
        {
            return m_stopSwapWorker||(!m_shuttingDown&&!m_pendingSwaps.empty()&&!anyModelBusyLocked());
        });
        if(m_stopSwapWorker)
            return;
        m_swapDraining=true;
        lock.unlock();
        drainPendingSwaps();
        lock.lock();
        m_swapDraining=false;
        m_lifetimeCv.notify_all();
    }
}

void ModelRuntime::drainPendingSwaps()
{
    std::lock_guard<std::mutex> loadLock(m_loadMutex);
    std::unique_lock<std::mutex> lock(m_mutex);
    if(m_shuttingDown||m_pendingSwaps.empty()||anyModelBusyLocked())
        return;
    SwapRequest latest=m_pendingSwaps.back();
    while(!m_pendingSwaps.empty())
        m_pendingSwaps.pop();
    swapModelLocked(lock, latest);
}

int ModelRuntime::calculateReadyRamUsage() const
{
    int total=0;
    for(const auto &pair:m_models)
    {
        if(pair.second.state==ModelState::Ready)
        {
            total+=pair.second.ramUsageMb;
        }
    }
    return total;
}

void ModelRuntime::evictReadyModels()
{
    int currentUsage=calculateReadyRamUsage();
    if(currentUsage<=m_readyRamBudgetMb)
    {
        return;
    }

    // Collect non-pinned Ready models, sort by LRU
    struct ReadyCandidate {
        std::string model;
        int ramMb;
        std::chrono::steady_clock::time_point lastUsed;
    };

    std::vector<ReadyCandidate> candidates;
    for(const auto &pair:m_models)
    {
        if(pair.second.state==ModelState::Ready&&!pair.second.pinned&&!modelBusyLocked(pair.second))
        {
            candidates.push_back({pair.first, pair.second.ramUsageMb, pair.second.lastUsed});
        }
    }

    std::sort(candidates.begin(), candidates.end(),
        [](const ReadyCandidate &a, const ReadyCandidate &b)
        {
            return a.lastUsed<b.lastUsed;
        });

    for(const ReadyCandidate &candidate:candidates)
    {
        if(currentUsage<=m_readyRamBudgetMb)
        {
            break;
        }

        auto it=m_models.find(candidate.model);
        if(it!=m_models.end())
        {
            freeLlamaModel(it->second);
            it->second.state=ModelState::Unloaded;
            it->second.ramUsageMb=0;
            currentUsage-=candidate.ramMb;
            spdlog::info("Evicted Ready model '{}' to free {}MB RAM", candidate.model, candidate.ramMb);
        }
    }
}

void ModelRuntime::initLlamaBackend()
{
    if(!m_llamaInitialized)
    {
        llama_backend_init();
        m_llamaInitialized=true;
        spdlog::info("llama.cpp backend initialized");
    }
}

bool ModelRuntime::reinitLlamaBackend()
{
    // loadLlamaModel releases m_mutex while loading. Recovery must exclude
    // resident readers before it stops other engines and frees their models.
    std::lock_guard<std::mutex> lock(m_mutex);
    if(anyModelBusyLocked())
    {
        spdlog::warn("Cannot reset llama.cpp backend while requests own model resources");
        return false;
    }
    spdlog::warn("Reinitializing llama.cpp backend (Vulkan device recovery)");

    // every engine ends its jobs first; the loaded models' buffers were on
    // the lost device, so they are freed and reload on their next request
    for(std::pair<const std::string, LoadedModel> &pair:m_models)
    {
        LoadedModel &entry=pair.second;
        if(!entry.engine&&!entry.llamaModel)
            continue;
        spdlog::warn("Unloading model '{}' for the backend reinitialization", pair.first);
        freeLlamaModel(entry);
        entry.state=ModelState::Unloaded;
        entry.vramUsageMb=0;
        entry.ramUsageMb=0;
    }
    std::lock_guard<std::timed_mutex> gpu(m_inferenceMutex);

    if(m_llamaInitialized)
    {
        llama_backend_free();
        m_llamaInitialized=false;
    }

    // Brief pause to let the GPU driver settle after a device-lost event
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    llama_backend_init();
    m_llamaInitialized=true;

    spdlog::info("llama.cpp backend reinitialized successfully");
    return true;
}

ErrorCode ModelRuntime::loadLlamaModel(
    const std::string &model,
    const std::string &filePath,
    int contextSize,
    const std::vector<int> &gpuIndices,
    int maxHardwareContext,
    const RuntimeOptions &options,
    const std::vector<std::string> &backendPriority,
    const std::string &mmprojPath,
    const std::vector<LoraAdapterConfig> &loraAdapters,
    const DraftModel *draft)
{
    // Apply Vulkan environment variable overrides before backend init.
    // These are read by ggml-vulkan.cpp via getenv() during device initialization.
    if(options.vulkanNoHostVisibleVram.has_value())
    {
        if(options.vulkanNoHostVisibleVram.value())
        {
            setenv("GGML_VK_DISABLE_HOST_VISIBLE_VIDMEM", "1", 1);
            spdlog::info("Set GGML_VK_DISABLE_HOST_VISIBLE_VIDMEM=1 for model '{}'", model);
        }
        else
        {
            unsetenv("GGML_VK_DISABLE_HOST_VISIBLE_VIDMEM");
        }
    }

    initLlamaBackend();

    // Log available backend devices matching backendPriority for diagnostics.
    // NOTE: We intentionally do NOT set mparams.devices — llama.cpp's default
    // device selection (devices=NULL) produces much better tensor placement on
    // UMA/iGPU systems. When an explicit device list is provided that includes
    // both GPU and CPU, llama.cpp treats them as co-equal allocation targets and
    // splits model tensors and KV cache across both, which dramatically hurts
    // performance on unified-memory architectures. Leaving devices=NULL lets
    // llama.cpp's internal logic keep everything on the GPU device.
    if(!backendPriority.empty())
    {
        size_t devCount=ggml_backend_dev_count();
        std::vector<std::string> matchedDevices;

        for(const std::string &preferred:backendPriority)
        {
            std::string prefLower=preferred;
            std::transform(prefLower.begin(), prefLower.end(), prefLower.begin(), ::tolower);

            for(size_t i=0; i<devCount; ++i)
            {
                ggml_backend_dev_t dev=ggml_backend_dev_get(i);
                enum ggml_backend_dev_type devType=ggml_backend_dev_type(dev);

                if(devType==GGML_BACKEND_DEVICE_TYPE_CPU)
                    continue;

                ggml_backend_reg_t reg=ggml_backend_dev_backend_reg(dev);
                if(!reg)
                    continue;

                std::string regName=ggml_backend_reg_name(reg);
                std::string regLower=regName;
                std::transform(regLower.begin(), regLower.end(), regLower.begin(), ::tolower);

                bool match=(regLower==prefLower);
                if(!match&&(prefLower=="rocm"||prefLower=="hip"))
                    match=(regLower=="rocm"||regLower=="hip");
                if(!match&&prefLower=="cuda")
                    match=(regLower=="cuda");

                if(match)
                {
                    std::string desc=std::string(ggml_backend_dev_name(dev))
                        +" ("+ggml_backend_dev_description(dev)+") ["+regName+"]";
                    matchedDevices.push_back(desc);
                }
            }
        }

        if(!matchedDevices.empty())
        {
            spdlog::info("Backend priority for '{}': [{}] — {} GPU device(s) available",
                model,
                [&]()
                {
                    std::string s;
                    for(const std::string &p:backendPriority)
                    {
                        if(!s.empty()) s+=", ";
                        s+=p;
                    }
                    return s;
                }(),
                matchedDevices.size());

            for(size_t i=0; i<matchedDevices.size(); ++i)
            {
                spdlog::info("  device[{}]: {}", i, matchedDevices[i]);
            }
        }
        else
        {
            spdlog::warn("Backend priority for '{}': no GPU devices matched [{}]",
                model,
                [&]()
                {
                    std::string s;
                    for(const std::string &p:backendPriority)
                    {
                        if(!s.empty()) s+=", ";
                        s+=p;
                    }
                    return s;
                }());
        }
    }

    int maxAttempts=2; // 1 normal + 1 retry after backend reinit

    for(int attempt=0; attempt<maxAttempts; ++attempt)
    {
        if(attempt>0)
        {
            spdlog::warn("Retrying model load for '{}' (attempt {}/{})", model, attempt+1, maxAttempts);
        }

        // Start capturing llama.cpp log output for diagnostics
        beginLlamaLogCapture();

        LlamaModelStorage modelStorage;
        llama_model_params mparams=buildModelParams(options, modelStorage, filePath);
        if(!modelStorage.error.empty())
        {
            endLlamaLogCapture();
            m_lastLoadError=LoadErrorDetail{};
            m_lastLoadError.reason=modelStorage.invalidMetadata?LoadFailureReason::FileCorrupt:LoadFailureReason::UnsupportedOption;
            m_lastLoadError.summary=modelStorage.error;
            m_lastLoadError.suggestion=modelStorage.invalidMetadata
                ?"Check that the GGUF metadata is valid and the model downloaded fully."
                :"Fix override_tensor: <tensor name pattern>=<buffer type>, with a buffer type this host has.";
            m_lastLoadError.action=modelStorage.invalidMetadata?"redownload":"change_runtime_options";
            m_lastLoadError.recoverable=modelStorage.invalidMetadata;
            spdlog::error("Not loading model '{}': {}", model, m_lastLoadError.summary);
            return ErrorCode::ModelLoadError;
        }

        // On UMA/iGPU systems (e.g. AMD APUs), mmap causes model tensors to be
        // imported as host-visible "CPU_Mapped" buffers via VK_EXT_external_memory_host
        // instead of being allocated as device-local memory. This bypasses the Vulkan
        // backend's normal allocation path and results in dramatically slower GPU access.
        // Auto-disable mmap when any active GPU is a unified-memory device, unless
        // the user explicitly set load_mode (or its no_mmap alias).
        if(!options.resolvedLoadMode().has_value())
        {
            std::vector<GpuInfo> gpus=HardwareDetector::instance().getGpus();

            for(const GpuInfo &gpu:gpus)
            {
                if(gpu.unifiedMemory)
                {
                    spdlog::info("UMA device detected ({}), disabling mmap for model '{}' "
                        "to ensure device-local memory allocation",
                        gpu.name, model);
                    mparams.load_mode=LLAMA_LOAD_MODE_NONE;
                    break;
                }
            }
        }

        // NOTE: mparams.devices is intentionally left as NULL (default) on
        // single-GPU / UMA systems. See comment above about why explicit device
        // lists hurt UMA performance. On multi-GPU discrete systems, we target
        // specific GPU(s) via mparams.devices — but NEVER include the CPU device,
        // which would cause llama.cpp to split tensors across GPU and CPU equally.
        std::vector<ggml_backend_dev_t> targetDevices;
        std::string primaryDeviceName; // ggml device of the first target GPU, for the projector
        std::vector<int> unresolvedGpus;

        SystemInfo hw=HardwareDetector::instance().getSystemInfo();
        bool isMultiGpuDiscrete=hw.gpus.size()>1;
        bool hasUmaGpu=false;
        for(const GpuInfo &gpu:hw.gpus)
        {
            if(gpu.unifiedMemory)
            {
                hasUmaGpu=true;
                break;
            }
        }

        if(isMultiGpuDiscrete&&!hasUmaGpu&&!gpuIndices.empty())
        {
            // Build mapping from hardware detector GPU index to ggml backend device.
            // Match by comparing device descriptions since index spaces differ:
            // HW detector may skip duplicates (e.g. RTX 3060 via Vulkan when CUDA is primary)
            // while ggml enumerates all backend devices.

            size_t devCount=ggml_backend_dev_count();
            struct GgmlGpuDev
            {
                ggml_backend_dev_t dev;
                std::string name;
                std::string description;
            };
            std::vector<GgmlGpuDev> ggmlGpus;

            for(size_t i=0; i<devCount; ++i)
            {
                ggml_backend_dev_t dev=ggml_backend_dev_get(i);
                enum ggml_backend_dev_type devType=ggml_backend_dev_type(dev);

                if(devType==GGML_BACKEND_DEVICE_TYPE_CPU)
                    continue;

                GgmlGpuDev entry;
                entry.dev=dev;
                entry.name=ggml_backend_dev_name(dev);

                entry.description=ggml_backend_dev_description(dev);

                ggmlGpus.push_back(entry);
                spdlog::debug("ggml GPU device: name='{}' desc='{}'", entry.name, entry.description);
            }

            // For each requested HW GPU index, find the matching ggml device
            // by matching the HW GPU name against ggml device description or name
            for(int idx:gpuIndices)
            {
                // Find the HW GPU info for this index
                const GpuInfo *hwGpu=nullptr;
                for(const GpuInfo &gpu:hw.gpus)
                {
                    if(gpu.index==idx)
                    {
                        hwGpu=&gpu;
                        break;
                    }
                }

                if(!hwGpu)
                {
                    spdlog::warn("GPU index {} not found in hardware info for model '{}'", idx, model);
                    unresolvedGpus.push_back(idx);
                    continue;
                }

                // Match against ggml devices by checking if the HW name appears
                // in the ggml device description, preferring same-backend matches
                ggml_backend_dev_t bestMatch=nullptr;
                std::string bestMatchName;

                // Determine expected ggml name prefix for this backend
                std::string expectedPrefix;
                if(hwGpu->backend==GpuBackend::CUDA) expectedPrefix="CUDA";
                else if(hwGpu->backend==GpuBackend::Vulkan) expectedPrefix="Vulkan";

                // Try matching with backend prefix first, then without (fallback).
                // The HW detector may report a GPU as CUDA while ggml only has
                // Vulkan backends available (or vice versa).
                std::vector<std::string> prefixesToTry={expectedPrefix, ""};

                for(const std::string &prefix:prefixesToTry)
                {
                    if(bestMatch) break;

                    for(const GgmlGpuDev &ggmlDev:ggmlGpus)
                    {
                        // Check backend match first
                        if(!prefix.empty()&&ggmlDev.name.find(prefix)==std::string::npos)
                            continue;

                    // Check if HW GPU name appears in ggml description
                    // HW name: "AMD Instinct MI50/MI60 (RADV VEGA20)"
                    // ggml desc: "AMD RADV VEGA20" or similar
                    // Try matching key substrings
                    bool matches=false;

                    // Extract key identifiers from both names for matching
                    if(ggmlDev.description.find(hwGpu->name)!=std::string::npos)
                    {
                        matches=true;
                    }
                    else
                    {
                        // Try partial matching — extract words from HW name and check ggml desc
                        // Look for distinctive substrings like "VEGA20", "MI50", "RTX 3060", etc.
                        std::vector<std::string> keywords;
                        std::string hwName=hwGpu->name;

                        // Extract alphanumeric tokens from HW GPU name
                        std::string token;
                        for(char c:hwName)
                        {
                            if(std::isalnum(c)||(c=='-'))
                            {
                                token+=c;
                            }
                            else if(!token.empty())
                            {
                                if(token.size()>=3) keywords.push_back(token);
                                token.clear();
                            }
                        }
                        if(token.size()>=3) keywords.push_back(token);

                        // Check if distinctive keywords from HW name appear in ggml description
                        int matchCount=0;
                        for(const std::string &kw:keywords)
                        {
                            if(ggmlDev.description.find(kw)!=std::string::npos)
                            {
                                ++matchCount;
                            }
                        }

                        // Require at least 2 keyword matches or 1 match for short names
                        if(matchCount>=2||(matchCount>=1&&keywords.size()<=2))
                        {
                            matches=true;
                        }
                    }

                    if(matches)
                    {
                        bestMatch=ggmlDev.dev;
                        bestMatchName=ggmlDev.name;
                        break;
                    }
                    }
                }

                if(bestMatch)
                {
                    targetDevices.push_back(bestMatch);
                    if(primaryDeviceName.empty())
                        primaryDeviceName=bestMatchName;
                    bool backendFallback=!expectedPrefix.empty()&&bestMatchName.find(expectedPrefix)==std::string::npos;
                    if(backendFallback)
                    {
                        spdlog::info("Targeting GPU hw[{}] '{}': ggml device '{}' for model '{}' (backend fallback: {} not available)",
                            idx, hwGpu->name, bestMatchName, model, expectedPrefix);
                    }
                    else
                    {
                        spdlog::info("Targeting GPU hw[{}] '{}': ggml device '{}' for model '{}'",
                            idx, hwGpu->name, bestMatchName, model);
                    }
                }
                else
                {
                    spdlog::warn("GPU hw[{}] '{}' could not be matched to any ggml device for model '{}'",
                        idx, hwGpu->name, model);
                    unresolvedGpus.push_back(idx);
                }
            }

            // Loading anyway would let llama.cpp spread the model over every
            // GPU, including ones reserved for other work.
            if(!unresolvedGpus.empty())
            {
                endLlamaLogCapture();

                std::string available;
                for(const GpuInfo &gpu:hw.gpus)
                    available+=(available.empty()?"":", ")+std::to_string(gpu.index)+" ("+gpu.name+")";

                std::string missing;
                for(int idx:unresolvedGpus)
                    missing+=(missing.empty()?"":", ")+std::to_string(idx);

                m_lastLoadError=LoadErrorDetail{};
                m_lastLoadError.reason=LoadFailureReason::Unknown;
                m_lastLoadError.summary="GPU "+missing+" requested for model '"+model+"' is not available. GPUs: "+available+".";
                m_lastLoadError.suggestion="Pick the model's devices again on the Configuration page.";
                m_lastLoadError.recoverable=true;
                spdlog::error("{}", m_lastLoadError.summary);
                return ErrorCode::ModelLoadError;
            }

            if(!targetDevices.empty())
            {
                targetDevices.push_back(nullptr); // NULL terminator
                mparams.devices=targetDevices.data();
            }
        }

        // llama.cpp aborts the process on a KV cache its devices cannot write
        // (f8_e4m3 on Vulkan): refuse such a load instead
        if(!options.noKvOffload.value_or(false)&&mparams.n_gpu_layers!=0)
        {
            for(const std::optional<std::string> &type:{options.kvCacheTypeK, options.kvCacheTypeV})
            {
                if(!type.has_value()||kvCacheType(type.value())==GGML_TYPE_COUNT)
                    continue;
                std::string device=deviceWithoutKvCacheType(kvCacheType(type.value()), mparams.devices);
                if(device.empty())
                    continue;
                endLlamaLogCapture();
                m_lastLoadError=LoadErrorDetail{};
                m_lastLoadError.reason=LoadFailureReason::UnsupportedOption;
                m_lastLoadError.summary="KV cache type '"+type.value()+"' is not supported by "+device;
                m_lastLoadError.suggestion="Choose another kv_cache_type_k/kv_cache_type_v, or set no_kv_offload to keep the KV cache on the CPU.";
                m_lastLoadError.action="change_runtime_options";
                spdlog::error("Not loading model '{}': {}", model, m_lastLoadError.summary);
                return ErrorCode::ModelLoadError;
            }
        }

        // mtp drafts with the model's own MTP layers: a GGUF without them cannot
        if(speculationUsesMtp(options)&&!ggufHasMtpLayers(filePath))
        {
            endLlamaLogCapture();
            m_lastLoadError=LoadErrorDetail{};
            m_lastLoadError.reason=LoadFailureReason::UnsupportedOption;
            m_lastLoadError.summary="Model '"+model+"' has no MTP (multi-token prediction) layers: speculative type mtp needs a GGUF with them";
            m_lastLoadError.suggestion="Use a model whose GGUF has MTP layers (e.g. Qwen3.5), or another speculative type "
                "(an n-gram type, or draft with a draft_model).";
            m_lastLoadError.action="change_runtime_options";
            spdlog::error("Not loading model '{}': {}", model, m_lastLoadError.summary);
            return ErrorCode::ModelLoadError;
        }

        llama_model *llamaModel=llama_model_load_from_file(filePath.c_str(), mparams);
        if(!llamaModel)
        {
            std::string captured=m_llamaLogCapture.str();
            endLlamaLogCapture();

            m_lastLoadError=classifyLoadFailure(captured, model, filePath, contextSize);
            spdlog::error("Failed to load llama model from: {} — {}", filePath, m_lastLoadError.summary);

            // If Vulkan device lost and we haven't retried yet, reinit and try again
            if(m_lastLoadError.reason==LoadFailureReason::VulkanDeviceLost&&attempt+1<maxAttempts)
            {
                spdlog::warn("Vulkan device lost detected during model load — "
                    "reinitializing backend and retrying");
                if(!reinitLlamaBackend())
                    return ErrorCode::ModelLoadError;
                continue;
            }

            return ErrorCode::ModelLoadError;
        }

        // Query native training context from GGUF metadata
        int nativeContext=llama_model_n_ctx_train(llamaModel);

        // Resolve actual context to allocate:
        //   contextSize > 0  → user/config requested explicit size
        //   contextSize == 0 → auto-select the largest context that fits in
        //                      available VRAM, capped by the model's native
        //                      training context
        // In both cases, cap by the hardware-fit maximum.
        int actualContext=contextSize;
        if(actualContext<=0)
        {
            // Auto-select: use hardware maximum, but don't exceed native context
            if(maxHardwareContext>0)
            {
                actualContext=std::min(maxHardwareContext, nativeContext);
                spdlog::info("Auto-selecting context size {} (hardware max={}, native={}) for model '{}'",
                    actualContext, maxHardwareContext, nativeContext, model);
            }
            else
            {
                actualContext=nativeContext;
            }
        }
        if(maxHardwareContext>0&&actualContext>maxHardwareContext)
        {
            spdlog::info("Capping context from {} to {} (hardware limit) for model '{}'",
                actualContext, maxHardwareContext, model);
            actualContext=maxHardwareContext;
        }

        llama_context_params cparams=buildContextParams(options, static_cast<uint32_t>(actualContext));

        llama_context *llamaCtx=llama_init_from_model(llamaModel, cparams);
        if(!llamaCtx)
        {
            std::string captured=m_llamaLogCapture.str();
            endLlamaLogCapture();

            m_lastLoadError=classifyLoadFailure(captured, model, filePath, actualContext);

            // If Vulkan device lost and we haven't retried yet, reinit and try again
            if(m_lastLoadError.reason==LoadFailureReason::VulkanDeviceLost&&attempt+1<maxAttempts)
            {
                spdlog::warn("Vulkan device lost detected during context creation — "
                    "reinitializing backend and retrying");
                llama_model_free(llamaModel);
                if(!reinitLlamaBackend())
                    return ErrorCode::ModelLoadError;
                continue;
            }

            // If classification didn't catch a specific VRAM/context issue,
            // context creation failure is almost always a memory issue
            if(m_lastLoadError.reason==LoadFailureReason::Unknown||
                m_lastLoadError.reason==LoadFailureReason::BackendError)
            {
                m_lastLoadError.reason=LoadFailureReason::InsufficientVram;
                m_lastLoadError.summary="Failed to create context (size="+std::to_string(actualContext)+
                    ") — likely insufficient GPU memory";
                m_lastLoadError.suggestion="Try a smaller context size or use a smaller quantization variant. "
                    "You can also unload other models to free VRAM.";
                m_lastLoadError.action="reduce_context";
                m_lastLoadError.recoverable=true;
            }

            spdlog::error("Failed to create llama context for model: {} — {}", model, m_lastLoadError.summary);
            llama_model_free(llamaModel);
            return ErrorCode::ModelLoadError;
        }

        std::string capturedLog=m_llamaLogCapture.str();

        // the draft model of speculative type draft loads beside the model, on its devices
        llama_model *draftModel=nullptr;
        if(draft)
        {
            const std::string draftPath=m_modelsDir+draft->variant.getPrimaryFilename();
            llama_model_params draftParams=mparams;
            draftParams.n_gpu_layers=options.specDraftNGpuLayers.value_or(mparams.n_gpu_layers);
            draftParams.tensor_buft_overrides=nullptr;
            draftParams.load_mtp=false;
            draftModel=llama_model_load_from_file(draftPath.c_str(), draftParams);

            m_lastLoadError=LoadErrorDetail{};
            if(!draftModel)
            {
                m_lastLoadError.reason=LoadFailureReason::BackendError;
                m_lastLoadError.summary="Failed to load the draft model '"+draft->info.model+"' from "+draftPath;
                m_lastLoadError.suggestion="Check that the draft model's file downloaded fully, or remove draft from runtime_options.speculative.types.";
                m_lastLoadError.action="redownload";
            }
            else if(!draftVocabCompatible(llamaModel, draftModel))
            {
                m_lastLoadError.reason=LoadFailureReason::DraftVocabMismatch;
                m_lastLoadError.summary="The draft model '"+draft->info.model+"' does not share the vocabulary of '"+model
                    +"': speculative decoding needs the same tokenizer in both";
                m_lastLoadError.suggestion="Set runtime_options.speculative.draft_model to a smaller model of the same family "
                    "(e.g. Qwen3-0.6B for a Qwen3), or remove draft from speculative.types.";
                m_lastLoadError.action="change_runtime_options";
            }
            if(m_lastLoadError.reason!=LoadFailureReason::Unknown)
            {
                endLlamaLogCapture();
                spdlog::error("Not loading model '{}': {}", model, m_lastLoadError.summary);
                if(draftModel)
                    llama_model_free(draftModel);
                llama_free(llamaCtx);
                llama_model_free(llamaModel);
                return ErrorCode::ModelLoadError;
            }
            spdlog::info("Model '{}' draft model loaded: '{}' variant '{}' (n_gpu_layers={})", model, draft->info.model,
                draft->variant.quantization, draftParams.n_gpu_layers);
        }

        endLlamaLogCapture();

        std::string templateError;
        std::shared_ptr<ChatFormat> chatFormat=ChatFormat::create(llamaModel, options.chatTemplate.value_or(""), templateError);
        if(!chatFormat&&options.chatTemplate.has_value())
        {
            m_lastLoadError=LoadErrorDetail{};
            m_lastLoadError.reason=LoadFailureReason::UnsupportedOption;
            m_lastLoadError.summary="chat_template: "+templateError;
            m_lastLoadError.suggestion="Fix the jinja of runtime_options.chat_template, or remove it to use the GGUF's template.";
            m_lastLoadError.action="change_runtime_options";
            spdlog::error("Not loading model '{}': {}", model, m_lastLoadError.summary);
            if(draftModel)
                llama_model_free(draftModel);
            llama_free(llamaCtx);
            llama_model_free(llamaModel);
            return ErrorCode::ModelLoadError;
        }
        if(!chatFormat)
        {
            spdlog::warn("Model '{}': {}; using ChatML", model, templateError);
            chatFormat=ChatFormat::create(llamaModel, "chatml", templateError);
        }
        spdlog::info("Model '{}' chat template: {}", model,
            options.chatTemplate.has_value()?"chat_template":chatFormat&&chatFormat->explicitTemplate()?"the GGUF's":"ChatML");

        std::string speculativeError;
        std::unique_ptr<LlamaSpeculative> speculative=LlamaSpeculative::create(options, llamaModel, llamaCtx, draftModel,
            speculativeError);
        if(!speculativeError.empty())
        {
            m_lastLoadError=LoadErrorDetail{};
            m_lastLoadError.reason=LoadFailureReason::UnsupportedOption;
            m_lastLoadError.summary=speculativeError;
            m_lastLoadError.suggestion="Fix runtime_options.speculative, or set its types to [\"none\"] to load without speculative decoding.";
            m_lastLoadError.action="change_runtime_options";
            spdlog::error("Not loading model '{}': {}", model, m_lastLoadError.summary);
            if(draftModel)
                llama_model_free(draftModel);
            llama_free(llamaCtx);
            llama_model_free(llamaModel);
            return ErrorCode::ModelLoadError;
        }

        // The projector of a vision model: without it the model would answer
        // an image request from the text alone, so a failure fails the load
        mtmd_context *mtmdCtx=nullptr;
        if(!mmprojPath.empty())
        {
            mtmd_context_params mtmdParams=mtmd_context_params_default();
            mtmdParams.use_gpu=options.mmprojUseGpu.value_or(true);
            mtmdParams.print_timings=false;
            if(options.nThreads.has_value())
                mtmdParams.n_threads=options.nThreads.value();
            if(options.imageMinTokens.has_value())
                mtmdParams.image_min_tokens=options.imageMinTokens.value();
            if(options.imageMaxTokens.has_value())
                mtmdParams.image_max_tokens=options.imageMaxTokens.value();

            // libmtmd puts the projector on the first GPU it finds unless told
            // otherwise; keep it with the model
            if(mtmdParams.use_gpu&&!primaryDeviceName.empty())
                mtmdParams.device=ggml_backend_dev_by_name(primaryDeviceName.c_str());

            mtmdCtx=mtmd_init_from_file(mmprojPath.c_str(), llamaModel, mtmdParams);
            if(!mtmdCtx||!mtmd_support_vision(mtmdCtx))
            {
                m_lastLoadError=LoadErrorDetail{};
                m_lastLoadError.reason=LoadFailureReason::BackendError;
                m_lastLoadError.summary=mtmdCtx
                    ?"The projector "+mmprojPath+" has no vision encoder"
                    :"Failed to load the projector (mmproj) "+mmprojPath;
                m_lastLoadError.suggestion="Check that the variant's mmproj downloaded fully and belongs to this model. "
                    "If the GPU backend fails on the image encoder, set runtime_options.mmproj_use_gpu to false.";
                m_lastLoadError.action="redownload";
                m_lastLoadError.recoverable=true;
                spdlog::error("Not loading model '{}': {}", model, m_lastLoadError.summary);
                if(mtmdCtx)
                    mtmd_free(mtmdCtx);
                speculative.reset();
                if(draftModel)
                    llama_model_free(draftModel);
                llama_free(llamaCtx);
                llama_model_free(llamaModel);
                return ErrorCode::ModelLoadError;
            }
            spdlog::info("Model '{}' projector loaded: {} (on {}, image tokens {}..{}, M-RoPE {})", model, mmprojPath,
                mtmdParams.use_gpu?(primaryDeviceName.empty()?"the GPU":primaryDeviceName):"the CPU",
                mtmdParams.image_min_tokens>0?std::to_string(mtmdParams.image_min_tokens):"the mmproj's",
                mtmdParams.image_max_tokens>0?std::to_string(mtmdParams.image_max_tokens):"the mmproj's",
                mtmd_decode_use_mrope(mtmdCtx)?"yes":"no");
        }

        // An adapter the config names is part of the model it serves, so one
        // that does not load fails the load
        std::vector<LoadedLora> loras;
        for(const LoraAdapterConfig &config:loraAdapters)
        {
            LoadedLora lora;
            lora.name=config.name;
            lora.filename=config.download.filename;
            lora.path=m_modelsDir+config.download.filename;
            lora.scale=static_cast<float>(config.scale);
            lora.adapter=llama_adapter_lora_init(llamaModel, lora.path.c_str());
            if(!lora.adapter)
            {
                bool missing=!std::filesystem::exists(lora.path);
                m_lastLoadError=LoadErrorDetail{};
                m_lastLoadError.reason=missing?LoadFailureReason::FileNotFound:LoadFailureReason::FileCorrupt;
                m_lastLoadError.summary=(missing?"The LoRA adapter file is missing: '":"Failed to load the LoRA adapter '")
                    +lora.name+"' ("+lora.path+")";
                m_lastLoadError.suggestion="Check that the adapter downloaded fully and was trained for this base model "
                    "(its architecture and tensor shapes must match), or remove it from lora_adapters.";
                m_lastLoadError.action="redownload";
                m_lastLoadError.recoverable=true;
                spdlog::error("Not loading model '{}': {}", model, m_lastLoadError.summary);
                if(mtmdCtx)
                    mtmd_free(mtmdCtx);
                speculative.reset();
                if(draftModel)
                    llama_model_free(draftModel);
                llama_free(llamaCtx);
                llama_model_free(llamaModel);
                return ErrorCode::ModelLoadError;
            }
            loras.push_back(lora);
        }
        if(!loras.empty())
        {
            std::string list;
            for(const LoadedLora &lora:loras)
            {
                if(!list.empty())
                    list+=", ";
                list+=fmt::format("'{}' ({}, scale {})", lora.name, lora.path, lora.scale);
            }
            spdlog::info("Model '{}' LoRA adapters loaded: {}", model, list);
        }

        // the caller released m_mutex for the load
        std::lock_guard<std::mutex> resultLock(m_mutex);
        LoadedModel &entry=m_models[model];
        entry.llamaModel=llamaModel;
        entry.loraAdapters=std::move(loras);
        entry.engine=std::make_shared<SlotEngine>(llamaModel, llamaCtx, m_inferenceMutex, std::move(speculative),
            checkpointConfig(options), options.prefillYield.value_or(0), m_sessionCache,
            options.promptCacheAffinityProtectionSeconds.value_or(300), modelDemand(model));
        entry.mtmdCtx=mtmdCtx;
        entry.draftModel=draftModel;
        entry.chatFormat=std::move(chatFormat);
        entry.maxContextSize=nativeContext;
        // one request's: with kv_unified, n_ctx_seq is the whole cache
        entry.contextSize=static_cast<int>(llama_n_ctx(llamaCtx)/std::max<uint32_t>(1, llama_n_seq_max(llamaCtx)));

        // Parse per-device buffer allocations from llama.cpp log output
        parseDeviceAllocations(entry, capturedLog);
        logOverriddenTensors(model, capturedLog);

        spdlog::info("llama.cpp model loaded: {} (context={}, maxContext={}, {}, backend_filter={}) runtime_options={}",
            model, entry.contextSize, entry.maxContextSize,
            describeModelParams(mparams)+", "+describeContextParams(cparams),
            backendPriority.empty()?"all":[&]()
            {
                std::string s;
                for(const std::string &p:backendPriority)
                {
                    if(!s.empty()) s+=",";
                    s+=p;
                }
                return s;
            }(),
            runtimeOptionsToJson(options).dump());
        return ErrorCode::Success;
    }

    // Should not reach here, but just in case
    return ErrorCode::ModelLoadError;
}

void ModelRuntime::expectVramReturn()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_vramReturnsUntil=std::chrono::steady_clock::now()+VramReturnTime;
}

void ModelRuntime::freeLlamaModel(LoadedModel &entry)
{
    assert(entry.leaseCount==0);
    entry.loadId=0;
    entry.backingFiles.clear();
    const bool onGpu=entry.llamaModel&&!entry.gpuIndices.empty();
    // first the engine, whose step may be evaluating an image with the
    // projector; a request may still hold it, but its context is freed here
    if(entry.engine)
        entry.engine->stop();
    entry.engine.reset();
    // the templates hold the model's vocab, the projector the model
    entry.chatFormat.reset();
    if(entry.mtmdCtx)
    {
        mtmd_free(entry.mtmdCtx);
        entry.mtmdCtx=nullptr;
    }
    if(entry.draftModel)
    {
        llama_model_free(entry.draftModel);
        entry.draftModel=nullptr;
    }
    // the model frees its adapters
    entry.loraAdapters.clear();
    if(entry.llamaModel)
    {
        llama_model_free(entry.llamaModel);
        entry.llamaModel=nullptr;
    }
    if(onGpu)
        m_vramReturnsUntil=std::chrono::steady_clock::now()+VramReturnTime;
}

void ModelRuntime::parseDeviceAllocations(LoadedModel &entry, const std::string &logOutput)
{
    entry.deviceAllocations.clear();
    entry.graphSplits=0;
    entry.cpuMappedBufferMb=0;

    // Parse: "load_tensors:   CPU_Mapped model buffer size =   682.03 MiB"
    // Parse: "load_tensors:      Vulkan1 model buffer size = 15272.77 MiB"
    std::regex modelBufRe(R"(load_tensors:\s+(\S+)\s+model buffer size\s*=\s*([\d.]+)\s*MiB)");
    // Parse: "llama_kv_cache:    Vulkan1 KV buffer size =  8262.00 MiB"
    std::regex kvBufRe(R"(llama_kv_cache:\s+(\S+)\s+KV buffer size\s*=\s*([\d.]+)\s*MiB)");
    // Parse: "llama_memory_recurrent:    Vulkan1 RS buffer size = 19.27 MiB"
    std::regex rsBufRe(R"(llama_memory_recurrent:\s+(\S+)\s+RS buffer size\s*=\s*([\d.]+)\s*MiB)");
    // Parse: "sched_reserve:    Vulkan1 compute buffer size =   801.28 MiB"
    std::regex computeBufRe(R"(sched_reserve:\s+(\S+)\s+compute buffer size\s*=\s*([\d.]+)\s*MiB)");
    // Parse: "sched_reserve: graph: nodes = 989, splits = 2, input objects = 4, input tensors = 9"
    // and "sched_reserve: graph (pp bs=512, tg bs=1): nodes = 989 / 985, splits = 2 / 2, ..."
    std::regex graphSplitsRe(R"(sched_reserve:\s+graph\b.*\bsplits\s*=\s*(\d+))");

    std::istringstream stream(logOutput);
    std::string line;

    while(std::getline(stream, line))
    {
        std::smatch match;

        if(std::regex_search(line, match, modelBufRe))
        {
            std::string device=match[1].str();
            int sizeMb=static_cast<int>(std::round(std::stod(match[2].str())));

            if(device.find("Host")!=std::string::npos)
                continue;

            if(device=="CPU_Mapped")
            {
                entry.cpuMappedBufferMb+=sizeMb;
            }
            else
            {
                entry.deviceAllocations[device].deviceName=device;
                entry.deviceAllocations[device].modelBufferMb+=sizeMb;
            }
        }
        else if(std::regex_search(line, match, kvBufRe))
        {
            std::string device=match[1].str();
            int sizeMb=static_cast<int>(std::round(std::stod(match[2].str())));
            if(device.find("Host")!=std::string::npos)
                continue;

            entry.deviceAllocations[device].deviceName=device;
            entry.deviceAllocations[device].kvCacheBufferMb+=sizeMb;
        }
        else if(std::regex_search(line, match, rsBufRe))
        {
            std::string device=match[1].str();
            int sizeMb=static_cast<int>(std::round(std::stod(match[2].str())));
            if(device.find("Host")!=std::string::npos)
                continue;

            entry.deviceAllocations[device].deviceName=device;
            entry.deviceAllocations[device].recurrentStateBufferMb+=sizeMb;
        }
        else if(std::regex_search(line, match, computeBufRe))
        {
            std::string device=match[1].str();
            int sizeMb=static_cast<int>(std::round(std::stod(match[2].str())));

            // Skip host-side compute buffers
            if(device.find("Host")!=std::string::npos)
                continue;

            entry.deviceAllocations[device].deviceName=device;
            entry.deviceAllocations[device].computeBufferMb=sizeMb;
        }
        else if(std::regex_search(line, match, graphSplitsRe))
        {
            entry.graphSplits=std::stoi(match[1].str());
        }
    }

    // Calculate totals for each device
    for(auto &pair:entry.deviceAllocations)
    {
        DeviceAllocation &alloc=pair.second;
        alloc.totalMb=alloc.modelBufferMb+alloc.kvCacheBufferMb+alloc.recurrentStateBufferMb+alloc.computeBufferMb;
    }
}

llama_model *ModelRuntime::getLlamaModel(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it!=m_models.end()&&it->second.state==ModelState::Loaded)
    {
        return it->second.llamaModel;
    }
    return nullptr;
}

ModelRuntime::ResidentRead::ResidentRead(const ModelRuntime &runtime, const std::string &model)
    :m_lock(runtime.m_mutex, std::try_to_lock)
{
    if(!m_lock.owns_lock())
        return;
    const auto found=runtime.m_models.find(model);
    if(found!=runtime.m_models.end())
        m_entry=&found->second;
}

ModelRuntime::ResidentRead ModelRuntime::readResident(const std::string &model) const
{
    return ResidentRead(*this, model);
}

std::optional<std::vector<LoadedLora>> ModelRuntime::getLoraAdapters(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it==m_models.end()||!it->second.llamaModel)
        return std::nullopt;
    return it->second.loraAdapters;
}

ErrorCode ModelRuntime::setLoraScales(const std::string &model, const std::vector<LoraRequest> &scales, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it==m_models.end()||!it->second.llamaModel)
    {
        error="model '"+model+"' is not loaded";
        return ErrorCode::ModelNotLoaded;
    }
    std::vector<LoadedLora> &loras=it->second.loraAdapters;
    std::vector<float> updated(loras.size(), 0.0f);
    if(!resolveLoraScales(loras, scales, updated, error))
        return ErrorCode::InvalidRequest;
    for(size_t i=0; i<loras.size(); ++i)
        loras[i].scale=updated[i];

    std::string list;
    for(const LoadedLora &lora:loras)
    {
        if(!list.empty())
            list+=", ";
        list+=fmt::format("'{}' {}", lora.name, lora.scale);
    }
    spdlog::info("Model '{}' LoRA scales are now: {}", model, list.empty()?"(no adapters)":list);
    return ErrorCode::Success;
}

bool requestLoraScales(const std::vector<LoadedLora> &loras, const CompletionRequest &request,
    std::vector<float> &scales, std::string &error)
{
    if(request.lora)
        return resolveLoraScales(loras, *request.lora, scales, error);
    scales.clear();
    for(const LoadedLora &lora:loras)
        scales.push_back(lora.scale);
    return true;
}

static bool validLoraScale(double scale)
{
    return std::isfinite(scale)&&std::fabs(scale)<=std::numeric_limits<float>::max();
}

bool resolveLoraScales(const std::vector<LoadedLora> &loras, const std::vector<LoraRequest> &requested,
    std::vector<float> &scales, std::string &error)
{
    scales.assign(loras.size(), 0.0f);
    for(const LoraRequest &entry:requested)
    {
        if(entry.id<0||entry.id>=static_cast<int>(loras.size()))
        {
            error="lora id "+std::to_string(entry.id)+" is not an adapter of the model ("
                +(loras.empty()?std::string("it has none"):"ids 0 to "+std::to_string(loras.size()-1))+")";
            return false;
        }
        if(!validLoraScale(entry.scale))
        {
            const double limit=std::numeric_limits<float>::max();
            error=fmt::format("lora id {} scale {} must be finite and within float range [-{}, {}]",
                entry.id, entry.scale, limit, limit);
            return false;
        }
        scales[entry.id]=static_cast<float>(entry.scale);
    }
    return true;
}

LoraSet loraSet(const std::vector<LoadedLora> &loras, const std::vector<float> &scales)
{
    LoraSet set;
    for(size_t i=0; i<loras.size()&&i<scales.size(); ++i)
    {
        // an adapter at scale 0 is left out, as llama-server does
        if(scales[i]==0.0f)
            continue;
        set.adapters.push_back(loras[i].adapter);
        set.scales.push_back(scales[i]);
    }
    return set;
}

std::shared_ptr<SlotEngine> ModelRuntime::getSlotEngine(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it!=m_models.end()&&it->second.state==ModelState::Loaded)
    {
        return it->second.engine;
    }
    return nullptr;
}

void ModelRuntime::registerProviderModel(const std::string &model,
    const std::string &provider,
    const std::string &mode,
    int ramMb)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it!=m_models.end()&&!it->second.providerManaged)
    {
        // A ModelRuntime-managed entry owns this name; never shadow it.
        return;
    }

    LoadedModel &entry=m_models[model];
    entry.modelName=model;
    entry.provider=provider;
    entry.mode=mode;
    entry.providerManaged=true;
    entry.state=ModelState::Loaded;
    entry.ramUsageMb=ramMb;
    entry.lastUsed=std::chrono::steady_clock::now();

    spdlog::info("Provider '{}' loaded model '{}' (mode={}{})",
        provider, model, mode.empty()?"unknown":mode,
        ramMb>0?fmt::format(", ~{}MB RAM", ramMb):"");
}

void ModelRuntime::unregisterProviderModel(const std::string &model)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it==m_models.end()||!it->second.providerManaged)
    {
        return;
    }

    spdlog::info("Provider model '{}' released", model);
    m_models.erase(it);
}

ErrorCode ModelRuntime::cancelDownload(const std::string &model)
{
    if(!m_downloader.cancelDownload(model))
    {
        return ErrorCode::ModelNotFound;
    }

    // The download thread removes the partial file and releases its slot as it
    // unwinds; drop the placeholder entry so the model reads as Unloaded again.
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_queuedDownloads.erase(model);
        auto it=m_models.find(model);
        if(it!=m_models.end()&&it->second.state==ModelState::Downloading)
        {
            m_models.erase(it);
        }
    }

    spdlog::info("Cancelled download for model '{}'", model);
    return ErrorCode::Success;
}

mtmd_context *ModelRuntime::getMtmdContext(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it!=m_models.end()&&it->second.state==ModelState::Loaded)
    {
        return it->second.mtmdCtx;
    }
    return nullptr;
}

std::shared_ptr<ChatFormat> ModelRuntime::getChatFormat(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it!=m_models.end()&&it->second.state==ModelState::Loaded)
        return it->second.chatFormat;
    return nullptr;
}

std::optional<std::vector<int32_t>> ModelRuntime::kvCacheTokens(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it!=m_models.end()&&it->second.state==ModelState::Loaded&&it->second.engine)
    {
        return it->second.engine->kvRecord(0);
    }
    return std::nullopt;
}

std::optional<ModelInfo> ModelRuntime::getLoadedModelInfo(const std::string &model) const
{
    std::lock_guard<std::mutex> lock(m_mutex);

    auto it=m_models.find(model);
    if(it==m_models.end())
    {
        return std::nullopt;
    }
    return ModelManager::instance().getModelInfo(model);
}

bool ModelRuntime::downloadModelFile(
    const std::string &url,
    const std::string &filePath,
    const std::string &sha256,
    const std::string &modelName,
    const std::string &variant,
    const DownloadSpan &span)
{
    std::optional<std::string> hash=std::nullopt;
    if(!sha256.empty())
    {
        hash=sha256;
    }

    spdlog::info("Starting synchronous download: {} -> {}", url, filePath);

    auto lastLogTime=std::chrono::steady_clock::now();

    std::future<bool> result=m_downloader.downloadModelWithProgress(
        url, filePath, hash,
        [&modelName, &lastLogTime](int64_t bytesDownloaded, int64_t totalBytes, float percent)
        {
            auto now=std::chrono::steady_clock::now();
            double elapsed=std::chrono::duration<double>(now-lastLogTime).count();
            if(elapsed>=5.0||percent>=100.0f)
            {
                lastLogTime=now;
                if(totalBytes>0)
                {
                    spdlog::info("Downloading '{}': {:.1f}% ({}/{} MB)",
                        modelName, percent,
                        bytesDownloaded/(1024*1024),
                        totalBytes/(1024*1024));
                }
            }
        },
        modelName,
        variant,
        span);

    bool success=result.get();

    if(success)
    {
        spdlog::info("Download complete: {}", filePath);
    }
    else
    {
        spdlog::error("Download failed: {}", filePath);
    }

    return success;
}

} // namespace arbiterAI
