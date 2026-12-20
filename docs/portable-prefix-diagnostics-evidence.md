# Portable prefix diagnostics: verification

Task #1106, step 7 only. The implementation and counter/timing scope are in
[portable-prefix-diagnostics.md](portable-prefix-diagnostics.md). No latency or
speedup claim is made. Step 8 completes the whole-task regression matrix;
step 9 supplies quiet end-to-end measurements.

Executed on 2026-12-20 in the project container on localworker-native, AMD Ryzen
AI MAX+ 395 / Radeon 8060S. Both references were fetched again in this run with
`mm ref get qwen-gguf-reasoning-test` and `mm ref get qwen35-0.8b-vision-test`.
Every build and model job has its own `gpu` lease. Model-free focused suites
run directly; the ordinary full binary also holds the lease. No quiet benchmark
was run. Commands use `./build.sh` and `./build/linux_x64_debug/arbiterai_tests`
directly inside the container.

The diagnostic engine fixtures use CPU target weights, four threads, context
2048 with four sequences, batch/microbatch 256/64, f16 KV, no target operation/KV
offload or flash attention, no periodic partial checkpoints and one shared
512 MiB allowance. Attention is Qwen2.5-1.5B-Instruct Q4_K_M; hybrid is
Qwen3.5-0.8B Q8_0. The library/HTTP case uses the hybrid, one slot/context1024,
128 MiB allowance and the audited Simple ChatML template. The runtime loader
retains its default swa_full=true (the direct fixture sets false). It requests zero
generated tokens to isolate accounting; it is not sampled-output evidence.
The affected boundary suite additionally executes complete separate-draft,
MTP and n-gram state capture with its established settings. Draft backends
retain their existing Vulkan defaults; these are not all CPU-only operations.
Positive elapsed-time assertions check instrumentation, without a performance
ratio or timing ceiling.

## Per-test assertion falsification

All five added/changed tests have observed assertion-level failures, alone and
with their owning suites, under narrow reversible production mutations.
There are no non-falsifiable exceptions. The cancellation fixtures synchronize
with the worker after cancellation so confirmation cannot race the assertions.
The first baseline preceded that synchronization-only addition; all mutations
and final runs use the synchronized test. No assertion was weakened.

```text
test: LlamaRuntimeSessionCacheTest.PortableBoundaryUsageAndDiagnosticsReachLibraryAndHttp
mutation: scheduler-reuse
break: src/arbiterAI/inferenceScheduler.cpp:745
  '    job->cachedPromptTokens=generation.cachedCells;' -> '    job->cachedPromptTokens=0;'
build: mm run --lock gpu -- ./build.sh
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaRuntimeSessionCacheTest.PortableBoundaryUsageAndDiagnosticsReachLibraryAndHttp --gtest_output=xml:/mm/task/step7/scheduler-reuse-isolated-0.xml
expected: named behavior assertion fails (exit 1), not build/fixture setup
failed with:
/app/tests/llamaProviderTests.cpp:6084
Expected equality of these values:
  warm["timings"]["cache_n"]
    Which is: 0
  endpoint
    Which is: 29
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaRuntimeSessionCacheTest.*' --gtest_output=xml:/mm/task/step7/scheduler-reuse-suite.xml
suite result: {'tests': '7', 'failures': '2', 'disabled': '0', 'errors': '0', 'time': '52.13', 'timestamp': '2026-12-20T20:26:49.099', 'name': 'AllTests'}
also failed: LlamaRuntimeSessionCacheTest.LibraryAndHttpReportOnlyActuallyRestoredPromptCells
mutation: source-log
break: src/arbiterAI/slotEngine.cpp:584
  'captureSource(incoming.entry()->captureReason), incoming.entry()->sourceSlot,' -> 'captureSource(incoming.entry()->captureReason), -1,'
build: mm run --lock gpu -- ./build.sh
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaRuntimeSessionCacheTest.PortableBoundaryUsageAndDiagnosticsReachLibraryAndHttp --gtest_output=xml:/mm/task/step7/source-log-isolated-0.xml
expected: named behavior assertion fails (exit 1), not build/fixture setup
failed with:
/app/tests/llamaProviderTests.cpp:6045
Expected: (logs.text().find("restored host message_end from slot 0 snapshot endpoint " +std::to_string(endpoint)+" at "+std::to_string(endpoint)+" cells on slot 0")) != (std::string::npos), actual: 18446744073709551615 vs 18446744073709551615
[llama] starting inference for model 'reasoning-nothink-test'
[llama] cache_prompt: reusing 29 of 44 prompt tokens from KV cache on slot 0
[llama] cache_prompt: restored host message_end from slot -1 snapshot endpoint 29 at 29 cells on slot 0 (20559148 payload bytes)
[llama] inference complete: prompt=44 tokens (998.8ms), gen=0 tokens (0.0ms), total=998.8ms
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaRuntimeSessionCacheTest.*' --gtest_output=xml:/mm/task/step7/source-log-suite.xml
suite result: {'tests': '7', 'failures': '1', 'disabled': '0', 'errors': '0', 'time': '51.275', 'timestamp': '2026-12-20T20:31:42.694', 'name': 'AllTests'}
also failed: none
```

```text
test: ServerSessionCacheTest.SerializesSnapshotCountersAndOperationTimes
mutation: http-fields
break: src/server/sessionCacheConfig.cpp:63
  '{"boundary_ms", snapshot.boundaryMs}' -> '{"boundary_ms", snapshot.saveMs}'
build: mm run --lock gpu -- ./build.sh
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerSessionCacheTest.SerializesSnapshotCountersAndOperationTimes --gtest_output=xml:/mm/task/step7/http-fields-isolated-0.xml
expected: named behavior assertion fails (exit 1), not build/fixture setup
failed with:
/app/tests/serverSessionCacheTests.cpp:120
Expected equality of these values:
  sessionCacheToJson(snapshot)
    Which is: {"boundary_ms":1.25,"boundary_stops":117,"cap_bytes":101,"entries":105,"evictions":108,"hits":106,"misses":107,"peak_owned_bytes":18446744073709551615,"portable_saves":112,"reserved_bytes":103,"restore_attempts":116,"restore_failures":110,"restore_ms":2.5,"restored_bytes":114,"retained_bytes":102,"save_attempts":115,"save_failures":109,"save_ms":1.25,"saved_bytes":113,"saves":111}
  expected
    Which is: {"boundary_ms":3.75,"boundary_stops":117,"cap_bytes":101,"entries":105,"evictions":108,"hits":106,"misses":107,"peak_owned_bytes":18446744073709551615,"portable_saves":112,"reserved_bytes":103,"restore_attempts":116,"restore_failures":110,"restore_ms":2.5,"restored_bytes":114,"retained_bytes":102,"save_attempts":115,"save_failures":109,"save_ms":1.25,"saved_bytes":113,"saves":111}
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ServerSessionCacheTest.*' --gtest_output=xml:/mm/task/step7/http-fields-suite.xml
suite result: {'tests': '7', 'failures': '1', 'disabled': '0', 'errors': '0', 'time': '0.324', 'timestamp': '2026-12-20T20:13:31.108', 'name': 'AllTests'}
also failed: none
```

```text
test: SessionCacheTest.DiagnosticsCountOnlyPublishedSnapshotsAndConfirmedRestores
mutation: publication
break: src/arbiterAI/sessionCache.cpp:318
  '            ++m_impl->stats.saves;' -> '            // Mutation: omit committed snapshot counter.'
build: mm run --lock gpu -- ./build.sh
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SessionCacheTest.DiagnosticsCountOnlyPublishedSnapshotsAndConfirmedRestores --gtest_output=xml:/mm/task/step7/publication-isolated-0.xml
expected: named behavior assertion fails (exit 1), not build/fixture setup
failed with:
/app/tests/sessionCacheTests.cpp:123
Expected equality of these values:
  cache.snapshot().saves
    Which is: 0
  1u
    Which is: 1
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SessionCacheTest.*' --gtest_output=xml:/mm/task/step7/publication-suite.xml
suite result: {'tests': '9', 'failures': '1', 'disabled': '0', 'errors': '0', 'time': '0.001', 'timestamp': '2026-12-20T20:12:01.444', 'name': 'AllTests'}
also failed: none
```

```text
test: SlotSessionDiagnosticsTest.AttentionCountsCopiesBoundaryStopsDedupAndCancelledAdmission
mutation: cancel-confirmation
break: src/arbiterAI/slotEngine.cpp:580
  '            if(started)\n' -> '            if(true)\n'
build: mm run --lock gpu -- ./build.sh
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionDiagnosticsTest.AttentionCountsCopiesBoundaryStopsDedupAndCancelledAdmission --gtest_output=xml:/mm/task/step7/cancel-confirmation-isolated-0.xml
expected: named behavior assertion fails (exit 1), not build/fixture setup
failed with:
/app/tests/slotSessionStateTests.cpp:2019
Expected equality of these values:
  m_cache.snapshot().hits
    Which is: 2
  beforeCancel.hits
    Which is: 1
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionDiagnosticsTest.*' --gtest_output=xml:/mm/task/step7/cancel-confirmation-suite.xml
suite result: {'tests': '2', 'failures': '2', 'disabled': '0', 'errors': '0', 'time': '37.832', 'timestamp': '2026-12-20T20:23:56.482', 'name': 'AllTests'}
also failed: SlotSessionDiagnosticsTest.HybridCountsCopiesBoundaryStopsDedupAndCancelledAdmission
mutation: restore-timing
break: src/arbiterAI/slotEngine.cpp:1264
  '    CacheOperationTimer timer(&cache, SessionCache::Operation::Restore);' -> '    // Mutation: omit restoration timing.'
build: mm run --lock gpu -- ./build.sh
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionDiagnosticsTest.AttentionCountsCopiesBoundaryStopsDedupAndCancelledAdmission --gtest_output=xml:/mm/task/step7/restore-timing-isolated-0.xml
expected: named behavior assertion fails (exit 1), not build/fixture setup
failed with:
/app/tests/slotSessionStateTests.cpp:1987
Expected equality of these values:
  restored.restoreAttempts
    Which is: 0
  1u
    Which is: 1
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionDiagnosticsTest.*' --gtest_output=xml:/mm/task/step7/restore-timing-suite.xml
suite result: {'tests': '2', 'failures': '2', 'disabled': '0', 'errors': '0', 'time': '39.333', 'timestamp': '2026-12-20T20:18:12.066', 'name': 'AllTests'}
also failed: SlotSessionDiagnosticsTest.HybridCountsCopiesBoundaryStopsDedupAndCancelledAdmission
```

```text
test: SlotSessionDiagnosticsTest.HybridCountsCopiesBoundaryStopsDedupAndCancelledAdmission
mutation: cancel-confirmation
break: src/arbiterAI/slotEngine.cpp:580
  '            if(started)\n' -> '            if(true)\n'
build: mm run --lock gpu -- ./build.sh
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionDiagnosticsTest.HybridCountsCopiesBoundaryStopsDedupAndCancelledAdmission --gtest_output=xml:/mm/task/step7/cancel-confirmation-isolated-1.xml
expected: named behavior assertion fails (exit 1), not build/fixture setup
failed with:
/app/tests/slotSessionStateTests.cpp:2019
Expected equality of these values:
  m_cache.snapshot().hits
    Which is: 2
  beforeCancel.hits
    Which is: 1
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionDiagnosticsTest.*' --gtest_output=xml:/mm/task/step7/cancel-confirmation-suite.xml
suite result: {'tests': '2', 'failures': '2', 'disabled': '0', 'errors': '0', 'time': '37.832', 'timestamp': '2026-12-20T20:23:56.482', 'name': 'AllTests'}
also failed: SlotSessionDiagnosticsTest.AttentionCountsCopiesBoundaryStopsDedupAndCancelledAdmission
mutation: restore-timing
break: src/arbiterAI/slotEngine.cpp:1264
  '    CacheOperationTimer timer(&cache, SessionCache::Operation::Restore);' -> '    // Mutation: omit restoration timing.'
build: mm run --lock gpu -- ./build.sh
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionDiagnosticsTest.HybridCountsCopiesBoundaryStopsDedupAndCancelledAdmission --gtest_output=xml:/mm/task/step7/restore-timing-isolated-1.xml
expected: named behavior assertion fails (exit 1), not build/fixture setup
failed with:
/app/tests/slotSessionStateTests.cpp:1987
Expected equality of these values:
  restored.restoreAttempts
    Which is: 0
  1u
    Which is: 1
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionDiagnosticsTest.*' --gtest_output=xml:/mm/task/step7/restore-timing-suite.xml
suite result: {'tests': '2', 'failures': '2', 'disabled': '0', 'errors': '0', 'time': '39.333', 'timestamp': '2026-12-20T20:18:12.066', 'name': 'AllTests'}
also failed: SlotSessionDiagnosticsTest.AttentionCountsCopiesBoundaryStopsDedupAndCancelledAdmission
```

All six mutations were restored byte-for-byte from saved originals. The
evidence contains the originals, narrow `.mutation.patch` files, replay recipes
and SHA-256 restoration checks. No mutation is committed.

## Restored verification

The initial locked build passed. Baseline cache/workspace/server suites passed
17/17, the new engine diagnostics passed 2/2, and the hybrid library/HTTP case
passed 1/1 without skips. The earlier queued restored-build request was withdrawn
before execution; its cancellation records remain in the archive. This run
retrieved both references again and completed a fresh restored build and gates.

After restoring the last mutation, the locked build passed. Staged and unstaged
diffs were inspected before committing. The existing CI selectors already
collect these tests, so no build/CI wiring was added.

```text
command: mm run --lock gpu -- ./build.sh
result: exit 0
```

```text
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SessionCacheTest.*:SessionCacheWorkspaceTest.*:ServerSessionCacheTest.*:SlotSessionDiagnosticsTest.*:SlotSessionBoundaryTest.*:SlotSessionSelectionTest.*:SlotSessionRecoveryTest.*:LlamaRuntimeSessionCacheTest.*' --gtest_output=xml:/mm/task/step7/final-affected.xml
result: 39 passed, 0 skipped, 0 failed (39 tests)
```

```text
command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LocalChatCompletionUsageTest.*' --gtest_output=xml:/mm/task/step7/final-usage.xml
result: 6 passed, 0 skipped, 0 failed (6 tests)
```

```text
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=*' --gtest_output=xml:/mm/task/step7/ordinary.xml
result: 951 passed, 272 skipped, 0 failed (1223 tests)
```

The model-enabled affected suite has zero skips. It does not select the two
inherited private-start fixtures tracked by #1124 or the legacy neighbor oracle
#1135. Neither is changed or claimed as integration evidence. The ordinary gate
has no model fixture variables; optional-model skips are not model evidence.
The full task matrix, positive n-gram proposals and benchmark work remain later
steps. Raw stdout/stderr, XML, exact argv and replay scripts are attached to the
task in `portable-prefix-step7-evidence.tar.gz`. To reproduce inside this
container, retrieve both named references and run the commands above. The
archive scripts assume `/mm/task/step7`; create that directory when replaying
outside the orchestrator.
