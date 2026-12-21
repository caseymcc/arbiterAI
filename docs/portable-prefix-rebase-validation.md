# Portable prefix integration after rebasing onto main

Task #1106 returned from merge twice with conflicts (comments 55940 and
55962). The approved feature at `6d0c763` was based on `26a4fcf`; this run
rebased its 16 commits onto supplied `origin/main` at
`8da501ff991023167768f6ac33fa9f3719e3ccc7`.
The branch now contains that main commit as an ancestor. No branch switch or push
was performed.

The conflicts overlapped main's named affinity, read-only cache observations,
resident lifetime guards, progress reporting and per-slot reuse events.
The resolution preserves these interfaces and carries prepared checkpoint
metadata through both prompt-tokenization overloads, including the overload
using already captured model/template inputs. Main's named-affinity preference
and soft-protection destination policy remain in effect; ordinary compatible
candidates still compete by actually usable prefix length.

Two semantic integration fixes were necessary:

- Count the per-slot host reuse event after `start` succeeds, together with the
  cache hit, rather than before a potentially cancelled start. This preserves
  both main's event history and this feature's actual-reuse accounting.
- Include affinity key and publication order in snapshot deduplication, and
  key bytes in size preflight. Identical tokens/state under a new name or newer
  successful publication cannot lose that publication to an older cached copy.
  Repeated copies of the same publication still skip serialization.

The existing eviction test now admits a distinct same-sized token sequence
instead of assuming that saving a duplicate allocates another entry. It still
checks eviction preference for host-only, newer-resident and duplicate-resident
owners. The new regression checks same-state publications under names A and B,
repeat-copy deduplication and restored ownership/timestamp.

## Environment and commands

Executed on 2026-12-21 inside the project container at `/app`, using
`./build.sh` and `./build/linux_x64_debug/arbiterai_tests`. Each build and model
job holds its own `mm run --lock gpu`. These are correctness runs, not new
performance measurements.

Retrieved with `mm ref get` in this run:

- `qwen-gguf-reasoning-test`
- `qwen35-0.8b-vision-test`
- `stories15m-moe`
- `stories15m-moe-shakespeare-lora-restored`
- `tinygemma3-vision-test` (separate sliding-window affinity follow-up)

All model commands below use the archived
`/mm/task/rebase-validation/model-run.sh`, whose complete runner is:

```bash
exec mm run --lock gpu -- env \
  NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf \
  THINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf \
  DRAFT_TARGET_MODEL_PATH=/refs/qwen-gguf-reasoning-test/Qwen3-0.6B-Q8_0.gguf \
  MOE_MODEL_PATH=/refs/stories15m-moe/stories15M_MOE-Q8_0.gguf \
  MOE_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf \
  AFFINITY_MODEL_PATH=/refs/stories15m-moe/stories15M_MOE-Q8_0.gguf \
  AFFINITY_LORA_PATH=/refs/stories15m-moe-shakespeare-lora-restored/moe_shakespeare15M.gguf \
  ./build/linux_x64_debug/arbiterai_tests "$@"
```

The affinity tests use the tiny real MoE model and restored adapter. The
attention, hybrid and speculative tests retain the configurations and
same-weight independent draft-context limitation recorded in the
[regression matrix](portable-prefix-regression-matrix.md).

## Assertion-level baseline

The initial rebased build passed. Before integration fixes, the existing
`SlotReuseStatusTest.HostHitsExcludeEmbeddedAnchorsAndFailedRestoreRetries`
failed alone: at `tests/slotSessionStateTests.cpp:534–535`, host count was
0 instead of 1 and its success timestamp was absent.

The complete baseline command was:

```bash
/mm/task/rebase-validation/model-run.sh '--gtest_filter=SlotReuseStatusTest.*:LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/rebase-validation/baseline-merged-suites.xml
```

Result: 19 passed, 0 skipped, 4 failed, with assertions in:

- `LlamaSessionAffinityTest.CancelledConfirmedStateAndEmbeddingFollowExistingRetention`
  (shared publication order 1 instead of 4 after embedding displacement).
- `LlamaSessionAffinityTest.NewerResidentReleasesOldAndDuplicateHostProtection`
  (the original pressure trigger relied on allocating a duplicate).
- `SlotReuseStatusTest.HostHitsExcludeEmbeddedAnchorsAndFailedRestoreRetries`.
- `SlotReuseStatusTest.RetriesFailedHostCandidateWithoutCountingIt`.

## Per-test falsification

```text
test: LlamaSessionAffinityTest.IdenticalSnapshotsPreserveNewNamedPublication
baseline: src/arbiterAI/slotEngine.cpp:1304, rebased 65eaf6c compatible predicate
          omitted affinity key/order from containsExact eligibility.
command: /mm/task/rebase-validation/model-run.sh --gtest_filter=LlamaSessionAffinityTest.IdenticalSnapshotsPreserveNewNamedPublication --gtest_output=xml:/mm/task/rebase-validation/affinity-test-first-isolated.xml
failed with: tests/llamaProviderTests.cpp:6659: newestSharedOrder("B") was 0,
             expected owner.order 2; restored key was "A", expected "B";
             restored order was 1, expected 2, and timestamp was the old one.
suite command: /mm/task/rebase-validation/model-run.sh '--gtest_filter=LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/rebase-validation/affinity-test-first-suite.xml
also failed: LlamaSessionAffinityTest.CancelledConfirmedStateAndEmbeddingFollowExistingRetention
suite result: 17 passed / 0 skipped / 2 failed (19 total).
```

This is a test-first assertion failure. No artificial production mutation was
needed. The revised pressure test already passed in this baseline suite.

```text
test: LlamaSessionAffinityTest.NewerResidentReleasesOldAndDuplicateHostProtection
break: src/arbiterAI/sessionCache.cpp:136
       ||entry.m_residentOrder>=entry.m_affinityOrder||scope.m_protectionSeconds<=0
       -> ||false||scope.m_protectionSeconds<=0
command: /mm/task/rebase-validation/model-run.sh --gtest_filter=LlamaSessionAffinityTest.NewerResidentReleasesOldAndDuplicateHostProtection --gtest_output=xml:/mm/task/rebase-validation/protection-mutation-isolated.xml
failed with: tests/llamaProviderTests.cpp:6593: newestSharedOrder("A") was 1,
             expected 0 for newer/duplicate resident owners.
suite command: /mm/task/rebase-validation/model-run.sh '--gtest_filter=LlamaSessionAffinityTest.*' --gtest_output=xml:/mm/task/rebase-validation/protection-mutation-suite.xml
also failed: none.
suite result: 18 passed / 0 skipped / 1 failed (19 total).
```

The integration fixes were present during the second mutation; the new
same-state publication regression passed. Restored `sessionCache.cpp` from its
pre-mutation byte copy, verified with `cmp` and matching SHA-256 files, and
confirmed its Git diff was empty. No mutation is retained.
Restored SHA-256:
`c3a99e08cd5348736341f00b5f7642cd6ce13216c3937adb7a9fada9c6920af4`.
These are the only new/changed test definitions in the merge follow-up; no
non-falsifiable exception is claimed. Earlier feature tests retain their
original isolated and owning-suite evidence indexed by the
[consolidated review](portable-prefix-review.md).

## Scope of the restored runs

The combined model selector includes the original portable/cache/state matrix
plus `SlotReuseStatusTest.*`, `SlotCheckpointStatusTest.*`,
`LlamaSessionAffinityTest.*`, `LlamaCacheLookupAgreementTest.*` and
`LlamaCacheLookupConcurrencyTest.*`. Its complete command is retained in the
raw archive's `commands.txt`. It uses the same explicit inherited #1124/#1135
and optional sliding-window exclusions as the original matrix. Main additionally
introduced
`SlotSessionStateTest.NamedAffinityRejectsUnreachableRollbackWindowAndMatchesCold`;
the combined run selected it but skipped it because `TINYGEMMA3_PATH` was unset.
That skip is not integration evidence. A separate invocation supplies the
existing tinygemma reference:

```bash
mm run --lock gpu -- env TINYGEMMA3_PATH=/refs/tinygemma3-vision-test/tinygemma3-Q8_0.gguf ./build/linux_x64_debug/arbiterai_tests --gtest_filter=SlotSessionStateTest.NamedAffinityRejectsUnreachableRollbackWindowAndMatchesCold --gtest_output=xml:/mm/task/rebase-validation/final-swa-affinity.xml
```

That separate run passed **1/1, with no skips or failures**, executing the
previously skipped rollback-window assertions against the limited sliding-window
model.

The restored combined matrix completed with **137 passed, 1 skipped, 0 failed**
(138 tests in 26 suites). It executed attention, hybrid, MTP, separate-draft
context and n-gram portability, active neighbors, adapters/scales, rollback,
failed restore recovery, budget/eviction, mapping, affinity, observations and
reuse-event assertions. The original #1124/#1135 exclusions remain explicit in
the archived selector.

The three existing speculative generation controls run separately, as does the
entire ordinary test binary without model fixture assignments. The speculative
controls passed **3/3, with no skips or failures**. The ordinary gate passed
**1,019 tests, with 322 optional-fixture skips and 0 failures** (1,341 total).
Both the initial and final restored `mm run --lock gpu -- ./build.sh` completed
successfully. The final build preceded every restored verification job; no
production or test source changed afterward.

No benchmark was rerun during this merge follow-up. Published latency and memory-pressure
measurements retain their original pre-rebase source/configuration provenance,
busy-host limitations and raw-token TTFT scope.

Raw builds, stdout/stderr, XML, runner and exact commands, mutation patch,
pre-mutation source copy, restoration hashes and commit range comparison are
attached to task #1106 as `portable-prefix-rebase-validation.tar.gz`.
