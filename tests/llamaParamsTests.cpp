#include "arbiterAI/llamaParams.h"
#include <gtest/gtest.h>
#include <ggml.h>
#include <thread>

namespace arbiterAI
{

TEST(LlamaParamsTest, UnsetOptionsKeepLlamaDefaults)
{
    std::vector<float> split;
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

    std::vector<float> split;
    llama_model_params model=buildModelParams(options, split);
    EXPECT_EQ(model.n_gpu_layers, 12);
    EXPECT_EQ(model.load_mode, LLAMA_LOAD_MODE_MLOCK);
    EXPECT_EQ(model.split_mode, LLAMA_SPLIT_MODE_NONE);
    EXPECT_EQ(model.main_gpu, 1);
    ASSERT_EQ(model.tensor_split, split.data());
    ASSERT_EQ(split.size(), llama_max_devices());
    EXPECT_FLOAT_EQ(model.tensor_split[0], 3.0f);
    EXPECT_FLOAT_EQ(model.tensor_split[1], 1.0f);

    const std::string described=describeLlamaParams(model, buildContextParams(options, 1024));
    EXPECT_NE(described.find("ngl=12, load_mode=mlock, split_mode=none, main_gpu=1, tensor_split=[3,1]"), std::string::npos)<<described;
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
        std::vector<float> split;
        EXPECT_EQ(buildModelParams(options, split).load_mode, mode)<<name;
    }

    RuntimeOptions alias;
    alias.noMmap=true;
    std::vector<float> split;
    EXPECT_EQ(buildModelParams(alias, split).load_mode, LLAMA_LOAD_MODE_NONE);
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

} // namespace arbiterAI
