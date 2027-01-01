#include "arbiterAI/providers/llama.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/slotEngine.h"
#include "arbiterAI/cacheReusePolicy.h"
#include "arbiterAI/chatFormat.h"
#include "arbiterAI/thinkTags.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/telemetryCollector.h"
#include "arbiterAI/storageManager.h"

#include <llama.h>
#include <mtmd.h>
#include <mtmd-helper.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <algorithm>
#include <mutex>
#include <thread>
#include <variant>
#include <sstream>

namespace arbiterAI
{

namespace
{

/// Byte length of the largest prefix of s that ends on a complete UTF-8
/// sequence (i.e. does not split a multi-byte character). A lead byte with too
/// few following continuation bytes is held back; stray/invalid bytes are passed
/// through as-is.
size_t utf8CompleteLen(const std::string &s)
{
    size_t i=0, complete=0;
    while(i<s.size())
    {
        unsigned char c=static_cast<unsigned char>(s[i]);
        size_t need;
        if(c<0x80)            need=1; // 0xxxxxxx
        else if((c>>5)==0x6)  need=2; // 110xxxxx
        else if((c>>4)==0xE)  need=3; // 1110xxxx
        else if((c>>3)==0x1E) need=4; // 11110xxx
        else { i+=1; complete=i; continue; } // invalid lead / stray continuation
        if(i+need>s.size()) break;    // truncated multi-byte at the tail — hold back
        i+=need;
        complete=i;
    }
    return complete;
}

/// The text of \p token; \p special renders control tokens as their text.
std::string tokenPiece(const llama_vocab *vocab, llama_token token, bool special)
{
    char piece[128];
    int len=llama_token_to_piece(vocab, token, piece, sizeof(piece), 0, special);
    return len>0?std::string(piece, len):std::string();
}

/// Takes the generated pieces of one reply.  With the request's ChatSession
/// they are parsed into reasoning, content and tool call deltas, and a stop
/// string (the request's or the template's) ends the reply; without one (an
/// api_format override) they go out as raw content, whole UTF-8 characters at
/// a time (split on <think> tags with api_format think_tags), and the
/// request's stop strings are matched on the raw text.
class ReplyWriter
{
public:
    ReplyWriter(ChatSession *session, const CompletionRequest &request, const ModelInfo &modelInfo,
        std::string &result, const std::function<void(const ChatDelta &)> &callback):
        m_session(session), m_request(request), m_thinkTags(!session&&modelInfo.apiFormat=="think_tags"),
        m_result(result), m_callback(callback)
    {
    }

    /// Writes the piece of \p token; true when a stop string ended the reply.
    bool write(const std::string &piece, llama_token token)
    {
        m_result+=piece;
        if(m_session)
        {
            emit(m_session->feed(piece, token));
            return m_session->stopped();
        }

        m_pending+=piece;
        size_t complete=utf8CompleteLen(m_pending);
        if(complete>0)
        {
            emitRaw(m_pending.substr(0, complete));
            m_pending.erase(0, complete);
        }

        if(!m_request.stop.has_value())
            return false;
        for(const std::string &stopWord:*m_request.stop)
        {
            if(m_result.size()>=stopWord.size()&&
                m_result.compare(m_result.size()-stopWord.size(), stopWord.size(), stopWord)==0)
            {
                m_result.resize(m_result.size()-stopWord.size());
                return true;
            }
        }
        return false;
    }

    /// The end of the reply: parses it as complete, or sends what is held back.
    void finish()
    {
        if(m_session)
        {
            emit(m_session->finish());
            return;
        }
        if(!m_pending.empty())
            emitRaw(m_pending);
        m_pending.clear();
        if(m_thinkTags)
        {
            ChatDelta tail;
            m_thinkParser.flush(tail.content, tail.reasoningContent);
            if(!tail.empty())
                emit({tail});
        }
    }

private:
    void emitRaw(const std::string &text)
    {
        if(!m_thinkTags)
        {
            emit({ChatDelta{text}});
            return;
        }
        ChatDelta delta;
        m_thinkParser.feed(text, delta.content, delta.reasoningContent);
        if(!delta.empty())
            emit({delta});
    }

    void emit(const std::vector<ChatDelta> &deltas)
    {
        if(!m_callback)
            return;
        for(const ChatDelta &delta:deltas)
            m_callback(delta);
    }

    ChatSession *m_session;
    const CompletionRequest &m_request;
    bool m_thinkTags;
    ThinkTagStreamParser m_thinkParser;
    std::string &m_result;
    const std::function<void(const ChatDelta &)> &m_callback;
    std::string m_pending;
};

/// The request's tool_choice as ChatInputs takes it: "auto", "none",
/// "required" or a tool's name.  The server keeps an object tool_choice
/// ({"type": "function", "function": {"name": ...}}) as its JSON text.
/// false with \p error when that name is not a string.
bool toolChoiceOf(const CompletionRequest &request, std::string &toolChoice, std::string &error)
{
    toolChoice="auto";
    if(!request.tool_choice.has_value())
        return true;
    toolChoice=request.tool_choice.value();
    nlohmann::json parsed=nlohmann::json::parse(toolChoice, nullptr, false);
    if(parsed.is_object()&&parsed.contains("function")&&parsed["function"].is_object())
    {
        const nlohmann::json &function=parsed["function"];
        if(function.contains("name")&&!function["name"].is_string())
        {
            error="tool_choice function name must be a string";
            return false;
        }
        toolChoice=function.value("name", std::string());
    }
    return true;
}

/// The JSON schema the reply must follow, as JSON text (empty: none), from
/// response_format or llama-server's json_schema, as llama-server reads them:
/// json_object is any object unless it carries a schema; json_schema takes
/// json_schema.schema (or schema).  false with \p error for an unknown type.
bool jsonSchemaOf(const CompletionRequest &request, std::string &schema, std::string &error)
{
    nlohmann::json found;
    if(request.json_schema.has_value())
        found=request.json_schema.value();

    if(request.response_format.has_value())
    {
        const nlohmann::json &format=request.response_format.value();
        if(format.is_object()&&format.contains("type")&&!format["type"].is_string())
        {
            error="response_format type must be a string";
            return false;
        }
        std::string type=format.is_object()?format.value("type", std::string()):std::string();
        if(type=="json_object")
        {
            if(format.contains("schema")||found.is_null())
                found=format.value("schema", nlohmann::json::object());
        }
        else if(type=="json_schema")
        {
            if(format.contains("json_schema")&&format["json_schema"].is_object())
                found=format["json_schema"].value("schema", nlohmann::json::object());
            else
                found=format.value("schema", nlohmann::json::object());
        }
        else if(!type.empty()&&type!="text")
        {
            error="response_format type must be \"text\", \"json_object\" or \"json_schema\", not \""+type+"\"";
            return false;
        }
    }

    schema=found.is_null()?std::string():found.dump();
    return true;
}

/// The text streaming API's callback as a delta callback: it gets the content.
std::function<void(const ChatDelta &)> contentOf(const std::function<void(const std::string &)> &callback)
{
    if(!callback)
        return nullptr;
    return [callback](const ChatDelta &delta)
    {
        if(!delta.content.empty())
            callback(delta.content);
    };
}

} // namespace

ChatParseResult Llama::rawReply(const std::string &result, const ModelInfo &modelInfo)
{
    ChatParseResult reply;
    if(modelInfo.apiFormat=="think_tags")
    {
        ThinkTagParseResult split=parseThinkTags(result);
        reply.content=split.content;
        reply.reasoningContent=split.reasoningContent;
    }
    else
        reply.content=result;
    return reply;
}

Llama::Llama():
    BaseProvider("llama")
{
}

Llama::~Llama()
{
}

std::string Llama::lastErrorDetail() const
{
    std::lock_guard<std::mutex> lock(m_errorMutex);
    return m_lastErrorDetail;
}

void Llama::setLastErrorDetail(std::string detail)
{
    std::lock_guard<std::mutex> lock(m_errorMutex);
    m_lastErrorDetail=std::move(detail);
}

bool Llama::validateImageParts(const std::vector<Message> &messages)
{
    std::string detail;
    bool valid=checkImageParts(messages, detail);
    setLastErrorDetail(std::move(detail));
    return valid;
}

bool Llama::validateMessageCheckpoints(const std::vector<Message> &messages)
{
    std::string detail;
    if(checkMessageCheckpoints(messages, detail))
        return true;
    setLastErrorDetail(std::move(detail));
    return false;
}

ErrorCode Llama::completion(const CompletionRequest &request,
    const ModelInfo &model,
    CompletionResponse &response)
{
    if(!validateThinkingMode(request, model))
        return ErrorCode::InvalidRequest;
    if(!validCompletionOutputLimit(request, "llama"))
        return ErrorCode::InvalidRequest;
    if(!validateMessageCheckpoints(request.messages))
        return ErrorCode::InvalidRequest;
    if(!validateImageParts(request.messages))
        return ErrorCode::InvalidRequest;

    ModelRuntime &runtime=ModelRuntime::instance();

    ModelRuntime::ModelLease lease;
    ErrorCode loadResult=runtime.loadAndAcquireModel(request.model, lease);
    if(loadResult!=ErrorCode::Success)
    {
        return loadResult;
    }

    SlotEngine *engine=lease.engine();
    if(!engine)
    {
        spdlog::error("Llama model handles not available for: {}", request.model);
        return ErrorCode::ModelNotLoaded;
    }

    spdlog::info("[llama] starting inference for model '{}'", request.model);

    std::string resultText;
    ChatParseResult reply;
    int promptTokens=0;
    int completionTokens=0;
    double promptTimeMs=0.0;
    double generationTimeMs=0.0;

    // the cached provider serves concurrent requests: each runs on an
    // instance of its own, whose error detail and finish reason are its own
    Llama call;
    // a slot that does not come free in 5 minutes returns overloaded, so the
    // HTTP thread is not blocked indefinitely
    ErrorCode code=call.runInference(*engine, lease.resources(), request, model,
        resultText, reply, promptTokens, completionTokens, promptTimeMs, generationTimeMs, nullptr,
        nullptr, std::chrono::minutes(5));
    double totalTimeMs=promptTimeMs+generationTimeMs;

    StorageManager::instance().recordUsage(request.model, lease.resources().variant);

    if(code!=ErrorCode::Success)
    {
        setLastErrorDetail(call.lastErrorDetail());
        spdlog::error("[llama] inference failed for model '{}' after {:.1f}ms (error={})",
            request.model, totalTimeMs, static_cast<int>(code));
        return code;
    }

    spdlog::info("[llama] inference complete: prompt={} tokens ({:.1f}ms), gen={} tokens ({:.1f}ms), total={:.1f}ms",
        promptTokens, promptTimeMs, completionTokens, generationTimeMs, totalTimeMs);

    response.text=reply.content;
    response.reasoningContent=reply.reasoningContent;
    response.toolCalls=reply.toolCalls;
    response.provider="llama";
    response.model=request.model;
    response.usage.prompt_tokens=promptTokens;
    response.usage.completion_tokens=completionTokens;
    response.usage.total_tokens=promptTokens+completionTokens;
    response.usage.draft_tokens=call.m_lastDraftTokens;
    response.usage.draft_accepted_tokens=call.m_lastDraftAcceptedTokens;
    response.finishReason=reply.toolCalls.empty()?call.m_lastFinishReason:"tool_calls";

    // Record telemetry
    InferenceStats stats;
    stats.model=request.model;
    stats.variant=lease.resources().variant;
    stats.promptTokens=promptTokens;
    stats.cachedPromptTokens=call.m_lastCachedPromptTokens;
    stats.completionTokens=completionTokens;
    stats.totalTimeMs=totalTimeMs;
    stats.promptTimeMs=promptTimeMs;
    stats.generationTimeMs=generationTimeMs;
    stats.draftTokens=call.m_lastDraftTokens;
    stats.draftAcceptedTokens=call.m_lastDraftAcceptedTokens;
    stats.tokensPerSecond=totalTimeMs>0.0?(completionTokens/(totalTimeMs/1000.0)):0.0;
    stats.promptTokensPerSecond=InferenceStats::promptRate(promptTokens, call.m_lastCachedPromptTokens, promptTimeMs);
    stats.generationTokensPerSecond=generationTimeMs>0.0?(completionTokens/(generationTimeMs/1000.0)):0.0;
    stats.timestamp=std::chrono::system_clock::now();
    TelemetryCollector::instance().recordInference(stats);

    return code;
}

ErrorCode Llama::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback)
{
    const std::optional<ModelInfo> configured=ModelManager::instance().getModelInfo(request.model);
    if(configured&&!validateThinkingMode(request, *configured))
        return ErrorCode::InvalidRequest;
    if(!validCompletionOutputLimit(request, "llama"))
        return ErrorCode::InvalidRequest;
    if(!validateMessageCheckpoints(request.messages))
        return ErrorCode::InvalidRequest;
    if(!validateImageParts(request.messages))
        return ErrorCode::InvalidRequest;

    ModelRuntime &runtime=ModelRuntime::instance();

    ModelRuntime::ModelLease lease;
    ErrorCode loadResult=runtime.loadAndAcquireModel(request.model, lease);
    if(loadResult!=ErrorCode::Success)
    {
        return loadResult;
    }

    SlotEngine *engine=lease.engine();
    if(!engine)
    {
        spdlog::error("Llama model handles not available for: {}", request.model);
        return ErrorCode::ModelNotLoaded;
    }

    std::optional<ModelInfo> modelInfo=runtime.getLoadedModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::ModelNotFound;
    }

    spdlog::info("[llama] starting streaming inference for model '{}'", request.model);

    std::string resultText;
    ChatParseResult reply;
    int promptTokens=0;
    int completionTokens=0;
    double promptTimeMs=0.0;
    double generationTimeMs=0.0;

    Llama call;
    ErrorCode code=call.runInference(*engine, lease.resources(), request, *modelInfo,
        resultText, reply, promptTokens, completionTokens, promptTimeMs, generationTimeMs, contentOf(callback),
        nullptr, std::chrono::minutes(5));
    double totalTimeMs=promptTimeMs+generationTimeMs;

    StorageManager::instance().recordUsage(request.model, lease.resources().variant);

    if(code!=ErrorCode::Success)
    {
        setLastErrorDetail(call.lastErrorDetail());
        spdlog::error("[llama] streaming inference failed for model '{}' after {:.1f}ms (error={})",
            request.model, totalTimeMs, static_cast<int>(code));
        return code;
    }

    spdlog::info("[llama] streaming inference complete: prompt={} tokens ({:.1f}ms), gen={} tokens ({:.1f}ms), total={:.1f}ms",
        promptTokens, promptTimeMs, completionTokens, generationTimeMs, totalTimeMs);

    {
        InferenceStats stats;
        stats.model=request.model;
        stats.variant=lease.resources().variant;
        stats.promptTokens=promptTokens;
        stats.cachedPromptTokens=call.m_lastCachedPromptTokens;
        stats.completionTokens=completionTokens;
        stats.totalTimeMs=totalTimeMs;
        stats.promptTimeMs=promptTimeMs;
        stats.generationTimeMs=generationTimeMs;
        stats.draftTokens=call.m_lastDraftTokens;
        stats.draftAcceptedTokens=call.m_lastDraftAcceptedTokens;
        stats.tokensPerSecond=totalTimeMs>0.0?(completionTokens/(totalTimeMs/1000.0)):0.0;
        stats.promptTokensPerSecond=InferenceStats::promptRate(promptTokens, call.m_lastCachedPromptTokens, promptTimeMs);
        stats.generationTokensPerSecond=generationTimeMs>0.0?(completionTokens/(generationTimeMs/1000.0)):0.0;
        stats.timestamp=std::chrono::system_clock::now();
        TelemetryCollector::instance().recordInference(stats);
    }

    return code;
}

ErrorCode Llama::getEmbeddings(const EmbeddingRequest &request,
    EmbeddingResponse &response)
{
    ModelRuntime &runtime=ModelRuntime::instance();

    ModelRuntime::ModelLease lease;
    ErrorCode loadResult=runtime.loadAndAcquireModel(request.model, lease);
    if(loadResult!=ErrorCode::Success)
    {
        return loadResult;
    }

    SlotEngine *engine=lease.engine();
    if(!engine)
    {
        return ErrorCode::ModelNotLoaded;
    }

    // Combine input text
    std::string inputText;
    std::visit([&inputText](auto &&arg)
        {
            using T=std::decay_t<decltype(arg)>;
            if constexpr(std::is_same_v<T, std::string>)
            {
                inputText=arg;
            }
            else
            {
                for(const std::string &s:arg)
                {
                    inputText+=s;
                }
            }
        }, request.input);

    const llama_vocab *vocab=llama_model_get_vocab(lease.resources().llamaModel);

    // Tokenize
    std::vector<llama_token> tokens(inputText.size()+16);
    int nTokens=llama_tokenize(vocab, inputText.c_str(), inputText.length(),
        tokens.data(), tokens.size(), true, false);
    if(nTokens<0)
    {
        spdlog::error("Failed to tokenize embedding input");
        return ErrorCode::GenerationError;
    }
    tokens.resize(nTokens);

    Embedding emb;
    std::string errorDetail;
    ErrorCode code=engine->embed(tokens, emb.embedding, errorDetail,
        [&]() { runtime.executionStarted(request.model); },
        [&]() { runtime.executionFinished(request.model); });
    StorageManager::instance().recordUsage(request.model, lease.resources().variant);
    if(code!=ErrorCode::Success)
    {
        spdlog::error("[llama] {}", errorDetail);
        return code;
    }

    response.model=request.model;
    response.usage.prompt_tokens=nTokens;
    response.usage.total_tokens=nTokens;
    response.data.push_back(emb);
    return ErrorCode::Success;
}

DownloadStatus Llama::getDownloadStatus(const std::string &modelName, std::string &error)
{
    std::optional<LoadedModel> state=ModelRuntime::instance().getModelState(modelName);
    if(!state)
    {
        return DownloadStatus::NotStarted;
    }

    if(state->state==ModelState::Downloading)
    {
        return DownloadStatus::InProgress;
    }
    if(state->state==ModelState::Loaded||state->state==ModelState::Ready)
    {
        return DownloadStatus::Completed;
    }
    return DownloadStatus::NotStarted;
}

ErrorCode Llama::getAvailableModels(std::vector<std::string> &models)
{
    std::vector<ModelInfo> allModels=ModelManager::instance().getModelsByRanking();
    for(const ModelInfo &info:allModels)
    {
        if(info.provider=="llama")
        {
            models.push_back(info.model);
        }
    }
    return ErrorCode::Success;
}

std::string Llama::formatHarmonyPrompt(const CompletionRequest &request,
    const ModelInfo &modelInfo) const
{
    std::string prompt;
    bool hasTools=request.tools.has_value()&&!request.tools->empty();

    // Build system message
    std::string systemContent="You are ChatGPT, a large language model trained by OpenAI.\n"
        "Knowledge cutoff: 2024-06\n"
        "Current date: 2025-06-28\n"
        "\n"
        "Reasoning: high\n"
        "\n"
        "# Valid channels: analysis, commentary, final. Channel must be included for every message.";

    if(hasTools)
    {
        systemContent+="\nCalls to these tools must go to the commentary channel: 'functions'.";
    }

    prompt+="<|start|>system<|message|>"+systemContent+"<|end|>";

    // Build developer message from the first system-role message (if any)
    // and tool definitions
    std::string developerContent;
    bool hasInstructions=false;

    for(const Message &msg:request.messages)
    {
        if(msg.role=="system")
        {
            if(!developerContent.empty())
                developerContent+="\n\n";
            developerContent+="# Instructions\n\n"+msg.content;
            hasInstructions=true;
        }
    }

    if(hasTools)
    {
        if(!developerContent.empty())
            developerContent+="\n\n";
        else
            developerContent+="# Instructions\n\nYou are a helpful assistant.\n\n";

        developerContent+="# Tools\n\n## functions\n\nnamespace functions {\n";

        for(const ToolDefinition &tool:*request.tools)
        {
            if(!tool.description.empty())
                developerContent+="\n// "+tool.description+"\n";
            else
                developerContent+="\n";

            if(tool.parametersSchema.is_object()&&tool.parametersSchema.contains("properties")
                &&!tool.parametersSchema["properties"].empty())
            {
                developerContent+="type "+tool.name+" = (_: {\n";

                const nlohmann::json &props=tool.parametersSchema["properties"];
                std::vector<std::string> required;
                if(tool.parametersSchema.contains("required")&&tool.parametersSchema["required"].is_array())
                {
                    for(const nlohmann::json &r:tool.parametersSchema["required"])
                    {
                        if(r.is_string())
                            required.push_back(r.get<std::string>());
                    }
                }

                for(auto it=props.begin(); it!=props.end(); ++it)
                {
                    std::string paramName=it.key();
                    const nlohmann::json &paramDef=it.value();

                    // Add description as comment
                    if(paramDef.contains("description"))
                        developerContent+="// "+paramDef["description"].get<std::string>()+"\n";

                    bool isRequired=std::find(required.begin(), required.end(), paramName)!=required.end();

                    // Determine type string
                    std::string typeStr="any";
                    if(paramDef.contains("type"))
                    {
                        std::string jsonType=paramDef["type"].get<std::string>();
                        if(jsonType=="string")
                        {
                            if(paramDef.contains("enum"))
                            {
                                typeStr="";
                                for(size_t i=0; i<paramDef["enum"].size(); i++)
                                {
                                    if(i>0) typeStr+=" | ";
                                    typeStr+="\""+paramDef["enum"][i].get<std::string>()+"\"";
                                }
                            }
                            else
                            {
                                typeStr="string";
                            }
                        }
                        else if(jsonType=="integer"||jsonType=="number")
                            typeStr="number";
                        else if(jsonType=="boolean")
                            typeStr="boolean";
                        else if(jsonType=="array")
                        {
                            if(paramDef.contains("items")&&paramDef["items"].contains("type"))
                            {
                                std::string itemType=paramDef["items"]["type"].get<std::string>();
                                if(itemType=="string") typeStr="string[]";
                                else if(itemType=="number"||itemType=="integer") typeStr="number[]";
                                else typeStr="any[]";
                            }
                            else
                            {
                                typeStr="any[]";
                            }
                        }
                    }

                    developerContent+=paramName+(isRequired?": ":"?: ")+typeStr+",";

                    // Add default as inline comment
                    if(paramDef.contains("default"))
                    {
                        developerContent+=" // default: "+paramDef["default"].dump();
                    }
                    developerContent+="\n";
                }

                developerContent+="}) => any;\n";
            }
            else
            {
                developerContent+="type "+tool.name+" = () => any;\n";
            }
        }

        developerContent+="\n} // namespace functions";
    }

    if(!developerContent.empty())
    {
        prompt+="<|start|>developer<|message|>"+developerContent+"<|end|>";
    }

    // Format conversation messages (skip system messages, already handled above)
    for(const Message &msg:request.messages)
    {
        if(msg.role=="system")
            continue;

        if(msg.role=="user")
        {
            prompt+="<|start|>user<|message|>"+msg.content+"<|end|>";
        }
        else if(msg.role=="assistant")
        {
            if(msg.toolCalls.has_value()&&!msg.toolCalls->empty())
            {
                // Assistant message with tool calls — recreate harmony format
                // First the content/reasoning if any
                if(!msg.content.empty())
                {
                    prompt+="<|start|>assistant<|channel|>final<|message|>"+msg.content+"<|end|>";
                }

                // Then each tool call
                for(const ToolCall &tc:*msg.toolCalls)
                {
                    std::string argsStr;
                    if(tc.arguments.is_string())
                        argsStr=tc.arguments.get<std::string>();
                    else
                        argsStr=tc.arguments.dump();

                    prompt+="<|start|>assistant<|channel|>commentary to=functions."+tc.name
                        +" <|constrain|>json<|message|>"+argsStr+"<|call|>";
                }
            }
            else
            {
                // Regular assistant message — use final channel
                prompt+="<|start|>assistant<|channel|>final<|message|>"+msg.content+"<|end|>";
            }
        }
        else if(msg.role=="tool")
        {
            // Tool result message
            std::string toolName=msg.name.value_or("unknown");
            prompt+="<|start|>functions."+toolName+" to=assistant<|channel|>commentary<|message|>"
                +msg.content+"<|end|>";
        }
    }

    // Prompt the assistant to start generating
    prompt+="<|start|>assistant";

    return prompt;
}

int kvPrefixReuseLength(const std::vector<int32_t> &cachedTokens,
    const std::vector<int32_t> &promptTokens)
{
    return detail::textPrefixReuse(cachedTokens, promptTokens);
}

ErrorCode Llama::runInference(SlotEngine &engine, const LoadedModel &resources,
    const CompletionRequest &request, const ModelInfo &modelInfo,
    std::string &result, ChatParseResult &reply, int &promptTokens, int &completionTokens,
    double &promptTimeMs, double &generationTimeMs,
    std::function<void(const ChatDelta &)> deltaCallback,
    const std::function<void()> &waitCallback, std::chrono::milliseconds startTimeout)
{
    const std::optional<int> reasoningBudget=completionReasoningBudget(request,
        resources.activeOptions.reasoningBudget);

    std::string prompt;
    std::vector<llama_token> tokensList;
    MultimodalPrompt multimodal;
    std::shared_ptr<ChatSession> chatSession;
    PromptCheckpointPlan checkpoints;
    ErrorCode tokenizeResult=hasImageContent(request.messages)
        ?tokenizeMultimodalPrompt(resources.llamaModel, resources.mtmdCtx, resources.chatFormat, request, modelInfo,
            reasoningBudget, multimodal, prompt, &chatSession)
        :tokenizePrompt(resources.llamaModel, resources.chatFormat, request, modelInfo, reasoningBudget, tokensList, prompt, &chatSession, &checkpoints);
    if(tokenizeResult!=ErrorCode::Success)
    {
        return tokenizeResult;
    }

    ErrorCode code=runInferenceWithTokens(engine, resources, request, modelInfo,
        multimodal.valid()?multimodal.textTokens():tokensList, reasoningBudget, chatSession.get(),
        result, promptTokens, completionTokens, promptTimeMs, generationTimeMs, deltaCallback,
        nullptr, multimodal.valid()?&multimodal:nullptr, waitCallback, startTimeout, &checkpoints);
    if(code!=ErrorCode::Success)
    {
        return code;
    }

    reply=request.max_tokens==0?ChatParseResult{}:(chatSession?chatSession->result():rawReply(result, modelInfo));
    return ErrorCode::Success;
}

std::string stripTokenStrings(const std::string &text,
    const std::vector<std::string> &tokenStrings)
{
    std::string result=text;

    for(const std::string &token:tokenStrings)
    {
        if(token.empty())
            continue;

        size_t pos=0;
        while((pos=result.find(token, pos))!=std::string::npos)
            result.erase(pos, token.size());
    }
    return result;
}

namespace
{

/// Text of every control token in a vocab.
std::vector<std::string> controlTokenStrings(const llama_vocab *vocab)
{
    std::vector<std::string> strings;
    int32_t count=llama_vocab_n_tokens(vocab);
    for(int32_t token=0; token<count; ++token)
    {
        if((llama_vocab_get_attr(vocab, token)&LLAMA_TOKEN_ATTR_CONTROL)==0)
            continue;

        const char *text=llama_vocab_get_text(vocab, token);
        if(text&&*text)
            strings.push_back(text);
    }
    return strings;
}

/// Removes the model's control-token strings from the messages' text.
void stripControlTokens(llama_model *model, std::vector<Message> &messages)
{
    if(!model)
        return;

    std::vector<std::string> markers=controlTokenStrings(llama_model_get_vocab(model));
    for(Message &message:messages)
    {
        message.content=stripTokenStrings(message.content, markers);
        for(ContentPart &part:message.parts)
        {
            if(part.type=="text")
                part.text=stripTokenStrings(part.text, markers);
        }
    }
}

} // namespace

bool Llama::validateThinkingMode(const CompletionRequest &request, const ModelInfo &modelInfo)
{
    std::string error;
    if(validCompletionThinking(request, modelInfo.provider, modelInfo.apiFormat, &error))
        return true;
    setLastErrorDetail(error);
    return false;
}

ErrorCode Llama::validateThinkingRequest(const CompletionRequest &request, const ModelInfo &modelInfo)
{
    if(!validateThinkingMode(request, modelInfo))
        return ErrorCode::InvalidRequest;
    if(!request.enable_thinking.has_value())
        return ErrorCode::Success;
    ModelRuntime &runtime=ModelRuntime::instance();
    ModelRuntime::ModelLease lease;
    const ErrorCode loaded=runtime.loadAndAcquireModel(request.model, lease);
    if(loaded!=ErrorCode::Success)
        return loaded;
    std::string prompt;
    // Probe capability independently of the generation budget. The actual
    // completion snapshots that budget once for its prompt and sampler.
    return renderPrompt(lease.resources().llamaModel, lease.resources().chatFormat,
        request, modelInfo, std::nullopt, prompt, nullptr);
}

ErrorCode Llama::renderPrompt(llama_model *model, const std::shared_ptr<ChatFormat> &format,
    const CompletionRequest &originalRequest, const ModelInfo &modelInfo,
    std::optional<int> reasoningBudget, std::string &formattedPrompt, std::shared_ptr<ChatSession> *session,
    PromptCheckpointPlan *checkpoints)
{
    if(checkpoints)
        *checkpoints={};
    if(!validateMessageCheckpoints(originalRequest.messages))
        return ErrorCode::InvalidRequest;
    if(!validateThinkingMode(originalRequest, modelInfo))
        return ErrorCode::InvalidRequest;
    // the prompt is tokenized with special-token parsing: message text must
    // not carry the model's control tokens
    CompletionRequest request=originalRequest;
    stripControlTokens(model, request.messages);

    bool harmonyMode=(modelInfo.apiFormat=="harmony");

    if(harmonyMode)
    {
        formattedPrompt=formatHarmonyPrompt(request, modelInfo);
        if(checkpoints)
        {
            size_t systemEnd=0;
            while(systemEnd<request.messages.size()&&request.messages[systemEnd].role=="system")
                ++systemEnd;
            for(size_t i=0; i+1<request.messages.size(); ++i)
                if(request.messages[i].cacheCheckpoint||(systemEnd>0&&i==systemEnd-1))
                    checkpoints->skipped.push_back("messages["+std::to_string(i)
                        +"]: checkpoint skipped: Harmony override has no audited message mapping");
        }
    }
    else
    {
        if(!format)
        {
            setLastErrorDetail("the model has no chat template loaded");
            return ErrorCode::ModelNotLoaded;
        }

        ChatInputs inputs;
        inputs.messages=request.messages;
        inputs.tools=request.tools.value_or(std::vector<ToolDefinition>());
        inputs.grammar=request.grammar.value_or("");
        std::string fieldError;
        if(!toolChoiceOf(request, inputs.toolChoice, fieldError)||!jsonSchemaOf(request, inputs.jsonSchema, fieldError))
        {
            setLastErrorDetail(fieldError);
            return ErrorCode::InvalidRequest;
        }
        inputs.stop=request.stop.value_or(std::vector<std::string>());
        // the template's own way to turn thinking off; the budget sampler
        // still closes a block the template or the model opens anyway
        inputs.enableThinking=reasoningBudget.value_or(-1)!=0;

        std::string error;
        if(request.enable_thinking.has_value()&&!format->supportsThinkingControl(inputs, error))
        {
            setLastErrorDetail(error);
            return ErrorCode::InvalidRequest;
        }
        std::shared_ptr<ChatSession> started=format->start(inputs, error);
        if(started&&!inputs.enableThinking&&started->generationPromptOpensReasoning())
        {
            // the template opens the block itself (#917): turning thinking off
            // would nest an empty block in it, so it stays open for the budget
            // sampler to close at the first token
            inputs.enableThinking=true;
            started=format->start(inputs, error);
        }
        if(!started)
        {
            setLastErrorDetail(error);
            return ErrorCode::InvalidRequest;
        }
        formattedPrompt=started->prompt();
        if(checkpoints)
            *checkpoints=started->checkpoints();
        spdlog::debug("[llama] prompt rendered by the chat template (parser: {})", started->formatName());
        // api_format think_tags: the template renders the prompt, but its
        // parser and grammar are not used; the reply is split on <think> tags
        if(session&&modelInfo.apiFormat.empty())
            *session=std::move(started);
    }
    return ErrorCode::Success;
}

ErrorCode Llama::tokenizePrompt(llama_model *model,
    const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
    std::vector<int32_t> &tokens, std::string &formattedPrompt,
    std::shared_ptr<ChatSession> *session, PromptCheckpointPlan *checkpoints)
{
    ModelRuntime::ModelLease lease;
    ErrorCode acquired=ModelRuntime::instance().acquireModel(request.model, lease);
    if(acquired!=ErrorCode::Success)
        return acquired;
    if(lease.resources().llamaModel!=model)
        return ErrorCode::ModelNotLoaded;
    return tokenizePrompt(model, lease.resources().chatFormat,
        request, modelInfo, reasoningBudget, tokens, formattedPrompt, session, checkpoints);
}

ErrorCode Llama::tokenizePrompt(llama_model *model, const std::shared_ptr<ChatFormat> &format,
    const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
    std::vector<int32_t> &tokens, std::string &formattedPrompt, std::shared_ptr<ChatSession> *session,
    PromptCheckpointPlan *checkpoints)
{
    const llama_vocab *vocab=llama_model_get_vocab(model);

    ErrorCode rendered=renderPrompt(model, format, request, modelInfo, reasoningBudget, formattedPrompt, session, checkpoints);
    if(rendered!=ErrorCode::Success)
    {
        return rendered;
    }

    // the template's turn markers (<|im_start|>, ...) are control tokens
    tokens.resize(formattedPrompt.size()+256);
    int nTokens=llama_tokenize(vocab, formattedPrompt.c_str(), formattedPrompt.length(),
        tokens.data(), tokens.size(), true, true);
    if(nTokens<0)
    {
        tokens.resize(-nTokens);
        nTokens=llama_tokenize(vocab, formattedPrompt.c_str(), formattedPrompt.length(),
            tokens.data(), tokens.size(), true, true);
        if(nTokens<0)
        {
            spdlog::error("Failed to tokenize prompt");
            setLastErrorDetail("failed to tokenize the formatted prompt");
            return ErrorCode::GenerationError;
        }
    }
    tokens.resize(nTokens);
    if(checkpoints)
    {
        auto boundaryStart=std::chrono::steady_clock::now();
        if(!checkpoints->endpoints.empty())
        {
            std::vector<std::string> pieces;
            pieces.reserve(tokens.size());
            for(int32_t token:tokens)
            {
                std::string piece(32, '\0');
                int count=llama_token_to_piece(vocab, token, piece.data(), piece.size(), 0, true);
                if(count<0)
                {
                    piece.resize(-count);
                    count=llama_token_to_piece(vocab, token, piece.data(), piece.size(), 0, true);
                }
                piece.resize(std::max(0, count));
                pieces.push_back(std::move(piece));
            }
            size_t leading=llama_vocab_get_add_bos(vocab)&&!tokens.empty()
                &&tokens.front()==llama_vocab_bos(vocab)?1:0;
            size_t trailing=llama_vocab_get_add_eos(vocab)&&!tokens.empty()
                &&tokens.back()==llama_vocab_eos(vocab)?1:0;
            *checkpoints=resolveCheckpointTokens(*checkpoints, formattedPrompt, pieces, leading, trailing);
        }
        checkpoints->preparationMs+=std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now()-boundaryStart).count();
        for(const std::string &reason:checkpoints->skipped)
            spdlog::debug("[llama] {}", reason);
    }
    return ErrorCode::Success;
}

std::vector<int32_t> imageRecordIds(const std::string &hashHex, size_t nTokens)
{
    // 8 pieces of 7 hex digits cover 224 of the hash's 256 bits
    constexpr size_t pieceDigits=7;
    constexpr size_t pieces=8;
    static std::atomic<int32_t> nextUnique{0};

    std::vector<int32_t> ids(nTokens);
    const bool hashed=hashHex.size()>=pieces*pieceDigits
        &&hashHex.find_first_not_of("0123456789abcdefABCDEF")==std::string::npos;
    for(size_t i=0; i<nTokens; ++i)
    {
        if(hashed)
        {
            int32_t piece=static_cast<int32_t>(std::stoul(hashHex.substr((i%pieces)*pieceDigits, pieceDigits), nullptr, 16));
            ids[i]=-1-piece;
        }
        else
        {
            // below every hash-derived id (-1 .. -2^28)
            ids[i]=-(1<<28)-1-(nextUnique.fetch_add(1)&0x3fffffff);
        }
    }
    return ids;
}

int multimodalReuseLength(const std::vector<int32_t> &cached, const std::vector<int32_t> &record,
    const std::vector<ImageSpan> &imageSpans)
{
    int reused=kvPrefixReuseLength(cached, record);
    for(const ImageSpan &span:imageSpans)
    {
        if(reused<=span.first)
            break;
        if(reused<span.second)
            reused=span.first;
    }
    return reused;
}

int multimodalPosition(int cells, const std::vector<ImageSpan> &imageSpans, const std::vector<int> &imagePositions)
{
    int position=cells;
    for(size_t i=0; i<imageSpans.size()&&imageSpans[i].second<=cells; ++i)
        position-=imageSpans[i].second-imageSpans[i].first-imagePositions[i];
    return position;
}

MultimodalPrompt::~MultimodalPrompt()
{
    if(m_chunks)
        mtmd_input_chunks_free(m_chunks);
}

void MultimodalPrompt::reset(mtmd_context *ctx, mtmd_input_chunks *chunks)
{
    if(m_chunks&&m_chunks!=chunks)
        mtmd_input_chunks_free(m_chunks);
    m_ctx=ctx;
    m_chunks=chunks;

    m_kvRecord.clear();
    m_imageSpans.clear();
    m_imagePositions.clear();
    m_textTokens.clear();
    if(!m_chunks)
        return;

    for(size_t i=0; i<mtmd_input_chunks_size(m_chunks); ++i)
    {
        const mtmd_input_chunk *chunk=mtmd_input_chunks_get(m_chunks, i);
        if(mtmd_input_chunk_get_type(chunk)==MTMD_INPUT_CHUNK_TYPE_TEXT)
        {
            size_t nTokens=0;
            const llama_token *tokens=mtmd_input_chunk_get_tokens_text(chunk, &nTokens);
            m_kvRecord.insert(m_kvRecord.end(), tokens, tokens+nTokens);
            m_textTokens.insert(m_textTokens.end(), tokens, tokens+nTokens);
            continue;
        }
        const char *id=mtmd_input_chunk_get_id(chunk);
        std::vector<int32_t> ids=imageRecordIds(id?id:"", mtmd_input_chunk_get_n_tokens(chunk));
        int start=static_cast<int>(m_kvRecord.size());
        m_kvRecord.insert(m_kvRecord.end(), ids.begin(), ids.end());
        m_imageSpans.emplace_back(start, static_cast<int>(m_kvRecord.size()));
        m_imagePositions.push_back(static_cast<int>(mtmd_input_chunk_get_n_pos(chunk)));
    }
}

ErrorCode Llama::tokenizeMultimodalPrompt(llama_model *model, mtmd_context *mtmdCtx,
    const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
    MultimodalPrompt &prompt, std::string &formattedPrompt,
    std::shared_ptr<ChatSession> *session)
{
    // Invalid image/checkpoint requests need no loaded backend.
    if(!validateThinkingMode(request, modelInfo)||!validateMessageCheckpoints(request.messages)
        ||!validateImageParts(request.messages))
        return ErrorCode::InvalidRequest;
    ModelRuntime::ModelLease lease;
    ErrorCode acquired=ModelRuntime::instance().acquireModel(request.model, lease);
    if(acquired!=ErrorCode::Success)
        return acquired;
    if(lease.resources().llamaModel!=model||lease.resources().mtmdCtx!=mtmdCtx)
        return ErrorCode::ModelNotLoaded;
    return tokenizeMultimodalPrompt(model, mtmdCtx, lease.resources().chatFormat,
        request, modelInfo, reasoningBudget, prompt, formattedPrompt, session);
}

ErrorCode Llama::tokenizeMultimodalPrompt(llama_model *model, mtmd_context *mtmdCtx,
    const std::shared_ptr<ChatFormat> &format,
    const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
    MultimodalPrompt &prompt, std::string &formattedPrompt,
    std::shared_ptr<ChatSession> *session)
{
    if(!validateThinkingMode(request, modelInfo))
        return ErrorCode::InvalidRequest;
    if(!validateMessageCheckpoints(request.messages))
        return ErrorCode::InvalidRequest;
    if(!validateImageParts(request.messages))
        return ErrorCode::InvalidRequest;

    if(!mtmdCtx)
    {
        setLastErrorDetail("model '"+modelInfo.model+"' has no projector (mmproj) loaded, so it cannot read images");
        return ErrorCode::InvalidRequest;
    }

    // mtmd_tokenize pairs the Nth marker with the Nth image, so each image
    // part becomes the marker and the marker is taken out of the text
    const std::string marker=mtmd_default_marker();
    auto withoutMarker=[&marker](std::string text)
    {
        for(size_t at=text.find(marker); at!=std::string::npos; at=text.find(marker, at))
            text.erase(at, marker.size());
        return text;
    };

    CompletionRequest marked=request;
    std::vector<const ContentPart *> images;
    for(size_t m=0; m<marked.messages.size(); ++m)
    {
        Message &message=marked.messages[m];
        if(message.parts.empty())
        {
            message.content=withoutMarker(message.content);
            continue;
        }
        std::string content;
        for(const ContentPart &part:request.messages[m].parts)
        {
            if(part.type=="image")
            {
                if(!content.empty()&&content.back()!='\n')
                    content+='\n';
                content+=marker+"\n";
                images.push_back(&part);
            }
            else
            {
                content+=withoutMarker(part.text);
            }
        }
        message.content=content;
        message.parts.clear();
    }

    ErrorCode rendered=renderPrompt(model, format, marked, modelInfo, reasoningBudget, formattedPrompt, session);
    if(rendered!=ErrorCode::Success)
    {
        return rendered;
    }

    std::vector<mtmd_bitmap *> bitmaps;
    auto freeBitmaps=[&bitmaps]()
    {
        for(mtmd_bitmap *bitmap:bitmaps)
            mtmd_bitmap_free(bitmap);
    };
    for(const ContentPart *image:images)
    {
        // the bitmap's id is the image's SHA-256, which the KV record carries
        mtmd_helper_bitmap_wrapper decoded=mtmd_helper_bitmap_init_from_buf(mtmdCtx,
            image->imageData.data(), image->imageData.size(), false, mtmd_helper_init_opt_default());
        if(decoded.video_ctx)
        {
            mtmd_helper_video_free(decoded.video_ctx);
            if(decoded.bitmap)
                mtmd_bitmap_free(decoded.bitmap);
            decoded.bitmap=nullptr;
        }
        if(!decoded.bitmap||mtmd_bitmap_is_audio(decoded.bitmap))
        {
            if(decoded.bitmap)
                mtmd_bitmap_free(decoded.bitmap);
            freeBitmaps();
            setLastErrorDetail("could not decode an image ("+image->mimeType+", "
                +std::to_string(image->imageData.size())+" bytes): send a PNG or JPEG");
            return ErrorCode::InvalidRequest;
        }
        bitmaps.push_back(decoded.bitmap);
    }

    mtmd_input_text text;
    text.text=formattedPrompt.c_str();
    text.text_len=formattedPrompt.size();
    text.add_special=true;
    // the template's turn markers are control tokens
    text.parse_special=true;

    mtmd_input_chunks *chunks=mtmd_input_chunks_init();
    int32_t tokenized=mtmd_tokenize(mtmdCtx, chunks, &text,
        const_cast<const mtmd_bitmap **>(bitmaps.data()), bitmaps.size());
    freeBitmaps();
    if(tokenized!=0)
    {
        mtmd_input_chunks_free(chunks);
        setLastErrorDetail(tokenized==1
            ?"the prompt's image markers do not match its "+std::to_string(images.size())+" images"
            :"the projector could not preprocess an image");
        spdlog::error("[llama] mtmd_tokenize failed (result={}): {}", tokenized, lastErrorDetail());
        return tokenized==1?ErrorCode::GenerationError:ErrorCode::InvalidRequest;
    }

    prompt.reset(mtmdCtx, chunks);
    spdlog::info("[llama] multimodal prompt: {} chunks, {} images, {} KV cells ({} text tokens)",
        mtmd_input_chunks_size(chunks), images.size(), prompt.kvRecord().size(), prompt.textTokens().size());
    return ErrorCode::Success;
}

struct LlamaGeneration::State {
    State(ChatSession *session, const CompletionRequest &request, const ModelInfo &modelInfo, std::string &result,
        std::function<void(const ChatDelta &)> callback, std::unique_ptr<LlamaSampler> sampler):
        callback(std::move(callback)),
        sampler(std::move(sampler)),
        writer(session, request, modelInfo, result, this->callback),
        warming(request.max_tokens==0)
    {
    }

    std::function<void(const ChatDelta &)> callback;
    std::unique_ptr<LlamaSampler> sampler;
    ReplyWriter writer;
    bool warming;
    int completionTokens=0;
    std::string finishReason;
};

LlamaGeneration::LlamaGeneration()=default;

LlamaGeneration::~LlamaGeneration()=default;

int LlamaGeneration::completionTokens() const
{
    return m_state->completionTokens;
}

void LlamaGeneration::complete(ErrorCode result)
{
    if(result!=ErrorCode::Success)
        return;
    if(!m_state->warming)
        m_state->writer.finish();
    m_state->finishReason=stopped?"stop":"length";
}

const std::string &LlamaGeneration::finishReason() const
{
    return m_state->finishReason;
}

ErrorCode Llama::prepareGeneration(SlotEngine &engine,
    const CompletionRequest &request, const ModelInfo &modelInfo,
    const std::vector<int32_t> &promptTokens, std::optional<int> reasoningBudget, ChatSession *session,
    std::string &result, std::function<void(const ChatDelta &)> deltaCallback,
    std::function<bool()> shouldAbort, const MultimodalPrompt *multimodal,
    std::shared_ptr<LlamaGeneration> &generation, const PromptCheckpointPlan *checkpoints)
{
    std::shared_ptr<ModelRuntime::ModelLease> lease=std::make_shared<ModelRuntime::ModelLease>();
    ErrorCode acquired=ModelRuntime::instance().acquireModel(request.model, *lease);
    if(acquired!=ErrorCode::Success)
        return acquired;
    if(lease->engine()!=&engine)
        return ErrorCode::ModelNotLoaded;
    ErrorCode prepared=prepareGeneration(engine, lease->resources(), request, modelInfo, promptTokens,
        reasoningBudget, session, result, std::move(deltaCallback), std::move(shouldAbort), multimodal,
        generation, checkpoints);
    if(prepared==ErrorCode::Success)
        generation->resourceOwner=std::move(lease);
    return prepared;
}

ErrorCode Llama::prepareGeneration(SlotEngine &engine, const LoadedModel &resources,
    const CompletionRequest &request, const ModelInfo &modelInfo,
    const std::vector<int32_t> &promptTokens, std::optional<int> reasoningBudget, ChatSession *session,
    std::string &result, std::function<void(const ChatDelta &)> deltaCallback,
    std::function<bool()> shouldAbort, const MultimodalPrompt *multimodal,
    std::shared_ptr<LlamaGeneration> &generation, const PromptCheckpointPlan *checkpoints)
{
    if(!validateMessageCheckpoints(request.messages))
        return ErrorCode::InvalidRequest;
    if(!validateThinkingMode(request, modelInfo))
        return ErrorCode::InvalidRequest;
    if(request.enable_thinking.has_value()&&(!session||session->thinkingStartTag().empty()||!session->supportsThinking()))
    {
        setLastErrorDetail("chat_template_kwargs.enable_thinking requires a reasoning template session for sampling");
        return ErrorCode::InvalidRequest;
    }
    if(!validCompletionOutputLimit(request, "llama"))
    {
        setLastErrorDetail("max_tokens must be nonnegative");
        return ErrorCode::InvalidRequest;
    }
    const llama_vocab *vocab=llama_model_get_vocab(engine.model());
    bool harmonyMode=(modelInfo.apiFormat=="harmony");

    int maxOutputTokens=request.max_tokens.value_or(modelInfo.maxOutputTokens);

    if(harmonyMode && request.max_tokens!=0)
    {
        int minHarmonyTokens=std::max(maxOutputTokens*8, 16384);
        maxOutputTokens=std::min(minHarmonyTokens, modelInfo.maxOutputTokens>0?modelInfo.maxOutputTokens:131072);
    }

    // the request's adapter scales, else the model's current ones
    const std::vector<LoadedLora> &loras=resources.loraAdapters;
    std::vector<float> loraScales;
    std::string detail;
    if(!requestLoraScales(loras, request, loraScales, detail))
    {
        setLastErrorDetail(detail);
        return ErrorCode::InvalidRequest;
    }

    std::unique_ptr<LlamaSampler> sampler=std::make_unique<LlamaSampler>(engine.model(), request,
        resources.activeOptions, session, reasoningBudget);
    if(!sampler->valid())
    {
        setLastErrorDetail(sampler->error());
        return ErrorCode::InvalidRequest;
    }

    for(const llama_token &token:promptTokens)
    {
        sampler->accept(token, false);
    }

    llama_token harmonyCallToken=-1;
    llama_token harmonyReturnToken=-1;
    if(harmonyMode)
    {
        llama_token buf[4];
        int n;

        n=llama_tokenize(vocab, "<|call|>", 8, buf, 4, false, true);
        if(n==1) harmonyCallToken=buf[0];

        n=llama_tokenize(vocab, "<|return|>", 10, buf, 4, false, true);
        if(n==1) harmonyReturnToken=buf[0];

        spdlog::debug("[llama] harmony stop tokens: <|call|>={}, <|return|>={}",
            harmonyCallToken, harmonyReturnToken);
    }

    generation=std::make_shared<LlamaGeneration>();
    generation->m_state=std::make_unique<LlamaGeneration::State>(session, request, modelInfo, result,
        std::move(deltaCallback), std::move(sampler));
    LlamaGeneration::State *state=generation->m_state.get();

    generation->promptTokens=&promptTokens;
    if(checkpoints&&!multimodal&&request.cache_prompt.value_or(true))
        generation->promptCheckpoints=*checkpoints;
    generation->priority=request.priority.value_or(0);
    generation->multimodal=multimodal&&multimodal->valid()?multimodal:nullptr;
    generation->cachePrompt=request.cache_prompt.value_or(true);
    generation->promptCacheKey=request.prompt_cache_key;
    generation->lora=loraSet(loras, loraScales);
    generation->draftMax=request.speculative_n_max.value_or(-1);
    generation->draftMin=request.speculative_n_min.value_or(0);
    generation->maxTokens=maxOutputTokens;
    generation->sampler=state->sampler.get();
    generation->shouldAbort=std::move(shouldAbort);
    // true ends the reply: an end-of-generation token or a stop string
    generation->onToken=[state, job=generation.get(), vocab, harmonyMode, harmonyCallToken, harmonyReturnToken, special=harmonyMode||session](int32_t token)
    {
        if(harmonyMode&&(token==harmonyCallToken||token==harmonyReturnToken))
        {
            if(token==harmonyCallToken)
                state->writer.write("<|call|>", token);
            state->completionTokens++;
            if(job->progress)
                job->progress->countedToken(state->completionTokens);
            return true;
        }

        if(llama_vocab_is_eog(vocab, token))
        {
            if(harmonyMode)
            {
                spdlog::info("[llama] harmony EOG hit: token={}", token);
            }
            return true;
        }

        // special: the template's parser (and harmony's) reads control tokens' text
        std::string tokenText=tokenPiece(vocab, token, special);
        if(tokenText.empty())
            return false;
        state->completionTokens++;
        if(job->progress)
            job->progress->countedToken(state->completionTokens);
        return state->writer.write(tokenText, token);
    };
    return ErrorCode::Success;
}

ErrorCode Llama::runInferenceWithTokens(SlotEngine &engine,
    const CompletionRequest &request, const ModelInfo &modelInfo,
    const std::vector<int32_t> &promptTokens, std::optional<int> reasoningBudget, ChatSession *session,
    std::string &result, int &promptTokenCount, int &completionTokens,
    double &promptTimeMs, double &generationTimeMs,
    std::function<void(const ChatDelta &)> deltaCallback,
    std::function<bool()> shouldAbort,
    const MultimodalPrompt *multimodal,
    const std::function<void()> &waitCallback,
    std::chrono::milliseconds startTimeout, const PromptCheckpointPlan *checkpoints)
{
    ModelRuntime::ModelLease lease;
    ErrorCode acquired=ModelRuntime::instance().acquireModel(request.model, lease);
    if(acquired!=ErrorCode::Success)
        return acquired;
    if(lease.engine()!=&engine)
        return ErrorCode::ModelNotLoaded;
    return runInferenceWithTokens(engine, lease.resources(), request, modelInfo, promptTokens,
        reasoningBudget, session, result, promptTokenCount, completionTokens, promptTimeMs, generationTimeMs,
        std::move(deltaCallback), std::move(shouldAbort), multimodal, waitCallback, startTimeout, checkpoints);
}

ErrorCode Llama::runInferenceWithTokens(SlotEngine &engine, const LoadedModel &resources,
    const CompletionRequest &request, const ModelInfo &modelInfo,
    const std::vector<int32_t> &promptTokens, std::optional<int> reasoningBudget, ChatSession *session,
    std::string &result, int &promptTokenCount, int &completionTokens,
    double &promptTimeMs, double &generationTimeMs,
    std::function<void(const ChatDelta &)> deltaCallback,
    std::function<bool()> shouldAbort,
    const MultimodalPrompt *multimodal,
    const std::function<void()> &waitCallback,
    std::chrono::milliseconds startTimeout, const PromptCheckpointPlan *checkpoints)
{
    completionTokens=0;
    std::shared_ptr<LlamaGeneration> generation;
    ErrorCode prepared=prepareGeneration(engine, resources, request, modelInfo, promptTokens, reasoningBudget, session,
        result, std::move(deltaCallback), std::move(shouldAbort), multimodal, generation, checkpoints);
    if(prepared!=ErrorCode::Success)
        return prepared;

    // run preserves these callbacks and returns only after engine-local
    // references retire. Preparation and both waiting queues count as zero.
    ModelRuntime &runtime=ModelRuntime::instance();
    bool executing=false;
    generation->onStart=[&]()
    {
        executing=true;
        runtime.executionStarted(request.model);
    };
    generation->onFinish=[&](ErrorCode)
    {
        if(executing)
        {
            runtime.executionFinished(request.model);
            executing=false;
        }
    };
    ErrorCode code=engine.run(*generation, waitCallback, startTimeout);
    promptTokenCount=generation->promptCells;
    m_lastCachedPromptTokens=generation->cachedCells;
    completionTokens=generation->completionTokens();
    promptTimeMs=generation->promptTimeMs;
    generationTimeMs=generation->generationTimeMs;
    m_lastDraftTokens=generation->draftTokens;
    m_lastDraftAcceptedTokens=generation->acceptedTokens;
    if(code!=ErrorCode::Success)
    {
        setLastErrorDetail(generation->errorDetail);
        return code;
    }

    generation->complete(code);
    m_lastFinishReason=generation->finishReason();
    return ErrorCode::Success;
}

ErrorCode Llama::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback,
    std::function<void()> waitCallback)
{
    const std::optional<ModelInfo> configured=ModelManager::instance().getModelInfo(request.model);
    if(configured&&!validateThinkingMode(request, *configured))
        return ErrorCode::InvalidRequest;
    if(!validCompletionOutputLimit(request, "llama"))
        return ErrorCode::InvalidRequest;
    if(!validateMessageCheckpoints(request.messages))
        return ErrorCode::InvalidRequest;
    if(!validateImageParts(request.messages))
        return ErrorCode::InvalidRequest;

    ModelRuntime &runtime=ModelRuntime::instance();

    ModelRuntime::ModelLease lease;
    ErrorCode loadResult=runtime.loadAndAcquireModel(request.model, lease);
    if(loadResult!=ErrorCode::Success)
    {
        return loadResult;
    }

    SlotEngine *engine=lease.engine();
    if(!engine)
    {
        spdlog::error("Llama model handles not available for: {}", request.model);
        return ErrorCode::ModelNotLoaded;
    }

    std::optional<ModelInfo> modelInfo=runtime.getLoadedModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::ModelNotFound;
    }

    std::string resultText;
    int promptTokens=0;
    int completionTokens=0;
    double promptTimeMs=0.0;
    double generationTimeMs=0.0;

    ChatParseResult reply;
    Llama call;
    ErrorCode code=call.runInference(*engine, lease.resources(), request, *modelInfo,
        resultText, reply, promptTokens, completionTokens, promptTimeMs, generationTimeMs,
        contentOf(callback), waitCallback, std::chrono::milliseconds(0));
    double totalTimeMs=promptTimeMs+generationTimeMs;

    StorageManager::instance().recordUsage(request.model, lease.resources().variant);

    if(code!=ErrorCode::Success)
    {
        setLastErrorDetail(call.lastErrorDetail());
        spdlog::error("[llama] streaming inference failed for model '{}' after {:.1f}ms (error={})",
            request.model, totalTimeMs, static_cast<int>(code));
        return code;
    }

    spdlog::info("[llama] streaming inference complete: prompt={} tokens ({:.1f}ms), gen={} tokens ({:.1f}ms), total={:.1f}ms",
        promptTokens, promptTimeMs, completionTokens, generationTimeMs, totalTimeMs);

    {
        InferenceStats stats;
        stats.model=request.model;
        stats.variant=lease.resources().variant;
        stats.promptTokens=promptTokens;
        stats.cachedPromptTokens=call.m_lastCachedPromptTokens;
        stats.completionTokens=completionTokens;
        stats.totalTimeMs=totalTimeMs;
        stats.promptTimeMs=promptTimeMs;
        stats.generationTimeMs=generationTimeMs;
        stats.draftTokens=call.m_lastDraftTokens;
        stats.draftAcceptedTokens=call.m_lastDraftAcceptedTokens;
        stats.tokensPerSecond=totalTimeMs>0.0?(completionTokens/(totalTimeMs/1000.0)):0.0;
        stats.promptTokensPerSecond=InferenceStats::promptRate(promptTokens, call.m_lastCachedPromptTokens, promptTimeMs);
        stats.generationTokensPerSecond=generationTimeMs>0.0?(completionTokens/(generationTimeMs/1000.0)):0.0;
        stats.timestamp=std::chrono::system_clock::now();
        TelemetryCollector::instance().recordInference(stats);
    }

    return code;
}

} // namespace arbiterAI
