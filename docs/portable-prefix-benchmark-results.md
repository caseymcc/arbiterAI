# Portable prompt-prefix full-size measurements

Task #1106 step 9, run 39182, 2026-12-20–21 UTC. The task owner approved repeated
relative comparisons on the busy localworker-native host after the previous run
established that `quiet` is ignored. Each workload requested `quiet gpu picard`
and held the two managed pools. These are not quiet-host measurements.
Five measured trials and one excluded full warmup ran per workload, rotating
controls so each occupied each position once. All samples enter the medians
and complete ranges; none were discarded.

## Environment and scope

Project container: Ubuntu 24.04.5 LTS, GCC 13.3.0, AMD Ryzen AI MAX+ 395
(32 logical CPUs), 130,153,218,048 bytes system RAM, Radeon 8060S / Vulkan
RADV GFX1151, pinned llama.cpp b12977, debug build. Starting source:
`3ff2c3a`; only documentation changed during collection.
Container packages: Mesa Vulkan drivers `25.2.8-0ubuntu0.24.04.5`,
Vulkan loader `1.3.275.0-1build1`.
`mm run --lock gpu -- ./build.sh` passed before measurement.
Both references were retrieved again through `mm ref get`.

| Model / reference | File SHA-256 |
| --- | --- |
| Qwen2.5-1.5B-Instruct Q4_K_M / `qwen-gguf-reasoning-test` | `6a1a2eb6d15622bf3c96857206351ba97e1af16c30d7a74ee38970e434e9407e` |
| Qwen3.5-0.8B Q8_0 / `qwen35-0.8b-vision-test` | `49738991d8d1441056f9048043a518bf61ff8c83bb51eed9b621358f7797da30` |

Both use one slot, four threads, 512/128 batch/ubatch, f16 K/V, no flash
attention, adapters, speculation or periodic partial checkpoints, greedy
sampling and one generated raw token. Loader logs confirm 29/29 attention and
26/26 hybrid layers offloaded. Exact template, library/system versions and
effective loader options accompany the raw results. This is not a concurrency
or speculative-performance benchmark; executed correctness evidence is in
[the regression matrix](portable-prefix-regression-evidence.md).
Inputs are synthetic numbered guidelines with changing task text, no tools or
media, rendered through the provider's audited Simple ChatML override.

TTFT starts before provider sanitization, rendering, whole-prompt tokenization,
mapping and generation preparation, and ends at the first raw-token callback.
It includes engine queueing, state copies, boundary splits, prefill and sampling.
It excludes model/context loading, synthetic input construction, outer ArbiterAI
dispatch, HTTP transport and visible-content buffering. Preparation includes
render/tokenize/mapping and sampler preparation; mapping is nested inside
render/tokenize. Save timing includes admission/deduplication checks, even when
no bytes are committed. Boundary timing includes its save time. These are not
disjoint costs. See [the harness contract](portable-prefix-benchmark.md).

Each control gets fresh model/context/cache outside its request interval.
Cold uses cap zero and `cache_prompt:false`. First-save starts with an empty
enabled cache. Resident leaves request A available. Portable clears source
state and overwrites it before measuring B; the existing test helper prevents
admitting a longer completed attention session during that controlled discard.
Pressure uses normal admission with completed sessions and two distinct long
projects competing under the same cap. Setup requests and their copy costs
are recorded separately from measured B.

## Latency and actual reuse

Times below are milliseconds: median [minimum, maximum] over five measured
trials. Save/restore and boundary columns show medians. All token counts were
constant across the five trials. Model/tokenizer and actual lengths differ;
comparisons are within each workload.

### Attention, long system / changing first user task

Stable endpoint **22,091**, full prompt **22,106** tokens; requested context
24,048, effective context 24,064. One automatic system boundary.

| Mode | Raw-token TTFT | Preparation | Reused / decoded | Save / restore | Boundary / stops |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 29572.00 [23987.63, 41474.78] | 172.23 [113.49, 226.27] | 0 / 22106 | 0.00 / 0.00 | 0.00 / 0 |
| First-save | 29549.38 [25171.10, 39076.12] | 154.55 [119.06, 225.59] | 0 / 22106 | 517.34 / 0.00 | 517.36 / 1 |
| Resident | 295.01 [190.55, 307.98] | 199.20 [104.96, 215.50] | 22095 / 11 | 7.61 / 0.00 | 0.00 / 0 |
| Portable | 385.48 [279.19, 406.95] | 203.33 [120.89, 210.52] | 22091 / 15 | 10.63 / 71.57 | 0.00 / 0 |
| Pressure | 25056.65 [24879.75, 41886.26] | 209.85 [129.16, 229.23] | 3 / 22103 | 458.66 / 0.00 | 450.19 / 1 |

Paired first-save minus cold: **617.67 [-2398.67, 2561.29] ms**. This is the
median of within-trial differences, not the difference of the separate medians.
Busy-host variation is substantial: these differences cannot isolate causal
copy/split overhead. The first-save save/boundary timers directly record work
inside the enabled request.

### Hybrid, long system / changing first user task

Stable endpoint **22,355**, full prompt **22,370** tokens; requested context
24,048, effective context 24,064. One automatic system boundary.

| Mode | Raw-token TTFT | Preparation | Reused / decoded | Save / restore | Boundary / stops |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 9284.83 [9016.09, 9929.91] | 117.13 [110.97, 127.22] | 0 / 22370 | 0.00 / 0.00 | 0.00 / 0 |
| First-save | 9184.70 [9169.07, 15819.52] | 111.89 [107.53, 130.21] | 0 / 22370 | 200.29 / 0.00 | 200.32 / 1 |
| Resident | 358.55 [330.00, 497.23] | 158.55 [135.45, 233.75] | 22355 / 15 | 105.85 / 69.34 | 0.00 / 0 |
| Portable | 270.65 [234.04, 286.20] | 158.07 [133.84, 181.36] | 22355 / 15 | 6.94 / 49.87 | 0.00 / 0 |
| Pressure | 9318.09 [9254.06, 10401.55] | 146.53 [142.57, 162.26] | 0 / 22370 | 319.99 / 0.00 | 203.17 / 1 |

Paired first-save minus cold: **155.51 [-115.76, 5889.61] ms**. The slow
first-save sample remains included. The resident control restores the saved
boundary because a later hybrid state cannot roll back to its arbitrary common
prefix. It also saves the outgoing completed session; the portable control's
outgoing unrelated session is much smaller. Neither control adds a boundary stop.

### Attention, explicitly marked first-user guidelines

Stable endpoint **8,363**, full prompt **8,389** tokens; requested/effective
context 10,240. The first user has `cacheCheckpoint=true`, followed by an
assistant acknowledgment and a changing final user task. The short initial
system is automatic: two nonterminal capture endpoints in total.

| Mode | Raw-token TTFT | Preparation | Reused / decoded | Save / restore | Boundary / stops |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 6878.50 [5739.00, 8260.33] | 91.67 [66.70, 97.67] | 0 / 8389 | 0.00 / 0.00 | 0.00 / 0 |
| First-save | 6114.57 [5488.33, 8996.89] | 73.88 [47.15, 92.17] | 0 / 8389 | 210.27 / 0.00 | 210.30 / 2 |
| Resident | 283.93 [239.83, 309.50] | 91.51 [82.03, 93.17] | 8378 / 11 | 117.27 / 0.00 | 0.00 / 0 |
| Portable | 229.09 [195.85, 232.92] | 94.37 [87.53, 95.22] | 8363 / 26 | 12.44 / 39.76 | 0.00 / 0 |
| Pressure | 6706.55 [6283.08, 8394.92] | 91.68 [46.18, 99.13] | 3 / 8386 | 317.67 / 0.00 | 208.28 / 2 |

Paired first-save minus cold: **299.80 [-2772.00, 2118.39] ms**. The resident
control wins with a longer prefix, but also copies its outgoing completed
session. The controlled portable row copies only the small outgoing unrelated
session and the saved guidelines state. The controls measure different startup
work as well as different suffix lengths; their TTFT ordering is not a general
resident-versus-portable performance rule.

### Hybrid, explicitly marked first-user guidelines

Stable endpoint **8,379**, full prompt **8,405** tokens; requested/effective
context 10,240. Two nonterminal endpoints, as in the attention marked case.

| Mode | Raw-token TTFT | Preparation | Reused / decoded | Save / restore | Boundary / stops |
| --- | ---: | ---: | ---: | ---: | ---: |
| Cold | 2522.95 [2471.48, 3988.67] | 52.99 [47.92, 91.97] | 0 / 8405 | 0.00 / 0.00 | 0.00 / 0 |
| First-save | 3556.76 [2600.09, 4507.39] | 81.55 [48.06, 92.01] | 0 / 8405 | 95.67 / 0.00 | 95.70 / 2 |
| Resident | 220.34 [198.65, 230.37] | 92.15 [88.37, 97.00] | 8379 / 26 | 62.63 / 35.79 | 0.00 / 0 |
| Portable | 173.48 [146.13, 179.98] | 91.14 [76.21, 93.44] | 8379 / 26 | 12.45 / 25.99 | 0.00 / 0 |
| Pressure | 2820.33 [2620.57, 3136.63] | 94.88 [79.00, 100.19] | 0 / 8405 | 162.52 / 0.00 | 94.67 / 2 |

Paired first-save minus cold: **116.67 [32.62, 1860.82] ms**. Both warm controls
restore the exact marked boundary. The median direct first-save boundary
operation is 95.70 ms across its two stops; the full TTFT difference also
contains batching and host variation.

## Bytes and shared-cap pressure

These exact byte counts were constant across measured repetitions. First-save
owned bytes sum all published endpoints, including tokens/index/metadata;
restored bytes are the longest entry's state payload only. They are different
counters. No bytes-per-token constant is inferred.

| Workload | First-save entries / owned bytes | Portable restored payload bytes | Portable retained / peak-owned bytes after B |
| --- | ---: | ---: | ---: |
| Attention long system | 1 / 633750280 | 633658948 | 634411016 / 634499380 |
| Hybrid long system | 1 / 295529280 | 295436860 | 316014856 / 316104276 |
| Attention marked guidelines | 2 / 240408304 | 239884996 | 241069040 / 241102492 |
| Hybrid marked guidelines | 2 / 143810792 | 123364348 | 164296368 / 164329884 |

The initial enabled cap is 1,073,741,824 bytes. The pressure control changes it
to `min(initial cap, 2 * retained bytes after ordinary overwrite + 1 MiB)`,
then admits two unique projects and B normally. Completed sessions and portable
endpoints share the same allowance and eviction policy. No extra cache or
prefix-holder slot is used.

| Workload | Pressure cap bytes | Retained / peak-owned bytes after B | Entries after B | Total pressure-mode evictions | B reused / decoded |
| --- | ---: | ---: | ---: | ---: | ---: |
| Attention long system | 1073741824 | 633750280 / 634841336 | 1 | 5 | 3 / 22103 |
| Hybrid long system | 1073741824 | 886895740 / 907566056 | 3 | 5 | 0 / 22370 |
| Attention marked guidelines | 963196368 | 962721552 / 963008432 | 6 | 6 | 3 / 8386 |
| Hybrid marked guidelines | 536108832 | 535306576 / 535429736 | 6 | 6 | 0 / 8405 |

Evictions include setup, both unique projects and B. Every recorded snapshot
has retained plus reserved bytes within its current cap, no outstanding
reservation and zero state-copy failures. Peak-owned is a historical maximum,
bounded by the initial cap; after shrinking a cap it need not be below the
new cap. These are cache-owned bytes, not process RSS, backend scratch,
model weights or device KV.

At 22K attention, a single complete entry is over 600 MB, so normal outgoing
session admission can evict the earlier boundary under 1 GiB. A matching pinned
entry can also prevent another large outgoing admission. The zero-byte resident
save attempt still incurs admission-check time. The controlled portable row
deliberately retains the boundary before source overwrite; it does not promise
that normal displacement always retains it. The pressure row exposes the loss
of reuse under normal competition. At 8K both models admit completed-session
and unique-prefix entries alongside boundaries before eviction. Raw JSON
includes every setup request's timing, bytes and admission counters.

## Reproduction and evidence

Obtain both references above using `mm ref get`, then build inside the project
container with `mm run --lock gpu -- ./build.sh`. Equivalent self-contained
collection commands follow; each function invocation takes a separate lease.
On this host `quiet` is explicitly ignored under the task owner's approved
replacement protocol. Arrange an idle host when independently available.

```bash
measure() (
  set -euo pipefail
  mm lock acquire --until-exit "$BASHPID" quiet gpu picard
  mm lock status > "$MM_TASK_DIR/$4.json.locks.json"
  exec env PORTABLE_PREFIX_BENCHMARK=1 \
    PORTABLE_PREFIX_BENCHMARK_MODEL="$1" \
    PORTABLE_PREFIX_BENCHMARK_SCENARIO="$2" \
    PORTABLE_PREFIX_BENCHMARK_TOKENS="$3" \
    PORTABLE_PREFIX_BENCHMARK_REPETITIONS=5 \
    PORTABLE_PREFIX_BENCHMARK_GPU_LAYERS=99 \
    PORTABLE_PREFIX_BENCHMARK_OUTPUT="$MM_TASK_DIR/$4.json" \
    ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter=PortablePrefixBenchmarkTest.PreparationFirstSaveResidentPortableAndPressure \
    --gtest_output="xml:$MM_TASK_DIR/$4.json.xml"
)
measure /refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf long_system 22000 attention-long_system
measure /refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf long_system 22000 hybrid-long_system
measure /refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf marked_guidelines 8192 attention-marked_guidelines
measure /refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf marked_guidelines 8192 hybrid-marked_guidelines
```

Actual collection used archived `collect.py` and `measure.sh` with the same
environment and test command. Each `*.command.json` records the exact wrapper,
environment, start/end timestamps and exit code; each job has acquisition/status
records, stdout/stderr, Google Test XML and raw JSON.
`summary.json` retains all five samples for every aggregated metric, and
`analyze.py` reproduces the tables. `audit.py` checks the complete artifacts.
The collection/postprocessing scripts and environment/model/binary digests are
in the task's `portable-prefix-step9-evidence.tar.gz` archive.

Four invocations passed, zero skips: 24 trials including four excluded warmups,
100 measured B/control requests plus 20 warmup B/control requests and 168 setup
requests, 288 requests and 576 before/after cache snapshots in total. All
portable requests confirmed one host hit and the exact endpoint; cold controls
decoded every token and published no checkpoints. First-save published one or
two endpoints; warm portable requests added no boundary stops. Raw first-token
IDs are retained without requiring bit-identical text across different GPU
batch layouts.

The fresh locked build passed. After collection, the ordinary gate command was:

```bash
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:/mm/task/step9-measurements/ordinary-gate.xml
```

It passed **951**, skipped **278** optional-model/opt-in cases and failed **0**
(1,229 total; 130.207 seconds). Skips are not integration evidence; the four
explicit model-enabled invocations above had zero skips. Numeric report rows
were checked against raw-derived aggregates, reproduction blocks passed
`bash -n`, and staged/unstaged diffs were inspected. All hardware leases were
released.

No tests or production code changed in this run. The existing benchmark's
assertion-level isolated/owning-suite falsification and exact mutation
restoration are preserved in
[the validation record](portable-prefix-benchmark-validation.md) and the
archive's earlier `step9/` directory. The engine SHA-256 remains
`a47e99486e403ff23bf940bc9579f3f2d28e67c2bc5de5a65f45cded1a4dfe65`.
The earlier 1K validation times are excluded from these summaries. The full
step-8 model/speculation matrix was not rerun here; its results and fixture
caveats remain in the regression evidence. Public developer/server contract
documentation and the single overall review are step 10.
