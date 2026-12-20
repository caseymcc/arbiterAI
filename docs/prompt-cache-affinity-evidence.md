# Prompt cache affinity: integration and verification

Task #1105 implements API/HTTP key propagation, generation-scoped named
resident/host selection and soft retention protection in the existing shared
cache. This report preserves the ordered implementation history and each
assertion-level falsification receipt. Statements about work remaining in an
earlier step describe that step's state; the final review map below describes
the completed feature.

For the review entry point, see [step 9](#step-9-contract-documentation-and-single-review-map).

## Merged prerequisite and baseline

Inspected on 2026-12-20 at clean HEAD
`4edb06f5d07fd7bb98ef6f5343c2c2e055476c2a`, also `origin/main`.
Task #1102 is done with resolution `merged`; its approved candidate
`48371846c7faebd4dcc0270f8388969f0c78d63a` is in this history.
Read the actual merged implementation, including the subsequent integration
with priority admission and confirmed cancelled/error state retention.

The existing cache is the only snapshot store and the only host allowance.
There is no conversation entry ID, affinity index, protection timestamp,
controllable policy clock or eviction observer in this baseline.
`Slot::jobSerial` identifies the job making checkpoints, not a permanent
conversation. `Slot::id` identifies an execution location. Neither is an
affinity handle across displacement and restore.

## Concrete extension points

| Concern | Merged interface and constraint |
| --- | --- |
| Runtime ownership | `ModelRuntime::m_sessionCache` is shared across engines; `setSessionCacheRamCap` changes that existing allowance. Both Ready promotion and fresh load pass it to `SlotEngine`. |
| Generation | Engine construction creates `SessionCache::newGeneration()` when attached to a cache. `stop()` joins its worker, invalidates the scope, then frees speculative state and context. Resident affinity must also work without an attached host cache. |
| Host ownership | `SessionCache::Entry` owns exact-sized arrays, scope and intrusive LRU links. Raw entry addresses remain internal; only move-only `Pin` keeps a looked-up payload alive. No persistent key-to-slot or unpinned entry pointer may be introduced. |
| Budget | `Layout`, `ownedBytes`, `reserve`, `workspace`, and `Reservation::commit/fail` charge payload, entry/index storage and serialization/restore scratch before allocation. Affinity metadata/index allocation must join these calculations rather than receive a second allowance. Reservations remain charged through cap shrink or generation invalidation until released. |
| Lookup | `findBest` checks generation, adapter identity/scale, verifies tokens despite hash collisions, and leaves the last prompt cell fresh. `Eligibility` converts verified common-prefix length into actually reachable cells. A candidate alone is never a hit. |
| Confirmation | `Pin::restored` records a confirmed hit once and moves the retained entry to MRU. `Pin::failed` retires an unusable candidate; its memory remains charged until all pins release. Candidate lookup alone does not update LRU. |
| Eviction | `Impl::makeRoom` currently walks LRU and skips pins. `retire`, `destroy`, `Pin::release`, `invalidate`, and `setCap` cover searchable removal, deferred deletion and cap reduction. There is no public eviction callback to assume exists. |
| Request ordering | `workerLoop` uses the existing priority/fairness admission callback before `assign`. Assign deterministic affinity publication order on the engine thread; request-supplied IDs, finish order and slot numbers are unsuitable. |
| Destinations | With host caching off, `chooseSlot` retains continuation, then empty, then oldest-idle selection. With it on, `assign` compares all idle residents against the best actually eligible host candidate; a resident wins equal reachable-cell counts. `replacementSlot` chooses empty, then oldest idle for host restore or cold work. Soft protection must constrain both resident selection and replacement. |
| Admission before mutation | `assign` pins incoming state before outgoing admission. It calls `saveSession` before resident truncation and destination restore. `start` does the same for its ordinary path. Admission failure does not prevent execution. |
| Validity | `residentReuseLength`, `keepResident`, `sessionReuseLength`, `restoreCheckpoint` and `restoreSession` preserve token/image/adapter and target/draft/rollback checks. MTP rewind needs matching auxiliary boundary state even when target rollback is unrestricted. |
| Restore retry | `restoreSession` clears only an idle destination, reserves scratch, restores target/draft/anchors, trims and verifies final positions/synchronization. Only then does `assign` call `restored` and pass actual kept cells to `start`. Failed restore clears the destination and retries after retiring the bad candidate. |
| Publication | `start` clears the old resident record before mutable inference. `finish` publishes only confirmed cells and decoded output. Successful text sets `recordText`; cancelled/safe-error retained cells are resident-only. Affinity protection requires successful keyed inference, not merely a valid retained record. |
| Clears | `discardSession` resets resident state while preserving location and replacement recency. `invalidateRecords` clears records/checkpoints and validity. `embedNow` admits completed idle text before its exclusive all-sequence clear. `stop` invalidates resident and host state before teardown. Bindings must follow these same preserve/invalidate decisions. |

`cache_prompt:false` already bypasses both resident and host reuse; it can
still save displaced completed text before overwriting it. Multimodal records
remain resident-only. These behaviors must remain intact.

## Locking and lifetime

The worker takes the shared inference mutex before assignment, serialization,
restoration and backend work. Queue selection uses `m_mutex` through the existing
waiting-request helper. `m_recordMutex` guards publication and diagnostic copies
of resident records/checkpoints. Cache methods take their own metadata mutex
only for accounting, pinning, lookup and linked-list mutation.
Runtime cap updates and snapshots take `ModelRuntime::m_mutex` before entering
the cache; cache eviction must not call back into the runtime or engine.

`Eligibility` executes under the cache mutex and must inspect metadata only:
no allocation, backend operation, cache reentry or engine lock. Serialization
and restoration execute after releasing that mutex. New ownership cleanup must
preserve this order and must not call an engine-locking callback from eviction.
Pins remain charged and protect incoming payloads across outgoing admission and
restore workspace pressure. Generation invalidation retires lookup immediately
but cannot free a live pin or release an outstanding reservation prematurely.

## Controlled baseline harness

Extend `tests/sessionCacheTests.cpp`, not another cache implementation. Its
existing `prepare`, `put` and `find` helpers control scopes, exact byte budgets,
token prefixes, adapter sets and eligibility, without a model or wall-clock
sleep. Two new baseline tests pin down the behavior affinity must preserve:

- `SessionCacheTest.EqualPrefixesUseAdmissionAndConfirmedRestoreOrder` uses
  distinguishable A/B records with equal six-cell prefixes. Ordinary lookup
  chooses newer B; only a confirmed restore of A changes that tie to A.
  This supplies a deterministic competing candidate for later named preference
  tests; a test that merely names the ordinary winner would prove nothing.
- `SessionCacheTest.IncomingPinSurvivesOutgoingAdmissionAndFailedRestore`
  pins older A in a two-entry budget, admits unrelated C, and proves B was
  evicted while A stayed valid and charged. Failed restoration removes A from
  lookup without counting a hit, and releasing the pin frees its exact charge.

These tests establish baseline ordering and lifetime evidence, not implemented
affinity. Later steps must inject a monotonic policy clock and control engine
assignment order, slot IDs and completion order, alongside these helpers.
Do not substitute sleeps or elapsed-time assertions. Extend the existing
`SlotEngineTestAccess` / `SlotSessionStateTest` seams for engine execution;
use the existing real-model transfer/recovery fixtures and diagnostic reuse
counts to confirm actual restoration.

The two tests are in the existing CMake test source and `SessionCacheTest.*`
normal CI filter; no new harness target or opt-in gate is needed.

## Remaining feature integration

The merged tree confirms the planned plumbing points:
`CompletionRequest` JSON; `ChatConfig` JSON and `ChatClient::buildRequest`
(both completion modes); `OpenAI::createRequestBody` (both wire modes);
`CacheManager::generateKey` (remove the affinity option before hashing);
`Llama::prepareGeneration`; the runtime option registry and both engine
construction paths. The HTTP route now already parses thinking and priority
before the variant load. Add effective affinity validation in that early
validation region using `chatRequest` error conventions.

Identity/publication metadata, successful-use timestamps and an injected
monotonic clock belong to the ownership step. Resident protection, host
relocation and budget eviction follow in their assigned steps. No generated
key, scheduler registry, second snapshot cache, model pin or inspection endpoint
is introduced here. Real-engine affinity evidence remains required later;
model-free baseline passes or skipped model fixtures are not that evidence.

## Assertion-level falsification

Build commands use `mm run --lock gpu -- ./build.sh` inside the provisioned
container. The model-free tests below do not execute inference. Commands write
their logs and Google Test XML under `$MM_TASK_DIR` (`/mm/task` for this run).
The original `sessionCache.cpp` was saved before mutation and restored exactly
between the two independent breaks.

```text
test: SessionCacheTest.EqualPrefixesUseAdmissionAndConfirmedRestoreOrder
break: src/arbiterAI/sessionCache.cpp:334
       for(Entry *entry=m_impl->last; entry; entry=entry->m_previous)
       -> for(Entry *entry=m_impl->first; entry; entry=entry->m_next)
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionCacheTest.EqualPrefixesUseAdmissionAndConfirmedRestoreOrder' --gtest_output=xml:/mm/task/step1-tie-isolated.xml
failed with: tests/sessionCacheTests.cpp:206 expected token marker 202, got 101;
             :220 expected marker 101 after confirmed restore, got 202.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step1-tie-suite.xml
also failed: none (11 tests ran, this test alone failed).
```

An initial second experiment removed `m_impl->retire(m_entry)` from
`Pin::failed` at line 417. The new pin test failed at lines 239/242/245:
failed candidate still found (`true` instead of `false`), two searchable
entries instead of one, and 528 retained bytes instead of 264 after release.
The owning-suite run also reached
`SessionCacheTest.InvalidPayloadsAndFailedRestoresFallBackWithoutHits`,
whose line 319 expected fallback cells 8 but got 20; it then crashed
(exit 139), so that run did not establish the full collateral failure set.
This experiment is not the final falsification receipt. Its isolated/suite
logs are `step1-failure-isolated.log` and `step1-failure-suite.log`.
Restored the exact original before testing a smaller pin-release mutation
that preserves failed-candidate retirement and fallback.

```text
test: SessionCacheTest.IncomingPinSurvivesOutgoingAdmissionAndFailedRestore
break: src/arbiterAI/sessionCache.cpp:389
       if(m_entry->m_pins==0&&(!m_entry->m_searchable
       -> if(m_entry->m_pins==0&&!m_reported&&(!m_entry->m_searchable
       (skip destruction/charge release for a reported, retired last pin)
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionCacheTest.IncomingPinSurvivesOutgoingAdmissionAndFailedRestore' --gtest_output=xml:/mm/task/step1-release-isolated.xml
failed with: tests/sessionCacheTests.cpp:245 expected retainedBytes 264, got 528
             after releasing the last failed-restore pin.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step1-release-suite.xml
also failed: SessionCacheTest.InvalidationRetiresEntriesAndCancelsInflightPublication
             :272 expected retainedBytes 264, got 528;
             :275 expected 0, got 264.
             All 11 tests ran; the remaining nine passed, with no skips.
```

Both final isolated runs and their owning-suite runs exited 1 at assertions.
Restored `sessionCache.cpp` from its exact pre-mutation copy; `cmp` and
`git diff --exit-code -- src/arbiterAI/sessionCache.cpp` both passed.
No production mutation is part of the step's diff. No existing test was
modified; no new schema/constant/reference test needs a falsification exception.

## Restored verification

All five builds passed: initial baseline, each of the three independent
mutation builds (including the rejected experiment), and the final restored
build. Every build used `mm run --lock gpu -- ./build.sh`.

```text
./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step1-restored-cache.xml
11 passed, zero skipped or failed.

mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step1-final-all.xml
1146 tests: 906 passed, 240 skipped, zero failures; exit 0.
```

The ordinary gate ran with no model references fetched or fixture variables
added by this step. Its skips include unavailable model fixtures and the opt-in
session-cache benchmark. Both new tests ran and passed in the full gate.
This is baseline regression evidence, not real-model affinity evidence; the
latter is still required in the later integration steps.

Original/restored `sessionCache.cpp` SHA-256:
`f8927cee443ce7812fdb39d9bdefffa0176d4882966ff58d2eb9959594bf9c75`.
Logs, XML, original source copy and restoration hashes are retained under
`$MM_TASK_DIR` with the `step1-` prefix. The commit contains only the two
model-free baseline tests and this integration/evidence document.

## Step 2: request/config/provider plumbing

`CompletionRequest::prompt_cache_key` and `ChatConfig::promptCacheKey` are
optional strings. Their JSON mapping preserves absent, explicitly empty and
opaque nonempty values, clears an old value when decoding an absent field,
and rejects non-string values through the existing JSON type-error convention.
`ChatClient::buildRequest` selects an explicitly supplied request key before
the configured default, including an empty override. Both call modes use this
path; the internal session ID is not used as a key.

Only OpenAI's explicit request-body serializer gains this field. Hermetic
loopback capture checks both call modes and all three presence states, with
no `x-session-affinity` header. Anthropic, DeepSeek and OpenRouter retain their
separate serializers without forwarding this field.

### Test-first propagation evidence

Starting commit: `2ced03a`. The first build added the new optional member
declarations and tests only; all JSON/dispatch/identity behavior was unchanged.
This is a compilable behavior baseline, not a compile-error falsification.
`/mm/task/step2-baseline.patch` preserves that exact baseline. Line references
in these baseline blocks refer to the starting commit, before the declarations.
The isolated and owning-file commands below all exited 1 at assertions; none
skipped or failed during collection/setup.

```text
test: CompletionRequestJson.PromptCacheKeyRetainsAbsentEmptyAndOpaqueValues
break: unchanged baseline src/arbiterAI/arbiterAI.h:789,818
       to_json/from_json have no prompt_cache_key mapping; add member declaration only.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=CompletionRequestJson.PromptCacheKeyRetainsAbsentEmptyAndOpaqueValues --gtest_output=xml:/mm/task/step2-baseline-request-isolated.xml
failed with: tests/arbiterAITests.cpp:400 expected optional(""), got nullopt;
             :404 expected JSON prompt_cache_key:"", field absent;
             :407 expected has_value false after absent decode, got true;
             :414 expected type_error for each non-string, got no exception.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.*:CompletionRequestJson.*:CompletionThinking.*:ArbiterAIMultimodalTest.*:VersionInfoTest.* --gtest_output=xml:/mm/task/step2-baseline-arbiter-file.xml
also failed: none. 26 ran, 25 passed, only this test failed.
```

```text
test: ChatConfigJson.PromptCacheKeyRetainsAbsentEmptyAndOpaqueValues
break: unchanged baseline src/arbiterAI/chatClient.h:53,70
       to_json/from_json have no prompt_cache_key mapping; add member declaration only.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatConfigJson.PromptCacheKeyRetainsAbsentEmptyAndOpaqueValues --gtest_output=xml:/mm/task/step2-baseline-config-isolated.xml
failed with: tests/chatClientTests.cpp:168 expected optional(""), got nullopt;
             :172 expected JSON prompt_cache_key:"", field absent;
             :175 expected has_value false after absent decode, got true;
             :182 expected type_error for each non-string, got no exception.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClient*:ChatConfigJson.* --gtest_output=xml:/mm/task/step2-baseline-chat-file.xml
also failed: ChatClientAffinityTest.RequestOverridesConfiguredKeyInBothModesWithoutExportingSessionId.
             19 ran, 17 passed, those two failed.
```

```text
test: ChatClientAffinityTest.RequestOverridesConfiguredKeyInBothModesWithoutExportingSessionId
break: unchanged baseline src/arbiterAI/chatClient.cpp:294
       buildRequest maps cache_prompt but has no prompt_cache_key assignment.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientAffinityTest.RequestOverridesConfiguredKeyInBothModesWithoutExportingSessionId --gtest_output=xml:/mm/task/step2-baseline-client-isolated.xml
failed with: tests/chatClientTests.cpp:211,214 expected optional("") or
             optional("request-key") for explicit overrides, got nullopt in both modes;
             configured-only optional("Task/A aB") also became nullopt.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClient*:ChatConfigJson.* --gtest_output=xml:/mm/task/step2-baseline-chat-file.xml
also failed: ChatConfigJson.PromptCacheKeyRetainsAbsentEmptyAndOpaqueValues.
             19 ran, 17 passed, those two failed.
```

```text
test: HttpClientTest.OpenAIPromptCacheKeyUsesBodyInBothModesIncludingExplicitEmpty
break: unchanged baseline src/arbiterAI/providers/openai.cpp:312
       createRequestBody maps priority but has no prompt_cache_key assignment.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=HttpClientTest.OpenAIPromptCacheKeyUsesBodyInBothModesIncludingExplicitEmpty --gtest_output=xml:/mm/task/step2-baseline-wire-isolated.xml
failed with: tests/httpClientTests.cpp:102 expected contains("prompt_cache_key")
             true for explicit empty input, got false on the captured POST body.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=HttpClientTest.* --gtest_output=xml:/mm/task/step2-baseline-http-file.xml
also failed: none. Three ran, two passed, only this test failed.
```

### Cache identity and unsupported-provider falsification

After implementing the propagation mappings, the unchanged
`CacheManager::generateKey` still hashed the newly serialized affinity field.
Before adding the exclusion, both response-cache regressions failed at
assertions in isolation and in their respective owning files. The tests cover
global single/batch lookup and ChatClient's session cache, including a matrix
of absent, empty and differently cased keys. They assert provider-call counts
to establish that cache hits bypass inference dispatch; engine-state timing
evidence remains for the later engine steps.

The unsupported-provider test first passed against unchanged serializers.
For its falsification only, inserted the two-line forwarding branch below
into Anthropic. The cache baseline and provider mutation were present in the
same build but touch independent behaviors/files; their owning-file results
are recorded separately. `/mm/task/step2-cache-and-provider-break.patch`
preserves this build's source state.

```text
test: ArbiterAITest.PromptCacheKeysShareResponseCacheWithoutProviderDispatch
break: unchanged baseline src/arbiterAI/cacheManager.cpp:123
       nlohmann::json j = request; (new serializers enabled, no key exclusion yet).
       To replay on the final implementation, remove only j.erase("prompt_cache_key").
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.PromptCacheKeysShareResponseCacheWithoutProviderDispatch --gtest_output=xml:/mm/task/step2-cache-and-provider-break-global-isolated.xml
failed with: tests/arbiterAITests.cpp:377 expected "cached without inference",
             got "reply" when looking up empty after storing absent;
             :378 expected completionCalls 0, got 1;
             :381,382 batch likewise returned "reply" and calls 1 instead of 0.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.*:CompletionRequestJson.*:CompletionThinking.*:ArbiterAIMultimodalTest.*:VersionInfoTest.* --gtest_output=xml:/mm/task/step2-cache-and-provider-break-arbiter-file.xml
also failed: none. 26 ran, 25 passed, only this test failed.
```

```text
test: ChatClientAffinityTest.ResponseCacheHitIgnoresKeyWithoutProviderDispatch
break: unchanged baseline src/arbiterAI/cacheManager.cpp:123
       nlohmann::json j = request; (new serializers enabled, no key exclusion yet).
       To replay on the final implementation, remove only j.erase("prompt_cache_key").
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientAffinityTest.ResponseCacheHitIgnoresKeyWithoutProviderDispatch --gtest_output=xml:/mm/task/step2-cache-and-provider-break-session-isolated.xml
failed with: tests/chatClientTests.cpp:248 expected fromCache true, got false;
             :250 expected completionCalls 1, got 2 on the first changed key;
             :253 expected cachedResponseCount 4, got 1.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClient*:ChatConfigJson.* --gtest_output=xml:/mm/task/step2-cache-and-provider-break-chat-file.xml
also failed: none. 19 ran, 18 passed, only this test failed.
```

```text
test: ProviderTest.UnsupportedCloudProvidersOmitPromptCacheKey
break: src/arbiterAI/providers/anthropic.cpp:20
       immediately after body["stream"]=streaming; insert:
       if(request.prompt_cache_key.has_value())
           body["prompt_cache_key"]=request.prompt_cache_key.value();
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ProviderTest.UnsupportedCloudProvidersOmitPromptCacheKey --gtest_output=xml:/mm/task/step2-cache-and-provider-break-provider-isolated.xml
failed with: tests/providerTests.cpp:46 expected contains("prompt_cache_key")
             false, got true for both call modes and empty/nonempty inputs.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ProviderTest.* --gtest_output=xml:/mm/task/step2-cache-and-provider-break-provider-file.xml
also failed: none. Six ran, five passed, only this test failed.
```

All six commands exited 1 at assertions, with no skips. Restored Anthropic
from the exact pre-mutation byte copy; equality and
`git diff --exit-code -- src/arbiterAI/providers/anthropic.cpp` passed.
Original/restored SHA-256:
`43901a9f68131741eada900f67e8f6d1ddf3eaf9ca4fdb9b0514c4cf70622d1b`.
No temporary mutation remains. No existing test was modified; all seven new
tests have assertion-level receipts, so no schema/constant/reference exception
is needed.

The final identity change erases only `prompt_cache_key` from the serialized
request before hashing. It preserves the existing session scope, message/image
identity and other request options. No response-cache hit adds a dispatch or
an affinity publication hook. All seven tests use existing CMake sources and
are selected by the new feature-owned API contract step in normal CI.

### Step 2 restored verification

All three builds passed using `mm run --lock gpu -- ./build.sh`: declarations
and tests first, propagation plus the narrow provider mutation, and final
restoration plus response-cache exclusion.

```text
./build/linux_x64_debug/arbiterai_tests --gtest_filter='CompletionRequestJson.PromptCacheKey*:ChatConfigJson.PromptCacheKey*:ChatClientAffinityTest.*:HttpClientTest.OpenAIPromptCacheKey*:ArbiterAITest.PromptCacheKeys*:ProviderTest.UnsupportedCloudProvidersOmitPromptCacheKey' --gtest_output=xml:/mm/task/step2-final-focused.xml
7 passed, zero skipped/failed; exit 0. This is the normal CI feature filter.

./build/linux_x64_debug/arbiterai_tests --gtest_filter='ArbiterAITest.*:CompletionRequestJson.*:CompletionThinking.*:ArbiterAIMultimodalTest.*:VersionInfoTest.*:ChatClient*:ChatConfigJson.*:HttpClientTest.*:ProviderTest.*' --gtest_output=xml:/mm/task/step2-final-owning-files.xml
54 passed, zero skipped/failed; exit 0.

mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step2-final-all.xml
1153 tests: 913 passed, 240 skipped, zero failures/errors; exit 0.
All seven new tests completed and passed in the full gate.
```

Final stdout logs were captured with `tee` under the same names as the XML,
using `.log` instead of `.xml` and shell `pipefail`. The 240 skips are existing
fixture-dependent/opt-in tests (models, live-server/network tests and the cache
benchmark). No model reference was fetched and no real-model affinity evidence
is claimed in this API-only step; that evidence remains required later.

Inspected both unstaged and staged diffs before committing; the temporary
Anthropic forwarding branch is absent. Raw isolated/owning-file failure
logs/XML, baseline patches, the runner and exact restoration bytes/hash are
retained under `$MM_TASK_DIR` with the `step2-` prefix and attached as
`1105-step2-evidence.tar.gz`.

Unrelated source-only finding filed as issue #1123: existing
`ChatConfig::cachePrompt` serializes but does not decode from JSON.
It is unchanged in this feature step.

## Step 3: HTTP resolution and validation

The shared server parser resolves `prompt_cache_key` before the optional
HTTP fallback. The route invokes it before model lookup/loading, scheduler
submission or SSE setup. Header lookup uses cpp-httplib's case-insensitive
header API, while key values are copied unchanged. Only the effective value
is checked; a present body field prevents even reading the ignored header.
Neither key values nor invalid input contents are added to ordinary logs.

Step 3 test-first assertion-level falsification. Starting commit ad4693d.
Only tests/chatRequestTests.cpp was changed for the baseline build; no
production mappings, validators or route order were changed. The exact diff
is step3-baseline.patch. The isolated runs and owning-file run all exited 1
on assertions, not build/setup/collection failures.

```text
test: ChatAffinityHttpTest.PromptCacheKeyPrecedenceReachesProviderInBothModes
break: unchanged baseline src/server/routes.cpp:1809 (ad4693d): no prompt_cache_key/body or x-session-affinity parsing before request construction/dispatch.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatAffinityHttpTest.PromptCacheKeyPrecedenceReachesProviderInBothModes --gtest_output=xml:/mm/task/step3-baseline-valid-isolated.xml
failed with: tests/chatRequestTests.cpp:160 expected optional("") for empty header, got nullopt; expected optional("Task/A aB") for header and optional("Body/A aB") for body, got nullopt. 24 assertion failures across both modes, including explicit-empty, ignored overlong fallback, byte-limit, UTF-8 and opaque-body cases.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatRequestTest.*:ChatRequestLora.*:ChatAffinityHttpTest.* --gtest_output=xml:/mm/task/step3-baseline-owning-file.xml
also failed: ChatAffinityHttpTest.InvalidPromptCacheKeyRefusesBeforeVariantLoadQueueOrSse. 16 ran, 14 passed, only the two new tests failed; zero skips/errors.
```

```text
test: ChatAffinityHttpTest.InvalidPromptCacheKeyRefusesBeforeVariantLoadQueueOrSse
break: unchanged baseline src/server/routes.cpp:1809 (ad4693d): absent key validation allows the existing variant load and dispatch paths to run.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatAffinityHttpTest.InvalidPromptCacheKeyRefusesBeforeVariantLoadQueueOrSse --gtest_output=xml:/mm/task/step3-baseline-invalid-isolated.xml
failed with: tests/chatRequestTests.cpp:211 expected HTTP 400 for body prompt_cache_key:null with valid fallback, got 200; :216 expected OpenAI error object, got completion; :225 expected getModelState("text-model").has_value() false before any load, got true. 58 assertion failures. The unchanged baseline also reaches SSE on its first streaming invalid variant request; :215 expects a JSON object but its SSE body is not one, ending this test before its final queue/provider assertions. This is an assertion failure after real HTTP dispatch, not a parse exception or fixture failure. The restored implementation must complete the entire matrix and final queue/provider assertions.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatRequestTest.*:ChatRequestLora.*:ChatAffinityHttpTest.* --gtest_output=xml:/mm/task/step3-baseline-owning-file.xml
also failed: ChatAffinityHttpTest.PromptCacheKeyPrecedenceReachesProviderInBothModes. 16 ran, 14 passed, only the two new tests failed; zero skips/errors.
```

No temporary production mutation was used for these test-first receipts;
there was nothing to restore. No existing test was modified. No schema,
constant or reference test requires an exception. The runner and raw logs/XML
are retained under $MM_TASK_DIR with the step3- prefix.

### Step 3 implementation verification

Both builds used `mm run --lock gpu -- ./build.sh` and passed: the
unchanged-production test-first baseline, then the production parser/route.
Build logs are `step3-baseline-build.log` and
`step3-implementation-build.log` under `$MM_TASK_DIR`.

```text
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ChatAffinityHttpTest.*:ChatRequestTest.*:ChatRequestLora.*' --gtest_output=xml:/mm/task/step3-final-owning-file.xml
16 passed, zero skips/failures/errors; exit 0.

./build/linux_x64_debug/arbiterai_tests --gtest_filter='CompletionRequestJson.PromptCacheKey*:ChatConfigJson.PromptCacheKey*:ChatClientAffinityTest.*:HttpClientTest.OpenAIPromptCacheKey*:ArbiterAITest.PromptCacheKeys*:ProviderTest.UnsupportedCloudProvidersOmitPromptCacheKey:ChatAffinityHttpTest.*' --gtest_output=xml:/mm/task/step3-final-focused.xml
9 passed, zero skips/failures/errors; exit 0. This is the normal CI feature filter.
```

The valid-input test completes 26 real HTTP requests across both call modes:
absence, empty fallback, case-insensitive header names, case-sensitive values,
body precedence, ignored oversized fallback, ASCII/UTF-8 256-byte limits,
embedded NUL and unchanged whitespace in body values. The invalid-input test
completes all 36 real HTTP requests across a mock variant and local model,
ordinary and streaming modes: null, boolean, integer, float, array, object,
257-byte body/header values and a 258-byte UTF-8 string. Every refusal has
OpenAI error fields and ordinary JSON rather than SSE/chunked transfer. Both
runtime entries remain absent; the scheduler's two sentinel IDs are consecutive
and provider calls remain zero. A following health request still succeeds.

No model files are needed for this HTTP boundary evidence. Real-engine
selection, protection, relocation and scheduled/direct-library correctness
remain required in the later engine/integration steps; HTTP success is not
claimed as evidence of KV affinity.

### Step 3 pending full gate (run 34576)

```text
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step3-final-all.xml
NOT RUN: lock request remained queued for more than ten minutes.
```

At 2026-12-20 07:30 UTC, task 1108 / run 34551 held `gpu` 1/1,
lease `7af7188bdc12`, since 07:19:45 UTC, for
`./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaCacheLookupAgreement...`.
`mm lock status` returned `worker: {}`, so worker version/release were not
available. The captured status is `step3-full-gate-lock-status.json` in the
attached evidence. This run's gate request queued at 07:20:08 UTC. After the
bounded wait, the agent sent SIGTERM only to its own waiting `mm run` PID 575;
mm reported cancellation while waiting and exited 143. The test binary never
started: its stdout log is empty and no full-gate XML exists. This is a pending
gate, not a test failure or successful regression result. No full-suite skip or
pass counts are claimed for step 3.

Both builds and all required assertion-level test-first receipts are complete.
There were no temporary production mutations and no changed existing tests.
Unstaged and staged diffs were inspected before commit. Step 3 remains open
until a subsequent run obtains the lock, runs the full gate, records its
results and ticks the step; it must not proceed to step 4 first.

### Step 3 full gate completed (run 34661)

The resumed run obtained the GPU lock and completed the pending gate on the
unchanged implementation commit `ef85281`:

```text
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step3-resumed-all.xml > /mm/task/step3-resumed-all.log
exit 0; 1155 tests from 159 suites; 915 passed, 240 skipped,
zero failures/errors/disabled tests; 142.638 seconds.
```

The 240 skips include unavailable model fixtures and opt-in live-server
checks. They are not evidence of real-engine affinity; that evidence remains
required in the later engine/integration steps. Both new HTTP tests passed in
this full gate, with their earlier isolated and owning-file assertion-level
falsification receipts unchanged. No source or test changes, temporary
mutations, model downloads or inference claims were added in this resumed run.
The stdout log and Google Test XML are retained under `$MM_TASK_DIR` and
attached as `1105-step3-full-gate-evidence.tar.gz`. Step 3 is now verified;
step 4 is the next implementation step.

## Step 4: engine publication and load-time timing foundation

`SessionCache::Affinity` is entry-owned value metadata, not a cache or a key-to-slot
registry. Its identity/order is the engine-thread start serial (`Slot::jobSerial`),
scoped by the owning engine generation. Only a nonempty caller key, enabled
`cache_prompt`, successful completion and a nonempty valid confirmed record can
publish it. It stores successful-use time separately from replacement `lastUsed`.
The engine uses a controllable `steady_clock` source for publication. Copies retain
identity/time; expiry and a zero protection duration leave identity intact.
`preferredTo` compares engine request order, not completion time, and equal-order
copies cannot supersede one another. No per-key tombstones or location pointers
are allocated. Later selection steps will resolve preference over surviving entries.

`Llama::prepareGeneration` copies the optional request key for both direct library
and scheduled work. `start`, failed-restore discard, record invalidation and stop
clear resident ownership alongside destructive state changes. Existing cancelled
and safely failed confirmed-cell retention is preserved, without granting affinity.
Each engine gets a fresh generation even with no shared cache attached.

The registry adds load-time integer `prompt_cache_affinity_protection_seconds`,
minimum 0, default 300. Both fresh engine construction and Ready promotion receive
its resolved value. Schema and dashboard fixture updates were taken from actual
`runtimeOptionsSchema()` / `runtimeOptionCatalog()` output produced by their
existing equality tests, rather than a second option definition. The normal CI
contract selector includes the new policy, HTTP, option and real-engine tests.

This step does **not** implement named selection, protected destination choice,
host metadata admission/accounting or protected shared-cache eviction. Those are
steps 5–7. The metadata remains resident-only until the shared-entry lifecycle step.

### Step 4 test-first and generated-reference receipts

The first build added the metadata helper and new tests, with the runtime-option
registry unchanged. No existing test source assertions were edited.

```text
test: RuntimeOptionsRegistryTest.AffinityProtectionIsLoadTimeWithZeroAndDefault300
break: unchanged baseline ae76df9, src/arbiterAI/runtimeOptions.cpp:84;
       no prompt_cache_affinity_protection_seconds registry entry.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RuntimeOptionsRegistryTest.AffinityProtectionIsLoadTimeWithZeroAndDefault300 --gtest_output=xml:/mm/task/step4-option-baseline-isolated.xml
failed with: tests/runtimeOptionsTests.cpp:174 expected spec != nullptr, got NULL.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptions*' --gtest_output=xml:/mm/task/step4-option-baseline-suite.xml
also failed: none. 17 ran; 16 passed, only the named test failed.
```

After registration, the unchanged checked-in schema and fixture were deliberately
run before generating their new entries. These are reference comparisons; their
actual mismatches were observed at assertions, including owning suites.
To replay those owning-suite baselines on this step's implementation, use both
`schemas/model_config.schema.json` and the dashboard runtime-options fixture from
`ae76df9`, keep the new registry entry, and rebuild (the schema is embedded at build
time). The fixture and schema omissions are independent parts of that baseline;
the reported collateral failures include both, rather than attributing all three
failures to one property.

```text
test: RuntimeOptionsRegistryTest.DashboardFixtureMatchesTheCatalog
break: src/dashboard/tests/fixtures/runtimeOptions.json:295;
       unchanged fixture has no new option, while the registry now does.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RuntimeOptionsRegistryTest.DashboardFixtureMatchesTheCatalog --gtest_output=xml:/mm/task/step4-fixture-baseline-isolated.xml
failed with: tests/runtimeOptionsTests.cpp:458 fixture/catalog equality;
             actual fixture has 63 entries, expected catalog has 64 including
             prompt_cache_affinity_protection_seconds (default 300/minimum 0).
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptions*' --gtest_output=xml:/mm/task/step4-fixture-baseline-suite.xml
also failed: RuntimeOptionsRegistryTest.EveryRegisteredOptionRoundTrips;
             RuntimeOptionsRegistryTest.AffinityProtectionIsLoadTimeWithZeroAndDefault300.
             17 ran, 14 passed, those three failed.
```

```text
test: ModelConfigSchemaTest.SchemaRuntimeOptionsMatchRegistry
break: schemas/model_config.schema.json:427;
       unchanged schema has no new property, while the registry now does.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelConfigSchemaTest.SchemaRuntimeOptionsMatchRegistry --gtest_output=xml:/mm/task/step4-schema-baseline-isolated.xml
failed with: tests/modelConfigSchemaTests.cpp:141 schema/registry equality;
             expected property prompt_cache_affinity_protection_seconds with
             integer type, minimum 0, maximum 2147483647, default 300;
             property absent from actual embedded schema.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigSchemaTest.*' --gtest_output=xml:/mm/task/step4-schema-baseline-suite.xml
also failed: none. 8 ran, 7 passed, only the named test failed.
```

```text
test: RuntimeOptionsRegistryTest.EveryRegisteredOptionRoundTrips
break: schemas/model_config.schema.json:427;
       unchanged schema rejects the newly registered option in model configs.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RuntimeOptionsRegistryTest.EveryRegisteredOptionRoundTrips --gtest_output=xml:/mm/task/step4-registry-roundtrip-baseline-isolated.xml
failed with: tests/runtimeOptionsTests.cpp:167 expected configRoundTrip(sample)
             to equal sample (including prompt_cache_affinity_protection_seconds:1),
             actual {} because model config validation rejects the new field.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptions*' --gtest_output=xml:/mm/task/step4-fixture-baseline-suite.xml
also failed: RuntimeOptionsRegistryTest.AffinityProtectionIsLoadTimeWithZeroAndDefault300;
             RuntimeOptionsRegistryTest.DashboardFixtureMatchesTheCatalog.
             17 ran, 14 passed, those three failed.
```

### Step 4 narrow production mutations

Each mutation uses saved full pre-mutation contents, restored byte-for-byte before
the next mutation group. Independent mutations in the first group touch separate
owning suites: publication forwarding, success eligibility and the option minimum.
Their exact patch and saved originals accompany the raw logs. The mutation group's
owning-suite failures below are measured, not inferred.

```text
test: SessionAffinityTest.OnlySuccessfulKeyedReusableStatePublishes
break: src/arbiterAI/sessionCache.cpp:52;
       ||!cachePrompt||!success||!valid -> ||!cachePrompt||!valid
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionAffinityTest.OnlySuccessfulKeyedReusableStatePublishes --gtest_output=xml:/mm/task/step4-success-break-isolated.xml
failed with: tests/sessionCacheTests.cpp:26 expected completed("A",7,true,false,true,now)
             false, got true: failed work published ownership.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step4-success-break-suite.xml
also failed: SessionAffinityTest.RequestOrderWinsRegardlessOfCompletionOrderWithoutTombstones
             (failed newer publication unexpectedly beats valid order 8).
             14 ran, 12 passed, those two failed.
```

```text
test: RuntimeOptionsHttpTest.InvalidAffinityProtectionIsRejectedBeforeModelLoad
break: src/arbiterAI/runtimeOptions.cpp:87;
       new spec RuntimeOptionApply::LoadTime,300,{},0,{}
       -> RuntimeOptionApply::LoadTime,300,{},-1,{}
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RuntimeOptionsHttpTest.InvalidAffinityProtectionIsRejectedBeforeModelLoad --gtest_output=xml:/mm/task/step4-http-minimum-break-isolated.xml
failed with: tests/runtimeOptionsTests.cpp:77 for input -1, expected error.code
             "invalid_runtime_option", got "model_not_found"; :78 expected the
             error message to identify the option, got no matching substring.
             The accepted invalid value reached model resolution.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptions*' --gtest_output=xml:/mm/task/step4-http-minimum-break-suite.xml
also failed: RuntimeOptionsRegistryTest.AffinityProtectionIsLoadTimeWithZeroAndDefault300;
             RuntimeOptionsRegistryTest.DashboardFixtureMatchesTheCatalog.
             17 ran, 14 passed, those three failed.
```

The real-engine runs use `mm ref get stories15m-moe-restored`, specifically
`/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf`, as
`AFFINITY_MODEL_PATH`. They run actual text inference with four CPU threads under
the required GPU lock. They do not assert model-specific text or latency.

```text
test: LlamaSessionAffinityTest.SuccessfulPublicationUsesControlledClockInLibraryAndScheduler
break: src/arbiterAI/providers/llama.cpp:1323;
       remove generation->promptCacheKey=request.prompt_cache_key;
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaSessionAffinityTest.SuccessfulPublicationUsesControlledClockInLibraryAndScheduler --gtest_output=xml:/mm/task/step4-propagation-break-final-isolated.xml
failed with: tests/llamaProviderTests.cpp:5708 expected direct.key "Task/A aB",
             got ""; :5709 expected order > 0, got 0; :5710 expected successfulUse
             123 seconds, got epoch; :5718 expected scheduled.key "task/a AB",
             got ""; :5719 expected newer order, got 0; :5720 expected 143 seconds,
             got epoch; :5732 expected successful keyed publication, got false.
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step4-propagation-break-final-suite.xml
also failed: none. Both ran, the fresh/Ready option test passed; only this test failed.
```

An earlier isolated propagation run also failed on the intended assertions, but its
first owning-suite attempt was intentionally stopped with SIGTERM (from our shell)
while a new option test incorrectly requested changed load-time settings and
expected the engine to remain unchanged. The runtime correctly takes its explicit
reload path for changed settings. That incomplete run is not a receipt. The kept
option test instead reloads matching settings, proves the loaded engine stays the
same, and checks fresh/Ready construction for absent/default, zero and 17 seconds.
The final isolated and owning propagation commands above were rerun with that
corrected test and completed at assertions.

```text
test: SessionAffinityTest.RequestOrderWinsRegardlessOfCompletionOrderWithoutTombstones
break: src/arbiterAI/sessionCache.cpp:59;
       order>other.order -> order<other.order
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionAffinityTest.RequestOrderWinsRegardlessOfCompletionOrderWithoutTombstones --gtest_output=xml:/mm/task/step4-order-break-isolated.xml
failed with: tests/sessionCacheTests.cpp:51 expected newer.preferredTo(older)
             true, got false; :52 expected older.preferredTo(newer) false, got true.
             Order 8 completed at 123s; order 7 completed later at 132s.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step4-order-break-suite.xml
also failed: none. 14 ran, 13 passed, only the named test failed.
```

```text
test: LlamaSessionAffinityTest.ProtectionOptionReachesFreshAndReadyEngines
break: src/arbiterAI/modelRuntime.cpp:723;
       Ready constructor argument
       it->second.activeOptions.promptCacheAffinityProtectionSeconds.value_or(300)
       -> 300
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaSessionAffinityTest.ProtectionOptionReachesFreshAndReadyEngines --gtest_output=xml:/mm/task/step4-ready-break-isolated.xml
failed with: tests/llamaProviderTests.cpp:5758 expected promoted engine duration 0
             and 17 in the respective cases, got 300 in each. Fresh construction
             and matching loaded-engine calls retained the correct values.
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step4-ready-break-suite.xml
also failed: none. Both ran; library/scheduler publication passed, only this test failed.
```

```text
test: SessionAffinityTest.SuccessfulUseExpiresWithoutErasingIdentityOrRefreshingCopies
break: src/arbiterAI/sessionCache.cpp:64;
       now-successfulUse<std::chrono::seconds(seconds)
       -> now-successfulUse<=std::chrono::seconds(seconds)
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionAffinityTest.SuccessfulUseExpiresWithoutErasingIdentityOrRefreshingCopies --gtest_output=xml:/mm/task/step4-expiry-break-isolated.xml
failed with: tests/sessionCacheTests.cpp:37 expected protection false at exactly
             successfulUse+300 seconds, got true. Identity and original timestamp
             assertions still passed.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step4-expiry-break-suite.xml
also failed: none. 14 ran, 13 passed, only the named test failed.
```

All seven new runner-selectable tests have completed isolated and owning-suite
assertion-level falsification. The generated-reference checks above also have
observed failures. No new/changed test needs an unfalsifiable-test exception.
All four mutated production files were restored to saved full contents and
compared byte-for-byte. `git diff --check` passed and the empty staged diff was
inspected before rebuilding the restored implementation. No temporary mutation
is part of the feature diff.

### Step 4 restored verification

Six `mm run --lock gpu -- ./build.sh` invocations completed successfully, including
the final build after all mutations were restored. The final implementation passed:

```text
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionAffinityTest.*:RuntimeOptionsHttpTest.InvalidAffinityProtectionIsRejectedBeforeModelLoad:RuntimeOptionsRegistryTest.AffinityProtectionIsLoadTimeWithZeroAndDefault300:LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step4-final-focused.xml
7 ran, 7 passed, 0 skipped/failed.

mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*:RuntimeOptions*:ModelConfigSchemaTest.*:LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step4-final-owning.xml
41 ran, 41 passed, 0 skipped/failed.
```

The model-free owning subset also passed independently: 39/39, no skips/failures
(`step4-final-cpu-owning.xml`). Both real-model cases ran in the restored focused
and owning runs; neither result relies on a missing-model skip. These real-engine
checks prove propagation, successful publication, empty/disabled behavior, generation
cleanup and option plumbing. They do not prove named selection or shared relocation,
which are not implemented in this step.

The full gate completed successfully on implementation commit `3030e63`:

```text
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step4-final-all.xml
Exit 0. 1162 tests / 161 suites: 922 passed, 240 skipped, 0 failures/errors.
```

All seven new tests ran and passed in the full gate, including both actual-model
cases. The 240 existing skips are not claimed as affinity evidence. Full named
selection, relocation, pressure eviction and concurrency-race evidence remains
for the implementation and adversarial steps that follow.

The falsification manifest (`step4-falsification-manifest.json`) verifies all seven
new selectors have failed at assertions in isolated and completed owning runs,
with no skips. The evidence archive contains the exact mutation patches, saved
pre-mutation sources, build logs, isolated/owning failures, restored focused/owning
passes, full-gate log/XML and a machine-readable final summary. Final unstaged and
staged source diffs were inspected before the implementation commit; no temporary
mutation was committed. Step 4 is complete; step 5 is next.

### Step 5 preparation — hardware access pending (run 34697)

This run prepared four real-engine resident policy tests and a proposed bounded
resident lookup/destination-policy implementation. Neither is retained in the
source tree: no build or test could run, so no assertion-level falsification or
passing result is claimed. Step 5 remains open.

`mm run --lock gpu -- ./build.sh` queued at 08:14:24 UTC on 2026-12-20 and was
cancelled by this run after ten minutes, still waiting. The lock holder throughout
was task #1108, run 34695, executing the full `arbiterai_tests` gate since
08:11:16 UTC. `mm lock status` exposed `worker: {}` without version/release fields.
The build command exited 143 with `cancelled while waiting for gpu`; its build
log is empty. No build, test or inference was started in this run.

Pending test patches, exact original/proposed production sources, a replay script
and handoff instructions are saved in the task evidence archive
`1105-step5-pending.tar.gz`. The prepared tests target named preference over a
longer prefix with zero protection, protected LRU/expiry behavior, common-prefix
pressure/all-protected LRU and busy/incompatible/cache-disabled fallback. They
still require baseline assertion failures (and a narrow busy-guard mutation for
any already-passing test), completed owning-suite runs, exact restoration and
restored focused/full verification before being retained. The normal CI selector
already includes `LlamaSessionAffinityTest.*`. Shared ownership and host selection
remain steps 6/7.

## Step 5 — resident named selection and soft destination protection

The implementation extends the actual `SlotEngine::assign`, `chooseSlot` and
`replacementSlot` paths. A bounded scan resolves the newest surviving successful
resident publication for a key, without storing a key-to-slot registry. It only
prefers an idle owner with `residentReuseLength()>0`; token, image, LoRA, draft and
rollback/checkpoint eligibility still apply. Assignment confirms rollback through
`keepResident` before reporting reuse. Failed rollback uses the existing discard
and valid-candidate fallback paths.

Ordinary resident candidates are restricted to unprotected idle destinations
first. If all idle capacity is protected, only the idle LRU protected destination
is eligible. Shared-cache lookup still compares actually restorable prefixes and
pins incoming state across outgoing admission. Named host ownership, accounting
and shared byte-budget protection remain steps 6/7; this step does not implement
a parallel snapshot cache or a scheduler registry.

Protection uses the controlled monotonic clock and resolved load-time option.
Selection does not update successful-use timestamps. Zero and expiry leave named
lookup active. The newer successful resident publication wins a key regardless
of completion timestamps; older surviving entries remain ordinary prefix
candidates. A busy named location cannot hold assignment when another idle slot
is available. No keys are logged.

The four new tests extend the existing `LlamaSessionAffinityTest` fixture. They
use two actual execution slots and the reference `stories15m-moe-restored`, fetched
with `mm ref get stories15m-moe-restored` in this run. Model weights are
`/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf`. Prefills run actual llama
inference with four CPU threads under the GPU lock; assertions use exact slot
IDs, controlled protection time, records and `SlotJob::cachedCells`, not latency,
sleeps or generated-text byte comparisons. Busy state and LoRA mismatch selection
are checked inside an engine-exclusive policy callback, without inferring against
synthetic busy state or malformed adapters; real concurrent and adapter mismatch
inference remain step 8. The existing normal CI selector already includes the
entire affinity suite; no new source/harness wiring was needed.

### Test-first resident selection/protection receipts

Starting commit: `717a1ad`. The baseline builds changed only the two test files;
production behavior was unchanged. The exact baseline test patch is
`step5-final-baseline.patch`; the subsequent fixed-clock revision of the
common-prefix/all-protected case has an additional isolated receipt below. Before the final baseline runner acquired the lock,
source implementation was installed for review while the baseline executable
remained unchanged. Its SHA-256 is saved in
`step5-final-baseline-binary.sha256`; no implementation build began until the
entire final baseline runner had finished. `strings` confirmed that this final
baseline executable includes the strengthened zero/expiry, key-case and actual
post-expiry host-restore assertions. Earlier preparation runs are retained as
supplementary logs, not substituted for the final receipts below.

```text
test: LlamaSessionAffinityTest.NamedResidentBeatsLongerPrefixWithZeroOrExpiredProtection
break: unchanged baseline src/arbiterAI/slotEngine.cpp:526 at 717a1ad
       chooseSlot ignores promptCacheKey and chooses the longer resident continuation;
       assign at :464 likewise has no named preference.
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter="LlamaSessionAffinityTest.NamedResidentBeatsLongerPrefixWithZeroOrExpiredProtection" --gtest_output="xml:/mm/task/step5-final-baseline-NamedResidentBeatsLongerPrefixWithZeroOrExpiredProtection.xml" > "/mm/task/step5-final-baseline-NamedResidentBeatsLongerPrefixWithZeroOrExpiredProtection.log"
failed with: tests/llamaProviderTests.cpp:5739 expected selected named slot 0, got 1;
             :5740 expected actually cached cells 4, got 7 for both caps and
             zero/expired 300-second protection. :5734 expected unrelated slot 1
             before expiry for 300 seconds, got 0. Ten assertion failures total.
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step5-final-baseline-owning.xml > /mm/task/step5-final-baseline-owning.log
also failed: LlamaSessionAffinityTest.ProtectedResidentSurvivesPressureUntilExpiry;
             LlamaSessionAffinityTest.CommonPrefixCannotDisplaceProtectionAndAllProtectedUsesLru.
             All six tests completed: these three failed; busy/fallback and the
             two existing publication/runtime tests passed; no skips/errors.
```

```text
test: LlamaSessionAffinityTest.ProtectedResidentSurvivesPressureUntilExpiry
break: unchanged baseline src/arbiterAI/slotEngine.cpp:445 at 717a1ad
       replacementSlot chooses ordinary empty/LRU, with no successful-use protection;
       chooseSlot at :526 likewise scans every idle destination.
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter="LlamaSessionAffinityTest.ProtectedResidentSurvivesPressureUntilExpiry" --gtest_output="xml:/mm/task/step5-final-baseline-ProtectedResidentSurvivesPressureUntilExpiry.xml" > "/mm/task/step5-final-baseline-ProtectedResidentSurvivesPressureUntilExpiry.log"
failed with: tests/llamaProviderTests.cpp:5759 expected C destination slot 1, got 0;
             :5761 expected A record {1,10,11,12} on slot 0, got C {3,30,31,32}.
             :5765 expected expired LRU destination 0, got 1. Fifteen assertion
             failures across caps, including post-expiry record/reuse assertions.
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step5-final-baseline-owning.xml > /mm/task/step5-final-baseline-owning.log
also failed: LlamaSessionAffinityTest.NamedResidentBeatsLongerPrefixWithZeroOrExpiredProtection;
             LlamaSessionAffinityTest.CommonPrefixCannotDisplaceProtectionAndAllProtectedUsesLru.
             All six tests completed: these three failed; busy/fallback and the
             two existing publication/runtime tests passed; no skips/errors.
```

```text
test: LlamaSessionAffinityTest.CommonPrefixCannotDisplaceProtectionAndAllProtectedUsesLru
break: unchanged baseline src/arbiterAI/slotEngine.cpp:484,526 at 717a1ad
       assign/chooseSlot scan every idle resident, with no unprotected-first or
       all-protected-LRU destination restriction.
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter="LlamaSessionAffinityTest.CommonPrefixCannotDisplaceProtectionAndAllProtectedUsesLru" --gtest_output="xml:/mm/task/step5-final-baseline-CommonPrefixCannotDisplaceProtectionAndAllProtectedUsesLru.xml" > "/mm/task/step5-final-baseline-CommonPrefixCannotDisplaceProtectionAndAllProtectedUsesLru.log"
failed with: tests/llamaProviderTests.cpp:5786 expected C destination slot 1, got 0;
             :5787 expected C cached cells 0, got 4 (protected A was reused);
             :5793 expected LRU A cached cells 4 under all-protected pressure,
             got 5 after the earlier wrong displacement. Ten assertions total.
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step5-final-baseline-owning.xml > /mm/task/step5-final-baseline-owning.log
also failed: LlamaSessionAffinityTest.NamedResidentBeatsLongerPrefixWithZeroOrExpiredProtection;
             LlamaSessionAffinityTest.ProtectedResidentSurvivesPressureUntilExpiry.
             All six tests completed: these three failed; busy/fallback and the
             two existing publication/runtime tests passed; no skips/errors.
```

### Busy-slot guard receipt and exact restoration

The busy/fallback test passed the unchanged baseline, so that result was not used
as falsification. The implemented six-test owning suite first passed with no
skips. Saved the exact final `slotEngine.cpp`, removed only the idle-state guard,
built, and ran the isolated selector and owning suite below.

```text
test: LlamaSessionAffinityTest.BusyIncompatibleAndCacheDisabledKeysUseOrdinaryFallback
break: src/arbiterAI/slotEngine.cpp:461
       return preferred&&preferred->state==SlotState::Idle&&residentReuseLength(*preferred, job)>0
       -> return preferred&&residentReuseLength(*preferred, job)>0
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.BusyIncompatibleAndCacheDisabledKeysUseOrdinaryFallback' --gtest_output=xml:/mm/task/step5-busy-break-isolated.xml > /mm/task/step5-busy-break-isolated.log
failed with: tests/llamaProviderTests.cpp:5812 expected selected slot 1 (idle),
             got slot 0 (the named entry temporarily marked busy).
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step5-busy-break-owning.xml > /mm/task/step5-busy-break-owning.log
also failed: none. All six completed; only this test failed. Five passed,
             zero skips/errors. Both commands exited 1 at the same assertion.
```

Restored `src/arbiterAI/slotEngine.cpp` with an exact copy of
`step5-before-busy-slotEngine.cpp`; `cmp` succeeded. Inspected the unstaged
production diff and the empty staged diff; the saved patches are
`step5-restored-production.patch` and `step5-restored-staged.patch`. The busy
mutation is separately preserved as `step5-busy-guard-mutation.patch` and is not
part of the implementation. No existing test body changed; the fixture's
parallel argument defaults to the existing single-slot setting. There are no
new schema/constant/reference tests needing a falsification exception.

### Frozen-clock all-protected LRU receipt

During final review, the common-prefix/all-protected test still used the real
clock for its five-minute protection window. Froze that clock explicitly, stopped
the first full-gate attempt with this run's own `kill -TERM` of its `mm run`
process (exit 143), and saved the incomplete log as
`step5-interrupted-full-before-clock.log`. That interrupted attempt is not a
passing gate or an assertion failure. Rebuilt with the following narrow mutation
to independently verify the all-protected half of the revised test:

```text
test: LlamaSessionAffinityTest.CommonPrefixCannotDisplaceProtectionAndAllProtectedUsesLru
break: src/arbiterAI/slotEngine.cpp:481, inside eligibleDestination
       insert ||residentProtected(replacement, now) between the pointer equality
       and the ordinary unprotected-pool condition. This allows any idle protected
       destination only when the replacement is protected, bypassing LRU restriction.
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.CommonPrefixCannotDisplaceProtectionAndAllProtectedUsesLru' --gtest_output=xml:/mm/task/step5-all-protected-break-isolated.xml > /mm/task/step5-all-protected-break-isolated.log
failed with: tests/llamaProviderTests.cpp:5794 expected LRU slot 0, got 1;
             :5795 expected actually reusable cells 4, got 5;
             :5796 expected slot 0 affinity key "D", got "A". The unprotected
             destination assertions passed. Six failures across both caps.
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step5-all-protected-break-owning.xml > /mm/task/step5-all-protected-break-owning.log
also failed: none. All six completed, only this test failed; five passed,
             zero skips/errors. Both commands exited 1 at the six assertions.
```

Restored the exact saved `step5-before-all-protected-slotEngine.cpp` with `cp`;
`cmp` against both that file and the pre-busy-mutation copy succeeded. The
unstaged production diff was empty and the staged source guard was inspected.
The final retained tests patch is `step5-final-retained-tests.patch`. Historical
assertion line numbers above refer to their actual receipt build; adding the
fixed clock shifts subsequent busy-test assertions by two lines.

### Restored verification

Eight `mm run --lock gpu -- ./build.sh` builds passed in this run: initial test-only
baseline, strengthened baseline, its explicit final-source rebuild, implementation,
busy-guard mutation, its exact restoration, fixed-clock all-protected mutation,
and its exact restoration. The explicit final-source baseline
rebuild ensures the executable includes all strengthened assertions, despite
edits made while the earlier baseline compile was running. No compile/import/
fixture failure is counted as falsification.

After restoration:

```bash
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.Named*:LlamaSessionAffinityTest.Protected*:LlamaSessionAffinityTest.Common*:LlamaSessionAffinityTest.Busy*' --gtest_output=xml:/mm/task/step5-final-focused.xml > /mm/task/step5-final-focused.log

mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*:SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step5-final-owning.xml > /mm/task/step5-final-owning.log

mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step5-final-all.xml > /mm/task/step5-final-all.log
```

Focused: **4/4 passed**, zero skips. Owning: **20/20 passed**, zero skips,
including unchanged cache ordering, pinning, invalidation and accounting tests.

Full gate: **1166 tests, 926 passed, 240 skipped, zero failures/errors**,
exit 0. The skip selector set exactly matches the step-4 full gate; none of the
four new cases skipped. These existing optional-fixture skips are not presented
as affinity, adapter, image or concurrent-request evidence. The six real-GGUF
affinity cases (four new plus the existing library/scheduler publication and
fresh/Ready tests) all ran.

`step5-falsification-manifest.json` verifies assertion-level isolated and completed
owning receipts for all four new selectors, including the final frozen-clock
all-protected case, and records the exact restored source hash.
`step5-test-summary.json` records focused/owning/full results and skip-set equality.
The `1105-step5-evidence.tar.gz` archive contains raw logs/XML, replay scripts and
patches, saved production sources, the intentionally interrupted first gate,
final staged diff and these receipts. Unstaged and staged diffs were inspected;
no temporary mutation is committed. Step 5 is complete. Shared-entry ownership,
accounting, named host selection and shared eviction remain steps 6/7; broader
concurrency/mismatch integration and product documentation remain steps 8/9.


## Step 6: shared-entry ownership and relocation

The starting tree was clean at `5760ce9`. Re-read the actual merged #1102
interfaces in `sessionCache.{h,cpp}` and `slotEngine.cpp` before editing:
`reserve` charges entry/arrays before allocation; `Reservation::commit` publishes
immutable entries; `Pin::failed` retires lookup state while retaining the charge
until final release; `invalidate` cancels the generation and pending admissions.
`saveSession` already admits before destructive mutation, `restoreSession` only
publishes after target/draft/rollback verification, and `discardSession` clears
the resident record. Engine-thread serialization and cache locking are unchanged.

Affinity now uses exact-sized shared key bytes plus order and successful-use
metadata inside the existing `Entry`. `sizeof(Entry)` and the key buffer are
charged by the existing reservation; no side index or tombstones exist.
`newestAffinityOrder` scans searchable entries within the generation under the
cache mutex without allocation. Resident selection/protection observes a newer
surviving host publication; equal resident copies have one canonical location
(the lowest slot ID) for protection. Last-copy retirement/eviction automatically
removes that host ownership. Restore copies the original publication only after
all state restoration succeeds; a move never calls the successful-completion
publication helper. Named host preference and soft byte-pressure eviction are
step 7, not claimed here.

### Test-first real-model falsification

Only the new test and private test-access helpers were present in the baseline
build; production was unchanged. Exact diff: `step6-baseline.patch`.

```text
test: LlamaSessionAffinityTest.SharedAdmissionAndRelocationPreserveSuccessfulPublication
break: unchanged baseline 5760ce9, src/arbiterAI/slotEngine.cpp:1002,1225:
       saveSession reserves without affinity; restoreSession publishes the record
       without restoring its affinity metadata.
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.SharedAdmissionAndRelocationPreserveSuccessfulPublication' --gtest_output=xml:/mm/task/step6-baseline-isolated.xml > /mm/task/step6-baseline-isolated.log 2> /mm/task/step6-baseline-isolated.err
failed with: tests/llamaProviderTests.cpp:5735 expected relocated.key "A", got "";
             :5736 expected order 1, got 0; :5737 expected successfulUse 123s,
             got epoch; :5738 expected protectedAt(422s,300) true, got false.
             The second save/discard/restore repeats the key/order/time failures
             at :5746-5748. Both actual restores kept exactly 6 cells as asserted.
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step6-baseline-owning.xml > /mm/task/step6-baseline-owning.log 2> /mm/task/step6-baseline-owning.err
also failed: none. 7 ran, 6 passed, only this selector failed; zero skips/errors.
```

No temporary production mutation was used for this baseline. No existing test
assertions were changed. The first implementation check exposed two test-authoring
mistakes: a pin was
reported as restored and then failed (reporting is intentionally one-shot), and
a policy lookup omitted `SlotJob::cachePrompt=true`. The accounting test now
uses a separate failure pin and checks that the remaining pin retains the charge;
the lookup explicitly enables reuse. `step6-implementation-{cache,focused}`
records those initial failures; neither is counted as falsification.

### Narrow mutation receipts

Every temporary edit is applied/reversed by `step6-mutate.py`, which saves the
exact prior bytes, writes a one-line replay patch and asserts byte-for-byte
restoration. The restored production and staged diffs are retained after each
mutation. CPU-only cache tests run directly in the provisioned container; builds
and real-model tests use `mm run --lock gpu`.

```text
test: SessionCacheTest.AffinityStorageIsChargedBeforeAdmissionAndUntilFinalPinRelease
break: src/arbiterAI/sessionCache.cpp:212
       ||!addArray(bytes, layout.affinityBytes, sizeof(char))
       -> ||!addArray(bytes, 0, sizeof(char))
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionCacheTest.AffinityStorageIsChargedBeforeAdmissionAndUntilFinalPinRelease' --gtest_output=xml:/mm/task/step6-charge-isolated.xml > /mm/task/step6-charge-isolated.log 2> /mm/task/step6-charge-isolated.err
failed with: tests/sessionCacheTests.cpp:115 expected ownedBytes 552, got 296;
             :118 expected rejection under the 551-byte cap, got admission;
             :123 expected reservedBytes 552, got 296; :140/145/147 expected
             retainedBytes 552, got 296; :151 expected peakOwnedBytes 552,
             got 296. The overflow assertion at :116 also fails (296 vs 0).
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step6-charge-owning.xml > /mm/task/step6-charge-owning.log 2> /mm/task/step6-charge-owning.err
also failed: none. 16 ran, 15 passed, only this selector failed; zero skips/errors.
```

The exact `sessionCache.cpp` saved before this mutation was restored, and both
unstaged and staged diffs inspected before the next mutation. Additional receipts
and final verification follow below.

```text
test: SessionCacheTest.AffinityOwnerFollowsSurvivingCopiesFailuresEvictionAndGeneration
break: src/arbiterAI/sessionCache.cpp:411
       if(entry->m_searchable&&entry->m_scope==scope&&entry->affinityKey()==key)
       -> if(entry->m_scope==scope&&entry->affinityKey()==key)
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionCacheTest.AffinityOwnerFollowsSurvivingCopiesFailuresEvictionAndGeneration' --gtest_output=xml:/mm/task/step6-retired-isolated.xml > /mm/task/step6-retired-isolated.log 2> /mm/task/step6-retired-isolated.err
failed with: tests/sessionCacheTests.cpp:180 expected newest surviving order 7,
             got 8 after both newer copies were retired but still pinned.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step6-retired-owning.xml > /mm/task/step6-retired-owning.log 2> /mm/task/step6-retired-owning.err
also failed: SessionCacheTest.AffinityStorageIsChargedBeforeAdmissionAndUntilFinalPinRelease
             at :143 (expected no owner/order 0 after retirement, got 7).
             16 ran, 14 passed, exactly these two failed; zero skips/errors.
```

Restored the exact prior `sessionCache.cpp` and also compared it with the
pre-accounting-mutation original (`cmp` passed). Staged and unstaged diffs were
inspected. Both receipts use the corrected two-pin fixture. No existing test
body/assertion was edited; the shared fixture's optional metadata argument
preserves its old empty-metadata behavior.

```text
test: LlamaSessionAffinityTest.NewestSharedOwnerAndDuplicateResidentLocationsStaySingular
break: src/arbiterAI/slotEngine.cpp:477
       other.id<slot.id&&other.affinity.key==slot.affinity.key
       -> false&&other.affinity.key==slot.affinity.key
       (drop only the equal-publication resident-copy suppression).
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.NewestSharedOwnerAndDuplicateResidentLocationsStaySingular' --gtest_output=xml:/mm/task/step6-duplicate-isolated.xml > /mm/task/step6-duplicate-isolated.log 2> /mm/task/step6-duplicate-isolated.err
failed with: tests/llamaProviderTests.cpp:5795 expected residentProtected(slot 1)
             false, got true for the second physical copy of the same publication.
             The host-newer-owner, last-copy-eviction, restored order/timestamp
             and subsequent canonical-location transfer assertions all passed.
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step6-duplicate-owning.xml > /mm/task/step6-duplicate-owning.log 2> /mm/task/step6-duplicate-owning.err
also failed: none. 8 ran, 7 passed, only this selector failed; zero skips/errors.
```

Restored the exact saved `slotEngine.cpp` and verified `cmp` against its original;
`sessionCache.cpp` also still matches both pre-mutation originals. Inspected
unstaged and staged source diffs after restoration. These four new tests have
assertion-level isolated and owning-suite receipts; there is no schema/constant/
reference-only exception and no unreported changed existing test. The normal CI
selectors already cover both owning files (`SessionCacheTest.*` and
`LlamaSessionAffinityTest.*`); no new source or harness needs CMake/CI wiring.

The real-model lifecycle tests invoke the production admission/restore/discard
hooks through private test access, under engine-thread exclusivity, to observe
metadata before a new inference can overwrite/refresh it. Actual rollback/state
position validation and the returned 6/4 kept-cell counts are used. This is
relocation/lifecycle evidence, not a claim that named host candidate preference
has been implemented; that remains step 7.


### Restored verification

Six `mm run --lock gpu -- ./build.sh` builds passed: test-only baseline,
implementation, accounting mutation, retired-owner mutation (including the
corrected lookup fixture), duplicate-location mutation, and exact restoration.
No build/import/fixture failure is counted as falsification.

```bash
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionCacheTest.Affinity*:LlamaSessionAffinityTest.SharedAdmission*:LlamaSessionAffinityTest.NewestShared*' --gtest_output=xml:/mm/task/step6-final-focused.xml > /mm/task/step6-final-focused.log 2> /mm/task/step6-final-focused.err

mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*:LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step6-final-owning.xml > /mm/task/step6-final-owning.log 2> /mm/task/step6-final-owning.err

mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step6-final-all.xml > /mm/task/step6-final-all.log 2> /mm/task/step6-final-all.err
```

Focused: **4/4 passed**, owning suites: **24/24 passed**, both with zero skips.
All eight real-GGUF affinity tests ran, including the unchanged direct-library/
scheduler publication and fresh/Ready construction cases.

Full gate: **1170 tests, 930 passed, 240 skipped, zero failures/errors**, exit 0.
The skipped selector set exactly matches step 5. These pre-existing optional
fixture skips are not cancellation, image/adapter, scheduler-race or named-host
preference evidence; adversarial integration remains step 8.

`step6-audit.py` verifies each isolated/owning failed selector set and the exact
restored source bytes; its outputs are `step6-falsification-manifest.json` and
`step6-test-summary.json`. The evidence archive includes raw logs/XML, one-line
replay patches, exact originals, command/exit records and the final staged diff.
Unstaged/staged diffs were inspected and temporary mutations are excluded.
The full gate cleaned its temporary test directories; only the intended seven
files remain changed. Step 6 is complete. Named host preference and soft shared
byte-pressure eviction remain step 7; broader adversarial evidence and product
documentation remain steps 8/9.

## Step 7: preferred host selection and soft shared eviction

The initial build retained the step-6 selection/eviction behavior. The cache API
scaffolding only added unused preference arguments and stored protection
configuration; `step7-baseline.patch` captures the exact built sources/tests.
No production behavior was temporarily mutated for these three test-first runs.

```text
test: SessionCacheTest.NamedHostUsesNewestUsableOwnerBeforeLongerPrefixes
break: src/arbiterAI/sessionCache.cpp:368 at 31a6d7f: original findBest longest eligible prefix; added optional parameters were unused in this baseline.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.NamedHostUsesNewestUsableOwnerBeforeLongerPrefixes --gtest_output=xml:/mm/task/step7-baseline-host-policy.xml > /mm/task/step7-baseline-host-policy.log 2> /mm/task/step7-baseline-host-policy.err
failed with: /app/tests/sessionCacheTests.cpp:126
Expected equality of these values:
  pin.cells()
    Which is: 10
  4u
    Which is: 4
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step7-baseline-cache-owning.xml > /mm/task/step7-baseline-cache-owning.log 2> /mm/task/step7-baseline-cache-owning.err
also failed: SessionCacheTest.SharedProtectionIsSoftExpiresAndPreservesPinnedAccounting. 18 ran; 2 failed; zero skips/errors.
```

```text
test: SessionCacheTest.SharedProtectionIsSoftExpiresAndPreservesPinnedAccounting
break: src/arbiterAI/sessionCache.cpp:129 at 31a6d7f: original makeRoom evicts oldest unpinned; the new clock/duration setter stores configuration but no eviction decision reads it.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.SharedProtectionIsSoftExpiresAndPreservesPinnedAccounting --gtest_output=xml:/mm/task/step7-baseline-eviction.xml > /mm/task/step7-baseline-eviction.log 2> /mm/task/step7-baseline-eviction.err
failed with: /app/tests/sessionCacheTests.cpp:177
Expected equality of these values:
  cache.newestAffinityOrder(scope, "A")
    Which is: 0
  protectedA?1u:0u
    Which is: 1
Google Test trace:
/app/tests/sessionCacheTests.cpp:165: seconds=300 expired=false
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step7-baseline-cache-owning.xml > /mm/task/step7-baseline-cache-owning.log 2> /mm/task/step7-baseline-cache-owning.err
also failed: SessionCacheTest.NamedHostUsesNewestUsableOwnerBeforeLongerPrefixes. 18 ran; 2 failed; zero skips/errors.
```

```text
test: LlamaSessionAffinityTest.NamedHostBeatsLongerResidentAndHostPrefixesAfterRelocation
break: src/arbiterAI/slotEngine.cpp:561-565 at 31a6d7f: original host lookup and resident-prefix comparison; no production slot-engine edits were compiled in this baseline.
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaSessionAffinityTest.NamedHostBeatsLongerResidentAndHostPrefixesAfterRelocation --gtest_output=xml:/mm/task/step7-baseline-host-engine.xml > /mm/task/step7-baseline-host-engine.log 2> /mm/task/step7-baseline-host-engine.err
failed with: /app/tests/llamaProviderTests.cpp:5737
Expected equality of these values:
  prefill(engine, follow, "A")
    Which is: 7
  4
named host A beats both seven-cell B copies
Google Test trace:
/app/tests/llamaProviderTests.cpp:5719: 0
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step7-baseline-engine-owning.xml > /mm/task/step7-baseline-engine-owning.log 2> /mm/task/step7-baseline-engine-owning.err
also failed: none. 9 ran; 1 failed; zero skips/errors.
```

The preferred-key arguments extend the existing `findBest` verified-token and
engine-provided rollback/draft eligibility path. The newest surviving named host
publication can win over a longer resident/host prefix; a newer resident order
suppresses an older host preference. Unusable preferred candidates enter ordinary
best-actually-restorable-prefix selection without a restore attempt. The pin still
spans outgoing admission. Failed restoration retires the candidate, clears its
destination and retries ordinary valid candidates. Only `Pin::restored` after a
validated target/draft/rollback restore increments hits.

Eviction uses the existing cache list/cap/reservations: eligible unprotected
entries first, then protected entries in existing LRU order. Pinning remains a
hard constraint. Generation-local policy stores the resolved protection duration
and monotonic clock, without context/model ownership or a key registry. One
newest host copy receives preference; equal-order copies use the cache LRU order.
A fixed resident-order summary on each existing shared entry suppresses protection
when a resident owns the same or a newer publication. It is included automatically
in `sizeof(Entry)` and the existing exact owned-byte calculation. Admission
initializes the summary; centralized resident affinity publication, destructive
start/discard/clear and successful restore update existing matching entries under
the cache mutex. No retained key index or tombstones are allocated. The engine
never takes an engine/record lock from inside a cache callback. Updates preserve
the original successful-use timestamp, including transfers and copies.

No existing test body/assertion was edited. The existing test-access header gained
host refusal/order access and clock propagation into the same generation policy;
there is no new inspection endpoint. Existing normal CI wildcards already collect
both changed owning suites, so no additional harness/source/CI wiring is needed.
There are no new schema/constant/reference tests requiring a falsification
exception. Broader adversarial direct/scheduled integration remains step 8, and
product-contract documentation remains step 9.

```text
test: LlamaSessionAffinityTest.FailedPreferredHostFallsBackWithoutFalseHits
break: src/arbiterAI/slotEngine.cpp:574: `const bool named=incoming&&...` -> `const bool named=false&&incoming&&...`. Only the resident-vs-preferred-host override was disabled.
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaSessionAffinityTest.FailedPreferredHostFallsBackWithoutFalseHits --gtest_output=xml:/mm/task/step7-host-override-isolated.xml > /mm/task/step7-host-override-isolated.log 2> /mm/task/step7-host-override-isolated.err
failed with: /app/tests/llamaProviderTests.cpp:5764
Expected equality of these values:
  runtime.getSessionCacheSnapshot().restoreFailures
    Which is: 0
  before.restoreFailures+1
    Which is: 1
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step7-host-override-owning.xml > /mm/task/step7-host-override-owning.log 2> /mm/task/step7-host-override-owning.err
also failed: LlamaSessionAffinityTest.NamedHostBeatsLongerResidentAndHostPrefixesAfterRelocation, LlamaSessionAffinityTest.NewerResidentReleasesOldAndDuplicateHostProtection. 11 ran; 3 failed; zero skips/errors.
```

```text
test: LlamaSessionAffinityTest.NewerResidentReleasesOldAndDuplicateHostProtection
break: unchanged pre-summary policy at src/arbiterAI/sessionCache.cpp:129-154 (exact source in step7-resident-baseline-sessionCache.cpp): protectedEntry checks host copies only; no resident-order summary, admission initialization or lifecycle updates exist. The host-selection mutation was exactly restored before this build.
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaSessionAffinityTest.NewerResidentReleasesOldAndDuplicateHostProtection --gtest_output=xml:/mm/task/step7-resident-baseline-isolated.xml > /mm/task/step7-resident-baseline-isolated.log 2> /mm/task/step7-resident-baseline-isolated.err
failed with: /app/tests/llamaProviderTests.cpp:5809
Expected equality of these values:
  SlotEngineTestAccess::newestSharedOrder(*engine, "A")
    Which is: 1
  owner==0?old.order:0u
    Which is: 0
a resident owner suppresses protection of both older and equal host copies
Google Test trace:
/app/tests/llamaProviderTests.cpp:5784: 1
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step7-resident-baseline-owning.xml > /mm/task/step7-resident-baseline-owning.log 2> /mm/task/step7-resident-baseline-owning.err
also failed: none. 11 ran; 1 failed; zero skips/errors.
```

The host-override owning run also exposed the independently missing resident
summary behavior. Its collateral resident test used two resident-owner states;
the subsequent clean baseline added the positive host-only state and reproduced
both resident failures, with no other failures. That independent baseline is the
receipt for the final three-state test. No temporary host-selection mutation was
present in the resident baseline binary. `step7-resident-baseline.patch`, exact
sources and binary checksum preserve its built state. Source changes for the fix
were prepared after that build; no rebuild occurred until both baseline commands
finished.

The temporary host-override source was restored byte-for-byte from its exact
pre-mutation copy before the clean baseline build. Its restoration SHA256 and
one-line replay patch are retained in the evidence archive. Legitimate summary
changes were applied only after that restoration was verified. No test assertions
were changed during falsification. The new test's positive host-only state uses
real saved GGUF state and verifies active host protection under byte pressure;
newer/equal resident cases verify release of redundant host protection while the
resident retains its original successful-use time.

### Step 7 restored verification and evidence audit

All five `mm run --lock gpu -- ./build.sh` builds passed: test-first baseline,
first implementation, host-override mutation, clean resident-summary baseline,
and final implementation. Their exact stdout/stderr are retained under
`step7-{baseline,implemented,host-override,resident-baseline,final}-build.*`.
The final implementation changes no tested source after these passing commands:

```sh
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.NamedHostUsesNewestUsableOwnerBeforeLongerPrefixes:SessionCacheTest.SharedProtectionIsSoftExpiresAndPreservesPinnedAccounting:LlamaSessionAffinityTest.NamedHostBeatsLongerResidentAndHostPrefixesAfterRelocation:LlamaSessionAffinityTest.FailedPreferredHostFallsBackWithoutFalseHits:LlamaSessionAffinityTest.NewerResidentReleasesOldAndDuplicateHostProtection --gtest_output=xml:/mm/task/step7-final-focused.xml > /mm/task/step7-final-focused.log 2> /mm/task/step7-final-focused.err
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*:LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step7-final-owning.xml > /mm/task/step7-final-owning.log 2> /mm/task/step7-final-owning.err
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=*' --gtest_output=xml:/mm/task/step7-final-all.xml > /mm/task/step7-final-all.log 2> /mm/task/step7-final-all.err
```

- Focused: **5/5 passed**, no skips/errors; all three new real-GGUF cases ran.
- Owning suites: **29/29 passed**, no skips/errors, including all eleven
  `LlamaSessionAffinityTest` cases using the retrieved GGUF.
- Full gate: **1175 tests; 935 passed; 240 skipped; zero failures/errors**,
  process exit 0. The complete skip selector set is identical to step 6's
  `step6-final-all.xml`; skips are not counted as inference evidence.

The GGUF was retrieved this run with `mm ref get stories15m-moe-restored`;
`AFFINITY_MODEL_PATH` names its `stories15M_MOE-Q8_0.gguf`. These are actual
llama.cpp prefills/restores and `cachedCells`/existing hit counters, without
sleeps, latency thresholds or GPU-text identity requirements.

`step7-audit.py` verifies every isolated/owning failure selector set, all final
pass/skip totals, exact temporary-source restoration and the final source hashes.
It also compares the full skip set to step 6. Outputs are
`step7-test-summary.json` and `step7-audit-result.json`. The archive retains raw
logs/XML, exact baseline patches/sources, the one-line mutation/recovery ledger,
commands, final staged diff and audit inputs. The host-override line is now
`src/arbiterAI/slotEngine.cpp:595`; the recorded line 574 is its pre-summary
location preserved in the exact original source. Baseline recipes refer to their
captured built sources, including the independently fixed resident-summary gap.

One early owning-cache invocation was attempted during executable linking and
failed to launch with `PermissionError` (errno 13). No test ran; it is excluded
from falsification evidence. After observing the build exit 0, its completed
retry passed all 18 cache-policy tests. This is recorded separately in
`step7-non-test-attempts.txt`.

Unstaged/staged diffs and the source hashes were inspected after restoring the
mutation; no mutation is committed. Step 7 is complete. Steps 8 and 9 remain:
adversarial direct/scheduled integration and final product documentation/review.

## Step 8, partial: disabled-cache ownership and real same-key races

The cap-zero regression and the request-order race below are verified and kept.
The rest of step 8 remains open; this section does not claim a completed step,
a full-gate result, or falsification of the other seven prepared cases.

`SessionCache::newestAffinityOrder` now treats a zero live cap consistently with
`findBest`: a pinned host entry remains charged, but cannot suppress a resident
entry's named lookup or protection when host caching is disabled. The new real
GGUF regression pins a newer host owner, sets the cap to zero, and proves that
the older named resident beats a longer ordinary resident prefix (four actually
reused cells versus seven). Releasing the last pin releases the retained bytes.

`LlamaSessionAffinityTest.SameKeyRequestOrderSurvivesReverseCompletionAndFailedNewerWork`
submits the second request from the first request's engine-thread start callback.
Both really occupy execution slots; the second finishes before the first. The
newer successful request wins future affinity despite the older request finishing
later, and its successful-use timestamp stays at its own finish. A cancelled
newer request cannot win, and another subsequent cancelled request cannot erase
a separate valid older entry. Both actual cached-cell counts are zero while the
other request's mutable state is busy. This runs with the shared cache off, a
one-byte admission-denying cap and a normal enabled allowance. Ordering comes
from callbacks, completion futures and engine-assigned serials, without sleeps
or latency assertions.

### Step 8 exact runner used for the recorded commands

The evidence attachment contains `step8-run.sh` below, XML/stdout/stderr/exit files,
exact mutation copies/patches and restoration hashes. Fixtures were retrieved this
run using `mm ref get stories15m-moe-restored`,
`mm ref get stories15m-moe-shakespeare-lora-restored`,
`mm ref get tinygemma3-vision-test` and `mm ref get qwen35-0.8b-vision-test`.
Only the first GGUF is needed by the two kept tests. Each runner invocation holds
the GPU lock for its command, releasing it between jobs.

```sh
#!/bin/bash
label=$1
selector=$2
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf AFFINITY_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf MOE_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf MOE_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf TINYGEMMA3_PATH=/refs/tinygemma3-vision-test/tinygemma3-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter="$selector" --gtest_output="xml:/mm/task/step8-$label.xml" > "/mm/task/step8-$label.log" 2> "/mm/task/step8-$label.stderr"
status=$?
printf '%s\n' "$status" > "/mm/task/step8-$label.exit"
tail -12 "/mm/task/step8-$label.log"
exit "$status"
```

### Step 8 test-first pinned-host regression

```text
test: LlamaSessionAffinityTest.DisabledPinnedHostCannotHideResidentAffinity
break: unchanged production at 964f153, src/arbiterAI/sessionCache.cpp:474;
       if(scope&&scope->m_valid&&!key.empty()) lacks the live cap guard.
command: /mm/task/step8-run.sh baseline-isolated LlamaSessionAffinityTest.DisabledPinnedHostCannotHideResidentAffinity
failed with: tests/llamaProviderTests.cpp:5738 expected newest shared order 0, got 2;
             :5739 expected residentProtected true, got false;
             :5740 expected selected resident 0, got 1;
             :5741 expected cached cells 4, got 7.
suite command: /mm/task/step8-run.sh baseline-owning 'LlamaSessionAffinityTest.*'
also failed: LlamaSessionAffinityTest.KeyedTokenAndAdapterMismatchesMatchColdPrefill
            (an incorrect expectation in that prepared test: six expected record
             cells versus seven actual, including its committed generated token).
```

The collateral failure above is not a falsification receipt for the adapter test.
It was corrected before the clean run, and that prepared test is not kept in this
partial commit. `step8-baseline-isolated.*` and `step8-baseline-owning.*` preserve
the exact failures; `step8-baseline.sha256` identifies the unchanged-production
baseline executable. To replay the isolated four-versus-seven-cell failure on
the kept test patch, remove the live-cap guard from the condition.

### Step 8 request-order mutation receipt

```text
test: LlamaSessionAffinityTest.SameKeyRequestOrderSurvivesReverseCompletionAndFailedNewerWork
break: src/arbiterAI/slotEngine.cpp:1751
SessionCache::Affinity::completed(job.promptCacheKey, slot.jobSerial,
->
SessionCache::Affinity::completed(job.promptCacheKey, ++m_jobSerial,
command: /mm/task/step8-run.sh order-isolated LlamaSessionAffinityTest.SameKeyRequestOrderSurvivesReverseCompletionAndFailedNewerWork
failed with:
/app/tests/llamaProviderTests.cpp:5818
Expected equality of these values:
  SlotEngineTestAccess::preferredResident(*engine, lookup)
    Which is: 0
  cancelNewer?0:1
    Which is: 1
Google Test trace:
/app/tests/llamaProviderTests.cpp:5753: false
/app/tests/llamaProviderTests.cpp:5752: 0

/app/tests/llamaProviderTests.cpp:5819
Expected equality of these values:
  SlotEngineTestAccess::residentProtected(*engine, 0)
    Which is: true
  cancelNewer
    Which is: false
Google Test trace:
/app/tests/llamaProviderTests.cpp:5753: false
/app/tests/llamaProviderTests.cpp:5752: 0

suite command: /mm/task/step8-run.sh order-owning 'LlamaSessionAffinityTest.*'
also failed: none
```

The isolated run executed one test and exited 1 at its assertion(s). The owning
run executed 17 tests, with 1 failing selector and
0 skipped fixtures. The named test did not skip. Exact
mutation/restoration hashes and full failure text are retained in the archive.

### Step 8 partial validation and unfinished work

Three GPU-locked `./build.sh` builds passed: the unchanged-production test-first
build, the initial implementation build and the request-order mutation build.
The clean initial implementation run was:

```sh
/mm/task/step8-run.sh clean-owning 'LlamaSessionAffinityTest.*:LlamaVisionTest.Affinity*:SlotSessionStateTest.NamedAffinity*'
```

It passed **20/20 tests with zero skips/errors**, including the two kept cases.
That run included a larger prepared test patch. Seven of its new tests are not
committed because their required assertion-level falsifications have not run.
Their passing results are supplementary and are not presented as completion of
their acceptance evidence. The long-window test was subsequently shortened to
avoid unnecessary long follow-up prefills; that shorter version has compiled but
has not run. A Windows-compatible adapter path conversion is also in the pending
patch. Neither change affects the two kept tests.

The saved order mutation was restored byte-for-byte after both assertion failures.
The next cancellation-publication mutation build waited for the GPU lock and was
cancelled before it started; that source was restored byte-for-byte too. Neither
compile failure nor a cancelled lock request counts as falsification. The current
executable still comes from the order mutation build: **rebuild before any further
test run**. A restored focused/owning replay and the full gate remain outstanding.
No temporary mutation is in the commit; unstaged/staged diffs and source hashes
were inspected.

The pending full source copies under `step8-pending/` and their patch are in the
evidence attachment. They contain the remaining cancellation/embedding,
response-cache-hit, scheduled named-selection, token/LoRA cold-control,
image-compatibility, separate-draft and unreachable-window tests, plus the image
CI selector. The two kept cases already match the normal CI
`LlamaSessionAffinityTest.*` selector. The pending test patch is not an additional
cache or product API. Resume step 8, apply those complete source copies over this
partial commit, obtain the named model references again, falsify the remaining
seven cases, restore/rebuild and run the required gates. Step 9 product contract
documentation/review is still open.

## Step 8: adversarial integration completion

This continues the partial step-8 commit `d4b5dae`. Seven additional tests use the
existing engine/scheduler/cache harnesses and real GGUFs; production cache policy
is unchanged in this commit. All required model files were retrieved through
`mm ref get`: `stories15m-moe-restored`,
`stories15m-moe-shakespeare-lora-restored`, `tinygemma3-vision-test` and
`qwen35-0.8b-vision-test`.

The additional cases cover:

- Cancelled confirmed cells follow existing retention but publish no affinity;
  `cache_prompt:false`, embeddings and unload/reload preserve existing validity.
- Completed-response hits across absent/empty/different keys neither refresh nor
  create KV ownership or protection, including after resident state is cleared.
- Scheduled named selection chooses a shorter valid prefix over a longer
  ordinary candidate. A direct-library cold control decodes the whole prompt.
- Changed tokens and a real loaded LoRA adapter decode all incompatible cells,
  with shared caching disabled, denied admission and enabled; cold controls
  verify prompt accounting and first-token correctness.
- Changed real images under one key do not reuse image cells, match the cold
  control, and remain excluded from the text-only shared cache.
- Independent target/draft contexts reject unsynchronized resident state; a real
  dropped sliding window without reachable checkpoints is excluded before a
  host restore is attempted. Both compare against full-prefill controls.

Every new test has an assertion-level isolated and owning-suite receipt below.
The two tests kept by the prior partial commit retain their receipts above. No
existing test body changed. The test-access helper now accepts a slot ID for the
scheduled cold-control decode count, defaulting to the previous slot zero.
The existing CI affinity selector also includes the image test; the existing
`SlotSession*Test.*` selector already includes the two state-validity tests.

### Seven additional assertion-level receipts

```text
test: LlamaSessionAffinityTest.CancelledConfirmedStateAndEmbeddingFollowExistingRetention
break: src/arbiterAI/slotEngine.cpp:1752
job.cachePrompt, result==ErrorCode::Success, retain&&!slot.record.empty(), m_affinityNow())
->
job.cachePrompt, result==ErrorCode::Success||result==ErrorCode::Cancelled, retain&&!slot.record.empty(), m_affinityNow())
command: /mm/task/step8-run.sh r-cancel-isolated LlamaSessionAffinityTest.CancelledConfirmedStateAndEmbeddingFollowExistingRetention
failed with:
/app/tests/llamaProviderTests.cpp:5875
Value of: SlotEngineTestAccess::affinity(*engine)
  Actual: true
Expected: false
retained cancelled cells grant no affinity
Google Test trace:
/app/tests/llamaProviderTests.cpp:5859: 0

/app/tests/llamaProviderTests.cpp:5875
Value of: SlotEngineTestAccess::affinity(*engine)
  Actual: true
Expected: false
retained cancelled cells grant no affinity
Google Test trace:
/app/tests/llamaProviderTests.cpp:5859: 134217728

suite command: /mm/task/step8-run.sh r-cancel-owning 'LlamaSessionAffinityTest.*'
also failed: none
```

Both commands exited 1 at assertions. The owning suite ran 17
tests: 1 failing selectors and 0
skips. The isolated named test ran without skipping. Full stdout/stderr/XML,
the exact mutation and byte-for-byte restoration hashes are in the evidence
archive.

```text
test: LlamaSessionAffinityTest.ResponseCacheHitsDoNotCreateOrRefreshKvAffinity
break: src/arbiterAI/arbiterAI.cpp:283
        if(cachedResponse)

->
        if(cachedResponse&&!request.prompt_cache_key)
command: /mm/task/step8-run.sh r-response-isolated LlamaSessionAffinityTest.ResponseCacheHitsDoNotCreateOrRefreshKvAffinity
failed with:
/app/tests/llamaProviderTests.cpp:5926
Expected equality of these values:
  after.key
    Which is: ""
  owner.key
    Which is: "A"

/app/tests/llamaProviderTests.cpp:5927
Expected equality of these values:
  after.order
    Which is: 0
  owner.order
    Which is: 1
a response-cache hit cannot run local inference

suite command: /mm/task/step8-run.sh r-response-owning 'LlamaSessionAffinityTest.*'
also failed: none
```

Both commands exited 1 at assertions. The owning suite ran 17
tests: 1 failing selectors and 0
skips. The isolated named test ran without skipping. Full stdout/stderr/XML,
the exact mutation and byte-for-byte restoration hashes are in the evidence
archive.

```text
test: LlamaSessionAffinityTest.ScheduledNamedSelectionUsesActualPrefixAndMatchesDirectColdControl
break: src/arbiterAI/providers/llama.cpp:1323
    generation->promptCacheKey=request.prompt_cache_key;
->
    generation->promptCacheKey=std::nullopt;
command: /mm/task/step8-run.sh r-scheduled-isolated LlamaSessionAffinityTest.ScheduledNamedSelectionUsesActualPrefixAndMatchesDirectColdControl
failed with:
/app/tests/llamaProviderTests.cpp:5968
Expected equality of these values:
  warm->cachedPromptTokens
    Which is: 36
  static_cast<int>(shared)
    Which is: 18
Google Test trace:
/app/tests/llamaProviderTests.cpp:5943: 0

/app/tests/llamaProviderTests.cpp:5970
Expected equality of these values:
  engine->kvRecord(1)
    Which is: { 1, 529, 29989, 326, 29918, 2962, 29989, 29958, 1792, 13, 26222, 2501, 263, 931, 727, 471, 263, 2217, 11199, 19423, 29989, 326, 29918, 355, 29989, 29958, 13, 29966, 29989, 326, 29918, 2962, ... }
  prompt
    Which is: { 1, 529, 29989, 326, 29918, 2962, 29989, 29958, 1792, 13, 26222, 2501, 263, 931, 727, 471, 263, 2217, 11199, 19423, 29989, 326, 29918, 355, 29989, 29958, 13, 29966, 29989, 326, 29918, 2962, ... }
named selection leaves the better ordinary candidate intact
Google Test trace:
/app/tests/llamaProviderTests.cpp:5943: 0

suite command: /mm/task/step8-run.sh r-scheduled-owning 'LlamaSessionAffinityTest.*'
also failed: LlamaSessionAffinityTest.ResponseCacheHitsDoNotCreateOrRefreshKvAffinity, LlamaSessionAffinityTest.SuccessfulPublicationUsesControlledClockInLibraryAndScheduler
```

Both commands exited 1 at assertions. The owning suite ran 17
tests: 3 failing selectors and 0
skips. The isolated named test ran without skipping. Full stdout/stderr/XML,
the exact mutation and byte-for-byte restoration hashes are in the evidence
archive.

```text
test: LlamaSessionAffinityTest.KeyedTokenAndAdapterMismatchesMatchColdPrefill
break: src/arbiterAI/slotEngine.cpp:391
if(!job.cachePrompt||slot.record.empty()||slot.recordLora!=job.lora)
->
if(!job.cachePrompt||slot.record.empty()||(slot.recordLora!=job.lora&&!job.promptCacheKey))
command: /mm/task/step8-run.sh r-adapter-isolated LlamaSessionAffinityTest.KeyedTokenAndAdapterMismatchesMatchColdPrefill
failed with:
/app/tests/llamaProviderTests.cpp:6052
Expected equality of these values:
  job.cachedCells
    Which is: 5
  0
a key cannot make changed tokens/adapters reusable
Google Test trace:
/app/tests/llamaProviderTests.cpp:6012: true
/app/tests/llamaProviderTests.cpp:6002: 0

/app/tests/llamaProviderTests.cpp:6053
Expected equality of these values:
  processed
    Which is: 1
  static_cast<int>(changed.size())
    Which is: 6
every incompatible cell is decoded
Google Test trace:
/app/tests/llamaProviderTests.cpp:6012: true
/app/tests/llamaProviderTests.cpp:6002: 0

suite command: /mm/task/step8-run.sh r-adapter-owning 'LlamaSessionAffinityTest.*'
also failed: LlamaSessionAffinityTest.BusyIncompatibleAndCacheDisabledKeysUseOrdinaryFallback
```

Both commands exited 1 at assertions. The owning suite ran 17
tests: 2 failing selectors and 0
skips. The isolated named test ran without skipping. Full stdout/stderr/XML,
the exact mutation and byte-for-byte restoration hashes are in the evidence
archive.

```text
test: LlamaVisionTest.AffinityCannotReuseChangedImageCellsAndMatchesColdControl
break: src/arbiterAI/slotEngine.cpp:393
    if(job.multimodal&&job.multimodal->valid())
        return multimodalReuseLength
->
    if(job.promptCacheKey&&job.multimodal&&job.multimodal->valid())
        return static_cast<int>(std::min(slot.record.size(), job.multimodal->kvRecord().size()-1));
    if(job.multimodal&&job.multimodal->valid())
        return multimodalReuseLength
command: /mm/task/step8-run.sh r-image-isolated LlamaVisionTest.AffinityCannotReuseChangedImageCellsAndMatchesColdControl
failed with:
/app/tests/llamaVisionTests.cpp:602
Expected: (changed->cachedPromptTokens) < (changed->promptTokens-1), actual: 273 vs 273

suite command: /mm/task/step8-run.sh r-image-owning 'LlamaVisionTest.*'
also failed: none
```

Both commands exited 1 at assertions. The owning suite ran 18
tests: 1 failing selectors and 2
skips. The isolated named test ran without skipping. Full stdout/stderr/XML,
the exact mutation and byte-for-byte restoration hashes are in the evidence
archive.

```text
test: SlotSessionStateTest.NamedAffinityRejectsUnsynchronizedDraftAndMatchesCold
break: src/arbiterAI/slotEngine.cpp:403
if(m_speculative&&!multimodal&&(!slot.draftInSync||!m_speculative->valid(slot.id)))
->
if(!job.promptCacheKey&&m_speculative&&!multimodal&&(!slot.draftInSync||!m_speculative->valid(slot.id)))
command: /mm/task/step8-run.sh r-draft-isolated SlotSessionStateTest.NamedAffinityRejectsUnsynchronizedDraftAndMatchesCold
failed with:
/app/tests/slotSessionStateTests.cpp:1144
Expected equality of these values:
  m_engine->preferredResident(lookup)
    Which is: 0x604153be13e0
  nullptr
    Which is: (nullptr)

/app/tests/slotSessionStateTests.cpp:1158
Expected equality of these values:
  job.cachedCells
    Which is: 199
  0
a name cannot repair draft synchronization or a missing rollback window

suite command: /mm/task/step8-run.sh r-draft-owning 'SlotSessionStateTest.*'
also failed: none
```

Both commands exited 1 at assertions. The owning suite ran 20
tests: 1 failing selectors and 17
skips. The isolated named test ran without skipping. Full stdout/stderr/XML,
the exact mutation and byte-for-byte restoration hashes are in the evidence
archive.

```text
test: SlotSessionStateTest.NamedAffinityRejectsUnreachableRollbackWindowAndMatchesCold
break: src/arbiterAI/slotEngine.cpp:593
[this](const SessionCache::Entry &entry, size_t cells) { return sessionReuseLength(entry, cells); },
->
[this](const SessionCache::Entry &entry, size_t cells) { return cells; },
command: /mm/task/step8-run.sh r-rollback-isolated SlotSessionStateTest.NamedAffinityRejectsUnreachableRollbackWindowAndMatchesCold
failed with:
/app/tests/slotSessionStateTests.cpp:1164
Expected equality of these values:
  m_cache.snapshot().restoreFailures
    Which is: 1
  before.restoreFailures
    Which is: 0
unusable hosts are not attempted

suite command: /mm/task/step8-run.sh r-rollback-owning 'SlotSessionStateTest.*'
also failed: none
```

Both commands exited 1 at assertions. The owning suite ran 20
tests: 1 failing selectors and 17
skips. The isolated named test ran without skipping. Full stdout/stderr/XML,
the exact mutation and byte-for-byte restoration hashes are in the evidence
archive.

### Restored builds, CI coverage and final gates

Nine GPU-locked `./build.sh` invocations passed in this resumed run: the clean
new-test build, seven narrow mutation builds and the final restored build. All
seven mutated files were restored byte-for-byte; all four production sources
match `d4b5dae` exactly. The staged and unstaged diffs were inspected and contain
no mutation. All nine new step-8 selectors match the normal CI gates, checked
against the actual focused-run XML. No schema, constant or reference test was
added or changed in this step.

The first runner is the `step8-run.sh` printed above. The broader real-model
runner used for controls and owning suites is:

```sh
#!/bin/bash
label=$1
selector=$2
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf AFFINITY_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf MOE_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf MOE_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf NOTHINK_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf QWEN35_VL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf TINYGEMMA3_PATH=/refs/tinygemma3-vision-test/tinygemma3-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter="$selector" --gtest_output="xml:/mm/task/step8r-$label.xml" > "/mm/task/step8r-$label.log" 2> "/mm/task/step8r-$label.stderr"
status=$?
printf '%s\n' "$status" > "/mm/task/step8r-$label.exit"
tail -12 "/mm/task/step8r-$label.log"
exit "$status"
```

Commands (each test command takes and releases its own GPU lock):

```sh
#!/bin/bash
set -e
/mm/task/step8-run.sh r-final-focused 'LlamaSessionAffinityTest.DisabledPinnedHostCannotHideResidentAffinity:LlamaSessionAffinityTest.SameKeyRequestOrderSurvivesReverseCompletionAndFailedNewerWork:LlamaSessionAffinityTest.CancelledConfirmedStateAndEmbeddingFollowExistingRetention:LlamaSessionAffinityTest.ResponseCacheHitsDoNotCreateOrRefreshKvAffinity:LlamaSessionAffinityTest.ScheduledNamedSelectionUsesActualPrefixAndMatchesDirectColdControl:LlamaSessionAffinityTest.KeyedTokenAndAdapterMismatchesMatchColdPrefill:LlamaVisionTest.AffinityCannotReuseChangedImageCellsAndMatchesColdControl:SlotSessionStateTest.NamedAffinity*'
/mm/task/step8r-final-run.sh final-controls 'SlotSessionStateTest.AttentionRestoresCompletedStateToAnotherSequence:SlotSessionStateTest.SeparateDraftRestoresItsFullSequence:SlotSessionStateTest.MtpRestoresDraftAndCarryOverRow:SlotSessionStateTest.HybridMtpDivergenceUsesTransferredRollbackAnchor:SlotSessionStateTest.FailedTargetDraftAndAnchorRestoreClearOnlyIdleDestination:SlotSessionStateTest.WindowAnchorEligibilityKeepsItsDecodedBoundary:SlotSessionRollbackTest.ShortIntactSlidingWindowRestoresWithoutCheckpoints:SlotSessionRollbackTest.ShortIntactSlidingWindowPrefersFullSnapshotOverEarlierCheckpoint:LlamaVisionTest.CancellationRetainsCompleteImagesAndRespectsMRope:LlamaVisionTest.AnImageSlotThatFillsItsCellsEndsAlone'
/mm/task/step8r-final-run.sh final-owning 'SessionAffinityTest.*:SessionCacheTest.*:LlamaSessionAffinityTest.*:SlotSessionStateTest.*:LlamaVisionTest.*'
/mm/task/step8-run.sh r-final-all '*'
```

The expanded full binary finished with **982 passed, 200 skipped and two
failures out of 1184 tests**. All nine new step-8 tests passed without skipping
in this expanded full run. The two failures are outside affinity and were
reproduced in a separate two-selector run of the restored executable:

```sh
/mm/task/step8-run.sh r-unrelated-isolated 'LlamaMoeOverrideTest.CpuMoeMovesEveryExpertTensorOffTheGpu:LlamaLoraTest.InvalidHttpScalesReturn400AndPreserveLiveAndConfigDefaults'
```

- `LlamaMoeOverrideTest.CpuMoeMovesEveryExpertTensorOffTheGpu`: unchanged
  assertion at `tests/llamaProviderTests.cpp:1277` (from `508f1e54`) rejects the
  ordinary GPU fit-check log: expected `npos`, actual offset 0. Its expert
  placement checks pass, including 27.53 MiB to 11.4 MiB GPU buffers. Added
  evidence to existing issue **1088**, already confirmed on main in its earlier
  investigation. Durable log reference: `r34965-task-step8r-unrelated-moe.log`.
- `LlamaLoraTest.InvalidHttpScalesReturn400AndPreserveLiveAndConfigDefaults`:
  unchanged assertion at `tests/llamaProviderTests.cpp:1462` (from `24fda227`)
  expects HTTP 400, actual 200 for scale `1e300`, with the correct invalid-scale
  diagnostic in the JSON body. The unchanged local chunked error branch in
  `routes.cpp` writes that late provider error after headers are sent. This
  request supplies no affinity key and fails before engine inference. Filed
  issue **1125**, distinct from diagnostic-loss issue 1087. Durable reference:
  `r34965-task-step8r-unrelated-lora-http.log`.

No pre-feature checkout was built for these two failures. Their failure sites
and relevant logging/chunked-response paths are unchanged by this feature; the
separate replay confirms the unkeyed failures on the restored executable. No
unrelated code or test repair, changed assertion, test exclusion or CI repair
was made. The expanded full run remains recorded as failed.

The standard unfiltered full-binary replay uses the same environment as steps
1–7, supplying only `AFFINITY_MODEL_PATH`; it is a separate result, rather than
a replacement for the failed expanded run. Its optional-model skips are not
evidence for the new tests: the 9/9 focused run, 10/10 targeted controls, 72/72
owning run and expanded full run supply that real-model evidence with no new
test skips. Exact standard command:

```sh
#!/bin/bash
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step8r-standard-all.xml > /mm/task/step8r-standard-all.log 2> /mm/task/step8r-standard-all.stderr
status=$?
printf '%s\n' "$status" > /mm/task/step8r-standard-all.exit
tail -12 /mm/task/step8r-standard-all.log
exit "$status"
```

Final observed totals:

| Gate | Tests | Passed | Skipped | Failed |
| --- | ---: | ---: | ---: | ---: |
| New step-8 focused real-model cases | 9 | 9 | 0 | 0 |
| Existing target/draft/MTP/window/image controls | 10 | 10 | 0 | 0 |
| Owning cache/affinity/state/vision suites with all model variables | 72 | 72 | 0 | 0 |
| Expanded unfiltered full binary | 1184 | 982 | 200 | 2 (issues 1088, 1125) |
| Standard unfiltered full binary, same environment as steps 1–7 | 1184 | 940 | 244 | 0 |

The standard replay exited 0. Its 244 fixture-gated skips are listed individually
in `step8r-standard-all.xml` and stdout. Four new model-dependent cases skip in
that environment: the adapter, image, separate-draft and dropped-window cases.
They all ran and passed in the focused, owning and expanded full runs; their
skips in the standard replay are not counted as proof. The expanded run's 200
skips are likewise retained in full XML/stdout, with the remaining optional
model fixtures unavailable to that command.

The final audit checks every new isolated assertion failure against its owning
suite, exact restoration of every mutation, all clean focused/control/owning
results, all nine new cases passing in the expanded full binary, precisely the
two recorded unrelated full failures, and the zero-failure standard full gate.
`step8r-audit-result.json` records the successful audit and production-source
hashes. All logs, XML, exact runner scripts, mutation patches, originals,
restoration hashes, CI-selector coverage and audit outputs are archived with
the task. This closes step 8; product contract documentation and the single
review preparation remain step 9.

## Step 9: contract documentation and single review map

This final step changes documentation only. `docs/server.md` and
`docs/developer.md` now describe body/header precedence and examples, the
256-byte HTTP bound, absent/empty semantics, C++ defaults/overrides, OpenAI-only
body forwarding, the load-time 300-second option and zero behavior, resident/host
selection, relocation, busy fallback, soft eviction, generation lifetime and
limitations. Existing cache-selection and warming descriptions now account for
named preference and the shared cache. No test or production source is changed
in this step, so there is no new test requiring a falsification receipt.

The feature remains one branch and one review. The merged prerequisite is the
actual #1102 cache inspected in step 1; this feature adds metadata and policy to
that cache, not a second snapshot store or RAM allowance. There are no new
inspection endpoints, automatic keys, model pins or checkpoint marker APIs.

| Accepted contract | Implementation and review evidence |
| --- | --- |
| 1. Effective HTTP key validation before load/scheduling | `chatRequest.cpp::parsePromptCacheKey` and the early `handleChatCompletions` call. `ChatAffinityHttpTest.PromptCacheKeyPrecedenceReachesProviderInBothModes` and `InvalidPromptCacheKeyRefusesBeforeVariantLoadQueueOrSse`; step 3 has isolated/owning test-first receipts. |
| 2. Optional API/config values, both client/provider modes, response identity | `arbiterAI.h`, `chatClient.{h,cpp}`, `providers/openai.cpp`, `cacheManager.cpp`; request/config JSON, client construction, hermetic wire-capture and unsupported-provider tests in step 2. `LlamaSessionAffinityTest.ResponseCacheHitsDoNotCreateOrRefreshKvAffinity` proves local KV behavior in step 8. |
| 3. Valid named resident/host preference and actual reuse | `SlotEngine::preferredResident/assign`, `SessionCache::findBest`, existing reachable-prefix and restore verification. `NamedResidentBeatsLongerPrefixWithZeroOrExpiredProtection`, `NamedHostBeatsLongerResidentAndHostPrefixesAfterRelocation` and `FailedPreferredHostFallsBackWithoutFalseHits`; steps 5/7. |
| 4. Soft destination and shared-budget eviction | `replacementSlot`, `eligibleDestination`, `residentProtected`, `SessionCache::Impl::makeRoom`. `ProtectedResidentSurvivesPressureUntilExpiry`, `CommonPrefixCannotDisplaceProtectionAndAllProtectedUsesLru`, `SessionCacheTest.SharedProtectionIsSoftExpiresAndPreservesPinnedAccounting`; steps 5/7. |
| 5. Successful-use clock, default/zero/load-time application | `SessionCache::Affinity::completed/protectedAt`, runtime registry/schema/catalog fixture and both `modelRuntime.cpp` construction paths. `SessionAffinityTest.*`, `RuntimeOptionsRegistryTest.AffinityProtectionIsLoadTimeWithZeroAndDefault300`, `ProtectionOptionReachesFreshAndReadyEngines`; step 4 and expiry/move evidence in steps 5–7. |
| 6. Busy fallback and deterministic same-key races | Engine-assigned start serial and newest surviving publication order; no scheduler registry. `BusyIncompatibleAndCacheDisabledKeysUseOrdinaryFallback`, `SameKeyRequestOrderSurvivesReverseCompletionAndFailedNewerWork` and duplicate-owner tests; steps 5/6/8. |
| 7. Bounded ownership, accounting, invalidation and generation isolation | Entry-owned key/order/time and charged resident-order summary; bounded scans instead of key registry/tombstones. `AffinityStorageIsChargedBeforeAdmissionAndUntilFinalPinRelease`, `AffinityOwnerFollowsSurvivingCopiesFailuresEvictionAndGeneration`, `SharedAdmissionAndRelocationPreserveSuccessfulPublication`, `NewestSharedOwnerAndDuplicateResidentLocationsStaySingular`, `DisabledPinnedHostCannotHideResidentAffinity`, and `CancelledConfirmedStateAndEmbeddingFollowExistingRetention`; steps 6–8. |
| 8. General prefix sharing and checkpoint compatibility | Existing ordinary lookup and checkpoint reachability remain the fallback. `KeyedTokenAndAdapterMismatchesMatchColdPrefill`, `LlamaVisionTest.AffinityCannotReuseChangedImageCellsAndMatchesColdControl`, and `SlotSessionStateTest.NamedAffinity*` compare mismatch/fallback against cold controls; step 8. No boundary-capture API was introduced. |
| 9. Deterministic selection/protection evidence | Controlled monotonic clock, slot IDs and actual reuse counts in the step-5 tests; named candidates deliberately lose ordinary prefix selection. Expiry and zero retain lookup; all-protected pressure serves work. No sleeps or latency threshold establish affinity. |
| 10. Shared lifecycle/adversarial integration and normal gate | Steps 6/7 cover named transfer, failed admission/restore, unusable host prefixes, byte pressure, copies and eviction. Step 8 adds real direct-library/scheduled, race, cancellation, embedding/reload, LoRA/image/draft/window controls. CI selects model-free cache policy and API contracts plus the fixture-gated real-engine cases. |
| 11. Public documentation and limits | `server.md` input examples, local affinity contract, shared cache accounting, runtime-options row and parallel-slot policy; `developer.md` API tables, C++ example, named-affinity implementation/lifetime contract, cache policy and warming guidance. Both state best-effort retention, no model pin/capacity reservation/tenant isolation/cloud-duration guarantee, and ordinary-log key exclusion. |

### Verification and limits presented for review

All production behavior and test changes were built and verified in their
implementation steps. Each kept new/changed test has its isolated assertion-level
failure, owning-suite collateral result and exact mutation restoration recorded
above; generated-reference/schema cases are explicitly explained in step 4.
Raw logs/XML, runner scripts, replay patches and audits are task attachments:
4232 (step 1), 4233 (step 2), 4234/4238 (step 3), 4241 (step 4), 4246 (step 5),
4247 (step 6), 4250 (step 7) and 4262 (complete step 8).

The latest real-model evidence is the step-8 run: **9/9** new focused cases,
**10/10** existing controls and **72/72** owning-suite cases passed with no skips.
The standard unfiltered binary gate passed **940**, skipped **244** fixture-gated
cases and failed **0**. Four new optional-model cases skip in that environment;
their passing focused/owning/expanded runs, not those skips, provide their evidence.

The expanded unfiltered binary gate passed **982**, skipped **200** and failed
**2**. It is not reported as green. The failures reproduce independently in
unchanged, unkeyed paths: issue **1088** (MoE fit-check log assertion) and issue
**1125** (late invalid-LoRA HTTP error after response headers). No unrelated
repair or exclusion was made. No historical pre-feature binary was built to
establish a new baseline for them; the exact observations and provenance are
preserved in step 8.

### Step 9 final verification

On 2026-12-20, starting at clean `a4245d8`, this documentation-only step ran:

```sh
mm run --lock gpu -- ./build.sh > /mm/task/step9-build.log 2> /mm/task/step9-build.stderr
./build/linux_x64_debug/arbiterai_tests --gtest_filter='CompletionRequestJson.PromptCacheKey*:ChatConfigJson.PromptCacheKey*:ChatClientAffinityTest.*:HttpClientTest.OpenAIPromptCacheKey*:ArbiterAITest.PromptCacheKeys*:ProviderTest.UnsupportedCloudProvidersOmitPromptCacheKey:ChatAffinityHttpTest.*:SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*:RuntimeOptionsHttpTest.InvalidAffinityProtection*:RuntimeOptionsRegistryTest.*:ModelConfigSchemaTest.*' --gtest_output=xml:/mm/task/step9-model-free.xml > /mm/task/step9-model-free.log 2> /mm/task/step9-model-free.stderr
mm ref get stories15m-moe-restored
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step9-standard-all.xml > /mm/task/step9-standard-all.log 2> /mm/task/step9-standard-all.stderr
python3 /mm/task/step9-doc-check.py
/usr/bin/c++ -std=c++17 -fsyntax-only -I/app/src -isystem /app/build/linux_x64_debug/vcpkg_installed/x64-linux/include /mm/task/step9-cpp-example.cpp
git diff --check
git diff --cached --check
```

Build and all commands exited 0. The focused model-free gate passed **50/50**,
with no skips. The final unfiltered standard gate passed **940**, skipped
**244** fixture-gated tests and failed **0**, out of **1184**. Its optional-model
skips have the same limits stated above; the expanded real-model evidence and
its two tracked unrelated failures remain part of the review.

The documentation checker validates balanced fences, every added local
link/anchor and all three new curl JSON payloads. The syntax check compiles the
exact new C++ example inside a function with `arbiterAI.h` and `chatClient.h`.
The scope audit verifies that only the three documentation files changed:
no production/test mutations or new tests were introduced. Final staged and
unstaged diffs were inspected before committing. Raw step-9 logs, XML, the
checker, extracted C++ example, scope/result audits and final patch are attached
to the task alongside the earlier falsification archives.

## Review correction: exact restore workspace accounting

The review's sole required correction concerns `SlotEngine::restoreSession`.
The host entry stores exactly the key bytes, but `Entry::affinity()` materializes
a resident `std::string`. Its allocation also includes a terminating byte
(257 bytes for a 256-byte key on the project compiler, measured in review
attachment 4268). Restoration now charges that byte for a nonempty key through
the existing overflow-checked workspace accumulator, before requesting workspace
or allocating the resident copy. This uses #1102's existing reservation/cap;
the host entry's exact byte-array accounting remains unchanged.

The new real-engine regression exercises both sides of that boundary with a
256-byte key and a six-cell text session. A cap one byte short must refuse the
restore without a hit or resident ownership; adding that byte must restore all
six cells and preserve the publication order and successful-use timestamp.
Both cases check released reservations, bounded peak ownership and unload
cleanup. The existing `LlamaSessionAffinityTest.*` CI selector includes it.

### Test-first falsification receipt

```text
test: LlamaSessionAffinityTest.RestoreReservesAffinityStringTerminatorAtExactCap
break: unchanged production at 785ddbeb98b2bce5a175ed9e5755b58ec9f9411a,
       src/arbiterAI/slotEngine.cpp:1170 charges affinityBytes but omits the
       resident string terminator. Only the new regression was added.
command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.RestoreReservesAffinityStringTerminatorAtExactCap' --gtest_output=xml:/mm/task/step10/baseline-isolated.xml
failed with: tests/llamaProviderTests.cpp:6240 expected restored cells 0, actual 6;
             :6242 expected hits 0, actual 1;
             :6243 expected restore failures 1, actual 0;
             :6256 expected resident record empty true, actual false;
             :6257 expected resident affinity false, actual true.
suite command: mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/step10/baseline-owning.xml
also failed: none. Owning suite: 18 tests, 16 passed, only this test failed;
             KeyedTokenAndAdapterMismatchesMatchColdPrefill skipped because
             AFFINITY_LORA_PATH was unset. The new test did not skip.
```

Both commands exited 1 at assertions, after a successful test-first
`mm run --lock gpu -- ./build.sh`. The baseline executable was hashed before
the production fix and checked unchanged after the owning run. The one-line
fix was prepared while that baseline executable was queued; rebuilding waited
until the owning run finished. There were no temporary mutations to restore.
`baseline-slotEngine.cpp`, source/executable hashes, `test-first.patch`,
logs/XML and `baseline-results.json` preserve the precise baseline.

### Corrected verification

The test-first and corrected builds passed. Corrected verification commands
all exited 0:

```sh
mm ref get stories15m-moe-restored
mm ref get stories15m-moe-shakespeare-lora-restored
mm run --lock gpu -- ./build.sh > /mm/task/step10/fixed-build.log 2> /mm/task/step10/fixed-build.stderr
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.RestoreReservesAffinityStringTerminatorAtExactCap' --gtest_output=xml:/mm/task/step10/fixed-isolated.xml > /mm/task/step10/fixed-isolated.log 2> /mm/task/step10/fixed-isolated.stderr
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf AFFINITY_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSessionAffinityTest.*:SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*' --gtest_output=xml:/mm/task/step10/fixed-owning.xml > /mm/task/step10/fixed-owning.log 2> /mm/task/step10/fixed-owning.stderr
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step10/fixed-all.xml > /mm/task/step10/fixed-all.log 2> /mm/task/step10/fixed-all.stderr
python3 /mm/task/step10/audit.py
git diff --check
git diff --cached --check
```

The corrected regression passed **1/1**. The owning affinity suite and shared
cache policy/workspace suites passed **36/36**, with **zero skips**; the LoRA
fixture was supplied for this run. The unfiltered standard gate passed **941**,
skipped **244** fixture-gated cases and failed **0**, out of **1185**. The new
exact-cap regression ran and passed there too. Standard-gate fixture skips
remain skips, not additional real-model proof. The earlier expanded gate and
its two unrelated failures (#1088/#1125) retain the limits recorded above;
this correction does not rerun or relabel that expanded gate.

The audit verifies the isolated/owning assertion failures, the corrected
results, normal CI selection and the exact source delta: one permanent
workspace guard, one new test and appended evidence. No existing tests were
changed and no temporary mutation was committed. Staged and unstaged diffs
were inspected. Raw commands, logs/XML, baseline snapshots/hashes, final
patches and the audit are attached to the task's review-correction report.

## Returned merge integration: affinity and scheduling demand

Review returned the merge conflicts against `origin/main` at
`26a4fcf16ea1df73f3f3a9a748c8f778541766f3`. Starting from the approved
`a0ab4181ce9894e45a589b120ae87050d9bf7a89`, `git merge --no-commit --no-ff
origin/main` reproduced conflicts in `slotEngine.h`, `slotEngine.cpp` and
`modelRuntime.cpp`. The resolution keeps both the affinity protection argument
and the scheduling `ModelDemand` argument. Fresh engine construction and Ready
promotion both pass the resolved protection duration and `modelDemand(model)`.
Main's scheduling lifecycle, telemetry and host-cache invalidation changes
are retained. No test was added or edited for this integration, and no
falsification mutation was made; earlier assertion-level receipts remain above.

Verification on the integrated tree, all commands exiting 0:

```sh
mm ref get stories15m-moe-restored
mm ref get stories15m-moe-shakespeare-lora-restored
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf AFFINITY_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionAffinityTest.*:SessionCacheTest.*:SessionCacheWorkspaceTest.*:LlamaSessionAffinityTest.*:ModelScheduling*.*:InferenceScheduler*.*:ModelRuntimeTest.*:RuntimeOptionsRegistryTest.*:RuntimeOptionsHttpTest.*' --gtest_output=xml:/mm/task/step11/focused.xml
mm run --lock gpu -- env AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step11/full.xml
python3 /mm/task/step11/audit.py
git diff --check
git diff --cached --check
```

The focused gate passed **172/172 with zero skips**, including all 18
real-model affinity tests, shared-cache policy/accounting, scheduling lifecycle
and estimators, scheduler, model runtime, and runtime registry/HTTP tests.
The unfiltered standard full gate ran **1217** tests: **973 passed, 244
fixture-gated skips, zero failures**. The exact-cap restore regression and
fresh/Ready protection propagation ran and passed in both gates. Optional
fixtures absent from the standard full run remain skips; the LoRA-dependent
affinity regression ran in the focused gate with its fixture. This integration
does not rerun or relabel the earlier expanded gate's unrelated failures.

The task attachment retains the exact commands, parent SHAs, resolved diffs,
build logs, test logs/XML and audit results under `step11`. Both index and
working-tree diffs were inspected before committing the merge resolution.
