# HTTP client validation for task 1062

Validated in the project container on 2026-12-12. Commands run from `/app`;
`arbiterai_tests` means `./build/linux_x64_debug/arbiterai_tests`.
Builds and the full/focused gates used `mm run --lock gpu -- ...`; this worker
reported that `gpu` is not managed here. All test commands had outer timeouts.
No model environment variables or network opt-ins were supplied for the default gate.

## Original-code failures

The test-first commit `b5fec4e` left production at `e979fc3`. Each of the five
`ClientInstanceTest` regressions was run alone with
`timeout 30s ./build/linux_x64_debug/arbiterai_tests --gtest_filter=<test name>`,
then together with `--gtest_filter='ClientInstanceTest.*'`:

| Test suffix | Actual failure against original production |
| --- | --- |
| `CompletionUsesConstructedClientWithSingletonUninitialized` | Expected Success, got InvalidRequest; zero completion HTTP requests. |
| `StreamingUsesConstructedClientWithSingletonUninitialized` | Expected Success, got InvalidRequest; zero completion HTTP requests. |
| `InitializeMarksOnlyConstructedClient` | Constructed client remained uninitialized; unrelated singleton became initialized. |
| `ProviderIsIndependentOfInitializedSingleton` | Singleton rejecting provider received one request; expected zero; got InvalidRequest. |
| `NamedConnectionIsIndependentOfInitializedSingleton` | Wrong singleton connection received one request; expected zero; got InvalidRequest. |

All five failed in the suite under the same original defects. Singleton state was
restored by each fixture; no singleton initialization was used to get these tests green.
The task finding and attachment **3641** retain exact selected commands and assertions.

After only fixing instance dispatch, the same streaming test returned Success but
produced `{}` chunks instead of `{"Hello ", "from ", "loopback."}`. The fixture
sent valid coalesced SSE events and `[DONE]` without sleeps. The selected test and
`ClientInstanceTest.*` were run with `timeout 30s`; no other suite test failed.
Task attachment **3643** retains both runs against the original parser. Commit
`56c2c14` then fixed SSE buffering and finite streaming/discovery HTTP bounds.

## Remaining tests: narrow production mutations

Each recipe below built successfully, ran the selected test and then its affected
suite with the identical mutation, and reached the stated assertion (exit 1).
Production files were saved and restored byte-for-byte per recipe. The restored
build passed and `git diff --exit-code` confirmed no residual mutation.

For live recipes, a temporary standalone harness included `tests/httpTestServer.h`,
started `HttpTestServer`, printed its OS-assigned URL, waited on stdin, then stopped
and joined it. It was compiled in the container with:

```bash
mm run --lock gpu -- g++ -std=c++17 -pthread \
  -I/app/build/linux_x64_debug/vcpkg_installed/x64-linux/include \
  /mm/task/fixtureHarness.cpp -o /mm/task/fixtureHarness
```

The actual historical URL is recorded below; replay uses the new URL printed by
the harness. All these requests stayed on loopback. Harness source, mutation driver,
request captures, selected/suite stdout and restored build results are in task
attachment **3645**.

```text
test: HttpClientTest.OpenAIModelDiscoveryUsesConfiguredEndpointAndKey
break: src/arbiterAI/providers/openai.cpp:736 'models.push_back(model["id"]);' -> '/* mutation: omit discovered id */'
command: env -u ARBITERAI_TEST_SERVER_URL timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter=HttpClientTest.OpenAIModelDiscoveryUsesConfiguredEndpointAndKey
failed with: httpClientTests.cpp:58: expected models {"hermetic-chat"}, actual {}.
suite command: env -u ARBITERAI_TEST_SERVER_URL timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter='HttpClientTest.*'
also failed: none
```

```text
test: ClientInstanceTest.ChatSessionRecordsHistoryAndUsage
break: src/arbiterAI/chatClient.cpp:288 'm_stats.promptTokens += response.usage.prompt_tokens;' -> 'm_stats.promptTokens += 0;'
command: env -u ARBITERAI_TEST_SERVER_URL timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ClientInstanceTest.ChatSessionRecordsHistoryAndUsage
failed with: clientInstanceTests.cpp:251: expected stats.promptTokens 7, actual 0.
suite command: env -u ARBITERAI_TEST_SERVER_URL timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ClientInstanceTest.*'
also failed: ClientInstanceTest.ChatSecondTurnSendsPriorContext
```

```text
test: ClientInstanceTest.ChatSecondTurnSendsPriorContext
break: src/arbiterAI/chatClient.cpp:203 'fullRequest.messages = m_history;' -> 'fullRequest.messages.clear();'
command: env -u ARBITERAI_TEST_SERVER_URL timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ClientInstanceTest.ChatSecondTurnSendsPriorContext
failed with: clientInstanceTests.cpp:286: expected second outgoing messages [system "Be precise.", user "Remember the number 42.", assistant "Hello from loopback.", user "What number did I ask you to remember?"], actual only the final user message. The first request also lost its system prompt (line 285).
suite command: env -u ARBITERAI_TEST_SERVER_URL timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ClientInstanceTest.*'
also failed: ClientInstanceTest.ChatSessionRecordsHistoryAndUsage
```

```text
test: ServerCompletionTest.CompletionThroughLibrary
break: src/arbiterAI/providers/openai.cpp:440 'response.text = message["content"].get<std::string>();' -> 'response.text.clear();'
command: ARBITERAI_TEST_SERVER_URL=http://127.0.0.1:59539/ timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerCompletionTest.CompletionThroughLibrary
failed with: serverConnectTests.cpp:191: expected response.text.empty() false, actual true. Completion returned Success.
suite command: ARBITERAI_TEST_SERVER_URL=http://127.0.0.1:59539/ timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ServerCompletionTest.*'
also failed: ServerCompletionTest.ChatClientSessionCompletion, ServerCompletionTest.MultiTurnConversation
```

```text
test: ServerCompletionTest.StreamingCompletionThroughLibrary
break: src/arbiterAI/providers/openai.cpp:586 'if(!chunk.empty())\n                            callback(chunk);' -> 'if(false && !chunk.empty())\n                            callback(chunk);'
command: ARBITERAI_TEST_SERVER_URL=http://127.0.0.1:52193/ timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerCompletionTest.StreamingCompletionThroughLibrary
failed with: serverConnectTests.cpp:223/225: expected nonempty accumulated text and chunkCount > 0, actual empty text and chunkCount 0. Streaming returned Success.
suite command: ARBITERAI_TEST_SERVER_URL=http://127.0.0.1:52193/ timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ServerCompletionTest.*'
also failed: none
```

```text
test: ServerCompletionTest.ChatClientSessionCompletion
break: src/arbiterAI/chatClient.cpp:108 'm_history.push_back(msg);' -> '/* mutation: omit user message from history */'
command: ARBITERAI_TEST_SERVER_URL=http://127.0.0.1:40421/ timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerCompletionTest.ChatClientSessionCompletion
failed with: serverConnectTests.cpp:257: expected history.size() >= 2, actual 1.
suite command: ARBITERAI_TEST_SERVER_URL=http://127.0.0.1:40421/ timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ServerCompletionTest.*'
also failed: ServerCompletionTest.MultiTurnConversation
```

```text
test: ServerCompletionTest.MultiTurnConversation
break: src/arbiterAI/chatClient.cpp:291 'm_stats.estimatedCost += response.cost;\n    m_stats.completionCount++;' -> 'm_stats.estimatedCost += response.cost;\n    m_stats.completionCount += 0;'
command: ARBITERAI_TEST_SERVER_URL=http://127.0.0.1:54761/ timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ServerCompletionTest.MultiTurnConversation
failed with: serverConnectTests.cpp:309: expected stats.completionCount 2, actual 0.
suite command: ARBITERAI_TEST_SERVER_URL=http://127.0.0.1:54761/ timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ServerCompletionTest.*'
also failed: ServerCompletionTest.ChatClientSessionCompletion
```

Unsuitable for a library production mutation:
`HttpClientTest.HealthAndLoadedModelRoutes`,
`ServerConnectTest.HealthEndpointReturnsOk`, and
`ServerConnectTest.ListModelsReturnsNonEmpty` call CPR directly and pin HTTP
health/list/loaded contracts. The default fixture has no library production branch
behind those endpoints; the live checks inspect a separately running server.
Mutating the fake payload would only prove a contract assertion, not client
dispatch; extracting/running the real server is outside scope. These tests are
validated by the recorded default and opt-in fixture executions. URL opt-in/skip
setup is test infrastructure, with no corresponding library branch to mutate;
full unset/empty runs and fixture runs exercise it directly.

Non-falsification attempt (not counted): replacing the first `completionCount++`
at `chatClient.cpp:189` affected only ChatClient streaming statistics;
`ServerCompletionTest.MultiTurnConversation` correctly stayed green. Corrected
the recipe to `ChatClient::updateStats` at lines 291-292; both the selected test
and its suite then failed as recorded above. The ineffective run is retained in
the attachment.

An additional mutation directly falsified configured-key forwarding for discovery:

```text
test: HttpClientTest.OpenAIModelDiscoveryUsesConfiguredEndpointAndKey
break: src/arbiterAI/providers/openai.cpp:702 inside getAvailableModels(),
       auto headers = createHeaders(apiKey); -> auto headers = createHeaders("");
command: env -u ARBITERAI_TEST_SERVER_URL timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter=HttpClientTest.OpenAIModelDiscoveryUsesConfiguredEndpointAndKey
failed with: httpClientTests.cpp:64: requests[0].authorization expected "Bearer discovery-key", actual ""; discovery itself still returned Success and the expected model.
suite command: env -u ARBITERAI_TEST_SERVER_URL timeout 45s ./build/linux_x64_debug/arbiterai_tests --gtest_filter='HttpClientTest.*'
also failed: none
```

The key mutation was restored byte-for-byte, `./build.sh` passed again, and the
same shuffled focused command below passed again (14 passed, 13 skipped).

## Restored gate and endpoint checks

The restored `./build.sh` completed successfully. The normal commands, all with
bounded outer timeouts, were:

```bash
mm run --lock gpu -- timeout 300s ./build.sh
env -u ARBITERAI_TEST_SERVER_URL mm run --lock gpu -- \
  timeout 300s ./build/linux_x64_debug/arbiterai_tests
ARBITERAI_TEST_SERVER_URL= mm run --lock gpu -- \
  timeout 300s ./build/linux_x64_debug/arbiterai_tests
```

Both full runs passed **646 tests**, with **136 skips**, from 782 tests in 108
suites. The six live tests skipped at setup and named `ARBITERAI_TEST_SERVER_URL`.
The nine hermetic HTTP/client tests passed. Unset run: 42.640 s test time
(42.787 s including wrapper); empty run: 50.249 s (50.541 s including wrapper).
Other skips reflect the existing optional model/network/platform requirements.

```bash
mm run --lock gpu -- timeout 90s ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='HttpClientTest.*:ClientInstanceTest.*:ArbiterAIMultimodalTest.*:LlamaProvider*:ServerConnectTest.*:ServerCompletionTest.*' \
  --gtest_shuffle --gtest_random_seed=1062
```

Focused shuffled run: **14 passed**, **13 skipped**, 84 ms. All five existing
`ArbiterAIMultimodalTest` singleton tests passed; seven `LlamaProviderTest` checks
skipped because `NOTHINK_MODEL_PATH` was unset; six live checks skipped by opt-in.
No inference model environment variables were set for this container.

The temporary harness ran the same six opt-in checks at both
`http://127.0.0.1:45637` and `http://127.0.0.1:47879/`:

```bash
ARBITERAI_TEST_SERVER_URL=<printed fixture URL, optionally with trailing slash> \
  mm run --lock gpu -- timeout 60s ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='ServerConnectTest.*:ServerCompletionTest.*'
```

Each run passed **all six**, with no skips, in 7 ms and 8 ms respectively.
Captured requests show `/health`, `/v1/models`, `/api/models/loaded` and
`/v1/chat/completions`, including `stream:true` and both conversation turns for
`hermetic-chat`. These are client/protocol checks against the fixed HTTP fixture;
the LAN run below separately checks the actual server routes.

## Explicit LAN attempt

```bash
ARBITERAI_TEST_SERVER_URL=http://192.168.2.114:8080 \
  mm run --lock gpu -- timeout 90s ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='ServerConnectTest.*:ServerCompletionTest.*'
```

Exit 0: **all six passed**, no skips; 2.730 s test time (2.807 s including wrapper).
Per-test times: health 2 ms, model listing 0 ms, completion 308 ms, streaming
394 ms, ChatClient session 259 ms, two-turn conversation 1765 ms. A bounded
`/api/models/loaded` snapshot immediately afterward showed one loaded model:
`Qwen4-35B-A3B`, variant `UD-Q4_K_XL`. No availability, missing-model or request-timeout
limitation was encountered. Model output and these timings remain outside the merge gate.

Full gate output, key-forwarding mutation, fixture captures, replay scripts and
LAN model snapshot are in task attachment **3648**. Other mutation runs are in
attachment **3645**.
This change has no visual product result requiring screenshots.
