#ifndef _ARBITERAI_REMOTECONFIGOPTIONS_H_
#define _ARBITERAI_REMOTECONFIGOPTIONS_H_

#include <filesystem>
#include <string>

namespace arbiterAI
{

struct RemoteConfigOptions {
    bool enabled=true;
    std::string url="https://github.com/caseymcc/arbiterAI_config.git";
    std::filesystem::path localPath;
    std::string version="main";

    /// Resolve an omitted path at initialization, relative to the caller's cwd.
    std::filesystem::path resolvedLocalPath() const
    {
        return localPath.empty()?std::filesystem::current_path()/"arbiterAI_config":localPath;
    }
};

} // namespace arbiterAI

#endif//_ARBITERAI_REMOTECONFIGOPTIONS_H_
