# Loom lifecycle, compute gate and reporting evidence — step 5

Recorded on localworker-native, 2026-12-23. This completes lifecycle integration,
not the all-modality feature. Completion/streaming, vision, embeddings,
recognition, synthesis and image generation facade translations remain steps
6–11. Inference provider entry points still return `NotImplemented` while open.
No final package matrix, audio/image quality or GPU inference claim is made here.

## Ownership and admission

`detail::LoomController::instance()` owns one process-wide residency across facade
instances and providers. The private header is excluded from installation.
`loadModel` copies configuration before entering the controller; configuration
locks are not held while native preparation or retirement runs. A successful
load publishes an owned `LoomOwner` and its report together. Failed preparation
is retired before admitting another residency. A release failure retains the
owner for explicit retry; successful-load reporting stays present until real
retirement. Configuration removal does not prevent unloading the actual owner.
Another package or changed resource selection requires explicit successful
unload. Concurrent lifecycle transitions fail explicitly.

Shutdown seals global admission before waiting for an accepted load/request,
drains the owner, and then releases dependencies. Failure returns without
clearing the facade's providers or releasing their dependencies. Reinitialization
reopens a stopped controller only after retirement. Reentrant shutdown from a
native output callback fails rather than joining its own worker. Final controller
destruction also drains before destroying callback-visible fields, and the
compute gate outlives this final drain. Persistent native retirement failure
can wait indefinitely; no unsafe timeout or leak workaround was added.

A closed gate rejects owner load/submit and all six in-scope direct provider
entry points. Direct ChatClient admission therefore cannot bypass the gate.
Facade streaming retains its existing wait callback while the gate is closed.
Accepted commands retain the gate epoch; a close/open between native turns still
cancels at the next safe checkpoint. The new additive private C ABI export
`arbiter_loom_session_prepare_controlled` checks preparation admission and native
preparation turns. Cancellation joins accepted compiler, CPU and device work;
already submitted noninterruptible segments must drain even while the gate is
closed. Shutdown and unload likewise drain without waiting for the gate to open.

## Prepared selections and reporting

The controller checks canonical card/source containment, service kind against
model mode, explicit preset agreement, variant/program membership and existing
selected local files. Prepared checkpoint/tokenizer links into a local publisher
cache are supported; executable source links outside the package are rejected.
Inputs are trusted immutable local packages, not a filesystem sandbox. Changes
require unload/reprepare. There is no acquisition/resolver call at inference.
Eight-column XDNA is required for the embedding policy (128 token slots maximum);
other current service kinds require an explicit AMDGPU URI. Successful native
preparation performs actual device validation. URI/policy acceptance alone does
not establish package/device qualification.

A non-null llama `RuntimeOptions` override, a GGUF GPU-index vector, or a
variant/context different from the explicit Loom configuration returns
`InvalidRequest`. Unsupported llama completion controls, including explicit
false/default values, are rejected before facade and ChatClient cache lookup and
inside the provider. Modality control mappings are not yet implemented.

Facade and telemetry reporting read the same controller independently of llama.
`ModelState` is shared without pulling the llama runtime into a llama-disabled
report. Native host/device ownership is never delegated to the report registry.
Loom entries have `provider="loom"`, `providerManaged=true`, selected variant and
context bound. Current RAM/VRAM is unavailable (`memoryUsageAvailable=false`,
C++ RAM/VRAM -1, server memory JSON null). The owner's historical managed peak is
not current residency or free device memory. No GGUF fit calculation admits or
estimates Loom packages. Other providers retain their existing reporting behavior.

Bounds remain those documented in `native/loom/README.md`: one actual executing
command, configured bounded FIFO and retained input bytes, one shared residency.
`host_memory_mb` is not a total-process limit. XDNA fixed backing's observed
managed-memory stop threshold is not a hard allocation or total-memory cap.

## Native and installed checks

Private adapter 0.3.0, additive ABI 1; library
`8966651c36f2895cd53ac904e32954f9213a4c55`; compatible system
`0c6717c6e97a6c8a319599f48f15f7f888c1558f`; source archive SHA256
`491d35ed527399bbab8dff7942da65b4e0d93230994921540310f2da45da12ec`.
Setup uses the unchanged pinned source-overlay procedure, AMD Clang 22 and the
scoped Clang 24 CXX parser. No upstream visibility or source boundary was relaxed.

The opt-in `LoomNativeLifecycleQualification` fixture:

- Cancels a real Qwen preparation after a native demand turn, then retires it.
- Loads and unloads the real prepared package through the facade twice.
- Checks actual load/release reports and unavailable memory representation.
- Rejects native device index 999, with no report or fallback device.
- Denies socket, connect, execve and execveat before starting any native host.
- Fails for missing requested assets instead of skipping.

Selection: prepared `Qwen/Qwen3-Embedding-0.6B`, `model.json`, preset `embedding`,
service `embed`, variant `bfp16ebs8`, programs `source`,
`xdna://0?columns=8`; context 128, concurrency 1, queue 1, residency 1, workers 4,
retained input 2048 MiB and managed-device allowance/stop threshold 2048 MiB.
The independent step-4 owner reference test still checks three learned embedding
rows, normalization/order/dimensions/usage and complete retirement; that is not a
claim that `getEmbeddings` has been implemented through the facade.

The new installed `installed_loom_lifecycle` executable uses only public ArbiterAI
headers and `arbiterAI::arbiterai`. GCC C++17 `-Wall -Wextra -Werror` builds it
without a Loom SDK include path. It performs two real native package load/report/
unload cycles with config sync disabled and network/exec denied. Its owned empty
config follows `configTestSupport.h`'s fixture shape; no repository cache is used.
Llama-enabled and llama-disabled library/installed-consumer checks are separate.
The previously documented full llama-disabled server/test coupling and VibeVoice's
llama-transitive dependency remain for the planned full build/CI step; the isolated
llama-disabled library check explicitly disables VibeVoice. No full application
llama-OFF claim is made from an isolated library target.

Host OS was captured separately in step 1 as Ubuntu 26.04.1; container is Ubuntu
24.04.5 LTS. Current kernel is 7.0.0-48-generic, amdgpu srcversion
`2D617CF7524C5869599930A`, amdxdna `164AA59DE545F6F8216470A`.
The locked native run observed 130152456192 bytes total and 110698561536 bytes
available host memory before native preparation. NPU free/device-accessible
memory remains unavailable; this is not derived from Vulkan/GGUF GPU estimates.
The native owner test reports its separate managed historical peak. No deployment
was stopped or evicted. Jobs use `mm run --lock gpu --lock mem_gb:4`;
`mem_gb`/`builder` are unmanaged here, GPU is managed, worker metadata is `{}`.

## Replay

```sh
mm run --lock builder -- python3 native/loom/setup.py \
  --work-dir /mm/task/step5-sdk --prefix /mm/task/loom-prefix \
  --system-archive /mm/task/feasibility/system-library-pin.tar.gz \
  --source-dir /mm/task/feasibility/system-library-pin \
  --build-dir /mm/task/feasibility/system-library-pin-clang-build \
  --dependency-cache /mm/task/feasibility/system-library-pin-build/_deps
mm run --lock builder -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR=/mm/task/loom-prefix/lib/cmake/ArbiterLoomNative
mm run --lock builder -- ./build.sh
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LoomOwnerTests.*:LoomLifecycleTests.*:LoomConfigTest.*:LoomNativePackagingTests.*'
mm run --lock gpu --lock mem_gb:4 -- env \
  ARBITERAI_LOOM_OWNER_PACKAGE=/mm/task/feasibility/packages/qwen3-embedding \
  ARBITERAI_LOOM_OWNER_REFERENCE=/mm/task/feasibility/resume-2026-12-23-seccomp/isolated-embedding-response.json \
  ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNativeOwnerQualification.*:LoomNativeLifecycleQualification.*'
cmake --install build/linux_x64_debug --prefix /mm/task/step5-arbiter-prefix
mm run --lock builder -- cmake -S tests/installedLoom \
  -B /mm/task/step5-installed-consumer -DBUILD_TESTING=ON \
  '-DCMAKE_PREFIX_PATH=/mm/task/step5-arbiter-prefix;/mm/task/loom-prefix;/app/build/linux_x64_debug/vcpkg_installed/x64-linux'
mm run --lock builder -- cmake --build /mm/task/step5-installed-consumer --parallel 8
mm run --lock gpu -- /mm/task/step5-installed-consumer/installed_loom_lifecycle \
  /mm/task/feasibility/packages/qwen3-embedding
```

Native fixtures must run separately from ordinary suites because their seccomp
policy persists for the process. Setup/acquisition is separate from these runs.
Package licenses and the unresolved synthesis/image publisher approval remain
as documented in step 1; no alternate package or fourth voice was acquired.

## Falsification

All seven new Google Tests and the new standalone consumer have observed failures.
No unconditional throw, compile/import/fixture error is counted. Each mutation
compiled; each named test and its containing suite ran before exact restoration.
Initial prepared-cache-link and empty-config fixture failures, and an initial
wrong expected error category, are excluded from this evidence.

```text
test:        LoomLifecycleTests.ValidatesPreparedPathsSelectionAndDevicePolicy
break:       src/arbiterAI/providers/loomController.cpp:76
             'modes.at(model.mode) != kind' -> 'false'
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomLifecycleTests.ValidatesPreparedPathsSelectionAndDevicePolicy
failed with: Success (0) instead of InvalidRequest (6) for mode=chat with embedding service; diagnostic unexpectedly empty.
also failed: none (measured with --gtest_filter=LoomLifecycleTests.*)
```

```text
test:        LoomLifecycleTests.ResidencyReportsOnlySuccessfulLoadAndRealRetirement
break:       src/arbiterAI/providers/loomController.cpp:212
             '    const LoomResult result=owner->close();\n    {\n        std::lock_guard<std::mutex> lock(m_mutex);\n        if(result.code == ErrorCode::Success)' -> '    const LoomResult result=owner->close();\n    {\n        std::lock_guard<std::mutex> lock(m_mutex);\n        m_loaded=false;\n        if(result.code == ErrorCode::Success)'
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomLifecycleTests.ResidencyReportsOnlySuccessfulLoadAndRealRetirement
failed with: loaded report count 0 instead of 1 after failed retirement.
also failed: none (measured with --gtest_filter=LoomLifecycleTests.*)
```

```text
test:        LoomLifecycleTests.ShutdownSealsAdmissionDrainsAndCanRestart
break:       src/arbiterAI/providers/loomController.cpp:235
             'm_stopping=true;' -> 'm_stopping=false;'
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomLifecycleTests.ShutdownSealsAdmissionDrainsAndCanRestart
failed with: post-shutdown load returned Success (0), expected ServerOverloaded (15).
also failed: none (measured with --gtest_filter=LoomLifecycleTests.*)
```

```text
test:        LoomLifecycleTests.FacadeRoutesOwnershipRejectsLlamaOverridesAndDirectClientGate
break:       src/arbiterAI/arbiterAI.cpp:921
             'optionsOverride || !targetDevices.empty()' -> 'optionsOverride || false'
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomLifecycleTests.FacadeRoutesOwnershipRejectsLlamaOverridesAndDirectClientGate
failed with: load with targetDevices={0} returned Success (0), expected InvalidRequest (6).
also failed: none (measured with --gtest_filter=LoomLifecycleTests.*)
```

```text
test:        LoomOwnerTests.GateRejectsAdmissionAndCancelsAcceptedTurnsAcrossEpochs
break:       test-first on prior step-4 behavior before gate/epoch checks existed
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.GateRejectsAdmissionAndCancelsAcceptedTurnsAcrossEpochs
failed with: load Success instead of ServerOverloaded; provider NotImplemented instead of ServerOverloaded;
             accepted result Success instead of Cancelled; closed-gate queued result Success;
             backend calls 2 instead of 1
also failed: none (measured with --gtest_filter=LoomOwnerTests.*, 8 passed / this one failed)

test:        LoomOwnerTests.ControlledPreparationCancelsBeforeHostCreation
break:       native/loom/session.c:337 initial prepare cancellation guard
             if(cancelled && cancelled(user)) -> if(false && cancelled && cancelled(user))
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomOwnerTests.ControlledPreparationCancelsBeforeHostCreation
failed with: ARBITER_LOOM_INVALID (1), expected ARBITER_LOOM_CANCELLED (5);
             missing-definition diagnostic rather than before-admission cancellation
also failed: none (measured with --gtest_filter=LoomOwnerTests.*)

test:        LoomNativeLifecycleQualification.DISABLED_PreparedFacadeLoadUnloadAndCancelledPreparation
break:       src/arbiterAI/arbiterAI.cpp:925
             return detail::LoomController::instance().load(*info).code;
             -> return ErrorCode::NotImplemented;
command:     mm run --lock gpu --lock mem_gb:4 -- env ARBITERAI_LOOM_OWNER_PACKAGE=/mm/task/feasibility/packages/qwen3-embedding ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests --gtest_filter=LoomNativeLifecycleQualification.DISABLED_PreparedFacadeLoadUnloadAndCancelledPreparation
failed with: native package facade load NotImplemented (7), expected Success (0)
also failed: none (measured under the same lock/environment with --gtest_filter=LoomNativeLifecycleQualification.*)

test:        installed_loom_lifecycle (standalone C++17 installed consumer)
break:       same facade load-route mutation; install mutated library and relink consumer
command:     mm run --lock gpu -- /mm/task/step5-installed-consumer/installed_loom_lifecycle /mm/task/feasibility/packages/qwen3-embedding
failed with: exit 6, Expected native facade load Success, got 7
also failed: none (containing installed checks: host consumer exit 0, four SDK checks exit 0,
             lifecycle consumer alone exit 6)
```

The native mutation used a real rebuilt/reinstalled .so, with installed/versioned
artifact SHA256 compared to the just-built library. Restoration rebuilt and
reinstalled both native and ArbiterAI libraries and relinked the standalone
consumer. Source snapshots, exact mutation/command/result JSON, single/suite
logs and restored passing runs live under `/mm/task/step5-{falsification,native-falsification,facade-native-falsification}`.
All tests have a falsification recipe; no new test requires a constant/framework
exception. The installed CMake version update is dependency metadata, not an
additional behavior test. The existing four packaging tests are unchanged.


## Final results

| Check | Observed result |
| --- | --- |
| Full `./build.sh`, Loom ON / llama ON | Pass, including server and tests |
| Selected existing/configuration/lifecycle regression, Loom ON | 269/269 pass, 28 suites |
| Full `./build.sh`, Loom OFF / llama ON, SDK discovery disabled | Pass |
| Same regression selection with Loom OFF | 251/251 pass, 25 suites |
| Disabled archive native symbol references | No `arbiter_loom_*` references |
| Native owner learned-reference + facade lifecycle fixtures | 2/2 pass, no skips |
| Native facade lifecycle after final report-header compatibility adjustment | 1/1 pass |
| Installed C++17 lifecycle, llama ON and OFF | Two real NPU load/report/retirement cycles in each, pass |
| Installed unchanged host smoke + four ABI checks, both modes | Pass |
| Isolated Loom ON / llama OFF library | Pass, VibeVoice OFF; full server/test coupling remains open |
| New test falsification | Seven Google Tests + standalone installed consumer fail as intended; all restored |
| Source and native binary restoration | All mutated sources match saved pre-mutation SHA256; final native provenance matches all adapter sources |

The regression selection is:

```sh
--gtest_filter='Loom*:ModelManager*:ArbiterAI*:ChatClient*:ClientInstance*:Provider*:RequestLimits*:Completion*:ComputeGate*:TelemetryCollector*:ModelRuntimeTest.*:CacheLookupApiTest.*'
```

The native owner still observes 1252667392 bytes managed historical peak in each
of two residencies. This is XDNA fixed backing, not free memory or a total/hard
allocation limit. Learned output tolerances remain three ordered 1024-dimensional
rows, maximum absolute error <= 2e-6, norm within 2e-6 of 1, and 23 prompt tokens.
The lifecycle fixture establishes actual native preparation/retirement, not a
replacement for these learned-output checks.

The added report fields preserve the original aggregate field prefix in both
build modes. Final core/consumer builds and applicable checks were rerun after
this header layout adjustment. All mutation sources still exactly match their
saved originals (`/mm/task/step5-final-restoration.json`). The temporary
`CMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative` cache flag was removed after the
disabled check; the in-tree cache is left Loom OFF. No locks remain.

The llama-disabled verification used a separate tree and reused the already
installed vcpkg dependencies without altering that shared installed tree:

```sh
mm run --lock builder -- cmake -S . -B /mm/task/step5-no-llama-build -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_INSTALLED_DIR=/app/build/linux_x64_debug/vcpkg_installed \
  -DVCPKG_MANIFEST_INSTALL=OFF -DARBITERAI_ENABLE_LLAMA=OFF \
  -DARBITERAI_ENABLE_LOOM=ON -DARBITERAI_ENABLE_VIBEVOICE=OFF \
  -DARBITERAI_ENABLE_SHERPA=ON -DBUILD_TESTING=OFF \
  -DArbiterLoomNative_DIR=/mm/task/loom-prefix/lib/cmake/ArbiterLoomNative
mm run --lock builder -- cmake --build /mm/task/step5-no-llama-build \
  --target arbiterai --parallel 8
cmake --install /mm/task/step5-no-llama-build --prefix /mm/task/step5-no-llama-prefix
```

Configure/build `tests/installedLoom` as above against this separate prefix, then
run its `installed_loom_lifecycle` under the hardware lock. Full logs, original
source snapshots, mutation runners, restoration checks, compiler commands and
native SDK provenance are attached to task #1141's step-5 evidence. No weights
are included. The next run implements step 6; this task is not ready for overall
completion or all-modality review yet.
