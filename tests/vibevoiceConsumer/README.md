# VibeVoice static-consumer regression

This standalone project builds with `BUILD_TESTING=OFF`. Its executable links
only ArbiterAI's target and constructs the real VibeVoice provider. Referencing
the provider pulls its implementation and the VibeVoice archive into the final
link, so creating `libarbiterai.a` alone cannot pass this check.

Run inside the project container. The commands below reuse the installed vcpkg
dependencies without modifying them or running a manifest install. Set
`deps` to another existing installation if necessary. No models, credentials,
inference, server process, dashboard, or config synchronization are needed.
The server flag is supported on the actual baseline, `655516d482e1076166bd98709a6d6b7c03f07e3d`.

```bash
repo=/app
deps="$repo/build/linux_x64_debug/vcpkg_installed"
tree="$MM_TASK_DIR/vibevoice-consumer-debug"
mm run --lock gpu -- cmake -S "$repo/tests/vibevoiceConsumer" -B "$tree" -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_CHAINLOAD_TOOLCHAIN_FILE="$repo/cmake/toolchains/linux-x64.cmake" \
  -DVCPKG_OVERLAY_PORTS="$repo/vcpkg/custom_ports" \
  -DVCPKG_INSTALLED_DIR="$deps" -DVCPKG_MANIFEST_INSTALL=OFF \
  -DARBITERAI_ENABLE_LLAMA=OFF -DARBITERAI_ENABLE_VIBEVOICE=ON \
  -DARBITERAI_ENABLE_WHISPER=OFF -DARBITERAI_ENABLE_STABLE_DIFFUSION=OFF \
  -DARBITERAI_ENABLE_SHERPA=OFF -DARBITERAI_ENABLE_ORPHEUS=OFF \
  -DARBITERAI_ENABLE_ONNX_GENAI=OFF -DARBITERAI_BUILD_SERVER=OFF \
  -DBUILD_TESTING=OFF -DARBITERAI_WEB_DASHBOARD=OFF
mm run --lock gpu -- cmake --build "$tree" \
  --target arbiterAI-mock arbiterAI-cli arbiterAI-proxy vibevoice_consumer \
  --parallel 4 --verbose -- -k 0
"$tree/vibevoice_consumer"
"$tree/vibevoice_consumer" TextMethodsNotImplemented
"$tree/vibevoice_consumer" MissingModelPathReported
```

The build lock above also satisfies task-specific locked-build instructions;
the harness performs no GPU work. Outside master-mind, omit the `mm run` prefix
and choose a persistent build directory instead of `$MM_TASK_DIR`.
Ninja's `-k 0` attempts every requested link even when another fails.
For Release use a **new** tree and `-DCMAKE_BUILD_TYPE=Release`; do not reuse a
Debug cache when checking archive selection.

To reproduce only the three original examples with no wrapper project, replace
the configure source with `-S "$repo"` and omit `vibevoice_consumer` from the
build targets. All other flags remain identical.

For an installed-package consumer, use another fresh tree, configure this
project with `-DVIBEVOICE_CONSUMER_INSTALLED=ON`, the same toolchain/installed
dependency directory and `-DCMAKE_PREFIX_PATH=<ArbiterAI installation prefix>`,
then build only `vibevoice_consumer`. It calls `find_package(arbiterAI)` and
links `arbiterAI::arbiterai`; it never discovers or links ggml itself.

```bash
prefix="$MM_TASK_DIR/vibevoice-install-debug"
installed="$MM_TASK_DIR/vibevoice-installed-consumer-debug"
mm run --lock gpu -- cmake --install "$tree/arbiterai" --prefix "$prefix"
mm run --lock gpu -- cmake -S "$repo/tests/vibevoiceConsumer" \
  -B "$installed" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DVIBEVOICE_CONSUMER_INSTALLED=ON -DCMAKE_PREFIX_PATH="$prefix" \
  -DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_CHAINLOAD_TOOLCHAIN_FILE="$repo/cmake/toolchains/linux-x64.cmake" \
  -DVCPKG_INSTALLED_DIR="$deps" -DVCPKG_MANIFEST_INSTALL=OFF
mm run --lock gpu -- cmake --build "$installed" \
  --target vibevoice_consumer --verbose
"$installed/vibevoice_consumer"
```

The export retains the producer's selected raw VibeVoice archive, including its
configuration; install and consume matching configurations for these checks.
This task does not change existing package relocation or cross-configuration
limitations.

For coexistence, repeat the source-consumer configure in a fresh tree with
`-DARBITERAI_ENABLE_LLAMA=ON`, then build and run the same consumer.
For both engines OFF, configure the **root project** in a fresh tree with
`-DARBITERAI_ENABLE_LLAMA=OFF -DARBITERAI_ENABLE_VIBEVOICE=OFF` and build
`arbiterAI-mock`; the VibeVoice-specific harness intentionally requires VibeVoice.

To check missing-package discovery without touching shared dependencies, add
the following to a fresh root configure, retaining the flags above:

```bash
-DCMAKE_IGNORE_PATH="$deps/x64-linux/share/ggml;$deps/x64-linux/debug/share/ggml"
```

With VibeVoice ON this must fail at `find_package(ggml CONFIG REQUIRED)`,
identifying `ggmlConfig.cmake` / `ggml-config.cmake` and suggesting
`CMAKE_PREFIX_PATH` / `ggml_DIR`. With both engines OFF it must configure and
link without ggml or VibeVoice. Use separate caches for these two checks.

## Baseline evidence (2027-01-01, task #1152, step 1)

For a fresh red/green replay, use a disposable checkout at `48ff978`
(harness present, production fix absent) for the failing build, and the current
checkout for the passing build. Repeat the commands above with each checkout's
`repo`, separate fresh `tree` directories, and the same installed `deps`
prefix. The expected red result is a final executable link failure on ggml/GGUF
symbols, after compilation succeeds.

Production CMake and provider sources were unchanged from `655516d`. An isolated
root configure used exactly the engine flags above, Debug, Ninja and the
existing dependency directory. Compilation and `libarbiterai.a` creation
succeeded. The explicit example build exited 1; with `-- -k 0` all three final
links failed:

```text
FAILED: arbiterAI-mock
FAILED: arbiterAI-cli
FAILED: arbiterAI-proxy
undefined reference to `ggml_backend_buffer_free'
undefined reference to `ggml_free'
undefined reference to `gguf_init_from_file'
collect2: error: ld returned 1 exit status
```

The selected archive in the fresh cache and final executable commands was
`/app/build/linux_x64_debug/vcpkg_installed/x64-linux/debug/lib/libvibevoice.a`.
The commands included no ggml closure and no libllama, llama-common or mtmd.
The standalone `vibevoice_consumer` source also compiled, and its final link
failed with the same three representative unresolved symbols (exit 1).
Full logs are preserved with the task's step-1 evidence; the root build tree is
`$MM_TASK_DIR/step1/no-llama-debug`, and the focused consumer tree is
`$MM_TASK_DIR/step1/consumer-debug`.

This unresolved-symbol failure is the expected falsification of the **link**
regression: the executable must resolve the provider's actual archive
dependencies before any runtime check can run. It is not a runtime assertion
failure. Post-fix runs and narrow runtime-assertion falsification are recorded
in [verification.md](verification.md). The named checks cover completion
and embeddings returning `NotImplemented`, and a speech request with no model
path returning `ModelNotFound`. They do not qualify synthesis or inference.
