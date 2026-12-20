# Cold text prefill reference

The [step 1 results](cold-prefill-reference-results.md) support existing fixed 50
for the declared workload: every generator stayed below 2x baseline in all three
paired trials, with a longer cold start. The adaptive policy and new option are
unnecessary for this measured outcome.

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
process. In a master-mind project container:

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
`COLD_PREFILL_GPU_LAYERS=0`. Returning short turns and lone-prefill diagnostics
are separate work in this task; the sustained reference does not change its
three generators mid-burst.
