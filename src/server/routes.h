#ifndef _ARBITERAI_SERVER_ROUTES_H_
#define _ARBITERAI_SERVER_ROUTES_H_

#include <httplib.h>

namespace arbiterAI
{
namespace server
{

/// Register all route handlers on the given HTTP server.
void registerRoutes(httplib::Server &server);

/// Set the main server configuration JSON path for persisted dashboard updates.
void setServerConfigPath(const std::string &path);

/// Set the override path for persisting runtime model configs.
void setOverridePath(const std::string &path);

// ========== Chat Completions (OpenAI-compatible) ==========

void handleChatCompletions(const httplib::Request &req, httplib::Response &res);
void handleListModelsV1(const httplib::Request &req, httplib::Response &res);
void handleGetModelV1(const httplib::Request &req, httplib::Response &res);

// ========== Embeddings (OpenAI-compatible) ==========

void handleEmbeddings(const httplib::Request &req, httplib::Response &res);

// ========== Multimodal: Audio / Image (OpenAI-compatible) ==========

void handleAudioTranscriptions(const httplib::Request &req, httplib::Response &res);
void handleAudioEmbeddings(const httplib::Request &req, httplib::Response &res);
void handleAudioClassify(const httplib::Request &req, httplib::Response &res);
void handleAudioSpeech(const httplib::Request &req, httplib::Response &res);
void handleImageGenerations(const httplib::Request &req, httplib::Response &res);

// ========== Health ==========

void handleHealth(const httplib::Request &req, httplib::Response &res);

// ========== Version ==========

void handleGetVersion(const httplib::Request &req, httplib::Response &res);

// ========== Server Config ==========

void handleGetServerConfig(const httplib::Request &req, httplib::Response &res);
void handleSetServerConfig(const httplib::Request &req, httplib::Response &res);
void handleGetStartupOptions(const httplib::Request &req, httplib::Response &res);

// ========== Model Management ==========

void handleGetModels(const httplib::Request &req, httplib::Response &res);
void handleGetLoadedModels(const httplib::Request &req, httplib::Response &res);
void handleLoadModel(const httplib::Request &req, httplib::Response &res);
void handleUnloadModel(const httplib::Request &req, httplib::Response &res);
void handlePinModel(const httplib::Request &req, httplib::Response &res);
void handleUnpinModel(const httplib::Request &req, httplib::Response &res);
void handleDownloadModel(const httplib::Request &req, httplib::Response &res);
void handleGetDownloadStatus(const httplib::Request &req, httplib::Response &res);
void handleCancelDownload(const httplib::Request &req, httplib::Response &res);

// ========== Model Config Injection ==========

void handleAddModelConfig(const httplib::Request &req, httplib::Response &res);
void handleInspectHuggingFace(const httplib::Request &req, httplib::Response &res);
void handleAddHuggingFace(const httplib::Request &req, httplib::Response &res);
void handleUpdateModelConfig(const httplib::Request &req, httplib::Response &res);
void handleGetModelConfig(const httplib::Request &req, httplib::Response &res);
void handleDeleteModelConfig(const httplib::Request &req, httplib::Response &res);

// ========== Telemetry ==========

void handleGetStats(const httplib::Request &req, httplib::Response &res);
void handleGetStatsHistory(const httplib::Request &req, httplib::Response &res);
void handleGetStatsSwaps(const httplib::Request &req, httplib::Response &res);
void handleGetHardware(const httplib::Request &req, httplib::Response &res);
void handleSetVramOverride(const httplib::Request &req, httplib::Response &res);
void handleClearVramOverride(const httplib::Request &req, httplib::Response &res);

// ========== Runtime Options ==========

void handleGetRuntimeOptions(const httplib::Request &req, httplib::Response &res);

// ========== Logs ==========

void handleGetLogs(const httplib::Request &req, httplib::Response &res);

// ========== Storage Management ==========

void handleGetStorage(const httplib::Request &req, httplib::Response &res);
void handleGetStorageModels(const httplib::Request &req, httplib::Response &res);
void handleGetStorageModel(const httplib::Request &req, httplib::Response &res);
void handleGetStorageModelVariant(const httplib::Request &req, httplib::Response &res);
void handleSetStorageLimit(const httplib::Request &req, httplib::Response &res);
void handleDeleteModelFiles(const httplib::Request &req, httplib::Response &res);
void handleSetHotReady(const httplib::Request &req, httplib::Response &res);
void handleClearHotReady(const httplib::Request &req, httplib::Response &res);
void handleSetProtected(const httplib::Request &req, httplib::Response &res);
void handleClearProtected(const httplib::Request &req, httplib::Response &res);
void handleGetCleanupPreview(const httplib::Request &req, httplib::Response &res);
void handleRunCleanup(const httplib::Request &req, httplib::Response &res);
void handleGetCleanupConfig(const httplib::Request &req, httplib::Response &res);
void handleSetCleanupConfig(const httplib::Request &req, httplib::Response &res);
void handleGetActiveDownloads(const httplib::Request &req, httplib::Response &res);

// ========== Dashboard ==========

void handleDashboard(const httplib::Request &req, httplib::Response &res);
void handleDashboardConfig(const httplib::Request &req, httplib::Response &res);
void handleDashboardStorage(const httplib::Request &req, httplib::Response &res);

} // namespace server
} // namespace arbiterAI

#endif//_ARBITERAI_SERVER_ROUTES_H_
