# Shared Usage defaults: regression evidence (#1148)

The production change is exactly three zero default member initializers in
`Usage` (`src/arbiterAI/arbiterAI.h:947-949`). No constructors, response-level
initializers, JSON behavior or cache behavior are changed.

The eight `UsageTest.*` tests in `tests/arbiterAITests.cpp` cover ordinary
default initialization, integer JSON zeros, speculative JSON fields, distinct
explicit counts, required JSON fields, disk cache persistence and a real
uninitialized-instance `InvalidRequest`. Cache fixtures use subdirectories of
`test::configTestRoot()`, close the writer, inspect the stored `response.usage`
JSON directly, and reopen a reader. They require no model, network, credentials,
GPU, expiration sleeps or repository configuration/cache.

## Controlled pre-fix regression

Task attachment **4552** (`usage-step1-evidence.tar.gz`) contains the reproduction
scripts and complete individual/suite assertion logs; task comment **74246**
records the commands and results.

With the three basic members still uninitialized, GCC 13.3.0 compiled only
`arbiterAITests.cpp` with its normal Debug C++17 compile command plus
`-ftrivial-auto-var-init=pattern`. The test binary was then relinked directly
using Ninja's reported link command. Calling Ninja to build after manually
compiling would replace the instrumented object, so the script deliberately
invokes that link command directly.

This compiler instrumentation gives otherwise uninitialized automatic storage
the controlled value `0xFEFEFEFE` (`-16843010`), including nested `Usage` members.
Default member initializers still execute. This is neither an MSan diagnostic
nor evidence based on incidental stack contents.

Each of these selectors failed alone, and all four failed together in
`--gtest_filter=UsageTest.*`, with basic counters equal to `-16843010` rather than
zero:

- `UsageTest.OrdinaryDefaultConstructionZerosAllCounters`
- `UsageTest.FreshJsonContainsIntegerZeros`
- `UsageTest.FreshCompletionCachePersistsIntegerZeros`
- `UsageTest.UninitializedCompletionFailureLeavesFreshZeroUsage`

The suite ran eight tests: those four failed and the other four passed.
The early-failure test's actual `InvalidRequest` assertion passed before its
usage assertions failed. Both the stored cache JSON and the reader result
failed the zero checks. A subsequent normal `./build.sh` restored the ordinary
build. No uninstrumented pre-fix green run is claimed as regression evidence.

## Aggregate compatibility

`UsageTest.ExplicitCountsSurviveJsonRoundTripsAndAggregateInitialization`
contains `static_assert(std::is_aggregate<Usage>::value, ...)` and
`Usage{11, 7, 18}`. These are compile-time compatibility checks: losing the
aggregate property or that initialization syntax necessarily fails compilation,
so they cannot yield a runtime assertion failure. The same test's runtime
nonzero serialization and deserialization assertions are separately falsified
below. Its omitted speculative members are checked as zero.

## Post-fix mutation evidence

Twelve narrow mutations were tested in fifteen isolated invocations and twelve
containing-suite runs. Every added test has an observed runtime failure.
Production source files were restored byte-for-byte from snapshots after each
mutation; `git diff --exit-code HEAD -- src tests` and
`git diff --staged --exit-code` both passed before the final gates.

Each mutation was built using `./build.sh` (exit 0), then the listed
isolated test(s) and the containing `UsageTest.*` suite were run (exit 1).
The failures below are runtime assertions, not build, fixture or collection
failures. Full stdout, stderr and Google Test XML are in the step-3 evidence
archive attached to the task. Paths under `/mm/task` are task artifacts.

### default-sentinel

```text
test:        UsageTest.OrdinaryDefaultConstructionZerosAllCounters
break:       src/arbiterAI/arbiterAI.h:947
before:      int prompt_tokens=0;
after:       int prompt_tokens=101;
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.OrdinaryDefaultConstructionZerosAllCounters --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/default-sentinel-OrdinaryDefaultConstructionZerosAllCounters.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/default-sentinel-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:30
  Expected equality of these values:
    usage.prompt_tokens
      Which is: 101
    prompt
      Which is: 0
  Google Test trace:
  /app/tests/arbiterAITests.cpp:72: Usage usage;
  /app/tests/arbiterAITests.cpp:30
  Expected equality of these values:
    usage.prompt_tokens
      Which is: 101
    prompt
      Which is: 0
  Google Test trace:
  /app/tests/arbiterAITests.cpp:76: CompletionResponse completion;
  /app/tests/arbiterAITests.cpp:30
  Expected equality of these values:
    usage.prompt_tokens
      Which is: 101
    prompt
      Which is: 0
  Google Test trace:
  /app/tests/arbiterAITests.cpp:80: EmbeddingResponse embedding;
also failed: UsageTest.FreshJsonContainsIntegerZeros, UsageTest.FreshCompletionCachePersistsIntegerZeros, UsageTest.UninitializedCompletionFailureLeavesFreshZeroUsage
```

```text
test:        UsageTest.FreshJsonContainsIntegerZeros
break:       src/arbiterAI/arbiterAI.h:947
before:      int prompt_tokens=0;
after:       int prompt_tokens=101;
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.FreshJsonContainsIntegerZeros --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/default-sentinel-FreshJsonContainsIntegerZeros.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/default-sentinel-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:44
  Expected equality of these values:
    encoded.at("prompt_tokens")
      Which is: 101
    prompt
      Which is: 0
also failed: UsageTest.OrdinaryDefaultConstructionZerosAllCounters, UsageTest.FreshCompletionCachePersistsIntegerZeros, UsageTest.UninitializedCompletionFailureLeavesFreshZeroUsage
```

```text
test:        UsageTest.FreshCompletionCachePersistsIntegerZeros
break:       src/arbiterAI/arbiterAI.h:947
before:      int prompt_tokens=0;
after:       int prompt_tokens=101;
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.FreshCompletionCachePersistsIntegerZeros --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/default-sentinel-FreshCompletionCachePersistsIntegerZeros.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/default-sentinel-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:44
  Expected equality of these values:
    encoded.at("prompt_tokens")
      Which is: 101
    prompt
      Which is: 0
  /app/tests/arbiterAITests.cpp:30
  Expected equality of these values:
    usage.prompt_tokens
      Which is: 101
    prompt
      Which is: 0
also failed: UsageTest.OrdinaryDefaultConstructionZerosAllCounters, UsageTest.FreshJsonContainsIntegerZeros, UsageTest.UninitializedCompletionFailureLeavesFreshZeroUsage
```

```text
test:        UsageTest.UninitializedCompletionFailureLeavesFreshZeroUsage
break:       src/arbiterAI/arbiterAI.h:947
before:      int prompt_tokens=0;
after:       int prompt_tokens=101;
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.UninitializedCompletionFailureLeavesFreshZeroUsage --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/default-sentinel-UninitializedCompletionFailureLeavesFreshZeroUsage.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/default-sentinel-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:30
  Expected equality of these values:
    usage.prompt_tokens
      Which is: 101
    prompt
      Which is: 0
also failed: UsageTest.OrdinaryDefaultConstructionZerosAllCounters, UsageTest.FreshJsonContainsIntegerZeros, UsageTest.FreshCompletionCachePersistsIntegerZeros
```

### draft-omission

```text
test:        UsageTest.SpeculativeJsonFieldsFollowDraftTokens
break:       src/arbiterAI/arbiterAI.h:961
before:      if (u.draft_tokens > 0)
after:       if (u.draft_tokens >= 0)
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.SpeculativeJsonFieldsFollowDraftTokens --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/draft-omission-SpeculativeJsonFieldsFollowDraftTokens.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/draft-omission-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:102
  Value of: withoutDrafts.contains("draft_tokens")
    Actual: true
  Expected: false
  /app/tests/arbiterAITests.cpp:103
  Value of: withoutDrafts.contains("draft_accepted_tokens")
    Actual: true
  Expected: false
  /app/tests/arbiterAITests.cpp:104
  Expected equality of these values:
    withoutDrafts.size()
      Which is: 5
    3u
      Which is: 3
also failed: UsageTest.FreshJsonContainsIntegerZeros
```

### draft-write

```text
test:        UsageTest.SpeculativeJsonFieldsFollowDraftTokens
break:       src/arbiterAI/arbiterAI.h:964
before:      j["draft_accepted_tokens"] = u.draft_accepted_tokens;
after:       j["draft_accepted_tokens"] = 0;
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.SpeculativeJsonFieldsFollowDraftTokens --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/draft-write-SpeculativeJsonFieldsFollowDraftTokens.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/draft-write-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:108
  Expected equality of these values:
    withDrafts
      Which is: {"completion_tokens":7,"draft_accepted_tokens":0,"draft_tokens":9,"prompt_tokens":11,"total_tokens":18}
    (nlohmann::json{{"prompt_tokens", 11}, {"completion_tokens", 7}, {"total_tokens", 18}, {"draft_tokens", 9}, {"draft_accepted_tokens", 5}})
      Which is: {"completion_tokens":7,"draft_accepted_tokens":5,"draft_tokens":9,"prompt_tokens":11,"total_tokens":18}
  /app/tests/arbiterAITests.cpp:34
  Expected equality of these values:
    usage.draft_accepted_tokens
      Which is: 0
    accepted
      Which is: 5
also failed: none
```

### draft-read

```text
test:        UsageTest.SpeculativeJsonFieldsFollowDraftTokens
break:       src/arbiterAI/arbiterAI.h:974
before:      if (j.contains("draft_accepted_tokens")) j.at("draft_accepted_tokens").get_to(u.draft_accepted_tokens);
after:       if (j.contains("draft_accepted_tokens")) u.draft_accepted_tokens=0;
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.SpeculativeJsonFieldsFollowDraftTokens --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/draft-read-SpeculativeJsonFieldsFollowDraftTokens.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/draft-read-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:34
  Expected equality of these values:
    usage.draft_accepted_tokens
      Which is: 0
    accepted
      Which is: 5
also failed: none
```

### basic-write

```text
test:        UsageTest.ExplicitCountsSurviveJsonRoundTripsAndAggregateInitialization
break:       src/arbiterAI/arbiterAI.h:957
before:      {"prompt_tokens", u.prompt_tokens},
after:       {"prompt_tokens", 0},
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.ExplicitCountsSurviveJsonRoundTripsAndAggregateInitialization --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/basic-write-ExplicitCountsSurviveJsonRoundTripsAndAggregateInitialization.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/basic-write-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:44
  Expected equality of these values:
    encoded.at("prompt_tokens")
      Which is: 0
    prompt
      Which is: 11
  /app/tests/arbiterAITests.cpp:30
  Expected equality of these values:
    usage.prompt_tokens
      Which is: 0
    prompt
      Which is: 11
also failed: UsageTest.SpeculativeJsonFieldsFollowDraftTokens, UsageTest.ExplicitCompletionCachePreservesCounts
```

### basic-read

```text
test:        UsageTest.ExplicitCountsSurviveJsonRoundTripsAndAggregateInitialization
break:       src/arbiterAI/arbiterAI.h:971
before:      j.at("completion_tokens").get_to(u.completion_tokens);
after:       u.completion_tokens=0;
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.ExplicitCountsSurviveJsonRoundTripsAndAggregateInitialization --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/basic-read-ExplicitCountsSurviveJsonRoundTripsAndAggregateInitialization.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/basic-read-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:31
  Expected equality of these values:
    usage.completion_tokens
      Which is: 0
    completion
      Which is: 7
also failed: UsageTest.SpeculativeJsonFieldsFollowDraftTokens, UsageTest.JsonRequiresEachBasicCounter, UsageTest.ExplicitCompletionCachePreservesCounts
```

### required-prompt_tokens

```text
test:        UsageTest.JsonRequiresEachBasicCounter
break:       src/arbiterAI/arbiterAI.h:970
before:      j.at("prompt_tokens").get_to(u.prompt_tokens);
after:       u.prompt_tokens=j.value("prompt_tokens", 0);
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.JsonRequiresEachBasicCounter --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/required-prompt_tokens-JsonRequiresEachBasicCounter.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/required-prompt_tokens-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:137
  Expected: missing.get<Usage>() throws an exception of type nlohmann::json::out_of_range.
    Actual: it throws nothing.
  Google Test trace:
  /app/tests/arbiterAITests.cpp:134: prompt_tokens
also failed: none
```

### required-completion_tokens

```text
test:        UsageTest.JsonRequiresEachBasicCounter
break:       src/arbiterAI/arbiterAI.h:971
before:      j.at("completion_tokens").get_to(u.completion_tokens);
after:       u.completion_tokens=j.value("completion_tokens", 0);
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.JsonRequiresEachBasicCounter --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/required-completion_tokens-JsonRequiresEachBasicCounter.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/required-completion_tokens-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:137
  Expected: missing.get<Usage>() throws an exception of type nlohmann::json::out_of_range.
    Actual: it throws nothing.
  Google Test trace:
  /app/tests/arbiterAITests.cpp:134: completion_tokens
also failed: none
```

### required-total_tokens

```text
test:        UsageTest.JsonRequiresEachBasicCounter
break:       src/arbiterAI/arbiterAI.h:972
before:      j.at("total_tokens").get_to(u.total_tokens);
after:       u.total_tokens=j.value("total_tokens", 0);
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.JsonRequiresEachBasicCounter --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/required-total_tokens-JsonRequiresEachBasicCounter.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/required-total_tokens-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:137
  Expected: missing.get<Usage>() throws an exception of type nlohmann::json::out_of_range.
    Actual: it throws nothing.
  Google Test trace:
  /app/tests/arbiterAITests.cpp:134: total_tokens
also failed: none
```

### cache-write

```text
test:        UsageTest.ExplicitCompletionCachePreservesCounts
break:       src/arbiterAI/cacheManager.cpp:83
before:      std::ofstream file(path);
after:       j["response"]["usage"]["total_tokens"]=0;\n    std::ofstream file(path);
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.ExplicitCompletionCachePreservesCounts --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/cache-write-ExplicitCompletionCachePreservesCounts.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/cache-write-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:46
  Expected equality of these values:
    encoded.at("total_tokens")
      Which is: 0
    total
      Which is: 36
  /app/tests/arbiterAITests.cpp:32
  Expected equality of these values:
    usage.total_tokens
      Which is: 0
    total
      Which is: 36
also failed: none
```

### cache-read

```text
test:        UsageTest.ExplicitCompletionCachePreservesCounts
break:       src/arbiterAI/cacheManager.cpp:67
before:      return j.at("response").get<CompletionResponse>();
after:       CompletionResponse response=j.at("response").get<CompletionResponse>();\n    response.usage.completion_tokens=0;\n    return response;
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.ExplicitCompletionCachePreservesCounts --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/cache-read-ExplicitCompletionCachePreservesCounts.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/cache-read-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:31
  Expected equality of these values:
    usage.completion_tokens
      Which is: 0
    completion
      Which is: 13
also failed: none
```

### early-error

```text
test:        UsageTest.UninitializedCompletionFailureLeavesFreshZeroUsage
break:       src/arbiterAI/arbiterAI.cpp:291 (completion's uninitialized-instance guard)
before:      return ErrorCode::InvalidRequest;
after:       return ErrorCode::Success;
command:     ./build/linux_x64_debug/arbiterai_tests --gtest_filter=UsageTest.UninitializedCompletionFailureLeavesFreshZeroUsage --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/early-error-UninitializedCompletionFailureLeavesFreshZeroUsage.xml
suite:       ./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/early-error-suite.xml
failed with:
  /app/tests/arbiterAITests.cpp:191
  Expected equality of these values:
    ai.completion(request, response)
      Which is: 4-byte object <00-00 00-00>
    ErrorCode::InvalidRequest
      Which is: 4-byte object <06-00 00-00>
also failed: none
```

## Restored build and final gates

All commands ran directly inside the master-mind project container, without
`runDocker.sh`. The active mastermind skill exempts this project's CPU builds and
CPU tests from hardware locks. The full binary held `gpu` because it can contain
GPU work; that command's lock was released on exit.

```sh
./build.sh
./build/linux_x64_debug/arbiterai_tests '--gtest_filter=UsageTest.*:ArbiterAITest.*:LocalImageEntryTest.*' --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/final-affected.xml
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_color=no --gtest_output=xml:/mm/task/usage-step3/final-full.xml
```

- Build: exit 0, all 87 Ninja actions completed. Existing ONNX assembly
  GNU-stack and llama API deprecation warnings remained.
- Affected suites: exit 0; all 24 tests passed, zero skips, 77 ms. This includes
  all eight `UsageTest.*` regressions.
- Full binary: exit 0; 1,361 tests from 198 suites, 1,037 passed, 324 skipped,
  zero failures/errors/disabled tests, 153.342 seconds.

Observed environment-dependent skips:

| Reason | Tests |
| --- | ---: |
| Missing optional model/adapter fixtures, including default vision files | 310 |
| `ARBITERAI_TEST_SERVER_URL` unset (live-server opt-in) | 6 |
| `ARBITERAI_NETWORK_TESTS` unset (Hugging Face opt-in) | 2 |
| Benchmark opt-ins unset | 6 |

Benchmark opt-ins were `SLOTS_BENCH`, `SPECULATIVE_BENCH`,
`SESSION_CACHE_BENCHMARK`, `PORTABLE_PREFIX_BENCHMARK` (one test each), and
`COLD_PREFILL_BENCHMARK` (two tests). The evidence archive's `final-skips.txt`
lists every skipped selector and its exact reported reason; `final-full.xml`
also retains them. None of the added tests skipped.

The step-3 archive contains `falsify.py` (the exact sequential mutation/build/test
recipe, with unconditional byte-for-byte restoration), `results.json`, all
individual/suite stdout/stderr/XML, `final-gates.py`, final gate logs/XML and the
skip listing. The mutation report above was derived from those observed XML
assertion messages and suite failures, not predicted.

After restoration, the production/test diff against the intended commits was
empty. Working and staged diffs were reviewed before committing this evidence;
no mutation, compiler instrumentation or extra production change is retained.
