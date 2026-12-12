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

## Step 2: startup configuration and real server wiring

The real server now uses `RequestLimitsServer` and calls
`configureRequestLimits()` before registering routes. `registerRoutes()` no
longer overwrites that pre-routing hook. Drain counting/logger attachment,
the framing/encoding gate, and the missing-length workaround therefore use the
same composition exercised by the loopback tests.

`parseRequestBodyLimit()` is the production parser called immediately after
reading startup JSON, before settings extraction or initialization. Tests cover
the default, signed/unsigned positive overrides, the largest representable byte
limit, every rejected JSON type, zero/negative values, and multiplication/input
overflow. No large body is allocated for those numeric boundary tests.

The CLI regression uses the built server in bounded child processes, in normal
and `--self-test` modes, with an owned temporary local mock config, config sync
and release checks disabled, and a 5-second kill/wait deadline. Invalid config
must exit with a diagnostic naming the key before logging, storage, model
initialization or listener startup. The mock fixture makes a removed guard
reach normal startup and makes the self-test succeed, instead of failing later
because the fixture has no valid model config. No model weights are required,
loaded or downloaded. This process test is POSIX-only; the shared parser and
loopback boundary tests are platform-independent in intent.

The HTTP tests inject 256 bytes, accept exactly that amount on all seven routed
methods (HEAD dispatches through GET), and require 413 at 257 bytes on `/health`
and an unmatched path on those methods. HEAD retains HTTP's body-free response
semantics; the other methods assert the JSON type, code and exact limit message.
A separate same-socket test verifies that a fully discarded oversize entity does
not contaminate the next request.

For every mutation below, save the named file byte for byte, apply only the
listed replacement(s), build `arbiterai_tests` (which also builds the server),
run the single command, and then run the combined suite:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.*:RequestLimitsConfigTest.*:RequestLimitsStartupTest.*'
```

Build command: `mm run --lock build -- cmake --build build/linux_x64_debug --target arbiterai_tests -j 4`.
Startup-mutation runs use `mm run --lock gpu --` around the test command because
removing early validation can reach hardware detection. A GPU lock was also
requested for the zero-value startup mutation. This host reported those resource
names as unmanaged. All nine unique mutations compiled, every single and suite
run exited 1 at assertions, and every source restoration was checked by SHA-256.
The zero mutation was repeated after strengthening the mock startup fixture.
“Also failed” below is read from the suite output, excluding the selected test.

```text
test: RequestLimitsConfigTest.DefaultIs32Mebibytes
break: src/server/requestLimits.cpp:59
       uint64_t megabytes=32;
       -> uint64_t megabytes=31;
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsConfigTest.DefaultIs32Mebibytes'
failed with: expected 33554432 bytes (32 MiB), got 32505856 (31 MiB).
also failed: none
```

```text
test: RequestLimitsConfigTest.AcceptsPositiveIntegersWithCheckedByteConversion
break: src/server/requestLimits.cpp:75
       byteLimit=static_cast<size_t>(megabytes)*bytesPerMb;
       -> byteLimit=size_t(32)*bytesPerMb;
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsConfigTest.AcceptsPositiveIntegersWithCheckedByteConversion'
failed with: for 1 MiB expected 1048576 bytes, got 33554432; for 7 MiB expected 7340032, got 33554432; largest accepted override expected 18446744073708503040, got 33554432; signed 3 MiB expected 3145728, got 33554432.
also failed: none
```

```text
test: RequestLimitsConfigTest.RejectsNonpositiveNonintegerAndOverflowValues
break: src/server/requestLimits.cpp:63
       !value.is_number_integer()
       -> !value.is_number()
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsConfigTest.RejectsNonpositiveNonintegerAndOverflowValues'
failed with: for 1.5 and 32.0, expected parse=false and unchanged output 123, got true and 1048576 / 33554432 bytes; expected a diagnostic naming max_request_body_mb, got an empty diagnostic.
also failed: none
```

```text
test: RequestLimitsConfigTest.RejectsNonpositiveNonintegerAndOverflowValues
break: src/server/requestLimits.cpp:63
       value.get<int64_t>()<=0
       -> value.get<int64_t>()<0
break: src/server/requestLimits.cpp:69
       megabytes==0 || megabytes>
       -> megabytes>
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsConfigTest.RejectsNonpositiveNonintegerAndOverflowValues'
failed with: for zero, expected parse=false and unchanged output 123, got true and 0 bytes; expected a diagnostic naming max_request_body_mb, got an empty diagnostic.
also failed: RequestLimitsStartupTest.InvalidConfigFailsNormalAndSelfTestBeforeInitialization
```

```text
test: RequestLimitsConfigTest.RejectsNonpositiveNonintegerAndOverflowValues
break: src/server/requestLimits.cpp:69
       megabytes==0 || megabytes>std::numeric_limits<size_t>::max()/bytesPerMb
       -> megabytes==0
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsConfigTest.RejectsNonpositiveNonintegerAndOverflowValues'
failed with: for 17592186044416 MiB, expected parse=false and unchanged output 123, got true and 0 bytes after wraparound; uint64 max was also admitted; the diagnostic was empty.
also failed: none
```

```text
test: RequestLimitsTest.ExactCapReachesHandlersOnEveryMethod
break: src/server/requestLimits.cpp:137
       server.set_payload_max_length(byteLimit);
       -> server.set_payload_max_length(byteLimit-1);
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.ExactCapReachesHandlersOnEveryMethod'
failed with: for every routed method, expected status 200, got 413; expected 7 handler calls, got 0; non-HEAD responses contained the JSON request_too_large error instead of "accepted exact cap".
also failed: none
```

```text
test: RequestLimitsTest.CapPlusOneIsJson413OnEveryMethodAndUnknownPath
break: src/server/requestLimits.cpp:137
       server.set_payload_max_length(byteLimit);
       -> server.set_payload_max_length(byteLimit+1);
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.CapPlusOneIsJson413OnEveryMethodAndUnknownPath'
failed with: GET /health with 257 bytes expected status 413, got 200 and 257 x bytes; expected a JSON object, got non-JSON. The assertion fails before proceeding to later loop cases.
also failed: RequestLimitsTest.DeclaredOversizeIsDiscardedWithoutRetainingBody, RequestLimitsTest.DiscardedOversizeAllowsCleanConnectionReuse
```

```text
test: RequestLimitsTest.DiscardedOversizeAllowsCleanConnectionReuse
break: src/server/requestLimits.cpp:127
       connectionClosed=connectionClosed||s_closeAfterResponse;
       -> connectionClosed=true;
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.DiscardedOversizeAllowsCleanConnectionReuse'
failed with: expected first.closed=false, got true; second response expected status 200/body "new", got -1/empty.
also failed: none
```

```text
test: RequestLimitsStartupTest.InvalidConfigFailsNormalAndSelfTestBeforeInitialization
break: src/server/main.cpp:800
       if(!arbiterAI::server::parseRequestBodyLimit(cfg, requestBodyLimit, requestBodyLimitError))
       -> if(false && !arbiterAI::server::parseRequestBodyLimit(cfg, requestBodyLimit, requestBodyLimitError))
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsStartupTest.InvalidConfigFailsNormalAndSelfTestBeforeInitialization'
failed with: normal startup expected the child to exit before the 5-second deadline, got waited=0 and killed the child; expected no "Loaded config from:" / "Starting server on" output and no created models/log directories, got all of them. --self-test expected a nonzero exit, got 0 with "self-test passed: 1 model configs, 0 GPU(s)"; expected Error: max_request_body_mb, got no such diagnostic.
also failed: none
```

All seven added tests have assertion-level falsification above; no new test
needs a framework/schema/constant exemption (even the default constant was
mutated). The original step-1 tests and their earlier evidence are unchanged.

Final validation after restoring every mutation:

- `./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.*:RequestLimitsConfigTest.*:RequestLimitsStartupTest.*:DrainControllerTest.*'`
  passed all 22 tests, including all six existing drain tests.
- `mm run --lock build -- ./build.sh` passed the normal project build.
- `mm run --lock gpu -- env -u ARBITERAI_TEST_SERVER_URL ./build/linux_x64_debug/arbiterai_tests`
  exited 0: 831 tests, 695 passed, 136 skipped for unavailable optional models or
  integrations, no failures.

Raw mutation single/suite logs, the runners, restoration checks and final build/
test logs are retained in the step-2 evidence attachment on task #1060.
Upload compatibility coverage and the user-facing configuration/request-limit
documentation remain step 3.

## Step 3: JSON and multipart compatibility and user documentation

Recorded on 2026-12-12 in the project container. All three new tests use the
production `configureRequestLimits()` and `RequestLimitsServer`, loopback-only
servers and finite client/server deadlines. The JSON test sends the repository's
`cpr::Post` / `cpr::Body` shape, checks the finite Content-Length and exact JSON,
and separately verifies an identity request with Accept-Encoding: br receives
a Brotli response which httplib decodes back to the original JSON. The multipart
test sends the provider's actual `cpr::Multipart` / `cpr::Buffer` shape and checks
the model field, filename and all nine binary bytes (including NUL, FF and CRLF).
Neither test loads a model or contacts an external server.

The fixed multipart fixture is a **195-byte complete serialized entity** holding
nine file bytes plus a model field, boundaries and part headers. Its exact same
wire bytes pass with a 195-byte cap, fail with a 194-byte cap (despite the file
alone fitting), and pass after raising the cap to 259 bytes. This pins whole
entity counting rather than a file-size allowance. Existing identity duplicate/
whitespace and bodyless POST/PUT/DELETE tests remain unchanged; their rejecting
mutation recipes are recorded in step 1 and they pass in final validation.

For each mutation below, save `src/server/requestLimits.cpp` byte for byte,
apply only the specified change, build with:

```sh
mm run --lock build -- cmake --build build/linux_x64_debug --target arbiterai_tests -j 4
```

Run each listed single-test command, then run:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.*:RequestLimitsConfigTest.*:RequestLimitsStartupTest.*'
```

Every build passed; all four single-test runs and all three suite runs exited 1
at the assertions below. After each mutation the saved source was restored
exactly and checked against SHA-256
`7fc9d7499a891648e7751ef840dae4b126076eb7fe2db2213c6b5d65f0c304e7`.
The temporary rejection deliberately targets Content-Type acceptance, to
falsify compatibility rather than merely deleting a rejection guard.

```text
test: RequestLimitsTest.AcceptsCprJsonAndCompressedResponse
break: src/server/requestLimits.cpp:84, insert at the start of requestGate,
       immediately before if(req.has_header("Transfer-Encoding")):
       if(req.get_header_value("Content-Type").find("application/json") == 0)
       {
           res.status=415;
           res.set_content("mutated rejection", "text/plain");
           return httplib::Server::HandlerResponse::Handled;
       }
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.AcceptsCprJsonAndCompressedResponse'
failed with: cpr reply.status_code and compressed->status expected 200, got 415;
             reply.text and compressed->body expected the original JSON,
             got "mutated rejection".
also failed: RequestLimitsTest.AcceptsIdentityTokensIncludingDuplicates
```

```text
test: RequestLimitsTest.AcceptsCprMultipartAudioWithBinaryFileAndModel
break: src/server/requestLimits.cpp:84, insert at the start of requestGate,
       immediately before if(req.has_header("Transfer-Encoding")):
       if(req.get_header_value("Content-Type").find("multipart/form-data") == 0)
       {
           res.status=415;
           res.set_content("mutated rejection", "text/plain");
           return httplib::Server::HandlerResponse::Handled;
       }
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.AcceptsCprMultipartAudioWithBinaryFileAndModel'
failed with: reply.status_code expected 200, got 415;
             reply.text expected "transcription reached", got "mutated rejection".
also failed: RequestLimitsTest.MultipartCapCountsCompleteEntityAndRaisingCapAdmitsSameUpload
```

```text
test: RequestLimitsTest.MultipartCapCountsCompleteEntityAndRaisingCapAdmitsSameUpload
break: src/server/requestLimits.cpp:84, same multipart Content-Type rejection
       insertion as the preceding block (all six lines, no other changes).
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.MultipartCapCountsCompleteEntityAndRaisingCapAdmitsSameUpload'
failed with: at cap 195, status expected 200, got 415; body expected
             "upload reached", got "mutated rejection"; handler count expected 1,
             got 0. At cap 194, expected 413 and an object error envelope, got
             415 and a non-JSON body. This is the acceptance/rejecting mutation.
also failed: RequestLimitsTest.AcceptsCprMultipartAudioWithBinaryFileAndModel
```

```text
test: RequestLimitsTest.MultipartCapCountsCompleteEntityAndRaisingCapAdmitsSameUpload
break: src/server/requestLimits.cpp:137, configureRequestLimits:
       server.set_payload_max_length(byteLimit);
       -> server.set_payload_max_length(byteLimit+1);
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.MultipartCapCountsCompleteEntityAndRaisingCapAdmitsSameUpload'
failed with: at cap 194, status expected 413, got 200;
             handler count expected 0, got 1; expected an object error envelope,
             got the non-JSON "upload reached" body. This independently falsifies
             the whole-entity refusal boundary.
also failed: RequestLimitsTest.CapPlusOneIsJson413OnEveryMethodAndUnknownPath,
             RequestLimitsTest.DiscardedOversizeAllowsCleanConnectionReuse,
             RequestLimitsTest.DeclaredOversizeIsDiscardedWithoutRetainingBody
```

All added tests have assertion-level falsification; none needs a framework,
schema or constant exemption. The user documentation and example now include
`max_request_body_mb`, the 1024*1024 byte unit, restart and startup validation,
every-method/path coverage, JSON 411/413/415 errors, identity support, multipart/
base64/JSON overhead and raising the cap for longer audio. The existing 20 MiB
per-image encoded-data limit remains separate.

Final validation after restoring all mutations:

- `mm run --lock build -- ./build.sh` passed the normal project build.
- `./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.*:RequestLimitsConfigTest.*:RequestLimitsStartupTest.*:DrainControllerTest.*'`
  passed all 25 tests, including the six existing drain tests.
- `mm run --lock gpu -- env -u ARBITERAI_TEST_SERVER_URL ./build/linux_x64_debug/arbiterai_tests`
  exited 0: 834 tests, 698 passed, 136 optional skips, no failures.
- `node .github/scripts/mergedPrsSinceTag.test.js` passed all release-script checks.
- `python3 -m json.tool examples/server_config.json` and `git diff --check` passed.

Build/GPU locks were requested through `mm run`; this host reported both names
as unmanaged. Raw single/suite mutation logs, the replay runner, restoration
hashes and final build/test logs are retained in the step-3 evidence attachment
on task #1060. No UI or rendering behavior changed, so there are no screenshots.
All three original task steps were implemented and validated before review.

## Review correction: PATCH without Content-Length

The review found that cpp-httplib 0.22.0's `expect_content()` always reads
PATCH, and its missing-length reader does not consult `payload_max_length`.
The shared gate now refuses this framing with JSON 411 / `length_required`
before reading, using the existing actual-close mechanism. POST/PUT/DELETE
retain their shared zero-length compatibility workaround. PATCH with a declared
length still uses httplib's bounded reader.

Three bounded regressions were added on 2026-12-12. They use the production
setup, a 256-byte cap, the existing deadline-controlled sockets, and known
`/patch` and unmatched `/absent` paths. The finite-body fixture sends only 257
bytes; when a broken guard fails to reply, it shuts down the write half and
reads again so the EOF reader finishes and the logger exposes retained bytes.
The pipeline test queues its second request at the response logger barrier,
avoiding httplib read-ahead masking a missing connection close.

Each mutation below compiled successfully using:

```sh
mm run --lock build -- cmake --build build/linux_x64_debug --target arbiterai_tests -j 4
```

Each selected test ran alone, followed by this complete relevant suite with
the same mutation still present:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.*:RequestLimitsConfigTest.*:RequestLimitsStartupTest.*:DrainControllerTest.*'
```

All listed single and mutated-suite runs exited 1 at assertions. The guard
mutation's suite failed three of 28 tests; the close mutation's suite failed
two of 28. “Also failed” below lists the other failures actually observed.

```text
test: RequestLimitsTest.RejectsMissingLengthPatchBeforeBodyOnKnownAndUnknownPaths
break: src/server/requestLimits.cpp:107
       if(req.method=="PATCH" && !req.has_header("Content-Length"))
       -> if(false && req.method=="PATCH" && !req.has_header("Content-Length"))
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.RejectsMissingLengthPatchBeforeBodyOnKnownAndUnknownPaths'
failed with: on both /patch and /absent, expected status 411, got -1
             (no response); expected reply.closed=true, got false;
             expected a JSON object, got no body.
also failed: RequestLimitsTest.MissingLengthPatchNeverRetainsFiniteOverLimitBody;
             RequestLimitsTest.MissingLengthPatchRefusalClosesBeforePipelinedRequest
             (its bounded logger barrier timed out; this is not claimed as
             that test's falsification).
```

```text
test: RequestLimitsTest.MissingLengthPatchNeverRetainsFiniteOverLimitBody
break: src/server/requestLimits.cpp:107
       if(req.method=="PATCH" && !req.has_header("Content-Length"))
       -> if(false && req.method=="PATCH" && !req.has_header("Content-Length"))
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.MissingLengthPatchNeverRetainsFiniteOverLimitBody'
failed with: on both paths, expected retained req.body size 0, got 257
             under a 256-byte cap; expected handler calls 0, got 1;
             expected status 411/closed=true, got -1/false and no JSON.
also failed: RequestLimitsTest.RejectsMissingLengthPatchBeforeBodyOnKnownAndUnknownPaths;
             RequestLimitsTest.MissingLengthPatchRefusalClosesBeforePipelinedRequest
             (bounded logger barrier timed out).
```

```text
test: RequestLimitsTest.MissingLengthPatchRefusalClosesBeforePipelinedRequest
break: src/server/requestLimits.cpp:112, only in the missing-length PATCH branch:
       s_closeAfterResponse=true; -> s_closeAfterResponse=false;
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='RequestLimitsTest.MissingLengthPatchRefusalClosesBeforePipelinedRequest'
failed with: expected reply.closed=true, got false; expected secondRequests=0,
             got 1; expected SECOND_REQUEST_EXECUTED absent, found at offset 376.
             The first response still had status 411, valid length_required JSON
             and Connection: close, followed by the pipelined handler's 200.
also failed: RequestLimitsTest.RejectsMissingLengthPatchBeforeBodyOnKnownAndUnknownPaths.
```

Before each mutation the production source was saved, then restored exactly
and compared byte for byte. Both restoration SHA-256 records are
`8a86a5b63e4fa09abc89d6ce36af0d4e481d9b9153b350947082e8fbea9d7160`.
All three tests have assertion-level falsification; no exceptions are needed.
The initial pre-implementation runs also observed the missing refusal and
257-byte retention. An initial finite-body fixture half-closed before reading,
which can suppress httplib's response even with the guard; that fixture was
corrected and both final guard mutation runs above repeated.

Final validation after exact restoration:

- `mm run --lock build -- ./build.sh` passed.
- The relevant suite command above passed all 28 tests, including drain tests.
- `mm run --lock gpu -- env -u ARBITERAI_TEST_SERVER_URL ./build/linux_x64_debug/arbiterai_tests`
  exited 0: 837 tests, 701 passed, 136 optional skips, no failures.
- `node .github/scripts/mergedPrsSinceTag.test.js`, example JSON validation,
  and staged/unstaged diff checks passed.

Build/GPU locks were requested; this host reported those names as unmanaged.
Raw single/suite mutation logs, restoration hashes and final validation logs
are in the PATCH review-correction evidence attachment on task #1060.
This is a server-only change with no UI/rendering result to capture.
