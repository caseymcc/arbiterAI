# Task 1120: request thinking control implementation decisions

Step 1 records the baseline and the intended boundaries. The public contract
and implementation are still pending in steps 2–5.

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
