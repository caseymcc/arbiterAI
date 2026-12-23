# Loom text completion and streaming evidence (step 6)

This is an intermediate implementation record for task 1141, not completion of
the all-modality feature. Step 7 is image-conditioned chat. The earlier
configuration, ownership and lifecycle evidence documents describe their
respective snapshots; this document supersedes their text-provider stub status.

## Native path and bounds

`Loom::completion` and both streaming overloads use the process-wide
`LoomController` and its bounded owner. They load only an explicitly prepared,
configured package; an occupied different residency still requires explicit
unload. ChatClient invokes this same provider path directly. Closed compute
admission and epoch cancellation remain enforced by the provider, controller,
owner and native preparation/advancement path.

The C adapter invokes `service.try_open_text` with an owning upstream JSON
request. Upstream source policy owns chat formatting, tokenizer, source reasoning
controls, tool validation and model execution. The adapter advances/collects the
native driver, consumes ordered stream blocks, then copies the upstream final
response after native execution retirement. Callback records have boundaries;
content and reasoning deltas are separate. The existing public string stream
callback receives content only. Complete results also expose reasoning, final
validated tool calls, source finish reason and committed token usage. There is no
HTTP framing or HTTP adapter admission in this path.

A native failure, including after published chunks, remains a non-success
return. A missing/malformed final result, malformed semantic event, duplicate
final or throwing output callback cannot turn into success. Gate closure or an
output/wait callback failure withdraws interest and drains accepted borrowers.
Native noninterruptible compiler/CPU/device segments still finish safely. A
throwing wait callback returns GenerationError after retirement; no new public
cancellation API is invented. Wait notifications stop after semantic output
starts. Native cancellation/failure may seal the residency until explicit
unload, preserving its resources and report until successful retirement.

Each native text residency forces one execution row, one session, one pending
native request, target-only decode and one continuation epoch; retained session,
prefix and explicit checkpoint caches and variant replacement are disabled.
Configured context limits bound native context/prefill/default-output settings.
The outer owner retains the explicit bounded queue and input-byte allowance.
Serialized requests exceeding that allowance fail before package load. Host
input allowance is not a whole-process/compiler-memory limit. The AMDGPU
managed elastic allowance is not a total process/device-memory guarantee.

Temperature is zero or positive normal F32, top-p is normal F32 in (0,1], top-k
is a nonnegative int32 and seed is signed int64. Positive output limits must not
exceed configured context; upstream counts the actual formatted prompt and
checks the combined extent. Omitted controls retain upstream package defaults.
`enable_thinking` maps to the source policy's control; it is no longer rejected
as llama-only on native Loom. Tool definitions and history calls use upstream's
OpenAI-shaped function wire format, without sanitizing the user's JSON schema.
The package source still validates their semantics. Learned tool transactions
are not qualified by this step's deterministic translation checks. Validated
wire argument strings are decoded into JSON in `ToolCall.arguments`, matching
the existing facade contract.

Explicit min-p, penalties, stop lists, response formats, grammars and the
remaining llama-only/cache/adapter/timeout controls fail InvalidRequest rather
than being silently ignored by an extensible native parser. Shared validation
runs before facade/cache/ChatClient dispatch; the provider rechecks it and
validates text-service selection, message roles, UTF-8 serialization, text parts,
context and retained-input limits. Images await step 7. Native diagnostics are
available from the provider's synchronized `lastErrorDetail()`. Usage starts at
-1 (unavailable) until a valid committed native result arrives; no token counts
are estimated. Existing local cost zero means no provider API charge.

## Pins and setup

Private adapter **0.4.0**, C ABI **1**. System
`0c6717c6e97a6c8a319599f48f15f7f888c1558f`, archive SHA256
`491d35ed527399bbab8dff7942da65b4e0d93230994921540310f2da45da12ec`,
library `8966651c36f2895cd53ac904e32954f9213a4c55`; source/toolchain pins
otherwise unchanged from steps 1–5. AMD Clang 22 builds the private library;
the already documented scoped Clang 24 parser is unchanged. No upstream source
or visibility boundary was modified in this step.

Real Qwen preparation initially failed with `PARSE/006: unknown op
'spirv.target'` in `program/config.loom`. This package contains inactive SPIR-V
leaves beside AMDGPU source. `gpu_environment` now composes exactly those two
compiler environments through public `loomc_target_environment_create`; the HAL
provider and actual selected device remain AMDGPU. The additional private
SPIR-V compiler target does not select Vulkan execution or establish another
device qualification. The first failed build/import attempt is diagnostic
evidence, not a test falsification.

Setup-only fetching used the pinned system's `loom.model.fetch_main`, the
existing dedicated fetching environment and the pinned library card:

```sh
PYTHONPATH=/mm/task/feasibility/system-library-pin/loom/py \
 /mm/task/feasibility/fetch-venv/bin/python -m loom.model.fetch_main \
 /mm/task/feasibility/library/model/Qwen/Qwen3.8-27B/model.json \
 --preset=target-only --output=/mm/task/feasibility/packages/qwen38-text --no-input
```

The fetcher verified its acquisition lock. Source/tokenizer/checkpoint acquisition
is setup only; Python never executes the model. This Apache-2.0 package needed
no publisher-gate acceptance. PocketTTS/Krea access questions remain independent
and unresolved. No fourth voice was acquired.

## Learned-package qualification

Worker `localworker-native`: actual host Ubuntu **26.04.1**, kernel
**7.0.0-48-generic**, AMDGPU srcversion **2D617CF7524C5869599930A**, AMD XDNA
srcversion **164AA59DE545F6F8216470A**. These come from a fresh `picard`
host-side capture, not the container's Ubuntu **24.04.5** release. The host
`amdxdna/version` attribute is absent; no driver version is inferred from it.
The pinned native device inspector activates **AMD Radeon 8060S Graphics**,
RDNA/gfx1151, with host registration/native events. Its shared system pool
capacity is **130152456192 B**. No native free-device-memory observation is
available; this is not described as free GPU memory. Before the locked learned
run, `/proc/meminfo` reported **109489410048 B** available of **130152456192 B**.
Kernel GPU heap totals/usage and the separate native activation JSON are in the
evidence archive. GPU execution establishes no additional NPU readiness.

Selection: `Qwen/Qwen3.8-27B`, prepared `target-only`, `chat`, `ud-q5-k-xl`,
`text-source`, `amdgpu://0`, context **512**, outer concurrency **1**, queue **1**,
residency **1**, workers **4**, retained-input **16 MiB**, managed elastic
allowance **32768 MiB**. Each job held `gpu`; `builder` and `mem_gb` are unmanaged
on this worker and explicitly reported as ignored, not held. Worker metadata
is `{}` (no version/release supplied). No running deployment was stopped or
evicted.

Prepared identities (weights remain outside the repository):

| Artifact | SHA256 |
| --- | --- |
| Prepared model card | `16f2456b41c48564b84a63d679de6002a7a45fab9d7fb40fb19618e3ce5c701e` |
| Prepared acquisition lock | `2b4b34e3b780b1af717b38f70a3557ac816eb13c1a545b9978e447cb3a8f5a92` |
| Tokenizer, 12809320 B, fetch-verified lock identity | `0997f410c57a1f4e53b09e4be8f4a172d90edd9564368fb0847030937229b9f3` |
| Checkpoint, 20218178624 B, fetch-verified lock identity | `176a6a3f034e9cdc447c10cd00329fc9b31002e6589b9295f2ad4f1eefe0f6ab` |
| Pinned publisher `test/reference.json` | `d5a13de3962a0721b147eb03a9fcde262ad7cf8ddd3ff6e667bfa4ac72bc6faa` |

The checkpoint revision is
`unsloth/Qwen3.8-27B-GGUF@f1bfb127c64f7072bdd2cad55f258b9c8b2910fe`;
tokenizer revision is
`Qwen/Qwen3.8-27B@1d4bf0f2ff6012fd82039f2fa52739d0dd7c60c0`.

The opt-in `LoomNativeTextQualification` test uses an owned config fixture with
sync disabled and no response cache. It denies socket, connect, execve and
execveat before creating the native owner/host. All requested assets are
mandatory; missing package/reference/device fails instead of skipping.

| Entry/control | Input | Required and observed reference |
| --- | --- | --- |
| Facade completion | `What is 2+2? Reply with only the number.` | `4`, stop, prompt 25, completion 2, total 27 |
| ChatClient completion | `Reply with exactly the word COBALT.` | `COBALT`, stop, prompt 21, completion 4, total 25 |
| Facade streaming | Same COBALT request | `COBALT` in **3 ordered content chunks** |
| Fresh ChatClient streaming | Same COBALT request | `COBALT`, exactly one terminal success callback |
| Sampling | Arithmetic; temperature 0.7, top-p 0.9, top-k 1, seed -42 | Exact same arithmetic response and usage |
| Explicit limit | Arithmetic with max_tokens 1 | `4`, length, completion_tokens 1 |

Baseline calls use temperature 0, top-p 1, top-k 0, seed -42,
`enable_thinking=false`, max_tokens 16. Text, finish reason and counts compare
exactly to the independent publisher reference, not merely nonempty output.
The publisher reference's baseline uses different residency/context settings;
the tested bounded target-only selection still matches these two reference
transactions exactly. This is no performance claim or qualification of other
catalog packages, drafting, tools, long contexts, vision, or other hardware.

The separately installed consumer builds with GCC C++17 and
`-Wall -Wextra -Werror`, includes only public ArbiterAI headers, and invokes the
real facade completion and streaming paths. Its compiler command has no upstream
or native-adapter include directory. Its original aggregate-initializer compile
failure was corrected with explicit `Message` initialization; that build failure
is not counted as falsification.

A second, explicitly retired native-owner residency recorded **20120084480 B**
of peak managed elastic backing, below the configured 32768 MiB allowance.
This observation covers that allocator's backing, not all process allocations,
compiler memory or a free-device-memory estimate. Both residency reports
disappear only after successful native retirement.

## Build and execution checks

The native SDK was rebuilt and installed with:

```sh
mm run --lock builder -- python3 native/loom/setup.py \
  --work-dir /mm/task/step6-sdk --prefix /mm/task/loom-prefix \
  --system-archive /mm/task/feasibility/system-library-pin.tar.gz \
  --source-dir /mm/task/feasibility/system-library-pin \
  --build-dir /mm/task/feasibility/system-library-pin-clang-build \
  --dependency-cache /mm/task/feasibility/system-library-pin-build/_deps --jobs 8
```

The final installed adapter SHA256 is
`bb0e906f2cff41dab125068e7cad061e4f1ff40a3a46b09c27ee56527b7635e6`.
Every source hash in its installed provenance matches this branch, including
the restored native source. ABI 1 signatures are unchanged.

The enabled application and tests build with `./build.sh`; the selected
regression command is:

```sh
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='Loom*:ModelManager*:ArbiterAI*:ChatClient*:ClientInstance*:Provider*:RequestLimits*:Completion*:ComputeGate*:TelemetryCollector*:ModelRuntimeTest.*:CacheLookupApiTest.*'
```

The final enabled run passes **276/276**, including all **30** deterministic
Loom tests. The separate native run passes **3/3** (existing NPU owner,
existing NPU lifecycle and the new AMDGPU text qualification):

```sh
ARBITERAI_LOOM_TEXT_PACKAGE=/mm/task/feasibility/packages/qwen38-text \
ARBITERAI_LOOM_TEXT_REFERENCE=/mm/task/feasibility/library/model/Qwen/Qwen3.8-27B/test/reference.json \
ARBITERAI_LOOM_OWNER_PACKAGE=/mm/task/feasibility/packages/qwen3-embedding \
ARBITERAI_LOOM_OWNER_REFERENCE=/mm/task/feasibility/resume-2026-12-23-seccomp/isolated-embedding-response.json \
mm run --lock gpu --lock mem_gb:40 -- \
  ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNative*Qualification.*'
```

The disabled application also builds with `./build.sh` and passes **251/251**
using the same regression filter. Configuration succeeds with
`CMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative=TRUE`, and `nm -u` on the disabled
static library contains no `arbiter_loom_` references. That temporary discovery
test flag is removed afterward; the working build is left with Loom OFF.

Installed prefixes are `/mm/task/step6-arbiter-prefix` and
`/mm/task/step6-no-llama-prefix`. Both separate consumers pass the real Qwen
text/streaming check, host smoke and four native ABI tests. Consumer setup uses
the installed targets:

```sh
cmake -S tests/installedLoom -B /mm/task/step6-installed-consumer -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake \
  '-DCMAKE_PREFIX_PATH=/mm/task/step6-arbiter-prefix;/mm/task/loom-prefix;/app/build/linux_x64_debug/vcpkg_installed/x64-linux' \
  -DBUILD_TESTING=ON
mm run --lock builder -- cmake --build /mm/task/step6-installed-consumer --parallel 8
mm run --lock gpu --lock mem_gb:40 -- \
  /mm/task/step6-installed-consumer/installed_loom_text \
  /mm/task/feasibility/packages/qwen38-text
```

The llama-disabled build verifies the core library and installed consumer;
full application/test-target decoupling remains step 14. Existing dependencies
were reused with `VCPKG_MANIFEST_INSTALL=OFF` after an unrelated vcpkg CMake
tool download stalled; no manifest dependency selection changed.

The cache tests also establish that explicit output limits are checked against
the configured context before a facade cache hit, and native Loom thinking
controls never invoke llama validation on facade, batch or ChatClient cache
hits. The latter was tested first against the uncorrected cache path.

## Observed failure evidence

All new tests and the changed lifecycle assertion have observed assertion
failures. No test is exempt. Each mutation compiled, then the named test and
its containing suite ran before exact source restoration. The evidence archive
contains original source snapshots, build logs, single/suite logs, commands,
mutation JSON and final SHA256 comparisons. Preliminary stub tests, the initial
SPIR-V import failure and the consumer aggregate-initializer build failure are
not substitutes for these records.

For the following records, `runner` means
`./build/linux_x64_debug/arbiterai_tests`. Every deterministic mutation was
rebuilt with `mm run --lock builder -- ./build.sh`. `also failed` is taken
from the containing-suite run, excluding the named test.

```text
test: LoomTextTests.TranslatesMessagesSamplingAndCommittedResult
break: src/arbiterAI/providers/loom.cpp:69 body["seed"]=*request.seed; -> body["seed"]=0;
command: runner --gtest_filter=LoomTextTests.TranslatesMessagesSamplingAndCommittedResult
failed with: seed expected -42, got 0
also failed: none; runner --gtest_filter=LoomTextTests.*

test: LoomTextTests.TranslatesMessagesSamplingAndCommittedResult (additional test-first tool-argument assertion)
break: test first, before decoding the final wire argument string in providers/loom.cpp
command: runner --gtest_filter=LoomTextTests.TranslatesMessagesSamplingAndCommittedResult
failed with: response.toolCalls[0].arguments expected object {"x":1}, got string "{\"x\":1}"
also failed: none; runner --gtest_filter=LoomTextTests.* (6 passed, only this test failed)

test: LoomTextTests.RejectsUnsupportedControlsAndInvalidBoundsBeforeAdmission
break: src/arbiterAI/providers/loom.cpp:137 *request.max_tokens > model.loomOptions->bounds.contextTokens -> *request.max_tokens < 0
command: runner --gtest_filter=LoomTextTests.RejectsUnsupportedControlsAndInvalidBoundsBeforeAdmission
failed with: context 129 accepted as Success (0), expected InvalidRequest (6); backend calls expected 0, got 2
also failed: none; runner --gtest_filter=LoomTextTests.*

test: LoomTextTests.StreamsInOrderAndPreservesTerminalFailures
break: src/arbiterAI/providers/loom.cpp:197 return result(finished.code, finished.diagnostic); -> return result(ErrorCode::GenerationError, finished.diagnostic);
command: runner --gtest_filter=LoomTextTests.StreamsInOrderAndPreservesTerminalFailures
failed with: terminal code expected ServerOverloaded (15), got GenerationError (8), before and after partial output
also failed: none; runner --gtest_filter=LoomTextTests.*

test: LoomTextTests.FacadeAndChatClientCompleteAndSignalStreamEnd
break: src/arbiterAI/chatClient.cpp:216 callback("", true); -> callback("", false);
command: runner --gtest_filter=LoomTextTests.FacadeAndChatClientCompleteAndSignalStreamEnd
failed with: terminal success notifications expected 1, got 0
also failed: none; runner --gtest_filter=LoomTextTests.*

test: LoomTextTests.WaitCallbackFailureDrainsAcceptedTextBeforeReturn
break: src/arbiterAI/providers/loom.cpp:189 if(waitCallback && !waitFailed && !outputStarted.load()) -> if(false && waitCallback && !waitFailed && !outputStarted.load())
command: runner --gtest_filter=LoomTextTests.WaitCallbackFailureDrainsAcceptedTextBeforeReturn
failed with: expected GenerationError (8), got Success (0); notified/cancelled expected true, got false
also failed: none; runner --gtest_filter=LoomTextTests.*

test: LoomTextTests.CachedResponseCannotBypassConfiguredContextBound
break: src/arbiterAI/arbiterAI.cpp:292 first completion validCompletionOutputLimit context argument -> 0
command: runner --gtest_filter=LoomTextTests.CachedResponseCannotBypassConfiguredContextBound
failed with: expected InvalidRequest (6), got cached Success (0); forbidden response.model "cached-invalid-output-limit" returned
also failed: none; runner --gtest_filter=LoomTextTests.*

test: LoomTextTests.CachedSourceThinkingDoesNotInvokeLlamaValidation
break: test first, before provider=="llama" guards on cached thinking validation in arbiterAI.cpp (completion/batch) and chatClient.cpp
command: runner --gtest_filter=LoomTextTests.CachedSourceThinkingDoesNotInvokeLlamaValidation
failed with: facade/client expected Success (0), got ModelNotLoaded (10); facade/batch/client text expected "cached source answer", got ""; empty loaded reports expected true, got false
also failed: none; runner --gtest_filter=LoomTextTests.* (6 passed, only this test failed)

test: LoomLifecycleTests.FacadeRoutesOwnershipRejectsLlamaOverridesAndDirectClientGate
break: src/arbiterAI/providers/loomController.cpp:76 modes.at(model.mode) != kind -> false
command: runner --gtest_filter=LoomLifecycleTests.FacadeRoutesOwnershipRejectsLlamaOverridesAndDirectClientGate
failed with: after gate reopening expected InvalidRequest (6) for mismatched embedding card, got GenerationError (8)
also failed: LoomLifecycleTests.ValidatesPreparedPathsSelectionAndDevicePolicy; runner --gtest_filter=LoomLifecycleTests.*
```

The final native mutation was applied after adding the second residency/memory
assertions. It was rebuilt with `cmake --build` on the pinned native build's
`arbiter_loom_native` target and installed after removing the old versioned
library, under `builder`. Installed and build-tree binaries were compared to
avoid a stale same-timestamp installation.

```text
test: LoomNativeTextQualification.DISABLED_PreparedFacadeCompletionChatAndStreaming
break: native/loom/session.c:450 final serializer &result->response, result->content, -> &result->response, iree_string_view_empty(),
command: same four qualification environment variables above; mm run --lock gpu --lock mem_gb:40 -- runner --gtest_also_run_disabled_tests --gtest_filter=LoomNativeTextQualification.DISABLED_PreparedFacadeCompletionChatAndStreaming
failed with: complete text expected "4"/"COBALT", got ""; committed usage still 25/2/27 or 21/4/25; direct second-residency content expected "4", got ""
also failed: none; same environment/lock with --gtest_filter=LoomNative*Qualification.* (the NPU owner/lifecycle tests passed)

test: installed_loom_text (standalone installed C++17 consumer)
break: same final native text-serializer mutation
command: mm run --lock gpu --lock mem_gb:40 -- /mm/task/step6-installed-consumer/installed_loom_text /mm/task/feasibility/packages/qwen38-text
failed with: exit 6, "Expected completion 4/stop/25+2=27, got /stop/25+2=27"
also failed: none; containing installed checks: host smoke exit 0, four ABI tests exit 0, native lifecycle exit 0, text exit 6
```

After restoration, all three native qualification tests and the installed text
consumer pass. The restored native source SHA256 is
`6fc9180a8ab6deb755f3480c9baae50ab26e36867872ab1d4312bf0192ac77af`;
the restored library hash matches the provenance above. The final cache/client
mutation records supersede earlier recipes made before the independent cached
thinking fix. Four provider mutations were rerun after the tool-argument mapping
fix; their final snapshots include the parsed-JSON contract. Staged/working diffs are checked before commit; no mutation is
included.
