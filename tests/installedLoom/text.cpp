#include <arbiterAI.h>
#include <chatClient.h>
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
        std::fprintf(stderr, "Usage: installed_loom_text PREPARED_QWEN38_TARGET_ONLY_PACKAGE\n");
        return 1;
    }
    char temporary[]="/tmp/arbiter-loom-text-XXXXXX";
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
    model.model="installed-loom-text";
    model.provider="loom";
    model.mode="chat";
    arbiterAI::LoomOptions options;
    options.packagePath=std::filesystem::absolute(argv[1]).string();
    options.cardPath="model.json";
    options.service="chat";
    options.preset="target-only";
    options.variant="ud-q5-k-xl";
    options.programs="text-source";
    options.device="amdgpu://0";
    options.bounds={512, 1, 1, 1, 4, 16, 32768};
    model.loomOptions=options;
    std::string error;
    if(!arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 5;
    }
    arbiterAI::CompletionRequest request;
    request.model=model.model;
    arbiterAI::Message message{};
    message.role="user";
    message.content="What is 2+2? Reply with only the number.";
    request.messages={message};
    request.temperature=0;
    request.enable_thinking=false;
    request.max_tokens=16;
    arbiterAI::CompletionResponse response;
    if(facade.completion(request, response) != arbiterAI::ErrorCode::Success ||
        response.text != "4" || response.finishReason != "stop" ||
        response.usage.prompt_tokens != 25 || response.usage.completion_tokens != 2 ||
        response.usage.total_tokens != 27 || response.fromCache)
    {
        std::fprintf(stderr, "Expected completion 4/stop/25+2=27, got %s/%s/%d+%d=%d\n",
            response.text.c_str(), response.finishReason.c_str(), response.usage.prompt_tokens,
            response.usage.completion_tokens, response.usage.total_tokens);
        return 6;
    }
    request.messages[0].content="Reply with exactly the word COBALT.";
    std::string streamed;
    int chunks=0;
    if(facade.streamingCompletion(request, [&](const std::string &chunk)
        { streamed+=chunk; ++chunks; }) != arbiterAI::ErrorCode::Success ||
        streamed != "COBALT" || chunks < 2)
    {
        std::fprintf(stderr, "Expected incremental COBALT, got %s in %d chunks\n", streamed.c_str(), chunks);
        return 7;
    }
    if(facade.unloadModel(model.model) != arbiterAI::ErrorCode::Success ||
        !facade.getLoadedModels().empty())
        return 8;
    if(facade.shutdown() != arbiterAI::ErrorCode::Success)
        return 9;
    std::puts("Installed C++17 facade: real Qwen text reference + incremental streaming + retirement; network/exec denied");
    return 0;
}
