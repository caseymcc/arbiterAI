# Portable benchmark harness validation: task #1106 step 9

This records **historical harness validation**, not full-size performance results.
The benchmark and its measurement boundaries are in
[portable-prefix-benchmark.md](portable-prefix-benchmark.md).
At the end of run 38736, full attention/hybrid 22K-system and marked-guidelines
measurements were blocked by required quiet-lock support and step 9 remained
unticked. The task owner subsequently approved repeated relative measurements on
the busy host; see the replacement protocol in the benchmark document.
The model-enabled 1K runs below validate assertions and output generation only;
their elapsed times are excluded from acceptance measurements.
Full-size observations are recorded separately in
[portable-prefix-benchmark-results.md](portable-prefix-benchmark-results.md).

## Environment and commands

Run 38736, 2026-12-20, localworker-native, Linux project container, GCC 13.3.0,
AMD Ryzen AI MAX+ 395 / Radeon 8060S, Vulkan RADV GFX1151, pinned llama.cpp
b12977. `qwen-gguf-reasoning-test` and `qwen35-0.8b-vision-test` were obtained
through `mm ref get` in this run. The fixture explicitly requests all-layer GPU
offload (99), four threads, 512/128 batch/ubatch, one slot, f16 KV, no flash
attention, no adapters/speculation or periodic partial checkpoints. Loader logs
record the effective options and actual offloaded layers. Raw environment,
model SHA-256 digests, commands, lock status, stdout/stderr, JSON and XML accompany
the evidence archive.

Each build uses `mm run --lock gpu -- ./build.sh`. The exact wrapper
`/mm/task/step9/benchmark.sh` is retained in the archive:

```bash
#!/bin/bash
set -euo pipefail
mm lock acquire --until-exit "$BASHPID" quiet gpu picard
[[ -f /.dockerenv ]]
mm lock status > "${BENCH_OUTPUT:-/mm/task/step9/smoke.json}.locks.json"
exec env PORTABLE_PREFIX_BENCHMARK=1 \
 PORTABLE_PREFIX_BENCHMARK_MODEL="${BENCH_MODEL:-/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf}" \
 PORTABLE_PREFIX_BENCHMARK_TOKENS="${BENCH_TOKENS:-1024}" \
 PORTABLE_PREFIX_BENCHMARK_REPETITIONS="${BENCH_REPS:-1}" \
 PORTABLE_PREFIX_BENCHMARK_GPU_LAYERS=99 \
 PORTABLE_PREFIX_BENCHMARK_SCENARIO="${BENCH_SCENARIO:-long_system}" \
 PORTABLE_PREFIX_BENCHMARK_OUTPUT="${BENCH_OUTPUT:-/mm/task/step9/smoke.json}" \
 ./build/linux_x64_debug/arbiterai_tests "$@"
```

The lease is per invocation and releases with that process. `host:false` and
`/.dockerenv` establish container execution. The host grants GPU and picard,
but explicitly ignores quiet. Lock status has `shared.resources:[]` and
`worker:{}` (worker version/release unavailable). The new evidence was added to
existing master-mind issue #1117, rather than changing orchestrator behavior or
claiming that two managed pools establish quiet-host exclusion.

## Per-test assertion failure

Exactly one test was added. Its final narrow mutation was observed failing in
isolation and with both suites owning its file. There is no non-falsifiable
exception.

```text
test: PortablePrefixBenchmarkTest.PreparationFirstSaveResidentPortableAndPressure
break: src/arbiterAI/slotEngine.cpp:563
  automatic findBest eligibility lambda:
  return sessionReuseLength(entry, cells);
  -> return entry.captureReason==SessionCache::CaptureReason::CompletedSession?sessionReuseLength(entry, cells):0;
build: mm run --lock gpu -- ./build.sh
command:
  /mm/task/step9/benchmark.sh \
    --gtest_filter=PortablePrefixBenchmarkTest.PreparationFirstSaveResidentPortableAndPressure \
    --gtest_output=xml:/mm/task/step9/mutation-isolated.xml
expected/actual assertion failure:
  tests/sessionCacheBenchmarkTests.cpp:636
  r["cached_tokens"]: 3; expected endpoint: 1351
  "source overwritten: require actual portable reuse"
  trace: portable trial -1
owning-file suites command:
  /mm/task/step9/benchmark.sh \
    '--gtest_filter=PortablePrefixBenchmarkTest.*:SessionCacheBenchmarkTest.*' \
    --gtest_output=xml:/mm/task/step9/mutation-suite.xml
also failed: none, read from the owning-suite XML; 2 tests ran,
  the new test failed, and the old completed-session performance fixture
  explicitly skipped because SESSION_CACHE_BENCHMARK was not enabled.
```

The final mutation rejects only portable entries during automatic selection;
completed-session eligibility is unchanged. It causes a real resident-only
three-token reuse instead of restoring the saved boundary, without simulating a
state-copy failure. Both builds and test collection succeeded. Each run has
exactly the one assertion failure above. Neither invalid run publishes JSON.
The archive contains the mutation runner, isolated/owning-suite XML and extracted
assertions. `finally` restored the original production file byte for byte:
SHA-256 before/after
`a47e99486e403ff23bf940bc9579f3f2d28e67c2bc5de5a65f45cded1a4dfe65`.
The restored build passed before subsequent validation; no production mutation
is committed.

Two preliminary cases are retained separately for transparency and are not the
falsification recipe. The first smoke initially expected an exact attention
boundary while ordinary displacement had also admitted a later completed
session; the correct longest-prefix selector reused 1,355 tokens rather than
1,351. The harness now uses the existing resident-discard helper before its
portable control, as documented, while its pressure control keeps normal session
admission. An exploratory skip-restore mutation also reached the actual reuse
assertion, but additionally incremented restore failures; the final eligibility
mutation above isolates the reuse miss. Both exploratory changes were restored.

## Restored verification

`mm run --lock gpu -- ./build.sh` passed after exact restoration. The archived
`/mm/task/step9/validate.sh` ran each of the four cases separately through the
wrapper, setting `BENCH_TOKENS=1024`, `BENCH_REPS=1`, `BENCH_MODEL` to the fetched
attention/hybrid file, `BENCH_SCENARIO` to the named scenario, and
`BENCH_OUTPUT=/mm/task/step9/validation-<fixture>-<scenario>.json`. Every invocation
selected the full new test name above and wrote matching Google Test XML. Each
ran one warmup and one validation trial, five controls per trial. All **4/4
invocations passed, zero skips**. Loader logs confirm 29/29 attention and 26/26
hybrid layers offloaded. The flags disable speculative decoding in both models;
these runs make no speculative performance claim.

Only correctness counts are summarized here; the tiny runs' timings are excluded
from performance evidence. Counts below are the final validation trial; the
additional warmup is retained in JSON and passed the same assertions.

| Fixture / scenario | Stable endpoint / full prompt | Cold reused | First-save reused | Resident-control reused | Portable reused | Pressure reused | Pressure evictions |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Attention / long system | 1,351 / 1,366 | 0 | 0 | 1,355 | 1,351 | 3 | 4 |
| Attention / marked guidelines | 1,359 / 1,385 | 0 | 0 | 1,374 | 1,359 | 3 | 6 |
| Hybrid / long system | 1,063 / 1,078 | 0 | 0 | 1,063 | 1,063 | 0 | 4 |
| Hybrid / marked guidelines | 1,071 / 1,097 | 0 | 0 | 1,071 | 1,071 | 0 | 6 |

Cold controls visited no capture stops; first-save controls published one
long-system or two marked-guidelines endpoints. Portable controls confirmed one
host hit, positive restored payload bytes, exact saved-endpoint reuse and zero
new boundary stops. Source records were cleared and overwritten before B.
Pressure used ordinary completed-session admission and unique boundaries under
one cap, recorded evictions, and lost full-prefix reuse. On hybrid, the resident
control legitimately restores the portable boundary because its later recurrent
state cannot roll back arbitrarily; on attention, the longer resident prefix
wins. Every request reported full prompt counts and zero state-copy failures or
outstanding reservations.

The restored affected command was:

```bash
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
 '--gtest_filter=SessionCacheTest.*:SessionCacheWorkspaceTest.*:ServerSessionCacheTest.*:ChatFormatCheckpointTest.*' \
 --gtest_output=xml:/mm/task/step9/restored-affected.xml
```

It passed **21/21, no skips**. These are cache/server/template tests; they do not
substitute for the preceding model-enabled invocations or the earlier complete
regression matrix. No claim is made about re-running the full step-8 model matrix
in this partial step.

The ordinary gate command was:

```bash
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
 --gtest_output=xml:/mm/task/step9/ordinary-gate.xml
```

It passed **951**, skipped **278** optional-model/opt-in cases, and failed **0**
(1,229 total). The new benchmark's default-off skip was observed. Those skips
are not integration evidence; its four explicit model-enabled runs above are.
Both staged and unstaged diffs were inspected before commit, and the production
engine remained identical to its initial HEAD. The evidence archive includes
all commands, restoration digests, final staged diff, build output, raw validation
JSON, lock acquisition/status, XML and stdout/stderr. No required quiet-controlled
performance collection was started in that run. Its handoff required quiet
exclusion or a task-owner-approved replacement before full-size collection.
The task owner has since approved the repeated busy-host protocol documented
in the benchmark contract; these historical 1K validation timings remain
excluded from its performance results.
