#include "arbiterAI/llamaParams.h"
#include <gtest/gtest.h>
#include <ggml.h>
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
    EXPECT_NE(described.find("ngl=12, load_mode=mlock, split_mode=none, main_gpu=1, tensor_split=[3,1], tensor_overrides=[]"), std::string::npos)<<described;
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

} // namespace arbiterAI
