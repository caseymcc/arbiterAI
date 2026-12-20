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

## Step 2 validation and no-output implementation

```text
test: ArbiterAITest.DirectUnsupportedProvidersRejectLimitsBeforeAuthenticationOrLoading
break: unchanged-baseline failure; no mutation. src/arbiterAI/providers/openai.cpp:130 (getApiKey before validation); anthropic.cpp:103, deepseek.cpp:16, openrouter.cpp:98 likewise; mock.cpp:23 enters generation. baseProvider.cpp:204 dispatches unvalidated inherited batch items.
command: env -u OPENAI_API_KEY -u ANTHROPIC_API_KEY -u DEEPSEEK_API_KEY -u OPENROUTER_API_KEY ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.DirectUnsupportedProvidersRejectLimitsBeforeAuthenticationOrLoading
failed with: cloud completion and both streaming signatures expected InvalidRequest (6), actual ApiKeyNotFound (1), for zero and -1. Mock returned Success (0); chunks expected 0, actual 6; batch model/text empty expected true, actual false.
also failed (command with --gtest_filter=ArbiterAITest.* under the same env): ArbiterAITest.InvalidOutputLimitsRejectBeforeCacheAndProviderDispatch; ArbiterAITest.LocalWarmCompletionBypassesResponseCacheReadAndWrite.
ONNX GenAI is compile-disabled on this build; its conditional branch is unexecuted and supplies no runtime evidence. Auth variables removed in the runner; no live provider/network request was made. Other optional non-text providers already return NotImplemented without dispatch and are unchanged.
```

```text
test: LlamaProviderTest.ZeroGenerationDoesNotFlushParserBufferedReply
break: unchanged-baseline failure; no mutation. src/arbiterAI/providers/llama.cpp:1180 m_state->writer.finish() unconditionally finalizes the zero-token reply, releasing parser-held text.
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaProviderTest.ZeroGenerationDoesNotFlushParserBufferedReply
failed with: deltas.empty() expected true, actual false; session->result().content.empty() expected true, actual false (tests/llamaProviderTests.cpp:234-235). Session feed deliberately holds partial stop string "held"; no engine job or sample is run by this narrow parser-finalization test.
also failed (command replacing selector with LlamaProviderTest.*): LlamaProviderTest.ColdWarmRequestCannotBeAcknowledgedByOldEmptyResponse; LlamaProviderTest.HarmonyPreparationPreservesExplicitZeroLimit; LlamaProviderTest.NegativeLimitRejectsDirectAndScheduledRequests. Six existing tests passed; existing ModelSwitching skipped because THINK_MODEL_PATH unset.
Model/reference: qwen-gguf-reasoning-test, Qwen2.5-1.5B-Instruct Q4_K_M, context512, runtime_options {}, ngl99, Vulkan0 RADV GFX1151, one slot; no speculation or checkpoint overrides. Preparation/parser evidence only, no prefill/reuse claim.
```

```text
test: ArbiterAITest.InheritedBatchRejectsInvalidLimitsBeforeDispatch
break: src/arbiterAI/providers/baseProvider.cpp:202 `if(modelInfo && validCompletionOutputLimit(req, modelInfo->provider))` -> `if(modelInfo)`.
command: env -u OPENAI_API_KEY -u ANTHROPIC_API_KEY -u DEEPSEEK_API_KEY -u OPENROUTER_API_KEY ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.InheritedBatchRejectsInvalidLimitsBeforeDispatch
failed with: provider.completionCalls expected 0, actual 1 for zero, 2 after -1. batch.front().model.empty() expected true, actual false for both limits (tests/arbiterAITests.cpp:127-128).
also failed (same env command with --gtest_filter=ArbiterAITest.*): ArbiterAITest.LocalWarmCompletionBypassesResponseCacheReadAndWrite, which was already red awaiting step 3. Three other tests passed. The mutation introduced only the named batch-counter failure.
restore: byte-for-byte saved /mm/task/step2-baseProvider.before-mutation.cpp restored; working and staged diffs inspected, no mutation retained. Fixed rebuild/rerun follows.
```

Step 2 keeps the slot engine unchanged. `CompletionRequest::max_tokens` already
carries explicitness as `optional<int>`; the shared validator accepts omitted or
positive limits and accepts zero only for provider `llama`. The facade, session,
inherited batch, HTTP and scheduler validate before response-cache/provider or
queue dispatch. HTTP keeps `max_tokens` precedence over the alias and validates
before requested variant loading or SSE headers. Direct cloud/Mock/ONNX text
entry points reject invalid limits before authentication/loading. Inherited batch
uses its existing empty-result convention for invalid/failed items and retains
metadata for successful empty replies. Harmony's headroom expansion excludes
only explicit zero. Warm completion skips parser finalization and reply extraction;
rendering, reasoning configuration, tools, adapters and the engine are unchanged.
Cache bypass and history mutation fixes remain for steps 3 and 4.

### Restored/fixed validation

The three tests added in this step were each rerun alone and passed after the
restored build. The direct and inherited-batch exact commands above were reused;
the parser exact command above was reused under the GPU lock. The inherited batch
source was byte-compared to its pre-mutation copy after the final affected run;
working and staged diffs were inspected. No mutation remains. No added/changed
test lacks falsification evidence.

Final build command (passed, including server, library, tests and dashboard targets):

```sh
mm run --lock gpu -- ./build.sh
```

Affected suites command:

```sh
mm run --lock gpu -- env -u OPENAI_API_KEY -u ANTHROPIC_API_KEY -u DEEPSEEK_API_KEY -u OPENROUTER_API_KEY NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ArbiterAITest.*:ChatClient*.*:ProviderTest.*:MockProviderTest.*:InferenceScheduler*.*:TokenChannelTest.*:InferenceJobTest.*:ChatFormatTest.*:LocalChatCompletionUsageTest.*:ChatRequest*.*:LlamaProviderTest.*:LlamaOutputLimitHttpTest.*' --gtest_output=xml:/mm/task/step2-affected.xml
```

Result: **142 tests, 138 passed, four expected failures, no skips**. Remaining red:

* `ArbiterAITest.LocalWarmCompletionBypassesResponseCacheReadAndWrite` (step 3).
* `LlamaProviderTest.ColdWarmRequestCannotBeAcknowledgedByOldEmptyResponse` (step 3).
* `ChatClientWarmTest.ZeroOverridePreservesHistoryAndBypassesSessionCache` (step 4).
* `ChatClientWarmTest.StreamingZeroOverridePreservesHistoryIncludingFailure` (step 4).

Both containing suites of this step's new tests are included. All other selected
tests pass, including Harmony zero preparation, direct/scheduled negative
rejection, HTTP zero/negative unsupported rejection for both field names and
stream modes, ordinary/thinking positive generation, Mock/provider behavior,
parser/format tests and scheduler/channel lifecycle tests. ModelSwitching ran
with the thinking fixture supplied. Negative-limit jobs now have promptTokens=0
and no model engine is loaded by their direct requests; this is rejection proof,
not successful warming proof.

Model settings for parser/Harmony preparation remain ordinary Q4_K_M, context512,
ngl99, runtime_options `{}`, one slot, no speculation/checkpoint overrides,
Vulkan0 RADV GFX1151. Existing positive local cases auto-load context32768; the
model-switch case additionally uses Qwen3-0.6B Q8_0. No hybrid/speculation/resident
reuse matrix or real Harmony-model warming is claimed in this step. Those remain
for step 6; the full test binary remains for step 7 after all intended red tests
are implemented. ONNX GenAI is disabled in this build and its conditional direct
case remains unexecuted. The raw step 2 logs, runner and affected-suite XML are
attached to task #1107.

## Step 3 response-cache bypass and batch success

```text
test: ArbiterAITest.MixedWarmBatchRetainsMetadataAndAccountsForEmptySuccess
break: unchanged production baseline (41cefb0); no mutation. src/arbiterAI/arbiterAI.cpp:402 if(m_cacheManager) permits warm cache reads; :485 if(providerResponses[i].text!="") skips successful empty warm cost accounting.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.MixedWarmBatchRetainsMetadataAndAccountsForEmptySuccess
failed with: provider->completionCalls expected1 actual0; batch[1].model expected owned-mixed-local actual old-empty-warm; provider expected llama actual empty; prompt/total usage expected17 actual0; response cost and persisted cost expected4.25 actual0. After clearing the cache, an uncached warm dispatch still left persisted cost at0 instead of8.5. Later positive-path call counts were one below their expected3/4 because the first warm was never dispatched.
also failed (./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.*): ArbiterAITest.LocalWarmCompletionBypassesResponseCacheReadAndWrite. Four other tests passed; no skips.
```

The baseline build used `mm run --lock gpu -- ./build.sh` and passed. The existing
`ArbiterAITest.LocalWarmCompletionBypassesResponseCacheReadAndWrite` was also
rerun alone against step 2 production and failed with the previously recorded
stale model, skipped provider call and inserted warm response assertions. The
new test was written and run before changing production; it needs no mutation.
The owned provider has no network/model load and returns prompt=17,
completion=0, total=17, provider=llama and finish=length for warming. Pricing in
this test is synthetic (prompt=0.25, output=0.5) to expose cost accounting.

Single and batch facade cache get/put now exclude explicit zero. Limit validation
still precedes the cache. Batch grouping uses the existing pending-request map
rather than response text. The existing inherited-provider empty-result failure
convention is unchanged: a local warm response with model/provider/length metadata
counts as a successful empty result for cost accounting; failed results remain
empty and unaccounted. Responses retain their full metadata. There is no new
batch API, cache format or inference-state policy.

The mixed-batch regression also checks that seeded warm entries are not
overwritten, fresh warm replies are not inserted, positive batch replies are
inserted and read by a subsequent single completion, positive single completions
still insert, and failed warm entries neither cache nor incur cost. Existing
streaming facade overloads have no response-cache path. ChatClient's separate
session cache is step 4.

### Step 3 fixed validation

The fixed full build passed:

```sh
mm run --lock gpu -- ./build.sh
```

Each of these exact selections passed individually:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.MixedWarmBatchRetainsMetadataAndAccountsForEmptySuccess
./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.LocalWarmCompletionBypassesResponseCacheReadAndWrite
mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaProviderTest.ColdWarmRequestCannotBeAcknowledgedByOldEmptyResponse
```

The cold-cache test starts with no engine and a seeded old empty response, then
reports **prompt=39, generated=0** after real inference; its assertions verify
nonempty resident `kvRecord(0)` and the released/idle slot. It does not submit a
subsequent generation or claim a measured reuse count. Settings: reference
`qwen-gguf-reasoning-test` acquired this run through `mm ref get`, ordinary
Qwen2.5-1.5B-Instruct Q4_K_M, Vulkan0 RADV GFX1151, runtime_options `{}`,
context32768, ngl99, batch2048, ubatch512, threads32, threads_batch32,
flash_attn=auto, K/V=f16, one slot, kv_unified=false. No speculation or checkpoint
settings were overridden. The old response reports zero usage; its existence
can no longer acknowledge this cold request.

Affected suites (including both new/existing containing suites) were run with:

```sh
mm run --lock gpu -- env -u OPENAI_API_KEY -u ANTHROPIC_API_KEY -u DEEPSEEK_API_KEY -u OPENROUTER_API_KEY NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ArbiterAITest.*:ChatClient*.*:ProviderTest.*:MockProviderTest.*:InferenceScheduler*.*:TokenChannelTest.*:InferenceJobTest.*:ChatFormatTest.*:LocalChatCompletionUsageTest.*:ChatRequest*.*:LlamaProviderTest.*:LlamaOutputLimitHttpTest.*' --gtest_output=xml:/mm/task/step3-affected.xml
```

Result: **143 tests, 141 passed, exactly two expected step 4 failures, no skips**:
`ChatClientWarmTest.ZeroOverridePreservesHistoryAndBypassesSessionCache` and
`ChatClientWarmTest.StreamingZeroOverridePreservesHistoryIncludingFailure`.
All facade/provider/local/scheduler/HTTP selections passed. Positive single/batch
caching, both warm cache regressions, metadata/cost handling and failed warm
handling passed. Thinking-model switching also ran with Qwen3-0.6B Q8_0 supplied.
There were no unexpected failures. Working and staged diffs were checked; no
mutation was used or retained. This step adds one test, whose baseline failure
is recorded above. Raw build/baseline/fixed logs and affected XML are attached
to the task.

This completes step 3 only. Session cache/history (step 4), the fuller HTTP
matrix (step 5), real Harmony/hybrid/speculation/compatibility/lifecycle and
warm-to-generation reuse matrices (step 6), documentation and final full test
binary (step 7) remain open. No skip or owned stub is claimed as those matrices'
inference evidence.

## Step 4 non-mutating ChatClient warming

```text
test: ChatClientWarmTest.SeededSessionResponseCannotAcknowledgeWarmConversation
break: unchanged production baseline566020e; no mutation. src/arbiterAI/chatClient.cpp:95 if(m_cache) permits warm cache reads; :139 if(m_cache) inserts fresh warm replies; :117/:191 m_history.push_back(msg) appends request messages for zero.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientWarmTest.SeededSessionResponseCannotAcknowledgeWarmConversation
failed with: provider->completionCalls expected1 actual0; response.model expected owned-local actual old-empty-warm; fromCache expected false actual true; stats.cachedResponses expected0 actual1. After cache.clear(), cache.get(built).has_value expected false actual true, history expected3 messages actual5. Streaming full request expected5 messages actual7; subsequent positive full request expected5 actual9.
also failed (./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientWarmTest.*): ChatClientWarmTest.ZeroOverridePreservesHistoryAndBypassesSessionCache and ChatClientWarmTest.StreamingZeroOverridePreservesHistoryIncludingFailure. ChatClientWarmTest.InvalidLimitsRejectBeforeOwnedProviderDispatch passed. Four tests ran; no skips.
```

The full baseline `mm run --lock gpu -- ./build.sh` passed. The two existing
history tests were also rerun individually with these exact commands and
reproduced their step 1 assertion failures:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientWarmTest.ZeroOverridePreservesHistoryAndBypassesSessionCache
./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientWarmTest.StreamingZeroOverridePreservesHistoryIncludingFailure
```

Completion history was expected to contain only the system message, but contained
one and then two copies of the new user message. Its subsequent full request
contained3 messages instead of2. Streaming history likewise retained the user
message after success and the subsequent error; its next full request contained3
messages instead of2. The containing suite's other failures are the seeded-cache
test and the other history test, as observed in the same baseline suite run.
These tests are unchanged from step 1. No mutation was needed or retained.

The new test uses an owned `CompletionTestProvider`, without model loading,
inference, network or credentials. It seeds an old empty response for the exact
built request: system plus prior user/assistant history, new user input and an
assistant generation prefix, session tools, tool choice, adapter id3/scale0.5 and
cache_prompt=true. It checks warm read/write bypass, unchanged history on both
success and error in both modes, streaming done/content, session tool and adapter
forwarding, explicit positive override, persistent positive default, rejection by
setMaxTokens(0/-1), and continued positive response-cache get/put. The existing
warm tests check the omitted next request uses the session default37 and sees
each input once; the completion test also covers request-level tools. Existing
limit validation remains before the session cache and provider, covered by the
previously falsified invalid-limit test. Cache formats and buildRequest are
unchanged.

The implementation guards both session cache accesses and both history updates
for explicit zero, after building/validating the full request. Successful warm
calls still update statistics and streaming completion still signals done.
This is ChatClient dispatch/history/cache evidence, not additional resident-state
or reuse evidence; those model matrices remain step 6.

### Step 4 fixed validation

The full fixed build passed under the lock:

```sh
mm run --lock gpu -- ./build.sh
```

The new test and both existing warm history tests passed individually using the
exact selections above. The containing file's suites all passed (14 tests,
zero skips):

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ChatClient*.*' --gtest_output=xml:/mm/task/step4-chatclient.xml
```

The affected library/protocol/scheduler suites all passed (133 tests, zero skips,
zero failures):

```sh
env -u OPENAI_API_KEY -u ANTHROPIC_API_KEY -u DEEPSEEK_API_KEY -u OPENROUTER_API_KEY ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ArbiterAITest.*:ChatClient*.*:ProviderTest.*:MockProviderTest.*:InferenceScheduler*.*:TokenChannelTest.*:InferenceJobTest.*:ChatFormatTest.*:LocalChatCompletionUsageTest.*:ChatRequest*.*:LlamaOutputLimitHttpTest.*' --gtest_output=xml:/mm/task/step4-affected.xml
```

This run acquired no model references and performed no model inference. The
scheduler cases in this selection use missing/owned model configurations and
CPU queues. The HTTP case uses the in-process harness and an owned unsupported
provider. This avoids claiming any new model matrix evidence from this step.
Full model/inference integration and final full-binary checks remain steps 5–7.
All step 4 logs/XML are attached to task #1107; working and staged diffs were
checked and contain no mutation. The only new test has the baseline assertion
failure recorded above; no existing tests were changed.

## Step 5 HTTP and scheduler integration

Two tests were added to `tests/llamaProviderTests.cpp`, using its isolated
real-model fixture and in-process `RequestLimitsServer`/`registerRoutes`
harness. No production change was needed in this step. The full build and both
tests passed against unchanged production code before mutation:

```sh
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaWarmIntegrationTest.*' --gtest_output=xml:/mm/task/step5-baseline3.xml
```

Early setup attempts are retained in the raw logs, but do **not** count as
falsification. The first compile needed `chatCompletionResponse.h`. The first
model attempt combined `ignore_eos` with a tool grammar (an invalid sampling
request) and attempted duplicate model registration. The next attempt reached
all warm assertions successfully, but its omitted-limit control still had the
original output default because `addModel` does not replace existing models;
with EOS ignored it exhausted context. The final fixture uses
`updateModelFromJson` before loading to set the HTTP control's default to2.
The required-tool scheduler request keeps normal EOG handling. Both complete
tests then passed, without skips, before applying the mutation below.

### Model, runtime and successful baseline observations

This run acquired `qwen-gguf-reasoning-test` through `mm ref get`. These tests
use Qwen2.5-1.5B-Instruct Q4_K_M, GGUF's normal chat template, context512,
runtime_options `{}`, ngl99, Vulkan0 RADV GFX1151, one slot, n_batch2048,
n_ubatch512, f16 KV, flash_attn auto, kv_unified=false. Speculation is off;
there are no checkpoint overrides. `scheduler.initialize({})` names its
accelerator queue CPU/-1; the loaded SlotEngine actually uses Vulkan0.
Requests use temperature0 and cache_prompt=false, forcing real prompt decode
on each warm call. HTTP requests ignore EOS for deterministic positive controls;
the scheduled required-tool request does not ban EOG.

| Path | Cases | Prompt cells | Cached cells | Generated | Retained prompt cells |
| --- | --- | ---: | ---: | ---: | ---: |
| Scheduler, system/user plus required inventory tool | non-streaming and streaming | 148 | 0 | 0 | 148 |
| Registered HTTP routes, system/user | each of three limit selections, non-streaming and streaming with usage off/on | 29 | 0 | 0 | 29 |

The three HTTP limit selections are max_tokens=0, max_completion_tokens=0,
and max_tokens=0 with conflicting max_completion_tokens=-1 (max_tokens wins).
Nine warm requests finish successfully. Non-streaming checks the normal
completion envelope, empty assistant content, no reasoning or tool calls,
length finish, exact prompt/total usage and zero completion usage.
Streaming checks a shared completion id/model/created metadata, exactly one
role chunk, one empty length finish chunk, the requested optional usage chunk,
and one terminal DONE; no content, reasoning or tool-call delta is permitted.
Both usage modes check timings.cache_n=0, prompt_n=29 and predicted_n=0.

The HTTP test tokenizes the reference prompt first and asserts the slot record
is still empty: tokenization alone has not warmed it. After every successful
warm it compares the complete retained kvRecord with those reference tokens
and checks an idle slot with jobId0. The scheduler test checks the rendered
system/user/tool prompt, exact job tokens/retained record, empty raw and parsed
reply, zero generated/draft/accepted counts and idle capacity. Its stream
channel closes successfully without a delta; the normal server accounting
reader reports prompt148, completion0, length and corresponding timings.

Four local HTTP negative cases (both field names and stream modes) return400
JSON with invalid_request_error, selected field param and nonnegative message,
preserving the existing idle record. max_tokens=-1 overrides alias0 and fails.
Three generation controls use positive max_tokens1 with conflicting alias-1,
positive alias1, and an omitted limit; all generate, with completion counts
1,1,2 respectively. They also prove the warmed slot remains available.
Existing unsupported-provider HTTP rejection and owned dispatch-counter tests
remain unchanged and pass in affected checks.

This is ordinary-model cold-prefill, retention and protocol evidence.
cache_prompt=false deliberately excludes warm-to-generation prefix reuse from
these tests. Real Harmony, ordinary/hybrid speculation/checkpoints, compatible
reuse, compatibility boundaries and failure lifecycles remain step6.

### Per-test mutation recipes

```text
test: LlamaWarmIntegrationTest.ScheduledWarmClosesEmptyChannelAfterRetainingPrompt
break: src/arbiterAI/providers/llama.cpp:1278 `generation->maxTokens=maxOutputTokens;` -> `generation->maxTokens=maxOutputTokens==0?1:maxOutputTokens;`
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaWarmIntegrationTest.ScheduledWarmClosesEmptyChannelAfterRetainingPrompt
failed with: job->completionTokens expected0 actual1 in both modes; resultText.empty expectedtrue actualfalse; slot retained tokens expected148 actual149; streaming completion and timings.predicted_n expected0 actual1.
also failed (containing-suite command below): LlamaWarmIntegrationTest.HttpWarmProtocolAndTokenLimitPrecedence. Exactly two tests ran and failed, no skips or fixture errors.

test: LlamaWarmIntegrationTest.HttpWarmProtocolAndTokenLimitPrecedence
break: same llama.cpp:1278 maxTokens assignment, zero becomes one; other budgets unchanged.
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaWarmIntegrationTest.HttpWarmProtocolAndTokenLimitPrecedence
failed with: usage.completion_tokens expected0 actual1, total_tokens expected29 actual30, timings.predicted_n expected0 actual1; stream delta.contains(content) expectedfalse actualtrue; chunks expected2 actual3 without usage and expected3 actual4 with usage; retained tokens expected29 actual30.
also failed (containing-suite command below): LlamaWarmIntegrationTest.ScheduledWarmClosesEmptyChannelAfterRetainingPrompt. Exactly these two failures observed.
```

The mutation compiled successfully with `mm run --lock gpu -- ./build.sh`.
Each exact individual selection above ran alone, followed by the containing
suite with the same mutation still in place:

```sh
mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaWarmIntegrationTest.*' --gtest_output=xml:/mm/task/step5-mutation-suite.xml
```

The saved `/mm/task/step5-llama.before-mutation.cpp` was restored with `cp`;
`cmp` verified byte identity. Both working and staged provider diffs were
empty after restoration; only the intended tests were changed. SlotEngine
was never modified. No mutation is retained. These are the only two new or
changed tests in step5; both have genuine assertion failures and neither needs
an unfalsifiable-test exception.

The HTTP diagnostic line originally printed expected zero counts without
labeling them; it now labels them expected_*. Assertions are unchanged.
Measured counts in this report come from scheduler job logs and assertions,
including generated1 in the mutation runs, rather than those diagnostic
expectations.

### Step 5 fixed validation

The restored full `mm run --lock gpu -- ./build.sh` passed. Both individual
test commands in the recipes above then passed after restoration. The affected
selection passed146/146 tests from17 suites, with zero skips or failures:

```sh
mm run --lock gpu -- env -u OPENAI_API_KEY -u ANTHROPIC_API_KEY -u DEEPSEEK_API_KEY -u OPENROUTER_API_KEY NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ArbiterAITest.*:ChatClient*.*:ProviderTest.*:MockProviderTest.*:InferenceScheduler*.*:TokenChannelTest.*:InferenceJobTest.*:ChatFormatTest.*:LocalChatCompletionUsageTest.*:ChatRequest*.*:LlamaProviderTest.*:LlamaOutputLimitHttpTest.*:LlamaWarmIntegrationTest.*' --gtest_output=xml:/mm/task/step5-affected.xml
```

This includes both new tests together in their containing suite, all existing
local provider cases (including thinking-model switching with the reference's
Qwen3-0.6B Q8_0 enabled), owned cache/history/dispatch checks and scheduler,
parser, HTTP usage and unsupported-limit rejection tests. An earlier CPU-only
run of the same selection excluding LlamaProviderTest/LlamaWarmIntegrationTest
also passed133/133 without skips; its exact command is the step4 affected
command with XML output `/mm/task/step5-cpu-affected.xml`.

Fixed scheduler counts are again prompt148/cache0/generated0/retained148 for
both modes. Fixed HTTP warm counts are prompt29/cache0/generated0/retained29
for all nine combinations; SSE has exactly2 data chunks without usage and3
with usage, followed by DONE. Existing cold seeded-response-cache local warm
coverage passes as well. Final provider source matches the saved pre-mutation
file, and working/staged diffs were inspected before committing.

No model case in the selected tests was skipped. This does not stand in for
step6's remaining model/reuse/lifecycle matrix or step7's documentation and
full-binary checks. Raw setup, baseline, mutation alone/suite, restored build,
individual and affected logs/XML, mutation patch and restoration snapshot are
attached to task #1107.

## Step 6 — resident reuse and lifecycle matrix (2026-12-19)

The durable cases are in `tests/llamaProviderTests.cpp`, reusing isolated
config support and the existing provider, checkpoint, speculative, LoRA and
in-process HTTP fixtures. No production changes are needed for these engine
behaviors. All inference and builds run under `mm run --lock gpu`.

Model inputs acquired this run:

* `qwen-gguf-reasoning-test`: ordinary Qwen2.5-1.5B-Instruct Q4_K_M;
  `NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf`.
* `qwen35-0.8b-vision-test`: hybrid/recurrent Qwen3.5-0.8B Q8_0 with its
  MTP layer, text only; `MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf`.
* `stories15m-moe-restored` and `stories15m-moe-shakespeare-lora-restored`:
  `MOE_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf`,
  `MOE_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf`.
* Real unsloth GPTOSS-20B Q4_K_M, downloaded using the existing fixture's
  repository and filename to `GPTOSS_MODEL_PATH=/mm/task/gpt-oss-20b-Q4_K_M.gguf`.
  SHA-256 matches the fixture:
  `c27536640e410032865dc68781d80a08b98f8db5e93575919af8ccc0568aeb4f`.
  Reference search found no suitable Harmony reference. At 11.6 GB this exceeds
  the reference size limit; the downloaded file stays in the task directory.

Ordinary/hybrid reuse uses variant `test`, context4096, one slot,
`ctxCheckpoints=8`, temperature0, `cache_prompt=true`, max_tokens0 followed by
16. Speculation is explicitly `none` versus `ngram_cache` for attention and
`none` versus `mtp` for the hybrid model. Other load options are default
(ngl99, batch2048/ubatch512, f16 K/V, flash attention auto, threads32,
kv_unified false, swa_full true), Vulkan0 RADV GFX1151. The checkpoint
minimum step remains8192; these short prompts save the near-end checkpoint.
No prefill-yield policy is overridden. No media projector is loaded.

HTTP uses context1024, one slot, default load options, cache_prompt true,
temperature0, max_tokens0/8. Q4_K_M and Q8_0 variant aliases deliberately point
to the same ordinary weights, following the existing variant-replay fixture:
the check proves variant reload creates an empty engine, and does not claim
comparison across different quantized weights. LoRA uses actual Q8_0 weights
and the actual Shakespeare adapter, context256, default runtime options,
scale0 versus request scale1. Harmony tests keep tools, required tool choice
and default thinking; they use context4096, the model's GGUF template and
`api_format=harmony`, each with `none` and `ngram_cache`. Their model output
cap is16 so subsequent positive requests can demonstrate reuse without a
long analysis completion. They do not turn thinking off to obtain an empty
warm reply.

Initial setup exclusions: the first build exposed an inherited helper-name
collision (`load`), fixed by qualifying the intended helper. The first runtime
run passed the four attention/hybrid configurations and all lifecycle checks,
but HTTP incorrectly required more than100 prompt tokens (actual95), and the
direct-stream test incorrectly read `lastFinishReason()` from the outer Llama
instead of the private per-call generation object. Those assertions were
corrected before falsification; they supply no warming falsification evidence.
The getter discrepancy is separately filed as issue1114 with the raw log.
Known issue1068 documents that idle status snapshots can lag the completion
callback; new tests wait for publication without changing the engine.

Observed functional counts (prompt / cached / generated):

| Model/options | Cold warm | Generation after warm | Cold generation reference |
|---|---|---|---|
| Qwen2.5, none | 128 / 0 / 0 | 128 / 127 / 16 | 128 / 0 / 16 |
| Qwen2.5, ngram_cache | 128 / 0 / 0 | 128 / 127 / 16 | 128 / 0 / 16 |
| Qwen3.5, none, checkpoints8 | 114 / 0 / 0 | 114 / 110 / 16 | 114 / 0 / 16 |
| Qwen3.5, mtp, checkpoints8 | 114 / 0 / 0 | 114 / 110 / 16 | 114 / 0 / 16 |
| GPTOSS template, none | 134 / 0 / 0 | 134 / 133 / 8 | not compared |
| GPTOSS template, ngram_cache | 134 / 0 / 0 | 134 / 133 / 8 | not compared |
| GPTOSS Harmony, none | 143 / 0 / 0 | 143 / 142 / 16 | not compared |
| GPTOSS Harmony, ngram_cache | 143 / 0 / 0 | 143 / 142 / 16 | not compared |

The ordinary and hybrid reused raw completions equal their cold references
exactly, with equal generated counts, for all four configurations. Active
speculation controls logged n-gram10 accepted /12 drafted and MTP12/12;
all warm counts were0/0. Hybrid reuse explicitly logs checkpoint restoration
at110 cells (113 shared), and its successful warm retains checkpoint cells.
Every warm's kvRecord equals the full rendered token vector and its slot is
idle/unowned before real work continues. GPTOSS warm is also repeated through
the streaming channel with no deltas and an unchanged full prompt record.
The positive Harmony8 request correctly follows existing expansion and the
model's output cap16; it is not asserted to generate8 tokens.

HTTP timing counts (`cache_n` / `prompt_n` / `predicted_n`): cold warm
0/95/0; same-prompt generation94/1/8; changed final user message88/8/0;
after displacement by unrelated warm4/92/8; variant unload/reload0/96/8.
Usage cached tokens equals cache_n, and cache_n+prompt_n equals prompt_tokens.
Displaced and fully cold replies are equal. Four shared template cells after
displacement are compatible reuse; cold fallback need not have zero reuse
until the engine is unloaded. Variant reload has an empty record and cache_n0.

Lifecycle: rendered warm prompt3229 cells, cancelled after2048 decoded cells;
Cancelled16, context GenerationError8 (6279 cells versus4096 context), queued
ServerOverloaded15 and active-unload ModelNotLoaded10. No generated reply,
successful finish marker or reusable successful record survives those failed
warm attempts. The next actual generation after reload is successful and cold.
The timeout waits behind an onStart-held active warm prefill; the unloader
stops that same active job before its full prompt can finish. No latency
threshold is asserted.

The LoRA fixture's initial eight-token cold text comparison also differed
(`Of the brave fair foe, the` versus `Of the brave fair foe,\n`). The existing
`CachePromptDoesNotReuseCellsAnotherAdapterSetMade` documents this adapter's
tail-only decode numerical behavior on CPU as well. It is excluded from proof
and removed as an unsupported equality assumption. The final test keeps
actual adapter-set rejection, same-adapter prefix reuse, warm retention/idle,
zero output and equal positive completion counts. Exact deterministic cold
comparisons remain in the ordinary/hybrid matrix above.

### Narrow retention mutation evidence

```text
Step6 retention falsification (mutation built successfully; actual assertions, no fixture failures). Common environment/model settings are recorded in docs/zero-token-warming-evidence.md; step6-run.py directly launches the test binary and is included in the evidence archive.

test: LlamaResidentWarmTest.AttentionAndHybridWarmReuseWithAndWithoutSpeculation
break: src/arbiterAI/slotEngine.cpp:1144 `if(result==ErrorCode::Success)` -> `if(result==ErrorCode::Success&&job.maxTokens!=0)`
command: mm run --lock gpu -- python3 /mm/task/step6-run.py retention-attention 'LlamaResidentWarmTest.AttentionAndHybridWarmReuseWithAndWithoutSpeculation'
child command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaResidentWarmTest.AttentionAndHybridWarmReuseWithAndWithoutSpeculation --gtest_output=xml:/mm/task/step6-retention-attention.xml
failed with: retained record expected full128/114-token prompt, actual empty; cachedPromptTokens expected >0, actual0 in all four model/speculation cases.
also failed: LlamaResidentWarmTest.HttpReuseChangedPrefixDisplacementAndVariantReload, LlamaResidentWarmTest.DirectStreamingAndLocalBatchRetainWarmState. Lifecycle test passed.

test: LlamaResidentWarmTest.HttpReuseChangedPrefixDisplacementAndVariantReload
break: src/arbiterAI/slotEngine.cpp:1144 `if(result==ErrorCode::Success)` -> `if(result==ErrorCode::Success&&job.maxTokens!=0)`
command: mm run --lock gpu -- python3 /mm/task/step6-run.py retention-http 'LlamaResidentWarmTest.HttpReuseChangedPrefixDisplacementAndVariantReload'
child command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaResidentWarmTest.HttpReuseChangedPrefixDisplacementAndVariantReload --gtest_output=xml:/mm/task/step6-retention-http.xml
failed with: record.size expected95, actual0; HTTP timings.cache_n expected >0 after warm, actual0 (prompt_n95).
also failed: LlamaResidentWarmTest.AttentionAndHybridWarmReuseWithAndWithoutSpeculation, LlamaResidentWarmTest.DirectStreamingAndLocalBatchRetainWarmState. Lifecycle test passed.

test: LlamaResidentWarmTest.DirectStreamingAndLocalBatchRetainWarmState
break: src/arbiterAI/slotEngine.cpp:1144 `if(result==ErrorCode::Success)` -> `if(result==ErrorCode::Success&&job.maxTokens!=0)`
command: mm run --lock gpu -- python3 /mm/task/step6-run.py retention-direct 'LlamaResidentWarmTest.DirectStreamingAndLocalBatchRetainWarmState'
child command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaResidentWarmTest.DirectStreamingAndLocalBatchRetainWarmState --gtest_output=xml:/mm/task/step6-retention-direct.xml
failed with: both direct streaming overloads and batch final record expected128 tokens, actual empty; subsequent cachedPromptTokens expected >0, actual0.
also failed: LlamaResidentWarmTest.AttentionAndHybridWarmReuseWithAndWithoutSpeculation, LlamaResidentWarmTest.HttpReuseChangedPrefixDisplacementAndVariantReload. Lifecycle test passed.

Measured suite command: mm run --lock gpu -- python3 /mm/task/step6-run.py retention-resident-suite 'LlamaResidentWarmTest.*' (four tests, exactly the three named retention tests failed).
```

```text
Step6 Harmony retention falsification and exact restoration:

test: LlamaHarmonyWarmTest.RealHarmonyAndTemplateWarmWithoutReplyAndReuseResidentState
break: src/arbiterAI/slotEngine.cpp:1144 `if(result==ErrorCode::Success)` -> `if(result==ErrorCode::Success&&job.maxTokens!=0)`
command: mm run --lock gpu -- python3 /mm/task/step6-run.py retention-harmony 'LlamaHarmonyWarmTest.RealHarmonyAndTemplateWarmWithoutReplyAndReuseResidentState'
child command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaHarmonyWarmTest.RealHarmonyAndTemplateWarmWithoutReplyAndReuseResidentState --gtest_output=xml:/mm/task/step6-retention-harmony.xml
failed with: retained record expected full134 template /143 Harmony prompt tokens, actual empty, for nonstream and stream warming with speculation none/ngram_cache. Subsequent cachedPromptTokens expected >0, actual0 in all four cases. Status still Success, generation0.
also failed: none. Measured family suite command: mm run --lock gpu -- python3 /mm/task/step6-run.py retention-harmony-suite 'LlamaHarmonyWarmTest.*:LlamaGptOssTemplateTest.*'. All three existing positive GPTOSS tests passed (ReasoningAndAnswerMatchHarmony, ToolCallMatchesHarmony, StreamedDeltasJoinToTheWholeReply); only new warm test failed.

Restored src/arbiterAI/slotEngine.cpp from exact saved pre-mutation copy; cmp passed. Engine working diff0 bytes; entire staged diff0 bytes. Only tests/evidence docs remain in working diff. No mutation committed. Restored full ./build.sh queued, then fixed all-six rerun before further mutations. LoRA test now reads actual cachedPromptTokens telemetry rather than log text; lifecycle cases independently cold-prefill after the cancel/context checks so a deliberately corrupted cancelled record cannot contaminate the timeout/unload phases.
```

Retention restoration: `cp /mm/task/step6-slotEngine.before-mutation.cpp
src/arbiterAI/slotEngine.cpp`, `cmp` passed, engine working diff and entire
staged diff each0 bytes. Full `mm run --lock gpu -- ./build.sh` passed
(`/mm/task/step6-retention-restored-build.log`). Fixed test command:

```bash
mm run --lock gpu -- python3 /mm/task/step6-run.py retention-restored-all 'LlamaResidentWarmTest.*:LlamaWarmLoraTest.*:LlamaHarmonyWarmTest.*'
```

The runner directly invokes `./build/linux_x64_debug/arbiterai_tests` with
that exact filter and `--gtest_output=xml:/mm/task/step6-retention-restored-all.xml`,
using the environment paths above. All six tests passed, no skips. All matrix
counts reproduced; LoRA telemetry reports same-adapter32/31/8, while its
changed-adapter warm has cachedPromptTokens0. Warm failure codes and decoded
cells reproduced. The LoRA check now uses actual telemetry rather than
relying on reuse log wording. Timeout/unload use an independent cold prefill
after the cancellation/context assertions, preventing a deliberate bad
cancel-success mutation from contaminating those other lifecycle cases.

### Narrow adapter mutation evidence

```text
Step6 adapter-identity falsification:

test: LlamaWarmLoraTest.WarmAdapterIdentityControlsPrefixReuse
break: src/arbiterAI/slotEngine.cpp:373 `if(!job.cachePrompt||slot.record.empty()||slot.recordLora!=job.lora)` -> `if(!job.cachePrompt||slot.record.empty())`
command: mm run --lock gpu -- python3 /mm/task/step6-run.py adapter-alone 'LlamaWarmLoraTest.WarmAdapterIdentityControlsPrefixReuse'
child command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaWarmLoraTest.WarmAdapterIdentityControlsPrefixReuse --gtest_output=xml:/mm/task/step6-adapter-alone.xml
failed with: tests/llamaProviderTests.cpp:5154 history.back().cachedPromptTokens expected0 for changed adapter (scale0 -> scale1), actual31. Actual zero-output warm request otherwise succeeds.
also failed: LlamaLoraTest.CachePromptDoesNotReuseCellsAnotherAdapterSetMade (adapted generated text differs from cold adapter reference; reuse log found at58, expected npos). Measured family command: mm run --lock gpu -- python3 /mm/task/step6-run.py adapter-suite 'LlamaWarmLoraTest.*:LlamaLoraTest.*'; 13 tests ran, exactly those two failed,11 passed, no skips.

Restored exact saved engine source with cp/cmp. Working engine diff0 bytes and entire staged diff0 bytes; only tests/evidence docs otherwise changed. Full restored ./build.sh queued; fixed LoRA family rerun next. Earlier retention restoration already passed all six new tests without skips, including the corrected telemetry-based LoRA test. No mutation committed.
```

Adapter restoration: exact saved source restored with `cp`/`cmp`; working
engine diff and entire staged diff0 bytes. Full `mm run --lock gpu -- ./build.sh`
passed (`step6-adapter-restored-build.log`), then:

```bash
mm run --lock gpu -- python3 /mm/task/step6-run.py adapter-restored-suite 'LlamaWarmLoraTest.*:LlamaLoraTest.*'
```

All13 tests passed, no skips, including the new warm case and the existing
cross-adapter cache regression. XML: `step6-adapter-restored-suite.xml`.

### Narrow cancellation mutation evidence

```text
Step6 cancellation falsification:

test: LlamaResidentWarmTest.CancelTimeoutContextAndUnloadNeverAcknowledgeWarmSuccess
break: src/arbiterAI/slotEngine.cpp:819 `finish(slot, ErrorCode::Cancelled);` -> `finish(slot, ErrorCode::Success);`
command: mm run --lock gpu -- python3 /mm/task/step6-run.py cancel-alone 'LlamaResidentWarmTest.CancelTimeoutContextAndUnloadNeverAcknowledgeWarmSuccess'
child command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaResidentWarmTest.CancelTimeoutContextAndUnloadNeverAcknowledgeWarmSuccess --gtest_output=xml:/mm/task/step6-cancel-alone.xml
failed with: tests/llamaProviderTests.cpp:5060 cancelledCode expected Cancelled16 (hex10), actual Success0; :5065 and :5073 engine->kvRecord(0).empty expected true, actual false. The callback had observed2048 decoded cells of the real3229-cell rendered prompt, so this is active partial prefill, not queued cancellation. Context8/timeout15/unload10 cases still reject successfully and recovery generates cold.
also failed: none. Measured containing command: mm run --lock gpu -- python3 /mm/task/step6-run.py cancel-suite 'LlamaResidentWarmTest.*'; all other three tests passed and only this test failed. Both runs execute actual assertions; no build/fixture/crash evidence substituted.

Restored exact original engine file with cp/cmp; engine working diff0 bytes and entire staged diff0 bytes. No mutation retained. Final full ./build.sh queued, then affected final regression run including all six new tests and original checkpoint/speculation/LoRA/Harmony/lifecycle/public/cache/HTTP suites. Every new test has an observed compiling mutation failure alone and in its measured containing suite; no unfalsifiable-test exceptions are needed.
```

### Step 6 final validation

After the final cancellation mutation, exact saved engine restoration passed
`cmp`; the engine working diff and whole staged diff were both0 bytes.
`mm run --lock gpu -- ./build.sh` passed (`step6-final-build.log`). The final
functional selection passed178/178 tests across26 suites, with no errors,
failures, disabled tests or skips (`step6-final-affected.log` and XML).

Exact child command, under `mm run --lock gpu` via the attached
`step6-run.py` runner (API-key variables removed, model paths above):

```bash
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ArbiterAITest.*:ChatClient*.*:ProviderTest.*:MockProviderTest.*:InferenceScheduler*.*:TokenChannelTest.*:InferenceJobTest.*:ChatFormatTest.*:LocalChatCompletionUsageTest.*:ChatRequest*.*:LlamaProviderTest.*:LlamaOutputLimitHttpTest.*:LlamaWarmIntegrationTest.*:LlamaResidentWarmTest.*:LlamaWarmLoraTest.*:LlamaHarmonyWarmTest.*:LlamaCheckpointTest.*:LlamaGptOssTemplateTest.*:LlamaLoraTest.*:LlamaSpeculativeTest.EachNgramTypeWritesWhatTheModelWritesAlone:LlamaSpeculativeTest.MtpWritesWhatTheModelWritesAlone:LlamaSlotEngineTest.*:LlamaParallelSlotsTest.AFollowUpTurnReusesItsSlotsPrefix:LlamaParallelSlotsTest.AReloadedModelStartsFromEmptySlots:LlamaParallelSlotsTest.ADisconnectFreesItsSlotForAQueuedRequest' --gtest_output=xml:/mm/task/step6-final-affected.xml
```

This covers all six new tests, prior cache/dispatch/history/HTTP/protocol/
scheduler tests, actual ordinary and thinking provider controls, and original
LoRA, GPTOSS positive formats/tools/streaming, checkpoint, n-gram/MTP, unload,
shutdown/cancellation/timeout, slot-release/reload and compatible-prefix reuse
cases. Every selected model case executed. No benchmark or latency threshold
was added. The whole test binary and public server/developer documentation are
reserved for step7; this is the completed step6 affected validation.

Each of the six added tests has an assertion failure under a narrow compiling
mutation, run alone and in its measured containing suite/family. None requires
an unfalsifiable-test exception. `step6-manifest.json` indexes the XML failure
sets and restored results. Raw baseline/setup exclusions, builds, all mutation
patches, the exact original engine snapshot, restoration diff checks, model
options/counters, runner/filter and logs/XML are attached to task1107. No
mutation is retained: production source is unchanged in this step; the working
and staged diffs were inspected before committing only tests and this evidence.

Out-of-scope getter discrepancy1114 remains filed separately; no dependency
or fix was added. Existing slot snapshot publication issue1068 is handled by
waiting for idle publication in the new tests, without an engine change.

## Step 7: public contract and final validation (2026-12-20)

Updated `docs/server.md`, `docs/developer.md` and public request/facade/session
comments with HTTP and C++ examples, per-request ChatClient warming, empty
completion/stream protocol and usage, aliases/precedence, invalid-limit
rejection, cache bypass, prompt identity and best-effort resident retention.
The docs explain normal queue/capacity cost, released slots, lifecycle errors,
cold fallback and caller-controlled submission without promising priority,
durability or a zero-work generation start.

No tests were added or changed in this step. An audit against task baseline
`383c9b1a133f96e5d0eaf72c9a894d52b63676bc` found all22 task-added tests named
in the preceding falsification evidence. No mutation is retained.

Final `mm run --lock gpu -- ./build.sh` passed, exit0, compiling/linking all
library, server, CLI, proxy, mock and test targets after the API-comment edits.
The console output is retained in the task run transcript; the evidence
archive also contains `step7-build-result.txt`. Existing ONNX Runtime assembly
GNU-stack linker warnings remain.

Both new C++ examples were extracted verbatim from the developer guide and
compiled together using the existing `chatClientTests.cpp` compile-command
flags, replacing its source/output arguments with
`-fsyntax-only /mm/task/step7-doc-examples.cpp`:

```bash
mm run --lock gpu -- python3 /mm/task/step7-doc-compile.py
```

Exit0: both documented examples compile. The source, exact compiler argument
JSON and runner are in the evidence archive. The HTTP example body also
parses as JSON with explicit integer `max_tokens=0`. These are example checks,
not new regression tests or substitutes for real inference.

### Unfiltered full binary with the warming fixtures enabled

Acquired the four step6 references anew using `mm ref get`:
`qwen-gguf-reasoning-test`, `qwen35-0.8b-vision-test`,
`stories15m-moe-restored` and `stories15m-moe-shakespeare-lora-restored`.
The real GPTOSS file remains under the task directory with the step6 hash.
The runner uses exactly the six model environment paths recorded in step6
(ordinary, thinking, MTP/hybrid, MoE, LoRA and GPTOSS), removing
`OPENAI_API_KEY`, `ANTHROPIC_API_KEY`, `DEEPSEEK_API_KEY` and
`OPENROUTER_API_KEY`. No live cloud calls or long-lived server were used.

```bash
mm run --lock gpu -- python3 /mm/task/step7-run.py full
# Exact child command (no gtest filter):
./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step7-full.xml
```

Result:992 tests across133 suites;954 passed,37 skipped,1 known unrelated
failure,0 errors/disabled; exit1. XML audit against the exact step6 affected
filter confirms178/178 affected tests passed,0 skips; all22 task-added tests
passed,0 skips. This includes the real attention/hybrid checkpoint, GPTOSS
template/Harmony, speculation off/on, adapter, cache/history, direct
provider/batch/stream, scheduler, HTTP and lifecycle cases.

The matrix reproduces the step6 options and counts:

| Model / case | Warm prompt / cached / generated | Reuse prompt / cached / generated |
|---|---|---|
| Qwen2.5 Q4, speculation off and on | 128 / 0 / 0 | 128 / 127 / 16 |
| Qwen3.5 Q8 hybrid, speculation off and on | 114 / 0 / 0 | 114 / 110 / 16 |
| GPTOSS template, speculation off and on | 134 / 0 / 0 | 134 / 133 / 8 |
| GPTOSS Harmony, speculation off and on | 143 / 0 / 0 | 143 / 142 / 16 |

Ordinary and hybrid deterministic replies again equal their cold references.
HTTP measured cold warm `cache_n=0,prompt_n=95,predicted_n=0`, same-prefix
generation94/1/8, changed-prefix warm88/8/0, displaced generation4/92/8 and
variant-reload generation0/96/8 (cache/processed/generated). No latency
threshold or full-prompt-reuse assertion was introduced.

The single failure is the existing
`LlamaMoeOverrideTest.CpuMoeMovesEveryExpertTensorOffTheGpu`,
`tests/llamaProviderTests.cpp:1088`: `baseline.find("Fit check of 'moe-test'")`
expects `npos`18446744073709551615, actual0. Its real expert-placement
assertions pass (GPU model buffers27.53 ->11.4MiB). This exact defect was
already reproduced on main and tracked as issue1088. Added this run's
evidence to1088, reference
`r33656-task-step7-unrelated-moe-failure.log`; no unrelated fix, assertion
change or suppression was made.

The37 skips concern live-server/network opt-ins, separate vision/LFM3/draft
fixtures, optional throughput/speculation benchmarks and VibeVoice. They
supply no warming evidence. Every skipped runner name and actual reason is
recorded in `step7-full-summary.json` and the XML/log in the evidence archive;
none belongs to the required warming matrix.

### Standard unfiltered full binary

Also ran the normal fixture-free merge check separately, removing the six
model-path variables and the four cloud API key variables, without filtering
or altering any tests:

```bash
mm run --lock gpu -- python3 /mm/task/step7-default-run.py default-full
# Exact child command:
./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step7-default-full.xml
```

Exit0:992 tests across133 suites,836 passed,156 optional tests skipped,
0 failures/errors/disabled (128.004s). The156 skipped names/reasons are
recorded in `step7-default-full-summary.json` and its XML/log. Model-dependent
tests, including the known MoE assertion and warming inference tests, skip
normally in this environment. This run establishes the standard full-check
result; it supplies no warming inference evidence. The model-enabled full
run above executed the complete required warming matrix without skips and
reports its one unrelated failure explicitly.

All final runners, compiler example inputs/arguments, summaries, XML and logs
are attached to task1107 as `step7-evidence.tar.gz`. The task's prior per-test
baseline/mutation failures and restoration evidence remain in the preceding
sections and step1–6 attachments. Out-of-scope issues1088 and1114 remain open;
no new dependency or unrelated implementation was added.
