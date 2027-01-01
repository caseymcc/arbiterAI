#ifndef _arbiterAI_chatFormat_h_
#define _arbiterAI_chatFormat_h_

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/promptCheckpoint.h"

#include <llama.h>

#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

struct common_chat_templates;
struct common_params_sampling;
class common_chat_session;

namespace arbiterAI
{

/// A reply split into its parts.
struct ChatParseResult {
    std::string content;
    std::string reasoningContent;
    std::vector<ToolCall> toolCalls;
};

/// One streamed change of the reply, in the shape of an OpenAI delta.  A tool
/// call's first delta carries its id and name, the later ones only fragments
/// of its arguments' JSON text.
struct ChatDelta {
    std::string content;
    std::string reasoningContent;
    std::optional<size_t> toolCallIndex;
    std::string toolCallId;
    std::string toolCallName;
    std::string toolCallArguments;

    bool empty() const { return content.empty()&&reasoningContent.empty()&&!toolCallIndex.has_value(); }
};

/// What a request gives the template besides its messages.
struct ChatInputs {
    std::vector<Message> messages;
    std::vector<ToolDefinition> tools;
    /// "auto", "none", "required" or the name of the one tool to call
    std::string toolChoice="auto";
    bool parallelToolCalls=false;
    /// a JSON schema the reply must follow, as JSON text; "{}" is any object
    std::string jsonSchema;
    /// a GBNF grammar the reply must follow
    std::string grammar;
    bool enableThinking=true;
    /// strings that end the reply, besides the template's own
    std::vector<std::string> stop;
};

/**
 * @class ChatSession
 * @brief One request's rendered prompt and the incremental parser of its reply.
 *
 * Wraps llama.cpp's common_chat_session: the prompt, the parser and the
 * sampling constraints (grammar, lazy triggers, the thinking tags) all come
 * from the same application of the template, so they travel together from
 * tokenization to the last token.
 */
class ChatSession {
public:
    ~ChatSession();

    ChatSession(const ChatSession &)=delete;
    ChatSession &operator=(const ChatSession &)=delete;

    /// The rendered prompt to tokenize.
    const std::string &prompt() const { return m_prompt; }
    /// Audited message ends in rendered bytes; tokenizePrompt resolves these
    /// against the complete tokenization before handing a plan to the engine.
    const PromptCheckpointPlan &checkpoints() const { return m_checkpoints; }

    /// The start of the assistant turn the prompt ends with (Qwen3 with
    /// thinking off closes an empty <think></think> here).
    const std::string &generationPrompt() const;

    /// The tags around the reasoning; the end tags are empty when the template
    /// has no reasoning.
    const std::string &thinkingStartTag() const;
    const std::vector<std::string> &thinkingEndTags() const;
    bool supportsThinking() const { return !thinkingEndTags().empty(); }

    /// Whether the generation prompt leaves a reasoning block open: it has more
    /// start tags than end tags, so the reply starts inside the block.
    bool generationPromptOpensReasoning() const;

    /// Stop strings the template declares beyond the vocab's end-of-generation tokens.
    const std::vector<std::string> &additionalStops() const;

    /// The grammar the reply is constrained by (tool calls, a JSON schema or a
    /// GBNF grammar), empty when it is free.
    const std::string &grammar() const;

    /// The parser's format, for logging.
    std::string formatName() const;

    /// Puts the grammar, its lazy triggers, the preserved tokens and the
    /// generation prompt on llama.cpp's sampling parameters.
    void applySampling(common_params_sampling &sampling) const;

    /// Feeds the next generated piece and returns what it changed.  \p token
    /// is the piece's token, LLAMA_TOKEN_NULL for text that has none; formats
    /// marked by special tokens (gpt-oss) only match the real tokens.  Text
    /// that may be the start of a stop string is held back until the next
    /// piece tells (the parser holds back a split UTF-8 character itself).
    std::vector<ChatDelta> feed(const std::string &piece, llama_token token=LLAMA_TOKEN_NULL);

    /// Whether a stop string (the request's or the template's) has ended the
    /// reply; the stop string and what follows it are not part of the reply,
    /// and later pieces are ignored.
    bool stopped() const { return m_stopped; }

    /// Parses the whole reply as complete, held-back text included, and
    /// returns what that changed.  Feeding or finishing after that changes nothing.
    std::vector<ChatDelta> finish();

    /// The reply parsed so far, tool calls with their ids.
    ChatParseResult result() const;

private:
    friend class ChatFormat;
    ChatSession();

    /// Parses the first \p length bytes of the held-back text as the next part of the reply.
    std::vector<ChatDelta> release(size_t length, bool partial);

    std::unique_ptr<common_chat_session> m_session;
    std::string m_prompt;
    PromptCheckpointPlan m_checkpoints;
    std::string m_userGrammar;
    std::vector<std::string> m_stops;
    /// generated text not parsed yet, with the token of each piece on its first byte
    std::string m_heldText;
    std::vector<llama_token> m_heldTokens;
    bool m_stopped=false;
    /// the reply after the parser failed, passed on as content
    std::string m_unparsed;
    std::vector<std::string> m_toolCallIds;
    std::set<size_t> m_announcedToolCalls;
    bool m_failed=false;
    bool m_finished=false;
};

/**
 * @class ChatFormat
 * @brief A loaded model's chat template: renders prompts and parses replies.
 *
 * Models mark reasoning and tool calls in their own way: harmony channels for
 * gpt-oss, <think> tags for Qwen3 and the DeepSeek-R1 distills, and others.
 * The format is derived from the model's own jinja template (the GGUF's
 * tokenizer.chat_template, or the config's chat_template) through llama.cpp's
 * common_chat, so a new model works without a parser of ours.
 *
 * llama-common has no stable API, so it is confined to chatFormat.cpp: none of
 * its types appear here but as forward declarations.
 *
 * One ChatFormat per loaded model, shared by its requests; start() is
 * serialised, so callers on different threads are safe.
 */
class ChatFormat {
public:
    /// The template of \p model: \p chatTemplate when it is not empty, else
    /// the GGUF's, else ChatML.  nullptr, with \p error, when the template
    /// does not compile.
    static std::unique_ptr<ChatFormat> create(const llama_model *model, const std::string &chatTemplate,
        std::string &error);

    /// A template on its own, with no model: no vocab, so special tokens are
    /// matched as text.  For tests and for checking a config's chat_template.
    static std::unique_ptr<ChatFormat> fromTemplate(const std::string &chatTemplate, std::string &error,
        const std::string &bosToken="", const std::string &eosToken="");

    ~ChatFormat();

    ChatFormat(const ChatFormat &)=delete;
    ChatFormat &operator=(const ChatFormat &)=delete;

    /// Renders \p inputs into a session.  nullptr, with \p error, when the
    /// template refuses them (an unknown tool_choice, tools with a grammar).
    std::unique_ptr<ChatSession> start(const ChatInputs &inputs, std::string &error) const;

    /// Whether the template came from the GGUF or the config rather than the
    /// ChatML fallback.
    bool explicitTemplate() const;

    /// Positive evidence that both the template switch and budget sampler work.
    bool supportsThinkingControl(const ChatInputs &inputs, std::string &error) const;

    /// The template's source text.
    std::string source() const;

private:
    friend struct SchedulingTestAccess;
    ChatFormat();

    struct TemplatesDeleter {
        void operator()(common_chat_templates *templates) const;
    };

    std::unique_ptr<common_chat_templates, TemplatesDeleter> m_templates;
    const llama_vocab *m_vocab=nullptr;
    mutable std::mutex m_startMutex;
};

} // namespace arbiterAI

#endif//_arbiterAI_chatFormat_h_
