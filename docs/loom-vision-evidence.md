# Native Loom image-conditioned chat (step 7)

This is an intermediate record for task 1141. Embeddings, recognition,
synthesis, image generation and final all-row qualification remain subsequent
steps. The text, configuration, ownership and lifecycle evidence documents
describe earlier snapshots.

## Implementation and supported input

The existing facade `ContentPart` representation carries owned PNG/JPEG bytes.
Loom preserves text/image order, encodes images as inline base64 `image_url`
parts and submits the complete owning request to the same native text service
used for text completion and streaming. Upstream owns chat policy, tokenization,
codec decoding, aspect-preserving preprocessing and its independent image
component. There is no GGUF fit calculation or llama projector lookup.
The native request builder, compressed image storage, feature rows and response
receipt remain live until native advancement/collection finishes; cancellation,
stream failure and shutdown use the existing owner drain/retirement path.

Image capability requires both configured `input_modalities: ["text", "image"]`
and a prepared text service with image component version 1. Loading a selection
that advertises images without that component fails. Before provider admission
or facade/ChatClient response-cache lookup, the same CPU-only validator checks
the prepared selection/assets, complete conversation (including client history),
part types, user-message placement, MIME/signature agreement, compressed size,
geometry and aspect ratio. Its small private C ABI calls upstream's immutable
image codec table without creating a native host/device or decoding pixels.
Full bitmap decoding and source prompt/context admission still occur natively;
successful metadata inspection alone does not promise successful decoding.

The verified selection accepts PNG and JPEG, with these ceilings, further
reduced by tighter prepared-card constraints:

| Bound | Maximum |
| --- | --- |
| Images across the conversation, including history | 4 |
| Encoded image dimensions | 4096 × 4096 |
| Compressed file bytes, per image | 20 MiB |
| Aspect ratio | 200:1 |
| Total declared pixels | 4 × 4096 × 4096 |
| Retained base64 transport | Configured host-input allowance |

Unknown parts, remote media acquisition, GIF/WebP/PAM, video, non-user images,
and mismatched MIME types fail explicitly. There is no new detail/image-token
control in the facade; the source's default image planning applies, and media
and text share configured context. Explicit unsupported completion controls
retain step 6's validation. Native GPU work may include noninterruptible
segments; accepted work always drains before borrowed storage is released.

The pinned card says `images_per_conversation: 4`, although its OVERVIEW says
768. This implementation enforces the card's narrower limit. It does not infer
support for 768 images from the prose.

## Pins, setup and selection

Adapter **0.5.0**, additive private C ABI **1**. No upstream source or visibility
patch was added. System
`0c6717c6e97a6c8a319599f48f15f7f888c1558f`, source archive SHA256
`491d35ed527399bbab8dff7942da65b4e0d93230994921540310f2da45da12ec`,
library `8966651c36f2895cd53ac904e32954f9213a4c55`. AMD Clang 22 and the
scoped Clang 24 parser remain as documented in step 6. The adapter adds only
upstream media inspection linkage; upstream headers remain private.
Setup explicitly enables native image codecs and fails with an actionable
diagnostic if they are disabled. The final installed native DSO SHA256 is
`373e1e4864f2a3d11e51f82c3fbe532effd575040b3df0dcf5053d26f7cf9d80`;
its provenance source hashes match this branch.

Setup-only acquisition, with no publisher gate or noncommercial asset accepted:

```sh
PYTHONPATH=/mm/task/feasibility/system-library-pin/loom/py \
 /mm/task/feasibility/fetch-venv/bin/python -m loom.model.fetch_main \
 /mm/task/feasibility/library/model/Qwen/Qwen3.8-27B/model.json \
 --preset=vision --output=/mm/task/feasibility/packages/qwen38-vision --no-input
```

This Apache-2.0 selection reuses the step 6 checkpoint/tokenizer and adds the
matching F16 image-component parameters. The fetcher verified the acquisition
lock. Setup uses Python to acquire assets, never to execute the model.

| Artifact | Bytes / SHA256 |
| --- | --- |
| Prepared card | 31972 / `9438396a25eabffb20402d402374c72a1cc2504ef7793c6373ea970851da2369` |
| Prepared acquisition lock | `f2d9d87b44bdc978a32416b737bb146b59eb801b9544f44f889de7f318de86e3` |
| Image-component parameters | 927607488 / `cbb841a9ee0636b2ec172f5bb8df2ea8dfeb01e90fe7c6126581d662a0b4e43e` |
| Publisher reference | `d5a13de3962a0721b147eb03a9fcde262ad7cf8ddd3ff6e667bfa4ac72bc6faa` |

The parameter origin is
`unsloth/Qwen3.8-27B-GGUF@f1bfb127c64f7072bdd2cad55f258b9c8b2910fe/mmproj-F16.gguf`;
its extension is a publisher asset encoding, not a llama engine dependency.
The text checkpoint/tokenizer identities are recorded in `loom-text-evidence.md`.

Use a separate prepared configuration from text-only:

```json
{
  "provider": "loom",
  "mode": "chat",
  "input_modalities": ["text", "image"],
  "loom_options": {
    "package_path": "/mm/task/feasibility/packages/qwen38-vision",
    "card_path": "model.json",
    "service": "vision-chat",
    "preset": "vision",
    "variant": "ud-q5-k-xl-vision",
    "programs": "vision-source",
    "device": "amdgpu://0",
    "bounds": {
      "context_tokens": 1024,
      "max_concurrency": 1,
      "max_queue": 1,
      "max_resident_packages": 1,
      "workers": 4,
      "host_memory_mb": 16,
      "device_memory_mb": 32768
    }
  }
}
```

This fragment supplies the provider-specific fields of a normal model entry.
The owner forces target-only execution, one native session/pending request and
no retained session/prefix/checkpoint cache, even though the prepared vision
preset also describes drafting. Managed elastic allowance is not a total
process/device memory guarantee. Explicit unload is required before switching
to another resident package.

## Real-package reference checks

Worker `localworker-native`: fresh host-side `picard` capture reports Ubuntu
**26.04.1**, kernel **7.0.0-48-generic**, AMDGPU srcversion
**2D617CF7524C5869599930A**, XDNA srcversion
**164AA59DE545F6F8216470A**; the XDNA version attribute is absent. Container
Ubuntu **24.04.5** is separate. Host memory capacity is **130152456192 B**;
the host capture observed **112402513920 B** available. The previously activated
native Radeon 8060S/gfx1151 system pool reports that same capacity, not free
GPU memory. No native free-device-memory query is available. GPU success does
not establish NPU readiness. No running deployment was stopped or evicted.
Immediately before the final locked native suite, `/proc/meminfo` observed
**113325604864 B** available; that shared-memory observation is not a native
free-device-memory measurement.

Every inference job holds `gpu`. This worker reports `builder` and `mem_gb`
unmanaged and worker version/release `{}`; those requested resources are not
claimed as held. Tests use owned configuration fixtures with sync disabled and
response caches absent. Before native host creation, they deny socket,
connect, execve and execveat. No HTTP, inference subprocess, Python execution,
cloud credentials or inference-time download is involved.

Lossless RGB PNG fixtures are generated from uniform color planes: red
32×32, blue 64×32, green 32×64 and yellow 32×32. The colors/geometries and
questions match the pinned publisher's `test/serve_check.py`; expected
responses come from its independent `test/reference.json`. Color bytes are
embedded in `tests/loomVisionTestSupport.h`, with no codec runtime dependency
on the test side. An additional 647-byte red 32×32 JPEG, generated with the
pinned libjpeg-turbo encoder at quality 100 and default subsampling, verifies
the other accepted encoding through the same real native path.

| Path / intervention | Required and observed result |
| --- | --- |
| Facade, red | `Red`, stop, usage 91 + 2 = 93 |
| Fresh ChatClient, blue | ` Blue`, stop, usage 99 + 2 = 101 |
| Facade, red JPEG | `Red`, stop, usage 91 + 2 = 93 |
| Facade streaming, red | Ordered content equals `Red` |
| Same question, image removed | `Orange`, different from the image-conditioned answer |
| Four images in order | `Red, Blue, Green, Yellow`, stop, usage 311 + 8 = 319 |

The image-removed result is an intervention check, not a claim that the
unconditioned answer is correct. Nonempty output is insufficient: image cases
compare exact text, source finish reason and committed usage. Successful unload
removes the report only after real native retirement.

The separately installed GCC C++17 consumer uses only the exported ArbiterAI
target/public headers, verifies the red complete response and blue streamed
response, then unloads and shuts down. Both llama-enabled and llama-disabled
library variants pass; no upstream header/toolchain requirement reaches its
compile command. Full llama-disabled application/test-target decoupling remains
step 14.

## Replay

Rebuild the private SDK with the step 6 setup command, substituting
`--work-dir /mm/task/step7-sdk`. Enable Loom with
`ArbiterLoomNative_DIR=/mm/task/loom-prefix/lib/cmake/ArbiterLoomNative`,
then run `./build.sh` directly inside the supplied project container.

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='LoomVisionTests.*'
ARBITERAI_LOOM_VISION_PACKAGE=/mm/task/feasibility/packages/qwen38-vision \
ARBITERAI_LOOM_TEXT_REFERENCE=/mm/task/feasibility/library/model/Qwen/Qwen3.8-27B/test/reference.json \
mm run --lock gpu --lock mem_gb:40 -- \
 ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
 --gtest_filter='LoomNativeVisionQualification.*'
mm run --lock gpu --lock mem_gb:40 -- \
 /mm/task/step7-installed-consumer/installed_loom_text \
 /mm/task/feasibility/packages/qwen38-vision vision
```

Opt-in assets are mandatory: an explicitly requested native test fails rather
than skipping when package/reference/device is missing. The existing native
NPU/text tests remain separate evidence for those paths.

## Final build and regression checks

Both full application builds use `./build.sh`. The final regression filter is:

```sh
./build/linux_x64_debug/arbiterai_tests \
 --gtest_filter='Loom*:ModelManager*:ArbiterAI*:ChatClient*:ClientInstance*:Provider*:RequestLimits*:Completion*:ComputeGate*:TelemetryCollector*:ModelRuntimeTest.*:CacheLookupApiTest.*:ImagePartsTest.*:LocalImage*'
```

| Check | Observed result |
| --- | --- |
| Loom ON, llama ON, full build and selected regressions | 298/298 pass, including 33 deterministic Loom tests |
| Loom OFF, full build and same selection | 270/270 pass |
| Explicit native opt-in suite, restored source | 4/4 pass: separate NPU owner/lifecycle and AMDGPU text/vision |
| Installed C++17 host smoke and ABI checks, llama ON/OFF | Both host smokes and both sets of 4 ABI tests pass |
| Installed real text and vision consumers, llama ON/OFF | All four invocations pass |
| Disabled build with package discovery prohibited | Configures/builds/tests; no `arbiter_loom_` unresolved symbols |
| Working/staged production bytes against mutation snapshots | Exact SHA256 matches |
| Installed native provenance against current adapter sources | Every recorded file matches |

Installed prefixes are `/mm/task/step7-arbiter-prefix` and
`/mm/task/step7-no-llama-prefix`; consumer build directories use the corresponding
`step7-installed-consumer` and `step7-no-llama-consumer` names. Captured compiler
commands use GCC C++17, `-Wall -Wextra -Werror`, installed public headers and
exported targets; neither text/vision compile command includes adapter/upstream
headers or AMD compiler requirements.

The final verification driver runs each build and its tests sequentially.
An earlier regression attempt overlapped a test-executable relink and produced
two death-test `execv ... Permission denied` failures; it is excluded. The final
stable executable passes those tests and the complete selection above.
The working build is left with Loom OFF, llama/VibeVoice/Sherpa ON, the temporary
discovery-prohibition flag removed, and existing vcpkg dependencies reused with
`VCPKG_MANIFEST_INSTALL=OFF`. Full llama-OFF server/test-target coupling remains
explicitly for step 14; the library and installed native consumers pass now.

## Test falsification

Every new test and the installed-consumer vision extension has an observed
assertion failure. Test-first mapping/cache failures were also observed against
the prior behavior, but the final narrow-mutation records supersede them.
Mutation builds use `mm run --lock builder -- ./build.sh`. Each single test and
its containing suite runs with the same compiling mutation, followed by exact
source restoration, rebuild and passing tests. Full commands, source snapshots,
assertion values, collateral failures and restoration hashes are in the task's
step 7 evidence archive.

The CMake identity probe is a dependency link/run diagnostic, not counted as
test falsification. An initial missing export-list entry caused a linker error;
it was fixed and the actual native export probe passes. Build/import/fixture
failures and zero-test selections are excluded from the falsification evidence.

Here `runner` is `./build/linux_x64_debug/arbiterai_tests`.

```text
test: LoomVisionTests.PreservesOrderedImageBytesThroughCompleteAndStreamRetirement
break: providers/loom.cpp:66 image serializer if(part.type == "image") -> if(false && part.type == "image")
command: runner --gtest_filter=LoomVisionTests.PreservesOrderedImageBytesThroughCompleteAndStreamRetirement
failed with: ordered PNG/JPEG image_url/data-URL parts expected; got empty text parts instead
also failed: none; runner --gtest_filter=LoomVisionTests.*

test: LoomVisionTests.RejectsInvalidImagesAndUnpreparedCapabilitiesBeforeAdmission
break: providers/loom.cpp:186 if(count > maximumCount) -> if(false && count > maximumCount)
command: runner --gtest_filter=LoomVisionTests.RejectsInvalidImagesAndUnpreparedCapabilitiesBeforeAdmission
failed with: fifth image expected InvalidRequest (6), got Success (0); backend calls expected 0, got 1; empty residency expected, got loaded
also failed: none; runner --gtest_filter=LoomVisionTests.*

test: LoomVisionTests.CachedFacadeAndChatHistoryCannotBypassImageValidation
break: arbiterAI.cpp:300 and chatClient.cpp:96 prefix completion-only pre-cache checkLoomImageParts conditions with false &&; preserve stream/batch/provider checks
command: runner --gtest_filter=LoomVisionTests.CachedFacadeAndChatHistoryCannotBypassImageValidation
failed with: facade and client completion expected InvalidRequest (6), got cached Success (0); forbidden cached image returned from both, including a text-only new message with invalid image history
also failed: none; runner --gtest_filter=LoomVisionTests.*

test: LoomNativeVisionQualification.DISABLED_PreparedImagesChangeFacadeAndChatResults
break: same providers/loom.cpp:66 image serialization mutation
command: native replay above, --gtest_filter=LoomNativeVisionQualification.*
failed with: PNG/JPEG red expected Red/stop/91+2=93, got Orange/stop/25+2=27; no-image answer also Orange; image order expected Red, Blue, Green, Yellow/311+8=319, got RED, GREEN, BLUE, YELLOW/31+8=39
also failed: none; all four native tests ran with --gtest_filter=LoomNative*Qualification.* and all prepared-asset environment variables; NPU owner/lifecycle and GPU text passed

test: installed_loom_text (vision invocation)
break: same providers/loom.cpp:66 mutation; rebuild/install static library and relink actual installed consumer
command: installed vision replay above
failed with: exit 6, Expected completion Red/stop/91+2=93, got Orange/stop/25+2=27
also failed: none; containing installed checks: host smoke, four ABI tests, real NPU lifecycle, real text mode all pass; vision mode fails with exit 6
```

All production paths above are under `src/arbiterAI/`. The native containing
suite additionally sets the step 6 `ARBITERAI_LOOM_TEXT_PACKAGE`,
`ARBITERAI_LOOM_OWNER_PACKAGE` and `ARBITERAI_LOOM_OWNER_REFERENCE` variables.
Every retained runtime test has a narrow mutation; none needs an exception.
