#include "sessionCacheConfig.h"

#include <nlohmann/json.hpp>
#include <cstdint>
#include <limits>

namespace arbiterAI
{
namespace server
{

bool parseSessionCacheRamCap(const nlohmann::json &config, size_t &bytes, std::string &error)
{
    constexpr size_t bytesPerMb=1024*1024;
    uint64_t megabytes=0;
    if(!config.is_object())
    {
        error="session_cache_ram_mb requires a JSON configuration object";
        return false;
    }
    if(config.contains("session_cache_ram_mb"))
    {
        const nlohmann::json &value=config.at("session_cache_ram_mb");
        if(!value.is_number_integer() || (!value.is_number_unsigned() && value.get<int64_t>()<0))
        {
            error="session_cache_ram_mb must be a nonnegative JSON integer representable in bytes";
            return false;
        }
        megabytes=value.get<uint64_t>();
        if(megabytes>std::numeric_limits<size_t>::max()/bytesPerMb)
        {
            error="session_cache_ram_mb must be a nonnegative JSON integer representable in bytes";
            return false;
        }
    }
    bytes=static_cast<size_t>(megabytes)*bytesPerMb;
    error.clear();
    return true;
}

nlohmann::json sessionCacheToJson(const SessionCache::Snapshot &snapshot)
{
    return {
        {"cap_bytes", snapshot.capBytes},
        {"retained_bytes", snapshot.retainedBytes},
        {"reserved_bytes", snapshot.reservedBytes},
        {"peak_owned_bytes", snapshot.peakOwnedBytes},
        {"entries", snapshot.entries},
        {"hits", snapshot.hits},
        {"misses", snapshot.misses},
        {"evictions", snapshot.evictions},
        {"save_failures", snapshot.saveFailures},
        {"restore_failures", snapshot.restoreFailures},
        {"saves", snapshot.saves},
        {"portable_saves", snapshot.portableSaves},
        {"saved_bytes", snapshot.savedBytes},
        {"restored_bytes", snapshot.restoredBytes},
        {"save_attempts", snapshot.saveAttempts},
        {"restore_attempts", snapshot.restoreAttempts},
        {"boundary_stops", snapshot.boundaryStops},
        {"save_ms", snapshot.saveMs},
        {"restore_ms", snapshot.restoreMs},
        {"boundary_ms", snapshot.boundaryMs}
    };
}

}
}
