# Cold prefill harness falsification

Step 1 adds one test:
`ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill`.
Its dedicated file/suite contains no other tests. There are no new schema,
constant, or framework tests exempted from falsification in this step.

The mutation was `src/arbiterAI/slotEngine.cpp:50`:

```cpp
m_prefillYield(std::clamp(prefillYield, 0, 90)),
```

became:

```cpp
m_prefillYield(0),
```

This disables the actual fixed yielding behavior while leaving admission,
model execution, sampling, completion and the harness intact. It is a temporary
test mutation, not a delivered scheduler change.

After `mm run --lock gpu -- ./build.sh`, the single-test command was:

```bash
COLD_PREFILL_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
COLD_PREFILL_CELLS=4096 COLD_PREFILL_GENERATOR_CELLS=128 COLD_PREFILL_BURST=16 \
bash scripts/runColdPrefill.sh 50 1 "$MM_TASK_DIR/falsification/single"
```

It ran the selected test and failed at the intended overlap assertion,
`EXPECT_TRUE(overlap)`, actual `false`, expected `true`. The three generator
burst ends were 6198.901410, 6202.111439 and 6205.298164 ms; cold first delivery
was 5840.503065 ms. The output was retained with `valid=false`.
This was an assertion failure after successful fixture construction and
execution, not a build or collection failure.

The containing-file/suite command, with the same mutation still applied, was:

```bash
COLD_PREFILL_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
COLD_PREFILL_CELLS=4096 COLD_PREFILL_GENERATOR_CELLS=128 COLD_PREFILL_BURST=16 \
COLD_PREFILL_FILTER='ColdPrefillBenchmarkTest.*' \
bash scripts/runColdPrefill.sh 50 1 "$MM_TASK_DIR/falsification/suite"
```

It also failed only this test, at the same three overlap assertions:
generator ends 6767.363864, 6772.223146 and 6776.858616 ms versus cold first
delivery 6467.020466 ms. **Also failed: none.** The dedicated suite selected
one test, matching the whole file.

The source was copied before mutation to
`$MM_TASK_DIR/falsification/slotEngine.cpp.original`, restored from that copy,
and compared byte for byte with `cmp`. Both `git diff -- src/arbiterAI/slotEngine.cpp`
and `git diff --staged` were inspected: neither retained a mutation.
Raw single/suite logs, backend logs and rejected JSON reports are retained
under `$MM_TASK_DIR/falsification`.

After restoration, the same 4096/128/16 smoke dimensions passed both the
single selector (5243 ms) and containing suite (6144 ms), each with
`valid=true`. Their raw outputs are in `falsification/restored-single` and
`falsification/restored-suite`. The initial 4096/128/8 smoke also passed.
The Release build completed before reference measurement.
