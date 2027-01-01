#ifndef _ARBITERAI_STORAGEMANAGER_H_
#define _ARBITERAI_STORAGEMANAGER_H_

#include <string>
#include <vector>
#include <optional>
#include <filesystem>
#include <mutex>
#include <chrono>
#include <thread>
#include <atomic>
#include <unordered_set>
#include <unordered_map>

namespace arbiterAI
{

struct StorageInfo {
    std::filesystem::path modelsDirectory;
    int64_t totalDiskBytes=0;           // partition total
    int64_t freeDiskBytes=0;            // partition free
    int64_t usedByModelsBytes=0;        // sum of all tracked model files
    int64_t storageLimitBytes=0;        // configured limit (0 = use all free)
    int64_t availableForModelsBytes=0;  // min(freeDisk, limit - usedByModels)
    int modelCount=0;
    bool cleanupEnabled=true;
};

struct DownloadedModelFile {
    std::string modelName;
    std::string variant;             // quantization (e.g., "Q4_K_M")
    std::string filename;            // primary filename (first shard / single file)
    std::vector<std::string> additionalFiles; // extra shard filenames for split GGUF models
    std::filesystem::path filePath;
    int64_t fileSizeBytes=0;
    std::chrono::system_clock::time_point downloadedAt;
    std::chrono::system_clock::time_point lastUsedAt;
    int usageCount=0;                // number of inference requests served
    bool hotReady=false;             // keep weights in RAM for quick VRAM reload
    bool isProtected=false;          // protected from deletion (manual and automated)
    std::string runtimeState;        // cross-referenced from ModelRuntime
};

struct CleanupPolicy {
    bool enabled=true;
    std::chrono::hours maxAge{30*24};              // 30 days
    std::chrono::hours checkInterval{24};          // run every 24 hours
    double targetFreePercent=20.0;                 // try to keep 20% free
    bool respectHotReady=true;                     // never delete hot_ready variants
    bool respectProtected=true;                    // never delete protected variants
};

struct CleanupCandidate {
    std::string modelName;
    std::string variant;
    std::string filename;
    int64_t fileSizeBytes=0;
    std::chrono::system_clock::time_point lastUsedAt;
    int usageCount=0;
};

/// One model's state as seen by ModelRuntime.
///
/// StorageManager must never call into ModelRuntime while holding its own
/// mutex. Runtime may take storage's mutex after its own; storage snapshots
/// therefore capture runtime state before taking the storage mutex.
struct RuntimeModelState {
    std::string variant;
    std::string state;   // "Loaded" / "Ready" / "Downloading" / "Unloading" / "Unloaded"
    bool busy=false;     // Loaded, Ready or Downloading — never a cleanup candidate
};

/// Snapshot of ModelRuntime state keyed by model name.
using RuntimeStateMap=std::unordered_map<std::string, RuntimeModelState>;

class StorageManager {
public:
    static StorageManager &instance();
    static void reset(); // For testing

    /// Initialize with the models directory path.
    void initialize(const std::filesystem::path &modelsDir);

    /// Get the configured models directory (where downloaded weights live).
    std::filesystem::path getModelsDir() const { return m_modelsDir; }

    /// Shut down the background flush/cleanup timers.
    void shutdown();

    /// Set the storage limit in bytes. 0 = use all free disk space.
    void setStorageLimit(int64_t limitBytes);

    /// Get the current storage limit.
    int64_t getStorageLimit() const;

    /// Get a snapshot of current storage usage.
    StorageInfo getStorageInfo() const;

    /// Check if a download of the given size can proceed.
    /// @return true if enough space, false otherwise.
    bool canDownload(int64_t fileSizeBytes) const;

    /// Get the list of all downloaded model files with usage stats.
    std::vector<DownloadedModelFile> getDownloadedModels() const;

    /// Register a completed download (updates inventory).
    /// @param additionalFiles Extra shard filenames for split GGUF models (empty for single-file).
    void registerDownload(const std::string &modelName,
        const std::string &variant,
        const std::string &filename,
        int64_t fileSizeBytes,
        const std::vector<std::string> &additionalFiles={});

    /// Record a model usage event (inference served).
    void recordUsage(const std::string &modelName, const std::string &variant);

    /// Delete a downloaded model file from disk.
    /// Fails if the variant is hot ready or protected (must clear flags first).
    /// With local-model support, coordinates removal with ModelRuntime; busy
    /// loads refuse without mutation. Use ModelRuntime::deleteModelFiles for
    /// the retryable error code. Idle retained resources are fully released.
    /// @param modelName Model name.
    /// @param variant Specific variant to delete. If empty, deletes all variants of the model.
    /// @param freedBytes [out] Total bytes freed.
    /// @return true if deleted, false if file not found, deletion failed, or guarded.
    bool deleteModelFile(const std::string &modelName, const std::string &variant,
        int64_t &freedBytes);

    /// Set/clear hot ready on a variant (keep weights in RAM for quick VRAM reload).
    /// @return true if the variant was found, false otherwise.
    bool setHotReady(const std::string &modelName, const std::string &variant, bool enabled);

    /// Set/clear protected on a variant (prevent deletion, manual or automated).
    /// @return true if the variant was found, false otherwise.
    bool setProtected(const std::string &modelName, const std::string &variant, bool enabled);

    /// Get the storage stats for a specific model (all variants).
    std::vector<DownloadedModelFile> getModelStats(const std::string &modelName) const;

    /// Get the storage stats for a specific model variant.
    std::optional<DownloadedModelFile> getVariantStats(
        const std::string &modelName, const std::string &variant) const;

    /// Check if a variant is guarded (hot ready or protected).
    /// @return true if either flag is set, false otherwise.
    bool isGuarded(const std::string &modelName, const std::string &variant) const;

    /// Flush usage stats to disk (called periodically and on shutdown).
    void flush();

    /// Scan the models directory for GGUF files not yet in the inventory.
    void scanModelsDirectory();

    // ========== Cleanup ==========

    /// Set the cleanup policy.
    void setCleanupPolicy(const CleanupPolicy &policy);

    /// Get the current cleanup policy.
    CleanupPolicy getCleanupPolicy() const;

    /// Preview what automated cleanup would delete (without deleting anything).
    std::vector<CleanupCandidate> previewCleanup() const;

    /// Run cleanup: remove stale, unguarded, unloaded variants.
    ///
    /// With local-model support, holds runtime exclusion through deletion.
    /// @return Total bytes freed.
    int64_t runCleanup();

    /// Overload for callers that already hold ModelRuntime's lock.
    ///
    /// ModelRuntime::loadModel/downloadModel invoke cleanup while holding their
    /// own mutex; they must pass the snapshot they can read directly instead of
    /// letting cleanup call back into ModelRuntime, which would re-enter that
    /// same non-recursive mutex and self-deadlock.
    /// @param runtimeStates Runtime state snapshot; busy models are never deleted.
    /// @return Total bytes freed.
    int64_t runCleanup(const RuntimeStateMap &runtimeStates);

    /// Capture ModelRuntime's current view of every model.
    /// Takes ModelRuntime's lock, so it must only be called when m_mutex is
    /// NOT held.
    static RuntimeStateMap snapshotRuntimeState();

private:
    friend class ModelRuntime;
    // Runtime removal holds load -> runtime -> storage locks. These helpers
    // never call runtime; ordinary storage callers still use the public wrapper.
    bool deleteModelFileLocked(const std::string &modelName, const std::string &variant,
        int64_t &freedBytes);
    int64_t runCleanupLocked(const RuntimeStateMap &runtimeStates);
    StorageManager()=default;
    ~StorageManager();

    StorageManager(const StorageManager &)=delete;
    StorageManager &operator=(const StorageManager &)=delete;

    struct ModelFileEntry {
        std::string modelName;
        std::string variant;
        std::string filename;
        std::vector<std::string> additionalFiles; // extra shard filenames for split GGUF
        int64_t fileSizeBytes=0;
        std::chrono::system_clock::time_point downloadedAt;
        std::chrono::system_clock::time_point lastUsedAt;
        int usageCount=0;
        bool hotReady=false;
        bool isProtected=false;
    };

    /// Find an entry by model name and variant.
    ModelFileEntry *findEntry(const std::string &modelName, const std::string &variant);
    const ModelFileEntry *findEntry(const std::string &modelName, const std::string &variant) const;

    /// Distinct normalized paths listed by an entry (caller holds m_mutex).
    std::vector<std::filesystem::path> entryFilePaths(const ModelFileEntry &entry) const;

    /// Remaining owner of a normalized path, excluding self (caller holds m_mutex).
    const ModelFileEntry *listedByAnother(const std::filesystem::path &filePath,
        const ModelFileEntry &self) const;

    /// Remove unshared files, counting only successful removals (caller holds m_mutex).
    /// Returns false on filesystem errors so the entry can be retained for retry.
    bool removeEntryFiles(const ModelFileEntry &entry, int64_t &freedBytes);

    void loadUsageData();
    void saveUsageData() const;

    /// Collect cleanup candidates (caller holds m_mutex).
    ///
    /// Pure with respect to other subsystems: the caller supplies the busy-model
    /// set rather than having this query ModelRuntime, which would nest locks.
    /// @param runtimeStates Runtime snapshot; busy models are skipped.
    std::vector<CleanupCandidate> collectCleanupCandidates(
        const RuntimeStateMap &runtimeStates) const;

    /// Convert internal entry to public DownloadedModelFile.
    /// @param runtimeStates Runtime snapshot, for the cross-referenced
    ///        runtimeState field. Supplied by the caller for the same
    ///        lock-ordering reason as collectCleanupCandidates.
    DownloadedModelFile entryToPublic(const ModelFileEntry &entry,
        const RuntimeStateMap &runtimeStates) const;

    /// Start the background flush/cleanup timer.
    void startBackgroundTimer();

    std::filesystem::path m_modelsDir;
    int64_t m_storageLimitBytes=0;

    std::vector<ModelFileEntry> m_entries;
    mutable std::mutex m_mutex;
    bool m_initialized=false;
    bool m_dirty=false; // has unsaved changes

    CleanupPolicy m_cleanupPolicy;

    // Background timer
    std::thread m_timerThread;
    std::atomic<bool> m_timerRunning{false};
};

} // namespace arbiterAI

#endif//_ARBITERAI_STORAGEMANAGER_H_
