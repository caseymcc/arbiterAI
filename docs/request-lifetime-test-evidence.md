# Request resource lifetime regression evidence (#1147)

Step 1 starts from `6c4cb62` (the task checkout and fetched `origin/main`).
This commit adds fixtures and failing assertions, without changing production
behavior. The five `RequestLifetimeRegressionTest` tests intentionally remain red
until the following implementation steps fix their named behavior.

## Fixture and boundaries

`tests/modelSchedulingTests.cpp` reuses `SchedulingTestAccess` and
`schedulingVocabulary`. The generated GGUF contains vocabulary metadata only.
The runtime owns a real `llama_model` and model-bound `ChatFormat`. The generated
vocabulary includes byte fallback tokens so arbitrary rendered template text can
be tokenized. Normal tokenization creates a real `ChatSession`, and normal handoff
creates the production sampler/generation.
There are no weights, context, GPU operations, downloads or external model assets.
The engine uses the existing backend-free constructor and slot transition access.
No production hooks or new friendship were required.

The tests enter production `unloadModel`, `tokenize`, `handOff`, `finishJob`,
`completeHanded` and `SlotEngine::finish`. Worker-free accelerator setup allows
the real tokenizer to reach `WaitingAccelerator` without relying on a sleep.
Engine/template identities and template destruction are observed, rather than
only synthetic model states. The parser test deliberately keeps the completed
job alive, as an HTTP caller can.

The engine cleanup fixture signals the scheduler's original completion callback,
then blocks that callback on a promise while another thread runs the scheduler's
completion path. A weak generation reference proves that the engine's finish
frame still owns the real sampler. The test does not unload the broken model
during that window, since that would deliberately free its borrowed vocabulary.
Its initial protection assertion observes `isInferenceActive`, the baseline's
only lifetime guard. Replace that assertion with a lease observation when the
new API exists: the final contract requires execution telemetry to end at the
slot boundary even while cleanup retains lifetime ownership.

Relevant lock and callback boundaries on this baseline:

- `ModelRuntime::loadModel` takes `m_loadMutex` before `m_mutex`. Backend loading
  releases `m_mutex`; a separate raw getter followed by `beginInference` cannot
  close the lifetime gap.
- `ResidentRead` holds `m_mutex` for advisory work. Preserve its nonblocking,
  no-execution-accounting behavior; it must not span queued waits.
- Runtime snapshots take runtime -> engine publication, releasing publication
  before host-cache metadata. Runtime teardown currently calls engine stop/join
  while holding the runtime mutex.
- Engine work runs under `m_gpuLock`. Engine queue/task state uses its queue
  mutex; published slot records use `m_recordMutex`. Engine callbacks must not
  acquire runtime locks or synchronously trigger a drain that stops/joins their
  own engine.
- `SlotEngine::finish` clears the slot but retains local `ended` ownership across
  `onFinish`. `finishQueued` and worker iteration locals also keep shared job
  references across callbacks. A notification is not dependency quiescence.
- `SlotEngine::run` installs callbacks pointing into its own stack frame and
  detaches them on return. Its notification and the exclusive-task notification
  occur before their engine frames unwind; direct-call migration must account
  for that as well as scheduled generation ownership.
- `completeHanded` currently ends inference before `generation.complete` and
  parsing, and keeps its local `HandedJob` through finalization/telemetry.
  `finishJob` publishes completion without releasing parser/multimodal state.
- `endInference` drains pending swaps synchronously when the execution map empties.
  Lifetime release must not inherit that behavior on an engine callback thread.
- Storage forbids callbacks into the runtime while holding the storage mutex.
  Storage busy snapshots are captured before taking that mutex; an explicit
  cleanup overload accepts a snapshot from callers already holding the runtime
  mutex. Removal coordination must preserve those boundaries, define the
  ModelManager ordering, and exclude loads/acquisition for its whole mutation
  rather than trusting a prior snapshot.

Mid-tokenization/projector preprocessing, direct caller waits, deletion
transactions, and shutdown overlap need further fixtures with their implementation
steps. The tests here do not claim to cover those interleavings.

## Assertion-level red evidence

Commands and observed assertion failures are recorded below after running the
new tests against unchanged production code. Build or fixture failures do not
count as evidence.

`mm run -- ./build.sh` passed with the final fixtures. Each solo command below
ran one test and failed at the indicated assertion. The containing-file command
then ran all 50 tests in `modelSchedulingTests.cpp`: 45 existing tests passed,
and exactly the five new regressions failed. In the `also failed` fields, bare
test names have the same `RequestLifetimeRegressionTest.` prefix.

```sh
mm run -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='RequestLifetimeRegressionTest.*:ModelScheduling*:*LiveInferenceProgressTest*:*JobsProgressHttpTest*'
```

```text
test:        RequestLifetimeRegressionTest.UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry
break:       none; unchanged production unloadModel at src/arbiterAI/modelRuntime.cpp:1498
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry
failed with: expected ServerOverloaded (15), got Success (0); expected Loaded, got Unloaded; model/engine getters returned null, template expired and engine stopped despite two borrowers
also failed: PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, TokenizedWaitingJobPreservesItsExactLoad, FinalizationDestroysParserDespiteRetainedHttpJob, EngineCompletionSignalDoesNotEndDependentOwnership
```

```text
test:        RequestLifetimeRegressionTest.PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry
break:       none; unchanged production unloadModel at src/arbiterAI/modelRuntime.cpp:1498
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry
failed with: expected ServerOverloaded (15), got Success (0); expected Loaded, got Ready; engine getter returned null and engine stopped despite two borrowers
also failed: UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, TokenizedWaitingJobPreservesItsExactLoad, FinalizationDestroysParserDespiteRetainedHttpJob, EngineCompletionSignalDoesNotEndDependentOwnership
```

```text
test:        RequestLifetimeRegressionTest.TokenizedWaitingJobPreservesItsExactLoad
break:       none; unchanged production tokenize at src/arbiterAI/inferenceScheduler.cpp:493 and unloadModel at src/arbiterAI/modelRuntime.cpp:1498
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.TokenizedWaitingJobPreservesItsExactLoad
failed with: after real tokenization reached WaitingAccelerator with a parser, expected ServerOverloaded (15), got Success (0); expected Loaded, got Unloaded; model/engine getters returned null, template expired and engine stopped
also failed: UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, FinalizationDestroysParserDespiteRetainedHttpJob, EngineCompletionSignalDoesNotEndDependentOwnership
```

```text
test:        RequestLifetimeRegressionTest.FinalizationDestroysParserDespiteRetainedHttpJob
break:       none; unchanged production finishJob at src/arbiterAI/inferenceScheduler.cpp:323
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.FinalizationDestroysParserDespiteRetainedHttpJob
failed with: completion and channel published Cancelled, but parser.expired() was false (expected true) and job->chatSession remained nonnull (expected null)
also failed: UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, TokenizedWaitingJobPreservesItsExactLoad, EngineCompletionSignalDoesNotEndDependentOwnership
```

```text
test:        RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership
break:       none; unchanged production completeHanded at src/arbiterAI/inferenceScheduler.cpp:748 and SlotEngine::finish at src/arbiterAI/slotEngine.cpp:2067
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership
failed with: isInferenceActive(name) was false (expected true) while the latch held onFinish open; the weak generation was still alive after the scheduler removed its HandedJob, and expired only after callback return
also failed: UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, TokenizedWaitingJobPreservesItsExactLoad, FinalizationDestroysParserDespiteRetainedHttpJob
```

All five were falsified by assertion failures on unchanged production code.
No deliberate production mutation needs restoration. Restored green results
will belong to the implementation steps; this fixture commit intentionally
records the failing contract.

Initial fixture attempts without byte fallback tokens raised `unordered_map::at`
while rendering/tokenizing; an attempted handoff after failed preparation also
exposed an unchecked fixture precondition. Those runs are excluded from the
evidence above. The final fixture includes byte fallback tokens and stops a test
at preparation failure before handoff. The final five solo XML reports and the
containing-file report all contain assertion failures, with no exceptions or
fixture failures. Run logs and XML are retained under
`$MM_TASK_DIR/lifetime-step1/` for this host.
