# Cold prefill delivery and final verification — task #1110

**Status: step 7 verification completed.** The Debug build, full test binary,
model-backed regression, catalog/schema checks and both reduced traced
harnesses passed. The final results below supersede the earlier lock-wait
checkpoint; its cancelled requests are retained as history.

Delivery uses the existing load-time `prefill_yield=50`, with an opt-in
benchmark, raw timestamp analysis, multi-generator lifecycle coverage and
[server guidance](server.md). No production scheduler, option, schema,
classification threshold or piece budget changes are delivered.

The [acceptance disposition](cold-prefill-disposition.md) records the user's
explicit waiver of performance testing on this shared host. The <=2x
per-generator target remains **unproven**. All historical observations remain:
initial fixed-50 ratios 1.892–1.955x, later misses at 2.219x, 2.004x and 5.804x.
All 27 earlier jobs requested quiet but the host ignored it. This does not
establish the cause of the variability. The original unrecorded agents'
4–5x report remains unverified.

Fixed 50 gives compatible generators/shorter prompts a larger collective
accounted share than fixed 25, at the cost of a longer cold start. The
original sustained observations show mean TTFT +53.4%, completion +53.0%
and wall-prefill throughput -34.8%. They are shared-host observations,
not guarantees. Adaptation would use the same 50% share during the proposed
full-contention trigger and restore a lower configured share outside it.
The evidence does not justify adding that option or show it would fix
the misses. Conditional steps 2 and 3 were explicitly closed as unnecessary.

## Verification protocol

Run inside the project container on the existing task branch. Each build
or inference job uses its own `mm run --lock gpu`, releasing it between jobs.
Quiet is not required for these functional checks under the user's waiver.
No server daemon, fresh 120K performance collection or universal CI timing
assertion is used.

```bash
mm ref get qwen35-0.8b-vision-test
mm ref get qwen-gguf-reasoning-test
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests
```

The full binary runs with no model-path variables and no benchmark opt-ins.
Available fixtures are then exercised separately, rather than treating
fixture skips as evidence:

```bash
mm run --lock gpu -- env \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaColdPrefillLifecycleTest.*:LlamaParallelSlotsTest.*:YieldingPrompts.*:LlamaLoadOptionsTest.PinnedUnloadAndLoadKeepFlashAttnAndKvTypes:LlamaLoadOptionsTest.UnpinnedCompletionAndSchedulerReplayNonBestVariantAndOptions:LlamaSlotEngineTest.UnloadingTheModelEndsItsRunningRequest:LlamaSlotEngineTest.StoppedAndUnloadedEnginesCannotExposeDetachedRecords:RuntimeOptionsRegistryTest.*:RuntimeOptionsHttpTest.*:ModelConfigSchemaTest.*:ModelConfigEnforcementTest.*'
```

The reduced benchmark checks use 16384 cold cells, three 128-cell generator
prompts and eight delivery intervals, fixed 50, with the timing observer
enabled. Run each selector as a separate locked job:

```bash
mkdir -p "$MM_TASK_DIR/final"
for selector in ThreeGeneratorsAndOneColdTextPrefill ReturningShortTurnThenLoneColdPrefill; do
  mm run --lock gpu -- env \
    COLD_PREFILL_BENCHMARK=1 COLD_PREFILL_MODE=cold COLD_PREFILL_TRACE_TIMING=1 COLD_PREFILL_YIELD=50 \
    COLD_PREFILL_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
    COLD_PREFILL_CELLS=16384 COLD_PREFILL_GENERATOR_CELLS=128 COLD_PREFILL_BURST=8 \
    COLD_PREFILL_OUTPUT="$MM_TASK_DIR/final/$selector.json" \
    ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter="ColdPrefillBenchmarkTest.$selector"
done
```

These reports must be `reference_size=false`. They verify actual yielding,
valid overlap, zero cold reuse, delivery/completion, returning prefix reuse,
retirement/lone progress and observer accounting. They cannot establish
the reference latency target and have no corresponding performance baseline.

## Test falsification and scope

This final step changes documentation only. It adds or changes no test, so
there is no new assertion requiring mutation or a schema/framework exemption.
Every test added or changed earlier has recorded behavior-specific single
and containing-suite failures, actual assertion values, collateral failures
and exact source restoration:

- [Original sustained harness](cold-prefill-test-evidence.md).
- [Both multi-generator lifecycle selectors](cold-prefill-lifecycle-test-evidence.md).
- [Returning/lone harness and changed sustained selector](cold-prefill-diagnostics-test-evidence.md).
- [Actual debt observer in both harness selectors](cold-prefill-timing-test-evidence.md).

Existing classification, runtime registry/catalog/dashboard fixture and
schema tests are rerun unchanged. No conditional adaptive-policy seam or
synthetic-duration policy tests were added because that policy was not
implemented. The benchmark-only paired timing analyzer has syntax/CLI checks
and reduced observer checks; it has not analyzed a fresh traced full reference
dataset. That planned replay was not performed and is waived for acceptance.

Earlier portable task evidence remains in attachments 4251 (reference),
4259 (verified lifecycle), 4264 (diagnostics), 4269 (replication) and
4278 (timing observer/control audit). Their reports retain raw timestamps,
exact replay commands, build/model/backend settings, all passes and misses,
and reviewed figures. Final checks do not replace those observations.

## Step 7 checkpoint — 2026-12-20, run 37098

| Check | Actual result |
| --- | --- |
| `mm run --lock gpu -- ./build.sh` | Passed; GPU granted after 231 seconds, all 94 build steps completed. |
| CPU-only registry/catalog/schema selection below | 27 tests in three suites passed, zero skips/failures, 171 ms. |
| Original nine-report summary reproduction | Byte-identical to the retained step-1 summary. |
| Production source/schema/catalog comparison | SlotEngine, RuntimeOptions, ModelRuntime, model schema and dashboard fixture byte-identical to the pre-task revision. |
| Local documentation links, Python AST and shell syntax, `git diff --check` | Passed. |
| Full Debug test binary | Not started: GPU request still waiting at 15:25:15 UTC after submission at 15:15:06 UTC; then cancelled. |
| Model-backed regression and reduced traced harness checks | Not started; sequential runner stopped while its first job was waiting. |

The CPU-only command needs no hardware lock and loads no model:

```bash
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='RuntimeOptionsRegistryTest.*:ModelConfigSchemaTest.*:ModelConfigEnforcementTest.*' \
  --gtest_output="xml:$MM_TASK_DIR/final/cpu-catalog.xml"
```

The successful Debug binary has build metadata `0.1.17+143.6ccad26.dirty`;
the dirty changes were documentation. Binary/model/source hashes and the
generated build header are retained. No test or production source was
modified in this run, and no mutation was applied.

Task 1108, run 36845, held the sole GPU for its full test binary when the
bounded wait ended. Lock status exposes `worker={}`; worker version/release
are unavailable. The waiting runner was terminated, and `mm` confirmed:
`cancelled while waiting for gpu — the shell that started mm (pid 795) exited`.
There is no test failure, skip, full-suite success or model-backed success
to infer from that cancelled request. Earlier model-backed results remain
historical evidence, not completion of this final gate.
Both waiting processes are absent, but later status snapshots still list
the cancelled waiter. Evidence was added to existing master-mind issue
**#1122**; this establishes a status inconsistency, not that the cancelled
test can execute later. No tooling workaround was introduced.

The checkpoint under `$MM_TASK_DIR/final` retains build/stdout/stderr,
catalog XML, commands, hashes, summary reproduction, lock snapshots and the
unchanged reviewed comparison plots. `run-tests.sh` contains the remaining
full/regression/reduced-harness jobs, each separately GPU locked. Resume
step 7 when that lock can be acquired; record actual results and named
skips before ticking the step or submitting the single review.

## Final functional verification — 2026-12-20, run 37339

The GPU was available on resumption. The exact previously built Debug binary
and all test/production source hashes matched the checkpoint, so no redundant
build was needed. The successful build above remains the final build gate.
The tested source is `e03ac54`; subsequent changes only correct and complete
this documentation. Each inference job acquired and released its own GPU
lease. Quiet was omitted under the explicit user waiver. No fresh 120K
performance trial was run.

| Job using the protocol above | Tests | Passed | Skipped | Failed | Test time |
| --- | ---: | ---: | ---: | ---: | ---: |
| Full Debug binary, no model variables or benchmark opt-ins | 1180 | 936 | 244 | 0 | 135.728 s |
| Model-backed regression plus registry/catalog/schema/HTTP | 51 | 50 | 1 | 0 | 136.569 s |
| Reduced `ThreeGeneratorsAndOneColdTextPrefill`, timing enabled | 1 | 1 | 0 | 0 | 18.412 s |
| Reduced `ReturningShortTurnThenLoneColdPrefill`, timing enabled | 1 | 1 | 0 | 0 | 11.840 s |

Every corrected final verification job exited zero, with zero XML errors. The earlier CPU-only
27-test pass is also retained. The model-backed selection includes both new
lifecycle selectors with speculation off/on, actual drafting, embedded
completion, scheduler cancellation/replacement/unload, in-process HTTP,
generator retirement/lone progress and Ready-to-Loaded recreation. Its sole
skip is `LlamaParallelSlotsTest.AggregateThroughputOnOneAndFourSlots` because
`SLOTS_BENCH` is unset. No fixture-dependent test in that selection skipped.
The embedded lifecycle selector observed maximum contended/lone pieces of
512/1024 cells in both modes; these are functional observations, not gap
or throughput guarantees.

All **244** full-binary skipped selectors and their exact reasons are retained
in `final/full-named-skips.md`, `final/full-named-skips.json` and `full.xml`
in the portable final evidence attached to task #1110. They include absent
model/adapter/vision/audio fixtures, live-server/network checks and the opt-in
performance benchmarks. In particular, the full run skips both cold-prefill
harnesses and both new lifecycle selectors without their opt-ins/fixtures;
the explicit final jobs above subsequently exercise all four. Skips are not
performance evidence. No server daemon was launched.

Both reduced reports have `valid=true`, `reference_size=false`, cold cache
count zero and eight delivery intervals per generator entirely inside cold
prefill overlap with all three generators active. Both cold requests finish
successfully. An independent read-only archive verifier
(`final/verify-reduced.py`) checks raw delivery boundaries and reconstructs
accounted durations from consecutive actual debt observations:

| Reduced scenario | Retained prefill steps | Retained generation steps | Accounted prefill/generation |
| --- | ---: | ---: | ---: |
| Sustained | 28 | 241 | 4578.242 / 4578.594 ms |
| Returning/lone | 3 | 23 | 382.328 / 343.914 ms |

These are only steps without an intervening classification/debt reset.
The returning request reuses 170 cells and completes before cold first
delivery. The lone observation contains 25 steps with confirmed work
decreasing from 14336 to 2048 cells; the cold request then completes.
Neither report has a no-cold baseline, quiet exclusion or reference-sized
workload, so neither establishes the <=2x target or explains the historical
misses. The raw report's optional `revision` field is `UNDECLARED`; the
separate source/binary manifests identify the exact tested source and binary
instead. Library metadata is `0.1.17+143.6ccad26.dirty`, llama.cpp `b12977`.

### Corrected replay setup and retained failures

The first attempt at each reduced selector omitted the mandatory
`COLD_PREFILL_MODE=cold` environment variable from the documented command
and local runner. Both failed immediately at
`tests/coldPrefillBenchmarkTests.cpp:214`:
`ASSERT_NE(mode, nullptr)`, actual `NULL` versus `nullptr`, zero milliseconds.
No model setup or inference ran. These are command/setup failures, not test
falsification or scheduling evidence. Both original stdout/stderr/XML files
and the original runner are retained under `final/missing-mode/` and
`final/missing-mode-run-tests.sh`; `results.txt` retains both failed attempts.

The command and runner now explicitly set `COLD_PREFILL_MODE=cold`, as shown
above. Only the two affected jobs were rerun, with the passing results in the
table. No test assertion, workload or production behavior was changed.

### Source and evidence integrity

SlotEngine, RuntimeOptions, ModelRuntime, the model schema and dashboard
catalog fixture remain byte-identical to the pre-task parent `26a4fcf`.
The test source and binary hashes match the successful Debug build; there is
no retained mutation. The original nine-report summary still reproduces
byte for byte. Python AST checks, shell syntax, local documentation links
and `git diff --check` pass. No tests changed in this final step, so no new
behavior-specific falsification or exemption is needed. The archive verifier
checks immutable recorded observations, rather than a production behavior
branch; it does not replace the earlier falsification records.

The final portable evidence retains the build logs/header, all final test
stdout/backend logs/XML, every named skip, both initial setup failures,
corrected runners, raw reduced timestamps, independent debt/overlap checks,
source/binary/model manifests and the previously reviewed comparison figures.
Those figures compare retained collections on unchanged scheduling code,
not a causal before/after implementation change. All historical performance
limits and misses remain unchanged. There are no outstanding functional
gates; the unperformed controlled performance replay remains explicitly
waived, and the <=2x target remains unproven.
