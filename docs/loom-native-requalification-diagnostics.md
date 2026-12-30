# Native requalification diagnostics

Task 1141 step 19 starts at `230e6ec`. The step-18 text and image
failures remain retained in [that report](loom-server-disabled-review-evidence.md)
and attachment 4537. This investigation has not established their cause or
a runtime fix. Successful repeats must not be described as a readiness,
coexistence or latency guarantee.

The only repository behavior changed here is the image qualification
failure message: it now includes the sample/residency name and
`Loom::lastErrorDetail()`. The native adapter, runtime, packages,
selection bounds, controls, quality oracles and production request paths
are unchanged.

## Original failures

Three step-18 strict attempts, including llama OFF, failed the first text
completion with `GenerationError` (8) and four joined `UNAVAILABLE`
statuses. Another attempt passed text, vision, embeddings, recognition
and synthesis, then failed the first image request after unload/reload.
Its first residency had passed every publisher RGB reference and
intervention check. The image helper discarded the provider diagnostic,
so its retained exception only says `native image facade returned 8`.
No RGB mismatch was reported.

The exact failing commands, XML, stdout/stderr, SDK hashes and source
snapshots are in attachment 4537. There is no evidence identifying those
failures as memory exhaustion, driver failure, a package incompatibility,
or an ArbiterAI ownership error.

## Diagnostic boundary

The qualified adapter remains **0.9.0 / ABI 1**, system
`e2c41a720363911c04606ce0f4417e2d55630352`, library
`8966651c36f2895cd53ac904e32954f9213a4c55`. Its original DSO SHA256 is
`412ae08a964762387d2f0a514771308d4c04a3df91d24d68f623c4b01456412e`.
It was not overwritten by either diagnostic build.

The first diagnostic adapter explicitly defined `IREE_STATUS_MODE=2` and
`LOOMC_STATUS_MODE=2`. The initial hypothesis that Release stripped
annotations was incorrect: upstream
`runtime/src/iree/base/config.h:114–120` already selects mode 2 in Release.
A proposed weight-free message test passed against the original adapter,
alone, with its packaging suite, and with the expanded regressions. The
unnecessary test was removed exactly. Logs whose filenames contain
`red` preserve that disproved hypothesis; **they are not falsification
evidence**. No status-mode setting or new test is shipped.

Upstream AMD GPU queue failure paths, including
`runtime/src/iree/hal/driver/amd/gpu/queue/pm4/lifecycle.c` and
`queue/aql/retirement.c`, publish `iree_status_from_code(code)` to
affected submissions. Thus a request can receive a code-only failure
even when richer device diagnostics exist separately.

The second diagnostic adapter changes just the supported device option:

```c
.event_sink=iree_hal_device_event_sink_stderr(),
```

`loom_runtime_device_options_t.event_sink` is an upstream-supported
diagnostic sink. Its default discards events. The diagnostic uses the
existing upstream stderr sink; it adds no callback state, lifetime
exception, upstream patch, visibility change or inference control.
The separate DSO hash is
`d02607d5f8974f4e89822cef2a7065679aa9eb8c4a43c8ed8c3e726465aec8d4`.
Both its full text and full image fixtures passed. Process mappings
confirm the intended diagnostic DSO was loaded. No driver failure
event was reproduced.

A separate, unshipped C diagnostic observer logs failed `ioctl` and
`mmap` calls while forwarding the original calls and preserving their
results and `errno`. It runs with the original qualified adapter,
without changing its binary. The source, wrapper, compiler command,
process mappings and raw logs are retained with the task. Instrumentation
can affect timing; successful instrumented execution is not proof that
an intermittent failure is fixed.

The observer recorded `DRM_IOCTL_SYNCOBJ_EVENTFD` (`0xc01864cf`)
returning `ENOENT` during successful NPU embedding execution. In the
pinned source, `libamdf/src/xdna/umd/drm/kernel_queue.c:64–85`
deliberately probes this ioctl with handle zero and treats `ENOENT` as
supported. The observer records no request payload, so the logs alone
do not identify the call site. These responses are not evidence of the
GPU `UNAVAILABLE` cause.

After the host-journal answer, a further **diagnostic-only** adapter adds
status-origin observation to the device-event sink. Its CMake overlay
replaces only the `iree_base_base` target's `status.c` source with a wrapper
that includes the unchanged original file. The wrapper forwards errno
conversion, status allocation, cloning and joining to the original
implementations. For `UNAVAILABLE` it records the operation, source
location where available, and up to 32 stack frames, limited to 64 records
per process. It preserves `errno` around logging. This is task-local
instrumentation, not an upstream patch or a shipped adapter change.
Its separate DSO SHA256 is
`7141eb58196e6a3379cfee9a0357d7146900a9d65aaaaa8c67d4b3318917519a`.

Unlike failed-syscall observation alone, this can also observe errors
converted from asynchronous completion records. It does not instrument
every integer-only status creation, and instrumentation can alter timing.
The constructor deliberately converts `EAGAIN` (11) to native
`UNAVAILABLE` (14), bracketed by explicit `selfcheck begin/end` messages.
That synthetic diagnostic is neither an inference failure nor test
falsification evidence.

The text capture also records a real, **handled** `UNAVAILABLE` at
`runtime/src/iree/async/platform/io_uring/uring.c:93`: setup was rejected
with `EPERM`. Symbolized frames identify ring initialization, platform
proactor creation and GPU device creation. The pinned
`async/proactor_platform.c` explicitly discards that setup status and
falls back to the POSIX proactor. Text inference then passes. This
baseline demonstrates that the observer sees an actual status path; it
does not identify the origin of the earlier terminal inference failures.

After installing the diagnostic copy to its separate prefix, the native
source build cache was reconfigured to `/app/native/loom/inject.cmake`
and rebuilt with the pinned parser compiler. Its DSO is byte-for-byte
identical to the original qualified `412ae08…` binary. The upstream
`status.c` hash also remains unchanged. The earlier warning about that
cache pointing at a diagnostic overlay is therefore resolved; the
separate diagnostic prefix remains available for a recurrence.

Every learned fixture retains its network/process-execution restrictions,
disabled configuration sync, prepared local assets, original controls,
retirement checks and publisher oracles. Hardware work takes `gpu`
separately per job/row. No deployment was stopped or evicted. Diagnostic
builds and their libraries are task artifacts, not a replacement SDK.

## Host evidence

Actual-host inventory was collected through the `picard` host lock,
separately from the container:

| Observation | Actual host |
| --- | --- |
| OS | Ubuntu 26.04.1 LTS |
| Kernel | `7.0.0-48-generic`, Ubuntu build 48 |
| AMDGPU module srcversion | `2D617CF7524C5869599930A` |
| XDNA module srcversion | `164AA59DE545F6F8216470A` |
| NPU firmware / target | `1.1.2.65` / `RyzenAI-npu5` |
| Initial available system memory during diagnostic build | `40739628 KiB` |

The container reports Ubuntu 24.04.5; that is not the host OS. Kernel
memory/GTT accounting is not a native allocatable-memory guarantee, and
no NPU free-memory measurement is fabricated. A filtered host kernel
journal query covering the original failure window and this investigation
returned no matching AMDGPU/KFD/XDNA/OOM/allocation/fault entries. That
does not prove the absence of a native error. Reading the actual-host
kernel buffer with `dmesg` is denied (`Operation not permitted`);
`sudo -n dmesg` requires interactive authentication.

The user subsequently checked the persistent kernel journal directly on
`ai-minisforum`, the actual worker host, and supplied the result in answer
74110. The exact query was:

```sh
journalctl -k -b --since '2026-12-30 15:25:00 UTC' \
  --until '2026-12-30 15:34:59 UTC' --utc --no-pager
```

It returned 30 records, all UFW firewall entries. The user also found
zero AMDGPU, KFD, XDNA, DRM, IOMMU, GPU-reset or ring-timeout matches
between 15:15 and 16:51:05 UTC. These are attributed user observations;
the agent did not receive the raw journal bytes.

The same journal retained an AMDGPU compute-ring timeout for
`arbiterAI-serve` on `0000:f4:00.0` at **December 29, 18:29:42 UTC**,
with a device coredump and successful `comp_1.2.0` ring reset. That event
is outside the December 30 native-failure window; its relationship to
these failures is unknown. The host-journal request is answered, but
there is no driver event to correlate with either native failure.

## Observed executions

| Execution | Observed result |
| --- | --- |
| Explicit-mode diagnostic adapter, native text and installed C++17 image fixtures | Both pass with original references, controls and retirement checks |
| Explicit-mode diagnostic adapter, strict all-row runner | **9/9**, zero missing/skipped rows |
| Device-event diagnostic adapter, native text and installed C++17 image fixtures | Both pass; intended DSO confirmed in process mappings; no driver failure event |
| Original adapter with failed-syscall observation, strict all-row runner | **9/9**, zero missing/skipped rows |
| Device-event adapter plus syscall observer, three further text/image pairs | **6/6** executed fixtures pass, including six image residencies; no failed syscall or driver failure event |
| Original adapter, uninstrumented llama-ON strict all-row runner | **9/9**, zero missing/skipped rows |
| Original adapter, rebuilt final-source llama-OFF strict all-row runner | **9/9**, zero missing/skipped rows |
| Restored final-source Loom/llama-ON selected deterministic suites | **489/489** |
| Rebuilt final-source llama-OFF selected deterministic suites | **308/308** |
| Final Loom-OFF selected deterministic suites, native discovery disabled | **426/426**, no native unresolved symbols or native DSO linkage |
| Unchanged portable-runner contract suite | **5/5** |
| Restored relocated llama-ON C++17 consumers | Host lifecycle, ABI **4/4**, six facade-only compile checks, real NPU embeddings and full image fixture pass |
| Fresh relocated llama-OFF C++17 consumers | Host lifecycle, ABI **4/4**, six facade-only compile checks and real NPU embeddings across two residencies pass |
| Device-event adapter plus syscall observer, text after task-parameter file-cache advice | **1/1**, original references and retirement checks pass |
| Device-event adapter plus syscall observer, image after task-parameter file-cache advice | **1/1**, all original references, interventions and two residencies pass |
| Follow-up device-event adapter, current llama-OFF strict all-row runner | **9/9**, zero missing/skipped rows, original quality and retirement checks; diagnostic execution |
| Follow-up status-origin/device-event adapter plus syscall observer, text and image | **2/2**, original references, controls and both image residencies pass; only synthetic self-checks and handled setup fallbacks recorded |
| Follow-up native build-cache restoration | Original repository overlay rebuilt; DSO byte-identical to qualified `412ae08…`; installed qualified prefix and upstream source unchanged |
| Follow-up unchanged portable-runner contract suite | **5/5** |

The status-mode diagnostic did not change the original effective status
mode. Instrumented results are diagnostic observations and are not
substitutes for uninstrumented qualification. The additional pairs stop
on the first failure and never retry one. Their XML was independently
checked for exactly one executed, completed, non-skipped case per run.

The last diagnostic varies only the page-cache state of this task's
retired prepared parameter files. A read-only `mincore` probe records
resident pages before and after per-file `POSIX_FADV_DONTNEED`, then
the unchanged native fixture executes under the existing hardware lock.
The text parameter file had 70,282 resident pages before the advice
and zero afterward, out of 4,936,079 pages. The text fixture passed.
The image VAE, DiT and text encoder had respectively 79, 33,519 and
9,395 resident pages before advice and zero afterward (123,924,
3,294,113 and 2,166,923 total pages). The image fixture also passed,
with no failed syscall or device failure event reported.
This does not reset device state, establish a cold GPU, or guarantee
native allocatable memory. No global cache flush or deployment change
was performed. The diagnostic records unchanged file identity, length
and modification time afterward.

## Test and evidence scope

`LoomNativeImageQualification.DISABLED_PreparedFacadeImage` and the
installed `installed_loom_image` consumer share the improved error
message. Their success condition, output checks, failure type and
quality tolerances are unchanged. Their existing observed-failure
recipes remain in [the image evidence](loom-image-stable-control.md).
The earlier actual step-18 assertion failure also remains retained.
No new runtime assertion, test, SDK or product behavior is claimed here.

The changed helper was also freshly falsified with a compiling mutation
of just the accepted image size in `Loom::generateImage`. The size guard's
`"384x384"` literal became `"385x385"`; its 1024-pixel alternative and
the other modality paths were untouched.

```text
test:        LoomNativeImageQualification.DISABLED_PreparedFacadeImage
break:       src/arbiterAI/providers/loom.cpp:691, "384x384" -> "385x385"
command:     source /mm/task/step11-env.sh
             mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests --gtest_filter=LoomNativeImageQualification.DISABLED_PreparedFacadeImage
failed with: EXPECT_NO_THROW at tests/loomNativeOwnerTests.cpp:528;
             runtime_error: "reference384-cycle0: native image facade returned 6:
             Loom Krea accepts 1-16384 UTF-8 prompt bytes, no negative prompt,
             n=1, steps=8, nonnegative seed, 384x384/1024x1024 and b64_json or PNG data URL"
             The helper expected Success (0), received InvalidRequest (6).
also failed: none. The containing LoomNativeImageQualification.* suite ran its
             one case and reported the same assertion failure.
```

```text
test:        installed_loom_image (standalone C++17 image consumer)
break:       the same size guard; installed and relocated the mutated core
command:     source /mm/task/step11-env.sh
             mm run --lock gpu -- env -u LD_PRELOAD LD_LIBRARY_PATH=/mm/task/step15-native-prefix/lib /mm/task/step19-mutated-installed/consumer/installed_loom_image "$ARBITERAI_LOOM_IMAGE_PACKAGE" "$ARBITERAI_LOOM_IMAGE_REFERENCE"
failed with: exit 6, "Image qualification failed: reference384-cycle0:
             native image facade returned 6: Loom Krea accepts ..."
             Same complete provider diagnostic as the native test above.
also failed: no separate cases exist in this standalone program. Its entire
             source/program was run twice, both reaching the same helper assertion.
             Later checks are not claimed to have executed after the exception.
```

Both builds and fixture setup succeeded before those failures. The
standalone host/ABI checks remained **4/4**, and all six installed
facade consumers compiled as C++17 without upstream include paths.
The production file was restored from its saved full-byte snapshot;
`cmp`, SHA256, working and staged diffs verified exact restoration.
The mutation is retained only as an evidence patch, never a commit.
The restored main build passes **489/489** selected regressions, and
the newly installed/relocated image consumer passes the complete original
image fixture with the original adapter.

One transient installed llama-OFF inspection initially expected a
`LLAMA=0` compiler definition. The package correctly omits that disabled
feature's macro. All consumers had already compiled and host/ABI checks
passed before this mistaken inspection failed. The corrected inspection
checks the actual OFF cache setting and absence of the llama macro:
all six C++17 facade compile commands pass without native/upstream
include paths. Both logs and the initial script are retained; this is
not a product failure or test-falsification result.

The fresh 384-pixel image has the same publisher RGB SHA256
`1fa3abfee384892e15236b6ae86ffd5294e32ec4cdf64476b9f1296c6b414d29`.
Image review returned PASS for a recognizable red fox in snow with
coherent anatomy and no visible corruption. That checks the displayed
sample, not the native availability question. The restored installed
consumer's sample is byte-identical to that reviewed PNG (SHA256
`414e02469ab9c2db548ced2e880d17cdbdbc632bf20d76491614b357b26e2b29`).

## Reproduction commands

Task-local prepared paths are recorded in the evidence archive rather than
being installation defaults. On this worker, the existing asset manifest
and environment select the original packages/cards and references:

```sh
source /mm/task/step11-env.sh
env -u LD_PRELOAD LD_LIBRARY_PATH=/mm/task/step15-native-prefix/lib \
  python3 scripts/runLoomQualification.py \
  --assets /mm/task/step14-evidence/assets.json --mm-lock gpu \
  --output /mm/task/step19-evidence/original-final-matrix
```

The runner requires a fresh output directory and every required row.
It stops on a failure; successful repeats never replace an earlier
failure's directory. The diagnostic-only runs use separate output
directories, their explicitly selected DSO, and, where noted, the
failure-only syscall observer. The evidence retains their commands,
source differences, binary hashes and process mappings.

The step-19 task comment publishes `step19-evidence.tar.gz`: original
failure records, every diagnostic/result log and XML, commands, actual
host/container inventories, adapter/source differences, mutation and
restoration records, and the image-review result. Its image manifest
records all 99 generated PNG paths; the archive stores the five distinct
PNG byte sequences once by SHA256. Weights and compiled SDKs are not
redistributed in that archive.

The strict all-row pass requirement is restored. Step 19 remains open
because the earlier native failures have no established cause or fix.
The bounded diagnostic runs did not reproduce either failure, and the
available original records do not identify its origin. The supplied
host-journal findings do not resolve that uncertainty. A failing
diagnostic capture is needed to continue without a speculative runtime
change.

The follow-up evidence bundle is `step19-followup-evidence.tar.gz` on
the task. It retains the attributed host-journal answer, fresh host and
container observations, exact commands, all nine XML/log pairs, the
two status-instrumented fixture results, observer source and source
overlays, symbolization data, binary hashes and restoration checks.
Each captured fixture has one synthetic constructor record; text has
two and image has three handled `io_uring` setup fallback records.
There are no other status-origin records or failed `ioctl`/`mmap`
records in those two executions. The first diagnostic build attempt
omitted the parser launcher's required environment variable; its
build failure and successful corrected command are retained and are
not model-failure or falsification evidence.

No repository runtime, test, assertion, quality oracle, package or
control changed in this follow-up. Earlier test-falsification records
continue to apply; no new product test is claimed. The original
terminal failures remain in attachment 4537, and the earlier
uninstrumented original-SDK all-row passes remain in attachment 4539.
The new diagnostic passes do not explain those failures.

For a recurrence, retain the deployment and select a **new** output
directory with the prepared status/device/syscall capture:

```sh
env LD_LIBRARY_PATH=/mm/task/step19-followup-native-prefix/lib \
  LD_PRELOAD=/mm/task/step19-evidence/syscallTrace.so \
  python3 scripts/runLoomQualification.py \
  --binary /mm/task/step5-no-llama-build/arbiterai_tests \
  --assets /mm/task/step14-evidence/assets.json --mm-lock gpu \
  --output /mm/task/step19-next-capture
```

These remain task-local worker paths, not installation defaults.
The runner stops at the first failure and preserves its logs.
Another successful repeat cannot establish a fix; the unresolved
requirement needs a failing capture or an explicit change to the
task's acceptance scope.
