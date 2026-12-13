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

## Step 3: small context controls and keyboard input

Production baseline: `f9b48bd`, with only tests changed first. No framework,
port pin, REST transport or API changes. Native tests use the existing 1280x800
surfaceless EGL/llvmpipe harness; the installed mastermind skill exempts
project builds and these CPU tests from hardware locks. `MM_TASK_DIR=/mm/task`.

Each command below was run separately, before editing production code, and
exited 1 with assertion failures (no build/collection failure). Raw stdout is
`/mm/task/evidence/step3/red-N.log`, where N is the listed index. The command
for the containing suites was also run against that same unchanged behavior:

```sh
cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.*:SmallMaxima/*:AllMaxima/*' --shots /mm/task/shots/step3-before
```

It ran 55 tests from 3 suites: 43 passed, precisely the 12 selectors below
failed. Thus, for each single-selector run, `also failed` in the containing
suites is the other 11 listed selectors, with no other failures. Full log:
`/mm/task/evidence/step3/red-suite.log`. These are original-behavior
falsifications, not deliberate breaks.

### Original failure 0

```text
test:        ConfigTest.ContextNoteShowsTheFitOnTheChosenDevices
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.ContextNoteShowsTheFitOnTheChosenDevices' --shots /mm/task/shots/step3-before
failed with: fit->getText(): expected "Fits comfortably up to 128K, tight up to 128K on 120.0 GB of VRAM", got "Fits comfortably up to 308K, tight up to 452K on 120.0 GB of VRAM".
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-0.log
```

### Original failure 1

```text
test:        ConfigTest.SmallSupportedLimitsStayBelowTheDeviceFitFloor
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.SmallSupportedLimitsStayBelowTheDeviceFitFloor' --shots /mm/task/shots/step3-before
failed with: contextFit(options["options"][0], 122880).tight: expected 256, got 0; slider finiteness: expected true, got false.
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-1.log
```

### Original failure 2

```text
test:        SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/0
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/0' --shots /mm/task/shots/step3-before
failed with: std::isfinite(entry.context->getFloatValue()): expected true, got false; maximum callback and saved PUT context_size: expected 1, got 0. Initial context label: expected "Context Size  1", got "Context Size  0K".
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-2.log
```

### Original failure 3

```text
test:        SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/1
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/1' --shots /mm/task/shots/step3-before
failed with: std::isfinite(entry.context->getFloatValue()): expected true, got false; maximum callback and saved PUT context_size: expected 511, got 0. Initial context label: expected "Context Size  511", got "Context Size  0K".
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-3.log
```

### Original failure 4

```text
test:        SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/2
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/2' --shots /mm/task/shots/step3-before
failed with: std::isfinite(entry.context->getFloatValue()): expected true, got false; maximum callback and saved PUT context_size: expected 512, got 0. Initial context label: expected "Context Size  512", got "Context Size  0K".
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-4.log
```

### Original failure 5

```text
test:        SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/3
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/3' --shots /mm/task/shots/step3-before
failed with: std::isfinite(entry.context->getFloatValue()): expected true, got false; maximum callback and saved PUT context_size: expected 1023, got 0. Initial context label: expected "Context Size  1023", got "Context Size  1K".
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-5.log
```

### Original failure 6

```text
test:        AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/0
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/0' --shots /mm/task/shots/step3-before
failed with: After real Headless::key("right"), model contextSize and saved PUT context_size: expected 1, got 0. Slider finiteness: expected true, got false; actual value -nan.
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-6.log
```

### Original failure 7

```text
test:        AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/1
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/1' --shots /mm/task/shots/step3-before
failed with: After real Headless::key("right"), model contextSize and saved PUT context_size: expected 511, got 0. Slider finiteness: expected true, got false; actual value -nan.
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-7.log
```

### Original failure 8

```text
test:        AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/2
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/2' --shots /mm/task/shots/step3-before
failed with: After real Headless::key("right"), model contextSize and saved PUT context_size: expected 512, got 0. Slider finiteness: expected true, got false; actual value -nan.
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-8.log
```

### Original failure 9

```text
test:        AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/3
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/3' --shots /mm/task/shots/step3-before
failed with: After real Headless::key("right"), model contextSize and saved PUT context_size: expected 1023, got 0. Slider finiteness: expected true, got false; actual value -nan.
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-9.log
```

### Original failure 10

```text
test:        AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/4
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/4' --shots /mm/task/shots/step3-before
failed with: After real Headless::key("right"), model contextSize and saved PUT context_size: expected 1024, got 0. Slider value: expected 1024, got 0.
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-10.log
```

### Original failure 11

```text
test:        AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/5
baseline:    f9b48bd src/dashboard/panels/configPanel.cpp, with the test added/updated first
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/5' --shots /mm/task/shots/step3-before
failed with: After real Headless::key("right"), model contextSize and saved PUT context_size: expected 1024, got 0. Slider value: expected 1024, got 0.
also failed: the other 11 selectors in this section (measured 55-test containing-suite run); no others
log:         /mm/task/evidence/step3/red-11.log
```

The small-control tests call the real slider's setFloatValue(..., true),
exercising its value-change callback at 0, 25%, 75% and 100% of the track.
They check that only Auto or the exact maximum is selected, labels and both
fit limits use raw counts, and both maximum and Auto reach the actual
PUT /api/server/config request body by clicking Save & Load.
The keyboard cases focus the slider and dispatch Headless::key through
gweni's real GLFW input/control path; no direct value assignment substitutes
for a key. Left/down bounds, right/up bounds, all four directions, normal
1K steps, the short final step, and saved request bodies are checked.

### Additional low-memory text regression, written before its fix

After the initial fixes passed those 55 tests, a zero-capacity likely-fit
label still said Auto. Added the text assertion to
`ConfigTest.SmallSupportedLimitsStayBelowTheDeviceFitFloor` before changing
formatting; ran that selector alone and the same containing-suite filter.
Both exited 1; the only failing test was that selector. Exact assertion:

```text
command: ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.SmallSupportedLimitsStayBelowTheDeviceFitFloor' --shots /mm/task/shots/step3-after
failed with: fit->getText(): expected "Fits comfortably up to 0, tight up to 256 on 120.0 GB of VRAM", got "Fits comfortably up to Auto, tight up to 256 on 120.0 GB of VRAM"
also failed: none (55-test containing-suite run measured)
logs: /mm/task/evidence/step3/zero-fit-{red,suite-red}.log
```

The fix separates token-capacity formatting from selected-context formatting:
0 in the selected context remains Auto, while a fit capacity of 0 is numeric.

### Independent narrow guard checks after the first fixes

Both breaks below were made separately from the fixed source. Before starting,
its exact bytes were saved to `/mm/task/evidence/step3/configPanel.pre-break.cpp`.
Each break was built, run alone, then run with the containing-suite filter
`ConfigTest.*:SmallMaxima/*:AllMaxima/*` (55 tests). The saved bytes were restored
in `finally`, `cmp` verified equality, and the restored source was rebuilt.
Neither break remains. To replay, copy the fixed file before editing and restore
that copy after each run; do not discard unfinished work with git checkout.

```text
test:        SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/0
break:       src/dashboard/panels/configPanel.cpp:1168
             setContextSize(i, std::min(static_cast<int>(std::lround(value)), m_entries[i].maxContext));
             -> setContextSize(i, std::min(static_cast<int>(std::lround(value/1024.0f))*1024, m_entries[i].maxContext));
command:     cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
             ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/0' --shots /mm/task/shots/step3-after
failed with: models()[0].contextSize and PUT body's context_size: expected 1, got 0 (slider remains finite and holds 1)
also failed: SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/1
             AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/0
             AllMaxima/ContextKeyboardTest.ArrowKeysSelectContextsInBothDirectionsAndSaveThem/1
             No others: 51 passed, 4 failed in the containing-suite run.
logs:        /mm/task/evidence/step3/rounding-{single,suite}.log
```

This specifically proves that simply fixing the zero notch count is insufficient:
the existing rounding still loses contexts below 512 in both pointer/control
callbacks and keyboard callbacks, including the actual saved request.

```text
test:        ConfigTest.SmallSupportedLimitsStayBelowTheDeviceFitFloor
break:       src/dashboard/panels/configPanel.cpp:1033
             maxContext=std::min(maxContext, std::max(fit.tight, 1024));
             -> maxContext=std::max(fit.tight, 1024);
command:     cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
             ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.SmallSupportedLimitsStayBelowTheDeviceFitFloor' --shots /mm/task/shots/step3-after
failed with: entries()[0].maxContext and slider->getMax(): expected 512, got 1024
also failed: none (54 passed, only this test failed in the containing-suite run)
logs:        /mm/task/evidence/step3/floor-{single,suite}.log
```

### Matched small-context fixture captures

Captured the Before from unchanged production before editing it, using
`SmallMaxima/SmallContextTest.SmallContextsOfferOnlyAutoAndTheSupportedMaximum/2`.
The same test captures After. Both are 1280x800, saved context 512, injected
supported maximum 512, the same fixture hardware/options/runtime catalog,
one startup model, and the initial Config scroll position. No held responses
are needed for this view. Both were opened and inspected.

- Before: `/mm/task/shots/step3-before/small-context.png`: label 0K,
  thumb at the left, unconstrained 308K/452K fit text.
- After: `/mm/task/shots/step3-after/small-context.png`: label 512,
  thumb at the right, supported fit limits both 512 in raw token counts.

Image-review skill consultation attempted with:

```sh
mm codex-ask 'Review these matched 1280x800 native dashboard fixture captures. First is Before, second is After, same model with injected max_context_size=512, saved context_size=512, and sufficient VRAM. Acceptance: After shows Context Size 512 (not 0K), thumb at the maximum, and fit text capped to 512 in raw token counts. All other layout and edits should be preserved. Look for unreadable text, clipping or an incorrect endpoint. Give PASS or FAIL and the one thing to fix.' -i /mm/task/shots/step3-before/small-context.png -i /mm/task/shots/step3-after/small-context.png
```

It exited 2 before starting consultation: `git add -A` failed because
`arbiterAI_config` points at inaccessible Git metadata under
`/home/caseymcc/.local/share/mastermind-native/worker-local/home/mastermind`.
This is the same existing master-mind issue #1050 and supported-review-route
question already reported in step 2; no answer was available on retry. No
independent visual verdict is claimed. Final image review remains for step 5.

### Step 3 validation after exact restoration

```sh
cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
./build/linux_x64_debug/dashboard/native/dashboard_tests --shots /mm/task/shots/step3-after
# 156 tests from 14 suites passed; exit 0 (91.683 seconds).
cmp src/dashboard/panels/configPanel.cpp /mm/task/evidence/step3/configPanel.pre-break.cpp
# exit 0: byte-for-byte restored after both independent narrow breaks.
git diff --ignore-submodules --check
# exit 0.
```

Full output: `/mm/task/evidence/step3/dashboard-green.log`. The first focused
55-test run also passed before adding and fixing the low-memory text assertion.
No intentional break remains in source or index. Both matching captures were
attached Before then After to the task finding. The project-wide build,
`arbiterai_tests`, connection-header/Overview polish and final independent
image-review retry remain for the following steps, per one-step-per-run scope.

## Step 4 — first connection and Overview polish

All three tests below were added and built before changing production code.
The unchanged-production baseline was commit `323b31c`. Each single selector
ran and failed at its own assertion; these were behavioral failures, with no
build or collection error. No intentional behavioral break was needed.
Build and native llvmpipe test commands ran directly in the project container,
following the mastermind skill's project-specific exemption for builds and CPU
tests. Persistent artifacts are under `$MM_TASK_DIR=/mm/task`.

```text
test:        DashboardTest.FirstHeldStatsConnectsFromAMutedConnectingHeader
break:       none; unchanged DashboardApp constructor called
             setConnected(false, "connecting...")
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.FirstHeldStatsConnectsFromAMutedConnectingHeader' --shots /mm/task/shots/step4-before
failed with: m_app->status(): expected "Connecting...", got "Disconnected: connecting..."
             status->getTextColor()==palette::muted: expected true, got false
also failed: DashboardTest.FirstHeldStatsFailureDisconnectsThenRecoversAndRefetchesVersion
             OverviewTest.MissingAndEmptyVariantsShowADash
logs:        /mm/task/evidence/step4/connecting-single.log
```

The test takes its screenshot before releasing any held replies. It then
releases the original successful stats snapshot and checks connected(), exact
Connected text, good color and one initial stats request.

```text
test:        DashboardTest.FirstHeldStatsFailureDisconnectsThenRecoversAndRefetchesVersion
break:       none; unchanged constructor as above
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.FirstHeldStatsFailureDisconnectsThenRecoversAndRefetchesVersion' --shots /mm/task/shots/step4-before
failed with: m_app->status(): expected "Connecting...", got "Disconnected: connecting..."
             status->getTextColor()==palette::muted: expected true, got false
also failed: DashboardTest.FirstHeldStatsConnectsFromAMutedConnectingHeader
             OverviewTest.MissingAndEmptyVariantsShowADash
logs:        /mm/task/evidence/step4/failure-single.log
```

The first held stats response is a 503 snapshot with error `server is starting`.
After delivery the test checks exact Disconnected text, bad color and false
connected(). A successful poll changes to Connected/good without redundant
version fetch on the first connection. A later failure/recovery re-fetches the
version on the following poll and shows v0.1.16 instead of v0.1.15.

```text
test:        OverviewTest.MissingAndEmptyVariantsShowADash
break:       none; unchanged renderModels used text(model, "variant", "-")
command:     ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='OverviewTest.MissingAndEmptyVariantsShowADash' --shots /mm/task/shots/step4-before
failed with: rowCells(overview().modelsTable(), 1)[1]: expected "-", got ""
also failed: DashboardTest.FirstHeldStatsConnectsFromAMutedConnectingHeader
             DashboardTest.FirstHeldStatsFailureDisconnectsThenRecoversAndRefetchesVersion
logs:        /mm/task/evidence/step4/variant-single.log
```

The fixture has one missing variant, one empty variant and one Q4_K_M. The
missing and nonempty controls pass on the baseline; the empty cell assertion
fails. The fixed implementation treats missing and empty variants identically.

No existing test was modified in this step. The existing
`OverviewTest.PerformanceAndMemoryCardsFromStatsHistoryAndSwaps` and table
assertions remain intact while the duplicated stat-write lookup loops move
into the private `setStat(name, value)` helper beside `stat()`. Unknown names
still produce no write; the getter still returns an empty string.

The `also failed` lists above are measured from this unchanged-production
containing-suite command, not inferred:

```sh
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.*:OverviewTest.*' --shots /mm/task/shots/step4-before
# Exit 1: 70 tests, 67 passed, precisely the three new tests failed.
# /mm/task/evidence/step4/baseline-suites.log
```

### Matched connection and variant captures

Before images were captured before production edits using the new tests on
the unchanged-production binary. The fixed binary uses the same tests and
fixtures for After. Both pairs were opened and inspected at the same 1280x800
viewport; no other input or layout change was observed.

- `/mm/task/shots/step4-before/initial-connection.png` and
  `/mm/task/shots/step4-after/initial-connection.png`: same first-connection
  scene, all first replies held, including `/api/stats`. Before has a red
  Disconnected: connecting... header; After has muted Connecting....
- `/mm/task/shots/step4-before/overview-variants.png` and
  `/mm/task/shots/step4-after/overview-variants.png`: same stats fixture with
  model 0's variant removed, model 1's variant empty and model 2's Q4_K_M.
  After adds the missing dash for model 1 and preserves the other cells.

Both pairs were attached to task findings Before then After. Independent
image review was attempted via the installed image-review skill:

```sh
mm codex-ask 'Review these matched native dashboard fixture screenshots at 1280x800. Images 1/2 are Before/After with all first replies held, including first stats. After must show exactly Connecting... in muted gray at upper right, not red Disconnected: connecting.... Images 3/4 are Before/After of Overview with one missing variant, one empty variant and one Q4_K_M. After must show a dash for both missing/empty variants, preserving Q4_K_M and other layout/values. Look for clipping or unintended changes. Give PASS or FAIL and one thing to fix.' -i /mm/task/shots/step4-before/initial-connection.png -i /mm/task/shots/step4-after/initial-connection.png -i /mm/task/shots/step4-before/overview-variants.png -i /mm/task/shots/step4-after/overview-variants.png
```

It exited 2 before consultation: `git add -A` failed in `/app`, with
`Invalid path '/home/caseymcc/.local/share/mastermind-native/worker-local/home/mastermind': No such file or directory`
and `git status --porcelain=2 failed in submodule arbiterAI_config`.
This is the same existing issue #1050; the supported-review-route question
from step 2 remains unanswered (`mm messages` empty this run). No independent
verdict is claimed. Retry at step 5 final validation; no Git metadata changes
or review-guard bypass were made.

### Step 4 validation

```sh
cmake --build build/linux_x64_debug/dashboard/native --target dashboard_tests -j 4
# Exit 0.
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='DashboardTest.*:OverviewTest.*' --shots /mm/task/shots/step4-after
# Exit 0: all 70 tests from 2 suites passed (92.485 seconds).
# /mm/task/evidence/step4/green-suites.log
./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='OverviewTest.MissingAndEmptyVariantsShowADash' --shots /mm/task/shots/step4-after
# Exit 0; matching variant capture for review while containing suites ran.
git diff --ignore-submodules --check
# Exit 0.
```

No deliberate break was introduced in this step. Production and test diffs
were inspected before staging, and the staged diff checked before commit.
The full project build, full dashboard binary and full arbiterai_tests remain
for step 5, per the one-step-per-run instruction.

## Step 5 — final evidence audit

Audited the complete diff from `e398b4c` through `259ce38`, including test
function bodies rather than surrounding fixture declarations. There are
16 new test definitions (29 cases after parameter expansion) and two modified
existing tests. Every one has an exact selector, observed assertion values,
single-test command and measured containing-suite failure set above.
The two modified tests are
`ConfigTest.ContextNoteShowsTheFitOnTheChosenDevices` and
`ConfigTest.OnlyAnUnfinishedCatalogRequestSaysLoading`. The existing
`AMissingCatalogSaysSoAndIsAskedAgain` test was deliberately left unchanged:
its catalog retry assertions still express the aggregate completion contract.
The audit inventory is `/mm/task/evidence/step5/test-audit.txt`.

Reviewed the production diff and the four recorded deliberate breaks:
catalog in-flight guard, Config tab-entry refresh, and both small-context
rounding/device-floor checks. The guards and fixes are present in the final
source; no deliberate break remains. No test was added or modified in step 5.
No server/API, dependency pin, submodule, or unrelated source change is part
of the branch.

All four saved Before/After pairs are 1280x800 PNGs under 105 KB each.
Opened the three required pairs again during final validation:

| View | Before | After | Visible result |
|---|---|---|---|
| Small context | `shots/step3-before/small-context.png` | `shots/step3-after/small-context.png` | 0K and left thumb become 512 and right thumb; both supported fit limits become 512 |
| First connection | `shots/step4-before/initial-connection.png` | `shots/step4-after/initial-connection.png` | Red Disconnected: connecting... becomes muted Connecting... while all first replies remain held |
| Cross-tab override | `shots/step2-before/cross-tab-override.png` | `shots/step2-after/cross-tab-override.png` | Stale 120.0 GB / 87.2 GB free becomes 64.0 GB / 58.6 GB free, with overridden marker and Clear |

Paths in the table are relative to `$MM_TASK_DIR=/mm/task`, which is
persistent across task runs. The fixtures, held replies, scroll positions
and capture commands are recorded in the corresponding step above.
Screenshots remain outside Git and were attached Before then After.

Retried the image-review skill's independent consultation on all three
required pairs with six `-i` arguments in table order. The prompt described
each expected change and asked for PASS/FAIL per pair, clipping and unintended
changes. It again exited 2 before starting the consultation:

```text
mm codex-ask: `git add -A` failed in /app: fatal: Invalid path '/home/caseymcc/.local/share/mastermind-native/worker-local/home/mastermind': No such file or directory
fatal: 'git status --porcelain=2' failed in submodule arbiterAI_config; not starting the consultation
```

This is existing deployment issue #1050. Sent another `mm ask` requesting
the expected metadata mount or a supported review route. No independent
visual verdict is claimed; no metadata changes or guard bypass were made.

### Final full validation (2026-12-13)

Ran the three required commands directly in the project container, using the
installed mastermind skill's explicit exemption for builds and CPU tests.
The native dashboard harness forces llvmpipe. No GPU inference was run.

```sh
./build.sh
# Exit 0; native and web dashboards built, assets embedded, server/tests linked.
./build/linux_x64_debug/dashboard/native/dashboard_tests --shots "$MM_TASK_DIR/shots/after"
# Exit 0: 159 tests from 14 suites passed (132.014 seconds), no skips/failures.
./build/linux_x64_debug/arbiterai_tests
# Exit 0: 894 tests from 120 suites (83.465 seconds).
# 757 passed, 137 skipped, no failures.
git diff --ignore-submodules --check
git diff --staged --ignore-submodules --check
# Both exit 0.
```

Logs are `/mm/task/evidence/step5/{build,dashboard,arbiterai}.log`. Test stdout
was saved with `tee` and `pipefail`; stderr remained live. The build emitted
the existing linker warning about `QgemmU8S8KernelAvx2.S.o` lacking
`.note.GNU-stack`. The arbiterai skips report unavailable GPUs, external
services or model fixtures; no task-caused or unrelated test failure occurred.
No model files or running server were supplied to enable those integration
cases.

All four After images generated by this final full dashboard run are
byte-for-byte identical to their inspected step-specific After images.
The final reports use `shots/after/` for After. Before images remain the
original unchanged-production captures described above. No source/test
changes were needed after the full build, and no intentional break remains.
Only this validation record changed in step 5.
