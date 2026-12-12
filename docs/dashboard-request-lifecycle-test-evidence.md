# Dashboard request lifecycle regression evidence (#1049)

## Step 1: independent Config initialization

Baseline: `e398b4c737d360f82bd3297fea826b7bc8393ef4`. The tests were
written and run before changing production behavior. All failures below were
assertion failures from collected, running tests, with exit status 1.

Build command:

```sh
cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
```

These native tests force llvmpipe (`LIBGL_ALWAYS_SOFTWARE=1`) and use no GPU.
The installed mastermind skill explicitly exempts this project's builds and CPU
tests from hardware locks. Output is under `$MM_TASK_DIR=/mm/task` for this run.

### Original behavior: containing suites

After running each selector individually, ran:

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigInitializationTest.*:EachAuxiliary/ConfigAuxiliaryTest.*:ConfigTest.*:DashboardTest.*' --shots /mm/task/shots/before
```

The complete measured failure set **B** was:

1. `ConfigInitializationTest.ConfigFailureRetriesOnlyConfig`
2. `ConfigInitializationTest.HeldRequestsCompleteIndependentlyWithVulkanPrecedence`
3. `EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Hardware`
4. `EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Vulkan`
5. `EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Cuda`
6. `ConfigTest.OnlyAnUnfinishedCatalogRequestSaysLoading`
7. `DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig`

All other tests in those suites passed, including the new Catalog parameter.
“B excluding this test” below refers to the other six exact selectors above,
observed in this containing-suite run, not an estimate.

```text
test:        ConfigInitializationTest.ConfigFailureRetriesOnlyConfig
break:       none; original implementation
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigInitializationTest.ConfigFailureRetriesOnlyConfig' --shots /mm/task/shots/before
failed with: configTests.cpp:91 expected hardware, Vulkan and CUDA GET counts 1, got 2 each after config retry; :99 expected 1, got 3 each after config recovery
also failed: B excluding this test
```

```text
test:        ConfigInitializationTest.HeldRequestsCompleteIndependentlyWithVulkanPrecedence
break:       none; original implementation
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigInitializationTest.HeldRequestsCompleteIndependentlyWithVulkanPrecedence' --shots /mm/task/shots/before
failed with: configTests.cpp:194,198,200 expected loaded() false while hardware/options remained held, got true
also failed: B excluding this test
```

```text
test:        EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Hardware
break:       none; original implementation
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Hardware' --shots /mm/task/shots/before
failed with: configTests.cpp:111 expected loaded() false, got true; :134 expected one held retry, got 0
also failed: B excluding this test
```

```text
test:        EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Vulkan
break:       none; original implementation
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Vulkan' --shots /mm/task/shots/before
failed with: configTests.cpp:111 expected loaded() false, got true; :134 expected one held retry, got 0
also failed: B excluding this test
```

```text
test:        EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Cuda
break:       none; original implementation
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Cuda' --shots /mm/task/shots/before
failed with: configTests.cpp:111 expected loaded() false, got true; :134 expected one held retry, got 0
also failed: B excluding this test
```

```text
test:        ConfigTest.OnlyAnUnfinishedCatalogRequestSaysLoading
break:       none; original implementation, with the new aggregate-completion assertion
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.OnlyAnUnfinishedCatalogRequestSaysLoading' --shots /mm/task/shots/before
failed with: configTests.cpp:832 expected loaded() false after only config/catalog arrived, got true
also failed: B excluding this test
```

```text
test:        DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig
break:       none; original implementation
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig' --shots /mm/task/shots/before
failed with: appTests.cpp:67 expected loaded() false, got true; :71 expected Vulkan GET count 2 after a poll, got 1; :76,80 expected 3 after recovery/steady polls, got 1
also failed: B excluding this test
```

### Catalog test: reversible falsification

The catalog already had an independent retry guard, so its new parameter passed
against the original implementation. Tested it with a one-condition break,
then repeated the falsification against the finished implementation so the
recipe applies directly to this branch:

```text
test:        EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Catalog
break:       src/dashboard/panels/configPanel.cpp, ConfigPanel::load(): if(!m_catalogRequest.complete && !m_catalogRequest.inFlight) -> if(!m_catalogRequest.complete)
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='EachAuxiliary/ConfigAuxiliaryTest.RetriesOnlyTheFailedAuxiliaryAndPreservesEdits/Catalog' --shots /mm/task/shots/catalog-break-final
failed with: configTests.cpp:136 expected request count 2, got 3; :146 expected heldCount() 1, got 2
also failed: ConfigInitializationTest.HeldRequestsCompleteIndependentlyWithVulkanPrecedence; ConfigTest.MalformedCatalogSuccessRendersImmediatelyAndRecoversWithoutLosingEdits; ConfigTest.OnlyAnUnfinishedCatalogRequestSaysLoading
```

Rebuilt after applying the break, then ran the individual selector above and:

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigInitializationTest.*:EachAuxiliary/ConfigAuxiliaryTest.*:ConfigTest.*' --shots /mm/task/shots/catalog-break-final
```

Exactly those four tests failed. Restored `configPanel.cpp` byte-for-byte from
its pre-break copy (`cmp` passed), rebuilt, and reran the dashboard tests.
Raw original failures: `/mm/task/evidence/step1/red-{0..8}.log`;
final catalog falsification: `catalog-break-final-{0,1}.log` in that directory.

### Completion semantics and preservation

`loaded()` now means all five initialization requests completed. `configReady()`
and Add Model readiness depend only on server config. The existing
`AMissingCatalogSaysSoAndIsAskedAgain` assertions intentionally remain valid:
an unavailable catalog still leaves aggregate completion false, config is
requested once, edits survive, and catalog recovery completes initialization.
The delayed-catalog test now finishes the other three replies before expecting
aggregate completion.

Panel-only tests isolate hardware counts from the app's Overview poll.
They exercise repeated loads while requests are held, failed held retries,
recovery, CUDA-before-Vulkan ordering, Add Model readiness before auxiliaries,
startup entry identity, context/devices/API format/locks, retained runtime
options, edited LoRA adapters, save status, and steady-state control identity.
The app test verifies that its 2-second poll reaches unfinished auxiliary work.

Validation after restoring the break:

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --shots /mm/task/shots/step1-after
# 137 tests from 11 suites passed; exit 0.
```

The focused run of Config suites plus the new app integration test also passed
all 51 tests. Full native output: `/mm/task/evidence/step1/dashboard-green.log`.

The final full project build, both full test binaries, and matched visible
before/after captures belong to step 5. The original baseline SHA above is
retained for any clean-source capture; ordinary 1280x800 baseline fixture
captures are already under `/mm/task/shots/before`. Small-context,
held-first-stats, and cross-tab override scenes still need their matching
captures before the corresponding steps change their behavior.

## Step 2: hardware refreshes and visible-panel polling

Baseline for this step: `c9b72b4` (step 1). The first seven cases below
were written before production changes and each failed individually against
that implementation. Build command is the same native target as above.
Raw output: `/mm/task/evidence/step2/red-{0..7}.log`.

After the individual runs, the unchanged-production binary ran:

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.*:DirectLinks/DashboardPollingTest.*:ConfigInitializationTest.*:ConfigTest.*:EachAuxiliary/ConfigAuxiliaryTest.*' --shots /mm/task/shots/step2-before
```

102 tests ran; exactly the seven selectors in set **H** failed:

1. `DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Overview`
2. `DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Storage`
3. `DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Config`
4. `DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits`
5. `DashboardTest.LocalOverrideRefreshRetriesFailuresAndClampsOnlyTheRealLimit`
6. `DashboardTest.OverviewMutationInvalidatesAnOlderHeldConfigRefresh`
7. `ConfigInitializationTest.MutationDuringInitialHardwareWaitCoalescesAndDiscardsTheOldReply`

“H excluding this test” below names the other six failures measured in that
containing-suite run.

```text
test:        DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Overview
break:       none; original step-1 production code
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Overview' --shots /mm/task/shots/step2-before
failed with: appTests.cpp:274 expected hardware/history/swaps/jobs request deltas 0 on Storage, got 1 each; steady Config also fetched Overview endpoints; returning to Overview expected immediate deltas 1, got 0
also failed: H excluding this test
```

```text
test:        DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Storage
break:       none; original step-1 production code
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Storage' --shots /mm/task/shots/step2-before
failed with: appTests.cpp:264 expected initial hardware/history/swaps/jobs counts 0 on direct Storage link, got 1 each; :274 expected steady Storage hardware delta 0, got 1
also failed: H excluding this test
```

```text
test:        DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Config
break:       none; original step-1 production code
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Config' --shots /mm/task/shots/step2-before
failed with: appTests.cpp:264 expected initial hardware count 1, got 2; expected history/swaps/jobs/downloads counts 0, got 1 each; steady Config also fetched all those endpoints
also failed: H excluding this test
```

```text
test:        DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits
break:       none; original step-1 production code
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits' --shots /mm/task/shots/step2-before
failed with: appTests.cpp:334 expected hardware count 4 on Config entry, got 3; :336 expected "VRAM: 64.0 GB total  -  Free: 58.6 GB", got "VRAM: 120.0 GB total  -  Free: 87.2 GB"; :337 expected Clear visible, got hidden; :339 fit text unchanged at 144.0 GB; :360 expected hardware count 7 on another entry, got 6
also failed: H excluding this test
```

```text
test:        DashboardTest.LocalOverrideRefreshRetriesFailuresAndClampsOnlyTheRealLimit
break:       none; original step-1 production code
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.LocalOverrideRefreshRetriesFailuresAndClampsOnlyTheRealLimit' --shots /mm/task/shots/step2-before
failed with: appTests.cpp:378 expected loaded() false after failed local refresh, got true; :389 expected Clear visible after recovery, got hidden; :390 expected clamped context 38912 after successful 70000 MB refresh, got 131072; :393 expected hardware count 6 after steady polls, got 8
also failed: H excluding this test
```

The initial local-override test also had an overly strict text-position
assertion for Overview memory. Corrected it to require `"120.0 GB"` anywhere
in the label (the actual label includes used memory before the total).
The failures recorded above concern the refresh behavior and are independent
of that assertion.

```text
test:        DashboardTest.OverviewMutationInvalidatesAnOlderHeldConfigRefresh
break:       none; original step-1 production code
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.OverviewMutationInvalidatesAnOlderHeldConfigRefresh' --shots /mm/task/shots/step2-before
failed with: appTests.cpp:413 expected one held Config-entry hardware refresh, got 0
also failed: H excluding this test
```

```text
test:        ConfigInitializationTest.MutationDuringInitialHardwareWaitCoalescesAndDiscardsTheOldReply
break:       none; original step-1 production code
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigInitializationTest.MutationDuringInitialHardwareWaitCoalescesAndDiscardsTheOldReply' --shots /mm/task/shots/step2-before
failed with: configTests.cpp:231 expected hardware count 1 while initial hardware waits, got 2; :232 expected one held request, got 2; :236 expected loaded() false after obsolete reply, got true; :237 expected GPU rows still empty, got populated
also failed: H excluding this test
```

The initial mutation test used an 8192-token edit that the refreshed 64 GB
device legitimately clamps to 4096. Changed that edit to 4096 so its final
preservation assertion respects the real-device clamp. The duplicate/stale
reply failures above are unchanged; the separate local-override test checks
that a refreshed smaller limit does clamp.

### Additional failed-entry test: reversible falsification

`DashboardTest.FailedConfigEntryRefreshRetainsControlsAndRetriesWithoutDuplicates`
was added after the lifecycle implementation. It passed the focused run, then
was falsified by removing only the tab-entry refresh, keeping `load()` intact:

```text
test:        DashboardTest.FailedConfigEntryRefreshRetainsControlsAndRetriesWithoutDuplicates
break:       src/dashboard/app/dashboardApp.cpp:192, DashboardApp::tabChanged(): m_config->refreshHardware(); -> m_config->load();
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.FailedConfigEntryRefreshRetainsControlsAndRetriesWithoutDuplicates' --shots /mm/task/shots/entry-break
failed with: appTests.cpp:443 expected loaded() false, got true; :444 expected hardware count 2 on entry, got 1; :446 expected hardware count 4 after two failed polls, got 1; :458 expected one held retry, got 0
also failed: DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits; DashboardTest.OverviewMutationInvalidatesAnOlderHeldConfigRefresh; DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Overview; DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Storage; DirectLinks/DashboardPollingTest.RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls/Config
```

The containing-suite command, using the same broken binary, is:

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.*:DirectLinks/DashboardPollingTest.*' --shots /mm/task/shots/entry-break
```

Raw logs: `/mm/task/evidence/step2/entry-break-{0,1}.log`.
Restored `dashboardApp.cpp` byte-for-byte from its pre-break copy; verified the
broken text was exactly the expected one-line replacement before restoring.
The containing suite ran 52 tests; exactly these six failed, including the
new failed-entry selector. All other tests passed with this narrow break.

### Matching visual evidence

The same test, `DashboardTest.CrossTabOverridesRefreshHardwareAndPreserveConfigEdits`,
captures `/mm/task/shots/step2-before/cross-tab-override.png` on the unchanged
step-1 implementation and `/mm/task/shots/step2-after/cross-tab-override.png`
on the fix. Both use the 1280x800 headless fixture canvas, identical model
edits, an Overview override to 65536 MB, browser navigation back to Config,
two layout frames and a bottom scroll followed by four frames.

Both PNGs were opened and inspected. Before shows stale AMD memory at 120.0 GB
and 87.2 GB free, with no override marker or Clear button. After shows 64.0 GB,
58.6 GB free, `[overridden]` and Clear. The NVIDIA row and surrounding layout
match.

The required image-review consultation was attempted with both images:

```sh
mm codex-ask "Compare these matched 1280x800 dashboard fixture screenshots, Before first and After second. Both follow the same successful Overview override of GPU0 from 122880 MB to 65536 MB, then browser navigation back to Config and scrolling to the bottom. Expected fix: the AMD GPU0 row in Config updates from 120.0 GB / 87.2 GB free with no marker to 64.0 GB / 58.6 GB free, adds [overridden] and shows Clear. NVIDIA GPU1 and the surrounding layout should be the same. Verify the captures show that specific fix and are readable, matched and not blank. Reply PASS or FAIL with a concise explanation." -i /mm/task/shots/step2-before/cross-tab-override.png -i /mm/task/shots/step2-after/cross-tab-override.png
```

It exited 2 **before consultation** because `git add -A` hit the inaccessible
`arbiterAI_config` metadata path under
`/home/caseymcc/.local/share/mastermind-native/worker-local/home/mastermind`.
This is the existing master-mind issue #1050; added the new evidence there
and sent `mm ask` for the supported image-review route. No review verdict
was obtained, no guard was bypassed and no submodule metadata was changed.
Step 5 must retry the independent image review once the tooling works.

### Step 2 validation after restoration

```sh
cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
./build/linux_x64_debug/dashboard/native/dashboard_tests --shots /mm/task/shots/step2-after
# 145 tests from 12 suites passed; exit 0.
```

The focused eight-case run also passed before falsification. Final full output:
`/mm/task/evidence/step2/dashboard-green.log`. `cmp` confirmed the app source
still matches its pre-break copy after the final run; `git diff --check`
passed. No deliberate break remains.

Config initialization, tab entries and local overrides now use the guarded
hardware request state. Successful Overview actions invalidate older Config
hardware snapshots. Failures retain the prior controls and retry only while
Config is visible; success stops retries. Successful startup config, catalog
and accelerator options are not fetched again. Tests retain edited startup
entries, runtime values, device selections, API format, locks, LoRA edits and
save status, and separately verify the existing smaller-device clamp.

The polling matrix checks all thirteen relevant paths at first load, over two
successive intervals on each tab, on browser and button entries, and on
same-tab navigation. Global stats continue on every tab, Overview's hardware,
history, swaps and jobs stay on Overview, downloads stay on Overview/Storage,
and Storage's three data paths stay on Storage. The full suite also preserves
the existing version, log, update and restart tests.

The project-wide `./build.sh` and `arbiterai_tests` validation remain step 5,
as specified by the one-step-per-run task plan.
