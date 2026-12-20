# Portable prefix diagnostics: falsification evidence

**Step 7 remains open.** Implementation and all five test falsifications are
complete. The initial locked build and baseline passed, but the final restored
build and green gates have not run. After more than seven minutes queued for
GPU behind other work, the build request was deliberately withdrawn under the
mastermind bounded-wait procedure. The task is requeued for the GPU, not marked
complete. The existing test executable still contains the final source-log
mutation; **build restored source before running any positive gate**.

Task #1106, step 7 only. The implementation and counter/timing scope are in
[portable-prefix-diagnostics.md](portable-prefix-diagnostics.md). No latency or
speedup claim is made. Step 8 completes the whole-task regression matrix;
step 9 supplies quiet end-to-end measurements.

Executed on 2026-12-20 in the project container on localworker-native, AMD Ryzen
AI MAX+ 395 / Radeon 8060S. Both references were fetched again in this run with
`mm ref get qwen-gguf-reasoning-test` and `mm ref get qwen35-0.8b-vision-test`.
Every build and model job has its own `gpu` lease. Model-free focused suites
run directly; the pending ordinary gate will also hold the lease. No quiet benchmark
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
The pending affected boundary suite also selects complete separate-draft,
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
use the synchronized test; pending gates will too. No assertion was weakened.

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

All six mutations are restored byte-for-byte. The current production files
match their saved pre-mutation SHA-256 values; the evidence archive contains
`verification.json`, originals, recipes and narrow replay patches. No mutation
is committed.

## Baseline and pending restored gates

Initial `mm run --lock gpu -- ./build.sh` passed. The baseline model-free
cache/workspace/server suites passed 17/17. The new attention and hybrid engine
diagnostic cases passed 2/2, and the hybrid marked-guidelines library/HTTP case
passed 1/1, all without skips. The baseline preceded the synchronization-only
cancellation barrier; every mutation run uses the final synchronized test.

The final build request never executed (`restored-build.out` was empty). It was
intentionally cancelled while queued; the driver then exited with its expected
error for the withdrawn command. This is neither a build failure nor a green
build result. `restored-build-cancellation.json` records the signal and reason.
The final affected model suite, HTTP usage suite and ordinary gate remain
pending. Do not tick step 7 until these pass on restored source.

Next run: fetch both references again, rebuild, then run the archive scripts:

```bash
mm ref get qwen-gguf-reasoning-test
mm ref get qwen35-0.8b-vision-test
mm run --lock gpu -- ./build.sh
python3 /mm/task/step7/final.py
```

`final.py` runs the existing test binary with the affected cache, boundary,
selection, recovery and runtime suites under a GPU lease, the model-free HTTP
usage suite, and the ordinary full binary under a GPU lease without model
fixture variables. It does not select the inherited private-start fixtures
#1124 or legacy neighbor oracle #1135 for model-enabled execution. Its model
suites must have zero skips. Those exclusions are explicit, not a claim that
a complete model-enabled whole binary passed. All five complete-state capture
configurations are selected by the affected boundary suite.

After the green gates, run `make-evidence.py` to replace this pending-status
document with final commands/results, inspect staged/unstaged diffs, commit the
verification update and tick step 7. No new test/CI wiring is needed: the new
class matches the existing `SlotSession*Test.*` CI selector. Steps 8–10 have
not started; whole-task matrix completion, quiet benchmarks and final public
docs/review remain open.

Unrelated queue-state evidence was added to orchestrator issue #1118. One
earlier same-run waiter observation resolved normally after 183 seconds; no
permanent deadlock was established and no other run was interrupted. Worker
version/release were unavailable (`worker: {}`).
