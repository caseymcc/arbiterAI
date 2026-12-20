# Portable prefix selection: task #1106, step 5

The boundary entries added in step 4 enter #1102's existing assignment and
restoration algorithm. There is one candidate search, generation scope, budget,
serializer and restore path.

## Selection and restore

`SlotEngine::assign` compares every idle slot's `residentReuseLength` with
`SessionCache::findBest`'s longest eligible host candidate. Active slots are never
destinations or resident candidates. Their already-published immutable boundary
entries remain searchable. An eligible resident wins an equal-length comparison
and also wins over a shorter portable boundary. Raw common-prefix length alone
cannot make an unreachable hybrid resident win.

Host lookup scopes entries to the loaded engine generation and effective ordered
LoRA identities/scales. That generation owns the fixed model/context and
speculative configuration. Chunk hashes only accelerate bounds: actual token IDs
are always checked before a candidate can win. Whole-prompt token changes from
tools, guidelines, rendering or templates therefore bound reuse at the first
mismatch. Cross-engine/reload transfer is outside this contract.

The match limit is `incomingPromptTokens - 1`. `sessionReuseLength` then checks
memory reachability and saved anchors, including speculative drafter boundary
requirements. An exact hybrid portable boundary has recurrent state at its
stored endpoint. A later completed hybrid state without a reachable saved anchor
cannot supply an earlier state. Identical or shorter hybrid prompts use an
earlier saved eligible endpoint, or decode cold; the final prompt token still
runs to obtain logits. Attention state retains its existing supported truncation
behavior.

An incoming entry is pinned before saving the outgoing destination, so admission
cannot evict the selected payload. `restoreSession` discards only that idle
destination, loads full target and compatible full draft/drafter state, restores
any required rollback anchor and checks positions and synchronization. Records
are published only after success. `Pin::restored` records a hit only then.
A failed candidate is retired and assignment retries against the remaining
resident and host candidates. Step 6 separately audits failure and memory
accounting; step 7 completes public diagnostics.

## Executable evidence

`SlotSessionSelectionTest.*` and `SlotSessionPortableParallelTest.*` run in the
ordinary test binary and the existing CI `SlotSession*Test.*` selector. They cover three saved hybrid endpoints after
source overwrite, pre-boundary divergence, shorter prompts ending exactly at
saved endpoints, fresh final-token sampling, a longer eligible attention resident,
and an unreachable longer hybrid resident/late completed host state.

Five parallel cases execute attention, target-only hybrid, separate draft,
hybrid MTP and attention n-gram modes. The source and a second independent
neighbor keep generating while an incoming divergent request restores the
longest boundary to a third sequence. A private pre-assignment observer runs on
the worker under the engine GPU mutex
before lookup or restore. It captures each active sequence once and checks that
the destination is still empty; `onStart` compares complete target/draft/drafter
bytes and ownership against that snapshot. Cancellation polling is not used as
a state oracle because it also runs after restoration.
They require continued neighbor output, the exact restored count, a confirmed
host hit, and greedy first-token cold controls for the restored request and both
neighbors. The restored request itself runs six generation tokens. Separate
draft and MTP
assert that speculative proposals actually execute and are verified. The n-gram
configuration rebuilds its proposer through `begin`; this short output has no
ngram proposal hits and establishes target correctness after that reset, without
claiming ngram proposal coverage. Whole-stream equality across different batch
layouts is not required. Separate draft uses the target weights in an independent
context, and MTP restores its saved carry-over row.

The step-1 public-provider hybrid source-overwrite acceptance regression is now
enabled as
`LlamaRuntimeSessionCacheTest.NonterminalSystemPrefixSurvivesHybridSourceOverwrite`.
Its original isolated and owning-suite assertion failures remain in
[the step-1 evidence](portable-prefix-boundary-contract.md). It exercises real
sanitization/template rendering, whole-prompt tokens and public library telemetry.

Reproduction and observed assertion-level falsification results are recorded in
[the selection evidence](portable-prefix-selection-evidence.md). No latency
improvement is claimed.
