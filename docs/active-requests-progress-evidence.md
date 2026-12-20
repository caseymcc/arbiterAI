# Active Requests progress repair (#1131)

Step 1 establishes the baseline and test design. Implementation and falsification
results belong in subsequent sections of this document as each step lands.

Baseline: `aca5e822b5637bc8ef36ef4e1f036d408c9a845f` (HEAD and origin/main at
the start of this run). The checkout was clean. This includes #1127's responsive
Overview and gweni changes. No production code is changed in step 1.

## Accounting and lifecycle trace

| Boundary | Current production source | Consequence |
| --- | --- | --- |
| Submission | `InferenceScheduler::submit`, `submitTime` | Total elapsed starts here; queue, tokenizer and loading are included. |
| Waiting and handoff | `InferenceScheduler::handOff` | Generation is prepared before engine submission. `queue.handed` retains both job and generation. |
| Slot acquisition | `SlotEngine::workerLoop`, after successful `assign`, calls `SlotJob::onStart` | Scheduler stores `inferenceStartTime` and publishes `Inferring`. This is the latency boundary, before prompt processing finishes. |
| Prefill start | `SlotEngine::start`, `slot.startTime` | Initializes actual `promptCells`, `cachedCells` and final duration fields. Multimodal prompt counts use KV cells, rather than text token-vector length. |
| Prefill completion | `SlotEngine::beginGeneration` | Stores `promptTimeMs=msSince(slot.startTime)` and `generationStart`. Both already-prefilled/cache and ordinary decoded-prefill paths call this function. |
| Counted output | `Llama::prepareGeneration`, `generation->onToken` | `State::completionTokens` increments for nonempty token pieces and Harmony call/return tokens. Ordinary EOG and empty pieces do not increment. Stop-string matching follows the increment. |
| Speculative output | `SlotEngine::verifyDraft` | Only verified tokens delivered to `onToken` enter provider accounting. A rejected draft, unused verified tail or raw sampler invocation is not an output count. Keep these decisions unchanged. |
| Text/parser output | `ReplyWriter::write` / `finish` | UTF-8 fragments can be held/combined; reasoning/tools can split parser deltas. `finish` may flush more deltas without accounting another token. |
| Engine finish | `SlotEngine::finish` | Stores final generation duration when generating, otherwise final partial prompt duration. Clears slot work before invoking moved `onFinish`. Freeze progress before that callback. |
| Scheduler finish | `InferenceScheduler::completeHanded` | Reads final-only generation results after the queue callback synchronizes with the accelerator worker. Copies accounting before `complete(Success)` flushes text. `finishJob` publishes metadata to waiters/channel and removes the row. |

The broken live counter is the `completionTokens.fetch_add(1)` in handoff's
streaming ChatDelta callback. Non-streaming does not use that callback.
`completeHanded` later replaces this counter from the authoritative provider
count. Reading `LlamaGeneration::completionTokens()`, `promptTimeMs`,
`generationTimeMs`, `promptCells`, `cachedCells`, or `inferenceStartTime` directly
from an HTTP thread would introduce concurrent access to mutable final fields.

`InferenceStats::promptRate` already defines processed prompt work as
`(promptTokens-cachedTokens)/(promptTimeMs/1000)`, returning zero for a
nonpositive duration. Successful generation telemetry uses completion tokens
over generation duration; cancellation deliberately records zero rates.
`completeHanded` also retains a fallback start timestamp when no slot was ever
acquired. Preserve these final-history behaviours independently of live metric
availability.

Text-prefix reuse currently retains at most `prompt.size()-1` cells to obtain
fresh logits (`detail::textPrefixReuse`). Do not change that policy to manufacture
a fully cached request. Exercise the record/rate contract's equal prompt/cache
case through controlled lifecycle inputs as well as real reachable cold/partial
reuse; document the distinction in those tests.

## Progress contract and synchronization design

Use a small progress record allocated once per scheduler job, shared by the
`InferenceJob` and its submitted `SlotJob`. Direct library generations need no
progress allocation. It belongs to a request, never to the reusable slot.

The record contains completion count; explicit slot-start, prompt-finished and
generation-finished availability; slot/generation timestamps; actual prompt and
cache counts; and measured finished durations. A private mutex protects the
whole record. Writers take it only for fixed-size field copies or an integer
count update. Readers copy a coherent snapshot and release it before rate
calculation/JSON allocation. No writer calls another callback, takes scheduler
or runtime locks, waits for the engine, logs or allocates while holding it.
There is no reverse dependency from the progress mutex to `m_jobsMutex`, queue,
runtime, engine record or completion locks.

Publication order:

1. Attach the shared record before engine submission; the submit queue's mutex
   publishes that attachment to the engine thread.
2. Publish slot acquisition at the existing start callback boundary, retaining a
   measured submission-to-start duration. Keep stage/queue updates as before.
3. Publish actual prompt/cache counts, measured prompt duration and generation
   start together in `beginGeneration`, before the first output callback.
4. Publish from the two existing successful provider count increments. Remove
   delta counting. Keep the provider's final-only result getter and HTTP final
   metadata contract. A pointer to the generation captured by its own callback
   is valid during callback execution; do not create a shared-pointer cycle.
5. Publish frozen phase duration in `finish` before `onFinish` queues completion.
   Failed/cancelled prefill never becomes a completed prompt phase.
6. Keep final accounting publication separate from live snapshots. It must not
   replace the live count with a delta-derived value or add a flush token.
   Existing terminal/cancelled filtering remains authoritative, even if a late
   callback retains the old record. Slot reuse gets a different record.

`getActiveJobs` will obtain all phase/count inputs from that record in one read,
using one server-side `now` for the snapshot. Before actual prompt counts are
available, retain the existing stable tokenized prompt-count fallback for the
existing `prompt_tokens` field. Do not expose mutable generation result fields.

Add three optional `JobSnapshot`/jobs JSON metrics:

| Field | Available when | Definition |
| --- | --- | --- |
| `prompt_tokens_per_second` | Prefill completed, measured duration finite and positive | `InferenceStats::promptRate` using actual prompt/cache counts and the frozen prompt duration. |
| `generation_tokens_per_second` | Generation started, denominator finite and positive | Accounted completion tokens divided by elapsed generation seconds; after finish use measured finished seconds. |
| `latency_ms` | Slot acquired | Retained submission-to-slot-acquisition duration, finite and nonnegative. |

Emit JSON null when unavailable. Missing keys from older servers and null both
display a dash. Numeric zero remains numeric: fully cached prompts with a
positive duration have prompt rate zero, and warming/early generation with no
output can have generation rate zero. Zero duration never produces a rate,
even though final telemetry's existing fallback remains zero. Reject invalid,
negative or nonfinite timings/rates. `elapsed_ms` continues to mean submission
wall time, including while waiting. No new scheduler stages or partial-prefill
rates are needed.

Use explicit `steady_clock::time_point` arguments on record publication/read
methods. A private engine clock function, defaulting to `steady_clock::now`,
can be installed through test access for the existing phase timing boundaries
only; do not change affinity, compute demand, scheduling or service clocks.
Use the same sampled boundary time for final duration and progress publication.
This avoids a global clock, sleeps and an engine-polled HTTP getter.

## Deterministic regression approach

Existing `tests/modelSchedulingTests.cpp::SchedulingTestAccess` already constructs
a threadless, backend-free SlotEngine and installs it in ModelRuntime. Its
`schedulingVocabulary` writes and loads a tiny vocabulary-only GGUF with no GPU
devices. `ProductionHandoffTransfersDemandForBothResponsePaths` already invokes
the real scheduler handoff/preparation and completion path for both request
modes. Extend/reuse that infrastructure instead of inventing output counters.
Avoid a second, conflicting definition of the existing friend access struct.

The focused regressions should:

- Parameterize streaming/non-streaming, run production `prepareGeneration` /
  handoff, and feed token IDs through the actual installed `onToken`. Extend the
  synthetic vocabulary with byte fragments and control tokens as necessary.
  Assert successive live counts despite held UTF-8/parser output, ordinary EOG,
  stop/control-token accounting, and unchanged count after `complete` flush.
- Drive production start, `beginGeneration` and `finish` through test access
  with controlled time. Exercise ordinary and already-prefilled cache paths,
  cold/partial/full cache counts, zero-token warming, positive/zero durations,
  and finished-generation snapshots held before scheduler completion.
  A test that only assigns result counters is insufficient.
- Keep two actual handed generations live at once, complete one, reuse its
  slot and deliver a duplicate/late completion. Assert independent snapshots,
  terminal removal on success/error/cancellation, unchanged successful usage/
  history definitions, and deliberate cancelled-history zero rates.
- Have a writer advance production token callbacks while readers snapshot, using
  barriers/held callbacks to check coherent phase/count publication and
  monotonicity without exact machine throughput assertions.
- Exercise `/api/scheduler/jobs` through an owned ephemeral server using
  `registerRoutes`, following `ChatAffinityHttpTest`, or call the linked handler
  directly when network transport adds nothing. Assert explicit null vs numeric
  zero and preserve existing fields. Keep final HTTP accounting assertions via
  `localChatCompletionAccounting` / stream metadata helpers.
- Update `OverviewTest.ActiveRequestsAndDownloads` for numeric API values and add
  missing/null/zero cases. Use `DashboardTest` stepped frames and
  `FixtureDataSource` held/changed responses to prove actual timer-driven
  `pollOverview` updates jobs on successive 2-second polls. Test retained prompt
  rate/latency, changing count/gen rate, and row removal.
- Execute classic JavaScript in a bounded fixture browser with its actual
  `refresh` timer, changing the jobs reply between polls. Verify rendered cells
  and request counts. Reading JavaScript source strings cannot prove rendering
  or polling. The capture harness below supplies a starting point.

For each added/changed test, record the exact Google Test selector (or browser
check selector), narrow production mutation/file/line or unchanged baseline SHA,
isolated command, asserted expected/actual values, and all other failures
observed in its containing suite under that same mutation. Preserve a copy of
uncommitted source before mutating; restore it byte-for-byte and review both
working/index diffs before committing. No regression tests are added or changed
in step 1, so no falsification results are claimed yet.

## Matched visual evidence

Artifacts are outside git at `$MM_TASK_DIR/shots` (`/mm/task/shots` on this run).
The committed `src/dashboard/tests/fixtures/jobs.json` is the common input:
#113 has 412 output tokens, prompt 1000.0 t/s, generation 60.0 t/s, latency
300ms and elapsed 8300ms; queued #114 has zero output and null metrics. Only
these additive fixture keys changed; the production renderers are unchanged.

Native capture:

```sh
mm run --lock renderer -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='OverviewTest.WritesTheWholeOverview:OverviewTest.ActiveRequestsAndDownloads' \
  --shots "$MM_TASK_DIR/shots/before"
```

The matched Overview view is `before/overview-bottom.png`: software llvmpipe,
1280x800, UTC, `FixtureNow=1795392000` (2026-11-23T00:00:00Z), default tabs and
settings, start's 2 frames, then 2 frames at scroll offset 660, then 2 frames
scrolled to bottom. Retain this exact selector, fixture and frame/scroll sequence
for After. Top/middle images are also retained.

Classic capture (uses the already installed external Playwright package, no
new project dependency):

```sh
mm run --lock renderer -- env \
  PLAYWRIGHT_MODULE=/opt/playwright/node_modules/playwright \
  PLAYWRIGHT_BROWSERS_PATH=/opt/playwright/browsers \
  node scripts/captureActiveRequests.cjs "$MM_TASK_DIR/shots/before"
```

The bounded owned HTTP harness serves the unchanged `DASHBOARD_HTML` raw string
and the same repository API fixtures, closes browser/server on exit, and has a
30-second deadline. Browser GPU acceleration is disabled. Screenshot:
`before/classic-active-requests.png`; viewport 1280x800, scale 1, en-US, UTC,
dark, reduced motion, fixed/paused clock 2026-11-23T00:00:00Z, no user setting
changes. The card is scrolled into view and cropped at its bounds. Exact scroll,
browser version, supplied jobs, rendered rows and HTTP requests are recorded in
`classic-capture.json`; baseline scroll is (0, 788). Match these conditions for
After, using the same script and fixture. Captures establish appearance only;
successive-poll assertions still need implementing.

Independent image review (`mm codex-ask`, both PNGs supplied), observed:

> PASS — Both screenshots show all affected headers and cells legibly and
> without clipping, with the expected #113/#114 values and dashes for Prompt
> t/s, Gen t/s, and Latency.

## Step 1 validation

The active mastermind project rules permit CPU builds/tests without a hardware
lock. This host manages `gpu` and `picard`; explicit `mm run --lock builder`
and `--lock renderer` wrappers report those names unmanaged and proceed.
No GPU inference or performance measurements were run.

- `mm run --lock builder -- ./build.sh`: passed, core/server/tests and both
  dashboard sub-builds enabled. Existing linker warning about
  `QgemmU8S8KernelAvx2.S.o` missing `.note.GNU-stack`.
- `BUILD_TESTING:BOOL=ON` and `ARBITERAI_WEB_DASHBOARD:BOOL=ON` verified in
  `build/linux_x64_debug/CMakeCache.txt`.
- `mm run --lock builder -- cmake --build build/linux_x64_debug --target dashboard_native dashboard_web`:
  passed. `cmake/webDashboard.cmake` wires both ExternalProjects;
  `src/dashboard/CMakeLists.txt` shares `dashboard_core` between native and wasm.
- Focused Overview capture command above: 2/2 passed. Both Before tables
  confirmed populated and independently reviewed.
- Classic capture command above: passed; API requests and populated cells
  recorded. No user-run server was used.

- Focused core baseline command:

  ```sh
  ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter='InferenceScheduler*:InferenceJobTest.*:TokenChannelTest.*:ModelSchedulingLifecycleTest.*:ModelSchedulingEstimatorTest.ProductionSamplerProfilesEnablePositiveServiceEstimate:LocalChatCompletionUsageTest.*'
  ```

  Passed 36/36 tests across 7 suites, no skips (8664ms). This includes the
  vocabulary-only production handoff and final usage helpers; no inference.
- Complete dashboard baseline command:

  ```sh
  mm run --lock renderer -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --shots "$MM_TASK_DIR/shots/baseline-suite"
  ```

  Passed 182/182 tests across 16 suites, no skips (150868ms), including the
  responsive Overview geometry and existing real polling cases.
- `node --check scripts/captureActiveRequests.cjs` and `git diff --check`: passed.

The full final repair still requires fresh core/server and native/wasm builds,
normal core tests, complete dashboard tests, After captures and falsification
evidence in step 5.

## Step 2: request-owned production progress

`InferenceJob` allocates one `InferenceProgress`; `handOff` attaches that same
record to its `LlamaGeneration` before engine submission. Direct library jobs
leave `SlotJob::progress` empty. The record is never stored on a reusable slot.
Its mutex protects the entire scalar snapshot, including explicit slot-start,
prompt-finished and finished availability. The provider publishes its existing
successful `State::completionTokens` increments, including stop strings and
Harmony call/return controls; ordinary EOG and empty pieces still do not count.
The callback captures its owning generation by raw pointer, avoiding an ownership
cycle. Attachment is immutable after submit, whose queue lock publishes it.

Scheduler `onStart` publishes the same timestamp as final `inferenceStartTime`
before publishing `Inferring`. `beginGeneration` samples one phase clock for
both the final prompt duration and the progress tuple (actual prompt/cache
counts, duration and generation start). Both ordinary prefill and the cached
fast path already converge there. `finish` freezes the generation duration
before invoking `onFinish`; `finishQueued` freezes a record without inventing a
slot or completed prompt phase. Repeated/late progress publications cannot
change a frozen record. None of these critical sections allocates, logs, calls
callbacks or acquires any other lock. Reading progress under `m_jobsMutex` has
no reverse lock edge. A private engine phase-clock seam leaves the scheduling,
affinity and service clocks unchanged.

`getActiveJobs` now reads the live count from that record. It no longer counts
streaming deltas; final `completionTokens`, result getters, channel completion,
successful telemetry and cancellation's zero-rate history retain their existing
publication paths. Consequently a final writer flush can deliver more text
without adding output tokens. Terminal filtering and job-id completion lookup
remain unchanged. The additive rate/latency API and dashboard rendering are the
following steps.

### Backend-free regression scope

Five new parameterized cases in `tests/modelSchedulingTests.cpp` run in both
response modes. They use production scheduler handoff, real `prepareGeneration`,
the installed provider `onToken`, production engine `beginGeneration`/`finish`
and scheduler completion, final HTTP accounting helpers and telemetry history.
The synthetic vocabulary is loaded with `vocab_only`, no devices or weights;
none of these cases needs a GPU, external model file or user-run server.

- `CountsAccountedTokensDespiteBufferedOutputAndFinalFlush`: successive counts
  while UTF-8 fragments produce no delta, three tokens combined into one delta,
  an empty control piece and ordinary EOG, an incomplete final fragment flushed
  after engine finish, and a counted stop-string token whose text is removed.
  Final ordinary/streaming HTTP accounting agrees with the live count.
- `PublishesAndFreezesMeasuredPhaseBoundaries`: waiting, slot acquisition,
  completed prefill, active generation and held completion. Tests cold/partial/
  equal-cache inputs, positive/zero prompt durations, warming and positive/zero
  generation durations. The finish callback itself observes frozen timing;
  successful final HTTP timings and telemetry agree with the progress source.
- `IndependentJobsStayRemovedAfterTerminalCallbacksAndSlotReuse`: queued
  cancellation and two simultaneous actual handed generations; success/error/
  cancellation removal, slot reuse, duplicate completion and a late old token
  callback. Independent counts/cache data remain intact. Cancelled history
  keeps all three deliberate zero rates.
- `ParserAndHarmonyControlTokensShareFinalAccounting`: one token split into
  reasoning/content by the real think-tag parser, and each Harmony stop control
  counted by the provider's dedicated branch, including final usage agreement.
- `ConcurrentReadersSeeCoherentProductionProgress`: a writer thread executes
  real prefill/token publication while barrier-driven readers obtain 64
  successive record and scheduler snapshots. Each sees the complete measured
  phase tuple and corresponding monotonically advancing count. A five-second
  wait is only a deadlock watchdog, not a timing assertion.

The phase seam supplies successful prefill's inputs without a backend decode;
it does not claim to test KV reuse selection. In particular, equal-cache input
exercises the progress contract without changing the production text cache's
fresh-logit policy. Existing real cache/speculative integration tests retain
their current coverage and optional model requirements. Existing tests using
`schedulingVocabulary()` get the identical original seven-token vocabulary;
only these new cases request its additional byte/parser/control pieces.

### Step 2 falsification recipes (all ten parameter instances)
All recipes below were executed against the step 2 implementation before its
commit. Each isolated command exited 1 with an executed test assertion; each
containing command ran all 39 tests in the same file. The containing selector
is `ModelScheduling*:ResponseModes/LiveInferenceProgressTest.*`. Other failures
below are measured from that containing run, excluding the named test. All
mutations were restored byte-for-byte from saved originals, checked with SHA-256.
No mutation remains in the working tree or index. No test claims an exception.
The initial fixture-identity/queue-withdrawal setup mistakes were corrected before
these runs and are not counted as falsification.
Full JSON assertion records and individual/build/containing logs are retained
outside git under `$MM_TASK_DIR/step2-falsification`; `report.json` indexes them.
The precise replacements below are sufficient to replay without those artifacts.
`/0` is non-streaming and `/1` is streaming.

Mutation `buffered`, `src/arbiterAI/providers/llama.cpp:1356`:

```cpp
        if(job->progress)
            job->progress->countedToken(state->completionTokens);
        return state->writer.write(tokenText, token);
```

becomes

```cpp
        if(job->progress&&token!=7)
            job->progress->countedToken(state->completionTokens);
        return state->writer.write(tokenText, token);
```

Containing command (executed with the same mutation):

```sh
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ModelScheduling*:ResponseModes/LiveInferenceProgressTest.*' --gtest_output=json:/mm/task/step2-falsification/buffered-suite.json
```

Test: `ResponseModes/LiveInferenceProgressTest.CountsAccountedTokensDespiteBufferedOutputAndFinalFlush/0`

- Break: mutation `buffered` above.
- Isolated command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/LiveInferenceProgressTest.CountsAccountedTokensDespiteBufferedOutputAndFinalFlush/0 --gtest_output=json:/mm/task/step2-falsification/buffered-CountsAccountedTokensDespiteBufferedOutputAndFinalFlush-0.json`
- Failed at the claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:759
Expected equality of these values:
  liveCount(job->id)
    Which is: 0
  1
```

- Also failed: `ResponseModes/LiveInferenceProgressTest.CountsAccountedTokensDespiteBufferedOutputAndFinalFlush/1`.

Test: `ResponseModes/LiveInferenceProgressTest.CountsAccountedTokensDespiteBufferedOutputAndFinalFlush/1`

- Break: mutation `buffered` above.
- Isolated command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/LiveInferenceProgressTest.CountsAccountedTokensDespiteBufferedOutputAndFinalFlush/1 --gtest_output=json:/mm/task/step2-falsification/buffered-CountsAccountedTokensDespiteBufferedOutputAndFinalFlush-1.json`
- Failed at the claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:759
Expected equality of these values:
  liveCount(job->id)
    Which is: 0
  1
```

- Also failed: `ResponseModes/LiveInferenceProgressTest.CountsAccountedTokensDespiteBufferedOutputAndFinalFlush/0`.

Mutation `phase`, `src/arbiterAI/slotEngine.cpp:1701`:

```cpp
            slot.job->promptTimeMs, now);
```

becomes

```cpp
            0.0, now);
```

Containing command (executed with the same mutation):

```sh
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ModelScheduling*:ResponseModes/LiveInferenceProgressTest.*' --gtest_output=json:/mm/task/step2-falsification/phase-suite.json
```

Test: `ResponseModes/LiveInferenceProgressTest.PublishesAndFreezesMeasuredPhaseBoundaries/0`

- Break: mutation `phase` above.
- Isolated command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/LiveInferenceProgressTest.PublishesAndFreezesMeasuredPhaseBoundaries/0 --gtest_output=json:/mm/task/step2-falsification/phase-PublishesAndFreezesMeasuredPhaseBoundaries-0.json`
- Failed at the claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:850
Expected equality of these values:
  generating.promptTimeMs
    Which is: 0
  duration
    Which is: 200
Google Test trace:
/app/tests/modelSchedulingTests.cpp:826: 0/200/0
```

- Also failed: `ResponseModes/LiveInferenceProgressTest.PublishesAndFreezesMeasuredPhaseBoundaries/1`, `ResponseModes/LiveInferenceProgressTest.ConcurrentReadersSeeCoherentProductionProgress/0`, `ResponseModes/LiveInferenceProgressTest.ConcurrentReadersSeeCoherentProductionProgress/1`.

Test: `ResponseModes/LiveInferenceProgressTest.PublishesAndFreezesMeasuredPhaseBoundaries/1`

- Break: mutation `phase` above.
- Isolated command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/LiveInferenceProgressTest.PublishesAndFreezesMeasuredPhaseBoundaries/1 --gtest_output=json:/mm/task/step2-falsification/phase-PublishesAndFreezesMeasuredPhaseBoundaries-1.json`
- Failed at the claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:850
Expected equality of these values:
  generating.promptTimeMs
    Which is: 0
  duration
    Which is: 200
Google Test trace:
/app/tests/modelSchedulingTests.cpp:826: 0/200/0
```

- Also failed: `ResponseModes/LiveInferenceProgressTest.PublishesAndFreezesMeasuredPhaseBoundaries/0`, `ResponseModes/LiveInferenceProgressTest.ConcurrentReadersSeeCoherentProductionProgress/0`, `ResponseModes/LiveInferenceProgressTest.ConcurrentReadersSeeCoherentProductionProgress/1`.

Test: `ResponseModes/LiveInferenceProgressTest.ConcurrentReadersSeeCoherentProductionProgress/0`

- Break: mutation `phase` above.
- Isolated command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/LiveInferenceProgressTest.ConcurrentReadersSeeCoherentProductionProgress/0 --gtest_output=json:/mm/task/step2-falsification/phase-ConcurrentReadersSeeCoherentProductionProgress-0.json`
- Failed at the claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:1037
Expected equality of these values:
  progress.promptTimeMs
    Which is: 0
  200
```

- Also failed: `ResponseModes/LiveInferenceProgressTest.PublishesAndFreezesMeasuredPhaseBoundaries/0`, `ResponseModes/LiveInferenceProgressTest.PublishesAndFreezesMeasuredPhaseBoundaries/1`, `ResponseModes/LiveInferenceProgressTest.ConcurrentReadersSeeCoherentProductionProgress/1`.

Test: `ResponseModes/LiveInferenceProgressTest.ConcurrentReadersSeeCoherentProductionProgress/1`

- Break: mutation `phase` above.
- Isolated command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/LiveInferenceProgressTest.ConcurrentReadersSeeCoherentProductionProgress/1 --gtest_output=json:/mm/task/step2-falsification/phase-ConcurrentReadersSeeCoherentProductionProgress-1.json`
- Failed at the claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:1037
Expected equality of these values:
  progress.promptTimeMs
    Which is: 0
  200
```

- Also failed: `ResponseModes/LiveInferenceProgressTest.PublishesAndFreezesMeasuredPhaseBoundaries/0`, `ResponseModes/LiveInferenceProgressTest.PublishesAndFreezesMeasuredPhaseBoundaries/1`, `ResponseModes/LiveInferenceProgressTest.ConcurrentReadersSeeCoherentProductionProgress/0`.

Mutation `freeze`, `src/arbiterAI/inferenceProgress.h:61`:

```cpp
        if(!m_snapshot.finished)
            m_snapshot.completionTokens=count;
```

becomes

```cpp
        if(true)
            m_snapshot.completionTokens=count;
```

Containing command (executed with the same mutation):

```sh
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ModelScheduling*:ResponseModes/LiveInferenceProgressTest.*' --gtest_output=json:/mm/task/step2-falsification/freeze-suite.json
```

Test: `ResponseModes/LiveInferenceProgressTest.IndependentJobsStayRemovedAfterTerminalCallbacksAndSlotReuse/0`

- Break: mutation `freeze` above.
- Isolated command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/LiveInferenceProgressTest.IndependentJobsStayRemovedAfterTerminalCallbacksAndSlotReuse/0 --gtest_output=json:/mm/task/step2-falsification/freeze-IndependentJobsStayRemovedAfterTerminalCallbacksAndSlotReuse-0.json`
- Failed at the claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:938
Expected equality of these values:
  first->progress->snapshot().completionTokens
    Which is: 2
  1
Google Test trace:
/app/tests/modelSchedulingTests.cpp:896: 0
```

- Also failed: `ResponseModes/LiveInferenceProgressTest.IndependentJobsStayRemovedAfterTerminalCallbacksAndSlotReuse/1`.

Test: `ResponseModes/LiveInferenceProgressTest.IndependentJobsStayRemovedAfterTerminalCallbacksAndSlotReuse/1`

- Break: mutation `freeze` above.
- Isolated command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/LiveInferenceProgressTest.IndependentJobsStayRemovedAfterTerminalCallbacksAndSlotReuse/1 --gtest_output=json:/mm/task/step2-falsification/freeze-IndependentJobsStayRemovedAfterTerminalCallbacksAndSlotReuse-1.json`
- Failed at the claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:938
Expected equality of these values:
  first->progress->snapshot().completionTokens
    Which is: 2
  1
Google Test trace:
/app/tests/modelSchedulingTests.cpp:896: 0
```

- Also failed: `ResponseModes/LiveInferenceProgressTest.IndependentJobsStayRemovedAfterTerminalCallbacksAndSlotReuse/0`.

Mutation `harmony`, `src/arbiterAI/providers/llama.cpp:1338`:

```cpp
                job->progress->countedToken(state->completionTokens);
            return true;
```

becomes

```cpp
                job->progress->countedToken(state->completionTokens-1);
            return true;
```

Containing command (executed with the same mutation):

```sh
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ModelScheduling*:ResponseModes/LiveInferenceProgressTest.*' --gtest_output=json:/mm/task/step2-falsification/harmony-suite.json
```

Test: `ResponseModes/LiveInferenceProgressTest.ParserAndHarmonyControlTokensShareFinalAccounting/0`

- Break: mutation `harmony` above.
- Isolated command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/LiveInferenceProgressTest.ParserAndHarmonyControlTokensShareFinalAccounting/0 --gtest_output=json:/mm/task/step2-falsification/harmony-ParserAndHarmonyControlTokensShareFinalAccounting-0.json`
- Failed at the claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:978
Expected equality of these values:
  liveCount(job->id)
    Which is: 1
  2
Google Test trace:
/app/tests/modelSchedulingTests.cpp:968: 11
/app/tests/modelSchedulingTests.cpp:967: harmony
```

- Also failed: `ResponseModes/LiveInferenceProgressTest.ParserAndHarmonyControlTokensShareFinalAccounting/1`.

Test: `ResponseModes/LiveInferenceProgressTest.ParserAndHarmonyControlTokensShareFinalAccounting/1`

- Break: mutation `harmony` above.
- Isolated command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/LiveInferenceProgressTest.ParserAndHarmonyControlTokensShareFinalAccounting/1 --gtest_output=json:/mm/task/step2-falsification/harmony-ParserAndHarmonyControlTokensShareFinalAccounting-1.json`
- Failed at the claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:978
Expected equality of these values:
  liveCount(job->id)
    Which is: 1
  2
Google Test trace:
/app/tests/modelSchedulingTests.cpp:968: 11
/app/tests/modelSchedulingTests.cpp:967: harmony
```

- Also failed: `ResponseModes/LiveInferenceProgressTest.ParserAndHarmonyControlTokensShareFinalAccounting/0`.

### Step 2 restored validation

- `mm run --lock builder -- ./build.sh`: passed after all mutations were
  restored (core, server, test binary and enabled dashboard sub-builds).
- `mm run --lock builder -- cmake --build build/linux_x64_debug --target dashboard_native dashboard_web`:
  passed explicitly. Both `BUILD_TESTING` and `ARBITERAI_WEB_DASHBOARD` remain ON.
- Restored containing-file command without mutation: 39/39 passed, no skips.
- Restored focused core/server-accounting command:

  ```sh
  ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter='InferenceScheduler*:InferenceJobTest.*:TokenChannelTest.*:ModelScheduling*:ResponseModes/LiveInferenceProgressTest.*:LocalChatCompletionUsageTest.*'
  ```

  Passed 65/65 across nine suites, no skips (5451ms). This includes the ten new
  parameter instances, all existing scheduling tests, scheduler/channel tests
  and successful final HTTP accounting regressions.
- `git diff --check` passed; source SHA-256 comparisons against every saved
  pre-mutation file passed. Working/index diffs were inspected before commit.
- No GPU inference or performance measurement was used. Builder wrappers report
  the lock unmanaged, consistent with the active skill's CPU-build permission.
  The existing linker `.note.GNU-stack` warning remains unchanged.

Step 2 does not change a renderer or its tests. Full core and dashboard suites,
actual API rate/latency assertions, actual successive UI polls and matched After
images remain required in the following steps; this is not final repair signoff.

## Step 3 — additive jobs API and server rate semantics

`JobSnapshot` now carries optional `promptTokensPerSecond`,
`generationTokensPerSecond` and `latencyMs`. `/api/scheduler/jobs` always emits
these as `prompt_tokens_per_second`, `generation_tokens_per_second` and
`latency_ms`, with explicit JSON null for unavailable values. Existing fields,
terminal filtering and final metadata/history publication remain intact.

`getActiveJobs` takes one coherent `InferenceProgress::Snapshot` for each job.
It calculates prompt throughput with `InferenceStats::promptRate` only after a
completed prompt phase, excluding cached tokens and retaining the measured
prefill duration. Generation throughput uses that snapshot's authoritative
count, generation start and either the snapshot's frozen finished duration or
elapsed generation time. Slot latency uses the published slot timestamp and
submission timestamp; it never reads mutable final-only `inferenceStartTime`.
The availability guards reject negative, zero-denominator and nonfinite rates
or measurements. Numeric zero remains available for positive-duration phases
with no processed/output work and for measured zero slot latency. Total elapsed
remains submission wall time, bounded below by zero.

The only extra test seam is private scheduler `m_snapshotNow`, defaulting to
`steady_clock::now`. `SchedulingTestAccess` installs it before an owned HTTP
listener begins requests and resets it after stopping/joining the listener.
The seam affects dashboard snapshot time only; engine, service, scheduling and
final accounting clocks are untouched. HTTP polling does not poll the engine.

### Step 3 regression coverage

Three new tests, each parameterized as `/0` non-streaming and `/1` streaming,
run in `ResponseModes/JobsProgressHttpTest` in `tests/modelSchedulingTests.cpp`.
They inherit the production-callback/vocabulary-only setup from step 2 and own
an ephemeral two-worker HTTP server with `registerRoutes`; no user-run server,
GPU inference or external model is needed. Each poll actually requests the
registered `/api/scheduler/jobs` endpoint and checks agreement with the
`JobSnapshot` optionals (including availability, so JSON's nonfinite-to-null
conversion cannot conceal an invalid available C++ metric).

- `SuccessivePollsUseMeasuredPhasesAndFrozenFinalRates`: cold, partial and equal
  cache inputs; slot/prefill/generation transitions; positive prompt duration;
  negative/zero/positive elapsed generation time; numeric zero before output;
  successive production token callbacks buffering three UTF-8 fragments into
  one delta; count/rate advancement; unchanged prompt rate and latency; total
  elapsed; held completion with frozen generation rate; row removal and exact
  agreement with successful final HTTP accounting and telemetry definitions.
- `AvailabilityDistinguishesUnknownInvalidAndMeasuredZero`: queued, tokenizing,
  waiting and prefill nulls; zero-duration prefill; positive-duration fully
  cached prompt rate zero; zero-output generation rate zero; zero-token warming
  with frozen zero generation duration; measured zero latency; stopped scheduler
  returns `[]`. Explicit defensive writer inputs cover negative/NaN/infinite/
  underflowing denominators and invalid cache counts, without undefined clock
  conversions; future submission input confirms no negative latency/elapsed.
  These invalid-input subcases intentionally call the progress publication API
  directly; ordinary phase and every output count in the other subcases use
  production handoff/provider/engine callbacks.
- `IndependentJobsAndTerminalFilteringSurviveHeldCompletions`: two handed jobs
  with independent counts and rates; success/failure/cancellation; held callback
  removal; slot reuse; failure during prefill without invented rates; late token
  and completion callbacks cannot resurrect the old row; the other job continues
  updating; cancelled history retains its deliberate zero rates.

The initial harness run revealed `bad_function_call` in the late-completion
simulation because engine finish moves `onFinish`. The test now saves the
callback before finish, matching the established step-2 pattern. That harness
exception and an earlier GTest macro-comma compilation correction are not
falsification evidence. Only assertion failures from the narrow restored
production mutations below count.

### Step 3 falsification recipes
Parent commit: `2b6313a`. The following mutations were applied individually
to the completed step-3 production code, compiled successfully, and run
against each named test alone and then its entire 45-test containing file.
Each assertion failure below was observed; no build/collection/harness
failure is counted. Full logs, GTest JSON, source backups and machine-readable
records remain at `/mm/task/step3-falsification`. All source files were
restored byte-for-byte with SHA-256 verification after each mutation.
All six new parameter instances are falsified; no exception is claimed.

Mutation `freeze`, `src/arbiterAI/inferenceScheduler.cpp:426`:

```cpp
const double generationMs=progress.finished?progress.generationTimeMs:
                std::chrono::duration<double, std::milli>(now-progress.generationStart).count();
```

becomes

```cpp
const double generationMs=
                std::chrono::duration<double, std::milli>(now-progress.generationStart).count();
```

Isolated build command (successful with this mutation):

```sh
mm run --lock builder -- cmake --build build/linux_x64_debug --target arbiterai_tests
```

Containing-file command (executed with the same mutation):

```sh
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ModelScheduling*:ResponseModes/LiveInferenceProgressTest.*:ResponseModes/JobsProgressHttpTest.*' --gtest_output=json:/mm/task/step3-falsification/freeze-suite.json
```

Measured: 45 tests ran; 4 failed.

Test: `ResponseModes/JobsProgressHttpTest.SuccessivePollsUseMeasuredPhasesAndFrozenFinalRates/0`

- Break: mutation `freeze` above.
- Isolated command:

  ```sh
  ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/JobsProgressHttpTest.SuccessivePollsUseMeasuredPhasesAndFrozenFinalRates/0 --gtest_output=json:/mm/task/step3-falsification/freeze-0.json
  ```

- Failed at its claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:1178
Expected equality of these values:
  item["generation_tokens_per_second"]
    Which is: 0.2857142857142857
  6.0
    Which is: 6
Google Test trace:
/app/tests/modelSchedulingTests.cpp:1143: 0
```

- Also failed (measured in the containing-file run): `ResponseModes/JobsProgressHttpTest.SuccessivePollsUseMeasuredPhasesAndFrozenFinalRates/1`, `ResponseModes/JobsProgressHttpTest.AvailabilityDistinguishesUnknownInvalidAndMeasuredZero/0`, `ResponseModes/JobsProgressHttpTest.AvailabilityDistinguishesUnknownInvalidAndMeasuredZero/1`.

Test: `ResponseModes/JobsProgressHttpTest.SuccessivePollsUseMeasuredPhasesAndFrozenFinalRates/1`

- Break: mutation `freeze` above.
- Isolated command:

  ```sh
  ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/JobsProgressHttpTest.SuccessivePollsUseMeasuredPhasesAndFrozenFinalRates/1 --gtest_output=json:/mm/task/step3-falsification/freeze-1.json
  ```

- Failed at its claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:1178
Expected equality of these values:
  item["generation_tokens_per_second"]
    Which is: 0.2857142857142857
  6.0
    Which is: 6
Google Test trace:
/app/tests/modelSchedulingTests.cpp:1143: 0
```

- Also failed (measured in the containing-file run): `ResponseModes/JobsProgressHttpTest.SuccessivePollsUseMeasuredPhasesAndFrozenFinalRates/0`, `ResponseModes/JobsProgressHttpTest.AvailabilityDistinguishesUnknownInvalidAndMeasuredZero/0`, `ResponseModes/JobsProgressHttpTest.AvailabilityDistinguishesUnknownInvalidAndMeasuredZero/1`.

Mutation `zero`, `src/server/routes.cpp:4449`:

```cpp
{"latency_ms", j.latencyMs?nlohmann::json(*j.latencyMs):nlohmann::json(nullptr)}
```

becomes

```cpp
{"latency_ms", j.latencyMs&&*j.latencyMs>0.0?nlohmann::json(*j.latencyMs):nlohmann::json(nullptr)}
```

Isolated build command (successful with this mutation):

```sh
mm run --lock builder -- cmake --build build/linux_x64_debug --target arbiterai_tests
```

Containing-file command (executed with the same mutation):

```sh
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ModelScheduling*:ResponseModes/LiveInferenceProgressTest.*:ResponseModes/JobsProgressHttpTest.*' --gtest_output=json:/mm/task/step3-falsification/zero-suite.json
```

Measured: 45 tests ran; 2 failed.

Test: `ResponseModes/JobsProgressHttpTest.AvailabilityDistinguishesUnknownInvalidAndMeasuredZero/0`

- Break: mutation `zero` above.
- Isolated command:

  ```sh
  ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/JobsProgressHttpTest.AvailabilityDistinguishesUnknownInvalidAndMeasuredZero/0 --gtest_output=json:/mm/task/step3-falsification/zero-0.json
  ```

- Failed at its claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:1220
Expected equality of these values:
  row(job->id)["latency_ms"]
    Which is: null
  0.0
    Which is: 0
Google Test trace:
/app/tests/modelSchedulingTests.cpp:1212: 0/0
```

- Also failed (measured in the containing-file run): `ResponseModes/JobsProgressHttpTest.AvailabilityDistinguishesUnknownInvalidAndMeasuredZero/1`.

Test: `ResponseModes/JobsProgressHttpTest.AvailabilityDistinguishesUnknownInvalidAndMeasuredZero/1`

- Break: mutation `zero` above.
- Isolated command:

  ```sh
  ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/JobsProgressHttpTest.AvailabilityDistinguishesUnknownInvalidAndMeasuredZero/1 --gtest_output=json:/mm/task/step3-falsification/zero-1.json
  ```

- Failed at its claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:1220
Expected equality of these values:
  row(job->id)["latency_ms"]
    Which is: null
  0.0
    Which is: 0
Google Test trace:
/app/tests/modelSchedulingTests.cpp:1212: 0/0
```

- Also failed (measured in the containing-file run): `ResponseModes/JobsProgressHttpTest.AvailabilityDistinguishesUnknownInvalidAndMeasuredZero/0`.

Mutation `independent`, `src/arbiterAI/inferenceScheduler.cpp:432`:

```cpp
snap.generationTokensPerSecond=rate;
```

becomes

```cpp
snap.generationTokensPerSecond=result.empty()?rate:result.front().generationTokensPerSecond;
```

Isolated build command (successful with this mutation):

```sh
mm run --lock builder -- cmake --build build/linux_x64_debug --target arbiterai_tests
```

Containing-file command (executed with the same mutation):

```sh
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ModelScheduling*:ResponseModes/LiveInferenceProgressTest.*:ResponseModes/JobsProgressHttpTest.*' --gtest_output=json:/mm/task/step3-falsification/independent-suite.json
```

Measured: 45 tests ran; 2 failed.

Test: `ResponseModes/JobsProgressHttpTest.IndependentJobsAndTerminalFilteringSurviveHeldCompletions/0`

- Break: mutation `independent` above.
- Isolated command:

  ```sh
  ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/JobsProgressHttpTest.IndependentJobsAndTerminalFilteringSurviveHeldCompletions/0 --gtest_output=json:/mm/task/step3-falsification/independent-0.json
  ```

- Failed at its claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:1299
Expected equality of these values:
  row(second->id)["generation_tokens_per_second"]
    Which is: 2.0
  4.0
    Which is: 4
Google Test trace:
/app/tests/modelSchedulingTests.cpp:1283: 0
```

- Also failed (measured in the containing-file run): `ResponseModes/JobsProgressHttpTest.IndependentJobsAndTerminalFilteringSurviveHeldCompletions/1`.

Test: `ResponseModes/JobsProgressHttpTest.IndependentJobsAndTerminalFilteringSurviveHeldCompletions/1`

- Break: mutation `independent` above.
- Isolated command:

  ```sh
  ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ResponseModes/JobsProgressHttpTest.IndependentJobsAndTerminalFilteringSurviveHeldCompletions/1 --gtest_output=json:/mm/task/step3-falsification/independent-1.json
  ```

- Failed at its claimed assertion:

```text
/app/tests/modelSchedulingTests.cpp:1299
Expected equality of these values:
  row(second->id)["generation_tokens_per_second"]
    Which is: 2.0
  4.0
    Which is: 4
Google Test trace:
/app/tests/modelSchedulingTests.cpp:1283: 0
```

- Also failed (measured in the containing-file run): `ResponseModes/JobsProgressHttpTest.IndependentJobsAndTerminalFilteringSurviveHeldCompletions/0`.

### Step 3 restored validation

After all three mutations were restored and their original SHA-256 hashes
verified again:

- `mm run --lock builder -- ./build.sh`: passed (core, server, tests and enabled
  dashboard sub-builds). Log: `/mm/task/step3-restored-build.log`.
- `mm run --lock builder -- cmake --build build/linux_x64_debug --target dashboard_native dashboard_web`:
  passed explicitly. Both `BUILD_TESTING:BOOL=ON` and
  `ARBITERAI_WEB_DASHBOARD:BOOL=ON` were verified in CMakeCache. Log:
  `/mm/task/step3-dashboard-build.log`.
- Restored focused core/server command:

  ```sh
  ./build/linux_x64_debug/arbiterai_tests --gtest_filter='InferenceScheduler*:InferenceJobTest.*:TokenChannelTest.*:ModelScheduling*:ResponseModes/LiveInferenceProgressTest.*:ResponseModes/JobsProgressHttpTest.*:LocalChatCompletionUsageTest.*' --gtest_output=json:/mm/task/step3-restored-tests.json
  ```

  Passed **71/71 across ten suites**, no skips (5575ms), including all 45 tests
  from the new tests' containing file. Log:
  `/mm/task/step3-restored-tests.log`.
- `git diff --check` passed. Working and staged source diffs were inspected;
  no mutation remains. There was no GPU inference, rendering or performance
  measurement. Builder wrappers reported that the lock is unmanaged on this
  host, consistent with the active skill's CPU-build permission. The existing
  linker `.note.GNU-stack` warning is unchanged.

Step 3 changes the API and its documentation, not a renderer or polling cadence.
The populated baseline images remain unchanged. Both dashboard implementations,
actual successive timer-driven UI polls, full core/dashboard suites and matched
After images with independent image review remain required in steps 4 and 5.

## Step 4 — both renderers and actual successive polls (2026-12-20)

This run resumed at automatically preserved commit `283b67b8298c4a9579060b4a72392806a65eb8e5`.
It contained the interrupted run's classic renderer, draft UI tests and harness
refactor, but native production still had its original placeholders. This run
reviewed and executed that work, implemented native formatting, and measured the
falsifications below anew. No test in this step depends on a model or inference.

Both renderers read `prompt_tokens_per_second`, `generation_tokens_per_second`
and `latency_ms` directly from each jobs reply. Rates have one decimal place;
latency reuses each view's existing milliseconds/seconds/minutes formatter.
Missing and null values display the view's existing dash; numeric zero displays
`0.0` or `0ms`. The formatters also reject nonnumeric, negative and nonfinite
inputs. Output remains the API's `completion_tokens`. No polling, layout, gweni
version or global statistic changes were needed. The numeric/null fixture added
in step 1 is reused without alteration.

The native app regression drives real `DashboardApp::pollOverview` through
stepped frames: waiting with older-server absent fields, acquired slot/prefill
with zero latency, then output 2 and 6 with generation rates 4.0 and 3.0. Prompt
rate and latency stay fixed while elapsed changes from 9.0s to 11.0s. It checks
one request each two-second interval, unchanged queued second row, held replies,
retention after an unsuccessful jobs poll, and successive row removals.
`scripts/testActiveRequests.cjs` executes the actual classic HTML/JavaScript in
a browser against an owned ephemeral HTTP fixture server. Its two tests check
formatting/availability and successive real timer refreshes with output/rate
changes, fixed prompt/latency, independent queued row and removal. The harness
closes browser and server in `finally`; it never starts arbiterAI-server.

### Falsification recipes for every added or changed UI test

Logs from this run are under `/mm/task/step4-falsification`. The native baseline
runs occurred **before** editing `overviewPanel.cpp`. Its production bytes at
HEAD `283b67b` matched `e875c72806ea77d3906e4bbaa991c675b4cedb41` exactly,
SHA-256 `fe816ff2df1226b4ce7a76e4a3a5dc959667d6ad74c169e84c081f2fcb1929db`.
Only the new tests were present against that unchanged native renderer.
Rebuild before replaying native baseline selections:

```sh
mm run --lock builder -- cmake --build build/linux_x64_debug --target dashboard_native
```

1. **`OverviewTest.ActiveRequestsAndDownloads`** (changed assertion).
   Baseline: unchanged native production at the SHA above,
   `src/dashboard/panels/overviewPanel.cpp:448`, timing cells `"-", "-", "-"`.
   Isolated command:

   ```sh
   mm run --lock renderer -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
     --gtest_filter=OverviewTest.ActiveRequestsAndDownloads \
     --shots /mm/task/shots/step4-baseline-check
   ```

   Observed assertion at `overviewTests.cpp:668`: expected row
   `{"#113","gpt-oss-120b","Inferring","15,234","412","1000.0","60.0","300ms","8.3s"}`,
   actual same row with `"-","-","-"` in the three metric cells.
   Isolated log: `native-populated-baseline.log`. Containing run:

   ```sh
   mm run --lock renderer -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
     --gtest_filter='OverviewTest.*' --shots /mm/task/shots/step4-baseline-check
   ```

   Measured 23 tests: 21 passed, this test and
   `OverviewTest.ActiveRequestMetricsDistinguishUnknownAndZero` failed.
   Log: `native-overview-suite-baseline.log`.

2. **`OverviewTest.ActiveRequestMetricsDistinguishUnknownAndZero`**.
   Same unchanged native baseline. Isolated command:

   ```sh
   mm run --lock renderer -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
     --gtest_filter=OverviewTest.ActiveRequestMetricsDistinguishUnknownAndZero \
     --shots /mm/task/shots/step4-baseline-check
   ```

   Observed assertions at `overviewTests.cpp:705`: expected
   `{"12.3","12.3","12ms"}`, `{"0.0","0.0","0ms"}`,
   `{"1260.0","1260.0","1.3s"}` and `{"61000.0","61000.0","1m 1s"}`;
   actual `{"-","-","-"}` for each. Null/missing cases still passed.
   Isolated log: `native-availability-baseline.log`. Same measured 23-test
   containing command as recipe 1: the only other failure was
   `OverviewTest.ActiveRequestsAndDownloads`.

3. **`DashboardTest.ActiveRequestsAdvanceThroughSuccessiveTimerPolls`**.
   Same unchanged native baseline. Isolated command:

   ```sh
   mm run --lock renderer -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
     --gtest_filter=DashboardTest.ActiveRequestsAdvanceThroughSuccessiveTimerPolls \
     --shots /mm/task/shots/step4-baseline-check
   ```

   Observed assertion at `appTests.cpp:197`: after the second timer poll,
   latency expected `"0ms"`, actual `"-"`. Later prompts expected `"1000.0"`
   and generations `"4.0"` then `"3.0"`, actual `"-"`. Request counts, output
   updates, held replies and removals still passed.
   Isolated log: `native-poll-baseline.log`. Containing command:

   ```sh
   mm run --lock renderer -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
     --gtest_filter='DashboardTest.*:DirectLinks/*' \
     --shots /mm/task/shots/step4-baseline-check
   ```

   Measured 55 tests, 54 passed; **no other failures**.
   Log: `native-app-suite-baseline.log`.

The classic recipes use a narrow reversible production mutation at
`src/server/dashboard.h:1727-1729`: replace each of
`${formatJobMetric(j.prompt_tokens_per_second)}`,
`${formatJobMetric(j.generation_tokens_per_second)}` and
`${formatJobMetric(j.latency_ms, true)}` with literal `—`, restoring the old
three placeholder cells. No other renderer, output, lifecycle or timer code is
changed. The browser reads this production header directly, so no rebuild is
needed. All commands below use:

```sh
export PLAYWRIGHT_MODULE=/opt/playwright/node_modules/playwright
export PLAYWRIGHT_BROWSERS_PATH=/opt/playwright/browsers
```

4. **`ClassicMetricsAvailabilityAndFormatting`**. Mutation as above.
   Isolated command:

   ```sh
   mm run --lock renderer -- node --test \
     --test-name-pattern=ClassicMetricsAvailabilityAndFormatting scripts/testActiveRequests.cjs
   ```

   Observed assertion at `testActiveRequests.cjs:31`: expected
   `["412","1000.0","60.0","300ms"]`, actual `["412","—","—","—"]`.
   Isolated log: `classic-format-mutation.log`. Containing command:

   ```sh
   mm run --lock renderer -- node --test scripts/testActiveRequests.cjs
   ```

   Measured both tests failing at their metric assertions; the only other
   failure was `ClassicSuccessiveTimerPolls`.
   Log: `classic-suite-mutation.log`.

5. **`ClassicSuccessiveTimerPolls`**. Same mutation. Isolated command:

   ```sh
   mm run --lock renderer -- node --test \
     --test-name-pattern=ClassicSuccessiveTimerPolls scripts/testActiveRequests.cjs
   ```

   Observed assertion at `testActiveRequests.cjs:70`: after slot acquisition,
   expected `["0","—","—","250ms"]`, actual `["0","—","—","—"]`.
   Waiting-state and cadence assertions passed before this failure.
   Isolated log: `classic-poll-mutation.log`. Same measured two-test containing
   command as recipe 4: only other failure
   `ClassicMetricsAvailabilityAndFormatting`.

The classic header was saved before mutation and restored byte-for-byte in
`finally`, verified SHA-256
`426e74d3bf4fc3377a7a6d9691188e76cc47535fe964618a6b108b7f2fa966e9`.
The native baseline runs needed no mutation. No production break remains.
Every added/changed test in this step has an observed assertion failure;
there are no unfalsifiable-test exceptions.

### Step 4 checks and matched visual evidence

- `BUILD_TESTING=ON` and `ARBITERAI_WEB_DASHBOARD=ON` verified in CMakeCache.
  Inspected both `cmake/webDashboard.cmake` and `src/dashboard/CMakeLists.txt`:
  the same `dashboard_core` renderer builds for native tests and WebAssembly.
- `mm run --lock builder -- cmake --build build/linux_x64_debug --target dashboard_native dashboard_web`:
  passed; `step4-renderer-build.log`.
- `mm run --lock builder -- ./build.sh`: passed, including core/server/tests
  and embedding the new WebAssembly assets; `step4-full-build.log`.
- Restored focused native filter
  `OverviewTest.ActiveRequestsAndDownloads:OverviewTest.ActiveRequestMetricsDistinguishUnknownAndZero:DashboardTest.ActiveRequestsAdvanceThroughSuccessiveTimerPolls`:
  3/3 passed, no skips; `step4-focused-restored.log`.
- Restored `node --test scripts/testActiveRequests.cjs` in the environment
  above: 2/2 passed, no skips; `step4-classic-tests-restored.log`.
- `mm run --lock renderer -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --shots /mm/task/shots/step4-after`:
  complete dashboard suite passed **184/184 across 16 suites**, no skips,
  167249ms; `step4-dashboard-all.log`. This includes the responsive viewport
  and resize regressions. Builder/renderer wrappers reported those locks
  unmanaged on this host; native headless rendering uses software llvmpipe.
  No GPU inference or performance measurement was used.

Matched After previews are `/mm/task/shots/step4-after/overview-bottom.png` and
`classic-active-requests.png`. Native uses the unchanged
`OverviewTest.WritesTheWholeOverview` capture sequence (1280x800, FixtureNow,
six frames, bottom scroll) exactly as step 1. Classic uses the same capture
command from step 1 with output `/mm/task/shots/step4-after`; metadata comparison
asserted identical viewport, fixed clock, browser version, supplied jobs
(including numeric/null metrics) and scroll `(0,788)`. No settings changed.
Both images were opened before reporting.

Independent image review command:

```sh
mm codex-ask "Review these matched Before/After UI pairs. Images 1 and 2 are Overview Before then After; images 3 and 4 are classic Before then After. Active Requests job #113 must retain Output=412 and now show Prompt t/s=1000.0, Gen t/s=60.0, Latency=300ms; queued #114 must retain Output=0 and timing dashes. Check all affected headers/cells are legible without clipping, and surrounding responsive layout unchanged. Answer PASS or FAIL with any concrete issue." \
  -i /mm/task/shots/before/overview-bottom.png \
  -i /mm/task/shots/step4-after/overview-bottom.png \
  -i /mm/task/shots/before/classic-active-requests.png \
  -i /mm/task/shots/step4-after/classic-active-requests.png
```

Verbatim result (`/mm/task/step4-image-review.log`):

> PASS — Both After views show #113 with Output=412, Prompt t/s=1000.0, Gen t/s=60.0, and Latency=300ms. Queued #114 retains Output=0 and timing dashes. Affected headers and cells are legible without clipping; surrounding layout is unchanged in the supplied pairs.

These are step 4 previews, attached as Before/After task comments. Step 5 still
owns the final complete core/server run, final dashboard run/captures in
`shots/after`, final evidence audit and completion attachments.

## Step 5 — final validation and evidence audit (2026-12-20)

Final validation starts from clean implementation commit `0e99842`. This step
adds evidence only; it changes no production code, fixtures or tests.

### Acceptance and falsification audit

| Requirement | Production boundary and executable evidence |
| --- | --- |
| Authoritative output for both response modes | Provider count increments publish to the request-owned record. Both `LiveInferenceProgressTest` and `JobsProgressHttpTest` are parameterized over streaming/non-streaming; buffered UTF-8, split reasoning/content, Harmony controls, stop strings and final flush agree with successful final accounting. |
| Measured prompt rate and excluded cache work | Engine `beginGeneration` publishes actual prompt/cache counts and the measured duration together. Cold, partial and equal-cache inputs, warming and zero-duration cases exercise the shared phase boundary. Equal-cache lifecycle inputs do not alter the existing fresh-logit cache policy. |
| Live generation rate and frozen finished rate | Each scheduler snapshot computes from the same count/start tuple, then uses the finished duration after engine finish. Held-completion HTTP polls prove the rate stays fixed before row removal. |
| Retained slot latency and independent total elapsed | Scheduler `onStart` publishes acquisition before the running stage. HTTP polls compare retained latency with final telemetry while submission elapsed continues to advance. |
| Unknown versus zero and invalid measurements | Jobs JSON tests cover queued/tokenizing/waiting, interrupted prefill, null, numeric zero, invalid cache counts, nonpositive/nonfinite durations and overflow. Both renderer suites cover missing/null compatibility and numeric zero. |
| Existing dashboard polling and layout | Native app tests drive actual two-second timer polls, including held/failed replies; classic tests execute the production script in an owned browser/server. Responsive Overview tests remain in the complete dashboard suite. |
| Concurrent and terminal lifecycle safety | Barrier-driven provider publication/snapshots, independent simultaneous jobs, success/failure/cancellation, shutdown, held/duplicate callbacks and reused slots retain request ownership and terminal filtering. Cancelled-history rates stay zero. |

Audited the complete change against `aca5e82`, the committed recipes above and
the saved executable logs. All **21 added/changed test instances** have observed
assertion failures: ten provider/engine parameter instances, six jobs HTTP
parameter instances, three native UI tests (including the changed populated-row
test) and two classic browser tests. There are no outstanding recipes and no
unfalsifiable-test exceptions. Step 5 adds no tests.

Re-read all sixteen isolated core JSON failure records and their seven
containing-suite records: step 2 measured 39 tests under each mutation, with
2/4/2/2 failures for buffered/phase/freeze/Harmony respectively; step 3 measured
45 tests with 4/2/2 failures for frozen-duration/zero-latency/independence.
Re-read the five UI isolated assertion-failure logs and the 23-, 55- and
two-test containing logs; their actual failure lists match the recipes above.
No compile, collection, fixture or model-skip failure is counted as evidence.
The saved pre-mutation SHA-256 values still match the provider, engine, progress
record and classic renderer. The scheduler/routes mutations were restored in
step 3; the final validation begins with a clean tree at their committed bytes.

### Final matched images

The complete native dashboard run writes
`/mm/task/shots/after/overview-bottom.png` using the unchanged
`OverviewTest.WritesTheWholeOverview` capture: the same numeric/null jobs
fixture, 1280x800 viewport, fixed `FixtureNow`, six-frame sequence, settings and
bottom scroll as the unchanged-production Before. The software renderer
remains llvmpipe. Final classic capture:

```sh
PLAYWRIGHT_MODULE=/opt/playwright/node_modules/playwright \
PLAYWRIGHT_BROWSERS_PATH=/opt/playwright/browsers \
mm run --lock renderer -- node scripts/captureActiveRequests.cjs /mm/task/shots/after
```

Compared `shots/before/classic-capture.json` with `shots/after/classic-capture.json`:
viewport, fixed clock, browser version, complete supplied jobs and scroll
`(0,788)` match exactly. Both final images were opened and inspected.
Each shows numeric affected cells on #113 (Output 412, prompt 1000.0, generation
60.0, latency 300ms) and unavailable metric cells on queued #114 (Output 0).
Only the new metric cells change from the Before images.

Independent review command (exit 0, `/mm/task/step5-image-review.log`):

```sh
mm codex-ask "Review these matched Before/After UI pairs. Images 1 and 2 are Overview Before then After; images 3 and 4 are classic Before then After. Active Requests job #113 must retain Output=412 and now show Prompt t/s=1000.0, Gen t/s=60.0, Latency=300ms; queued #114 must retain Output=0 and timing dashes. Check all affected headers and cells are legible without clipping, and surrounding responsive layout unchanged. Answer PASS or FAIL with any concrete issue." \
  -i /mm/task/shots/before/overview-bottom.png \
  -i /mm/task/shots/after/overview-bottom.png \
  -i /mm/task/shots/before/classic-active-requests.png \
  -i /mm/task/shots/after/classic-active-requests.png
```

Verbatim review:

> PASS. Both After views show #113 with Output=412, Prompt t/s=1000.0, Gen t/s=60.0, and Latency=300ms. Job #114 retains Output=0 and timing dashes.
>
> Affected headers and cells are legible without clipping. Surrounding layout, spacing, and scrollbars remain unchanged in both pairs.

Classic's final pair is attached Before then After in a task comment.
Overview's final pair accompanies completion in that order. All images and
capture metadata stay under `/mm/task/shots`, outside commits.

### Final build and test results

All commands ran inside the project container, without `runDocker.sh`.
`BUILD_TESTING:BOOL=ON` and `ARBITERAI_WEB_DASHBOARD:BOOL=ON` were verified in
`build/linux_x64_debug/CMakeCache.txt`. Re-inspected
`cmake/webDashboard.cmake` and `src/dashboard/CMakeLists.txt`: both native tests
and WebAssembly build the same `dashboard_core`; the enabled WebAssembly assets
are embedded in the server.

| Exact command | Observed result | Artifact under `/mm/task` |
| --- | --- | --- |
| `mm run --lock builder -- ./build.sh` | Exit 0; core, server, tests and dashboard sub-builds pass | `step5-build.log` |
| `mm run --lock builder -- cmake --build build/linux_x64_debug --target dashboard_native dashboard_web` | Exit 0; both targets explicitly pass | `step5-dashboard-builds.log` |
| `mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=json:/mm/task/step5-core-all.json` | Exit 0; 1,276 tests across 178 suites: **1,000 passed, 276 skipped, zero failures**, 143712ms | `step5-core-all.log`, `step5-core-all.json` |
| `mm run --lock renderer -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --shots /mm/task/shots/after --gtest_output=json:/mm/task/step5-dashboard-all.json` | Exit 0; **184/184 passed** across 16 suites, no skips, 152126ms | `step5-dashboard-all.log`, `step5-dashboard-all.json` |
| `PLAYWRIGHT_MODULE=/opt/playwright/node_modules/playwright PLAYWRIGHT_BROWSERS_PATH=/opt/playwright/browsers mm run --lock renderer -- node --test scripts/testActiveRequests.cjs` | Exit 0; **2/2 passed**, no skips | `step5-classic-tests.log` |

The complete core run includes all sixteen new provider/engine/jobs HTTP
parameter instances; all completed and passed without skips. It also includes
the existing scheduler, containing model-scheduling file, local final HTTP
usage and telemetry tests. The complete dashboard run includes all three
new/changed native metric tests, actual timer-driven jobs polling and all
responsive viewport/resize cases. Focused and containing falsification runs
were already completed in steps 2–4; the final audit found none remaining.

The 276 optional core skips are existing live-server/network opt-ins, missing
model/projector/adapter fixtures and disabled benchmarks. Their exact selectors
are saved in `/mm/task/step5-core-skips.txt`; GTest JSON includes each reason.
Six live-server tests require `ARBITERAI_TEST_SERVER_URL`, two Hugging Face
tests require `ARBITERAI_NETWORK_TESTS=1`, and the remaining cases require model
paths or explicit benchmark opt-ins. No user-run server, downloaded model,
hardware-throughput assertion or additional inference experiment was needed
for this repair's key regressions.

The GPU lock was held around the complete core binary in case optional tests
used GPU resources, and was released when it exited. Builder/renderer wrappers
reported those locks unmanaged on this host; the active skill permits CPU builds
and tests, and native rendering forces software llvmpipe. No performance
measurement was made. Existing linker `.note.GNU-stack` and gweni diagnostic
warnings remain unchanged.

Final images reproduce the independently reviewed step-4 previews byte-for-byte
(SHA-256 Overview `eb2bc79b7ba483524cfb7c2d5556c218fcc341a350fdc13a40e0e99c940f68ef`,
classic `c3e3ba6b1ed12ddafa66582f30ecd865022fa10771d4038062851a49f14974a6`).
`git diff --check` passes; no temporary mutation or screenshot is staged.
All five steps are complete. No implementation item remains open; optional
model/network/benchmark integration coverage is explicitly recorded above.
