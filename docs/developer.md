# Developer Guide

Technical reference for the ArbiterAI library.

For the optional in-process Loom provider, package preparation, all six
modalities, controls and lifecycle, see [Native Loom](loom.md).
[Build/CI checks](loom-build-ci.md) cover deterministic tests, strict
prepared-model qualification and installed C++17 consumers.

## Table of Contents

1. [Architecture](#1-architecture)
2. [Public API](#2-public-api)
3. [Data Structures](#3-data-structures)
4. [Provider System](#4-provider-system)
5. [Utility Components](#5-utility-components)
6. [Usage Patterns](#6-usage-patterns)
7. [Configuration](#7-configuration)

---

## 1. Architecture

ArbiterAI follows a layered architecture:

```
┌──────────────────────────────────────────────────┐
│              Application Code                    │
└───────────────┬──────────────────────────────────┘
                │ creates
┌───────────────▼──────────────────────────────────┐
│  ArbiterAI (singleton / factory)                 │
│  - initialize(), createChatClient()              │
│  - Stateless convenience: completion(), etc.     │
└───────┬────────────────────┬─────────────────────┘
        │ creates             │ owns
┌───────▼────────┐  ┌────────▼─────────────────────┐
│  ChatClient    │  │  ModelManager (singleton)     │
│  (per session) │  │  - Config loading & schema    │
│  - History     │  │  - Model lookup               │
│  - Tools       │  │  - ConfigDownloader           │
│  - Stats       │  └──────────────────────────────┘
│  - Cache       │
└───────┬────────┘
        │ delegates to
┌───────▼────────────────────────────────────────┐
│  BaseProvider (strategy pattern)               │
│  ├─ OpenAI     ├─ DeepSeek    ├─ Mock          │
│  ├─ Anthropic  ├─ OpenRouter  └─ Llama (local) │
└────────────────────────────────────────────────┘
```

### Core Components

- **[`ArbiterAI`](../src/arbiterAI/arbiterAI.h)** — Singleton that acts as a factory and lifecycle manager. Initializes providers, creates `ChatClient` instances, and provides stateless convenience methods.
- **[`ChatClient`](../src/arbiterAI/chatClient.h)** — Stateful, per-session interface managing conversation history, tool definitions, caching, and usage statistics. Created via `ArbiterAI::createChatClient()`.
- **[`BaseProvider`](../src/arbiterAI/providers/baseProvider.h)** — Abstract interface for LLM backends. Concrete implementations handle provider-specific API formatting, authentication, and response parsing.
- **[`ModelManager`](../src/arbiterAI/modelManager.h)** — Singleton that loads and manages model configurations from JSON files with schema validation.
- **Utility Components** — Cross-cutting functionality including caching ([`CacheManager`](../src/arbiterAI/cacheManager.h)), cost tracking ([`CostManager`](../src/arbiterAI/costManager.h)), model downloading ([`ModelDownloader`](../src/arbiterAI/modelDownloader.h)), and file verification ([`FileVerifier`](../src/arbiterAI/fileVerifier.h)).

### Local Model Components

Components supporting local (llama.cpp) models — see [Local Model Management Task](tasks/local_model_management.md) for background:

- **[`HardwareDetector`](../src/arbiterAI/hardwareDetector.h)** — GPU/RAM/CPU detection (NVML + Vulkan)
- **[`ModelRuntime`](../src/arbiterAI/modelRuntime.h)** — Multi-model loading, swap queueing, LRU eviction, load-failure classification
- **[`SlotEngine`](../src/arbiterAI/slotEngine.h)** — One per loaded llama.cpp model: owns its `llama_context` and serves its `n_parallel` slots on a thread of its own (see *Slot engine* below)
- **[`InferenceScheduler`](../src/arbiterAI/inferenceScheduler.h)** — Inference pipeline used by the server for local models. HTTP threads submit jobs; a tokenizer thread loads the model and pre-tokenizes the prompt; per-accelerator worker threads hand each job to its model's `SlotEngine` and finish it when the engine reports back. Streaming tokens flow back to the HTTP thread through a `TokenChannel`, and jobs are cancelled on client disconnect. Active jobs are exposed at `/api/scheduler/jobs`.
- **[`TelemetryCollector`](../src/arbiterAI/telemetryCollector.h)** — Inference stats and system snapshots
- **Standalone Server** — Separate `arbiterAI-server` application providing an OpenAI-compatible API, model management endpoints, and a live stats dashboard (see [Server Guide](server.md))

---

## 2. Public API

### `ArbiterAI` (defined in [`arbiterAI.h`](../src/arbiterAI/arbiterAI.h))

| Method | Description |
|--------|-------------|
| `static ArbiterAI &instance()` | Get the singleton instance |
| `ErrorCode initialize(const std::vector<path> &configPaths)` | Initialize the library with config directories |
| `ErrorCode initialize(const std::vector<path> &configPaths, const RemoteConfigOptions &remoteConfig)` | Initialize with an explicitly selected remote config source |
| `std::shared_ptr<ChatClient> createChatClient(const ChatConfig &config)` | Create a stateful chat session |
| `std::shared_ptr<ChatClient> createChatClient(const std::string &model)` | Create a chat session with default config |
| `bool doesModelNeedApiKey(const std::string &model)` | Check if model requires API key |
| `bool supportModelDownload(const std::string &provider)` | Check if provider supports downloads |
| `ErrorCode getModelInfo(const std::string &modelName, ModelInfo &info)` | Get model information |
| `ErrorCode getAvailableModels(std::vector<std::string> &models)` | List available models |
| `ErrorCode completion(const CompletionRequest &request, CompletionResponse &response)` | Stateless completion (convenience) |
| `ErrorCode lookupCache(const CompletionRequest &request, CacheLookupResult &result, const std::string &variant="")` | Observe prompt reuse for an already loaded local text/tool conversation without loading or inference |
| `ErrorCode streamingCompletion(const CompletionRequest &request, callback)` | Stateless streaming completion |
| `std::vector<CompletionResponse> batchCompletion(const std::vector<CompletionRequest> &requests)` | Batch completion |
| `ErrorCode getEmbeddings(const EmbeddingRequest &request, EmbeddingResponse &response)` | Generate embeddings |
| `ErrorCode getDownloadStatus(const std::string &modelName, std::string &error)` | Get model download status |
| `ErrorCode shutdown()` | Clean up resources |

### `ChatClient` (defined in [`chatClient.h`](../src/arbiterAI/chatClient.h))

**Completion:**

| Method | Description |
|--------|-------------|
| `ErrorCode completion(const CompletionRequest &request, CompletionResponse &response)` | Blocking completion with session context |
| `ErrorCode streamingCompletion(const CompletionRequest &request, StreamCallback callback)` | Streaming completion |

**Conversation Management:**

| Method | Description |
|--------|-------------|
| `ErrorCode addMessage(const Message &message)` | Add a message to history |
| `std::vector<Message> getHistory() const` | Get conversation history |
| `ErrorCode clearHistory()` | Clear history (re-adds system prompt) |
| `size_t getHistorySize() const` | Get message count |

**Tool/Function Calling:**

| Method | Description |
|--------|-------------|
| `ErrorCode setTools(const std::vector<ToolDefinition> &tools)` | Set available tools |
| `std::vector<ToolDefinition> getTools() const` | Get configured tools |
| `ErrorCode clearTools()` | Clear all tools |
| `ErrorCode addToolResult(const std::string &toolCallId, const std::string &result)` | Add tool result to conversation |

**Configuration:**

| Method | Description |
|--------|-------------|
| `ErrorCode setTemperature(double temperature)` | Set temperature (0.0-2.0) |
| `double getTemperature() const` | Get current temperature |
| `ErrorCode setMaxTokens(int maxTokens)` | Set max tokens |
| `int getMaxTokens() const` | Get max tokens |
| `std::string getModel() const` | Get model name |
| `std::string getProvider() const` | Get provider name |

**Status & Statistics:**

| Method | Description |
|--------|-------------|
| `ErrorCode getDownloadStatus(DownloadProgress &progress)` | Get download progress (local models) |
| `ErrorCode getUsageStats(UsageStats &stats) const` | Get accumulated usage statistics |
| `int getCachedResponseCount() const` | Get cache hit count |
| `ErrorCode resetStats()` | Reset session statistics |
| `std::string getSessionId() const` | Get unique session ID |

### Session Lifecycle

1. Initialize `ArbiterAI` with configuration paths
2. Create a `ChatClient` via `createChatClient()`
3. Optionally set tools, temperature, etc.
4. Call `completion()` or `streamingCompletion()` — generating requests automatically add messages to history;
   explicit local zero-token warming leaves history unchanged
5. Query stats, history, or download status as needed
6. A new chat restart requires creating a new `ChatClient` instance

---

## 3. Data Structures

All data structures are defined in [`arbiterAI.h`](../src/arbiterAI/arbiterAI.h) unless noted.

### `ErrorCode`

```cpp
enum class ErrorCode {
    Success, ApiKeyNotFound, UnknownModel, UnsupportedProvider,
    NetworkError, InvalidResponse, InvalidRequest, NotImplemented,
    GenerationError, ModelNotFound, ModelNotLoaded, ModelLoadError,
    ModelDownloading, ModelDownloadFailed
};
```

### `Message`

```cpp
struct ContentPart {
    std::string type;               // "text" or "image"
    std::string text;               // type "text"
    std::vector<uint8_t> imageData; // type "image": the encoded file (PNG/JPEG bytes)
    std::string mimeType;           // type "image": e.g. "image/png"
};

struct Message {
    std::string role;       // "system", "user", "assistant", "tool"
    std::string content;    // the text (of every text part)
    std::optional<std::string> toolCallId;
    std::optional<std::vector<ToolCall>> toolCalls;
    std::optional<std::string> name;
    std::vector<ContentPart> parts; // empty for text; with an image, every part in order
    bool cacheCheckpoint=false; // local text-prefix hint after this message

    bool hasImageParts() const;
};
```

A text message is `{role, content}` as before. A message with images carries all its parts in order in `parts`
(text and images), and `content` still holds its text, which is what text-only providers read. To send an image
through `ChatClient` (or `ArbiterAI::completion`), put the PNG or JPEG bytes in an `"image"` part:

```cpp
Message message;
message.role="user";
message.content="What is in this image?";
message.parts.push_back({"image", "", pngBytes, "image/png"});
message.parts.push_back({"text", "What is in this image?", {}, ""});
```

`cacheCheckpoint` is an optional optimization hint for the local llama provider,
serialized as the message-level JSON boolean `cache_checkpoint`. Omitted and false
mean no explicit hint; serializers omit false. True means “consider a portable
checkpoint after this message.” It is metadata and must not change rendered text,
tokens, message order, sampling, or full prompt usage. The initial system-message
block is considered automatically. Consumers can mark stable guidelines in their
first user message with this same field; ArbiterAI does not automatically mark
user messages.

A final-message mark is valid but asks for no additional snapshot or prefill split,
even if the template appends an assistant generation header. When that message
becomes internal in a longer conversation, its preserved mark is considered normally.
Coincident automatic and explicit endpoints coalesce during boundary planning.
The mark supplies no guarantee of arbitrary hybrid rollback to prompt end.
Only verified text boundaries in supported renderings can be used; an unsupported
mapping must be skipped explicitly, without changing the prompt.

At most `kMaxMessageCheckpoints` (16) explicit true marks are allowed across the
whole request, including ChatClient history and final messages. False fields and
the automatic system endpoint do not count. `checkMessageCheckpoints(messages,
error)` exposes the detailed diagnostic; completion entry points return
`ErrorCode::InvalidRequest` for excess marks before dispatch or cache lookup.
Message/request JSON round trips and ChatClient history preserve true marks.
Non-boolean JSON values are rejected rather than coerced. The OpenAI-compatible
client forwards true hints for use with an ArbiterAI server; other cloud provider
formats do not consume this local extension.

Enable the [shared host session cache](#shared-host-session-cache) to capture and
reuse these endpoints through both direct library and scheduled server requests:

```cpp
Message guidelines;
guidelines.role="user";
guidelines.content="Stable project guidelines";
guidelines.cacheCheckpoint=true;
// Put guidelines before the changing task in CompletionRequest::messages.
```

Mapping uses the actual sanitized full template rendering, including effective
tools, rendering options and the assistant header, then the complete prompt's
token pieces. Exact audited Simple ChatML and pinned Qwen2.5/Qwen3/Qwen3.5 template
sources are supported; a custom source that merely resembles them is not.
Effective `tool_use` template selection is audited too. Internal endpoints in a
grouped tool-result turn, ambiguous delimiters, content parts, unsupported
templates (including Harmony's custom renderer), failed token-piece round trips
and byte boundaries inside a token are skipped. Debug logs identify the message
index and reason; ordinary rendering errors remain errors. `think_tags` overrides
preserve the prepared endpoints. See [mapping details](portable-prefix-mapping.md).
A valid hint never guarantees admission or a hit.

The shared allowance defaults to zero/off. `cache_prompt:false` fully prefills
and bypasses resident/portable reuse and portable publication; ordinary completed
session handling remains. Marks do not partition lookup: unmarked requests can
consume compatible entries. Keep sending the full history and inspect actual
cached-token counts to determine reuse.

A model whose config has no `"image"` in `input_modalities` refuses it (`ErrorCode::InvalidRequest`); a local
vision model encodes it with its projector. Cloud providers do not receive image parts.

`contentToParts(json, parts, error)` parses an OpenAI `content` array (`text`, `image_url`, `input_image` parts) into
`ContentPart`s; only base64 `data:` URIs of image types are decoded, up to `kMaxImagePartBytes`
(20 MiB of encoded file bytes after base64 decoding), and a remote URL is an error (never fetched). `contentToString(json)` is the text alone. A `Message`'s JSON round-trips
its image parts as `data:` URIs (so `CacheManager`'s key includes them); `from_json` leaves out parts it cannot
parse, so a caller that must refuse them calls `contentToParts` (the server's `parseChatMessages` does).
`hasImageContent(messages)` tells whether any message has an image.

`checkImageParts(const std::vector<Message> &messages, std::string &error)` is the common header-only
validator. Call it directly for the detailed diagnostic when a local facade returns only
`ErrorCode::InvalidRequest`. It clears `error` on success; image indices start at 1 across all messages.
PNG and JPEG are recognized by magic bytes, regardless of a different declared `image/*` MIME type.
Other formats, including previously decodable GIF/BMP, are intentionally refused. Each image is limited
to 20 MiB of encoded PNG/JPEG file bytes (not decoded RGB pixels), positive dimensions of at most 8192
pixels per side, and the entire request to 32 images and 67,108,864 declared pixels (8192×8192).

These checks cover hand-built `ContentPart`s and the full `ChatClient` history. Local `ChatClient`,
`ArbiterAI::completion` and both `ArbiterAI::streamingCompletion` forms return `InvalidRequest` before
cache lookup, provider work or model loading; streaming callbacks receive no output on rejection.
`Llama::lastErrorDetail()` exposes the common diagnostic when that provider handles the rejection.
The server uses exactly the same detail in HTTP 400 `invalid_request_error` / `invalid_content` responses,
before loading a variant, submitting a job or starting SSE. Cloud-provider behavior is unchanged.
Header metadata validation does not guarantee that a complete bitmap will subsequently decode.
Text-only builds remain usable; without llama support the validator refuses image metadata validation.
In those builds the server retains its modality-only check: text-only models return `unsupported_content`,
and image-capable model metadata passes that check without a header probe.

### `ChatConfig` (defined in [`chatClient.h`](../src/arbiterAI/chatClient.h))

| Field | Type | Description |
|-------|------|-------------|
| `model` | `std::string` | Model identifier (required) |
| `temperature` | `std::optional<double>` | Sampling temperature |
| `maxTokens` | `std::optional<int>` | Positive session output limit; use a request override for warming |
| `systemPrompt` | `std::optional<std::string>` | System message |
| `apiKey` | `std::optional<std::string>` | API key override |
| `enableCache` | `bool` | Enable session-level caching (default: `false`) |
| `cacheTTL` | `std::chrono::seconds` | Cache time-to-live (default: 3600) |
| `promptCacheKey` | `std::optional<std::string>` | Default named prompt-cache affinity; JSON `prompt_cache_key`. A supplied request key overrides it, including `""` to disable affinity |
| `topP` | `std::optional<double>` | Top-p sampling parameter |
| `presencePenalty` | `std::optional<double>` | Presence penalty |
| `frequencyPenalty` | `std::optional<double>` | Frequency penalty |

### `CompletionRequest`

| Field | Type | Description |
|-------|------|-------------|
| `model` | `std::string` | Model identifier |
| `messages` | `std::vector<Message>` | Conversation messages |
| `temperature` | `std::optional<double>` | Sampling temperature (local models: unset samples at the config's, the GGUF's or 0.8; 0 is greedy) |
| `max_tokens` | `std::optional<int>` | Output limit; explicit 0 warms local llama.cpp prompts, negatives are invalid, unset uses the default |
| `priority` | `std::optional<int32_t>` | Caller-assigned request rank, from -2147483648 to 2147483647; lower is earlier. Locally, absent means 0. Forwarded by the OpenAI-compatible provider only when explicitly supplied |
| `enable_thinking` | `std::optional<bool>` | Request-local thinking control for supported local templates; JSON name is `chat_template_kwargs.enable_thinking`; unset preserves the configured reasoning budget |
| `api_key` | `std::optional<std::string>` | API key override |
| `provider` | `std::optional<std::string>` | Provider override |
| `top_p` | `std::optional<double>` | Top-p sampling |
| `seed` | `std::optional<int64_t>` | Sampling seed (local models; unset = random) |
| `presence_penalty` | `std::optional<double>` | Presence penalty |
| `frequency_penalty` | `std::optional<double>` | Frequency penalty |
| `stop` | `std::optional<std::vector<std::string>>` | Stop sequences |
| `tools` | `std::optional<std::vector<ToolDefinition>>` | Available tools |
| `tool_choice` | `std::optional<std::string>` | Tool selection mode |
| `logit_bias` | `std::optional<std::map<std::string, double>>` | Token id (as a string) → bias (local models) |
| `cache_prompt` | `std::optional<bool>` | Reuse the KV cache for the common prompt prefix. Local models do unless it is `false` |
| `prompt_cache_key` | `std::optional<std::string>` | Optional named prompt-cache affinity; absent, empty and nonempty strings round-trip distinctly. See [named affinity](#named-prompt-cache-affinity) |
| `speculative_n_max`, `speculative_n_min` | `std::optional<int>` | llama-server's `speculative.n_max` / `speculative.n_min`: bound this request's drafts on a local model that speculates (`n_max` at most the load-time value). JSON through `speculativeFieldsToJson` / `speculativeFieldsFromJson`; checked against the speculative group with `checkSamplingFields(fields, errors, SpeculativeGroup)` |

llama-server's sampling fields, all `std::optional`, honoured by local (llama) models and ignored by cloud
providers: `top_k`, `min_p`, `typical_p`, `top_n_sigma`, `min_keep`, `repeat_penalty`, `repeat_last_n`,
`ignore_eos`, `dry_multiplier`, `dry_base`, `dry_allowed_length`, `dry_penalty_last_n`, `dry_sequence_breakers`,
`xtc_probability`, `xtc_threshold`, `mirostat`, `mirostat_tau`, `mirostat_eta`, `dynatemp_range`,
`dynatemp_exponent` and `samplers`. Their names, meanings and defaults are llama-server's
([`server.md`](server.md), *Sampling fields*). The JSON form uses the same names (`samplingFieldsToJson` /
`samplingFieldsFromJson` in `arbiterAI.h`, shared with the server's request parser), and `ChatClient` copies
each of them from the request it is given. `checkSamplingFields` (`runtimeOptions.h`) checks them against the
sampling group's ranges and valid values: the server answers 400, and the llama provider returns
`ErrorCode::InvalidRequest` with the message.

Set or clear the thinking override without changing the loaded model:

```cpp
arbiterAI::CompletionRequest request;
request.model="my-local-qwen3";
request.messages={{"user", "What is 17 * 23?"}};
request.enable_thinking=false;   // Disable the reasoning phase for this request.
arbiterAI::CompletionRequest reasoning=request;
reasoning.enable_thinking=true;  // Permit reasoning, even if the runtime budget is zero.
arbiterAI::CompletionRequest defaults=request;
defaults.enable_thinking.reset(); // Use the configured budget.
```

JSON serialization emits `{"chat_template_kwargs":{"enable_thinking":false}}` for explicit false,
the corresponding nested true for true, and no kwargs field when unset. `ChatClient::buildRequest`
preserves the optional value. `parseCompletionEnableThinking` shares strict validation with the HTTP route:
kwargs must be an object and the member must be a JSON boolean, with no coercion, including from `null`.
It returns `ErrorCode::InvalidRequest` with parameter `chat_template_kwargs` for a bad container or
`chat_template_kwargs.enable_thinking` for a bad member; `from_json` reports a JSON type error.
Missing kwargs, `{}`, or an object without the member reset the optional even when deserializing into
a reused request. Other keyword names retain their existing handling; no arbitrary kwargs forwarding
or top-level alias is provided.

Explicit values require provider `llama`, no explicit `api_format`, and a loaded template whose
llama-common capability check verifies an `enable_thinking` switch and whose reasoning-on session
provides a nonempty start tag and nonempty end tags. Qwen3's supported template meets this rule.
Fallback/unknown templates and the known non-reasoning Qwen2.5 fixture reject explicit values:
missing parser tags are not proof that an unfamiliar model cannot reason. Cloud/remote providers and
explicit Harmony/`think_tags` formats return `ErrorCode::InvalidRequest` before dispatch, including
through `ArbiterAI`, `ChatClient`, provider entry points and scheduler submission. Loaded-template
checks also precede response-cache hits. Omitted requests keep existing behavior on those modes.
HTTP maps these errors to 400 `invalid_request_error` with the nested member parameter, before JSON
or SSE response headers; scheduled streaming waits for explicit preparation readiness or a terminal
error, without treating elapsed time as successful preparation. The fallback streaming path performs
the same capability preflight. See [the HTTP contract](server.md#post-v1chatcompletions).

`priority` covers the whole text request, including its own prefill, for ordinary and streaming calls
through `ArbiterAI`, `ChatClient` and the local scheduler. For example:

```cpp
arbiterAI::CompletionRequest interactive;
interactive.model="my-local-model";
interactive.messages={{"user", "Explain this result."}};
// Leave priority absent, or set interactive.priority=0.
arbiterAI::CompletionRequest background=interactive;
background.priority=10;
arbiterAI::CompletionRequest urgent=interactive;
urgent.priority=-5;
```

Priority gaps are ranks, not weights: -5 precedes 0, which precedes 10. JSON must contain an integer
in the signed int32 range; even `0.0`, `null`, booleans and numeric strings are invalid. JSON conversion
preserves explicit 0 and absence separately, including when reading into a previously populated request.
`parseCompletionPriority` returns `ErrorCode::InvalidRequest` for invalid input; `from_json` reports it
as a JSON type error. The HTTP endpoint returns a priority-specific 400 before variant loading,
scheduling or SSE headers.

The OpenAI-compatible provider forwards an explicitly supplied `priority`, including 0, in both modes;
absence stays absent in its outgoing body. Support depends on the backend: it may reject the field.
Forwarding to vLLM does not enable its priority scheduler; configure scheduling on that server as needed.
Remote fairness is the remote server's responsibility. Other providers have no priority guarantee.
See [local scheduling](#local-request-priority-and-fairness) for the cooperative service bounds.

### Read-only prompt cache lookup

`ArbiterAI::lookupCache` accepts the same `CompletionRequest` as generation. Initialize the library first;
keep `request.model` as the bare catalog name. The optional separate `variant` argument restricts inspection
to that resident quantization; an empty argument accepts the current resident variant. It never loads a
requested variant. Supply the complete proposed conversation and the same tools, tool choice, LoRA scales,
cache flag, stop/grammar/structured-output and speculative fields intended for completion.
Supply the same `prompt_cache_key` when using named affinity: lookup follows the newest usable named
resident/host preference and soft-protected destination policy, including protection expiry. It does not
create or refresh a named publication.

```cpp
arbiterAI::CompletionRequest request;
request.model="my-local-model";
request.messages={{"user", "Explain this result."}};
arbiterAI::CacheLookupResult observation;
arbiterAI::ErrorCode code=arbiterAI::ArbiterAI::instance().lookupCache(request, observation);
if(code==arbiterAI::ErrorCode::Success
    &&observation.status==arbiterAI::CacheLookupResult::Status::Estimated)
{
    size_t reusable=*observation.estimatedReusableTokens;
    size_t remaining=*observation.remainingPromptTokens;
    // Compare advisory counts with another proposed conversation in the caller's policy.
    (void)reusable;
    (void)remaining;
}
```

The operation resolves catalog configuration and uses generation's shared prompt preparation: the loaded
chat template/format (including Harmony), active reasoning budget with the request's `enable_thinking`
override, control-token stripping, and current adapter defaults. Unset `lora` uses current loaded scales;
an explicit list gives omitted adapters scale
zero. Only compatible adapter identities and scales can reuse state. Counts refer to the rendered,
tokenized prompt, including template/tool tokens, rather than message text alone.

All four observation statuses return `ErrorCode::Success`; inspect `status`, not just the return code.
Unknown model or variant returns `UnknownModel`; malformed or invalid requests return `InvalidRequest`.
The HTTP [lookup contract](server.md#post-v1cachelookup) has complete wire examples for every status.

| `CacheLookupResult::Status` | Meaning and counts |
|---|---|
| `Estimated` | Supported loaded request with known counts, including a miss. `remainingPromptTokens = promptTokens - estimatedReusableTokens`; reuse excludes the final prompt token even for an identical prompt. Explicit `cache_prompt=false` establishes zero reuse without an idle slot. |
| `NotLoaded` | Known local chat model is unloaded/Ready, or the requested valid variant differs from the resident one. Reuse is known zero; prompt and remaining counts may be unavailable. No mismatched variant is inspected for reuse. |
| `Unsupported` | Cloud/other provider, non-chat mode, image or other non-text content, or a build without llama support. All counts are unavailable. No remote call or credentials are needed. |
| `Indeterminate` | No reliable candidate: all slots busy, runtime/engine/config transition, changing observations, or host workspace pressure. Reuse and remaining counts are unavailable; prompt count may be known. |

`CacheLookupResult` contains scalar metadata only:

| C++ field | Meaning |
|---|---|
| `model`, `requestedVariant`, `residentVariant` | Resolved catalog name, requested variant (empty accepts current), and optional observed resident variant |
| `status`, `reason` | Status enum and diagnostic reason string |
| `incarnation`, `snapshotVersion`, `capturedAtMs` | Optional engine identity, monotonically increasing publication version within that incarnation, and observation capture time in Unix milliseconds |
| `hostRevision` | Optional revision of the existing shared host cache metadata used in the decision |
| `promptTokens`, `estimatedReusableTokens`, `remainingPromptTokens` | Optional token counts; absent means unknown, while zero is an observed value |
| `source` | `Source::None`, `Resident` or `Host`; host candidates exist only when the existing host session cache is configured |
| `slotId` | Optional logical destination slot, also for a host candidate; not a GPU-residency claim or a host entry ID |

Compare snapshot versions only with their incarnation. Unload/reload and process restart produce different
identities; polling an unchanged observation preserves its version and capture time. Capture time is the
engine publication time, not the HTTP response time or an expiry/TTL. No raw cached prompts, token arrays,
checkpoint bytes or public cache keys are returned.

Lookup may render/tokenize and validate output constraints. It does not load/download/promote a model,
prefill/generate, restore state, evict, warm, reserve a slot, update model/slot/cache recency, record storage
usage, or access completed-response `CacheManager`/cost bookkeeping. It does not enqueue an exclusive
engine job or wait for busy generations to finish.

These are point-in-time advisory estimates with no reservation. For stable model/cache/config state,
an available candidate and successful restore/erase, the scheduler job's measured `cachedPromptTokens`
and HTTP `timings.cache_n` for the same completion agree with the estimate. Queued work, other requests,
embeddings, live settings, unload/reload and unexpected restoration/erase failure can change eventual reuse.
Generation retains its cold-prefill fallback. Client scheduling and choosing continuation versus fresh start
remain caller policy.

### `CompletionResponse`

| Field | Type | Description |
|-------|------|-------------|
| `text` | `std::string` | Generated text |
| `model` | `std::string` | Model used |
| `usage` | `Usage` | Token usage statistics |
| `provider` | `std::string` | Provider used |
| `cost` | `double` | Estimated cost |
| `toolCalls` | `std::vector<ToolCall>` | Tool calls from model |
| `finishReason` | `std::string` | Reason completion finished: `stop`, `length` (local models at `max_tokens`), `tool_calls` |
| `fromCache` | `bool` | Whether served from cache |

### `Usage`

```cpp
struct Usage {
    int prompt_tokens;
    int completion_tokens;
    int total_tokens;
    int draft_tokens=0;             // speculative decoding (local models): the tokens drafted
    int draft_accepted_tokens=0;    // and those of them the model kept
};
```

Its JSON leaves `draft_tokens` and `draft_accepted_tokens` out when nothing was drafted.

### `UsageStats`

| Field | Type | Description |
|-------|------|-------------|
| `promptTokens` | `int` | Total prompt tokens |
| `completionTokens` | `int` | Total completion tokens |
| `totalTokens` | `int` | Combined count |
| `estimatedCost` | `double` | Session cost estimate |
| `cachedResponses` | `int` | Cache hits |
| `completionCount` | `int` | Number of completions |

### Tool Structures

**`ToolParameter`:**

| Field | Type | Description |
|-------|------|-------------|
| `name` | `std::string` | Parameter name |
| `type` | `std::string` | Type (string, number, boolean, object, array) |
| `description` | `std::string` | Description for the LLM |
| `required` | `bool` | Whether required |
| `schema` | `nlohmann::json` | Full JSON schema for complex types |

**`ToolDefinition`:**

| Field | Type | Description |
|-------|------|-------------|
| `name` | `std::string` | Tool name |
| `description` | `std::string` | Description for the LLM |
| `parameters` | `std::vector<ToolParameter>` | Parameter definitions |
| `parametersSchema` | `nlohmann::json` | Full JSON schema |

**`ToolCall`:**

| Field | Type | Description |
|-------|------|-------------|
| `id` | `std::string` | Unique call identifier |
| `name` | `std::string` | Tool/function name |
| `arguments` | `nlohmann::json` | Arguments passed |

### Download Structures

**`DownloadStatus`:**

```cpp
enum class DownloadStatus {
    NotApplicable, NotStarted, Pending, InProgress, Completed, Failed
};
```

**`DownloadProgress`:**

| Field | Type | Description |
|-------|------|-------------|
| `status` | `DownloadStatus` | Current status |
| `bytesDownloaded` | `int64_t` | Bytes downloaded |
| `totalBytes` | `int64_t` | Total file size |
| `percentComplete` | `float` | Percentage (0-100) |
| `errorMessage` | `std::string` | Error details if failed |
| `modelName` | `std::string` | Model being downloaded |

### Embedding Structures

**`EmbeddingRequest`:**

| Field | Type | Description |
|-------|------|-------------|
| `model` | `std::string` | Model identifier |
| `input` | `std::variant<std::string, std::vector<std::string>>` | Text to embed |
| `dimensions` | `std::optional<int>` | Loom only: normalized prefix length 1–1024, default 1024; explicit overrides for other facade providers return `InvalidRequest` |

**`EmbeddingResponse`:**

| Field | Type | Description |
|-------|------|-------------|
| `model` | `std::string` | Model used |
| `data` | `std::vector<Embedding>` | Embedding vectors with indices |
| `usage` | `Usage` | Token usage |

### Model Configuration (defined in [`modelManager.h`](../src/arbiterAI/modelManager.h))

**`ModelInfo`:**

| Field | Type | Default | Description |
|-------|------|---------|-------------|
| `model` | `std::string` | | Model identifier |
| `provider` | `std::string` | | Provider type |
| `mode` | `std::string` | `"chat"` | Operation mode |
| `inputModalities` | `std::vector<std::string>` | empty | Accepted input types (`"text"`, `"image"`); empty = text only. `supportsImageInput()` tests for `"image"` |
| `configVersion` | `std::string` | `"1.1.0"` | Schema version |
| `minSchemaVersion` | `std::string` | `"1.0.0"` | Minimum compatible version |
| `minClientVersion` / `maxClientVersion` | `std::optional<std::string>` | absent | Inclusive client-version bounds from `compatibility.min_client_version` / `max_client_version` |
| `ranking` | `int` | `50` | Priority ranking (0-100) |
| `apiBase` | `std::optional<std::string>` | | Custom API endpoint |
| `filePath` | `std::optional<std::string>` | | Local model file path |
| `apiKey` | `std::optional<std::string>` | | API key |
| `download` | `std::optional<DownloadMetadata>` | | Download URL + SHA256 |
| `contextWindow` | `int` | `4096` | Context window size |
| `maxTokens` | `int` | `2048` | Max tokens |
| `maxInputTokens` | `int` | `3072` | Max input tokens |
| `maxOutputTokens` | `int` | `1024` | Max output tokens |
| `pricing` | `Pricing` | | Token costs |
| `inputModalities` | `std::vector<std::string>` | empty (text) | `input_modalities`; `supportsImageInput()` when it has `"image"` |
| `variants[].mmproj` | `std::optional<VariantDownload>` | | The variant's projector (`mmproj`), with `mmprojFileSizeMb`; `getDownloadFiles()` lists it after the model's files (`getAllFiles()`) |

#### Catalog compatibility (upcoming 0.1.18)

JSON model entries may declare an inclusive client-version range:

```json
{
  "model": "example",
  "provider": "mock",
  "compatibility": {
    "min_client_version": "0.1.18",
    "max_client_version": "0.2.10"
  }
}
```

Either bound may be omitted for an unbounded side. An absent `compatibility` object permits the entry.
Bounds must be strings matching `^\d+\.\d+\.\d+$`; `v0.1.18`, `0.1` and suffixes are invalid.
Components compare numerically without fixed-width integer overflow. This schema correction keeps
`MODEL_CONFIG_SCHEMA_VERSION` at 1.2.0; it does not add schema-version gating.

`loadModelFile`, `addModelFromJson` and `updateModelFromJson` validate each entry, parse it, and check
compatibility before any merge, registration or persistence. File loading skips each incompatible entry
with one warning and continues, so a rejected later override cannot change an earlier model or provider.
Malformed bounds fail validation for that entry and do not stop later valid entries. JSON add/update
returns false with a model/range/client error before changing state or writing a file.
The REST handlers return HTTP 400; multi-model POST rolls back earlier additions and persisted files,
while PUT keeps its existing partial-batch updates.

`loadInjectedConfigs()` uses the JSON add gate. On a downgrade, an incompatible persisted entry stays on
disk unchanged, is not registered, and logs `Failed to restore injected config` with the compatibility
reason. A compatible upgrade can restore it from that same file. Accepted overrides containing
`compatibility` replace both stored optionals (an omitted side is cleared); overrides without the object
preserve them. `modelInfoToJson`, persisted JSON and `GET /api/models/config/:name` expose the applicable
range. `parseModelInfo` remains a parser; programmatic `addModel(ModelInfo)` does not apply this JSON policy.
`ModelDownloader` downloads and verifies files; it does not enforce client versions.

Both release and development builds use the numeric `ARBITERAI_VERSION_STRING` generated from CMake's
`PROJECT_VERSION`, currently 0.1.17. Development builds do not assume next-patch capabilities: an entry
requiring 0.1.18 stays excluded until the declared project version advances. Build identity, commit
counts, llama.cpp build numbers and `getVersion().toString()` suffixes are unrelated to this comparison.
Initialization announces the compared version once before catalog loading. For example, with the
declared version still 0.1.17:

```text
Config compatibility: client version 0.1.17
Skipping model 'example': required client version range [0.1.18, 0.2.10], client version 0.1.17 (file /configs/models/example.json)
```

JSON rejection has the same reason without the file wrapper. Unbounded sides are printed explicitly,
such as `[0.1.18, unbounded]` or `[unbounded, 0.1.16]`.

Tests select versions explicitly with `ModelManager::setClientVersion` for the current instance, or
`setDefaultClientVersion` for new instances across `reset()`. Restore the static default with
`std::nullopt` in teardown to return to the generated production version, and use isolated local fixtures
with config sync off.

Enforcement ships in the upcoming 0.1.18 release, not 0.1.17. Servers through 0.1.17 ignore these ranges
and still require entries safe for their behavior. Publish new gated config only after its reader code
and this enforcement are on main, respecting the declared-version development policy above. A new
compatibility block cannot protect older released servers.

**`DownloadMetadata`:**

| Field | Type | Description |
|-------|------|-------------|
| `url` | `std::string` | Download URL |
| `sha256` | `std::string` | File hash for verification |
| `cachePath` | `std::string` | Local cache path |

**`Pricing`:**

| Field | Type | Description |
|-------|------|-------------|
| `prompt_token_cost` | `double` | Cost per prompt token |
| `completion_token_cost` | `double` | Cost per completion token |

---

## 4. Provider System

The provider system abstracts LLM backends using a strategy pattern.

### `BaseProvider` (defined in [`baseProvider.h`](../src/arbiterAI/providers/baseProvider.h))

| Method | Description |
|--------|-------------|
| `virtual ErrorCode completion(request, model, response) = 0` | Text completion |
| `virtual ErrorCode streamingCompletion(request, callback) = 0` | Streaming completion |
| `virtual std::vector<CompletionResponse> batchCompletion(requests)` | Batch completion |
| `virtual ErrorCode getEmbeddings(request, response) = 0` | Generate embeddings |
| `virtual DownloadStatus getDownloadStatus(modelName, error)` | Legacy download status |
| `virtual ErrorCode getDownloadProgress(modelName, progress)` | Detailed download progress |
| `virtual ErrorCode getAvailableModels(models)` | List provider models |
| `std::string getProviderName() const` | Get provider name |
| `virtual void setApiUrl(const std::string &url)` | Set API endpoint |
| `virtual void setApiKey(const std::string &key)` | Set API key |

### Cloud Providers

[`OpenAI`](../src/arbiterAI/providers/openai.h), [`Anthropic`](../src/arbiterAI/providers/anthropic.h), [`DeepSeek`](../src/arbiterAI/providers/deepseek.h), and [`OpenRouter`](../src/arbiterAI/providers/openrouter.h) implement `BaseProvider` by making HTTP requests to their respective APIs. They handle:

- Authentication via API keys (environment variables or config)
- Request/response format translation to/from unified structures
- Streaming via Server-Sent Events (SSE)
- Tool/function calling support

### Local Provider

[`Llama`](../src/arbiterAI/providers/llama.h) runs local llama.cpp inference through `ModelRuntime` and its per-context `SlotEngine`, shared by embedded and HTTP callers.

#### llama.cpp build

llama.cpp comes from our vcpkg port [`vcpkg/custom_ports/llama-cpp`](../vcpkg/custom_ports/llama-cpp), pinned by
build number: **b12977** (v1.1.1, ggml 1.2.0). The port's `version` is what `GET /api/version` reports as
`llamaCppBuild` and the dashboard shows in its top bar. Config-visible changes between builds are listed in
[`configChanges.md`](configChanges.md).

Besides `llama` and `ggml` (Vulkan), the port installs:

- **`llama-common`** (`libllama-common.a`), with its headers under `include/llama-common/` (upstream installs none,
  and names like `common.h` and `chat.h` are too generic for the include root). It is private to arbiterAI:
  include it only from `.cpp` files in `src/arbiterAI/`, never from a public header.
- **`mtmd`** (`libmtmd.a`, `mtmd.h`, `mtmd-helper.h`), built through upstream's standalone `LLAMA_BUILD_MTMD`.
- **ggml's private `ggml-impl.h` and `ggml-backend-impl.h`** under `include/ggml-private/`, for stable-diffusion.cpp.

Neither `llama-common` nor `mtmd` is in llama's CMake export set: `CMakeLists.txt` finds them with
`find_path`/`find_library` (`LLAMA_COMMON_*`, `MTMD_*`). Tools, server, app, UI, OpenSSL and subprocess support are off.

The port carries one patch, `0001-ggml-default-GGML_MAX_NAME-to-160.patch`: ggml's tensor names hold 160 bytes
instead of 64, because stable-diffusion.cpp's tensor names are longer and it asserts `GGML_MAX_NAME >= 160`. It
changes the default in `ggml.h`, so the library and everything compiled against the installed header agree on the
layout of `ggml_tensor`.

VibeVoice ([`vcpkg/custom_ports/vibevoice-cpp`](../vcpkg/custom_ports/vibevoice-cpp)) is pinned to a commit and built
against this ggml (`VIBEVOICE_USE_SYSTEM_GGML`). Our changes for the ggml 1.x API are `.patch` files in the port.

Overlay port edits, including added or removed files and ports, automatically trigger CMake configuration
and vcpkg installation on the next `./build.sh` in an already configured tree. This covers the main
overlays and both dashboard sub-builds; `--rebuild-cmake` is unnecessary for port edits. Existing trees
first acquire this tracking through the normal regeneration triggered by the changed `CMakeLists.txt` files.

whisper.cpp ([`vcpkg/custom_ports/whisper-cpp`](../vcpkg/custom_ports/whisper-cpp), off by default:
`ARBITERAI_ENABLE_WHISPER`) is pinned to master commit **1978877** (2026-12-01, whisper 1.9.6-dev; no release is on
ggml 1.2 yet). It is built against this ggml through upstream's `WHISPER_USE_SYSTEM_GGML`, so it compiles against the
installed ggml headers and builds none of its bundled ggml. It needs no patches on ggml 1.2.0.

stable-diffusion.cpp ([`vcpkg/custom_ports/stable-diffusion-cpp`](../vcpkg/custom_ports/stable-diffusion-cpp), off
by default: `ARBITERAI_ENABLE_STABLE_DIFFUSION`) is pinned to the release tag **`master-1202-825c96f`** (2026-12-06).
It bundles a patched ggml fork; we build it against this ggml instead (`SD_USE_SYSTEM_GGML`) in its upstream-ggml mode
(`SD_USE_UPSTREAM_GGML`), which reads graph internals from the private headers above. That mode leaves out the fork's
backend extensions: sd converts FP8 weights to F16 at load time and has no INT8 tensorwise/convrot. sd needs no patches.
Its C API is the key/value one (`sd_ctx_create`, `sd_opt_set_*`, `sd_generate_image`); `providers/stableDiffusion.cpp`
uses it.

Load-failure classification (`ModelRuntime::classifyLoadFailure`) and the buffer sizes in `/api/models/loaded`
(`ModelRuntime::parseDeviceAllocations`) scrape llama.cpp's log text. Their tests run on real b12977 logs in
[`tests/data/llamaLogs/b12977`](../tests/data/llamaLogs/b12977). When the build changes, capture its text again.

Real-model tests take their GGUFs from environment variables and skip without them:
`NOTHINK_MODEL_PATH` (Qwen2.5-1.5B-Instruct) and `THINK_MODEL_PATH` (Qwen3-0.6B)
(`mm ref get qwen-gguf-reasoning-test`), `LFM3_MODEL_PATH` (LFM3-1.7B, an architecture b9204 rejected;
`mm ref get lfm3-1.7b-gguf`), `VIBEVOICE_MODEL_PATH`, and `WHISPER_MODEL_PATH` with `WHISPER_AUDIO_PATH`
(`mm ref get whisper-base-en-jfk`: `ggml-base.en.bin` and whisper.cpp's `jfk.wav`), and `SD_MODEL_PATH`
(`mm ref get sd-turbo-q4-gguf`: SD-Turbo `sd_turbo_q4_0.gguf`).

#### Chat templates (`ChatFormat`, `ChatSession`)

[`chatFormat.h`](../src/arbiterAI/chatFormat.h) is the private adapter over llama-common's `common_chat`; only
`chatFormat.cpp` includes `<chat.h>`, and the header forward-declares the llama-common types it names.

- **`ChatFormat`**, one per loaded model (`LoadedModel::chatFormat`, `ModelRuntime::getChatFormat`), built at load
  by `ChatFormat::create(model, chat_template)`: `runtime_options.chat_template`, else the GGUF's template, else
  ChatML. A config template that does not compile refuses the load. `ChatFormat::fromTemplate(source)` builds one
  without a model (no vocab: special tokens are matched as text), for tests.
- **`ChatSession`**, one per request, from `ChatFormat::start(ChatInputs)` (messages, tools, `tool_choice`, JSON
  schema, GBNF grammar, `enable_thinking`, stop strings) over `common_chat_session`. It holds the rendered prompt,
  the generation prompt, the thinking tags, the grammar (`applySampling(common_params_sampling&)`, called by
  `LlamaSampler`) and the reply's incremental parser: `feed(piece, token)` and `finish()` return `ChatDelta`s
  (content, reasoning, a tool call's id and name once, then its argument fragments), and `result()` the parsed
  reply (`ChatParseResult`, tool calls with ids minted when the format has none). It holds back text that may
  start a stop string, and ends the reply at one (`stopped()`). Refusals (an unknown tool name, a schema with a
  grammar, either with tools, a schema that is not JSON) are errors, not exceptions.
- **`Llama::tokenizePrompt`** renders through the session and returns it, unless `api_format` is `harmony` (our
  `formatHarmonyPrompt`, no session) or `think_tags` (the template's prompt, no session).
- **Both generation loops** write each token's piece and id through `ReplyWriter` (`providers/llama.cpp`): to the
  session, or with no session as raw content (split by `ThinkTagStreamParser` for `think_tags`). The deltas go to
  a `std::function<void(const ChatDelta &)>`: the scheduler pushes them into the job's `TokenChannel`, which the
  SSE path reads (`reasoning_content`, `content` and `tool_calls` deltas); the text streaming API gets the
  content. The parsed reply is `CompletionResponse::{text, reasoningContent, toolCalls}` and `InferenceJob::reply`
  (`Llama::rawReply` without a session).

#### Vision (`MultimodalPrompt`)

libmtmd (`mtmd.h`, `mtmd-helper.h`) is used from `modelRuntime.cpp` and `providers/llama.cpp` only.

- **Load:** a variant with an `mmproj` gets `LoadedModel::mtmdCtx` (`ModelRuntime::getMtmdContext`) from
  `mtmd_init_from_file`, with `mmproj_use_gpu`, `image_min_tokens`, `image_max_tokens` and `n_threads`; freed with
  the model. libmtmd's helpers call a `hash_sha256_hex` that no installed llama.cpp archive defines;
  `mtmdHash.cpp` supplies it beside the build-info objects.
- **Tokenize:** `Llama::tokenizeMultimodalPrompt` (on the scheduler's tokenizer thread, like `tokenizePrompt`)
  puts the media marker where each image part was, renders the prompt through the same `renderPrompt` (chat
  template session, or harmony), decodes the images with `mtmd_helper_bitmap_init_from_buf` (its id is the file's
  SHA-256) and runs `mtmd_tokenize`. The `MultimodalPrompt` it fills owns the chunks, and holds the KV record of
  the prompt (`kvRecord()`: a text chunk's tokens; for an image's cells, negative ids from its hash,
  `imageRecordIds`), the images' spans in it and the text tokens (for the sampler).
- **Prefill:** `runInferenceWithTokens(..., multimodal)` evaluates the chunks on an explicit `seq_id`: text chunks
  by `llama_decode`, image chunks by `mtmd_helper_eval_chunk_single` (b12977's helper returns a wrong
  `new_n_past` for text chunks, so it is not used for them). `multimodalReuseLength` decides the `cache_prompt`
  prefix: `kvPrefixReuseLength` over the records, cut back to the start of an image it ends inside. With
  M-RoPE an image takes fewer positions than cells; `MultimodalPrompt::position` maps cells to positions, and
  context checkpoints of hybrid models cover prompts with images too.
- `Llama::runInference` (the direct path of `ArbiterAI::completion` and `ChatClient`) tokenizes and then calls
  `runInferenceWithTokens`, so both paths share one loop.

#### Reasoning budget

`RuntimeOptions::reasoningBudget` (`runtime_options.reasoning_budget`) limits the reasoning block of local llama.cpp
models whose chat template has one (`ChatSession::supportsThinking()`: Qwen3's `<think>`, …). `LlamaSampler` turns
it into llama.cpp's reasoning-budget sampler, part of `common_sampler`, as llama-server does: the start tag and
the end tags come from the template (`ChatSession::thinkingStartTag()` / `thinkingEndTags()`), and the sampler is
fed the generation prompt, so a template whose generation prompt already opens the block starts counting at the
first token.

- **unset (or negative):** no limit; no budget sampler.
- **`0`:** thinking off: the template is rendered with `enable_thinking` false (Qwen3's closes an empty block in
  the generation prompt), and the sampler forces the first end tag as soon as a block opens anyway. A template whose
  generation prompt opens the block itself (`ChatSession::generationPromptOpensReasoning()`, llama.cpp's
  `bailing-think`, #917) keeps thinking on, so no empty block is nested in it; the sampler closes it at the first
  token (the forced sequence starts with the prompt's text after the start tag, which the sampler is fed).
- **`N` > 0:** after N tokens inside the block (at the end of a UTF-8 character) the first end tag is forced, token
  by token through the sampler, and the model goes on to its answer.

The forced tokens are sampled like any other, so they are in the KV cache, the reply and the completion tokens; the
template's parser reads the closed block as `reasoning_content`. Templates without a reasoning block and
`api_format: harmony` models (no `ChatSession`) ignore it for every value.

`completionReasoningBudget` resolves the effective value from `LoadedModel::activeOptions` and
`CompletionRequest::enable_thinking` before rendering/tokenization:

| Override | Configured unset/negative (unlimited) | Configured zero | Configured positive N |
|----------|-------------------------------------|-----------------|-----------------------|
| Unset | Preserve unlimited | Zero | N |
| `false` | Zero | Zero | Zero |
| `true` | Preserve unlimited | Unset (unlimited) | N |

Direct completion/streaming and scheduled text/multimodal tokenization use the same rule. The scheduler
snapshots the resolved value in `InferenceJob::reasoningBudget`; rendering and sampling consume that same
value, so interleaved jobs cannot acquire another request's override. Explicit false uses both the
template's thinking-off input and the zero-budget sampler, retaining the open-generation-prefix handling
above. JSON/SSE answer content has no exposed control tags or nonempty reasoning. True permits reasoning
without promising it for every answer.

Applying an override never mutates model-wide runtime options or reloads a model; normal initial loading
and explicitly requested variant loading remain possible. Request serialization makes response-cache
keys distinguish unset, true and false. KV reuse continues to compare the actual rendered prompt tokens
and generation prefix; the flag alone does not authorize reuse.

`ArbiterAI::loadModel(model, variant, context, &options)` replaces the saved
options override. Live fields (`reasoningBudget` and `sampling`) apply from the next request without a
reload, including unset fields returning to config defaults. Load-time changes reload the resident model;
busy or locked models refuse reloads. Failed reloads attempt restoration and preserve the last accepted
request. Same-settings ensure calls preserve it and pinned `Ready` promotion keeps its context settings.

`ModelRuntime` keeps a per-model load request under `m_mutex`, independently of `m_models` allocations;
`m_loadMutex` still serializes loads before taking `m_mutex`. Unload, both eviction paths and backend
recovery preserve the record. Before fresh variant selection, fitting, draft resolution and option
merging, an ensure-loaded call inherits saved variant/context/device/options intent. Nonempty variant
or devices and positive context replace those fields; omitted fields inherit. A chat `model:variant`
preload can therefore change the variant while retaining context, devices and options. Empty auto
selection and context 0 retain their original semantics rather than freezing the allocated result;
requested context remains separate from the fitted allocation to avoid repeated reloads after clamping.

Every fresh load merges CURRENT config defaults with the saved override, never a snapshot of active
options. Config edits to unoverridden fields are visible after reload. A public `nullptr` options pointer
reuses the override; a non-null pointer replaces it, with empty `RuntimeOptions` explicitly selecting
config defaults. Direct runtime callers use `applyToLoaded=true` to distinguish an explicit empty
override from ensure-loaded; nonempty arguments/options also work without this flag. Live-only updates
copy registry Live fields into the saved override, including removal, preserving load-time provenance.

Success and `ModelDownloading` accept a new request; failures/refusals preserve the previous one even
when load failure erases the allocation entry or rollback reloads internally. Downloads capture the
request before async completion, including join/queue paths, and retain the selected variant through
failure/retry so auto-selection cannot switch to a different missing file. Standalone `downloadModel`
does not replace saved load options. Records are process-local: reset and successful config deletion
forget them. The file deletion adapter reports files that actually disappeared (including partial
deletions); only overlap with recorded variant files invalidates the request. Unrelated variant and
refused/failed deletions that remove no recorded files leave it intact.

Templated prompts are tokenized with special-token parsing, so the template's turn markers (`<|im_start|>`, …) are control tokens.

#### Slot engine (`SlotEngine`, `LlamaGeneration`)

Every local generation, the library's (`Llama::completion`, `streamingCompletion`) and the server's (the
scheduler), runs on the loaded model's [`SlotEngine`](../src/arbiterAI/slotEngine.h). `ModelRuntime` creates it
with the context (`LoadedModel::engine`; `getSlotEngine(model)`), and it owns the `llama_context`: its
`llama_n_seq_max` sequences (`n_parallel`, `buildContextParams` makes `n_ctx` the per-request context times
that) are its slots.

`ModelRuntime::loadAndAcquireModel` returns a move-only `ModelLease` for one exact
load. Acquisition validates `Loaded`, captures model/projector/template/adapters,
variant and live request defaults, and increments ownership under the runtime
mutex. `lease.engine()` borrows that load's engine; the lease pins it without a
shared back-reference from a queued generation. Raw backend getters, shared engine
pointers and `LoadedModel` metadata snapshots grant no lifetime protection.
Destroy every dependent sampler, parser/session and multimodal chunk before
releasing ownership. A lease permits no concurrent context access on its own;
slot/exclusive execution still provides serialization.

Scheduled jobs retain ownership through tokenization, accelerator and slot waits,
reply completion and explicit finalization, even if HTTP code retains the finished
job. Engine-local generation references carry ownership past completion callbacks.
Direct completion, both streaming forms and embeddings acquire before their first
backend read. Direct `run()` preserves caller callbacks and waits for all engine
job aliases to retire before returning; exclusive calls likewise wait for the
captured task's destruction. Their stack-owned inputs can then be destroyed under
the lease. Live defaults are captured at acquisition, before preparation; later
updates affect subsequent requests. Request telemetry uses the captured variant.
`getActiveInferenceCount()` counts executing slots/exclusive embeddings; preparation,
all waiting queues and final reply cleanup hold leases while counting as zero.

- **Jobs.** A `SlotJob` carries the prompt (tokens, or a `MultimodalPrompt`), effective `priority`, `cache_prompt`, optional `promptCacheKey`, its `LoraSet`, `max_tokens`, the
  sampler, `onToken` (each sampled token, before it is decoded; true ends the reply), `shouldAbort`, `onStart`
  and `onFinish`. `Llama::prepareGeneration` builds a `LlamaGeneration`, the `SlotJob` that owns one request's
  `LlamaSampler`, reply writer (the template's `ChatSession`, harmony or raw text) and token handling;
  `complete(Success)` flushes the writer. `submit()` queues a job and ends it through `onFinish`, exactly once;
  `run()` (used by `Llama::runInferenceWithTokens`) submits and waits, with the library path's 5-minute start
  limit (`ServerOverloaded`) and the streaming `waitCallback` every 500 ms while it waits.
- **The thread.** Each iteration it drops queued jobs whose `shouldAbort` is set and, holding
  `ModelRuntime`'s shared inference mutex, selects waiting jobs by the priority/fairness cycle
  below, assigns them to idle slots using the resident/host cache policy, and runs one
  `step()`:
  1. a slot whose job's `shouldAbort` is set ends `Cancelled` (a disconnect frees its slot at once);
  2. the step's LoRA set: under mixed-priority text contention, that of the selected useful-service anchor
     below; otherwise that of the busy slot whose last decode is oldest (`Slot::lastDecode`; a new job's
     is 0). It is set on the context with `llama_set_adapters_lora` when it differs from the one set (`applyLora`);
     only slots with that set take part in the rest of the step, so sets take turns step by step;
  3. an image chunk a slot's prefill has reached is evaluated alone, into the slot's `seq_id`
     (`mtmd_helper_eval_chunk_single`);
  4. one `llama_batch_ext`: the pending token of each generating slot, then prefill tokens, within `n_batch`;
  5. `llama_process(DECODE)`;
  6. each slot samples from its own output index of the batch.
- **KV records.** Each slot keeps the record of the tokens its cells hold (an image's as ids from its hash) for
  `cache_prompt`: assignment keeps the actually restorable prefix that `kvPrefixReuseLength` /
  `multimodalReuseLength` allow and removes the rest of the slot's sequence; if nothing is reusable,
  a single-slot engine clears its resident KV memory.
  Reuse leaves at least one prompt cell to decode for fresh logits. `cache_prompt:false` bypasses reuse.
  A record also keeps the `LoraSet` its cells were decoded with (`Slot::recordLora`), and `reuseLength` is 0
  for a job with another adapter set or scales.
- **Confirmed progress.** A running slot tracks confirmed prompt-record cells separately from attempted
  batch positions. It starts at the prefix actually retained or restored, adds text only after successful
  target and required draft processing, and adds an image only after its whole evaluation succeeds.
  Image record-cell counts can differ from model positions under M-RoPE. On success, cancellation or a
  safe generation error, `finish()` retains that prompt prefix and committed generated tokens. It excludes
  undecoded prompt suffixes, the sampled pending token and unverified speculative proposals. No confirmed
  cells means an empty record. This permits a matching retry or continuation to avoid prefill; the new
  request creates its own sampler and reply state.
- **Failure policy.** A context-full error before relevant mutation preserves the confirmed prefix.
  With the pinned llama.cpp b12977 contract, target results -1 (invalid input) and 1 (no KV slot) preserve
  pre-call memory, so retention is allowed only if auxiliary state also stayed aligned. Abort, fatal and
  unknown target failures can leave partial microbatches and invalidate every affected sequence's record
  and checkpoints. Opaque draft-processing or image-helper failures likewise invalidate the affected state.
  Advanced cursors or maximum positions never certify content. Draft suffix cleanup checks both contexts;
  a refusal disables reuse, including for an empty or below-minimum proposal.
- **Compatibility and publication.** Images require complete matching identities; the existing M-RoPE
  rule limits reuse to text before the first image. Hybrid, recurrent and SWA memory that cannot roll
  back restores an applicable earlier checkpoint or starts with full prefill. A shortened MTP boundary
  also requires a checkpoint with matching draft-context and drafter state. Failed or incomplete restores
  fall back to clearing the sequence. Checkpoints beyond the retained boundary are discarded.
  `finish()` publishes the record, confirmed prompt length, producing LoRA set and applicable checkpoints
  together under the record mutex before `onFinish`. `kvRecord(slot)` and
  `ModelRuntime::kvCacheTokens(model)` (slot 0) return copies; a running slot's record is empty.
  `SlotJob::cachedCells`, the existing reuse log and scheduler statistics/telemetry report actual reuse
  on the next request. Cancelling a queued job changes no slot record; a cancelled running slot leaves
  healthy neighbours independent.
- **Status.** After each step the engine publishes `slotStatus()` (state, job id, tokens), which
  `getModelState(s)` copy into `LoadedModel::slots` for `GET /api/models/loaded` and `/api/stats`. The copies
  never carry the engine, so they never keep a context alive. Idle status eventually shows retained cells;
  completion can precede that status snapshot (the separate #1068 race).
- **Stopping.** `stop()` ends every job (`ModelNotLoaded`), joins the thread and frees the context.
  Runtime unload, Ready demotion, reload, eviction and backend recovery must first exclude leases.
  Busy unload returns `ServerOverloaded` without changing the load or scheduling future unloading;
  an explicit retry after requests finish follows normal unload semantics.
  The engine stops before the projector and model are freed. Callbacks must not take runtime locks,
  wait for an engine or drain a swap; execution accounting takes only its separate accounting mutex.
  Stopping invalidates every
  record and checkpoint before ending running jobs; a retained engine reference exposes no detached record.
- **Destructive management.** Use `ModelRuntime::removeModelConfig` or
  `deleteModelFiles`; `ModelManager::removeModel` and
  `StorageManager::deleteModelFile` delegate to them when local-model support
  is enabled. These transactions take load → runtime →
  storage (file deletion) → ModelManager locks. Storage never calls runtime
  while holding its lock. Loading conflicts immediately rather than waiting
  to delete a just-loaded model. Acquisition and load remain excluded through
  teardown, filesystem/config persistence and replay invalidation.
  Every affected lease, lock and download is checked before any mutation.
  The per-load `backingFiles` snapshot includes projector, adapters and draft
  files, so later config edits cannot hide dependencies. Shared files retained
  by other inventory entries survive; unrelated variants can keep executing.
  Idle pinned/Ready resources are fully released before their files disappear.
  HTTP busy refusals are 409, `server_overloaded`, and require an explicit retry;
  they neither invalidate replay nor defer removal. Filesystem failures retain
  failed inventory entries and invalidate replay only for files actually gone.
  Automated cleanup also holds runtime exclusion through removal and skips
  retained resources by exact backing paths, including aliases.
- **Embeddings** run as an exclusive task once no slot is busy (`embed`), without adapters, and invalidate
  every slot's records and checkpoints before overwriting cells. Unload/reload, backend reset and an
  ArbiterAI restart cannot preserve this reuse. A master-mind client/worker restart can benefit only while
  ArbiterAI, its loaded context and a compatible slot record survive; another request can overwrite the slot.

The recovery policy, per-test falsification recipes, real-model results and unavailable coverage are recorded
in [Confirmed slot KV retention evidence](kv-retention-test-evidence.md).

#### Read-only cache observations and lifetime

Generation and lookup share the pure metadata policy in `cacheReusePolicy`: with the host allowance off,
select a compatible continuation first, then the first empty idle slot, then the least recently used idle
slot, preserving ties. Selection uses prefix rules before rollback/draft/checkpoint restrictions reduce
usable reuse; lookup does not rerank those slots by the final reusable length. With the existing host cache
enabled, generation and lookup instead compare actually resumable resident/host prefixes, with resident
ties and an empty/LRU destination for host restoration. Neither path invents host or disk entries.
Checkpoint usability uses restoration's position bounds and strict window threshold, not just a saved
token count. Missing sequence state, incompatible draft state or no eligible rollback/checkpoint can
reduce a matching prefix to zero.

`SlotEngine` publishes immutable `CacheObservation` metadata on its engine thread, covering state, token
record, prompt boundary, recency, affinity publication and adapter/draft/sequence/checkpoint eligibility together.
Host matching and newest host ownership for all observed slot keys are read under one cache mutex, without
pins or recency changes; revision validation binds that host view to the engine observation.
Busy slots do not offer candidates. Start/finish/error/cancel, embeddings, exclusive transitions and stop
publish or invalidate observations. Unchanged idle token records share immutable storage across publications;
decoding and polling do not copy all token arrays or checkpoint payloads. Readers copy the shared observation
under a short publication lock, never read live `llama_context` memory, and revalidate engine/host revisions
with at most two attempts. Catalog revision validation is also bounded; contention or incompatible changes
yield `Indeterminate`.

`ModelRuntime::ResidentRead` tries the runtime mutex without waiting and holds it throughout prompt
preparation and observation. It pins model/vocab/template/adapters and active options to the inspected
resident lifetime. Unload, Ready demotion, eviction, reload/backend teardown, adapter and live-option
updates use that same mutex. Copying an engine `shared_ptr` alone would not protect model/vocab lifetime.
The guard never calls `beginInference`/`endInference` and changes no activity/usage/recency.

Lock order is runtime mutex → engine publication mutex (release immediately after copying the observation)
→ host metadata mutex; publication and host locks are never held together. Prompt preparation consumes
the protected inputs directly, without re-entering runtime getters. Lookup never waits for engine/GPU
work under the runtime guard. Engine publication/host matching do not acquire runtime locks, and engine
finish callbacks must not acquire them: teardown can stop/join the engine while owning the runtime mutex.

#### Local request priority and fairness

Tokenizer selection and each model's slot admission have independent repeating cycles: three selections
by (lowest effective priority, arrival order at that stage), then one of the oldest valid waiting job
regardless of priority. Absent priority and explicit 0 tie; equal ranks are FIFO. Each successful service
or admission advances its cycle, including each admission when several slots become free. Cancelled or
invalid jobs and failed admissions do not consume selections. New arrivals do not reset a cycle; an idle
queue may reset it. Selection happens before the existing cache-aware idle-slot choice, preserving
adapter/KV compatibility. No resource waits idle to maintain a ratio.

The oldest valid waiter gets a turn within four actual selections. A valid job with `W` older waiting
jobs is selected within `4*(W+1)` selections while the stage offers service. Queue positions exposed in
`/api/scheduler/jobs` describe a current queue snapshot, not a promised future dispatch rank.

Within one model, runnable active text requests with different effective priorities use a separate
three-priority-turns/one-fairness-turn cycle. A priority turn selects by (lowest priority, least recent
useful service, slot-admission order); a fairness turn uses (least recent useful service, slot-admission
order) regardless of rank. New admissions start behind requests already awaiting fairness. Only productive
turns count, and useful service stamps include compatible peers served in the same batch. Completion,
cancellation, unload and slot reuse clear the request's service state.
Fairness turns also include runnable multimodal slots, preserving their progress when their adapter set
differs from the text requests; priority turns rank only text requests.

The selected request anchors the batch: its LoRA set is chosen first, and capacity is reserved for at
least one of its prefill tokens or a decode opportunity before peers or speculative drafts. Different
adapter sets take separate compatible turns. A mixed-priority turn adds at most `min(512, n_batch)` text
prefill tokens **across the entire batch**. Priority turns exclude lower-priority prefill peers; compatible
batching and speculation may use remaining capacity without displacing the anchor or exceeding that cap.
With `S` slots, every continuously runnable active text request gets useful service within `4*S`
productive model turns under sustained mixed-priority contention.

This policy takes precedence over the time-debt `prefill_yield` heuristic, including at `prefill_yield=0`.
When active priorities become equal, existing batching, `yieldingPrompts` and configured `prefill_yield`
behavior resume; the mixed-priority cap is not imposed on equal-priority traffic. The cycle and 512-token
cap are fixed defaults, not fairness configuration knobs.

Scheduling is cooperative between work units: ongoing tokenization and GPU operations are not interrupted.
An urgent arrival waits for a free slot when all are occupied; there is no eviction or reserved capacity.
Bounds count service opportunities while runnable, excluding loading, pauses, slot waiting and another
model using the GPU. Three-to-one describes selections, not GPU time, token throughput, weighted priority
gaps, a 75/25 latency guarantee or a wall-clock SLA. There is no cross-model priority arbitration or
embedding/audio/image priority guarantee.

#### Named prompt cache affinity

`CompletionRequest::prompt_cache_key` names a local cached conversation entry.
`ChatConfig::promptCacheKey` supplies an optional default; both serialize as
`prompt_cache_key` and preserve absence, `""` and nonempty strings. In both
blocking and streaming `ChatClient` calls, a present request value overrides the
configured default, including an empty override. The client's generated
`m_sessionId` stays internal; no affinity key is generated or exported automatically.

```cpp
arbiterAI::ChatConfig config;
config.model="my-local-model";
config.promptCacheKey="task-1095";
std::shared_ptr<arbiterAI::ChatClient> chat=
    arbiterAI::ArbiterAI::instance().createChatClient(config);

arbiterAI::CompletionRequest request;
request.messages={{"user", "Continue our investigation."}};
// Absent request key: use config.promptCacheKey.
arbiterAI::CompletionResponse response;
chat->completion(request, response);

request.prompt_cache_key=std::string("another-conversation"); // override
request.prompt_cache_key=std::string(); // explicit empty disables affinity
request.prompt_cache_key.reset(); // use the configured default again
```

The HTTP equivalent is a string body field, for example
`{"prompt_cache_key":"task-1095",...}`. Only when that field is absent does
`x-session-affinity: task-1095` supply the fallback. Header names are
case-insensitive; values are opaque and case-sensitive. An empty body string
disables affinity and ignores the header, even if that ignored header is
oversized. An empty fallback also disables it. The HTTP ingress enforces a
**256-byte local bound** on the effective decoded key and rejects wrong body
types, including null, or oversize effective values with an OpenAI-shaped 400
before variant loading or scheduling. This is an HTTP validation bound, not a
cloud-provider key-length promise. See [body/header examples](server.md#31-openai-compatible-endpoints).

`Llama::prepareGeneration` copies the request key into `SlotJob::promptCacheKey`
for direct-library and scheduled inference. The OpenAI provider includes a
supplied key in its JSON request body for both completion modes, including an
explicit empty value, and omits an absent key. It never forwards the ingress
affinity header as a header. Other cloud providers gain no field, and local
protection does not promise any cloud cache duration.

Within one engine/model/context generation, the name prefers its valid idle
resident entry or a usable host entry restored into an eligible idle destination.
A slot number is only an execution location: ownership follows retained state
through admission and restoration. Token/image, LoRA identity/scale, context,
target/draft synchronization and rollback/checkpoint checks still govern reuse.
An unusable preferred host prefix causes no restore. Absent, incompatible or
failed preferred candidates fall back to ordinary valid-prefix selection or cold
prefill, including failed-restore cleanup. The final prompt cell is still decoded
for fresh logits; diagnostics count only actually reused cells.

Successful keyed inference starts or refreshes soft protection at completion,
using a monotonic clock. `RuntimeOptions::promptCacheAffinityProtectionSeconds`
maps to the load-time model option
`prompt_cache_affinity_protection_seconds`: integer ≥ 0, default **300 seconds**.
Set it in model `runtime_options` or the load override; it reaches both fresh
engine construction and Ready promotion. Reload to change a running engine.
**Zero disables extra protection while retaining named lookup.** Expiry removes
eviction preference, not valid state or its name. Save, admission, restore,
relocation and copies preserve the successful-use timestamp. A failure or
cancellation grants no new protection, even when the existing confirmed-state
rules retain reusable resident tokens. `cache_prompt:false` bypasses affinity
lookup and both reuse paths, grants no protection and invalidates any old state
it destroys unless an eligible shared copy survives.

A busy preferred location uses another eligible idle slot immediately; work
queues only when all execution slots are busy. After named preference, the
underlying continuation/empty/LRU or best-actually-restorable-prefix policy runs
within unprotected idle destinations first. Another name's common-prefix
advantage cannot displace protected state while unprotected capacity exists.
If all idle destinations are protected, reclaim the least recently used
protected slot. Shared byte-pressure eviction similarly chooses eligible
unprotected entries before protected LRU entries, respecting pins, reservations
and the cap. Protection cannot reject work or reserve a busy slot.

Publication uses generation-local, engine-assigned request-start order, not
completion order or caller IDs. Among successful requests with valid surviving
entries, the newer request wins future preference even if an older one finishes
later. A failed newer request cannot remove a separate valid same-key entry.
`SessionCache::Affinity` carries the key, order and successful-use timestamp;
resident/shared scans derive the newest owner without a key-to-slot registry or
tombstones. Duplicate copies provide one preferred binding and one protection
preference. Shared entries charge exact key storage and fixed ownership metadata
to the existing host budget; metadata stays bounded by retained entries and
ordinary in-flight requests.

Destructive resident clear/overwrite removes that location's ownership; a valid
shared copy can preserve it. Evicting the last copy removes the binding.
Embedding clears follow ordinary admission rules. Stop, unload, Ready transition,
reload, variant/context changes, engine replacement and runtime reset invalidate
old-generation ownership; Ready promotion starts empty. With shared caching off,
affinity remains resident-only. With it on, more text conversations can stay warm
than there are execution slots, subject to the existing shared allowance.

Callers must still send conversation history. Keys cannot recreate evicted or
incompatible tokens, allocate capacity, bypass the budget, pin a model or
guarantee retention, hits or fair residency. Prefix sharing remains general:
unkeyed requests and other names can reuse compatible common prefixes. Affinity
provides no tenant isolation; keys stay out of ordinary logs. This introduces no
portable checkpoint marker API or new message-boundary capture policy.

`CacheManager` caches completed responses separately and excludes
`prompt_cache_key` from its response identity. Otherwise-identical requests with
absent, empty or different keys can share a response-cache hit; that hit runs no
local inference and neither creates nor refreshes KV affinity. Tests and replayable
assertion-level falsification receipts are in
[the feature evidence](prompt-cache-affinity-evidence.md).

#### Shared host session cache

[`SessionCache`](../src/arbiterAI/sessionCache.h) retains displaced, successfully completed
text sessions and portable nonterminal prompt-prefix checkpoints for local
llama.cpp inference. It is **RAM-only, opt-in, default 0/off**.
The embedding application supplies one explicit allowance shared by all engines
owned by `ModelRuntime::instance()`:

```cpp
#include "arbiterAI/modelRuntime.h"

arbiterAI::ModelRuntime &runtime=arbiterAI::ModelRuntime::instance();
runtime.setSessionCacheRamCap(size_t{512}*1024*1024); // bytes; no eager RAM allocation
arbiterAI::SessionCache::Snapshot cache=runtime.getSessionCacheSnapshot();
// runtime.setSessionCacheRamCap(0); // disable and evict unpinned entries
```

The setter and snapshot are thread-safe. Changes apply to already-loaded and future
engines. The allowance is independent of `setReadyRamBudget` (Ready-model weights,
whose zero means automatic); no RAM allowance is selected automatically. Server
callers configure [`session_cache_ram_mb`](server.md#shared-host-session-cache).
This cache is separate from `CacheManager`'s TTL completion-response cache.

With `cache_prompt` unset or true, both embedded and HTTP requests prefer a usable
[named entry](#named-prompt-cache-affinity) when supplied. Otherwise they compare
compatible idle resident sequences and host entries by the longest
**actually restorable** prefix within the soft-protection destination policy.
A resident wins a tie. With caching off, resident continuation/empty/oldest
selection still operates within that policy. Host lookup verifies token
identity, including incomplete 64-token chunks; chunk hashes only accelerate lookup.
Every reuse leaves at least one prompt token to decode for fresh logits. No extra
execution slots or client session IDs are needed: callers send the conversation's
rendered history as usual. `cache_prompt:false` bypasses resident and host reuse;
its assignment may still admit the outgoing eligible session.

Completed-session admission happens before replacement, partial resident truncation,
and embeddings' exclusive all-sequence clear. Only successful completed text records are eligible;
they include generated tokens actually decoded into KV, excluding the last emitted
token if it was not decoded. Confirmed prefixes retained after cancellation or a
safe error remain eligible for resident reuse only; they cannot enter this host
cache as completed sessions. Unfinished jobs cannot publish completed records.
Separately, successful prefill can publish an exact nonterminal portable boundary
while the source is still busy. That immutable entry remains eligible if a later
suffix fails or the source is overwritten. Multimodal requests retain
resident image reuse but image-derived records never enter this host cache.

Portable capture stops prefill after exactly N verified prompt tokens and saves
complete state before decoding the suffix. Hybrid entries include attention KV
through `[0,N)` and recurrent state at N. Coincident endpoints coalesce, and an
identical compatible entry is detected before splitting or serialization.
Existing cheap per-slot partial rollback checkpoints remain independent; portable
attention capture also works when periodic checkpointing is disabled. All
entries compete with completed sessions under the same cap and LRU policy.

Entries bundle full host target attention/recurrent/SWA state, full draft state,
MTP carry-over state where applicable, completed token record, prior prompt boundary,
ordered LoRA identities/scales and useful existing rollback checkpoints. N-gram
proposer state is rebuilt from the next prompt; shared prediction tables remain
advisory and target-verified. Full snapshots use pinned llama.cpp b12977's host sequence
API without `PARTIAL_ONLY` or `ON_DEVICE`; rollback checkpoints retain their distinct
partial format. A final recurrent state is usable for an earlier prefix only if its
rollback range or an existing anchor reaches it. Portable boundary entries instead
save the state at that exact endpoint, without copying partial rollback anchors.
Identical/shorter prompts must select an earlier usable endpoint or prefill safely.
Snapshot endpoints at or beyond the usable limit do not by themselves establish a
hit. Attention may truncate compatible full state where its memory supports it.

The engine generation fixes loaded model/context and target/speculative
configuration; effective ordered LoRA identities and scales must also match.
Token IDs, rather than semantic similarity, bound reuse when tools, guidelines,
templates or rendering options change. Published entries can serve another idle
destination even while their original source is busy; active sequences are never
chosen as resident candidates or destinations.

Executed speculative coverage includes attention with independent separate-draft
contexts, hybrid MTP with complete draft/carry-over state, and all five n-gram
proposers reinitialized from the incoming prompt. Target-only hybrid works too.
Hybrid configurations unable to reject speculative cells disable unsupported
separate-draft/ngram speculation before inference and use target-only boundaries.
This fallback is explicit; target state alone does not imply restored draft state.
Separate-draft evidence uses compatible same-weight independent contexts, not a
distinct-model performance result. See the [coverage map](portable-prefix-regression-matrix.md).

Restoration operates only on the selected idle target/draft sequence IDs under the
engine thread's inference mutex. Other active sequences and their checkpoints remain
valid. Incompatible LoRA identities/scales, missing anchors, insufficient allowance
and serialization errors fall back safely. A failed target/draft/checkpoint restore
clears that destination and all its reuse bookkeeping before retrying another
candidate or prefilling cold. Only successful restoration counts as a hit;
`SlotJob::cachedCells`, cached-prompt telemetry and HTTP `timings.cache_n` report
actual reused cells.

**Byte and temporary-allocation contract.** LRU recency advances on admission and
successful host use. The cap charges exact owned C++ allocation sizes: entry
metadata (including affinity order, successful-use time, resident-order summary
and exact key bytes), full target/draft/drafter payloads, rollback descriptors/blobs, tokens,
adapter arrays and chunk index. Arrays have no spare capacity and the intrusive
LRU needs no separately allocated node/index. Oversized entries are skipped.
Reservation precedes full payload allocation; serialization writes directly into
the reserved payload and restoration pins it without copying a full snapshot.
Adapter lookup arrays, MTP serialization/verification rows (at most two), and
materialized restore token/adapter/checkpoint buffers reserve workspace first.
Those buffers become ordinary resident slot storage when restoration publishes.

`retainedBytes + reservedBytes` stays within the cap unless a live cap reduction
leaves already-charged pins/reservations above the new limit. Unpinned entries are
evicted immediately; no new admission increases that excess, pending commits that
cannot fit are discarded, and charges disappear as their holders release them.
Invalidated pinned entries remain charged until released. This cap bounds
cache-owned storage, not process RSS: allocator bookkeeping/alignment, fixed
cache/control/generation objects, resident engine state, model/device allocations,
and llama.cpp's context-bounded sequence metadata/backend transfer scratch are
outside it. See [allocation details](session-cache-plumbing.md#allocation-bound).

**Diagnostics and lifetime.** `getSessionCacheSnapshot()` copies these fields:

| Field | Meaning |
|---|---|
| `capBytes`, `retainedBytes`, `reservedBytes` | Explicit allowance, retained payloads (including retired pins), and in-flight allocation/workspace charges |
| `peakOwnedBytes`, `entries` | High-water retained + reserved bytes; currently searchable entries |
| `hits`, `misses` | Confirmed host restorations; lookups with no eligible candidate (off bypasses lookup) |
| `evictions` | Capacity/LRU removals, excluding invalidation and failed entries |
| `saveFailures`, `restoreFailures` | Save/restore errors; ordinary budget rejection is not a save error |
| `saves`, `portableSaves` | Newly committed entries; subset captured at message/system endpoints |
| `savedBytes`, `restoredBytes` | Cumulative charged owned bytes committed; payload bytes of confirmed restored snapshots, including saved anchors |
| `saveAttempts`, `restoreAttempts`, `saveMs`, `restoreMs` | Serializer/restore invocations and cumulative elapsed worker time, including rejected or failed attempts |
| `boundaryStops`, `boundaryMs` | Successful prefill endpoints visited; planning/endpoint time including nested save time |

Info restore logs identify capture reason, historical source slot, saved and
actual restored endpoint, destination slot and payload bytes. Debug save logs
include owned/payload bytes and elapsed time. A source identifier does not imply
its KV still exists. Hits and request reuse are confirmed only after successful
restoration and admission; cancellation before start reports no reuse.
`InferenceStats::cachedPromptTokens`, HTTP `timings.cache_n` and
`usage.prompt_tokens_details.cached_tokens` report actual reuse;
`timings.prompt_n` counts full prompt tokens minus reused tokens.
`usage.prompt_tokens` includes both. Resident reuse does not count as a host hit.

Existing prompt timing excludes preparation and incoming restoration.
Measure end-to-end TTFT externally to include these costs. `boundaryMs` includes
`saveMs` and must not be added to it; `restoredBytes` describes saved payload
size, not measured backend transfer volume. Mapping preparation time is carried
in the prepared plan. Full metric definitions are in
[portable diagnostics](portable-prefix-diagnostics.md).

Counters and peak cover the shared runtime cache lifetime. Reading them or changing
the cap does not reset them; unload, Ready and shutdown invalidate entries without
resetting counters or the configured allowance. Each engine/context has a unique
generation. Stop joins its worker and invalidates entries/reservations before freeing
contexts or adapters. Unload, eviction, reload, Ready transition, backend reset and
shutdown release old-generation state; Ready promotion starts a fresh generation.
`ArbiterAI::shutdown()` stops the scheduler before runtime shutdown; applications must
stop submitting work before shutdown. Testing `ModelRuntime::reset()` replaces the
cache with an empty zero-cap instance, clearing counters too. A new process starts
empty and off. No snapshots persist to disk or survive model/context replacement.

Tests, assertion-level falsification recipes, fixture skips and the observed 16K-token
Vulkan benchmark are indexed in the [feature review](session-cache-review.md).
The benchmark measured 16,391 reused cells with a 512 MiB allowance; full snapshots
and recurrent/draft anchors can be substantial, so choose an allowance from measured
bytes for the intended models. No universal bytes/token or restore-latency promise
is implied. [Benchmark replay and metric boundaries](session-cache-benchmark.md)
include save cost, peak cache-owned bytes and host-quietness limitations.
The [portable-prefix review](portable-prefix-review.md) indexes the delivered
message-boundary contract, per-test falsification evidence, executed attention/
hybrid/speculative results and full-size long-system/marked-guidelines
[measurements and reproduction](portable-prefix-benchmark-results.md).

#### LoRA adapters

A model's `lora_adapters` (`ModelInfo::loraAdapters`, `LoraAdapterConfig`) belong to the base model: every
variant downloads them after its own files (`ModelInfo::downloadFiles` / `expectedBytes` /
`expectedDownloadBytes`, which add them to the variant's, and the storage entry's `additionalFiles`).
`loadLlamaModel` initialises each on the model (`llama_adapter_lora_init`) after the projector; one that fails
fails the load (`FileNotFound` or `FileCorrupt`). `LoadedModel::loraAdapters` (`LoadedLora`: name, path,
current scale, the `llama_adapter_lora *`, freed with the model) keeps them in the config's order; their index is
the `id` of a request's `lora` field and of `GET`/`POST /api/models/:name/lora`.

- **Scales.** `getLoraAdapters(model)` returns them with their current scales; `setLoraScales(model, list)`
  changes those live (until the model unloads). `resolveLoraScales(loras, list)` turns a `[{id, scale}]` list
  into one scale per adapter, 0 for those it leaves out, as llama-server; `loraSet(loras, scales)` keeps the
  non-zero ones as the `LoraSet` (adapters and scales) of a `SlotJob`.
- **Per request.** `Llama::prepareGeneration` takes the request's `lora` (`CompletionRequest::lora`, copied by
  `ChatClient` and part of the response cache key) or the model's current scales, and sets the job's `LoraSet`;
  the engine applies it per step (above). An unknown id is `InvalidRequest`.

#### Speculative decoding (`LlamaSpeculative`)

[`LlamaSpeculative`](../src/arbiterAI/llamaSpeculative.h) wraps llama-common's `common_speculative` (and its
`common_sampler_sample_and_accept_n` through `LlamaSampler::sampleAndAccept`); it is the only code that includes
`<speculative.h>`. `ModelRuntime` creates it with the context when `runtime_options.speculative.types` turn
speculation on (`LlamaSpeculative::create`), and the `SlotEngine` owns it. `common_speculative` keeps the draft
state of each sequence, so every slot speculates on its own.

- **Load.** `draft`: `resolveDraftModel` finds `speculative.draft_model` (a llama config; `draft_variant`, else its
  best variant), `downloadMissingFiles` fetches it with the model, `calculateModelFit(..., companionVramMb,
  companionVramPer1kContextMb)` adds its `min_vram_mb` (at the model's base context) and its per-1K KV cost per
  slot, and `loadLlamaModel` loads it on the model's devices with `draft_n_gpu_layers`, after it has read the
  model's device allocations from the load log;
  `draftVocabCompatible` (`common_speculative_are_compatible`) false fails the load with
  `LoadFailureReason::DraftVocabMismatch`. `mtp`: `ggufHasMtpLayers` (`common_speculative_types_from_gguf`, else
  `<arch>.nextn_predict_layers`, for a split GGUF whose first file lacks the MTP tensors) false fails it with
  `UnsupportedOption` before the weights load; otherwise the model loads with `load_mtp` and the drafter gets a
  `LLAMA_CONTEXT_TYPE_MTP` context (`ctx_other` = the model's). On a hybrid model the model's context keeps
  `n_rs_seq` = `speculativeRollbackCells(options)`, and `maxDraft()` is that. A context that cannot drop a
  rejected draft's cells (`common_context_can_seq_rm`) gets no speculation, with a warning.
- **A step.** Within the step's LoRA set, `draftSlots` asks a draft of each generating slot that speculates
  (`request`: at most the room left in its context and `max_tokens`, its share of `n_batch`, `maxDraft()` and
  the job's `draftMax`), drafts them at once (`draft`) and drops drafts shorter than the job's `draftMin`.
  The batch puts the speculating slots'
  tokens first (MTP reads the model's hidden state by batch index): the pending token and the draft, each with
  an output. After the decode, `verifyDraft` samples them (`sampleAndAccept`), keeps the accepted prefix and the
  model's next token, reports `accept`, and removes the rejected cells (`removeCells`, mirrored on the draft
  context). The draft context decodes every token the model does (`add` / `process`).
- **Counts.** `SlotJob::draftTokens` / `acceptedTokens` reach `Usage::draft_tokens` / `draft_accepted_tokens`,
  `InferenceJob::draftTokens` / `draftAcceptedTokens` (the server's `usage` and `timings.draft_n` /
  `draft_n_accepted`) and `InferenceStats::draftTokens` / `draftAcceptedTokens` (`/api/stats/history`, the
  dashboard's Accepted column); the log line `slot N: speculative decoding kept K of D drafted tokens` ends each
  request.
- Images are not speculated. Tests: `LlamaSpeculativeTest.*` (lossless at `temperature: 0` per type, the failure
  reasons, the counts, request bounds, four slots, json_schema) and the opt-in measurement
  `BenchGenerationSpeedWithAndWithoutSpeculation` (`SPECULATIVE_BENCH=all` or a list of types), with
  `NOTHINK_MODEL_PATH`, `THINK_MODEL_PATH` + `DRAFT_TARGET_MODEL_PATH` and `MTP_MODEL_PATH`.

#### Sampling (`LlamaSampler`)

Every generation samples through
[`LlamaSampler`](../src/arbiterAI/llamaSampler.h), which wraps llama-common's `common_sampler`
(`common_sampler_init` / `_sample` / `_accept`), the sampler llama-server uses. It is the only code that includes
`<sampling.h>`; its header forward-declares `common_sampler`. Prompt tokens are accepted as not generated, sampled
and injected tokens as generated. Linking `libllama-common.a` needs the build-info symbols upstream compiles into
an OBJECT library and never archives; [`llamaBuildInfo.cpp`](../src/arbiterAI/llamaBuildInfo.cpp) defines them in
`arbiterai_llama_buildinfo`, linked after llama-common.

Each field of a request is resolved by `withSamplingDefaults(request, activeOptions, ggufSamplingDefaults(model))`,
highest first:

1. the request's field;
2. the loaded model's `runtime_options.sampling` (`LoadedModel::activeOptions`: the model config merged with the
   load call's; live, so a load call on a loaded model changes it);
3. the GGUF's `general.sampling.*` values (`llama_model_meta_key` `LLAMA_MODEL_META_KEY_SAMPLING_*`: temp, top_k,
   top_p, min_p, xtc_probability, xtc_threshold, penalty_repeat, penalty_last_n, mirostat, mirostat_tau,
   mirostat_eta, and the `;`-separated sequence);
4. llama.cpp's default (`common_params_sampling`); an unset temperature samples at 0.8.

The `sampling` group of the option registry (`SamplingGroup` in `runtimeOptions.h`) declares the per-model fields
once, by the request's names, with llama.cpp's defaults: the schema, the catalog (`"group": "sampling"`) and the
dashboard's Config tab come from it, and `LlamaSamplingDefaultsTest.RegistryDefaultsAreLlamaCpps` checks the
defaults and sampler names against `common_params_sampling`. `logit_bias` keys outside the vocabulary are ignored
with a warning; `ignore_eos` adds a -inf bias on every end-of-generation token. A generation sets
`Llama::lastFinishReason()` (`LlamaGeneration::finishReason()`): `"length"` when they reach `max_tokens`, `"stop"` at an end-of-generation token, a
harmony stop token or a stop sequence; `completion()` returns it and the scheduler copies it to
`InferenceJob::finishReason`.

#### Optional native Loom provider

`ARBITERAI_ENABLE_LOOM` defaults to OFF. Its private adapter is prepared
separately from vcpkg, using pinned HRX source and a newer native toolchain;
ArbiterAI and installed consumers remain C++17. Normal builds do not fetch
Loom dependencies or model assets. Setup, version diagnostics, installation,
notices and the private source boundary are described in
[`native/loom/README.md`](../native/loom/README.md). The provider supports native
text/streaming and ChatClient, image-conditioned chat, NPU text embeddings,
speech recognition, speech synthesis and image generation through the existing
facade. [The user guide](loom.md) provides prepared configurations and a
standalone installed-library C++17 example for every modality.

All nine required native cases pass for the pinned Ubuntu Radeon 8060S/XDNA
worker, with original package-specific quality checks and sequential residency.
The [qualification report](loom-matrix-qualification.md) records host/driver,
package/device, memory, context and tolerance evidence. The initial native text
`UNAVAILABLE` and an earlier unlocalized GPU delay remain unresolved; passing
repeats do not establish guaranteed readiness or latency. No broader package,
driver, hardware or simultaneous-residency qualification is claimed.

### Testing Provider

[`Mock`](../src/arbiterAI/providers/mock.h) provides deterministic responses via `<echo>` tags for testing. See the [Testing Guide](testing.md) for details.

### Adding a New Provider

1. Create `src/arbiterAI/providers/newProvider.h/cpp`
2. Inherit from `BaseProvider` and implement pure virtual methods
3. Register the provider name in `ArbiterAI::createProvider()`
4. Add model configurations to your config files
5. Add the provider to the schema's provider enum in `schemas/model_config.schema.json`

---

## 5. Utility Components

### `CacheManager` ([`cacheManager.h`](../src/arbiterAI/cacheManager.h))

TTL-based response caching:
- Session-scope caching (per `ChatClient` when `enableCache` is set)
- Global-scope caching (via `ArbiterAI`)
- Configurable time-to-live
- Cache key generation from request content

### `CostManager` ([`costManager.h`](../src/arbiterAI/costManager.h))

Spending tracking and limits:
- Per-session and global spending limits
- Callback when limits are reached
- Cost state persistence across restarts
- Per-model cost calculation based on `Pricing`

### `ModelDownloader` ([`modelDownloader.h`](../src/arbiterAI/modelDownloader.h))

Async model downloading:
- Progress callback support
- Resume interrupted downloads
- SHA256 file verification via `FileVerifier`
- GitHub API integration for config downloads
- Asynchronous downloading via `std::future`

### `ConfigDownloader` ([`configDownloader.h`](../src/arbiterAI/configDownloader.h))

Remote configuration fetching via libgit2:

- Clone/fetch and select a branch, tag or commit in a standalone cache
- Read-only fallback for submodule/worktree checkouts whose `.git` is a regular file,
  checked before initialization sync and before every refresh (including the interval check)
- `FallbackToCache` when cached JSON exists; `NotInitialized` for a gitfile checkout without it
- `openCached(path)` reads existing JSON without Git work or directory creation and disables
  later refreshes, even after earlier synchronization

### `FileVerifier` ([`fileVerifier.h`](../src/arbiterAI/fileVerifier.h))

SHA256 file verification:
- Interface `IFileVerifier` for testability
- `FileVerifier` implementation using PicoSHA2

### `ModelManager` ([`modelManager.h`](../src/arbiterAI/modelManager.h))

Model configuration management:
- JSON config loading with schema validation
- Layered configuration (remote, local, override)
- Model lookup by name or provider
- Ranking-based model ordering

---

## 6. Usage Patterns

### Basic Completion (via ChatClient)

```cpp
#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/chatClient.h"

auto &ai = arbiterAI::ArbiterAI::instance();
ai.initialize({"config/"});

arbiterAI::ChatConfig config;
config.model = "gpt-4";
config.temperature = 0.7;

auto client = ai.createChatClient(config);

arbiterAI::CompletionRequest request;
request.messages = {{"user", "Hello!"}};

arbiterAI::CompletionResponse response;
client->completion(request, response);
// response.text contains the reply
// Message is automatically added to history
```

### Streaming

```cpp
auto callback = [](const std::string &chunk, bool done) {
    std::cout << chunk;
    if (done) std::cout << std::endl;
};

client->streamingCompletion(request, callback);
```

### Warm a Local Text Prompt

Set `CompletionRequest::max_tokens=0` explicitly on a configured local llama.cpp text model. The ordinary
completion, streaming and local batch paths render and look up/prefill the full prompt, retaining usable
inference state in a resident slot before reporting success. They do not sample or generate content,
reasoning, tool calls or speculative reply tokens. Template validation and context limits still apply;
tools, reasoning settings and generation-prefix inputs are preserved, including for Harmony. Unset and
positive limits keep their normal generation behavior.

```cpp
arbiterAI::CompletionRequest warm;
warm.model="your-local-model";
warm.messages={{"user", "Explain this function: ..."}};
warm.max_tokens=0;

arbiterAI::CompletionResponse warmed;
arbiterAI::ErrorCode status=ai.completion(warm, warmed);
if(status==arbiterAI::ErrorCode::Success)
{
    // warmed.text, reasoningContent and toolCalls are empty; finishReason is "length".
    // usage counts the full rendered prompt and zero completion tokens.
    arbiterAI::CompletionRequest generate=warm;
    generate.max_tokens=128;
    arbiterAI::CompletionResponse reply;
    status=ai.completion(generate, reply);
}
```

`ArbiterAI::streamingCompletion` emits no generated chunks for successful warming; its returned
`ErrorCode` indicates completion. `ChatClient::streamingCompletion` additionally signals its usual
`callback("", true)` on success. Local batch successes retain model, provider, usage and `"length"`
finish metadata even though `text` is empty. Batch failures use the existing empty/default result
convention; empty text alone is insufficient to identify failure.

For `ChatClient`, use a per-request override while keeping the positive session default:

```cpp
arbiterAI::ChatConfig localConfig;
localConfig.model="your-local-model";
localConfig.maxTokens=128;
auto localClient=ai.createChatClient(localConfig);

arbiterAI::CompletionRequest next;
next.messages={{"user", "Explain this function: ..."}};
next.max_tokens=0;
arbiterAI::CompletionResponse warmReply;
arbiterAI::ErrorCode warmStatus=localClient->completion(next, warmReply);
if(warmStatus==arbiterAI::ErrorCode::Success)
{
    // Do other preparation here, then submit the same new message once.
    next.max_tokens.reset(); // Use the unchanged positive session default.
    arbiterAI::CompletionResponse reply;
    localClient->completion(next, reply);
}
```

The warmed request includes current history plus the supplied messages and tools, using the same
request-building rules as generation. Both completion modes leave history unchanged after warm
success or failure, so resubmit new messages with the real request rather than adding them separately.
`ChatConfig::maxTokens` remains a positive session default, and `setMaxTokens(0)` remains invalid.
Successful blocking warming contributes actual prompt usage to session statistics.

Negative explicit limits, and zero on unsupported providers, return `ErrorCode::InvalidRequest` before
provider dispatch or response-cache lookup. Unsupported batch entries are rejected individually under
the existing result convention. No zero request is forwarded to a cloud provider for interpretation.
Other validation, cancellation, timeout and unload errors retain their ordinary lifecycle and never
acknowledge successful warming.

Facade, local batch and session warming bypass completion-response cache reads and writes, including
old empty entries. `CacheManager` stores completed responses; warming instead establishes reusable
model inference state. Loading a model, tokenizing a prompt or retrieving a response is insufficient.
Ordinary generating requests retain their existing response-cache behavior.

Reuse requires compatible resident state and a compatible rendered token prefix: keep the model variant,
adapter set, message order, tools, template/reasoning settings and generation-prefix inputs consistent.
Local `cache_prompt` defaults to enabled; `false` forces cold prefill for that request. A changed prefix
may reuse its compatible shared portion. Tail re-decode and hybrid/recurrent checkpoint rollback can
leave tokens to process even after a successful warm. HTTP `timings.cache_n` measures reused tokens and
`prompt_n` the remainder; neither a full-prompt cache hit nor a zero-work generation start is promised.

Submission timing is caller controlled. Warming consumes the normal queue and inference capacity and
uses the normal scheduling policy. Set `priority=10` explicitly for background warming; absence remains
effective 0, and warming is never classified as background automatically. Priority does not reserve admission.
A completed warm releases its slot; it does not pin or reserve it. Retention is best effort in resident
slots and the opt-in shared host cache; a [supplied key](#named-prompt-cache-affinity) adds soft preference.
Displacement, budget pressure, unload and restart can discard state, after which generation correctly
falls back to cold prefill. There is no durable checkpoint or disk-persistence guarantee. The initial
contract covers text requests; it does not promise image/multimodal retention.

See [the HTTP warming contract](server.md#31-openai-compatible-endpoints) for `max_completion_tokens`,
stream metadata, optional usage, `[DONE]` and HTTP errors.

### Tool Calling

```cpp
arbiterAI::ToolDefinition tool;
tool.name = "get_weather";
tool.description = "Get current weather";
tool.parameters = {{"location", "string", "City name", true, {}}};

client->setTools({tool});

// After completion, check for tool calls:
if (!response.toolCalls.empty())
{
    for (const auto &call : response.toolCalls)
    {
        std::string result = executeMyTool(call.name, call.arguments);
        client->addToolResult(call.id, result);
    }
    // Continue the conversation
    arbiterAI::CompletionRequest followUp;
    client->completion(followUp, response);
}
```

### Stateless Convenience

```cpp
arbiterAI::CompletionRequest request;
request.model = "gpt-4";
request.messages = {{"user", "Quick question"}};

arbiterAI::CompletionResponse response;
ai.completion(request, response);
```

---

## 7. Configuration

### Model Configuration Files

Models are defined in JSON files validated against [`schemas/model_config.schema.json`](../schemas/model_config.schema.json). See [`examples/config/models/cloud_models.json`](../examples/config/models/cloud_models.json) for cloud provider entries and [`examples/config/models/mock_models.json`](../examples/config/models/mock_models.json) for offline test models.

The mock and HTTP proxy examples both initialize with `{"examples/config"}`:
local config directories contain `models/*.json`. Build with `./build.sh` inside
the container, then run `./build/linux_x64_debug/arbiterAI-mock --offline` from the
repository root for deterministic echo and streaming without config sync.
`arbiterAI-proxy` is an HTTP proxy example; see [examples/README.md](../examples/README.md)
for its run instructions.

The schema is embedded in the library at build time. Each model entry of a config file is validated on load; an entry that does not match is skipped with a logged reason, and the rest of the file still loads. `addModelFromJson`/`updateModelFromJson` refuse an entry that does not match. The schema's `runtime_options` section must equal what the option registry generates (`runtimeOptionsSchema()` in `src/arbiterAI/runtimeOptions.cpp`); `ModelConfigSchemaTest.SchemaRuntimeOptionsMatchRegistry` fails with the expected section when they differ. Every config in `arbiterAI_config/configs/defaults/models` must validate (`ModelConfigSchemaTest.EveryDefaultConfigValidates`), as must all model configs recursively under `examples/` (`ModelConfigSchemaTest.EveryExampleConfigValidates`).

### Selecting the Configuration Source

Existing initialize calls retain synchronization enabled with URL
`https://github.com/caseymcc/arbiterAI_config.git`, version `main`, and cache
`cwd/arbiterAI_config`. `RemoteConfigOptions` separates this source from the
additional local `configPaths`:

```cpp
arbiterAI::RemoteConfigOptions source;
source.enabled=false;
source.localPath="/data/config-cache";
arbiterAI::ArbiterAI::instance().initialize({"/data/local-config"}, source);

// Equivalent ModelManager entry point; the second argument is an override directory.
arbiterAI::ModelManager::instance().initialize({"/data/local-config"}, {}, source);
```

The cache layout is `<localPath>/configs/defaults/{models,backends}/`. An empty
`localPath` resolves to the current working directory's `arbiterAI_config` at
initialization; explicit relative and absolute paths retain their usual meaning.
`url` and `version` select the remote and branch/tag/commit when synchronization
is enabled. `ModelManager::setRemoteConfigOptions(source)` selects options for
later initialization, including calls through the original signatures.

Synchronization requires both the existing manager sync control and
`source.enabled`. `setConfigSync(false)` always wins over an enabled source.
`setDefaultConfigSync(false)` and `setDefaultRemoteConfigOptions(source)` set
defaults for subsequently constructed managers, including after `reset()`;
they do not replace the current instance's settings. Reinitialization retains
the instance's selected source until it is changed.

A disabled source reads an existing selected cache without cloning, fetching,
checking out or creating directories. This also disables later downloader
refreshes. For entirely local input, select an absent cache and supply local
config paths. Server `--self-test` enforces the same read-only behavior even if
the JSON source is enabled.

A selected checkout with a regular-file `.git` (a submodule or linked worktree)
is always read-only, even with synchronization enabled. Initialization and
refresh skip Git intentionally and load existing cached JSON. HEAD, dirty
tracked files, index and refs remain untouched. Standalone caches with a `.git`
directory retain normal clone/update/version selection and forced checkout
repair; keep edits in explicit local config paths.

### Local Paths and Loading Order

Each caller-supplied config directory can contain `models/*.json`,
`backends/gpu_backends.json`, and `connections.json`. Model definitions load
additively: selected cache first, then `configPaths` in caller order, then the
ModelManager override directory. A later definition of the same model wins.
Do not rely on order among JSON files within one directory. `ArbiterAI` continues
loading connection settings from the paths supplied by its caller.

GPU rules load from the selected cache first. Each valid local
`backends/gpu_backends.json` replaces the **whole** rule set in caller path order;
rules are not merged across files. An empty valid array clears the rules.
Every initialize clears prior rules before loading, so removing a source cannot
leave stale rules behind.

### Isolated Test Configuration

`tests/main.cpp` installs `configTestSupport` before running Google Test. Every
case gets an owned temporary root, disabled sync defaults and an absent selected
cache; reset and library entry points inherit these settings. Death-test child
processes install their own defaults too. Tests keep their original cwd, allowing
explicit relative and absolute path coverage.

Use `test::configPath()` for generated model/config fixtures and
`test::emptyLocalConfig()` for an empty local input. Ordinary tests define their
own models. `test::copiedPinnedDefaults()` copies pinned defaults into an isolated
fixture with read-only files for tests that intentionally check those defaults.
Never sync or write the source submodule. Downloader sync tests use unique owned
local Git remotes and real commits; the suite requires no GitHub access.

Run from the repository root:

```sh
./runDocker.sh ./build.sh
./runDocker.sh ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigDownloaderTest.*:OwnedLayouts/ConfigDownloaderGitfileTest.*:RemoteConfigTest.*:ModelManager*:ConfigIsolationTest.*:OwnedPaths/ExplicitConfigPathTest.*'
./runDocker.sh ./build/linux_x64_debug/arbiterai_tests
```

Inside a master-mind project container, omit `./runDocker.sh` and follow the
active skill's GPU/build lock requirements. Optional inference tests skip when
their model files are unavailable. See
[configuration checkout evidence](config-checkout-test-evidence.md) for named
falsification recipes, offline validation and before/after Git checks.

### Environment Variables

| Variable | Description |
|----------|-------------|
| `OPENAI_API_KEY` | OpenAI API key |
| `ANTHROPIC_API_KEY` | Anthropic API key |
| `DEEPSEEK_API_KEY` | DeepSeek API key |
| `OPENROUTER_API_KEY` | OpenRouter API key |

### Configuration Precedence

1. **Request-level** — API key or provider override in `CompletionRequest`
2. **Session-level** — Settings in `ChatConfig`
3. **File-level** — Model config JSON files
4. **Environment** — Environment variables for API keys

---

## Further Reading

- [Project Overview](project.md) — Goals, features, and third-party libraries
- [Testing Guide](testing.md) — Mock provider and testing strategies
- [Development Process](development.md) — Build instructions and project structure
- [Local Model Management](tasks/local_model_management.md) — Planned llama.cpp expansion and standalone server
