#include "requestLimits.h"

#include "drainController.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <string>
#include <limits>
#include <cstdint>

namespace arbiterAI
{
namespace server
{
namespace
{

void setRequestError(httplib::Response &res, const std::string &message, const std::string &code)
{
    nlohmann::json body={{"error", {
        {"message", message},
        {"type", "invalid_request_error"},
        {"param", nullptr},
        {"code", code}
    }}};
    res.set_content(body.dump(), "application/json");
}

bool isIdentity(const std::string &value)
{
    size_t begin=0;
    while(true)
    {
        size_t end=value.find(',', begin);
        std::string token=value.substr(begin, end==std::string::npos?end:end-begin);
        size_t first=token.find_first_not_of(" \t");
        if(first==std::string::npos)
            return false;
        size_t last=token.find_last_not_of(" \t");
        token=token.substr(first, last-first+1);
        for(char &ch:token)
        {
            if(ch>='A' && ch<='Z')
                ch=static_cast<char>(ch-'A'+'a');
        }
        if(token!="identity")
            return false;
        if(end==std::string::npos)
            return true;
        begin=end+1;
    }
}

} // anonymous namespace

bool parseRequestBodyLimit(const nlohmann::json &config, size_t &byteLimit, std::string &error)
{
    constexpr size_t bytesPerMb=1024*1024;
    uint64_t megabytes=32;
    if(config.contains("max_request_body_mb"))
    {
        const nlohmann::json &value=config.at("max_request_body_mb");
        if(!value.is_number_integer() || (!value.is_number_unsigned() && value.get<int64_t>()<=0))
        {
            error="max_request_body_mb must be a positive JSON integer representable in bytes";
            return false;
        }
        megabytes=value.get<uint64_t>();
        if(megabytes==0 || megabytes>std::numeric_limits<size_t>::max()/bytesPerMb)
        {
            error="max_request_body_mb must be a positive JSON integer representable in bytes";
            return false;
        }
    }
    byteLimit=static_cast<size_t>(megabytes)*bytesPerMb;
    error.clear();
    return true;
}

thread_local bool RequestLimitsServer::s_closeAfterResponse=false;

void RequestLimitsServer::closeAfterResponse(httplib::Response &res)
{
    res.set_header("Connection", "close");
    s_closeAfterResponse=true;
}

httplib::Server::HandlerResponse RequestLimitsServer::requestGate(const httplib::Request &req, httplib::Response &res)
{
    if(req.has_header("Transfer-Encoding"))
    {
        res.status=411;
        setRequestError(res, "Transfer-Encoding is not supported; send a finite body with Content-Length.", "length_required");
        closeAfterResponse(res);
        return httplib::Server::HandlerResponse::Handled;
    }

    size_t encodingCount=req.get_header_value_count("Content-Encoding");
    for(size_t index=0; index<encodingCount; ++index)
    {
        if(!isIdentity(req.get_header_value("Content-Encoding", "", index)))
        {
            res.status=415;
            setRequestError(res, "Content-Encoding is not supported; only identity is accepted.", "unsupported_content_encoding");
            closeAfterResponse(res);
            return httplib::Server::HandlerResponse::Handled;
        }
    }

    // Without a length, pinned httplib reads PATCH until EOF without a cap.
    if(req.method=="PATCH" && !req.has_header("Content-Length"))
    {
        res.status=411;
        setRequestError(res, "PATCH requires Content-Length; send a finite body.", "length_required");
        closeAfterResponse(res);
        return httplib::Server::HandlerResponse::Handled;
    }
    return httplib::Server::HandlerResponse::Unhandled;
}

bool RequestLimitsServer::process_and_close_socket(socket_t sock)
{
    // Keep the pinned httplib socket lifecycle and timeouts, but propagate the
    // gate's decision into the loop's connection_closed flag after writing.
    std::string remoteAddr;
    int remotePort=0;
    httplib::detail::get_remote_ip_and_port(sock, remoteAddr, remotePort);
    std::string localAddr;
    int localPort=0;
    httplib::detail::get_local_ip_and_port(sock, localAddr, localPort);

    bool result=httplib::detail::process_server_socket(
        svr_sock_, sock, keep_alive_max_count_, keep_alive_timeout_sec_,
        read_timeout_sec_, read_timeout_usec_, write_timeout_sec_, write_timeout_usec_,
        [&](httplib::Stream &stream, bool closeConnection, bool &connectionClosed)
        {
            s_closeAfterResponse=false;
            bool handled=process_request(stream, remoteAddr, remotePort, localAddr, localPort,
                closeConnection, connectionClosed, nullptr);
            connectionClosed=connectionClosed||s_closeAfterResponse;
            return handled;
        });
    httplib::detail::shutdown_socket(sock);
    httplib::detail::close_socket(sock);
    return result;
}

void configureRequestLimits(RequestLimitsServer &server, size_t byteLimit, DrainController *drainController,
    const OriginPolicy &originPolicy)
{
    server.set_payload_max_length(byteLimit);
    server.set_error_handler([byteLimit](const httplib::Request &, httplib::Response &res) -> httplib::Server::HandlerResponse
    {
        if(res.status<400 || res.status>=500 || !res.body.empty()
            || res.content_provider_ || res.content_length_>0 || !res.file_content_path_.empty())
            return httplib::Server::HandlerResponse::Unhandled;

        if(res.status==413)
        {
            setRequestError(res, "Request body exceeds the configured limit of "+std::to_string(byteLimit)
                +" bytes (max_request_body_mb).", "request_too_large");
        }
        else
        {
            setRequestError(res, httplib::status_message(res.status), "http_error");
        }
        return httplib::Server::HandlerResponse::Handled;
    });

    if(drainController)
        drainController->attach(server);
    server.set_pre_routing_handler(makeRequestPreRoutingHandler(server, originPolicy, drainController));
}

httplib::Server::HandlerWithResponse makeRequestPreRoutingHandler(RequestLimitsServer &server,
    const OriginPolicy &originPolicy, DrainController *drainController)
{
    return [&server, originPolicy, drainController](const httplib::Request &req, httplib::Response &res)
    {
        OriginDecision decision=evaluateOrigin(originPolicy, readOriginRequest(req));
        if(!decision.allowed)
        {
            res.status=403;
            server.closeAfterResponse(res);
            setRequestError(res, "Cross-origin request refused: "+decision.reason
                +". Configure allowed_origins to trust another browser origin.", "cross_origin_request");
            spdlog::warn("Refused browser-origin request {} {}: {}", req.method, req.path, decision.reason);
            return httplib::Server::HandlerResponse::Handled;
        }
        if(drainController && drainController->gate(req, res)==httplib::Server::HandlerResponse::Handled)
            return httplib::Server::HandlerResponse::Handled;

        if(server.requestGate(req, res)==httplib::Server::HandlerResponse::Handled)
            return httplib::Server::HandlerResponse::Handled;

        if((req.method=="POST" || req.method=="PUT" || req.method=="DELETE")
            && !req.has_header("Content-Length") && !req.has_header("Transfer-Encoding"))
        {
            const_cast<httplib::Request &>(req).set_header("Content-Length", "0");
        }
        return httplib::Server::HandlerResponse::Unhandled;
    };
}

} // namespace server
} // namespace arbiterAI
