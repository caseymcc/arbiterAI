#include <gtest/gtest.h>
#include "configTestSupport.h"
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
