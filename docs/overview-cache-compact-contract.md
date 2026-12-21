# Overview cache card: baseline and compact-layout contract

Task #1139, step 1. Production UI and telemetry are unchanged in this step.
The new `OverviewTest.CachesKeepDefaultCardBoundedAcrossSlotCounts` is a
test-first contract: its height and following-card assertions intentionally fail
until the compact card is implemented in step 2.

## Reproduce the comparison

Baseline implementation: `76ef58e554b3cf6882e66a7792e96ddb549f83d3`.
Evidence lives outside git under `$MM_TASK_DIR/baseline` (`/mm/task/baseline`
on the first run). Keep that directory across steps.

```bash
mm run --lock builder -- ./build.sh
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='OverviewTest.CachesShowSharedAccountingAndConfirmedReuseOnTheExistingPoll' \
  --shots "$MM_TASK_DIR/baseline" \
  --gtest_output="xml:$MM_TASK_DIR/baseline/caches.xml"
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='OverviewTest.CachesKeepDefaultCardBoundedAcrossSlotCounts' \
  --shots "$MM_TASK_DIR/baseline" \
  --gtest_output="xml:$MM_TASK_DIR/baseline/contract.xml"
```

The host manages `gpu`; `builder` is currently unmanaged and `mm run` reports
that explicitly. These are software GL renders, with the rendering lock held.

For final captures use the same commands and an `after` output directory. Keep
the original capture loop in the existing poll test unchanged: initial
1280×800 canvas, `start()` (two frames), then 1920×3000 and 640×3000 in that
order; each resize draws two frames, then page offset zero and two more frames
before the PNG. No clicks or data updates precede those two screenshots.
Their names are `caches-1920.png` and `caches-640.png`.

The compact-height contract also captures realistic 1920×800 and 640×800
views. It starts a fresh harness and iterates widths in that order. At each
width it renders 5, 0, then 13 copies of the first fixture slot (unique slot
IDs) in the first Loaded model, replacing the models array. For each update it
sets the page offset to zero and draws two frames. For the five-slot scene it
then scrolls to the diagnostics row's content Y, draws two frames and captures
`caches-bounded-1920x800.png` or `caches-bounded-640x800.png`. Each iteration
ends by scrolling to the page bottom and drawing two frames. Preserve this
sequence for the final pair; do not substitute a manually chosen scroll offset.

All captures use `FixtureNow=1795392000` (2026-11-23 00:00:00 UTC), the
headless stepped clock at 60 frames/second, surfaceless EGL with software GL
(`LIBGL_ALWAYS_SOFTWARE=1`), the default GL backend, scale 1.0 and
`preloadGlyphFallbacks=false`. Use the same built-in skin, fonts and fixture
responses, including the hardware and history responses installed by
`DashboardTest::SetUp`. `shot()` reads the current renderer viewport, not the
initial target size.

The baseline directory contains `fixture-sha256.txt` and a frozen `stats.json`.
Step 4 will extend the ordinary stats fixture. For the matched final captures,
temporarily use the frozen baseline stats fixture, restoring the current fixture
byte-for-byte afterward. If needed on another host, reconstruct it using:

```bash
git show 76ef58e554b3cf6882e66a7792e96ddb549f83d3:src/dashboard/tests/fixtures/stats.json \
  > "$MM_TASK_DIR/baseline/stats.json"
```

Capture generation precedes the poll test's diagnostic assertions, which will
be adapted to Details. Do not alter the frozen response just to satisfy an
assertion that requires the newer fixture. Run normal regression validation
with the current fixture restored. Add Details captures after implementation;
they have no pre-existing diagnostic-window counterpart.

## Allocation and rendered contract

Parallel Slots requests 210 layout units; its arranged content height is 193
in the baseline (15-unit heading, 8 units of heading margins and 170-unit
table), excluding its 12-unit bottom margin. The companion card must use a
fixed 210-unit height at both widths, comparable to the current Slots card
(within 40 units), whether it has zero, five or more than eight live slots.
Changing only the slot count must
not change the following LoRA card's Y. The test observes actual arranged
control bounds and verifies that the final cards remain reachable.

Allocate the fixed card to the title, shared snapshot label, short shared
summary, scope hint, rollback label with explicit Details button, subset line,
and a DataTable with a real internally scrolling body. Reserve all label
margins, table header, scrollbar gutters and button padding before choosing
the body height. At least two complete rows should remain visible at the
default font; eight displayed summaries must scroll within this allocation.
Long identifiers and exact large values may scroll horizontally; they must not
expand the card. Details retains the full integers.

The new test records active-font measurements and actual heading, table and
scrollbar metrics into `contract.xml`. These measurements establish the
allocation; the final responsive implementation must measure its actual
controls, not copy the old prose samples or introduce a fixed window-width
breakpoint. The existing baseline measured 554 units for Parallel Slots, 261
for the prose cache card and 24 combined outer margin units: an 839-unit
Overview viewport breakpoint (913-unit window in this harness). These old
cache widths are evidence only and must be replaced.

Measured first-run metrics are: 15-unit text line, 23-unit heading including
its 2/6 margins, 21-unit table header, 21-unit table row and 12-unit scrollbar.
The shared label is 279 units wide, the representative shared summary 264,
the scope hint 369, the rollback label 129, the subset/unavailable sample 223
and the word Details 35 before button padding. A maximum uint64 count/limit
pair alone measures 250 units before cell padding. Width calculations must
therefore include actual column widths and control padding; a short prose
sample cannot stand in for the table.

A usable starting height budget is 23 for the card heading, three 15-unit
shared lines (label, summary, scope), 22 for rollback label/Details controls,
15 for subset indication and 105 for the table: 210 total. The table's 21-unit
header leaves 84 units for the body, or 72 when a horizontal scrollbar is
present, so three complete 21-unit rows fit even with that gutter.
This is an implementation budget, not a completed-control measurement:
verify button padding, actual child bounds and internal scroll reachability
after construction. If narrow wrapping consumes more than the reserved
shared lines, use shorter default text/help rather than grow the card.

Use `Shared RAM snapshots — sessions + portable prefixes` above the short
enabled/availability, retained/cap, searchable-entry and confirmed-restore
summary. Label the table `Slot rollback checkpoints`, with Model, Slot, State,
Count / limit and Payload columns. Keep at most eight Loaded-engine summaries,
an explicit displayed subset and unavailable-other-telemetry indication.
Default summaries may use labelled binary units; full integers and displayed
slot totals belong in Details.

## Data and control boundaries for subsequent steps

`updateStats()` receives the existing two-second `/api/stats` response.
Its `m_lastModels` copy removes `checkpoints` and `reuse` before ordinary
tables compare their content. Details needs a separately owned latest response,
including updates received while closed. Opening, closing and reopening must
only change presentation; an open view follows the next existing poll.

Reuse `addCard`, `addTable`, Button and ScrollControl. `setRows()` destroys all
rows, so retain rows and scroll state through a panel-local update/guard.
Preserve `OverviewScroll::arrange` restoration against the final range and
`OverviewDiagnostics` pairing against the actual Overview viewport.
Tests must check row identity and actual visible control positions, not just
reproduce the width arithmetic.

Keep `field`, `cacheInteger`, `cacheNumber`, `checkpointState`, `reuseAge`
and overflow-aware `CacheTotal` semantics. Missing, null, negative, fractional
or malformed fields are unavailable. Disabled, enabled-empty, not-applicable,
never-used and unavailable states remain distinct. Unload, Ready transitions,
missing telemetry and recreation remove stale slot diagnostics.

`sessionCacheToJson` already publishes the host fields needed here, including
`portable_saves`. That counter is cumulative successful portable publications,
not retained portable entries. Shared RAM is runtime-wide across engines;
restore eligibility is limited to a compatible loaded generation/configuration.
An available destination can restore a portable entry while its source is busy
or after its source is overwritten: source IDs are provenance.
Resident rollback vectors and limits remain per slot. A host restore may
transfer embedded rollback anchors; do not count them twice.

Zero shared cap disables shared session snapshots and portable capture.
Resident prompt reuse and per-slot rollback checkpointing may still work.
Shared retained bytes, resident serialized target/draft/drafter payload and
device allocations are separate measures. Preserve exact host counters and
byte accounting, retention explanations and reuse ages in Details, including
incomplete and overflow totals. Refer to
[portable diagnostics](portable-prefix-diagnostics.md),
[selection](portable-prefix-selection.md) and
[review](portable-prefix-review.md) for the existing contract; no inference,
cache policy or endpoint change is required.

## Validation record

The unchanged poll/capture test passes. The unchanged containing selection
passes all 45 tests:

```bash
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_filter='OverviewTest.*:Viewports/OverviewViewportTest.*:Edges/OverviewBreakpointTest.*' \
  --shots "$MM_TASK_DIR/baseline/overview" \
  --gtest_output="xml:$MM_TASK_DIR/baseline/overview.xml"
```

The new contract is run alone and then in that containing selection against
unchanged production behavior. Its assertion failures and containing-suite
fallout are recorded in the task comments and baseline logs. This is test-first
falsification; no production mutation is necessary.

Observed isolated failures include expected height 210 versus actual 892 at
1920 pixels (five slots), and 967 at 640 pixels. Changing five to zero slots
at wide size moved LoRA from Y=1502 to Y=1037 instead of retaining its position.
The containing run has 46 tests: 45 pass and only the new contract fails.
Logs/XML are `baseline/contract.*` and `baseline/contract-containing.*`.
`./build.sh` passes for core/server/native dashboard/Wasm, and
`git diff --check` passes. The intentionally failing test is the pending work
for step 2; final regression gates belong to step 5.

Image review of the original tall captures returned PASS for baseline
usefulness: populated fixtures, the large wide gap beneath Slots, and the
narrow stacked verbose card were confirmed. Limitations noted were small,
muted text and narrow table overflow. Static captures do not establish
interaction or refresh correctness. Final visual review and matched before/
after attachments remain required in step 5.

## Implemented presentation and final evidence

The historical red contracts above are now green. The default card is fixed at
210 layout units, with a short shared-RAM summary, explicit subset indication,
resident rollback table and Details button. The active-font fit measures the
actual tables, summary and controls, including padding and scrollbar gutters;
it stacks the cards when the actual Overview viewport cannot fit both. Table
rows and valid page/table offsets survive telemetry-only updates and resizing.
Details uses the latest owned stats response, preserves exact diagnostics and
scrolls internally with a reachable closing control. Operator guidance is in
[server Overview](server.md#38-dashboard) and
[session-cache Overview diagnostics](session-cache-server.md#overview-diagnostics).

Final evidence is outside git under `$MM_TASK_DIR/step5`. The matched `after/`
images use the frozen baseline `stats.json` (SHA-256
`35d36887c8c55a37b964031c0aea7cb676f9e53ae986c84fb15d389c6c08a437`),
the same initial capture loops, fixed epoch, software EGL renderer, scale and
scroll conditions above. The current fixture is restored byte-for-byte afterward.
The frozen-fixture poll test fails only its later `portable_saves` assertion
(`Unavailable` versus the newer fixture's `12`); this capture-only run is not a
regression gate. The bounded-layout capture passes. Current-fixture regression
runs are separate. Details has its own 640×800 capture using the current fixture.

Final image-review returns PASS for both original 1920/640×3000 comparisons,
both realistic 1920/640×800 comparisons and narrow Details. The bounded card
removes the wide gap under Slots and brings following cards up; narrow stacking,
summary/table labels and Details/Close controls remain readable. Static captures
supplement the rendered interaction assertions. The unrelated narrow download
progress overflow remains tracked separately as #1140.

Every added or changed test has assertion-level falsification and measured
containing-suite fallout recorded on task #1139: the initial height contract and
Details interaction are test-first failures; step 3's report covers the measured
fit, stable rows and affected viewport/breakpoint cases (attachment 4459);
step 4's report covers the four cache data/poll/lifecycle/precision cases
(attachment 4462). Temporary production mutations were restored byte-for-byte;
none is included in the commits. Final commands and results are recorded in the
task completion and `step5` logs/XML. No runtime/cache policy, endpoint or polling
change was required.

Final gates pass: `./build.sh` (core/server/native/Wasm), six focused cache tests,
all 49 containing Overview cases and all 217 dashboard cases. The ordinary
`arbiterai_tests` run has 1,019 passes, 322 skips and zero failures (1,341 total).
`git diff --check` passes. Full logs/XML are `step5/{build,focused,overview,
dashboard,core}.*`; the final validation report is attached to task #1139.
