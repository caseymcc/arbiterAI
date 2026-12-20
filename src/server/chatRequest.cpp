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

bool parseChatMessages(const nlohmann::json &messagesJson, std::vector<Message> &messages, RequestError &error,
    bool preserveUnsupportedContent)
{
    if(!messagesJson.is_array()||messagesJson.empty())
    {
        error={"messages must be a nonempty array", "messages", "invalid_request"};
        return false;
    }
    size_t checkpointCount=std::count_if(messages.begin(), messages.end(),
        [](const Message &message) { return message.cacheCheckpoint; });
    for(const nlohmann::json &msg:messagesJson)
    {
        Message m;
        m.role=msg.at("role").get<std::string>();
        if(msg.contains("cache_checkpoint"))
        {
            const std::string field="messages["+std::to_string(messages.size())+"].cache_checkpoint";
            if(!msg.at("cache_checkpoint").is_boolean())
            {
                error={field+" must be a boolean", field, "invalid_cache_checkpoint"};
                return false;
            }
            m.cacheCheckpoint=msg.at("cache_checkpoint").get<bool>();
            if(m.cacheCheckpoint && ++checkpointCount>kMaxMessageCheckpoints)
            {
                error={field+" exceeds the limit of "+std::to_string(kMaxMessageCheckpoints)
                    +" explicit checkpoints per request", field, "invalid_cache_checkpoint"};
                return false;
            }
        }

        // content can be null for assistant messages with tool_calls
        // content can be a string or an array of content parts (OpenAI spec)
        if(msg.contains("content") && !msg.at("content").is_null())
        {
            if(!msg.at("content").is_string()&&!msg.at("content").is_array())
            {
                error={"message content must be a string, array or null", "messages", "invalid_content"};
                return false;
            }
            m.content=contentToString(msg.at("content"));

            std::string partsError;
            if(!contentToParts(msg.at("content"), m.parts, partsError))
            {
                error={partsError, "messages", "invalid_content"};
                return false;
            }

            // Text-only content needs no parts: the flattened string is what
            // every text provider reads.
            if(preserveUnsupportedContent&&msg.at("content").is_array())
            {
                for(const nlohmann::json &part:msg.at("content"))
                {
                    if(part.is_string())
                        continue;
                    if(!part.is_object()||!part.contains("type")||!part.at("type").is_string())
                    {
                        error={"content parts must have a string type", "messages", "invalid_content"};
                        return false;
                    }
                    const std::string type=part.at("type").get<std::string>();
                    if(type!="text"&&type!="image_url"&&type!="input_image")
                        m.parts.push_back({type, "", {}, ""});
                }
            }
            if(!m.hasImageParts()&&(!preserveUnsupportedContent
                ||std::all_of(m.parts.begin(), m.parts.end(), [](const ContentPart &part) { return part.type=="text"; })))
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

bool parseChatRequestBody(const std::string &body, nlohmann::json &requestJson, RequestError &error)
{
    bool parsingPriority=false;

    try
    {
        // Numeric overflow throws before a value reaches normal field validation.
        requestJson=nlohmann::json::parse(body,
            [&parsingPriority](int depth, nlohmann::json::parse_event_t event, nlohmann::json &value)
            {
                if(depth==1 && event==nlohmann::json::parse_event_t::key)
                    parsingPriority=value=="priority";
                return true;
            });
    }
    catch(const nlohmann::json::parse_error &e)
    {
        error={"Failed to parse JSON body", "", "parse_error"};
        return false;
    }
    catch(const nlohmann::json::out_of_range &)
    {
        error=parsingPriority
            ?RequestError{"priority must be an integer in [-2147483648, 2147483647]", "priority", "invalid_request"}
            :RequestError{"Failed to parse JSON body", "", "parse_error"};
        return false;
    }

    return true;
}

bool parseChatRequest(const nlohmann::json &requestJson, CompletionRequest &request, RequestError &error,
    bool preserveUnsupportedContent)
{
    request=CompletionRequest();
    try
    {
        if(!parsePromptCacheKey(requestJson, std::nullopt, request.prompt_cache_key, error))
            return false;
        std::string thinkingErrorParam;
        if(parseCompletionEnableThinking(requestJson, request.enable_thinking, thinkingErrorParam)!=ErrorCode::Success)
        {
            error={thinkingErrorParam+" must be a JSON "
                +(thinkingErrorParam=="chat_template_kwargs"?"object":"boolean"), thinkingErrorParam, "invalid_request"};
            return false;
        }
        if(parseCompletionPriority(requestJson, request.priority)!=ErrorCode::Success)
        {
            error={"priority must be an integer in [-2147483648, 2147483647]", "priority", "invalid_request"};
            return false;
        }
        request.model=requestJson.at("model").get<std::string>();
        if(request.model.empty())
        {
            error={"model must not be empty", "model", "invalid_request"};
            return false;
        }
        if(requestJson.contains("stream"))
            requestJson.at("stream").get<bool>();
        if(requestJson.contains("max_tokens"))
            request.max_tokens=requestJson.at("max_tokens").get<int>();
        else if(requestJson.contains("max_completion_tokens"))
            request.max_tokens=requestJson.at("max_completion_tokens").get<int>();
        if(!parseChatMessages(requestJson.at("messages"), request.messages, error, preserveUnsupportedContent))
            return false;
        if(requestJson.contains("temperature"))
            request.temperature=requestJson.at("temperature").get<double>();
        if(requestJson.contains("seed"))
            request.seed=requestJson.at("seed").get<int64_t>();

        if(requestJson.contains("top_p"))
            request.top_p=requestJson.at("top_p").get<double>();
        if(requestJson.contains("presence_penalty"))
            request.presence_penalty=requestJson.at("presence_penalty").get<double>();
        if(requestJson.contains("frequency_penalty"))
            request.frequency_penalty=requestJson.at("frequency_penalty").get<double>();
        if(requestJson.contains("stop"))
        {
            if(requestJson.at("stop").is_string())
                request.stop=std::vector<std::string>{requestJson.at("stop").get<std::string>()};
            else
                request.stop=requestJson.at("stop").get<std::vector<std::string>>();
        }

        // llama.cpp extension: reuse the KV cache for the common prompt prefix
        if(requestJson.contains("cache_prompt"))
            request.cache_prompt=requestJson.at("cache_prompt").get<bool>();

        // llama-server's per-request LoRA scales: [{id, scale}]
        if(requestJson.contains("lora"))
        {
            std::vector<LoraRequest> lora;
            std::string loraError;
            if(!parseLoraList(requestJson.at("lora"), lora, loraError))
            {
                error={loraError, "lora", "invalid_request"};
                return false;
            }
            request.lora=lora;
        }

        // llama-server's sampling fields; logit_bias is OpenAI's map of token id to bias
        samplingFieldsFromJson(requestJson, request);
        if(request.logit_bias.has_value())
        {
            for(const std::pair<const std::string, double> &entry:*request.logit_bias)
            {
                if(entry.first.empty()||entry.first.find_first_not_of("0123456789")!=std::string::npos)
                {
                    error={"logit_bias key '"+entry.first+"' is not a token id", "logit_bias", "invalid_request"};
                    return false;
                }
            }
        }
        // llama-server's per-request speculative fields; p_min is the drafter's load-time value
        if(requestJson.contains("speculative.p_min"))
        {
            error={"speculative.p_min cannot be set per request: llama.cpp reads it when the model loads "
                "(runtime_options.speculative.p_min)", "speculative.p_min", "invalid_request"};
            return false;
        }
        speculativeFieldsFromJson(requestJson, request);
        nlohmann::json speculativeFields;
        if(request.speculative_n_max.has_value())
            speculativeFields["n_max"]=request.speculative_n_max.value();
        if(request.speculative_n_min.has_value())
            speculativeFields["n_min"]=request.speculative_n_min.value();
        nlohmann::json samplingFields;
        samplingFieldsToJson(samplingFields, request);
        std::vector<std::string> samplingErrors;
        if(!checkSamplingFields(samplingFields, samplingErrors)
            ||!checkSamplingFields(speculativeFields, samplingErrors, SpeculativeGroup))
        {
            error={samplingErrors.front(), "", "invalid_request"};
            return false;
        }

        // Parse tools in OpenAI format: [{type: "function", function: {...}}]
        if(requestJson.contains("tools"))
        {
            if(!requestJson.at("tools").is_array()&&!requestJson.at("tools").is_null())
            {
                error={"tools must be an array", "tools", "invalid_request"};
                return false;
            }
            std::vector<ToolDefinition> tools;
            for(const nlohmann::json &toolJson:requestJson.at("tools"))
            {
                if(!toolJson.contains("function")) continue;
                const nlohmann::json &fn=toolJson.at("function");

                ToolDefinition tool;
                tool.name=fn.at("name").get<std::string>();
                if(fn.contains("description"))
                    tool.description=fn.at("description").get<std::string>();
                if(fn.contains("parameters"))
                    tool.parametersSchema=fn.at("parameters");
                tools.push_back(std::move(tool));
            }
            request.tools=std::move(tools);
        }

        if(requestJson.contains("tool_choice"))
        {
            if(requestJson.at("tool_choice").is_string())
                request.tool_choice=requestJson.at("tool_choice").get<std::string>();
            else if(requestJson.at("tool_choice").is_object())
                request.tool_choice=requestJson.at("tool_choice").dump();
            else if(!requestJson.at("tool_choice").is_null())
            {
                error={"tool_choice must be a string or object", "tool_choice", "invalid_request"};
                return false;
            }
        }

        // structured output: OpenAI's response_format, llama-server's json_schema and grammar
        if(requestJson.contains("response_format")&&!requestJson.at("response_format").is_null())
            request.response_format=requestJson.at("response_format");
        if(requestJson.contains("json_schema")&&!requestJson.at("json_schema").is_null())
            request.json_schema=requestJson.at("json_schema");
        if(requestJson.contains("grammar")&&!requestJson.at("grammar").is_null())
            request.grammar=requestJson.at("grammar").get<std::string>();

        return true;
    }
    catch(const nlohmann::json::exception &e)
    {
        error={std::string("JSON validation error: ")+e.what(), "", "invalid_request"};
        return false;
    }
}

bool validateChatOutputLimit(const nlohmann::json &requestJson, const CompletionRequest &request, RequestError &error)
{
    const std::optional<ModelInfo> model=ModelManager::instance().getModelInfo(request.model);
    if(validCompletionOutputLimit(request, model?model->provider:""))
        return true;
    const std::string field=requestJson.contains("max_tokens")?"max_tokens":"max_completion_tokens";
    error={request.max_tokens.value()<0?field+" must be nonnegative"
        :field+": 0 is supported only by local llama.cpp models", field, "invalid_request"};
    return false;
}

nlohmann::json cacheLookupResultJson(const CacheLookupResult &result)
{
    const char *status="indeterminate";
    switch(result.status)
    {
        case CacheLookupResult::Status::Estimated: status="estimated"; break;
        case CacheLookupResult::Status::NotLoaded: status="not_loaded"; break;
        case CacheLookupResult::Status::Unsupported: status="unsupported"; break;
        case CacheLookupResult::Status::Indeterminate: break;
    }
    const char *source="none";
    switch(result.source)
    {
        case CacheLookupResult::Source::Resident: source="resident"; break;
        case CacheLookupResult::Source::Host: source="host"; break;
        case CacheLookupResult::Source::None: break;
    }
    nlohmann::json body={
        {"model", result.model}, {"requested_variant", result.requestedVariant},
        {"status", status}, {"reason", result.reason}, {"source", source}
    };
    // Explicit null distinguishes unavailable estimates from an observed zero.
    body["resident_variant"]=result.residentVariant?nlohmann::json(*result.residentVariant):nlohmann::json(nullptr);
    body["incarnation"]=result.incarnation?nlohmann::json(*result.incarnation):nlohmann::json(nullptr);
    body["snapshot_version"]=result.snapshotVersion?nlohmann::json(*result.snapshotVersion):nlohmann::json(nullptr);
    body["host_revision"]=result.hostRevision?nlohmann::json(*result.hostRevision):nlohmann::json(nullptr);
    body["captured_at_ms"]=result.capturedAtMs?nlohmann::json(*result.capturedAtMs):nlohmann::json(nullptr);
    body["prompt_tokens"]=result.promptTokens?nlohmann::json(*result.promptTokens):nlohmann::json(nullptr);
    body["estimated_reusable_tokens"]=result.estimatedReusableTokens?nlohmann::json(*result.estimatedReusableTokens):nlohmann::json(nullptr);
    body["remaining_prompt_tokens"]=result.remainingPromptTokens?nlohmann::json(*result.remainingPromptTokens):nlohmann::json(nullptr);
    body["slot_id"]=result.slotId?nlohmann::json(*result.slotId):nlohmann::json(nullptr);
    return body;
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
