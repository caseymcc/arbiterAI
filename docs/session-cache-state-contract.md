# Host sequence-state contract: task #1102, step 1

`tests/llamaSequenceStateTests.cpp` is an executable spike against the existing
llama.cpp b12977 port (version 12977, port-version 1). It runs inside
`arbiterai_tests`; CMake and the ordinary CI workflow include it. Model-backed
cases skip explicitly when their fixture environment variables are absent.
There are no production cache changes in this step.

## Reproduce

Inside the project container:

```bash
mm ref get qwen-gguf-reasoning-test
mm ref get qwen35-0.8b-vision-test
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- env \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSequenceStateTest.*' \
  --gtest_output=xml:/mm/task/sequence-state.xml
```

These cases deliberately use CPU execution: zero GPU layers, KQV/operation
offload disabled, four inference/batch threads, flash attention disabled, default
f16 KV, context 2048, four sequence IDs, batch 256, microbatch 64, recurrent
rollback depth zero. No adapters, speculative decoding, MTP context or separate
draft model are enabled. The hybrid fixture uses the target layers of the MTP
GGUF. Draft/drafter transfer belongs to a later implementation step.

## Observed contract

The fixture tokenizes an original and a divergent rendered text, computes their
actual shared token prefix, and saves an anchor eight tokens before that prefix
ends. It decodes the original through the end of its record and saves the full
sequence with `LLAMA_STATE_SEQ_FLAGS_NONE`. Both snapshots are host vectors;
neither uses `ON_DEVICE`.

It clears source sequence 0 and replaces it with unrelated text, then restores
the completed sequence to previously empty sequence 2. It decodes one suffix
token for fresh logits and compares against cold prefill in sequence 3.
Sequence 0 and resident neighbor sequence 1 retain their positions.

For divergence, it restores the completed state to sequence 2 again, then the
partial anchor (`PARTIAL_ONLY`), trims to the anchor, and prefills the changed
suffix. Anchor position bounds and resulting logits match a cold reference.
The hybrid final state alone rejects truncation to the anchor. The neighbor's
previously saved partial checkpoint also restores and resumes correctly after
all these operations; its logits match cold prefill.

Cold references use the same decode boundaries as the restored paths. The
first exploratory run used different boundaries and the quantized attention
model produced maximum logit differences of 0.832058 and 1.106601. Matching
boundaries removed those differences without changing serialization. This
fixture does not require universally identical GPU-generated text.

Observed on 2026-12-19, localworker-native, with both fixtures actually executed:

| Target model | Completed tokens | Shared tokens | Anchor tokens | Full host blob bytes | Partial anchor bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Qwen2.5-1.5B-Instruct Q4_K_M | 51 | 32 | 24 | 1,463,600 | 8 |
| Qwen3.5-0.8B Q8_0 hybrid | 55 | 35 | 27 | 20,879,272 | 20,201,932 |

Continuation, divergent rollback and neighbor comparisons all reported maximum
logit error `0.000000` (six decimal places); the assertion permits less than
0.002. These blob sizes are observations for this configuration, not per-token
sizing constants or total cache-memory measurements. In particular, recurrent
anchors can be substantial. This is a correctness spike, not a latency benchmark.

The transfer recipe relies on the full snapshot supplying retained attention
KV before partial anchor restoration. Partial anchor blobs alone are not
displaced-session snapshots. Eligibility must retain the anchor's token count
and position bounds. No new stable message-boundary checkpoint policy is
introduced here.

## Assertion-level falsification

Each mutation below was applied alone, built with
`mm run --lock gpu -- ./build.sh`, run in isolation and then over its owning
suite. The fixture file was restored from an exact saved copy between mutations
and compared byte-for-byte afterward. The edits change calls to the pinned
library; they do not modify the dependency or replace assertions. No
non-falsifiable schema/constant/reference tests were added.

```text
test: LlamaSequenceStateTest.AttentionTransfersFullStateAndRollbackToAnotherSequence
break: tests/llamaSequenceStateTests.cpp:153
       completed=save(0, LLAMA_STATE_SEQ_FLAGS_NONE)
       -> completed=save(0, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY)
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSequenceStateTest.AttentionTransfersFullStateAndRollbackToAnotherSequence' --gtest_output=xml:/mm/task/step1-mutation-full-isolated.xml
failed with: restore assertion at line 120 expected state.size() = 8, got 0.
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSequenceStateTest.*' --gtest_output=xml:/mm/task/step1-mutation-full-suite.xml
also failed: LlamaSequenceStateTest.HybridTransfersFullStateAndRollbackToAnotherSequence
             Same restore assertion: expected 20201932, got 0.
```

```text
test: LlamaSequenceStateTest.HybridTransfersFullStateAndRollbackToAnotherSequence
break: tests/llamaSequenceStateTests.cpp:191
       omit ASSERT_NO_FATAL_FAILURE(restore(2, anchorState, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY));
command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSequenceStateTest.HybridTransfersFullStateAndRollbackToAnotherSequence' --gtest_output=xml:/mm/task/step1-mutation-anchor-isolated.xml
failed with: line 192 expected llama_memory_seq_rm(memory, 2, anchor, -1) true, got false.
suite command: mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSequenceStateTest.*' --gtest_output=xml:/mm/task/step1-mutation-anchor-suite.xml
also failed: none; the attention test passed under this same break.
```

Full output and XML were retained under `$MM_TASK_DIR` with the `step1-` prefix.
After restoring both mutations, `./build.sh` passed and the focused command
above passed both tests with no skips. The ordinary gate,
`mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step1-final-all.xml`,
finished with 820 passed, 144 skipped and zero failures (964 tests). That gate
had no model fixture variables set, so its skips include both new cases; the
separate focused run is their real-model execution evidence.
