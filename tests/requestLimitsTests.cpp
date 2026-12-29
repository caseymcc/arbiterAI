#include <gtest/gtest.h>

#include "requestLimits.h"
#include "drainController.h"
#include "configTestSupport.h"

#include <brotli/decode.h>
#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <thread>

#ifndef _WIN32
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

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

    bool finishSending()
    {
#ifdef _WIN32
        return ::shutdown(m_socket, SD_SEND)==0;
#else
        return ::shutdown(m_socket, SHUT_WR)==0;
#endif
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

TEST(RequestLimitsConfigTest, DefaultIs32Mebibytes)
{
    size_t bytes=0;
    std::string error;
    ASSERT_TRUE(parseRequestBodyLimit(nlohmann::json::object(), bytes, error));
    EXPECT_EQ(bytes, size_t(32)*1024*1024);
    EXPECT_TRUE(error.empty());
}

TEST(RequestLimitsConfigTest, AcceptsPositiveIntegersWithCheckedByteConversion)
{
    const uint64_t largest=std::numeric_limits<size_t>::max()/(1024*1024);
    for(uint64_t megabytes:{uint64_t(1), uint64_t(7), largest})
    {
        SCOPED_TRACE(megabytes);
        size_t bytes=0;
        std::string error="old error";
        ASSERT_TRUE(parseRequestBodyLimit({{"max_request_body_mb", megabytes}}, bytes, error));
        EXPECT_EQ(bytes, megabytes*1024*1024);
        EXPECT_TRUE(error.empty());
    }
    size_t bytes=0;
    std::string error;
    ASSERT_TRUE(parseRequestBodyLimit({{"max_request_body_mb", int64_t(3)}}, bytes, error));
    EXPECT_EQ(bytes, size_t(3)*1024*1024);
}

TEST(RequestLimitsConfigTest, RejectsNonpositiveNonintegerAndOverflowValues)
{
    const uint64_t firstOverflow=std::numeric_limits<size_t>::max()/(1024*1024)+uint64_t(1);
    const nlohmann::json values={0, -1, true, false, "32", 1.5, 32.0, nullptr,
        nlohmann::json::array(), nlohmann::json::object(), firstOverflow,
        std::numeric_limits<uint64_t>::max(), nlohmann::json::parse("18446744073709551616")};
    for(const nlohmann::json &value:values)
    {
        SCOPED_TRACE(value.dump());
        size_t bytes=123;
        std::string error;
        EXPECT_FALSE(parseRequestBodyLimit({{"max_request_body_mb", value}}, bytes, error));
        EXPECT_EQ(bytes, 123u);
        EXPECT_NE(error.find("max_request_body_mb"), std::string::npos);
    }
}

#if !defined(_WIN32) && defined(ARBITERAI_SERVER_TEST_BINARY)
TEST(RequestLimitsStartupTest, InvalidConfigFailsNormalAndSelfTestBeforeInitialization)
{
    std::filesystem::path root=arbiterAI::test::configTestRoot();
    std::filesystem::create_directories(root/"local"/"models");
    std::ofstream(root/"local"/"models"/"mock.json")
        <<R"({"models":[{"model":"fixture-mock","provider":"mock"}]})";
    nlohmann::json config={
        {"host", "127.0.0.1"}, {"port", 0}, {"max_request_body_mb", 0},
        {"models_dir", (root/"models-must-not-exist").string()},
        {"model_config_paths", {(root/"local").string()}},
        {"default_model", "must-not-load"},
        {"updates", {{"check", false}}},
        {"remote_config", {{"enabled", false}, {"local_path", (root/"cache-must-not-exist").string()}}},
        {"logging", {{"directory", (root/"logs-must-not-exist").string()}}}
    };
    std::string configPath=(root/"server.json").string();
    std::ofstream(configPath)<<config.dump();
    for(bool selfTest:{false, true})
    {
        SCOPED_TRACE(selfTest?"--self-test":"normal");
        std::string outputPath=(root/"startup.log").string();
        posix_spawn_file_actions_t actions;
        ASSERT_EQ(posix_spawn_file_actions_init(&actions), 0);
        ASSERT_EQ(posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, outputPath.c_str(),
            O_WRONLY|O_CREAT|O_TRUNC, 0600), 0);
        ASSERT_EQ(posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO), 0);
        std::string binary=ARBITERAI_SERVER_TEST_BINARY;
        std::vector<char *> args={binary.data(), const_cast<char *>("-c"), configPath.data()};
        if(selfTest)
            args.push_back(const_cast<char *>("--self-test"));
        args.push_back(nullptr);
        pid_t child=0;
        int spawned=posix_spawn(&child, binary.c_str(), &actions, nullptr, args.data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        ASSERT_EQ(spawned, 0);
        int status=0;
        pid_t waited=0;
        std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while((waited=waitpid(child, &status, WNOHANG))==0 && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if(waited==0)
        {
            kill(child, SIGKILL);
            waitpid(child, &status, 0);
        }
        std::ifstream outputFile(outputPath);
        std::string output((std::istreambuf_iterator<char>(outputFile)), std::istreambuf_iterator<char>());
        EXPECT_EQ(waited, child)<<output;
        EXPECT_TRUE(WIFEXITED(status))<<output;
        if(WIFEXITED(status))
            EXPECT_NE(WEXITSTATUS(status), 0)<<output;
        EXPECT_NE(output.find("Error: max_request_body_mb"), std::string::npos)<<output;
        EXPECT_EQ(output.find("Loaded config from:"), std::string::npos)<<output;
        EXPECT_EQ(output.find("Starting server on"), std::string::npos)<<output;
        EXPECT_FALSE(std::filesystem::exists(root/"models-must-not-exist"));
        EXPECT_FALSE(std::filesystem::exists(root/"cache-must-not-exist"));
        EXPECT_FALSE(std::filesystem::exists(root/"logs-must-not-exist"));
    }
}
#endif

TEST(RequestLimitsTest, ExactCapReachesHandlersOnEveryMethod)
{
    LimitsTestServer testServer(256);
    std::atomic<int> reached{0};
    httplib::Server::Handler handler=[&reached](const httplib::Request &req, httplib::Response &res)
    {
        ++reached;
        EXPECT_EQ(req.body, std::string(256, 'x'));
        res.set_content("accepted exact cap", "text/plain");
    };
    testServer.server.Get("/boundary", handler);
    testServer.server.Post("/boundary", handler);
    testServer.server.Put("/boundary", handler);
    testServer.server.Patch("/boundary", handler);
    testServer.server.Delete("/boundary", handler);
    testServer.server.Options("/boundary", handler);
    testServer.start();
    for(const std::string &method:{"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"})
    {
        SCOPED_TRACE(method);
        RawReply reply=request(testServer.port, method+" /boundary HTTP/1.1\r\nHost: localhost\r\n"
            "Content-Length: 256\r\nConnection: close\r\n\r\n"+std::string(256, 'x'));
        EXPECT_EQ(reply.status(), 200);
        if(method!="HEAD")
            EXPECT_EQ(reply.body(), "accepted exact cap");
    }
    EXPECT_EQ(reached.load(), 7);
}

TEST(RequestLimitsTest, CapPlusOneIsJson413OnEveryMethodAndUnknownPath)
{
    LimitsTestServer testServer(256);
    testServer.start();
    for(const std::string &path:{"/health", "/absent"})
    {
        for(const std::string &method:{"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"})
        {
            SCOPED_TRACE(method+" "+path);
            RawReply reply=request(testServer.port, method+" "+path+" HTTP/1.1\r\nHost: localhost\r\n"
                "Content-Length: 257\r\nConnection: close\r\n\r\n"+std::string(257, 'x'));
            EXPECT_EQ(reply.status(), 413);
            if(method=="HEAD")
                continue;
            expectError(reply.status(), reply.body(), 413, "request_too_large");
            nlohmann::json parsed=nlohmann::json::parse(reply.body(), nullptr, false);
            ASSERT_TRUE(parsed.is_object());
            EXPECT_EQ(parsed["error"]["message"],
                "Request body exceeds the configured limit of 256 bytes (max_request_body_mb).");
        }
    }
}

TEST(RequestLimitsTest, DiscardedOversizeAllowsCleanConnectionReuse)
{
    LimitsTestServer testServer(256);
    testServer.start();
    RawSocket socket(testServer.port);
    ASSERT_TRUE(socket.send("POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 257\r\n\r\n"
        +std::string(257, 'x')));
    RawReply first=socket.read();
    expectError(first.status(), first.body(), 413, "request_too_large");
    EXPECT_FALSE(first.closed);
    ASSERT_TRUE(socket.send("GET /health HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\n"
        "Connection: close\r\n\r\nnew"));
    RawReply second=socket.read();
    EXPECT_EQ(second.status(), 200);
    EXPECT_EQ(second.body(), "new");
    EXPECT_TRUE(second.closed);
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

TEST(RequestLimitsTest, AcceptsCprJsonAndCompressedResponse)
{
    const std::string body=R"({"model":"fixture","messages":[{"role":"user","content":"hello"}],"stream":false})";
    LimitsTestServer testServer(1024);
    testServer.server.Post("/v1/chat/completions", [&body](const httplib::Request &req, httplib::Response &res)
    {
        EXPECT_EQ(req.body, body);
        EXPECT_EQ(req.get_header_value("Content-Type"), "application/json");
        EXPECT_EQ(req.get_header_value("Content-Length"), std::to_string(body.size()));
        EXPECT_FALSE(req.has_header("Transfer-Encoding"));
        res.set_content(body, "application/json");
    });
    testServer.start();
    cpr::Response reply=cpr::Post(
        cpr::Url{"http://127.0.0.1:"+std::to_string(testServer.port)+"/v1/chat/completions"},
        cpr::Header{{"Content-Type", "application/json"}, {"Content-Encoding", "identity"}},
        cpr::Body{body}, cpr::Timeout{2000});
    EXPECT_EQ(reply.status_code, 200);
    EXPECT_EQ(reply.text, body);
    httplib::Result compressed=testServer.client()->Post("/v1/chat/completions",
        {{"Content-Encoding", "identity"}, {"Accept-Encoding", "br"}}, body, "application/json");
    ASSERT_TRUE(compressed);
    EXPECT_EQ(compressed->status, 200);
    EXPECT_EQ(compressed->body, body);
    EXPECT_EQ(compressed->get_header_value("Content-Encoding"), "br");
}

TEST(RequestLimitsTest, AcceptsCprMultipartAudioWithBinaryFileAndModel)
{
    const std::string audio("\x00\xffRIFF\r\n\x00", 9);
    LimitsTestServer testServer(1024);
    testServer.server.Post("/v1/audio/transcriptions", [&audio](const httplib::Request &req, httplib::Response &res)
    {
        ASSERT_TRUE(req.has_file("file"));
        ASSERT_TRUE(req.has_file("model"));
        EXPECT_EQ(req.get_file_value("file").content, audio);
        EXPECT_EQ(req.get_file_value("file").filename, "clip.wav");
        EXPECT_EQ(req.get_file_value("model").content, "fixture-whisper");
        EXPECT_EQ(req.files.size(), 2u);
        EXPECT_GT(std::stoul(req.get_header_value("Content-Length")), audio.size());
        EXPECT_FALSE(req.has_header("Transfer-Encoding"));
        res.set_content("transcription reached", "text/plain");
    });
    testServer.start();
    cpr::Response reply=cpr::Post(
        cpr::Url{"http://127.0.0.1:"+std::to_string(testServer.port)+"/v1/audio/transcriptions"},
        cpr::Multipart{
            {"file", cpr::Buffer{audio.begin(), audio.end(), "clip.wav"}},
            {"model", "fixture-whisper"}
        },
        cpr::Timeout{2000});
    EXPECT_EQ(reply.status_code, 200);
    EXPECT_EQ(reply.text, "transcription reached");
}

TEST(RequestLimitsTest, MultipartCapCountsCompleteEntityAndRaisingCapAdmitsSameUpload)
{
    const std::string audio("\x00\xffRIFF\r\n\x00", 9);
    const std::string body="--tiny\r\nContent-Disposition: form-data; name=\"file\"; filename=\"clip.wav\"\r\n"
        "Content-Type: audio/wav\r\n\r\n"+audio+"\r\n"
        "--tiny\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\nfixture-whisper\r\n--tiny--\r\n";
    ASSERT_LT(body.size(), 1024u);
    ASSERT_GT(body.size()-1, audio.size());
    const std::string wire="POST /v1/audio/transcriptions HTTP/1.1\r\nHost: localhost\r\n"
        "Content-Type: multipart/form-data; boundary=tiny\r\nContent-Length: "+std::to_string(body.size())
        +"\r\nConnection: close\r\n\r\n"+body;
    for(size_t cap:{body.size(), body.size()-1, body.size()+64})
    {
        SCOPED_TRACE(cap);
        std::atomic<int> reached{0};
        LimitsTestServer testServer(cap);
        testServer.server.Post("/v1/audio/transcriptions", [&audio, &reached](const httplib::Request &req, httplib::Response &res)
        {
            ++reached;
            ASSERT_TRUE(req.has_file("file"));
            ASSERT_TRUE(req.has_file("model"));
            EXPECT_EQ(req.get_file_value("file").content, audio);
            EXPECT_EQ(req.get_file_value("model").content, "fixture-whisper");
            res.set_content("upload reached", "text/plain");
        });
        testServer.start();
        RawReply reply=request(testServer.port, wire);
        if(cap<body.size())
        {
            expectError(reply.status(), reply.body(), 413, "request_too_large");
            EXPECT_EQ(reached.load(), 0);
            nlohmann::json parsed=nlohmann::json::parse(reply.body(), nullptr, false);
            ASSERT_TRUE(parsed.is_object());
            EXPECT_EQ(parsed["error"]["message"], "Request body exceeds the configured limit of "
                +std::to_string(cap)+" bytes (max_request_body_mb).");
        }
        else
        {
            EXPECT_EQ(reply.status(), 200);
            EXPECT_EQ(reply.body(), "upload reached");
            EXPECT_EQ(reached.load(), 1);
        }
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

TEST(RequestLimitsTest, RejectsMissingLengthPatchBeforeBodyOnKnownAndUnknownPaths)
{
    LimitsTestServer testServer;
    testServer.server.Patch("/patch", [](const httplib::Request &, httplib::Response &res)
    {
        res.set_content("PATCH_HANDLER_EXECUTED", "text/plain");
    });
    testServer.start();
    for(const std::string &path:{"/patch", "/absent"})
    {
        SCOPED_TRACE(path);
        RawReply reply=request(testServer.port, "PATCH "+path+" HTTP/1.1\r\nHost: localhost\r\n\r\n");
        expectError(reply.status(), reply.body(), 411, "length_required");
        EXPECT_TRUE(reply.closed);
        nlohmann::json parsed=nlohmann::json::parse(reply.body(), nullptr, false);
        if(parsed.is_object())
            EXPECT_EQ(parsed["error"]["message"], "PATCH requires Content-Length; send a finite body.");
    }
}

TEST(RequestLimitsTest, MissingLengthPatchNeverRetainsFiniteOverLimitBody)
{
    std::atomic<size_t> observedBody{0};
    std::atomic<int> reached{0};
    LimitsTestServer testServer(256);
    testServer.server.Patch("/patch", [&reached](const httplib::Request &, httplib::Response &res)
    {
        ++reached;
        res.set_content("PATCH_HANDLER_EXECUTED", "text/plain");
    });
    testServer.server.set_logger([&observedBody](const httplib::Request &req, const httplib::Response &)
    {
        observedBody=req.body.size();
    });
    testServer.start();
    for(const std::string &path:{"/patch", "/absent"})
    {
        SCOPED_TRACE(path);
        RawSocket socket(testServer.port);
        ASSERT_TRUE(socket.send("PATCH "+path+" HTTP/1.1\r\nHost: localhost\r\n"
            "Connection: close\r\n\r\n"+std::string(257, 'x')));
        RawReply reply=socket.read();
        if(!reply.closed)
        {
            // Bound the EOF reader too when the rejection guard is removed.
            EXPECT_TRUE(socket.finishSending());
            socket.read();
        }
        expectError(reply.status(), reply.body(), 411, "length_required");
        EXPECT_TRUE(reply.closed);
        EXPECT_EQ(observedBody.load(), 0u);
        EXPECT_EQ(reached.load(), 0);
    }
}

TEST(RequestLimitsTest, MissingLengthPatchRefusalClosesBeforePipelinedRequest)
{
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
        if(req.path=="/absent")
        {
            firstWritten.set_value();
            released.wait_for(std::chrono::seconds(1));
        }
    });
    testServer.start();
    RawSocket socket(testServer.port);
    ASSERT_TRUE(socket.send("PATCH /absent HTTP/1.1\r\nHost: localhost\r\n\r\n"));
    ASSERT_EQ(firstWritten.get_future().wait_for(std::chrono::seconds(1)), std::future_status::ready);
    bool sent=socket.send("GET /second HTTP/1.1\r\nHost: localhost\r\n\r\n");
    release.set_value();
    ASSERT_TRUE(sent);
    RawReply reply=socket.read();
    expectError(reply.status(), reply.body(), 411, "length_required");
    EXPECT_TRUE(reply.closed)<<reply.bytes;
    EXPECT_EQ(secondRequests.load(), 0);
    EXPECT_EQ(reply.bytes.find("SECOND_REQUEST_EXECUTED"), std::string::npos);
    EXPECT_NE(reply.bytes.find("Connection: close"), std::string::npos);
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
