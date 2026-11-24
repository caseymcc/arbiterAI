#ifndef _ARBITERAI_MODELRUNTIME_H_
#define _ARBITERAI_MODELRUNTIME_H_

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelFitCalculator.h"
#include "arbiterAI/modelDownloader.h"
#include "arbiterAI/chatFormat.h"
// For RuntimeStateMap, the snapshot handed to StorageManager cleanup so the two
// subsystems never take each other's locks. storageManager.h pulls in no
// arbiterAI headers, so this direction cannot cycle.
#include "arbiterAI/storageManager.h"
#include "arbiterAI/providers/reasoningBudget.h"

#include <string>
#include <vector>
#include <map>
#include <set>
#include <unordered_set>
#include <mutex>
#include <atomic>
#include <queue>
#include <deque>
#include <functional>
#include <chrono>
#include <sstream>
#include <thread>
#include <condition_variable>

// Forward declarations for llama.cpp types
struct llama_model;
struct llama_context;
struct mtmd_context;

namespace arbiterAI
{

enum class ModelState {
    Unloaded,
    Downloading,
    Ready,      // in system RAM, quick to reload to VRAM
    Loaded,     // fully loaded in VRAM, ready for inference
    Unloading,
    Loading     // llama.cpp is loading it; not usable yet, not evictable
};

/// Classification of why a model load failed, with actionable guidance.
enum class LoadFailureReason {
    Unknown,            // could not determine
    FileNotFound,       // GGUF file does not exist at expected path
    FileCorrupt,        // GGUF header invalid or file truncated
    InsufficientVram,   // not enough VRAM / failed to allocate GPU buffers
    InsufficientRam,    // not enough system RAM
    ContextTooLarge,    // requested context exceeds model or hardware limits
    UnsupportedArch,    // model architecture not supported by this llama.cpp build
    BackendError,       // llama.cpp internal error
    VulkanDeviceLost    // Vulkan device lost — GPU driver reset or hung pipeline
};

/// Convert a LoadFailureReason to a stable, snake_case string for API responses.
const char *loadFailureReasonToString(LoadFailureReason reason);

/// Detailed information about the last model load failure.
struct LoadErrorDetail {
    LoadFailureReason reason=LoadFailureReason::Unknown;
    std::string summary;        // one-line human-readable summary
    std::string suggestion;     // actionable fix for a human operator
    std::string action;         // machine-readable recovery action (e.g. "redownload", "reduce_context")
    bool recoverable=false;     // true if the caller can take an automated action to fix the problem
    std::string llamaLog;       // raw llama.cpp log output captured during the load attempt
};

struct DeviceAllocation {
    std::string deviceName;
    int modelBufferMb=0;
    int kvCacheBufferMb=0;
    int computeBufferMb=0;
    int totalMb=0;
};

struct LoadedModel {
    std::string modelName;
    std::string variant;
    ModelState state=ModelState::Unloaded;
    /// Provider that owns this model ("llama", "sherpa-onnx", "whisper", …).
    std::string provider;
    /// Modality from the model config ("chat", "transcription", "speech", …).
    std::string mode;
    /// True when the model lives inside a provider's own cache rather than in
    /// ModelRuntime.  Speech, transcription and image engines load lazily on
    /// first use and hold their own handles; these entries exist so they are
    /// visible to the dashboard and telemetry, and carry no llama handles.
    bool providerManaged=false;
    int vramUsageMb=0;
    int ramUsageMb=0;
    int estimatedVramUsageMb=0;
    int contextSize=0;
    int maxContextSize=0; // model's native/training context from GGUF metadata
    std::vector<int> gpuIndices;
    std::map<int, int> perGpuVramMb; // gpu index → estimated VRAM usage on that GPU
    std::map<std::string, DeviceAllocation> deviceAllocations; // device name → actual buffer allocations
    int graphSplits=0;
    int cpuMappedBufferMb=0;
    std::chrono::steady_clock::time_point lastUsed;
    bool pinned=false;
    llama_model *llamaModel=nullptr;
    llama_context *llamaCtx=nullptr;
    mtmd_context *mtmdCtx=nullptr; // multimodal projector context (vision models), null otherwise
    std::shared_ptr<ChatFormat> chatFormat; // response format derived from the model's chat template
    RuntimeOptions activeOptions; // llama.cpp options active for this loaded model
    int requestedContextSize=0;      // context the last load asked for (0 = default), before fit clamping
    RuntimeOptions requestedOptions; // override the last load asked for, before merging config defaults
    ThinkTokens thinkTokens; // single-token <think>/</think> ids, invalid when the vocab has none
    std::vector<int32_t> kvCacheTokens; // tokens currently in llamaCtx's KV cache (seq 0), for cache_prompt prefix reuse
};

class ModelRuntime {
public:
    static ModelRuntime &instance();
    static void reset(); // For testing

    /// Load a model into VRAM for inference.
    /// If files are not yet downloaded, triggers an async download and returns
    /// ModelDownloading immediately.  If a download is already in progress for
    /// this model the call also returns ModelDownloading.
    /// @param model     Model name from ModelManager.
    /// @param variant   Quantization variant (empty = auto-select best fitting).
    /// @param contextSize  Context size (0 = use model default).
    /// @param optionsOverride  Optional runtime options to merge on top of model config defaults.
    /// @param targetDevices  Optional GPU indices to target (empty = auto-select).
    ///
    /// A model that is already loaded is reloaded when the request asks for a
    /// different variant, context size, runtime options or devices; otherwise
    /// the call is a no-op.  If the reload fails the previous settings are
    /// restored (the failure is still returned).  A model mid-inference is not
    /// reloaded: the call returns ServerOverloaded.  A change of
    /// reasoning_budget alone never reloads.
    /// @param applyToLoaded  On a model that is already loaded, optionsOverride
    ///        is the complete set the caller wants: reasoning_budget is
    ///        re-resolved live and an empty override goes back to the config's
    ///        options.  Set for explicit load requests.  Without it an empty
    ///        override (the ensure-loaded calls made before each inference)
    ///        keeps the options the model was loaded with.
    /// @return ErrorCode::Success, ModelDownloading, ModelNotFound, ModelLoadError, ServerOverloaded.
    ErrorCode loadModel(
        const std::string &model,
        const std::string &variant="",
        int contextSize=0,
        const RuntimeOptions &optionsOverride=RuntimeOptions{},
        const std::vector<int> &targetDevices={},
        bool applyToLoaded=false);

    /// Download model files without loading into VRAM.
    /// Launches an async background download that respects the concurrent
    /// download limit.  Returns ModelDownloading on success, Success if
    /// files are already present, or an error code.
    ErrorCode downloadModel(
        const std::string &model,
        const std::string &variant="");

    /// Record that a provider has loaded a model into its own cache.
    /// Speech/transcription/image engines load lazily on first use, so without
    /// this they never appear in the loaded-model list the dashboard, the
    /// telemetry snapshot and /api/models/loaded are built from.
    /// Ignored when a ModelRuntime-managed entry of the same name is already
    /// loaded, so it can never mask a real llama entry.
    /// @param ramMb  Approximate resident size, 0 when unknown.
    void registerProviderModel(const std::string &model,
        const std::string &provider,
        const std::string &mode,
        int ramMb=0);

    /// Drop a provider-managed entry (its provider has freed the model).
    /// Does nothing when the entry is not provider-managed.
    void unregisterProviderModel(const std::string &model);

    /// Cancel an in-flight download for a model.  The transfer aborts, the
    /// partial file is removed, and the model returns to Unloaded.
    /// @return Success if a download was cancelled, ModelNotFound if none was
    ///         active for that model.
    ErrorCode cancelDownload(const std::string &model);

    /// Set the base directory for model files (default: "/models").
    void setModelsDir(const std::string &dir);

    /// Get the current models directory.
    std::string getModelsDir() const;

    /// Set the maximum number of concurrent model downloads (default: 2).
    void setMaxConcurrentDownloads(int max);

    /// Get the current concurrent download limit.
    int getMaxConcurrentDownloads() const;

    /// Unload a model. Pinned models move to Ready; others to Unloaded.
    ErrorCode unloadModel(const std::string &model);

    /// Pin a model to keep it in RAM for quick reload after VRAM eviction.
    ErrorCode pinModel(const std::string &model);

    /// Unpin a model, allowing LRU eviction from RAM.
    ErrorCode unpinModel(const std::string &model);

    /// Swap the active model: unload current, load new.
    /// If inference is active, the swap is queued.
    /// @return ErrorCode::Success (immediate) or ModelDownloading (queued).
    ErrorCode swapModel(
        const std::string &newModel,
        const std::string &variant="",
        int contextSize=0,
        const RuntimeOptions &optionsOverride=RuntimeOptions{});

    /// Get the state of all tracked models.
    std::vector<LoadedModel> getModelStates() const;

    /// Get the state of a specific model.
    /// @return nullopt if the model is not tracked.
    std::optional<LoadedModel> getModelState(const std::string &model) const;

    /// The model's active reasoning_budget and think tokens, read without
    /// copying the rest of its state (safe while it is generating).
    /// @return a disabled budget if the model is not tracked.
    ReasoningBudget getReasoningBudget(const std::string &model) const;

    /// Get model fit capabilities for all local models given current hardware.
    std::vector<ModelFit> getLocalModelCapabilities() const;

    /// Get progress snapshots for all active downloads (with speed and ETA).
    std::vector<DownloadProgressSnapshot> getActiveDownloadSnapshots();

    /// Get a download progress snapshot for a specific model.
    std::optional<DownloadProgressSnapshot> getDownloadSnapshot(const std::string &modelName);

    /// Reason the most recent download attempt failed, if it did.
    ///
    /// The downloader records why a transfer died (disk full, transport error,
    /// bad status) but nothing used to read it back, so the REST layer reported
    /// a bare state with no reason and callers could not tell a failed download
    /// apart from a model that was never requested.  A new attempt installs a
    /// fresh state object, so a stale failure never masks a healthy retry.
    /// @param modelName Model to query.
    /// @param error [out] Failure reason; untouched unless this returns true.
    /// @return true when the last download attempt for this model failed.
    bool getDownloadFailure(const std::string &modelName, std::string &error);

    /// Set the RAM budget for "Ready" tier models (MB).
    void setReadyRamBudget(int mb);

    /// Get the current RAM budget for "Ready" tier models.
    int getReadyRamBudget() const;

    /// Set the default backend priority used when a model config does not
    /// specify its own backend_priority.  E.g. ["vulkan"] to force Vulkan
    /// on systems where ROCm is unstable.
    void setDefaultBackendPriority(const std::vector<std::string> &priority);

    /// Get the current default backend priority.
    std::vector<std::string> getDefaultBackendPriority() const;

    /// Evict least-recently-used non-pinned models to free VRAM.
    /// When gpuIndex >= 0, only considers models on that specific GPU.
    void evictIfNeeded(int requiredVramMb, int gpuIndex=-1);

    /// Mark inference as started on a model (blocks eviction of that model).
    void beginInference(const std::string &model);

    /// Mark inference as completed on a model and drain pending swaps.
    void endInference(const std::string &model);

    /// Get the inference mutex for serializing llama_context access.
    std::timed_mutex &getInferenceMutex() { return m_inferenceMutex; }

    /// Check if any inference is currently active.
    bool isInferenceActive() const;

    /// Check if inference is active on a specific model.
    bool isInferenceActive(const std::string &model) const;

    /// Get the number of models currently running inference.
    int getActiveInferenceCount() const;

    /// Get the llama_model handle for a loaded local model.
    /// Returns nullptr if not loaded or not a local model.
    llama_model *getLlamaModel(const std::string &model) const;

    /// Get the llama_context handle for a loaded local model.
    /// Returns nullptr if not loaded or not a local model.
    llama_context *getLlamaContext(const std::string &model) const;

    /// Get the multimodal (libmtmd) context for a loaded local model.
    /// Returns nullptr unless the model was loaded with a projector.
    mtmd_context *getMtmdContext(const std::string &model) const;

    /// Get the chat format derived from a loaded model's chat template.
    /// Returns nullptr when the model ships no usable template, so callers
    /// fall back to the built-in prompt/parse path.
    std::shared_ptr<ChatFormat> getChatFormat(const std::string &model) const;

    /// Access the KV-cache token record for a loaded model (nullptr if not
    /// loaded).  Mirrors the tokens decoded into the context's KV cache on
    /// sequence 0 so cache_prompt requests can reuse the common prefix.
    /// Callers must hold the inference mutex while reading or mutating it.
    std::vector<int32_t> *kvCacheTokens(const std::string &model);

    /// Get the ModelInfo for a loaded model.
    std::optional<ModelInfo> getLoadedModelInfo(const std::string &model) const;

    /// Get detailed information about the most recent model load failure.
    /// Cleared at the start of each loadModel() call.
    LoadErrorDetail getLastLoadError() const;

    /// Called from the llama.cpp log callback to append captured text.
    /// Public so the C-style callback can reach it; not intended for external use.
    void appendLlamaLog(const char *text);

    /// Get the VRAM currently committed to loaded models on a specific GPU (MB).
    int getCommittedVramMb(int gpuIndex) const;

    /// Get the estimated free VRAM on a specific GPU accounting for loaded models (MB).
    int getEstimatedFreeVramMb(int gpuIndex) const;

private:
    ModelRuntime();
    ~ModelRuntime();

    ModelRuntime(const ModelRuntime &)=delete;
    ModelRuntime &operator=(const ModelRuntime &)=delete;

    /// Wake queued downloads and join every download thread.
    void stopDownloadThreads();

    /// Select the best variant for a model given current hardware.
    std::string selectBestVariant(const ModelInfo &model) const;

    /// Current hardware with the VRAM of evictable models (loaded, unpinned,
    /// idle) counted as free, so a load can plan around models it may evict.
    /// Caller must hold m_mutex.
    SystemInfo hardwareWithReclaimableVramLocked() const;

    /// Execute a pending swap (called when inference completes).
    void drainPendingSwaps();

    /// Calculate ready-tier RAM usage across all Ready models.
    int calculateReadyRamUsage() const;

    /// Evict LRU non-pinned Ready models to stay within RAM budget.
    void evictReadyModels();

    /// Initialize the llama.cpp backend (called once on first local model load).
    void initLlamaBackend();

    /// Resolve the effective backend priority for a model, applying layered
    /// rules: (1) model config, (2) architecture rule from config repo matched
    /// against GPU name, (3) server default.  Disabled backends from all layers
    /// are removed from the result.
    std::vector<std::string> resolveBackendPriority(const ModelInfo &model) const;

    /// Tear down and reinitialize the llama.cpp backend.
    /// Used to recover from Vulkan device-lost errors.
    void reinitLlamaBackend();

    /// Load a GGUF file into llama.cpp.
    /// @param contextSize      Requested context (0 = use model's native training context).
    /// @param maxHardwareContext  Hardware-fit limit (0 = no limit).
    /// @param options           Resolved runtime options to apply.
    /// @param backendPriority   Ordered backend preference (e.g. ["vulkan","rocm"]).
    ///                          Empty = use all available backends (default).
    /// @param mmprojPath        Multimodal projector GGUF to load alongside the
    ///                          model (empty = text-only model).
    ErrorCode loadLlamaModel(
        const std::string &model,
        const std::string &filePath,
        int contextSize,
        const std::vector<int> &gpuIndices,
        int maxHardwareContext=0,
        const RuntimeOptions &options=RuntimeOptions{},
        const std::vector<std::string> &backendPriority={},
        const std::string &mmprojPath="");

    /// Free llama.cpp resources for a model.
    void freeLlamaModel(LoadedModel &entry);

    /// loadModel() body; caller holds m_loadMutex and `lock` (on m_mutex).
    /// Treats an already-loaded model as done.  `lock` is released while
    /// llama.cpp loads the weights (the model reads as Loading meanwhile), so
    /// status queries and other models' inference aren't blocked for minutes.
    ErrorCode loadModelLocked(
        std::unique_lock<std::mutex> &lock,
        const std::string &model,
        const std::string &variant,
        int contextSize,
        const RuntimeOptions &optionsOverride,
        const std::vector<int> &targetDevices,
        bool applyToLoaded=false);

    /// Whether a load request asks for something the loaded entry does not have.
    static bool loadRequestDiffers(const LoadedModel &entry, const std::string &variant, int contextSize,
        const RuntimeOptions &optionsOverride, const std::vector<int> &targetDevices, bool applyToLoaded);

    /// Parse per-device buffer allocations from llama.cpp log output.
    void parseDeviceAllocations(LoadedModel &entry, const std::string &logOutput);

    /// Download a model file synchronously.
    /// @return true on success, false on failure.
    bool downloadModelFile(
        const std::string &url,
        const std::string &filePath,
        const std::string &sha256,
        const std::string &modelName,
        const std::string &variant);

    /// Snapshot of every model's state, for handing to StorageManager.
    /// Caller must hold m_mutex; reads m_models directly so it never re-enters
    /// the mutex — which is exactly what StorageManager cleanup used to do via
    /// getModelState(), deadlocking loadModel() against itself.
    RuntimeStateMap snapshotRuntimeStateLocked() const;

    std::map<std::string, LoadedModel> m_models;
    mutable std::mutex m_mutex;
    std::mutex m_loadMutex; // one load at a time; taken before m_mutex
    mutable std::timed_mutex m_inferenceMutex; // serializes llama_context access
    mutable std::mutex m_activeInferenceMutex; // protects m_activeInference
    std::string m_modelsDir="/models/";
    int m_readyRamBudgetMb=0;
    std::vector<std::string> m_defaultBackendPriority;
    std::set<std::string> m_activeInference; // models currently running inference
    bool m_llamaInitialized=false;

    struct SwapRequest {
        std::string model;
        std::string variant;
        int contextSize=0;
        RuntimeOptions optionsOverride;
    };
    std::queue<SwapRequest> m_pendingSwaps;

    ModelDownloader m_downloader;

    /// Background download concurrency management.
    int m_maxConcurrentDownloads=2;
    int m_activeDownloadCount=0;
    bool m_shuttingDown=false;
    std::condition_variable m_downloadCv;
    std::vector<std::thread> m_downloadThreads;

    /// Variants requested while another variant of the same model was
    /// downloading (a model downloads one variant at a time); started in
    /// order as each download finishes.
    std::map<std::string, std::deque<std::string>> m_queuedDownloads;

    /// Model → the variant whose download is in flight.  Tracked apart from
    /// LoadedModel::state so a model can be loaded (with a variant already on
    /// disk) while another of its variants downloads.
    std::map<std::string, std::string> m_activeVariantDownloads;

    /// Mark a variant as downloading and start its background download; caller
    /// holds m_mutex.  A loaded model keeps its state while the download runs.
    void launchDownloadLocked(const std::string &model, const std::string &variant, const ModelInfo &info);

    /// downloadModel() body; caller holds m_mutex.
    ErrorCode downloadModelLocked(const std::string &model, const std::string &variant);

    /// Start the next queued variant download for a model; caller holds m_mutex.
    void startQueuedDownloadLocked(const std::string &model);

    /// Internal: run a background download for a model.  Respects the
    /// concurrent download semaphore and registers files with StorageManager
    /// on success.  Called on a detached background thread.
    void runBackgroundDownload(
        const std::string &model,
        const std::string &variant,
        const ModelInfo &info);

    /// Last load error detail (set in loadLlamaModel, cleared in loadModel).
    LoadErrorDetail m_lastLoadError;

    /// Buffer for capturing llama.cpp log output during model load.
    std::ostringstream m_llamaLogCapture;
    bool m_capturingLlamaLog=false;

    /// Install/remove the llama.cpp log callback that routes to m_llamaLogCapture.
    void beginLlamaLogCapture();
    void endLlamaLogCapture();

    /// Analyze captured llama.cpp log to classify the failure reason.
    LoadErrorDetail classifyLoadFailure(
        const std::string &llamaLog,
        const std::string &model,
        const std::string &filePath,
        int contextSize) const;
};

} // namespace arbiterAI

#endif//_ARBITERAI_MODELRUNTIME_H_
