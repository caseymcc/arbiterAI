# Portable prefix regression evidence: task #1106 step 8

This run adds five tests. Every one has an observed assertion-level failure in isolation and in its owning suite. There are no non-falsifiable test exceptions. Raw stdout/stderr, XML, exact argv, mutation patches, source copies and restoration hashes are in the attached step-8 archive. The coverage map is [portable-prefix-regression-matrix.md](portable-prefix-regression-matrix.md).

## Environment and commands

Executed on 2026-12-20 in the project container on localworker-native, AMD Ryzen AI MAX+ 395 / Radeon 8060S, pinned llama.cpp b12977. Each build and inference job independently held `mm run --lock gpu`. These are correctness runs; their durations establish no latency improvement.

Retrieve these references in every run: `qwen-gguf-reasoning-test`, `qwen35-0.8b-vision-test`, `stories15m-moe`, `stories15m-moe-shakespeare-lora-restored`. Build with `mm run --lock gpu -- ./build.sh`. Commands below use the existing `./build/linux_x64_debug/arbiterai_tests` binary directly. The archive contains executable replay scripts and exact environment assignments.

The engine fixtures use CPU target weights, four threads, context 2048 over four sequences, batch/ubatch 256/64, f16 target KV, target KV/operation offload and flash attention disabled. The new provider matrix uses context 1024, one slot, four threads, batch/ubatch 256/64, zero GPU weight layers, no KV offload, flash attention off and default operation-offload behavior (Vulkan buffers occur in its logs). Both disable periodic rollback checkpoints. Shared caps are 512 MiB for engine fixtures and 128 MiB for provider fixtures. Existing speculative integration tests use their own documented runtime defaults.

The initial exploratory run was deliberately SIGTERM-cancelled after finding an incorrect test oracle: attention can truncate a complete snapshot to a matching token prefix before its saved endpoint. The corrected attention expectation permits that safe reuse; hybrid still requires an exact saved boundary. Shared lifetime hit counters were also made relative to their pre-request value. `baseline-new` is not falsification or passing-suite evidence. `baseline-corrected` passed all five new cases without skips. Later telemetry labels preserve warm/cold counts separately and failures stop the n-gram loop early.

## Per-test assertion failures

```text
test: SlotSessionPortableFallbackTest.HybridSeparateDraftFallbackRestoresPortableTargetBoundary
break: src/arbiterAI/slotEngine.cpp:1319
return context.size==0&&drafter.size==0; -> return entry.captureReason==SessionCache::CaptureReason::CompletedSession&&context.size==0&&drafter.size==0;
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionPortableFallbackTest.HybridSeparateDraftFallbackRestoresPortableTargetBoundary --gtest_output=xml:/mm/task/step8/fallback-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:1970
Expected equality of these values:
  cached
    Which is: 0
  65
unsupported hybrid proposer uses a complete target-only boundary

suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionPortableFallbackTest.*' --gtest_output=xml:/mm/task/step8/fallback-suite.xml
also failed: SlotSessionPortableFallbackTest.HybridNgramFallbackRestoresPortableTargetBoundary
source SHA256 restored exactly: a47e99486e403ff23bf940bc9579f3f2d28e67c2bc5de5a65f45cded1a4dfe65
```

```text
test: SlotSessionPortableFallbackTest.HybridNgramFallbackRestoresPortableTargetBoundary
break: src/arbiterAI/slotEngine.cpp:1319
return context.size==0&&drafter.size==0; -> return entry.captureReason==SessionCache::CaptureReason::CompletedSession&&context.size==0&&drafter.size==0;
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionPortableFallbackTest.HybridNgramFallbackRestoresPortableTargetBoundary --gtest_output=xml:/mm/task/step8/fallback-isolated-1.xml
failed with: /app/tests/slotSessionStateTests.cpp:1970
Expected equality of these values:
  cached
    Which is: 0
  65
unsupported hybrid proposer uses a complete target-only boundary

suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionPortableFallbackTest.*' --gtest_output=xml:/mm/task/step8/fallback-suite.xml
also failed: SlotSessionPortableFallbackTest.HybridSeparateDraftFallbackRestoresPortableTargetBoundary
source SHA256 restored exactly: a47e99486e403ff23bf940bc9579f3f2d28e67c2bc5de5a65f45cded1a4dfe65
```

```text
test: LlamaPortableRegressionTest.AttentionRenderedChangesBoundReuseAfterSourceOverwrite
break: src/arbiterAI/sessionCache.cpp:166
while(common<upperBound&&entry.m_tokens[common]==prompt[common]) -> while(common<upperBound&&(entry.captureReason!=CaptureReason::CompletedSession||entry.m_tokens[common]==prompt[common]))
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaPortableRegressionTest.AttentionRenderedChangesBoundReuseAfterSourceOverwrite --gtest_output=xml:/mm/task/step8/tokens-isolated-0.xml
failed with: /app/tests/llamaProviderTests.cpp:6219
Expected equality of these values:
  job.cachedCells
    Which is: 169
  reuse?static_cast<int>(expected):0
    Which is: 155
only actually usable matching rendered tokens can restore
Google Test trace:
/app/tests/llamaProviderTests.cpp:6161: 1

suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaPortableRegressionTest.*' --gtest_output=xml:/mm/task/step8/tokens-suite.xml
also failed: LlamaPortableRegressionTest.HybridRenderedChangesBoundReuseAfterSourceOverwrite
source SHA256 restored exactly: d3db2623cd5c881341cefff4fde54f297d4c584271d4a2841dd201e9fe69b162
```

```text
test: LlamaPortableRegressionTest.HybridRenderedChangesBoundReuseAfterSourceOverwrite
break: src/arbiterAI/sessionCache.cpp:166
while(common<upperBound&&entry.m_tokens[common]==prompt[common]) -> while(common<upperBound&&(entry.captureReason!=CaptureReason::CompletedSession||entry.m_tokens[common]==prompt[common]))
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaPortableRegressionTest.HybridRenderedChangesBoundReuseAfterSourceOverwrite --gtest_output=xml:/mm/task/step8/tokens-isolated-1.xml
failed with: /app/tests/llamaProviderTests.cpp:6219
Expected equality of these values:
  job.cachedCells
    Which is: 288
  reuse?static_cast<int>(expected):0
    Which is: 270
only actually usable matching rendered tokens can restore
Google Test trace:
/app/tests/llamaProviderTests.cpp:6161: 1

suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaPortableRegressionTest.*' --gtest_output=xml:/mm/task/step8/tokens-suite.xml
also failed: LlamaPortableRegressionTest.AttentionRenderedChangesBoundReuseAfterSourceOverwrite
source SHA256 restored exactly: d3db2623cd5c881341cefff4fde54f297d4c584271d4a2841dd201e9fe69b162
```

```text
test: SlotSessionNgramTest.EveryNgramProposerExecutesAfterPortableRestoreAndMatchesCold
break: src/arbiterAI/slotEngine.cpp:1761
if(nMax<=0)
            continue;
        slot.draftAttempted=true; -> if(nMax<=0||slot.job->cachedCells>0)
            continue;
        slot.draftAttempted=true;
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionNgramTest.EveryNgramProposerExecutesAfterPortableRestoreAndMatchesCold --gtest_output=xml:/mm/task/step8/ngram-isolated-0.xml
failed with: /app/tests/slotSessionStateTests.cpp:2032
Expected: (job.draftTokens) > (0), actual: 0 vs 0
restored/reset ngram proposer must execute
Google Test trace:
/app/tests/slotSessionStateTests.cpp:1991: ngram_simple

suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionNgramTest.*' --gtest_output=xml:/mm/task/step8/ngram-suite.xml
also failed: none
source SHA256 restored exactly: a47e99486e403ff23bf940bc9579f3f2d28e67c2bc5de5a65f45cded1a4dfe65
```

## Restored verification

```text
mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SlotSessionPortableFallbackTest.*:SlotSessionNgramTest.*:LlamaPortableRegressionTest.*' --gtest_output=xml:/mm/task/step8/baseline-corrected.xml
result: 5 passed / 0 skipped / 0 failed (5 total)
```

```text
mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf DRAFT_TARGET_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MOE_MODEL_PATH=/refs/stories15m-moe/stories15M_MOE-Q8_0.gguf MOE_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SessionCacheTest.*:SessionCacheWorkspaceTest.*:ServerSessionCacheTest.*:LlamaSequenceStateTest.*:SlotSession*Test.*:ModelRuntimeTest.SessionCache*:LlamaRuntimeSessionCacheTest.*:ChatFormatCheckpointTest.*:LlamaPortableMappingTest.*:LlamaPortableRegressionTest.*-SlotSessionStateTest.FailedTargetDraftAndAnchorRestoreClearOnlyIdleDestination:SlotSessionPublicationTest.*:SlotSessionParallelTest.*:SlotSessionRollbackTest.*SlidingWindow*' --gtest_output=xml:/mm/task/step8/final-matrix.xml
result: 92 passed / 0 skipped / 0 failed (92 total)
```

```text
mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf DRAFT_TARGET_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf MOE_MODEL_PATH=/refs/stories15m-moe/stories15M_MOE-Q8_0.gguf MOE_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaSpeculativeTest.EachNgramTypeWritesWhatTheModelWritesAlone:LlamaSpeculativeTest.ADraftModelWritesWhatTheModelWritesAlone:LlamaSpeculativeTest.MtpWritesWhatTheModelWritesAlone --gtest_output=xml:/mm/task/step8/final-existing-speculation.xml
result: 3 passed / 0 skipped / 0 failed (3 total)
```

```text
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=MessageCheckpointTest.*:ArbiterAITest.CheckpointLimitRejectsBeforeCacheAndProviderDispatch:ChatClientCheckpointTest.*:ChatRequestTest.CheckpointHintsReachProviderInBothModes:ChatRequestTest.InvalidCheckpointMetadataRefusesBeforeVariantLoadingOrSse:HttpClientTest.OpenAIForwardsExplicitCheckpointHintsInBothModes:InferenceSchedulerTest.CheckpointLimitRejectsBeforeTokenizationInBothModes:LlamaCheckpointMetadataTest.*:LocalChatCompletionUsageTest.*' --gtest_output=xml:/mm/task/step8/final-metadata.xml
result: 16 passed / 0 skipped / 0 failed (16 total)
```

```text
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=*' --gtest_output=xml:/mm/task/step8/ordinary.xml
result: 951 passed / 277 skipped / 0 failed (1228 total)
```

The model-enabled selector explicitly excludes the two inherited private-start cases (#1124), the legacy parallel oracle suite (#1135), and optional sliding-window cases. No omitted model case is counted as passing. The ordinary full binary has no model fixture assignments; its optional skips are not integration evidence. The new portable parallel and failure suites supply queued, registered worker-path coverage for the required behaviors.

The optional distinct 1.7B draft-target reference could not be retrieved from the store (master-mind #1045). The existing separate-draft integration test instead loads the retrieved Qwen3-0.6B weights as both named target and named draft models in separate contexts. This tests public loading/generation and speculative verification; no distinct 1.7B/0.6B result is claimed.

## Positive speculative execution

The new n-gram case restores a 10-token complete initial-system boundary into sequence 1 after source sequence 0 is cleared and overwritten. It generates 64 greedy tokens with each proposer, then clears resident state and performs the cold control with the same proposer. Every warm/cold output sequence matches; proposal counts need not match. Final XML properties:

| Mode | Warm proposed | Warm accepted | Cold proposed | Cold accepted |
| --- | ---: | ---: | ---: | ---: |
| ngram_simple | 55 | 14 | 55 | 14 |
| ngram_map_k | 41 | 13 | 41 | 13 |
| ngram_map_k4v | 41 | 13 | 41 | 13 |
| ngram_mod | 29 | 1 | 63 | 35 |
| ngram_cache | 67 | 44 | 67 | 44 |

Separate-draft and MTP portable parallel cases also assert positive proposals after restore; exact target/draft/drafter state and matched-split logits are checked by the boundary suite. Unsupported hybrid separate-draft and n-gram configurations explicitly disable the proposer, capture no draft/drafter blob, restore the complete target boundary, and match cold first-token sampling.

The restored build and matrix complete step 8 only. Quiet first-save/TTFT measurements and final public API documentation/review remain steps 9 and 10.
