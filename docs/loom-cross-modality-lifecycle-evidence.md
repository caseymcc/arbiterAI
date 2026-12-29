# Loom cross-modality lifecycle evidence

Task #1141, step 12. This extends the modality-specific evidence with adversarial
ownership checks. The final all-row qualification, build/CI integration and
complete feature documentation remain steps 13–15.

## Changes

Each facade retains one stateless Loom translator. Facade calls and ChatClients
hold owning `shared_ptr` handles through result delivery and after shutdown.
The process-wide `LoomController` owns the native residency and drains it
independently. A translator holds no native host, device or package resources;
retaining it preserves diagnostics and permits safe rejection after shutdown.
The private facade dispatcher retains an owning Loom handle throughout each
call. Public headers remain C++17 and contain no upstream types.

Text completion stages its final response until the native call returns
successfully. A final callback followed by a terminal error leaves text,
reasoning and finish reason empty and usage unavailable (`-1`). Incremental
stream chunks already delivered remain observable, with the terminal error
returned to the caller.

The native adapter remains **0.9.0 / ABI 1**. There are no native source,
visibility, kernel, numerical or package/reference changes in this step.
The pinned source and preparation obligations remain those in
[the stable-runtime evidence](loom-image-stable-control.md).

## Deterministic ownership coverage

`AllServices/LoomCrossModalityTests` instantiates each check for text, vision,
embedding, recognition, speech and image declarations. These are **synthetic
prepared cards and a controlled backend**, with no learned weights or device
execution. They exercise the real declaration validator, controller, owner,
queue, callbacks and compute gate:

- One active command and one queued command; the third is refused immediately.
- Gate closure and reopening invalidate the accepted epoch. The queued command
  never enters the backend.
- A failed real-retirement attempt preserves ownership and reporting, blocks a
  replacement residency, and allows explicit retry. The next model executes
  only after successful retirement.
- Shutdown seals admission, drains both accepted commands in order and retains
  callbacks and loaded reporting until collection and actual retirement.
  Reentrant lifecycle calls fail rather than waiting on their own worker.
- Shutdown/start and the selected model's identity remain deliberate.

Two text tests establish owning provider handles through shutdown/restart and
atomic publication of committed text/usage. Existing suites continue to cover
direct ChatClient gate admission, wait-callback cancellation, partial-stream
errors, configuration removal and modality-specific output validation.
A controller test combines failed preparation with failed release: its
unprepared residency stays owned and blocks replacement, is never advertised
as loaded, and retires on shutdown retry before restart.

Select the parameterized suite explicitly when using a `Loom*` filter:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='Loom*:AllServices/LoomCrossModalityTests.*'
```

## Real native lifecycle fixture

`LoomNativeCrossModalityQualification.DISABLED_QueuedCancellationSwitchingAndShutdown`
uses the prepared text, NPU embedding, vision, recognition, synthesis and image
packages, then returns to NPU embeddings in the same process. It holds each
native callback while queuing a pre-cancelled second command, checks immediate
capacity refusal, closes and reopens the compute gate, and alternates facade
unload and shutdown. Reporting remains present during retirement, native
callback captures retire, queued output is never delivered, and model and
telemetry reports are empty after retirement.

This fixture checks real native ownership and lifecycle, **not learned output
quality**. The eight existing native qualification suites supply the unchanged
learned references and modality-specific tolerances. The fixture denies
`socket`, `connect`, `execve` and `execveat` before creating a native host and
uses owned configuration fixtures with sync disabled.

| Row | Device | Context | Managed device allowance |
| --- | --- | ---: | ---: |
| Text | `amdgpu://0` | 512 | 32768 MiB |
| Embedding | `xdna://0?columns=8` | 128 | 2048 MiB |
| Vision | `amdgpu://0` | 1024 | 32768 MiB |
| Recognition | `amdgpu://0` | 512 | 2048 MiB |
| Synthesis | `amdgpu://0` | 512 | 2048 MiB |
| Image | `amdgpu://0` | 512 | 28672 MiB |
| Embedding return | `xdna://0?columns=8` | 128 | 2048 MiB |

All rows use workers 4, concurrency 1, queue 1, residency 1 and retained input
allowance 16 MiB. Exact service/preset/variant/program selections are explicit
in the runner and match the preceding modality evidence. Managed allowances
and the image workspace bound are not total process/device-memory guarantees.

Native work is cancelled at a safe owner checkpoint. A final callback can
already be past the last native checkpoint, in which case successful completion
is valid. A terminal native cancellation seals that residency; an accepted
queued command then returns `ModelNotLoaded` without invoking the backend.
Otherwise its pre-admission cancellation returns `Cancelled`. In either case
the queued callback count must remain zero. Accepted device segments,
synchronous preparation and CPU encoding must retire before their owners are
released. This establishes no hard wall-clock bound on those segments.

With all package paths and the recognition reference prepared as described by
their modality evidence:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNativeCrossModalityQualification.*'
```

Missing packages/references and unavailable devices fail; there are no skips,
downloads or service fallbacks. Fresh host/driver/memory inventory and the
final all-row qualification report belong to step 13.

## Diagnostic history

The first standalone cross-modality invocation did not finish its first GPU
text row. Its log predates the explicit loading/prepared/callback stage
messages, so it does **not** establish whether the delay was preparation or
inference. The agent stopped only its own test PID 1273 with SIGTERM after
179 seconds. This was an inconclusive diagnostic run, not an assertion failure
or falsification. Its log, process status and GPU fdinfo are retained.

A subsequent diagnostic invocation used a task-local signal/backtrace helper
and completed all seven residency turns in 95130 ms. A stack sample during
speech preparation showed the owner in native preparation notification wait;
it does not establish the cause of the earlier text delay. No native code,
numerical settings, references or deployment processes were changed. Passing
repeats are not evidence that the initial delay was fixed. Keep this history
when assessing the final qualification and avoid a latency/readiness claim
based on these lifecycle checks.

## Final validation

All commands ran directly inside the supplied project container under
`mm run --lock gpu`. Evidence is retained in `/mm/task/step12-evidence`;
`final-checks.sh` records the exact configure, build, test, installation and
consumer commands.

- Loom enabled: `./build.sh` passed; the existing regression selection plus
  `AllServices/LoomCrossModalityTests.*` passed **333/333**.
- All nine opt-in native suites passed **9/9** in 464435 ms without the
  diagnostic helper. The new lifecycle fixture completed all seven residency
  turns in 92442 ms; each turn retired before the next package loaded.
- Fresh installation to `/mm/task/step12-prefix`, with the relocated SDK:
  all eight installed consumer translation units compiled as C++17.
  The six facade consumers had no adapter/upstream include paths; only the
  explicit host smoke and ABI tests included the installed adapter C ABI.
  Host smoke, four ABI checks, real NPU lifecycle and real GPU text/streaming
  consumers passed.
- The isolated Loom-enabled, llama-disabled **core library** rebuilt and
  installed to `/mm/task/step12-no-llama-prefix`. Its eight C++17 consumer
  translation units compiled with the same header isolation; real NPU
  lifecycle and GPU text/streaming consumers passed. This does not claim a
  full llama-disabled server/test build; that remains step 14.
- Loom disabled: configured with dependency discovery explicitly disabled,
  `./build.sh` passed and the regression selection passed **273/273**.
  The static library had no undefined `arbiter_loom_*` references and the test
  executable had no Loom dynamic dependency. The primary build was left with
  Loom OFF; the temporary discovery-disable cache setting was removed.

The prepared source SDK binary remains SHA256
`412ae08a964762387d2f0a514771308d4c04a3df91d24d68f623c4b01456412e`.
Neither native source nor package assets changed. The all-row fresh
host/device/memory inventory and final package qualification remain step 13.

## Observed failures and restoration

All 16 added tests have observed assertion failures. The two text tests were
written and run against production commit `610ddb0` before implementation.
Each of the other 14 was run alone with its named compiling mutation, then
with its containing suite. The queue mutation failed the six capacity cases;
the report mutation failed the six shutdown-report cases. In the containing
nine-suite native run, only the new native lifecycle test failed and the eight
existing learned/ownership suites passed. The preparation-report mutation
failed only its new controller test in `LoomLifecycleTests.*`.

Exact source copies were restored after each mutation. SHA256 after restoration:

- `loomOwner.cpp`: `522dd5febe85bc91546826580b27fe6b508b515ffaf2ff5200e2cfad3f2eb4da`
- `loomController.cpp`: `78796932c9fa1be9f785a6e9290dc2bf6baef4e635ec46088ab3937b47a31bf8`

Both controller mutations restore that same original file. Working and staged
diffs contain neither mutation. The restored Loom deterministic selection
passed 65/65. There are no added tests requiring a branch-falsification exemption.
`also failed` below is read from the containing-suite run, excluding the named
test; it is not inferred from the single-test result.

```text
test:        LoomTextTests.OwnsProviderHandlesThroughShutdownAndRestart
break:       test-first on 610ddb0: ArbiterAI::getSharedProvider returned a non-owning alias into providers
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomTextTests.OwnsProviderHandlesThroughShutdownAndRestart
failed with: provider.use_count() > 0: actual 0 vs 0
also failed: LoomTextTests.FailedRetirementDoesNotPublishCommittedTextOrUsage
```

```text
test:        LoomTextTests.FailedRetirementDoesNotPublishCommittedTextOrUsage
break:       test-first on 610ddb0: Loom::text wrote finalResponse directly into response before successful native retirement
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomTextTests.FailedRetirementDoesNotPublishCommittedTextOrUsage
failed with: text/reasoning/finishReason were nonempty; usage was 25/2/27, expected unavailable -1/-1/-1
also failed: LoomTextTests.OwnsProviderHandlesThroughShutdownAndRestart
```

```text
test:        AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/text
break:       src/arbiterAI/providers/loomOwner.cpp:67: active + queue >= 1 + maxQueue -> >
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/text
failed with: overflow future was timeout(1), expected ready(0); returned Cancelled(16), expected ServerOverloaded(15)
also failed: AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/embedding, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/image, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/recognition, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/speech, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/vision
```

```text
test:        AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/vision
break:       src/arbiterAI/providers/loomOwner.cpp:67: active + queue >= 1 + maxQueue -> >
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/vision
failed with: overflow future was timeout(1), expected ready(0); returned Cancelled(16), expected ServerOverloaded(15)
also failed: AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/embedding, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/image, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/recognition, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/speech, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/text
```

```text
test:        AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/embedding
break:       src/arbiterAI/providers/loomOwner.cpp:67: active + queue >= 1 + maxQueue -> >
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/embedding
failed with: overflow future was timeout(1), expected ready(0); returned Cancelled(16), expected ServerOverloaded(15)
also failed: AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/image, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/recognition, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/speech, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/text, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/vision
```

```text
test:        AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/recognition
break:       src/arbiterAI/providers/loomOwner.cpp:67: active + queue >= 1 + maxQueue -> >
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/recognition
failed with: overflow future was timeout(1), expected ready(0); returned Cancelled(16), expected ServerOverloaded(15)
also failed: AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/embedding, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/image, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/speech, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/text, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/vision
```

```text
test:        AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/speech
break:       src/arbiterAI/providers/loomOwner.cpp:67: active + queue >= 1 + maxQueue -> >
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/speech
failed with: overflow future was timeout(1), expected ready(0); returned Cancelled(16), expected ServerOverloaded(15)
also failed: AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/embedding, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/image, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/recognition, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/text, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/vision
```

```text
test:        AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/image
break:       src/arbiterAI/providers/loomOwner.cpp:67: active + queue >= 1 + maxQueue -> >
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/image
failed with: overflow future was timeout(1), expected ready(0); returned Cancelled(16), expected ServerOverloaded(15)
also failed: AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/embedding, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/recognition, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/speech, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/text, AllServices/LoomCrossModalityTests.BoundsQueuedWorkAcrossGateEpochAndReleaseFailure/vision
```

```text
test:        AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/text
break:       src/arbiterAI/providers/loomController.cpp:291: m_loaded ? report : empty -> (m_loaded && !m_transition) ? report : empty
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/text
failed with: controller.loaded().size() was 0 during accepted-borrower retirement, expected 1
also failed: AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/embedding, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/image, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/recognition, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/speech, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/vision
```

```text
test:        AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/vision
break:       src/arbiterAI/providers/loomController.cpp:291: m_loaded ? report : empty -> (m_loaded && !m_transition) ? report : empty
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/vision
failed with: controller.loaded().size() was 0 during accepted-borrower retirement, expected 1
also failed: AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/embedding, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/image, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/recognition, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/speech, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/text
```

```text
test:        AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/embedding
break:       src/arbiterAI/providers/loomController.cpp:291: m_loaded ? report : empty -> (m_loaded && !m_transition) ? report : empty
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/embedding
failed with: controller.loaded().size() was 0 during accepted-borrower retirement, expected 1
also failed: AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/image, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/recognition, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/speech, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/text, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/vision
```

```text
test:        AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/recognition
break:       src/arbiterAI/providers/loomController.cpp:291: m_loaded ? report : empty -> (m_loaded && !m_transition) ? report : empty
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/recognition
failed with: controller.loaded().size() was 0 during accepted-borrower retirement, expected 1
also failed: AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/embedding, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/image, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/speech, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/text, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/vision
```

```text
test:        AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/speech
break:       src/arbiterAI/providers/loomController.cpp:291: m_loaded ? report : empty -> (m_loaded && !m_transition) ? report : empty
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/speech
failed with: controller.loaded().size() was 0 during accepted-borrower retirement, expected 1
also failed: AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/embedding, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/image, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/recognition, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/text, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/vision
```

```text
test:        AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/image
break:       src/arbiterAI/providers/loomController.cpp:291: m_loaded ? report : empty -> (m_loaded && !m_transition) ? report : empty
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/image
failed with: controller.loaded().size() was 0 during accepted-borrower retirement, expected 1
also failed: AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/embedding, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/recognition, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/speech, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/text, AllServices/LoomCrossModalityTests.ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire/vision
```

```text
test:        LoomLifecycleTests.FailedPreparationRetainsUnreportedResidencyUntilReleaseRetry
break:       src/arbiterAI/providers/loomController.cpp:205: m_loaded=result.code == ErrorCode::Success -> m_loaded=true
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomLifecycleTests.FailedPreparationRetainsUnreportedResidencyUntilReleaseRetry
failed with: controller.loaded().empty() was false, expected true after failed preparation and failed release
also failed: none
```

```text
test:        LoomNativeCrossModalityQualification.DISABLED_QueuedCancellationSwitchingAndShutdown
break:       src/arbiterAI/providers/loomController.cpp:291: m_loaded ? report : empty -> (m_loaded && !m_transition) ? report : empty
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests --gtest_filter=LoomNativeCrossModalityQualification.*
failed with: ai.getLoadedModels().size() was 0, expected 1, for all seven real native residency turns
also failed: none
```
