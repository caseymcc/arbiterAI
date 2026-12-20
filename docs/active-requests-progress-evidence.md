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
