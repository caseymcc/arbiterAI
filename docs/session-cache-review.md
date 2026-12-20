# Shared host session cache: review and evidence

Task #1102 adds an opt-in RAM cache for displaced, successfully completed local
llama.cpp text sessions. One allowance, default **0/off**, is shared across
runtime-created engines. Both embedded and HTTP callers benefit through the
existing default-on `cache_prompt`, without client session IDs or additional slots.

The operational contract and examples are in
[developer.md](developer.md#shared-host-session-cache) and
[server.md](server.md#shared-host-session-cache). The server setting is
`session_cache_ram_mb` (integer MiB); the library setter is
`ModelRuntime::setSessionCacheRamCap(size_t bytes)`, with diagnostics from
`getSessionCacheSnapshot()` and `GET /api/stats`'s `session_cache`.

## Approved-feature rebase verification

The subsequent priority-scheduling rebase and its integration regression are
recorded in [Priority rebase evidence](session-cache-priority-rebase.md).
The earlier resident-retention integration is recorded in
[Retention rebase evidence](session-cache-retention-rebase.md).

After approval of `1d855d1`, the merge requested a rebase onto `origin/main`
`df5f025`, which adds zero-token prompt warming and HTTP cached-token usage
accounting. The only conflict was adjacent includes in `src/server/routes.cpp`;
both `chatCompletionResponse.h` and `sessionCacheConfig.h` are retained.
`git range-diff` confirms the other nine feature patches are identical, with
only include context changing in the server configuration commit. The rebased
feature tip is `143f92d`.

Run #34018 rebuilt directly with `mm run --lock gpu -- ./build.sh` successfully.
The combined cache/runtime/HTTP-accounting/warming matrix passed **150/150**,
without skips, using attention/reasoning Qwen, hybrid/MTP Qwen3.5 and limited-SWA
tinygemma3 fixtures obtained through `mm ref`. Adapter, image and benchmark
cases were not selected; their prior approved evidence remains unchanged.
The ordinary direct test binary then passed **855**, skipped **194**, and
failed **0** (1,049 total), without model fixtures or benchmark opt-in.
Both test invocations held the GPU lock. No tests were added or changed, and no
mutations or new latency measurements were made. The task evidence archive
contains exact commands, XML, individual skips, build logs and the range diff.

### Confirmed-resident-state integration rebase

A subsequent merge requested rebasing onto `28a06ca`, which adds confirmed
resident KV retention after cancellation/safe errors and speculative-state validity
checks. The four inference-file conflicts and overlapping documentation retain
those changes. Successful completed text remains the only host-admission source;
confirmed cancelled/failed prefixes remain resident-only. Resident/host ranking
and restoration now also honor draft validity and exact MTP rollback boundaries.
The new regressions, updated publication test and replay evidence are recorded in
[the retention integration report](session-cache-retention-rebase.md).
Run #34056 built successfully; the three regression checks passed, the combined
fixture-enabled matrix passed **184/184** without skips, and the ordinary gate
passed **858**, skipped **220**, failed **0** (1,078 total). All three added/changed
tests have isolated and owning-suite assertion failures recorded before the fixes
or under the restored publication mutation. Earlier measurement evidence remains
unchanged.

## Implementation map

| Files | Behavior |
|---|---|
| `src/arbiterAI/sessionCache.{h,cpp}` | Model-free shared allowance, pre-allocation reservations, exact owned arrays/index accounting, immutable pins, LRU, generation/LoRA compatibility, token-verified prefix lookup and counters |
| `src/arbiterAI/slotEngine.{h,cpp}` | Pre-mutation admission, reachable resident/host ranking, full target state and existing rollback anchors, destination-only cleanup, retry/cold fallback, text-only completion publication and embedding admission |
| `src/arbiterAI/llamaSpeculative.{h,cpp}` | Separate full-session draft/MTP/drafter transfer, distinct from partial checkpoints; n-gram state reconstruction |
| `src/arbiterAI/modelRuntime.{h,cpp}`, `arbiterAI.cpp` | Shared ownership, live byte cap/snapshot, fresh and Ready engine wiring, shutdown/load fence and generation invalidation before resource expiry |
| `src/server/sessionCacheConfig.{h,cpp}`, `main.cpp`, `routes.cpp` | Validated default-off startup cap and integer diagnostics |
| `tests/sessionCache*Tests.cpp`, `slotSessionStateTests.cpp`, provider/runtime/server tests | Model-free budget/index concurrency checks, real-model transfer/failure/lifecycle/parallel regressions and opt-in benchmark |
| `CMakeLists.txt`, `.github/workflows/ci.yml` | Normal test binary and explicit host-session CI collection; model fixtures and benchmark remain opt-in |

The pinned dependency remains llama.cpp **b12977**. Full host state transfers use
sequence APIs without `PARTIAL_ONLY` or `ON_DEVICE`. Existing rollback anchors
keep their partial format. No dependency upgrade, disk spill, restart survival,
multimodal host snapshot, extra slot or new stable boundary checkpoint is added.

## Review order and falsification evidence

Each implementation step was committed before the next. Each added/changed test
has an observed assertion-level failure, either against unchanged behavior or
under a narrowly targeted reversible behavior mutation. The linked documents
record one block per test: selector, break file/line/edit, exact isolated command,
expected/actual assertion, owning-suite command and observed collateral failures.
Compile/collection/fixture failures were excluded. Mutations were restored exactly
and staged/unstaged diffs inspected; none was committed. No schema, constant or
reference-only test required a non-falsifiable exception.

The attachment IDs below belong to master-mind task #1102. Retrieve them with
`mm attachment ID`; they contain raw logs/XML, recipes and replay/source hashes.
Paths such as `/mm/task/stepN` in the records are evidence locations for those runs,
not repository dependencies.

| Step / commit | Contract, tests and replay recipes | Evidence attachment |
|---|---|---:|
| 1 / `1684481` | [Pinned full sequence transfer and divergent rollback](session-cache-state-contract.md) | 4133 |
| 2 / `f80341a` | [Model-free budget, pins, reservations, LRU, token/index verification and concurrent engines](session-cache-core.md) | 4138 |
| 3 / `e61a822` | [Target/draft/MTP serialization, reachable anchors, charged workspace and failure cleanup](session-cache-plumbing.md) | 4174 |
| 4 / `4dc748b` | [Automatic admission/selection, resident decoys, retries, embeddings and zero-cap regression](session-cache-assignment.md) | 4177 |
| 5 / `6badde9` | [Runtime ownership, live cap, two engines, unload/Ready/reset/shutdown](session-cache-runtime.md) | 4180 |
| 6 / `7353740` | [Configuration validation, startup and complete diagnostics serialization](session-cache-server.md) | 4182 |
| 7 / `0948640` | [End-to-end correctness matrix, adapters, images, active neighbors and telemetry](session-cache-matrix.md) | 4189 |
| 8 / `5f5c641` | [Long continuation benchmark, measurement boundaries and reuse falsification](session-cache-benchmark.md) | 4192 |

Step 9 changes documentation only and adds no tests or production code.

## Required review corrections

The review of `34cf631` requested two corrections. Shutdown now takes
`m_activeInferenceMutex` when clearing its map, matching the guard used by
inference bookkeeping and telemetry. Short SWA windows retained from position
zero are eligible for full resident/host reuse, including when the required
window threshold clamps to zero. Candidate selection and restoration apply
the same rule; earlier checkpoints remain necessary when the final window
has actually lost required cells.

The regression and assertion-level evidence are recorded in
[session-cache-review-corrections.md](session-cache-review-corrections.md).

## Executed correctness coverage

The step 7 fixture-enabled feature matrix passed **53/53**, including **35
real-model cases**, with no skips/failures; five original provider regressions
also passed. It exercised Qwen2.5 attention, Qwen3.5 hybrid/recurrent and MTP,
separate draft, limited-window Gemma, real LoRA and image exclusion. Fixture
references, exports and exact selectors are in the
[matrix replay](session-cache-matrix.md#reproduction).

Assertions cover one-slot A → B → continue A; five conversations through four
slots; restoration to a different sequence ID while three neighbors generate;
preservation of target/draft/drafter/checkpoint state; resident-prefix decoys;
unreachable final recurrent state; earlier hybrid/SWA anchors; failed best
candidates; corrupted target/draft/anchor cold recovery; completion-only records;
LoRA identity/scale rejection; image exclusion; embeddings; generation lifecycle;
and actual library/HTTP reused-cell telemetry. Model-free tests cover zero,
oversized and shrinking allowances, cross-engine eviction, pins/reservations,
hash collisions/tail mismatches and concurrent budget reservation.

The pinned backend rejects separate-draft/n-gram speculation on the tested hybrid
configuration when rejected guesses cannot roll back. Those two cases explicitly
assert target-only fallback before testing host rollback; they do not prove
unsupported speculation executed. Hybrid MTP and attention separate-draft do
execute. GPU text is not required to be universally byte-identical: deterministic
state/reuse assertions and matched cold first-token/logit references are used.

Step 8's final build passed, its focused regression selector passed **22/22**
(six real-model cases), enabled 1K smoke and 16K benchmark passed, and the ordinary
direct test binary passed **838**, skipped **178**, failed **0** (1,016 total).
Ordinary runs had no model fixture variables: missing-fixture and disabled
benchmark skips are intentional and do not replace fixture-enabled evidence.
Step 7's other model fixtures were not repeated in step 8. The cache core also
passed standalone ASan/UBSan checks in earlier steps.

Step 9 revalidated the documentation handoff inside the project container:
`mm run --lock gpu -- ./build.sh` passed; the CI host-session selector passed
**18**, skipped **36**, failed **0** (54 total); and
`mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests` passed **838**,
skipped **178**, failed **0** (1,016 total). No model fixture variables or benchmark
opt-in were supplied, so this repeats the ordinary gate, not the real-model
matrix or measurements. Documentation links, code fences, cross-reference anchors
and the opt-in JSON example were also checked. No tests were added or changed
in this step, so no additional falsification recipe applies.

## Observed performance and limits

The measured synthetic continuation used Qwen2.5-1.5B-Instruct Q4_K_M, b12977,
debug/GCC 13.3, Radeon 8060S Vulkan, 29/29 offloaded layers, context 17,408,
one slot, batch/ubatch 512/128, four threads, f16 KV, flash attention off, no
adapters/speculation and greedy sampling. Each mode used identical input tokens:
16,384 initial cells and 16,407 continuation cells. One full warmup preceded
three measured trials, with rotated mode order.

| Mode | Reused / prefilled cells | Median submit → first token | Median submit → finish |
|---|---:|---:|---:|
| Cold | 0 / 16,407 | 10,131.290 ms | 10,314.887 ms |
| Resident | 16,391 / 16 | 154.558 ms | 334.067 ms |
| Displaced/restored | 16,391 / 16 | 95.400 ms | 278.261 ms |

The displaced **full return cycle**, including A's automatic save and the entire
intervening B request, took median **265.678 ms** to A's first token. A separate
exclusive transfer probe measured median **131.884 ms save** and **44.421 ms
restore**. Resident assignment paid for A's pre-truncation admission during the
continuation; displaced return had already paid that cost during B. The shorter
displaced submit timing therefore implies no general ordering versus resident reuse.

A's full target snapshot was **470,160,148 bytes**, its entire owned entry
**470,227,960 bytes**, retained A+B **470,630,496 bytes**, and displaced peak
retained + reserved **470,696,060 bytes** (448.891 MiB), below the explicit
512 MiB cap. Peak included 65,564 bytes of restore-record workspace. Each
displaced trial had one host hit and no eviction/save/restore failure or outstanding
reservation. Device KV was separately 476 MiB and is outside the host allowance.
Hybrid/MTP correctness fixtures observed much larger state with anchors; these
figures are not per-token sizing constants.

These timings end at the embedded engine callback and exclude template rendering,
tokenization, model load, HTTP transport and client display. They measure one
synthetic attention workload, not 100K-token, hybrid, MTP or draft performance.
Process RSS and backend transfer scratch were not measured. The host accepted
`gpu` and `picard` exclusion but ignored the requested unmanaged `quiet` resource
(master-mind issue #1117; worker version/release unavailable). A fully enforced
quiet-host guarantee cannot be claimed. An additional CPU smoke was manually
stopped without results; exploratory failed invocations are excluded. The
[benchmark report](session-cache-benchmark.md) gives ranges, complete metric
boundaries, raw artifact details, model digest, replay and limitations.

This backend feature changes no UI and produces no report plots, so there are no
before/after screenshots. The evidence consists of state assertions, test logs/XML
and benchmark JSON.
