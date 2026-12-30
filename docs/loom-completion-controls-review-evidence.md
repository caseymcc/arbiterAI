# Loom completion controls review fix

Task #1141, review item 2, step 17. Reviewed base: `625ae11`.

Completion previously ignored nonempty `api_key` and an explicit conflicting
`provider`. The common Loom completion validator now rejects both with
`InvalidRequest`, before facade completion/batch cache lookup and before direct
provider admission. The same validator runs for streaming and ChatClient.
ChatClient now preserves the request's provider field when assembling its full
conversation; its existing validation also checks credentials inherited from
the session configuration.

An omitted provider or explicit `provider="loom"` is accepted. Omitted or empty
credentials remain accepted. Other explicit provider values fail, consistent
with Loom's audio/image methods. No credential is sent to the native adapter.
The configured model still determines routing; this does not add provider
override routing. The native SDK, ABI, packages and learned oracles are unchanged.

## Observed test-first failures

Both regressions were written and compiled against unchanged production code.
The exact test-only patch against `625ae11` is retained in the task attachment.
Each test was selected alone, then their containing suite was run with the
same prior behavior:

```text
test: LoomTextTests.RejectsCredentialsAndConflictingProviderAcrossCompletionPaths
break: unchanged base625ae11 validation/ChatClient assembly; add regression first
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomTextTests.RejectsCredentialsAndConflictingProviderAcrossCompletionPaths
failed with: direct/facade/ChatClient completion and streaming expected
             InvalidRequest(6), got Success(0), for both controls;
             backend calls expected0, got7 then14; callbacks expected0, got1;
             history expected0, got3; loaded models expectedempty, gotnonempty;
             batch expectedempty model, gotpopulated model;
             session credentials also accepted, cumulative backend16 vs0
also failed: LoomTextTests.CachedCredentialsAndConflictingProviderCannotBypassValidation;
             containing --gtest_filter='LoomTextTests.*': 9passed/2failed

test: LoomTextTests.CachedCredentialsAndConflictingProviderCannotBypassValidation
break: unchanged same validation/assembly; seed owned invalid-request caches first
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomTextTests.CachedCredentialsAndConflictingProviderCannotBypassValidation
failed with: facade/ChatClient completion expected InvalidRequest(6), got Success(0);
             response "stale cached answer" vs expectednotstale;
             session cache count expected0, got1; batch returned populated model.
             Both api_key and provider subcases observed these failures.
             Valid explicitloom session cache request missed too (4 vs cached answer).
also failed: LoomTextTests.RejectsCredentialsAndConflictingProviderAcrossCompletionPaths;
             same containing11-test run: 9passed/2failed
```

No existing test failed in the containing-suite run. These were assertion
failures after successful compilation and fixture setup. No deliberate product
mutation was used or retained. The tests are unchanged from their observed
test-first failures.

The first regression covers direct provider, facade, batch and ChatClient
completion, all three streaming entry points, callbacks/history/backend/load
side effects and inherited session credentials. It then requires all seven
paths to succeed with empty credentials, both with omitted provider and with
explicit `loom`, guarding against blanket rejection.

The second regression seeds facade and session caches for each invalid request,
including ChatClient's former key that discarded `provider`. Rejected calls
must neither retrieve cached text nor increment the session cache-hit count.
Valid explicit `loom` / empty-key cache hits must still succeed without loading
a model or calling the backend. Fixtures own their configuration/cache paths
and disable config sync.

## Verification

Commands run directly in the project container, under per-job `gpu` locks:

```sh
cmake -S . -B build/linux_x64_debug -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR=/mm/task/step15-native-prefix/lib/cmake/ArbiterLoomNative \
  -DARBITERAI_BUILD_SERVER=ON
./build.sh
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter=LoomTextTests.RejectsCredentialsAndConflictingProviderAcrossCompletionPaths
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter=LoomTextTests.CachedCredentialsAndConflictingProviderCannotBypassValidation
./build/linux_x64_debug/arbiterai_tests --gtest_filter='LoomTextTests.*'
./scripts/checkLoomBuild.sh enabled /mm/task/step15-native-prefix
source /mm/task/step11-env.sh
./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
  --gtest_filter=LoomNativeTextQualification.DISABLED_PreparedFacadeCompletionChatAndStreaming
./scripts/checkLoomBuild.sh disabled
cmake -S . -B build/linux_x64_debug -UCMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative
```

Both fixed regressions pass individually, the containing suite passes
**11/11**, and the enabled full build and selected regressions pass **421/421**.
The existing real Qwen native text fixture passes **1/1**, with its unchanged
exact publisher-reference/usage checks through completion, ChatClient and
ordered streaming, plus unload. The fixture disables config sync and denies
network and executable launches before inference. It is an incremental text
check, not a new full nine-row qualification or installed-consumer run.

The default Loom-disabled full build and selected regressions pass **358/358**,
including the script's checks for no native Loom symbols/dependency. The
primary configuration is restored to Loom OFF, llama/server/VibeVoice/Sherpa
ON, with the temporary find-package-disable diagnostic flag removed.

Adapter 0.9.0 / ABI 1 and its DSO SHA256 remain unchanged:
`412ae08a964762387d2f0a514771308d4c04a3df91d24d68f623c4b01456412e`.
No deployment was stopped or evicted. The earlier unresolved text readiness
observations and memory/retirement limitations remain unchanged.
