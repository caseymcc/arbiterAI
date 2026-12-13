llama.cpp b12977 log text, captured through `llama_log_set` (what ModelRuntime's
log capture sees) by loading these files with libllama on Vulkan (Radeon 8060S):

| file | input |
|------|-------|
| `unsupported_arch.log` | Qwen3-0.6B-Q8_0 with `general.architecture` edited to `qwenz` |
| `file_corrupt_truncated.log` | its first 64 MiB |
| `file_corrupt_magic.log` | a file starting with `GGML` instead of `GGUF` |
| `context_too_large.log` | Qwen3-0.6B-Q8_0, `n_ctx` 4000000 (`n_ctx_train` 40960) |
| `insufficient_vram.log` | Qwen3-0.6B-Q8_0, n_ctx 32768, `GGML_VK_FORCE_MAX_BUFFER_SIZE=33554432` |
| `load_ok.log` | Qwen3-0.6B-Q8_0, n_ctx 4096: a successful load |

ggml-vulkan's own `std::cerr` lines (`ErrorOutOfDeviceMemory`) are not part of
the captured text. `load_ok.log` drops the debug-level `create_tensor: loading
tensor` and `llama_graph_n_input_tensors` lines and the teardown lines.

The repeated-model tests in `tests/modelRuntimeTests.cpp` use explicitly
constructed input derived from `load_ok.log`: they repeat its Vulkan model
record and rename its host model record to `CPU` or `CPU_Mapped`. These are
not unedited captures and do not demonstrate a real split-file load.
The b12977 source in `src/llama-model.cpp`, `llama_model::load_tensors`,
creates a mapped buffer for each file's tensor range and logs every buffer
in `pimpl->ctxs_bufs` separately. A small split GGUF loaded on CPU with
explicit mmap should therefore exercise repeated `CPU_Mapped` records;
that capture and its provenance are still required.
