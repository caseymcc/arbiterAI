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
This diagnosis alone does not establish a successful generation or an appropriate
replacement cap.

## Step 2: successful generation and regression coverage

Task #1063 run #33124 retrieved `lfm3-1.7b-gguf` again and used the same
`LFM3_MODEL_PATH` shown above. After a successful
`mm run --lock gpu -- ./build.sh`, the thinking-answer test was run with a
temporary diagnostic `max_tokens=1024`, temperature 0 and unset reasoning budget:

```bash
LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf \
  mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter=LlamaNewArchitectureTest.Lfm3LoadsAndAnswers
```

The test passed using the real GGUF template. The response was:

```text
text: [4]
reasoningContent: [The user asks: "What is 2+2? Answer with just the number." So we need to output just the number, i.e., "4". The instruction says answer with just the number. So I should respond with "4". No extra text. Ensure no punctuation or explanation. Just "4".]
finishReason: [stop]
completion_tokens: 66
reasoning_tokens: 64
```

`reasoning_tokens` is measured with the existing fixture's `tokenCount` helper on
`response.reasoningContent`, using the loaded model's vocabulary. Twice the
measured reasoning count is 128; applying the required minimum gives the fixed
test cap of **256 tokens**. No production token accounting or headroom changed.
The complete diagnostic stdout is task attachment 4108 and
`$MM_TASK_DIR/logs/lfm3-1024-token-diagnostic.stdout.log`.

The independent `Lfm3Loads` test retains the load assertion and `LoadErrorDetail`
diagnostic. Both answer tests assert their own load, successful completion,
`finishReason == "stop"`, `4` in the final text and no think tags in that text.
The thinking test requires nonempty reasoning; the budget-zero test requires
empty reasoning and checks the actual loaded template's generation prompt for
an empty closed think block, allowing whitespace, and no open reasoning block.
Both use the explicit 2+2 request and scoped response diagnostics. No model or
template was added or replaced.

### Final-cap suite: budget-zero correctness failure

The final-cap build passed:

```bash
mm run --lock gpu -- ./build.sh
```

The following suite run exited 1:

```bash
LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf \
  mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaNewArchitectureTest.*'
```

`Lfm3Loads` passed independently, and `Lfm3LoadsAndAnswers` passed at the final
256-token cap with the same 64 reasoning / 66 completion token measurement.
`Lfm3AnswersWithoutThinking` loaded successfully with
`runtime_options={"reasoning_budget":0}`. Its real-template prompt checks passed:
the generation prompt contained a closed empty think block with no open
reasoning block. Completion succeeded, but the final-answer assertion failed:

```text
/app/tests/llamaProviderTests.cpp:2843: Failure
Expected: (response.text.find('4')) != (std::string::npos),
actual: 18446744073709551615 vs 18446744073709551615
Google Test trace:
/app/tests/llamaProviderTests.cpp:2837: text: [2]
reasoningContent: []
finishReason: [stop]
completion_tokens: 1
```

The finish-reason, tag-absence and empty-reasoning assertions passed. The request
was exactly `What is 2+2? Answer with just the number.` at temperature 0, with the
real GGUF template. This observation establishes a wrong final answer in the
budget-zero path; it does not identify whether the cause is model behavior or a
runtime defect. Full stdout is task attachment 4110 and
`$MM_TASK_DIR/logs/lfm3-step2-suite.stdout.log`.

Work stopped for scope agreement at this failure. On 2026-12-19, the user
answered: "Scope a separate investigation, retaining the failing regression".
Task **#1111**, "Investigate LFM3 budget-zero arithmetic failure with the real
GGUF template", was filed in triage with the reproduction command, observations,
evidence attachment IDs and acceptance criteria for distinguishing model
behavior from a runtime defect. No cause or production fix is assumed.

Step 2's test and documentation implementation is complete under that decision.
The failing regression remains unchanged; no runtime repair, disabled test or
weakened expectation was introduced. The configured LFM3 suite is still known
to fail the budget-zero final-answer assertion, so the original green-suite
acceptance criterion has **not** been met.

Deliberate behavior mutations and the full validation matrix remain step 3;
they have not been performed. That step must report the existing budget-zero
failure separately from failures induced by mutations, preserve the regression,
and restore every temporary production edit. Qwen references and suites,
skip-path checks and the whole test binary have not yet been run. This scope
handoff changed only this evidence document and did not repeat the model runs.
