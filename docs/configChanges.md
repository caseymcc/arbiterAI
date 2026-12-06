# Config changes

One entry per ArbiterAI version, newest first. Each entry lists the model/server config fields that were
added, renamed or removed (with their defaults), the llama.cpp build the version ships, and how to update an
existing config. Agents update the default configs in `arbiterAI_config` from this file.

A config that uses a field added here sets `compatibility.min_client_version` to the version that first reads
it: older servers ignore fields they don't know.

---

## 0.1.17: llama.cpp b9204 → b12977, runtime options from one registry

**llama.cpp build:** b12977 (v1.1.1, 2026-12-04, ggml 1.2.0). VibeVoice is built against the same ggml.

**Schema:** `schema_version` 1.2.0. The schema is now enforced: a model entry that does not match it is skipped
at load with a logged reason (the rest of its file still loads), and an injected config that does not match is
refused. `runtime_options` takes only the options below (`additionalProperties: false`); the list comes from the
option registry (`GET /api/runtime-options`). `schema_version` may be absent, `sha256` may be empty (not
verified) and a download `url` may be empty (the file is provided locally), as the loader already allowed.

### Config fields added

Every field is read first by 0.1.17; a config that uses one sets `compatibility.min_client_version: "0.1.17"`.

| field | default | what it does |
|-------|---------|--------------|
| `default_context` (model) | absent: the largest context that fits | Context of a load that gives none. A context the load gives still wins. |
| `runtime_options.n_batch` | 2048 | Logical batch size (`-b`). |
| `runtime_options.n_ubatch` | 512 | Physical batch size (`-ub`). |
| `runtime_options.n_threads` | all CPU cores | Generation threads (`-t`). |
| `runtime_options.n_threads_batch` | all CPU cores | Prompt/batch threads (`-tb`). |
| `runtime_options.load_mode` | `auto` (`none` on a unified-memory GPU) | `auto`, `none`, `mmap`, `mlock`, `mmap_mlock`, `direct_io` (`--load-mode`; llama-server spells the last two `mmap+mlock` and `dio`). |
| `runtime_options.no_kv_offload` | `false` | KV cache on the CPU (`-nkvo`). |
| `runtime_options.split_mode` | `layer` | `none`, `layer`, `row`, `tensor` (`-sm`). |
| `runtime_options.tensor_split` | even | Array of numbers ≥ 0, the share per GPU (`-ts`). |
| `runtime_options.main_gpu` | 0 | `-mg`. |
| `runtime_options.cpu_moe` | `false` | Every layer's MoE expert weights on the CPU (`--cpu-moe`). |
| `runtime_options.n_cpu_moe` | 0 | The first N layers' MoE expert weights on the CPU (`--n-cpu-moe`). |
| `runtime_options.vulkan_no_host_visible_vram` | `false` | Was read only from the server config; now also from model configs and allowed by the schema. |

### Config fields changed

| field | before | now |
|-------|--------|-----|
| `runtime_options.kv_cache_type_k` / `_v` | `f32`, `f16`, `bf16`, `q8_0`, `q4_0`, `q4_1`, `q5_0`, `q5_1` | adds `f8_e4m3` and `iq4_nl` (b12977's list). A type the GPU cannot write (`f8_e4m3` on Vulkan) refuses the load (`unsupported_option`) unless `no_kv_offload` is set. |
| `runtime_options.override_tensor` | parsed, never applied | applied: `<tensor name pattern>=<buffer type>,…` (`-ot`); an unknown buffer type or an entry without `=` refuses the load. |
| `runtime_options.no_mmap` | its own option | an alias of `load_mode` (`true`: `none`, `false`: `mmap`); `load_mode` wins. |
| `runtime_options.reasoning_budget` | minimum 0 | minimum -1 (`-1`: unlimited, as llama-server). |
| any runtime option | unknown names and bad values ignored | unknown names, wrong types and out-of-range values are skipped with a warning in configs and the server config, and refused with 400 on `POST /api/models/{m}/load`. |

| field | before | now |
|-------|--------|-----|
| `runtime_options.no_mmap` | `true`: mmap off; unset or `false`: mmap on | `true`: load mode `none`; `false`: `mmap`; unset: upstream's `auto` (mmap unless a device can't map host memory). On a unified-memory GPU an unset `no_mmap` still turns mmap off, as before. |

### Upstream parameters

These are llama.cpp's own parameters. ArbiterAI's configs never exposed them, but configs or notes copied from
llama.cpp tools may name them:

- `use_mmap`, `use_mlock` and `use_direct_io` are gone. They are now one `load_mode`: `auto` (default), `none`,
  `mmap`, `mlock`, `mmap+mlock`, `dio` (the names llama-server's `--load-mode` takes). ArbiterAI sets it from
  `runtime_options.load_mode` or its alias `no_mmap` (above); the load log prints it (`load_mode=none`).
- `defrag_thold` is gone (it was already deprecated and ignored).
- New, left at their defaults: `lazy_mode` (`auto`), `load_mtp`, `n_outputs_max`, `moe_cache_size`,
  `moe_cache_cpu_share`, `ctx_other`.

### Behaviour a config author may notice

- **Repetition penalties** (`frequency_penalty`, `presence_penalty`) now take effect on local models, over the
  last 64 tokens (llama-server's default). On b9204 they did nothing: ArbiterAI passed a window of `-1`, which
  libllama clamps to 0 (penalties off).
- **`graph_splits`** in `GET /api/models/loaded` is read from b12977's new log line and is no longer always 0.
- **Load failures:** a truncated GGUF reports `file_corrupt` (was `backend_error`), and a context beyond the
  model's training context that fails to allocate reports `context_too_large` (was `insufficient_vram`).
- **New architectures:** GGUFs that b9204 rejected with `unsupported_arch` load now; LFM3 (`lfm3`) is one.

### How to update a config

Nothing is required for the upgrade. For this version's fields:
- A config that uses a new field sets `compatibility.min_client_version: "0.1.17"`, and may set
  `schema_version: "1.2.0"`.
- Remove any `runtime_options` key not listed above: the schema now refuses the whole model entry for it.
- For a large MoE on a GPU too small for it, set `n_cpu_moe` (or `cpu_moe`) rather than raising `min_vram_mb`:
  the fit check counts the weights they keep off the GPU.
