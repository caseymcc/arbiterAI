# Catalog compatibility test evidence

Task #1058, step 1, 2026-12-12; starting commit `97ed0be` (declared project version 0.1.17).

## Conditions and commands

Tests use owned local directories from `configTestSupport`, disabled config sync, no keys, network requests, or model inference. Compatibility tests select 0.1.17 explicitly, except tests exercising version selection or the generated production default. Teardown restores the unset test default (`std::nullopt`) and resets the manager.

Builds ran with `mm run --lock build -- ./build.sh`. This host reports `build` is not managed; the project skill specifies no lock for CPU builds/tests. No GPU was used. All successful mutation builds used this same command. The first build hit a stale object from changing the version-control interface while compilation was in progress; the next build succeeded. Build errors and two initially invalid backend fixtures are excluded from falsification evidence. The corrected fixtures use schema-valid `vulkan`.

The tests were first run with the original file loader, comparator, and schema, plus just the new version-selection interface needed to compile the tests. Each test below was run alone and its owning suite was then run in the same pre-fix state. Every failing result recorded here is an assertion failure from a collected/running test. `AcceptedOverridesPreserveCompatibilityMergeSemantics` passed that baseline; it was subsequently falsified by the targeted mutation documented below.

Baseline suite command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.*'`. Actual result: eight failed and one passed. The `also failed` lists below come from that suite output and name the other failures, excluding the selected test. Full logs are under `$MM_TASK_DIR/before-*.log`; the recipes and assertion values are retained here for replay on another host.

## Pre-fix failures

test: `ModelManagerCompatibilityTest.MixedFileSkipsIncompatibleEntriesWithOneWarningEach`

- break: Pre-fix `97ed0be:src/arbiterAI/modelManager.cpp:704`: parsed entries proceed directly to optional-field handling without a compatibility check. Replay on this change by removing the compatibility-check/warn/continue block at `src/arbiterAI/modelManager.cpp:735-740`.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.MixedFileSkipsIncompatibleEntriesWithOneWarningEach'` (exit 1).
- failed with: `getModelInfo("A")` and `getModelInfo("C")`: expected false, actual true; catalog size expected 2, actual 4; warning count expected 2, actual 0.
- also failed (owning suite, exit 1): `InclusiveUnboundedAndNumericRanges`, `HugeNumericComponentsDoNotOverflow`, `DisjointDuplicatesDoNotLeakSkippedFields`, `RejectedLaterDirectoryAndLocalOverridesPreserveModel`, `MalformedBoundsDoNotStopLaterFileEntries`, `SelectedDefaultSurvivesResetAndInstanceOverride`, `ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce`.

test: `ModelManagerCompatibilityTest.InclusiveUnboundedAndNumericRanges`

- break: Same pre-fix file-load gate omission at `97ed0be:src/arbiterAI/modelManager.cpp:704` (replay: remove `src/arbiterAI/modelManager.cpp:735-740`).
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.InclusiveUnboundedAndNumericRanges'` (exit 1).
- failed with: `getModelInfo("too-new")` / `getModelInfo("too-old")`: expected false, actual true; size expected 5, actual 7. Equal-bound and unbounded acceptance assertions also ran.
- also failed (owning suite, exit 1): `MixedFileSkipsIncompatibleEntriesWithOneWarningEach`, `HugeNumericComponentsDoNotOverflow`, `DisjointDuplicatesDoNotLeakSkippedFields`, `RejectedLaterDirectoryAndLocalOverridesPreserveModel`, `MalformedBoundsDoNotStopLaterFileEntries`, `SelectedDefaultSurvivesResetAndInstanceOverride`, `ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce`.

test: `ModelManagerCompatibilityTest.HugeNumericComponentsDoNotOverflow`

- break: Pre-fix `97ed0be:src/arbiterAI/modelManager.cpp:618-619` converts numeric components with `std::stoi`; run used that unchanged comparator. Replay by restoring that pre-fix `compareVersions` implementation in place of the string-component comparator at `src/arbiterAI/modelManager.cpp:619`.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.HugeNumericComponentsDoNotOverflow'` (exit 1).
- failed with: Both `EXPECT_NO_THROW` assertions expected comparison results without an exception, but caught `std::out_of_range` with description `stoi`. The absent file gate also loaded `huge-min` (expected absent).
- also failed (owning suite, exit 1): `MixedFileSkipsIncompatibleEntriesWithOneWarningEach`, `InclusiveUnboundedAndNumericRanges`, `DisjointDuplicatesDoNotLeakSkippedFields`, `RejectedLaterDirectoryAndLocalOverridesPreserveModel`, `MalformedBoundsDoNotStopLaterFileEntries`, `SelectedDefaultSurvivesResetAndInstanceOverride`, `ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce`.

test: `ModelManagerCompatibilityTest.DisjointDuplicatesDoNotLeakSkippedFields`

- break: Pre-fix gate omission at `97ed0be:src/arbiterAI/modelManager.cpp:704` (replay: remove `src/arbiterAI/modelManager.cpp:735-740`).
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.DisjointDuplicatesDoNotLeakSkippedFields'` (exit 1).
- failed with: For client 0.1.17, `info->apiFormat` expected empty, actual `harmony`; for 0.1.16, minimum expected nullopt, actual `0.1.17`, and maximum expected `0.1.16`, actual nullopt.
- also failed (owning suite, exit 1): `MixedFileSkipsIncompatibleEntriesWithOneWarningEach`, `InclusiveUnboundedAndNumericRanges`, `HugeNumericComponentsDoNotOverflow`, `RejectedLaterDirectoryAndLocalOverridesPreserveModel`, `MalformedBoundsDoNotStopLaterFileEntries`, `SelectedDefaultSurvivesResetAndInstanceOverride`, `ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce`.

test: `ModelManagerCompatibilityTest.RejectedLaterDirectoryAndLocalOverridesPreserveModel`

- break: Pre-fix gate omission at `97ed0be:src/arbiterAI/modelManager.cpp:704` (replay: remove `src/arbiterAI/modelManager.cpp:735-740`).
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.RejectedLaterDirectoryAndLocalOverridesPreserveModel'` (exit 1).
- failed with: In both later-directory and local-override cases, serialized config changed: provider mock -> openai, n_batch 128 -> 512, api_format harmony -> absent, and range replaced with minimum 0.1.18. Provider lookup expected mock, actual openai.
- also failed (owning suite, exit 1): `MixedFileSkipsIncompatibleEntriesWithOneWarningEach`, `InclusiveUnboundedAndNumericRanges`, `HugeNumericComponentsDoNotOverflow`, `DisjointDuplicatesDoNotLeakSkippedFields`, `MalformedBoundsDoNotStopLaterFileEntries`, `SelectedDefaultSurvivesResetAndInstanceOverride`, `ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce`.

test: `ModelManagerCompatibilityTest.MalformedBoundsDoNotStopLaterFileEntries`

- break: Pre-fix `schemas/model_config.schema.json:154,158` defines camelCase client bounds, leaving snake_case input unvalidated. Replay by renaming only `min_client_version` / `max_client_version` property definitions back to `minClientVersion` / `maxClientVersion`.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.MalformedBoundsDoNotStopLaterFileEntries'` (exit 1).
- failed with: For `min_client_version="v0.1.17"`, `getModelInfo("bad")` expected false, actual true; per-file warning count expected 1, actual 0. The schema suite below separately exercised every invalid min/max case.
- also failed (owning suite, exit 1): `MixedFileSkipsIncompatibleEntriesWithOneWarningEach`, `InclusiveUnboundedAndNumericRanges`, `HugeNumericComponentsDoNotOverflow`, `DisjointDuplicatesDoNotLeakSkippedFields`, `RejectedLaterDirectoryAndLocalOverridesPreserveModel`, `SelectedDefaultSurvivesResetAndInstanceOverride`, `ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce`.

test: `ModelConfigSchemaTest.SnakeCaseClientBoundsRequireNumericTriples`

- break: Original camelCase property definitions at `schemas/model_config.schema.json:154,158`; replay by renaming the two snake_case client properties back to camelCase. This is a schema metadata test, with no production branch to mutate; it was still observed failing against the old schema.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigSchemaTest.SnakeCaseClientBoundsRequireNumericTriples'` (exit 1).
- failed with: `validateConfig` expected false, actual true for each bound with `v0.1.17`, `0.1`, or numeric 17. Error expected to contain the bound name, actual empty (`find` returned npos). Valid numeric triples, including a 100-digit component, validated.
- also failed: none. `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigSchemaTest.*'` ran the owning suite: this test failed, the other six passed.

## Narrow reversible mutations

After the fixes passed, each mutation below was applied alone to `modelManager.cpp`, built, and run both alone and with `--gtest_filter='ModelManagerCompatibilityTest.*'`. A saved byte-for-byte copy was restored in `finally` after each run, with SHA-256 equality checked. No mutation is retained in the commit. Logs are `$MM_TASK_DIR/mutation-{merge,declared-default,reset-default}-{single,suite}.log`.

test: `ModelManagerCompatibilityTest.AcceptedOverridesPreserveCompatibilityMergeSemantics`

- break: `src/arbiterAI/modelManager.cpp:936`: `if(sourceJson.contains("compatibility"))` -> `if(sourceJson.contains("compatibility")&&source.minClientVersion&&source.maxClientVersion)`. This suppresses replacement by one-sided or empty blocks while leaving other merge fields intact.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.AcceptedOverridesPreserveCompatibilityMergeSemantics'` (exit 1).
- failed with: incoming minimum-only range expected minimum `0.1.17` and maximum nullopt, actual minimum `0.1.10` and maximum `0.1.20`; serialized range retained both previous bounds. Maximum-only and empty-block replacement assertions failed too.
- also failed: none; the owning suite failed only this test, with the other eight passing.

test: `ModelManagerCompatibilityTest.ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce`

- break: `src/arbiterAI/modelManager.cpp:15`: constructor fallback `s_defaultClientVersion.value_or(ARBITERAI_VERSION_STRING)` -> `s_defaultClientVersion.value_or("999.0.0")`.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce'` (exit 1).
- failed with: current-version model expected present, actual absent; next-patch model expected absent, actual present; declared-version log count expected 1, actual 0. Actual startup log was `Config compatibility: client version 999.0.0`.
- also failed: none; the owning suite failed only this test, with the other eight passing.

test: `ModelManagerCompatibilityTest.SelectedDefaultSurvivesResetAndInstanceOverride`

- break: `src/arbiterAI/modelManager.cpp:15`: constructor expression `s_defaultClientVersion.value_or(ARBITERAI_VERSION_STRING)` -> `ARBITERAI_VERSION_STRING`, ignoring the selected test default.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.SelectedDefaultSurvivesResetAndInstanceOverride'` (exit 1).
- failed with: after each reset with selected default 0.1.16, `getModelInfo("X")` expected false, actual true. The instance override assertions also ran.
- also failed: none; the owning suite failed only this test, with the other eight passing.

## Restored-code verification

- `mm run --lock build -- ./build.sh`: passed after restoring all mutations.
- `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManager*:ModelConfig*'`: all 57 tests passed, including all ten new tests. This command was run once before the targeted mutations and again after restoring/rebuilding.
- `git diff --ignore-submodules --check`: passed.

JSON add/update, injected restore, handler contracts, downloader API cleanup, release-mode default verification, and the requested final whole-binary run belong to the next task steps. This report claims only the file-loading boundary and debug default checks completed in step 1.
