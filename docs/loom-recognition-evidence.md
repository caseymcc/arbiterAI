# Native Loom recognition: step 9 evidence

This is one intermediate step of task #1141. It adds complete-result speech
recognition through `ArbiterAI::transcribe`, using the existing request/response
API. Synthesis, image generation and complete cross-modality qualification remain
open. This document claims only the package/device/inputs actually exercised.
No upstream source, Bazel visibility, runtime scheduler or audio provider was
changed.

## Prepared selection and native boundary

| Item | Selection |
| --- | --- |
| Private adapter | 0.6.0, ABI 1; existing serialized session call, no new exports |
| Runtime source | `ROCm/hrx-system@0c6717c6e97a6c8a319599f48f15f7f888c1558f` |
| Source archive SHA256 | `491d35ed527399bbab8dff7942da65b4e0d93230994921540310f2da45da12ec` |
| Package library | `ROCm/hrx-loom-library@8966651c36f2895cd53ac904e32954f9213a4c55` |
| Model | `moonshine-ai/moonshine-streaming-tiny` |
| Weights/tokenizer origin | `moonshine-ai/moonshine-streaming-tiny@f8e9dfd8c562c257c151a907b7b7f2fe8ff8511a`, MIT |
| Prepared package | `/mm/task/feasibility/packages/moonshine`, `model.json` |
| Preset / service / variant / programs | `streaming` / `transcription` / `original` / `source` |
| Native device | `amdgpu://0`, Radeon 8060S, PCI `0000:f4:00.0`, gfx1151 |
| Context / concurrent / queued / resident / workers | 512 / 1 / 1 / 1 / 4 |
| Retained serialized input / managed backing | 4 MiB / 2048 MiB |
| File / source sample / decoder bounds | 2 MiB / 655360 mono 16 kHz samples / 512 tokens including EOS |

The source's four fixed request histories remain allocated according to its
package contract. The outer owner admits one native call at a time, with one
waiting command and one resident package. Context must equal the source's fixed
512-token decoder bound; it is not a user-adjustable decoder setting. Device
memory accounting covers managed backing, not total process/compiler/driver/host
or output memory. The retained-input limit covers queued/executing serialized
input, not copies retained by the caller, PCM conversion or all host allocations.

Setup uses the existing private source-pinned adapter, AMD Clang 22 runtime and
scoped Clang 24 parser; `setup.py` checks original source archive bytes and records
actual compiler versions, dependency lock, adapter source and binary hashes.
There is no upstream patch or new visibility exception. The adapter opens
`try_open_recognition`, writes copied F32 frames only against native input
credit, sends explicit EOF and consumes all source-ordered revisions. Successful
stream completion joins accepted CPU borrowers. The finalized document and exact
input clock are copied before stream close. The upstream semantic transcript
formatter is reused from its existing module; no HTTP claim, server, connection
or subprocess is created. A failure still drains accepted work before release.

Facade validation accepts only the prepared Moonshine v1 original/source
geometry and constraints, supported controls and bounded PCM/WAV bytes. A small
RIFF decoder validates exact container/chunk lengths, padding, one fmt/data pair,
PCM16 format, mono 16 kHz, block alignment and byte rate. Native code converts
signed little-endian samples to F32 by dividing by 32768, exactly as the publisher
reference. No resampling or arbitrary optional codec support is claimed.

A completed facade result carries text, configured model, provider and actual
input duration. It carries no detected language, timed segments or word
alignment; these stay empty. Provider failure clears text and sets duration -1.
The zero local default cost is not a measured native timing or usage value;
explicit facade audio pricing may produce an estimate. Final result publication
waits for successful native collection, including when callbacks have already
seen a final record. Duplicate/malformed/missing output, terminal error and gate
cancellation remain failures. Provider-level admission checks the compute gate
before validation/load as well as using controller/owner gate epochs. Already
submitted compiler/device segments are nonpreemptible and must drain.

## Setup and references

The pinned library `OVERVIEW.md`, `model.json`, asset lock and
`test/reference.json` were read before acquisition. Setup-only fetch:

```sh
PYTHONPATH=/mm/task/feasibility/system-library-pin/loom/py \
  /mm/task/feasibility/fetch-venv/bin/python -m loom.model.fetch_main \
  /mm/task/feasibility/library/model/moonshine-ai/moonshine-streaming-tiny/model.json \
  --preset=streaming --output=/mm/task/feasibility/packages/moonshine
```

All 19 files were prepared with the publisher's locked closure. No credentials,
publisher gate acceptance or voice acquisition were needed for this row. The
reference recording is the publisher's `short.pcm`, 122880 bytes / 61440 samples /
3.84 seconds, SHA256
`b5a7d7126852baf291d9d913efc49198dfe4f9b971dcd0c926d6c369a7b8279e`.
The weights SHA256 is
`0ab3443dabd95a4afb35f0a26155428c03b7c3c450fa6923ffdac4510ba3d040`;
the tokenizer SHA256 is
`28bbc54a47dfa33673affa26010f23ac452685b18c76e81451d9b3ea25a54d54`.
The reference JSON preserves the independent oracle and audio-generation
provenance: Alba MacKenna — Casual voice, CC-BY-4.0, Pocket TTS reference. This
work uses the publisher's existing recording, and bundles neither recording,
weights nor voices. Asset/card/program hashes are retained in task evidence.

Tolerance is **exact whole transcript equality**, including punctuation:

> Good day, streaming speech should remain clear when the listener interrupts.

This is a reference correctness check, not an accuracy or performance benchmark.
Both raw PCM and a WAV wrapping the identical samples must match. The shared
qualification additionally exercises a 321-sample tail (duration exactly
321/16000, with no clock padding), the exact 655360-sample maximum, two
residencies, repeated calls, language and
duration rejection followed by replay, unavailable GPU selection followed by
recovery, actual unload and removed reports. Empty output is permitted for a
short silence input; it cannot satisfy the spoken reference test.

## Worker and memory observations

On 2026-12-23, `mm run --lock picard` read actual host OS/kernel/driver metadata,
separately from container `/etc/os-release`. Host: Ubuntu 26.04.1 LTS, kernel
`7.0.0-48-generic`, AMDGPU srcversion `2D617CF7524C5869599930A`.
XDNA srcversion `164AA59DE545F6F8216470A` was recorded independently (no version
attribute); no new NPU readiness claim comes from recognition GPU execution.
Container: Ubuntu 24.04.5 LTS. Host initial MemAvailable was 110692892 KiB
(113349521408 bytes); this is a snapshot, not a reservation.

The checksum-pinned native `amdf-info --device=amdgpu --activate` diagnostic
successfully activated the Radeon endpoint, reporting a device-accessible system
pool capacity 130152456192 bytes. This is capacity, not measured free native
memory; free device memory remains explicitly unavailable. A separate serialized
native session measurement executed the reference and completely released it:
managed backing was available, elastic, observed peak **218165248 bytes** at owner
turns. This excludes total process/driver/compiler memory and is not a whole
workload peak guarantee. Final suite-start `/proc/meminfo` is also retained.

The worker returned empty version/release metadata. `gpu` was held for each
native job; `picard` was held for actual-host inspection. `builder` and `mem_gb`
are unmanaged on this host and explicitly reported so by `mm run`. No deployment
was stopped or evicted. There are no throughput/latency claims.

## Deterministic and installed checks

`LoomRecognitionTests` uses owned prepared-card fixtures with configuration sync
disabled and an injected backend, without learned weights. It checks exact PCM
and WAV byte translation, metadata, committed result publication, invalid
controls, malformed container/geometry/length, exact 655360-sample admission,
overflow rejection, prepared package/variant/device/context failures and direct
gate precedence. These tests do not establish native decoding/model quality;
that comes from the opt-in learned-reference and installed-consumer checks.

The native and installed checks deny `socket`, `connect`, `execve` and `execveat`
before native host creation, with prepared assets and config sync disabled. A
missing explicitly requested asset fails instead of skipping. The separately
installed GCC C++17 `installed_loom_recognition` links only the exported
`arbiterAI::arbiterai` target and public headers. Compile commands are retained
and checked for `-std=c++17` and absence of adapter/upstream include requirements.
No Python model execution, `loom-serve`, HTTP or inference subprocess is used.

Reproduction (full path expansions and logs: task evidence `verify.sh`):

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
./build/linux_x64_debug/arbiterai_tests --gtest_filter='LoomRecognitionTests.*'
ARBITERAI_LOOM_RECOGNITION_PACKAGE=/mm/task/feasibility/packages/moonshine \
ARBITERAI_LOOM_RECOGNITION_REFERENCE=/mm/task/feasibility/library/model/moonshine-ai/moonshine-streaming-tiny/test/reference.json \
mm run --lock gpu --lock mem_gb:4 -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_also_run_disabled_tests --gtest_filter='LoomNativeRecognitionQualification.*'
```

The final verification record below distinguishes full enabled/disabled builds
from the separately built llama-OFF core. Full llama-OFF server/test coupling is
still step 14 and is not claimed by a successful installed core consumer.

## Observed failures and exact restoration

All four deterministic tests also failed against the prior `NotImplemented`
behavior before implementation: a compiling test-first run, one selected test
at a time and the containing suite (all four failed). The final narrow mutations
below each compiled and reached the named assertion. The native/installed
mutation exercised real AMDGPU inference. The initial standalone helper missing
its public telemetry include produced a compilation error, was corrected, and
is **excluded** from falsification evidence. No build/import/fixture failure is
counted as a test failure.

The complete automation and exact source edits, line numbers, single/suite
commands, measured collateral, stdout/stderr and byte snapshots are retained in
`falsify.py` and `falsification/results.json`. After each mutation the original
provider bytes were restored (SHA256
`08fec9477a0a1fe0743ade73597fb84810600a5fc7112d2caddaf9140051a3b4`).
The final working/staged diff is checked against those snapshots. All six new
checks are runtime checks; none needs a non-falsifiable-test exemption.

```text
test: LoomRecognitionTests.MapsPcmAndWavToOwnedNativeInputAndFinalTranscript
break: src/arbiterAI/providers/loom.cpp:555, insert `std::reverse(input.begin()+4, input.end());` after appending PCM bytes.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomRecognitionTests.MapsPcmAndWavToOwnedNativeInputAndFinalTranscript
failed with: native transport was "ASR1\x7F\xFF\0\0\x80\0", expected "ASR1\0\x80\0\0\xFF\x7F".
also failed: none (measured with --gtest_filter=LoomRecognitionTests.*).
```

```text
test: LoomRecognitionTests.RejectsUnsupportedControlsAudioAndPackageBeforeAdmission
break: src/arbiterAI/providers/loom.cpp:521, `(request.language && *request.language != "en")` -> `(false && request.language && *request.language != "en")`.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomRecognitionTests.RejectsUnsupportedControlsAudioAndPackageBeforeAdmission
failed with: French request returned Success(0), expected InvalidRequest(6); diagnostic empty=true, expected false; admitted calls1/loaded report present, expected0/empty.
also failed: none (measured with --gtest_filter=LoomRecognitionTests.*).
```

```text
test: LoomRecognitionTests.PublishesOnlyValidatedSuccessfullyRetiredResult
break: src/arbiterAI/providers/loom.cpp:580, insert `if(complete) response=parsed;` before checking the terminal native result.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomRecognitionTests.PublishesOnlyValidatedSuccessfullyRetiredResult
failed with: duplicate and terminal-failure cases exposed text="Hello." (empty=false, expected true), duration0.0001875, expected-1.
also failed: none (measured with --gtest_filter=LoomRecognitionTests.*).
```

```text
test: LoomRecognitionTests.DirectGateRejectsAndDurationBoundaryIsExact
break: src/arbiterAI/providers/loom.cpp:516, `if(ComputeGate::instance().isClosed())` -> `if(false && ComputeGate::instance().isClosed())` in transcribe only.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomRecognitionTests.DirectGateRejectsAndDurationBoundaryIsExact
failed with: closed-gate direct request returned InvalidRequest(6), expected ServerOverloaded(15). The intentionally empty recording establishes gate precedence before validation/load.
also failed: none (measured with --gtest_filter=LoomRecognitionTests.*).
```

```text
test: LoomNativeRecognitionQualification.DISABLED_PreparedFacadeRecognition
break: src/arbiterAI/providers/loom.cpp:555, insert `std::reverse(input.begin()+4, input.end());` after appending PCM bytes.
command: ARBITERAI_LOOM_RECOGNITION_PACKAGE=/mm/task/feasibility/packages/moonshine ARBITERAI_LOOM_RECOGNITION_REFERENCE=/mm/task/feasibility/library/model/moonshine-ai/moonshine-streaming-tiny/test/reference.json mm run --lock gpu --lock mem_gb:4 -- ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests --gtest_filter=LoomNativeRecognitionQualification.DISABLED_PreparedFacadeRecognition
failed with: assertion expected no exception; reference checker threw "reference transcript mismatch: expected 'Good day, streaming speech should remain clear when the listener interrupts.', got ''" (native success and real duration3.84; output text empty).
also failed: none (all six LoomNative*Qualification.* suites ran with all required env assets; the other five passed).
```

```text
test: installed_loom_recognition (standalone C++17 consumer)
break: src/arbiterAI/providers/loom.cpp:555, insert `std::reverse(input.begin()+4, input.end());`, install the mutated enabled library and rebuild the consumer.
command: mm run --lock gpu --lock mem_gb:4 -- /mm/task/step9-installed-consumer/installed_loom_recognition /mm/task/feasibility/packages/moonshine /mm/task/feasibility/library/model/moonshine-ai/moonshine-streaming-tiny/test/reference.json
failed with: exit6; reference transcript expected 'Good day, streaming speech should remain clear when the listener interrupts.', got ''.
also failed: none (the complete installed suite ran: host, four ABI checks, native lifecycle, text, vision and embedding passed; only recognition failed).
```

## Final restored verification

Observed after the mutations were removed:

| Check | Result |
| --- | --- |
| Full `./build.sh`, Loom ON / llama ON | Passed |
| Selected enabled configuration/facade/owner/provider/runtime/audio regressions | 310/310 passed, no skips |
| Explicit opt-in native owner/lifecycle/text/vision/embedding/recognition suites | 6/6 passed, no skips |
| Installed GCC C++17, llama ON: host + four ABI checks + lifecycle/text/vision/embedding/recognition | Passed |
| Separately built Loom ON / llama OFF core and the same installed C++17 suite | Passed |
| Full `./build.sh`, Loom OFF / llama ON, Loom discovery disabled | Passed |
| Selected disabled regressions, including existing Sherpa transcription checks | 273/273 passed, no skips |
| Disabled archive undefined symbols | No native Loom ABI references |
| Installed compile commands | C++17, no adapter/upstream header or compiler flags |
| Native SDK source provenance and mutation working/staged snapshots | Exact match |

The ordinary deterministic test run leaves the six opt-in native tests disabled;
the separate explicit native run actually executes all six. Recognition matched
the exact publisher transcript in PCM and WAV through the facade and both
installed consumers. The real 655360-sample maximum and 321-sample tail both
retained exact durations, with rejection/replay, repeated residency,
unavailable-device recovery and retirement passing. Complete all-modality
qualification remains step 13; full llama-OFF server/test-target build coverage
remains step 14.

The final private DSO SHA256 is
`bbdca23f7aa5d3d4eb378d7878008f222603042d99c44ac1f1fee58c7dde2861`.
The task evidence archive `step9-recognition-evidence.tar.gz` retains the complete
commands/logs, environment and permissions, prepared card/options/asset hashes,
publisher reference recording/provenance, native backing measurement, SDK
provenance, compile commands and falsification/restoration records. It contains
no weights or acquired voices. Final default build is Loom OFF; no native locks
are retained, deployment evictions were not performed, and step 10 is next.
