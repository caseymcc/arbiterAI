# Native Loom NPU embeddings (step 8)

Intermediate evidence for task 1141, on 2026-12-23. This step adds embeddings;
recognition, synthesis, image generation and final all-row qualification remain
open. It does not complete the feature or establish GPU/NPU interchangeability.

## Behavior

`Loom::getEmbeddings` resolves the configured prepared embedding service, checks
its qualified contract, and calls the existing bounded native owner/finite-call
path. It preserves string-array order and returned indices. The new trailing
`EmbeddingRequest::dimensions` is optional: absent means 1024, supplied means
1–1024. The facade rejects explicit dimension overrides for other providers
rather than silently ignoring them. No other provider behavior is expanded.

The qualified card must identify `Qwen/Qwen3-Embedding-0.6B`, embedding service
v1, variant `bfp16ebs8`, 1–1024 normalized prefix dimensions, and the fixed
128-slot/16-sequence/eight-slot-alignment contract. Context must equal 128;
a lower value cannot silently pretend to shrink this fixed source composition.
The native source tokenizes UTF-8 text with publisher EOS, validates each
sequence's 1–128 tokens and rejects cohorts whose rounded slot sum exceeds 128.
The provider rejects empty arrays and more than 16 sequences before native load.
There is no implicit split, truncation, instruction insertion or inference-time
acquisition. Callers supply their intended retrieval instructions themselves.

Only a successfully collected finite call publishes the response. Malformed
model/row/index/dimension/finite-value/L2-normalization/usage output, missing or
multiple final callbacks, and native failures after output remain failures.
No partial rows or guessed usage escape: failed provider calls clear data and
mark prompt/completion/total tokens `-1`. Successful embeddings have native
prompt/total usage and zero completion tokens. Normalization is checked to
2e-6 absolute norm error; the provider does not normalize or repair output.

The existing owner retains serialized input, callbacks and result storage until
native retirement. Direct provider admission checks the gate; the facade keeps
its wait-for-compute convention. Queues, device advancement, cancellation,
unload, shutdown and reporting use the existing controller; no llama scheduler,
GGUF fit, projector, subprocess, socket or Python execution is introduced.
Device work already submitted may be noninterruptible; cancellation withdraws
interest and drains at safe owner turns.

## Pins, assets and environment

The adapter is unchanged **0.5.0 / private ABI 1**. System revision
`0c6717c6e97a6c8a319599f48f15f7f888c1558f`, source archive SHA256
`491d35ed527399bbab8dff7942da65b4e0d93230994921540310f2da45da12ec`,
library revision `8966651c36f2895cd53ac904e32954f9213a4c55`. AMD Clang 22
runtime and scoped Clang 24 CXX parser remain unchanged. The installed
provenance was refreshed for documentation changes; no new native export,
source/visibility patch or compiler requirement was added. Setup instructions
and redistribution obligations remain in `native/loom/README.md`.
The unchanged native DSO SHA256 is
`373e1e4864f2a3d11e51f82c3fbe532effd575040b3df0dcf5053d26f7cf9d80`.

Prepared selection: `/mm/task/feasibility/packages/qwen3-embedding/model.json`,
`embedding` preset / `embed` service / `bfp16ebs8` variant / `source` programs /
`xdna://0?columns=8`. Publisher checkpoint revision
`97b0c614be4d77ee51c0cef4e5f07c00f9eb65b3`, Apache-2.0. Assets were acquired
in step 1; this run reuses them and performs no acquisition or publisher access.
The SHA256 checks in the attached evidence cover:

| Asset | SHA256 |
| --- | --- |
| Prepared card | `e7013528270181d5e6b4362c0cee64aabd0f301712f0c17f0b347100a03bd278` |
| Acquisition lock | `db6a1e62bd8e54fcb741ba98b634a40b32c79afe41da6df7a34d7543ea88bd0c` |
| Tokenizer | `def76fb086971c7867b829c23a26261e38d9d74e02139253b38aeb9df8b4b50a` |
| Original BF16 checkpoint | `0437e45c94563b09e13cb7a64478fc406947a93cb34a7e05870fc8dcd48e23fd` |
| Publisher reference JSON | `e55fce5a5c69f6f530d83f93e4d8d02cb10637c8bd4213aea7fca2afb2610897` |
| Independent publisher F32 data | `1aad091167fdfd25115c82e295ded9ea25cdceb8ef6da772f3e414ce6844e3a6` |
| Step1 native response JSON | `4d715070c97a2c2b918ecb2b58fb7266d253ba51f7a6118437a34c98a6f9ca46` |

Host OS was captured in step 7 earlier the same day: Ubuntu 26.04.1,
kernel `7.0.0-48-generic`. This run rechecked the shared host kernel and kernel
module source versions: AMDGPU `2D617CF7524C5869599930A`, AMD XDNA
`164AA59DE545F6F8216470A`. The XDNA module has no `version` attribute.
Container userspace is separately Ubuntu 24.04.5. Driver/device permissions and
native eight-column activation are as established in steps1/4/5 and exercised
again here. GPU results do not establish NPU readiness; the embedding execution
is an actual independent XDNA path.

Context 128, native/owner concurrency 1, queue 1, residency 1, workers 4, retained
serialized host-input allowance 2048MiB, device managed-backing stop threshold
2048MiB. Initial pre-inference system `MemAvailable` was 112180789248 bytes;
the final locked qualification captured 113571823616 bytes.
The native system/device-accessible pool capacity recorded by activation is
130152456192 bytes, a capacity rather than free memory. Free native-device
memory remains unavailable. Fixed managed backing observations are taken at
owner turns; they can overshoot a threshold and are not a hard allocation or
total-process-memory guarantee. The existing native owner qualification
measures actual managed peak separately from the facade's unavailable memory
report. The final owner fixture observed 1252667392 bytes of fixed managed
backing at owner turns in each of its two residencies. No running deployment
was stopped or evicted. Each accelerator job
held `gpu`; `builder` and `mem_gb` are not managed on this worker (version/release
reported as `{}`). No lock was bypassed.

## Reference checks

`tests/loomEmbeddingQualification.h` runs through the facade from both Google
Test and a separately installed GCC C++17 consumer linking only
`arbiterAI::arbiterai`. It disables configuration sync and denies
`socket`, `connect`, `execve`, `execveat` before native host creation. Missing
assets/devices fail rather than skip. The reference JSON and F32 data are
pinned library fixtures; the step 1 native response is also retained in the
task evidence (no weights).

Two sequential residencies each verify:

- All 3 × 1024 native reference elements, indices and 23-token usage.
- Independent F32 publisher cosine threshold 0.995 and unit norm tolerance 2e-6.
- Exact native-reference maximum error observed 0 for all 3 rows; publisher
  cosines 0.999281, 0.999264, 0.998272.
- Reversed rows at dimensions 1, 64, 256, 1024 with independently normalized full
  vector prefixes (2e-6 element tolerance) and 15-token usage.
- A single string matches its corresponding batched row and 8-token usage.
- Sixteen two-token strings fill 128 aligned slots and preserve all 16 row
  identities (32 actual tokens); 17 sequences are rejected.
- A 127-`x` text sequence plus EOS exactly fills128 tokens; one more token fails.
- Nine nine-token strings require 144 aligned slots and fail despite 81 actual
  tokens. A subsequent valid request reproduces the original embedding.
- Unload retires the package and removes actual loaded reporting before reload.
- An unavailable explicit `xdna://999?columns=8` request fails natively with
  `InvalidRequest` and leaves no loaded report.

The new opt-in test is
`LoomNativeEmbeddingQualification.DISABLED_PreparedFacadeEmbeddings`; the
installed executable is `installed_loom_embedding`. Invocation and environment
variables are documented in `native/loom/README.md`. The final verification
script and all command outputs are attached on the task. Deterministic
fixtures inject finite-service JSON and errors through the actual owner and
controller but do not tokenize, compile, or execute learned NPU weights; the
opt-in tests supply that missing evidence.

## Final verification

Both full `./build.sh` runs passed: Loom ON and Loom OFF, each with the
existing llama/audio options enabled. Selected configuration/facade/client/
provider/gate/reporting/runtime/cache/image suites passed303/303 enabled and
270/270 disabled. All5 opt-in native fixtures passed, including the new NPU
facade test and the existing NPU owner/lifecycle and AMDGPU text/vision checks.
No required native fixture skipped.

Installed GCC C++17 host, ABI (4 checks), lifecycle, text, vision and embedding
consumers all passed with llama ON and with llama OFF. The isolated llama-OFF
core library build passed; the previously recorded full server/test target
coupling remains for step14. Consumer compile records contain `-std=c++17`
and no upstream/adapter include paths or AMD compiler flags. Native provenance
matches every current adapter source, with unchanged binary hash. The disabled
library has no native ABI references, and its configure forbids Loom package
discovery. The working build is left Loom OFF with the temporary negative
discovery flag removed.

`verify.sh`, final logs, provenance, source hashes, reference bytes and
falsification evidence are attached on task1141. Runtime mutation snapshots
equal both the final working and staged source bytes; all original behavior
was restored before committing. No push or branch switch was performed.

## Test falsification

The ordered-mapping test first failed against the unimplemented provider:
expected Success(0), got NotImplemented(7), with its containing embedding suite
also failing. Every new runtime check then received a narrower compiling
mutation, single-test run and containing-suite run, followed by byte-exact
restoration. Recipes and observed collateral failures follow below. Tests
and builds ran sequentially so executable relinking could not invalidate
results. No build/fixture failure or unconditional throw counts as evidence.

<!-- FALSIFICATION RECORDS -->
```text
test:        LoomEmbeddingTests.RejectsMalformedOutputWithoutPublishingPartialRows
break:       src/arbiterAI/providers/loom.cpp:428 `if(std::abs(std::sqrt(norm) - 1.0) > 2e-6)` -> `if(false && std::abs(std::sqrt(norm) - 1.0) > 2e-6)`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomEmbeddingTests.RejectsMalformedOutputWithoutPublishingPartialRows
failed with: expected GenerationError(8), got Success(0) for [1,1]; data.empty expected true, got false; usage expected -1, got4
also failed: none (containing LoomEmbeddingTests.* ran with the mutation)
```

```text
test:        LoomEmbeddingTests.RejectsDimensionsCohortAndUnqualifiedSelectionBeforeAdmission
break:       src/arbiterAI/providers/loom.cpp:358 `if(count < 1 || count > 16)` -> `if(count < 1 || count > 17)`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomEmbeddingTests.RejectsDimensionsCohortAndUnqualifiedSelectionBeforeAdmission
failed with: 17 sequences expected InvalidRequest(6), got GenerationError(8); expected0 native calls, got1
also failed: none (containing LoomEmbeddingTests.* ran with the mutation)
```

```text
test:        LoomEmbeddingTests.DirectGateAndTerminalFailureRemainFailures
break:       src/arbiterAI/providers/loom.cpp:442 `if(finished.code != ErrorCode::Success) return result(finished.code, finished.diagnostic);` -> `if(finished.code != ErrorCode::Success && finished.code != ErrorCode::GenerationError) return result(finished.code, finished.diagnostic);`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomEmbeddingTests.DirectGateAndTerminalFailureRemainFailures
failed with: terminal error after final output expected GenerationError(8), got Success(0); data escaped and usage expected -1, got4
also failed: LoomEmbeddingTests.RejectsMalformedOutputWithoutPublishingPartialRows (containing LoomEmbeddingTests.* ran with the mutation)
```

```text
test:        LoomEmbeddingTests.FacadeRejectsDimensionOverrideForOtherProviders
break:       src/arbiterAI/arbiterAI.cpp:588 `if(request.dimensions && modelInfo->provider != "loom")` -> `if(false && request.dimensions && modelInfo->provider != "loom")`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomEmbeddingTests.FacadeRejectsDimensionOverrideForOtherProviders
failed with: explicit dimensions for mock expected InvalidRequest(6), got NotImplemented(7)
also failed: none (containing LoomEmbeddingTests.* ran with the mutation)
```

```text
test:        LoomEmbeddingTests.MapsOrderedInputsDimensionsAndCommittedUsage
break:       src/arbiterAI/providers/loom.cpp:388 `preserve input array order` -> `reverse serialized input array`
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomEmbeddingTests.MapsOrderedInputsDimensionsAndCommittedUsage
failed with: expected input [first,second], got [second,first]
also failed: none (containing LoomEmbeddingTests.* ran with the mutation)
```

```text
test:        LoomNativeEmbeddingQualification.DISABLED_PreparedFacadeEmbeddings
break:       src/arbiterAI/providers/loom.cpp:388 preserve input array order -> reverse serialized input array
command:     mm run --lock gpu --lock mem_gb:40 -- ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests '--gtest_filter=LoomNativeEmbeddingQualification.*'
failed with: expected publisher cosine >=0.995 and native max error <=0.000002; got cosine0.312055 and max error0.137403 at row0
also failed: none (all five LoomNative*Qualification.* tests ran with the mutation; four passed)
```

```text
test:        installed_loom_embedding (installed C++17 real-package consumer)
break:       src/arbiterAI/providers/loom.cpp:388 preserve input array order -> reverse serialized input array; reinstall/relink mutated library
command:     mm run --lock gpu --lock mem_gb:4 -- /mm/task/step8-installed-consumer/installed_loom_embedding /mm/task/feasibility/packages/qwen3-embedding /mm/task/feasibility/resume-2026-12-23-seccomp/isolated-embedding-response.json /mm/task/feasibility/library/model/Qwen/Qwen3-Embedding-0.6B/test/reference.json
failed with: expected exit0, got6; expected publisher cosine >=0.995 and native max error <=0.000002; got cosine0.312055 and max error0.137403 at row0
also failed: none (installed host, ABI, lifecycle, text, vision and embedding checks all ran; only embedding failed)
```

All mutations compiled and executed assertions/reference checks. No new test is exempt from falsification. The exact driver, original-byte snapshots, single/suite logs, measured collateral lists, restoration hashes and final staged/working-diff verification are in the task attachment. Native checks use the prepared assets and reference variables above.
