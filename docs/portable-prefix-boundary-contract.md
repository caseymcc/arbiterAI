# Portable prompt-prefix checkpoints: task #1106, step 1

This is the prerequisite and mapping audit for step 1, which remains open.
No production caching, hint API or tests are added by this commit. Test drafts
are attached to task #1106, awaiting a build, real-model execution and observed
assertion failures. Steps 2–10 implement and validate the feature; this document
is an implementation handoff, not a claim that portable message-prefix reuse
is available.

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

## Prepared tests (unverified drafts, not committed)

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

The drafts modify existing test sources, so they need no new build registration.
The two sequence cases would also run under the existing CI
`LlamaSequenceStateTest.*` selector. Missing fixture skips do not count as
integration evidence. No test draft is retained in the branch until its required
assertion-level failure has been observed.

## Execution and falsification

Run #34583 on 2026-12-20 retrieved `qwen-gguf-reasoning-test` and
`qwen35-0.8b-vision-test` through `mm ref get` and inspected their actual template
metadata. It queued `mm run --lock gpu -- ./build.sh` at 07:22:29 UTC. The lock
remained held by task #1108's real-model regression job for the full ten-minute
bounded wait. The request was withdrawn with SIGTERM at approximately 07:32:30
UTC, before the build command started. `mm lock status` reported no worker
version/release (`worker: {}`). No build, inference, test, mutation or timing
measurement ran. No assertion-level failure or passing integration result is
claimed. Step 1 must not be ticked yet.

The task attachment `step1-test-drafts.patch` applies to the two existing test
files on this baseline. The local `$MM_TASK_DIR` also retains the patch, extracted
template sources, lock status, empty build log and a model-test wrapper.
After applying the draft, retrieve both model references again and run:

```sh
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- env \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSequenceStateTest.*'
```

Then select the pending provider regression with
`--gtest_also_run_disabled_tests`, and run its owning
`LlamaRuntimeSessionCacheTest.*` suite under the same environment. Its intended
failure is actual cached cells `0` versus the verified system endpoint and no
new host hit; read the actual assertion before recording it.

For each raw transfer test, a proposed narrow falsification is to replace only
`boundaryState=save(0, LLAMA_STATE_SEQ_FLAGS_NONE)` with
`boundaryState=save(0, LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY)` in
`proveExactMessageBoundary`. Save an exact file copy first, rebuild, run each
case alone and the full `LlamaSequenceStateTest.*` suite, and record actual
assertions/collateral failures. Restore the file exactly and rebuild before
final checks. This recipe has **not** been executed and does not count as
falsification evidence. Record one completed evidence block per test before
keeping it. The ordinary full test gate is also still required.
