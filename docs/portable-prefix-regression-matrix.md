# Portable prefix regression matrix: task #1106, step 8

This is correctness evidence, not a latency measurement. The normal CMake test
target contains all cases below. CI explicitly selects the portable mapping and
rendered-reuse suites, and its existing `SlotSession*Test.*` selector includes
the engine regressions.

## Coverage map

| Contract | Executable coverage |
| --- | --- |
| Immutable complete attention/hybrid state at an exact nonterminal boundary; overwritten source and unchanged neighbors; matched-split suffix logits | `LlamaSequenceStateTest.*ExactSystemBoundaryTransfersAfterSourceOverwrite`, `SlotSessionBoundaryTest.*` |
| Source busy, destination in another sequence, active target/draft/drafter unchanged, neighbors continue producing correct first tokens | `SlotSessionPortableParallelTest.*` |
| Longest saved usable endpoint, longer resident wins, unreachable hybrid resident/session loses, identical/shorter prompts retain final-token logits | `SlotSessionSelectionTest.*` |
| Initial system and explicit first-user/guidelines hints; actual rendered token mismatch limits reuse after overwrite; changed tools, schema, tool choice, system/guidelines and renderer | `LlamaPortableRegressionTest.*RenderedChangesBoundReuseAfterSourceOverwrite` |
| Metadata-only hints, sanitization, normal/think-tags delivery through library, scheduler and streaming | `LlamaPortableMappingTest.*`, `ChatFormatCheckpointTest.*` |
| Exact audited templates, tool-use template selection, grouped tools, ambiguous/unsupported sources, tokens crossing byte endpoints, BOS/EOS, terminal generation header and later internal mark | `ChatFormatCheckpointTest.*`, `LlamaPortableMappingTest.HarmonyReportsUnsupportedHintsWithoutChangingTokens` |
| Terminal mark adds no copy or split, coincident automatic/explicit mark coalesces, exact compatible duplicate avoids serialization | `LlamaPortableRegressionTest.*`, `SlotSessionBoundaryTest.ExistingCompatibleBoundarySkipsSplittingAndReserialization`, `SlotSessionDiagnosticsTest.*` |
| Separate draft and MTP full target/draft/drafter state; actual proposals after restore | `SlotSessionBoundaryTest.SeparateDraftCapturesSynchronizedCompleteBoundary`, `SlotSessionBoundaryTest.MtpCapturesSynchronizedDraftAndCarryOverBoundary`, `SlotSessionPortableParallelTest.SeparateDraftRestoresWhileSourceAndNeighborGenerate`, `SlotSessionPortableParallelTest.MtpRestoresWhileSourceAndNeighborGenerate` |
| All five n-gram implementations reinitialize from incoming prompt, propose and accept tokens after portable restore; greedy cold output control | `SlotSessionNgramTest.EveryNgramProposerExecutesAfterPortableRestoreAndMatchesCold` |
| Hybrid configurations that cannot reject speculative cells disable unsupported separate-draft/ngram proposers before inference, then restore complete target-only portable boundaries | `SlotSessionPortableFallbackTest.HybridSeparateDraftFallbackRestoresPortableTargetBoundary`, `SlotSessionPortableFallbackTest.HybridNgramFallbackRestoresPortableTargetBoundary` |
| Effective adapter identity/scale and engine generation isolation, actual token comparison despite hash collisions | `SlotSessionAdapterTest.*`, `LlamaRuntimeSessionCacheTest.TwoLoadedEnginesShareOneAllowanceAndGenerationIsolation`, `SessionCacheTest.PrefixIndexVerifiesCollisionsMismatchesAndIncompleteTails` |
| Zero cap, cache_prompt false, one shared cap, pinned/reserved payload and scratch, oversize, deduplication, eviction and invalidation | `SessionCacheTest.*`, `SessionCacheWorkspaceTest.*`, `SlotSessionBoundaryTest.*`, `SlotSessionBudgetFailureTest.*`, `LlamaRuntimeSessionCacheTest.*` |
| Partial target/draft restores and workspace failure clear destination; cancellation before publication and after physical restore does not report hits | `SlotSessionRecoveryTest.*`, `SlotSessionBudgetFailureTest.*`, `SlotSessionDiagnosticsTest.*` |
| Actual prompt/reused/decoded counts through library and HTTP, full usage, copy sizes/timing and boundary costs | `LlamaRuntimeSessionCacheTest.PortableBoundaryUsageAndDiagnosticsReachLibraryAndHttp`, `SlotSessionDiagnosticsTest.*`, `SessionCacheTest.DiagnosticsCountOnlyPublishedSnapshotsAndConfirmedRestores`, `LocalChatCompletionUsageTest.*` |
| Bounded strict metadata validation, C++/JSON/client/history/HTTP round trips | `MessageCheckpointTest.*`, `ChatClientCheckpointTest.*`, `ChatRequestTest.CheckpointHintsReachProviderInBothModes`, `ChatRequestTest.InvalidCheckpointMetadataRefusesBeforeVariantLoadingOrSse`, `HttpClientTest.OpenAIForwardsExplicitCheckpointHintsInBothModes`, `LlamaCheckpointMetadataTest.*`, `ArbiterAITest.CheckpointLimitRejectsBeforeCacheAndProviderDispatch` |

Earlier isolated/owning-suite falsification records remain in
[boundary](portable-prefix-boundary-contract.md),
[metadata](portable-prefix-hint-evidence.md),
[mapping](portable-prefix-mapping-evidence.md),
[capture](portable-prefix-capture-evidence.md),
[selection](portable-prefix-selection-evidence.md),
[budget/failure](portable-prefix-budget-failures-evidence.md), and
[diagnostic](portable-prefix-diagnostics-evidence.md) evidence.
The [step-8 evidence](portable-prefix-regression-evidence.md) records the new
tests and final combined runs.

## Interpretation

The rendered-reuse cases use the real provider sanitizer, loaded native template
and complete-prompt tokenizer. They publish only the initial two endpoints, clear
and overwrite source KV, and remove all resident candidates before each probe.
Every probe computes the actual common token prefix. Hybrid reuse must reach
an exact original saved endpoint at or before it, strictly before prompt end.
Attention can also truncate a complete snapshot to that matching prefix, bounded
by the saved tokens and the need to decode the final prompt token.
Probes publish no new endpoints, so later probes cannot benefit from earlier
variations. Unmarked requests can consume compatible automatic/explicit entries:
the hint affects capture planning, not prompt identity. Changing a generation
suffix can still safely reuse an unchanged earlier boundary.

The renderer override uses Harmony on the same loaded model to test changed
tokens and unsupported mapping. A different loaded template is fixed for an
engine generation; generation-isolation tests cover replacing that engine.
Template source audits and token merge rejection remain independently executable
in `ChatFormatCheckpointTest`.

N-gram entries contain complete target state and no draft context or carry-over
row. After restoration, ordinary generation initializes the proposer with the
entire incoming prompt through `LlamaSpeculative::begin`. The target verifies
every proposal. The code-edit test requires positive proposed/accepted counts
and matching warm/cold output for each of the five implementations; it does not
require identical internal lookup tables or proposal counts.

Separate-draft state tests use the attention model's compatible weights in an
independent draft context. They prove separate context/state transfer and positive
proposal verification, not performance or acceptance rates for a different draft
model. Attempting to retrieve the optional existing `qwen3-1.7b-q8-gguf`
reference in this run failed because the reference store supplied no files;
reported to master-mind issue #1045. No skipped distinct-model case is counted.

Cold first-token comparisons assert supported deterministic behavior, not
universal logit or whole-stream identity across different GPU batches.
The n-gram code-edit control runs one request at a time with the same greedy
sampler and backend configuration; all-logit boundary comparisons use the
matched decode splits in the complete-state fixtures.

Two inherited private-start fixtures tracked by #1124 and the legacy parallel
oracle suite tracked by #1135 are excluded from the model-enabled combined
selector. The new queued failure and portable parallel tests cover the required
behaviors with registered scheduling and a single pre-assignment state oracle.
Optional sliding-window/vision fixtures are outside the mandatory text-only
attention/hybrid matrix. These exclusions are not reported as passing model
tests. The ordinary full binary runs separately without model fixture variables.
