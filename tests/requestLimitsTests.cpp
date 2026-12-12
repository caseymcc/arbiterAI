#include <gtest/gtest.h>

#include "requestLimits.h"
#include "drainController.h"

#include <brotli/decode.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>

namespace arbiterAI
{
namespace server
{
namespace
{

class LimitsTestServer {
public:
    explicit LimitsTestServer(size_t byteLimit=256, DrainController *drainController=nullptr)
    {
        configureRequestLimits(server, byteLimit, drainController);
        server.set_read_timeout(2, 0);
        server.set_write_timeout(2, 0);
        server.set_keep_alive_timeout(2);
        server.Get("/health", [](const httplib::Request &req, httplib::Response &res)
        {
            res.set_content(req.body.empty()?"healthy":req.body, "text/plain");
        });
        server.Post("/echo", [](const httplib::Request &req, httplib::Response &res)
        {
            res.set_content(req.body, "text/plain");
        });
    }

    ~LimitsTestServer()
    {
        server.stop();
        if(m_thread.joinable())
            m_thread.join();
    }

    void start()
    {
        port=server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        m_thread=std::thread([this]() { server.listen_after_bind(); });
        server.wait_until_ready();
    }

    std::unique_ptr<httplib::Client> client() const
    {
        std::unique_ptr<httplib::Client> result=std::make_unique<httplib::Client>("127.0.0.1", port);
        result->set_connection_timeout(1, 0);
        result->set_read_timeout(3, 0);
        result->set_write_timeout(1, 0);
        return result;
    }

    RequestLimitsServer server;
    int port=0;

private:
    std::thread m_thread;
};

struct RawReply {
    std::string bytes;
    bool closed=false;

    int status() const
    {
        if(bytes.size()<12 || bytes.substr(0, 9)!="HTTP/1.1 ")
            return -1;
        return std::atoi(bytes.substr(9, 3).c_str());
    }

    std::string body() const
    {
        size_t end=bytes.find("\r\n\r\n");
        if(end==std::string::npos)
            return "";
        size_t lengthHeader=bytes.find("\r\nContent-Length: ");
        if(lengthHeader<end)
            return bytes.substr(end+4, std::stoul(bytes.substr(lengthHeader+18)));
        return bytes.substr(end+4);
    }
};

// Nonblocking sockets and absolute deadlines also bound runs with a guard
// removed. Destruction shuts down the peer even if an assertion fails.
class RawSocket {
public:
    explicit RawSocket(int port)
    {
        m_socket=::socket(AF_INET, SOCK_STREAM, 0);
        if(m_socket==INVALID_SOCKET)
            return;
        httplib::detail::set_nonblocking(m_socket, true);
        sockaddr_in address{};
        address.sin_family=AF_INET;
        address.sin_port=htons(static_cast<uint16_t>(port));
        address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        if(::connect(m_socket, reinterpret_cast<sockaddr *>(&address), sizeof(address))!=0)
        {
            if(httplib::detail::wait_until_socket_is_ready(m_socket, 1, 0)!=httplib::Error::Success)
                return;
        }
        m_connected=true;
    }

    ~RawSocket()
    {
        if(m_socket!=INVALID_SOCKET)
        {
            httplib::detail::shutdown_socket(m_socket);
            httplib::detail::close_socket(m_socket);
        }
    }

    bool send(const std::string &bytes)
    {
        if(!m_connected)
            return false;
        std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::seconds(1);
        size_t offset=0;
        while(offset<bytes.size() && std::chrono::steady_clock::now()<deadline)
        {
            if(httplib::detail::select_write(m_socket, 0, 10000)<=0)
                continue;
            int flags=0;
#ifdef MSG_NOSIGNAL
            flags=MSG_NOSIGNAL;
#endif
            ssize_t sent=httplib::detail::send_socket(m_socket, bytes.data()+offset, bytes.size()-offset, flags);
            if(sent>0)
                offset+=static_cast<size_t>(sent);
            else
                return false;
        }
        return offset==bytes.size();
    }

    RawReply read()
    {
        RawReply reply;
        std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(750);
        while(reply.bytes.size()<8192 && std::chrono::steady_clock::now()<deadline)
        {
            if(httplib::detail::select_read(m_socket, 0, 10000)<=0)
                continue;
            char buffer[1024];
            ssize_t count=httplib::detail::read_socket(m_socket, buffer, sizeof(buffer), 0);
            if(count<=0)
            {
                reply.closed=count==0;
#ifdef _WIN32
                reply.closed=reply.closed||WSAGetLastError()==WSAECONNRESET;
#else
                reply.closed=reply.closed||errno==ECONNRESET;
#endif
                break;
            }
            reply.bytes.append(buffer, static_cast<size_t>(count));
        }
        return reply;
    }

private:
    socket_t m_socket=INVALID_SOCKET;
    bool m_connected=false;
};

RawReply request(int port, const std::string &bytes)
{
    RawSocket socket(port);
    EXPECT_TRUE(socket.send(bytes));
    return socket.read();
}

void expectError(int status, const std::string &body, int expectedStatus, const std::string &code)
{
    EXPECT_EQ(status, expectedStatus);
    nlohmann::json parsed=nlohmann::json::parse(body, nullptr, false);
    ASSERT_TRUE(parsed.is_object())<<body;
    EXPECT_EQ(parsed["error"]["type"], "invalid_request_error");
    EXPECT_EQ(parsed["error"]["code"], code);
    EXPECT_TRUE(parsed["error"]["message"].is_string());
}

TEST(RequestLimitsTest, RejectsEveryTransferEncodingBeforeRouting)
{
    LimitsTestServer testServer;
    testServer.start();
    const std::string headers[]={
        "Transfer-Encoding: chunked\r\n",
        "Transfer-Encoding: unknown\r\n",
        "Transfer-Encoding:\r\n",
        "Transfer-Encoding: chunked\r\nContent-Length: 11\r\n",
        "Transfer-Encoding: identity\r\ntRaNsFeR-EnCoDiNg: chunked\r\n",
        "Transfer-Encoding: chunked\r\nContent-Encoding: br\r\n"
    };
    for(const std::string &header:headers)
    {
        SCOPED_TRACE(header);
        RawReply reply=request(testServer.port, "POST /echo HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n"
            +header+"\r\n1\r\nx\r\n0\r\n\r\n");
        expectError(reply.status(), reply.body(), 411, "length_required");
    }
    RawReply unknown=request(testServer.port, "GET /absent HTTP/1.1\r\nHost: localhost\r\n"
        "Connection: close\r\nTransfer-Encoding: chunked\r\n\r\n1\r\nx\r\n0\r\n\r\n");
    expectError(unknown.status(), unknown.body(), 411, "length_required");
}

TEST(RequestLimitsTest, RejectsValidBrotliAndEveryNonIdentityEncoding)
{
    // A valid Brotli "hello", not bytes which merely provoke decoder failure.
    const std::string brotli("\x0b\x02\x80hello\x03", 9);
    uint8_t decoded[16]{};
    size_t decodedLength=sizeof(decoded);
    ASSERT_EQ(BrotliDecoderDecompress(brotli.size(), reinterpret_cast<const uint8_t *>(brotli.data()),
        &decodedLength, decoded), BROTLI_DECODER_RESULT_SUCCESS);
    ASSERT_EQ(std::string(reinterpret_cast<char *>(decoded), decodedLength), "hello");

    LimitsTestServer testServer;
    testServer.start();
    const httplib::Headers headers[]={
        {{"Content-Encoding", "br"}},
        {{"Content-Encoding", "gzip"}},
        {{"Content-Encoding", ""}},
        {{"Content-Encoding", "identity, br"}},
        {{"Content-Encoding", "identity,"}},
        {{"Content-Encoding", "identity"}, {"content-encoding", "br"}},
        {{"Content-Encoding", "identity"}, {"Content-Encoding", ""}}
    };
    for(const httplib::Headers &header:headers)
    {
        SCOPED_TRACE(header.begin()->second);
        httplib::Result reply=testServer.client()->Post("/echo", header, brotli, "application/octet-stream");
        ASSERT_TRUE(reply);
        expectError(reply->status, reply->body, 415, "unsupported_content_encoding");
    }
}

TEST(RequestLimitsTest, AcceptsIdentityTokensIncludingDuplicates)
{
    LimitsTestServer testServer;
    testServer.start();
    const httplib::Headers headers[]={
        {{"Content-Encoding", "identity"}},
        {{"Content-Encoding", " \tIdEnTiTy \t"}},
        {{"Content-Encoding", "identity"}, {"content-encoding", "IDENTITY"}},
        {{"Content-Encoding", "identity, IDENTITY"}}
    };
    for(const httplib::Headers &header:headers)
    {
        SCOPED_TRACE(header.begin()->second);
        httplib::Result reply=testServer.client()->Post("/echo", header, "plain body", "application/json");
        ASSERT_TRUE(reply);
        EXPECT_EQ(reply->status, 200);
        EXPECT_EQ(reply->body, "plain body");
    }
}

TEST(RequestLimitsTest, RefusesHeadersWithoutWaitingForAdvertisedBody)
{
    LimitsTestServer testServer;
    testServer.start();
    const std::pair<std::string, int> cases[]={
        {"Transfer-Encoding: chunked\r\n", 411},
        {"Content-Encoding: br\r\n", 415}
    };
    for(const std::pair<std::string, int> &entry:cases)
    {
        SCOPED_TRACE(entry.first);
        RawReply reply=request(testServer.port, "POST /echo HTTP/1.1\r\nHost: localhost\r\n"
            "Content-Length: 32\r\n"+entry.first+"\r\n");
        EXPECT_EQ(reply.status(), entry.second)<<reply.bytes;
        EXPECT_TRUE(reply.closed);
    }
}

TEST(RequestLimitsTest, RefusalClosesSocketAndNeverRunsPipelinedRequest)
{
    for(const std::string &header:{"Transfer-Encoding: unknown\r\n", "Content-Encoding: br\r\n"})
    {
        SCOPED_TRACE(header);
        std::atomic<int> secondRequests{0};
        std::promise<void> firstWritten;
        std::promise<void> release;
        std::shared_future<void> released=release.get_future().share();
        LimitsTestServer testServer;
        testServer.server.Get("/second", [&secondRequests](const httplib::Request &, httplib::Response &res)
        {
            ++secondRequests;
            res.set_content("SECOND_REQUEST_EXECUTED", "text/plain");
        });
        testServer.server.set_logger([&firstWritten, released](const httplib::Request &req, const httplib::Response &)
        {
            if(req.path=="/health")
            {
                firstWritten.set_value();
                released.wait_for(std::chrono::seconds(1));
            }
        });
        testServer.start();
        RawSocket socket(testServer.port);
        ASSERT_TRUE(socket.send("GET /health HTTP/1.1\r\nHost: localhost\r\n"+header+"\r\n"));
        ASSERT_EQ(firstWritten.get_future().wait_for(std::chrono::seconds(1)), std::future_status::ready);
        // Queue unread bytes after header parsing, before its socket loop can
        // continue and before the client reads the first response. This avoids
        // httplib's per-request read-ahead buffer swallowing the second request.
        bool sent=socket.send("GET /second HTTP/1.1\r\nHost: localhost\r\n\r\n");
        release.set_value();
        ASSERT_TRUE(sent);
        RawReply reply=socket.read();
        EXPECT_TRUE(reply.closed)<<reply.bytes;
        EXPECT_EQ(secondRequests.load(), 0);
        EXPECT_EQ(reply.bytes.find("SECOND_REQUEST_EXECUTED"), std::string::npos);
        EXPECT_NE(reply.bytes.find("Connection: close"), std::string::npos);
    }
}

TEST(RequestLimitsTest, DeclaredOversizeIsDiscardedWithoutRetainingBody)
{
    LimitsTestServer testServer(256);
    std::promise<std::pair<size_t, size_t>> observed;
    testServer.server.set_logger([&observed](const httplib::Request &req, const httplib::Response &)
    {
        if(req.path=="/echo")
            observed.set_value({req.body.size(), req.files.size()});
    });
    testServer.start();
    RawSocket socket(testServer.port);
    ASSERT_TRUE(socket.send("POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 257\r\nConnection: close\r\n\r\n"
        +std::string(128, 'x')));
    EXPECT_TRUE(socket.read().bytes.empty());
    ASSERT_TRUE(socket.send(std::string(129, 'x')));
    RawReply reply=socket.read();
    expectError(reply.status(), reply.body(), 413, "request_too_large");
    nlohmann::json parsed=nlohmann::json::parse(reply.body(), nullptr, false);
    ASSERT_TRUE(parsed.is_object());
    EXPECT_EQ(parsed["error"]["message"],
        "Request body exceeds the configured limit of 256 bytes (max_request_body_mb).");
    EXPECT_TRUE(reply.closed);
    std::future<std::pair<size_t, size_t>> observation=observed.get_future();
    ASSERT_EQ(observation.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_EQ(observation.get(), std::make_pair(size_t(0), size_t(0)));
}

TEST(RequestLimitsTest, EmptyClientErrorsBecomeJsonAndPopulatedErrorsSurvive)
{
    LimitsTestServer testServer;
    testServer.server.Get("/populated", [](const httplib::Request &, httplib::Response &res)
    {
        res.status=409;
        res.set_content("{\"route\":\"own error\"}", "application/problem+json");
    });
    testServer.server.Get("/empty", [](const httplib::Request &, httplib::Response &res) { res.status=400; });
    testServer.server.Get("/provider", [](const httplib::Request &, httplib::Response &res)
    {
        res.status=422;
        res.set_content_provider(5, "text/plain", [](size_t offset, size_t length, httplib::DataSink &sink)
        {
            return sink.write("error"+offset, length);
        });
    });
    testServer.server.Get("/server-error", [](const httplib::Request &, httplib::Response &res) { res.status=500; });
    testServer.start();

    for(const std::string &path:{"/empty", "/absent"})
    {
        httplib::Result reply=testServer.client()->Get(path);
        ASSERT_TRUE(reply);
        expectError(reply->status, reply->body, path=="/empty"?400:404, "http_error");
        EXPECT_EQ(reply->get_header_value("Content-Type"), "application/json");
    }
    httplib::Result populated=testServer.client()->Get("/populated");
    ASSERT_TRUE(populated);
    EXPECT_EQ(populated->status, 409);
    EXPECT_EQ(populated->body, "{\"route\":\"own error\"}");
    EXPECT_EQ(populated->get_header_value("Content-Type"), "application/problem+json");
    httplib::Result provider=testServer.client()->Get("/provider");
    ASSERT_TRUE(provider);
    EXPECT_EQ(provider->status, 422);
    EXPECT_EQ(provider->body, "error");
    EXPECT_EQ(provider->get_header_value("Content-Type"), "text/plain");
    httplib::Result serverError=testServer.client()->Get("/server-error");
    ASSERT_TRUE(serverError);
    EXPECT_EQ(serverError->status, 500);
    EXPECT_TRUE(serverError->body.empty());
}

TEST(RequestLimitsTest, SharedBodylessWorkaroundKeepsRestActionsWorking)
{
    LimitsTestServer testServer;
    httplib::Server::Handler action=[](const httplib::Request &req, httplib::Response &res)
    {
        EXPECT_EQ(req.get_header_value("Content-Length"), "0");
        EXPECT_TRUE(req.body.empty());
        res.set_content("action reached", "text/plain");
    };
    testServer.server.Post("/action", action);
    testServer.server.Put("/action", action);
    testServer.server.Delete("/action", action);
    testServer.start();
    for(const std::string &method:{"POST", "PUT", "DELETE"})
    {
        SCOPED_TRACE(method);
        RawReply reply=request(testServer.port, method+" /action HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        EXPECT_EQ(reply.status(), 200);
        EXPECT_EQ(reply.body(), "action reached");
    }
}

TEST(RequestLimitsTest, DrainPrecedesLimitGateAndCountingEndsAfterRefusal)
{
    DrainController drain;
    LimitsTestServer testServer(256, &drain);
    testServer.start();
    RawReply refused=request(testServer.port, "GET /health HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: unknown\r\n\r\n");
    EXPECT_EQ(refused.status(), 411);
    EXPECT_TRUE(refused.closed);
    EXPECT_EQ(drain.inFlightRequests(), 0u);
    drain.beginDrain();
    RawReply draining=request(testServer.port, "POST /echo HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n"
        "Transfer-Encoding: chunked\r\n\r\n");
    EXPECT_EQ(draining.status(), 503);
    nlohmann::json parsed=nlohmann::json::parse(draining.body(), nullptr, false);
    ASSERT_TRUE(parsed.is_object());
    EXPECT_EQ(parsed["error"]["type"], "server_error");
    EXPECT_EQ(parsed["error"]["code"], "server_shutting_down");
    EXPECT_EQ(drain.inFlightRequests(), 0u);
}

} // anonymous namespace
} // namespace server
} // namespace arbiterAI
