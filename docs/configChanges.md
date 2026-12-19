# Config changes

One entry per ArbiterAI version, newest first. Each entry lists the model/server config fields that were
added, renamed or removed (with their defaults), the llama.cpp build the version ships, and how to update an
existing config. Agents update the default configs in `arbiterAI_config` from this file.

A config that uses a field added here sets `compatibility.min_client_version` to the version that first reads
it. Range enforcement starts in the upcoming 0.1.18 release; servers through 0.1.17 ignore these bounds and
may ignore unknown fields or apply incomplete behavior. Config entries served to those servers must remain
safe for them; adding a bound cannot protect an already shipped reader.

---

## 0.1.18 (upcoming): enforce model catalog client-version ranges

JSON catalog entries now use `compatibility.min_client_version` and `compatibility.max_client_version`
to decide whether they may enter ModelManager. Both bounds are inclusive. Each is an optional string of
three numeric components (`^\d+\.\d+\.\d+$`); an absent side is unbounded, and an absent compatibility
object permits the entry. Components compare numerically, so `0.1.10` is later than `0.1.9`.
The schema property definitions now match these snake_case names; `MODEL_CONFIG_SCHEMA_VERSION` remains
1.2.0. Strings such as `v0.1.17` or `0.1` are invalid.

Each JSON entry is validated and parsed before checking its range, before merging or registering it:

- A file entry outside the range is skipped with one warning; later entries still load. A skipped override
  cannot change an earlier model, including its provider or optional fields.
- JSON add/update refuses the entry before changing the catalog or writing an injected file.
  `POST` and `PUT /api/models/config` return HTTP 400 with the reason. A failed multi-model POST rolls
  back earlier additions and their files; PUT retains its existing partial-batch behavior.
- Restoring an injected entry after a downgrade applies the same check. An incompatible entry is not
  registered, its file stays unchanged, and a later compatible upgrade can restore it.
- An accepted override with a `compatibility` object replaces both stored bounds, clearing any omitted
  side. Without that object it preserves the stored bounds. Serialization, persisted files and
  `GET /api/models/config/:name` retain the applicable range.

For example, a development build whose declared project version is still 0.1.17 logs:

```text
Config compatibility: client version 0.1.17
Skipping model 'future': required client version range [0.1.18, unbounded], client version 0.1.17 (file /configs/models/future.json)
```

JSON rejection uses the same `model 'future': required client version range ...` reason. Injected
restore logs `Failed to restore injected config` with that reason. A maximum-only range is printed as
`[unbounded, 0.1.16]`. Malformed bounds fail schema validation instead.

**Development policy:** release and development builds both compare the numeric `ARBITERAI_VERSION_STRING`
generated from CMake's `PROJECT_VERSION` (currently 0.1.17). Development builds do not claim the next
patch's capabilities: entries requiring 0.1.18 remain excluded until the declared project version advances.
Commit counts, build identity, llama.cpp build numbers and `getVersion().toString()` suffixes do not
participate. This fix does not change the reported product version or release workflow.

Publish new gated config only after the code that reads its fields and enforces the range is on main.
Choose the minimum for the declared version that supports those fields, accounting for the development
policy above. Continue supplying safe entries to servers through 0.1.17; their missing enforcement cannot
be repaired by publishing a new compatibility block.

### Stable-diffusion config behavior

The existing `sd_options.sampler` and `sd_options.vae_path` fields now affect image generation; earlier
providers ignored both. No fields or defaults are added.

- `sampler` accepts stable-diffusion.cpp's case-sensitive names, such as `euler` and `euler_a`.
  Unknown names fail with `InvalidRequest` and a log naming the rejected value. Absent, empty and `auto`
  retain upstream automatic selection.
- `vae_path` selects an external VAE. Absolute paths are used as supplied; relative paths resolve against
  the directory of the resolved model weights file, including downloaded weights. Absent or empty keeps
  the bundled VAE. A missing file fails with `ModelLoadError` and a log naming the resolved path.
  Configs sharing weights can select different VAEs, and an injected VAE update takes effect on the
  next request.

### LoRA default scale validation

`lora_adapters[].scale` must be within the inclusive float range
[-3.4028234663852886e38, 3.4028234663852886e38]. Negative and fractional scales remain valid; the default
is still 1 and 0 leaves the adapter out. Startup skips an invalid model with a schema error while loading
valid siblings; config injection refuses an invalid update and keeps the existing model unchanged.
Replace out-of-range defaults with finite values in this range before updating.

## 0.1.17: llama.cpp b9204 → b12977, runtime options from one registry, sampling, chat templates, vision, LoRA adapters, speculative decoding

**llama.cpp build:** b12977 (v1.1.1, 2026-12-04, ggml 1.2.0). VibeVoice is built against the same ggml.

**Schema:** `schema_version` 1.2.0. The schema is now enforced: a model entry that does not match it is skipped
at load with a logged reason (the rest of its file still loads), and an injected config that does not match is
refused. `runtime_options` takes only the options below (`additionalProperties: false`); the list comes from the
option registry (`GET /api/runtime-options`). `schema_version` may be absent, `sha256` may be empty (not
verified) and a download `url` may be empty (the file is provided locally), as the loader already allowed.

### Config fields added

Every field is read first by 0.1.17; a config that uses one sets `compatibility.min_client_version: "0.1.17"`.
That annotation is enforced only by readers shipping the 0.1.18 fix above; 0.1.17 and earlier do not skip
entries based on it.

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
| `runtime_options.n_parallel` | 1 | Slots: requests the model serves at once (`-np`). Load-time. The context stays one request's; the KV cache is context × `n_parallel`. |
| `runtime_options.kv_unified` | llama.cpp's default (off) | With `n_parallel` > 1, one KV buffer the slots share (`-kvu`). Load-time. |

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
- New, left at their defaults: `lazy_mode` (`auto`), `n_outputs_max`, `moe_cache_size`,
  `moe_cache_cpu_share`. `load_mtp` and `ctx_other` are set by speculative type `mtp` (below).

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
- **Parallel slots.** With `n_parallel` > 1 a model serves that many requests at once (the server's and the
  library's); with the default 1 they queue as before. The fit check counts every slot's KV: each slot past the
  first adds its KV at `context_scaling.base_context` (`base_context / 1024 × vram_per_1k_context_mb`) to
  `min_vram_mb`, and the largest context offered is per slot, so a config that sets `n_parallel` may need a
  smaller `default_context`. `GET /api/models/loaded` and `/api/stats` list each loaded model's `slots`.

### Chat templates, tool calls and structured output

Local prompts are rendered by the model's own jinja chat template and replies are parsed by it (llama.cpp's
`common_chat`, llama-server's `--jinja` path), instead of `llama_chat_apply_template`'s role-and-content rendering.

| field | default | what it does |
|-------|---------|--------------|
| `runtime_options.chat_template` (added) | unset: the GGUF's `tokenizer.chat_template`, else ChatML | A jinja chat template that replaces the GGUF's (`--chat-template`). Load-time. One that does not compile refuses the load (`unsupported_option`, "chat_template: …"). |
| `api_format` (changed) | `""` | Now an override, for a model whose template is missing or wrong. `""` (default): the template renders the prompt and parses `reasoning_content`, `tool_calls` and structured output. `"harmony"`: unchanged, ArbiterAI's harmony prompt and parser (gpt-oss), with its `max_tokens` headroom. `"think_tags"` (new value): the template's prompt, the reply split on `<think>` tags, no tools or structured output. |
| `runtime_options.reasoning_budget` (changed) | unset | Now llama.cpp's reasoning-budget sampler, with the start and end tags from the template (it was ArbiterAI's injection for vocabularies with single-token `<think>`/`</think>`). `0` also renders the template with thinking off (`enable_thinking` false). A template whose generation prompt already opens the block is closed rather than nested (#917). |

Behaviour a config author may notice:
- **gpt-oss without `api_format`** goes through its template: the same `reasoning_content` and `tool_calls` as
  `api_format: harmony` (checked on gpt-oss-20b), but `max_tokens` then counts the analysis channel too, with no
  ×8 headroom. Before dropping `api_format: harmony` from a config (the config repo's `main` does), give the
  entry a `max_output_tokens` large enough for reasoning and answer.
- **Qwen3 and other `<think>` models** return their thinking in `reasoning_content`, no longer inline in
  `content`.
- **New request fields** (local models): `response_format`, `json_schema` and `grammar`; `tools` and
  `tool_choice` now reach every local model, not only `api_format: harmony` ones.

### Vision models (images through libmtmd)

| field | default | what it does |
|-------|---------|--------------|
| `input_modalities` (model, added) | absent: `["text"]` | The content a model accepts: `["text", "image"]` for a vision model. A request with an image to a model without `"image"` is refused with 400; `GET /v1/models` lists it. Values: `text`, `image`. |
| `variants[].mmproj` (added) | absent | `{url, sha256, filename, file_size_mb}`: the variant's projector GGUF. It downloads with the variant (and counts in its progress and storage quota) and loads beside the model; a variant that names one is no longer skipped as a projector by its filename. `url` may be empty and `sha256` empty, as for `download`. |
| `runtime_options.mmproj_use_gpu` (added) | `true` | The projector on the GPU; `false` runs the image encoder on the CPU (`--no-mmproj-offload`). Load-time. |
| `runtime_options.image_min_tokens` / `image_max_tokens` (added) | the mmproj's | Tokens per image for dynamic-resolution models (`--image-min-tokens`/`--image-max-tokens`), integers ≥ 1. Load-time. |
| `variants[].min_vram_mb` (changed) | | Counts the model alone for a variant with an `mmproj`: the fit check adds the projector's `file_size_mb` when it is on the GPU (or on a unified-memory GPU). A config that included the projector in `min_vram_mb` may lower it by `file_size_mb`. |

Behaviour a config author may notice:
- **A vision model needs both** `"image"` in `input_modalities` and an `mmproj` on each variant: the first lets
  images through the server's check, the second loads the projector. A projector that fails to load fails the
  model's load (`backend_error`, "Failed to load the projector (mmproj) …").
- **The load log** shows the projector: `Model 'm' projector loaded: <path> (on the GPU, image tokens 1024..the mmproj's, M-RoPE yes)`.
- **`cache_prompt`** never reuses KV cells of another image (the KV record holds each image's SHA-256); on
  M-RoPE models (Qwen-VL) reuse stops at the first image.

### LoRA adapters

| field | default | what it does |
|-------|---------|--------------|
| `lora_adapters` (model, added) | absent: none | `[{name, download: {url, sha256, filename}, file_size_mb, scale}]`: LoRA adapter GGUFs of the base model (llama provider). Every variant downloads them after its own files (they count in its progress and storage quota) and loads them with the model (`llama_adapter_lora_init`). `name` defaults to the filename; `scale` (default 1, `--lora-scaled`) is the scale a request applies the adapter at unless its `lora` field gives one, and 0 leaves the adapter out. `url` and `sha256` may be empty, as for `download`. |

Behaviour a config author may notice:
- **An adapter belongs to the model, not to a variant**: one list serves every quantization, so it must be trained
  for the base model's architecture and shapes. An adapter that is missing or does not load fails the model's load
  (`file_not_found` or `file_corrupt`, "Failed to load the LoRA adapter '…'").
- **Storage**: deleting one variant keeps the adapter files another stored variant still lists. A config update
  (`PUT /api/models/config`) without `lora_adapters` keeps the model's adapters; `"lora_adapters": []` removes them.
- **The load log** lists them: `Model 'm' LoRA adapters loaded: 'shakespeare' (<path>, scale 1)`.
- **Scales change without a reload**: `POST /api/models/{m}/lora` sets a loaded model's scales until it unloads,
  and a request's `lora` field (`[{id, scale}]`, llama-server's) applies to that request alone; both give 0 to
  adapters they leave out. The config's `scale` is the default again after a reload.
- **The fit check does not count the adapters' VRAM** (`file_size_mb` is used for storage and progress only);
  leave room for them in `min_vram_mb` when they are large.

### Speculative decoding

| field | default | what it does |
|-------|---------|--------------|
| `runtime_options.speculative` (added) | absent: off | Speculative decoding (llama-server's `--spec-*`), load-time. The reply is the model's own (the same text at `temperature: 0`), sooner when the guesses hold. |
| `runtime_options.speculative.types` | `["none"]` | Array of `none`, `draft`, `mtp`, `ngram_simple`, `ngram_map_k`, `ngram_map_k4v`, `ngram_mod`, `ngram_cache` (`--spec-type`; `draft` is upstream's `draft-simple`). `draft` and `mtp` together are refused. |
| `runtime_options.speculative.draft_model` | absent | `draft`: the name of another llama model config, which drafts (`-md`). It must share the model's vocabulary. |
| `runtime_options.speculative.draft_variant` | its default variant | `draft`: the variant of `draft_model`. |
| `runtime_options.speculative.draft_n_gpu_layers` | the model's `n_gpu_layers` | `draft`: integer ≥ 0 (`-ngld`). |
| `runtime_options.speculative.n_max` | 3 | Integer ≥ 0, the most tokens drafted per step (`--spec-draft-n-max`); `draft` and `mtp`. |
| `runtime_options.speculative.n_min` | 0 | Integer ≥ 0, a shorter draft is not checked (`--spec-draft-n-min`); `draft` and `mtp`. |
| `runtime_options.speculative.p_min` | 0 | Number 0–1, drafting stops at a less likely token (`--spec-draft-p-min`); `draft` and `mtp`. |

Behaviour a config author may notice:
- **`draft`.** The draft model downloads, is stored and loads with the model, and the fit check adds its
  variant's `min_vram_mb` and its `context_scaling.vram_per_1k_context_mb` to the model's (so the largest context
  offered is smaller). A draft of another vocabulary fails the load with the new reason `draft_vocab_mismatch`; a
  `draft_model` that is not a llama config with `unsupported_option`. Pick a draft much cheaper than the model: on
  a Radeon 8060S Qwen3-0.6B speeds Qwen3-8B up 1.32× but slows Qwen3-1.7B down (0.80×).
- **`mtp`** needs a GGUF with MTP layers (e.g. Qwen3.5's `nextn_predict_layers`); one without them fails the
  load with `unsupported_option`. Qwen3.5-0.8B: 1.31×.
- **n-gram types** need no other model; on a code edit `ngram_cache` gave 1.76×, `ngram_mod` 1.46×,
  `ngram_map_k`/`ngram_map_k4v` 1.1×, `ngram_simple` 0.88×.
- Other types than `mtp` are switched off, with a warning, on recurrent and hybrid models (Qwen3.5, Mamba, …).
- **New request fields** (local models): `speculative.n_max` (at most the config's) and `speculative.n_min`;
  `speculative.p_min` per request is refused with 400. Responses add `usage.draft_tokens` /
  `draft_accepted_tokens` and `timings.draft_n` / `draft_n_accepted`; `/api/stats/history` adds
  `draft_tokens` / `draft_accepted_tokens`.

### Default configs (`arbiterAI_config`)

The submodule moves to the config repo's `main` with this version: it adds Qwen3-VL-32B-Thinking and
Qwen-Image-Bench (vision: `input_modalities`, `mmproj`, `default_context`, `mmproj_use_gpu`, Qwen3-VL's
`image_min_tokens: 1024`) and drops `api_format: harmony` from gpt-oss-20b (whose `max_output_tokens` is 32768).
All three set `compatibility.min_client_version: "0.1.17"`. Checked on b12977: Qwen3-VL-32B-Thinking Q4_K_M loads
its projector and answers about an image; gpt-oss-20b Q4_K_M gives `reasoning_content` and a `tool_calls` call
through its template.

### How to update a config

Nothing is required for the upgrade. For this version's fields:

- The bounds below describe capability requirements; they do not protect servers through 0.1.17.
  Keep entries consumed by those servers safe for their actual behavior.
- A config that uses a new field sets `compatibility.min_client_version: "0.1.17"`, and may set
  `schema_version: "1.2.0"`.
- Remove any `runtime_options` key not listed above: the schema now refuses the whole model entry for it.
- For a large MoE on a GPU too small for it, set `n_cpu_moe` (or `cpu_moe`) rather than raising `min_vram_mb`:
  the fit check counts the weights they keep off the GPU.
- `api_format: harmony` can be dropped from gpt-oss entries (the template gives the same reasoning and tool
  calls) for readers that support the template path; such an entry sets
  `compatibility.min_client_version: "0.1.17"`. Older servers still need the override and do not enforce that
  bound, so retain a safe config for them. Use `api_format: think_tags` or `runtime_options.chat_template`
  only for a model whose template is wrong.
- A vision model sets `input_modalities: ["text", "image"]`, an `mmproj` on each variant (with its
  `file_size_mb`, which the fit check adds to `min_vram_mb`), and `compatibility.min_client_version: "0.1.17"`:
  an older server would load it text-only and answer image requests from the text alone. Set `image_min_tokens`
  for models that need more tokens per image than the mmproj's default (Qwen-VL: 1024 for grounding and OCR).
- A model with LoRA adapters lists them in `lora_adapters` with their `file_size_mb` and default `scale`, and sets
  `compatibility.min_client_version: "0.1.17"`: an older server would load the base model without them.
- To speculate, set `runtime_options.speculative.types` (`["ngram_cache"]` needs nothing else; `["draft"]` also
  `draft_model`, a config of the same family that is much smaller; `["mtp"]` a GGUF with MTP layers) and
  `compatibility.min_client_version: "0.1.17"`.
- For a model whose card recommends sampling settings (Qwen3's temperature 0.6, top_k 20, …), put them in
  `runtime_options.sampling`; a model that must stay greedy by default sets `runtime_options.sampling.temperature: 0`.
