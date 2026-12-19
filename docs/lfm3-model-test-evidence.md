# LFM3 real-model test evidence

## Step 1: unchanged 64-token diagnosis

On 2026-12-19, task #1063 run #33122 retrieved the restored reference with
`mm ref get lfm3-1.7b-gguf`. The model path was
`/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf`.

`mm run --lock gpu -- ./build.sh` passed. The diagnostic-only change from
commit `895c023` was retained: the existing test's cap, arithmetic request,
temperature, load assertions and answer assertion were unchanged.

The existing test was run once:

```bash
LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf \
  mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter=LlamaNewArchitectureTest.Lfm3LoadsAndAnswers
```

Loading and the completion call both returned `ErrorCode::Success`. The runtime
reported that the model used the GGUF's chat template. Response diagnostics:

```text
lfm3 text: []
lfm3 reasoningContent: [The user asks: "What is 2+2? Answer with just the number." So we need to output just the number, i.e., "4". The instruction says answer with just the number. So I should respond with "4". No extra text. Ensure no punctuation or explanation. Just "4".]
lfm3 finishReason: [length]
lfm3 completion_tokens: 64
```

The existing `answer.find('4') != std::string::npos` assertion failed at
`tests/llamaProviderTests.cpp:2790`: both values were `18446744073709551615`
(`std::string::npos`). The test process exited 1.

This confirms the diagnosis gate's expected observation: reasoning is present,
neither think tag occurs in it, the final answer field is empty, and generation
ends at the token cap. A quoted `4` in reasoning does not satisfy the final-answer
assertion. No closing tag followed by a final answer was retained in reasoning,
and no runtime gap requiring a scope decision was observed in this run.

The complete stdout log is retained at
`$MM_TASK_DIR/logs/lfm3-64-token-diagnosis.stdout.log` and attached to the task.
Steps 2 and 3 (test/documentation implementation and falsification/validation)
remain pending; this measurement does not yet establish a successful generation
or an appropriate replacement cap.
