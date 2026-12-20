#ifndef _arbiterAI_tests_httpTestServer_h_
#define _arbiterAI_tests_httpTestServer_h_

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace arbiterAI
{
namespace tests
{

struct HttpTestRequest {
    std::string method;
    std::string path;
    std::string authorization;
    std::string host;
    nlohmann::json body;
    bool hasSessionAffinity=false;
};

class HttpTestServer {
public:
    static constexpr const char *model="hermetic-chat";
    static constexpr const char *completionText="Hello from loopback.";

    HttpTestServer()
    {
        m_server.new_task_queue=[]() { return new httplib::ThreadPool(2); };
        m_server.set_read_timeout(2, 0);
        m_server.set_write_timeout(2, 0);
        m_server.Get("/health", [this](const httplib::Request &request, httplib::Response &response)
        {
            capture(request);
            response.set_content(R"({"status":"ok","version":"test-fixture"})", "application/json");
        });
        m_server.Get("/v1/models", [this](const httplib::Request &request, httplib::Response &response)
        {
            capture(request);
            response.set_content(nlohmann::json{
                {"object", "list"}, {"data", {{{"id", model}, {"object", "model"}, {"owned_by", "fixture"}}}}
            }.dump(), "application/json");
        });
        m_server.Get("/api/models/loaded", [this](const httplib::Request &request, httplib::Response &response)
        {
            capture(request);
            response.set_content(nlohmann::json{
                {"models", {{{"model", model}, {"state", "Loaded"}}}}
            }.dump(), "application/json");
        });
        m_server.Post("/v1/chat/completions", [this](const httplib::Request &request, httplib::Response &response)
        {
            nlohmann::json body=nlohmann::json::parse(request.body, nullptr, false);
            capture(request, body);
            if(body.is_discarded())
            {
                response.status=400;
                return;
            }
            if(body.value("stream", false))
            {
                std::string events;
                for(const char *text:{"Hello ", "from ", "loopback."})
                {
                    events+="data: "+nlohmann::json{
                        {"id", "fixture-stream"}, {"object", "chat.completion.chunk"}, {"model", model},
                        {"choices", {{{"index", 0}, {"delta", {{"content", text}}}, {"finish_reason", nullptr}}}}
                    }.dump()+"\n\n";
                }
                events+="data: [DONE]\n\n";
                // Several events in one body: transport writes are not SSE event boundaries.
                response.set_content(events, "text/event-stream");
                return;
            }
            response.set_content(nlohmann::json{
                {"id", "fixture-completion"}, {"object", "chat.completion"}, {"model", model},
                {"choices", {{{"index", 0}, {"message", {{"role", "assistant"}, {"content", completionText}}},
                    {"finish_reason", "stop"}}}},
                {"usage", {{"prompt_tokens", 7}, {"completion_tokens", 3}, {"total_tokens", 10}}}
            }.dump(), "application/json");
        });
    }

    ~HttpTestServer()
    {
        stop();
    }

    bool start()
    {
        m_port=m_server.bind_to_any_port("127.0.0.1");
        if(m_port <= 0)
            return false;

        m_thread=std::thread([this]()
        {
            m_server.listen_after_bind();
            m_exited=true;
        });
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!m_server.is_running() && !m_exited && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();

        if(!m_server.is_running())
        {
            stop();
            return false;
        }
        m_server.wait_until_ready();
        return true;
    }

    void stop()
    {
        if(m_thread.joinable())
        {
            // stop() before listen_after_bind() starts is a no-op in httplib.
            // Wait for the listener to enter or exit even on startup failure.
            while(!m_server.is_running() && !m_exited)
                std::this_thread::yield();
            m_server.stop();
            m_thread.join();
        }
    }

    std::string url() const
    {
        return "http://127.0.0.1:"+std::to_string(m_port);
    }

    std::string host() const
    {
        return "127.0.0.1:"+std::to_string(m_port);
    }

    std::vector<HttpTestRequest> requests() const
    {
        std::lock_guard<std::mutex> guard(m_mutex);
        return m_requests;
    }

private:
    void capture(const httplib::Request &request, const nlohmann::json &body=nullptr)
    {
        std::lock_guard<std::mutex> guard(m_mutex);
        m_requests.push_back({request.method, request.path, request.get_header_value("Authorization"),
            request.get_header_value("Host"), body, request.has_header("x-session-affinity")});
    }

    httplib::Server m_server;
    std::thread m_thread;
    std::atomic<bool> m_exited{false};
    int m_port=0;
    mutable std::mutex m_mutex;
    std::vector<HttpTestRequest> m_requests;
};

} // namespace tests
} // namespace arbiterAI

#endif
