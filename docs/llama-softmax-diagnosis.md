# Task 1150: cold-reload softmax abort diagnosis

Status: step 1 prepared on 2027-01-01, run 57918, localworker-native.
The original crash remains confirmed and unresolved. No new inference or build
has run in this step. Exposure and causal localization are pending steps 2–4.
Passing historical retries do not establish a fix.

## Preserved original evidence

Fetch the original evidence independently:

```bash
mm ref get r33949-task-review33949-softmax-abort-evidence.tar.gz
mm attachment 4209
```

The first reference contains `softmax-abort-evidence.tar.gz`; attachment 4209
is `review-1102-33949.tar.gz` (download filename has a `4209-` prefix).
Both original archive byte streams are copied into
`$MM_TASK_DIR/softmax1150/original/`, extracted separately from new attempts,
and indexed by `SHA256SUMS` and `EXTRACTED-SHA256SUMS`.

| Original archive | SHA-256 |
| --- | --- |
| softmax-abort-evidence.tar.gz | `362d3797a86e21db2bac52dd7d3f84cef1018301a6cbc36a3d2e04a7cdeed26d` |
| review-1102-33949.tar.gz | `391094499bf6e874866ef33a3e7d46e8fa9993b5e34513ea67194cea0b577aec` |

The softmax archive embedded in attachment 4209 is byte-identical to the
independent reference. The reference description's old test line `3602` is
incorrect: the reviewed source declares the lifecycle test at line **3614**.

| Saved attempt (review 33949) | Started / completed tests | Completed lifecycle iterations | Outcome |
| --- | --- | --- | --- |
| `fixed-affected-suites` | 84 / 83 | 0 | exit 134, SIGABRT, missing final XML |
| `runtime-reload-isolated`, repeat 3 | 3 / 3 | 3 | passed; final XML contains only one iteration |
| `retry-affected-suites` | 94 / 94 | 1 | passed, no skips/failures |

The original `abort-command.json` reports `total=0` because no XML finalized.
It describes an aborted attempt, **not** a successful zero-test execution.
Its stderr retains the b12977 `ggml_compute_forward_soft_max_f32`
`!isnan(wp[i])` assertion at `ggml-cpu/ops.cpp:6019`.
The stdout retains successful A/B prefills, Ready promotion and host restoration,
followed by full unload, fresh model/context construction and a cold-prefill
abort before restoration on the new engine. This sequence does not establish
which earlier operation, tensor or owner caused the NaN.

The original combined execution order, read from stdout, is:

1. 81 `ModelRuntimeTest` cases.
2. `LlamaRuntimeSessionCacheTest.LiveCapReachesAnAlreadyLoadedEngine`.
3. `LlamaRuntimeSessionCacheTest.TwoLoadedEnginesShareOneAllowanceAndGenerationIsolation`.
4. `LlamaRuntimeSessionCacheTest.ReadyUnloadAndResetReleaseOldGenerations` (aborted).
5. On the successful retry only: the other two cache cases, then eight
   `SlotSessionRollbackTest` cases.

The colon selector's text order is not execution order. Full names and order are
preserved in `inventory/revisions-and-order.json` and the raw stdout/XML.

## Frozen source identities

`mm git fetch` resolved `origin/main` to the same SHA before and after fetch
on this run. The task branch starts at this main; it does not start at the
planning checkout's historical baseline.

| Configuration | Full SHA | Selected suite declarations (runtime / cache / rollback) |
| --- | --- | --- |
| Historical cache-free main | `28a06cac6c6c25c4a00b3639e5b844931b0c8e11` | 79 / 0 / 0 |
| Reviewed failing feature | `1d855d14ea965dd18ce6e3c6bced36ca22adebf2` | 81 / 5 / 8 |
| Merged successor, supplemental only | `48371846c7faebd4dcc0270f8388969f0c78d63a` | 81 / 5 / 8 |
| Execution-time merged main | `d0bffc8ce10f803414a0e859733fe476e89628d4` | 82 / 7 / 8 |

All objects are locally available. The historical baseline and successor are
ancestors of execution-time main; the reviewed failing commit itself is not.
Do not substitute the successor for the reviewed commit without declaring it.
Source declaration rosters are recorded by file; source order across translation
units is not asserted to establish GTest registration order.

The existing binary's non-inference `--gtest_list_tests` reports 97 selected
cases in runtime → cache → rollback order. Relative to the original retry it
adds `ModelRuntimeTest.SlotTelemetrySnapshotsFollowLiveEngineAndDropPreviousIncarnations`,
and two cache cases **before** the original predecessors:
`NonterminalSystemPrefixSurvivesHybridSourceOverwrite` and
`PortableBoundaryUsageAndDiagnosticsReachLibraryAndHttp`.
This roster is explicitly unverified against a fresh build. Run current main's
actual combined selector first, then separately select the original named
predecessors plus lifecycle case; do not delete/reorder current cases.

## Fixture, dependency and host inventory

All five model references from original `review33949/run.py` were fetched.
All six named files exist. Exact fixture replay is available at the file level;
the old run did not preserve their SHA-256 values, so byte identity with the
historical run is unknown.

| Environment variable | Reference-relative file | Current SHA-256 |
| --- | --- | --- |
| NOTHINK_MODEL_PATH | qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf | `6a1a2eb6d15622bf3c96857206351ba97e1af16c30d7a74ee38970e434e9407e` |
| THINK_MODEL_PATH | qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf | `e150ed544dfe6016930c026a93913a5e3184181ebfe6ab2223ae01dd0491784c` |
| MTP_MODEL_PATH | qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf | `49738991d8d1441056f9048043a518bf61ff8c83bb51eed9b621358f7797da30` |
| TINYGEMMA3_PATH | tinygemma3-vision-test/tinygemma3-Q8_0.gguf | `7566ae7219c93ea2ecc692a931ee122d30c55261d0e2c3347acb8b939d2e9abd` |
| MOE_MODEL_PATH | stories15m-moe/stories15M_MOE-Q8_0.gguf | `c7aa6863f9a4b3cdf19716e2c95622dcbd3bd06989324bf1ac8e60486ef8e881` |
| MOE_LORA_PATH | stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf | `d1e0617d7e10de960639d18a4620ec8c6bb56343f45692830d3634a1a3e1fe1a` |

Paths are `/refs/` plus the table entries. Fetch each reference again on a new
run before reading it; presence alone is not reference registration.

Fixed primary fixture: one slot, context 1024, threads/batch threads 4,
batch/ubatch 256/64, zero GPU layers, CPU KV, flash attention off, speculation
`none`, host cap 128 MiB where supported. Prompt is the fixture's
`"red orange yellow green blue violet silver gold. "` repeated 12 times,
tokenized with add/parse-special both true. B copies A and sets its first
token to its last token. Direct `SlotJob.maxTokens` defaults to zero:
prefill only. Token IDs have not been independently captured yet.

The step-1 inventory preserves CMake options, installed vcpkg status and
llama-cpp ABI/SPDX records, dependency archive hashes, port/patch bytes,
compiler/OS/CPU/device details and relevant environment. The current port pins
b12977, port-version 1, upstream source SHA-512
`d2c3add633ad3fdc91b22ba3289de487769b9dc6ce39229deb7763e9972a776fbb9d74a7bb00cb46bd0e09dafe38a78ad2963bf58765163dabff2c5d9be68c21`,
the GGML_MAX_NAME patch, Vulkan on, common/mtmd on, upstream tests/examples/tools/
server/app/UI off. The installed ABI/SPDX is evidence of the available
dependency, not proof that every future rebuilt binary uses identical inputs.

Current host: Linux x86-64, Ubuntu container, GCC 13.3.0, Ryzen AI MAX+ 395.
Locked `vulkaninfo --summary` reports AMD RADV GFX1151, PCI device 0x1586,
Mesa `25.2.8-0ubuntu0.24.04.5`, Vulkan device API 1.4.318. It also lists
llvmpipe. The original abort log identifies RADV GFX1151 and Vulkan0 compute
allocation despite CPU KV/zero GPU layers; the exact old driver version,
model hashes and full old toolchain are unknown.

Existing, **not rebuilt in this step**, binary SHA-256:
`416022c88ef28591b2fddd702c6bab21550e5744f742e436abfa843d67fa31d8`,
ELF build ID `9bbfa205388e960074a9cb259c2f18ef23be9a69`.
The old review archive records final binary SHA-256
`5cc807bd3e3be139133f4fe0e9d0e0d7f7fdda06e16a33fd83c20d8b6db0f30a`;
it is an archived final-build receipt, not an independently recovered abort
executable. No executable or useful core/backtrace is included in the original
archives. `gdb` and `coredumpctl` are currently absent; the kernel core pattern
pipes to host systemd-coredump. Arrange debugger/core access before diagnostic
replays; local dependency source trees from the assertion path are absent.

## Allocation declared before inference

Hard total: **40 launched inference-test processes or 5,400 cumulative execution
seconds**, whichever comes first. Per-process timeout is at most 900 seconds.
Debugger/instrumented executions consume the same ledger. Setup/build and lock
waiting are reported separately. No automatic extension or retry-until-green.

| Pool | Maximum launches | Maximum execution | Initial finite allocation |
| --- | --- | --- | --- |
| Reviewed feature exposure | 10 | 25 min | combined selector 1; isolated fresh 6; isolated repeat-5 processes 3 |
| Execution-time main exposure | 10 | 25 min | actual combined selector 1; isolated fresh 6; isolated repeat-5 processes 3 |
| Historical equivalent exposure | 8 | 20 min | equivalent full lifecycle fresh 4; repeat-5 processes 4 |
| Focused controls | 8 | 12 min | 4 one-factor controls × reviewed/current, one process each |
| Localization | 4 | 8 min | evidence-led debugger/instrumented replays, no blind repetition |
| Total | 40 | 90 min | 12 launches / 20 min reserved for controls/localization |

The first two exposure pools allow at most 22 lifecycle completions each;
historical allows 24 equivalent lifecycles. These are allocations, not results.
The four focused controls are verified CPU execution, cap zero, Ready-only
promotion, and original-named-predecessor execution. Compare each to the matching
exposure settings. Baseline includes full unload/reload and combined/isolated
orders. CPU control must explicitly address `op_offload` and verify actual
model/KV/tensor/compute placement; zero layers alone is never CPU-only evidence.
Historical has no host-cap control; use its existing APIs without importing the
feature. Any reallocation must be declared with evidence and remain within
40/90, preserving the reserved allowance until it is used.

As of step 1 all pools have **0 launches, 0 completed lifecycles, 0 execution
seconds**, no new failures/skips/timeouts. All exposure/control cells are unrun
because this run handles preparation only. Locked setup commands were Vulkan
device inventory and GTest listing; neither executed a test or inference.
Initial preparation was not comprehensively timed; no build time was incurred.
Capture records timed inventory/setup, inference execution and inference lock
request latency separately for future attempts.

## Retained capture and initial replay recipe

`scripts/diagnostics/softmax1150.py` is an opt-in diagnostic tool. It does not
change production behavior or default test gates. `inventory` captures metadata
without inference. `run` creates a unique attempt, inventories inputs, copies
both original archives, requires an explicit build receipt/settings, then uses
`mm run --lock gpu` to launch exactly one inference process. Raw stdout/stderr,
per-attempt XML, request, launch timing, exit/signal/timeout, actual execution
order and completed lifecycle count are retained. Missing/invalid XML, nonzero
exit, skips, zero matches and incomplete repetitions cannot pass.

Use `./build.sh` under the required lock, retain separate build stdout/stderr,
and verify the source/dirty patch, dependency and executable identities before
inference. Build each frozen configuration independently without switching the
task branch. Historical needs the equivalent diagnostic fixture in step 2.
Do not use the existing unverified binary as a freshly built baseline.

After fetching all references, preserving the two archives under the task
directory, and building the intended source, prepare settings JSON containing:

```json
{
  "build_identity": {
    "source_sha": "<full source HEAD>",
    "executable_sha256": "<sha256 of that build's arbiterai_tests>",
    "build_log": "<absolute preserved build stdout path>",
    "build_stderr": "<absolute preserved build stderr path>"
  },
  "lifecycle": "original complete fixture; cap 128 MiB; mixed CPU/Vulkan",
  "lifecycle_test": "LlamaRuntimeSessionCacheTest.ReadyUnloadAndResetReleaseOldGenerations"
}
```

Both build streams are copied into each attempt. Add exact settings,
diagnostic patch identity and prompt/token artifacts to this JSON
as controls/harnesses become available. Then run the combined selector first:

```bash
python3 /app/scripts/diagnostics/softmax1150.py run \
  --repo <frozen-source-directory> --configuration reviewed --pool reviewed \
  --settings "$MM_TASK_DIR/softmax1150/reviewed-settings.json" \
  --selector 'ModelRuntimeTest.*:SlotSessionRollbackTest.*:LlamaRuntimeSessionCacheTest.*'
```

The original unwrapped command is:

```bash
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:<unique-attempt-path> \
  --gtest_filter='ModelRuntimeTest.*:SlotSessionRollbackTest.*:LlamaRuntimeSessionCacheTest.*'
```

Prefer capture so budget accounting cannot be forgotten.
`--repeat 5` keeps repeated lifecycle runs in one process.
The budget ledger is `$MM_TASK_DIR/softmax1150/attempts/budget.json`; an interrupted
worker conservatively charges its reserved timeout. Never delete/reset it
between steps or hosts. Transfer it with evidence; a new host must resume it.
No launched inference attempt exists in this step.

## Capture validation and falsification

Owning check:
`python3 scripts/diagnostics/softmax1150Check.py`.
It runs one model-free test with 14 cases covering positive controls,
crash/signal/timeout, absent/malformed/empty XML, skipped/failed/not-run XML,
stdout completion and repeated-process accounting.
Reclassification of the real archived abort is nonpassing (84 started,
83 completed), and the real three-iteration/94-test retries pass separately.
A separate model-free synthetic child verified worker result writing and budget
charging; a 40-entry synthetic ledger then refused another launch. These
receipts live under `validation/synthetic-worker`, outside the real attempt
ledger, and consume no inference allocation.

```text
test: CaptureTest.testRejectsIncompleteCoverage
break: scripts/diagnostics/softmax1150.py:197, summarize:
       code == 0 -> code in (0, 134)
command: python3 scripts/diagnostics/softmax1150Check.py CaptureTest.testRejectsIncompleteCoverage
failed with: AssertionError: False != True : nonzero-with-xml
owning suite: python3 scripts/diagnostics/softmax1150Check.py
also failed: none; only the same test/subcase failed (one test total)
restoration: exact backup bytes restored, SHA-256 recorded in validation/results.json;
             restored owning suite passes
```

No C++ test or runtime/backend behavior was changed. No stress loop was added
to the default gate. The model-free capture check is narrowly falsified; it
does not claim to pin backend placement.

## Evidence location and next step

Preparation bundle reference:
`task1150-step1-preserved-evidence-run57918`.
It includes original archive bytes/checksums, extraction, revision/order
inventory, host/dependency/fixture inventory, classification receipts and the
mutation/restoration receipts. The versioned scripts and this document identify
the capture behavior; raw preparation files live under `$MM_TASK_DIR/softmax1150`.

Next discriminating execution: build the exact reviewed failing feature with
the preserved fixture environment, and run the original combined selector/order
under the matching RADV device before isolated minimization. Independently
characterize execution-time main and the historical equivalent as allocated.
No ownership or root-cause conclusion is supported yet.
