# Config runtime properties: implementation evidence

Task #1134 is being implemented one committed step per run. This record starts
with the unchanged editor; subsequent steps must update the evidence as the
controls migrate. The two initial regression tests intentionally fail until the
corresponding production changes land.

## Step 1: unchanged baseline

Production baseline: `a24ffb7` (`mm/1134-replace-config-runtime-option-forms-with`).
No production code or fixture changes were made in this step.

The original fixture directory is copied to `$MM_TASK_DIR/baseline/fixtures`.
Report-only captures are in `$MM_TASK_DIR/shots/before`; they are not committed.
`MM_TASK_DIR` is `/mm/task` on the capture host.

Reproduction command, inside the master-mind container:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter=ConfigTest.RuntimeOptionsShot:DashboardTest.WritesAPngPerTab \
  --shots /mm/task/shots/before
```

Capture conditions:

| Setting | Value |
| --- | --- |
| Renderer | Headless surfaceless EGL, software llvmpipe (`LIBGL_ALWAYS_SOFTWARE=1`) |
| Viewport | 1280 × 800, no resize |
| Clock | `FixtureNow=1795392000`, UTC; stepped at 60 frames/second |
| Fixtures | Original `src/dashboard/tests/fixtures/*`, with no overrides |
| Runtime view | Open `/dashboard/config`, two app frames, two additional frames, scroll to first entry's Flash Attention row parent minus 60 pixels relative to the page scroll origin, then four frames |
| Config overview | Start `/dashboard`, run the original twelve 120-frame statistics polls, select Overview, Storage, then Config with two frames after each tab selection |
| Config overview scroll | Initial page scroll offset 0 |
| Expansion | Original flat forms for both startup entries; LoRA rows expanded; no menus open |
| Outputs | `runtime-options.png`, `config.png`, plus `overview.png` and `storage.png` from the existing per-tab test |

Result: both baseline tests passed (2/2, 4.648 seconds). The two Config PNGs were
inspected locally and with the image-review skill's `mm codex-ask`, which returned
PASS: correct Config views, Connected status, no loading/error/black frames.
The runtime capture shows Flash Attention Enabled and KV Cache (K) q8_0 followed
by the exhaustive Default rows. The page-top capture shows both expanded LoRA
adapters. Both images are attached to the task's step 1 baseline comment.

For the matched after captures, preserve these inputs and the Flash Attention
anchor minus 60 pixels, adapting only the control lookup to the replacement
editor. Keep at least one comparison on the original fixtures, even if other
scenarios use additional overrides.

## Lifecycle findings for the next steps

- `StartupModel::runtimeOptions` already supplies `configBody()` and the load
  request. `saveAndLoad()` copies the entry before asynchronous requests and
  tracks status using its stable ID.
- Catalog, hardware and model-option replies all call `renderModels()`. That
  function schedules old controls for delayed deletion. Runtime editor callbacks
  currently capture the positional index, so migrating callbacks must resolve
  the stable ID when handling an event.
- Successful server configuration requests are not repeated. Failed auxiliary
  requests retry independently; metadata arrival must preserve draft overrides.
- Runtime controls initialize before their callbacks are registered. Preserve
  that protection when composing property editors and cancelling gestures.
- `renderModels()` unconditionally iterates the catalog and creates every row.
  A missing saved value and an explicit empty string/list share an empty display
  string in `optionText()`. `setRuntimeOption()` treats that string as removal.
- The text mutation path creates a nested group before validating the value.
  Typed validation should finish before changing any JSON, including groups.
- Catalog lookup and widget maps use unqualified names today. The replacement
  must use group/key identity without losing nested unsupported properties.
- Section height is explicitly accumulated and passed to the page scroll.
  Structural edits must update it; numeric updates must retain the controls.

## Initial test falsification

These tests are written against unchanged production behavior, so the baseline
itself is the falsification; no deliberate production break is necessary.
The native dashboard target compiled successfully:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native \
  --target dashboard_tests -j 4
```

### ConfigTest.RuntimeRowsContainOnlyExplicitOverrides

- Test: `src/dashboard/tests/configTests.cpp:859`.
- Break: unchanged-code baseline, `configPanel.cpp:1238–1246`, which iterates
  every catalog option and unconditionally calls `addRuntimeRow()`.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter=ConfigTest.RuntimeRowsContainOnlyExplicitOverrides \
    --shots /mm/task/shots/falsification
  ```

- Observed failure: line 876 expected 3 rows, actual 65. Lines 880–882 expected
  no `kv_cache_type_v`, `top_p`, or newly registered unset `future_option` row;
  actual count was 1 for each. Lines 884–885 expected empty widget maps for the
  entry with `{}` overrides; actual empty checks were false.
- The JSON equality and no-write assertions passed.
- Containing-suite command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter='ConfigTest.*' --shots /mm/task/shots/falsification
  ```

- Also failed in that measured suite run:
  `ConfigTest.EmptyStringEditKeepsOtherExplicitValues`, described below.
  All 47 pre-existing tests passed; 49 tests ran in 16.633 seconds.
- Standalone log: `$MM_TASK_DIR/logs/configured-only-baseline.log`.
  Suite log: `$MM_TASK_DIR/logs/config-suite-baseline.log`.

### ConfigTest.EmptyStringEditKeepsOtherExplicitValues

- Test: `src/dashboard/tests/configTests.cpp:892`.
- Break: unchanged-code baseline, `configPanel.cpp:932–937`, which erases the
  property when its text is empty.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter=ConfigTest.EmptyStringEditKeepsOtherExplicitValues \
    --shots /mm/task/shots/falsification
  ```

- Interaction: scroll to and click Chat Template, type `draft`, verify the draft
  contains that value, then send `ctrl+a` and `backspace` through Headless input.
  These are actual mouse/keyboard events, not direct mutation helper calls.
- Observed failure: lines 925–926 expected the following JSON in both the draft
  and `configBody()`; actual JSON was identical except `chat_template` was absent:

  ```json
  {
    "chat_template": "",
    "flash_attn": false,
    "kv_cache_type_k": "f16",
    "n_gpu_layers": 0,
    "reasoning_budget": -1,
    "sampling": {"samplers": [], "temperature": 0.8},
    "tensor_split": []
  }
  ```

- Initialization preserved the full object. Explicit false, zero, -1,
  default-equal values and empty arrays remained intact after the edit. The
  cleared input contained `""`; no-write assertions passed.
- Containing-suite command: the same `ConfigTest.*` command above.
- Also failed in that measured suite run:
  `ConfigTest.RuntimeRowsContainOnlyExplicitOverrides`. No pre-existing test
  failed.
- Standalone log: `$MM_TASK_DIR/logs/empty-string-baseline.log`.

Both standalone test commands and the suite command exited 1 with the expected
assertion/value failures, not build, fixture, collection or input errors.
No intentional production breaks were applied. Before committing, working and
staged diffs were inspected: only these two new tests and this evidence document
are changed; production files and fixtures remain untouched. The expected red
tests are retained for steps 2 and 3. Full native/WASM, repository build/test
checks and matched after captures belong to later steps.

## Step 2: typed draft mutation boundary

This step retains the exhaustive controls until step 3. The replacement editor
will use `setRuntimeValue(index, group, key, json)` and
`removeRuntimeOption(index, group, key)`. Group and key are separate identity
components; labels never identify a property. Validation must finish before
creating a group or changing the draft. Removal needs no catalog entry and
cleans up only an empty enclosing group.

The temporary text adapter keeps the old non-string empty-as-default behavior
for existing controls. An ordinary string's empty text is a concrete empty
string. Old Default combo items explicitly call removal. Typed arrays bypass
the delimiter parsers entirely; lossless list widgets arrive in step 4.

Step 2 has no intended visual change. The original step 1 images and fixtures
remain the comparison baseline; matched after captures belong to step 6.

### ConfigTest.InvalidRuntimeEditsPreserveTheCompleteDraft

- Test: `src/dashboard/tests/configTests.cpp:930`.
- Break: unchanged-production baseline `configPanel.cpp:918–1003` on `a24ffb7`.
  The binary was built with this test before any production edit in step 2.
- Standalone command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter=ConfigTest.InvalidRuntimeEditsPreserveTheCompleteDraft \
    --shots /mm/task/shots/falsification
  ```

- Observed assertion failure at line 936: expected the complete original draft
  with no sampling group; got `"sampling": {}` after invalid `top_p=1.5`.
  At line 945, expected `"temperature": 0.5`; got non-finite numbers (printed
  as `null`) after `nan`, `inf` and `1e999`. At line 946, expected invalid input
  color; actual input color remained normal. Later rejected inputs also found
  the earlier corrupted number instead of the last valid `0.5`.
- Containing-suite command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter='ConfigTest.*' --shots /mm/task/shots/falsification
  ```

- Also failed in that measured run: `RuntimeRowsContainOnlyExplicitOverrides`
  and `EmptyStringEditKeepsOtherExplicitValues`, the two known step 1 tests.
  All 47 pre-existing tests passed; 50 ran in 16.065 seconds.
- Standalone and suite both exited 1 at assertion/value failures. They were run
  together by `/mm/task/run-step2-baseline.sh` under one per-experiment lock.
  Logs: `$MM_TASK_DIR/logs/invalid-runtime-baseline.log` and
  `$MM_TASK_DIR/logs/step2-config-baseline.log`.

### ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys

- Test: `src/dashboard/tests/configTests.cpp:951`.
- Break: `src/dashboard/panels/configPanel.cpp:1008`, in
  `ConfigPanel::setRuntimeValue`, immediately before the
  `if(group.empty())` assignment, insert:

  ```cpp
  if(value.is_string() && value.get_ref<const std::string &>().empty())
  {
      removeRuntimeOption(index, group, key);
      return std::string();
  }
  ```

- Build and standalone commands:

  ```sh
  mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native \
    --target dashboard_tests -j 4
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter=ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys \
    --shots /mm/task/shots/falsification
  ```

- Failed at lines 983–984: expected `"chat_template": ""` alongside the
  unchanged unsupported keys and all other explicit overrides; actual draft
  and `configBody()` JSON omitted `chat_template`.
- The measured containing-suite run used `--gtest_filter='ConfigTest.*'`:
  54 ran in 16.664 seconds, 51 passed. Also failed:
  `EmptyStringEditKeepsOtherExplicitValues` (same behavior), and the known
  step 3 `RuntimeRowsContainOnlyExplicitOverrides` check. No unrelated failure.
- Both test commands exited 1. The experiment ran as
  `mm run --lock gpu -- bash /mm/task/run-step2-break.sh presence
  ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys`.
  It restored the exact pre-break production bytes; `cmp` and
  `git diff --check` passed. Working and staged diff summaries were inspected;
  no staged changes existed.
- Logs: `$MM_TASK_DIR/logs/step2-presence-single.log` and
  `$MM_TASK_DIR/logs/step2-presence-suite.log`.

### ConfigTest.TypedRuntimeValidationRejectsCompleteValuesAtomically

- Test: `src/dashboard/tests/configTests.cpp:991`.
- Break: `src/dashboard/panels/configPanel.cpp:356`,
  `if(!std::isfinite(value.get<double>()))` →
  `if(false && !std::isfinite(value.get<double>()))`.
- Build command: the native `dashboard_tests` target command above.
  Standalone command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter=ConfigTest.TypedRuntimeValidationRejectsCompleteValuesAtomically \
    --shots /mm/task/shots/falsification
  ```

- Failed at lines 1032–1033: expected an error containing `a finite number`
  and unchanged draft JSON; got an empty error for NaN/infinity, and a draft
  containing `sampling.temperature` as a non-finite number (printed `null`).
  Negative infinity returned `at least 0` instead of the finite-number error.
  The NaN array item similarly stored `tensor_split: [0, NaN]` instead of
  retaining the complete original draft. Subsequent full-draft assertions
  detected those earlier invalid writes.
- Measured `--gtest_filter='ConfigTest.*'` run: 54 ran in 20.287 seconds,
  51 passed. Also failed `InvalidRuntimeEditsPreserveTheCompleteDraft`
  (the same missing finite guard) and the known step 3
  `RuntimeRowsContainOnlyExplicitOverrides` check. No unrelated failure.
- Single and suite exited 1 at value assertions. Experiment wrapper:
  `mm run --lock gpu -- bash /mm/task/run-step2-break.sh finite
  ConfigTest.TypedRuntimeValidationRejectsCompleteValuesAtomically`.
  Exact pre-break bytes restored; `cmp`, `git diff --check`, and working/staged
  diff inspection completed. No staged files.
- Logs: `$MM_TASK_DIR/logs/step2-finite-single.log` and
  `$MM_TASK_DIR/logs/step2-finite-suite.log`.

### ConfigTest.RuntimeRemovalUsesQualifiedIdentityWithoutCatalog

- Test: `src/dashboard/tests/configTests.cpp:1044`.
- Break: `src/dashboard/panels/configPanel.cpp:1032`,
  `if(parent->empty())` → `if(false && parent->empty())`.
- Build command: the native `dashboard_tests` target command above.
  Standalone command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter=ConfigTest.RuntimeRemovalUsesQualifiedIdentityWithoutCatalog \
    --shots /mm/task/shots/falsification
  ```

- Failed at line 1060: expected the `speculative` group to be absent after
  deleting its only key; actual JSON retained `"speculative": {}`.
  Lines 1066–1076 likewise found empty `sampling` and `unknown_group`
  objects; final expected `{}`, actual
  `{"sampling":{},"speculative":{},"unknown_group":{}}`.
- Measured `--gtest_filter='ConfigTest.*'` run: 54 ran in 19.500 seconds,
  51 passed. Also failed `SamplingOptionsAreSavedInTheSamplingObject`
  at line 1168 (expected no sampling group, actual present), and the known
  step 3 `RuntimeRowsContainOnlyExplicitOverrides` check. No unrelated failure.
- Both commands exited 1 at value assertions. Experiment wrapper:
  `mm run --lock gpu -- bash /mm/task/run-step2-break.sh cleanup
  ConfigTest.RuntimeRemovalUsesQualifiedIdentityWithoutCatalog`.
  Exact production bytes restored; `cmp`, `git diff --check`, and working/staged
  diff inspection completed. No staged files.
- Logs: `$MM_TASK_DIR/logs/step2-cleanup-single.log` and
  `$MM_TASK_DIR/logs/step2-cleanup-suite.log`.

### ConfigTest.RuntimeCatalogIdentityUsesGroupAndKey

- Test: `src/dashboard/tests/configTests.cpp:1081`.
- Break: `src/dashboard/panels/configPanel.cpp:650`,
  `if(text(option, "group")==group && text(option, "name")==key)` →
  `if(text(option, "name")==key)`.
- Build command: the native `dashboard_tests` target command above.
  Standalone command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter=ConfigTest.RuntimeCatalogIdentityUsesGroupAndKey \
    --shots /mm/task/shots/falsification
  ```

- Failed at line 1094: expected successful empty error when setting
  `sampling.shared_key` to `"sampler"`; actual error was
  `one of ["root"]`, from the wrong group's catalog specification.
  This was an assertion failure, not an exception or fixture error.
- Measured `--gtest_filter='ConfigTest.*'` run: 54 ran in 19.609 seconds,
  52 passed. Also failed only the known step 3
  `RuntimeRowsContainOnlyExplicitOverrides` check.
- Both commands exited 1. Experiment wrapper:
  `mm run --lock gpu -- bash /mm/task/run-step2-break.sh identity
  ConfigTest.RuntimeCatalogIdentityUsesGroupAndKey`.
  Exact production bytes restored; `cmp`, `git diff --check`, and working/staged
  diff inspection completed. No staged files.
- Logs: `$MM_TASK_DIR/logs/step2-identity-single.log` and
  `$MM_TASK_DIR/logs/step2-identity-suite.log`.

### Step 2 restored verification and handoff

Native C++17 and WASM builds passed:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native \
  --target dashboard_tests -j 4
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/wasm \
  --target dashboard_web -j 4
```

After the final deliberate break, all four saved pre-break production files
were compared byte-for-byte with `configPanel.cpp`; every comparison matched.
Its SHA256 is
`0c095636df3d3c21e82661c44bee28461cd7d23365c1cb1b92c5ca52499c8072`.
Working and staged diffs were inspected, with no deliberate breaks retained.
The native target was rebuilt once more from the restored source, then:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='ConfigTest.*:ConfigInitializationTest.*:EachAuxiliary/*:DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig:DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits' \
  --shots /mm/task/shots/step2
```

Actual build/test wrapper: `mm run --lock gpu -- bash
/mm/task/run-step2-final.sh`. Result: 63 tests ran in 21.951 seconds; 62 passed.
The only failure was the intentionally retained step 3
`ConfigTest.RuntimeRowsContainOnlyExplicitOverrides` assertion (65 rows instead
of 3). All five step 2 tests, the step 1 empty-string mouse/keyboard regression,
the existing Save & Load tests, all initialization/auxiliary retry tests and
both related app refresh tests passed. Test process exit was 1 for the single
known pending row-filtering behavior; the wrapper verified that expected exit.
Log: `$MM_TASK_DIR/logs/step2-restored-affected.log`.

All five added tests have assertion-level falsification records above. No
test in this step needed an exemption. Original fixtures remain unchanged.
The new mutation API stores complete typed values without rebuilding controls
or issuing requests, preserves unsupported JSON, and removes exact keys with
empty-parent cleanup. Runtime callbacks now resolve the stable entry ID.

Step 3 still replaces the exhaustive form and migrates widget maps/lookups to
qualified property identity. Its composer and editors should call the typed
API; the text adapter remains temporary. Step 4 supplies lossless list and
multiline widgets; step 5 covers their lifecycle/save/reopen integration and
documentation. Full dashboard/repository checks and matched reviewed after
captures remain in step 6. No completed UI replacement is claimed by step 2.
