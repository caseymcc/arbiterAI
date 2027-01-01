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

## Step 2: atomic runtime ownership

`ModelLease` is move-only and captures a load id, model, engine, projector,
draft model, template, adapters, variant, options and allocation/context metadata
under the same runtime mutex that increments the entry's ownership count.
Unavailable states refuse acquisition; ensure-and-acquire retries at most three
times without using a handle between those operations. Live defaults are
snapshotted at acquisition and can still change for later acquisitions.

Unload, settings reload, both VRAM eviction branches, Ready cleanup and
reclaimable-memory fitting now check ownership under that mutex. Busy unload
returns `ServerOverloaded` and does not schedule unloading. Backend reset fails
safely while borrowed; shutdown excludes new acquisitions and waits for leases
with the runtime mutex released. A dedicated runtime worker drains only the
latest explicit swap, rechecking ownership while holding load -> runtime locks.
Final release only decrements ownership and notifies; it cannot synchronously
stop/join an engine. Swap telemetry is recorded outside the runtime mutex,
preserving the telemetry collector's lock order.

This is an intermediate implementation commit. Legacy begin/end execution
accounting retains compatibility guards until steps 3/4 migrate its production
consumers. Running counts now sum requests, rather than model-map keys; real
slot/exclusive execution-boundary migration remains step 6. The advisory
`ResidentRead` implementation and its semantics are unchanged. #1146's idle
allocation/transition repair is not duplicated.

The two real-vocabulary busy-unload regressions now acquire two leases, and
pass after either pinned or unpinned busy refusal, one release, final release
and explicit retry. The new runtime tests exercise lease movement, unavailable
states, immutable live-default snapshots, blocked load-time changes, both
eviction paths, reclaimable memory, request counting and asynchronous latest
swap drain. The production reclaimable-memory accumulator accepts the hardware
snapshot by reference so the existing runtime friend fixture can use a
deterministic GPU inventory without backend allocation. Other fixture helpers
use the existing runtime/engine friendship.

### Step 2 falsification

Every added or changed test below was run alone with its specified narrow
mutation, then with its containing suite while the same mutation remained.
Each solo run exited 1 with the named assertion failure. The source was restored
byte-for-byte after each case and after the matrix; no mutation is committed.
The eviction mutation flips the candidate predicate off, so its failures prove
the named idle-resource reclamation side of those tests without intentionally
freeing a borrowed backend. All cases produced assertion failures, not build,
collection, exception or fixture failures.

The runtime containing suite is `--gtest_filter=ModelRuntimeTest.*` (90 tests).
The scheduling containing-file selection is the same 50-test filter recorded
for step 1. Its three outstanding preparation/parser/callback regressions are
listed in `also failed` and remain intentionally red for step 3.

```text
test:        ModelRuntimeTest.LeaseAcquisitionAndMovesReleaseExactlyOnce
break:       src/arbiterAI/modelRuntime.cpp:96 `if(this!=&other)` -> `if(false)` in lease move assignment
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.LeaseAcquisitionAndMovesReleaseExactlyOnce
failed with: /app/tests/modelRuntimeTests.cpp:239; Value of: moved;   Actual: true; Expected: false
also failed: none
```

```text
test:        ModelRuntimeTest.LeaseAcquisitionRejectsEveryUnavailableState
break:       src/arbiterAI/modelRuntime.cpp:123 remove `||it->second.state!=ModelState::Loaded` from acquisition validation
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.LeaseAcquisitionRejectsEveryUnavailableState
failed with: /app/tests/modelRuntimeTests.cpp:262; Expected equality of these values:;   runtime.acquireModel("mock-model", lease);     Which is: 4-byte object <00-00 00-00>;   ErrorCode::ModelNotLoaded;     Which is: 4-byte object <0A-00 00-00>
also failed: none
```

```text
test:        ModelRuntimeTest.LeaseSnapshotsLiveDefaultsAndRefusesLoadTimeChanges
break:       src/arbiterAI/modelRuntime.cpp:719 busy reload return `ServerOverloaded` -> `Success` (preserving resources)
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.LeaseSnapshotsLiveDefaultsAndRefusesLoadTimeChanges
failed with: /app/tests/modelRuntimeTests.cpp:284; Expected equality of these values:;   runtime.loadModel("mock-think", "", 2048);     Which is: 4-byte object <00-00 00-00>;   ErrorCode::ServerOverloaded;     Which is: 4-byte object <0F-00 00-00>
also failed: ModelRuntimeTest.ResidentReloadAndRefusalsPreserveLastAcceptedRequest, ModelRuntimeTest.ReloadRefusedDuringInference
```

```text
test:        ModelRuntimeTest.LeaseExcludesBytesFromReclaimableMemory
break:       src/arbiterAI/modelRuntime.cpp:2415 remove `||modelBusyLocked(entry)` from the reclaimable-memory exclusion
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.LeaseExcludesBytesFromReclaimableMemory
failed with: /app/tests/modelRuntimeTests.cpp:297; Expected equality of these values:;   reclaimableHardware().gpus[0].vramFreeMb;     Which is: 128;   0
also failed: none
```

```text
test:        ModelRuntimeTest.LeaseQueuesLatestSwapUntilBothOwnersRelease
break:       src/arbiterAI/modelRuntime.cpp:2508 `swapModelLocked(lock, latest);` -> `static_cast<void>(latest);` (discard the queued operation)
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.LeaseQueuesLatestSwapUntilBothOwnersRelease
failed with: /app/tests/modelRuntimeTests.cpp:325; Expected equality of these values:;   runtime.getModelState("mock-model")->contextSize;     Which is: 8192;   2048
also failed: ModelRuntimeTest.EndInferenceDrainsSwapQueue, ModelRuntimeTest.MultipleQueuedSwapsOnlyExecutesLatest
```

```text
test:        ModelRuntimeTest.EndInferenceDrainsSwapQueue
break:       src/arbiterAI/modelRuntime.cpp:2508 `swapModelLocked(lock, latest);` -> `static_cast<void>(latest);` (discard the queued operation)
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.EndInferenceDrainsSwapQueue
failed with: /app/tests/modelRuntimeTests.cpp:1524; Expected equality of these values:;   oldState->state;     Which is: 4-byte object <03-00 00-00>;   ModelState::Unloaded;     Which is: 4-byte object <00-00 00-00>
also failed: ModelRuntimeTest.LeaseQueuesLatestSwapUntilBothOwnersRelease, ModelRuntimeTest.MultipleQueuedSwapsOnlyExecutesLatest
```

```text
test:        ModelRuntimeTest.MultipleQueuedSwapsOnlyExecutesLatest
break:       src/arbiterAI/modelRuntime.cpp:2508 `swapModelLocked(lock, latest);` -> `static_cast<void>(latest);` (discard the queued operation)
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.MultipleQueuedSwapsOnlyExecutesLatest
failed with: /app/tests/modelRuntimeTests.cpp:1550; Expected equality of these values:;   state->contextSize;     Which is: 8192;   2048
also failed: ModelRuntimeTest.LeaseQueuesLatestSwapUntilBothOwnersRelease, ModelRuntimeTest.EndInferenceDrainsSwapQueue
```

```text
test:        ModelRuntimeTest.ExecutionCountsRequestsSeparatelyFromLeases
break:       src/arbiterAI/modelRuntime.cpp:2363 `count+=pair.second;` -> `++count;`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.ExecutionCountsRequestsSeparatelyFromLeases
failed with: /app/tests/modelRuntimeTests.cpp:336; Expected equality of these values:;   runtime.getActiveInferenceCount();     Which is: 1;   2
also failed: none
```

```text
test:        ModelRuntimeTest.LeaseGlobalEvictionKeepsBorrowersAndReclaimsIdleResources
break:       src/arbiterAI/modelRuntime.cpp:2272 replace `!modelBusyLocked(pair.second)` with `false` in the two VRAM candidate filters; leave Ready cleanup unchanged
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.LeaseGlobalEvictionKeepsBorrowersAndReclaimsIdleResources
failed with: /app/tests/modelRuntimeTests.cpp:207; Expected equality of these values:;   runtime.getModelState("mock-model")->state;     Which is: 4-byte object <03-00 00-00>;   ModelState::Unloaded;     Which is: 4-byte object <00-00 00-00>
also failed: ModelRuntimeTest.LeasePerGpuEvictionKeepsBorrowersAndReclaimsIdleResources, ModelRuntimeTest.VariantPreloadInheritsSavedContextDevicesAndOptionsAfterEviction
```

```text
test:        ModelRuntimeTest.LeasePerGpuEvictionKeepsBorrowersAndReclaimsIdleResources
break:       src/arbiterAI/modelRuntime.cpp:2201 replace `!modelBusyLocked(pair.second)` with `false` in the two VRAM candidate filters; leave Ready cleanup unchanged
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.LeasePerGpuEvictionKeepsBorrowersAndReclaimsIdleResources
failed with: /app/tests/modelRuntimeTests.cpp:207; Expected equality of these values:;   runtime.getModelState("mock-model")->state;     Which is: 4-byte object <03-00 00-00>;   ModelState::Unloaded;     Which is: 4-byte object <00-00 00-00>
also failed: ModelRuntimeTest.LeaseGlobalEvictionKeepsBorrowersAndReclaimsIdleResources, ModelRuntimeTest.VariantPreloadInheritsSavedContextDevicesAndOptionsAfterEviction
```

```text
test:        RequestLifetimeRegressionTest.UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry
break:       src/arbiterAI/modelRuntime.cpp:1661 busy unload return `ServerOverloaded` -> `Success` (preserving resources)
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry
failed with: /app/tests/modelSchedulingTests.cpp:415; Expected equality of these values:;   runtime.unloadModel(name);     Which is: 4-byte object <00-00 00-00>;   ErrorCode::ServerOverloaded;     Which is: 4-byte object <0F-00 00-00>
also failed: RequestLifetimeRegressionTest.PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, RequestLifetimeRegressionTest.TokenizedWaitingJobPreservesItsExactLoad, RequestLifetimeRegressionTest.FinalizationDestroysParserDespiteRetainedHttpJob, RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership
```

```text
test:        RequestLifetimeRegressionTest.PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry
break:       src/arbiterAI/modelRuntime.cpp:1661 busy unload return `ServerOverloaded` -> `Success` (preserving resources)
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry
failed with: /app/tests/modelSchedulingTests.cpp:415; Expected equality of these values:;   runtime.unloadModel(name);     Which is: 4-byte object <00-00 00-00>;   ErrorCode::ServerOverloaded;     Which is: 4-byte object <0F-00 00-00>
also failed: RequestLifetimeRegressionTest.UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, RequestLifetimeRegressionTest.TokenizedWaitingJobPreservesItsExactLoad, RequestLifetimeRegressionTest.FinalizationDestroysParserDespiteRetainedHttpJob, RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership
```

Raw build/solo/suite logs, XML and `falsification.json` are retained in
`$MM_TASK_DIR/lifetime-step2/` on this host. No added/changed step-2 test needed
a non-falsifiable exception.

### Restored-code verification for step 2

After restoring every mutation, `mm run -- ./build.sh` passed. The unavailable
state mutation was repeated alone and with the 90-test runtime suite after
adding the existing `Unloading` enum to the rejected-state inputs: the named
acquisition test was again the sole suite failure. Production adds no Unloading
transition. The final source was checked byte-for-byte against the saved final
implementation after restoration; `git diff --check` passed.

The focused restored-code selection below ran 183 tests: 179 passed, four
optional real-model cache concurrency tests skipped because `NOTHINK_MODEL_PATH`
or `MTP_MODEL_PATH` was unavailable, and none failed. This includes all 90
runtime tests, both real-vocabulary busy-unload regressions, advisory cache
lookup, scheduler shutdown/job/channel accounting, telemetry, provider-managed
metadata and the runtime's backend-free load/log/adapter serialization tests.

```sh
mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelRuntimeTest.*:LlamaLoadFailureClassification.*:LlamaLoadLogParsing.*:LlamaLoadLogSerialization.*:LoadedModelSchedulingSerialization.*:LoraScales.*:ProviderManagedModels.*:CacheLookup*:*CacheLookupConcurrencyTest.*:InferenceJobTest.*:InferenceSchedulerTest.*:InferenceSchedulerShutdownTest.*:TelemetryCollectorTest.*:TokenChannelTest.*:RequestLifetimeRegressionTest.UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry:RequestLifetimeRegressionTest.PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry'
```

The restored scheduling-file selection ran 50 tests: 47 passed and exactly
`RequestLifetimeRegressionTest.TokenizedWaitingJobPreservesItsExactLoad`,
`RequestLifetimeRegressionTest.FinalizationDestroysParserDespiteRetainedHttpJob`
and `RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership`
failed at their original lifecycle assertions. Those are intentionally retained
for step 3; step 2 does not migrate the scheduler. The two busy-unload regressions
now pass. Final logs/XML are `build-final.log`, `green-final.{log,xml}` and
`scheduling-final.{log,xml}` under `$MM_TASK_DIR/lifetime-step2/`.

## Step 3: continuous scheduler ownership

The scheduler acquires one lease before reading the vocabulary or preparing a
template session. Its captured defaults apply to prompt rendering and generation;
later requests acquire later live defaults. Text and image preparation receive
the captured model/template/projector, and generation receives the captured
adapters/options. Handoff uses the captured engine and metadata, with no
projector-address comparison or name-based backend getter.

`ModelLease::engine()` captures the exact engine under the ownership mutex.
The runtime's counted entry pins it; the resource snapshot omits the engine
shared pointer. This avoids an engine -> queued generation -> lease -> engine
shared-ownership cycle. Generations retain the counted lease, their request
storage and parser. Their member destruction order destroys sampler/writer,
parser and request storage before releasing the lease. Consequently an
engine-local generation reference remains protected after its callback signals
completion, without making final release synchronously stop its own engine.

`finishJob` explicitly resets the job's parser, multimodal chunks and lease
before publishing terminal metadata or channel completion. HTTP retaining the
job does not retain these dependencies. `completeHanded` finishes reply parsing
under ownership, captures the variant for telemetry/storage usage, and drops
its generation reference before finalizing the job. Remaining engine references
carry their own ownership until their destructors run.

Scheduler execution counting now uses slot start/end callbacks. These helpers
take only the accounting mutex; they do not take runtime/storage locks, wait
for the engine or drain swaps. Waiting queues count zero. The legacy helpers
remain for direct callers until steps 4/6 complete that migration.

The template-wait test uses one narrow friendship to lock ChatFormat's existing
serialization mutex; it adds no production callback. The shutdown test uses
actual accelerator/engine worker threads, cancels the queued generation before
the engine starts, and observes cleanup of its real sampler/parser. Neither
test performs a context decode or uses GPU resources. Existing manual-handoff
fixtures now acquire the lease/metadata their bypassed tokenizer would prepare.

Two initial sampler-error fixture inputs (`temperature=-1`, `top_p=2`) did not
exercise LlamaSampler's extended-field validation. Those runs are excluded
from falsification evidence. The final test uses `min_p=2`, whose preparation
returns InvalidRequest. Worker-free fixture teardown explicitly drains engine
jobs so a failed assertion cannot leave a retained lease blocking reset.

Before deliberate mutations, all 57 tests in the scheduling-file selection
passed, including all five original step-1 lifecycle regressions.

### Step 3 falsification
Each of the eight added/changed tests below failed alone at its named
assertion, then failed in its containing 57-test scheduling-file selection
with the same mutation still applied. All six mutation groups were restored
byte-for-byte against saved implementation copies. No build, exception,
fixture or collection failure is counted. The unchanged waiting/parser
regressions retain their pre-fix red evidence from step 1.
For every mutation, rebuild with:

```sh
mm run -- cmake --build build/linux_x64_debug --target arbiterai_tests -j 6
```
The containing suite command for every block is:

```sh
mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLifetimeRegressionTest.*:ModelScheduling*:*LiveInferenceProgressTest*:*JobsProgressHttpTest*'
```

```text
test:        RequestLifetimeRegressionTest.QueuedOwnershipHasNoSharedEngineBackReference
break:       src/arbiterAI/modelRuntime.cpp:135 omit `lease.m_resources.engine.reset()` after capturing the raw engine
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.QueuedOwnershipHasNoSharedEngineBackReference
failed with: /app/tests/modelSchedulingTests.cpp:602; Expected equality of these values:;   engine.use_count();     Which is: 3;   2
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership
break:       src/arbiterAI/inferenceScheduler.cpp:705 omit `generation->resourceOwner=job->modelLease`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership
failed with: /app/tests/modelSchedulingTests.cpp:525; Expected equality of these values:;   leases;     Which is: 0;   1u;     Which is: 1; protection ended while the engine's completion callback was still unwinding
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.PreparationOwnsLoadWhileWaitingForTemplate
break:       src/arbiterAI/modelRuntime.cpp:1668 busy unload return `ServerOverloaded` -> `Success`, preserving resources
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.PreparationOwnsLoadWhileWaitingForTemplate
failed with: /app/tests/modelSchedulingTests.cpp:556; Expected equality of these values:;   ModelRuntime::instance().unloadModel(name);     Which is: 4-byte object <00-00 00-00>;   ErrorCode::ServerOverloaded;     Which is: 4-byte object <0F-00 00-00>
also failed: RequestLifetimeRegressionTest.UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, RequestLifetimeRegressionTest.PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry, RequestLifetimeRegressionTest.TokenizedWaitingJobPreservesItsExactLoad, RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership, RequestLifetimeRegressionTest.EngineQueuePinsLoadAndCountsOnlySlotExecution
```

```text
test:        RequestLifetimeRegressionTest.FailedSubmissionReleasesPreparedDependencies
break:       src/arbiterAI/inferenceScheduler.cpp:331 omit `job->modelLease.reset()` in finishJob
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.FailedSubmissionReleasesPreparedDependencies
failed with: /app/tests/modelSchedulingTests.cpp:618; Value of: job->modelLease;   Actual: true; Expected: false
also failed: RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership, RequestLifetimeRegressionTest.EngineQueuePinsLoadAndCountsOnlySlotExecution, RequestLifetimeRegressionTest.InvalidSamplerFinalizesPreparedOwnership, RequestLifetimeRegressionTest.ShutdownFinalizesEngineQueuedJobDespiteRetainedHttpOwner
```

```text
test:        RequestLifetimeRegressionTest.InvalidSamplerFinalizesPreparedOwnership
break:       src/arbiterAI/inferenceScheduler.cpp:331 omit `job->modelLease.reset()` in finishJob
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.InvalidSamplerFinalizesPreparedOwnership
failed with: /app/tests/modelSchedulingTests.cpp:633; Value of: job->modelLease;   Actual: true; Expected: false
also failed: RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership, RequestLifetimeRegressionTest.EngineQueuePinsLoadAndCountsOnlySlotExecution, RequestLifetimeRegressionTest.FailedSubmissionReleasesPreparedDependencies, RequestLifetimeRegressionTest.ShutdownFinalizesEngineQueuedJobDespiteRetainedHttpOwner
```

```text
test:        RequestLifetimeRegressionTest.ShutdownFinalizesEngineQueuedJobDespiteRetainedHttpOwner
break:       src/arbiterAI/inferenceScheduler.cpp:331 omit `job->modelLease.reset()` in finishJob
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.ShutdownFinalizesEngineQueuedJobDespiteRetainedHttpOwner
failed with: /app/tests/modelSchedulingTests.cpp:686; Value of: job->modelLease;   Actual: true; Expected: false
also failed: RequestLifetimeRegressionTest.EngineCompletionSignalDoesNotEndDependentOwnership, RequestLifetimeRegressionTest.EngineQueuePinsLoadAndCountsOnlySlotExecution, RequestLifetimeRegressionTest.FailedSubmissionReleasesPreparedDependencies, RequestLifetimeRegressionTest.InvalidSamplerFinalizesPreparedOwnership
```

```text
test:        RequestLifetimeRegressionTest.EngineQueuePinsLoadAndCountsOnlySlotExecution
break:       src/arbiterAI/inferenceScheduler.cpp:716 omit `runtime.executionStarted(model)` in the slot-start callback
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.EngineQueuePinsLoadAndCountsOnlySlotExecution
failed with: /app/tests/modelSchedulingTests.cpp:581; Expected equality of these values:;   ModelRuntime::instance().getActiveInferenceCount();     Which is: 0;   1
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.WaitingRequestUsesPreparationDefaultsAfterLiveUpdate
break:       src/arbiterAI/providers/llama.cpp:1384 sampler input `resources.activeOptions` -> `ModelRuntime::instance().getActiveOptions(request.model)`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.WaitingRequestUsesPreparationDefaultsAfterLiveUpdate
failed with: /app/tests/modelSchedulingTests.cpp:661; Expected equality of these values:;   profile;     Which is: "{\"temperature\":0.75}";   expected.schedulingProfile();     Which is: "{\"temperature\":0.25}"
also failed: none
```

Raw solo/suite XML, stdout/stderr, build logs, saved source copies,
`falsification.json` and the replay script are under
`$MM_TASK_DIR/lifetime-step3/` on this host. No added/changed step-3 test
needs a non-falsifiable exception.

### Restored-code verification for step 3

After restoring all mutations byte-for-byte, `mm run -- ./build.sh` passed.
`git diff --check` passed. The focused selection below ran 321 tests:
283 passed, 38 optional real-model tests skipped because `NOTHINK_MODEL_PATH`,
`THINK_MODEL_PATH` or `MTP_MODEL_PATH` was unavailable, and none failed.
All 90 runtime tests and all 57 scheduling-file tests passed. This includes
advisory cache lookup, existing session/engine behavior, saved-request replay,
resident reload/live defaults, provider metadata/validation, telemetry and
streaming/parser accounting. No GPU inference was needed.

```sh
mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLifetimeRegressionTest.*:ModelScheduling*:*LiveInferenceProgressTest*:*JobsProgressHttpTest*:ModelRuntimeTest.*:InferenceJobTest.*:InferenceSchedulerTest.*:InferenceSchedulerShutdownTest.*:TokenChannelTest.*:TelemetryCollectorTest.*:CacheLookup*:*CacheLookupConcurrencyTest.*:LlamaProviderTest.*:LlamaSlotEngineTest.*:LlamaSamplingDefaultsTest.*:LlamaSamplingFieldsTest.*:LlamaImageValidation.*:ImageRecordIds.*:MultimodalReuse.*:StripTokenStrings.*:ChatFormat*'
```

Final logs/XML are `build-final.{log,stderr}`, `focused-final.{log,stderr,xml}`
and `scheduling-green.{log,stderr,xml}` under `$MM_TASK_DIR/lifetime-step3/`.
The direct-provider migration, management deletion transactions, remaining
shutdown/recovery and execution telemetry coverage, projector-dependent
preprocessing interleavings, swap-at-completion attribution and final full
checks remain in the following steps. Step 3 does not claim those are complete.

## Step 4: direct provider ownership and synchronous quiescence

Completion, both direct streaming overloads, embeddings and the thinking-template
probe now load-and-acquire before their first backend read. The three generation
entry points share captured model/projector/template/options/adapter inputs.
Request defaults are fixed at acquisition, and storage/telemetry use that lease's
variant. No production caller in `llama.cpp` refetches raw backend handles or uses
`beginInference`/`endInference`.

`SlotEngine::run` preserves execution callbacks and uses shared wait state plus
a retirement notification on the engine's job-alias control block. Its caller
waits for both completion and the last engine alias to disappear, including
callback frames; successful timeout withdrawal also waits for alias retirement.
This keeps direct stack-owned generation/sampler/session/chunk storage under its
outer lease through final reply completion and destruction. The synchronous
exclusive path similarly signals only after its captured callable is destroyed.
Embedding execution accounting brackets the exclusive work, while slot callbacks
account for generation; preparation, waiting and final reply flushing count zero.

The existing vocabulary/template fixture drives normal direct provider entry
points, real samplers and reply writers, without tensors, contexts, inference or
external assets. The existing backend-failure hook gains an `Embedding` call kind
before backend access, allowing a held exclusive invocation and a controlled
backend failure without an embedding context. No public observer hook was added.
Template locks and promises hold preparation/execution/callback windows; retained
engine aliases/closures hold the retirement windows. The 50 ms negative future
checks are bounded observations inside those held windows, not standalone sleeps.
An incomplete UTF-8 byte proves the reply callback runs from `complete()` after
the engine has retired its alias. The generation helper test transfers its real
parser to `sessionOwner`, so sampler/parser destruction precedes lease release.

The estimator's exclusive fixture now drops its task closure before waiting for
return. Its sampler fixture uses the captured-input overload because the fixture
owns its vocabulary directly, outside the runtime; the runtime-input overload
now requires a valid runtime lease and exact engine. Public helper comments state
borrowed-output ownership preconditions. ResidentRead/cache lookup are unchanged.

### Step 4 falsification

Seven new tests and two adapted existing tests were falsified at named assertions.
The embedding test was additionally checked against a separate early-notification
mutation. Every accepted block below ran alone, then in its containing 64-test file selection
with the same mutation. All ten solo runs and all nine containing runs exited 1
with test assertion failures, without build, import, fixture or collection failures.
Each mutation group restored its saved production sources byte-for-byte;
no mutation is committed. Every mutation rebuild used:

```sh
mm run -- cmake --build build/linux_x64_debug --target arbiterai_tests -j 6
```

The containing-suite command for each block was:

```sh
mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLifetimeRegressionTest.*:ModelScheduling*:*LiveInferenceProgressTest*:*JobsProgressHttpTest*' --gtest_output=xml:/mm/task/lifetime-step4/<mutation>-suite.xml
```

An initial experiment omitting all of `endExclusive` contaminated shared exclusive
accounting and caused cascading estimator failures. That experiment is discarded.
The accepted replacement omits only the engine-local `--m_exclusive`, keeps shared
accounting balanced, and is recorded below with its measured containing failures.

The following logs/XML, the executable mutation scripts and source copies are kept
under `/mm/task/lifetime-step4` on this host. The recipes here are sufficient to
reapply each narrow mutation to this commit. There are no new non-falsifiable tests.

```text
test:        RequestLifetimeRegressionTest.DirectModesPinPreparationQueueAndCallbackRetirement
break:       src/arbiterAI/slotEngine.cpp:226 `while(!wait->done||!wait->retired)` -> `while(!wait->done)`; `return wait->done&&wait->retired;` -> `return wait->done;`
command:     mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.DirectModesPinPreparationQueueAndCallbackRetirement --gtest_output=xml:/mm/task/lifetime-step4/run-retirement-solo-0.xml
failed with: /app/tests/modelSchedulingTests.cpp:531
             Expected equality of these values:
               runtime.getModelLeaseCount(name)
                 Which is: 0
               1u
                 Which is: 1
             Google Test trace:
             /app/tests/modelSchedulingTests.cpp:494: 0
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.DirectModesBalanceOwnershipAndExecutionOnPreparationAndSubmitFailure
break:       src/arbiterAI/providers/llama.cpp:1514 insert `ModelRuntime::instance().executionStarted(request.model);` after `completionTokens=0`, before prepareGeneration
command:     mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.DirectModesBalanceOwnershipAndExecutionOnPreparationAndSubmitFailure --gtest_output=xml:/mm/task/lifetime-step4/early-execution-solo-0.xml
failed with: /app/tests/modelSchedulingTests.cpp:559
             Expected equality of these values:
               runtime.getActiveInferenceCount()
                 Which is: 1
               0
             Google Test trace:
             /app/tests/modelSchedulingTests.cpp:553: 0
also failed: RequestLifetimeRegressionTest.DirectModesPinPreparationQueueAndCallbackRetirement, RequestLifetimeRegressionTest.DirectReplyFlushPinsSamplerAndLoadUntilCallbackReturns, RequestLifetimeRegressionTest.TokenRunTimeoutAndStoppedEmbeddingReleaseOwnershipWithoutExecution
```

```text
test:        RequestLifetimeRegressionTest.TokenRunTimeoutAndStoppedEmbeddingReleaseOwnershipWithoutExecution
break:       src/arbiterAI/providers/llama.cpp:1514 insert `ModelRuntime::instance().executionStarted(request.model);` after `completionTokens=0`, before prepareGeneration
command:     mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.TokenRunTimeoutAndStoppedEmbeddingReleaseOwnershipWithoutExecution --gtest_output=xml:/mm/task/lifetime-step4/early-execution-solo-1.xml
failed with: /app/tests/modelSchedulingTests.cpp:735
             Expected equality of these values:
               runtime.getActiveInferenceCount()
                 Which is: 1
               0
also failed: RequestLifetimeRegressionTest.DirectModesPinPreparationQueueAndCallbackRetirement, RequestLifetimeRegressionTest.DirectModesBalanceOwnershipAndExecutionOnPreparationAndSubmitFailure, RequestLifetimeRegressionTest.DirectReplyFlushPinsSamplerAndLoadUntilCallbackReturns
```

```text
test:        RequestLifetimeRegressionTest.EmbeddingPinsVocabularyQueueExecutionAndExclusiveRetirement
break:       src/arbiterAI/providers/llama.cpp:521 insert `lease.reset();` immediately before `Embedding emb;`
command:     mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.EmbeddingPinsVocabularyQueueExecutionAndExclusiveRetirement --gtest_output=xml:/mm/task/lifetime-step4/embedding-lease-solo-0.xml
failed with: /app/tests/modelSchedulingTests.cpp:592
             Expected equality of these values:
               runtime.getModelLeaseCount(name)
                 Which is: 0
               1u
                 Which is: 1
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.EmbeddingPinsVocabularyQueueExecutionAndExclusiveRetirement
break:       src/arbiterAI/slotEngine.cpp:330 after `m_demand->endExclusive()` insert `std::lock_guard<std::mutex> lock(call->completion->mutex); call->completion->done=true; call->completion->cv.notify_all();`
command:     mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.EmbeddingPinsVocabularyQueueExecutionAndExclusiveRetirement --gtest_output=xml:/mm/task/lifetime-step4/exclusive-retirement-solo-0.xml
failed with: /app/tests/modelSchedulingTests.cpp:609
             Expected equality of these values:
               runtime.getModelLeaseCount(name)
                 Which is: 0
               1u
                 Which is: 1
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.ThinkingValidationPinsTemplateThroughCapabilityProbe
break:       src/arbiterAI/providers/llama.cpp:892 `runtime.loadAndAcquireModel(request.model, lease)` -> `runtime.loadModel(request.model)`; render with `runtime.getLlamaModel(request.model), runtime.getChatFormat(request.model)` instead of the lease fields
command:     mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.ThinkingValidationPinsTemplateThroughCapabilityProbe --gtest_output=xml:/mm/task/lifetime-step4/thinking-lease-solo-0.xml
failed with: /app/tests/modelSchedulingTests.cpp:634
             Expected equality of these values:
               runtime.getModelLeaseCount(name)
                 Which is: 0
               1u
                 Which is: 1
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.GenerationHelperOwnsCapturedLoadUntilSamplerDestruction
break:       src/arbiterAI/providers/llama.cpp:1353 `generation->resourceOwner=std::move(lease);` -> `generation->resourceOwner.reset();`
command:     mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.GenerationHelperOwnsCapturedLoadUntilSamplerDestruction --gtest_output=xml:/mm/task/lifetime-step4/generation-owner-solo-0.xml
failed with: /app/tests/modelSchedulingTests.cpp:664
             Expected equality of these values:
               runtime.getModelLeaseCount(name)
                 Which is: 0
               1u
                 Which is: 1
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.DirectReplyFlushPinsSamplerAndLoadUntilCallbackReturns
break:       src/arbiterAI/providers/llama.cpp:1498 before the forwarding return insert `LoadedModel resources=lease.resources(); lease.reset();`, then pass `resources` instead of `lease.resources()`
command:     mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.DirectReplyFlushPinsSamplerAndLoadUntilCallbackReturns --gtest_output=xml:/mm/task/lifetime-step4/reply-flush-lease-solo-0.xml
failed with: /app/tests/modelSchedulingTests.cpp:708
             Expected equality of these values:
               runtime.getModelLeaseCount(name)
                 Which is: 0
               1u
                 Which is: 1
also failed: none
```

```text
test:        ModelSchedulingEstimatorTest.ActualEngineLifecycleSamplesLibraryAndSchedulerService
break:       src/arbiterAI/modelScheduling.cpp:165 in EngineDemand::endExclusive omit only `--m_exclusive;`, retaining `--sharedExecution.exclusive;`
command:     mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelSchedulingEstimatorTest.ActualEngineLifecycleSamplesLibraryAndSchedulerService --gtest_output=xml:/mm/task/lifetime-step4/exclusive-local-solo.xml
failed with: /app/tests/modelSchedulingTests.cpp:2650
             Expected equality of these values:
               local->schedulingSnapshot().estimatedWaitMs
                 Which is: (nullopt)
               0u
                 Which is: 0
also failed: ModelSchedulingEstimatorTest.PauseExclusiveContentionAndStopInvalidateService
```

```text
test:        ModelSchedulingEstimatorTest.ProductionSamplerProfilesEnablePositiveServiceEstimate
break:       src/arbiterAI/llamaSampler.cpp:319 `m_schedulingProfile=profile.dump();` -> `m_schedulingProfile.clear();`
command:     mm run -- timeout 90 ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelSchedulingEstimatorTest.ProductionSamplerProfilesEnablePositiveServiceEstimate --gtest_output=xml:/mm/task/lifetime-step4/sampler-profile-solo-0.xml
failed with: /app/tests/modelSchedulingTests.cpp:2898
             Expected equality of these values:
               local->schedulingSnapshot().estimatedWaitMs
                 Which is: (nullopt)
               80u
                 Which is: 80
also failed: RequestLifetimeRegressionTest.WaitingRequestUsesPreparationDefaultsAfterLiveUpdate
```

### Step 4 restored validation

`mm run -- ./build.sh` passed after byte-for-byte source restoration. The restored
focused runtime/scheduler/direct-provider/engine/telemetry/cache/template/HTTP
validation passed: **324 passed, 45 optional-model skips, zero failures
(369 tests total)**. All 90 runtime tests and all 64 scheduling-file tests passed.
Optional model-dependent cases skip because their model assets are unavailable;
no real inference was needed. The exact focused command was:

```sh
mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLifetimeRegressionTest.*:ModelScheduling*:*LiveInferenceProgressTest*:*JobsProgressHttpTest*:ModelRuntimeTest.*:InferenceJobTest.*:InferenceSchedulerTest.*:InferenceSchedulerShutdownTest.*:TokenChannelTest.*:TelemetryCollectorTest.*:CacheLookup*:*CacheLookupConcurrencyTest.*:LlamaProviderTest.*:LlamaSlotEngineTest.*:LlamaSamplingDefaultsTest.*:LlamaSamplingFieldsTest.*:LlamaImageValidation.*:ImageRecordIds.*:MultimodalReuse.*:StripTokenStrings.*:ChatFormat*:LlamaCheckpointMetadataTest.*:LlamaThinkingControlHttpTest.*:SlotKvProgressTest.*:SlotReuseStatusTest.*:SlotCheckpointStatusTest.*:SessionCacheTest.*:CacheReusePolicyTest.*' --gtest_output=xml:/mm/task/lifetime-step4/final-focused.xml
```

`git diff --check` passed. The management removal transaction, remaining
shutdown/recovery overlap coverage, additional telemetry/swap cases and final full
suite checks remain in steps 5–7; this step does not claim those are finished.

## Step 5: conflict-and-retry management transactions

Management unload maps `ServerOverloaded` to HTTP 409 with stable
`server_overloaded` and a retry-after-requests message. Config and file removal
use runtime transactions, as do the public `ModelManager::removeModel` and
`StorageManager::deleteModelFile` entry points. Lock order is load -> runtime ->
storage (files) -> ModelManager; storage never calls runtime with its lock held.
The transaction refuses leases, locks and in-progress loads/downloads before
mutating resources, files, inventory, config persistence or saved replay.
Acquisition/loading stays excluded through dependent teardown and persistence.
An idle pinned/Ready load is fully freed. Refusal never schedules removal.

Each actual load captures normalized backing paths for model shards, projector,
adapters and its resolved speculative draft. File deletion checks all overlapping
loads, including aliases whose config changed after load. Files retained by an
untargeted inventory owner survive. Unrelated variants can continue executing.
Partial filesystem failures retain failed entries and invalidate replay only for
selected files actually gone. Injected-config removal failures now propagate and
retain registry metadata/replay. Existing empty-override persistence behavior is
unchanged; its independent last-injected-model bug is recorded as issue #1155.
Automatic cleanup also holds runtime exclusion through deletion and skips exact
backing-file aliases; the existing storage removal algorithm remains unchanged.

Nine new runtime tests exercise route bodies directly (no persistent server),
public API delegation, pinned busy refusal and explicit retry, config/override/
inventory/replay preservation, variants/shared files, changed-config aliases,
draft dependencies, locked/Loading/downloading conflicts, cleanup aliases and
partial/persistence failures. Four new scheduling-file tests own a real generated
vocabulary and its model-bound template/parser. They prove idle pinned/Ready
resource destruction, busy prepared-parser refusal and retry despite a retained
HTTP job, and concurrent acquire/load exclusion at both config and file removal
boundaries. The latter pause the real template's final deleter using promises,
check both ownership locks and the surviving template/file, and release competing
API callers only through the production transaction. No sleeps establish these
interleavings, and no external GGUF, tensor/context allocation or GPU execution
is required.

The first new-test run had 12 passes and one fixture assertion using the
Loaded-only model getter for Ready. It was corrected to inspect the retained
state handle; that accessor mistake is not claimed as falsification evidence.
The corrected focused selection passed all 497 tests (45 optional-model skips)
with zero failures before mutation checks. It includes the previous step's
runtime/scheduler/provider/engine/telemetry/cache/template/HTTP selection plus
storage, ModelManager and config-handler/schema suites.

### Step 5 falsification

All thirteen new tests failed alone at their named assertions under narrow
mutations; the prepared-parser/file test was checked independently for the public
storage bypass and omitted idle-resource teardown (fourteen mutation groups).
Each mutation was then run with its containing suite: `ModelRuntimeTest.*`
(99 tests), or the full scheduling-file selection (68 tests):

```sh
mm run -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='RequestLifetimeRegressionTest.*:ModelScheduling*:*LiveInferenceProgressTest*:*JobsProgressHttpTest*'
```

Each mutation was built first with `mm run -- cmake --build
build/linux_x64_debug --target arbiterai_tests -j 6`. Every solo and containing
run below exited 1 with assertion failures; build,
import, fixture and collection failures were not accepted. Commands omit only
the XML-output flag and external deadlock watchdog; the complete commands, XML,
logs, original source copies and byte-restoration hashes are saved under
`$MM_TASK_DIR/lifetime-step5` on this host. Source was restored byte-for-byte
after each group. No mutations are committed. No new test is non-falsifiable.

```text
test:        ModelRuntimeTest.BusyManagementRoutesPreserveFilesConfigReplayAndExplicitRetry
break:       src/arbiterAI/modelRuntime.cpp:1819 insert `m_loadRequests.erase(model);` before the target preflight's `return conflict;`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.BusyManagementRoutesPreserveFilesConfigReplayAndExplicitRetry
failed with: /app/tests/modelRuntimeTests.cpp:672; Value of: hasReplay("replay-variants");   Actual: false; Expected: true;
also failed: ModelRuntimeTest.RemovalConflictsPreserveLockedLoadingAndGuardedResources
```

```text
test:        ModelRuntimeTest.PublicConfigRemovalRefusesLeaseAndPreservesReplay
break:       src/arbiterAI/modelManager.cpp:1198 `return ModelRuntime::instance().removeModelConfig(modelName)==ErrorCode::Success;` -> `return removeModelMetadata(modelName);`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.PublicConfigRemovalRefusesLeaseAndPreservesReplay
failed with: /app/tests/modelRuntimeTests.cpp:699; Value of: ModelManager::instance().removeModel("mock-model");   Actual: true; Expected: false; ; /app/tests/modelRuntimeTests.cpp:700; Value of: ModelManager::instance().getModelInfo("mock-model");   Actual: false; Expected: true;
also failed: none
```

```text
test:        ModelRuntimeTest.FileRemovalPreservesUnrelatedLeasedVariantAndSharedFiles
break:       src/arbiterAI/storageManager.cpp:720 `if(owner)` -> `if(false&&owner)`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.FileRemovalPreservesUnrelatedLeasedVariantAndSharedFiles
failed with: /app/tests/modelRuntimeTests.cpp:729; Value of: std::filesystem::exists(std::filesystem::path(runtime.getModelsDir())/"shared.gguf");   Actual: false; Expected: true;
also failed: none
```

```text
test:        ModelRuntimeTest.FileRemovalChecksOtherLoadsExactBackingPaths
break:       src/arbiterAI/modelRuntime.cpp:1836 `usesFiles=usesFiles||std::find(candidates.begin(), candidates.end(), path)!=candidates.end();` -> `usesFiles=usesFiles;`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.FileRemovalChecksOtherLoadsExactBackingPaths
failed with: /app/tests/modelRuntimeTests.cpp:757; Expected equality of these values:;   removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status;     Which is: 200;   409; ; /app/tests/modelRuntimeTests.cpp:759; Value of: std::filesystem::exists(paths.front());   Actual: false; Expected: true;
also failed: ModelRuntimeTest.DraftConfigAndFileRemovalRefuseBorrowersAndReleaseIdleDependents
```

```text
test:        ModelRuntimeTest.AutomaticCleanupSkipsExactBackingFilesOfOtherLoadedNames
break:       src/arbiterAI/modelRuntime.cpp:1898 `states[file.modelName].busy=true;` -> `states[file.modelName].busy=false;`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.AutomaticCleanupSkipsExactBackingFilesOfOtherLoadedNames
failed with: /app/tests/modelRuntimeTests.cpp:783; Expected equality of these values:;   StorageManager::instance().runCleanup();     Which is: 12;   0; ; /app/tests/modelRuntimeTests.cpp:784; Value of: std::filesystem::exists(lease.resources().backingFiles.front());   Actual: false; Expected: true;
also failed: none
```

```text
test:        ModelRuntimeTest.DraftConfigAndFileRemovalRefuseBorrowersAndReleaseIdleDependents
break:       src/arbiterAI/modelRuntime.cpp:1752 replace the two-line `if(name!=model&&!(speculationUsesDraftModel(entry.activeOptions)&&entry.activeOptions.specDraftModel.value_or("")==model))` predicate with `if(name!=model)`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.DraftConfigAndFileRemovalRefuseBorrowersAndReleaseIdleDependents
failed with: /app/tests/modelRuntimeTests.cpp:807; Expected equality of these values:;   removalRoute("replay-variants", server::handleDeleteModelConfig).status;     Which is: 200;   409; ; /app/tests/modelRuntimeTests.cpp:810; Value of: ModelManager::instance().getModelInfo("replay-variants");   Actual: false; Expected: true;
also failed: none
```

```text
test:        ModelRuntimeTest.RemovalConflictsPreserveLockedLoadingAndGuardedResources
break:       src/arbiterAI/modelRuntime.cpp:1711 `if(entry.locked)` -> `if(false&&entry.locked)`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.RemovalConflictsPreserveLockedLoadingAndGuardedResources
failed with: /app/tests/modelRuntimeTests.cpp:834; Expected equality of these values:;   response.status;     Which is: 200;   409; ; /app/tests/modelRuntimeTests.cpp:835; Expected equality of these values:;   nlohmann::json::parse(response.body)["error"]["code"];     Which is: null;   state==ModelState::Loaded?"model_locked":"server_overloaded";     Which is: 0x6516963269c8;
also failed: none
```

```text
test:        ModelRuntimeTest.PartialFileRemovalInvalidatesOnlyActuallyDisappearedReplayFiles
break:       src/arbiterAI/modelRuntime.cpp:1865 `if(invalid)` -> `if(false&&invalid)`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.PartialFileRemovalInvalidatesOnlyActuallyDisappearedReplayFiles
failed with: /app/tests/modelRuntimeTests.cpp:865; Value of: hasReplay("replay-variants");   Actual: true; Expected: false;
also failed: ModelRuntimeTest.BusyManagementRoutesPreserveFilesConfigReplayAndExplicitRetry, ModelRuntimeTest.FileRemovalPreservesUnrelatedLeasedVariantAndSharedFiles, ModelRuntimeTest.FileRemovalChecksOtherLoadsExactBackingPaths
```

```text
test:        ModelRuntimeTest.ConfigRemovalPropagatesPersistenceFailureWithoutInvalidatingReplay
break:       src/arbiterAI/modelManager.cpp:1213 `if(m_runtimeModels.count(modelName)&&!removeInjectedConfig(modelName))` -> `if(false&&m_runtimeModels.count(modelName)&&!removeInjectedConfig(modelName))`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.ConfigRemovalPropagatesPersistenceFailureWithoutInvalidatingReplay
failed with: /app/tests/modelRuntimeTests.cpp:889; Expected equality of these values:;   response.status;     Which is: 200;   400; {"model":"persisted","status":"removed"}; ; /app/tests/modelRuntimeTests.cpp:890; Value of: manager.getModelInfo("persisted");   Actual: false; Expected: true;
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.ConfigRemovalFreesPinnedReadyVocabularyAndTemplate
break:       src/arbiterAI/modelRuntime.cpp:1724 insert `if(entry.state==ModelState::Ready) return;` immediately before `freeLlamaModel(entry);`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.ConfigRemovalFreesPinnedReadyVocabularyAndTemplate
failed with: /app/tests/modelSchedulingTests.cpp:528; Expected equality of these values:;   runtime.getModelState(name)->state;     Which is: 4-byte object <02-00 00-00>;   ModelState::Unloaded;     Which is: 4-byte object <00-00 00-00>; ; /app/tests/modelSchedulingTests.cpp:529; Expected equality of these values:;   runtime.getModelState(name)->llamaModel;     Which is: 0x599990be0f00;   nullptr;     Which is: (nullptr);
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.FileRemovalRefusesPreparedParserAndFreesPinnedLoadOnRetry
break:       src/arbiterAI/storageManager.cpp:295 replace the runtime delegation with `std::lock_guard<std::mutex> lock(m_mutex); return deleteModelFileLocked(modelName, variant, freedBytes);`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.FileRemovalRefusesPreparedParserAndFreesPinnedLoadOnRetry
failed with: /app/tests/modelSchedulingTests.cpp:550; Value of: StorageManager::instance().deleteModelFile(name, "Q4_K_M", freed);   Actual: true; Expected: false; ; /app/tests/modelSchedulingTests.cpp:551; Expected equality of these values:;   freed;     Which is: 18;   0;
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.FileRemovalRefusesPreparedParserAndFreesPinnedLoadOnRetry
break:       src/arbiterAI/modelRuntime.cpp:1845 insert `if(!entry->pinned)` before the loop's `releaseForRemovalLocked(*entry);`, skipping only pinned idle resource teardown
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.FileRemovalRefusesPreparedParserAndFreesPinnedLoadOnRetry
failed with: /app/tests/modelSchedulingTests.cpp:563; Value of: formatIdentity.expired();   Actual: false; Expected: true; ; /app/tests/modelSchedulingTests.cpp:564; Expected equality of these values:;   ModelRuntime::instance().getLlamaModel(name);     Which is: 0x61d381e580d0;   nullptr;     Which is: (nullptr);
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.RemovalExcludesAcquisitionAndLoadThroughResourceDestruction
break:       src/arbiterAI/modelRuntime.cpp:1743 insert `loadLock.unlock();` immediately before `std::lock_guard<std::mutex> lock(m_mutex);`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.RemovalExcludesAcquisitionAndLoadThroughResourceDestruction
failed with: /app/tests/modelSchedulingTests.cpp:582; Value of: SchedulingTestAccess::removalLocksHeld();   Actual: false; Expected: true;
also failed: none
```

```text
test:        RequestLifetimeRegressionTest.FileRemovalExcludesAcquisitionAndLoadThroughResourceDestruction
break:       src/arbiterAI/modelRuntime.cpp:1777 insert `loadLock.unlock();` immediately before `std::lock_guard<std::mutex> lock(m_mutex);`
command:     mm run -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RequestLifetimeRegressionTest.FileRemovalExcludesAcquisitionAndLoadThroughResourceDestruction
failed with: /app/tests/modelSchedulingTests.cpp:634; Value of: SchedulingTestAccess::removalLocksHeld();   Actual: false; Expected: true;
also failed: none
```


The initial all-file-resources teardown mutation also skipped the unpinned
file-boundary fixture's destructor callback and left that fixture waiting. It
was terminated deliberately (exit 143), discarded, and narrowed to skipping
release only for pinned entries. The replacement solo and 68-test suite both
failed at the intended prepared-parser/file assertions, with no other failing
tests. The interrupted containing run is not accepted as falsification.

### Step 5 restored validation

`mm run -- ./build.sh` passed after restoring every mutation. The final focused
selection ran 497 tests: 452 passed, 45 optional-model skips, zero failures.
All 99 `ModelRuntimeTest` cases and the complete 68-test scheduling-file
selection passed. The selection also covers provider, engine, telemetry, cache,
session-cache, template, HTTP, StorageManager, ModelManager and config suites.
`git diff --check` passed; all three mutated production sources match their
original byte hashes. No external model asset or GPU inference was used.

The full unfiltered binary and remaining shutdown/recovery/telemetry overlap
work stay with steps 6–7; this run completes only step 5.
