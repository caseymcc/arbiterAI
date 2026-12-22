# Loom native feasibility — task 1141, step 1

Status on 2026-12-22: **blocked before implementation**, including after the
host update (see the recheck below). The required Strix
Halo NPU cannot be opened from the supplied project container. Step 1 remains
open: no learned model or native modality has been executed, no compatible
SDK/library/adapter pair has been qualified, and no provider support is claimed.
No weights were acquired and the existing deployment was not stopped or evicted.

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
