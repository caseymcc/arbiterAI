# Portable prefix diagnostics

Task #1106 step 7 extends the existing process/runtime `SessionCache::Snapshot`
and `/api/stats.session_cache`. It adds no cache, budget or query endpoint.
The allowance still defaults to zero. Counters have the lifetime of the shared
cache object; eviction, cap changes and engine-generation invalidation do not
reset them. Runtime reset creates a fresh cache.

| Field | Meaning |
| --- | --- |
| `saves` | Newly committed immutable entries, including completed sessions. A compatible duplicate, rejected reservation or failed/cancelled save does not increment it. |
| `portable_saves` | Subset of `saves` captured at automatic system or explicit message endpoints. |
| `saved_bytes` | Cumulative charged owned bytes of newly committed entries: payload, tokens, metadata and index. This is traffic/admission volume, not current memory use. |
| `restored_bytes` | Serialized **payload size of snapshots** confirmed as restored and admitted to a request. Includes their saved rollback blobs, even when some anchors were not read. It is not a backend transfer-bandwidth measurement or restored KV size. |
| `save_attempts`, `save_ms` | Serializer invocations and cumulative worker elapsed milliseconds, including size queries, deduplication, budget checks, reservations, copying and publication. Rejected and duplicate invocations are included. Ineligible records rejected before entering the serializer are excluded. |
| `restore_attempts`, `restore_ms` | Restore-helper invocations and cumulative worker elapsed milliseconds, including validation, workspace checks, destination cleanup, copying, rollback and failed attempts. A successful state copy followed by cancelled admission is timed but reports no hit or request reuse. |
| `boundary_stops` | Successful prefill decodes that reached a planned portable endpoint and visited its capture handler. Coincident marks count once. Terminal marks, zero cap and opt-out add no stops. An already cached compatible endpoint needs no stop. A stop can still fail admission or be cancelled. |
| `boundary_ms` | Worker time in portable planning and endpoint handling, including duplicate probes and nested serializer time. This overlaps `save_ms`; do not sum the two as independent costs. |

Existing `retained_bytes`, `reserved_bytes`, `peak_owned_bytes`, `entries`,
`hits`, `misses`, `evictions`, `save_failures` and `restore_failures` retain their
scope. `hits` confirms a complete successful restoration admitted to a request,
never a token match, failed copy or cancellation before start. Resident
continuations do not increment host-cache hits. Pins and reservations remain
charged under the same allowance. The source-slot integer is included in
entry metadata and therefore in the existing `sizeof(Entry)` charge.

Info logs identify host capture reason (`initial_system`, `message_end`,
`initial_system+message_end`, or `completed_session`), original source slot,
saved snapshot endpoint, actual restored endpoint, destination slot and payload
bytes. The saved endpoint can exceed the reused endpoint for an eligible
completed session with rollback. Debug save logs identify source, endpoint,
capture reason, owned/payload bytes and elapsed time. Compatible deduplication
does not produce another save log. Source slots are historical identifiers;
they need not still retain the state and can be busy or overwritten.

`SlotJob::cachedCells` remains the actual reused prefix after successful request
start. The library copies it to `InferenceStats::cachedPromptTokens`; the
scheduler copies it to `InferenceJob::cachedPromptTokens`. HTTP nonstreaming
and streaming completions use those results for `timings.cache_n`,
`timings.prompt_n = full_prompt_tokens - cache_n`, and
`usage.prompt_tokens_details.cached_tokens`. Full prompt usage includes the
reused tokens. A physical restore abandoned before request start leaves request
reuse zero. Ordinary cold inference and `cache_prompt:false` report zero.

Existing prompt timing starts after slot admission and restoration. It includes
prefill boundary handling and snapshots during prefill, but excludes incoming
restore, outgoing-session export and request preparation. Aggregate operation
times expose those copies without changing existing timing semantics. They are
shared across loaded engines and may overlap between engines; isolate the
workload and take before/after snapshots when measuring one request. For
end-to-end time to first token, measure the request externally, including
rendering, tokenization, mapping, queueing, copies and extra decode batches.
Boundary stops alone do not measure the latency of an extra split. Step 9
supplies those measurements; this step makes no speedup claim.

`SessionCacheTest.DiagnosticsCountOnlyPublishedSnapshotsAndConfirmedRestores`
checks publication/confirmation counter ownership and cumulative lifetime.
`ServerSessionCacheTest.SerializesSnapshotCountersAndOperationTimes` checks the
HTTP diagnostic representation. `SlotSessionDiagnosticsTest.*` executes real
attention and hybrid captures, source overwrite, cross-slot restoration,
terminal exclusion, deduplication timing and cancellation after physical
restoration. `LlamaRuntimeSessionCacheTest.PortableBoundaryUsageAndDiagnosticsReachLibraryAndHttp`
checks actual hybrid message-boundary reuse in library telemetry, HTTP usage
and timings, and source/endpoint/destination logs. These run through the
existing CMake test target and CI selectors.
