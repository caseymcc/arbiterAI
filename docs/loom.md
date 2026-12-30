# In-process HRX Loom

The optional `loom` provider runs prepared HRX Loom packages inside ArbiterAI's
C++ process. The existing facade supports completion, ChatClient, ordered
streaming, image-conditioned chat, text embeddings, transcription, speech
synthesis and image generation. It needs neither an inference server nor
inference subprocesses. `ARBITERAI_ENABLE_LOOM` defaults to **OFF**.

The measured combinations below passed the complete nine-case native runner on
`localworker-native`. This qualification is specific to these source, package
and device selections. The initial text `UNAVAILABLE` failure and an earlier
unlocalized GPU delay remain unresolved; successful unchanged repeats do not
establish guaranteed readiness, coexistence capacity or a latency bound.
Read the [matrix report](loom-matrix-qualification.md) and
[final build results](loom-build-ci-evidence.md) with that limitation.

The [review requalification](loom-server-disabled-review-evidence.md) recorded
recurring text `UNAVAILABLE` with llama enabled and disabled, and an image
`GenerationError` in a second residency. Fresh uninstrumented strict matrices
now pass **9/9 with llama ON and OFF**, using the unchanged qualified adapter
and original oracles. The [diagnostic report](loom-native-requalification-diagnostics.md)
retains both outcomes. Their cause remains unresolved; task 1141 step 19 is
still open, and these passes do not establish a runtime fix.

## Native dependency and host prerequisites

ArbiterAI and installed applications remain C++17. A separately built private
C ABI adapter isolates the newer HRX compiler and upstream headers:

| Component | Qualified pin |
| --- | --- |
| Adapter | 0.9.0, private ABI 1 |
| `ROCm/hrx-system` | `e2c41a720363911c04606ce0f4417e2d55630352` |
| System archive SHA256 | `3b02486d07d32d03901f41915605a21840211db4e93b040dfa55283d68d27fd8` |
| `ROCm/hrx-loom-library` package contracts | `8966651c36f2895cd53ac904e32954f9213a4c55` |

This is a measured private-source pairing, not an upstream SDK compatibility
promise. ArbiterAI maintains the narrow checked overlays for image-service
binding and model execution/retirement. Setup checks original source bytes and
target source lists, retains notices and hides upstream symbols. Pin changes
require reviewing those bindings and repeating all modality/ownership checks;
do not replace the source with an arbitrary installed Loom tool or compiler
library. [Adapter setup](../native/loom/README.md) explains the boundary,
dependency closure, checksums and redistribution obligations.

The qualified host is Linux x86_64, Ubuntu **26.04.1 LTS**, kernel
**7.0.0-48-generic**, Ryzen AI Max+ 395 / Radeon 8060S (`gfx1151`).
AMDGPU srcversion is `2D617CF7524C5869599930A`; XDNA srcversion is
`164AA59DE545F6F8216470A`, NPU firmware **1.1.2.65**,
VBNV `RyzenAI-npu5`. These are actual host observations. The project container
is separately Ubuntu **24.04.5**, GCC **13.3.0**, ROCm **7.2.1**.
Other hosts/drivers are unqualified.

Provide GPU render/device access and the XDNA accelerator device to the
container. The measured container used `/dev/dri`, `/dev/kfd` and
`/dev/accel/accel0`; verify ownership/permissions and actual native activation,
not just device-node presence. Container policy must permit the native NUMA
`mbind` operation; the earlier scoped seccomp correction and diagnostics are in
[feasibility evidence](loom-native-feasibility.md). GPU activation does not
prove NPU execution: the embedding qualification must actually execute on
`xdna://0?columns=8`.

Measured physical RAM is **127102008 KiB**. GPU GTT/system storage capacity is
**130152456192 bytes**, and kernel VRAM capacity is **2147483648 bytes**.
These are shared/aperture capacities, not additive free RAM. Native allocatable
free GPU/NPU memory is unavailable. Recheck host available RAM and GPU accounting
before admission; [per-row observations](loom-matrix-qualification.md) record the
actual qualification conditions. Do not stop/evict another deployment to make
room without authorization.

## Build and install

Run inside the project container (`./runDocker.sh` from outside). On a
master-mind worker use its current hardware locks; the commands below use
`gpu` as on the qualified worker. No Loom dependency is added to vcpkg.

Setup requires CMake >=3.26, Ninja, Python >=3.11 and the pinned native
toolchains already installed: AMD Clang 22
`f58b06dce1f9c15707c5f808fd002e18c2accf7e` and Clang 24
`83ee07799c341b60965f07892f7bb3d175da05be` for the single CXX parser target,
with libstdc++ 13. Python handles setup only. Setup fetches/checks the system
archive and upstream checksum-locked dependencies; it never fetches weights.

```sh
export LOOM_WORK="$MM_TASK_DIR/loom-sdk"
export LOOM_PREFIX="$MM_TASK_DIR/loom-native"
mm run --lock gpu -- python3 native/loom/setup.py \
  --work-dir "$LOOM_WORK" --prefix "$LOOM_PREFIX"

# Bootstrap a fresh build with the project's vcpkg/toolchain settings.
mm run --lock gpu -- ./build.sh
mm run --lock gpu -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR="$LOOM_PREFIX/lib/cmake/ArbiterLoomNative"
mm run --lock gpu -- ./build.sh
cmake --install build/linux_x64_debug --prefix "$MM_TASK_DIR/arbiter-install"
```

Outside master-mind, choose persistent absolute work/install directories instead
of `$MM_TASK_DIR` and use your executor's device coordination. Setup accepts
explicit `--cc`, `--cxx`, `--parser-cxx`, `--system-archive`,
`--dependency-cache`, `--source-dir`, `--build-dir` and `--jobs` options.
Checked cache reuse is supported; a cold toolchain installation was not part
of the final build run.

CMake links/runs a device-free identity probe and rejects missing packages,
metadata, symbols or incompatible binaries with setup instructions. Deploy the
native shared library and its runtime dependencies separately from ArbiterAI;
its prefix is not copied into the ArbiterAI install. Preserve its installed
`share/arbiter-loom-native` provenance, dependency lock and notices. HRX is
Apache-2.0 WITH LLVM-exception; the CXX parser is MIT. Model terms are separate.

For Loom ON / llama OFF, additionally select:

```sh
mm run --lock gpu -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_LOOM=ON -DARBITERAI_ENABLE_LLAMA=OFF \
  -DARBITERAI_BUILD_SERVER=OFF -DARBITERAI_ENABLE_VIBEVOICE=OFF \
  -DBUILD_TESTING=ON
mm run --lock gpu -- ./build.sh
```

The existing server requires llama. VibeVoice's separate static ggml dependency
closure is tracked in issue 1143; that optional provider is explicitly OFF in
the isolated no-llama build. Loom itself does not require llama. See
[build/CI instructions](loom-build-ci.md) for mode switching, deterministic
filters, disabled-dependency checks and relocated C++17 consumers.

## Prepare packages once

Use the pinned library's `model/README.md`, each selected `OVERVIEW.md`,
`model.json` and acquisition lock. Keep payloads, source programs, policies,
tokenizers and notices with the prepared card; a checkpoint alone is
insufficient. Publisher access and license acceptance are setup actions.
Inference never acquires assets, invokes a fetcher or falls back to a service.
The existing Qwen4/GGUF deployment is not a prepared Loom package or evidence
that either native device path is ready.

The observed package acquisition used the library-declared fetcher from
`hrx-system@0c6717c6e97a6c8a319599f48f15f7f888c1558f`; this is a **setup
tool pin**, distinct from the native runtime above. In a separate setup
environment, obtain that immutable source and the pinned library:

```sh
git clone https://github.com/ROCm/hrx-loom-library.git "$MM_TASK_DIR/loom-library"
git -C "$MM_TASK_DIR/loom-library" checkout --detach \
  8966651c36f2895cd53ac904e32954f9213a4c55
git clone https://github.com/ROCm/hrx-system.git "$MM_TASK_DIR/loom-fetch-source"
git -C "$MM_TASK_DIR/loom-fetch-source" checkout --detach \
  0c6717c6e97a6c8a319599f48f15f7f888c1558f
python3 -m venv "$MM_TASK_DIR/loom-fetch-env"
"$MM_TASK_DIR/loom-fetch-env/bin/pip" install huggingface_hub==2.8.0
export PYTHONPATH="$MM_TASK_DIR/loom-fetch-source/loom/py"

# Inspect the selection and access requirements before fetching.
"$MM_TASK_DIR/loom-fetch-env/bin/python" -m loom.model.fetch_main \
  "$MM_TASK_DIR/loom-library/model/Qwen/Qwen3.8-27B/model.json" \
  --preset=target-only --dry-run --json --no-input
# After resolving access and accepting applicable publisher terms:
"$MM_TASK_DIR/loom-fetch-env/bin/python" -m loom.model.fetch_main \
  "$MM_TASK_DIR/loom-library/model/Qwen/Qwen3.8-27B/model.json" \
  --preset=target-only --output=/absolute/prepared/qwen38-text --no-input
```

Do not run these checkout commands in the ArbiterAI worktree. Archive-based
acquisition is also recorded in [feasibility](loom-native-feasibility.md).
The pinned acquisition lock fixes payload revisions/hashes; preserve the
fetch-environment package inventory as setup evidence. The example pins the
direct fetch dependency; it is not a hash-locked Python environment.

Repeat the setup fetch with each row's library model and preset:

| Prepared directory | Library model | Service / preset | Variant / programs | Device |
| --- | --- | --- | --- | --- |
| `qwen38-text` | `Qwen/Qwen3.8-27B` | `chat` / `target-only` | `ud-q5-k-xl` / `text-source` | `amdgpu://0` |
| `qwen38-vision` | `Qwen/Qwen3.8-27B` | `vision-chat` / `vision` | `ud-q5-k-xl-vision` / `vision-source` | `amdgpu://0` |
| `qwen3-embedding` | `Qwen/Qwen3-Embedding-0.6B` | `embed` / `embedding` | `bfp16ebs8` / `source` | `xdna://0?columns=8` |
| `moonshine` | `moonshine-ai/moonshine-streaming-tiny` | `transcription` / `streaming` | `original` / `source` | `amdgpu://0` |
| `pocket-tts` | `kyutai/pocket-tts` | `speech` / `streaming` | `english-three-voices` / `source` | `amdgpu://0` |
| `krea-2-turbo` | `krea/Krea-2-Turbo` | `image` / `image-bounded-workspace` | `int8-convrot` / `source` | `amdgpu://0` |

Both Qwen selections carry Apache-2.0 metadata; Moonshine is MIT. Pocket TTS
checkpoint and Alba voice require CC-BY-4.0 attribution. Use only
`english-three-voices`: it acquires Alba, Anna and Marius; **only Alba is
qualified**, and the noncommercial fourth voice Jean must not be acquired
automatically. Pocket TTS and Krea can require publisher-approved access;
the qualified prepared installations were provided separately after access
was resolved. Krea requires its **Krea 2 Community License** and checkpoint/
quantized-checkpoint provenance. Nothing here grants publisher access or
bundles weights. Preserve the reference recording's Alba attribution too.
See [speech access](loom-synthesis-prerequisite.md),
[speech qualification](loom-synthesis-evidence.md) and
[image access](loom-image-prerequisite.md).

## Configuration and bounds

Copy [the six-model example](../examples/loom/models.json) to
`/absolute/my-loom-config/models/loom.json`. Replace every
`/absolute/prepared/...` with an existing prepared directory. Pass the
**parent config directory** to `initialize()`, not the JSON filename.
The example uses the measured matrix profiles:

| Model ID | Mode | Context | Retained input, MiB | Managed backing, MiB |
| --- | --- | ---: | ---: | ---: |
| `loom-text` | `chat` | 512 | 16 | 32768 |
| `loom-vision` | `chat` | 1024 | 16 | 32768 |
| `loom-embedding` | `embedding` | 128 | 2048 | 2048 |
| `loom-recognition` | `transcription` | 512 | 4 | 2048 |
| `loom-speech` | `speech` | 512 | 8 | 2048 |
| `loom-image` | `image` | 512 | 16 | 28672 |

Every row has four workers, concurrency **1**, queue **1**, residency **1**.
One process-wide controller owns one executing call and one resident package.
Queue 0 permits no waiter; queue exhaustion returns `ServerOverloaded`.
Higher allowed concurrency ceilings do not enable parallel native execution.
Explicitly unload before switching packages; there is no automatic eviction.
Text and vision use target-only execution with no retained native session,
prefix or checkpoint cache, even when a prepared preset also describes drafting.

`host_memory_mb` bounds retained request transport; audio/image output has
additional modality bounds. `device_memory_mb` controls managed GPU elastic
backing and a sampled XDNA fixed-backing stop threshold. XDNA may overshoot
between owner turns. Neither setting bounds total host/device/compiler/driver
memory. Krea's **805306368-byte workspace bound is not a total-memory guarantee**.

`package_path` must be absolute; `card_path` is a contained relative path,
normally `model.json`. Service, variant, programs and device are explicit;
preset is optional but checked when supplied. No automatic device selection
or fallback occurs. Vision additionally declares `input_modalities:
["text", "image"]`; it uses no llama projector setting. Native loading checks
prepared assets, containment, card/service/preset consistency and device access.
Publisher-cache payload links are allowed; executable source must stay contained.
Treat all prepared inputs as trusted immutable files.

Configuration remains readable with Loom OFF; dispatch then returns
`UnsupportedProvider`. Replacing `loom_options` replaces the whole object,
including bounds; omitting it on update preserves it. An invalid update does
not change revision/persistence. Keep Loom options separate from GGUF variants,
download metadata, llama `runtime_options`, GPU-fit estimates and other
providers' option blocks. [Configuration evidence](loom-configuration-evidence.md)
records validation, layering, injection and round-trip behavior.

## Use the existing facade

The [standalone example](../examples/loom/main.cpp) exercises all six modalities,
plus ChatClient and streaming. It uses only installed public headers and
`arbiterAI::arbiterai`; no upstream/native headers enter the application.
Configuration sync is explicitly disabled. The sample's
`unused-remote-cache` path should remain absent; disabled sync still permits
reading an existing local cache.

```sh
mm run --lock gpu -- cmake -S examples/loom -B "$MM_TASK_DIR/loom-example" \
  -DCMAKE_PREFIX_PATH="$MM_TASK_DIR/arbiter-install;$LOOM_PREFIX;$(pwd)/build/linux_x64_debug/vcpkg_installed/x64-linux" \
  -DCMAKE_CXX_STANDARD=17
mm run --lock gpu -- cmake --build "$MM_TASK_DIR/loom-example"
export LOOM_EXAMPLE="$MM_TASK_DIR/loom-example/arbiter-loom-example"
export LOOM_CONFIG=/absolute/my-loom-config
mm run --lock gpu -- "$LOOM_EXAMPLE" "$LOOM_CONFIG" text
mm run --lock gpu -- "$LOOM_EXAMPLE" "$LOOM_CONFIG" chat
mm run --lock gpu -- "$LOOM_EXAMPLE" "$LOOM_CONFIG" stream
mm run --lock gpu -- "$LOOM_EXAMPLE" "$LOOM_CONFIG" vision /absolute/red.png
mm run --lock gpu -- "$LOOM_EXAMPLE" "$LOOM_CONFIG" embedding
mm run --lock gpu -- "$LOOM_EXAMPLE" "$LOOM_CONFIG" transcribe /absolute/short.pcm
mm run --lock gpu -- "$LOOM_EXAMPLE" "$LOOM_CONFIG" speech "$MM_TASK_DIR/speech.wav"
mm run --lock gpu -- "$LOOM_EXAMPLE" "$LOOM_CONFIG" image "$MM_TASK_DIR/fox.png"
```

The example explicitly loads, invokes, unloads and shuts down, checking terminal
errors even after streamed output. The qualification fixtures additionally
deny socket/connect/exec syscalls before native preparation; the sample itself
does not install that filter. Use the strict runner below to verify isolation
and quality, rather than judging success solely from sample output.

| Facade operation | Accepted controls and limits |
| --- | --- |
| `completion`, `ChatClient::completion`, `streamingCompletion` | Native source policy/tokenization; temperature >=0 within finite F32 range (nonzero subnormals rejected), top-p in (0,1] within normal F32 range, top-k >=0, signed seed, `enable_thinking`, positive `max_tokens` within context. Prompt plus output must fit native context. Omitted values use source defaults. Complete responses include committed token counts/finish reason; streaming callbacks deliver ordered content and the return code carries terminal failure. |
| Image-conditioned chat | Existing user `Message.parts` with owned PNG/JPEG bytes, matching MIME, and text parts. At most four images across history, each <=20 MiB, <=4096x4096, aspect <=200:1 and total <=4x4096x4096 pixels; prepared card and transport/context bounds may be tighter. No remote image fetch. |
| `getEmbeddings` | String or ordered string array, 1–16 rows, default 1024 dimensions or explicit 1–1024. Native normalized prefixes; no local normalization. Each sequence includes EOS and rounds to eight token slots; total <=128. No truncation or automatic splitting; nine nine-token rows overflow. Context must be 128. |
| `transcribe` | Complete `.pcm` or RIFF `.wav`, PCM16LE mono 16 kHz, 1–655360 samples (40.96 s), complete file <=2 MiB. No resampling. Language absent/`en`, empty prompt, temperature absent/0, timestamps/diarization absent/false, response format absent/`json`/`text`. Final transcript and source duration only; language/segments stay empty. |
| `synthesizeSpeech` | Explicit `voice="alba"` (facade default `alloy` fails), speed absent/1, WAV default or PCM. UTF-8 input 1–16384 bytes without NUL, further bounded by native 4096 input tokens/50 tokens per chunk. Mono 24 kHz PCM16LE; <=120 s and configured output allowance. Source seed fixed at zero; no voice upload. |
| `generateImage` | One PNG, 8 steps, 384x384 or default 1024x1024, nonnegative signed 64-bit seed (default 0). UTF-8 prompt 1–16384 bytes without NUL, further bounded by native 128/512-token text-stage policies. No negative prompt. Base64 default/`b64_json`; `url` returns a PNG data URL. Native PNG <=5 MiB plus stricter geometry/transport bounds. |

Explicit unsupported fields fail `InvalidRequest`, including false/default-valued
llama-only controls: prompt caching/checkpoints, adapters, drafting, custom
samplers/penalties, grammar/schema/logit bias, priority, timeouts, stop sequences,
min-p and response-format controls for completion. Controls are checked before
facade/ChatClient cache lookup and inside the provider. Native text tools are
translated through the upstream policy; general tool-use quality is not part of
the measured learned-reference claim. Unsupported modality operations and
nonempty credentials fail; this provider uses no cloud key.
Completion accepts an omitted provider or explicit `provider="loom"`; other
explicit provider values fail before cache lookup or native admission.
Omitted/empty `api_key` is accepted; nonempty request or ChatClient session
credentials fail. See the [completion controls review evidence](loom-completion-controls-review-evidence.md).

## Lifecycle, cancellation and diagnostics

Inference can load lazily; `loadModel()` offers deliberate preparation.
Explicit variant/context must match the selected configuration. Llama runtime
overrides or GGUF GPU-index vectors are rejected. `getLoadedModels()` reflects
successful native load and actual retirement with llama ON or OFF; configuration
deletion alone does not release ownership. Available current memory is marked
unavailable (`memoryUsageAvailable=false`, C++ -1 / JSON null); historical managed
peaks are separate observations. Unknown usage/timing is not fabricated as zero.
Local default cost zero is not a measured usage or timing value.

The owner retains input, callbacks, native receipts and output borrowers until
collection/retirement. Complete-result APIs publish only successfully retired
output; a stream can expose chunks before a terminal error. Keep callback
captures alive, and never synchronously unload/shutdown or wait on the same
owner from its callback. Reentrant submit/close is rejected.

A closed compute gate blocks provider load/inference, including direct
ChatClient calls; facade wait paths retain their normal wait notifications.
Gate epochs notice close/open between owner turns. Exposed cancellation is
sampled at safe native turns. Submitted device segments, synchronous
preparation and CPU encoding can be noninterruptible and must drain.
Cancellation after native submission stops that session; unload/reload before
new work. No shutdown-latency guarantee is made.

Shutdown seals admission, joins accepted work and retires dependencies in order.
Unload removes reporting only after successful release. Failed retirement retains
the owner/report for retry; persistent platform release failure can make final
destruction wait indefinitely rather than free borrowed storage. Keep the native
DSO available until all ArbiterAI/provider handles have retired.

Submission atomically compares the request's validated model mode and complete
Loom selection with the resident package before enqueueing. Unloading and loading
the same model ID with different package/card/device/bounds cannot redirect an
older request; it returns `ModelNotLoaded` without invoking the replacement.

For failures, retain the returned `ErrorCode` and native diagnostic in the log.
Invalid paths/selections return useful non-success results; unavailable devices
do not fall back. Capacity/gate refusal is explicit, and terminal errors after
partial output are failures. Check configuration and prepared files first, then
native device activation and actual host permissions/memory. A successful repeat
does not diagnose or repair the unresolved text `UNAVAILABLE` observation.

## Reproduce and review qualification

Run deterministic and enabled/disabled build checks using
[the build guide](loom-build-ci.md). The strict runner requires all nine rows,
fails on missing assets/devices/tests or skipped cases, strips credentials,
and runs the C++ fixtures sequentially under a separate lock for each row:

```sh
python3 scripts/runLoomQualification.py --assets /absolute/assets.json \
  --mm-lock gpu --output "$MM_TASK_DIR/loom-complete-matrix"
```

The asset manifest keys and independent publisher/native references are in the
build guide. Use a new output directory on every attempt. Setup-only fetching
is separate; the runner performs no Python model execution.

The [qualification report](loom-matrix-qualification.md) records exact publisher
revisions, all prepared content hashes, inputs, tolerances, GPU/NPU device
observations and memory bounds. Quality checks require exact text/vision
interventions, normalized ordered embedding references, exact ASR transcript,
decoded speech/acoustic checks with independent native ASR, and three original
publisher decoded-RGB image hashes. Nonempty output is insufficient.

The final observed build matrix is **418/418** selected Loom ON / llama ON,
**305/305** Loom ON / llama OFF, **358/358** Loom OFF regressions, **5/5**
runner-contract tests, and **9/9** native rows with zero missing/skipped cases.
Relocated installed C++17 consumers execute real NPU packages with llama ON/OFF;
the modality reports also record installed text/vision/audio/image execution.
CI wiring is committed but its protected self-hosted workflow was not dispatched.
[The evidence index](loom-evidence-index.md) links every implementation step's
per-test observed-failure recipes, collateral failures, exact restorations and
named artifact-only exceptions.
