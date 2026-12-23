# Loom bounded native ownership: step 4

Task #1141, 2026-12-23, `localworker-native`. This is the private ownership
foundation, not a completed provider or an all-modality qualification. Facade
load/unload, gate admission and reporting are step 5; modality translations
remain steps 6–11. The registered provider still returns `NotImplemented`.

## Boundary and ownership

The adapter is now version **0.2.0**, private ABI **1** with additive session
exports. System pin remains `0c6717c6e97a6c8a319599f48f15f7f888c1558f`, library
contract pin `8966651c36f2895cd53ac904e32954f9213a4c55`, archive SHA256
`491d35ed527399bbab8dff7942da65b4e0d93230994921540310f2da45da12ec`.

`native/loom/session.c` owns descriptor copies, compiler-enabled host, selected
native driver/device group, pool, resolved source/card configuration, modality
registration, runtime driver and notification storage. It reuses the existing
upstream modality registration factory (text/vision, speech, recognition,
image) and finite registration/native call for embeddings. No upstream source,
Bazel visibility, warning, runtime algorithm or kernel changes are required.
The factory's transitive HTTP projection code links, but this adapter calls no
HTTP projection, server, transport or process executor.

A serialized C++17 `LoomOwner` owns one backend and native residency. It admits
one executing command and at most `max_queue` FIFO waiters; concurrency is
conservatively one even if the configured ceiling is greater. Retained input
bytes, including the active command, are bounded by `host_memory_mb` MiB.
The queue reserves its executing slot at admission, so `max_queue=0` cannot
silently accumulate requests before the owner thread first runs. Residency
values other than one are rejected. Text context is capped natively and
checkpoint, prefix-history, draft and variant retention are disabled.

The owner retains input/callback/cancellation storage through call collection.
Native receipts own moved builders; callbacks receive only synchronous borrowed
views which the C++ boundary copies. Wake callbacks only post a notification.
Terminal shared failures seal admission and fail remaining commands. Reentrant
submission/close is rejected. Callback exceptions never cross the C boundary;
they trigger cancellation and a failed result after collection. Native failure
after delivery is preserved.

Close first seals admission, drains accepted commands, then stops/collects the
native runtime, retires registrations and accepted device captures, detaches
observers, frees the group, and releases the host. Cleanup errors preserve the
remaining owner for explicit retry. Final destruction retries; a persistent
platform release failure can wait indefinitely. No timeout authorizes freeing
borrowed memory, and there is no detached cleanup/leak fallback. Internal
callers must retain this private owner for every operation; callbacks cannot
destroy it. Cancellation is sampled at owner turns (10 ms notification timeout),
but CPU/JIT/device segments remain noninterruptible and must drain. Facade
cancellation/gates and reporting are still subsequent integration work.

## Memory policy and device evidence

The initial XDNA elastic pool attempt failed with:

```text
UNAVAILABLE; no native memory route supports the complete pool scope and placement;
creating serving pool 'pool'
```

This is an unsupported elastic mapping-source route in the pinned native
XDNA stack, not lack of NPU execution. Explicit fixed backing, as used in the
step-1 proof, executes correctly. AMDGPU selects an elastic physical allowance;
XDNA selects fixed backing and checks committed managed bytes at owner turns.
Excess stops subsequent execution and drains accepted ownership. Fixed backing
can allocate past the threshold between observations. This check is **not a
hard allocation ceiling or a total-memory guarantee**. `host_memory_mb` bounds
retained input, not total host/compiler/decoded-media/response allocations.
Pool observations exclude host snapshots, driver/HAL overhead and potentially
native padding; absent observations remain unavailable. Tighter package and
modality preflight remains necessary in the subsequent steps.

Host OS evidence remains the step-1 host-side capture: Ubuntu **26.04.1** LTS.
This run rechecked host kernel **7.0.0-48-generic**, amdgpu srcversion
`2D617CF7524C5869599930A`, amdxdna srcversion `164AA59DE545F6F8216470A`.
Container OS is separately **Ubuntu 24.04.5** LTS. Before qualification,
`MemAvailable` was 101,894,672 KiB (about 97 GiB); nominal total 127,102,008 KiB.
GPU sysfs reported dedicated aperture total 2,147,483,648 bytes, used
188,350,464, and GTT total 130,152,456,192, used 18,661,376. These values do not
establish NPU free memory. XDNA device-free-memory observation was unavailable
in step 1; this step reports only measured pool backing. No deployment was
stopped or evicted.

Native execution holds `mm run --lock gpu --lock mem_gb:4`; the worker manages
`gpu`, reports `mem_gb` unmanaged and exposes an empty worker metadata object.
CPU builds requested `builder`, also unmanaged; the active skill permits CPU
builds/tests directly inside this supplied project container.

## Replay

Setup uses the same strict source/toolchain/dependency procedure as step 2:

```sh
mm run --lock builder -- python3 native/loom/setup.py \
  --work-dir /mm/task/loom-sdk --prefix /mm/task/loom-prefix \
  --system-archive /mm/task/feasibility/system-library-pin.tar.gz \
  --source-dir /mm/task/feasibility/system-library-pin \
  --build-dir /mm/task/feasibility/system-library-pin-clang-build \
  --dependency-cache /mm/task/feasibility/system-library-pin-build/_deps
cmake -S . -B build/linux_x64_debug -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR=/mm/task/loom-prefix/lib/cmake/ArbiterLoomNative
mm run --lock builder -- ./build.sh
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LoomOwnerTests.*:LoomNativePackagingTests.*:LoomConfigTest.*'
mm run --lock gpu --lock mem_gb:4 -- env \
  ARBITERAI_LOOM_OWNER_PACKAGE=/mm/task/feasibility/packages/qwen3-embedding \
  ARBITERAI_LOOM_OWNER_REFERENCE=/mm/task/feasibility/resume-2026-12-23-seccomp/isolated-embedding-response.json \
  ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNativeOwnerQualification.DISABLED_PreparedEmbeddingRetires'
```

The opt-in suite must run alone: it installs a socket/connect/exec-denying
seccomp filter before starting the native host. Missing requested assets fail,
not skip. Setup/acquisition remains separate; no weights are committed or
fetched by these commands. Native inference uses the existing prepared
`Qwen/Qwen3-Embedding-0.6B`, preset `embedding`, service `embed`, variant
`bfp16ebs8`, programs `source`, device `xdna://0?columns=8`, context 128,
concurrency 1, queue 1, residency 1, workers 4, host-input limit 2048 MiB,
managed-device allowance 2048 MiB. Inputs and independent reference are the
step-1 three English/French strings. All 1024 elements per row are compared
with maximum absolute error 2e-6, norm tolerance 2e-6, exact order/index and
23 input tokens, twice per residency in two sequential residency cycles.
Observed managed fixed backing peak: **1,252,667,392 bytes**.
This integration fixture proves real native entry points/retirement; it does
not prove facade embeddings support, GPU readiness or another modality.

The native library now depends on libstdc++, libgcc_s, libc and libm; symbols
outside the ten private `arbiter_loom_*` exports remain hidden. Public consumer
headers stay C++17 and contain no HRX headers/toolchain flags. Installed
consumer setup pins 0.2.0; its exact-version CMake change is a dependency
constant, with no new test branch to mutate. Its four existing assertions and
host smoke remain unchanged from step 2 and are rerun.

## Test falsification

```text
Step 4 test falsification. Every mutation compiled, then the named single test and its containing suite ran with the mutation still present. Exact source restoration and a passing containing suite followed each mutation. No build/import/fixture errors count as falsification.

test:        LoomOwnerTests.BoundsQueueInputBytesAndFifo
break:       src/arbiterAI/providers/loomOwner.cpp:63 `return rejected(ErrorCode::ServerOverloaded, "Loom request queue is full");` -> `return rejected(ErrorCode::InvalidRequest, "Loom request queue is full");`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.BoundsQueueInputBytesAndFifo
failed with: queue-full result: expected ServerOverloaded (15), got InvalidRequest (6)
also failed: LoomOwnerTests.ZeroQueueAndInvalidResidency

test:        LoomOwnerTests.ZeroQueueAndInvalidResidency
break:       src/arbiterAI/providers/loomOwner.cpp:120 `m_bounds.maxResidentPackages != 1 ||` -> `(m_bounds.maxResidentPackages != 1 && m_bounds.maxResidentPackages != 2) ||`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.ZeroQueueAndInvalidResidency
failed with: two-package residency: expected InvalidRequest (6), got Success (0); rejected submit expected ModelNotLoaded, got Success
also failed: none

test:        LoomOwnerTests.ShutdownDrainsAndRetainsCallbackUntilCollection
break:       src/arbiterAI/providers/loomOwner.cpp:72 `command.output=std::move(output);` -> `command.output={};`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.ShutdownDrainsAndRetainsCallbackUntilCollection
failed with: borrowed.expired(): expected false while accepted native borrower is live, actual true
also failed: LoomOwnerTests.BoundsQueueInputBytesAndFifo, LoomOwnerTests.CancellationCallbacksAndPartialFailure, LoomOwnerTests.CancellationWaitsForAcceptedBorrower

test:        LoomOwnerTests.LoadAndReleaseFailuresPreserveOwnerForRetry
break:       src/arbiterAI/providers/loomOwner.cpp:150 `m_snapshot.retired=retired.code == ErrorCode::Success;` -> `m_snapshot.retired=true;`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.LoadAndReleaseFailuresPreserveOwnerForRetry
failed with: snapshot.retired: expected false, actual true; explicit retry expected 2 retirements, actual 1
also failed: none

test:        LoomOwnerTests.CancellationCallbacksAndPartialFailure
break:       src/arbiterAI/providers/loomOwner.cpp:190 `if(callbackFailed)
        {
            result=` -> `if(result.terminal) { result.code=ErrorCode::Success; }
        if(callbackFailed)
        {
            result=`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.CancellationCallbacksAndPartialFailure
failed with: terminal failure after delivered partial text: expected GenerationError (8), got Success (0)
also failed: none

test:        LoomOwnerTests.MapsNativeErrorCategories
break:       src/arbiterAI/providers/loomNative.cpp:16 `case ARBITER_LOOM_CAPACITY: return ErrorCode::ServerOverloaded;` -> `case ARBITER_LOOM_CAPACITY: return ErrorCode::GenerationError;`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.MapsNativeErrorCategories
failed with: native capacity: expected ServerOverloaded (15), got GenerationError (8)
also failed: none

test:        LoomOwnerTests.CopiedDeclarationSurvivesFailedPreparation
break:       native/loom/session.c:158 `session->options.declaration=strdup(options->declaration);` -> `session->options.declaration=strdup("not-json");`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.CopiedDeclarationSurvivesFailedPreparation
failed with: expected original missing-definition diagnostic, got INVALID_ARGUMENT; missing object { (find returned npos)
also failed: none

test:        LoomOwnerTests.CancellationWaitsForAcceptedBorrower
break:       src/arbiterAI/providers/loomOwner.cpp:168 `return callbackFailed || (command.cancelled && command.cancelled->load());` -> `return callbackFailed;`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.CancellationWaitsForAcceptedBorrower
failed with: accepted cancelled call: expected Cancelled (16), got Success (0); expected 0 delivered chunks, got 1
also failed: LoomOwnerTests.CancellationCallbacksAndPartialFailure

Containing suite for all eight deterministic tests: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.*

test:        LoomNativeOwnerQualification.DISABLED_PreparedEmbeddingRetires
break:       src/arbiterAI/providers/loomNative.cpp:66 `delivery.output(std::string(data, size));` -> `(void)delivery; (void)data; (void)size;`
command:     mm run --lock gpu --lock mem_gb:4 -- env ARBITERAI_LOOM_OWNER_PACKAGE=/mm/task/feasibility/packages/qwen3-embedding ARBITERAI_LOOM_OWNER_REFERENCE=/mm/task/feasibility/resume-2026-12-23-seccomp/isolated-embedding-response.json ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests --gtest_filter=LoomNativeOwnerQualification.DISABLED_PreparedEmbeddingRetires
failed with: bytes.empty(): expected false, actual true
also failed: none (measured with --gtest_also_run_disabled_tests --gtest_filter=LoomNativeOwnerQualification.* under the same GPU/memory lock and environment)

Additional test-first failure for LoomOwnerTests.CopiedDeclarationSurvivesFailedPreparation: added unavailable-memory assertions before the fix. The single test and whole LoomOwnerTests.* suite failed: expected managedPeakBytes.has_value() and elasticBacking.has_value() false, actual true for both before any pool existed; no other test failed. Added an explicit native observation-availability flag and preserved unavailable optionals; final suite passes.

The native repeat-residency addition also exposed ALREADY_EXISTS on the second native prepare (expected Success, got ModelLoadError), before the exact immutable-factory duplicate handling fix. Both cycles now pass. This native-path failure is additional evidence; the output-delivery mutation above is the primary clean assertion falsification.

Excluded attempt: substituting copied declaration "{}" produced the same missing-definition diagnostic and did not fail the test. It is not counted; the retained recipe uses "not-json" and fails the named assertion. Source snapshots and restoration hashes are in the evidence archive. Later legitimate changes added unavailable-memory reporting and hardened the input counter update; final diffs were inspected separately from those pre-mutation snapshots.

Installed consumer CMake exact-version pin changed from 0.1.0 to 0.2.0. This dependency constant has no branch to falsify; its existing host smoke and four unchanged tests were rerun. The configure-time session dependency guard was manually checked against stale host-only binary metadata and the valid SDK, not counted as a new gtest or falsification.
```

## Final validation

Enabled full `./build.sh` passes, and the selected existing/configuration/native
packaging/ownership suites pass **145/145**. The native opt-in check passes both
sequential residency cycles (four requests total), with all reference elements,
normalization, order and usage checks passing, under the syscall restriction.
The dropped-output mutation fails both the single case and the containing
native suite with `bytes.empty(): expected false, actual true`; exact restoration
passes both native residency cycles again.

An additional observed repeat-load defect was fixed: upstream's process-global
registry rejects registration of the exact same immutable AMD factory with
`ALREADY_EXISTS`. The adapter now treats only that exact registry result as
idempotent; all other errors remain failures. The process registry/module is a
bounded shared native dependency, not a package residency. Per-package services,
models, group, pool and host are still retired for every cycle.

The final enabled library installs into `/mm/task/step4-arbiter-prefix`. A
separate C++17 `find_package` consumer uses the native SDK relocated to
`/mm/task/step4-loom-relocated-prefix`: facade/native-host smoke and all four
unchanged installed native tests pass. The internal `loomOwner.h` is excluded
from public installed headers. This remains host/export validation, not the
later installed-consumer facade real-model acceptance.

The configure-time probe now checks all session exports and executes only
allocation, unavailable-observation, invalid-call/invalid-declaration and release
paths; it creates no native host/device and reads no model files. A stale
host-only binary with current 0.2.0 metadata fails with the actionable
`Cannot link/run the pinned Loom native ABI` diagnostic and undefined session
symbols. The genuine 0.2.0 SDK configures successfully. This deliberate SDK
mismatch is a dependency diagnostic check, not test falsification.

Loom-disabled full `./build.sh` also passes with the existing native engines
unchanged; the selected existing/configuration suites pass **133/133**. An
explicit `CMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative=TRUE` configure reports
that flag unused, confirming no Loom lookup in the disabled build. The flag was
then removed from the cache; the final cache keeps Loom OFF and the other
existing engines ON. The native SDK directory remains configured for the next
enabled run.

All nine new tests have observed assertion-failure evidence. Restored source
hashes and working/staged diffs exclude mutations. The pre-mutation snapshots
differ from final code only by the subsequent, recorded unknown-memory fix,
input-counter exception-safety ordering, and native repeated-factory handling;
the final output-delivery mutation is restored byte for byte against the final
native C++ backend. Final native setup provenance matches every current file in
`native/loom/`. Logs, scripts, snapshots and diagnostics are retained under
`/mm/task/step4-*` and attached as task evidence; they contain no weights.

The next run takes **step 5 only**: connect this private owner to facade
load/unload/shutdown, local classification, independent reporting and provider
compute-gate admission. No lifecycle/reporting success or facade inference is
claimed here. Full llama-OFF server/test coupling remains for its planned
lifecycle/build work; all modality facade translations, complete learned-package
matrix, CI runner and final user documentation remain open. Publisher access for
Pocket TTS and Krea remains the previously recorded setup question; this step
acquires neither package nor the noncommercial fourth voice.
