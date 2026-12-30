/**
 * @file chatClient.cpp
 * @brief Implementation of ChatClient class
 */

#include "arbiterAI/chatClient.h"
#include "arbiterAI/providers/baseProvider.h"
#include "arbiterAI/cacheManager.h"
#ifdef ARBITERAI_ENABLE_LOOM
#include "arbiterAI/providers/loom.h"
#endif
#ifdef ARBITERAI_ENABLE_LLAMA
#include "arbiterAI/providers/llama.h"
#endif

#include <random>
#include <sstream>
#include <iomanip>
#include <chrono>

namespace arbiterAI
{

namespace
{
    /**
     * @brief Generate a unique session ID
     */
    std::string generateSessionId()
    {
        auto now = std::chrono::system_clock::now();
        auto timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count();

        std::random_device rd;
        std::mt19937 gen(rd());
        std::uniform_int_distribution<> dis(0, 0xFFFF);

        std::stringstream ss;
        ss << "chat_" << std::hex << timestamp << "_" << dis(gen);
        return ss.str();
    }
}

ChatClient::ChatClient(const ChatConfig& config,
                       std::shared_ptr<BaseProvider> provider,
                       const ModelInfo& modelInfo)
    : m_config(config)
    , m_modelInfo(modelInfo)
    , m_sessionId(generateSessionId())
    , m_provider(provider)
    , m_stats{}
{
    // Initialize session-level cache if enabled
    if (m_config.enableCache)
    {
        std::filesystem::path cachePath = std::filesystem::temp_directory_path() / "arbiterai_cache" / m_sessionId;
        m_cache = std::make_unique<CacheManager>(cachePath, m_config.cacheTTL);
    }

    initializeSession();
}

void ChatClient::initializeSession()
{
    // Add system prompt if configured
    if (m_config.systemPrompt.has_value() && !m_config.systemPrompt.value().empty())
    {
        Message systemMsg;
        systemMsg.role = "system";
        systemMsg.content = m_config.systemPrompt.value();
        m_history.push_back(systemMsg);
    }
}

// ========== Completion Methods ==========

ErrorCode ChatClient::completion(const CompletionRequest& request, CompletionResponse& response)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    // Validate the complete local conversation before a cache or provider sees it.
    CompletionRequest fullRequest = buildRequest(request);
    if(!validCompletionProviderControls(fullRequest, m_modelInfo.provider))
        return ErrorCode::InvalidRequest;
    if(!validCompletionThinking(fullRequest, m_modelInfo.provider, m_modelInfo.apiFormat))
        return ErrorCode::InvalidRequest;
    if(!validCompletionOutputLimit(fullRequest, m_modelInfo.provider,
        m_modelInfo.loomOptions ? m_modelInfo.loomOptions->bounds.contextTokens : 0))
        return ErrorCode::InvalidRequest;
    std::string checkpointError;
    if(!checkMessageCheckpoints(fullRequest.messages, checkpointError))
        return ErrorCode::InvalidRequest;
    std::string imageError;
#ifdef ARBITERAI_ENABLE_LOOM
    if(m_modelInfo.provider=="loom" && !checkLoomImageParts(fullRequest, m_modelInfo, imageError))
        return ErrorCode::InvalidRequest;
#endif
    if(m_modelInfo.provider=="llama" && !checkImageParts(fullRequest.messages, imageError))
    {
        return ErrorCode::InvalidRequest;
    }

    // Local history must obey the model's input modalities too.
    const std::vector<Message> &imageMessages=m_modelInfo.provider=="llama"
        ?fullRequest.messages:request.messages;
    if (hasImageContent(imageMessages) && !m_modelInfo.supportsImageInput())
    {
        return ErrorCode::InvalidRequest;
    }

    // Check cache first if enabled
    const bool warming=fullRequest.max_tokens==0;
    if (m_cache && !warming)
    {
        auto cached = m_cache->get(fullRequest);
        if (cached.has_value())
        {
#ifdef ARBITERAI_ENABLE_LLAMA
            if(m_modelInfo.provider=="llama" && fullRequest.enable_thinking.has_value())
            {
                Llama validation;
                const ErrorCode valid=validation.validateThinkingRequest(fullRequest, m_modelInfo);
                if(valid!=ErrorCode::Success)
                    return valid;
            }
#endif
            response = cached.value();
            response.fromCache = true;
            m_stats.cachedResponses++;
            return ErrorCode::Success;
        }
    }

    // Perform completion via provider
    ErrorCode result = m_provider->completion(fullRequest, m_modelInfo, response);

    if (result == ErrorCode::Success)
    {
        if(!warming)
        {
            // Add user messages to history if they were in the request
            for (const auto& msg : request.messages)
            {
                if (msg.role != "system")  // Don't duplicate system messages
                {
                    m_history.push_back(msg);
                }
            }

            // Add assistant response to history
            // Must include tool_calls when present so tool results can reference them
            if (!response.text.empty() || !response.toolCalls.empty())
            {
                Message assistantMsg;
                assistantMsg.role = "assistant";
                assistantMsg.content = response.text;
                if (!response.toolCalls.empty())
                {
                    assistantMsg.toolCalls = response.toolCalls;
                }
                m_history.push_back(assistantMsg);
            }
        }

        // Update statistics
        updateStats(response);

        // Cache the response if enabled
        if (m_cache && !warming)
        {
            m_cache->put(fullRequest, response);
        }
    }

    return result;
}

ErrorCode ChatClient::streamingCompletion(const CompletionRequest& request, StreamCallback callback)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    CompletionRequest fullRequest = buildRequest(request);
    if(!validCompletionProviderControls(fullRequest, m_modelInfo.provider))
        return ErrorCode::InvalidRequest;
    if(!validCompletionThinking(fullRequest, m_modelInfo.provider, m_modelInfo.apiFormat))
        return ErrorCode::InvalidRequest;
    if(!validCompletionOutputLimit(fullRequest, m_modelInfo.provider,
        m_modelInfo.loomOptions ? m_modelInfo.loomOptions->bounds.contextTokens : 0))
        return ErrorCode::InvalidRequest;
    std::string checkpointError;
    if(!checkMessageCheckpoints(fullRequest.messages, checkpointError))
        return ErrorCode::InvalidRequest;
    std::string imageError;
#ifdef ARBITERAI_ENABLE_LOOM
    if(m_modelInfo.provider=="loom" && !checkLoomImageParts(fullRequest, m_modelInfo, imageError))
        return ErrorCode::InvalidRequest;
#endif
    if(m_modelInfo.provider=="llama" && !checkImageParts(fullRequest.messages, imageError))
    {
        return ErrorCode::InvalidRequest;
    }

    const std::vector<Message> &imageMessages=m_modelInfo.provider=="llama"
        ?fullRequest.messages:request.messages;
    if (hasImageContent(imageMessages) && !m_modelInfo.supportsImageInput())
    {
        return ErrorCode::InvalidRequest;
    }

    // Accumulate the full response for history
    std::string fullResponse;

    // Wrap the callback to accumulate response
    auto wrappedCallback = [&fullResponse, &callback](const std::string& chunk)
    {
        fullResponse += chunk;
        callback(chunk, false);
    };

    // Perform streaming completion via provider
    ErrorCode result = m_provider->streamingCompletion(fullRequest, wrappedCallback);

    if (result == ErrorCode::Success)
    {
        // Signal completion
        callback("", true);

        if(fullRequest.max_tokens!=0)
        {
            // Add user messages to history
            for (const auto& msg : request.messages)
            {
                if (msg.role != "system")
                {
                    m_history.push_back(msg);
                }
            }

            // Add assistant response to history
            if (!fullResponse.empty())
            {
                Message assistantMsg;
                assistantMsg.role = "assistant";
                assistantMsg.content = fullResponse;
                m_history.push_back(assistantMsg);
            }
        }

        // Update basic stats (token counts may not be accurate for streaming)
        m_stats.completionCount++;
    }

    return result;
}

CompletionRequest ChatClient::buildRequest(const CompletionRequest& userRequest) const
{
    CompletionRequest fullRequest;

    // Set model
    fullRequest.model = m_config.model;
    fullRequest.provider=userRequest.provider;

    // Build message list: history + new messages
    fullRequest.messages = m_history;
    for (const auto& msg : userRequest.messages)
    {
        fullRequest.messages.push_back(msg);
    }

    // Apply session configuration (can be overridden by request)
    fullRequest.temperature = userRequest.temperature.has_value()
        ? userRequest.temperature
        : m_config.temperature;

    fullRequest.max_tokens = userRequest.max_tokens.has_value()
        ? userRequest.max_tokens
        : m_config.maxTokens;

    fullRequest.api_key = userRequest.api_key.has_value()
        ? userRequest.api_key
        : m_config.apiKey;

    fullRequest.top_p = userRequest.top_p.has_value()
        ? userRequest.top_p
        : m_config.topP;

    fullRequest.seed = userRequest.seed;
    fullRequest.priority=userRequest.priority;
    fullRequest.enable_thinking=userRequest.enable_thinking;

    fullRequest.presence_penalty = userRequest.presence_penalty.has_value()
        ? userRequest.presence_penalty
        : m_config.presencePenalty;

    fullRequest.frequency_penalty = userRequest.frequency_penalty.has_value()
        ? userRequest.frequency_penalty
        : m_config.frequencyPenalty;

    // Add tools — request-level tools take priority over session-level tools.
    // If the request explicitly sets tools (even to empty), respect that.
    if (userRequest.tools.has_value())
    {
        fullRequest.tools = userRequest.tools;
    }
    else if (!m_tools.empty())
    {
        fullRequest.tools = m_tools;
    }

    fullRequest.tool_choice = userRequest.tool_choice;
    fullRequest.response_format = userRequest.response_format;
    fullRequest.json_schema = userRequest.json_schema;
    fullRequest.grammar = userRequest.grammar;
    fullRequest.stop = userRequest.stop;
    fullRequest.timeout_ms = userRequest.timeout_ms;
    fullRequest.cache_prompt = userRequest.cache_prompt.has_value()
        ? userRequest.cache_prompt
        : m_config.cachePrompt;
    fullRequest.prompt_cache_key=userRequest.prompt_cache_key.has_value()
        ?userRequest.prompt_cache_key
        :m_config.promptCacheKey;
    fullRequest.lora = userRequest.lora;

    fullRequest.logit_bias = userRequest.logit_bias;
    fullRequest.top_k = userRequest.top_k;
    fullRequest.min_p = userRequest.min_p;
    fullRequest.typical_p = userRequest.typical_p;
    fullRequest.top_n_sigma = userRequest.top_n_sigma;
    fullRequest.min_keep = userRequest.min_keep;
    fullRequest.repeat_penalty = userRequest.repeat_penalty;
    fullRequest.repeat_last_n = userRequest.repeat_last_n;
    fullRequest.ignore_eos = userRequest.ignore_eos;
    fullRequest.speculative_n_max = userRequest.speculative_n_max;
    fullRequest.speculative_n_min = userRequest.speculative_n_min;
    fullRequest.dry_multiplier = userRequest.dry_multiplier;
    fullRequest.dry_base = userRequest.dry_base;
    fullRequest.dry_allowed_length = userRequest.dry_allowed_length;
    fullRequest.dry_penalty_last_n = userRequest.dry_penalty_last_n;
    fullRequest.dry_sequence_breakers = userRequest.dry_sequence_breakers;
    fullRequest.xtc_probability = userRequest.xtc_probability;
    fullRequest.xtc_threshold = userRequest.xtc_threshold;
    fullRequest.mirostat = userRequest.mirostat;
    fullRequest.mirostat_tau = userRequest.mirostat_tau;
    fullRequest.mirostat_eta = userRequest.mirostat_eta;
    fullRequest.dynatemp_range = userRequest.dynatemp_range;
    fullRequest.dynatemp_exponent = userRequest.dynatemp_exponent;
    fullRequest.samplers = userRequest.samplers;

    return fullRequest;
}

void ChatClient::updateStats(const CompletionResponse& response)
{
    m_stats.promptTokens += response.usage.prompt_tokens;
    m_stats.completionTokens += response.usage.completion_tokens;
    m_stats.totalTokens += response.usage.total_tokens;
    m_stats.estimatedCost += response.cost;
    m_stats.completionCount++;
}

// ========== Conversation Management ==========

ErrorCode ChatClient::addMessage(const Message& message)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_history.push_back(message);
    return ErrorCode::Success;
}

std::vector<Message> ChatClient::getHistory() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_history;
}

ErrorCode ChatClient::clearHistory()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_history.clear();

    // Re-add system prompt if configured
    if (m_config.systemPrompt.has_value() && !m_config.systemPrompt.value().empty())
    {
        Message systemMsg;
        systemMsg.role = "system";
        systemMsg.content = m_config.systemPrompt.value();
        m_history.push_back(systemMsg);
    }

    return ErrorCode::Success;
}

size_t ChatClient::getHistorySize() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_history.size();
}

// ========== Tool/Function Calling ==========

ErrorCode ChatClient::setTools(const std::vector<ToolDefinition>& tools)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_tools = tools;
    return ErrorCode::Success;
}

std::vector<ToolDefinition> ChatClient::getTools() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_tools;
}

ErrorCode ChatClient::clearTools()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_tools.clear();
    return ErrorCode::Success;
}

ErrorCode ChatClient::addToolResult(const std::string& toolCallId, const std::string& result)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    Message toolResultMsg;
    toolResultMsg.role = "tool";
    toolResultMsg.content = result;
    toolResultMsg.toolCallId = toolCallId;

    m_history.push_back(toolResultMsg);
    return ErrorCode::Success;
}

// ========== Configuration ==========

ErrorCode ChatClient::setTemperature(double temperature)
{
    if (temperature < 0.0 || temperature > 2.0)
    {
        return ErrorCode::InvalidRequest;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_config.temperature = temperature;
    return ErrorCode::Success;
}

double ChatClient::getTemperature() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config.temperature.value_or(1.0);
}

ErrorCode ChatClient::setMaxTokens(int maxTokens)
{
    if (maxTokens <= 0)
    {
        return ErrorCode::InvalidRequest;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_config.maxTokens = maxTokens;
    return ErrorCode::Success;
}

int ChatClient::getMaxTokens() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config.maxTokens.value_or(m_modelInfo.maxTokens);
}

std::string ChatClient::getModel() const
{
    return m_config.model;
}

std::string ChatClient::getProvider() const
{
    return m_modelInfo.provider;
}

ErrorCode ChatClient::switchModel(const std::string &newModel)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    // Look up the new model
    std::optional<ModelInfo> modelInfo = ModelManager::instance().getModelInfo(newModel);

    if(!modelInfo)
    {
        return ErrorCode::UnknownModel;
    }

    // Get or create the provider for the new model
    auto provider = ArbiterAI::instance().getSharedProvider(modelInfo->provider);

    if(!provider)
    {
        return ErrorCode::UnsupportedProvider;
    }

    // Update session state — preserve history and tools
    m_config.model = newModel;
    m_modelInfo = *modelInfo;
    m_provider = provider;

    // Reset stats for the new model
    m_stats = UsageStats{};

    return ErrorCode::Success;
}

// ========== Download Status ==========

ErrorCode ChatClient::getDownloadStatus(DownloadProgress& progress)
{
    std::string error;
    DownloadStatus status = m_provider->getDownloadStatus(m_config.model, error);

    progress.status = status;
    progress.modelName = m_config.model;
    progress.errorMessage = error;

    // Note: Detailed progress (bytes, percent) would need to be tracked by the provider
    // This is a simplified implementation
    switch (status)
    {
        case DownloadStatus::NotApplicable:
        case DownloadStatus::NotStarted:
            progress.bytesDownloaded = 0;
            progress.totalBytes = 0;
            progress.percentComplete = 0.0f;
            break;
        case DownloadStatus::Completed:
            progress.percentComplete = 100.0f;
            break;
        case DownloadStatus::Failed:
            progress.percentComplete = 0.0f;
            break;
        default:
            break;
    }

    return ErrorCode::Success;
}

// ========== Statistics ==========

ErrorCode ChatClient::getUsageStats(UsageStats& stats) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    stats = m_stats;
    return ErrorCode::Success;
}

int ChatClient::getCachedResponseCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_stats.cachedResponses;
}

ErrorCode ChatClient::resetStats()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_stats = UsageStats{};
    return ErrorCode::Success;
}

// ========== Session ID ==========

std::string ChatClient::getSessionId() const
{
    return m_sessionId;
}

std::string ChatClient::generateCacheKey(const CompletionRequest& request) const
{
    // Generate a cache key based on the request
    nlohmann::json j = request;
    return std::to_string(std::hash<std::string>{}(j.dump()));
}

} // namespace arbiterAI
