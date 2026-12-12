# HTTP request limit regression evidence

## Step 1: shared gate and pinned httplib behavior

Recorded on 2026-12-12 in the project container. The tests use
`configureRequestLimits()` and `RequestLimitsServer`, with a 256-byte cap,
loopback sockets, finite client/server timeouts and orderly teardown. Real
server configuration/wiring belongs to step 2; broader upload compatibility and
user documentation belong to step 3.

The adapter is necessary for cpp-httplib 0.22.0: its pre-routing hook precedes
body reading, but a response `Connection: close` does not set the socket loop's
`connection_closed` flag. The closure mutation below actually executes the
pipelined handler despite that response header.

The pipeline fixture queues the second request while the first response's
logger waits on a bounded barrier, before reading the first response. Thus the
second request is available to the next socket-loop iteration, rather than
being swallowed by httplib's per-request read-ahead buffer.

For every mutation below:

1. Save `src/server/requestLimits.cpp` byte for byte.
2. Apply only the specified replacement.
3. Build with `cmake --build build/linux_x64_debug --target arbiterai_tests -j 4`.
4. Run the specified single test, then
   `./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.*'`.
5. Restore the saved file exactly before the next mutation.

Every reported single-test and mutated-suite command exited 1 with assertion
failures, after compiling successfully. “Also failed” lists the *other* tests
observed in that mutation's suite run. Names there share the
`RequestLimitsTest.` prefix.

```text
test: RequestLimitsTest.RejectsEveryTransferEncodingBeforeRouting
break: src/server/requestLimits.cpp:58, requestGate:
       if(req.has_header("Transfer-Encoding"))
       -> if(false && req.has_header("Transfer-Encoding"))
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.RejectsEveryTransferEncodingBeforeRouting'
failed with: chunked status expected 411, got 200 and body "x";
             unknown/empty TE expected 411, got no response (-1);
             TE+CL expected 411, got 200;
             duplicate TE expected 411, got 200;
             TE+br expected 411/length_required, got 415/unsupported_content_encoding;
             chunked GET /absent expected 411/length_required, got 404/http_error.
also failed: RefusesHeadersWithoutWaitingForAdvertisedBody,
             RefusalClosesSocketAndNeverRunsPipelinedRequest,
             DrainPrecedesLimitGateAndCountingEndsAfterRefusal.
```

```text
test: RequestLimitsTest.RejectsValidBrotliAndEveryNonIdentityEncoding
break: src/server/requestLimits.cpp:70, requestGate:
       if(!isIdentity(req.get_header_value("Content-Encoding", "", index)))
       -> if(false && !isIdentity(req.get_header_value("Content-Encoding", "", index)))
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.RejectsValidBrotliAndEveryNonIdentityEncoding'
failed with: valid br expected 415, got 200 and decoded body "hello";
             empty/list/duplicate-header cases also returned 200;
             gzip expected unsupported_content_encoding, got http_error.
also failed: RefusesHeadersWithoutWaitingForAdvertisedBody,
             RefusalClosesSocketAndNeverRunsPipelinedRequest.
```

```text
test: RequestLimitsTest.AcceptsIdentityTokensIncludingDuplicates
break: src/server/requestLimits.cpp:46, isIdentity:
       if(end==std::string::npos) return true;
       -> if(end==std::string::npos) return false;
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.AcceptsIdentityTokensIncludingDuplicates'
failed with: each identity, mixed-case/OWS, duplicate and identity-list case
             expected 200/"plain body", got 415 and unsupported_content_encoding JSON.
also failed: none.
```

```text
test: RequestLimitsTest.RefusesHeadersWithoutWaitingForAdvertisedBody
break: src/server/requestLimits.cpp:58, requestGate:
       if(req.has_header("Transfer-Encoding"))
       -> if(false && req.has_header("Transfer-Encoding"))
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.RefusesHeadersWithoutWaitingForAdvertisedBody'
failed with: headers-only TE+CL expected status 411, got no response (-1);
             expected closed=true, got false at the 750 ms client deadline.
also failed: RejectsEveryTransferEncodingBeforeRouting,
             RefusalClosesSocketAndNeverRunsPipelinedRequest,
             DrainPrecedesLimitGateAndCountingEndsAfterRefusal.
```

```text
test: RequestLimitsTest.RefusalClosesSocketAndNeverRunsPipelinedRequest
break: src/server/requestLimits.cpp:101, process_and_close_socket callback:
       connectionClosed=connectionClosed||s_closeAfterResponse;
       -> connectionClosed=connectionClosed;
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.RefusalClosesSocketAndNeverRunsPipelinedRequest'
failed with: both TE and br expected closed=true, got false;
             expected secondRequests=0, got 1;
             SECOND_REQUEST_EXECUTED appeared at byte offsets 401 and 407.
             The original 411/415 JSON and Connection: close header were still present.
also failed: RefusesHeadersWithoutWaitingForAdvertisedBody,
             DrainPrecedesLimitGateAndCountingEndsAfterRefusal.
```

```text
test: RequestLimitsTest.DeclaredOversizeIsDiscardedWithoutRetainingBody
break: src/server/requestLimits.cpp:111, configureRequestLimits:
       server.set_payload_max_length(byteLimit);
       -> server.set_payload_max_length(byteLimit+1);
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.DeclaredOversizeIsDiscardedWithoutRetainingBody'
failed with: the 257-byte body expected 413, got 200;
             expected a JSON object, got the echoed 257 "x" bytes.
also failed: none.
```

This test also pins httplib's discard behavior: after sending only 128 of the
257 declared bytes it receives no response within 750 ms; after sending the
remaining 129 bytes it receives 413. The logger observes `(req.body.size(),
req.files.size()) == (0, 0)`. The exact error type/code/message are asserted:
`invalid_request_error`, `request_too_large`, and
`Request body exceeds the configured limit of 256 bytes (max_request_body_mb).`
No third-party reader was modified and no RSS equality or large fixture was used.

```text
test: RequestLimitsTest.EmptyClientErrorsBecomeJsonAndPopulatedErrorsSurvive
break: src/server/requestLimits.cpp:125, generic empty-4xx error branch:
       setRequestError(res, httplib::status_message(res.status), "http_error");
       -> (void)res;
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.EmptyClientErrorsBecomeJsonAndPopulatedErrorsSurvive'
failed with: empty 400 and 404 expected JSON objects, got empty bodies;
             expected Content-Type application/json, got an absent header.
also failed: none.
```

The same test was separately falsified for preservation of populated errors:

```text
test: RequestLimitsTest.EmptyClientErrorsBecomeJsonAndPopulatedErrorsSurvive
break: src/server/requestLimits.cpp:114, error-handler early return:
       || !res.body.empty()
       -> || (!res.body.empty() && res.status!=409)
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.EmptyClientErrorsBecomeJsonAndPopulatedErrorsSurvive'
failed with: expected {"route":"own error"}, got the http_error/Conflict envelope;
             expected application/problem+json, got application/json.
also failed: none.
```

And separately for preserving 5xx behavior:

```text
test: RequestLimitsTest.EmptyClientErrorsBecomeJsonAndPopulatedErrorsSurvive
break: src/server/requestLimits.cpp:114, error-handler early return:
       res.status>=500 -> res.status>500
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.EmptyClientErrorsBecomeJsonAndPopulatedErrorsSurvive'
failed with: serverError->body.empty() expected true, got false for status 500.
also failed: none.
```

The baseline also preserves a populated 422 content-provider response, including
its original `text/plain` content type.

```text
test: RequestLimitsTest.SharedBodylessWorkaroundKeepsRestActionsWorking
break: src/server/requestLimits.cpp:140, compatibility condition:
       if((req.method=="POST" || req.method=="PUT" || req.method=="DELETE")
       -> if(false && (req.method=="POST" || req.method=="PUT" || req.method=="DELETE")
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.SharedBodylessWorkaroundKeepsRestActionsWorking'
failed with: POST and PUT expected status 200/"action reached", got no response (-1)/"";
             handler Content-Length assertions expected "0", got "".
also failed: none.
```

```text
test: RequestLimitsTest.DrainPrecedesLimitGateAndCountingEndsAfterRefusal
break: src/server/requestLimits.cpp:134, composed drain condition:
       if(drainController && drainController->gate
       -> if(false && drainController && drainController->gate
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.DrainPrecedesLimitGateAndCountingEndsAfterRefusal'
failed with: draining expected 503/server_error/server_shutting_down,
             got 411/invalid_request_error/length_required.
also failed: none.
```

Every new test has a production-branch mutation above. The embedded check that
the nine-byte Brotli fixture decodes to `hello` only validates a library fixture;
there is no production branch to falsify for that assertion itself.

Every mutation restored its saved source byte for byte, with a checked SHA-256.
After making the error handler explicitly return `Unhandled` for untouched
responses, its three error-response mutations were repeated on that final form.

Final validation after restoring all mutations:

- `./build.sh` passed (including the server and test targets).
- `./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.*:DrainControllerTest.*'`
  passed all 15 tests: nine request-limit tests and all six existing drain tests.
- `git diff --cached --check` passed.

The full project test suite and startup/config/upload coverage remain for the
later task steps. No model was loaded, downloaded or required for this step.
