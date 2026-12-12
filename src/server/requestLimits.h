#ifndef _ARBITERAI_SERVER_REQUESTLIMITS_H_
#define _ARBITERAI_SERVER_REQUESTLIMITS_H_

#include "originGuard.h"

#include <httplib.h>
#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <string>

namespace arbiterAI
{
namespace server
{

class DrainController;

// MB in server configuration is 1024*1024 bytes. Validate before initialization.
bool parseRequestBodyLimit(const nlohmann::json &config, size_t &byteLimit, std::string &error);

// cpp-httplib 0.22.0 does not end keep-alive on a response Connection: close.
// This adapter ends the socket loop after a pre-body refusal has been written.
class RequestLimitsServer : public httplib::Server {
public:
    httplib::Server::HandlerResponse requestGate(const httplib::Request &req, httplib::Response &res);

    // A pre-body refusal must end the socket loop without reading the body.
    void closeAfterResponse(httplib::Response &res);

private:
    bool process_and_close_socket(socket_t sock) override;
    static thread_local bool s_closeAfterResponse;
};

// Shared production hook: origin -> drain -> framing/encoding -> bodyless fix.
httplib::Server::HandlerWithResponse makeRequestPreRoutingHandler(RequestLimitsServer &server,
    const OriginPolicy &originPolicy, DrainController *drainController=nullptr);

// Install before listening. Capture an immutable policy for the server lifetime.
void configureRequestLimits(RequestLimitsServer &server, size_t byteLimit, DrainController *drainController=nullptr,
    const OriginPolicy &originPolicy=OriginPolicy());

} // namespace server
} // namespace arbiterAI

#endif//_ARBITERAI_SERVER_REQUESTLIMITS_H_
