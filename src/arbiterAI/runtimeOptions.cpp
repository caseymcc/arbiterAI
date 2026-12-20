#include "arbiterAI/runtimeOptions.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <sstream>
#include <type_traits>

namespace arbiterAI
{

const char *const SamplingGroup="sampling";
const char *const SpeculativeGroup="speculative";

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
        "Token budget for the reasoning block of local models whose chat template has one, e.g. <think> (a no-op for other models and for api_format harmony). Unset or -1: unlimited; 0: thinking off, the block is closed as soon as it opens; N: the block is closed after N tokens. Applies live on a load call to a loaded model."});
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
    // b12977's ggml_threadpool_new_impl allocates/starts the requested workers
    // without a cap. Use ggml.h's GGML_MAX_N_THREADS, also for OpenMP builds.
    specs.push_back({"n_threads", "Threads", &RuntimeOptions::nThreads, RuntimeOptionApply::LoadTime, nullptr, {}, 1, 512,
        "CPU threads for generation (-t), at most 512 (ggml's supported thread limit). Unset: all CPU cores."});
    specs.push_back({"n_threads_batch", "Batch Threads", &RuntimeOptions::nThreadsBatch, RuntimeOptionApply::LoadTime, nullptr, {}, 1, 512,
        "CPU threads for prompt and batch processing (-tb), at most 512 (ggml's supported thread limit). Unset: all CPU cores."});
    specs.push_back({"load_mode", "Load Mode", &RuntimeOptions::loadMode, RuntimeOptionApply::LoadTime, nullptr,
        {"auto", "none", "mmap", "mlock", "mmap_mlock", "direct_io"}, {}, {},
        "How the model file is loaded (--load-mode): auto (mmap unless a device lacks it), none, mmap, mlock (keep in RAM), mmap_mlock, direct_io. Unset: auto, except that a unified-memory GPU uses none."});
    specs.push_back({"lazy_mode", "Lazy Tensors", &RuntimeOptions::lazyMode, RuntimeOptionApply::LoadTime, nullptr,
        {"auto", "on", "off"}, {}, {},
        "On-demand reading of the tensors the architecture marks, such as the per-layer embedding (engram) tables of Qwen4 and Gemma 3n (--lazy-mode): on reads their rows from the file as tokens need them, through the page cache (needs mmap); off reads them whole into RAM at load; auto is on for such tensors over 4 GiB. Unset: auto."});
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
    specs.push_back({"n_cpu_moe", "MoE Layers on CPU", &RuntimeOptions::nCpuMoe, RuntimeOptionApply::LoadTime, 0, {}, 0, 256,
        "Keep the Mixture of Experts weights of the first N layers in the CPU (--n-cpu-moe), at most 256. cpu_moe covers them all regardless of layer count."});
    specs.push_back({"chat_template", "Chat Template", &RuntimeOptions::chatTemplate, RuntimeOptionApply::LoadTime, nullptr, {}, {}, {},
        "A jinja chat template that replaces the GGUF's (--chat-template), for a model whose own is missing or wrong. Unset: the GGUF's tokenizer.chat_template, else ChatML. The template renders the prompt and decides how reasoning and tool calls are parsed from the reply."});

    specs.push_back({"mmproj_use_gpu", "Projector on GPU", &RuntimeOptions::mmprojUseGpu, RuntimeOptionApply::LoadTime, true, {}, {}, {},
        "Vision models: run the multimodal projector (the variant's mmproj) on the GPU (inverse of --no-mmproj-offload). False runs the image encoder on the CPU, e.g. when the GPU backend is unstable for it or VRAM is short."});
    specs.push_back({"image_min_tokens", "Image Min Tokens", &RuntimeOptions::imageMinTokens, RuntimeOptionApply::LoadTime, nullptr, {}, 1, {},
        "Vision models with dynamic resolution: the fewest tokens an image is encoded to (--image-min-tokens). More is more accurate (Qwen-VL wants 1024 for grounding and OCR) and costs more prompt. Unset: the mmproj's own."});
    specs.push_back({"image_max_tokens", "Image Max Tokens", &RuntimeOptions::imageMaxTokens, RuntimeOptionApply::LoadTime, nullptr, {}, 1, {},
        "Vision models with dynamic resolution: the most tokens an image is encoded to (--image-max-tokens); caps the prompt cost of large images. Unset: the mmproj's own."});
    specs.push_back({"n_parallel", "Parallel Slots", &RuntimeOptions::nParallel, RuntimeOptionApply::LoadTime, 1, {}, 1, {},
        "How many requests the model serves at once (-np), each on a slot of its own; more wait for a free slot. The context size stays the context of one request: the KV cache is the context size times n_parallel, and the fit check counts it."});
    specs.push_back({"prefill_yield", "Long Prompt Yield %", &RuntimeOptions::prefillYield, RuntimeOptionApply::LoadTime, 0, {}, 0, 90,
        "With n_parallel > 1: the percentage of the time that requests with far less left to do get while a long prompt is processed. The prompt is then decoded in pieces of 512 tokens, and the others run between the pieces at their full speed. It applies only to a prompt with 2048 or more tokens left, and only while another request is generating or has a prompt at most a quarter as long; a long prompt on its own runs at full speed. 0: off, a long prompt may fill every step until it is done."});
    specs.push_back({"prompt_cache_affinity_protection_seconds", "Prompt Cache Affinity Protection", &RuntimeOptions::promptCacheAffinityProtectionSeconds,
        RuntimeOptionApply::LoadTime, 300, {}, 0, {},
        "Seconds of soft retention preference after successful keyed local inference. 0 disables protection but keeps named lookup. Applies at model load; under pressure protected capacity can still be reclaimed."});
    specs.push_back({"ctx_checkpoints", "Context Checkpoints", &RuntimeOptions::ctxCheckpoints, RuntimeOptionApply::LoadTime, 32, {}, 0, {},
        "Hybrid and recurrent models (Qwen3.5 and later, Mamba, LFM2): the most context checkpoints a slot keeps (--ctx-checkpoints). Their memory cannot drop the end of a sequence, so a cache_prompt request that shares only part of the slot's cells would decode its whole prompt again; a checkpoint is the state the memory cannot roll back, saved during the prompt (in RAM, about one recurrent state each), and the request resumes from the last one inside the shared prefix. 0: off."});
    specs.push_back({"checkpoint_min_step", "Checkpoint Spacing", &RuntimeOptions::checkpointMinStep, RuntimeOptionApply::LoadTime, 8192, {}, 1, {},
        "The fewest prompt tokens between two checkpoints in the middle of a prompt (--checkpoint-min-step); every prompt also gets one n_ubatch + 4 and one 4 tokens before its end, where the next turn of a conversation resumes."});
    specs.push_back({"kv_unified", "Unified KV Cache", &RuntimeOptions::kvUnified, RuntimeOptionApply::LoadTime, nullptr, {}, {}, {},
        "With n_parallel > 1: one KV buffer that the slots share (-kvu), instead of a fixed part per slot. Each request still gets at most its context, and shared prompt prefixes attend faster; without it, sequences that share little run faster. Unset: llama.cpp's default, off."});

    // The sampling group: per-model defaults of llama-server's request fields.
    // A request's field wins, then this, then the GGUF's general.sampling.*
    // value (temperature, top_k, top_p, min_p, xtc_*, repeat_penalty,
    // repeat_last_n, mirostat*, samplers), then the default: llama.cpp's.
    const std::string fromGguf=" Unset: the GGUF's general.sampling value, else the default.";
    auto sampling=[&specs](RuntimeOptionSpec spec)
    {
        spec.apply=RuntimeOptionApply::Live;
        spec.group=SamplingGroup;
        specs.push_back(std::move(spec));
    };
    sampling({"temperature", "Temperature", &RuntimeOptions::temperature, {}, 0.8, {}, 0, {},
        "Sampling temperature; 0 samples greedily. Applies when a request sends none."+fromGguf});
    sampling({"top_k", "Top-K", &RuntimeOptions::topK, {}, 40, {}, 0, {},
        "Keep the K most likely tokens; 0 keeps them all."+fromGguf});
    sampling({"top_p", "Top-P", &RuntimeOptions::topP, {}, 0.95, {}, 0, 1,
        "Keep the most likely tokens whose probabilities add up to P; 1 is off."+fromGguf});
    sampling({"min_p", "Min-P", &RuntimeOptions::minP, {}, 0.05, {}, 0, 1,
        "Drop tokens less likely than P times the most likely one; 0 is off."+fromGguf});
    sampling({"typical_p", "Typical-P", &RuntimeOptions::typicalP, {}, 1.0, {}, 0, 1,
        "Locally typical sampling; 1 is off."});
    sampling({"top_n_sigma", "Top-n-sigma", &RuntimeOptions::topNSigma, {}, -1.0, {}, {}, {},
        "Keep the tokens within n standard deviations of the top logit; -1 is off."});
    sampling({"min_keep", "Min Keep", &RuntimeOptions::minKeep, {}, 0, {}, 0, {},
        "The fewest tokens each sampler keeps; 0 is off."});
    sampling({"repeat_penalty", "Repeat Penalty", &RuntimeOptions::repeatPenalty, {}, 1.0, {}, 0, {},
        "Penalty on tokens of the last repeat_last_n; 1 is off."+fromGguf});
    sampling({"repeat_last_n", "Repeat Window", &RuntimeOptions::repeatLastN, {}, 64, {}, -1, {},
        "How many of the last tokens the repetition penalties look at; 0 is off, -1 the model's training context."+fromGguf});
    sampling({"presence_penalty", "Presence Penalty", &RuntimeOptions::presencePenalty, {}, 0.0, {}, -2, 2,
        "Penalty on tokens of the last repeat_last_n, once each; 0 is off."});
    sampling({"frequency_penalty", "Frequency Penalty", &RuntimeOptions::frequencyPenalty, {}, 0.0, {}, -2, 2,
        "Penalty on tokens of the last repeat_last_n, per occurrence; 0 is off."});
    sampling({"dry_multiplier", "DRY Multiplier", &RuntimeOptions::dryMultiplier, {}, 0.0, {}, 0, {},
        "DRY (don't repeat yourself) penalty on tokens that extend a repeated sequence; 0 is off."});
    sampling({"dry_base", "DRY Base", &RuntimeOptions::dryBase, {}, 1.75, {}, 0, {},
        "DRY: the penalty grows as multiplier * base ^ (repeat length - allowed length)."});
    sampling({"dry_allowed_length", "DRY Allowed Length", &RuntimeOptions::dryAllowedLength, {}, 2, {}, 0, {},
        "DRY: repeats up to this length are not penalized."});
    sampling({"dry_penalty_last_n", "DRY Window", &RuntimeOptions::dryPenaltyLastN, {}, 64, {}, -1, {},
        "DRY: how many of the last tokens are scanned for repeats; 0 is off, -1 the model's training context."});
    sampling({"dry_sequence_breakers", "DRY Breakers", &RuntimeOptions::drySequenceBreakers, {}, {"\n", ":", "\"", "*"}, {}, {}, {},
        "DRY: strings that end a repeated sequence."});
    sampling({"xtc_probability", "XTC Probability", &RuntimeOptions::xtcProbability, {}, 0.0, {}, 0, 1,
        "XTC (exclude top choices): the chance of removing the most likely tokens; 0 is off."+fromGguf});
    sampling({"xtc_threshold", "XTC Threshold", &RuntimeOptions::xtcThreshold, {}, 0.1, {}, 0, 1,
        "XTC: tokens above this probability are removed, all but the least likely of them; above 0.5 is off."+fromGguf});
    sampling({"mirostat", "Mirostat", &RuntimeOptions::mirostat, {}, 0, {}, 0, 2,
        "Mirostat sampling: 0 off, 1 Mirostat, 2 Mirostat 2.0. It replaces top_k, top_p, min_p, typical_p and XTC."+fromGguf});
    sampling({"mirostat_tau", "Mirostat Tau", &RuntimeOptions::mirostatTau, {}, 5.0, {}, 0, {},
        "Mirostat: the target entropy."+fromGguf});
    sampling({"mirostat_eta", "Mirostat Eta", &RuntimeOptions::mirostatEta, {}, 0.1, {}, 0, {},
        "Mirostat: the learning rate."+fromGguf});
    sampling({"dynatemp_range", "Dynamic Temp Range", &RuntimeOptions::dynatempRange, {}, 0.0, {}, 0, {},
        "Dynamic temperature: the temperature varies by up to this much with the entropy; 0 is off."});
    sampling({"dynatemp_exponent", "Dynamic Temp Exponent", &RuntimeOptions::dynatempExponent, {}, 1.0, {}, {}, {},
        "Dynamic temperature: how the entropy maps to the temperature."});
    sampling({"samplers", "Sampler Order", &RuntimeOptions::samplers, {},
        {"penalties", "dry", "top_n_sigma", "top_k", "typ_p", "top_p", "min_p", "xtc", "temperature"},
        {"penalties", "dry", "top_n_sigma", "top_k", "typ_p", "top_p", "min_p", "xtc", "temperature"}, {}, {},
        "The samplers of the chain, in order; a sampler left out does not run. A seeded random pick always ends the chain."+fromGguf});

    // The speculative group: a proposer guesses the next tokens and the model
    // checks them in one batch (llama-server's --spec-*)
    auto speculative=[&specs](RuntimeOptionSpec spec)
    {
        spec.apply=RuntimeOptionApply::LoadTime;
        spec.group=SpeculativeGroup;
        specs.push_back(std::move(spec));
    };
    const std::string draftOnly=" draft and mtp only: the n-gram types draft as much as their match holds.";
    speculative({"types", "Types", &RuntimeOptions::specTypes, {}, {"none"},
        {"none", "draft", "mtp", "ngram_simple", "ngram_map_k", "ngram_map_k4v", "ngram_mod", "ngram_cache"}, {}, {},
        "The proposers of speculative decoding (--spec-type). Each step the first that has a guess proposes the next tokens, "
        "n-gram types before draft and mtp, and the model checks them in one batch: the output is what the model alone "
        "samples, faster when the guesses hold. ngram_simple, ngram_map_k, ngram_map_k4v, ngram_mod and ngram_cache look the "
        "guess up in the request's own tokens (repetitive text, code edits); draft runs draft_model; mtp the model's own "
        "multi-token-prediction layers. none, or unset: off. Requests with images are not speculated."});
    speculative({"draft_model", "Draft Model", &RuntimeOptions::specDraftModel, {}, nullptr, {}, {}, {},
        "draft: the model config whose model drafts (-md); it must share the model's vocabulary. It downloads and loads with the model."});
    speculative({"draft_variant", "Draft Variant", &RuntimeOptions::specDraftVariant, {}, nullptr, {}, {}, {},
        "draft: the variant of draft_model. Unset: its default variant."});
    speculative({"draft_n_gpu_layers", "Draft GPU Layers", &RuntimeOptions::specDraftNGpuLayers, {}, nullptr, {}, 0, {},
        "draft: the layers of the draft model offloaded to the GPU (-ngld). Unset: the model's n_gpu_layers."});
    speculative({"cache_type_k", "Draft KV Cache (K)", &RuntimeOptions::specCacheTypeK, {}, nullptr, kvCacheTypes, {}, {},
        "The key type of the draft context's KV cache (-ctkd). Unset: mtp uses kv_cache_type_k, as the drafting layers are the model's own; a draft model f16."});
    speculative({"cache_type_v", "Draft KV Cache (V)", &RuntimeOptions::specCacheTypeV, {}, nullptr, kvCacheTypes, {}, {},
        "The value type of the draft context's KV cache (-ctvd). Unset: mtp uses kv_cache_type_v, as the drafting layers are the model's own; a draft model f16."});
    speculative({"n_max", "Max Draft", &RuntimeOptions::specNMax, {}, 3, {}, 0, {},
        "The most tokens drafted in one step (--spec-draft-n-max)."+draftOnly});
    speculative({"n_min", "Min Draft", &RuntimeOptions::specNMin, {}, 0, {}, 0, {},
        "A shorter draft is not checked (--spec-draft-n-min)."+draftOnly});
    speculative({"p_min", "Min Draft Probability", &RuntimeOptions::specPMin, {}, 0.0, {}, 0, 1,
        "Drafting stops at a token the drafter is less sure of (--spec-draft-p-min)."+draftOnly});

    for(RuntimeOptionSpec &spec:specs)
    {
        if(std::holds_alternative<std::optional<int> RuntimeOptions::*>(spec.field))
        {
            spec.minimum=std::max(spec.minimum.value_or(std::numeric_limits<int>::min()),
                static_cast<double>(std::numeric_limits<int>::min()));
            spec.maximum=std::min(spec.maximum.value_or(std::numeric_limits<int>::max()),
                static_cast<double>(std::numeric_limits<int>::max()));
        }
    }
    return specs;
}

bool isGroupName(const std::string &name)
{
    const std::vector<RuntimeOptionGroup> &groups=runtimeOptionGroups();
    return std::any_of(groups.begin(), groups.end(), [&name](const RuntimeOptionGroup &group) { return group.name==name; });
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
    else if constexpr(std::is_same_v<T, double>)
        return value.is_number();
    else if constexpr(std::is_same_v<T, std::vector<std::string>>)
        return value.is_array()&&std::all_of(value.begin(), value.end(), [](const nlohmann::json &item) { return item.is_string(); });
    else
        return value.is_array()&&std::all_of(value.begin(), value.end(), [](const nlohmann::json &item) { return item.is_number(); });
}

/// A bound as JSON: a whole number as an integer, so integer options print 0, not 0.0.
nlohmann::json boundJson(double bound)
{
    if(bound==static_cast<double>(static_cast<long long>(bound)))
        return static_cast<long long>(bound);
    return bound;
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

        if constexpr(std::is_same_v<T, int>)
        {
            // Check signedness before conversion: get<int>() narrows silently,
            // and even get<int64_t>() can wrap an unsigned JSON integer.
            const bool nativeRange=value.is_number_unsigned()?
                value.get<nlohmann::json::number_unsigned_t>()<=static_cast<uint64_t>(std::numeric_limits<int>::max()):
                value.get<nlohmann::json::number_integer_t>()>=std::numeric_limits<int>::min()
                    &&value.get<nlohmann::json::number_integer_t>()<=std::numeric_limits<int>::max();
            if(!nativeRange)
            {
                error="runtime option '"+spec.name+"' is out of range";
                return false;
            }
        }

        if constexpr(std::is_same_v<T, int>||std::is_same_v<T, double>)
        {
            const double number=value.get<double>();
            if((spec.minimum.has_value()&&number<spec.minimum.value())||(spec.maximum.has_value()&&number>spec.maximum.value()))
            {
                error="runtime option '"+spec.name+"' is out of range";
                return false;
            }
        }

        T parsed=value.get<T>();

        if constexpr(std::is_same_v<T, std::vector<double>>)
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
        else if constexpr(std::is_same_v<T, std::vector<std::string>>)
        {
            for(const std::string &item:parsed)
            {
                if(!spec.validValues.empty()&&std::find(spec.validValues.begin(), spec.validValues.end(), item)==spec.validValues.end())
                {
                    error="runtime option '"+spec.name+"' has invalid value '"+item+"'";
                    return false;
                }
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
        case 4: return "number";
        default: return "array";
    }
}

std::string RuntimeOptionSpec::itemTypeName() const
{
    switch(field.index())
    {
        case 3: return "number";
        case 5: return "string";
        default: return std::string();
    }
}

const std::vector<RuntimeOptionGroup> &runtimeOptionGroups()
{
    static const std::vector<RuntimeOptionGroup> groups={
        {SamplingGroup, "Sampling (defaults of a request's fields)",
            "Per-model defaults of the sampling fields of a request, by the request's names. A request's field wins, then these, then the GGUF's general.sampling.* values, then llama.cpp's defaults. Apply live on a load call to a loaded model."},
        {SpeculativeGroup, "Speculative Decoding",
            "Speculative decoding: a proposer guesses the next tokens and the model checks them in one batch, so the output is the same, sooner. Load-time options."}
    };
    return groups;
}

const std::vector<RuntimeOptionSpec> &runtimeOptionRegistry()
{
    static const std::vector<RuntimeOptionSpec> registry=buildRegistry();
    return registry;
}

const RuntimeOptionSpec *findRuntimeOption(const std::string &name, const std::string &group)
{
    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        if(spec.name==name&&spec.group==group)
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
    if(cpuMoe.value_or(false)||nCpuMoe.value_or(0)>0)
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

    auto parseGroup=[&](const nlohmann::json &object, const std::string &group)
    {
        for(auto it=object.begin(); it!=object.end(); ++it)
        {
            if(group.empty()&&isGroupName(it.key()))
            {
                if(it.value().is_object())
                    continue;
                errors.push_back("runtime option '"+it.key()+"' must be an object");
                continue;
            }

            const RuntimeOptionSpec *spec=findRuntimeOption(it.key(), group);
            if(!spec)
            {
                errors.push_back(group.empty()?"unknown runtime option '"+it.key()+"'"
                    :"unknown "+group+" option '"+it.key()+"'");
                continue;
            }

            std::string error;
            if(!parseOption(*spec, it.value(), opts, error))
                errors.push_back(error);
        }
    };

    parseGroup(j, std::string());
    for(const RuntimeOptionGroup &group:runtimeOptionGroups())
    {
        if(j.contains(group.name)&&j[group.name].is_object())
            parseGroup(j[group.name], group.name);
    }

    return errors.size()==errorCount;
}

bool checkSamplingFields(const nlohmann::json &fields, std::vector<std::string> &errors, const std::string &group)
{
    size_t errorCount=errors.size();
    RuntimeOptions parsed;

    for(auto it=fields.begin(); it!=fields.end(); ++it)
    {
        const RuntimeOptionSpec *spec=findRuntimeOption(it.key(), group);
        if(!spec)
            continue;

        std::string error;
        if(!parseOption(*spec, it.value(), parsed, error))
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
                (spec.group.empty()?j:j[spec.group])[spec.name]=(opts.*member).value();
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
        if(!spec.group.empty())
            entry["group"]=spec.group;
        if(!spec.validValues.empty())
            entry["valid_values"]=spec.validValues;
        if(!spec.itemTypeName().empty())
            entry["items"]=spec.itemTypeName();
        if(spec.minimum.has_value())
            entry["minimum"]=boundJson(spec.minimum.value());
        if(spec.maximum.has_value())
            entry["maximum"]=boundJson(spec.maximum.value());
        options.push_back(entry);
    }
    return options;
}

nlohmann::json runtimeOptionsSchema()
{
    nlohmann::json properties=nlohmann::json::object();
    std::map<std::string, nlohmann::json> groupProperties;

    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        nlohmann::json property={
            {"type", spec.typeName()},
            {"description", spec.description}
        };
        // a list's valid values and range bound each of its items
        nlohmann::json &bounded=spec.itemTypeName().empty()?property:(property["items"]={{"type", spec.itemTypeName()}});
        if(!spec.validValues.empty())
            bounded["enum"]=spec.validValues;
        if(spec.minimum.has_value())
            bounded["minimum"]=boundJson(spec.minimum.value());
        if(spec.maximum.has_value())
            bounded["maximum"]=boundJson(spec.maximum.value());
        if(!spec.defaultValue.is_null())
            property["default"]=spec.defaultValue;
        (spec.group.empty()?properties:groupProperties[spec.group])[spec.name]=property;
    }

    for(const RuntimeOptionGroup &group:runtimeOptionGroups())
    {
        properties[group.name]={
            {"type", "object"},
            {"description", group.description},
            {"properties", groupProperties[group.name]},
            {"additionalProperties", false}
        };
    }

    return {
        {"type", "object"},
        {"description", "Runtime options for llama.cpp model loading and inference. Applied as defaults; can be overridden at load time via the API. Generated from the option registry (src/arbiterAI/runtimeOptions.cpp)."},
        {"properties", properties},
        {"additionalProperties", false}
    };
}

} // namespace arbiterAI
