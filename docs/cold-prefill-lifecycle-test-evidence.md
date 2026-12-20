# Cold prefill lifecycle regression coverage

Task #1110 uses the existing fixed `prefill_yield=50`; reference measurements
made an adaptive policy and new runtime option unnecessary. These tests exercise
the shared engine's existing behavior and lifecycle, not the 120K-token
performance target.

`LlamaColdPrefillLifecycleTest` extends the existing parallel-slot helpers. Both
tests run with speculation disabled and with MTP enabled, using
`MTP_MODEL_PATH` (Qwen3.5 with nextn layers). Without that fixture they are named
skips, never performance evidence. The exercised fixture is
`qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf`, SHA256
`49738991d8d1441056f9048043a518bf61ff8c83bb51eed9b621358f7797da30`.

The workload has four slots, three ongoing scheduler generators and a
9024-token cold text request with prefix reuse disabled. It requests context
65536, batch/microbatch 1024/512, eight generation/batch threads, no checkpoints,
fixed 50 and reasoning budget zero. The runtime fit caps the context to 32768
per sequence in the exercised configuration (`n_ctx=131072`, four sequences).
Backend logs retain the actual allocation. This is a correctness workload,
distinct from the separately declared reference performance configuration.

The tests observe attempted prefill cells through the existing internal
pre-decode callback; the callback returns zero and does not replace backend
execution. The helper reads actual slot state, confirmed progress and batch
attempts on the engine thread. It adds no production telemetry or scheduling
seam.

- `EmbeddedColdPrefillSurvivesRetirementDisconnectAndReadyRecreation` injects an
  embedded cold request beside three scheduler generators. It checks bounded
  contended pieces, generator progress, cancellation through the same scheduler
  operation used on client disconnect, an in-process HTTP completion in the
  released slot, and successful cold completion with the expected answer. Once
  all generators retire, a lone prefill uses pieces larger than 512 cells.
  With MTP enabled it also unloads a pinned model to Ready and recreates its
  engine without option overrides, checking four slots, fixed 50, speculation
  and actual drafting. This simulates disconnect cancellation; it does not
  assert transport-level socket-disconnect detection.
- `CancellationAndUnloadReleaseContendedSchedulerSlots` cancels the scheduler
  cold prefill, checks its job and channel results, admits a replacement cold
  request into that slot, then unloads the four occupied slots. Every job and
  channel must end with `ModelNotLoaded`, the context and runtime engine must
  be released, and all four KV records must be empty.

The initial Debug build and containing suite passed: two tests, no skips,
58523 ms. Both speculation modes reported 512-cell maximum contended pieces
and 1024-cell maximum lone pieces. These are observed correctness values,
not timing guarantees.

## Replay

Run from the project container at the task revision:

```bash
mm ref get qwen35-0.8b-vision-test
mm ref get qwen-gguf-reasoning-test
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- env \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaColdPrefillLifecycleTest.*'
```

The same fixture environment is used for each single selector, falsification
suite and restored regression run. Each build/test job takes its own GPU lock.
These runs measure functional assertions, so they do not take a quiet lock or
provide new performance evidence. Raw stdout, backend stderr, Google Test XML,
build logs and exact mutation source are retained under `$MM_TASK_DIR/step4`.

## Falsification: bounded contended pieces

Test:
`LlamaColdPrefillLifecycleTest.EmbeddedColdPrefillSurvivesRetirementDisconnectAndReadyRecreation`.

Break at `src/arbiterAI/slotEngine.cpp:1252`:
`if(m_prefillYield>0)` → `if(m_prefillYield>90)`. This disables the real yielding
classification while preserving the configured value and real inference.
The mutant built successfully.

With the Replay environment, the single command selected
`--gtest_filter='LlamaColdPrefillLifecycleTest.EmbeddedColdPrefillSurvivesRetirementDisconnectAndReadyRecreation'`;
the second command selected the entire containing suite,
`--gtest_filter='LlamaColdPrefillLifecycleTest.*'`.
The archive's exact invocations are:

```bash
bash "$MM_TASK_DIR/step4/run-suite.sh" yield-mutation-single \
  'LlamaColdPrefillLifecycleTest.EmbeddedColdPrefillSurvivesRetirementDisconnectAndReadyRecreation'
bash "$MM_TASK_DIR/step4/run-suite.sh" yield-mutation-suite \
  'LlamaColdPrefillLifecycleTest.*'
```

Both runs failed the intended assertion at `llamaProviderTests.cpp:5767`:
maximum contended piece **1021 versus <=512** without speculation and
**1012 versus <=512** with MTP. Both also failed the same test's lone-piece
assertion at line 5837 without speculation: **0 versus >512**. Disabling
yielding let the cold request consume its remaining long work during the HTTP
request, before the remaining generators retired.

**Also failed**, read from the containing-suite run:
`LlamaColdPrefillLifecycleTest.CancellationAndUnloadReleaseContendedSchedulerSlots`,
at line 5876, **1021 versus <=512** without speculation and
**1012 versus <=512** with MTP. No other failures occurred. Both tests
cover the same yielding behavior. The two-test suite is the containing suite
for each new test; existing suites in the same source file are verified
separately after restoration.

The exact saved source was restored and `cmp` passed. The engine source diff
and index diff were inspected and empty before the next mutation.

## Falsification: occupied slots finish on unload

Test:
`LlamaColdPrefillLifecycleTest.CancellationAndUnloadReleaseContendedSchedulerSlots`.

Break at `src/arbiterAI/slotEngine.cpp:379`:
`finish(slot, ErrorCode::ModelNotLoaded)` →
`finish(slot, ErrorCode::Cancelled)`. Only the occupied-slot shutdown result
changes; cancellation, queue handling and real decode remain intact. The mutant
built successfully.

Using the Replay environment, the exact archive commands are:

```bash
bash "$MM_TASK_DIR/step4/run-suite.sh" unload-mutation-single \
  'LlamaColdPrefillLifecycleTest.CancellationAndUnloadReleaseContendedSchedulerSlots'
bash "$MM_TASK_DIR/step4/run-suite.sh" unload-mutation-suite \
  'LlamaColdPrefillLifecycleTest.*'
```

The single run failed all four job-result assertions at
`llamaProviderTests.cpp:5884` and all four channel-result assertions at line
5887, in each speculation mode: actual **Cancelled (16, hex 10)** versus
expected **ModelNotLoaded (10, hex 0A)**. There were 16 assertion failures.
The cold cancellation before unload still passed.

The containing suite reproduced exactly those 16 failures at the same lines and
values. **Also failed: none.** The embedded/HTTP/recreation test passed both
speculation modes with this mutation. Restoring the exact saved source passed
`cmp`; engine source and staged diffs were inspected and empty, and
`git diff --check` passed before rebuilding.

These are the only two new/changed tests in step 4. Neither needs an exemption
from behavior-specific falsification; both executed successful fixture setup
and backend work before the intended assertions failed.

## Restored verification

`mm run --lock gpu -- ./build.sh` passed after both mutations were removed.
Each new test then passed alone, with both speculation modes:

| Selector under `LlamaColdPrefillLifecycleTest` | Result | Duration |
| --- | --- | --- |
| `EmbeddedColdPrefillSurvivesRetirementDisconnectAndReadyRecreation` | Passed, no skips | 25855 ms |
| `CancellationAndUnloadReleaseContendedSchedulerSlots` | Passed, no skips | 22107 ms |

The archive labels are `restored-embedded-single` and `restored-unload-single`.
The combined regression command uses the Replay fixture environment and this
complete filter:

```text
LlamaColdPrefillLifecycleTest.*:LlamaParallelSlotsTest.*:YieldingPrompts.*:LlamaLoadOptionsTest.PinnedUnloadAndLoadKeepFlashAttnAndKvTypes:LlamaLoadOptionsTest.UnpinnedCompletionAndSchedulerReplayNonBestVariantAndOptions:LlamaSlotEngineTest.UnloadingTheModelEndsItsRunningRequest:LlamaSlotEngineTest.StoppedAndUnloadedEnginesCannotExposeDetachedRecords
```

Archive command:

```bash
bash "$MM_TASK_DIR/step4/run-suite.sh" restored-regression \
  'LlamaColdPrefillLifecycleTest.*:LlamaParallelSlotsTest.*:YieldingPrompts.*:LlamaLoadOptionsTest.PinnedUnloadAndLoadKeepFlashAttnAndKvTypes:LlamaLoadOptionsTest.UnpinnedCompletionAndSchedulerReplayNonBestVariantAndOptions:LlamaSlotEngineTest.UnloadingTheModelEndsItsRunningRequest:LlamaSlotEngineTest.StoppedAndUnloadedEnginesCannotExposeDetachedRecords'
```

Result: **23 tests from five suites, 22 passed, one named skip, zero failures**
(110257 ms). The skip is
`LlamaParallelSlotsTest.AggregateThroughputOnOneAndFourSlots`: `SLOTS_BENCH`
is unset. It is an opt-in performance benchmark and was intentionally not
enabled for this correctness run. No fixture-dependent test in this selection
skipped. The new two-test suite passed in 47785 ms, exercising both speculation
modes again, alongside the existing long/short classification, multi-request,
prefix reuse, disconnect cancellation, unload and load-option regression checks.

This step does not repeat the full repository test binary or catalog/schema
gates; those remain the final step's required verification. Returning-turn
latencies, contention transitions and long-context cold-start cost diagnostics
remain in step 5. No production code changed and no new performance claim is
made by these functional tests.
