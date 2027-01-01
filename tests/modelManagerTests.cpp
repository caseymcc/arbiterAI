#include "configTestSupport.h"
#include "modelPartialUpdateSupport.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/version.h"
#include <gtest/gtest.h>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <algorithm>
#include <fstream>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <cmath>
#include <limits>

namespace arbiterAI
{

class ModelManagerCompatibilityTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ModelManager::setDefaultClientVersion("0.1.17");
        ModelManager::reset();
        m_sink=std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(1000);
        m_sink->set_pattern("%l: %v");
        spdlog::default_logger()->sinks().push_back(m_sink);
    }

    void TearDown() override
    {
        std::vector<spdlog::sink_ptr> &sinks=spdlog::default_logger()->sinks();
        sinks.erase(std::remove(sinks.begin(), sinks.end(), m_sink), sinks.end());
        ModelManager::setDefaultClientVersion(std::nullopt);
        ModelManager::reset();
    }

    static nlohmann::json model(const std::string &name, const nlohmann::json &range=nullptr)
    {
        nlohmann::json entry={{"model", name}, {"provider", "mock"}};
        if(!range.is_null())
            entry["compatibility"]=range;
        return entry;
    }

    static std::filesystem::path write(const std::string &directory, const nlohmann::json &entries, bool override=false)
    {
        std::filesystem::path path=test::configTestRoot()/directory;
        if(!override)
            path/="models";
        std::filesystem::create_directories(path);
        path/="models.json";
        std::ofstream(path)<<nlohmann::json({{"models", entries}});
        return path;
    }

    std::vector<std::string> warnings(const std::filesystem::path &path) const
    {
        std::vector<std::string> result;
        for(const std::string &line:m_sink->last_formatted())
        {
            if(line.find("warning: ")==0&&line.find(path.string())!=std::string::npos)
                result.push_back(line);
        }
        return result;
    }

    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> m_sink;
};

TEST_F(ModelManagerCompatibilityTest, MixedFileSkipsIncompatibleEntriesWithOneWarningEach)
{
    std::filesystem::path path=write("mixed", nlohmann::json::array({
        model("A", {{"min_client_version", "0.1.18"}}),
        model("B"),
        model("C", {{"max_client_version", "0.1.16"}}),
        model("D", {{"min_client_version", "0.1.16"}, {"max_client_version", "0.1.18"}})
    }));
    ModelManager &manager=ModelManager::instance();
    ASSERT_TRUE(manager.initialize({path.parent_path().parent_path()}));
    EXPECT_FALSE(manager.getModelInfo("A"));
    EXPECT_FALSE(manager.getProvider("A"));
    EXPECT_FALSE(manager.getModelInfo("C"));
    EXPECT_FALSE(manager.getProvider("C"));
    EXPECT_TRUE(manager.getModelInfo("B"));
    EXPECT_TRUE(manager.getModelInfo("D"));
    EXPECT_EQ(manager.getModelsByRanking().size(), 2u);
    std::vector<std::string> lines=warnings(path);
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_NE(lines[0].find("model 'A'"), std::string::npos);
    EXPECT_NE(lines[0].find("[0.1.18, unbounded]"), std::string::npos);
    EXPECT_NE(lines[1].find("model 'C'"), std::string::npos);
    EXPECT_NE(lines[1].find("[unbounded, 0.1.16]"), std::string::npos);
    for(const std::string &line:lines)
        EXPECT_NE(line.find("client version 0.1.17"), std::string::npos);
}

TEST_F(ModelManagerCompatibilityTest, InclusiveUnboundedAndNumericRanges)
{
    ModelManager &manager=ModelManager::instance();
    manager.setClientVersion("1.10.20");
    std::filesystem::path path=write("boundaries", nlohmann::json::array({
        model("min-equal", {{"min_client_version", "1.10.20"}}),
        model("max-equal", {{"max_client_version", "1.10.20"}}),
        model("both-equal", {{"min_client_version", "1.10.20"}, {"max_client_version", "1.10.20"}}),
        model("empty", nlohmann::json::object()),
        model("numeric", {{"min_client_version", "1.9.100"}, {"max_client_version", "2.0.0"}}),
        model("too-new", {{"min_client_version", "1.10.21"}}),
        model("too-old", {{"max_client_version", "1.9.100"}})
    }));
    ASSERT_TRUE(manager.initialize({path.parent_path().parent_path()}));
    for(const std::string &name:{"min-equal", "max-equal", "both-equal", "empty", "numeric"})
        EXPECT_TRUE(manager.getModelInfo(name))<<name;
    EXPECT_FALSE(manager.getModelInfo("too-new"));
    EXPECT_FALSE(manager.getModelInfo("too-old"));
    EXPECT_EQ(manager.getModelsByRanking().size(), 5u);
}

TEST_F(ModelManagerCompatibilityTest, HugeNumericComponentsDoNotOverflow)
{
    const std::string huge(100, '9');
    EXPECT_NO_THROW(EXPECT_LT(ModelManager::compareVersions("0.1.17", huge+".0.0"), 0));
    EXPECT_NO_THROW(EXPECT_GT(ModelManager::compareVersions("1."+huge+".0", "1.10.999"), 0));
    EXPECT_EQ(ModelManager::compareVersions("0001.0010.00020", "1.10.20"), 0);
    std::filesystem::path path=write("huge", nlohmann::json::array({
        model("huge-max", {{"max_client_version", "0.1."+huge}}),
        model("huge-min", {{"min_client_version", huge+".0.0"}}),
        model("after")
    }));
    ASSERT_TRUE(ModelManager::instance().initialize({path.parent_path().parent_path()}));
    EXPECT_TRUE(ModelManager::instance().getModelInfo("huge-max"));
    EXPECT_FALSE(ModelManager::instance().getModelInfo("huge-min"));
    EXPECT_TRUE(ModelManager::instance().getModelInfo("after"));
}

TEST_F(ModelManagerCompatibilityTest, DisjointDuplicatesDoNotLeakSkippedFields)
{
    nlohmann::json old=model("X", {{"max_client_version", "0.1.16"}});
    old["api_format"]="harmony";
    std::filesystem::path path=write("duplicates", nlohmann::json::array({
        old, model("X", {{"min_client_version", "0.1.17"}})
    }));
    for(const std::string &version:{"0.1.16", "0.1.17"})
    {
        SCOPED_TRACE(version);
        ModelManager::instance().setClientVersion(version);
        ASSERT_TRUE(ModelManager::instance().initialize({path.parent_path().parent_path()}));
        std::optional<ModelInfo> info=ModelManager::instance().getModelInfo("X");
        ASSERT_TRUE(info);
        EXPECT_EQ(info->apiFormat, version=="0.1.16"?"harmony":"");
        EXPECT_EQ(info->minClientVersion, version=="0.1.16"?std::nullopt:std::optional<std::string>("0.1.17"));
        EXPECT_EQ(info->maxClientVersion, version=="0.1.16"?std::optional<std::string>("0.1.16"):std::nullopt);
        EXPECT_EQ(ModelManager::instance().getModelsByRanking().size(), 1u);
    }
}

TEST_F(ModelManagerCompatibilityTest, RejectedLaterDirectoryAndLocalOverridesPreserveModel)
{
    nlohmann::json original=model("X", {{"min_client_version", "0.1.10"}, {"max_client_version", "0.1.20"}});
    original["api_format"]="harmony";
    original["runtime_options"]={{"n_batch", 128}};
    original["backend_priority"]={"vulkan"};
    write("base", nlohmann::json::array({original}));
    nlohmann::json replacement=model("X", {{"min_client_version", "0.1.18"}});
    replacement["provider"]="openai";
    replacement["api_format"]="";
    replacement["runtime_options"]={{"n_batch", 512}};
    write("later", nlohmann::json::array({replacement}));
    write("override", nlohmann::json::array({replacement}), true);
    ModelManager &manager=ModelManager::instance();
    ASSERT_TRUE(manager.initialize({test::configPath("base")}));
    ASSERT_TRUE(manager.getModelInfo("X"));
    nlohmann::json before=ModelManager::modelInfoToJson(*manager.getModelInfo("X"));
    for(bool localOverride:{false, true})
    {
        SCOPED_TRACE(localOverride);
        ASSERT_TRUE(localOverride
            ?manager.initialize({test::configPath("base")}, test::configPath("override"))
            :manager.initialize({test::configPath("base"), test::configPath("later")}));
        ASSERT_TRUE(manager.getModelInfo("X"));
        EXPECT_EQ(ModelManager::modelInfoToJson(*manager.getModelInfo("X")), before);
        EXPECT_EQ(manager.getProvider("X"), std::optional<std::string>("mock"));
    }
}

TEST_F(ModelManagerCompatibilityTest, AcceptedOverridesPreserveCompatibilityMergeSemantics)
{
    nlohmann::json original=model("X", {{"min_client_version", "0.1.10"}, {"max_client_version", "0.1.20"}});
    original["api_format"]="harmony";
    original["runtime_options"]={{"n_batch", 128}};
    original["backend_priority"]={"vulkan"};
    write("base", nlohmann::json::array({original}));
    ModelManager &manager=ModelManager::instance();
    for(const nlohmann::json &range:{nlohmann::json(nullptr),
        nlohmann::json{{"min_client_version", "0.1.17"}}, nlohmann::json{{"max_client_version", "0.1.17"}},
        nlohmann::json::object()})
    {
        SCOPED_TRACE(range.dump());
        write("later", nlohmann::json::array({model("X", range)}));
        ASSERT_TRUE(manager.initialize({test::configPath("base"), test::configPath("later")}));
        std::optional<ModelInfo> info=manager.getModelInfo("X");
        ASSERT_TRUE(info);
        nlohmann::json serialized=ModelManager::modelInfoToJson(*info);
        nlohmann::json expected=range.is_null()?original["compatibility"]:range;
        EXPECT_EQ(info->minClientVersion, expected.contains("min_client_version")
            ?std::optional<std::string>(expected["min_client_version"]):std::nullopt);
        EXPECT_EQ(info->maxClientVersion, expected.contains("max_client_version")
            ?std::optional<std::string>(expected["max_client_version"]):std::nullopt);
        if(expected.empty())
            EXPECT_FALSE(serialized.contains("compatibility"));
        else
            EXPECT_EQ(serialized["compatibility"], expected);
        EXPECT_EQ(info->apiFormat, "harmony");
        EXPECT_EQ(serialized["runtime_options"], original["runtime_options"]);
        EXPECT_EQ(serialized["backend_priority"], original["backend_priority"]);
    }
}

TEST_F(ModelManagerCompatibilityTest, LaterFilesMergeRuntimeSiblingsAndPreserveOmittedRanking)
{
    nlohmann::json original=test::partialUpdateModel("layered");
    write("partial-base", nlohmann::json::array({original}));
    nlohmann::json overlay={{"model", "layered"}, {"provider", "mock"},
        {"runtime_options", {{"n_batch", 256}, {"sampling", {{"temperature", 0.2}}},
            {"speculative", {{"n_min", 0}}}}}};
    write("partial-overlay", nlohmann::json::array({overlay}));
    ModelManager &manager=ModelManager::instance();
    ASSERT_TRUE(manager.initialize({test::configPath("partial-base"), test::configPath("partial-overlay")}));
    const std::optional<ModelInfo> info=manager.getModelInfo("layered");
    ASSERT_TRUE(info);
    EXPECT_EQ(info->ranking, 92);
    nlohmann::json expected=original["runtime_options"];
    expected["n_batch"]=256;
    expected["sampling"]["temperature"]=0.2;
    expected["speculative"]["n_min"]=0;
    EXPECT_EQ(ModelManager::modelInfoToJson(*info)["runtime_options"], expected);
    EXPECT_EQ(info->runtimeOptions.nThreads, std::optional<int>(7));
    EXPECT_EQ(info->runtimeOptions.specNMax, std::optional<int>(6));
    EXPECT_EQ(manager.getProvider("layered"), std::optional<std::string>("mock"));
}

TEST_F(ModelManagerCompatibilityTest, MalformedBoundsDoNotStopLaterFileEntries)
{
    for(const std::string &bound:{"min_client_version", "max_client_version"})
    {
        for(const nlohmann::json &bad:{nlohmann::json("v0.1.17"), nlohmann::json("0.1"), nlohmann::json(17)})
        {
            SCOPED_TRACE(bound+"="+bad.dump());
            std::filesystem::path path=write(bound+bad.dump(), nlohmann::json::array({
                model("bad", {{bound, bad}}), model("after")
            }));
            EXPECT_TRUE(ModelManager::instance().initialize({path.parent_path().parent_path()}));
            EXPECT_FALSE(ModelManager::instance().getModelInfo("bad"));
            EXPECT_TRUE(ModelManager::instance().getModelInfo("after"));
            std::vector<std::string> lines=warnings(path);
            ASSERT_EQ(lines.size(), 1u);
            EXPECT_NE(lines[0].find("model 'bad'"), std::string::npos);
            EXPECT_NE(lines[0].find("schema"), std::string::npos);
            EXPECT_NE(lines[0].find(bound), std::string::npos);
        }
    }
}

TEST_F(ModelManagerCompatibilityTest, SelectedDefaultSurvivesResetAndInstanceOverride)
{
    ModelManager::setDefaultClientVersion("0.1.16");
    std::filesystem::path path=write("selected-default", nlohmann::json::array({
        model("X", {{"min_client_version", "0.1.17"}}), model("always")
    }));
    for(int attempt=0; attempt<2; ++attempt)
    {
        ModelManager::reset();
        ASSERT_TRUE(ModelManager::instance().initialize({path.parent_path().parent_path()}));
        EXPECT_FALSE(ModelManager::instance().getModelInfo("X"));
        ModelManager::instance().setClientVersion("0.1.17");
        ASSERT_TRUE(ModelManager::instance().initialize({path.parent_path().parent_path()}));
        EXPECT_TRUE(ModelManager::instance().getModelInfo("X"));
    }
}

TEST_F(ModelManagerCompatibilityTest, ProductionDefaultUsesDeclaredProjectVersionAndLogsOnce)
{
    ModelManager::setDefaultClientVersion(std::nullopt);
    ModelManager::reset();
    std::string next=std::to_string(ARBITERAI_VERSION_MAJOR)+"."+std::to_string(ARBITERAI_VERSION_MINOR)+
        "."+std::to_string(ARBITERAI_VERSION_PATCH+1);
    std::filesystem::path path=write("production-default", nlohmann::json::array({
        model("current", {{"min_client_version", ARBITERAI_VERSION_STRING}, {"max_client_version", ARBITERAI_VERSION_STRING}}),
        model("next", {{"min_client_version", next}})
    }));
    ASSERT_TRUE(ModelManager::instance().initialize({path.parent_path().parent_path()}));
    EXPECT_TRUE(ModelManager::instance().getModelInfo("current"));
    EXPECT_FALSE(ModelManager::instance().getModelInfo("next"));
    std::vector<std::string> lines=m_sink->last_formatted();
    const std::string message="Config compatibility: client version "+std::string(ARBITERAI_VERSION_STRING);
    EXPECT_EQ(std::count_if(lines.begin(), lines.end(), [&](const std::string &line)
        { return line.find(message)!=std::string::npos; }), 1);
    auto announcement=std::find_if(lines.begin(), lines.end(), [&](const std::string &line)
        { return line.find(message)!=std::string::npos; });
    auto skipped=std::find_if(lines.begin(), lines.end(), [](const std::string &line)
        { return line.find("Skipping model 'next'")!=std::string::npos; });
    EXPECT_LT(announcement, skipped);
}

static std::string readConfigBytes(const std::filesystem::path &path)
{
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

TEST_F(ModelManagerCompatibilityTest, JsonAddRejectsBeforeRegistrationOrPersistence)
{
    ModelManager &manager=ModelManager::instance();
    ASSERT_TRUE(manager.initialize({test::emptyLocalConfig()}));
    const std::filesystem::path dir=test::configTestRoot()/"injected";
    manager.setInjectedConfigDir(dir);
    for(const nlohmann::json &range:{nlohmann::json{{"min_client_version", "0.1.18"}},
        nlohmann::json{{"max_client_version", "0.1.16"}}})
    {
        std::string error;
        EXPECT_FALSE(manager.addModelFromJson(model("rejected", range), error));
        EXPECT_NE(error.find("model 'rejected'"), std::string::npos);
        EXPECT_NE(error.find(range.contains("min_client_version")?"[0.1.18, unbounded]":"[unbounded, 0.1.16]"), std::string::npos);
        EXPECT_NE(error.find("client version 0.1.17"), std::string::npos);
        EXPECT_FALSE(manager.getModelInfo("rejected"));
        EXPECT_FALSE(manager.getProvider("rejected"));
        EXPECT_TRUE(manager.getModelsByRanking().empty());
        EXPECT_TRUE(std::filesystem::is_empty(dir));
        manager.removeModel("rejected");
    }
    std::string error;
    EXPECT_TRUE(manager.addModelFromJson(model("accepted", {{"min_client_version", "0.1.17"}, {"max_client_version", "0.1.17"}}), error))<<error;
}

TEST_F(ModelManagerCompatibilityTest, JsonUpdateRejectsBeforeMergeRegistrationOrPersistence)
{
    ModelManager &manager=ModelManager::instance();
    ASSERT_TRUE(manager.initialize({test::emptyLocalConfig()}));
    const std::filesystem::path dir=test::configTestRoot()/"injected";
    manager.setInjectedConfigDir(dir);
    nlohmann::json original=model("existing", {{"min_client_version", "0.1.10"}, {"max_client_version", "0.1.20"}});
    original["api_format"]="harmony";
    original["runtime_options"]={{"n_batch", 128}};
    original["backend_priority"]={"vulkan"};
    original["ranking"]=80;
    std::string error;
    ASSERT_TRUE(manager.addModelFromJson(original, error))<<error;
    const nlohmann::json before=ModelManager::modelInfoToJson(*manager.getModelInfo("existing"));
    const std::string bytes=readConfigBytes(dir/"existing.json");
    for(const std::string &name:{"existing", "absent"})
    {
        for(const nlohmann::json &range:{nlohmann::json{{"min_client_version", "0.1.18"}},
            nlohmann::json{{"max_client_version", "0.1.16"}}})
        {
            nlohmann::json replacement=model(name, range);
            replacement["provider"]="openai";
            replacement["api_format"]="";
            replacement["runtime_options"]={{"n_batch", 512}};
            EXPECT_FALSE(manager.updateModelFromJson(replacement, error));
            EXPECT_NE(error.find("model '"+name+"'"), std::string::npos);
            EXPECT_NE(error.find(range.contains("min_client_version")?"[0.1.18, unbounded]":"[unbounded, 0.1.16]"), std::string::npos);
            EXPECT_NE(error.find("client version 0.1.17"), std::string::npos);
            EXPECT_EQ(ModelManager::modelInfoToJson(*manager.getModelInfo("existing")), before);
            EXPECT_EQ(manager.getProvider("existing"), std::optional<std::string>("mock"));
            EXPECT_EQ(readConfigBytes(dir/"existing.json"), bytes);
            EXPECT_FALSE(manager.getModelInfo("absent"));
            EXPECT_FALSE(manager.getProvider("absent"));
            EXPECT_FALSE(std::filesystem::exists(dir/"absent.json"));
            EXPECT_EQ(manager.getModelsByRanking().size(), 1u);
        }
    }
}

TEST_F(ModelManagerCompatibilityTest, InjectedRestoreSurvivesDowngradeAndUpgrade)
{
    const std::filesystem::path dir=test::configTestRoot()/"injected";
    ModelManager &manager=ModelManager::instance();
    ASSERT_TRUE(manager.initialize({test::emptyLocalConfig()}));
    manager.setInjectedConfigDir(dir);
    std::string error;
    ASSERT_TRUE(manager.addModelFromJson(model("persisted", {{"min_client_version", "0.1.17"}}), error))<<error;
    const std::string bytes=readConfigBytes(dir/"persisted.json");
    ModelManager::setDefaultClientVersion("0.1.16");
    ModelManager::reset();
    ModelManager &downgraded=ModelManager::instance();
    ASSERT_TRUE(downgraded.initialize({test::emptyLocalConfig()}));
    downgraded.setInjectedConfigDir(dir);
    EXPECT_EQ(downgraded.loadInjectedConfigs(), 0);
    EXPECT_FALSE(downgraded.getModelInfo("persisted"));
    EXPECT_FALSE(downgraded.getProvider("persisted"));
    EXPECT_EQ(readConfigBytes(dir/"persisted.json"), bytes);
    std::vector<std::string> lines=m_sink->last_formatted();
    EXPECT_EQ(std::count_if(lines.begin(), lines.end(), [](const std::string &line)
    {
        return line.find("warning: Failed to restore injected config 'persisted'")!=std::string::npos&&
            line.find("[0.1.17, unbounded]")!=std::string::npos&&line.find("client version 0.1.16")!=std::string::npos;
    }), 1);
    ModelManager::setDefaultClientVersion("0.1.17");
    ModelManager::reset();
    ModelManager &upgraded=ModelManager::instance();
    ASSERT_TRUE(upgraded.initialize({test::emptyLocalConfig()}));
    upgraded.setInjectedConfigDir(dir);
    EXPECT_EQ(upgraded.loadInjectedConfigs(), 1);
    ASSERT_TRUE(upgraded.getModelInfo("persisted"));
    EXPECT_EQ(upgraded.getProvider("persisted"), std::optional<std::string>("mock"));
    EXPECT_EQ(readConfigBytes(dir/"persisted.json"), bytes);
}

class ModelManagerTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ModelManager::reset();
        // Create dummy config files in the expected directory structure
        std::filesystem::create_directory(test::configPath("config1"));
        std::filesystem::create_directory(test::configPath("config1/models"));
        std::ofstream outfile1(test::configPath("config1/models/model1.json"));
        outfile1 << R"({
            "models": [
                {
                    "model": "model1",
                    "provider": "openai",
                    "ranking": 90
                }
            ]
        })";
        outfile1.close();

        std::filesystem::create_directory(test::configPath("config2"));
        std::filesystem::create_directory(test::configPath("config2/models"));
        std::ofstream outfile2(test::configPath("config2/models/model2.json"));
        outfile2 << R"({
            "models": [
                {
                    "model": "model2",
                    "provider": "anthropic",
                    "ranking": 80
                }
            ]
        })";
        outfile2.close();

        std::filesystem::create_directory(test::configPath("override"));
        std::ofstream override_outfile(test::configPath("override/override.json"));
        override_outfile << R"({
            "models": [
                {
                    "model": "model1",
                    "provider": "deepseek",
                    "ranking": 100
                }
            ]
        })";
        override_outfile.close();
    }

    void TearDown() override
    {
        std::filesystem::remove_all(test::configPath("config1"));
        std::filesystem::remove_all(test::configPath("config2"));
        std::filesystem::remove_all(test::configPath("override"));
    }
};

TEST_F(ModelManagerTest, InitializeWithMultipleConfigs)
{
    ModelManager &mm = ModelManager::instance();
    mm.initialize({test::configPath("config1"), test::configPath("config2")});

    auto model1 = mm.getModelInfo("model1");
    auto model2 = mm.getModelInfo("model2");

    ASSERT_TRUE(model1.has_value());
    EXPECT_EQ(model1->provider, "openai");
    ASSERT_TRUE(model2.has_value());
    EXPECT_EQ(model2->provider, "anthropic");
}

TEST_F(ModelManagerTest, InitializeWithOverride)
{
    ModelManager &mm = ModelManager::instance();
    mm.initialize({test::configPath("config1")}, test::configPath("override"));

    auto model1 = mm.getModelInfo("model1");
    ASSERT_TRUE(model1.has_value());
    EXPECT_EQ(model1->provider, "deepseek");
}

TEST_F(ModelManagerTest, VersionCompatibility)
{
    ModelInfo info;
    info.minClientVersion = "1.2.3";
    info.maxClientVersion = "2.0.0";

    EXPECT_TRUE(info.isCompatible("1.2.3"));
    EXPECT_TRUE(info.isCompatible("1.5.0"));
    EXPECT_TRUE(info.isCompatible("2.0.0"));
    EXPECT_FALSE(info.isCompatible("1.2.2"));
    EXPECT_FALSE(info.isCompatible("2.0.1"));
}

TEST_F(ModelManagerTest, SchemaCompatibility)
{
    ModelInfo info;
    info.minSchemaVersion = "1.1.0";
    info.configVersion = "1.2.0";

    EXPECT_TRUE(info.isSchemaCompatible("1.1.0"));
    EXPECT_TRUE(info.isSchemaCompatible("1.2.0"));
    EXPECT_FALSE(info.isSchemaCompatible("1.0.0"));
    EXPECT_FALSE(info.isSchemaCompatible("1.2.1"));
}

TEST_F(ModelManagerTest, ParseHardwareRequirements)
{
    std::filesystem::create_directory(test::configPath("config_hw"));
    std::filesystem::create_directory(test::configPath("config_hw/models"));
    std::ofstream outfile(test::configPath("config_hw/models/local_model.json"));
    outfile << R"({
        "models": [
            {
                "model": "llama-7b",
                "provider": "llama",
                "ranking": 60,
                "hardware_requirements": {
                    "min_system_ram_mb": 8192,
                    "parameter_count": "7B"
                }
            }
        ]
    })";
    outfile.close();

    ModelManager &mm = ModelManager::instance();
    mm.initialize({test::configPath("config_hw")});

    auto model = mm.getModelInfo("llama-7b");
    ASSERT_TRUE(model.has_value());
    ASSERT_TRUE(model->hardwareRequirements.has_value());
    EXPECT_EQ(model->hardwareRequirements->minSystemRamMb, 8192);
    EXPECT_EQ(model->hardwareRequirements->parameterCount, "7B");

    std::filesystem::remove_all(test::configPath("config_hw"));
}

TEST_F(ModelManagerTest, ParseContextScaling)
{
    std::filesystem::create_directory(test::configPath("config_cs"));
    std::filesystem::create_directory(test::configPath("config_cs/models"));
    std::ofstream outfile(test::configPath("config_cs/models/scaled_model.json"));
    outfile << R"({
        "models": [
            {
                "model": "llama-7b-scaled",
                "provider": "llama",
                "context_scaling": {
                    "base_context": 4096,
                    "max_context": 131072,
                    "vram_per_1k_context_mb": 64
                }
            }
        ]
    })";
    outfile.close();

    ModelManager &mm = ModelManager::instance();
    mm.initialize({test::configPath("config_cs")});

    auto model = mm.getModelInfo("llama-7b-scaled");
    ASSERT_TRUE(model.has_value());
    ASSERT_TRUE(model->contextScaling.has_value());
    EXPECT_EQ(model->contextScaling->baseContext, 4096);
    EXPECT_EQ(model->contextScaling->maxContext, 131072);
    EXPECT_EQ(model->contextScaling->vramPer1kContextMb, 64);

    std::filesystem::remove_all(test::configPath("config_cs"));
}

TEST_F(ModelManagerTest, ParseVariants)
{
    std::filesystem::create_directory(test::configPath("config_var"));
    std::filesystem::create_directory(test::configPath("config_var/models"));
    std::ofstream outfile(test::configPath("config_var/models/variant_model.json"));
    outfile << R"({
        "models": [
            {
                "model": "llama-7b-variants",
                "provider": "llama",
                "variants": [
                    {
                        "quantization": "Q4_K_M",
                        "file_size_mb": 4370,
                        "min_vram_mb": 4096,
                        "recommended_vram_mb": 8192,
                        "download": {
                            "url": "https://example.com/model-q4.gguf",
                            "sha256": "abc123def456abc123def456abc123def456abc123def456abc123def456abcd",
                            "filename": "model-q4_k_m.gguf"
                        }
                    },
                    {
                        "quantization": "Q8_0",
                        "file_size_mb": 8100,
                        "min_vram_mb": 8192,
                        "recommended_vram_mb": 12288,
                        "download": {
                            "url": "https://example.com/model-q8.gguf",
                            "sha256": "def456abc123def456abc123def456abc123def456abc123def456abc123def0",
                            "filename": "model-q8_0.gguf"
                        }
                    }
                ]
            }
        ]
    })";
    outfile.close();

    ModelManager &mm = ModelManager::instance();
    mm.initialize({test::configPath("config_var")});

    auto model = mm.getModelInfo("llama-7b-variants");
    ASSERT_TRUE(model.has_value());
    ASSERT_EQ(model->variants.size(), 2u);

    EXPECT_EQ(model->variants[0].quantization, "Q4_K_M");
    EXPECT_EQ(model->variants[0].fileSizeMb, 4370);
    EXPECT_EQ(model->variants[0].minVramMb, 4096);
    EXPECT_EQ(model->variants[0].recommendedVramMb, 8192);
    EXPECT_EQ(model->variants[0].download.url, "https://example.com/model-q4.gguf");
    EXPECT_EQ(model->variants[0].download.filename, "model-q4_k_m.gguf");

    EXPECT_EQ(model->variants[1].quantization, "Q8_0");
    EXPECT_EQ(model->variants[1].fileSizeMb, 8100);
    EXPECT_EQ(model->variants[1].minVramMb, 8192);
    EXPECT_EQ(model->variants[1].recommendedVramMb, 12288);

    std::filesystem::remove_all(test::configPath("config_var"));
}

TEST_F(ModelManagerTest, NoHardwareFieldsForCloudModels)
{
    ModelManager &mm = ModelManager::instance();
    mm.initialize({test::configPath("config1")});

    auto model = mm.getModelInfo("model1");
    ASSERT_TRUE(model.has_value());
    EXPECT_FALSE(model->hardwareRequirements.has_value());
    EXPECT_FALSE(model->contextScaling.has_value());
    EXPECT_TRUE(model->variants.empty());
}

TEST_F(ModelManagerTest, OverrideVariants)
{
    // Create initial config with variants
    std::filesystem::create_directory(test::configPath("config_v1"));
    std::filesystem::create_directory(test::configPath("config_v1/models"));
    std::ofstream outfile1(test::configPath("config_v1/models/model.json"));
    outfile1 << R"({
        "models": [
            {
                "model": "local-model",
                "provider": "llama",
                "variants": [
                    {
                        "quantization": "Q4_K_M",
                        "file_size_mb": 4000
                    }
                ]
            }
        ]
    })";
    outfile1.close();

    // Create override config with different variants
    std::filesystem::create_directory(test::configPath("override_v"));
    std::ofstream outfile2(test::configPath("override_v/model_override.json"));
    outfile2 << R"({
        "models": [
            {
                "model": "local-model",
                "provider": "llama",
                "variants": [
                    {
                        "quantization": "Q8_0",
                        "file_size_mb": 8000
                    },
                    {
                        "quantization": "F16",
                        "file_size_mb": 14000
                    }
                ]
            }
        ]
    })";
    outfile2.close();

    ModelManager &mm = ModelManager::instance();
    mm.initialize({test::configPath("config_v1")}, test::configPath("override_v"));

    auto model = mm.getModelInfo("local-model");
    ASSERT_TRUE(model.has_value());
    // Override should replace variants entirely
    ASSERT_EQ(model->variants.size(), 2u);
    EXPECT_EQ(model->variants[0].quantization, "Q8_0");
    EXPECT_EQ(model->variants[1].quantization, "F16");

    std::filesystem::remove_all(test::configPath("config_v1"));
    std::filesystem::remove_all(test::configPath("override_v"));
}

// ========== Runtime Config Injection Tests ==========

class ModelManagerConfigInjectionTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ModelManager::reset();

        std::filesystem::create_directory(test::configPath("config_inject"));
        std::filesystem::create_directory(test::configPath("config_inject/models"));
        std::ofstream outfile(test::configPath("config_inject/models/base.json"));
        outfile<<R"({
            "models": [
                {
                    "model": "existing-model",
                    "provider": "mock",
                    "ranking": 50,
                    "max_tokens": 1024
                }
            ]
        })";
        outfile.close();

        ModelManager::instance().initialize({test::configPath("config_inject")});
    }

    void TearDown() override
    {
        std::filesystem::remove_all(test::configPath("config_inject"));
        std::filesystem::remove_all("test_overrides");
    }
};

TEST_F(ModelManagerConfigInjectionTest, AddModelFromJson_ValidModel)
{
    nlohmann::json modelJson={
        {"model", "new-model"},
        {"provider", "mock"},
        {"ranking", 80},
        {"max_tokens", 4096}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(modelJson, error))<<error;

    auto info=ModelManager::instance().getModelInfo("new-model");
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->provider, "mock");
    EXPECT_EQ(info->ranking, 80);
    EXPECT_EQ(info->maxTokens, 4096);

    auto provider=ModelManager::instance().getProvider("new-model");
    ASSERT_TRUE(provider.has_value());
    EXPECT_EQ(provider.value(), "mock");
}

TEST_F(ModelManagerConfigInjectionTest, ExistingFormatUpdateDoesNotRequireProvider)
{
    ModelManager &manager=ModelManager::instance();
    std::string error;
    ASSERT_TRUE(manager.addModelFromJson(test::partialUpdateModel("partial"), error))<<error;
    const ModelInfo before=*manager.getModelInfo("partial");
    const uint64_t revision=manager.modelRevision();
    ASSERT_TRUE(manager.updateModelFromJson({{"model", "partial"}, {"api_format", "harmony"}}, error))<<error;
    const ModelInfo after=*manager.getModelInfo("partial");
    EXPECT_EQ(after.apiFormat, "harmony");
    EXPECT_EQ(after.provider, before.provider);
    EXPECT_EQ(manager.getProvider("partial"), std::optional<std::string>("mock"));
    EXPECT_EQ(after.ranking, 92);
    nlohmann::json expected=ModelManager::modelInfoToJson(before);
    expected["api_format"]="harmony";
    EXPECT_EQ(ModelManager::modelInfoToJson(after), expected);
    EXPECT_GT(manager.modelRevision(), revision);
}

TEST_F(ModelManagerConfigInjectionTest, ProviderBearingUpdatePreservesOmittedRankingAndCatalogFields)
{
    ModelManager &manager=ModelManager::instance();
    std::string error;
    ASSERT_TRUE(manager.addModelFromJson(test::partialUpdateModel("partial"), error))<<error;
    nlohmann::json expected=ModelManager::modelInfoToJson(*manager.getModelInfo("partial"));
    ASSERT_TRUE(manager.updateModelFromJson({{"model", "partial"}, {"provider", "mock"}, {"api_format", "harmony"}}, error))<<error;
    expected["api_format"]="harmony";
    EXPECT_EQ(manager.getModelInfo("partial")->ranking, 92);
    EXPECT_EQ(ModelManager::modelInfoToJson(*manager.getModelInfo("partial")), expected);
    EXPECT_EQ(manager.getProvider("partial"), std::optional<std::string>("mock"));
}

TEST_F(ModelManagerConfigInjectionTest, PartialRuntimeUpdateMergesTopLevelSamplingAndSpeculativeSiblings)
{
    ModelManager &manager=ModelManager::instance();
    std::string error;
    const nlohmann::json original=test::partialUpdateModel("partial");
    ASSERT_TRUE(manager.addModelFromJson(original, error))<<error;
    ASSERT_TRUE(manager.updateModelFromJson({{"model", "partial"}, {"provider", "mock"}, {"ranking", 92},
        {"runtime_options", {{"n_batch", 256}, {"sampling", {{"temperature", 0.2}}},
            {"speculative", {{"n_min", 0}}}}}}, error))<<error;
    nlohmann::json expected=original["runtime_options"];
    expected["n_batch"]=256;
    expected["sampling"]["temperature"]=0.2;
    expected["speculative"]["n_min"]=0;
    const ModelInfo info=*manager.getModelInfo("partial");
    EXPECT_EQ(info.runtimeOptions.nThreads, std::optional<int>(7));
    EXPECT_EQ(info.runtimeOptions.specNMax, std::optional<int>(6));
    EXPECT_EQ(ModelManager::modelInfoToJson(info)["runtime_options"], expected);
}

TEST_F(ModelManagerConfigInjectionTest, RuntimeEmptyObjectsPreserveOptionsAndExplicitValuesReplace)
{
    ModelManager &manager=ModelManager::instance();
    std::string error;
    const nlohmann::json original=test::partialUpdateModel("partial");
    ASSERT_TRUE(manager.addModelFromJson(original, error))<<error;
    nlohmann::json expected=original["runtime_options"];
    for(const nlohmann::json &options:{nlohmann::json::object(),
        nlohmann::json{{"sampling", nlohmann::json::object()}, {"speculative", nlohmann::json::object()}}})
    {
        ASSERT_TRUE(manager.updateModelFromJson({{"model", "partial"}, {"provider", "mock"},
            {"ranking", 92}, {"runtime_options", options}}, error))<<error;
        EXPECT_EQ(ModelManager::modelInfoToJson(*manager.getModelInfo("partial"))["runtime_options"], expected);
    }
    const nlohmann::json options={{"flash_attn", false}, {"n_batch", 256}, {"chat_template", ""},
        {"tensor_split", nlohmann::json::array()}, {"sampling", {{"temperature", 0},
            {"repeat_last_n", -1}, {"samplers", {"temperature", "top_p"}}}},
        {"speculative", {{"draft_model", ""}, {"n_min", 0}}}};
    ASSERT_TRUE(manager.updateModelFromJson({{"model", "partial"}, {"provider", "mock"}, {"ranking", 92},
        {"runtime_options", options}}, error))<<error;
    expected["flash_attn"]=false;
    expected["n_batch"]=256;
    expected["chat_template"]="";
    expected["tensor_split"]=nlohmann::json::array();
    expected["sampling"]["temperature"]=0;
    expected["sampling"]["repeat_last_n"]=-1;
    expected["sampling"]["samplers"]={"temperature", "top_p"};
    expected["speculative"]["draft_model"]="";
    expected["speculative"]["n_min"]=0;
    EXPECT_EQ(ModelManager::modelInfoToJson(*manager.getModelInfo("partial"))["runtime_options"], expected);
    ASSERT_TRUE(manager.updateModelFromJson({{"model", "partial"}, {"provider", "mock"}, {"ranking", 92},
        {"runtime_options", {{"sampling", {{"samplers", nlohmann::json::array()}}}}}}, error))<<error;
    expected["sampling"]["samplers"]=nlohmann::json::array();
    EXPECT_EQ(ModelManager::modelInfoToJson(*manager.getModelInfo("partial"))["runtime_options"], expected);
}

TEST_F(ModelManagerConfigInjectionTest, PartialUpdatesPreserveUnserializedTypedState)
{
    ModelManager &manager=ModelManager::instance();
    ModelInfo original;
    original.model="typed";
    original.provider="mock";
    original.ranking=92;
    original.configVersion="1.1.0";
    original.minSchemaVersion="1.0.7";
    original.pricing.image_cost=0.25;
    original.whisperOptions=nlohmann::json::object();
    manager.addModel(original);
    std::string error;
    ASSERT_TRUE(manager.updateModelFromJson({{"model", "typed"}, {"provider", "mock"},
        {"ranking", 92}, {"api_format", "harmony"}}, error))<<error;
    const ModelInfo after=*manager.getModelInfo("typed");
    EXPECT_EQ(after.configVersion, original.configVersion);
    EXPECT_EQ(after.minSchemaVersion, original.minSchemaVersion);
    EXPECT_EQ(after.pricing.image_cost, original.pricing.image_cost);
    EXPECT_EQ(after.whisperOptions, original.whisperOptions);
    EXPECT_EQ(after.ranking, 92);
    EXPECT_EQ(after.apiFormat, "harmony");
}

TEST_F(ModelManagerConfigInjectionTest, ProviderlessUpdatesReplaceSuppliedArraysAndComposites)
{
    ModelManager &manager=ModelManager::instance();
    std::string error;
    ASSERT_TRUE(manager.addModelFromJson(test::partialUpdateModel("partial"), error))<<error;
    for(bool empty:{false, true})
    {
        SCOPED_TRACE(empty);
        const nlohmann::json arrays=empty?nlohmann::json::array():nlohmann::json({"cuda", "vulkan"});
        const nlohmann::json patch={{"model", "partial"}, {"backend_priority", arrays},
            {"disabled_backends", empty?nlohmann::json::array():nlohmann::json({"cuda", "rocm"})},
            {"variants", nlohmann::json::array()}, {"lora_adapters", nlohmann::json::array()},
            {"pricing", {{"prompt_token_cost", 0.003}}}, {"compatibility", nlohmann::json::object()}};
        ASSERT_TRUE(manager.updateModelFromJson(patch, error))<<error;
        const ModelInfo after=*manager.getModelInfo("partial");
        EXPECT_EQ(after.backendPriority, arrays.get<std::vector<std::string>>());
        EXPECT_EQ(after.disabledBackends, patch["disabled_backends"].get<std::vector<std::string>>());
        EXPECT_TRUE(after.variants.empty());
        EXPECT_TRUE(after.loraAdapters.empty());
        EXPECT_DOUBLE_EQ(after.pricing.prompt_token_cost, 0.003);
        EXPECT_DOUBLE_EQ(after.pricing.completion_token_cost, 0);
        EXPECT_FALSE(after.minClientVersion);
        EXPECT_FALSE(after.maxClientVersion);
        EXPECT_EQ(after.ranking, 92);
        EXPECT_EQ(after.runtimeOptions.nThreads, std::optional<int>(7));
    }
}

TEST_F(ModelManagerConfigInjectionTest, OutOfRangeLoraDefaultsAreRejectedWithoutChangingExistingModels)
{
    ModelManager &manager=ModelManager::instance();
    const nlohmann::json previous=ModelManager::modelInfoToJson(manager.getModelInfo("existing-model").value());
    const double limit=std::numeric_limits<float>::max();
    for(double scale:{1e300, -1e300, std::nextafter(limit, INFINITY), std::nextafter(-limit, -INFINITY)})
    {
        SCOPED_TRACE(scale);
        nlohmann::json model={{"model", "existing-model"}, {"provider", "mock"}, {"ranking", 99},
            {"lora_adapters", {{{"download", {{"url", ""}, {"filename", "adapter.gguf"}}}, {"scale", scale}}}}};
        std::string error;
        EXPECT_FALSE(manager.updateModelFromJson(model, error));
        EXPECT_NE(error.find("schema"), std::string::npos)<<error;
        EXPECT_NE(error.find("scale"), std::string::npos)<<error;
        EXPECT_EQ(ModelManager::modelInfoToJson(manager.getModelInfo("existing-model").value()), previous);
        model["model"]="invalid-new";
        EXPECT_FALSE(manager.addModelFromJson(model, error));
        EXPECT_FALSE(manager.getModelInfo("invalid-new").has_value());
    }
}

TEST_F(ModelManagerConfigInjectionTest, DefaultContextIsReadWrittenAndMerged)
{
    ModelManager::instance().setClientVersion("0.1.17");
    nlohmann::json modelJson={{"model", "default-context"}, {"provider", "mock"}, {"default_context", 65536}};
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(modelJson, error))<<error;
    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo("default-context");
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->defaultContext, 65536);
    EXPECT_EQ(ModelManager::modelInfoToJson(info.value())["default_context"], 65536);

    ASSERT_TRUE(ModelManager::instance().updateModelFromJson({{"model", "default-context"}, {"provider", "mock"}, {"default_context", 8192}}, error))<<error;
    EXPECT_EQ(ModelManager::instance().getModelInfo("default-context")->defaultContext, 8192);
    // an update without the field keeps it
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson({{"model", "default-context"}, {"provider", "mock"}, {"ranking", 60}}, error))<<error;
    EXPECT_EQ(ModelManager::instance().getModelInfo("default-context")->defaultContext, 8192);

    // Merge runtime options and replace the supplied backend/compatibility fields.
    nlohmann::json update={{"model", "default-context"}, {"provider", "mock"},
        {"runtime_options", {{"load_mode", "none"}, {"lazy_mode", "off"}, {"speculative", {{"types", {"mtp"}}, {"n_max", 2}}}}},
        {"backend_priority", {"vulkan"}}, {"disabled_backends", {"cuda"}},
        {"compatibility", {{"min_client_version", "0.1.0"}}}};
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(update, error))<<error;
    std::optional<ModelInfo> updated=ModelManager::instance().getModelInfo("default-context");
    EXPECT_EQ(updated->runtimeOptions.loadMode, std::optional<std::string>("none"));
    EXPECT_EQ(updated->runtimeOptions.lazyMode, std::optional<std::string>("off"));
    EXPECT_EQ(updated->runtimeOptions.specNMax, std::optional<int>(2));
    EXPECT_EQ(updated->backendPriority, std::vector<std::string>{"vulkan"});
    EXPECT_EQ(updated->disabledBackends, std::vector<std::string>{"cuda"});
    EXPECT_EQ(updated->minClientVersion, std::optional<std::string>("0.1.0"));
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson({{"model", "default-context"}, {"provider", "mock"}, {"ranking", 61}}, error))<<error;
    EXPECT_EQ(ModelManager::instance().getModelInfo("default-context")->runtimeOptions.lazyMode, std::optional<std::string>("off"));

    // unset: absent from the JSON
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({{"model", "no-default-context"}, {"provider", "mock"}}, error))<<error;
    EXPECT_FALSE(ModelManager::modelInfoToJson(ModelManager::instance().getModelInfo("no-default-context").value()).contains("default_context"));

    EXPECT_FALSE(ModelManager::instance().addModelFromJson({{"model", "bad-default-context"}, {"provider", "mock"}, {"default_context", -1}}, error));
}

TEST_F(ModelManagerConfigInjectionTest, InputModalitiesAreReadWrittenAndMerged)
{
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({{"model", "vision"}, {"provider", "mock"},
        {"input_modalities", {"text", "image"}}}, error))<<error;

    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo("vision");
    ASSERT_TRUE(info.has_value());
    EXPECT_TRUE(info->supportsImageInput());
    EXPECT_EQ(ModelManager::modelInfoToJson(info.value())["input_modalities"], nlohmann::json({"text", "image"}));

    // an update without the field keeps it
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson({{"model", "vision"}, {"provider", "mock"}, {"ranking", 60}}, error))<<error;
    EXPECT_TRUE(ModelManager::instance().getModelInfo("vision")->supportsImageInput());

    // unset: text only, absent from the JSON
    std::optional<ModelInfo> existing=ModelManager::instance().getModelInfo("existing-model");
    ASSERT_TRUE(existing.has_value());
    EXPECT_FALSE(existing->supportsImageInput());
    EXPECT_FALSE(ModelManager::modelInfoToJson(existing.value()).contains("input_modalities"));

    EXPECT_FALSE(ModelManager::instance().addModelFromJson({{"model", "bad-modality"}, {"provider", "mock"},
        {"input_modalities", {"video"}}}, error));
}

TEST_F(ModelManagerConfigInjectionTest, VariantMmprojIsReadWrittenAndDownloadedLast)
{
    // the shape of the config repo's vision entries (Qwen3-VL-32B-Thinking)
    nlohmann::json modelJson={
        {"model", "vision-gguf"},
        {"provider", "llama"},
        {"input_modalities", {"text", "image"}},
        {"runtime_options", {{"mmproj_use_gpu", false}, {"image_min_tokens", 1024}, {"image_max_tokens", 4096}}},
        {"variants", {{
            {"quantization", "Q4_K_M"},
            {"file_size_mb", 100},
            {"files", {
                {{"url", "https://example.com/m-00001-of-00002.gguf"}, {"filename", "m-00001-of-00002.gguf"}},
                {{"url", "https://example.com/m-00002-of-00002.gguf"}, {"filename", "m-00002-of-00002.gguf"}}
            }},
            {"mmproj", {
                {"url", "https://example.com/mmproj-m-F16.gguf"},
                {"sha256", std::string(64, 'a')},
                {"filename", "mmproj-m-F16.gguf"},
                {"file_size_mb", 10}
            }}
        }}}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(modelJson, error))<<error;

    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo("vision-gguf");
    ASSERT_TRUE(info.has_value());
    ASSERT_EQ(info->variants.size(), 1u);
    const ModelVariant &variant=info->variants.front();
    ASSERT_TRUE(variant.hasMmproj());
    EXPECT_EQ(variant.mmproj->filename, "mmproj-m-F16.gguf");
    EXPECT_EQ(variant.mmprojFileSizeMb, 10);

    // the projector is downloaded, last, but is never one of the model's files
    EXPECT_EQ(variant.getAllFiles().size(), 2u);
    std::vector<VariantDownload> downloads=variant.getDownloadFiles();
    ASSERT_EQ(downloads.size(), 3u);
    EXPECT_EQ(downloads.back().filename, "mmproj-m-F16.gguf");
    EXPECT_EQ(variant.getPrimaryFilename(), "m-00001-of-00002.gguf");

    constexpr int64_t MiB=1024*1024;
    EXPECT_EQ(variant.expectedBytes(downloads[0]), 50*MiB);
    EXPECT_EQ(variant.expectedBytes(downloads.back()), 10*MiB);
    EXPECT_EQ(variant.expectedDownloadBytes(), 110*MiB);

    EXPECT_EQ(info->runtimeOptions.mmprojUseGpu, std::optional<bool>(false));
    EXPECT_EQ(info->runtimeOptions.imageMinTokens, std::optional<int>(1024));
    EXPECT_EQ(info->runtimeOptions.imageMaxTokens, std::optional<int>(4096));

    nlohmann::json written=ModelManager::modelInfoToJson(info.value());
    EXPECT_EQ(written["variants"][0]["mmproj"], modelJson["variants"][0]["mmproj"]);
    EXPECT_EQ(written["runtime_options"]["image_min_tokens"], 1024);
}

TEST_F(ModelManagerConfigInjectionTest, LoraAdaptersAreReadWrittenMergedAndDownloadedWithEveryVariant)
{
    nlohmann::json modelJson={
        {"model", "lora-gguf"},
        {"provider", "llama"},
        {"lora_adapters", {
            {{"name", "shakespeare"}, {"download", {{"url", "https://example.com/shakespeare.gguf"}, {"sha256", std::string(64, 'b')},
                {"filename", "shakespeare.gguf"}}}, {"file_size_mb", 16}, {"scale", 0.5}},
            {{"download", {{"url", ""}, {"filename", "local.gguf"}}}}
        }},
        {"variants", {
            {{"quantization", "Q8_0"}, {"file_size_mb", 38}, {"download", {{"url", "https://example.com/m-q8.gguf"}, {"filename", "m-q8.gguf"}}}},
            {{"quantization", "F16"}, {"file_size_mb", 70}, {"download", {{"url", "https://example.com/m-f16.gguf"}, {"filename", "m-f16.gguf"}}}}
        }}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(modelJson, error))<<error;

    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo("lora-gguf");
    ASSERT_TRUE(info.has_value());
    ASSERT_EQ(info->loraAdapters.size(), 2u);
    EXPECT_EQ(info->loraAdapters[0].name, "shakespeare");
    EXPECT_EQ(info->loraAdapters[0].fileSizeMb, 16);
    EXPECT_DOUBLE_EQ(info->loraAdapters[0].scale, 0.5);
    // unnamed: the filename; no scale: 1
    EXPECT_EQ(info->loraAdapters[1].name, "local.gguf");
    EXPECT_DOUBLE_EQ(info->loraAdapters[1].scale, 1.0);

    // every variant downloads the adapters, after its own files
    constexpr int64_t MiB=1024*1024;
    for(const ModelVariant &variant:info->variants)
    {
        std::vector<VariantDownload> downloads=info->downloadFiles(variant);
        ASSERT_EQ(downloads.size(), 3u);
        EXPECT_EQ(downloads[0].filename, variant.getPrimaryFilename());
        EXPECT_EQ(downloads[1].filename, "shakespeare.gguf");
        EXPECT_EQ(downloads[2].filename, "local.gguf");
        EXPECT_EQ(info->expectedBytes(variant, downloads[1]), 16*MiB);
        EXPECT_EQ(info->expectedBytes(variant, downloads[0]), variant.fileSizeMb*MiB);
        EXPECT_EQ(info->expectedDownloadBytes(variant), (variant.fileSizeMb+16)*MiB);
    }

    nlohmann::json written=ModelManager::modelInfoToJson(info.value());
    EXPECT_EQ(written["lora_adapters"][0], modelJson["lora_adapters"][0]);
    EXPECT_EQ(written["lora_adapters"][1]["name"], "local.gguf");

    // an update without the field keeps them
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson({{"model", "lora-gguf"}, {"provider", "llama"}, {"ranking", 60}}, error))<<error;
    EXPECT_EQ(ModelManager::instance().getModelInfo("lora-gguf")->loraAdapters.size(), 2u);

    // a model without adapters downloads its variant's files alone and writes none
    std::optional<ModelInfo> existing=ModelManager::instance().getModelInfo("existing-model");
    ASSERT_TRUE(existing.has_value());
    EXPECT_FALSE(ModelManager::modelInfoToJson(existing.value()).contains("lora_adapters"));

    EXPECT_FALSE(ModelManager::instance().addModelFromJson({{"model", "bad-lora"}, {"provider", "llama"},
        {"lora_adapters", {{{"name", "no-download"}}}}}, error));
    EXPECT_FALSE(ModelManager::instance().addModelFromJson({{"model", "bad-lora"}, {"provider", "llama"},
        {"lora_adapters", {{{"download", {{"url", ""}, {"filename", "x.gguf"}}}, {"scale", "high"}}}}}, error));
}

TEST_F(ModelManagerConfigInjectionTest, ALocallyProvidedVariantKeepsItsFileThroughAWriteAndUpdate)
{
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({{"model", "local-variant"}, {"provider", "llama"},
        {"variants", {{{"quantization", "Q8_0"}, {"download", {{"url", ""}, {"filename", "m.gguf"}}}}}}}, error))<<error;

    // what the Config tab does: the written config back, with the adapters edited
    nlohmann::json written=ModelManager::modelInfoToJson(ModelManager::instance().getModelInfo("local-variant").value());
    written["lora_adapters"]={{{"download", {{"url", ""}, {"filename", "a.gguf"}}}}};
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(written, error))<<error;

    std::optional<ModelInfo> info=ModelManager::instance().getModelInfo("local-variant");
    ASSERT_TRUE(info.has_value());
    ASSERT_EQ(info->variants.size(), 1u);
    EXPECT_EQ(info->variants[0].getPrimaryFilename(), "m.gguf");
    EXPECT_EQ(info->loraAdapters.size(), 1u);

    // an empty list removes the adapters
    written["lora_adapters"]=nlohmann::json::array();
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(written, error))<<error;
    EXPECT_TRUE(ModelManager::instance().getModelInfo("local-variant")->loraAdapters.empty());
}

TEST_F(ModelManagerConfigInjectionTest, VariantWithMmprojIsNotSkippedAsAProjector)
{
    // a projector-looking primary file is skipped unless the variant names its projector
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({{"model", "clip-only"}, {"provider", "llama"},
        {"variants", {{{"quantization", "F16"}, {"download", {{"url", "https://example.com/mmproj-x.gguf"}, {"filename", "mmproj-x.gguf"}}}}}}}, error))<<error;
    EXPECT_TRUE(ModelManager::instance().getModelInfo("clip-only")->variants.empty());

    ASSERT_TRUE(ModelManager::instance().addModelFromJson({{"model", "vision-named"}, {"provider", "llama"},
        {"variants", {{{"quantization", "F16"}, {"download", {{"url", "https://example.com/vision-x.gguf"}, {"filename", "vision-x.gguf"}}},
            {"mmproj", {{"url", "https://example.com/mmproj-x.gguf"}, {"filename", "mmproj-x.gguf"}}}}}}}, error))<<error;
    EXPECT_EQ(ModelManager::instance().getModelInfo("vision-named")->variants.size(), 1u);
}

TEST_F(ModelManagerConfigInjectionTest, AddModelFromJson_InvalidSchema)
{
    // Missing required 'provider' field
    nlohmann::json modelJson={
        {"model", "bad-model"}
    };

    std::string error;
    EXPECT_FALSE(ModelManager::instance().addModelFromJson(modelJson, error));
    EXPECT_FALSE(error.empty());
}

TEST_F(ModelManagerConfigInjectionTest, AddModelFromJson_DuplicateModel)
{
    nlohmann::json modelJson={
        {"model", "existing-model"},
        {"provider", "mock"}
    };

    std::string error;
    EXPECT_FALSE(ModelManager::instance().addModelFromJson(modelJson, error));
    EXPECT_NE(error.find("already exists"), std::string::npos);
}

TEST_F(ModelManagerConfigInjectionTest, UpdateModelFromJson_NewModel)
{
    nlohmann::json modelJson={
        {"model", "brand-new"},
        {"provider", "mock"},
        {"ranking", 70}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(modelJson, error))<<error;

    auto info=ModelManager::instance().getModelInfo("brand-new");
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->ranking, 70);
}

TEST_F(ModelManagerConfigInjectionTest, UpdateModelFromJson_ExistingModel)
{
    nlohmann::json modelJson={
        {"model", "existing-model"},
        {"provider", "mock"},
        {"ranking", 95},
        {"max_tokens", 8192}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(modelJson, error))<<error;

    auto info=ModelManager::instance().getModelInfo("existing-model");
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->ranking, 95);
    EXPECT_EQ(info->maxTokens, 8192);
}

TEST_F(ModelManagerConfigInjectionTest, UpdateModelFromJson_ProviderChange)
{
    nlohmann::json modelJson={
        {"model", "existing-model"},
        {"provider", "openai"},
        {"ranking", 50}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(modelJson, error))<<error;

    auto provider=ModelManager::instance().getProvider("existing-model");
    ASSERT_TRUE(provider.has_value());
    EXPECT_EQ(provider.value(), "openai");
}

TEST_F(ModelManagerConfigInjectionTest, RemoveModel_Existing)
{
    ASSERT_TRUE(ModelManager::instance().removeModel("existing-model"));

    auto info=ModelManager::instance().getModelInfo("existing-model");
    EXPECT_FALSE(info.has_value());

    auto provider=ModelManager::instance().getProvider("existing-model");
    EXPECT_FALSE(provider.has_value());
}

TEST_F(ModelManagerConfigInjectionTest, RemoveModel_NonExistent)
{
    EXPECT_FALSE(ModelManager::instance().removeModel("no-such-model"));
}

TEST_F(ModelManagerConfigInjectionTest, ModelInfoToJson_RoundTrip)
{
    nlohmann::json modelJson={
        {"model", "roundtrip-model"},
        {"provider", "mock"},
        {"ranking", 75},
        {"context_window", 8192},
        {"max_tokens", 4096},
        {"max_input_tokens", 6144},
        {"max_output_tokens", 2048}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(modelJson, error))<<error;

    auto info=ModelManager::instance().getModelInfo("roundtrip-model");
    ASSERT_TRUE(info.has_value());

    nlohmann::json serialized=ModelManager::modelInfoToJson(info.value());
    EXPECT_EQ(serialized["model"], "roundtrip-model");
    EXPECT_EQ(serialized["provider"], "mock");
    EXPECT_EQ(serialized["ranking"], 75);
    EXPECT_EQ(serialized["context_window"], 8192);
    EXPECT_EQ(serialized["max_tokens"], 4096);
    EXPECT_EQ(serialized["max_input_tokens"], 6144);
    EXPECT_EQ(serialized["max_output_tokens"], 2048);
}

TEST_F(ModelManagerConfigInjectionTest, ModelInfoToJson_WithVariants)
{
    nlohmann::json modelJson={
        {"model", "variant-model"},
        {"provider", "llama"},
        {"variants", nlohmann::json::array({
            {
                {"quantization", "Q4_K_M"},
                {"file_size_mb", 4370},
                {"min_vram_mb", 4096},
                {"recommended_vram_mb", 8192},
                {"download", {
                    {"url", "https://example.com/model.gguf"},
                    {"sha256", "abc123def456abc123def456abc123def456abc123def456abc123def456abcd"},
                    {"filename", "model.gguf"}
                }}
            }
        })},
        {"hardware_requirements", {
            {"min_system_ram_mb", 8192},
            {"parameter_count", "7B"}
        }},
        {"context_scaling", {
            {"base_context", 4096},
            {"max_context", 131072},
            {"vram_per_1k_context_mb", 64}
        }}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(modelJson, error))<<error;

    auto info=ModelManager::instance().getModelInfo("variant-model");
    ASSERT_TRUE(info.has_value());

    nlohmann::json serialized=ModelManager::modelInfoToJson(info.value());
    ASSERT_TRUE(serialized.contains("variants"));
    ASSERT_EQ(serialized["variants"].size(), 1u);
    EXPECT_EQ(serialized["variants"][0]["quantization"], "Q4_K_M");
    EXPECT_EQ(serialized["variants"][0]["file_size_mb"], 4370);
    EXPECT_EQ(serialized["variants"][0]["download"]["url"], "https://example.com/model.gguf");

    ASSERT_TRUE(serialized.contains("hardware_requirements"));
    EXPECT_EQ(serialized["hardware_requirements"]["min_system_ram_mb"], 8192);
    EXPECT_EQ(serialized["hardware_requirements"]["parameter_count"], "7B");

    ASSERT_TRUE(serialized.contains("context_scaling"));
    EXPECT_EQ(serialized["context_scaling"]["max_context"], 131072);
}

TEST_F(ModelManagerConfigInjectionTest, SaveOverrides_WritesFile)
{
    nlohmann::json modelJson={
        {"model", "runtime-model"},
        {"provider", "mock"},
        {"ranking", 60}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(modelJson, error))<<error;

    std::filesystem::path overridePath="test_overrides/runtime.json";
    std::filesystem::create_directories("test_overrides");

    ASSERT_TRUE(ModelManager::instance().saveOverrides(overridePath));
    ASSERT_TRUE(std::filesystem::exists(overridePath));

    std::ifstream file(overridePath);
    nlohmann::json saved=nlohmann::json::parse(file);

    EXPECT_EQ(saved["schema_version"], "1.2.0");
    ASSERT_TRUE(saved.contains("models"));
    ASSERT_EQ(saved["models"].size(), 1u);
    EXPECT_EQ(saved["models"][0]["model"], "runtime-model");
    EXPECT_EQ(saved["models"][0]["provider"], "mock");
}

TEST_F(ModelManagerConfigInjectionTest, SaveOverrides_OnlyRuntimeModels)
{
    // "existing-model" was loaded from config, not runtime
    nlohmann::json modelJson={
        {"model", "injected-model"},
        {"provider", "mock"},
        {"ranking", 40}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(modelJson, error))<<error;

    std::filesystem::path overridePath="test_overrides/runtime.json";
    std::filesystem::create_directories("test_overrides");

    ASSERT_TRUE(ModelManager::instance().saveOverrides(overridePath));

    std::ifstream file(overridePath);
    nlohmann::json saved=nlohmann::json::parse(file);

    // Should only contain the injected model, not the existing one
    ASSERT_EQ(saved["models"].size(), 1u);
    EXPECT_EQ(saved["models"][0]["model"], "injected-model");
}

TEST_F(ModelManagerConfigInjectionTest, ValidateModelJson_MinimalFields)
{
    nlohmann::json modelJson={
        {"model", "minimal"},
        {"provider", "mock"}
    };

    std::string error;
    EXPECT_TRUE(ModelManager::instance().addModelFromJson(modelJson, error))<<error;
}

TEST_F(ModelManagerConfigInjectionTest, AddModelFromJson_AllOptionalFields)
{
    nlohmann::json modelJson={
        {"model", "full-model"},
        {"provider", "openai"},
        {"ranking", 90},
        {"mode", "chat"},
        {"api_base", "https://custom.api.com/v1"},
        {"context_window", 128000},
        {"max_tokens", 16384},
        {"max_input_tokens", 120000},
        {"max_output_tokens", 16384},
        {"pricing", {
            {"prompt_token_cost", 0.00015},
            {"completion_token_cost", 0.0006}
        }}
    };

    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(modelJson, error))<<error;

    auto info=ModelManager::instance().getModelInfo("full-model");
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->mode, "chat");
    EXPECT_TRUE(info->apiBase.has_value());
    EXPECT_EQ(info->apiBase.value(), "https://custom.api.com/v1");
    EXPECT_EQ(info->contextWindow, 128000);
    EXPECT_DOUBLE_EQ(info->pricing.prompt_token_cost, 0.00015);
    EXPECT_DOUBLE_EQ(info->pricing.completion_token_cost, 0.0006);
}

TEST_F(ModelManagerTest, ParseSplitGGUFVariant)
{
    std::filesystem::create_directory(test::configPath("config_split"));
    std::filesystem::create_directory(test::configPath("config_split/models"));
    std::ofstream outfile(test::configPath("config_split/models/split_model.json"));
    outfile << R"({
        "models": [
            {
                "model": "big-model-120b",
                "provider": "llama",
                "variants": [
                    {
                        "quantization": "Q4_K_M",
                        "file_size_mb": 70000,
                        "min_vram_mb": 40000,
                        "recommended_vram_mb": 48000,
                        "download": {
                            "url": "https://example.com/big-model-Q4_K_M-00001-of-00002.gguf",
                            "sha256": "aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa1",
                            "filename": "big-model-Q4_K_M-00001-of-00002.gguf"
                        },
                        "files": [
                            {
                                "url": "https://example.com/big-model-Q4_K_M-00001-of-00002.gguf",
                                "sha256": "aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa1",
                                "filename": "big-model-Q4_K_M-00001-of-00002.gguf"
                            },
                            {
                                "url": "https://example.com/big-model-Q4_K_M-00002-of-00002.gguf",
                                "sha256": "bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb2",
                                "filename": "big-model-Q4_K_M-00002-of-00002.gguf"
                            }
                        ]
                    }
                ]
            }
        ]
    })";
    outfile.close();

    ModelManager &mm=ModelManager::instance();
    mm.initialize({test::configPath("config_split")});

    auto model=mm.getModelInfo("big-model-120b");
    ASSERT_TRUE(model.has_value());
    ASSERT_EQ(model->variants.size(), 1u);

    const ModelVariant &v=model->variants[0];
    EXPECT_EQ(v.quantization, "Q4_K_M");
    EXPECT_EQ(v.fileSizeMb, 70000);

    // Single-file download field (backward compat)
    EXPECT_EQ(v.download.url, "https://example.com/big-model-Q4_K_M-00001-of-00002.gguf");
    EXPECT_EQ(v.download.filename, "big-model-Q4_K_M-00001-of-00002.gguf");

    // Multi-file files array
    ASSERT_EQ(v.files.size(), 2u);
    EXPECT_EQ(v.files[0].filename, "big-model-Q4_K_M-00001-of-00002.gguf");
    EXPECT_EQ(v.files[1].filename, "big-model-Q4_K_M-00002-of-00002.gguf");
    EXPECT_EQ(v.files[1].sha256, "bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb2");

    // Helper methods
    EXPECT_TRUE(v.isSplit());
    EXPECT_EQ(v.getPrimaryFilename(), "big-model-Q4_K_M-00001-of-00002.gguf");

    std::vector<VariantDownload> allFiles=v.getAllFiles();
    ASSERT_EQ(allFiles.size(), 2u);
    EXPECT_EQ(allFiles[0].filename, "big-model-Q4_K_M-00001-of-00002.gguf");
    EXPECT_EQ(allFiles[1].filename, "big-model-Q4_K_M-00002-of-00002.gguf");

    std::filesystem::remove_all(test::configPath("config_split"));
}

TEST_F(ModelManagerTest, SingleFileVariantBackwardCompat)
{
    // Single-file variant without "files" array should still work
    ModelManager &mm=ModelManager::instance();
    mm.initialize({test::configPath("config1")});

    auto model=mm.getModelInfo("model1");
    ASSERT_TRUE(model.has_value());

    // Build a single-file variant via JSON injection
    nlohmann::json modelJson={
        {"model", "single-file-model"},
        {"provider", "llama"},
        {"variants", {{
            {"quantization", "Q8_0"},
            {"file_size_mb", 8100},
            {"min_vram_mb", 8192},
            {"download", {
                {"url", "https://example.com/single.gguf"},
                {"sha256", "abc123def456abc123def456abc123def456abc123def456abc123def456abcd"},
                {"filename", "single.gguf"}
            }}
        }}}
    };

    std::string error;
    ASSERT_TRUE(mm.addModelFromJson(modelJson, error))<<error;

    auto info=mm.getModelInfo("single-file-model");
    ASSERT_TRUE(info.has_value());
    ASSERT_EQ(info->variants.size(), 1u);

    const ModelVariant &v=info->variants[0];

    // files array should be empty
    EXPECT_TRUE(v.files.empty());
    EXPECT_FALSE(v.isSplit());

    // getAllFiles() should fall back to the single download field
    std::vector<VariantDownload> allFiles=v.getAllFiles();
    ASSERT_EQ(allFiles.size(), 1u);
    EXPECT_EQ(allFiles[0].filename, "single.gguf");
    EXPECT_EQ(allFiles[0].url, "https://example.com/single.gguf");

    // getPrimaryFilename() should return the single download filename
    EXPECT_EQ(v.getPrimaryFilename(), "single.gguf");
}

TEST_F(ModelManagerTest, SplitVariantSerializationRoundTrip)
{
    nlohmann::json modelJson={
        {"model", "roundtrip-split"},
        {"provider", "llama"},
        {"variants", {{
            {"quantization", "Q4_K_M"},
            {"file_size_mb", 70000},
            {"min_vram_mb", 40000},
            {"recommended_vram_mb", 48000},
            {"download", {
                {"url", "https://example.com/shard-00001-of-00003.gguf"},
                {"sha256", "aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa1"},
                {"filename", "shard-00001-of-00003.gguf"}
            }},
            {"files", {
                {{"url", "https://example.com/shard-00001-of-00003.gguf"},
                 {"sha256", "aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa1"},
                 {"filename", "shard-00001-of-00003.gguf"}},
                {{"url", "https://example.com/shard-00002-of-00003.gguf"},
                 {"sha256", "bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb2"},
                 {"filename", "shard-00002-of-00003.gguf"}},
                {{"url", "https://example.com/shard-00003-of-00003.gguf"},
                 {"sha256", "ccc333ccc333ccc333ccc333ccc333ccc333ccc333ccc333ccc333ccc333ccc3"},
                 {"filename", "shard-00003-of-00003.gguf"}}
            }}
        }}}
    };

    ModelManager &mm=ModelManager::instance();
    mm.initialize({test::configPath("config1")});

    std::string error;
    ASSERT_TRUE(mm.addModelFromJson(modelJson, error))<<error;

    auto info=mm.getModelInfo("roundtrip-split");
    ASSERT_TRUE(info.has_value());

    // Serialize back to JSON
    nlohmann::json outputJson=ModelManager::modelInfoToJson(info.value());

    // Verify files array is present in output
    ASSERT_TRUE(outputJson.contains("variants"));
    ASSERT_EQ(outputJson["variants"].size(), 1u);
    ASSERT_TRUE(outputJson["variants"][0].contains("files"));
    ASSERT_EQ(outputJson["variants"][0]["files"].size(), 3u);
    EXPECT_EQ(outputJson["variants"][0]["files"][2]["filename"].get<std::string>(), "shard-00003-of-00003.gguf");

    // Verify download field is also present (backward compat)
    ASSERT_TRUE(outputJson["variants"][0].contains("download"));
    EXPECT_EQ(outputJson["variants"][0]["download"]["filename"].get<std::string>(), "shard-00001-of-00003.gguf");
}

TEST_F(ModelManagerTest, VisionModelMmprojParsing)
{
    nlohmann::json modelJson={
        {"model", "vision-model"},
        {"provider", "llama"},
        {"input_modalities", {"text", "image"}},
        {"default_context", 65536},
        {"runtime_options", {{"mmproj_use_gpu", false}, {"image_min_tokens", 1024}, {"image_max_tokens", 4096}}},
        {"variants", {{
            {"quantization", "Q4_K_M"},
            {"file_size_mb", 18847},
            {"min_vram_mb", 20480},
            {"download", {
                {"url", "https://example.com/vision-Q4_K_M.gguf"},
                {"sha256", "aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa111aaa1"},
                {"filename", "vision-Q4_K_M.gguf"}
            }},
            {"mmproj", {
                {"url", "https://example.com/mmproj-vision-Q8_0.gguf"},
                {"sha256", "bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb2"},
                {"filename", "mmproj-vision-Q8_0.gguf"},
                {"file_size_mb", 737}
            }}
        }}}
    };

    ModelManager &mm=ModelManager::instance();
    mm.initialize({test::configPath("config1")});

    std::string error;
    ASSERT_TRUE(mm.addModelFromJson(modelJson, error))<<error;

    auto info=mm.getModelInfo("vision-model");
    ASSERT_TRUE(info.has_value());

    EXPECT_TRUE(info->supportsImageInput());
    EXPECT_EQ(info->defaultContext, 65536);
    ASSERT_TRUE(info->runtimeOptions.mmprojUseGpu.has_value());
    EXPECT_FALSE(info->runtimeOptions.mmprojUseGpu.value());
    ASSERT_TRUE(info->runtimeOptions.imageMinTokens.has_value());
    EXPECT_EQ(info->runtimeOptions.imageMinTokens.value(), 1024);
    ASSERT_TRUE(info->runtimeOptions.imageMaxTokens.has_value());
    EXPECT_EQ(info->runtimeOptions.imageMaxTokens.value(), 4096);

    ASSERT_EQ(info->variants.size(), 1u);
    const ModelVariant &v=info->variants[0];

    EXPECT_TRUE(v.hasMmproj());
    EXPECT_EQ(v.mmproj->filename, "mmproj-vision-Q8_0.gguf");
    EXPECT_EQ(v.mmprojFileSizeMb, 737);
    EXPECT_EQ(v.expectedDownloadBytes(), int64_t(18847+737)*1024*1024);

    // The projector must never be picked as the model load path, but must be
    // part of the download set (trailing the model shards).
    EXPECT_EQ(v.getPrimaryFilename(), "vision-Q4_K_M.gguf");

    std::vector<VariantDownload> allFiles=v.getDownloadFiles();
    ASSERT_EQ(allFiles.size(), 2u);
    EXPECT_EQ(allFiles[0].filename, "vision-Q4_K_M.gguf");
    EXPECT_EQ(allFiles[1].filename, "mmproj-vision-Q8_0.gguf");
    EXPECT_EQ(allFiles[1].sha256, "bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb222bbb2");

    // Round-trip through JSON (injected configs are persisted this way)
    nlohmann::json outputJson=ModelManager::modelInfoToJson(info.value());
    ASSERT_TRUE(outputJson.contains("input_modalities"));
    EXPECT_EQ(outputJson["input_modalities"].size(), 2u);
    EXPECT_EQ(outputJson["default_context"].get<int>(), 65536);
    ASSERT_TRUE(outputJson["variants"][0].contains("mmproj"));
    EXPECT_EQ(outputJson["variants"][0]["mmproj"]["filename"].get<std::string>(), "mmproj-vision-Q8_0.gguf");
    EXPECT_EQ(outputJson["variants"][0]["mmproj"]["file_size_mb"].get<int>(), 737);
    ASSERT_TRUE(outputJson.contains("runtime_options"));
    EXPECT_FALSE(outputJson["runtime_options"]["mmproj_use_gpu"].get<bool>());
    EXPECT_EQ(outputJson["runtime_options"]["image_min_tokens"].get<int>(), 1024);
    EXPECT_EQ(outputJson["runtime_options"]["image_max_tokens"].get<int>(), 4096);
}

TEST_F(ModelManagerTest, TextModelHasNoImageSupport)
{
    ModelManager &mm=ModelManager::instance();
    mm.initialize({test::configPath("config1")});

    nlohmann::json modelJson={
        {"model", "text-only-model"},
        {"provider", "llama"},
        {"variants", {{
            {"quantization", "Q8_0"},
            {"download", {
                {"url", "https://example.com/text.gguf"},
                {"sha256", "abc123def456abc123def456abc123def456abc123def456abc123def456abcd"},
                {"filename", "text.gguf"}
            }}
        }}}
    };

    std::string error;
    ASSERT_TRUE(mm.addModelFromJson(modelJson, error))<<error;

    auto info=mm.getModelInfo("text-only-model");
    ASSERT_TRUE(info.has_value());
    EXPECT_FALSE(info->supportsImageInput());
    EXPECT_TRUE(info->inputModalities.empty());
    EXPECT_FALSE(info->variants[0].hasMmproj());
    EXPECT_EQ(info->variants[0].getAllFiles().size(), 1u);
}

/// Runs each test in an empty temporary working directory, the way a
/// self-test runs next to a live server's arbiterAI_config checkout.
class ModelManagerConfigSyncTest : public ::testing::Test
{
protected:
    std::filesystem::path m_previousCwd;
    std::filesystem::path m_cwd;

    void SetUp() override
    {
        ModelManager::reset();
        m_previousCwd=std::filesystem::current_path();
        m_cwd=test::configTestRoot()/"sync-cwd";
        std::filesystem::create_directories(m_cwd/"local"/"models");
        std::ofstream(m_cwd/"local"/"models"/"local.json")<<R"({"models": [{"model": "local-model", "provider": "mock"}]})";
        std::filesystem::current_path(m_cwd);
        // Exercise the production cwd default only inside this owned directory.
        ModelManager::instance().setRemoteConfigOptions(RemoteConfigOptions{});
    }

    void TearDown() override
    {
        std::filesystem::current_path(m_previousCwd);
        std::filesystem::remove_all(m_cwd);
        ModelManager::reset();
    }

    static std::set<std::string> listTree(const std::filesystem::path &root)
    {
        std::set<std::string> entries;
        for(const std::filesystem::directory_entry &entry:std::filesystem::recursive_directory_iterator(root))
        {
            std::string line=entry.path().string();
            if(entry.is_regular_file())
                line+=" "+std::to_string(entry.file_size())+" "+std::to_string(entry.last_write_time().time_since_epoch().count());
            entries.insert(line);
        }
        return entries;
    }
};

TEST_F(ModelManagerConfigSyncTest, SyncOffDoesNotCloneIntoCwd)
{
    ModelManager &manager=ModelManager::instance();
    manager.setConfigSync(false);

    EXPECT_TRUE(manager.initialize({m_cwd/"local"}));
    EXPECT_TRUE(manager.getModelInfo("local-model").has_value());
    EXPECT_FALSE(std::filesystem::exists(m_cwd/"arbiterAI_config"));
}

TEST_F(ModelManagerConfigSyncTest, SyncOffReadsCachedCheckoutAsIs)
{
    std::filesystem::path checkout=m_cwd/"arbiterAI_config";
    std::filesystem::create_directories(checkout/"configs"/"defaults"/"models");
    std::ofstream(checkout/"configs"/"defaults"/"models"/"cached.json")<<R"({"models": [{"model": "cached-model", "provider": "mock"}]})";
    std::set<std::string> before=listTree(checkout);

    ModelManager &manager=ModelManager::instance();
    manager.setConfigSync(false);

    EXPECT_TRUE(manager.initialize({}));
    EXPECT_TRUE(manager.getModelInfo("cached-model").has_value());
    EXPECT_EQ(listTree(checkout), before);
}

} // namespace arbiterAI
