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
explicit zero both disable host-session caching. Negative values, booleans,
floating-point numbers (even `0.0`), strings, null, containers, and values whose
byte conversion exceeds `size_t` fail before library initialization, filesystem
setup or listening, in normal and `--self-test` modes. The largest representable
whole-MiB allowance is accepted without allocating its payload. No per-model
setting or configuration hot reload is added. Restart to change the server cap;
embedding callers can use the live byte setter directly.

`GET /api/stats` adds `session_cache`, serialized from one thread-safe runtime
snapshot. It includes `cap_bytes`, `retained_bytes`, `reserved_bytes`,
`peak_owned_bytes`, `entries`, `hits`, `misses`, `evictions`, `save_failures` and
`restore_failures`. Values are JSON integers without MB rounding or floating-point
conversion. Retained pinned entries stay charged even when no longer searchable;
entry count is searchable entries only. Peak is the high-water mark of retained
plus reserved bytes.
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
reset or process exit. A zero host cap disables host snapshots only; validated
resident prompt and checkpoint reuse still count.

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

The shared ten-field host summary remains independent: `retained_bytes` includes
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

The read-only **Checkpoints & Caches** card sits beside Parallel Slots when the
actual Overview viewport can fit both usable content widths and their margins;
otherwise it sits immediately below Parallel Slots. LoRA Adapters follows the
pair. The minimum for Parallel Slots includes its column widths and scrollbar
gutter. The cache minimum is measured in the active font from complete numeric
byte/event fields sized for unsigned 64-bit values and the disabled-host label;
longer summaries and policy text wrap. This keeps the breakpoint independent of
the current counter values. Resizing preserves logical scroll offsets while
clamping to the final valid range, with a stable Overview scrollbar gutter.
The card consumes the existing two-second `/api/stats` poll. The host
section is explicitly shared across all models, displays every field of
`session_cache`, and labels byte values in bytes without rounded conversions.
It describes the runtime-lifetime counters and peak separately from the current
engine-incarnation event history.

Up to eight live Loaded-engine slots have individual summaries. Each shows
checkpoint applicability/enabled state, count, configured limit **per slot**,
serialized target + draft + drafter payload bytes, and the three distinct reuse
event counts and last-success ages. Resident-prefix events include resident
checkpoint restores; the card never sums those overlapping measures. Ages are
the latest API observation, with no extra timer or requests. Zero confirmed events
show **Never used**; positive events with unknown ages show **Unavailable**.

The count and payload totals cover **displayed slots only**, with displayed/known
live-slot counts beside them. Unknown fields make the relevant total
**Incomplete**, preserving any known subtotal. Missing model/slot telemetry does
not reuse the previous refresh's summaries. Ready/unloaded models are excluded
even if an older response supplies stale slots; recreated engines start from
their fresh event history. Missing, null, negative or non-integer scalar values
show **Unavailable**, never invented zero. Empty live engines and unsupported
memory are distinguished from disabled checkpointing; a zero host cap disables
host snapshots only.

The explanatory notes label snapshots and resident checkpoints **No TTL** and
describe capacity/LRU management, generation invalidation, checkpoint pruning,
and configured affinity's soft preference. Serialized checkpoint sizes are
separate from resident prompt state, shared host retention and device KV/recurrent
allocations. Host snapshots' embedded rollback anchors are already included in
host accounting, and are not counted again as host allocations. No combined
cache-RAM figure, per-object usage or expiry countdown is presented.

The card's integrated core, API, real-model and dashboard checks, per-test
falsification evidence and matched screenshot conditions are indexed in
[Checkpoints & Caches validation](checkpoints-caches-test-evidence.md).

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
