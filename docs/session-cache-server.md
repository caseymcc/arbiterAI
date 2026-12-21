# Server session-cache configuration and diagnostics (task #1102, step 6)

The server's startup configuration accepts `session_cache_ram_mb`: a nonnegative
JSON integer measured in MiB (1,048,576 bytes), default **0/off**. For example:

```json
{
  "session_cache_ram_mb": 256
}
```

This setting supplies one shared allowance to `ModelRuntime::setSessionCacheRamCap`
for all local engines; it does not reserve RAM eagerly. It is independent of
`ram_budget_mb` (Ready-model weights, where zero means automatic). Absence and
explicit zero both disable shared session snapshots and portable prefix capture.
Negative values, booleans, floating-point numbers (even `0.0`), strings, null,
containers, and values whose byte conversion exceeds `size_t` fail before library initialization, filesystem
setup or listening, in normal and `--self-test` modes. The largest representable
whole-MiB allowance is accepted without allocating its payload. No per-model
setting or configuration hot reload is added. Restart to change the server cap;
embedding callers can use the live byte setter directly.

`GET /api/stats` adds `session_cache`, serialized from one thread-safe runtime
snapshot. It includes `cap_bytes`, `retained_bytes`, `reserved_bytes`,
`peak_owned_bytes`, `entries`, `hits`, `misses`, `evictions`, `save_failures` and
`restore_failures`, plus `portable_saves` and portable-operation diagnostics (see
[metric definitions](portable-prefix-diagnostics.md)). Values are JSON integers
without MB rounding or floating-point conversion. Retained pinned entries stay
charged even when no longer searchable; entry count is searchable entries only.
Peak is the high-water mark of retained plus reserved bytes.
These host allocations are independent of device KV/recurrent-state telemetry.
Reading the endpoint does not reset the cache or counters.

Counters and peak last until `ModelRuntime::reset()` (which restores cap zero) or
process exit. Unload, Ready transitions and shutdown invalidate engine-generation
entries without resetting the cap/counters. A hit means confirmed restoration,
a miss means a lookup with no eligible candidate, and evictions count capacity/LRU
removals rather than invalidation/failure. Save and restore failures are separate.
Actual reused prompt cells continue through the existing `timings.cache_n` and
cached-prompt telemetry path unchanged. Cache accounting and temporary allocation
bounds are in [session-cache-core.md](session-cache-core.md) and
[session-cache-plumbing.md](session-cache-plumbing.md); runtime API/lifecycle are
in [session-cache-runtime.md](session-cache-runtime.md).

## Live slot reuse events

`SlotEngine::slotStatus()` publishes bounded, copied reuse metadata for each
current slot. `SlotReuseStatus::resident` counts starts using a validated resident
prompt prefix, including starts that restore a resident checkpoint.
`checkpoint` is that subset: target restoration, draft restoration/removal and
the final target-position/draft-synchronization checks must all succeed before
the start counts. Preparing or inspecting a candidate alone does not count.
Neither counter includes host-session restores. A later generation failure does
not undo an already successful reuse event.

`hostSession` counts at the existing confirmed host-cache hit boundary
(`incoming.restored()`), after the full restore and validation succeed. A host
snapshot may use and transfer embedded rollback anchors; this is still one host
restore, not a resident checkpoint restore. Failed candidates and failed retries
do not count. A confirmed host restore still counts if the request subsequently
cancels, matching the shared host hit counter; resident measures require an
admitted start. These overlapping resident/checkpoint measures must not be
added into a combined reuse total.

Each measure records a monotonic last-success timestamp. A published zero count
with no timestamp means **Never used**; absent reuse telemetry means
**Unavailable**, not zero. Readers calculate elapsed age from the timestamp, so
an idle slot's age advances without mutating the engine or refreshing saved
objects. The timestamp is internal monotonic time, not a wall-clock date.
The counters and timestamps belong to the slot in its current engine
incarnation. Discarding/invalidation clears retained prompt/checkpoint state but
preserves this history; recreation starts new counters. This differs from the
shared host history, which survives engine unload and shutdown until runtime
reset or process exit. A zero host cap disables shared session snapshots and
portable capture; validated resident prompt and checkpoint reuse still count.

## Additive API slot diagnostics

Both `/api/stats`'s `models` and `/api/models/loaded` use the same copied runtime
execution snapshot and serializer. Each live slot adds nullable `checkpoints`
and `reuse` objects, leaving `id`, `state`, `job_id` and `tokens_used` intact:

```json
{
  "checkpoints": {
    "applicable": true, "enabled": true, "max_per_slot": 8,
    "count": 2, "payload_bytes": 1048576
  },
  "reuse": {
    "resident": {"events": 4, "last_success_age_ms": 1250},
    "host_session": {"events": 1, "last_success_age_ms": 9000},
    "checkpoint": {"events": 2, "last_success_age_ms": 1250}
  }
}
```

`payload_bytes` is the sum of serialized target, draft-context and drafter
vector sizes of resident checkpoints. It excludes live KV/recurrent allocations
and host snapshots, and does not measure allocator overhead or total process RAM.
Byte values are exact integers; MiB means 1,048,576 bytes. `max_per_slot` is a
per-slot count limit, never a shared byte allowance. `applicable=false` identifies
memory without limited rollback; applicable but disabled identifies a disabled
count limit. Enabled-but-empty is distinct from either.

`events` are exact integers. `last_success_age_ms` is elapsed whole milliseconds
from the copied monotonic timestamp at serialization, clamped to zero if a
snapshot's timestamp is ahead of the observation clock. No raw monotonic
timestamp or wall-clock date is exposed. Idle ages advance on reads; reads do
not publish new engine state. Null age with zero events means **Never used**.
Null age with positive events means **Unavailable age**. Null objects (or missing
objects from older APIs) mean unavailable telemetry, never zero counts. Models
without live slot metadata, including unsupported providers and Ready/unloaded
engines, contribute no live summaries. Recompute current-slot totals on each
successful response; if any live checkpoint summary is unavailable, label totals
incomplete rather than presenting a complete zero.

Shared host accounting remains independent: `retained_bytes` includes
pinned entries retired from lookup, `reserved_bytes` covers in-progress
allocations, `peak_owned_bytes` is the retained-plus-reserved high-water mark,
and `entries` counts searchable entries only. Do not sum host bytes, resident
checkpoint payloads and device allocations into a purported cache-RAM total or
count host embedded rollback anchors again.

Host snapshots and resident checkpoints have **No TTL**. Host snapshots are
capacity/LRU managed and invalidated with the engine generation. Resident
checkpoints are pruned/replaced with prompt-state and checkpoint-limit changes
and cleared on invalidation. Configured affinity protection is a soft replacement
preference, not a retention guarantee or expiry timer. Neither endpoint exposes
individual saved objects, prompt/token records, affinity keys or response bodies.
Reads preserve runtime locking/ownership and copy bounded published scalars only.

### Overview diagnostics

The read-only **Checkpoints & Caches** card has a fixed 210-layout-unit height,
comparable to Parallel Slots, independent of the number of live slots. Its default
view labels **Shared RAM snapshots — sessions + portable prefixes** and shows
availability/enabled state, retained size versus the shared cap, searchable entry
count and confirmed host restores (**hits**). Sizes use labelled binary units
such as MiB. The **Slot rollback checkpoints** table shows Model, Slot, State,
Count / limit and Payload, with at most eight current Loaded-engine summaries.
Rows scroll inside the card; adding slots never moves the following cards.
The displayed subset is explicit, including unavailable other slot telemetry.

The card sits beside Parallel Slots only when the actual Overview viewport fits
both usable content widths and their margins; otherwise it stacks immediately
below it, before LoRA Adapters. The fit measures the active font, table columns
and headers, summary/subset labels, controls, padding and scrollbar gutters.
Stable summary samples keep live counter changes from moving the breakpoint.
Resizing preserves logical page/table scroll offsets, clamped only to the final
valid range, with a stable Overview scrollbar gutter. Telemetry-only updates
preserve row controls.

An explicit **Details** button opens a diagnostic view that is closed by default.
Its body scrolls internally and **Close Details** remains reachable at narrow
sizes. It shows exact integer bytes and full event counts, including values above
2^53, for retained/reserved/cap/peak host accounting, entries, hits, misses,
evictions, save/restore failures and `portable_saves`. The latter is cumulative
successful portable publications, **not** currently retained portable entries.
Counters and peak are runtime history; retained/reserved bytes and searchable
entries describe current accounting. Retained includes pinned entries retired
from lookup; reserved covers in-progress allocations; peak owned is the retained
plus reserved high-water mark. These are overlapping measures, not additive totals.

The shared allowance is runtime-wide across local engines. Completed sessions and
portable prefixes can restore into another available compatible slot in the
matching loaded-engine generation/configuration, while the source is busy or
after it is overwritten. Source slot IDs identify provenance, not ownership.
Resident rollback checkpoints remain separate **per-slot** vectors governed by
`ctx_checkpoints` / `max_per_slot`; they are not a shared pool. A zero
`session_cache_ram_mb` disables shared session snapshots and portable capture;
resident prompt reuse and per-slot rollback checkpointing can still work.

Details shows each displayed slot's applicability/enabled state, exact count,
limit **per slot**, serialized target + draft + drafter payload bytes, and separate
resident-prefix, host-restore and checkpoint-restore event counts and last-success
ages. Resident-prefix events include resident checkpoint restores; do not sum
these overlapping measures. Ages are the latest API observation, without an extra
timer. Zero confirmed events show **Never used**; positive events with unknown
ages show **Unavailable**. The existing two-second `/api/stats` poll supplies both
views. Opening/reopening Details uses the latest owned response, including polls
while closed, and an open view follows subsequent responses without extra requests.

Count and payload totals cover **displayed slots only**, with displayed/known
live-slot counts beside them. Unknown fields make the relevant total
**Incomplete**, preserving any known subtotal; overflow is explicit. Missing
model/slot telemetry clears the previous refresh's summaries. Ready/unloaded
models are excluded even if an older response supplies stale slots; recreated
engines start from fresh event history, while legitimate runtime-lifetime host
counters persist. Missing, null, negative, non-integer or malformed scalar values
show **Unavailable**, never invented zero. Not applicable, disabled, enabled-empty,
never-used and unavailable states remain distinct.

Details labels snapshots and resident checkpoints **No TTL** and explains
capacity/LRU management, generation invalidation, checkpoint pruning and affinity's
soft replacement preference. Serialized checkpoint payload is separate from
resident prompt state, shared host retention and device KV/recurrent allocations.
Host snapshots already include their embedded rollback anchors; restoring them
can transfer anchors into a destination, without counting them again as host
allocations. There is no combined cache-RAM total, live portable/completed-entry
breakdown, per-object inventory or cache control. See the existing
[portable metric definitions](portable-prefix-diagnostics.md),
[selection contract](portable-prefix-selection.md) and
[portable-prefix review](portable-prefix-review.md).

The original integrated core, API and real-model checks are indexed in
[Checkpoints & Caches validation](checkpoints-caches-test-evidence.md).
The compact presentation's matched capture recipe and test-first layout contract
are in [compact cache card evidence](overview-cache-compact-contract.md).

The seven model-free `ServerSessionCacheTest.*` cases are compiled into the
ordinary `arbiterai_tests` binary and included in the explicit host-session CI
selector. The two subprocess startup cases run on POSIX; they are not registered
on Windows. They use isolated local mock configuration and `--self-test` for
successful startup; no server is left listening. Invalid configurations must exit
before initialization in both normal and self-test modes. The diagnostics case
calls the production GET handler and checks repeated snapshots while changing the
live cap; a separate serializer case uses distinct nonzero values for every field
and the maximum `size_t` value to catch miswiring and truncation.

## Falsification and final verification

Every added test has an observed assertion-level failure. Each break below was
compiled using `mm run --lock gpu -- ./build.sh`, then run in isolation and in its
owning `ServerSessionCacheTest.*` suite under the same break. The replay script
restored the saved source bytes in `finally` and verified equality plus SHA-256.
The final build/tests use restored production sources. No mutation is committed.
No schema, constant or reference-only test needs a non-falsifiable exception.
Raw XML/logs, exact commands, source copies/hashes and JSON recipes are retained
in the step-6 evidence archive; `falsify.py CASE` replays each recorded edit.

```text
test:        ServerSessionCacheTest.AbsentAndZeroCapsDisableWithoutUsingReadyBudget
break:       src/server/sessionCacheConfig.cpp:15
             'uint64_t megabytes=0;' -> 'uint64_t megabytes=1;'
build:       mm run --lock gpu -- ./build.sh
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.AbsentAndZeroCapsDisableWithoutUsingReadyBudget --gtest_output=xml:/mm/task/step6/default-off-isolated.xml
failed with: bytes expected 0, actual 1048576 for both absent cap and Ready-only config.
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.* --gtest_output=xml:/mm/task/step6/default-off-suite.xml
also failed: ServerSessionCacheTest.SelfTestAppliesTheConfiguredCapAndDefaultsOff
```

```text
test:        ServerSessionCacheTest.ConvertsPositiveCapsToBytesWithoutOverflow
break:       src/server/sessionCacheConfig.cpp:36
             'bytes=static_cast<size_t>(megabytes)*bytesPerMb;' -> 'bytes=static_cast<size_t>(megabytes);'
build:       mm run --lock gpu -- ./build.sh
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.ConvertsPositiveCapsToBytesWithoutOverflow --gtest_output=xml:/mm/task/step6/byte-units-isolated.xml
failed with: bytes expected 1048576 for cap 1, actual 1 (also fails 7 and largest cap).
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.* --gtest_output=xml:/mm/task/step6/byte-units-suite.xml
also failed: ServerSessionCacheTest.SelfTestAppliesTheConfiguredCapAndDefaultsOff
```

```text
test:        ServerSessionCacheTest.RejectsNegativeNonintegerAndOverflowCapsWithoutChangingOutput
break:       src/server/sessionCacheConfig.cpp:30
             'if(megabytes>std::numeric_limits<size_t>::max()/bytesPerMb)' -> 'if(false)'
build:       mm run --lock gpu -- ./build.sh
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.RejectsNegativeNonintegerAndOverflowCapsWithoutChangingOutput --gtest_output=xml:/mm/task/step6/overflow-isolated.xml
failed with: parseSessionCacheRamCap expected false, actual true for 17592186044416 MiB; output expected unchanged 123, actual 0.
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.* --gtest_output=xml:/mm/task/step6/overflow-suite.xml
also failed: none (the other six tests passed)
```

```text
test:        ServerSessionCacheTest.SerializesEverySnapshotFieldAsAnExactInteger
break:       src/server/sessionCacheConfig.cpp:49
             '{"hits", snapshot.hits}' -> '{"hits", snapshot.misses}'
build:       mm run --lock gpu -- ./build.sh
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.SerializesEverySnapshotFieldAsAnExactInteger --gtest_output=xml:/mm/task/step6/snapshot-fields-isolated.xml
failed with: sessionCacheToJson expected hits=106, actual hits=107; other distinct fields retain their expected values.
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.* --gtest_output=xml:/mm/task/step6/snapshot-fields-suite.xml
also failed: none (the other six tests passed)
```

```text
test:        ServerSessionCacheTest.StatsReadsTheLiveSharedRuntimeSnapshotWithoutResettingIt
break:       src/server/routes.cpp:4391
             '{"session_cache", sessionCacheToJson(ModelRuntime::instance().getSessionCacheSnapshot())},' -> '<omit line>'
build:       mm run --lock gpu -- ./build.sh
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.StatsReadsTheLiveSharedRuntimeSnapshotWithoutResettingIt --gtest_output=xml:/mm/task/step6/stats-route-isolated.xml
failed with: body.contains("session_cache") expected true, actual false.
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.* --gtest_output=xml:/mm/task/step6/stats-route-suite.xml
also failed: none (the other six tests passed)
```

```text
test:        ServerSessionCacheTest.InvalidStartupCapFailsBeforeInitializationInNormalAndSelfTestModes
break:       src/server/main.cpp:865  return 1; -> return 0;
             inside the failed parseSessionCacheRamCap guard
build:       mm run --lock gpu -- ./build.sh
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.InvalidStartupCapFailsBeforeInitializationInNormalAndSelfTestModes --gtest_output=xml:/mm/task/step6/startup-validation-isolated.xml
failed with: result.exitCode expected !=0, actual 0 in both normal and self-test modes.
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.* --gtest_output=xml:/mm/task/step6/startup-validation-suite.xml
also failed: none (the other six tests passed)
```

```text
test:        ServerSessionCacheTest.SelfTestAppliesTheConfiguredCapAndDefaultsOff
break:       src/server/main.cpp:1057
             'setSessionCacheRamCap(sessionCacheRamCap);' -> 'setSessionCacheRamCap(0);'
build:       mm run --lock gpu -- ./build.sh
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.SelfTestAppliesTheConfiguredCapAndDefaultsOff --gtest_output=xml:/mm/task/step6/startup-cap-isolated.xml
failed with: output expected "Shared session cache RAM cap: 7340032 bytes (0 = off)", absent (find returned npos); actual runtime log reports 0 bytes.
suite:       mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.* --gtest_output=xml:/mm/task/step6/startup-cap-suite.xml
also failed: none (the other six tests passed)
```

## Final restored-code results

Executed directly in the project container on 2026-12-20:

```sh
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SessionCacheTest.*:SessionCacheWorkspaceTest.*:ServerSessionCacheTest.*:ModelRuntimeTest.SessionCache*' \
  --gtest_output=xml:/mm/task/step6/focused-final.xml
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:/mm/task/step6/full-final.xml
```

- Final build: passed.
- New server suite, baseline: 7 passed, zero skips/failures.
- Final focused core/runtime/server suite: 17 passed, zero skips/failures.
- Ordinary full gate: 838 passed, 163 fixture/opt-in skips, zero failures
  (1,001 tests). All seven new tests executed and passed in this gate.
- All seven mutation builds compiled; each isolated and owning-suite run reached
  the intended assertion failure. Five breaks affected only their named test;
  default and unit-conversion breaks also affected the startup cap/default test.
- Every mutation was restored byte-for-byte, production/test source hashes were
  checked after final verification, and staged/unstaged diffs were inspected.
  No mutation or generated evidence is committed.

No real-model inference or latency measurement was added in this step. The wider
real-model regression matrix and delivered performance measurements remain steps
7 and 8. CPU-only parser checks need no hardware lock; builds, suites that inspect
hardware and the ordinary gate ran under the `gpu` lock. No lock is retained.
