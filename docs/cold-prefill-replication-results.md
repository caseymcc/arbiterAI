# Cold prefill interleaved replication — task #1110, step 6

**Measurement-control correction:** all nine replication backend logs report
`mm: 'quiet' is not managed on this host; continuing without it`.
GPU exclusion was held; required quiet exclusion was not enforced.
Every numeric pass and miss remains retained, but these runs do not establish
controlled acceptance or isolate variability. The same warning occurs in all
18 earlier performance jobs. Controlled collection requires quiet support;
see the [timing investigation](cold-prefill-timing-investigation.md).
The user later waived performance testing for acceptance on this shared host;
the [step 6 disposition](cold-prefill-disposition.md) retains every miss and
leaves the <=2x target unproven.

**Fixed 50 misses the unchanged <=2x target in two of three new trials.**
Trial 2 takes 2.004145–2.004172x baseline; trial 3 takes
5.804347–5.804408x. Every generator misses in each of those trials.
Trial 1 passes at 1.906445–1.906896x. Interleaved baseline collection did
not eliminate the misses. The target is per generator; rounding or averaging
does not turn a miss into a pass.

The original [step 1](cold-prefill-reference-results.md) nine-comparison pass
and [step 5](cold-prefill-diagnostics-results.md) trial-2 miss at 2.219x
remain retained. These results do not establish a cause for the variability.
The original configuration-only decision cannot be treated as final acceptance
of every retained comparison. An adaptive boost to 50 would use the same
percentage during full contention and is not evidence of a fix.

## Predetermined controls and collection

Measured 2026-12-20. Three groups were submitted in baseline / fixed 50 /
fixed 25 order, pairing each generator with its corresponding baseline by
trial number before examining the cold results. No valid observation was
dropped or rerun. Each job requested its own quiet/GPU locks,
but only GPU was acquired and released on this host,
loaded the model, warmed independently and prepared the same inputs/samplers.
Other tasks ran between some jobs; submission order, lock waits and backend
logs are retained. Interleaved submission does not mean uninterrupted
exclusive ownership across a group.

The existing Release executable was reused from step 5, built from
`be91afd54d53a6d310daa35b11cad85c765551ed`, library
`0.1.17+138.be91afd`, llama.cpp `b12977`. Production and test C++ sources match
that compiled revision byte for byte; the later report-script change is
captured separately. The measured binary SHA256 is
`daecde90c212f237ed4ea134d8163becb7050c512a97f6e38bf3263919c6c34e`.
The model SHA256 is
`49738991d8d1441056f9048043a518bf61ff8c83bb51eed9b621358f7797da30`.
Build identity, hardware/package manifests and source diffs accompany the raw
reports.

Controls remain Qwen3.5-0.8B Q8_0, native context 262144; Radeon 8060S Vulkan;
four actual slots, 124096 cells per slot / 496384 total; three 4096-cell
generators and one 120000-cell cold text prompt; batch/microbatch 512/512;
threads 8/8; unified f16 K/V and flash attention; GPU layers 99 with actual
placement in backend logs; checkpoints disabled (`maxPerSlot=0`,
`minStep=8192`, backend `swa_full=true`); no speculation, adapters or host
session cache; temperature 0, seed 1234, EOS ignored, equal effective
priority 0. The warmup is a separate 4096-cell / 16-output-token request.

The baseline uses the original sustained selector without a cold request.
Cold runs use `ReturningShortTurnThenLoneColdPrefill`, with the same initial
burst as step 5. Each measured burst is 128 delivery intervals / 129
timestamps, starts after actual cold admission and ends before cold first
delivery. All three generators remain active through every burst. Retirement,
the returning turn and lone-prefill work occur afterward. The original jobs
disable prefix reuse; only the short returning request enables resident reuse.
The timestamp boundary is delivery on the engine thread, excluding HTTP
transport, tokenization and client rendering.

## All retained replication observations

| Yield | Trial | G | Burst ms | Baseline ms | Ratio | Gap p50/p95/max ms |
|---|---|---|---|---|---|---|
| 50 | 1 | 0 | 3009.558 | 1578.249 | 1.906896 | 12.30/108.52/124.77 |
| 50 | 1 | 1 | 3009.574 | 1578.407 | 1.906716 | 12.25/108.42/124.96 |
| 50 | 1 | 2 | 3009.561 | 1578.625 | 1.906445 | 12.33/108.32/125.06 |
| 50 | 2 | 0 | 3110.319 | 1551.940 | 2.004149 | 12.66/102.83/122.28 |
| 50 | 2 | 1 | 3110.287 | 1551.906 | 2.004172 | 12.63/102.83/122.19 |
| 50 | 2 | 2 | 3110.235 | 1551.901 | 2.004145 | 12.58/102.92/122.23 |
| 50 | 3 | 0 | 10156.153 | 1749.731 | 5.804408 | 12.28/352.12/1178.13 |
| 50 | 3 | 1 | 10155.995 | 1749.722 | 5.804347 | 12.31/352.04/1177.98 |
| 50 | 3 | 2 | 10155.831 | 1749.684 | 5.804381 | 12.36/351.96/1177.79 |
| 25 | 1 | 0 | 6798.032 | 1578.249 | 4.307324 | 14.25/156.44/366.64 |
| 25 | 1 | 1 | 6798.054 | 1578.407 | 4.306908 | 14.25/156.39/366.64 |
| 25 | 1 | 2 | 6798.087 | 1578.625 | 4.306335 | 14.29/156.50/366.63 |
| 25 | 2 | 0 | 20300.813 | 1551.940 | 13.080924 | 21.43/483.88/1626.22 |
| 25 | 2 | 1 | 20300.839 | 1551.906 | 13.081231 | 21.48/483.74/1626.29 |
| 25 | 2 | 2 | 20300.976 | 1551.901 | 13.081360 | 21.29/483.79/1626.48 |
| 25 | 3 | 0 | 19253.658 | 1749.731 | 11.003782 | 15.01/738.21/2614.11 |
| 25 | 3 | 1 | 19253.664 | 1749.722 | 11.003840 | 15.00/738.20/2614.11 |
| 25 | 3 | 2 | 19253.662 | 1749.684 | 11.004080 | 14.99/738.16/2614.10 |

Fixed 50 passes 3/9 individual comparisons; fixed 25 passes 0/9. All six cold
requests finish successfully with 120000 prompt cells, zero cached cells and
16 output tokens. All nine invocations pass the harness validity checks with
zero skips. No overlap rejection, favorable rerun or discarded observation
is used. Nearest-rank percentiles use each burst's 128 delivery intervals.

The fixed-25 trial-2/3 outliers and fixed-50 trial-3 outlier are retained.
Different warmup/phase durations do not establish a cause. Required quiet
exclusion was not provided on this host, as corrected above. Even enforced
quiet would not establish identical clock, power, driver or runtime conditions
between jobs. No such cause was isolated in this step.

## Entry, returning turn, retirement and cold cost

The following entry values are for the NEW replication, G0/G1/G2 in order.
Entry is actual cold admission. The next-delivery latency and delivery gap
straddling admission are separate from the burst, which starts at the first
delivery after admission.

| Yield | Trial | Admission to next delivery ms (G0/G1/G2) | Gap spanning admission ms (G0/G1/G2) |
|---|---|---|---|
| 50 | 1 | 89.51 / 89.96 / 90.40 | 91.57 / 91.61 / 91.64 |
| 50 | 2 | 100.59 / 101.02 / 101.48 | 102.99 / 102.88 / 102.79 |
| 50 | 3 | 102.30 / 102.85 / 103.41 | 104.76 / 104.83 / 104.90 |
| 25 | 1 | 99.59 / 100.05 / 100.49 | 101.64 / 101.69 / 101.72 |
| 25 | 2 | 331.29 / 331.78 / 332.19 | 333.43 / 333.40 / 333.33 |
| 25 | 3 | 786.59 / 787.00 / 787.40 | 788.54 / 788.56 / 788.56 |

All returning requests reuse their resident prefix and have exactly 32
uncached cells, completing 16 output tokens while the cold request is still
prefilling. All lone windows show decreasing confirmed uncached work and
successful eventual cold completion. Their throughput windows use differences
between target-step starts, excluding the last observed step and final
<2048-cell tail. Each row below uses milliseconds except cells/s.

| Yield | Trial | Return TTFT / completion | Return cached / prompt | Return gap p50/p95/max | Retirement to first lone step | Lone measured cells / ms / cells/s | Cold TTFT / completion |
|---|---|---|---|---|---|---|---|
| 50 | 1 | 46.24 / 465.36 | 4327 / 4359 | 12.87/128.02/128.02 | 0.20 | 108032 / 50852.56 / 2124.42 | 56397.93 / 56709.15 |
| 50 | 2 | 140.35 / 432.01 | 4338 / 4370 | 12.21/120.36/120.36 | 0.27 | 107520 / 50669.13 / 2122.00 | 56399.29 / 56701.81 |
| 50 | 3 | 46.43 / 398.63 | 4303 / 4335 | 12.66/180.84/180.84 | 0.18 | 107520 / 83372.25 / 1289.64 | 99105.40 / 100191.92 |
| 25 | 1 | 48.48 / 822.00 | 4277 / 4309 | 13.74/167.21/167.21 | 0.33 | 92160 / 47091.11 / 1957.06 | 57017.80 / 57338.20 |
| 25 | 2 | 229.13 / 2702.66 | 4270 / 4302 | 115.86/655.64/655.64 | 0.21 | 77312 / 60004.01 / 1288.45 | 86178.15 / 86490.12 |
| 25 | 3 | 675.19 / 3237.29 | 4272 / 4304 | 14.94/852.83/852.83 | 0.21 | 83456 / 76074.01 / 1097.04 | 103377.68 / 104240.03 |

These are mixed-phase cold times: the generators retire shortly after the
initial burst. They do not replace the original sustained cold-cost comparison
(+53.4% mean TTFT, +53.0% completion, -34.8% wall-prefill throughput at 50
versus 25). Lone windows cover different prompt positions and are not a
fixed-share speedup experiment. No numeric returning/transition/tail threshold
was approved. In these trials the generators are already retired at cold
completion, so there is no generator-delivery gap across that boundary;
step 5 retains the original sustained completion-boundary diagnostics.

## Replay and verification

The interleaved loop and summary command are in
[cold-prefill-benchmark.md](cold-prefill-benchmark.md). The portable evidence
is task attachment **4269**, including `step6/replay.sh` (exact measured
invocation, pinning the reused binary
source identity), all nine JSON reports and stdout/backend logs, wall-clock
submission order, machine/build/hash manifests, both matched plots and their
visual-review PASS, plus the earlier raw inputs used for comparison figures
and the sustained part of the summary. Set `MM_TASK_DIR` to the extraction root
when replaying evidence analysis. `step6/verify.py` independently recalculates
all 18 ratios and gap percentiles from timestamps and verifies full overlap,
all generators remaining active, return ordering, cache counts and completion.

Summary reproduction:

```bash
python3 scripts/summarizeColdPrefillDiagnostics.py \
    --reference "$MM_TASK_DIR"/reference/*.json \
    --diagnostics "$MM_TASK_DIR"/step6/diagnostics/*.json \
    --diagnostic-baselines "$MM_TASK_DIR"/step6/baselines/*.json
python3 "$MM_TASK_DIR/step6/verify.py"
```

All nine unchanged model-backed invocations passed their functional assertions;
that does not erase the numeric misses. No new/changed tests or production
source in this step, so there is no new test requiring falsification or a
framework/schema exemption. Prior harness/lifecycle falsification remains in
the committed evidence documents. No build was needed for documentation and
measurement-only changes; the exact previously built Release executable was
used throughout. Final repository-required build/full binary/catalog/schema
verification remains step 7 and is not claimed here.

## Disposition

The reproduced misses were reported on the task before scheduling expansion
or threshold relaxation. No scheduler, option, piece size or threshold changed.
The <=2x per-generator target remains in force. A valid harness run proves
overlap and functional correctness; it does not prove this numeric target.

The user approved benchmark-only accounted/elapsed-time and host/runtime
investigation. That work found the missing quiet prerequisite above; see the
[follow-up report](cold-prefill-timing-investigation.md). The subsequent
[user disposition](cold-prefill-disposition.md) closes step 6 by waiving
performance acceptance on this host, without a target-success claim.
Final server guidance and repository-wide verification remain step 7.
