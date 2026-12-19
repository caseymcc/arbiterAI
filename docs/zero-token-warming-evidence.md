# Zero-token warming implementation evidence (#1107)

## Step 1: public-path inventory

This commit establishes failing tests before implementing the contract. Production
code is unchanged. The new tests are deliberately red until subsequent task steps
implement validation, cache bypass and non-mutating ChatClient warming.

| Entry point | Existing behavior requiring attention |
| --- | --- |
| `ArbiterAI::completion` (`arbiterAI.cpp:263`) | Response-cache lookup precedes provider validation; every successful response is cached. |
| Both `ArbiterAI::streamingCompletion` overloads (`:334`, `:340`) | Converge before provider dispatch, without output-limit validation. |
| `ArbiterAI::batchCompletion` (`:375`) | Independent response-cache lookup/insertion; groups requests by model and uses empty text as a success heuristic. |
| `BaseProvider::batchCompletion` (`baseProvider.cpp:191`) | Inherited per-item dispatch discards `ErrorCode`; existing default/error response conventions must be retained. |
| `ChatClient::completion` (`chatClient.cpp:72`) | Builds history plus request first, then checks its session response cache; appends request messages after success. |
| `ChatClient::streamingCompletion` (`:146`) | Builds the full conversation and appends successful request messages. |
| `Llama::completion` (`llama.cpp:282`) | Loads the model, renders/tokenizes, runs the engine, then copies parsed reply and usage. No negative-limit guard. |
| `Llama::streamingCompletion` (`:373`, `:1336`) | Two-argument overload delegates to the wait-callback overload. It loads and tokenizes before entering the engine. |
| `Llama::runInference` / `runInferenceWithTokens` (`:767`, `:1299`) | Both reach public `prepareGeneration`; direct completion finishes the reply parser there and copies its result afterward. |
| `Llama::prepareGeneration` (`:1189`) | Explicit zero currently receives Harmony's positive headroom expansion (`:1201–1204`); sampler validation still applies. |
| Registered HTTP chat route (`routes.cpp:1788`) | Prefers `max_tokens` to `max_completion_tokens`; explicit variant preload occurs earlier. Local scheduler dispatch bypasses the facade. Validation must precede SSE success headers. |
| Scheduler `submit`, `handOff`, `completeHanded` (`inferenceScheduler.cpp:220`, `:549`, `:654`) | Tokenizes/loads before preparation, then finishes the parser and collects usage/finish metadata. No negative-limit rejection. |
| `SlotEngine::beginGeneration` (`slotEngine.cpp:1013`) | Already stops `maxTokens<=0` after prefill, before sampling. |
| `SlotEngine::finish` (`:1133`) | Already retains successful KV record and adapter identity, releases the slot, then invokes completion. Keep these semantics. |

`ReplyWriter::finish`, `ChatSession::result`, scheduler reply extraction, and
`Llama::rawReply` need explicit scrutiny for parser-provided content when no token
was sampled. Prompt rendering, reasoning, tools, template inputs, variant and
adapter identity must remain intact.

## Fixtures and scope of evidence

Configuration isolation is installed by the test runner via
`tests/configTestSupport.h`; real-model/HTTP initialization uses
`test::emptyLocalConfig()`. Sync is disabled. Counting providers are owned test
objects and perform no network calls. Their tests establish dispatch/cache/history
behavior, not inference-state retention.

Acquired with:

```sh
mm ref get qwen-gguf-reasoning-test
mm ref get qwen35-0.8b-vision-test
```

* Ordinary attention: `/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf`,
  Qwen2.5-1.5B-Instruct Q4_K_M, `NOTHINK_MODEL_PATH`.
* Thinking template: the same reference's `Qwen3-0.6B-Q8_0.gguf`, `THINK_MODEL_PATH`.
* Hybrid/recurrent/MTP: `/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf`,
  Qwen3.5-0.8B Q8_0, `MTP_MODEL_PATH`. Acquired for subsequent matrix tests;
  this step makes no hybrid inference claim.
* Suitable real Harmony fixture: existing `LlamaGptOssTemplateTest` uses
  `GPTOSS_MODEL_PATH`, unsloth `gpt-oss-20b-Q4_K_M.gguf`, SHA-256
  `c27536640e410032865dc68781d80a08b98f8db5e93575919af8ccc0568aeb4f`.
  Its 11.6 GB size exceeds the reference limit noted in that fixture. Reference
  searches for `gpt-oss`, `harmony`, and `gpt --old` found no reusable model.
  Acquisition and actual Harmony inference remain for the implementation matrix.

`HarmonyPreparationPreservesExplicitZeroLimit` deliberately uses the ordinary
model's real vocabulary/context with `ModelInfo::apiFormat="harmony"` to isolate
limit preparation. It renders/tokenizes and prepares, without submitting the job.
This is not evidence of successful Harmony-model warming.

The cold-cache test starts with no loaded engine and an explicitly zero-initialized
old empty response. Success must require prompt usage, a retained KV record and
an idle slot. It allows the published status snapshot to catch up (existing issue
#1068); this is not a latency assertion. This baseline instead returns from the
response cache, with zero prompt usage and no engine.

Builds and GPU test commands use `mm run --lock gpu`. Builds use `./build.sh`;
test selections invoke `./build/linux_x64_debug/arbiterai_tests` directly.
No long-lived server or production provider calls are used. HTTP uses the existing
in-process `RequestLimitsServer`/`registerRoutes` harness.

## Baseline falsification

Every new test is checked against unchanged production behavior. No temporary
production mutation is needed or retained. The assertions below are runtime
Google Test failures, not build/import/fixture/collection failures.

The per-test commands and containing-suite observations below were also posted
on task #1107. Full raw logs live under
`$MM_TASK_DIR` (`/mm/task`) for this task's next session.

### API and HTTP baseline

Containing-suite command (24 ran, 18 passed, six new tests failed; no skips):

```sh
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ArbiterAI*:CompletionRequestJson.*:ChatClient*:LlamaOutputLimitHttpTest.*'
```

```text
test: ArbiterAITest.InvalidOutputLimitsRejectBeforeCacheAndProviderDispatch
break: unchanged-baseline failure; no mutation. src/arbiterAI/arbiterAI.cpp:277 cache lookup precedes limit validation; :370/:372 streaming dispatch and :398 batch cache path are unguarded.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.InvalidOutputLimitsRejectBeforeCacheAndProviderDispatch
failed with: ai.completion expected InvalidRequest (6), actual Success (0); response.model expected not stale-response, actual stale-response. Both streaming overloads returned Success; streamCalls expected 0, actual 4. Batch exposed the seeded stale model.
also failed (same containing suite): ArbiterAITest.LocalWarmCompletionBypassesResponseCacheReadAndWrite
```

```text
test: ArbiterAITest.LocalWarmCompletionBypassesResponseCacheReadAndWrite
break: unchanged-baseline failure; no mutation. src/arbiterAI/arbiterAI.cpp:277/323 completion cache get/put; :398 batch cache lookup.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.LocalWarmCompletionBypassesResponseCacheReadAndWrite
failed with: provider->completionCalls expected 1, actual 0; response.model expected owned-local, actual stale-response; prompt_tokens expected 17, actual 0. After clearing cache, calls expected 2, actual 1 and cache entry expected absent, actual present. Batch calls expected 3, actual 1 and model remained stale-response.
also failed (same containing suite): ArbiterAITest.InvalidOutputLimitsRejectBeforeCacheAndProviderDispatch
```

```text
test: ChatClientWarmTest.ZeroOverridePreservesHistoryAndBypassesSessionCache
break: unchanged-baseline failure; no mutation. src/arbiterAI/chatClient.cpp:115 m_history.push_back(msg) executes for successful zero requests; :139 caches their responses.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientWarmTest.ZeroOverridePreservesHistoryAndBypassesSessionCache
failed with: history expected only system message, actual system plus user=new question (twice after the second warm). Last built request messages.size expected 2, actual 3.
also failed (same containing suite): ChatClientWarmTest.StreamingZeroOverridePreservesHistoryIncludingFailure; ChatClientWarmTest.InvalidLimitsRejectBeforeOwnedProviderDispatch
```

```text
test: ChatClientWarmTest.StreamingZeroOverridePreservesHistoryIncludingFailure
break: unchanged-baseline failure; no mutation. src/arbiterAI/chatClient.cpp:187 m_history.push_back(msg) executes for successful streaming zero requests.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientWarmTest.StreamingZeroOverridePreservesHistoryIncludingFailure
failed with: history expected only system message, actual system plus user=new question, including after the later error. Subsequent built request messages.size expected 2, actual 3. Completion callback count/content checks themselves passed.
also failed (same containing suite): ChatClientWarmTest.ZeroOverridePreservesHistoryAndBypassesSessionCache; ChatClientWarmTest.InvalidLimitsRejectBeforeOwnedProviderDispatch
```

```text
test: ChatClientWarmTest.InvalidLimitsRejectBeforeOwnedProviderDispatch
break: unchanged-baseline failure; no mutation. src/arbiterAI/chatClient.cpp:106 completion dispatch and :175 streaming dispatch lack limit validation.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientWarmTest.InvalidLimitsRejectBeforeOwnedProviderDispatch
failed with: completion/streaming expected InvalidRequest (6) for zero and -1 on openai, actual Success (0). completionCalls and streamCalls each expected 0, actual 2; history.empty expected true, actual false.
also failed (same containing suite): ChatClientWarmTest.ZeroOverridePreservesHistoryAndBypassesSessionCache; ChatClientWarmTest.StreamingZeroOverridePreservesHistoryIncludingFailure
```

```text
test: LlamaOutputLimitHttpTest.RejectsInvalidLimitsBeforeSseHeadersAndCloudDispatch
break: unchanged-baseline failure; no mutation. src/server/routes.cpp:1788 parses limits without rejecting them; :1956 commits SSE headers before fallback provider validation.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaOutputLimitHttpTest.RejectsInvalidLimitsBeforeSseHeadersAndCloudDispatch
failed with: HTTP status expected 400, actual 200 for both field names, both zero/-1, and both stream modes. Streaming Content-Type expected application/json, actual text/event-stream. Owned completionCalls and streamCalls each expected 0, actual 4.
also failed (same containing suite): none (the containing LlamaOutputLimitHttpTest suite has one test)
```

### Local-model baseline

Containing-suite command (10 ran, six passed, three new tests failed):

```sh
mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaProviderTest.*'
```

The existing `LlamaProviderTest.ModelSwitching` skipped because `THINK_MODEL_PATH`
was unset in this command. All three new local tests ran and failed on their
assertions, individually and in the containing suite. No other local tests failed.

```text
test: LlamaProviderTest.ColdWarmRequestCannotBeAcknowledgedByOldEmptyResponse
break: unchanged-baseline failure; no mutation. src/arbiterAI/arbiterAI.cpp:277 cachedResponse=m_cacheManager->get(request) acknowledges the old empty completion before any inference.
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaProviderTest.ColdWarmRequestCannotBeAcknowledgedByOldEmptyResponse
failed with: response.usage.prompt_tokens expected >0, actual 0; engine expected non-null, actual nullptr (tests/llamaProviderTests.cpp:143/145).
also failed (containing LlamaProviderTest suite): LlamaProviderTest.HarmonyPreparationPreservesExplicitZeroLimit; LlamaProviderTest.NegativeLimitRejectsDirectAndScheduledRequests
```

```text
test: LlamaProviderTest.HarmonyPreparationPreservesExplicitZeroLimit
break: unchanged-baseline failure; no mutation. src/arbiterAI/providers/llama.cpp:1201 if(harmonyMode) expands the explicit zero at :1203/1204.
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaProviderTest.HarmonyPreparationPreservesExplicitZeroLimit
failed with: generation->maxTokens expected 0, actual 1024 (tests/llamaProviderTests.cpp:174). Real model preparation succeeds; this is an assertion, not a fixture failure.
also failed (containing LlamaProviderTest suite): LlamaProviderTest.ColdWarmRequestCannotBeAcknowledgedByOldEmptyResponse; LlamaProviderTest.NegativeLimitRejectsDirectAndScheduledRequests
```

```text
test: LlamaProviderTest.NegativeLimitRejectsDirectAndScheduledRequests
break: unchanged-baseline failure; no mutation. src/arbiterAI/providers/llama.cpp:293 runtime.loadModel and :1200 request.max_tokens.value_or(modelInfo.maxOutputTokens) accept explicit -1; scheduler submit (inferenceScheduler.cpp:220) has no limit guard.
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaProviderTest.NegativeLimitRejectsDirectAndScheduledRequests
failed with: direct completion and both streaming signatures expected InvalidRequest (6), actual Success (0); engine expected nullptr, actual resident. Both scheduled modes expected InvalidRequest and promptTokens=0, actual Success and promptTokens=30 (tests/llamaProviderTests.cpp:186-204).
also failed (containing LlamaProviderTest suite): LlamaProviderTest.ColdWarmRequestCannotBeAcknowledgedByOldEmptyResponse; LlamaProviderTest.HarmonyPreparationPreservesExplicitZeroLimit
```

### Runtime settings, counts and remaining validation

The backend was Vulkan GPU 0, AMD Radeon Graphics (RADV GFX1151). Ordinary model
variant was Q4_K_M, runtime options `{}`, `n_gpu_layers=99`, `n_batch=2048`,
`n_ubatch=512`, `n_threads=32`, `n_threads_batch=32`, `flash_attn=auto`,
`type_k=f16`, `type_v=f16`, `n_seq_max=1`, `kv_unified=false`. Speculation was
not configured and no checkpoint settings were overridden. Harmony preparation
explicitly loaded context 512. The negative-limit baseline loaded context 32768.
The scheduler test used `initialize({})` (CPU-named accelerator queue serving the
same Vulkan-offloaded context).

Observed baseline counts:

* Valid cold zero with a seeded empty response: reported prompt=0, completion=0,
  engine absent, no prefill/retention/reuse proof (the intended failure).
* Harmony zero preparation: effective maximum=1024 instead of zero; no job was
  submitted and no generation was allowed to run.
* Invalid explicit -1: direct call actually prefills 30 tokens and completes with
  zero output; following streaming and scheduler calls log 29/30 prefix reuse.
  Both scheduler jobs report promptTokens=30. These counts demonstrate incorrect
  acceptance of negative limits, not successful public warming.

`mm run --lock gpu -- ./build.sh` completed successfully on the final test sources.
The affected selections ran 34 tests total: 24 passed, nine new tests failed as
intended, one existing model-switch case skipped. All nine new test names were
also run alone and failed. No new test lacks failure evidence. Production working
and staged diffs were checked and contain no mutation or implementation changes.
Full build/test validation after implementation is still required in step 7.

Remaining steps must implement the contract, add focused coverage for remaining
acceptance cases, and prove real successful cold prefill/retention/reuse. Actual
Harmony, hybrid/checkpoint, speculation on/off, compatibility, HTTP usage/alias
precedence and lifecycle matrices have not been run in this characterization
step. Acquiring the model files or the passing existing tests is not warming
proof. Do not treat the baseline observations above as those acceptance results.

Separate issue #1113 records uninitialized default `Usage` counters discovered
while seeding fixtures. Seeded responses here explicitly use `{}`; no unrelated
library change was made.
