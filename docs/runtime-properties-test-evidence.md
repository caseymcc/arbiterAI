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
