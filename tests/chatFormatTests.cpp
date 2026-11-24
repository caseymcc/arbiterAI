#include <gtest/gtest.h>

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatFormat.h"
#include "arbiterAI/providers/reasoningBudget.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelRuntime.h"

#include <filesystem>
#include <fstream>

namespace arbiterAI
{

namespace
{

/// Load a GGUF as a throwaway model and hand back its llama_model, or nullptr
/// when the file isn't staged in model_cache/.
llama_model *loadProbeModel(const std::string &name, const std::string &file)
{
    if(!std::filesystem::exists("/models/"+file))
    {
        return nullptr;
    }

    nlohmann::json config={
        {"model", name},
        {"provider", "llama"},
        {"context_window", 4096},
        {"variants", nlohmann::json::array({{
            {"quantization", "Q4_K_M"},
            {"download", {{"url", ""}, {"sha256", ""}, {"filename", file}}}
        }})}
    };

    std::string error;
    if(!ModelManager::instance().addModelFromJson(config, error))
    {
        return nullptr;
    }
    if(ModelRuntime::instance().loadModel(name, "Q4_K_M", 4096)!=ErrorCode::Success)
    {
        return nullptr;
    }
    return ModelRuntime::instance().getLlamaModel(name);
}

} // namespace

/// These exercise common_chat against real GGUF chat templates — the point
/// being that neither model needs an api_format entry in its config for the
/// format to be identified correctly.
class ChatFormatTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ModelRuntime::reset();
        ArbiterAI::instance().initialize({"tests/config"});
    }

    void TearDown() override
    {
        ModelRuntime::instance().unloadModel(m_loaded);
        ModelRuntime::reset();
    }

    std::string m_loaded;
};

TEST_F(ChatFormatTest, RendersPromptWithTheModelsOwnTurnMarkup)
{
    m_loaded="chatformat-instruct";
    llama_model *model=loadProbeModel(m_loaded, "Qwen3VL-2B-Instruct-Q4_K_M.gguf");
    if(!model) GTEST_SKIP() << "Qwen3VL-2B-Instruct-Q4_K_M.gguf not staged in model_cache/";

    std::unique_ptr<ChatFormat> format=ChatFormat::create(model);
    ASSERT_NE(format, nullptr) << "no chat template detected";

    Message user;
    user.role="user";
    user.content="What is 2+2?";

    std::shared_ptr<ChatPrompt> prompt=format->apply({user}, {});
    ASSERT_NE(prompt, nullptr);

    EXPECT_NE(prompt->text().find("<|im_start|>"), std::string::npos)
        <<"prompt should carry the model's real turn markup";
    EXPECT_NE(prompt->text().find("What is 2+2?"), std::string::npos);
    EXPECT_EQ(prompt->formatName(), "peg-native");
}

TEST_F(ChatFormatTest, InstructModelReportsNoThinkingAndLeavesContentIntact)
{
    m_loaded="chatformat-instruct";
    llama_model *model=loadProbeModel(m_loaded, "Qwen3VL-2B-Instruct-Q4_K_M.gguf");
    if(!model) GTEST_SKIP() << "Qwen3VL-2B-Instruct-Q4_K_M.gguf not staged in model_cache/";

    std::unique_ptr<ChatFormat> format=ChatFormat::create(model);
    ASSERT_NE(format, nullptr);
    Message user;
    user.role="user";
    user.content="hi";
    std::shared_ptr<ChatPrompt> prompt=format->apply({user}, {});
    ASSERT_NE(prompt, nullptr);

    // The Instruct variant does not reason, so the template says so and a
    // <think> block is just text — splitting it would be wrong.
    EXPECT_FALSE(prompt->supportsThinking());

    ChatParseResult parsed=prompt->parse("The answer is 4.", false);
    EXPECT_EQ(parsed.content, "The answer is 4.");
    EXPECT_TRUE(parsed.reasoningContent.empty());
}

TEST_F(ChatFormatTest, ThinkingModelSplitsReasoningWithNoPerModelConfig)
{
    m_loaded="chatformat-thinking";
    llama_model *model=loadProbeModel(m_loaded, "Qwen3VL-2B-Thinking-Q4_K_M.gguf");
    if(!model) GTEST_SKIP() << "Qwen3VL-2B-Thinking-Q4_K_M.gguf not staged in model_cache/";

    std::unique_ptr<ChatFormat> format=ChatFormat::create(model);
    ASSERT_NE(format, nullptr);
    Message user;
    user.role="user";
    user.content="hi";
    std::shared_ptr<ChatPrompt> prompt=format->apply({user}, {});
    ASSERT_NE(prompt, nullptr);

    // Detected purely from the chat template — no api_format anywhere.
    EXPECT_TRUE(prompt->supportsThinking());

    ChatParseResult parsed=prompt->parse("<think>weighing it up</think>The answer is 4.", false);
    EXPECT_NE(parsed.reasoningContent.find("weighing it up"), std::string::npos)
        <<"reasoning: '"<<parsed.reasoningContent<<"' content: '"<<parsed.content<<"'";
    EXPECT_NE(parsed.content.find("The answer is 4."), std::string::npos);
    EXPECT_EQ(parsed.content.find("<think>"), std::string::npos)
        <<"the thinking block must not remain in content";
}

TEST_F(ChatFormatTest, PartialParseToleratesAnUnterminatedBlock)
{
    m_loaded="chatformat-thinking";
    llama_model *model=loadProbeModel(m_loaded, "Qwen3VL-2B-Thinking-Q4_K_M.gguf");
    if(!model) GTEST_SKIP() << "Qwen3VL-2B-Thinking-Q4_K_M.gguf not staged in model_cache/";

    std::unique_ptr<ChatFormat> format=ChatFormat::create(model);
    ASSERT_NE(format, nullptr);
    Message user;
    user.role="user";
    user.content="hi";
    std::shared_ptr<ChatPrompt> prompt=format->apply({user}, {});
    ASSERT_NE(prompt, nullptr);

    // Mid-stream the block hasn't closed yet; that must parse rather than throw,
    // and the partial thought must not surface as the answer.
    ChatParseResult parsed=prompt->parse("<think>still thinking", true);
    EXPECT_TRUE(parsed.content.empty())
        <<"partial content leaked: '"<<parsed.content<<"'";
}

TEST_F(ChatFormatTest, ParsesSeveralToolCallsInOneTurn)
{
    m_loaded="chatformat-thinking";
    llama_model *model=loadProbeModel(m_loaded, "Qwen3VL-2B-Thinking-Q4_K_M.gguf");
    if(!model) GTEST_SKIP() << "Qwen3VL-2B-Thinking-Q4_K_M.gguf not staged in model_cache/";

    std::unique_ptr<ChatFormat> format=ChatFormat::create(model);
    ASSERT_NE(format, nullptr);
    Message user;
    user.role="user";
    user.content="look around";

    ToolDefinition shell;
    shell.name="shell";
    shell.description="Run a shell command";
    shell.parametersSchema={{"type", "object"}, {"properties", {{"command", {{"type", "string"}}}}}, {"required", {"command"}}};
    ToolDefinition grep;
    grep.name="grep";
    grep.description="Search files";
    grep.parametersSchema={{"type", "object"}, {"properties", {{"pattern", {{"type", "string"}}}}}, {"required", {"pattern"}}};

    std::shared_ptr<ChatPrompt> prompt=format->apply({user}, {shell, grep});
    ASSERT_NE(prompt, nullptr);

    // Clients default to parallel tool calls; a second call must not make the
    // whole turn unparseable and leak the raw markup back as text.
    ChatParseResult parsed=prompt->parse(
        "<think>explore first</think>\n"
        "<tool_call>\n{\"name\": \"shell\", \"arguments\": {\"command\": \"ls\"}}\n</tool_call>\n"
        "<tool_call>\n{\"name\": \"grep\", \"arguments\": {\"pattern\": \"tripo\"}}\n</tool_call>", false);

    ASSERT_EQ(parsed.toolCalls.size(), 2u)<<"content: '"<<parsed.content<<"'";
    EXPECT_EQ(parsed.toolCalls[0].name, "shell");
    EXPECT_EQ(parsed.toolCalls[1].name, "grep");
    EXPECT_EQ(parsed.toolCalls[1].arguments.value("pattern", ""), "tripo");
    EXPECT_NE(parsed.reasoningContent.find("explore first"), std::string::npos);
    EXPECT_EQ(parsed.content.find("<tool_call>"), std::string::npos);
}

TEST(ChatFormatTemplate, ParsesSeveralXmlToolCallsAfterThinking)
{
    std::ifstream file("tests/data/chatTemplates/qwen3XmlTools.jinja");
    ASSERT_TRUE(file.is_open());
    std::string source((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    std::unique_ptr<ChatFormat> format=ChatFormat::fromTemplate(source);
    ASSERT_NE(format, nullptr);

    Message user;
    user.role="user";
    user.content="what exists for tripo?";

    ToolDefinition shell;
    shell.name="shell";
    shell.description="Run a shell command";
    shell.parametersSchema={{"type", "object"}, {"properties", {{"command", {{"type", "string"}}}}}, {"required", {"command"}}};
    ToolDefinition grep;
    grep.name="grep";
    grep.description="Search files";
    grep.parametersSchema={{"type", "object"}, {"properties", {
        {"pattern", {{"type", "string"}}}, {"path", {{"type", "string"}}}, {"limit", {{"type", "integer"}}}}},
        {"required", {"pattern"}}};

    std::shared_ptr<ChatPrompt> prompt=format->apply({user}, {shell, grep});
    ASSERT_NE(prompt, nullptr);

    // Output as the model produced it: the prompt already opened <think>, then
    // two calls in one turn (clients ask for parallel calls by default), the
    // second with its optional argument ahead of the required one.
    std::string output=
        "Let me explore the project structure to understand what exists.\n"
        "</think>\n\n"
        "<tool_call>\n<function=shell>\n<parameter=command>\nls -la /mnt/data/projects/vanGogh\n</parameter>\n</function>\n</tool_call>\n"
        "<tool_call>\n<function=grep>\n<parameter=path>\n/mnt/data/projects/vanGogh\n</parameter>\n"
        "<parameter=pattern>\ntripo|Tripo|TRIPO\n</parameter>\n<parameter=limit>\n30\n</parameter>\n</function>\n</tool_call>";

    ChatParseResult parsed=prompt->parse(output, false);

    ASSERT_EQ(parsed.toolCalls.size(), 2u)<<"content: '"<<parsed.content<<"'";
    EXPECT_EQ(parsed.toolCalls[0].name, "shell");
    EXPECT_EQ(parsed.toolCalls[1].name, "grep");
    EXPECT_EQ(parsed.toolCalls[1].arguments.value("pattern", ""), "tripo|Tripo|TRIPO");
    EXPECT_NE(parsed.reasoningContent.find("Let me explore"), std::string::npos);
    EXPECT_EQ(parsed.reasoningContent.find("<tool_call>"), std::string::npos);
    EXPECT_EQ(parsed.content.find("<tool_call>"), std::string::npos);
}

TEST(ChatFormatTemplate, ThinkingOffRepliesParseAsPlainContent)
{
    std::ifstream file("tests/data/chatTemplates/qwen3XmlTools.jinja");
    ASSERT_TRUE(file.is_open());
    std::string source((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    std::unique_ptr<ChatFormat> format=ChatFormat::fromTemplate(source);
    ASSERT_NE(format, nullptr);

    Message user;
    user.role="user";
    user.content="hi";

    // Both ways a budget of 0 closes the block: the template's own
    // enable_thinking=false, and the prefill for one that ignores it.
    for(bool enableThinking:{false, true})
    {
        std::shared_ptr<ChatPrompt> prompt=format->apply({user}, {}, enableThinking);
        ASSERT_NE(prompt, nullptr);

        std::string prefill=ReasoningBudget::prefillFor(prompt->text());
        EXPECT_EQ(prefill.empty(), !enableThinking);
        prompt->appendGenerationPrefix(prefill);

        std::string full=prompt->text()+prefill;
        const std::string expected="<|im_start|>assistant\n<think>\n\n</think>\n\n";
        ASSERT_GE(full.size(), expected.size());
        EXPECT_EQ(full.substr(full.size()-expected.size()), expected);

        for(bool partial:{true, false})
        {
            ChatParseResult parsed=prompt->parse("Hello there.", partial);
            EXPECT_EQ(parsed.content, "Hello there.")<<enableThinking;
            EXPECT_TRUE(parsed.reasoningContent.empty())<<parsed.reasoningContent;
        }
    }
}

TEST(ChatFormatTemplate, InjectedCloseSplitsReasoningFromTheAnswer)
{
    std::ifstream file("tests/data/chatTemplates/qwen3XmlTools.jinja");
    ASSERT_TRUE(file.is_open());
    std::string source((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    std::unique_ptr<ChatFormat> format=ChatFormat::fromTemplate(source);
    ASSERT_NE(format, nullptr);

    Message user;
    user.role="user";
    user.content="hi";
    std::shared_ptr<ChatPrompt> prompt=format->apply({user}, {});
    ASSERT_NE(prompt, nullptr);

    ChatParseResult parsed=prompt->parse("Cut off mid"+ReasoningBudget::closeText()+"Answer.", false);
    EXPECT_EQ(parsed.content, "Answer.");
    // the parser keeps the newline before the tag, as for a block the model closes
    EXPECT_EQ(parsed.reasoningContent, "Cut off mid\n");
}

TEST_F(ChatFormatTest, CreateReturnsNullForNoModel)
{
    EXPECT_EQ(ChatFormat::create(nullptr), nullptr);
}

} // namespace arbiterAI
