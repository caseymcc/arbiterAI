# Portable prefix selection: step 5 verification

These correctness runs use the project container and the normal test binary. Every build and model job takes its own `gpu` lease. No latency claim follows from these test durations. All eight added cases have isolated and owning-suite assertion failures below; there are no non-falsifiable exceptions. The renamed/enabled provider acceptance case retains its step-1 test-first assertion evidence.

## Reproduction

Retrieve `qwen-gguf-reasoning-test`, `qwen35-0.8b-vision-test`, `stories15m-moe` and `stories15m-moe-shakespeare-lora-restored` with `mm ref get` in each run. The evidence archive contains `/mm/task/step5/model-tests.sh`, used literally in the commands below. Its contents are:

```sh
#!/bin/bash
exec mm run --lock gpu -- env \
 NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
 THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
 MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
 MOE_MODEL_PATH=/refs/stories15m-moe/stories15M_MOE-Q8_0.gguf \
 MOE_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf \
 ./build/linux_x64_debug/arbiterai_tests "$@"
```

Build with `mm run --lock gpu -- ./build.sh`. The final matrix selector is `SessionCacheTest.*:SessionCacheWorkspaceTest.*:SlotSessionSelectionTest.*:SlotSessionPortableParallelTest.*:SlotSessionAdapterTest.*:LlamaRuntimeSessionCacheTest.*:ChatFormatCheckpointTest.*:LlamaPortableMappingTest.*`, passed to the wrapper with `--gtest_filter` (literal command in `final-matrix.sh` in the archive). The new suites are selected with `--gtest_filter=SlotSessionSelectionTest.*:SlotSessionPortableParallelTest.*`; both are already included by CI's `SlotSession*Test.*`.

Environment: localworker-native, AMD Ryzen AI MAX+ 395 / Radeon 8060S, Linux project container, 2026-12-20, pinned llama.cpp b12977. Engine fixtures use CPU-loaded target weights, four threads, total context 2048 across four sequences, batch/microbatch 256/64, f16 target KV, target KQV/op offload and flash attention disabled, no periodic partial checkpoints, 512 MiB shared cache. Separate draft uses the same attention weights in an independent context. MTP uses the fixture's next-token layers, four target rollback cells and maximum draft length three. Draft contexts are constructed by existing `buildContextParams`; operation offload retains its backend default and Vulkan compute buffers are present in their logs. The ngram-simple implementation reports its own maximum of 48 proposed tokens. Public provider acceptance uses one slot/context 1024 and the existing 128 MiB runtime allowance.

Cold controls compare greedy first tokens on these supported fixed fixtures. Parallel CPU target prefill batch layouts can differ; the tests do not assert whole-stream or all-logit equality across those layouts. Assignment isolation checks compare complete serialized target/draft/drafter state at matched before/after points and require continued neighbor generation. Matched-split all-logit boundary-state comparisons remain in the executed step-4 tests and report. Ngram configuration/reset is exercised, but these short generated outputs yield zero ngram proposals; separate draft and MTP assert positive proposal counts.

## Per-test assertion failures

```text
test: SlotSessionSelectionTest.HybridChoosesLongestSavedBoundaryAfterOverwriteAndBeforeFinalToken
break: /app/src/arbiterAI/slotEngine.cpp:1156
    return sessionReuseLength(entry, verifiedCells, m_slotContext, m_limitedRollback, m_swaReuse,
->
    if(entry.captureReason!=SessionCache::CaptureReason::CompletedSession&&entry.layout().tokens==97)
        return 0;
    return sessionReuseLength(entry, verifiedCells, m_slotContext, m_limitedRollback, m_swaReuse,
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionSelectionTest.HybridChoosesLongestSavedBoundaryAfterOverwriteAndBeforeFinalToken --gtest_output=xml:/mm/task/step5/longest-isolated-0.xml
expected/actual assertion failure:
/app/tests/slotSessionStateTests.cpp:1270
Expected equality of these values:
  cached
    Which is: 65
  expected[i]
    Which is: 97
select the longest saved boundary strictly before prompt end
Google Test trace:
/app/tests/slotSessionStateTests.cpp:1256: 110
suite command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionSelectionTest.* --gtest_output=xml:/mm/task/step5/longest-suite.xml
suite result: 3 tests; 1 failed; 0 skipped
also failed: none
```

```text
test: SlotSessionSelectionTest.LongerResidentContinuationBeatsPortableBoundary
break: /app/src/arbiterAI/slotEngine.cpp:535
if(resident&&static_cast<size_t>(residentCells)>=incoming.cells())
->
if(resident&&static_cast<size_t>(residentCells)==incoming.cells())
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionSelectionTest.LongerResidentContinuationBeatsPortableBoundary --gtest_output=xml:/mm/task/step5/resident-isolated-0.xml
expected/actual assertion failure:
/app/tests/slotSessionStateTests.cpp:1312
Expected equality of these values:
  runPrompt(follow)
    Which is: 33
  reachable?common:33
    Which is: 112
suite command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionSelectionTest.* --gtest_output=xml:/mm/task/step5/resident-suite.xml
suite result: 3 tests; 1 failed; 0 skipped
also failed: none
```

```text
test: SlotSessionSelectionTest.PortableBoundaryBeatsUnreachableHybridResidentAndLaterSession
break: /app/src/arbiterAI/slotEngine.cpp:1156
    return sessionReuseLength(entry, verifiedCells, m_slotContext, m_limitedRollback, m_swaReuse,
->
    if(entry.captureReason==SessionCache::CaptureReason::CompletedSession)
        return static_cast<int>(verifiedCells);
    return sessionReuseLength(entry, verifiedCells, m_slotContext, m_limitedRollback, m_swaReuse,
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionSelectionTest.PortableBoundaryBeatsUnreachableHybridResidentAndLaterSession --gtest_output=xml:/mm/task/step5/late-isolated-0.xml
expected/actual assertion failure:
/app/tests/slotSessionStateTests.cpp:1309
Expected equality of these values:
  candidate.cells()
    Which is: 125
  33u
    Which is: 33
a later hybrid state cannot rank at an unsaved earlier boundary
suite command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionSelectionTest.* --gtest_output=xml:/mm/task/step5/late-suite.xml
suite result: 3 tests; 1 failed; 0 skipped
also failed: none
```

```text
test: SlotSessionPortableParallelTest.AttentionRestoresWhileSourceAndNeighborGenerate
break: /app/src/arbiterAI/slotEngine.cpp:549
const int kept=restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
->
const int kept=busy()&&incoming.entry()->captureReason!=SessionCache::CaptureReason::CompletedSession
            ?0:restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionPortableParallelTest.AttentionRestoresWhileSourceAndNeighborGenerate --gtest_output=xml:/mm/task/step5/busy-isolated-0.xml
expected/actual assertion failure:
/app/tests/slotSessionStateTests.cpp:1389
Expected equality of these values:
  incoming->cachedCells
    Which is: 0
  65
active source must supply its longest portable boundary
suite command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionPortableParallelTest.* --gtest_output=xml:/mm/task/step5/busy-suite.xml
suite result: 5 tests; 5 failed; 0 skipped
also failed: SlotSessionPortableParallelTest.HybridRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.SeparateDraftRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.MtpRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.NgramRestoresWhileSourceAndNeighborGenerate
```

```text
test: SlotSessionPortableParallelTest.HybridRestoresWhileSourceAndNeighborGenerate
break: /app/src/arbiterAI/slotEngine.cpp:549
const int kept=restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
->
const int kept=busy()&&incoming.entry()->captureReason!=SessionCache::CaptureReason::CompletedSession
            ?0:restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionPortableParallelTest.HybridRestoresWhileSourceAndNeighborGenerate --gtest_output=xml:/mm/task/step5/busy-isolated-1.xml
expected/actual assertion failure:
/app/tests/slotSessionStateTests.cpp:1389
Expected equality of these values:
  incoming->cachedCells
    Which is: 0
  65
active source must supply its longest portable boundary
suite command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionPortableParallelTest.* --gtest_output=xml:/mm/task/step5/busy-suite.xml
suite result: 5 tests; 5 failed; 0 skipped
also failed: SlotSessionPortableParallelTest.AttentionRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.SeparateDraftRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.MtpRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.NgramRestoresWhileSourceAndNeighborGenerate
```

```text
test: SlotSessionPortableParallelTest.SeparateDraftRestoresWhileSourceAndNeighborGenerate
break: /app/src/arbiterAI/slotEngine.cpp:549
const int kept=restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
->
const int kept=busy()&&incoming.entry()->captureReason!=SessionCache::CaptureReason::CompletedSession
            ?0:restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionPortableParallelTest.SeparateDraftRestoresWhileSourceAndNeighborGenerate --gtest_output=xml:/mm/task/step5/busy-isolated-2.xml
expected/actual assertion failure:
/app/tests/slotSessionStateTests.cpp:1389
Expected equality of these values:
  incoming->cachedCells
    Which is: 0
  65
active source must supply its longest portable boundary
suite command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionPortableParallelTest.* --gtest_output=xml:/mm/task/step5/busy-suite.xml
suite result: 5 tests; 5 failed; 0 skipped
also failed: SlotSessionPortableParallelTest.AttentionRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.HybridRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.MtpRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.NgramRestoresWhileSourceAndNeighborGenerate
```

```text
test: SlotSessionPortableParallelTest.MtpRestoresWhileSourceAndNeighborGenerate
break: /app/src/arbiterAI/slotEngine.cpp:549
const int kept=restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
->
const int kept=busy()&&incoming.entry()->captureReason!=SessionCache::CaptureReason::CompletedSession
            ?0:restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionPortableParallelTest.MtpRestoresWhileSourceAndNeighborGenerate --gtest_output=xml:/mm/task/step5/busy-isolated-3.xml
expected/actual assertion failure:
/app/tests/slotSessionStateTests.cpp:1389
Expected equality of these values:
  incoming->cachedCells
    Which is: 0
  65
active source must supply its longest portable boundary
suite command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionPortableParallelTest.* --gtest_output=xml:/mm/task/step5/busy-suite.xml
suite result: 5 tests; 5 failed; 0 skipped
also failed: SlotSessionPortableParallelTest.AttentionRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.HybridRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.SeparateDraftRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.NgramRestoresWhileSourceAndNeighborGenerate
```

```text
test: SlotSessionPortableParallelTest.NgramRestoresWhileSourceAndNeighborGenerate
break: /app/src/arbiterAI/slotEngine.cpp:549
const int kept=restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
->
const int kept=busy()&&incoming.entry()->captureReason!=SessionCache::CaptureReason::CompletedSession
            ?0:restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionPortableParallelTest.NgramRestoresWhileSourceAndNeighborGenerate --gtest_output=xml:/mm/task/step5/busy-isolated-4.xml
expected/actual assertion failure:
/app/tests/slotSessionStateTests.cpp:1389
Expected equality of these values:
  incoming->cachedCells
    Which is: 0
  65
active source must supply its longest portable boundary
suite command: /mm/task/step5/model-tests.sh --gtest_filter=SlotSessionPortableParallelTest.* --gtest_output=xml:/mm/task/step5/busy-suite.xml
suite result: 5 tests; 5 failed; 0 skipped
also failed: SlotSessionPortableParallelTest.AttentionRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.HybridRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.SeparateDraftRestoresWhileSourceAndNeighborGenerate, SlotSessionPortableParallelTest.MtpRestoresWhileSourceAndNeighborGenerate
```

```text
test: LlamaRuntimeSessionCacheTest.NonterminalSystemPrefixSurvivesHybridSourceOverwrite
baseline: unchanged step-1 test, originally named DISABLED_NonterminalSystemPrefixSurvivesHybridSourceOverwrite; merged #1102 at a854ea3, before production boundary capture
command: /mm/task/step1-model-tests.sh --gtest_also_run_disabled_tests --gtest_filter=LlamaRuntimeSessionCacheTest.DISABLED_NonterminalSystemPrefixSurvivesHybridSourceOverwrite --gtest_output=xml:/mm/task/step1-provider-red-isolated.xml
expected/actual assertion failure: tests/llamaProviderTests.cpp:5784 cachedPromptTokens expected exact endpoint 19, got 0; line 5786 confirmed hits expected 1, got 0. Full prompt usage and overwrite assertions passed.
suite command: /mm/task/step1-model-tests.sh --gtest_also_run_disabled_tests --gtest_filter=LlamaRuntimeSessionCacheTest.* --gtest_output=xml:/mm/task/step1-provider-red-suite.xml
also failed: none; the other five tests passed without skips.
evidence: attachment 4239 and docs/portable-prefix-boundary-contract.md; this step removes only DISABLED_ and updates the explanatory comment.
```

All four production mutations were restored byte-for-byte. The ranking mutations restore `slotEngine.cpp` SHA-256 `27e5baf011d975324b479a497695e63f1abd502a23e3374384e02c353d3ad170`; the busy mutation includes the new private pre-assignment observer and restores SHA-256 `ad6a9bce109006b18c221234b78a3f1a74503b568cf835c6d6b127a711a222dd`. Recipes, source copies, exact commands, raw logs and assertion XML are in the task evidence archive. Staged and unstaged diffs are inspected before commit; no mutation is retained.

## Restored verification

The restored locked build passed: `mm run --lock gpu -- ./build.sh` (raw log `step5-restored-build.log` in the archive).

- `final-matrix`: 31 passed, 0 skipped, 0 failed. Exact command: `/mm/task/step5/final-matrix.sh`.
- `ordinary`: 950 passed, 263 skipped, 0 failed. Exact command: `mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step5/ordinary.xml`.

The restored matrix records separate-draft and MTP incoming generation at 4 drafted / 4 accepted tokens each; attention, non-speculative hybrid and ngram record 0 / 0. Each incoming request emits six tokens; the two active requests each emit ten and pass their independent cold first-token controls.

The targeted restored matrix selects the new suites, compatible-cache identity/token tests, real-adapter coverage, mapping and public-provider cases. Unchanged raw-state/capture coverage remains in the executed step-4 evidence. It does not select `SlotSessionStateTest`, whose inherited private-start fixture crash is tracked as #1124 with unchanged-baseline evidence in step 4; no fix is included. Ordinary-gate optional model skips do not replace fixture-enabled model coverage.

The first focused baseline ran all nine feature cases successfully before final suite-name separation, the identical-prompt control/proposal counters and the isolation-oracle correction. Its cancellation callback could recapture state after restore, so it is not retained as isolation evidence. An initial concurrency falsification attempt was deliberately cancelled (own SIGTERM, exit143) and archived separately, not counted. The retained concurrency runs use a private pre-assignment observer under the engine GPU mutex, assert an empty destination and one-shot capture, then compare untouched active states in onStart. All five corrected cases are re-falsified in isolation and in their owning suite. The final runs above exercise the exact committed test version. No production ranking changes were needed: step 4's complete boundary entries already share #1102's token-verified generation/adapter identity, eligibility comparison and destination-only full-state restore paths.

The older `fiveConversationsWithActiveNeighbors` cancellation-hook oracle has the same recapture flaw and is unchanged here. Filed separately as issue #1135 with reference `r37917-task-step5-legacy-oracle-evidence.txt`; no actual production neighbor corruption is claimed.
