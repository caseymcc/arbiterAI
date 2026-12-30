# Loom implementation and review evidence

Task #1141 delivers the optional in-process provider as one feature. Start with
[the user guide](loom.md) for current setup/API behavior. The chronological
reports below retain earlier source pins, candidate failures and intermediate
limitations; they are not independent claims that every old candidate is
supported. Final qualification uses adapter **0.9.0 / ABI 1**, system
`e2c41a720363911c04606ce0f4417e2d55630352`, library
`8966651c36f2895cd53ac904e32954f9213a4c55`.

## Complete-feature acceptance record

| Requirement | Evidence |
| --- | --- |
| Optional OFF dependency, private source/toolchain boundary, diagnostics, install/export and relocation | [Native setup](../native/loom/README.md), [packaging](loom-native-packaging-evidence.md), [build/CI](loom-build-ci-evidence.md) |
| Prepared selection validation, schema compatibility, parsing/layering, update/injection/revision and serialization | [Configuration](loom-configuration-evidence.md) |
| Bounded host/device/package/request lifetime, queued input, callback ownership, retirement and failure retry | [Owner](loom-ownership-evidence.md), [lifecycle](loom-lifecycle-evidence.md), [cross-modality](loom-cross-modality-lifecycle-evidence.md) |
| Facade and direct ChatClient gate admission, epoch checkpoints, cancellation, real release/reporting without llama | [Lifecycle](loom-lifecycle-evidence.md), [cross-modality](loom-cross-modality-lifecycle-evidence.md), [no-llama build/install](loom-build-ci-evidence.md) |
| Real completion/ChatClient/streaming, controls, committed usage/finish reason and failure after partial output | [Text](loom-text-evidence.md), [retired result/provider lifetime](loom-cross-modality-lifecycle-evidence.md) |
| Existing image content parts, PNG/JPEG bounds, cache bypass, image order/change/removal intervention | [Vision](loom-vision-evidence.md) |
| Real eight-column NPU embeddings, order, dimensions, normalization and 128 aligned token-slot bound | [Embedding](loom-embedding-evidence.md) |
| Native English recognition, bounded PCM/WAV, exact transcript/source clock | [Recognition](loom-recognition-evidence.md) |
| Native Alba speech, explicit default-voice handling, PCM/WAV decoding, acoustic/replay and independent ASR checks | [Synthesis](loom-synthesis-evidence.md) |
| Native Krea generation, geometry/seed/format, decoded publisher RGB oracles, workspace-aware retirement | [Stable image runtime](loom-image-stable-control.md) |
| Sequential all-row network/process-isolated execution, actual host/drivers, separate GPU/NPU, package hashes and memory observations | [Strict matrix](loom-matrix-qualification.md), [fresh portable-runner repeat](loom-build-ci-evidence.md) |
| Deterministic enabled/disabled/no-llama coverage, relocated C++17 real packages, protected opt-in CI | [Build commands/provisioning](loom-build-ci.md), [observed results](loom-build-ci-evidence.md) |
| Installation, licenses/access, prepared configuration and runnable examples for every modality | [User guide](loom.md), [example](../examples/loom/main.cpp), [step 15 verification](loom-documentation-evidence.md) |

## Per-test failure and restoration records

Each implementation report contains the exact selected test name, narrow
compiling mutation (or prior-behavior test-first failure), single-test command,
observed assertion values, collateral failures from its containing suite,
and restoration evidence. Standalone native/installed checks and named
build/artifact-only exceptions are recorded alongside the behavior they verify.
The task-page findings contain these recipes too; attachments preserve raw
build/run logs, XML, mutation scripts and source hashes.

| Step / behavior | Committed report and failure recipes | Task attachment |
| --- | --- | ---: |
| 1 Native feasibility, C++17 real NPU/reference proof | [Feasibility](loom-native-feasibility.md) (native/publisher fixture checks; no new product Google Tests) | 4497 |
| 2 Optional adapter packaging and identity | [Packaging](loom-native-packaging-evidence.md) | 4499 |
| 3 Configuration and factory | [Configuration](loom-configuration-evidence.md) | 4500 |
| 4 Bounded native ownership | [Owner](loom-ownership-evidence.md) | 4501 |
| 5 Facade lifecycle, reporting and gate | [Lifecycle](loom-lifecycle-evidence.md) | 4502 |
| 6 Text completion and streaming | [Text](loom-text-evidence.md) | 4503 |
| 7 Image-conditioned chat | [Vision](loom-vision-evidence.md) | 4504 |
| 8 NPU facade embeddings | [Embedding](loom-embedding-evidence.md) | 4505 |
| 9 Speech recognition | [Recognition](loom-recognition-evidence.md) | 4506 |
| 10 Speech synthesis | [Synthesis](loom-synthesis-evidence.md) | 4508 |
| 11 Image facade and original candidate failures | [Image](loom-image-evidence.md), [upstream control](loom-image-upstream-control.md), [stable source/waits and restored checks](loom-image-stable-control.md) | 4511, 4515, 4520 |
| 12 Cross-modality lifetime, gate/queue/release/shutdown and committed text output | [Cross-modality](loom-cross-modality-lifecycle-evidence.md) | 4523 |
| 13 Fresh all-row qualification | [Matrix](loom-matrix-qualification.md) (unchanged tests; prior recipes apply) | 4526 |
| 14 CI runner, mode-dependent assertion, no-llama guards and installed artifact checks | [Build/CI](loom-build-ci-evidence.md) | 4529 |
| 15 Documentation and standalone example | [Documentation verification](loom-documentation-evidence.md) (no tests added/changed) | See final task comment |
| 16 Review: atomic residency selection admission | [Residency review fix](loom-residency-review-evidence.md) | See step-16 task comment |
| 17 Review: explicit completion credentials and provider | [Completion controls review fix](loom-completion-controls-review-evidence.md) | See step-17 task comment |
| 18 Review: llama-enabled/server-disabled test linkage and final matrix | [Server-disabled build review fix](loom-server-disabled-review-evidence.md) | See step-18 task comment |
| 19 Native requalification diagnostics (open) | [Native diagnostic report](loom-native-requalification-diagnostics.md) | See step-19 task comment |

For example, retrieve a raw archive with `mm attachment 4529`; attachments are
not repository test dependencies. Step 14's complete generated-image evidence
is also available as reference `arbiterai-loom-step14-images` using
`mm ref get arbiterai-loom-step14-images`. No weights or credentials are
committed in these reports.

## Observed results and retained limitations

The [residency review fix](loom-residency-review-evidence.md) records the later
step-16 incremental verification, including the new test-first regression.
The [completion controls review fix](loom-completion-controls-review-evidence.md)
records step 17's test-first admission/cache regressions and verification.
The [server-disabled build review fix](loom-server-disabled-review-evidence.md)
records step 18's linkage reproduction and final verification, including
incomplete native attempts with repeated text `UNAVAILABLE` and a
second-residency image `GenerationError`.
The [native diagnostic report](loom-native-requalification-diagnostics.md)
records fresh uninstrumented **9/9** strict passes with llama ON and OFF
using the original adapter and oracles. Those passes restore execution
evidence; the earlier failures remain undiagnosed and step 19 remains open.
The complete pre-review matrix below remains historical evidence.

The pre-review build/CI verification passed selected suites **418/418** with
Loom/llama ON, **305/305** with Loom ON / llama OFF and server/VibeVoice OFF,
and **358/358** with Loom OFF. The runner-contract suite passed **5/5**.
The complete native runner passed **9/9**, with zero missing/skipped rows.
Installed consumers compiled with C++17/public headers and executed real NPU
packages with llama ON/OFF. Detailed modality reports record installed real
text, vision, recognition, synthesis and image execution.

Both initial failures and successful repeats remain evidence:

- The first step-13 text call returned `GenerationError` / native `UNAVAILABLE`
  (four total messages). No cause or fix is established; passing unchanged
  repeats/fresh matrices do not prove readiness, latency or coexistence.
- Step 12's first GPU delay was inconclusive and stopped only the task's own
  test process. It was not test falsification or a diagnosed platform fault.
- The earlier Krea raw-polling candidate intermittently missed the original RGB
  oracle. The final measured source/runtime uses upstream workspace-aware waits
  and consumer retirement; the original publisher checks remain unchanged.
- The first portable-runner attempt failed saving speech evidence to a missing
  output directory. Test-first directory-creation coverage and the corrected
  fresh nine-row pass are recorded separately; the first attempt is not a full pass.
- The no-llama build excludes the existing llama-dependent HTTP server and
  separately disables VibeVoice for its static ggml issue 1143. Neither is
  presented as a general runtime/server rewrite.

Unknown free-device memory, current residency memory and timings remain
unavailable. Managed backing/workspace limits do not guarantee total memory.
Cancellation and shutdown drain noninterruptible accepted segments; persistent
native retirement failure can wait indefinitely. Only the pinned Ubuntu
host/package/device combinations are qualified. No throughput, latency,
all-catalog, NPU-other-modality, simultaneous-residency or cloud/server claim
is derived from these results.
