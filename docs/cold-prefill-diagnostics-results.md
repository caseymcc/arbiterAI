# Cold prefill diagnostics — task #1110, step 5

These diagnostics supplement the [three-trial sustained reference](cold-prefill-reference-results.md).
The production scheduler and runtime options remain unchanged. Fixed 50 met all
nine declared per-generator reference comparisons (1.892–1.955x baseline);
fixed 25 missed all nine (3.918–3.971x). An adaptive option is unnecessary for
that measured outcome. The sustained cold cost remains +53.4% mean TTFT,
+53.0% completion latency and -34.8% wall-prefill throughput at 50 versus 25.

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
effective priority 0. Each process takes its own quiet and GPU locks.
