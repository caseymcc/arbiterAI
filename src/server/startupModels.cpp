#include "startupModels.h"
#include "arbiterAI/modelManager.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <utility>

namespace arbiterAI
{
namespace server
{

RuntimeOptions parseStartupRuntimeOptions(const nlohmann::json &value)
{
    RuntimeOptions options;
    std::vector<std::string> errors;
    if(!parseRuntimeOptions(value, options, errors))
    {
        for(const std::string &error:errors)
            spdlog::warn("Server config: ignoring {}", error);
    }
    return options;
}

std::vector<StartupModelEntry> parseAndApplyStartupModels(
    const nlohmann::json &config, ModelManager &manager)
{
    std::vector<StartupModelEntry> entries;
    if(!config.contains("startup_models")||!config["startup_models"].is_array())
        return entries;

    for(const nlohmann::json &item:config["startup_models"])
    {
        if(!item.is_object()||!item.contains("model"))
            continue;

        StartupModelEntry entry;
        entry.model=item.value("model", "");
        entry.variant=item.value("variant", "");
        entry.apiFormat=item.value("api_format", "");
        entry.contextSize=std::max(0, item.value("context_size", 0));
        entry.locked=item.value("locked", nlohmann::json()).is_boolean()&&item["locked"].get<bool>();
        if(item.contains("runtime_options"))
            entry.runtimeOptions=parseStartupRuntimeOptions(item["runtime_options"]);
        if(item.contains("devices")&&item["devices"].is_array())
        {
            for(const nlohmann::json &device:item["devices"])
            {
                if(device.is_number_integer())
                    entry.devices.push_back(device.get<int>());
            }
        }
        if(entry.model.empty())
            continue;

        if(!entry.apiFormat.empty())
        {
            std::string error;
            if(!manager.setModelApiFormat(entry.model, entry.apiFormat, error))
                spdlog::warn("Failed to apply startup API format for model '{}': {}", entry.model, error);
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

}
}
