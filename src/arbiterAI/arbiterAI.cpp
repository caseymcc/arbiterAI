#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/version.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/cacheManager.h"
#include "arbiterAI/costManager.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelFitCalculator.h"
#include "arbiterAI/telemetryCollector.h"
#include "arbiterAI/storageManager.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/providers/baseProvider.h"
#include "arbiterAI/providers/openai.h"
#include "arbiterAI/providers/anthropic.h"
#include "arbiterAI/providers/deepseek.h"
#include "arbiterAI/providers/openrouter.h"
#include "arbiterAI/providers/mock.h"
#ifdef ARBITERAI_ENABLE_LOOM
#include "arbiterAI/providers/loom.h"
#include "arbiterAI/providers/loomController.h"
#endif

#ifdef ARBITERAI_ENABLE_LLAMA
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/providers/llama.h"
#endif

#ifdef ARBITERAI_ENABLE_WHISPER
#include "arbiterAI/providers/whisper.h"
#endif

#ifdef ARBITERAI_ENABLE_STABLE_DIFFUSION
#include "arbiterAI/providers/stableDiffusion.h"
#endif

#ifdef ARBITERAI_ENABLE_VIBEVOICE
#include "arbiterAI/providers/vibevoice.h"
#endif
#ifdef ARBITERAI_ENABLE_QWEN_TTS
#include "arbiterAI/providers/qwenTts.h"
#endif
#ifdef ARBITERAI_ENABLE_PARAKEET
#include "arbiterAI/providers/parakeet.h"
#endif

#ifdef ARBITERAI_ENABLE_ORPHEUS
#include "arbiterAI/providers/orpheus.h"
#endif

#ifdef ARBITERAI_ENABLE_SHERPA
#include "arbiterAI/providers/sherpaOnnx.h"
#endif
#ifdef ARBITERAI_ENABLE_ONNX_GENAI
#include "arbiterAI/providers/onnxGenai.h"
#endif

#include <mutex>
#include <memory>

namespace arbiterAI
{

// ========== Version ==========

VersionInfo ArbiterAI::getVersion()
{
    return arbiterAI::getVersion();
}

// Forward declaration
static std::unique_ptr<BaseProvider> createProvider(const std::string &provider);

ArbiterAI &ArbiterAI::instance()
{
    static ArbiterAI instance;
    return instance;
}

ArbiterAI::ArbiterAI(
    bool enableCache,
    const std::filesystem::path &cacheDir,
    std::chrono::seconds ttl,
    double spendingLimit,
    const std::filesystem::path &costStateFile)
{
#ifdef ARBITERAI_ENABLE_LOOM
    m_loomProvider=std::make_shared<Loom>();
#endif
    if(enableCache)
    {
        m_cacheManager=std::make_unique<CacheManager>(cacheDir, ttl);
    }
    if(spendingLimit>=0.0&&!costStateFile.empty())
    {
        m_costManager=std::make_unique<CostManager>(costStateFile, spendingLimit);
    }
}

ArbiterAI::~ArbiterAI()
{
}

ErrorCode ArbiterAI::initialize(const std::vector<std::filesystem::path> &configPaths, const RemoteConfigOptions &remoteConfig)
{
    ModelManager::instance().setRemoteConfigOptions(remoteConfig);
    return initialize(configPaths);
}

ErrorCode ArbiterAI::initialize(const std::vector<std::filesystem::path> &configPaths)
{
    if(!ModelManager::instance().initialize(configPaths))
    {
        return ErrorCode::InvalidRequest;
    }

#ifdef ARBITERAI_ENABLE_LOOM
    const ErrorCode loomStart=detail::LoomController::instance().start().code;
    if(loomStart != ErrorCode::Success)
        return loomStart;
#endif

    // Load connection configurations from arbiterAI config files in configPaths
    for(const auto &configPath : configPaths)
    {
        auto connectionConfigFile = configPath / "connections.json";
        if(std::filesystem::exists(connectionConfigFile))
        {
            loadProviderConfig(connectionConfigFile);
        }
    }

    initialized=true;

    // Note: StorageManager is initialized by the application (e.g., server main.cpp)
    // with the user-configured models directory path, not here.

    return ErrorCode::Success;
}

bool ArbiterAI::doesModelNeedApiKey(const std::string &model)
{
    auto provider=ModelManager::instance().getProvider(model);

    if(!provider)
    {
        return false;
    }

    return *provider=="openai";
}

bool ArbiterAI::supportModelDownload(const std::string &provider)
{
#ifdef ARBITERAI_ENABLE_LLAMA
    if(provider=="llama")
    {
        return true;
    }
#endif
    return false;
}

std::unique_ptr<BaseProvider> createProvider(const std::string &provider)
{
    if(provider=="openai")
    {
        return std::make_unique<OpenAI>();
    }
    else if(provider=="anthropic")
    {
        return std::make_unique<Anthropic>();
    }
    else if(provider=="deepseek")
    {
        return std::make_unique<Deepseek>();
    }
#ifdef ARBITERAI_ENABLE_LLAMA
    else if(provider=="llama")
    {
        return std::make_unique<Llama>();
    }
#endif
#ifdef ARBITERAI_ENABLE_WHISPER
    else if(provider=="whisper")
    {
        return std::make_unique<Whisper>();
    }
#endif
#ifdef ARBITERAI_ENABLE_STABLE_DIFFUSION
    else if(provider=="stable-diffusion")
    {
        return std::make_unique<StableDiffusion>();
    }
#endif
#ifdef ARBITERAI_ENABLE_VIBEVOICE
    else if(provider=="vibevoice")
    {
        return std::make_unique<VibeVoice>();
    }
#endif
#ifdef ARBITERAI_ENABLE_QWEN_TTS
    else if(provider=="qwen-tts")
    {
        return std::make_unique<QwenTts>();
    }
#endif
#ifdef ARBITERAI_ENABLE_PARAKEET
    else if(provider=="parakeet")
    {
        return std::make_unique<Parakeet>();
    }
#endif
#ifdef ARBITERAI_ENABLE_ORPHEUS
    else if(provider=="orpheus")
    {
        return std::make_unique<Orpheus>();
    }
#endif
#ifdef ARBITERAI_ENABLE_SHERPA
    else if(provider=="sherpa-onnx")
    {
        return std::make_unique<SherpaOnnx>();
    }
#endif
#ifdef ARBITERAI_ENABLE_ONNX_GENAI
    else if(provider=="onnx-genai")
    {
        return std::make_unique<OnnxGenai>();
    }
#endif
#ifdef ARBITERAI_ENABLE_LOOM
    else if(provider=="loom")
    {
        return std::make_unique<Loom>();
    }
#endif
    else if(provider=="openrouter")
    {
        return std::make_unique<OpenRouter_LLM>();
    }
    else if(provider=="mock")
    {
        return std::make_unique<Mock>();
    }
    return nullptr;
}

namespace
{
std::shared_ptr<BaseProvider> getProvider(ArbiterAI &arbiter, const std::string &providerName, const std::string &modelName = "")
{
#ifdef ARBITERAI_ENABLE_LOOM
    if(providerName == "loom")
        return arbiter.getSharedProvider(providerName);
#endif
    // First check if this model is registered to a specific connection
    if(!modelName.empty())
    {
        auto connectionIt = arbiter.connectionModels.find(modelName);
        if(connectionIt != arbiter.connectionModels.end())
        {
            // Use the connection-specific provider
            auto providerIt = arbiter.providers.find(connectionIt->second);
            if(providerIt != arbiter.providers.end())
            {
                return std::shared_ptr<BaseProvider>(std::shared_ptr<void>{}, providerIt->second.get());
            }
        }
    }

    // Check if we already have a Provider instance for this provider. Startup
    // loads ask for providers while requests do.
    static std::mutex providersMutex;
    std::lock_guard<std::mutex> lock(providersMutex);
    auto it=arbiter.providers.find(providerName);

    if(it==arbiter.providers.end())
    {
        // Create new Provider instance
        auto provider=createProvider(providerName);

        if(!provider)
        {
            return nullptr;
        }
        auto models=ModelManager::instance().getModels(providerName);
        provider->initialize(models);
        it=arbiter.providers.emplace(providerName, std::move(provider)).first;
    }

    return std::shared_ptr<BaseProvider>(std::shared_ptr<void>{}, it->second.get());
}

// Providers that run on this machine's CPU/GPU, and so wait while the
// ComputeGate is closed. Cloud providers are never held.
bool isLocalProvider(const std::string &provider)
{
    return provider=="llama"||provider=="whisper"||provider=="stable-diffusion"||provider=="vibevoice"||provider=="qwen-tts"||provider=="parakeet"
        ||provider=="orpheus"||provider=="sherpa-onnx"||provider=="onnx-genai"||provider=="loom";
}

void waitForCompute(const ModelInfo &modelInfo, const std::function<void()> &onWaiting=nullptr)
{
    if(isLocalProvider(modelInfo.provider))
        ComputeGate::instance().waitOpen(nullptr, onWaiting);
}
}

ErrorCode ArbiterAI::completion(const CompletionRequest &request, CompletionResponse &response)
{
    if (!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(request.model);
    if(!validCompletionProviderControls(request, modelInfo?modelInfo->provider:""))
        return ErrorCode::InvalidRequest;
    if(!validCompletionThinking(request, modelInfo?modelInfo->provider:"", modelInfo?modelInfo->apiFormat:""))
        return ErrorCode::InvalidRequest;
    if(!validCompletionOutputLimit(request, modelInfo?modelInfo->provider:"",
        modelInfo && modelInfo->loomOptions ? modelInfo->loomOptions->bounds.contextTokens : 0))
        return ErrorCode::InvalidRequest;
    std::string checkpointError;
    if(!checkMessageCheckpoints(request.messages, checkpointError))
        return ErrorCode::InvalidRequest;
    std::string imageError;
#ifdef ARBITERAI_ENABLE_LOOM
    if(modelInfo && modelInfo->provider=="loom" && !checkLoomImageParts(request, *modelInfo, imageError))
        return ErrorCode::InvalidRequest;
#endif
    if(modelInfo && modelInfo->provider=="llama" && !checkImageParts(request.messages, imageError))
        return ErrorCode::InvalidRequest;

    if(m_cacheManager && request.max_tokens!=0)
    {
        auto cachedResponse=m_cacheManager->get(request);
        if(cachedResponse)
        {
#ifdef ARBITERAI_ENABLE_LLAMA
            if(modelInfo && modelInfo->provider=="llama" && request.enable_thinking.has_value())
            {
                Llama validation;
                const ErrorCode valid=validation.validateThinkingRequest(request, *modelInfo);
                if(valid!=ErrorCode::Success)
                    return valid;
            }
#endif
            response=*cachedResponse;
            return ErrorCode::Success;
        }
    }

    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    if(m_costManager)
    {
        double estimatedCost=0.0;
        if(modelInfo->pricing.prompt_token_cost>0)
        {
            // A very simple estimation
            int totalPromptTokens=0;
            for(const auto &msg:request.messages)
            {
                totalPromptTokens+=msg.content.length()/4; // Rough estimate
            }
            estimatedCost=totalPromptTokens*modelInfo->pricing.prompt_token_cost;
        }
        if(!m_costManager->canProceed(estimatedCost))
        {
            return ErrorCode::GenerationError; // Or a more specific error code
        }
    }

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, request.model);

    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }

    waitForCompute(*modelInfo);
    auto result=provider->completion(request, *modelInfo, response);

    if(result==ErrorCode::Success)
    {
        if(m_cacheManager && request.max_tokens!=0)
        {
            m_cacheManager->put(request, response);
        }
        if(m_costManager)
        {
            m_costManager->recordCost(response.cost);
        }
    }

    return result;
}

ErrorCode ArbiterAI::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback)
{
    return streamingCompletion(request, callback, nullptr);
}

ErrorCode ArbiterAI::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback,
    std::function<void()> waitCallback)
{
    if (!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(request.model);
    if(!validCompletionProviderControls(request, modelInfo?modelInfo->provider:""))
        return ErrorCode::InvalidRequest;
    if(!validCompletionThinking(request, modelInfo?modelInfo->provider:"", modelInfo?modelInfo->apiFormat:""))
        return ErrorCode::InvalidRequest;
    if(!validCompletionOutputLimit(request, modelInfo?modelInfo->provider:"",
        modelInfo && modelInfo->loomOptions ? modelInfo->loomOptions->bounds.contextTokens : 0))
        return ErrorCode::InvalidRequest;
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    std::string checkpointError;
    if(!checkMessageCheckpoints(request.messages, checkpointError))
        return ErrorCode::InvalidRequest;
    std::string imageError;
#ifdef ARBITERAI_ENABLE_LOOM
    if(modelInfo->provider=="loom" && !checkLoomImageParts(request, *modelInfo, imageError))
        return ErrorCode::InvalidRequest;
#endif
    if(modelInfo->provider=="llama" && !checkImageParts(request.messages, imageError))
        return ErrorCode::InvalidRequest;

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, request.model);

    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }

    waitForCompute(*modelInfo, waitCallback);

    if(waitCallback)
    {
        return provider->streamingCompletion(request, callback, waitCallback);
    }
    return provider->streamingCompletion(request, callback);
}

std::vector<CompletionResponse> ArbiterAI::batchCompletion(const std::vector<CompletionRequest> &requests)
{
    std::vector<CompletionResponse> allResponses(requests.size());
    std::vector<int> originalIndices(requests.size());
    std::vector<CompletionRequest> uncachedRequests;
    std::map<int, int> uncachedRequestIndexMap; // Maps original index to uncached index

    if (!initialized)
    {
        return allResponses; // Return responses with default/error state
    }

    // First, try to fulfill requests from cache and check cost
    for(size_t i=0; i<requests.size(); ++i)
    {
        originalIndices[i]=i;
        std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(requests[i].model);
        if(!validCompletionProviderControls(requests[i], modelInfo?modelInfo->provider:""))
            continue;
        if(!validCompletionThinking(requests[i], modelInfo?modelInfo->provider:"", modelInfo?modelInfo->apiFormat:""))
            continue;
        if(!validCompletionOutputLimit(requests[i], modelInfo?modelInfo->provider:"",
            modelInfo && modelInfo->loomOptions ? modelInfo->loomOptions->bounds.contextTokens : 0))
            continue;
        std::string checkpointError;
        if(!checkMessageCheckpoints(requests[i].messages, checkpointError))
            continue;
        std::string imageError;
#ifdef ARBITERAI_ENABLE_LOOM
        if(modelInfo && modelInfo->provider=="loom" && !checkLoomImageParts(requests[i], *modelInfo, imageError))
            continue;
#endif
        if(modelInfo && modelInfo->provider=="llama" && !checkImageParts(requests[i].messages, imageError))
            continue;

        if(m_cacheManager && requests[i].max_tokens!=0)
        {
            auto cachedResponse=m_cacheManager->get(requests[i]);
            if(cachedResponse)
            {
#ifdef ARBITERAI_ENABLE_LLAMA
                if(modelInfo && modelInfo->provider=="llama" && requests[i].enable_thinking.has_value())
                {
                    Llama validation;
                    if(validation.validateThinkingRequest(requests[i], *modelInfo)!=ErrorCode::Success)
                        continue;
                }
#endif
                allResponses[i]=*cachedResponse;
                continue;
            }
        }

        if(!modelInfo)
        {
            // Mark as error or skip
            continue;
        }

        if(m_costManager)
        {
            double estimatedCost=0.0;
            if(modelInfo->pricing.prompt_token_cost>0)
            {
                int totalPromptTokens=0;
                for(const auto &msg:requests[i].messages)
                {
                    totalPromptTokens+=msg.content.length()/4; // Rough estimate
                }
                estimatedCost=totalPromptTokens*modelInfo->pricing.prompt_token_cost;
            }
            if(!m_costManager->canProceed(estimatedCost))
            {
                // Mark as error or skip
                continue;
            }
        }

        uncachedRequestIndexMap[i]=uncachedRequests.size();
        uncachedRequests.push_back(requests[i]);
    }

    if(uncachedRequests.empty())
    {
        return allResponses;
    }

    // Group uncached requests by model
    std::map<std::string, std::vector<CompletionRequest>> requestsByModel;
    std::map<std::string, std::vector<int>> originalIndicesByModel;

    for(size_t i=0; i<requests.size(); ++i)
    {
        if(uncachedRequestIndexMap.count(i))
        {
            requestsByModel[requests[i].model].push_back(requests[i]);
            originalIndicesByModel[requests[i].model].push_back(i);
        }
    }

    for(auto const &[modelName, modelRequests]:requestsByModel)
    {
        std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(modelName);
        if(!modelInfo)
        {
            // Handle unknown model for all requests in this group
            continue;
        }

        std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, modelName);
        if(!provider)
        {
            // Handle unsupported provider
            continue;
        }

        waitForCompute(*modelInfo);
        std::vector<CompletionResponse> providerResponses=provider->batchCompletion(modelRequests);

        // Place responses back in the correct positions and cache them
        const auto &originalIdxs=originalIndicesByModel.at(modelName);
        for(size_t i=0; i<providerResponses.size(); ++i)
        {
            int originalIndex=originalIdxs[i];
            allResponses[originalIndex]=providerResponses[i];
            const bool warming=requests[originalIndex].max_tokens==0;
            // Inherited batch dispatch returns an empty result on failure.
            const bool warmed=warming && !providerResponses[i].model.empty()
                && providerResponses[i].provider=="llama" && providerResponses[i].finishReason=="length";
            if(!providerResponses[i].text.empty() || warmed)
            {
                if(m_cacheManager && !warming)
                {
                    m_cacheManager->put(requests[originalIndex], providerResponses[i]);
                }
                if(m_costManager)
                {
                    m_costManager->recordCost(providerResponses[i].cost);
                }
            }
        }
    }

    return allResponses;
}

ErrorCode ArbiterAI::getEmbeddings(const EmbeddingRequest &request, EmbeddingResponse &response)
{
    if (!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    if(request.dimensions && modelInfo->provider != "loom")
        return ErrorCode::InvalidRequest;

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, request.model);

    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }

    waitForCompute(*modelInfo);
    return provider->getEmbeddings(request, response);
}

ErrorCode ArbiterAI::transcribe(const AudioTranscriptionRequest &request, AudioTranscriptionResponse &response)
{
    if(!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, request.model);
    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }

    waitForCompute(*modelInfo);

    auto start=std::chrono::steady_clock::now();
    ErrorCode result=provider->transcribe(request, *modelInfo, response);
    if(result==ErrorCode::Success)
    {
        if(response.cost==0.0
            && modelInfo->pricing.audio_input_cost_per_second>0.0 && response.duration>0.0)
        {
            response.cost=response.duration*modelInfo->pricing.audio_input_cost_per_second;
        }

        InferenceStats stats;
        stats.model=request.model;
        stats.modality=modes::Transcription;
        stats.audioSeconds=response.duration;
        stats.cost=response.cost;
        stats.totalTimeMs=std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now()-start).count();
        if(stats.totalTimeMs>0.0 && response.duration>0.0)
            stats.realtimeFactor=response.duration/(stats.totalTimeMs/1000.0);
        stats.timestamp=std::chrono::system_clock::now();
        TelemetryCollector::instance().recordInference(stats);
    }
    return result;
}

ErrorCode ArbiterAI::embedAudio(const AudioEmbeddingRequest &request, AudioEmbeddingResponse &response)
{
    if(!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, request.model);
    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }

    waitForCompute(*modelInfo);

    auto start=std::chrono::steady_clock::now();
    ErrorCode result=provider->embedAudio(request, *modelInfo, response);
    if(result==ErrorCode::Success)
    {
        InferenceStats stats;
        stats.model=request.model;
        stats.modality=modes::AudioEmbedding;
        stats.audioSeconds=response.duration;
        stats.totalTimeMs=std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now()-start).count();
        stats.timestamp=std::chrono::system_clock::now();
        TelemetryCollector::instance().recordInference(stats);
    }
    return result;
}

ErrorCode ArbiterAI::classifyAudio(const AudioClassificationRequest &request, AudioClassificationResponse &response)
{
    if(!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, request.model);
    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }

    waitForCompute(*modelInfo);

    auto start=std::chrono::steady_clock::now();
    ErrorCode result=provider->classifyAudio(request, *modelInfo, response);
    if(result==ErrorCode::Success)
    {
        InferenceStats stats;
        stats.model=request.model;
        stats.modality=modes::AudioClassification;
        stats.audioSeconds=response.duration;
        stats.totalTimeMs=std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now()-start).count();
        stats.timestamp=std::chrono::system_clock::now();
        TelemetryCollector::instance().recordInference(stats);
    }
    return result;
}

ErrorCode ArbiterAI::synthesizeSpeech(const SpeechRequest &request, SpeechResponse &response)
{
    if(!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, request.model);
    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }

    waitForCompute(*modelInfo);

    auto start=std::chrono::steady_clock::now();
    ErrorCode result=provider->synthesizeSpeech(request, *modelInfo, response);
    if(result==ErrorCode::Success)
    {
        if(response.cost==0.0 && modelInfo->pricing.audio_output_cost_per_character>0.0)
        {
            response.cost=static_cast<double>(request.input.length())
                *modelInfo->pricing.audio_output_cost_per_character;
        }

        InferenceStats stats;
        stats.model=request.model;
        stats.modality=modes::Speech;
        stats.audioCharacters=static_cast<int>(request.input.length());
        stats.audioSeconds=response.duration;
        stats.cost=response.cost;
        stats.totalTimeMs=std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now()-start).count();
        if(stats.totalTimeMs>0.0)
            stats.realtimeFactor=response.duration/(stats.totalTimeMs/1000.0);
        stats.timestamp=std::chrono::system_clock::now();
        TelemetryCollector::instance().recordInference(stats);
    }
    return result;
}

ErrorCode ArbiterAI::createVoice(const VoiceRequest &request, VoiceInfo &voice)
{
    if(!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, request.model);
    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }

    waitForCompute(*modelInfo);
    return provider->createVoice(request, *modelInfo, voice);
}

ErrorCode ArbiterAI::listVoices(const std::string &model, std::vector<VoiceInfo> &voices)
{
    if(!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(model);
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, model);
    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }
    return provider->listVoices(*modelInfo, voices);
}

ErrorCode ArbiterAI::deleteVoice(const std::string &model, const std::string &name)
{
    if(!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(model);
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, model);
    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }
    return provider->deleteVoice(name, *modelInfo);
}

ErrorCode ArbiterAI::generateImage(const ImageGenerationRequest &request, ImageGenerationResponse &response)
{
    if(!initialized)
    {
        return ErrorCode::InvalidRequest;
    }

    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, request.model);
    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }

    waitForCompute(*modelInfo);

    auto start=std::chrono::steady_clock::now();
    ErrorCode result=provider->generateImage(request, *modelInfo, response);
    if(result==ErrorCode::Success)
    {
        if(response.cost==0.0 && modelInfo->pricing.image_cost>0.0)
        {
            response.cost=static_cast<double>(response.images.size())*modelInfo->pricing.image_cost;
        }

        InferenceStats stats;
        stats.model=request.model;
        stats.modality=modes::Image;
        stats.imagesGenerated=static_cast<int>(response.images.size());
        stats.imageSteps=request.steps.value_or(0);
        stats.cost=response.cost;
        stats.totalTimeMs=std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now()-start).count();
        if(stats.totalTimeMs>0.0 && stats.imageSteps>0)
        {
            double totalSteps=static_cast<double>(stats.imageSteps)*stats.imagesGenerated;
            stats.stepsPerSecond=totalSteps/(stats.totalTimeMs/1000.0);
        }
        stats.timestamp=std::chrono::system_clock::now();
        TelemetryCollector::instance().recordInference(stats);
    }
    return result;
}

ErrorCode ArbiterAI::getDownloadStatus(const std::string &modelName, std::string &error)
{
    std::optional<ModelInfo> modelInfo=ModelManager::instance().getModelInfo(modelName);
    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    std::shared_ptr<BaseProvider> provider=getProvider(*this, modelInfo->provider, modelName);

    if(provider)
    {
        auto status=provider->getDownloadStatus(modelName, error);
        switch(status)
        {
        case DownloadStatus::NotApplicable:
        case DownloadStatus::NotStarted:
            return ErrorCode::Success;
        case DownloadStatus::Pending:
        case DownloadStatus::InProgress:
            return ErrorCode::ModelDownloading;
        case DownloadStatus::Completed:
            return ErrorCode::Success;
        case DownloadStatus::Failed:
            return ErrorCode::ModelDownloadFailed;
        }
    }
    return ErrorCode::UnsupportedProvider;
}

// ========== ChatClient Factory Methods ==========

std::shared_ptr<ChatClient> ArbiterAI::createChatClient(const ChatConfig& config)
{
    if (!initialized)
    {
        return nullptr;
    }

    // Get model info
    std::optional<ModelInfo> modelInfo = ModelManager::instance().getModelInfo(config.model);
    if (!modelInfo)
    {
        return nullptr;
    }

    // Get or create provider
    auto provider = getSharedProvider(modelInfo->provider);
    if (!provider)
    {
        return nullptr;
    }

    // Create and return the ChatClient
    return std::make_shared<ChatClient>(config, provider, *modelInfo);
}

std::shared_ptr<ChatClient> ArbiterAI::createChatClient(const std::string& model)
{
    ChatConfig config;
    config.model = model;
    return createChatClient(config);
}

std::shared_ptr<BaseProvider> ArbiterAI::getSharedProvider(const std::string& providerName)
{
#ifdef ARBITERAI_ENABLE_LOOM
    // Retain the same translator for diagnostics, with owning request/client
    // handles through native drain and result delivery.
    if(providerName == "loom")
        return m_loomProvider;
#endif
    // Check if we already have a provider instance
    auto it = providers.find(providerName);

    if (it == providers.end())
    {
        // Create new provider instance
        auto provider = createProvider(providerName);

        if (!provider)
        {
            return nullptr;
        }

        auto models = ModelManager::instance().getModels(providerName);
        provider->initialize(models);

        it = providers.emplace(providerName, std::move(provider)).first;
    }

    // Return a shared_ptr that doesn't own the pointer (the unique_ptr in providers owns it)
    // This is safe as long as ArbiterAI outlives all ChatClients
    return std::shared_ptr<BaseProvider>(std::shared_ptr<void>{}, it->second.get());
}

// ========== Model Information Methods ==========

ErrorCode ArbiterAI::getModelInfo(const std::string& modelName, ModelInfo& info)
{
    auto modelInfo = ModelManager::instance().getModelInfo(modelName);
    if (!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }
    info = *modelInfo;
    return ErrorCode::Success;
}

ErrorCode ArbiterAI::getAvailableModels(std::vector<std::string>& models)
{
    auto allModels = ModelManager::instance().getModelsByRanking();
    models.clear();
    models.reserve(allModels.size());
    for (const auto& m : allModels)
    {
        models.push_back(m.model);
    }
    return ErrorCode::Success;
}

// ========== Local Model Management ==========

ErrorCode ArbiterAI::loadModel(const std::string &model, const std::string &variant, int contextSize,
    const RuntimeOptions *optionsOverride, const std::vector<int> &targetDevices)
{
    const std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(model);
#ifdef ARBITERAI_ENABLE_LOOM
    if(info && info->provider == "loom")
    {
        if(!info->loomOptions || optionsOverride || !targetDevices.empty() ||
            (!variant.empty() && variant != info->loomOptions->variant) ||
            (contextSize != 0 && contextSize != info->loomOptions->bounds.contextTokens))
            return ErrorCode::InvalidRequest;
        return detail::LoomController::instance().load(*info).code;
    }
#endif
    // The speech engines hold their own models; variant, context and devices
    // are llama.cpp settings.
    if(info && (info->provider=="qwen-tts" || info->provider=="parakeet"))
    {
        const std::shared_ptr<BaseProvider> provider=getProvider(*this, info->provider, model);

        return provider ? provider->loadModel(*info) : ErrorCode::UnsupportedProvider;
    }
#ifdef ARBITERAI_ENABLE_LLAMA
    RuntimeOptions opts;
    if(optionsOverride)
        opts=*optionsOverride;
    return ModelRuntime::instance().loadModel(model, variant, contextSize, opts, targetDevices,
        optionsOverride!=nullptr);
#else
    return ErrorCode::NotImplemented;
#endif
}

ErrorCode ArbiterAI::unloadModel(const std::string &model)
{
#ifdef ARBITERAI_ENABLE_LOOM
    // Consult actual ownership, even if configuration was removed or changed.
    const detail::LoomResult retired=detail::LoomController::instance().unload(model);
    if(retired.code != ErrorCode::ModelNotLoaded)
        return retired.code;
    const std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(model);
    if(info && info->provider == "loom")
        return retired.code;
#endif
#ifdef ARBITERAI_ENABLE_LLAMA
    return ModelRuntime::instance().unloadModel(model);
#else
    return ErrorCode::NotImplemented;
#endif
}

std::vector<LoadedModel> ArbiterAI::getLoadedModels()
{
    std::vector<LoadedModel> models;
#ifdef ARBITERAI_ENABLE_LLAMA
    models=ModelRuntime::instance().getModelStates();
#endif
#ifdef ARBITERAI_ENABLE_LOOM
    const std::vector<LoadedModel> loom=detail::LoomController::instance().loaded();
    models.insert(models.end(), loom.begin(), loom.end());
#endif
    return models;
}

#ifdef ARBITERAI_ENABLE_LLAMA
ErrorCode ArbiterAI::downloadModel(const std::string &model, const std::string &variant)
{
    return ModelRuntime::instance().downloadModel(model, variant);
}

ErrorCode ArbiterAI::cancelDownload(const std::string &model)
{
    return ModelRuntime::instance().cancelDownload(model);
}

void ArbiterAI::setMaxConcurrentDownloads(int max)
{
    ModelRuntime::instance().setMaxConcurrentDownloads(max);
}

int ArbiterAI::getMaxConcurrentDownloads() const
{
    return ModelRuntime::instance().getMaxConcurrentDownloads();
}

ErrorCode ArbiterAI::pinModel(const std::string &model)
{
    return ModelRuntime::instance().pinModel(model);
}

ErrorCode ArbiterAI::unpinModel(const std::string &model)
{
    return ModelRuntime::instance().unpinModel(model);
}

ErrorCode ArbiterAI::lockModel(const std::string &model)
{
    return ModelRuntime::instance().lockModel(model);
}

ErrorCode ArbiterAI::unlockModel(const std::string &model)
{
    return ModelRuntime::instance().unlockModel(model);
}

std::vector<ModelFit> ArbiterAI::getLocalModelCapabilities()
{
    return ModelRuntime::instance().getLocalModelCapabilities();
}

#else
ErrorCode ArbiterAI::downloadModel(const std::string &, const std::string &) { return ErrorCode::NotImplemented; }
ErrorCode ArbiterAI::cancelDownload(const std::string &) { return ErrorCode::NotImplemented; }
void ArbiterAI::setMaxConcurrentDownloads(int) {}
int ArbiterAI::getMaxConcurrentDownloads() const { return 0; }
ErrorCode ArbiterAI::pinModel(const std::string &) { return ErrorCode::NotImplemented; }
ErrorCode ArbiterAI::unpinModel(const std::string &) { return ErrorCode::NotImplemented; }
ErrorCode ArbiterAI::lockModel(const std::string &) { return ErrorCode::NotImplemented; }
ErrorCode ArbiterAI::unlockModel(const std::string &) { return ErrorCode::NotImplemented; }
std::vector<ModelFit> ArbiterAI::getLocalModelCapabilities() { return {}; }
#endif

// ========== Telemetry ==========

SystemSnapshot ArbiterAI::getTelemetrySnapshot() const
{
    return TelemetryCollector::instance().getSnapshot();
}

std::vector<InferenceStats> ArbiterAI::getInferenceHistory(std::chrono::minutes window, size_t minCount) const
{
    return TelemetryCollector::instance().getHistory(window, minCount);
}

ErrorCode ArbiterAI::shutdown()
{
#ifdef ARBITERAI_ENABLE_LOOM
    const ErrorCode loomStop=detail::LoomController::instance().shutdown().code;
    if(loomStop != ErrorCode::Success)
        return loomStop;
#endif
    StorageManager::instance().shutdown();
#ifdef ARBITERAI_ENABLE_LLAMA
    InferenceScheduler::instance().shutdown();
    ModelRuntime::instance().shutdown();
#endif
    providers.clear();
    initialized = false;
    return ErrorCode::Success;
}

void ArbiterAI::loadProviderConfig(const std::filesystem::path& configPath)
{
    try
    {
        std::ifstream file(configPath);
        if(!file.is_open())
        {
            return;
        }

        nlohmann::json config;
        file >> config;

        if(!config.contains("connections") || !config["connections"].is_array())
        {
            return;
        }

        for(const auto& connectionJson : config["connections"])
        {
            if(!connectionJson.contains("name") || !connectionJson.contains("provider"))
                continue;

            std::string connectionName = connectionJson["name"].get<std::string>();
            std::string providerType = connectionJson["provider"].get<std::string>();
            
            // Get or create the provider for this connection
            BaseProvider* provider = nullptr;
            auto it = providers.find(connectionName);
            if(it == providers.end())
            {
                // Create provider instance based on provider type
                auto newProvider = createProvider(providerType);
                if(!newProvider)
                    continue;
                
                // Initialize the provider with models from ModelManager
                auto models = ModelManager::instance().getModels(providerType);
                newProvider->initialize(models);
                
                providers[connectionName] = std::move(newProvider);
                provider = providers[connectionName].get();
            }
            else
            {
                provider = it->second.get();
            }

            if(!provider)
                continue;

            // Set API URL if provided
            if(connectionJson.contains("api_url"))
            {
                std::string apiUrl = connectionJson["api_url"].get<std::string>();
                provider->setApiUrl(apiUrl);
            }

            // Set API key if provided
            if(connectionJson.contains("api_key"))
            {
                std::string apiKey = connectionJson["api_key"].get<std::string>();
                provider->setApiKey(apiKey);
            }

            // Register models for this connection
            if(connectionJson.contains("models") && connectionJson["models"].is_array())
            {
                for(const auto& modelName : connectionJson["models"])
                {
                    if(modelName.is_string())
                    {
                        // Register this model to use this connection (provider instance)
                        std::string model = modelName.get<std::string>();
                        connectionModels[model] = connectionName;
                    }
                }
            }
        }
    }
    catch(const std::exception& e)
    {
        // Silently ignore errors - provider config is optional
    }
}

} // namespace arbiterAI
