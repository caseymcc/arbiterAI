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
