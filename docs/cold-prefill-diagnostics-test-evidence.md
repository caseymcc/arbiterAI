# Step 5 harness falsification

Two selectors are new or changed in `tests/coldPrefillBenchmarkTests.cpp`.
Both ran against real SlotEngine behavior with narrowly mutated production
code, singly and in their containing file/suite. Neither uses a schema,
constant, framework or docs exemption. Reduced dimensions below verify the
harness; they are not reference performance evidence.

Each command uses `scripts/runColdPrefill.sh`, which takes its own
`mm run --lock quiet --lock gpu`. Every build separately used
`mm run --lock gpu -- ./build.sh`. Raw commands, stdout/backend logs, JSON,
patches and exact saved/restored engine source are retained under
`$MM_TASK_DIR/step5` and in the portable evidence archive.

## ReturningShortTurnThenLoneColdPrefill

Test: `ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill`.

Break: `src/arbiterAI/slotEngine.cpp:637`:

```cpp
reused=keepResident(slot, job, residentReuseLength(slot, job));
```

became:

```cpp
reused=keepResident(slot, job, 0);
```

This disables actual resident-prefix retention while preserving slot selection,
admission, real inference, completion and all cold/no-reuse work.

Single command:

```bash
COLD_PREFILL_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
COLD_PREFILL_CELLS=16384 COLD_PREFILL_GENERATOR_CELLS=128 COLD_PREFILL_BURST=8 \
COLD_PREFILL_FILTER=ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill \
bash scripts/runColdPrefill.sh 50 1 "$MM_TASK_DIR/step5/cache-single"
```

Failed with the intended assertions at test lines 487–488: `cachedCells`
actual **0**, expected **>=128**; uncached `promptCells-cachedCells`
actual **202**, expected **<=33**. The test executed successfully through cold
completion, then failed its assertions (7989 ms, exit 1, report `valid=false`).

Containing-file command: same environment/dimensions, with
`COLD_PREFILL_FILTER='ColdPrefillBenchmarkTest.*'` and output
`"$MM_TASK_DIR/step5/cache-suite"`. The same two assertions failed with the
same values (8348 ms). **Also failed: none.**
`ThreeGeneratorsAndOneColdTextPrefill` passed under this mutation (15441 ms).
The containing run selected both tests, exited 1, and retained `valid=false`.

## ThreeGeneratorsAndOneColdTextPrefill

Test: `ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill`.
Its shared preparation/cleanup was extended for diagnostics, so step 1's
falsification was repeated rather than assumed sufficient.

Break: `src/arbiterAI/slotEngine.cpp:50`:
`m_prefillYield(std::clamp(prefillYield, 0, 90)),` became `m_prefillYield(0),`.
This disables actual fixed yielding, preserving real inference and delivery.

Single command:

```bash
COLD_PREFILL_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
COLD_PREFILL_CELLS=4096 COLD_PREFILL_GENERATOR_CELLS=128 COLD_PREFILL_BURST=16 \
COLD_PREFILL_FILTER=ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill \
bash scripts/runColdPrefill.sh 50 1 "$MM_TASK_DIR/step5/yield-single"
```

Failed with `EXPECT_TRUE(overlap)` at test line 400: actual **false** for all
three streams. Burst ends were **4118.532527**, **4120.700586** and
**4122.854138 ms**, versus cold first delivery **3916.424780 ms**.
Exit 1, 4773 ms, report `valid=false`.

Containing-file command: same environment/dimensions, with
`COLD_PREFILL_FILTER='ColdPrefillBenchmarkTest.*'` and output
`"$MM_TASK_DIR/step5/yield-suite"`. The same three overlap assertions failed:
ends **4318.549600**, **4320.696880**, **4322.846765 ms** versus first cold
delivery **4127.683063 ms** (4939 ms).

**Also failed:** `ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill`
(4340 ms), at line 319: `m_streams[3].delivery.empty()` actual **false**,
expected **true**, with “retirement must follow the sustained burst during
prefill.” No other tests exist in this dedicated file/suite. This is a related
overlap assertion, not a fixture, collection or build failure.

## Restoration and exploratory runs

After each mutation the exact saved pre-mutation bytes were restored and `cmp`
passed against both that copy and the original step-5 engine source.
`git diff -- src/arbiterAI/slotEngine.cpp`, `git diff --staged` and
`git diff --check` were inspected before retaining changes. No production
mutation is delivered.

Two initial exploratory Debug runs were deliberately interrupted via SIGTERM to
their `mm run` wrappers before emitting a report. They exposed a harness error:
`runExclusive` waits for active slots, so installing the observer after the
generators started delayed cold admission. Installation now occurs while idle
after warmup; cleanup stops/joins the engine before observer storage dies.
Their logs (`initial-single`, `phase-single`) are retained. They are neither
falsification nor performance evidence. The corrected reduced diagnostic passed
(8438 ms), reusing 170/202 cells with a 32-cell suffix, before the mutations.

The restored verification results and full-size diagnostic measurements are
reported in [cold-prefill-diagnostics-results.md](cold-prefill-diagnostics-results.md).
The restored Debug build passed. Both single selectors passed at 16384/128/8:
returning/lone 8614 ms, sustained 15287 ms. Their containing suite then passed
both tests (14816/8184 ms; total 23002 ms), zero skips or failures.
The original sustained summary was regenerated from all nine retained JSONs and
matched byte for byte. Both summary scripts retain raw timestamps and distinguish
the sustained scenario from the returning/lone scenario.
