# Portable prefix budget and failure handling

Task #1106 step 6 extends the admission checks of the existing `SessionCache`.
There is no additional cache, allowance or eviction policy. The default cap
remains zero. Public diagnostics and performance measurements are later steps.

The ownership rules in [session-cache-core.md](session-cache-core.md) and
[session-cache-plumbing.md](session-cache-plumbing.md) apply to both completed
sessions and portable boundaries. Exact-sized entry arrays charge target,
draft, drafter, rollback blobs, tokens, ordered adapter identities/scales,
anchor descriptors, prefix hashes and the entry's intrusive index/LRU metadata.
The capture reason is included in `sizeof(Entry)`. Reservations are charged
before allocation; pinned entries remain charged after retirement, invalidation
or cap reduction until their handles release them. All entries and workspaces
compete under the same cap.

Serialization writes full state directly into the reserved payload. MTP's
vector-only state API has at most two temporary carry-over rows charged as
workspace. Restore also charges the materialized record, adapters and rollback
buffers while constructing them. After successful publication those buffers
are ordinary resident slot storage. Existing partial resident checkpoints,
model/context execution memory, fixed generation handles, allocator bookkeeping
and context-bounded llama.cpp working allocations retain #1102's exclusions.
This cap bounds cache-owned C++ storage and integration scratch, not process RSS
or device memory.

Before requesting scratch or a payload, the serializer now checks whether an
identical compatible snapshot is already searchable. It verifies actual token
IDs, generation, effective ordered adapters/scales, prompt boundary, position
bounds, payload sizes and rollback eligibility metadata. A different rollback
layout remains eligible for a separate entry; a richer saved session must not
be suppressed by an entry missing its anchors. Capture reason alone does not
make a distinct state. The probe neither copies state nor reports reuse.
Its stack predicate is passed by reference so adapting it to `std::function`
does not allocate uncharged lookup scratch.

The serializer also checks that the complete payload **plus** speculative
scratch can fit the cap before requesting either. A doomed oversize save leaves
existing useful entries intact. The later workspace and payload reservations
still enforce the shared cap atomically against other engines, pins and
concurrent cap changes. Budget rejection is an ordinary skipped save.

`cache_prompt:false` bypasses resident/portable lookup and portable boundary
planning/publication, and fully decodes its prompt. It preserves ordinary
completed record handling. As in #1102, replacing an older successful resident
record may export that older record; opt-out is not a request to erase unrelated
sessions. Zero cap disables portable planning, splitting, lookup and admission;
existing resident rollback behavior remains.

Snapshots publish only after successful target and speculative processing and
complete serialization. Cancellation is checked before serialization and again
immediately before publication. Cancellation at that point abandons both
reservation and scratch and the request remains cancelled. A successfully
captured earlier boundary need not be removed if a later suffix fails.

Restore requires an idle destination and starts by discarding its old target,
draft, MTP carry-over, checkpoints and record bookkeeping. Invalid metadata,
workspace rejection, partial target/draft/anchor restore, position mismatch or
allocation failure returns no usable state; failures after a state load discard
the destination again. The assignment path retires failed candidates, retries
eligible alternatives and otherwise prefills cold. It confirms reuse only after
successful restoration. Other sequences are untouched. Engine destruction
invalidates its generation before destroying model/context resources.

`SlotSessionBudgetFailureTest.*` is included by the normal test binary and the
existing CI selector `SlotSession*Test.*`. Its real attention/MTP cases cover
duplicate admission with an exact-cap pinned entry, oversize save preservation,
cumulative payload/MTP-scratch pressure, session-versus-boundary eviction,
cancellation during serialization, partial target/draft and restore-workspace
failure cleanup, MTP carry-over reset, source isolation, generation invalidation
and opt-out against a warm cache. The existing core, capture, automatic-recovery
and speculative portability suites supply the remaining shared-budget and
failure controls. Reproduction and assertion-level falsification results are in
[portable-prefix-budget-failures-evidence.md](portable-prefix-budget-failures-evidence.md).
