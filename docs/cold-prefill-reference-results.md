# Cold prefill reference results — task #1110, step 1

**Measurement-control correction (step 6):** all nine backend logs report
`mm: 'quiet' is not managed on this host; continuing without it`.
GPU exclusion was held, but required quiet exclusion was not enforced.
The numbers below remain retained observations; they do not establish the
required controlled acceptance or a final configuration recommendation.
The implementation/option skip decisions below describe the historical
step-1 decision, not final acceptance. See the
[timing investigation](cold-prefill-timing-investigation.md).

Later validation: [step 5](cold-prefill-diagnostics-results.md) retained a fixed-50
target miss (2.218–2.219x in diagnostic trial 2 against fresh baselines collected
after the diagnostic block). The original results below remain accurate;
their configuration-only decision is not a claim that every later comparison
passes. [Step 6 interleaved replication](cold-prefill-replication-results.md)
also misses at fixed 50 (2.004x and 5.804x for every generator in trials 2/3).
The subsequent [user disposition](cold-prefill-disposition.md) waives
performance acceptance on this shared host and retains all observations;
the <=2x target remains unproven.

Recorded on 2026-12-20. Existing `prefill_yield=50` had observed ratios
of <=2x baseline for every generator in all three paired trials. The nine
stream/trial ratios ranged from 1.892 to 1.955. Fixed 25 missed the target in
every comparison, ranging from 3.918 to 3.971.

The historical step-1 delivery decision was configuration-only: recommend
the existing load-time fixed 50 setting for this declared workload, retain the benchmark/verification,
and complete the remaining coverage and documentation steps. An adaptive
option is unnecessary for this outcome. At a configured share of 25, the
approved adaptive policy would use the same 50% during full contention as
fixed 50. Its distinction would be restoring 25 outside that condition; these
results establish no need for that additional policy. Conditional engine-policy
and new-option implementation steps are therefore unnecessary and should be
recorded with explicit skip notes when those steps are reached.

Step 2 disposition: **unnecessary; no adaptive engine policy implemented**.
Those observations satisfied all nine numeric per-generator comparisons,
which was the basis for skipping implementation at that step. No scheduling seam, adaptive
eligibility/debt logic or tests for an unimplemented policy are added. Existing
fixed scheduling remains unchanged.

Step 3 disposition: **unnecessary; no new load-time option exposed or wired**.
Step 2 did not introduce an adaptive policy, so adding a boolean, registry entry,
schema field or dashboard catalog entry would expose unsupported behavior.
The recommendation uses the existing `prefill_yield` load-time option (default 0,
range 0..90). Its fresh-load construction forwards the requested value; its
Ready-to-Loaded recreation forwards the active load options. No option parsing,
merge/output, validation, schema, catalog or propagation code changes are needed.
No new option-contract tests are added, so new-test falsification is inapplicable
to this documentation-only disposition. Verification of the existing fixed
option through lifecycle paths remains part of step 4, and final registry,
catalog and schema checks remain part of step 7. Lifecycle coverage and
transition/returning-turn diagnostics remain required in later steps.

Protection costs a longer cold start. Across all three trials, mean cold TTFT
increased from 84.09 s at fixed 25 to 129.01 s at fixed 50 (+53.4%). Mean total
completion increased from 84.74 s to 129.67 s (+53.0%). Mean uncached wall-prefill
throughput fell from 1427.33 to 930.30 cells/s (-34.8%). No claim that both
workloads become faster follows from this result.

## Declared reference and controls

- Measured source: `305271021461396f1815d96406e217b67735fea4`; library build
  `0.1.17+133.3052710`, Release (`-O3 -DNDEBUG`), llama.cpp `b12977`.
  Production scheduling/options code is unchanged from base `26a4fcf`.
- Model: ggml-org Qwen3.5-0.8B Q8_0, shared reference
  `qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf`.
  SHA256 `49738991d8d1441056f9048043a518bf61ff8c83bb51eed9b621358f7797da30`.
  GGUF native context is 262144; no RoPE extension is used.
- Host: AMD Ryzen AI MAX+ 395, 16 cores / 32 threads; MemTotal 127102752 kB;
  Radeon 8060S, Vulkan0 `AMD Radeon Graphics (RADV GFX1151)`, PCI `0000:f4:00.0`.
  Kernel `6.19.14-061914-generic`; Mesa Vulkan 25.2.8; Vulkan loader 1.3.275;
  GCC 13.3.0. Exact package/compiler/kernel/CPU manifests accompany the raw data.
- Four actual model slots; per-slot context limit 124096, total 496384, including
  the no-cold baseline's spare fourth slot. GPU layers requested 99; backend logs
  confirm 26/26 layers offloaded, a 5817.00 MiB Vulkan0 KV buffer and a 77.06 MiB
  recurrent-state buffer. KQV and operation offload are enabled; backend logs
  retain host/GPU compute placement details.
- Batch/microbatch 512/512; threads/batch threads 8/8; unified f16 K/V;
  flash attention enabled. Checkpoints disabled (`maxPerSlot=0`, `minStep=8192`,
  engine checkpoint `swaFull=false`); backend context `swa_full=true` is the
  recorded default. No draft model, MTP, n-gram or other speculation. No adapters;
  every job's effective priority is 0, exercising the existing fixed heuristic.
- Separate 4096-cell / 16-output-token backend warmup. Inputs and samplers are
  prepared before starting the three comparison generators. Each generator has
  a 4096-token initial prompt, temperature 0, seed 1234 and EOS ignored. Cold
  requests have exactly 120000 uncached text tokens and deliver 16 output tokens.
- Every generator has delivered >=32 tokens before cold submission. Actual burst
  start contexts across all runs were 4128–4223 cells: sequential prefills let the
  first stream begin generating sooner. The JSON retains exact token indices;
  corresponding streams have comparable contexts, rather than identical positions.
- All requests disable prefix reuse; the engine has no host session cache.
  All six cold requests report `cached_cells=0`, `prompt_cells=120000`, successful
  completion and exactly 16 deliveries. All generators remain active through cold
  completion, then deliver an additional fixed burst before retirement.
- Every measured burst contains 128 token intervals / 129 timestamped deliveries,
  starting after actual cold-slot admission and ending strictly before the cold
  request's first token. All nine reports are valid; none needed rejection/rerun.
- Three trials, each ordered baseline, fixed 50, fixed 25. Every process requested
  `mm run --lock quiet --lock gpu` independently. GPU was granted; quiet was
  unmanaged and ignored, as corrected above. Queue waits are excluded.

Times are harness `SlotJob::onToken` deliveries on the engine thread, not HTTP
transport measurements. TTFT starts at submission of pretokenized input; input
preparation, tokenization, sampler creation and model/backend warmup are excluded.
Prefill throughput includes cooperative generation waits and is not backend-only
GPU throughput. Percentage budgeting is collective across generators and applies
to completed accounted decode steps; it provides no instantaneous reservation or
preemption. Fixed long/short classification and the nominal collective 512-token
piece budget are unchanged.

## All retained observations

Ratios divide each generator's burst duration by its corresponding same-trial
baseline. Percentiles are nearest-rank over that burst's 128 delivery intervals.
The summaries show arithmetic means and min/max, not confidence intervals.
All timings below are in milliseconds unless otherwise labeled.

| Yield | Trial | Generator | Burst ms | Baseline ms | Ratio | Gap p50/p95/max ms |
|---|---|---|---|---|---|---|
| 50 | 1 | 0 | 2885.76 | 1525.04 | 1.892 | 12.22/113.24/126.98 |
| 50 | 1 | 1 | 2885.77 | 1525.05 | 1.892 | 12.20/113.21/127.13 |
| 50 | 1 | 2 | 2885.77 | 1525.11 | 1.892 | 12.18/113.14/127.29 |
| 50 | 2 | 0 | 2895.24 | 1507.32 | 1.921 | 12.33/110.05/123.99 |
| 50 | 2 | 1 | 2895.28 | 1507.21 | 1.921 | 12.29/110.20/124.03 |
| 50 | 2 | 2 | 2895.34 | 1507.17 | 1.921 | 12.25/110.32/124.11 |
| 50 | 3 | 0 | 2920.45 | 1493.57 | 1.955 | 12.34/111.60/128.21 |
| 50 | 3 | 1 | 2920.36 | 1493.51 | 1.955 | 12.31/111.45/127.54 |
| 50 | 3 | 2 | 2920.31 | 1493.45 | 1.955 | 12.28/111.42/126.92 |
| 25 | 1 | 0 | 5974.73 | 1525.04 | 3.918 | 12.53/154.85/176.50 |
| 25 | 1 | 1 | 5974.75 | 1525.05 | 3.918 | 12.48/154.87/176.53 |
| 25 | 1 | 2 | 5974.73 | 1525.11 | 3.918 | 12.48/154.90/176.54 |
| 25 | 2 | 0 | 5984.91 | 1507.32 | 3.971 | 12.59/153.26/186.71 |
| 25 | 2 | 1 | 5984.89 | 1507.21 | 3.971 | 12.59/153.28/186.75 |
| 25 | 2 | 2 | 5984.88 | 1507.17 | 3.971 | 12.58/153.33/186.75 |
| 25 | 3 | 0 | 5860.16 | 1493.57 | 3.924 | 12.46/145.47/198.33 |
| 25 | 3 | 1 | 5860.16 | 1493.51 | 3.924 | 12.50/145.56/198.35 |
| 25 | 3 | 2 | 5860.07 | 1493.45 | 3.924 | 12.48/145.54/198.34 |

Per-generator ratios: arithmetic mean [min, max]; every trial retained.

| Yield | Generator | Mean ratio | Min | Max | Trials |
|---|---|---|---|---|---|
| 50 | 0 | 1.923 | 1.892 | 1.955 | 3 |
| 50 | 1 | 1.923 | 1.892 | 1.955 | 3 |
| 50 | 2 | 1.923 | 1.892 | 1.955 | 3 |
| 25 | 0 | 3.937 | 3.918 | 3.971 | 3 |
| 25 | 1 | 3.937 | 3.918 | 3.971 | 3 |
| 25 | 2 | 3.937 | 3.918 | 3.971 | 3 |

Every generator in every retained trial met <=2x at fixed 50. Fixed 25 missed
in every comparison.

| Yield | Trial | Cold TTFT ms | Completion ms | Prefill cells/s |
|---|---|---|---|---|
| 50 | 1 | 128785.96 | 129450.83 | 931.91 |
| 50 | 2 | 128882.10 | 129540.19 | 931.20 |
| 50 | 3 | 129352.05 | 130022.61 | 927.79 |
| 25 | 1 | 84348.83 | 85034.56 | 1422.89 |
| 25 | 2 | 83476.25 | 84090.64 | 1437.77 |
| 25 | 3 | 84441.18 | 85109.72 | 1421.33 |

Cold cost: arithmetic mean across all retained trials.

| Yield | Mean TTFT ms | Mean completion ms | Mean prefill cells/s |
|---|---|---|---|
| 50 | 129006.71 | 129671.21 | 930.30 |
| 25 | 84088.75 | 84744.97 | 1427.33 |

Fixed 50 / fixed 25 ratios: TTFT 1.534173; completion 1.530135; prefill
throughput 0.651777.

## Replay, evidence and remaining work

The exact commands and opt-in settings are in
[cold-prefill-benchmark.md](cold-prefill-benchmark.md). The committed collector is
`tests/coldPrefillBenchmarkTests.cpp`; the summarizer is
`scripts/summarizeColdPrefill.py`. Raw JSON includes every token delivery timestamp
and generated token ID, admission/finish markers, exit-burst timings, engine
prompt/generation time and cache counts. Backend logs and machine/build manifests
are retained under `$MM_TASK_DIR/reference` and packaged as portable task evidence.
The matching fixed-25/fixed-50 figures use all three trials and identical axes;
the plotting source and Matplotlib 3.11.2 dependency versions accompany the
evidence. Both figures were inspected and received a second visual-review PASS:
matching axes, all trial markers, correct values/threshold, readable labels and
no clipping or overlap. The review transcript is retained with the figures.

[Cold prefill test evidence](cold-prefill-test-evidence.md) records the exact
behavior-specific mutation, failed single and containing-suite assertions, every
collateral failure (none), exact restoration and passing restored runs. The same
model-backed benchmark passed its overlap/engine correctness checks in all nine
full-size invocations. Both repository Debug and Release builds passed.
The full Debug binary passed 936 tests with
241 named skips and no failures (1177 tests, 161 suites, 150906 ms). Registry
round-trip, load-time separation, catalog, dashboard fixture and schema checks
passed. Fixture-dependent skips are not model-backed performance evidence.

Remaining task work includes multi-generator
speculation OFF/ON lifecycle coverage on embedded and scheduler/HTTP paths,
returning short-turn and lone-prefill diagnostics, further entry/exit/tail
analysis, final server guidance and final verification. No adaptive-policy result,
short-return latency result or lone-prefill measurement is claimed in this step.
The numeric target applies only to this declared text workload/configuration;
the original agents' unrecorded 4–5x report remains unverified. Other contexts,
checkpoint settings, speculation, hardware, adapters, priorities and multiple
engines require their own verification.
