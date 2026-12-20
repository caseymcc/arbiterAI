# Runtime session-cache ownership (task #1102, step 5)

`ModelRuntime` owns one `SessionCache`, shared by every local llama.cpp engine
it constructs, including contexts recreated when a Ready model becomes Loaded.
The cache starts with a **zero-byte cap (off)**. The embedding application can
set an explicit byte allowance before or after loading models:

```cpp
ModelRuntime &runtime=ModelRuntime::instance();
runtime.setSessionCacheRamCap(256u*1024u*1024u);
SessionCache::Snapshot snapshot=runtime.getSessionCacheSnapshot();
```

This API takes bytes (`size_t`), without MB conversion or automatic allowance
selection. It is independent of `setReadyRamBudget`, which controls retained
Ready-model weights. No per-model setting or new execution slot is introduced.
Server configuration and diagnostics are documented in
[session-cache-server.md](session-cache-server.md).

The cap setter and snapshot take the runtime mutex and then the cache mutex.
The setter updates the same cache object referenced by already-loaded engines;
it never takes an engine or inference mutex, stops an engine, or recreates a
context. An engine takes the shared inference mutex before its cache operations
and never calls the runtime while holding the cache mutex. Cache callbacks only
inspect metadata. This preserves the existing runtime → engine stop/join order
without a cache → runtime dependency.

Cap reduction evicts unpinned entries immediately. In-flight pins, reservations
and serializer workspace remain charged until released, and no admission may
increase a temporary excess after a shrink. See
[session-cache-core.md](session-cache-core.md) and
[session-cache-plumbing.md](session-cache-plumbing.md) for accounting and temporary
allocation bounds. A cap smaller than a complete snapshot simply skips admission.

## Lifecycle

Every engine creates a unique generation, even when loading the same GGUF twice
or recreating a context around existing Ready weights. `SlotEngine::stop` joins
its worker, invalidates its cache generation, and frees speculative/target state
before the runtime frees projectors, draft weights, adapters or target weights.
An externally held stopped engine handle cannot resume work. Generation-local
LoRA identities therefore cannot remain searchable after their adapters expire.

- Ordinary unload, eviction, load-request replacement and configuration removal
  all release engines through `freeLlamaModel`, invalidating their generations.
- Pinned unload to Ready stops the engine before releasing its context. Ready
  weights carry no cached sessions. Promotion attaches the same shared cache
  with a new generation; its first prompt starts cold.
- `ModelRuntime::shutdown()` stops download threads, waits for in-progress model
  loads under the existing load mutex, stops engines, and releases all
  loaded models, pending swaps and remembered load requests. The explicit RAM
  allowances and cache counters survive. It is a lifecycle operation: callers
  must stop submitting work first.
- `ArbiterAI::shutdown()` stops the scheduler before runtime shutdown. Subsequent
  initialization/load uses fresh contexts and generations under the same cap.
- Runtime destruction performs the same cleanup while the inference mutex and
  cache still exist, instead of relying on C++ member destruction order.
- The testing `ModelRuntime::reset()` first performs shutdown, then replaces the
  cache with an empty zero-cap instance and resets the Ready RAM allowance.
  No entries, retained/reserved bytes or counters survive reset. A new process
  likewise starts empty and off.

`getSessionCacheSnapshot()` returns a small value copy. Retained/reserved bytes,
entry count, peak owned bytes, hits/misses, evictions and save/restore failures
are shared across engines. Entry count includes searchable entries; retired
pinned payloads stay charged to retained bytes until their last pin releases.
Counters last for the runtime cache's lifetime:
unload/Ready/shutdown invalidate entries without clearing counters; reset clears
them. Hits mean successful complete restoration, and misses mean a lookup found
no eligible entry, rather than every cold request (off bypasses host lookup).
Cap reduction does not reset counters or peak owned bytes. The snapshot's
retained bytes describe host snapshots, independently of measured device KV/RS
allocations and Ready-model RAM.

## Verification

The model-free `ModelRuntimeTest.SessionCacheCapIsOptInIndependentAndResettable`
checks the default, byte units including `size_t`'s maximum, independence from
Ready RAM, explicit zero, and reset of cap/accounting/counters. Four
`LlamaRuntimeSessionCacheTest` cases exercise runtime-created engines with real
weights: enabling/shrinking an already-loaded engine's allowance, one shared
budget across two loaded engines, generation isolation and eviction, Ready
promotion, ordinary unload/reload, reset with held engine handles, and library
shutdown/reinitialization.

Real-model settings: `qwen-gguf-reasoning-test` reference,
`qwen2.5-1.5b-instruct-q4_k_m.gguf` (pinned llama.cpp b12977), CPU target weights/KV,
1024 context cells, one slot, four inference/batch threads, batch/ubatch 256/64,
flash attention/KV offload disabled, no adapters, speculation `none`. Backend
filter is `all`, and upstream operation offload remains at its runtime default;
Vulkan is available on this host (Radeon 8060S, RADV GFX1151). Requests
use valid tokenized text with zero generated tokens so assertions inspect actual
KV reuse independently of sampling or GPU text. A second prompt differs at token
zero; restoring a repeated first prompt must reuse exactly prompt-size minus one
cells. Both models in the shared-allowance case load the same GGUF into distinct
engine/model instances. The cap is reduced to one observed snapshot plus 4096
bytes of lookup/restore headroom, then cross-engine eviction is asserted.
These are correctness settings, not latency or long-context measurements.

The tests are compiled into the normal test binary through the existing test
source files. CI's host-session selector explicitly includes both runtime suites;
real-model cases skip when `NOTHINK_MODEL_PATH` is absent. Step 7 retains the
larger speculation/adapter/concurrent-request matrix; step 8 measures latency.

## Assertion-level falsification

Each break compiled successfully with `mm run --lock gpu -- ./build.sh`. The
isolated selector and owning suite ran under the same break. Every source file
was restored from its saved bytes and checked byte-for-byte before the next
break. No mutation is included in the commit. No schema, constant or reference-only
test requires a non-falsifiable exception. Six breaks cover all five added tests;
the lifecycle test additionally checks invalidation separately from Ready wiring.

```text
test:        ModelRuntimeTest.SessionCacheCapIsOptInIndependentAndResettable
break:       src/arbiterAI/modelRuntime.cpp:87
             'rt.m_sessionCache=std::make_shared<SessionCache>();' -> '// mutation: retain old cache across reset'
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ModelRuntimeTest.SessionCacheCapIsOptInIndependentAndResettable --gtest_output=xml:/mm/task/step5/reset-isolated.xml
failed with:
/app/tests/modelRuntimeTests.cpp:1336
Expected equality of these values:
  empty.capBytes
    Which is: 1024
  0u
    Which is: 0

suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=ModelRuntimeTest.*' --gtest_output=xml:/mm/task/step5/reset-suite.xml
also failed: none
```

```text
test:        LlamaRuntimeSessionCacheTest.LiveCapReachesAnAlreadyLoadedEngine
break:       src/arbiterAI/modelRuntime.cpp:3144
             'checkpointConfig(options), options.prefillYield.value_or(0), m_sessionCache);' -> 'checkpointConfig(options), options.prefillYield.value_or(0), nullptr);'
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaRuntimeSessionCacheTest.LiveCapReachesAnAlreadyLoadedEngine --gtest_output=xml:/mm/task/step5/fresh-isolated.xml
failed with:
/app/tests/llamaProviderTests.cpp:3562
Expected: (rt.getSessionCacheSnapshot().retainedBytes) > (0u), actual: 0 vs 0

suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaRuntimeSessionCacheTest.*' --gtest_output=xml:/mm/task/step5/fresh-suite.xml
also failed: LlamaRuntimeSessionCacheTest.LibraryShutdownReleasesSessionsAndStopsHeldEngines, LlamaRuntimeSessionCacheTest.ReadyUnloadAndResetReleaseOldGenerations, LlamaRuntimeSessionCacheTest.TwoLoadedEnginesShareOneAllowanceAndGenerationIsolation
```

```text
test:        LlamaRuntimeSessionCacheTest.TwoLoadedEnginesShareOneAllowanceAndGenerationIsolation
break:       src/arbiterAI/modelRuntime.cpp:3144
             'checkpointConfig(options), options.prefillYield.value_or(0), m_sessionCache);' -> 'checkpointConfig(options), options.prefillYield.value_or(0), std::make_shared<SessionCache>(m_sessionCache->snapshot().capBytes));'
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaRuntimeSessionCacheTest.TwoLoadedEnginesShareOneAllowanceAndGenerationIsolation --gtest_output=xml:/mm/task/step5/shared-isolated.xml
failed with:
/app/tests/llamaProviderTests.cpp:3595
Expected equality of these values:
  first.entries
    Which is: 0
  1u
    Which is: 1

suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaRuntimeSessionCacheTest.*' --gtest_output=xml:/mm/task/step5/shared-suite.xml
also failed: LlamaRuntimeSessionCacheTest.LibraryShutdownReleasesSessionsAndStopsHeldEngines, LlamaRuntimeSessionCacheTest.LiveCapReachesAnAlreadyLoadedEngine, LlamaRuntimeSessionCacheTest.ReadyUnloadAndResetReleaseOldGenerations
```

```text
test:        LlamaRuntimeSessionCacheTest.ReadyUnloadAndResetReleaseOldGenerations
break:       src/arbiterAI/modelRuntime.cpp:719
             'it->second.activeOptions.prefillYield.value_or(0), m_sessionCache);' -> 'it->second.activeOptions.prefillYield.value_or(0), nullptr);'
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaRuntimeSessionCacheTest.ReadyUnloadAndResetReleaseOldGenerations --gtest_output=xml:/mm/task/step5/ready-isolated.xml
failed with:
/app/tests/llamaProviderTests.cpp:3638
Expected: (rt.getSessionCacheSnapshot().entries) > (0u), actual: 0 vs 0
Ready promotion must attach the shared cache

suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaRuntimeSessionCacheTest.*' --gtest_output=xml:/mm/task/step5/ready-suite.xml
also failed: none
```

```text
test:        LlamaRuntimeSessionCacheTest.ReadyUnloadAndResetReleaseOldGenerations
break:       src/arbiterAI/slotEngine.cpp:204
             'm_sessionCache->invalidate(m_sessionScope);' -> '(void)m_sessionScope; // mutation: do not invalidate'
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaRuntimeSessionCacheTest.ReadyUnloadAndResetReleaseOldGenerations --gtest_output=xml:/mm/task/step5/invalidation-isolated.xml
failed with:
/app/tests/llamaProviderTests.cpp:3539
Expected equality of these values:
  state.entries
    Which is: 1
  0u
    Which is: 0

suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaRuntimeSessionCacheTest.*' --gtest_output=xml:/mm/task/step5/invalidation-suite.xml
also failed: LlamaRuntimeSessionCacheTest.LibraryShutdownReleasesSessionsAndStopsHeldEngines
```

```text
test:        LlamaRuntimeSessionCacheTest.LibraryShutdownReleasesSessionsAndStopsHeldEngines
break:       src/arbiterAI/arbiterAI.cpp:951
             'ModelRuntime::instance().shutdown();' -> '// mutation: do not shut down the local runtime'
command:     mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaRuntimeSessionCacheTest.LibraryShutdownReleasesSessionsAndStopsHeldEngines --gtest_output=xml:/mm/task/step5/shutdown-isolated.xml
failed with:
/app/tests/llamaProviderTests.cpp:3539
Expected equality of these values:
  state.entries
    Which is: 1
  0u
    Which is: 0

suite:       mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=LlamaRuntimeSessionCacheTest.*' --gtest_output=xml:/mm/task/step5/shutdown-suite.xml
also failed: none
```

## Final verification

- `mm run --lock gpu -- ./build.sh`: passed after all mutations were restored and
  the shutdown load fence was added.
- `mm run --lock gpu -- env NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=SessionCache*:LlamaSequenceStateTest.*:SlotSessionStateTest.*:LlamaRuntimeSessionCacheTest.*:ModelRuntimeTest.SessionCache*:LlamaCheckpointTest.*:LlamaParallelSlotsTest.AFollowUpTurnReusesItsSlotsPrefix:LlamaParallelSlotsTest.CachePromptIsOnUnlessTheRequestSaysFalse:LlamaParallelSlotsTest.AReloadedModelStartsFromEmptySlots' --gtest_output=xml:/mm/task/step5/final-focused.xml`:
  **37 passed, zero skipped/failed** (26 real-model cases, 11 model-free cases).
- `mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step5/final-full.xml`:
  **831 passed, 163 missing-fixture skips, zero failures** (994 total).
  No model fixture variables were set for this ordinary gate. Those skips do not
  substitute for the actually executed focused matrix.

All five new tests have observed assertion-level failures in the six recipes
above. The reset mutation's owning runtime suite ran 80 cases with only the new
reset test failing. Each real-model mutation ran its isolated case and all four
cases of its owning runtime-cache suite. Raw logs/XML, recipes, replay scripts,
source hashes and the inspected staged diff are attached to task #1102 as the
step 5 evidence archive. All builds/model runs/full gates held the `gpu` lock;
no task lock remains held. No latency measurement or promise is made here.

Server configuration/diagnostics, the expanded end-to-end matrix, performance
measurement and final developer/server documentation remain steps 6–9.
