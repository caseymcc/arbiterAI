# Required review corrections for task #1102

The review of `34cf631` required two changes:

- Protect production shutdown's active-inference map cleanup with the same
  mutex as its readers/writers.
- Accept intact short SWA windows whose first retained position is zero,
  consistently in resident eligibility, host candidate selection and host
  restoration.

`ModelRuntimeTest.SessionCacheShutdownWaitsForActiveInferenceGuard` starts
shutdown while holding the map's mutex, checks that it waits, then releases
the guard and verifies that shutdown finishes with an empty map.

`SlotSessionRollbackTest.ShortIntactSlidingWindowRestoresWithoutCheckpoints`
and
`SlotSessionRollbackTest.ShortIntactSlidingWindowPrefersFullSnapshotOverEarlierCheckpoint`
exercise pinned b12977/tinygemma3 with `swa_full=false`, one slot, context 8192,
CPU weights/KQV/operations, four threads, no adapters or speculation, and the
fixture's 512 MiB cache allowance. An 18-token A is displaced by unrelated B.
Continuing A must restore all 18 cells, with one host hit and no restore
failure, and agree with a cold greedy first token. Setting the cap to zero
then requires 17 resident cells for the identical 18-token prompt, leaving one
fresh token for logits. Both checkpoint modes use the same cold controls.

The new tests use existing suites already selected by the ordinary binary and
the explicit CI host-session gate; no separate test runner is needed.

## Assertion-level falsification

All three tests were added and built before changing production behavior.
`src/arbiterAI/modelRuntime.cpp` and `src/arbiterAI/slotEngine.cpp` matched
reviewed HEAD `34cf631` byte for byte at that build. The same test binary ran
all three isolated selectors and both owning suites; its SHA-256 was checked
unchanged before rebuilding the fixes. No reversible mutation was needed or
committed. Every failure below is an assertion, with zero fixture skips.
There are no schema, constant or reference-only exceptions.

The evidence archive contains `baseline-tests.patch`, the runner, exact command
arrays, source/binary hashes, stdout/stderr and assertion XML. For replay,
apply that test-only patch to `34cf631`, build, then run the recorded commands.
`/mm/task/revision/locked.sh` checks `/.dockerenv`, acquires
`mm lock acquire --until-exit $$ gpu`, and executes its arguments directly
inside the project container. Both builds used that wrapper with `./build.sh`.
Retrieve the reference fixtures in every new run:

```sh
mm ref get tinygemma3-vision-test
mm ref get qwen-gguf-reasoning-test
mm ref get qwen35-0.8b-vision-test
export TINYGEMMA3_PATH=/refs/tinygemma3-vision-test/tinygemma3-Q8_0.gguf
export NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf
export MTP_MODEL_PATH=/refs/qwen35-0.8b-vision-test/Qwen3.5-0.8B-Q8_0.gguf
```

```text
test:        ModelRuntimeTest.SessionCacheShutdownWaitsForActiveInferenceGuard
break:       unchanged baseline 34cf631, src/arbiterAI/modelRuntime.cpp:117
             m_activeInference.clear() without its protecting mutex
command:     /mm/task/revision/locked.sh ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/revision/baseline-shutdown-isolated.xml --gtest_filter=ModelRuntimeTest.SessionCacheShutdownWaitsForActiveInferenceGuard
failed with: tests/modelRuntimeTests.cpp:1338
             stopped.wait_for(250ms): expected future_status::timeout (1),
             actual future_status::ready (0), while the guard remained held.
suite:       /mm/task/revision/locked.sh ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/revision/baseline-shutdown-suite.xml --gtest_filter=ModelRuntimeTest.*
also failed: none; 80 passed, this one failed, zero skips.
```

```text
test:        SlotSessionRollbackTest.ShortIntactSlidingWindowRestoresWithoutCheckpoints
break:       unchanged baseline 34cf631, src/arbiterAI/slotEngine.cpp:789,1000,1092
             strict zero-threshold eligibility/restore gates reject posMin==0
command:     /mm/task/revision/locked.sh ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/revision/baseline-swa-no-anchors-isolated.xml --gtest_filter=SlotSessionRollbackTest.ShortIntactSlidingWindowRestoresWithoutCheckpoints
failed with: tests/slotSessionStateTests.cpp:1056: expected 18 reused host cells, actual 0;
             :1057: expected 1 host hit, actual 0;
             :1066: expected 17 reused resident cells, actual 0.
suite:       /mm/task/revision/locked.sh ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/revision/baseline-swa-suite.xml --gtest_filter=SlotSessionRollbackTest.*
also failed: SlotSessionRollbackTest.ShortIntactSlidingWindowPrefersFullSnapshotOverEarlierCheckpoint;
             six existing cases passed, these two failed, zero skips.
```

```text
test:        SlotSessionRollbackTest.ShortIntactSlidingWindowPrefersFullSnapshotOverEarlierCheckpoint
break:       unchanged baseline 34cf631, src/arbiterAI/slotEngine.cpp:789,1000,1092
             strict zero-threshold eligibility/restore gates reject posMin==0
command:     /mm/task/revision/locked.sh ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/revision/baseline-swa-anchors-isolated.xml --gtest_filter=SlotSessionRollbackTest.ShortIntactSlidingWindowPrefersFullSnapshotOverEarlierCheckpoint
failed with: tests/slotSessionStateTests.cpp:1056: expected 18 reused host cells, actual 14;
             :1066: expected 17 reused resident cells, actual 0.
suite:       /mm/task/revision/locked.sh ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/revision/baseline-swa-suite.xml --gtest_filter=SlotSessionRollbackTest.*
also failed: SlotSessionRollbackTest.ShortIntactSlidingWindowRestoresWithoutCheckpoints;
             six existing cases passed, these two failed, zero skips.
```

## Observed verification after the fixes

The container-local `./build.sh` passed. The three new regressions passed
together, then the full fixture-enabled feature/runtime selector passed
**135/135**, with zero skips/failures. It includes the entire `ModelRuntimeTest`
suite, the host cache core/server/sequence-state suites, all `SlotSession*Test`
suites, runtime cache integration and image exclusion. The five original
provider/checkpoint regressions also passed with zero skips/failures.

The ordinary direct test binary, with model fixtures and benchmark opt-in
removed from its environment, passed **839**, skipped **180**, and failed **0**
(1,019 total). The evidence's `fixed-results.json` lists every skip; these
missing-fixture/disabled-opt-in cases do not replace the fixture-enabled run.
All builds and test invocations held the GPU lease and executed inside the
project container. The final tested source hashes and staged/unstaged diffs
were checked before committing.

No benchmark or new latency measurement was performed for these correctness
fixes. The prior [16K benchmark](session-cache-benchmark.md) observations and
their documented quiet-host limitation remain the task's performance evidence.
