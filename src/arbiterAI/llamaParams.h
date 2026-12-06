#ifndef _arbiterAI_llamaParams_h_
#define _arbiterAI_llamaParams_h_

#include "arbiterAI/runtimeOptions.h"

#include <llama.h>
#include <ggml-backend.h>

#include <string>
#include <vector>

namespace arbiterAI
{

/// The llama.cpp model params the runtime options set: n_gpu_layers, load_mode
/// (or its no_mmap alias), split_mode, main_gpu and tensor_split. The params
/// point at \p tensorSplit, which must outlive them. Devices, buffer overrides
/// and the unified-memory load mode are the caller's.
llama_model_params buildModelParams(const RuntimeOptions &options, std::vector<float> &tensorSplit);

/// The llama.cpp context params of a context of \p contextSize tokens: flash_attn,
/// the KV cache types, swa_full, n_batch, n_ubatch, the thread counts and
/// no_kv_offload. Used by a fresh load and by the Ready -> Loaded promotion alike.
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
