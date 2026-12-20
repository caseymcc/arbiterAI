# Confirmed slot KV retention: investigation and test evidence

Task #1103. Steps 1–6 implement and validate confirmed-prefix retention; step 7
documents the public contract and indexes the final review evidence below.
The earlier sections retain their original step-specific baseline and results.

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

## Coverage still required after step 3 (historical)

Steps 1–3 provide source investigation, accounting, cancellation retention and
lifecycle validation. They do not claim executed target/draft/image fault
recovery, adapter isolation, limited-rollback retention, scheduler telemetry
equivalence, or full-feature final validation. Those belong to steps 4–7.
Model-dependent skips will be listed separately from execution evidence.
Steps 4–6 below supply that evidence; the final acceptance index records the
remaining coverage limits.

## Step 4: safe errors and uncertain state

This run starts at `1e50aaf43172ac8534100ae6a52158991b9ddc6e`, with
`origin/main` still `9f9ee317e86aead135a76445172e53765a77962f`. The installed
llama receipt remains `12977#1`, ABI
`de7abb951633b212c81daa7723e965ecc2677edcdf8c5a2dfd6825d995266357`.
The b12977 sources inspected in step 1 still apply. No dependency change or
new full KV snapshot is introduced. Builds and all test executions in this
step use `mm run --lock gpu --`.

`KvProgress::rejectTarget` drops attempted contributions and permits the
already confirmed boundary only for target results `-1` and `1`, with unchanged
auxiliary state. It never revives an invalid ledger. Other results, including
abort `2`, fatal `-2` and unknown `17`, invalidate the attempted sequences.
`finish(GenerationError)` now uses that validity decision and publishes the
same confirmed record/prompt-length/producing-LoRA/checkpoint metadata as
cancellation before completing the job. The backend's result/detail remains
unchanged; this does not convert an error into success.

Draft requests are tracked separately from proposal length. If drafting ran
before a failed target call, the safe target result alone cannot certify the
draft context or auxiliary state, even for an empty proposal. That boundary
is invalidated conservatively. The context-full path checks this condition
too; currently a full slot has no draft budget, so it does not request one.
Draft catch-up failure remains opaque and invalidates the participating
speculative sequences; independently successful nonspeculative participants
still commit their own work. Every image-helper error invalidates its sequence,
including codes which would be nonmutating for a single target call: the helper
can have completed earlier calls. Speculative removal/restore/accept validity
is deliberately the following compatibility step, not claimed solved here.

A private friend-accessible error hook covers target decode, draft catch-up
and image evaluation. Zero means call the actual backend; a nonzero result
injects an error and can follow explicit partial backend work. There is no
public fault or cache API. `llamaSlotEngineTestAccess.h` shares the existing
friend accessor between provider and vision tests without duplicate class
definitions. Hooks are configured/cleared on the engine thread.

Fixtures were searched and retrieved again through `mm ref`:
`qwen-gguf-reasoning-test` supplies Qwen3-0.6B-Q8_0 (THINK_MODEL_PATH) and
Qwen2.5-1.5B-Instruct-Q4_K_M (NOTHINK_MODEL_PATH); `tinygemma3-vision-test`
supplies tinygemma3-Q8_0.gguf, its projector and labelled CIFAR-10 images
(TINYGEMMA3_PATH). The two new speculative failure tests additionally register
the same Qwen3 fixture under separate target/draft model names and execute
both `ngram_cache` and a real draft-model setup. This self-draft pairing tests
failure bookkeeping/alignment; it is not evidence for a different model pair's
quality or performance.

The uncertain target injection decodes 16 cells of a planned 32-cell batch
using the real linked backend, then reports `2`, `-2` or `17`. Assertions establish
32 previously confirmed cells, 32 attempted cells, attempted position 64, and
actual memory maximum 47. The engine must invalidate, not publish either 64
attempted cells or a prefix inferred from 47. A synthetic existing checkpoint
at 32 is also removed. The image injection runs both before any image mutation
and after one real sequence KV cell is written at the image's starting position;
that cell uses a valid text token to simulate opaque helper mutation. It does
not claim to inject a CLIP encoder failure or to execute a partially aborted
embedding decode. The same test retries through actual image evaluation after
clearing the hook. The policy intentionally needs no knowledge of the opaque
helper's partially written contents.

### Test-first failures on old retention

The test-first build includes only the private injection seam in the production
engine; retention is otherwise unchanged from `1e50aaf`. Its executable SHA-256
is `250c9f8d6b86e99e6b9bbbbe383314f6af37d69021135938a5569728695f4b69`, verified
unchanged after all four runs. `compiled-tests-first.patch` and
`old-slotEngine.{h,cpp}` in the step-4 evidence reproduce this setup.
`tests-first.patch` additionally contains the two subsequently written
speculative tests; it precedes the shared-accessor move and unit/image tests. The first four model tests were
compiled in this executable; later speculative/image/unit tests are falsified
with the targeted mutations below.

All commands in this step run in `/app`. In the following blocks, `RUN` expands
to the exact common command prefix (no wrapper script is required to replay):

```sh
mm run --lock gpu -- env \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  TINYGEMMA3_PATH=/refs/tinygemma3-vision-test/tinygemma3-Q8_0.gguf \
  ./build/linux_x64_debug/arbiterai_tests
```

```text
test: LlamaSlotEngineTest.SafeTargetFailuresRetainOnlyConfirmedPrefill
break: old retention at 1e50aaf; with seam, slotEngine.cpp:950 unconditionally
  invalidates after target error; :1158 excludes GenerationError publication.
command: RUN --gtest_filter='LlamaSlotEngineTest.SafeTargetFailuresRetainOnlyConfirmedPrefill'
failed with: callback record expected32/96 confirmed prompt cells, actual{};
  recordPromptCells expected32/96, actual0; retry.cachedCells expected32/96,
  actual0. Both -1 and1 and reused0/64 execute.
also failed: SafeGenerationFailureExcludesAttemptedPendingToken and
  ContextFullRetainsCommittedPrefix in LlamaSlotEngineTest.* (12pass/3fail/0skip).
logs: old-prefill.{log,xml}, old-suite.{log,xml}
```

```text
test: LlamaSlotEngineTest.SafeGenerationFailureExcludesAttemptedPendingToken
break: same old unconditional invalidation and nonpublication at :950/:1158.
command: RUN --gtest_filter='LlamaSlotEngineTest.SafeGenerationFailureExcludesAttemptedPendingToken'
failed with: expected8prompt+2committed=10 cells, actual{};
  recordPromptCells expected8, actual0; retry.cachedCells expected9, actual0.
also failed: SafeTargetFailuresRetainOnlyConfirmedPrefill and
  ContextFullRetainsCommittedPrefix in the same containing-suite run.
logs: old-generation.{log,xml}, old-suite.{log,xml}
```

```text
test: LlamaSlotEngineTest.ContextFullRetainsCommittedPrefix
break: old finish excludes GenerationError publication at slotEngine.cpp:1158.
command: RUN --gtest_filter='LlamaSlotEngineTest.ContextFullRetainsCommittedPrefix'
failed with: expected508prompt+4committed=512 cells, actual{};
  recordPromptCells expected508, actual0; retry.cachedCells expected507, actual0.
also failed: SafeTargetFailuresRetainOnlyConfirmedPrefill and
  SafeGenerationFailureExcludesAttemptedPendingToken in the same suite run.
logs: old-context.{log,xml}, old-suite.{log,xml}
```

Each single test ran **0 passed/1 failed/0 skipped** (1.361/0.837/1.108 s,
respectively). The containing `RUN --gtest_filter='LlamaSlotEngineTest.*'`
ran **15 tests: 12 passed/3 failed/0 skipped** (19.668 s); these were the only
three failures, read from its XML. The uncertain-target test passed this
conservative old behavior, so it needs the explicit invalidation mutation.
A separate pending-token mutation below distinguishes safe-error retention
from exclusion of the attempted pending token.

The first restored focused run passed nine tests (the three accounting cases,
four target-error cases and two speculative failure cases), then aborted in
the image test's retry: tinygemma's non-causal image batches require
`n_ubatch >= n_batch`, while the new fixture initially used8/16. This was a
fixture configuration error, not an assertion falsification. The fixture was
corrected to16/16 without changing production recovery. The interrupted run
is retained as `focused.{log,err}` (exit134, no XML), and is not counted as a
complete passing selection. The corrected run is recorded separately below.

### Auxiliary-state guard mutation (m1)

```text
test: SlotKvProgressTest.TargetFailureRequiresNonmutatingResultAndUnchangedAuxiliaryState
break: src/arbiterAI/slotEngine.h:241 in rejectTarget(), replace
  `||!auxiliaryUnchanged` with `||(!auxiliaryUnchanged&&false)`.
command: RUN --gtest_filter='SlotKvProgressTest.TargetFailureRequiresNonmutatingResultAndUnchangedAuxiliaryState'
failed with: progress.valid expectedfalse, actualtrue, for result-1/1 with
  auxiliaryUnchanged=false. Confirmed counts still stay17; attempts clear.
also failed: none, measured with RUN --gtest_filter='SlotKvProgressTest.*':
  2 passed/1 failed/0 skipped (0s).
logs: m1-unit.{log,xml}, m1-unit-suite.{log,xml}
```

```text
test: LlamaSpeculativeTest.SafeTargetFailureAfterDraftingDisablesReuse
break: the same m1 rejectTarget auxiliary guard mutation at slotEngine.h:241.
command: RUN --gtest_filter='LlamaSpeculativeTest.SafeTargetFailureAfterDraftingDisablesReuse'
failed with: record.empty expectedtrue, actualfalse; retry.cachedCells
  expected0, actual63. Both ngram_cache and real Qwen3 self-draft execute.
also failed: none, measured with RUN --gtest_filter='LlamaSpeculativeTest.*':
  7 passed/1 failed/6 skipped (25.178s).
logs: m1-spec.{log,xml}, m1-spec-suite.{log,xml}
```

Both single tests ran **0 passed/1 failed/0 skipped** (0s and2.072s).
The missing distinct draft-target/MOE/MTP fixtures and opt-in benchmark skips in
the containing suite are not execution evidence. The failure-path integration
uses its explicitly registered same-GGUF target/draft pair. `m1.patch` is the
exact compiling mutation; `build-m1.{log,err}` records the successful locked
build. cpp/header were restored byte-for-byte before m2;
`m1-restored.sha256` records the matching hashes. These two tests need no
falsification exemption.

### Uncertain target result mutation (m2)

```text
test: LlamaSlotEngineTest.UncertainTargetFailureInvalidatesPartiallyMutatedSequence
break: src/arbiterAI/slotEngine.cpp:955 replace
  `slot->confirmed.rejectTarget(result, ...)` with
  `slot->confirmed.rejectTarget(1, ...)`, preserving the actual error detail.
command: RUN --gtest_filter='LlamaSlotEngineTest.UncertainTargetFailureInvalidatesPartiallyMutatedSequence'
failed with: record.empty and checkpointCells.empty expectedtrue, actualfalse;
  recordPromptCells and retry.cachedCells expected0, actual32, for2/-2/17.
  Setup assertions still pass:32confirmed,32attempted,nPast64,backendmax47.
also failed: none, measured with RUN --gtest_filter='LlamaSlotEngineTest.*':
  14 passed/1 failed/0 skipped (19.461s).
logs: m2-single.{log,xml}, m2-suite.{log,xml}
```

Single result: **0 passed/1 failed/0 skipped** (0.924s). This is an assertion
failure after real partial processing, not a fixture/build failure. Exact
mutation `m2.patch`, successful locked build `build-m2.{log,err}` and
byte-matched restoration `m2-restored.sha256` are retained. The synthetic
checkpoint at32 remains applicable in size under the mutation and is therefore
wrongly preserved; the correct invalidation removes it regardless of size.

### Opaque draft catch-up mutation (m3)

```text
test: LlamaSpeculativeTest.OpaqueDraftFailureInvalidatesConfirmedPrefix
break: src/arbiterAI/slotEngine.cpp:982 omit only `slot->confirmed.invalidate();`
  immediately before the draft-failure errorDetail assignment.
command: RUN --gtest_filter='LlamaSpeculativeTest.OpaqueDraftFailureInvalidatesConfirmedPrefix'
failed with: record.empty and checkpointCells.empty expectedtrue, actualfalse;
  recordPromptCells/retry.cachedCells expected0, actual32. Both ngram_cache
  and the real draft-model setup execute. Actual target max63 with32confirmed
  establishes successful target work before the injected opaque draft failure.
also failed: none, measured with RUN --gtest_filter='LlamaSpeculativeTest.*':
  7 passed/1 failed/6 skipped (25.149s).
logs: m3-single.{log,xml}, m3-suite.{log,xml}
```

Single result: **0 passed/1 failed/0 skipped** (2.526s). The original error
code/detail assertions remain passing. `m3.patch`, successful locked
`build-m3.{log,err}`, and `m3-restored.sha256` are retained; source was restored
byte-for-byte before m4. The same six unavailable/opt-in cases skip as in m1.

### Opaque image-helper mutation (m4)

```text
test: LlamaVisionTest.OpaqueImageFailureInvalidatesConfirmedPrefixAndCheckpoints
break: src/arbiterAI/slotEngine.cpp:576 omit only `slot.confirmed.invalidate();`
  immediately before the image-helper failure errorDetail assignment.
command: RUN --gtest_filter='LlamaVisionTest.OpaqueImageFailureInvalidatesConfirmedPrefixAndCheckpoints'
failed with: record.empty and checkpointCells.empty expectedtrue, actualfalse;
  recordPromptCells and retry.cachedCells expected0, actual5. Both no-mutation
  and one-real-KV-cell mutation variants fail these assertions. The actual
  image retry still succeeds after clearing the hook.
also failed: none, measured with RUN --gtest_filter='LlamaVisionTest.*':
  13 passed/1 failed/1 skipped (7.883s).
logs: m4-single.{log,xml}, m4-suite.{log,xml}
```

Single result: **0 passed/1 failed/0 skipped** (0.685s). The skipped Qwen3.5
context-full fixture was not supplied in this step; tinygemma's other13 tests
passed. `m4.patch`, successful locked `build-m4.{log,err}` and
`m4-restored.sha256` are retained. cpp/header were restored byte-for-byte before
m5. All eight added tests have now been observed failing their own assertions;
none needs an exemption. m5 separately proves pending-token exclusion on safe
errors, rather than relying only on the old empty-record failure.

### Safe-error pending-token mutation (m5)

```text
test: LlamaSlotEngineTest.SafeGenerationFailureExcludesAttemptedPendingToken
break: src/arbiterAI/slotEngine.cpp:955, immediately after rejectTarget(), add
  `if(slot->state==SlotState::Generating&&slot->confirmed.valid)`
  `    slot->generatedInKv.push_back(slot->pending);`
  This falsely commits pending only on the safe target-error path.
command: RUN --gtest_filter='LlamaSlotEngineTest.SafeGenerationFailureExcludesAttemptedPendingToken'
failed with: expected8prompt+2committed=10 record cells, actual11 including
  sampled-but-undecoded token9707. The two committed tokens are1479,198.
also failed: none, measured with RUN --gtest_filter='LlamaSlotEngineTest.*':
  14 passed/1 failed/0 skipped (19.314s).
logs: m5-single.{log,xml}, m5-suite.{log,xml}
```

Single result: **0 passed/1 failed/0 skipped** (1.058s). This separates pending
exclusion from the old nonpublication failure of the same test. `m5.patch`,
successful locked `build-m5.{log,err}` and `m5-restored.sha256` are retained.
After restoration, `sha256sum -c good-source.sha256` reports both production
files OK and `git diff --check` passes. None of the eight new tests is exempt
from falsification; every mutation compiled, hit test assertions, ran its
containing suite, and was restored byte-for-byte.

### Restored validation and observed reuse

The final restored `mm run --lock gpu -- ./build.sh` passed
(`build-final.{log,err}`). Both source files still match `good-source.sha256`,
and the rebuilt executable hash is saved in `final-binary.sha256`. The
corrected focused selection (`focused-corrected.{log,xml}`) passed
**10 tests/0 failed/0 skipped** (8.112s): three model-independent cases,
four target/context-full cases, both speculative failure cases and the image
failure/retry case. No production or test behavior changed after that run;
m1–m5 were restored to the same source bytes. The initial image configuration
abort is recorded above and is not substituted for a failing assertion.

| Error boundary | Retained record cells | Retry prompt cells | Retry cached cells | Retry processed cells |
| --- | ---: | ---: | ---: | ---: |
| Target-1/1 after one 32-cell batch, no initial reuse | 32 | 160 | 32 | 128 |
| Target-1/1 after 64 reused +32 newly decoded cells | 96 | 160 | 96 | 64 |
| Target1 during generation, third sample still pending | 10 (8 prompt+2 generated) | 10 | 9 | 1 |
| Context-full after 508 prompt+4 generated cells | 512 | 508 | 507 | 1 |
| Uncertain target2/-2/17 after partial batch mutation | 0 | 160 | 0 | 160 |
| Opaque image1, before/after simulated mutation | 0 | 274 | 0 | 274 |

These are record assertions and `promptCells-cachedCells`, supported by existing
logs such as `reusing 32 of 160`, `reusing 96 of 160`, `reusing 9 of 10` and
`reusing 507 of 508`. A complete 160-cell prefill would process160; safe retention
avoids32/96 of those cells. Fresh logits still require at least one cell.
No timing threshold, throughput claim, benchmark framework or generation
resumption is introduced. Scheduler telemetry/cold output equivalence remains
the dedicated integration step.

The final affected selection used `RUN` with:

```sh
--gtest_filter='SlotKvProgressTest.*:LlamaSlotEngineTest.*:LlamaParallelSlotsTest.*:LlamaLoraTest.*:LlamaSpeculativeTest.*:LlamaCheckpointTest.*:LlamaVisionTest.*'
```

Result: **72 tests, 49 passed/0 failed/23 skipped** (71.029s),
`affected-final.{log,xml}`. Per-suite results read from XML:

| Suite | Passed | Failed | Skipped |
| --- | ---: | ---: | ---: |
| SlotKvProgressTest | 3 | 0 | 0 |
| LlamaSlotEngineTest | 15 | 0 | 0 |
| LlamaParallelSlotsTest | 9 | 0 | 2 |
| LlamaSpeculativeTest | 8 | 0 | 6 |
| LlamaVisionTest | 14 | 0 | 1 |
| LlamaLoraTest | 0 | 0 | 12 |
| LlamaCheckpointTest | 0 | 0 | 2 |

Executed paths include normal dense cancellation/lifecycle tests, all new safe
and uncertain target errors, n-gram strategies, real Qwen3 self-draft failure
paths, the other supported speculative successes, and actual tinygemma image
inference/retry. Missing fixtures/opt-ins account for 23 skips: twelve adapter/MOE
cases; long-prompt MTP yielding and the parallel throughput benchmark; two
distinct-draft-target cases, one incompatible-vocabulary MOE case, two MTP cases
and the speculative benchmark; two limited-rollback checkpoint cases; and
Qwen3.5's image-context-full case. Skips do not validate those paths. M-RoPE,
adapter cancellation, complete speculative cleanup and limited-rollback recovery
remain step5, and neighbour/scheduler/telemetry equivalence remains step6.

The required full binary then ran with GGUF fixture variables removed:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='*' --gtest_output=xml:/mm/task/step4/full-final.xml
```

Result: **987 tests/128 suites, 829 passed/0 failed/158 skipped** (121.993s),
`full-final.{log,xml}`. The new model-independent validity test executes here;
the seven new model-dependent cases skip here and have their executed evidence
in the corrected focused and affected selections. No skips are substituted for
execution. The executable remained byte-identical between the final affected
and full runs (`sha256sum -c final-binary.sha256`: OK). Both production files
still match the pre-mutation good source hashes. These runs span
2026-12-19–20 UTC on the same Linux/Vulkan environment described above.

Before committing, staged and unstaged diffs were inspected and
`git diff --check` passed. No mutation is retained in the working tree or index.
Only the safe-error policy, private fault seam, eight regression tests, shared
test accessor and this evidence are included. Step4 ends here; speculative
removal/restore/accept compatibility, the remaining fixtures, integration and
public documentation remain steps5–7.

All step-4 replay patches, compiled-stage source reconstruction, good/old
production source copies, build logs, single/containing-suite logs/XML,
restoration hashes and final validation are in task attachment **4184**,
`step4-evidence.tar.gz`, SHA-256
`c63a4f224e47523b40b47532561f93ad343ef58191aa2fffa4cfaf06d41c32fd`.
Retrieve it with `mm attachment 4184`; same-host artifacts remain in
`$MM_TASK_DIR/step4`. `results.txt` lists every run and its actual failures;
`compiled-tests-first.patch` recreates the four initial model tests on
`1e50aaf`, and `m1.patch`–`m5.patch` replay against this step's final code.
The archive's `final.patch` predates only this attachment-reference paragraph.

## Step 5 — speculative, image, adapter and rollback compatibility

Started on 2026-12-20 from clean `3e99acf16ec284ff7a7e20973381967a77174db0`;
`origin/main` was `df5f025260ba369f6434a3a17f69623b61fdb3ba`.
Read the task context, mastermind skill and CLAUDE.md; no AGENTS.md was present.
The installed linked receipt remains llama-cpp `12977#1`, ABI
`de7abb951633b212c81daa7723e965ecc2677edcdf8c5a2dfd6825d995266357`.
Every build and test in this step uses `mm run --lock gpu --`. Shared-lock
waiting is excluded from the Google Test times below.

### State policy implemented

* Draft suffix removal returns its result and leaves a persistent per-sequence
  invalid flag after a refusal. An empty/below-minimum proposal cannot hide that
  refusal. The engine stops the affected slot before target decoding; both
  target and draft removal results participate in reuse/verification cleanup.
  Batch processing refuses an invalid draft sequence; an opaque catch-up
  failure invalidates all participating draft sequences. A full sequence clear
  can establish a fresh boundary, including a zeroed MTP carry row.
* Verification reports the number of draft tokens actually committed after
  callbacks, rather than the initially verified count. Target/draft suffixes
  are trimmed once at that final boundary; MTP `accept` selects the hidden row
  for that same boundary. Failed cleanup disables record/checkpoint retention.
  Existing verified/accepted usage counters retain their meaning.
* Checkpoint saves check draft-context writes and require MTP's auxiliary row.
  Loads require complete required snapshots, check exact context-load size and
  read back the auxiliary row because upstream's generic setter returns void.
  A failed/missing/malformed restore invalidates the draft sequence; partial
  snapshots cannot repair arbitrary ordinary-KV corruption. Stateless n-gram
  and simple draft-model proposers legitimately have no auxiliary snapshot.
* A shortened MTP retry needs an applicable boundary checkpoint, otherwise full
  prefill; erasing KV alone does not rewind its carry row. Direct reuse of the
  whole confirmed record into a longer prompt keeps the aligned row. A restored
  boundary must equal the saved checkpoint boundary for stateful drafting.
  The existing hybrid `rollbackReaches` check is conservative even within the
  backend's short rollback budget; this step does not broaden that check.
* Complete-image accounting remains in record-cell units, with matching image
  identities and the existing M-RoPE restriction. The producing LoRA metadata,
  cache_prompt:false behavior, lifecycle invalidation and safe/uncertain-error
  policy from earlier steps remain in force. No public cache API or full KV
  copy was added. Completion/status snapshot issue #1068 is unchanged.

### Fixtures, environment and supported paths

Searched with `mm ref search lora`, `mm ref search qwen`,
`mm ref search qwen35`, and `mm ref search draft`. This run explicitly retrieved:

* `qwen-gguf-reasoning-test`: Qwen3-0.6B-Q8_0 and
  qwen2.5-1.5b-instruct-q4_k_m.
* `qwen35-0.8b-vision-test`: Qwen3.5-0.8B-Q8_0 (hybrid, MTP)
  and mmproj-Qwen3.5-0.8B-Q8_0 (real M-RoPE image evaluation).
* `tinygemma3-vision-test`: tinygemma3-Q8_0, mmproj-tinygemma3,
  and test/8_cat.png (ordinary whole-image reuse).
* `stories15m-moe` and `stories15m-moe-shakespeare-lora-restored`:
  stories15M_MOE-Q8_0 and moe_shakespeare15M for real adapter tests.

All replay commands below run after these environment assignments:

```bash
export THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf
export NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf
export DRAFT_TARGET_MODEL_PATH=$THINK_MODEL_PATH
export MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf
export QWEN35_VL_PATH=$MTP_MODEL_PATH
export TINYGEMMA3_PATH=/refs/tinygemma3-vision-test/tinygemma3-Q8_0.gguf
export MOE_MODEL_PATH=/refs/stories15m-moe/stories15M_MOE-Q8_0.gguf
export MOE_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf
```

The draft-model path uses two separately registered/loaded Qwen3 contexts with
identical weights, not a distinct larger target model. This exercises real
proposer inference, removal and catch-up. Distinct-weight compatible draft
pairs, chained/shared-memory MTP architectures and a separate SWA-only model
are not claimed as cancellation-recovery execution evidence. Qwen3.5 supplies
real recurrent/hybrid checkpoint restore/fallback and MTP; tinygemma and
Qwen3.5 supply image boundaries. Existing model-independent progress tests
still run without GGUFs. There is no new benchmark framework or timing limit.

### Test-development findings (not falsification)

The first build found a private `runExclusive` test-helper access error; the
friend helper fixed it before behavioral validation. Initial focused execution
ran 7 tests: 5 passed/2 failed. The cancellation fixture initially used `run()`,
which replaces `onFinish`, so its completion assertion did not execute; the
initial green MTP hidden-row test is therefore not evidence. The vision fixture
also attempted duplicate model registration, and a repeated-token n-gram
prompt produced no proposals. Fixed the async fixtures with bounded submit/
future completion, explicit registration cleanup, a real code-edit prompt and
continuation retry. Corrected focused run: **7 passed/0 failed/0 skipped**, 20.251 s.

The first cleanup mutation (`m1a`) compiled but the single test stayed green:
the leftover real draft suffix extended through position 66; a later catch-up
failed because it tried to start at position 64, producing the same broad
GenerationError/empty-record result. No containing suite was run for this
unsuccessful falsification attempt. Source was byte-restored and all good-source
hashes checked. Strengthened the test to require the cleanup-specific error and
zero target calls after removal refusal. The successful replay below uses
those stronger assertions. This is why broad error/empty-record assertions
alone are insufficient.

The initial all-fixture affected selection ran **82 tests: 79 passed/1 failed/
2 skipped**, 153.373 s. The sole failure is an existing CPU allocation assertion
before speculation is enabled: `ADraftLoadPreservesTheTargetsDeviceAllocations`
expects modelMb>0, actual 0 at its first specTypes=none/n_gpu_layers=0 load.
Filed separate issue **#1116**, with portable evidence reference
`r33681-task-step5-allocation-existing-failure.log`. No allocation code/test was
changed. The two skips are opt-in throughput/speed benchmarks. This same
baseline failure is identified explicitly in mutation-suite collateral below.

### Per-test assertion falsification

Apply exactly one archived `mN.patch` to this step's final source, then build
with `mm run --lock gpu -- ./build.sh`. The environment above applies to every
single-test and containing-suite command. Each mutation compiled, each named
test assertion-failed, and each containing suite ran before byte-for-byte
restoration. The archive includes the patches, complete stdout logs and XML,
source copies and restoration hashes. No new test needs a non-falsifiable
exemption.

```text
test:        LlamaSpeculativeTest.FailedDraftCleanupDisablesReuseEvenBelowMinimum
break:       src/arbiterAI/llamaSpeculative.cpp:323: failed removal: m_valid.at(seq)=false -> true
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSpeculativeTest.FailedDraftCleanupDisablesReuseEvenBelowMinimum'
failed with: targetCallsAfterDrafting expected 0, actual 1; errorDetail expected "the draft context failed to remove an unverified suffix", actual "the draft model failed to decode the batch (at position 64)". Both minimum 0 and 100 fail those assertions.
also failed: LlamaSpeculativeTest.ADraftLoadPreservesTheTargetsDeviceAllocations
```

Single: **0 passed/1 failed/0 skipped, 2.728 s**. Containing command:
`mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSpeculativeTest.*'`:
**15 passed/2 failed/1 skipped, 70.875 s**. Replay: `m1.patch`; restoration:
`m1-restored.sha256`.

The allocation failure is baseline issue #1116, also present without this mutation.

```text
test:        LlamaSpeculativeTest.MtpEarlyStopKeepsTheCommittedBoundaryHiddenState
break:       src/arbiterAI/slotEngine.cpp:1129: accept(slot.id, committed) -> accept(slot.id, kept)
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSpeculativeTest.MtpEarlyStopKeepsTheCommittedBoundaryHiddenState'
failed with: the saved 4096-byte MTP row must equal the actual target row at the callback-kept boundary. Expected first bytes 96,249,197,61; actual 220,243,30,62. The callback-count and stop-inside-accepted-block assertions execute.
also failed: LlamaSpeculativeTest.ADraftLoadPreservesTheTargetsDeviceAllocations
```

Single: **0 passed/1 failed/0 skipped, 1.545 s**. Containing command:
`mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSpeculativeTest.*'`:
**15 passed/2 failed/1 skipped, 72.415 s**. Replay: `m2.patch`; restoration:
`m2-restored.sha256`.

The allocation failure is baseline issue #1116, also present without this mutation.

```text
test:        LlamaSpeculativeTest.CheckpointRestoreRejectsMissingOrMalformedAuxiliaryState
break:       src/arbiterAI/llamaSpeculative.cpp:380: before restore validation, return true only for MTP with an empty required context or drafter snapshot
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSpeculativeTest.CheckpointRestoreRejectsMissingOrMalformedAuxiliaryState'
failed with: for missing context and missing drafter snapshots, loadState expected false/actual true, valid expected false/actual true, and saveState after the failed restore expected false/actual true. Malformed-row and cold-clear assertions still execute.
also failed: LlamaSpeculativeTest.ADraftLoadPreservesTheTargetsDeviceAllocations
```

Single: **0 passed/1 failed/0 skipped, 1.63 s**. Containing command:
`mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSpeculativeTest.*'`:
**15 passed/2 failed/1 skipped, 70.222 s**. Replay: `m3.patch`; restoration:
`m3-restored.sha256`.

The allocation failure is baseline issue #1116, also present without this mutation.

```text
test:        LlamaSpeculativeTest.CancelledSpeculationRetainsOnlyCommittedTokens
break:       src/arbiterAI/slotEngine.cpp:1186: remove only result==ErrorCode::Cancelled from the finish retention predicate
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSpeculativeTest.CancelledSpeculationRetainsOnlyCommittedTokens'
failed with: onFinish and post-completion records expected the nonempty prompt plus committed output prefix, actual {}; retry.cachedCells expected >0, actual 0, for ngram_cache, real self-draft and MTP. Cancelled and exactly-once completion still pass. Normal retained/cached boundaries were 159/139/145 cells.
also failed: LlamaSpeculativeTest.ADraftLoadPreservesTheTargetsDeviceAllocations
```

Single: **0 passed/1 failed/0 skipped, 4.226 s**. Containing command:
`mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSpeculativeTest.*'`:
**15 passed/2 failed/1 skipped, 65.709 s**. Replay: `m4.patch`; restoration:
`m4-restored.sha256`.

The allocation failure is baseline issue #1116, also present without this mutation.

```text
test:        LlamaCheckpointTest.CancelledPrefillRestoresAnEarlierCheckpointOrPrefillsAgain
break:       src/arbiterAI/slotEngine.cpp:446: reused=restoreCheckpoint(slot, reused) -> reused=0
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaCheckpointTest.CancelledPrefillRestoresAnEarlierCheckpointOrPrefillsAgain'
failed with: with checkpoints enabled, retry.cachedCells expected 64, actual 0; the restore-log assertion expects a checkpoint message, actual absent. Both MTP/nonspeculative and shared 80/95-of-96 cases fail. Disabled-checkpoint fallback cases still pass.
also failed: LlamaCheckpointTest.AFollowUpTurnResumesFromACheckpoint
```

Single: **0 passed/1 failed/0 skipped, 11.069 s**. Containing command:
`mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaCheckpointTest.*'`:
**1 passed/2 failed/0 skipped, 18.158 s**. Replay: `m5.patch`; restoration:
`m5-restored.sha256`.

```text
test:        LlamaVisionTest.CancellationRetainsCompleteImagesAndRespectsMRope
break:       src/arbiterAI/slotEngine.cpp:586: before image confirmation, attemptedPromptCells=newPast-slot.nPast instead of the image n_tokens
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaVisionTest.CancellationRetainsCompleteImagesAndRespectsMRope'
failed with: M-RoPE progress.position must differ from confirmed record cells: actual 23 vs 23 (not the mistakenly reported 17 vs 17 in the first task note). The completed retry record also differs from the full prompt record. Tinygemma ordinary-image cases pass.
also failed: none
```

Single: **0 passed/1 failed/0 skipped, 2.209 s**. Containing command:
`mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaVisionTest.*'`:
**15 passed/1 failed/0 skipped, 14.129 s**. Replay: `m6.patch`; restoration:
`m6-restored.sha256`.

```text
test:        LlamaLoraTest.CancelledRecordsKeepTheirProducingAdapterSet
break:       src/arbiterAI/slotEngine.cpp:1200: recordLora=record.empty()?LoraSet():job.lora -> recordLora=LoraSet()
command:     mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaLoraTest.CancelledRecordsKeepTheirProducingAdapterSet'
failed with: same-producing-set retry.cachedCells expected 32, actual 0; different-set retry.cachedCells expected 0, actual 32. The mutation loses legitimate reuse and wrongly allows reuse of cells from another producing adapter set.
also failed: LlamaLoraTest.CachePromptDoesNotReuseCellsAnotherAdapterSetMade
```

Single: **0 passed/1 failed/0 skipped, 0.385 s**. Containing command:
`mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaLoraTest.*'`:
**11 passed/2 failed/0 skipped, 11.843 s**. Replay: `m7.patch`; restoration:
`m7-restored.sha256`.


### Restored validation and observed compatibility reuse

Execution environment: x86_64 Linux 6.19.14-061914-generic, Ubuntu GCC 13.3.0,
Debug build, Vulkan AMD Radeon 8060S / RADV GFX1151. The archive contains the
complete environment and linked dependency receipt. All mutation files were
restored byte-for-byte; `good-source.sha256` verifies the seven source/header
files, and `final-binary.sha256` identifies the restored executable used for
all final runs. The final locked `./build.sh` passed.

The final focused selection contains the seven selectable tests named above:
**7 passed/0 failed/0 skipped**, 21.397 s. Its exact selection and command are
in `final-validation.py` and `focused-final.log`.

The final affected command, with every fixture environment variable above set:

```bash
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SlotKvProgressTest.*:LlamaSlotEngineTest.*:LlamaParallelSlotsTest.*:LlamaLoraTest.*:LlamaSpeculativeTest.*:LlamaCheckpointTest.*:LlamaVisionTest.*:MultimodalReuse.*'
```

Result: **79 passed/1 failed/2 skipped** of 82, 147.480 s. The sole failure is
unchanged allocation-reporting issue #1116, described above; the two skips are
`LlamaParallelSlotsTest.AggregateThroughputOnOneAndFourSlots` and
`LlamaSpeculativeTest.BenchGenerationSpeedWithAndWithoutSpeculation`. All seven
new tests execute and pass with real fixtures. The initial and final affected
runs agree on pass/fail/skip counts.

The focused restored logs and assertions show these prompt-work counts. The
processed column is total prompt-record cells minus reported cached cells;
it does not substitute model positions for image record-cell counts.

| Path after cancellation | Confirmed/retained cells | Retry total | Cached | Prompt cells processed on retry |
| --- | ---: | ---: | ---: | ---: |
| ngram_cache continuation | 159 | 160 | 159 | 1 |
| real self-draft continuation | 139 | 140 | 139 | 1 |
| MTP continuation | 145 | 146 | 145 | 1 |
| same producing LoRA set | 32 | 96 | 32 | 64 |
| different LoRA set | 32 | 96 | 0 | 96 |
| hybrid/MTP, earlier checkpoint enabled | 96 | 160 | 64 | 96 |
| hybrid/MTP, no checkpoint | 96 | 160 | 0 | 160 |
| ordinary image, cancelled before image | 5 | 318 | 5 | 313 |
| ordinary image, cancelled after whole image | 277 | 318 | 277 | 41 |
| M-RoPE image, cancelled before image | 4 | 72 | 4 | 68 |
| M-RoPE image, cancelled after whole image | complete image boundary | 72 | 0 | 72 |

Checkpoint tests diverge at 80 or 95 cells of the 96-cell retained record,
restoring the applicable 64-cell checkpoint in both MTP and nonspeculative
hybrid configurations. The ordinary-image retained prefix includes exactly
zero/one complete matching image. M-RoPE after-image reuse conservatively
falls back to full prefill. Assertions compare the full retained record and
prompt metadata, independently of the abort log's model-position cursor.
These are compatibility/reuse observations, not a speed claim. The controlled
long-prompt cancellation/retry versus cold-output comparison, scheduler
isolation and telemetry integration remain step 6.


The required full binary ran on the same restored executable, with only this
step's eight fixture environment variables unset (normal model-independent
configuration):

```bash
unset THINK_MODEL_PATH NOTHINK_MODEL_PATH DRAFT_TARGET_MODEL_PATH MTP_MODEL_PATH
unset QWEN35_VL_PATH TINYGEMMA3_PATH MOE_MODEL_PATH MOE_LORA_PATH
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests
```

Result: **829 passed/0 failed/165 skipped** of 994, 122.721 s. Optional-model
skips in that full run are not counted as model execution evidence; the
all-fixture affected run above supplies that evidence, including its explicit
baseline failure. Source and executable hashes matched after every final test
run. `git diff --check`, unstaged source/test review and staged diff review
precede the step commit. All seven new tests have individual assertion-level
falsification and measured containing-suite collateral; none is exempted.


Portable evidence: task attachment **4190**, `step5-evidence.tar.gz`, SHA-256
`dc5471c94a60a78812efa8bb3bc30bbba82a6e898c4b72941f80e34f982dffce`.
It contains every successful mutation's replay patch, build/single/suite logs
and XML, byte-restoration hashes, initial development attempts, final build/
focused/affected/full results, fixtures/environment, source copies and the
final source diff. The archived diff omits only this self-referential archive
paragraph. `/mm/task/step5` is the local retained artifact directory; the
attachment is the portable copy for another host.

## Step 6 — isolation, observable reuse and deterministic cold controls

The first section records interrupted run33733. Its pending status is historical;
the completion run and its final replay/validation results follow below.

This run starts from clean `f71c675f156e5cb89dd34607f0aafb1ba5bffbac`;
`origin/main` is `df5f025260ba369f6434a3a17f69623b61fdb3ba`. The installed
llama receipt remains `12977#1` with ABI
`de7abb951633b212c81daa7723e965ecc2677edcdf8c5a2dfd6825d995266357`.
Environment remains Linux 6.19.14, x86_64, Ubuntu GCC 13.3.0, Debug and the
Vulkan AMD Radeon 8060S. All builds and test executions take
`mm run --lock gpu --`; shared-host lock waits are not bypassed.

Searched and retrieved `qwen-gguf-reasoning-test` again through `mm ref
search/get`. `/mm/task/step6/env.sh` sets exactly:

```bash
export THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf
export NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf
```

Three proposed integration tests in the saved patch extend
`LlamaParallelSlotsTest` in the existing `arbiterai_tests` target. They are
not committed while their required falsification is incomplete. The first
holds a running library `SlotJob` at its
third sampled token, checks that a scheduler request is actually in the
engine queue, cancels it, and compares the occupied slot and warm idle
slot's records before and after queued completion. A second gate keeps the
running request at the same boundary during those comparisons. This uses
condition variables with bounded waits, not sleeps or the scheduler's
potentially earlier `WaitingAccelerator` stage as proof of queue admission.
The only additional test access reads the private queue under its mutex.

The neighbour test submits two real library jobs on the same engine, while
another slot keeps an idle record. Both cancellation and context-full
completion read the affected record from `onFinish`, assert the neighbour
is still live, then check the neighbour's complete independent record.
It checks the sampled-but-undecoded last token is absent, exactly one
affected completion occurs, error detail is unchanged, the idle record
survives, and a matching retry reuses the affected slot. The test waits
only for the normal eventual idle status snapshot before comparing idle
status counts with records; it makes no change to #1068.

The scheduler retry test cancels at deterministic real backend boundaries,
with 32-cell batches and 16-cell microbatches. Its existing backend seam
returns success and counts actual attempted prompt contributions from
successful calls; it does not simulate an error or substitute model
positions for record-cell counts. Cancellation is requested through
`InferenceScheduler::cancel`. Both retry and cold controls submit the same
1,041-cell prompt with temperature 0, reasoning budget 0, `ignore_eos`,
and a 16-token limit. Only `cache_prompt` changes. It compares complete raw
output and completion counts, and compares the cold synchronous library
provider's parsed text too. Existing reuse logs, scheduler completion
logs, `InferenceJob::cachedPromptTokens` and inference-history telemetry
must agree. Cold job and telemetry report zero cached cells; interrupted
jobs have exactly one cancelled telemetry entry.

Integration audit: `InferenceScheduler::handOff` installs the cancellation
check and hands the existing `LlamaGeneration` to the same engine used by
the synchronous provider. Its actual finalizer is named `completeHanded`
in this revision; it copies `generation.cachedCells` into job statistics
and both success/cancellation telemetry. Server disconnect paths already
call `InferenceScheduler::cancel` (`routes.cpp:2029,2085,2269` at this
revision). No endpoint or production-code changes are needed for this
step. The test-only queue reader adds no public cache API.

Initial focused execution passed all three tests. One initial test-build
error referenced a nonexistent per-request `reasoning_budget` member;
the fixture now uses existing `RuntimeOptions::reasoningBudget`. This
compile error is development history, never falsification evidence.
The tightened baseline (two slots for occupied/warm-idle queue isolation,
plus cold telemetry assertions) also passed **3/0/0**, 6.567 s.

### Measured reuse and output controls

These observations are from `focused-baseline.log/.xml`, not a benchmark or
an unexecuted test:

| Cancellation | Retained record cells | Retry prompt cells | Cached | Actual retry prompt contributions | Cold prompt contributions |
| --- | ---: | ---: | ---: | ---: | ---: |
| Prefill | 96 | 1,041 | 96 | 945 | 1,041 |
| Generation | 1,045 | 1,041 | 1,040 | 1 | 1,041 |

The generation record contains 1,041 prompt cells and four committed
generated tokens; the fifth sampled token is pending and absent. The
repeat request rolls back those generated cells and decodes the final
prompt cell for fresh logits. Both scheduler retries produce the same
16-token raw text as their cold scheduler controls:
`The lighthouse keeper watches the sea, and the lighthouse keeper watches the sea`.
The corresponding cold synchronous library responses match the parsed
text too. Assertions check successful and cancelled telemetry entries,
positive cached counts on retries versus zero in cold job/telemetry
controls, actual prompt-contribution counts, and existing reuse/completion
logs. No timing threshold is used.

### Falsification state at the lock interruption

**m1 — observed single-test assertion failure; containing suite unexecuted**

```text
test: LlamaParallelSlotsTest.QueuedCancellationPreservesOccupiedAndIdleRecords
break: src/arbiterAI/slotEngine.cpp:265
old: if((*it)->shouldAbort&&(*it)->shouldAbort())
new: if((*it)->shouldAbort&&(*it)->shouldAbort()&&false)
command: source /mm/task/step6/env.sh
         mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaParallelSlotsTest.QueuedCancellationPreservesOccupiedAndIdleRecords
failed with: queued->promptTokens expected 0, actual 24; warm idle record expected 32 copies of token14990, actual empty (both the comparison immediately after queued completion and the final idle-record assertion).
single: 0 passed/1 failed/0 skipped, 0.850 s. Setup, gate admission and actual queue-admission assertions pass.
also failed: NOT MEASURED. The containing LlamaParallelSlotsTest.* command never acquired its GPU lease and never executed. Do not treat this as "none".
```

The mutation builds successfully. `m1.patch`, build/single logs and single
XML preserve the replay. Source was restored byte-for-byte, including all
five entries of `m1-restored.sha256`. This proposed test remains outside the
commit until its containing-suite collateral has been measured.

The other two proposed tests have only their green baseline execution.
Their falsification is **pending**, with no claimed exemption:

```text
test: LlamaParallelSlotsTest.CancelledSchedulerRetriesMatchColdOutputAndReportAvoidedPrefill
baseline: passed in focused-baseline (3/0/0 total)
planned break, NOT EXECUTED: src/arbiterAI/inferenceScheduler.cpp:679
    job->cachedPromptTokens=generation.cachedCells; -> job->cachedPromptTokens=0;
planned single command, NOT EXECUTED:
    mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaParallelSlotsTest.CancelledSchedulerRetriesMatchColdOutputAndReportAvoidedPrefill
failed with: no observation yet
also failed: not measured
disposition: saved in the uncommitted test patch; do not keep before falsification

test: LlamaParallelSlotsTest.CancellationAndContextFullRetainRecordsWhileANeighbourCompletes
baseline: passed in focused-baseline (3/0/0 total)
planned break, NOT EXECUTED: src/arbiterAI/slotEngine.cpp:1186
    omit only ||result==ErrorCode::GenerationError from the retain predicate
planned single command, NOT EXECUTED:
    mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaParallelSlotsTest.CancellationAndContextFullRetainRecordsWhileANeighbourCompletes
failed with: no observation yet
also failed: not measured
disposition: saved in the uncommitted test patch; do not keep before falsification
```

Both planned commands source `env.sh` first and require the same containing
suite afterward. `remaining-mutations.py` prepares those exact compiling
mutations, checks that the intended assertion actually fails in single/
suite XML, and restores source bytes in `finally`; it has not been run.

### Hardware wait and continuation

The m1 build waited 173 seconds for the GPU and then passed. The single
test subsequently ran and failed as intended. Its containing-suite request
then waited from **01:53:54 to 02:02:17 UTC** (about 503 seconds) without
acquiring the GPU. On repeated status snapshots, task1102 review run33741
held command lease `ba5befa0fdbc` from 01:53:36, while a request from that
same run waited from 01:56:09 with reason `gpu: held by your own run`.
Whether those are nested or independent processes is unknown here.
`lock_status` reports `worker: {}`, so version/release are unavailable.
The possible self-wait was filed as **master-mind issue #1118** with
portable evidence reference `r33733-task-step6-lock-wait-status.json`.
No other run's lease was revoked and no GPU lock was bypassed.

After the bounded wait, this agent explicitly sent SIGTERM to its own
pending `mm run` process (pid886, sender pid969). The resulting
`m1-suite.err` identifies that cancellation. Exit143 is a cancelled lock
wait, **not a test execution or test failure**. The suite produced no XML.

The implementation work is saved in
`$MM_TASK_DIR/step6/integration-tests-in-progress.patch` with exact copies
of the two modified test files. All test-file changes were then removed
from the worktree by restoring their exact HEAD bytes; all production
source mutations were also restored. Only this evidence document is
committed in this interrupted run. **Step 6 remains open.** No final
affected/full validation or restored rebuild is claimed for this run.
The current ignored test executable is the m1 mutation-built binary;
**rebuild before using it**.

Continuation: retrieve the fixture again, apply the saved integration-test
patch, finish m1's build/containing-suite run and restore it, then perform
the two pending single/containing-suite falsifications. Consider tightening
the neighbour callback to assert positive sampled progress at affected
completion, as well as its current not-finished assertion and final full
record comparison. Any further test changes require their own observed
falsification and refreshed good-source hashes. Finish with a restored
`./build.sh`, focused real-model integration tests, affected suites and the
full binary, inspect both diffs, then commit tests and tick step6. Public
contract documentation and stage completion still belong to step7.

Portable continuation evidence: attachment **4195**,
`step6-pending-evidence.tar.gz`, SHA-256
`c5880df4393264e1a5ae3586e2acd48c7a7217d648c0aa4fda3cff088c3d20e3`.
It includes the saved integration-test patch and exact test-file copies,
green baseline/build logs and XML, m1's compiling patch/build/single
failure, the cancelled suite-wait log, source-restoration hashes, pending
mutation runner, environment, lock snapshot and this document's diff.
The archived diff omits only this self-referential archive paragraph.

### Step 6 completion run33860

Resumed from clean `1f487203dbe6f0f465dca5724179cf2c90a288db` on the same
branch; `origin/main` remains `df5f025260ba369f6434a3a17f69623b61fdb3ba`.
Re-read mastermind and `CLAUDE.md`, and searched/retrieved the same
`qwen-gguf-reasoning-test` reference. The installed llama receipt, compiler,
Debug configuration and Vulkan device are unchanged from the environment
above. All build/test commands below hold their own `gpu` lease.

Restored the saved three tests, and tightened the neighbour completion
callback to require `0 < neighbourTokens.size() < 64`. Its final independent
record contains all 64 generated tokens. The other new helper only reads
the engine queue under `m_mutex`; there are no production changes in this
step. The scheduler/library/disconnect integration audit above still applies.
The normal eventual idle-status check remains separate from completion;
#1068 is unchanged.

Each compiling mutation below was applied separately, built with
`mm run --lock gpu -- ./build.sh`, run singly and with the full containing
suite, then restored from its exact pre-mutation bytes. Each command sources
the two-model `env.sh` above. Replay scripts, patches, stdout/stderr and
Google Test XML are saved in `/mm/task/step6`.

```text
test: LlamaParallelSlotsTest.QueuedCancellationPreservesOccupiedAndIdleRecords
break: src/arbiterAI/slotEngine.cpp:265
    if((*it)->shouldAbort&&(*it)->shouldAbort())
    -> if((*it)->shouldAbort&&(*it)->shouldAbort()&&false)
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaParallelSlotsTest.QueuedCancellationPreservesOccupiedAndIdleRecords
failed with: queued->promptTokens expected0 actual24; warm idle record expected32 copies of14990, actualempty immediately after queued completion and at final check.
single: 0passed/1failed/0skipped, 0.839s.
also failed: none, measured by LlamaParallelSlotsTest.*: 11passed/1failed/2skipped of14, 20.217s.
```

Unlike run33733's cancelled lock wait, the replay containing suite actually
executed and produced XML. Its only failure is the selected test's assertions.
Queue admission and both bounded gate checks pass. `m1-replay-restored.sha256`
verifies all five source/test files after exact restoration.

```text
test: LlamaParallelSlotsTest.CancellationAndContextFullRetainRecordsWhileANeighbourCompletes
break: src/arbiterAI/slotEngine.cpp:1186
    ...||result==ErrorCode::GenerationError) -> ...||false)
    Only safe GenerationError retention is disabled.
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaParallelSlotsTest.CancellationAndContextFullRetainRecordsWhileANeighbourCompletes
failed with: context-full atFinish and post-completion records expected512cells(508prompt+4committed), actualempty; retry.cachedCells expected507 actual0.
single: 0passed/1failed/0skipped, 2.506s.
also failed: none, measured by LlamaParallelSlotsTest.*: 11passed/1failed/2skipped of14, 20.618s.
```

The cancellation half, pending-token exclusion, exact context-full error,
exactly-once completion, warm idle record and positive live-neighbour
progress assertions still pass under this mutation. `m2-restored.sha256`
verifies exact restoration of all five source/test files.

```text
test: LlamaParallelSlotsTest.CancelledSchedulerRetriesMatchColdOutputAndReportAvoidedPrefill
break: src/arbiterAI/inferenceScheduler.cpp:679
    job->cachedPromptTokens=generation.cachedCells;
    -> job->cachedPromptTokens=0;
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter=LlamaParallelSlotsTest.CancelledSchedulerRetriesMatchColdOutputAndReportAvoidedPrefill
failed with: retry->cachedPromptTokens and stats.cachedPromptTokens expected96(prefill) and1040(generation), actual0; expected cached completion-log substrings absent.
single: 0passed/1failed/0skipped, 3.629s.
also failed: none, measured by LlamaParallelSlotsTest.*: 11passed/1failed/2skipped of14, 20.344s.
```

Output equivalence, cold-zero-cache assertions, actual processed prompt
contributions and cancellation checks still pass with m3. All five
source/test entries in `m3-restored.sha256` verify byte-for-byte restoration.
All three tests now have observed assertion-level falsification and measured
containing-suite collateral. None needs an exemption. In each containing
suite the two skips are the unchanged
`ALongPromptTakesTurnsWithAGeneratingSlot` (requires `MTP_MODEL_PATH`, exercised
in step5) and opt-in `AggregateThroughputOnOneAndFourSlots`. Skips do not
count as execution evidence.

### Restored step 6 validation

The final locked `./build.sh` passed. `final-binary.sha256` identifies the
restored executable:
`a655eebe9e8533ea6b5a78df3947ffdf6f6293e0ddc37fa944896ad9ef9cf0e4`.
`final-validation.py` checks all five source/test hashes and the executable
hash after every final test selection. The mutation guards and production
sources match the pre-mutation copies byte-for-byte.

The focused command selects the three test names in the falsification
blocks, joined with `:`:

```bash
source /mm/task/step6/env.sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaParallelSlotsTest.QueuedCancellationPreservesOccupiedAndIdleRecords:LlamaParallelSlotsTest.CancelledSchedulerRetriesMatchColdOutputAndReportAvoidedPrefill:LlamaParallelSlotsTest.CancellationAndContextFullRetainRecordsWhileANeighbourCompletes'
```

Result: **3 passed/0 failed/0 skipped**, 6.567s. All three execute with real
GGUFs. `focused-final.log/.xml` confirms:

| Cancellation | Retained record | Prompt | Cached on retry | Actual prompt contributions on retry | Cold prompt contributions |
| --- | ---: | ---: | ---: | ---: | ---: |
| Prefill | 96 | 1,041 | 96 | 945 | 1,041 |
| Generation | 1,045 | 1,041 | 1,040 | 1 | 1,041 |

Both greedy 16-token retries match the complete cold raw output:
`The lighthouse keeper watches the sea, and the lighthouse keeper watches the sea`.
Cold synchronous-library parsed text also matches. The generation
cancellation retains four committed generated tokens and excludes the fifth,
sampled pending token. Repeating the prompt reuses 1,040 of its 1,041 cells,
decoding the last cell for fresh logits. Counts come from successful real
backend calls and independent scheduler/telemetry/log assertions. Cold job
and telemetry cached counts are zero. No timing threshold or new benchmark
framework is involved.

Affected command, with the same two-model environment:

```bash
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SlotKvProgressTest.*:LlamaSlotEngineTest.*:LlamaParallelSlotsTest.*:TokenChannelTest.*:InferenceJobTest.*:InferenceSchedulerTest.*:InferenceSchedulerShutdownTest.*'
```

Result: **49 passed/0 failed/2 skipped** of51 in7suites, 42.774s. All new
tests execute again. The only skips are the two unchanged containing-suite
skips named above. Existing model-independent accounting, token-channel and
scheduler completion/cancellation/shutdown tests all pass. This step reruns
the Qwen integration paths; adapter, image, hybrid and auxiliary MTP
recovery/fallback execution remains the real-fixture evidence recorded in
step5, rather than being inferred from skips here.

Required full binary, using the standard model-independent configuration:

```bash
unset THINK_MODEL_PATH NOTHINK_MODEL_PATH DRAFT_TARGET_MODEL_PATH MTP_MODEL_PATH
unset QWEN35_VL_PATH TINYGEMMA3_PATH MOE_MODEL_PATH MOE_LORA_PATH
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests
```

Result: **829 passed/0 failed/168 skipped** of997 in128suites, 118.604s.
Optional-model skips include the three new tests, whose actual execution is
the focused/affected evidence above. There are no unexpected failures.
`full-final-source.sha256` and `full-final-binary.sha256` verify source and
executable bytes after the full run. This run needed only ordinary bounded
hardware waits (the final full command acquired its lease after44s); the
previous interruption was not repeated.

All step6 changes are the three integration tests, bounded test helpers and
this evidence. Unstaged and staged diffs were read, `git diff --check` and
`git diff --cached --check` pass, and production-source diffs are empty.
Step6 is complete with the test commit; public developer/server contract
documentation and the final stage review handoff remain step7.

Portable completion evidence: attachment **4198**, `step6-evidence.tar.gz`,
SHA-256 `9d6ee4bf95a40ebd8f560a400460e32a6c141756564872e49f2db788cd48f41d`.
It contains all three compiling mutation patches, individual/containing-suite
logs and XML, restoration hashes, the exact final test sources and patch,
fixture/environment details, final build/focused/affected/full results,
executable hashes and replay scripts. The archived evidence document and
diff omit only this self-referential archive paragraph.

## Step 7 — contract and final review index

Documentation run33864 starts from clean
`4e5aad0d15a48b49b6eb6e566aa15a446c858e72`, with `origin/main` still
`df5f025260ba369f6434a3a17f69623b61fdb3ba`. Read the active mastermind
skill, task context and CLAUDE.md; there is no AGENTS.md. This step changes
only documentation. The developer slot-engine description and server
`cache_prompt`, slot-status and parallel-slot descriptions now specify
confirmed-prefix retention, safe versus uncertain failures, compatibility,
publication order and lifecycle limits.

### Acceptance-to-evidence index

The test names below are selectable with
`./build/linux_x64_debug/arbiterai_tests --gtest_filter='<name>'`, under
`mm run --lock gpu --` with the fixture assignments in step 5. Each new or
changed test indexed here has its own assertion-level falsification block
earlier in this document; this table does not replace those replay recipes.

| Acceptance criterion | Primary executed tests | Evidence |
| --- | --- | --- |
| 1. Generation cancellation, committed output, pending exclusion and retry | `LlamaSlotEngineTest.CancelledGenerationPublishesCommittedTokensBeforeCompletion`; `LlamaSlotEngineTest.ConfirmedGenerationExcludesSampledPendingToken` | Steps 2–3: record checked in `onFinish` and afterwards; pending-token mutation fails; continuation reports cached cells. |
| 2. Prefill cancellation, actual reused boundary, zero progress, fresh logits | `LlamaSlotEngineTest.CancelledPrefillRetainsConfirmedPrefixIncludingReuse`; `LlamaSlotEngineTest.ConfirmedPrefillIncludesReusedAndCompletedBatches`; `SlotKvProgressTest.*` | Steps 2–3: cold/reused boundaries, no-progress empty record, completed-batch accounting and identical retry leaving one fresh cell. |
| 3. Safe and uncertain errors, partial mutation, original error and exactly-once completion | `LlamaSlotEngineTest.SafeTargetFailuresRetainOnlyConfirmedPrefill`; `SafeGenerationFailureExcludesAttemptedPendingToken`; `ContextFullRetainsCommittedPrefix`; `UncertainTargetFailureInvalidatesPartiallyMutatedSequence` (all in `LlamaSlotEngineTest`) | Step 4: safe -1/1 results and real 16-of-32-cell partial target work; abort/fatal/unknown results invalidate. Draft and image failure tests below exercise opaque helpers, including partially mutating image work. |
| 4. Speculative, image and limited-rollback compatibility | `LlamaSpeculativeTest.CancelledSpeculationRetainsOnlyCommittedTokens`; `FailedDraftCleanupDisablesReuseEvenBelowMinimum`; `MtpEarlyStopKeepsTheCommittedBoundaryHiddenState`; `CheckpointRestoreRejectsMissingOrMalformedAuxiliaryState` (all in `LlamaSpeculativeTest`); `LlamaVisionTest.CancellationRetainsCompleteImagesAndRespectsMRope`; `LlamaCheckpointTest.CancelledPrefillRestoresAnEarlierCheckpointOrPrefillsAgain` | Step 5: n-gram, real separate draft context and MTP; whole-image versus M-RoPE rules; actual hybrid checkpoint restore to 64 of 96 retained cells or zero-cache fallback. |
| 5. Producing LoRA, cache bypass and independent slots | `LlamaLoraTest.CancelledRecordsKeepTheirProducingAdapterSet`; `LlamaParallelSlotsTest.QueuedCancellationPreservesOccupiedAndIdleRecords`; `LlamaParallelSlotsTest.CancellationAndContextFullRetainRecordsWhileANeighbourCompletes` | Steps 3, 5–6: same/different adapter cached counts 32/0, `cache_prompt:false` cold controls, occupied/warm-idle records unchanged, positive neighbour progress and exact final neighbour record. |
| 6. Publication before completion, eventual idle status, statistics/logs/telemetry | `LlamaSlotEngineTest.CancelledGenerationPublishesCommittedTokensBeforeCompletion`; `LlamaParallelSlotsTest.TheLoadedModelShowsItsSlots`; `LlamaParallelSlotsTest.CancelledSchedulerRetriesMatchColdOutputAndReportAvoidedPrefill` | Steps 3 and 6: record metadata read from callback; bounded wait only for status publication; actual cached/processed contributions match existing reuse/completion logs and telemetry. #1068 remains unchanged. |
| 7. Records bound to surviving context | `LlamaSlotEngineTest.StoppedAndUnloadedEnginesCannotExposeDetachedRecords`; `StopInvalidatesIdleRecordsBeforeRunningCompletion`; `EmbeddingOverwriteInvalidatesRetainedRecords` (all in `LlamaSlotEngineTest`); existing `LlamaParallelSlotsTest.AReloadedModelStartsFromEmptySlots` | Step 3 and integration audit: explicit stop/unload with retained engine references, idle-neighbour invalidation, fresh engine with zero reuse, embedding invalidation. Backend reset uses the audited stop path; process/worker restart limits below are not claimed as separate executed restart tests. |
| 8. Deterministic reused versus cold control and avoided prefill | `LlamaParallelSlotsTest.CancelledSchedulerRetriesMatchColdOutputAndReportAvoidedPrefill` | Step 6: real scheduler cancellation during prefill/generation, repeated 1041-cell controls, equal raw greedy output and synchronous library parsed text; cold cached count zero. |

The failure tests also include
`LlamaSpeculativeTest.SafeTargetFailureAfterDraftingDisablesReuse`,
`LlamaSpeculativeTest.OpaqueDraftFailureInvalidatesConfirmedPrefix`, and
`LlamaVisionTest.OpaqueImageFailureInvalidatesConfirmedPrefixAndCheckpoints`.
Their individual step 4 mutation recipes ensure that target success or a
normally safe target result alone cannot certify an inconsistent auxiliary
state.

### Falsification inventory and scope review

Compared the complete task diff against the actual implementation baseline
`9f9ee317e86aead135a76445172e53765a77962f`. There are **27 new tests**:
25 in `llamaProviderTests.cpp` and two in `llamaVisionTests.cpp`. Every new
selectable name appears in an individual `test:` falsification block above.
The changed existing
`LlamaParallelSlotsTest.TheLoadedModelShowsItsSlots` has its own step 3
mutation recipe and measured containing-suite failures. Other existing
test bodies are unchanged. New helpers provide bounded completion and
step-boundary synchronization for the new tests.

Steps 1–6 record actual single-test failures, containing-suite collateral,
original/mutated values, exact patches and byte-restoration checks. No
falsification mutation is included in the final source. Step 7 adds no tests
or executable changes and therefore adds no new falsification recipes.
The final source hashes cover engine/speculative headers and sources,
scheduler, both test translation units and the internal test-access helper.
They are checked after each final validation selection.

The production changes stay inside the existing slot engine and internal
speculative wrapper. They add confirmed/attempted accounting, checked
auxiliary validity and completion/lifecycle publication; they add no full KV
copy, public cache API, endpoint or benchmark framework. The scheduler,
provider and disconnect paths were audited and exercised through existing
interfaces. Cache proposals #1091/#1092/#1094/#1095/#1096, cancellation
latency and completion/status snapshot race #1068 remain outside this task.

### Supported execution and remaining limits

Step 7 searches and retrieves the same five existing references listed in
step 5, via `mm ref search qwen`, `mm ref search tinygemma`,
`mm ref search stories15m`, then `mm ref get <name>` for each. Exact paths
and environment assignments are unchanged from that section. Model
execution covers ordinary attention Qwen3, separately loaded self-draft,
Qwen3.5 hybrid/recurrent/MTP, ordinary tinygemma images, real Qwen3.5
M-RoPE images, and the stories15M MoE adapter. Model-independent accounting
and result-validity tests run without GGUFs.

Unavailable cancellation-recovery coverage remains distinct-weight draft
pairs, chained/shared-memory MTP and a separate SWA-only model. The
checkpoint policy for those unsupported fixtures is conservative
restore-or-full-prefill; their execution is not inferred from hybrid tests.
There is no dead-GPU recovery test, guaranteed deterministic equivalence
for all architectures/batch shapes, or persistence across unload/process
restart. A master-mind worker restart is not separately orchestrated in
these tests; the documented benefit is conditional on the same ArbiterAI
process, loaded context and compatible slot record surviving. Explicit
stop/unload/reload and embedding lifecycle tests provide the executed
boundary evidence; backend reset's use of stop is source-audited.

The only known all-fixture affected-suite failure is the existing
`LlamaSpeculativeTest.ADraftLoadPreservesTheTargetsDeviceAllocations`
allocation-reporting assertion, filed separately as **#1116** in step 5.
It expects positive target-model allocation while the CPU test
configuration reports zero. It is not suppressed or fixed by this task.
Opt-in throughput/speculation benchmark skips are not execution evidence.
The standard full binary unsets the eight model-fixture variables and
reports model skips separately; real-fixture focused/affected selections
supply model execution evidence.

### Final documentation-step validation

Same Linux 6.19.14 / GCC 13.3 / Debug / Vulkan Radeon 8060S environment
as steps 5–6. Rechecked the installed receipt: llama-cpp `12977#1`, ABI
`de7abb951633b212c81daa7723e965ecc2677edcdf8c5a2dfd6825d995266357`.
Every final command takes its own `mm run --lock gpu --` lease, including
the build; waiting time is separate from the Google Test durations.
The runner, exact selections, stdout/stderr, XML and source/executable
checksums are retained under `$MM_TASK_DIR/step7`.

`mm run --lock gpu -- ./build.sh` **passed**. The resulting test binary
SHA-256 is
`e2e11fe2f438424ff04f5bdd53c02585863fe9992bfe33e032dc7aaf2bebfdae`.
Source/test hashes match the step-start committed source; the build updates
generated build information and relinks the executables.

The real-fixture focused selection **passed 31 tests, 0 failed, 0 skipped**
in 53.588 s (`focused-final.{log,err,xml}`). It includes all 27 new tests,
the existing four slot-engine tests and no model skips. The controlled
long-prompt comparison repeats the earlier counts exactly:

| Cancellation boundary | Retained record cells | Retry cached prompt cells | Retry processed prompt cells | Cold cached / processed |
| --- | ---: | ---: | ---: | ---: |
| Prefill | 96 | 96 | 945 | 0 / 1041 |
| Generation | 1045 (1041 prompt + 4 committed output) | 1040 | 1 | 0 / 1041 |

The pending fifth generated sample is excluded. Both retry outputs match
their cold greedy controls:
`The lighthouse keeper watches the sea, and the lighthouse keeper watches the sea`.
The synchronous library parsed text also matches. Existing reuse logs,
scheduler completion logs and telemetry assertions agree with the actual
processed contributions. This demonstrates avoided prefill without a
timing threshold or benchmark claim.

The broader affected selection, with all eight model variables set, runs:

```bash
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='SlotKvProgressTest.*:LlamaSlotEngineTest.*:LlamaParallelSlotsTest.*:LlamaLoraTest.*:LlamaSpeculativeTest.*:LlamaCheckpointTest.*:LlamaVisionTest.*:MultimodalReuse.*:TokenChannelTest.*:InferenceJobTest.*:InferenceSchedulerTest.*:InferenceSchedulerShutdownTest.*'
```

Result: **104 tests from 12 suites; 101 passed, 1 failed, 2 skipped**
in 168.709 s (`affected-final.{log,err,xml}`). Every new/changed test passes
with its required fixtures. The sole failure is the unchanged allocation
assertion #1116 named above. The two skips are exactly
`LlamaParallelSlotsTest.AggregateThroughputOnOneAndFourSlots` and
`LlamaSpeculativeTest.BenchGenerationSpeedWithAndWithoutSpeculation`;
both require explicit benchmark opt-in. Real speculative, image, adapter
and checkpoint paths execute; no missing-fixture skips occur in this
selection. All source and executable hashes still match after the run.

The required full binary uses the standard model-independent configuration:

```bash
unset THINK_MODEL_PATH NOTHINK_MODEL_PATH DRAFT_TARGET_MODEL_PATH MTP_MODEL_PATH
unset QWEN35_VL_PATH TINYGEMMA3_PATH MOE_MODEL_PATH MOE_LORA_PATH
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests
```

Result: **997 tests from 128 suites; 829 passed, 0 failed, 168 skipped**
in 127.841 s (`full-final.{log,err,xml}`). These model-dependent skips are
not model execution evidence: all 27 new tests and the changed status test
executed successfully in the real-fixture selections above. Final
source/test and executable hashes match after the full run.

Reviewed the complete production diff and this step's unstaged/staged
documentation diffs; whitespace checks pass. Only `docs/developer.md`,
`docs/server.md` and this evidence document change in step 7. The task is
ready for one review covering all seven steps; the known #1116 baseline
failure and unsupported fixture/restart coverage remain explicitly listed,
with no hidden skips or remaining implementation step.

Portable final evidence: task attachment **4200**, `step7-evidence.tar.gz`,
SHA-256 `1b02d0104f7bb8bac21e150fad851981394e4d2ab0a8c82d66b418479f291e4a`.
It contains the final runner, exact fixture environment, linked receipt,
build/focused/affected/full logs and XML, all source/executable hash checks,
test-body inventory, reviewed implementation diff and staged documentation
snapshot. The archived documentation/diff omit only this self-referential
archive paragraph. Earlier per-test mutation replay evidence remains in
attachments 4175, 4178, 4184, 4190 and 4198, indexed in the respective steps.

## Merge return: warming-test compatibility (run 33879, continued below)

Review run 33868 approved `53bfbd8` without required changes, independently
replayed all 28 new/changed tests, and saved portable evidence in attachment
4202. The subsequent merge returned an include-list conflict in
`tests/llamaProviderTests.cpp`. Rebased onto `origin/main`
`df5f025260ba369f6434a3a17f69623b61fdb3ba`, preserving both
`completionTestProvider.h` and `llamaSlotEngineTestAccess.h`. Rebased feature
HEAD is `abc738a`; the four production files are byte-identical to the
approved implementation.

The upstream warming feature introduces
`LlamaResidentWarmTest.CancelTimeoutContextAndUnloadNeverAcknowledgeWarmSuccess`,
whose two empty-record assertions conflict with confirmed-prefix retention.
The rebased `mm run --lock gpu -- ./build.sh` passed. With
`qwen-gguf-reasoning-test` searched and retrieved again, and the step-7
fixture environment, the unchanged test ran with:

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter=LlamaResidentWarmTest.CancelTimeoutContextAndUnloadNeverAcknowledgeWarmSuccess
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
  --gtest_filter='LlamaResidentWarmTest.*'
```

The single test failed (0 passed, 1 failed, 0 skipped; 3.701 s) only at
lines 6474 and 6482: `engine->kvRecord(0).empty()` expected true, actual
false. It decoded 2048 of 3229 prompt cells before cancellation. The
containing suite actually ran: 3 passed, 1 failed, 0 skipped in 57.098 s;
no other test failed.

Proposed compatibility change: assert the exact `tokens[0:decoded]` prefix
after cancellation and the same record after pre-dispatch context rejection;
retain the existing no-reply, error-code, timeout and unload assertions.
Fatal decoded-count bounds checks precede constructing the expected prefix.
**This proposed change is not kept yet.** Its required falsification is
pending: at `src/arbiterAI/slotEngine.cpp:1186`, replace only
`result==ErrorCode::Cancelled` with `false`, then run the single test and
`LlamaResidentWarmTest.*` above. Neither mutated selection executed.

The mutation build waited for the GPU from 03:06:12 until after 03:12:19 UTC,
behind task 1102 review run 33873, lease `975eb5209ab9` (worker version/release
unavailable: `worker: {}`). I cancelled only my own pending `mm` process 832
with SIGTERM. Exit 143 is a cancelled lock wait, not a build or test failure.
The runner restored production bytes exactly, and the proposed test changes
were saved externally then restored to rebased HEAD. No mutant ran; the
executable remains the successful rebased baseline build, SHA-256
`6630b3ef1cd39f3844371fdc284539e7bec70524a524ef55fd8b17e569d0d107`.

Step 8 remains open. `/mm/task/rebase` contains the proposed exact test file,
patch, mutation/validation runners, reference receipts, baseline build and
single/suite logs/XML, range-diff and restoration checks. Next run must
retrieve the references, apply the saved test patch, complete its single
and containing-suite assertion falsification, restore bytes, then run the
saved final build/focused/affected/full validation before keeping the test
and completing the task. This run claims no restored final validation.

## Merge return completion (run 33998)

Continued the saved rebase rather than rebasing again: `origin/main` remains
`df5f025260ba369f6434a3a17f69623b61fdb3ba`, already an ancestor of this
branch. Both test helpers remain included. The four production files still
match reviewed `53bfbd8` byte-for-byte. This run changes only the warming
test's obsolete expectations and this evidence document.

The changed test now requires the exact decoded prompt prefix after
cancellation and the same record after pre-dispatch context rejection.
Fatal decoded-count bounds checks protect construction of that prefix.
All existing error-code, no-output, timeout and unload assertions remain.
The combined feature inventory is now 27 new and **two changed** tests;
the original 28 tests retain their previously recorded and independently
reviewed falsifications.

Searched and retrieved these references again in this run:
`qwen-gguf-reasoning-test`, `qwen35-0.8b-vision-test`,
`tinygemma3-vision-test`, `stories15m-moe` and
`stories15m-moe-shakespeare-lora-restored`. The exact fixture environment
is `/mm/task/rebase/env.sh`, unchanged from the preceding final validation.

```text
test: LlamaResidentWarmTest.CancelTimeoutContextAndUnloadNeverAcknowledgeWarmSuccess
break: src/arbiterAI/slotEngine.cpp:1186
       result==ErrorCode::Cancelled -> false
       in finish()'s record-publication predicate
command: source /mm/task/rebase/env.sh
         mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests \
           --gtest_filter=LlamaResidentWarmTest.CancelTimeoutContextAndUnloadNeverAcknowledgeWarmSuccess
failed with: tests/llamaProviderTests.cpp:6475 and :6483
             engine->kvRecord(0) expected retained first 2048 of 3229
             prompt cells, actual empty vector {}.
             Single: 0 passed / 1 failed / 0 skipped, 3.599 s.
also failed: none. Actually ran LlamaResidentWarmTest.* with the same
             mutation: 3 passed / 1 failed / 0 skipped, 14.216 s.
             Only the selected test failed.
```

The mutation compiled through locked `./build.sh`; both failures were
record-equality assertions, with all other lifecycle/error assertions
passing. The runner restored `slotEngine.cpp` byte-for-byte in `finally`;
the production diff is empty. No exemption from falsification is needed.

Final restored validation uses the archived `validate.py` and `run.py`,
with a separate `mm run --lock gpu --` for each build/test command:

- `./build.sh`: passed.
- Focused selection, including all four `LlamaResidentWarmTest` cases:
  **35 passed / 0 failed / 0 skipped**, 64.438 s.
- Affected selection, extended to resident warming, warming LoRA, provider
  and HTTP suites: **118 passed / 1 failed / 2 skipped**, 182.797 s.
  The sole failure remains existing issue **#1116**:
  `LlamaSpeculativeTest.ADraftLoadPreservesTheTargetsDeviceAllocations`,
  `tests/llamaProviderTests.cpp:5733`, `modelMb > 0` actual `0` at
  `n_gpu_layers=0`. Both skips are existing opt-in throughput/speed tests.
  Every new/changed test and the complete warming suite passed.
- Required standard full binary, with the eight fixture environment
  variables unset: **839 passed / 0 failed / 180 skipped**, 117.900 s
  (1019 tests). Model-dependent skips are not execution evidence; their
  supported paths execute in the focused and affected selections above.

The controlled 1041-cell prompt again demonstrates actual avoided prefill:
prefill cancellation retains/caches 96 cells and the retry processes 945;
generation cancellation retains 1045 cells (1041 prompt plus four committed
generated tokens), caches 1040 and processes one prompt cell. Each cold
control processes all 1041 with zero cached cells. Both retry outputs equal
their cold controls; existing scheduler logs, statistics and telemetry
assertions agree. No timing threshold is used.

Final executable SHA-256:
`68a4e295a92574d29e531a3bc2aeb93a286c8aebbd8e4850e6479ad27fcc225f`.
All tracked source/test hashes and the executable hash match after each
completed validation selection, including the full binary. Inspected the
unstaged and staged diffs before committing; no mutation remains. The
merge-return step is complete.

Portable merge-return evidence: attachment **4207**,
`merge-return-final-evidence.tar.gz`, SHA-256
`e48821b65ef00df496eae48f10c384796ced579c2b25ba85ec1eb86a1ef53d8c`.
It contains the exact mutation and restoration, baseline and final
single/suite logs, final build/focused/affected/full logs and XML,
environment/reference receipts, source/executable hash checks, runners and
reviewed staged diff. The archive omits only this self-referential paragraph.
