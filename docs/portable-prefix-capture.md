# Portable boundary capture: task #1106, step 4

This step consumes the verified token endpoints from
[the mapping step](portable-prefix-mapping.md). It adds exact-boundary capture to
#1102's existing RAM session cache. Selection/restoration review, the complete
failure/budget matrix, public diagnostics, benchmarks and final API documentation
remain the later ordered steps. No latency improvement is claimed here.

## Capture contract

The engine plans at most 17 prepared endpoints (16 explicit hints plus the initial
system block). It considers only text jobs with `cachePrompt=true` and a nonzero
shared allowance. Endpoints must be ahead of retained state and strictly before
the complete prompt token count. The mapping layer already excludes a final
message, including when an assistant generation header follows it. The engine
also rejects a terminal token endpoint. There is no automatic first-user mark.

Portable endpoints and periodic partial rollback checkpoints remain separate.
Prefill stops at the earliest upcoming endpoint of either kind. Once target
processing and speculative processing both succeed, the engine confirms the
prompt count and immediately saves any portable endpoint reached. This happens
before the next decode or transition to generation, on the engine worker while it
holds the existing inference mutex. A failed decode never reaches this path.
Cancellation/stopping observed before publication abandons the reservation.

`saveSession` retains its idle/completed/text eligibility rule and delegates to a
shared `saveSequence` serializer. Portable capture calls that same serializer with
exactly `[0,N)` prompt tokens and the live complete state at N. It does not truncate
a later recurrent state. Full target and speculative blobs use
`LLAMA_STATE_SEQ_FLAGS_NONE`. Boundary entries do not copy partial rollback
anchors; the slot keeps its existing cheap checkpoints independently. Completed
session entries continue to include those anchors.

The immutable entry layout gains `CaptureReason`: completed session (0), initial
system block (1), explicit message end (2), or coincident system/explicit end (3).
Coincident endpoints combine their flags. An internal `containsExact` admission
probe validates generation scope, exact token count/IDs and effective adapter
identity/scales before planning another split or making another copy. It does not
record a cache hit. The engine generation continues to identify the fixed loaded
model/context and speculative configuration. An existing compatible completed
session with exactly the same tokens can also satisfy this admission probe.

There is one cache, allowance, reservation mechanism, eviction policy and
invalidation lifetime. Full snapshots write directly into the existing charged
reservation; speculative scratch uses the existing charged workspace. Adding the
capture reason is included through `sizeof(Entry)` in owned-byte accounting.
Successful saves log the source slot, endpoint, reason, charged bytes and save
elapsed time through the existing llama diagnostics. This log is not benchmark
evidence or the complete request accounting promised by step 7.

## Executable coverage

`SlotSessionBoundaryTest.*` lives in `tests/slotSessionStateTests.cpp`, already
included by the normal binary and CI's `SlotSession*Test.*` selector. Its engine
fixtures supply prepared token endpoints directly; the prior mapping suites
separately test their derivation from actual templates and whole-prompt tokens.

Five cases execute attention, non-speculative hybrid, separate draft, hybrid MTP
and attention n-gram configurations. Each disables periodic partial checkpoints,
checks that the immutable entry exists while its source is still active, then
clears and overwrites the source. It restores into another sequence, verifies
positions, full draft synchronization and exact MTP carry-over bytes where
applicable, and compares target logits for a divergent suffix against cold
inference with matched prefix/suffix decode splits. The replacement source and
an independent neighbor must serialize identically before/after. This proves
complete boundary state; raw suffix comparisons do not claim speculative
proposal/output integration, which remains in the later regression step.

Additional cases cover three saved hybrid endpoints (automatic and explicit),
coincident marks, terminal token endpoints, full prompt accounting, exact-token
deduplication before another split/copy, opt-out and zero-cap operation. Disabled
policies must neither split at the prepared internal endpoint nor publish entries.
The existing generic restore helper is used as the state oracle; this step does
not change automatic candidate ranking or enable the pending step-1 provider
acceptance regression.

## Reproduce

Run in the project container:

```sh
mm ref get qwen-gguf-reasoning-test
mm ref get qwen35-0.8b-vision-test
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- env \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SlotSessionBoundaryTest.*'
```

The fixtures use CPU weights, four threads, context 2048 across four sequences,
batch/microbatch 256/64, f16 KV, no adapters, no target KV/operation offload or
flash attention. MTP enables four recurrent rollback cells and maximum draft
length three. The separate draft uses the same attention weights in an independent
context. The shared cache cap is 512 MiB unless testing zero. Each build and model
job holds its own `gpu` lease. Correctness runs do not measure latency.

Observed results and per-test falsification recipes are recorded in
[the capture evidence](portable-prefix-capture-evidence.md).
