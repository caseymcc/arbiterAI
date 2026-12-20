# Shared session cache measurement

The opt-in `SessionCacheBenchmarkTest.LongContinuationColdResidentAndDisplaced`
fixture is compiled into the normal test binary and collected by the host-session
CI gate. Without `SESSION_CACHE_BENCHMARK=1` it explicitly skips. It has no latency
pass/fail threshold. Reuse counts, successful state transfer, identical continuation
input tokens, cold-reference first tokens, cache bounds and failure counters gate
publication of its JSON measurements.

## Replay

Run inside the project container. In master-mind, obtain the fixture anew and hold
the quiet lock for each benchmark invocation:

```bash
mm ref get qwen-gguf-reasoning-test
mm run --lock gpu -- ./build.sh
(
mm lock acquire --until-exit "$BASHPID" quiet gpu picard
env \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  SESSION_CACHE_BENCHMARK=1 \
  SESSION_CACHE_BENCHMARK_TOKENS=8192 \
  SESSION_CACHE_BENCHMARK_REPETITIONS=3 \
  SESSION_CACHE_BENCHMARK_GPU_LAYERS=99 \
  SESSION_CACHE_BENCHMARK_OUTPUT="$MM_TASK_DIR/session-cache-benchmark.json" \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter=SessionCacheBenchmarkTest.LongContinuationColdResidentAndDisplaced
)
```

Outside master-mind use the repository's container workflow and arrange an idle
machine. The subshell's `until-exit` lease releases when this invocation ends,
including on failure. Acquisition keeps execution inside this container; using
`mm run --lock picard` would instead dispatch onto the host.
`gpu` and `picard` are this host's managed resources; requesting both also
excludes competing jobs using either lock. The current host reports `quiet` as
unmanaged, so the quiet exclusion itself is **not enforced** (master-mind issue
#1117). Its status response has no worker version/release values. The commands
retain the quiet request for hosts that implement it, and the observations must
not be described as having a fully enforced quiet-host guarantee.

The model is supplied by `NOTHINK_MODEL_PATH`; an explicitly enabled
benchmark fails if it is missing. GPU layers default to **0 (CPU)**; requesting
offload fails if no GPU device exists. Tokens default to 8192 (range 1024–64000);
measured trials default to 3 (range 1–20). Every invocation also runs one complete
warmup trial, recorded as `warmup: true`. The fixture keeps one loaded model, creates
a fresh one-slot engine and empty cache for each mode, and rotates the order of
cold/resident/displaced across trials. There is no concurrent traffic.
The fixed enabled allowance is 512 MiB: choose a token count whose full snapshot
fits, with room for B and restore workspace. A larger allowed token count can
still fail the reuse assertion if its model's state exceeds this allowance;
the harness does not silently substitute cold prefill for a restore measurement.

Every mode uses the same GGUF, tokenized synthetic numbered notes, exact truncated
initial prompt, continuation, context size (`tokens + 1024`), batch/ubatch 512/128,
four inference/batch threads, f16 K/V, disabled flash attention, no adapters,
no speculation and greedy sampling. The first response emits eight tokens;
seven enter KV. The continuation includes all eight emitted tokens and a new
user suffix, so the final emitted token is prefetched with the suffix rather
than falsely counted as cached.

- **Cold:** cache cap zero, continuation `cache_prompt: false`, full prefill.
- **Resident:** 512 MiB cap, A remains in its slot, continuation uses
  `cache_prompt: true`. Automatic pre-truncation admission of A is included.
- **Displaced:** 512 MiB cap, unrelated B replaces A in the same slot before A
  returns with `cache_prompt: true`. The B request admits A automatically.
  The continuation includes B's admission, A's lookup/full restore and suffix
  prefill. Successful host hits and actual reused cells are asserted.
- **Transfer probe:** a separate fresh engine completes the same A, then times
  `saveSession` and `restoreSession` inside exclusive engine tasks. Restore clears
  the destination first. The probe uses a pinned entry and validates the restored
  record/cell count. These timings are for the same serializer/restorer and A
  state; they are not instrumentation of the automatic requests.

## Metric boundaries

All elapsed times use `steady_clock`. `save_ms` includes size queries, reservation,
payload allocation, serialization, metadata/token copying, hash construction and
publication. `restore_ms` includes destination cleanup, allocation of restored
bookkeeping, full state import and any rollback; it excludes lookup and exclusive
task queue wait. The probe adds no payload copy.

`request_to_first_token_ms` starts immediately before `SlotEngine::run`, includes
its queue/assignment and prefill, and ends at the first token callback.
`call_to_first_token_ms` starts before constructing/priming the sampler.
`request_to_finish_ms` ends when `run` returns after 16 tokens. These are **embedded
engine** boundaries: they exclude model load, template rendering, tokenization,
HTTP transport and client display.

`return_cycle_to_first_token_ms` starts before the intervening B request in the
displaced mode (immediately before the continuation in the controls), ends at A's
first token and therefore includes A's automatic save and all of B. It exposes
the displacement cost instead of presenting restore latency alone. Do not add
the separate probe's save time to this interval again. The artifact also records
B's first-token/finish time, initial A timings and engine-reported prompt/generation
times. `cached_cells` comes from the completed job, never from a hash match.

The cache snapshots report actual retained bytes, peak retained-plus-reserved
bytes, entry counts, hits, misses and evictions. Probe output breaks out the owned
entry, target snapshot and anchor count. Peaks include the serializer/restorer's
charged temporary buffers. They are **cache-owned** bytes, not process RSS,
allocator overhead, backend-internal transfer scratch, model weights or device
KV allocations; existing resident buffers are outside that allowance.

## Observations and falsification

These are workload-specific observations, not a per-token sizing constant or a
promise about restore latency.

Observed on 2026-12-20, debug build `0.1.17+67.0948640.dirty`, pinned b12977,
GCC 13.3.0, Linux x86_64, AMD Ryzen AI MAX+ 395 / Radeon 8060S, Vulkan
`AMD Radeon Graphics (RADV GFX1151)`. The loader confirmed **29/29 layers**
offloaded with the requested `GPU_LAYERS=99`. The GGUF was Qwen2.5-1.5B-Instruct
Q4_K_M, 1,117,320,736 bytes, SHA-256
`6a1a2eb6d15622bf3c96857206351ba97e1af16c30d7a74ee38970e434e9407e`.
Replay the command above with **`SESSION_CACHE_BENCHMARK_TOKENS=16384`**;
all other shown settings are the measured ones. Context was 17,408 cells,
one slot, no adapters/speculation. All three modes used identical continuation
tokens. One complete warmup was excluded; the three measured trials passed every
correctness assertion, including their independent cold first-token comparisons.

Times below are **median (minimum–maximum), milliseconds**, not confidence
intervals. Each continuation emitted 16 tokens.

| Mode | Reused / prefilled cells | Submit → first token | Submit → finish | Return cycle → first token |
|---|---:|---:|---:|---:|
| Cold | 0 / 16,407 | 10,131.290 (10,082.816–10,223.974) | 10,314.887 (10,264.394–10,419.055) | 10,133.459 (10,084.776–10,225.578) |
| Resident | 16,391 / 16 | 154.558 (149.379–154.750) | 334.067 (327.433–335.024) | 156.114 (150.815–156.161) |
| Displaced/restored | 16,391 / 16 | 95.400 (83.583–96.556) | 278.261 (266.452–280.140) | 265.678 (243.831–269.069) |

Including sampler construction/priming, call-to-first-token medians were
10,133.454 ms cold (10,084.771–10,225.571), 156.109 ms resident
(150.811–156.154), and 97.314 ms displaced (85.258–98.484).
The separate transfer probe measured **save 131.884 ms (111.551–136.298)** and
**restore 44.421 ms (44.264–52.605)**. B's complete request took
158.244–170.323 ms, including A's automatic save and B's 14-cell prefill/one
emitted token. The displaced return-cycle column includes this B/save cost.

Resident reuse was slower than displaced return in the submit-to-first-token
column in this run: resident assignment serializes outgoing A before truncation,
whereas the displaced continuation restores A and saves only tiny B. A's save
was already paid during B. This is why the separate save measurement and the
full return-cycle column matter. These results establish no general ordering
between resident and restored latency.

| Cache-owned allocation | Bytes |
|---|---:|
| A's full target snapshot | 470,160,148 |
| A's entry including tokens/hash index/metadata | 470,227,960 |
| Retained A+B after displaced continuation | 470,630,496 |
| Displaced peak retained + reserved | 470,696,060 |
| Transfer-probe peak retained + reserved | 470,293,524 |

All measured byte counts were identical across the three trials. The displaced
peak was about **448.891 MiB**, below the explicit 512 MiB cap; the peak exceeded
retained storage by the 65,564-byte restored token-record workspace. There were
two retained entries, one successful host hit per displaced trial, zero evictions,
zero outstanding reservations and zero save/restore failures. Attention needs no
rollback anchors here; the probe reported zero. The backend separately allocated
476 MiB of device KV for the context; that is not cache-owned host storage.

This measured a synthetic 16K-token attention workload with no adapters or draft
model. It did **not** measure the user's estimated 100K-token workload,
hybrid/MTP/separate-draft performance, HTTP transport, process peak RSS or
backend-internal transfer allocations. The task's earlier correctness matrix
covers those state formats, without extending these latency observations to them.
No extrapolation to 100K tokens or universal bytes/token/restore latency is made.
Quiet-lock enforcement was unavailable as described above; both managed hardware
locks were held for this one benchmark invocation and released afterwards.

Raw `long.json`, stdout/stderr, Google Test XML, environment/model digest,
summarization script and mutation recipes are retained with the task's step 8
evidence. The 1,024-token smoke runs are validation only and excluded above.

The one added test was falsified with the benchmark enabled; no new schema,
constant or reference-only tests require an exception:

```text
test: SessionCacheBenchmarkTest.LongContinuationColdResidentAndDisplaced
break: src/arbiterAI/slotEngine.cpp:504
  const int kept=restoreSession(destination, *incoming.entry(), incoming.cells(), *m_sessionCache);
  ->
  const int kept=0; // temporary falsification: skip automatic host restore
command:
  mm run --lock gpu -- env \
    NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
    SESSION_CACHE_BENCHMARK=1 SESSION_CACHE_BENCHMARK_TOKENS=1024 \
    SESSION_CACHE_BENCHMARK_REPETITIONS=1 SESSION_CACHE_BENCHMARK_GPU_LAYERS=99 \
    ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter=SessionCacheBenchmarkTest.LongContinuationColdResidentAndDisplaced \
    --gtest_output=xml:/mm/task/step8/mutation-isolated.xml
failed with:
  tests/sessionCacheBenchmarkTests.cpp:292
  row["continuation"]["cached_cells"]: 0; expected: 1031
  trace: displaced trial -1
suite command: same environment, --gtest_filter=SessionCacheBenchmarkTest.*
  --gtest_output=xml:/mm/task/step8/mutation-suite.xml
also failed: none (the owning suite/file contains this one test; suite ran)
```

The mutation built successfully; both runs reached the named assertion. The
original source was restored byte for byte (SHA-256
`51a1c2c3a9c944b298c2dd0691d428af0720bbd1bbbb08c22c6660605279ff5f`)
and rebuilt before measurements. The initial compilation and exploratory smoke
failures are not counted as falsification. Neither invalidated smoke run
published a measurement artifact.

Final verification for this step: `./build.sh` passed; the enabled 1K Vulkan smoke
and 16K benchmark each passed; the focused cache/server/provider regression
selector passed 22/22 (six real-model cases); the ordinary direct test binary
passed **838**, skipped **178** missing-fixture or opt-in cases, and failed **0**
(1,016 total). The benchmark's explicit default-off skip was observed in that
ordinary run. The other real-model fixtures from step 7 were not re-run here.

An additional CPU-default 1K benchmark was manually stopped with SIGTERM during
its slow first cold prefill (exit 143), without producing JSON or a completed
test result; no CPU timing is claimed. One earlier exploratory invocation used
`mm run --lock picard`, which dispatched onto the host and failed its record
assertion. All retained successful benchmark runs used the container acquisition
wrapper shown above (`host: false`, with `/.dockerenv` checked). Raw exploratory
logs are included for transparency, excluded from the measurements and proof.
