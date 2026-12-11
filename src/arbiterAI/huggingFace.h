#ifndef _ARBITERAI_HUGGINGFACE_H_
#define _ARBITERAI_HUGGINGFACE_H_

#include "arbiterAI/arbiterAI.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>
#include <cstdint>

namespace arbiterAI
{
namespace huggingface
{

/// A file in a Hugging Face repo.
struct RepoFile {
    std::string path;      // path inside the repo, e.g. "Q4_K_M/model-Q4_K_M-00001-of-00002.gguf"
    int64_t sizeBytes=0;
    std::string sha256;    // LFS object id (empty for non-LFS files)
};

/// One quantization of a GGUF model: a single file or its split shards in order.
struct GgufVariant {
    std::string quantization;
    std::vector<RepoFile> files;

    int64_t totalBytes() const;
};

/// Architecture fields read from a GGUF header, enough to size the KV cache.
struct GgufArchitecture {
    std::string architecture;
    int64_t contextLength=0;
    int64_t blockCount=0;
    int64_t headCount=0;
    int64_t headCountKv=0;
    int64_t keyLength=0;
    int64_t valueLength=0;
    int64_t embeddingLength=0;
    int64_t fullAttentionInterval=0; // hybrid models: only every Nth layer keeps a KV cache

    bool hasKvShape() const;

    /// KV cache bytes per token at the given bytes per element (2 for f16).
    double kvBytesPerToken(double bytesPerElement) const;
};

/// What a repo offers as a llama.cpp model.
struct RepoInfo {
    std::string repo;          // "owner/name"
    std::string revision="main";
    bool gated=false;
    std::string architecture;
    int64_t contextLength=0;
    int64_t parameterCount=0;
    std::vector<GgufVariant> variants;
    std::vector<RepoFile> projectors; // multimodal projectors (mmproj*.gguf)
    GgufArchitecture gguf;
    std::string suggestedName;
};

/// Choices for turning a repo into a model config.
struct AddRequest {
    std::string modelName;
    std::vector<std::string> quantizations;
    std::string projector;           // projector path in the repo, empty for none
    std::string kvCacheType="f16";   // f16, q8_0 or q4_0: sets runtime options and the KV estimate
    int defaultContext=0;            // 0 = min(model context, 32768)
};

/// Hugging Face access token from HF_TOKEN (or HUGGING_FACE_HUB_TOKEN); empty if unset.
std::string accessToken();

/// Whether a URL is on huggingface.co (where the access token may be sent).
bool isHubUrl(const std::string &url);

/// Accepts "owner/name", "https://huggingface.co/owner/name", ".../tree/<rev>"
/// or ".../blob/<rev>/<file>".
bool parseRepoReference(const std::string &input, std::string &repo, std::string &revision, std::string &error);

/// Quantization label from a GGUF file path ("UD-Q4_K_XL", "Q8_0", "BF16", …).
std::string quantizationFromPath(const std::string &path);

/// Whether a path is a multimodal projector GGUF.
bool isProjectorPath(const std::string &path);

/// Group a recursive repo tree listing into model variants and projectors.
void groupRepoFiles(const nlohmann::json &tree, std::vector<GgufVariant> &variants, std::vector<RepoFile> &projectors);

/// Read architecture fields from the start of a GGUF file. Tolerates a
/// truncated buffer (it stops at the end); returns false if it isn't GGUF.
bool parseGgufHeader(const std::string &bytes, GgufArchitecture &arch);

/// Download URL for a file in the repo.
std::string resolveUrl(const std::string &repo, const std::string &revision, const std::string &path);

/// Look up a repo on the Hub: its GGUF variants, projectors and architecture.
ErrorCode inspectRepo(const std::string &reference, RepoInfo &info, std::string &error);

/// Model config (the JSON accepted by ModelManager::addModelFromJson) for the
/// chosen variants. Files are stored under "<owner>/<name>/" in the models dir.
bool buildModelConfig(const RepoInfo &info, const AddRequest &request, nlohmann::json &modelJson, std::string &error);

/// Smallest VRAM, in MB, a variant needs at the base context (4096) with the
/// given projector and KV cache type.
int minimumVramMb(const RepoInfo &info, const GgufVariant &variant, const std::string &projector,
    const std::string &kvCacheType);

} // namespace huggingface
} // namespace arbiterAI

#endif//_ARBITERAI_HUGGINGFACE_H_
