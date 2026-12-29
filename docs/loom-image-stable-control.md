# Step 11: stable Loom image control and native qualification

The final adapter uses the stable runtime's workspace-aware execution waits and
consumer-retirement drain. It passes the unchanged publisher RGB references
through native and installed C++17 facade paths with llama enabled and disabled.
This report preserves the earlier raw-polling candidate's intermittent failure;
its numerical cause is not established. Only the revised native ownership
boundary is qualified here. Steps 12–15 remain open.

The user supplied a verified stable SDK and requested the original publisher
control on this worker. On 2026-12-29 the unchanged stable library test passed
all three learned image references and six invalid requests on
`localworker-native`. The preceding development SDK failure remains recorded
in [the earlier control](loom-image-upstream-control.md); its oracle was
never replaced.

## Publisher control

| Input | Pin |
| --- | --- |
| Stable library | `279afe368b82e0d7acfe38c4f47e8e7e5cfb7bc8` |
| Stable runtime | `e2c41a720363911c04606ce0f4417e2d55630352` |
| SDK | `hrx_loom-0.3.0-py3-none-manylinux_2_39_x86_64.whl` |
| Wheel SHA256 | `6252bb0df262351175bdb2c4aaca22ffa63d80d791659aa4d2fa5c92a0af426f` |
| Runtime source archive SHA256 | `3b02486d07d32d03901f41915605a21840211db4e93b040dfa55283d68d27fd8` |
| Prepared INT8 package | `/mm/task/feasibility/packages/krea-2-turbo` |
| Evidence root | `/mm/task/krea-upstream-stable/evidence` |

The wheel matches the stable library's `build_tools/ci/sdk.json`. Krea's
`model.json`, `model.json.lock` and `test/reference.json` are byte-identical
to the preceding library pin. No weights, voice, adapter or replacement
reference was acquired. The 895 original stable library files are unchanged
after setup. Generated `.bazelrc.hrx` selects only this isolated environment.

Commands inside the project container:

```sh
control=/mm/task/krea-upstream-stable
python3 -m venv "$control/venv"
"$control/venv/bin/python" -m pip install --no-index --no-deps \
  "$control/hrx_loom-0.3.0-py3-none-manylinux_2_39_x86_64.whl"
export PATH="/mm/task/krea-upstream-control/tools:$control/venv/bin:$PATH"
cd "$control/ROCm-hrx-loom-library-279afe3"
mm run --lock gpu -- python dev.py --verbose setup --sdk
mm run --lock gpu -- \
  env LOOM_MODEL_ASSETS=/mm/task/feasibility/packages/krea-2-turbo \
  bazel --batch test \
  //model/krea/Krea-2-Turbo/test:image_source_bounded_workspace_test \
  --config=amdgpu --strategy=TestRunner=standalone \
  --test_env=LOOM_MODEL_ASSETS --test_output=all \
  --nocache_test_results --jobs=4 --color=no --curses=no
```

Bazel 9.3.2 exits **0**; the test executes in **80.9 seconds**, passes **1/1**,
and records `joined=true`, native server `returncode=0`. It checks:

| Request | Exact decoded RGB SHA256, matching the original publisher oracle |
| --- | --- |
| Short prompt, default 1024x1024, seed 0 | `aa043ee4401796e7e114d6a17466880cb26484b23f560e51c22cbb2b9b43a667` |
| Short prompt, 384x384, seed 0 | `1fa3abfee384892e15236b6ae86ffd5294e32ec4cdf64476b9f1296c6b414d29` |
| Long prompt, 1024x1024, seed 0 | `03fbf9e5f3c36b5bd36539de3e66d37b4c880fb619eb99141db032929eb100d9` |

All six publisher invalid-request cases pass too. The diagnostic harness uses
Python, `loom-serve` and loopback HTTP as explicitly requested for this control.
These are setup/diagnostic tools, not product dependencies or evidence that the
product executes natively.

## Private native boundary

Adapter **0.9.0**, private ABI **1**, builds the stable runtime source above.
It retains library **8966651c36f2895cd53ac904e32954f9213a4c55** for the existing
prepared packages. This is an explicitly measured source/library combination,
not a publisher-declared SDK compatibility guarantee. All five models' program
files and references match the stable library. The shared Qwen chat program
has a diagnostic-string refinement in the retained library; the exact retained
bytes remain pinned rather than editing the prepared packages.

The stable runtime exposes native text, embedding, recognition and speech
operations, but predates the newer native image consumer and audio statistics
accessors. No runtime or numerical implementation is backported. The private
source overlay includes the unchanged stable image service translation unit,
checks its kind and exact runtime/snapshot callbacks, requires an idle service,
then borrows its existing native generator. No HTTP admission, connection,
transport or service process is created.

The adapter serializes preparation and batch capture, advances accepted
compilation to terminal retirement, acquires residency and submits one source
part at a time. A second small source overlay checks the image model's exact
native generator callbacks before using its execution owner. Both work and
feedback use upstream workspace-aware waits, followed by the upstream execution
drain before successful completion releases pins. This mirrors
`loom_serve_image_model_generate` while retaining owner checkpoints between
parts. It changes no compiler, kernel, program, seed policy or numerical code. Cancellation is sampled at owner checkpoints; submitted device
segments and synchronous source preparation/PNG encoding are noninterruptible.
A cancelled captured cohort is discarded before submission or completed through
the generator's native cancellation path afterward. Terminal failures retain
model-owned payloads and pins for the existing registration teardown, which
joins actual queue ownership rather than treating failure readiness as retirement.
The copied PNG remains bounded to 5 MiB internally and by the existing facade
geometry/output bounds.

Recognition counts actual accepted stream writes, requires native successful
completion, and validates the finalized document before formatting. This is the
same accepted-frame count reported by the newer statistics API; no timing or
device-memory statistic is synthesized. Synthesis checks immutable native
geometry, every contiguous copied block and the source's explicit final-block
flag before publishing the complete receipt. Blocks after finality are errors.
Neither path removes reference, transcript, audio-quality or retirement checks.

The overlays' maintenance obligation is limited to the exact stable image
service and model implementations, generator callbacks, and the model's native
execution field. CMake rejects changed source lists for either target; changed
private callback/field names fail compilation.
Upstream source bytes remain archive-verified on every setup. Original notices,
newer private compiler requirements, hidden upstream symbols and the public
C++17 boundary remain unchanged in scope.

## Worker and bounded execution

Actual-host inspection used `mm run --lock picard` and records Ubuntu **26.04.1
LTS**, kernel **7.0.0-48-generic**, AMDGPU module srcversion
`2D617CF7524C5869599930A`, XDNA module srcversion
`164AA59DE545F6F8216470A`, NPU firmware **1.1.2.65**, VBNV `RyzenAI-npu5`.
The container separately reports Ubuntu **24.04.5 LTS**, sharing that kernel.
The GPU is Radeon 8060S, `amdgpu://0`, PCI `0000:f4:00.0`, revision `0xc1`.
GPU success is not evidence for NPU readiness; the actual embedding runs below
exercise XDNA independently.

Immediately before native image qualification, `/proc/meminfo` reported
127102008 KiB total and **35899632 KiB available**. GPU accounting reported GTT
130152456192 B total / 50911809536 B used, and VRAM 2147483648 B total /
2052481024 B used. These apertures and usage counters do not establish native
allocatable free memory; that remains unavailable. `worker.json` was sampled
*during* the publisher control and is labeled separately from the pre-native
snapshots. No running deployment was stopped or evicted.

Image configuration uses context **512**, **4** host workers, concurrency,
queue and residency **1/1/1**, retained input/encoded-output allowance **16 MiB**,
and managed elastic backing allowance **28672 MiB**. The package's
**805306368-byte workspace bound is not a total-memory guarantee**. Managed
backing excludes compiler, application, caller copies and driver allocations;
the owner enforces its existing managed-backing stop threshold, not an OS-wide
allocation cap. A separately compiled GCC C++17 direct native diagnostic
measured **21793722368 bytes** of peak managed elastic backing, returned
`prepare=0`, `call=0`, `release=0`, and a null retired session. Its PNG is
byte-identical to the facade's first 384x384 reference. This diagnostic also
denies network/exec syscalls; its observation availability flag means the
managed-backing observation exists, not that device free memory is known.
Qualification is sequential. The worker only manages `gpu`
and `picard` locks; all heavy builds and inference use `mm run --lock gpu`.

The verified request contract remains one PNG, eight package-fixed steps,
384x384 or 1024x1024, nonnegative signed 64-bit seed, default seed zero and
default geometry 1024x1024. Inputs are bounded UTF-8 prompts subject to the
package token policy. Negative prompts, other counts/steps/geometries/formats
and credentials fail. The facade returns base64 PNG or a PNG data URL; no
server URL is invented. Usage/timing and native available memory are not
fabricated.

## Native execution and compatibility

The in-process runner denies `socket`, `connect`, `execve` and `execveat` before
native host creation and disables configuration sync. Prepared local packages
are the only model inputs. Native qualification uses the same exact decoded
RGB hashes as the unchanged publisher test; nonempty output is insufficient.
In the initial native runs, the three original hashes pass, as do changed-seed and changed-prompt
interventions, data URL decoding, replay, a second residency, invalid controls,
unavailable-device recovery and actual unload/report retirement. Changed seed
1 produces RGB SHA256
`2500b10f2816a4fb41c7d16d4f7083089f24d3a904082c95cf8c04c97645fa8a`;
the changed prompt produces
`2717aa96a9febfea3e05d874705d5ad90b32f23f340c56d83ca9ff0820c6b2b5`.
These are intervention observations, never replacement reference oracles.

The revised wait/drain candidate passes **8/8 native learned suites**
(377838 ms total), covering independent
XDNA embeddings/owner/lifecycle and AMDGPU text/streaming/ChatClient, vision,
recognition, synthesis and image generation. Package controls, references and
tolerances remain those recorded in `loom-text-evidence.md`,
`loom-vision-evidence.md`, `loom-embedding-evidence.md`,
`loom-recognition-evidence.md` and `loom-synthesis-evidence.md`; the stable
runtime reruns the checks rather than assuming compatibility from GPU images.
The revised image suite passes independently (139409 ms), and the relocated
installed C++17 image consumers pass with llama enabled and disabled. The
separately compiled C++17 C ABI diagnostic passes too. These processes deny
network and inference subprocess creation. The final enabled/disabled regression
and restored-mutation results are recorded below.

An initial infinite raw-semaphore wait stalled in our own runner; that
diagnostic was terminated without touching another deployment. A subsequent
10 ms raw-polling implementation passed two complete native image runs and the
full 8-suite native matrix, but the installed consumer failed one long-prompt
oracle: expected `03fbf9e5f3c36b5bd36539de3e66d37b4c880fb619eb99141db032929eb100d9`,
received `8b44010567fb74a00d439fdbba46802d87c8963a32f6dfeaa40d6c3537ef615a`.
This preceded any deliberate mutation. The raw-polling shared-library SHA256 was
`0649c4de64edd3595bc062f86e2575177bf02deb2681d3e540f37bf28fbfc209`.
Its unchanged installed and native repetitions then passed. Two
unchanged stable publisher controls passed (80.9 s and 80.0 s). These outcomes
are retained, not averaged into a passing baseline. The first failed installed
run did not enable PNG saving, so its unexpected PNG is unavailable; the exact
expected/actual RGB hashes and successful cleanup remain in stderr.

The source's synchronous native helper supplies workspace-aware waits and an
explicit final consumer-retirement drain. A diagnostic using that helper
passed all original image references, interventions and residencies (139847 ms);
a separate GCC C++17 direct call also passed with full release. The adapter now
uses those same native wait/drain functions through its checked model binding,
while retaining generator cancellation checkpoints between parts. This corrects
the custom wait boundary to match the upstream native ownership contract; the
intermittent raw-polling mismatch's numerical cause is not established.
The revised split-generator implementation then passes the single image suite,
the complete eight-suite native matrix, and both installed image consumers.
These are independent new-path runs, rather than treating the raw-polling
candidate's successful repetitions as qualification. The stall, initial compile
incompatibilities and natural oracle mismatch are **not narrow mutation
evidence**.

The before/after pictures show the same 384x384 prompt, seed zero, package and
worker under the preceding development runtime and stable runtime. The visual
difference is subtle; the correction is established by the original exact RGB
oracle. Independent image review found a recognizable fox on snow, no obvious
corruption, and no obvious visual difference at the displayed size. It does not
waive any numerical check.

Reproduction commands (inside the supplied project container, with setup-only
fetches and package preparation already complete):

```sh
root=/mm/task/krea-upstream-stable
mm run --lock gpu -- python3 native/loom/setup.py \
  --work-dir "$root/adapter" --prefix "$root/native-prefix" \
  --source-dir "$root/runtime-source" \
  --system-archive "$root/hrx-system-e2c41a720363911c04606ce0f4417e2d55630352.tar.gz" \
  --dependency-cache /mm/task/feasibility/adapter-setup/dependencies --jobs 8
mm run --lock gpu -- cmake -S . -B build/linux_x64_debug \
  -DARBITERAI_ENABLE_LOOM=ON \
  -DArbiterLoomNative_DIR="$root/native-prefix/lib/cmake/ArbiterLoomNative" \
  -DVCPKG_MANIFEST_INSTALL=OFF
mm run --lock gpu -- ./build.sh
. /mm/task/step11-env.sh
unset ARBITERAI_LOOM_IMAGE_OUTPUT ARBITERAI_LOOM_SYNTHESIS_OUTPUT
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_also_run_disabled_tests --gtest_filter='LoomNative*Qualification.*'
```

The task-local environment script supplies explicit prepared package/reference
paths. Portable setup and package environment variables are documented in
`native/loom/README.md`; it is not an inference-time dependency.

The tests here establish this specific runtime/library/device combination.
They do not establish other devices, catalog variants, general image quality,
performance, simultaneous residency, or every injected native device-fault and
cancellation phase. Cross-modality adversarial lifecycle coverage, final all-row
qualification, CI and final user documentation remain steps 12–15. The existing
llama-disabled server/test build coupling also remains for step 14; the checks
here build and install its core library and invoke the public facade.

## Observed execution summary

| Check | Observed result |
| --- | --- |
| Original stable publisher test, unchanged | 1/1 twice; all three RGB references and six rejection cases |
| Native image facade qualification | Pass, 139409 ms |
| Complete native modality/owner/lifecycle matrix | 8/8 pass, 377838 ms |
| Relocated installed C++17 image consumer, llama ON | Exit 0 |
| Relocated installed C++17 image consumer, llama OFF core | Exit 0 |
| Separate C++17 C ABI image request and real release | `prepare=0`, `call=0`, `release=0`, session null |
| Unchanged native image ownership fixtures | 48/48 pass, 234 ms |

The revised native shared-library SHA256 is
`412ae08a964762387d2f0a514771308d4c04a3df91d24d68f623c4b01456412e`.
Both installed consumers resolve the separately relocated dependency. All eight
consumer translation units in each build use `-std=c++17` with public installed
headers and no upstream includes. The llama-OFF core archive has no undefined llama/ggml
symbols. The native version script exports only the twelve private C ABI entry
points. Compiler/dependency/source provenance and actual linked paths are in
the task evidence; inference requires the native shared library, prepared
packages and driver access, without the stable diagnostic wheel.

## Native ownership fixture

The unchanged stable-runtime target
`loom_tooling_target_amdgpu_serve_source_image_service_test` passes **48/48**
(234 ms), using the real AMDGPU compiler/device with the tiny, unlearned
`loom/src/loom/serve/fixture/image/prepare.loom` source. It exercises preparation,
specialization reuse, split advancement, cancellation and failure readiness
versus actual retirement. Some cases test upstream in-process HTTP projection
helpers; they do not establish product inference transport or learned quality.
The original first invocation omitted `LOOM_SERVE_TEST_MODEL_SOURCE` and failed
all 48 SETUP assertions with `source_path == NULL`. That invocation is preserved
as a harness error, never counted as runtime failure or falsification evidence.

```sh
root=/mm/task/krea-upstream-stable
mm run --lock gpu -- env \
  LOOM_SERVE_TEST_MODEL_SOURCE="$root/runtime-source/loom/src/loom/serve/fixture/image/prepare.loom" \
  "$root/adapter/build/loom/src/loom/tooling/target/amdgpu/serve/source_image_service_test"
```

These upstream fixture tests are unchanged and outside ArbiterAI's test patch;
they are supplementary native-entry/retirement evidence, not newly asserted
ArbiterAI behavior. The deliberate failures below exercise the changed project
identity check and image qualification helper.

## Final regression and falsification results

The identity mutation is a compiling one-line return-value change. The single
test and its complete four-test suite both fail only the intended assertion;
restoration returns the suite to 4/4 passing.

```text
test: LoomNativePackagingTests.ReportsPinnedIdentity
break: native/loom/adapter.c, arbiter_loom_system_revision()
       return ARBITER_LOOM_SYSTEM_REVISION; -> return "incorrect-runtime";
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests
         --gtest_filter=LoomNativePackagingTests.ReportsPinnedIdentity
failed with: arbiter_loom_system_revision() was "incorrect-runtime";
             expected "e2c41a720363911c04606ce0f4417e2d55630352"
also failed: none; LoomNativePackagingTests.* ran all four, only this one failed
```

The mutation is rebuilt and installed into both task-local native prefixes.
The single native image test fails at its first decoded RGB assertion with a
valid seed-1 image. The containing file's eight opt-in native suites run with the
same compiled mutation: seven pass, and only the image test fails (300777 ms).

```text
test: LoomNativeImageQualification.DISABLED_PreparedFacadeImage
break: native/loom/session.c, image_call(), immediately before generator capture
       insert request.seed=1; (discard the caller's seed)
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests
         --gtest_also_run_disabled_tests
         --gtest_filter=LoomNativeImageQualification.DISABLED_PreparedFacadeImage
failed with: reference384-cycle0 decoded RGB expected
             1fa3abfee384892e15236b6ae86ffd5294e32ec4cdf64476b9f1296c6b414d29;
             got 2500b10f2816a4fb41c7d16d4f7083089f24d3a904082c95cf8c04c97645fa8a
also failed: none; --gtest_filter=LoomNative*Qualification.* ran all eight,
             the other seven passed
```

The installed consumer's isolated invocation and complete installed suite fail
the identical assertion. Both return qualification-failure exit 6 and complete
successful failure cleanup. The containing suite runs nine commands: host,
four ABI tests, lifecycle, text, vision, embeddings, recognition, synthesis and
image. The eight other commands return 0.

```text
test: installed_loom_image (tests/installedLoom/image.cpp)
break: native/loom/session.c, image_call(), insert request.seed=1;
command: mm run --lock gpu -- /mm/task/krea-upstream-stable/consumer/installed_loom_image
         "$ARBITERAI_LOOM_IMAGE_PACKAGE" "$ARBITERAI_LOOM_IMAGE_REFERENCE"
failed with: Image qualification failed: reference384-cycle0: RGB reference
             expected 1fa3abfee384892e15236b6ae86ffd5294e32ec4cdf64476b9f1296c6b414d29,
             got 2500b10f2816a4fb41c7d16d4f7083089f24d3a904082c95cf8c04c97645fa8a;
             exit 6, successful retirement (exit 7 would indicate cleanup failure)
also failed: none; run-consumers.sh /mm/task/krea-upstream-stable/consumer
             seed-mutant-installed-suite 6 ran all nine commands;
             only installed_loom_image returned the expected failure
```

Saved exact source copies restore both mutated files; SHA256 verification reports
`native/loom/adapter.c: OK` and `native/loom/session.c: OK`. The restored native
image suite passes (136907 ms), and the restored installed C++17 image consumer
returns 0 with all original references, interventions, two residencies and
unavailable-device recovery. The restored working diff contains only the intended
stable-runtime/ownership changes; the captured `adapter.c` diff and pre-commit
staged diff are empty. Neither mutation remains. The earlier four
`LoomImageTests.*` test-first failures and recipes remain in
`docs/loom-image-evidence.md` and the task's prior step-11 evidence. No new test
uses a build, fixture or broad unconditional failure as its falsification.


The final `./build.sh` with Loom enabled passes, followed by the selected
deterministic/facade regression suites: **318/318** (77017 ms). Its eight
opt-in learned tests are disabled in this ordinary selection and were explicitly
requested and passed separately above. The final Loom-disabled `./build.sh`
and selected suites pass **273/273**. Disabled configuration explicitly sets
`CMAKE_DISABLE_FIND_PACKAGE_ArbiterLoomNative=TRUE`; CMake reports this variable
unused because it never performs that discovery. `nm -u libarbiterai.a` contains
no `arbiter_loom_` dependency, and `ldd arbiterai_tests` contains no native Loom
library. The prohibition variable is then removed and Loom remains OFF, its
default. Both builds and all these commands run directly in the supplied
container under `mm run --lock gpu`. The separate llama-OFF core build and
installed consumers above remain valid; full llama-OFF server/test build
integration is deliberately left to step 14.

The final setup reruns original-source archive verification and regenerates
`provenance.json`. Every current adapter-source hash (including both overlays
and README) matches the installed manifest; native and relocated binary hashes
match the value above. Both public installed consumer builds contain eight
C++17 translation units with no upstream source includes. `git diff --check`
passes. Scripts, exact mutation/restoration copies, full stdout/stderr, publisher
results, manifests and reference PNGs are preserved with task 1141's evidence.
