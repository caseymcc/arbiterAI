# Step 11: publisher Release SDK diagnostic control

Historical development-SDK result. Status and next-action statements below
refer to that pin. The later user-requested stable control and native
qualification are recorded in
[the stable-runtime evidence](loom-image-stable-control.md).

**At this development-SDK pin, step 11 remained blocked.** On 2026-12-29 the exact upstream Krea
`image_source_bounded_workspace_test` failed its first learned RGB assertion
on `localworker-native`. A separate same-input 384x384 control using that
SDK produced a PNG byte-identical to the preceding direct native adapter
result. Neither result matches the publisher oracle.

This control was explicitly requested by the user. Its upstream Python
harness launches `loom-serve` and uses loopback HTTP solely for diagnosis.
It does not qualify the product's in-process path or introduce a service
dependency. No product code, numerical code, oracle or repository tests
changed. No deployment was stopped or evicted.

## Exact pins and setup

| Input | Identity |
| --- | --- |
| Library | `ROCm/hrx-loom-library@8966651c36f2895cd53ac904e32954f9213a4c55` |
| Library location | `/mm/task/feasibility/library` |
| HRX source pin | `0c6717c6e97a6c8a319599f48f15f7f888c1558f` |
| Publisher SDK | `hrx_loom-0.3.1.dev0-py3-none-manylinux_2_39_x86_64.whl` |
| SDK SHA256 | `1546c9aaa41952e18ea0bcebad4c0bf061bdef919593b91e6e19f97e7fb58969` |
| SDK Actions run / artifact | `49632338497` / `16924971510` |
| Installed `loom-serve` SHA256 | `04ca1f1b37f0484f2d3087137066b50c0f50e1a19be5274e4cde25ccb0381ade` |
| Bazel | `9.3.2`, matching `.bazelversion` |
| Bazel Linux x86-64 SHA256 | `2e14c55c298752d71e8a0bbd762665ffce5966c9ad00ec5d1a8b82a58e7bfa06` |
| Prepared assets | `/mm/task/feasibility/packages/krea-2-turbo` |
| Selection | `image-bounded-workspace` / `image` / `int8-convrot` / `source` |

The staged wheel digest was verified against `build_tools/ci/sdk.json`
before installation. It was installed with `--no-index --no-deps` into a
new container-local virtual environment. Bazel was absent, so its binary
and matching digest were fetched from `releases.bazel.build`. Setup fetched
Bazel rule/toolchain dependencies and the exact pinned HRX source; it did
not acquire model weights. The prepared acquisition was reused.

All 896 original library archive files were compared after setup. The only
difference was Bazel's generated `MODULE.bazel.lock`, updated by upstream
`setup --sdk --lockfile_mode=update`; that generated version is retained
in evidence and the original file was restored afterward. The upstream
test, reference, model programs and BUILD files are unchanged.

Commands inside the supplied project container:

```sh
control=/mm/task/krea-upstream-control
python3 -m venv "$control/venv"
"$control/venv/bin/python" -m pip install --no-index --no-deps \
  "$control/hrx_loom-0.3.1.dev0-py3-none-manylinux_2_39_x86_64.whl"
export PATH="$control/tools:$control/venv/bin:$PATH"
cd /mm/task/feasibility/library
mm run --lock gpu -- python dev.py --verbose setup --sdk
mm run --lock gpu -- \
  env LOOM_MODEL_ASSETS=/mm/task/feasibility/packages/krea-2-turbo \
  bazel --batch test \
  //model/krea/Krea-2-Turbo/test:image_source_bounded_workspace_test \
  --config=amdgpu --strategy=TestRunner=standalone \
  --test_env=LOOM_MODEL_ASSETS --test_output=all \
  --nocache_test_results --jobs=4 --color=no --curses=no
```

Setup succeeded. The test target built and actually executed once, failing
in **44.2 seconds**; Bazel exited **3**, the Python test exited **1**, and
the harness reported native server shutdown **0**. It failed at
`image_check.py:193` inside `compare("default", ...)`, after PNG decoding
and geometry validation. It was not a build, fixture or import failure.

The bounded-workspace preset's default is **1024x1024**, text context 512,
eight steps, workers 4, seed 0 and prompt `a red fox in the snow`.
The unchanged upstream harness controls its own service admission;
ArbiterAI's separate 28-GiB managed-backing allowance is not applied here.
The card's 805306368-byte workspace allowance is not total memory.

| Exact upstream 1024x1024 decoded RGB SHA256 | Value |
| --- | --- |
| Publisher expected | `aa043ee4401796e7e114d6a17466880cb26484b23f560e51c22cbb2b9b43a667` |
| Release SDK observed | `9eaf8457800455b100c65ca5945906d410620bb655f0bce549103a6419ebc819` |

The original test raises before saving failed pixels. Its subsequent
384x384, long-prompt and invalid-request cases were not reached.
No upstream assertion was disabled to reach them.

## Supplemental comparison with the direct native result

To compare the same geometry as the preceding native failure, an
evidence-only `compare384.py` invoked the installed Release SDK's
`loom-serve` with the Bazel-built bounded-workspace card and prepared
assets. It imported the unchanged publisher `image`, `decode_png`,
`stage_model` and server harness helpers. It requested the same prompt
and seed with explicit `size="384x384"`, saved the PNG, joined the server,
and asserted the original publisher hash. It exited **1** on that
assertion; server shutdown was **0**.

```sh
mm run --lock gpu -- \
  /mm/task/krea-upstream-control/venv/bin/python \
  /mm/task/krea-upstream-control/evidence/compare384.py
```

| 384x384 decoded RGB SHA256 | Value |
| --- | --- |
| Publisher expected | `1fa3abfee384892e15236b6ae86ffd5294e32ec4cdf64476b9f1296c6b414d29` |
| Release SDK observed | `fcc50a16871925d6f40318345ff93cf93613acd21b64d1d749fbad23da25919f` |
| Prior direct native observed | `fcc50a16871925d6f40318345ff93cf93613acd21b64d1d749fbad23da25919f` |

Both PNG files also have the same full-file SHA256:
`3d0e912cf18c74b0a520dc5c5755e64f283222206719df851ed8709742543adb`.
The byte comparison returned true for both PNG and decoded RGB.
Image-review confirmed the narrow visible comparison: matching red fox
in snow without obvious corruption. It explicitly did not waive the
failed numerical oracle.

This rules out a discrepancy unique to ArbiterAI's facade/private adapter
for this request. It does not establish the root cause, a general upstream
bug, qualified images, or a replacement oracle.

## Worker and published CI differences

| Fact | This worker | Staged publisher gfx1151 report |
| --- | --- | --- |
| Kernel | `7.0.0-48-generic` | `7.0.0-44-generic` |
| AMDGPU module srcversion | `2D617CF7524C5869599930A` | `33F1433450E7B3F0972D7EC` |
| XDNA module srcversion | `164AA59DE545F6F8216470A` | `2AA7392A3D81D77FCF935F4` |
| GPU PCI address | `0000:f4:00.0` (preceding host inventory) | `0000:c4:00.0` |
| GPU PCI revision | `0xc1` | `0xd4` |
| GPU SMC firmware | `0x0a640500` | `0x00646e00` |

The container independently reports Ubuntu 24.04.5 LTS. The preceding
host inventory reports Ubuntu 26.04.1 LTS; this run did not independently
reread host userspace OS information. The container OS is not host evidence.
Full readable GPU firmware values are retained in `worker.json`.
This control used AMDGPU and says nothing about NPU qualification.

Before inference, MemAvailable was **27481168 kB** of MemTotal
127102008 kB. GPU GTT total/used was
130152456192/58835939328 bytes; VRAM total/used was
2147483648/2115891200 bytes. These aggregate apertures/use are not
measured free native device memory. Total/peak memory of the upstream
test was not measured. GPU locks were released after each command.
The worker version/release remains unavailable (`worker={}`).

The user-supplied gfx1151 job/run identifiers are
`153054355999` / `49688055009`. Its staged test filters explicitly exclude
`manual`; this learned-model target carries `manual`. That green job
therefore provides no passing learned-image reference on this worker or
on the publisher's differing PCI/kernel/driver combination.

## Evidence and remaining work

The task evidence archive contains setup output, exact upstream test
stdout/stderr/exit/test XML/server diagnostics, SDK inventory, library
integrity report, generated setup files, the supplemental diagnostic
script/comparison/PNG, staged CI hardware and filters, worker inventory,
image-review and the existing Loom-disabled regression log.
The local evidence root is
`/mm/task/krea-upstream-control/evidence`.

Existing `--gtest_filter='Loom*'` tests in the default Loom-disabled
binary pass **5/5**. No tests were added or changed in this run, so no
new test mutation claim applies. The supplemental diagnostic is
deliberately failing evidence, not a retained passing qualification test.
The earlier real-image tests still require a passing baseline and narrow
falsification after the numerical blocker is resolved.

The publisher oracle remains unchanged. Step 11 requires a supported
pinned device/runtime/package combination that passes it, or
publisher-validated raw pixels and justified tolerances for this exact
worker. Steps 12–15 remain untouched. The service control is not a
product workaround.
