#include "arbiterAI/llamaParams.h"
#include "arbiterAI/llamaSpeculative.h"
#include <gtest/gtest.h>
#include <ggml.h>
#include <gguf.h>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <regex>
#include <thread>

namespace arbiterAI
{

TEST(LlamaParamsTest, UnsetOptionsKeepLlamaDefaults)
{
    LlamaModelStorage split;
    llama_model_params model=buildModelParams(RuntimeOptions(), split);
    llama_model_params modelDefaults=llama_model_default_params();
    EXPECT_EQ(model.n_gpu_layers, 99);
    EXPECT_EQ(model.load_mode, modelDefaults.load_mode);
    EXPECT_EQ(model.split_mode, modelDefaults.split_mode);
    EXPECT_EQ(model.main_gpu, modelDefaults.main_gpu);
    EXPECT_EQ(model.tensor_split, nullptr);

    llama_context_params context=buildContextParams(RuntimeOptions(), 4096);
    llama_context_params contextDefaults=llama_context_default_params();
    EXPECT_EQ(context.n_ctx, 4096u);
    EXPECT_EQ(context.n_batch, contextDefaults.n_batch);
    EXPECT_EQ(context.n_ubatch, contextDefaults.n_ubatch);
    EXPECT_EQ(context.n_threads, static_cast<int>(std::thread::hardware_concurrency()));
    EXPECT_EQ(context.n_threads_batch, static_cast<int>(std::thread::hardware_concurrency()));
    EXPECT_EQ(context.flash_attn_type, contextDefaults.flash_attn_type);
    EXPECT_EQ(context.type_k, contextDefaults.type_k);
    EXPECT_EQ(context.type_v, contextDefaults.type_v);
    EXPECT_EQ(context.offload_kqv, contextDefaults.offload_kqv);
}

TEST(LlamaParamsTest, ModelParamsCarryEveryModelOption)
{
    RuntimeOptions options;
    options.nGpuLayers=12;
    options.loadMode="mlock";
    options.splitMode="none";
    options.mainGpu=1;
    options.tensorSplit=std::vector<double>{3.0, 1.0};

    LlamaModelStorage split;
    llama_model_params model=buildModelParams(options, split);
    EXPECT_EQ(model.n_gpu_layers, 12);
    EXPECT_EQ(model.load_mode, LLAMA_LOAD_MODE_MLOCK);
    EXPECT_EQ(model.split_mode, LLAMA_SPLIT_MODE_NONE);
    EXPECT_EQ(model.main_gpu, 1);
    ASSERT_EQ(model.tensor_split, split.tensorSplit.data());
    ASSERT_EQ(split.tensorSplit.size(), llama_max_devices());
    EXPECT_FLOAT_EQ(model.tensor_split[0], 3.0f);
    EXPECT_FLOAT_EQ(model.tensor_split[1], 1.0f);

    const std::string described=describeModelParams(model);
    EXPECT_NE(described.find("ngl=12, load_mode=mlock, lazy_mode=auto, split_mode=none, main_gpu=1, tensor_split=[3,1], tensor_overrides=[]"), std::string::npos)<<described;
}

TEST(LlamaParamsTest, LoadModeNamesAreUpstreams)
{
    const std::pair<const char *, llama_load_mode> modes[]={{"auto", LLAMA_LOAD_MODE_AUTO}, {"none", LLAMA_LOAD_MODE_NONE},
        {"mmap", LLAMA_LOAD_MODE_MMAP}, {"mlock", LLAMA_LOAD_MODE_MLOCK}, {"mmap_mlock", LLAMA_LOAD_MODE_MMAP_MLOCK},
        {"direct_io", LLAMA_LOAD_MODE_DIRECT_IO}};
    const RuntimeOptionSpec *spec=findRuntimeOption("load_mode");
    ASSERT_NE(spec, nullptr);
    ASSERT_EQ(spec->validValues.size(), std::size(modes));
    for(const auto &[name, mode]:modes)
    {
        RuntimeOptions options;
        options.loadMode=name;
        LlamaModelStorage split;
        EXPECT_EQ(buildModelParams(options, split).load_mode, mode)<<name;
    }

    RuntimeOptions alias;
    alias.noMmap=true;
    LlamaModelStorage split;
    EXPECT_EQ(buildModelParams(alias, split).load_mode, LLAMA_LOAD_MODE_NONE);
}

TEST(LlamaParamsTest, LazyModeNamesAreUpstreams)
{
    const std::pair<const char *, llama_lazy_mode> modes[]={{"auto", LLAMA_LAZY_MODE_AUTO}, {"on", LLAMA_LAZY_MODE_ON},
        {"off", LLAMA_LAZY_MODE_OFF}};
    const RuntimeOptionSpec *spec=findRuntimeOption("lazy_mode");
    ASSERT_NE(spec, nullptr);
    ASSERT_EQ(spec->validValues.size(), std::size(modes));
    for(const auto &[name, mode]:modes)
    {
        RuntimeOptions options;
        options.lazyMode=name;
        LlamaModelStorage storage;
        llama_model_params model=buildModelParams(options, storage);
        EXPECT_EQ(model.lazy_mode, mode)<<name;
        EXPECT_NE(describeModelParams(model).find(std::string("lazy_mode=")+name), std::string::npos)<<describeModelParams(model);
    }

    LlamaModelStorage storage;
    EXPECT_EQ(buildModelParams(RuntimeOptions(), storage).lazy_mode, llama_model_default_params().lazy_mode);
}

TEST(LlamaParamsTest, ContextParamsCarryEveryContextOption)
{
    RuntimeOptions options;
    options.nBatch=1024;
    options.nUbatch=256;
    options.nThreads=3;
    options.nThreadsBatch=5;
    options.flashAttn=true;
    options.kvCacheTypeK="f8_e4m3";
    options.kvCacheTypeV="q8_0";
    options.swaFull=true;
    options.noKvOffload=true;

    llama_context_params context=buildContextParams(options, 8192);
    EXPECT_EQ(context.n_ctx, 8192u);
    EXPECT_EQ(context.n_batch, 1024u);
    EXPECT_EQ(context.n_ubatch, 256u);
    EXPECT_EQ(context.n_threads, 3);
    EXPECT_EQ(context.n_threads_batch, 5);
    EXPECT_EQ(context.flash_attn_type, LLAMA_FLASH_ATTN_TYPE_ENABLED);
    EXPECT_EQ(context.type_k, GGML_TYPE_F8_E4M3);
    EXPECT_EQ(context.type_v, GGML_TYPE_Q8_0);
    EXPECT_TRUE(context.swa_full);
    EXPECT_FALSE(context.offload_kqv);
}

TEST(LlamaParamsTest, EachParallelSlotGetsTheContextOfARequest)
{
    llama_context_params single=buildContextParams(RuntimeOptions(), 4096);
    EXPECT_EQ(single.n_ctx, 4096u);
    EXPECT_EQ(single.n_seq_max, 1u);

    RuntimeOptions options;
    options.nParallel=4;
    options.kvUnified=true;
    llama_context_params four=buildContextParams(options, 4096);
    EXPECT_EQ(four.n_ctx, 4u*4096u);
    EXPECT_EQ(four.n_seq_max, 4u);
    EXPECT_TRUE(four.kv_unified);
    options.kvUnified=false;
    EXPECT_FALSE(buildContextParams(options, 4096).kv_unified);
}

TEST(LlamaParamsTest, MtpDetectionReadsASplitModelsPrimaryMetadata)
{
    const std::filesystem::path dir=std::filesystem::temp_directory_path()/"arbiterai_mtp_split_gguf";
    std::filesystem::create_directories(dir);
    struct Cleanup {
        std::filesystem::path dir;
        ~Cleanup() { std::filesystem::remove_all(dir); }
    } cleanup{dir};
    const std::filesystem::path shards[]={dir/"model-00001-of-00002.gguf", dir/"model-00002-of-00002.gguf"};
    std::unique_ptr<ggml_context, decltype(&ggml_free)> tensors(
        ggml_init({ggml_tensor_overhead(), nullptr, true}), ggml_free);
    ASSERT_NE(tensors, nullptr);
    ggml_tensor *mtp=ggml_new_tensor_2d(tensors.get(), GGML_TYPE_F32, 1, 1);
    ggml_set_name(mtp, "blk.2.nextn.eh_proj.weight");
    auto writeShards=[&](uint32_t layers)
    {
        for(uint16_t shard=0; shard<2; ++shard)
        {
            std::unique_ptr<gguf_context, decltype(&gguf_free)> metadata(gguf_init_empty(), gguf_free);
            gguf_set_val_str(metadata.get(), "general.architecture", "qwen35");
            gguf_set_val_u32(metadata.get(), "qwen35.block_count", 3);
            gguf_set_val_u32(metadata.get(), "qwen35.nextn_predict_layers", layers);
            gguf_set_val_u16(metadata.get(), "split.no", shard);
            gguf_set_val_u16(metadata.get(), "split.count", 2);
            gguf_set_val_i32(metadata.get(), "split.tensors.count", layers>0?1:0);
            if(shard==1&&layers>0)
                gguf_add_tensor(metadata.get(), mtp);
            if(!gguf_write_to_file(metadata.get(), shards[shard].string().c_str(), true))
                return false;
        }
        return true;
    };

    ASSERT_TRUE(writeShards(1));
    EXPECT_TRUE(ggufHasMtpLayers(shards[1].string()));
    EXPECT_TRUE(ggufHasMtpLayers(shards[0].string()));
    ASSERT_TRUE(writeShards(0));
    EXPECT_FALSE(ggufHasMtpLayers(shards[0].string()));
    EXPECT_FALSE(ggufHasMtpLayers(shards[1].string()));
}

TEST(LlamaParamsTest, EveryListedKvCacheTypeIsAGgmlType)
{
    for(const char *option:{"kv_cache_type_k", "kv_cache_type_v"})
    {
        const RuntimeOptionSpec *spec=findRuntimeOption(option);
        ASSERT_NE(spec, nullptr);
        EXPECT_NE(std::find(spec->validValues.begin(), spec->validValues.end(), "f8_e4m3"), spec->validValues.end());
        for(const std::string &type:spec->validValues)
            EXPECT_NE(kvCacheType(type), GGML_TYPE_COUNT)<<option<<" lists '"<<type<<"', which ggml does not name";
    }
}

TEST(LlamaParamsTest, MoeOverridesAreUpstreamsPatterns)
{
    RuntimeOptions options;
    options.nCpuMoe=2;
    std::vector<TensorOverride> overrides;
    std::string error;
    ASSERT_TRUE(tensorOverrides(options, overrides, error))<<error;
    ASSERT_EQ(overrides.size(), 2u);
    EXPECT_EQ(overrides[0].pattern, "blk\\.0\\.ffn_(up|down|gate|gate_up)_(ch|)exps");
    EXPECT_EQ(overrides[1].pattern, "blk\\.1\\.ffn_(up|down|gate|gate_up)_(ch|)exps");
    EXPECT_EQ(overrides[0].bufferType, "CPU");

    auto matches=[&overrides](const std::string &tensor)
    {
        for(const TensorOverride &item:overrides)
        {
            if(std::regex_search(tensor, std::regex(item.pattern)))
                return true;
        }
        return false;
    };
    EXPECT_TRUE(matches("blk.0.ffn_up_exps.weight"));
    EXPECT_TRUE(matches("blk.1.ffn_gate_up_exps.weight"));
    EXPECT_TRUE(matches("blk.1.ffn_down_chexps.weight"));
    EXPECT_FALSE(matches("blk.2.ffn_up_exps.weight"));
    EXPECT_FALSE(matches("blk.10.ffn_up_exps.weight"));
    EXPECT_FALSE(matches("blk.0.ffn_up.weight"));
    EXPECT_FALSE(matches("blk.0.attn_q.weight"));

    // cpu_moe covers every layer; override_tensor's come first
    options.cpuMoe=true;
    options.overrideTensor="token_embd=CPU,output=CPU";
    ASSERT_TRUE(tensorOverrides(options, overrides, error))<<error;
    ASSERT_EQ(overrides.size(), 3u);
    EXPECT_EQ(overrides[0].pattern, "token_embd");
    EXPECT_EQ(overrides[1].pattern, "output");
    EXPECT_EQ(overrides[2].pattern, MoeExpertsPattern);
    EXPECT_TRUE(std::regex_search("blk.47.ffn_down_exps.weight", std::regex(overrides[2].pattern)));
}

TEST(LlamaParamsTest, KnownMoeCountsCompressAllLayersAndPreserveOverrideOrder)
{
    RuntimeOptions options;
    options.overrideTensor="blk\\.0=CPU,output=CPU";
    std::vector<TensorOverride> overrides;
    std::string error;
    for(int requested:{0, 1, 2, 256})
    {
        SCOPED_TRACE(requested);
        options.nCpuMoe=requested;
        ASSERT_TRUE(tensorOverrides(options, overrides, error, 2))<<error;
        ASSERT_EQ(overrides.size(), requested==0?2u:3u);
        EXPECT_EQ(overrides[0].pattern, "blk\\.0");
        EXPECT_EQ(overrides[1].pattern, "output");
        if(requested>0)
            EXPECT_EQ(overrides[2].pattern, requested==1?"blk\\.0"+std::string(MoeExpertsPattern):MoeExpertsPattern);
    }
    options.cpuMoe=true;
    options.nCpuMoe=0;
    ASSERT_TRUE(tensorOverrides(options, overrides, error, 1024))<<error;
    ASSERT_EQ(overrides.size(), 3u);
    EXPECT_EQ(overrides[2].pattern, MoeExpertsPattern);
}

TEST(LlamaParamsTest, UnknownMoeCountsStayBoundedByTheRegistry)
{
    RuntimeOptions options;
    std::vector<TensorOverride> overrides;
    std::string error;
    options.nCpuMoe=256;
    ASSERT_TRUE(tensorOverrides(options, overrides, error))<<error;
    ASSERT_EQ(overrides.size(), 256u);
    EXPECT_EQ(overrides.back().pattern, "blk\\.255"+std::string(MoeExpertsPattern));
    options.nCpuMoe=0;
    ASSERT_TRUE(tensorOverrides(options, overrides, error))<<error;
    EXPECT_TRUE(overrides.empty());
    for(int invalid:{-1, 257})
    {
        options.nCpuMoe=invalid;
        EXPECT_FALSE(tensorOverrides(options, overrides, error));
        EXPECT_EQ(error, "runtime option 'n_cpu_moe' is out of range");
        EXPECT_TRUE(overrides.empty());
    }
}

TEST(LlamaParamsTest, AMalformedOverrideTensorIsAnError)
{
    for(const char *value:{"token_embd", "=CPU", "token_embd=", "a=CPU,b"})
    {
        RuntimeOptions options;
        options.overrideTensor=value;
        std::vector<TensorOverride> overrides;
        std::string error;
        EXPECT_FALSE(tensorOverrides(options, overrides, error))<<value;
        EXPECT_NE(error.find("is not <tensor name pattern>=<buffer type>"), std::string::npos)<<error;
    }
}

TEST(LlamaParamsTest, AnOverrideTensorPatternThatIsNoRegexIsAnError)
{
    RuntimeOptions options;
    options.overrideTensor="ffn_(up=CPU";
    std::vector<TensorOverride> overrides;
    std::string error;
    EXPECT_FALSE(tensorOverrides(options, overrides, error));
    EXPECT_NE(error.find("override_tensor pattern 'ffn_(up' is not a regular expression"), std::string::npos)<<error;

    // the fit check refuses it before reading the file, and the load with
    // unsupported_option instead of llama.cpp's loader throwing
    WeightPlacement placement;
    error.clear();
    EXPECT_FALSE(readWeightPlacement({"/no/such/model.gguf"}, options, placement, error));
    EXPECT_NE(error.find("is not a regular expression"), std::string::npos)<<error;

    ggml_backend_load_all();
    LlamaModelStorage storage;
    llama_model_params model=buildModelParams(options, storage);
    EXPECT_NE(storage.error.find("is not a regular expression"), std::string::npos)<<storage.error;
    EXPECT_EQ(model.tensor_buft_overrides, nullptr);
}

TEST(LlamaParamsTest, ModelParamsCarryTheBufferOverrides)
{
    ggml_backend_load_all();
    RuntimeOptions options;
    options.overrideTensor="token_embd=CPU";
    options.nCpuMoe=1;
    LlamaModelStorage storage;
    llama_model_params model=buildModelParams(options, storage);
    ASSERT_TRUE(storage.error.empty())<<storage.error;
    ASSERT_NE(model.tensor_buft_overrides, nullptr);
    EXPECT_STREQ(model.tensor_buft_overrides[0].pattern, "token_embd");
    EXPECT_STREQ(ggml_backend_buft_name(model.tensor_buft_overrides[0].buft), "CPU");
    EXPECT_STREQ(model.tensor_buft_overrides[1].pattern, "blk\\.0\\.ffn_(up|down|gate|gate_up)_(ch|)exps");
    EXPECT_EQ(model.tensor_buft_overrides[2].pattern, nullptr);
    EXPECT_NE(describeModelParams(model).find("tensor_overrides=[token_embd=CPU, blk\\.0\\.ffn_(up|down|gate|gate_up)_(ch|)exps=CPU]"),
        std::string::npos)<<describeModelParams(model);

    options.overrideTensor="token_embd=NoSuchBuffer0";
    model=buildModelParams(options, storage);
    EXPECT_NE(storage.error.find("unknown buffer type 'NoSuchBuffer0'"), std::string::npos)<<storage.error;
    EXPECT_EQ(model.tensor_buft_overrides, nullptr);
}

namespace
{

constexpr double MiB=1024.0*1024.0;

/// the file named by \p variable; empty when unset or missing
std::string fileFromEnv(const char *variable)
{
    const char *path=std::getenv(variable);
    return path&&std::filesystem::exists(path)?std::string(path):std::string();
}

WeightPlacement placementOf(const std::string &file, const RuntimeOptions &options)
{
    WeightPlacement placement;
    std::string error;
    EXPECT_TRUE(readWeightPlacement({file}, options, placement, error))<<error;
    return placement;
}

} // namespace

namespace
{

class SyntheticPlacementGguf : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_file=std::filesystem::temp_directory_path()/"arbiterai_checked_placement.gguf";
        m_metadata.reset(gguf_init_empty());
        m_tensors.reset(ggml_init({4*ggml_tensor_overhead(), nullptr, true}));
        gguf_set_val_str(m_metadata.get(), "general.architecture", "llama");
        gguf_set_val_u32(m_metadata.get(), "llama.block_count", 2);
    }
    void TearDown() override { std::filesystem::remove(m_file); }
    void addTensor(const char *name)
    {
        ggml_tensor *tensor=ggml_new_tensor_1d(m_tensors.get(), GGML_TYPE_F32, 16);
        ggml_set_name(tensor, name);
        gguf_add_tensor(m_metadata.get(), tensor);
    }
    void write() { ASSERT_TRUE(gguf_write_to_file(m_metadata.get(), m_file.string().c_str(), true)); }
    std::filesystem::path m_file;
    std::unique_ptr<gguf_context, decltype(&gguf_free)> m_metadata{nullptr, gguf_free};
    std::unique_ptr<ggml_context, decltype(&ggml_free)> m_tensors{nullptr, ggml_free};
};

} // namespace

TEST_F(SyntheticPlacementGguf, WrongMetadataTypesReturnKeyDiagnosticsWithoutAborting)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    for(int malformed=0; malformed<3; ++malformed)
    {
        SCOPED_TRACE(malformed);
        if(malformed==0)
            gguf_set_val_i32(m_metadata.get(), "llama.block_count", 2);
        else if(malformed==1)
            gguf_set_val_str(m_metadata.get(), "llama.block_count", "2");
        else
            gguf_set_val_u32(m_metadata.get(), "general.architecture", 2);
        write();
        const std::string key=malformed==2?"general.architecture":"llama.block_count";
        EXPECT_EXIT({
            WeightPlacement placement;
            std::string error;
            const bool ok=readWeightPlacement({m_file.string()}, RuntimeOptions(), placement, error);
            std::cerr<<error;
            std::_Exit(!ok&&error.find(key)!=std::string::npos&&error.find("expected")!=std::string::npos?0:1);
        }, ::testing::ExitedWithCode(0), key);
    }
}

TEST_F(SyntheticPlacementGguf, MissingMetadataAndUnreadableFilesHaveDiagnostics)
{
    for(const char *key:{"llama.block_count", "general.architecture"})
    {
        gguf_remove_key(m_metadata.get(), key);
        write();
        WeightPlacement placement;
        std::string error;
        EXPECT_FALSE(readWeightPlacement({m_file.string()}, RuntimeOptions(), placement, error));
        EXPECT_NE(error.find(key), std::string::npos)<<error;
        EXPECT_NE(error.find("missing"), std::string::npos)<<error;
    }
    WeightPlacement placement;
    std::string error;
    const std::string missing=m_file.string()+".missing";
    EXPECT_FALSE(readWeightPlacement({missing}, RuntimeOptions(), placement, error));
    EXPECT_NE(error.find(missing), std::string::npos)<<error;
    EXPECT_NE(error.find("cannot read"), std::string::npos)<<error;
    EXPECT_FALSE(readWeightPlacement({}, RuntimeOptions(), placement, error));
    EXPECT_NE(error.find("no GGUF files"), std::string::npos)<<error;
}

TEST_F(SyntheticPlacementGguf, Uint32BlockCountsDoNotNarrowOrOverflow)
{
    gguf_set_val_u32(m_metadata.get(), "llama.block_count", std::numeric_limits<uint32_t>::max());
    addTensor("blk.0.attn_q.weight");
    addTensor("blk.2147483646.attn_q.weight");
    addTensor("output.weight");
    write();
    RuntimeOptions options;
    options.nGpuLayers=1;
    WeightPlacement placement;
    std::string error;
    ASSERT_TRUE(readWeightPlacement({m_file.string()}, options, placement, error))<<error;
    EXPECT_EQ(placement.cpuBytes, 128);
    EXPECT_EQ(placement.gpuBytes, 64);
    EXPECT_TRUE(placement.layersOffGpu);
}

TEST_F(SyntheticPlacementGguf, TensorByteTotalsCannotWrap)
{
    // Only tensor headers are allocated or written, even for these shapes.
    for(const char *name:{"blk.0.attn_q.weight", "blk.1.attn_q.weight"})
    {
        ggml_tensor *tensor=ggml_new_tensor_1d(m_tensors.get(), GGML_TYPE_F32, int64_t(1)<<60);
        ggml_set_name(tensor, name);
        gguf_add_tensor(m_metadata.get(), tensor);
    }
    write();
    WeightPlacement placement;
    std::string error;
    EXPECT_FALSE(readWeightPlacement({m_file.string()}, RuntimeOptions(), placement, error));
    EXPECT_NE(error.find("tensor byte count is out of range"), std::string::npos)<<error;
    EXPECT_NE(error.find(m_file.string()), std::string::npos)<<error;
    EXPECT_GE(placement.gpuBytes, 0);
}

TEST_F(SyntheticPlacementGguf, TensorBlockIndicesAreParsedWithoutThrowing)
{
    gguf_set_val_u32(m_metadata.get(), "llama.block_count", std::numeric_limits<uint32_t>::max());
    addTensor("blk.4294967294.attn_q.weight");
    write();
    RuntimeOptions options;
    options.nGpuLayers=1;
    WeightPlacement placement;
    std::string error;
    bool ok=false;
    EXPECT_NO_THROW(ok=readWeightPlacement({m_file.string()}, options, placement, error));
    ASSERT_TRUE(ok)<<error;
    EXPECT_EQ(placement.cpuBytes, 64);
    EXPECT_EQ(placement.gpuBytes, 0);

    const char *badName="blk.999999999999999999999999999999.attn_q.weight";
    addTensor(badName);
    write();
    EXPECT_NO_THROW(ok=readWeightPlacement({m_file.string()}, options, placement, error));
    EXPECT_FALSE(ok);
    EXPECT_NE(error.find(badName), std::string::npos)<<error;
    EXPECT_NE(error.find("out-of-range block index"), std::string::npos)<<error;
}

TEST_F(SyntheticPlacementGguf, FileLoadParamsUseTheCheckedCountBeforeExpandingOverrides)
{
    ggml_backend_load_all();
    addTensor("blk.0.ffn_up_exps.weight");
    addTensor("blk.1.ffn_up_exps.weight");
    write();
    RuntimeOptions options;
    options.nCpuMoe=256;
    options.overrideTensor="output=CPU";
    LlamaModelStorage storage;
    llama_model_params params=buildModelParams(options, storage, m_file.string());
    ASSERT_TRUE(storage.error.empty())<<storage.error;
    EXPECT_FALSE(storage.invalidMetadata);
    ASSERT_NE(params.tensor_buft_overrides, nullptr);
    EXPECT_STREQ(params.tensor_buft_overrides[0].pattern, "output");
    EXPECT_STREQ(params.tensor_buft_overrides[1].pattern, MoeExpertsPattern);
    EXPECT_EQ(params.tensor_buft_overrides[2].pattern, nullptr);
    uint32_t count=99;
    std::string error;
    ASSERT_TRUE(ggufBlockCount(m_file.string(), count, error))<<error;
    EXPECT_EQ(count, 2u);
    options.nCpuMoe=1;
    params=buildModelParams(options, storage, m_file.string());
    ASSERT_TRUE(storage.error.empty())<<storage.error;
    ASSERT_NE(params.tensor_buft_overrides, nullptr);
    EXPECT_STREQ(params.tensor_buft_overrides[1].pattern, ("blk\\.0"+std::string(MoeExpertsPattern)).c_str());
}

TEST_F(SyntheticPlacementGguf, FileLoadParamsRejectBadMetadataWithoutAbortingOrExpanding)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    for(int malformed=0; malformed<5; ++malformed)
    {
        SCOPED_TRACE(malformed);
        std::string key="llama.block_count";
        if(malformed==0)
            gguf_set_val_i32(m_metadata.get(), key.c_str(), 2);
        else if(malformed==1)
            gguf_set_val_str(m_metadata.get(), key.c_str(), "2");
        else if(malformed==2)
            gguf_remove_key(m_metadata.get(), key.c_str());
        else
        {
            key="general.architecture";
            if(malformed==3)
                gguf_set_val_i32(m_metadata.get(), key.c_str(), 2);
            else
                gguf_remove_key(m_metadata.get(), key.c_str());
        }
        write();
        EXPECT_EXIT({
            RuntimeOptions options;
            options.nCpuMoe=256;
            LlamaModelStorage storage;
            const llama_model_params params=buildModelParams(options, storage, m_file.string());
            std::cerr<<storage.error;
            std::_Exit(storage.invalidMetadata&&storage.error.find(key)!=std::string::npos
                &&storage.overrides.empty()&&params.tensor_buft_overrides==nullptr?0:1);
        }, ::testing::ExitedWithCode(0), key);
    }
    LlamaModelStorage storage;
    buildModelParams(RuntimeOptions(), storage, m_file.string()+".missing");
    EXPECT_TRUE(storage.invalidMetadata);
    EXPECT_NE(storage.error.find(m_file.string()+".missing"), std::string::npos)<<storage.error;
}

TEST_F(SyntheticPlacementGguf, PlacementUsesPartialAndAllLayerMoePatterns)
{
    addTensor("blk.0.ffn_up_exps.weight");
    addTensor("blk.1.ffn_up_exps.weight");
    addTensor("output.weight");
    write();
    RuntimeOptions options;
    options.nGpuLayers=-1;
    WeightPlacement placement;
    std::string error;
    for(int requested:{0, 1, 2, 256})
    {
        options.nCpuMoe=requested;
        ASSERT_TRUE(readWeightPlacement({m_file.string()}, options, placement, error))<<error;
        EXPECT_EQ(placement.cpuBytes, 64*std::min(requested, 2));
        EXPECT_EQ(placement.cpuBytes+placement.gpuBytes, 192);
    }
    options.overrideTensor="blk\\.0=NoSuchGpu";
    ASSERT_TRUE(readWeightPlacement({m_file.string()}, options, placement, error))<<error;
    EXPECT_EQ(placement.cpuBytes, 64); // explicit overrides win over generated MoE patterns
}

// llama.cpp loads every input-layer embedding on the CPU: Qwen4's engram
// (per_layer_token_embd) is the largest tensor of the model and never VRAM
TEST(WeightPlacementTest, PerLayerEmbeddingTablesStayOnTheCpu)
{
    const std::filesystem::path file=std::filesystem::temp_directory_path()/"arbiterai_ple_placement.gguf";
    struct Cleanup {
        std::filesystem::path file;
        ~Cleanup() { std::filesystem::remove(file); }
    } cleanup{file};

    std::unique_ptr<ggml_context, decltype(&ggml_free)> tensors(
        ggml_init({4*ggml_tensor_overhead(), nullptr, true}), ggml_free);
    ASSERT_NE(tensors, nullptr);
    std::unique_ptr<gguf_context, decltype(&gguf_free)> metadata(gguf_init_empty(), gguf_free);
    gguf_set_val_str(metadata.get(), "general.architecture", "qwen4exp");
    gguf_set_val_u32(metadata.get(), "qwen4exp.block_count", 1);
    // 1 MiB each
    for(const char *name:{"token_embd.weight", "per_layer_token_embd.weight", "blk.0.attn_q.weight", "output.weight"})
    {
        ggml_tensor *tensor=ggml_new_tensor_2d(tensors.get(), GGML_TYPE_F32, 1024, 256);
        ggml_set_name(tensor, name);
        gguf_add_tensor(metadata.get(), tensor);
    }
    ASSERT_TRUE(gguf_write_to_file(metadata.get(), file.string().c_str(), true));

    WeightPlacement placement=placementOf(file.string(), RuntimeOptions());
    EXPECT_DOUBLE_EQ(placement.cpuBytes/MiB, 2.0);
    EXPECT_DOUBLE_EQ(placement.gpuBytes/MiB, 2.0);
    EXPECT_FALSE(placement.layersOffGpu);
}

// what a token takes in the KV cache: the widths of the attn_k and attn_v
// projections, at the cache's types (q8_0: 34 bytes per 32, q4_0: 18 per 32)
TEST(WeightPlacementTest, KvWidthsComeFromTheKAndVProjections)
{
    const std::filesystem::path file=std::filesystem::temp_directory_path()/"arbiterai_kv_placement.gguf";
    struct Cleanup {
        std::filesystem::path file;
        ~Cleanup() { std::filesystem::remove(file); }
    } cleanup{file};

    std::unique_ptr<ggml_context, decltype(&ggml_free)> tensors(
        ggml_init({8*ggml_tensor_overhead(), nullptr, true}), ggml_free);
    ASSERT_NE(tensors, nullptr);
    std::unique_ptr<gguf_context, decltype(&gguf_free)> metadata(gguf_init_empty(), gguf_free);
    gguf_set_val_str(metadata.get(), "general.architecture", "qwen4exp");
    gguf_set_val_u32(metadata.get(), "qwen4exp.block_count", 2);
    const std::pair<const char *, int> shapes[]={{"blk.0.attn_k.weight", 512}, {"blk.0.attn_v.weight", 256},
        {"blk.0.attn_q.weight", 2048}, {"blk.0.indexer.k_proj.weight", 128}, {"blk.1.attn_k.weight", 512},
        {"blk.1.ssm_out.weight", 64}};
    for(const std::pair<const char *, int> &shape:shapes)
    {
        ggml_tensor *tensor=ggml_new_tensor_2d(tensors.get(), GGML_TYPE_F32, 64, shape.second);
        ggml_set_name(tensor, shape.first);
        gguf_add_tensor(metadata.get(), tensor);
    }
    ASSERT_TRUE(gguf_write_to_file(metadata.get(), file.string().c_str(), true));

    EXPECT_DOUBLE_EQ(placementOf(file.string(), RuntimeOptions()).kvBytesPerToken, (512+256+512)*2.0);
    RuntimeOptions quantized;
    quantized.kvCacheTypeK="q8_0";
    quantized.kvCacheTypeV="q4_0";
    WeightPlacement placement=placementOf(file.string(), quantized);
    EXPECT_DOUBLE_EQ(placement.kvBytesPerTokenF16, (512+256+512)*2.0);
    EXPECT_DOUBLE_EQ(placement.kvBytesPerToken, (512+512)*34.0/32.0+256*18.0/32.0);
}

// stories15M_MOE (MOE_MODEL_PATH): llama.cpp put 27.53 MiB of it on the GPU,
// 11.40 MiB with cpu_moe (LlamaMoeOverrideTest's load log)
TEST(WeightPlacementTest, StoriesMoeSplitsAsLlamaDoes)
{
    const std::string file=fileFromEnv("MOE_MODEL_PATH");
    if(file.empty())
        GTEST_SKIP()<<"MOE_MODEL_PATH not set or file missing";

    const WeightPlacement all=placementOf(file, RuntimeOptions());
    EXPECT_NEAR(all.gpuBytes/MiB, 27.53, 0.05);

    RuntimeOptions cpuMoe;
    cpuMoe.cpuMoe=true;
    const WeightPlacement moved=placementOf(file, cpuMoe);
    EXPECT_NEAR(moved.gpuBytes/MiB, 11.40, 0.05);
    EXPECT_EQ(moved.gpuBytes+moved.cpuBytes, all.gpuBytes+all.cpuBytes);

    EXPECT_FALSE(all.layersOffGpu);

    // n_gpu_layers 3 of 6 layers: llama.cpp offloads from layer 6+1-3=4 and the
    // output layer, 15.40 MiB (its load log)
    RuntimeOptions layers;
    layers.nGpuLayers=3;
    const WeightPlacement half=placementOf(file, layers);
    EXPECT_NEAR(half.gpuBytes/MiB, 15.40, 0.05);
    EXPECT_TRUE(half.layersOffGpu);
    layers.nGpuLayers=6;
    EXPECT_TRUE(placementOf(file, layers).layersOffGpu);
    layers.nGpuLayers=7;
    const WeightPlacement every=placementOf(file, layers);
    EXPECT_EQ(every.gpuBytes, all.gpuBytes);
    EXPECT_FALSE(every.layersOffGpu);
}

// gpt-oss-20b Q4_K_M (GPTOSS_MODEL_PATH): llama.cpp's Vulkan0 model buffer was
// 10694.12 MiB, 5840.45 MiB with n_cpu_moe 12 and 986.78 MiB with cpu_moe
// (LlamaGptOssMoeTest's load log)
TEST(WeightPlacementTest, GptOssSplitsAsLlamaDoes)
{
    const std::string file=fileFromEnv("GPTOSS_MODEL_PATH");
    if(file.empty())
        GTEST_SKIP()<<"GPTOSS_MODEL_PATH not set or file missing";

    RuntimeOptions half;
    half.nCpuMoe=12;
    RuntimeOptions all;
    all.cpuMoe=true;
    EXPECT_NEAR(placementOf(file, RuntimeOptions()).gpuBytes/MiB, 10694.12, 10694.12*0.01);
    EXPECT_NEAR(placementOf(file, half).gpuBytes/MiB, 5840.45, 5840.45*0.01);
    EXPECT_NEAR(placementOf(file, all).gpuBytes/MiB, 986.78, 986.78*0.02);
}

// The default config's gpt-oss-20b Q4_K_M (11878 MiB, min_vram_mb 12288) on a
// discrete 8 GB GPU with 64 GB of RAM: it fits only with its experts on the CPU.
TEST(WeightPlacementTest, GptOssFitsAnEightGigabyteGpuOnlyWithNCpuMoe)
{
    const std::string file=fileFromEnv("GPTOSS_MODEL_PATH");
    if(file.empty())
        GTEST_SKIP()<<"GPTOSS_MODEL_PATH not set or file missing";

    ModelInfo model;
    model.model="gpt-oss-20b";
    model.provider="llama";
    model.contextScaling=ContextScaling{4096, 131072, 32};
    ModelVariant variant;
    variant.quantization="Q4_K_M";
    variant.fileSizeMb=11878;
    variant.minVramMb=12288;
    GpuInfo gpu;
    gpu.name="discrete 8 GB";
    gpu.vramTotalMb=8192;
    gpu.vramFreeMb=8000;
    SystemInfo hw;
    hw.totalRamMb=65536;
    hw.freeRamMb=60000;
    hw.gpus={gpu};

    EXPECT_FALSE(ModelFitCalculator::calculateModelFit(model, variant, hw).canRun);

    RuntimeOptions options;
    options.nCpuMoe=16;
    ModelFit fit=ModelFitCalculator::calculateModelFit(model, variant, hw, options, placementOf(file, options));
    EXPECT_TRUE(fit.canRun)<<fit.limitingFactor;
    EXPECT_TRUE(fit.limitingFactor.empty());
    EXPECT_LE(fit.minVramMb, 8000);
    EXPECT_GT(fit.cpuWeightsMb, 5000);
    std::cout<<"n_cpu_moe 16: "<<fit.minVramMb<<" MiB of VRAM, "<<fit.cpuWeightsMb<<" MiB of RAM, max context "<<fit.maxContextSize<<std::endl;

    // too few layers' experts moved: it still does not fit
    options.nCpuMoe=2;
    EXPECT_FALSE(ModelFitCalculator::calculateModelFit(model, variant, hw, options, placementOf(file, options)).canRun);
}

} // namespace arbiterAI
