# Sherpa packaged ONNX Runtime stack metadata (#1153)

## Audit status

Step 1 only, on baseline `6c4cb62733d53724b0918e70fbbfce18fe3bce60`.
No port, provider, public API, linker option or production artifact has changed.
This is missing stack metadata; this audit asserts no memory-corruption exploit.
Fresh builds, regression checks, installed consumer, inference, CI and cache
restoration remain for subsequent task steps.

The fetched reference `r57804-task-step15-evidence-onnx-stack.txt` contains
`GNU_STACK RWE` for #1141's installed-library example, `RW` for its separate
native DSO, and membership of `QgemmU8S8KernelAvx2.S.o`. It contains no warning
transcript. The independent warning record is
`docs/active-requests-progress-evidence.md:220`. Neither #1141's branch nor the
previously reported build `209.65dd8be` (2026-12-21) proves a fresh build of main.
The five executables present during this audit also have `GNU_STACK RWE`; they
are retained baseline artifacts, **not fresh builds performed by this task**.

Large audit inputs/results are in evidence reference
`task1153-step1-onnx-stack-audit` (see replay commands below).

## Pinned artifact and replacement search

Sherpa tag `v1.10.39` resolves to
`cbe07ac1b6a933910bd6d5c44282116027199135`.
Its `cmake/onnxruntime.cmake` selects
`cmake/onnxruntime-linux-x86_64-static.cmake` for Linux x86_64, static, CPU.
That file downloads and installs the prebuilt archive; patching Sherpa assembly
would not rebuild ONNX Runtime.

Distributor: `csukuangfj/onnxruntime-libs`, release `v1.17.1`.

| Identity | Value |
| --- | --- |
| ZIP | `onnxruntime-linux-x64-static_lib-1.17.1-glibc2_17.zip` |
| ZIP SHA256 (upstream pin and downloaded bytes) | `b646beeb983de843a267096d4457d832f93089f5e7264fd54b48cff207cb2068` |
| `lib/libonnxruntime.a` SHA256 inside ZIP | `897c9265b69a036865c607c95f69feb5267ef337ce14345940133e8bf3798e2d` |
| Installed release and debug SHA256 | same as ZIP's archive, both byte-identical |
| Archive size / members | 82,415,210 bytes / 761 members, 704 unique names |
| Installed Sherpa identity | `1.10.39#0:x64-linux` |
| Installed vcpkg ABI | `31031ddde5ad149c468322819918338edccc81c499d7ee6e60158add51869b7f` |

All 761 members are ELF64 little-endian x86-64 relocatable objects. Of these,
724 have a zero-sized `SHT_PROGBITS` `.note.GNU-stack` with flags **0**,
37 have no declaration, and **zero** have an explicit executable declaration.
The complete `readelf -W -S` outputs and independent numeric ELF section-flag
inventory are retained. Both archive variants were inventoried separately.

All five other same-version Linux x64 static distributor assets were downloaded
and inspected, not merely inferred from their filenames:

| Compiler variant | ZIP SHA256 | Members / missing notes |
| --- | --- | --- |
| gcc-8 | `44377e9b7eef618afd10216a597a4d2a09a74727cbc5bdd7d86ca2b6e00a28cb` | 761 / 37 |
| gcc-9 | `a70709e43d40d89d0aa5a85da28b7b8d26db75fcdd288132968e422238692079` | 761 / 37 |
| gcc-10 | `ba6651fece459857eb5d05ea3a6e579107b77f460db7c11df8f4a8bd4570572b` | 761 / 37 |
| gcc-11 | `ff8dfa8beeb0b1445952b414279472f4123d1d6b1a2fab4f2631fcf076b4906f` | 761 / 37 |
| gcc-13 | `74ff63fd70647cc74eda3735db9798f419c390bd8f72bc426bb4ca3fe925de8d` | 761 / 37 |

Each has the identical missing-member set below. The release's `-patched`
Linux x64 assets are shared/GPU distributions, not a corrected static drop-in.
No corrected compatible static replacement was found among these same-version
assets; there is no reason to broaden this change into a provider upgrade or
an ONNX source build.

## Complete affected inventory and source rationale

ONNX Runtime tag `v1.17.1` resolves to
`8f5c79cb63f09ef1302e85081093a3fe4da1bc7d`. Each member below corresponds to
the same filename without `.o` under `onnxruntime/core/mlas/lib/x86_64/`
at that commit. The audit includes their recursive local include closure:
37 assembly files plus 17 headers. Source and original object SHA256 values
are retained in `source-reassembly.json` and `member-metadata.json`.

```text
QgemmU8S8KernelAmx.S.o
QgemmU8S8KernelAmxCommon.S.o
ConvSymKernelAvx512Core.S.o
QgemmU8X8KernelAvx512Core.S.o
QgemvU8S8KernelAvx512Vnni.S.o
QgemvU8S8KernelAvx512Core.S.o
TransKernelAvx512F.S.o
SpoolKernelAvx512F.S.o
SconvKernelAvx512F.S.o
SgemmKernelAvx512F.S.o
DgemmKernelAvx512F.S.o
ErfKernelFma3.S.o
TanhKernelFma3.S.o
LogisticKernelFma3.S.o
TransKernelFma3.S.o
SconvKernelFma3.S.o
SgemmKernelFma3.S.o
DgemmKernelFma3.S.o
ConvSymKernelAvx2.S.o
QgemmU8X8KernelAvx2.S.o
QgemvU8S8KernelAvxVnni.S.o
QgemmU8U8KernelAvx2.S.o
QgemvU8S8KernelAvx2.S.o
QgemmU8S8KernelAvx2.S.o
SoftmaxKernelAvx.S.o
SpoolKernelAvx.S.o
SconvKernelAvx.S.o
SgemmTransposePackB16x4Avx.S.o
SgemmKernelM1TransposeBAvx.S.o
SgemmKernelM1Avx.S.o
SgemmKernelAvx.S.o
DgemmKernelAvx.S.o
SpoolKernelSse2.S.o
SconvKernelSse2.S.o
SgemmTransposePackB16x4Sse2.S.o
SgemmKernelSse2.S.o
DgemmKernelSse2.S.o
```

The GEMM/GEMV and packing kernels use stack slots for arguments, saved registers,
matrix padding and mask values. The convolution/pooling kernels use arguments
and saved registers and call named filter/postprocessing functions in text.
The activation/transcendental kernels use vector arithmetic and, for Erf,
stack scratch buffers. `QgemmU8S8KernelAmxCommon.S` defines instruction-encoding
macros and emits no allocated bytes. The VNNI/AMX `.byte` macros encode
instructions in the assembled text; they do not generate instructions on the
runtime stack. `asmmacro.h` emits function entries and assembly-time iteration.
There are no nested-function trampolines or transfers to stack memory.

As a check that these sources describe the distributed kernels, all 37 were
reassembled using GCC 13.3.0 / GNU binutils 2.42:

```sh
gcc -c -mavx512f "$source" -o "$disposableObject"
```

Every allocated section's contents match the corresponding original member
byte for byte (`.text`, `.data`, `.bss`); all 37 comparisons passed. Disassembly
has 579 direct unconditional calls/jumps and zero indirect calls/jumps.
Ordinary function returns use the normal call stack. The reviewed source stack
accesses and control transfers are retained in `source-stack-review.txt`,
`source-control-flow.txt`, and `kernel-disassembly.txt`. These observations
support a non-executable stack annotation for this exact member/artifact set;
they do not authorize clearing explicit executable requirements elsewhere.

## Chosen repair boundary and disposable feasibility check

Use the custom port's **package staging area**, after installation and before
vcpkg packages it. Gate on Linux, x64 and static linkage. Pin the original
archive identity and complete audited member set; fail on changed/missing
artifacts, duplicate audited assembly members, unsupported input, inspection/tool errors,
unexpected missing declarations or any explicit executable-stack requirement.
Handle both `lib/libonnxruntime.a` and `debug/lib/libonnxruntime.a` (respect an
explicit release-only/debug-only vcpkg build selection). Bump the port version.
Do not export `-z noexecstack` or suppress warnings.

The disposable prototype used these operations for exactly the 37 members:

```sh
objcopy --add-section ".note.GNU-stack=$emptyFile" \
  --set-section-flags .note.GNU-stack=noload,readonly "$member"
ar rDs "$disposableArchive" "$member1" ... "$member37"
ranlib -D "$disposableArchive"
```

Verification exited 0:

```text
PASS: 37 exact object roundtrips; 724 unchanged objects; 761 members in original order; all stack notes present; archive index readable
PASS: archive index symbol/member entries and order identical
```

For every changed member, `objcopy --remove-section .note.GNU-stack` on a
second disposable copy reproduced the **entire original object byte for byte**.
This checks code, data, relocations and symbols, including non-allocated
sections, beyond the source-reassembly comparison. All other member bytes are
unchanged, compared by occurrence and position: unaffected C++ objects have
duplicate basenames, while all 37 audited assembly names occur exactly once.
An initial scratch inventory assertion incorrectly assumed all 761 names were
unique and failed; the corrected audit explicitly checks 704 unique names.
`ar t` order is identical, `nm --print-armap` succeeds and its index
symbol/member entries and order are identical. Prototype archive SHA256:
`9414c60f20c925ac207697498d0fa2dcf573c84da9c645ddfc7f3f4d4cb115f0`.
The implementation must enforce these preservation checks, rather than rely
only on this one experiment. No production archive was modified.

## Replaying the audit

```sh
mm ref get task1153-step1-onnx-stack-audit
mkdir -p "$MM_TASK_DIR/replay"
tar -xzf /refs/task1153-step1-onnx-stack-audit/audit.tar.gz \
  -C "$MM_TASK_DIR/replay"
# Scripts resolve their inputs relative to $MM_TASK_DIR/audit.
# To rerun without overwriting this run's retained inputs:
export MM_TASK_DIR="$MM_TASK_DIR/replay"
mm run --lock builder -- python3 "$MM_TASK_DIR/audit/assemble-audit.py"
python3 "$MM_TASK_DIR/audit/inventory-audit.py"
python3 "$MM_TASK_DIR/audit/metadata-prototype.py"
python3 "$MM_TASK_DIR/audit/check-alternatives.py"
```

All four commands above exited 0 with the final audit scripts. The alternative-asset check
downloads the five public ZIPs when absent and records their identities.
The prototype compares all 761 member occurrences, including repeated basenames.
`builder` is unmanaged on this host; `mm run` reported that fact and proceeded,
consistent with the mastermind skill's CPU-build policy. No GPU or performance
measurement was used.

These are audit experiments, not newly committed regression tests. Production
regression assertions and their original-artifact/fail-closed falsification
belong to step 2; no source-branch unit test was added in step 1.
