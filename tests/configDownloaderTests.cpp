#include "arbiterAI/configDownloader.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/arbiterAI.h"

#include <gtest/gtest.h>
#include <git2.h>
#include <nlohmann/json.hpp>

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <vector>

namespace arbiterAI
{

namespace
{

std::string shellQuote(const std::string &value)
{
    std::string quoted="'";
    for(char character:value)
    {
        quoted+=character=='\''?"'\\''":std::string(1, character);
    }
    return quoted+"'";
}

std::string readFile(const std::filesystem::path &path)
{
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void writeFile(const std::filesystem::path &path, const std::string &contents)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    ASSERT_TRUE(output.is_open())<<path;
    output<<contents;
    output.close();
    ASSERT_TRUE(output.good())<<path;
}

using FileSnapshot=std::map<std::string, std::string>;

FileSnapshot snapshotFiles(const std::filesystem::path &root)
{
    FileSnapshot snapshot;
    for(const auto &entry:std::filesystem::recursive_directory_iterator(root))
    {
        if(entry.is_regular_file())
        {
            snapshot.emplace(entry.path().lexically_relative(root).generic_string(), readFile(entry.path()));
        }
    }
    return snapshot;
}

const std::filesystem::path modelPath="configs/defaults/models/fixture.json";
const std::filesystem::path rulesPath="configs/defaults/backends/gpu_backends.json";
const std::string modelA=R"({"models":[{"provider":"mock","model":"fixture-a"}]})";
const std::string modelB=R"({"models":[{"provider":"mock","model":"fixture-b"}]})";
const std::string dirtyModel=R"({"models":[{"provider":"mock","model":"dirty-local-model"}]})";
const std::string rules=R"({"gpu_backends":[{"name":"Fixture GPU","match":["fixture-gpu"],"backend_priority":["vulkan"]}]})";

} // namespace

class ConfigDownloaderTest : public ::testing::Test
{
protected:
    std::filesystem::path m_root;
    std::filesystem::path m_remote;
    std::filesystem::path m_cache;
    std::filesystem::path m_metadata;
    std::string m_commitA;
    std::string m_commitB;

    int git(const std::filesystem::path &directory, const std::string &arguments)
    {
        // git -C does not override inherited repository, index, object or config selection.
        // Unset in the subprocess shell so callers (and concurrent tests) keep their environment.
        std::string command="unset GIT_DIR GIT_WORK_TREE GIT_COMMON_DIR GIT_INDEX_FILE "
            "GIT_OBJECT_DIRECTORY GIT_ALTERNATE_OBJECT_DIRECTORIES GIT_NAMESPACE "
            "GIT_CONFIG GIT_CONFIG_PARAMETERS GIT_CONFIG_COUNT GIT_IMPLICIT_WORK_TREE "
            "GIT_GRAFT_FILE GIT_NO_REPLACE_OBJECTS GIT_REPLACE_REF_BASE GIT_PREFIX GIT_SHALLOW_FILE; "
            "git -c commit.gpgsign=false -c core.hooksPath=/dev/null -C "+
            shellQuote(directory.string())+" "+arguments;
        return std::system(command.c_str());
    }

    std::string revision(const std::string &name)
    {
        git_repository *repository=nullptr;
        int error=git_repository_open(&repository, m_cache.c_str());
        EXPECT_EQ(error, 0);
        if(error!=0)
        {
            return {};
        }
        git_object *object=nullptr;
        error=git_revparse_single(&object, repository, name.c_str());
        EXPECT_EQ(error, 0)<<name;
        std::string result;
        if(error==0)
        {
            char oid[GIT_OID_HEXSZ+1];
            git_oid_tostr(oid, sizeof(oid), git_object_id(object));
            result=oid;
            git_object_free(object);
        }
        git_repository_free(repository);
        return result;
    }

    void SetUp() override
    {
        git_libgit2_init();
        std::random_device random;
        for(int attempt=0; attempt<100; ++attempt)
        {
            std::filesystem::path candidate=std::filesystem::temp_directory_path()/
                ("arbiterai-config-downloader-"+std::to_string(random()));
            if(std::filesystem::create_directory(candidate))
            {
                m_root=candidate;
                break;
            }
        }
        ASSERT_FALSE(m_root.empty());
        m_remote=m_root/"remote";
        m_cache=m_root/"cache";
        std::filesystem::create_directory(m_remote);
        ASSERT_EQ(git(m_remote, "init -q --initial-branch=main"), 0);
        ASSERT_EQ(git(m_remote, "config user.name 'Config Downloader Test'"), 0);
        ASSERT_EQ(git(m_remote, "config user.email config-downloader@example.invalid"), 0);
        ASSERT_NO_FATAL_FAILURE(writeFile(m_remote/modelPath, modelA));
        ASSERT_NO_FATAL_FAILURE(writeFile(m_remote/rulesPath, rules));
        ASSERT_NO_FATAL_FAILURE(writeFile(m_remote/"staged.txt", "original\n"));
        ASSERT_EQ(git(m_remote, "add ."), 0);
        ASSERT_EQ(git(m_remote, "commit -q -m A"), 0);
        ASSERT_EQ(git(m_remote, "tag fixture-a"), 0);
    }

    void TearDown() override
    {
        if(!m_root.empty())
        {
            std::filesystem::remove_all(m_root);
        }
        git_libgit2_shutdown();
    }

    void cloneAtA()
    {
        ASSERT_EQ(git(m_root, "clone -q "+shellQuote(m_remote.string())+" "+shellQuote(m_cache.string())), 0);
        m_commitA=revision("HEAD");
        ASSERT_FALSE(m_commitA.empty());
        ASSERT_EQ(revision("refs/remotes/origin/main"), m_commitA);
    }

    void advanceRemote()
    {
        ASSERT_NO_FATAL_FAILURE(writeFile(m_remote/modelPath, modelB));
        ASSERT_EQ(git(m_remote, "add ."), 0);
        ASSERT_EQ(git(m_remote, "commit -q -m B"), 0);
    }

    void dirtyCache()
    {
        ASSERT_NO_FATAL_FAILURE(writeFile(m_cache/"staged.txt", "staged edit\n"));
        ASSERT_EQ(git(m_cache, "add staged.txt"), 0);
        ASSERT_NO_FATAL_FAILURE(writeFile(m_cache/modelPath, dirtyModel));
    }
};

class RemoteConfigTest : public ConfigDownloaderTest
{
protected:
    void SetUp() override
    {
        ConfigDownloaderTest::SetUp();
        ModelManager::reset();
    }

    void TearDown() override
    {
        ModelManager::reset();
        ConfigDownloaderTest::TearDown();
    }

    RemoteConfigOptions source(bool enabled=false) const
    {
        RemoteConfigOptions options;
        options.enabled=enabled;
        options.url=m_remote.string();
        options.localPath=m_cache;
        return options;
    }
};

TEST_F(RemoteConfigTest, DisabledSourceDoesNotCreateCacheOnReinitialize)
{
    ModelManager &manager=ModelManager::instance();
    manager.setConfigSync(true);
    EXPECT_FALSE(manager.initialize({}, {}, source()));
    EXPECT_FALSE(std::filesystem::exists(m_cache));
    EXPECT_FALSE(manager.initialize());
    EXPECT_FALSE(std::filesystem::exists(m_cache));
    EXPECT_TRUE(manager.getModelProviderMap().empty());
}

TEST_F(RemoteConfigTest, DisabledSourceReadsSelectedCacheWithoutWrites)
{
    ASSERT_NO_FATAL_FAILURE(cloneAtA());
    ASSERT_NO_FATAL_FAILURE(advanceRemote());
    ASSERT_NO_FATAL_FAILURE(writeFile(m_cache/modelPath, dirtyModel));
    FileSnapshot before=snapshotFiles(m_cache);

    ModelManager &manager=ModelManager::instance();
    manager.setConfigSync(true);
    ASSERT_TRUE(manager.initialize({}, {}, source()));
    EXPECT_EQ(manager.getModelProviderMap(), (std::map<std::string, std::string>{{"dirty-local-model", "mock"}}));
    ASSERT_EQ(manager.getGpuBackendRules().size(), 1u);
    EXPECT_EQ(manager.getGpuBackendRules()[0].name, "Fixture GPU");
    EXPECT_EQ(snapshotFiles(m_cache), before);
}

TEST_F(RemoteConfigTest, EnabledSourceSelectsLocalRemoteAndVersion)
{
    ASSERT_NO_FATAL_FAILURE(advanceRemote());
    RemoteConfigOptions options=source(true);
    options.version="fixture-a";
    ModelManager &manager=ModelManager::instance();
    manager.setConfigSync(true);
    ASSERT_TRUE(manager.initialize({}, {}, options));
    EXPECT_EQ(manager.getModelProviderMap(), (std::map<std::string, std::string>{{"fixture-a", "mock"}}));
    options.version="main";
    ASSERT_TRUE(manager.initialize({}, {}, options));
    EXPECT_EQ(manager.getModelProviderMap(), (std::map<std::string, std::string>{{"fixture-b", "mock"}}));
}

TEST_F(RemoteConfigTest, ExistingSyncControlsOverrideEnabledSource)
{
    ModelManager &manager=ModelManager::instance();
    manager.setConfigSync(false);
    EXPECT_FALSE(manager.initialize({}, {}, source(true)));
    EXPECT_FALSE(std::filesystem::exists(m_cache));

    // tests/main.cpp sets this default to false; reset must preserve it.
    ModelManager::reset();
    EXPECT_FALSE(ModelManager::instance().initialize({}, {}, source(true)));
    EXPECT_FALSE(std::filesystem::exists(m_cache));
}

TEST_F(RemoteConfigTest, LocalPathsPreserveModelsOverridesAndLastRulesWin)
{
    ASSERT_NO_FATAL_FAILURE(cloneAtA());
    std::filesystem::path first=m_root/"first";
    std::filesystem::path second=m_root/"second";
    std::filesystem::path overrides=m_root/"overrides";
    ASSERT_NO_FATAL_FAILURE(writeFile(first/"models"/"local.json",
        R"({"models":[{"model":"local-model","provider":"mock"},{"model":"fixture-a","provider":"mock","ranking":71}]})"));
    ASSERT_NO_FATAL_FAILURE(writeFile(second/"models"/"second.json",
        R"({"models":[{"model":"second-model","provider":"mock"}]})"));
    ASSERT_NO_FATAL_FAILURE(writeFile(overrides/"override.json",
        R"({"models":[{"model":"fixture-a","provider":"mock","ranking":99}]})"));
    ASSERT_NO_FATAL_FAILURE(writeFile(first/"backends"/"gpu_backends.json",
        R"({"gpu_backends":[{"name":"first","match":["first-gpu"],"backend_priority":["rocm"]}]})"));
    ASSERT_NO_FATAL_FAILURE(writeFile(second/"backends"/"gpu_backends.json",
        R"({"gpu_backends":[{"name":"second","match":["second-gpu"],"disabled_backends":["rocm"],"backend_priority":["vulkan"]}]})"));

    ModelManager &manager=ModelManager::instance();
    ASSERT_TRUE(manager.initialize({first, second}, overrides, source()));
    EXPECT_EQ(manager.getModelProviderMap(), (std::map<std::string, std::string>{
        {"fixture-a", "mock"}, {"local-model", "mock"}, {"second-model", "mock"}}));
    ASSERT_TRUE(manager.getModelInfo("fixture-a").has_value());
    EXPECT_EQ(manager.getModelInfo("fixture-a")->ranking, 99);
    EXPECT_FALSE(manager.findGpuBackendRule("fixture-gpu").has_value());
    EXPECT_FALSE(manager.findGpuBackendRule("first-gpu").has_value());
    auto rule=manager.findGpuBackendRule("SECOND-GPU");
    ASSERT_TRUE(rule.has_value());
    EXPECT_EQ(rule->name, "second");
    EXPECT_EQ(rule->disabledBackends, (std::vector<std::string>{"rocm"}));
    EXPECT_EQ(rule->backendPriority, (std::vector<std::string>{"vulkan"}));
}

TEST_F(RemoteConfigTest, ReinitializeClearsStaleRules)
{
    ASSERT_NO_FATAL_FAILURE(cloneAtA());
    ModelManager &manager=ModelManager::instance();
    ASSERT_TRUE(manager.initialize({}, {}, source()));
    ASSERT_FALSE(manager.getGpuBackendRules().empty());
    RemoteConfigOptions empty=source();
    empty.localPath=m_root/"absent";
    EXPECT_FALSE(manager.initialize({}, {}, empty));
    EXPECT_TRUE(manager.getGpuBackendRules().empty());
    EXPECT_TRUE(manager.getModelProviderMap().empty());
    EXPECT_FALSE(std::filesystem::exists(empty.localPath));
}

TEST_F(RemoteConfigTest, ArbiterAIForwardsSourceAndRetainsLocalPaths)
{
    ASSERT_NO_FATAL_FAILURE(cloneAtA());
    std::filesystem::path local=m_root/"local";
    ASSERT_NO_FATAL_FAILURE(writeFile(local/"models"/"local.json",
        R"({"models":[{"model":"local-model","provider":"mock"}]})"));
    ASSERT_EQ(ArbiterAI::instance().initialize({local}, source()), ErrorCode::Success);
    EXPECT_EQ(ModelManager::instance().getModelProviderMap(), (std::map<std::string, std::string>{
        {"fixture-a", "mock"}, {"local-model", "mock"}}));
}

TEST_F(ConfigDownloaderTest, StandaloneCacheClonesUpdatesAndSelectsVersions)
{
    ConfigDownloader downloader;
    ASSERT_EQ(downloader.initialize(m_remote.string(), m_cache), ConfigDownloadStatus::Success);
    EXPECT_TRUE(std::filesystem::is_directory(m_cache/".git"));
    EXPECT_TRUE(downloader.hasCachedConfig());
    EXPECT_EQ(readFile(m_cache/modelPath), modelA);
    m_commitA=revision("HEAD");

    ASSERT_NO_FATAL_FAILURE(dirtyCache());
    ASSERT_NO_FATAL_FAILURE(advanceRemote());
    downloader.setRefreshInterval(std::chrono::seconds(0));
    ASSERT_EQ(downloader.refresh(), ConfigDownloadStatus::Success);
    m_commitB=revision("refs/remotes/origin/main");
    EXPECT_NE(m_commitB, m_commitA);
    EXPECT_EQ(revision("HEAD"), m_commitB);
    EXPECT_EQ(readFile(m_cache/modelPath), modelB);
    EXPECT_EQ(readFile(m_cache/"staged.txt"), "original\n");

    ASSERT_EQ(downloader.initialize(m_remote.string(), m_cache, "fixture-a"), ConfigDownloadStatus::Success);
    EXPECT_EQ(revision("HEAD"), m_commitA);
    EXPECT_EQ(readFile(m_cache/modelPath), modelA);
    ASSERT_EQ(downloader.initialize(m_remote.string(), m_cache, m_commitB), ConfigDownloadStatus::Success);
    EXPECT_EQ(revision("HEAD"), m_commitB);
    EXPECT_EQ(readFile(m_cache/modelPath), modelB);
}

TEST_F(ConfigDownloaderTest, OpenCachedDisablesRefreshAfterEarlierSynchronization)
{
    ConfigDownloader downloader;
    ASSERT_EQ(downloader.initialize(m_remote.string(), m_cache), ConfigDownloadStatus::Success);
    std::string commitA=revision("HEAD");
    ASSERT_NO_FATAL_FAILURE(advanceRemote());
    ASSERT_NO_FATAL_FAILURE(dirtyCache());
    FileSnapshot before=snapshotFiles(m_cache);
    downloader.setRefreshInterval(std::chrono::seconds(0));

    EXPECT_EQ(downloader.openCached(m_cache), ConfigDownloadStatus::FallbackToCache);
    EXPECT_EQ(downloader.refresh(), ConfigDownloadStatus::NotInitialized);
    EXPECT_EQ(downloader.getStatus(), ConfigDownloadStatus::FallbackToCache);
    EXPECT_EQ(snapshotFiles(m_cache), before);
    EXPECT_EQ(revision("HEAD"), commitA);
    EXPECT_EQ(readFile(m_cache/modelPath), dirtyModel);

    std::filesystem::path absent=m_root/"absent-read-only-cache";
    EXPECT_EQ(downloader.openCached(absent), ConfigDownloadStatus::NotInitialized);
    EXPECT_EQ(downloader.refresh(), ConfigDownloadStatus::NotInitialized);
    EXPECT_FALSE(std::filesystem::exists(absent));
}

TEST_F(ConfigDownloaderTest, InheritedGitEnvironmentCannotModifyCallerRepository)
{
    const std::filesystem::path sentinel=m_root/"sentinel";
    std::filesystem::create_directory(sentinel);
    ASSERT_EQ(git(sentinel, "init -q --initial-branch=main"), 0);
    ASSERT_EQ(git(sentinel, "config user.name 'Sentinel Owner'"), 0);
    ASSERT_EQ(git(sentinel, "config user.email sentinel@example.invalid"), 0);
    ASSERT_NO_FATAL_FAILURE(writeFile(sentinel/"sentinel.txt", "caller data\n"));
    ASSERT_EQ(git(sentinel, "add sentinel.txt"), 0);
    ASSERT_EQ(git(sentinel, "commit -q -m sentinel"), 0);
    // Include staged and unstaged caller edits as well as HEAD, refs and config.
    ASSERT_NO_FATAL_FAILURE(writeFile(sentinel/"sentinel.txt", "staged caller data\n"));
    ASSERT_EQ(git(sentinel, "add sentinel.txt"), 0);
    ASSERT_NO_FATAL_FAILURE(writeFile(sentinel/"sentinel.txt", "dirty caller data\n"));
    const FileSnapshot before=snapshotFiles(sentinel);
    const std::string gitDirectory=shellQuote((sentinel/".git").string());
    const std::string workTree=shellQuote(sentinel.string());
    const std::vector<std::string> environments={
        "GIT_DIR="+gitDirectory,
        "GIT_DIR="+gitDirectory+" GIT_WORK_TREE="+workTree,
        "GIT_DIR="+gitDirectory+" GIT_WORK_TREE="+workTree+
            " GIT_COMMON_DIR="+gitDirectory+
            " GIT_INDEX_FILE="+shellQuote((sentinel/".git/index").string())+
            " GIT_OBJECT_DIRECTORY="+shellQuote((sentinel/".git/objects").string())+
            " GIT_ALTERNATE_OBJECT_DIRECTORIES="+shellQuote((sentinel/".git/objects").string())+
            " GIT_CONFIG="+shellQuote((sentinel/".git/config").string())+
            " GIT_NAMESPACE=caller GIT_PREFIX=caller/ GIT_IMPLICIT_WORK_TREE=0"+
            " GIT_GRAFT_FILE="+shellQuote((sentinel/".git/info/grafts").string())+
            " GIT_SHALLOW_FILE="+shellQuote((sentinel/".git/shallow").string())+
            " GIT_NO_REPLACE_OBJECTS=1 GIT_REPLACE_REF_BASE=refs/caller/"+
            " GIT_CONFIG_PARAMETERS="+shellQuote("'user.name=Injected Owner'")+
            " GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=user.email"+
            " GIT_CONFIG_VALUE_0=injected@example.invalid"
    };
    const std::string executable=shellQuote(::testing::internal::GetArgvs().at(0));
    for(size_t index=0; index<environments.size(); ++index)
    {
        SCOPED_TRACE("inherited environment "+std::to_string(index));
        const std::filesystem::path output=m_root/("child-"+std::to_string(index)+".log");
        // Run the real fixture setup, standalone A/B sync, and both gitfile layouts.
        // Only the child inherits these variables; the parent never changes its environment.
        const std::string command=environments[index]+" "+executable+
            " --gtest_filter='ConfigDownloaderTest.StandaloneCacheClonesUpdatesAndSelectsVersions:OwnedLayouts/*'"+
            " --gtest_output= >"+shellQuote(output.string())+" 2>"+shellQuote(output.string()+".stderr");
        EXPECT_EQ(std::system(command.c_str()), 0)<<readFile(output)<<readFile(output.string()+".stderr");
        EXPECT_TRUE(snapshotFiles(sentinel)==before)
            <<"Caller HEAD/index/config/objects/refs or working files changed";
    }
}

class ConfigDownloaderGitfileTest : public ConfigDownloaderTest,
    public ::testing::WithParamInterface<bool>
{
protected:
    void convertToGitfile()
    {
        if(GetParam())
        {
            std::filesystem::path primary=m_root/"primary";
            std::filesystem::rename(m_cache, primary);
            ASSERT_EQ(git(primary, "worktree add -q --detach "+shellQuote(m_cache.string())+" "+m_commitA), 0);
            m_metadata=primary/".git";
        }
        else
        {
            ASSERT_EQ(git(m_root, "init -q --initial-branch=main"), 0);
            ASSERT_EQ(git(m_root, "-c protocol.file.allow=always submodule add -q --name cache "+
                shellQuote(m_remote.string())+" cache"), 0);
            ASSERT_EQ(git(m_root, "submodule absorbgitdirs cache"), 0);
            m_metadata=m_root/".git"/"modules"/"cache";
        }
        ASSERT_TRUE(std::filesystem::is_regular_file(m_cache/".git"));
        ASSERT_EQ(revision("HEAD"), m_commitA);
        ASSERT_EQ(revision("refs/remotes/origin/main"), m_commitA);
    }

    void expectPreserved(ConfigDownloader &downloader, const FileSnapshot &before,
        const FileSnapshot &workingFilesBefore)
    {
        EXPECT_EQ(revision("HEAD"), m_commitA)<<"gitfile HEAD moved";
        EXPECT_EQ(revision("refs/remotes/origin/main"), m_commitA)<<"gitfile remote-tracking ref advanced";
        FileSnapshot after=snapshotFiles(m_metadata);
        // Distinguish a fetch from a checkout, including linked-worktree FETCH_HEAD.
        for(const auto &entry:after)
        {
            if(std::filesystem::path(entry.first).filename()=="FETCH_HEAD")
            {
                auto previous=before.find(entry.first);
                EXPECT_NE(previous, before.end())<<"FETCH_HEAD created: "<<entry.first;
                if(previous!=before.end())
                {
                    EXPECT_EQ(entry.second, previous->second)<<"FETCH_HEAD changed: "<<entry.first;
                }
            }
        }
        EXPECT_TRUE(after==before)<<"Git metadata (including index, refs, logs and FETCH_HEAD) changed";
        EXPECT_TRUE(snapshotFiles(m_cache)==workingFilesBefore)<<"Working files changed";
        EXPECT_EQ(readFile(m_cache/modelPath), dirtyModel)<<"Dirty tracked model was overwritten";
        EXPECT_EQ(readFile(m_cache/"staged.txt"), "staged edit\n")<<"Staged tracked file was overwritten";
        EXPECT_TRUE(downloader.hasCachedConfig());
        EXPECT_EQ(nlohmann::json::parse(readFile(m_cache/modelPath)).at("models").at(0).at("model"), "dirty-local-model");
        EXPECT_EQ(nlohmann::json::parse(readFile(m_cache/rulesPath)).at("gpu_backends").at(0).
            at("backend_priority").at(0), "vulkan");
    }
};

TEST_P(ConfigDownloaderGitfileTest, InitializePreservesCheckoutWithoutFetching)
{
    ASSERT_NO_FATAL_FAILURE(cloneAtA());
    ASSERT_NO_FATAL_FAILURE(convertToGitfile());
    ASSERT_NO_FATAL_FAILURE(dirtyCache());
    ASSERT_NO_FATAL_FAILURE(advanceRemote());
    FileSnapshot before=snapshotFiles(m_metadata);
    FileSnapshot workingFilesBefore=snapshotFiles(m_cache);

    ConfigDownloader downloader;
    EXPECT_EQ(downloader.initialize(m_remote.string(), m_cache), ConfigDownloadStatus::FallbackToCache);
    expectPreserved(downloader, before, workingFilesBefore);
}

TEST_P(ConfigDownloaderGitfileTest, RefreshRechecksConvertedCheckoutWithoutFetching)
{
    ASSERT_NO_FATAL_FAILURE(cloneAtA());
    ConfigDownloader downloader;
    ASSERT_EQ(downloader.initialize(m_remote.string(), m_cache), ConfigDownloadStatus::Success);
    ASSERT_NO_FATAL_FAILURE(convertToGitfile());
    ASSERT_NO_FATAL_FAILURE(dirtyCache());
    ASSERT_NO_FATAL_FAILURE(advanceRemote());
    FileSnapshot before=snapshotFiles(m_metadata);
    FileSnapshot workingFilesBefore=snapshotFiles(m_cache);

    downloader.setRefreshInterval(std::chrono::seconds(0));
    EXPECT_EQ(downloader.refresh(), ConfigDownloadStatus::FallbackToCache);
    expectPreserved(downloader, before, workingFilesBefore);
}

TEST_P(ConfigDownloaderGitfileTest, RefreshRechecksConvertedCheckoutBeforeInterval)
{
    ASSERT_NO_FATAL_FAILURE(cloneAtA());
    ConfigDownloader downloader;
    ASSERT_EQ(downloader.initialize(m_remote.string(), m_cache), ConfigDownloadStatus::Success);
    ASSERT_NO_FATAL_FAILURE(convertToGitfile());
    ASSERT_NO_FATAL_FAILURE(dirtyCache());
    ASSERT_NO_FATAL_FAILURE(advanceRemote());
    FileSnapshot before=snapshotFiles(m_metadata);
    FileSnapshot workingFilesBefore=snapshotFiles(m_cache);

    EXPECT_EQ(downloader.refresh(), ConfigDownloadStatus::FallbackToCache);
    EXPECT_EQ(downloader.getStatus(), ConfigDownloadStatus::FallbackToCache);
    expectPreserved(downloader, before, workingFilesBefore);
}

TEST_P(ConfigDownloaderGitfileTest, GitfileWithoutConfigsRemainsReadOnly)
{
    ASSERT_NO_FATAL_FAILURE(cloneAtA());
    ASSERT_NO_FATAL_FAILURE(convertToGitfile());
    ASSERT_TRUE(std::filesystem::remove(m_cache/modelPath));
    ASSERT_TRUE(std::filesystem::remove(m_cache/rulesPath));
    ASSERT_NO_FATAL_FAILURE(advanceRemote());
    FileSnapshot before=snapshotFiles(m_metadata);
    FileSnapshot workingFilesBefore=snapshotFiles(m_cache);

    ConfigDownloader downloader;
    EXPECT_EQ(downloader.initialize(m_remote.string(), m_cache), ConfigDownloadStatus::NotInitialized);
    EXPECT_FALSE(downloader.hasCachedConfig());
    downloader.setRefreshInterval(std::chrono::seconds(0));
    EXPECT_EQ(downloader.refresh(), ConfigDownloadStatus::NotInitialized);
    EXPECT_EQ(downloader.getStatus(), ConfigDownloadStatus::NotInitialized);
    EXPECT_EQ(revision("HEAD"), m_commitA);
    EXPECT_EQ(revision("refs/remotes/origin/main"), m_commitA);
    EXPECT_TRUE(snapshotFiles(m_metadata)==before)<<"Git metadata changed";
    EXPECT_TRUE(snapshotFiles(m_cache)==workingFilesBefore)<<"Working files changed";
}

INSTANTIATE_TEST_SUITE_P(OwnedLayouts, ConfigDownloaderGitfileTest, ::testing::Values(false, true),
    [](const ::testing::TestParamInfo<bool> &parameter)
    {
        return parameter.param?"LinkedWorktree":"Submodule";
    });

} // namespace arbiterAI
