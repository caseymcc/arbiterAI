# Host-session serialization (task #1102, step 3)

This adds private `SlotEngine` save/restore helpers. Automatic admission/slot
selection and runtime/server ownership remain subsequent steps. The cache still
defaults to zero; this commit enables no new caching in ordinary requests.

## State and threading

`saveSession` accepts only an idle, successfully completed text record. `finish`
marks text eligibility explicitly; images retain their existing resident reuse but
cannot enter this host cache. The record still contains only prompt tokens and
`generatedInKv`, excluding the last emitted but undecoded token. Unsynchronized
speculative state is ineligible. Admission also checks that the live sequence's
last position matches the completed KV-backed token record, and that any draft
context ends at the same position as the target.

The serializer queries full host sequence sizes without allocating payloads, then
writes target and draft bytes directly into a cache reservation using
`LLAMA_STATE_SEQ_FLAGS_NONE`. It bundles prior prompt length, position bounds,
ordered adapter identities/scales, and each existing rollback checkpoint's target,
draft, drafter and eligibility metadata. Checkpoint blobs remain
`LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY`; full-session helpers are distinct from the
existing partial-checkpoint API. There is no dependency change.

The full draft path supports independent draft contexts, MTP contexts and n-gram
proposers without a draft context. At pinned b12977 the MTP drafter serializes one
`llama_model_n_embd_out(model) * sizeof(float)` carry-over row. Independent draft
sampling is reset at the next generation's `begin`; sampler/RNG continuation
mid-response is outside this feature. N-gram proposals need no serialized context:
`begin` rebuilds per-sequence prompt-derived proposer state at the next generation,
while shared engine-local prediction tables remain advisory and target-verified.

`sessionReuseLength` is pure metadata inspection suitable for the cache's lookup
callback. It compares the verified common prefix with the saved memory's rollback
range and existing anchors. A final recurrent state without a reachable anchor
cannot stand in for an earlier prefix. An anchor keeps its recorded decoded-token
count (not its last position); this makes eligibility stable when lookup passes
the selected boundary to restore, including a window that no longer holds the
preceding token. Lookup still leaves a prompt token for fresh logits.

`restoreSession` requires an idle destination and an operation-scoped incoming
pin. It restores full target/draft state to that destination sequence ID, applies
an eligible partial anchor if required, and truncates to the actual reused prefix.
It publishes the record, prior prompt boundary, adapter set and retained anchors
only after all state operations succeed. Full target restoration and final
truncation must also end at their expected positions: a valid empty sequence
snapshot cannot back a nonempty token record. Full draft restoration and final
truncation must also match the target position. MTP row restoration is checked by
reading it back. Failed target/draft/checkpoint loads clear only the destination's target
and draft sequence and all its records, checkpoints, pending state and reuse
bookkeeping. MTP cleanup resets the carry-over row without allocating. An active
destination is rejected without mutation. Calling code must mark a pin restored
only on success, or failed before retrying another candidate.

All helpers run on the engine thread under the shared inference mutex. Cache
reservation/lookup/accounting locks are released before any llama operation.
These helpers never clear a shared context to restore one slot. The generation
scope supplied to save and lookup must be invalidated before its engine/adapters
expire; automatic lifecycle wiring is step 5.

## Allocation bound

The cache's retained arrays include full target/draft/drafter and all rollback
blobs, token records, metadata and prefix hashes. There is no extra full-state save
or restore buffer. Save layout planning uses size queries and existing checkpoint
vectors, with overflow checks before reservation.

`SessionCache::workspace(bytes)` reserves allowance without allocating a payload.
It competes with entries and other reservations, remains charged across cap
reduction, and releases through a move-only RAII handle. It uses the same
`reservedBytes` and `peakOwnedBytes` accounting. A failed workspace reservation
falls back before serializer allocations.

The b12977 vector-only MTP API needs at most two carry-over rows simultaneously
(one input and one read-back verification buffer); that allowance is reserved
before serialization. The engine also owns one fixed zero row for allocation-free
cleanup, allocated when creating its MTP proposer. This fixed resident proposer
state is independent of cache entries, like llama-common's existing per-sequence
MTP rows.

Restore additionally reserves the reused token array, adapter arrays, retained
checkpoint descriptors and retained anchor blob bytes while materializing them.
Vectors are sized/reserved once, avoiding geometric growth and payload copies.
On publication these buffers become ordinary resident slot records/checkpoints,
like those produced by prefill; the temporary charge ends. The pinned host entry
remains charged until its operation ends. Final target/draft KV is read directly
into llama.cpp memory. The pinned host sequence API streams tensor bytes directly
between that memory and the caller's buffer. Its temporary range/slot metadata
vectors scale with the loaded context's cell and stream counts; size queries
also construct those vectors. These context-bounded library working allocations,
backend staging and existing execution slot memory are outside the host cache
cap; this cap does not bound process RSS or device allocations. The reservation
high-water mark is an allowance bound, not an allocator/RSS measurement.

## Verification

`SlotSessionStateTest.*` is wired into the normal test binary and CI selector;
real cases skip without the documented model variables. Its window-anchor
eligibility test inspects synthetic metadata and needs no model. `SessionCacheWorkspaceTest.*`
is model-free and runs in the ordinary gate. These tests exercise private engine
plumbing through its exclusive worker-thread queue; automatic cache selection is
not yet under test.

Models are fetched each run through `mm ref get qwen-gguf-reasoning-test` and
`mm ref get qwen35-0.8b-vision-test`. The attention/draft/ngram fixture uses
Qwen2.5-1.5B-Instruct Q4_K_M; hybrid/MTP uses Qwen3.5-0.8B Q8_0. Target settings:
CPU weights, four threads, n_ctx=2048, four sequences, batch/ubatch=256/64,
flash attention and target operation/KV offload disabled, no adapters. MTP uses
four recurrent rollback cells and a maximum draft length of three. The independent
draft fixture uses the same weights in an independent context, not a second model
file. No latency measurement is claimed here.

The final fixtures compare destination sequence positions, restored record and
prompt boundary, full draft size/positions, exact MTP carry-over bytes, actual
follow-up cached cells, and unaffected neighbor state/checkpoints. Binary full
sequence snapshots contain sequence-specific metadata, so cross-ID whole-blob
byte equality is not an interoperability assertion. Divergent hybrid follow-ups
exercise transferred anchors both with and without MTP. Truncated target/draft/
anchor, wrong-size drafter and valid-but-empty target/draft payloads exercise
failure cleanup and subsequent ordinary cold prefill on the affected destination.
The step 1 fixture separately establishes cold-reference
logit equivalence with matched decode boundaries.

Falsification records and final results follow below. No new schema, constant or
reference-only tests are added.

## Assertion-level falsification

All ten added tests have observed assertion-level failures. Each narrowly targeted
mutation was built with `mm run --lock gpu -- ./build.sh`, then the isolated test
and owning suite ran under that same break. JSON recipes and raw logs/XML preserve
all assertions and collateral failures. Each mutation source was restored from
its saved bytes and compared exactly before continuing. Additional target/draft position guards were falsified after extending the
fixtures with valid empty snapshots; their recipes supersede earlier blocks for
the same tests. No schema,
constant or reference-only test needs a non-falsifiable exception.

```text
test:        SlotSessionStateTest.AttentionRestoresCompletedStateToAnotherSequence
break:       src/arbiterAI/slotEngine.cpp:813
             "    entry.promptCells=slot.recordPromptCells;" -> "    entry.promptCells=0;"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.AttentionRestoresCompletedStateToAnotherSequence --gtest_output=xml:/mm/task/step3/prompt-boundary-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:135
Expected equality of these values:
  entry.promptCells
    Which is: 0
  tokens.size()-1
    Which is: 124
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step3/prompt-boundary-suite.xml
also failed: SlotSessionStateTest.SeparateDraftRestoresItsFullSequence, SlotSessionStateTest.NgramOnlyRestoresWithoutDraftContext, SlotSessionStateTest.MtpRestoresDraftAndCarryOverRow
```

```text
test:        SlotSessionStateTest.SeparateDraftRestoresItsFullSequence
break:       src/arbiterAI/llamaSpeculative.cpp:352
             "    return !m_draftCtx\n        ||llama_memory_seq_pos_max(llama_get_memory(m_targetCtx), seq)\n            ==llama_memory_seq_pos_max(llama_get_memory(m_draftCtx), seq);" -> "    return true;"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.SeparateDraftRestoresItsFullSequence --gtest_output=xml:/mm/task/step3/draft-position-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:163
Value of: m_engine->saveSession(m_engine->m_slots[source], m_cache, m_scope)
  Actual: true
Expected: false
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step3/draft-position-suite.xml
also failed: SlotSessionStateTest.MtpRestoresDraftAndCarryOverRow, SlotSessionStateTest.FailedTargetDraftAndAnchorRestoreClearOnlyIdleDestination
```

```text
test:        SlotSessionStateTest.NgramOnlyRestoresWithoutDraftContext
break:       src/arbiterAI/llamaSpeculative.cpp:347
             "    return !m_draftCtx||contextBytes>0;" -> "    return m_draftCtx&&contextBytes>0;"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.NgramOnlyRestoresWithoutDraftContext --gtest_output=xml:/mm/task/step3/ngram-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:127
Value of: m_engine->saveSession(slot, m_cache, m_scope)
  Actual: false
Expected: true
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step3/ngram-suite.xml
also failed: none
```

```text
test:        SlotSessionStateTest.MtpRestoresDraftAndCarryOverRow
break:       src/arbiterAI/llamaSpeculative.cpp:352
             "    return !m_draftCtx\n        ||llama_memory_seq_pos_max(llama_get_memory(m_targetCtx), seq)\n            ==llama_memory_seq_pos_max(llama_get_memory(m_draftCtx), seq);" -> "    return true;"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.MtpRestoresDraftAndCarryOverRow --gtest_output=xml:/mm/task/step3/draft-position-isolated-1.xml
failed with: /app/tests/slotSessionStateTests.cpp:163
Value of: m_engine->saveSession(m_engine->m_slots[source], m_cache, m_scope)
  Actual: true
Expected: false
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step3/draft-position-suite.xml
also failed: SlotSessionStateTest.SeparateDraftRestoresItsFullSequence, SlotSessionStateTest.FailedTargetDraftAndAnchorRestoreClearOnlyIdleDestination
```

```text
test:        SlotSessionStateTest.HybridDivergenceUsesTransferredRollbackAnchor
break:       src/arbiterAI/slotEngine.cpp:984
             "                restored=target(anchor.target, true)&&draft(anchor.draft, anchor.drafter, true);" -> "                restored=target(entry.target, false)&&draft(anchor.draft, anchor.drafter, true);"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.HybridDivergenceUsesTransferredRollbackAnchor --gtest_output=xml:/mm/task/step3/rollback-anchor-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:223
Expected equality of these values:
  m_engine->restoreSession(m_engine->m_slots[2], entry, pin.cells(), m_cache)
    Which is: 0
  static_cast<int>(pin.cells())
    Which is: 69
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step3/rollback-anchor-suite.xml
also failed: SlotSessionStateTest.HybridMtpDivergenceUsesTransferredRollbackAnchor
```

```text
test:        SlotSessionStateTest.HybridMtpDivergenceUsesTransferredRollbackAnchor
break:       src/arbiterAI/slotEngine.cpp:984
             "                restored=target(anchor.target, true)&&draft(anchor.draft, anchor.drafter, true);" -> "                restored=target(entry.target, false)&&draft(anchor.draft, anchor.drafter, true);"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.HybridMtpDivergenceUsesTransferredRollbackAnchor --gtest_output=xml:/mm/task/step3/rollback-anchor-isolated-1.xml
failed with: /app/tests/slotSessionStateTests.cpp:223
Expected equality of these values:
  m_engine->restoreSession(m_engine->m_slots[2], entry, pin.cells(), m_cache)
    Which is: 0
  static_cast<int>(pin.cells())
    Which is: 69
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step3/rollback-anchor-suite.xml
also failed: SlotSessionStateTest.HybridDivergenceUsesTransferredRollbackAnchor
```

```text
test:        SlotSessionStateTest.FailedTargetDraftAndAnchorRestoreClearOnlyIdleDestination
break:       src/arbiterAI/llamaSpeculative.cpp:352
             "    return !m_draftCtx\n        ||llama_memory_seq_pos_max(llama_get_memory(m_targetCtx), seq)\n            ==llama_memory_seq_pos_max(llama_get_memory(m_draftCtx), seq);" -> "    return true;"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.FailedTargetDraftAndAnchorRestoreClearOnlyIdleDestination --gtest_output=xml:/mm/task/step3/draft-position-isolated-2.xml
failed with: /app/tests/slotSessionStateTests.cpp:310
Expected equality of these values:
  m_engine->restoreSession(destination, entry, cells, m_cache)
    Which is: 137
  0
5
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step3/draft-position-suite.xml
also failed: SlotSessionStateTest.SeparateDraftRestoresItsFullSequence, SlotSessionStateTest.MtpRestoresDraftAndCarryOverRow
```

```text
test:        SlotSessionStateTest.IneligibleAndOversizedSessionsNeverPublish
break:       src/arbiterAI/slotEngine.cpp:778
             "        ||llama_memory_seq_pos_max(llama_get_memory(m_ctx), slot.id)!=static_cast<int>(slot.record.size())-1)" -> "        ||false)"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.IneligibleAndOversizedSessionsNeverPublish --gtest_output=xml:/mm/task/step3/text-eligibility-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:376
Value of: m_engine->saveSession(slot, m_cache, m_scope)
  Actual: true
Expected: false
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step3/text-eligibility-suite.xml
also failed: none
```

```text
test:        SessionCacheWorkspaceTest.ScratchReservationsCompeteWithEntriesAndSurviveCapReduction
break:       src/arbiterAI/sessionCache.cpp:239
             "    m_impl->stats.reservedBytes+=bytes;\n    m_impl->peak();\n    return Workspace" -> "    m_impl->stats.reservedBytes+=0;\n    m_impl->peak();\n    return Workspace"
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheWorkspaceTest.ScratchReservationsCompeteWithEntriesAndSurviveCapReduction --gtest_output=xml:/mm/task/step3/scratch-accounting-isolated-0.xml
failed with: /app/tests/sessionCacheTests.cpp:342
Expected equality of these values:
  cache.snapshot().reservedBytes
    Which is: 0
  60u
    Which is: 60
suite command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SessionCache*' --gtest_output=xml:/mm/task/step3/scratch-accounting-suite.xml
also failed: none
```

```text
test:        SlotSessionStateTest.WindowAnchorEligibilityKeepsItsDecodedBoundary
break:       src/arbiterAI/slotEngine.cpp:891
             "        return static_cast<int>(anchor.cells);" -> "        return std::min(cells, std::max(anchor.posMin+1, anchor.posMax));"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.WindowAnchorEligibilityKeepsItsDecodedBoundary --gtest_output=xml:/mm/task/step3/window-boundary-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:329
Expected equality of these values:
  SlotEngine::sessionReuseLength(entry, 300, 512, true, 128)
    Which is: 255
  256
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step3/window-boundary-suite.xml
also failed: none
```

## Final verification for this step

- `mm run --lock gpu -- ./build.sh`: pass.
- `mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SessionCache*:LlamaSequenceStateTest.*:SlotSessionStateTest.*'`: 20 passed, zero failures/skips, including ten real-model cases and ten model-free cases.
- `mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests`: 830 passed, 152 fixture skips, zero failures (982 tests). Fixture variables were absent in this ordinary gate.
- Standalone `-fsanitize=address,undefined` build of `sessionCache.cpp` and `sessionCacheTests.cpp`, using the step 2 command with output under `/mm/task/step3`, then `--gtest_filter='SessionCache*'`: nine passed, no sanitizer findings.

Raw build/test/mutation stdout, stderr, XML, exact JSON recipes and replay scripts
are retained in the task's step 3 evidence attachment. The first exploratory run
compared cross-ID full draft blobs byte-for-byte and failed because the snapshots
include sequence-specific metadata; the final fixture checks sequence positions,
size and the independently serialized MTP carry-over row instead. Those exploratory
failures are not counted as falsification evidence.
