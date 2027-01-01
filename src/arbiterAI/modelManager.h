#ifndef _arbiterAI_modelManager_h_
#define _arbiterAI_modelManager_h_

#include <string>
#include <vector>
#include <map>
#include <set>
#include <optional>
#include <filesystem>
#include <mutex>
#include <nlohmann/json.hpp>
#include <nlohmann/json-schema.hpp>

#include "configDownloader.h"
#include "remoteConfigOptions.h"
#include "runtimeOptions.h"

namespace arbiterAI
{

/// The schema_version written to and assumed for model configs.
constexpr const char *MODEL_CONFIG_SCHEMA_VERSION="1.2.0";

class ModelManager; // Forward declaration

struct DownloadMetadata {
    std::string url;
    std::string sha256;
    std::string cachePath;
};

struct HardwareRequirements {
    int minSystemRamMb=0;
    std::string parameterCount;
};

struct ContextScaling {
    int baseContext=4096;
    int maxContext=4096;
    int vramPer1kContextMb=0;
};

struct VariantDownload {
    std::string url;
    std::string sha256;
    std::string filename;
};

struct ModelVariant {
    std::string quantization;
    int fileSizeMb=0;
    int minVramMb=0;
    int recommendedVramMb=0;
    VariantDownload download; // Primary / single-file download (backward compat)
    std::vector<VariantDownload> files; // All shard files (split GGUF). Empty = use download field.
    std::optional<VariantDownload> mmproj; // Multimodal projector (vision encoder) GGUF loaded beside the model
    int mmprojFileSizeMb=0;

    /// Get the model's files (the GGUF shards; not the projector).
    /// Returns files if non-empty, otherwise a 1-element vector from download (if non-empty).
    std::vector<VariantDownload> getAllFiles() const;

    /// Every file the variant downloads: the model's files, then the projector.
    std::vector<VariantDownload> getDownloadFiles() const;

    bool hasMmproj() const;

    /// The expected size of one of getDownloadFiles(): the projector's
    /// file_size_mb, or the variant's file_size_mb shared among its shards.
    int64_t expectedBytes(const VariantDownload &file) const;

    /// file_size_mb plus the projector's.
    int64_t expectedDownloadBytes() const;

    /// Get the primary filename (first shard / single file) used as the llama.cpp load path.
    /// Returns empty string if no download info is configured.
    std::string getPrimaryFilename() const;

    /// Check whether this variant is a split (multi-file) GGUF.
    bool isSplit() const;
};

/// A LoRA adapter of a model (lora_adapters): it belongs to the base model, so
/// every variant downloads and loads it.
struct LoraAdapterConfig {
    std::string name;
    VariantDownload download;
    int fileSizeMb=0;
    double scale=1.0; // the scale requests get unless they give one
};

/// \p adapters as a config's lora_adapters.
nlohmann::json loraAdaptersToJson(const std::vector<LoraAdapterConfig> &adapters);

struct Pricing
{
    double prompt_token_cost=0.0;
    double completion_token_cost=0.0;
    double image_cost=0.0;                     ///< Per generated image (mode: image)
    double audio_input_cost_per_second=0.0;    ///< Per second of transcribed audio (mode: transcription)
    double audio_output_cost_per_character=0.0;///< Per character synthesized (mode: speech)
};

struct LoomBounds {
    int contextTokens=0;
    int maxConcurrency=0;
    int maxQueue=0;
    int maxResidentPackages=0;
    int workers=0;
    int hostMemoryMb=0;
    int deviceMemoryMb=0;
};

struct LoomOptions {
    std::string packagePath;
    std::string cardPath;
    std::string service;
    std::optional<std::string> preset;
    std::string variant;
    std::string programs;
    std::string device;
    LoomBounds bounds;
};

/// Prepared local selection only; this never resolves or downloads assets.
nlohmann::json loomOptionsToJson(const LoomOptions &options);

inline void to_json(nlohmann::json &j, const Pricing &p)
{
    j=nlohmann::json{
        {"prompt_token_cost", p.prompt_token_cost},
        {"completion_token_cost", p.completion_token_cost}
    };
    if(p.image_cost>0.0)
        j["image_cost"]=p.image_cost;
    if(p.audio_input_cost_per_second>0.0)
        j["audio_input_cost_per_second"]=p.audio_input_cost_per_second;
    if(p.audio_output_cost_per_character>0.0)
        j["audio_output_cost_per_character"]=p.audio_output_cost_per_character;
}

inline void from_json(const nlohmann::json &j, Pricing &p)
{
    if(j.contains("prompt_token_cost")) j.at("prompt_token_cost").get_to(p.prompt_token_cost);
    if(j.contains("completion_token_cost")) j.at("completion_token_cost").get_to(p.completion_token_cost);
    if(j.contains("image_cost")) j.at("image_cost").get_to(p.image_cost);
    if(j.contains("audio_input_cost_per_second")) j.at("audio_input_cost_per_second").get_to(p.audio_input_cost_per_second);
    if(j.contains("audio_output_cost_per_character")) j.at("audio_output_cost_per_character").get_to(p.audio_output_cost_per_character);
}

struct ModelInfo
{
    std::string model;
    std::string provider;
    std::string mode{ "chat" };
    std::string configVersion{ MODEL_CONFIG_SCHEMA_VERSION }; // Current schema version
    std::string minSchemaVersion{ "1.0.0" }; // Minimum compatible schema version
    int ranking{ 50 }; // Default ranking (0-100)
    std::optional<std::string> apiBase;
    std::optional<std::string> filePath;
    std::optional<std::string> apiKey;
    std::optional<DownloadMetadata> download;
    std::optional<std::string> minClientVersion;
    std::optional<std::string> maxClientVersion;
    bool examplesAsSysMsg{ false };
    int contextWindow{ 4096 };
    int defaultContext{ 0 };                    // Context to allocate when a load doesn't give one (0 = auto-fit)
    int maxTokens{ 2048 };
    int maxInputTokens{ 3072 };
    int maxOutputTokens{ 1024 };
    Pricing pricing;
    std::optional<HardwareRequirements> hardwareRequirements;
    std::optional<ContextScaling> contextScaling;
    std::vector<ModelVariant> variants;
    RuntimeOptions runtimeOptions;              // Per-model llama.cpp runtime options
    std::optional<LoomOptions> loomOptions;      // Native prepared package, independent of GGUF/runtime_options
    std::vector<std::string> backendPriority;   // Ordered preference: ["vulkan", "rocm", "cuda"]
    std::vector<std::string> disabledBackends;  // Backends to exclude (model-level override)
    std::string apiFormat;                      // API output format: "" (default/openai) or "harmony"
    std::vector<std::string> inputModalities;   // Accepted input content types (input_modalities); empty = text only
    nlohmann::json whisperOptions;              // Engine-specific whisper (STT) defaults (whisper_options)
    nlohmann::json sdOptions;                   // Engine-specific stable-diffusion (image) defaults (sd_options)
    nlohmann::json sherpaOptions;               // sherpa-onnx STT model spec (sherpa_options)
    nlohmann::json onnxOptions;                 // ONNX Runtime GenAI settings incl. execution providers (onnx_options)
    std::vector<LoraAdapterConfig> loraAdapters; // LoRA adapters loaded with every variant (lora_adapters)

    /// Every file \p variant downloads: its own, then the LoRA adapters'.
    std::vector<VariantDownload> downloadFiles(const ModelVariant &variant) const;
    /// The expected size of one of downloadFiles(\p variant).
    int64_t expectedBytes(const ModelVariant &variant, const VariantDownload &file) const;
    /// The variant's expectedDownloadBytes() plus the adapters'.
    int64_t expectedDownloadBytes(const ModelVariant &variant) const;

    bool isCompatible(const std::string &clientVersion) const;
    bool isSchemaCompatible(const std::string &schemaVersion) const;
    bool supportsImageInput() const;
};

/// GPU architecture backend configuration entry.
/// Matched against detected GPU names to determine default backend behavior.
struct GpuBackendRule {
    std::string name;                           // Human-readable name (e.g. "AMD RDNA 3.5 (Strix Point)")
    std::vector<std::string> match;             // Case-insensitive substrings to match against GPU name
    std::vector<std::string> disabledBackends;  // Backends to disable for this architecture
    std::vector<std::string> backendPriority;   // Preferred backend order
    std::string notes;                          // Human-readable notes
};

class ModelManager
{
public:
    static ModelManager &instance();
    static void reset(); // For testing

    bool initialize(const std::vector<std::filesystem::path> &configPaths={}, const std::filesystem::path &localOverridePath="");
    bool initialize(const std::vector<std::filesystem::path> &configPaths, const std::filesystem::path &localOverridePath, const RemoteConfigOptions &remoteConfig);

    /// When false, initialize() reads the selected cache without any Git work
    /// or directory creation, even if RemoteConfigOptions::enabled is true.
    void setConfigSync(bool enabled) { m_configSync=enabled; }
    /// The config sync of every ModelManager made from now on, reset() included.
    /// The tests turn it off so they never move the arbiterAI_config checkout.
    static void setDefaultConfigSync(bool enabled) { s_defaultConfigSync=enabled; }
    /// Numeric declared project version used for catalog compatibility.
    void setClientVersion(const std::string &version) { m_clientVersion=version; }
    /// Test version for new managers, including after reset(); nullopt restores
    /// the generated project version.
    static void setDefaultClientVersion(const std::optional<std::string> &version) { s_defaultClientVersion=version; }
    /// Select the source for subsequent initialize() calls. Local configPaths
    /// remain additive. A disabled source can still read an existing cache.
    void setRemoteConfigOptions(const RemoteConfigOptions &options) { m_remoteConfig=options; }
    /// Defaults for newly constructed managers, including after reset().
    static void setDefaultRemoteConfigOptions(const RemoteConfigOptions &options) { s_defaultRemoteConfig=options; }
    std::optional<std::string> getProvider(const std::string &model) const;
    std::optional<ModelInfo> getModelInfo(const std::string &model) const;
    /// Coherent configuration copy plus revision, for bounded observational reads.
    std::optional<ModelInfo> getModelInfo(const std::string &model, uint64_t &revision) const;
    uint64_t modelRevision() const;
    bool tryGetModelInfo(const std::string &model, std::optional<ModelInfo> &info, uint64_t &revision) const;
    bool modelRevisionCurrent(uint64_t revision) const;
    std::vector<ModelInfo> getModels(const std::string &provider) const;
    std::vector<ModelInfo> getModelsByRanking() const;
    void addModel(const ModelInfo &modelInfo);
    const std::map<std::string, std::string> &getModelProviderMap() const { return m_modelProviderMap; }

    // Runtime model config injection
    bool addModelFromJson(const nlohmann::json &modelJson, std::string &error);
    bool updateModelFromJson(const nlohmann::json &modelJson, std::string &error);
    /// With local-model support, coordinates ownership through ModelRuntime.
    /// False on a busy/locked load, absence or injected-file removal failure.
    /// Use ModelRuntime::removeModelConfig for the specific error code.
    bool removeModel(const std::string &modelName);
    static nlohmann::json modelInfoToJson(const ModelInfo &info);

    /// The model config schema (schemas/model_config.schema.json, embedded at build time).
    static const nlohmann::json &modelConfigSchema();
    /// Validate a whole config file ({schema_version, models}) against the schema.
    static bool validateConfig(const nlohmann::json &config, std::string &error);
    bool saveOverrides(const std::filesystem::path &overridePath) const;

    /// Set the directory where injected model configs are persisted as individual
    /// JSON files. Each file is named after the model (sanitized). On add/update
    /// the file is written; on delete the file is removed. Call loadInjectedConfigs()
    /// after initialize() to restore previously injected models.
    void setInjectedConfigDir(const std::filesystem::path &dir);

    /// Whether added/updated models are persisted (an injected config dir is set).
    bool hasInjectedConfigDir() const { return !m_injectedConfigDir.empty(); }

    /// Load all previously persisted injected model configs from the injected
    /// config directory. Models that already exist (from the config repo) are
    /// skipped — injected configs never shadow repo configs.
    int loadInjectedConfigs();

    /// Find the first GpuBackendRule whose match patterns hit the given GPU name.
    /// Returns nullopt if no rule matches.
    std::optional<GpuBackendRule> findGpuBackendRule(const std::string &gpuName) const;

    /// Get all loaded GPU backend rules (for diagnostics / API). Remote rules
    /// load first; each valid configPaths/backends/gpu_backends.json replaces
    /// the whole rule set in path order. Reinitialization clears stale rules.
    const std::vector<GpuBackendRule> &getGpuBackendRules() const { return m_gpuBackendRules; }

public:
    static int compareVersions(const std::string &v1, const std::string &v2);

private:
    friend class ModelRuntime;
    bool removeModelMetadata(const std::string &modelName);
    ModelManager();
    bool loadModelFile(const std::filesystem::path &filePath);
    bool parseModelInfo(const nlohmann::json &jsonData, ModelInfo &info) const;
    bool validateModelJson(const nlohmann::json &modelJson, std::string &error) const;
    bool checkCompatibility(const ModelInfo &info, std::string &error) const;
    void mergeModelInfo(ModelInfo &existing, const ModelInfo &source, const nlohmann::json &sourceJson) const;
    nlohmann::json modelJsonForValidation(const nlohmann::json &source) const;

    /// Persist a single injected model config to the injected config directory.
    bool saveInjectedConfig(const std::string &modelName) const;

    /// Remove a single injected model config file from the injected config directory.
    bool removeInjectedConfig(const std::string &modelName) const;

    /// Sanitize a model name into a safe filename (alphanumeric, hyphens, underscores).
    static std::string sanitizeFilename(const std::string &name);

    std::vector<ModelInfo> m_models;
    // Static so test reset's value assignment remains supported. Registry operations
    // may call each other, but never call ModelRuntime while holding this mutex.
    static inline std::recursive_mutex s_modelsMutex;
    static inline uint64_t s_modelsRevision=0;
    std::map<std::string, std::string> m_modelProviderMap;
    std::set<std::string> m_runtimeModels;
    std::vector<GpuBackendRule> m_gpuBackendRules;
    ConfigDownloader m_configDownloader;
    static inline bool s_defaultConfigSync{ true };
    bool m_configSync{ s_defaultConfigSync };
    static inline std::optional<std::string> s_defaultClientVersion;
    std::string m_clientVersion;
    static inline RemoteConfigOptions s_defaultRemoteConfig;
    RemoteConfigOptions m_remoteConfig{ s_defaultRemoteConfig };
    std::filesystem::path m_injectedConfigDir;
    bool m_initialized{ false };

    bool loadGpuBackendRules(const std::filesystem::path &filePath);
};

} // namespace arbiterAI

#endif//_arbiterAI_modelManager_h_
