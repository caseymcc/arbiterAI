#include <gtest/gtest.h>

#include "originGuard.h"
#include "requestLimits.h"
#include "drainController.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace arbiterAI
{
namespace server
{
namespace
{

OriginPolicy trustedPolicy()
{
    return *parseOriginPolicy({{"allowed_origins", {"https://ui.test", "http://[::1]:8080"}}}).policy;
}

std::vector<std::string> headerValues(const httplib::Response &response, const std::string &name)
{
    std::vector<std::string> values;
    for(size_t i=0; i < response.get_header_value_count(name); ++i)
        values.push_back(response.get_header_value(name, "", i));
    std::sort(values.begin(), values.end());
    return values;
}

} // namespace

TEST(OriginGuardTest, SafeMethodsAreExempt)
{
    for(const std::string &method : {"GET", "HEAD", "OPTIONS"})
    {
        SCOPED_TRACE(method);
        EXPECT_TRUE(evaluateOrigin(OriginPolicy(), {method, "null", "cross-site", "api.test"}).allowed);
    }
}

TEST(OriginGuardTest, FetchMetadataControlsEveryWriteMethod)
{
    struct Case {
        std::string site;
        bool allowed;
    };
    for(const std::string &method : {"POST", "PUT", "DELETE", "PATCH", "FUTURE"})
    {
        for(const Case &test : std::vector<Case>{{"same-origin", true}, {"none", true}, {"same-site", false},
                {"cross-site", false}, {"unknown", false}, {"", false}, {"Same-Origin", false}})
        {
            for(const std::optional<std::string> &origin : std::vector<std::optional<std::string>>{
                    std::nullopt, "https://api.test", "https://other.test", "", "null"})
            {
                SCOPED_TRACE(method+"/"+test.site+"/"+origin.value_or("(absent)"));
                OriginDecision decision=evaluateOrigin(OriginPolicy(), {method, origin, test.site, "api.test"});
                EXPECT_EQ(decision.allowed, test.allowed);
                EXPECT_EQ(decision.reason.empty(), test.allowed);
            }
        }
    }
}

TEST(OriginGuardTest, NativeWritesWithNeitherHeaderPass)
{
    for(const std::string &method : {"POST", "PUT", "DELETE", "PATCH", "FUTURE"})
    {
        SCOPED_TRACE(method);
        EXPECT_TRUE(evaluateOrigin(OriginPolicy(), {method, std::nullopt, std::nullopt, std::nullopt}).allowed);
    }
}

TEST(OriginGuardTest, FallbackComparesParsedHostAndEffectivePort)
{
    struct Case {
        std::string origin;
        std::optional<std::string> host;
        bool allowed;
    };
    const std::vector<Case> cases={
        {"https://api.test", "api.test", true},
        {"HTTPS://API.TEST:443", "Api.Test", true},
        {"http://api.test:80", "api.test", true},
        {"http://api.test", "API.TEST:80", true},
        {"https://api.test", "api.test:443", true},
        {"https://api.test:00443", "api.test:443", true},
        {"https://api.test:8443", "api.test:8443", true},
        {"https://api.test:8443", "api.test", false},
        {"https://api.test", "api.test:80", false},
        {"http://api.test", "api.test:443", false},
        {"https://api.test", "api.test:8443", false},
        {"https://api.test:0", "api.test:0", true},
        {"http://[::1]:8080", "[::1]:8080", true},
        {"https://[2001:DB8::1]", "[2001:db8:0:0:0:0:0:1]:443", true},
        {"http://[::1]", "[::1]", true},
        {"http://127.0.0.1:8080", "127.0.0.1:8080", true},
        {"http://127.0.0.1:8080", "127.0.0.1:8081", false},
        {"http://999.999.999.999", "999.999.999.999", false},
        {"https://[::1]", "[::1]:80", false},
        {"https://api.test.evil.test", "api.test", false},
        {"https://evil-api.test", "api.test", false},
        {"https://api.test", "api.test.evil.test", false},
        {"https://api.test", "evil-api.test", false},
        {"https://api.test", std::nullopt, false},
        {"https://api.test", "", false},
        {"https://api.test", "api.test:", false},
        {"https://api.test", "api.test:443junk", false},
        {"https://api.test", "api.test,api.test", false},
        {"https://api.test", "api.test/path", false},
        {"https://api.test", "api.test:65536", false},
        {"https://api.test", "user@api.test", false},
        {"", "api.test", false},
        {"null", "api.test", false},
        {"https://api.test https://other.test", "api.test", false},
        {"https://api.test,https://other.test", "api.test", false},
        {"https://user:password@api.test", "api.test", false},
        {"https://api.test/path", "api.test", false},
        {"https://api.test/", "api.test", false},
        {"https://api.test?x=1", "api.test", false},
        {"https://api.test#x", "api.test", false},
        {"https://api.test:", "api.test", false},
        {"https://api.test:65536", "api.test", false},
        {"https://api.test:443:443", "api.test", false},
        {"https://[::1", "[::1]", false},
        {"https://::1", "[::1]", false},
        {"https://[invalid]", "[::1]", false},
        {"https://[fe80::1%25eth0]", "[fe80::1]", false},
        {"https://[::1]extra", "[::1]", false},
        {"ftp://api.test", "api.test", false},
        {"//api.test", "api.test", false},
        {" https://api.test", "api.test", false},
        {"https://api.test ", "api.test", false},
        {std::string("https://[::1")+'\0'+"evil]", "[::1]", false}
    };
    for(const Case &test : cases)
    {
        SCOPED_TRACE(test.origin+"/"+test.host.value_or("(absent)"));
        OriginDecision decision=evaluateOrigin(OriginPolicy(), {"POST", test.origin, std::nullopt, test.host});
        EXPECT_EQ(decision.allowed, test.allowed);
        EXPECT_EQ(decision.reason.empty(), test.allowed);
    }
}

TEST(OriginGuardTest, ExplicitOriginOverridesMetadataOnlyWithAMatchingOrigin)
{
    const OriginPolicy policy=trustedPolicy();
    struct Case {
        std::optional<std::string> origin;
        bool allowed;
    };
    for(const Case &test : std::vector<Case>{{"https://ui.test", true}, {"HTTPS://UI.TEST:443", true},
            {"http://[0:0:0:0:0:0:0:1]:8080", true}, {"http://ui.test", false},
            {"https://ui.test:8443", false}, {"https://ui.test.evil.test", false},
            {"https://evil-ui.test", false}, {"https://ui.test/path", false},
            {"https://user@ui.test", false}, {"null", false}, {"", false}, {std::nullopt, false}})
    {
        for(const std::string &site : {"cross-site", "same-site", "", "unknown"})
        {
            SCOPED_TRACE(test.origin.value_or("(absent)")+"/"+site);
            EXPECT_EQ(evaluateOrigin(policy, {"DELETE", test.origin, site, "internal.test:8080"}).allowed, test.allowed);
        }
    }
    EXPECT_FALSE(evaluateOrigin(policy, {"POST", std::nullopt, "cross-site", "ui.test"}).allowed);
}

TEST(OriginGuardTest, WildcardPermitsWritesWithOrWithoutOrigin)
{
    const OriginPolicy policy=*parseOriginPolicy({{"allowed_origins", {"*"}}}).policy;
    ASSERT_TRUE(policy.isWildcard());
    for(const std::optional<std::string> &origin : std::vector<std::optional<std::string>>{
            std::nullopt, "", "null", "https://other.test"})
    {
        for(const std::optional<std::string> &site : std::vector<std::optional<std::string>>{
                std::nullopt, "", "cross-site", "unknown"})
        {
            SCOPED_TRACE(origin.value_or("(absent)")+"/"+site.value_or("(absent)"));
            EXPECT_TRUE(evaluateOrigin(policy, {"PATCH", origin, site, "api.test"}).allowed);
        }
    }
}

TEST(OriginGuardTest, MissingOrEmptyConfigurationDefaultsToNoTrustedOrigins)
{
    for(const nlohmann::json &config : std::vector<nlohmann::json>{
            nlohmann::json::object(), {{"allowed_origins", nlohmann::json::array()}}})
    {
        OriginPolicyParseResult result=parseOriginPolicy(config);
        ASSERT_TRUE(result.policy) << result.error;
        EXPECT_TRUE(result.error.empty());
        EXPECT_FALSE(result.policy->isWildcard());
        EXPECT_FALSE(result.policy->allowsOrigin("https://ui.test"));
        EXPECT_FALSE(evaluateOrigin(*result.policy, {"POST", "https://ui.test", "cross-site", "api.test"}).allowed);
    }
}

TEST(OriginGuardTest, ConfigurationNormalizesFullOriginsAndSignalsWildcardWarning)
{
    OriginPolicyParseResult result=parseOriginPolicy({{"allowed_origins", {
        "HTTPS://UI.TEST:443", "http://ui.test:80", "http://[2001:DB8::1]:8080", "https://ui.test:8443"}}});
    ASSERT_TRUE(result.policy) << result.error;
    EXPECT_FALSE(result.policy->isWildcard());
    for(const std::string &origin : {"https://ui.test", "https://UI.TEST:443", "http://ui.test",
            "http://[2001:db8:0:0:0:0:0:1]:8080", "https://ui.test:8443"})
    {
        SCOPED_TRACE(origin);
        EXPECT_TRUE(result.policy->allowsOrigin(origin));
    }
    for(const std::string &origin : {"http://ui.test:443", "https://ui.test:80", "https://ui.test:8444",
            "https://other.test", "https://ui.test.evil.test"})
    {
        SCOPED_TRACE(origin);
        EXPECT_FALSE(result.policy->allowsOrigin(origin));
    }
    result=parseOriginPolicy({{"allowed_origins", {"https://ui.test", "*"}}});
    ASSERT_TRUE(result.policy);
    EXPECT_TRUE(result.policy->isWildcard());
    result=parseOriginPolicy({{"allowed_origins", {"*", "https://ui.test"}}});
    ASSERT_TRUE(result.policy);
    EXPECT_TRUE(result.policy->isWildcard());
}

TEST(OriginGuardTest, InvalidConfigurationFailsClosedEvenBesideWildcard)
{
    for(const nlohmann::json &config : std::vector<nlohmann::json>{
            nullptr, nlohmann::json::array(), {{"allowed_origins", nullptr}}, {{"allowed_origins", "*"}},
            {{"allowed_origins", 1}}, {{"allowed_origins", {true}}}, {{"allowed_origins", {1}}}})
    {
        SCOPED_TRACE(config.dump());
        OriginPolicyParseResult result=parseOriginPolicy(config);
        EXPECT_FALSE(result.policy);
        EXPECT_FALSE(result.error.empty());
    }
    for(const std::string &entry : {"", "null", "ui.test", "//ui.test", "ftp://ui.test", "https://*.test",
            "https://ui.test:*", "https://user@ui.test", "https://user:pass@ui.test",
            "https://ui.test/path", "https://ui.test/", "https://ui.test?query", "https://ui.test#fragment",
            "https://ui.test:65536", "https://ui.test:", "https://ui.test:-1", "https://ui.test:1x",
            "https://ui.test https://other.test", "https://ui.test,https://other.test", "https://",
            "https://[::1", "https://[xyz]", "https://::1", " https://ui.test", "https://ui.test ",
            "https://-ui.test", "https://ui..test", "http://999.999.999.999"})
    {
        SCOPED_TRACE(entry);
        OriginPolicyParseResult result=parseOriginPolicy({{"allowed_origins", {"*", entry}}});
        EXPECT_FALSE(result.policy);
        EXPECT_FALSE(result.error.empty());
    }
}

TEST(OriginGuardTest, HeaderExtractionPreservesEmptyAbsentAndMultipleValues)
{
    httplib::Request request;
    request.method="POST";
    OriginRequest headers=readOriginRequest(request);
    EXPECT_FALSE(headers.origin);
    EXPECT_FALSE(headers.fetchSite);
    EXPECT_FALSE(headers.host);
    request.headers.emplace("Origin", "");
    request.headers.emplace("Sec-Fetch-Site", "");
    request.headers.emplace("Host", "");
    headers=readOriginRequest(request);
    ASSERT_TRUE(headers.origin);
    ASSERT_TRUE(headers.fetchSite);
    ASSERT_TRUE(headers.host);
    EXPECT_EQ(*headers.origin, "");
    EXPECT_EQ(*headers.fetchSite, "");
    EXPECT_EQ(*headers.host, "");
    EXPECT_FALSE(evaluateOrigin(OriginPolicy(), headers).allowed);

    request.headers.clear();
    request.headers.emplace("Origin", "https://ui.test");
    request.headers.emplace("origin", "https://ui.test");
    request.headers.emplace("Host", "ui.test");
    EXPECT_FALSE(evaluateOrigin(trustedPolicy(), readOriginRequest(request)).allowed);
    httplib::Response response;
    applyCorsHeaders(trustedPolicy(), request, response);
    EXPECT_FALSE(response.has_header("Access-Control-Allow-Origin"));

    request.headers.clear();
    request.headers.emplace("Sec-Fetch-Site", "same-origin");
    request.headers.emplace("sec-fetch-site", "cross-site");
    EXPECT_FALSE(evaluateOrigin(OriginPolicy(), readOriginRequest(request)).allowed);

    request.headers.clear();
    request.headers.emplace("Origin", "https://api.test");
    request.headers.emplace("Host", "api.test");
    request.headers.emplace("host", "api.test");
    EXPECT_FALSE(evaluateOrigin(OriginPolicy(), readOriginRequest(request)).allowed);
}

TEST(OriginGuardTest, CorsReflectsValidatedOriginAndPreservesVaryTokens)
{
    httplib::Request request;
    request.method="OPTIONS";
    request.set_header("Origin", "HTTPS://UI.TEST:443");
    httplib::Response response;
    response.set_header("Vary", "Accept-Encoding, Accept-Language");
    handleOriginPreflight(trustedPolicy(), request, response);
    EXPECT_EQ(response.status, 204);
    EXPECT_EQ(response.get_header_value("Access-Control-Allow-Origin"), "HTTPS://UI.TEST:443");
    EXPECT_EQ(headerValues(response, "Vary"), (std::vector<std::string>{"Accept-Encoding, Accept-Language", "Origin"}));
    EXPECT_EQ(response.get_header_value("Access-Control-Allow-Methods"), "GET, HEAD, POST, PUT, PATCH, OPTIONS, DELETE");
    EXPECT_EQ(response.get_header_value("Access-Control-Allow-Headers"), "Content-Type, Authorization");
    EXPECT_EQ(response.get_header_value("Access-Control-Max-Age"), "86400");
    EXPECT_FALSE(response.has_header("Access-Control-Allow-Credentials"));
    applyCorsHeaders(trustedPolicy(), request, response);
    EXPECT_EQ(response.get_header_value_count("Access-Control-Allow-Origin"), 1u);
    EXPECT_EQ(response.get_header_value_count("Access-Control-Allow-Methods"), 1u);
    EXPECT_EQ(response.get_header_value_count("Access-Control-Allow-Headers"), 1u);
    EXPECT_EQ(headerValues(response, "Vary"), (std::vector<std::string>{"Accept-Encoding, Accept-Language", "Origin"}));
    httplib::Response existing;
    existing.set_header("Vary", "Accept-Encoding, oRiGiN");
    applyCorsHeaders(trustedPolicy(), request, existing);
    EXPECT_EQ(headerValues(existing, "Vary"), (std::vector<std::string>{"Accept-Encoding, oRiGiN"}));
    httplib::Response star;
    star.set_header("Vary", "*");
    applyCorsHeaders(trustedPolicy(), request, star);
    EXPECT_EQ(headerValues(star, "Vary"), (std::vector<std::string>{"*", "Origin"}));
}

TEST(OriginGuardTest, CorsDoesNotApproveUnlistedOrAbsentOrigins)
{
    for(const std::optional<std::string> &origin : std::vector<std::optional<std::string>>{
            std::nullopt, "", "null", "https://other.test", "https://api.test", "https://ui.test.evil.test", "https://ui.test/path"})
    {
        for(const std::string &method : {"OPTIONS", "GET", "POST"})
        {
            SCOPED_TRACE(origin.value_or("(absent)")+"/"+method);
            httplib::Request request;
            request.method=method;
            request.set_header("Host", "api.test");
            request.set_header("Sec-Fetch-Site", "same-origin");
            if(origin)
                request.headers.emplace("Origin", *origin);
            httplib::Response response;
            response.set_header("Vary", "Accept-Encoding");
            if(method == "OPTIONS")
            {
                handleOriginPreflight(trustedPolicy(), request, response);
                EXPECT_EQ(response.status, 204);
            }
            else
                applyCorsHeaders(trustedPolicy(), request, response);
            for(const std::string &header : {"Access-Control-Allow-Origin", "Access-Control-Allow-Methods",
                    "Access-Control-Allow-Headers", "Access-Control-Max-Age", "Access-Control-Allow-Credentials"})
                EXPECT_FALSE(response.has_header(header)) << header;
            EXPECT_EQ(headerValues(response, "Vary"), (std::vector<std::string>{"Accept-Encoding"}));
        }
    }
}

TEST(OriginGuardTest, CorsWildcardRetainsLegacyApproval)
{
    const OriginPolicy policy=*parseOriginPolicy({{"allowed_origins", {"*"}}}).policy;
    for(const std::optional<std::string> &origin : std::vector<std::optional<std::string>>{
            std::nullopt, "", "null", "https://other.test"})
    {
        httplib::Request request;
        request.method="OPTIONS";
        if(origin)
            request.headers.emplace("Origin", *origin);
        httplib::Response response;
        handleOriginPreflight(policy, request, response);
        EXPECT_EQ(response.status, 204);
        EXPECT_EQ(response.get_header_value("Access-Control-Allow-Origin"), "*");
        EXPECT_EQ(response.get_header_value("Access-Control-Allow-Headers"), "Content-Type, Authorization");
        EXPECT_EQ(response.get_header_value("Access-Control-Max-Age"), "86400");
        EXPECT_FALSE(response.has_header("Vary"));
        EXPECT_FALSE(response.has_header("Access-Control-Allow-Credentials"));
    }
}

TEST(OriginGuardTest, ContentTypeBodyAndForwardedHeadersDoNotChangePolicy)
{
    for(const std::string &contentType : {"", "text/plain", "application/json", "multipart/form-data; boundary=example"})
    {
        for(const std::string &body : {"", "example"})
        {
            SCOPED_TRACE(contentType+"/"+body);
            httplib::Request request;
            request.method="POST";
            request.body=body;
            if(!contentType.empty())
                request.set_header("Content-Type", contentType);
            request.set_header("Origin", "https://ui.test");
            request.set_header("Host", "api.test");
            request.set_header("X-Forwarded-Host", "ui.test");
            request.set_header("X-Forwarded-Proto", "https");
            request.set_header("Forwarded", "host=ui.test;proto=https");
            EXPECT_FALSE(evaluateOrigin(OriginPolicy(), readOriginRequest(request)).allowed);
            EXPECT_TRUE(evaluateOrigin(trustedPolicy(), readOriginRequest(request)).allowed);
            request.headers.erase("Origin");
            EXPECT_TRUE(evaluateOrigin(OriginPolicy(), readOriginRequest(request)).allowed);
        }
    }
}

TEST(OriginPolicyHookTest, DeniedWritesStopBeforeDrainFramingAndBodylessProcessing)
{
    RequestLimitsServer server;
    DrainController drain;
    httplib::Server::HandlerWithResponse hook=makeRequestPreRoutingHandler(server, OriginPolicy(), &drain);
    for(bool draining : {false, true})
    {
        if(draining)
            drain.beginDrain();
        for(const std::string &path : {"/api/server/config", "/api/updates/apply", "/api/updates/rollback",
                "/v1/chat/completions", "/future"})
        {
            for(const std::string &method : {"POST", "PUT", "DELETE", "PATCH", "FUTURE"})
            {
                for(const std::string &contentType : {"", "text/plain", "application/json", "multipart/form-data; boundary=test"})
                {
                    SCOPED_TRACE(path+"/"+method+"/"+contentType+"/draining="+std::to_string(draining));
                    httplib::Request request;
                    request.method=method;
                    request.path=path;
                    request.set_header("Origin", "https://untrusted.test");
                    request.set_header("Host", "api.test");
                    if(!contentType.empty())
                        request.set_header("Content-Type", contentType);
                    // Framing and encoding would independently refuse this request.
                    if(contentType=="application/json")
                    {
                        request.set_header("Transfer-Encoding", "chunked");
                        request.set_header("Content-Encoding", "gzip");
                        request.body="private payload";
                    }
                    const httplib::Headers headers=request.headers;
                    const std::string body=request.body;
                    httplib::Response response;
                    EXPECT_EQ(hook(request, response), httplib::Server::HandlerResponse::Handled);
                    EXPECT_EQ(response.status, 403);
                    EXPECT_EQ(response.get_header_value("Connection"), "close");
                    EXPECT_EQ(response.get_header_value("Content-Type"), "application/json");
                    nlohmann::json error=nlohmann::json::parse(response.body);
                    EXPECT_EQ(error["error"]["code"], "cross_origin_request");
                    EXPECT_EQ(error["error"]["type"], "invalid_request_error");
                    EXPECT_TRUE(error["error"]["param"].is_null());
                    EXPECT_FALSE(error["error"]["message"].get<std::string>().empty());
                    EXPECT_EQ(drain.inFlightRequests(), 0u);
                    EXPECT_EQ(request.headers, headers);
                    EXPECT_EQ(request.body, body);
                    drain.responseWritten();
                }
            }
        }
    }
}

TEST(OriginPolicyHookTest, AllowedRequestsCountAndKeepBodylessNativeCompatibility)
{
    RequestLimitsServer server;
    DrainController drain;
    httplib::Server::HandlerWithResponse hook=makeRequestPreRoutingHandler(server, trustedPolicy(), &drain);
    for(const std::string &method : {"POST", "PUT", "DELETE"})
    {
        for(const std::string &client : {"native", "trusted", "proxy"})
        {
            for(const std::string &contentType : {"", "text/plain", "application/json", "multipart/form-data; boundary=test"})
            {
                SCOPED_TRACE(method+"/"+client+"/"+contentType);
                httplib::Request request;
                request.method=method;
                request.path="/future";
                if(client!="native")
                {
                    request.set_header("Origin", client=="proxy"?"https://dashboard.test":"https://ui.test");
                    request.set_header("Host", "internal.test:8080");
                    request.set_header("Sec-Fetch-Site", client=="proxy"?"same-origin":"cross-site");
                }
                if(!contentType.empty())
                    request.set_header("Content-Type", contentType);
                httplib::Response response;
                EXPECT_EQ(hook(request, response), httplib::Server::HandlerResponse::Unhandled);
                EXPECT_EQ(drain.inFlightRequests(), 1u);
                EXPECT_EQ(request.get_header_value("Content-Length"), "0");
                EXPECT_TRUE(request.body.empty());
                drain.responseWritten();
                EXPECT_TRUE(drain.isIdle());
            }
        }
    }
}

TEST(OriginPolicyHookTest, AllowedRequestsStillReceiveDrainRefusal)
{
    RequestLimitsServer server;
    DrainController drain;
    drain.beginDrain();
    httplib::Server::HandlerWithResponse hook=makeRequestPreRoutingHandler(server, OriginPolicy(), &drain);
    httplib::Request request;
    request.method="POST";
    httplib::Response response;
    EXPECT_EQ(hook(request, response), httplib::Server::HandlerResponse::Handled);
    EXPECT_EQ(response.status, 503);
    EXPECT_EQ(nlohmann::json::parse(response.body)["error"]["code"], "server_shutting_down");
    EXPECT_EQ(drain.inFlightRequests(), 0u);
    EXPECT_FALSE(request.has_header("Content-Length"));
}

TEST(OriginPolicyHookTest, AllowedRequestsStillReachFramingGateAndPreserveFiniteBodies)
{
    RequestLimitsServer server;
    DrainController drain;
    httplib::Server::HandlerWithResponse hook=makeRequestPreRoutingHandler(server, OriginPolicy(), &drain);
    for(const std::string &framing : {"chunked", "gzip", "missing-patch-length", "finite"})
    {
        SCOPED_TRACE(framing);
        httplib::Request request;
        request.method=framing=="missing-patch-length"?"PATCH":"POST";
        request.body="multipart bytes";
        request.set_header("Content-Type", "multipart/form-data; boundary=test");
        if(framing=="chunked")
            request.set_header("Transfer-Encoding", "chunked");
        else if(framing=="gzip")
            request.set_header("Content-Encoding", "gzip");
        else if(framing=="finite")
            request.set_header("Content-Length", "15");
        httplib::Response response;
        EXPECT_EQ(hook(request, response), framing=="finite"?
            httplib::Server::HandlerResponse::Unhandled:httplib::Server::HandlerResponse::Handled);
        EXPECT_EQ(drain.inFlightRequests(), 1u);
        if(framing!="finite")
        {
            EXPECT_EQ(response.status, framing=="gzip"?415:411);
            EXPECT_EQ(nlohmann::json::parse(response.body)["error"]["code"],
                framing=="gzip"?"unsupported_content_encoding":"length_required");
        }
        else
            EXPECT_EQ(request.get_header_value("Content-Length"), "15");
        EXPECT_EQ(request.body, "multipart bytes");
        drain.responseWritten();
    }
}

TEST(OriginPolicyHookTest, HookOwnsImmutableStartupPolicy)
{
    RequestLimitsServer server;
    OriginPolicy policy=trustedPolicy();
    httplib::Server::HandlerWithResponse hook=makeRequestPreRoutingHandler(server, policy);
    policy=OriginPolicy();
    httplib::Request request;
    request.method="POST";
    request.set_header("Origin", "https://ui.test");
    request.set_header("Sec-Fetch-Site", "cross-site");
    httplib::Response response;
    EXPECT_EQ(hook(request, response), httplib::Server::HandlerResponse::Unhandled);
    EXPECT_EQ(request.get_header_value("Content-Length"), "0");
}

} // namespace server
} // namespace arbiterAI
