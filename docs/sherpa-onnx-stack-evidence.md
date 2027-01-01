# Sherpa packaged ONNX Runtime stack metadata (#1153)

## Final status

All six steps are complete, on baseline
`6c4cb62733d53724b0918e70fbbfce18fe3bce60`. The custom port is `1.10.39#1`.
The audited package-staging repair annotates 37 assembly members in each ONNX
archive, preserving code, data, relocations, symbols and archive membership/index.
Provider defaults, provider code, public APIs and exported linker options are
unchanged. This is missing stack metadata; no memory-corruption exploit is asserted.

Fresh default-provider Debug/Release builds, five explicit executables per
configuration and installed C++17 facade consumers have present `GNU_STACK RW`.
The Linux CI entry point checks both archives, all five executables and the
installed consumer's actual Sherpa/ONNX closure. Original artifacts fail the
regressions; fail-closed inputs and narrow source-mutation falsifications are
recorded below. Real CPU inference passes. The normal suite reports 1,030 passed,
324 skipped and zero failures out of 1,354 tests. An independent Sherpa-OFF build
keeps llama ON and passes its targeted tests without ONNX.

Step 6 proves same-environment cache invalidation, ordinary cache-only restoration
of all 27 package files and independent Debug/Release consumer relinks using the
restored package. No scoped validation remains open. Earlier numbered sections
retain each run's historical qualifications and then-pending work; the final
step closes those pending items. Large logs/binaries are task evidence references,
not repository files.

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

## Step 2: executable regression harness and original consumer failure

`scripts/checkSherpaStack.py` is an explicit Linux x86_64 inspection command;
it introduces no CMake/platform dependency until invoked. `archives` checks both
package locations by default, with `--build-type release` / `debug` for vcpkg's
single-variant selections. It cross-checks `ar t` and `readelf -W -h -S` by member
occurrence/order, checks a readable nonempty archive index with `readelf -W -c`,
requires the known 761/704 inventory and all 37 audited names
exactly once, and requires empty, zero-flag stack notes on **all** objects.
Thus it rejects the original archive independently of linker defaults.
`elf --build-dir` enumerates the five required artifacts explicitly; `--consumer`
adds the installed executable, and `--file` supports individual inspections.
It requires ELF64 little-endian x86-64 EXEC/DYN and exactly one `GNU_STACK RW`.
Missing artifacts/headers, unsupported output, failed tools, empty output and
even exit-zero inspection warnings fail closed. Nothing rewrites an input.

The independent fixture at `tests/installedSherpaStack` uses C++17 and
`arbiterAI::arbiterai`, the vcpkg toolchain, explicit dependency discovery and a
GNU linker map. It requires Sherpa and llama enabled. It initializes the facade
with an owned empty model configuration and disabled remote sync, then checks
`UnknownModel` from facade transcription. **This is a link/runtime fixture, not
an ONNX inference smoke test.** It needs no model, network, GPU or stack override.
The initial attempt to initialize a directory without a model JSON returned
`InvalidRequest`; the fixture now writes `{"models":[]}`, matching the existing
owned empty-config support.

Replay from `/app`, using a **new output directory** (`$out` here is the
recorded path; choose another for a new run):

```sh
out="$MM_TASK_DIR/stack-step2"
mm run --lock builder -- cmake --install build/linux_x64_debug \
  --prefix "$out/original-install"
mm run --lock builder -- cmake -S tests/installedSherpaStack \
  -B "$out/original-consumer" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_MANIFEST_MODE=OFF \
  -DVCPKG_INSTALLED_DIR=/app/build/linux_x64_debug/vcpkg_installed \
  -DVCPKG_TARGET_TRIPLET=x64-linux \
  "-DCMAKE_PREFIX_PATH=$out/original-install" \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
mm run --lock builder -- cmake --build "$out/original-consumer" --verbose -j 2
mkdir "$out/run-config"
"$out/original-consumer/installed_sherpa_stack_consumer" "$out/run-config"
python3 scripts/checkSherpaStack.py archives \
  --package-root build/linux_x64_debug/vcpkg_installed/x64-linux
python3 scripts/checkSherpaStack.py elf --build-dir build/linux_x64_debug
python3 scripts/checkSherpaStack.py elf \
  --consumer "$out/original-consumer/installed_sherpa_stack_consumer"
readelf -W -l "$out/original-consumer/installed_sherpa_stack_consumer"
```

Install/configure/build/run all exited **0**. The three regression invocations
each exited **1**, respectively with all 37 missing declarations in **each**
archive, all five executable-stack artifacts, and:

```text
FAIL /mm/task/stack-step2/original-consumer/installed_sherpa_stack_consumer: executable GNU_STACK (flags=RWE)
```

The direct `readelf` invocation exited 0 and found:

```text
GNU_STACK 0x000000 0x0000000000000000 0x0000000000000000 0x000000 0x000000 RWE 0x10
```

GCC 13.3.0 / GNU ld 2.42 freshly reproduced the original warning:

```text
/usr/bin/ld: warning: QgemmU8S8KernelAvx2.S.o: missing .note.GNU-stack section implies executable stack
/usr/bin/ld: NOTE: This behaviour is deprecated and will be removed in a future version of the linker
```

The map's **included-to-satisfy-reference** section (not merely `LOAD` lines)
proves the closure:

| Map line | Included member | Referencing object/symbol |
| --- | --- | --- |
| 3 | `libarbiterai.a(arbiterAI.cpp.o)` | consumer / facade constructor |
| 55 | `libarbiterai.a(sherpaOnnx.cpp.o)` | facade / `SherpaOnnx::SherpaOnnx()` |
| 3261 | `libsherpa-onnx-c-api.a(c-api.cc.o)` | provider / `SherpaOnnxDestroyOnlineStream` |
| 3607 | `libonnxruntime.a(onnxruntime_c_api.cc.o)` | Sherpa C API / `OrtGetApiBase` |
| 4721 | `libonnxruntime.a(QgemmU8S8KernelAvx2.S.o)` | ONNX AVX2 dispatch / `MlasGemmU8S8CopyPackAAvx2` |

The compile database records `-std=c++17`. The full verbose link command includes
the Sherpa/ONNX archive group and no stack override. The library being installed
is the unchanged retained input, **not a fresh rebuild of this branch**:

| Artifact | SHA256 |
| --- | --- |
| Original build, installed and step-1 retained `libarbiterai.a` (all identical) | `e681a4798db6a610c0e85764a30a10fb13d0135a683b800da541a40d4ebc852d` |
| Fresh step-2 consumer | `3fdc2829f90ddf183175530d57219db2ebe7c6e72a4f82cbc16c5d0fc2d1a707` |
| Complete consumer map | `d80d0feaf54e3d87480e8e29e00ab10aba7ea47b1eec6aa71034f6527daac350` |

Both original ONNX archives retain the step-1 SHA256 `897c9265...3798e2d`.
The five application artifacts remain qualified as pre-existing baseline
executables. Only the standalone consumer was freshly compiled/linked here.
No export adjustment was needed.

## Step 2 falsification and fail-closed evidence

These are external archive/ELF metadata assertions. There is no ArbiterAI source
branch producing the packaged assembly notes or ELF stack headers to mutate.
The falsification is artifact-based: first the actual original archives and
fresh consumer above, then narrowly altered disposable copies. No new parser
or control-flow **unit tests** were added; the evidence runner exercises the
inspection CLI with real artifacts and controlled tool failures. No source
mutation was made or committed.

The step-1 reversible repair prototype, SHA256 `9414c60f...cb115f0`, was copied
to disposable release/debug package paths. The `archives` check exited **0** for
both together and each single-variant selection, reporting 761 non-executable
notes and 37 unique audited kernels. This validates the harness's positive case;
it is **not** a corrected installed port/package or a final consumer pass.
`elf --file /bin/true` also exited 0 with a present `GNU_STACK RW`.

Each negative case below exited **1** with the named assertion diagnostic. Names
select corresponding commands/logs in `fail-closed-commands.json`.

| Test | Narrow disposable change / command input | Failure diagnostic |
| --- | --- | --- |
| `missing-note` | `objcopy --remove-section .note.GNU-stack` on the prototype's `QgemmU8S8KernelAvx2.S.o`, then `ar rDs` | that member: `missing .note.GNU-stack` |
| `executable-note` | set only that member's note flags to `code,readonly`, then `ar rDs` | `explicit executable .note.GNU-stack (flags=X)` |
| `missing-kernel` | rename only that member's long-name-table entry from `Qgemm...` to `Xgemm...` | required member: `expected exactly once, got 0` |
| `missing-index` | replace just that kernel with `ar rDS`, omitting the archive index | readelf exit-zero error: `unable to dump the index as none was found` |
| `duplicate-kernel` | `ar qD` appends that member | `762 members/704 unique; expected 761/704` |
| `corrupt-archive` | archive signature plus truncated header | tool `file format not recognized` |
| `missing-debug` | omit debug archive in a default both-variant inspection | `missing required artifact` for `debug/lib/libonnxruntime.a` |
| `missing-artifact` | nonexistent `--file` | `missing required artifact` |
| `missing-five` | nonexistent `--build-dir` | **five** individual required-artifact failures |
| `missing-stack` | change only `/bin/true`'s PT_GNU_STACK type to PT_NULL | `expected one present GNU_STACK, got 0` |
| `executable-stack` | set only that header's flags to 7 | `executable GNU_STACK (flags=RWE)` |
| `unsupported-elf` | change only ELF `e_machine` to AArch64 | `unsupported/missing ELF header` |
| `corrupt-elf` | truncate ELF header to 40 bytes | readelf `Failed to read file header` |
| `missing-tool` | nonexistent `--readelf` | `cannot run` |
| `failed-tool` / `failed-ar` | `/bin/false` as inspector | `inspection failed`, `exit=1` |
| `empty-tool` | `/bin/true` as inspector | `empty inspection output` |
| `warning-tool` | wrapper emits stderr then executes the real readelf | `inspection failed`, `exit=0; stderr=controlled-inspection-warning` |

The complete artifact-falsification runner exited **0**, after checking every
expected nonzero exit and diagnostic. Originals and production archives were
not edited. An initial duplicate-case setup used `ar qDs`, which replaced
rather than appended on this toolchain; the final recorded case uses `ar qD`
and verifies the actual 762-member assertion. During harness development,
`readelf -h -S` was observed to print `Number of section headers:` instead of
`There are ...`; the final completeness check uses that header and passes the
real prototype.

Evidence reference `task1153-step2-stack-regression` retains the full commands,
separate stdout/stderr and exit statuses, replay scripts, compile database,
consumer binary/map, artifact identities and mutation recipes. To inspect:

```sh
mm ref get task1153-step2-stack-regression
tar -xzf /refs/task1153-step2-stack-regression/step2.tar.gz \
  -C "$MM_TASK_DIR"
```

The evidence-only `record.py` and `fail-closed.py` use the recorded absolute
`/mm/task/stack-step2` paths; adjust their `root` when replaying elsewhere.
`record.py` needs a new `run-config` directory and a relink to reproduce the
warning. `fail-closed.py` needs the step-1 prototype under `/mm/task/audit`;
it reconstructs disposable cases from that prototype and the host's `/bin/true`.
Large binary copies are excluded from the evidence where they are reproducible
from the existing step-1 reference. Fresh corrected build/test/inference/cache
results remain for steps 3–6.

## Step 3: package-staging repair and identity

`vcpkg/custom_ports/sherpa-onnx/repairOnnxStack.py` runs after
`vcpkg_cmake_install()` only for Linux, x64, static linkage. The port discovers
Python and ELF/binutils tools inside that gate. It selects both installed
archive locations by default and only the selected location when
`VCPKG_BUILD_TYPE` is explicitly `release` or `debug`. Missing files fail;
there is no glob or optional-artifact fallback.

The script reads every member's numeric ELF section flags before accepting
the original archive SHA256. It refuses explicit executable requirements,
unsupported declarations and malformed inputs. Only the exact audited input
and 37-member missing-note inventory are accepted. Each annotated object must
reproduce its entire original bytes when its new note is removed. The final
archive must retain all 761 names in order, every unaffected member byte, and
every expected replacement byte. A complete nonempty `readelf -W -c` index
must retain all 44,461 symbols and member associations in order; only member
offsets may change. The script atomically replaces each staged archive only
after these checks. Failed tool invocations, stderr (including exit-zero
warnings), missing output and preservation failures abort packaging.

The single member manifest now lives inside the port as
`sherpaStackMembers.txt`, used by both the repair and the independent
`scripts/checkSherpaStack.py` regression inspector. This includes the audited
inventory in vcpkg's port identity. `port-version` increases from 0 to 1.
There is no stack linker override, warning suppression, provider/source
algorithm change or additional package-export change.

Direct staging replay (the original inputs are from step 1):

```sh
mkdir -p "$MM_TASK_DIR/stack-step3/staging/lib" \
  "$MM_TASK_DIR/stack-step3/staging/debug/lib"
cp "$MM_TASK_DIR/audit/original/release-libonnxruntime.a" \
  "$MM_TASK_DIR/stack-step3/staging/lib/libonnxruntime.a"
cp "$MM_TASK_DIR/audit/original/debug-libonnxruntime.a" \
  "$MM_TASK_DIR/stack-step3/staging/debug/lib/libonnxruntime.a"
python3 vcpkg/custom_ports/sherpa-onnx/repairOnnxStack.py \
  --archive "$MM_TASK_DIR/stack-step3/staging/lib/libonnxruntime.a" \
  --archive "$MM_TASK_DIR/stack-step3/staging/debug/lib/libonnxruntime.a"
python3 scripts/checkSherpaStack.py archives \
  --package-root "$MM_TASK_DIR/stack-step3/staging"
```

Both commands exited **0**. Both corrected archives are SHA256
`9414c60f20c925ac207697498d0fa2dcf573c84da9c645ddfc7f3f4d4cb115f0`,
identical to the independently audited step-1 prototype:

```text
37 exact object roundtrips; 724 unchanged objects; 761 members in original order; all notes non-executable; index unchanged
```

An additional direct section comparison (`compare-sections.py`, exit **0**)
checks that all existing section contents, types, flags and sizes in each of
the 37 changed objects are identical, except for `.shstrtab` gaining the note's
name. Code, data, relocation and symbol section bytes are unchanged; the other
724 entire objects are byte-identical. `section-preservation.json` records
each member's result.

Separate single-archive repairs produce identical bytes; both the `release`
and `debug` inspector selections also exit 0. This is six positive command
outcomes in `commands.json`, excluding artifact-setup commands.

The evidence-only `validate.py` and `fail-extra.py` runners also verify
**16 negative command outcomes**, each exiting **1** and leaving its input
archive byte-identical:

| Disposable input / controlled tool | Required assertion diagnostic |
| --- | --- |
| Already annotated archive | `unaudited archive SHA256` |
| Changed archive header identity | `unaudited archive SHA256` |
| Missing archive | `No such file` |
| One kernel with an explicit executable note | `explicit executable .note.GNU-stack; refusing to clear it` |
| `/bin/false` substituted for objcopy, ar, ranlib or readelf (four cases) | `tool failed`, `exit=1` |
| `/bin/true` substituted for readelf | `empty tool output` |
| `/bin/true` substituted for objcopy | `missing repaired note` |
| `/bin/true` substituted for ar | `unexpected archive member bytes` |
| Objcopy wrapper additionally sets ELF entry to 1 | `note-removal roundtrip changed original object bytes` |
| Readelf wrapper emits stderr and then performs real inspection | `tool failed`, `exit=0`, `controlled-inspection-warning` |
| Nonexistent objcopy | `No such file` |
| Truncated archive member header | `corrupt archive member header` |
| Thin archive signature | `unsupported archive signature` |

These are end-to-end artifact/preservation falsifications, not parser or
control-flow unit tests. The annotation and header assertions concern external
binary metadata, with the real original-artifact failures recorded in step 2.
No source branch was mutated and no source unit test was added. The controlled
objcopy wrapper changes only the ELF entry metadata after real annotation;
it exercises the exact-roundtrip assertion without breaking compilation,
collection or a fixture. Exact commands, exits and diagnostics are retained
in `commands.json`, `extra-commands.json` and their separate stdout/stderr logs.

### Fresh vcpkg package

An isolated manifest uses the repository baseline and only `sherpa-onnx`:

```json
{"name":"task1153-sherpa-package","version":"0.0.0","builtin-baseline":"f33cc491c85a7d643c5ab6da1667c1458e6d7abf","dependencies":["sherpa-onnx"]}
```

With that manifest at `$out/manifest/vcpkg.json` and
`out="$MM_TASK_DIR/stack-step3"`, the exact package command was run through
`mm run --lock builder -- python3 "$out/package.py"` (the evidence script
sets the following environment and executes this argument list):

```sh
VCPKG_BINARY_SOURCES="clear;files,/vcpkg_cache,read;files,$out/cache,write" \
VCPKG_MAX_CONCURRENCY=8 \
/opt/vcpkg/vcpkg install --triplet=x64-linux \
  --overlay-ports=/app/vcpkg/custom_ports \
  "--x-manifest-root=$out/manifest" "--x-install-root=$out/installed" \
  "--x-buildtrees-root=$out/buildtrees" "--x-packages-root=$out/packages"
python3 scripts/checkSherpaStack.py archives \
  --package-root "$out/installed/x64-linux"
```

Both exited **0**. Only the two CMake helper packages restored from the shared
cache; vcpkg **built** Sherpa `1.10.39#1`, installed both variants, ran the
repair, passed post-build validation and submitted the result to the isolated
cache. The shared cache was read-only. Both installed ONNX archives have
SHA256 `9414c60f...cb115f0` and pass the independent all-member inspector;
separate `--build-type release` and `debug` checks also exit **0**.
These checks exercise the installed package, beyond direct staging copies.

| Package identity | ABI |
| --- | --- |
| Retained original `1.10.39#0` | `31031ddde5ad149c468322819918338edccc81c499d7ee6e60158add51869b7f` |
| Fresh corrected `1.10.39#1` | `eecdba4ef0f97addd68ddb6236f13a16392db54c2051133c087d0fbfbb208613` |

The ABI input record explicitly includes the repair script and member manifest.
The fresh build used GCC 13.3.0, GNU binutils 2.42 and vcpkg's acquired CMake
4.4.5. The old/new ABI comparison here includes environment/tool differences;
the controlled invalidation/restoration proof remains step 6.
The new cache ZIP is retained, but it has **not yet been restored and checked**.

The fresh Sherpa clone resolves to the same audited commit
`cbe07ac1b6a933910bd6d5c44282116027199135`; both ONNX selection CMake files
are byte-identical to the audit. Independently hashing both newly downloaded
ZIPs gives `b646beeb...cb2068`, and both extracted input archives give
`897c9265...3798e2d`, exactly matching the original pins above.
`upstream-reverification.json` and `fresh-download-identities.json` retain
full paths and hashes. The package logs include the two full preservation
success messages. Unrelated pkg-config location/absolute-path warnings were
recorded as issue **#1154**, without expanding this repair.

Evidence reference `task1153-step3-package-repair` contains the replay scripts,
exact command/status records, separate logs, numeric preservation results,
package control/ABI records and the corrected binary-cache ZIP. Retrieve it:

```sh
mm ref get task1153-step3-package-repair
tar -xzf /refs/task1153-step3-package-repair/step3.tar.gz \
  -C "$MM_TASK_DIR"
```

The evidence scripts use `/mm/task/stack-step3` paths; change their root when
replaying elsewhere and use fresh staging/install directories. The retained
cache is disposable task state. Fresh default ArbiterAI builds/installation,
final application/consumer ELF checks, CI, tests/inference, Sherpa-OFF and
controlled cache restoration remain steps 4–6.

## Step 4: fresh builds, installed consumers and Linux CI

`cmake/checkSherpaStack.cmake` is the CI entry point after the default Linux
build. It checks both ONNX locations and the five explicitly named executables,
installs ArbiterAI, configures the independent fixture with that build's vcpkg
toolchain/installed tree, links verbosely, checks the consumer ELF, verifies
included map members, and runs the facade fixture. Every command has a retained
argument list, exit status, stdout and stderr. Consumer link warnings about stack
metadata are fatal. No export adjustment or consumer stack override was needed.
CI uploads those records, the compile database and the full inclusion map.

The driver skips before discovering Python/ELF tools for Sherpa OFF, other
triplets/hosts and shared ArbiterAI builds. Its applicable configuration is the
default Linux `x64-linux` static build with llama, server and tests enabled.
The underlying inspector still independently rejects missing declarations,
missing artifacts and inspection failures, as falsified in step 2.

The existing Debug tree had manifest installation disabled and contained the
original affected package. It was explicitly re-enabled before rebuilding.
Normal vcpkg installation removed `1.10.39#0` and installed corrected
`1.10.39#1`, ABI `eecdba4e...208613`, from the task's ordinary binary cache.
All other dependencies remained installed. The shared `/vcpkg_cache` was
read-only. This incidental restoration is recorded, but the controlled
same-environment invalidation/restoration experiment remains step 6.

Replay from `/app`, using fresh output directories:

```sh
export VCPKG_BINARY_SOURCES="clear;files,/vcpkg_cache,read;files,$MM_TASK_DIR/stack-step3/cache,read;files,$MM_TASK_DIR/stack-step4/cache,readwrite"
export VCPKG_MAX_CONCURRENCY=8 CMAKE_BUILD_PARALLEL_LEVEL=8
mm run --lock builder -- cmake -S /app -B /app/build/linux_x64_debug \
  -DVCPKG_MANIFEST_INSTALL=ON
mm run --lock builder -- cmake --build /app/build/linux_x64_debug \
  --clean-first --parallel 8
mm run --lock builder -- cmake -DBUILD_DIR=/app/build/linux_x64_debug \
  "-DOUTPUT_DIR=$MM_TASK_DIR/stack-step4/checked-debug" \
  -P /app/cmake/checkSherpaStack.cmake
mm run --lock builder -- cmake -S /app -B /app/build/linux_x64_release \
  -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_CHAINLOAD_TOOLCHAIN_FILE=/app/cmake/toolchains/linux-x64.cmake \
  -DVCPKG_OVERLAY_PORTS=/app/vcpkg/custom_ports \
  -DVCPKG_INSTALLED_DIR=/app/build/linux_x64_debug/vcpkg_installed \
  -DARBITERAI_WEB_DASHBOARD=OFF
mm run --lock builder -- cmake --build /app/build/linux_x64_release --parallel 4
mm run --lock builder -- cmake -DBUILD_DIR=/app/build/linux_x64_release \
  "-DOUTPUT_DIR=$MM_TASK_DIR/stack-step4/checked-release" \
  -P /app/cmake/checkSherpaStack.cmake
```

Debug was cleaned and freshly compiled/linked, including the normal web
dashboard configuration. Release uses a new application tree and the normal
already-installed dependency tree, selecting its release libraries. Only the
Release dashboard is disabled to avoid another unrelated dashboard build;
llama, Sherpa and VibeVoice remain ON in both builds. Toolchain: GCC 13.3.0,
GNU ld/binutils 2.42, application CMake 3.28.3. CPU builds used the same unmanaged
`builder` wrapper described above; no GPU or performance measurement was used.

Both configure/build commands and both local executions of the exact CI entry
point exited **0**. Each install/configure/link/run phase exited **0**. The
archive checks pass for both locations with SHA256 `9414c60f...cb115f0`,
761 non-executable notes and 37 audited kernels each. All final headers were
also recorded by separate `readelf -W -l <explicit-path>` commands (exit **0**):

| Fresh configuration | server / cli / mock / proxy / tests | Installed consumer |
| --- | --- | --- |
| Debug | all five: present `GNU_STACK RW` | present `GNU_STACK RW`; facade run passes |
| Release | all five: present `GNU_STACK RW` | present `GNU_STACK RW`; facade run passes |

Both inclusion maps contain the five step-2 closure members at lines 3, 55,
3261, 3607 and 4721. Debug selects `x64-linux/debug/lib` for Sherpa/ONNX;
Release selects `x64-linux/lib`. Both compile databases require `-std=c++17`.
Verbose consumer link commands contain no stack override, and both fresh
application/consumer link logs lack the original ONNX missing-note warning.
The same GNU ld 2.42 that reproduced the original `RWE` now produces `RW`.
The facade fixture remains a link/runtime check, **not real inference**.

| Fresh installed consumer | SHA256 |
| --- | --- |
| Debug | `046613fc22b71e1db97f12960179d96a3ce7ff6db2a113c60499ae61e7ef883d` |
| Release | `dde1bbbb4b974f173c2775a1d09315133ea4fde6efcb20256ed5ab47e9129fce` |

All library/application/consumer/map identities, full headers, selected-library
paths, link commands and exit statuses are in `artifact-identities.json`,
`*-closure.json`, and the phase logs in evidence reference
`task1153-step4-fresh-stack-ci`. The reference includes both genuine consumer
binaries/maps, the version-only counterexample and source restoration snapshots.
Retrieve with `mm ref get task1153-step4-fresh-stack-ci`, then extract its
`step4.tar.gz` under `$MM_TASK_DIR`. Evidence scripts use the recorded
`/mm/task/stack-step4` paths; adjust them for replay and select new output
directories. The normal test suite, real CPU inference, independent Sherpa-OFF
build and controlled cache experiment remain steps 5–6.

### Step 4 falsification

The complete driver was also pointed at a disposable cache describing the
preserved **original** release/debug archives. It exited **1** at `archives`,
reporting all 37 missing notes in each archive. This uses a synthetic build-cache
fixture only to select original package inputs; it is not another original
application build. The genuine original final-consumer `RWE` and warning
reproduction remain the fresh step-2 results.

Configuration probes (`gates.py` in the evidence) invoke the complete CMake CLI,
rather than adding parser unit tests. Ten cases check Sherpa OFF, another
triplet, shared linkage, missing server/tests/llama, unsupported build type,
wrong project, stale output and missing cache. The three skip probes supply
nonexistent dependency paths and `PATH=/nonexistent-tools`; all skip without
requiring Python, binutils or ONNX. The seven negative probes fail with the
specific expected configuration diagnostic.

An additional narrow source mutation proves the Sherpa-OFF probe observes its
guard:

```text
test:        python3 /mm/task/stack-step4/gates.py sherpa-off
break:       cmake/checkSherpaStack.cmake:23
             if(NOT BUILD_ARBITERAI_ENABLE_SHERPA) -> if(FALSE)
failed with: expected exit=0, got 1; missing "skipped (Sherpa OFF)"
also failed: none; the all-ten-case gates.py run measured nine other passes
restoration: exact saved bytes; all ten probes pass again
```

The closure check was falsified independently of stack flags. In a disposable
fixture mutation, the facade construction/initialization/transcription block
was wrapped in `if(false)`, with `arbiterAI::getVersion().toString()` added
outside it. The version-only consumer compiled/linked and passed `GNU_STACK RW`.
The isolated closure block (copied verbatim to evidence `closure-only.cmake`)
and the complete CI driver both exited **1**:

```text
test:        installed consumer inclusion-map closure
break:       tests/installedSherpaStack/main.cpp:28
             wrap facade block (through original line 41) in if(false);
             add std::cout << arbiterAI::getVersion().toString() << "\n"; afterward
command:     cmake -DOUTPUT_DIR=/mm/task/stack-step4/version-only
               -P /mm/task/stack-step4/closure-only.cmake
failed with: Consumer did not include required closure member:
             libarbiterai.a(arbiterAI.cpp.o)
suite:       cmake -DBUILD_DIR=/app/build/linux_x64_debug
               -DOUTPUT_DIR=/mm/task/stack-step4/version-only
               -P /app/cmake/checkSherpaStack.cmake
also failed: same closure assertion only; earlier phases passed, runtime not reached
restoration: exact saved fixture bytes; genuine map passes isolated guard
```

In the containing driver, archives, five executable checks, installation,
configuration, compilation/link and consumer-ELF checks all passed; runtime
was not reached. Thus the closure assertion rejects a superficially green
version-only link. The two fixture snapshots and exact commands are retained;
the real fixture was restored byte-for-byte with no Git diff. The isolated
guard passes the genuine Debug consumer map. These are real linker-artifact
assertions, not a mutation of ArbiterAI provider behavior. No mutation is
committed.

## Step 5: provider behavior and CPU inference

`SherpaOnnxProviderTest.RealCpuInference` is an opt-in execution test using the
existing provider's `sherpaOptions`. With no `SHERPA_MODEL_DIR` it skips; setting
the variable requires the fixture files and successful meaningful inference.
The three existing deterministic tests still cover only text-method errors,
missing model configuration and invalid WAV input.

The identified upstream fixture is release asset
`k2-fsa/sherpa-onnx`, tag `asr-models`,
`sherpa-onnx-nemo-ctc-en-conformer-small.tar.bz2`. Its README identifies NVIDIA
NeMo `stt_en_conformer_ctc_small` and Apache-2.0. Download and verify **before**
extracting:

```sh
curl -fL --retry 3 -o model.tar.bz2 \
  https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/sherpa-onnx-nemo-ctc-en-conformer-small.tar.bz2
echo '83dcb462aece5bef4e8072c267419389f0b8d1f91152d8851765f284ff664caa  model.tar.bz2' | sha256sum -c -
tar -xjf model.tar.bz2
```

| Selected file within the fixture | SHA256 |
| --- | --- |
| `model.int8.onnx` (46,419,854 bytes) | `66cfde4ce0b6da9e1a4352e58f0c968f87da23070cf229c81ae0d520cddad2a2` |
| `tokens.txt` | `1adce7866285e6a4aac6208b120d5b8e4302b7cae5f2ae541c343097773fd988` |
| `test_wavs/0.wav` | `6bc58a4efdf20daac252b6b1502632601a71efe0308f6757dc1eda34891a7e4f` |

The input is 106,000 mono PCM16 samples at 16 kHz (6.625 seconds). Configuration
selects `model_type=nemo_ctc`, absolute tokens/model paths, two threads, default
80-dimensional features and greedy search. The existing provider fixes the
execution provider to `cpu`; no GPU model inference or provider code change is
needed. Build and inspect the actual executable **before** running it:

```sh
mm run --lock builder -- cmake --build build/linux_x64_debug --target arbiterai_tests -j 8
python3 scripts/checkSherpaStack.py elf --file build/linux_x64_debug/arbiterai_tests
readelf -W -l build/linux_x64_debug/arbiterai_tests
SHERPA_MODEL_DIR="$PWD/sherpa-onnx-nemo-ctc-en-conformer-small" \
  build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SherpaOnnxProviderTest.*'
```

The assertion requires `Success`, two known phrases from the input transcript,
the expected provider/model, a positive duration and a matching segment.
The actual int8 transcription is:

```text
 after early nightfall the yellow lamps would light up here and there the squalid quarter of the brothles
```

An initial assertion on `BROTHELS` failed because this model spells that word
`brothles`. This was a real inference result, not the falsification below.
The retained test checks the long correct phrases `THE YELLOW LAMPS WOULD LIGHT
UP HERE AND THERE` and `THE SQUALID QUARTER OF THE` (case-insensitive); it does
not require perfect ASR accuracy on the last word.

### Inference test falsification

```text
test:        SherpaOnnxProviderTest.RealCpuInference
break:       src/arbiterAI/providers/sherpaOnnx.cpp:293
             response.text=r->text ? r->text : ""; -> response.text="";
command:     SHERPA_MODEL_DIR=/mm/task/stack-step5/sherpa-onnx-nemo-ctc-en-conformer-small
               /app/build/linux_x64_debug/arbiterai_tests
               --gtest_filter=SherpaOnnxProviderTest.RealCpuInference
failed with: both known-phrase assertions: expected find(...) != npos,
             got 18446744073709551615 == npos; Actual transcription: [empty]
suite:       same environment/binary, --gtest_filter='SherpaOnnxProviderTest.*'
also failed: none; the containing suite ran all four tests, three passed
exit status: 1 for both isolated and containing-suite runs
restoration: exact saved source bytes, SHA256
             276d889ec974ee1df80f9ae62902f89780841078cb4e434b8c2b5c4cb3625949;
             git diff on the provider is empty
```

Both mutation runs built and executed normally and reached the transcript
assertions; model loading, waveform decoding and ONNX execution still ran.
The mutated executable also passed the stack check before execution. No
mutation is committed.

### Independent Sherpa-disabled build

Configured a new `/app/build/task1153_sherpa_off` tree with its own normally
installed vcpkg manifest, rather than sharing the Sherpa-enabled install or
passing unsupported flags through `build.sh`:

```sh
mm run --lock builder -- env \
  'VCPKG_BINARY_SOURCES=clear;files,/vcpkg_cache,read;files,/mm/task/stack-step3/cache,read;files,/mm/task/stack-step5/cache,readwrite' \
  VCPKG_MAX_CONCURRENCY=8 CMAKE_BUILD_PARALLEL_LEVEL=8 \
  cmake -S /app -B /app/build/task1153_sherpa_off -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_CHAINLOAD_TOOLCHAIN_FILE=/app/cmake/toolchains/linux-x64.cmake \
  -DVCPKG_OVERLAY_PORTS=/app/vcpkg/custom_ports \
  -DARBITERAI_ENABLE_SHERPA=OFF -DARBITERAI_ENABLE_LLAMA=ON \
  -DARBITERAI_WEB_DASHBOARD=OFF
mm run --lock builder -- cmake --build /app/build/task1153_sherpa_off -j 8
python3 scripts/checkSherpaStack.py elf --build-dir build/task1153_sherpa_off
cmake -DBUILD_DIR=/app/build/task1153_sherpa_off \
  -DOUTPUT_DIR=/mm/task/stack-step5/off-gate \
  -P cmake/checkSherpaStack.cmake
```

All commands exit **0**. Llama and VibeVoice remain **ON**; the dashboard is
OFF. The independent manifest status contains no Sherpa package, the installed
tree contains no ONNX files, and the compile/link commands contain llama and
VibeVoice but no Sherpa provider source, Sherpa libraries or ONNX libraries.
The test inventory contains llama tests and no `SherpaOnnxProviderTest`.
The CI driver reports `skipped (Sherpa OFF)` without requiring ONNX artifacts.
All five required OFF executables also have present `GNU_STACK RW`.

From an owned separate working directory, the OFF binary passes **54/54**
tests selected with
`--gtest_filter='ArbiterAITest.*:ArbiterAIMultimodalTest.*:MockProviderTest.*:ModelManagerTest.*'`
(exit **0**). These cover facade initialization/dispatch and mock/model
configuration behavior; no ONNX execution is claimed for this variant.
The configuration/compile/link/package inventories are artifact checks, with
no new production parser/control-flow branches requiring source mutation.

### Final step-5 results and retained evidence

After exact provider restoration, the complete default Debug build (dashboard
ON, llama/Sherpa/VibeVoice ON) succeeds. Both archive variants again pass the
761-note/37-kernel inspection with unchanged corrected hash `9414c60f…`.
All five default executables and all five OFF executables pass the explicit
final-ELF check. The restored link commands contain the Sherpa/ONNX closure
and no stack override; the missing-stack-note warning is absent.

The restored Sherpa suite passes **4/4**, including genuine CPU inference.
Without the environment variable it exits **0**, with the original three
tests passing and only the new opt-in test skipped. Final full-suite command:

```sh
mm run --lock gpu -- env \
  SHERPA_MODEL_DIR=/mm/task/stack-step5/sherpa-onnx-nemo-ctc-en-conformer-small \
  /app/build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:/mm/task/stack-step5/normal-suite-final.xml
```

Exit **0**: **1,354 tests / 197 suites, 1,030 passed, 324 skipped, zero
failures/errors**. XML explicitly records `RealCpuInference` as run/completed,
with no skip/failure. The earlier unchanged 1,353-test suite also exits **0**
(1,029 passed, 324 skipped); it preceded the new test and is not its smoke
evidence.

The exact final inference executable has SHA256
`09348fbe48a575ea320c6c2fb8591a3ba5124490a7dfd6855b496759a422f4b7`.
It passed `readelf`/the ELF assertion **before** both restored inference runs;
the retained binary and full-suite executable match this identity. The OFF
test binary hash is
`620f8037016a884a29428493cafda83bfaf673fca7ab662cbd13a6e35a286af1`.

Evidence reference `task1153-step5-provider-behavior` contains `step5.tar.gz`:
exact commands, statuses, stdout/stderr, XML, original fixture archive and
identities, verified inference executable, raw ELF headers, all ten artifact
hashes, mutation/restoration snapshots, and independent OFF configuration,
package and compile/link inventories. Retrieve with
`mm ref get task1153-step5-provider-behavior` and extract under `$MM_TASK_DIR`.
Shared caches were read-only; the controlled package invalidation/restoration
proof remains step 6.

## Step 6: controlled cache invalidation and ordinary restoration

The experiment uses disposable roots under `/mm/task/stack-step6` (`out` below).
Its initial private cache contains only the two unchanged helper-port ZIPs copied
from the shared cache. All vcpkg commands use
`VCPKG_BINARY_SOURCES=clear;files,$out/cache,readwrite`, or `read` for restoration
and consumers; the shared cache is never an install source or write destination.
The original overlay contains exactly the two port files from `ee3c006`; the
corrected overlay is a byte-identical snapshot of the committed custom port.
Both use the same step-3 minimal manifest and baseline.

Both packages were built with GCC 13.3.0, binutils 2.42, the same vcpkg executable,
packaging CMake **4.4.5**, triplet/compiler ABI and helper-port ABIs. Application
CMake remains 3.28.3. Comparing the complete ABI-input files finds only the changed
portfile/manifest, added repair/member files and their Python-acquisition helpers.
Thus the identity difference is attributable to this port change.

| Package | vcpkg ABI |
| --- | --- |
| Original `1.10.39#0` | `31031ddde5ad149c468322819918338edccc81c499d7ee6e60158add51869b7f` |
| Corrected `1.10.39#1`, built and restored | `eecdba4ef0f97addd68ddb6236f13a16392db54c2051133c087d0fbfbb208613` |

| Retained cache ZIP | SHA256 |
| --- | --- |
| Original | `3eab891eb1d1e56fe1595b32806bd256147e88100851433e7b961d472a923439` |
| Corrected | `4912ca2263c4e621bfdbffb13187812ba717900ace7e08d9377071981dada33b` |

The original fresh package contains archive hash `897c9265…3798e2d` in both
locations. The newly built and both normally restored packages contain
`9414c60f…cb115f0`. Full hashes are recorded above and in `cache-proof.json`.
ZIP hashes identify these particular builds, not a promise that rebuilds have
identical ZIP bookkeeping or debug paths.

The evidence's `record.py` stores each exact argument list, environment, exit
status and separate stdout/stderr. Replay its phases in order from a new
private root prepared as described in the evidence README:

```sh
out="$MM_TASK_DIR/stack-step6"
mm run --lock builder -- python3 "$out/record.py" original
mm run --lock builder -- python3 "$out/record.py" probe
mm run --lock builder -- python3 "$out/record.py" corrected
mm run --lock builder -- python3 "$out/record.py" restore
python3 "$out/check-restoration.py"
```

The wrapper checks the expected original/probe failures. Its `restore` phase
uses three new, empty roots and expands to this ordinary cache-only command:

```sh
export VCPKG_BINARY_SOURCES="clear;files,$out/cache,read"
export VCPKG_MAX_CONCURRENCY=8
mm run --lock builder -- /opt/vcpkg/vcpkg install --triplet=x64-linux \
  "--overlay-ports=$out/corrected-overlay" "--x-manifest-root=$out/manifest" \
  "--x-install-root=$out/restored-installed" \
  "--x-buildtrees-root=$out/restore-buildtrees" \
  "--x-packages-root=$out/restore-packages" --only-binarycaching
```

Observed command outcomes:

| Phase | Exit | Assertion/log result |
| --- | --- | --- |
| `original-build` | 0 | Builds and submits original ABI to private cache |
| `original-archive-red` | 1 | Both fresh archives: `37 invalid stack declarations`, all named missing notes |
| `corrected-old-cache-rejected` | 1 | Cache-only request needs corrected ABI; original ZIP exists, corrected ZIP absent, Sherpa uninstalled |
| `corrected-old-cache-miss` | 0 | `Restored 0 package(s)`; builds and submits `1.10.39#1` |
| `corrected-restore` | 0 | `Restored 3 package(s)`; no source build, `--only-binarycaching` |
| Six archive commands | 0 each | Corrected/restored installations, each checked with `both`, `debug` and `release` |

The inspector again finds 761 non-executable notes and 37 unique audited kernels
in each archive. `check-restoration.py` verifies ZIP integrity, exact equality of
the cached/installed file inventories, and byte equality of **all 27** installed
Sherpa files, including both library variants, headers and package metadata.
The original ZIP remains present throughout; no cache is cleared to obtain a
green result. This also demonstrates why CI's existing broad cache restore prefix
cannot cause the corrected port to reuse the old ABI.

### Restored-package consumer links

To exercise the full normal manifest, `relink.py prepare` independently copies
the existing full dependency installation, then uses ordinary `vcpkg remove`
to purge Sherpa from that copy. The retained pre-restore inventory has no ONNX
files or installed Sherpa package. Normal project Debug configuration with
`VCPKG_INSTALL_OPTIONS=--only-binarycaching` reports `Restored 1 package(s)`,
selecting the corrected ABI from the private read-only cache. Every other
dependency remains installed. All 27 restored Sherpa files again match the ZIP.

With `VCPKG_INSTALLED_DIR=$out/full-installed`, new
`build/task1153_cache_debug` and `build/task1153_cache_release` trees retain all
default providers (llama/Sherpa/VibeVoice ON, dashboard OFF). The evidence script
runs, for each configuration:

```sh
mm run --lock builder -- python3 "$out/relink.py" Debug
mm run --lock builder -- python3 "$out/relink.py" Release
```

Each script records the full normal toolchain/overlay configure command, builds
`arbiterai`, installs it, configures/builds the unchanged standalone fixture with
the exported target and normal dependency setup, inspects its ELF and runs it.
All phases exit **0**. These additional builds target the library; the complete
five-executable builds and normal suite remain the fresh results from steps 4–5.

Both new consumer inclusion maps prove all five required facade/provider/C API/
ONNX/AVX2-kernel members. Debug uses
`$out/full-installed/x64-linux/debug/lib`; Release uses
`$out/full-installed/x64-linux/lib`. Both compile as strict C++17, link without
stack overrides or ONNX stack warnings, have a present `GNU_STACK RW` in direct
`readelf -W -l` output, and pass facade initialization/transcription. This remains
a link/runtime fixture; actual inference is the step-5 smoke result.

| Cache-restored consumer | SHA256 |
| --- | --- |
| Debug | `7507febecdc235b7022d6fad37c75cf58969b9156f828e1cff7254bc049b0bdb` |
| Release | `82bb356acfe83acc4b6996f4b7075e8ec90c410fffa44ba7bb64f295ae916e48` |

No new production parser/control-flow tests or source mutations were added in
this step. Cache identity and restoration checks assert external artifacts; their
negative case is the real original-only cache and cache-only install failure.
Earlier sections record the original ELF/archive reds, disposable metadata/tool
failures and narrow source-mutation isolated/suite failures with exact restoration.
Two evidence-runner setup assumptions were corrected transparently: vcpkg retains
a purged status record, and this package has 27 installed files rather than an
initial guessed minimum of 50. The final comparison uses the exact ZIP file set;
all underlying archive checks passed on both runs. Details are retained in
`prepare-correction.txt`. Existing pkg-config warnings remain tracked as #1154.

Reference `task1153-step6-cache-restoration` contains `step6.tar.gz`: both cache
ZIPs, original/corrected overlays and ABI records, manifest, exact commands and
statuses, package/restoration logs, seven passing archive-check invocations,
both consumer binaries/maps/compile commands/headers and a checksummed file
inventory. Retrieve it with `mm ref get task1153-step6-cache-restoration` and
extract into a new directory. `README.txt` describes replay, including choosing
new private roots, seeding only helper ZIPs before the original/new build sequence,
and adapting the recorded absolute paths. Earlier evidence references retain
the source audit, original consumer, fail-closed tests and CPU smoke fixture.
