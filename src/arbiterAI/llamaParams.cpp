#include "arbiterAI/llamaParams.h"
#include "arbiterAI/llamaSpeculative.h"

#include <ggml.h>
#include <gguf.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <charconv>
#include <limits>
#include <map>
#include <regex>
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

llama_lazy_mode lazyModeFromName(const std::string &name)
{
    if(name=="on") return LLAMA_LAZY_MODE_ON;
    if(name=="off") return LLAMA_LAZY_MODE_OFF;
    return LLAMA_LAZY_MODE_AUTO;
}

const char *lazyModeName(llama_lazy_mode mode)
{
    switch(mode)
    {
    case LLAMA_LAZY_MODE_ON: return "on";
    case LLAMA_LAZY_MODE_OFF: return "off";
    default: return "auto";
    }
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

const char *const MoeExpertsPattern="\\.ffn_(up|down|gate|gate_up)_(ch|)exps";

bool tensorOverrides(const RuntimeOptions &options, std::vector<TensorOverride> &overrides, std::string &error,
    std::optional<uint32_t> blockCount)
{
    overrides.clear();
    error.clear();
    if(options.overrideTensor.has_value())
    {
        std::istringstream list(options.overrideTensor.value());
        std::string item;
        while(std::getline(list, item, ','))
        {
            const size_t equals=item.find('=');
            if(equals==std::string::npos||equals==0||equals+1==item.size())
            {
                error="override_tensor entry '"+item+"' is not <tensor name pattern>=<buffer type>";
                return false;
            }
            const std::string pattern=item.substr(0, equals);
            try
            {
                std::regex check(pattern);
            }
            catch(const std::regex_error &failure)
            {
                error="override_tensor pattern '"+pattern+"' is not a regular expression: "+failure.what();
                return false;
            }
            overrides.push_back({pattern, item.substr(equals+1)});
        }
    }

    const int cpuLayers=options.nCpuMoe.value_or(0);
    const RuntimeOptionSpec *spec=findRuntimeOption("n_cpu_moe");
    if(cpuLayers<0||cpuLayers>spec->maximum.value())
    {
        error="runtime option 'n_cpu_moe' is out of range";
        return false;
    }
    if(options.cpuMoe.value_or(false)
        ||(cpuLayers>0&&blockCount.has_value()&&static_cast<uint32_t>(cpuLayers)>=blockCount.value()))
    {
        overrides.push_back({MoeExpertsPattern, "CPU"});
    }
    else
    {
        for(int layer=0; layer<cpuLayers; ++layer)
            overrides.push_back({"blk\\."+std::to_string(layer)+MoeExpertsPattern, "CPU"});
    }
    return true;
}

namespace
{

bool checkedBlockCount(const gguf_context *metadata, uint32_t &blockCount, std::string &error)
{
    std::string key="general.architecture";
    auto hasType=[&](gguf_type expected)
    {
        const int64_t index=gguf_find_key(metadata, key.c_str());
        if(index<0)
            error="missing GGUF key '"+key+"'";
        else if(gguf_get_kv_type(metadata, index)!=expected)
            error="GGUF key '"+key+"' expected "+gguf_type_name(expected)
                +", got "+gguf_type_name(gguf_get_kv_type(metadata, index));
        else
            return true;
        return false;
    };
    if(!hasType(GGUF_TYPE_STRING))
        return false;
    key=std::string(gguf_get_val_str(metadata, gguf_find_key(metadata, key.c_str())))+".block_count";
    if(!hasType(GGUF_TYPE_UINT32))
        return false;
    blockCount=gguf_get_val_u32(metadata, gguf_find_key(metadata, key.c_str()));
    return true;
}

struct GgufMetadata {
    ggml_context *tensors=nullptr;
    gguf_context *metadata=nullptr;
    ~GgufMetadata()
    {
        if(metadata)
            gguf_free(metadata);
        if(tensors)
            ggml_free(tensors);
    }
    bool open(const std::string &file, std::string &error, bool tensorTable)
    {
        metadata=gguf_init_from_file(file.c_str(), {true, tensorTable?&tensors:nullptr});
        if(metadata)
            return true;
        error="cannot read the GGUF metadata/tensor table of "+file;
        return false;
    }
};

/// The tensors llama.cpp loads as the input layer (LLM_TENSOR_LAYER_INPUT),
/// which it keeps on the CPU whatever n_gpu_layers is.
bool isInputLayerTensor(const std::string &name)
{
    static const char *inputs[]={"token_embd.", "token_types.", "position_embd.", "per_layer_token_embd.", "value_embd."};
    return std::any_of(std::begin(inputs), std::end(inputs), [&name](const char *prefix) { return name.rfind(prefix, 0)==0; });
}

/// The bytes one element of a KV cache of type \p name takes; f16 when unset.
double kvElementBytes(const std::optional<std::string> &name)
{
    ggml_type type=name.has_value()?kvCacheType(name.value()):GGML_TYPE_F16;
    if(type==GGML_TYPE_COUNT)
        type=GGML_TYPE_F16;
    return static_cast<double>(ggml_type_size(type))/static_cast<double>(ggml_blck_size(type));
}

} // namespace

bool ggufBlockCount(const std::string &file, uint32_t &blockCount, std::string &error)
{
    error.clear();
    GgufMetadata metadata;
    if(!metadata.open(file, error, false))
        return false;
    if(!checkedBlockCount(metadata.metadata, blockCount, error))
    {
        error+=" in "+file;
        return false;
    }
    return true;
}

bool readWeightPlacement(const std::vector<std::string> &files, const RuntimeOptions &options,
    WeightPlacement &placement, std::string &error)
{
    placement=WeightPlacement{};
    // Validate explicit patterns even when the files are unavailable.
    std::vector<TensorOverride> overrides;
    RuntimeOptions explicitOptions=options;
    explicitOptions.cpuMoe.reset();
    explicitOptions.nCpuMoe.reset();
    if(!tensorOverrides(explicitOptions, overrides, error))
        return false;
    if(files.empty())
    {
        error="no GGUF files supplied for weight placement";
        return false;
    }
    uint32_t layerCount=0;
    if(!ggufBlockCount(files.front(), layerCount, error)
        ||!tensorOverrides(options, overrides, error, layerCount))
        return false;
    std::vector<std::pair<std::regex, bool>> patterns;
    for(const TensorOverride &item:overrides)
        patterns.push_back({std::regex(item.pattern), item.bufferType.compare(0, 3, "CPU")==0});

    static const std::regex layerRe(R"(^blk\.(\d+)\.)");
    static const std::regex kvRe(R"(^blk\.\d+\.attn_([kv])\.weight$)");
    const double keyBytes=kvElementBytes(options.kvCacheTypeK);
    const double valueBytes=kvElementBytes(options.kvCacheTypeV);
    const double f16Bytes=kvElementBytes(std::nullopt);
    const int gpuLayers=options.nGpuLayers.value_or(99);
    for(const std::string &file:files)
    {
        // the metadata context holds the tensors' shapes, no data
        GgufMetadata metadata;
        if(!metadata.open(file, error, true))
            return false;
        gguf_context *gguf=metadata.metadata;
        // llama.cpp counts the output layer as layer n_layer and offloads the
        // last n_gpu_layers of the n_layer+1
        const int64_t firstGpuLayer=gpuLayers<0?0:std::max<int64_t>(0, int64_t(layerCount)+1-gpuLayers);
        const bool outputOnGpu=gpuLayers<0||gpuLayers>=1;
        placement.layersOffGpu=placement.layersOffGpu||firstGpuLayer>0;

        for(int64_t i=0; i<gguf_get_n_tensors(gguf); ++i)
        {
            const std::string name=gguf_get_tensor_name(gguf, i);
            const size_t bytes=gguf_get_tensor_size(gguf, i);

            bool onGpu;
            auto match=std::find_if(patterns.begin(), patterns.end(), [&name](const auto &item) { return std::regex_search(name, item.first); });
            std::smatch layer;
            if(match!=patterns.end())
                onGpu=!match->second;
            else if(std::regex_search(name, layer, layerRe))
            {
                const std::string index=layer[1].str();
                uint64_t layerIndex=0;
                const auto parsed=std::from_chars(index.data(), index.data()+index.size(), layerIndex);
                if(parsed.ec!=std::errc())
                {
                    error="GGUF tensor '"+name+"' has an out-of-range block index in "+file;
                    return false;
                }
                onGpu=layerIndex>=static_cast<uint64_t>(firstGpuLayer);
            }
            else if(isInputLayerTensor(name))
                onGpu=false; // llama.cpp keeps the input layer on the CPU
            else
                onGpu=outputOnGpu;
            int64_t &total=onGpu?placement.gpuBytes:placement.cpuBytes;
            if(bytes>static_cast<uint64_t>(std::numeric_limits<int64_t>::max()-total))
            {
                error="GGUF tensor byte count is out of range in "+file;
                return false;
            }
            total+=static_cast<int64_t>(bytes);

            // a K or V projection's output width is what the layer caches per token
            std::smatch kv;
            const ggml_tensor *tensor=metadata.tensors?ggml_get_tensor(metadata.tensors, name.c_str()):nullptr;
            if(tensor&&std::regex_search(name, kv, kvRe))
            {
                const double width=static_cast<double>(tensor->ne[1]);
                placement.kvBytesPerTokenF16+=width*f16Bytes;
                placement.kvBytesPerToken+=width*(kv[1].str()=="k"?keyBytes:valueBytes);
            }
        }
    }
    return true;
}

llama_model_params buildModelParams(const RuntimeOptions &options, LlamaModelStorage &storage,
    std::optional<uint32_t> blockCount)
{
    storage.invalidMetadata=false;
    llama_model_params params=llama_model_default_params();
    params.n_gpu_layers=options.nGpuLayers.value_or(99);
    params.load_mtp=speculationUsesMtp(options);

    // unset keeps upstream's auto mode, which maps the file unless a device
    // lacks mmap support
    std::optional<std::string> loadMode=options.resolvedLoadMode();
    if(loadMode.has_value())
        params.load_mode=loadModeFromName(loadMode.value());
    if(options.lazyMode.has_value())
        params.lazy_mode=lazyModeFromName(options.lazyMode.value());

    if(options.splitMode.has_value())
        params.split_mode=splitModeFromName(options.splitMode.value());
    if(options.mainGpu.has_value())
        params.main_gpu=options.mainGpu.value();

    storage.tensorSplit.clear();
    if(options.tensorSplit.has_value())
    {
        const size_t maxDevices=llama_max_devices();
        if(options.tensorSplit->size()>maxDevices)
            spdlog::warn("tensor_split has {} entries, llama.cpp takes {}: the rest are ignored", options.tensorSplit->size(), maxDevices);
        storage.tensorSplit.assign(maxDevices, 0.0f);
        for(size_t i=0; i<maxDevices&&i<options.tensorSplit->size(); ++i)
            storage.tensorSplit[i]=static_cast<float>((*options.tensorSplit)[i]);
        params.tensor_split=storage.tensorSplit.data();
    }

    storage.error.clear();
    storage.bufferOverrides.clear();
    if(!tensorOverrides(options, storage.overrides, storage.error, blockCount))
        return params;
    if(!storage.overrides.empty())
    {
        // the buffer types by name, as upstream's --override-tensor finds them
        std::map<std::string, ggml_backend_buffer_type_t> bufferTypes;
        for(size_t i=0; i<ggml_backend_dev_count(); ++i)
        {
            ggml_backend_buffer_type_t type=ggml_backend_dev_buffer_type(ggml_backend_dev_get(i));
            if(type)
                bufferTypes[ggml_backend_buft_name(type)]=type;
        }
        for(const TensorOverride &item:storage.overrides)
        {
            auto type=bufferTypes.find(item.bufferType);
            if(type==bufferTypes.end())
            {
                std::string known;
                for(const auto &[name, buffer]:bufferTypes)
                    known+=(known.empty()?"":", ")+name;
                storage.error="unknown buffer type '"+item.bufferType+"' in the tensor overrides (this host has: "+known+")";
                storage.bufferOverrides.clear();
                return params;
            }
            storage.bufferOverrides.push_back({item.pattern.c_str(), type->second});
        }
        storage.bufferOverrides.push_back({nullptr, nullptr});
        params.tensor_buft_overrides=storage.bufferOverrides.data();
    }
    return params;
}

llama_model_params buildModelParams(const RuntimeOptions &options, LlamaModelStorage &storage,
    const std::string &file)
{
    uint32_t blockCount=0;
    std::string error;
    if(!ggufBlockCount(file, blockCount, error))
    {
        storage=LlamaModelStorage{};
        storage.error=error;
        storage.invalidMetadata=true;
        return llama_model_default_params();
    }
    return buildModelParams(options, storage, std::optional<uint32_t>(blockCount));
}

llama_context_params buildContextParams(const RuntimeOptions &options, uint32_t contextSize)
{
    llama_context_params params=llama_context_default_params();
    // contextSize is one request's: each slot gets as much
    const uint32_t slots=static_cast<uint32_t>(std::max(1, options.nParallel.value_or(1)));
    params.n_seq_max=slots;
    params.n_ctx=contextSize*slots;
    if(options.kvUnified.has_value())
        params.kv_unified=options.kvUnified.value();
    const int cores=static_cast<int>(std::thread::hardware_concurrency());
    params.n_threads=options.nThreads.value_or(cores);
    params.n_threads_batch=options.nThreadsBatch.value_or(cores);

    if(options.nBatch.has_value())
        params.n_batch=static_cast<uint32_t>(options.nBatch.value());
    if(options.nUbatch.has_value())
        params.n_ubatch=static_cast<uint32_t>(options.nUbatch.value());
    // a speculating slot reads the logits of its pending token and of each draft token
    if(speculationEnabled(options))
        params.n_outputs_max_per_seq=static_cast<uint32_t>(1+speculativeDraftMax(options));
    // a hybrid model keeps the recurrent states it needs to drop an MTP draft
    params.n_rs_seq=static_cast<uint32_t>(speculativeRollbackCells(options));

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
        <<", lazy_mode="<<lazyModeName(model.lazy_mode)
        <<", split_mode="<<splitModeName(model.split_mode)
        <<", main_gpu="<<model.main_gpu
        <<(model.load_mtp?", load_mtp=true":"")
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
    out<<", tensor_overrides=[";
    for(const llama_model_tensor_buft_override *item=model.tensor_buft_overrides; item&&item->pattern; ++item)
        out<<(item==model.tensor_buft_overrides?"":", ")<<item->pattern<<"="<<ggml_backend_buft_name(item->buft);
    out<<"]";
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
        <<", kv_offload="<<(context.offload_kqv?"true":"false")
        <<", n_seq_max="<<context.n_seq_max
        <<", kv_unified="<<(context.kv_unified?"true":"false");
    if(context.n_rs_seq>0)
        out<<", n_rs_seq="<<context.n_rs_seq;
    return out.str();
}

} // namespace arbiterAI
