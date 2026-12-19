# Automatic displaced-session reuse (task #1102, step 4)

`SlotEngine` accepts an optional shared `SessionCache` as its last constructor
argument. A null cache or a zero cap disables host admission and host lookup;
ordinary runtime construction still supplies no cache in this step. Runtime-wide
ownership, public configuration and server diagnostics follow in steps 5–6.

Each attached engine creates a unique generation scope. Stop joins the worker,
invalidates that scope, then frees speculative state and the target context.
Entries cannot escape the context generation through a retained engine handle.

## Assignment

Assignment runs on the engine thread under the shared inference mutex. It
compares every compatible idle resident sequence with the best verified host
candidate. Resident eligibility includes draft synchronization and the rollback
range of the live sequence or its existing checkpoints. A long token match with
no reachable recurrent/SWA state scores zero. An eligible checkpoint scores its
actual decoded-token boundary. A resident wins a tie, avoiding a host transfer.

With the host cache off, the existing continuation/empty/oldest policy remains.
It recognizes a continuation from its verified token match at the prior prompt
boundary, then ranks it by its reachable state. A shorter hybrid checkpoint must
not make a recognized continuation lose to an empty slot.

The host candidate is pinned before saving the destination's outgoing completed
record, so admission cannot evict its selected incoming payload. Host restoration
uses an empty idle slot, otherwise the oldest idle slot. Other sequences retain
their state. The completed outgoing text record is admitted before destructive
resident truncation as well as replacement, including a partial resident
continuation. This preserves the original longer conversation when a request
branches earlier. Admission failure or insufficient allowance does not prevent
the request from running.

Target, draft and checkpoint restoration must finish before any reused cells are
reported. A failed host candidate is retired and assignment compares the remaining
host/resident candidates again. A failed resident rollback clears only its
destination and likewise retries. With no usable candidate the request prefills
cold. Successful full host restoration goes directly into request initialization,
without another admission, truncate or speculative-state reset. All reuse paths
leave at least one prompt token to decode for fresh logits.

`cache_prompt:false` bypasses both resident and host reuse. It may still displace a
previous eligible completed session into the cache. Multimodal requests keep the
resident path; image-derived records cannot enter the host cache. Existing
completion publication still excludes cancelled/failed work and the final emitted
but undecoded token. Embeddings admit eligible idle text records before their
existing exclusive all-sequence clear, even if embedding evaluation later fails.

Cache locks cover metadata and accounting only, never llama.cpp operations.
The temporary adapter lookup key reserves its exact array allowance before
allocation; the charge stays live through assignment. Incoming payloads stay
pinned and charged through admission and restore. Save/restore payloads and
materialized rollback buffers follow the bounds in
[session-cache-plumbing.md](session-cache-plumbing.md). A tight budget can retain
the incoming entry while skipping outgoing admission, or evict another unpinned
entry to obtain restoration workspace. No extra execution slots are allocated.

## Verification

The six new `SlotSessionStateTest.Automatic*` tests run through ordinary
`SlotEngine::run`, using CPU target contexts (four threads, 2048 context cells,
batch/ubatch 256/64, no flash attention or target offload). They cover:

- One-slot A → unrelated B → continue A; a budget that fits the incoming snapshot
  but not a second outgoing snapshot; explicit false and zero-cap bypass.
- Saving the original session before partial resident truncation.
- A host continuation beating a resident common-prefix decoy and restoring into
  another sequence ID while the decoy stays intact.
- An unusable best target snapshot being retired before a shorter host candidate
  successfully resumes, with reuse and hit/failure counters reflecting the result.
- Hybrid/MTP selection using reachable anchors rather than an unusable longer
  resident token match, preserving the unchosen resident.
- Admission before embeddings clear the sequence records.

`SlotSessionStateTest.ZeroCapHybridRepeatStillReusesResidentAnchor` additionally
checks that a repeated hybrid prompt keeps its 133-cell resident anchor through
four slots when the shared allowance is zero, with no host lookup or hit.

The attention fixture is Qwen2.5-1.5B-Instruct Q4_K_M from
`mm ref get qwen-gguf-reasoning-test`; hybrid/MTP is Qwen3.5-0.8B Q8_0 from
`mm ref get qwen35-0.8b-vision-test`. Speculation, when enabled, uses three maximum
draft tokens and four recurrent rollback cells. These tests use no adapters.
Their existing suite selector is already part of the normal CI gate; absent
model variables produce explicit fixture skips. Step 7 expands provider-level,
active-neighbor, LoRA and lifecycle coverage; step 8 measures latency.

The tests assert actual decoded prefix counts, record contents, destination
selection, state preservation and cache statistics. The earlier sequence-transfer
fixture separately compares against cold logits with matched decode boundaries.
No universal byte-identical GPU output or restore-latency claim is made.

## Assertion-level falsification

Each mutation built successfully with `mm run --lock gpu -- ./build.sh`.
The isolated selector and owning suite then ran under the same break. Source
bytes were restored and compared exactly after each of the six injected breaks.
The final zero-cap regression was test-first against the faulty continuation
classification, before its one-line correction. The first six owning-suite runs
contained 15 tests; adding that regression made the final suite 16 tests.
No schema, constant or reference-only tests require a non-falsifiable exception.

```text
test:        SlotSessionStateTest.AutomaticDisplacementRestoresAndCachePromptFalseBypasses
break:       src/arbiterAI/slotEngine.cpp:566
             "        if(m_sessionCache&&m_sessionCache->snapshot().capBytes>0)\n            saveSession(slot, *m_sessionCache, m_sessionScope);" -> "        if(false)\n            saveSession(slot, *m_sessionCache, m_sessionScope);"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.AutomaticDisplacementRestoresAndCachePromptFalseBypasses --gtest_output=xml:/mm/task/step4/start-admission-isolated.xml
failed with:
  /app/tests/slotSessionStateTests.cpp:421
  Expected: (m_cache.snapshot().retainedBytes) > (0u), actual: 0 vs 0
  /app/tests/slotSessionStateTests.cpp:426
  Expected equality of these values:
    runPrompt(a)
      Which is: 0
    static_cast<int>(a.size())-1
      Which is: 124
  /app/tests/slotSessionStateTests.cpp:427
  Expected equality of these values:
    m_cache.snapshot().hits
      Which is: 0
    1u
      Which is: 1
  /app/tests/slotSessionStateTests.cpp:430
  Expected equality of these values:
    m_cache.snapshot().hits
      Which is: 0
    1u
      Which is: 1
suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step4/start-admission-suite.xml
also failed: SlotSessionStateTest.AutomaticFailedBestCandidateRetriesShorterState
```

```text
test:        SlotSessionStateTest.AutomaticPartialResidentReuseAdmitsOriginalBeforeTruncation
break:       src/arbiterAI/slotEngine.cpp:494
             "            saveSession(*resident, *m_sessionCache, m_sessionScope);" -> "            // mutation: omit admission before resident truncation"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.AutomaticPartialResidentReuseAdmitsOriginalBeforeTruncation --gtest_output=xml:/mm/task/step4/partial-admission-isolated.xml
failed with:
  /app/tests/slotSessionStateTests.cpp:450
  Expected equality of these values:
    runPrompt(a)
      Which is: 112
    static_cast<int>(a.size())-1
      Which is: 124
  /app/tests/slotSessionStateTests.cpp:451
  Expected equality of these values:
    m_cache.snapshot().hits
      Which is: 0
    1u
      Which is: 1
suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step4/partial-admission-suite.xml
also failed: SlotSessionStateTest.AutomaticCachedContinuationBeatsResidentDecoyAndChangesSequence, SlotSessionStateTest.AutomaticFailedBestCandidateRetriesShorterState
```

```text
test:        SlotSessionStateTest.AutomaticCachedContinuationBeatsResidentDecoyAndChangesSequence
break:       src/arbiterAI/slotEngine.cpp:492
             "        if(resident&&static_cast<size_t>(residentCells)>=incoming.cells())" -> "        if(resident)"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.AutomaticCachedContinuationBeatsResidentDecoyAndChangesSequence --gtest_output=xml:/mm/task/step4/host-ranking-isolated.xml
failed with:
  /app/tests/slotSessionStateTests.cpp:466
  Expected equality of these values:
    runPrompt(a)
      Which is: 12
    static_cast<int>(a.size())-1
      Which is: 124
  /app/tests/slotSessionStateTests.cpp:467
  Expected equality of these values:
    m_engine->kvRecord(original)
      Which is: { 1474, 25, 19881, 419, 11457, 1140, 624, 1151, 18575, 13753, 6176, 6303, 79736, 14961, 6623, 624, 1151, 18575, 13753, 6176, 6303, 79736, 14961, 6623, 624, 1151, 18575, 13753, 6176, 6303, 79736, 14961, ... }
    b
      Which is: { 1474, 25, 19881, 419, 11457, 1140, 624, 1151, 18575, 13753, 6176, 6303, 79737, 14961, 6623, 624, 1151, 18575, 13753, 6176, 6303, 79736, 14961, 6623, 624, 1151, 18575, 13753, 6176, 6303, 79736, 14961, ... }
  /app/tests/slotSessionStateTests.cpp:475
  Expected: (destination) != (original), actual: 0 vs 0
  /app/tests/slotSessionStateTests.cpp:476
  Expected equality of these values:
    m_cache.snapshot().hits
      Which is: 0
    1u
      Which is: 1
suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step4/host-ranking-suite.xml
also failed: SlotSessionStateTest.AutomaticPartialResidentReuseAdmitsOriginalBeforeTruncation
```

```text
test:        SlotSessionStateTest.AutomaticFailedBestCandidateRetriesShorterState
break:       src/arbiterAI/slotEngine.cpp:511
             "        incoming.failed();" -> "        incoming.failed();\n        return start(destination, job, 0);"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.AutomaticFailedBestCandidateRetriesShorterState --gtest_output=xml:/mm/task/step4/failure-retry-isolated.xml
failed with:
  /app/tests/slotSessionStateTests.cpp:499
  Expected equality of these values:
    runPrompt(a)
      Which is: 0
    static_cast<int>(shorter.size())
      Which is: 104
  /app/tests/slotSessionStateTests.cpp:501
  Expected equality of these values:
    m_cache.snapshot().hits
      Which is: 0
    1u
      Which is: 1
suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step4/failure-retry-suite.xml
also failed: none
```

```text
test:        SlotSessionStateTest.AutomaticHybridRankingUsesReachableMtpAnchors
break:       src/arbiterAI/slotEngine.cpp:397
             "    if(!m_checkpointing)\n        return 0;\n    const int threshold=" -> "    if(!m_checkpointing)\n        return 0;\n    return cells; // mutation: raw prefix hides unusable resident state\n    const int threshold="
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.AutomaticHybridRankingUsesReachableMtpAnchors --gtest_output=xml:/mm/task/step4/resident-eligibility-isolated.xml
failed with:
  /app/tests/slotSessionStateTests.cpp:531
  Expected equality of these values:
    m_engine->kvRecord(source)
      Which is: { 1421, 25, 19276, 411, 11128, 1103, 13, 198, 1114, 18016, 13358, 5983, 6105, 76990, 14527, 6414, 13, 198, 1114, 18016, 13358, 5983, 6105, 76990, 14527, 6414, 13, 198, 1114, 18016, 13358, 5983, ... }
    a
      Which is: { 1421, 25, 19276, 411, 11128, 1103, 13, 198, 1114, 18016, 13358, 5983, 6105, 76990, 14527, 6414, 13, 198, 1114, 18016, 13358, 5983, 6105, 76990, 14527, 6414, 13, 198, 1114, 18016, 13358, 5983, ... }
suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step4/resident-eligibility-suite.xml
also failed: none
```

```text
test:        SlotSessionStateTest.AutomaticEmbeddingsAdmitBeforeExclusiveClear
break:       src/arbiterAI/slotEngine.cpp:1569
             "    if(m_sessionCache&&m_sessionCache->snapshot().capBytes>0)\n    {\n        for(Slot &slot:m_slots)\n            saveSession(slot, *m_sessionCache, m_sessionScope);\n    }" -> "    // mutation: omit admission before exclusive embedding clear"
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.AutomaticEmbeddingsAdmitBeforeExclusiveClear --gtest_output=xml:/mm/task/step4/embedding-admission-isolated.xml
failed with:
  /app/tests/slotSessionStateTests.cpp:547
  Expected: (m_cache.snapshot().entries) > (0u), actual: 0 vs 0
  /app/tests/slotSessionStateTests.cpp:549
  Expected equality of these values:
    runPrompt(a)
      Which is: 0
    static_cast<int>(a.size())-1
      Which is: 124
  /app/tests/slotSessionStateTests.cpp:550
  Expected equality of these values:
    m_cache.snapshot().hits
      Which is: 0
    1u
      Which is: 1
suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step4/embedding-admission-suite.xml
also failed: none
```

```text
test:        SlotSessionStateTest.ZeroCapHybridRepeatStillReusesResidentAnchor
break:       src/arbiterAI/slotEngine.cpp:529
             "if(reused>continuedLength&&reuseLength(slot, job)>=std::min(slot.recordPromptCells, promptCells-1))" -> "if(reused>continuedLength&&reused>=std::min(slot.recordPromptCells, promptCells-1))"
baseline:    Test-first against the step 4 implementation before correcting continuation classification.
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.ZeroCapHybridRepeatStillReusesResidentAnchor --gtest_output=xml:/mm/task/step4/zero-cap-baseline-isolated.xml
failed with:
  /app/tests/slotSessionStateTests.cpp:567
  Expected equality of these values:
    runPrompt(a)
      Which is: 0
    expected
      Which is: 133
suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionStateTest.*' --gtest_output=xml:/mm/task/step4/zero-cap-baseline-suite.xml
also failed: none
```

## Final verification

- `mm run --lock gpu -- ./build.sh`: passed.
- `mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SessionCache*:LlamaSequenceStateTest.*:SlotSessionStateTest.*:LlamaCheckpointTest.*:LlamaParallelSlotsTest.AFollowUpTurnReusesItsSlotsPrefix:LlamaParallelSlotsTest.CachePromptIsOnUnlessTheRequestSaysFalse:LlamaParallelSlotsTest.AReloadedModelStartsFromEmptySlots' --gtest_output=xml:/mm/task/step4/final-focused.xml`: 32 passed, 0 skipped, 0 failed (32 total).
- `mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step4/final-full.xml`: 830 passed, 159 skipped, 0 failed (989 total).

The focused run executed all seven new cases and five existing provider
regressions, together with the model-free cache and earlier state-transfer
coverage. Its 32 cases comprise 22 real-model cases and ten model-free cases.
The ordinary full gate had no model fixture variables; its skips are reported
explicitly and do not substitute for the executed focused matrix.

Raw build/test stdout, stderr, XML, mutation JSON recipes, replay scripts and
source hashes are attached to task #1102 as the step 4 evidence archive. All
mutations were restored; staged and unstaged diffs were inspected before commit.
Runtime ownership/configuration, the expanded end-to-end matrix, measurement and
final developer/server documentation remain steps 5–9.
