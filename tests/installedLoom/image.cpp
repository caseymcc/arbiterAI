#include "../loomImageQualification.h"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

int main(int argc, char **argv)
{
    if(argc != 3)
    {
        std::fprintf(stderr, "Usage: installed_loom_image IMAGE_PACKAGE PUBLISHER_REFERENCE\n");
        return 1;
    }
    char temporary[]="/tmp/arbiter-loom-image-XXXXXX";
    if(!mkdtemp(temporary)) return 2;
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
    if(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &policy)) return 3;
    arbiterAI::ArbiterAI facade;
    if(facade.initialize({root}, remote) != arbiterAI::ErrorCode::Success) return 4;
    try { arbiterAI::test::qualifyLoomImage(facade, argv[1], argv[2]); }
    catch(const std::exception &error)
    {
        std::fprintf(stderr, "Image qualification failed: %s\n", error.what());
        if(facade.shutdown() != arbiterAI::ErrorCode::Success)
        {
            std::fprintf(stderr, "Image failure cleanup did not retire successfully\n");
            return 7;
        }
        return 6;
    }
    return facade.shutdown() == arbiterAI::ErrorCode::Success ? 0 : 7;
}
