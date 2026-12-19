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
in `pimpl->ctxs_bufs` separately (lines 2046–2066 and 2131–2134 at that tag).

## Allocation captures (2026-12-19)

These three additional files are **unedited, complete callback captures**,
including debug and teardown messages. `capture.cpp` installs `llama_log_set`
before backend initialization and writes every callback message, serialized
by a mutex. Messages written directly to stderr by a backend would not be
included. No callback lines were omitted or duplicated.
Native trailing spaces on `print_info: file size` records are retained;
`git diff --check` therefore flags one such line in each new capture.

They use the project's installed debug static libraries from upstream
`ggml-org/llama.cpp` tag **b12977**, vcpkg `llama-cpp` version 12977#1
(the project's existing GGML_MAX_NAME patch), GCC 13, on Linux x64.
The Vulkan device is Radeon 8060S / RADV GFX1151; the CPU is Ryzen AI MAX+ 395.
The harness loads a model, creates a context, then frees both; it does not
decode tokens. All captures ran under `mm run --lock gpu`.

| File | Model reference / load settings |
|------|---------------------------------|
| `lfm3_iswa.log` | `lfm3-1.7b-gguf` / LiquidAI/LFM3-1.7B-GGUF, `LFM3-1.7B-Q4_K_M.gguf`; 99 GPU layers, auto load mode (mmap disabled on this UMA device) |
| `qwen35_recurrent.log` | `qwen35-0.8b-vision-test` / ggml-org/Qwen3.5-0.8B-GGUF, `Qwen3.5-0.8B-Q8_0.gguf`; 99 GPU layers, auto load mode; no projector loaded |
| `lfm3_split_mmap.log` | Same LFM3 model split into two shards with upstream b12977 `gguf-split`; 0 GPU model layers, **explicit mmap**. Weights and KV/RS are CPU allocations; default operation offload still reserves a Vulkan compute buffer. This is not a GPU alias for CPU memory. |

All contexts use `n_ctx=4096`, `n_batch=512`, `n_ubatch=512`,
`n_threads=4`, `n_threads_batch=4`. All other model/context parameters
are `llama_model_default_params()` / `llama_context_default_params()`
(including automatic flash attention and operation offload).

Input SHA256:

```text
3793e1e6e2266919d6e015287221b41100175a98eddaba92e111aed3b05c93c4  LFM3-1.7B-Q4_K_M.gguf
49738991d8d1441056f9048043a518bf61ff8c83bb51eed9b621358f7797da30  Qwen3.5-0.8B-Q8_0.gguf
```

Exact commands, from the project container at `/app` (set `MM_TASK_DIR` to
an output directory when reproducing outside master-mind):

```bash
mm ref search lfm3
mm ref search qwen35
mm ref get lfm3-1.7b-gguf
mm ref get qwen35-0.8b-vision-test
mkdir -p "$MM_TASK_DIR/step1"
c++ -std=c++17 -O0 -g tests/data/llamaLogs/b12977/capture.cpp \
  -Ibuild/linux_x64_debug/vcpkg_installed/x64-linux/include \
  -Wl,--start-group \
  build/linux_x64_debug/vcpkg_installed/x64-linux/debug/lib/lib{llama,ggml,ggml-cpu,ggml-vulkan,ggml-base}.a \
  -Wl,--end-group -lvulkan -fopenmp -lpthread -ldl \
  -o "$MM_TASK_DIR/step1/capture"
curl -fL --max-time 30 \
  https://raw.githubusercontent.com/ggml-org/llama.cpp/b12977/tools/gguf-split/gguf-split.cpp \
  -o "$MM_TASK_DIR/step1/gguf-split.cpp"
c++ -std=c++17 -O0 -g "$MM_TASK_DIR/step1/gguf-split.cpp" \
  -Ibuild/linux_x64_debug/vcpkg_installed/x64-linux/include \
  -Ibuild/linux_x64_debug/vcpkg_installed/x64-linux/include/llama-common \
  -Wl,--start-group build/linux_x64_debug/libarbiterai_llama_buildinfo.a \
  build/linux_x64_debug/vcpkg_installed/x64-linux/debug/lib/lib{llama,ggml,ggml-cpu,ggml-vulkan,ggml-base}.a \
  -Wl,--end-group -lvulkan -fopenmp -lpthread -ldl \
  -o "$MM_TASK_DIR/step1/llama-gguf-split"
mm run --lock gpu -- "$MM_TASK_DIR/step1/capture" \
  /refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf "$MM_TASK_DIR/step1/lfm3_iswa.log" 99 0
mm run --lock gpu -- "$MM_TASK_DIR/step1/capture" \
  /refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf "$MM_TASK_DIR/step1/qwen35_recurrent.log" 99 0
"$MM_TASK_DIR/step1/llama-gguf-split" --split-max-size 600M \
  /refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf "$MM_TASK_DIR/step1/lfm3-split"
mm run --lock gpu -- "$MM_TASK_DIR/step1/capture" \
  "$MM_TASK_DIR/step1/lfm3-split-00001-of-00002.gguf" "$MM_TASK_DIR/step1/lfm3_split_mmap.log" 0 1
```

Independent expected MiB, rounding **each record** as the existing parser does:

| Capture / backend | Model | KV | RS | Compute | Device total | CPU mapped (outside total) |
|-------------------|------:|---:|---:|--------:|-------------:|---------------------------:|
| LFM3 / Vulkan0 | round(1040.82) = 1041 | 48 + 40 = 88 | round(0.61) = 1 | round(274.02) = 274 | **1404** | 0 |
| Qwen3.5 / Vulkan0 | round(763.78) = 764 | 48 | round(19.27) = 19 | round(497.02) = 497 | **1328** | 0 |
| Split LFM3 / CPU | 0 | 48 + 40 = 88 | round(0.61) = 1 | 0 | **89** | round(569.37) + round(471.46) = **1040** |
| Split LFM3 / Vulkan0 | 0 | 0 | 0 | round(475.38) = 475 | **475** | (same mapped memory above) |

`Vulkan_Host` model/compute records are excluded from these totals.
KV summary records repeat the cache totals and must not be counted again.
The `RecurrentOnlyBackendIsReported` test is explicitly constructed from
the split capture's single real CPU RS record; it isolates the RS-only path
that the complete captures do not exercise.

### Repeated ordinary model buffer coverage limitation

The real split CPU mmap capture exercises repeated `CPU_Mapped` records.
An additional attempt used the same two shards with 99 GPU layers and
explicit mmap:

```bash
mm run --lock gpu -- "$MM_TASK_DIR/step1/capture" \
  "$MM_TASK_DIR/step1/lfm3-split-00001-of-00002.gguf" "$MM_TASK_DIR/step1/lfm3_split_vulkan_mmap.log" 99 1
```

It emitted one `CPU_Mapped` model buffer (205.08 MiB) and one `Vulkan0`
model buffer (1040.82 MiB), so splitting did not produce repeated ordinary
model buffers on this backend. The source's non-host-pointer allocation
branch allocates one buffer per tensor context rather than one per file.
That unsuccessful arrangement's log stays in task evidence, not as another
regression fixture. Ordinary repeated model buffers and interleaved devices
therefore retain the explicitly constructed focused test described above;
no duplicated records are presented as a real capture.
