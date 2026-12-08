#ifndef _arbiterAI_modelDownloader_h_
#define _arbiterAI_modelDownloader_h_

#include "arbiterAI/modelManager.h"
#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/fileVerifier.h"

#include <string>
#include <future>
#include <optional>
#include <nlohmann/json.hpp>
#include <memory>
#include <functional>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>

namespace arbiterAI
{

/**
 * @brief Progress callback for model downloads
 * @param bytesDownloaded Current bytes downloaded
 * @param totalBytes Total file size (0 if unknown)
 * @param percentComplete Percentage complete (0-100)
 */
using DownloadProgressCallback = std::function<void(int64_t bytesDownloaded, 
                                                      int64_t totalBytes, 
                                                      float percentComplete)>;

/**
 * @struct DownloadSpan
 * @brief Where one file sits in a download of several (a variant's shards and
 * projector), so its progress is reported as the whole download's
 */
struct DownloadSpan {
    int64_t bytesBefore=0;      // bytes of the files already downloaded
    int64_t bytesAfter=0;       // expected bytes of the files still to come

    int64_t totalBytes(int64_t fileTotal) const;
    float percent(int64_t fileNow, int64_t fileTotal) const;
};

/**
 * @struct ActiveDownload
 * @brief Tracks the state of an active download
 */
struct ActiveDownload {
    std::atomic<int64_t> bytesDownloaded{0};
    std::atomic<int64_t> totalBytes{0};
    std::atomic<float> percentComplete{0.0f};
    std::atomic<DownloadStatus> status{DownloadStatus::NotStarted};
    std::atomic<bool> cancelled{false};
    std::atomic<int> connections{1};   ///< Parallel connections in use
    std::atomic<int64_t> fileTotalBytes{0}; ///< This file's size; totalBytes spans every file
    DownloadSpan span;
    std::string error;
    std::string modelName;
    std::string variant;

    // Speed tracking (guarded by speedMutex)
    mutable std::mutex speedMutex;
    std::deque<std::pair<std::chrono::steady_clock::time_point, int64_t>> speedSamples;
    std::chrono::steady_clock::time_point startTime;
    std::chrono::steady_clock::time_point lastSampleTime;
};

/**
 * @struct DownloadProgressSnapshot
 * @brief Point-in-time snapshot of a download's progress including speed and ETA
 */
struct DownloadProgressSnapshot {
    int64_t bytesDownloaded=0;
    int64_t totalBytes=0;
    float percentComplete=0.0f;
    double speedMbps=0.0;       // rolling average MB/s
    int etaSeconds=0;           // estimated time remaining
    std::string modelName;
    std::string variant;
};


/**
 * @class ModelDownloader
 * @brief Downloads and verifies model files
 *
 * Features:
 * - Asynchronous downloading
 * - Progress tracking via callbacks
 * - SHA256 verification
 * - Resume capability for interrupted downloads
 * - Caching of downloaded configs
 */
class ModelDownloader
{
public:
    ModelDownloader(std::shared_ptr<IFileVerifier> fileVerifier = std::make_shared<FileVerifier>());

    /**
     * @brief Download a model file asynchronously
     * @param downloadUrl URL to download from
     * @param filePath Local path to save the file
     * @param fileHash Expected SHA256 hash (optional)
     * @param minClientVersion Minimum client version requirement
     * @param maxClientVersion Maximum client version requirement
     * @return Future that resolves to true on success
     */
    std::future<bool> downloadModel(const std::string &downloadUrl, 
                                     const std::string &filePath, 
                                     const std::optional<std::string> &fileHash, 
                                     const std::optional<std::string> &minClientVersion = std::nullopt, 
                                     const std::optional<std::string> &maxClientVersion = std::nullopt);

    /**
     * @brief Download a model with progress tracking
     * @param downloadUrl URL to download from
     * @param filePath Local path to save the file
     * @param fileHash Expected SHA256 hash (optional)
     * @param progressCallback Callback for progress updates
     * @param modelName Name for tracking in active downloads
     * @param variant Quantization variant name for tracking
     * @param span The file's place in a download of several files
     * @return Future that resolves to true on success
     */
    std::future<bool> downloadModelWithProgress(const std::string &downloadUrl,
                                                  const std::string &filePath,
                                                  const std::optional<std::string> &fileHash,
                                                  DownloadProgressCallback progressCallback,
                                                  const std::string &modelName = "",
                                                  const std::string &variant = "",
                                                  const DownloadSpan &span = {});

    /**
     * @brief Cancel an in-flight download
     *
     * Signals the transfer threads to abort; the partial file is removed by the
     * download itself as it unwinds.  Returns false if no download is active
     * for that model.
     * @param modelName Name of the model
     */
    bool cancelDownload(const std::string &modelName);

    /**
     * @brief Set how many parallel connections a single large download may use
     *
     * Servers commonly throttle per-connection, so ranged parallel transfers are
     * substantially faster than one stream. 1 disables parallel downloading.
     * Default 8.
     */
    void setMaxConnectionsPerDownload(int connections);

    /// Get the parallel connection limit for a single download.
    int getMaxConnectionsPerDownload() const { return m_maxConnectionsPerDownload; }

    /**
     * @brief Get the current download state for a model
     * @param modelName Name of the model
     * @return Active download state, or nullptr if not downloading
     */
    std::shared_ptr<ActiveDownload> getDownloadState(const std::string &modelName);

    /**
     * @brief Get a progress snapshot with speed and ETA for a model
     * @param modelName Name of the model
     * @return Snapshot with speed/ETA, or nullopt if not downloading
     */
    std::optional<DownloadProgressSnapshot> getProgressSnapshot(const std::string &modelName);

    /**
     * @brief Get progress snapshots for all active downloads
     * @return Vector of snapshots for all in-progress or pending downloads
     */
    std::vector<DownloadProgressSnapshot> getActiveSnapshots();

    /**
     * @brief Check if a download can be resumed
     * @param filePath Path to the partial file
     * @return Number of bytes already downloaded, or 0 if no partial file
     */
    int64_t getPartialDownloadSize(const std::string &filePath);

    // GitHub API functions
    std::future<std::optional<nlohmann::json>> downloadConfigFromRepo(const std::string &repoOwner, 
                                                                        const std::string &repoName, 
                                                                        const std::string &configPath, 
                                                                        const std::optional<std::string> &ref = std::nullopt);
    std::optional<nlohmann::json> parseConfigFromJSON(const std::string &jsonContent);

private:
    std::string getCachePath(const std::string &key);
    std::optional<nlohmann::json> loadFromCache(const std::string &key);
    void saveToCache(const std::string &key, const nlohmann::json &config);
    DownloadProgressSnapshot buildSnapshot(const std::shared_ptr<ActiveDownload> &download);

    /// Update byte counters, percent, speed samples and the caller's progress
    /// callback.  Rate-limits speed sampling so a fast transfer doesn't flood
    /// the sample deque.
    void recordProgress(const std::shared_ptr<ActiveDownload> &download,
        int64_t fileBytes, int64_t fileTotalBytes,
        const DownloadProgressCallback &progressCallback);

    /// Probe a URL for its size and whether it supports range requests.
    /// Returns false if the probe failed (caller falls back to a single stream).
    bool probeDownload(const std::string &url, int64_t &sizeOut, bool &acceptsRangesOut);

    /// Fetch a byte range into an already-sized file at the matching offset.
    bool downloadRange(const std::string &url, const std::string &filePath,
        int64_t start, int64_t end,
        const std::shared_ptr<ActiveDownload> &download,
        std::atomic<int64_t> &totalDownloaded,
        const DownloadProgressCallback &progressCallback,
        std::string &errorOut);

    std::filesystem::path m_cacheDir;
    std::shared_ptr<IFileVerifier> m_fileVerifier;
    
    // Track active downloads
    std::map<std::string, std::shared_ptr<ActiveDownload>> m_activeDownloads;
    std::mutex m_downloadsMutex;

    /// Parallel connections for a single large download (see setMaxConnectionsPerDownload).
    int m_maxConnectionsPerDownload=8;

    /// Files smaller than this stay on a single connection — the extra
    /// round-trips aren't worth it.
    static constexpr int64_t kParallelThresholdBytes=64*1024*1024;
};

} // namespace arbiterAI

#endif // _arbiterAI_modelDownloader_h_