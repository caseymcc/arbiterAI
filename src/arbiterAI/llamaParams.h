#ifndef _arbiterAI_llamaParams_h_
#define _arbiterAI_llamaParams_h_

#include "arbiterAI/runtimeOptions.h"
#include "arbiterAI/modelFitCalculator.h"

#include <llama.h>
#include <ggml-backend.h>

#include <string>
#include <vector>

namespace arbiterAI
{

/// One tensor buffer override: the tensors whose name matches \p pattern
/// (std::regex_search, as llama.cpp) go to buffer type \p bufferType ("CPU",
/// "Vulkan0", ...: ggml_backend_buft_name of a device's buffer type).
struct TensorOverride {
    std::string pattern;
    std::string bufferType;
};

/// upstream's expert-weight pattern (common.h LLM_FFN_EXPS_REGEX, b12977)
extern const char *const MoeExpertsPattern;

/// The overrides the options ask for, in order: override_tensor
/// ("pattern=BUFFER,pattern=BUFFER"), then cpu_moe (every layer's experts on
/// the CPU) or n_cpu_moe (those of layers 0..N-1), built as upstream's
/// --cpu-moe / --n-cpu-moe. Covering every known block uses one expert pattern;
/// unknown counts expand only within the registry's bounds.
/// \return false with \p error for an out-of-range n_cpu_moe or a malformed
/// override_tensor (an entry without '=' or a pattern that is no regex).
bool tensorOverrides(const RuntimeOptions &options, std::vector<TensorOverride> &overrides, std::string &error,
    std::optional<uint32_t> blockCount=std::nullopt);

/// Read general.architecture (STRING) and <arch>.block_count (UINT32) without
/// reading weights. Missing, unreadable or mistyped metadata names the key/file.
bool ggufBlockCount(const std::string &file, uint32_t &blockCount, std::string &error);

/// Where the options put the weights of the GGUF \p files (every shard), from
/// their tensor tables (read with no_alloc, no weights are read): the tensors an
/// override sends to a CPU buffer type, the input embeddings, the layers below
/// the first of the last n_gpu_layers (the output layer counts as the last
/// one) go to the CPU, the rest to the GPU, as llama.cpp places them.
/// \return false with \p error for an unreadable file or a malformed override.
bool readWeightPlacement(const std::vector<std::string> &files, const RuntimeOptions &options,
    WeightPlacement &placement, std::string &error);

/// What llama_model_params point at; it must outlive them.
struct LlamaModelStorage {
    std::vector<float> tensorSplit;
    std::vector<TensorOverride> overrides;
    std::vector<llama_model_tensor_buft_override> bufferOverrides;
    /// Why the options or metadata cannot be applied; empty on success.
    std::string error;
    bool invalidMetadata=false;
};

/// The llama.cpp model params the runtime options set: n_gpu_layers, load_mode
/// (or its no_mmap alias), split_mode, main_gpu, tensor_split and the tensor
/// buffer overrides. Devices and the unified-memory load mode are the caller's.
llama_model_params buildModelParams(const RuntimeOptions &options, LlamaModelStorage &storage,
    std::optional<uint32_t> blockCount=std::nullopt);

/// The fresh-load builder: validate metadata before expanding MoE overrides.
/// invalidMetadata distinguishes file errors from unsupported runtime options.
llama_model_params buildModelParams(const RuntimeOptions &options, LlamaModelStorage &storage,
    const std::string &file);

/// The llama.cpp context params of a context of \p contextSize tokens per
/// request: n_parallel slots (n_seq_max, n_ctx is contextSize times it),
/// kv_unified, flash_attn, the KV cache types, swa_full, n_batch, n_ubatch, the
/// thread counts and no_kv_offload. Used by a fresh load and by the Ready ->
/// Loaded promotion alike.
llama_context_params buildContextParams(const RuntimeOptions &options, uint32_t contextSize);

/// The ggml type a kv_cache_type_k/_v name names (ggml_type_name), GGML_TYPE_COUNT
/// for none.
ggml_type kvCacheType(const std::string &name);

/// The first of \p devices (null-terminated; null: every GPU) that cannot write
/// a KV cache of \p type (ggml's SET_ROWS into it): llama.cpp aborts the
/// process when it builds such a context. Empty when all of them can.
std::string deviceWithoutKvCacheType(ggml_type type, ggml_backend_dev_t *devices);

/// The effective settings of \p model, as the load log shows them.
std::string describeModelParams(const llama_model_params &model);
/// The effective settings of \p context, as the load log shows them.
std::string describeContextParams(const llama_context_params &context);

} // namespace arbiterAI

#endif//_arbiterAI_llamaParams_h_
