# Configuration checkout regression evidence

Task #1048, December 12, 2026. The step 1 results below were recorded before adding
the gitfile protection. At that point production
`src/arbiterAI/configDownloader.cpp` was unchanged from
`e979fc31c929c12429c65d0a3cc1eeef1f4d5b94`. Step 2 results follow at the end.

The commands below run directly inside the master-mind project container. Outside
that container, prefix them with `./runDocker.sh`.

## Fixture and baseline

`tests/configDownloaderTests.cpp` creates an exclusively owned temporary root
named `arbiterai-config-downloader-*`. Git CLI creates real commits A and B in a
local repository; ConfigDownloader uses local transport. No daemon, port, GitHub
access, shared temporary repository or process-wide cleanup is involved.

The submodule layout is made with `git submodule add` and
`git submodule absorbgitdirs`. The linked layout is made with
`git worktree add --detach`. Both start with a clone at A and `origin/main` at A,
then acquire a staged tracked edit and an unstaged tracked model edit before the
remote advances to B. Refresh tests synchronize while the cache still has a
normal `.git` directory, then convert it, exercising refresh independently of
initialization.

Assertions compare HEAD, `origin/main`, FETCH_HEAD existence/content, all Git
metadata (including index and reflogs), and all working files. They also read the
cached model and GPU rules as JSON. The standalone case proves clone, A-to-B
refresh, forced repair of dirty tracked files, tag selection and SHA selection.

Build:

```sh
./build.sh
```

Result: exit 0, default debug build, including llama, VibeVoice, Sherpa and web
dashboard. The initially empty dependency cache required downloads during the
build; runtime downloader tests use only their owned local repositories. Offline
full-suite validation belongs to step 5.

Containing-file command, used for every baseline regression below:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigDownloaderTest.*:OwnedLayouts/ConfigDownloaderGitfileTest.*'
```

Observed: exit 1, five tests ran, four regressions failed and the standalone test
passed. Every regression also ran alone with the command in its record. The
fixture completed normally in all cases; these are assertion failures.

## Observed falsifications

### Initialize: submodule

```text
test: OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule
break: none; unchanged initialize at src/arbiterAI/configDownloader.cpp:23-36 fetches and force-checks out the gitfile repository
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule'
failed with:
  configDownloaderTests.cpp:264 expected FallbackToCache (5), got Success (1)
  :227/:228 expected HEAD and origin/main = A (21c5aaead4bec45d25942fe8ad584cb550e15b1d),
    got B (71a2b4632cb83470aa10da99c3b692a6a2057aff)
  :236 expected FETCH_HEAD absent, got newly created FETCH_HEAD
  :243/:244 expected identical Git metadata and working files, got changed snapshots
  :245 expected dirty-local-model, got fixture-b
  :246 expected "staged edit\n", got "original\n"
  :248 expected parsed cached model dirty-local-model, got fixture-b
also failed in containing-file run:
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree
```

### Initialize: linked worktree

```text
test: OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree
break: none; unchanged initialize at src/arbiterAI/configDownloader.cpp:23-36 fetches and force-checks out the gitfile repository
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree'
failed with:
  configDownloaderTests.cpp:264 expected FallbackToCache (5), got Success (1)
  :227/:228 expected HEAD and origin/main = A (21c5aaead4bec45d25942fe8ad584cb550e15b1d),
    got B (71a2b4632cb83470aa10da99c3b692a6a2057aff)
  :236 expected FETCH_HEAD absent, got newly created worktrees/cache/FETCH_HEAD
  :243/:244 expected identical Git metadata and working files, got changed snapshots
  :245 expected dirty-local-model, got fixture-b
  :246 expected "staged edit\n", got "original\n"
  :248 expected parsed cached model dirty-local-model, got fixture-b
also failed in containing-file run:
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree
```

### Refresh after conversion: submodule

```text
test: OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule
break: none; unchanged refresh at src/arbiterAI/configDownloader.cpp:77-80 fetches and force-checks out the converted repository
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule'
failed with:
  configDownloaderTests.cpp:280 expected FallbackToCache (5), got Success (1)
  :227/:228 expected HEAD and origin/main = A (21c5aaead4bec45d25942fe8ad584cb550e15b1d),
    got B (71a2b4632cb83470aa10da99c3b692a6a2057aff)
  :239 expected unchanged FETCH_HEAD at A, got FETCH_HEAD at B
  :243/:244 expected identical Git metadata and working files, got changed snapshots
  :245 expected dirty-local-model, got fixture-b
  :246 expected "staged edit\n", got "original\n"
  :248 expected parsed cached model dirty-local-model, got fixture-b
also failed in containing-file run:
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree
```

### Refresh after conversion: linked worktree

```text
test: OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree
break: none; unchanged refresh at src/arbiterAI/configDownloader.cpp:77-80 fetches and force-checks out the converted repository
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree'
failed with:
  configDownloaderTests.cpp:280 expected FallbackToCache (5), got Success (1)
  :227/:228 expected HEAD and origin/main = A (21c5aaead4bec45d25942fe8ad584cb550e15b1d),
    got B (71a2b4632cb83470aa10da99c3b692a6a2057aff)
  :236 expected FETCH_HEAD absent, got newly created worktrees/cache/FETCH_HEAD
  :243/:244 expected identical Git metadata and working files, got changed snapshots
  :245 expected dirty-local-model, got fixture-b
  :246 expected "staged edit\n", got "original\n"
  :248 expected parsed cached model dirty-local-model, got fixture-b
also failed in containing-file run:
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule
```

### Positive standalone synchronization

This test passes against unchanged production code. To falsify it, change only
the branch lookup in `checkoutVersion`, leaving clone/fetch and all fixtures
functional:

```text
test: ConfigDownloaderTest.StandaloneCacheClonesUpdatesAndSelectsVersions
break: src/arbiterAI/configDownloader.cpp:212
  std::string remoteBranch="refs/remotes/origin/"+m_version;
  ->
  std::string remoteBranch="refs/heads/"+m_version;
build: ./build.sh
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigDownloaderTest.StandaloneCacheClonesUpdatesAndSelectsVersions'
failed with:
  configDownloaderTests.cpp:186 expected HEAD = B (17336872437ed2a317a3903ea6dd9f643bff1e2f),
    got A (137c767fcfb9f981ec2389a51ab76e76943cd544)
  :187 expected model JSON fixture-b, got fixture-a
also failed in containing-file run:
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree
```

The containing-file command above also ran with the mutation: exit 1, five tests
failed. Those four additional failures were already present in the unchanged-code
baseline; the mutation introduces exactly one new failing test. Its two failures
are assertions after successful clone, fetch and checkout, not fixture failures.
Tag and SHA selection still succeed under the mutation.

The source was backed up before mutation and restored byte for byte afterwards.
`git diff` and `git diff --cached` confirmed no production mutation remained.
After another successful `./build.sh`, the standalone test passed again
(exit 0), and the containing-file run returned to exactly four expected baseline
failures and one pass. No new/changed behavioral test in this step needs a
constant-only exemption.

## Actual repository submodule preservation

Before and after the focused runs, the actual repository configuration checkout
was clean, with both HEAD and the main index gitlink at:

```text
9542a16cf4e251558ca4fd61a720f7c359893be6
160000 9542a16cf4e251558ca4fd61a720f7c359893be6 0 arbiterAI_config
```

SHA-256 snapshots of all 11 working files and 28 Git metadata files, including the
index and refs, matched exactly. No update/reset/checkout or cleanup of that
submodule was performed. This is focused-run evidence, not the later full-suite
acceptance run.

The container's gitfiles point at a missing host path (master-mind issue #1050).
Read-only Git checks and the main-repository commit therefore use the existing
metadata mount explicitly:

```sh
slot_git=/home/caseymcc/.local/share/mastermind-native/worker-local/home/arbiter/repo.git/worktrees/slot-3
git --git-dir="$slot_git" --work-tree=/app status --short --ignore-submodules=all
git --git-dir="$slot_git" --work-tree=/app ls-files --stage arbiterAI_config
git --git-dir="$slot_git/modules/arbiterAI_config" --work-tree=/app/arbiterAI_config status --short
git --git-dir="$slot_git/modules/arbiterAI_config" --work-tree=/app/arbiterAI_config rev-parse HEAD
```

Build logs, each single-test log/XML, baseline/mutated/restored containing-file
logs/XML, and before/after snapshots are saved under `$MM_TASK_DIR/step1` (the
initial build log is `$MM_TASK_DIR/step1-build.log`) and attached to the task.


## Step 2: protection and additional boundary regressions

Before editing production code, four additional parameterized cases ran alone
and in the containing-file command shown above, using the same owned local Git
fixtures. `./build.sh` succeeded. Production was still the step 1 baseline;
no mutation or restoration was needed. The containing-file run exited 1:
one standalone pass and eight gitfile assertion failures.

The pre-interval regression distinguishes checking the layout on every refresh
from returning early on the one-hour timer. The no-config regression deletes both
tracked JSON files in the owned cache and requires read-only `NotInitialized`
results from initialize and forced refresh, rather than fetching replacements.
The following records list **every** other failing test observed in that same
containing-file run (including the four existing baseline regressions).

### RefreshRechecksConvertedCheckoutBeforeInterval: Submodule

```text
test: OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/Submodule
break: none; unchanged configDownloader.cpp:66-70 returns Success before inspecting layout
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/Submodule'
failed with (actual GTest assertion output):
/app/tests/configDownloaderTests.cpp:295
Expected equality of these values:
  downloader.refresh()
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::FallbackToCache
    Which is: 4-byte object <05-00 00-00>

/app/tests/configDownloaderTests.cpp:296
Expected equality of these values:
  downloader.getStatus()
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::FallbackToCache
    Which is: 4-byte object <05-00 00-00>

also failed in containing-file run:
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/LinkedWorktree
```

### RefreshRechecksConvertedCheckoutBeforeInterval: LinkedWorktree

```text
test: OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/LinkedWorktree
break: none; unchanged configDownloader.cpp:66-70 returns Success before inspecting layout
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/LinkedWorktree'
failed with (actual GTest assertion output):
/app/tests/configDownloaderTests.cpp:295
Expected equality of these values:
  downloader.refresh()
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::FallbackToCache
    Which is: 4-byte object <05-00 00-00>

/app/tests/configDownloaderTests.cpp:296
Expected equality of these values:
  downloader.getStatus()
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::FallbackToCache
    Which is: 4-byte object <05-00 00-00>

also failed in containing-file run:
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/LinkedWorktree
```

### GitfileWithoutConfigsRemainsReadOnly: Submodule

```text
test: OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/Submodule
break: none; unchanged configDownloader.cpp:23-36 and :77-80 fetch and force-checkout gitfile repositories
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/Submodule'
failed with (actual GTest assertion output):
/app/tests/configDownloaderTests.cpp:311
Expected equality of these values:
  downloader.initialize(m_remote.string(), m_cache)
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::NotInitialized
    Which is: 4-byte object <00-00 00-00>

/app/tests/configDownloaderTests.cpp:312
Value of: downloader.hasCachedConfig()
  Actual: true
Expected: false

/app/tests/configDownloaderTests.cpp:314
Expected equality of these values:
  downloader.refresh()
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::NotInitialized
    Which is: 4-byte object <00-00 00-00>

/app/tests/configDownloaderTests.cpp:315
Expected equality of these values:
  downloader.getStatus()
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::NotInitialized
    Which is: 4-byte object <00-00 00-00>

/app/tests/configDownloaderTests.cpp:316
Expected equality of these values:
  revision("HEAD")
    Which is: "29b0534eb8a95855bb3b6a95a286e312ee6fc774"
  m_commitA
    Which is: "0ab2d8ad5bd3582057f92fe14a8b33d3f4f705a2"

/app/tests/configDownloaderTests.cpp:317
Expected equality of these values:
  revision("refs/remotes/origin/main")
    Which is: "29b0534eb8a95855bb3b6a95a286e312ee6fc774"
  m_commitA
    Which is: "0ab2d8ad5bd3582057f92fe14a8b33d3f4f705a2"

/app/tests/configDownloaderTests.cpp:318
Value of: snapshotFiles(m_metadata)==before
  Actual: false
Expected: true
Git metadata changed

/app/tests/configDownloaderTests.cpp:319
Value of: snapshotFiles(m_cache)==workingFilesBefore
  Actual: false
Expected: true
Working files changed

also failed in containing-file run:
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/LinkedWorktree
```

### GitfileWithoutConfigsRemainsReadOnly: LinkedWorktree

```text
test: OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/LinkedWorktree
break: none; unchanged configDownloader.cpp:23-36 and :77-80 fetch and force-checkout gitfile repositories
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter='OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/LinkedWorktree'
failed with (actual GTest assertion output):
/app/tests/configDownloaderTests.cpp:311
Expected equality of these values:
  downloader.initialize(m_remote.string(), m_cache)
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::NotInitialized
    Which is: 4-byte object <00-00 00-00>

/app/tests/configDownloaderTests.cpp:312
Value of: downloader.hasCachedConfig()
  Actual: true
Expected: false

/app/tests/configDownloaderTests.cpp:314
Expected equality of these values:
  downloader.refresh()
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::NotInitialized
    Which is: 4-byte object <00-00 00-00>

/app/tests/configDownloaderTests.cpp:315
Expected equality of these values:
  downloader.getStatus()
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::NotInitialized
    Which is: 4-byte object <00-00 00-00>

/app/tests/configDownloaderTests.cpp:316
Expected equality of these values:
  revision("HEAD")
    Which is: "29b0534eb8a95855bb3b6a95a286e312ee6fc774"
  m_commitA
    Which is: "0ab2d8ad5bd3582057f92fe14a8b33d3f4f705a2"

/app/tests/configDownloaderTests.cpp:317
Expected equality of these values:
  revision("refs/remotes/origin/main")
    Which is: "29b0534eb8a95855bb3b6a95a286e312ee6fc774"
  m_commitA
    Which is: "0ab2d8ad5bd3582057f92fe14a8b33d3f4f705a2"

/app/tests/configDownloaderTests.cpp:318
Value of: snapshotFiles(m_metadata)==before
  Actual: false
Expected: true
Git metadata changed

/app/tests/configDownloaderTests.cpp:319
Value of: snapshotFiles(m_cache)==workingFilesBefore
  Actual: false
Expected: true
Working files changed

also failed in containing-file run:
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/Submodule
  OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/LinkedWorktree
  OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/Submodule
```

### Protected results

The step 2 implementation checks `localPath/.git` with
`std::filesystem::is_regular_file` in initialize before opening libgit2, and in
refresh before both the interval check and libgit2. It logs the intentional skip
and returns `FallbackToCache` when JSON exists or `NotInitialized` otherwise.
It keeps initialization state so every subsequent refresh checks the layout
again. `openCached()` and standalone Git operations are unchanged.

Commands after implementation:

```sh
./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigDownloaderTest.*:OwnedLayouts/ConfigDownloaderGitfileTest.*'
```

Both exited 0. All nine tests also passed when run individually using their exact
selectors. No constant-only exemptions apply. The containing-file log shows
clone/fetch/version-selection operations in the owned standalone test, initial
standalone synchronization in conversion tests, and intentional read-only skip
messages for all gitfile operations. All remote URLs are owned temporary local
repositories. This run does not claim offline full-suite validation, which remains
step 5.

Before/after checks of the actual source submodule again matched: HEAD and index
gitlink `9542a16cf4e251558ca4fd61a720f7c359893be6`, clean submodule status,
and identical SHA-256 maps for all 11 working files and 28 Git metadata files.
No submodule cleanup, reset, update or checkout was performed. Only the intended
source/header/tests/evidence document changed in the main worktree.

Logs, XML for all named and containing-file runs, build logs and before/after
snapshots are saved under `$MM_TASK_DIR/step2` and attached to the task. Both
unstaged and staged diffs were inspected before committing; the only production
changes are the two guards and API comments. There were no production mutations
in this step.


## Step 3: configurable sources and local GPU rules

`RemoteConfigOptions` retains enabled synchronization, the GitHub URL and `main`
by default; an empty path resolves to `cwd/arbiterAI_config` at initialization.
The effective sync flag is `m_configSync && m_remoteConfig.enabled`. The original
initialize signatures delegate compatibly, and the selected source persists for
reinitialization. New manager defaults can select isolated caches across reset.
Local configPaths remain additive; model overrides load last. Remote GPU rules
load first, then each valid local `backends/gpu_backends.json` replaces the whole
rule set in configPaths order. Every initialize clears stale GPU rules first.

The seven new `RemoteConfigTest` cases share the exclusively owned local Git
fixture in `tests/configDownloaderTests.cpp`. No source submodule is synchronized.
Only the enabled-source positive test synchronizes, using its local remote.

Build and restored validation commands (inside the project container):

```sh
./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='RemoteConfigTest.*'
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigDownloaderTest.*:OwnedLayouts/ConfigDownloaderGitfileTest.*:RemoteConfigTest.*:ModelManager*'
```

All commands exit 0: seven source tests, then 52 focused tests in six suites.
Each mutation below compiled, ran the named test alone, and ran the entire
containing file with this selector:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigDownloaderTest.*:OwnedLayouts/ConfigDownloaderGitfileTest.*:RemoteConfigTest.*'
```

Every mutated named/containing-file run exited 1 with assertion failures; each
containing-file run collected 16 tests. Full logs/XML, original source copies,
the exact mutation driver, JSON assertion records, and before/after submodule
snapshots are in the step 3 evidence archive attached to task #1048. Each edit
was restored byte-for-byte before the next mutation; restored builds and tests
passed. No compile, fixture or collection failure is counted as falsification.

### DisabledSourceDoesNotCreateCacheOnReinitialize

```text
test: RemoteConfigTest.DisabledSourceDoesNotCreateCacheOnReinitialize
break: src/arbiterAI/modelManager.cpp:179
  bool syncEnabled=m_configSync&&m_remoteConfig.enabled;
  -> bool syncEnabled=m_configSync;
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RemoteConfigTest.DisabledSourceDoesNotCreateCacheOnReinitialize
failed with:
/app/tests/configDownloaderTests.cpp:202
Value of: manager.initialize({}, {}, source())
  Actual: true
Expected: false
also failed in containing-file run: RemoteConfigTest.DisabledSourceReadsSelectedCacheWithoutWrites
```

### DisabledSourceReadsSelectedCacheWithoutWrites

```text
test: RemoteConfigTest.DisabledSourceReadsSelectedCacheWithoutWrites
break: src/arbiterAI/modelManager.cpp:179
  bool syncEnabled=m_configSync&&m_remoteConfig.enabled;
  -> bool syncEnabled=m_configSync;
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RemoteConfigTest.DisabledSourceReadsSelectedCacheWithoutWrites
failed with:
/app/tests/configDownloaderTests.cpp:219
Expected equality of these values:
  manager.getModelProviderMap()
    Which is: { ("fixture-b", "mock") }
  (std::map<std::string, std::string>{{"dirty-local-model", "mock"}})
    Which is: { ("dirty-local-model", "mock") }
also failed in containing-file run: RemoteConfigTest.DisabledSourceDoesNotCreateCacheOnReinitialize
```

### ExistingSyncControlsOverrideEnabledSource

```text
test: RemoteConfigTest.ExistingSyncControlsOverrideEnabledSource
break: src/arbiterAI/modelManager.cpp:179
  bool syncEnabled=m_configSync&&m_remoteConfig.enabled;
  -> bool syncEnabled=m_remoteConfig.enabled;
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RemoteConfigTest.ExistingSyncControlsOverrideEnabledSource
failed with:
/app/tests/configDownloaderTests.cpp:243
Value of: manager.initialize({}, {}, source(true))
  Actual: true
Expected: false
also failed in containing-file run: none
```

### EnabledSourceSelectsLocalRemoteAndVersion

```text
test: RemoteConfigTest.EnabledSourceSelectsLocalRemoteAndVersion
break: src/arbiterAI/modelManager.cpp:184
  m_configDownloader.initialize(m_remoteConfig.url, remotePath, m_remoteConfig.version)
  -> m_configDownloader.initialize(m_remoteConfig.url, remotePath, "main")
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RemoteConfigTest.EnabledSourceSelectsLocalRemoteAndVersion
failed with:
/app/tests/configDownloaderTests.cpp:233
Expected equality of these values:
  manager.getModelProviderMap()
    Which is: { ("fixture-b", "mock") }
  (std::map<std::string, std::string>{{"fixture-a", "mock"}})
    Which is: { ("fixture-a", "mock") }
also failed in containing-file run: none
```

### LocalPathsPreserveModelsOverridesAndLastRulesWin

```text
test: RemoteConfigTest.LocalPathsPreserveModelsOverridesAndLastRulesWin
break: src/arbiterAI/modelManager.cpp:241
  std::filesystem::path backendsPath=configPath/"backends"/"gpu_backends.json";
          if(std::filesystem::exists(backendsPath))
          {
              loadGpuBackendRules(backendsPath);
          }
  -> std::filesystem::path backendsPath=configPath/"backends"/"gpu_backends.json";
          if(std::filesystem::exists(backendsPath))
          {
              /* falsification: skip local rule loading */
          }
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RemoteConfigTest.LocalPathsPreserveModelsOverridesAndLastRulesWin
failed with:
/app/tests/configDownloaderTests.cpp:275
Value of: manager.findGpuBackendRule("fixture-gpu").has_value()
  Actual: true
Expected: false
also failed in containing-file run: none
```

### ReinitializeClearsStaleRules

```text
test: RemoteConfigTest.ReinitializeClearsStaleRules
break: src/arbiterAI/modelManager.cpp:173
  m_gpuBackendRules.clear();
  -> <remove the line>
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RemoteConfigTest.ReinitializeClearsStaleRules
failed with:
/app/tests/configDownloaderTests.cpp:293
Value of: manager.getGpuBackendRules().empty()
  Actual: false
Expected: true
also failed in containing-file run: none
```

### ArbiterAIForwardsSourceAndRetainsLocalPaths

```text
test: RemoteConfigTest.ArbiterAIForwardsSourceAndRetainsLocalPaths
break: src/arbiterAI/arbiterAI.cpp:90
  ModelManager::instance().setRemoteConfigOptions(remoteConfig);
  -> RemoteConfigOptions wrong=remoteConfig;
      wrong.localPath/="missing";
      ModelManager::instance().setRemoteConfigOptions(wrong);
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=RemoteConfigTest.ArbiterAIForwardsSourceAndRetainsLocalPaths
failed with:
/app/tests/configDownloaderTests.cpp:305
Expected equality of these values:
  ModelManager::instance().getModelProviderMap()
    Which is: { ("local-model", "mock") }
  (std::map<std::string, std::string>{ {"fixture-a", "mock"}, {"local-model", "mock"}})
    Which is: { ("fixture-a", "mock"), ("local-model", "mock") }
also failed in containing-file run: none
```

### Server JSON propagation and strict read-only self-test

The archived `server-harness.py` runs each server process with a 30-second timeout
from `/app`, using an owned temporary root. The `selected-cache` case has no local
models and must load exactly one model from `remote_config.local_path`. The
`absent-cache` case uses an absent cache plus an explicit local model/GPU directory.
Both explicitly set `remote_config.enabled=true`, a unique local URL and a custom
version. Assertions check the selected URL/path/version, `sync=false`, one loaded
model, local GPU rules, no clone/fetch log, identical file contents/timestamps, and
absence of models/log/injected/cache directories that did not exist initially.
No server keeps running. `mm run --lock gpu` was requested for the hardware query;
this container reported that `gpu` is not managed and proceeded.

Restored command: `mm run --lock gpu -- python3 /mm/task/step3/server-harness.py`.
Both cases pass. To falsify the self-test safety assertion, temporarily change only
the existing sync-disable condition. Both named runs and the containing harness
exit 1 with the following actual assertion messages (temporary root abbreviated):

```text
test: server-harness.py selected-cache
break: src/server/main.cpp:958 `if(selfTest)` -> `if(false)`
       immediately before ModelManager::instance().setConfigSync(false)
command: mm run --lock gpu -- python3 /mm/task/step3/server-harness.py selected-cache
failed with: expected version=server-fixture-tag, sync=false; observed
  Config source: url=/tmp/arbiterai-server-source-*/owned-remote,
  path=/tmp/arbiterai-server-source-*/selected, version=server-fixture-tag, sync=true
also failed: server-harness.py absent-cache

test: server-harness.py absent-cache
break: src/server/main.cpp:958 `if(selfTest)` -> `if(false)`
       immediately before ModelManager::instance().setConfigSync(false)
command: mm run --lock gpu -- python3 /mm/task/step3/server-harness.py absent-cache
failed with: expected version=server-fixture-tag, sync=false; observed
  Config source: url=/tmp/arbiterai-server-source-*/owned-remote,
  path=/tmp/arbiterai-server-source-*/absent, version=server-fixture-tag, sync=true
also failed: server-harness.py selected-cache
```

The containing harness command is the restored command above, without a case
argument. `falsify-server.py` archives the original source and restores it exactly
in a `finally` block. Mutation stdout and server stderr are archived separately.
No test in this step requires a constant/schema exemption. Full-suite isolation
and external-egress-blocked validation are still scheduled for steps 4 and 5.

Step 3's actual source-submodule checks match before and after: HEAD and index
gitlink both `9542a16cf4e251558ca4fd61a720f7c359893be6`, empty submodule status,
identical SHA-256 snapshots of 11 working files and 28 Git metadata files. No
submodule update/reset/cleanup ran. Main worktree status contains only task edits.

## Step 4: isolated suite configuration

Every test now gets an exclusively owned temporary root and defaults with both
sync controls disabled and an absent selected cache. `ModelManager::reset()`
inherits these defaults, including calls made through `ArbiterAI`. The runner
also bootstraps isolation before running tests because Google Test suppresses
listener callbacks in re-executed death-test children; an exit owner cleans up
that process's root. No suite-wide cwd change is made.

The audit covered every ModelManager/ArbiterAI initialization in tests. Generated
model-manager, model-runtime, telemetry, runtime-option and schema config files
now live under the owned root. The old `tests/config` path used by llama fixtures
does not exist in this checkout: those fixtures now initialize an owned empty
config and inject their own models. `LlamaDefaultConfigTest`, default-config
schema validation and the hardware test reading `llama.json` use a copied defaults
tree with read-only JSON files. Only the copy is explicitly loaded; the pinned
source is read solely to copy it. Existing behavioral assertions are unchanged
in these fixture/path migrations. No unrelated schema or network tests changed.

The new default-inheritance regression creates its own ambient cwd/cache with
`ambient-model` and an ambient GPU rule. It proves the selected empty cache wins
before and after reset and through the original library initialize signature.
The temporary cwd change is scoped to this explicit default-resolution test and
restored by its fixture. Both relative and absolute explicit paths have separate
model/GPU/connection tests. A downloader regression proves `openCached()` disables
later refreshes even after a previous successful synchronization and after
selecting an absent path.

All four new cases have observed assertion falsification. Each narrow mutation
compiled, ran each named case alone, then ran its containing file's tests. Full
commands (including XML output), assertion output, saved originals, exact driver
and restoration checks are in the step 4 task evidence archive. Every mutation
was restored byte-for-byte; production files have no diff in this step. No new
test pins constants/schema/framework behavior, so no exemption is needed.

Containing-file commands, in addition to each named command recorded below:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigIsolationTest.*:OwnedPaths/ExplicitConfigPathTest.*'
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigDownloaderTest.*:OwnedLayouts/ConfigDownloaderGitfileTest.*:RemoteConfigTest.*'
```

The first containing-file run collects three cases; the second collects 17.
Each mutated run exited 1 due to the reported assertions, with normal fixture
setup/collection. Named commands below omit only the archived XML output option.


```text
test: ConfigIsolationTest.DefaultSourceStaysEmptyAcrossResetAndLibraryInitialization
break: src/arbiterAI/modelManager.h:272
  RemoteConfigOptions m_remoteConfig{ s_defaultRemoteConfig };
  -> RemoteConfigOptions m_remoteConfig{};
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ConfigIsolationTest.DefaultSourceStaysEmptyAcrossResetAndLibraryInitialization
failed with:
/app/tests/configIsolationTests.cpp:44
Value of: ModelManager::instance().initialize()
  Actual: true
Expected: false
/app/tests/configIsolationTests.cpp:47
Expected equality of these values:
  ModelManager::instance().getModelProviderMap()
    Which is: { ("ambient-model", "mock"), ("owned-model", "mock") }
  (std::map<std::string, std::string>{{"owned-model", "mock"}})
    Which is: { ("owned-model", "mock") }
/app/tests/configIsolationTests.cpp:49
Value of: ModelManager::instance().getGpuBackendRules().empty()
  Actual: false
Expected: true

also failed in containing-file run: none
```


```text
test: OwnedPaths/ExplicitConfigPathTest.LoadsOnlySelectedModelsGpuRulesAndConnections/Absolute
break: src/arbiterAI/arbiterAI.cpp:107
  loadProviderConfig(connectionConfigFile);
  -> /* falsification: skip supplied connection config */
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=OwnedPaths/ExplicitConfigPathTest.LoadsOnlySelectedModelsGpuRulesAndConnections/Absolute
failed with:
/app/tests/configIsolationTests.cpp:94
Expected equality of these values:
  ai.connectionModels.count("explicit-model")
    Which is: 0
  1u
    Which is: 1

also failed in containing-file run: OwnedPaths/ExplicitConfigPathTest.LoadsOnlySelectedModelsGpuRulesAndConnections/Relative
```


```text
test: OwnedPaths/ExplicitConfigPathTest.LoadsOnlySelectedModelsGpuRulesAndConnections/Relative
break: src/arbiterAI/arbiterAI.cpp:107
  loadProviderConfig(connectionConfigFile);
  -> /* falsification: skip supplied connection config */
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=OwnedPaths/ExplicitConfigPathTest.LoadsOnlySelectedModelsGpuRulesAndConnections/Relative
failed with:
/app/tests/configIsolationTests.cpp:94
Expected equality of these values:
  ai.connectionModels.count("explicit-model")
    Which is: 0
  1u
    Which is: 1

also failed in containing-file run: OwnedPaths/ExplicitConfigPathTest.LoadsOnlySelectedModelsGpuRulesAndConnections/Absolute
```


```text
test: ConfigDownloaderTest.OpenCachedDisablesRefreshAfterEarlierSynchronization
break: src/arbiterAI/configDownloader.cpp:63
  m_initialized=false;
  -> /* falsification: retain prior synchronization state */
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ConfigDownloaderTest.OpenCachedDisablesRefreshAfterEarlierSynchronization
failed with:
/app/tests/configDownloaderTests.cpp:347
Expected equality of these values:
  downloader.refresh()
    Which is: 4-byte object <01-00 00-00>
  ConfigDownloadStatus::NotInitialized
    Which is: 4-byte object <00-00 00-00>
/app/tests/configDownloaderTests.cpp:350
Expected equality of these values:
  revision("HEAD")
    Which is: "6cdc5112511eba10448d711e53edc2e13f56d191"
  commitA
    Which is: "4df54c29fdf25151c7b88b885c3490265d8f5178"
/app/tests/configDownloaderTests.cpp:351
Expected equality of these values:
  readFile(m_cache/modelPath)
    Which is: "{\"models\":[{\"provider\":\"mock\",\"model\":\"fixture-b\"}]}"
  dirtyModel
    Which is: "{\"models\":[{\"provider\":\"mock\",\"model\":\"dirty-local-model\"}]}"

also failed in containing-file run: none
```


Restored validation, from `/app` inside the master-mind project container:

```sh
./build.sh
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ModelRuntimeTest.ExitAfterDownloadDoesNotAbort'
mm run --lock gpu -- ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigIsolationTest.*:OwnedPaths/ExplicitConfigPathTest.*:ConfigDownloaderTest.*:OwnedLayouts/ConfigDownloaderGitfileTest.*:RemoteConfigTest.*:ModelManager*:ModelRuntimeTest.*:TelemetryCollectorTest.*:RuntimeOptions*:ModelConfig*:HardwareDetector*:ModelFitCalculatorTest.*:Llama*:VisionModelLoadTest.*:ImageRecordIds.*:MultimodalReuse.*:KvPrefixReuse.*:LoraScales.*:ProviderManagedModels.*:StripTokenStrings.*:VramOverrideTest.*:YieldingPrompts.*'
```

Build and all commands exit 0. The broad run collects 373 tests: 249 pass, 124 skip for unavailable model files, zero failures. All four new cases also pass alone after restoration. The explicit GPU-lock
wrapper reports GPU unmanaged on this host; Vulkan reports no devices. CPU
builds need no lock under the active project skill. The first broad run found
the missing death-child bootstrap (expected exit 0, observed exit 1); that fixture
issue was corrected and the death test passes alone and in the broad run. It is
not counted as falsification evidence.

The final log audit finds 277 ModelManager source diagnostics, all selected paths
under owned `/tmp` roots. Only two diagnostics have `sync=true`, both from
`RemoteConfigTest.EnabledSourceSelectsLocalRemoteAndVersion` and its local remote.
All 11 clone/fetch diagnostics belong to owned local downloader/source tests;
ordinary suite initialization never selects the repository source. The
`log-audit.json` artifact records each Git diagnostic with its test selector.

Before/after actual source checks match: empty submodule status, HEAD and index
gitlink `9542a16cf4e251558ca4fd61a720f7c359893be6`, and identical SHA-256 snapshots
of all 11 working files and 28 Git metadata files. No submodule cleanup/reset or
update was used. The main worktree contains only task edits. The full suite with
external egress blocked, final server recheck and public configuration docs are
left for step 5, per the one-step-per-run instruction.


## Step 5: final documentation and offline full-suite validation

December 12, 2026, from `/app`, branch
`mm/1048-prevent-config-checkout-drift-and-isolat` at production/test commit
`6049e5b` (this final step changes documentation only).
`CLAUDE.md`, `docs/developer.md`, `docs/server.md` and
`examples/server_config.json` now describe retained defaults, source options,
sync-off/self-test precedence, read-only gitfile checkouts, local model/GPU rule
loading order and owned test configuration.

The evidence archive attached to task #1048 includes the exact `offline.c`,
`probe.py`, `server-harness.py`, `snapshot.py` and `audit.py` used below, plus all
logs and Google Test XML. These scripts are validation artifacts, not product
code. No new behavioral test was added in this step. The preceding sections
contain named and containing-file assertion falsifications for all 20 new or
replaced regression cases and both server harness cases. Existing tests whose
fixtures/paths were migrated retain their original behavioral assertions; the
new isolation/default/forwarding tests falsify the shared configuration behavior.
No added test needs a constant/schema/framework exemption.

### Egress restriction and verification

This container rejects `unshare --user --map-root-user --net true` with
`Operation not permitted` and has no sudo. The archived x86-64 Linux launcher
uses ptrace syscall mediation on the command and every fork/clone/exec descendant.
It blocks IPv4/IPv6 `connect`, `sendto`, `sendmsg` and `sendmmsg` destinations
outside 127.0.0.0/8, ::1 and mapped IPv4 loopback, returning `ENETUNREACH` before
the operation. Unix IPC is allowed. `io_uring_setup` is denied to prevent an
asynchronous network route around those checks. This restriction is scoped to
the test process tree; it does not change host networking.

```sh
cc -Wall -Wextra -O2 /mm/task/step5/offline.c -o /mm/task/step5/offline
/mm/task/step5/offline python3 /mm/task/step5/probe.py
```

Observed probe result:

```text
PASS: external IPv4/IPv6 TCP and UDP blocked; loopback works; child process also blocked
OFFLINE blocked pid=... address=1.1.1.1
OFFLINE blocked pid=... address=2606:4700:4700::1111
OFFLINE blocked pid=... address=1.1.1.1
OFFLINE blocked pid=... address=1.1.1.1
```

An initial launcher bug rewrote a shell's signal-return result and caused local
Git fixture setup failures. It was corrected to track only explicitly denied
syscalls. A nested shell/Git probe, the egress probes, and all focused/full tests
then passed. That harness failure is not counted as regression falsification.

### Actual commands and results

Commands run directly in the master-mind project container (outside it, use
`./runDocker.sh` for the project build/test commands):

```sh
python3 /mm/task/step5/snapshot.py before
./build.sh
mm run --lock gpu -- /mm/task/step5/offline ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigDownloaderTest.*:OwnedLayouts/ConfigDownloaderGitfileTest.*:RemoteConfigTest.*:ModelManager*:ConfigIsolationTest.*:OwnedPaths/ExplicitConfigPathTest.*' --gtest_output=xml:/mm/task/step5/focused.xml
mm run --lock gpu -- /mm/task/step5/offline ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/step5/full.xml
mm run --lock gpu -- /mm/task/step5/offline python3 /mm/task/step5/server-harness.py
python3 /mm/task/step5/snapshot.py after
python3 /mm/task/step5/audit.py
python3 -m json.tool examples/server_config.json
```

All final commands exit 0. Build uses the existing configured debug tree and
requires no dependency download. The active project skill exempts CPU builds
from a lock. Runtime commands requested the GPU lock; the worker reports
`'gpu' is not managed on this host; continuing without it`. Vulkan reports no
GPU devices; no optional inference model files are available.

Focused run: **56/56 pass**, including existing `ModelManagerConfigSyncTest.*`.
Full unfiltered suite: **792 tests in 110 suites, 656 passed, 136 skipped,
zero failures**, 46.566 seconds. Skips cover unavailable inference models,
unavailable live-server tests and opt-in Hugging Face network tests. The six
existing live-server connection attempts to `192.168.2.114` were actually
blocked by the launcher. No config source attempted external synchronization.

Both bounded server cases pass within their 30-second subprocess timeout:
`selected-cache` and `absent-cache` each exit 0 with exactly one model, forward
selected URL/path/version, report `sync=false` despite `enabled=true`, perform
no Git operation, and preserve every fixture file and timestamp. The absent
case loads explicit local GPU rules and creates no cache, models, injection or
logging directory. No server remains running.

### Log attribution

The archived `audit.json` records each deliberate Git operation and its current
Google Test selector. It checks all **277** ModelManager source diagnostics:
every path is under an owned `/tmp/arbiterai-*` fixture. The only **two**
`sync=true` diagnostics belong to
`RemoteConfigTest.EnabledSourceSelectsLocalRemoteAndVersion`, both using its
owned local remote. All **11** clone/fetch diagnostics belong to local fixtures:

- Two in `RemoteConfigTest.EnabledSourceSelectsLocalRemoteAndVersion`.
- Four in `ConfigDownloaderTest.StandaloneCacheClonesUpdatesAndSelectsVersions`.
- One in `ConfigDownloaderTest.OpenCachedDisablesRefreshAfterEarlierSynchronization`.
- One setup fetch in each submodule/worktree case of
  `RefreshRechecksConvertedCheckoutWithoutFetching` and
  `RefreshRechecksConvertedCheckoutBeforeInterval`, before conversion to gitfile.

No ordinary manager/library initialization selected the repository source. A
blanket rejection of clone/fetch log strings would incorrectly reject this
positive local-sync and conversion coverage.

### Before/after actual source checkout

The container's worktree gitfiles refer to an unavailable host mount (separately
reported as issue #1050). Inspection used explicit Git directories without
rewriting those gitfiles. Each command below ran before and after validation
with `GIT_OPTIONAL_LOCKS=0`; full outputs are archived:

```sh
main_git=/home/caseymcc/.local/share/mastermind-native/worker-local/home/arbiter/repo.git/worktrees/slot-3
GIT_OPTIONAL_LOCKS=0 git --git-dir="$main_git" --work-tree=/app status --short --ignore-submodules=all
GIT_OPTIONAL_LOCKS=0 git --git-dir="$main_git" --work-tree=/app ls-files --stage arbiterAI_config
GIT_OPTIONAL_LOCKS=0 git --git-dir="$main_git/modules/arbiterAI_config" --work-tree=/app/arbiterAI_config rev-parse HEAD
GIT_OPTIONAL_LOCKS=0 git --git-dir="$main_git/modules/arbiterAI_config" --work-tree=/app/arbiterAI_config status --short
```

Before and after:

```text
submodule HEAD: 9542a16cf4e251558ca4fd61a720f7c359893be6
index gitlink:  160000 9542a16cf4e251558ca4fd61a720f7c359893be6 0 arbiterAI_config
submodule status: empty (clean)
```

SHA-256 snapshots match for all **11 working files** and **28 Git metadata
files**, including index, HEAD, refs, reflogs and FETCH_HEAD state. The main
worktree contains only the intended documentation changes. No submodule
update/reset/checkout, index repair or cleanup was run before or after tests.
The originally clean pinned source remains clean at the same pin.

## Review revision: inherited Git environment containment

The review of `408524e` found that `git -C` does not override inherited
`GIT_DIR`/`GIT_WORK_TREE`. The fixture helper now unsets all repository-local
variables listed by `git rev-parse --local-env-vars`, plus `GIT_NAMESPACE`,
inside each Git subprocess shell. This covers init/config/add/commit/tag,
cloning, submodule setup and worktree setup without changing the test process
environment. Production code is unchanged in this revision.

The new sentinel regression creates an owned repository with a committed file,
staged edits and further dirty edits. It snapshots every file, including all
Git metadata. Child test processes inherit three combinations: `GIT_DIR` alone;
`GIT_DIR` and `GIT_WORK_TREE`; and repository/index/object/config/namespace
overrides together. Each child runs the real standalone A/B/version/repair
case and all eight submodule/worktree cases. Each must succeed and leave the
sentinel HEAD, index, configuration, object database, refs and working files
byte-for-byte unchanged. No process targets the actual source submodule.

### Observed test-first falsification

The new test ran before changing the fixture helper. Both build commands
(`./build.sh`, before and after the fix) exited 0.

```text
test: ConfigDownloaderTest.InheritedGitEnvironmentCannotModifyCallerRepository
break: none; tests/configDownloaderTests.cpp:83-85 at 408524e still inherited Git selection variables.
       To replay on the fixed revision, remove only the "unset ...; " prefix
       from ConfigDownloaderTest::git (lines 86-90), retaining the Git command.
command: ./build/linux_x64_debug/arbiterai_tests --gtest_filter=ConfigDownloaderTest.InheritedGitEnvironmentCannotModifyCallerRepository
failed with: tests/configDownloaderTests.cpp:404 (now :411):
  Value of: snapshotFiles(sentinel)==before
    Actual: false
  Expected: true
  Caller HEAD/index/config/objects/refs or working files changed
  (observed for inherited environments 0, 1 and 2)
also failed: none in the parent containing-file run (18 tests, 17 passed, 1 failed).
```

Containing-file command, run with the unchanged helper:

```sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigDownloaderTest.*:RemoteConfigTest.*:OwnedLayouts/*'
```

The parent regression reached its behavioral snapshot assertion after successful
parent fixture setup. The child exit assertion also observed `256` instead of
`0`. Child fixture failures alone are **not** the falsification: the independent
parent assertion proved actual caller-state corruption. For completeness, the
unsanitized child runs failed these nine selectors (the same nine in each child):

- `ConfigDownloaderTest.StandaloneCacheClonesUpdatesAndSelectsVersions`
- `OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/Submodule`
- `OwnedLayouts/ConfigDownloaderGitfileTest.InitializePreservesCheckoutWithoutFetching/LinkedWorktree`
- `OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/Submodule`
- `OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutWithoutFetching/LinkedWorktree`
- `OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/Submodule`
- `OwnedLayouts/ConfigDownloaderGitfileTest.RefreshRechecksConvertedCheckoutBeforeInterval/LinkedWorktree`
- `OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/Submodule`
- `OwnedLayouts/ConfigDownloaderGitfileTest.GitfileWithoutConfigsRemainsReadOnly/LinkedWorktree`

After adding the subprocess guard, the named regression passes: all 27 child
test executions succeed and all three sentinel snapshots match. Baseline and
restored XML/logs are retained with the revision evidence.

### Restored offline validation

```sh
./build.sh
./build/linux_x64_debug/arbiterai_tests --gtest_filter=ConfigDownloaderTest.InheritedGitEnvironmentCannotModifyCallerRepository
mm run --lock gpu -- /mm/task/step5/offline ./build/linux_x64_debug/arbiterai_tests --gtest_filter='ConfigDownloaderTest.*:RemoteConfigTest.*:OwnedLayouts/*:ModelManager*:ConfigIsolationTest.*' --gtest_output=xml:/mm/task/revision/focused.xml
mm run --lock gpu -- /mm/task/step5/offline ./build/linux_x64_debug/arbiterai_tests --gtest_output=xml:/mm/task/revision/full.xml
mm run --lock gpu -- /mm/task/step5/offline python3 /mm/task/revision/server-harness.py
```

Build and named regression pass. Offline focused validation passes **55/55**;
the offline full suite passes **793 cases: 657 passed, 136 skipped, 0 failures**.
This includes the explicit relative/absolute path cases. The same ptrace launcher
described above blocks external egress in every child, allowing local transport
and loopback. The host reports the requested GPU lock unmanaged; optional
inference model tests skip. The bounded server harness passes both cases.

The log audit again attributes all 277 manager source diagnostics to owned
temporary paths, the two enabled-source diagnostics to the local positive case,
and all 11 top-level downloader clone/fetch diagnostics to local fixtures.
The sentinel regression additionally asserts successful execution of its 27
local child cases; their output is captured inside its owned temporary root.
Six unrelated existing external server connection attempts were blocked.

Before/after inspection used the explicit Git directories documented above with
`GIT_OPTIONAL_LOCKS=0`. Actual submodule HEAD and index gitlink remain
`9542a16cf4e251558ca4fd61a720f7c359893be6`, status remains empty, and all 11
working-file/28 Git-metadata hashes match. No source checkout cleanup was used.
Only this evidence document and the fixture test file changed in this revision.
