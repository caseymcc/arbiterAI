# Portable capture evidence: task #1106, step 4

The capture contract and reproduction settings are in
[portable-prefix-capture.md](portable-prefix-capture.md). This is capture/state
correctness evidence. Candidate ranking, full provider/server regression coverage
and latency measurements remain later ordered work.

Both model references were retrieved through `mm ref get` on 2026-12-20. Runs
execute `./build.sh` and `./build/linux_x64_debug/arbiterai_tests` directly inside
the project container, with one `gpu` lease per build/test job. The host is
localworker-native, AMD Ryzen AI MAX+ 395 with Radeon 8060S; these fixtures use CPU
weights and four threads. See the contract for complete context, batch and
speculative settings. Missing-fixture skips do not count as model evidence.

The initial fixture-enabled focused run passed all nine cases without skips.
The five state cases captured 33 tokens with no partial rollback checkpoints.
They observed the following sizes and cold/restored maximum logit differences:

| Configuration | Charged entry bytes | Target bytes | Draft bytes | Drafter bytes | Maximum logit error |
| --- | ---: | ---: | ---: | ---: | ---: |
| Attention | 947,628 | 947,288 | 0 | 0 | 0.000000 |
| Hybrid, target only | 20,608,748 | 20,608,408 | 0 | 0 | 0.000000 |
| Attention with separate draft | 1,894,916 | 947,288 | 947,288 | 0 | 0.000000 |
| Hybrid MTP | 24,379,644 | 24,306,764 | 68,444 | 4,096 | 0.000000 |
| Attention n-gram | 947,628 | 947,288 | 0 | 0 | 0.000000 |

These are per-entry observations for this configuration, not bytes/token
constants, process RSS or latency measurements. Charged entry bytes include
metadata, tokens and prefix hashes. Scratch competes under the same allowance
but is released after the operation. The comparison permits maximum error below
0.002 and matches prefix/suffix decode splits. Source-overwrite and neighbor
checks compare full state within the same sequence IDs. Draft synchronization
and MTP row equality are checked before raw target-only suffix comparisons;
these comparisons do not prove speculative generation integration.

## Inherited fixture crash: issue #1124

The first 47-case affected-matrix attempt terminated with SIGSEGV (exit 139) in
`SlotSessionStateTest.FailedTargetDraftAndAnchorRestoreClearOnlyIdleDestination`.
An isolated run on this implementation also exits 139. Restoring all five changed
source/test files to pre-step-4 commit `5a5d0b8`, building again, and running the
same isolated selector with the same model variables also exits 139. The five
current files were then restored byte-for-byte; no fixture repair is included.

This matches existing issue **#1124**, whose earlier decoded stack identifies a
private `start()` fixture call without scheduling registration. This run collected
baseline reproduction evidence, not a new decoded stack. The evidence was added
to that issue as reference `r37658-task-step4-inherited-crash-report.txt` (retrieve
with `mm ref get`). The archived `compare-baseline.py`, build logs, isolated
commands/stdout/stderr and `comparison-restored.json` reproduce the comparison.

The final affected matrix explicitly excludes that one inherited crashing test;
it is not counted as a pass or a skip. The exclusion appears in the exact command
below. The normal fixture-free gate still includes the selector but skips it when
the model is absent. Complete failure/publication integration evidence remains
pending for the later steps and must account for #1124. No unrelated fixture fix
is added to this capture step.

## Assertion-level falsification

Every kept test has a narrow production mutation, an isolated assertion failure
and an owning-suite run under that same mutation. All successful mutation builds
use `mm run --lock gpu -- ./build.sh`. Mutations are restored from exact saved
bytes between groups and checked by SHA-256. No test uses a non-falsifiable
exception. Raw commands, logs, XML, source copies, patches and restoration checks
are in the step 4 task evidence archive.

The six capture cases share the single omitted-publication side effect. The two
disabled-policy cases share two planning guard removals (opt-out and zero cap);
the remaining cases continue to execute normally. Deduplication is independently
falsified by making its exact-entry probe miss. The first exploratory pre-capture
build also failed the original five capture tests alone and together; final
replayable recipes below use the completed implementation and avoid relying on
that exploratory build.

<!-- generated records -->

```text
test: SlotSessionBoundaryTest.AttentionCapturesCompleteStateWhileSourceIsActive
break: src/arbiterAI/slotEngine.cpp:1610 'savePortableCheckpoint(*slot, slot->portableAt.front());' -> '/* falsification: omit portable snapshot publication */'
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionBoundaryTest.AttentionCapturesCompleteStateWhileSourceIsActive --gtest_output=xml:/mm/task/step4/capture-AttentionCapturesCompleteStateWhileSourceIsActive.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1255
Value of: captured
  Actual: false
Expected: true
complete portable boundary must exist while the source is still active
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionBoundaryTest.*' --gtest_output=xml:/mm/task/step4/capture-suite.xml
suite result: 9 tests, 7 failed, 0 skipped
also failed: SlotSessionBoundaryTest.HybridCapturesExactRecurrentBoundaryWithoutPartialCheckpoints, SlotSessionBoundaryTest.SeparateDraftCapturesSynchronizedCompleteBoundary, SlotSessionBoundaryTest.MtpCapturesSynchronizedDraftAndCarryOverBoundary, SlotSessionBoundaryTest.NgramCapturesCompleteTargetBoundary, SlotSessionBoundaryTest.ExistingCompatibleBoundarySkipsSplittingAndReserialization, SlotSessionBoundaryTest.HybridCapturesEachAutomaticAndExplicitBoundary
```

```text
test: SlotSessionBoundaryTest.HybridCapturesExactRecurrentBoundaryWithoutPartialCheckpoints
break: src/arbiterAI/slotEngine.cpp:1610 'savePortableCheckpoint(*slot, slot->portableAt.front());' -> '/* falsification: omit portable snapshot publication */'
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionBoundaryTest.HybridCapturesExactRecurrentBoundaryWithoutPartialCheckpoints --gtest_output=xml:/mm/task/step4/capture-HybridCapturesExactRecurrentBoundaryWithoutPartialCheckpoints.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1255
Value of: captured
  Actual: false
Expected: true
complete portable boundary must exist while the source is still active
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionBoundaryTest.*' --gtest_output=xml:/mm/task/step4/capture-suite.xml
suite result: 9 tests, 7 failed, 0 skipped
also failed: SlotSessionBoundaryTest.AttentionCapturesCompleteStateWhileSourceIsActive, SlotSessionBoundaryTest.SeparateDraftCapturesSynchronizedCompleteBoundary, SlotSessionBoundaryTest.MtpCapturesSynchronizedDraftAndCarryOverBoundary, SlotSessionBoundaryTest.NgramCapturesCompleteTargetBoundary, SlotSessionBoundaryTest.ExistingCompatibleBoundarySkipsSplittingAndReserialization, SlotSessionBoundaryTest.HybridCapturesEachAutomaticAndExplicitBoundary
```

```text
test: SlotSessionBoundaryTest.SeparateDraftCapturesSynchronizedCompleteBoundary
break: src/arbiterAI/slotEngine.cpp:1610 'savePortableCheckpoint(*slot, slot->portableAt.front());' -> '/* falsification: omit portable snapshot publication */'
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionBoundaryTest.SeparateDraftCapturesSynchronizedCompleteBoundary --gtest_output=xml:/mm/task/step4/capture-SeparateDraftCapturesSynchronizedCompleteBoundary.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1255
Value of: captured
  Actual: false
Expected: true
complete portable boundary must exist while the source is still active
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionBoundaryTest.*' --gtest_output=xml:/mm/task/step4/capture-suite.xml
suite result: 9 tests, 7 failed, 0 skipped
also failed: SlotSessionBoundaryTest.AttentionCapturesCompleteStateWhileSourceIsActive, SlotSessionBoundaryTest.HybridCapturesExactRecurrentBoundaryWithoutPartialCheckpoints, SlotSessionBoundaryTest.MtpCapturesSynchronizedDraftAndCarryOverBoundary, SlotSessionBoundaryTest.NgramCapturesCompleteTargetBoundary, SlotSessionBoundaryTest.ExistingCompatibleBoundarySkipsSplittingAndReserialization, SlotSessionBoundaryTest.HybridCapturesEachAutomaticAndExplicitBoundary
```

```text
test: SlotSessionBoundaryTest.MtpCapturesSynchronizedDraftAndCarryOverBoundary
break: src/arbiterAI/slotEngine.cpp:1610 'savePortableCheckpoint(*slot, slot->portableAt.front());' -> '/* falsification: omit portable snapshot publication */'
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionBoundaryTest.MtpCapturesSynchronizedDraftAndCarryOverBoundary --gtest_output=xml:/mm/task/step4/capture-MtpCapturesSynchronizedDraftAndCarryOverBoundary.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1255
Value of: captured
  Actual: false
Expected: true
complete portable boundary must exist while the source is still active
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionBoundaryTest.*' --gtest_output=xml:/mm/task/step4/capture-suite.xml
suite result: 9 tests, 7 failed, 0 skipped
also failed: SlotSessionBoundaryTest.AttentionCapturesCompleteStateWhileSourceIsActive, SlotSessionBoundaryTest.HybridCapturesExactRecurrentBoundaryWithoutPartialCheckpoints, SlotSessionBoundaryTest.SeparateDraftCapturesSynchronizedCompleteBoundary, SlotSessionBoundaryTest.NgramCapturesCompleteTargetBoundary, SlotSessionBoundaryTest.ExistingCompatibleBoundarySkipsSplittingAndReserialization, SlotSessionBoundaryTest.HybridCapturesEachAutomaticAndExplicitBoundary
```

```text
test: SlotSessionBoundaryTest.NgramCapturesCompleteTargetBoundary
break: src/arbiterAI/slotEngine.cpp:1610 'savePortableCheckpoint(*slot, slot->portableAt.front());' -> '/* falsification: omit portable snapshot publication */'
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionBoundaryTest.NgramCapturesCompleteTargetBoundary --gtest_output=xml:/mm/task/step4/capture-NgramCapturesCompleteTargetBoundary.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1255
Value of: captured
  Actual: false
Expected: true
complete portable boundary must exist while the source is still active
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionBoundaryTest.*' --gtest_output=xml:/mm/task/step4/capture-suite.xml
suite result: 9 tests, 7 failed, 0 skipped
also failed: SlotSessionBoundaryTest.AttentionCapturesCompleteStateWhileSourceIsActive, SlotSessionBoundaryTest.HybridCapturesExactRecurrentBoundaryWithoutPartialCheckpoints, SlotSessionBoundaryTest.SeparateDraftCapturesSynchronizedCompleteBoundary, SlotSessionBoundaryTest.MtpCapturesSynchronizedDraftAndCarryOverBoundary, SlotSessionBoundaryTest.ExistingCompatibleBoundarySkipsSplittingAndReserialization, SlotSessionBoundaryTest.HybridCapturesEachAutomaticAndExplicitBoundary
```

```text
test: SlotSessionBoundaryTest.HybridCapturesEachAutomaticAndExplicitBoundary
break: src/arbiterAI/slotEngine.cpp:1610 'savePortableCheckpoint(*slot, slot->portableAt.front());' -> '/* falsification: omit portable snapshot publication */'
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionBoundaryTest.HybridCapturesEachAutomaticAndExplicitBoundary --gtest_output=xml:/mm/task/step4/capture-HybridCapturesEachAutomaticAndExplicitBoundary.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1434
Expected equality of these values:
  m_cache.snapshot().entries
    Which is: 0
  3u
    Which is: 3
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionBoundaryTest.*' --gtest_output=xml:/mm/task/step4/capture-suite.xml
suite result: 9 tests, 7 failed, 0 skipped
also failed: SlotSessionBoundaryTest.AttentionCapturesCompleteStateWhileSourceIsActive, SlotSessionBoundaryTest.HybridCapturesExactRecurrentBoundaryWithoutPartialCheckpoints, SlotSessionBoundaryTest.SeparateDraftCapturesSynchronizedCompleteBoundary, SlotSessionBoundaryTest.MtpCapturesSynchronizedDraftAndCarryOverBoundary, SlotSessionBoundaryTest.NgramCapturesCompleteTargetBoundary, SlotSessionBoundaryTest.ExistingCompatibleBoundarySkipsSplittingAndReserialization
```

```text
test: SlotSessionBoundaryTest.OptOutDoesNotSplitOrPublishBoundaries
break: src/arbiterAI/slotEngine.cpp:721 'if(job.cachePrompt&&!multimodal)' -> 'if(!multimodal)'
       src/arbiterAI/slotEngine.cpp:1002 'if(!m_sessionCache||m_sessionCache->snapshot().capBytes==0' -> 'if(!m_sessionCache'
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionBoundaryTest.OptOutDoesNotSplitOrPublishBoundaries --gtest_output=xml:/mm/task/step4/disabled-policy-OptOutDoesNotSplitOrPublishBoundaries.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1373
Expected equality of these values:
  splits
    Which is: 1
  0
disabled portable policy must not force a prefill split
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionBoundaryTest.*' --gtest_output=xml:/mm/task/step4/disabled-policy-suite.xml
suite result: 9 tests, 2 failed, 0 skipped
also failed: SlotSessionBoundaryTest.ZeroCapDoesNotSplitOrPublishBoundaries
```

```text
test: SlotSessionBoundaryTest.ZeroCapDoesNotSplitOrPublishBoundaries
break: src/arbiterAI/slotEngine.cpp:721 'if(job.cachePrompt&&!multimodal)' -> 'if(!multimodal)'
       src/arbiterAI/slotEngine.cpp:1002 'if(!m_sessionCache||m_sessionCache->snapshot().capBytes==0' -> 'if(!m_sessionCache'
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionBoundaryTest.ZeroCapDoesNotSplitOrPublishBoundaries --gtest_output=xml:/mm/task/step4/disabled-policy-ZeroCapDoesNotSplitOrPublishBoundaries.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1373
Expected equality of these values:
  splits
    Which is: 1
  0
disabled portable policy must not force a prefill split
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionBoundaryTest.*' --gtest_output=xml:/mm/task/step4/disabled-policy-suite.xml
suite result: 9 tests, 2 failed, 0 skipped
also failed: SlotSessionBoundaryTest.OptOutDoesNotSplitOrPublishBoundaries
```

```text
test: SlotSessionBoundaryTest.ExistingCompatibleBoundarySkipsSplittingAndReserialization
break: src/arbiterAI/slotEngine.cpp:984 'return m_sessionCache&&m_sessionCache->containsExact(' -> 'return false&&m_sessionCache&&m_sessionCache->containsExact('
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionBoundaryTest.ExistingCompatibleBoundarySkipsSplittingAndReserialization --gtest_output=xml:/mm/task/step4/dedup-ExistingCompatibleBoundarySkipsSplittingAndReserialization.xml
failed with:
/app/tests/slotSessionStateTests.cpp:1406
Value of: slot.portableAt.empty()
  Actual: false
Expected: true
existing compatible tokens must avoid another split
/app/tests/slotSessionStateTests.cpp:1411
Expected equality of these values:
  m_cache.snapshot().entries
    Which is: 3
  1u
    Which is: 1
do not serialize an already cached boundary again
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionBoundaryTest.*' --gtest_output=xml:/mm/task/step4/dedup-suite.xml
suite result: 9 tests, 1 failed, 0 skipped
also failed: none
```

## Restored verification and recovery

The interrupted implementation run was recovered in commit `cb6b720`. Its
restored affected matrix completed before interruption:

```sh
mm run --lock gpu -- env \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SessionCacheTest.*:SessionCacheWorkspaceTest.*:SlotSessionStateTest.*:SlotSessionBoundaryTest.*:LlamaSequenceStateTest.*:ChatFormatCheckpointTest.*:LlamaPortableMappingTest.*-SlotSessionStateTest.FailedTargetDraftAndAnchorRestoreClearOnlyIdleDestination' \
  --gtest_output=xml:/mm/task/step4/final-matrix.xml
```

Result: **46 passed, zero failures, zero skips**. The inherited crashing test
named above was explicitly excluded, with unchanged-baseline reproduction
reported to #1124. All nine new capture tests ran in this matrix.

The recovery run inspected the implementation, all nine isolated falsification
records, their owning-suite XML, restoration checks and final matrix XML. The
production `slotEngine.cpp` SHA-256 is
`27e5baf011d975324b479a497695e63f1abd502a23e3374384e02c353d3ad170`,
matching every saved mutation restoration and the final original. All five
source/test files also match the exact copies restored after the unchanged
baseline crash comparison. No mutation is retained.

The recovery run fetched both model references again and rebuilt the recovered
commit with `mm run --lock gpu -- ./build.sh`; it passed. The interrupted
ordinary-gate attempt produced no final XML and is not counted as a completed
run.

The recovery gate runs the normal binary without model environment variables:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:/mm/task/step4/resume-ordinary.xml
```

Its model-dependent skips are separate from the fixture-enabled matrix above.
The disabled step-1 provider acceptance test stays disabled until the ordered
restore/selection work is delivered; it is not claimed as passing coverage.
Result: **950 passed, 254 optional/model-fixture skips, zero failures**, plus
that one disabled acceptance test. The binary exited successfully. The final
recovery build and gate use the restored implementation; no further source or
test edits followed them.
