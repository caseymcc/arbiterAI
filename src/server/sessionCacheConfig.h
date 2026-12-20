#ifndef _ARBITERAI_SERVER_SESSIONCACHECONFIG_H_
#define _ARBITERAI_SERVER_SESSIONCACHECONFIG_H_

#include "arbiterAI/sessionCache.h"

#include <nlohmann/json_fwd.hpp>
#include <cstddef>
#include <string>

namespace arbiterAI
{
namespace server
{

// session_cache_ram_mb uses MiB; absence and explicit zero disable the cache.
bool parseSessionCacheRamCap(const nlohmann::json &config, size_t &bytes, std::string &error);
nlohmann::json sessionCacheToJson(const SessionCache::Snapshot &snapshot);

}
}

#endif//_ARBITERAI_SERVER_SESSIONCACHECONFIG_H_
