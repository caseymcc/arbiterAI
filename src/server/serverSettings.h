#ifndef _ARBITERAI_SERVER_SERVERSETTINGS_H_
#define _ARBITERAI_SERVER_SERVERSETTINGS_H_

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace arbiterAI
{
namespace server
{

enum class SettingType
{
    Integer,
    Text,
    Flag,
    Choice
};

/// One server_config.json setting the dashboard can edit. Live settings are
/// applied to the running server when saved; the others are read at startup.
struct ServerSetting {
    std::string key;    ///< dotted path in the config file: "storage.limit"
    std::string group;
    std::string label;
    SettingType type=SettingType::Integer;
    nlohmann::json defaultValue;
    bool live=false;
    bool required=false; ///< text that may not be empty
    long long minimum=0;
    long long maximum=0; ///< 0: none
    std::vector<std::string> choices;
};

const std::vector<ServerSetting> &serverSettings();

/// "0" or empty: no limit; a number of bytes or one with a K, M or G suffix.
bool parseStorageLimit(const std::string &text, int64_t &bytes);

/// The config the server started with, against which the restart settings
/// report what is in use.
void setStartupServerConfig(const nlohmann::json &config);

/// The settings with their values in \p config (or the default), what is in
/// use, and whether a restart is pending for them.
nlohmann::json serverSettingsJson(const nlohmann::json &config);

/// Validates every entry of \p values (setting key -> value) before writing any
/// into \p config; on failure \p param names the setting.
bool mergeServerSettings(nlohmann::json &config, const nlohmann::json &values, std::string &error, std::string &param);

/// Applies the live settings among \p values (already merged and validated).
void applyLiveServerSettings(const nlohmann::json &values);

}//namespace server
}//namespace arbiterAI

#endif//_ARBITERAI_SERVER_SERVERSETTINGS_H_
