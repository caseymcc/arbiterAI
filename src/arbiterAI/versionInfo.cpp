#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/version.h"
#include "arbiterAI/buildInfo.h"

namespace arbiterAI
{

std::string VersionInfo::toString() const
{
    std::string version=std::to_string(major)+"."+std::to_string(minor)+"."+std::to_string(patch);

    if(!build.empty())
        version+="+"+build;
    return version;
}

VersionInfo getVersion()
{
    return {ARBITERAI_VERSION_MAJOR, ARBITERAI_VERSION_MINOR, ARBITERAI_VERSION_PATCH,
        "b" ARBITERAI_LLAMACPP_BUILD, ARBITERAI_BUILD, ARBITERAI_BUILD_TIME};
}

} // namespace arbiterAI
