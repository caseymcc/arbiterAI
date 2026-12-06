#include "arbiterAI/llamaParams.h"

#include <ggml.h>
#include <spdlog/spdlog.h>

#include <sstream>
#include <thread>

namespace arbiterAI
{

namespace
{

llama_load_mode loadModeFromName(const std::string &name)
{
    if(name=="none") return LLAMA_LOAD_MODE_NONE;
    if(name=="mmap") return LLAMA_LOAD_MODE_MMAP;
    if(name=="mlock") return LLAMA_LOAD_MODE_MLOCK;
    if(name=="mmap_mlock") return LLAMA_LOAD_MODE_MMAP_MLOCK;
    if(name=="direct_io") return LLAMA_LOAD_MODE_DIRECT_IO;
    return LLAMA_LOAD_MODE_AUTO;
}

llama_split_mode splitModeFromName(const std::string &name)
{
    if(name=="none") return LLAMA_SPLIT_MODE_NONE;
    if(name=="row") return LLAMA_SPLIT_MODE_ROW;
    if(name=="tensor") return LLAMA_SPLIT_MODE_TENSOR;
    return LLAMA_SPLIT_MODE_LAYER;
}

const char *splitModeName(llama_split_mode mode)
{
    switch(mode)
    {
        case LLAMA_SPLIT_MODE_NONE:   return "none";
        case LLAMA_SPLIT_MODE_ROW:    return "row";
        case LLAMA_SPLIT_MODE_TENSOR: return "tensor";
        default:                      return "layer";
    }
}

const char *flashAttnName(llama_flash_attn_type type)
{
    switch(type)
    {
        case LLAMA_FLASH_ATTN_TYPE_ENABLED:  return "enabled";
        case LLAMA_FLASH_ATTN_TYPE_DISABLED: return "disabled";
        default:                             return "auto";
    }
}

} // namespace

ggml_type kvCacheType(const std::string &name)
{
    for(int type=0; type<GGML_TYPE_COUNT; ++type)
    {
        const char *typeName=ggml_type_name(static_cast<ggml_type>(type));
        if(typeName&&name==typeName)
            return static_cast<ggml_type>(type);
    }
    return GGML_TYPE_COUNT;
}

std::string deviceWithoutKvCacheType(ggml_type type, ggml_backend_dev_t *devices)
{
    std::vector<ggml_backend_dev_t> checked;
    if(devices)
    {
        for(ggml_backend_dev_t *device=devices; *device; ++device)
            checked.push_back(*device);
    }
    else
    {
        for(size_t i=0; i<ggml_backend_dev_count(); ++i)
        {
            ggml_backend_dev_t device=ggml_backend_dev_get(i);
            const enum ggml_backend_dev_type kind=ggml_backend_dev_type(device);
            if(kind==GGML_BACKEND_DEVICE_TYPE_GPU||kind==GGML_BACKEND_DEVICE_TYPE_IGPU)
                checked.push_back(device);
        }
    }
    if(checked.empty())
        return std::string();

    // the op llama.cpp writes the cache with: rows of f32 set into the cache type
    ggml_init_params init={8*ggml_tensor_overhead(), nullptr, true};
    ggml_context *context=ggml_init(init);
    const int64_t rowSize=ggml_blck_size(type)*8;
    ggml_tensor *cache=ggml_new_tensor_2d(context, type, rowSize, 4);
    ggml_tensor *rows=ggml_new_tensor_2d(context, GGML_TYPE_F32, rowSize, 1);
    ggml_tensor *indices=ggml_new_tensor_1d(context, GGML_TYPE_I64, 1);
    ggml_tensor *op=ggml_set_rows(context, cache, rows, indices);

    std::string unsupported;
    for(ggml_backend_dev_t device:checked)
    {
        if(!ggml_backend_dev_supports_op(device, op))
        {
            unsupported=ggml_backend_dev_name(device);
            break;
        }
    }
    ggml_free(context);
    return unsupported;
}

llama_model_params buildModelParams(const RuntimeOptions &options, std::vector<float> &tensorSplit)
{
    llama_model_params params=llama_model_default_params();
    params.n_gpu_layers=options.nGpuLayers.value_or(99);

    // unset keeps upstream's auto mode, which maps the file unless a device
    // lacks mmap support
    std::optional<std::string> loadMode=options.resolvedLoadMode();
    if(loadMode.has_value())
        params.load_mode=loadModeFromName(loadMode.value());

    if(options.splitMode.has_value())
        params.split_mode=splitModeFromName(options.splitMode.value());
    if(options.mainGpu.has_value())
        params.main_gpu=options.mainGpu.value();

    tensorSplit.clear();
    if(options.tensorSplit.has_value())
    {
        const size_t maxDevices=llama_max_devices();
        if(options.tensorSplit->size()>maxDevices)
            spdlog::warn("tensor_split has {} entries, llama.cpp takes {}: the rest are ignored", options.tensorSplit->size(), maxDevices);
        tensorSplit.assign(maxDevices, 0.0f);
        for(size_t i=0; i<maxDevices&&i<options.tensorSplit->size(); ++i)
            tensorSplit[i]=static_cast<float>((*options.tensorSplit)[i]);
        params.tensor_split=tensorSplit.data();
    }
    return params;
}

llama_context_params buildContextParams(const RuntimeOptions &options, uint32_t contextSize)
{
    llama_context_params params=llama_context_default_params();
    params.n_ctx=contextSize;
    const int cores=static_cast<int>(std::thread::hardware_concurrency());
    params.n_threads=options.nThreads.value_or(cores);
    params.n_threads_batch=options.nThreadsBatch.value_or(cores);

    if(options.nBatch.has_value())
        params.n_batch=static_cast<uint32_t>(options.nBatch.value());
    if(options.nUbatch.has_value())
        params.n_ubatch=static_cast<uint32_t>(options.nUbatch.value());

    if(options.flashAttn.has_value())
        params.flash_attn_type=options.flashAttn.value()?LLAMA_FLASH_ATTN_TYPE_ENABLED:LLAMA_FLASH_ATTN_TYPE_DISABLED;

    if(options.kvCacheTypeK.has_value())
    {
        ggml_type type=kvCacheType(options.kvCacheTypeK.value());
        if(type!=GGML_TYPE_COUNT)
            params.type_k=type;
        else
            spdlog::warn("Unknown KV cache type '{}', ignoring", options.kvCacheTypeK.value());
    }
    if(options.kvCacheTypeV.has_value())
    {
        ggml_type type=kvCacheType(options.kvCacheTypeV.value());
        if(type!=GGML_TYPE_COUNT)
            params.type_v=type;
        else
            spdlog::warn("Unknown KV cache type '{}', ignoring", options.kvCacheTypeV.value());
    }

    if(options.swaFull.has_value())
        params.swa_full=options.swaFull.value();
    if(options.noKvOffload.has_value())
        params.offload_kqv=!options.noKvOffload.value();
    return params;
}

std::string describeModelParams(const llama_model_params &model)
{
    std::ostringstream out;
    out<<"ngl="<<model.n_gpu_layers
        <<", load_mode="<<llama_load_mode_name(model.load_mode)
        <<", split_mode="<<splitModeName(model.split_mode)
        <<", main_gpu="<<model.main_gpu
        <<", tensor_split=";
    if(model.tensor_split)
    {
        size_t last=llama_max_devices();
        while(last>0&&model.tensor_split[last-1]==0.0f)
            --last;
        out<<"[";
        for(size_t i=0; i<last; ++i)
            out<<(i?",":"")<<model.tensor_split[i];
        out<<"]";
    }
    else
    {
        out<<"auto";
    }
    return out.str();
}

std::string describeContextParams(const llama_context_params &context)
{
    std::ostringstream out;
    out<<"n_ctx="<<context.n_ctx
        <<", n_batch="<<context.n_batch
        <<", n_ubatch="<<context.n_ubatch
        <<", n_threads="<<context.n_threads
        <<", n_threads_batch="<<context.n_threads_batch
        <<", flash_attn="<<flashAttnName(context.flash_attn_type)
        <<", type_k="<<ggml_type_name(context.type_k)
        <<", type_v="<<ggml_type_name(context.type_v)
        <<", swa_full="<<(context.swa_full?"true":"false")
        <<", kv_offload="<<(context.offload_kqv?"true":"false");
    return out.str();
}

} // namespace arbiterAI
