#include "serverSettings.h"
#include "sessionCacheConfig.h"

#include "arbiterAI/hardwareDetector.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/storageManager.h"

#include <spdlog/spdlog.h>

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>

namespace arbiterAI
{
namespace server
{

namespace
{

const double BytesPerMb=1024.0*1024.0;

std::mutex g_startupMutex;
nlohmann::json g_startupConfig=nlohmann::json::object();

ServerSetting integer(const std::string &key, const std::string &group, const std::string &label, long long defaultValue,
    bool live, long long minimum, long long maximum=0)
{
    ServerSetting setting;
    setting.key=key;
    setting.group=group;
    setting.label=label;
    setting.type=SettingType::Integer;
    setting.defaultValue=defaultValue;
    setting.live=live;
    setting.minimum=minimum;
    setting.maximum=maximum;
    return setting;
}

ServerSetting text(const std::string &key, const std::string &group, const std::string &label, const std::string &defaultValue,
    bool live, bool required)
{
    ServerSetting setting;
    setting.key=key;
    setting.group=group;
    setting.label=label;
    setting.type=SettingType::Text;
    setting.defaultValue=defaultValue;
    setting.live=live;
    setting.required=required;
    return setting;
}

ServerSetting flag(const std::string &key, const std::string &group, const std::string &label, bool defaultValue, bool live)
{
    ServerSetting setting;
    setting.key=key;
    setting.group=group;
    setting.label=label;
    setting.type=SettingType::Flag;
    setting.defaultValue=defaultValue;
    setting.live=live;
    return setting;
}

ServerSetting choice(const std::string &key, const std::string &group, const std::string &label, const std::string &defaultValue,
    bool live, const std::vector<std::string> &choices)
{
    ServerSetting setting;
    setting.key=key;
    setting.group=group;
    setting.label=label;
    setting.type=SettingType::Choice;
    setting.defaultValue=defaultValue;
    setting.live=live;
    setting.choices=choices;
    return setting;
}

const ServerSetting *findSetting(const std::string &key)
{
    for(const ServerSetting &setting:serverSettings())
    {
        if(setting.key==key)
            return &setting;
    }
    return nullptr;
}

/// the value at dotted \p key, or null
const nlohmann::json *valueAt(const nlohmann::json &config, const std::string &key)
{
    const nlohmann::json *node=&config;
    size_t start=0;
    while(true)
    {
        size_t dot=key.find('.', start);
        std::string part=key.substr(start, dot==std::string::npos?std::string::npos:dot-start);
        if(!node->is_object() || !node->contains(part))
            return nullptr;
        node=&(*node)[part];
        if(dot==std::string::npos)
            return node;
        start=dot+1;
    }
}

void setValueAt(nlohmann::json &config, const std::string &key, const nlohmann::json &value)
{
    nlohmann::json *node=&config;
    size_t start=0;
    while(true)
    {
        size_t dot=key.find('.', start);
        std::string part=key.substr(start, dot==std::string::npos?std::string::npos:dot-start);
        if(dot==std::string::npos)
        {
            (*node)[part]=value;
            return;
        }
        if(!node->contains(part) || !(*node)[part].is_object())
            (*node)[part]=nlohmann::json::object();
        node=&(*node)[part];
        start=dot+1;
    }
}

nlohmann::json valueOrDefault(const nlohmann::json &config, const ServerSetting &setting)
{
    const nlohmann::json *value=valueAt(config, setting.key);
    return value?*value:setting.defaultValue;
}

bool validate(const ServerSetting &setting, const nlohmann::json &value, std::string &error)
{
    switch(setting.type)
    {
    case SettingType::Integer:
    {
        if(!value.is_number_integer())
        {
            error=setting.key+" must be a whole number";
            return false;
        }
        if(value.is_number_unsigned() && value.get<uint64_t>()>static_cast<uint64_t>(std::numeric_limits<long long>::max()))
        {
            error=setting.key+" is too large";
            return false;
        }
        long long number=value.get<long long>();
        if(number<setting.minimum || (setting.maximum>0 && number>setting.maximum))
        {
            error=setting.key+" must be at least "+std::to_string(setting.minimum)
                +(setting.maximum>0?" and at most "+std::to_string(setting.maximum):std::string());
            return false;
        }
        if(setting.key=="session_cache_ram_mb")
        {
            size_t bytes=0;
            return parseSessionCacheRamCap(nlohmann::json{{"session_cache_ram_mb", value}}, bytes, error);
        }
        return true;
    }
    case SettingType::Text:
    {
        if(!value.is_string())
        {
            error=setting.key+" must be a string";
            return false;
        }
        const std::string &textValue=value.get_ref<const std::string &>();
        if(setting.required && textValue.empty())
        {
            error=setting.key+" may not be empty";
            return false;
        }
        int64_t bytes=0;
        if(setting.key=="storage.limit" && !parseStorageLimit(textValue, bytes))
        {
            error="storage.limit must be 0 or a size such as 500G, 800M or a number of bytes";
            return false;
        }
        return true;
    }
    case SettingType::Flag:
        if(!value.is_boolean())
        {
            error=setting.key+" must be true or false";
            return false;
        }
        return true;
    case SettingType::Choice:
        if(value.is_string())
        {
            for(const std::string &option:setting.choices)
            {
                if(option==value.get<std::string>())
                    return true;
            }
        }
        error=setting.key+" must be one of the listed choices";
        return false;
    }
    return false;
}

const char *typeName(SettingType type)
{
    switch(type)
    {
    case SettingType::Integer: return "integer";
    case SettingType::Text: return "text";
    case SettingType::Flag: return "flag";
    case SettingType::Choice: return "choice";
    }
    return "text";
}

std::string displayValue(const nlohmann::json &value)
{
    if(value.is_string())
        return value.get<std::string>().empty()?std::string("(none)"):value.get<std::string>();
    if(value.is_boolean())
        return value.get<bool>()?"yes":"no";
    return value.dump();
}

std::string mib(double bytes)
{
    double mb=bytes/BytesPerMb;
    char buffer[64];
    if(mb>=1024.0)
        std::snprintf(buffer, sizeof(buffer), "%.1f GiB", mb/1024.0);
    else
        std::snprintf(buffer, sizeof(buffer), "%.0f MiB", mb);
    return buffer;
}

const char *levelName(spdlog::level::level_enum level)
{
    switch(level)
    {
    case spdlog::level::trace: return "trace";
    case spdlog::level::debug: return "debug";
    case spdlog::level::info: return "info";
    case spdlog::level::warn: return "warn";
    case spdlog::level::err: return "error";
    case spdlog::level::critical: return "critical";
    default: return "off";
    }
}

spdlog::level::level_enum levelFromName(const std::string &name)
{
    if(name=="trace") return spdlog::level::trace;
    if(name=="debug") return spdlog::level::debug;
    if(name=="warn") return spdlog::level::warn;
    if(name=="error") return spdlog::level::err;
    return spdlog::level::info;
}

/// what the running server uses for a live setting
std::string liveInUse(const std::string &key)
{
    if(key=="session_cache_ram_mb")
    {
        SessionCache::Snapshot cache=ModelRuntime::instance().getSessionCacheSnapshot();
        if(cache.capBytes==0)
            return "off";
        return mib(static_cast<double>(cache.capBytes))+", "+mib(static_cast<double>(cache.retainedBytes))
            +" held in "+std::to_string(cache.entries)+" entries";
    }
    if(key=="ram_budget_mb")
        return std::to_string(ModelRuntime::instance().getReadyRamBudget())+" MB";
    if(key=="max_concurrent_downloads")
        return std::to_string(ModelRuntime::instance().getMaxConcurrentDownloads());
    if(key=="storage.limit")
    {
        int64_t limit=StorageManager::instance().getStorageLimit();
        return limit>0?mib(static_cast<double>(limit)):std::string("none");
    }
    CleanupPolicy policy=StorageManager::instance().getCleanupPolicy();
    if(key=="storage.cleanup_enabled")
        return policy.enabled?"yes":"no";
    if(key=="storage.cleanup_max_age_days")
        return std::to_string(policy.maxAge.count()/24)+" days";
    if(key=="storage.cleanup_interval_hours")
        return std::to_string(policy.checkInterval.count())+" hours";
    if(key=="logging.level")
        return levelName(spdlog::get_level());
    return "";
}

}//namespace

const std::vector<ServerSetting> &serverSettings()
{
    static const std::vector<ServerSetting> settings={
        integer("session_cache_ram_mb", "Memory", "Prompt cache in host RAM, MiB (0: off)", 0, true, 0),
        integer("ram_budget_mb", "Memory", "RAM for ready models, MB (0: half the RAM)", 0, true, 0),
        integer("max_concurrent_downloads", "Downloads and storage", "Downloads at once", 2, true, 1, 64),
        text("storage.limit", "Downloads and storage", "Storage limit for models (0: none; e.g. 500G)", "0", true, false),
        flag("storage.cleanup_enabled", "Downloads and storage", "Delete models that go unused", true, true),
        integer("storage.cleanup_max_age_days", "Downloads and storage", "Unused for, days", 30, true, 1),
        integer("storage.cleanup_interval_hours", "Downloads and storage", "Look for unused models every, hours", 24, true, 1),
        choice("logging.level", "Logging", "Log level", "info", true, {"trace", "debug", "info", "warn", "error"}),
        text("logging.directory", "Logging", "Log file directory (empty: no files)", "", false, false),
        integer("logging.rotate_hour", "Logging", "New log file at hour (0-23)", 0, false, 0, 23),
        integer("logging.retain_days", "Logging", "Keep log files for, days", 7, false, 1),
        text("host", "Network", "Listen address", "0.0.0.0", false, true),
        integer("port", "Network", "Port", 8080, false, 1, 65535),
        integer("max_request_body_mb", "Network", "Largest request body, MiB", 32, false, 1, 1048576),
        text("models_dir", "Paths", "Model files directory", "/models", false, true)
    };
    return settings;
}

bool parseStorageLimit(const std::string &text, int64_t &bytes)
{
    bytes=0;
    if(text.empty() || text=="0")
        return true;

    double scale=1.0;
    std::string number=text;
    char suffix=text.back();
    if(suffix=='G' || suffix=='g')
        scale=1073741824.0;
    else if(suffix=='M' || suffix=='m')
        scale=1048576.0;
    else if(suffix=='K' || suffix=='k')
        scale=1024.0;
    if(scale!=1.0)
        number.pop_back();
    if(number.empty() || number.find_first_not_of("0123456789.")!=std::string::npos)
        return false;

    errno=0;
    char *end=nullptr;
    double value=std::strtod(number.c_str(), &end);
    if(errno!=0 || end!=number.c_str()+number.size() || !std::isfinite(value))
        return false;
    double total=value*scale;
    if(total<0.0 || total>static_cast<double>(std::numeric_limits<int64_t>::max()/2))
        return false;
    bytes=static_cast<int64_t>(total);
    return true;
}

void setStartupServerConfig(const nlohmann::json &config)
{
    std::lock_guard<std::mutex> lock(g_startupMutex);
    g_startupConfig=config.is_object()?config:nlohmann::json::object();
}

nlohmann::json serverSettingsJson(const nlohmann::json &config)
{
    nlohmann::json startup;
    {
        std::lock_guard<std::mutex> lock(g_startupMutex);
        startup=g_startupConfig;
    }

    nlohmann::json list=nlohmann::json::array();
    for(const ServerSetting &setting:serverSettings())
    {
        nlohmann::json value=valueOrDefault(config, setting);
        nlohmann::json entry={
            {"key", setting.key},
            {"group", setting.group},
            {"label", setting.label},
            {"type", typeName(setting.type)},
            {"default", setting.defaultValue},
            {"value", value},
            {"applies", setting.live?"now":"restart"}
        };
        if(setting.type==SettingType::Integer)
        {
            entry["minimum"]=setting.minimum;
            if(setting.maximum>0)
                entry["maximum"]=setting.maximum;
        }
        if(setting.type==SettingType::Choice)
            entry["choices"]=setting.choices;
        if(setting.live)
        {
            entry["in_use"]=liveInUse(setting.key);
            entry["restart_pending"]=false;
        }
        else
        {
            nlohmann::json running=valueOrDefault(startup, setting);
            entry["in_use"]=displayValue(running);
            entry["restart_pending"]=running!=value;
        }
        list.push_back(entry);
    }
    return list;
}

bool mergeServerSettings(nlohmann::json &config, const nlohmann::json &values, std::string &error, std::string &param)
{
    if(!values.is_object())
    {
        error="'settings' must be an object of setting keys and values";
        param="settings";
        return false;
    }
    for(auto it=values.begin(); it!=values.end(); ++it)
    {
        const ServerSetting *setting=findSetting(it.key());
        param=it.key();
        if(!setting)
        {
            error="Unknown server setting '"+it.key()+"'";
            return false;
        }
        if(!validate(*setting, it.value(), error))
            return false;
    }
    for(auto it=values.begin(); it!=values.end(); ++it)
        setValueAt(config, it.key(), it.value());
    error.clear();
    param.clear();
    return true;
}

void applyLiveServerSettings(const nlohmann::json &values)
{
    if(!values.is_object())
        return;
    for(auto it=values.begin(); it!=values.end(); ++it)
    {
        const ServerSetting *setting=findSetting(it.key());
        if(!setting || !setting->live)
            continue;
        const std::string &key=it.key();
        const nlohmann::json &value=it.value();

        if(key=="session_cache_ram_mb")
        {
            size_t bytes=0;
            std::string error;
            if(parseSessionCacheRamCap(nlohmann::json{{"session_cache_ram_mb", value}}, bytes, error))
                ModelRuntime::instance().setSessionCacheRamCap(bytes);
        }
        else if(key=="ram_budget_mb")
        {
            int mb=static_cast<int>(value.get<long long>());
            if(mb<=0)
                mb=HardwareDetector::instance().getSystemInfo().totalRamMb/2;
            ModelRuntime::instance().setReadyRamBudget(mb);
        }
        else if(key=="max_concurrent_downloads")
            ModelRuntime::instance().setMaxConcurrentDownloads(static_cast<int>(value.get<long long>()));
        else if(key=="storage.limit")
        {
            int64_t bytes=0;
            if(parseStorageLimit(value.get<std::string>(), bytes))
                StorageManager::instance().setStorageLimit(bytes);
        }
        else if(key=="logging.level")
        {
            spdlog::level::level_enum level=levelFromName(value.get<std::string>());
            spdlog::set_level(level);
            spdlog::default_logger()->set_level(level);
        }
        else if(key.rfind("storage.cleanup_", 0)==0)
        {
            CleanupPolicy policy=StorageManager::instance().getCleanupPolicy();
            if(key=="storage.cleanup_enabled")
                policy.enabled=value.get<bool>();
            else if(key=="storage.cleanup_max_age_days")
                policy.maxAge=std::chrono::hours(value.get<long long>()*24);
            else if(key=="storage.cleanup_interval_hours")
                policy.checkInterval=std::chrono::hours(value.get<long long>());
            StorageManager::instance().setCleanupPolicy(policy);
        }
        spdlog::info("Server setting {} set to {}", key, value.dump());
    }
}

}//namespace server
}//namespace arbiterAI
