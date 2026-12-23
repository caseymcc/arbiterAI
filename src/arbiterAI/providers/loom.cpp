#include "arbiterAI/providers/loom.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/providers/loomController.h"

#include <chrono>
#include <stdexcept>

namespace arbiterAI
{

Loom::Loom():BaseProvider("loom")
{
}

namespace
{
nlohmann::json toolsJson(const std::vector<ToolDefinition> &tools)
{
    nlohmann::json array=nlohmann::json::array();
    for(const ToolDefinition &tool:tools)
    {
        nlohmann::json parameters=tool.parametersSchema;
        if(parameters.is_null())
        {
            parameters={{"type", "object"}, {"properties", nlohmann::json::object()}};
            nlohmann::json required=nlohmann::json::array();
            for(const ToolParameter &parameter:tool.parameters)
            {
                nlohmann::json property={{"type", parameter.type}};
                if(!parameter.description.empty()) property["description"]=parameter.description;
                if(!parameter.schema.is_null()) property.merge_patch(parameter.schema);
                parameters["properties"][parameter.name]=property;
                if(parameter.required) required.push_back(parameter.name);
            }
            if(!required.empty()) parameters["required"]=required;
        }
        array.push_back({{"type", "function"}, {"function", {{"name", tool.name},
            {"description", tool.description}, {"parameters", parameters}}}});
    }
    return array;
}

nlohmann::json textRequest(const CompletionRequest &request, bool streaming)
{
    nlohmann::json body={{"model", request.model}, {"messages", nlohmann::json::array()}, {"stream", streaming}};
    for(const Message &message:request.messages)
    {
        nlohmann::json wire=message;
        // The facade stores tool calls in its own compact representation.
        if(message.toolCalls)
        {
            wire["tool_calls"]=nlohmann::json::array();
            for(const ToolCall &call:*message.toolCalls)
                wire["tool_calls"].push_back({{"id", call.id}, {"type", "function"},
                    {"function", {{"name", call.name}, {"arguments",
                        call.arguments.is_string() ? call.arguments.get<std::string>() : call.arguments.dump()}}}});
        }
        if(!message.parts.empty())
        {
            wire["content"]=nlohmann::json::array();
            for(const ContentPart &part:message.parts)
                wire["content"].push_back({{"type", "text"}, {"text", part.text}});
        }
        body["messages"].push_back(std::move(wire));
    }
    if(request.temperature) body["temperature"]=*request.temperature;
    if(request.top_p) body["top_p"]=*request.top_p;
    if(request.top_k) body["top_k"]=*request.top_k;
    if(request.seed) body["seed"]=*request.seed;
    if(request.enable_thinking) body["enable_thinking"]=*request.enable_thinking;
    if(request.max_tokens) body["max_tokens"]=*request.max_tokens;
    if(request.tools) body["tools"]=toolsJson(*request.tools);
    if(request.tool_choice) body["tool_choice"]=*request.tool_choice;
    return body;
}

void finalResponse(const nlohmann::json &event, const ModelInfo &model, CompletionResponse &response)
{
    const nlohmann::json &choice=event.at("choices").at(0);
    const nlohmann::json &message=choice.at("message");
    CompletionResponse parsed{};
    parsed.model=model.model;
    parsed.provider="loom";
    if(!message.at("content").is_null()) parsed.text=message.at("content").get<std::string>();
    if(message.contains("reasoning_content") && !message.at("reasoning_content").is_null())
        parsed.reasoningContent=message.at("reasoning_content").get<std::string>();
    parsed.finishReason=choice.at("finish_reason").get<std::string>();
    if(parsed.finishReason.empty()) throw std::runtime_error("Loom final response has no finish reason");
    parsed.usage=event.at("usage").get<Usage>();
    if(parsed.usage.prompt_tokens < 0 || parsed.usage.completion_tokens < 0 ||
        static_cast<int64_t>(parsed.usage.prompt_tokens) + parsed.usage.completion_tokens != parsed.usage.total_tokens)
        throw std::runtime_error("Loom final response has invalid committed usage");
    if(message.contains("tool_calls"))
    {
        for(const nlohmann::json &wire:message.at("tool_calls"))
        {
            ToolCall call;
            call.id=wire.at("id").get<std::string>();
            call.name=wire.at("function").at("name").get<std::string>();
            call.arguments=wire.at("function").at("arguments");
            if(call.arguments.is_string()) call.arguments=nlohmann::json::parse(call.arguments.get<std::string>());
            parsed.toolCalls.push_back(std::move(call));
        }
    }
    response=std::move(parsed);
}
}

std::string Loom::lastErrorDetail() const
{
    std::lock_guard<std::mutex> lock(m_diagnosticMutex);
    return m_diagnostic;
}

ErrorCode Loom::result(ErrorCode code, std::string diagnostic)
{
    std::lock_guard<std::mutex> lock(m_diagnosticMutex);
    m_diagnostic=std::move(diagnostic);
    return code;
}

ErrorCode Loom::text(const CompletionRequest &request, const ModelInfo &model,
    CompletionResponse &response, const std::function<void(const std::string &)> &callback,
    const std::function<void()> &waitCallback, bool streaming)
{
    response={};
    // Unknown until a committed native result arrives, including on failure.
    response.usage.prompt_tokens=-1;
    response.usage.completion_tokens=-1;
    response.usage.total_tokens=-1;
    if(ComputeGate::instance().isClosed())
        return result(ErrorCode::ServerOverloaded, "Loom compute gate is closed");
    if(!validCompletionProviderControls(request, "loom") || !validCompletionOutputLimit(request, "loom"))
        return result(ErrorCode::InvalidRequest, "Unsupported Loom completion control or invalid sampling/output bound");
    if(model.provider != "loom" || model.mode != "chat" || !model.loomOptions || request.model != model.model)
        return result(ErrorCode::InvalidRequest, "Loom text requires a configured text service and matching model name");
    if(request.messages.empty() || (request.max_tokens && *request.max_tokens > model.loomOptions->bounds.contextTokens))
        return result(ErrorCode::InvalidRequest, "Loom messages are required and output must fit the configured context bound");
    for(const Message &message:request.messages)
    {
        if(message.role != "system" && message.role != "user" && message.role != "assistant" && message.role != "tool")
            return result(ErrorCode::InvalidRequest, "Unsupported Loom message role");
        for(const ContentPart &part:message.parts)
            if(part.type != "text")
                return result(ErrorCode::InvalidRequest, "This text path accepts text content parts only");
    }
    if(streaming && !callback)
        return result(ErrorCode::InvalidRequest, "Loom streaming requires an output callback");
    std::string input;
    try
    {
        input=textRequest(request, streaming).dump();
    }
    catch(const nlohmann::json::exception &error)
    {
        return result(ErrorCode::InvalidRequest, std::string("Invalid Loom text input: ") + error.what());
    }
    if(input.size() > static_cast<uint64_t>(model.loomOptions->bounds.hostMemoryMb) * 1024 * 1024)
        return result(ErrorCode::ServerOverloaded, "Loom serialized text input exceeds the retained-input allowance");
    detail::LoomController &controller=detail::LoomController::instance();
    const detail::LoomResult loaded=controller.load(model);
    if(loaded.code != ErrorCode::Success) return result(loaded.code, loaded.diagnostic);
    bool complete=false;
    std::atomic<bool> outputStarted{false};
    auto cancelled=std::make_shared<std::atomic<bool>>(false);
    std::future<detail::LoomResult> call=controller.submit(model.model, std::move(input),
        [&](const std::string &bytes)
        {
            const nlohmann::json event=nlohmann::json::parse(bytes);
            if(complete) throw std::runtime_error("Loom emitted output after its final response");
            if(event.contains("delta"))
            {
                if(!streaming) throw std::runtime_error("Loom emitted a delta for a complete-result call");
                outputStarted.store(true);
                const nlohmann::json &delta=event.at("delta");
                if(delta.contains("content")) callback(delta.at("content").get<std::string>());
                else if(!delta.contains("reasoning_content") || !delta.at("reasoning_content").is_string())
                    throw std::runtime_error("Invalid Loom semantic output span");
            }
            else
            {
                finalResponse(event, model, response);
                complete=true;
            }
        }, cancelled);
    bool waitFailed=false;
    while(call.wait_for(std::chrono::milliseconds(25)) != std::future_status::ready)
    {
        if(waitCallback && !waitFailed && !outputStarted.load())
        {
            try { waitCallback(); }
            catch(...) { waitFailed=true; cancelled->store(true); }
        }
    }
    const detail::LoomResult finished=call.get();
    if(waitFailed) return result(ErrorCode::GenerationError, "Loom wait callback failed; accepted work drained");
    if(finished.code != ErrorCode::Success) return result(finished.code, finished.diagnostic);
    if(!complete) return result(ErrorCode::GenerationError, "Loom retired without a committed final text response");
    return result(ErrorCode::Success);
}

ErrorCode Loom::completion(const CompletionRequest &request, const ModelInfo &model, CompletionResponse &response)
{
    return text(request, model, response, {}, {}, false);
}

ErrorCode Loom::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback)
{
    return streamingCompletion(request, std::move(callback), {});
}

ErrorCode Loom::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback, std::function<void()> waitCallback)
{
    if(ComputeGate::instance().isClosed())
        return result(ErrorCode::ServerOverloaded, "Loom compute gate is closed");
    const std::optional<ModelInfo> model=ModelManager::instance().getModelInfo(request.model);
    if(!model) return result(ErrorCode::ModelNotFound, "Loom model is not configured");
    CompletionResponse response;
    return text(request, *model, response, callback, waitCallback, true);
}

ErrorCode Loom::getEmbeddings(const EmbeddingRequest &, EmbeddingResponse &)
{
    if(ComputeGate::instance().isClosed())
        return ErrorCode::ServerOverloaded;
    return ErrorCode::NotImplemented;
}

ErrorCode Loom::transcribe(const AudioTranscriptionRequest &, const ModelInfo &, AudioTranscriptionResponse &)
{
    return ComputeGate::instance().isClosed() ? ErrorCode::ServerOverloaded : ErrorCode::NotImplemented;
}

ErrorCode Loom::synthesizeSpeech(const SpeechRequest &, const ModelInfo &, SpeechResponse &)
{
    return ComputeGate::instance().isClosed() ? ErrorCode::ServerOverloaded : ErrorCode::NotImplemented;
}

ErrorCode Loom::generateImage(const ImageGenerationRequest &, const ModelInfo &, ImageGenerationResponse &)
{
    return ComputeGate::instance().isClosed() ? ErrorCode::ServerOverloaded : ErrorCode::NotImplemented;
}

}
