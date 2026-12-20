# Timing observer falsification — task #1110, step 6

The timing observer extends two existing opt-in model-backed selectors.
Both were falsified on 2026-12-20, individually and in their containing suite.
This checks that the new trace assertions depend on reading actual engine
debt; it does not prove a performance target. Earlier engine-behavior
falsifications remain in [diagnostics evidence](cold-prefill-diagnostics-test-evidence.md).
No new schema, docs, framework or constant test needs an exemption.

The mutation changes only the test observer read, not scheduling:

```text
tests/llamaSlotEngineTestAccess.h:30
static double yieldDebt(const SlotEngine &engine) { return engine.m_yieldedMs; }
->
static double yieldDebt(const SlotEngine &engine) { return 0.0; }
```

Each build/test job held its own GPU lock; the runner also requested quiet for
each inference job. The host ignored quiet (master-mind issue #1117); these
are functional/falsification runs, not performance evidence.
Release build succeeded with the mutation. The model was
the acquired `qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf` fixture.
Shared environment for the commands below:

```bash
export COLD_PREFILL_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf
export COLD_PREFILL_BINARY=./build/linux_x64_release/arbiterai_tests
export COLD_PREFILL_CELLS=16384 COLD_PREFILL_GENERATOR_CELLS=128 COLD_PREFILL_BURST=8
export COLD_PREFILL_TRACE_TIMING=1
mm run --lock gpu -- ./build.sh release
```

## Sustained selector

Test: `ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill`.
Break: the accessor at line 30 above.

Single command (also saved as
`bash "$MM_TASK_DIR/timing/run-smoke.sh" mutation-sustained ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill`):

```bash
export COLD_PREFILL_FILTER=ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill
bash scripts/runColdPrefill.sh 50 1 "$MM_TASK_DIR/timing/mutation-sustained"
```

Failed with `coldPrefillBenchmarkTests.cpp:599/600`:
`prefillAccounted > 0`, actual `0 vs 0`, and
`generationAccounted > 0`, actual `0 vs 0`.
The single test ran real inference and failed after 11768ms, exit 1.

Containing suite command:

```bash
export COLD_PREFILL_FILTER='ColdPrefillBenchmarkTest.*'
bash scripts/runColdPrefill.sh 50 1 "$MM_TASK_DIR/timing/mutation-suite"
```

Same two failures in the sustained selector (10207ms).
Also failed: `ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill`,
the same two observer assertions, and nothing else.

## Returning/lone selector

Test: `ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill`.
Break: the same accessor at line 30.

Single command (also saved as
`bash "$MM_TASK_DIR/timing/run-smoke.sh" mutation-returning ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill`):

```bash
export COLD_PREFILL_FILTER=ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill
bash scripts/runColdPrefill.sh 50 1 "$MM_TASK_DIR/timing/mutation-returning"
```

Failed with the same two assertions at lines 599/600:
prefill accrual sum `0` versus `>0`; generation repayment sum `0` versus `>0`.
The single test ran real inference and failed after 6375ms, exit 1.

The containing command is the shared suite invocation above. Same two
failures in the returning/lone selector (7121ms).
Also failed: `ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill`,
the same two observer assertions, and nothing else.

The containing suite ran both selectors, exit 1. Cold completion, reference
burst overlap, cache reuse and lone-progress assertions still passed.
These are observed assertion failures, not build, fixture or collection
failures. Raw logs and JSON reports retain `valid=false`.

## Exact restoration

The entire pre-mutation header was saved before editing. It was copied back
and compared with `cmp`; bytes matched. The restored header diff contains
only the intended one-line accessor addition. The staged diff and production
source diff were empty; `git diff --check` passed. The mutation was not kept.
Restored build/single/suite results and portable evidence are reported with
the [timing investigation](cold-prefill-timing-investigation.md).
