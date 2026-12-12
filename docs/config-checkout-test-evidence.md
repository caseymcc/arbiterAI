# Configuration checkout regression evidence

Task #1048, step 1, December 12, 2026. These are test-first results, before adding
the gitfile protection. Production `src/arbiterAI/configDownloader.cpp` is unchanged
from `e979fc31c929c12429c65d0a3cc1eeef1f4d5b94`.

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
