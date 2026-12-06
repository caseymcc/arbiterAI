# Config changes

One entry per ArbiterAI version, newest first. Each entry lists the model/server config fields that were
added, renamed or removed (with their defaults), the llama.cpp build the version ships, and how to update an
existing config. Agents update the default configs in `arbiterAI_config` from this file.

A config that uses a field added here sets `compatibility.min_client_version` to the version that first reads
it: older servers ignore fields they don't know.

---

## 0.1.17: llama.cpp b9204 → b12977

**llama.cpp build:** b12977 (v1.1.1, 2026-12-04, ggml 1.2.0). VibeVoice is built against the same ggml.

### Config fields

No ArbiterAI config field is added, renamed or removed. Existing configs work unchanged.

| field | before | now |
|-------|--------|-----|
| `runtime_options.no_mmap` | `true`: mmap off; unset or `false`: mmap on | `true`: load mode `none`; `false`: `mmap`; unset: upstream's `auto` (mmap unless a device can't map host memory). On a unified-memory GPU an unset `no_mmap` still turns mmap off, as before. |

### Upstream parameters

These are llama.cpp's own parameters. ArbiterAI's configs never exposed them, but configs or notes copied from
llama.cpp tools may name them:

- `use_mmap`, `use_mlock` and `use_direct_io` are gone. They are now one `load_mode`: `auto` (default), `none`,
  `mmap`, `mlock`, `mmap+mlock`, `dio` (the names llama-server's `--load-mode` takes). ArbiterAI sets it from
  `no_mmap` (above); the load log prints it
  (`load_mode=none`).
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

Nothing is required.
