# Portable prefix message hints: step 2 evidence

Task #1106 step 2 adds `Message::cacheCheckpoint`, JSON `cache_checkpoint`,
and `kMaxMessageCheckpoints=16`. This is the public metadata/validation step;
it does not implement token-boundary mapping or portable capture/reuse.
See [the boundary audit](portable-prefix-boundary-contract.md) for step 1,
[the C++ contract](developer.md#message) and [the HTTP contract](server.md).

The step 2 implementation and all ten new metadata tests have completed
validation. Each new test has an observed assertion-level failure under a narrow
mutation, run alone and with its owning suite, followed by exact source
restoration. The initial focused coverage passed ten tests; the affected
metadata suites passed all 57 tests without skips.

These CPU metadata tests use owned providers, loopback HTTP or requests refused
before model loading; they require no model fixtures or GPU inference. Build jobs
hold the required GPU lease and run `./build.sh` inside the project container.
Raw commands, logs, XML, patches and SHA-256 restoration checks are retained in
the step 2 task evidence archive. No real-model or timing result is claimed for
this API-only step.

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

```text
test: ChatRequestTest.CheckpointHintsReachProviderInBothModes
break: src/server/chatRequest.cpp:29 `m.cacheCheckpoint=msg.at("cache_checkpoint").get<bool>();` -> `m.cacheCheckpoint=false;`
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatRequestTest.CheckpointHintsReachProviderInBothModes --gtest_output=xml:/mm/task/step2/server-forwarding-isolated.xml
failed with (expected/actual, observed assertion):
/app/tests/chatRequestTests.cpp:109
Value of: provider->lastRequest.messages[1].cacheCheckpoint
  Actual: false
Expected: true
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ChatRequestTest.*' --gtest_output=xml:/mm/task/step2/server-forwarding-suite.xml
suite result: 14 tests, 2 failed, 0 skipped
also failed: ChatRequestTest.InvalidCheckpointMetadataRefusesBeforeVariantLoadingOrSse
```

```text
test: ChatRequestTest.InvalidCheckpointMetadataRefusesBeforeVariantLoadingOrSse
break: src/server/chatRequest.cpp:30 `++checkpointCount>kMaxMessageCheckpoints` -> `++checkpointCount>kMaxMessageCheckpoints+1`
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ChatRequestTest.InvalidCheckpointMetadataRefusesBeforeVariantLoadingOrSse --gtest_output=xml:/mm/task/step2/server-limit-isolated.xml
failed with (expected/actual, observed assertion):
/app/tests/chatRequestTests.cpp:141
Expected equality of these values:
  response.status
    Which is: 404
  400
{"error":{"code":"model_not_found","message":"Model 'text-model:unavailable' not found","param":"model","type":"invalid_request_error"}}
Google Test trace:
/app/tests/chatRequestTests.cpp:134: [{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"},{"cache_checkpoint":true,"content":"guidelines","role":"user"}]
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ChatRequestTest.*' --gtest_output=xml:/mm/task/step2/server-limit-suite.xml
suite result: 14 tests, 1 failed, 0 skipped
also failed: none
```

```text
test: HttpClientTest.OpenAIForwardsExplicitCheckpointHintsInBothModes
break: src/arbiterAI/providers/openai.cpp:250 `msgJson["cache_checkpoint"]=true;` -> `msgJson["cache_checkpoint"]=false;`
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=HttpClientTest.OpenAIForwardsExplicitCheckpointHintsInBothModes --gtest_output=xml:/mm/task/step2/openai-forwarding-isolated.xml
failed with (expected/actual, observed assertion):
/app/tests/httpClientTests.cpp:87
Expected equality of these values:
  wire.body["messages"][1].value("cache_checkpoint", false)
    Which is: false
  true
suite command: ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=HttpClientTest.*' --gtest_output=xml:/mm/task/step2/openai-forwarding-suite.xml
suite result: 3 tests, 1 failed, 0 skipped
also failed: none
```

## Restoration and final gate

Each mutated source was restored byte-for-byte from its pre-mutation copy;
the archive contains SHA-256 restoration records and the exact mutation
patches. No mutation is part of the committed source. The final restored
`mm run --lock gpu -- ./build.sh` passed. Staged and unstaged diffs were
inspected after restoration.

The affected metadata suites passed 57 tests, with zero failures/skips:

```sh
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=MessageCheckpointTest.*:ArbiterAITest.*:ChatClient*:InferenceSchedulerTest.*:LlamaCheckpointMetadataTest.*:ChatRequestTest.*:HttpClientTest.*' --gtest_output=xml:/mm/task/step2/restored-owners.xml
```

The ordinary gate passed 946 tests with 242 model/optional-fixture skips and zero failures:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=*' --gtest_output=xml:/mm/task/step2/restored-full.xml
```

The pre-existing disabled step 1 provider acceptance test remains disabled
until the subsequent mapping/capture/restore steps implement its behavior.
Skipped model tests do not count as integration evidence. This step claims
metadata correctness only; step 1 retains its separate real-model evidence.
