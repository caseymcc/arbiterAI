# Loom residency selection review fix

Task #1141, review item 1, step 16. Reviewed base: `636b7e4`.

The controller previously admitted requests using only the model ID. Between
`load(model)` and `submit(model.model, ...)`, unloading A and loading a different
selection B under the same ID allowed A's serialized request to reach B's native
owner.

The private `submit` API now takes the validated `ModelInfo`. While holding the
lifecycle mutex, it checks the provider, mode and complete serialized Loom
options, then enqueues on that owner before releasing the mutex. This includes
package/card, service/preset/variant/programs, device and every resource bound.
A mismatched selection returns `ModelNotLoaded` with a diagnostic and never
calls the replacement owner. Text (including vision and streaming), embeddings,
recognition, synthesis and image generation all pass their validated selection.
Reloading an identical selection is permitted; this is an atomic selection
check rather than a requirement to retain the original residency generation.
There are no public facade, native ABI, SDK or package changes.

## Observed test-first failure

The regression was added and built before changing controller/provider code.
Its original call sites used the existing name-only API; they now pass the same
fixture `ModelInfo`, as required by the corrected private API.

```text
test: LoomLifecycleTests.StaleSelectionCannotReachReplacementResidency
break: unchanged 636b7e4 admission behavior; add the regression first
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomLifecycleTests.StaleSelectionCannotReachReplacementResidency
failed with: stale.code expected ModelNotLoaded(10), got Success(0);
             callbacks expected0, got1; replacement backend calls expected0, got1;
             subsequent current-selection call expected1 cumulative call, got2
also failed: none; --gtest_filter='LoomLifecycleTests.*' ran6 tests:5pass/1fail
```

Both device (`xdna://0?columns=8` to `xdna://1?columns=8`) and bound
(`maxQueue=1` to `maxQueue=0`) subcases observed those assertion failures.
The test sequences lifecycle operations deterministically at the vulnerable
gap; it needs no learned weights, native device or scheduling delay. It also
requires the replacement's own request to succeed, guarding against a blanket
admission refusal.

The existing tests below change only their submission argument from
`model.model` to the same fixture's `model` (and likewise `next.model` to `next`).
Their assertions, fixtures, callbacks and learned oracles are unchanged. Their
original observed-failure recipes and exact restoration remain in
[lifecycle evidence](loom-lifecycle-evidence.md) and
[cross-modality evidence](loom-cross-modality-lifecycle-evidence.md), and were
replayed during review (task attachment 4533):

- `LoomLifecycleTests.ResidencyReportsOnlySuccessfulLoadAndRealRetirement`
- `LoomLifecycleTests.FailedPreparationRetainsUnreportedResidencyUntilReleaseRetry`
- `LoomLifecycleTests.ShutdownSealsAdmissionDrainsAndCanRestart`
- `AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/0`
  through `/5`
- `AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/0`
  through `/5`
- `LoomNativeCrossModalityQualification.DISABLED_QueuedCancellationSwitchingAndShutdown`

The new regression is the additional failure evidence for the selection
contract. No deliberate product mutation is retained.

## Verification

Commands run directly in the project container under per-job `gpu` locks:

```sh
cmake -S . -B build/linux_x64_debug -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR=/mm/task/step15-native-prefix/lib/cmake/ArbiterLoomNative \
  -DARBITERAI_BUILD_SERVER=ON
./build.sh
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter=LoomLifecycleTests.StaleSelectionCannotReachReplacementResidency
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='Loom*:AllServices/LoomCrossModalityTests.*'
source /mm/task/step11-env.sh
./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNativeCrossModalityQualification.*'
./scripts/checkLoomBuild.sh enabled /mm/task/step15-native-prefix
./scripts/checkLoomBuild.sh disabled
cmake -S . -B build/linux_x64_debug -UCMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative
```

Observed results: the fixed regression passes, all **66/66** deterministic Loom
checks pass, and the broader enabled library/examples/server build and selected
regressions pass **419/419**. The unchanged native lifecycle fixture passes
**1/1**, executing text, NPU embedding, vision, recognition, speech, image, then
NPU embedding again in one process, with queue/gate/unload/shutdown and actual
retirement checks. It denies network and executable launches before native
execution. It is an ownership check, not a new all-nine-row quality run.
The previous full learned-reference qualification remains indexed separately.
The default Loom-disabled build and selected regressions pass **358/358**;
the script also checks that the static library has no native Loom references
and the test executable has no native Loom dependency. The primary build is
left with Loom OFF and llama/server/VibeVoice/Sherpa ON, without the temporary
find-package-disable diagnostic flag.

The native adapter remains 0.9.0 / ABI 1, with unchanged DSO SHA256
`412ae08a964762387d2f0a514771308d4c04a3df91d24d68f623c4b01456412e`.
No deployment was stopped or evicted. Existing readiness, memory and indefinite
retirement caveats remain unchanged.

Raw logs and the prior-base test-first patch are in the step-16 task attachment.
The other two required review fixes (explicit completion controls and the
server-disabled test build) remain separate open steps.
