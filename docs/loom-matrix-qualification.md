# Native Loom package matrix qualification

Task #1141, step 13, on `localworker-native`, 2026-12-29. This report
qualifies prepared packages through the existing C++ facade. It preserves
step-13 observations and failure history. Subsequent completed
[build/CI verification](loom-build-ci-evidence.md), the current
[setup/API guide](loom.md) and the [test evidence index](loom-evidence-index.md)
record the final feature; references below to later steps describe the state
at this measurement.

## Boundary and assets

The product executes inside the C++ process. The private adapter is **0.9.0,
ABI 1**, with these unchanged pins:

| Component | Exact identity |
| --- | --- |
| `ROCm/hrx-system` source | `e2c41a720363911c04606ce0f4417e2d55630352` |
| Source archive SHA256 | `3b02486d07d32d03901f41915605a21840211db4e93b040dfa55283d68d27fd8` |
| `ROCm/hrx-loom-library` | `8966651c36f2895cd53ac904e32954f9213a4c55` |
| Prepared adapter `.so` SHA256 | `412ae08a964762387d2f0a514771308d4c04a3df91d24d68f623c4b01456412e` |
| Adapter prefix | `/mm/task/krea-upstream-stable/native-prefix` |
| Package root | `/mm/task/feasibility/packages` |

This is the measured private source/library combination described in
[the stable-runtime report](loom-image-stable-control.md), including its
narrow private overlays and maintenance obligations. It is not a separately
versioned upstream modality SDK. No numerical implementation, package,
publisher oracle or tolerance changed in this step.

Assets were already acquired during setup. This run hashes **every prepared
content file**, follows payload links, and requires every locked payload SHA256 to
occur in its package. The evidence's `package-manifest.json` records all
467 file entries, sizes, hashes, publisher origins and revisions. Shared
payloads are hashed once by resolved path, size and modification time.
No weights are committed or downloaded during inference.

An additional comparison verifies **436 local-origin entries** covering
**435 distinct prepared paths** byte-for-byte against the pinned library tree,
including programs, shared policies/motifs and local notices.
`local-origin-checks.json` records each comparison. Some
prepared cards retain the setup host's absolute origin metadata; the evidence
checker maps only that recorded `feasibility/library` prefix to the same tree
inside the container. It does not modify cards or supply an inference fallback.

Each package uses the prepared relative card `model.json`:

| Directory / model | Service | Preset | Variant | Programs |
| --- | --- | --- | --- | --- |
| `qwen38-text` / `Qwen/Qwen3.8-27B` | `chat` | `target-only` | `ud-q5-k-xl` | `text-source` |
| `qwen38-vision` / `Qwen/Qwen3.8-27B` | `vision-chat` | `vision` | `ud-q5-k-xl-vision` | `vision-source` |
| `qwen3-embedding` / `Qwen/Qwen3-Embedding-0.6B` | `embed` | `embedding` | `bfp16ebs8` | `source` |
| `moonshine` / `moonshine-ai/moonshine-streaming-tiny` | `transcription` | `streaming` | `original` | `source` |
| `pocket-tts` / `kyutai/pocket-tts` | `speech` | `streaming` | `english-three-voices` | `source` |
| `krea-2-turbo` / `krea/Krea-2-Turbo` | `image` | `image-bounded-workspace` | `int8-convrot` | `source` |

Publisher origin revisions, separate from the library/adapter pins:

| Package | Publisher origins and revisions |
| --- | --- |
| Text and vision | `Qwen/Qwen3.8-27B@1d4bf0f2ff6012fd82039f2fa52739d0dd7c60c0`; `unsloth/Qwen3.8-27B-GGUF@f1bfb127c64f7072bdd2cad55f258b9c8b2910fe` |
| Embedding | `Qwen/Qwen3-Embedding-0.6B@97b0c614be4d77ee51c0cef4e5f07c00f9eb65b3` |
| Recognition | `moonshine-ai/moonshine-streaming-tiny@f8e9dfd8c562c257c151a907b7b7f2fe8ff8511a` |
| Synthesis | `kyutai/pocket-tts@7f364c05d1be3faf2b234cdbe4cbb68a026d4218`; tokenizer `kyutai/pocket-tts-without-voice-cloning@00eac05ed3d16bdc3f6b5d598874019c34a89214`; stock references `kyutai/tts-voices@323332d33f997de8394f24a193e1a76df720e01a` |
| Image | `krea/Krea-2-Turbo@98e0fe118d17c9e3547fbb2e25acdbae2cadf7c7`; `Comfy-Org/Krea-2@1171f4dc7e325bf3734586942e737872506c73e1` |

Card license metadata is Apache-2.0 for both Qwen models, MIT for Moonshine,
CC-BY-4.0 for Pocket TTS and the Krea 2 Community License for Krea. Separate
voice/payload notices and acquisition/access requirements remain those in
the [synthesis](loom-synthesis-evidence.md) and
[image prerequisite](loom-image-prerequisite.md) reports. Publisher access
and fetching are setup operations. Only Alba is qualified here. The prepared
voice files are `alba.wav`, `anna.wav` and `marius.wav`; the noncommercial
fourth voice is absent and its request is rejected.

## Host, device and memory observations

Fresh actual-host inspection runs through `mm run --lock picard`, outside
the container:

- Host: Ubuntu **26.04.1 LTS**, AMD Ryzen AI Max+ 395 with Radeon 8060S,
  x86_64, kernel **7.0.0-48-generic**.
- AMDGPU module srcversion: `2D617CF7524C5869599930A`; GPU PCI
  `0000:f4:00.0`, revision `0xc1`, native compiler target `gfx1151`.
- XDNA module srcversion: `164AA59DE545F6F8216470A`; NPU PCI
  `0000:f5:00.1`, firmware **1.1.2.65**, VBNV `RyzenAI-npu5`.
- Container: Ubuntu **24.04.5 LTS**, GCC **13.3.0**, ROCm installation
  **7.2.1**. The container shares the host kernel; these user-space versions
  are recorded separately from the actual kernel modules. The adapter's
  libamdf path does not establish a dependency on a running ROCr/XRT service.

Host `MemTotal` is **127102008 KiB**, measured rather than inferred from
the nominal 128 GB product specification.

Separate native `amdf-info --activate --format=json` invocations select
`amdgpu://0` and `xdna://0`. Both return exit 0, complete activation,
`device_destroyed=true` and no cleanup errors. GPU activation alone is
insufficient evidence for NPU execution. NPU activation reports eight columns
and six rows, fixed-full-array placement and time-sliced context capability.
The learned embedding tests execute on `xdna://0?columns=8`.

Native discovery reports **130152456192 bytes** of system-backed storage;
both device-local pool arrays are empty. Kernel GPU accounting separately
reports **2147483648 bytes VRAM** and **130152456192 bytes GTT** capacity.
These are shared system/aperture observations, not additive independent RAM,
free memory, or an allocation guarantee. Actual allocatable device-free
memory is **unavailable**, including for the NPU.

`inventory.py` retains host/container OS, kernel, module versions, firmware,
permissions and memory readings. `observe.py` externally samples each test
process once per second, retaining `/proc/meminfo`, GPU sysfs accounting,
process RSS/high-water readings, seccomp state and native device `fdinfo`.
Its Python process only observes and launches the C++ test executable; it
performs no model execution. Linux child resource usage also records maximum
process RSS. These observations exclude neither driver allocations nor other
applications and are not a per-model total-memory measurement.

All qualification/build jobs hold `gpu`, with the lock released between rows.
The worker manages `gpu` and `picard`; no other managed memory/build resource
is advertised. No deployment was stopped, evicted or reconfigured.

## Execution settings and reference contracts

Each row uses concurrency **1**, queue **1**, residency **1**, and **4** host
workers. Package switching is sequential and native retirement precedes the
next residency. The six learned modality profiles' retained input and device
settings below are MiB:

| Row | Native device | Context | Retained input | Managed backing stop threshold |
| --- | --- | ---: | ---: | ---: |
| Text | `amdgpu://0` | 512 | 16 | 32768 |
| Vision | `amdgpu://0` | 1024 | 16 | 32768 |
| Embedding | `xdna://0?columns=8` | 128 | 2048 | 2048 |
| Recognition | `amdgpu://0` | 512 | 4 | 2048 |
| Synthesis | `amdgpu://0` | 512 | 8 | 2048 |
| Image | `amdgpu://0` | 512 | 16 | 28672 |

The independent NPU owner/lifecycle fixtures use the embedding profile.
The cross-modality fixture uses 16 MiB retained input for every turn; its
seven-turn profile is recorded in the linked lifecycle report.

The GPU elastic allocator uses its bounded allowance; the owner samples
managed backing at safe turns. The NPU has fixed backing, so its stop threshold
is explicitly **not a hard allocation cap**. Neither threshold bounds total
application/compiler/driver memory. Krea's **805306368-byte workspace bound**
is also not a total-memory guarantee. Unknown facade memory and timings remain
unavailable, and token usage is published only where native counts exist.

Cancellation and gate epochs are observed at safe owner/native turns.
Synchronous preparation, submitted device segments and CPU encoding can be
noninterruptible; unload/shutdown drain accepted ownership before releasing
dependencies. The lifecycle checks establish no hard interruption or shutdown
latency bound.

The unchanged qualification checks require:

- **Text:** facade completion and ChatClient, both streaming paths, exact
  publisher arithmetic/instruction text, finish reasons and committed usage;
  incremental ordered chunks, seeded sampling controls and an explicit
  one-token output limit. Source policy/tokenization owns message formatting.
- **Vision:** PNG and JPEG through existing content parts, exact red/blue
  answers and token counts, four-image order, streaming, and a changed answer
  when the image is removed. Response caches are bypassed and asserted unused.
- **Embedding:** ordered three-row 1024-dimensional output, publisher cosine
  at least **0.995**, native element tolerance **2e-6**, normalization tolerance
  **2e-6**, reordered normalized prefixes at dimensions 1/64/256/1024,
  string/array equivalence, exactly 128 tokens including EOS, and the
  **128 aligned token-slot cohort bound**. Sixteen short rows fit; seventeen
  or nine nine-token sequences overflow and fail, then valid replay succeeds.
- **Recognition:** the publisher's 61440-frame, 16 kHz mono PCM16 recording
  in raw/WAV form, **exact transcript** and **3.84 s** source clock. A
  non-quantum tail and exactly **40.96 s** of input succeed; excess duration,
  unsupported language and unavailable-device cases fail without stale output.
- **Synthesis:** Alba, speed **1**, decodable **24 kHz mono PCM16 WAV** and
  identical raw PCM; duration 1–8 s, RMS 0.01–0.4, peak at least 0.05,
  fewer than 1% clipped samples. Two sentences differ and replay exactly after
  retirement. Independently executed native Moonshine must recover both exact
  word sequences after case/punctuation normalization. Default `alloy`,
  `jean`, other speeds/codecs and native input/chunk token overflows fail.
- **Image:** one PNG, package-fixed **8 steps**, seed 0, **384x384** and
  **1024x1024**, base64 and PNG data URL decoding. Exact publisher decoded-RGB
  SHA256 values are required for short/default, short/384 and long/1024
  prompts. Changed seed/prompt must change pixels; replay, second residency,
  invalid controls, unavailable-device recovery and actual unload are checked.

Exact inputs, requests, assertions and previous falsification recipes are in
the unchanged `tests/loomNativeOwnerTests.cpp`, shared qualification headers
and modality reports:
[text](loom-text-evidence.md), [vision](loom-vision-evidence.md),
[embedding](loom-embedding-evidence.md),
[recognition](loom-recognition-evidence.md),
[synthesis](loom-synthesis-evidence.md),
[image](loom-image-stable-control.md) and
[cross-modality lifecycle](loom-cross-modality-lifecycle-evidence.md).

## Isolation and reproducibility

Each native qualification test installs a syscall filter denying `socket`, `connect`, `execve` and
`execveat` before native host creation. Subsequent native threads inherit it.
Owned configuration fixtures disable sync and use an absent owned cache.
No HTTP transport, `loom-serve`, inference subprocess, Python model execution,
automatic download or cloud credential is used. The external launch script
also unsets provider keys and Hugging Face tokens.

Evidence scripts under `/mm/task/step13-evidence` contain exact commands:

```sh
mm run --lock picard -- python3 "$E/inventory.py" > "$E/actual-host.json"
mm run --lock gpu -- /bin/bash "$E/prepare.sh"
mm run --lock gpu -- python3 "$E/assets.py"
python3 "$E/verify-local-origins.py"
mm run --lock gpu -- "$SDK/venv/bin/amdf-info" \
  --device=amdgpu://0 --activate --format=json
mm run --lock gpu -- "$SDK/venv/bin/amdf-info" \
  --device=xdna://0 --activate --format=json
"$E/run-matrix.sh"
python3 "$E/verify-matrix.py"
```

Here `E=/mm/task/step13-evidence` and
`SDK=/mm/task/krea-upstream-stable`. `prepare.sh` configures Loom ON using the
pinned adapter prefix, disables dependency fetching and runs `./build.sh`
directly inside the project container. `run-matrix.sh` supplies explicit local
package/reference paths and executes each row under its own lock:

```sh
mm run --lock gpu -- python3 "$E/observe.py" Text \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNativeTextQualification.*' \
  --gtest_output="xml:$E/Text.xml"
```

The other row names are Vision, Embedding, Recognition, Synthesis, Image,
Owner, Lifecycle and CrossModality. The final verifier requires exactly the
named executed, completed test for **every** row, zero failures/skips and exit
0, plus observation of the appropriate native device handle. A nonexistent
filter's successful zero-test exit is insufficient. Assets/devices missing
from a requested row fail qualification. Portable runner/CI wiring is step 14.

## Failure history

The first strict run failed its text row at
`loomNativeOwnerTests.cpp:276`: `ai.completion` returned
**GenerationError (8)** instead of success, with diagnostic
`UNAVAILABLE; additional failure: UNAVAILABLE; additional failure:
UNAVAILABLE; additional failure: UNAVAILABLE`. No text was published.
Google Test recorded **11155 ms**, process exit 1; the strict runner stopped
and did not silently skip that row. Initial host available memory was
**36552936 KiB**, with GTT used **52208107520 bytes** and VRAM used
**1098297344 bytes**. Samples show native GPU backing growing before the
failure and releasing afterward. This capture does not distinguish native
preparation from request execution as the failure's origin.

The adapter binary and all package payload hashes matched. Basic GPU and NPU
activation passed. The scoped NUMA `mbind` probe also passed. A diagnostic NPU
embedding suite passed in **16123 ms**, and recognition passed in **32833 ms**.
The unchanged text repeat passed in **21103 ms**, including a second native
residency and a **20120084480-byte** managed elastic backing observation.
`initial-attempt/` and `diagnostic-passes/` retain these distinct runs.

The cause of the initial `UNAVAILABLE` is **unresolved**; no driver, native,
numerical, package or reference change was made in response. A successful
repeat does not establish a fix, guaranteed readiness, a latency bound or
coexistence capacity. The earlier unlocalized GPU delay from
[step 12](loom-cross-modality-lifecycle-evidence.md) and earlier Krea candidate
history also remain part of the evidence.

## Final results

The fresh strict run passes **9/9 executed tests**, with **zero missing or
skipped rows**. The XML/process/device-handle verifier passes for all nine.
The six learned modality checks pass together with independent native NPU
ownership, facade lifecycle and the seven-turn mixed-device lifecycle check.
The latter retires text, embedding, vision, recognition, speech, image and
embedding-return in one process, including gate transitions, queued
cancellation, capacity refusal, switching, unload and shutdown.

| Row | Test duration, ms | Initial available RAM, KiB | Minimum sampled available RAM, KiB | Process maximum RSS, KiB |
| --- | ---: | ---: | ---: | ---: |
| Text | 12652 | 41557844 | 21714512 | 413252 |
| Vision | 17574 | 41887856 | 20357828 | 421772 |
| Embedding | 16806 | 41503884 | 39732780 | 1597728 |
| Recognition | 32473 | 40842968 | 40501676 | 166876 |
| Synthesis | 110847 | 41652112 | 40671412 | 190068 |
| Image | 161815 | 42621740 | 18932448 | 401304 |
| Owner | 15151 | 42065580 | 40495780 | 1482596 |
| Lifecycle | 13931 | 41991548 | 40861256 | 1137324 |
| CrossModality | 94268 | 41008428 | 18602872 | 1613592 |

Test durations are XML provenance, not request latency or a benchmark.
Available RAM is shared host memory, not device-free memory. Maximum RSS
comes from Linux child resource usage and does **not** include all native
GPU/device backing. Sampled minima are observations, not a guaranteed
minimum. No total per-model memory claim is derived from these columns.
Full pre/post GPU accounting and individual device `fdinfo` samples remain
in the row observation JSON files.

Observed learned results include:

- Text: `4` with stop and usage **25/2/27**; `COBALT` with stop and
  **21/4/25**, published in **3** ordered facade streaming chunks. The explicit
  one-token limit returns `4`, length, and one completion token.
- Vision: `Red`, ` Blue`, `Red, Blue, Green, Yellow`; removing the image
  yields `Orange`. Red/blue/order usage matches **91/2/93**,
  **99/2/101**, **311/8/319**, respectively; all responses are uncached.
- NPU embedding: publisher cosines **0.999281**, **0.999264**, **0.998272**,
  native maximum element error **0** in both residencies, with all dimension,
  normalization, order and slot-bound checks passing.
- Recognition: `Good day, streaming speech should remain clear when the
  listener interrupts.`, exactly matching the publisher transcript.
- Synthesis: **49920 frames / 2.08 s**, RMS **0.137407**, peak **0.580078**,
  **0** clipped samples in each residency. Independent native ASR returns
  `The library is open on Saturday.` and `The library is closed on Sunday.`
  exactly.

All original decoded-RGB image hashes pass:

| Publisher case | Observed RGB SHA256 |
| --- | --- |
| Short prompt, 384x384, seed 0 | `1fa3abfee384892e15236b6ae86ffd5294e32ec4cdf64476b9f1296c6b414d29` |
| Short prompt, default 1024x1024, seed 0 | `aa043ee4401796e7e114d6a17466880cb26484b23f560e51c22cbb2b9b43a667` |
| Long prompt, 1024x1024, seed 0 | `03fbf9e5f3c36b5bd36539de3e66d37b4c880fb619eb99141db032929eb100d9` |

Changed-seed and changed-prompt observations remain the distinct hashes
recorded in the stable-runtime report. The second residency and
unavailable-device recovery reproduce the original 384x384 oracle.
The fresh 384x384 PNG is byte-identical to the earlier qualified native
control, encoded PNG SHA256
`414e02469ab9c2db548ced2e880d17cdbdbc632bf20d76491614b357b26e2b29`.
The image-review consultation returns **PASS**: recognizable red fox in snow,
matching composition/detail, no blank, corrupt, tiled or channel-damaged
output. That visual check is supplementary to the numerical oracles.
Both control and fresh images are attached to the task as a reproducibility
comparison, not a before/after product change.

Private owner observations report text managed elastic backing peak
**20120084480 bytes**, speech **281927680 bytes**, and NPU fixed managed
backing **1252667392 bytes** at owner turns in each of two residencies.
These observations are separate from both RSS and device-free memory.
Fresh managed peaks for the other modalities are unavailable; the earlier
direct image diagnostic remains historical evidence, not a new measurement.

The Loom-enabled `./build.sh` passes, followed by the selected existing
regressions and `AllServices/LoomCrossModalityTests.*`: **333/333**.
Ordinary regression fixtures can use their owned local HTTP test servers;
the nine real-package qualification processes above have the stricter syscall
isolation.

The Loom-disabled build configures with native package discovery explicitly
disabled, runs `./build.sh` successfully and passes **273/273** selected
regressions. The static library has no undefined `arbiter_loom_*` references,
and the test executable has no Loom dynamic dependency. The temporary
discovery-disable cache flag is then removed. The primary build is left with
**Loom OFF / llama ON** and no held hardware locks.

This step adds a qualification report only. No product code, native adapter,
package, oracle or test changes are retained. All nine native tests and all
selected deterministic tests are unchanged; their existing assertion-failure
and restoration recipes remain in the linked modality/lifecycle reports.
No new test requires falsification or an exemption in this step.

The build/CI and installed-consumer matrix, including a full llama-disabled
server/test build, remains step 14. Final installation/API documentation and
presentation remain step 15. The existing installed C++17 evidence is not
claimed as a fresh installation test in this step.

Evidence: task attachment **4526**, `step13-evidence.tar.gz`, SHA256
`50c89b562cb410e514602147313abe428e62567cf28a5c0f71304f1bcf619c26`.
It contains scripts, complete stdout/stderr and XML, package and source
manifests, host/container and GPU/NPU inventory, row observations/summary,
generated PNG/PCM, visual review and both the initial failed attempt and
diagnostic passes. The tested runtime parent is commit `a00fb00`; this step
retains only this report in the repository.
