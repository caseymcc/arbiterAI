# Portable prefix preparation: task #1106, step 3

This step maps message-end hints to verified token positions and carries them
to `SlotJob`. It does not capture or restore portable state. The pending
provider acceptance test from step 1 remains disabled until those steps land.
Read [the boundary audit](portable-prefix-boundary-contract.md) and
[the public metadata contract](portable-prefix-hint-evidence.md) first.

## Mapping contract

`ChatFormat::start` uses the actual full rendering, including tools and the
generation header. Its `ChatSession::checkpoints()` has byte endpoints.
`Llama::tokenizePrompt` resolves those against pieces of the actual complete
tokenization into a separate `PromptCheckpointPlan`. That plan owns message
indices, token counts, automatic/explicit reasons, skip diagnostics and measured
preparation time. It travels with the exact tokens through the direct library
calls and the scheduler's tokenizer/accelerator stages into `LlamaGeneration`
and `SlotJob`. It survives dropping the reply parser for `think_tags`.
No rendering, tokenization or sampling input is changed by a mark.

The automatic candidate is the last message of the initial consecutive system
block, only when another message follows. Explicit `cache_checkpoint` candidates
use the same path. The first user message has no automatic mark. A final message
is filtered by its original message index before mapping, even when its rendered
text is followed by an assistant generation header. Appending another message in
a later request makes that same explicit mark eligible for evaluation.
Automatic and explicit reasons at one endpoint are combined; coincident token
endpoints are coalesced. There are at most 16 explicit candidates plus one
automatic candidate, following whole-conversation validation.

## Supported sources and inputs

`chatBoundaryTemplates.h` holds exact audited llama-common template source
values for the explicit simple ChatML template, the pinned Qwen2.5, Qwen3 and
Qwen3.5 templates, and the template in Qwen4-35B-A3B's GGUF. This is an equality check over the complete selected source,
not a check for ChatML substrings, a model name or a parser format. The pinned
llama-common lexer removes Qwen2.5's and Qwen4's final source newline; their audited constants
therefore match `source()` after that transformation. No template is rewritten.
When effective tools are present, the audit checks the `tool_use` source if
llama-common has that variant, otherwise the default source.

The audit covers these sources' actual message-order and delimiter semantics:

| Source | System/tool prologue | Tool-result grouping |
| --- | --- | --- |
| Simple ChatML | Each original message emits one turn | No grouping |
| Qwen2.5 | Tools follow initial system content; absent system uses a synthetic default | Consecutive tool results share one user turn |
| Qwen3 | Tools follow initial system content; no default system without tools | Consecutive tool results share one user turn |
| Qwen3.5 | Tools precede trimmed initial system content | Consecutive tool results share one user turn |
| Qwen4 | A system turn of the template's own (the reasoning effort, then the tools) precedes every message; the initial system message is the next turn | Each tool result is a turn; a run of them is sorted by the calls they answer |

The mapper scans the full rendered turns in the audited order and verifies
their roles, closures and generation suffix. It does not reconstruct prompts by
independently rendering truncated histories. An endpoint internal to a grouped
tool turn is skipped; the last tool result in that group can map normally. The
same holds for a run of Qwen4's tool turns: sorted, a result's own place in the
run is not where its message was, and only the run's end is the same boundary.
Qwen4's own prologue is not a message, so a conversation without a system message
has no automatic endpoint; its content (the reasoning effort, the tools) is part
of what a later request must match.
Assistant reasoning is scanned as actually rendered, including Qwen's dependence
on later user messages. Cross-request stability is subsequently determined by
actual token-prefix matching, not by assuming reasoning text is stable.
The supported roles are system, user, assistant and tool.

Provider sanitization runs before rendering and mapping. Delimiter ambiguity is
also checked in every rendered message field, tool-call name/id/arguments and
effective tool definition/schema. This protects the turn scan from material
outside the sanitized message content. Content parts, unrecognized sources,
unexpected turn structure or generation headers, and ambiguous delimiters are
explicitly skipped. Templates that reject a request retain their ordinary
rendering error.

Harmony's custom renderer currently reports an unsupported-mapping skip for
each nonterminal candidate. It gathers system messages and expands assistant
tool calls separately, so the template mapper is not applicable. It still
renders/tokenizes the request normally. Multimodal jobs carry no portable
boundary plan. These exclusions do not change message-hint validation.

## Token resolution and handoff

The resolver concatenates actual token pieces, checking that they reconstruct
the complete rendered prompt byte for byte. Vocabulary-added BOS/EOS tokens are
accounted for separately when declared and present. Empty pieces, failed
round-trips and byte boundaries inside a token produce skips. Eligible counts
must satisfy `0 < N < tokens.size()`, retaining a token for prompt logits.
This deliberately declines tokenizers whose round-trip cannot establish an
exact endpoint.

Skip reasons identify `messages[i]`, are retained in the preparation plan, and
are logged at debug level by text tokenization. Preparation time covers the
rendered-boundary audit and token resolution, for later inclusion in cache
diagnostics. `cache_prompt:false` and multimodal generation do not carry a plan
to the engine. Shared-cap admission, snapshot memory accounting, capture splits,
state copying and reuse telemetry belong to subsequent steps.

## Reproduce

Inside the project container:

```sh
mm ref get qwen-gguf-reasoning-test
mm ref get qwen35-0.8b-vision-test
mm run --lock gpu -- ./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ChatFormat*'
mm run --lock gpu -- env \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaPortableMappingTest.*'
```

Both suites are registered through the existing test sources. The CI host-cache
selector also includes the new mapping suites; missing model fixtures produce
explicit skips there. Such skips do not replace the fixture-enabled runs in
[the assertion-level evidence](portable-prefix-mapping-evidence.md).
