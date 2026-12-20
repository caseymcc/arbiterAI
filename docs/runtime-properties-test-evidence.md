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

## Step 3: explicit properties, composer and typed scalar controls

The Config form now enumerates the entry's draft JSON. Registered explicit
properties receive typed editors; unsupported saved properties (including
nested objects/arrays and values incompatible with current metadata) keep
readable JSON and a Remove override action. Metadata/defaults/model options
never supply rows. Nonempty nested objects supply headings only while they
contain properties; empty saved objects remain removable unsupported values.

The Add property picker precedes the properties. It searches labels and
qualified keys and excludes already-set options. Selection creates a separate
candidate, with a non-null valid catalog default as an optional suggestion.
Neither selection nor editing a candidate changes the startup draft. Explicit
confirmation validates/stores the complete JSON value; Cancel discards it. A
null default keeps confirmation disabled until an actual value is entered.
A saved scalar occupying a group is preserved, with an inline confirmation
error until the operator removes that unsupported value.

Booleans use checkboxes, enumerated strings use searchable combos and numeric
properties use DragNumber with integer mode/bounds as appropriate. Exact
keyboard entry validates before accepting, keeps invalid input/error visible,
and retains integer JSON (including exact digits beyond double precision for
a future unbounded integer fixture). Drag changes do not reconstruct the
form; Escape restores the complete pre-gesture JSON. Ordinary strings update
through the typed API. Runtime callbacks carry entry IDs and a form generation
so delayed controls cannot edit newly rebuilt or moved entries.

List controls in this commit remain transitional text editors and the
chat-template field remains single-line. Step 4 replaces those with lossless
ordered item/multiline controls. Persistence, unrelated Config controls and
the server schema are unchanged. The existing Save & Load parity test still
edits every catalog type; its setup now explicitly seeds registered properties
before exercising their controls. Preset-budget tests now assert exact integer
editing and explicit removal.

Migration compilation exposed the remaining old ComboBox callers and a test
using `width()/height()` instead of Gweni's `getWidth()/getHeight()`; those
callers were corrected. The first executable Config run was 56/57 passing:
`EveryCatalogOptionEditReachesBothSavePaths` seeded an empty string for null-
default enums, so validation rejected its setup and its later row lookup
threw. The helper now seeds an allowed enum value. That setup failure is
recorded in `$MM_TASK_DIR/logs/step3-initial.log` and is **not** counted as a
falsification. The following restored run was green.

Initial restored native Config run: 57/57 passed in 14.637 seconds, including
the formerly red configured-only assertion. The command was:

```sh
mm run --lock gpu -- bash -c \
  'cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4 && ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --shots /mm/task/shots/step3'
```

Log: `$MM_TASK_DIR/logs/step3-green.log`. A subsequently added same-label/key
picker test raises the final Config count to 58. First screenshot inspection
caught the checkbox filling its value column; its width is now fixed to one
row height. This is a composition correction using the pinned toolkit.

### Step 3 falsification method

Each experiment takes a byte-for-byte copy of the current production file,
applies the exact narrow mutation below, builds the native target, runs every
listed selector **separately**, then runs `ConfigTest.*` with the same break.
The wrapper requires exit 1 from every selected test and its suite, restores
the snapshot even on exit, compares the source byte-for-byte, and runs
`git diff --check`, `git diff --stat` and `git diff --cached --stat`.
All screenshots/logs/JSON results/snapshots are under `$MM_TASK_DIR`, outside
Git. The per-test entries below quote assertion/value failures from the actual
single-test reports, and enumerate other failing selectors from the actual
containing-suite reports.


### Step 3 checkpoint: waiting for the shared GPU lock

This is an **incomplete implementation checkpoint**, not a completed step or a
ready-for-review result. The next falsification job (`remove_action`) waited
from 19:43:13 UTC until cancellation at about 19:54 UTC on 2026-12-20. The GPU
was held by task 1106, lease `0a1e36795815`, for its model inference tests. The
lock status reply reported an empty `worker` object, so no worker version or
release was available. In accordance with the mastermind bounded-wait rule,
only this run's queued request was cancelled; the shared holder was untouched.
The verification pipeline exited 143 while waiting, before applying a break.

Four experiments completed: `explicit_rows`, `numeric_init`, `numeric_updates`
and `boolean_update`. Their nine selected tests have individual assertion
failures and containing-suite records below. `configPanel.cpp` matches the
restored snapshot for the last three modes byte-for-byte, SHA256
`0123f747f86755eb2dff10c6babe25bea1f7458de85029467c9f4e49a4ce1517`.
The earlier explicit-row snapshot predates legitimate confirmation-error
feedback/tooltip changes. No deliberate break remains. Working and staged
diffs were inspected before the checkpoint commit.

The following tests remain **pending falsification**, rather than exempt or
claimed complete. Their planned exact mutations are in
`$MM_TASK_DIR/falsify-step3.py` and their standalone/suite commands in
`$MM_TASK_DIR/resume-step3-falsifications.sh`. The GPU lock prevented running
those commands in this session:

- `ConfigTest.RemoveReasoningBudgetDeletesTheKey` (`remove_action`).
- `ConfigTest.UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey` (`remove_action`).
- `ConfigTest.EmptyStringEditKeepsOtherExplicitValues` (`empty_string`; its prior step 1/2 proof is also retained above).
- `ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys` (`empty_string`; prior step 2 proof retained above).
- `ConfigTest.InvalidRuntimeEditsPreserveTheCompleteDraft` (`numeric_error`; prior step 2 proof retained above).
- `ConfigTest.AnInvalidNumberIsNotSavedAndShowsWhy` (`numeric_error`).
- `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject` (`nested_editor`).
- `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers` (`list_invalid`).
- `ConfigTest.EmptyAndNamelessCatalogsCompleteWithoutRetries` (`empty_metadata`).
- `ConfigTest.AddPropertyFiltersExplicitKeysAndCancelsWithoutChangingTheDraft` (`picker_filter`).
- `ConfigTest.PropertyPickerUsesGroupAndKeyWhenLabelsAndNamesAreShared` (`picker_identity`).

Two changed tests only produce PNG artifacts: `ConfigTest.RuntimeOptionsShot`
and `ConfigTest.RuntimeOptionsAfterSamplingShot`. They have no behavioral
assertions to falsify: a narrow production mutation changes their pixels while
the runner still passes. Their verification is capture inspection and the
required image-review workflow; no assertion-level failure is claimed.

Still required within step 3: cover full-precision floating-number reopening
through actual keyboard events (DragNumber's ordinary `%g` entry starts with
six digits; `exactInput` currently handles integers only), finish the eleven
pending test falsifications, run a restored 58-test Config/67-test affected
suite, compile the current WASM target, capture and review corrected matched
before/after plus empty/picker/narrow views, then tick step 3. The final-check
commands are prepared in `$MM_TASK_DIR/run-step3-final.sh`. Full dashboard and
repository checks and `docs/server.md` remain assigned to steps 5/6.

Original before evidence and fixtures are preserved. Early step 3 PNGs are not
final evidence: the first runtime screenshot exposed the checkbox width issue
that was subsequently fixed. No after image is claimed reviewed, and no
report-only PNG is committed.

<!-- STEP3_GENERATED_FALSIFICATION_RECORD -->

#### Mutation `explicit_rows`
Location: `src/dashboard/panels/configPanel.cpp:1842` at experiment time. Exact change:
```cpp
// Before
    if(overrides.empty())
// Deliberate break
    for(const nlohmann::json &extra:m_catalog)
    {
        if(!optionGroup(overrides, extra).contains(text(extra, "name")))
            height+=addRuntimeRow(view, index, text(extra, "group"), text(extra, "name"), extra.value("default", nlohmann::json()), &extra);
    }
    if(overrides.empty())
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh explicit_rows ConfigTest.RuntimeOptionRowsComeFromTheCatalog ConfigTest.RuntimeRowsContainOnlyExplicitOverrides ConfigTest.ShowsTheSavedStartupModels
```
Containing suite: `58` ran, `53` passed, `5` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-explicit_rows-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.RuntimeOptionRowsComeFromTheCatalog` — `src/dashboard/tests/configTests.cpp:900` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1842`, mutation `explicit_rows` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RuntimeOptionRowsComeFromTheCatalog --gtest_output=json:/mm/task/logs/step3-explicit_rows-ConfigTest.RuntimeOptionRowsComeFromTheCatalog.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:908
Expected equality of these values:
  config().entries()[0].runtimeRows.size()
    Which is: 65
  2u
    Which is: 2
```

**also failed:** `ConfigTest.ShowsTheSavedStartupModels`, `ConfigTest.ReasoningBudgetShowsTheSavedInteger`, `ConfigTest.UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey`, `ConfigTest.RuntimeRowsContainOnlyExplicitOverrides`. These names come from the containing-suite run.

**test:** `ConfigTest.RuntimeRowsContainOnlyExplicitOverrides` — `src/dashboard/tests/configTests.cpp:1095` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1842`, mutation `explicit_rows` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RuntimeRowsContainOnlyExplicitOverrides --gtest_output=json:/mm/task/logs/step3-explicit_rows-ConfigTest.RuntimeRowsContainOnlyExplicitOverrides.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1112
Expected equality of these values:
  populated.runtimeRows.size()
    Which is: 65
  3u
    Which is: 3
```

**also failed:** `ConfigTest.ShowsTheSavedStartupModels`, `ConfigTest.ReasoningBudgetShowsTheSavedInteger`, `ConfigTest.RuntimeOptionRowsComeFromTheCatalog`, `ConfigTest.UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey`. These names come from the containing-suite run.

**test:** `ConfigTest.ShowsTheSavedStartupModels` — `src/dashboard/tests/configTests.cpp:343` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1842`, mutation `explicit_rows` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ShowsTheSavedStartupModels --gtest_output=json:/mm/task/logs/step3-explicit_rows-ConfigTest.ShowsTheSavedStartupModels.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:360
Expected equality of these values:
  first.runtimeRows.count("kv_cache_type_v")
    Which is: 1
  0u
    Which is: 0
```

**also failed:** `ConfigTest.ReasoningBudgetShowsTheSavedInteger`, `ConfigTest.RuntimeOptionRowsComeFromTheCatalog`, `ConfigTest.UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey`, `ConfigTest.RuntimeRowsContainOnlyExplicitOverrides`. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-explicit_rows.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-explicit_rows-*`.

#### Mutation `numeric_init`
Location: `src/dashboard/panels/configPanel.cpp:1583` at experiment time. Exact change:
```cpp
// Before
number->setNumber(value.is_number()?value.get<double>():std::clamp(0.0, minimum, maximum), false);
// Deliberate break
number->setNumber(value.is_number()?value.get<double>()+1:std::clamp(0.0, minimum, maximum), false);
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh numeric_init ConfigTest.AnArbitraryReasoningBudgetShowsAsItselfAndIsKept ConfigTest.ReasoningBudgetShowsTheSavedInteger
```
Containing suite: `58` ran, `53` passed, `5` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-numeric_init-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.AnArbitraryReasoningBudgetShowsAsItselfAndIsKept` — `src/dashboard/tests/configTests.cpp:1662` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1583`, mutation `numeric_init` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.AnArbitraryReasoningBudgetShowsAsItselfAndIsKept --gtest_output=json:/mm/task/logs/step3-numeric_init-ConfigTest.AnArbitraryReasoningBudgetShowsAsItselfAndIsKept.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1670
Expected equality of these values:
  budget->getNumber()
    Which is: 2001
  2000
```

**also failed:** `ConfigTest.ReasoningBudgetShowsTheSavedInteger`, `ConfigTest.RuntimeOptionRowsComeFromTheCatalog`, `ConfigTest.EmptyStringEditKeepsOtherExplicitValues`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`. These names come from the containing-suite run.

**test:** `ConfigTest.ReasoningBudgetShowsTheSavedInteger` — `src/dashboard/tests/configTests.cpp:770` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1583`, mutation `numeric_init` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ReasoningBudgetShowsTheSavedInteger --gtest_output=json:/mm/task/logs/step3-numeric_init-ConfigTest.ReasoningBudgetShowsTheSavedInteger.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:774
Expected equality of these values:
  config().entries()[1].runtimeRows.at("reasoning_budget").number->getNumber()
    Which is: 4097
  4096
```

**also failed:** `ConfigTest.RuntimeOptionRowsComeFromTheCatalog`, `ConfigTest.EmptyStringEditKeepsOtherExplicitValues`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.AnArbitraryReasoningBudgetShowsAsItselfAndIsKept`. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-numeric_init.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-numeric_init-*`.

#### Mutation `numeric_updates`
Location: `src/dashboard/panels/configPanel.cpp:1083` at experiment time. Exact change:
```cpp
// Before
    if(group.empty())
        options[key]=value;
// Deliberate break
    if(key=="reasoning_budget" && group.empty() && options.contains(key))
        return std::string();
    if(group.empty())
        options[key]=value;
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh numeric_updates ConfigTest.EveryCatalogOptionEditReachesBothSavePaths ConfigTest.ReasoningBudgetIsSavedAndLoadedAsAnInteger ConfigTest.ScalarWidgetEventsKeepExactNumbersAndRestoreCancelledDrags
```
Containing suite: `58` ran, `54` passed, `4` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-numeric_updates-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths` — `src/dashboard/tests/configTests.cpp:1399` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1083`, mutation `numeric_updates` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.EveryCatalogOptionEditReachesBothSavePaths --gtest_output=json:/mm/task/logs/step3-numeric_updates-ConfigTest.EveryCatalogOptionEditReachesBothSavePaths.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
PUT and POST runtime_options comparisons failed: expected reasoning_budget:7, actual reasoning_budget:-1. Both failures are full explicit-JSON equality assertions; the other fields matched.
```

**also failed:** `ConfigTest.ReasoningBudgetIsSavedAndLoadedAsAnInteger`, `ConfigTest.ScalarWidgetEventsKeepExactNumbersAndRestoreCancelledDrags`, `ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys`. These names come from the containing-suite run.

**test:** `ConfigTest.ReasoningBudgetIsSavedAndLoadedAsAnInteger` — `src/dashboard/tests/configTests.cpp:778` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1083`, mutation `numeric_updates` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ReasoningBudgetIsSavedAndLoadedAsAnInteger --gtest_output=json:/mm/task/logs/step3-numeric_updates-ConfigTest.ReasoningBudgetIsSavedAndLoadedAsAnInteger.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:805
Expected equality of these values:
  config().configBody()["startup_models"][0]["runtime_options"]["reasoning_budget"]
    Which is: 0
  16385
```

**also failed:** `ConfigTest.ScalarWidgetEventsKeepExactNumbersAndRestoreCancelledDrags`, `ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys`, `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`. These names come from the containing-suite run.

**test:** `ConfigTest.ScalarWidgetEventsKeepExactNumbersAndRestoreCancelledDrags` — `src/dashboard/tests/configTests.cpp:997` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1083`, mutation `numeric_updates` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ScalarWidgetEventsKeepExactNumbersAndRestoreCancelledDrags --gtest_output=json:/mm/task/logs/step3-numeric_updates-ConfigTest.ScalarWidgetEventsKeepExactNumbersAndRestoreCancelledDrags.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1015
Expected equality of these values:
  config().models()[0].runtimeOptions["reasoning_budget"]
    Which is: 12345
  12347
```

**also failed:** `ConfigTest.ReasoningBudgetIsSavedAndLoadedAsAnInteger`, `ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys`, `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-numeric_updates.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-numeric_updates-*`.

#### Mutation `boolean_update`
Location: `src/dashboard/panels/configPanel.cpp:1548` at experiment time. Exact change:
```cpp
// Before
            update(check->isChecked());
// Deliberate break
            update(false);
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh boolean_update ConfigTest.EditsInTheControlsReachTheSavedBody
```
Containing suite: `58` ran, `56` passed, `2` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-boolean_update-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.EditsInTheControlsReachTheSavedBody` — `src/dashboard/tests/configTests.cpp:528` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1548`, mutation `boolean_update` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.EditsInTheControlsReachTheSavedBody --gtest_output=json:/mm/task/logs/step3-boolean_update-ConfigTest.EditsInTheControlsReachTheSavedBody.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:543
Expected equality of these values:
  body["startup_models"][1]
    Which is: {"api_format":"harmony","context_size":20480,"devices":[1],"model":"qwen3-8b","runtime_options":{"kv_cache_type_v":"f16","reasoning_budget":4096,"vulkan_no_host_visible_vram":false},"variant":"Q8_0"}
  nlohmann::json({{"model", "qwen3-8b"}, {"variant", "Q8_0"}, {"context_size", 20480}, {"runtime_options", {{"kv_cache_type_v", "f16"}, {"vulkan_no_host_visible_vram", true}, {"reasoning_budget", 4096}}}, {"devices", {1}}, {"api_format", "harmony"}})
    Which is: {"api_format":"harmony","context_size":20480,"devices":[1],"model":"qwen3-8b","runtime_options":{"kv_cache_type_v":"f16","reasoning_budget":4096,"vulkan_no_host_visible_vram":true},"variant":"Q8_0"}
```

**also failed:** `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-boolean_update.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-boolean_update-*`.
