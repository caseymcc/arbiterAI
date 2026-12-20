# Task 1120: request thinking control implementation decisions

Step 1 records the baseline and the intended boundaries. Steps 2 through 4
implement typed parsing, request-local budgets, capability boundaries and HTTP
preparation readiness. Step 5 documents the public contract and records full checks.

## Request state and budget

Add `CompletionRequest::enable_thinking` as `std::optional<bool>`. Only the
nested `chat_template_kwargs.enable_thinking` wire field sets it. A focused,
error-code-based parser resets the destination first, validates the container
and member without coercion, and reports the offending parameter path. Both
`from_json` and the real route use it. The route calls it before variant
loading. Other keyword names retain their current handling.

Resolve the budget once from active runtime options when preparing a request:

| Override | Configured budget | Effective budget |
| --- | --- | --- |
| omitted | any optional value | unchanged |
| false | any optional value | `0` |
| true | `0` | unset (unlimited) |
| true | positive | unchanged |
| true | unset or negative | unchanged (unlimited) |

The direct paths pass the resulting local variable to rendering and generation.
The scheduler stores it in the existing `InferenceJob::reasoningBudget` before
either text or multimodal tokenization. Generation already consumes that job
field. No load options change, runtime refresh, or model reload applies the
override.

Serialization distinguishes all three states for the existing response cache.
Keep KV prefix comparison on actual prompt tokens and the existing generation
prefix integration; a control value is not a substitute for prompt identity.

## Support boundary

Use one cheap request/model check in ArbiterAI, ChatClient, local provider entry
points, scheduler submission, and the route. Explicit overrides require provider
`llama` and normal template/session integration. Reject explicit `harmony` and
`think_tags` before dispatch or variant loading; omission retains their existing
behavior. Validate before cache lookup too, so cached responses cannot bypass
the boundary.

The loaded-template check must require positive evidence of controllable
reasoning: llama-common exposes
`common_chat_templates_support_enable_thinking`, and a thinking-enabled session
must provide a nonempty start tag and usable end tags for the existing sampler.
Require an explicit template; the ChatML fallback is not capability evidence.
The Qwen3 fixture and its open-generation-prefix variant are the initial
supported cases. Test unknown templates, including ones with no parser tags and
ones that mention the switch without usable sampler tags.

Do not infer non-reasoning from missing parser tags, a model's configured name,
or architecture alone. The bounded policy need not accept a non-reasoning
no-op: reject explicit overrides without positive control capability, including
the known Qwen2.5 non-reasoning fixture, with a useful unsupported-template
diagnostic. Test that fixture separately from unfamiliar templates, and preserve
its existing omitted-request/runtime-budget behavior. A future no-op allowance
would need its own positive identification rule.

For false, render with thinking disabled and apply budget zero to the sampler.
Preserve `generationPromptOpensReasoning()` and its deliberate thinking-enabled
rerender: structural closure tokens must reach the parser, without nesting an
empty block or exposing tags in answer content. Do not filter reasoning output
as a substitute for preventing its generation.

## Streaming preparation

The current route's two-second stage poll is insufficient: it ignores
`InvalidRequest`, and a slow tokenizer can fail after SSE headers are committed.
Add a preparation-ready publication on the job, synchronized with its existing
condition variable. Publish success only after loaded-template validation and
tokenization; publish terminal preparation errors through `finishJob`. Wait for
readiness or completion before installing the SSE provider, without an elapsed
time success condition. Preserve model-lock mapping, cancellation, shutdown
wakeups, and useful provider diagnostics.

The direct local streaming fallback also needs loaded-template preflight before
installing SSE. Reuse the local capability check rather than introducing a
remote provider interface. Preflight can load normally and probe the template's
capability without resolving or mutating the runtime budget; the direct
generation path still takes its single effective-budget snapshot. Recheck
capability against the actual rendered session before generation.

Prove the gate with an owned loopback route fixture whose preparation remains
blocked longer than two seconds before resolving to an unsupported template.
The request must return a JSON HTTP 400, with no initial SSE role delta. Cover
both scheduler and direct fallback. Keep generation and model tests under the
GPU lock; use no standalone server.

## Baseline and next work

The inherited `LlamaThinkingControlHttpTest` uses `RequestLimitsServer`,
`registerRoutes`, an owned `CompletionTestProvider`, and
`test::emptyLocalConfig()`. Its container, member, and unsupported-provider
regressions compile and fail against unchanged production code. The added
variant-load regression uses a recognized `:Q8_0` suffix on the owned cloud
model: ModelRuntime tracks that normal variant load without requiring weights,
making premature loading observable.

Run each regression alone and then `LlamaThinkingControlHttpTest.*` on the same
baseline. Record assertion failures in task comments. These tests intentionally
remain red until steps 2 and 4 implement their behavior.

The model reference was obtained with `mm ref get qwen-gguf-reasoning-test`.
Future runs must get it again before using its files. It contains
`Qwen3-0.6B-Q8_0.gguf` for `THINK_MODEL_PATH` and
`qwen2.5-1.5b-instruct-q4_k_m.gguf` for `NOTHINK_MODEL_PATH`.
No model inference evidence is claimed by step 1.

## Step 3 implementation and evidence

`completionReasoningBudget` implements the precedence table without changing
runtime options. Direct completion and both direct streaming overloads pass
their resolved value through text or multimodal rendering and generation;
scheduled jobs snapshot it before tokenization and retain it for generation.
The existing open-generation-prefix rerender and token-based KV comparison
remain in use.

Explicit overrides require both llama-common's template thinking switch and
usable reasoning sampler tags. Unknown templates and the known non-reasoning
Qwen2.5 fixture reject explicit overrides. Cache hits in ArbiterAI (single and
batch completion) and ChatClient validate the loaded template before returning
a cached response; otherwise an entry created with a supported template could
bypass the boundary after an intentional template replacement.

Real Qwen3 regressions cover configured zero, positive 32 and unlimited budgets,
alternating false/true/omitted overrides, both direct streaming overloads,
interleaved scheduled completion/streaming, rendered-prefix differences, stable
runtime options and engine identity. A separate open-prefix fixture verifies
structural closure without a nested block. The Qwen3.5 multimodal regression
exercises the same paths with a real projector and checks the budget contract
without adding a visual-quality benchmark.

Each new regression has an individual assertion failure and a second enclosing
suite run against missing behavior or a narrow mutation, recorded in task
comments 49586 and 49589 and the preceding step 3 findings. No behavior mutation
is retained. Issue #1121 records an existing late closing-tag leak after a
positive reasoning cap; the matrix retains strict no-tag checks for
thinking-off and unlimited cases and verifies the positive cap independently.

Final verification used `./build.sh` and the debug test binary directly.
The focused CPU/real-route suite passed 108 tests; the GPU-locked
`LlamaReasoningBudgetTest.*:LlamaOpenBlockBudgetTest.*:LlamaChatTemplateTest.*`
suite passed all 19 tests with both reasoning and non-reasoning model paths
set. A separate GPU-locked
`LlamaVisionColourTest.RequestThinkingBudgetIsSharedByMultimodalRenderingAndSampling`
run passed with the Qwen3.5 model/projector reference. None of these runs
skipped a test. Logs and exact commands are recorded on task #1120 under
`/mm/task/step3-final/`. The required full test binary remains for step 5.

## Step 4 HTTP readiness

The route uses the shared provider/format boundary before requested-variant
loading. Explicit cloud, Harmony and think_tags overrides receive HTTP 400
with the existing `invalid_request_error` envelope and nested parameter path.
Omission, empty kwargs and unrelated kwargs retain their existing handling.

`InferenceJob::prepared`, protected by its completion mutex, publishes successful
loaded-template validation and tokenization before accelerator dispatch.
`finishJob` already publishes terminal errors and wakes the same condition
variable. Both JSON and SSE routes wait for preparation or completion before
installing a chunked response. Their timed condition-variable wakeups only check
client disconnects; elapsed time never authorizes an unprepared response.
Model-lock responses retain their existing 409 envelope.

The direct local fallback calls `Llama::validateThinkingRequest` before response
headers. This capability probe renders independently of the configured budget;
the actual generation still takes its single request-local budget snapshot.
Preparation errors preserve provider details, and thinking-control diagnostics
name `chat_template_kwargs.enable_thinking`.

Owned loopback fixtures exercise actual routes, including a real model load
delayed by 2300 milliseconds before an unknown template is rejected. All four
direct/scheduled JSON/SSE combinations must return JSON HTTP 400, without a
role delta, and omitted requests still work. A separate Qwen2.5 fixture tests
the known non-reasoning case. The Qwen3 HTTP matrix alternates false, true and
omitted requests under unlimited and zero defaults, verifies final 391 and
no leaked tags, and checks actual generated-token counts and stable runtime
options/engine identity. The direct string-stream fallback's token count comes
from its inference log; its callback exposes final content only.

The new rejection tests failed on the compiling unchanged route individually
and in their enclosing suites. The Qwen3 matrix failed when a two-line route
mutation dropped explicit true before dispatch: runtime zero then generated
12 tokens with empty reasoning instead of the expected reasoning-on answer.
The same mutated enclosing suite measured the other failing test; the delayed
unknown-template test stayed green. The route was restored byte-for-byte.
Task comments contain exact commands, baseline/mutation lines, assertions and
measured other failures. Logs are under `/mm/task/step4-*`.

Final step 4 verification passed `./build.sh`, 135 focused CPU/route tests and
five GPU-locked real-model tests, with zero skips. The model run includes the
three HTTP regressions plus the existing response-cache capability and
open-generation-prefix tests. Normal Qwen3 off/on requests used 12/811 actual
generated tokens; the open-prefix off fixture used 14 structural/final-answer
tokens. The required full binary and public docs remain step 5.

## Step 5: public contract and full verification

`docs/server.md` and `docs/developer.md` document the nested JSON extension,
optional C++ field, strict validation, complete budget precedence, conservative
support/error policy, preparation readiness, request isolation and cache/KV
behavior. No production code or tests changed in step 5; the individual assertion
failures and enclosing-suite falsification runs for all retained regressions
are recorded in the preceding task findings.

Final build command `./build.sh` passed (existing GNU-stack linker warnings).
The 135-test affected CPU/real-route selection recorded in the step 5 task
finding passed with no failures or skips.

References were obtained again through `mm ref get qwen-gguf-reasoning-test`
and `mm ref get qwen35-0.8b-vision-test`. Full verification command:

```bash
mm run --lock gpu -- env \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  QWEN35_VL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests
```

Result: 1,084 tests from 143 suites ran in 632,741 ms; 1,008 passed, 76 skipped,
zero failed, exit 0. All task-specific reasoning, HTTP JSON/SSE, request-local
budget, cache, open-prefix and multimodal regressions ran and passed. The skips
require other model/adapter/draft fixtures, opt-in performance benchmarks,
live Hugging Face access or an external server; they are not claimed as inference
evidence. The full skip list and logs are attached to the final task finding
(`step5-full.log`, `step5-full.stderr`); no unrelated failures occurred.

Staged and unstaged diffs were inspected, `git diff --check` passed, and only
documentation changed in this final step. No test mutation remains.
