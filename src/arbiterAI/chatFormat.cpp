#include "arbiterAI/chatFormat.h"
#include "arbiterAI/chatBoundaryTemplates.h"

#include <chat.h>
#include <spdlog/spdlog.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <random>
#include <sstream>

namespace arbiterAI
{

namespace
{

/// Image parts are not passed: the multimodal path renders its own media markers.
std::vector<common_chat_msg> toCommonMessages(const std::vector<Message> &messages)
{
    std::vector<common_chat_msg> result;
    result.reserve(messages.size());

    for(const Message &message:messages)
    {
        common_chat_msg converted;
        converted.role=message.role;
        converted.content=message.content;

        if(message.toolCallId.has_value())
            converted.tool_call_id=message.toolCallId.value();
        if(message.name.has_value())
            converted.tool_name=message.name.value();
        if(message.toolCalls.has_value())
        {
            for(const ToolCall &call:message.toolCalls.value())
            {
                common_chat_tool_call convertedCall;
                convertedCall.id=call.id;
                convertedCall.name=call.name;
                convertedCall.arguments=call.arguments.is_string()
                    ?call.arguments.get<std::string>()
                    :call.arguments.dump();
                converted.tool_calls.push_back(std::move(convertedCall));
            }
        }
        result.push_back(std::move(converted));
    }
    return result;
}

/// The tool's parameters schema: parametersSchema, else one built from its parameters.
nlohmann::json toolParameters(const ToolDefinition &tool)
{
    if(!tool.parametersSchema.is_null())
        return tool.parametersSchema;

    nlohmann::json properties=nlohmann::json::object();
    nlohmann::json required=nlohmann::json::array();
    for(const ToolParameter &parameter:tool.parameters)
    {
        nlohmann::json property={{"type", parameter.type}};
        if(!parameter.description.empty())
            property["description"]=parameter.description;
        if(!parameter.schema.is_null())
            property.merge_patch(parameter.schema);
        properties[parameter.name]=property;
        if(parameter.required)
            required.push_back(parameter.name);
    }

    nlohmann::json schema={{"type", "object"}, {"properties", properties}};
    if(!required.empty())
        schema["required"]=required;
    return schema;
}

std::vector<common_chat_tool> toCommonTools(const std::vector<ToolDefinition> &tools)
{
    std::vector<common_chat_tool> result;
    result.reserve(tools.size());

    for(const ToolDefinition &tool:tools)
    {
        common_chat_tool converted;
        converted.name=tool.name;
        converted.description=tool.description;
        converted.parameters=toolParameters(tool).dump();
        result.push_back(std::move(converted));
    }
    return result;
}

/// tool_choice as OpenAI writes it: a mode, or {"type": "function", ...} naming one tool.
common_json toolChoiceJson(const std::string &toolChoice)
{
    if(toolChoice.empty())
        return "auto";
    if(toolChoice=="auto"||toolChoice=="none"||toolChoice=="required")
        return toolChoice;
    return {{"type", "function"}, {"function", {{"name", toolChoice}}}};
}

/// Some formats carry no tool call id (harmony among them), but clients match
/// a tool result to its call by id, so one is minted.
std::string generateToolCallId()
{
    static thread_local std::mt19937_64 rng{std::random_device{}()};

    std::ostringstream out;
    out<<"call_"<<std::hex<<std::setw(16)<<std::setfill('0')<<rng();
    return out.str();
}

/// Length of the longest suffix of \p text that is a proper prefix of \p stop.
size_t stopPrefixLength(const std::string &text, const std::string &stop)
{
    for(size_t length=std::min(text.size(), stop.size()-1); length>0; --length)
    {
        if(text.compare(text.size()-length, length, stop, 0, length)==0)
            return length;
    }
    return 0;
}

PromptCheckpointPlan renderedCheckpoints(const ChatInputs &inputs, const std::string &source,
    const std::string &prompt, const std::vector<common_chat_msg> &messages,
    const std::vector<common_chat_tool> &tools)
{
    PromptCheckpointPlan plan;
    std::string metadataError;
    if(!checkMessageCheckpoints(inputs.messages, metadataError))
    {
        plan.skipped.push_back(metadataError);
        return plan;
    }
    size_t systemEnd=0;
    while(systemEnd<inputs.messages.size()&&inputs.messages[systemEnd].role=="system")
        ++systemEnd;
    for(size_t i=0; i+1<inputs.messages.size(); ++i)
    {
        bool initialSystem=systemEnd>0&&i==systemEnd-1;
        if(initialSystem||inputs.messages[i].cacheCheckpoint)
            plan.endpoints.push_back({i, 0, initialSystem, inputs.messages[i].cacheCheckpoint});
    }
    if(plan.endpoints.empty())
        return plan;
    auto skip=[&](const std::string &reason)
    {
        for(const PromptCheckpoint &endpoint:plan.endpoints)
            plan.skipped.push_back("messages["+std::to_string(endpoint.messageIndex)
                +"]: checkpoint skipped: "+reason);
        plan.endpoints.clear();
        return plan;
    };
    bool simple=source==boundaryTemplates::SimpleChatML;
    bool qwen25=source==boundaryTemplates::Qwen25;
    bool qwen=qwen25||source==boundaryTemplates::Qwen35||source==boundaryTemplates::Qwen3;
    // Qwen4 opens with a system turn of its own (the reasoning effort and the tools) and writes every message,
    // tool results included, as a turn. It may sort a run of tool results, so only the run's end is a boundary.
    bool qwen4=source==boundaryTemplates::Qwen4;
    if(!simple&&!qwen&&!qwen4)
        return skip("template source has no audited message mapping");

    auto ambiguous=[](const std::string &text)
    {
        return text.find("<|im_start|>")!=std::string::npos
            ||text.find("<|im_end|>")!=std::string::npos;
    };
    // Inspect every rendered field, including tool names/arguments and schemas.
    // Content has already been sanitized on the provider path.
    for(const common_chat_msg &message:messages)
    {
        if(ambiguous(message.role)||ambiguous(message.content)||ambiguous(message.tool_name)
            ||ambiguous(message.tool_call_id))
            return skip("ambiguous message delimiter");
        for(const common_chat_tool_call &call:message.tool_calls)
            if(ambiguous(call.name)||ambiguous(call.id)||ambiguous(call.arguments))
                return skip("ambiguous tool-call delimiter");
    }
    for(const common_chat_tool &tool:tools)
        if(ambiguous(tool.name)||ambiguous(tool.description)||ambiguous(tool.parameters))
            return skip("ambiguous tool-definition delimiter");
    for(const Message &message:inputs.messages)
    {
        if(!message.parts.empty())
            return skip("content parts are outside text message mapping");
        if(message.role!="system"&&message.role!="user"&&message.role!="assistant"&&message.role!="tool")
            return skip("unsupported message role");
    }

    size_t at=0;
    auto consume=[&](const std::string &role)
    {
        std::string start="<|im_start|>"+role;
        if(prompt.compare(at, start.size(), start)!=0)
            return false;
        size_t body=at+start.size();
        if(body>=prompt.size()||prompt[body]!='\n')
            return false;
        size_t end=prompt.find("<|im_end|>\n", body);
        size_t nested=prompt.find("<|im_start|>", body);
        if(end==std::string::npos||(nested!=std::string::npos&&nested<end))
            return false;
        at=end+std::string("<|im_end|>\n").size();
        return true;
    };
    std::vector<size_t> offsets(inputs.messages.size(), 0);
    size_t begin=0;
    bool firstSystem=!inputs.messages.empty()&&inputs.messages[0].role=="system";
    if(qwen&&(firstSystem||!tools.empty()||qwen25))
    {
        if(!consume("system"))
            return skip("rendered system prologue does not match audited structure");
        if(firstSystem)
        {
            offsets[0]=at;
            begin=1;
        }
    }
    if(qwen4&&!consume("system"))
        return skip("rendered system prologue does not match audited structure");
    for(size_t i=begin; i<inputs.messages.size(); ++i)
    {
        size_t last=i;
        std::string role=inputs.messages[i].role;
        if(qwen4&&role=="tool")
        {
            while(last+1<inputs.messages.size()&&inputs.messages[last+1].role=="tool")
            {
                if(!consume(role))
                    return skip("rendered message order does not match audited structure");
                ++last;
            }
        }
        if(qwen&&role=="tool")
        {
            role="user";
            while(last+1<inputs.messages.size()&&inputs.messages[last+1].role=="tool")
                ++last;
        }
        if(!consume(role))
            return skip("rendered message order does not match audited structure");
        offsets[last]=at;
        i=last;
    }
    std::string tail=prompt.substr(at);
    if(tail!="<|im_start|>assistant\n"&&tail!="<|im_start|>assistant\n<think>\n"
        &&tail!="<|im_start|>assistant\n<think>\n\n</think>\n\n"
        &&!(qwen4&&(tail=="<|im_start|>assistant\n<think>"||tail=="<|im_start|>assistant\n<think></think>")))
        return skip("unsupported generation header");

    std::vector<PromptCheckpoint> mapped;
    for(PromptCheckpoint endpoint:plan.endpoints)
    {
        endpoint.offset=offsets[endpoint.messageIndex];
        if(endpoint.offset==0)
            plan.skipped.push_back("messages["+std::to_string(endpoint.messageIndex)
                +"]: checkpoint skipped: message is internal to a grouped tool turn");
        else
            mapped.push_back(endpoint);
    }
    plan.endpoints=std::move(mapped);
    return plan;
}

} // namespace

PromptCheckpointPlan resolveCheckpointTokens(const PromptCheckpointPlan &rendered,
    const std::string &prompt, const std::vector<std::string> &pieces,
    size_t automaticLeadingTokens, size_t automaticTrailingTokens)
{
    PromptCheckpointPlan result=rendered;
    result.endpoints.clear();
    size_t bytes=0;
    bool exact=true;
    std::vector<size_t> ends;
    ends.reserve(pieces.size());
    if(automaticLeadingTokens>pieces.size()
        ||automaticTrailingTokens>pieces.size()-automaticLeadingTokens)
        exact=false;
    size_t last=exact?pieces.size()-automaticTrailingTokens:0;
    for(size_t i=automaticLeadingTokens; i<last; ++i)
    {
        const std::string &piece=pieces[i];
        if(piece.empty()||prompt.compare(bytes, piece.size(), piece)!=0)
        {
            exact=false;
            break;
        }
        bytes+=piece.size();
        ends.push_back(bytes);
    }
    exact=exact&&bytes==prompt.size();
    for(PromptCheckpoint endpoint:rendered.endpoints)
    {
        auto end=std::lower_bound(ends.begin(), ends.end(), endpoint.offset);
        size_t tokens=static_cast<size_t>(end-ends.begin())+1+automaticLeadingTokens;
        if(!exact||endpoint.offset==0||endpoint.offset>=prompt.size()
            ||end==ends.end()||*end!=endpoint.offset||tokens>=pieces.size())
        {
            result.skipped.push_back("messages["+std::to_string(endpoint.messageIndex)
                +"]: checkpoint skipped: "+(!exact?"token pieces do not round-trip the rendered prompt"
                    :"message end is not an exact nonterminal token boundary"));
            continue;
        }
        endpoint.offset=tokens;
        if(!result.endpoints.empty()&&result.endpoints.back().offset==endpoint.offset)
        {
            result.endpoints.back().initialSystem|=endpoint.initialSystem;
            result.endpoints.back().explicitHint|=endpoint.explicitHint;
        }
        else
            result.endpoints.push_back(endpoint);
    }
    return result;
}

// ── ChatSession ───────────────────────────────────────────────

ChatSession::ChatSession()=default;

ChatSession::~ChatSession()=default;

const std::string &ChatSession::generationPrompt() const
{
    return m_session->generation_prompt();
}

const std::string &ChatSession::thinkingStartTag() const
{
    return m_session->thinking_start_tag();
}

const std::vector<std::string> &ChatSession::thinkingEndTags() const
{
    return m_session->thinking_end_tags();
}

bool ChatSession::generationPromptOpensReasoning() const
{
    auto count=[this](const std::string &tag)
    {
        size_t found=0;
        for(size_t at=generationPrompt().find(tag); !tag.empty()&&at!=std::string::npos; at=generationPrompt().find(tag, at+tag.size()))
            ++found;
        return found;
    };

    size_t closes=0;
    for(const std::string &tag:thinkingEndTags())
        closes+=count(tag);
    return supportsThinking()&&count(thinkingStartTag())>closes;
}

const std::vector<std::string> &ChatSession::additionalStops() const
{
    return m_session->additional_stops();
}

const std::string &ChatSession::grammar() const
{
    return m_session->grammar().empty()?m_userGrammar:m_session->grammar();
}

std::string ChatSession::formatName() const
{
    return common_chat_format_name(m_session->format());
}

void ChatSession::applySampling(common_params_sampling &sampling) const
{
    // The template turns tools and schemas into its grammar; a raw grammar is
    // the request's own and constrains the reply as written.
    if(!m_userGrammar.empty())
        sampling.grammar={COMMON_GRAMMAR_TYPE_USER, m_userGrammar};
    m_session->apply_sampling(sampling);
}

std::vector<ChatDelta> ChatSession::feed(const std::string &piece, llama_token token)
{
    if(m_finished||m_stopped||piece.empty())
        return {};

    m_heldText+=piece;
    m_heldTokens.push_back(token);
    m_heldTokens.resize(m_heldText.size(), LLAMA_TOKEN_NULL);

    size_t stop=std::string::npos;
    for(const std::string &text:m_stops)
        stop=std::min(stop, m_heldText.find(text));
    if(stop!=std::string::npos)
    {
        m_stopped=true;
        m_heldText.resize(stop);
        m_heldTokens.resize(stop);
        return release(stop, true);
    }

    size_t length=m_heldText.size();
    for(const std::string &text:m_stops)
        length=std::min(length, m_heldText.size()-stopPrefixLength(m_heldText, text));
    return release(length, true);
}

std::vector<ChatDelta> ChatSession::finish()
{
    if(m_finished)
        return {};
    m_finished=true;
    return release(m_heldText.size(), false);
}

std::vector<ChatDelta> ChatSession::release(size_t length, bool partial)
{
    std::vector<ChatDelta> deltas;
    if(length==0&&partial)
        return deltas;

    common_chat_input chunk;
    chunk.text=m_heldText.substr(0, length);
    chunk.tokens.assign(m_heldTokens.begin(), m_heldTokens.begin()+length);
    m_heldText.erase(0, length);
    m_heldTokens.erase(m_heldTokens.begin(), m_heldTokens.begin()+length);

    if(m_failed)
    {
        // The parser gave up earlier: the rest of the reply is passed on as content.
        m_unparsed+=chunk.text;
        if(!chunk.text.empty())
            deltas.push_back(ChatDelta{chunk.text});
        return deltas;
    }

    common_chat_msg previous=m_session->msg();
    previous.set_tool_call_ids(m_toolCallIds, generateToolCallId);

    common_chat_msg current;
    std::vector<common_chat_msg_diff> diffs;
    try
    {
        current=partial?m_session->feed(chunk):m_session->finish(chunk);
        current.set_tool_call_ids(m_toolCallIds, generateToolCallId);
        diffs=common_chat_msg_diff::compute_diffs(previous, current);
    }
    catch(const std::exception &e)
    {
        // Better an unsplit reply than a lost one.
        spdlog::warn("[chat] failed to parse the model's output ({}); passing the rest on as content", e.what());
        m_failed=true;
        m_unparsed=chunk.text;
        if(!chunk.text.empty())
            deltas.push_back(ChatDelta{chunk.text});
        return deltas;
    }

    // A tool call is announced (id and name) once its name is complete: when
    // its arguments start, another part of the reply follows, or the reply ends.
    auto announcePending=[&](size_t except)
    {
        for(size_t i=0; i<current.tool_calls.size(); ++i)
        {
            if(i==except||m_announcedToolCalls.count(i)||current.tool_calls[i].name.empty())
                continue;
            ChatDelta header;
            header.toolCallIndex=i;
            header.toolCallId=current.tool_calls[i].id;
            header.toolCallName=current.tool_calls[i].name;
            deltas.push_back(std::move(header));
            m_announcedToolCalls.insert(i);
        }
    };

    for(common_chat_msg_diff &diff:diffs)
    {
        if(diff.tool_call_index==std::string::npos)
        {
            announcePending(std::string::npos);
            ChatDelta delta;
            delta.content=std::move(diff.content_delta);
            delta.reasoningContent=std::move(diff.reasoning_content_delta);
            deltas.push_back(std::move(delta));
            continue;
        }

        size_t index=diff.tool_call_index;
        announcePending(index);
        if(diff.tool_call_delta.arguments.empty()&&(partial||m_announcedToolCalls.count(index)))
            continue;

        ChatDelta delta;
        delta.toolCallIndex=index;
        delta.toolCallArguments=std::move(diff.tool_call_delta.arguments);
        if(!m_announcedToolCalls.count(index))
        {
            delta.toolCallId=current.tool_calls[index].id;
            delta.toolCallName=current.tool_calls[index].name;
            m_announcedToolCalls.insert(index);
        }
        deltas.push_back(std::move(delta));
    }

    if(!partial)
        announcePending(std::string::npos);
    return deltas;
}

ChatParseResult ChatSession::result() const
{
    common_chat_msg message=m_session->msg();
    std::vector<std::string> ids=m_toolCallIds;
    message.set_tool_call_ids(ids, generateToolCallId);

    ChatParseResult result;
    result.content=message.content+m_unparsed;
    result.reasoningContent=message.reasoning_content;

    for(const common_chat_tool_call &call:message.tool_calls)
    {
        ToolCall converted;
        converted.id=call.id;
        converted.name=call.name;
        converted.arguments=nlohmann::json::parse(call.arguments, nullptr, false);
        if(converted.arguments.is_discarded())
            converted.arguments=call.arguments;
        result.toolCalls.push_back(std::move(converted));
    }
    return result;
}

// ── ChatFormat ────────────────────────────────────────────────

void ChatFormat::TemplatesDeleter::operator()(common_chat_templates *templates) const
{
    common_chat_templates_free(templates);
}

ChatFormat::ChatFormat()=default;

ChatFormat::~ChatFormat()=default;

std::unique_ptr<ChatFormat> ChatFormat::create(const llama_model *model, const std::string &chatTemplate,
    std::string &error)
{
    if(!model)
    {
        error="no model";
        return nullptr;
    }

    std::unique_ptr<ChatFormat> format(new ChatFormat());
    try
    {
        format->m_templates.reset(common_chat_templates_init(model, chatTemplate).release());
    }
    catch(const std::exception &e)
    {
        error=std::string("the chat template does not compile: ")+e.what();
        return nullptr;
    }
    format->m_vocab=llama_model_get_vocab(model);
    return format;
}

std::unique_ptr<ChatFormat> ChatFormat::fromTemplate(const std::string &chatTemplate, std::string &error,
    const std::string &bosToken, const std::string &eosToken)
{
    if(chatTemplate.empty())
    {
        error="no chat template";
        return nullptr;
    }

    std::unique_ptr<ChatFormat> format(new ChatFormat());
    try
    {
        format->m_templates.reset(common_chat_templates_init(nullptr, chatTemplate, bosToken, eosToken).release());
    }
    catch(const std::exception &e)
    {
        error=std::string("the chat template does not compile: ")+e.what();
        return nullptr;
    }
    return format;
}

bool ChatFormat::explicitTemplate() const
{
    return common_chat_templates_was_explicit(m_templates.get());
}

bool ChatFormat::supportsThinkingControl(const ChatInputs &inputs, std::string &error) const
{
    if(!explicitTemplate()||!common_chat_templates_support_enable_thinking(m_templates.get()))
    {
        error="chat_template_kwargs.enable_thinking is unsupported: the loaded template has no verified thinking switch";
        return false;
    }
    ChatInputs thinking=inputs;
    thinking.enableThinking=true;
    std::unique_ptr<ChatSession> session=start(thinking, error);
    if(!session)
        return false;
    if(session->thinkingStartTag().empty()||session->thinkingEndTags().empty()
        ||std::any_of(session->thinkingEndTags().begin(), session->thinkingEndTags().end(),
            [](const std::string &tag) { return tag.empty(); }))
    {
        error="chat_template_kwargs.enable_thinking is unsupported: the loaded template has no usable reasoning sampler tags";
        return false;
    }
    return true;
}

std::string ChatFormat::source() const
{
    return common_chat_templates_source(m_templates.get());
}

std::unique_ptr<ChatSession> ChatFormat::start(const ChatInputs &inputs, std::string &error) const
{
    common_chat_templates_inputs templateInputs;
    templateInputs.messages=toCommonMessages(inputs.messages);
    templateInputs.tools=toCommonTools(inputs.tools);
    templateInputs.parallel_tool_calls=inputs.parallelToolCalls;
    templateInputs.reasoning_format=COMMON_REASONING_FORMAT_DEEPSEEK;
    templateInputs.enable_thinking=inputs.enableThinking;
    templateInputs.grammar=inputs.grammar;

    if(!inputs.jsonSchema.empty())
    {
        nlohmann::json schema=nlohmann::json::parse(inputs.jsonSchema, nullptr, false);
        if(schema.is_discarded())
        {
            error="the JSON schema is not JSON";
            return nullptr;
        }
        if(schema.is_object()&&schema.empty())
            schema["type"]="object";
        templateInputs.json_schema=schema.dump();
    }
    if(!templateInputs.json_schema.empty()&&!inputs.grammar.empty())
    {
        error="a JSON schema and a grammar cannot be used together";
        return nullptr;
    }

    std::unique_ptr<ChatSession> session(new ChatSession());
    try
    {
        templateInputs.tool_choice=common_chat_tool_choice_parse_oaicompat(toolChoiceJson(inputs.toolChoice),
            templateInputs.tools);
        if(!templateInputs.tools.empty()&&!templateInputs.tool_choice.is_none()
            &&(!templateInputs.grammar.empty()||!templateInputs.json_schema.empty()))
        {
            error="a grammar or a JSON schema cannot be used with tools";
            return nullptr;
        }
        // The template would still show the tools, and the model call one in
        // plain text; tool_choice none means it calls none.
        if(templateInputs.tool_choice.is_none())
            templateInputs.tools.clear();

        // The jinja environment is not ours and promises no re-entrancy.
        std::lock_guard<std::mutex> lock(m_startMutex);
        session->m_session=std::make_unique<common_chat_session>(m_templates.get(), m_vocab, templateInputs);
    }
    catch(const std::exception &e)
    {
        error=std::string("the chat template could not be applied: ")+e.what();
        return nullptr;
    }

    session->m_prompt=session->m_session->prompt().str();
    auto boundaryStart=std::chrono::steady_clock::now();
    // llama-common selects tool_use only when effective tools are nonempty.
    std::string selectedSource=templateInputs.tools.empty()?""
        :common_chat_templates_source(m_templates.get(), "tool_use");
    if(selectedSource.empty())
        selectedSource=source();
    session->m_checkpoints=renderedCheckpoints(inputs, selectedSource, session->m_prompt,
        templateInputs.messages, templateInputs.tools);
    session->m_checkpoints.preparationMs=std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now()-boundaryStart).count();
    session->m_userGrammar=inputs.grammar;
    session->m_stops=inputs.stop;
    for(const std::string &stop:session->additionalStops())
        session->m_stops.push_back(stop);
    session->m_stops.erase(std::remove(session->m_stops.begin(), session->m_stops.end(), std::string()),
        session->m_stops.end());
    return session;
}

} // namespace arbiterAI
