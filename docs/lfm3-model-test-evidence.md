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

The following step records deliberate mutations separately from this known
baseline failure. The scope handoff itself changed only this evidence document
and did not repeat the model runs.

## Step 3: falsification and restored validation

Run #33533 retrieved both references with `mm ref get lfm3-1.7b-gguf`
and `mm ref get qwen-gguf-reasoning-test`. All builds used
`mm run --lock gpu -- ./build.sh`; each model run held its own GPU lock.
Logs named below live under `$MM_TASK_DIR/logs`.

### Thinking response mutation

```text
test: LlamaNewArchitectureTest.Lfm3LoadsAndAnswers
break: src/arbiterAI/chatFormat.cpp:326
       result.reasoningContent=message.reasoning_content;
       -> omit the assignment
command: LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaNewArchitectureTest.Lfm3LoadsAndAnswers
failed with: tests/llamaProviderTests.cpp:2805
             EXPECT_FALSE(response.reasoningContent.empty()), actual true
             text=[4], reasoningContent=[], finishReason=[stop], completion_tokens=66
also failed: LlamaNewArchitectureTest.Lfm3AnswersWithoutThinking,
             at :2843 with text=[2], reasoningContent=[], finishReason=[stop],
             completion_tokens=1 (the existing baseline failure, #1111)
suite command: LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaNewArchitectureTest.*'
```

Both commands exited 1 after reaching the intended assertions; `Lfm3Loads`
passed in the suite. Logs: `step3-thinking-mutation-single.stdout.log`
(attachment 4134) and `step3-thinking-mutation-suite.stdout.log` (attachment 4135).
The mutation had been left by interrupted run #33523 and saved automatically
by the worker in commit `f5fd16b`. Run #33533 restored `chatFormat.cpp` byte for
byte from pre-mutation commit `32f8379` (verified with `cmp`) and committed
the restoration as `4641f83`. The final source must contain the assignment.

### Independent load check: upstream-behavior exception

`LlamaNewArchitectureTest.Lfm3Loads` pins upstream llama.cpp's support for
`general.architecture=lfm3`, which b9204 rejected. The in-repository load
path calls `llama_model_load_from_file` at `src/arbiterAI/modelRuntime.cpp:2842`;
architecture dispatch and LFM3 tensor construction live in the external
llama.cpp dependency. There is no LFM3-specific loading branch in this wrapper
to remove or flip. Rejecting the test model by its fixture name or path would
test an artificial failure rather than architecture support; a general loader
failure would be too broad. This test uses the task's permitted upstream
behavior exception, with no claimed deliberate-break result. Its independently
selectable load assertion and `LoadErrorDetail` diagnostic remain intact.

### Budget-zero renderer mutation

```text
test: LlamaNewArchitectureTest.Lfm3AnswersWithoutThinking
break: src/arbiterAI/providers/llama.cpp:868
       inputs.enableThinking=reasoningBudget.value_or(-1)!=0;
       -> inputs.enableThinking=true;
command: LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaNewArchitectureTest.Lfm3AnswersWithoutThinking
failed with: tests/llamaProviderTests.cpp:2830, empty closed-block regex:
             actual false, expected true
             :2832 generationPromptOpensReasoning(): actual true, expected false
             generationPrompt=[<|im_start|>assistant\n<think>]
             :2843 also retains the baseline wrong-answer failure, text=[2],
             reasoningContent=[], finishReason=[stop], completion_tokens=2
also failed: none (both Lfm3Loads and Lfm3LoadsAndAnswers passed)
suite command: LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaNewArchitectureTest.*'
```

Both commands exited 1. Logs: `step3-budget-zero-mutation-single.stdout.log`
(attachment 4136) and `step3-budget-zero-mutation-suite.stdout.log` (attachment
4137). `llama.cpp` was restored byte for byte from its pre-mutation copy,
verified with `cmp` and a zero production diff against `32f8379`.

This mutation falsifies the prompt checks, but not the empty-reasoning check:
the independent budget sampler still closes reasoning immediately. A separate
split-response mutation below exercises that assertion instead of claiming
the renderer mutation made it fail.

### Budget-zero empty-reasoning mutation

```text
test: LlamaNewArchitectureTest.Lfm3AnswersWithoutThinking
break: src/arbiterAI/chatFormat.cpp:326
       result.reasoningContent=message.reasoning_content;
       -> result.reasoningContent=message.reasoning_content.empty()?message.content:message.reasoning_content;
command: LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaNewArchitectureTest.Lfm3AnswersWithoutThinking
failed with: tests/llamaProviderTests.cpp:2846
             EXPECT_TRUE(response.reasoningContent.empty()), actual false
             text=[2], reasoningContent=[2], finishReason=[stop], completion_tokens=1
             :2843 also retains the baseline wrong-answer failure
also failed: none (both Lfm3Loads and Lfm3LoadsAndAnswers passed)
suite command: LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaNewArchitectureTest.*'
```

Both commands exited 1. The real-template prompt assertions passed, isolating
the additional failure to the final-only reply being incorrectly copied into
reasoning. Logs: `step3-empty-reasoning-mutation-single.stdout.log` (attachment
4139) and `step3-empty-reasoning-mutation-suite.stdout.log` (attachment 4140).
`chatFormat.cpp` was again restored from its pre-mutation copy. Both production
files matched their originals with `cmp`; `git diff 32f8379 -- src/arbiterAI`
was empty before the restored build.

### Restored validation

`mm run --lock gpu -- ./build.sh` passed after all source restorations
(`step3-restored-build.stdout.log`).

```bash
LFM3_MODEL_PATH=/refs/lfm3-1.7b-gguf/LFM3-1.7B-Q4_K_M.gguf \
  mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaNewArchitectureTest.*'
```

The configured suite exited 1: `Lfm3Loads` and `Lfm3LoadsAndAnswers` passed.
The thinking response again had text `4`, 64 reasoning tokens, 66 completion
tokens and finish reason `stop`. `Lfm3AnswersWithoutThinking` failed only
the known `response.text.find('4')` assertion at :2843: text `[2]`, reasoning
`[]`, finish reason `stop`, one completion token. Its prompt checks passed.
No mutation-induced failure remained. Log:
`step3-restored-lfm3-suite.stdout.log` (attachment 4141). The user-approved
retained regression means the original configured-suite green criterion
remains unmet; investigation #1111 owns that open question.

Both skip-path commands exited 0 with all three LFM3 tests skipped:

```bash
env -u LFM3_MODEL_PATH mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaNewArchitectureTest.*'
LFM3_MODEL_PATH=/mm/task/nonexistent-lfm3.gguf \
  mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaNewArchitectureTest.*'
```

Logs: `step3-lfm3-unset.stdout.log` (attachment 4142) and
`step3-lfm3-missing.stdout.log` (attachment 4143). The missing-file path did
not exist; the independent load test appeared among the three skipped cases
in each run.

The reference-backed reasoning/template validation used:

```bash
THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='ChatFormatTest.*:LlamaReasoningBudgetTest.*:LlamaOpenBlockBudgetTest.*:LlamaChatTemplateTest.*'
```

All **60 tests passed**, exit 0 (46 chat-format, 6 reasoning-budget, 3
open-block-budget and 5 real-model chat-template tests). The template compiler
errors printed by the deliberately invalid-template cases were expected;
those tests passed. Log: `step3-qwen-reasoning-template.stdout.log`
(attachment 4144).

The normal whole-binary validation used the restored source and no LFM3/Qwen
environment configuration:

```bash
env -u LFM3_MODEL_PATH -u THINK_MODEL_PATH -u NOTHINK_MODEL_PATH \
  mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests
```

It exited **0**: **775 passed, 136 skipped**, 911 tests across 122 suites.
The three LFM3 tests were among the expected model-dependent skips; the
configured LFM3 and Qwen runs above provide their separate real-model evidence.
Log: `step3-normal-full-suite.stdout.log` (attachment 4145).

Final verification: both mutated production files match their original copies,
the production diff against `32f8379` is empty, `git diff --check` passes, and
no deliberate break is present in the final source or index. The only remaining
failure is the explicitly retained budget-zero correct-answer regression; this
task makes no claim that #1111 has been diagnosed or fixed.

## Separate investigation (#1111)

The retained budget-zero arithmetic failure was reproduced independently of
arbiter-ai with the same GGUF and real template. Complete prompt/token capture,
controlled sampler/backend comparisons, supported diagnosis and its limits are
recorded in [the investigation report](lfm3-budget-zero-investigation.md).
#1111 does not change these tests or introduce a production fix; the correct-answer
assertion remains intact.
