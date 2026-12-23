# Loom native feasibility — task 1141, step 1

Status on 2026-12-23, after the seccomp update: **step 1 established; provider
implementation has not started**. The node-0 `mbind` probe and native GPU text
fixture pass. A small private C ABI adapter built against the library-declared
system pin executes the learned Qwen embedding package on the eight-column
Strix Halo NPU, including native admission, advancement, result delivery and
retirement. A separately compiled GCC 13 C++17 consumer produces all three
pinned reference hashes with socket creation, connections and process execution
denied before Loom initialization. See the final section for commands,
toolchain requirements, measured results and remaining qualification limits.
The existing deployment was not stopped or evicted.

The initial investigation and earlier rechecks below are historical observations.

## Source identities and native boundary

ArbiterAI was inspected at `65dd8be1016be006e70ef7bb74e57d6451a165e4`
on `mm/1141-add-native-in-process-hrx-loom-support-a`, with a clean starting
tree. `CLAUDE.md` and the active master-mind skill were read. No Loom provider,
schema settings or build integration exists at this revision.

Downloaded and inspected immutable source archives:

| Role | Repository | Revision |
| --- | --- | --- |
| Model library | `ROCm/hrx-loom-library` | `8966651c36f2895cd53ac904e32954f9213a4c55` |
| Discussion's system evidence | `ROCm/hrx-system` | `c4b4473ede632d7b91a7749e9f114dd83b087c2d` |
| Library's declared system dependency | `ROCm/hrx-system` | `0c6717c6e97a6c8a319599f48f15f7f888c1558f` |

The third revision comes from the library's `MODULE.bazel` `git_override`,
and differs from the discussion's system revision. It is the next source-build
candidate, **not a demonstrated compatible pair**. Both repositories require
Bazel 9.3.2 at the inspected pins. Neither Bazel nor an installed Loom SDK was
initially on this container's PATH.

Source acquisition commands (setup only):

```sh
curl -fL --retry 2 https://api.github.com/repos/ROCm/hrx-loom-library/tarball/8966651c36f2895cd53ac904e32954f9213a4c55 -o "$MM_TASK_DIR/feasibility/library.tar.gz"
curl -fL --retry 2 https://api.github.com/repos/ROCm/hrx-system/tarball/c4b4473ede632d7b91a7749e9f114dd83b087c2d -o "$MM_TASK_DIR/feasibility/system.tar.gz"
```

Inspected the library root README, `catalog.json`, `model/README.md`, all five
requested `OVERVIEW.md` files, cards, and `MODULE.bazel`. At the discussion's
system pin, inspected:

- `loom/src/loom/serve/README.md`, `BUILD.bazel`, `service/service.h`;
- text service header, `BUILD.bazel`, `native_service_test.cc` and its fixture;
- image service and consumer headers, `BUILD.bazel`, and native ownership tests;
- `loom/src/loom/service/finite/service.h` and its build visibility;
- SDK acquisition/packaging documentation and libamdf native prerequisites.

The common service offers native `try_open_text`, `try_open_recognition` and
`try_open_speech` admission alongside a serialized runtime progress interface.
Image admission uses `loom_serve_image_service_try_accept` and a consuming
callback receipt; finite services expose `loom_service_finite_service_try_open`.
Headers explicitly retain inputs and dependencies until CPU/device retirement.
They are implementation contracts, not a separately versioned embedding SDK.
Native tests are useful implementation references but were not run here.

Text/image/common serve targets are restricted to the
`//loom/src/loom/serve:implementation` package group. Finite service targets
are public. A possible narrow source overlay is a private adapter target under
`loom/src/loom/serve/arbiter_adapter`, already within that package group's
subtree, exporting only an Arbiter-owned C ABI. It would require explicit
pinning, a reproducible source build, license/notice preservation and ongoing
maintenance against these internal contracts. This is a candidate to prove,
not a patch or established linkable boundary. Do not disable visibility globally.
The inspected native source carries Apache-2.0 WITH LLVM-exception notices.
Redistribution of a finished dependency closure has not been audited.

## Native diagnostic artifact

For device diagnostics only, downloaded the public PyPI wheel:

```text
hrx_loom-0.3.0-py3-none-manylinux_2_39_x86_64.whl
SHA256 6252bb0df262351175bdb2c4aaca22ffa63d80d791659aa4d2fa5c92a0af426f
loom-serve --version:
loom-serve 0.3.0 (commit e2c41a720363911c04606ce0f4417e2d55630352)
```

The SHA256 was checked against PyPI metadata. The wheel was extracted under
`$MM_TASK_DIR/feasibility`; it was not added as a project dependency. Python
was used only to download, inspect and extract setup artifacts, never to
execute a model. `loom-serve` was invoked only with `--version`; no service or
inference subprocess was started.

This wheel is **not** either source pin above. Its results establish only
diagnostic behavior at its reported commit. It contains native executables,
`libiree.so` and `libloomc.so`, but no `.h` files. `nm -D --defined-only` on
both libraries found no `loom_serve_`, `loom_service_finite_` or
`loom_runtime_host_` exports. Compiler symbols are not a modality SDK.
Do not build an adapter by assuming the wheel exports serving services.

## Actual worker and container

Host facts were obtained through `mm run --lock picard -- bash -c ...`;
this lock routes commands to the host. GPU diagnostics used only `gpu`,
which runs them inside the project container. The worker's lock-status reply
reported an empty `worker` object, so no worker version/release was available.

| Item | Observed value |
| --- | --- |
| Host OS | Ubuntu 25.04, Plucky Puffin |
| Host name | `ai-minisforum` |
| Host kernel | `6.19.14-061914-generic`, build `#202604221411`, PREEMPT_DYNAMIC |
| Container OS | Ubuntu 24.04.5 LTS, Noble |
| CPU | Container `lscpu`: AMD RYZEN AI MAX+ 395 w/ Radeon 8060S, 16 cores / 32 threads |
| GPU | Native diagnostic: Radeon 8060S, `gfx1151`, RDNA, 40 CUs; PCI `0000:f4:00.0` |
| GPU kernel module | `amdgpu`, srcversion `F10D4B457B7C19B03718014`; no sysfs module version file |
| NPU | PCI `0000:f5:00.1`, `1022:17f0` revision `11`; diagnostic target `amd.xdna.strix_halo.17f0_11` |
| NPU kernel module | `amdxdna`, srcversion `421826D08CC8CAE2B79424E` |
| NPU sysfs firmware | `1.0.0.166`; VBNV `RyzenAI-npu5` |
| Host NPU node | `/dev/accel/accel0`, character `261:0`, mode `0660`, owner `root:render` |
| Container NPU node | `/dev/accel` absent; `/sys/class/accel/accel0` visible |
| Container GPU nodes | `/dev/kfd`, `/dev/dri/card1`, `/dev/dri/renderD128` present |
| Container account | UID 1000 `ubuntu`, groups 1000, `video` (44), 991 |
| Host execution account | UID 1000 `caseymcc`; printed groups omit `render`; shell read/write checks for NPU node both false |

At one host snapshot, `/proc/meminfo` reported total 127,102,752 KiB,
available 57,559,568 KiB (about 54.9 GiB), and swap free 1,590,140 KiB.
GPU sysfs reported VRAM total 2,147,483,648 bytes, used 2,133,549,056;
GTT total 137,438,953,472 bytes, used 51,162,365,952. These are observations
at one instant, not reservations. GTT capacity exceeds physical RAM and is
not an available-memory guarantee. The native diagnostic enumerated a
130,153,218,048-byte system memory pool; it did not report an allocated
device-accessible free budget. NPU-accessible memory is **unmeasured**.

## Reproduction and observed limitation

With `SDK=$MM_TASK_DIR/feasibility/wheel/hrx_loom-0.3.0.data/scripts`:

```sh
mm lock status
mm run --lock gpu -- "$SDK/amdf-info" --format=json --device=amdgpu --activate
mm run --lock gpu -- "$SDK/amdf-info" --format=json --device=xdna --activate
```

GPU: exit 0, `result.complete: true`, `gfx1151` device created and destroyed.
This was activation only, with no inference or memory stress.

NPU: exit 1, passive discovery finds the Strix Halo endpoint, but:

```json
{"activation":{"create":{"error":{
  "operation":"device_create",
  "domain":{"value":3,"name":"errno"},
  "code":2,
  "message":"native operation failed"
}}}}
```

Errno 2 is consistent with the absent container device path. This failure
occurs before checking required driver execution interfaces, eight-column
context creation, memory provisioning, model compilation or embedding execution.
A loaded host driver and visible sysfs metadata establish none of those.
Upstream's acquisition guide explicitly requires the selected `/dev/accel`
node, read/write permissions and an allowing device policy in the inference
environment. The host route is not a replacement: its execution account lacks
NPU read/write access, and acceptance requires running inside the supplied
container.

Full logs remain under `$MM_TASK_DIR/feasibility`:
`host.txt`, `gpu-activation.json`, `npu-activation.json`,
`libiree-exports.txt`, `libloomc-exports.txt` and downloaded source archives.
The task report attaches the host and activation logs for persistence beyond
this worker.

## Resolved package candidates, still unqualified

All rows below refer to the immutable **library** revision above. Preparation
must fetch each card's locked closure before network-isolated inference.
Source sets need the matching native JIT. No checkpoint alone establishes
compatibility.

| Use | Service / preset | Variant / program set | Device and documented contract |
| --- | --- | --- | --- |
| Text and streaming | `chat` / `target-only` | `ud-q5-k-xl` / `text-source` | AMDGPU; eight rows, context 32,768, prefill 512, draft depth 0, continuation 1, checkpoints 4 in upstream preset |
| Vision | `vision-chat` / `vision` | `ud-q5-k-xl-vision` / `vision-source` | RDNA projector; eight rows, context 32,768, prefill 512; upstream preset enables MTP, so prepare a bounded no-drafting override and qualify it |
| Embeddings | `embed` / `embedding` | `bfp16ebs8` / `source` | `xdna://0?columns=8`, fixed backing; 1–1024 normalized dimensions, default 256; at most 16 sequences in 128 slots, each rounded up to 8; pending 32 |
| Recognition | `transcription` / `streaming` | `original` / `source` | AMDGPU; English greedy, empty prompt, mono 16 kHz PCM16; at most 655,360 samples, four histories, 512 hypothesis tokens, pending 4 |
| Synthesis | `speech` / `streaming` | `english-three-voices` / `source` | AMDGPU; select `alba`, speed 1; mono 24 kHz PCM16, 1,920-sample blocks; input 4,096 tokens, chunks 50, request/batch capacities 4 |
| Image | `image` / `image-bounded-workspace` | `int8-convrot` / `source` | AMDGPU; initial 1024×1024, eight steps, text 512; workspace 805,306,368 bytes is not total memory |

Acquisition identities and access prerequisites:

- Qwen text/tokenizer: original tokenizer revision
  `1d4bf0f2ff6012fd82039f2fa52739d0dd7c60c0`; Unsloth GGUF and matching
  vision projector at `f1bfb127c64f7072bdd2cad55f258b9c8b2910fe`.
  These are Apache-2.0 declarations, not the existing Qwen4 deployment.
- Embedding BF16 checkpoint/tokenizer: Qwen revision
  `97b0c614be4d77ee51c0cef4e5f07c00f9eb65b3`, Apache-2.0. Native activation
  converts panels once; declared parameter estimate 808,069,120 bytes plus
  420 MiB temporary conversion staging excludes runtime overhead.
- Moonshine original F32 checkpoint/tokenizer:
  `f8e9dfd8c562c257c151a907b7b7f2fe8ff8511a`, MIT. Reference PCM and expected
  transcript are described in its overview; tolerance remains to be qualified.
- Pocket checkpoint: `7f364c05d1be3faf2b234cdbe4cbb68a026d4218`, CC BY 4.0;
  tokenizer `00eac05ed3d16bdc3f6b5d598874019c34a89214`; stock recordings
  `323332d33f997de8394f24a193e1a76df720e01a`. Alba is CC BY 4.0; Marius CC0;
  Anna CC BY 4.0. Do not fetch the fourth, noncommercial Jean voice. Publisher
  approval may be required; audio quality tolerance remains unqualified.
- Krea encoder/VAE/tokenizer: `98e0fe118d17c9e3547fbb2e25acdbae2cadf7c7`;
  Comfy-Org INT8 transformer: `1171f4dc7e325bf3734586942e737872506c73e1`.
  Krea 2 Community License and possible publisher terms/authentication apply.
  Geometry and reference/tolerance checks remain unqualified.

For the next feasibility attempt, propose one resident package, one active
request, one waiting request; text context 4,096, prefill 512, no drafting,
no retained checkpoint/session cache, max output 64, and one small vision
reference. These are **proposed adapter bounds**, not settings validated by
this run. Upstream card capacities above must not silently become the facade's
admission policy. Re-measure memory and coordinate compute before loading;
do not stop the existing deployment to make room.

## Resume condition

Expose the host's `/dev/accel/accel0` in the task container, permit read/write
access through its device policy and account groups, and recreate the container
if required. Then rerun native NPU activation and validate the required driver
interfaces/firmware. Do not assume fixing the mount proves NPU readiness.

Continue **step 1**, first inspecting/building the library-declared system pin
and proving a minimal native service adapter with actual execution. Resolve
and test every row's device path before expanding into feature implementation.
If the source boundary or driver support requires substantial new scope,
report it back to task 1085 rather than dropping a modality.

Only this evidence document changed. No tests were added or changed, so no
test-falsification record applies. No build/test result or native inference
success is claimed; dependency and implementation steps remain untouched.

## Recheck after host update — 2026-12-22

The user's host firmware/distro update is visible. Read-only host inspection
through `mm run --lock picard -- bash -c ...` at 05:56 UTC observed:

| Item | Updated observation |
| --- | --- |
| Host OS | Ubuntu 26.04.1 LTS, Resolute Raccoon |
| Host kernel | `7.0.0-48-generic`, `#48-Ubuntu SMP PREEMPT_DYNAMIC Wed Dec 2 13:12:37 UTC 2026` |
| Container OS | Ubuntu 24.04.5 LTS, Noble |
| GPU `amdgpu` srcversion | `2D617CF7524C5869599930A` |
| NPU `amdxdna` srcversion | `164AA59DE545F6F8216470A` |
| NPU firmware / VBNV | `1.1.2.65` / `RyzenAI-npu5` |
| Host NPU node | `/dev/accel/accel0`, `261:0`, `root:render`, `0660` with ACL |
| Host execution account | UID 1000 `caseymcc`; shell read/write checks now both true |
| Container NPU node | `/dev/accel` still absent |
| Container account | UID 1000 `ubuntu`, groups 1000, 44 (`video`), 991 |

Host memory snapshot: total 127,102,008 KiB, available 112,342,792 KiB
(about 107.1 GiB). GPU sysfs reported VRAM total 2,147,483,648 bytes,
used 188,350,464; GTT total 130,152,456,192 bytes, used 18,661,376.
These remain instantaneous inventory observations, not reserved or measured
device-accessible free memory. NPU-accessible memory remains unmeasured.

Repeated the same extracted, checksum-pinned native diagnostic:

```sh
mm lock status
mm run --lock gpu -- /mm/task/feasibility/wheel/hrx_loom-0.3.0.data/scripts/amdf-info --format=json --device=xdna --activate
```

It still passively discovers `amd.xdna.strix_halo.17f0_11` at PCI
`0000:f5:00.1`, but reports `result.complete: false`, `result.exit_code: 1`,
and `activation.create.error` with operation `device_create`, errno domain,
code **2**, message `native operation failed`. `/dev/accel` is absent in
the inference environment, so the host update has not removed the container
access blocker. The diagnostic's system memory pool capacity is now
130,152,456,192 bytes; no NPU allocation or execution was measured.
Host NPU activation was not attempted; host read/write permission alone
does not prove driver compatibility.

Logs are saved under `$MM_TASK_DIR/feasibility/resume-2026-12-22/` as
`host.txt` and `npu-activation.json`, with task attachments for both.
`mm lock status` again returned an empty `worker` object, so worker
version/release cannot be reported. Both locks were free before inspection
and released by their commands. No deployment was stopped or evicted.

Step 1 remains open. The required next action is to expose
`/dev/accel/accel0` to the task container with read/write permissions and an
allowing device policy, recreating the container if necessary. Re-run native
activation afterward; an accessible node still does not qualify the
driver interfaces, eight-column context, adapter boundary or any modality.
No code or tests changed in this recheck, so no build, test or falsification
result is claimed.

## Recheck after container device exposure — 2026-12-23

The container now has `/dev/accel/accel0` (`261:0`, `root:991`, `0660`);
the unchanged UID 1000 account belongs to group 991 and passes read/write
checks. The same checksum-pinned wheel diagnostic, under `mm run --lock gpu`,
now exits **0**, with `result.complete: true`. It creates and destroys the
Strix Halo device, reporting eight columns, six rows, fixed-full-array placement,
and time-sliced contexts with a maximum of eight columns. This is activation,
not learned inference or qualification of the wheel against the library.

Refreshed host inspection through `picard` still reports Ubuntu 26.04.1,
kernel `7.0.0-48-generic`, amdgpu srcversion `2D617CF7524C5869599930A`,
amdxdna srcversion `164AA59DE545F6F8216470A`, and NPU firmware `1.1.2.65`.
The container remains Ubuntu 24.04.5. Host memory at the snapshot was
127,102,008 KiB total, 107,837,764 KiB available (about 102.8 GiB).
GPU VRAM total/used was 2,147,483,648 / 188,350,464 bytes; GTT total/used
was 130,152,456,192 / 18,661,376 bytes. These are observations, not reservations.
No deployment was stopped to obtain them.

### Library-declared source build

Acquired the library-declared system revision
`0c6717c6e97a6c8a319599f48f15f7f888c1558f` and inspected its native service
headers, target declarations and fixtures. Its serving package group still
admits an adapter under `loom/src/loom/serve/arbiter_adapter`; no visibility
exception or upstream patch has been applied. Finite registration and native
call targets remain public. The separate private C ABI/source-overlay boundary
remains a candidate, not a completed adapter.

The acquired system archive has SHA256
`491d35ed527399bbab8dff7942da65b4e0d93230994921540310f2da45da12ec`.
The library archive has SHA256
`200aee85f81c4bb85098d47297ccb5aa470dff1c1311208773968792b73a9aca`.
Use immutable revisions when reacquiring; archive identities are recorded for
this acquisition, not promised as GitHub archive-format stability.

CMake's documented source build avoids a Bazel bootstrap for this check:

```sh
S="$MM_TASK_DIR/feasibility/system-library-pin"
B="$MM_TASK_DIR/feasibility/system-library-pin-clang-build"
cmake -S "$S" -B "$B" -GNinja \
  -DLIBHRX_BUILD=OFF -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=/opt/rocm/llvm/bin/clang \
  -DCMAKE_CXX_COMPILER=/opt/rocm/llvm/bin/clang++ \
  -DFETCHCONTENT_BASE_DIR="$MM_TASK_DIR/feasibility/system-library-pin-build/_deps"
mm run --lock builder -- cmake --build "$B" --parallel 8 --target \
  loom_tooling_target_amdgpu_serve_native_text_service_test \
  loom_tooling_target_amd_xdna_serve_source_embedding_service_test
```

Both targets built successfully, with CMake 3.28.3 and AMD Clang 22
(`roc-7.2.1`, commit `f58b06dce1f9c15707c5f808fd002e18c2accf7e`),
using the native AMDGPU and XDNA drivers. These binaries do not use the wheel's
compiler/runtime libraries. An initial GCC configure/build in
`system-library-pin-build` stopped on `-Werror=array-bounds` in
`runtime/src/iree/async/util/continuation.h:75`, inlined into
`iree_async_proactor_posix_submit_continuation`. It is preserved in the build log;
no warning suppression or source fix was used. The independent Clang build
succeeded without modifying upstream source.

The worker said `builder` is not managed on this host and continued without it.
The active project skill permits CPU builds/tests without a lock. Every device
test below held `gpu`; host inspections/probes held `picard`. Lock status
again returned an empty `worker` object, so version/release is unavailable.
All leases were released after the commands.

### Native driver/service fixtures and the new GPU allocation blocker

From the configured source/build roots above:

```sh
mm run --lock gpu -- env \
  LOOM_SERVE_TEST_MODEL_SOURCE="$S/loom/src/loom/serve/fixture/text/prepare.loom" \
  "$B/loom/src/loom/tooling/target/amdgpu/serve/native_text_service_test" \
  --gtest_filter=NativeTextRegistryTest.CompleteResponseNeedsOnlyFinalDeliveryCredit

mm run --lock gpu -- env \
  LOOM_SERVE_TEST_MODEL_SOURCE="$S/loom/src/loom/serve/fixture/embedding/prepare.loom" \
  LOOM_SERVE_TEST_DIRECT_STAGE_SOURCE="$S/loom/src/loom/tooling/target/amd/xdna/serve/testdata/resident_embedding.loom" \
  LOOM_SERVE_TEST_CHECKPOINT_STAGE_SOURCE="$S/loom/src/loom/tooling/target/amd/xdna/serve/testdata/resident_checkpoint.loom" \
  "$B/loom/src/loom/tooling/target/amd/xdna/serve/source_embedding_service_test" \
  --gtest_filter=SourceEmbeddingServiceTest.DirectDispatchReturnsCompactRaggedVectors
# Repeat the second command without --gtest_filter for its complete six-test suite.
```

The XDNA selected test passed, followed by **6/6 passing** in its containing
binary, with no skips. They exercise the AIE2P resident fixture kernel, original
input/index ordering, compact dimensions, checkpoint preparation, reconfiguration,
cancellation and retirement. The exact vector assertions include `[1,1,1,3]`,
`[6,3,2,3]`, and requested two-dimensional `[4,2]`. These are synthetic fixture
vectors, not Qwen embeddings or normalization evidence. These embedding fixtures
use their in-process HTTP test harness for admission: they establish native
compiler/device execution, **not** acceptance of the required native-call-only
adapter/facade path. No inference service or Python model process was launched.
No claim is made about the Qwen package's eight-column cohort or memory behavior.

The native GPU text test exited **1**, before producing its native result:

```text
native_service_test.cc:178: Expected: error code OK
Actual: PERMISSION_DENIED
runtime/src/iree/hal/driver/amd/fabric/memory.c:538
[memory_create] libamdf ERRNO status 0x00000001
byte_length=32768 minimum_alignment=4096 profile_ordinal=3
placement_kind=1 placement_node=0
```

The enclosing assertion at `native_service_test.cc:577` also failed because
advancement reported that error. The source allocation diagnostic observed
system-pool capacity 130,152,456,192 bytes and available 109,231,587,328 bytes.
That is an availability observation; the requested allocation failed, so it
does not establish an accessible GPU budget. NPU fixtures prove small fixture
allocations, not a measured free NPU budget.

`libamdf/src/platform/linux/host_memory.c:248` implements the NUMA bind with:

```c
unsigned long nodes = 1;
syscall(SYS_mbind, pointer, 32768, MPOL_BIND | MPOL_F_STATIC_NODES,
        &nodes, 2UL, 0UL);
```

A standalone C probe allocates an anonymous writable mapping, makes that same
call, prints the return/errno, and unmaps it. Built in the container with `cc`,
the identical binary produced:

```text
container: mbind(node=0,bytes=32768): result=-1 errno=1 (Operation not permitted)
host:      mbind(node=0,bytes=32768): result=0 errno=0 (Success)
```

The host invocation used `mm run --lock picard -- <probe>`, exclusively for this
prerequisite comparison. Container `/proc/self/status` reports `Seccomp: 2`,
`Seccomp_filters: 1`, `CapEff: 0000000000000000`. This is consistent with a
container syscall/security policy denial; the actual filter has not been
inspected, so seccomp specifically is not established as the sole cause.
No security policy, memory-placement code or upstream boundary was changed.
Host execution is not being substituted for the required container inference.

### Setup-only embedding acquisition

Using the **declared system pin's** `loom.model.fetch_main`, acquired the
library pin's `embedding` / `bfp16ebs8` / `source` selection into
`$MM_TASK_DIR/feasibility/packages/qwen3-embedding`. This was setup only.
A dedicated `fetch-venv` supplies `huggingface_hub==2.8.0`; its full package
versions are saved as `fetch-requirements.txt`. No Python model was executed.

```sh
PYTHONPATH="$S/loom/py" \
  "$MM_TASK_DIR/feasibility/fetch-venv/bin/python" -m loom.model.fetch_main \
  "$MM_TASK_DIR/feasibility/library/model/Qwen/Qwen3-Embedding-0.6B/model.json" \
  --preset=embedding \
  --output="$MM_TASK_DIR/feasibility/packages/qwen3-embedding"
```

The card and lock were published successfully. Observed SHA256 identities:

| Prepared file | SHA256 |
| --- | --- |
| `model.json` | `e7013528270181d5e6b4362c0cee64aabd0f301712f0c17f0b347100a03bd278` |
| `model.json.lock` | `db6a1e62bd8e54fcb741ba98b634a40b32c79afe41da6df7a34d7543ea88bd0c` |
| `parameter/model.safetensors` | `0437e45c94563b09e13cb7a64478fc406947a93cb34a7e05870fc8dcd48e23fd` |

The weight file is a link into this container account's Hugging Face cache;
future runs must check that its target remains available before using it.
No other matrix weights were acquired. No learned package was executed.

### Resume condition and evidence

Permit the required NUMA-node-0 `mbind` operation in the supplied task
container's security policy, recreating the container if required. Prefer a
policy scoped to required operations. Repeat the probe and GPU native fixture
before expanding adapter work. The preceding rechecks' missing-device resume
condition is resolved; recreating `/dev/accel` is no longer the requested fix.

Step 1 remains unticked: source linkability and native XDNA fixture execution
are demonstrated, but GPU native execution, the private adapter boundary,
the pinned learned-package pair and the complete modality paths remain
unqualified. No modality was removed or replaced. Continue the same step once
the observed allocation prerequisite is fixed.

Raw evidence persists under
`$MM_TASK_DIR/feasibility/resume-2026-12-23/`: host and activation output,
GCC/Clang configure/build logs, selected and full-suite test logs,
`mbind-probe.c`, the probe binary and container/host output, and setup records.
Relevant logs/source are attached on task 1141. Repeating the required findings
cross-post with `mm comment --task 1085 ...` again returned
`no task 1085 in arbiter-ai`; the correct destination remains unresolved.

Only this evidence document changed in ArbiterAI. No project or upstream tests
were added/changed, so no new-test falsification applies. The unchanged
upstream fixture results above are execution evidence, not falsification
claims. ArbiterAI builds, installed consumption and provider tests were not
run; no implementation or full qualification result is claimed.

## Recheck after scoped seccomp update — 2026-12-23

The user's update permits the required `mbind` operation in a fresh task
container. Repeated the original probe, unchanged:

```text
mbind(node=0,bytes=32768): result=0 errno=0 (Success)
```

The container still reports `Seccomp: 2`, `Seccomp_filters: 1`,
`Mems_allowed_list: 0` and no effective capabilities. Under `mm run --lock gpu`,
`NativeTextRegistryTest.CompleteResponseNeedsOnlyFinalDeliveryCredit` now passes
(one selected test, no skips). This resolves the preceding allocation blocker.

### Demonstrated source pair and private boundary

The working source pair is:

- `hrx-loom-library`: `8966651c36f2895cd53ac904e32954f9213a4c55`;
- its declared `hrx-system`: `0c6717c6e97a6c8a319599f48f15f7f888c1558f`.

This pair is demonstrated for the embedding selection below. The discussion's
different system pin is not being presented as compatible. The diagnostic
wheel remains independent of the execution proof.

Created a small **feasibility-only** source overlay at
`loom/src/loom/serve/arbiter_adapter/`, within the existing implementation
package group. Its `probe.c` exposes only:

```c
int arbiterLoomProbe(const char *card, const char *request,
                     void (*output)(const char *, size_t));
```

The consumer header includes only `<stddef.h>`. The implementation links native
host/device/pool ownership, the XDNA compiler target and HAL route, source-card
resolution, finite registration, embedding protocol and finite call/driver APIs.
It does not link the HTTP registration/router/test harness. It prepares a
registration, admits via `loom_service_finite_service_try_open`, advances the
serialized native owner, copies semantic output during the callback, closes the
call, drains service ownership, retires the registration and releases the device
group/host. This demonstrates an ordinary linkable native service path beyond
compiler linking or a service connection.

No existing upstream file or visibility rule was changed. Byte comparison with
the acquired system archive checked **15,985 original files**, with no changed
or missing original file. Only the four overlay files were added. The source
overlay, consumer, build declarations and build-toolchain workaround are retained
with this run's task evidence, rather than introduced as an unimplemented
production provider.

The maintainable integration candidate is therefore an Arbiter-owned private
C ABI target in this allowed source subtree, built reproducibly at this pair of
pins. It has no separately versioned upstream embedding-SDK stability promise.
Arbiter must maintain the wrapper against these internal contracts and retain
dependency notices. The pinned system uses Apache-2.0 WITH LLVM-exception;
the CXX parser dependency is MIT. A distributable dependency/license closure,
shared-library export policy, installation, dependency discovery and version
diagnostics remain step 2 work. The cold synchronous probe is not a production
concurrent owner: in particular, its release-error branch reports failure and
preserves dependencies until process exit. Production retryable retirement,
admission, cancellation and shutdown belong to the ownership steps.

### Additional toolchain prerequisite

The library's source programs contain C++ providers. The first probe, using the
previous fixture build, failed during preparation:

```text
tooling/input/format.c:92: UNIMPLEMENTED;
input format 'cxx' is not linked into this tool
```

Enabled upstream's `-DLOOM_IMPORT_CXX=ON`, which acquires its locked semantic
parser:

```text
benvanik/cplusplus f7148eebbb18079babd42decb1cd9936b0370b2d
archive SHA256 cbde54d09095806149b18a0af4ebd54ac52b8e4dbc500aa858f056025bca458a
```

AMD Clang 22 then crashed with exit **139** while instantiating ranges in
`ast_rewriter_instantiate.cc:1089` and `ast_rewriter_pending_body.cc:416`.
No source patch or warning suppression was applied. The already installed
Clang 24 compiled the first failing translation unit successfully:

```text
/opt/emsdk/upstream/bin/clang++
clang 24.0.0git, llvm-project 83ee07799c341b60965f07892f7bb3d175da05be
target x86_64-unknown-linux-gnu
```

A `CMAKE_PROJECT_INCLUDE` hook defers setting **only** `iree_cxx_parser`'s
`CXX_COMPILER_LAUNCHER` to a script that substitutes this Clang 24 executable.
The parser uses C++23 and the container's libstdc++ 13; the runtime and importer
bindings continue to use AMD Clang 22. This build succeeds. This narrowly scoped
build workaround is recorded, not an upstream source fix or a supported
arbitrary-toolchain claim. A clean unified-toolchain setup remains to be selected
and validated during packaging.

Reproduction in the persistent feasibility directories:

```sh
S="$MM_TASK_DIR/feasibility/system-library-pin"
B="$MM_TASK_DIR/feasibility/system-library-pin-clang-build"
E="$MM_TASK_DIR/feasibility/resume-2026-12-23-seccomp"
# Copy the evidence's BUILD.bazel, probe.h, probe.c and main.cpp into:
# "$S/loom/src/loom/serve/arbiter_adapter/"
cmake -S "$S" -B "$B" -DLOOM_IMPORT_CXX=ON \
  -DCMAKE_PROJECT_INCLUDE="$E/parser-toolchain.cmake"
mm run --lock builder -- cmake --build "$B" --parallel 8 \
  --target loom_serve_arbiter_adapter_native_probe
```

The initial configure/compiler options and pinned dependency cache are those
recorded in the preceding section. The hook and launcher in the evidence use
this worker's absolute paths. Step 2 must turn this feasibility setup into
portable, pinned dependency tooling.

### Real NPU execution through a C++17 consumer

The prepared card, acquisition lock and checkpoint identities remain those
recorded above. Explicit selection is `embedding` / `embed` / `bfp16ebs8` /
`source`, device `xdna://0?columns=8`, fixed backing. The probe uses:

| Bound | Executed setting |
| --- | --- |
| Resident packages | 1 |
| Outstanding requests, including active | 1; no additional waiting credit |
| Retained executable variants | 0 |
| Shared host workers | 4 |
| Input | Three reference strings, 23 tokens total |
| Rounded token slots | 16 + 8 + 8 = 32 of the package's 128 |
| Output | Three ordered vectors, 1,024 dimensions each |
| Concurrent device work | One native cohort |

This one-cohort probe does not test the 128-slot boundary or every supported
dimension. Those remain embedding integration and qualification work.

The request is:

```json
{
  "model": "probe",
  "input": [
    "A small embedding model for document retrieval.",
    "The library is open on Saturday.",
    "Bonjour, le monde."
  ],
  "dimensions": 1024,
  "encoding_format": "float"
}
```

An earlier probe request omitted `model` and correctly failed
`INVALID_ARGUMENT: model and input are required` after native preparation.
The corrected request succeeds. No facade behavior is inferred from this
native protocol validation.

Compiled the consumer separately, without upstream include directories:

```sh
mm run --lock builder -- g++ -std=c++17 -Wall -Wextra -Werror \
  -c "$E/main.cpp" -o "$E/consumer-cxx17.o"
```

Linked that object with the probe library and its native dependency closure
using the generated Ninja link invocation, replacing only the consumer object
and output path. The exact argument vector is saved as
`consumer-link-command.json`. This is a real separately compiled C++17 consumer;
it is **not** the later installed `find_package(arbiterAI)` acceptance check.

Before entering Loom, the consumer installs an additional process-local seccomp
filter returning `EPERM` for `socket`, `connect`, `execve` and `execveat`.
Filter installation failure exits before inference. It then invokes the C ABI:

```sh
mm run --lock gpu -- "$E/consumer-cxx17" \
  "$MM_TASK_DIR/feasibility/packages/qwen3-embedding/model.json" \
  > "$E/isolated-embedding-response.json"
```

Execution exits **0**. Three kernels compile/bind; three ordered vectors are
returned, and the call, service, model, device group and host retire. No
`loom-serve`, HTTP inference, inference subprocess, Python model execution or
cloud credential participates. The filter demonstrates denial of new sockets,
connections and executable launches; a full qualification harness and network
namespace isolation have not been built.

Compared the resulting F32 values offline with the **unchanged** library pin's
`test/reference.json` and `test/publisher.f32`. The publisher reference SHA256 is
`1aad091167fdfd25115c82e295ded9ea25cdceb8ef6da772f3e414ce6844e3a6`.
Its minimum cosine is 0.995 and absolute unit-norm tolerance is 0.000002.

| Index | Publisher cosine | L2 norm | Exact native regression SHA256 |
| --- | --- | --- | --- |
| 0 | 0.9992806734659534 | 1.0000000387867494 | `ed03ec385a543076e3b23f9e631c9e70bf802f63b231ea04a4ca6ac0640cc4ad` |
| 1 | 0.9992636265226438 | 1.0000000445381365 | `e7395a6556f5e833018c5cdf0688f7ca36f5d562b54abe0307f03fafbab3041d` |
| 2 | 0.9982722680432607 | 1.0000000022206401 | `be7582489c6cf40874004375cce819902f134b3c40186bfb51097b217557241d` |

All three exact native regression hashes match. `prompt_tokens` and
`total_tokens` both equal **23**, matching the pinned reference token counts.
This is a learned-model numerical check, not merely nonempty output.

### Current memory and host observations

Host OS/kernel, GPU/NPU module identities and firmware remain the updated values
in the preceding section. The host snapshot in this run reports
104,414,020 KiB available RAM (about 99.6 GiB) out of 127,102,008 KiB.
GPU VRAM total/used is 2,147,483,648 / 188,350,464 bytes, and GTT
total/used is 130,152,456,192 / 18,661,376 bytes. Container OS remains Ubuntu
24.04.5. Both wheel diagnostics activate and destroy their devices successfully;
they still do not establish source-pair inference compatibility.

The learned native NPU probe observes **1,252,667,392 bytes** committed/reserved
in its fixed native pool before retirement, including a **444,596,224-byte**
workspace subset. These are actual allocated device-accessible pool extents,
not a total process peak or an upper memory limit. Host/compiler/driver costs
are additional; the workspace must not be added to its containing pool total.

The source-built XDNA HAL explicitly returns
`UNAVAILABLE: XDNA device does not support sample_observation` for a device
memory observation request. Consequently device-accessible **free** memory
remains unavailable: neither the host's available RAM nor the diagnostic's
130,152,456,192-byte system-pool capacity is relabeled as a free NPU budget.
This does not prevent actual allocation/execution. Production reporting must
preserve this unavailable state. The fixed-pool probe has no total-memory cap;
the executed package/request bounds above and measured footprint are the
feasibility evidence, not a memory guarantee.

Device executions held `gpu`; host inspection held `picard`. The worker again
reported that `builder` is unmanaged and continued without it, as allowed for
CPU builds by the active project skill. `mm lock status` shows no remaining
leases and an empty worker metadata object (version/release unavailable).
The running deployment was not stopped or evicted.

### Paths for the remaining modalities and acquisition prerequisites

At the **library-declared system pin**, rechecked the native contracts:

| Modality | Native path | Feasibility evidence this run |
| --- | --- | --- |
| Text/streaming | `loom_serve_text_service_try_open`, detached text stream, shared runtime owner | Requested native GPU fixture passes |
| Vision | Text service's finite image component and upstream media policy | AMDGPU media target links; `MediaExecutionTest.RaggedCohortConditionsPackedAndIsolatedTextChunks` passes |
| Recognition | `try_open_recognition` or owned finite transcription/consumer | AMDGPU stream target links; `SourceRecognitionStreamTest.FinalPacketSurvivesSlotReuseAndModelDestruction` passes |
| Synthesis | `loom_serve_speech_service_try_open`, native waveform stream | AMDGPU speech target links; `Parameters/SourceSpeechServiceTest.NativeCreditAndFinalOutputHaveIndependentOwners/0` passes |
| Image generation | `loom_serve_image_service_try_accept`, native consumer receipt and PNG encoding | AMDGPU image target links; `ImageNativeOwnershipTest.NativeProjectionAndPressurePreserveCallerOwnership` passes |
| Embeddings | Public finite registration/service/native-call APIs | Learned Qwen package passes the C ABI/reference check above |

The unchanged upstream fixture tests each ran one selected test without skips.
Some fixture setup retains upstream HTTP test-harness infrastructure; they are
not being presented as native-only learned-package qualification. The image
ownership test uses synthetic generation. The first vision command selected
the wrong suite and ran zero tests; it is retained as an invalid attempt.
The corrected suite selection above ran and passed one test. No zero-test run
is counted as evidence.

Built the four additional native modality targets with:

```sh
mm run --lock builder -- cmake --build "$B" --parallel 8 --target \
  loom_tooling_target_amdgpu_serve_source_recognition_stream_test \
  loom_tooling_target_amdgpu_serve_source_speech_service_test \
  loom_tooling_target_amdgpu_serve_image_service_test \
  loom_tooling_target_amdgpu_serve_source_text_media_test
```

The exact fixture invocations, including source paths and filters, are in the
attached `native-*-test.log` files. These paths reuse the source services, model
policies and tokenization. No missing native modality boundary or missing-kernel
port has been established by this investigation; learned GPU package behavior
still needs qualification.

Ran the matching pinned setup fetcher with `--preset=<selection> --dry-run
--json --no-input` for every matrix selection. Text `target-only`, `vision`,
`embedding`, and recognition `streaming` plans resolve successfully. These are
acquisition plans, not downloaded/verified model executions. The remaining
two plans stop explicitly:

```text
kyutai/pocket-tts: action_required, reason=gate, account=null
krea/Krea-2-Turbo: action_required, reason=gate, account=null
```

The worker needs publisher-approved Hugging Face setup access or locally
provisioned assets matching the pinned locks. An asynchronous task question
requests that access without asking for tokens in task text. No publisher
terms were accepted automatically, no fourth Pocket voice was acquired, and
no other matrix weights were downloaded in this run. These are preparation
prerequisites for the remaining steps, not authorization to drop modalities.

### Step-1 outcome and retained evidence

Step 1 now establishes a narrow maintainable source-overlay boundary and one
actual learned native modality, with native GPU fixture execution and a credible
native interface for every remaining matrix row. Proceed to **step 2 only** in
the next run. Package approvals, portable dependency setup, actual GPU learned
execution, all facade/lifecycle/control translations, installed consumption,
full-model qualification and CI remain open. This evidence does not advertise
any ArbiterAI Loom capabilities.

Files persist under
`$MM_TASK_DIR/feasibility/resume-2026-12-23-seccomp/`: source overlay, separate
C++17 consumer, compiler launcher/hook, source-integrity result, build logs,
device and host observations, acquisition plans/errors, native fixture logs,
native request output and reference comparison. The source/evidence archive and
principal logs are attached to task 1141. Findings are also posted to **idea
1085**, now identified as the correct destination, rather than a task endpoint.
The complete archive is attachment **4497**, `step1-native-evidence.tar.gz`,
SHA256 `3867e0b5b618afbdd68b8810efe1bcec74d53bbc3f62fd88da81a2c1a417e1da`.
Principal attachments are reference report **4493**, native execution **4494**,
host snapshot **4495**, GPU text fixture **4496**, and parser crash **4498**.

Only this evidence document changes in ArbiterAI. No project or upstream tests
are added or changed, so no new-test falsification recipe applies in this run.
Unchanged upstream tests and offline comparison to their immutable publisher
reference are feasibility observations. ArbiterAI builds/tests and the installed
consumer check remain unrun at this documentation-only step; default build
inputs are unchanged. No feature-completion claim is made.
