# Config changes

One entry per ArbiterAI version, newest first. Each entry lists the model/server config fields that were
added, renamed or removed (with their defaults), the llama.cpp build the version ships, and how to update an
existing config. Agents update the default configs in `arbiterAI_config` from this file.

A config that uses a field added here sets `compatibility.min_client_version` to the version that first reads
it: older servers ignore fields they don't know.

---

## 0.1.17: llama.cpp b9204 → b12977, runtime options from one registry, sampling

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
| `runtime_options.sampling` | absent | The model's defaults of a request's sampling fields, by the request's names (below). A request's field wins, then this, then the GGUF's `general.sampling.*`, then llama.cpp's default. Live: a load call on a loaded model changes it. Also in the server config's `startup_models[].runtime_options` and the Config tab. |
| `runtime_options.sampling.temperature` | 0.8 | 0 is greedy. |
| `runtime_options.sampling.top_k` / `top_p` / `min_p` | 40 / 0.95 / 0.05 | |
| `runtime_options.sampling.typical_p` / `top_n_sigma` / `min_keep` | 1 / -1 / 0 | Off at the defaults. |
| `runtime_options.sampling.repeat_penalty` / `repeat_last_n` | 1 / 64 | `repeat_last_n` -1: the training context. |
| `runtime_options.sampling.presence_penalty` / `frequency_penalty` | 0 / 0 | Range -2 to 2. |
| `runtime_options.sampling.dry_multiplier` / `dry_base` / `dry_allowed_length` / `dry_penalty_last_n` | 0 / 1.75 / 2 / 64 | DRY; off at multiplier 0. |
| `runtime_options.sampling.dry_sequence_breakers` | `["\n", ":", "\"", "*"]` | |
| `runtime_options.sampling.xtc_probability` / `xtc_threshold` | 0 / 0.1 | XTC; off at probability 0. |
| `runtime_options.sampling.mirostat` / `mirostat_tau` / `mirostat_eta` | 0 / 5 / 0.1 | `mirostat` 0, 1 or 2. |
| `runtime_options.sampling.dynatemp_range` / `dynatemp_exponent` | 0 / 1 | |
| `runtime_options.sampling.samplers` | `["penalties", "dry", "top_n_sigma", "top_k", "typ_p", "top_p", "min_p", "xtc", "temperature"]` | The chain's order; only these names. |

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
- **An unset `temperature` now samples on local models.** A request without one used to decode greedily; it now
  takes `runtime_options.sampling.temperature`, else the GGUF's `general.sampling.temp`, else 0.8 (llama-server's
  behaviour). A request without a `seed` then gets a random one, so its output varies from call to call. Send
  `temperature: 0`, or set `runtime_options.sampling.temperature: 0` on the model, to keep greedy output.
- **Unset sampling fields take llama.cpp's defaults** on local models: top_k 40, top_p 0.95 (was off), min_p
  0.05 and the full sampler chain above. Greedy output (`temperature: 0`) is unchanged by them.
- **GGUF sampling metadata applies.** A GGUF that carries `general.sampling.*` (temp, top_k, top_p, min_p, XTC,
  repeat penalty and window, mirostat, the sampler sequence) now gets those values for the fields that neither the
  request nor the config sets.
- **New request fields** (`POST /v1/chat/completions`, local models): llama-server's `top_k`, `min_p`, `typical_p`,
  `top_n_sigma`, `min_keep`, `repeat_penalty`, `repeat_last_n`, `ignore_eos`, `logit_bias` (now applied), DRY, XTC,
  mirostat, dynatemp and `samplers` (see `server.md`). A `logit_bias` key that is not a token id, or a field outside
  its range or valid values (a `samplers` name outside the list, `mirostat` 3), is refused with 400. The
  `repeat_last_n` and `dry_penalty_last_n` windows take at most the model's training context. An order without `temperature` samples at temperature 1: llama.cpp's
  chain always ends in a seeded random pick.
- **`finish_reason: "length"`** when a local model's output stops at `max_tokens` (streaming and not); it was always
  `"stop"`.

### How to update a config

Nothing is required for the upgrade. For this version's fields:
- A config that uses a new field sets `compatibility.min_client_version: "0.1.17"`, and may set
  `schema_version: "1.2.0"`.
- Remove any `runtime_options` key not listed above: the schema now refuses the whole model entry for it.
- For a large MoE on a GPU too small for it, set `n_cpu_moe` (or `cpu_moe`) rather than raising `min_vram_mb`:
  the fit check counts the weights they keep off the GPU.
- For a model whose card recommends sampling settings (Qwen3's temperature 0.6, top_k 20, …), put them in
  `runtime_options.sampling`; a model that must stay greedy by default sets `runtime_options.sampling.temperature: 0`.
