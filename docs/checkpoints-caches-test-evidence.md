# Checkpoints & Caches validation (task #1133)

The feature spans published engine status, the existing runtime snapshot, both
loaded-model API responses, and the Overview card. Host session-cache accounting
and retention policy are unchanged. The API and dashboard contract is described
in [server.md](server.md) and [session-cache-server.md](session-cache-server.md).

## Reproduction

Run directly inside the master-mind project container, from `/app`. Each build,
model run and render below holds its own hardware lease:

```sh
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- env -u ARBITERAI_TEST_SERVER_URL \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:"$MM_TASK_DIR/step6/core.xml"
mm ref get stories15m-moe-restored
mm ref get qwen35-0.8b-vision-test
mm run --lock gpu -- env \
  AFFINITY_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf \
  NOTHINK_MODEL_PATH=/refs/stories15m-moe-restored/stories15M_MOE-Q8_0.gguf \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SlotReuseStatusTest.*:SlotCheckpointStatusTest.*:LlamaCheckpointTest.*:LlamaSequenceStateTest.*:SlotSession*Test.*:LlamaRuntimeSessionCacheTest.*:LlamaSessionAffinityTest.*' \
  --gtest_output=xml:"$MM_TASK_DIR/step6/models.xml"
mm run --lock gpu -- env LIBGL_ALWAYS_SOFTWARE=1 \
  ./build/linux_x64_debug/dashboard/native/dashboard_tests \
  --gtest_output=xml:"$MM_TASK_DIR/step6/dashboard.xml" \
  --shots "$MM_TASK_DIR/step6/shots"
node .github/scripts/mergedPrsSinceTag.test.js
git diff --check
git diff --cached --check
```

The ordinary core gate intentionally has no model fixtures or external server
URL. Its environment/opt-in skips are reported separately from the focused
real-model execution. The focused run supplies real attention/MoE and hybrid/MTP
weights. Missing unrelated model, adapter or opt-in benchmark fixtures are not
evidence of successful reuse.

## Coverage and falsification records

All 27 added or changed test cases have observed isolated assertion failures,
plus a containing-suite run with the same baseline or narrow mutation. The
per-test records are task documents `step1-validation` through
`step5-validation`. Each records the exact selector, source line and behavior
change, isolated command, expected/actual assertion and measured other failures.
No test requires an exception to the falsification requirement.

| Cases | Selectors | Behavior and evidence |
| --- | --- | --- |
| 2 | `SlotCheckpointStatusTest.*` | Unavailable/inapplicable/disabled states; live save, replacement, prune, host-anchor transfer, prefill publication, finish, clear, shutdown and recreation. Test-first baseline lacks published checkpoint metadata. Attachment 4342. |
| 5 | `SlotReuseStatusTest.*` | Direct and prepared resident starts; zero host cap; host hits versus embedded anchors; failed candidate retries; rejected target, draft and final-position/synchronization restoration. Four test-first event-recording failures and one narrow mutation that records rejected positive checkpoint restoration. Attachment 4350. |
| 4 | `ServerSlotTelemetryTest.*`, `ModelRuntimeTest.SlotTelemetrySnapshotsFollowLiveEngineAndDropPreviousIncarnations` | Exact integer/null API shape, advancing read-only idle ages, both handlers, held inference mutex, immutable snapshots, clear, Ready/unload and new incarnation. Test-first serializer/stale-slot baselines. Attachment 4352. |
| 3 | `OverviewTest.CachesShowSharedAccountingAndConfirmedReuseOnTheExistingPoll`, `OverviewTest.CachesDistinguishPartialUnavailableDisabledAndNeverUsed`, `OverviewTest.CachesReplaceCurrentIncarnationsAndBoundDisplayedTotals` | Shared fields, two-second existing GET poll, explicit availability states, bounded current-slot totals, replacing stale engines. Test-first unchanged pre-feature UI. The first case has an additional isolated/owning-suite proof that telemetry-only updates preserve table rows. Attachment 4361. |
| 13 | `OverviewTest.MeasuredDiagnosticsBreakpointRetainsRowsAndOffsetsAcrossResizes`, `OverviewTest.ResizingPreservesValidOffsetsAndClampsOnlyToTheNewRange`, `OverviewTest.TallViewportReservesTheSameGutterWithoutOscillating`, four `Viewports/OverviewViewportTest.ResizeKeepsTheExistingSceneAndUpdates/*` cases, six `Edges/OverviewBreakpointTest.InitialAndResizedEdgesHaveStableGeometry/*` cases | Measured fit, all following cards, stable gutter, final-range offset preservation/clamping, unchanged chart points and table row identity. Test-first full-width diagnostics baseline: owning suite 44 executed, exactly these 13 failed and 31 passed. Attachment 4372. |

Step 6's `audit-falsification.py` reads the saved Google Test XML for every
isolated and containing run, checks the named assertion failure, and records
the observed other failures in `falsification-audit.json`. It verifies 27 unique
cases plus the additional row-preservation proof. Full replay recipes, source
copies/hashes, commands and logs remain in the task attachments; this table is
an index, not a replacement for those records.

Earlier fixture crashes, cancelled lock requests, an unsuitable failed-restore
fixture, and corrected margin expectations are explicitly disclosed in those
records and excluded from qualifying assertion evidence. The intentional
rejection-accounting mutation was restored byte-for-byte before the final
build. This final validation step adds no tests or production behavior changes.

## Matched visual evidence

Original Before captures use the unchanged pre-feature UI from `66d2156`,
captured before the first UI edit with the new scalar fixture data already
installed. Final After captures use the implemented measured two-card layout.
Both use `OverviewTest.CachesShowSharedAccountingAndConfirmedReuseOnTheExistingPoll`,
fixture `stats.json`, fixed epoch 1795392000, scale 1, software EGL rendering,
scroll offset zero, and the same frame sequence: start at 1280×800, then resize
to 1920×3000 followed by 640×3000, settling before each capture.

The review crops use identical coordinates for Before and After and show the
slots/cache area plus following LoRA/request content. Wide layout places the
new card beside Parallel Slots; narrow layout places it immediately below.
Existing narrow table scrolling is preserved. Images and review output remain
under `$MM_TASK_DIR/step6`, outside git, and are attached Before then After to
the task report.

The geometry fixture measures minimum content widths of 554 for slots and 261
for caches, plus 24 for card margins: 839 Overview viewport pixels, corresponding
to a 913-pixel window in this fixture. Production measures the active font,
columns, skin scrollbar gutter, margins and actual viewport; it does not use
913 as a window breakpoint. Tests cover 912/913/914 and repeated width/height
changes with eight summaries, all following cards and valid scroll offsets.

## Final integrated results

Executed on localworker-native on 2026-12-20:

| Check | Result |
| --- | --- |
| `./build.sh` under the GPU lease | Passed: core, server, native dashboard and Wasm targets. |
| Ordinary full core gate | 988 passed, 283 environment/opt-in skips, zero failures; 1,271 cases, 131.333 seconds. |
| Focused real-model run | 63 passed, 7 fixture skips, zero failures; 70 cases, 757.592 seconds. All seven new checkpoint/reuse tests executed and passed. |
| Full dashboard suite | 186 passed, zero skips/failures, 165.364 seconds. Includes polling, 912/913/914 fit edges, repeated resizing, current-slot totals and following-card reachability. |
| Repository release-script checks | All six cases passed. |
| Falsification XML audit | All 27 unique added/changed cases and the separate row-preservation proof verified. |

All 27 cases also executed and passed across the final suites above.
`final-results.json` records their per-run status separately from fixture skips.
Fresh full-suite 1920/640 captures are byte-identical to the reviewed After
images. The original Before and final After images have byte-identical top
620/930-pixel regions respectively, preserving the performance, memory, chart,
GPU and loaded-model scene. Both widths received an image-review PASS.

The seven focused skips name `AFFINITY_LORA_PATH`, `MOE_MODEL_PATH`,
`MOE_LORA_PATH` or `TINYGEMMA3_PATH` as unconfigured/missing. They cover older
adapter-affinity and sliding-window cases. They do not substitute for the real
target/draft/checkpoint success and failure executions above. Exact skipped
selectors and reasons are in `models-skips.json`; the ordinary gate's complete
skip list is in `core-skips.json`.

An initial full core run also passed (988 passed, 283 skips, zero failures), but
an image-only consultation overlapped its temporary StorageManager fixture
cleanup. The consultation's read-only guard restored
`sm_test_models/model_usage.json` and returned exit 3 despite a visual PASS.
This tooling interaction is filed as master-mind issue #1136. The known generated
file was removed, image review was repeated sequentially (exit 0, both widths
PASS), and the entire core gate was repeated cleanly; only that clean gate is
reported in the table. Production/test/native/Wasm hashes remained unchanged.

The final source/binary hashes, complete stdout/stderr/XML, skipped-case lists,
per-test assertion audit, task validation documents, capture conditions and
matched images are retained in the step-6 task evidence archive. Staged and
unstaged diffs were inspected and whitespace checks passed. No intentional
mutation, generated screenshot, model file or test log is committed.

## Merge-conflict validation

After approval, the branch was rebased onto `origin/main` at `a24ffb7`.
The only conflict was the Overview include list: retain `<cmath>` for the
base's live request metrics together with `<cstdint>` and `<limits>` for
cache diagnostics. The range comparison preserves all seven feature commits;
no feature behavior or tests changed during conflict resolution.

The combined project build passed, including native and Wasm targets.
The full core suite passed 1,004 tests with 283 environment-dependent skips
and zero failures. The full dashboard suite passed all 188 tests with zero
skips, including the base's successive active-request polling coverage.
All six repository script checks passed.
All seven new checkpoint/reuse cases also executed against the established
attention/MoE and hybrid/MTP model fixtures and passed with zero skips.
These cover successful reuse, rejected target/draft/final validation, zero
host cap, checkpoint publication and host-anchor transfer on the combined code.

Fresh captures use the same cache fixture, fixed clock, scale, viewports and
scroll conditions described above. The narrow capture is byte-identical to
the approved After image. The wide capture preserves the base's newly visible
request metrics; cache diagnostics and placement are unchanged. Inspection and
image review passed for both widths. Commands, logs, XML, range comparison,
hashes and fresh captures are retained in the task's rebase-validation evidence.
