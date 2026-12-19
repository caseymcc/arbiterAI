# Host-session cache core (task #1102, step 2)

`SessionCache` is the model-free storage/accounting layer for displaced sequence
snapshots. This step does not yet connect it to slot assignment, llama.cpp
serialization, runtime lifecycle or server configuration. The default cap is zero.
The cache is separate from `CacheManager`, the completion-response cache.
The subsequent serialization layer is described in [session-cache-plumbing.md](session-cache-plumbing.md).

## Ownership and budget contract

An engine owns a fresh `SessionCache::Scope` for each context generation. Scope
identity is the compatibility key; adapters are opaque generation-local identities
and scales, compared in order with the same NaN equivalence as resident slots.
Call `invalidate(scope)` before destroying that engine's context or adapters.
Invalidation removes its searchable entries and prevents outstanding reservations
from publishing. Pins stop exposing entries from an invalidated generation.
Another generation's entries remain usable.

The shared cache owns an intrusive LRU list. Each entry has exact-size arrays for
tokens, adapter identities/scales, anchor descriptors, chunk hashes and packed
snapshot bytes. The packed bytes contain final target/draft/drafter state and all
anchor payloads, without payload copies. Descriptors use checked byte offsets
rather than pointers into engine resources.

`ownedBytes(layout)` charges `sizeof(Entry)` plus every array's element count times
its element size, including structure padding and one hash per 64 tokens (including
the incomplete final chunk). Arrays have no spare capacity. There is no separately
allocated global prefix index or LRU node. Allocator bookkeeping/alignment outside
C++ allocations, the fixed cache/mutex/control object and engine-owned generation
handles are outside this payload budget; they do not grow with retained entries
or lookup history. This is a bound on cache-owned C++ storage, not process RSS,
device KV/RS allocations, or inference-library scratch space.

`reserve(scope, layout)` checks overflow/oversize and evicts unpinned LRU entries
under the mutex, then charges the entire entry **before** allocating it outside
the mutex. Allocation failure frees partial arrays before returning the charge.
Serializers must write directly into the reservation's arrays and packed bytes.
Layout planning must use size queries, not an additional full snapshot buffer.
`commit()` validates blob bounds and builds the hash index in place; it transfers
ownership without copying. An abandoned reservation returns its charge; `fail()`
also increments save failures.

`findBest()` returns an immutable pin. Restore reads those arrays directly; no
restore buffer is allocated by the cache. A pin prevents eviction while the engine
restores or cleans up after a failed restoration. `failed()` removes an unusable
candidate from lookup, allowing another candidate to be tried. Only `restored()`
counts a hit and refreshes recency, once per handle. Merely finding or pinning a
candidate does neither. Admission also refreshes recency.

Retained bytes include pinned entries removed from lookup. Reserved bytes include
in-progress allocations, even after invalidation or cap reduction. Reducing the
cap immediately evicts unpinned entries. Existing pins/reservations can temporarily
exceed the new cap, bounded by storage already charged before that reduction; no
new admission can increase the excess. Reservations which cannot fit at commit
are discarded, and pinned excess is released as handles leave scope. Cap zero
also disables lookup immediately. Callers must keep these handles within one
save/restore operation, rather than retaining them between requests.

Thus cache save allocations are bounded by their reservation, and cache restore
allocations are zero. Any additional serialization-library scratch storage must
be bounded/accounted by the integration; this core does not authorize an extra
payload copy outside the cap.

## Lookup and concurrency contract

The per-entry fixed-size chunk-hash prefix index provides an upper bound on a
candidate's common prefix. It can reject candidates that cannot beat the current
winner. Every token of a promising prefix is then compared, including incomplete
tails and equal-hash chunks. Hash collisions cannot produce reuse. At least one
request prompt token is always left for fresh logits.

The engine supplies an eligibility function which converts the verified common
prefix into the actually restorable prefix using saved position ranges and
rollback anchors. It can reject the final snapshot entirely; a final recurrent
state is not itself evidence of rollback. Values beyond the verified prefix are
rejected. Compatible entries are compared by this eligible length, rather than
record length or hash matches; ties prefer the most recent entry.

The cache mutex protects list/accounting/statistics only. No inference, save or
restore occurs while it is held. The eligibility function runs under that mutex
and must inspect immutable metadata only: no engine/runtime/cache locks, state
operations, allocation or callbacks into the cache. A custom hash must be
deterministic, thread-safe and nonthrowing. Reservation and pin handles are
move-only and used by one thread at a time; cache operations can run concurrently
across engines.

Statistics are cumulative for one cache object's lifetime, across generations;
invalidation and cap changes do not reset counters or the high-water mark.
Recreating the cache resets them. `entries` counts entries still in lookup,
`retainedBytes` additionally includes retired pinned storage, and `reservedBytes`
counts all outstanding saves. Misses count lookup calls returning no usable
candidate, including disabled/invalid-scope lookups. Hits count only explicitly
confirmed restorations. Evictions count removals due to capacity (including
release of a pin after cap reduction); invalidations and failed restores are
excluded. Budget rejection, cancelled reservations and invalidated commits are
not save failures. Allocation errors, malformed payloads and explicit serializer
failure are save failures. Explicit failed restoration increments restore failures
once per pin.

## Verification

The model-free `SessionCacheTest.*` suite is always part of `arbiterai_tests`,
including builds without llama.cpp. The normal CI sequence-state selector also
runs it explicitly. Tests require no model, API key, network or accelerator.

```bash
mm run --lock gpu -- ./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionCacheTest.*'
./build/linux_x64_debug/arbiterai_tests
```

Observed on 2026-12-19: `./build.sh` passed, the focused suite passed 8/8
without skips, and the ordinary full binary passed 828 tests with 144 fixture
skips and zero failures (972 total). Real-model fixture variables were unset;
this step makes no new real-model integration or latency claim.

The same eight tests also passed in a standalone AddressSanitizer +
UndefinedBehaviorSanitizer build, without sanitizer findings:

```bash
mm run --lock gpu -- g++ -std=c++17 -g -fsanitize=address,undefined \
  -fno-omit-frame-pointer -Isrc \
  -isystem build/linux_x64_debug/vcpkg_installed/x64-linux/include \
  src/arbiterAI/sessionCache.cpp tests/sessionCacheTests.cpp \
  build/linux_x64_debug/vcpkg_installed/x64-linux/debug/lib/manual-link/libgtest_main.a \
  build/linux_x64_debug/vcpkg_installed/x64-linux/debug/lib/libgtest.a \
  -pthread -o /mm/task/step2/session-cache-asan
/mm/task/step2/session-cache-asan --gtest_filter='SessionCacheTest.*'
```

Each added test has an observed assertion-level mutation failure, with both an
isolated run and the owning suite run under that same mutation. Replay records
follow below. Mutations were restored byte-for-byte before the final build; none
is committed. No schema/constant/reference-only tests were added.

```text
test: SessionCacheTest.ReservationsPinsAndCapReductionStayCharged
break: src/arbiterAI/sessionCache.cpp:355
       '||m_impl->stats.retainedBytes>m_impl->stats.capBytes))' -> '||false))'
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.ReservationsPinsAndCapReductionStayCharged --gtest_output=xml:/mm/task/step2/mutation-1-isolated.xml
failed with: retainedBytes expected 0 after releasing the last pin at cap zero, got 264 (entries expected 0, got 1).
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.* --gtest_output=xml:/mm/task/step2/mutation-1-suite.xml
also failed: SessionCacheTest.MoveAndAbandonReleaseEachChargeExactlyOnce
```

```text
test: SessionCacheTest.PrefixIndexVerifiesCollisionsMismatchesAndIncompleteTails
break: src/arbiterAI/sessionCache.cpp:166
       'while(common<upperBound&&entry.m_tokens[common]==prompt[common])' -> 'while(common<upperBound)'
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.PrefixIndexVerifiesCollisionsMismatchesAndIncompleteTails --gtest_output=xml:/mm/task/step2/mutation-2-isolated.xml
failed with: mismatching prompt token 0 expected 0 reused cells, got 64 with the normal hash and 135 with the collision hash; mismatches at 13, 67 and 133 also failed.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.* --gtest_output=xml:/mm/task/step2/mutation-2-suite.xml
also failed: SessionCacheTest.LruUsesAdmissionsAndConfirmedRestoresAcrossEngines
```

```text
test: SessionCacheTest.ChoosesLongestActuallyEligibleCompatiblePrefix
break: src/arbiterAI/sessionCache.cpp:309
       'const size_t cells=eligible(*entry, common);' -> 'const size_t cells=common;'
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.ChoosesLongestActuallyEligibleCompatiblePrefix --gtest_output=xml:/mm/task/step2/mutation-3-isolated.xml
failed with: eligible prefix expected 30 cells, got 70; the out-of-range eligibility result was also incorrectly accepted.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.* --gtest_output=xml:/mm/task/step2/mutation-3-suite.xml
also failed: none
```

```text
test: SessionCacheTest.LruUsesAdmissionsAndConfirmedRestoresAcrossEngines
break: src/arbiterAI/sessionCache.cpp:371
       '        m_impl->unlink(m_entry);\n        m_impl->append(m_entry);' -> '        // mutation: do not refresh restored entry'
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.LruUsesAdmissionsAndConfirmedRestoresAcrossEngines --gtest_output=xml:/mm/task/step2/mutation-4-isolated.xml
failed with: after the next admission, the 200-based record should be absent but was present, and the successfully restored 100-based record should be present but was absent.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.* --gtest_output=xml:/mm/task/step2/mutation-4-suite.xml
also failed: none
```

```text
test: SessionCacheTest.InvalidationRetiresEntriesAndCancelsInflightPublication
break: src/arbiterAI/sessionCache.cpp:391
       'scope->m_valid=false;' -> '/* mutation: keep generation valid */'
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.InvalidationRetiresEntriesAndCancelsInflightPublication --gtest_output=xml:/mm/task/step2/mutation-5-isolated.xml
failed with: invalidated pin expected false, got true; pending.commit() expected false, got true.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.* --gtest_output=xml:/mm/task/step2/mutation-5-suite.xml
also failed: none
```

```text
test: SessionCacheTest.InvalidPayloadsAndFailedRestoresFallBackWithoutHits
break: src/arbiterAI/sessionCache.cpp:136
       '            ||!validBlob(entry.draft, entry.m_layout.stateBytes)\n' -> ''
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.InvalidPayloadsAndFailedRestoresFallBackWithoutHits --gtest_output=xml:/mm/task/step2/mutation-6-isolated.xml
failed with: out-of-bounds draft blob commit expected false, got true; saveFailures expected 3, got 2.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.* --gtest_output=xml:/mm/task/step2/mutation-6-suite.xml
also failed: none
```

```text
test: SessionCacheTest.MoveAndAbandonReleaseEachChargeExactlyOnce
break: src/arbiterAI/sessionCache.cpp:242
       '        release(false);\n        m_impl=std::move(other.m_impl);' -> '        /* mutation: discard old reservation without releasing its charge */\n        m_impl=std::move(other.m_impl);'
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.MoveAndAbandonReleaseEachChargeExactlyOnce --gtest_output=xml:/mm/task/step2/mutation-7-isolated.xml
failed with: reservedBytes after move assignment expected 264, got 528; final reservedBytes expected 0, got 264.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.* --gtest_output=xml:/mm/task/step2/mutation-7-suite.xml
also failed: none
```

```text
test: SessionCacheTest.ConcurrentEnginesCannotOverreserveTheSharedBudget
break: src/arbiterAI/sessionCache.cpp:112
       '&&stats.reservedBytes<=stats.capBytes-bytes-stats.retainedBytes;' -> '&&true;'
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.ConcurrentEnginesCannotOverreserveTheSharedBudget --gtest_output=xml:/mm/task/step2/mutation-8-isolated.xml
failed with: admitted reservations expected 3, got 12; reservedBytes expected 792, got 3168; peakOwnedBytes 3168 exceeded capBytes 792.
suite command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.* --gtest_output=xml:/mm/task/step2/mutation-8-suite.xml
also failed: SessionCacheTest.ReservationsPinsAndCapReductionStayCharged
```
