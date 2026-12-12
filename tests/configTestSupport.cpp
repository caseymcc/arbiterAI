#include "configTestSupport.h"
#include "arbiterAI/modelManager.h"
#include <gtest/gtest.h>
#include <fstream>
#include <random>
#include <stdexcept>

namespace arbiterAI
{
namespace test
{
namespace
{

struct OwnedRoot {
    std::filesystem::path path;

    ~OwnedRoot()
    {
        std::error_code error;
        if(!path.empty())
            std::filesystem::remove_all(path, error);
    }
};

OwnedRoot currentRoot;

void startIsolatedConfig()
{
    if(!currentRoot.path.empty())
        std::filesystem::remove_all(currentRoot.path);
    currentRoot.path.clear();
    std::random_device random;
    for(int attempt=0; attempt<100; ++attempt)
    {
        std::filesystem::path candidate=std::filesystem::temp_directory_path()/
            ("arbiterai-test-config-"+std::to_string(random())+"-"+std::to_string(random()));
        if(std::filesystem::create_directory(candidate))
        {
            currentRoot.path=candidate;
            break;
        }
    }
    if(currentRoot.path.empty())
        throw std::runtime_error("Cannot create owned test config directory");

    RemoteConfigOptions source;
    source.enabled=false;
    source.url=(currentRoot.path/"unused-local-remote").string();
    source.localPath=currentRoot.path/"absent-cache";
    ModelManager::setDefaultConfigSync(false);
    ModelManager::setDefaultRemoteConfigOptions(source);
    ModelManager::reset();
}

class ConfigIsolationListener : public ::testing::EmptyTestEventListener
{
    void OnTestStart(const ::testing::TestInfo &) override
    {
        startIsolatedConfig();
    }

    void OnTestEnd(const ::testing::TestInfo &) override
    {
        ModelManager::reset();
        std::filesystem::remove_all(currentRoot.path);
        currentRoot.path.clear();
    }
};

std::filesystem::path copyInput(const std::filesystem::path &source, const std::string &name)
{
    std::filesystem::path destination=configTestRoot()/name;
    if(!std::filesystem::exists(destination))
    {
        std::filesystem::copy(source, destination, std::filesystem::copy_options::recursive);
        for(const std::filesystem::directory_entry &entry:std::filesystem::recursive_directory_iterator(destination))
        {
            if(entry.is_regular_file())
                std::filesystem::permissions(entry.path(), std::filesystem::perms::owner_read|
                    std::filesystem::perms::group_read|std::filesystem::perms::others_read);
        }
    }
    return destination;
}

}

void installConfigIsolation()
{
    // Google Test suppresses listener callbacks in re-executed death-test children.
    startIsolatedConfig();
    ::testing::UnitTest::GetInstance()->listeners().Append(new ConfigIsolationListener);
}

std::filesystem::path configTestRoot()
{
    if(currentRoot.path.empty())
        throw std::runtime_error("Test config support used outside a running test");
    return currentRoot.path;
}

std::string configPath(const std::string &name)
{
    return (configTestRoot()/name).string();
}

std::filesystem::path emptyLocalConfig()
{
    std::filesystem::path destination=configTestRoot()/"empty-local";
    std::filesystem::create_directories(destination/"models");
    std::ofstream(destination/"models"/"models.json")<<R"({"models":[]})";
    return destination;
}

std::filesystem::path copiedPinnedDefaults()
{
    return copyInput(std::filesystem::path(ARBITERAI_SOURCE_DIR)/"arbiterAI_config"/"configs"/"defaults", "pinned-defaults");
}

}
}
