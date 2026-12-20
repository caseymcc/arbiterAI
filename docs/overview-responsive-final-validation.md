# Overview final validation (task #1127)

Step 4 completes the layout and dependency work recorded in
[the baseline/layout evidence](overview-responsive-test-evidence.md) and
[the gweni update record](overview-gweni-update.md). All reporting PNGs and raw
logs/XML live outside git under `$MM_TASK_DIR`, with durable evidence references
on the task. No mutations are retained.

## Geometry and resizing

The production breakpoint input is the arranged Overview card-container width,
equal to `overview().scroll()->getViewport().w`: after root/page padding,
scroll padding, inner-panel margins and the measured scrollbar gutter. Horizontal
scrolling is disabled. Each card's actual left/right margins participate in the
fit test, including the last card's right margin. With the current 12-unit right
margins, two statistics cards require `2*360 + 2*12 = 744`; an inline chart needs
`2*360 + 360 + 3*12 = 1116`. Full-row cards occupy `C-12`. The inline chart occupies
`C-756`. These are content breakpoints; production never reads canvas or monitor
width to select a layout.

The harness measures C=canvas width-74 at scale 1. Tests independently assert this
observed inset and the actual geometry selected from C, rather than selecting
expected rows from guessed window breakpoints. Reserving the vertical scrollbar
keeps C constant when the viewport height changes from 800 to 2200 and back. A narrow
mutation hiding the unused bar increased C by 12, proving that check detects a
lost gutter. Thus the representative harness decomposition is 62 units of
aggregate other insets plus the measured 12-unit vertical-bar span:
`C = canvas width - 62 - 12`. The implementation reads the arranged inner width;
neither aggregate is a production constant.

| Initial canvas width | Measured content C | Statistics widths | Chart width | Card local y (Performance/Memory/chart) | Top height |
| --- | --- | --- | --- | --- | --- |
| 817 | 743 | 731/731 | 731 | 0/150/300 | 522 |
| 818 | 744 | 360/360 | 732 | 0/0/150 | 372 |
| 819 | 745 | 360/360 | 733 | 0/0/150 | 372 |
| 1189 | 1115 | 360/360 | 1103 | 0/0/150 | 372 |
| 1190 | 1116 | 360/360 | 360 | 0/0/0 | 222 |
| 1191 | 1117 | 360/360 | 361 | 0/0/0 | 222 |

All six start at their own size, check exact bounds, then resize repeatedly
through 1920, 640, the initial size, 900, the initial size. Eight extra frames must
leave geometry, content width, scroll range and offset unchanged. Actual following
card y positions must equal preceding child heights plus bottom margins, through
GPUs, models, slots, LoRA, requests and recent activity. The content height must
equal the final child's bottom plus its margin. At the scroll end, the recent
inferences card must lie entirely within the actual scroll viewport's vertical
clip, not merely inside the canvas.

The existing four representative 640/900/1280/1920 resize tests now assert this
same geometry after every transition. They compare every x/y sample in both
series with copied pre-resize data, retain the chart pointer and offset 200, and
check the subsequent poll appends 901 prompt and 56 generation to the same chart.
Their prior generation-series falsification remains in the baseline record;
the strengthened geometry has separate falsification below. Final review made
the existing 13-point length checks fatal before indexing the samples, retaining
the same expected values and expressions so a broken count fails cleanly.

## Offset correction found by the new test

At 1920x500 the populated content has scroll range998. After setting offset 900,
resizing to 640x800 also ends with range998, so900 must remain valid. Unchanged
production ad04910 instead returned698. Gweni's first `placeContents()` clamps
against the previous width's preferred height before the X arrangement and Y
remeasurement update it. Its second placement uses the new height but retains
the already-reduced offset.

`OverviewScroll`, local to overviewPanel.cpp, captures the logical offset before
that arrangement and clamps it against the final measured range. It only
corrects when the final offset differs, then arranges again at that settled
height. A pending scroll-to-edge or an explicit bar movement uses the base
control's behavior. No gweni patch or shared scroll helper is changed.

The regression also proves 900 clamps to 848 then 698 as content becomes shorter,
698 survives subsequent growth, 200 survives valid simultaneous width/height
changes, and explicit bottom scrolling still reaches the final section. Tall
viewports clamp to 0 and retain the gutter without repeated layout changes.

## Falsification: exact selectors and measured containing-suite failures

Every added or modified test instance has assertion-level falsification; there
are no exemptions. Tests not modified in step 4 retain their step 1 records.
Production mutations were applied separately, built, run, and restored from an
exact saved source copy. Build, fixture and collection errors do not count.
The production baseline named ad04910 below is
`ad04910de9a3bf0856632969e00fa5b535ef2439`.

### Statistics-width mutation (edge and repeated-resize geometry)

Break: `src/dashboard/panels/overviewPanel.cpp:15` on production ad04910:
`const int StatisticsWidth=360;` -> `const int StatisticsWidth=359;`.
No polling/chart/fixture/renderer code was changed. Each selector below ran
alone. The containing command was:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='OverviewTest.*:Viewports/OverviewViewportTest.*:Edges/OverviewBreakpointTest.*' \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/final/mutation-suite.xml" \
  --shots "$MM_TASK_DIR/shots/falsification-final"
```

Measured result:25 passed,15 failed. Let **W** be the following complete,
observed failure set (each block's `also failed: W except itself` names all
other failures from this containing run, not a prediction):

- `OverviewTest.ResizingPreservesValidOffsetsAndClampsOnlyToTheNewRange`
- `OverviewTest.TallViewportReservesTheSameGutterWithoutOscillating`
- `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width640`
- `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width900`
- `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1280`
- `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1920`
- `Viewports/OverviewViewportTest.CardsReflowWithinTheOverviewViewport/Width900`
- `Viewports/OverviewViewportTest.CardsReflowWithinTheOverviewViewport/Width1280`
- `Viewports/OverviewViewportTest.CardsReflowWithinTheOverviewViewport/Width1920`
- `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width817`
- `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width818`
- `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width819`
- `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1189`
- `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1190`
- `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1191`

#### `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width817`

- Break: the one-unit StatisticsWidth mutation above.
- Command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width817 --gtest_output=xml:$MM_TASK_DIR/evidence/final/mutation-01.xml --shots $MM_TASK_DIR/shots/falsification-final`
- Failed with: Performance width expected 731, actual 359; memory y expected 150, actual 0; chart y expected 300, actual 150; top height expected 522, actual 372.
- Also failed: W except `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width817` (the other 14 listed selectors).
- Raw log/XML: `evidence/final/mutation-01.{log,xml}`.

#### `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width818`

- Break: the one-unit StatisticsWidth mutation above.
- Command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width818 --gtest_output=xml:$MM_TASK_DIR/evidence/final/mutation-02.xml --shots $MM_TASK_DIR/shots/falsification-final`
- Failed with: Performance and memory widths expected 360, actual 359; memory x expected 372, actual 371; inline chart x expected 744, actual 742.
- Also failed: W except `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width818` (the other 14 listed selectors).
- Raw log/XML: `evidence/final/mutation-02.{log,xml}`.

#### `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width819`

- Break: the one-unit StatisticsWidth mutation above.
- Command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width819 --gtest_output=xml:$MM_TASK_DIR/evidence/final/mutation-03.xml --shots $MM_TASK_DIR/shots/falsification-final`
- Failed with: Performance and memory widths expected 360, actual 359; memory x expected 372, actual 371; inline chart x expected 744, actual 742.
- Also failed: W except `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width819` (the other 14 listed selectors).
- Raw log/XML: `evidence/final/mutation-03.{log,xml}`.

#### `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1189`

- Break: the one-unit StatisticsWidth mutation above.
- Command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1189 --gtest_output=xml:$MM_TASK_DIR/evidence/final/mutation-04.xml --shots $MM_TASK_DIR/shots/falsification-final`
- Failed with: Performance width expected 360, actual 359; chart x expected 0, actual 742; chart y expected 150, actual 0; chart width expected 1103, actual 361.
- Also failed: W except `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1189` (the other 14 listed selectors).
- Raw log/XML: `evidence/final/mutation-04.{log,xml}`.

#### `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1190`

- Break: the one-unit StatisticsWidth mutation above.
- Command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1190 --gtest_output=xml:$MM_TASK_DIR/evidence/final/mutation-05.xml --shots $MM_TASK_DIR/shots/falsification-final`
- Failed with: Performance and memory widths expected 360, actual 359; memory x expected 372, actual 371; inline chart x expected 744, actual 742.
- Also failed: W except `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1190` (the other 14 listed selectors).
- Raw log/XML: `evidence/final/mutation-05.{log,xml}`.

#### `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1191`

- Break: the one-unit StatisticsWidth mutation above.
- Command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1191 --gtest_output=xml:$MM_TASK_DIR/evidence/final/mutation-06.xml --shots $MM_TASK_DIR/shots/falsification-final`
- Failed with: Performance and memory widths expected 360, actual 359; memory x expected 372, actual 371; inline chart x expected 744, actual 742.
- Also failed: W except `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/Width1191` (the other 14 listed selectors).
- Raw log/XML: `evidence/final/mutation-06.{log,xml}`.

#### `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width640`

- Break: the one-unit StatisticsWidth mutation above.
- Command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width640 --gtest_output=xml:$MM_TASK_DIR/evidence/final/mutation-07.xml --shots $MM_TASK_DIR/shots/falsification-final`
- Failed with: Performance and memory widths expected 360, actual 359; memory x expected 372, actual 371; inline chart x expected 744, actual 742.
- Also failed: W except `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width640` (the other 14 listed selectors).
- Raw log/XML: `evidence/final/mutation-07.{log,xml}`.

#### `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width900`

- Break: the one-unit StatisticsWidth mutation above.
- Command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width900 --gtest_output=xml:$MM_TASK_DIR/evidence/final/mutation-08.xml --shots $MM_TASK_DIR/shots/falsification-final`
- Failed with: Performance and memory widths expected 360, actual 359; memory x expected 372, actual 371; inline chart x expected 744, actual 742.
- Also failed: W except `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width900` (the other 14 listed selectors).
- Raw log/XML: `evidence/final/mutation-08.{log,xml}`.

#### `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1280`

- Break: the one-unit StatisticsWidth mutation above.
- Command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1280 --gtest_output=xml:$MM_TASK_DIR/evidence/final/mutation-09.xml --shots $MM_TASK_DIR/shots/falsification-final`
- Failed with: Performance and memory widths expected 360, actual 359; memory x expected 372, actual 371; inline chart x expected 744, actual 742.
- Also failed: W except `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1280` (the other 14 listed selectors).
- Raw log/XML: `evidence/final/mutation-09.{log,xml}`.

#### `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1920`

- Break: the one-unit StatisticsWidth mutation above.
- Command: `mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter=Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1920 --gtest_output=xml:$MM_TASK_DIR/evidence/final/mutation-10.xml --shots $MM_TASK_DIR/shots/falsification-final`
- Failed with: Performance and memory widths expected 360, actual 359; memory x expected 372, actual 371; inline chart x expected 744, actual 742.
- Also failed: W except `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/Width1920` (the other 14 listed selectors).
- Raw log/XML: `evidence/final/mutation-10.{log,xml}`.

The width mutation also happened to fail the two new scroll tests via their
shared geometry checks. Their claimed scroll behavior was falsified separately,
as follows; the geometry failures are not used in place of those checks.

### `OverviewTest.ResizingPreservesValidOffsetsAndClampsOnlyToTheNewRange`

- Break: **unchanged production ad04910**, including the selected gweni pin,
  before adding OverviewScroll. The simultaneous1920x500 ->640x800 transition
  preserves a valid900-unit offset in the specification.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter='OverviewTest.ResizingPreservesValidOffsetsAndClampsOnlyToTheNewRange' \
    --gtest_output=xml:"$MM_TASK_DIR/evidence/final/offset-baseline-single.xml" \
    --shots "$MM_TASK_DIR/shots/offset-baseline"
  ```

- Failed with: `getVerticalScrollOffset()` expected 900, actual 698, at
  overviewTests.cpp:357 before the later viewport-clip assertion instrumentation.
- Containing command: same three-suite filter as above, output
  `offset-baseline-suite.xml`, shots `shots/offset-baseline`.
- Also failed: **none**. The containing run passed 39 and failed only this case.
- Raw single/suite logs/XML: `evidence/final/offset-baseline-{single,suite}.*`.

### `OverviewTest.TallViewportReservesTheSameGutterWithoutOscillating`

- Break: `src/dashboard/panels/overviewPanel.cpp:213` on production ad04910:
  `m_scroll->setAutoHideBars(false);` -> `m_scroll->setAutoHideBars(true);`.
  The statistics-width mutation had already been restored, and OverviewScroll
  had not yet been implemented.
- Command:

  ```sh
  mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
    --gtest_filter='OverviewTest.TallViewportReservesTheSameGutterWithoutOscillating' \
    --gtest_output=xml:"$MM_TASK_DIR/evidence/final/gutter-single.xml" \
    --shots "$MM_TASK_DIR/shots/gutter-mutation"
  ```

- Failed with: at 817x2200 content width expected 743, actual 755; at 818 expected 744,
  actual 756; all tall widths gained12 units. The 800-high widths still matched.
- Containing command: same three-suite filter, output `gutter-suite.xml`, shots
  `shots/gutter-mutation`.
- Also failed: only `OverviewTest.ResizingPreservesValidOffsetsAndClampsOnlyToTheNewRange`,
  the already-recorded unchanged-production offset bug (900 expected,698 actual).
  The containing run passed 38 and failed these 2 cases; the other 38 passed.
- Raw single/suite logs/XML: `evidence/final/gutter-{single,suite}.*`.

Both production mutations were restored before implementing the offset fix.
`git diff --exit-code -- src/dashboard/panels/overviewPanel.cpp` confirmed exact
restoration to ad04910. The final production diff contains only the local
OverviewScroll correction, not either mutation. The immutable gweni pin and
compatibility fix remain as committed in 64d7f8b.

## Matched visual evidence

All 12 baseline images retain their original SHA256 hashes, and all 24 fixture
files retain the manifest hashes. The unchanged populated capture test supplies
scale 1, height 800, FixtureNow 1795392000, two start frames, twelve polls of 120
frames, prompt `600+40*(poll%5)` and generation `30+3*(poll%4)`. Top is frame 1442
at offset 0. Middle uses offset 660 and two more frames. These top/middle pairs
are strictly matched before/after at 640, 900, 1280 and 1920. Bottom views use
`scrollToBottom()` and therefore different offsets when content height changes;
they are reachability evidence, not fixed-offset comparisons. The 900-wide
final bottom offset is 848; the baseline bottom offset was 766.

Image-review independently returned PASS for:

- Matched 640/900 top pairs: stacked/full-width wrapped arrangements, full title,
  both axes, both legend lines and useful populated traces.
- Matched 1280/1920 top pairs: all three cards on one row, readable chart and
  following sections without new overlap.
- Matched 900 middle pair at offset 660: populated following sections move with
  the changed top height.
- 900 final bottom view: populated LoRA, requests/downloads and recent inferences
  remain reachable.
- 1190 top: exactly 360-wide chart card; no wider minimum or taller card required.

The first wide-pair consultation returned FAIL because its prompt incorrectly
required the wide chart to become taller and following sections to move down
relative to baseline. The old layout expanded the wide chart beyond its nominal
row; the new card is explicitly 210 high and makes the wide content 68 units
shorter. The corrected consultation inspected usability directly and returned
PASS: the approximately 122-high plot remains readable/useful, and upward
movement follows the shorter actual row without overlap. Both consultations are
preserved, rather than discarding the initial advice. Narrow layouts move later
sections down by their added rows. The separate GPU label/control issue #1129
and unchanged fixed-width lower tables are outside this task.

Raw consultation records: `image-review-{minimum,narrow,wide-scroll,wide-corrected}.txt`
in `evidence/final`. Reporting screenshots are under `shots/after`, with original
before images under `shots/before`; none are committed.

## Final build and regression results (2026-12-20)

The outer CMake cache has `ARBITERAI_WEB_DASHBOARD=ON` and `BUILD_TESTING=ON`.
All build/render/test commands held the gpu lock. Commands ran directly inside
the project container, as required by the active master-mind skill.

```sh
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- cmake --build build/linux_x64_debug \
  --target dashboard_native dashboard_web -j6
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='OverviewTest.*:Viewports/OverviewViewportTest.*:Edges/OverviewBreakpointTest.*' \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/final/overview-final.xml" \
  --shots "$MM_TASK_DIR/shots/after"
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/final/dashboard-verified.xml" \
  --shots "$MM_TASK_DIR/shots/after"
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/final/core-all.xml"
```

| Check | Result | Raw record |
| --- | --- | --- |
| Normal `./build.sh` | Passed | `normal-build.{log,err}` |
| Native and WebAssembly dashboard targets | Both passed, including the final test guard | `build-verified.{log,err}` |
| Focused Overview run | 40 passed, no disabled/failures, 43.619s | `overview-final.{log,xml}` |
| Complete dashboard regression, final exact test version | 182 passed across 16 suites, no disabled/failures, 138.241s | `dashboard-verified.{log,xml}` |
| Complete core regression | 1217 ran: 956 passed, 261 skipped, no failures, 128.971s | `core-all.{log,xml}` |
| `git diff --check` | Passed | Final commit checks |

The full dashboard run covers Overview, Storage, Config, logs, navigation,
polling and update controls, including all six ContextKeyboard maxima after the
required gweni setter compatibility fix. An earlier full run also passed 182;
the final rerun compiled the fatal series-length guard described above.
Core skips are optional model/integration tests without configured model files
or live-server opt-ins; their precise reasons are retained in the XML/log.
No real inference or live server was needed for dashboard validation.

All seven final reviewed images (four representative top views, 900 middle/bottom,
and 1190 minimum) match their recorded reviewed SHA256 hashes byte-for-byte after
the final full rerun. The 12 original before images and 24 fixture files still
match the baseline manifest. `verification-summary.json`, `reviewed-images.json`,
`configuration.txt` and `shots/after/overview-manifest.json` record these checks.

Raw step 4 logs/XML, source mutation snapshots, consultation results, manifests
and matched pictures are preserved as reference
`task1127-overview-step 4-evidence`. The earlier baseline, dependency and step 3
references retain their original evidence; this new reference adds the exact
edges, final scroll regression/fix and complete normal regression checks.
