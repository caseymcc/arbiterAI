# Accounted time and runtime variability — task #1110, step 6

The user approved benchmark-only investigation of elapsed versus accounted
decode time and host/runtime variability after the
[interleaved replication](cold-prefill-replication-results.md) missed the
unchanged <=2x per-generator target. All earlier passes and misses remain
retained. No production scheduler, threshold or option changes are part of
this investigation.

The [benchmark instructions](cold-prefill-benchmark.md#accounted-time-and-host-variability)
describe the opt-in trace and read-only monitor. Actual engine debt changes
recover accounted durations without a new production timing seam. Elapsed
target-start intervals include sampling/delivery and other work outside that
timer. Only stable full-contention steps support the debt inference; complete
interior steps are attributed separately from the full delivery burst.
Process CPU time is a multi-thread sum. Sampled host counters show correlations
and cannot establish a driver, clock, power or host-contention cause alone.

The predetermined collection is three interleaved baseline / fixed 50 /
fixed 25 groups with the existing 120000-cell cold prompt, three 4096-cell
generators, four actual slots and the original model/backend/settings.
Baseline uses the sustained selector; cold jobs use returning/lone diagnostics.
Each job independently warms and takes quiet/GPU locks, releasing them between
jobs. Traced observations supplement rather than replace prior uninstrumented
results. No favorable reruns, baseline re-pairing, threshold relaxation or
claim that adaptive 50 fixes a miss is permitted.

[Falsification evidence](cold-prefill-timing-test-evidence.md) covers both
modified selectors individually and in their containing suite. This document
will retain the measured observations and disposition; the timing trace itself
does not establish acceptance.
