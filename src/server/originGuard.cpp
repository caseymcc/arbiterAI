#include "originGuard.h"

#include <algorithm>
#include <array>

#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

namespace arbiterAI
{
namespace server
{
namespace
{

struct Authority {
    std::string host;
    std::optional<unsigned> port;
};

struct Origin {
    std::string scheme;
    Authority authority;
    unsigned port;

    std::string key() const
    {
        return scheme+"://"+authority.host+":"+std::to_string(port);
    }
};

std::string lowerAscii(std::string value)
{
    for(char &c : value)
    {
        if(c >= 'A' && c <= 'Z')
            c=static_cast<char>(c+('a'-'A'));
    }
    return value;
}

bool asciiDigit(char c)
{
    return c >= '0' && c <= '9';
}

bool validHostname(const std::string &host)
{
    if(host.empty() || host.size() > 253)
        return false;
    size_t end=host.size();
    if(host.back() == '.')
        --end;
    size_t labelStart=0;
    for(size_t i=0; i <= end; ++i)
    {
        if(i == end || host[i] == '.')
        {
            if(i == labelStart || i-labelStart > 63 || host[labelStart] == '-' || host[i-1] == '-')
                return false;
            labelStart=i+1;
        }
        else if(!((host[i] >= 'a' && host[i] <= 'z') || asciiDigit(host[i]) || host[i] == '-'))
            return false;
    }
    return true;
}

std::optional<Authority> parseAuthority(const std::string &value)
{
    if(value.empty())
        return std::nullopt;
    Authority result;
    size_t portStart=std::string::npos;
    if(value.front() == '[')
    {
        size_t close=value.find(']');
        if(close == std::string::npos)
            return std::nullopt;
        std::string address=value.substr(1, close-1);
        std::array<unsigned char, 16> bytes{};
        if(address.find_first_not_of("0123456789abcdefABCDEF:.") != std::string::npos ||
           inet_pton(AF_INET6, address.c_str(), bytes.data()) != 1)
            return std::nullopt;
        // Compare IPv6 by address, including equivalent compressed spellings.
        static const char hex[]="0123456789abcdef";
        result.host="[";
        for(unsigned char byte : bytes)
        {
            result.host+=hex[byte >> 4];
            result.host+=hex[byte & 15];
        }
        result.host+="]";
        if(close+1 < value.size())
        {
            if(value[close+1] != ':')
                return std::nullopt;
            portStart=close+2;
        }
    }
    else
    {
        size_t colon=value.find(':');
        result.host=lowerAscii(value.substr(0, colon));
        if(!validHostname(result.host))
            return std::nullopt;
        if(result.host.find_first_not_of("0123456789.") == std::string::npos)
        {
            std::array<unsigned char, 4> bytes{};
            if(inet_pton(AF_INET, result.host.c_str(), bytes.data()) != 1)
                return std::nullopt;
        }
        if(colon != std::string::npos)
            portStart=colon+1;
    }
    if(portStart != std::string::npos)
    {
        if(portStart == value.size())
            return std::nullopt;
        unsigned port=0;
        for(size_t i=portStart; i < value.size(); ++i)
        {
            if(!asciiDigit(value[i]))
                return std::nullopt;
            port=port*10+static_cast<unsigned>(value[i]-'0');
            if(port > 65535)
                return std::nullopt;
        }
        result.port=port;
    }
    return result;
}

std::optional<Origin> parseOrigin(const std::string &value)
{
    size_t separator=value.find("://");
    if(separator == std::string::npos)
        return std::nullopt;
    std::string scheme=lowerAscii(value.substr(0, separator));
    if(scheme != "http" && scheme != "https")
        return std::nullopt;
    std::optional<Authority> authority=parseAuthority(value.substr(separator+3));
    if(!authority)
        return std::nullopt;
    unsigned port=authority->port.value_or(scheme == "https" ? 443 : 80);
    return Origin{scheme, *authority, port};
}

std::optional<std::string> readHeader(const httplib::Request &request, const std::string &name)
{
    size_t count=request.get_header_value_count(name);
    if(count == 0)
        return std::nullopt;
    std::string value=request.get_header_value(name);
    for(size_t i=1; i < count; ++i)
        value+=","+request.get_header_value(name, "", i);
    return value;
}

void appendVaryOrigin(httplib::Response &response)
{
    for(const auto &header : response.headers)
    {
        if(lowerAscii(header.first) != "vary")
            continue;
        size_t start=0;
        do
        {
            size_t end=header.second.find(',', start);
            std::string token=header.second.substr(start, end-start);
            size_t first=token.find_first_not_of(" \t");
            size_t last=token.find_last_not_of(" \t");
            if(first != std::string::npos)
            {
                token=lowerAscii(token.substr(first, last-first+1));
                if(token == "origin")
                    return;
            }
            if(end == std::string::npos)
                break;
            start=end+1;
        } while(true);
    }
    response.set_header("Vary", "Origin");
}

} // namespace

bool OriginPolicy::isWildcard() const
{
    return m_wildcard;
}

bool OriginPolicy::allowsOrigin(const std::string &origin) const
{
    std::optional<Origin> parsed=parseOrigin(origin);
    return parsed && std::find(m_origins.begin(), m_origins.end(), parsed->key()) != m_origins.end();
}

OriginPolicyParseResult parseOriginPolicy(const nlohmann::json &serverConfig)
{
    if(!serverConfig.is_object())
        return {std::nullopt, "Server config must be an object"};
    OriginPolicy policy;
    if(!serverConfig.contains("allowed_origins"))
        return {policy, ""};
    const nlohmann::json &entries=serverConfig["allowed_origins"];
    if(!entries.is_array())
        return {std::nullopt, "allowed_origins must be an array of HTTP(S) origins"};
    for(size_t i=0; i < entries.size(); ++i)
    {
        std::string error="allowed_origins["+std::to_string(i)+"] must be a full HTTP(S) origin or '*'";
        if(!entries[i].is_string())
            return {std::nullopt, error};
        std::string value=entries[i].get<std::string>();
        if(value == "*")
        {
            policy.m_wildcard=true;
            continue;
        }
        std::optional<Origin> origin=parseOrigin(value);
        if(!origin)
            return {std::nullopt, error};
        policy.m_origins.push_back(origin->key());
    }
    return {policy, ""};
}

OriginDecision evaluateOrigin(const OriginPolicy &policy, const OriginRequest &request)
{
    if(request.method == "GET" || request.method == "HEAD" || request.method == "OPTIONS")
        return {true, ""};
    if(policy.isWildcard() || (request.origin && policy.allowsOrigin(*request.origin)))
        return {true, ""};
    if(request.fetchSite)
    {
        if(*request.fetchSite == "same-origin" || *request.fetchSite == "none")
            return {true, ""};
        return {false, "Sec-Fetch-Site does not establish a same-origin request"};
    }
    if(request.origin)
    {
        std::optional<Origin> origin=parseOrigin(*request.origin);
        std::optional<Authority> host=request.host ? parseAuthority(*request.host) : std::nullopt;
        if(origin && host && origin->authority.host == host->host &&
           origin->port == host->port.value_or(origin->scheme == "https" ? 443 : 80))
            return {true, ""};
        return {false, "Origin does not match Host or an allowed origin"};
    }
    return {true, ""};
}

OriginRequest readOriginRequest(const httplib::Request &request)
{
    return {request.method, readHeader(request, "Origin"), readHeader(request, "Sec-Fetch-Site"), readHeader(request, "Host")};
}

void applyCorsHeaders(const OriginPolicy &policy, const httplib::Request &request, httplib::Response &response)
{
    response.headers.erase("Access-Control-Allow-Origin");
    response.headers.erase("Access-Control-Allow-Methods");
    response.headers.erase("Access-Control-Allow-Headers");
    if(policy.isWildcard())
        response.set_header("Access-Control-Allow-Origin", "*");
    else
    {
        std::optional<std::string> origin=readHeader(request, "Origin");
        if(!origin || !policy.allowsOrigin(*origin))
            return;
        response.set_header("Access-Control-Allow-Origin", *origin);
        appendVaryOrigin(response);
    }
    response.set_header("Access-Control-Allow-Methods", "GET, HEAD, POST, PUT, PATCH, OPTIONS, DELETE");
    response.set_header("Access-Control-Allow-Headers", "Content-Type, Authorization");
}

void handleOriginPreflight(const OriginPolicy &policy, const httplib::Request &request, httplib::Response &response)
{
    response.headers.erase("Access-Control-Max-Age");
    applyCorsHeaders(policy, request, response);
    if(response.has_header("Access-Control-Allow-Origin"))
        response.set_header("Access-Control-Max-Age", "86400");
    response.status=204;
}

} // namespace server
} // namespace arbiterAI
