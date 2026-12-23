# Loom native adapter packaging: step 2

Task #1141, 2026-12-23, `localworker-native`. This step packages a private
host-only native boundary. It does not register the provider, load a package,
or establish modality support. The learned native embedding proof belongs to
[step 1](loom-native-feasibility.md); the remaining integration and complete
matrix qualification are still required.

## Build boundary and provenance

`ARBITERAI_ENABLE_LOOM` defaults OFF. There is no Loom vcpkg dependency:
the newer native toolchain is isolated in a separate setup build/prefix.
`native/loom/setup.py` verifies the pinned archive and every original source
file, rejects extra source files/symlinks, uses upstream's dependency lock,
builds a shared adapter and installs only its own component. No upstream
source, Bazel visibility, or warning policy is changed.

The verified pins are system
`0c6717c6e97a6c8a319599f48f15f7f888c1558f`, library contract
`8966651c36f2895cd53ac904e32954f9213a4c55`, adapter version `0.1.0`/ABI `1`.
Compiler prerequisites and the scoped Clang 24 parser launcher are recorded in
[the setup guide](../native/loom/README.md). The installed provenance records
all adapter/setup file hashes, actual compiler versions, upstream dependency
lock hash and built library hash. It matches the final source files.

Replayed setup with the previously verified archive/source/dependency cache:

```sh
mm run --lock builder -- python3 native/loom/setup.py \
  --work-dir /mm/task/loom-sdk --prefix /mm/task/loom-prefix \
  --system-archive /mm/task/feasibility/system-library-pin.tar.gz \
  --source-dir /mm/task/feasibility/system-library-pin \
  --build-dir /mm/task/feasibility/system-library-pin-clang-build \
  --dependency-cache /mm/task/feasibility/system-library-pin-build/_deps
```

The step-1 probe's four added overlay files were preserved at
`/mm/task/loom-sdk/step1-probe-overlay` and removed from the upstream source
directory before the strict clean-source replay. Step-1 evidence and archive
remain unchanged.

The final shared library SHA256 is
`5657a5067a0ac2d8646b7fde6a80915c0efdf747f752732e4ce1b0b7df7fd946`.
`nm -D --defined-only` lists only five `arbiter_loom_*` functions:
ABI version, two source revisions, host creation and host release.
`ldd` reports only libc, libm and the Linux loader. This narrow host package
does not yet link the modality services or claim native inference execution.
The pinned CXX parser also builds successfully during setup.

Source and dependency notices, upstream `MODULE.cmake.lock`, setup README and
provenance install under `share/arbiter-loom-native`. Model acquisition and
publisher terms are separate. No weights, inference tools or Python execution
are installed by the adapter package.

## Observed checks

All build commands requested `mm run --lock builder`. This host reports that
`builder` is unmanaged and permits CPU builds; no GPU/device work or deployment
changes occurred. The worker metadata object is empty.

The initial and final full builds used `./build.sh` in the supplied container:

```sh
mm run --lock builder -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR=/mm/task/loom-prefix/lib/cmake/ArbiterLoomNative
mm run --lock builder -- ./build.sh
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LoomNativePackagingTests.*:ModelManager*:ModelConfig*:MockProvider*:ChatClient*:ProviderTest*:ArbiterAITest*'
```

Enabled result: **132/132 pass**, including all four native checks.

Disabled configuration uses `ARBITERAI_ENABLE_LOOM=OFF` and
`CMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative=TRUE`. The latter is reported
unused: no Loom discovery occurs. The default existing native engines and
llama remain ON. The same existing-suite selection without the four Loom
checks passes **128/128**.
An independently installed disabled-library C++17 facade consumer also builds
and runs with Loom discovery disabled; its dynamic dependencies contain no
Loom library. The explicit discovery-disable cache flag was then removed so
the next enabled run can use normal package discovery.

Manual configure diagnostics exercise the real `cmake/loomNative.cmake`:
missing package reports the setup command/prefix; mismatching metadata reports
incompatible pins; an ABI-2 binary behind ABI-1 metadata fails the executed
identity probe with status 1; missing native symbols fail link verification
with the setup diagnostic. The last two use tiny deliberately incompatible
library shims, not native inference fixtures or test falsification.

Installed C++17 checks use the committed `tests/installedLoom` project:

```sh
cmake --install build/linux_x64_debug --prefix /mm/task/arbiter-prefix
cmake -S tests/installedLoom -B /mm/task/installed-loom-relocated-consumer \
  -DBUILD_TESTING=ON \
  -DCMAKE_PREFIX_PATH='/mm/task/arbiter-prefix;/mm/task/loom-relocated-prefix;/app/build/linux_x64_debug/vcpkg_installed/x64-linux'
mm run --lock builder -- cmake --build /mm/task/installed-loom-relocated-consumer
/mm/task/installed-loom-relocated-consumer/installed_loom_consumer
/mm/task/installed-loom-relocated-consumer/installed_loom_tests
```

`loom-relocated-prefix` is a copy of the prepared native prefix at a different
path. The facade constructs, native host creation/join succeeds, and all four
installed checks pass. Compilation uses GCC 13, `-std=c++17 -Wall -Wextra
-Werror`, installed ArbiterAI/adapter headers and vcpkg headers. No HRX source,
headers, C++20/23 flags or native compiler path reaches the consumer.
The executable's runpath points to the relocated native prefix.

The existing ArbiterAI export required dependency discovery, installation of
the llama build-info helper archive, target-name export and the proper
`include/arbiterAI` header layout. These packaging fixes are included.
The imported target also accepts the existing unprefixed header include style.

Repeated the library/installed-consumer checks with Loom ON and llama,
VibeVoice and Sherpa OFF (`BUILD_TESTING=OFF` for the main project), building
`--target arbiterai`. The installed facade/native-host consumer and all four
standalone installed checks pass without llama.

**Remaining qualification limit:** full `./build.sh` with llama OFF still
fails in existing server/runtime coupling: duplicate `LoadedModel` definitions
from unconditional `modelRuntime.h` includes; VibeVoice left ON also relies on
llama's transitive ggml linkage. A trial data-type include isolation did not
address the broader coupling and was exactly restored; no runtime/server
changes are retained here. Full application/test builds with llama OFF remain
required in the later lifecycle/build steps. The final working build
configuration restores the project's default enabled engines and Loom OFF.

## Test falsification

Each mutation compiled. For each, the selected test ran alone, followed by
`--gtest_filter='LoomNativePackagingTests.*'` with the mutation still present.
Only the named test failed in each four-test suite.

Before each mutation, copied `native/loom/adapter.c`; after all mutations,
restored it byte for byte, rebuilt and reinstalled, and observed four passing
checks. Restored SHA256:
`d7b72b8d50abcb1d034e52df9efc7802142fb54ef2367684f1dba815b0aae1b2`.
Working/staged changes were checked to exclude all mutations.

Each command below has prefix
`./build/linux_x64_debug/arbiterai_tests --gtest_filter=`.

| Test | Narrow break in `native/loom/adapter.c` | Observed assertion |
|---|---|---|
| `LoomNativePackagingTests.ReportsPinnedIdentity` | Line 10: return ABI + 1 | Expected 1, got 2 |
| `LoomNativePackagingTests.HostLifecycle` | Line 63: release native host, return success with null handle | Expected non-null, got NULL on three iterations |
| `LoomNativePackagingTests.RejectsInvalidWorkerBounds` | Line 39: remove only the lower-bound guard | Input 0: expected status 1, got 2; expected bounded-worker diagnostic, got native invalid-worker diagnostic |
| `LoomNativePackagingTests.RejectsMissingOutputWithBoundedDiagnostic` | Line 34: diagnostic becomes `No output` | Five-byte buffer: expected `Loom`, got `No o` |

For all four: `also failed: none`, observed from the containing-suite run.
The bounded-worker mutation reaches the real upstream validation; it does not
throw or fail fixture construction. The handle mutation retires the native
host before withholding the result, so it does not intentionally leak workers.

Also falsified `installed_loom_consumer` with the same null-handle mutation,
rebuilt/installed to the isolated relocated prefix. Its single executable
fails with exit 1 and `Expected a non-null native Loom host, got null`.
Ran both executables in the installed project's containing suite: the smoke
fails identically and `installed_loom_tests` additionally fails only
`HostLifecycle`; the other three checks pass. Exact restoration, rebuild and
reinstall make both executables pass again.

An initial rapid same-second CMake install reused a stale .so, making the first
handle mutation appear green. That attempt is not evidence. The recorded
replay removes the isolated prefix's versioned .so before each install and
compares its bytes to the newly built library; every failure above was
observed against that verified mutated binary.

Full per-test `test`, `break`, `command`, `failed with`, `also failed` records
are posted on task #1141. No existing test was changed. Raw commands/logs and
replay drivers are retained under `/mm/task/loom-falsification`,
`/mm/task/falsify-loom-native.py`, `/mm/task/falsify-installed-loom.py` and
`/mm/task/loom-diagnostics`; the task evidence archive preserves these.
