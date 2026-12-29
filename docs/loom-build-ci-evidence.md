# Loom build/CI evidence (task 1141, step 14)

Baseline: `be11098`. This step changes build selection, CI, test orchestration
and one build-dependent download-capability assertion. Native adapter, package
cards, weights, numerical code and learned-model oracles are unchanged.
The source/runtime/package and worker qualification boundaries remain those in
[the complete matrix report](loom-matrix-qualification.md). In particular, the
previous unlocalized text `UNAVAILABLE`/readiness observations are not fixed or
explained by this CI work.

The native setup was rerun with its checked source/archive and dependency cache
into `/mm/task/step14-native-prefix`. It produced the same
`libarbiter_loom_native.so.0.9.0` SHA256:
`412ae08a964762387d2f0a514771308d4c04a3df91d24d68f623c4b01456412e`.
Adapter 0.9.0 / ABI 1, system
`e2c41a720363911c04606ce0f4417e2d55630352`, library
`8966651c36f2895cd53ac904e32954f9213a4c55`. This was checked cache reuse,
not a cold network/toolchain installation. No deployment was stopped.

## Execution record

Commands run directly inside the supplied project container:

```sh
mm run --lock gpu -- ./scripts/checkLoomBuild.sh enabled \
  /mm/task/krea-upstream-stable/native-prefix
mm run --lock gpu -- ./scripts/checkLoomInstalled.sh \
  /mm/task/krea-upstream-stable/relocated-native /mm/task/step14-installed-on
source /mm/task/step11-env.sh
python3 scripts/runLoomQualification.py --mm-lock gpu \
  --output /mm/task/step14-evidence/native-matrix-fixed
```

The initial enabled build and selected suite passed 358/358. Installed ON checks
passed the real host smoke, four ABI tests and all six facade C++17 compilations
without native/upstream include paths. The installed embedding executable
passed the independent publisher/native references, prefixes, ordering,
cohort/token bounds, replay, device failure/recovery and two residencies.
Separate installed lifecycle execution passed two real NPU load/retire cycles.

The final expanded selections retain pure runtime-option, scheduling and
telemetry coverage in every build mode. Using the freshly installed
`/mm/task/step14-native-prefix`, Loom ON / llama ON passed 418/418 selected tests,
and Loom ON / llama OFF passed 305/305. Both configurations build the complete
selected target set through `./build.sh`, rather than only `--target arbiterai`.
The relocated installed OFF library also passed host smoke, all four ABI checks,
all six isolated C++17 facade compilations and the full real NPU embedding
consumer. The latter repeated the independent publisher/native references and
two residencies without llama.

Final Loom OFF / llama ON regressions passed 358/358. The disabled archive and
test executable contain no native Loom undefined symbols or dynamic dependency.
Running the strict model runner against that actual disabled executable failed
as required: `Text: expected exactly one case, found 0`, with an incomplete
summary and zero completed rows. Restored runner-contract tests passed 5/5.
The primary build is left Loom OFF, llama/server/VibeVoice/Sherpa ON, with the
temporary discovery-disable diagnostic option removed.

The final build sequence is:

```sh
mm run --lock gpu -- ./scripts/checkLoomBuild.sh enabled /mm/task/step14-native-prefix
mm run --lock gpu -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_VIBEVOICE=OFF
mm run --lock gpu -- ./scripts/checkLoomBuild.sh no-llama /mm/task/step14-native-prefix
mm run --lock gpu -- ./scripts/checkLoomInstalled.sh \
  /mm/task/step14-native-prefix /mm/task/step14-installed-off
source /mm/task/step11-env.sh
mm run --lock gpu -- /mm/task/step14-installed-off/consumer/installed_loom_embedding \
  "$ARBITERAI_LOOM_OWNER_PACKAGE" "$ARBITERAI_LOOM_OWNER_REFERENCE" \
  "$ARBITERAI_LOOM_EMBEDDING_REFERENCE"
mm run --lock gpu -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_LLAMA=ON -DARBITERAI_BUILD_SERVER=ON -DARBITERAI_ENABLE_VIBEVOICE=ON
mm run --lock gpu -- ./scripts/checkLoomBuild.sh disabled
```

The corrected strict runner completed all nine required rows, with no missing
or skipped cases: Text, Vision, Embedding, Recognition, Synthesis, Image, Owner,
Lifecycle and CrossModality. Its `summary.json` reports `status="passed"`.
Original text/vision, embedding, transcript, acoustic/intelligibility and all
three Krea RGB references passed unchanged. The mixed GPU/NPU lifecycle also
passed. The captured 384 PNG is byte-identical to step 13
(`414e02469ab9c2db548ced2e880d17cdbdbc632bf20d76491614b357b26e2b29`);
image-review PASS confirms a recognizable fox in snow without visible corruption.
All nine captured PNG files are retained as evidence reference
`arbiterai-loom-step14-images` (`mm ref get arbiterai-loom-step14-images`);
the task attachment includes logs/XML, media hashes and the representative PNG.

The first all-row attempt is retained separately as `native-matrix`: four rows
passed, then synthesis failed saving evidence because the new runner assigned
an audio output directory without creating it. Two synthesis/replay cycles and
the first independent ASR result had succeeded; that is not a complete synthesis
qualification. The runner correctly returned failure and an incomplete summary.
The missing-directory regression was added first and failed at its own
filesystem assertion before the fix. The runner now creates image/audio
directories before starting any process; the complete attempt uses a fresh
directory. This was an orchestration fix, not a native numerical change.

Other negative checks: missing assets fail before process execution; a zero-exit
binary that produces no test XML fails with an incomplete summary. Explicit
server-ON/llama-OFF configuration fails before dependency discovery with
`The HTTP server requires ARBITERAI_ENABLE_LLAMA=ON` and the OFF-server remedy.
YAML and workflow inline Python parse successfully. GitHub-hosted/self-hosted
jobs were not dispatched: this branch is not pushed. Local commands exercise
their build/test operations; runner/environment provisioning is described in
[the CI guide](loom-build-ci.md).

The full llama-OFF attempt with the other default providers ON exposed
VibeVoice's separate missing static ggml dependency closure. It is recorded as
issue 1143, with the complete link command/diagnostics in reference
`r57798-task-step14-evidence-no-llama-final.log`. That provider/port is unchanged;
the isolated Loom/llama-OFF check explicitly selects `ARBITERAI_ENABLE_VIBEVOICE=OFF`.
Default llama-ON enabled/disabled checks retain VibeVoice ON. This limitation
does not remove Loom's native Pocket TTS service.

## Observed-failure records

All four runner mutations were repeated against the final source and the
five-test containing suite. Each single test and full suite failed at the named
assertion; no other test failed. Exact restoration was verified byte-for-byte;
the restored five-test suite passes. These tests validate orchestration with
owned files/XML and a mocked executable boundary; they do not establish native
model accuracy. Native model checks remain the unchanged real C++ fixtures.

```text
test: LoomQualificationRunnerTests.test_accepts_all_nine_exact_completed_rows
break: scripts/runLoomQualification.py:49, returned "result": "passed" -> "rejected"
command: python3 scripts/loomQualificationTests.py LoomQualificationRunnerTests.test_accepts_all_nine_exact_completed_rows -v
failed with: AssertionError: 'rejected' != 'passed' (all nine row subcases)
also failed: none; python3 scripts/loomQualificationTests.py -v ran all five tests

test: LoomQualificationRunnerTests.test_rejects_nonzero_process_exit_even_with_passing_xml
break: scripts/runLoomQualification.py:37, if exit_code != 0 -> if exit_code < 0
command: python3 scripts/loomQualificationTests.py LoomQualificationRunnerTests.test_rejects_nonzero_process_exit_even_with_passing_xml -v
failed with: AssertionError: ValueError not raised (exit 7 was accepted)
also failed: none; full five-test suite run with the same mutation

test: LoomQualificationRunnerTests.test_rejects_absent_duplicate_or_wrong_test
break: scripts/runLoomQualification.py:45, case.get("name") != CASES[row] -> False
command: python3 scripts/loomQualificationTests.py LoomQualificationRunnerTests.test_rejects_absent_duplicate_or_wrong_test -v
failed with: AssertionError: ValueError not raised (OtherTest was accepted)
also failed: none; full five-test suite run with the same mutation

test: LoomQualificationRunnerTests.test_rejects_skip_failure_and_unexecuted_cases
break: scripts/runLoomQualification.py:47, or list(case) -> or False
command: python3 scripts/loomQualificationTests.py LoomQualificationRunnerTests.test_rejects_skip_failure_and_unexecuted_cases -v
failed with: AssertionError: ValueError not raised (skipped child was accepted)
also failed: none; full five-test suite run with the same mutation

test: LoomQualificationRunnerTests.test_creates_audio_and_image_directories_before_native_execution
break: test first against runner before mkdir for images/audio was implemented
command: python3 scripts/loomQualificationTests.py LoomQualificationRunnerTests.test_creates_audio_and_image_directories_before_native_execution -v
failed with: AssertionError: False is not true : SYNTHESIS evidence directory must exist before native execution
also failed: none; full five-test suite ran before the implementation fix

test: ArbiterAITest.SupportModelDownload
break: src/arbiterAI/arbiterAI.cpp:147, supportModelDownload's #ifdef ARBITERAI_ENABLE_LLAMA -> #if 1
command: mm run --lock gpu -- /mm/task/step5-no-llama-build/arbiterai_tests --gtest_filter=ArbiterAITest.SupportModelDownload
failed with: ai.supportModelDownload("llama") Actual: true, Expected: false
also failed: none; --gtest_filter='ArbiterAITest.*' ran ten tests, nine passed
restoration: exact original source restored; rebuilt; all ten passed

test: checkLoomInstalled.PublicCxx17Headers
break: CMakeLists.txt:387, target_link_libraries(arbiterai PRIVATE ArbiterLoomNative::Adapter) -> PUBLIC
command: python3 /mm/task/step14-evidence/check-consumer-includes.py /mm/task/step14-exports-final-prepare/consumer/compile_commands.json
failed with: AssertionError: Native/upstream include path leaked to facade consumer; installed_loom_lifecycle acquired -isystem .../relocated-native/include/arbiter-loom-native
also failed: none; mm run --lock gpu -- ./scripts/checkLoomInstalled.sh /mm/task/krea-upstream-stable/relocated-native /mm/task/step14-exports-final-suite compiled all consumers, passed host smoke and all four ABI tests, then failed only this assertion
restoration: exact original CMake bytes restored and reconfigured; original ON consumer metadata passes the same isolated assertion
```

`check-consumer-includes.py` is an exact extraction of the installed-check
script's inline Python, retained in task evidence to replay the selected check
alone. The mutation includes a successful configure, compilation, link and
native host execution; it is not a build/import failure.

Only compilation guards changed in
`LoomLifecycleTests.ResidencyReportsOnlySuccessfulLoadAndRealRetirement` and
`RequestLimitsStartupTest.InvalidConfigFailsNormalAndSelfTestBeforeInitialization`.
Their runtime assertions are unchanged: the JSON route assertion needs a built
server, and the startup test needs an actual server executable. A runtime
mutation does not establish these compile-selection conditions; default
server-enabled runs retain the checks, while the complete no-server build proves
their intentional absence. The lifecycle test's existing runtime falsification
remains in [step 5 evidence](loom-lifecycle-evidence.md).
The same compile-only rationale applies to `RuntimeOptionsHttpTest.*`, the
llama-specific SlotEngine subcheck within
`RequestSchedulingTest.UsefulBatchChargesPeersAndClearsLifecycle`, and the
`TelemetryCollectorTest.*` fixture's conditional runtime reset. Only
`SnapshotContainsLoadedModels`, `SnapshotActiveRequests` and
`SwapModelRecordsTelemetry` require the absent llama runtime. Their assertions
are unchanged. All remaining scheduling, telemetry and runtime-option registry
tests stay compiled and run in the no-llama target, with explicit required-suite
checks in the runner; no blanket test-file exclusion hides these checks.
Suite-presence checks are discovery/manifest assertions, not new inference tests.
`checkLoomBuild.DisabledNativeDependencies` inspects undefined archive symbols
and dynamic dependencies with `nm`/`ldd`. It has no application runtime branch
to mutate: the disabled target excludes the adapter sources and discovery.
Its evidence is the successfully built disabled artifacts and their inspected
dependency lists; enabling the entire native target would not be a narrow
runtime falsification. This check and the required-suite manifest checks are
explicit exceptions to runtime mutation, rather than learned-model tests.
No native learned fixture or quality tolerance changed in this step; prior
per-test falsification records still apply.
