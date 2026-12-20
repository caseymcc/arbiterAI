# Host cache integration with confirmed resident KV retention

Run #34056 rebases approved task #1102 (`cb2b0c9`) onto `origin/main`
`28a06ca`. Upstream now retains confirmed resident prefixes after cancellation
and safe errors, validates speculative sequences, and requires matching MTP
boundary state when shortening a record.

The conflict resolution preserves those behaviors. `recordText` additionally
requires successful completion, so a cancelled or failed record can stay resident
without entering the host cache. Active records remain unpublished. Stop and
embedding invalidation clear host-admission eligibility together with resident
records; embeddings first admit eligible completed text sessions.

Resident and host ranking both honor speculative validity and MTP boundary
requirements. Full snapshots, partial rollback checkpoints and drafter rows retain
their distinct formats. MTP destination cleanup uses the engine's preallocated
zero row, without uncharged temporary row allocation.

## Falsification

The two new tests were added before the integration fixes. Baseline production
source is the exact initially resolved rebase, `16c7c81`. This baseline builds
successfully; failures below are behavioral assertions, without fixture skips.
The changed publication test has a separate narrow mutation recipe.
All commands run directly in `/app`, inside the project container.
To replay the baseline, retain the final test file and temporarily restore
`slotEngine.cpp`, `slotEngine.h` and `llamaSpeculative.cpp` from `16c7c81`,
then rebuild. Restore backups of all three files exactly afterward. The header
must match the baseline implementation's private helper signature.

Fixture references were retrieved with `mm ref get` in this run:

```sh
export NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf
export MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf
```

```text
test: SlotSessionStateTest.InvalidDraftCannotRankOrEnterHostCache
break: unchanged merged baseline 16c7c81, src/arbiterAI/slotEngine.cpp:395
       and src/arbiterAI/llamaSpeculative.cpp:422; eligibility ignores valid(seq)
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/rebase34056/baseline-invalid.xml --gtest_filter=SlotSessionStateTest.InvalidDraftCannotRankOrEnterHostCache
failed with: resident reuse expected 0, got 124; saveSession expected false, got true;
             searchable entries expected 0, got 1
suite: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/rebase34056/baseline-suite.xml '--gtest_filter=SlotSessionStateTest.*'
also failed: SlotSessionStateTest.MtpRewindRequiresMatchingAnchorEvenWithUnrestrictedTarget
             (the other new baseline regression); all 16 pre-existing suite tests passed
```

```text
test: SlotSessionStateTest.MtpRewindRequiresMatchingAnchorEvenWithUnrestrictedTarget
break: unchanged merged baseline 16c7c81, src/arbiterAI/slotEngine.cpp:397,416,1008,1100;
       resident/host paths only enforce target rollback restrictions
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/rebase34056/baseline-mtp.xml --gtest_filter=SlotSessionStateTest.MtpRewindRequiresMatchingAnchorEvenWithUnrestrictedTarget
failed with: resident and host ranking expected 133, got 136; host restoration and
             resident retention expected 133, got 0
suite: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/rebase34056/baseline-suite.xml '--gtest_filter=SlotSessionStateTest.*'
also failed: SlotSessionStateTest.InvalidDraftCannotRankOrEnterHostCache
             (the other new baseline regression); all 16 pre-existing suite tests passed
```

The MTP test disables the target rollback restriction after saving real hybrid/MTP
state. This isolates the independent drafter-boundary requirement. It verifies
ranking and both actual restoration paths, using the matching saved anchor.

```text
test: SlotSessionPublicationTest.OnlyCompletedDecodedTextIsPublishedAndAdmitted
break: src/arbiterAI/slotEngine.cpp:1584 on baseline 16c7c81
       'slot.recordText=retain&&result==ErrorCode::Success&&'
       -> 'slot.recordText=retain&&'
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/rebase34056/publication-mutation-isolated.xml --gtest_filter=SlotSessionPublicationTest.OnlyCompletedDecodedTextIsPublishedAndAdmitted
failed with: cancelled recordText and saveSession expected false, got true;
             entries after displacement expected 2, got 3
suite: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/rebase34056/publication-mutation-suite.xml '--gtest_filter=SlotSessionPublicationTest.*'
also failed: none (this owning suite contains one test)
```

The changed publication assertion expects the cancelled prompt to remain in
resident KV, matching current main. It separately asserts that the same state
cannot become a completed host entry. This supersedes the older cancellation
assertion in the historical [step 7 recipe](session-cache-matrix.md).

The publication mutation was restored from a byte-for-byte backup and verified
with `cmp` and SHA-256 before applying the actual integration fixes. No mutation
is retained. All three tests are behavioral; no non-falsifiable exception is
needed. The existing CMake source and CI `SlotSession*Test.*` selector include
both new tests and the changed publication case.

## Verification

All three `mm run --lock gpu -- ./build.sh` invocations (baseline, publication
mutation and fixed source) passed. The fixed three-test regression selector passed
**3/3**, with no skips. The combined matrix passed **184/184**, with no skips or
failures, covering:

- Model-free cache accounting/index/concurrency and server configuration/diagnostics.
- Runtime lifecycle, shutdown synchronization, resident cancellation/error retention,
  warming, and library/HTTP reused-cell accounting.
- Full host target/draft/MTP transfer and rollback, automatic assignment, active
  neighbors, restore failure/recovery, completion-only admission, LoRA and images.
- Hybrid, recurrent and limited-SWA continuation against cold references, including
  both previously approved short-window fixes.

The matrix used references retrieved in this run: `qwen-gguf-reasoning-test`,
`qwen35-0.8b-vision-test`, `tinygemma3-vision-test`, `stories15m-moe` and
`stories15m-moe-shakespeare-lora-restored`. The separate draft provider fixture uses
the same Qwen3 weights for target and draft to supply compatible vocabulary and
independent contexts. Exact selectors and environment are in `matrix.json` and
`run.py` in the task evidence; `matrix-selector.txt` preserves the complete filter.

The ordinary direct binary, without fixture variables or benchmark opt-ins, passed
**858**, skipped **220**, failed **0** (**1,078** total):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/rebase34056/ordinary.xml
```

Individual skips and assertion details are preserved in `summary.json` and XML.
All inference-capable invocations held separate GPU leases; no lease remains held.

Tested production/test source and binary SHA-256 hashes were checked again after
the matrix. No performance benchmark was repeated: the earlier representative
attention-model measurements and their limitations remain unchanged. This rebase
changes backend behavior/documentation without a visual artifact.
