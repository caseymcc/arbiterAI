#ifndef _ARBITERAI_MODELRUNTIME_H_
#define _ARBITERAI_MODELRUNTIME_H_

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelFitCalculator.h"
#include "arbiterAI/modelDownloader.h"
#include "arbiterAI/slotEngine.h"
// For RuntimeStateMap, the snapshot handed to StorageManager cleanup so the two
// subsystems never take each other's locks. storageManager.h pulls in no
// arbiterAI headers, so this direction cannot cycle.
#include "arbiterAI/storageManager.h"
#include "arbiterAI/modelState.h"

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
#include <optional>
#include <sstream>
#include <thread>
#include <condition_variable>
#include <memory>

// Forward declarations for llama.cpp types
struct llama_model;
struct llama_context;
struct mtmd_context;
struct llama_adapter_lora;

namespace arbiterAI
{

class ChatFormat;
class SlotEngine;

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
    VulkanDeviceLost,   // Vulkan device lost — GPU driver reset or hung pipeline
    UnsupportedOption,  // a runtime option the chosen devices cannot honour (e.g. a KV cache type)
    DraftVocabMismatch  // the draft model of speculative decoding does not share the model's vocabulary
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
    int recurrentStateBufferMb=0;
    int computeBufferMb=0;
    int totalMb=0;
};

/// A LoRA adapter loaded with a model (its config's lora_adapters).
struct LoadedLora {
    std::string name;
    std::string filename; // the config's download filename
    std::string path;
    float scale=0.0f; // the scale requests apply it at unless they give one
    llama_adapter_lora *adapter=nullptr; // freed with the model
};

/// The scales a lora field (a request's, or POST /api/models/{m}/lora's)
/// gives \p loras, by index: those it leaves out get 0. An unknown adapter id,
/// a non-finite scale or one outside the inclusive float range is an error.
/// Validates the original double before conversion; negative and fractional
/// scales are allowed. On failure, \p scales may be partially resolved and
/// must not be committed.
bool resolveLoraScales(const std::vector<LoadedLora> &loras, const std::vector<LoraRequest> &requested,
    std::vector<float> &scales, std::string &error);
bool requestLoraScales(const std::vector<LoadedLora> &loras, const CompletionRequest &request,
    std::vector<float> &scales, std::string &error);

/// The adapters of \p loras whose scale in \p scales is not 0, for a SlotJob.
LoraSet loraSet(const std::vector<LoadedLora> &loras, const std::vector<float> &scales);

struct LoadedModel {
    /// Runtime-owned lifetime accounting. Snapshot copies do not grant ownership.
    uint64_t loadId=0;
    size_t leaseCount=0;
    std::string modelName;
    std::string variant;
    /// Exact normalized backing paths captured when this load was prepared.
    /// Includes projector, adapters and speculative draft files.
    std::vector<std::string> backingFiles;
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
    /// Locked: not unloaded, evicted, swapped out or reloaded with new
    /// settings, and models that do not fit beside it fail to load.
    bool locked=false;
    llama_model *llamaModel=nullptr;
    std::shared_ptr<SlotEngine> engine; // owns the llama_context and serves its slots; null in Ready and in getModelState(s)' copies
    std::vector<SlotStatus> slots; // the engine's slots, in getModelState(s)' copies
    std::optional<SchedulingSnapshot> scheduling; // present only in snapshots of a live local llama chat execution engine
    mtmd_context *mtmdCtx=nullptr; // the variant's projector (vision models), null otherwise
    std::vector<LoadedLora> loraAdapters; // in the config's order
    llama_model *draftModel=nullptr; // the draft model of speculative type draft, null otherwise
    RuntimeOptions activeOptions; // llama.cpp options active for this loaded model
    std::shared_ptr<ChatFormat> chatFormat; // the chat template (chat_template, else the GGUF's, else ChatML)
    int requestedContextSize=0;      // context the last load asked for (0 = default), before fit clamping
    RuntimeOptions requestedOptions; // override the last load asked for, before merging config defaults
    /// False when the provider cannot measure current resident memory.
    /// Such providers use -1 for unavailable RAM/VRAM, never a measured zero.
    bool memoryUsageAvailable=true;
};

class ModelRuntime {
public:
    /// Owns one exact load until reset/destruction. Destroy all objects borrowing
    /// its vocabulary, projector, adapters or context BEFORE releasing the lease.
    /// Acquisition snapshots live request defaults; later updates affect later leases.
    /// Does not serialize context work or count as executing inference.
    class ModelLease {
    public:
        ModelLease()=default;
        ~ModelLease();
        ModelLease(ModelLease &&other) noexcept;
        ModelLease &operator=(ModelLease &&other) noexcept;
        ModelLease(const ModelLease &)=delete;
        ModelLease &operator=(const ModelLease &)=delete;
        explicit operator bool() const { return m_runtime!=nullptr; }
        /// Backend inputs from acquisition. engine is omitted: use engine()
        /// while holding this lease, so queued generations cannot own a shared
        /// back-reference to the engine that owns them.
        const LoadedModel &resources() const { return m_resources; }
        SlotEngine *engine() const { return m_engine; }
        void reset();
    private:
        friend class ModelRuntime;
        ModelRuntime *m_runtime=nullptr;
        SlotEngine *m_engine=nullptr; // pinned by the runtime entry's lease count
        LoadedModel m_resources;
    };

    /// Atomically validate Loaded, capture resources and increment ownership.
    /// The output must be empty. Unavailable entries return ModelNotLoaded.
    ErrorCode acquireModel(const std::string &model, ModelLease &lease);
    /// Ensure loaded then acquire, retrying an intervening unload at most twice.
    /// No raw handle is used between the ensure and acquisition.
    ErrorCode loadAndAcquireModel(const std::string &model, ModelLease &lease);
    size_t getModelLeaseCount(const std::string &model) const;
    /// Execution telemetry only. Callback-safe: takes only the accounting
    /// mutex, never runtime/storage locks or engine waits. Caller holds a lease.
    void executionStarted(const std::string &model);
    void executionFinished(const std::string &model);

    /// Pins model/vocab/template/adapter lifetime without inference accounting.
    /// Lock order: runtime -> engine publication (release) -> host metadata.
    /// Never call runtime getters or wait for engine work while holding this view.
    /// All teardown paths and adapter/live-option updates hold the same runtime mutex.
    class ResidentRead {
    public:
        ResidentRead(ResidentRead &&)=default;
        bool acquired() const { return m_lock.owns_lock(); }
        const LoadedModel *get() const { return m_entry; }
    private:
        friend class ModelRuntime;
        explicit ResidentRead(const ModelRuntime &runtime, const std::string &model);
        std::unique_lock<std::mutex> m_lock;
        const LoadedModel *m_entry=nullptr;
    };
    /// Nonblocking: transitions that own the runtime mutex produce an unacquired view.
    ResidentRead readResident(const std::string &model) const;

    static ModelRuntime &instance();
    static void reset(); // For testing
    /// Stop downloads/engines and release loaded resources and session generations.
    /// Call after stopping new submissions; waits for in-progress model loads.
    /// RAM allowances and cache counters survive; reset() also restores defaults.
    void shutdown();

    /// Load a model, replaying its last accepted request after unload or eviction.
    /// The request is kept independently of allocations, in memory until shutdown,
    /// reset, config deletion or deletion of a recorded variant file. Each fresh load
    /// merges CURRENT config defaults with the saved override, preserving auto
    /// variant/device selection and default context intent (not allocated values).
    /// @param model  Model name from ModelManager.
    /// @param variant  Nonempty selects a variant; empty reuses saved intent, or auto.
    /// @param contextSize  Positive replaces saved context; 0 reuses it, or defaults.
    /// @param optionsOverride  Nonempty replaces the saved override. Empty reuses
    ///        it unless applyToLoaded is true, which explicitly selects config defaults.
    /// @param targetDevices  Nonempty replaces saved GPU indices; empty reuses intent, or auto.
    /// @param applyToLoaded  Explicit options replacement, including an empty override.
    ///
    /// Resident load-time changes reload; busy/locked models refuse such changes.
    /// Failed reloads attempt restoration and keep the previous saved request.
    /// Same-settings ensure calls preserve it. Registry Live fields (reasoning
    /// budget and sampling) update without reload when applyToLoaded is true,
    /// including removing overrides to return to config defaults.
    /// Missing files start/join/queue an async download and return ModelDownloading;
    /// that accepted request survives download failure for deterministic retry.
    /// Other failures/refusals preserve the previous request. Standalone downloadModel
    /// does not replace load settings. Requested context survives fit clamping.
    /// @return Success, ModelDownloading or an error (including ModelLocked/ServerOverloaded).
    ErrorCode loadModel(
        const std::string &model,
        const std::string &variant="",
        int contextSize=0,
        const RuntimeOptions &optionsOverride=RuntimeOptions{},
        const std::vector<int> &targetDevices={},
        bool applyToLoaded=false);

    /// Forget replay settings after a successful config deletion.
    void forgetLoadConfiguration(const std::string &model);
    /// Forget replay settings if a file of the recorded variant was deleted.
    /// Filenames are relative to the model directory; an empty list is a no-op.
    void forgetLoadConfigurationForFiles(const std::string &model, const std::vector<std::string> &deletedFiles);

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
    /// Borrowers return ServerOverloaded: retry after requests finish. Refusal
    /// preserves the load and settings; it never schedules a future unload.
    ErrorCode unloadModel(const std::string &model);

    /// Destructive management transactions. Lock order: load -> runtime ->
    /// storage (files only) -> ModelManager. No storage-to-runtime callbacks.
    /// Refuse Loading/downloading, leased or locked affected loads before any
    /// mutation. Idle pinned/Ready loads are fully freed, never just demoted.
    /// Concurrent acquisitions/loads cannot cross removal or replay invalidation.
    ErrorCode removeModelConfig(const std::string &model, const std::string &overridePath="");
    ErrorCode deleteModelFiles(const std::string &model, const std::string &variant,
        int64_t &freedBytes);
    /// Automated storage cleanup holds runtime exclusion through removal and
    /// skips every retained load's backing files, including aliases/drafts.
    int64_t cleanupStorage();

    /// Pin a model to keep it in RAM for quick reload after VRAM eviction.
    ErrorCode pinModel(const std::string &model);

    /// Unpin a model, allowing LRU eviction from RAM.
    ErrorCode unpinModel(const std::string &model);

    /// Lock a loaded (or loading) model: unload, eviction, swaps and reloads
    /// with new settings are refused with ModelLocked until it is unlocked,
    /// and a model that does not fit on the GPU beside it fails to load
    /// with ModelLocked rather than falling back to the CPU.
    ErrorCode lockModel(const std::string &model);

    /// Unlock a locked model.
    ErrorCode unlockModel(const std::string &model);

    /// The models that can serve a request now: the loaded ones, as GET /v1/models lists them.
    std::vector<std::string> getAvailableModels() const;

    /// VRAM may still come back to the GPUs for a few seconds, from a process
    /// that just ended: until then a load that does not fit tries again before
    /// it fails or takes a smaller context. Freeing a model does this itself.
    void expectVramReturn();

    /// Whether a load blocked by a lock: \p fit is the load's fit, \p hasGpus
    /// whether the host has GPUs, \p forcedOntoDevices whether the load was
    /// placed on named devices the estimate rejected.  A load that fails the
    /// fit, or would fall back to the CPU though its options ask for the GPU,
    /// is blocked.
    static bool lockBlocksLoad(const ModelFit &fit, bool hasGpus, bool forcedOntoDevices, const RuntimeOptions &options);

    /// Swap the active model: unload current, load new.
    /// If requests own resources, the latest swap is queued until they release.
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

    /// Whether \p model drafts for a model that is loaded, ready or downloading
    /// (its runtime_options.speculative.draft_model, with type draft).
    bool isDraftModelInUse(const std::string &model) const;

    /// The runtime options active for a loaded model (its config merged with
    /// the load call's); empty when it is not loaded.
    RuntimeOptions getActiveOptions(const std::string &model) const;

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

    /// Shared host session-snapshot allowance in bytes, default 0 (off).
    /// Applies immediately to existing and future engines; independent of Ready weights.
    void setSessionCacheRamCap(size_t bytes);

    /// Thread-safe runtime-wide cache snapshot. Counters last until reset();
    /// unloading individual engines releases their entries without resetting counters.
    SessionCache::Snapshot getSessionCacheSnapshot() const;

    /// Set the default backend priority used when a model config does not
    /// specify its own backend_priority.  E.g. ["vulkan"] to force Vulkan
    /// on systems where ROCm is unstable.
    void setDefaultBackendPriority(const std::vector<std::string> &priority);

    /// Get the current default backend priority.
    std::vector<std::string> getDefaultBackendPriority() const;

    /// Evict least-recently-used non-pinned models to free VRAM.
    /// When gpuIndex >= 0, only considers models on that specific GPU.
    void evictIfNeeded(int requiredVramMb, int gpuIndex=-1);

    /// Legacy split accounting. Never grants permission to borrow backend
    /// handles: use acquireModel before reading them. Production llama requests
    /// use executionStarted/Finished only at slot/exclusive execution boundaries.
    void beginInference(const std::string &model);

    /// Mark inference as completed; notify the asynchronous swap worker.
    void endInference(const std::string &model);

    /// The GPU lock: each model's SlotEngine holds it for a step, so different
    /// models take turns on the GPU; one model's requests share its steps.
    std::timed_mutex &getInferenceMutex() { return m_inferenceMutex; }

    /// Check if any inference is currently active.
    bool isInferenceActive() const;

    /// Check if inference is active on a specific model.
    bool isInferenceActive(const std::string &model) const;

    /// Get the number of requests currently running inference.
    int getActiveInferenceCount() const;

    /// Borrowed backend getters below require a ModelLease for this exact load.
    /// Advisory work uses ResidentRead's fields, without calling locking getters.
    /// Copies/shared_ptrs alone do not protect backend lifetime. Metadata snapshots
    /// grant no backend access.
    /// Get the llama_model handle for a loaded local model.
    /// Returns nullptr if not loaded or not a local model.
    llama_model *getLlamaModel(const std::string &model) const;

    /// The engine that owns a loaded local model's llama_context and runs its
    /// generations; nullptr if not loaded or not a local model.
    std::shared_ptr<SlotEngine> getSlotEngine(const std::string &model) const;

    /// A loaded local model's LoRA adapters with their current scales;
    /// nullopt when it is not loaded.
    std::optional<std::vector<LoadedLora>> getLoraAdapters(const std::string &model) const;

    /// Sets a loaded model's adapter scales, the ones its requests get unless
    /// they give their own; adapters \p scales leaves out get 0 (llama-server's
    /// POST /lora-adapters).  They hold until the model unloads.  Returns
    /// ModelNotLoaded or InvalidRequest (an unknown id, non-finite scale or
    /// scale outside the inclusive float range) with \p error. Negative and
    /// fractional scales are allowed; invalid updates leave all scales unchanged.
    ErrorCode setLoraScales(const std::string &model, const std::vector<LoraRequest> &scales, std::string &error);

    /// The chat template of a loaded model, which renders its prompts and
    /// parses its replies; nullptr unless the model is loaded.
    std::shared_ptr<ChatFormat> getChatFormat(const std::string &model) const;

    /// The projector (libmtmd) context of a loaded vision model; nullptr
    /// unless the model is loaded and its variant has an mmproj.
    mtmd_context *getMtmdContext(const std::string &model) const;

    /// A copy of the KV-cache token record of a loaded model's first slot
    /// (nullopt if not loaded): SlotEngine::kvRecord(0).  It mirrors the
    /// tokens decoded into the slot's KV cells so cache_prompt requests can
    /// reuse the common prefix; an image's positions hold ids derived from its
    /// hash (MultimodalPrompt).
    std::optional<std::vector<int32_t>> kvCacheTokens(const std::string &model) const;

    /// Get the ModelInfo for a loaded model.
    std::optional<ModelInfo> getLoadedModelInfo(const std::string &model) const;

    /// Get detailed information about the most recent model load failure.
    /// Cleared at the start of each loadModel() call.
    LoadErrorDetail getLastLoadError() const;

    /// Parse per-device buffer allocations from llama.cpp log output.
    /// Public so tests can feed it captured llama.cpp log text.
    void parseDeviceAllocations(LoadedModel &entry, const std::string &logOutput);

    /// Analyze captured llama.cpp log to classify the failure reason.
    /// Public so tests can feed it captured llama.cpp log text.
    LoadErrorDetail classifyLoadFailure(
        const std::string &llamaLog,
        const std::string &model,
        const std::string &filePath,
        int contextSize) const;

    /// Called from the llama.cpp log callback to append captured text.
    /// Public so the C-style callback can reach it; not intended for external use.
    void appendLlamaLog(const char *text);

    /// Get the VRAM currently committed to loaded models on a specific GPU (MB).
    int getCommittedVramMb(int gpuIndex) const;

    /// Get the estimated free VRAM on a specific GPU accounting for loaded models (MB).
    int getEstimatedFreeVramMb(int gpuIndex) const;

private:
    friend class ModelRuntimeTest;
    friend struct SchedulingTestAccess;
    struct SwapRequest;
    struct LoadRequest {
        std::string variant; // empty retains automatic variant selection
        int contextSize=0; // requested, before fitting; 0 retains config/native defaults
        RuntimeOptions optionsOverride;
        std::vector<int> targetDevices; // empty retains automatic placement
        std::string selectedVariant;
        std::vector<std::string> selectedFiles;
        bool awaitingDownload=false; // finish the accepted variant before auto-selecting again
    };

    /// Save an accepted request and the files of its selected variant. Caller holds m_mutex.
    void rememberLoadRequestLocked(const std::string &model, const LoadRequest &request,
        const std::string &selectedVariant, bool awaitingDownload);

    ModelRuntime();
    ~ModelRuntime();

    ModelRuntime(const ModelRuntime &)=delete;
    ModelRuntime &operator=(const ModelRuntime &)=delete;

    void releaseModelLease(const std::string &model, uint64_t loadId);
    /// Caller holds m_mutex. Includes legacy execution protection until migration.
    bool modelBusyLocked(const LoadedModel &entry) const;
    ErrorCode removalConflictLocked(const LoadedModel &entry) const;
    void releaseForRemovalLocked(LoadedModel &entry);
    int64_t cleanupStorageLocked();
    bool anyModelBusyLocked() const;
    bool anyModelLeasedLocked() const;
    void swapWorkerLoop();
    ErrorCode swapModelLocked(std::unique_lock<std::mutex> &lock, const SwapRequest &request);
    ErrorCode loadModelRequestLocked(std::unique_lock<std::mutex> &lock,
        const std::string &model, const std::string &variant, int contextSize,
        const RuntimeOptions &optionsOverride, const std::vector<int> &targetDevices, bool applyToLoaded);
    /// Wake queued downloads and join every download thread.
    void stopDownloadThreads();

    /// Select the best variant for a model given current hardware.
    std::string selectBestVariant(const ModelInfo &model) const;

    /// Current hardware with the VRAM of evictable models (loaded, unpinned,
    /// idle) counted as free, so a load can plan around models it may evict.
    /// Caller must hold m_mutex.
    SystemInfo hardwareWithReclaimableVramLocked() const;
    void addReclaimableVramLocked(SystemInfo &hardware) const;

    /// The resident locked models other than \p except.  Caller must hold m_mutex.
    std::vector<std::string> lockedModelsLocked(const std::string &except) const;

    /// getAvailableModels without taking m_mutex.  Caller must hold it.
    std::vector<std::string> availableModelsLocked() const;
    /// The draft model of speculative type draft: another llama config entry
    /// and the variant that drafts.
    struct DraftModel {
        ModelInfo info;
        ModelVariant variant;
    };

    /// The draft model \p options' speculative block names for \p model:
    /// draft_model's config and draft_variant (unset: its best variant).
    /// Success with \p draft unset when the options use no draft model;
    /// ModelLoadError with m_lastLoadError for a missing or unusable one.
    ErrorCode resolveDraftModel(const std::string &model, const RuntimeOptions &options, std::optional<DraftModel> &draft);

    /// Execute a pending swap (called when inference completes).
    void drainPendingSwaps();

    /// Calculate ready-tier RAM usage across all Ready models.
    int calculateReadyRamUsage() const;

    /// Evict LRU non-pinned Ready models to stay within RAM budget.
    void evictReadyModels();
    /// Allocation-time eviction; caller already holds m_mutex.
    void evictIfNeededLocked(int requiredVramMb, int gpuIndex);

    /// Initialize the llama.cpp backend (called once on first local model load).
    void initLlamaBackend();

    /// Resolve the effective backend priority for a model, applying layered
    /// rules: (1) model config, (2) architecture rule from config repo matched
    /// against GPU name, (3) server default.  Disabled backends from all layers
    /// are removed from the result.
    std::vector<std::string> resolveBackendPriority(const ModelInfo &model) const;

    /// Tear down and reinitialize the llama.cpp backend.
    /// Used to recover from Vulkan device-lost errors.
    bool reinitLlamaBackend();

    /// Load a GGUF file into llama.cpp.
    /// @param contextSize      Requested context (0 = use model's native training context).
    /// @param maxHardwareContext  Hardware-fit limit (0 = no limit).
    /// @param options           Resolved runtime options to apply.
    /// @param backendPriority   Ordered backend preference (e.g. ["vulkan","rocm"]).
    ///                          Empty = use all available backends (default).
    /// @param mmprojPath        The variant's projector, loaded beside the model; empty: none.
    /// @param loraAdapters      The model's LoRA adapters, loaded with it from the models dir.
    /// @param draft             The draft model of speculative type draft, loaded beside it; null: none.
    ErrorCode loadLlamaModel(
        const std::string &model,
        const std::string &filePath,
        int contextSize,
        const std::vector<int> &gpuIndices,
        int maxHardwareContext=0,
        const RuntimeOptions &options=RuntimeOptions{},
        const std::vector<std::string> &backendPriority={},
        const std::string &mmprojPath="",
        const std::vector<LoraAdapterConfig> &loraAdapters={},
        const DraftModel *draft=nullptr);

    /// Free llama.cpp resources for a model.
    /// Caller holds m_mutex, excluding ResidentRead through teardown and stop/join.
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
        bool applyToLoaded=false,
        const LoadRequest *request=nullptr);

    /// Whether a load request asks for something the loaded entry does not have.
    static bool loadRequestDiffers(const LoadedModel &entry, const std::string &variant, int contextSize,
        const RuntimeOptions &optionsOverride, const std::vector<int> &targetDevices, bool applyToLoaded);
    /// Download a model file synchronously.
    /// @return true on success, false on failure.
    bool downloadModelFile(
        const std::string &url,
        const std::string &filePath,
        const std::string &sha256,
        const std::string &modelName,
        const std::string &variant,
        const DownloadSpan &span={});

    /// Snapshot of every model's state, for handing to StorageManager.
    /// Caller must hold m_mutex; reads m_models directly so it never re-enters
    /// the mutex — which is exactly what StorageManager cleanup used to do via
    /// getModelState(), deadlocking loadModel() against itself.
    RuntimeStateMap snapshotRuntimeStateLocked() const;

    std::map<std::string, LoadedModel> m_models;
    std::map<std::string, LoadRequest> m_loadRequests; // independent of allocations; protected by m_mutex
    mutable std::mutex m_mutex;
    std::mutex m_loadMutex; // one load at a time; taken before m_mutex
    uint64_t m_nextLoadId=1;
    std::condition_variable m_lifetimeCv;
    std::thread m_swapWorker;
    bool m_stopSwapWorker=false;
    bool m_swapDraining=false;
    mutable std::timed_mutex m_inferenceMutex; // the GPU lock, held for each engine step
    mutable std::mutex m_activeInferenceMutex; // protects m_activeInference
    std::string m_modelsDir="/models/";
    int m_readyRamBudgetMb=0;
    std::shared_ptr<SessionCache> m_sessionCache=std::make_shared<SessionCache>();
    std::vector<std::string> m_defaultBackendPriority;
    std::map<std::string, int> m_activeInference; // models currently running inference → their running requests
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
    void launchDownloadLocked(const std::string &model, const std::string &variant, const ModelInfo &info,
        const RuntimeOptions &options, std::optional<DraftModel> draft);

    /// downloadModel() body; caller holds m_mutex.
    ErrorCode downloadModelLocked(const std::string &model, const std::string &variant);

    /// Start the next queued variant download for a model; caller holds m_mutex.
    void startQueuedDownloadLocked(const std::string &model);

    /// Internal: run a background download for a model, and for its \p draft
    /// model's files after it.  Respects the concurrent download semaphore and
    /// registers files with StorageManager on success.  Called on a detached
    /// background thread.
    void runBackgroundDownload(
        const std::string &model,
        const std::string &variant,
        const ModelInfo &info,
        std::optional<DraftModel> draft=std::nullopt);

    /// Downloads the files of \p variant of \p info that are not on disk;
    /// false when one fails.
    bool downloadMissingFiles(const ModelInfo &info, const ModelVariant &variant);

    /// Registers the files of \p variant of \p info with StorageManager.
    void registerVariantFiles(const ModelInfo &info, const ModelVariant &variant);

    /// Whether a file of \p variant that has a URL is not on disk.
    bool missingFiles(const ModelInfo &info, const ModelVariant &variant) const;

    /// Last load error detail (set in loadLlamaModel, cleared in loadModel).
    LoadErrorDetail m_lastLoadError;
    static constexpr std::chrono::seconds VramReturnTime{15};
    std::chrono::steady_clock::time_point m_vramReturnsUntil;

    /// Buffer for capturing llama.cpp log output during model load.
    std::ostringstream m_llamaLogCapture;
    bool m_capturingLlamaLog=false;

    /// Install/remove the llama.cpp log callback that routes to m_llamaLogCapture.
    void beginLlamaLogCapture();
    void endLlamaLogCapture();

};

} // namespace arbiterAI

#endif//_ARBITERAI_MODELRUNTIME_H_
