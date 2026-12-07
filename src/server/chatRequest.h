#ifndef _ARBITERAI_SERVER_CHATREQUEST_H_
#define _ARBITERAI_SERVER_CHATREQUEST_H_

#include "arbiterAI/arbiterAI.h"

#include <nlohmann/json.hpp>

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

/// Parse an OpenAI `messages` array. Image parts are decoded into
/// Message::parts; a remote, malformed or oversized image refuses the request.
bool parseChatMessages(const nlohmann::json &messagesJson, std::vector<Message> &messages, RequestError &error);

/// Refuse images sent to a model whose config does not list "image" in
/// input_modalities.
bool checkImageInput(const std::vector<Message> &messages, const std::string &model, RequestError &error);

/// Reads a lora list [{id, scale}]: a request's lora field, or the body of
/// POST /api/models/{m}/lora.
bool parseLoraList(const nlohmann::json &j, std::vector<LoraRequest> &lora, std::string &error);

} // namespace server
} // namespace arbiterAI

#endif//_ARBITERAI_SERVER_CHATREQUEST_H_
