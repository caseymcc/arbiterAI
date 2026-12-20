# Cold text prefill reference

The [step 1 observations](cold-prefill-reference-results.md) recorded every
generator below 2x baseline at fixed 50, with a longer cold start. Later
validation recorded misses. A subsequent
[control audit](cold-prefill-timing-investigation.md) found that all 27 earlier
performance jobs requested quiet but the host ignored it. These retained
observations do not establish controlled performance acceptance.
No adaptive policy or new option has been implemented.

The user subsequently waived performance testing for acceptance on this
shared host. The [step 6 disposition](cold-prefill-disposition.md) closes that
decision without a new replay or a claim that the <=2x target is met.
The [server guidance](server.md) documents the fixed setting and its limits.
The [final verification record](cold-prefill-final-verification.md) records
the completed build, full binary, model-backed checks and named skips.

The later [step 5 validation](cold-prefill-diagnostics-results.md) contains a
fixed-50 target miss against fresh baselines collected after the diagnostic
block. The [step 6 interleaved replication](cold-prefill-replication-results.md)
also contains fixed-50 misses. Those observations are retained under the
disposition above. The original reference result is not a guarantee
for every later trial.

`ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill` is an opt-in
SlotEngine library harness. It does not launch a server or impose a universal
CI latency assertion. The baseline uses the same four-slot context allocation
as the cold workload, with three generators and one spare slot.

Use a real GGUF with native context of at least 124096 tokens. The task's
reference candidate is `ggml-org/Qwen3.5-0.8B-GGUF`,
`Qwen3.5-0.8B-Q8_0.gguf` from the `qwen35-0.8b-vision-test` reference.
The harness asserts the native limit, actual slot count, GPU availability when
requested, zero cold cached cells, successful fixed cold completion, and valid
overlap. It rejects an invalid burst rather than publishing it as success.

Run one process per measurement job, taking quiet and hardware locks for each
process for controlled performance evidence. **Verify that quiet is actually
granted before describing a run as controlled.** If `mm` reports
`'quiet' is not managed ... continuing without it`, exit status zero does not
prove the lock was held. The current localworker-native host has this problem
(master-mind issue #1117). The user permits continuing without quiet here and
does not require performance tests for acceptance. Any optional shared-host
replay must disclose this missing control; the commands below do not establish
a performance guarantee. In a master-mind project container:

```bash
mm ref get qwen35-0.8b-vision-test
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- ./build.sh release
mkdir -p "$MM_TASK_DIR/reference"
export COLD_PREFILL_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf
export COLD_PREFILL_GPU_LAYERS=99
export COLD_PREFILL_BINARY=./build/linux_x64_release/arbiterai_tests
for trial in 1 2 3; do
    for mode in baseline 50 25; do
        bash scripts/runColdPrefill.sh "$mode" "$trial" "$MM_TASK_DIR/reference"
    done
done
python3 scripts/summarizeColdPrefill.py "$MM_TASK_DIR"/reference/*.json \
    > "$MM_TASK_DIR/reference/summary.md"
```

Each process loads and warms the model/backend with a separate 4096-cell,
16-output-token request. It prepares all inputs and samplers before starting
the three comparison generators. Those generators each start from 4096 text
tokens, with temperature zero, seed 1234, EOS ignored, no adapters, effective
priority zero, and no speculation. After every generator has delivered at
least 32 tokens, it admits a 120000-token cold text prompt. All requests disable
prefix reuse; host session caching is absent. The numbered-note text is
tokenized by the loaded model and truncated to the exact declared token count.
This is a scheduler workload, not a long-context comprehension evaluation.

Every generator's measured burst is 128 token intervals (129 delivery
timestamps), starting with its first delivery after cold slot admission.
The baseline uses the corresponding admission marker without a cold request.
Each cold burst must finish strictly before the cold request's first token.
Generators remain active through the cold request's 16-token completion,
then deliver another 128-interval burst before retirement. The raw timestamps
allow inspection of contention entry/exit and all other delivery gaps.
The measurement boundary is the SlotJob delivery callback on the engine
thread; it excludes HTTP transport and client rendering.

The configuration is four model slots; total requested context
`4 * 124096 = 496384`; batch/microbatch 512/512; threads 8/8; unified f16
K/V cache; flash attention enabled; GPU layers 99, including KQV and operation
offload; no draft model, MTP, n-gram or other speculation. Checkpoints are
explicitly disabled (`maxPerSlot=0`, `minStep=8192`, `swa_full` recorded from
the backend defaults). Model/backend versions, device descriptions, build
identity, actual context allocation, and engine timing/cache counts are in
each JSON. Retain the backend logs to verify actual placement, library build,
GPU driver and allocation details, and record host hardware and the GGUF hash
alongside them.

The summary pairs trials by number, divides each individual generator's burst
time by that generator's baseline time, and prints every trial plus arithmetic
mean and min/max. Gap percentiles use the nearest-rank method on that burst's
128 delivery intervals. The reference is <=2x baseline for **every generator**,
not aggregate throughput. Cold throughput uses uncached prompt cells divided
by admission-to-first-delivery time, including cooperative waits. It is not
backend-only decode throughput. Cold TTFT includes submission and admission.
Results apply only to the declared model, hardware and settings.
Use the optimized Release binary for reference performance measurements.
The runner defaults to Debug for ordinary harness/falsification verification;
the JSON records whether C++ assertions were enabled, and the summary rejects
mixed build configurations.

For quick harness verification, `COLD_PREFILL_CELLS=4096`,
`COLD_PREFILL_GENERATOR_CELLS=128`, `COLD_PREFILL_BURST=8` reduce the dimensions.
Such reports carry `reference_size=false`; the summary refuses them as
reference evidence. The CPU placement override is
`COLD_PREFILL_GPU_LAYERS=0`.

## Returning-turn and retirement diagnostics

`ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill` uses the same
model, allocation, inputs, sampling, warmup and sustained burst. After that burst,
it retires generator 0 by ending its delivery callback successfully, then submits
its prompt plus decoded output and a new 32-token text suffix as a 16-token short
turn. Only this returning request enables `cache_prompt`; the cold request and
original generators still disable reuse. The test verifies resident prefix reuse
and at most 33 uncached cells, with successful returning completion strictly
before the cold first token. This is a pretokenized text continuation through
SlotEngine, not a ChatClient/chat-template or HTTP latency measurement.

After the short turn completes, the other two generators retire successfully.
The cold prefill must still be active, make multiple backend steps with decreasing
confirmed remaining work, and finish its 16-token completion. A test-only observer
records target-step start timestamps, remaining uncached work, attempted cells and
compatible pending generator count. It adds no production telemetry. The lone
throughput window uses confirmed work differences between step starts, excluding
the last observed step and final tail below 2048 cells. Retirement latency starts
at the last generator's finish callback; the later main-thread observation marker
is also retained.
With a 512-token batch, both contended and lone pieces can be 512; progress and
elapsed time, rather than a larger piece size, demonstrate the transition here.

Run separate comparable trials, each under its own quiet/GPU locks:

```bash
export COLD_PREFILL_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf
export COLD_PREFILL_BINARY=./build/linux_x64_release/arbiterai_tests
export COLD_PREFILL_FILTER=ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill
for trial in 1 2 3; do
    for mode in 50 25; do
        bash scripts/runColdPrefill.sh "$mode" "$trial" "$MM_TASK_DIR/step5/diagnostics"
    done
done
python3 scripts/summarizeColdPrefillDiagnostics.py \
    --reference "$MM_TASK_DIR"/reference/*.json \
    --diagnostics "$MM_TASK_DIR"/step5/diagnostics/*.json \
    > "$MM_TASK_DIR/step5/diagnostics-summary.md"
```

Step 5 also collected three same-build no-cold baselines **after** that entire
six-trial diagnostic block, using the original selector and predetermined trial
numbers. To replay that exact order, after the loop above:

```bash
export COLD_PREFILL_FILTER=ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill
for trial in 1 2 3; do
    bash scripts/runColdPrefill.sh baseline "$trial" "$MM_TASK_DIR/step5/diagnostic-baselines"
done
python3 scripts/summarizeColdPrefillDiagnostics.py \
    --reference "$MM_TASK_DIR"/reference/*.json \
    --diagnostics "$MM_TASK_DIR"/step5/diagnostics/*.json \
    --diagnostic-baselines "$MM_TASK_DIR"/step5/diagnostic-baselines/*.json \
    > "$MM_TASK_DIR/step5/diagnostics-summary.md"
```

This blocked order is less tightly paired in time than the original interleaved
reference. It must not be presented as identical experimental preparation.
The [step 5 results](cold-prefill-diagnostics-results.md) include a fixed-50
trial-2 target miss (2.218–2.219x); retain it when reporting the configuration's
limits. Do not select a different baseline pairing or discard that trial.

For interleaved replication, collect a new baseline immediately before each
fixed-50/fixed-25 pair in the submission order. Keep the same declared settings
and Release build for all nine processes:

```bash
for trial in 1 2 3; do
    for mode in baseline 50 25; do
        if [ "$mode" = baseline ]; then
            export COLD_PREFILL_FILTER=ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill
            output="$MM_TASK_DIR/step6/baselines"
        else
            export COLD_PREFILL_FILTER=ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill
            output="$MM_TASK_DIR/step6/diagnostics"
        fi
        bash scripts/runColdPrefill.sh "$mode" "$trial" "$output"
    done
done
python3 scripts/summarizeColdPrefillDiagnostics.py \
    --reference "$MM_TASK_DIR"/reference/*.json \
    --diagnostics "$MM_TASK_DIR"/step6/diagnostics/*.json \
    --diagnostic-baselines "$MM_TASK_DIR"/step6/baselines/*.json \
    > "$MM_TASK_DIR/step6/summary.md"
```

Each invocation still releases its locks; other jobs can run between paired
processes. Retain lock waits and wall-clock order alongside the raw reports.
Pair by the predetermined trial number, retain every valid observation, and
keep earlier passes and misses when interpreting the replication.

Unset `COLD_PREFILL_FILTER` before replaying the sustained reference. Diagnostics
carry `scenario=returning-and-lone`; the reference summarizer rejects that scenario.
Their cold TTFT/completion contains a much shorter generation-contention phase
and a long lone phase, so it cannot establish a sustained-policy speedup.
The diagnostics summary also analyzes the original sustained reference's raw
entry/exit boundaries, full-prefill delivery gaps and fixed post-completion
bursts against corresponding baseline exit bursts. It retains every trial and
reports mean/min/max; no numeric tail, returning-turn or transition threshold is
imposed.

## Accounted time and host variability

For benchmark-only timing investigation, set `COLD_PREFILL_TRACE_TIMING=1`
before the same replay loop. This enables a harness observer through existing
test hooks and wraps each binary invocation in `scripts/monitorColdPrefill.py`
**inside** that invocation's requested quiet/GPU locks. Both must be enforced
to describe performance evidence as controlled; the shared-host acceptance
waiver above does not establish quiet. Unset it for the original
uninstrumented reference. No production telemetry, scheduler option or timing
threshold is added.

The JSON adds `timing_steps`: target-decode start timestamps, process CPU time,
actual yield debt before decode, attempted prefill cells, remaining uncached
work, compatible generator count, and first/last delivery timestamps and CPU
time. Accounted duration is recovered from actual debt changes only across
consecutive steps with an eligible long prefill and three generators, where
the eligibility check cannot reset debt. Generation uses debt read at its
first delivery; prefill uses debt read at the following target step. Windows
with retirement, short tails or no contention are excluded from that inference.
Baseline steps have no yield-debt timer and no fabricated accounted duration.

The production timer covers assembly/decode/synchronization and ends before
sampling/delivery, status publication and the next worker iteration.
Target-start-to-target-start elapsed time covers those intervening operations;
its difference from accounted time is an aggregate residual, not a separate
backend or sampling profiler. Assembly precedes the target-start hook, so
individual residuals can be slightly negative because those boundaries differ.
Process CPU time sums CPU usage across threads,
and is not GPU time or a single thread's elapsed time.

Adjacent `*.host.json` files retain sampled monotonic timestamps, available
GPU busy/frequency/temperature/power and CPU frequency counters, `/proc`
CPU/memory/pressure counters, child thread scheduler counters and cgroup
throttle/memory counters. Sampling is every 250ms plus recorded read overhead;
unavailable values are null. Counters can correlate with a stall without
establishing its cause. Quiet locks exclude other orchestrated locked jobs,
not every possible source of host/runtime variation. No clock, power or
governor settings are changed.

Analyze one predetermined set of traced baseline/cold reports:

```bash
python3 scripts/summarizeColdPrefillTiming.py \
    "$MM_TASK_DIR"/timing/baselines/baseline-[123].json \
    "$MM_TASK_DIR"/timing/diagnostics/50-[123].json \
    "$MM_TASK_DIR"/timing/diagnostics/25-[123].json \
    > "$MM_TASK_DIR/timing/analysis.json"
```

The analysis recalculates every per-generator burst and ratio, checks overlap,
and reports complete interior steps within the intersection of the three
bursts. Boundary steps are excluded from component attribution, not from the
burst target comparison. Keep both traced and untraced results and identify
instrumentation in every interpretation; instrumentation has overhead.
