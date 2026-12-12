# Runtime option validation evidence

Task #1056, step 1, December 12, 2026.

Baseline: `8cf9668` (the run's `origin/main`), containing both `e979fc3`
and upstream PR #27's `276eaab`. All commands ran inside the project container.
No model download, inference, server process or large worker allocation was used.

## Pinned thread-count consumers

`vcpkg/custom_ports/llama-cpp/vcpkg.json` pins version `12977`, and its
`portfile.cmake` selects upstream tag `b12977`. Inspection of that tag shows:

| Source | Evidence |
| --- | --- |
| `src/llama-context.cpp:201-202,3148-3164` | Both context thread counts are retained, then the generation or batch count is passed to the backend's setter. |
| `ggml/src/ggml-cpu/ggml-cpu.cpp:253-257` | The CPU backend stores the requested count without clamping it. |
| `ggml/src/ggml-cpu/ggml-cpu.c:2407-2650,2969-3212` | Several operations use the full requested thread count; graph planning uses it for task and work-buffer sizes. The `MIN(max_tasks, n_threads)` at the end is not a fixed safety limit. |
| `ggml/src/ggml-cpu/ggml-cpu.c:3559-3565,3496-3527` | Without a supplied pool, graph execution allocates worker state from the count, then starts that many workers (or uses the OpenMP path). Worker creation failure asserts in the non-OpenMP path. |
| `ggml/include/ggml.h:52` | `GGML_MAX_N_THREADS` is 512, also present in the installed header used by this build. |

The registry now caps `n_threads` and `n_threads_batch` at 512, using ggml's
thread/affinity limit as the application ceiling. This bounds explicit requests;
it does not promise that every host has resources to start 512 workers.
Tests only parse these boundary values; they never create workers.

`n_cpu_moe` is capped at 256. `cpu_moe` continues to request all layers.
Every other integer receives its native `int` bounds in the registry, intersected
with its existing option bounds. The generated catalog, embedded schema source
and dashboard catalog fixture advertise those same bounds.

## Test-first failures

The four new tests were compiled and run before changing production code,
the schema or the fixture. Each individual command below exited 1 with ordinary
Google Test assertion failures. The containing-file command was also run:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.*'
```

It ran 13 tests: the four new tests failed and all nine existing tests passed.
The `also failed` lists below come from that run.

```text
test: RuntimeOptionsRegistryTest.EveryIntegerRejectsOverflowBeforeAssignment
break: none (test first); baseline runtimeOptions.cpp:230 converts with get<T>() before checking the range
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.EveryIntegerRejectsOverflowBeforeAssignment'
failed with: reasoning_budget=-2147483649: expected parseRuntimeOptions false, got true;
             expected one out-of-range error, got none;
             expected previous reasoning_budget=0, got 2147483647
also failed: SharedFieldValidatorRejectsIntegerOverflow,
             IntegerBoundsAreAdvertisedAndInclusive,
             ModelConfigsRefuseIntegerOverflowWithDiagnostics
```

```text
test: RuntimeOptionsRegistryTest.SharedFieldValidatorRejectsIntegerOverflow
break: none (test first); baseline checkSamplingFields shares parseOption's narrowing-before-range check
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.SharedFieldValidatorRejectsIntegerOverflow'
failed with: sampling.top_k=-2147483649 and 4294967296:
             expected checkSamplingFields false, got true;
             expected "runtime option 'top_k' is out of range", got no errors
also failed: EveryIntegerRejectsOverflowBeforeAssignment,
             IntegerBoundsAreAdvertisedAndInclusive,
             ModelConfigsRefuseIntegerOverflowWithDiagnostics
```

```text
test: RuntimeOptionsRegistryTest.IntegerBoundsAreAdvertisedAndInclusive
break: none (test first); baseline buildRegistry lacks native maxima and the MoE/thread caps
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.IntegerBoundsAreAdvertisedAndInclusive'
failed with: reasoning_budget: expected maximum=2147483647, got nullopt;
             n_cpu_moe: expected maximum=256, got nullopt;
             n_cpu_moe=257: expected parseRuntimeOptions false, got true
also failed: EveryIntegerRejectsOverflowBeforeAssignment,
             SharedFieldValidatorRejectsIntegerOverflow,
             ModelConfigsRefuseIntegerOverflowWithDiagnostics
```

```text
test: RuntimeOptionsRegistryTest.ModelConfigsRefuseIntegerOverflowWithDiagnostics
break: none (test first); baseline model-config schema has no maximum for these integers
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.ModelConfigsRefuseIntegerOverflowWithDiagnostics'
failed with: {"n_cpu_moe":257}: expected validateConfig and addModelFromJson false,
             got true; expected diagnostic containing runtime_options, got none
also failed: EveryIntegerRejectsOverflowBeforeAssignment,
             SharedFieldValidatorRejectsIntegerOverflow,
             IntegerBoundsAreAdvertisedAndInclusive
```

The overflow matrices cover every registry integer, including both groups, with
signed `INT_MAX+1`, signed `INT_MIN-1`, unsigned 4294967296 and `UINT64_MAX`.
They assert the exact range diagnostic, preserve an existing field, leave an
unset field unset, and retain a valid neighboring option. Wrong JSON types have
their distinct integer-type diagnostic. Boundary tests round-trip each option's
minimum and its signed/unsigned maximum, and reject adjacent out-of-range values.
The config test exercises both schema validation and model insertion diagnostics.

No deliberate production break was needed or left behind. The existing
`SchemaRuntimeOptionsMatchRegistry` and `DashboardFixtureMatchesTheCatalog`
scans were unchanged; both passed after synchronization.

## Validation after implementation

```sh
mm run --lock builder -- ./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='RuntimeOptionsRegistryTest.*:ModelConfigSchemaTest.*:ModelConfigEnforcementTest.*'
./build/linux_x64_debug/arbiterai_tests --gtest_filter='LlamaSamplingDefaultsTest.*'
mm run --lock gpu -- ./build/linux_x64_debug/dashboard/native/dashboard_tests --gtest_filter='ConfigTest.*'
```

The normal build passed, including the existing proxy, server, web dashboard
and native dashboard test target. All 19 registry/schema/enforcement tests
and all 13 sampling tests passed. All 41 native `ConfigTest` tests passed.
The host reported `builder` and `gpu` as
unmanaged and allowed the commands to proceed, consistent with the skill's
CPU-build policy.

The full library/dashboard suites and the bounded HTTP invalid-load/follow-up
check remain scheduled for step 5, after the other validation changes.
