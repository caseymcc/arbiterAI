# Overlay port incremental build evidence (task #1053)

Verified on Linux on 2026-12-12 with llama, VibeVoice and the web dashboard enabled.
All experiments retained `build/linux_x64_debug` and its `dashboard/native` and
`dashboard/wasm` trees. After each measured edit the next operation was a normal
`./build.sh`: no tree deletion, explicit configure, manifest-root edit or build-script
change. Between isolated content cases, original bytes were restored and another
normal build settled that restoration.

Commands were captured with:

```sh
mm run --lock builder -- /mm/task/step2/run-case.sh 01-portfile
```

The archived `run-case.sh` runs `./build.sh` with stdout/stderr capture, then
copies the three trees' installation logs, installed statuses and Ninja input rules.

The active project skill specifies no hardware lock for CPU builds/tests on this
host. Every build/test command used `mm run`; the worker reported the requested
`builder` and `gpu` locks unmanaged here (no managed lock was held).
Full command scripts, stdout/stderr, per-tree `vcpkg-manifest-install.log`, installed
status/ABI records, generated headers and `RERUN_CMAKE` input rules accompany task
#1053 as `step1-evidence.tar.gz` and `step2-evidence.tar.gz`.

## Existing-tree failure and graph inputs

Before the tracking change, appending a harmless **content** comment to installed
`vibevoice-cpp/portfile.cmake` and running `./build.sh` succeeded without CMake
regeneration or vcpkg installation. The Ninja graph, manifest-install log, installed
status and `debug/lib/libvibevoice.a` retained both their SHA256 and timestamp.
All three `build build.ninja: RERUN_CMAKE` rules contained zero overlay inputs.
See the step 1 archive for the before/after snapshots and unchanged-code log.

After commit `9e1754c`, the existing trees regenerated normally from their changed
CMakeLists files. The rules contain 23 main overlay files and three files in **each**
dashboard tree. Main inputs include all portfiles, manifests and patches, including
`llama-cpp/vcpkg.json`, the preserved `json-schema-validator` overlay, and inactive
ports. Each dashboard rule contains `gweni/portfile.cmake`, `gweni/vcpkg.json` and
`gweni/usage`. The checked recursive globs are also recorded in the archive.

## Isolated content edits

Each of these cases printed `Re-running CMake`, `-- Running vcpkg install`,
`Building vibevoice-cpp` and successful application links, including
`Linking CXX executable arbiterAI-server`. Their manifest-install logs record:

| Case / temporary edit | VibeVoice package ABI (prefix) |
| --- | --- |
| Original and every restoration | `5328fde912c3` |
| `01-portfile`: appended CMake comment | `f153f3511430` |
| `03-patch-only`: patch commit-message text; unchanged valid hunks | `cde523f225b4` |
| `05-manifest-only`: JSON description text only | `5854dbbc7823` |

These were actual ABI changes and dependency rebuilds, not timestamp touches.
Cases 02, 04 and 06 restore and settle each edit before the next case.

## Additions and removals

| Cases | Change | Result / overlay input counts |
| --- | --- | --- |
| 07 / 08 | Add/remove a file in inactive `orpheus-engine` | Main regenerates and installs; 23 → 24 → 23 |
| 09 / 10 | Add/remove a valid new `picosha2` overlay | Main regenerates and installs; 23 → 25 → 23 |
| 13 / 14 | Add/remove a file in dashboard `gweni` | Both dashboards regenerate and install; each 3 → 4 → 3 |

The new `picosha2` overlay copied `/opt/vcpkg/ports/picosha2` at the installed baseline
version `1.0.1`, retaining its source pin, and added a harmless portfile comment.
vcpkg reported `installing overlay port from here` under the new directory and built ABI
`07d8ec3c924a`; removing it restored baseline ABI `2d51798c1bb7` from cache.
The root `vcpkg.json` SHA256 before and after the structural experiments was
`76eec01797b0f6831fc2eaf4e1fd9fcabde632a6f2d75d811b08b65371f201cd`.
Every outer build completed successfully.

## Both dashboard sub-builds

Case 11 appended a harmless comment to shared `gweni/portfile.cmake`, then ran only
the normal outer `./build.sh`. Both ExternalProjects printed `Re-running CMake`
and `Running vcpkg install`, rebuilt `gweni` with changed ABIs, and linked their
wasm/native applications. The outer server/test links also succeeded. Case 12
restored and settled the portfile. Cases 13/14 repeat successful outer builds for
file addition/removal; both regenerate without a dashboard manifest edit.

| Dashboard | Original/restored gweni ABI (prefix) | Content-edit ABI (prefix) |
| --- | --- | --- |
| native | `3a25991d9b1a` | `a791c30e5ff7` |
| wasm | `9b63869e3a52` | `d51f46dca001` |

## Llama JSON-only version refresh

Case 15 first settled a temporary valid fixture: replace `REF b${VERSION}` with
`REF b12977` in the portfile, retaining the original SHA512. Case 16 then changed
**only** `llama-cpp/vcpkg.json`'s version from `12977` to `12978` and ran `./build.sh`.
Snapshots of all overlay files and root/dashboard manifests/CMakeLists confirm
that the only changed input was that JSON file. No manual configure intervened.

The build regenerated, ran vcpkg installation against the same valid source
release and updated `generated/arbiterAI/version.h`:

```cpp
// Before the JSON-only edit
#define ARBITERAI_LLAMACPP_BUILD "12977"
// After the JSON-only edit
#define ARBITERAI_LLAMACPP_BUILD "12978"
```

The application linked successfully. Case 17 restored both original port files
and the header returned to `12977`; no dependency version or pin change is shipped.

## Settled unchanged builds and final checks

Cases 18/19 ran `./build.sh` after restoring **all** experimental inputs, then
repeated it unchanged. The second build contained no CMake regeneration, vcpkg
installation, C++ compilation or linking. SHA256 **and** nanosecond timestamps
remained identical for all three Ninja graphs, install logs and installed statuses,
the generated version header, VibeVoice library, main server/tests and dashboard
native/wasm outputs. Existing build-info/ExternalProject/resource-mirroring steps
still ran as before.

```sh
ninja -C build/linux_x64_debug/dashboard/wasm
ninja -C build/linux_x64_debug/dashboard/native dashboard_core
# Both: ninja: no work to do.
./build/linux_x64_debug/arbiterai_tests
./build/linux_x64_debug/dashboard/native/dashboard_tests --shots /mm/task/step2/dashboard-shots
```

Main suite: **738 passed, 137 skipped** (875 tests / 118 suites, exit 0).
Dashboard suite: **130 passed** (9 suites, exit 0). Optional integration skips are
listed in the full main-test log; no test failed.

No automated regression test was added or changed. These build-graph experiments
use the task's explicit exemption from gtest falsification; the existing full test
suites are final validation. Original overlay bytes were checked against saved
copies, all temporary additions were removed, and `git diff --check` passed.

## CI cache inputs

The checked expression preserves dashboard/manifests and the restore prefix:

```yaml
key: ${{ runner.os }}-vcpkg-${{ hashFiles('vcpkg.json', 'vcpkg/custom_ports/**', 'src/dashboard/vcpkg*.json', 'src/dashboard/ports/**') }}
restore-keys: |
  ${{ runner.os }}-vcpkg-
```

A local check enumerated every matched file (all 23 main overlay files included)
and hashed their sorted content digests. With all other input bytes held constant,
the portfile comment from case 01 changed that digest:

- Original: `de3c726b09e5d7e0d448e9c810d97be49972f2775018732a060ccd69f3821259`
- Portfile content edit: `08af8dd6efe1b011b2315098231d8be07a25126964eb62ce1e3fc1185ea862e2`

The archive contains the exact input list, digest algorithm and script. This is a
local content-set check; no remote workflow execution is claimed.
