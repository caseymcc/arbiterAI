# Native Pocket TTS facade qualification (step 10)

Measured on localworker-native on 2026-12-28. This completes only step 10 of
#1141; image generation, cross-modality hardening, full matrix qualification,
final CI/build coverage and complete documentation remain open. Loom stays OFF
by default. No inference service, subprocess, Python model execution, cloud
credential or inference-time download is used.

## Native boundary and prepared assets

Private adapter **0.7.0**, ABI **1**. The pinned source pair is unchanged:

- hrx-system `0c6717c6e97a6c8a319599f48f15f7f888c1558f`, archive SHA256
  `491d35ed527399bbab8dff7942da65b4e0d93230994921540310f2da45da12ec`.
- hrx-loom-library `8966651c36f2895cd53ac904e32954f9213a4c55`, archive SHA256
  `200aee85f81c4bb85098d47297ccb5aa470dff1c1311208773968792b73a9aca`.

The source overlay adds speech request/stream/PCM encoder calls to the same
private C ABI session path. There is no upstream source/visibility patch or new
runtime fork. Existing setup reproduces the adapter with AMDClang 22 for the
runtime and the scoped Clang 24 C++ parser. Exact compiler identities,
dependency lock, adapter source hashes and resulting DSO hash are in the
installed provenance manifest and evidence archive.

The local prepared Pocket TTS installation became available after the earlier
[setup blocker](loom-synthesis-prerequisite.md). All five selected asset sizes
and hashes were checked against its pinned lock; all 34 prepared source programs
match the pinned library package. No new acquisition or terms acceptance was
performed in this run. The online dry-run planner still reports
`action_required/reason=gate/account=null`; prepared inference needs no publisher
connection. Setup-only acquisition may require publisher-approved access.

Selection: `kyutai/pocket-tts`, preset `streaming`, service `speech` version 2,
variant `english-three-voices`, programs `source`, `amdgpu://0`. Prepared card
SHA256 `c397682f789d4352d6d8d10592a9f89456c5c733ab46b5079297286373d309fa`;
prepared selected-assets lock SHA256
`0691d528bd003515450116fdf8dc287b2eeb76edd9752888c726ca66195cb808`.
These differ from the full publisher card/lock recorded in the historical
blocker because the prepared installation contains only the selected variant.

| Asset | Bytes | SHA256 |
| --- | ---: | --- |
| English BF16 checkpoint | 219029196 | `7767ce79b1b8db523d867e70855a00627aacfe44aaa5c1fd7ebe135fba71fff9` |
| English tokenizer | 245020 | `f498428e1eafee50492f7be13dc9bfafcfc12e508cd0eb1b01c92ecd5d8c6687` |
| Alba casual reference | 958542 | `46264e83cb99115c3d210260e029117566d9c64f20266d10daa78107759ede3e` |
| Marius Selfie reference | 480044 | `076968c3122520f3412eb7090e8c1c3f75fe57be1e24a2f96465583d84c71e16` |
| Anna VCTK reference | 804630 | `0a6de25cf12bf1540beb85979f306a92be81fecc051c547c5395e7e5237a3856` |

Origin revisions: checkpoint `7f364c05d1be3faf2b234cdbe4cbb68a026d4218`,
tokenizer `00eac05ed3d16bdc3f6b5d598874019c34a89214`, voices
`323332d33f997de8394f24a193e1a76df720e01a`. Preserve checkpoint CC-BY-4.0,
Alba MacKenna/Anna CC-BY-4.0 and Marius CC0 attribution/provenance. Jean is
absent; no noncommercial fourth voice is acquired or admitted. Only Alba is
qualified through this facade; Marius/Anna remain unadvertised and rejected.

## Translation and ownership

`Loom::synthesizeSpeech` validates the prepared package/card/selection, UTF-8,
explicit Alba voice, speed exactly 1 and WAV/PCM format before loading. Default
facade voice `alloy` fails explicitly, without substitution. Default output is
WAV. Explicit `pcm` is signed PCM16LE at 24000 Hz mono; WAV declares exactly the
same geometry. Empty/NUL/invalid UTF-8, more than 16384 text bytes, other voices,
other formats/speeds (including NaN), mismatched model/provider and nonempty
credentials fail. The source tokenizer/chunking owns the further 4096-token
input and 50-token chunk constraints; no homegrown tokenization is substituted.
The existing speech API exposes neither seed nor instructions: native seed 0,
empty instructions. Unknown usage is not invented; no new usage field is added.

Bounds are explicit: context 512; concurrency/queue/residency 1/1/1; four host
workers; 8 MiB retained input/output allowance; 2048 MiB managed elastic device
allowance. The native deployment overrides request/batch capacity to 1,
rotary capacity 4096, chunk tokens 50, input tokens 4096, threads 4, voice slots
3, voice frame capacity 192 and reference audio capacity 16 MiB. Contexts other
than 512 reject. These source settings are serialized into the native deployment
rather than inheriting the preset's four request rows.

An owned native request moves into `try_open_speech`. Every retired F32LE block
is encoded by upstream's finite/saturating PCM16 encoder, copied through a
bounded callback and consumed before the next block. Playback offsets must be
contiguous, blocks at most 1920 frames. The complete audio buffer is bounded to
the smaller of 120 seconds and `host_memory_mb * 1048576 - 44` bytes. A final
successful native receipt must report the exact accumulated frame clock before
any `SpeechResponse` is published. Late failures, malformed blocks/receipts,
overflow and callback failures leave the response empty. Native completion and
close join the encoder/source-release borrowers. A failed/cancelled callback
drains accepted work, then the existing owner retires its session. Gate epochs
are sampled between owner turns; already submitted noninterruptible device
segments drain at safe collection points. Unload removes reports only after
real retirement. No generic runtime or scheduler redesign is introduced.

Allowances do not represent total process/compiler/driver/caller memory. Input
and complete-result audio are independently bounded; caller copies, vector
capacity and WAV assembly can consume additional host allocations. Unknown
whole-device free memory and whole-process peak stay unavailable.

## Independent references and tolerances

The publisher streaming preset supplies “The library is open on Saturday.”
The second fixed input, “The library is closed on Sunday.”, changes the meaning
and must produce distinct PCM. The shared native/installed qualification:

- Independently decodes the declared RIFF/WAVE PCM16 fields and exact data size.
- Checks the publisher sentence's duration in [1,8] seconds, normalized RMS in
  [0.01,0.4], peak at least 0.05 and fewer than 1% clipped samples. These broad
  acoustic bounds reject silence, broken scaling and sustained clipping.
- Requires bit-identical default-WAV/explicit-PCM and seed-zero replay across
  two full unload/reload residencies, for both sentences.
- Sequentially unloads speech and runs prepared native Moonshine on each output,
  using a test-only linear 24kHz-to-16kHz resampling step. Case/punctuation are
  normalized; word sequence must match exactly (zero word substitutions,
  insertions or deletions). This checks intelligibility against independent
  semantic references, rather than nonempty audio or TTS-owned metadata.
- Checks unsupported controls, native input/chunk limits, unavailable device
  failure, report removal and exact recovery/replay afterward.

Initial and final measured acoustic/reference results:

| Input | Frames / duration | RMS / peak | Clipped | Independent native ASR |
| --- | --- | --- | ---: | --- |
| Publisher sentence | 49920 / 2.08s | 0.1374074356 / 0.580078125 | 0 | The library is open on Saturday. |
| Changed sentence | 49920 / 2.08s | 0.1221821667 / 0.5693969727 | 0 | The library is closed on Sunday. |

PCM SHA256: publisher
`41d8d4ad4ff5f8ec3aa65317e101efa6551097a715967356c38166b7ef85377d`;
changed `f11827bc7b72e40f21ab7ca0106606abb4f8ef977293912445009dd170abd426`.
The executable checks replay equality, not a promised portable bitwise oracle
for other drivers/packages. This is an English stock-voice intelligibility and
acoustic qualification; it does not establish general perceptual quality or
speaker similarity, other voices/languages/speeds or performance.

## Host and execution

Actual host metadata was read through `mm run --lock picard`, separately from
container metadata. Host Ubuntu 26.04.1 LTS; kernel
`7.0.0-48-generic #48-Ubuntu SMP PREEMPT_DYNAMIC Wed Dec 2 13:12:37 UTC 2026`,
x86_64. AMDGPU module srcversion `2D617CF7524C5869599930A`; AMD XDNA
`164AA59DE545F6F8216470A`. Container Ubuntu 24.04.5 LTS. The source-pinned
libamdf/HAL runtime validates the actual AMDGPU target; this speech check does
not establish NPU readiness.

Before speech execution, `/proc/meminfo` reported total 127102008 KiB, available
31111856 KiB. Kernel AMDGPU sysfs reported VRAM total 2147483648 B, used
2095239168 B; GTT total 130152456192 B, used 51226820608 B. These are host
accounting observations, not a Loom free-allocation guarantee. The opt-in test
also measures actual managed elastic backing in a separately retired speech
residency: **281927680 bytes**. This is an actual pool observation, not an
estimate of total memory; the native log retains the exact measurement.

Every native job holds `gpu`, including sequential quality ASR. `picard` holds
actual-host inspection. `builder` and `mem_gb` are unmanaged on this worker and
`mm run` reports this explicitly. No deployment is stopped or evicted. Native
checks deny `socket`, `connect`, `execve`, `execveat` before initialization, use
owned temporary config fixtures with sync disabled, and require local assets.
Missing requested assets/devices fail rather than skip.

## Commands and validation

Setup/build flags, environment and complete logs are retained under
`$MM_TASK_DIR/step10-evidence`, with replay drivers in the evidence attachment.
Run inside the supplied project container:

```sh
mm run --lock builder -- python3 native/loom/setup.py \
  --work-dir /mm/task/feasibility/adapter-setup --prefix /mm/task/loom-prefix \
  --system-archive /mm/task/feasibility/system-library-pin.tar.gz \
  --source-dir /mm/task/feasibility/system-library-pin \
  --build-dir /mm/task/feasibility/system-library-pin-clang-build \
  --dependency-cache /mm/task/feasibility/system-library-pin-build/_deps
cmake -S . -B build/linux_x64_debug -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR=/mm/task/loom-prefix/lib/cmake/ArbiterLoomNative \
  -DVCPKG_MANIFEST_INSTALL=OFF
mm run --lock builder -- ./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='LoomSynthesisTests.*'
export ARBITERAI_LOOM_SYNTHESIS_PACKAGE=/mm/task/feasibility/packages/pocket-tts
export ARBITERAI_LOOM_RECOGNITION_PACKAGE=/mm/task/feasibility/packages/moonshine
mm run --lock gpu --lock mem_gb:4 -- \
  ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNativeSynthesisQualification.*'
```

The installed consumer is `tests/installedLoom/synthesis.cpp`, shares the same
reference checks and compiles with GCC `-std=c++17 -Wall -Wextra -Werror`, linking
only `arbiterAI::arbiterai` with public ArbiterAI headers. The private SDK is
copied to a relocated prefix before consumer configuration. No source/runtime
headers or newer toolchain requirements leak into that consumer.

Final checks passed on the restored implementation:

| Check | Result |
| --- | --- |
| Loom ON / llama ON full application build and selected existing regressions | 314/314 passed |
| All explicitly requested native fixtures (owner/lifecycle/text/vision/embeddings/recognition/synthesis) | 7/7 passed, no skips |
| Installed/relocated GCC C++17: host + four ABI checks + real lifecycle/text/vision/embeddings/recognition/synthesis, llama ON | Passed |
| Loom ON / llama OFF core build and same complete installed C++17 suite | Passed |
| Loom OFF full application build and selected regressions, with native discovery disabled | 273/273 passed |
| Disabled archive references | No `arbiter_loom_` undefined symbols |
| SDK source provenance, mutation restoration and installed public compile boundaries | Exact hashes/flags verified |

Full llama-OFF server/test-target decoupling remains step 14, as in the earlier
steps; the llama-OFF result here is the core and installed public consumers.
The final default application build is Loom OFF. All six new runtime checks
have observed-failure records below. No inference/host lock remains held.

A final documentation-only update describes the `PCM1` transport in the private
C header. Setup refreshed the installed header/provenance; the resulting DSO
was checked byte-for-byte against the binary used for the native and installed
qualifications, so no functional change followed those results. Native source
and installed source hashes were rechecked afterward.


## Deterministic falsification

Every mutation below compiled, then ran the named test alone and the containing
`LoomSynthesisTests.*` suite before exact restoration. Commands select the test
with `./build/linux_x64_debug/arbiterai_tests --gtest_filter=TEST`; substitute the
full `test` name below. The complete original tests also failed test-first
against the prior `NotImplemented` synthesis stub. Raw final-source logs and
replay driver are retained; exploratory mutations are not counted as evidence.

```text
test:        LoomSynthesisTests.MapsStockVoiceAndOrderedPcmToDeclaredWavOrPcm
break:       src/arbiterAI/providers/loom.cpp:662, default responseFormat value_or("wav") -> value_or("pcm")
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomSynthesisTests.MapsStockVoiceAndOrderedPcmToDeclaredWavOrPcm
failed with: response.format expected "wav", got "pcm" (the assertion stops before decoding/indexing)
also failed: none (ran LoomSynthesisTests.* with the same mutation)

test:        LoomSynthesisTests.RejectsDefaultVoiceUnsupportedControlsAndUnqualifiedCards
break:       src/arbiterAI/providers/loom.cpp:594, (request.speed && *request.speed != 1) -> (false && request.speed && *request.speed != 1)
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomSynthesisTests.RejectsDefaultVoiceUnsupportedControlsAndUnqualifiedCards
failed with: speed1.1 and NaN expected InvalidRequest(6), got Success(0); backend calls expected0, got2; residency unexpectedly loaded
also failed: none (ran LoomSynthesisTests.* with the same mutation)

test:        LoomSynthesisTests.PublishesOnlyBoundedOrderedSuccessfullyRetiredAudio
break:       src/arbiterAI/providers/loom.cpp:645, if(position != pcm.size()/2) -> if(false && position != pcm.size()/2)
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomSynthesisTests.PublishesOnlyBoundedOrderedSuccessfullyRetiredAudio
failed with: playback-position2 after3 frames expected non-success and empty response; got Success(0) with audio and format
also failed: none (ran LoomSynthesisTests.* with the same mutation)

test:        LoomSynthesisTests.DirectGateAndInputAllowanceRejectBeforeNativeAdmission
break:       src/arbiterAI/providers/loom.cpp:593, input.size() > 16384 -> input.size() > 16385
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomSynthesisTests.DirectGateAndInputAllowanceRejectBeforeNativeAdmission
failed with: 16385-byte text expected InvalidRequest(6), got Success(0); backend calls expected1, got2
also failed: LoomSynthesisTests.RejectsDefaultVoiceUnsupportedControlsAndUnqualifiedCards (its same 16385-byte input case; measured in LoomSynthesisTests.*)

test:        LoomSynthesisTests.DirectGateAndInputAllowanceRejectBeforeNativeAdmission (additional gate mutation)
break:       src/arbiterAI/providers/loom.cpp:589, synthesis entry guard if(ComputeGate::instance().isClosed()) -> if(false && ComputeGate::instance().isClosed())
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomSynthesisTests.DirectGateAndInputAllowanceRejectBeforeNativeAdmission
failed with: closed gate plus empty input expected ServerOverloaded(15), got InvalidRequest(6)
also failed: none (ran LoomSynthesisTests.* with the same mutation)
```

The bound/order test additionally covers missing/duplicate/incomplete receipts,
odd/oversized PCM blocks, frame/rate mismatches, late terminal failure and output
allowance overflow. The mapping test checks actual sample bytes, not only
WAV/PCM self-consistency. Deterministic fake backends exercise translations and
owner/error paths without learned weights; they do not establish native waveform
quality. The isolated native and installed checks provide that separate evidence.

## Native and installed falsification

The following compiling mutation preserves waveform size, block order, format,
request admission, genuine learned GPU execution and retirement. It replaces
only the copied PCM payload with silence, so the quality assertion must detect
it. It is not an unconditional throw or a fixture/build failure.

```text
test:        LoomNativeSynthesisQualification.DISABLED_PreparedFacadeSynthesis
break:       src/arbiterAI/providers/loom.cpp:649, pcm.insert(pcm.end(), bytes.begin()+12, bytes.end()) -> pcm.insert(pcm.end(), bytes.size()-12, 0)
command:     source /mm/task/step10-env.sh; mm run --lock gpu --lock mem_gb:4 -- ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests --gtest_filter=LoomNativeSynthesisQualification.DISABLED_PreparedFacadeSynthesis
failed with: genuine native inference returned 49920 frames/2.08s; copied PCM RMS=0, peak=0; shared reference checker threw "stock-voice acoustic reference tolerance failed"
also failed: none (ran LoomNative*Qualification.* with all required environment variables from step10-env.sh; all other six native fixtures passed)

test:        installed_loom_synthesis (standalone installed GCC C++17 consumer)
break:       same loom.cpp:649 payload-copy mutation; rebuilt/installed actual static ArbiterAI library and relinked installed consumers
command:     source /mm/task/step10-env.sh; mm run --lock gpu --lock mem_gb:4 -- /mm/task/step10-installed-consumer/installed_loom_synthesis "$ARBITERAI_LOOM_SYNTHESIS_PACKAGE" "$ARBITERAI_LOOM_RECOGNITION_PACKAGE"
failed with: exit6, "Synthesis qualification failed: stock-voice acoustic reference tolerance failed", frames49920/2.08s/RMS0/peak0
also failed: none (ran step10-consumer-suite.sh with the mutated installed library: host smoke, four ABI checks, real NPU lifecycle, text, vision, embeddings and recognition all passed; synthesis alone exited6)
```

Exact source restoration was checked by SHA256, followed by rebuilding and
reinstalling/relinking the original implementation. All six new runtime checks
(four deterministic Google Tests, one native Google Test and one installed
consumer) have assertion/exit evidence; none needs a falsification exemption.
The existing identity/ABI tests and dependency probe are unchanged.

Restored `loom.cpp` SHA256:
`188a3d60b578471cfa5f4026a196971ce9e15bc000f18169f93beade450f2b45`.
The installed adapter DSO SHA256 is
`3b0b8f1da95846b31996bcefb171ec692843d59f950f7c1972ea7ea0368d7c41`.
