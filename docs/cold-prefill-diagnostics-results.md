# Cold prefill diagnostics — task #1110, step 5

**Measurement-control correction (step 6):** all nine diagnostic/baseline
backend logs report that quiet is unmanaged and execution continues without
it. GPU exclusion was held; required quiet exclusion was not enforced.
All observations, including misses, remain retained. They do not establish
controlled performance acceptance. See the
[timing investigation](cold-prefill-timing-investigation.md).

**Additional validation contains a target miss:** fixed-50 diagnostic trial 2
took 2.218–2.219x its corresponding fresh baseline for all three generators.
Do not claim every retained comparison meets <=2x. The miss was reported on the
task before any scheduling scope change or target relaxation.

The [original interleaved reference](cold-prefill-reference-results.md) remains
an accurate nine-comparison pass at fixed 50 (1.892–1.955x); fixed 25 missed all
nine (3.918–3.971x). The configuration-only decision was based on that evidence.
This later block exposes its limits. The subsequent
[user disposition](cold-prefill-disposition.md) waives performance acceptance
on this shared host without claiming the target is met.
The production scheduler and runtime options remain unchanged.
An adaptive boost to 50 would intentionally have the same share during the
initial contention and cannot be assumed to fix this miss.

The sustained cold cost remains +53.4% mean TTFT, +53.0% completion latency and
-34.8% wall-prefill throughput at 50 versus 25, from the original reference.

## Fresh diagnostic bursts and the miss

Measured 2026-12-20, source/binary `be91afd54d53a6d310daa35b11cad85c765551ed`,
library `0.1.17+138.be91afd`, Release, llama.cpp b12977. Model SHA256 is
`49738991d8d1441056f9048043a518bf61ff8c83bb51eed9b621358f7797da30`.
Production SlotEngine, RuntimeOptions and ModelRuntime sources match the original
reference revision byte for byte; the evidence includes their SHA256 values.
Actual allocation is still 496384 cells / four slots / 124096 per slot, with
native context 262144 and the original placement/settings below.

Order: diagnostic 50/25 for trial 1, then 50/25 for trial 2, then 50/25 for trial 3;
**all three no-cold baselines followed the entire diagnostic block**.
Pairing by trial number was fixed before baseline collection. Every process
warmed separately and requested its own quiet/GPU locks. GPU was granted;
quiet was ignored, as corrected above. This is less tightly paired
in time than the original interleaved baseline/50/25 trials. No cross-revision
pairing, rejected full-size overlap, rerun or dropped observation is used.

Every row contains G0/G1/G2 in that order. All bursts contain 128 delivery
intervals and end strictly before cold TTFT, with all three generators active.

| Yield | Trial | Burst ms (G0/G1/G2) | Baseline ms (G0/G1/G2) | Ratios (G0/G1/G2) |
|---|---|---|---|---|
| 50 | 1 | 3010.711 / 3010.632 / 3010.580 | 1935.789 / 1935.930 / 1936.028 | 1.555289 / 1.555135 / 1.555029 |
| 50 | 2 | 3380.548 / 3380.416 / 3380.306 | 1523.472 / 1523.632 / 1523.784 | **2.218977 / 2.218656 / 2.218363** |
| 50 | 3 | 3006.438 / 3006.398 / 3006.326 | 1560.402 / 1560.328 / 1560.230 | 1.926707 / 1.926773 / 1.926848 |
| 25 | 1 | 7173.428 / 7173.482 / 7173.539 | 1935.789 / 1935.930 / 1936.028 | 3.705687 / 3.705445 / 3.705287 |
| 25 | 2 | 7115.326 / 7115.371 / 7115.374 | 1523.472 / 1523.632 / 1523.784 | 4.670468 / 4.670006 / 4.669543 |
| 25 | 3 | 7258.974 / 7259.022 / 7259.106 | 1560.402 / 1560.328 / 1560.230 | 4.651989 / 4.652241 / 4.652588 |

The slower first baseline and wider cold-burst variability are retained.
The evidence does not isolate a cause; collection order or a hypothesized
hardware effect is not grounds to remove the miss. All per-stream burst gap
p50/p95/max values are in the reproducible summary and raw reports.

## Sustained entry, exit and full-prefill tails

Analysis uses the original nine raw reports, not a new workload. Entry is actual
cold-slot admission; exit is the cold job's completion callback. A boundary gap
spans the last generator delivery before the marker and its next delivery.
All three generators stay active across both boundaries. The fixed exit burst
contains 128 delivery intervals after the existing exit observation marker.

Across the three trials and individual generators:

| Diagnostic | Fixed 50 | Fixed 25 |
|---|---|---|
| Admission to next generator delivery | 102.68–135.88 ms | 89.73–102.00 ms |
| Delivery gap spanning admission | 104.51–137.86 ms | 91.82–103.23 ms |
| Full-prefill per-stream gap p50 | 12.96–13.02 ms | 12.58–12.63 ms |
| Full-prefill per-stream gap p95 | 17.31–17.98 ms | 311.38–320.06 ms |
| Full-prefill per-stream maximum gap | 896.80–986.54 ms | 904.11–995.86 ms |
| Cold completion to next generator delivery | 0.43–1.48 ms | 0.41–1.44 ms |
| Delivery gap spanning completion | 46.40–50.72 ms | 41.45–50.53 ms |
| Exit-burst duration / paired baseline exit burst | 1.141–1.212x | 1.063–1.075x |

Ranges include every stream in every retained trial. Full-prefill gap percentiles
use nearest rank on consecutive deliveries wholly between cold admission and its
first delivery. They describe a different, much longer interval than the early
reference burst: its smaller maximum must not be treated as a whole-prefill bound.
Rare gaps approach one second under both settings. There is no separately
approved numeric tail/transition threshold and no maximum-gap guarantee.

Generators resume promptly at cold completion in these trials. Their contexts
have grown during the long cold wait; post-completion bursts therefore do not
have the baseline's identical live context. The exit ratios are diagnostics,
not a second <=2x target or evidence that residual slowdown is timing debt.

## Returning short turn and lone-prefill trial

Replay and exact measurement boundaries are in
[cold-prefill-benchmark.md](cold-prefill-benchmark.md#returning-turn-and-retirement-diagnostics).
This separate scenario preserves the initial fully overlapping burst, then
retires generator 0, reuses its resident decoded prefix for a new 32-token suffix,
and completes 16 output tokens while the cold prefill is still active.
Generators 1 and 2 then retire; the cold request finishes alone.

The return is pretokenized text delivered on the engine thread. It excludes
tokenization, chat templating, HTTP transport and client rendering. Its cache
reuse is explicitly enabled; original generators and the 120000-cell cold request
continue to disable reuse. Diagnostic cold times mix sustained, returning and
lone phases; they cannot be compared with the sustained reference as a scheduler
speedup. No claim that both workloads become faster follows.

The diagnostic summary retains all raw deliveries, target-step timestamps,
remaining/attempted cells, generator counts and finish/admission markers.
Lone throughput uses differences in confirmed remaining work between target-step
starts, excluding the last observed step and the final <2048-cell tail.
The hardware/settings are the declared reference's four slots, native-context
Qwen3.5-0.8B Q8_0, Vulkan Radeon 8060S, Release, batch/microbatch 512/512,
threads 8/8, unified f16 KV, no checkpoints, speculation or adapters, and equal
effective priority 0. Each process requested its own quiet and GPU locks;
only GPU was enforced on this host.

All six cold requests reported 120000 prompt cells, zero cached cells and
successful 16-token completion. Every returning request reused its resident
prefix and had exactly 32 uncached cells. Results below are milliseconds except
throughput; gap percentiles use nearest rank over 15 delivery intervals.

| Yield | Trial | Return TTFT / completion | Cached / prompt | Return gap p50/p95/max | Last generator finish to lone step | Lone cells / elapsed ms / cells/s | Cold TTFT / completion |
|---|---|---|---|---|---|---|---|
| 50 | 1 | 137.40 / 434.21 | 4326 / 4358 | 12.82 / 122.74 / 122.74 | 0.33 | 108544 / 50753.43 / 2138.65 | 56370.87 / 56673.21 |
| 50 | 2 | 44.00 / 452.42 | 4320 / 4352 | 13.98 / 124.21 / 124.21 | 0.21 | 107520 / 50761.96 / 2118.12 | 56712.09 / 57013.40 |
| 50 | 3 | 136.31 / 434.75 | 4324 / 4356 | 12.58 / 126.35 / 126.35 | 0.27 | 108032 / 50590.43 / 2135.42 | 56264.05 / 56854.48 |
| 25 | 1 | 47.12 / 952.76 | 4279 / 4311 | 14.61 / 161.85 / 161.85 | 0.16 | 90624 / 46666.12 / 1941.97 | 56933.26 / 57253.82 |
| 25 | 2 | 52.94 / 845.60 | 4277 / 4309 | 12.87 / 169.52 / 169.52 | 0.28 | 91136 / 46435.70 / 1962.63 | 56595.62 / 57211.72 |
| 25 | 3 | 182.51 / 969.02 | 4280 / 4312 | 13.48 / 169.97 / 169.97 | 0.19 | 90624 / 46628.94 / 1943.51 | 56983.66 / 57285.90 |

Arithmetic mean [min, max], three trials per setting:

| Diagnostic | Fixed 50 | Fixed 25 |
|---|---|---|
| Return TTFT ms | 105.90 [44.00, 137.40] | 94.19 [47.12, 182.51] |
| Return completion ms | 440.46 [434.21, 452.42] | 922.46 [845.60, 969.02] |
| Lone-window cells/s | 2130.73 [2118.12, 2138.65] | 1949.37 [1941.97, 1962.63] |
| Mixed-phase cold TTFT ms | 56449.00 [56264.05, 56712.09] | 56837.51 [56595.62, 56983.66] |
| Mixed-phase cold completion ms | 56847.03 [56673.21, 57013.40] | 57250.48 [57211.72, 57285.90] |
| Mixed-phase cold wall-prefill cells/s | 2126.32 [2116.50, 2133.32] | 2111.80 [2106.35, 2120.72] |

The lone windows start at different prompt positions and cover different cell
ranges. Their rates do not establish a fixed-share advantage while alone:
existing scheduling yields to no generators in either case. The mixed-phase
cold times likewise do not replace the sustained cost comparison.
There is no promise that both workloads become faster or that delivery gaps
have a bound.

## Verification and disposition

Debug and Release builds passed. Both modified/new single selectors and their
containing suite passed after exact mutation restoration: two tests, zero skips
or failures. All nine full-size invocations here (six diagnostics, three
baselines) passed harness validity assertions, with no fixture skips. A valid
overlap is not a passing <=2x result: fixed-50 trial 2 still misses.

[Falsification evidence](cold-prefill-diagnostics-test-evidence.md) records both
mutations, single and containing commands, actual assertion values, all
collateral failures and restoration. The reference summarizer was verified to
reject returning/lone reports; the original nine-report summary reproduces
byte for byte. The diagnostic summarizer reports the target miss explicitly.

Step 5 reports the evidence without changing scheduling or thresholds.
[Step 6 interleaved replication](cold-prefill-replication-results.md) also
misses at fixed 50 (2.004x and 5.804x for every generator in trials 2/3).
The [user disposition](cold-prefill-disposition.md) resolves step 6;
final guidance/repository-wide verification remains step 7.
The original unrecorded 4–5x agent report remains unverified;
none of these results supplies an arbitrary-hardware guarantee.
