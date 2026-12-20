# Portable prompt-prefix checkpoints: task #1106, step 1

This records step 1's prerequisite/mapping audit and exact-boundary state spike.
The attention and hybrid tests exercise the pinned full-state API; a deliberately
pending provider regression demonstrates the missing production behavior.
Steps 2–10 implement and validate the feature. Portable message-prefix reuse
is not available yet.

## Merged prerequisite

The inspected baseline is `26a4fcf`. Read alongside this report:

- [Full host sequence-state contract](session-cache-state-contract.md).
- [Merged implementation and evidence](session-cache-review.md).
- [Serializer, speculative state and workspace contract](session-cache-plumbing.md).
- [Real-model integration matrix](session-cache-matrix.md).

`SessionCache` owns immutable generation-scoped entries, token-verified lookup,
ordered adapter identity/scales, full target/draft/drafter blobs, optional
partial rollback anchors, pins, reservations and a single runtime byte allowance.
`findBest` caps matches at incoming prompt length minus one for fresh logits.
The eligibility callback selects actually reachable state, rather than just
returning a common-prefix length. Slot assignment compares eligible idle resident
state with eligible host entries, pins an incoming candidate before outgoing
admission, and retires failed restores before retrying.

`saveSession` currently rejects active slots and requires a completed text record.
Its full state is the state at the end of that record. Its optional partial anchors
still need the full entry's retained attention KV. `restoreSession` clears only
the destination sequence, restores target and compatible speculative state, checks
positions/synchronization, and publishes bookkeeping only after success.
An arbitrary earlier hybrid message endpoint is unavailable unless state was
saved at that endpoint. Periodic resident rollback checkpoints remain useful and
must remain separate from portable full-state boundary entries.

The complete speculative helpers are `sessionSizes`, `saveSession` and
`loadSession`, distinct from partial `saveState`/checkpoint helpers.
MTP includes its carry-over row; separate draft includes full draft sequence
state. N-gram proposal state is rebuilt by the next generation's `begin`.
The existing tests explicitly distinguish supported execution from target-only
fallback on hybrid targets. None of this alone proves that a new prefill-boundary
capture is synchronized: capture must run after successful target decode and
speculative processing, at exactly the same confirmed token count.

## Mapping decision

The installed b12977 `llama-common/chat.h` exposes:

- `common_chat_prompt_part { text, is_input }`: input provenance without a
  message index or an end-of-message event.
- `common_chat_msg_delimiters::split`: role-based token spans, without original
  message indices. Consecutive tool results may share one rendered user turn.
- `common_chat_session::generation_prompt`: a rendered generation suffix,
  which does not make a final-message mark nonterminal.

These interfaces do **not** prove arbitrary message-to-token correspondence.
Jinja can reorder, repeat, omit, trim or merge messages; tools may be emitted in
a system prologue outside message content. A truncated-message render matching
a prefix is useful corroboration only after a template's behavior is verified.
It is not a general proof of the endpoint.

Implement conservative template support, based on audited source equality or a
restricted, verified template structure. Do not recognize a template from a
marker substring or parser format alone. For supported sources:

1. Use the same sanitized messages, selected tools, rendering options and actual
   rendered prompt as generation. Audit emitted message order and any synthetic
   system/tool prologue or grouped tool turns. Account for assistant reasoning
   whose rendering depends on later user messages.
2. Validate the mapping against the actual full rendering. Delimiter scanning
   needs verified source semantics and must reject ambiguous delimiter material
   from tool definitions, reasoning, tool-call fields or other inputs. Existing
   sanitization strips control strings from message content/text parts only;
   do not assume it sanitizes every rendered field.
3. Map the byte endpoint through the actual whole-prompt tokens. Require an
   exact token boundary; reject a byte endpoint inside a token. Account explicitly
   for auto-added vocabulary tokens and non-round-tripping tokenizers. Do not
   infer token positions from byte lengths or independently tokenized messages.
4. Filter final **message indices** before endpoint planning. An assistant
   generation header after the final message never makes its mark eligible.
   Coalesce verified coincident endpoints, and require `0 < N < promptTokens`.

Unsupported templates, ambiguous source mappings, unsupported message forms and
non-exact token endpoints must yield an explicit skip/report, not a guessed
position or changed prompt. The first non-system/user message is never marked
automatically. The initial system block and explicit metadata share the same
mapping/capture machinery. A system-only request has no nonterminal system mark.

The spike audits the actual model fixtures' simple system/user paths. Their
`tokenizer.chat_template` values were read from the reference GGUF metadata:

| Fixture | Source bytes | SHA-256 of template bytes |
| --- | ---: | --- |
| Qwen2.5-1.5B-Instruct Q4_K_M | 2509 | `d5495a1e5db0611132a97e46a65dbb64a642a499421228b9c8b93229097fa9a4` |
| Qwen3.5-0.8B Q8_0 | 7755 | `273d8e0e683b885071fb17e08d71e5f2a5ddfb5309756181681de4f5a1822d80` |

The attention template places tools after initial system content; the hybrid
template places tools before trimmed initial system content. Both group adjacent
tool results into one user turn. The hybrid rejects additional system messages
and chooses assistant reasoning rendering using the last user index. These
differences prohibit treating every ChatML-looking source identically.
Tool/grouped-message mappings and production template recognition remain step 3
work; the simple two-message spike does not establish them.

`api_format: harmony` bypasses `ChatFormat` and uses
`Llama::formatHarmonyPrompt`. It collects **all** system messages into a
developer prologue, emits tools there, then emits non-system messages; an
assistant tool-call message may become several rendered turns. Its mapping
must be recorded at its own append sites, with explicit unsupported handling
where the requested message order has no corresponding endpoint.
`api_format: think_tags` uses the real template rendering but deliberately
discards `ChatSession` for reply parsing. Prepared boundary metadata therefore
cannot depend on retaining the reply parser. The scheduled path tokenizes in
`InferenceScheduler`, then calls `prepareGeneration` later; the direct provider
path prepares tokens and generation together. Carry one prepared mapping
alongside the exact tokens through both paths into `SlotJob`, rather than
rerendering on the engine thread or coupling it to `ChatSession` lifetime.

## Boundary tests

`LlamaSequenceStateTest.AttentionExactSystemBoundaryTransfersAfterSourceOverwrite`
and `LlamaSequenceStateTest.HybridExactSystemBoundaryTransfersAfterSourceOverwrite`
render the real model's template, check the full expected system/user rendering,
tokenize the entire prompt, and locate the system endpoint only by accumulating
pieces from those actual tokens. They save full state at that exact endpoint,
continue the source past it, overwrite the source, and restore into another
sequence with no retained source KV or partial anchors. The divergent suffix's
logits are compared with cold inference using the same decode splits. Full
serialized state of both an independent neighbor and the replacement source
is checked before/after.

`LlamaRuntimeSessionCacheTest.DISABLED_NonterminalSystemPrefixSurvivesHybridSourceOverwrite`
is the deliberately pending production acceptance regression. It uses a
one-slot, non-speculative hybrid engine with periodic rollback checkpoints
disabled and a fully specified simple ChatML template. It warms system A/user X,
overwrites the sole source slot with unrelated work, then requests system A/user
Y through the public library path. It requires actual cached-token accounting at
the exact system endpoint, one confirmed host hit, and full prompt usage.
It must be enabled when the mapping/capture/restore steps make it pass.
Disabling it between ordered implementation steps keeps the ordinary test gate
usable; the explicit disabled-test runner is required for its red evidence.

The tests extend existing test sources, so they need no new build registration.
The two sequence cases also run under the existing CI
`LlamaSequenceStateTest.*` selector. Missing fixture skips do not count as
integration evidence. The disabled provider test is a test-first acceptance
case for the later implementation, not a passing feature gate.

## Reproduction

Inside the project container:

```sh
mm ref get qwen-gguf-reasoning-test
mm ref get qwen35-0.8b-vision-test
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- env \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSequenceStateTest.*'
```

The pending provider case requires `--gtest_also_run_disabled_tests`; select
`LlamaRuntimeSessionCacheTest.DISABLED_NonterminalSystemPrefixSurvivesHybridSourceOverwrite`.
It intentionally fails until the production boundary implementation is delivered.
The earlier run #34583 only audited sources and prepared drafts: its ten-minute
GPU-lock wait ended before any build/test started. Attachment 4235 preserves
those drafts; none of that run's activity is counted as assertion evidence.

## Real-model verification, run #34691

On 2026-12-20, both references were obtained again with `mm ref get`.
`mm run --lock gpu -- ./build.sh` passed inside the project container.
The sequence suite command above passed all four cases without skips, including
the two original #1102 transfer/rollback controls.

| Exact-boundary fixture | Actual system tokens | Full boundary blob bytes | Maximum cold/restored logit error |
| --- | ---: | ---: | ---: |
| Qwen2.5-1.5B-Instruct Q4_K_M attention | 17 | 488,344 | 0.000000 |
| Qwen3.5-0.8B Q8_0 hybrid, target only | 17 | 20,411,416 | 0.000000 |

Both cases save at the verified nonterminal endpoint, decode the original suffix,
overwrite sequence 0, restore into sequence 2 and decode the divergent suffix.
The independent sequence 1 and replacement sequence 0 serialize identically
before/after restoration and cold comparison. The cold and warm suffixes use
matched decode splits. Settings are inherited from `LlamaSequenceStateTest`:
CPU target, four threads, context 2048, four sequences, batch/microbatch 256/64,
zero recurrent rollback depth, f16 KV, flash attention and operation/KV offload
disabled. No adapters or speculative decoding are enabled. The host has an
AMD Ryzen AI MAX+ 395 and Radeon 8060S; every build and inference job holds its
own `gpu` lease. These are state-correctness observations, not latency or total
cache-memory measurements.

The provider regression uses one slot, context 1024, explicit simple template,
no speculation, no periodic partial checkpoints and the existing 128 MiB shared
cap. A and B have the same system message and different user messages.
An unrelated completed request demonstrably overwrites the sole resident record
before B runs. All three requests successfully warm their full prompts.
The observed assertion failures below establish the missing production behavior;
the final prompt usage assertion still passes.

## Assertion-level evidence

The evidence archive contains `step1-model-tests.sh`, whose exact inner command
is:

```sh
exec mm run --lock gpu -- env \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests "$@"
```

The commands below were executed through that wrapper, with a recording wrapper
teeing their output to the corresponding `.log`. Each invocation directly runs
the project's test binary under its own GPU lock. These are behavioral tests;
no non-falsifiable exception applies.

```text
test: LlamaRuntimeSessionCacheTest.DISABLED_NonterminalSystemPrefixSurvivesHybridSourceOverwrite
baseline: merged #1102 at a854ea3; no production behavior mutation
command: /mm/task/step1-model-tests.sh --gtest_also_run_disabled_tests --gtest_filter=LlamaRuntimeSessionCacheTest.DISABLED_NonterminalSystemPrefixSurvivesHybridSourceOverwrite --gtest_output=xml:/mm/task/step1-provider-red-isolated.xml
expected/actual failure: tests/llamaProviderTests.cpp:5784
  cachedPromptTokens expected exact system endpoint 19, got 0;
  line 5786 confirmed hits expected 1, got 0.
  Full inference, source-overwrite and total prompt-usage assertions passed.
suite command: /mm/task/step1-model-tests.sh --gtest_also_run_disabled_tests '--gtest_filter=LlamaRuntimeSessionCacheTest.*' --gtest_output=xml:/mm/task/step1-provider-red-suite.xml
also failed: none; the other five tests passed, with no skips.
```

```text
test: LlamaSequenceStateTest.AttentionExactSystemBoundaryTransfersAfterSourceOverwrite
break: tests/llamaSequenceStateTests.cpp:181 in proveExactMessageBoundary
  boundaryState=save(0, LLAMA_STATE_SEQ_FLAGS_NONE)
  -> boundaryState=save(0, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY)
command: /mm/task/step1-model-tests.sh --gtest_filter=LlamaSequenceStateTest.AttentionExactSystemBoundaryTransfersAfterSourceOverwrite --gtest_output=xml:/mm/task/step1-boundary-mutation-attention.xml
expected/actual failure: tests/llamaSequenceStateTests.cpp:122
  full restore expected state.size() = 8, got 0;
  line 192 propagates the fatal restore assertion.
suite command: /mm/task/step1-model-tests.sh '--gtest_filter=LlamaSequenceStateTest.*' --gtest_output=xml:/mm/task/step1-boundary-mutation-suite.xml
also failed: LlamaSequenceStateTest.HybridExactSystemBoundaryTransfersAfterSourceOverwrite;
  the two original transfer/rollback cases passed. No skips.
```

```text
test: LlamaSequenceStateTest.HybridExactSystemBoundaryTransfersAfterSourceOverwrite
break: tests/llamaSequenceStateTests.cpp:181 in proveExactMessageBoundary
  boundaryState=save(0, LLAMA_STATE_SEQ_FLAGS_NONE)
  -> boundaryState=save(0, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY)
command: /mm/task/step1-model-tests.sh --gtest_filter=LlamaSequenceStateTest.HybridExactSystemBoundaryTransfersAfterSourceOverwrite --gtest_output=xml:/mm/task/step1-boundary-mutation-hybrid.xml
expected/actual failure: tests/llamaSequenceStateTests.cpp:122
  full restore expected state.size() = 20201932, got 0;
  line 192 propagates the fatal restore assertion.
suite command: /mm/task/step1-model-tests.sh '--gtest_filter=LlamaSequenceStateTest.*' --gtest_output=xml:/mm/task/step1-boundary-mutation-suite.xml
also failed: LlamaSequenceStateTest.AttentionExactSystemBoundaryTransfersAfterSourceOverwrite;
  the two original transfer/rollback cases passed. No skips.
```

Only the new boundary save's flags were changed; the original #1102 save calls
and every assertion were unchanged. The mutation built successfully before the
isolated and suite runs. All failures occurred after model loading, rendering,
whole-prompt endpoint verification, successful source prefill and overwrite.
The tests reached the actual full-state restore assertion; they did not fail
from compilation, collection or missing fixtures.

The test source was restored from its exact pre-mutation copy. `cmp` passed and
both SHA-256 values were
`e3455a7ee1f9b4bc50f3d4be09bdd0d0caaffaf018f8155ac1da6773f6c2380c`.
No production file was mutated.

The restored build passed, followed by the fixture-enabled sequence suite:
**4 passed, 0 skipped, 0 failed**. Its boundary byte counts and maximum logit
errors matched the initial run. The ordinary gate also passed:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:/mm/task/step1-boundary-ordinary.xml
```

That gate ran 1,178 tests: **936 passed, 242 skipped, 0 failed**, plus the one
disabled pending provider regression. No model environment variables were set
for that gate; those fixture skips do not replace the explicit real-model runs.
Staged and unstaged diffs were inspected after exact mutation restoration.
The task attachment contains logs, XML, commands, source backup, mutation recipe,
environment and summary. Step 1 is complete; the hint API, production mapping,
capture/selection, speculative integration, measurements and remaining
acceptance matrix belong to the subsequent ordered steps.
