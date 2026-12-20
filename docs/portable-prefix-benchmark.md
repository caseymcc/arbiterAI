# Portable prompt-prefix measurements

`PortablePrefixBenchmarkTest.PreparationFirstSaveResidentPortableAndPressure`
is an opt-in, assertion-bearing fixture in the ordinary test binary and existing
CI cache selector. Set `PORTABLE_PREFIX_BENCHMARK=1` to execute it. It has no
latency threshold. Missing model files, unsupported mapping, failed requests,
wrong actual reuse counts, missing captures, failed state copies or invalid cache
accounting prevent publication of the JSON artifact.

## Reproduction

Run inside the project container, after obtaining references with `mm ref get
qwen-gguf-reasoning-test` and `mm ref get qwen35-0.8b-vision-test`. Build with
`mm run --lock gpu -- ./build.sh`. Take a separate lease for each measurement:

```bash
(
mm lock acquire --until-exit "$BASHPID" quiet gpu picard
PORTABLE_PREFIX_BENCHMARK=1 \
PORTABLE_PREFIX_BENCHMARK_MODEL=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
PORTABLE_PREFIX_BENCHMARK_SCENARIO=long_system \
PORTABLE_PREFIX_BENCHMARK_TOKENS=22000 \
PORTABLE_PREFIX_BENCHMARK_REPETITIONS=3 \
PORTABLE_PREFIX_BENCHMARK_GPU_LAYERS=99 \
PORTABLE_PREFIX_BENCHMARK_OUTPUT="$MM_TASK_DIR/attention-long.json" \
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter=PortablePrefixBenchmarkTest.PreparationFirstSaveResidentPortableAndPressure
)
```

For the marked first-user case use `SCENARIO=marked_guidelines` and
`TOKENS=8192`. For hybrid use
`MODEL=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf` with the same
scenario settings. These are full environment variable names with the
`PORTABLE_PREFIX_BENCHMARK_` prefix, as in the command above. Outside master-mind,
use the project's container workflow and arrange an idle machine.

`TOKENS` is a minimum actual stable endpoint, not a character count or a promise
of exactly that many tokens. The fixture appends numbered guidelines until
whole-prompt rendering/tokenization yields a verified endpoint at least that
large. The actual endpoint and complete prompt length are recorded. Range:
1,024–30,000; default 22,000. Repetitions: 1–20, default three. One additional
complete warmup trial is recorded and excluded from summaries. Offload defaults
to 99 layers; zero requests CPU execution. An explicit model file and output
path are required.

## Workload and controls

Both workloads use the exact audited Simple ChatML template recorded in JSON,
four inference/batch threads, one slot, context `TOKENS + 2048`, batch/ubatch
512/128, f16 K/V, disabled flash attention, no adapters, no speculation, disabled
periodic partial checkpoints, and greedy sampling. The long-system case puts
the numbered guidelines in the initial system message. The marked-guidelines
case puts them in the first user message with `cacheCheckpoint=true`, followed
by an assistant acknowledgment and a changing final user task. Its short initial
system message is also captured automatically. ArbiterAI does not infer a
first-user mark. The final task changes from A to B; the output request is one
raw model token. The prompts contain neither media nor tools.

Each mode gets a fresh engine/context and fresh shared cache/counters. Model
loading, context allocation, synthetic input construction and the full warmup
are outside reported request intervals. Modes rotate order between trials. All
modes use the same model weights, template, sampling and engine options:

| Mode | Setup before measured B | Allowance / expected reuse |
| --- | --- | --- |
| Cold | Empty context | Zero cap and `cache_prompt:false`; decode full B |
| First save | Empty context | 1 GiB; decode full B and publish its nonterminal endpoints |
| Resident | Complete A; leave its state available | 1 GiB; choose longest usable resident or host candidate |
| Portable | Complete A; discard resident state; overwrite source with unrelated request | 1 GiB; restore exactly the longest stable endpoint |
| Pressure | Complete A; overwrite source; run two distinct long projects | Same cache, shrunk to `min(1 GiB, 2 * retained bytes after overwrite + 1 MiB)`; require eviction and loss of full stable-prefix reuse |

Portable uses the existing test-only `SlotEngineTestAccess::forgetResidents`
helper on the engine worker before the unrelated overwrite. It clears target,
draft and resident bookkeeping without exporting another completed session.
This isolates boundary copies: an ordinary completed attention session can
legitimately offer a slightly longer usable prefix and win selection. The
helper's elapsed time and the unrelated request's full timings are recorded
separately; neither is added to B's first-token interval. This is a controlled
boundary-restore benchmark, not a claim that normal displacement suppresses
session admission. Pressure uses ordinary request admission, so completed
sessions and unique portable boundaries compete under the same cap. The
resident control also uses ordinary longest-prefix selection; on a hybrid
without a usable resident rollback it may restore the portable boundary.

## Metric boundaries

`end_to_end_first_token_ms` starts before the provider's real
`tokenizePrompt`, including message sanitization, template rendering,
whole-prompt tokenization and endpoint mapping. It includes
`prepareGeneration` (sampler construction and prompt priming), engine queueing,
outgoing-session admission, lookup, incoming copies, suffix/full prefill,
additional decode batches at stable boundaries, boundary serialization and
sampling. It ends at the first **raw model-token callback**, before parsing that
token. It excludes model loading, outer ArbiterAI dispatch/model lookup, HTTP
transport, response buffering and client display. It does not measure first visible content when a template holds tokens
back or a token is a reasoning/control token. `end_to_end_finish_ms` includes
parser completion and the engine returning after that single sampled token.

`render_tokenize_ms`, `boundary_mapping_ms` and `generation_prepare_ms` expose
preparation. Mapping time is nested within render/tokenize, not additive.
`engine_prompt_ms` retains the engine's existing narrower boundary: it excludes
request preparation and incoming restoration. Each request records before/after
snapshots of existing shared-cache diagnostics and their deltas: saves,
portable saves, bytes, attempts, hits/misses, evictions, copy elapsed time,
boundary stops and boundary handling elapsed time. `boundary_ms` includes nested
`save_ms`; do not sum them. A first-save versus cold difference includes both
copying and extra prefill splits, as well as ordinary run-to-run variation; it
is not an isolated causal estimate of split cost. Boundary stops identify the
actual extra checkpoint endpoints visited, including the short automatic system
boundary in the marked case. Warm compatible endpoints add no stops.

Bytes are charged cache-owned storage, including target/draft/drafter payload,
tokens/index/metadata and reserved transient buffers, not process RSS, allocator
headers, backend-internal scratch, model weights or device KV. Retained, reserved,
peak-owned and cap values are recorded. Shrinking the pressure cap can leave a
historical peak above its new value; it does not establish a current overrun.
Counters are independent per mode, cumulative across setup and B, with request
deltas separately recorded. Snapshots assert no save/restore failure and no
outstanding reservation. Timing runs impose no flaky speedup threshold or
bit-identical-text expectation across different GPU decode splits. Raw first
token IDs remain in the artifact; matched-layout state/logit correctness belongs
to the executed regression matrix in `portable-prefix-regression-evidence.md`.

## Measurement status and host prerequisite

Task #1106 step 9 has **not collected the required performance evidence**.
On 2026-12-20, localworker-native returned `granted: [gpu, picard]` and
`ignored: [quiet]` for the required per-job acquisition. Its lock status exposes
only those two managed pools, `shared.resources: []` and `worker: {}`; no worker
version/release is available. This is existing master-mind issue #1117, with a
new report and raw lock evidence from run 38736. Both managed pools exclude
competing jobs that use them, but do not establish an enforced quiet host.

The small fixture runs validate assertions and artifact generation only. They
are not accepted latency measurements. No 22K-token or marked-guidelines
performance result, first-save overhead, speedup, universal bytes/token value or
fully controlled quiet-host claim is made. Collect the four commands described
above (attention/hybrid × long-system/marked-guidelines) only after the required
quiet exclusion is supported, or after an explicit consumer-approved replacement
measurement protocol. Keep one full warmup plus at least three measured trials,
per-request JSON, stdout/stderr, XML, environment/model digests and active lock
status. Summarize medians with ranges and paired first-save-minus-cold elapsed
times, retaining all raw trials. Final public API/review documentation remains
step 10.
