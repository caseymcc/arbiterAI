# Host session cache integration with local priority scheduling

Run #34135 rebases the verified host cache from `2065124` onto `origin/main`
`6f1150a`, which adds cooperative local request priority and fairness.

The engine keeps upstream's waiting-request selection, active service cycle,
priority-aware batch assembly and work cleanup. The waiting service callback
calls `assign(job)`, so selection of a request still precedes selection of its
resident or host state. A successful assignment charges one admission; rejected
or cancelled jobs keep upstream's behavior. Host admission and restoration remain
under the shared inference mutex and operate only on idle destinations.
Both scheduling and session-cache documentation sections are retained.

`git range-diff 28a06ca..2065124 6f1150a..3956ca7` records the conflict-resolution
changes: header declarations are combined, the new admission callback uses
`assign`, and the documentation combines the two contracts. Earlier confirmed
resident retention, completion-only host admission, speculative validity, MTP
anchors and both required review fixes are preserved.

## Regression and falsification

`SlotSessionPriorityTest.PriorityAdmissionRestoresDisplacedSessions` first
completes A and unrelated B through one slot, displacing A. With the engine's
inference mutex held, it queues a lower-priority B request before an urgent A
continuation. It asserts urgent-first admission, actual restored cells for both
requests, two successful host hits and no restore failures or reservations.
The mutex makes both arrivals visible before admission without a timing sleep.

The regression passed on merged production, then failed with this single-line
integration mutation, both alone and in its owning suite:

```text
test: SlotSessionPriorityTest.PriorityAdmissionRestoresDisplacedSessions
break: src/arbiterAI/slotEngine.cpp:328
       if(!assign(job)) -> if(!start(chooseSlot(*job), job))
command: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/rebase34135/mutation-isolated.xml --gtest_filter=SlotSessionPriorityTest.PriorityAdmissionRestoresDisplacedSessions
failed with: urgent cachedCells expected 124, got 0;
             background cachedCells expected 123, got 0;
             cache hits expected 2, got 0
suite: mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/rebase34135/mutation-suite.xml '--gtest_filter=SlotSessionPriorityTest.*'
also failed: none (the owning suite contains one test)
```

Both runs used:

```sh
export NOTHINK_MODEL_PATH=/refs/qwen-gguf-reasoning-test/qwen2.5-1.5b-instruct-q4_k_m.gguf
```

The fixture was obtained with `mm ref get qwen-gguf-reasoning-test`.
The mutation preserves priority ordering and only bypasses host candidate
selection. The failures are assertions after successful inference, without
fixture skips. The source was restored from its exact backup with `cmp`,
matching SHA-256 hashes and an empty production diff before rebuilding.
No mutation is retained. This is a behavioral test with no non-falsifiable
exception. Existing CMake wiring and the CI `SlotSession*Test.*` selector include
the new suite.

## Verification

The initial, mutated and restored `mm run --lock gpu -- ./build.sh` builds all
passed. The combined matrix passed **226/226**, with **zero skips or failures**.
It includes the previous 184-case retention/cache matrix, this new regression,
and upstream priority/scheduling checks selected by `RequestSchedulingTest.*`,
`*Priority*` and `*Scheduling*`. Coverage includes all eight direct/scheduler,
ordinary/streaming, yield-0/yield-50 priority workloads, both adapter/draft
priority workloads, and occupied-slot cancellation.

The fixture-enabled run also covers model-free cache accounting and configuration,
runtime lifecycle, library/HTTP reused-cell accounting, full state transfer,
candidate ranking, active-neighbor isolation, hybrid/MTP/SWA rollback,
restore-failure recovery, completion-only publication, real adapters and
multimodal host exclusion. References obtained in this run were
`qwen-gguf-reasoning-test`, `qwen35-0.8b-vision-test`,
`tinygemma3-vision-test`, `stories15m-moe` and
`stories15m-moe-shakespeare-lora-restored`. Exact commands, fixture environment
and the complete selector are in the run evidence's `run.py`, `matrix.json`
and `matrix-selector.txt`.

The ordinary direct binary, without fixture variables or benchmark opt-ins,
passed **889**, skipped **232**, failed **0** (**1,121** total):

```sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/rebase34135/ordinary.xml
```

The skips are individually listed in `summary.json` and the XML; they do not
replace fixture-enabled coverage. The full gate also executes upstream's
paused-tokenizer cancellation/shutdown regression, which the focused name
patterns do not select. Every inference-capable invocation held its own GPU
lease. Source and binary SHA-256 hashes matched after the matrix and full gate;
no locks remain held.

No performance benchmark was repeated; the earlier measurements and their
limitations remain unchanged. This backend integration has no visual artifact.
