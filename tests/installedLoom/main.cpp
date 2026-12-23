#include <arbiterAI.h>
#include <adapter.h>

#include <cstdio>

int main()
{
    arbiterAI::ArbiterAI facade;
    const arbiterAI::VersionInfo version=arbiterAI::getVersion();
    arbiter_loom_host *host=nullptr;
    char error[512]={};
    if(arbiter_loom_host_create(1, &host, error, sizeof(error)) != 0)
    {
        std::fprintf(stderr, "%s\n", error);
        return 1;
    }
    if(!host)
    {
        std::fprintf(stderr, "Expected a non-null native Loom host, got null\n");
        return 1;
    }
    arbiter_loom_host_release(host);
    std::printf("ArbiterAI %s, private Loom ABI %u: native host created and joined\n",
        version.toString().c_str(), arbiter_loom_abi_version());
    return 0;
}
