# Portable prompt-prefix checkpoints: task #1106 review

Local llama text requests can publish complete state at verified nonterminal
message boundaries and reuse the longest usable prefix in another available
slot. Published entries remain independent of source KV while the original slot
is busy or after overwrite. This extends merged #1102's immutable `SessionCache`,
one runtime-wide opt-in cap, reservations, LRU, generation identity and
diagnostics. There is no second cache, additional slot reservation or persistence.

The [merge follow-up](portable-prefix-rebase-validation.md) records the rebase
onto main, integration with named affinity and per-slot reuse events, and fresh
assertion-failure and regression evidence. Results below retain their original
pre-rebase provenance.

## Delivered contract and implementation

The public contracts are in [developer.md](developer.md#message) and
[server.md](server.md#shared-host-session-cache). The C++ field
`Message::cacheCheckpoint` and HTTP message boolean `cache_checkpoint` default
to false. True requests consideration after that message. At most 16 true marks
are accepted across full history, including terminal marks. C++ entry points
validate before dispatch/cache lookup; HTTP rejects wrong types/counts with 400,
`invalid_cache_checkpoint` and the offending `messages[i].cache_checkpoint`.
JSON, ChatClient history and OpenAI-compatible client paths preserve hints.

The initial consecutive system block is automatic when nonterminal. Consumers
may explicitly mark first-user guidelines; ArbiterAI never infers that mark.
Marks change no prompt text, tokens, order, sampling input or total usage.
Final-message marks add no portable snapshot or prefill split, even when the
template adds an assistant header. The same preserved mark is evaluated normally
when internal in a later request. Coincident endpoints coalesce and compatible
identical entries deduplicate before another split/copy.

The mapper audits exact effective template sources, scans actual sanitized full
rendering and resolves endpoints using actual whole-prompt token pieces. It
does not infer endpoints from separately tokenized messages or truncated renders.
Audited Simple ChatML and pinned Qwen2.5/Qwen3/Qwen3.5 sources are supported.
Tools, effective `tool_use`, reasoning and generation headers participate.
Unsupported/ambiguous mappings, grouped-tool internal endpoints, content parts
and byte boundaries inside tokens are skipped with per-message debug reasons.
Harmony's custom renderer explicitly skips portable mapping; `think_tags`
preserves prepared endpoints. See [mapping](portable-prefix-mapping.md).

`SlotJob` carries the prepared endpoints through direct library, scheduler and
streaming paths. Successful prefill stops exactly at N, then serializes full
target and compatible draft/drafter state before processing the suffix. Hybrid
entries own attention KV through `[0,N)` and recurrent state at N.
Cheap partial resident rollback checkpoints remain separate. Serialization and
restoration use the existing worker/inference mutex and only the selected
sequence IDs. Entries publish after complete success; cancellation before
publication abandons reservations. An earlier successful boundary can survive a
later request failure.

Selection preserves main's explicit named-affinity preference and soft-protection
destination policy. Otherwise it compares usable resident and all compatible host
candidates; longest wins, resident wins ties.
Actual token IDs bound reuse despite hash acceleration.
Loaded generation fixes model/context and target/speculative configuration;
ordered effective LoRA identities/scales must match. A hybrid later state cannot
supply arbitrary earlier recurrent state. Identical/shorter prompts use an
earlier reachable endpoint or prefill safely; final-token logits always require
decoding at least one incoming prompt token.

`ModelRuntime::setSessionCacheRamCap(bytes)` or server `session_cache_ram_mb`
enables the same default-zero allowance. Completed sessions and portable entries
compete for it, including full state, tokens, adapters, metadata/index, pins,
reservations and integration scratch. Oversize preflight preserves useful
entries. The cap excludes ordinary resident/model/device memory, allocator
overhead and context-bounded backend scratch; it does not bound process RSS.
`cache_prompt:false` fully prefills, bypasses resident/host reads and portable
publication, and preserves ordinary completed-session handling.
Zero cap preserves existing resident behavior. Generation invalidation releases
entries; disk, restart, cross-reload and cross-process transfer are unsupported.

Failed/partial restores clear target, draft, carry-over, rollback and record
bookkeeping in the destination, retire the failed candidate and try alternatives
or cold prefill. Active neighbors remain intact; cancellation stays cancelled.
Hits/reuse count only successful restoration admitted to a request.
Library `cachedPromptTokens`, HTTP `cache_n`, `prompt_n` and cached-token usage
report actual reused/decoded tokens while total prompt usage remains full.
Existing cache diagnostics include source/endpoint/destination, committed
owned/payload bytes, save/restore attempts/times and boundary stops/time.
See [capture](portable-prefix-capture.md), [selection](portable-prefix-selection.md),
[budget/failure](portable-prefix-budget-failures.md) and
[metric definitions](portable-prefix-diagnostics.md).

## Executed correctness and falsification evidence

All coverage is in the ordinary CMake/Google Test binary and existing CI path.
The [regression matrix](portable-prefix-regression-matrix.md) maps acceptance
behaviors to selectors, including busy and overwritten sources, neighbors,
longest usable/resident selection, mismatches, adapters, terminal/duplicate marks,
safe mapping, budget pressure, failure cleanup, cancellation and usage.
Matched decode splits support full-state/logit comparisons; deterministic
first-token/output controls do not assert universal GPU batch-layout identity.

The restored step-8 model matrix passed **92/92**, existing speculation controls
**3/3**, and metadata/usage **16/16**, all without skips. Attention and hybrid
non-speculative portability executed. Separate-draft independent contexts and
hybrid MTP restore compatible full state and execute proposals. All five n-gram
modes reinitialize from the incoming prompt, propose/accept tokens and match
greedy cold controls. Unsupported hybrid separate-draft/ngram configurations
explicitly disable speculation before inference and execute target-only reuse.

Limits: separate-draft transfer uses compatible same-weight independent contexts;
the optional distinct 1.7B reference could not be retrieved (store issue #1045).
Two inherited private-start fixtures (#1124), the legacy parallel oracle suite
(#1135), and optional sliding-window cases are excluded explicitly from the
model matrix. Required portable neighbor/recovery behaviors execute through the
new registered-worker tests. Omitted/skipped cases are not counted as evidence.
These unrelated issues are not fixed here.

Every added/changed test has an observed assertion-level failure in isolation
and its owning suite, with exact command, narrow baseline/mutation, assertion
values, measured other failures and restoration recorded in the linked files.
No mutation is retained. Step 10 changes documentation only and adds no tests.

| Step / subject | Durable contract and per-test evidence | Raw task attachment |
| --- | --- | --- |
| 1: exact-boundary proof and failing provider acceptance | [Boundary audit/evidence](portable-prefix-boundary-contract.md) | 4239 |
| 2: hint validation/round trips/history/HTTP | [Hint evidence](portable-prefix-hint-evidence.md) | 4245 |
| 3: full-render mapping and request-path delivery | [Mapping evidence](portable-prefix-mapping-evidence.md) | 4324 |
| 4: complete capture and speculative state | [Capture evidence](portable-prefix-capture-evidence.md) | 4337 |
| 5: candidate ranking, busy source and active neighbors | [Selection evidence](portable-prefix-selection-evidence.md) | 4351 |
| 6: single budget, opt-out and failed restore | [Budget/failure evidence](portable-prefix-budget-failures-evidence.md) | 4360 |
| 7: committed diagnostics and actual usage | [Diagnostics evidence](portable-prefix-diagnostics-evidence.md) | 4390 |
| 8: whole regression matrix and speculation fallback | [Regression evidence](portable-prefix-regression-evidence.md) | 4410 |
| 9: benchmark assertions and full-size measurements | [Validation](portable-prefix-benchmark-validation.md), [results](portable-prefix-benchmark-results.md) | 4440 |

Each archive includes raw commands, stdout/stderr, XML and restoration/replay
records. Use `mm attachment ID` to retrieve it from task #1106. Step-8 evidence
contains exact model-enabled combined selectors and fixture assignments. Obtain
references through `mm ref get` each run and use the project container:
`mm run --lock gpu -- ./build.sh`, then
`./build/linux_x64_debug/arbiterai_tests`, with a GPU lock for inference jobs.
The latest pre-documentation fresh build passed; the final step-9 ordinary gate
passed **951**, skipped **278** optional-model/opt-in cases and failed **0**.
Those skips do not replace the no-skip model runs above.

Step-10 documentation validation reran the existing hint/history/client/server/
scheduler/usage and cache-diagnostic contract selectors: **24 passed, 0 skipped,
0 failed**. All 21 distinct added/review local links and anchors resolved; three
relevant HTTP JSON examples parsed, and all 20 documented `session_cache` fields
matched the serializer. `git diff --check` passed. No production/test source
changed, so the model matrix, build and measurements above retain their original
run provenance and were not rerun for this documentation-only step.

## Measured costs and limitations

The [full-size report](portable-prefix-benchmark-results.md) records commands,
environment/model hashes, all samples, preparation, copy time, boundary splits,
owned/payload bytes, pressure/eviction and metric boundaries.
The [harness protocol](portable-prefix-benchmark.md) is repeatable through the
normal test binary and has no timing threshold.

Five balanced measured trials plus one excluded full warmup ran for each of four
workloads: attention/hybrid, 22K initial system/changing first-user task and 8K
explicit first-user guidelines/changing later task. All four invocations passed
without skips: 288 total requests and 576 before/after cache snapshots.
Debug Vulkan on Radeon 8060S, four threads, all-layer offload, one slot, audited
Simple ChatML, no speculation/adapters/media/tools. This is provider raw-token
TTFT including preparation and copies, excluding model load, outer ArbiterAI
dispatch, HTTP and display buffering.

| Workload | Actual stable tokens | Median cold / first-save / portable TTFT (ms) | First-save owned bytes | Median boundary handling (ms) |
| --- | ---: | ---: | ---: | ---: |
| Attention system | 22,091 | 29,572.00 / 29,549.38 / 385.48 | 633,750,280 | 517.36 |
| Hybrid system | 22,355 | 9,284.83 / 9,184.70 / 270.65 | 295,529,280 | 200.32 |
| Attention marked guidelines | 8,363 | 6,878.50 / 6,114.57 / 229.09 | 240,408,304 | 210.30 |
| Hybrid marked guidelines | 8,379 | 2,522.95 / 3,556.76 / 173.48 | 143,810,792 | 95.70 |

The owner approved busy-host relative comparisons because `quiet` was ignored;
the jobs requested `quiet gpu picard` and held both managed pools. All samples
remain included. Host variation prevents isolating causal first-save overhead
from TTFT differences. Direct boundary timers include saving; these overlapping
metrics must not be summed. The report includes paired differences and complete
ranges, resident controls, raw results and scope.

Portable controls deliberately prevent a longer outgoing attention session from
being admitted during source overwrite, isolating boundary restoration.
Pressure uses ordinary completed-session/unique-prefix competition: 5–6
evictions per mode and loss of full stable-prefix reuse were observed. An entry
over 600 MB at 22K attention can be displaced under a 1 GiB cap. No general
speedup, bytes/token constant, normal-displacement retention guarantee or
speculative/concurrency performance claim follows from this controlled benchmark.
The busy/cross-slot correctness claims come from the independent regression
matrix, not this one-slot latency fixture.
