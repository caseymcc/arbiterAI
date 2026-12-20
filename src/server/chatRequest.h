#ifndef _ARBITERAI_SERVER_CHATREQUEST_H_
#define _ARBITERAI_SERVER_CHATREQUEST_H_

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/modelRuntime.h"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace arbiterAI
{
namespace server
{

/// Why a chat request was refused: the fields of an OpenAI error body.
struct RequestError {
    std::string message;
    std::string param;
    std::string code;
};

/// Resolve the optional body key before the HTTP fallback. Explicit empty
/// disables affinity; the effective key must be a string of at most 256 bytes.
bool parsePromptCacheKey(const nlohmann::json &body, const std::optional<std::string> &header,
    std::optional<std::string> &key, RequestError &error);

/// Parse an OpenAI `messages` array. Image parts are decoded into
/// Message::parts; a remote, malformed or oversized image refuses the request.
bool parseChatMessages(const nlohmann::json &messagesJson, std::vector<Message> &messages, RequestError &error,
    bool preserveUnsupportedContent=false);

/// Side-effect-free parsing shared by completion and cache lookup. Lookup keeps
/// unsupported modalities observable instead of flattening them to text.
bool parseChatRequestBody(const std::string &body, nlohmann::json &requestJson, RequestError &error);
bool parseChatRequest(const nlohmann::json &requestJson, CompletionRequest &request, RequestError &error,
    bool preserveUnsupportedContent=false);
bool validateChatOutputLimit(const nlohmann::json &requestJson, const CompletionRequest &request, RequestError &error);

/// Public scalar observation only: no cached tokens, prompts or state payloads.
nlohmann::json cacheLookupResultJson(const CacheLookupResult &result);

/// Refuse images sent to a model whose config does not list "image" in
/// input_modalities.
bool checkImageInput(const std::vector<Message> &messages, const std::string &model, RequestError &error);

/// Reads a lora list [{id, scale}]: a request's lora field, or the body of
/// POST /api/models/{m}/lora.
bool parseLoraList(const nlohmann::json &j, std::vector<LoraRequest> &lora, std::string &error);

/// GET /api/models/{m}/lora's body: a loaded model's adapters (\p loaded, the
/// ids requests use) with their current scales, else the config's.
nlohmann::json loraAdaptersJson(const std::string &modelName, const ModelInfo &info, const std::optional<std::vector<LoadedLora>> &loaded);

} // namespace server
} // namespace arbiterAI

#endif//_ARBITERAI_SERVER_CHATREQUEST_H_
