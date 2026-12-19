# Confirmed slot KV retention: investigation and test evidence

Task #1103. This document accumulates evidence as the implementation steps land.
Step 1 investigates the existing behavior; the retention feature is not implemented
by this step.

## Revisions and environment

Investigation on 2026-12-19 started with a clean worktree on
`mm/1103-retain-confirmed-llama-slot-kv-records-a`. Both HEAD and origin/main were
`9f9ee317e86aead135a76445172e53765a77962f`, newer than the planning baseline.
The slot engine still clears the record in `start()` and publishes only on
Success in `finish()`.

Environment: master-mind Linux container, Linux 6.19.14-061914-generic, x86_64,
Ubuntu GCC 13.3.0, debug build, Vulkan Radeon 8060S. The active mastermind skill
explicitly exempts builds/CPU tests from hardware locks on this host; every
inference command below takes `mm run --lock gpu --`. Commands run inside the
container, without the Docker wrapper.

The manifest requests `llama-cpp` without the `head` feature. The installed
vcpkg receipt reports version `12977`, port-version `1`, ABI
`de7abb951633b212c81daa7723e965ecc2677edcdf8c5a2dfd6825d995266357`.
CMake and Ninja link the installed debug static archives `libllama.a`,
`libllama-common.a`, and `libmtmd.a`. Generated `arbiterAI/version.h` reports
12977. This identifies the linked package; the build-info shim intentionally
does not supply an upstream commit hash.

The release archive downloaded from
`https://codeload.github.com/ggml-org/llama.cpp/tar.gz/refs/tags/b12977`
matches the pinned port SHA-512:

```text
d2c3add633ad3fdc91b22ba3289de487769b9dc6ce39229deb7763e9972a776fbb9d74a7bb00cb46bd0e09dafe38a78ad2963bf58765163dabff2c5d9be68c21
```

It was extracted under `$MM_TASK_DIR/step1/llama.cpp-b12977` for inspection.
The port's only patch changes `GGML_MAX_NAME` to 160; it changes none of the
semantics below. This inspection uses the exact package's pinned source rather
than current upstream main. It does not independently rebuild the dependency.

## Backend guarantees and limits

Upstream paths and line numbers in this section refer to b12977.

* `include/llama.h:1002–1017,1109–1113`: `llama_process(DECODE)` has the
  `llama_decode` return contract: 0 success, 1 no KV slot, -1 invalid input;
  2 abort and values below -1 fatal may leave completed microbatches.
  Other errors restore memory to the pre-call state.
* `src/llama-context.cpp:2152–2423`: input validation returns -1 before
  computation; memory preparation can return 1. The decode loops over
  microbatches. On a graph failure it attempts to remove the *failing*
  microbatch's positions, discards the removal result, and returns
  2/-2/-3. Earlier microbatches remain. Neither the engine's advanced batch
  cursor nor a memory maximum position proves which contents were committed.
  This is especially unsafe for recurrent memory and SWA eviction.
* `src/llama-kv-cache.cpp:437–495`: ordinary attention sequence suffix removal
  succeeds, operates by sequence, and leaves other sequences intact.
  `src/llama-memory-recurrent.cpp:202–303`: recurrent suffix removal may
  fail; bounded rollback uses snapshots of the last microbatch, can be
  single-use, and is not arbitrary historical rollback.
  `src/llama-memory-hybrid.cpp:146–153` checks recurrent removal first;
  a refused recurrent removal leaves that hybrid cache unmodified.
* `src/llama-kv-cache.cpp:2367–2375,2443–2456`:
  `LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY` deliberately omits ordinary attention
  KV, but saves SWA state. It is not a full KV backup. A checkpoint can restore
  recurrent/SWA state only while the corresponding ordinary-attention prefix
  remains valid. A successful state load must be followed by checked sequence
  removal. A failed state load is not transactional:
  `src/llama-context.cpp:3909–3950` catches and reports failure after reading.
* `tools/mtmd/mtmd-helper.cpp:111–260`: image evaluation first encodes the
  image, then decodes embeddings in several independent calls. Earlier
  image batches remain if a later call fails, including when that later
  call returns a normally nonmutating error. Encoder and decode errors
  share the helper's integer return channel. `new_n_past` is set only
  after the whole image succeeds. Record cells advance by image token
  count; model position advances by `mtmd_input_chunk_get_n_pos`, which
  may differ under M-RoPE. Do not publish a partial image.
* `common/speculative.cpp:306–350`: the draft-model catch-up `process`
  returns a boolean, losing the underlying backend result. MTP catch-up
  at 2098–2242 can also mutate draft KV and per-sequence hidden-state
  bookkeeping. Failure is therefore uncertain, even after target success.
  `common_speculative_process` at 3550–3562 can process several proposers.
* Draft generation itself returns void. Draft-model generation at 353–475
  and MTP generation at 2245–2408 can decode several batches, stop on an
  error, and leave an empty or partial proposal. The proposal is never
  evidence of committed target tokens. Draft-model samplers reset per
  round; MTP's `pending_h` comes from target catch-up/accept, while
  drafting uses temporary chain buffers. The wrapper must check cleanup
  of the draft suffix before trusting alignment, even for an empty or
  below-minimum proposal.
* MTP `accept` at 2410–2431 picks the hidden state at the accepted boundary.
  Its state snapshot at 2433–2456 saves `pending_h`. The generic state
  save returns a boolean and load returns void (3691–3713); the current
  wrapper discards save success and treats empty draft snapshots as
  successful loads. Missing required state must not certify alignment.
  N-gram proposers have no draft KV; their learned proposal data is not a
  target-content record.
* The engine currently calls `accept(kept)` before delivering verified
  tokens to `onToken`. If that callback stops inside the accepted block,
  subsequent sequence removal shortens target/draft KV but does not itself
  rewind the drafter's hidden state. Compatibility work must align the
  auxiliary state with the *actually committed* boundary (or disable that
  reuse). Likewise, trimming a resident sequence for a retry must not
  assume that dropping draft KV rewinds auxiliary state.

## Implementation policy

This is the policy to implement and falsify in the following steps. “Confirmed”
means an actually retained/restored prefix plus completed prompt operations and
committed generated tokens. Attempted batches and proposals never extend it.
Invalidation clears record/prompt-length metadata and incompatible checkpoints
under the record mutex, and disables reuse of inconsistent draft state.

| Event | Retention/recovery policy | Affected state and evidence required |
| --- | --- | --- |
| Queued cancellation | Leave every slot unchanged. | The job has no slot; finish only the queued job. |
| Cancellation between successful text batches | Preserve the confirmed prompt prefix, including initially reused cells. | Record count comes from completed contributions, not `chunkPos`/`nPast`. Zero confirmed cells means an empty record. |
| Cancellation during generation | Preserve the complete prompt and committed generated tokens. | Exclude the sampled pending token; exclude unverified proposals. Publish before `onFinish`. |
| Successful image operation | Commit the whole image boundary. | Count record cells independently of model positions; preserve image identity and existing M-RoPE reuse restrictions. |
| Oversized prompt rejected by `start` | Preserve the old idle slot record. | Rejection precedes slot mutation and job ownership. |
| Context full before target assembly/decode | Preserve the confirmed prefix only if draft state is still aligned. | `draftSlots()` currently runs before the context-full check. Audit/check draft cleanup, or disable inconsistent reuse; “no target call” alone is insufficient. |
| Target result -1 or 1 | Preserve pre-call confirmed state if no other operation compromised it. | The pinned contract restores target memory. Do not commit attempted prompt or pending tokens. Speculative cleanup must still be known safe. |
| Target result 2, below -1, or an unknown failure | Invalidate affected attempted sequences and their checkpoints. | Do not recover from maximum position or assume failed decode atomicity. No new full KV copy. Other slots may survive only within the backend's sequence-isolation guarantees; dead GPU recovery is out of scope. |
| Draft catch-up `process` false | Invalidate participating speculative sequences/checkpoints and draft alignment. | Target success alone does not make a resumable combined state. Independently successful nonspeculative slots can commit their own target work. |
| Draft generation returns a partial/empty proposal | Never commit the proposal. Require checked suffix cleanup and valid drafter state before continuing/reusing. | The helper exposes no failure code. Cleanup failure must disable reuse, rather than interpreting an empty proposal as success. |
| Speculative verification/stop cleanup refuses removal | Disable reuse of the inconsistent boundary and invalidate incompatible checkpoints. | Check both target and draft removal, not just target. Preserve normal completion/error reporting semantics. |
| Image helper returns any error | Invalidate that sequence and its checkpoints. | The opaque result cannot distinguish an encoder-only failure from a later partially mutating image decode. Retain no incomplete image. |
| Limited rollback on the next request | Restore an applicable existing checkpoint, otherwise full prefill. | Actual restored boundary initializes progress. The checkpoint must match the confirmed record/LoRA and have all required draft/drafter state. Failed restore falls back to a cleared sequence. |
| Stop/unload/reset/reload | Clear all records/checkpoints before the context disappears, including idle records. | A caller may hold the engine after stop; that reference must not expose detached reusable state. |
| Embedding overwrite | Invalidate all slot records/checkpoints before writing embeddings. | Existing `embedNow` already does this; retain regression coverage. |

Normal completion and safe cancellation/error finalization must publish the
record, producing LoRA set and prompt count together under `m_recordMutex`.
Checkpoints beyond the actual retained boundary must be removed, including when
restoration retained fewer cells than the requested common prefix.
`cache_prompt:false` still bypasses reuse. `kvPrefixReuseLength` must still
leave at least one prompt cell for fresh logits.

The conservative uncertain-failure rows intentionally make no promise of reuse
after every error. Existing partial checkpoints cannot reconstruct arbitrary
ordinary-KV corruption. A future verified recovery must establish both content
and matching auxiliary state; position bounds alone are insufficient.

## Integration audit

`providers/llama.cpp::prepareGeneration`/`runInference` use this same engine for
library requests. Scheduler `handOff` installs the cancellation predicate and
completion callback; `completeHanded` (the current name of the planned
`finishHanded`) copies `generation.cachedCells` into job statistics and existing
telemetry. The server disconnect path already cancels scheduler jobs. No
endpoint/cache API changes are needed. The existing asynchronous slot-status
snapshot publication is outside this task (#1068).

`ModelRuntime` stops engines on unload/reset. `stop` frees contexts after
joining; currently idle records are not cleared, so lifecycle validation must
cover a retained engine reference as well as runtime lookup disappearance.
An external master-mind worker restart can preserve reuse only if ArbiterAI's
engine/context and compatible slot survive.

## Step 1 reproduction

Fixture search: `mm ref search qwen3` found `qwen-gguf-reasoning-test`.
`mm ref get qwen-gguf-reasoning-test` registered this run's use of its
`Qwen3-0.6B-Q8_0.gguf` (609.8 MB). Only that model was used for these probes.
The same reference also contains Qwen2.5-1.5B for later deterministic
equivalence checks; that path was not executed in step 1.

Two temporary tests were added at the start of `LlamaSlotEngineTest` in
`tests/llamaProviderTests.cpp`, without changing the production engine.
`./build.sh` succeeded. The exact replay patch is task attachment **4166**,
`cancellation-reproduction.patch`, SHA-256
`13760b61232db689cab6ba6509f92b536a1aef24db21dd5b7c0db017b08ac492`.
Retrieve it with `mm attachment 4166`, apply it with `git apply` against
the investigation baseline, then build.
The tests are removed after reproduction so this investigation commit does
not leave permanently failing tests in the target. Implementation steps
should reapply/adapt them and keep the regressions when the feature passes.

### Prefill cancellation

```text
test: LlamaSlotEngineTest.CancelledPrefillRetainsOnlyConfirmedPromptCells
break: unchanged production code at 9f9ee317; start clears record
       (slotEngine.cpp:486–495), finish publishes only Success (1133–1165).
command:
  mm run --lock gpu -- env \
    THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
    ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter='LlamaSlotEngineTest.CancelledPrefillRetainsOnlyConfirmedPromptCells' \
    --gtest_output=xml:/mm/task/step1/prefill-old.xml
failed with:
  tests/llamaProviderTests.cpp:3147: atFinish expected first 64 prompt
  cells (token id 14990), actual {}.
  tests/llamaProviderTests.cpp:3152: retry.cachedCells expected 64, actual 0.
also failed:
  Containing-suite results are recorded below.
```

With n_batch=32, n_ubatch=16, a 160-cell prompt, and no speculation,
`onStart` enables a running-step poll counter. The third poll aborts after
exactly two successful batches. The engine log reports `64 of 160 cells`.
The test reads `kvRecord(0)` inside `onFinish`, checks Cancelled and exactly
one completion, then retries with caching and no generation. Completion
and result checks passed; the record/reuse assertions failed. The retry
therefore processed 160 prompt cells instead of the expected 96. This is a
baseline lost-work observation, not evidence that retention is implemented.
The test uses bounded future waits, without sleep-based cancellation timing.

Single-test result: **0 passed, 1 failed, 0 skipped**, 818 ms.
Full stdout: task attachment **4167**, `prefill-old.log`.

### Generation cancellation

```text
test: LlamaSlotEngineTest.CancelledGenerationRetainsCommittedTokensAndExcludesPending
break: unchanged production code at 9f9ee317; finish publishes only Success
       (src/arbiterAI/slotEngine.cpp:1144).
command:
  mm run --lock gpu -- env \
    THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
    ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter='LlamaSlotEngineTest.CancelledGenerationRetainsCommittedTokensAndExcludesPending' \
    --gtest_output=xml:/mm/task/step1/generation-old.xml
failed with:
  tests/llamaProviderTests.cpp:3186: kvRecord expected 11 cells
  {40451,752,264,3364,911,264,326,57909,13,3555,525}, actual {}.
  tests/llamaProviderTests.cpp:3191: retry.cachedCells expected 8, actual 0.
also failed:
  Containing-suite results are recorded below.
```

Greedy sampling of a nine-token raw prompt aborts once the third token has
been sampled. Only the first two generated tokens have been decoded; the
third is pending. The expected record contains nine prompt plus two
committed generated cells. The log reports cancellation `after 2 tokens`.
Cancelled and three-sample checks passed. A retry of the original prompt
should reuse eight cells (leaving one for logits), but reused zero.

Single-test result: **0 passed, 1 failed, 0 skipped**, 875 ms.
Full stdout: task attachment **4168**, `generation-old.log`.

Both tests observed their own assertions fail against the old behavior;
neither used a compile failure or a fixture failure as falsification.
The generation probe demonstrates the missing record but does not
independently falsify a future pending-token guard: when implementing that
guard, also mutate inclusion of the pending token and observe this test fail.
That distinguishes retention coverage from pending-exclusion coverage.

### Containing suite and restored baseline

```sh
mm run --lock gpu -- env \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSlotEngineTest.*' \
  --gtest_output=xml:/mm/task/step1/suite-old.xml
```

With both temporary probes present, this suite ran **6 tests: 4 passed,
2 failed, 0 skipped** (10.113 s). The only failures were the two probes.
For `CancelledPrefillRetainsOnlyConfirmedPromptCells`, `also failed` is
`CancelledGenerationRetainsCommittedTokensAndExcludesPending`. For
`CancelledGenerationRetainsCommittedTokensAndExcludesPending`, `also failed`
is `CancelledPrefillRetainsOnlyConfirmedPromptCells`. The four existing
slot-engine tests all passed. Full stdout: task attachment **4169**,
`suite-old.log`. This suite run measures the collateral failures; they
are not inferred from the single-test runs.

Afterward, `git apply --reverse` of the exact reproduction patch removed
the probes. A byte comparison against
`git show HEAD:tests/llamaProviderTests.cpp` confirmed exact restoration, and
`git diff --exit-code -- tests/llamaProviderTests.cpp` was empty.
No production mutation was needed.

`./build.sh` then succeeded with the probes removed. Repeating the same
suite command with `suite-restored.xml` output ran the original **4 tests:
4 passed, 0 failed, 0 skipped** (8.531 s).
Full stdout: task attachment **4171**, `suite-restored.log`.

The full restored test binary was then run without model fixture environment
variables:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:/mm/task/step1/full-restored.xml
```

Result: **970 tests from 127 suites; 826 passed, 0 failed, 144 skipped**
(128.768 s). Full stdout: task attachment **4172**, `full-restored.log`.
These skips do not demonstrate model-dependent behavior. The separate
Qwen3 suite above supplies the executed inference evidence. Both step-1
builds completed successfully; build stdout is retained under
`$MM_TASK_DIR/step1/build-repro.log` and `build-restored.log`.

## Step 2: confirmed-progress accounting

Started from clean `05a128db70bb5b49dd03108e25006348bea139b6`;
origin/main remains `9f9ee317e86aead135a76445172e53765a77962f`.
The installed/link-selected llama package remains the b12977 package described
above. Reused the reference through `mm ref search qwen3` and
`mm ref get qwen-gguf-reasoning-test` in this run.

Each slot now has a private `KvProgress` ledger: confirmed prompt record
cells, the current batch's attempted prompt cells, and explicit validity.
`start` resets it to the boundary actually kept/restored, after any fallback.
Text assembly stages contributions without advancing the confirmed count.
After successful target processing and applicable draft catch-up, the engine
confirms those contributions before generating or saving a checkpoint.
Each successfully completed image confirms its whole record-cell count,
independently of the helper's model-position result. `generatedInKv` remains
the separate list of decoded/verified generated tokens; sampling alone never
appends to it. Successful finalization consumes the confirmed prompt count.

Failures conservatively invalidate the ledger for now. Step 4 will distinguish
known-safe target failures from uncertain mutations and handle checkpoint
invalidation. Cancellation/error publication remains unchanged in this step;
the two step-1 cancellation regressions are still for step 3. Step 5 must
finish checking speculative removal/auxiliary state. No cache API or KV copy
was introduced.

Checkpoint trimming at start now uses actual retained cells, including when a
restore reaches an earlier boundary than requested. New checkpoints label their
record boundary with the confirmed count, rather than an attempted cursor.

The private friend test accessor reads live slots only on the engine thread,
from existing callbacks. It adds no runtime callback or public cache surface.
The two `SlotKvProgressTest` tests run without a GGUF. Their synthetic image
contribution checks accounting units only; it is not vision-backend evidence.
The two new `LlamaSlotEngineTest` tests run real inference: one warms 64 cells,
then inspects 64/96/128 confirmed cells on a longer prompt's successive step
boundaries; the other inspects the full prompt plus 0/1/2 committed generated
tokens while three tokens are sampled, with the third left pending. Prefill
synchronization uses `onStart`, deterministic polls, a future and bounded waits.
Neither test relies on sleep timing.

The initial build and focused selection passed **4 tests, 0 failed, 0 skipped**:

```sh
mm run --lock gpu -- env \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SlotKvProgressTest.*:LlamaSlotEngineTest.Confirmed*' \
  --gtest_output=xml:/mm/task/step2/focused.xml
```

The initial and first three mutation builds followed the host skill's exemption
for builds, without a hardware lock. The task's explicit build-lock instruction
takes precedence: subsequent builds and the final restored build use
`mm run --lock gpu -- ./build.sh`. All inference runs use the GPU lock.

### Falsification recipes

Each mutation below is applied separately to the implementation in this step.
Every mutated version is built with `./build.sh` before execution, and both
the named single test and its containing suite run with that same mutation.
Backups under `$MM_TASK_DIR/step2/slotEngine.{h,cpp}.good` are restored with
`cp` and verified with `cmp` between mutations. No mutation is kept.

```text
test: SlotKvProgressTest.ConfirmsContributionsWithoutUsingAttemptedPositions
break: src/arbiterAI/slotEngine.h:222
       `promptCells+=attemptedPromptCells;` -> `promptCells=attemptedPromptCells;`
command:
  ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter='SlotKvProgressTest.ConfirmsContributionsWithoutUsingAttemptedPositions'
failed with:
  promptCells expected 22, got 5; expected 150, got 128;
  a second confirmation with no attempted work expected 150, got 0.
also failed:
  SlotKvProgressTest.InvalidStateCannotConfirmUntilResetToRetainedBoundary
  (expected 12, got 4).
  Measured by --gtest_filter='SlotKvProgressTest.*':
  0 passed, 2 failed, 0 skipped.
logs: $MM_TASK_DIR/step2/m1-{single,suite}.{log,xml}
```

```text
test: SlotKvProgressTest.InvalidStateCannotConfirmUntilResetToRetainedBoundary
break: src/arbiterAI/slotEngine.h:221 `if(valid)` -> `if(true)`
command:
  ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter='SlotKvProgressTest.InvalidStateCannotConfirmUntilResetToRetainedBoundary'
failed with:
  promptCells expected 17, got 20 after confirming an invalid ledger.
also failed:
  none; measured by --gtest_filter='SlotKvProgressTest.*':
  1 passed, 1 failed, 0 skipped.
logs: $MM_TASK_DIR/step2/m2-{single,suite}.{log,xml}
```

```text
test: LlamaSlotEngineTest.ConfirmedPrefillIncludesReusedAndCompletedBatches
break: src/arbiterAI/slotEngine.cpp:495
       `slot.confirmed.reset(reused);` -> `slot.confirmed.reset(0);`
command:
  mm run --lock gpu -- env \
    THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
    ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter='LlamaSlotEngineTest.ConfirmedPrefillIncludesReusedAndCompletedBatches'
failed with:
  confirmed prompt expected 64/96/128 on successive step polls,
  actual 0/32/64. cachedCells was still 64.
also failed:
  none; measured with the same lock/environment and
  --gtest_filter='LlamaSlotEngineTest.*': 5 passed, 1 failed, 0 skipped.
logs: $MM_TASK_DIR/step2/m3-{single,suite}.{log,xml}
```

```text
test: LlamaSlotEngineTest.ConfirmedGenerationExcludesSampledPendingToken
break: src/arbiterAI/slotEngine.cpp:1047 insert
       `slot.generatedInKv.push_back(token);` before `slot.pending=token;`
       in sample(), falsely committing an undecoded sample.
command:
  mm run --lock gpu -- env \
    THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
    ./build/linux_x64_debug/arbiterai_tests \
    --gtest_filter='LlamaSlotEngineTest.ConfirmedGenerationExcludesSampledPendingToken'
failed with:
  committed generated cells expected 1/2 during later samples, got 2/4.
  At cancellation expected 2, got 5 while the third sample was pending.
also failed:
  none; measured with the same lock/environment and
  --gtest_filter='LlamaSlotEngineTest.*': 5 passed, 1 failed, 0 skipped.
logs: $MM_TASK_DIR/step2/m4-{single,suite}.{log,xml}
```

All four new tests have assertion-level falsification, including independently
breaking pending exclusion rather than relying on an empty record to fail it.
No new test is exempted as non-falsifiable.

### Restored validation

Both source files were restored byte-for-byte against their saved good copies
after the final mutation (`cmp` on each); `git diff --check` passed.
`mm run --lock gpu -- ./build.sh` passed with the restored implementation.

```sh
mm run --lock gpu -- env \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SlotKvProgressTest.*:LlamaSlotEngineTest.*:LlamaParallelSlotsTest.*:LlamaLoraTest.*:LlamaSpeculativeTest.*:LlamaCheckpointTest.*' \
  --gtest_output=xml:/mm/task/step2/affected-restored.xml
```

Result: **45 tests, 23 passed, 0 failed, 22 skipped** (44.028 s).
Executed: two model-independent ledger tests; all six slot-engine tests; nine
parallel-slot tests; six speculative tests, including five n-gram strategies'
normal output-equivalence comparisons, four-slot generation, draft bounds,
schema behavior and telemetry. This validates existing successful paths, not
yet cancellation-retained retries.

Skipped: all 12 adapter tests (MOE/LoRA fixture variables unset); the MTP
long-prompt yielding test; two opt-in benchmarks; three draft-model tests;
two MTP speculative tests; and both limited-rollback checkpoint tests.
Those model-dependent skips are not execution evidence. Image backends were
not exercised in this step. Compatibility/fault coverage belongs to steps 4–5.

The required full binary was then run without GGUF fixture environment variables:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:/mm/task/step2/full-restored.xml
```

Result: **974 tests from 128 suites, 828 passed, 0 failed, 146 skipped**
(127.854 s). The model-dependent skips are separate from the executed Qwen
selection above. Both the affected selection and full binary exited 0.
Build stdout, every mutation's single/suite stdout and XML, the initial focused
run, restored validation, and byte-matched source backups are kept under
`$MM_TASK_DIR/step2` and in task attachment **4175**, `step2-evidence.tar.gz`
(185301 bytes, SHA-256
`30b3b5795a0304345483b452efdf9d74387a953b2681d96f31d1bafecce9d902`).
Retrieve it with `mm attachment 4175`.

## Step 3: cancellation publication and lifecycle boundaries

Started from clean `6221ebbb3a0479bb5c6b24e925b7bcee92fa9742`;
origin/main remains `9f9ee317e86aead135a76445172e53765a77962f`.
The installed receipt still selects llama-cpp 12977#1 with the ABI above.
Retrieved `qwen-gguf-reasoning-test` again after `mm ref search qwen3`.
All builds and inference in this step use `mm run --lock gpu --`.
Environment: Linux x64 debug in the master-mind project container, GCC 13.3.0,
Vulkan on AMD Radeon Graphics / RADV GFX1151 (Strix Halo), llama-cpp b12977.
The slot-engine focused run and first two mutations set THINK_MODEL_PATH;
the status mutation sets NOTHINK_MODEL_PATH for Qwen2.5. The final affected
selection sets both. No speculative, adapter or vision fixture is enabled by
the five new tests.

`finish` now publishes confirmed prompt cells plus `generatedInKv` on Success
or Cancelled when the ledger is valid. It publishes the record, prompt count,
producing LoRA set and checkpoint trimming together under `m_recordMutex`,
before `onFinish`. Empty/invalid records carry no producing adapters. Only
checkpoints within the published record survive. Temporary prompt, pending,
generation, draft and checkpoint-planning state is discarded after publication.
No pending sampled token is appended to the record. Normal status publication
still happens after completion; this does not change #1068.

A shared private invalidation helper clears records, prompt counts, producing
adapter metadata, draft alignment and checkpoints before embedding overwrites
or shutdown callbacks. This includes idle neighbours of running jobs. The
shutdown thread then finishes running jobs with ModelNotLoaded, publishes
empty idle status, and joins before freeing the context. Direct engine stop
and runtime unload retain no detached records even when callers retain the
engine. Reload starts cold. Runtime reset and backend reinitialization use
`ModelRuntime::freeLlamaModel` / `SlotEngine::stop`; this step executes direct
stop and unload/reload, rather than claiming separate runtime-reset coverage.
Safe-error retention and checked speculative cleanup remain steps 4–5.

Five tests were added before changing production code. Four observed their
assertions fail against the unchanged `6221ebb` executable. The containing
suite used the same byte-identical executable (SHA-256 checked before/after);
source implementation began after those four individual failures, without a
rebuild until the old containing suite completed. The fifth test protects
existing embedding invalidation and requires a narrow mutation, below.

### Test-first falsification

Each single-test command below is prefixed by:

```sh
mm run --lock gpu -- env \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf
```

The suite command is the same prefix plus:

```sh
./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSlotEngineTest.*' \
  --gtest_output=xml:/mm/task/step3/old-suite.xml
```

It ran **11 tests, 7 passed, 4 failed, 0 skipped** (16.354 s). Only the four
new cancellation/shutdown tests below failed. All six existing tests and the
new embedding-overwrite test passed. Each single test ran **0 passed, 1 failed,
0 skipped**, failing on its assertions, not setup or compilation.

```text
test: LlamaSlotEngineTest.CancelledPrefillRetainsConfirmedPrefixIncludingReuse
break: unchanged 6221ebb src/arbiterAI/slotEngine.cpp:1153,
       finish publishes only Success.
command: ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSlotEngineTest.CancelledPrefillRetainsConfirmedPrefixIncludingReuse'
failed with: atFinish expected64/128 confirmed cells, actual{};
  recordPromptCells expected64/128, actual0;
  retry.cachedCells expected64/128, actual0;
  processed prompt cells expected96/32, actual160.
also failed (same suite run above):
  LlamaSlotEngineTest.CancelledGenerationPublishesCommittedTokensBeforeCompletion
  LlamaSlotEngineTest.StoppedAndUnloadedEnginesCannotExposeDetachedRecords
  LlamaSlotEngineTest.StopInvalidatesIdleRecordsBeforeRunningCompletion
logs: $MM_TASK_DIR/step3/old-CancelledPrefillRetainsConfirmedPrefixIncludingReuse.{log,xml}
```

Four deterministic cases cover `(reused cells, newly decoded batches)`:
`(0,0)`, `(0,2)`, `(64,0)`, `(64,2)`, with n_batch=32/n_ubatch=16 and
160 prompt cells. Expected retained counts are 0,64,64,128; the zero-progress
case already passed on old behavior. Running-step polls begin after `onStart`.
A different first token clears the previous iteration; an optional 64-cell
warm request supplies actual reuse. Each callback checks the published record
and prompt count before releasing a bounded future. Retry checks only the
retained work is skipped; a second identical request still decodes one prompt
cell for fresh logits, and cache_prompt:false decodes all cells.

```text
test: LlamaSlotEngineTest.CancelledGenerationPublishesCommittedTokensBeforeCompletion
break: same unchanged Success-only finalization at slotEngine.cpp:1153.
command: ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSlotEngineTest.CancelledGenerationPublishesCommittedTokensBeforeCompletion'
failed with: expected8 prompt +2 committed generated cells, actual{};
  recordPromptCells expected8, actual0; continuation retry.cachedCells expected9, actual0.
also failed (same suite run above):
  LlamaSlotEngineTest.CancelledPrefillRetainsConfirmedPrefixIncludingReuse
  LlamaSlotEngineTest.StoppedAndUnloadedEnginesCannotExposeDetachedRecords
  LlamaSlotEngineTest.StopInvalidatesIdleRecordsBeforeRunningCompletion
logs: $MM_TASK_DIR/step3/old-CancelledGenerationPublishesCommittedTokensBeforeCompletion.{log,xml}
```

The third sampled token is pending when cancellation occurs. Expected record
content contains exactly the first two generated tokens, not that third sample.
The test checks Cancelled, exactly-one completion, `kvRecord` inside and after
`onFinish`, consistent prompt count, and a new request continuing the retained
cells with its final cell decoded again. A separate record-publication mutation
below falsifies pending exclusion independently of missing-record behavior.

```text
test: LlamaSlotEngineTest.StoppedAndUnloadedEnginesCannotExposeDetachedRecords
break: unchanged 6221ebb slotEngine.cpp:326, shutdown omits idle-record invalidation.
command: ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSlotEngineTest.StoppedAndUnloadedEnginesCannotExposeDetachedRecords'
failed with: record.empty expectedtrue, actualfalse; prompt count and status.tokens
  expected0, actual64, for both engine stop and runtime unload.
also failed (same suite run above):
  LlamaSlotEngineTest.CancelledPrefillRetainsConfirmedPrefixIncludingReuse
  LlamaSlotEngineTest.CancelledGenerationPublishesCommittedTokensBeforeCompletion
  LlamaSlotEngineTest.StopInvalidatesIdleRecordsBeforeRunningCompletion
logs: $MM_TASK_DIR/step3/old-StoppedAndUnloadedEnginesCannotExposeDetachedRecords.{log,xml}
```

The retained engine has a null context and rejects further jobs with
ModelNotLoaded. After runtime unload, a new engine starts with an empty record
and cache_prompt:true reports zero cached cells. Repeated stop is harmless.

```text
test: LlamaSlotEngineTest.StopInvalidatesIdleRecordsBeforeRunningCompletion
break: same unchanged missing shutdown invalidation at slotEngine.cpp:326.
command: ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSlotEngineTest.StopInvalidatesIdleRecordsBeforeRunningCompletion'
failed with: onFinish sees idle slot0 record.empty=false instead oftrue,
  prompt count64 instead of0; final idle status.tokens64 instead of0.
also failed (same suite run above):
  LlamaSlotEngineTest.CancelledPrefillRetainsConfirmedPrefixIncludingReuse
  LlamaSlotEngineTest.CancelledGenerationPublishesCommittedTokensBeforeCompletion
  LlamaSlotEngineTest.StoppedAndUnloadedEnginesCannotExposeDetachedRecords
logs: $MM_TASK_DIR/step3/old-StopInvalidatesIdleRecordsBeforeRunningCompletion.{log,xml}
```

A two-slot engine first warms idle slot0, then starts a multi-batch prompt on
empty slot1. `onStart` calls stop on the engine thread (request shutdown without
self-join); shutdown completes the running job ModelNotLoaded exactly once.
Its `onFinish` must see both records invalidated, including the idle neighbour.
External stop joins and the final status has zero cells on both slots. This is
shutdown invalidation coverage, not the healthy-neighbour cancellation case
required in step 6.

### Observed avoided prefill

The initial restored implementation selection passed **5 tests, 0 failed,
0 skipped** (21.868 s), `focused.{log,xml}` in `$MM_TASK_DIR/step3`:

```sh
mm run --lock gpu -- env \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSlotEngineTest.Cancelled*:LlamaSlotEngineTest.StoppedAndUnloaded*:LlamaSlotEngineTest.StopInvalidates*:LlamaSlotEngineTest.EmbeddingOverwrite*' \
  --gtest_output=xml:/mm/task/step3/focused.xml
```

| Cancelled prefill boundary | Retained cells | Retry cached cells | Retry processed prompt cells | Cold processed cells |
|---|---:|---:|---:|---:|
| No reuse, no decoded batch | 0 | 0 | 160 | 160 |
| No reuse, two decoded batches | 64 | 64 | 96 | 160 |
| 64 reused cells, no new batch | 64 | 64 | 96 | 160 |
| 64 reused cells, two decoded batches | 128 | 128 | 32 | 160 |

These counts come from exact record assertions, `SlotJob::cachedCells`,
`promptCells-cachedCells`, and existing cache_prompt logs (including
`reusing 64 of 160` and `reusing 128 of 160`). Controls with cache_prompt:false
report zero cached cells. After successful retry, an identical 160-cell prompt
caches159 and processes1 for fresh logits. The generated continuation retains
10 cells (8 prompt +2 generated), caches9 and processes1. This is avoided
prefill evidence, without a timing threshold or a new benchmark. Output
comparison and inference telemetry integration remain step 6.

### Embedding-invalidation mutation

```text
test: LlamaSlotEngineTest.EmbeddingOverwriteInvalidatesRetainedRecords
break: src/arbiterAI/slotEngine.cpp:1224 delete only `invalidateRecords();`
       inside embedNow(), keeping physical clear/decode and shutdown invalidation.
command: mm run --lock gpu -- env \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSlotEngineTest.EmbeddingOverwriteInvalidatesRetainedRecords'
failed with: kvRecord.empty expectedtrue, actualfalse;
  recordPromptCells expected0, actual64.
  The stale record claims63/64 reused cells after the embedding write;
  the retry returns GenerationError instead ofSuccess (inconsistent positions).
also failed: none, measured with the same lock/env and
  --gtest_filter='LlamaSlotEngineTest.*':10 passed,1 failed,0 skipped (31.625s).
logs: $MM_TASK_DIR/step3/m1-{single,suite}.{log,xml}, build-m1.log, m1.patch
```

The single test ran **0 passed, 1 failed, 0 skipped** (2.047 s). Its direct
invalidation assertions failed before the later retry error. The mutation
compiled with locked `./build.sh`. Restored `slotEngine.cpp` from its good
backup and compared both cpp and header byte-for-byte with `cmp` before the
next mutation; restoration SHA-256s are in `m1-restored.sha256`. Embedding
invalidation is required even if the generation context does not return an
embedding: it must happen before the first overwrite, including failure exits.
This dense-model fixture has no checkpoints; the empty-checkpoint assertion
is a lifecycle guard and does not claim limited-rollback execution.

### Published pending-token mutation

```text
test: LlamaSlotEngineTest.CancelledGenerationPublishesCommittedTokensBeforeCompletion
break: src/arbiterAI/slotEngine.cpp:1162 insert
  `if(slot.hasPending) record.push_back(slot.pending);`
  after appending generatedInKv in finish(), leaving the ledger unchanged.
command: mm run --lock gpu -- env \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaSlotEngineTest.CancelledGenerationPublishesCommittedTokensBeforeCompletion'
failed with: expected10 record cells (8 prompt +2 decoded generated tokens),
  actual11, with undecoded pending token57909 appended.
  Both onFinish and post-completion kvRecord assertions fail.
also failed: none, measured with the same lock/env and
  --gtest_filter='LlamaSlotEngineTest.*':10 passed,1 failed,0 skipped (35.245s).
logs: $MM_TASK_DIR/step3/m2-{single,suite}.{log,xml}, build-m2.log, m2.patch
```

The single test ran **0 passed, 1 failed, 0 skipped** (1.833 s). This separate
mutation tests published record content, independently of the step-2 mutation
of the committed-generation ledger. The mutation compiled with locked
`./build.sh`. Restored the saved good cpp and compared cpp/header byte-for-byte
before the final restored build; hashes are in `m2-restored.sha256`.
All five new tests have assertion-level falsification. No test is exempted.

### Existing status-test compatibility

The first restored affected selection ran **50 tests: 27 passed, 1 failed,
22 skipped** (50.025 s), `affected-restored.{log,xml}`. The sole failure was
`LlamaParallelSlotsTest.TheLoadedModelShowsItsSlots`: it expected the maximum
idle record count to equal the newest short reply's47 cells, but a cancelled
request now legitimately retained49 cells. The old assertion assumed cancelled
slots were empty. This is a test expectation made obsolete by this feature,
not evidence of #1068 or a production status bug.

The existing test now captures both cancelled records at completion, checks
that a later request preserves them while using an empty slot, and compares
each idle status count with its own record. Exactly one previously empty slot
must contain the short reply. It waits boundedly for eventual idle status,
without changing the completion/status publication order. Because this test
changed, it also requires its own narrow compiling falsification, below.

```text
test: LlamaParallelSlotsTest.TheLoadedModelShowsItsSlots
break: src/arbiterAI/slotEngine.cpp:368 in publishStatus(), replace
  `slot.state==SlotState::Idle?static_cast<int>(slot.record.size()):slot.nPast`
  with `slot.state==SlotState::Idle?0:slot.nPast`.
command: mm run --lock gpu -- env \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaParallelSlotsTest.TheLoadedModelShowsItsSlots'
failed with: status.tokens expected49/48/47 (the slots' actual records),
  actual0/0/0; reply slots expected1, actual0.
also failed: none, measured with the same lock/env and
  --gtest_filter='LlamaParallelSlotsTest.*':8 passed,1 failed,2 skipped (13.741s).
logs: $MM_TASK_DIR/step3/m3-{single,suite}.{log,xml}, build-m3.log, m3.patch
```

The single test ran **0 passed, 1 failed, 0 skipped** (1.088 s). The two suite
skips are the MTP-dependent long-prompt yielding fixture and opt-in throughput
benchmark. The mutation compiled with locked `./build.sh`. Restored cpp from
the saved good copy and compared cpp/header byte-for-byte before the final
build; restoration hashes are in `m3-restored.sha256`. Five added tests and
this one changed existing test all have assertion-level falsification and
measured containing-suite collateral results.

### Final restored validation

After m3, cpp and header again matched their saved good versions byte-for-byte
(`cmp` and `sha256sum -c m3-restored.sha256`). `git diff --check` passed, and
both implementation/test diffs were inspected. The final locked build passed:

```sh
mm run --lock gpu -- ./build.sh
```

The earlier restored build had passed before the first affected run exposed the
obsolete max-across-slots assertion. The final build includes that test-only
compatibility update, with every production mutation removed.

```sh
mm run --lock gpu -- env \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SlotKvProgressTest.*:LlamaSlotEngineTest.*:LlamaParallelSlotsTest.*:LlamaLoraTest.*:LlamaSpeculativeTest.*:LlamaCheckpointTest.*' \
  --gtest_output=xml:/mm/task/step3/affected-final.xml
```

Result: **50 tests, 28 passed, 0 failed, 22 skipped** (49.631 s).
Executed: both model-independent accounting tests; all eleven slot-engine
cases including the five new cancellation/lifecycle tests; nine parallel-slot
cases including the updated retained-idle-status check; and six existing
speculative cases, including normal n-gram strategies/output equivalence,
parallel generation, bounds, schema handling and telemetry. These existing
speculative successes do not establish cancelled-speculation recovery.

The 22 skips remain: twelve adapter/MOE tests (fixture variables unset), the
MTP long-prompt yielding test, two opt-in benchmarks, three draft-model tests,
two MTP speculative tests and two limited-rollback checkpoint tests. No vision
backend ran in this step. Skips are not evidence for those paths; steps 4–5
must retrieve and exercise their supported fixtures or document unavailability.

The required full test binary then ran without GGUF fixture variables:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_output=xml:/mm/task/step3/full-final.xml
```

Result: **979 tests from 128 suites, 828 passed, 0 failed, 151 skipped**
(126.099 s). The five new model-dependent tests skip in this run; their
executed evidence is the focused and affected model selections above.
No production file changed after the final restored build. Final staged and
unstaged diffs were inspected before committing, with no mutation left behind.

All step-3 builds, single-test and containing-suite logs/XML, old executable
checksum, exact test-first and mutation patches, restoration hashes and good
source copies are in task attachment **4178**, `step3-evidence.tar.gz`.
SHA-256: `8095b3449cc9a56d2eb25ba30bd7ccf53b06fdcd03559617775e5113d44039d5`.
Retrieve with `mm attachment 4178`; same-host artifacts are under
`$MM_TASK_DIR/step3`. `results.txt` summarizes every suite result, including the
initial affected compatibility failure. The archive's `final.patch` predates
only this attachment-reference paragraph. All evidence is retained; failing
mutation versions are never committed.

## Coverage still required

Steps 1–3 provide source investigation, accounting, cancellation retention and
lifecycle validation. They do not claim executed target/draft/image fault
recovery, adapter isolation, limited-rollback retention, scheduler telemetry
equivalence, or full-feature final validation. Those belong to steps 4–7.
Model-dependent skips will be listed separately from execution evidence.
