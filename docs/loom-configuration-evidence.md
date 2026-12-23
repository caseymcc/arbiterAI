# Loom configuration and registration: step 3

Task #1141, 2026-12-23, `localworker-native`.

This step adds the typed `ModelInfo::loomOptions`, strict `loom_options` schema,
parsing, validated layered merging, runtime injection/update, serialization and
injected-config restoration. The optional `Loom` factory is registered only
when `ARBITERAI_ENABLE_LOOM=ON`. Its inference methods return `NotImplemented`;
this step does not implement native ownership, admission, lifecycle/reporting
or modality execution. Those remain the following task steps.

The [setup/configuration guide](../native/loom/README.md) describes the fields,
explicit selection, URI and bound syntax, replacement/preservation rules and
validation limits. Configuration validation reads no model assets, probes no
devices and downloads nothing. Native load must still validate containment,
actual package identities, supported modality/device combinations and
package-specific bounds. The private ABI and source pins are unchanged.

The schema remains version `1.2.0`. Existing provider schemas and the current
version-compatibility rules are preserved. The tests include a legacy envelope,
an unaffected sibling model and image-capable Loom configuration without a
GGUF projector. JSON update rejection preserves model data and revision before
the persistence path is reached. File loading retains its existing revision policy.

## Verification

Commands run directly inside the supplied project container. CPU build commands
request `mm run --lock builder`; the worker reports this lock unmanaged and the
active skill permits CPU tests/builds. No native GPU/NPU execution or running
deployment changes occurred.

```sh
mm run --lock builder -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_LOOM=OFF
mm run --lock builder -- ./build.sh
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LoomConfigTest.*:ModelManager*:ModelConfig*:MockProvider*:ChatClient*:ProviderTest*:ArbiterAITest*'

mm run --lock builder -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR=/mm/task/loom-prefix/lib/cmake/ArbiterLoomNative
mm run --lock builder -- ./build.sh
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LoomConfigTest.*:LoomNativePackagingTests.*:ModelManager*:ModelConfig*:MockProvider*:ChatClient*:ProviderTest*:ArbiterAITest*'
```

All tests use `configTestSupport.h` ownership/isolation, disabled configuration
sync and absent prepared-package paths. They require no weights or cloud keys.
The conditional factory test checks the actual provider identity as well as
ChatClient construction; the disabled branch checks `UnsupportedProvider`
through the completion facade.

The enabled full build and selected suites pass **137/137**, including five
new config/factory tests and four existing native packaging checks.
The disabled build's selection passes **133/133**.

Replayed the pinned native setup from the existing checked source/archive/cache
to refresh its installed README/provenance. No native code or ABI changed.
Installed the enabled ArbiterAI build under `/mm/task/arbiter-prefix`, rebuilt
the existing `tests/installedLoom` C++17 consumer against that prefix and the
separate relocated native prefix, then executed it and its four native checks:

```sh
mm run --lock builder -- cmake --install build/linux_x64_debug \
  --prefix /mm/task/arbiter-prefix
mm run --lock builder -- cmake --build /mm/task/installed-loom-relocated-consumer
/mm/task/installed-loom-relocated-consumer/installed_loom_consumer
/mm/task/installed-loom-relocated-consumer/installed_loom_tests
```

The consumer constructs the current installed facade, creates/joins a real
native host and passes **4/4** existing checks. It uses GCC 13, C++17,
`-Wall -Wextra -Werror` and installed headers; this remains a packaging/host
check, not real-package facade inference. The earlier isolated llama-OFF
library result and full llama-OFF application limitation remain documented in
[step 2](loom-native-packaging-evidence.md); this step does not claim to resolve
or requalify the latter. Final in-tree configuration is Loom OFF with the
existing default native engines and tests enabled.

## Test falsification

The initial test-first run compiled and failed all five new tests because
`"loom"` was absent from the provider enum. The narrower mutations below are
the authoritative behavior-specific evidence. An initial mutation batch used
a stale test object after an edit during compilation; it is excluded. The
refreshed test object and repeated runs establish the failures below.

Each mutation compiles with:

```sh
mm run --lock builder -- cmake --build build/linux_x64_debug \
  --target arbiterai_tests -j 4
```

For every case the selected test runs alone, then the complete containing
`LoomConfigTest.*` suite runs with the same mutation. The driver saves each
original source file, restores its exact bytes in `finally`, compares the
before/after working diff, and records original/restored SHA256 identities.
The final restored build and selected regression suite must pass. No new test
requires a non-falsifiable-test exception.

```text
test:        LoomConfigTest.InjectionPersistsCompleteSelectionAndBounds
break:       src/arbiterAI/modelManager.cpp:387
             parsed.bounds.hostMemoryMb=bounds.at("host_memory_mb").get<int>();
             -> parsed.bounds.hostMemoryMb=bounds.at("device_memory_mb").get<int>();
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomConfigTest.InjectionPersistsCompleteSelectionAndBounds
failed with: hostMemoryMb expected 2048, got 1024; serialized/restored host_memory_mb also 1024
also failed: LoomConfigTest.UpdatesPreserveOrReplaceOptionsAtomicallyAndClearOnProviderChange
             LoomConfigTest.FileOverridesUseTheSameValidatedMergeAndKeepLegacySchema

test:        LoomConfigTest.RejectsMalformedSelectionsWithoutChangingRevisionOrModel
break:       schemas/model_config.schema.json:993
             max_concurrency minimum 1 -> 0 (only the Loom bounds property)
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomConfigTest.RejectsMalformedSelectionsWithoutChangingRevisionOrModel
failed with: max_concurrency=0 update expected false, got true; revision expected 5, got 6; model changed
also failed: LoomConfigTest.FileOverridesUseTheSameValidatedMergeAndKeepLegacySchema

test:        LoomConfigTest.UpdatesPreserveOrReplaceOptionsAtomicallyAndClearOnProviderChange
break:       src/arbiterAI/modelManager.cpp:1014
             existing.loomOptions.reset(); -> existing.loomOptions=existing.loomOptions;
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomConfigTest.UpdatesPreserveOrReplaceOptionsAtomicallyAndClearOnProviderChange
failed with: serialized mock entry contains("loom_options") expected false, got true
also failed: none

test:        LoomConfigTest.FileOverridesUseTheSameValidatedMergeAndKeepLegacySchema
break:       src/arbiterAI/modelManager.cpp:797
             array({modelJsonForValidation(modelJson)}) -> array({modelJson})
             (only loadModelFile's validation envelope)
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomConfigTest.FileOverridesUseTheSameValidatedMergeAndKeepLegacySchema
failed with: merged model ranking expected 91, got 50; omission override was incorrectly skipped
also failed: none

test:        LoomConfigTest.FactoryIsAvailableOnlyInEnabledBuilds
break:       src/arbiterAI/arbiterAI.cpp:203
             else if(provider=="loom") -> else if(provider=="loom-disabled")
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomConfigTest.FactoryIsAvailableOnlyInEnabledBuilds
failed with: enabled build expected non-null ChatClient, got nullptr
also failed: none
```

For each `also failed` result the containing-suite command was:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='LoomConfigTest.*'
```

The schema's later description-only clarification limits the projector
requirement to llama. It changes none of the falsified constraints.
