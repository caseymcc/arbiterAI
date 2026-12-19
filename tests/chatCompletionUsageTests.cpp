#include <gtest/gtest.h>

#include "arbiterAI/inferenceScheduler.h"
#include "chatCompletionResponse.h"

namespace arbiterAI
{
namespace server
{

namespace
{

void completeJob(InferenceJob &job, int cachedTokens, bool cachePrompt=true)
{
    job.request.cache_prompt=cachePrompt;
    job.promptTokens=100;
    job.cachedPromptTokens=cachedTokens;
    job.completionTokens.store(5);
    job.promptTimeMs=20.0;
    job.generationTimeMs=10.0;
    job.finishReason="length";
    job.complete.store(true);
    job.channel=std::make_shared<TokenChannel>();
    job.channel->finish(ErrorCode::Success);
}

std::vector<std::string> streamEnd(const nlohmann::json &request,
    int promptTokens, int completionTokens, const std::string &finishReason,
    const nlohmann::json &timings)
{
    std::string wire;
    httplib::DataSink sink;
    sink.write=[&wire](const char *data, size_t length)
    {
        wire.append(data, length);
        return true;
    };
    writeChatCompletionStreamEnd(sink, "chatcmpl-fixture", 123, "local-fixture",
        finishReason, chatCompletionIncludesUsage(request), promptTokens,
        completionTokens, timings);

    std::vector<std::string> events;
    size_t offset=0;
    while(offset<wire.size())
    {
        size_t end=wire.find("\n\n", offset);
        if(end==std::string::npos)
        {
            ADD_FAILURE()<<"Unterminated SSE event: "<<wire.substr(offset);
            break;
        }
        std::string event=wire.substr(offset, end-offset);
        EXPECT_EQ(event.substr(0, 6), "data: ");
        events.push_back(event.substr(6));
        offset=end+2;
    }
    return events;
}

void expectCounts(const nlohmann::json &usage)
{
    EXPECT_EQ(usage.at("prompt_tokens"), 100);
    EXPECT_EQ(usage.at("completion_tokens"), 5);
    EXPECT_EQ(usage.at("total_tokens"), 105);
}

void expectCachedTokens(const nlohmann::json &usage,
    const nlohmann::json &timings, int expected)
{
    ASSERT_TRUE(usage.contains("prompt_tokens_details"))<<usage.dump();
    const nlohmann::json &details=usage.at("prompt_tokens_details");
    ASSERT_TRUE(details.contains("cached_tokens"))<<details.dump();
    EXPECT_TRUE(details.at("cached_tokens").is_number_integer());
    EXPECT_EQ(details.at("cached_tokens"), expected);
    EXPECT_EQ(details.at("cached_tokens"), timings.at("cache_n"));
}

struct CacheCase {
    const char *name;
    int cachedTokens;
    bool cachePrompt;
};

const CacheCase cacheCases[]={
    {"reused prefix", 60, true},
    {"cold prompt", 0, true},
    {"cache_prompt false", 0, false}
};

const nlohmann::json withUsage={{"stream_options", {{"include_usage", true}}}};

}

TEST(LocalChatCompletionUsageTest, NonStreamingReportsMeasuredCacheIncludingZero)
{
    for(const CacheCase &cache:cacheCases)
    {
        SCOPED_TRACE(cache.name);
        InferenceJob job;
        completeJob(job, cache.cachedTokens, cache.cachePrompt);
        nlohmann::json response=localChatCompletionAccounting(job);
        expectCounts(response.at("usage"));
        EXPECT_EQ(response.at("timings").at("prompt_n"), 100-cache.cachedTokens);
        EXPECT_FALSE(response.at("usage").contains("draft_tokens"));
        expectCachedTokens(response.at("usage"), response.at("timings"), cache.cachedTokens);
    }
}

TEST(LocalChatCompletionUsageTest, StreamReportsMeasuredCacheIncludingZero)
{
    for(const CacheCase &cache:cacheCases)
    {
        SCOPED_TRACE(cache.name);
        InferenceJob job;
        completeJob(job, cache.cachedTokens, cache.cachePrompt);
        int promptTokens=0;
        int completionTokens=0;
        std::string finishReason;
        nlohmann::json timings;
        ASSERT_EQ(readLocalChatCompletionStreamResult(job, promptTokens,
            completionTokens, finishReason, timings), ErrorCode::Success);
        std::vector<std::string> events=streamEnd(withUsage,
            promptTokens, completionTokens, finishReason, timings);
        ASSERT_EQ(events.size(), 3u);
        nlohmann::json finish=nlohmann::json::parse(events[0]);
        nlohmann::json usage=nlohmann::json::parse(events[1]);
        EXPECT_EQ(finish.at("choices").at(0).at("finish_reason"), "length");
        EXPECT_FALSE(finish.contains("usage"));
        EXPECT_TRUE(usage.at("choices").is_array());
        EXPECT_TRUE(usage.at("choices").empty());
        EXPECT_EQ(events[2], "[DONE]");
        expectCounts(usage.at("usage"));
        EXPECT_FALSE(usage.at("usage").contains("draft_tokens"));
        expectCachedTokens(usage.at("usage"), finish.at("timings"), cache.cachedTokens);
    }
}

TEST(LocalChatCompletionUsageTest, StreamUsageRequiresOptIn)
{
    const nlohmann::json requests[]={
        nlohmann::json::object(),
        {{"stream_options", nlohmann::json::object()}},
        {{"stream_options", {{"include_usage", false}}}}
    };
    for(const nlohmann::json &request:requests)
    {
        SCOPED_TRACE(request.dump());
        std::vector<std::string> events=streamEnd(request, 100, 5, "stop", nullptr);
        ASSERT_EQ(events.size(), 2u);
        EXPECT_EQ(nlohmann::json::parse(events[0]).at("choices").at(0).at("finish_reason"), "stop");
        EXPECT_EQ(events[1], "[DONE]");
        EXPECT_FALSE(nlohmann::json::parse(events[0]).contains("usage"));
    }
}

TEST(LocalChatCompletionUsageTest, StreamMetadataRequiresPublication)
{
    InferenceJob job;
    job.channel=std::make_shared<TokenChannel>();
    // Sentinel final fields must stay unread until channel finish publishes them.
    job.promptTokens=777;
    job.cachedPromptTokens=666;
    job.draftTokens=9;
    job.draftAcceptedTokens=8;
    job.finishReason="length";
    job.completionTokens.store(5);
    for(bool cancel:{false, true})
    {
        if(cancel)
            job.channel->cancel();
        int promptTokens=0;
        int completionTokens=0;
        std::string finishReason;
        nlohmann::json timings;
        EXPECT_EQ(readLocalChatCompletionStreamResult(job, promptTokens,
            completionTokens, finishReason, timings), ErrorCode::Cancelled);
        EXPECT_EQ(promptTokens, 0);
        EXPECT_TRUE(finishReason.empty());
        EXPECT_TRUE(timings.is_null());
        std::vector<std::string> events=streamEnd(withUsage,
            promptTokens, completionTokens, "error", timings);
        ASSERT_EQ(events.size(), 3u);
        nlohmann::json finish=nlohmann::json::parse(events[0]);
        nlohmann::json usage=nlohmann::json::parse(events[1]);
        EXPECT_FALSE(finish.contains("timings"));
        EXPECT_FALSE(usage.at("usage").contains("prompt_tokens_details"));
        EXPECT_FALSE(usage.at("usage").contains("draft_tokens"));
        EXPECT_EQ(finish.at("choices").at(0).at("finish_reason"), "error");
    }

    // Cancellation must not hide a result published later.
    job.channel->finish(ErrorCode::Success);
    int promptTokens=0;
    int completionTokens=0;
    std::string finishReason;
    nlohmann::json timings;
    EXPECT_EQ(readLocalChatCompletionStreamResult(job, promptTokens,
        completionTokens, finishReason, timings), ErrorCode::Success);
    EXPECT_EQ(promptTokens, 777);
    EXPECT_EQ(timings.at("cache_n"), 666);
    EXPECT_EQ(finishReason, "length");
}

TEST(LocalChatCompletionUsageTest, NonStreamingPreservesDraftFields)
{
    InferenceJob job;
    completeJob(job, 60);
    job.draftTokens=12;
    job.draftAcceptedTokens=4;
    nlohmann::json response=localChatCompletionAccounting(job);
    EXPECT_EQ(response.at("usage").value("draft_tokens", -1), 12);
    EXPECT_EQ(response.at("usage").value("draft_accepted_tokens", -1), 4);
    EXPECT_EQ(response.at("timings").at("draft_n"), 12);
    EXPECT_EQ(response.at("timings").at("draft_n_accepted"), 4);
    expectCounts(response.at("usage"));
}

TEST(LocalChatCompletionUsageTest, StreamPreservesDraftFields)
{
    InferenceJob job;
    completeJob(job, 60);
    job.draftTokens=12;
    job.draftAcceptedTokens=4;
    int promptTokens=0;
    int completionTokens=0;
    std::string finishReason;
    nlohmann::json timings;
    ASSERT_EQ(readLocalChatCompletionStreamResult(job, promptTokens,
        completionTokens, finishReason, timings), ErrorCode::Success);
    std::vector<std::string> events=streamEnd(withUsage,
        promptTokens, completionTokens, finishReason, timings);
    ASSERT_EQ(events.size(), 3u);
    nlohmann::json usage=nlohmann::json::parse(events[1]).at("usage");
    EXPECT_EQ(usage.value("draft_tokens", -1), 12);
    EXPECT_EQ(usage.value("draft_accepted_tokens", -1), 4);
    EXPECT_EQ(timings.at("draft_n"), 12);
    EXPECT_EQ(timings.at("draft_n_accepted"), 4);
    expectCounts(usage);
}

} // namespace server
} // namespace arbiterAI
