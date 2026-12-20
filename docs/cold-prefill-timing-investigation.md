# Accounted time and runtime variability — task #1110, step 6

**Current disposition:** the user waived performance testing for acceptance
on this shared host. [Step 6 is resolved](cold-prefill-disposition.md) without
the planned replay; the <=2x target remains unproven. The investigation below
records the blocker at the time it was performed.

**Missing quiet enforcement, not a resolved target.** The host
prints `mm: 'quiet' is not managed on this host; continuing without it`.
The audit finds this exact warning in **all 27 earlier performance jobs**.
GPU exclusion was granted, but the required quiet exclusion was not enforced.
Earlier reports saying both locks were held were incorrect and are corrected
at their entry points. Keep every pass and miss; none establishes the required
controlled performance acceptance. Missing quiet does not prove the cause of
any outlier or excuse a miss.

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

The planned collection was three interleaved baseline / fixed 50 /
fixed 25 groups with the existing 120000-cell cold prompt, three 4096-cell
generators, four actual slots and the original model/backend/settings.
Baseline uses the sustained selector; cold jobs use returning/lone diagnostics.
Each job would independently warm and take quiet/GPU locks, releasing them
between jobs. **None of these nine new full-size jobs was started.** Collection
stopped when the explicit warning was noticed during a three-second monitored
idle diagnostic. No favorable reruns, baseline re-pairing, threshold relaxation
or claim that adaptive 50 fixes a miss is permitted.

[Falsification evidence](cold-prefill-timing-test-evidence.md) covers both
modified selectors individually and in their containing suite.

## Control audit and host prerequisite

The raw backend logs preserve the `mm` warning. The audit checks the exact
predetermined filenames, retaining log hashes and all their `mm:` lines:

| Collection | Jobs audited | Quiet-unmanaged warnings |
|---|---:|---:|
| Step 1 original baseline / 50 / 25 | 9 | 9 |
| Step 5 diagnostic cold jobs | 6 | 6 |
| Step 5 corresponding baselines | 3 | 3 |
| Step 6 interleaved cold jobs | 6 | 6 |
| Step 6 interleaved baselines | 3 | 3 |

The current `mm lock status` exposes only `gpu` and `picard` (capacity one
each), no shared resources, and `worker={}`. Worker version/release fields
are unavailable; no version is inferred from the CLI. This is recorded in
`timing/lock-status.json`. Existing master-mind issue **#1117, “Quiet
measurement lock is unmanaged on localworker-native”**, received this audit
and lock snapshot as portable evidence; no duplicate issue or arbiter-ai
dependency was added. No orchestrator code or lock workaround was introduced.

The idle diagnostic's child was only `sleep 3`, under requested quiet/GPU
locks. Its 13 read-only samples show raw `gpu_busy_percent` 80–86 (median 83),
frequency input 2522000000–2613000000, temperature input 72000–83000 and
power-average input 95085000–98081000. These counters do not identify another
process or establish that external GPU work caused previous stalls. They
also do not establish a quiet baseline. No host clocks, power, governor or
driver settings were changed.

## Actual-accounting trace sanity check

The new opt-in observer uses the existing backend callback and one friend
accessor for `m_yieldedMs`; production sources are unchanged. It does not add a
production telemetry API, timer seam, sampling option or scheduling policy.
Accounted time ends before sampling/delivery. The new raw trace reads real
debt before target decode and again at first delivery or the following
stable target step. Independent analysis confirms each retained debt-after
value equals the next debt-before value and reconstructs the recorded
duration from that difference.

The restored reduced **functional** singles used fixed 50, 16384 cold cells,
three 128-cell initial generator prompts, and 8 delivery intervals per burst.
They are explicitly `reference_size=false`, have no corresponding no-cold
baseline, and lacked quiet enforcement. These figures demonstrate the
observer/accounting boundary only, **not reference performance**:

| Selector | Stable prefill steps / accounted / target-start intervals | Stable generation steps / accounted / target-start intervals |
|---|---|---|
| Sustained | 28 / 3118.754ms / 3115.992ms | 333 / 3128.331ms / 3595.567ms |
| Returning/lone | 3 / 273.254ms / 273.033ms | 23 / 217.609ms / 246.173ms |

The prefill intervals can be slightly shorter than accounted duration:
assembly begins before the target-start hook, so the two boundaries differ.
Generation intervals also contain sampling/delivery, status/worker work and
instrumentation. Their aggregate residual is not a separate profiler and does
not isolate the earlier outliers. Process CPU time sums threads; it is not GPU
time. The available smoke data cannot establish that a 50% accounted share
achieves the <=2x delivery-burst target, or a causal explanation for any miss.

## Verification and evidence

Committed harness source: `62d5133` (production unchanged). The reused restored
Release binary was built before that commit from byte-identical test/production
source, with library metadata `0.1.17+140.c4aecf3.dirty`, llama.cpp `b12977`;
its exact SHA256 and the GGUF hash are retained before/after in the archive.
The dirty metadata describes the now-committed harness patch; it is not an
undisclosed production change.

Commands and observed restored results:

- `mm run --lock gpu -- ./build.sh release`: passed.
- `bash "$MM_TASK_DIR/timing/run-smoke.sh" restored-sustained ColdPrefillBenchmarkTest.ThreeGeneratorsAndOneColdTextPrefill`:
  passed, 9296ms, zero skips.
- `bash "$MM_TASK_DIR/timing/run-smoke.sh" restored-returning ColdPrefillBenchmarkTest.ReturningShortTurnThenLoneColdPrefill`:
  passed, 5957ms, zero skips.
- `bash "$MM_TASK_DIR/timing/run-smoke.sh" restored-suite 'ColdPrefillBenchmarkTest.*'`:
  two passed, zero skips, 15762ms.
- `python3 "$MM_TASK_DIR/timing/inspectSmoke.py"`: independently checked every
  retained smoke debt difference and emitted the table above.
- Shell syntax, Python AST/CLI checks and `git diff --check`: passed.

`timing/auditQuiet.py` scans immutable archived logs and hashes, rather than
testing a live production branch. The AST/help/shell checks exercise parser
or framework behavior. These source/log verification utilities have no
application behavior branch to falsify; neither substitutes for the two
observed model-backed test failures.

Both modified selectors failed the intended observer-read assertions alone
and in their containing suite, with every collateral failure documented in
the linked falsification report. The exact header was restored and compared;
production source and index were inspected before committing. No mutation is
retained. The paired timing-analysis script has syntax/CLI verification but
has **not** analyzed a fresh traced baseline/cold set: that collection was
blocked at the time and is now waived for acceptance. Full-data verification
has not been performed.

Portable task evidence includes current build/smoke/mutation stdout/backend
logs, reduced raw JSON and host samples, exact replay/mutation/restore helpers,
independent smoke inspection, the 27-log quiet audit with copied original
backend logs, source/build/model manifests and hashes. Earlier raw timestamp
archives **4251**, **4264** and **4269** remain unchanged. This report supersedes
their quiet-enforcement claims, not their retained numeric observations.
The checkpoint archive is task attachment **4278**. Extracting it into a new
directory and rerunning both smoke inspection and the 27-log audit reproduced
their outputs byte for byte.

## Historical replay prerequisite and current disposition

For a future controlled replay, enable actual quiet exclusion on this host,
or provide a host that enforces
the required quiet/GPU job locks. Verify this before any new performance job;
`mm` exit status zero is insufficient when it says a requested lock is ignored.
Then replay `timing/replay.sh` for all three predetermined baseline/50/25 groups,
retaining every valid result and independently checking delivery overlap and
debt/elapsed traces. Do not replace the earlier observations or infer a fix
from restoring this prerequisite.

The user's subsequent [acceptance disposition](cold-prefill-disposition.md)
removes that replay as a delivery prerequisite and closes step 6.
The <=2x target remains unproven; no adaptive policy, option, piece-size or
threshold change is justified by this investigation. Final server guidance,
repository-required Debug build/full test binary and final
model-backed/catalog/schema verification remain step 7.
