#ifndef _ARBITERAI_SERVER_STARTUPMODELS_H_
#define _ARBITERAI_SERVER_STARTUPMODELS_H_

#include "arbiterAI/runtimeOptions.h"

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <vector>

namespace arbiterAI
{

class ModelManager;

namespace server
{

struct StartupModelEntry {
    std::string model;
    std::string variant;
    std::string apiFormat;
    int contextSize=0;
    RuntimeOptions runtimeOptions;
    std::vector<int> devices;
    bool locked=false;
};

RuntimeOptions parseStartupRuntimeOptions(const nlohmann::json &value);

/// Run after catalog and injected-config restoration, before starting loads or
/// listening. Applies non-empty saved formats without persisting catalog overrides.
std::vector<StartupModelEntry> parseAndApplyStartupModels(
    const nlohmann::json &config, ModelManager &manager);

}
}

#endif//_ARBITERAI_SERVER_STARTUPMODELS_H_
