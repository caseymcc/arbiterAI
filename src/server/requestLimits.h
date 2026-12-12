#ifndef _ARBITERAI_SERVER_REQUESTLIMITS_H_
#define _ARBITERAI_SERVER_REQUESTLIMITS_H_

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

private:
    bool process_and_close_socket(socket_t sock) override;
    static thread_local bool s_closeAfterResponse;
};

// Install before listening. The drain gate runs first, followed by the framing/
// encoding gate and the existing bodyless POST/PUT/DELETE compatibility fix.
void configureRequestLimits(RequestLimitsServer &server, size_t byteLimit, DrainController *drainController=nullptr);

} // namespace server
} // namespace arbiterAI

#endif//_ARBITERAI_SERVER_REQUESTLIMITS_H_
