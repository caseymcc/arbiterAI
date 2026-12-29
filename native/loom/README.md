# Private native Loom adapter setup

For the complete user-facing setup, prepared package matrix, configuration,
all-modality C++17 example and measured limits, start with
[Native Loom](../../docs/loom.md). This document describes the private adapter.
Historical step reports below preserve their original measurements; the
[complete matrix](../../docs/loom-matrix-qualification.md) and
[build/CI evidence](../../docs/loom-build-ci-evidence.md) record final qualification.

This optional package isolates HRX's private source interfaces and C++20/23
tooling from ArbiterAI and its C++17 consumers. It exports identity, host
creation/join and a private serialized native session with explicit retirement.
The internal C++17 owner now prepares device/package registrations and executes
finite and native text calls. ArbiterAI routes explicit facade load/unload, reporting
and shutdown through one process-wide residency controller. Provider inference
supports text completion, ordered text streaming and image-conditioned chat
through the upstream text policy and independently owned image component.
CPU-only image inspection uses the native codec table even without llama.
Text embeddings use the upstream finite-call service on the eight-column NPU,
including source tokenization and normalized prefixes.
Speech recognition uses the native continuing-input service, consumes revisions
internally and publishes only a finalized transcript after successful retirement.
Speech synthesis consumes independently owned native F32 blocks, encodes bounded
24 kHz mono PCM16/WAV and publishes only after a successful final receipt.
Image generation maps the bounded Krea preset through its existing native
generator with upstream workspace-aware waits and consumer-retirement drain.
This stable-runtime boundary passes the original publisher RGB references
through the facade and installed C++17 consumers with llama enabled and disabled.
See `docs/loom-image-stable-control.md` for the measured combination, the earlier
raw-polling candidate's intermittent failure, and test evidence.
The original feasibility proof is recorded in
`docs/loom-native-feasibility.md`; the complete matrix and build checks linked
above now cover all required modalities.

The adapter version is `0.9.0`, private ABI `1`. The native runtime source is
stable `ROCm/hrx-system@e2c41a720363911c04606ce0f4417e2d55630352`, paired with
`ROCm/hrx-loom-library@8966651c36f2895cd53ac904e32954f9213a4c55`.
This measured source/library combination retains the existing prepared program
bytes; it is not a publisher-declared SDK compatibility pair. The library
revision identifies package contracts, not a separately linked library.
The system archive SHA256 is
`3b02486d07d32d03901f41915605a21840211db4e93b040dfa55283d68d27fd8`.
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
mm run --lock gpu -- python3 native/loom/setup.py \
  --work-dir "$MM_TASK_DIR/loom-sdk" --prefix "$MM_TASK_DIR/loom-prefix"
mm run --lock gpu -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR="$MM_TASK_DIR/loom-prefix/lib/cmake/ArbiterLoomNative"
mm run --lock gpu -- ./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='LoomNativePackagingTests.*'
```

`--system-archive`, `--source-dir`, `--build-dir`, and `--dependency-cache` allow
reuse of checked setup assets/builds. A mismatching original file, extra source
file or symlink is an error (Git metadata is ignored). `--cc`, `--cxx`,
`--parser-cxx` and `--jobs` are explicit overrides.
The launcher requires `ARBITER_LOOM_PARSER_CXX` in the environment for manual
rebuilds; `setup.py` supplies it. No Bazel visibility exceptions are used.
For image admission, `buildAdapter.cmake` substitutes a generated translation
unit for the pinned image `service.c`: it includes the unchanged original, then
`imageBridge.inc`. The extension binds the native image service
only after checking its kind, context and private advance/pending/snapshot
callback identities inside the owning implementation. The adapter never casts
an arbitrary generic runtime context to an image service. This narrowly scoped
extension adds no public/header ABI and changes no upstream behavior. Updating
the source pin requires reviewing this pairing, target sources and callbacks;
changed source lists fail setup explicitly and renamed callbacks fail compilation.
The binding borrows the idle service's native generator and default request
parameters. Stable v0.3.0 predates the newer native image-consumer API, so the
adapter drives its existing preparation, residency and split-submission
interfaces directly. A second checked source overlay pairs the exact model
callbacks with their native execution owner. Upstream workspace-aware waits
advance shared capacity work; both frontiers retire before continuation, and
an explicit execution drain joins consumer retirement before releasing pins.
This second translation unit includes unchanged `model.c` and
`imageModelBridge.inc`; both target source lists are checked. No numerical or
runtime implementation is backported. The original source and dependency notices are
retained by setup.
The session links existing CMake targets for source resolution, native compiler
targets, the device group, finite registration and the modality registration
factory. The factory links upstream's HTTP projection implementations, but this
adapter never creates a transport, socket, server or HTTP claim. No upstream
source file on disk, visibility rule or compiler warning is changed.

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
mm run --lock gpu -- cmake -S tests/installedLoom -B "$MM_TASK_DIR/installed-loom-consumer" \
  -DBUILD_TESTING=ON \
  -DCMAKE_PREFIX_PATH="$MM_TASK_DIR/arbiter-prefix;$MM_TASK_DIR/loom-prefix;$(pwd)/build/linux_x64_debug/vcpkg_installed/x64-linux"
mm run --lock gpu -- cmake --build "$MM_TASK_DIR/installed-loom-consumer"
"$MM_TASK_DIR/installed-loom-consumer/installed_loom_consumer"
"$MM_TASK_DIR/installed-loom-consumer/installed_loom_tests"
```

This consumer uses `find_package(arbiterAI)` and invokes the private adapter
explicitly to check packaging. It is a native host smoke check. The same
directory also contains public-header C++17 facade consumers for actual
packages; their executions are recorded in the modality and build reports.
The package remains relocatable with its headers/library under one prefix.

### Native NPU facade embeddings

The prepared `Qwen/Qwen3-Embedding-0.6B` selection is `embedding` / `embed` /
`bfp16ebs8` / `source`, with `xdna://0?columns=8`. Use the explicit `loom_options`
configuration below with `context_tokens: 128`; other context bounds are
rejected because the source composition has a fixed 128-slot cohort.
The provider validates the prepared card's service version, cohort, dimensions
and normalization contract. GPU execution is not offered for this selection.

```cpp
arbiterAI::EmbeddingRequest request;
request.model="local-loom-embedding";
request.input=std::vector<std::string>{"The library is open on Saturday.", "Bonjour, le monde."};
request.dimensions=256;
arbiterAI::EmbeddingResponse response{};
const arbiterAI::ErrorCode code=ai.getEmbeddings(request, response);
```

String and ordered string-array inputs are supported; explicit token arrays
are outside this facade API. Dimensions are 1–1024, default 1024. The prepared
preset's example dimension is not silently used as a request default. The
native source normalizes the requested prefix itself; the provider verifies
finite values, L2 norm (absolute tolerance 2e-6), row indices and dimensions.
No local re-normalization hides bad native output. Committed usage includes
the publisher EOS token and has zero completion tokens. On provider failure,
vectors are empty and token usage is unavailable (`-1`).

One call has 1–16 sequences. Each token count, including EOS, rounds up to eight
slots; their sum must fit 128. Source policy performs exact tokenization and
rejects over-capacity sequences/cohorts with `InvalidRequest`; no truncation,
automatic batch splitting or downloading occurs. Nine nine-token sequences
are rejected even though their 81 actual tokens are below 128, because they
require 144 aligned slots. Outer concurrency, queue and residency stay bounded
at the configured limits (one executing call and one resident package).
The host-input allowance bounds retained serialized input, not total process
memory. Fixed NPU backing uses the existing owner-turn stop threshold and
does not establish a hard total-memory cap.

Result data is published only after successful finite-call collection.
Native failures after a response callback, malformed output and gate
cancellation remain failures. A direct provider call checks the compute gate;
the facade keeps its existing wait-for-compute behavior. Accepted work drains
through the same owner before unload or shutdown releases native resources.
Cancellation is observed at native owner turns; a device segment already
submitted may be noninterruptible.

Opt-in qualification fails for missing assets/devices and never skips:

```sh
export ARBITERAI_LOOM_OWNER_PACKAGE=/absolute/prepared/qwen3-embedding
export ARBITERAI_LOOM_OWNER_REFERENCE=/absolute/native-embedding-response.json
export ARBITERAI_LOOM_EMBEDDING_REFERENCE=/absolute/pinned-library/model/Qwen/Qwen3-Embedding-0.6B/test/reference.json
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_also_run_disabled_tests --gtest_filter='LoomNativeEmbeddingQualification.*'
mm run --lock gpu -- "$MM_TASK_DIR/installed-loom-consumer/installed_loom_embedding" \
  "$ARBITERAI_LOOM_OWNER_PACKAGE" "$ARBITERAI_LOOM_OWNER_REFERENCE" \
  "$ARBITERAI_LOOM_EMBEDDING_REFERENCE"
```

The independent publisher F32 file must be beside its reference JSON.
Tests deny sockets and process execution before native host creation and
disable config sync. See [step 8 evidence](../../docs/loom-embedding-evidence.md)
for exact references, tolerances, host prerequisites and falsification recipes.

For a Loom-only library, examples and test build, configure
`ARBITERAI_ENABLE_LOOM=ON`, `ARBITERAI_ENABLE_LLAMA=OFF`,
`ARBITERAI_BUILD_SERVER=OFF`, `ARBITERAI_ENABLE_VIBEVOICE=OFF` and
`BUILD_TESTING=ON`, then run `./build.sh`.
The existing HTTP server requires llama; enabling it with llama disabled fails
at configure time with instructions. `ARBITERAI_BUILD_SERVER` defaults to the
llama setting in a fresh build. A reused cache must set it explicitly when
switching modes. Route integration tests compile with the server, and
llama-runtime tests compile with llama. The Loom tests, including deterministic
six-service ownership checks and opt-in native cases, remain available without
either. Other optional engines keep their own settings.
VibeVoice's existing separate static ggml linkage relies on llama (issue 1143);
this qualification disables it explicitly rather than changing that provider.

See [build/CI checks](../../docs/loom-build-ci.md) for reproducible mode switching,
relocated C++17 consumption and the strict all-row qualification runner.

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
The native session adds libstdc++ and libgcc_s to the host-only package's libc
and libm dependency closure. These are runtime dependencies, not consumer
compiler/header requirements.

## Private ownership (step 4)

`LoomOwner` is an internal serialized worker, not a new public facade. It owns
one backend, host, explicit device group and prepared package. Its one execution
slot satisfies any configured positive `max_concurrency` ceiling; this version
does not promise parallel native requests. At most `max_queue` other commands
wait FIFO. Zero permits one executing command with no waiter. Accepted input
bytes, including the active command, cannot exceed `host_memory_mb` MiB.
That bound covers retained request input, **not** total process memory, compiler
allocations, decoded media, response buffers or user callback captures. Modality
translation must add its own input/output limits before exposing this owner.
No second package is admitted: switching requires successful retirement first.

The native session retains copied descriptor strings, resolved source/card
ownership and the factory configuration through registration retirement.
Upstream owns moved request builders/receipts. A result callback receives a
temporary copied chunk on the serialized owner. The outer command retains its
input, callback and cancellation storage until the call has collected its CPU
borrowers. Native model/device captures can outlive terminal request status and
are joined separately during retirement. Wake callbacks only post a notification;
their storage survives observer detachment and the final native callback access.
Internal callers must retain the owner through each operation; callbacks cannot
destroy it or synchronously wait on it. Reentrant submit/close returns an error.

Shutdown atomically seals admission, drains accepted commands and then retires
the service, model, group and host in that order. A release error preserves all
remaining owners and diagnostics for explicit `close()` retry. Destruction
retries rather than freeing a live owner; a persistent platform release failure
can therefore make final destruction wait indefinitely. There is no unsafe
timeout, detached cleanup thread or preserve-by-leaking path. No reporting entry
is removed before close succeeds. Facade and telemetry reporting read the same
controller, including in llama-disabled library builds. Current RAM/VRAM is
unavailable (`memoryUsageAvailable=false`, C++ values -1, server JSON null);
the native managed historical peak is not current residency.

A closed compute gate rejects native load/submit and every direct Loom provider
entry point. Facade streaming retains its normal gate wait notifications. Epochs
also detect a gate close/open entirely between native turns. Interrupted requests
cancel at safe turns; accepted compiler, CPU and device segments still drain.
The additive `arbiter_loom_session_prepare_controlled` entry point applies the
same checkpoint rule during preparation. Retirement always drains, even while
the gate remains closed. Shutdown seals the shared controller before waiting
for loads and accepted requests, and releases dependencies only after retirement.
Reinitialization reopens admission only after retirement. Resource-changing
loads require explicit successful unload; no package is automatically evicted.

Cancellation is sampled at owner turns with a 10 ms notification timeout.
Already accepted CPU/JIT/device segments cannot be interrupted; collection and
native capture retirement remain mandatory. Cancellation after native submission
stops that session; reload is required before new work. Terminal backend failures
seal outer admission, and queued commands receive errors. A throwing user output
callback is contained, requests cancellation, and receives a failed result after
collection. Native failures after output are never converted to success.

AMDGPU selects elastic pool backing with the configured native physical
allowance. XDNA selects fixed backing explicitly: this pinned driver cannot
qualify the elastic mapping-source route (`UNAVAILABLE: no native memory route
supports the complete pool scope and placement`). For fixed backing, committed
managed bytes are checked at owner turns and excess stops further execution;
allocation may overshoot between checks. This is an observed admission/stop
threshold, **not** a hard allocation or total-memory guarantee. Native pool
statistics exclude compiler/host snapshots, HAL/driver overhead and potentially
native padding. The optional observation reports only measured managed backing,
never total/free device memory. Further package-specific preflight and modality
bounds remain necessary.

The internal finite-call transport is exercised by an opt-in native owner check:

```sh
mm run --lock gpu --lock mem_gb:4 -- env \
  ARBITERAI_LOOM_OWNER_PACKAGE=/absolute/prepared/qwen3-embedding \
  ARBITERAI_LOOM_OWNER_REFERENCE=/absolute/step1-native-reference.json \
  ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNativeOwnerQualification.DISABLED_PreparedEmbeddingRetires'
```

Run that suite alone: it denies socket/connect/exec syscalls in the test process
before native host creation. Missing requested assets fail, rather than skip.
It compares all three 1024-dimensional rows with the independent step-1 native
reference (maximum element error 2e-6, norm error 2e-6, exact indices and 23 input
tokens), repeats the request, then requires full retirement in each of two
sequential residency cycles. It is an owner
integration check, not facade embeddings support or the final all-modality
qualification. The default deterministic `LoomOwnerTests.*` needs no devices,
weights, network, credentials or subprocess inference.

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

These are historical configuration examples, **not** an allocation guarantee.
Use the complete guide's six-model configuration for the measured matrix bounds.
The separate step-1 probe used different native bounds.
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


### Explicit prepared lifecycle (step 5)

`loadModel(name)` uses only the model's `loom_options`. The facade accepts an
explicit variant/context only when it exactly matches that selection. A non-null
llama runtime override or explicit GGUF GPU-index vector fails `InvalidRequest`.
Unsupported llama completion controls fail before facade/ChatClient cache lookup
and inside the provider, including explicit false/default-valued fields.

The controller validates the local card, selected service kind against mode,
preset consistency, variant/program membership and prepared asset existence.
Card and executable source paths must stay inside the canonical package. Local
checkpoint/tokenizer links into the publisher acquisition cache are supported;
no resolver, downloader, HTTP client or inference subprocess is invoked.
Prepared files are trusted immutable local inputs: changing them requires unload
and preparation again. Successful upstream preparation owns the device validation;
no GGUF inventory/fit calculation is used for Loom admission. The current device
policy requires eight-column XDNA for embedding and explicit AMDGPU for the other
service kinds. Policy acceptance alone is not a qualification claim.

The one shared controller covers all facade instances and direct providers.
A second residency or concurrent lifecycle transition fails explicitly rather
than creating another engine. Failed load is retired before another is admitted;
a failed release retains its owner (and any successful-load report) for retry.
Configuration deletion does not hide ownership from `unloadModel`. The default
build still does not require this SDK. See `docs/loom-lifecycle-evidence.md` for
step-5 validation and remaining work.

## Native text completion (step 6)

The `target-only` Qwen3.8 text selection now executes through `completion`,
ChatClient and ordered `streamingCompletion`, including the wait-notification
overload. Its prepared package uses `service=chat`, `variant=ud-q5-k-xl`,
`programs=text-source`, `device=amdgpu://0`. The measured execution selection is
context 512, concurrency 1, queue 1, residency 1, workers 4, retained-input
allowance 16 MiB and managed elastic allowance 32768 MiB. These allowances do not
bound all host/compiler/driver memory.

Sampling supports temperature, top-p, top-k and signed seed, with upstream
source defaults when omitted. `enable_thinking` goes to the source chat policy.
Positive explicit output limits must fit context; native prompt counting bounds
the combined input/output. Unsupported explicit controls fail InvalidRequest
before dispatch rather than silently falling through the parser. Image parts
require the separately prepared vision selection. Output callbacks receive content,
while complete results additionally expose reasoning and validated tool calls.
Native status after partial output is always returned to the caller. A failed
residency can require explicit unload before another request.

Run the learned checks only under the GPU lock with prepared local assets:

```sh
mm run --lock gpu --lock mem_gb:40 -- env \
 ARBITERAI_LOOM_TEXT_PACKAGE=/prepared/qwen38-text \
 ARBITERAI_LOOM_TEXT_REFERENCE=/pinned-library/model/Qwen/Qwen3.8-27B/test/reference.json \
 ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
 --gtest_filter=LoomNativeTextQualification.DISABLED_PreparedFacadeCompletionChatAndStreaming
```

Missing assets fail, never skip. The test disables socket/connect/exec syscalls
before native preparation. It compares publisher text/finish reason/token usage,
checks incremental content order, exercises positive-temperature/top-k-one and
a one-token finish limit, retires the facade residency and separately records
a real private owner's managed elastic peak. The ordinary deterministic
`LoomTextTests.*` suite needs no weights or accelerator. Detailed commands,
qualification boundaries and per-test falsification records are in
[`docs/loom-text-evidence.md`](../../docs/loom-text-evidence.md).

### Native speech recognition

The measured package is `moonshine-ai/moonshine-streaming-tiny`, prepared from
library `8966651c36f2895cd53ac904e32954f9213a4c55`, `streaming` / `transcription` /
`original` / `source`, on `amdgpu://0`. Weights/tokenizer origin is
`f8e9dfd8c562c257c151a907b7b7f2fe8ff8511a`, MIT. Use the pinned setup fetcher as
shown in `docs/loom-recognition-evidence.md`; no fetcher runs during inference.
Source/bytecode interchangeability is not claimed: this adapter accepts the
qualified `source` representation for recognition.

Configure mode `transcription`, context 512 (the immutable source decoder bound),
concurrency 1, queue 1, residency 1, workers 4, retained-input 4 MiB and managed device
backing 2048 MiB. The source has four fixed histories; the outer owner admits only
one native call at a time. Internal histories are not simultaneous package
residency. Backing limits exclude compiler/driver/codec/host/output allocations;
4 MiB bounds retained serialized requests, not total process memory.

The facade accepts `.pcm` PCM16LE mono 16 kHz and RIFF `.wav` with that same PCM
geometry (case-insensitive filename extension). Input must contain 1–655360 whole
samples (40.96 s); the complete file must be at most 2 MiB. WAV parsing checks exact
container/chunk lengths, padding, one PCM fmt/data chunk, sample rate, channels,
alignment and byte rate; ancillary chunks may be skipped. No resampling, channel
mixing, RF64, float WAV, MP3 or FLAC is advertised. Samples are converted exactly
as the publisher reference: signed PCM16 divided by 32768. Native input credit
controls chunking, with explicit EOF after the last real sample, without padding
the input clock. The upstream model alone handles its 320-sample encoder quanta.

Only absent/`en` language, absent/empty prompt, absent/zero temperature,
absent/false word timestamps/diarization, and absent/`json`/`text` response format
are accepted. Both formats return the existing complete-result struct. The
source is greedy English; it reports neither detected language nor word/speech
alignment. `language` and `segments` stay empty. `duration` is the real input
sample count / 16000, with -1 on provider failure. Local cost defaults to 0; facade
pricing may estimate cost when explicitly configured. No native usage/timing
measurements are invented. Invalid controls fail before native load/inference.

The internal C transport is `ASR1` followed by owned PCM16LE bytes. It introduces
no public C++ API or upstream dependency headers. The adapter opens the native
recognition stream, feeds only granted F32 frame credit, consumes every revision,
waits for execution and event retirement, and uses upstream's finalized-document
serializer. Only a successful final native receipt becomes a facade result;
malformed/multiple/missing output, terminal failure and gate cancellation publish
no transcript. The owner keeps input, callbacks and dependent resources alive
through collection; unload/shutdown drains accepted work. Compute-gate closure
is sampled on preparation/request owner turns. Already submitted device segments
and compiler work cannot be preempted; they must drain before release.

Opt-in native and separately installed C++17 facade checks require both assets:

```sh
export ARBITERAI_LOOM_RECOGNITION_PACKAGE=/absolute/prepared/moonshine
export ARBITERAI_LOOM_RECOGNITION_REFERENCE=/absolute/library/model/moonshine-ai/moonshine-streaming-tiny/test/reference.json
mm run --lock gpu --lock mem_gb:4 -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_also_run_disabled_tests --gtest_filter='LoomNativeRecognitionQualification.*'
mm run --lock gpu --lock mem_gb:4 -- /absolute/consumer/installed_loom_recognition \
  "$ARBITERAI_LOOM_RECOGNITION_PACKAGE" "$ARBITERAI_LOOM_RECOGNITION_REFERENCE"
```

Both checks disable config sync, deny socket/connect/exec syscalls before native
host creation, and require exact publisher transcript equality (including
punctuation) for PCM and WAV. They exercise repeated requests/residency, a 321-frame
EOF tail, exact 655360-sample maximum, rejection/replay, unavailable GPU/recovery
and actual unload. Missing
assets/devices fail; requesting the opt-in test never skips. The reference audio
is the publisher's synthesized short fixture; its reference JSON preserves Alba
MacKenna — Casual / CC-BY-4.0 attribution and upstream provenance. No recording,
weights or voices are bundled. See the evidence document for observed results,
limits and falsification commands. The sections below describe synthesis and
native image generation.

### Native speech synthesis

The measured selection is `kyutai/pocket-tts`, `streaming` / `speech` /
`english-three-voices` / `source` on `amdgpu://0`. Setup-only acquisition uses
that preset; publisher-approved access may be required. A prepared installation
is sufficient for inference. No fetcher runs inside the application. Checkpoint
CC-BY-4.0 and Alba's CC-BY-4.0 attribution obligations apply; preserve the
publisher license and voice provenance. Jean and the noncommercial fourth-voice
selection are excluded. Marius and Anna are acquired by the selected preset but
are not advertised as qualified facade voices in this revision.

Use a `mode="speech"` Loom model with `context_tokens=512`, concurrency, queue
and residency each 1. The measured example uses four workers, 8 MiB retained
input/output allowance and 2048 MiB managed elastic backing allowance. The latter
is not total application/device/compiler/driver memory. Source options explicitly
bound resident requests/batches to 1, context 512, rotary 4096, input 4096 tokens,
chunks 50 tokens, three voice slots, voice frames 192 and reference audio 16 MiB.
The upstream tokenizer and sentence splitting enforce token/chunk limits; source
rejections return errors rather than truncating the text.

```cpp
arbiterAI::SpeechRequest request;
request.model="local-pocket-tts";
request.input="The library is open on Saturday.";
request.voice="alba";               // Required: default "alloy" is unsupported.
request.speed=1;                    // Only natural speed is qualified.
request.responseFormat="wav";       // Default WAV; explicit "pcm" also works.
arbiterAI::SpeechResponse response;
const auto code=ai.synthesizeSpeech(request, response);
```

Text accepts 1–16384 UTF-8 bytes without NUL, additionally constrained by native
4096-input-token / 50-token-per-chunk policies. Output is mono 24 kHz signed
PCM16LE, either raw (`format="pcm"`) or in a canonical RIFF/WAVE container
(`format="wav"`). No resampling, external codec, subprocess, HTTP or Python
inference is used. Other voices, speed values, formats and nonempty credentials
are rejected explicitly. The native seed is fixed at zero because the existing
speech facade has no seed field. No instructions or voice upload is exposed.

The complete-result API collects copied blocks (at most 1920 frames each),
checks monotonically contiguous playback positions, and requires terminal native
success with an exact final frame clock before publishing any response. Audio
is bounded to the smaller of 120 seconds and `host_memory_mb * 1048576 - 44`
bytes, including the possible WAV header. This allowance does not describe all
host allocations or caller-owned copies. Overflow or callback failure cancels
interest and drains accepted work before releasing buffers. Gate epochs are
sampled on native owner turns; an already submitted device segment must finish
before safe collection/retirement. Unload/shutdown use the existing owner drain.

The isolated opt-in test requires both prepared synthesis and recognition
packages (missing packages/devices fail; there are no skips):

```sh
export ARBITERAI_LOOM_SYNTHESIS_PACKAGE=/absolute/pocket-tts
export ARBITERAI_LOOM_RECOGNITION_PACKAGE=/absolute/moonshine
mm run --lock gpu --lock mem_gb:4 -- \
  ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNativeSynthesisQualification.*'
# Public headers only, GCC C++17 installed-library consumer:
mm run --lock gpu --lock mem_gb:4 -- /absolute/consumer/installed_loom_synthesis \
  "$ARBITERAI_LOOM_SYNTHESIS_PACKAGE" "$ARBITERAI_LOOM_RECOGNITION_PACKAGE"
```

The test decodes the declared WAV, checks acoustic tolerances and seeded replay
across two residencies, validates PCM equivalence, rejected controls and device
recovery, then independently recognizes two sentences through native Moonshine.
This is a bounded English intelligibility/reference check, not a general human
listening evaluation, speaker-similarity claim or performance claim. Full pins,
commands, measured tolerances and test falsification are in
`docs/loom-synthesis-evidence.md`. See the image qualification below and the
complete matrix report linked at the top.

### Native image generation

Setup access is resolved: the publisher-approved prepared Krea package was
provided separately. No inference-time fetch or publisher login is used.
The implemented selection is `krea/Krea-2-Turbo`, `image-bounded-workspace` /
`image` / `int8-convrot` / `source`, on `amdgpu://0`. Preserve the Krea 2 Community
License and pinned checkpoint/quantized-checkpoint provenance; no weights,
LoRAs or images are installed with ArbiterAI.

This implementation accepts one image, eight steps (fixed by the package),
384x384 or 1024x1024, and a nonnegative signed 64-bit seed (default zero).
Omitted size selects 1024x1024. Prompt input is 1–16384 UTF-8 bytes without NUL,
subject to the upstream retained 128/512-token text-stage policy; this is not
an unlimited prompt contract. Explicit negative prompts, other counts, steps,
geometries, encodings and nonempty credentials fail. Omitted `responseFormat`
returns base64 PNG in `b64Json`; `"url"` returns a PNG data URL in `url`.
No file server or external URL is created.

Use context 512, workers 4, concurrency/queue/residency each 1, retained input/
encoded-output allowance 16 MiB and managed elastic backing allowance 28672 MiB.
The prepared preset's **805306368-byte workspace bound is not a total-memory
guarantee**. The 28 GiB managed allowance excludes compiler, application, caller
copies and driver allocations. Native available memory remains unavailable.
See the evidence document for the measured stable-runtime managed peak.

The adapter uses the upstream semantic image JSON parser as a utility and
creates no HTTP claim/transport. Its checked private binding borrows the
existing stable generator from an idle service. Owned preparation bytes remain
live through batch capture; accepted compilation and both device frontiers
retire before completion. It encodes native RGBA with the upstream PNG encoder,
copies the PNG, limits native encoded
output to 5 MiB, and applies a stricter geometry-derived facade bound plus the
configured encoded-output allowance. Duplicate, missing, oversized, invalid
signature/geometry and terminal failures publish no result. Gate epochs,
stop/drain and actual unload use the existing owner. A submitted device segment,
synchronous source preparation and CPU encoder must retire even after
cancellation. Upstream workspace-aware waits advance shared capacity work;
cancellation is checked again before the next source part. The final native
drain precedes completion and pin release.

The opt-in test and separately installed public-header C++17 consumer enforce
the original publisher references on the measured worker:

```sh
export ARBITERAI_LOOM_IMAGE_PACKAGE=/absolute/krea-2-turbo
export ARBITERAI_LOOM_IMAGE_REFERENCE=/absolute/library/model/krea/Krea-2-Turbo/test/reference.json
export ARBITERAI_LOOM_IMAGE_OUTPUT="$MM_TASK_DIR/images"
mm run --lock gpu --lock mem_gb:32 -- \
  ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNativeImageQualification.*'
mm run --lock gpu --lock mem_gb:32 -- /absolute/consumer/installed_loom_image \
  "$ARBITERAI_LOOM_IMAGE_PACKAGE" "$ARBITERAI_LOOM_IMAGE_REFERENCE"
```

The runner independently verifies PNG chunks/CRC/DEFLATE/Adler, opaque RGBA,
requested geometry and decoded RGB SHA256 against the publisher. Assertions
cover both geometries,
long/changed prompts, changed seed, data URL/replay, two residencies, unsupported
controls, unavailable device and recovery. Missing assets/devices fail rather
than skip. See `docs/loom-image-stable-control.md` for measured native and
installed-consumer results, bounds and failure evidence. The earlier mismatch
and test-first deterministic failures remain in `docs/loom-image-evidence.md`.
