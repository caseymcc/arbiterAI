# Server-disabled test linkage review fix

Baseline: `be9c1db`, task 1141 step 18. The review found that
`ARBITERAI_ENABLE_LLAMA=ON`, `ARBITERAI_BUILD_SERVER=OFF` compiled llama
tests that call route/accounting helpers but omitted their implementation.

The unchanged baseline reproduced the link failure with:

```sh
mm run --lock gpu -- bash -c '
  cmake -S . -B build/linux_x64_debug -DARBITERAI_BUILD_SERVER=OFF &&
  cmake --build build/linux_x64_debug --target arbiterai_tests -j 4'
```

Exit 1 included undefined references from `localImageEntryTests.cpp:220`
to `handleChatCompletions`, from `chatCompletionUsageTests.cpp` to
`localChatCompletionAccounting`/stream helpers, and from
`llamaProviderTests.cpp` and `modelSchedulingTests.cpp`. The baseline also
exposed `modelRuntimeTests.cpp` references to `handleGetStats`,
`handleGetLoadedModels` and `loadedModelToJson`.

The test target now includes `routes.cpp`, its integration suites and
`ARBITERAI_TEST_SERVER_ROUTES` whenever llama is enabled. This keeps all
callers linked and preserves their assertions with the server executable
disabled. `ARBITERAI_BUILD_SERVER` controls the executable and startup tests
that invoke that executable. Llama-OFF still excludes the llama-dependent
route implementation. No production inference, native adapter, package,
runtime assertion or quality tolerance changes. The first fixed build exposed
the two `ServerSessionCacheTest` startup cases' unguarded dependency on
`ARBITERAI_SERVER_TEST_BINARY`. Only that startup helper/case block is now
guarded by the presence of the executable, matching `requestLimitsTests.cpp`;
all cache parsing, live route and slot telemetry cases stay compiled.

`scripts/checkLoomBuild.sh no-server` selects Loom OFF / llama ON / server
OFF. Every llama-enabled mode now also runs the affected deterministic
accounting, llama-control and scheduling suites and requires their discovery,
along with local-image coverage. Regular CI runs this mode and then restores
the server-enabled build before later checks and packaging.

## Test evidence scope

No runtime assertion or runner-contract test was added or modified.
`checkLoomBuild.NoServerLinkage` and its required-suite manifests are
build/discovery checks: their behavior is CMake source selection and symbol
resolution, with no application runtime branch to mutate. The baseline
compile/link diagnostic above is the observed build regression, **not**
runtime-test falsification. Existing runtime assertions retain their earlier
failure recipes in [the evidence index](loom-evidence-index.md).
`LoomLifecycleTests.ResidencyReportsOnlySuccessfulLoadAndRealRetirement`
and `RuntimeOptionsHttpTest.*` now retain their existing route checks in
llama-ON/server-OFF too; their assertions are unchanged.
`ServerSessionCacheTest.InvalidStartupCapFailsBeforeInitializationInNormalAndSelfTestModes`
and `ServerSessionCacheTest.SelfTestAppliesTheConfiguredCapAndDefaultsOff`
only changed their compile guard. They execute the server application and
cannot run when it is not built. A runtime mutation cannot establish this
source-selection condition; they are explicit compile-only exceptions and
are run unchanged in the server-enabled verification.

The added CI steps were exercised locally through their actual build scripts.
The workflow YAML and shell syntax were checked; no remote workflow was
dispatched and the branch was not pushed.

## Verification results

The final command/results record is retained on the task with raw logs and
the complete native runner XML. All jobs run directly inside the project
container, with a separate `mm run --lock gpu` for each build/test/installed
execution and each native qualification row.

| Build / check | Observed result |
| --- | --- |
| Loom OFF / llama ON / server OFF, full `./build.sh` and expanded regressions | 423/423; no native symbols or dynamic dependency |
| Loom ON / llama ON / server ON, full build and expanded regressions | 489/489 |
| Loom ON / llama ON / server OFF, full build and Loom/affected suites | 221/221; no server executable target, route macro retained, executable macro absent |
| Loom ON / llama OFF / server OFF / VibeVoice OFF, full build and selected regressions | 308/308 |
| Final Loom OFF / llama ON / server ON / VibeVoice ON, full build and expanded regressions | 426/426; no native symbols or dynamic dependency |
| Relocated installed C++17 consumers, llama ON and OFF | Native host smoke, 4/4 ABI tests, all six facade consumers compile without upstream headers in each mode |
| Actual installed NPU embedding consumer, llama ON and OFF | Full reference/order/prefix/cohort/rejection/replay/device recovery suite passes across two residencies in each mode |
| Strict runner contract tests | 5/5 |
| Shell syntax, workflow YAML and changed documentation links | Pass |
| Current complete native matrix | **Incomplete**, failures below; step 19 remains open |

The primary build is left Loom OFF with llama, server, VibeVoice, Sherpa and
tests ON. The temporary `CMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative`
diagnostic setting was removed. No deployment was stopped or evicted.

The first two fresh strict runner attempts stopped at text:
`loomNativeOwnerTests.cpp:276` expected `Success` (0), received
`GenerationError` (8), with `UNAVAILABLE` and three additional `UNAVAILABLE`
messages. Their incomplete summaries, XML and logs are retained as
`native-matrix` and `native-matrix-repeat`; neither is counted as a pass.
This repeats the earlier unlocalized readiness symptom. Diagnostic installed
NPU embeddings and GPU recognition passed, each across two residencies, and
the scoped `mbind` probe succeeded. After-failure observations recorded
`MemAvailable=42603508 KiB`, GTT used `52178898944` bytes and VRAM used
`1126002688` bytes; these do not identify the failure's cause or guarantee
allocatable memory. The all-row attempt after diagnostics uses a new evidence directory
and unchanged executable, packages, adapter and oracles.

That third attempt (`native-matrix-after-diagnostics`) passed text, vision,
embeddings, recognition and synthesis, then failed image generation at
`loomNativeOwnerTests.cpp:528`: `qualifyLoomImage` threw
`native image facade returned 8` (`GenerationError`). The first residency
passed all three publisher RGB references, data-URL, changed-seed/prompt and
device recovery checks. The failure was in the first request of the second
residency; no RGB oracle mismatch was reported. Owner, lifecycle and
cross-modality rows were not reached. This attempt is also incomplete.
The 384 reference PNG is byte-identical to the prior qualified image
(`414e02469ab9c2db548ced2e880d17cdbdbc632bf20d76491614b357b26e2b29`);
image-review returned PASS for the recognizable fox in snow without visible
corruption. That validates the displayed sample, not the failed full row.

The isolated Loom-ON/llama-OFF/server-OFF comparison run
(`native-matrix-no-llama`) also stopped at the first text assertion with
`GenerationError` and four `UNAVAILABLE` messages. This is not a failure
unique to the llama-enabled executable. No further native retries were made.
The available diagnostics do not localize preparation versus execution or
establish a cause for either failure. **Current all-row qualification remains
incomplete.** Step 19 was added to diagnose the observed failures and restore
a strict complete pass within the agreed native scope; the task is not
reported complete on the strength of historical passes.

The native adapter remains 0.9.0 / ABI 1, DSO SHA256
`412ae08a964762387d2f0a514771308d4c04a3df91d24d68f623c4b01456412e`.
The [original qualification boundaries and unresolved readiness
observations](loom-matrix-qualification.md) remain in force. Passing repeats
do not diagnose the earlier native text `UNAVAILABLE` or first-GPU delay,
establish coexistence, or turn workspace/backing thresholds into total-memory
guarantees. The unrelated VibeVoice llama-OFF static ggml closure (issue 1143)
is still explicitly excluded from the isolated no-llama build.
