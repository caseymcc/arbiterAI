# Config runtime properties: implementation evidence

Task #1134 was implemented one committed step per run. This record starts with
the unchanged editor and follows the controls' migration. The initial regression
failures and later deliberate-break experiments were recorded during each step;
restored implementation results follow them. Step 6 records the final checks
and matched visual evidence.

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


### Previous step 3 checkpoint: waiting for the shared GPU lock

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

At that checkpoint the following tests remained **pending falsification**,
rather than exempt or claimed complete. The continuation below completes them.
Their planned exact mutations are in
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

At that checkpoint, still required within step 3: cover full-precision floating
number reopening through actual keyboard events (DragNumber's ordinary `%g` entry starts with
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

### Step 3 continuation: full-precision float regression

The preceding checkpoint describes the earlier run; this continuation resumes
its pending verification without changing fixtures or branches.

**test:** `ConfigTest.ScalarWidgetEventsKeepExactNumbersAndRestoreCancelledDrags`
(`src/dashboard/tests/configTests.cpp:997`; new assertions at 1036/1038).

**break:** unchanged production on `77bcfbe`, `configPanel.cpp:372` restricted
`RuntimeNumber::exactInput` to integer values. DragNumber's ordinary edit text
used six digits for floating-point numbers. The test now seeds
`sampling.temperature=0.12345678901234566`, opens its actual editor with mouse
and Return, checks its full text, and confirms with Return without typing.

**commands:**

```sh
cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
mm run --lock gpu --timeout 300 -- bash -c './build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ScalarWidgetEventsKeepExactNumbersAndRestoreCancelledDrags --gtest_output=json:/mm/task/logs/step3-float-baseline-single.json --shots /mm/task/shots/falsification > /mm/task/logs/step3-float-baseline-single.log; result=$?; ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-float-baseline-suite.json --shots /mm/task/shots/falsification > /mm/task/logs/step3-float-baseline-suite.log; suite=$?; echo single=$result suite=$suite; test "$result" = 1 && test "$suite" = 1'
```

**failed with:** at 1036 expected editor text `0.12345678901234566`, actual
`0.123457`; at 1038 expected draft JSON `0.12345678901234566`, actual
`0.123457`. Single test exited 1 (359 ms).

**also failed:** none. Containing Config suite: 58 ran, 57 passed, only this
test failed, exit 1 (16.261 seconds). No build, fixture or input errors.
Logs/JSON are under `$MM_TASK_DIR/logs/step3-float-baseline-*`.

Fix: restore exact JSON text on numeric entry for every numeric value,
including floating-point values; use the shortest JSON representation for
initial and committed display too. Validation and integer parsing are retained.
No intentional break was needed for this regression. The baseline binary was
built before the production fix, and both baseline runs used that binary.

### Step 3 restored verification and visual evidence

Step 3 is complete. The configured-only rows, Add property composer and scalar
controls were introduced in checkpoint `77bcfbe`; this continuation fixes exact
floating-point entry and completes that checkpoint's verification. Ordered list
and multiline editors remain step 4; integration/documentation and final full
repository checks remain steps 5/6. No full-task completion is claimed here.

All 20 added/changed assertion tests selected for the step have standalone
assertion/value failures and measured containing-suite results in the records
below. The extra float-reopening assertions have their unchanged-production
baseline above. `RuntimeOptionsShot` and `RuntimeOptionsAfterSamplingShot` are
artifact-only tests with no behavioral assertions: their control lookup changes
are verified by image inspection/review, as explained at the checkpoint.

All 12 narrow-mutation jobs recorded successful source restoration; the eight
continuation snapshots compare byte-for-byte equal to current production:
`66ce149976f4188d1bb49a3e76ee375a7be86784713456fab4f5957696c69fd8`.
The four earlier snapshots predate legitimate tooltip and float-entry changes.
No deliberate break remains. Inspection of the production diff from `77bcfbe`
shows only the intended three numeric-entry/display conditions; working and
staged diffs and `git diff --check` were inspected before committing.

Actual restored commands (run by `$MM_TASK_DIR/run-step3-final.sh`):

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.*:ConfigInitializationTest.*:EachAuxiliary/*:DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig:DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits' --gtest_output=json:/mm/task/logs/step3-final-affected.json --shots /mm/task/shots/step3-final
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RuntimeOptionsShot:DashboardTest.WritesAPngPerTab --shots /mm/task/shots/after-step3
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/wasm --target dashboard_web -j 4
git diff --check
```

Results: native C++17 target build passed; affected 67/67 tests passed in 19.087s
(58 Config, 3 initialization, 4 auxiliary retry, 2 related app tests); matched
capture tests 2/2 passed in 4.935s; WASM `dashboard_web` compiled and linked
`app.js` successfully. The final script exited 0. Full logs/JSON are retained
under `$MM_TASK_DIR/logs/step3-final-*` and `step3-matched-shots.log`.

The matched after views are `$MM_TASK_DIR/shots/after-step3/runtime-options.png`
and `config.png`. They retain the original fixtures, 1280×800 viewport,
FixtureNow clock, routes, expansion state and scroll anchors recorded in step 1.
All 24 original JSON fixture files compare byte-for-byte unchanged. The runtime
view replaces exhaustive inherited/default rows with the first entry's two
explicit properties, top Add property and Remove override actions, allowing the
second entry and hardware section into the same viewport. No nested page scroll
was introduced.

Additional behavior-test captures in `$MM_TASK_DIR/shots/step3-final`:

- `runtime-add-picker.png`: original fixtures plus an unset registered fixture
  option, first picker revealed and filtered by `sampling`, 1280×800.
- `runtime-empty.png`: unsupported-property test's populated first entry and
  empty second entry; second empty-state label revealed, 1280×800.
- `runtime-empty-narrow.png`: same empty scenario/anchor, resized to 960×800.

All captures were inspected locally. The image-review skill's foreground
`mm codex-ask` inspected the original runtime before, matched runtime/page-top
after, wide/narrow empty views and open picker. It returned **PASS**, no fixes:
only the required explicit rows, compact checkbox, readable actions and
qualified search labels, accessible empty state at 960px, no unintended
clipping/overlap/loading/black frames. Review output is retained at
`$MM_TASK_DIR/logs/step3-image-review.txt`. It exited 0 with no read-only guard
violation; the production SHA remained unchanged afterward. Before then After
and the additional empty/picker views are attached to the task's step 3 comments.
Report-only images remain outside Git. Final task completion will attach the
original Before and finished After again after steps 4–6.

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
mm run --lock gpu -- bash /mm/task/run-step3-break.sh explicit_rows ConfigTest.ShowsTheSavedStartupModels ConfigTest.RuntimeRowsContainOnlyExplicitOverrides ConfigTest.RuntimeOptionRowsComeFromTheCatalog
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
mm run --lock gpu -- bash /mm/task/run-step3-break.sh numeric_init ConfigTest.ReasoningBudgetShowsTheSavedInteger ConfigTest.AnArbitraryReasoningBudgetShowsAsItselfAndIsKept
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
mm run --lock gpu -- bash /mm/task/run-step3-break.sh numeric_updates ConfigTest.ReasoningBudgetIsSavedAndLoadedAsAnInteger ConfigTest.ScalarWidgetEventsKeepExactNumbersAndRestoreCancelledDrags ConfigTest.EveryCatalogOptionEditReachesBothSavePaths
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

#### Mutation `remove_action`
Location: `src/dashboard/panels/configPanel.cpp:1692` at experiment time. Exact change:
```cpp
// Before
        removeRuntimeOption(indexOf(id), group, key);
// Deliberate break
        (void)key; // deliberately omit the Remove override action
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh remove_action ConfigTest.RemoveReasoningBudgetDeletesTheKey ConfigTest.UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey
```
Containing suite: `58` ran, `53` passed, `5` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-remove_action-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.RemoveReasoningBudgetDeletesTheKey` — `src/dashboard/tests/configTests.cpp:1660` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1692`, mutation `remove_action` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RemoveReasoningBudgetDeletesTheKey --gtest_output=json:/mm/task/logs/step3-remove_action-ConfigTest.RemoveReasoningBudgetDeletesTheKey.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1668
Value of: options.contains("reasoning_budget")
  Actual: true
Expected: false
{"reasoning_budget":4096}
```

**also failed:** `ConfigTest.AddPropertyFiltersExplicitKeysAndCancelsWithoutChangingTheDraft`, `ConfigTest.UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.AnInvalidNumberIsNotSavedAndShowsWhy`. These names come from the containing-suite run.

**test:** `ConfigTest.UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey` — `src/dashboard/tests/configTests.cpp:1062` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1692`, mutation `remove_action` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey --gtest_output=json:/mm/task/logs/step3-remove_action-ConfigTest.UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1094
Expected equality of these values:
  config().models()[0].runtimeOptions
    Which is: {"future_top":[false," ",null],"sampling":{"future_nested":["a;b","\\","\n",""],"temperature":0.75},"speculative":{"future_only":{"raw":true}}}
  expected
    Which is: {"future_top":[false," ",null],"sampling":{"future_nested":["a;b","\\","\n",""],"temperature":0.75}}
With diff:
@@ -1,2 +1,2 @@
 {"future_top":[false," ",null],"sampling":{"future_nested":["a;b","\\","
-",""],"temperature":0.75},"speculative":{"future_only":{"raw":true}}}
+",""],"temperature":0.75}}
```

**also failed:** `ConfigTest.AddPropertyFiltersExplicitKeysAndCancelsWithoutChangingTheDraft`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.AnInvalidNumberIsNotSavedAndShowsWhy`, `ConfigTest.RemoveReasoningBudgetDeletesTheKey`. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-remove_action.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-remove_action-*`.

#### Mutation `empty_string`
Location: `src/dashboard/panels/configPanel.cpp:1083` at experiment time. Exact change:
```cpp
// Before
    if(group.empty())
        options[key]=value;
// Deliberate break
    if(value.is_string() && value.get_ref<const std::string &>().empty())
    {
        removeRuntimeOption(index, group, key);
        return std::string();
    }
    if(group.empty())
        options[key]=value;
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh empty_string ConfigTest.EmptyStringEditKeepsOtherExplicitValues ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys
```
Containing suite: `58` ran, `56` passed, `2` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-empty_string-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.EmptyStringEditKeepsOtherExplicitValues` — `src/dashboard/tests/configTests.cpp:1153` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1083`, mutation `empty_string` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.EmptyStringEditKeepsOtherExplicitValues --gtest_output=json:/mm/task/logs/step3-empty_string-ConfigTest.EmptyStringEditKeepsOtherExplicitValues.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1186
Expected equality of these values:
  config().models()[0].runtimeOptions
    Which is: {"flash_attn":false,"kv_cache_type_k":"f16","n_gpu_layers":0,"reasoning_budget":-1,"sampling":{"samplers":[],"temperature":0.8},"tensor_split":[]}
  overrides
    Which is: {"chat_template":"","flash_attn":false,"kv_cache_type_k":"f16","n_gpu_layers":0,"reasoning_budget":-1,"sampling":{"samplers":[],"temperature":0.8},"tensor_split":[]}
```

**also failed:** `ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys`. These names come from the containing-suite run.

**test:** `ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys` — `src/dashboard/tests/configTests.cpp:1214` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1083`, mutation `empty_string` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys --gtest_output=json:/mm/task/logs/step3-empty_string-ConfigTest.TypedRuntimeValuesPreservePresenceAndUnsupportedKeys.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1246
Expected equality of these values:
  config().models()[0].runtimeOptions
    Which is: {"flash_attn":false,"future":{"raw":[false,0,"",null]},"kv_cache_type_k":"f16","n_gpu_layers":0,"reasoning_budget":-1,"sampling":{"future_sampler":[" a;\\b\n",""]},"speculative":{"future_setting":{"nested":true}}}
  expected
    Which is: {"chat_template":"","flash_attn":false,"future":{"raw":[false,0,"",null]},"kv_cache_type_k":"f16","n_gpu_layers":0,"reasoning_budget":-1,"sampling":{"future_sampler":[" a;\\b\n",""]},"speculative":{"future_setting":{"nested":true}}}
With diff:
@@ -1,2 +1,2 @@
-{"flash_attn":false,"future":{"raw":[false,0,"",null]},"kv_cache_type_k":"f16","n_gpu_layers":0,"reasoning_budget":-1,"sampling":{"future_sampler":[" a;\\b
+{"chat_template":"","flash_attn":false,"future":{"raw":[false,0,"",null]},"kv_cache_type_k":"f16","n_gpu_layers":0,"reasoning_budget":-1,"sampling":{"future_sampler":[" a;\\b
 ",""]},"speculative":{"future_setting":{"nested":true}}}

Google Test trace:
/app/src/dashboard/tests/configTests.cpp:1243: .chat_template=""
```

**also failed:** `ConfigTest.EmptyStringEditKeepsOtherExplicitValues`. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-empty_string.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-empty_string-*`.

#### Mutation `numeric_error`
Location: `src/dashboard/panels/configPanel.cpp:436` at experiment time. Exact change:
```cpp
// Before
            feedback(error);
            return;
// Deliberate break
            feedback("");
            return;
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh numeric_error ConfigTest.InvalidRuntimeEditsPreserveTheCompleteDraft ConfigTest.AnInvalidNumberIsNotSavedAndShowsWhy
```
Containing suite: `58` ran, `54` passed, `4` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-numeric_error-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.AnInvalidNumberIsNotSavedAndShowsWhy` — `src/dashboard/tests/configTests.cpp:1468` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:436`, mutation `numeric_error` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.AnInvalidNumberIsNotSavedAndShowsWhy --gtest_output=json:/mm/task/logs/step3-numeric_error-ConfigTest.AnInvalidNumberIsNotSavedAndShowsWhy.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1476
Expected equality of these values:
  row.error->getText()
    Which is: ""
  "GPU Layers must be a whole number"
```

**also failed:** `ConfigTest.AddPropertyFiltersExplicitKeysAndCancelsWithoutChangingTheDraft`, `ConfigTest.InvalidRuntimeEditsPreserveTheCompleteDraft`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`. These names come from the containing-suite run.

**test:** `ConfigTest.InvalidRuntimeEditsPreserveTheCompleteDraft` — `src/dashboard/tests/configTests.cpp:1191` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:436`, mutation `numeric_error` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.InvalidRuntimeEditsPreserveTheCompleteDraft --gtest_output=json:/mm/task/logs/step3-numeric_error-ConfigTest.InvalidRuntimeEditsPreserveTheCompleteDraft.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1201
Expected equality of these values:
  row.error->getText()
    Which is: ""
  "Top-P must be at most 1"
```

**also failed:** `ConfigTest.AddPropertyFiltersExplicitKeysAndCancelsWithoutChangingTheDraft`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.AnInvalidNumberIsNotSavedAndShowsWhy`. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-numeric_error.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-numeric_error-*`.

#### Mutation `nested_editor`
Location: `src/dashboard/panels/configPanel.cpp:1704` at experiment time. Exact change:
```cpp
// Before
            return setRuntimeValue(indexOf(id), group, key, next);
// Deliberate break
            return setRuntimeValue(indexOf(id), "", key, next);
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh nested_editor ConfigTest.SamplingOptionsAreSavedInTheSamplingObject
```
Containing suite: `58` ran, `55` passed, `3` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-nested_editor-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject` — `src/dashboard/tests/configTests.cpp:1428` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1704`, mutation `nested_editor` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.SamplingOptionsAreSavedInTheSamplingObject --gtest_output=json:/mm/task/logs/step3-nested_editor-ConfigTest.SamplingOptionsAreSavedInTheSamplingObject.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1445
Expected equality of these values:
  options()["sampling"]["samplers"]
    Which is: ["penalties","dry","top_n_sigma","top_k","typ_p","top_p","min_p","xtc","temperature"]
  nlohmann::json({"top_k", "temperature"})
    Which is: ["top_k","temperature"]
```

**also failed:** `ConfigTest.UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey`, `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-nested_editor.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-nested_editor-*`.

#### Mutation `list_invalid`
Location: `src/dashboard/panels/configPanel.cpp:1654` at experiment time. Exact change:
```cpp
// Before
                        error="numbers separated by commas";
// Deliberate break
                        error="";
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh list_invalid ConfigTest.ATensorSplitIsSavedAsAListOfNumbers
```
Containing suite: `58` ran, `57` passed, `1` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-list_invalid-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers` — `src/dashboard/tests/configTests.cpp:1489` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1654`, mutation `list_invalid` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ATensorSplitIsSavedAsAListOfNumbers --gtest_output=json:/mm/task/logs/step3-list_invalid-ConfigTest.ATensorSplitIsSavedAsAListOfNumbers.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1503
Expected equality of these values:
  options()["tensor_split"]
    Which is: [3.0]
  nlohmann::json({3.0, 1.0, 2.0})
    Which is: [3.0,1.0,2.0]
```

**also failed:** none. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-list_invalid.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-list_invalid-*`.

#### Mutation `empty_metadata`
Location: `src/dashboard/panels/configPanel.cpp:699` at experiment time. Exact change:
```cpp
// Before
    m_catalogRequest.complete=true;
// Deliberate break
    m_catalogRequest.complete=!m_catalog.empty();
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh empty_metadata ConfigTest.EmptyAndNamelessCatalogsCompleteWithoutRetries
```
Containing suite: `58` ran, `57` passed, `1` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-empty_metadata-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.EmptyAndNamelessCatalogsCompleteWithoutRetries` — `src/dashboard/tests/configTests.cpp:1583` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:699`, mutation `empty_metadata` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.EmptyAndNamelessCatalogsCompleteWithoutRetries --gtest_output=json:/mm/task/logs/step3-empty_metadata-ConfigTest.EmptyAndNamelessCatalogsCompleteWithoutRetries.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1594
Value of: config().loaded()
  Actual: false
Expected: true
```

**also failed:** none. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-empty_metadata.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-empty_metadata-*`.

#### Mutation `picker_filter`
Location: `src/dashboard/panels/configPanel.cpp:1742` at experiment time. Exact change:
```cpp
// Before
        if(parent.contains(key))
            continue;
// Deliberate break
        if(false && parent.contains(key))
            continue;
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh picker_filter ConfigTest.AddPropertyFiltersExplicitKeysAndCancelsWithoutChangingTheDraft
```
Containing suite: `58` ran, `56` passed, `2` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-picker_filter-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.AddPropertyFiltersExplicitKeysAndCancelsWithoutChangingTheDraft` — `src/dashboard/tests/configTests.cpp:925` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1742`, mutation `picker_filter` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.AddPropertyFiltersExplicitKeysAndCancelsWithoutChangingTheDraft --gtest_output=json:/mm/task/logs/step3-picker_filter-ConfigTest.AddPropertyFiltersExplicitKeysAndCancelsWithoutChangingTheDraft.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:941
Value of: offers("flash_attn")
  Actual: true
Expected: false
```

**also failed:** `ConfigTest.RuntimeOptionRowsComeFromTheCatalog`. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-picker_filter.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-picker_filter-*`.

#### Mutation `picker_identity`
Location: `src/dashboard/panels/configPanel.cpp:1753` at experiment time. Exact change:
```cpp
// Before
        const nlohmann::json *option=nullptr;
        for(const nlohmann::json &registered:m_catalog)
        {
            const std::string group=text(registered, "group");
            const std::string qualified=group.empty()?text(registered, "name"):group+"."+text(registered, "name");
            if(qualified==picker->getValue())
            {
                option=&registered;
                break;
            }
        }
// Deliberate break
        const nlohmann::json *option=findCatalogOption(picker->getValue());
```
Actual locked wrapper command:

```sh
mm run --lock gpu -- bash /mm/task/run-step3-break.sh picker_identity ConfigTest.PropertyPickerUsesGroupAndKeyWhenLabelsAndNamesAreShared
```
Containing suite: `58` ran, `57` passed, `1` failed, exit 1. The wrapper ran `./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step3-picker_identity-suite.json --shots /mm/task/shots/falsification`.

**test:** `ConfigTest.PropertyPickerUsesGroupAndKeyWhenLabelsAndNamesAreShared` — `src/dashboard/tests/configTests.cpp:1379` at run time.

**break:** `src/dashboard/panels/configPanel.cpp:1753`, mutation `picker_identity` above.

**command** (inside the locked wrapper):

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.PropertyPickerUsesGroupAndKeyWhenLabelsAndNamesAreShared --gtest_output=json:/mm/task/logs/step3-picker_identity-ConfigTest.PropertyPickerUsesGroupAndKeyWhenLabelsAndNamesAreShared.json --shots /mm/task/shots/falsification
```

**failed with** (single test exited 1):

```text
/app/src/dashboard/tests/configTests.cpp:1390
Expected: (config().entries()[0].confirmProperty) != (nullptr), actual: NULL vs (nullptr)
shared_key
```

**also failed:** none. These names come from the containing-suite run.

Restoration: snapshot `$MM_TASK_DIR/step3-pre-break-picker_identity.cpp` compared equal byte-for-byte after restoring; working/staged diff summaries and `git diff --check` passed. Single-test and suite JSON/logs: `$MM_TASK_DIR/logs/step3-picker_identity-*`.

## Step 4: lossless multiline and ordered lists

The editor uses `TextBoxMultiline` for `chat_template` and unconstrained string
list items. Lists are variable-length ordered item editors, using the same
validated scalar controls, integer mode, exact numeric entry, bounds and
searchable enum pickers as scalar properties. Up/Down changes order without
parsing text; Add/Remove changes length, including an explicit empty list.
Unedited items retain their JSON values and string contents. No fixed-size
vector or delimiter representation participates in UI edits.

List structural changes rebuild only that list's item controls. A local
revision rejects events from retired items. Height deltas update the property
holder, startup section and existing page scroll; numeric changes and cancelled
gestures retain the current form. Null-default lists remain unconfirmed until
an explicit item operation; adding then removing the last item selects `[]`.
All property operations remain draft-only.

### Step 4 test-first falsification

Before changing the editor implementation, added typed list-control handles to
the header, wrote five widget tests, and migrated three existing behavior tests.
The native build completed against the unchanged `18ccac6` editor implementation
(`configPanel.cpp` snapshot `/mm/task/step4-baseline-configPanel.cpp`). All eight
selectors ran individually and failed at assertions. The containing suite ran
with exactly that same binary: **63 ran, 55 passed, 8 failed, 17.008s**. Those
eight are exactly the tests below; no unrelated tests failed. There was no
intentional production break to restore in this baseline experiment.

Build command:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
```

The per-test commands below and the containing-suite command were executed by
`bash /mm/task/run-step4-baseline.sh`; logs and Google Test JSON are retained
under `/mm/task/logs/step4-baseline-*.{log,json}`. The suite command was:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step4-baseline-suite.json --shots /mm/task/shots/step4
```

#### ConfigTest.EveryCatalogOptionEditReachesBothSavePaths

Test: `src/dashboard/tests/configTests.cpp:1417`.

Baseline break: unchanged `configPanel.cpp:1631` creates an ordinary `TextBox` for arrays; lines 1640–1664 parse delimiters instead of hosting ordered item controls.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.EveryCatalogOptionEditReachesBothSavePaths --gtest_output=json:/mm/task/logs/step4-baseline-EveryCatalogOptionEditReachesBothSavePaths.json --shots /mm/task/shots/step4
```

Failed with (actual baseline assertion location):

```text
/app/src/dashboard/tests/configTests.cpp:876
Failed
tensor_split must use ordered item controls

```

Also failed in the measured containing-suite run: `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `ConfigTest.MultilineRuntimeStringsKeepExactContent`, `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues`, `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`.

#### ConfigTest.SamplingOptionsAreSavedInTheSamplingObject

Test: `src/dashboard/tests/configTests.cpp:1437`.

Baseline break: unchanged `configPanel.cpp:1631` creates an ordinary `TextBox` for arrays; lines 1640–1664 parse delimiters instead of hosting ordered item controls.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.SamplingOptionsAreSavedInTheSamplingObject --gtest_output=json:/mm/task/logs/step4-baseline-SamplingOptionsAreSavedInTheSamplingObject.json --shots /mm/task/shots/step4
```

Failed with (actual baseline assertion location):

```text
/app/src/dashboard/tests/configTests.cpp:1449
Expected: (breakers) != (nullptr), actual: (nullptr) vs (nullptr)

```

Also failed in the measured containing-suite run: `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `ConfigTest.MultilineRuntimeStringsKeepExactContent`, `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues`, `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`.

#### ConfigTest.ATensorSplitIsSavedAsAListOfNumbers

Test: `src/dashboard/tests/configTests.cpp:1516`.

Baseline break: unchanged `configPanel.cpp:1631` creates an ordinary `TextBox` for arrays; lines 1640–1664 parse delimiters instead of hosting ordered item controls.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ATensorSplitIsSavedAsAListOfNumbers --gtest_output=json:/mm/task/logs/step4-baseline-ATensorSplitIsSavedAsAListOfNumbers.json --shots /mm/task/shots/step4
```

Failed with (actual baseline assertion location):

```text
/app/src/dashboard/tests/configTests.cpp:1523
Expected: (list) != (nullptr), actual: (nullptr) vs (nullptr)

```

Also failed in the measured containing-suite run: `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.MultilineRuntimeStringsKeepExactContent`, `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues`, `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`.

#### ConfigTest.MultilineRuntimeStringsKeepExactContent

Test: `src/dashboard/tests/configTests.cpp:1559`.

Baseline break: unchanged `configPanel.cpp:1631` creates an ordinary single-line `TextBox` for `chat_template`.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.MultilineRuntimeStringsKeepExactContent --gtest_output=json:/mm/task/logs/step4-baseline-MultilineRuntimeStringsKeepExactContent.json --shots /mm/task/shots/step4
```

Failed with (actual baseline assertion location):

```text
/app/src/dashboard/tests/configTests.cpp:1560
Expected: (gweni::gweni_cast<gweni::controls::TextBoxMultiline>(row.field)) != (nullptr), actual: NULL vs (nullptr)

```

Also failed in the measured containing-suite run: `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues`, `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`.

#### ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits

Test: `src/dashboard/tests/configTests.cpp:1611`.

Baseline break: unchanged `configPanel.cpp:1631` creates an ordinary `TextBox` for arrays; lines 1640–1664 parse delimiters instead of hosting ordered item controls.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits --gtest_output=json:/mm/task/logs/step4-baseline-NumericListWidgetsKeepLengthOrderAndCancelledEdits.json --shots /mm/task/shots/step4
```

Failed with (actual baseline assertion location):

```text
/app/src/dashboard/tests/configTests.cpp:1584
Expected: (list) != (nullptr), actual: (nullptr) vs (nullptr)

```

Also failed in the measured containing-suite run: `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `ConfigTest.MultilineRuntimeStringsKeepExactContent`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues`, `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`.

#### ConfigTest.StringListWidgetsPreserveEachItemAndOrder

Test: `src/dashboard/tests/configTests.cpp:1677`.

Baseline break: unchanged `configPanel.cpp:1631` creates an ordinary `TextBox` for arrays; lines 1640–1664 parse delimiters instead of hosting ordered item controls.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.StringListWidgetsPreserveEachItemAndOrder --gtest_output=json:/mm/task/logs/step4-baseline-StringListWidgetsPreserveEachItemAndOrder.json --shots /mm/task/shots/step4
```

Failed with (actual baseline assertion location):

```text
/app/src/dashboard/tests/configTests.cpp:1648
Expected: (list) != (nullptr), actual: (nullptr) vs (nullptr)

```

Also failed in the measured containing-suite run: `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `ConfigTest.MultilineRuntimeStringsKeepExactContent`, `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues`, `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`.

#### ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues

Test: `src/dashboard/tests/configTests.cpp:1718`.

Baseline break: unchanged `configPanel.cpp:1631` creates an ordinary `TextBox` for arrays; lines 1640–1664 parse delimiters instead of hosting ordered item controls.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues --gtest_output=json:/mm/task/logs/step4-baseline-ListPropertyComposerConfirmsOrCancelsWholeValues.json --shots /mm/task/shots/step4
```

Failed with (actual baseline assertion location):

```text
/app/src/dashboard/tests/configTests.cpp:1680
Expected: (list) != (nullptr), actual: (nullptr) vs (nullptr)

```

Also failed in the measured containing-suite run: `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `ConfigTest.MultilineRuntimeStringsKeepExactContent`, `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`.

#### ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults

Test: `src/dashboard/tests/configTests.cpp:1760`.

Baseline break: unchanged `configPanel.cpp:1631` creates an ordinary `TextBox` for arrays; lines 1640–1664 parse delimiters instead of hosting ordered item controls.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults --gtest_output=json:/mm/task/logs/step4-baseline-RegisteredIntegerListsUseItemBoundsAndNullDefaults.json --shots /mm/task/shots/step4
```

Failed with (actual baseline assertion location):

```text
/app/src/dashboard/tests/configTests.cpp:1718
Expected: (list) != (nullptr), actual: (nullptr) vs (nullptr)

```

Also failed in the measured containing-suite run: `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `ConfigTest.MultilineRuntimeStringsKeepExactContent`, `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues`.

### Step 4 screenshot-only test exemption

`ConfigTest.RuntimeOptionsAfterSamplingShot` changes its lookup to the property
editor and resets the page scroll before anchoring the sampler section. It
only captures pixels and has no behavior assertion to falsify. The sampling,
ordered-list and save-path tests above cover its underlying interactions.
The original task baseline images and all 24 original fixture JSON files remain
unchanged; report-only images are not committed.

### Step 4 input and layout regressions found during implementation

The first implementation run selected all eight tests above: seven passed;
`ATensorSplitIsSavedAsAListOfNumbers` failed because the toolkit numeric box
filtered `1e999` into `1999`. Screenshot inspection then showed multiline
fields occupying only one visible line. Added height assertions before fixing
them, and wrote `NumericListBlurRejectsInvalidInput` before changing focus-loss
validation. Native C++17 builds succeeded before the following runs.

All four selectors below ran alone against the pre-fix implementation, and
failed at values/assertions. The containing `ConfigTest.*` suite ran with that
same binary: **64 ran, 60 passed, exactly these four failed, 17.880s**. Snapshot:
`/mm/task/step4-input-layout-baseline-configPanel.cpp`. No deliberate break was
applied; the failures were observed before implementing their fixes.

Build commands:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
```

The individual runs and suite were executed through
`bash /mm/task/run-step4-input-layout-baseline.sh`, plus the tensor selector as a
separate command. Logs/Google Test JSON use the
`/mm/task/logs/step4-input-layout-baseline-` prefix. Containing suite command:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step4-input-layout-baseline-suite.json --shots /mm/task/shots/step4-input-layout-baseline
```

#### ConfigTest.NumericListBlurRejectsInvalidInput: pre-fix value regression

Test: `src/dashboard/tests/configTests.cpp:1584`.

Baseline: `RuntimeNumber` had no validation handler for its edit box losing focus; the pinned `DragNumber::onEditLostFocus` calls `endEdit(true, EditFocus::Leave)` and clamps before the application validator. Typing `-2` and clicking the next weight changed the first weight to zero.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.NumericListBlurRejectsInvalidInput --gtest_output=json:/mm/task/logs/step4-input-layout-baseline-NumericListBlurRejectsInvalidInput.json --shots /mm/task/shots/step4-input-layout-baseline
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1593
Expected equality of these values:
  config().configBody()
    Which is: {"startup_models":[{"api_format":"harmony","context_size":32768,"devices":[0],"model":"gpt-oss-120b","runtime_options":{"flash_attn":true,"kv_cache_type_k":"q8_0","tensor_split":[0.0,0.25]},"variant":"Q4_K_M"},{"api_format":"","context_size":0,"devices":[],"model":"qwen3-8b","runtime_options":{"reasoning_budget":4096},"variant":"Q8_0"}]}
  before
    Which is: {"startup_models":[{"api_format":"harmony","context_size":32768,"devices":[0],"model":"gpt-oss-120b","runtime_options":{"flash_attn":true,"kv_cache_type_k":"q8_0","tensor_split":[0.75,0.25]},"variant":"Q4_K_M"},{"api_format":"","context_size":0,"devices":[],"model":"qwen3-8b","runtime_options":{"reasoning_budget":4096},"variant":"Q8_0"}]}

/app/src/dashboard/tests/configTests.cpp:1594
Expected equality of these values:
  list->items[0].error->getText()
    Which is: ""
  "Item 1 must be at least 0"

```

Also failed in the measured containing-suite run: `ConfigTest.MultilineRuntimeStringsKeepExactContent`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`.

#### ConfigTest.MultilineRuntimeStringsKeepExactContent: pre-fix value regression

Test: `src/dashboard/tests/configTests.cpp:1559`.

Baseline: `addRuntimeEditor` set its multiline parent height to 72 but left the `TextBoxMultiline` at its default fixed 20px height; it did not call `setSizeFlags({Expand, Expand})` and `setHeight(72)` on the field.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.MultilineRuntimeStringsKeepExactContent --gtest_output=json:/mm/task/logs/step4-input-layout-baseline-MultilineRuntimeStringsKeepExactContent.json --shots /mm/task/shots/step4-input-layout-baseline
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1561
Expected: (row.field->getHeight()) >= (60), actual: 20 vs 60

```

Also failed in the measured containing-suite run: `ConfigTest.NumericListBlurRejectsInvalidInput`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`.

#### ConfigTest.StringListWidgetsPreserveEachItemAndOrder: pre-fix value regression

Test: `src/dashboard/tests/configTests.cpp:1677`.

Baseline: `addRuntimeEditor` set its multiline parent height to 72 but left the `TextBoxMultiline` at its default fixed 20px height; it did not call `setSizeFlags({Expand, Expand})` and `setHeight(72)` on the field.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.StringListWidgetsPreserveEachItemAndOrder --gtest_output=json:/mm/task/logs/step4-input-layout-baseline-StringListWidgetsPreserveEachItemAndOrder.json --shots /mm/task/shots/step4-input-layout-baseline
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1677
Expected: (list->items[0].field->getHeight()) >= (60), actual: 20 vs 60

```

Also failed in the measured containing-suite run: `ConfigTest.NumericListBlurRejectsInvalidInput`, `ConfigTest.MultilineRuntimeStringsKeepExactContent`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`.

#### ConfigTest.ATensorSplitIsSavedAsAListOfNumbers: pre-fix value regression

Test: `src/dashboard/tests/configTests.cpp:1516`.

Baseline: the default `DragNumberTextBox` inherits numeric character filtering; typing `1e999` drops `e`. The validator receives the finite number `1999`, rather than the full invalid input.

Command (selector ran alone, exited 1):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ATensorSplitIsSavedAsAListOfNumbers --gtest_output=json:/mm/task/logs/step4-input-layout-baseline-ATensorSplitIsSavedAsAListOfNumbers.json --shots /mm/task/shots/step4-input-layout-baseline
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1546
Expected equality of these values:
  options()["tensor_split"]
    Which is: [3.0,1999.0]
  nlohmann::json({3.0, 1.0})
    Which is: [3.0,1.0]

/app/src/dashboard/tests/configTests.cpp:1547
Value of: list->items[1].error->getText().empty()
  Actual: true
Expected: false
1e999

```

Also failed in the measured containing-suite run: `ConfigTest.NumericListBlurRejectsInvalidInput`, `ConfigTest.MultilineRuntimeStringsKeepExactContent`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`.

The local numeric text-box adapter accepts the complete text, then applies the
same typed validator on Enter and focus loss before committing. Multiline
fields explicitly fill a 72px row. A local multiline adapter keeps saved CR/LF
line endings and tabs verbatim; the string-list test edits such an item through
keyboard input and then reorders/expands the list. All original fixture files
remain untouched.

### Step 4 resumed native verification and visual review

Checkpoint `b941b5b` ended before the latest source could be built, because the
shared GPU lease was occupied. The resumed run built that exact production
source successfully in native C++17 and verified **73/73 affected tests passed,
21.857s**:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests '--gtest_filter=ConfigTest.*:ConfigInitializationTest.*:EachAuxiliary/*:DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig:DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits' --gtest_output=json:/mm/task/logs/step4-resume-affected.json --shots /mm/task/shots/step4-final
```

Logs: `/mm/task/logs/step4-resume-native-build.log`,
`step4-resume-affected.log` and `step4-resume-affected.json`. All six new and
three migrated list/multiline behavior tests passed. This includes whole
numeric text, valid scientific notation, invalid blur preserving the last valid
JSON, 72px multiline fields, raw CR/LF/tab preservation through actual edits,
seven numeric components, ordered string/enum lists, cancellation, empty
strings/lists, local section resizing and no draft-operation writes.

All 24 original fixture JSON files were compared byte-for-byte with
`/mm/task/baseline/fixtures`; none changed. `RuntimeOptionsShot` in the passing
run regenerated `/mm/task/shots/step4-final/runtime-options.png` using the
original fixture, route, 1280x800 viewport, `FixtureNow`, expanded sections and
Flash Attention anchor from the task baseline. The original Before remains
`/mm/task/shots/before/runtime-options.png`. Both put the Flash Attention row's
parent 60px below the page-scroll origin.

Additional views use the named tests' inline overrides:

| PNG under `/mm/task/shots/step4-final` | Test / state / anchor |
|---|---|
| `runtime-multiline.png` | `MultilineRuntimeStringsKeepExactContent`; original config plus chat-template override; 1280x800; two-line edit focused; `reveal(field)` puts the field 80px below the page-scroll origin |
| `runtime-numeric-list.png` | `NumericListWidgetsKeepLengthOrderAndCancelledEdits`; tensor weights initially `[0,1,2,3,4,5]`, then `[0,1,2,3,4,6.125,0]`; 1280x800; first item anchored at 80px |
| `runtime-string-list.png` | `StringListWidgetsPreserveEachItemAndOrder`; ordered four-item list after edits/reorder/add, containing empty strings, whitespace, delimiters, literal backslashes, real newlines and CR/LF/tab; 1280x800; first item anchored at 80px |
| `runtime-string-list-narrow.png` | Same string-list state; resize to 960x800, then anchor first item at 80px |

These use `/dashboard/config`, `FixtureNow=1795392000`, both startup/LoRA
sections expanded, the existing page scroll, and no picker popup. No screenshots
are committed. The earlier multiline regression image at
`/mm/task/shots/step4-input-layout-baseline/runtime-multiline.png` uses the same
template edit, viewport and field anchor and is an additional direct Before.

The original Before, current runtime view, multiline Before/After, seven-item
numeric view and narrow string-list view were inspected locally and reviewed
with the `image-review` skill:

```sh
mm codex-ask '<review original-fixture comparison, multiline height, seven numeric items and 960px string-list layout; request PASS/FAIL and concrete issues>' \
  -i /mm/task/shots/before/runtime-options.png \
  -i /mm/task/shots/step4-final/runtime-options.png \
  -i /mm/task/shots/step4-input-layout-baseline/runtime-multiline.png \
  -i /mm/task/shots/step4-final/runtime-multiline.png \
  -i /mm/task/shots/step4-final/runtime-numeric-list.png \
  -i /mm/task/shots/step4-final/runtime-string-list-narrow.png
```

Verdict: **PASS for the visual scope shown**. The reviewer found no overlapping
or horizontally clipped controls, black frames or loading screens; both
template lines, seven numeric editors and narrow item actions were visible.
The raw CR/tab fixture renders small control-character glyphs, which the
reviewer distinguished from layout faults. Full response retained at
`/mm/task/logs/step4-image-review.txt`.

### Step 4 post-implementation narrow falsification

Every experiment uses a byte-for-byte copy of the step-4 production file, restores it after the run, and checks `cmp`, SHA256, working/staged diffs and `git diff --check`. No deliberate break is kept. Driver: `/mm/task/run-step4-break.sh` (each build and test takes/releases its own GPU lock).

#### Mutation `reorder`

Exact break at `src/dashboard/panels/configPanel.cpp:1650`:

```cpp
std::swap(next[i], next[static_cast<size_t>(static_cast<int>(i)+direction)]);
// becomes
std::swap(next[i], next[i]);
```

Containing suite: 64 ran, 61 passed, 3 failed, 17.571s. Snapshot SHA256: `cd95b3de77782148cd17016b148877a138cc23048bd1cad456d778eb055a201b`.

Test: `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `src/dashboard/tests/configTests.cpp:1611`.

Command (ran alone):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits --gtest_output=json:/mm/task/logs/step4-reorder-NumericListWidgetsKeepLengthOrderAndCancelledEdits.json --shots /mm/task/shots/falsification
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1652
Expected equality of these values:
  config().models()[0].runtimeOptions["tensor_split"]
    Which is: [0,1,2,3,4,6.125]
  nlohmann::json({0, 1, 2, 3, 6.125, 4})
    Which is: [0,1,2,3,6.125,4]

```

Also failed (measured containing `ConfigTest.*` suite): `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`.

Test: `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `src/dashboard/tests/configTests.cpp:1677`.

Command (ran alone):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.StringListWidgetsPreserveEachItemAndOrder --gtest_output=json:/mm/task/logs/step4-reorder-StringListWidgetsPreserveEachItemAndOrder.json --shots /mm/task/shots/falsification
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1705
Expected equality of these values:
  config().models()[0].runtimeOptions["sampling"]["dry_sequence_breakers"]
    Which is: ["  ;,\\literal\\n\nlast  ","","two\r\nlines\t!"]
  nlohmann::json({"", exact, "two\r\nlines\t!"})
    Which is: ["","  ;,\\literal\\n\nlast  ","two\r\nlines\t!"]
With diff:
@@ -1,3 +1,3 @@
-["  ;,\\literal\\n
-last  ","","two\r
+["","  ;,\\literal\\n
+last  ","two\r
 lines\t!"]


```

Also failed (measured containing `ConfigTest.*` suite): `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`.

Test: `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `src/dashboard/tests/configTests.cpp:1437`.

Command (ran alone):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.SamplingOptionsAreSavedInTheSamplingObject --gtest_output=json:/mm/task/logs/step4-reorder-SamplingOptionsAreSavedInTheSamplingObject.json --shots /mm/task/shots/falsification
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1469
Expected equality of these values:
  options()["sampling"]["samplers"]
    Which is: ["top_k","temperature"]
  nlohmann::json({"temperature", "top_k"})
    Which is: ["temperature","top_k"]

```

Also failed (measured containing `ConfigTest.*` suite): `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`.

Containing-suite command:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step4-reorder-suite.json --shots /mm/task/shots/falsification
```

#### Mutation `item_update`

Exact break at `src/dashboard/panels/configPanel.cpp:1668`:

```cpp
                    next[i]=value;
// becomes
                    (void)value; // deliberate test falsification
```

Containing suite: 64 ran, 57 passed, 7 failed, 18.622s. Snapshot SHA256: `cd95b3de77782148cd17016b148877a138cc23048bd1cad456d778eb055a201b`.

Test: `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`, `src/dashboard/tests/configTests.cpp:1417`.

Command (ran alone):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.EveryCatalogOptionEditReachesBothSavePaths --gtest_output=json:/mm/task/logs/step4-item_update-EveryCatalogOptionEditReachesBothSavePaths.json --shots /mm/task/shots/falsification
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1433
Expected equality of these values:
  (*lastBody("PUT", "/api/server/config"))["startup_models"][0]["runtime_options"]
    Which is: {"chat_template":"blk\\.0\\.ffn_up.*=CPU","checkpoint_min_step":2147483647,"cpu_moe":true,"ctx_checkpoints":2147483647,"flash_attn":true,"image_max_tokens":2147483647,"image_min_tokens":2147483647,"kv_cache_type_k":"q5_1","kv_cache_type_v":"q5_1","kv_unified":true,"lazy_mode":"off","load_mode":"direct_io","main_gpu":2147483647,"mmproj_use_gpu":true,"n_batch":2147483647,"n_cpu_moe":256,"n_gpu_layers":2147483647,"n_parallel":2147483647,"n_threads":512,"n_threads_batch":512,"n_ubatch":2147483647,"no_kv_offload":true,"no_mmap":true,"override_tensor":"blk\\.0\\.ffn_up.*=CPU","prefill_yield":90,"prompt_cache_affinity_protection_seconds":2147483647,"reasoning_budget":2147483647,"sampling":{"dry_allowed_length":2147483647,"dry_base":1.25,"dry_multiplier":1.25,"dry_penalty_last_n":2147483647,"dry_sequence_breakers":["",""],"dynatemp_exponent":1.25,"dynatemp_range":1.25,"frequency_penalty":0.5,"min_keep":2147483647,"min_p":0.5,"mirostat":2,"mirostat_eta":1.25,"mirostat_tau":1.25,"presence_penalty":0.5,"repeat_last_n":2147483647,"repeat_penalty":1.25,"samplers":["penalties","penalties"],"temperature":1.25,"top_k":2147483647,"top_n_sigma":1.25,"top_p":0.5,"typical_p":0.5,"xtc_probability":0.5,"xtc_threshold":0.5},"speculative":{"cache_type_k":"q5_1","cache_type_v":"q5_1","draft_model":"blk\\.0\\.ffn_up.*=CPU","draft_n_gpu_layers":2147483647,"draft_variant":"blk\\.0\\.ffn_up.*=CPU","n_max":2147483647,"n_min":2147483647,"p_min":0.5,"types":["none","none"]},"split_mode":"tensor","swa_full":true,"tensor_split":[0,0],"vulkan_no_host_visible_vram":true}
  expected
    Which is: {"chat_template":"blk\\.0\\.ffn_up.*=CPU","checkpoint_min_step":2147483647,"cpu_moe":true,"ctx_checkpoints":2147483647,"flash_attn":true,"image_max_tokens":2147483647,"image_min_tokens":2147483647,"kv_cache_type_k":"q5_1","kv_cache_type_v":"q5_1","kv_unified":true,"lazy_mode":"off","load_mode":"direct_io","main_gpu":2147483647,"mmproj_use_gpu":true,"n_batch":2147483647,"n_cpu_moe":256,"n_gpu_layers":2147483647,"n_parallel":2147483647,"n_threads":512,"n_threads_batch":512,"n_ubatch":2147483647,"no_kv_offload":true,"no_mmap":true,"override_tensor":"blk\\.0\\.ffn_up.*=CPU","prefill_yield":90,"prompt_cache_affinity_protection_seconds":2147483647,"reasoning_budget":2147483647,"sampling":{"dry_allowed_length":2147483647,"dry_base":1.25,"dry_multiplier":1.25,"dry_penalty_last_n":2147483647,"dry_sequence_breakers":["\n","."],"dynatemp_exponent":1.25,"dynatemp_range":1.25,"frequency_penalty":0.5,"min_keep":2147483647,"min_p":0.5,"mirostat":2,"mirostat_eta":1.25,"mirostat_tau":1.25,"presence_penalty":0.5,"repeat_last_n":2147483647,"repeat_penalty":1.25,"samplers":["temperature","dry"],"temperature":1.25,"top_k":2147483647,"top_n_sigma":1.25,"top_p":0.5,"typical_p":0.5,"xtc_probability":0.5,"xtc_threshold":0.5},"speculative":{"cache_type_k":"q5_1","cache_type_v":"q5_1","draft_model":"blk\\.0\\.ffn_up.*=CPU","draft_n_gpu_layers":2147483647,"draft_variant":"blk\\.0\\.ffn_up.*=CPU","n_max":2147483647,"n_min":2147483647,"p_min":0.5,"types":["ngram_cache","draft"]},"split_mode":"tensor","swa_full":true,"tensor_split":[3.0,1.0],"vulkan_no_host_visible_vram":true}
With diff:
@@ -1,1 +1,2 @@
-{"chat_template":"blk\\.0\\.ffn_up.*=CPU","checkpoint_min_step":2147483647,"cpu_moe":true,"ctx_checkpoints":2147483647,"flash_attn":true,"image_max_tokens":2147483647,"image_min_tokens":2147483647,"kv_cache_type_k":"q5_1","kv_cache_type_v":"q5_1","kv_unified":true,"lazy_mode":"off","load_mode":"direct_io","main_gpu":2147483647,"mmproj_use_gpu":true,"n_batch":2147483647,"n_cpu_moe":256,"n_gpu_layers":2147483647,"n_parallel":2147483647,"n_threads":512,"n_threads_batch":512,"n_ubatch":2147483647,"no_kv_offload":true,"no_mmap":true,"override_tensor":"blk\\.0\\.ffn_up.*=CPU","prefill_yield":90,"prompt_cache_affinity_protection_seconds":2147483647,"reasoning_budget":2147483647,"sampling":{"dry_allowed_length":2147483647,"dry_base":1.25,"dry_multiplier":1.25,"dry_penalty_last_n":2147483647,"dry_sequence_breakers":["",""],"dynatemp_exponent":1.25,"dynatemp_range":1.25,"frequency_penalty":0.5,"min_keep":2147483647,"min_p":0.5,"mirostat":2,"mirostat_eta":1.25,"mirostat_tau":1.25,"presence_penalty":0.5,"repeat_last_n":2147483647,"repeat_penalty":1.25,"samplers":["penalties","penalties"],"temperature":1.25,"top_k":2147483647,"top_n_sigma":1.25,"top_p":0.5,"typical_p":0.5,"xtc_probability":0.5,"xtc_threshold":0.5},"speculative":{"cache_type_k":"q5_1","cache_type_v":"q5_1","draft_model":"blk\\.0\\.ffn_up.*=CPU","draft_n_gpu_layers":2147483647,"draft_variant":"blk\\.0\\.ffn_up.*=CPU","n_max":2147483647,"n_min":2147483647,"p_min":0.5,"types":["none","none"]},"split_mode":"tensor","swa_full":true,"tensor_split":[0,0],"vulkan_no_host_visible_vram":true}
+{"chat_template":"blk\\.0\\.ffn_up.*=CPU","checkpoint_min_step":2147483647,"cpu_moe":true,"ctx_checkpoints":2147483647,"flash_attn":true,"image_max_tokens":2147483647,"image_min_tokens":2147483647,"kv_cache_type_k":"q5_1","kv_cache_type_v":"q5_1","kv_unified":true,"lazy_mode":"off","load_mode":"direct_io","main_gpu":2147483647,"mmproj_use_gpu":true,"n_batch":2147483647,"n_cpu_moe":256,"n_gpu_layers":2147483647,"n_parallel":2147483647,"n_threads":512,"n_threads_batch":512,"n_ubatch":2147483647,"no_kv_offload":true,"no_mmap":true,"override_tensor":"blk\\.0\\.ffn_up.*=CPU","prefill_yield":90,"prompt_cache_affinity_protection_seconds":2147483647,"reasoning_budget":2147483647,"sampling":{"dry_allowed_length":2147483647,"dry_base":1.25,"dry_multiplier":1.25,"dry_penalty_last_n":2147483647,"dry_sequence_breakers":["
+","."],"dynatemp_exponent":1.25,"dynatemp_range":1.25,"frequency_penalty":0.5,"min_keep":2147483647,"min_p":0.5,"mirostat":2,"mirostat_eta":1.25,"mirostat_tau":1.25,"presence_penalty":0.5,"repeat_last_n":2147483647,"repeat_penalty":1.25,"samplers":["temperature","dry"],"temperature":1.25,"top_k":2147483647,"top_n_sigma":1.25,"top_p":0.5,"typical_p":0.5,"xtc_probability":0.5,"xtc_threshold":0.5},"speculative":{"cache_type_k":"q5_1","cache_type_v":"q5_1","draft_model":"blk\\.0\\.ffn_up.*=CPU","draft_n_gpu_layers":2147483647,"draft_variant":"blk\\.0\\.ffn_up.*=CPU","n_max":2147483647,"n_min":2147483647,"p_min":0.5,"types":["ngram_cache","draft"]},"split_mode":"tensor","swa_full":true,"tensor_split":[3.0,1.0],"vulkan_no_host_visible_vram":true}


```

Also failed (measured containing `ConfigTest.*` suite): `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `ConfigTest.NumericListBlurRejectsInvalidInput`, `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`.

Test: `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `src/dashboard/tests/configTests.cpp:1516`.

Command (ran alone):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ATensorSplitIsSavedAsAListOfNumbers --gtest_output=json:/mm/task/logs/step4-item_update-ATensorSplitIsSavedAsAListOfNumbers.json --shots /mm/task/shots/falsification
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1538
Expected equality of these values:
  options()["tensor_split"]
    Which is: [0.75,0.25]
  nlohmann::json({3.0, 1.0})
    Which is: [3.0,1.0]

```

Also failed (measured containing `ConfigTest.*` suite): `ConfigTest.EveryCatalogOptionEditReachesBothSavePaths`, `ConfigTest.SamplingOptionsAreSavedInTheSamplingObject`, `ConfigTest.NumericListBlurRejectsInvalidInput`, `ConfigTest.NumericListWidgetsKeepLengthOrderAndCancelledEdits`, `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`.

Containing-suite command:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step4-item_update-suite.json --shots /mm/task/shots/falsification
```

#### Mutation `item_error`

Exact break at `src/dashboard/panels/configPanel.cpp:458`:

```cpp
        if(!error.empty())
        {
            feedback(error);
            return;
        }
        gweni::controls::DragNumber::commitEdit(refocus);
// becomes
        if(!error.empty())
        {
            if(!spec.value("list_item", false))
                feedback(error);
            return;
        }
        gweni::controls::DragNumber::commitEdit(refocus);
```

Containing suite: 64 ran, 60 passed, 4 failed, 17.572s. Snapshot SHA256: `cd95b3de77782148cd17016b148877a138cc23048bd1cad456d778eb055a201b`.

Test: `ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues`, `src/dashboard/tests/configTests.cpp:1718`.

Command (ran alone):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues --gtest_output=json:/mm/task/logs/step4-item_error-ListPropertyComposerConfirmsOrCancelsWholeValues.json --shots /mm/task/shots/falsification
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1736
Value of: config().entries()[0].confirmProperty->isDisabled()
  Actual: false
Expected: true

```

Also failed (measured containing `ConfigTest.*` suite): `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `ConfigTest.NumericListBlurRejectsInvalidInput`, `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`.

Test: `ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults`, `src/dashboard/tests/configTests.cpp:1760`.

Command (ran alone):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RegisteredIntegerListsUseItemBoundsAndNullDefaults --gtest_output=json:/mm/task/logs/step4-item_error-RegisteredIntegerListsUseItemBoundsAndNullDefaults.json --shots /mm/task/shots/falsification
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1789
Value of: config().entries()[0].confirmProperty->isDisabled()
  Actual: false
Expected: true
1

```

Also failed (measured containing `ConfigTest.*` suite): `ConfigTest.ATensorSplitIsSavedAsAListOfNumbers`, `ConfigTest.NumericListBlurRejectsInvalidInput`, `ConfigTest.ListPropertyComposerConfirmsOrCancelsWholeValues`.

Containing-suite command:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step4-item_error-suite.json --shots /mm/task/shots/falsification
```

#### Mutation `line_normalization`

Exact break at `src/dashboard/panels/configPanel.cpp:1801`:

```cpp
line->newChild<RuntimeMultiline>()
// becomes
line->newChild<gweni::controls::TextBoxMultiline>()
```

Containing suite: 64 ran, 63 passed, 1 failed, 16.622s. Snapshot SHA256: `cd95b3de77782148cd17016b148877a138cc23048bd1cad456d778eb055a201b`.

Test: `ConfigTest.StringListWidgetsPreserveEachItemAndOrder`, `src/dashboard/tests/configTests.cpp:1677`.

Command (ran alone):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.StringListWidgetsPreserveEachItemAndOrder --gtest_output=json:/mm/task/logs/step4-line_normalization-StringListWidgetsPreserveEachItemAndOrder.json --shots /mm/task/shots/falsification
```

Failed with:

```text
/app/src/dashboard/tests/configTests.cpp:1687
Expected equality of these values:
  list->items[2].field->getText()
    Which is: "two\nlines\t"
  "two\r\nlines\t"
With diff:
@@ -1,2 +1,2 @@
-two
+two\r
 lines\t


```

Also failed (measured containing `ConfigTest.*` suite): none.

Containing-suite command:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.* --gtest_output=json:/mm/task/logs/step4-line_normalization-suite.json --shots /mm/task/shots/falsification
```

### Step 4 final restored verification

The remaining normalization experiment is now complete: the standalone test
failed at the CR/LF assertion, and its measured containing suite ran 64 tests,
63 passed, with only `StringListWidgetsPreserveEachItemAndOrder` failing.
Production source was restored byte-for-byte before the ordinary native build.
All four mutation snapshots match SHA256
`cd95b3de77782148cd17016b148877a138cc23048bd1cad456d778eb055a201b`.
No intentional break remains in source or the rebuilt native executable.

Final restored native C++17 build passed. The affected suite passed **73/73,
20.444s**, and the matched screenshot pair passed **2/2, 4.813s**:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests '--gtest_filter=ConfigTest.*:ConfigInitializationTest.*:EachAuxiliary/*:DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig:DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits' --gtest_output=json:/mm/task/logs/step4-final-affected.json --shots /mm/task/shots/step4-final
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RuntimeOptionsShot:DashboardTest.WritesAPngPerTab --shots /mm/task/shots/after-step4
```

Build/test logs use `/mm/task/logs/step4-final-native-build.log`,
`step4-final-affected.log`/`.json` and `step4-matched-shots.log`.
Every job acquired/released its own GPU lock. All 24 original fixture JSON files
still compare byte-for-byte with `/mm/task/baseline/fixtures`.

Matched Before/After are `/mm/task/shots/before` and
`/mm/task/shots/after-step4`, using the original fixtures, `/dashboard/config`,
1280x800 and `FixtureNow=1795392000`. `config.png` uses the top page scroll;
`runtime-options.png` uses the expanded startup/LoRA sections and Flash
Attention parent anchored 60px below the page-scroll origin. The latter's
SHA256 `32fa108de76bfafe9f4b580b9d8d38e5e9a723308cef98772c67d02c2ebb877d`
is identical to the already reviewed current-source runtime capture.
Report-only images remain outside the repository.

The full Config pair was also inspected locally and reviewed through the
`image-review` skill with foreground `mm codex-ask`, using both `config.png`
paths. Verdict **PASS**: Add property sits above the two saved overrides,
Remove override actions and labels are readable, and model/device/LoRA controls
remain visibly intact without overlap or unexpected clipping. Full response:
`/mm/task/logs/step4-full-config-image-review.txt`. The runner emitted missing
fallback-font warnings; these captures showed no rendering fault. Prior
multiline, seven-item numeric and narrow string-list visual PASS remains
applicable because production source has not changed.

### Step 4 final WASM lease checkpoint

The final WASM command remained queued from 21:53:18 UTC until 22:03:01 UTC
(about 9 minutes 43 seconds), behind task 1106/run 38274's inference lease
`8a265e27611d`. The build **never started**; its log is empty. At the announced
cutoff, this run sent `kill -TERM 9472` to its own queued `mm run` client.
The pipeline exited 143 with `mm: cancelled while waiting for gpu`; no own
pipeline/client process remains. No lock was bypassed. The worker still listed
the cancelled waiter immediately afterwards (already tracked in issue #1122),
and returned `worker: {}` without version/release.

Pending command:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/wasm --target dashboard_web -j 4
```

**Step 4 remains open and unticked solely for this current-source WASM build.**
The completed falsification, restored native tests and matched captures above
must not be rerun just to resume it. `/mm/task/finish-step4-wasm.sh` runs only
this remaining build and logs to `/mm/task/logs/step4-final-wasm-build.log`.
After inspecting a successful result, append the actual result, commit, tick
step 4 and end the run without overall completion. Steps 5 and 6 remain later
work. Production source and all original fixtures are unchanged in this run;
only this evidence document is retained. No deliberate source or native-binary
break remains.

### Step 4 final WASM verification completed

On 2026-12-20, the remaining current-source WASM check passed:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/wasm --target dashboard_web -j 4
```

The command acquired the GPU lease after 25 seconds, compiled
`web/main.cpp`, `dashboardApp.cpp` and `configPanel.cpp`, linked
`libdashboard_core.a`, and linked `app.js`; exit status was 0.
The complete build output is `/mm/task/logs/step4-final-wasm-build.log`.
Production source still has SHA256
`cd95b3de77782148cd17016b148877a138cc23048bd1cad456d778eb055a201b`;
the working tree was clean before this evidence-only update.
No implementation, fixtures, tests or captures changed, so the restored native
73/73 tests, matched 2/2 capture tests and image-review PASS above remain
applicable. No deliberate breaks remain. This supersedes the pending WASM
checkpoint: step 4 is complete; steps 5 and 6 remain open.


## Step 5: integration, asynchronous replies and documentation

This step keeps property operations in memory and hardens the existing Config
integration; it does not change the server schema or the separate API-format
contract (#908). Original JSON fixtures remain untouched. Commands run directly
inside the master-mind container; every build and headless run below uses its
own `mm run --lock gpu` lease.

### Test-first lifecycle regressions

The baseline native build succeeded with unchanged production from `3af4744`
(`configPanel.cpp` SHA256
`cd95b3de77782148cd17016b148877a138cc23048bd1cad456d778eb055a201b`).
`/mm/task/run-step5-baseline.sh` selected each of the four initial new tests
alone and then ran the containing suite with the dependent app retry check:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.<name> --gtest_output=json:/mm/task/logs/step5-baseline-<name>.json --shots /mm/task/shots/step5-baseline
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests '--gtest_filter=ConfigTest.*:DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig' --gtest_output=json:/mm/task/logs/step5-baseline-suite.json --shots /mm/task/shots/step5-baseline
```

Test: `ConfigTest.RebuiltPropertyComposerIgnoresDelayedInvalidEditorFeedback`

- Baseline: unchanged `configPanel.cpp:1970` pending-property validity callback
  assigns `pending->hasValue=valid` without checking form generation or entry
  identity. The test starts real keyboard entry, rebuilds on a hardware reply,
  then delivers a late commit from the old control before delayed deletion.
- Selected alone: exit 1, assertion `configTests.cpp:1954`, expected confirmed
  `n_gpu_layers` key present (`true`), actual absent (`false`). No compile,
  collection or fixture failure.
- Containing run: 69 tests, 67 passed, 2 failed (20.811s). Also failed:
  `ConfigTest.UnavailableCatalogDisablesAddingAndRetainsThePendingDraftUntilRetry`.
- Fix: all composer validity/submission/confirmation callbacks check generation,
  stable entry ID and the specific pending draft. Retired controls cannot change
  the validity of the new composer.

Test: `ConfigTest.UnavailableCatalogDisablesAddingAndRetainsThePendingDraftUntilRetry`

- Baseline: unchanged `configPanel.cpp:1909,2008` disables Add and shows catalog
  status only when `m_catalog.empty()`. A malformed reply after a successful one
  keeps the old nonempty metadata and incorrectly permits adding.
- Selected alone: exit 1, assertion `configTests.cpp:1965`, expected unavailable
  status label non-null, actual NULL. No fixture/compile failure.
- Same containing run: also failed only
  `ConfigTest.RebuiltPropertyComposerIgnoresDelayedInvalidEditorFeedback`.
- Fix: catalog readiness/error state gates both picker and confirmation even
  when old metadata is retained for existing editors. Pending values survive
  retry and successfully empty catalogs; the test verifies exact `12345` returns
  when metadata returns, with no config refetch or property write.

### Test-first save/load parity and interrupted drag

The following baselines include the two lifecycle fixes above but leave the
save path and gesture retirement unchanged. Snapshots
`/mm/task/step5-save-baseline-configPanel.cpp` and
`/mm/task/step5-drag-baseline-configPanel.cpp` have identical SHA256
`4696470247ed95074cffb073dfd20ecab5d28a6440f5fd150ecb44f20a2914cd`.
There were no deliberate source breaks in these baseline runs.

Test: `ConfigTest.HeldSaveUsesOneOverrideSnapshotWhileNewWidgetEditsStayInTheDraft`

- Baseline: `configPanel.cpp:914` calls `saveAll(...)` only after the asynchronous
  model-config reply, serializing the latest draft, while POST load uses the
  `StartupModel entry` copied at click time.
- Command: `bash /mm/task/run-step5-save-baseline.sh` builds natively, selects
  `--gtest_filter=ConfigTest.HeldSaveUsesOneOverrideSnapshotWhileNewWidgetEditsStayInTheDraft`
  alone, then selects
  `'--gtest_filter=ConfigTest.*:DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig'`.
  Each command has its own GPU lease; outputs are
  `/mm/task/logs/step5-save-baseline-{single,suite}.{log,json}`.
- Selected alone: exit 1, assertion `configTests.cpp:2093`, expected PUT
  `runtime_options={"flash_attn":true,"kv_cache_type_k":"q8_0"}` matching the
  selected-entry load snapshot, actual PUT
  `{"flash_attn":false,"kv_cache_type_k":"q8_0"}` after a real checkbox edit
  during the held API-format reply. POST load still carried true.
- Containing run: 70 tests, 69 passed, only this test failed (19.305s).
  Also failed: none.
- The initial harness assumed every held reply belonged to saving and saw an
  additional missing-POST assertion. That preliminary run is retained as
  `step5-save-baseline-initial-*`; the final baseline explicitly drains held
  auxiliary replies and has only the intended value mismatch. The preliminary
  missing-POST assertion is not claimed as falsification.
- Fix: build the config PUT from the selected entry's save-time snapshot and
  the other entries' current drafts. Removed entries are not resurrected, and
  removed save targets are not subsequently applied. Later edits remain in the
  selected entry's in-memory draft. Existing status/error handling remains.

Test: `ConfigTest.RuntimeEditorsFollowTheSurvivorAcrossRemovalAndHeldAuxiliaryReplies`

- The initial test passed unchanged production. Before implementing cancellation,
  it was extended to hold a real numeric drag across the hardware reply after
  removing the earlier startup entry with its actual Remove button.
- Baseline: `configPanel.cpp:1292` retires controls and increments generation
  without first cancelling their active numeric gesture. The old callback then
  cannot restore its pre-drag value on Escape.
- Command: `bash /mm/task/run-step5-drag-baseline.sh` builds natively, selects
  `--gtest_filter=ConfigTest.RuntimeEditorsFollowTheSurvivorAcrossRemovalAndHeldAuxiliaryReplies`
  alone, then runs the same containing filter as the save baseline.
  Full results: `/mm/task/logs/step5-drag-baseline-{single,suite}.{log,json}`.
- Selected alone: exit 1, assertion `configTests.cpp:2015`, expected surviving
  `reasoning_budget=12345` after Escape, actual `12385` (the uncommitted drag).
- Containing run: 70 tests, 68 passed (21.502s). Also failed:
  `ConfigTest.HeldSaveUsesOneOverrideSnapshotWhileNewWidgetEditsStayInTheDraft`,
  the already reproduced save-path mismatch; no unrelated failures.
- Fix: cancel active runtime numeric gestures, including list items and pending
  properties, while the previous form still owns its draft callbacks. Then
  retire the generation and controls. Subsequent keyboard edits on the survivor
  and held Vulkan/CUDA option replies preserve the exact values and stable ID.

All cited lines are from their respective failing runs (later test additions
move line numbers). These are assertion/value failures, not compilation,
collection or fixture errors. The other new roundtrip test and changed app
retry test require narrow mutation verification below; passing their initial
baselines is not claimed as falsification.

The exact expanded standalone baseline commands (each observed exit 1) are:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RebuiltPropertyComposerIgnoresDelayedInvalidEditorFeedback --gtest_output=json:/mm/task/logs/step5-baseline-RebuiltPropertyComposerIgnoresDelayedInvalidEditorFeedback.json --shots /mm/task/shots/step5-baseline
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.UnavailableCatalogDisablesAddingAndRetainsThePendingDraftUntilRetry --gtest_output=json:/mm/task/logs/step5-baseline-UnavailableCatalogDisablesAddingAndRetainsThePendingDraftUntilRetry.json --shots /mm/task/shots/step5-baseline
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.HeldSaveUsesOneOverrideSnapshotWhileNewWidgetEditsStayInTheDraft --gtest_output=json:/mm/task/logs/step5-save-baseline-single.json --shots /mm/task/shots/step5-baseline
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RuntimeEditorsFollowTheSurvivorAcrossRemovalAndHeldAuxiliaryReplies --gtest_output=json:/mm/task/logs/step5-drag-baseline-single.json --shots /mm/task/shots/step5-baseline
```

### Narrow mutations for the passing baselines and guard isolation

Test: `ConfigTest.ExplicitPropertyWidgetsSaveLoadAndReopenWithoutNormalizingUnknownValues`

- Exact break: `configPanel.cpp:481`, in `StartupModel::toJson`, insert before
  the locked flag serialization:

  ```cpp
  for(auto property=json["runtime_options"].begin(); property!=json["runtime_options"].end();)
  {
      if(property->is_object() && property->empty())
          property=json["runtime_options"].erase(property);
      else
          ++property;
  }
  ```

- Command: `bash /mm/task/run-step5-break.sh empty_objects`. The driver builds
  natively, then runs these separate GPU-locked commands:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.ExplicitPropertyWidgetsSaveLoadAndReopenWithoutNormalizingUnknownValues --gtest_output=json:/mm/task/logs/step5-empty_objects-single.json --shots /mm/task/shots/step5-falsification
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests '--gtest_filter=ConfigTest.*' --gtest_output=json:/mm/task/logs/step5-empty_objects-suite.json --shots /mm/task/shots/step5-falsification
  ```

- Failed alone: exit 1, `configTests.cpp:2071`, persisted explicit options were
  expected to include `"unknown":{}`, but actual JSON omitted it. Reopened
  draft/body comparisons also failed for this same missing key. All other
  values (false/zero/-1/default-equal/empty string/list, exact string items,
  nested unsupported values and the other startup entry) were unchanged.
- Containing suite: 69 ran, 68 passed, only this test failed (19.583s).
  Also failed: none.
- The shell driver was edited while its first invocation was running and
  exited 2 after both completed test commands, with a shell parsing error.
  This is not counted as a test failure. Its EXIT trap restored the exact
  pre-break source; independent `cmp`, SHA256 and working/staged diff checks
  confirmed restoration. Test JSON shows the intended assertion failures and
  successful collection/execution, not a shell/fixture/compile failure.

Test: `ConfigTest.RebuiltPropertyComposerIgnoresDelayedInvalidEditorFeedback`
(additional isolation after proactive gesture cancellation was implemented)

- The test now explicitly reopens the retired number before its late invalid
  commit, ensuring that proactive cancellation alone cannot make this test pass.
- Exact break: `configPanel.cpp:2014`, remove only the `if(!active()) return;`
  guard inside the pending-property **validity** callback, leaving submission
  and confirmation guards intact.
- Command: `bash /mm/task/run-step5-break.sh composer_validity`. Exact runs:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RebuiltPropertyComposerIgnoresDelayedInvalidEditorFeedback --gtest_output=json:/mm/task/logs/step5-composer_validity-single.json --shots /mm/task/shots/step5-falsification
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests '--gtest_filter=ConfigTest.*' --gtest_output=json:/mm/task/logs/step5-composer_validity-suite.json --shots /mm/task/shots/step5-falsification
  ```

- Failed alone: exit 1, `configTests.cpp:1956`, expected confirmed
  `n_gpu_layers` key present (true), actual absent (false).
- Containing suite: 69 ran, 68 passed, only this test failed (20.340s).
  Also failed: none.
- Both mutation sources restored byte-for-byte to SHA256
  `dc431f8956cb3b386ac67b0ab9076458c41ec3f34408412b73dd145ea03c4d05`;
  snapshots/recipes are `/mm/task/step5-pre-break-<mode>.cpp` and
  `/mm/task/step5-break-<mode>.txt`. After restoration, diffs were inspected
  before any further production changes. No deliberate mutation was retained.

Test: `DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig`

- This existing app test now clicks the real configured Flash Attention checkbox
  and verifies its explicit false value and checkbox state survive auxiliary
  option failure/retry, in addition to its context/config-fetch assertions.
- Exact break: `configPanel.cpp:783`, insert this normalization at the start of
  `ConfigPanel::updateOptions`:

  ```cpp
  for(StartupModel &entry:m_models)
  {
      if(entry.runtimeOptions.contains("flash_attn"))
          entry.runtimeOptions["flash_attn"]=true;
  }
  ```

- Command: `bash /mm/task/run-step5-break.sh options_default`. Separate runs:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig --gtest_output=json:/mm/task/logs/step5-options_default-single.json --shots /mm/task/shots/step5-falsification
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests '--gtest_filter=DashboardTest.*' --gtest_output=json:/mm/task/logs/step5-options_default-suite.json --shots /mm/task/shots/step5-falsification
  ```

- Failed alone: exit 1, `appTests.cpp:170-171`, expected runtime JSON
  `{"flash_attn":false,"kv_cache_type_k":"q8_0"}` and unchecked control,
  actual `{"flash_attn":true,"kv_cache_type_k":"q8_0"}` and checked control.
- Containing suite: 52 ran, 51 passed, only this test failed (78.080s).
  Also failed: none. It acquired the GPU after 131 seconds behind task 1106's
  repository tests; the worker supplied no version/release (`worker: {}`).
- Exact source restoration verified with `cmp` and SHA256
  `9b2b9795e10c30933965502651aa34130744e92c3be624738e81f112deb86777`,
  plus working/staged diff inspection. The native binary still contained the
  deliberate mutation until the next build; source did not.

Test: `ConfigTest.RuntimeEditorsFollowTheSurvivorAcrossRemovalAndHeldAuxiliaryReplies`
(additional isolated empty-catalog cancellation coverage)

- This test additionally drags the surviving entry's budget, delivers a
  successfully empty catalog, then presses Escape and restores usable metadata.
  Cancellation must run before replacing the old validation metadata, as well
  as before retiring controls. This avoids rejecting restoration of the old
  value merely because its catalog entry just disappeared.
- Exact break: `configPanel.cpp:702`, remove only the initial
  `cancelRuntimeEdits();` from `ConfigPanel::updateCatalog`, retaining the
  cancellation in `renderModels` and all identity/generation guards.
- Command: `bash /mm/task/run-step5-break.sh catalog_cancel`. Exact runs:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RuntimeEditorsFollowTheSurvivorAcrossRemovalAndHeldAuxiliaryReplies --gtest_output=json:/mm/task/logs/step5-catalog_cancel-single.json --shots /mm/task/shots/step5-falsification
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests '--gtest_filter=ConfigTest.*' --gtest_output=json:/mm/task/logs/step5-catalog_cancel-suite.json --shots /mm/task/shots/step5-falsification
  ```

- Failed alone: exit 1, `configTests.cpp:2040,2042,2053`, expected draft and
  reopened control budget `23457`, actual `23497` (the cancelled drag value).
- Containing suite: 69 ran, 68 passed, only this test failed (20.196s).
  Also failed: none. Hardware cancellation, saved properties and the other
  integration checks passed under this narrow break.
- Source restored byte-for-byte (`cmp`, SHA256), including comparison with the
  independently retained `options_default` pre-break snapshot. Both have SHA256
  `9b2b9795e10c30933965502651aa34130744e92c3be624738e81f112deb86777`.
  Working/staged diffs were inspected. No deliberate source changes remain.

All five new Config tests and the one changed Dashboard app test have observed
assertion/value failures alone and measured containing-suite runs. There are no
falsification exemptions or silently unverified tests in this step. Full logs,
JSON results, precise break text and pre-break snapshots remain outside git in
`/mm/task`; replayable recipes and actual expected/actual values are recorded
above. Report-only screenshots are also outside the repository.

### Restored step 5 checks and visual evidence

After every deliberate source mutation was removed, the final verification
script `/mm/task/run-step5-final.sh` first compared production with the exact
pre-`catalog_cancel` snapshot, then ran:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests '--gtest_filter=ConfigTest.*:ConfigInitializationTest.*:EachAuxiliary/*:DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig:DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits' --gtest_output=json:/mm/task/logs/step5-final-affected.json --shots /mm/task/shots/step5-final
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/wasm --target dashboard_web -j 4
```

All commands exited 0. Native C++17 compilation/link passed; affected fixture
checks passed **78/78** (21.792s), including the final independent stale-feedback
replay and empty-catalog cancellation assertions. WASM compiled `web/main.cpp`,
`app/dashboardApp.cpp` and `panels/configPanel.cpp`, linked the core library and
`app.js`. Actual output is in `/mm/task/logs/step5-final-{native-build,affected,wasm-build}.log`.
Final production SHA256 remains
`9b2b9795e10c30933965502651aa34130744e92c3be624738e81f112deb86777`.
Working/staged diffs and `git diff --check` were inspected; no deliberate source
break remains, and the native/WASM outputs now both use restored production.
All **24** original fixture JSON files were compared byte-for-byte with
`73c8fbb^` (the pre-implementation version); none changed.

The new metadata-error capture is
`/mm/task/shots/step5-final/catalog-unavailable-retained.png`:

- Route `/dashboard/config`, 1280x800, `DashboardTest::FixtureNow=1795392000`.
- Original fixture inputs, with the inline test first selecting pending
  `reasoning_budget=12345`, then supplying `{}` as a malformed catalog reply
  after usable metadata had loaded. Both startup/LoRA forms remain expanded.
- Existing page scroll, `reveal(first.runtimeNote)` anchor: the unavailable note
  is placed 80px below the scroll origin using the fixture helper's normal
  offset calculation. No nested scrolling was introduced.
- Expected visual change: the unavailable message appears while saved rows and
  the pending candidate stay visible; Add property and Add override are disabled.
- Inspected locally with `view_image`. Foreground `mm codex-ask` under the
  `image-review` skill exited 0 with **PASS**: readable red status, visible saved
  rows/removal actions and exact pending value, disabled Add controls and usable
  Cancel, no right-edge action clipping. Full review text:
  `/mm/task/logs/step5-image-review.txt`.
- PNG SHA256 `c2c9b446d154f4b5f148ae5ad63582a9e2a3dd5e91ac30eb361fe23bc60d0b98`;
  it matches the earlier locally inspected step-5 verification capture exactly.
  Report-only images remain outside git and are attached to the task.

Step 5 is complete. Step 6 still owns the full dashboard binary, required
`./build.sh` and `arbiterai_tests`, the final matched original-fixture Before/After
captures and completion report. No full-task completion or repository-wide test
pass is claimed by this step.

## Step 6: final repository verification and evidence audit

Final production revision: `3e424f7`. This step changes only this evidence
document; no production code, test behavior or fixture input changes.

### Restoration and per-test audit

- `configPanel.cpp` is byte-identical to the independent pre-`catalog_cancel`
  snapshot retained from step 5 (`cmp` passed). SHA256 remains
  `9b2b9795e10c30933965502651aa34130744e92c3be624738e81f112deb86777`.
- All **24 original fixture JSON files** remain byte-identical to `73c8fbb^`,
  before implementation. The machine-readable final audit, including each
  fixture's SHA256, is `/mm/task/logs/step6-restoration-audit.json`.
- Audited the original-to-final Config test diff against the records above:
  every added/changed behavioral test has a selected-alone assertion/value
  failure, exact baseline or narrow break, measured containing-suite result
  and restoration record. This includes the unchanged-body
  `EveryCatalogOptionEditReachesBothSavePaths`, whose editor helper migrated,
  and the changed app auxiliary-retry test.
- The two artifact-only selectors, `ConfigTest.RuntimeOptionsShot` and
  `ConfigTest.RuntimeOptionsAfterSamplingShot`, retain the explicit exemptions
  recorded in steps 3/4: they produce images without behavioral assertions.
  Their pixels are inspected and independently reviewed. No other exemption
  is needed, and step 6 adds no tests.
- The three old preset/default selectors were replaced by the recorded exact
  integer/arbitrary-value/removal selectors; their behavior coverage was
  retained. No deliberate source or native/WASM binary mutation remains.
- Working/staged diffs and `git diff --check` were inspected before the final
  evidence commit. Report-only images/logs remain outside Git.

### Required final commands

Commands run directly inside the master-mind container, with a separate GPU
lease for each build/test command. Both native and WASM Ninja files specify
`-std=gnu++17`.

```sh
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_output=json:/mm/task/logs/step6-dashboard-full.json --shots /mm/task/shots/step6-full
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=json:/mm/task/logs/step6-core-full.json
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RuntimeOptionsShot:DashboardTest.WritesAPngPerTab --gtest_output=json:/mm/task/logs/step6-matched.json --shots /mm/task/shots/after-final
```

`./build.sh` exited **0**, completing all 51 steps: native dashboard target,
WASM dashboard assets, embedding, library/server/CLI linkage and the repository
test binary. The final source was already compiled and linked for both dashboard
targets in step 5; no intervening production changes invalidate those checks.
Cached third-party assembly emitted its existing GNU-stack linker warning;
linkage succeeded.

The full dashboard binary exited **0**: **206/206 tests passed**, 16 suites,
152.626 seconds. This includes all 69 Config tests, initialization/auxiliary
retry cases and the app/viewport suites. Full stdout and JSON:
`/mm/task/logs/step6-dashboard-full.{log,json}`.
`/mm/task/run-step6-verification.sh` runs the final test/capture commands with
`pipefail`, retains stdout logs and rechecks the restored source afterward.

The renderer logs missing optional `resources-lazy/Noto*` fallback fonts when
the raw CR/tab string fixtures are rendered. Registered separately as
**issue #1137**, without expanding this task or changing resource packaging.
Exact-string/content assertions pass; the narrow screenshot shows fallback
boxes for those control characters. This limitation is included in the image
review and final report.

### Final edge-case visual checks

The full dashboard run recaptured the useful edge cases under
`/mm/task/shots/step6-full`. All use `/dashboard/config`, fixed
`FixtureNow=1795392000`, the original fixtures plus the named tests' inline
overrides/catalog additions, expanded startup/LoRA forms and the existing
page scroll. Wide views are 1280×800; the string-list narrow view is 960×800.
The original fixtures are not rewritten.

| PNG | Inputs and view |
| --- | --- |
| `runtime-empty.png` | Unsupported-property test's empty second entry; empty-state note revealed using the fixture helper |
| `runtime-add-picker.png` | Add/filter/cancel test's registered fixture addition; first Add property control revealed, picker open and filtered by `sampling` |
| `runtime-multiline.png` | Multiline keyboard test's inline `chat_template`; focused editor revealed 80px below the page-scroll origin |
| `runtime-numeric-list.png` | Numeric-list widget test after editing, reordering and adding an item: `[0,1,2,3,4,6.125,0]`; first numeric item revealed at the same 80px anchor |
| `runtime-string-list-narrow.png` | String-list widget test after exact keyboard edits, reorder and append: empty/exact multiline/CR-LF-tab/empty items; first item revealed at 80px after resizing to 960×800 |

Inspected each image locally with `view_image`. The `image-review` skill's
foreground consultation reviewed all five together, exited **0** and returned
**PASS**: empty state/Add control visible, qualified search labels readable,
both template lines visible, all seven numeric items/actions fit, narrow ordered
multiline fields/actions usable. It found no unintended overlap, clipped
actions, accidental nested scrolling, black/loading frames or required layout
fix. Raw CR/tab fallback boxes were explicitly disclosed as issue #1137.
Review stdout is `/mm/task/logs/step6-edge-image-review.txt`.

The empty/picker and multiline/narrow views are attached to final-run task
comments in pairs. The unavailable-catalog view is byte-identical to the
already inspected/reviewed step-5 capture, SHA256
`c2c9b446d154f4b5f148ae5ad63582a9e2a3dd5e91ac30eb361fe23bc60d0b98`.
It preserves pending `12345` and saved rows while disabling Add controls.

### Final core results and matched Before/After

`arbiterai_tests` exited **0**: **1,000 passed, 276 skipped, 0 failed** out of
1,276 tests in 178 suites (141.757 seconds). Skips are the existing opt-in
live-server/network/model/integration cases; this task started no live server
and downloaded no model for inference. Full stdout/JSON and each skip reason
are `/mm/task/logs/step6-core-full.{log,json}`.

The final matched capture command exited **0**, **2/2 passed** (4.628 seconds).
`/mm/task/run-step6-verification.sh` finished with exit 0, including its final
exact source comparison and working/staged whitespace checks.

Original Before images are preserved under `/mm/task/shots/before`. Final After
images are under `/mm/task/shots/after-final`. Both pairs use the original
unchanged fixtures, headless EGL/llvmpipe, 1280×800, fixed
`FixtureNow=1795392000`, `/dashboard/config`, expanded startup/LoRA forms and no
open popup. The exact route/frame/tab setup is the original step-1 harness:

- Runtime pair: first Flash Attention row parent anchored 60px below the page
  scroll origin, then four frames; only the control lookup changed.
- Page-top pair: original twelve 120-frame statistics polls followed by the
  Overview/Storage/Config tab selections, two frames after each, offset 0.

All four PNGs were inspected locally. Foreground `mm codex-ask` under the
`image-review` skill reviewed Before/After runtime then Before/After page top,
exited **0** and returned **PASS**, with no concrete fix required:

> The exhaustive Default rows are gone. Add property appears above the explicit
> Flash Attention and KV Cache (K) overrides, each with Remove override.

The review also confirmed the second entry retains `reasoning_budget=4096`,
VRAM/Updates are reachable sooner, the unrelated model/context/device/API-format/
expanded LoRA controls remain present, and no unintended overlap, clipping,
missing controls, black/loading/error frames are visible. Static image review
does not prove interactions; those are covered by the widget tests.
Full review text: `/mm/task/logs/step6-matched-image-review.txt`.

| Capture | PNG SHA256 |
| --- | --- |
| Before `runtime-options.png` | `c9c1c7d5362333c045deb4460c636e43ec6db03bc25912ee232449d7d0b85762` |
| After `runtime-options.png` | `32fa108de76bfafe9f4b580b9d8d38e5e9a723308cef98772c67d02c2ebb877d` |
| Before `config.png` | `c3aa1b5b3095ce5bd51237faa1b7a7c0262594267d7644e491c5e81b9f36e07e` |
| After `config.png` | `b958877457d2e619d349b8b00d22092591994c803c25061380408094bcd7edc9` |

Each PNG is 1280×800 and under 105 KB. The page-top Before/After pair is attached
to a final task comment; the runtime Before then After pair accompanies the
completion report. No report-only screenshots are committed.

All six implementation steps are verified. The required native/WASM builds,
affected and full dashboard suites, repository build and core suite pass with
the opt-in skips disclosed above. All deliberate breaks were restored. No
product decision or implementation work remains open for task #1134; optional
fallback-font packaging is tracked independently as issue #1137.

## Review corrections — step 7

The independent review of `e1561c0` requested two fixes: numeric cancellation
could resurrect a removed override, and literal dotted saved keys could hide a
nested editor from the cancellation traversal. The records below supersede the
previous statement that no implementation work remained. No optional review
work or issue #1137 changes were included.

The Remove override callback now cancels the existing numeric editors before
erasing the exact key. Scalar and list cancellations therefore finish while the
old JSON still exists. Row/string/enum handle maps now escape literal dots and
backslashes in each group/key component before joining them with a dot:
`sampling.temperature` identifies the nested property, while
`sampling\.temperature` identifies the literal top-level key. Display labels and
saved JSON are unchanged. Both rows remain tracked, so hardware/catalog rebuilds
can cancel every numeric editor. Header comments document this internal lookup
format.

### Test-first falsification on unchanged production

All three new tests use actual headless mouse/keyboard events. Tests were added
before production edits, and all standalone runs and the complete Config suite
used production `e1561c0`, retained byte-for-byte at
`/mm/task/review-fix-baseline-configPanel.cpp`. No intentional production mutation
was needed. Existing 69 Config tests were left unchanged.

The baseline native build command was:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
```

It compiled/linked successfully. An earlier command selecting `dashboard_tests`
in the outer `build/linux_x64_debug` directory returned “unknown target”; this
was corrected to the native directory before any tests ran, and is not counted
as falsification evidence.

Each standalone command below exited 1 on the stated assertions. Their common
containing-suite command also exited 1: **72 ran, 69 passed, exactly these three
new tests failed** (22.072 seconds).

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests '--gtest_filter=ConfigTest.*' --gtest_output=json:/mm/task/logs/review-fix-baseline-suite.json --shots /mm/task/shots/review-fix-before
```

1. **`ConfigTest.RemovingAnOverrideWithInvalidNumericInputDoesNotRestoreIt`**
   (`src/dashboard/tests/configTests.cpp:1516`).
   - Break/baseline: unchanged `e1561c0`, `configPanel.cpp:1891–1892` erased
     `reasoning_budget` before `renderModels` cancelled its invalid numeric edit
     through `cancelRuntimeEdits` (`:1307–1330`, numeric Cancel callback `:1834`).
   - Command:
     `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RemovingAnOverrideWithInvalidNumericInputDoesNotRestoreIt --gtest_output=json:/mm/task/logs/review-fix-baseline-RemovingAnOverrideWithInvalidNumericInputDoesNotRestoreIt.json --shots /mm/task/shots/review-fix-before`
   - Failed assertions at `configTests.cpp:1532–1533`: expected
     `runtimeOptions.contains("reasoning_budget")==false`, actual `true`;
     expected row count `0`, actual `1`. This follows Return/type `invalid`/
     Return and clicking the visible Remove override button, with the numeric
     edit still invalid. The sibling startup entry and no-write assertions pass.
   - Also failed in measured containing suite: the list-removal and dotted-key
     tests below; no existing test failed.

2. **`ConfigTest.RemovingAnOverrideWithInvalidNumericListInputDoesNotRestoreIt`**
   (`src/dashboard/tests/configTests.cpp:1540`).
   - Break/baseline: unchanged `e1561c0`, the same Remove callback
     (`configPanel.cpp:1891–1892`) erased `tensor_split` before cancelling its
     invalid numeric item through the recursive cancellation traversal.
   - Command:
     `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RemovingAnOverrideWithInvalidNumericListInputDoesNotRestoreIt --gtest_output=json:/mm/task/logs/review-fix-baseline-RemovingAnOverrideWithInvalidNumericListInputDoesNotRestoreIt.json --shots /mm/task/shots/review-fix-before`
   - Failed assertions at `configTests.cpp:1561–1565`: expected runtime JSON
     `{"flash_attn":true,"kv_cache_type_k":"q8_0"}`, actual additionally contained
     `"tensor_split":[0.75,0.25]`; expected row count `0`, actual `1`. Selecting
     the removed property also found no confirmation control because it was
     still considered set. This is an assertion failure after the list widget
     input and removal events, not a fixture/compilation failure.
   - Also failed in measured containing suite: scalar-removal and dotted-key
     tests; no existing test failed.

3. **`ConfigTest.DottedUnsupportedKeysKeepNestedDragCancellationAcrossHeldRefreshes`**
   (`src/dashboard/tests/configTests.cpp:1572`).
   - Break/baseline: unchanged `e1561c0`, `configPanel.cpp:1875/:1921` used the
     same `sampling.temperature` handle-map key for both the nested numeric
     property and unsupported literal top-level key; the latter overwrote the
     former before cancellation enumerated `runtimeRows` at `:1326`.
   - Command:
     `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.DottedUnsupportedKeysKeepNestedDragCancellationAcrossHeldRefreshes --gtest_output=json:/mm/task/logs/review-fix-baseline-DottedUnsupportedKeysKeepNestedDragCancellationAcrossHeldRefreshes.json --shots /mm/task/shots/review-fix-before`
   - Failed assertions at `configTests.cpp:1614–1616`: expected exact JSON
     `{"sampling":{"temperature":0.5},"sampling.temperature":"opaque saved top-level key"}`;
     actual nested temperature `4.5` after a held hardware reply and `8.5`
     after catalog replacement during successive mouse drags/Escape; expected
     two tracked rows, actual one. After removing the unsupported literal key,
     `:1629/:1636` still observed `8.5`, expected `0.5`. The opaque string,
     sibling entry and no-write assertions pass.
   - Also failed in measured containing suite: scalar- and list-removal tests;
     no existing test failed.

Full stdout/Google Test JSON for each command and the containing suite are
`/mm/task/logs/review-fix-baseline-*.{log,json}`. The replay driver is
`/mm/task/run-review-fix-baseline.sh`. Since this is a test-first baseline rather
than a temporary mutation, there is no deliberate break to restore. The only
production differences from the baseline snapshot are the reviewed fixes;
working/staged diffs and whitespace checks are inspected before committing.

### Restored verification and visual inspection

After the two production fixes, the native C++17 target rebuilt successfully.
The affected run exited **0**, **81/81 passed** (23.455 seconds):

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests '--gtest_filter=ConfigTest.*:ConfigInitializationTest.*:EachAuxiliary/*:DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig:DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits' --gtest_output=json:/mm/task/logs/review-fix-affected.json --shots /mm/task/shots/review-fix-after
mm run --lock gpu -- ./build.sh
```

The required repository build exited **0**, including compilation/link of the
native and WASM dashboards, embedded assets, server and core test binary.
Build stdout is `/mm/task/logs/review-fix-build.log`; affected stdout/JSON are
`/mm/task/logs/review-fix-affected.{log,json}`. Existing external assembler
GNU-stack linker warnings and fallback-font diagnostics remain unrelated to
these fixes; #1137 already tracks the optional native-font packaging issue.

All **24 original JSON fixtures** compare byte-for-byte with `73c8fbb^`.
The baseline production snapshot compares byte-for-byte with `e1561c0`, SHA256
`9b2b9795e10c30933965502651aa34130744e92c3be624738e81f112deb86777`.
Current fixed production SHA256 is
`d6f7f237f22bff496817cc9f6ffe7d0f2a8fe062582ebedab564b65e2b899825`.
No deliberate production mutation was made in this run.

Locally inspected the original matched Before runtime image, current matched
After runtime image and both new removal-result images. Foreground
`mm codex-ask` under the `image-review` skill inspected these four images and
exited **0**, **PASS**, with no required fix:

> After removal, the row disappears and the empty-overrides message appears.

It found no overlapping text/actions, unintended clipping, missing controls,
or black/loading frames. Full verdict:
`/mm/task/logs/review-fix-image-review.txt`. The removal-result Before then After
are attached to the task comment for this run. That pair uses original fixtures,
`/dashboard/config`, 1280×800, `FixtureNow=1795392000`, expanded forms and the
same keyboard/mouse sequence: enter invalid text in model2 Reasoning Budget,
click Remove override, then reveal Add property. The corrected shorter content
changes the final clamped page offset by 20px; the row is absent and the empty
message is readable. Static images do not prove persistence or cancellation;
those assertions use the real-widget tests above.

The current matched After runtime capture is byte-identical to the previous
step-6 After image, SHA256
`32fa108de76bfafe9f4b580b9d8d38e5e9a723308cef98772c67d02c2ebb877d`.
No report-only PNGs are in the working tree or commit.

### Final review-fix repository checks

The final verification driver `/mm/task/run-review-fix-final.sh` exited **0**.
It takes a separate lock for each job; actual commands/results:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_output=json:/mm/task/logs/review-fix-dashboard-full.json --shots /mm/task/shots/review-fix-full
# 209/209 passed, 0 failed, 148.153 seconds.
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=json:/mm/task/logs/review-fix-core-full.json
# 1,000 passed, 276 existing opt-in skips, 0 failed; 1,276 tests/178 suites, 139.135 seconds.
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=ConfigTest.RuntimeOptionsShot:DashboardTest.WritesAPngPerTab --gtest_output=json:/mm/task/logs/review-fix-matched.json --shots /mm/task/shots/after-review-final
# 2/2 passed, 0 failed, 4.548 seconds.
```

Full stdout/JSON are `/mm/task/logs/review-fix-{dashboard-full,core-full,matched}.{log,json}`.
Core skips remain opt-in live-server/network/model/integration/benchmark checks;
no benchmark or production server was started for this task. All three commands
completed successfully from the same fixed production source used for the
81-test affected run.

Final `runtime-options.png` and `config.png` under
`/mm/task/shots/after-review-final` were inspected locally and compare
byte-for-byte with the step-6 reviewed captures. Their SHA256 values remain
`32fa108de76bfafe9f4b580b9d8d38e5e9a723308cef98772c67d02c2ebb877d`
and `b958877457d2e619d349b8b00d22092591994c803c25061380408094bcd7edc9`,
respectively. The final runtime image also compares byte-for-byte with the
current-run `image-review` input. Original Before images, original fixtures,
1280×800 viewport, fixed clock, route, expansion state and scroll anchors are
unchanged from the matched settings above. Before then final After accompany
the completion report; the additional reviewed removal pair is in the task
comment. Report-only images remain outside the repository.

The baseline snapshot still exactly matches `e1561c0`; the current production
checksum still matches the fixed source recorded above. Working/staged diffs
and whitespace checks were inspected: only the two lifecycle/identity fixes,
three test-first regressions, header comments and this evidence update are
included. No deliberate test break or test artifact remains. Both required
review findings are addressed; optional #1137 remains independently tracked.
