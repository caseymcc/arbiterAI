#include "arbiterAI/providers/loom.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/providers/loomController.h"

#include <adapter.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <limits>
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
                if(part.type == "image")
                    wire["content"].push_back({{"type", "image_url"}, {"image_url",
                        {{"url", "data:" + part.mimeType + ";base64," + base64Encode(part.imageData)}}}});
                else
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

bool checkLoomImageParts(const CompletionRequest &request, const ModelInfo &model,
    std::string &error)
{
    error.clear();
    auto rejected=[&error](const std::string &reason)
    {
        error="Invalid prepared Loom image input: " + reason;
        return false;
    };
    size_t count=0;
    for(const Message &message:request.messages)
    {
        for(const ContentPart &part:message.parts)
        {
            if(part.type != "text" && part.type != "image")
            {
                error="Loom accepts text and image content parts only";
                return false;
            }
            if(part.type == "image")
            {
                ++count;
                if(message.role != "user")
                {
                    error="Loom images must appear in user messages";
                    return false;
                }
            }
        }
    }
    if(!count) return true;
    if(!model.supportsImageInput() || !model.loomOptions || model.mode != "chat")
    {
        error="Loom image input requires an image-capable chat configuration";
        return false;
    }
    // Resolve the same prepared selection as actual load, including all assets.
    std::string declaration;
    const detail::LoomResult selected=detail::loomDeclaration(model, declaration);
    if(selected.code != ErrorCode::Success)
    {
        error=selected.diagnostic;
        return false;
    }
    try
    {
        const LoomOptions &options=*model.loomOptions;
        std::ifstream file(std::filesystem::path(options.packagePath) / options.cardPath);
        const nlohmann::json card=nlohmann::json::parse(file);
        const nlohmann::json &image=card.at("services").at(options.service).at("components").at("image");
        if(image.at("version") != 1)
            return rejected("unsupported image component version");
        const nlohmann::json &limits=image.at("constraints");
        auto bound=[&limits](const char *name, uint32_t ceiling) -> uint32_t
        {
            const nlohmann::json &value=limits.at(name);
            if(!value.is_number_integer() || value.get<int64_t>() <= 0)
                return 0;
            return static_cast<uint32_t>(std::min<int64_t>(value.get<int64_t>(), ceiling));
        };
        const uint32_t maximumCount=bound("images_per_conversation", 4);
        const uint32_t maximumWidth=bound("maximum_width", 4096);
        const uint32_t maximumHeight=bound("maximum_height", 4096);
        const uint32_t maximumBytes=bound("maximum_compressed_bytes", kMaxImagePartBytes);
        if(!maximumCount || !maximumWidth || !maximumHeight || !maximumBytes)
            return rejected("image bounds must be positive integers");
        const double aspect=limits.at("maximum_aspect_ratio").get<double>();
        if(!std::isfinite(aspect) || aspect < 1)
            return rejected("invalid image aspect bound");
        if(count > maximumCount)
            return rejected("image count exceeds prepared conversation bound");
        uint64_t pixels=0;
        uint64_t retained=0;
        for(const Message &message:request.messages)
        {
            for(const ContentPart &part:message.parts)
            {
                if(part.type != "image") continue;
                if((part.mimeType != "image/png" && part.mimeType != "image/jpeg") ||
                    part.imageData.empty() || part.imageData.size() > maximumBytes)
                    return rejected("expected bounded PNG/JPEG bytes and matching MIME type");
                retained+=4 * ((part.imageData.size() + 2) / 3) + part.mimeType.size() + 14;
                if(retained > static_cast<uint64_t>(options.bounds.hostMemoryMb) * 1024 * 1024)
                    return rejected("image transport exceeds retained-input allowance");
                const std::string url="data:" + part.mimeType + ";base64," + base64Encode(part.imageData);
                char diagnostic[1024]={};
                uint32_t width=0, height=0;
                const int inspected=arbiter_loom_image_inspect(url.data(), url.size(),
                    maximumWidth, maximumHeight, maximumBytes, &width, &height,
                    diagnostic, sizeof(diagnostic));
                if(inspected != ARBITER_LOOM_OK)
                    return rejected(diagnostic);
                if(!width || !height || static_cast<double>(std::max(width, height)) /
                    std::min(width, height) > std::min(aspect, 200.0))
                    return rejected("image aspect ratio exceeds prepared bound");
                pixels+=static_cast<uint64_t>(width) * height;
                if(pixels > uint64_t{4} * 4096 * 4096)
                    return rejected("image pixels exceed request bound");
            }
        }
        return true;
    }
    catch(const std::exception &failure)
    {
        return rejected(failure.what());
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
    std::string imageError;
    if(!checkLoomImageParts(request, model, imageError))
        return result(ErrorCode::InvalidRequest, imageError);
    for(const Message &message:request.messages)
    {
        if(message.role != "system" && message.role != "user" && message.role != "assistant" && message.role != "tool")
            return result(ErrorCode::InvalidRequest, "Unsupported Loom message role");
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

ErrorCode Loom::getEmbeddings(const EmbeddingRequest &request, EmbeddingResponse &response)
{
    response={};
    response.usage.prompt_tokens=-1;
    response.usage.completion_tokens=-1;
    response.usage.total_tokens=-1;
    if(ComputeGate::instance().isClosed())
        return result(ErrorCode::ServerOverloaded, "Loom compute gate is closed");
    const std::optional<ModelInfo> model=ModelManager::instance().getModelInfo(request.model);
    if(!model) return result(ErrorCode::UnknownModel, "Loom embedding model is not configured");
    if(model->provider != "loom" || model->mode != "embedding" || !model->loomOptions)
        return result(ErrorCode::InvalidRequest, "Loom embeddings require an explicit embedding service");
    const int dimensions=request.dimensions.value_or(1024);
    if(dimensions < 1 || dimensions > 1024)
        return result(ErrorCode::InvalidRequest, "Loom embedding dimensions must be between 1 and 1024");
    const size_t count=std::holds_alternative<std::string>(request.input) ? 1 :
        std::get<std::vector<std::string>>(request.input).size();
    if(count < 1 || count > 16)
        return result(ErrorCode::InvalidRequest, "Loom embedding cohort requires 1-16 sequences in 128 aligned token slots");
    const LoomOptions &options=*model->loomOptions;
    std::string declaration;
    const detail::LoomResult selected=detail::loomDeclaration(*model, declaration);
    if(selected.code != ErrorCode::Success) return result(selected.code, selected.diagnostic);
    try
    {
        std::ifstream file(std::filesystem::path(options.packagePath) / options.cardPath);
        const nlohmann::json card=nlohmann::json::parse(file);
        const nlohmann::json &service=card.at("services").at(options.service);
        const nlohmann::json &constraints=service.at("constraints");
        const nlohmann::json &output=service.at("interface").at("output");
        if(card.at("model").at("id") != "Qwen/Qwen3-Embedding-0.6B" ||
            options.variant != "bfp16ebs8" || service.at("version") != 1 ||
            output.at("maximum_dimensions") != 1024 ||
            output.at("normalization") != "L2 normalization of the requested prefix" ||
            constraints.at("cohort").at("token_capacity") != 128 ||
            constraints.at("cohort").at("sequence_capacity") != 16 ||
            constraints.at("cohort").at("sequence_slot_alignment") != 8 ||
            constraints.at("cohort").at("maximum_sequence_tokens") != 128 ||
            constraints.at("dimensions").at("minimum") != 1 ||
            constraints.at("dimensions").at("maximum") != 1024)
            return result(ErrorCode::InvalidRequest, "Loom embedding card does not match the qualified Qwen NPU cohort/dimensions/normalization contract");
    }
    catch(const std::exception &error)
    {
        return result(ErrorCode::InvalidRequest, std::string("Invalid prepared Loom embedding contract: ") + error.what());
    }
    nlohmann::json body={{"model", request.model}, {"dimensions", dimensions}, {"encoding_format", "float"}};
    std::visit([&body](const auto &input) { body["input"]=input; }, request.input);
    std::string input;
    try { input=body.dump(); }
    catch(const nlohmann::json::exception &error)
    {
        return result(ErrorCode::InvalidRequest, std::string("Invalid Loom embedding text: ") + error.what());
    }
    if(input.size() > static_cast<uint64_t>(options.bounds.hostMemoryMb) * 1024 * 1024)
        return result(ErrorCode::ServerOverloaded, "Loom serialized embeddings exceed the retained-input allowance");
    detail::LoomController &controller=detail::LoomController::instance();
    const detail::LoomResult loaded=controller.load(*model);
    if(loaded.code != ErrorCode::Success) return result(loaded.code, loaded.diagnostic);
    bool complete=false;
    EmbeddingResponse parsed{};
    // Only publish after the finite call has retired successfully. A final JSON
    // callback can precede a terminal device failure or gate cancellation.
    const detail::LoomResult finished=controller.submit(request.model, std::move(input),
        [&](const std::string &bytes)
        {
            if(complete) throw std::runtime_error("Loom emitted multiple finite embedding responses");
            const nlohmann::json event=nlohmann::json::parse(bytes);
            if(event.at("model") != request.model || !event.at("data").is_array() || event.at("data").size() != count)
                throw std::runtime_error("Loom embedding model/row count mismatch");
            parsed.model=request.model;
            for(size_t index=0; index < count; ++index)
            {
                const nlohmann::json &row=event.at("data").at(index);
                if(!row.at("index").is_number_integer() || row.at("index") != index ||
                    !row.at("embedding").is_array() || row.at("embedding").size() != static_cast<size_t>(dimensions))
                    throw std::runtime_error("Loom embedding index/dimensions mismatch");
                Embedding embedding{static_cast<int>(index), {}};
                double norm=0;
                for(const nlohmann::json &value:row.at("embedding"))
                {
                    if(!value.is_number()) throw std::runtime_error("Loom embedding is not numeric");
                    const float element=value.get<float>();
                    if(!std::isfinite(element)) throw std::runtime_error("Loom embedding is nonfinite");
                    norm+=static_cast<double>(element) * element;
                    embedding.embedding.push_back(element);
                }
                if(std::abs(std::sqrt(norm) - 1.0) > 2e-6)
                    throw std::runtime_error("Loom embedding prefix is not L2 normalized");
                parsed.data.push_back(std::move(embedding));
            }
            const nlohmann::json &tokens=event.at("usage").at("prompt_tokens");
            if(!tokens.is_number_integer() || tokens < 0 || tokens > std::numeric_limits<int>::max() ||
                !event.at("usage").at("total_tokens").is_number_integer() ||
                event.at("usage").at("total_tokens") != tokens)
                throw std::runtime_error("Loom embedding committed usage is invalid");
            parsed.usage.prompt_tokens=tokens.get<int>();
            parsed.usage.completion_tokens=0;
            parsed.usage.total_tokens=parsed.usage.prompt_tokens;
            complete=true;
        }).get();
    if(finished.code != ErrorCode::Success) return result(finished.code, finished.diagnostic);
    if(!complete) return result(ErrorCode::GenerationError, "Loom retired without a committed embedding response");
    response=std::move(parsed);
    return result(ErrorCode::Success);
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
