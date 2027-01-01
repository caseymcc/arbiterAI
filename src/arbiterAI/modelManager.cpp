#include "arbiterAI/modelManager.h"
#include "arbiterAI/version.h"
#include <nlohmann/json.hpp>
#include <nlohmann/json-schema.hpp>
#include <fstream>
#include <iostream>
#include <cpr/cpr.h>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <sstream>

namespace arbiterAI
{

ModelManager::ModelManager():m_clientVersion(s_defaultClientVersion.value_or(ARBITERAI_VERSION_STRING))
{
}

bool ModelInfo::isCompatible(const std::string &clientVersion) const
{
    if (minClientVersion.has_value() && ModelManager::compareVersions(clientVersion, minClientVersion.value()) < 0)
    {
        return false;
    }
    if (maxClientVersion.has_value() && ModelManager::compareVersions(clientVersion, maxClientVersion.value()) > 0)
    {
        return false;
    }
    return true;
}

bool ModelInfo::isSchemaCompatible(const std::string &schemaVersion) const
{
    if (minSchemaVersion.empty() || schemaVersion.empty())
    {
        return true;
    }
    // Check if schemaVersion is >= minSchemaVersion and <= configVersion
    return ModelManager::compareVersions(schemaVersion, minSchemaVersion) >= 0 &&
           ModelManager::compareVersions(schemaVersion, configVersion) <= 0;
}

bool ModelInfo::supportsImageInput() const
{
    return std::find(inputModalities.begin(), inputModalities.end(), "image")!=inputModalities.end();
}

std::vector<VariantDownload> ModelVariant::getAllFiles() const
{
    if(!files.empty())
    {
        return files;
    }
    if(!download.filename.empty())
    {
        return {download};
    }
    return {};
}

std::vector<VariantDownload> ModelVariant::getDownloadFiles() const
{
    std::vector<VariantDownload> all=getAllFiles();
    if(!all.empty()&&hasMmproj())
    {
        all.push_back(*mmproj);
    }
    return all;
}

bool ModelVariant::hasMmproj() const
{
    return mmproj.has_value()&&!mmproj->filename.empty();
}

int64_t ModelVariant::expectedBytes(const VariantDownload &file) const
{
    constexpr int64_t MiB=1024*1024;
    if(hasMmproj()&&file.filename==mmproj->filename)
    {
        return static_cast<int64_t>(mmprojFileSizeMb)*MiB;
    }
    std::vector<VariantDownload> shards=getAllFiles();
    if(shards.empty())
    {
        return 0;
    }
    return static_cast<int64_t>(fileSizeMb)*MiB/static_cast<int64_t>(shards.size());
}

int64_t ModelVariant::expectedDownloadBytes() const
{
    return (static_cast<int64_t>(fileSizeMb)+(hasMmproj()?mmprojFileSizeMb:0))*1024*1024;
}

std::vector<VariantDownload> ModelInfo::downloadFiles(const ModelVariant &variant) const
{
    std::vector<VariantDownload> all=variant.getDownloadFiles();
    if(all.empty())
    {
        return all;
    }
    for(const LoraAdapterConfig &lora:loraAdapters)
    {
        all.push_back(lora.download);
    }
    return all;
}

int64_t ModelInfo::expectedBytes(const ModelVariant &variant, const VariantDownload &file) const
{
    for(const LoraAdapterConfig &lora:loraAdapters)
    {
        if(file.filename==lora.download.filename)
        {
            return static_cast<int64_t>(lora.fileSizeMb)*1024*1024;
        }
    }
    return variant.expectedBytes(file);
}

int64_t ModelInfo::expectedDownloadBytes(const ModelVariant &variant) const
{
    int64_t bytes=variant.expectedDownloadBytes();
    for(const LoraAdapterConfig &lora:loraAdapters)
    {
        bytes+=static_cast<int64_t>(lora.fileSizeMb)*1024*1024;
    }
    return bytes;
}

nlohmann::json loraAdaptersToJson(const std::vector<LoraAdapterConfig> &adapters)
{
    nlohmann::json list=nlohmann::json::array();
    for(const LoraAdapterConfig &lora:adapters)
    {
        nlohmann::json dl={{"url", lora.download.url}, {"filename", lora.download.filename}};
        if(!lora.download.sha256.empty())
            dl["sha256"]=lora.download.sha256;
        nlohmann::json lj={{"name", lora.name}, {"download", dl}, {"scale", lora.scale}};
        if(lora.fileSizeMb>0)
            lj["file_size_mb"]=lora.fileSizeMb;
        list.push_back(lj);
    }
    return list;
}

std::string ModelVariant::getPrimaryFilename() const
{
    if(!files.empty())
    {
        return files.front().filename;
    }
    return download.filename;
}

bool ModelVariant::isSplit() const
{
    return files.size()>1;
}

ModelManager &ModelManager::instance()
{
    static ModelManager instance;
    return instance;
}

void ModelManager::reset()
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    ++s_modelsRevision;
    instance()=ModelManager();
}

bool ModelManager::initialize(const std::vector<std::filesystem::path> &configPaths, const std::filesystem::path &localOverridePath)
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    ++s_modelsRevision;
    // Clear existing data
    m_models.clear();
    m_modelProviderMap.clear();
    m_gpuBackendRules.clear();

    spdlog::info("Config compatibility: client version {}", m_clientVersion);

    bool anyLoaded=false;

    // Initialize ConfigDownloader
    std::filesystem::path remotePath=m_remoteConfig.resolvedLocalPath();
    bool syncEnabled=m_configSync&&m_remoteConfig.enabled;
    spdlog::info("Config source: url={}, path={}, version={}, sync={}",
        m_remoteConfig.url, remotePath.string(), m_remoteConfig.version, syncEnabled);

    ConfigDownloadStatus dlStatus=syncEnabled
        ?m_configDownloader.initialize(m_remoteConfig.url, remotePath, m_remoteConfig.version)
        :m_configDownloader.openCached(remotePath);
    if(dlStatus==ConfigDownloadStatus::Success||dlStatus==ConfigDownloadStatus::FallbackToCache)
    {
        // Load configs from the downloaded repository
        // The config repo has models in configs/defaults/models/
        auto remoteModelsPath=m_configDownloader.getLocalPath()/"configs"/"defaults"/"models";
        if(std::filesystem::exists(remoteModelsPath))
        {
            for(const auto &entry:std::filesystem::directory_iterator(remoteModelsPath))
            {
                if(entry.path().extension()==".json")
                {
                    if(loadModelFile(entry.path()))
                    {
                        anyLoaded=true;
                    }
                }
            }
        }

        // Load GPU backend rules from the config repo
        auto backendsPath=m_configDownloader.getLocalPath()/"configs"/"defaults"/"backends"/"gpu_backends.json";
        if(std::filesystem::exists(backendsPath))
        {
            loadGpuBackendRules(backendsPath);
        }
    }
    else
    {
        if(syncEnabled)
            spdlog::warn("Config download failed at {} (status {}), skipping remote configs", remotePath.string(), static_cast<int>(dlStatus));
        else
            spdlog::warn("Config sync is off and there is no cached config at {}, skipping remote configs", remotePath.string());
    }

    // Process additional local directories from configPaths
    for(const auto &configPath:configPaths)
    {
        auto modelsPath=configPath/"models";
        spdlog::info("Looking for models in: {}", modelsPath.string());
        if(std::filesystem::exists(modelsPath))
        {
            spdlog::info("Found models directory: {}", modelsPath.string());
            for(const auto &entry:std::filesystem::directory_iterator(modelsPath))
            {
                if(entry.path().extension()==".json")
                {
                    spdlog::info("Loading model file: {}", entry.path().string());
                    if(loadModelFile(entry.path()))
                    {
                        anyLoaded=true;
                    }
                }
            }
        }

        std::filesystem::path backendsPath=configPath/"backends"/"gpu_backends.json";
        if(std::filesystem::exists(backendsPath))
        {
            loadGpuBackendRules(backendsPath);
        }
    }

    // Process local override directory
    if(!localOverridePath.empty()&&std::filesystem::exists(localOverridePath))
    {
        for(const auto &entry:std::filesystem::directory_iterator(localOverridePath))
        {
            if(entry.path().extension()==".json")
            {
                if(loadModelFile(entry.path()))
                {
                    anyLoaded=true;
                }
            }
        }
    }

    m_initialized=anyLoaded;
    return anyLoaded;
}

bool ModelManager::initialize(const std::vector<std::filesystem::path> &configPaths, const std::filesystem::path &localOverridePath, const RemoteConfigOptions &remoteConfig)
{
    setRemoteConfigOptions(remoteConfig);
    return initialize(configPaths, localOverridePath);
}

extern const unsigned char modelConfigSchemaData[];
extern const size_t modelConfigSchemaSize;

const nlohmann::json &ModelManager::modelConfigSchema()
{
    static const nlohmann::json schema=nlohmann::json::parse(modelConfigSchemaData, modelConfigSchemaData+modelConfigSchemaSize);
    return schema;
}

bool ModelManager::validateConfig(const nlohmann::json &config, std::string &error)
{
    static const nlohmann::json_schema::json_validator validator(modelConfigSchema(), nullptr,
        nlohmann::json_schema::default_string_format_check);

    try
    {
        validator.validate(config);
        for(const nlohmann::json &model:config.at("models"))
        {
            if(!model.contains("loom_options"))
                continue;
            const nlohmann::json &options=model.at("loom_options");
            const std::string package=options.at("package_path").get<std::string>();
            const std::string card=options.at("card_path").get<std::string>();
            if(package.find('\0')!=std::string::npos||!std::filesystem::path(package).is_absolute())
            {
                error="loom_options.package_path must be an absolute local directory path";
                return false;
            }
            if(card.find('\0')!=std::string::npos||card.find('\\')!=std::string::npos||
                card.find("//")!=std::string::npos||
                std::filesystem::path(card).is_absolute())
            {
                error="loom_options.card_path must be a relative path inside package_path";
                return false;
            }
            for(const std::filesystem::path &part:std::filesystem::path(card))
            {
                if(part=="."||part==".."||part.empty())
                {
                    error="loom_options.card_path must not contain empty, '.' or '..' segments";
                    return false;
                }
            }
        }
        return true;
    }
    catch(const std::exception &e)
    {
        error=e.what();
        return false;
    }
}

nlohmann::json loomOptionsToJson(const LoomOptions &options)
{
    nlohmann::json result={
        {"package_path", options.packagePath}, {"card_path", options.cardPath},
        {"service", options.service}, {"variant", options.variant},
        {"programs", options.programs}, {"device", options.device},
        {"bounds", {
            {"context_tokens", options.bounds.contextTokens},
            {"max_concurrency", options.bounds.maxConcurrency},
            {"max_queue", options.bounds.maxQueue},
            {"max_resident_packages", options.bounds.maxResidentPackages},
            {"workers", options.bounds.workers},
            {"host_memory_mb", options.bounds.hostMemoryMb},
            {"device_memory_mb", options.bounds.deviceMemoryMb}
        }}
    };
    if(options.preset)
        result["preset"]=*options.preset;
    return result;
}

bool ModelManager::parseModelInfo(const nlohmann::json &modelJson, ModelInfo &info) const
{
    // Required fields
    if(!modelJson.contains("model")||!modelJson.contains("provider"))
    {
        return false;
    }

    info.model=modelJson["model"].get<std::string>();
    info.provider=modelJson["provider"].get<std::string>();
    if(modelJson.contains("loom_options"))
    {
        const nlohmann::json &options=modelJson.at("loom_options");
        LoomOptions parsed;
        parsed.packagePath=options.at("package_path").get<std::string>();
        parsed.cardPath=options.at("card_path").get<std::string>();
        parsed.service=options.at("service").get<std::string>();
        if(options.contains("preset"))
            parsed.preset=options.at("preset").get<std::string>();
        parsed.variant=options.at("variant").get<std::string>();
        parsed.programs=options.at("programs").get<std::string>();
        parsed.device=options.at("device").get<std::string>();
        const nlohmann::json &bounds=options.at("bounds");
        parsed.bounds.contextTokens=bounds.at("context_tokens").get<int>();
        parsed.bounds.maxConcurrency=bounds.at("max_concurrency").get<int>();
        parsed.bounds.maxQueue=bounds.at("max_queue").get<int>();
        parsed.bounds.maxResidentPackages=bounds.at("max_resident_packages").get<int>();
        parsed.bounds.workers=bounds.at("workers").get<int>();
        parsed.bounds.hostMemoryMb=bounds.at("host_memory_mb").get<int>();
        parsed.bounds.deviceMemoryMb=bounds.at("device_memory_mb").get<int>();
        info.loomOptions=parsed;
    }

    // Schema version
    if(modelJson.contains("version"))
    {
        info.configVersion=modelJson["version"].get<std::string>();
    }

    // Model ranking
    if(modelJson.contains("ranking"))
    {
        info.ranking=modelJson["ranking"].get<int>();
    }

    // Download metadata
    if(modelJson.contains("download"))
    {
        DownloadMetadata dl;
        auto &download=modelJson["download"];
        if(download.contains("url"))
        {
            dl.url=download["url"].get<std::string>();
        }
        if(download.contains("sha256"))
        {
            dl.sha256=download["sha256"].get<std::string>();
        }
        if(download.contains("cachePath"))
        {
            dl.cachePath=download["cachePath"].get<std::string>();
        }
        info.download=dl;
    }

    // Version compatibility
    if(modelJson.contains("compatibility"))
    {
        auto &compat=modelJson["compatibility"];
        if(compat.contains("min_client_version"))
        {
            info.minClientVersion=compat["min_client_version"].get<std::string>();
        }
        if(compat.contains("max_client_version"))
        {
            info.maxClientVersion=compat["max_client_version"].get<std::string>();
        }
    }

    // Hardware requirements (local models)
    if(modelJson.contains("hardware_requirements"))
    {
        auto &hw=modelJson["hardware_requirements"];

        HardwareRequirements reqs;
        if(hw.contains("min_system_ram_mb"))
        {
            reqs.minSystemRamMb=hw["min_system_ram_mb"].get<int>();
        }
        if(hw.contains("parameter_count"))
        {
            reqs.parameterCount=hw["parameter_count"].get<std::string>();
        }
        info.hardwareRequirements=reqs;
    }

    // Context scaling (local models)
    if(modelJson.contains("context_scaling"))
    {
        auto &cs=modelJson["context_scaling"];

        ContextScaling scaling;
        if(cs.contains("base_context"))
        {
            scaling.baseContext=cs["base_context"].get<int>();
        }
        if(cs.contains("max_context"))
        {
            scaling.maxContext=cs["max_context"].get<int>();
        }
        if(cs.contains("vram_per_1k_context_mb"))
        {
            scaling.vramPer1kContextMb=cs["vram_per_1k_context_mb"].get<int>();
        }
        info.contextScaling=scaling;
    }

    // Variants (quantization variants for local models)
    if(modelJson.contains("variants")&&modelJson["variants"].is_array())
    {
        for(const auto &variantJson:modelJson["variants"])
        {
            ModelVariant variant;

            if(variantJson.contains("quantization"))
            {
                variant.quantization=variantJson["quantization"].get<std::string>();
            }
            if(variantJson.contains("file_size_mb"))
            {
                variant.fileSizeMb=variantJson["file_size_mb"].get<int>();
            }
            if(variantJson.contains("min_vram_mb"))
            {
                variant.minVramMb=variantJson["min_vram_mb"].get<int>();
            }
            if(variantJson.contains("recommended_vram_mb"))
            {
                variant.recommendedVramMb=variantJson["recommended_vram_mb"].get<int>();
            }
            if(variantJson.contains("download"))
            {
                auto &dl=variantJson["download"];
                if(dl.contains("url"))
                {
                    variant.download.url=dl["url"].get<std::string>();
                }
                if(dl.contains("sha256"))
                {
                    variant.download.sha256=dl["sha256"].get<std::string>();
                }
                if(dl.contains("filename"))
                {
                    variant.download.filename=dl["filename"].get<std::string>();
                }
            }
            if(variantJson.contains("files")&&variantJson["files"].is_array())
            {
                for(const auto &fileJson:variantJson["files"])
                {
                    VariantDownload vd;
                    if(fileJson.contains("url"))
                    {
                        vd.url=fileJson["url"].get<std::string>();
                    }
                    if(fileJson.contains("sha256"))
                    {
                        vd.sha256=fileJson["sha256"].get<std::string>();
                    }
                    if(fileJson.contains("filename"))
                    {
                        vd.filename=fileJson["filename"].get<std::string>();
                    }
                    variant.files.push_back(vd);
                }
            }
            if(variantJson.contains("mmproj")&&variantJson["mmproj"].is_object())
            {
                auto &mp=variantJson["mmproj"];

                VariantDownload proj;
                if(mp.contains("url"))
                {
                    proj.url=mp["url"].get<std::string>();
                }
                if(mp.contains("sha256"))
                {
                    proj.sha256=mp["sha256"].get<std::string>();
                }
                if(mp.contains("filename"))
                {
                    proj.filename=mp["filename"].get<std::string>();
                }
                if(mp.contains("file_size_mb"))
                {
                    variant.mmprojFileSizeMb=mp["file_size_mb"].get<int>();
                }
                if(!proj.filename.empty())
                {
                    variant.mmproj=proj;
                }
            }

            // Skip CLIP/mmproj variants — these are multimodal projection
            // files, not standalone models.  Loading them as the main model
            // causes llama.cpp to fail with "CLIP cannot be used as main model".
            // A variant that names its projector has said which file is which,
            // so the filename guess doesn't apply to it.
            std::string primaryFile=variant.getPrimaryFilename();
            std::string primaryLower=primaryFile;
            std::transform(primaryLower.begin(), primaryLower.end(), primaryLower.begin(), ::tolower);
            if(!variant.hasMmproj()&&
                (primaryLower.find("mmproj")!=std::string::npos||
                primaryLower.find("clip-")!=std::string::npos||
                primaryLower.find("vision-")!=std::string::npos))
            {
                spdlog::debug("Skipping multimodal projection variant '{}' for model '{}' (file: {})",
                    variant.quantization, info.model, primaryFile);
                continue;
            }

            info.variants.push_back(variant);
        }
    }

    // Runtime options (llama.cpp model load/inference parameters)
    if(modelJson.contains("runtime_options")&&modelJson["runtime_options"].is_object())
    {
        std::vector<std::string> errors;
        if(!parseRuntimeOptions(modelJson["runtime_options"], info.runtimeOptions, errors))
        {
            for(const std::string &error:errors)
                spdlog::warn("Model '{}': ignoring {}", info.model, error);
        }
    }

    // Backend priority (ordered preference for GPU compute backends)
    if(modelJson.contains("backend_priority")&&modelJson["backend_priority"].is_array())
    {
        for(const auto &bp:modelJson["backend_priority"])
        {
            if(bp.is_string())
            {
                info.backendPriority.push_back(bp.get<std::string>());
            }
        }
    }

    // Disabled backends (model-level override to exclude specific backends)
    if(modelJson.contains("disabled_backends")&&modelJson["disabled_backends"].is_array())
    {
        for(const auto &db:modelJson["disabled_backends"])
        {
            if(db.is_string())
            {
                info.disabledBackends.push_back(db.get<std::string>());
            }
        }
    }

    // API format (output format conversion: "" = standard openai, "harmony" = harmony-to-openai)
    if(modelJson.contains("api_format")&&modelJson["api_format"].is_string())
    {
        info.apiFormat=modelJson["api_format"].get<std::string>();
    }

    // Input modalities (accepted content types; absent = text only)
    if(modelJson.contains("input_modalities")&&modelJson["input_modalities"].is_array())
    {
        for(const auto &im:modelJson["input_modalities"])
        {
            if(im.is_string())
            {
                info.inputModalities.push_back(im.get<std::string>());
            }
        }
    }

    if(modelJson.contains("lora_adapters")&&modelJson["lora_adapters"].is_array())
    {
        for(const auto &lj:modelJson["lora_adapters"])
        {
            if(!lj.is_object()||!lj.contains("download")||!lj["download"].is_object())
            {
                continue;
            }
            LoraAdapterConfig lora;
            lora.name=lj.value("name", "");
            const auto &dl=lj["download"];
            lora.download.url=dl.value("url", "");
            lora.download.sha256=dl.value("sha256", "");
            lora.download.filename=dl.value("filename", "");
            lora.fileSizeMb=lj.value("file_size_mb", 0);
            lora.scale=lj.value("scale", 1.0);
            if(lora.download.filename.empty())
            {
                continue;
            }
            if(lora.name.empty())
            {
                lora.name=lora.download.filename;
            }
            info.loraAdapters.push_back(lora);
        }
    }

    // Context to allocate when a load doesn't give one
    if(modelJson.contains("default_context")&&modelJson["default_context"].is_number_integer())
    {
        info.defaultContext=modelJson["default_context"].get<int>();
    }

    if(modelJson.contains("whisper_options")&&modelJson["whisper_options"].is_object())
    {
        info.whisperOptions=modelJson["whisper_options"];
    }

    if(modelJson.contains("sd_options")&&modelJson["sd_options"].is_object())
    {
        info.sdOptions=modelJson["sd_options"];
    }

    if(modelJson.contains("onnx_options")&&modelJson["onnx_options"].is_object())
    {
        info.onnxOptions=modelJson["onnx_options"];
    }

    if(modelJson.contains("sherpa_options")&&modelJson["sherpa_options"].is_object())
    {
        info.sherpaOptions=modelJson["sherpa_options"];
    }

    return true;
}

int ModelManager::compareVersions(const std::string &v1, const std::string &v2)
{
    std::vector<std::string> v1Parts, v2Parts;
    std::stringstream ss1(v1), ss2(v2);
    std::string part;

    // Compare numeric components without an integer conversion: the schema
    // permits components larger than any fixed-width integer.
    while(std::getline(ss1, part, '.'))
    {
        size_t first=part.find_first_not_of('0');
        v1Parts.push_back(first==std::string::npos?"0":part.substr(first));
    }
    while(std::getline(ss2, part, '.'))
    {
        size_t first=part.find_first_not_of('0');
        v2Parts.push_back(first==std::string::npos?"0":part.substr(first));
    }

    for(size_t i=0; i<std::min(v1Parts.size(), v2Parts.size()); ++i)
    {
        if(v1Parts[i].size()<v2Parts[i].size()) return -1;
        if(v1Parts[i].size()>v2Parts[i].size()) return 1;
        if(v1Parts[i]<v2Parts[i]) return -1;
        if(v1Parts[i]>v2Parts[i]) return 1;
    }

    if(v1Parts.size()<v2Parts.size()) return -1;
    if(v1Parts.size()>v2Parts.size()) return 1;
    return 0;
}

bool ModelManager::checkCompatibility(const ModelInfo &info, std::string &error) const
{
    if(info.isCompatible(m_clientVersion))
        return true;

    error="model '"+info.model+"': required client version range ["+
        info.minClientVersion.value_or("unbounded")+", "+
        info.maxClientVersion.value_or("unbounded")+"], client version "+m_clientVersion;
    return false;
}

std::vector<ModelInfo> ModelManager::getModelsByRanking() const
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    auto models=m_models;
    std::sort(models.begin(), models.end(),
        [](const ModelInfo &a, const ModelInfo &b)
        {
            // First sort by ranking (higher first)
            if(a.ranking!=b.ranking)
            {
                return a.ranking>b.ranking;
            }
            // Then by name (case-insensitive alphabetical)
            return std::lexicographical_compare(
                a.model.begin(), a.model.end(),
                b.model.begin(), b.model.end(),
                [](char c1, char c2)
                {
                    return std::tolower(c1)<std::tolower(c2);
                });
        });
    return models;
}

bool ModelManager::loadModelFile(const std::filesystem::path &filePath)
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    ++s_modelsRevision;
    try
    {
        std::ifstream file(filePath);
        if(!file.is_open())
        {
            spdlog::warn("Cannot load model config {}: cannot open file for reading", filePath.string());
            return false;
        }
        nlohmann::json config=nlohmann::json::parse(file);

        if(!config.is_object())
        {
            spdlog::warn("Cannot load model config {}: the root must be an object", filePath.string());
            return false;
        }
        if(!config.contains("models"))
        {
            spdlog::warn("Cannot load model config {}: the root has no models list", filePath.string());
            return false;
        }
        if(!config["models"].is_array())
        {
            spdlog::warn("Cannot load model config {}: models must be an array", filePath.string());
            return false;
        }

        std::string schemaVersion=config.value("schema_version", MODEL_CONFIG_SCHEMA_VERSION);

        for(const auto &modelJson:config["models"])
        {
            std::string schemaError;
            nlohmann::json envelope={{"schema_version", schemaVersion},
                {"models", nlohmann::json::array({modelJsonForValidation(modelJson)})}};
            if(!validateConfig(envelope, schemaError))
            {
                std::string name="?";
                if(modelJson.is_object()&&modelJson.contains("model")&&modelJson["model"].is_string())
                    name=modelJson["model"].get<std::string>();
                spdlog::warn("Skipping model '{}' in {}: it does not match the schema: {}",
                    name, filePath.string(), schemaError);
                continue;
            }

            ModelInfo info;
            if(!parseModelInfo(modelJson, info))
            {
                continue;
            }

            std::string compatibilityError;
            if(!checkCompatibility(info, compatibilityError))
            {
                spdlog::warn("Skipping {} (file {})", compatibilityError, filePath.string());
                continue;
            }

            // Optional fields
            if(modelJson.contains("mode"))
            {
                info.mode=modelJson["mode"].get<std::string>();
            }
            if(modelJson.contains("api_base"))
            {
                info.apiBase=modelJson["api_base"].get<std::string>();
            }
            if(modelJson.contains("file_path"))
            {
                info.filePath=modelJson["file_path"].get<std::string>();
            }
            if(modelJson.contains("api_key"))
            {
                info.apiKey=modelJson["api_key"].get<std::string>();
            }
            if(modelJson.contains("examples_as_sys_msg"))
            {
                info.examplesAsSysMsg=modelJson["examples_as_sys_msg"].get<bool>();
            }
            if(modelJson.contains("context_window"))
            {
                info.contextWindow=modelJson["context_window"].get<int>();
            }
            if(modelJson.contains("max_tokens"))
            {
                info.maxTokens=modelJson["max_tokens"].get<int>();
            }
            if(modelJson.contains("max_input_tokens"))
            {
                info.maxInputTokens=modelJson["max_input_tokens"].get<int>();
            }
            if(modelJson.contains("max_output_tokens"))
            {
                info.maxOutputTokens=modelJson["max_output_tokens"].get<int>();
            }
            if(modelJson.contains("pricing"))
            {
                info.pricing=modelJson["pricing"].get<Pricing>();
            }

            // Find existing model to update
            auto it=std::find_if(m_models.begin(), m_models.end(),
                [&info](const ModelInfo &existing) { return existing.model==info.model; });

            if(it!=m_models.end())
            {
                mergeModelInfo(*it, info, modelJson);
            }
            else
            {
                // Add new model
                m_models.push_back(info);
            }
            m_modelProviderMap[info.model]=info.provider;
        }

        return true;
    }
    catch(const std::exception &e)
    {
        spdlog::warn("Cannot load model config {}: {}", filePath.string(), e.what());
        return false;
    }
}

std::optional<std::string> ModelManager::getProvider(const std::string &model) const
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    auto it=m_modelProviderMap.find(model);
    if(it!=m_modelProviderMap.end())
    {
        return it->second;
    }
    return std::nullopt;
}

std::optional<ModelInfo> ModelManager::getModelInfo(const std::string &model) const
{
    uint64_t revision;
    return getModelInfo(model, revision);
}

std::optional<ModelInfo> ModelManager::getModelInfo(const std::string &model, uint64_t &revision) const
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    revision=s_modelsRevision;
    auto it=std::find_if(m_models.begin(), m_models.end(),
        [&model](const ModelInfo &info) { return info.model==model; });

    if(it!=m_models.end())
    {
        return *it;
    }
    return std::nullopt;
}

uint64_t ModelManager::modelRevision() const
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    return s_modelsRevision;
}

bool ModelManager::tryGetModelInfo(const std::string &model, std::optional<ModelInfo> &info, uint64_t &revision) const
{
    std::unique_lock<std::recursive_mutex> lock(s_modelsMutex, std::try_to_lock);
    if(!lock.owns_lock())
        return false;
    info=getModelInfo(model, revision);
    return true;
}

bool ModelManager::modelRevisionCurrent(uint64_t revision) const
{
    std::unique_lock<std::recursive_mutex> lock(s_modelsMutex, std::try_to_lock);
    return lock.owns_lock()&&s_modelsRevision==revision;
}

std::vector<ModelInfo> ModelManager::getModels(const std::string &provider) const
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    std::vector<ModelInfo> result;
    for(const auto &model:m_models)
    {
        if(model.provider==provider)
        {
            result.push_back(model);
        }
    }
    return result;
}

void ModelManager::addModel(const ModelInfo &modelInfo)
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    ++s_modelsRevision;
    auto it=std::find_if(m_models.begin(), m_models.end(),
        [&](const ModelInfo &existing) { return existing.model==modelInfo.model; });

    if(it==m_models.end())
    {
        m_models.push_back(modelInfo);
    }
    m_modelProviderMap[modelInfo.model]=modelInfo.provider;
}

nlohmann::json ModelManager::modelJsonForValidation(const nlohmann::json &source) const
{
    nlohmann::json result=source;
    if(!source.is_object()||!source.contains("model")||!source["model"].is_string()||
        !source.contains("provider")||source["provider"]!="loom")
        return result;
    const std::string name=source["model"].get<std::string>();
    const auto existing=std::find_if(m_models.begin(), m_models.end(),
        [&name](const ModelInfo &info) { return info.model==name; });
    if(existing!=m_models.end())
    {
        result=modelInfoToJson(*existing);
        if(existing->provider!="loom")
            result.erase("loom_options");
        for(auto it=source.begin(); it!=source.end(); ++it)
            result[it.key()]=it.value();
    }
    return result;
}

bool ModelManager::validateModelJson(const nlohmann::json &modelJson, std::string &error) const
{
    // Required fields check (independent of schema file)
    if(!modelJson.contains("model")||!modelJson.contains("provider"))
    {
        error="Missing required field: 'model' and 'provider' are required";
        return false;
    }

    nlohmann::json envelope={
        {"schema_version", MODEL_CONFIG_SCHEMA_VERSION},
        {"models", nlohmann::json::array({modelJsonForValidation(modelJson)})}
    };

    std::string schemaError;
    if(!validateConfig(envelope, schemaError))
    {
        error="Model config does not match the schema: "+schemaError;
        return false;
    }
    return true;
}

void ModelManager::mergeModelInfo(ModelInfo &existing, const ModelInfo &source, const nlohmann::json &sourceJson) const
{
    if(sourceJson.contains("provider"))
    {
        if(existing.provider!=source.provider)
            existing.loomOptions.reset();
        existing.provider=source.provider;
    }
    if(sourceJson.contains("ranking"))
        existing.ranking=source.ranking;

    if(sourceJson.contains("mode"))
        existing.mode=source.mode;
    if(sourceJson.contains("api_base"))
        existing.apiBase=source.apiBase;
    if(sourceJson.contains("file_path"))
        existing.filePath=source.filePath;
    if(sourceJson.contains("api_key"))
        existing.apiKey=source.apiKey;
    if(sourceJson.contains("examples_as_sys_msg"))
        existing.examplesAsSysMsg=source.examplesAsSysMsg;
    if(sourceJson.contains("context_window"))
        existing.contextWindow=source.contextWindow;
    if(sourceJson.contains("max_tokens"))
        existing.maxTokens=source.maxTokens;
    if(sourceJson.contains("max_input_tokens"))
        existing.maxInputTokens=source.maxInputTokens;
    if(sourceJson.contains("max_output_tokens"))
        existing.maxOutputTokens=source.maxOutputTokens;
    if(sourceJson.contains("pricing"))
        existing.pricing=source.pricing;
    if(sourceJson.contains("hardware_requirements"))
        existing.hardwareRequirements=source.hardwareRequirements;
    if(sourceJson.contains("context_scaling"))
        existing.contextScaling=source.contextScaling;
    if(sourceJson.contains("variants"))
        existing.variants=source.variants;
    if(sourceJson.contains("download"))
        existing.download=source.download;
    if(sourceJson.contains("version"))
        existing.configVersion=source.configVersion;
    if(sourceJson.contains("api_format"))
        existing.apiFormat=source.apiFormat;
    if(sourceJson.contains("input_modalities"))
        existing.inputModalities=source.inputModalities;
    if(sourceJson.contains("default_context"))
        existing.defaultContext=source.defaultContext;
    if(sourceJson.contains("lora_adapters"))
        existing.loraAdapters=source.loraAdapters;
    if(sourceJson.contains("whisper_options"))
        existing.whisperOptions=source.whisperOptions;
    if(sourceJson.contains("sd_options"))
        existing.sdOptions=source.sdOptions;
    if(sourceJson.contains("sherpa_options"))
        existing.sherpaOptions=source.sherpaOptions;
    if(sourceJson.contains("onnx_options"))
        existing.onnxOptions=source.onnxOptions;
    if(sourceJson.contains("runtime_options"))
        existing.runtimeOptions.mergeFrom(source.runtimeOptions);
    if(sourceJson.contains("loom_options"))
        existing.loomOptions=source.loomOptions;
    if(sourceJson.contains("backend_priority"))
        existing.backendPriority=source.backendPriority;
    if(sourceJson.contains("disabled_backends"))
        existing.disabledBackends=source.disabledBackends;
    if(sourceJson.contains("compatibility"))
    {
        existing.minClientVersion=source.minClientVersion;
        existing.maxClientVersion=source.maxClientVersion;
    }
}

bool ModelManager::addModelFromJson(const nlohmann::json &modelJson, std::string &error)
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    if(!validateModelJson(modelJson, error))
        return false;

    ModelInfo info;
    if(!parseModelInfo(modelJson, info))
    {
        error="Failed to parse model info";
        return false;
    }

    if(!checkCompatibility(info, error))
        return false;

    // Parse optional fields that parseModelInfo doesn't cover
    if(modelJson.contains("mode"))
        info.mode=modelJson["mode"].get<std::string>();
    if(modelJson.contains("api_base"))
        info.apiBase=modelJson["api_base"].get<std::string>();
    if(modelJson.contains("file_path"))
        info.filePath=modelJson["file_path"].get<std::string>();
    if(modelJson.contains("api_key"))
        info.apiKey=modelJson["api_key"].get<std::string>();
    if(modelJson.contains("examples_as_sys_msg"))
        info.examplesAsSysMsg=modelJson["examples_as_sys_msg"].get<bool>();
    if(modelJson.contains("context_window"))
        info.contextWindow=modelJson["context_window"].get<int>();
    if(modelJson.contains("max_tokens"))
        info.maxTokens=modelJson["max_tokens"].get<int>();
    if(modelJson.contains("max_input_tokens"))
        info.maxInputTokens=modelJson["max_input_tokens"].get<int>();
    if(modelJson.contains("max_output_tokens"))
        info.maxOutputTokens=modelJson["max_output_tokens"].get<int>();
    if(modelJson.contains("pricing"))
        info.pricing=modelJson["pricing"].get<Pricing>();

    // Check for duplicate
    auto it=std::find_if(m_models.begin(), m_models.end(),
        [&info](const ModelInfo &existing) { return existing.model==info.model; });

    if(it!=m_models.end())
    {
        error="Model already exists: "+info.model;
        return false;
    }

    ++s_modelsRevision;
    m_models.push_back(info);
    m_modelProviderMap[info.model]=info.provider;
    m_runtimeModels.insert(info.model);
    saveInjectedConfig(info.model);
    return true;
}

bool ModelManager::setModelApiFormat(const std::string &model, const std::string &apiFormat, std::string &error)
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    const auto existing=std::find_if(m_models.begin(), m_models.end(),
        [&model](const ModelInfo &info) { return info.model==model; });
    if(existing==m_models.end())
    {
        error="Model '"+model+"' not found";
        return false;
    }
    if(!validateModelJson({{"model", model}, {"provider", existing->provider}, {"api_format", apiFormat}}, error))
        return false;
    if(existing->apiFormat!=apiFormat)
    {
        existing->apiFormat=apiFormat;
        ++s_modelsRevision;
    }
    return true;
}

bool ModelManager::updateModelFromJson(const nlohmann::json &modelJson, std::string &error)
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    if(!modelJson.is_object()||!modelJson.contains("model")||!modelJson["model"].is_string())
    {
        error="Model config must be an object with a string 'model' field";
        return false;
    }

    const std::string modelName=modelJson["model"].get<std::string>();
    auto it=std::find_if(m_models.begin(), m_models.end(),
        [&modelName](const ModelInfo &existing) { return existing.model==modelName; });
    nlohmann::json parseJson=modelJson;
    if(!parseJson.contains("provider"))
    {
        if(it==m_models.end())
        {
            error="Missing required field: 'provider' is required when creating model '"+modelName+"'";
            return false;
        }
        parseJson["provider"]=it->provider;
    }
    if(!validateModelJson(parseJson, error))
        return false;

    ModelInfo info;
    if(!parseModelInfo(parseJson, info))
    {
        error="Failed to parse model info";
        return false;
    }

    // Parse optional fields that parseModelInfo doesn't cover
    if(modelJson.contains("mode"))
        info.mode=modelJson["mode"].get<std::string>();
    if(modelJson.contains("api_base"))
        info.apiBase=modelJson["api_base"].get<std::string>();
    if(modelJson.contains("file_path"))
        info.filePath=modelJson["file_path"].get<std::string>();
    if(modelJson.contains("api_key"))
        info.apiKey=modelJson["api_key"].get<std::string>();
    if(modelJson.contains("examples_as_sys_msg"))
        info.examplesAsSysMsg=modelJson["examples_as_sys_msg"].get<bool>();
    if(modelJson.contains("context_window"))
        info.contextWindow=modelJson["context_window"].get<int>();
    if(modelJson.contains("max_tokens"))
        info.maxTokens=modelJson["max_tokens"].get<int>();
    if(modelJson.contains("max_input_tokens"))
        info.maxInputTokens=modelJson["max_input_tokens"].get<int>();
    if(modelJson.contains("max_output_tokens"))
        info.maxOutputTokens=modelJson["max_output_tokens"].get<int>();
    if(modelJson.contains("pricing"))
        info.pricing=modelJson["pricing"].get<Pricing>();

    if(it!=m_models.end())
    {
        ModelInfo candidate=*it;
        mergeModelInfo(candidate, info, modelJson);
        info=std::move(candidate);
    }
    if(!checkCompatibility(info, error))
        return false;

    ++s_modelsRevision;
    if(it!=m_models.end())
        *it=info;
    else
    {
        m_models.push_back(info);
    }

    m_modelProviderMap[info.model]=info.provider;
    m_runtimeModels.insert(info.model);
    saveInjectedConfig(info.model);
    return true;
}

bool ModelManager::removeModel(const std::string &modelName)
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    auto it=std::find_if(m_models.begin(), m_models.end(),
        [&modelName](const ModelInfo &info) { return info.model==modelName; });

    if(it==m_models.end())
        return false;

    ++s_modelsRevision;
    m_models.erase(it);
    m_modelProviderMap.erase(modelName);

    if(m_runtimeModels.count(modelName))
    {
        m_runtimeModels.erase(modelName);
        removeInjectedConfig(modelName);
    }

    return true;
}

bool ModelManager::loadGpuBackendRules(const std::filesystem::path &filePath)
{
    spdlog::info("Loading GPU backend rules from: {}", filePath.string());

    try
    {
        std::ifstream file(filePath);

        if(!file.is_open())
        {
            spdlog::warn("Cannot open GPU backend rules file: {}", filePath.string());
            return false;
        }

        nlohmann::json j=nlohmann::json::parse(file, nullptr, true, true);

        if(!j.contains("gpu_backends")||!j["gpu_backends"].is_array())
        {
            spdlog::warn("GPU backend rules file missing 'gpu_backends' array");
            return false;
        }

        std::vector<GpuBackendRule> rules;

        for(const nlohmann::json &entry:j["gpu_backends"])
        {
            GpuBackendRule rule;
            rule.name=entry.value("name", "");

            if(entry.contains("match")&&entry["match"].is_array())
            {
                for(const nlohmann::json &m:entry["match"])
                {
                    rule.match.push_back(m.get<std::string>());
                }
            }

            if(entry.contains("disabled_backends")&&entry["disabled_backends"].is_array())
            {
                for(const nlohmann::json &d:entry["disabled_backends"])
                {
                    rule.disabledBackends.push_back(d.get<std::string>());
                }
            }

            if(entry.contains("backend_priority")&&entry["backend_priority"].is_array())
            {
                for(const nlohmann::json &bp:entry["backend_priority"])
                {
                    rule.backendPriority.push_back(bp.get<std::string>());
                }
            }

            rule.notes=entry.value("notes", "");

            if(!rule.match.empty())
            {
                spdlog::info("  GPU backend rule '{}': match=[{}], priority=[{}], disabled=[{}]",
                    rule.name,
                    [&]()
                    {
                        std::string s;
                        for(const std::string &m:rule.match) { if(!s.empty()) s+=", "; s+=m; }
                        return s;
                    }(),
                    [&]()
                    {
                        std::string s;
                        for(const std::string &p:rule.backendPriority) { if(!s.empty()) s+=", "; s+=p; }
                        return s;
                    }(),
                    [&]()
                    {
                        std::string s;
                        for(const std::string &d:rule.disabledBackends) { if(!s.empty()) s+=", "; s+=d; }
                        return s;
                    }());
                rules.push_back(std::move(rule));
            }
        }

        m_gpuBackendRules=std::move(rules);
        spdlog::info("Loaded {} GPU backend rules", m_gpuBackendRules.size());
        return true;
    }
    catch(const std::exception &e)
    {
        spdlog::warn("Failed to parse GPU backend rules: {}", e.what());
        return false;
    }
}

std::optional<GpuBackendRule> ModelManager::findGpuBackendRule(const std::string &gpuName) const
{
    std::string gpuLower=gpuName;
    std::transform(gpuLower.begin(), gpuLower.end(), gpuLower.begin(), ::tolower);

    for(const GpuBackendRule &rule:m_gpuBackendRules)
    {
        for(const std::string &pattern:rule.match)
        {
            std::string patternLower=pattern;
            std::transform(patternLower.begin(), patternLower.end(), patternLower.begin(), ::tolower);

            if(gpuLower.find(patternLower)!=std::string::npos)
            {
                return rule;
            }
        }
    }

    return std::nullopt;
}

nlohmann::json ModelManager::modelInfoToJson(const ModelInfo &info)
{
    nlohmann::json j;
    j["model"]=info.model;
    j["provider"]=info.provider;
    j["mode"]=info.mode;
    j["ranking"]=info.ranking;
    j["context_window"]=info.contextWindow;
    j["max_tokens"]=info.maxTokens;
    j["max_input_tokens"]=info.maxInputTokens;
    j["max_output_tokens"]=info.maxOutputTokens;

    if(info.apiBase.has_value())
        j["api_base"]=info.apiBase.value();
    if(info.filePath.has_value())
        j["file_path"]=info.filePath.value();
    if(info.apiKey.has_value())
        j["api_key"]=info.apiKey.value();

    if(info.pricing.prompt_token_cost>0.0||info.pricing.completion_token_cost>0.0)
    {
        j["pricing"]={
            {"prompt_token_cost", info.pricing.prompt_token_cost},
            {"completion_token_cost", info.pricing.completion_token_cost}
        };
    }

    if(info.download.has_value())
    {
        nlohmann::json dl;
        dl["url"]=info.download->url;
        dl["sha256"]=info.download->sha256;
        if(!info.download->cachePath.empty())
            dl["cachePath"]=info.download->cachePath;
        j["download"]=dl;
    }

    if(info.minClientVersion.has_value()||info.maxClientVersion.has_value())
    {
        nlohmann::json compat;
        if(info.minClientVersion.has_value())
            compat["min_client_version"]=info.minClientVersion.value();
        if(info.maxClientVersion.has_value())
            compat["max_client_version"]=info.maxClientVersion.value();
        j["compatibility"]=compat;
    }

    if(info.hardwareRequirements.has_value())
    {
        nlohmann::json hw;
        hw["min_system_ram_mb"]=info.hardwareRequirements->minSystemRamMb;
        if(!info.hardwareRequirements->parameterCount.empty())
            hw["parameter_count"]=info.hardwareRequirements->parameterCount;
        j["hardware_requirements"]=hw;
    }

    if(info.contextScaling.has_value())
    {
        j["context_scaling"]={
            {"base_context", info.contextScaling->baseContext},
            {"max_context", info.contextScaling->maxContext},
            {"vram_per_1k_context_mb", info.contextScaling->vramPer1kContextMb}
        };
    }

    if(!info.variants.empty())
    {
        nlohmann::json variants=nlohmann::json::array();
        for(const ModelVariant &v:info.variants)
        {
            nlohmann::json vj;
            vj["quantization"]=v.quantization;
            vj["file_size_mb"]=v.fileSizeMb;
            vj["min_vram_mb"]=v.minVramMb;
            vj["recommended_vram_mb"]=v.recommendedVramMb;

            if(!v.download.url.empty() || !v.download.filename.empty())
            {
                vj["download"]={
                    {"url", v.download.url},
                    {"sha256", v.download.sha256},
                    {"filename", v.download.filename}
                };
            }
            if(!v.files.empty())
            {
                nlohmann::json filesArr=nlohmann::json::array();
                for(const VariantDownload &f:v.files)
                {
                    nlohmann::json fj;
                    fj["url"]=f.url;
                    fj["sha256"]=f.sha256;
                    fj["filename"]=f.filename;
                    filesArr.push_back(fj);
                }
                vj["files"]=filesArr;
            }
            if(v.mmproj.has_value())
            {
                nlohmann::json mj;
                mj["url"]=v.mmproj->url;
                if(!v.mmproj->sha256.empty())
                    mj["sha256"]=v.mmproj->sha256;
                mj["filename"]=v.mmproj->filename;
                if(v.mmprojFileSizeMb>0)
                    mj["file_size_mb"]=v.mmprojFileSizeMb;
                vj["mmproj"]=mj;
            }
            variants.push_back(vj);
        }
        j["variants"]=variants;
    }

    if(info.loomOptions)
        j["loom_options"]=loomOptionsToJson(*info.loomOptions);

    // Runtime options
    {
        nlohmann::json ro=runtimeOptionsToJson(info.runtimeOptions);
        if(!ro.empty())
            j["runtime_options"]=ro;
    }

    // Backend priority
    if(!info.backendPriority.empty())
    {
        j["backend_priority"]=info.backendPriority;
    }

    // Disabled backends
    if(!info.disabledBackends.empty())
    {
        j["disabled_backends"]=info.disabledBackends;
    }

    // API format
    if(!info.apiFormat.empty())
    {
        j["api_format"]=info.apiFormat;
    }

    if(!info.inputModalities.empty())
    {
        j["input_modalities"]=info.inputModalities;
    }

    if(!info.loraAdapters.empty())
    {
        j["lora_adapters"]=loraAdaptersToJson(info.loraAdapters);
    }

    if(info.defaultContext>0)
    {
        j["default_context"]=info.defaultContext;
    }

    // Engine-specific option blocks (whisper / stable-diffusion / sherpa-onnx)
    if(info.whisperOptions.is_object()&&!info.whisperOptions.empty())
        j["whisper_options"]=info.whisperOptions;
    if(info.sdOptions.is_object()&&!info.sdOptions.empty())
        j["sd_options"]=info.sdOptions;
    if(info.sherpaOptions.is_object()&&!info.sherpaOptions.empty())
        j["sherpa_options"]=info.sherpaOptions;
    if(info.onnxOptions.is_object()&&!info.onnxOptions.empty())
        j["onnx_options"]=info.onnxOptions;

    return j;
}

bool ModelManager::saveOverrides(const std::filesystem::path &overridePath) const
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    if(m_runtimeModels.empty())
        return true;

    nlohmann::json models=nlohmann::json::array();
    for(const ModelInfo &info:m_models)
    {
        if(m_runtimeModels.count(info.model))
        {
            models.push_back(modelInfoToJson(info));
        }
    }

    nlohmann::json config={
        {"schema_version", MODEL_CONFIG_SCHEMA_VERSION},
        {"models", models}
    };

    // Atomic write: write to temp file, then rename
    std::filesystem::path tempPath=overridePath.string()+".tmp";

    std::ofstream file(tempPath);
    if(!file.is_open())
    {
        spdlog::error("Failed to open override file for writing: {}", tempPath.string());
        return false;
    }

    file<<config.dump(4);
    file.close();

    std::error_code ec;
    std::filesystem::rename(tempPath, overridePath, ec);
    if(ec)
    {
        spdlog::error("Failed to rename override file: {}", ec.message());
        std::filesystem::remove(tempPath, ec);
        return false;
    }

    return true;
}

std::string ModelManager::sanitizeFilename(const std::string &name)
{
    std::string result;
    result.reserve(name.size());

    for(char c:name)
    {
        if(std::isalnum(static_cast<unsigned char>(c))||c=='-'||c=='_'||c=='.')
        {
            result+=c;
        }
        else
        {
            result+='_';
        }
    }

    return result;
}

void ModelManager::setInjectedConfigDir(const std::filesystem::path &dir)
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    m_injectedConfigDir=dir;

    if(!dir.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);

        if(ec)
        {
            spdlog::error("Failed to create injected config directory '{}': {}", dir.string(), ec.message());
        }
        else
        {
            spdlog::info("Injected model configs will be persisted to: {}", dir.string());
        }
    }
}

int ModelManager::loadInjectedConfigs()
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    if(m_injectedConfigDir.empty()||!std::filesystem::exists(m_injectedConfigDir))
    {
        return 0;
    }

    int loaded=0;

    for(const auto &entry:std::filesystem::directory_iterator(m_injectedConfigDir))
    {
        if(entry.path().extension()!=".json")
            continue;

        try
        {
            std::ifstream file(entry.path());
            if(!file.is_open())
            {
                spdlog::warn("Failed to open injected config: {}", entry.path().string());
                continue;
            }

            nlohmann::json j=nlohmann::json::parse(file);

            if(!j.contains("model")||!j["model"].is_string())
            {
                spdlog::warn("Injected config missing 'model' field: {}", entry.path().string());
                continue;
            }

            std::string modelName=j["model"].get<std::string>();

            // Skip if a model with this name already exists (repo configs take precedence)
            auto existing=std::find_if(m_models.begin(), m_models.end(),
                [&modelName](const ModelInfo &info) { return info.model==modelName; });

            if(existing!=m_models.end())
            {
                spdlog::debug("Skipping injected config for '{}' — already loaded from config repo", modelName);
                continue;
            }

            std::string error;
            if(addModelFromJson(j, error))
            {
                spdlog::info("Restored injected model config: {}", modelName);
                ++loaded;
            }
            else
            {
                spdlog::warn("Failed to restore injected config '{}': {}", modelName, error);
            }
        }
        catch(const nlohmann::json::parse_error &e)
        {
            spdlog::warn("Failed to parse injected config '{}': {}", entry.path().string(), e.what());
        }
    }

    if(loaded>0)
    {
        spdlog::info("Restored {} injected model config(s) from {}", loaded, m_injectedConfigDir.string());
    }

    return loaded;
}

bool ModelManager::saveInjectedConfig(const std::string &modelName) const
{
    std::lock_guard<std::recursive_mutex> lock(s_modelsMutex);
    if(m_injectedConfigDir.empty())
        return true; // no persistence configured — not an error

    // Find the model info
    auto it=std::find_if(m_models.begin(), m_models.end(),
        [&modelName](const ModelInfo &info) { return info.model==modelName; });

    if(it==m_models.end())
        return false;

    nlohmann::json j=modelInfoToJson(*it);

    std::string filename=sanitizeFilename(modelName)+".json";
    std::filesystem::path filePath=m_injectedConfigDir/filename;
    std::filesystem::path tempPath=filePath.string()+".tmp";

    std::ofstream file(tempPath);
    if(!file.is_open())
    {
        spdlog::error("Failed to write injected config for '{}': cannot open {}", modelName, tempPath.string());
        return false;
    }

    file<<j.dump(4);
    file.close();

    std::error_code ec;
    std::filesystem::rename(tempPath, filePath, ec);

    if(ec)
    {
        spdlog::error("Failed to persist injected config for '{}': {}", modelName, ec.message());
        std::filesystem::remove(tempPath, ec);
        return false;
    }

    spdlog::info("Persisted injected model config: {} -> {}", modelName, filePath.string());
    return true;
}

bool ModelManager::removeInjectedConfig(const std::string &modelName) const
{
    if(m_injectedConfigDir.empty())
        return true;

    std::string filename=sanitizeFilename(modelName)+".json";
    std::filesystem::path filePath=m_injectedConfigDir/filename;

    std::error_code ec;
    if(std::filesystem::exists(filePath, ec))
    {
        std::filesystem::remove(filePath, ec);
        if(ec)
        {
            spdlog::error("Failed to remove injected config for '{}': {}", modelName, ec.message());
            return false;
        }
        spdlog::info("Removed injected model config: {}", filePath.string());
    }

    return true;
}

} // namespace arbiterAI
