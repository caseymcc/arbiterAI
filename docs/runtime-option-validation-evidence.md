# Runtime option validation evidence

Task #1056, step 1, December 12, 2026.

Baseline: `8cf9668` (the run's `origin/main`), containing both `e979fc3`
and upstream PR #27's `276eaab`. All commands ran inside the project container.
No model download, inference, server process or large worker allocation was used.

## Pinned thread-count consumers

`vcpkg/custom_ports/llama-cpp/vcpkg.json` pins version `12977`, and its
`portfile.cmake` selects upstream tag `b12977`. Inspection of that tag shows:

| Source | Evidence |
| --- | --- |
| `src/llama-context.cpp:201-202,3148-3164` | Both context thread counts are retained, then the generation or batch count is passed to the backend's setter. |
| `ggml/src/ggml-cpu/ggml-cpu.cpp:253-257` | The CPU backend stores the requested count without clamping it. |
| `ggml/src/ggml-cpu/ggml-cpu.c:2407-2650,2969-3212` | Several operations use the full requested thread count; graph planning uses it for task and work-buffer sizes. The `MIN(max_tasks, n_threads)` at the end is not a fixed safety limit. |
| `ggml/src/ggml-cpu/ggml-cpu.c:3559-3565,3496-3527` | Without a supplied pool, graph execution allocates worker state from the count, then starts that many workers (or uses the OpenMP path). Worker creation failure asserts in the non-OpenMP path. |
| `ggml/include/ggml.h:52` | `GGML_MAX_N_THREADS` is 512, also present in the installed header used by this build. |

The registry now caps `n_threads` and `n_threads_batch` at 512, using ggml's
thread/affinity limit as the application ceiling. This bounds explicit requests;
it does not promise that every host has resources to start 512 workers.
Tests only parse these boundary values; they never create workers.

`n_cpu_moe` is capped at 256. `cpu_moe` continues to request all layers.
Every other integer receives its native `int` bounds in the registry, intersected
with its existing option bounds. The generated catalog, embedded schema source
and dashboard catalog fixture advertise those same bounds.

## Test-first failures

The four new tests were compiled and run before changing production code,
the schema or the fixture. Each individual command below exited 1 with ordinary
Google Test assertion failures. The containing-file command was also run:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.*'
```

It ran 13 tests: the four new tests failed and all nine existing tests passed.
The `also failed` lists below come from that run.

```text
test: RuntimeOptionsRegistryTest.EveryIntegerRejectsOverflowBeforeAssignment
break: none (test first); baseline runtimeOptions.cpp:230 converts with get<T>() before checking the range
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.EveryIntegerRejectsOverflowBeforeAssignment'
failed with: reasoning_budget=-2147483649: expected parseRuntimeOptions false, got true;
             expected one out-of-range error, got none;
             expected previous reasoning_budget=0, got 2147483647
also failed: SharedFieldValidatorRejectsIntegerOverflow,
             IntegerBoundsAreAdvertisedAndInclusive,
             ModelConfigsRefuseIntegerOverflowWithDiagnostics
```

```text
test: RuntimeOptionsRegistryTest.SharedFieldValidatorRejectsIntegerOverflow
break: none (test first); baseline checkSamplingFields shares parseOption's narrowing-before-range check
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.SharedFieldValidatorRejectsIntegerOverflow'
failed with: sampling.top_k=-2147483649 and 4294967296:
             expected checkSamplingFields false, got true;
             expected "runtime option 'top_k' is out of range", got no errors
also failed: EveryIntegerRejectsOverflowBeforeAssignment,
             IntegerBoundsAreAdvertisedAndInclusive,
             ModelConfigsRefuseIntegerOverflowWithDiagnostics
```

```text
test: RuntimeOptionsRegistryTest.IntegerBoundsAreAdvertisedAndInclusive
break: none (test first); baseline buildRegistry lacks native maxima and the MoE/thread caps
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.IntegerBoundsAreAdvertisedAndInclusive'
failed with: reasoning_budget: expected maximum=2147483647, got nullopt;
             n_cpu_moe: expected maximum=256, got nullopt;
             n_cpu_moe=257: expected parseRuntimeOptions false, got true
also failed: EveryIntegerRejectsOverflowBeforeAssignment,
             SharedFieldValidatorRejectsIntegerOverflow,
             ModelConfigsRefuseIntegerOverflowWithDiagnostics
```

```text
test: RuntimeOptionsRegistryTest.ModelConfigsRefuseIntegerOverflowWithDiagnostics
break: none (test first); baseline model-config schema has no maximum for these integers
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.ModelConfigsRefuseIntegerOverflowWithDiagnostics'
failed with: {"n_cpu_moe":257}: expected validateConfig and addModelFromJson false,
             got true; expected diagnostic containing runtime_options, got none
also failed: EveryIntegerRejectsOverflowBeforeAssignment,
             SharedFieldValidatorRejectsIntegerOverflow,
             IntegerBoundsAreAdvertisedAndInclusive
```

The overflow matrices cover every registry integer, including both groups, with
signed `INT_MAX+1`, signed `INT_MIN-1`, unsigned 4294967296 and `UINT64_MAX`.
They assert the exact range diagnostic, preserve an existing field, leave an
unset field unset, and retain a valid neighboring option. Wrong JSON types have
their distinct integer-type diagnostic. Boundary tests round-trip each option's
minimum and its signed/unsigned maximum, and reject adjacent out-of-range values.
The config test exercises both schema validation and model insertion diagnostics.

No deliberate production break was needed or left behind. The existing
`SchemaRuntimeOptionsMatchRegistry` and `DashboardFixtureMatchesTheCatalog`
scans were unchanged; both passed after synchronization.

## Validation after implementation

```sh
mm run --lock builder -- ./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.*:ModelConfigSchemaTest.*:ModelConfigEnforcementTest.*'
./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSamplingDefaultsTest.*'
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.*'
```

The normal build passed, including the existing proxy, server, web dashboard
and native dashboard test target. All 19 registry/schema/enforcement tests
and all 13 sampling tests passed. All 41 native `ConfigTest` tests passed.
The host reported `builder` and `gpu` as
unmanaged and allowed the commands to proceed, consistent with the skill's
CPU-build policy.

The full library/dashboard suites and the bounded HTTP invalid-load/follow-up
check remain scheduled for step 5, after the other validation changes.

# GGUF metadata and MoE placement evidence

Task #1056, step 2, December 12, 2026.

The placement estimator and fresh-load parameter builder now share checked GGUF
block-count extraction. `general.architecture` must exist and be `STRING`, and
`<arch>.block_count` must exist and be `UINT32`. Diagnostics include the actual
key, expected/actual type or missing-key reason, and filename. Metadata owners
release both GGUF and ggml contexts on every return, including failed opens.
No weights are read while checking metadata.

The file-aware `buildModelParams` overload is the builder used by
`ModelRuntime::loadLlamaModel`. It reads the checked count before expanding MoE
patterns. Missing or malformed metadata yields `FileCorrupt`, a `redownload`
action and a recoverable error through the existing load-error path. The fit
caller's conservative warning remains unchanged. Context creation for fresh
loads and Ready promotion is unchanged.

Known counts covered by a positive `n_cpu_moe` use the single upstream expert
pattern, like `cpu_moe`. Partial requests retain their per-layer patterns, zero
is disabled, and explicit overrides still precede generated overrides. Unknown
counts expand at most the registry's 256 layers; direct C++ values outside the
registry bounds also fail before expansion. Layer/output arithmetic uses
`int64_t` without narrowing the `uint32_t` count. Tensor block indices use checked
unsigned parsing, and tensor-byte totals refuse signed overflow.

## Test-first failures

These three tests ran against unchanged production code individually and then
as `SyntheticPlacementGguf.*` (three failures). The fixtures are written with
`gguf_init_empty`, typed setters and `gguf_write_to_file`, without downloads.
Wrong-type reads run in isolated children: the parent asserts normal exit plus
the key diagnostic, so a native assertion cannot kill the whole suite.

```text
test: SyntheticPlacementGguf.WrongMetadataTypesReturnKeyDiagnosticsWithoutAborting
break: none (test first); original llamaParams.cpp read typed GGUF values without type guards
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SyntheticPlacementGguf.WrongMetadataTypesReturnKeyDiagnosticsWithoutAborting'
failed with: expected child exit 0 with offending key and expected-type reason;
             got signal 6 / GGML_ASSERT for i32 and string block_count and non-string architecture
also failed: MissingMetadataAndUnreadableFilesHaveDiagnostics, Uint32BlockCountsDoNotNarrowOrOverflow
```

```text
test: SyntheticPlacementGguf.MissingMetadataAndUnreadableFilesHaveDiagnostics
break: none (test first); original placement reader accepted absent metadata and an empty file list
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SyntheticPlacementGguf.MissingMetadataAndUnreadableFilesHaveDiagnostics'
failed with: expected false and missing-key diagnostic, got true and no diagnostic;
             expected false for empty files, got true
also failed: WrongMetadataTypesReturnKeyDiagnosticsWithoutAborting, Uint32BlockCountsDoNotNarrowOrOverflow
```

```text
test: SyntheticPlacementGguf.Uint32BlockCountsDoNotNarrowOrOverflow
break: none (test first); original placement reader narrowed UINT32_MAX to int
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SyntheticPlacementGguf.Uint32BlockCountsDoNotNarrowOrOverflow'
failed with: expected cpuBytes=128/gpuBytes=64/layersOffGpu=true;
             got cpuBytes=0/gpuBytes=192/layersOffGpu=false
also failed: WrongMetadataTypesReturnKeyDiagnosticsWithoutAborting, MissingMetadataAndUnreadableFilesHaveDiagnostics
```

## Narrow falsifications after implementation

Each mutation below compiled successfully, ran its named test individually,
then ran the containing file or suite with the same mutation. All mutations
were restored from saved copies of the working files, preserving the intended
changes. Commands were prefixed with `mm run --lock gpu --`; builds used
`mm run --lock builder -- cmake --build build/linux_x64_debug --target arbiterai_tests -j 4`.
The containing-file command for parameter/placement tests was:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaParamsTest.*:WeightPlacementTest.*:SyntheticPlacementGguf.*'
```

It ran 25 tests (26 once the tensor-index test was added); three existing tests
requiring downloaded models skipped. Only failures listed below occurred.

```text
test: LlamaParamsTest.KnownMoeCountsCompressAllLayersAndPreserveOverrideOrder
break: src/arbiterAI/llamaParams.cpp:175, tensorOverrides: add false&& to the known-block-count compression condition
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaParamsTest.KnownMoeCountsCompressAllLayersAndPreserveOverrideOrder'
failed with: n_cpu_moe=2 with two known blocks: expected 3 overrides including two explicit ones, got 4
also failed: SyntheticPlacementGguf.FileLoadParamsUseTheCheckedCountBeforeExpandingOverrides
```

```text
test: SyntheticPlacementGguf.FileLoadParamsUseTheCheckedCountBeforeExpandingOverrides
break: src/arbiterAI/llamaParams.cpp:175, tensorOverrides: add false&& to the known-block-count compression condition
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SyntheticPlacementGguf.FileLoadParamsUseTheCheckedCountBeforeExpandingOverrides'
failed with: expected model tensor_buft_overrides[1] to equal MoeExpertsPattern, got the blk.0-specific pattern;
             expected overrides[2] to be the null terminator, got another pattern
also failed: LlamaParamsTest.KnownMoeCountsCompressAllLayersAndPreserveOverrideOrder
```

```text
test: LlamaParamsTest.UnknownMoeCountsStayBoundedByTheRegistry
break: src/arbiterAI/llamaParams.cpp:169, tensorOverrides: cpuLayers<0||cpuLayers>spec->maximum.value()
       -> cpuLayers< -1||cpuLayers>spec->maximum.value()+1
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaParamsTest.UnknownMoeCountsStayBoundedByTheRegistry'
failed with: expected false and "runtime option 'n_cpu_moe' is out of range" for -1 and 257;
             got true and empty error; 257 generated overrides instead of none
also failed: none
```

```text
test: SyntheticPlacementGguf.FileLoadParamsRejectBadMetadataWithoutAbortingOrExpanding
break: src/arbiterAI/llamaParams.cpp:434, file-aware buildModelParams: storage.invalidMetadata=true -> false on the metadata-error return
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SyntheticPlacementGguf.FileLoadParamsRejectBadMetadataWithoutAbortingOrExpanding'
failed with: expected normal child exit 0, got exit 1 for all five malformed/missing-key cases;
             unreadable-file invalidMetadata expected true, got false
also failed: none
```

```text
test: SyntheticPlacementGguf.PlacementUsesPartialAndAllLayerMoePatterns
break: src/arbiterAI/llamaParams.cpp:285, readWeightPlacement: pass explicitOptions instead of options to the counted tensorOverrides call
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SyntheticPlacementGguf.PlacementUsesPartialAndAllLayerMoePatterns'
failed with: expected CPU bytes 64 for partial and 128 for all layers, got 0;
             expected 64 with an earlier explicit GPU override, got 0
also failed: none
```

```text
test: ModelRuntimeTest.BadGgufMetadataWarnsDuringFitAndFailsLoadRecoverably
break: src/arbiterAI/modelRuntime.cpp:2429, loadLlamaModel: buildModelParams(options, modelStorage, filePath)
       -> buildModelParams(options, modelStorage)
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelRuntimeTest.BadGgufMetadataWarnsDuringFitAndFailsLoadRecoverably'
failed with: expected child exit 0 with FileCorrupt, redownload, recoverable and filename/key summary;
             got exit 1 with reason=backend_error and generic loader-failure summary
also failed: none (measured with --gtest_filter='ModelRuntimeTest.*': 63 tests, 62 passed)
```

The runtime test also captures and asserts the unchanged conservative fit
warning and successfully loads a mock model immediately after the failed GGUF
load. Together with the file-builder pattern test, it covers the actual runtime
call site and its checked-count parameter construction.

```text
test: SyntheticPlacementGguf.TensorBlockIndicesAreParsedWithoutThrowing
break: src/arbiterAI/llamaParams.cpp:330, readWeightPlacement: onGpu=layerIndex>=static_cast<uint64_t>(firstGpuLayer)
       -> onGpu=std::stoi(index)>=firstGpuLayer
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SyntheticPlacementGguf.TensorBlockIndicesAreParsedWithoutThrowing'
failed with: EXPECT_NO_THROW expected no exception, got std::out_of_range with description "stoi";
             expected successful read, got false
also failed: none
```

Raw individual and suite logs are under `$MM_TASK_DIR/step2`, including each
baseline run and the `compression`, `bound`, `metadata-flag`, `placement`,
`runtime-callsite` and `tensor-index` falsifications. No repository-scan exception
is needed for this step: every new test has an observed behavioral failure.

An additional direct type-guard mutation verified the file-load test's isolation,
beyond the error-classification mutation above:

```text
test: SyntheticPlacementGguf.FileLoadParamsRejectBadMetadataWithoutAbortingOrExpanding
break: src/arbiterAI/llamaParams.cpp:198, checkedBlockCount:
       else if(gguf_get_kv_type(metadata, index)!=expected)
       -> else if(false&&gguf_get_kv_type(metadata, index)!=expected)
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SyntheticPlacementGguf.FileLoadParamsRejectBadMetadataWithoutAbortingOrExpanding'
failed with: parent expected child exit 0 with key diagnostic, got signal 6 / GGML_ASSERT
             for i32/string block_count and non-string architecture
also failed: SyntheticPlacementGguf.WrongMetadataTypesReturnKeyDiagnosticsWithoutAborting
             (containing file: 26 tests, 21 passed, 3 skipped, only these 2 failed)
```

The `metadata-type-guard` logs contain those runs. The type guard was restored
before the final normal build and passing validation.

The isolated checks set `death_test_style=threadsafe` so a full-suite process
with existing worker threads re-executes a child instead of forking its thread
state. After this harness adjustment, both wrong-type tests were falsified
individually and in their containing file again with the type guard removed;
only those two tests failed. The runtime test and its 63-test suite were also
repeated with the builder call-site mutation; only that test failed. Those logs
use the `threadsafe-type-guard` and `threadsafe-runtime-callsite` prefixes.

```text
test: SyntheticPlacementGguf.TensorByteTotalsCannotWrap
break: src/arbiterAI/llamaParams.cpp:337, readWeightPlacement:
       if(bytes>static_cast<uint64_t>(std::numeric_limits<int64_t>::max()-total))
       -> if(false&&bytes>static_cast<uint64_t>(std::numeric_limits<int64_t>::max()-total))
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='SyntheticPlacementGguf.TensorByteTotalsCannotWrap'
failed with: expected false plus filename/range diagnostic, got true and empty error;
             expected gpuBytes>=0, got -9223372036854775808
also failed: none (containing file: 27 tests, 23 passed, 3 skipped, only this test failed)
```

This test writes only headers for two large tensor shapes; it never allocates
or writes their weight data. The `byte-total` logs contain its individual and
file runs. The byte-total guard was restored afterward.

## Validation after implementation

```sh
mm run --lock builder -- ./build.sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaParamsTest.*:WeightPlacementTest.*:SyntheticPlacementGguf.*:ModelRuntimeTest.*:RuntimeOptionsRegistryTest.*:ModelConfigSchemaTest.*:ModelConfigEnforcementTest.*:LlamaSamplingDefaultsTest.*'
```

The normal build passed, including the library, proxy, CLI, server, web
dashboard and native dashboard test target. The final combined run executed
122 tests across eight suites: 119 passed and three existing downloaded-model
placement tests skipped (`MOE_MODEL_PATH`/`GPTOSS_MODEL_PATH` unset). Every new
synthetic and runtime regression ran and passed. No large model, weight-buffer
allocation, inference or long-lived server was needed. XML and stdout are saved
as `$MM_TASK_DIR/step2/targeted-final.{xml,log}`. No deliberate break remains.

The full library/dashboard runs, bounded HTTP invalid-load/follow-up check and
UI evidence remain scheduled for step 5. Step 3 is next; this run changed only
step 2's GGUF/MoE contract and supporting regressions/evidence.

# Model config entry isolation and file diagnostics evidence

Task #1056, step 3, December 12, 2026.

`loadModelFile` now reads a rejected entry's name only from an object with a
string `model` field. Other shapes use `?`, so warning formatting cannot abandon
the remaining entries. Each rejection still uses the existing embedded schema
and includes its full schema reason and filename. Model merging is unchanged.

Failed opens, invalid JSON, non-object roots, missing `models`, and non-array
`models` now produce file warnings. The outer exception handler includes
`e.what()` instead of silently returning false. Existing boolean return
conventions remain: file errors return false, while schema-invalid entries are
skipped independently. Other config files continue loading.

## Test-first failures

All three new tests were compiled against the unchanged `51e4459` loader and
observed failing individually, then together as `ModelConfigEnforcementTest.*`.
The suite ran five tests: these three failed and the two existing tests passed.
The file-diagnostic test uses non-fatal warning-count assertions so all five
invalid inputs run even when no warning is emitted. Its individual and suite
runs were repeated against the unchanged loader after that harness adjustment.
These are behavioral assertion failures, not compilation or setup failures.

```text
test: ModelConfigEnforcementTest.MalformedEntriesWarnOnceAndPreservePrefixAndSuffix
break: none (test first); modelManager.cpp:676 uses modelJson.value("model", "?") while warning about schema-invalid entries
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigEnforcementTest.MalformedEntriesWarnOnceAndPreservePrefixAndSuffix'
failed with: expected initialization true, got false; expected good/after and their mock providers, got absent/nullopt;
             expected 3 surviving models, got 1 (before); expected 2 warnings naming this file, got 0
also failed: InvalidFilesWarnWithReasonsAndOtherFilesStillLoad, UnreadableFileWarnsAndOtherFilesStillLoad
```

The passing test asserts exactly one `Skipping model '?'` warning per invalid
entry (a string and an object with numeric `model`), with the exact filename and
schema validation reason. It verifies both model info and provider lookup for
`before`, `good`, and `after`, and verifies that only those three models survive.

```text
test: ModelConfigEnforcementTest.InvalidFilesWarnWithReasonsAndOtherFilesStillLoad
break: none (test first); modelManager.cpp:663-665 returns false silently for bad envelopes, and :746-748 catches exceptions silently
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigEnforcementTest.InvalidFilesWarnWithReasonsAndOtherFilesStillLoad'
failed with: each of invalid JSON, array root, absent models, object-valued models, and numeric schema_version
             expected 1 warning naming invalid.json, got 0 (five assertion failures)
also failed: MalformedEntriesWarnOnceAndPreservePrefixAndSuffix, UnreadableFileWarnsAndOtherFilesStillLoad
```

The passing test verifies a filename-prefixed warning with `parse_error`, the
specific envelope reason, or `type_error` as appropriate. Each iteration also
asserts that the valid model from a separate config file loads successfully.
The numeric `schema_version` case exercises the named outer exception handler.

```text
test: ModelConfigEnforcementTest.UnreadableFileWarnsAndOtherFilesStillLoad
break: none (test first); modelManager.cpp:660 attempts parsing without checking that the file opened, then silently catches the exception
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigEnforcementTest.UnreadableFileWarnsAndOtherFilesStillLoad'
failed with: expected 1 warning naming unreadable.json, got 0
also failed: MalformedEntriesWarnOnceAndPreservePrefixAndSuffix, InvalidFilesWarnWithReasonsAndOtherFilesStillLoad
```

This fixture uses a dangling `.json` symlink so failed-open coverage works even
when the container runs as root; changing permission bits would not reliably
make a file unreadable. It skips only if the host cannot create a symlink. It ran
without skipping here and asserts the exact `cannot open file for reading`
warning and survival of the valid model in another file. All captures are scoped
spdlog warning sinks, removed at destruction, and filtered by the specific file.

Raw individual/suite failures are under `$MM_TASK_DIR/step3/baseline-*.log` and
`baseline-all-cases-*.log`. No deliberate break remains.

## Validation after implementation

```sh
mm run --lock builder -- ./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigSchemaTest.*:ModelConfigEnforcementTest.*:ModelManager*'
```

The normal build passed, including the native dashboard target, proxy, CLI and
server. All 45 targeted tests passed across five suites, without skips, including
the default-config/schema compatibility coverage. Output and XML are saved as
`$MM_TASK_DIR/step3/targeted-final.{log,xml}`. This host does not manage the
`builder` lock; `mm run` reported that and proceeded as its project skill allows
for CPU builds.

The full library/dashboard runs and final HTTP/UI evidence remain scheduled for
step 5. Step 4 (bundled examples) is next; this run changes only step 3 and its
supporting tests and evidence.

# Bundled example configuration evidence

Task #1056, step 4, December 12, 2026.

The mock and cloud examples now live in `examples/config/models/`, and both the
mock executable and proxy example initialize with `{"examples/config"}`. The
mock config retains `mock-model` and `mock-chat`, uses `model` identifiers and
supported context/token/pricing fields, and drops the obsolete fields. The cloud
config has one schema-shaped entry for each of OpenAI, Anthropic, DeepSeek and
OpenRouter, with schema version `1.2.0` and no download metadata. No schema was
loosened. A narrow `.gitignore` exception keeps these example JSON files tracked
without changing the downloaded-model cache exclusion.

CMake now builds `arbiterAI-mock` beside CLI/proxy. The example includes the
ChatClient interface, checks completion errors and exact echo/streaming results
for both mock models, and demonstrates history and usage statistics. It clears
history before selecting a different echo response, since the mock provider
uses the first echo tag in all messages. `--offline` disables config sync for
this example process; normal initialization defaults are unchanged. Documentation
uses directory initialization, valid schema fields and the current build/run
paths, and labels the retained HTTP proxy as an example.

## Test-first failures

Both new tests were compiled against unchanged `0c0bbb6` example files and run
individually, then together with `ModelConfigSchemaTest.*`. That six-test suite
had exactly two failures and four passes. Raw individual/suite output is under
`$MM_TASK_DIR/step4/before-*.log`. These were assertion failures after test
execution, not compiler or fixture setup failures.

```text
test: ModelConfigSchemaTest.EveryExampleConfigValidates
break: none (test first); old examples/mock_models.json lacks model keys, and examples/model_config_v2.json uses an unsupported provider
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigSchemaTest.EveryExampleConfigValidates'
failed with: expected validateConfig true, got false; mock_models.json: required property 'model' not found;
             model_config_v2.json: /models/0/provider "meta" not found in required enum
also failed: ExampleDirectoryLoadsMockModelsAndEcho
```

This is a repository/schema scan with no behavioral branch to disable; it
already demonstrated rejection of the unchanged invalid fixtures. It recursively
checks all example JSON objects with a top-level `models` array, reports full
filenames on failure and requires at least one checked config. All four current
model configs pass, including the unchanged `multimodal_models.json` and
`stt_models.json`; `server_config.json` has no model array and is excluded.

```text
test: ModelConfigSchemaTest.ExampleDirectoryLoadsMockModelsAndEcho
break: none (test first); unchanged examples have no examples/config/models directory
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigSchemaTest.ExampleDirectoryLoadsMockModelsAndEcho'
failed with: expected ai.initialize({source/examples/config}) == ErrorCode::Success (0), got error code 6
also failed: EveryExampleConfigValidates
```

The passing smoke test explicitly disables config sync, with the runner's
isolated empty remote-cache defaults. It discovers both mock identifiers from
the real example directory, checks their mock provider, creates ChatClients,
and asserts exact completion/streaming text plus the stream's final callback.
No API keys, network access, model download or inference are needed.

## Verification

```sh
./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigSchemaTest.*:ModelConfigEnforcementTest.*:MockProviderTest.*'
./build/linux_x64_debug/arbiterAI-mock --offline
```

The normal build passed, including the new mock executable, existing proxy,
CLI/server and native dashboard tests. All 36 targeted tests passed with no
skips. The executable printed `mock-model assistant: 4` and
`mock-chat assistant: 4`, streamed `one, two, three, four, five` for each, and
exited 0 with `All mock examples completed successfully!`. Logs are saved under
`$MM_TASK_DIR/step4/{targeted,mock-example}.log`.
CPU builds and mock-only tests require no hardware lock on this host under the
project-specific master-mind skill. No server process was started. The known
submodule Git-path setup issue #1067 remains unchanged; diff/status checks use
`--ignore-submodules=all`.

The ConfigPanel state fix, matching UI captures/review, complete library/native
dashboard suites and bounded HTTP 400-plus-followup check remain in step 5.

# Completed catalog states and final validation evidence

Task #1056, step 5, December 12, 2026.

`ConfigPanel::updateCatalog` now renders a reason for a completed HTTP-success
reply that is not an object, omits `runtime_options`, or supplies a non-array
value. These replies keep the catalog unloaded, so the next load retries only
the catalog. A valid empty array (including a list filtered to empty because
its entries have no string name) completes loading and displays
`The server lists no runtime options.` The server-config load guard remains
independent, preserving edits through catalog failures and recovery.

The regression holds replies to check immediate rendering and suppression of
duplicate in-flight requests. It checks exact catalog request counts, a single
server-config request, and preservation of the entire edited config body,
including context, lock and saved runtime settings, through recovery.

## Falsification records

The first two tests were built before changing production code and each ran
individually against `2e01e35`. The containing suite command was also run:

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.*' --shots /mm/task/step5/before
```

It ran 44 tests: 42 passed and exactly the two new completed-state tests
failed. All failures below were normal test assertions.

```text
test: ConfigTest.MalformedCatalogSuccessRendersImmediatelyAndRecoversWithoutLosingEdits
break: none (test first); original updateCatalog silently returns on malformed replies
command: ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.MalformedCatalogSuccessRendersImmediatelyAndRecoversWithoutLosingEdits' --shots /mm/task/step5/before
failed with: expected "The runtime options are unavailable: the reply has no runtime_options list",
             got "Loading the runtime options..."; delayed non-object/non-array replies also retained Loading
also failed: EmptyAndNamelessCatalogsCompleteWithoutRetries
```

```text
test: ConfigTest.EmptyAndNamelessCatalogsCompleteWithoutRetries
break: none (test first); original renderModels treats every empty catalog as pending
command: ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.EmptyAndNamelessCatalogsCompleteWithoutRetries' --shots /mm/task/step5/before
failed with: expected "The server lists no runtime options.",
             got "Loading the runtime options..." for both empty and filtered nameless lists
also failed: MalformedCatalogSuccessRendersImmediatelyAndRecoversWithoutLosingEdits
```

The unfinished-request test covers an existing guard, so it received a narrow
mutation after the corrected 44-test Config suite passed:

```text
test: ConfigTest.OnlyAnUnfinishedCatalogRequestSaysLoading
break: src/dashboard/panels/configPanel.cpp:380,
       if(!m_catalogLoaded && !m_catalogLoading) -> if(!m_catalogLoaded)
command: ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.OnlyAnUnfinishedCatalogRequestSaysLoading' --shots /mm/task/step5/mutation
failed with: expected 1 runtime-options request with the reply held, got 2
also failed: MalformedCatalogSuccessRendersImmediatelyAndRecoversWithoutLosingEdits,
             measured by ConfigTest.* (44 tests: 42 passed, 2 failed)
```

`RuntimeOptionsHttpTest` uses the real registered server routes on a loopback
ephemeral port, with two-second client timeouts and fixture-owned server
shutdown/join. No model is configured: the invalid request must be rejected
before any attempt to load it. The POST sends
`{"runtime_options":{"n_cpu_moe":2147483647}}`, asserts HTTP 400, code
`invalid_runtime_option` and the exact out-of-range message, then checks health
and runtime-catalog requests on the same server. The routes source is linked
into the existing test executable; no server executable is launched.

An initial harness comparison mistakenly compared the complete catalog response
object with the registry array. It was corrected to compare the response's
`runtime_options` array; that harness failure is not falsification evidence.
The corrected test was then observed failing with this narrow mutation:

```text
test: RuntimeOptionsHttpTest.InvalidMoeLoadReturns400AndTheServerStillAnswers
break: src/server/routes.cpp:3541, invalid-runtime-option response status 400 -> 422;
       parsing and the early return remain intact
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsHttpTest.InvalidMoeLoadReturns400AndTheServerStillAnswers'
failed with: expected load->status 400, got 422; the follow-up requests succeeded
also failed: none, measured by --gtest_filter='RuntimeOptionsHttpTest.*:RuntimeOptionsRegistryTest.*'
             (runtimeOptionsTests.cpp: 14 tests, 13 passed, 1 failed)
```

Both deliberate mutations were restored from exact pre-mutation source backups
under `$MM_TASK_DIR/step5`, followed by rebuilding. No mutation remains in the
diff.

## Visual evidence and independent review

Before captures were taken against unchanged `2e01e35` production code with the
new tests. After captures used the same tests, fixture data, fixture clock,
1280x800 headless native canvas and initial scroll position. No production
fixture or rendering setting changed between captures. Both pairs were opened
and inspected:

```text
$MM_TASK_DIR/step5/before/catalog-malformed.png
$MM_TASK_DIR/step5/after/catalog-malformed.png
$MM_TASK_DIR/step5/before/catalog-empty.png
$MM_TASK_DIR/step5/after/catalog-empty.png
```

The malformed pair changes the Loading note to a visible unavailable reason;
the empty pair changes it to the completed empty-state note. Both pairs are
attached to the task, with Before first.

The image-review skill's `mm codex-ask` command could not start: its Git snapshot
hit the already reported #1067 submodule `.git` path pointing outside the
container. This was reported via `mm ask`, as the skill requires. An independent
read-only image-review agent inspected all four files with the image viewer:

> PASS — malformed catalog pair: “Loading the runtime options...” becomes
> “The runtime options are unavailable: the reply has no runtime_options list”.
> The reason is legible and fully visible.
>
> PASS — empty catalog pair: loading becomes
> “The server lists no runtime options.”
>
> Both pairs retain matching layout and surrounding controls without clipping
> or overlap. No actionable visual issues found.

Rendering commands used `mm run --lock gpu`; this host reported that `gpu` is
not managed and continued. The native harness uses surfaceless EGL/llvmpipe.
The project-specific mastermind instructions require no lock for builds or CPU
tests. Raw build, individual-test, suite and mutation logs are under
`$MM_TASK_DIR/step5`.

## Final commands and results

All commands ran inside the project container on the current task branch:

| Command | Result |
| --- | --- |
| `./build.sh` | Passed, including library tests, web dashboard, native dashboard tests, server, CLI, proxy and new mock example targets. |
| `./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step5/library-full.xml` | 836 tests across 115 suites: 700 passed, 136 skipped, zero failures/errors (57.576 seconds). |
| `./build/linux_x64_debug/dashboard/native/dashboard_tests --shots /mm/task/step5/full-shots --gtest_output=xml:/mm/task/step5/dashboard-full.xml` | All 130 tests across nine suites passed, zero skips/failures/errors (57.590 seconds). |
| `./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsHttpTest.*:ModelConfigSchemaTest.ExampleDirectoryLoadsMockModelsAndEcho'` | Both passed; the actual invalid POST returned 400, then health/catalog returned 200; the config-directory mock smoke needed no keys/network. |
| `./build/linux_x64_debug/arbiterAI-mock --offline` | Passed: both mock-model and mock-chat echoed `4`, streamed `one, two, three, four, five`, and exited successfully. |
| `git diff --ignore-submodules=all --check` | Passed. |

The full library skips are existing opt-in tests requiring absent model files,
GPU devices, benchmarks, or explicit network/live-server settings. The new
HTTP regression ran locally and passed; its evidence does not rely on skipped
`ServerConnect` tests. No long-lived server or model download was started.
The build retains the existing upstream assembly executable-stack linker warning.

The full test logs and XML reports are under `$MM_TASK_DIR/step5`. The failed
standard image consultation was also added as new evidence to existing tooling
issue #1067; its Git metadata was left untouched. Independent visual review
passed, and no requested validation remains open.
