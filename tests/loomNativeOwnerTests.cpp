#include <gtest/gtest.h>
#include "configTestSupport.h"
#include "loomVisionTestSupport.h"
#include "loomEmbeddingQualification.h"
#include "loomRecognitionQualification.h"
#include "loomSynthesisQualification.h"
#include "loomImageQualification.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/providers/loom.h"
#include "arbiterAI/providers/loomController.h"
#include <adapter.h>
#include "arbiterAI/providers/loomOwner.h"

#include <cmath>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

TEST(LoomNativeEmbeddingQualification, DISABLED_PreparedFacadeEmbeddings)
{
    const char *package=std::getenv("ARBITERAI_LOOM_OWNER_PACKAGE");
    const char *nativeReference=std::getenv("ARBITERAI_LOOM_OWNER_REFERENCE");
    const char *publisherReference=std::getenv("ARBITERAI_LOOM_EMBEDDING_REFERENCE");
    ASSERT_NE(package, nullptr)<<"Set ARBITERAI_LOOM_OWNER_PACKAGE";
    ASSERT_NE(nativeReference, nullptr)<<"Set ARBITERAI_LOOM_OWNER_REFERENCE";
    ASSERT_NE(publisherReference, nullptr)<<"Set ARBITERAI_LOOM_EMBEDDING_REFERENCE";
    struct sock_filter filter[]={
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_connect, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execve, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execveat, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    };
    struct sock_fprog program={sizeof(filter) / sizeof(filter[0]), filter};
    ASSERT_EQ(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program), 0);
    arbiterAI::ArbiterAI ai;
    ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), arbiterAI::ErrorCode::Success);
    EXPECT_NO_THROW(arbiterAI::test::qualifyLoomEmbeddings(ai, package, nativeReference, publisherReference));
    EXPECT_EQ(ai.shutdown(), arbiterAI::ErrorCode::Success);
}

// Explicit opt-in only: it changes this process's syscall policy permanently.
// Run this suite alone under the hardware lock. Missing assets fail, never skip.
TEST(LoomNativeOwnerQualification, DISABLED_PreparedEmbeddingRetires)
{
    const char *package=std::getenv("ARBITERAI_LOOM_OWNER_PACKAGE");
    const char *reference=std::getenv("ARBITERAI_LOOM_OWNER_REFERENCE");
    ASSERT_NE(package, nullptr) << "Set ARBITERAI_LOOM_OWNER_PACKAGE to the prepared Qwen package directory";
    ASSERT_NE(reference, nullptr) << "Set ARBITERAI_LOOM_OWNER_REFERENCE to the step-1 native reference JSON";
    std::ifstream referenceFile(reference);
    ASSERT_TRUE(referenceFile.good());
    const nlohmann::json expected=nlohmann::json::parse(referenceFile);
    ASSERT_EQ(expected.at("data").size(), 3u);
    struct sock_filter filter[]={
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_connect, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execve, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execveat, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    };
    struct sock_fprog program={sizeof(filter) / sizeof(filter[0]), filter};
    ASSERT_EQ(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program), 0);

    arbiterAI::LoomOptions options;
    options.packagePath=package;
    options.device="xdna://0?columns=8";
    options.bounds={128, 1, 1, 1, 4, 2048, 2048};
    const std::string declaration=nlohmann::json{
        {"name", "owner"}, {"model", {
            {"path", "model.json"}, {"preset", "embedding"},
            {"service", "embed"}, {"variant", "bfp16ebs8"}, {"programs", "source"}}},
        {"definition", {{"kind", "embedding"}, {"pending_requests", 1}}}
    }.dump();
    for(int residency=0; residency < 2; ++residency)
    {
        arbiterAI::detail::LoomOwner owner(options.bounds,
            arbiterAI::detail::makeLoomNativeBackend(options, declaration));
        const arbiterAI::detail::LoomResult prepared=owner.ready();
        ASSERT_EQ(prepared.code, arbiterAI::ErrorCode::Success) << prepared.diagnostic;
        const std::string request=R"({"model":"owner","input":["A small embedding model for document retrieval.","The library is open on Saturday.","Bonjour, le monde."],"dimensions":1024,"encoding_format":"float"})";
        for(int iteration=0; iteration < 2; ++iteration)
        {
            std::string bytes;
            const arbiterAI::detail::LoomResult result=owner.submit(request,
                [&bytes](const std::string &chunk) { bytes+=chunk; }).get();
            ASSERT_EQ(result.code, arbiterAI::ErrorCode::Success) << result.diagnostic;
            ASSERT_FALSE(bytes.empty());
            const nlohmann::json actual=nlohmann::json::parse(bytes);
            ASSERT_EQ(actual.at("data").size(), 3u);
            EXPECT_EQ(actual.at("usage").at("prompt_tokens"), 23);
            for(size_t row=0; row < 3; ++row)
            {
                EXPECT_EQ(actual.at("data").at(row).at("index"), row);
                const std::vector<double> values=actual.at("data").at(row).at("embedding");
                const std::vector<double> target=expected.at("data").at(row).at("embedding");
                ASSERT_EQ(values.size(), 1024u);
                ASSERT_EQ(target.size(), values.size());
                double norm=0;
                double maximumError=0;
                for(size_t column=0; column < values.size(); ++column)
                {
                    norm+=values[column] * values[column];
                    maximumError=std::max(maximumError, std::abs(values[column] - target[column]));
                }
                EXPECT_NEAR(std::sqrt(norm), 1.0, 2e-6);
                EXPECT_LE(maximumError, 2e-6) << "row " << row;
            }
        }
        ASSERT_TRUE(owner.snapshot().memory.managedPeakBytes.has_value());
        EXPECT_GT(*owner.snapshot().memory.managedPeakBytes, 0u);
        EXPECT_LE(*owner.snapshot().memory.managedPeakBytes, uint64_t{2048} * 1024 * 1024);
        EXPECT_EQ(owner.snapshot().memory.elasticBacking, std::optional<bool>{false});
        std::cout << "native XDNA fixed managed backing peak at owner turns: "
            << *owner.snapshot().memory.managedPeakBytes << " bytes\n";
        EXPECT_EQ(owner.close().code, arbiterAI::ErrorCode::Success);
        EXPECT_TRUE(owner.snapshot().retired);
        EXPECT_EQ(owner.snapshot().inputBytes, 0u);
    }
}


TEST(LoomNativeLifecycleQualification, DISABLED_PreparedFacadeLoadUnloadAndCancelledPreparation)
{
    const char *package=std::getenv("ARBITERAI_LOOM_OWNER_PACKAGE");
    ASSERT_NE(package, nullptr)<<"Set ARBITERAI_LOOM_OWNER_PACKAGE to the prepared Qwen embedding package";
    arbiterAI::ModelInfo model;
    model.model="loom-native-lifecycle";
    model.provider="loom";
    model.mode="embedding";
    arbiterAI::LoomOptions options;
    options.packagePath=package;
    options.cardPath="model.json";
    options.service="embed";
    options.preset="embedding";
    options.variant="bfp16ebs8";
    options.programs="source";
    options.device="xdna://0?columns=8";
    options.bounds={128, 1, 1, 1, 4, 2048, 2048};
    model.loomOptions=options;
    std::string declaration;
    const arbiterAI::detail::LoomResult valid=arbiterAI::detail::loomDeclaration(model, declaration);
    ASSERT_EQ(valid.code, arbiterAI::ErrorCode::Success)<<valid.diagnostic;
    struct sock_filter filter[]={
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_connect, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execve, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execveat, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    };
    struct sock_fprog program={sizeof(filter) / sizeof(filter[0]), filter};
    ASSERT_EQ(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program), 0);
    arbiter_loom_session *session=nullptr;
    const arbiter_loom_session_options native={options.device.c_str(), package,
        declaration.c_str(), 4, 1, 128, uint64_t{2048} * 1024 * 1024};
    char error[2048]={};
    ASSERT_EQ(arbiter_loom_session_allocate(&native, &session, error, sizeof(error)), ARBITER_LOOM_OK);
    int turns=0;
    const int cancelled=arbiter_loom_session_prepare_controlled(session,
        [](void *user) -> int { return ++*static_cast<int *>(user) > 2; }, &turns, error, sizeof(error));
    EXPECT_EQ(cancelled, ARBITER_LOOM_CANCELLED)<<error;
    EXPECT_GE(turns, 3);
    EXPECT_EQ(arbiter_loom_session_release(&session, error, sizeof(error)), ARBITER_LOOM_OK)<<error;
    EXPECT_EQ(session, nullptr);

    arbiterAI::ArbiterAI ai;
    ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), arbiterAI::ErrorCode::Success);
    std::string configError;
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), configError))<<configError;
    for(int cycle=0; cycle < 2; ++cycle)
    {
        ASSERT_EQ(ai.loadModel(model.model), arbiterAI::ErrorCode::Success);
        const std::vector<arbiterAI::LoadedModel> loaded=ai.getLoadedModels();
        ASSERT_EQ(loaded.size(), 1u);
        EXPECT_EQ(loaded[0].provider, "loom");
        EXPECT_EQ(loaded[0].modelName, model.model);
        EXPECT_EQ(loaded[0].variant, options.variant);
        EXPECT_FALSE(loaded[0].memoryUsageAvailable);
        EXPECT_EQ(ai.unloadModel(model.model), arbiterAI::ErrorCode::Success);
        EXPECT_TRUE(ai.getLoadedModels().empty());
    }
    // An unavailable explicit index is diagnosed by the native driver.
    model.loomOptions->device="xdna://999?columns=8";
    ASSERT_TRUE(arbiterAI::ModelManager::instance().updateModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), configError))<<configError;
    EXPECT_EQ(ai.loadModel(model.model), arbiterAI::ErrorCode::InvalidRequest);
    EXPECT_TRUE(ai.getLoadedModels().empty());
    EXPECT_EQ(ai.shutdown(), arbiterAI::ErrorCode::Success);
}

TEST(LoomNativeTextQualification, DISABLED_PreparedFacadeCompletionChatAndStreaming)
{
    const char *package=std::getenv("ARBITERAI_LOOM_TEXT_PACKAGE");
    const char *reference=std::getenv("ARBITERAI_LOOM_TEXT_REFERENCE");
    ASSERT_NE(package, nullptr)<<"Set ARBITERAI_LOOM_TEXT_PACKAGE to the prepared target-only Qwen3.8 package";
    ASSERT_NE(reference, nullptr)<<"Set ARBITERAI_LOOM_TEXT_REFERENCE to its pinned test/reference.json";
    std::ifstream file(reference);
    ASSERT_TRUE(file.good());
    const nlohmann::json expected=nlohmann::json::parse(file).at("responses");
    struct sock_filter filter[]={
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_connect, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execve, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execveat, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    };
    struct sock_fprog policy={sizeof(filter) / sizeof(filter[0]), filter};
    ASSERT_EQ(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &policy), 0);
    arbiterAI::ArbiterAI ai;
    ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), arbiterAI::ErrorCode::Success);
    struct Shutdown {
        arbiterAI::ArbiterAI &ai;
        ~Shutdown() { ai.shutdown(); }
    } shutdown{ai};
    arbiterAI::ModelInfo model;
    model.model="loom-native-text";
    model.provider="loom";
    model.mode="chat";
    arbiterAI::LoomOptions options;
    options.packagePath=package;
    options.cardPath="model.json";
    options.preset="target-only";
    options.service="chat";
    options.variant="ud-q5-k-xl";
    options.programs="text-source";
    options.device="amdgpu://0";
    options.bounds={512, 1, 1, 1, 4, 16, 32768};
    model.loomOptions=options;
    std::string error;
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
    arbiterAI::CompletionRequest request;
    request.model=model.model;
    request.temperature=0;
    request.top_p=1;
    request.top_k=0;
    request.seed=-42;
    request.enable_thinking=false;
    request.max_tokens=16;
    const auto provider=std::dynamic_pointer_cast<arbiterAI::Loom>(ai.getSharedProvider("loom"));
    ASSERT_NE(provider, nullptr);
    auto check=[&](const arbiterAI::CompletionResponse &response, const char *label)
    {
        const nlohmann::json &target=expected.at(label).at(0);
        EXPECT_EQ(response.text, target.at("text").get<std::string>());
        EXPECT_TRUE(response.reasoningContent.empty());
        EXPECT_EQ(response.finishReason, target.at("finish_reason").get<std::string>());
        EXPECT_EQ(nlohmann::json(response.usage), nlohmann::json({
            {"prompt_tokens", target.at("usage").at("prompt_tokens")},
            {"completion_tokens", target.at("usage").at("completion_tokens")},
            {"total_tokens", target.at("usage").at("total_tokens")}}));
        EXPECT_EQ(response.provider, "loom");
        EXPECT_FALSE(response.fromCache);
        std::cout<<label<<": "<<nlohmann::json(response).dump()<<'\n';
    };
    arbiterAI::CompletionResponse response;
    request.messages={{"user", "What is 2+2? Reply with only the number."}};
    ASSERT_EQ(ai.completion(request, response), arbiterAI::ErrorCode::Success)<<provider->lastErrorDetail();
    check(response, "arithmetic");
    std::shared_ptr<arbiterAI::ChatClient> client=ai.createChatClient(model.model);
    ASSERT_NE(client, nullptr);
    request.messages={{"user", "Reply with exactly the word COBALT."}};
    ASSERT_EQ(client->completion(request, response), arbiterAI::ErrorCode::Success);
    check(response, "instruction");
    std::string streamed;
    int chunks=0;
    ASSERT_EQ(ai.streamingCompletion(request, [&](const std::string &chunk)
        { streamed+=chunk; ++chunks; }), arbiterAI::ErrorCode::Success);
    EXPECT_EQ(streamed, expected.at("instruction").at(0).at("text").get<std::string>());
    EXPECT_GE(chunks, 2)<<"Require incremental native publication, not a single collected answer";
    std::cout<<"facade streaming: "<<streamed<<" in "<<chunks<<" ordered chunks\n";
    client=ai.createChatClient(model.model);
    streamed.clear();
    int terminal=0;
    ASSERT_EQ(client->streamingCompletion(request, [&](const std::string &chunk, bool done)
        { streamed+=chunk; terminal+=done; }), arbiterAI::ErrorCode::Success);
    EXPECT_EQ(streamed, "COBALT");
    EXPECT_EQ(terminal, 1);
    request.messages={{"user", "What is 2+2? Reply with only the number."}};
    request.temperature=0.7;
    request.top_p=0.9;
    request.top_k=1;
    ASSERT_EQ(ai.completion(request, response), arbiterAI::ErrorCode::Success)<<provider->lastErrorDetail();
    check(response, "arithmetic");
    request.max_tokens=1;
    ASSERT_EQ(ai.completion(request, response), arbiterAI::ErrorCode::Success)<<provider->lastErrorDetail();
    EXPECT_EQ(response.finishReason, "length");
    EXPECT_EQ(response.usage.completion_tokens, 1);
    EXPECT_EQ(response.text, "4");
    EXPECT_EQ(ai.getLoadedModels().size(), 1u);
    ASSERT_EQ(ai.unloadModel(model.model), arbiterAI::ErrorCode::Success);
    EXPECT_TRUE(ai.getLoadedModels().empty());
    std::string declaration;
    ASSERT_EQ(arbiterAI::detail::loomDeclaration(model, declaration).code, arbiterAI::ErrorCode::Success);
    arbiterAI::detail::LoomOwner owner(options.bounds,
        arbiterAI::detail::makeLoomNativeBackend(options, declaration));
    const arbiterAI::detail::LoomResult prepared=owner.ready();
    ASSERT_EQ(prepared.code, arbiterAI::ErrorCode::Success)<<prepared.diagnostic;
    nlohmann::json direct;
    const arbiterAI::detail::LoomResult called=owner.submit(nlohmann::json{
        {"model", model.model}, {"messages", request.messages},
        {"enable_thinking", false}, {"temperature", 0}, {"max_tokens", 16}, {"stream", false}}.dump(),
        [&direct](const std::string &bytes) { direct=nlohmann::json::parse(bytes); }).get();
    ASSERT_EQ(called.code, arbiterAI::ErrorCode::Success)<<called.diagnostic;
    EXPECT_EQ(direct.at("choices").at(0).at("message").at("content"), "4");
    const arbiterAI::detail::LoomMemory memory=owner.snapshot().memory;
    ASSERT_TRUE(memory.managedPeakBytes.has_value());
    EXPECT_GT(*memory.managedPeakBytes, 0u);
    EXPECT_LE(*memory.managedPeakBytes, uint64_t{32768} * 1024 * 1024);
    EXPECT_EQ(memory.elasticBacking, std::optional<bool>{true});
    std::cout<<"native AMDGPU managed elastic backing peak: "<<*memory.managedPeakBytes<<" bytes\n";
    EXPECT_EQ(owner.close().code, arbiterAI::ErrorCode::Success);
    EXPECT_EQ(ai.shutdown(), arbiterAI::ErrorCode::Success);
}

TEST(LoomNativeVisionQualification, DISABLED_PreparedImagesChangeFacadeAndChatResults)
{
    const char *package=std::getenv("ARBITERAI_LOOM_VISION_PACKAGE");
    const char *reference=std::getenv("ARBITERAI_LOOM_TEXT_REFERENCE");
    ASSERT_NE(package, nullptr)<<"Set ARBITERAI_LOOM_VISION_PACKAGE to the prepared vision Qwen3.8 package";
    ASSERT_NE(reference, nullptr)<<"Set ARBITERAI_LOOM_TEXT_REFERENCE to its pinned test/reference.json";
    std::ifstream file(reference);
    ASSERT_TRUE(file.good());
    const nlohmann::json expected=nlohmann::json::parse(file).at("responses");
    struct sock_filter filter[]={
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_connect, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execve, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execveat, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    };
    struct sock_fprog policy={sizeof(filter) / sizeof(filter[0]), filter};
    ASSERT_EQ(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &policy), 0);
    arbiterAI::ArbiterAI ai;
    ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), arbiterAI::ErrorCode::Success);
    struct Shutdown {
        arbiterAI::ArbiterAI &ai;
        ~Shutdown() { ai.shutdown(); }
    } shutdown{ai};
    arbiterAI::ModelInfo model;
    model.model="loom-native-vision";
    model.provider="loom";
    model.mode="chat";
    model.inputModalities={"text", "image"};
    arbiterAI::LoomOptions options;
    options.packagePath=package;
    options.cardPath="model.json";
    options.preset="vision";
    options.service="vision-chat";
    options.variant="ud-q5-k-xl-vision";
    options.programs="vision-source";
    options.device="amdgpu://0";
    options.bounds={1024, 1, 1, 1, 4, 16, 32768};
    model.loomOptions=options;
    std::string error;
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
    const auto provider=std::dynamic_pointer_cast<arbiterAI::Loom>(ai.getSharedProvider("loom"));
    ASSERT_NE(provider, nullptr);
    arbiterAI::CompletionRequest request;
    request.model=model.model;
    request.temperature=0;
    request.enable_thinking=false;
    request.max_tokens=32;
    arbiterAI::ContentPart question;
    question.type="text";
    question.text="What color fills this image? Reply with only the color name.";
    auto images=[&](std::vector<size_t> colors)
    {
        arbiterAI::Message message;
        message.role="user";
        for(size_t color:colors) message.parts.push_back(arbiterAI::test::loomColorImage(color));
        message.parts.push_back(question);
        request.messages={message};
    };
    auto check=[&](const arbiterAI::CompletionResponse &response, const char *label)
    {
        const nlohmann::json &target=expected.at(label).at(0);
        EXPECT_EQ(response.text, target.at("text").get<std::string>());
        EXPECT_EQ(response.finishReason, target.at("finish_reason").get<std::string>());
        EXPECT_EQ(response.usage.prompt_tokens, target.at("usage").at("prompt_tokens"));
        EXPECT_EQ(response.usage.completion_tokens, target.at("usage").at("completion_tokens"));
        EXPECT_EQ(response.usage.total_tokens, target.at("usage").at("total_tokens"));
        EXPECT_FALSE(response.fromCache);
        std::cout<<label<<": "<<nlohmann::json(response).dump()<<'\n';
    };
    arbiterAI::CompletionResponse response;
    images({0});
    ASSERT_EQ(ai.completion(request, response), arbiterAI::ErrorCode::Success)<<provider->lastErrorDetail();
    check(response, "image-red");
    const std::string red=response.text;
    images({1});
    std::shared_ptr<arbiterAI::ChatClient> client=ai.createChatClient(model.model);
    ASSERT_NE(client, nullptr);
    ASSERT_EQ(client->completion(request, response), arbiterAI::ErrorCode::Success)<<provider->lastErrorDetail();
    check(response, "image-blue");
    EXPECT_NE(response.text, red);
    images({0});
    request.messages[0].parts[0]=arbiterAI::test::loomRedJpeg();
    ASSERT_EQ(ai.completion(request, response), arbiterAI::ErrorCode::Success)<<provider->lastErrorDetail();
    check(response, "image-red");
    images({0});
    std::string streamed;
    ASSERT_EQ(ai.streamingCompletion(request, [&](const std::string &chunk) { streamed+=chunk; }),
        arbiterAI::ErrorCode::Success)<<provider->lastErrorDetail();
    EXPECT_EQ(streamed, red);
    request.messages={{"user", question.text}};
    ASSERT_EQ(ai.completion(request, response), arbiterAI::ErrorCode::Success)<<provider->lastErrorDetail();
    EXPECT_NE(response.text, red)<<"Removing the image must change the relevant answer";
    std::cout<<"no image: "<<nlohmann::json(response).dump()<<'\n';
    question.text="Name the colors of the four images, in order. Reply with only the four color names.";
    images({0, 1, 2, 3});
    ASSERT_EQ(ai.completion(request, response), arbiterAI::ErrorCode::Success)<<provider->lastErrorDetail();
    check(response, "image-order");
    EXPECT_EQ(ai.getLoadedModels().size(), 1u);
    EXPECT_EQ(ai.unloadModel(model.model), arbiterAI::ErrorCode::Success);
    EXPECT_TRUE(ai.getLoadedModels().empty());
    EXPECT_EQ(ai.shutdown(), arbiterAI::ErrorCode::Success);
}

TEST(LoomNativeRecognitionQualification, DISABLED_PreparedFacadeRecognition)
{
    const char *package=std::getenv("ARBITERAI_LOOM_RECOGNITION_PACKAGE");
    const char *nativeReference=std::getenv("ARBITERAI_LOOM_RECOGNITION_REFERENCE");
    ASSERT_NE(package, nullptr)<<"Set ARBITERAI_LOOM_RECOGNITION_PACKAGE";
    ASSERT_NE(nativeReference, nullptr)<<"Set ARBITERAI_LOOM_RECOGNITION_REFERENCE";
    struct sock_filter filter[]={
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_connect, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execve, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execveat, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    };
    struct sock_fprog program={sizeof(filter) / sizeof(filter[0]), filter};
    ASSERT_EQ(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program), 0);
    arbiterAI::ArbiterAI ai;
    ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), arbiterAI::ErrorCode::Success);
    EXPECT_NO_THROW(arbiterAI::test::qualifyLoomRecognition(ai, package, nativeReference));
    EXPECT_EQ(ai.shutdown(), arbiterAI::ErrorCode::Success);
}

TEST(LoomNativeSynthesisQualification, DISABLED_PreparedFacadeSynthesis)
{
    const char *package=std::getenv("ARBITERAI_LOOM_SYNTHESIS_PACKAGE");
    const char *nativeReference=std::getenv("ARBITERAI_LOOM_RECOGNITION_PACKAGE");
    ASSERT_NE(package, nullptr)<<"Set ARBITERAI_LOOM_SYNTHESIS_PACKAGE";
    ASSERT_NE(nativeReference, nullptr)<<"Set ARBITERAI_LOOM_RECOGNITION_PACKAGE";
    struct sock_filter filter[]={
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_connect, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execve, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execveat, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    };
    struct sock_fprog program={sizeof(filter) / sizeof(filter[0]), filter};
    ASSERT_EQ(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program), 0);
    arbiterAI::ArbiterAI ai;
    ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), arbiterAI::ErrorCode::Success);
    EXPECT_NO_THROW(arbiterAI::test::qualifyLoomSynthesis(ai, package, nativeReference));
    ASSERT_FALSE(HasFailure());
    const auto model=arbiterAI::ModelManager::instance().getModelInfo("loom-synthesis-qualification");
    ASSERT_TRUE(model.has_value());
    std::string declaration;
    ASSERT_EQ(arbiterAI::detail::loomDeclaration(*model, declaration).code, arbiterAI::ErrorCode::Success);
    arbiterAI::detail::LoomOwner owner(model->loomOptions->bounds,
        arbiterAI::detail::makeLoomNativeBackend(*model->loomOptions, declaration));
    ASSERT_EQ(owner.ready().code, arbiterAI::ErrorCode::Success);
    const std::string input=nlohmann::json{{"model", model->model}, {"input", "Good day."},
        {"voice", "alba"}, {"response_format", "pcm"}, {"seed", 0}}.dump();
    ASSERT_EQ(owner.submit(input, [](const std::string &) {}).get().code, arbiterAI::ErrorCode::Success);
    const arbiterAI::detail::LoomMemory memory=owner.snapshot().memory;
    ASSERT_TRUE(memory.managedPeakBytes.has_value());
    EXPECT_GT(*memory.managedPeakBytes, 0u);
    EXPECT_LE(*memory.managedPeakBytes, uint64_t{2048} * 1024 * 1024);
    EXPECT_EQ(memory.elasticBacking, std::optional<bool>{true});
    EXPECT_EQ(owner.close().code, arbiterAI::ErrorCode::Success);
    std::cout<<"native speech managed elastic backing peak: "<<*memory.managedPeakBytes<<" bytes\n";
    EXPECT_EQ(ai.shutdown(), arbiterAI::ErrorCode::Success);
}

TEST(LoomNativeImageQualification, DISABLED_PreparedFacadeImage)
{
    const char *package=std::getenv("ARBITERAI_LOOM_IMAGE_PACKAGE");
    const char *nativeReference=std::getenv("ARBITERAI_LOOM_IMAGE_REFERENCE");
    ASSERT_NE(package, nullptr)<<"Set ARBITERAI_LOOM_IMAGE_PACKAGE";
    ASSERT_NE(nativeReference, nullptr)<<"Set ARBITERAI_LOOM_IMAGE_REFERENCE";
    struct sock_filter filter[]={
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_connect, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execve, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execveat, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    };
    struct sock_fprog program={sizeof(filter) / sizeof(filter[0]), filter};
    ASSERT_EQ(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program), 0);
    arbiterAI::ArbiterAI ai;
    ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), arbiterAI::ErrorCode::Success);
    EXPECT_NO_THROW(arbiterAI::test::qualifyLoomImage(ai, package, nativeReference));
    EXPECT_EQ(ai.shutdown(), arbiterAI::ErrorCode::Success);
}

// Supplements the learned-reference suites: deliberately holds a real native
// callback while the facade changes admission and retires the resident package.
TEST(LoomNativeCrossModalityQualification, DISABLED_QueuedCancellationSwitchingAndShutdown)
{
    using arbiterAI::ErrorCode;
    using arbiterAI::detail::LoomResult;
    struct Row {
        const char *name;
        const char *environment;
        const char *mode;
        const char *service;
        const char *preset;
        const char *variant;
        const char *programs;
        int context;
        int deviceMemory;
    };
    const Row rows[]={
        {"text", "ARBITERAI_LOOM_TEXT_PACKAGE", "chat", "chat", "target-only", "ud-q5-k-xl", "text-source", 512, 32768},
        {"embedding", "ARBITERAI_LOOM_OWNER_PACKAGE", "embedding", "embed", "embedding", "bfp16ebs8", "source", 128, 2048},
        {"vision", "ARBITERAI_LOOM_VISION_PACKAGE", "chat", "vision-chat", "vision", "ud-q5-k-xl-vision", "vision-source", 1024, 32768},
        {"recognition", "ARBITERAI_LOOM_RECOGNITION_PACKAGE", "transcription", "transcription", "streaming", "original", "source", 512, 2048},
        {"speech", "ARBITERAI_LOOM_SYNTHESIS_PACKAGE", "speech", "speech", "streaming", "english-three-voices", "source", 512, 2048},
        {"image", "ARBITERAI_LOOM_IMAGE_PACKAGE", "image", "image", "image-bounded-workspace", "int8-convrot", "source", 512, 28672},
        {"embedding-return", "ARBITERAI_LOOM_OWNER_PACKAGE", "embedding", "embed", "embedding", "bfp16ebs8", "source", 128, 2048}
    };
    for(const Row &row:rows)
        ASSERT_NE(std::getenv(row.environment), nullptr)<<row.environment;
    const char *recognitionReference=std::getenv("ARBITERAI_LOOM_RECOGNITION_REFERENCE");
    ASSERT_NE(recognitionReference, nullptr);
    std::ifstream referenceFile(recognitionReference);
    ASSERT_TRUE(referenceFile.good());
    const nlohmann::json reference=nlohmann::json::parse(referenceFile);
    std::ifstream audioFile(std::filesystem::path(recognitionReference).parent_path()/
        reference.at("audio").at("path").get<std::string>(), std::ios::binary);
    const std::string pcm((std::istreambuf_iterator<char>(audioFile)), {});
    ASSERT_EQ(pcm.size(), 122880u);
    struct sock_filter filter[]={
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 4, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_connect, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execve, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_execveat, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    };
    struct sock_fprog policy={sizeof(filter) / sizeof(filter[0]), filter};
    ASSERT_EQ(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &policy), 0);
    arbiterAI::ArbiterAI ai;
    ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), ErrorCode::Success);
    struct Shutdown {
        arbiterAI::ArbiterAI &ai;
        ~Shutdown() { arbiterAI::ComputeGate::instance().open(); ai.shutdown(); }
    } shutdown{ai};
    arbiterAI::detail::LoomController &controller=arbiterAI::detail::LoomController::instance();
    int cycle=0;
    for(const Row &row:rows)
    {
        SCOPED_TRACE(row.name);
        arbiterAI::ModelInfo model;
        model.model=std::string("cross-native-") + row.name;
        model.provider="loom";
        model.mode=row.mode;
        if(std::string(row.name) == "vision") model.inputModalities={"text", "image"};
        arbiterAI::LoomOptions options;
        options.packagePath=std::getenv(row.environment);
        options.cardPath="model.json"; options.service=row.service; options.preset=row.preset;
        options.variant=row.variant; options.programs=row.programs;
        options.device=model.mode == "embedding" ? "xdna://0?columns=8" : "amdgpu://0";
        options.bounds={row.context, 1, 1, 1, 4, 16, row.deviceMemory};
        model.loomOptions=options;
        std::string error;
        ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
            arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
        std::cout<<"native lifecycle loading row="<<row.name<<std::endl;
        ASSERT_EQ(ai.loadModel(model.model), ErrorCode::Success);
        std::cout<<"native lifecycle prepared row="<<row.name<<std::endl;
        nlohmann::json body={{"model", model.model}};
        if(model.mode == "chat")
        {
            body["messages"]={{{"role", "user"}, {"content", "What is 2 + 2? Reply with only the number."}}};
            body["stream"]=true; body["temperature"]=0; body["enable_thinking"]=false; body["max_tokens"]=16;
            if(std::string(row.name) == "vision")
            {
                const arbiterAI::ContentPart image=arbiterAI::test::loomColorImage(0);
                body["messages"][0]["content"]={
                    {{"type", "image_url"}, {"image_url", {{"url", "data:image/png;base64," + arbiterAI::base64Encode(image.imageData)}}}},
                    {{"type", "text"}, {"text", "What color fills this image? Reply with only the color name."}}};
            }
        }
        else if(model.mode == "embedding")
        {
            body["input"]={"The library is open on Saturday."};
            body["dimensions"]=2; body["encoding_format"]="float";
        }
        else if(model.mode == "speech")
        {
            body["input"]="Good day."; body["voice"]="alba"; body["response_format"]="pcm"; body["seed"]=0;
        }
        else if(model.mode == "image")
        {
            body["prompt"]="a red fox in the snow"; body["size"]="384x384";
            body["seed"]=0; body["n"]=1; body["response_format"]="b64_json";
        }
        const std::string input=model.mode == "transcription" ? "ASR1" + pcm : body.dump();
        struct Borrower {
            std::mutex mutex;
            std::condition_variable changed;
            bool entered=false;
            bool release=false;
            bool timedOut=false;
        };
        const std::shared_ptr<Borrower> borrower=std::make_shared<Borrower>();
        const std::weak_ptr<Borrower> lifetime=borrower;
        std::future<LoomResult> active=controller.submit(model.model, input,
            [borrower](const std::string &)
            {
                std::unique_lock<std::mutex> lock(borrower->mutex);
                borrower->entered=true;
                borrower->changed.notify_all();
                if(!borrower->changed.wait_for(lock, std::chrono::seconds(10),
                    [&borrower] { return borrower->release; }))
                    borrower->timedOut=true;
            });
        bool entered=false;
        {
            std::unique_lock<std::mutex> lock(borrower->mutex);
            entered=borrower->changed.wait_for(lock, std::chrono::seconds(180),
                [&borrower] { return borrower->entered; });
        }
        if(!entered)
        {
            const LoomResult failed=active.get();
            FAIL()<<"No native callback: "<<static_cast<int>(failed.code)<<' '<<failed.diagnostic;
        }
        std::cout<<"native lifecycle callback row="<<row.name<<std::endl;
        std::atomic<int> queuedCallbacks{0};
        std::future<LoomResult> queued=controller.submit(model.model, input,
            [&queuedCallbacks](const std::string &) { ++queuedCallbacks; },
            std::make_shared<std::atomic<bool>>(true));
        std::future<LoomResult> overflow=controller.submit(model.model, input, {});
        EXPECT_EQ(overflow.wait_for(std::chrono::milliseconds(0)), std::future_status::ready);
        arbiterAI::ComputeGate::instance().close("native cross-modality accepted borrower");
        EXPECT_EQ(controller.submit(model.model, input, {}).get().code, ErrorCode::ServerOverloaded);
        arbiterAI::ComputeGate::instance().open();
        const bool stop=(cycle++ % 2) != 0;
        std::future<ErrorCode> retiring=std::async(std::launch::async,
            [&ai, &model, stop] { return stop ? ai.shutdown() : ai.unloadModel(model.model); });
        ErrorCode admission=ErrorCode::Success;
        for(int attempt=0; attempt < 5000 && admission == ErrorCode::Success; ++attempt)
        {
            admission=controller.load(model).code;
            if(admission == ErrorCode::Success) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_EQ(admission, ErrorCode::ServerOverloaded);
        EXPECT_EQ(ai.getLoadedModels().size(), 1u);
        EXPECT_EQ(retiring.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
        {
            std::lock_guard<std::mutex> lock(borrower->mutex);
            EXPECT_FALSE(borrower->timedOut);
            borrower->release=true;
            borrower->changed.notify_all();
        }
        const LoomResult result=active.get();
        // A final callback may already be beyond the last native cancel point.
        EXPECT_TRUE(result.code == ErrorCode::Success || result.code == ErrorCode::Cancelled)<<result.diagnostic;
        const LoomResult cancelled=queued.get();
        EXPECT_TRUE(cancelled.code == ErrorCode::Cancelled || cancelled.code == ErrorCode::ModelNotLoaded);
        EXPECT_EQ(queuedCallbacks.load(), 0);
        EXPECT_EQ(overflow.get().code, ErrorCode::ServerOverloaded);
        EXPECT_EQ(retiring.get(), ErrorCode::Success);
        EXPECT_TRUE(ai.getLoadedModels().empty());
        EXPECT_TRUE(ai.getTelemetrySnapshot().models.empty());
        // Only this local shared_ptr remains; all native callback captures retired.
        EXPECT_EQ(borrower.use_count(), 1);
        EXPECT_FALSE(lifetime.expired());
        if(stop)
            ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), ErrorCode::Success);
        std::cout<<"native lifecycle row="<<row.name<<" result="<<static_cast<int>(result.code)
            <<" queued="<<static_cast<int>(cancelled.code)<<" retired=true\n";
    }
    EXPECT_EQ(ai.shutdown(), ErrorCode::Success);
}
