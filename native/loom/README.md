# Private native Loom adapter setup (in development)

This optional package isolates HRX's private source interfaces and C++20/23
tooling from ArbiterAI and its C++17 consumers. It currently exports identity
and native host creation/join only. ArbiterAI now accepts Loom configuration
and registers the optional provider, whose inference methods currently return
`NotImplemented`. Native package ownership and inference remain unimplemented.
The native feasibility proof and the
separate remaining modality work are described in
`docs/loom-native-feasibility.md`.

The adapter version is `0.1.0`, private ABI `1`. The native runtime source is
`ROCm/hrx-system@0c6717c6e97a6c8a319599f48f15f7f888c1558f`, the system revision
declared by `ROCm/hrx-loom-library@8966651c36f2895cd53ac904e32954f9213a4c55`.
The library revision identifies the package contracts, not a separately linked
library. The system archive SHA256 is
`491d35ed527399bbab8dff7942da65b4e0d93230994921540310f2da45da12ec`.
Original source bytes are checked against that archive on each setup run.
GitHub changing archive bytes is an explicit setup failure requiring review,
not permission to bypass the hash.

Only Linux x86_64 is qualified. Setup needs CMake >=3.26, Ninja, Python >=3.11
(stdlib only), a native C/C++ toolchain and setup-time network access for
upstream's checksum-pinned dependency lock. Inference has no Python dependency.
The validated toolchain is AMD Clang 22
`f58b06dce1f9c15707c5f808fd002e18c2accf7e`, with only the pinned CXX parser
compiled by Clang 24 `83ee07799c341b60965f07892f7bb3d175da05be`, against
libstdc++ 13. Clang 22 crashes compiling that parser. A scoped compiler launcher
handles this one target; it changes no upstream source or warnings. Toolchain
binaries are prerequisites, not downloaded or silently installed by this
script. `provenance.json` records their actual versions and adapter file hashes.

Run setup separately from vcpkg. HRX needs a newer compiler than ArbiterAI's
C++17 compiler; it is not a normal vcpkg feature or part of vcpkg's shared ABI
cache. `vcpkg.json` intentionally has no Loom dependency. Disabled builds never
search for this package, execute the setup script, or acquire its dependencies.
Do not add upstream includes or toolchain flags to ArbiterAI's public targets.

Inside the supplied project container:

```sh
mm run --lock builder -- python3 native/loom/setup.py \
  --work-dir "$MM_TASK_DIR/loom-sdk" --prefix "$MM_TASK_DIR/loom-prefix"
cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR="$MM_TASK_DIR/loom-prefix/lib/cmake/ArbiterLoomNative"
mm run --lock builder -- ./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='LoomNativePackagingTests.*'
```

`--system-archive`, `--source-dir`, `--build-dir`, and `--dependency-cache` allow
reuse of checked setup assets/builds. A mismatching original file, extra source
file or symlink is an error (Git metadata is ignored). `--cc`, `--cxx`,
`--parser-cxx` and `--jobs` are explicit overrides.
The launcher requires `ARBITER_LOOM_PARSER_CXX` in the environment for manual
rebuilds; `setup.py` supplies it. No source-overlay files or broad Bazel
visibility exceptions are needed for the currently exported host boundary.
Future service interfaces will need separate, narrow review.

ArbiterAI configures by linking and executing an identity probe against the
installed shared library. Missing package, incompatible metadata, missing
symbols or incorrect binary identity fail with setup instructions. No devices,
models, downloads or sockets are touched by the probe. A shared library owns
the static native closure; the linker version script exposes only the private
adapter symbols and hides upstream symbols. Deploy `libarbiter_loom_native.so.1`
and its versioned target beside the application or in a configured loader path.
The external native prefix remains a separately installed dependency; installing
ArbiterAI does not copy it or weights.

Install/consume after building:

```sh
cmake --install build/linux_x64_debug --prefix "$MM_TASK_DIR/arbiter-prefix"
cmake -S tests/installedLoom -B "$MM_TASK_DIR/installed-loom-consumer" \
  -DBUILD_TESTING=ON \
  -DCMAKE_PREFIX_PATH="$MM_TASK_DIR/arbiter-prefix;$MM_TASK_DIR/loom-prefix;$(pwd)/build/linux_x64_debug/vcpkg_installed/x64-linux"
mm run --lock builder -- cmake --build "$MM_TASK_DIR/installed-loom-consumer"
"$MM_TASK_DIR/installed-loom-consumer/installed_loom_consumer"
"$MM_TASK_DIR/installed-loom-consumer/installed_loom_tests"
```

This consumer uses `find_package(arbiterAI)` and invokes the private adapter
explicitly to prove packaging before provider implementation. It is a native
host smoke check, **not** the later installed-consumer real-package acceptance.
The package remains relocatable with its headers/library under one prefix.

For an isolated library build without other native engines, configure
`ARBITERAI_ENABLE_LOOM=ON`, `ARBITERAI_ENABLE_LLAMA=OFF`,
`ARBITERAI_ENABLE_VIBEVOICE=OFF`, `ARBITERAI_ENABLE_SHERPA=OFF` and
`BUILD_TESTING=OFF`, then build `--target arbiterai`, install and run the same
C++17 consumer and installed native tests above. This checks Loom's independence
from llama. The existing server and main test executable still have llama
coupling (including duplicate telemetry/runtime types); a full server build
with llama disabled is not yet qualified. That integration remains part of the
subsequent lifecycle/build steps, rather than a claim of this host-only package.

Redistribution must preserve the native source and transitive notices. HRX is
Apache-2.0 WITH LLVM-exception; its CXX parser is MIT. Setup installs the upstream
`MODULE.cmake.lock`, adapter provenance, and a conservative superset of source
and dependency license/notice files under `share/arbiter-loom-native`. The
dependency lock records source URLs, hashes and patches. Audit the actual
binary dependency closure and notices before distributing a release. Model
assets have separate publisher terms and are never acquired by this script.

ArbiterAI owns this private boundary, its error translation and maintenance on
pin changes; upstream provides no versioned modality SDK compatibility promise.
The host functions start at most 64 workers and join them before release.
Compiler-enabled hosts, devices, packages, callbacks and requests remain later
implementation steps; no claim of device or modality support follows from this
package's host smoke test.

## Prepared package configuration (step 3)

Model configuration is readable in both enabled and disabled builds. Only an
enabled build registers the factory; a disabled build returns
`UnsupportedProvider` when dispatching to Loom. Config sync should be disabled
for local prepared-package runs. This configuration performs no fetching and
needs no cloud key:

```json
{
  "schema_version": "1.2.0",
  "models": [{
    "model": "local-loom-embedding",
    "provider": "loom",
    "mode": "embedding",
    "loom_options": {
      "package_path": "/absolute/prepared/qwen3-embedding",
      "card_path": "model.json",
      "service": "embed",
      "preset": "embedding",
      "variant": "bfp16ebs8",
      "programs": "source",
      "device": "xdna://0?columns=8",
      "bounds": {
        "context_tokens": 128,
        "max_concurrency": 1,
        "max_queue": 2,
        "max_resident_packages": 1,
        "workers": 2,
        "host_memory_mb": 2048,
        "device_memory_mb": 1024
      }
    }
  }]
}
```

These are example configuration values, **not** facade qualification or an
allocation guarantee. The separate step-1 probe used different native bounds.
`service`, `variant` and `programs` are explicit resolved card keys. `preset`
is optional and, when supplied, must later be cross-checked with that selection.
Use separate prepared configurations for text and vision; an image-capable Loom
model can declare `input_modalities: ["text", "image"]` without a GGUF projector.

`package_path` must be absolute. `card_path` stays relative to that directory,
without traversal, empty segments, backslashes or NULs. Configuration validation
does not read the card, require that assets exist on the configuring machine,
or probe devices. The native load path must still check real files and symlink
containment, card/package/preset agreement, service/modality compatibility,
native device availability and package-specific limits before accepting work.
The accepted device URI families are `amdgpu://N` and `xdna://N`, with optional
native query parameters. There is no automatic target selection or fallback.

Every bound is explicit. Context and memory budgets are positive signed
32-bit integers; memory uses MiB. Worker and concurrent request limits are
1–64, queue capacity is 0–1024 (zero means no waiting queue), and residency
is restricted to one package. These are configuration ceilings; native execution
must enforce any tighter package/device limits. A workspace budget is not a
total-memory bound. No default GGUF fit estimate applies to these budgets.

An update omitting `loom_options` keeps the current selection. Supplying it
replaces the complete object, including all bounds; incomplete replacement is
rejected before model/revision/persistence changes. Layered model files follow
the same rule and skip invalid entries without losing valid siblings. Changing
away from Loom clears its selection. Loom settings on other providers, llama
`runtime_options`, GGUF `variants`, `file_path`, download metadata, adapters,
backend preferences and other engines' option blocks on Loom are rejected.
Inherited incompatible settings also prevent a transition into Loom; remove and
re-add such an entry with a clean Loom config. The existing schema version and
legacy configuration behavior are unchanged.
