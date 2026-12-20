# Displaced-session regression matrix (task #1102, step 7)

The normal `arbiterai_tests` binary includes these tests. CI's explicit
host-session selector includes every `SlotSession*Test` suite, the runtime,
server, model-free cache and sequence-state suites, and the image-exclusion
regression. Real-model tests skip when their fixture variables are absent.

## Reproduction

Run inside the project container. Retrieve each reference on every new run:

```sh
mm ref get qwen-gguf-reasoning-test
mm ref get qwen35-0.8b-vision-test
mm ref get stories15m-moe
mm ref get stories15m-moe-shakespeare-lora-restored
mm ref get tinygemma3-vision-test

export NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf
export THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf
export MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf
export MOE_MODEL_PATH=/refs/stories15m-moe/stories15M_MOE-Q8_0.gguf
export MOE_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf
export TINYGEMMA3_PATH=/refs/tinygemma3-vision-test/tinygemma3-Q8_0.gguf

mm run --lock gpu -- ./build.sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SessionCacheTest.*:SessionCacheWorkspaceTest.*:ServerSessionCacheTest.*:LlamaSequenceStateTest.*:SlotSession*Test.*:ModelRuntimeTest.SessionCache*:LlamaRuntimeSessionCacheTest.*:LlamaVisionTest.SessionCache*'
```

The direct state fixtures use CPU target weights, four threads, no KQV/op
offload or flash attention, a 2048-cell context, batch/ubatch 256/64, one or four
sequences and a 512 MiB shared host allowance (2 GiB for the four-slot MTP
matrix, which retains full target and draft recurrent checkpoints). The SWA
case uses an 8192-cell context to exceed the fixture's 4096-cell window.
The raw context explicitly sets `swa_full=false`; the pinned API's default
would keep the full-size window and would not exercise a displaced window.
Existing checkpoint boundaries
are used, with `minStep=16` (1024 for the long sliding-window case). MTP enables
four recurrent rollback cells. Separate-draft tests use the same target weights
in an independent context with the same vocabulary and a three-token maximum
draft. This exercises full draft state without downloading another model.
The LoRA fixture uses the real Shakespeare adapter at scales 0.5 and 1.0.
Runtime/HTTP and image tests use the public runtime allowance, 128 MiB.

The pinned backend disables separate-draft and n-gram speculation on the
hybrid target when its rejected draft cannot be rolled back. Two explicit
fallback cases request those configurations and assert that the engine is
target-only before checking host rollback and cold-reference tokens. MTP
speculation executes on the hybrid target; separate-draft speculation executes
on the attention target. These tests do not add backend support for a previously
unsupported speculative configuration.

## Coverage

| Suite | Additional regression |
| --- | --- |
| `SlotSessionParallelTest` | Five conversations with four sequences; A saved from sequence 0 restores into sequence 1 while three neighbors generate. Checks neighbor ownership and exact target/draft/drafter/checkpoint buffer preservation at the assignment boundary, continued output, exact reuse, and independent CPU cold first-token references. Executes attention, separate draft and hybrid MTP. |
| `SlotSessionRollbackTest` | Divergence before a saved hybrid record ends; actual transferred anchor reuse and cold first-token reference, with speculation off, MTP and the two unsupported-mode fallbacks. Final recurrent state without an eligible anchor cannot win lookup or report a hit. A long SWA case exercises restoration of an earlier window. |
| `SlotSessionRecoveryTest` | Truncated full target, truncated full draft and unusable rollback anchors take the ordinary assignment failure path, then finish with cold first-token results, synchronized target/draft state, no false hits and no residual workspace. |
| `SlotSessionPublicationTest` | A stopped completion stores decoded generated tokens and excludes the final emitted token; active/cancelled/failed work cannot publish or enter the host cache. An oversized rejected request preserves the prior completed resident record. |
| `SlotSessionAdapterTest` | Real adapter scale changes reject both resident and host reuse; returning to a matching host identity/scale restores, agrees with a cold reference, and invalidates before the adapter expires. |
| `LlamaRuntimeSessionCacheTest.LibraryAndHttpReportOnlyActuallyRestoredPromptCells` | Unset `cache_prompt` restores through embedded and HTTP callers without a client session identifier. Library telemetry and HTTP `timings.cache_n/prompt_n` count actual reused/fresh cells; explicit false reports zero reuse. |
| `LlamaVisionTest.SessionCacheExcludesImagesWhileResidentImageReuseStillWorks` | Real image requests reuse their resident image state, but neither resident truncation nor displacement admits image-derived state. A completed text replacement is admitted normally. |

The earlier suites cover the complementary cases: one-slot A→B→A, a resident
common-prefix decoy, shorter-candidate retry after failed best restore,
embedding admission, zero/oversized budgets, byte eviction across engines,
generation/Ready/unload/reset/shutdown, exact tail verification under forced
hash collisions, pinned/reserved bytes, cap reduction and concurrent
reservations. See the [core](session-cache-core.md),
[plumbing](session-cache-plumbing.md), [assignment](session-cache-assignment.md),
[runtime](session-cache-runtime.md) and [server](session-cache-server.md)
verification records.

Assertions concern actual state, reused cells and CPU greedy tokens. No test
requires portable byte-identical GPU text, and no latency promise follows from
these correctness runs. Save/restore and first-token measurements are step 8.

An exploratory whole-stream comparison diverged for two attention neighbors
when cold and concurrent runs used different decode batches. The retained
isolation oracle compares the complete serialized neighbor state immediately
before and after assignment, including every saved checkpoint, and checks
independent cold first tokens. It does not infer a generation bug or claim
whole-stream equivalence from those first-token controls.


## Observed verification

The restored-code build passed. The explicit feature matrix executed 53 tests:
35 real-model cases and 18 model-free cases, all passed with zero skips. A
separate run of the five original continuation, cache-prompt, reload and
checkpoint regressions also passed with zero skips. The ordinary direct binary
gate passed 838 tests, skipped 177 missing-fixture or opt-in cases, and failed
none (1015 total). The real-model matrix above actually executed the feature
fixtures; ordinary-gate skips do not stand in for that coverage.

The four-slot fixtures record the following exact cache-owned byte counters in
Google Test XML. A's snapshot includes its record, index, adapters, full state
and existing rollback anchors. Peak ownership covers the entire test, including
outgoing admissions, restore reservations and subsequent cold controls; it is
not the footprint of five entries alone. Test-owned comparison copies and
model/context allocations are outside these cache counters.

| Target / speculation | Initial A tokens | A snapshot bytes | Peak cache-owned bytes |
| --- | ---: | ---: | ---: |
| Qwen2.5-1.5B Q4_K_M / none | 124 | 3,558,236 | 36,758,592 |
| Qwen2.5-1.5B Q4_K_M / separate draft | 124 | 7,115,768 | 73,509,956 |
| Qwen3.5-0.8B Q8_0 / MTP | 137 | 169,302,788 | 1,693,625,980 |

These are observations for the settings above, not per-token sizing constants.
The MTP fixture's 512 MiB exploratory allowance evicted A as later completed
states were admitted; the retained 2 GiB fixture verifies full A eligibility
before starting the active-neighbor test. The limited-SWA continuation reuses
3072 of 4416 cells from an earlier window and agrees with its cold first token.

## Assertion-level falsification

Every test below failed at an assertion in isolation and in its owning suite under the same narrow mutation. Each mutation was compiled with `mm run --lock gpu -- ./build.sh`, restored from saved bytes, and checked by SHA-256. The fixture environment is the reproduction environment above. Full logs, XML, source bytes and JSON recipes are attached to task #1102. No schema, constant or reference-only exception applies.

```text
test:        SlotSessionParallelTest.FiveConversationsRestoreAcrossSequencesWhileThreeNeighborsGenerate
break:       src/arbiterAI/slotEngine.cpp:504
             'const int kept=restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);' -> 'const int kept=busy()?0:restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionParallelTest.FiveConversationsRestoreAcrossSequencesWhileThreeNeighborsGenerate --gtest_output=xml:/mm/task/step7/active-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:822
Expected equality of these values:
  incoming->cachedCells
    Which is: 0
  static_cast<int>(a.size())-1
    Which is: 124
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionParallelTest.*' --gtest_output=xml:/mm/task/step7/active-suite.xml
also failed: SlotSessionParallelTest.SeparateDraftNeighborsSurviveAutomaticCrossSequenceRestore, SlotSessionParallelTest.MtpNeighborsSurviveAutomaticCrossSequenceRestore
```

```text
test:        SlotSessionParallelTest.SeparateDraftNeighborsSurviveAutomaticCrossSequenceRestore
break:       src/arbiterAI/slotEngine.cpp:504
             'const int kept=restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);' -> 'const int kept=busy()?0:restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionParallelTest.SeparateDraftNeighborsSurviveAutomaticCrossSequenceRestore --gtest_output=xml:/mm/task/step7/active-isolated-1.xml
failed with: /app/tests/slotSessionStateTests.cpp:822
Expected equality of these values:
  incoming->cachedCells
    Which is: 0
  static_cast<int>(a.size())-1
    Which is: 124
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionParallelTest.*' --gtest_output=xml:/mm/task/step7/active-suite.xml
also failed: SlotSessionParallelTest.FiveConversationsRestoreAcrossSequencesWhileThreeNeighborsGenerate, SlotSessionParallelTest.MtpNeighborsSurviveAutomaticCrossSequenceRestore
```

```text
test:        SlotSessionParallelTest.MtpNeighborsSurviveAutomaticCrossSequenceRestore
break:       src/arbiterAI/slotEngine.cpp:504
             'const int kept=restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);' -> 'const int kept=busy()?0:restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionParallelTest.MtpNeighborsSurviveAutomaticCrossSequenceRestore --gtest_output=xml:/mm/task/step7/active-isolated-2.xml
failed with: /app/tests/slotSessionStateTests.cpp:822
Expected equality of these values:
  incoming->cachedCells
    Which is: 0
  static_cast<int>(a.size())-1
    Which is: 137
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionParallelTest.*' --gtest_output=xml:/mm/task/step7/active-suite.xml
also failed: SlotSessionParallelTest.FiveConversationsRestoreAcrossSequencesWhileThreeNeighborsGenerate, SlotSessionParallelTest.SeparateDraftNeighborsSurviveAutomaticCrossSequenceRestore
```

```text
test:        SlotSessionRollbackTest.AutomaticHybridDivergenceMatchesColdFirstToken
break:       src/arbiterAI/slotEngine.cpp:1007
             'return static_cast<int>(anchor.cells);' -> 'return 0;'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionRollbackTest.AutomaticHybridDivergenceMatchesColdFirstToken --gtest_output=xml:/mm/task/step7/anchors-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:642
Expected equality of these values:
  reused
    Which is: 0
  expected
    Which is: 69
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionRollbackTest.*' --gtest_output=xml:/mm/task/step7/anchors-suite.xml
also failed: SlotSessionRollbackTest.HybridUnsupportedSeparateDraftFallsBackToTargetOnlyHostRestore, SlotSessionRollbackTest.AutomaticMtpHybridDivergenceMatchesColdFirstToken, SlotSessionRollbackTest.HybridUnsupportedNgramFallsBackToTargetOnlyHostRestore, SlotSessionRollbackTest.SlidingWindowDivergenceRestoresAnEarlierWindowAndMatchesCold
```

```text
test:        SlotSessionRollbackTest.HybridUnsupportedSeparateDraftFallsBackToTargetOnlyHostRestore
break:       src/arbiterAI/slotEngine.cpp:1007
             'return static_cast<int>(anchor.cells);' -> 'return 0;'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionRollbackTest.HybridUnsupportedSeparateDraftFallsBackToTargetOnlyHostRestore --gtest_output=xml:/mm/task/step7/anchors-isolated-1.xml
failed with: /app/tests/slotSessionStateTests.cpp:642
Expected equality of these values:
  reused
    Which is: 0
  expected
    Which is: 69
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionRollbackTest.*' --gtest_output=xml:/mm/task/step7/anchors-suite.xml
also failed: SlotSessionRollbackTest.AutomaticHybridDivergenceMatchesColdFirstToken, SlotSessionRollbackTest.AutomaticMtpHybridDivergenceMatchesColdFirstToken, SlotSessionRollbackTest.HybridUnsupportedNgramFallsBackToTargetOnlyHostRestore, SlotSessionRollbackTest.SlidingWindowDivergenceRestoresAnEarlierWindowAndMatchesCold
```

```text
test:        SlotSessionRollbackTest.AutomaticMtpHybridDivergenceMatchesColdFirstToken
break:       src/arbiterAI/slotEngine.cpp:1007
             'return static_cast<int>(anchor.cells);' -> 'return 0;'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionRollbackTest.AutomaticMtpHybridDivergenceMatchesColdFirstToken --gtest_output=xml:/mm/task/step7/anchors-isolated-2.xml
failed with: /app/tests/slotSessionStateTests.cpp:642
Expected equality of these values:
  reused
    Which is: 0
  expected
    Which is: 69
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionRollbackTest.*' --gtest_output=xml:/mm/task/step7/anchors-suite.xml
also failed: SlotSessionRollbackTest.AutomaticHybridDivergenceMatchesColdFirstToken, SlotSessionRollbackTest.HybridUnsupportedSeparateDraftFallsBackToTargetOnlyHostRestore, SlotSessionRollbackTest.HybridUnsupportedNgramFallsBackToTargetOnlyHostRestore, SlotSessionRollbackTest.SlidingWindowDivergenceRestoresAnEarlierWindowAndMatchesCold
```

```text
test:        SlotSessionRollbackTest.HybridUnsupportedNgramFallsBackToTargetOnlyHostRestore
break:       src/arbiterAI/slotEngine.cpp:1007
             'return static_cast<int>(anchor.cells);' -> 'return 0;'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionRollbackTest.HybridUnsupportedNgramFallsBackToTargetOnlyHostRestore --gtest_output=xml:/mm/task/step7/anchors-isolated-3.xml
failed with: /app/tests/slotSessionStateTests.cpp:642
Expected equality of these values:
  reused
    Which is: 0
  expected
    Which is: 69
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionRollbackTest.*' --gtest_output=xml:/mm/task/step7/anchors-suite.xml
also failed: SlotSessionRollbackTest.AutomaticHybridDivergenceMatchesColdFirstToken, SlotSessionRollbackTest.HybridUnsupportedSeparateDraftFallsBackToTargetOnlyHostRestore, SlotSessionRollbackTest.AutomaticMtpHybridDivergenceMatchesColdFirstToken, SlotSessionRollbackTest.SlidingWindowDivergenceRestoresAnEarlierWindowAndMatchesCold
```

```text
test:        SlotSessionRollbackTest.SlidingWindowDivergenceRestoresAnEarlierWindowAndMatchesCold
break:       src/arbiterAI/slotEngine.cpp:1007
             'return static_cast<int>(anchor.cells);' -> 'return 0;'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionRollbackTest.SlidingWindowDivergenceRestoresAnEarlierWindowAndMatchesCold --gtest_output=xml:/mm/task/step7/anchors-isolated-4.xml
failed with: /app/tests/slotSessionStateTests.cpp:1050
Value of: pin
  Actual: false
Expected: true
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionRollbackTest.*' --gtest_output=xml:/mm/task/step7/anchors-suite.xml
also failed: SlotSessionRollbackTest.AutomaticHybridDivergenceMatchesColdFirstToken, SlotSessionRollbackTest.HybridUnsupportedSeparateDraftFallsBackToTargetOnlyHostRestore, SlotSessionRollbackTest.AutomaticMtpHybridDivergenceMatchesColdFirstToken, SlotSessionRollbackTest.HybridUnsupportedNgramFallsBackToTargetOnlyHostRestore
```

```text
test:        SlotSessionRollbackTest.HybridFinalSnapshotWithoutReachableAnchorFallsBackCold
break:       src/arbiterAI/slotEngine.cpp:1000
             'if(!limitedRollback||entry.posMin<threshold)' -> 'if(!limitedRollback||entry.posMin<threshold||entry.layout().anchors==0)'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionRollbackTest.HybridFinalSnapshotWithoutReachableAnchorFallsBackCold --gtest_output=xml:/mm/task/step7/no-anchor-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:638
Value of: pin
  Actual: true
Expected: false
a final recurrent state cannot reach this divergence
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionRollbackTest.*' --gtest_output=xml:/mm/task/step7/no-anchor-suite.xml
also failed: none
```

```text
test:        SlotSessionRecoveryTest.AutomaticTargetDraftAndAnchorFailuresRecoverColdWithoutFalseHits
break:       src/arbiterAI/sessionCache.cpp:416
             '++m_impl->stats.restoreFailures;' -> '++m_impl->stats.hits;'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionRecoveryTest.AutomaticTargetDraftAndAnchorFailuresRecoverColdWithoutFalseHits --gtest_output=xml:/mm/task/step7/recovery-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:892
Expected equality of these values:
  m_cache.snapshot().restoreFailures
    Which is: 0
  before.restoreFailures+1
    Which is: 1
Google Test trace:
/app/tests/slotSessionStateTests.cpp:860: 0
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionRecoveryTest.*' --gtest_output=xml:/mm/task/step7/recovery-suite.xml
also failed: none
```

```text
test:        SlotSessionPublicationTest.OnlyCompletedDecodedTextIsPublishedAndAdmitted
break:       src/arbiterAI/slotEngine.cpp:1528
             'if(result==ErrorCode::Success)' -> 'if(result==ErrorCode::Success||result==ErrorCode::Cancelled)'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionPublicationTest.OnlyCompletedDecodedTextIsPublishedAndAdmitted --gtest_output=xml:/mm/task/step7/publication-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:956
Value of: m_engine->kvRecord(0).empty()
  Actual: false
Expected: true
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionPublicationTest.*' --gtest_output=xml:/mm/task/step7/publication-suite.xml
also failed: none
```

```text
test:        SlotSessionAdapterTest.AutomaticHostReuseRequiresMatchingAdapterIdentityAndScale
break:       src/arbiterAI/sessionCache.cpp:46
             'return identity==other.identity&&(scale==other.scale||(std::isnan(scale)&&std::isnan(other.scale)));' -> 'return identity==other.identity;'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionAdapterTest.AutomaticHostReuseRequiresMatchingAdapterIdentityAndScale --gtest_output=xml:/mm/task/step7/adapter-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:1015
Expected equality of these values:
  changed.first
    Which is: 198
  0
same adapter identity with a new scale is incompatible
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionAdapterTest.*' --gtest_output=xml:/mm/task/step7/adapter-suite.xml
also failed: none
```

```text
test:        LlamaVisionTest.SessionCacheExcludesImagesWhileResidentImageReuseStillWorks
break:       src/arbiterAI/slotEngine.cpp:892
             '||!slot.recordText' -> ''
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaVisionTest.SessionCacheExcludesImagesWhileResidentImageReuseStillWorks --gtest_output=xml:/mm/task/step7/vision-isolated-0.xml
failed with: /app/tests/llamaVisionTests.cpp:596
Expected equality of these values:
  runtime.getSessionCacheSnapshot().entries
    Which is: 1
  0u
    Which is: 0
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaVisionTest.*' --gtest_output=xml:/mm/task/step7/vision-suite.xml
also failed: none
```

```text
test:        LlamaRuntimeSessionCacheTest.LibraryAndHttpReportOnlyActuallyRestoredPromptCells
break:       src/server/routes.cpp:991
             '{"cache_n", job.cachedPromptTokens}' -> '{"cache_n", job.promptTokens}'
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaRuntimeSessionCacheTest.LibraryAndHttpReportOnlyActuallyRestoredPromptCells --gtest_output=xml:/mm/task/step7/http-isolated-0.xml
failed with: /app/tests/llamaProviderTests.cpp:3750
Expected equality of these values:
  restoredJson["timings"]["cache_n"]
    Which is: 27
  promptTokens-1
    Which is: 26
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaRuntimeSessionCacheTest.*' --gtest_output=xml:/mm/task/step7/http-suite.xml
also failed: none
```
