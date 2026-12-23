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
    if(argc != 2 && !(argc == 3 && std::string(argv[2]) == "vision"))
    {
        std::fprintf(stderr, "Usage: installed_loom_text PREPARED_QWEN38_PACKAGE [vision]\n");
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
    const bool vision=argc == 3;
    model.model="installed-loom-text";
    model.provider="loom";
    model.mode="chat";
    if(vision) model.inputModalities={"text", "image"};
    arbiterAI::LoomOptions options;
    options.packagePath=std::filesystem::absolute(argv[1]).string();
    options.cardPath="model.json";
    options.service=vision ? "vision-chat" : "chat";
    options.preset=vision ? "vision" : "target-only";
    options.variant=vision ? "ud-q5-k-xl-vision" : "ud-q5-k-xl";
    options.programs=vision ? "vision-source" : "text-source";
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
    if(vision)
    {
        arbiterAI::ContentPart image;
        image.type="image";
        image.mimeType="image/png";
        arbiterAI::base64Decode("iVBORw0KGgoAAAANSUhEUgAAACAAAAAgCAIAAAD8GO2jAAAAKElEQVR4nO3NsQ0AAAzCMP5/un0CNkuZ41wybXsHAAAAAAAAAAAAxR4yw/wuPL6QkAAAAABJRU5ErkJggg==", image.imageData);
        arbiterAI::ContentPart question;
        question.type="text";
        question.text="What color fills this image? Reply with only the color name.";
        message.parts={image, question};
    }
    request.messages={message};
    request.temperature=0;
    request.enable_thinking=false;
    request.max_tokens=16;
    arbiterAI::CompletionResponse response;
    const std::string expected=vision ? "Red" : "4";
    const int promptTokens=vision ? 91 : 25;
    if(facade.completion(request, response) != arbiterAI::ErrorCode::Success ||
        response.text != expected || response.finishReason != "stop" ||
        response.usage.prompt_tokens != promptTokens || response.usage.completion_tokens != 2 ||
        response.usage.total_tokens != promptTokens + 2 || response.fromCache)
    {
        std::fprintf(stderr, "Expected completion %s/stop/%d+2=%d, got %s/%s/%d+%d=%d\n",
            expected.c_str(), promptTokens, promptTokens + 2, response.text.c_str(), response.finishReason.c_str(), response.usage.prompt_tokens,
            response.usage.completion_tokens, response.usage.total_tokens);
        return 6;
    }
    request.messages[0].content="Reply with exactly the word COBALT.";
    if(vision)
        arbiterAI::base64Decode("iVBORw0KGgoAAAANSUhEUgAAAEAAAAAgCAIAAAAt/+nTAAAASElEQVR4nO3PwQkAMBCEwO2/6aSIe4ggTAG67cnxBQ3I8QUNyPEFDcjxBQ3I8QUNyPEFDcjxBQ3I8QUNyPEFDcjxBQ3I8QUnH0HT+Gowd79qAAAAAElFTkSuQmCC",
            request.messages[0].parts[0].imageData);
    std::string streamed;
    int chunks=0;
    if(facade.streamingCompletion(request, [&](const std::string &chunk)
        { streamed+=chunk; ++chunks; }) != arbiterAI::ErrorCode::Success ||
        streamed != (vision ? " Blue" : "COBALT") || chunks < (vision ? 1 : 2))
    {
        std::fprintf(stderr, "Expected %s, got %s in %d chunks\n", vision ? " Blue" : "COBALT", streamed.c_str(), chunks);
        return 7;
    }
    if(facade.unloadModel(model.model) != arbiterAI::ErrorCode::Success ||
        !facade.getLoadedModels().empty())
        return 8;
    if(facade.shutdown() != arbiterAI::ErrorCode::Success)
        return 9;
    std::puts(vision ?
        "Installed C++17 facade: real Qwen image references + streaming + retirement; network/exec denied" :
        "Installed C++17 facade: real Qwen text reference + incremental streaming + retirement; network/exec denied");
    return 0;
}
