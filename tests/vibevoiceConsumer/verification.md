# Static VibeVoice verification, task #1152

Run on 2027-01-01 inside the project container, Linux/GNU 13.3, Ninja.
The actual unchanged baseline was `655516d482e1076166bd98709a6d6b7c03f07e3d`;
the harness was committed in `48ff978` before the production fix `cd9fbf4`.
All configure/build/install jobs used `mm run --lock gpu --`.
No dependency installation, models, downloads, inference or server process
was used.

## Commands and configuration

[README.md](README.md) gives the complete standalone configure/build/run and
installed-consumer commands. The validation reused
`/app/build/linux_x64_debug/vcpkg_installed`, `/opt/vcpkg`'s toolchain,
the project's Linux chainload toolchain and custom overlay, with
`VCPKG_MANIFEST_INSTALL=OFF`. Unless noted otherwise:

```text
ARBITERAI_ENABLE_LLAMA=OFF
ARBITERAI_ENABLE_VIBEVOICE=ON
ARBITERAI_ENABLE_WHISPER=OFF
ARBITERAI_ENABLE_STABLE_DIFFUSION=OFF
ARBITERAI_ENABLE_SHERPA=OFF
ARBITERAI_ENABLE_ORPHEUS=OFF
ARBITERAI_ENABLE_ONNX_GENAI=OFF
ARBITERAI_BUILD_SERVER=OFF
BUILD_TESTING=OFF
ARBITERAI_WEB_DASHBOARD=OFF
```

The equivalent before/after root command was:

```bash
mm run --lock gpu -- cmake --build "$MM_TASK_DIR/step1/no-llama-debug" \
  --target arbiterAI-mock arbiterAI-cli arbiterAI-proxy \
  --parallel 4 --verbose -- -k 0
```

The equivalent standalone-consumer command was:

```bash
mm run --lock gpu -- cmake --build "$MM_TASK_DIR/step1/consumer-debug" \
  --target vibevoice_consumer --parallel 4 --verbose
```

Both baseline builds compiled successfully, created `libarbiterai.a`, then
failed final executable links on unresolved `ggml_backend_buffer_free`,
`ggml_free`, `gguf_init_from_file` and other ggml/GGUF symbols (exit 1).
After the fix both commands exited 0. Full pre-fix logs are task attachments
4558–4561; equivalent passing logs are 4565–4566.
This is the falsification of the link regression: its intended failure is
an unresolved provider dependency at executable link time, before runtime
assertions can execute.

## Archive selection and installed consumer

The actual Debug example/consumer commands select:

```text
/app/build/linux_x64_debug/vcpkg_installed/x64-linux/debug/lib/libvibevoice.a
```

A separately configured root Release tree, `$MM_TASK_DIR/step3/release`,
built all three explicit example targets with the same command and engine
flags above (exit 0, attachment 4569). Its actual links select:

```text
/app/build/linux_x64_debug/vcpkg_installed/x64-linux/lib/libvibevoice.a
```

In all seven actual example/source-consumer link commands, VibeVoice precedes
`libggml.a`, `libggml-cpu.a`, `libggml-vulkan.a`, `libggml-base.a`,
`libgomp.so`, `libpthread.a` and `libvulkan.so`. Debug selects the matching
`debug/lib` ggml archives; Release selects `lib`. These are the CPU/Vulkan
backends enabled in the installed ggml package. None of these llama-OFF links
contains `libllama`, `libllama-common` or `libmtmd`.
`nm -C` on the actual Debug consumer confirms definitions of `vv_capi_load`,
`gguf_init_from_file` and `ggml_backend_buffer_free`.

The Debug producer was installed into `$MM_TASK_DIR/step3/install-Debug`
and consumed from a fresh `$MM_TASK_DIR/step3/installed-Debug` tree using the
README's installed-consumer command (exit 0, attachment 4571).
The executable links and both model-free checks pass. Its CMakeLists only
finds ArbiterAI and links `arbiterAI::arbiterai`; the generated installed
config uses producer-substituted `if(ON)` to discover ggml before importing
targets. No consumer engine options, ggml discovery or manual archives were
supplied. The existing package config already discovers the unrelated base
dependencies; no extra export setup or cleanup was necessary.

The separate Release producer was installed into
`$MM_TASK_DIR/step3/install-Release` and consumed from a fresh
`$MM_TASK_DIR/step3/installed-Release` tree with `CMAKE_BUILD_TYPE=Release`.
Install, configure, executable build and both model-free checks exited 0
(attachment 4576). The actual consumer link selects Release VibeVoice and
the complete Release ggml closure, with no llama runtime archives.

## Both engines OFF

A fresh root Debug tree, `$MM_TASK_DIR/step3/both-off`, changed
`ARBITERAI_ENABLE_VIBEVOICE=OFF` and used the same excluded ggml package
directories as the missing-package check below. Configure exited 0
(attachment 4574), then:

```bash
mm run --lock gpu -- cmake --build "$MM_TASK_DIR/step3/both-off" \
  --target arbiterAI-mock --parallel 4 --verbose
```

Build exited 0 (attachment 4575). The fresh cache has no `ggml_DIR`,
`GGML_LIBRARY` or `VIBEVOICE_LIBRARY` entries; the actual executable link
has no VibeVoice, ggml, llama runtime, Vulkan or OpenMP libraries. Thus the
new dependency neither discovers nor links ggml when both engines are OFF.

## Llama coexistence

A fresh Debug standalone tree, `$MM_TASK_DIR/step3/llama-on`, changed only
`ARBITERAI_ENABLE_LLAMA=ON` in the source-consumer configuration. It built:

```bash
mm run --lock gpu -- cmake --build "$MM_TASK_DIR/step3/llama-on" \
  --target vibevoice_consumer arbiterAI-mock arbiterAI-cli arbiterAI-proxy \
  --parallel 4 --verbose
"$MM_TASK_DIR/step3/llama-on/vibevoice_consumer"
```

Both commands exited 0 and both model-free checks passed (attachments
4572–4573). Each actual link contains a single installed Debug ggml closure,
after VibeVoice; llama/llama-common/mtmd are present as expected because the
runtime was explicitly enabled. The second ggml discovery coexists with
llama's package discovery without duplicate-target errors.

## Existing named GTests

The existing owning target was buildable with llama ON. Reconfigured the
normal Debug tree with `VCPKG_MANIFEST_INSTALL=OFF` and dashboard OFF,
retaining its existing llama/VibeVoice/Sherpa ON configuration, then ran:

```bash
mm run --lock gpu -- cmake --build /app/build/linux_x64_debug \
  --target arbiterai_tests --parallel 4 --verbose
unset VIBEVOICE_MODEL_PATH
/app/build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='VibeVoiceProviderTest.TextMethodsNotImplemented:VibeVoiceProviderTest.MissingModelPathReported'
/app/build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='VibeVoiceProviderTest.*'
```

Build and both runs exited 0 (attachment 4570). The two named checks pass;
the containing three-test provider suite passes two and skips only
`SynthesizeProducesWav` because no model is configured. Existing assertions
were not changed. No llama-disabled monolithic suite/server repair was
attempted. The build emitted the already-known Sherpa/ONNX GNU-stack warning
tracked in #1144/#1153; this task leaves that dependency untouched.

## Runtime assertion falsification

The commands below used `exe="$MM_TASK_DIR/step1/consumer-debug/vibevoice_consumer"`.
For **each** mutation, only the stated return value changed; the consumer
was rebuilt successfully before running the selected check and the entire
owning harness (`"$exe"` with no arguments). Every mutated run exited 1
from the assertion. Full compile/link/run evidence is attachment 4568.

```text
test:        vibevoice_consumer TextMethodsNotImplemented (completion assertion)
break:       src/arbiterAI/providers/vibevoice.cpp:33
             completion: return ErrorCode::NotImplemented -> ErrorCode::Success
command:     "$exe" TextMethodsNotImplemented
failed with: completion: expected NotImplemented (7), got 0
also failed: none; full harness failed only TextMethodsNotImplemented,
             MissingModelPathReported passed

test:        vibevoice_consumer TextMethodsNotImplemented (embedding assertion)
break:       src/arbiterAI/providers/vibevoice.cpp:45
             getEmbeddings: return ErrorCode::NotImplemented -> ErrorCode::Success
command:     "$exe" TextMethodsNotImplemented
failed with: getEmbeddings: expected NotImplemented (7), got 0
also failed: none; full harness failed only TextMethodsNotImplemented,
             MissingModelPathReported passed

test:        vibevoice_consumer MissingModelPathReported
break:       src/arbiterAI/providers/vibevoice.cpp:61
             absent-model branch: return ErrorCode::ModelNotFound -> ErrorCode::Success
command:     "$exe" MissingModelPathReported
failed with: synthesizeSpeech: expected ModelNotFound (9), got 0
also failed: none; full harness failed only MissingModelPathReported,
             TextMethodsNotImplemented passed
```

Between mutations the source was restored from an exact byte copy. After the
last mutation it was restored, rebuilt and both checks passed again.
The restored file has SHA256
`0216d3be26da06900783761f589f88c7278b1e43a67241667daea2ba55bfd11f`
and no diff from the committed provider.

## Missing package

A fresh root Debug configure added:

```bash
-DCMAKE_IGNORE_PATH="/app/build/linux_x64_debug/vcpkg_installed/x64-linux/share/ggml;/app/build/linux_x64_debug/vcpkg_installed/x64-linux/debug/share/ggml"
```

It failed at `CMakeLists.txt:128`, the explicit required config-package
discovery, before generating any build:

```text
Could not find a package configuration file provided by "ggml"
  ggmlConfig.cmake
  ggml-config.cmake
Add the installation prefix of "ggml" to CMAKE_PREFIX_PATH or set
"ggml_DIR" to a directory containing one of the above files.
```

Exit 1, attachment 4567. No shared dependency files were changed or deleted.

## Evidence and limits

Attachment 4577 preserves inspection of fourteen actual final executable
commands; 4578 records the exact configuration flags and selected archives
from each cache. Attachment 4579 retains the configure, install/consumer,
GTest and reversible falsification scripts used in this run.

This validates Linux static linking with the installed CPU/Vulkan ggml ABI,
Debug/Release archive selection, producer-conditional installed discovery
and model-free provider errors. It does not qualify synthesis, inference,
other platforms/backends, multi-configuration installs or package relocation.
Only the existing VibeVoice GTest suite was run, not the full monolithic
suite. No provider, port, dependency ABI or unrelated package-export repair
was needed. This is a nonvisual dependency change; screenshots do not
demonstrate its result.
