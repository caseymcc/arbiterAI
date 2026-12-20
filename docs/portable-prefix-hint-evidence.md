# Portable prefix message hints: step 2 evidence

Task #1106 step 2 adds `Message::cacheCheckpoint`, JSON `cache_checkpoint`,
and `kMaxMessageCheckpoints=16`. This is the public metadata/validation step;
it does not implement token-boundary mapping or portable capture/reuse.
See [the boundary audit](portable-prefix-boundary-contract.md) for step 1,
[the C++ contract](developer.md#message) and [the HTTP contract](server.md).

This run made partial progress on step 2. The implementation was built with
`mm run --lock gpu -- ./build.sh` inside the project container. Initial focused
coverage passed ten tests; the affected metadata suites passed all 57 tests,
without skips. Those counts include three drafts preserved only in the task
evidence archive. The seven tests with completed falsification records below
are kept in the repository. No real-model or timing result is claimed for this
API-only step.

Every new test below has an assertion-level failure under a narrow mutation.
Each mutation is applied to the completed implementation, built successfully,
run in isolation and in the owning suite, and restored from an exact saved
copy. These CPU metadata tests use owned providers, loopback HTTP or requests
refused before model loading; they require no model fixtures or GPU inference.
All build jobs hold the required GPU lease. Raw commands, logs, XML, patches,
the three pending test drafts and restoration checks are retained in the step 2
task evidence archive. Step 2 remains open: finish those three falsifications,
rebuild the restored source and run the ordinary gate before marking it done.

## Falsification records

All commands below run from `/app`. Apply only the named mutation, run
`mm run --lock gpu -- ./build.sh`, then execute the isolated and owning-suite
commands shown. The archive includes every successful mutation-build log.
The shared limit mutation deliberately accepts 17 marks instead of 16;
its five failures are the five entry paths that enforce that same limit.
All other mutations were applied individually, after exact restoration.
No test requires a non-falsifiable exception. Enum values in raw Google
Test failures are `0=Success`, `6=InvalidRequest`, `9=ModelNotFound`.
The provider/scheduler tests deliberately name an unregistered model as an
ordering sentinel: the valid implementation must reject metadata before any
model lookup. The mutated implementation returns `ModelNotFound` and fails
the test's explicit `InvalidRequest` assertion. These are executed behavioral
assertions, with no model fixture, import failure or skip.

```text
test: MessageCheckpointTest.LimitsExplicitHintsAcrossTheWholeConversation
break: src/arbiterAI/arbiterAI.h:470 `++count>kMaxMessageCheckpoints` -> `++count>kMaxMessageCheckpoints+1`
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=MessageCheckpointTest.LimitsExplicitHintsAcrossTheWholeConversation --gtest_output=xml:/mm/task/step2/limit-helper.xml
failed with (expected/actual, observed assertion):
/app/tests/arbiterAITests.cpp:68
Value of: checkMessageCheckpoints(request.messages, error)
  Actual: true
Expected: false
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=MessageCheckpointTest.*:ArbiterAITest.*:ChatClient*:InferenceSchedulerTest.*:LlamaCheckpointMetadataTest.*' --gtest_output=xml:/mm/task/step2/limit-suite.xml
suite result: 40 tests, 5 failed, 0 skipped
also failed: ArbiterAITest.CheckpointLimitRejectsBeforeCacheAndProviderDispatch, ChatClientCheckpointTest.RejectsExcessHintsIncludingHistoryBeforeDispatch, LlamaCheckpointMetadataTest.ExcessHintsRejectBeforeModelLoadInEveryCompletionMode, InferenceSchedulerTest.CheckpointLimitRejectsBeforeTokenizationInBothModes
```

```text
test: ArbiterAITest.CheckpointLimitRejectsBeforeCacheAndProviderDispatch
break: src/arbiterAI/arbiterAI.h:470 `++count>kMaxMessageCheckpoints` -> `++count>kMaxMessageCheckpoints+1`
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ArbiterAITest.CheckpointLimitRejectsBeforeCacheAndProviderDispatch --gtest_output=xml:/mm/task/step2/limit-facade.xml
failed with (expected/actual, observed assertion):
/app/tests/arbiterAITests.cpp:108
Expected equality of these values:
  ai.completion(request, response)
    Which is: 4-byte object <00-00 00-00>
  ErrorCode::InvalidRequest
    Which is: 4-byte object <06-00 00-00>
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=MessageCheckpointTest.*:ArbiterAITest.*:ChatClient*:InferenceSchedulerTest.*:LlamaCheckpointMetadataTest.*' --gtest_output=xml:/mm/task/step2/limit-suite.xml
suite result: 40 tests, 5 failed, 0 skipped
also failed: MessageCheckpointTest.LimitsExplicitHintsAcrossTheWholeConversation, ChatClientCheckpointTest.RejectsExcessHintsIncludingHistoryBeforeDispatch, LlamaCheckpointMetadataTest.ExcessHintsRejectBeforeModelLoadInEveryCompletionMode, InferenceSchedulerTest.CheckpointLimitRejectsBeforeTokenizationInBothModes
```

```text
test: ChatClientCheckpointTest.RejectsExcessHintsIncludingHistoryBeforeDispatch
break: src/arbiterAI/arbiterAI.h:470 `++count>kMaxMessageCheckpoints` -> `++count>kMaxMessageCheckpoints+1`
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientCheckpointTest.RejectsExcessHintsIncludingHistoryBeforeDispatch --gtest_output=xml:/mm/task/step2/limit-history.xml
failed with (expected/actual, observed assertion):
/app/tests/chatClientTests.cpp:65
Expected equality of these values:
  client.completion(request, response)
    Which is: 4-byte object <00-00 00-00>
  ErrorCode::InvalidRequest
    Which is: 4-byte object <06-00 00-00>
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=MessageCheckpointTest.*:ArbiterAITest.*:ChatClient*:InferenceSchedulerTest.*:LlamaCheckpointMetadataTest.*' --gtest_output=xml:/mm/task/step2/limit-suite.xml
suite result: 40 tests, 5 failed, 0 skipped
also failed: MessageCheckpointTest.LimitsExplicitHintsAcrossTheWholeConversation, ArbiterAITest.CheckpointLimitRejectsBeforeCacheAndProviderDispatch, LlamaCheckpointMetadataTest.ExcessHintsRejectBeforeModelLoadInEveryCompletionMode, InferenceSchedulerTest.CheckpointLimitRejectsBeforeTokenizationInBothModes
```

```text
test: InferenceSchedulerTest.CheckpointLimitRejectsBeforeTokenizationInBothModes
break: src/arbiterAI/arbiterAI.h:470 `++count>kMaxMessageCheckpoints` -> `++count>kMaxMessageCheckpoints+1`
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=InferenceSchedulerTest.CheckpointLimitRejectsBeforeTokenizationInBothModes --gtest_output=xml:/mm/task/step2/limit-scheduler.xml
failed with (expected/actual, observed assertion):
/app/tests/inferenceSchedulerTests.cpp:281
Expected equality of these values:
  job->result
    Which is: 4-byte object <09-00 00-00>
  ErrorCode::InvalidRequest
    Which is: 4-byte object <06-00 00-00>
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=MessageCheckpointTest.*:ArbiterAITest.*:ChatClient*:InferenceSchedulerTest.*:LlamaCheckpointMetadataTest.*' --gtest_output=xml:/mm/task/step2/limit-suite.xml
suite result: 40 tests, 5 failed, 0 skipped
also failed: MessageCheckpointTest.LimitsExplicitHintsAcrossTheWholeConversation, ArbiterAITest.CheckpointLimitRejectsBeforeCacheAndProviderDispatch, ChatClientCheckpointTest.RejectsExcessHintsIncludingHistoryBeforeDispatch, LlamaCheckpointMetadataTest.ExcessHintsRejectBeforeModelLoadInEveryCompletionMode
```

```text
test: LlamaCheckpointMetadataTest.ExcessHintsRejectBeforeModelLoadInEveryCompletionMode
break: src/arbiterAI/arbiterAI.h:470 `++count>kMaxMessageCheckpoints` -> `++count>kMaxMessageCheckpoints+1`
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaCheckpointMetadataTest.ExcessHintsRejectBeforeModelLoadInEveryCompletionMode --gtest_output=xml:/mm/task/step2/limit-provider.xml
failed with (expected/actual, observed assertion):
/app/tests/llamaProviderTests.cpp:61
Expected equality of these values:
  provider.completion(request, model, response)
    Which is: 4-byte object <09-00 00-00>
  ErrorCode::InvalidRequest
    Which is: 4-byte object <06-00 00-00>
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=MessageCheckpointTest.*:ArbiterAITest.*:ChatClient*:InferenceSchedulerTest.*:LlamaCheckpointMetadataTest.*' --gtest_output=xml:/mm/task/step2/limit-suite.xml
suite result: 40 tests, 5 failed, 0 skipped
also failed: MessageCheckpointTest.LimitsExplicitHintsAcrossTheWholeConversation, ArbiterAITest.CheckpointLimitRejectsBeforeCacheAndProviderDispatch, ChatClientCheckpointTest.RejectsExcessHintsIncludingHistoryBeforeDispatch, InferenceSchedulerTest.CheckpointLimitRejectsBeforeTokenizationInBothModes
```

```text
test: MessageCheckpointTest.JsonRoundTripsExplicitHintsWithoutChangingMessageData
break: src/arbiterAI/arbiterAI.h:520 `if(m.cacheCheckpoint)` -> `if(false && m.cacheCheckpoint)` (omit the hint from JSON)
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=MessageCheckpointTest.JsonRoundTripsExplicitHintsWithoutChangingMessageData --gtest_output=xml:/mm/task/step2/json-forwarding-isolated.xml
failed with (expected/actual, observed assertion):
/app/tests/arbiterAITests.cpp:33
Expected equality of these values:
  encoded["messages"][1].value("cache_checkpoint", false)
    Which is: false
  true
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=MessageCheckpointTest.*' --gtest_output=xml:/mm/task/step2/json-forwarding-suite.xml
suite result: 2 tests, 2 failed, 0 skipped
also failed: MessageCheckpointTest.LimitsExplicitHintsAcrossTheWholeConversation
```

```text
test: ChatClientCheckpointTest.PreservesHintsThroughHistoryAndBothCompletionModes
break: src/arbiterAI/chatClient.cpp:248 after copying `m_history`, add `for(Message &message:fullRequest.messages) message.cacheCheckpoint=false;`
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatClientCheckpointTest.PreservesHintsThroughHistoryAndBothCompletionModes --gtest_output=xml:/mm/task/step2/history-forwarding-isolated.xml
failed with (expected/actual, observed assertion):
/app/tests/chatClientTests.cpp:33
Value of: provider->lastRequest.messages[1].cacheCheckpoint
  Actual: false
Expected: true
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ChatClient*' --gtest_output=xml:/mm/task/step2/history-forwarding-suite.xml
suite result: 18 tests, 2 failed, 0 skipped
also failed: ChatClientCheckpointTest.RejectsExcessHintsIncludingHistoryBeforeDispatch
```

## Restored source and pending checks

All four potentially mutated production files match their exact pre-mutation
backups; the archive contains final SHA-256 restoration records. The last
server-forwarding mutation never built or ran: its GPU-locked build remained
queued for ten minutes behind task #1108. This run intentionally cancelled
its own waiting `mm run` with SIGTERM and restored the source. The worker
version/release was unavailable (`worker: {}` in lock status). No mutation is
committed. Staged and unstaged diffs were inspected after exact restoration.

The three pending drafts passed in the initial focused/owning runs but have
no assertion-level falsification yet, so they are **not kept** in the repository:

- `ChatRequestTest.CheckpointHintsReachProviderInBothModes`
- `ChatRequestTest.InvalidCheckpointMetadataRefusesBeforeVariantLoadingOrSse`
- `HttpClientTest.OpenAIForwardsExplicitCheckpointHintsInBothModes`

Resume by applying `pending-three-tests.patch` from the archive, rebuilding
with the GPU lock, and running the remaining server-forwarding, server-limit
and OpenAI-forwarding mutations in `remaining-mutations.py` (skip the first
JSON/history phases, whose evidence is already complete). Restore exactly,
rebuild, rerun the affected suites and run the ordinary test binary. The
current build tree still contains the last successfully built history mutant;
it must be rebuilt before any restored-run result is claimed. No final
ordinary-gate result is claimed for this run, and step 2 is not ticked done.

The pre-existing disabled step 1 provider acceptance test remains disabled
until the subsequent mapping/capture/restore steps implement its behavior.
Step 1 retains its separate real-model evidence.
