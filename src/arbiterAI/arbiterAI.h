/**
 * @file arbiterAI.h
 * @brief Core API for ArbiterAI LLM integration library
 *
 * Provides interfaces for:
 * - Model management and initialization
 * - Text completion (standard and streaming)
 * - Embedding generation
 * - Model download status tracking
 */

#ifndef _arbiterAI_arbiterAI_h_
#define _arbiterAI_arbiterAI_h_

#include <cstdint>
#include <string>
#include <memory>
#include <vector>
#include <map>
#include <optional>
#include <filesystem>
#include <functional>
#include <limits>
#include <cmath>
#include <variant>

#include <nlohmann/json.hpp>

#include "arbiterAI/base64.h"
#include "arbiterAI/remoteConfigOptions.h"

namespace arbiterAI
{

class CacheManager;
class CostManager;
class BaseProvider;
struct ModelInfo;
struct ModelFit;
struct LoadedModel;
struct SystemSnapshot;
struct InferenceStats;
struct RuntimeOptions;

/**
 * @struct VersionInfo
 * @brief Version information for the ArbiterAI library
 */
struct VersionInfo {
    int major;
    int minor;
    int patch;
    std::string llamaCppBuild; ///< llama.cpp build number (e.g. "b8573")
    /// Empty for a release build (clean, on its tag); otherwise
    /// "<commits since tag>.<commit>[.dirty]", e.g. "22.9149379".
    std::string build;
    std::string buildTime;     ///< UTC, ISO 8601: when this build's identity last changed

    /// "major.minor.patch", plus "+build" for builds after the release tag.
    std::string toString() const;
};

/**
 * @brief Get the compiled-in library version (does not require initialization)
 * @return VersionInfo with major, minor, patch fields
 */
VersionInfo getVersion();

/// Canonical model modality identifiers (see ModelInfo::mode). Used to route a
/// request to the correct provider method and server endpoint.
namespace modes
{
    constexpr const char *Chat="chat";
    constexpr const char *Embedding="embedding";
    constexpr const char *Transcription="transcription";
    constexpr const char *AudioEmbedding="audio_embedding";
    constexpr const char *AudioClassification="audio_classification";
    constexpr const char *Speech="speech";
    constexpr const char *Image="image";
}

/**
 * @enum ErrorCode
 * @brief Error codes returned by ArbiterAI operations
 */
enum class ErrorCode
{
    Success=0,
    ApiKeyNotFound,
    UnknownModel,
    UnsupportedProvider,
    NetworkError,
    InvalidResponse,
    InvalidRequest,
    NotImplemented,
    GenerationError,
    ModelNotFound,
    ModelNotLoaded,
    ModelLoadError,
    ModelDownloading,
    ModelDownloadFailed,
    InsufficientStorage,
    ServerOverloaded,
    Cancelled,
    ModelLocked
};

/**
 * @enum DownloadStatus
 * @brief Status codes for model download operations
 */
enum class DownloadStatus
{
    NotApplicable,  ///< Cloud provider - no download needed
    NotStarted,     ///< Download has not been initiated
    Pending,        ///< Download is queued
    InProgress,     ///< Download is actively in progress
    Completed,      ///< Download completed successfully
    Failed,         ///< Download failed
    Cancelled       ///< Download was cancelled by the caller
};

/**
 * @struct DownloadProgress
 * @brief Detailed progress information for model downloads
 */
struct DownloadProgress
{
    DownloadStatus status = DownloadStatus::NotApplicable;
    int64_t bytesDownloaded = 0;    ///< Current bytes downloaded
    int64_t totalBytes = 0;          ///< Total file size in bytes
    float percentComplete = 0.0f;    ///< Download percentage (0-100)
    std::string errorMessage;        ///< Error details if status is Failed
    std::string modelName;           ///< Name of the model being downloaded
};

/**
 * @struct UsageStats
 * @brief Accumulated usage statistics for a chat session
 */
struct UsageStats
{
    int promptTokens = 0;           ///< Total prompt tokens used
    int completionTokens = 0;       ///< Total completion tokens generated
    int totalTokens = 0;            ///< Combined token count
    double estimatedCost = 0.0;     ///< Estimated cost for this session
    int cachedResponses = 0;        ///< Count of responses served from cache
    int completionCount = 0;        ///< Number of completions performed
};

inline void to_json(nlohmann::json &j, const UsageStats &u)
{
    j = nlohmann::json{
        {"prompt_tokens", u.promptTokens},
        {"completion_tokens", u.completionTokens},
        {"total_tokens", u.totalTokens},
        {"estimated_cost", u.estimatedCost},
        {"cached_responses", u.cachedResponses},
        {"completion_count", u.completionCount}
    };
}

inline void from_json(const nlohmann::json &j, UsageStats &u)
{
    if (j.contains("prompt_tokens")) j.at("prompt_tokens").get_to(u.promptTokens);
    if (j.contains("completion_tokens")) j.at("completion_tokens").get_to(u.completionTokens);
    if (j.contains("total_tokens")) j.at("total_tokens").get_to(u.totalTokens);
    if (j.contains("estimated_cost")) j.at("estimated_cost").get_to(u.estimatedCost);
    if (j.contains("cached_responses")) j.at("cached_responses").get_to(u.cachedResponses);
    if (j.contains("completion_count")) j.at("completion_count").get_to(u.completionCount);
}

/**
 * @struct ToolParameter
 * @brief Defines a parameter for a tool/function
 */
struct ToolParameter
{
    std::string name;               ///< Parameter name
    std::string type;               ///< Parameter type (string, number, boolean, object, array)
    std::string description;        ///< Description for the LLM
    bool required = false;          ///< Whether parameter is required
    nlohmann::json schema;          ///< Full JSON schema for complex types
};

/**
 * @struct ToolDefinition
 * @brief Defines a callable function/tool for the LLM
 */
struct ToolDefinition
{
    std::string name;                       ///< Function/tool name
    std::string description;                ///< Description for the LLM
    std::vector<ToolParameter> parameters;  ///< Parameter definitions
    nlohmann::json parametersSchema;        ///< Full JSON schema for parameters
};

inline void to_json(nlohmann::json &j, const ToolParameter &p)
{
    j = nlohmann::json{
        {"name", p.name},
        {"type", p.type},
        {"description", p.description},
        {"required", p.required}
    };
    if (!p.schema.is_null()) j["schema"] = p.schema;
}

inline void from_json(const nlohmann::json &j, ToolParameter &p)
{
    j.at("name").get_to(p.name);
    j.at("type").get_to(p.type);
    if (j.contains("description")) j.at("description").get_to(p.description);
    if (j.contains("required")) j.at("required").get_to(p.required);
    if (j.contains("schema")) p.schema = j.at("schema");
}

inline void to_json(nlohmann::json &j, const ToolDefinition &t)
{
    j = nlohmann::json{
        {"name", t.name},
        {"description", t.description},
        {"parameters", t.parameters}
    };
    if (!t.parametersSchema.is_null()) j["parameters_schema"] = t.parametersSchema;
}

inline void from_json(const nlohmann::json &j, ToolDefinition &t)
{
    j.at("name").get_to(t.name);
    if (j.contains("description")) j.at("description").get_to(t.description);
    if (j.contains("parameters")) j.at("parameters").get_to(t.parameters);
    if (j.contains("parameters_schema")) t.parametersSchema = j.at("parameters_schema");
}

/**
 * @struct ToolCall
 * @brief Represents a tool/function call made by the LLM
 */
struct ToolCall
{
    std::string id;                 ///< Unique identifier for the call
    std::string name;               ///< Name of the tool/function called
    nlohmann::json arguments;       ///< Arguments passed to the tool
};

inline void to_json(nlohmann::json &j, const ToolCall &t)
{
    j = nlohmann::json{
        {"id", t.id},
        {"name", t.name},
        {"arguments", t.arguments}
    };
}

inline void from_json(const nlohmann::json &j, ToolCall &t)
{
    if (j.contains("id")) j.at("id").get_to(t.id);
    j.at("name").get_to(t.name);
    if (j.contains("arguments")) t.arguments = j.at("arguments");
}

/// A single element of an OpenAI multi-part `content` array.
/// Text parts carry `text`; image parts carry the decoded image file bytes
/// (PNG/JPEG as delivered, not a raw bitmap) and the declared mime type.
struct ContentPart
{
    std::string type;               ///< "text" or "image"
    std::string text;               ///< type=="text"
    std::vector<uint8_t> imageData; ///< type=="image": encoded image bytes
    std::string mimeType;           ///< type=="image": e.g. "image/png"
};

/// Extract text from an OpenAI `content` field.
/// The spec allows content as either a plain string or an array of content
/// parts (e.g. [{"type":"text","text":"..."},{"type":"image_url",...}]).
/// This helper concatenates all "text" parts and ignores non-text entries.
inline std::string contentToString(const nlohmann::json &contentJson)
{
    if(contentJson.is_string())
        return contentJson.get<std::string>();

    if(contentJson.is_array())
    {
        std::string result;
        for(const nlohmann::json &part:contentJson)
        {
            if(part.is_string())
            {
                if(!result.empty()) result+=' ';
                result+=part.get<std::string>();
            }
            else if(part.is_object()
                && part.contains("type")
                && part.at("type").get<std::string>()=="text"
                && part.contains("text"))
            {
                if(!result.empty()) result+=' ';
                result+=part.at("text").get<std::string>();
            }
            // Skip non-text parts (image_url, etc.)
        }
        return result;
    }

    return {};
}

/// Maximum encoded image file bytes after base64 decoding (not bitmap bytes).
constexpr size_t kMaxImagePartBytes=20*1024*1024;
constexpr size_t kMaxImageParts=32;
constexpr uint32_t kMaxImageSide=8192;
constexpr uint64_t kMaxImagePixels=uint64_t(kMaxImageSide)*kMaxImageSide;

/// Parse an OpenAI `content` array into typed parts.
/// Handles both content-part spellings for images:
///   {"type":"image_url","image_url":{"url":"data:image/png;base64,..."}}
///   {"type":"input_image","image_url":"data:image/png;base64,..."}
/// Only `data:` URIs are decoded: remote URLs are refused rather than
/// fetched, since fetching them server-side is an SSRF surface.
/// Returns false and sets `error` on remote, malformed or oversized images.
inline bool contentToParts(const nlohmann::json &contentJson,
    std::vector<ContentPart> &parts, std::string &error)
{
    parts.clear();

    if(!contentJson.is_array())
        return true;

    for(const nlohmann::json &part:contentJson)
    {
        if(part.is_string())
        {
            ContentPart textPart;
            textPart.type="text";
            textPart.text=part.get<std::string>();
            parts.push_back(std::move(textPart));
            continue;
        }
        if(!part.is_object() || !part.contains("type") || !part.at("type").is_string())
            continue;

        std::string type=part.at("type").get<std::string>();

        if(type == "text" && part.contains("text") && part.at("text").is_string())
        {
            ContentPart textPart;
            textPart.type="text";
            textPart.text=part.at("text").get<std::string>();
            parts.push_back(std::move(textPart));
            continue;
        }

        if(type != "image_url" && type != "input_image")
            continue;

        // image_url is an object for chat completions, a bare string for the
        // Responses-API spelling.
        std::string url;
        if(part.contains("image_url"))
        {
            const nlohmann::json &imageUrl=part.at("image_url");
            if(imageUrl.is_string())
                url=imageUrl.get<std::string>();
            else if(imageUrl.is_object() && imageUrl.contains("url") && imageUrl.at("url").is_string())
                url=imageUrl.at("url").get<std::string>();
        }

        if(url.empty())
        {
            error="image content part is missing an image_url";
            return false;
        }

        if(url.compare(0, 5, "data:") != 0)
        {
            error="only data: image URLs are supported (remote image URLs are not fetched)";
            return false;
        }

        size_t comma=url.find(',');
        if(comma == std::string::npos)
        {
            error="malformed data: URL in image content part";
            return false;
        }

        std::string header=url.substr(5, comma-5);
        if(header.find(";base64") == std::string::npos)
        {
            error="data: image URLs must be base64-encoded";
            return false;
        }

        ContentPart imagePart;
        imagePart.type="image";
        imagePart.mimeType=header.substr(0, header.find(';'));

        if(imagePart.mimeType.compare(0, 6, "image/") != 0)
        {
            error="data: URL in image content part is not an image (got '"+imagePart.mimeType+"')";
            return false;
        }

        if(!base64Decode(url.substr(comma+1), imagePart.imageData))
        {
            error="failed to base64-decode image data";
            return false;
        }
        if(imagePart.imageData.empty())
        {
            error="image content part decoded to zero bytes";
            return false;
        }
        if(imagePart.imageData.size() > kMaxImagePartBytes)
        {
            error="image exceeds the maximum accepted size of "
                +std::to_string(kMaxImagePartBytes/(1024*1024))+" MB";
            return false;
        }

        parts.push_back(std::move(imagePart));
    }

    return true;
}

/**
 * @struct Message
 * @brief Represents a single message in a conversation
 *
 * Supports all OpenAI message roles:
 * - "system"/"user": standard messages with content
 * - "assistant": may include tool_calls when the model invokes tools
 * - "tool": includes tool_call_id linking the result back to a specific tool call
 *
 * `content` is always the flattened text. `parts` is filled only when the
 * message carries an image, and then holds every part in order.
 */
struct Message
{
    std::string role;
    std::string content;
    std::optional<std::string> toolCallId;
    std::optional<std::vector<ToolCall>> toolCalls;
    std::optional<std::string> name;
    std::vector<ContentPart> parts;
    bool cacheCheckpoint=false; ///< Local text-prefix hint: checkpoint after this message.

    bool hasImageParts() const
    {
        for(const ContentPart &part:parts)
        {
            if(part.type == "image")
                return true;
        }
        return false;
    }
};

constexpr size_t kMaxMessageCheckpoints=16;

/// Counts explicit hints across the complete conversation, including history
/// and final messages. The automatic initial-system boundary is not a hint.
inline bool checkMessageCheckpoints(const std::vector<Message> &messages, std::string &error)
{
    error.clear();
    size_t count=0;
    for(size_t i=0; i<messages.size(); ++i)
    {
        if(messages[i].cacheCheckpoint && ++count>kMaxMessageCheckpoints)
        {
            error="messages["+std::to_string(i)+"].cache_checkpoint exceeds the limit of "
                +std::to_string(kMaxMessageCheckpoints)+" explicit checkpoints per request";
            return false;
        }
    }
    return true;
}

/// True when any message in the conversation carries an image part.
inline bool hasImageContent(const std::vector<Message> &messages)
{
    for(const Message &m:messages)
    {
        if(m.hasImageParts())
            return true;
    }
    return false;
}

/// Validate local image input across the complete request, including history.
/// Checks encoded PNG/JPEG headers only; success does not guarantee bitmap decoding.
/// On failure, error identifies images by their 1-based order across all messages.
/// ErrorCode-only facade callers can call this directly for the detailed diagnostic.
/// Local llama completion APIs return InvalidRequest on failure, including for
/// hand-built parts and ChatClient history; cloud requests are not validated here.
/// Text-only input succeeds even without llama support; image metadata validation
/// requires a build with ARBITERAI_ENABLE_LLAMA.
bool checkImageParts(const std::vector<Message> &messages, std::string &error);

inline void to_json(nlohmann::json &j, const Message &m)
{
    j=nlohmann::json{{"role", m.role}, {"content", m.content}};
    if(m.hasImageParts())
    {
        nlohmann::json content=nlohmann::json::array();
        for(const ContentPart &part:m.parts)
        {
            if(part.type == "image")
                content.push_back({{"type", "image_url"}, {"image_url",
                    {{"url", "data:"+part.mimeType+";base64,"+base64Encode(part.imageData)}}}});
            else
                content.push_back({{"type", "text"}, {"text", part.text}});
        }
        j["content"]=content;
    }
    if(m.toolCallId.has_value()) j["tool_call_id"]=m.toolCallId.value();
    if(m.toolCalls.has_value()) j["tool_calls"]=m.toolCalls.value();
    if(m.name.has_value()) j["name"]=m.name.value();
    if(m.cacheCheckpoint) j["cache_checkpoint"]=true;
}

/// Image parts that fail to parse are left out here (content keeps the
/// text); a caller that must refuse them uses contentToParts directly.
inline void from_json(const nlohmann::json &j, Message &m)
{
    j.at("role").get_to(m.role);
    if(j.contains("cache_checkpoint") && !j.at("cache_checkpoint").is_boolean())
        throw nlohmann::json::type_error::create(302, "cache_checkpoint must be a boolean", &j);
    m.cacheCheckpoint=j.contains("cache_checkpoint")?j.at("cache_checkpoint").get<bool>():false;
    if(j.contains("content") && !j.at("content").is_null())
    {
        m.content=contentToString(j.at("content"));

        std::string error;
        if(!contentToParts(j.at("content"), m.parts, error) || !m.hasImageParts())
            m.parts.clear();
    }
    if(j.contains("tool_call_id"))
        m.toolCallId=j.at("tool_call_id").get<std::string>();
    if(j.contains("tool_calls"))
        m.toolCalls=j.at("tool_calls").get<std::vector<ToolCall>>();
    if(j.contains("name"))
        m.name=j.at("name").get<std::string>();
}

/**
 * @struct ProviderConfig
 * @brief Configuration for a specific LLM connection
 */
struct ProviderConfig
{
    std::string name;                      ///< Connection name/identifier
    std::string provider;                  ///< Provider type (openai, anthropic, deepseek, etc.)
    std::optional<std::string> apiUrl;     ///< Custom API endpoint URL
    std::optional<std::string> apiKey;     ///< API key for authentication
    std::vector<std::string> models;       ///< Models available through this connection
};

inline void to_json(nlohmann::json &j, const ProviderConfig &p)
{
    j = nlohmann::json{
        {"name", p.name},
        {"provider", p.provider}
    };
    if (p.apiUrl.has_value()) j["api_url"] = p.apiUrl.value();
    if (p.apiKey.has_value()) j["api_key"] = p.apiKey.value();
    if (!p.models.empty()) j["models"] = p.models;
}

inline void from_json(const nlohmann::json &j, ProviderConfig &p)
{
    j.at("name").get_to(p.name);
    j.at("provider").get_to(p.provider);
    if (j.contains("api_url")) p.apiUrl = j.at("api_url").get<std::string>();
    if (j.contains("api_key")) p.apiKey = j.at("api_key").get<std::string>();
    if (j.contains("models")) j.at("models").get_to(p.models);
}

/// One entry of a request's lora field: the adapter's index in the model's
/// lora_adapters and its scale (llama-server's names).
struct LoraRequest
{
    int id=0;
    double scale=0.0;
};

inline void to_json(nlohmann::json &j, const LoraRequest &l)
{
    j = nlohmann::json{{"id", l.id}, {"scale", l.scale}};
}

inline void from_json(const nlohmann::json &j, LoraRequest &l)
{
    j.at("id").get_to(l.id);
    j.at("scale").get_to(l.scale);
}

/**
 * @struct CompletionRequest
* @brief Parameters for text completion requests
*/
struct CompletionRequest
{
    std::string model;
    std::vector<Message> messages;
    std::optional<double> temperature;
    std::optional<int> max_tokens;                     ///< Output limit; unset uses default, zero warms local llama prompts, negatives invalid.
    std::optional<int32_t> priority;                   ///< Lower values run earlier locally; absent means 0. Forwarded only when explicitly set.
    std::optional<bool> enable_thinking;               ///< Local template/sampler override; wire name: chat_template_kwargs.enable_thinking.
    std::optional<std::string> api_key;
    std::optional<std::string> provider;
    std::optional<double> top_p;
    std::optional<int64_t> seed;                                ///< Sampling seed (local models; used when temperature > 0)
    std::optional<double> presence_penalty;
    std::optional<double> frequency_penalty;
    std::optional<std::vector<std::string>> stop;
    std::optional<std::vector<ToolDefinition>> tools;  ///< Available tools for the model
    std::optional<std::string> tool_choice;            ///< Tool selection mode: "auto", "none", or specific tool name
    /// Structured output (local models; cloud providers ignore them): OpenAI's
    /// response_format ({"type": "json_object"} or {"type": "json_schema",
    /// "json_schema": {"schema": ...}}), llama-server's json_schema (a JSON
    /// schema) and grammar (GBNF)
    std::optional<nlohmann::json> response_format;
    std::optional<nlohmann::json> json_schema;
    std::optional<std::string> grammar;
    std::optional<std::map<std::string, double>> logit_bias;  ///< Token ID to bias value (local models; OpenAI's map form)

    // llama-server's sampling fields: local (llama) models only, cloud providers ignore them
    std::optional<int> top_k;
    std::optional<double> min_p;
    std::optional<double> typical_p;
    std::optional<double> top_n_sigma;
    std::optional<int> min_keep;
    std::optional<double> repeat_penalty;
    std::optional<int> repeat_last_n;
    std::optional<bool> ignore_eos;
    std::optional<double> dry_multiplier;
    std::optional<double> dry_base;
    std::optional<int> dry_allowed_length;
    std::optional<int> dry_penalty_last_n;
    std::optional<std::vector<std::string>> dry_sequence_breakers;
    std::optional<double> xtc_probability;
    std::optional<double> xtc_threshold;
    std::optional<int> mirostat;                                ///< 0 off, 1 mirostat, 2 mirostat 2.0
    std::optional<double> mirostat_tau;
    std::optional<double> mirostat_eta;
    std::optional<double> dynatemp_range;
    std::optional<double> dynatemp_exponent;
    std::optional<std::vector<std::string>> samplers;           ///< Order of the sampler chain, by llama-server's names
    std::optional<int> timeout_ms;                              ///< Per-request HTTP timeout in milliseconds (0 or absent = 300s default)
    std::optional<int> low_speed_time_s;                        ///< Low-speed abort threshold in seconds (0 = disabled, absent = 60s default)
    std::optional<bool> cache_prompt;                           ///< llama.cpp server extension: reuse the KV cache for the common prompt prefix. On for local models unless false. Only sent to a server when set — OpenAI itself rejects unknown arguments.
    std::optional<std::string> prompt_cache_key;                ///< Named prompt-cache affinity; an explicit empty string disables affinity.
    std::optional<std::vector<LoraRequest>> lora;               ///< Local models: the LoRA adapters' scales for this request; adapters it leaves out get 0. Unset: the model's current scales.
    std::optional<int> speculative_n_max;                       ///< "speculative.n_max": the most tokens a draft holds (local models that speculate; at most the load-time n_max)
    std::optional<int> speculative_n_min;                       ///< "speculative.n_min": a shorter draft is not checked
};

inline ErrorCode parseCompletionEnableThinking(const nlohmann::json &j,
    std::optional<bool> &enableThinking, std::string &errorParam)
{
    enableThinking.reset();
    errorParam.clear();
    if(!j.contains("chat_template_kwargs"))
        return ErrorCode::Success;
    const nlohmann::json &kwargs=j.at("chat_template_kwargs");
    if(!kwargs.is_object())
    {
        errorParam="chat_template_kwargs";
        return ErrorCode::InvalidRequest;
    }
    if(!kwargs.contains("enable_thinking"))
        return ErrorCode::Success;
    const nlohmann::json &value=kwargs.at("enable_thinking");
    if(!value.is_boolean())
    {
        errorParam="chat_template_kwargs.enable_thinking";
        return ErrorCode::InvalidRequest;
    }
    enableThinking=value.get<bool>();
    return ErrorCode::Success;
}

/// Point-in-time prompt reuse observation; never reserves a slot or exposes cached content.
struct CacheLookupResult {
    enum class Status { Estimated, NotLoaded, Unsupported, Indeterminate };
    enum class Source { None, Resident, Host };
    std::string model;
    std::string requestedVariant;
    std::optional<std::string> residentVariant;
    Status status=Status::Indeterminate;
    std::string reason;
    std::optional<std::string> incarnation;
    std::optional<uint64_t> snapshotVersion;
    std::optional<uint64_t> hostRevision;
    /// Unix milliseconds of the immutable engine observation (absent without an engine).
    std::optional<int64_t> capturedAtMs;
    std::optional<size_t> promptTokens;
    std::optional<size_t> estimatedReusableTokens;
    std::optional<size_t> remainingPromptTokens;
    Source source=Source::None;
    /// Logical destination slot, independent of the candidate's source.
    std::optional<int> slotId;
};

/// Check the wire representation before converting: JSON floats and unsigned
/// integers outside int32 must never be coerced or narrowed into a priority.
inline ErrorCode parseCompletionPriority(const nlohmann::json &j, std::optional<int32_t> &priority)
{
    priority.reset();
    if(!j.contains("priority"))
        return ErrorCode::Success;
    const nlohmann::json &value=j.at("priority");
    if(!value.is_number_integer())
        return ErrorCode::InvalidRequest;
    if(value.is_number_unsigned())
    {
        const uint64_t integer=value.get<uint64_t>();
        if(integer > static_cast<uint64_t>(std::numeric_limits<int32_t>::max()))
            return ErrorCode::InvalidRequest;
        priority=static_cast<int32_t>(integer);
    }
    else
    {
        const int64_t integer=value.get<int64_t>();
        if(integer < std::numeric_limits<int32_t>::min() || integer > std::numeric_limits<int32_t>::max())
            return ErrorCode::InvalidRequest;
        priority=static_cast<int32_t>(integer);
    }
    return ErrorCode::Success;
}

/// Validate provider-specific controls before cache lookup or dispatch.
inline bool validCompletionProviderControls(const CompletionRequest &request, const std::string &provider)
{
    if(provider != "loom")
        return true;
    if((request.api_key && !request.api_key->empty()) ||
        (request.provider && *request.provider != "loom") ||
        request.priority || request.typical_p || request.top_n_sigma ||
        request.min_keep || request.repeat_penalty || request.repeat_last_n || request.ignore_eos ||
        request.dry_multiplier || request.dry_base || request.dry_allowed_length ||
        request.dry_penalty_last_n || request.dry_sequence_breakers || request.xtc_probability ||
        request.xtc_threshold || request.mirostat || request.mirostat_tau || request.mirostat_eta ||
        request.dynatemp_range || request.dynatemp_exponent || request.samplers ||
        request.cache_prompt || request.prompt_cache_key || request.lora ||
        request.speculative_n_max || request.speculative_n_min || request.grammar ||
        request.json_schema || request.logit_bias || request.timeout_ms || request.low_speed_time_s ||
        request.min_p || request.presence_penalty || request.frequency_penalty || request.stop ||
        request.response_format)
        return false;
    if(request.temperature && (!std::isfinite(*request.temperature) || *request.temperature < 0 ||
        *request.temperature > std::numeric_limits<float>::max() ||
        (*request.temperature != 0 && *request.temperature < std::numeric_limits<float>::min())))
        return false;
    if(request.top_p && (!std::isfinite(*request.top_p) || *request.top_p <= 0 || *request.top_p > 1 ||
        *request.top_p < std::numeric_limits<float>::min()))
        return false;
    if(request.top_k && *request.top_k < 0)
        return false;
    for(const Message &message:request.messages)
        if(message.cacheCheckpoint)
            return false;
    return true;
}

/// Explicit zero requires local llama inference; omitted limits use the model default.
inline bool validCompletionOutputLimit(const CompletionRequest &request, const std::string &provider,
    int contextTokens=0)
{
    return (!request.max_tokens.has_value() || request.max_tokens.value()>0
        || (request.max_tokens.value()==0 && provider=="llama")) &&
        (provider != "loom" || !request.max_tokens || contextTokens == 0 ||
            *request.max_tokens <= contextTokens);
}

/// Resolve a request override without changing the loaded model's options.
inline std::optional<int> completionReasoningBudget(const CompletionRequest &request, std::optional<int> configured)
{
    if(request.enable_thinking.has_value())
    {
        if(!*request.enable_thinking)
            return 0;
        if(configured==0)
            return std::nullopt;
    }
    return configured;
}

/// Cheap support boundary, usable before cache lookup, loading or dispatch.
inline bool validCompletionThinking(const CompletionRequest &request, const std::string &provider,
    const std::string &apiFormat="", std::string *error=nullptr)
{
    if(!request.enable_thinking.has_value())
        return true;
    if((provider=="llama" || provider=="loom")&&apiFormat.empty())
        return true;
    if(error)
        *error="chat_template_kwargs.enable_thinking requires local llama.cpp template inference; provider '"+
            provider+"' with api_format '"+apiFormat+"' is unsupported";
    return false;
}

/// Writes the speculative fields of \p r that are set, under llama-server's
/// names ("speculative.n_max", "speculative.n_min").
inline void speculativeFieldsToJson(nlohmann::json &j, const CompletionRequest &r)
{
    if (r.speculative_n_max.has_value()) j["speculative.n_max"] = r.speculative_n_max.value();
    if (r.speculative_n_min.has_value()) j["speculative.n_min"] = r.speculative_n_min.value();
}

/// Reads llama-server's speculative fields that \p j holds into \p r.
inline void speculativeFieldsFromJson(const nlohmann::json &j, CompletionRequest &r)
{
    if (j.contains("speculative.n_max")) r.speculative_n_max = j.at("speculative.n_max").get<int>();
    if (j.contains("speculative.n_min")) r.speculative_n_min = j.at("speculative.n_min").get<int>();
}

/// Writes the sampling fields of \p r that are set, under llama-server's names.
inline void samplingFieldsToJson(nlohmann::json &j, const CompletionRequest &r)
{
    if (r.logit_bias.has_value()) j["logit_bias"] = r.logit_bias.value();
    if (r.top_k.has_value()) j["top_k"] = r.top_k.value();
    if (r.min_p.has_value()) j["min_p"] = r.min_p.value();
    if (r.typical_p.has_value()) j["typical_p"] = r.typical_p.value();
    if (r.top_n_sigma.has_value()) j["top_n_sigma"] = r.top_n_sigma.value();
    if (r.min_keep.has_value()) j["min_keep"] = r.min_keep.value();
    if (r.repeat_penalty.has_value()) j["repeat_penalty"] = r.repeat_penalty.value();
    if (r.repeat_last_n.has_value()) j["repeat_last_n"] = r.repeat_last_n.value();
    if (r.ignore_eos.has_value()) j["ignore_eos"] = r.ignore_eos.value();
    if (r.dry_multiplier.has_value()) j["dry_multiplier"] = r.dry_multiplier.value();
    if (r.dry_base.has_value()) j["dry_base"] = r.dry_base.value();
    if (r.dry_allowed_length.has_value()) j["dry_allowed_length"] = r.dry_allowed_length.value();
    if (r.dry_penalty_last_n.has_value()) j["dry_penalty_last_n"] = r.dry_penalty_last_n.value();
    if (r.dry_sequence_breakers.has_value()) j["dry_sequence_breakers"] = r.dry_sequence_breakers.value();
    if (r.xtc_probability.has_value()) j["xtc_probability"] = r.xtc_probability.value();
    if (r.xtc_threshold.has_value()) j["xtc_threshold"] = r.xtc_threshold.value();
    if (r.mirostat.has_value()) j["mirostat"] = r.mirostat.value();
    if (r.mirostat_tau.has_value()) j["mirostat_tau"] = r.mirostat_tau.value();
    if (r.mirostat_eta.has_value()) j["mirostat_eta"] = r.mirostat_eta.value();
    if (r.dynatemp_range.has_value()) j["dynatemp_range"] = r.dynatemp_range.value();
    if (r.dynatemp_exponent.has_value()) j["dynatemp_exponent"] = r.dynatemp_exponent.value();
    if (r.samplers.has_value()) j["samplers"] = r.samplers.value();
}

/// Reads llama-server's sampling fields that \p j holds into \p r.
inline void samplingFieldsFromJson(const nlohmann::json &j, CompletionRequest &r)
{
    if (j.contains("logit_bias")) r.logit_bias = j.at("logit_bias").get<std::map<std::string, double>>();
    if (j.contains("top_k")) r.top_k = j.at("top_k").get<int>();
    if (j.contains("min_p")) r.min_p = j.at("min_p").get<double>();
    if (j.contains("typical_p")) r.typical_p = j.at("typical_p").get<double>();
    if (j.contains("top_n_sigma")) r.top_n_sigma = j.at("top_n_sigma").get<double>();
    if (j.contains("min_keep")) r.min_keep = j.at("min_keep").get<int>();
    if (j.contains("repeat_penalty")) r.repeat_penalty = j.at("repeat_penalty").get<double>();
    if (j.contains("repeat_last_n")) r.repeat_last_n = j.at("repeat_last_n").get<int>();
    if (j.contains("ignore_eos")) r.ignore_eos = j.at("ignore_eos").get<bool>();
    if (j.contains("dry_multiplier")) r.dry_multiplier = j.at("dry_multiplier").get<double>();
    if (j.contains("dry_base")) r.dry_base = j.at("dry_base").get<double>();
    if (j.contains("dry_allowed_length")) r.dry_allowed_length = j.at("dry_allowed_length").get<int>();
    if (j.contains("dry_penalty_last_n")) r.dry_penalty_last_n = j.at("dry_penalty_last_n").get<int>();
    if (j.contains("dry_sequence_breakers")) r.dry_sequence_breakers = j.at("dry_sequence_breakers").get<std::vector<std::string>>();
    if (j.contains("xtc_probability")) r.xtc_probability = j.at("xtc_probability").get<double>();
    if (j.contains("xtc_threshold")) r.xtc_threshold = j.at("xtc_threshold").get<double>();
    if (j.contains("mirostat")) r.mirostat = j.at("mirostat").get<int>();
    if (j.contains("mirostat_tau")) r.mirostat_tau = j.at("mirostat_tau").get<double>();
    if (j.contains("mirostat_eta")) r.mirostat_eta = j.at("mirostat_eta").get<double>();
    if (j.contains("dynatemp_range")) r.dynatemp_range = j.at("dynatemp_range").get<double>();
    if (j.contains("dynatemp_exponent")) r.dynatemp_exponent = j.at("dynatemp_exponent").get<double>();
    if (j.contains("samplers")) r.samplers = j.at("samplers").get<std::vector<std::string>>();
}

inline void to_json(nlohmann::json &j, const CompletionRequest &r)
{
    j = nlohmann::json{
        {"model", r.model},
        {"messages", r.messages}
    };
    if (r.temperature.has_value()) j["temperature"] = r.temperature.value();
    if (r.max_tokens.has_value()) j["max_tokens"] = r.max_tokens.value();
    if(r.priority.has_value()) j["priority"]=r.priority.value();
    if(r.enable_thinking.has_value())
        j["chat_template_kwargs"]={{"enable_thinking", r.enable_thinking.value()}};
    if (r.api_key.has_value()) j["api_key"] = r.api_key.value();
    if (r.provider.has_value()) j["provider"] = r.provider.value();
    if (r.top_p.has_value()) j["top_p"] = r.top_p.value();
    if (r.seed.has_value()) j["seed"] = r.seed.value();
    if (r.presence_penalty.has_value()) j["presence_penalty"] = r.presence_penalty.value();
    if (r.frequency_penalty.has_value()) j["frequency_penalty"] = r.frequency_penalty.value();
    if (r.stop.has_value()) j["stop"] = r.stop.value();
    if (r.tools.has_value()) j["tools"] = r.tools.value();
    if (r.tool_choice.has_value()) j["tool_choice"] = r.tool_choice.value();
    if (r.response_format.has_value()) j["response_format"] = r.response_format.value();
    if (r.json_schema.has_value()) j["json_schema"] = r.json_schema.value();
    if (r.grammar.has_value()) j["grammar"] = r.grammar.value();
    if (r.cache_prompt.has_value()) j["cache_prompt"] = r.cache_prompt.value();
    if(r.prompt_cache_key.has_value()) j["prompt_cache_key"]=r.prompt_cache_key.value();
    if (r.lora.has_value()) j["lora"] = r.lora.value();
    samplingFieldsToJson(j, r);
    speculativeFieldsToJson(j, r);
}

inline void from_json(const nlohmann::json &j, CompletionRequest &r)
{
    std::string thinkingErrorParam;
    if(parseCompletionEnableThinking(j, r.enable_thinking, thinkingErrorParam)!=ErrorCode::Success)
        throw nlohmann::json::type_error::create(302,
            thinkingErrorParam+" must be a JSON "+(thinkingErrorParam=="chat_template_kwargs"?"object":"boolean"), &j);
    if(parseCompletionPriority(j, r.priority)!=ErrorCode::Success)
        throw nlohmann::json::type_error::create(302,
            "priority must be an integer in [-2147483648, 2147483647]", &j);
    j.at("model").get_to(r.model);
    j.at("messages").get_to(r.messages);
    std::string checkpointError;
    if(!checkMessageCheckpoints(r.messages, checkpointError))
        throw nlohmann::json::type_error::create(302, checkpointError, &j);
    if (j.contains("temperature")) r.temperature = j.at("temperature").get<double>();
    if (j.contains("max_tokens")) r.max_tokens = j.at("max_tokens").get<int>();
    if (j.contains("api_key")) r.api_key = j.at("api_key").get<std::string>();
    if (j.contains("provider")) r.provider = j.at("provider").get<std::string>();
    if (j.contains("top_p")) r.top_p = j.at("top_p").get<double>();
    if (j.contains("seed")) r.seed = j.at("seed").get<int64_t>();
    if (j.contains("presence_penalty")) r.presence_penalty = j.at("presence_penalty").get<double>();
    if (j.contains("frequency_penalty")) r.frequency_penalty = j.at("frequency_penalty").get<double>();
    if (j.contains("stop")) r.stop = j.at("stop").get<std::vector<std::string>>();
    if (j.contains("tools")) r.tools = j.at("tools").get<std::vector<ToolDefinition>>();
    if (j.contains("tool_choice")) r.tool_choice = j.at("tool_choice").get<std::string>();
    if (j.contains("response_format")) r.response_format = j.at("response_format");
    if (j.contains("json_schema")) r.json_schema = j.at("json_schema");
    if (j.contains("grammar")) r.grammar = j.at("grammar").get<std::string>();
    if (j.contains("cache_prompt")) r.cache_prompt = j.at("cache_prompt").get<bool>();
    r.prompt_cache_key=j.contains("prompt_cache_key")
        ?std::optional<std::string>(j.at("prompt_cache_key").get<std::string>()):std::nullopt;
    if (j.contains("lora")) r.lora = j.at("lora").get<std::vector<LoraRequest>>();
    samplingFieldsFromJson(j, r);
    speculativeFieldsFromJson(j, r);
}

/**
 * @struct Usage
* @brief Token usage statistics
*/
struct Usage
{
    int prompt_tokens=0;
    int completion_tokens=0;
    int total_tokens=0;
    int draft_tokens=0;             ///< speculative decoding (local models): the tokens drafted
    int draft_accepted_tokens=0;    ///< and those of them the model kept
};

inline void to_json(nlohmann::json &j, const Usage &u)
{
    j=nlohmann::json{
        {"prompt_tokens", u.prompt_tokens},
        {"completion_tokens", u.completion_tokens},
        {"total_tokens", u.total_tokens}
    };
    if (u.draft_tokens > 0)
    {
        j["draft_tokens"] = u.draft_tokens;
        j["draft_accepted_tokens"] = u.draft_accepted_tokens;
    }
}

inline void from_json(const nlohmann::json &j, Usage &u)
{
    j.at("prompt_tokens").get_to(u.prompt_tokens);
    j.at("completion_tokens").get_to(u.completion_tokens);
    j.at("total_tokens").get_to(u.total_tokens);
    if (j.contains("draft_tokens")) j.at("draft_tokens").get_to(u.draft_tokens);
    if (j.contains("draft_accepted_tokens")) j.at("draft_accepted_tokens").get_to(u.draft_accepted_tokens);
}

/**
 * @struct CompletionResponse
* @brief Results from text completion requests
*/
struct CompletionResponse
{
    std::string text;
    std::string reasoningContent;      ///< Chain-of-thought / reasoning (e.g. DeepSeek reasoning_content)
    std::string model;
    Usage usage;
    std::string provider;  // "openai", "anthropic", etc.
    double cost = 0.0;
    std::vector<ToolCall> toolCalls;  ///< Tool calls made by the model
    std::string finishReason;          ///< Reason completion finished (stop, tool_calls, length, etc.)
    bool fromCache = false;            ///< Whether response was served from cache
};

inline void to_json(nlohmann::json &j, const CompletionResponse &r)
{
    j = nlohmann::json{
        {"text", r.text},
        {"model", r.model},
        {"usage", r.usage},
        {"provider", r.provider},
        {"cost", r.cost},
        {"finish_reason", r.finishReason},
        {"from_cache", r.fromCache}
    };
    if (!r.reasoningContent.empty()) j["reasoning_content"] = r.reasoningContent;
    if (!r.toolCalls.empty()) j["tool_calls"] = r.toolCalls;
}

inline void from_json(const nlohmann::json &j, CompletionResponse &r)
{
    j.at("text").get_to(r.text);
    j.at("model").get_to(r.model);
    j.at("usage").get_to(r.usage);
    j.at("provider").get_to(r.provider);
    if (j.contains("reasoning_content")) j.at("reasoning_content").get_to(r.reasoningContent);
    if (j.contains("cost")) j.at("cost").get_to(r.cost);
    if (j.contains("tool_calls")) j.at("tool_calls").get_to(r.toolCalls);
    if (j.contains("finish_reason")) j.at("finish_reason").get_to(r.finishReason);
    if (j.contains("from_cache")) j.at("from_cache").get_to(r.fromCache);
}

/**
 * @struct EmbeddingRequest
* @brief Parameters for embedding generation requests
*/
struct EmbeddingRequest
{
    std::string model;
    std::variant<std::string, std::vector<std::string>> input;
    std::optional<int> dimensions; ///< Loom normalized prefix length; absent selects 1024.
};

/**
 * @struct Embedding
 * @brief Single embedding vector with index
 */
struct Embedding
{
    int index;
    std::vector<float> embedding;
};

/**
 * @struct EmbeddingResponse
 * @brief Results from embedding generation requests
 */
struct EmbeddingResponse
{
    std::string model;
    std::vector<Embedding> data;
    Usage usage;
};

// ========== Multimodal: Speech-to-text (STT) ==========

/**
 * @struct AudioTranscriptionRequest
 * @brief Parameters for audio transcription (speech-to-text) requests
 */
struct AudioTranscriptionRequest
{
    std::string model;
    std::vector<uint8_t> audio;              ///< Raw audio file bytes
    std::string filename{ "audio.wav" };     ///< Original filename; extension informs the decoder
    std::optional<std::string> language;     ///< ISO-639-1 language hint
    std::optional<std::string> prompt;       ///< Optional decoding prompt / bias text
    std::optional<double> temperature;       ///< Sampling temperature
    std::optional<std::string> responseFormat; ///< json, text, verbose_json, srt, vtt
    std::optional<bool> wordTimestamps;      ///< Request word-level timestamps (verbose_json)
    std::optional<bool> diarize;             ///< Request speaker diarization (engine-dependent)
    std::optional<std::string> api_key;
    std::optional<std::string> provider;
};

/**
 * @struct TranscriptionWord
 * @brief A single word with its time span and optional speaker
 */
struct TranscriptionWord
{
    std::string word;
    double start = 0.0;          ///< Start time in seconds
    double end = 0.0;            ///< End time in seconds
    std::optional<int> speaker;  ///< Speaker index when diarization is available
};

/**
 * @struct TranscriptionSegment
 * @brief A contiguous transcript segment with timing, optional speaker and words
 */
struct TranscriptionSegment
{
    int id = 0;
    double start = 0.0;          ///< Start time in seconds
    double end = 0.0;            ///< End time in seconds
    std::string text;
    std::optional<int> speaker;  ///< Speaker index when diarization is available
    std::vector<TranscriptionWord> words;
};

/**
 * @struct AudioTranscriptionResponse
 * @brief Results from audio transcription requests
 */
struct AudioTranscriptionResponse
{
    std::string text;
    std::string model;
    std::string provider;
    std::string language;    ///< Detected language, if reported
    double duration = 0.0;   ///< Audio duration in seconds, if reported
    double cost = 0.0;
    std::vector<TranscriptionSegment> segments; ///< Timed segments (verbose_json); empty for plain text
};

// ========== Multimodal: Speaker embedding (voice identity) ==========

/**
 * @struct AudioEmbeddingRequest
 * @brief Parameters for a speaker-embedding (voice fingerprint) request
 */
struct AudioEmbeddingRequest
{
    std::string model;
    std::vector<uint8_t> audio;            ///< Raw audio file bytes (WAV)
    std::string filename{ "audio.wav" };   ///< Original filename; extension informs the decoder
    std::optional<std::string> provider;
};

/**
 * @struct AudioEmbeddingResponse
 * @brief A single fixed-length speaker-embedding vector for the input audio
 */
struct AudioEmbeddingResponse
{
    std::string model;
    std::string provider;
    std::vector<float> embedding;   ///< L2-comparable voice fingerprint
    double duration = 0.0;          ///< Audio duration in seconds
};

// ========== Multimodal: Audio classification (sound tagging) ==========

/**
 * @struct AudioClassificationRequest
 * @brief Parameters for an audio-tagging (sound event) request
 */
struct AudioClassificationRequest
{
    std::string model;
    std::vector<uint8_t> audio;            ///< Raw audio file bytes (WAV)
    std::string filename{ "audio.wav" };
    std::optional<int> topK;               ///< Max labels to return (default: model config)
    std::optional<std::string> provider;
};

/**
 * @struct AudioTag
 * @brief A single audio-event label with its probability
 */
struct AudioTag
{
    std::string label;
    float score = 0.0f;
};

/**
 * @struct AudioClassificationResponse
 * @brief Ranked audio-event labels for the input audio (most probable first)
 */
struct AudioClassificationResponse
{
    std::string model;
    std::string provider;
    std::vector<AudioTag> tags;
    double duration = 0.0;
};

// ========== Multimodal: Text-to-speech (TTS) ==========

/**
 * @struct SpeechRequest
 * @brief Parameters for speech synthesis (text-to-speech) requests
 */
struct SpeechRequest
{
    std::string model;
    std::string input;                       ///< Text to synthesize
    std::string voice{ "alloy" };            ///< Voice identifier
    std::optional<std::string> responseFormat; ///< mp3, opus, aac, flac, wav, pcm
    std::optional<double> speed;             ///< Playback speed (0.25 - 4.0)
    std::optional<std::string> api_key;
    std::optional<std::string> provider;
};

/**
 * @struct SpeechResponse
 * @brief Results from speech synthesis requests
 */
struct SpeechResponse
{
    std::vector<uint8_t> audio;   ///< Raw synthesized audio bytes
    std::string format;           ///< Container/codec of the returned audio
    std::string model;
    std::string provider;
    double duration = 0.0;        ///< Length of the audio in seconds, 0 when the provider does not report it
    double cost = 0.0;
};

/**
 * @struct VoiceRequest
 * @brief A reference clip from which a speech model learns a voice
 */
struct VoiceRequest
{
    std::string model;
    std::string name;             ///< SpeechRequest::voice value that selects it
    std::vector<uint8_t> audio;   ///< 16-bit PCM WAV of one speaker
    std::string transcript;       ///< The exact words of the clip; empty copies only the timbre
};

/**
 * @struct VoiceInfo
 * @brief A voice that a speech model can use
 */
struct VoiceInfo
{
    std::string name;
    std::string transcript;
    bool cloned = false;          ///< Created from a clip, not built into the model
};

// ========== Multimodal: Image generation (diffusion) ==========

/**
 * @struct ImageGenerationRequest
 * @brief Parameters for image generation (diffusion) requests
 */
struct ImageGenerationRequest
{
    std::string model;
    std::string prompt;
    std::optional<std::string> negativePrompt; ///< Local diffusion only; ignored by OpenAI
    std::optional<int> n;                       ///< Number of images to generate
    std::optional<std::string> size;            ///< e.g. "1024x1024"
    std::optional<int> steps;                   ///< Diffusion steps (local engines)
    std::optional<int64_t> seed;                ///< RNG seed (local / reproducibility)
    std::optional<std::string> responseFormat;  ///< url or b64_json
    std::optional<std::string> api_key;
    std::optional<std::string> provider;
};

/**
 * @struct GeneratedImage
 * @brief A single generated image result
 */
struct GeneratedImage
{
    std::string url;          ///< Populated when responseFormat == "url"
    std::string b64Json;      ///< Base64-encoded image when responseFormat == "b64_json"
    std::string revisedPrompt; ///< Provider-revised prompt, if any
};

/**
 * @struct ImageGenerationResponse
 * @brief Results from image generation requests
 */
struct ImageGenerationResponse
{
    std::vector<GeneratedImage> images;
    std::string model;
    std::string provider;
    double cost = 0.0;
};

/**
 * @class ArbiterAI
 * @brief Main interface for ArbiterAI LLM operations
 *
 * Provides methods for:
 * - Initializing the library
 * - Text completion (standard and streaming)
 * - Embedding generation
 * - Model download status tracking
 * - ChatClient factory for stateful sessions
 */

// Forward declaration
class ChatClient;
struct ChatConfig;

class ArbiterAI
{
public:
    static ArbiterAI &instance();

    /// Get the library version.
    static VersionInfo getVersion();

    ArbiterAI(
        bool enableCache = false,
        const std::filesystem::path &cacheDir = "",
        std::chrono::seconds ttl = std::chrono::seconds(0),
        double spendingLimit = -1.0,
        const std::filesystem::path &costStateFile = "");
    ~ArbiterAI();

    /**
    * @brief Initialize the ArbiterAI library
    * @param configPaths Additive local directories containing models/, backends/
    * and connections.json. The selected remote/cache source loads first.
    * @return ErrorCode indicating success or failure
    */
    ErrorCode initialize(const std::vector<std::filesystem::path> &configPaths);
    /// Select a remote/cache source independently of the additive local paths.
    /// ModelManager sync controls still take precedence over source.enabled.
    ErrorCode initialize(const std::vector<std::filesystem::path> &configPaths, const RemoteConfigOptions &remoteConfig);

    // ========== ChatClient Factory ==========

    /**
     * @brief Create a new ChatClient for a chat session
     * @param config Configuration for the chat client
     * @return Shared pointer to the new ChatClient, or nullptr on failure
     *
     * Each client maintains its own state and should be created per chat session.
     * Create a new client when the chat restarts.
     *
     * @code
     * ChatConfig config;
     * config.model = "gpt-4";
     * config.temperature = 0.7;
     * auto client = ArbiterAI::instance().createChatClient(config);
     * @endcode
     */
    std::shared_ptr<ChatClient> createChatClient(const ChatConfig& config);

    /**
     * @brief Create a ChatClient with default configuration for a model
     * @param model Model identifier
     * @return Shared pointer to the new ChatClient, or nullptr on failure
     */
    std::shared_ptr<ChatClient> createChatClient(const std::string& model);

    // ========== Model Information ==========

    /**
     * @brief Check if a model requires an API key
     * @param model Name of the model to check
     * @return true if API key is required, false otherwise
     */
    bool doesModelNeedApiKey(const std::string &model);

    /**
     * @brief Check if a provider supports model downloads
     * @param provider Name of the provider to check
     * @return true if downloads are supported, false otherwise
     */
    bool supportModelDownload(const std::string &provider);

    /**
     * @brief Get information about a model
     * @param modelName Name of the model
     * @param[out] info Model information
     * @return ErrorCode::Success if found, ErrorCode::UnknownModel otherwise
     */
    ErrorCode getModelInfo(const std::string& modelName, ModelInfo& info);

    /**
     * @brief Get list of available models
     * @param[out] models Vector of model names
     * @return ErrorCode::Success
     */
    ErrorCode getAvailableModels(std::vector<std::string>& models);

    // ========== Stateless Completion (Convenience) ==========

    /**
     * @brief Perform text completion (stateless convenience method)
     * @param request Completion parameters
     * @param[out] response Completion results
     * @return ErrorCode indicating success or failure
     *
     * @note For multi-turn conversations, prefer using ChatClient
     * @note Explicit max_tokens=0 warms local llama prompts without generated output
     * or response-cache access. Success retains best-effort resident state and releases
     * the slot; response.finishReason is "length". Unsupported zero/negative limits
     * return InvalidRequest before dispatch.
     */
    ErrorCode completion(const CompletionRequest &request, CompletionResponse &response);

    /// Read-only advisory lookup for already loaded local text/tool conversations.
    /// No loading, inference, reservation, response-cache access or usage/LRU changes.
    ErrorCode lookupCache(const CompletionRequest &request, CacheLookupResult &result,
        const std::string &variant="");

    /**
     * @brief Perform streaming completion (stateless convenience method)
     * @param request Completion parameters
     * @param callback Function to receive streaming chunks
     * @return ErrorCode indicating success or failure
     * @note Successful local max_tokens=0 warming emits no generated chunks.
     */
    ErrorCode streamingCompletion(const CompletionRequest &request,
        std::function<void(const std::string &)> callback);

    /**
     * @brief Perform streaming completion with queue wait notification
     * @param request Completion parameters
     * @param callback Function to receive streaming chunks
     * @param waitCallback Called periodically while waiting for backend availability
     * @return ErrorCode indicating success or failure
     */
    ErrorCode streamingCompletion(const CompletionRequest &request,
        std::function<void(const std::string &)> callback,
        std::function<void()> waitCallback);

    /**
     * @brief Process multiple completion requests in batch
     * @param requests Vector of completion requests
     * @return Vector of completion responses
     * @note Local zero-token successes have empty text with model/provider/usage/length
     * metadata and bypass response caching. Rejected entries use default empty results.
     */
    std::vector<CompletionResponse> batchCompletion(const std::vector<CompletionRequest> &requests);

    /**
     * @brief Generate embeddings for input text
     * @param request Embedding generation parameters
     * @param[out] response Generated embeddings
     * @return ErrorCode indicating success or failure
     */
    ErrorCode getEmbeddings(const EmbeddingRequest &request, EmbeddingResponse &response);

    // ========== Multimodal (STT / TTS / Image) ==========

    /**
     * @brief Transcribe audio to text (speech-to-text)
     * @param request Transcription parameters (audio bytes + options)
     * @param[out] response Transcription results
     * @return ErrorCode indicating success or failure
     */
    ErrorCode transcribe(const AudioTranscriptionRequest &request, AudioTranscriptionResponse &response);

    /**
     * @brief Compute a speaker-embedding (voice fingerprint) for audio
     * @param request Audio bytes + model
     * @param[out] response The embedding vector
     * @return ErrorCode indicating success or failure
     */
    ErrorCode embedAudio(const AudioEmbeddingRequest &request, AudioEmbeddingResponse &response);

    /**
     * @brief Classify audio into sound-event labels (music, speech, TV, …)
     * @param request Audio bytes + model
     * @param[out] response Ranked labels with probabilities
     * @return ErrorCode indicating success or failure
     */
    ErrorCode classifyAudio(const AudioClassificationRequest &request, AudioClassificationResponse &response);

    /**
     * @brief Synthesize speech from text (text-to-speech)
     * @param request Speech synthesis parameters
     * @param[out] response Synthesized audio bytes
     * @return ErrorCode indicating success or failure
     */
    ErrorCode synthesizeSpeech(const SpeechRequest &request, SpeechResponse &response);

    /**
     * @brief Save a voice cloned from a reference clip, replacing one of the same name
     * @param request Model, voice name, clip and the clip's transcript
     * @param[out] voice The saved voice
     * @return NotImplemented when the model's provider cannot clone voices
     */
    ErrorCode createVoice(const VoiceRequest &request, VoiceInfo &voice);

    /// List the voices of a speech model.
    ErrorCode listVoices(const std::string &model, std::vector<VoiceInfo> &voices);

    /// Delete a cloned voice. InvalidRequest when there is none of that name.
    ErrorCode deleteVoice(const std::string &model, const std::string &name);

    /**
     * @brief Generate image(s) from a text prompt (diffusion)
     * @param request Image generation parameters
     * @param[out] response Generated image(s)
     * @return ErrorCode indicating success or failure
     */
    ErrorCode generateImage(const ImageGenerationRequest &request, ImageGenerationResponse &response);

    /**
     * @brief Get download status for a model
     * @param modelName Name of the model to check
     * @param[out] error Error message if download failed
     * @return ErrorCode indicating current status
     */
    ErrorCode getDownloadStatus(const std::string &modelName, std::string &error);

    // ========== Local Model Management ==========

    /**
     * @brief Load a local model, preserving the accepted request across unload/eviction.
     * @param model Model name
     * @param variant Nonempty selects a variant; empty reuses saved intent, or auto-selects.
     * @param contextSize Positive replaces saved context; 0 reuses it, or the model default.
     * @param optionsOverride nullptr reuses the saved override; a non-null pointer replaces it.
     *        An empty RuntimeOptions returns to CURRENT config defaults. Each fresh load
     *        merges the current model config with this override, retaining override provenance.
     * @param targetDevices Nonempty selects GPU indices; empty reuses saved intent, or auto-selects.
     *
     * Resident load-time changes reload; busy/locked models refuse reloads. Failed reloads
     * attempt to restore prior settings and preserve the previous request. Live options
     * (reasoning budget and sampling) apply without reload, including Default/unset values.
     * Missing files return ModelDownloading and retain the accepted request through failure
     * and retry. Other failed/refused requests do not replace it. Settings are process-local;
     * reset, config deletion and deletion of a recorded variant file forget them.
     * @return ErrorCode indicating success, ModelDownloading, or failure
     */
    ErrorCode loadModel(const std::string &model, const std::string &variant="", int contextSize=0,
        const RuntimeOptions *optionsOverride=nullptr, const std::vector<int> &targetDevices={});

    /**
     * @brief Download model files without loading into VRAM
     *
     * Launches an async background download that respects the concurrent
     * download limit.  Returns ModelDownloading on success (download started),
     * Success if files are already present, or an error code.
     * @param model Model name
     * @param variant Quantization variant (empty = auto-select)
     * @return ErrorCode::ModelDownloading, Success, ModelNotFound, InsufficientStorage
     */
    ErrorCode downloadModel(const std::string &model, const std::string &variant="");

    /**
     * @brief Cancel an in-flight model download
     * @param model Model name
     * @return Success if a download was cancelled, ModelNotFound if none was active
     */
    ErrorCode cancelDownload(const std::string &model);

    /**
     * @brief Set the maximum number of concurrent model downloads
     * @param max Maximum concurrent downloads (minimum 1, default 2)
     */
    void setMaxConcurrentDownloads(int max);

    /**
     * @brief Get the current concurrent download limit
     * @return Maximum concurrent downloads
     */
    int getMaxConcurrentDownloads() const;

    /**
     * @brief Unload a model from VRAM/RAM
     * @param model Model name
     * @return ErrorCode indicating success or failure
     */
    ErrorCode unloadModel(const std::string &model);

    /**
     * @brief Pin a model to keep it in RAM for quick reload
     * @param model Model name
     * @return ErrorCode indicating success or failure
     */
    ErrorCode pinModel(const std::string &model);

    /**
     * @brief Unpin a model, allowing LRU eviction
     * @param model Model name
     * @return ErrorCode indicating success or failure
     */
    ErrorCode unpinModel(const std::string &model);

    /**
     * @brief Lock a loaded model: it is not unloaded, evicted, swapped out or
     * reloaded with new settings until unlocked, and a model that does not fit
     * on the GPU beside it fails to load (ModelLocked) instead of falling back
     * to the CPU
     * @param model Model name
     * @return ErrorCode indicating success or failure
     */
    ErrorCode lockModel(const std::string &model);

    /**
     * @brief Unlock a locked model
     * @param model Model name
     * @return ErrorCode indicating success or failure
     */
    ErrorCode unlockModel(const std::string &model);

    /**
     * @brief Get hardware fit capabilities for all local models
     * @return Vector of ModelFit results
     */
    std::vector<ModelFit> getLocalModelCapabilities();

    /**
     * @brief Get state of all loaded/tracked models
     * @return Vector of LoadedModel states
     */
    std::vector<LoadedModel> getLoadedModels();

    // ========== Telemetry ==========

    /**
     * @brief Get a current system snapshot including hardware, loaded models, and performance
     * @return SystemSnapshot with current state
     */
    SystemSnapshot getTelemetrySnapshot() const;

    /**
     * @brief Get inference history within a time window
     * @param window Time window to query (e.g., 5 minutes)
     * @return Vector of InferenceStats entries within the window
     */
    std::vector<InferenceStats> getInferenceHistory(std::chrono::minutes window, size_t minCount=0) const;

    /**
     * @brief Shutdown the library and clean up resources
     * @return ErrorCode::Success
     */
    ErrorCode shutdown();

    bool initialized = false;
    std::map<std::string, std::unique_ptr<class BaseProvider>> providers;
    std::map<std::string, std::string> connectionModels;  ///< Maps model name to connection name

    /**
     * @brief Get or create a shared provider reference
     * @param providerName Provider identifier
     * @return Shared pointer to the provider, or nullptr if unknown
     */
    std::shared_ptr<BaseProvider> getSharedProvider(const std::string& providerName);

private:
    // Stateless Loom translations can outlive facade shutdown while the
    // process-wide controller independently drains the native residency.
    std::shared_ptr<BaseProvider> m_loomProvider;

    /**
     * @brief Load provider configuration from a JSON file
     * @param configPath Path to providers.json configuration file
     */
    void loadProviderConfig(const std::filesystem::path& configPath);

    std::unique_ptr<CacheManager> m_cacheManager;
    std::unique_ptr<CostManager> m_costManager;
};

}//namespace arbiterAI

#endif//_arbiterAI_hermes_h
