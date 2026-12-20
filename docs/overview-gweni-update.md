# Gweni dependency selection for Overview (#1127)

Selected on **2026-12-20 UTC** from the official `caseymcc/gweni` repository:

- Previous REF: `9b52b0d64005d761b28adcabf7e52654140796b1`.
- Selected main REF: `65ac637856023c11f3befa80c806386b13e98d95`.
- Upstream commit date: `2026-12-14T17:16:30Z`.
- Archive SHA512:
  `3aab74eb5a26427c73a5348b5de96602a5d987e5dcb488857d6f139c1d0ccc81318a6c1a948d0b413733f236489a2768b199324dcb99d0b7b8ea16a36348659e`.
- Overlay version: `0.1.0`, port-version **2** (previously 1).

Selection and independent archive verification:

```sh
git ls-remote https://github.com/caseymcc/gweni.git refs/heads/main
curl -fL https://api.github.com/repos/caseymcc/gweni/commits/main \
  -o "$MM_TASK_DIR/evidence/gweni/main-selection.json"
curl -fL https://github.com/caseymcc/gweni/archive/65ac637856023c11f3befa80c806386b13e98d95.tar.gz \
  -o "$MM_TASK_DIR/evidence/gweni/65ac637856023c11f3befa80c806386b13e98d95.tar.gz"
sha512sum "$MM_TASK_DIR/evidence/gweni/65ac637856023c11f3befa80c806386b13e98d95.tar.gz"
```

Both main lookups returned the selected full SHA. The port pins that SHA, not
`main`; `HEAD_REF main` remains vcpkg's explicit head-build option.

## Integration inspection

Compared the previous and selected source archives, including CMake, the
upstream port, app shell, headless harness, chart, scroll and Flow controls:

- Upstream `ports/gweni/vcpkg.json` is unchanged. No dependency or feature
  additions are needed. Keep the existing local `app` feature, which maps
  `GWENI_BUILD_APP`, enables OpenGL and adds GLFW only on native builds.
  Upstream's port still omits this feature.
- `cmake/App.cmake`, `app::Headless` header/implementation and `app::Shell`
  implementation are unchanged. Native uses GLFW and surfaceless EGL; web uses
  Emscripten's `contrib.glfw3`. The existing harness still resizes the device,
  renderer and canvas in place and reads PNGs using the current renderer view.
- `gweni_add_resources` keeps its native mirror and web preload behavior. The
  selected package also installs the mono font's bold, oblique and bold-oblique
  faces with its existing license. The helper discovers these automatically;
  no dashboard resource list needs editing. Imglib now installs its checked-in
  static export header instead of generating it.
- `ScrollControl` retains `getViewport()`, logical scroll offsets,
  `setAutoHideBars(false)`, dimension-specific measure/arrange and offset
  clamping. Wheel notches now move a fixed logical distance. `clear()` now
  deletes content rather than only detaching it; dashboard callers clear
  DataTables or LogView, not a plain ScrollControl with retained children.
- `Chart` retains the series and axis APIs used by Overview. Its internal
  legend is now a ScrollControl subclass that protects chart-owned rows from
  `clear()`. Overview's existing external legend label is unaffected.
- `Flow` header and implementation are unchanged: equal-width columns, no
  per-card spanning. It recommends a stable scrollbar gutter for content whose
  height depends on width. Use a small Overview-specific composition for the
  full-width chart row in the implementation step.
- Both outer targets configure the same `src/dashboard` manifest and
  `vcpkg-configuration.json` overlay. Native uses `x64-linux`; web uses
  `wasm32-emscripten` with the emsdk chainload toolchain. The existing outer
  cache has `ARBITERAI_WEB_DASHBOARD=ON` and `BUILD_TESTING=ON`.

No Overview layout or tests change in this dependency step. Baseline
screenshots remain under `$MM_TASK_DIR/shots/before`; dependency verification
outputs use separate paths.

## Build verification, 2026-12-20 UTC

Both commands completed successfully under separate hardware-lock leases:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug --target dashboard_native
mm run --lock gpu -- cmake --build build/linux_x64_debug --target dashboard_web
```

Vcpkg verified the pinned archive and rebuilt `gweni[app,core,opengl]` version
`0.1.0#2` for both triplets. Native compiled and linked `dashboard_tests`;
WebAssembly compiled, linked and installed `app.js`, `app.wasm` and `app.data`.
No CMake integration or resource compatibility edits were required.
The Config slider compatibility change below also requires both targets to
be rebuilt. Initial build logs are `evidence/gweni/build-{native,web}.{log,err}` under
`$MM_TASK_DIR`.

These are dependency-step checks. The repository's normal `./build.sh` and
`arbiterai_tests`, final responsive geometry tests and final matched image
review remain part of the later validation step.

## Required Config slider compatibility

The first complete dashboard run with the selected pin passed 169 tests and
failed only
`AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/5`
(maximum 2560). Reproduced that existing test alone before changing production
code:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/5' \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/gweni/context-keyboard-before-fix.xml" \
  --shots "$MM_TASK_DIR/shots/dependency"
```

The right key from Auto expected 1024 but produced slider value `853.33337`,
model context `853`, and saved context `853`. Later keys also failed the
expected 2048/2560 presets. The containing full 170-test run had no other
failures; all four future reflow specification cases remain deliberately
disabled until the layout step.

Upstream `Slider::setFloatValue()` now calls its own mapping helper directly
rather than the virtual `setValueInternal()`. Our local `ContextSlider`
overrides the latter to select Auto, whole 1K steps and a possibly partial
supported maximum, which uniform gweni notches cannot represent. Override the
local value setter to map through that same snapping path. Keep base thumb,
value-change callback and redraw behavior. No shared slider or dependency patch
is needed.

No tests were added or modified in this step; this existing test exposed the
compatibility issue without a mutation. Raw failing single-test and containing
suite results are `context-keyboard-before-fix.{log,err,xml}` and
`dashboard-regression.{log,err,xml}` under `evidence/gweni`.

## Final dependency-step result

After the compatibility fix, these commands passed under hardware locks:

```sh
mm run --lock gpu -- cmake --build build/linux_x64_debug \
  --target dashboard_native dashboard_web
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/5' \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/gweni/context-keyboard-fixed.xml" \
  --shots "$MM_TASK_DIR/shots/dependency"
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_output=xml:"$MM_TASK_DIR/evidence/gweni/dashboard-compatible.xml" \
  --shots "$MM_TASK_DIR/shots/dependency"
```

The complete run passed **170 tests across 15 suites**, zero failures.
The four reflow specification instances are still deliberately disabled,
as in step 1; enable them in the layout step. Both native and web targets
rebuilt successfully with the Config compatibility fix.

All 12 final populated Overview captures (640/900/1280/1920, top/fixed-offset
middle/bottom) are byte-identical to the preserved baseline PNGs.
`image-review` compared the 1280 top and 900 fixed-offset middle pairs and
returned **PASS — dependency visual compatibility**, confirming populated
matching scenes and no new differences in chart title, axes, traces, external
legend, card placement, lower sections, scrollbars or fonts. This verifies
dependency compatibility, not the unimplemented responsive layout.

Final logs/XML, selection response, source API comparison, checksums, image
comparison manifest and image-review response are preserved in the evidence
reference **`task1127-gweni-step2-evidence`**. Screenshots remain report-only,
outside git; the immutable before set is unchanged.
