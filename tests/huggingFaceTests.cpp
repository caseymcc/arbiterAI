#include <gtest/gtest.h>

#include "arbiterAI/huggingFace.h"
#include "arbiterAI/modelManager.h"
#ifdef ARBITERAI_ENABLE_LLAMA
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/storageManager.h"
#endif

#include <cstring>
#include <filesystem>
#include <thread>

namespace arbiterAI
{

namespace
{

nlohmann::json treeEntry(const std::string &path, int64_t size, const std::string &sha="")
{
    nlohmann::json entry={{"type", "file"}, {"path", path}, {"size", size}};
    if(!sha.empty())
        entry["lfs"]={{"oid", sha}, {"size", size}};
    return entry;
}

/// A trimmed copy of unsloth/Qwen3-VL-32B-Thinking-GGUF's listing.
nlohmann::json qwenVlTree()
{
    return nlohmann::json::array({
        {{"type", "directory"}, {"path", "BF16"}, {"size", 0}},
        treeEntry(".gitattributes", 3692),
        treeEntry("BF16/Qwen3-VL-32B-Thinking-BF16-00002-of-00002.gguf", 15659811424LL, "abc2bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"),
        treeEntry("BF16/Qwen3-VL-32B-Thinking-BF16-00001-of-00002.gguf", 49871765536LL, "abc1bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"),
        treeEntry("Qwen3-VL-32B-Thinking-Q4_K_M.gguf", 19762151104LL, "71a2bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"),
        treeEntry("Qwen3-VL-32B-Thinking-Q8_0.gguf", 34817721024LL, "d037bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"),
        treeEntry("Qwen3-VL-32B-Thinking-UD-Q4_K_XL.gguf", 20055506624LL, "37ddbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"),
        treeEntry("README.md", 9113),
        treeEntry("imatrix_unsloth.gguf", 15273248, "802cbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"),
        treeEntry("mmproj-BF16.gguf", 1200334496, "5f22bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"),
        treeEntry("mmproj-F16.gguf", 1196795552, "3a0dbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb")
    });
}

void putString(std::string &out, const std::string &value)
{
    uint64_t length=value.size();
    out.append(reinterpret_cast<const char *>(&length), sizeof(length));
    out+=value;
}

template<typename T>
void put(std::string &out, T value)
{
    out.append(reinterpret_cast<const char *>(&value), sizeof(value));
}

void putU32(std::string &out, const std::string &key, uint32_t value)
{
    putString(out, key);
    put<uint32_t>(out, 4);
    put<uint32_t>(out, value);
}

/// GGUF header shaped like Qwen3-VL-32B: 64 layers, 8 KV heads of 128.
std::string qwenVlHeader()
{
    std::string out="GGUF";
    put<uint32_t>(out, 3);
    put<uint64_t>(out, 707);
    put<uint64_t>(out, 9);

    putString(out, "general.architecture");
    put<uint32_t>(out, 8);
    putString(out, "qwen3vl");

    putString(out, "general.tags");
    put<uint32_t>(out, 9);
    put<uint32_t>(out, 8);
    put<uint64_t>(out, 2);
    putString(out, "vision");
    putString(out, "text");

    putU32(out, "qwen3vl.block_count", 64);
    putU32(out, "qwen3vl.context_length", 262144);
    putU32(out, "qwen3vl.embedding_length", 5120);
    putU32(out, "qwen3vl.attention.head_count", 64);
    putU32(out, "qwen3vl.attention.head_count_kv", 8);
    putU32(out, "qwen3vl.attention.key_length", 128);
    putU32(out, "qwen3vl.attention.value_length", 128);
    return out;
}

huggingface::RepoInfo qwenVlRepo()
{
    huggingface::RepoInfo info;
    info.repo="unsloth/Qwen3-VL-32B-Thinking-GGUF";
    info.contextLength=262144;
    info.parameterCount=32762123264LL;
    huggingface::groupRepoFiles(qwenVlTree(), info.variants, info.projectors);
    huggingface::parseGgufHeader(qwenVlHeader(), info.gguf);
    return info;
}

} // namespace

TEST(HuggingFaceTest, ParsesRepoReferences)
{
    std::string repo, revision, error;

    ASSERT_TRUE(huggingface::parseRepoReference("unsloth/Qwen3-VL-32B-Thinking-GGUF", repo, revision, error));
    EXPECT_EQ(repo, "unsloth/Qwen3-VL-32B-Thinking-GGUF");
    EXPECT_EQ(revision, "main");

    ASSERT_TRUE(huggingface::parseRepoReference(" https://huggingface.co/unsloth/gpt-oss-20b-GGUF/tree/v2?x=1 ", repo, revision, error));
    EXPECT_EQ(repo, "unsloth/gpt-oss-20b-GGUF");
    EXPECT_EQ(revision, "v2");

    ASSERT_TRUE(huggingface::parseRepoReference("https://hf.co/bartowski/x-GGUF/blob/main/x-Q4_K_M.gguf", repo, revision, error));
    EXPECT_EQ(repo, "bartowski/x-GGUF");

    EXPECT_FALSE(huggingface::parseRepoReference("https://huggingface.co/datasets/foo/bar", repo, revision, error));
    EXPECT_FALSE(huggingface::parseRepoReference("justaname", repo, revision, error));
    EXPECT_FALSE(huggingface::parseRepoReference("bad name/x", repo, revision, error));
}

TEST(HuggingFaceTest, QuantizationFromPath)
{
    EXPECT_EQ(huggingface::quantizationFromPath("Qwen3-VL-32B-Thinking-Q4_K_M.gguf"), "Q4_K_M");
    EXPECT_EQ(huggingface::quantizationFromPath("Qwen3-VL-32B-Thinking-UD-Q4_K_XL.gguf"), "UD-Q4_K_XL");
    EXPECT_EQ(huggingface::quantizationFromPath("BF16/Qwen3-VL-32B-Thinking-BF16-00001-of-00002.gguf"), "BF16");
    EXPECT_EQ(huggingface::quantizationFromPath("model.q8_0.gguf"), "Q8_0");
    EXPECT_EQ(huggingface::quantizationFromPath("gpt-oss-20b-MXFP4.gguf"), "MXFP4");
    EXPECT_EQ(huggingface::quantizationFromPath("Q4_K_M/model-00001-of-00002.gguf"), "Q4_K_M");
    EXPECT_EQ(huggingface::quantizationFromPath("model-IQ4_XS.gguf"), "IQ4_XS");
}

TEST(HuggingFaceTest, GroupsVariantsShardsAndProjectors)
{
    std::vector<huggingface::GgufVariant> variants;
    std::vector<huggingface::RepoFile> projectors;
    huggingface::groupRepoFiles(qwenVlTree(), variants, projectors);

    ASSERT_EQ(variants.size(), 4u);
    EXPECT_EQ(variants[0].quantization, "Q4_K_M");     // smallest first
    EXPECT_EQ(variants[3].quantization, "BF16");

    const huggingface::GgufVariant &bf16=variants[3];
    ASSERT_EQ(bf16.files.size(), 2u);
    EXPECT_NE(bf16.files[0].path.find("00001-of-00002"), std::string::npos);
    EXPECT_EQ(bf16.files[0].sha256, "abc1bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");

    ASSERT_EQ(projectors.size(), 2u);
    EXPECT_EQ(projectors[1].path, "mmproj-F16.gguf");
}

TEST(HuggingFaceTest, ParsesGgufHeader)
{
    huggingface::GgufArchitecture arch;
    ASSERT_TRUE(huggingface::parseGgufHeader(qwenVlHeader(), arch));
    EXPECT_EQ(arch.architecture, "qwen3vl");
    EXPECT_EQ(arch.contextLength, 262144);
    EXPECT_EQ(arch.blockCount, 64);
    EXPECT_EQ(arch.headCountKv, 8);

    // 64 layers x 8 heads x (128+128) x 2 bytes = 256 KiB per token at f16.
    EXPECT_DOUBLE_EQ(arch.kvBytesPerToken(2.0), 262144.0);
}

TEST(HuggingFaceTest, TruncatedHeaderKeepsWhatWasRead)
{
    std::string header=qwenVlHeader();
    huggingface::GgufArchitecture arch;
    ASSERT_TRUE(huggingface::parseGgufHeader(header.substr(0, header.size()-20), arch));
    EXPECT_EQ(arch.blockCount, 64);
    EXPECT_FALSE(huggingface::parseGgufHeader("not a gguf", arch));
}

TEST(HuggingFaceTest, HybridModelsCountOnlyAttentionLayers)
{
    huggingface::GgufArchitecture arch;
    arch.blockCount=48;
    arch.headCountKv=2;
    arch.keyLength=256;
    arch.valueLength=256;
    arch.fullAttentionInterval=4;
    EXPECT_DOUBLE_EQ(arch.kvBytesPerToken(2.0), 12.0*2*512*2);
}

TEST(HuggingFaceTest, BuildsAValidModelConfig)
{
    huggingface::RepoInfo info=qwenVlRepo();

    huggingface::AddRequest request;
    request.modelName="Qwen3-VL-32B-Thinking-HF";
    request.quantizations={"Q4_K_M", "BF16"};
    request.projector="mmproj-F16.gguf";
    request.kvCacheType="q8_0";

    nlohmann::json config;
    std::string error;
    ASSERT_TRUE(huggingface::buildModelConfig(info, request, config, error))<<error;

    // q8_0: 64 x 8 x 256 x 34/32 bytes per token -> 136 MB per 1K, as the hand-written config has.
    EXPECT_EQ(config["context_scaling"]["vram_per_1k_context_mb"], 136);
    EXPECT_EQ(config["default_context"], 32768);
    EXPECT_EQ(config["input_modalities"], nlohmann::json({"text", "image"}));
    EXPECT_EQ(config["runtime_options"]["kv_cache_type_k"], "q8_0");

    const nlohmann::json &q4=config["variants"][0];
    EXPECT_EQ(q4["download"]["filename"], "unsloth/Qwen3-VL-32B-Thinking-GGUF/Qwen3-VL-32B-Thinking-Q4_K_M.gguf");
    EXPECT_EQ(q4["download"]["url"],
        "https://huggingface.co/unsloth/Qwen3-VL-32B-Thinking-GGUF/resolve/main/Qwen3-VL-32B-Thinking-Q4_K_M.gguf");
    EXPECT_EQ(q4["download"]["sha256"], "71a2bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    EXPECT_FALSE(q4.contains("files"));
    EXPECT_EQ(q4["mmproj"]["filename"], "unsloth/Qwen3-VL-32B-Thinking-GGUF/mmproj-F16.gguf");
    // Weights 18847 + projector 1142 + KV at 4096 (544) + 512, rounded up to 256.
    EXPECT_EQ(q4["min_vram_mb"], 21248);

    EXPECT_EQ(config["variants"][1]["files"].size(), 2u);

    ModelManager::reset();
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    std::optional<ModelInfo> added=ModelManager::instance().getModelInfo("Qwen3-VL-32B-Thinking-HF");
    ASSERT_TRUE(added.has_value());
    ASSERT_EQ(added->variants.size(), 2u);
    EXPECT_TRUE(added->variants[0].hasMmproj());
    ModelManager::reset();
}

TEST(HuggingFaceTest, RejectsBadChoices)
{
    huggingface::RepoInfo info=qwenVlRepo();
    nlohmann::json config;
    std::string error;

    huggingface::AddRequest request;
    request.modelName="x";
    EXPECT_FALSE(huggingface::buildModelConfig(info, request, config, error));

    request.quantizations={"Q3_K_M"};
    EXPECT_FALSE(huggingface::buildModelConfig(info, request, config, error));

    request.quantizations={"Q4_K_M"};
    request.projector="mmproj-Q8.gguf";
    EXPECT_FALSE(huggingface::buildModelConfig(info, request, config, error));

    request.projector="";
    request.modelName=" ";
    EXPECT_FALSE(huggingface::buildModelConfig(info, request, config, error));
}

TEST(HuggingFaceTest, HubUrlDetection)
{
    EXPECT_TRUE(huggingface::isHubUrl("https://huggingface.co/a/b/resolve/main/x.gguf"));
    EXPECT_FALSE(huggingface::isHubUrl("https://cas-bridge.xethub.hf.co/x"));
    EXPECT_FALSE(huggingface::isHubUrl("https://huggingface.co.evil.com/x"));
}

// Talks to huggingface.co; run with ARBITERAI_NETWORK_TESTS=1.
TEST(HuggingFaceNetworkTest, InspectsALiveRepo)
{
    if(!std::getenv("ARBITERAI_NETWORK_TESTS"))
        GTEST_SKIP()<<"set ARBITERAI_NETWORK_TESTS=1 to query huggingface.co";

    huggingface::RepoInfo info;
    std::string error;
    ASSERT_EQ(huggingface::inspectRepo("https://huggingface.co/unsloth/Qwen3-VL-32B-Thinking-GGUF", info, error),
        ErrorCode::Success)<<error;

    EXPECT_EQ(info.architecture, "qwen3vl");
    EXPECT_EQ(info.contextLength, 262144);
    EXPECT_EQ(info.gguf.blockCount, 64);
    EXPECT_EQ(info.gguf.headCountKv, 8);
    EXPECT_GE(info.variants.size(), 20u);
    EXPECT_EQ(info.projectors.size(), 3u);
    EXPECT_EQ(info.suggestedName, "Qwen3-VL-32B-Thinking");

    EXPECT_EQ(huggingface::inspectRepo("unsloth/this-repo-does-not-exist-12345", info, error), ErrorCode::InvalidRequest);
    EXPECT_NE(error.find("No model repo"), std::string::npos)<<error;
}

#ifdef ARBITERAI_ENABLE_LLAMA
// Look up, add and download a real (88 MB) GGUF; run with ARBITERAI_NETWORK_TESTS=1.
TEST(HuggingFaceNetworkTest, AddsAndDownloadsAModel)
{
    if(!std::getenv("ARBITERAI_NETWORK_TESTS"))
        GTEST_SKIP()<<"set ARBITERAI_NETWORK_TESTS=1 to download from huggingface.co";

    std::filesystem::path modelsDir=std::filesystem::absolute("hf_e2e_models");
    std::string previousModelsDir=ModelRuntime::instance().getModelsDir();
    std::filesystem::remove_all(modelsDir);
    std::filesystem::create_directories(modelsDir);

    ModelRuntime::reset();
    ModelManager::reset();
    StorageManager::reset();
    StorageManager::instance().initialize(modelsDir);
    ModelRuntime::instance().setModelsDir(modelsDir.string());

    huggingface::RepoInfo info;
    std::string error;
    ASSERT_EQ(huggingface::inspectRepo("unsloth/SmolLM2-135M-Instruct-GGUF", info, error), ErrorCode::Success)<<error;
    EXPECT_EQ(info.architecture, "llama");
    EXPECT_GT(info.gguf.kvBytesPerToken(2.0), 0.0);

    huggingface::AddRequest request;
    request.modelName="hf-e2e-smollm2";
    request.quantizations={"Q2_K"};
    nlohmann::json config;
    ASSERT_TRUE(huggingface::buildModelConfig(info, request, config, error))<<error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;

    ErrorCode started=ModelRuntime::instance().downloadModel("hf-e2e-smollm2", "Q2_K");
    ASSERT_TRUE(started==ErrorCode::ModelDownloading||started==ErrorCode::Success)<<static_cast<int>(started);

    auto deadline=std::chrono::steady_clock::now()+std::chrono::minutes(5);
    while(std::chrono::steady_clock::now()<deadline)
    {
        std::optional<LoadedModel> state=ModelRuntime::instance().getModelState("hf-e2e-smollm2");
        if(state&&state->state!=ModelState::Downloading)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    std::string failure;
    EXPECT_FALSE(ModelRuntime::instance().getDownloadFailure("hf-e2e-smollm2", failure))<<failure;

    std::filesystem::path file=modelsDir/"unsloth/SmolLM2-135M-Instruct-GGUF/SmolLM2-135M-Instruct-Q2_K.gguf";
    ASSERT_TRUE(std::filesystem::exists(file));
    EXPECT_EQ(static_cast<int64_t>(std::filesystem::file_size(file)), info.variants.front().totalBytes());

    StorageManager::instance().shutdown();
    ModelRuntime::reset();
    ModelManager::reset();
    ModelRuntime::instance().setModelsDir(previousModelsDir);
    std::filesystem::remove_all(modelsDir);
}
#endif

} // namespace arbiterAI
