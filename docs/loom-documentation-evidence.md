# Loom documentation and example verification

Task #1141, step 15, baseline `830b0c5`, 2026-12-29 on
`localworker-native`. This step adds the current [user guide](loom.md),
[review evidence index](loom-evidence-index.md), six-model configuration and
standalone installed-library C++17 example. README/developer/example/setup
entry points now describe the complete feature and link to its measured
controls, lifecycle, licenses, access and qualification.

No product runtime, native numerical code, package, oracle, tolerance or test
source changes are made. The detailed chronological reports retain their
earlier pins and failures. In particular, the initial text `UNAVAILABLE` and
unlocalized first-GPU delay remain unresolved; successful repeats are not a
readiness fix or latency claim.

## Observed example execution

The standalone `examples/loom` CMake project uses only
`find_package(arbiterAI)` and `arbiterAI::arbiterai`. It includes installed public
headers, disables configuration sync, checks terminal errors, explicitly
loads/unloads a package and shuts down. It is outside the default example build.
Its configuration is the measured matrix profile with placeholder package
roots; only those roots are replaced in the task-owned execution copy.

Commands run inside the supplied project container:

```sh
mm run --lock gpu -- cmake -S examples/loom -B /mm/task/step15-example-on \
  -DCMAKE_BUILD_TYPE=Debug \
  '-DCMAKE_PREFIX_PATH=/mm/task/step14-installed-on/prefix;/mm/task/step14-native-prefix;/app/build/linux_x64_debug/vcpkg_installed/x64-linux' \
  '-DCMAKE_CXX_FLAGS=-Wall -Wextra -Werror -std=c++17'
mm run --lock gpu -- cmake --build /mm/task/step15-example-on --parallel 2

# Each action is a separate locked process; INPUT_OR_OUTPUT is needed for media.
mm run --lock gpu -- /mm/task/step15-example-on/arbiter-loom-example \
  /mm/task/step15-evidence/config ACTION [INPUT_OR_OUTPUT]
```

The configuration directory contains `models/loom.json`, copied from
`examples/loom/models.json` with package roots set to
`/mm/task/feasibility/packages`. Every action exits zero after successful native
unload/shutdown. The absent `unused-remote-cache` stays absent.

| Action | Observed result |
| --- | --- |
| `text` | `4`, finish `stop`, 27 total tokens |
| `chat` | `4`, finish `stop`, 27 total tokens through ChatClient |
| `stream` | `COBALT`, ordered content and successful terminal result (final source); the earlier example prompt returned `4` |
| `vision red.png` | `Red`, finish `stop`, 93 total tokens; existing exact 32x32 PNG input |
| `embedding` | Two ordered rows, indices 0/1, 256 dimensions, actual `xdna://0?columns=8` package |
| `transcribe short.pcm` | Exact `Good day, streaming speech should remain clear when the listener interrupts.`, 3.84 s |
| `speech speech.wav` | 99,884 WAV bytes, mono PCM16LE / 24 kHz / 49,920 frames / 2.08 s |
| `image fox.png` | 590,321 PNG bytes, 384x384; byte-identical to the qualified publisher-reference output |

The example's PNG SHA256 is
`414e02469ab9c2db548ced2e880d17cdbdbc632bf20d76491614b357b26e2b29`.
This matches the already independently decoded RGB oracle in the strict
qualification. The WAV is parsed with Python's standard-library `wave` solely
as an output check: RMS **0.13740739219681825**, peak **0.580078125**,
clipped fraction **0**, matching the earlier speech reference observation.
No Python model execution occurs.

The image was inspected directly and via the `image-review` skill:

```text
PASS — One recognizable red fox in snow, with no visible corruption,
tiling, channel errors, or gross geometry artifacts.
```

This is supplementary visual evidence. The original product baseline had no
Loom image generation; the final task presentation therefore shows the generated
result alone, rather than inventing a before image.

The sample itself does not install a syscall filter. Its real calls demonstrate
the documented example; the stronger socket/connect/exec-denied isolation and
quality assertions remain the unchanged native fixtures in the strict matrix.

## Native provenance

The setup README changed, so native setup was rerun using the checked source,
archive and dependency cache:

```sh
mm run --lock gpu -- python3 native/loom/setup.py \
  --work-dir /mm/task/step15-sdk --prefix /mm/task/step15-native-prefix \
  --system-archive /mm/task/krea-upstream-stable/hrx-system-e2c41a720363911c04606ce0f4417e2d55630352.tar.gz \
  --source-dir /mm/task/krea-upstream-stable/runtime-source \
  --build-dir /mm/task/krea-upstream-stable/adapter/build \
  --dependency-cache /mm/task/feasibility/adapter-setup/dependencies
```

Setup passes and the refreshed `provenance.json` matches every current adapter
input, including README. Native ABI/version and runtime/library pins are
unchanged. The rebuilt DSO remains byte-identical:
`412ae08a964762387d2f0a514771308d4c04a3df91d24d68f623c4b01456412e`.
This is checked-cache reuse, not a cold toolchain/dependency installation.

The first setup attempt incorrectly used the cached build's parent directory,
starting an unnecessary separate rebuild. Only that task-owned `mm run`
PID 542 was stopped with SIGTERM; the partial `setup.log` is retained.
The command above uses the correct cache and completed successfully.
No other deployment was stopped, evicted or reconfigured.

## Final checks in this step

The same example builds successfully against the relocated llama-disabled
installation, using GCC C++17 and public includes only:

```sh
mm run --lock gpu -- cmake -S examples/loom -B /mm/task/step15-example-off \
  -DCMAKE_BUILD_TYPE=Debug \
  '-DCMAKE_PREFIX_PATH=/mm/task/step14-installed-off/prefix;/mm/task/step15-native-prefix;/app/build/linux_x64_debug/vcpkg_installed/x64-linux' \
  -DCMAKE_CXX_STANDARD=17 '-DCMAKE_CXX_FLAGS=-Wall -Wextra -Werror'
mm run --lock gpu -- cmake --build /mm/task/step15-example-off --parallel 2
mm run --lock gpu -- /mm/task/step15-example-on/arbiter-loom-example \
  /mm/task/step15-evidence/config stream
mm run --lock gpu -- /mm/task/step15-example-off/arbiter-loom-example \
  /mm/task/step15-evidence/config embedding
mm run --lock gpu -- ./scripts/checkLoomBuild.sh disabled
python3 scripts/loomQualificationTests.py -v
```

The final source's streaming prompt returns `COBALT` and success. The
llama-disabled example executes real NPU embedding and reports ordered indices
0/1 with 256 dimensions, then successfully retires. Both compile-flag snapshots
contain `-std=c++17` and no private adapter or upstream include directory.
The disabled build runs `./build.sh` directly, passes **358/358** selected
regressions and its no-native-symbol/dependency checks. The unchanged runner
suite passes **5/5**.

All **182** local Markdown link targets in changed documents exist. The initial
ad-hoc link scanner mistakenly interpreted a fenced C++ lambda as a link; after
excluding fenced code and requiring a nonempty link label, the scan passes.
Link-target, compile-flag, binary-hash and media-format inspections are artifact
checks rather than added behavior tests; there is no corresponding product
branch to mutate.

The temporary `CMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative` diagnostic flag is
removed afterward. The primary build remains **Loom OFF**, with
llama/server/VibeVoice/Sherpa and testing ON. No locks remain held.

## Coverage and review limits

The feature's complete prior verification remains
[step 14](loom-build-ci-evidence.md): selected enabled **418/418**,
isolated llama-OFF **305/305**, disabled **358/358**, runner-contract **5/5**,
strict native **9/9**, and relocated installed real NPU consumers with
llama ON/OFF. The unchanged tests' complete failure/restoration recipes are
indexed [here](loom-evidence-index.md).

This step adds/changes **no tests**. The standalone example is runnable
application code, not a new test runner or a replacement for the existing
learned assertions. No new test requires a mutation or exemption.
A textual audit finds all **64** added Google Test declarations since the
feature baseline named in the modality/ownership/build reports; parameterized
cases and standalone/compile-only exceptions retain their detailed records
there. This name audit is not a substitute for those assertion-failure recipes.

The installed example's linker reports the existing ONNX Runtime assembly's
missing `.note.GNU-stack`; ELF inspection confirms an executable stack in the
default-provider consumer and a non-executable stack in the private Loom DSO.
That separate issue is filed as **1144**, with command/output reference
`r57804-task-step15-evidence-onnx-stack.txt`; no dependency or linker workaround
is included in this feature.
