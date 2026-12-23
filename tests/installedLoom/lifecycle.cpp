#include <arbiterAI.h>
#include <modelManager.h>
#include <telemetryCollector.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

int main(int argc, char **argv)
{
    if(argc != 2)
    {
        std::fprintf(stderr, "Usage: installed_loom_lifecycle PREPARED_QWEN_EMBEDDING_PACKAGE\n");
        return 1;
    }
    char temporary[]="/tmp/arbiter-loom-lifecycle-XXXXXX";
    if(!mkdtemp(temporary))
        return 2;
    const std::filesystem::path root=temporary;
    struct Cleanup {
        std::filesystem::path root;
        ~Cleanup() { std::filesystem::remove_all(root); }
    } cleanup{root};
    std::filesystem::create_directory(root/"models");
    std::ofstream(root/"models"/"models.json")<<R"({"models":[]})";
    arbiterAI::RemoteConfigOptions remote;
    remote.enabled=false;
    remote.localPath=root/"absent-cache";
    arbiterAI::ModelManager::setDefaultConfigSync(false);
    arbiterAI::ModelManager::setDefaultRemoteConfigOptions(remote);
    arbiterAI::ModelManager::instance().setConfigSync(false);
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
    if(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
        prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &policy))
        return 3;
    arbiterAI::ArbiterAI facade;
    if(facade.initialize({root}, remote) != arbiterAI::ErrorCode::Success)
        return 4;
    arbiterAI::ModelInfo model;
    model.model="installed-loom-lifecycle";
    model.provider="loom";
    model.mode="embedding";
    arbiterAI::LoomOptions options;
    options.packagePath=std::filesystem::absolute(argv[1]).string();
    options.cardPath="model.json";
    options.service="embed";
    options.preset="embedding";
    options.variant="bfp16ebs8";
    options.programs="source";
    options.device="xdna://0?columns=8";
    options.bounds={128, 1, 1, 1, 4, 2048, 2048};
    model.loomOptions=options;
    std::string error;
    if(!arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 5;
    }
    for(int cycle=0; cycle < 2; ++cycle)
    {
        const arbiterAI::ErrorCode loaded=facade.loadModel(model.model);
        if(loaded != arbiterAI::ErrorCode::Success)
        {
            std::fprintf(stderr, "Expected native facade load Success, got %d\n", static_cast<int>(loaded));
            return 6;
        }
        const std::vector<arbiterAI::LoadedModel> reports=facade.getLoadedModels();
        if(reports.size() != 1 || reports[0].modelName != model.model ||
            reports[0].provider != "loom" || reports[0].memoryUsageAvailable)
            return 7;
        if(facade.unloadModel(model.model) != arbiterAI::ErrorCode::Success ||
            !facade.getLoadedModels().empty())
            return 8;
    }
    if(facade.shutdown() != arbiterAI::ErrorCode::Success)
        return 9;
    std::puts("Installed C++17 facade: two real native NPU package loads and retirements; network/exec denied");
    return 0;
}
