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

## Step 2: JSON injection, restore and handler contracts

Starting commit `1920059`, 2026-12-12. New fixtures use owned `configTestSupport` directories with config sync disabled, no API keys and no inference. Every compatibility case explicitly selects `0.1.17`; downgrade/upgrade selects `0.1.16`/`0.1.17`. Default changes are restored in teardown. The existing `DefaultContextIsReadWrittenAndMerged` test now selects its instance version explicitly; its assertions are unchanged, and it is also falsified below. Handler tests invoke the real exported handlers directly without starting an HTTP server. `routes.cpp` was already in the test target; CMake only adds the new test source.

All builds used `mm run --lock build -- ./build.sh`; `build` is unmanaged on this host, and the project skill explicitly requires no lock for CPU builds/tests. No GPU was used. Baseline logs are `$MM_TASK_DIR/step2-before-<test>.log`, `step2-before-manager-suite.log` and `step2-before-handler-suite.log`. Each listed single-test command returned 1, and its suite command also returned 1 with assertion failures. The corrected baseline tests ran to completion; an earlier draft's secondary JSON exception is excluded from the evidence.

Before implementing the JSON gates, all five new rejection/restore tests failed against the unchanged production behavior. The baseline manager suite (`./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.*'`) ran 12 tests: 9 passed and the three new tests failed. The baseline handler suite (`./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigHandlerTest.*'`) ran 3 tests: the two rejection/rollback tests failed, and range round-trip passed.

### Pre-fix assertion failures

test: `ModelManagerCompatibilityTest.JsonAddRejectsBeforeRegistrationOrPersistence`

- break: `1920059:src/arbiterAI/modelManager.cpp:954`: after parsing, add proceeds without a compatibility check. Replay by removing the new `checkCompatibility(info, error)` guard at `src/arbiterAI/modelManager.cpp:955-956`. The baseline also lacks the corresponding update guard at final lines 1009-1010.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.JsonAddRejectsBeforeRegistrationOrPersistence'`.
- failed with: `addModelFromJson` expected false, actual true for each out-of-range side; provider/model presence expected false, actual true; empty persistence directory expected true, actual false; range/client error substrings absent.
- also failed (baseline manager suite): `JsonUpdateRejectsBeforeMergeRegistrationOrPersistence`, `InjectedRestoreSurvivesDowngradeAndUpgrade`.

test: `ModelManagerCompatibilityTest.JsonUpdateRejectsBeforeMergeRegistrationOrPersistence`

- break: `1920059:src/arbiterAI/modelManager.cpp:1005`: update proceeds from parsing to merging/insertion without checking compatibility. Replay by removing the new update guard at `src/arbiterAI/modelManager.cpp:1009-1010` (baseline also lacks the add guard).
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.JsonUpdateRejectsBeforeMergeRegistrationOrPersistence'`.
- failed with: `updateModelFromJson` expected false, actual true; serialized provider expected `mock`, actual `openai`; `api_format: harmony` disappeared, runtime `n_batch` expected 128, actual 512, range changed, and persisted bytes differed. An absent target also appeared in model/provider lookup and on disk.
- also failed (baseline manager suite): `JsonAddRejectsBeforeRegistrationOrPersistence`, `InjectedRestoreSurvivesDowngradeAndUpgrade`.

test: `ModelManagerCompatibilityTest.InjectedRestoreSurvivesDowngradeAndUpgrade`

- break: same absent add guard at `1920059:src/arbiterAI/modelManager.cpp:954` (replay: remove final lines 955-956); restore delegates to add. Baseline also lacks the update guard.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.InjectedRestoreSurvivesDowngradeAndUpgrade'`.
- failed with: downgrade restore count expected 0, actual 1; model/provider lookup expected absent, actual present; matching `Failed to restore injected config` warning count expected 1, actual 0. File-byte and later compatible-upgrade assertions also ran.
- also failed (baseline manager suite): `JsonAddRejectsBeforeRegistrationOrPersistence`, `JsonUpdateRejectsBeforeMergeRegistrationOrPersistence`.

test: `ModelConfigHandlerTest.SinglePostAndPutRefuseInvalidRanges`

- break: absent add/update guards at `1920059:src/arbiterAI/modelManager.cpp:954/1005` (replay: remove final lines 955-956 and 1009-1010). Schema validation is left enabled.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigHandlerTest.SinglePostAndPutRefuseInvalidRanges'`.
- failed with: POST status expected 400, actual 201; PUT status expected 400, actual 200; model/range/client error substrings absent; model registered and persistence directory nonempty. Both min/max and a schema-accepted 100-digit numeric min were exercised. Malformed min/max HTTP 400 assertions ran in the same test.
- also failed (baseline handler suite): `PostRollsBackEarlierAdditionsWhilePutKeepsEarlierUpdates`.

test: `ModelConfigHandlerTest.PostRollsBackEarlierAdditionsWhilePutKeepsEarlierUpdates`

- break: same absent JSON gates at `1920059:src/arbiterAI/modelManager.cpp:954/1005` (replay: remove final guard lines 955-956 and 1009-1010).
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigHandlerTest.PostRollsBackEarlierAdditionsWhilePutKeepsEarlierUpdates'`.
- failed with: POST expected 400, actual 201; first and later models unexpectedly present, persistence directory nonempty. PUT expected 400, actual 200; later model/file unexpectedly present. The earlier PUT update remained applied as intended.
- also failed (baseline handler suite): `SinglePostAndPutRefuseInvalidRanges`.

### Narrow mutations of preserved existing behavior

Each mutation starts from the fixed source. The source is copied before mutation, restored from that exact copy afterward and checked with `cmp`. These mutations are never committed.

test: `ModelConfigHandlerTest.GetAndPersistenceRoundTripMergedRanges`

- break: `src/arbiterAI/modelManager.cpp:938`: omit only `existing.minClientVersion=source.minClientVersion;` inside `mergeModelInfo`'s compatibility block; keep all other merging and validation intact.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigHandlerTest.GetAndPersistenceRoundTripMergedRanges'`.
- failed with: GET compatibility expected `{"min_client_version":"0.1.17"}`, actual `{"min_client_version":"0.1.10"}`; max-only replacement retained the old minimum; empty block expected no compatibility, actual compatibility present.
- also failed: none, measured by `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigHandlerTest.*'` (1 failed, 2 passed).

test: `ModelManagerConfigInjectionTest.DefaultContextIsReadWrittenAndMerged` (existing test changed only to select compatibility client version explicitly)

- break: same one-line omission at `src/arbiterAI/modelManager.cpp:938`.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerConfigInjectionTest.DefaultContextIsReadWrittenAndMerged'`.
- failed with: `updated->minClientVersion` expected `"0.1.0"`, actual `nullopt`.
- also failed: none, measured by `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerConfigInjectionTest.*'` (1 failed, 19 passed).

The two removed downloader tests, `ModelDownloaderTest.DownloadModelFailsWithTooLowClientVersion` and `DownloadModelFailsWithTooHighClientVersion`, are retired rather than retained/changed tests. Their ignored parameters never enforced compatibility; hash failure could produce their false results. The manager tests above now cover the actual policy boundary.

test: `ModelConfigHandlerTest.PostRollsBackEarlierAdditionsWhilePutKeepsEarlierUpdates` (additional rollback-specific falsification)

- break: `src/server/routes.cpp:4040`: omit only `mm.removeModel(name);` from the failed POST's loop over prior additions. Leave both compatibility gates and all PUT behavior intact.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigHandlerTest.PostRollsBackEarlierAdditionsWhilePutKeepsEarlierUpdates'`.
- failed with: first model/provider expected absent, actual present; empty injected directory expected true, actual false. The status remained 400 and later entry stayed excluded, isolating rollback.
- also failed: none, measured by `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigHandlerTest.*'` (1 failed, 2 passed).

### Restored verification

- `mm run --lock build -- ./build.sh`: passed before mutations and again after restoring both source files. Only existing executable-stack linker warnings were emitted. Both `cmp` checks confirmed byte-for-byte source restoration.
- `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManager*:ModelConfig*:ModelDownloaderTest.*:ModelConfigHandlerTest.*'`: 67 tests from 8 suites passed (0 failed) after restoration. A previous fixed-source focused run also passed all 67.
- `git diff --check --ignore-submodules`: passed. `routes.cpp` has no final diff; existing handler status, POST rollback and PUT partial-batch behavior remain unchanged.
- Full test binary and debug/release default checks remain scheduled for step 3, along with shipping/development policy documentation. No public catalog submodule or product-version changes were made.


## Step 3: shipping policy and final validation

2026-12-12, starting commit `72dbaf1`. Both this checkout and `origin/main:CMakeLists.txt:33` still
declare `project(arbiterAI VERSION 0.1.17 ...)`; the upcoming enforcement release is documented as
0.1.18. No product version, build identity or catalog submodule was changed. The docs explicitly warn
that released servers through 0.1.17 ignore the bounds, and development builds compare the declared
project version without assuming next-patch capabilities.

No tests were added or changed in step 3. All 17 retained tests added/changed in steps 1 and 2 have
individual assertion-failure and owning-suite evidence above, including the schema metadata test's
old-schema failure. The default-version test below is the same already-falsified test.

- `mm run --lock build -- ./build.sh`: passed (incremental Debug build).
- `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManager*:ModelConfig*:ModelDownloaderTest.*:ModelConfigHandlerTest.*'`:
  all 67 tests from 8 suites passed; log `$MM_TASK_DIR/step3-focused.log`.
- `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManagerCompatibilityTest.ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce'`:
  passed alone in Debug; log `$MM_TASK_DIR/step3-default-debug.log`.
- `mm run --lock build -- python3 "$MM_TASK_DIR/check-release-compatibility.py"`: passed. This focused
  Release check recompiles the actual `modelManager.cpp`, its existing `modelManagerTests.cpp` fixture,
  `configTestSupport.cpp` and `main.cpp` with CMake's Release flags `-O3 -DNDEBUG`. It reuses the configured
  generated version header and unrelated Debug objects/dependencies, explicitly linking the Release
  ModelManager object before the archive so the Debug policy implementation is not extracted. This is
  a Release-compiled policy check, not a full Release product build; it avoids rebuilding unrelated
  engines/dashboard. Only the existing executable-stack linker warning was emitted.
- `"$MM_TASK_DIR/release-compatibility/arbiterai_tests" --gtest_filter='ModelManagerCompatibilityTest.ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce'`:
  passed; log `$MM_TASK_DIR/step3-default-release.log`. Both modes log `Config compatibility: client version
  0.1.17` once before catalog loading, accept the exact 0.1.17 range and exclude a 0.1.18 minimum.

CPU builds/tests require no managed lock under the active project skill; `mm run --lock build` reports
that `build` is unmanaged on this host. No GPU/inference was used. The full-suite outcome is recorded
below. There is no UI/rendered product change requiring before/after pictures.

### Replay the focused Release compilation

After `./build.sh`, save this as `$MM_TASK_DIR/check-release-compatibility.py` and run the command above:

```python
import json
import os
from pathlib import Path
import shlex
import subprocess

root = Path('/app')
build = root / 'build/linux_x64_debug'
out = Path(os.environ['MM_TASK_DIR']) / 'release-compatibility'
out.mkdir(exist_ok=True)
entries = json.loads((build / 'compile_commands.json').read_text())
objects = {}
# Recompile the policy and its real test fixture with CMake's Release flags.
for suffix in ('/modelManager.cpp', '/modelManagerTests.cpp', '/configTestSupport.cpp', '/main.cpp'):
    entry = next(e for e in entries if e['file'].endswith(suffix))
    args = shlex.split(entry['command'])
    args.remove('-g')
    args[1:1] = ['-O3', '-DNDEBUG']
    output = out / (Path(entry['file']).stem + '.o')
    args[args.index('-o') + 1] = str(output)
    subprocess.run(args, cwd=build, check=True)
    objects[entry['output']] = str(output)
# Reuse unrelated objects and dependencies; do not build engines/dashboard twice.
command = subprocess.check_output(
    ['ninja', '-C', str(build), '-t', 'commands', 'arbiterai_tests'], text=True).splitlines()[-1]
args = shlex.split(command)
assert args[:2] == [':', '&&'] and args[-2:] == ['&&', ':']
args = args[2:-2]
args.remove('-g')
args[1:1] = ['-O3', '-DNDEBUG']
args = [objects.get(arg, arg) for arg in args]
# An explicit policy object before libarbiterai.a prevents extracting its Debug copy.
args.insert(args.index('libarbiterai.a'), objects['CMakeFiles/arbiterai.dir/src/arbiterAI/modelManager.cpp.o'])
executable = out / 'arbiterai_tests'
args[args.index('-o') + 1] = str(executable)
subprocess.run(args, cwd=build, check=True)
subprocess.run([str(executable), '--gtest_filter=ModelManagerCompatibilityTest.ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce'], cwd=root, check=True)
```

### Final whole-binary outcome

- `./build/linux_x64_debug/arbiterai_tests`: exit 0; 872 tests from 120 suites ran in 71.917 seconds,
  736 passed, 136 skipped, zero failures. Skips include unavailable GPU/model fixtures and remote-server
  integration tests. Log: `$MM_TASK_DIR/step3-full.log`. No external server or model inference was launched.
- `git diff --check --ignore-submodules`: passed before committing the documentation and this evidence.
  No new or changed tests require additional falsification in this documentation-only step.

### Review correction: POST error classification

The sole required review change fixes an incompatible model whose name contains `already exists`
being misclassified as HTTP 409. POST now matches the manager's genuine `Model already exists: `
error prefix. The new regression also checks that a compatible addition succeeds, a genuine duplicate
still returns 409, and rejection/duplication preserve registration and persisted state as appropriate.

- test: `ModelConfigHandlerTest.PostDistinguishesCompatibilityErrorsFromDuplicates`
- break: `src/server/routes.cpp:4044`, unchanged pre-fix behavior
  `error.find("already exists")!=std::string::npos` instead of
  `error.rfind("Model already exists: ", 0)==0`. The test was written and run before the fix.
- command: `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigHandlerTest.PostDistinguishesCompatibilityErrorsFromDuplicates'`
- failed with: `tests/modelConfigHandlerTests.cpp:98`, expected `rejected.status == 400`, actual `409`;
  exit 1, with no other assertion/exception failures.
- also failed: none, measured with
  `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelConfigHandlerTest.*'`;
  exit 1, this regression failed and the other three tests passed.
- Baseline build: `mm run --lock build -- ./build.sh`, exit 0. Logs:
  `$MM_TASK_DIR/review-fix-baseline-{build,single,suite}.log`. An earlier draft read the unsanitized
  persistence filename and threw after the status assertion; it was corrected to `already_exists.json`
  and both baseline commands were rerun. Only the corrected runs above count as evidence.
- Fixed verification: `mm run --lock build -- ./build.sh` passed (the build lock is unmanaged on this
  host; CPU builds/tests need no managed lock under the active project skill). The regression alone
  passed, then `./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelManager*:ModelConfig*:ModelDownloaderTest.*:ModelConfigHandlerTest.*'`
  passed all 68 tests. `./build/linux_x64_debug/arbiterai_tests` exited 0: 737 passed, 136 skipped,
  zero failures. Logs: `$MM_TASK_DIR/review-fix-{build,single,focused,full}.log`.
  The earlier Debug/Release declared-version evidence remains applicable: this correction changes
  only POST error classification, not version policy or generated defaults.
