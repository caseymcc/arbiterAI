#include "chatRequest.h"

#include "arbiterAI/modelManager.h"

#include <algorithm>
#include <optional>

namespace arbiterAI
{
namespace server
{

bool parsePromptCacheKey(const nlohmann::json &body, const std::optional<std::string> &header,
    std::optional<std::string> &key, RequestError &error)
{
    key.reset();
    if(body.contains("prompt_cache_key"))
    {
        const nlohmann::json &value=body.at("prompt_cache_key");
        if(!value.is_string())
        {
            error={"prompt_cache_key must be a string", "prompt_cache_key", "invalid_request"};
            return false;
        }
        key=value.get<std::string>();
    }
    else
        key=header;

    if(key.has_value() && key->size()>256)
    {
        error={"prompt_cache_key must not exceed 256 bytes", "prompt_cache_key", "invalid_request"};
        return false;
    }
    return true;
}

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
#ifdef ARBITERAI_ENABLE_LLAMA
    std::string detail;
    if(!checkImageParts(messages, detail))
    {
        error={detail, "messages", "invalid_content"};
        return false;
    }
#endif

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

nlohmann::json loraAdaptersJson(const std::string &modelName, const ModelInfo &info, const std::optional<std::vector<LoadedLora>> &loaded)
{
    nlohmann::json adapters=nlohmann::json::array();
    if(loaded.has_value())
    {
        for(size_t i=0; i<loaded->size(); ++i)
        {
            const LoadedLora &lora=(*loaded)[i];
            nlohmann::json adapter={
                {"id", static_cast<int>(i)},
                {"name", lora.name},
                {"filename", lora.filename},
                {"scale", lora.scale},
                {"path", lora.path}
            };
            // the config may have changed since the load: its entry for the same file
            auto config=std::find_if(info.loraAdapters.begin(), info.loraAdapters.end(),
                [&lora](const LoraAdapterConfig &entry) { return entry.download.filename==lora.filename; });
            adapter["default_scale"]=config!=info.loraAdapters.end()?config->scale:lora.scale;
            adapters.push_back(adapter);
        }
    }
    else
    {
        for(size_t i=0; i<info.loraAdapters.size(); ++i)
        {
            const LoraAdapterConfig &config=info.loraAdapters[i];
            adapters.push_back({
                {"id", static_cast<int>(i)},
                {"name", config.name},
                {"filename", config.download.filename},
                {"default_scale", config.scale},
                {"scale", config.scale}
            });
        }
    }
    return nlohmann::json{{"model", modelName}, {"loaded", loaded.has_value()}, {"adapters", adapters}};
}

} // namespace server
} // namespace arbiterAI
