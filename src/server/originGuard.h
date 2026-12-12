#ifndef _ARBITERAI_SERVER_ORIGINGUARD_H_
#define _ARBITERAI_SERVER_ORIGINGUARD_H_

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace arbiterAI
{
namespace server
{

struct OriginPolicyParseResult;

class OriginPolicy {
public:
    OriginPolicy()=default;

    bool isWildcard() const;
    bool allowsOrigin(const std::string &origin) const;

private:
    bool m_wildcard=false;
    std::vector<std::string> m_origins;

    friend OriginPolicyParseResult parseOriginPolicy(const nlohmann::json &serverConfig);
};

struct OriginPolicyParseResult {
    std::optional<OriginPolicy> policy;
    std::string error;
};

// Absent and present-but-empty headers have different policy meanings.
struct OriginRequest {
    std::string method;
    std::optional<std::string> origin;
    std::optional<std::string> fetchSite;
    std::optional<std::string> host;
};

struct OriginDecision {
    bool allowed;
    std::string reason;
};

OriginPolicyParseResult parseOriginPolicy(const nlohmann::json &serverConfig);
OriginDecision evaluateOrigin(const OriginPolicy &policy, const OriginRequest &request);
OriginRequest readOriginRequest(const httplib::Request &request);

void applyCorsHeaders(const OriginPolicy &policy, const httplib::Request &request, httplib::Response &response);
void handleOriginPreflight(const OriginPolicy &policy, const httplib::Request &request, httplib::Response &response);

} // namespace server
} // namespace arbiterAI

#endif//_ARBITERAI_SERVER_ORIGINGUARD_H_
