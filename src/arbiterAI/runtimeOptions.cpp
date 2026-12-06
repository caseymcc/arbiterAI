#include "arbiterAI/runtimeOptions.h"

#include <algorithm>
#include <sstream>
#include <type_traits>

namespace arbiterAI
{

namespace
{

// llama.cpp b12977's kv_cache_types (common/arg.cpp), by ggml_type_name
const std::vector<std::string> kvCacheTypes={"f32", "f16", "bf16", "f8_e4m3", "q8_0", "q4_0", "q4_1", "iq4_nl", "q5_0", "q5_1"};

std::vector<RuntimeOptionSpec> buildRegistry()
{
    std::vector<RuntimeOptionSpec> specs;

    specs.push_back({"flash_attn", "Flash Attention", &RuntimeOptions::flashAttn, RuntimeOptionApply::LoadTime, nullptr, {}, {}, {},
        "Enable or disable flash attention (-fa). Some models crash with it enabled."});
    specs.push_back({"kv_cache_type_k", "KV Cache (K)", &RuntimeOptions::kvCacheTypeK, RuntimeOptionApply::LoadTime, "f16", kvCacheTypes, {}, {},
        "KV cache data type for keys (-ctk). Lower precision uses less VRAM."});
    specs.push_back({"kv_cache_type_v", "KV Cache (V)", &RuntimeOptions::kvCacheTypeV, RuntimeOptionApply::LoadTime, "f16", kvCacheTypes, {}, {},
        "KV cache data type for values (-ctv). Lower precision uses less VRAM."});
    specs.push_back({"no_mmap", "No mmap", &RuntimeOptions::noMmap, RuntimeOptionApply::LoadTime, nullptr, {}, {}, {},
        "Alias of load_mode (--no-mmap): true is load_mode none, false is mmap. load_mode wins when both are set."});
    specs.push_back({"reasoning_budget", "Reasoning Budget", &RuntimeOptions::reasoningBudget, RuntimeOptionApply::Live, nullptr, {}, -1, {},
        "Token budget for the <think> block of local models with single-token <think>/</think> (a no-op for other models and harmony). Unset or -1: unlimited; 0: thinking off; N: the block is closed after N tokens. Applies live on a load call to a loaded model."});
    specs.push_back({"swa_full", "Full SWA Cache", &RuntimeOptions::swaFull, RuntimeOptionApply::LoadTime, nullptr, {}, {}, {},
        "Use full-size sliding window attention cache (--swa-full)."});
    specs.push_back({"n_gpu_layers", "GPU Layers", &RuntimeOptions::nGpuLayers, RuntimeOptionApply::LoadTime, 99, {}, 0, {},
        "Number of layers to offload to GPU (-ngl). 99 offloads all layers."});
    specs.push_back({"override_tensor", "Tensor Override", &RuntimeOptions::overrideTensor, RuntimeOptionApply::LoadTime, nullptr, {}, {}, {},
        "Tensor buffer overrides (-ot): <tensor name pattern>=<buffer type>, comma-separated, e.g. \"ffn_.*_exps=CPU\". The buffer types are the devices' (CPU, Vulkan0, CUDA0, ...)."});
    specs.push_back({"vulkan_no_host_visible_vram", "No Host-Visible VRAM", &RuntimeOptions::vulkanNoHostVisibleVram, RuntimeOptionApply::LoadTime, false, {}, {}, {},
        "Vulkan only: skip the host-visible (BAR-mapped) VRAM heap and allocate device-local memory only (GGML_VK_DISABLE_HOST_VISIBLE_VIDMEM)."});
    specs.push_back({"n_batch", "Batch Size", &RuntimeOptions::nBatch, RuntimeOptionApply::LoadTime, 2048, {}, 1, {},
        "Logical maximum batch size (-b): the most prompt tokens submitted in one decode call."});
    specs.push_back({"n_ubatch", "Micro-batch Size", &RuntimeOptions::nUbatch, RuntimeOptionApply::LoadTime, 512, {}, 1, {},
        "Physical maximum batch size (-ub): the most tokens computed at once. Larger uses more compute buffer memory."});
    specs.push_back({"n_threads", "Threads", &RuntimeOptions::nThreads, RuntimeOptionApply::LoadTime, nullptr, {}, 1, {},
        "CPU threads for generation (-t). Unset: all CPU cores."});
    specs.push_back({"n_threads_batch", "Batch Threads", &RuntimeOptions::nThreadsBatch, RuntimeOptionApply::LoadTime, nullptr, {}, 1, {},
        "CPU threads for prompt and batch processing (-tb). Unset: all CPU cores."});
    specs.push_back({"load_mode", "Load Mode", &RuntimeOptions::loadMode, RuntimeOptionApply::LoadTime, nullptr,
        {"auto", "none", "mmap", "mlock", "mmap_mlock", "direct_io"}, {}, {},
        "How the model file is loaded (--load-mode): auto (mmap unless a device lacks it), none, mmap, mlock (keep in RAM), mmap_mlock, direct_io. Unset: auto, except that a unified-memory GPU uses none."});
    specs.push_back({"no_kv_offload", "No KV Offload", &RuntimeOptions::noKvOffload, RuntimeOptionApply::LoadTime, false, {}, {}, {},
        "Keep the KV cache and the KQV ops on the CPU (-nkvo)."});
    specs.push_back({"split_mode", "Split Mode", &RuntimeOptions::splitMode, RuntimeOptionApply::LoadTime, "layer",
        {"none", "layer", "row", "tensor"}, {}, {},
        "How the model is split across several GPUs (-sm): none (main_gpu only), layer, row, tensor (experimental)."});
    specs.push_back({"tensor_split", "Tensor Split", &RuntimeOptions::tensorSplit, RuntimeOptionApply::LoadTime, nullptr, {}, 0, {},
        "Proportion of the model offloaded to each GPU (-ts), e.g. [3, 1]."});
    specs.push_back({"main_gpu", "Main GPU", &RuntimeOptions::mainGpu, RuntimeOptionApply::LoadTime, 0, {}, 0, {},
        "The GPU, among those the model loads on, for the whole model with split_mode none, or for intermediate results and KV with row (-mg)."});
    specs.push_back({"cpu_moe", "MoE Experts on CPU", &RuntimeOptions::cpuMoe, RuntimeOptionApply::LoadTime, false, {}, {}, {},
        "Keep the Mixture of Experts weights of every layer in the CPU (--cpu-moe). Applied after override_tensor."});
    specs.push_back({"n_cpu_moe", "MoE Layers on CPU", &RuntimeOptions::nCpuMoe, RuntimeOptionApply::LoadTime, 0, {}, 0, {},
        "Keep the Mixture of Experts weights of the first N layers in the CPU (--n-cpu-moe). cpu_moe covers them all."});

    return specs;
}

template<typename T>
bool jsonHasType(const nlohmann::json &value)
{
    if constexpr(std::is_same_v<T, bool>)
        return value.is_boolean();
    else if constexpr(std::is_same_v<T, int>)
        return value.is_number_integer();
    else if constexpr(std::is_same_v<T, std::string>)
        return value.is_string();
    else
        return value.is_array()&&std::all_of(value.begin(), value.end(), [](const nlohmann::json &item) { return item.is_number(); });
}

bool parseOption(const RuntimeOptionSpec &spec, const nlohmann::json &value, RuntimeOptions &opts, std::string &error)
{
    return std::visit([&](auto member)
    {
        using T=typename std::remove_reference_t<decltype(opts.*member)>::value_type;

        if(!jsonHasType<T>(value))
        {
            error="runtime option '"+spec.name+"' must be of type "+spec.typeName();
            return false;
        }

        T parsed=value.get<T>();

        if constexpr(std::is_same_v<T, int>)
        {
            if((spec.minimum.has_value()&&parsed<spec.minimum.value())||(spec.maximum.has_value()&&parsed>spec.maximum.value()))
            {
                error="runtime option '"+spec.name+"' is out of range";
                return false;
            }
        }
        else if constexpr(std::is_same_v<T, std::vector<double>>)
        {
            for(double item:parsed)
            {
                if((spec.minimum.has_value()&&item<spec.minimum.value())||(spec.maximum.has_value()&&item>spec.maximum.value()))
                {
                    error="runtime option '"+spec.name+"' has a number out of range";
                    return false;
                }
            }
        }
        else if constexpr(std::is_same_v<T, std::string>)
        {
            if(!spec.validValues.empty()&&std::find(spec.validValues.begin(), spec.validValues.end(), parsed)==spec.validValues.end())
            {
                error="runtime option '"+spec.name+"' has invalid value '"+parsed+"'";
                return false;
            }
        }

        opts.*member=parsed;
        return true;
    }, spec.field);
}

} // namespace

std::string RuntimeOptionSpec::typeName() const
{
    switch(field.index())
    {
        case 0: return "boolean";
        case 1: return "integer";
        case 2: return "string";
        default: return "array";
    }
}

const std::vector<RuntimeOptionSpec> &runtimeOptionRegistry()
{
    static const std::vector<RuntimeOptionSpec> registry=buildRegistry();
    return registry;
}

const RuntimeOptionSpec *findRuntimeOption(const std::string &name)
{
    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        if(spec.name==name)
            return &spec;
    }
    return nullptr;
}

void RuntimeOptions::mergeFrom(const RuntimeOptions &other)
{
    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        std::visit([&](auto member)
        {
            if((other.*member).has_value())
                this->*member=other.*member;
        }, spec.field);
    }
}

void RuntimeOptions::takeLiveOptions(const RuntimeOptions &other)
{
    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        if(spec.apply!=RuntimeOptionApply::Live)
            continue;
        std::visit([&](auto member)
        {
            this->*member=other.*member;
        }, spec.field);
    }
}

std::optional<std::string> RuntimeOptions::resolvedLoadMode() const
{
    if(loadMode.has_value())
        return loadMode;
    if(noMmap.has_value())
        return std::string(noMmap.value()?"none":"mmap");
    return std::nullopt;
}

bool RuntimeOptions::movesWeightsOffGpu() const
{
    if(cpuMoe.value_or(false)||nCpuMoe.value_or(0)>0||nGpuLayers.has_value())
        return true;
    if(!overrideTensor.has_value())
        return false;
    // "<pattern>=<buffer type>,...": a CPU buffer type is "CPU" or one of its
    // extra types ("CPU_REPACK", ...)
    std::istringstream list(overrideTensor.value());
    std::string item;
    while(std::getline(list, item, ','))
    {
        const size_t equals=item.find('=');
        if(equals!=std::string::npos&&item.compare(equals+1, 3, "CPU")==0)
            return true;
    }
    return false;
}

bool parseRuntimeOptions(const nlohmann::json &j, RuntimeOptions &opts, std::vector<std::string> &errors)
{
    size_t errorCount=errors.size();

    if(!j.is_object())
    {
        errors.push_back("runtime_options must be an object");
        return false;
    }

    for(auto it=j.begin(); it!=j.end(); ++it)
    {
        const RuntimeOptionSpec *spec=findRuntimeOption(it.key());
        if(!spec)
        {
            errors.push_back("unknown runtime option '"+it.key()+"'");
            continue;
        }

        std::string error;
        if(!parseOption(*spec, it.value(), opts, error))
            errors.push_back(error);
    }

    return errors.size()==errorCount;
}

nlohmann::json runtimeOptionsToJson(const RuntimeOptions &opts)
{
    nlohmann::json j=nlohmann::json::object();

    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        std::visit([&](auto member)
        {
            if((opts.*member).has_value())
                j[spec.name]=(opts.*member).value();
        }, spec.field);
    }
    return j;
}

nlohmann::json runtimeOptionCatalog()
{
    nlohmann::json options=nlohmann::json::array();

    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        nlohmann::json entry={
            {"name", spec.name},
            {"label", spec.label},
            {"type", spec.typeName()},
            {"apply", spec.apply==RuntimeOptionApply::Live?"live":"load"},
            {"description", spec.description},
            {"default", spec.defaultValue}
        };
        if(!spec.validValues.empty())
            entry["valid_values"]=spec.validValues;
        if(spec.typeName()=="array")
            entry["items"]="number";
        if(spec.minimum.has_value())
            entry["minimum"]=spec.minimum.value();
        if(spec.maximum.has_value())
            entry["maximum"]=spec.maximum.value();
        options.push_back(entry);
    }
    return options;
}

nlohmann::json runtimeOptionsSchema()
{
    nlohmann::json properties=nlohmann::json::object();

    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        nlohmann::json property={
            {"type", spec.typeName()},
            {"description", spec.description}
        };
        if(!spec.validValues.empty())
            property["enum"]=spec.validValues;
        // a list's range bounds each of its numbers
        nlohmann::json &bounded=spec.typeName()=="array"?(property["items"]={{"type", "number"}}):property;
        if(spec.minimum.has_value())
            bounded["minimum"]=spec.minimum.value();
        if(spec.maximum.has_value())
            bounded["maximum"]=spec.maximum.value();
        if(!spec.defaultValue.is_null())
            property["default"]=spec.defaultValue;
        properties[spec.name]=property;
    }

    return {
        {"type", "object"},
        {"description", "Runtime options for llama.cpp model loading and inference. Applied as defaults; can be overridden at load time via the API. Generated from the option registry (src/arbiterAI/runtimeOptions.cpp)."},
        {"properties", properties},
        {"additionalProperties", false}
    };
}

} // namespace arbiterAI
