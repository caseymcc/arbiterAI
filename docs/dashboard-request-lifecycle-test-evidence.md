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
