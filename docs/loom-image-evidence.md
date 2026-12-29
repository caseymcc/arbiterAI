# Step 11: archived development-runtime Krea qualification failure

Historical adapter 0.8.0 implementation result. Status and next-action statements
below refer to that development-runtime pin. Current stable-runtime control and
native qualification are recorded in
[the stable-runtime evidence](loom-image-stable-control.md).

**At this development-runtime pin, step 11 was blocked and Krea unqualified.** The native bridge and facade
mapping are implemented, but real execution fails the pinned publisher's first
decoded RGB reference. Do not replace that reference with an observed local
hash, accept nonempty output as qualification, or advance to step 12.

The prior publisher-access blocker is resolved. The user supplied
`/mm/task/feasibility/packages/krea-2-turbo` on `localworker-native`, selected as
`image-bounded-workspace` / `image` / `int8-convrot` / `source`.
This run performed no downloads, login, terms acceptance or deployment changes.

## Observed native limitation

On 2026-12-28, this request returned a decodable, opaque 384x384 RGBA PNG:

```json
{
  "prompt": "a red fox in the snow",
  "size": "384x384",
  "seed": 0,
  "n": 1,
  "response_format": "b64_json"
}
```

| Decoded RGB SHA256 | Value |
| --- | --- |
| Publisher `int8-convrot` / `384x384` | `1fa3abfee384892e15236b6ae86ffd5294e32ec4cdf64476b9f1296c6b414d29` |
| Native facade and installed C++17 consumer | `fcc50a16871925d6f40318345ff93cf93613acd21b64d1d749fbad23da25919f` |
| Minimal direct private C ABI request | `fcc50a16871925d6f40318345ff93cf93613acd21b64d1d749fbad23da25919f` |

The independent C++ PNG decoder verifies chunk CRC, DEFLATE/Adler, exact
decoded extent, filter-zero RGBA8 and opaque alpha before hashing RGB.
Running the publisher's own stdlib `decode_png` function on the saved PNG
confirms the same observed hash. This Python use decodes a saved image; it
does not execute a model.

The minimal C ABI reproduction bypasses ArbiterAI's facade, ModelManager,
request translation and response encoding. Its declaration selects only
`model.json` plus `image-bounded-workspace`, with `definition.kind="image"`;
it inherits the native preset's geometry, text and workspace settings.
`allocate`, `prepare`, `call` and `release` all return zero; release nulls the
session. Its copied PNG is byte-identical to the facade output.
This narrows the mismatch below the facade but does **not** identify its
root cause or prove an upstream bug. Compiler/device numerics, upstream
package/runtime compatibility and reference provenance remain unresolved.
No runtime/compiler/model arithmetic was changed to chase the digest.

An image-review consultation returned PASS for the narrow visible-content
check (a red fox in snow, no visible corruption). That is a smoke check only;
it cannot waive the failed numeric oracle. No before image exists because
the previous provider returned `NotImplemented`. The actual output and
consultation are retained with task evidence.

The initial strict check fails before the runner reaches the subsequent
1024x1024, long/changed prompt, changed seed, data URL/replay, repeated
residency and device-recovery cases. Those cases remain unverified.
The opt-in runner fails rather than skips or weakens the reference.

## Pins and prepared inputs

Private adapter **0.8.0**, C ABI 1. System:
`ROCm/hrx-system@0c6717c6e97a6c8a319599f48f15f7f888c1558f`;
library: `ROCm/hrx-loom-library@8966651c36f2895cd53ac904e32954f9213a4c55`.
The source archive hash and setup toolchain remain those documented in
`native/loom/README.md`; setup verifies every original source byte.
The adapter adds one narrow generated image implementation translation unit
and checked private binding, without modifying upstream files or header ABI.
Source names/callback pairing and notices require maintenance when pins change.
`ldd` resolves the test/direct caller to the prepared 0.8.0 adapter and the
installed consumer to its relocated 0.8.0 copy. A live native test's
`/proc/PID/maps` confirms the actual 0.8.0 file; `LD_LIBRARY_PATH` is empty.
The binary hash is retained alongside setup provenance. This check rules out
silently loading the preceding adapter version.

| Publisher file | SHA256 |
| --- | --- |
| `model.json` | `1a2e6df62ca8e600b8d512910df97654d5c76f17629eeeb54dea2133f9521fb2` |
| `model.json.lock` | `c0a5c4c0cfcf56e9ef0d6d8a3df027c266cbdf540578423dd47d6b14b5d3980a` |
| `test/reference.json` | `a319527d6c248dd37cbd1615ac323144322d1e8ff4cef795164d1cbc834c5f70` |

The prepared card/lock are setup-materialized selections, not byte copies of
the full publisher documents. Their hashes are respectively
`ca1ad3468c4c274fff22616a09ad30a04e54b69c64b3f60075eaca3701e342ba`
and `80697dae76af24d64acf9e933e409ccd287f614ba658acc29b13ac9470e74dee`.
All **65** prepared `.loom` files were compared to the corresponding pinned
library files: no differences. All four weight/tokenizer payloads were hashed
again against the original acquisition lock, not merely trusted from fetch:

| Payload | Bytes | SHA256 |
| --- | ---: | --- |
| INT8 DiT | 13492686496 | `8e4eeda70dd5037ab1ba2bef6b417f9f901e26093117cf397f741fc1fdaaf3f1` |
| Text encoder | 8875715136 | `8434db05292f95e0041589a7c82abeb39385be59c85b54ae11caa7b45e9f4f13` |
| VAE | 507591892 | `ab1b61103959913d6c7e628cf793dbb2ca4726a40a3b3ae206c52b8e75bf6f08` |
| Tokenizer | 11422650 | `be75606093db2094d7cd20f3c2f385c212750648bd6ea4fb2bf507a6a4c55506` |

No BF16 DiT, LoRA, extra voice or alternative weights were acquired. The Krea 2
Community License applies; the license remains in the prepared installation.

## Ownership, controls and resource evidence

The private binding validates image kind, nonnull context and the owning
implementation's advance/pending/snapshot identities. It does not assume
every `runtime.self` is an image pointer. The native call uses the upstream
semantic request parser as a utility and native `try_accept`; it never creates
a transport, HTTP claim, socket, server or inference subprocess.
Acceptance moves both request and consumer; pressure/failure retains them.
Copied output and stack callback state remain live through consumer completion
and all pending native CPU/device/encoder work. The existing owner/controller
provides bounded queues, gate epochs, cancellation sampling and real retirement.
Device segments remain noninterruptible until native collection.

Implemented facade limits: prompt 1–16384 UTF-8 bytes without NUL; retained
upstream 128/512-token stages; n=1; steps=8; seed 0–INT64_MAX (default 0);
384x384 or 1024x1024 (default 1024x1024); base64 PNG (default) or PNG data URL.
Explicit negative prompts and other controls fail before native admission.
The facade checks expected PNG signature/geometry, rejects duplicate/missing/
oversized output and publishes only on terminal native success.
These are implemented controls, **not qualified learned-image capabilities**.

The diagnostic uses context 512, workers 4, concurrency/queue/residency each 1,
host retained input/encoded-output allowance 16 MiB and managed elastic backing
allowance **28672 MiB**. The native encoder is limited to 5 MiB; the facade
adds geometry-derived PNG and configured base64-output bounds. These allowances
do not describe all application/caller copies, compiler or driver allocations.
The preset's **805306368-byte workspace bound is not a total-memory guarantee**.
Direct native observed peak managed backing is **21793722368 bytes**, available=true,
elastic=true, for the initial 384x384 request only.

Host evidence from the preceding run identifies Ubuntu 26.04.1 LTS. This run
re-read the shared host kernel (`7.0.0-48-generic`), AMDGPU module srcversion
`2D617CF7524C5869599930A` and AMD XDNA module srcversion
`164AA59DE545F6F8216470A`; container `/etc/os-release` independently reports
Ubuntu 24.04.5 LTS. The original host OS evidence is retained with its provenance;
the container's OS was not relabeled as host OS.

Before qualification: MemTotal 127102008 kB, MemAvailable 35690652 kB;
GPU sysfs GTT total 130152456192 / used 50918805504 bytes; VRAM total
2147483648 / used 2105155584 bytes. Apertures and aggregate use do not establish
native device-accessible free memory; that remains unavailable. GPU work
held `gpu`; `builder` and `mem_gb` requests were explicitly reported unmanaged
by this host's worker. No deployment was stopped or evicted. This GPU result
says nothing about NPU readiness.

## Reproduction and observed failures

Inside the supplied project container:

```sh
source /mm/task/step11-env.sh
mm run --lock gpu --lock mem_gb:32 -- \
  ./build/linux_x64_debug/arbiterai_tests --gtest_also_run_disabled_tests \
  --gtest_filter='LoomNativeImageQualification.*'
# Observed: one executed assertion failure, exact RGB mismatch above.

mm run --lock gpu --lock mem_gb:32 -- \
  /mm/task/step11-consumer/installed_loom_image \
  "$ARBITERAI_LOOM_IMAGE_PACKAGE" "$ARBITERAI_LOOM_IMAGE_REFERENCE"
# Observed: exit 6, same reference mismatch; public C++17 headers only.

mm run --lock gpu --lock mem_gb:32 -- \
  /mm/task/step11-evidence/directImage \
  "$ARBITERAI_LOOM_IMAGE_PACKAGE" \
  /mm/task/step11-evidence/images/direct-minimal.png
# Observed: prepare=0, call=0, release=0, session=null; same copied PNG.
```

The facade/consumer install syscall filters before native host creation denying
socket, connect, execve and execveat. Config sync is disabled with owned fixtures.
The direct C ABI reproduction installs the same filter. No Python model
execution, cloud credentials, inference fetching or HTTP service is involved.
Setup-only build/preparation is recorded separately.

Four deterministic tests were written/compiled/run before changing the
provider's previous `generateImage` implementation. Each failed individually
and in `--gtest_filter='LoomImageTests.*'`; after implementation all four pass.
For each record below, `break` means the actual prior behavior at `01e61f9`,
not an artificial mutation. In the containing-suite run the other three named
tests also failed; no assertion/fixture/build failure was substituted.

```text
test: LoomImageTests.MapsBoundedGeometrySeedAndPngResponseAfterRetirement
break: prior generateImage returned NotImplemented without native admission
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomImageTests.MapsBoundedGeometrySeedAndPngResponseAfterRetirement
failed with: expected Success(0), got NotImplemented(7)
also failed: the other three LoomImageTests listed here

test: LoomImageTests.RejectsUnsupportedControlsAndUnqualifiedPackagesBeforeAdmission
break: prior generateImage accepted no validation path or diagnostic
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomImageTests.RejectsUnsupportedControlsAndUnqualifiedPackagesBeforeAdmission
failed with: expected InvalidRequest(6), got NotImplemented(7); empty diagnostic=true, expected false
also failed: the other three LoomImageTests listed here

test: LoomImageTests.PublishesOnlyOneBoundedValidatedSuccessfullyRetiredPng
break: prior generateImage did not clear/publish through an owned native result
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomImageTests.PublishesOnlyOneBoundedValidatedSuccessfullyRetiredPng
failed with: response.images.empty=false, expected true; diagnostic.empty=true, expected false; unload UnknownModel(10), expected Success(0)
also failed: the other three LoomImageTests listed here

test: LoomImageTests.DirectGateAndDefaultControlsAreDeliberate
break: prior generateImage had no valid request/default translation
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LoomImageTests.DirectGateAndDefaultControlsAreDeliberate
failed with: open-gate valid request expected Success(0), got NotImplemented(7)
also failed: the other three LoomImageTests listed here
```

`LoomNativeImageQualification.DISABLED_PreparedFacadeImage` and
`installed_loom_image` are **currently failing qualification tests**, not
passing tests asserted to be falsified by a mutation. Their first real
assertion/exception is the exact publisher RGB mismatch above, reproduced by
the direct native diagnostic. They must pass and receive the required narrow
mutation/single/containing-suite evidence after this blocker is resolved.
Do not count the initial CMake source-list check, macro-bracing compilation
error, standalone range-loop warning or unavailable `/usr/bin/time` invocation
as test falsification. No deliberate mutation was made or left behind.

The complete task/step remains open. Needed next: a supported pinned
package/runtime/device path reproducing the reference, or publisher-validated
reference pixels and justified tolerances for this exact Radeon/pin
combination. Diagnosing or changing upstream compiler/model numerics beyond
this reproduction requires resolving that scope explicitly; do not fork a
large runtime, port kernels, remove images or silently weaken the oracle.

## Final verification for this run

Both full `./build.sh` configurations pass. Selected regressions pass
**318/318** with Loom enabled and **273/273** with Loom disabled. The final
default build remains Loom OFF; its library has no unresolved native adapter
symbols. The opt-in native suite executes eight tests: seven pass and the
image reference test fails with the digest above.

Installed/relocated public C++17 consumers build with llama ON and OFF.
In each configuration the existing host smoke and four ABI checks pass;
the new image consumer exits 6 for the same RGB mismatch and explicitly
shuts down successfully. Compile commands confirm C++17 and no upstream
or private adapter include paths. The llama-OFF core-library build passes;
full llama-OFF server/test coverage remains step 14.

Final setup provenance matches the current native adapter sources exactly.
The direct diagnostic and facade PNG files are byte-identical. Logs, compile
commands, manifests, source/input hashes, consultation and actual PNG are
retained in the task's step-11 evidence archive. No learned-image pass or
complete-feature pass is claimed.

The subsequent [publisher Release SDK control](loom-image-upstream-control.md)
also fails on this worker. Its supplemental 384x384 request returns a PNG
byte-identical to the direct native result above. Step 11 remains open.

An unrelated `mm run --lock builder` wrapper stalled before starting its
command, with no recorded holder or waiter. Only that wrapper was cancelled;
a fresh acquisition explicitly returned `ignored=["builder"]`, and remaining
verification ran under the managed GPU lock. Worker version/release were
unavailable in its empty worker report. This tooling issue is filed as
master-mind #1142; no tooling changes are included here.
