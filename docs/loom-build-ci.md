# Loom build and qualification checks

Loom stays OFF by default. Normal builds never fetch or discover its native
dependency. The native source/toolchain setup is separate; see
[native setup](../native/loom/README.md) for pins, notices and prerequisites.
These checks run inside the project's container. On master-mind workers,
acquire the worker's locks as shown; the scripts do not stop other deployments.

```sh
python3 scripts/loomQualificationTests.py -v
mm run --lock gpu -- ./scripts/checkLoomBuild.sh disabled
mm run --lock gpu -- ./scripts/checkLoomBuild.sh no-server
mm run --lock gpu -- ./scripts/checkLoomBuild.sh enabled /absolute/native-prefix
mm run --lock gpu -- ./scripts/checkLoomInstalled.sh \
  /absolute/native-prefix "$MM_TASK_DIR/installed-on"
mm run --lock gpu -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_VIBEVOICE=OFF -DARBITERAI_ENABLE_QWEN_TTS=OFF -DARBITERAI_ENABLE_PARAKEET=OFF
mm run --lock gpu -- ./scripts/checkLoomBuild.sh no-llama /absolute/native-prefix
mm run --lock gpu -- ./scripts/checkLoomInstalled.sh \
  /absolute/native-prefix "$MM_TASK_DIR/installed-off"
```

Build checks configure the selected mode in `build/linux_x64_debug`, invoke
`./build.sh`, require the expected deterministic suites to exist, and run the
configuration/facade/provider/ownership/gate regressions. The parameterized
`AllServices/LoomCrossModalityTests.*` filter is explicit: `Loom*` alone misses it.
Disabled checks also prohibit adapter undefined symbols or dynamic dependencies.
The scripts preserve the other engines' configured settings. A new build
directory is first bootstrapped through `./build.sh` to select the project
toolchain and vcpkg configuration.

`no-llama` builds the library, examples and test executable with
`ARBITERAI_ENABLE_LLAMA=OFF`, `ARBITERAI_ENABLE_LOOM=ON`,
`ARBITERAI_BUILD_SERVER=OFF`, `BUILD_TESTING=ON`. The HTTP server's existing
runtime/route integration remains llama-dependent and is excluded explicitly.
An explicit server-ON/llama-OFF combination fails during configuration.
Llama runtime and HTTP route tests require llama. With llama enabled,
the test target retains the route implementation and integration tests even
when the server executable is disabled (`no-server`); this preserves library,
accounting and HTTP coverage without building the application. Startup tests
that execute the server binary still require `ARBITERAI_BUILD_SERVER=ON`.
Neither condition removes Loom's native or deterministic tests. A fresh configuration
defaults the server option to the llama setting; reused caches must select it
explicitly.

For the isolated llama-OFF check, explicitly disable VibeVoice first. Its
separate static ggml linkage currently relies on llama (issue 1143); this is not
a Loom dependency and is not repaired here. Default llama-ON checks retain
VibeVoice and its deterministic provider coverage. Re-enable its option when
returning to that configuration. Pure runtime-option, scheduling and telemetry
tests remain in the no-server/no-llama test target; only their specific HTTP or
llama-engine integrations are conditionally compiled.

Installed checks require a new output directory. They install ArbiterAI, move
its prefix, then build `tests/installedLoom` using `find_package(arbiterAI)` and
the independently installed native prefix. A native host smoke and four ABI
checks run without weights. All six public-facade consumers must compile as
C++17 without native/upstream include directories. This is separate from their
real-package execution:

```sh
mm run --lock gpu -- "$MM_TASK_DIR/installed-on/consumer/installed_loom_embedding" \
  /absolute/prepared/qwen3-embedding /absolute/native-reference.json \
  /absolute/publisher-reference.json
mm run --lock gpu -- "$MM_TASK_DIR/installed-off/consumer/installed_loom_embedding" \
  /absolute/prepared/qwen3-embedding /absolute/native-reference.json \
  /absolute/publisher-reference.json
```

## Strict complete-model runner

`scripts/runLoomQualification.py` runs all nine native cases sequentially
(six modality cases plus native owner, lifecycle and cross-modality cases).
It invokes the built C++ binary, never Python model execution. Each C++ fixture
disables configuration sync and denies socket/connect/exec syscalls before
native preparation. The runner strips cloud/publisher credentials and sets new
image/audio output directories. Setup fetching is never invoked.

Provide existing absolute paths through the environment or a setup-only JSON
object passed as `--assets /absolute/assets.json`. The keys are:

```text
ARBITERAI_LOOM_TEXT_PACKAGE
ARBITERAI_LOOM_TEXT_REFERENCE
ARBITERAI_LOOM_VISION_PACKAGE
ARBITERAI_LOOM_OWNER_PACKAGE
ARBITERAI_LOOM_OWNER_REFERENCE
ARBITERAI_LOOM_EMBEDDING_REFERENCE
ARBITERAI_LOOM_RECOGNITION_PACKAGE
ARBITERAI_LOOM_RECOGNITION_REFERENCE
ARBITERAI_LOOM_SYNTHESIS_PACKAGE
ARBITERAI_LOOM_IMAGE_PACKAGE
ARBITERAI_LOOM_IMAGE_REFERENCE
```

Package variables name prepared directories, references name local files.
The publisher embedding F32 data must be next to its reference JSON.
The owner reference is the independent native embedding response described in
[native feasibility](loom-native-feasibility.md). Each package's preparation,
input/oracle provenance, bounds and controls are recorded in the
[complete matrix report](loom-matrix-qualification.md) and linked modality reports.
The runner does not acquire assets, prepare cards or modify tolerances.

```sh
# Run with the enabled build; use a new evidence directory on every attempt.
python3 scripts/runLoomQualification.py \
  --assets /absolute/assets.json --mm-lock gpu \
  --output "$MM_TASK_DIR/complete-matrix"
```

`--mm-lock` is repeatable (for example, additionally `--mm-lock mem_gb:40`).
Each row acquires/releases its locks independently. On other CI infrastructure,
omit this argument only when its executor already provides equivalent exclusive
device and compute coordination. The default timeout is 1800 seconds per row;
`--timeout` changes it and includes lock waiting time. No retries or missing-row
fallback occur.

The runner requires exactly the named completed test for each row, no XML
failure/skip child, and a zero process exit. A disabled build that selects zero
tests fails. Missing assets/devices, a missing case/XML file, skipped cases,
wrong names, process failures and timeouts are failures. The output contains
per-row command/log/XML evidence and `summary.json`; only nine successful rows
produce `status="passed"`. On failure the incomplete summary and diagnostics
remain. Ordinary disabled learned tests are not proof of qualification.

## CI provisioning

The regular GitHub workflow runs the CPU-only runner-contract tests and
Loom-OFF regressions with the server executable enabled and disabled on
pull requests/pushes, restoring the server build before the remaining checks
and packaging, preserving its existing build,
dashboard and provider checks. Enabled native coverage is explicitly dispatched
using `loom_native`; `loom_models` additionally requires the complete matrix and
real NPU execution through both installed consumers.

The native job requires a trusted `loom-native-mm` Linux x86_64 self-hosted
runner inside the project container, protected `loom-native` environment,
the documented pinned compiler prerequisites, GPU/NPU driver and device access,
and an active master-mind compute-lock context. Provision these explicitly
before enabling it; ordinary GitHub-hosted runners do not supply them.
The job runs `native/loom/setup.py` at the checked-in source pins. It does not
substitute a fake native library. Its evidence and provenance are archived.
Never enable this shared accelerator job for untrusted pull-request execution.

For `loom_models`, the runner must also supply `ARBITERAI_LOOM_CI_ASSETS`
(absolute JSON manifest path). Both installed consumers use that same manifest's
embedding package and independent native/publisher references for actual inference.
These are local paths, not access tokens.
Model license/access preparation remains an administrator's setup action;
the job does not fetch weights, acquire additional voices or stop deployments.
The concurrency group serializes this workflow's native jobs; the worker locks
also coordinate with non-CI work.

Observed commands, results, the corrected evidence-directory failure and
per-test falsification recipes are in [step 14 evidence](loom-build-ci-evidence.md).
