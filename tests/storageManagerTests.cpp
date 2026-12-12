#include "arbiterAI/storageManager.h"
#include <gtest/gtest.h>
#include <fstream>
#include <filesystem>
#include <thread>
#include <chrono>
#include <nlohmann/json.hpp>

namespace arbiterAI
{

class StorageManagerTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        StorageManager::reset();

        m_testDir="sm_test_models";
        std::filesystem::create_directories(m_testDir);
    }

    void TearDown() override
    {
        StorageManager::instance().shutdown();
        std::filesystem::remove_all(m_testDir);
    }

    void createDummyGguf(const std::string &filename, int64_t sizeBytes)
    {
        std::filesystem::path path=m_testDir/filename;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary);
        std::string data(static_cast<size_t>(sizeBytes), '\0');
        out.write(data.data(), sizeBytes);
        out.close();
    }

    nlohmann::json persistedModels()
    {
        std::ifstream file(m_testDir/"model_usage.json");
        nlohmann::json data;
        file>>data;
        return data.at("models");
    }

    void enableImmediateCleanup()
    {
        CleanupPolicy policy;
        policy.maxAge=std::chrono::hours{0};
        policy.targetFreePercent=0.0;
        StorageManager::instance().setCleanupPolicy(policy);
    }

    std::filesystem::path m_testDir;
};

// ========== Initialization ==========

TEST_F(StorageManagerTest, InitializeCreatesDirectory)
{
    std::filesystem::path subdir=m_testDir/"subdir"/"models";
    StorageManager::instance().initialize(subdir);

    EXPECT_TRUE(std::filesystem::exists(subdir));
}

TEST_F(StorageManagerTest, GetStorageInfoReturnsValidData)
{
    StorageManager::instance().initialize(m_testDir);

    StorageInfo info=StorageManager::instance().getStorageInfo();

    EXPECT_EQ(info.modelsDirectory, m_testDir);
    EXPECT_GT(info.totalDiskBytes, 0);
    EXPECT_GT(info.freeDiskBytes, 0);
    EXPECT_EQ(info.usedByModelsBytes, 0);
    EXPECT_EQ(info.modelCount, 0);
}

// ========== Storage Limit ==========

TEST_F(StorageManagerTest, SetAndGetStorageLimit)
{
    StorageManager::instance().initialize(m_testDir);

    int64_t limit=10LL*1024*1024*1024; // 10 GB
    StorageManager::instance().setStorageLimit(limit);

    EXPECT_EQ(StorageManager::instance().getStorageLimit(), limit);
}

TEST_F(StorageManagerTest, CanDownloadRespectsLimit)
{
    StorageManager::instance().initialize(m_testDir);

    // Set a small limit
    StorageManager::instance().setStorageLimit(100*1024*1024); // 100 MB

    EXPECT_TRUE(StorageManager::instance().canDownload(50*1024*1024));  // 50 MB fits
    EXPECT_FALSE(StorageManager::instance().canDownload(200*1024*1024)); // 200 MB doesn't
}

TEST_F(StorageManagerTest, CanDownloadWithZeroLimitUsesFreeDisk)
{
    StorageManager::instance().initialize(m_testDir);

    // 0 = use all free disk space
    StorageManager::instance().setStorageLimit(0);

    // A small download should always fit
    EXPECT_TRUE(StorageManager::instance().canDownload(1024));
}

// ========== Registration ==========

TEST_F(StorageManagerTest, RegisterDownloadAddsEntry)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "test-q4.gguf", 4370*1024*1024LL);

    std::vector<DownloadedModelFile> models=StorageManager::instance().getDownloadedModels();

    ASSERT_EQ(models.size(), 1u);
    EXPECT_EQ(models[0].modelName, "test-model");
    EXPECT_EQ(models[0].variant, "Q4_K_M");
    EXPECT_EQ(models[0].filename, "test-q4.gguf");
    EXPECT_EQ(models[0].fileSizeBytes, 4370*1024*1024LL);
    EXPECT_EQ(models[0].usageCount, 0);
    EXPECT_FALSE(models[0].hotReady);
    EXPECT_FALSE(models[0].isProtected);
}

TEST_F(StorageManagerTest, RegisterDuplicateUpdatesEntry)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "test-q4.gguf", 4000*1024*1024LL);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "test-q4-v2.gguf", 4500*1024*1024LL);

    std::vector<DownloadedModelFile> models=StorageManager::instance().getDownloadedModels();

    ASSERT_EQ(models.size(), 1u);
    EXPECT_EQ(models[0].filename, "test-q4-v2.gguf");
    EXPECT_EQ(models[0].fileSizeBytes, 4500*1024*1024LL);
}

TEST_F(StorageManagerTest, MultipleVariantsTrackedSeparately)
{
    StorageManager::instance().initialize(m_testDir);

    createDummyGguf("test-q4.gguf", 1024);
    createDummyGguf("test-q8.gguf", 2048);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "test-q4.gguf", 1024);
    StorageManager::instance().registerDownload("test-model", "Q8_0", "test-q8.gguf", 2048);

    std::vector<DownloadedModelFile> models=StorageManager::instance().getDownloadedModels();
    EXPECT_EQ(models.size(), 2u);

    StorageInfo info=StorageManager::instance().getStorageInfo();
    EXPECT_EQ(info.usedByModelsBytes, 3072);
    EXPECT_EQ(info.modelCount, 2);
}

// ========== Usage Tracking ==========

TEST_F(StorageManagerTest, RecordUsageUpdatesCount)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "test-q4.gguf", 1024*1024LL);

    StorageManager::instance().recordUsage("test-model", "Q4_K_M");
    StorageManager::instance().recordUsage("test-model", "Q4_K_M");
    StorageManager::instance().recordUsage("test-model", "Q4_K_M");

    std::optional<DownloadedModelFile> stats=StorageManager::instance().getVariantStats("test-model", "Q4_K_M");

    ASSERT_TRUE(stats.has_value());
    EXPECT_EQ(stats->usageCount, 3);
}

TEST_F(StorageManagerTest, RecordUsageUpdatesLastUsedTime)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "test-q4.gguf", 1024*1024LL);

    auto before=std::chrono::system_clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    StorageManager::instance().recordUsage("test-model", "Q4_K_M");

    std::optional<DownloadedModelFile> stats=StorageManager::instance().getVariantStats("test-model", "Q4_K_M");

    ASSERT_TRUE(stats.has_value());
    EXPECT_GE(stats->lastUsedAt, before);
}

TEST_F(StorageManagerTest, RecordUsageForUnknownVariantIsNoOp)
{
    StorageManager::instance().initialize(m_testDir);

    // Should not crash
    StorageManager::instance().recordUsage("nonexistent", "Q4_K_M");

    std::vector<DownloadedModelFile> models=StorageManager::instance().getDownloadedModels();
    EXPECT_EQ(models.size(), 0u);
}

// ========== Model/Variant Stats ==========

TEST_F(StorageManagerTest, GetModelStatsReturnsAllVariants)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 4000*1024*1024LL);
    StorageManager::instance().registerDownload("test-model", "Q8_0", "q8.gguf", 8000*1024*1024LL);
    StorageManager::instance().registerDownload("other-model", "Q4_K_M", "other.gguf", 3000*1024*1024LL);

    std::vector<DownloadedModelFile> stats=StorageManager::instance().getModelStats("test-model");

    EXPECT_EQ(stats.size(), 2u);
}

TEST_F(StorageManagerTest, GetVariantStatsReturnsNulloptForMissing)
{
    StorageManager::instance().initialize(m_testDir);

    std::optional<DownloadedModelFile> stats=StorageManager::instance().getVariantStats("nonexistent", "Q4_K_M");

    EXPECT_FALSE(stats.has_value());
}

// ========== Hot Ready Flag ==========

TEST_F(StorageManagerTest, SetHotReadyOnVariant)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1024*1024LL);

    bool found=StorageManager::instance().setHotReady("test-model", "Q4_K_M", true);

    EXPECT_TRUE(found);

    std::optional<DownloadedModelFile> stats=StorageManager::instance().getVariantStats("test-model", "Q4_K_M");
    ASSERT_TRUE(stats.has_value());
    EXPECT_TRUE(stats->hotReady);
}

TEST_F(StorageManagerTest, ClearHotReadyOnVariant)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1024*1024LL);
    StorageManager::instance().setHotReady("test-model", "Q4_K_M", true);
    StorageManager::instance().setHotReady("test-model", "Q4_K_M", false);

    std::optional<DownloadedModelFile> stats=StorageManager::instance().getVariantStats("test-model", "Q4_K_M");
    ASSERT_TRUE(stats.has_value());
    EXPECT_FALSE(stats->hotReady);
}

TEST_F(StorageManagerTest, SetHotReadyOnUnknownVariantReturnsFalse)
{
    StorageManager::instance().initialize(m_testDir);

    bool found=StorageManager::instance().setHotReady("nonexistent", "Q4_K_M", true);

    EXPECT_FALSE(found);
}

// ========== Protected Flag ==========

TEST_F(StorageManagerTest, SetProtectedOnVariant)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1024*1024LL);

    bool found=StorageManager::instance().setProtected("test-model", "Q4_K_M", true);

    EXPECT_TRUE(found);

    std::optional<DownloadedModelFile> stats=StorageManager::instance().getVariantStats("test-model", "Q4_K_M");
    ASSERT_TRUE(stats.has_value());
    EXPECT_TRUE(stats->isProtected);
}

TEST_F(StorageManagerTest, ClearProtectedOnVariant)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1024*1024LL);
    StorageManager::instance().setProtected("test-model", "Q4_K_M", true);
    StorageManager::instance().setProtected("test-model", "Q4_K_M", false);

    std::optional<DownloadedModelFile> stats=StorageManager::instance().getVariantStats("test-model", "Q4_K_M");
    ASSERT_TRUE(stats.has_value());
    EXPECT_FALSE(stats->isProtected);
}

// ========== Guarded (hot ready OR protected) ==========

TEST_F(StorageManagerTest, IsGuardedWhenHotReady)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1024*1024LL);
    StorageManager::instance().setHotReady("test-model", "Q4_K_M", true);

    EXPECT_TRUE(StorageManager::instance().isGuarded("test-model", "Q4_K_M"));
}

TEST_F(StorageManagerTest, IsGuardedWhenProtected)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1024*1024LL);
    StorageManager::instance().setProtected("test-model", "Q4_K_M", true);

    EXPECT_TRUE(StorageManager::instance().isGuarded("test-model", "Q4_K_M"));
}

TEST_F(StorageManagerTest, NotGuardedByDefault)
{
    StorageManager::instance().initialize(m_testDir);

    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1024*1024LL);

    EXPECT_FALSE(StorageManager::instance().isGuarded("test-model", "Q4_K_M"));
}

TEST_F(StorageManagerTest, IsGuardedReturnsFalseForUnknown)
{
    StorageManager::instance().initialize(m_testDir);

    EXPECT_FALSE(StorageManager::instance().isGuarded("nonexistent", "Q4_K_M"));
}

// ========== Deletion ==========

TEST_F(StorageManagerTest, DeleteModelFileRemovesFromDisk)
{
    StorageManager::instance().initialize(m_testDir);

    createDummyGguf("test-q4.gguf", 1024);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "test-q4.gguf", 1024);

    int64_t freed=0;
    bool result=StorageManager::instance().deleteModelFile("test-model", "Q4_K_M", freed);

    EXPECT_TRUE(result);
    EXPECT_GT(freed, 0);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"test-q4.gguf"));

    // Entry should be removed
    std::vector<DownloadedModelFile> models=StorageManager::instance().getDownloadedModels();
    EXPECT_EQ(models.size(), 0u);
}

TEST_F(StorageManagerTest, DeleteGuardedHotReadyVariantFails)
{
    StorageManager::instance().initialize(m_testDir);

    createDummyGguf("test-q4.gguf", 1024);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "test-q4.gguf", 1024);
    StorageManager::instance().setHotReady("test-model", "Q4_K_M", true);

    int64_t freed=0;
    bool result=StorageManager::instance().deleteModelFile("test-model", "Q4_K_M", freed);

    EXPECT_FALSE(result);
    EXPECT_EQ(freed, 0);
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"test-q4.gguf"));
}

TEST_F(StorageManagerTest, DeleteGuardedProtectedVariantFails)
{
    StorageManager::instance().initialize(m_testDir);

    createDummyGguf("test-q4.gguf", 1024);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "test-q4.gguf", 1024);
    StorageManager::instance().setProtected("test-model", "Q4_K_M", true);

    int64_t freed=0;
    bool result=StorageManager::instance().deleteModelFile("test-model", "Q4_K_M", freed);

    EXPECT_FALSE(result);
    EXPECT_EQ(freed, 0);
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"test-q4.gguf"));
}

TEST_F(StorageManagerTest, DeleteNonexistentModelReturnsFalse)
{
    StorageManager::instance().initialize(m_testDir);

    int64_t freed=0;
    bool result=StorageManager::instance().deleteModelFile("nonexistent", "Q4_K_M", freed);

    EXPECT_FALSE(result);
}

// ========== Directory Scanning ==========

TEST_F(StorageManagerTest, ScanPicksUpUntrackedGgufFiles)
{
    createDummyGguf("untracked-model.gguf", 2048);

    StorageManager::instance().initialize(m_testDir);

    std::vector<DownloadedModelFile> models=StorageManager::instance().getDownloadedModels();

    // Should have found the GGUF file
    ASSERT_EQ(models.size(), 1u);
    EXPECT_EQ(models[0].filename, "untracked-model.gguf");
    EXPECT_EQ(models[0].fileSizeBytes, 2048);
}

// ========== Cleanup ==========

TEST_F(StorageManagerTest, SetAndGetCleanupPolicy)
{
    StorageManager::instance().initialize(m_testDir);

    CleanupPolicy policy;
    policy.enabled=true;
    policy.maxAge=std::chrono::hours{14*24}; // 14 days
    policy.checkInterval=std::chrono::hours{12};
    policy.targetFreePercent=30.0;

    StorageManager::instance().setCleanupPolicy(policy);

    CleanupPolicy result=StorageManager::instance().getCleanupPolicy();

    EXPECT_TRUE(result.enabled);
    EXPECT_EQ(result.maxAge.count(), 14*24);
    EXPECT_EQ(result.checkInterval.count(), 12);
    EXPECT_DOUBLE_EQ(result.targetFreePercent, 30.0);
}

TEST_F(StorageManagerTest, PreviewCleanupReturnsNoGuardedCandidates)
{
    StorageManager::instance().initialize(m_testDir);

    createDummyGguf("old-model.gguf", 1024);
    StorageManager::instance().registerDownload("old-model", "Q4_K_M", "old-model.gguf", 1024);
    StorageManager::instance().setProtected("old-model", "Q4_K_M", true);

    std::vector<CleanupCandidate> candidates=StorageManager::instance().previewCleanup();

    // Protected variant should not be a candidate
    for(const CleanupCandidate &c:candidates)
    {
        EXPECT_NE(c.modelName, "old-model");
    }
}

TEST_F(StorageManagerTest, PreviewCleanupReturnsNoHotReadyCandidates)
{
    StorageManager::instance().initialize(m_testDir);

    createDummyGguf("hot-model.gguf", 1024);
    StorageManager::instance().registerDownload("hot-model", "Q4_K_M", "hot-model.gguf", 1024);
    StorageManager::instance().setHotReady("hot-model", "Q4_K_M", true);

    std::vector<CleanupCandidate> candidates=StorageManager::instance().previewCleanup();

    for(const CleanupCandidate &c:candidates)
    {
        EXPECT_NE(c.modelName, "hot-model");
    }
}

TEST_F(StorageManagerTest, RunCleanupDeletesStaleCandidates)
{
    StorageManager::instance().initialize(m_testDir);

    // Set a very short max age so everything qualifies
    CleanupPolicy policy;
    policy.enabled=true;
    policy.maxAge=std::chrono::hours{0};
    policy.targetFreePercent=0.0;
    StorageManager::instance().setCleanupPolicy(policy);

    createDummyGguf("stale.gguf", 2048);
    StorageManager::instance().registerDownload("stale-model", "Q4_K_M", "stale.gguf", 2048);

    int64_t freed=StorageManager::instance().runCleanup();

    EXPECT_GT(freed, 0);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"stale.gguf"));
}

TEST_F(StorageManagerTest, RunCleanupSkipsGuardedVariants)
{
    StorageManager::instance().initialize(m_testDir);

    CleanupPolicy policy;
    policy.enabled=true;
    policy.maxAge=std::chrono::hours{0};
    policy.targetFreePercent=0.0;
    StorageManager::instance().setCleanupPolicy(policy);

    createDummyGguf("guarded.gguf", 2048);
    StorageManager::instance().registerDownload("guarded-model", "Q4_K_M", "guarded.gguf", 2048);
    StorageManager::instance().setProtected("guarded-model", "Q4_K_M", true);

    int64_t freed=StorageManager::instance().runCleanup();

    EXPECT_EQ(freed, 0);
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"guarded.gguf"));
}

// ========== Persistence ==========

TEST_F(StorageManagerTest, FlushAndReloadPreservesData)
{
    // Initialize, register, set flags, flush
    {
        StorageManager::instance().initialize(m_testDir);
        createDummyGguf("test-q4.gguf", 4000);
        StorageManager::instance().registerDownload("test-model", "Q4_K_M", "test-q4.gguf", 4000LL);
        StorageManager::instance().recordUsage("test-model", "Q4_K_M");
        StorageManager::instance().recordUsage("test-model", "Q4_K_M");
        StorageManager::instance().setHotReady("test-model", "Q4_K_M", true);
        StorageManager::instance().setProtected("test-model", "Q4_K_M", true);
        StorageManager::instance().flush();
    }

    // Reset and reinitialize — should reload from disk
    StorageManager::reset();
    StorageManager::instance().initialize(m_testDir);

    std::optional<DownloadedModelFile> stats=StorageManager::instance().getVariantStats("test-model", "Q4_K_M");

    ASSERT_TRUE(stats.has_value());
    EXPECT_EQ(stats->modelName, "test-model");
    EXPECT_EQ(stats->variant, "Q4_K_M");
    EXPECT_EQ(stats->filename, "test-q4.gguf");
    EXPECT_EQ(stats->usageCount, 2);
    EXPECT_TRUE(stats->hotReady);
    EXPECT_TRUE(stats->isProtected);
}

// ========== Delete All Variants of a Model ==========

TEST_F(StorageManagerTest, DeleteAllVariantsOfModel)
{
    StorageManager::instance().initialize(m_testDir);

    createDummyGguf("q4.gguf", 1024);
    createDummyGguf("q8.gguf", 2048);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1024);
    StorageManager::instance().registerDownload("test-model", "Q8_0", "q8.gguf", 2048);

    int64_t freed=0;
    bool result=StorageManager::instance().deleteModelFile("test-model", "", freed);

    EXPECT_TRUE(result);
    EXPECT_GT(freed, 0);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"q4.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"q8.gguf"));

    std::vector<DownloadedModelFile> models=StorageManager::instance().getDownloadedModels();
    EXPECT_EQ(models.size(), 0u);
}

TEST_F(StorageManagerTest, DeleteAllVariantsFailsIfAnyGuarded)
{
    StorageManager::instance().initialize(m_testDir);

    createDummyGguf("q4.gguf", 1024);
    createDummyGguf("q8.gguf", 2048);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1024);
    StorageManager::instance().registerDownload("test-model", "Q8_0", "q8.gguf", 2048);
    StorageManager::instance().setProtected("test-model", "Q8_0", true);

    int64_t freed=0;
    bool result=StorageManager::instance().deleteModelFile("test-model", "", freed);

    EXPECT_FALSE(result);
    // Both files should still exist since one is guarded
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"q4.gguf"));
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"q8.gguf"));
}

TEST_F(StorageManagerTest, DeletingAVariantKeepsTheAdapterAnotherVariantShares)
{
    StorageManager::instance().initialize(m_testDir);

    createDummyGguf("q4.gguf", 1024);
    createDummyGguf("q8.gguf", 2048);
    createDummyGguf("mmproj.gguf", 512);
    createDummyGguf("adapter.gguf", 256);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1792,
        {"mmproj.gguf", "adapter.gguf"});
    StorageManager::instance().registerDownload("test-model", "Q8_0", "q8.gguf", 2816,
        {"mmproj.gguf", "adapter.gguf"});

    int64_t freed=0;
    ASSERT_TRUE(StorageManager::instance().deleteModelFile("test-model", "Q4_K_M", freed));
    EXPECT_EQ(freed, 1024);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"q4.gguf"));
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"q8.gguf"));
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"mmproj.gguf"));
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"adapter.gguf"));
    std::optional<DownloadedModelFile> survivor=StorageManager::instance().getVariantStats("test-model", "Q8_0");
    ASSERT_TRUE(survivor.has_value());
    EXPECT_EQ(survivor->filename, "q8.gguf");
    EXPECT_EQ(survivor->fileSizeBytes, 2816);
    EXPECT_EQ(survivor->additionalFiles, (std::vector<std::string>{"mmproj.gguf", "adapter.gguf"}));

    // the last variant that lists it takes it along
    ASSERT_TRUE(StorageManager::instance().deleteModelFile("test-model", "Q8_0", freed));
    EXPECT_EQ(freed, 2816);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"q8.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"mmproj.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"adapter.gguf"));

    createDummyGguf("q4.gguf", 1024);
    createDummyGguf("q8.gguf", 2048);
    createDummyGguf("adapter.gguf", 512);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1536, {"adapter.gguf"});
    StorageManager::instance().registerDownload("test-model", "Q8_0", "q8.gguf", 2560, {"adapter.gguf"});
    ASSERT_TRUE(StorageManager::instance().deleteModelFile("test-model", "", freed));
    EXPECT_EQ(freed, 3584);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"adapter.gguf"));
}

TEST_F(StorageManagerTest, NormalizedSharingAcrossPrimaryAndAdditionalRoles)
{
    StorageManager::instance().initialize(m_testDir);

    for(bool deletingPrimary:{false, true})
    {
        for(bool survivingPrimary:{false, true})
        {
            SCOPED_TRACE(::testing::Message()<<"deletingPrimary="<<deletingPrimary
                <<", survivingPrimary="<<survivingPrimary);
            std::string prefix=std::to_string(deletingPrimary)+std::to_string(survivingPrimary);
            std::string shared="Q4_K_M/"+prefix+"-shared.gguf";
            std::string privateA=prefix+"-a.gguf";
            std::string privateB=prefix+"-b.gguf";
            createDummyGguf(shared, 512);
            createDummyGguf(privateA, 128);
            createDummyGguf(privateB, 256);
            StorageManager::instance().registerDownload("deleting", prefix,
                deletingPrimary ? shared : privateA, 640,
                deletingPrimary ? std::vector<std::string>{privateA} :
                    std::vector<std::string>{shared, "./"+shared, privateA});
            StorageManager::instance().registerDownload("surviving", prefix,
                survivingPrimary ? "./"+shared : privateB, 768,
                survivingPrimary ? std::vector<std::string>{privateB} :
                    std::vector<std::string>{privateB, "./"+shared});
            StorageManager::instance().setProtected("surviving", prefix, true);

            int64_t freed=-1;
            EXPECT_TRUE(StorageManager::instance().deleteModelFile("deleting", prefix, freed));
            EXPECT_EQ(freed, 128);
            EXPECT_TRUE(std::filesystem::exists(m_testDir/shared));
            EXPECT_FALSE(std::filesystem::exists(m_testDir/privateA));
            EXPECT_TRUE(std::filesystem::exists(m_testDir/privateB));
            EXPECT_TRUE(StorageManager::instance().getVariantStats("surviving", prefix).has_value());

            StorageManager::instance().setProtected("surviving", prefix, false);
            EXPECT_TRUE(StorageManager::instance().deleteModelFile("surviving", prefix, freed));
            EXPECT_EQ(freed, 768);
            EXPECT_FALSE(std::filesystem::exists(m_testDir/shared));
            EXPECT_FALSE(std::filesystem::exists(m_testDir/privateB));
        }
    }
}

TEST_F(StorageManagerTest, DeleteAllVariantsCountsInternalSharingAndKeepsOtherModels)
{
    StorageManager::instance().initialize(m_testDir);
    createDummyGguf("q4.gguf", 1024);
    createDummyGguf("q8.gguf", 2048);
    createDummyGguf("internal.gguf", 512);
    createDummyGguf("external.gguf", 256);
    createDummyGguf("other.gguf", 128);
    StorageManager::instance().registerDownload("target", "Q4_K_M", "q4.gguf", 1792,
        {"internal.gguf", "./internal.gguf", "external.gguf"});
    StorageManager::instance().registerDownload("target", "Q8_0", "q8.gguf", 2816,
        {"./internal.gguf", "external.gguf"});
    StorageManager::instance().registerDownload("other", "Q4_K_M", "other.gguf", 384,
        {"./external.gguf"});
    StorageManager::instance().setHotReady("other", "Q4_K_M", true);

    int64_t freed=-1;
    EXPECT_TRUE(StorageManager::instance().deleteModelFile("target", "", freed));
    EXPECT_EQ(freed, 3584);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"q4.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"q8.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"internal.gguf"));
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"external.gguf"));
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"other.gguf"));
    EXPECT_TRUE(StorageManager::instance().getModelStats("target").empty());
    EXPECT_TRUE(StorageManager::instance().getVariantStats("other", "Q4_K_M").has_value());
}

TEST_F(StorageManagerTest, CleanupRemovesNestedShardsProjectorAndAdapter)
{
    StorageManager::instance().initialize(m_testDir);
    enableImmediateCleanup();
    createDummyGguf("part-1.gguf", 1024);
    createDummyGguf("Q4_K_M/part-2.gguf", 2048);
    createDummyGguf("Q4_K_M/mmproj.gguf", 512);
    createDummyGguf("Q4_K_M/adapter.gguf", 256);
    StorageManager::instance().registerDownload("stale", "Q4_K_M", "part-1.gguf", 9999,
        {"Q4_K_M/part-2.gguf", "./Q4_K_M/part-2.gguf",
            "Q4_K_M/mmproj.gguf", "Q4_K_M/adapter.gguf"});

    EXPECT_EQ(StorageManager::instance().runCleanup(), 3840);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"part-1.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"Q4_K_M/part-2.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"Q4_K_M/mmproj.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"Q4_K_M/adapter.gguf"));
    EXPECT_FALSE(StorageManager::instance().getVariantStats("stale", "Q4_K_M").has_value());
}

TEST_F(StorageManagerTest, CleanupRetainsFilesOwnedByNonCandidatesUntilFinalOwner)
{
    StorageManager::instance().initialize(m_testDir);
    enableImmediateCleanup();
    createDummyGguf("shared.gguf", 512);
    createDummyGguf("stale-private.gguf", 64);
    StorageManager::instance().registerDownload("stale", "Q4_K_M", "shared.gguf", 576,
        {"stale-private.gguf"});
    for(const std::string &name:{"protected", "hot", "busy"})
    {
        createDummyGguf(name+".gguf", 128);
        StorageManager::instance().registerDownload(name, "Q4_K_M", name+".gguf", 640,
            {"./shared.gguf"});
    }
    StorageManager::instance().setProtected("protected", "Q4_K_M", true);
    StorageManager::instance().setHotReady("hot", "Q4_K_M", true);
    RuntimeStateMap states{{"busy", {"Q4_K_M", "Loaded", true}}};

    EXPECT_EQ(StorageManager::instance().runCleanup(states), 64);
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"shared.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"stale-private.gguf"));
    EXPECT_FALSE(StorageManager::instance().getVariantStats("stale", "Q4_K_M").has_value());
    for(const std::string &name:{"protected", "hot", "busy"})
    {
        EXPECT_TRUE(std::filesystem::exists(m_testDir/(name+".gguf")));
        EXPECT_TRUE(StorageManager::instance().getVariantStats(name, "Q4_K_M").has_value());
    }

    StorageManager::instance().setProtected("protected", "Q4_K_M", false);
    EXPECT_EQ(StorageManager::instance().runCleanup(states), 128);
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"shared.gguf"));
    StorageManager::instance().setHotReady("hot", "Q4_K_M", false);
    EXPECT_EQ(StorageManager::instance().runCleanup(states), 128);
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"shared.gguf"));
    EXPECT_EQ(StorageManager::instance().runCleanup(RuntimeStateMap{}), 640);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"shared.gguf"));
    EXPECT_TRUE(StorageManager::instance().getDownloadedModels().empty());
}

TEST_F(StorageManagerTest, UniquePhysicalUsageControlsQuota)
{
    StorageManager::instance().initialize(m_testDir);
    createDummyGguf("q4.gguf", 1024);
    createDummyGguf("q8.gguf", 2048);
    createDummyGguf("Q4_K_M/mmproj.gguf", 512);
    createDummyGguf("adapter.gguf", 256);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "q4.gguf", 1792,
        {"Q4_K_M/mmproj.gguf", "./Q4_K_M/mmproj.gguf", "adapter.gguf", "./q4.gguf"});
    StorageManager::instance().registerDownload("test-model", "Q8_0", "q8.gguf", 2816,
        {"./Q4_K_M/mmproj.gguf", "adapter.gguf"});
    StorageManager::instance().setStorageLimit(4096);

    StorageInfo info=StorageManager::instance().getStorageInfo();
    EXPECT_EQ(info.usedByModelsBytes, 3840);
    EXPECT_EQ(info.modelCount, 2);
    EXPECT_EQ(info.availableForModelsBytes, 256);
    EXPECT_TRUE(StorageManager::instance().canDownload(256));
    EXPECT_FALSE(StorageManager::instance().canDownload(257));
    EXPECT_EQ(StorageManager::instance().getVariantStats("test-model", "Q4_K_M")->fileSizeBytes, 1792);
    EXPECT_EQ(StorageManager::instance().getVariantStats("test-model", "Q8_0")->fileSizeBytes, 2816);
}

TEST_F(StorageManagerTest, DeletionCountsOnlySuccessfulPhysicalRemovals)
{
    StorageManager::instance().initialize(m_testDir);
    createDummyGguf("primary.gguf", 100);
    createDummyGguf("extra.gguf", 200);
    createDummyGguf("not-a-file/child", 300);
    StorageManager::instance().registerDownload("test-model", "Q4_K_M", "primary.gguf", 9999,
        {"extra.gguf", "./extra.gguf", "missing.gguf", "not-a-file"});

    EXPECT_EQ(StorageManager::instance().getStorageInfo().usedByModelsBytes, 300);
    int64_t freed=-1;
    StorageManager::instance().deleteModelFile("test-model", "Q4_K_M", freed);
    EXPECT_EQ(freed, 300);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"primary.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"extra.gguf"));
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"not-a-file/child"));
}

TEST_F(StorageManagerTest, ZeroByteManualDeletionSucceedsAndPersists)
{
    StorageManager::instance().initialize(m_testDir);
    createDummyGguf("owner.gguf", 128);
    createDummyGguf("shared.gguf", 512);
    StorageManager::instance().registerDownload("owner", "Q4_K_M", "owner.gguf", 640,
        {"shared.gguf"});
    StorageManager::instance().registerDownload("target", "Q4_K_M", "./shared.gguf", 0);
    StorageManager::instance().flush();

    int64_t freed=-1;
    EXPECT_TRUE(StorageManager::instance().deleteModelFile("target", "Q4_K_M", freed));
    EXPECT_EQ(freed, 0);
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"shared.gguf"));
    EXPECT_FALSE(StorageManager::instance().getVariantStats("target", "Q4_K_M").has_value());
    EXPECT_EQ(persistedModels().size(), 1u);
    StorageManager::instance().flush();
    StorageManager::reset();
    StorageManager::instance().initialize(m_testDir);
    EXPECT_FALSE(StorageManager::instance().getVariantStats("target", "Q4_K_M").has_value());
    EXPECT_TRUE(StorageManager::instance().getVariantStats("owner", "Q4_K_M").has_value());
}

TEST_F(StorageManagerTest, ZeroByteCleanupPersistsEntryRemoval)
{
    StorageManager::instance().initialize(m_testDir);
    enableImmediateCleanup();
    createDummyGguf("owner.gguf", 128);
    createDummyGguf("shared.gguf", 512);
    StorageManager::instance().registerDownload("owner", "Q4_K_M", "owner.gguf", 640,
        {"shared.gguf"});
    StorageManager::instance().setProtected("owner", "Q4_K_M", true);
    StorageManager::instance().registerDownload("target", "Q4_K_M", "./shared.gguf", 0);
    StorageManager::instance().flush();

    EXPECT_EQ(StorageManager::instance().runCleanup(RuntimeStateMap{}), 0);
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"shared.gguf"));
    EXPECT_FALSE(StorageManager::instance().getVariantStats("target", "Q4_K_M").has_value());
    EXPECT_EQ(persistedModels().size(), 1u);
    StorageManager::instance().flush();
    StorageManager::reset();
    StorageManager::instance().initialize(m_testDir);
    EXPECT_FALSE(StorageManager::instance().getVariantStats("target", "Q4_K_M").has_value());
    EXPECT_TRUE(StorageManager::instance().getVariantStats("owner", "Q4_K_M").has_value());
}

TEST_F(StorageManagerTest, MissingOnlyEntryRemovalSucceedsWithoutFreedBytes)
{
    StorageManager::instance().initialize(m_testDir);
    enableImmediateCleanup();
    for(bool cleanup:{false, true})
    {
        SCOPED_TRACE(::testing::Message()<<"cleanup="<<cleanup);
        StorageManager::instance().registerDownload("missing", "Q4_K_M", "missing.gguf", 9999,
            {"missing-extra.gguf", "./missing.gguf"});
        StorageManager::instance().flush();
        int64_t freed=-1;
        if(cleanup)
            freed=StorageManager::instance().runCleanup(RuntimeStateMap{});
        else
            EXPECT_TRUE(StorageManager::instance().deleteModelFile("missing", "Q4_K_M", freed));
        EXPECT_EQ(freed, 0);
        EXPECT_TRUE(StorageManager::instance().getDownloadedModels().empty());
        EXPECT_TRUE(persistedModels().empty());
    }
}

TEST_F(StorageManagerTest, CleanupFailureCountsRemovedFilesAndRetainsEntryForRetry)
{
    StorageManager::instance().initialize(m_testDir);
    enableImmediateCleanup();
    createDummyGguf("primary.gguf", 100);
    createDummyGguf("extra.gguf", 200);
    createDummyGguf("not-a-file/child", 300);
    StorageManager::instance().registerDownload("stale", "Q4_K_M", "primary.gguf", 9999,
        {"extra.gguf", "./extra.gguf", "missing.gguf", "not-a-file"});
    StorageManager::instance().flush();

    EXPECT_EQ(StorageManager::instance().runCleanup(RuntimeStateMap{}), 300);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"primary.gguf"));
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"extra.gguf"));
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"not-a-file/child"));
    EXPECT_TRUE(StorageManager::instance().getVariantStats("stale", "Q4_K_M").has_value());
    EXPECT_EQ(persistedModels().size(), 1u);
    EXPECT_EQ(StorageManager::instance().getStorageInfo().usedByModelsBytes, 0);

    std::filesystem::remove_all(m_testDir/"not-a-file");
    EXPECT_EQ(StorageManager::instance().runCleanup(RuntimeStateMap{}), 0);
    EXPECT_TRUE(StorageManager::instance().getDownloadedModels().empty());
    EXPECT_TRUE(persistedModels().empty());
}

TEST_F(StorageManagerTest, SharedPrimaryOwnersSurviveReload)
{
    StorageManager::instance().initialize(m_testDir);
    createDummyGguf("shared.gguf", 512);
    StorageManager::instance().registerDownload("target", "Q4_K_M", "shared.gguf", 512);
    StorageManager::instance().registerDownload("target", "Q8_0", "shared.gguf", 512);
    StorageManager::instance().setHotReady("target", "Q8_0", true);
    StorageManager::instance().registerDownload("guarded", "Q4_K_M", "shared.gguf", 512);
    StorageManager::instance().setProtected("guarded", "Q4_K_M", true);
    StorageManager::instance().flush();

    StorageManager::reset();
    StorageManager::instance().initialize(m_testDir);
    EXPECT_EQ(StorageManager::instance().getStorageInfo().modelCount, 3);
    EXPECT_EQ(StorageManager::instance().getStorageInfo().usedByModelsBytes, 512);
    EXPECT_TRUE(StorageManager::instance().isGuarded("target", "Q8_0"));
    EXPECT_TRUE(StorageManager::instance().isGuarded("guarded", "Q4_K_M"));

    int64_t freed=-1;
    EXPECT_TRUE(StorageManager::instance().deleteModelFile("target", "Q4_K_M", freed));
    EXPECT_EQ(freed, 0);
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"shared.gguf"));
    EXPECT_EQ(persistedModels().size(), 2u);
    EXPECT_FALSE(StorageManager::instance().deleteModelFile("target", "", freed));
    EXPECT_EQ(freed, 0);
    EXPECT_TRUE(StorageManager::instance().setHotReady("target", "Q8_0", false));
    EXPECT_TRUE(StorageManager::instance().deleteModelFile("target", "Q8_0", freed));
    EXPECT_EQ(freed, 0);
    EXPECT_TRUE(std::filesystem::exists(m_testDir/"shared.gguf"));
    EXPECT_TRUE(StorageManager::instance().isGuarded("guarded", "Q4_K_M"));
    EXPECT_EQ(persistedModels().size(), 1u);

    EXPECT_TRUE(StorageManager::instance().setProtected("guarded", "Q4_K_M", false));
    EXPECT_TRUE(StorageManager::instance().deleteModelFile("guarded", "Q4_K_M", freed));
    EXPECT_EQ(freed, 512);
    EXPECT_FALSE(std::filesystem::exists(m_testDir/"shared.gguf"));
    EXPECT_TRUE(persistedModels().empty());
}

TEST_F(StorageManagerTest, NormalizedTrackedFilesAreNotRediscoveredOnReload)
{
    for(bool sharedIsPrimary:{true, false})
    {
        SCOPED_TRACE(::testing::Message()<<"sharedIsPrimary="<<sharedIsPrimary);
        StorageManager::reset();
        std::filesystem::remove_all(m_testDir);
        std::filesystem::create_directories(m_testDir);
        StorageManager::instance().initialize(m_testDir);
        createDummyGguf("shared.gguf", 512);
        int64_t expectedBytes=512;
        if(sharedIsPrimary)
        {
            StorageManager::instance().registerDownload("target", "Q4_K_M", "./shared.gguf", 512);
        }
        else
        {
            createDummyGguf("private.gguf", 128);
            expectedBytes+=128;
            StorageManager::instance().registerDownload("target", "Q4_K_M", "private.gguf", 640,
                {"./shared.gguf"});
        }
        StorageManager::instance().flush();

        StorageManager::reset();
        StorageManager::instance().initialize(m_testDir);
        EXPECT_EQ(StorageManager::instance().getStorageInfo().modelCount, 1);
        EXPECT_EQ(StorageManager::instance().getStorageInfo().usedByModelsBytes, expectedBytes);
        EXPECT_FALSE(StorageManager::instance().getVariantStats("shared", "default").has_value());
        EXPECT_TRUE(StorageManager::instance().getVariantStats("target", "Q4_K_M").has_value());

        int64_t freed=-1;
        EXPECT_TRUE(StorageManager::instance().deleteModelFile("target", "Q4_K_M", freed));
        EXPECT_EQ(freed, expectedBytes);
        EXPECT_FALSE(std::filesystem::exists(m_testDir/"shared.gguf"));
        EXPECT_FALSE(std::filesystem::exists(m_testDir/"private.gguf"));
        EXPECT_EQ(StorageManager::instance().getStorageInfo().usedByModelsBytes, 0);
        EXPECT_TRUE(persistedModels().empty());
        StorageManager::reset();
        StorageManager::instance().initialize(m_testDir);
        EXPECT_EQ(StorageManager::instance().getStorageInfo().modelCount, 0);
    }
}

} // namespace arbiterAI
