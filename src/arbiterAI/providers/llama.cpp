#include "arbiterAI/providers/llama.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/chatFormat.h"
#include "arbiterAI/thinkTags.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/telemetryCollector.h"

#include <llama.h>
#include <spdlog/spdlog.h>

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

ErrorCode Llama::completion(const CompletionRequest &request,
    const ModelInfo &model,
    CompletionResponse &response)
{
    ModelRuntime &runtime=ModelRuntime::instance();

    // Ensure model is loaded
    ErrorCode loadResult=runtime.loadModel(request.model);
    if(loadResult!=ErrorCode::Success)
    {
        return loadResult;
    }

    llama_model *llamaModel=runtime.getLlamaModel(request.model);
    llama_context *llamaCtx=runtime.getLlamaContext(request.model);

    if(!llamaModel||!llamaCtx)
    {
        spdlog::error("Llama model handles not available for: {}", request.model);
        return ErrorCode::ModelNotLoaded;
    }

    spdlog::info("[llama] completion request for model '{}', waiting for inference lock", request.model);
    auto lockWaitStart=std::chrono::steady_clock::now();

    runtime.beginInference(request.model);

    // Use timed lock to avoid blocking HTTP threads indefinitely.
    // If the lock can't be acquired within 5 minutes, return overloaded.
    bool lockAcquired=runtime.getInferenceMutex().try_lock_for(std::chrono::minutes(5));
    if(!lockAcquired)
    {
        runtime.endInference(request.model);
        spdlog::warn("[llama] completion request for model '{}' timed out waiting for inference lock", request.model);
        return ErrorCode::ServerOverloaded;
    }
    std::lock_guard<std::timed_mutex> inferenceLock(runtime.getInferenceMutex(), std::adopt_lock);

    auto lockWaitMs=std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now()-lockWaitStart).count();
    if(lockWaitMs>100.0)
    {
        spdlog::warn("[llama] inference lock acquired after {:.1f}ms wait", lockWaitMs);
    }

    spdlog::info("[llama] starting inference for model '{}'", request.model);
    std::chrono::steady_clock::time_point startTime=std::chrono::steady_clock::now();

    std::string resultText;
    ChatParseResult reply;
    int promptTokens=0;
    int completionTokens=0;
    double promptTimeMs=0.0;
    double generationTimeMs=0.0;

    ErrorCode code=runInference(llamaModel, llamaCtx, request, model,
        resultText, reply, promptTokens, completionTokens, promptTimeMs, generationTimeMs, nullptr);

    std::chrono::steady_clock::time_point endTime=std::chrono::steady_clock::now();
    double totalTimeMs=std::chrono::duration<double, std::milli>(endTime-startTime).count();

    runtime.endInference(request.model);

    if(code!=ErrorCode::Success)
    {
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
    response.finishReason=reply.toolCalls.empty()?m_lastFinishReason:"tool_calls";

    // Record telemetry
    std::optional<LoadedModel> state=runtime.getModelState(request.model);

    InferenceStats stats;
    stats.model=request.model;
    stats.variant=state?state->variant:"";
    stats.promptTokens=promptTokens;
    stats.completionTokens=completionTokens;
    stats.totalTimeMs=totalTimeMs;
    stats.promptTimeMs=promptTimeMs;
    stats.generationTimeMs=generationTimeMs;
    stats.tokensPerSecond=totalTimeMs>0.0?(completionTokens/(totalTimeMs/1000.0)):0.0;
    stats.promptTokensPerSecond=promptTimeMs>0.0?(promptTokens/(promptTimeMs/1000.0)):0.0;
    stats.generationTokensPerSecond=generationTimeMs>0.0?(completionTokens/(generationTimeMs/1000.0)):0.0;
    stats.timestamp=std::chrono::system_clock::now();
    TelemetryCollector::instance().recordInference(stats);

    return code;
}

ErrorCode Llama::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback)
{
    ModelRuntime &runtime=ModelRuntime::instance();

    ErrorCode loadResult=runtime.loadModel(request.model);
    if(loadResult!=ErrorCode::Success)
    {
        return loadResult;
    }

    llama_model *llamaModel=runtime.getLlamaModel(request.model);
    llama_context *llamaCtx=runtime.getLlamaContext(request.model);

    if(!llamaModel||!llamaCtx)
    {
        spdlog::error("Llama model handles not available for: {}", request.model);
        return ErrorCode::ModelNotLoaded;
    }

    std::optional<ModelInfo> modelInfo=runtime.getLoadedModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::ModelNotFound;
    }

    spdlog::info("[llama] streaming completion request for model '{}', waiting for inference lock", request.model);
    auto lockWaitStart=std::chrono::steady_clock::now();

    runtime.beginInference(request.model);

    bool lockAcquired=runtime.getInferenceMutex().try_lock_for(std::chrono::minutes(5));
    if(!lockAcquired)
    {
        runtime.endInference(request.model);
        spdlog::warn("[llama] streaming completion request for model '{}' timed out waiting for inference lock", request.model);
        return ErrorCode::ServerOverloaded;
    }
    std::lock_guard<std::timed_mutex> inferenceLock(runtime.getInferenceMutex(), std::adopt_lock);

    auto lockWaitMs=std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now()-lockWaitStart).count();
    if(lockWaitMs>100.0)
    {
        spdlog::warn("[llama] streaming inference lock acquired after {:.1f}ms wait", lockWaitMs);
    }

    spdlog::info("[llama] starting streaming inference for model '{}'", request.model);
    std::chrono::steady_clock::time_point startTime=std::chrono::steady_clock::now();

    std::string resultText;
    ChatParseResult reply;
    int promptTokens=0;
    int completionTokens=0;
    double promptTimeMs=0.0;
    double generationTimeMs=0.0;

    ErrorCode code=runInference(llamaModel, llamaCtx, request, *modelInfo,
        resultText, reply, promptTokens, completionTokens, promptTimeMs, generationTimeMs, contentOf(callback));

    std::chrono::steady_clock::time_point endTime=std::chrono::steady_clock::now();
    double totalTimeMs=std::chrono::duration<double, std::milli>(endTime-startTime).count();

    runtime.endInference(request.model);

    if(code!=ErrorCode::Success)
    {
        spdlog::error("[llama] streaming inference failed for model '{}' after {:.1f}ms (error={})",
            request.model, totalTimeMs, static_cast<int>(code));
        return code;
    }

    spdlog::info("[llama] streaming inference complete: prompt={} tokens ({:.1f}ms), gen={} tokens ({:.1f}ms), total={:.1f}ms",
        promptTokens, promptTimeMs, completionTokens, generationTimeMs, totalTimeMs);

    {
        std::optional<LoadedModel> state=runtime.getModelState(request.model);

        InferenceStats stats;
        stats.model=request.model;
        stats.variant=state?state->variant:"";
        stats.promptTokens=promptTokens;
        stats.completionTokens=completionTokens;
        stats.totalTimeMs=totalTimeMs;
        stats.promptTimeMs=promptTimeMs;
        stats.generationTimeMs=generationTimeMs;
        stats.tokensPerSecond=totalTimeMs>0.0?(completionTokens/(totalTimeMs/1000.0)):0.0;
        stats.promptTokensPerSecond=promptTimeMs>0.0?(promptTokens/(promptTimeMs/1000.0)):0.0;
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

    ErrorCode loadResult=runtime.loadModel(request.model);
    if(loadResult!=ErrorCode::Success)
    {
        return loadResult;
    }

    llama_model *llamaModel=runtime.getLlamaModel(request.model);
    llama_context *llamaCtx=runtime.getLlamaContext(request.model);

    if(!llamaModel||!llamaCtx)
    {
        return ErrorCode::ModelNotLoaded;
    }

    std::lock_guard<std::timed_mutex> inferenceLock(runtime.getInferenceMutex());

    // Embedding batches overwrite the context's KV cache — the completion
    // prefix record is no longer valid
    if(std::vector<int32_t> *kvRecord=runtime.kvCacheTokens(request.model))
    {
        kvRecord->clear();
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

    const llama_vocab *vocab=llama_model_get_vocab(llamaModel);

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

    int nBatch=static_cast<int>(llama_n_batch(llamaCtx));
    llama_batch batch=llama_batch_init(std::max(nBatch, 512), 0, 1);

    for(int start=0; start<nTokens; start+=nBatch)
    {
        int chunkSize=std::min(nBatch, nTokens-start);
        bool isLastChunk=(start+chunkSize>=nTokens);

        batch.n_tokens=chunkSize;
        for(int32_t i=0; i<chunkSize; i++)
        {
            batch.token[i]=tokens[start+i];
            batch.pos[i]=start+i;
            batch.n_seq_id[i]=1;
            batch.seq_id[i][0]=0;
            batch.logits[i]=0;
        }
        if(isLastChunk)
        {
            batch.logits[chunkSize-1]=1;
        }

        if(llama_decode(llamaCtx, batch)!=0)
        {
            spdlog::error("llama_decode failed for embeddings (chunk at offset {})", start);
            llama_batch_free(batch);
            return ErrorCode::GenerationError;
        }
    }

    const float *embeddingsPtr=llama_get_embeddings(llamaCtx);
    if(!embeddingsPtr)
    {
        spdlog::error("llama_get_embeddings returned null");
        llama_batch_free(batch);
        return ErrorCode::GenerationError;
    }

    int nEmbd=llama_model_n_embd(llamaModel);

    response.model=request.model;
    response.usage.prompt_tokens=nTokens;
    response.usage.total_tokens=nTokens;

    Embedding emb;
    emb.embedding.assign(embeddingsPtr, embeddingsPtr+nEmbd);
    response.data.push_back(emb);

    llama_batch_free(batch);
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
    // Keep at least one prompt token to decode so the final position has
    // fresh logits for sampling
    int maxReuse=std::min(static_cast<int>(cachedTokens.size()),
        static_cast<int>(promptTokens.size())-1);
    int reused=0;
    while(reused<maxReuse&&cachedTokens[reused]==promptTokens[reused])
    {
        reused++;
    }
    return reused;
}

// Prepare the KV cache for a new prompt.  When the request sets cache_prompt
// and the previous inference's tokens share a prefix with the new prompt,
// keep that prefix in the KV cache and return how many tokens can skip
// prefill — only the divergent suffix needs decoding.  Falls back to a full
// clear otherwise.  kvRecord (owned by ModelRuntime, guarded by the
// inference mutex) is cleared here and repopulated by the caller after a
// successful inference, so any error/abort path leaves it empty and the next
// request starts from a clean cache.
static int prepareKvCache(llama_context *ctx, const CompletionRequest &request,
    const std::vector<int32_t> &promptTokens, std::vector<int32_t> *kvRecord)
{
    llama_memory_t mem=llama_get_memory(ctx);
    const int nTokens=static_cast<int>(promptTokens.size());
    int reused=0;

    if(request.cache_prompt.value_or(false)&&kvRecord&&!kvRecord->empty())
    {
        reused=kvPrefixReuseLength(*kvRecord, promptTokens);
    }

    if(reused>0&&llama_memory_seq_rm(mem, 0, reused, -1))
    {
        spdlog::info("[llama] cache_prompt: reusing {} of {} prompt tokens from KV cache",
            reused, nTokens);
    }
    else
    {
        if(reused>0)
        {
            spdlog::warn("[llama] cache_prompt: partial KV erase unsupported — full prefill");
        }
        spdlog::debug("[llama] clearing KV cache, prompt tokens={}", nTokens);
        llama_memory_clear(mem, true);
        reused=0;
    }

    if(kvRecord)
    {
        kvRecord->clear();
    }
    return reused;
}

ErrorCode Llama::runInference(llama_model *model, llama_context *ctx,
    const CompletionRequest &request, const ModelInfo &modelInfo,
    std::string &result, ChatParseResult &reply, int &promptTokens, int &completionTokens,
    double &promptTimeMs, double &generationTimeMs,
    std::function<void(const ChatDelta &)> deltaCallback)
{
    const llama_vocab *vocab=llama_model_get_vocab(model);
    bool harmonyMode=(modelInfo.apiFormat=="harmony");
    std::optional<int> reasoningBudget=ModelRuntime::instance().getActiveOptions(request.model).reasoningBudget;

    std::string prompt;
    std::vector<llama_token> tokensList;
    std::shared_ptr<ChatSession> chatSession;
    ErrorCode tokenizeResult=tokenizePrompt(model, request, modelInfo, reasoningBudget, tokensList, prompt, &chatSession);
    if(tokenizeResult!=ErrorCode::Success)
    {
        return tokenizeResult;
    }
    ChatSession *session=chatSession.get();
    int nTokens=static_cast<int>(tokensList.size());
    promptTokens=nTokens;

    std::vector<int32_t> *kvRecord=ModelRuntime::instance().kvCacheTokens(request.model);
    int reusedTokens=prepareKvCache(ctx, request, tokensList, kvRecord);

    int nBatch=static_cast<int>(llama_n_batch(ctx));
    llama_batch batch=llama_batch_init(std::max(nBatch, 512), 0, 1);

    // Process prompt (timed) — chunk into n_batch-sized pieces, skipping any
    // prefix already in the KV cache
    std::chrono::steady_clock::time_point promptStart=std::chrono::steady_clock::now();

    for(int start=reusedTokens; start<nTokens; start+=nBatch)
    {
        int chunkSize=std::min(nBatch, nTokens-start);
        bool isLastChunk=(start+chunkSize>=nTokens);

        batch.n_tokens=chunkSize;
        for(int32_t i=0; i<chunkSize; i++)
        {
            batch.token[i]=tokensList[start+i];
            batch.pos[i]=start+i;
            batch.n_seq_id[i]=1;
            batch.seq_id[i][0]=0;
            batch.logits[i]=0;
        }
        // Only request logits for the very last token of the prompt
        if(isLastChunk)
        {
            batch.logits[chunkSize-1]=1;
        }

        int decodeResult=llama_decode(ctx, batch);
        if(decodeResult!=0)
        {
            spdlog::error("[llama] llama_decode failed during prompt processing (chunk at offset {}, chunkSize={}, totalTokens={}, result={})",
                start, chunkSize, nTokens, decodeResult);
            m_lastErrorDetail="llama backend failed to process the prompt (llama_decode result="
                +std::to_string(decodeResult)+", "+std::to_string(nTokens)
                +" prompt tokens) — the context may exceed the model/hardware limit or the GPU backend errored";
            llama_batch_free(batch);
            return ErrorCode::GenerationError;
        }
    }

    std::chrono::steady_clock::time_point promptEnd=std::chrono::steady_clock::now();
    promptTimeMs=std::chrono::duration<double, std::milli>(promptEnd-promptStart).count();

    int maxOutputTokens=request.max_tokens.value_or(modelInfo.maxOutputTokens);

    // Harmony mode models use internal reasoning tokens that are hidden from the client.
    // The client's max_tokens should apply to visible output, so we need extra headroom
    // for the analysis channel. Apply a multiplier to ensure the model can complete both
    // reasoning and the final response.
    if(harmonyMode)
    {
        int minHarmonyTokens=std::max(maxOutputTokens*8, 16384);
        maxOutputTokens=std::min(minHarmonyTokens, modelInfo.maxOutputTokens>0?modelInfo.maxOutputTokens:131072);
    }

    int nCur=nTokens;
    completionTokens=0;
    std::vector<int32_t> generatedInKv;

    LlamaSampler sampler(model, request, ModelRuntime::instance().getActiveOptions(request.model), session, reasoningBudget);
    if(!sampler.valid())
    {
        m_lastErrorDetail=sampler.error();
        llama_batch_free(batch);
        return ErrorCode::InvalidRequest;
    }

    for(const llama_token &token:tokensList)
    {
        sampler.accept(token, false);
    }

    // Generation loop (timed)
    std::chrono::steady_clock::time_point genStart=std::chrono::steady_clock::now();

    // For harmony mode, look up special stop token IDs
    llama_token harmonyCallToken=-1;
    llama_token harmonyReturnToken=-1;
    if(harmonyMode)
    {
        // Try to find <|call|> and <|return|> tokens by tokenizing them
        llama_token buf[4];
        int n;

        n=llama_tokenize(vocab, "<|call|>", 8, buf, 4, false, true);
        if(n==1) harmonyCallToken=buf[0];

        n=llama_tokenize(vocab, "<|return|>", 10, buf, 4, false, true);
        if(n==1) harmonyReturnToken=buf[0];

        spdlog::debug("[llama] harmony stop tokens: <|call|>={}, <|return|>={}",
            harmonyCallToken, harmonyReturnToken);
    }

    ReplyWriter writer(session, request, modelInfo, result, deltaCallback);

    // a break below is a stop; running out of the loop is max_tokens
    m_lastFinishReason="length";
    for(int i=0; i<maxOutputTokens; ++i)
    {
        llama_token nextToken=sampler.sample(ctx);
        sampler.accept(nextToken, true);

        // Check harmony-specific stop tokens BEFORE generic EOG check,
        // because <|return|> and <|call|> are marked as EOG in the vocab
        // but we need to handle them specially in harmony mode.
        if(harmonyMode)
        {
            if(nextToken==harmonyCallToken||nextToken==harmonyReturnToken)
            {
                // Append the special token text so the output parser can detect it
                if(nextToken==harmonyCallToken)
                    writer.write("<|call|>", nextToken);
                completionTokens++;
                m_lastFinishReason="stop";
                break;
            }
        }

        // Check for end of sequence (skip harmony-handled tokens)
        if(llama_vocab_is_eog(vocab, nextToken))
        {
            if(harmonyMode)
            {
                spdlog::info("[llama] harmony EOG hit: token={}", nextToken);
            }
            m_lastFinishReason="stop";
            break;
        }

        // special: the template's parser (and harmony's) reads control tokens' text
        std::string tokenText=tokenPiece(vocab, nextToken, harmonyMode||session);
        bool stopFound=false;
        if(!tokenText.empty())
        {
            completionTokens++;
            stopFound=writer.write(tokenText, nextToken);
        }

        if(stopFound)
        {
            m_lastFinishReason="stop";
            break;
        }

        // Prepare next batch
        batch.n_tokens=1;
        batch.token[0]=nextToken;
        batch.pos[0]=nCur;
        batch.n_seq_id[0]=1;
        batch.seq_id[0][0]=0;
        batch.logits[0]=1;
        nCur++;

        int decodeResult=llama_decode(ctx, batch);
        if(decodeResult!=0)
        {
            spdlog::error("[llama] llama_decode failed during generation (token #{}, pos={}, result={})",
                i, nCur-1, decodeResult);
            m_lastErrorDetail="llama backend failed during token generation (llama_decode result="
                +std::to_string(decodeResult)+" at position "+std::to_string(nCur-1)
                +") — likely a GPU/backend error or the context was exhausted";
            llama_batch_free(batch);
            return ErrorCode::GenerationError;
        }
        generatedInKv.push_back(nextToken);
    }

    writer.finish();

    std::chrono::steady_clock::time_point genEnd=std::chrono::steady_clock::now();
    generationTimeMs=std::chrono::duration<double, std::milli>(genEnd-genStart).count();

    llama_batch_free(batch);

    // Record what now sits in the KV cache so the next cache_prompt request
    // can reuse the common prefix
    if(kvRecord)
    {
        *kvRecord=tokensList;
        kvRecord->insert(kvRecord->end(), generatedInKv.begin(), generatedInKv.end());
    }

    reply=session?session->result():rawReply(result, modelInfo);
    return ErrorCode::Success;
}

ErrorCode Llama::tokenizePrompt(llama_model *model,
    const CompletionRequest &request, const ModelInfo &modelInfo, std::optional<int> reasoningBudget,
    std::vector<int32_t> &tokens, std::string &formattedPrompt,
    std::shared_ptr<ChatSession> *session)
{
    const llama_vocab *vocab=llama_model_get_vocab(model);
    bool harmonyMode=(modelInfo.apiFormat=="harmony");

    if(harmonyMode)
    {
        formattedPrompt=formatHarmonyPrompt(request, modelInfo);
    }
    else
    {
        std::shared_ptr<ChatFormat> format=ModelRuntime::instance().getChatFormat(request.model);
        if(!format)
        {
            m_lastErrorDetail="the model has no chat template loaded";
            return ErrorCode::ModelNotLoaded;
        }

        ChatInputs inputs;
        inputs.messages=request.messages;
        inputs.tools=request.tools.value_or(std::vector<ToolDefinition>());
        inputs.grammar=request.grammar.value_or("");
        std::string fieldError;
        if(!toolChoiceOf(request, inputs.toolChoice, fieldError)||!jsonSchemaOf(request, inputs.jsonSchema, fieldError))
        {
            m_lastErrorDetail=fieldError;
            return ErrorCode::InvalidRequest;
        }
        inputs.stop=request.stop.value_or(std::vector<std::string>());
        // the template's own way to turn thinking off; the budget sampler
        // still closes a block the template or the model opens anyway
        inputs.enableThinking=reasoningBudget.value_or(-1)!=0;

        std::string error;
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
            m_lastErrorDetail=error;
            return ErrorCode::InvalidRequest;
        }
        formattedPrompt=started->prompt();
        spdlog::debug("[llama] prompt rendered by the chat template (parser: {})", started->formatName());
        // api_format think_tags: the template renders the prompt, but its
        // parser and grammar are not used; the reply is split on <think> tags
        if(session&&modelInfo.apiFormat.empty())
            *session=std::move(started);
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
            m_lastErrorDetail="failed to tokenize the formatted prompt";
            return ErrorCode::GenerationError;
        }
    }
    tokens.resize(nTokens);
    return ErrorCode::Success;
}

ErrorCode Llama::runInferenceWithTokens(llama_model *model, llama_context *ctx,
    const CompletionRequest &request, const ModelInfo &modelInfo,
    const std::vector<int32_t> &promptTokens, std::optional<int> reasoningBudget, ChatSession *session,
    std::string &result, int &promptTokenCount, int &completionTokens,
    double &promptTimeMs, double &generationTimeMs,
    std::function<void(const ChatDelta &)> deltaCallback,
    std::function<bool()> shouldAbort)
{
    const llama_vocab *vocab=llama_model_get_vocab(model);
    bool harmonyMode=(modelInfo.apiFormat=="harmony");

    int nTokens=static_cast<int>(promptTokens.size());
    promptTokenCount=nTokens;

    std::vector<int32_t> *kvRecord=ModelRuntime::instance().kvCacheTokens(request.model);
    int reusedTokens=prepareKvCache(ctx, request, promptTokens, kvRecord);

    int nBatch=static_cast<int>(llama_n_batch(ctx));
    llama_batch batch=llama_batch_init(std::max(nBatch, 512), 0, 1);

    std::chrono::steady_clock::time_point promptStart=std::chrono::steady_clock::now();

    for(int start=reusedTokens; start<nTokens; start+=nBatch)
    {
        // Check abort between prompt batches
        if(shouldAbort&&shouldAbort())
        {
            spdlog::info("[llama] inference aborted during prompt processing (batch at offset {})", start);
            llama_batch_free(batch);
            return ErrorCode::Cancelled;
        }

        int chunkSize=std::min(nBatch, nTokens-start);
        bool isLastChunk=(start+chunkSize>=nTokens);

        batch.n_tokens=chunkSize;
        for(int32_t i=0; i<chunkSize; i++)
        {
            batch.token[i]=promptTokens[start+i];
            batch.pos[i]=start+i;
            batch.n_seq_id[i]=1;
            batch.seq_id[i][0]=0;
            batch.logits[i]=0;
        }
        if(isLastChunk)
        {
            batch.logits[chunkSize-1]=1;
        }

        int decodeResult=llama_decode(ctx, batch);
        if(decodeResult!=0)
        {
            spdlog::error("[llama] llama_decode failed during prompt processing (chunk at offset {}, chunkSize={}, totalTokens={}, result={})",
                start, chunkSize, nTokens, decodeResult);
            m_lastErrorDetail="llama backend failed to process the prompt (llama_decode result="
                +std::to_string(decodeResult)+", "+std::to_string(nTokens)
                +" prompt tokens) — the context may exceed the model/hardware limit or the GPU backend errored";
            llama_batch_free(batch);
            return ErrorCode::GenerationError;
        }
    }

    std::chrono::steady_clock::time_point promptEnd=std::chrono::steady_clock::now();
    promptTimeMs=std::chrono::duration<double, std::milli>(promptEnd-promptStart).count();

    int maxOutputTokens=request.max_tokens.value_or(modelInfo.maxOutputTokens);

    if(harmonyMode)
    {
        int minHarmonyTokens=std::max(maxOutputTokens*8, 16384);
        maxOutputTokens=std::min(minHarmonyTokens, modelInfo.maxOutputTokens>0?modelInfo.maxOutputTokens:131072);
    }

    int nCur=nTokens;
    completionTokens=0;
    std::vector<int32_t> generatedInKv;

    LlamaSampler sampler(model, request, ModelRuntime::instance().getActiveOptions(request.model), session, reasoningBudget);
    if(!sampler.valid())
    {
        m_lastErrorDetail=sampler.error();
        llama_batch_free(batch);
        return ErrorCode::InvalidRequest;
    }

    for(const llama_token &token:promptTokens)
    {
        sampler.accept(token, false);
    }

    std::chrono::steady_clock::time_point genStart=std::chrono::steady_clock::now();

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

    ReplyWriter writer(session, request, modelInfo, result, deltaCallback);

    // a break below is a stop; running out of the loop is max_tokens
    m_lastFinishReason="length";
    for(int i=0; i<maxOutputTokens; ++i)
    {
        // Check abort every token
        if(shouldAbort&&shouldAbort())
        {
            spdlog::info("[llama] inference aborted during generation (after {} tokens)", completionTokens);
            llama_batch_free(batch);
            generationTimeMs=std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now()-genStart).count();
            return ErrorCode::Cancelled;
        }

        llama_token nextToken=sampler.sample(ctx);
        sampler.accept(nextToken, true);

        if(harmonyMode)
        {
            if(nextToken==harmonyCallToken||nextToken==harmonyReturnToken)
            {
                if(nextToken==harmonyCallToken)
                    writer.write("<|call|>", nextToken);
                completionTokens++;
                m_lastFinishReason="stop";
                break;
            }
        }

        if(llama_vocab_is_eog(vocab, nextToken))
        {
            if(harmonyMode)
            {
                spdlog::info("[llama] harmony EOG hit: token={}", nextToken);
            }
            m_lastFinishReason="stop";
            break;
        }

        // special: the template's parser (and harmony's) reads control tokens' text
        std::string tokenText=tokenPiece(vocab, nextToken, harmonyMode||session);
        bool stopFound=false;
        if(!tokenText.empty())
        {
            completionTokens++;
            stopFound=writer.write(tokenText, nextToken);
        }

        if(stopFound)
        {
            m_lastFinishReason="stop";
            break;
        }

        batch.n_tokens=1;
        batch.token[0]=nextToken;
        batch.pos[0]=nCur;
        batch.n_seq_id[0]=1;
        batch.seq_id[0][0]=0;
        batch.logits[0]=1;
        nCur++;

        int decodeResult=llama_decode(ctx, batch);
        if(decodeResult!=0)
        {
            spdlog::error("[llama] llama_decode failed during generation (token #{}, pos={}, result={})",
                i, nCur-1, decodeResult);
            m_lastErrorDetail="llama backend failed during token generation (llama_decode result="
                +std::to_string(decodeResult)+" at position "+std::to_string(nCur-1)
                +") — likely a GPU/backend error or the context was exhausted";
            llama_batch_free(batch);
            return ErrorCode::GenerationError;
        }
        generatedInKv.push_back(nextToken);
    }

    writer.finish();

    std::chrono::steady_clock::time_point genEnd=std::chrono::steady_clock::now();
    generationTimeMs=std::chrono::duration<double, std::milli>(genEnd-genStart).count();

    llama_batch_free(batch);

    // Record what now sits in the KV cache so the next cache_prompt request
    // can reuse the common prefix
    if(kvRecord)
    {
        *kvRecord=promptTokens;
        kvRecord->insert(kvRecord->end(), generatedInKv.begin(), generatedInKv.end());
    }

    return ErrorCode::Success;
}

ErrorCode Llama::streamingCompletion(const CompletionRequest &request,
    std::function<void(const std::string &)> callback,
    std::function<void()> waitCallback)
{
    ModelRuntime &runtime=ModelRuntime::instance();

    ErrorCode loadResult=runtime.loadModel(request.model);
    if(loadResult!=ErrorCode::Success)
    {
        return loadResult;
    }

    llama_model *llamaModel=runtime.getLlamaModel(request.model);
    llama_context *llamaCtx=runtime.getLlamaContext(request.model);

    if(!llamaModel||!llamaCtx)
    {
        spdlog::error("Llama model handles not available for: {}", request.model);
        return ErrorCode::ModelNotLoaded;
    }

    std::optional<ModelInfo> modelInfo=runtime.getLoadedModelInfo(request.model);
    if(!modelInfo)
    {
        return ErrorCode::ModelNotFound;
    }

    // Tokenize prompt BEFORE acquiring the inference lock.
    // applyTemplate/formatHarmonyPrompt and llama_tokenize only need
    // llama_model/llama_vocab (read-only), not llama_context.
    spdlog::info("[llama] streaming: pre-tokenizing prompt for model '{}'", request.model);
    std::vector<int32_t> tokens;
    std::string formattedPrompt;
    std::shared_ptr<ChatSession> session;
    std::optional<int> reasoningBudget=runtime.getActiveOptions(request.model).reasoningBudget;
    ErrorCode tokenizeResult=tokenizePrompt(llamaModel, request, *modelInfo, reasoningBudget, tokens, formattedPrompt, &session);
    if(tokenizeResult!=ErrorCode::Success)
    {
        return tokenizeResult;
    }
    spdlog::info("[llama] streaming: tokenized {} tokens, waiting for inference lock", tokens.size());

    auto lockWaitStart=std::chrono::steady_clock::now();

    runtime.beginInference(request.model);

    // Use timed try-lock loop so we can call waitCallback periodically
    // while another request holds the lock.
    bool lockAcquired=false;
    while(!lockAcquired)
    {
        lockAcquired=runtime.getInferenceMutex().try_lock_for(std::chrono::milliseconds(500));
        if(!lockAcquired&&waitCallback)
        {
            waitCallback();
        }
    }
    std::lock_guard<std::timed_mutex> inferenceLock(runtime.getInferenceMutex(), std::adopt_lock);

    auto lockWaitMs=std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now()-lockWaitStart).count();
    if(lockWaitMs>100.0)
    {
        spdlog::warn("[llama] streaming inference lock acquired after {:.1f}ms wait", lockWaitMs);
    }

    spdlog::info("[llama] starting streaming inference for model '{}' ({} prompt tokens pre-tokenized)", request.model, tokens.size());
    std::chrono::steady_clock::time_point startTime=std::chrono::steady_clock::now();

    std::string resultText;
    int promptTokens=0;
    int completionTokens=0;
    double promptTimeMs=0.0;
    double generationTimeMs=0.0;

    ErrorCode code=runInferenceWithTokens(llamaModel, llamaCtx, request, *modelInfo,
        tokens, reasoningBudget, session.get(), resultText, promptTokens, completionTokens, promptTimeMs, generationTimeMs,
        contentOf(callback));

    std::chrono::steady_clock::time_point endTime=std::chrono::steady_clock::now();
    double totalTimeMs=std::chrono::duration<double, std::milli>(endTime-startTime).count();

    runtime.endInference(request.model);

    if(code!=ErrorCode::Success)
    {
        spdlog::error("[llama] streaming inference failed for model '{}' after {:.1f}ms (error={})",
            request.model, totalTimeMs, static_cast<int>(code));
        return code;
    }

    spdlog::info("[llama] streaming inference complete: prompt={} tokens ({:.1f}ms), gen={} tokens ({:.1f}ms), total={:.1f}ms",
        promptTokens, promptTimeMs, completionTokens, generationTimeMs, totalTimeMs);

    {
        std::optional<LoadedModel> state=runtime.getModelState(request.model);

        InferenceStats stats;
        stats.model=request.model;
        stats.variant=state?state->variant:"";
        stats.promptTokens=promptTokens;
        stats.completionTokens=completionTokens;
        stats.totalTimeMs=totalTimeMs;
        stats.promptTimeMs=promptTimeMs;
        stats.generationTimeMs=generationTimeMs;
        stats.tokensPerSecond=totalTimeMs>0.0?(completionTokens/(totalTimeMs/1000.0)):0.0;
        stats.promptTokensPerSecond=promptTimeMs>0.0?(promptTokens/(promptTimeMs/1000.0)):0.0;
        stats.generationTokensPerSecond=generationTimeMs>0.0?(completionTokens/(generationTimeMs/1000.0)):0.0;
        stats.timestamp=std::chrono::system_clock::now();
        TelemetryCollector::instance().recordInference(stats);
    }

    return code;
}

} // namespace arbiterAI
