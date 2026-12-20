# Overview responsive dashboard evidence

Task #1127 is split into baseline, dependency update, layout, and final validation.
This record starts with the baseline; it does not claim the responsive layout is
implemented.

## Baseline and capture recipe

Production baseline: `8dd2335d512e881ebe731bf4383d76c7e9ec8a21`.
The Overview production code and gweni overlay are unchanged during baseline
capture. Gweni remains at `9b52b0d64005d761b28adcabf7e52654140796b1`,
port-version 1. Harness sizing support is in `7bbdbad`.

`Viewports/OverviewViewportTest.InitialSizeAndPopulatedEvidence/Width{640,900,1280,1920}`
uses the existing dashboard JSON fixtures, `FixtureNow=1795392000`, scale 1,
surfaceless EGL/llvmpipe, and an 800-logical-unit height. `start()` draws two
frames. Twelve successive 120-frame polls set prompt speed to
`600+40*(poll%5)` and generation speed to `30+3*(poll%4)`, for `poll=0..11`.
Both chart series then contain 13 points.

The top image is captured at frame 1442, offset 0. The middle image follows two
more frames at offset 660. The bottom image follows `scrollToBottom()` and two
more frames. Repeat the same selector and recipe with `--shots .../after`
for matched final evidence. Reporting screenshots and raw test logs live under
`$MM_TASK_DIR`, outside git.

Use the top and fixed-offset middle images for strictly matched before/after
pairs. Bottom captures prove end-of-content reachability; their numeric offsets
will change if the responsive content grows, so they are additional evidence
rather than a comparison at an identical numeric scroll position.

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug --target dashboard_native -j 6
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='Viewports/OverviewViewportTest.InitialSizeAndPopulatedEvidence/*' \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/baseline-captures.xml" \
  --shots "$MM_TASK_DIR/shots/before"
```

`ARBITERAI_WEB_DASHBOARD=ON` and `BUILD_TESTING=ON` were confirmed in the outer
CMake cache. Both dashboard external projects build `src/dashboard` with its
overlay: native targets x64-linux; web targets wasm32-emscripten and uses the
emsdk chainload toolchain.

## Inspected baseline APIs

- `HeadlessOptions::size` chooses initial logical size. The baseline Headless
  has no resize API; resize the existing device target, renderer view rectangle
  and canvas, then draw frames. Its PNG helper caches the initial target size,
  so the harness reads the renderer's current view rectangle instead.
- `ScrollControl::getViewport()` gives its arranged content area after padding,
  visible bars and inner-panel margins. Scroll offsets use logical units,
  remain unchanged while valid, and clamp to the current range. Edge scrolling
  resolves in the next layout pass.
- `Base` offers dimension-specific measure/arrange methods, owner placement and
  `placeChild`. Recheck these APIs against the selected upstream revision
  before implementing the layout.
- `Flow` provides equal-width columns without per-card spanning. Overview
  needs a local layout to give a wrapped chart a full row.
- `addCard` adds 12-unit right and bottom margins; `fixWidth` sets horizontal
  fixed sizing. The baseline top row is 150 units high, with two 360-unit
  statistics cards and a center-docked chart. Its legend is a single label.
  Content height is hard-coded. Root padding is `(12,8,12,8)` and tab-page
  padding is `(8,8,8,8)`. Breakpoints must use the arranged Overview viewport,
  not these outer values guessed from the window width.

## Observed baseline, 2026-12-20 UTC

The native dashboard build passed. All four populated capture cases passed and
produced top/middle/bottom PNGs in `$MM_TASK_DIR/shots/before`. Each has a vertical
scroll range of 766 units. The actual arranged geometry immediately after
`start()` was:

| Canvas width | Overview viewport width | Performance width | Memory width | Chart card width | All top cards' y |
| --- | --- | --- | --- | --- | --- |
| 640 | 566 | 360 | 360 | -190 | 65 |
| 900 | 826 | 360 | 360 | 70 | 65 |
| 1280 | 1206 | 360 | 360 | 450 | 65 |
| 1920 | 1846 | 360 | 360 | 1090 | 65 |

These are observations of the baseline, not chosen responsive breakpoints.

The `image-review` consultation inspected all four populated top views and the
900-wide bottom view. It confirmed the correct populated Overview tab. At 640,
memory values are clipped and the chart is absent. At 900, the roughly 70-pixel
chart truncates its title and legend and leaves almost no plotting space. At
1280 and 1920, title, axes, legend and traces are readable. The bottom view shows
LoRA adapters, active requests/download progress and recent inferences. Separate
GPU-row label/control overlap at 640 was filed as issue #1129; it is outside this
task's scope.

The complete before set and manifest are preserved as the evidence reference
`task1127-overview-before` (`mm ref get task1127-overview-before` on another
host). Fixed-offset middle captures are available at all four widths.

### Missing reflow specification

The disabled specification remains explicitly runnable during the baseline
stage. Enable it normally when implementing reflow.

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/*' \
  --gtest_also_run_disabled_tests --shots "$MM_TASK_DIR/shots/baseline-tests"
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='OverviewTest.*:Viewports/OverviewViewportTest.*' \
  --gtest_also_run_disabled_tests --shots "$MM_TASK_DIR/shots/baseline-tests"
```

- Test: `Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/Width640`.
  Break: unchanged production baseline
  `8dd2335d512e881ebe731bf4383d76c7e9ec8a21`.
  Observed assertion failures: chart width must be positive, actual -190;
  memory must be below Performance and chart below memory, actual y=65 for all;
  each statistics card plus right margin must span the viewport, actual
  372 versus 566; chart x must match Performance, actual 775 versus 31;
  chart plus margin must span the viewport, actual -178 versus 566.
  The containing suite also failed only the Width900 specification.
- Test: `Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/Width900`.
  Break: the same unchanged baseline. Observed assertion failures: chart must
  move below memory, actual y=65 for both; chart x must match Performance,
  actual 775 versus 31; chart plus margin must span the viewport, actual
  82 versus 826. The containing suite also failed only the Width640
  specification.

The containing run executed 32 tests: 30 passed, these two failed. The eight new
active cases passed, including all repeated resize/offset/data checks. Raw
outputs are `baseline-reflow.{log,xml}` and
`baseline-overview-suite.{log,xml}` under `$MM_TASK_DIR/evidence`.

The resize cases start at each representative width, populate the same 13-point
chart, set offset 200, and resize the existing scene through
`1920x800 → 640x800 → 900x800 → 1280x800 → 640x800 → initialWidth x600 →
initialWidth x800`. They check canvas/renderer dimensions, the corresponding
change in arranged Overview viewport width, unchanged offset 200, chart
identity, both series' counts and the oldest prompt sample. Another 120 frames
with prompt 901 and generation 56 must leave the same chart with 14 points in
both series and those new values at the end.

### Individual narrow specification replay

Individual baseline reflow falsification, repeated after restoring both mutations. Production remains 8dd2335d512e881ebe731bf4383d76c7e9ec8a21; the original gweni pin is unchanged.

test: `Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/Width640`
break: unchanged production baseline `8dd2335d512e881ebe731bf4383d76c7e9ec8a21`.
command:
```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/Width640' --gtest_also_run_disabled_tests --gtest_output=xml:"$MM_TASK_DIR/evidence/baseline-reflow-640.xml" --shots "$MM_TASK_DIR/shots/baseline-tests"
```
failed with: chart width expected positive, actual -190; memory and chart expected later rows, actual y=65 for all three; statistics width plus margin expected viewport 566, actual 372; chart x expected 31, actual 775; chart width plus margin expected 566, actual -178.
also failed: in the containing 32-test Overview run, only the Width900 reflow specification. All original 20, active viewport 8 and wide reflow 2 passed. Containing command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='OverviewTest.*:Viewports/OverviewViewportTest.*' --gtest_also_run_disabled_tests --gtest_output=xml:$MM_TASK_DIR/evidence/baseline-overview-suite.xml --shots $MM_TASK_DIR/shots/baseline-tests`.

test: `Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/Width900`
break: unchanged production baseline `8dd2335d512e881ebe731bf4383d76c7e9ec8a21`.
command:
```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/Width900' --gtest_also_run_disabled_tests --gtest_output=xml:"$MM_TASK_DIR/evidence/baseline-reflow-900.xml" --shots "$MM_TASK_DIR/shots/baseline-tests"
```
failed with: chart expected below memory, actual y=65 for both; chart x expected 31, actual 775; chart width plus margin expected viewport 826, actual 82.
also failed: in the containing 32-test Overview run, only the Width640 reflow specification. All original 20, active viewport 8 and wide reflow 2 passed. Containing command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='OverviewTest.*:Viewports/OverviewViewportTest.*' --gtest_also_run_disabled_tests --gtest_output=xml:$MM_TASK_DIR/evidence/baseline-overview-suite.xml --shots $MM_TASK_DIR/shots/baseline-tests`.


### Falsifying the new active cases

The narrow production mutation was `src/dashboard/panels/overviewPanel.cpp:351`,
changing `i<m_generationHistory.size()` to
`i<m_generationHistory.size() && i<12` in `renderChart()` only. It capped the
rendered generation series without changing polling, fixtures or prompt data.
Each case below was run alone, then the containing suite was run with:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='OverviewTest.*:Viewports/OverviewViewportTest.*' \
  --gtest_also_run_disabled_tests \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-series-suite.xml" \
  --shots "$MM_TASK_DIR/shots/mutation"
```

Measured suite result: 22 passed, 10 failed. The eight active viewport cases
listed below failed, along with the two already-red Width640/Width900 reflow
specifications. All original 20 Overview cases and the two wide reflow
specifications passed. Raw individual outputs use
`mutation-series-<testName>-<width>.{log,xml}` in `$MM_TASK_DIR/evidence`.

#### `Viewports/OverviewViewportTest.InitialSizeAndPopulatedEvidence/Width640`

- Break: `overviewPanel.cpp:351`, generation loop gains `&& i<12` as above.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.InitialSizeAndPopulatedEvidence/Width640' --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-series-InitialSizeAndPopulatedEvidence-640.xml" --shots "$MM_TASK_DIR/shots/mutation"
  ```

- Failed with: generation-series size expected 13, actual 12.
- Also failed in the containing run: the other seven active viewport cases
  listed in this section and the Width640/Width900 reflow specifications;
  no original Overview case or wide reflow specification failed.

#### `Viewports/OverviewViewportTest.InitialSizeAndPopulatedEvidence/Width900`

- Break: `overviewPanel.cpp:351`, generation loop gains `&& i<12` as above.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.InitialSizeAndPopulatedEvidence/Width900' --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-series-InitialSizeAndPopulatedEvidence-900.xml" --shots "$MM_TASK_DIR/shots/mutation"
  ```

- Failed with: generation-series size expected 13, actual 12.
- Also failed in the containing run: the other seven active viewport cases
  listed in this section and the Width640/Width900 reflow specifications;
  no original Overview case or wide reflow specification failed.

#### `Viewports/OverviewViewportTest.InitialSizeAndPopulatedEvidence/Width1280`

- Break: `overviewPanel.cpp:351`, generation loop gains `&& i<12` as above.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.InitialSizeAndPopulatedEvidence/Width1280' --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-series-InitialSizeAndPopulatedEvidence-1280.xml" --shots "$MM_TASK_DIR/shots/mutation"
  ```

- Failed with: generation-series size expected 13, actual 12.
- Also failed in the containing run: the other seven active viewport cases
  listed in this section and the Width640/Width900 reflow specifications;
  no original Overview case or wide reflow specification failed.

#### `Viewports/OverviewViewportTest.InitialSizeAndPopulatedEvidence/Width1920`

- Break: `overviewPanel.cpp:351`, generation loop gains `&& i<12` as above.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.InitialSizeAndPopulatedEvidence/Width1920' --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-series-InitialSizeAndPopulatedEvidence-1920.xml" --shots "$MM_TASK_DIR/shots/mutation"
  ```

- Failed with: generation-series size expected 13, actual 12.
- Also failed in the containing run: the other seven active viewport cases
  listed in this section and the Width640/Width900 reflow specifications;
  no original Overview case or wide reflow specification failed.

#### `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width640`

- Break: `overviewPanel.cpp:351`, generation loop gains `&& i<12` as above.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width640' --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-series-ResizeKeepsTheExistingSceneAndUpdates-640.xml" --shots "$MM_TASK_DIR/shots/mutation"
  ```

- Failed with: generation-series size expected 13, actual 12 after each of seven resizes; expected 14, actual 12 after the subsequent poll.
- Also failed in the containing run: the other seven active viewport cases
  listed in this section and the Width640/Width900 reflow specifications;
  no original Overview case or wide reflow specification failed.

#### `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width900`

- Break: `overviewPanel.cpp:351`, generation loop gains `&& i<12` as above.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width900' --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-series-ResizeKeepsTheExistingSceneAndUpdates-900.xml" --shots "$MM_TASK_DIR/shots/mutation"
  ```

- Failed with: generation-series size expected 13, actual 12 after each of seven resizes; expected 14, actual 12 after the subsequent poll.
- Also failed in the containing run: the other seven active viewport cases
  listed in this section and the Width640/Width900 reflow specifications;
  no original Overview case or wide reflow specification failed.

#### `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1280`

- Break: `overviewPanel.cpp:351`, generation loop gains `&& i<12` as above.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1280' --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-series-ResizeKeepsTheExistingSceneAndUpdates-1280.xml" --shots "$MM_TASK_DIR/shots/mutation"
  ```

- Failed with: generation-series size expected 13, actual 12 after each of seven resizes; expected 14, actual 12 after the subsequent poll.
- Also failed in the containing run: the other seven active viewport cases
  listed in this section and the Width640/Width900 reflow specifications;
  no original Overview case or wide reflow specification failed.

#### `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1920`

- Break: `overviewPanel.cpp:351`, generation loop gains `&& i<12` as above.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1920' --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-series-ResizeKeepsTheExistingSceneAndUpdates-1920.xml" --shots "$MM_TASK_DIR/shots/mutation"
  ```

- Failed with: generation-series size expected 13, actual 12 after each of seven resizes; expected 14, actual 12 after the subsequent poll.
- Also failed in the containing run: the other seven active viewport cases
  listed in this section and the Width640/Width900 reflow specifications;
  no original Overview case or wide reflow specification failed.


### Falsifying the existing wide arrangement

After restoring the generation loop, the only production mutation was
`src/dashboard/panels/overviewPanel.cpp:126`: the Performance `addCard` width
argument changed from `360` to `359`. Each case below was selected alone,
then the containing suite ran with:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='OverviewTest.*:Viewports/OverviewViewportTest.*' \
  --gtest_also_run_disabled_tests \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-width-suite.xml" \
  --shots "$MM_TASK_DIR/shots/mutation"
```

The containing run passed 28 tests and failed only the four reflow
specifications. All original 20 Overview cases and eight active viewport cases
passed. Raw outputs are `mutation-width-{1280,1920,suite}.{log,xml}`.

#### `Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/Width1280`

- Break: `overviewPanel.cpp:126`, Performance width `360` → `359`.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/Width1280' --gtest_also_run_disabled_tests --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-width-1280.xml" --shots "$MM_TASK_DIR/shots/mutation"
  ```

- Failed with: `performance->getWidth()` expected 360, actual 359.
- Also failed in the containing run: reflow Width1920, Width640 and Width900;
  no other test failed. The narrow reflow cases already fail on the baseline.

#### `Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/Width1920`

- Break: `overviewPanel.cpp:126`, Performance width `360` → `359`.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='Viewports/OverviewViewportTest.DISABLED_CardsReflowWithinTheOverviewViewport/Width1920' --gtest_also_run_disabled_tests --gtest_output=xml:"$MM_TASK_DIR/evidence/mutation-width-1920.xml" --shots "$MM_TASK_DIR/shots/mutation"
  ```

- Failed with: `performance->getWidth()` expected 360, actual 359.
- Also failed in the containing run: reflow Width1280, Width640 and Width900;
  no other test failed. The narrow reflow cases already fail on the baseline.

## Step 1 final verification

Both temporary mutations were restored from an exact copy made before mutation.
`git diff --exit-code 8dd2335 -- src/dashboard/panels src/dashboard/ports/gweni`
confirmed unchanged production panels and dependency overlay. The restored
native target built successfully, followed by:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/step1-dashboard-suite.xml" \
  --shots "$MM_TASK_DIR/shots/step1-regression"
```

Result: **170 passed, zero failed**, across 15 suites in 124.481 seconds. This
includes Overview, Storage, Config, logs, app navigation, polling and update
controls. Four reflow specification instances are deliberately disabled in
normal runs until the production implementation step; all four were explicitly
run and falsified above. Every new test instance has observed assertion-level
falsification evidence, with no exemptions.

Raw logs, XML and mutation reports are preserved in the evidence reference
`task1127-overview-step1-test-logs`.

`git diff --check` passed. WebAssembly, `./build.sh` and the core
`arbiterai_tests` checks remain for the dependency/final-validation steps; this
baseline stage does not claim they ran. No responsive production change or
dependency update is part of this stage.
