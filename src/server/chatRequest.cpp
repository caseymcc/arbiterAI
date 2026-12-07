#include "chatRequest.h"

#include "arbiterAI/modelManager.h"

#include <optional>

namespace arbiterAI
{
namespace server
{

bool parseChatMessages(const nlohmann::json &messagesJson, std::vector<Message> &messages, RequestError &error)
{
    for(const nlohmann::json &msg:messagesJson)
    {
        Message m;
        m.role=msg.at("role").get<std::string>();

        // content can be null for assistant messages with tool_calls
        // content can be a string or an array of content parts (OpenAI spec)
        if(msg.contains("content") && !msg.at("content").is_null())
        {
            m.content=contentToString(msg.at("content"));

            std::string partsError;
            if(!contentToParts(msg.at("content"), m.parts, partsError))
            {
                error={partsError, "messages", "invalid_content"};
                return false;
            }

            // Text-only content needs no parts: the flattened string is what
            // every text provider reads.
            if(!m.hasImageParts())
                m.parts.clear();
        }

        // tool_call_id for role="tool" messages
        if(msg.contains("tool_call_id"))
            m.toolCallId=msg.at("tool_call_id").get<std::string>();

        // tool_calls for role="assistant" messages
        if(msg.contains("tool_calls"))
        {
            std::vector<ToolCall> calls;
            for(const nlohmann::json &tc:msg.at("tool_calls"))
            {
                ToolCall call;
                call.id=tc.at("id").get<std::string>();
                call.name=tc.at("function").at("name").get<std::string>();
                std::string argsStr=tc.at("function").at("arguments").get<std::string>();
                try
                {
                    call.arguments=nlohmann::json::parse(argsStr);
                }
                catch(...)
                {
                    call.arguments=argsStr;
                }
                calls.push_back(std::move(call));
            }
            m.toolCalls=std::move(calls);
        }

        // name field
        if(msg.contains("name"))
            m.name=msg.at("name").get<std::string>();

        messages.push_back(std::move(m));
    }
    return true;
}

bool checkImageInput(const std::vector<Message> &messages, const std::string &model, RequestError &error)
{
    if(!hasImageContent(messages))
        return true;

    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo(model);
    if(info.has_value() && info->supportsImageInput())
        return true;

    error={"Model '"+model+"' does not accept image input (its input_modalities has no \"image\")",
        "messages", "unsupported_content"};
    return false;
}

bool parseLoraList(const nlohmann::json &j, std::vector<LoraRequest> &lora, std::string &error)
{
    if(!j.is_array())
    {
        error="lora must be an array of {id, scale}";
        return false;
    }
    for(const nlohmann::json &entry:j)
    {
        if(!entry.is_object()||!entry.contains("id")||!entry["id"].is_number_integer()
            ||!entry.contains("scale")||!entry["scale"].is_number())
        {
            error="each lora entry is {\"id\": <integer>, \"scale\": <number>}";
            return false;
        }
        lora.push_back(LoraRequest{entry["id"].get<int>(), entry["scale"].get<double>()});
    }
    return true;
}

} // namespace server
} // namespace arbiterAI
