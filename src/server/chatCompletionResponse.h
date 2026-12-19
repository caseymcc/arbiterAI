#ifndef _ARBITERAI_SERVER_CHATCOMPLETIONRESPONSE_H_
#define _ARBITERAI_SERVER_CHATCOMPLETIONRESPONSE_H_

#include "arbiterAI/arbiterAI.h"

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <ctime>

namespace arbiterAI
{
struct InferenceJob;

namespace server
{

/// Usage and timings for a local non-streaming job, after complete publishes it.
nlohmann::json localChatCompletionAccounting(const InferenceJob &job);

/// Snapshot final stream metadata only when the channel has published it.
ErrorCode readLocalChatCompletionStreamResult(const InferenceJob &job,
    int &promptTokens, int &completionTokens, std::string &finishReason,
    nlohmann::json &timings);

bool chatCompletionIncludesUsage(const nlohmann::json &request);

/// Shared terminal SSE sequence for local and remote completions.
void writeChatCompletionStreamEnd(httplib::DataSink &sink,
    const std::string &requestId, std::time_t created, const std::string &model,
    const std::string &finishReason, bool includeUsage, int promptTokens,
    int completionTokens, const nlohmann::json &timings);

} // namespace server
} // namespace arbiterAI

#endif//_ARBITERAI_SERVER_CHATCOMPLETIONRESPONSE_H_
