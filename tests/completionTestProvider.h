#ifndef _ARBITERAI_COMPLETIONTESTPROVIDER_H_
#define _ARBITERAI_COMPLETIONTESTPROVIDER_H_

#include "arbiterAI/providers/mock.h"
#include <atomic>

namespace arbiterAI
{
namespace test
{

class SessionCacheCleanup
{
public:
    explicit SessionCacheCleanup(const std::string &sessionId):
        m_path(std::filesystem::temp_directory_path()/"arbiterai_cache"/sessionId)
    {
    }

    ~SessionCacheCleanup()
    {
        std::filesystem::remove_all(m_path);
    }

private:
    std::filesystem::path m_path;
};

// An owned provider boundary: no credentials, network, or model loading.
class CompletionTestProvider : public Mock
{
public:
    ErrorCode completion(const CompletionRequest &request, const ModelInfo &model,
        CompletionResponse &response) override
    {
        ++completionCalls;
        lastRequest=request;
        if(result!=ErrorCode::Success)
            return result;
        response.model=model.model;
        response.provider=model.provider;
        response.text=request.max_tokens==0?"":"reply";
        response.finishReason=request.max_tokens==0?"length":"stop";
        response.usage.prompt_tokens=17;
        response.usage.completion_tokens=request.max_tokens==0?0:1;
        response.usage.total_tokens=17+response.usage.completion_tokens;
        return ErrorCode::Success;
    }

    ErrorCode streamingCompletion(const CompletionRequest &request,
        std::function<void(const std::string &)> callback) override
    {
        ++streamCalls;
        lastRequest=request;
        if(result==ErrorCode::Success && request.max_tokens!=0)
            callback("reply");
        return result;
    }

    std::atomic<int> completionCalls{0};
    std::atomic<int> streamCalls{0};
    CompletionRequest lastRequest;
    ErrorCode result=ErrorCode::Success;
};

}
}

#endif//_ARBITERAI_COMPLETIONTESTPROVIDER_H_
