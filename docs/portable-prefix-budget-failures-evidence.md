# Portable budget and failure evidence: task #1106 step 6

The delivered behavior and ownership exclusions are documented in
[portable-prefix-budget-failures.md](portable-prefix-budget-failures.md).
This step makes no latency or process-RSS claim. Diagnostics, the complete
regression matrix, measurements and final public API documentation remain
steps 7–10.

Runs took place on 2026-12-20 in the project container on localworker-native,
AMD Ryzen AI MAX+ 395 / Radeon 8060S. Both Qwen model references and the separate tiny-MoE/LoRA references were
obtained through `mm ref get` in this run. The fixture uses Qwen2.5-1.5B-Instruct Q4_K_M attention
and Qwen3.5-0.8B Q8_0 hybrid/MTP: CPU-loaded target weights, four threads,
context 2048 across four sequences, batch/ubatch 256/64, f16 KV, no target
KV/operation offload, no flash attention, and periodic partial checkpoints
disabled in the new cases. MTP uses four recurrent rollback cells and maximum
draft length three. Draft context options retain the existing backend defaults;
this is not a claim that every draft operation executes on the CPU.

Builds use `mm run --lock gpu -- ./build.sh`. Each inference job takes its own
`gpu` lease. Commands run directly inside the project container. The wrapper
`/mm/task/step6/model-tests.sh` executes:

```sh
mm run --lock gpu -- env \
 NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
 THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
 MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
 ./build/linux_x64_debug/arbiterai_tests "$@"
```

## Per-test assertion failures

All six new tests have isolated **and owning-suite** assertion-level failures.
No non-falsifiable exception is needed. Each mutation changes one admission,
publication, cleanup or opt-out decision. Source copies and SHA-256 verification
prove exact restoration in `finally` blocks; no mutation is committed. Each
owning suite selects `SlotSessionBudgetFailureTest.*` and runs six tests without
fixture skips. Other failures below come from that suite's XML, not inference.
The duplicate/oversize cases additionally failed before implementation, both
alone and in the original five-case suite (`baseline.xml`). The records below
use the final six-case tests and narrow production mutations for a direct replay.

```text
test: SlotSessionBudgetFailureTest.RepeatedCompatibleSessionAvoidsAnotherReservation
break: src/arbiterAI/slotEngine.cpp:1102
  if(cache.containsExact(scope, tokens, count, std::cref(compatible)))
  -> if(false&&cache.containsExact(scope, tokens, count, std::cref(compatible)))
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.RepeatedCompatibleSessionAvoidsAnotherReservation --gtest_output=xml:/mm/task/step6/dedup-isolated.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1689
Value of: m_engine->saveSession(slot, m_cache, m_engine->m_sessionScope)
  Actual: false
Expected: true
an already cached compatible session needs no second reservation
suite command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.* --gtest_output=xml:/mm/task/step6/dedup-suite.xml
also failed: none
```

```text
test: SlotSessionBudgetFailureTest.OversizeMtpSavePreservesExistingPortableEntry
break: src/arbiterAI/slotEngine.cpp:1107
  if(bytes==0||bytes>cap||scratchBytes>cap-bytes)
  -> if(false)
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.OversizeMtpSavePreservesExistingPortableEntry --gtest_output=xml:/mm/task/step6/admission-isolated.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1737
Expected equality of these values:
  m_cache.snapshot().entries
    Which is: 0
  1u
    Which is: 1
/app/tests/slotSessionStateTests.cpp:1738
Expected equality of these values:
  m_cache.snapshot().retainedBytes
    Which is: 0
  bytes
    Which is: 24379644
/app/tests/slotSessionStateTests.cpp:1739
Expected equality of these values:
  m_cache.snapshot().evictions
    Which is: 1
  before.evictions
    Which is: 0
oversize admission must precede scratch eviction
suite command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.* --gtest_output=xml:/mm/task/step6/admission-suite.xml
also failed: SlotSessionBudgetFailureTest.MtpScratchAndSessionPayloadCompeteWithPortableEntries
```

```text
test: SlotSessionBudgetFailureTest.MtpScratchAndSessionPayloadCompeteWithPortableEntries
break: src/arbiterAI/slotEngine.cpp:1107
  if(bytes==0||bytes>cap||scratchBytes>cap-bytes)
  -> if(false)
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.MtpScratchAndSessionPayloadCompeteWithPortableEntries --gtest_output=xml:/mm/task/step6/admission-scratch-isolated.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1737
Expected equality of these values:
  m_cache.snapshot().entries
    Which is: 0
  1u
    Which is: 1
/app/tests/slotSessionStateTests.cpp:1738
Expected equality of these values:
  m_cache.snapshot().retainedBytes
    Which is: 0
  bytes
    Which is: 24379644
/app/tests/slotSessionStateTests.cpp:1739
Expected equality of these values:
  m_cache.snapshot().evictions
    Which is: 1
  before.evictions
    Which is: 0
oversize admission must precede scratch eviction
suite command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.* --gtest_output=xml:/mm/task/step6/admission-suite.xml
also failed: SlotSessionBudgetFailureTest.OversizeMtpSavePreservesExistingPortableEntry
```

```text
test: SlotSessionBudgetFailureTest.CancellationDuringBoundarySaveAbandonsPublication
break: src/arbiterAI/slotEngine.cpp:1175
  &&(m_stopping||(slot.job->shouldAbort&&slot.job->shouldAbort())))
        return false;
  -> &&(m_stopping||(slot.job->shouldAbort&&slot.job->shouldAbort()))&&false)
        return false;
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.CancellationDuringBoundarySaveAbandonsPublication --gtest_output=xml:/mm/task/step6/cancel-isolated.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1792
Expected equality of these values:
  m_cache.snapshot().entries
    Which is: 1
  0u
    Which is: 0
cancelled snapshot must never be searchable
/app/tests/slotSessionStateTests.cpp:1793
Expected equality of these values:
  m_cache.snapshot().retainedBytes
    Which is: 24379644
  0u
    Which is: 0
suite command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.* --gtest_output=xml:/mm/task/step6/cancel-suite.xml
also failed: none
```

```text
test: SlotSessionBudgetFailureTest.PartialTargetDraftAndWorkspaceFailuresClearDestination
break: src/arbiterAI/slotEngine.cpp:1307
  {
            discardSession(slot);
            return 0;
        }
        // Only rollback blobs
  -> {
            // mutation: retain partially loaded destination
            return 0;
        }
        // Only rollback blobs
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.PartialTargetDraftAndWorkspaceFailuresClearDestination --gtest_output=xml:/mm/task/step6/cleanup-isolated.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1846
Expected equality of these values:
  llama_memory_seq_pos_max(llama_get_memory(m_engine->m_ctx), 2)
    Which is: 32
  -1
Google Test trace:
/app/tests/slotSessionStateTests.cpp:1836: 1
/app/tests/slotSessionStateTests.cpp:1847
Expected equality of these values:
  llama_memory_seq_pos_max(llama_get_memory(m_engine->m_speculative->m_draftCtx), 2)
    Which is: 32
  -1
Google Test trace:
/app/tests/slotSessionStateTests.cpp:1836: 1
/app/tests/slotSessionStateTests.cpp:1856
Value of: m_engine->m_speculative->sessionSizes(2, contextBytes, drafterBytes)
  Actual: false
Expected: true
Google Test trace:
/app/tests/slotSessionStateTests.cpp:1836: 1
suite command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.* --gtest_output=xml:/mm/task/step6/cleanup-suite.xml
also failed: none
```

```text
test: SlotSessionBudgetFailureTest.WarmOptOutBypassesLookupAndBoundaryPublication
break: src/arbiterAI/slotEngine.cpp:496
  m_sessionCache->snapshot().capBytes==0||!job->cachePrompt||multimodal
  -> m_sessionCache->snapshot().capBytes==0||multimodal
build: mm run --lock gpu -- ./build.sh
command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.WarmOptOutBypassesLookupAndBoundaryPublication --gtest_output=xml:/mm/task/step6/optout-isolated.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1897
Expected equality of these values:
  disabled.cachedCells
    Which is: 33
  0
/app/tests/slotSessionStateTests.cpp:1899
Expected equality of these values:
  m_cache.snapshot().hits
    Which is: 1
  before.hits
    Which is: 0
suite command: /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionBudgetFailureTest.* --gtest_output=xml:/mm/task/step6/optout-suite.xml
also failed: none
```

- `fixed.xml`: 6 passed, 0 skipped, 0 failed (6 total).
- `final-matrix.xml`: 50 passed, 0 skipped, 0 failed (50 total).
- `adapters.xml`: 1 passed, 0 skipped, 0 failed (1 total).
- `ordinary.xml`: 950 passed, 269 skipped, 0 failed (1219 total).

The final targeted matrix runs the new suite, existing core/workspace tests,
all portable capture and selection/active-neighbor configurations, automatic
MTP failure recovery, oversize/invalid-draft,
opt-out, zero-cap resident rollback, hybrid divergence/fallback and library/server
runtime-cache cases. Its exact selector is in `final-matrix.sh` in the evidence
archive. A separate existing `SlotSessionAdapterTest.*` run uses the fetched
`stories15m-moe` and `stories15m-moe-shakespeare-lora-restored` references to
check adapter identity/scales across the new deduplication predicate.
Missing-fixture skips do not count as integration evidence.

The targeted selection does not invoke the inherited crashing private-start
fixture `SlotSessionStateTest.FailedTargetDraftAndAnchorRestoreClearOnlyIdleDestination`
or `SlotSessionPublicationTest.OnlyCompletedDecodedTextIsPublishedAndAdmitted`
(the same unregistered private-start pattern, issue #1124), the unrelated legacy
active-neighbor oracle cases (issue #1135),
or the optional TinyGemma sliding-window fixtures. These remain unchanged;
this step uses its new real worker-queued cleanup oracle and the already corrected
portable active-neighbor suite. The ordinary full binary runs without optional
fixture variables, as in previous steps. No complete model-enabled full-suite
claim is made. N-gram configuration executes in the portability matrix; positive
proposal coverage remains step 8.

## Restore and final commands

```sh
mm run --lock gpu -- ./build.sh
/mm/task/step6/final-matrix.sh
MOE_MODEL_PATH=/refs/stories15m-moe/stories15M_MOE-Q8_0.gguf \
 MOE_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf \
 /mm/task/step6/model-tests.sh --gtest_filter=SlotSessionAdapterTest.* \
 --gtest_output=xml:/mm/task/step6/adapters.xml
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
 --gtest_output=xml:/mm/task/step6/ordinary.xml
```

Raw build/test output, exact commands, XML, mutation recipes and original source
copies are retained in the step 6 evidence archive. Five `*.mutation.patch`
files contain only the named reversible changes. Review both staged and
unstaged diffs after restoring mutations; the final production source SHA-256 is
`cfa4a9a3cd0f2b17a2922437a6e7b93c29617f4e5e65ef1b05160ac350271139`.
