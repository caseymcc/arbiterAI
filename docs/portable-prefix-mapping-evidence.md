# Portable prefix mapping: step 3 verification

Read [the mapping contract](portable-prefix-mapping.md) for the implementation
and its conservative support matrix. This step prepares verified endpoints and
carries them to slots. It adds no full-state snapshots or portable restoration.
No latency/speedup claim is made.

Every new test has an observed assertion-level failure under a narrow production
mutation, run alone and with its owning suite. No non-falsifiable exception is
needed. Builds use `mm run --lock gpu -- ./build.sh` directly in the project
container. CPU template tests use the normal test binary; every model job takes
its own `gpu` lease. Mutation sources are restored byte-for-byte from saved copies
in `finally` blocks; the evidence archive records equal before/restored SHA-256
values. No mutation is committed.

Both references are obtained with `mm ref get` in this run. The two endpoint
delivery tests load Qwen2.5-1.5B-Instruct Q4_K_M attention and Qwen3.5-0.8B Q8_0
hybrid using CPU target
layers, four threads, one slot, context 1024, batch/microbatch 256/64, f16 KV,
no flash attention or KV offload, speculation disabled and periodic partial
checkpoints disabled. Both normal and `think_tags` rendering modes execute.
They use actual template rendering, sanitization, whole-prompt tokenization and
prefill through the library completion, scheduler and streaming paths. The test
backend callback only observes metadata and returns zero: the engine still
calls the real `llama_process` decode. `max_tokens=0` isolates prefill and avoids
claiming sampled-output or portable-state correctness from this preparation test.
The separate Harmony case uses the attention vocabulary to exercise the override's
unsupported-boundary report and unchanged tokens; it does not claim Harmony state
portability. These model cases run without skips. Host: localworker-native,
AMD Ryzen AI MAX+ 395 / Radeon 8060S, Linux project container, 2026-12-20.

## Per-test falsification

The exact commands below write XML under `/mm/task/step3`; create that directory
when replaying outside the orchestrator. All isolated failures are assertion
failures after successful build/fixture setup, with no collection/import failures
or missing-model skips. Apply only the named edit before its build and runs,
then restore it exactly. Owning-suite failures are read from each suite's XML.

```text
test: ChatFormatCheckpointTest.AuditedSourcesMapSystemHintsToolsAndGroupedResults
break: src/arbiterAI/chatFormat.cpp:145
  bool initialSystem=systemEnd>0&&i==systemEnd-1;
  -> bool initialSystem=false;
build: mm run --lock gpu -- ./build.sh
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatFormatCheckpointTest.AuditedSourcesMapSystemHintsToolsAndGroupedResults --gtest_output=xml:/mm/task/step3/automatic-isolated-0.xml
failed with:
/app/tests/chatFormatTests.cpp:100
Expected equality of these values:
  unmarked->checkpoints().endpoints.size()
    Which is: 0
  1u
    Which is: 1
[]
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ChatFormat*' --gtest_output=xml:/mm/task/step3/automatic-suite.xml
suite result: 51 tests, 3 failed, 0 skipped
also failed: ChatFormatCheckpointTest.UnsupportedSourcesAndAmbiguousFieldsReportSkips, ChatFormatCheckpointTest.TerminalMarksIgnoreGenerationHeadersAndBecomeInternalLater
```

```text
test: ChatFormatCheckpointTest.UnsupportedSourcesAndAmbiguousFieldsReportSkips
break: src/arbiterAI/chatFormat.cpp:167
  return text.find("<|im_start|>")!=std::string::npos
              ||text.find("<|im_end|>")!=std::string::npos;
  -> return false&&(text.find("<|im_start|>")!=std::string::npos
              ||text.find("<|im_end|>")!=std::string::npos);
build: mm run --lock gpu -- ./build.sh
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatFormatCheckpointTest.UnsupportedSourcesAndAmbiguousFieldsReportSkips --gtest_output=xml:/mm/task/step3/ambiguity-isolated-0.xml
failed with:
/app/tests/chatFormatTests.cpp:189
Expected: (session->checkpoints().skipped[0].find("ambiguous")) != (std::string::npos), actual: 18446744073709551615 vs 18446744073709551615
messages[0]: checkpoint skipped: rendered system prologue does not match audited structure

/app/tests/chatFormatTests.cpp:189
Expected: (session->checkpoints().skipped[0].find("ambiguous")) != (std::string::npos), actual: 18446744073709551615 vs 18446744073709551615
messages[0]: checkpoint skipped: rendered message order does not match audited structure

/app/tests/chatFormatTests.cpp:187
Value of: session->checkpoints().endpoints.empty()
  Actual: false
Expected: true

/app/tests/chatFormatTests.cpp:188
Expected equality of these values:
  session->checkpoints().skipped.size()
    Which is: 0
  1u
    Which is: 1
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ChatFormat*' --gtest_output=xml:/mm/task/step3/ambiguity-suite.xml
suite result: 51 tests, 1 failed, 0 skipped
also failed: none
```

```text
test: ChatFormatCheckpointTest.TerminalMarksIgnoreGenerationHeadersAndBecomeInternalLater
break: src/arbiterAI/chatFormat.cpp:143
  for(size_t i=0; i+1<inputs.messages.size(); ++i)
  -> for(size_t i=0; i<inputs.messages.size(); ++i)
build: mm run --lock gpu -- ./build.sh
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatFormatCheckpointTest.TerminalMarksIgnoreGenerationHeadersAndBecomeInternalLater --gtest_output=xml:/mm/task/step3/terminal-isolated-0.xml
failed with:
/app/tests/chatFormatTests.cpp:207
Value of: terminal->checkpoints().endpoints.empty()
  Actual: false
Expected: true

/app/tests/chatFormatTests.cpp:207
Value of: terminal->checkpoints().endpoints.empty()
  Actual: false
Expected: true
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ChatFormat*' --gtest_output=xml:/mm/task/step3/terminal-suite.xml
suite result: 51 tests, 2 failed, 0 skipped
also failed: ChatFormatCheckpointTest.AuditedSourcesMapSystemHintsToolsAndGroupedResults
```

```text
test: ChatFormatCheckpointTest.TokenResolutionRejectsMergesAndCountsAutomaticTokens
break: src/arbiterAI/chatFormat.cpp:288
  ||end==ends.end()||*end!=endpoint.offset||tokens>=pieces.size()
  -> ||end==ends.end()||tokens>=pieces.size()
build: mm run --lock gpu -- ./build.sh
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatFormatCheckpointTest.TokenResolutionRejectsMergesAndCountsAutomaticTokens --gtest_output=xml:/mm/task/step3/token-merge-isolated-0.xml
failed with:
/app/tests/chatFormatTests.cpp:248
Value of: skipped.endpoints.empty()
  Actual: false
Expected: true

/app/tests/chatFormatTests.cpp:249
Expected equality of these values:
  skipped.skipped.size()
    Which is: 0
  2u
    Which is: 2
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ChatFormat*' --gtest_output=xml:/mm/task/step3/token-merge-suite.xml
suite result: 51 tests, 1 failed, 0 skipped
also failed: none
```

```text
test: LlamaPortableMappingTest.AttentionEndpointsReachLibraryAndSchedulerSlots
break: src/arbiterAI/inferenceScheduler.cpp:669
  deltaCallback, abortCheck, job->multimodal.valid()?&job->multimodal:nullptr, generation,
          &job->promptCheckpoints);
  -> deltaCallback, abortCheck, job->multimodal.valid()?&job->multimodal:nullptr, generation,
          nullptr);
build: mm run --lock gpu -- ./build.sh
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaPortableMappingTest.AttentionEndpointsReachLibraryAndSchedulerSlots --gtest_output=xml:/mm/task/step3/scheduler-isolated-0.xml
failed with:
/app/tests/llamaProviderTests.cpp:5824
Expected equality of these values:
  observed[0].endpoints.size()
    Which is: 0
  2u
    Which is: 2

/app/tests/llamaProviderTests.cpp:5838
Expected: expectDelivered() doesn't generate new fatal failures in the current thread.
  Actual: it does.
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaPortableMappingTest.*' --gtest_output=xml:/mm/task/step3/scheduler-suite.xml
suite result: 3 tests, 2 failed, 0 skipped
also failed: LlamaPortableMappingTest.HybridEndpointsReachLibraryAndSchedulerSlots
```

```text
test: LlamaPortableMappingTest.HybridEndpointsReachLibraryAndSchedulerSlots
break: src/arbiterAI/inferenceScheduler.cpp:669
  deltaCallback, abortCheck, job->multimodal.valid()?&job->multimodal:nullptr, generation,
          &job->promptCheckpoints);
  -> deltaCallback, abortCheck, job->multimodal.valid()?&job->multimodal:nullptr, generation,
          nullptr);
build: mm run --lock gpu -- ./build.sh
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaPortableMappingTest.HybridEndpointsReachLibraryAndSchedulerSlots --gtest_output=xml:/mm/task/step3/scheduler-isolated-1.xml
failed with:
/app/tests/llamaProviderTests.cpp:5824
Expected equality of these values:
  observed[0].endpoints.size()
    Which is: 0
  2u
    Which is: 2

/app/tests/llamaProviderTests.cpp:5838
Expected: expectDelivered() doesn't generate new fatal failures in the current thread.
  Actual: it does.
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaPortableMappingTest.*' --gtest_output=xml:/mm/task/step3/scheduler-suite.xml
suite result: 3 tests, 2 failed, 0 skipped
also failed: LlamaPortableMappingTest.AttentionEndpointsReachLibraryAndSchedulerSlots
```

```text
test: LlamaPortableMappingTest.HarmonyReportsUnsupportedHintsWithoutChangingTokens
break: src/arbiterAI/providers/llama.cpp:935
  if(request.messages[i].cacheCheckpoint||(systemEnd>0&&i==systemEnd-1))
  -> if(false&&(request.messages[i].cacheCheckpoint||(systemEnd>0&&i==systemEnd-1)))
build: mm run --lock gpu -- ./build.sh
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaPortableMappingTest.HarmonyReportsUnsupportedHintsWithoutChangingTokens --gtest_output=xml:/mm/task/step3/harmony-isolated-0.xml
failed with:
/app/tests/llamaProviderTests.cpp:5898
Expected equality of these values:
  plan.skipped.size()
    Which is: 0
  2u
    Which is: 2
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaPortableMappingTest.*' --gtest_output=xml:/mm/task/step3/harmony-suite.xml
suite result: 3 tests, 1 failed, 0 skipped
also failed: none
```

## Restored verification

The final restored `./build.sh` passed under its own GPU lock. The fixture-enabled
affected suites passed **54 tests, zero skips/failures**, including all three new
model cases. The ordinary gate, with no model fixture variables, passed **950
tests**, skipped **245** optional/model cases and had **zero failures**. The one
disabled step 1 provider acceptance regression remains pending capture/restore.
Those ordinary skips are not counted as model-integration evidence.

Exact final commands (each command takes and releases its own lock):

```sh
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ChatFormat*:LlamaPortableMappingTest.*' --gtest_output=xml:/mm/task/step3/restored-affected.xml
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step3/restored-ordinary.xml
```

All six mutation source hashes still match their saved pre-mutation values after
the final runs. Staged and unstaged diffs were inspected; no mutation remains.
Raw commands, build logs, isolated/owning-suite logs and XML, exact source backups,
mutation edits, restoration hashes and environment are retained in the step 3
task evidence archive. CI's existing host-cache selector includes both new
mapping suites; model fixtures remain optional there, as for the existing state
contract tests. Portable capture/restore, speculative integration and benchmarks
remain subsequent ordered steps.
