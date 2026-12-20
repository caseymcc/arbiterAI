#ifndef _ARBITERAI_PROMPTCHECKPOINT_H_
#define _ARBITERAI_PROMPTCHECKPOINT_H_

#include <cstddef>
#include <string>
#include <vector>

namespace arbiterAI
{

struct PromptCheckpoint {
    size_t messageIndex=0;
    size_t offset=0; // Rendered bytes before resolution; actual prompt tokens afterward.
    bool initialSystem=false;
    bool explicitHint=false;
};

/// Request-owned preparation metadata, independent of the reply parser.
struct PromptCheckpointPlan {
    std::vector<PromptCheckpoint> endpoints;
    std::vector<std::string> skipped;
    double preparationMs=0;
};

/// Resolve audited byte endpoints using pieces from the complete tokenization.
/// Non-round-tripping tokenizations and endpoints inside a token are skipped.
PromptCheckpointPlan resolveCheckpointTokens(const PromptCheckpointPlan &rendered,
    const std::string &prompt, const std::vector<std::string> &pieces,
    size_t automaticLeadingTokens=0, size_t automaticTrailingTokens=0);

} // namespace arbiterAI

#endif//_ARBITERAI_PROMPTCHECKPOINT_H_
