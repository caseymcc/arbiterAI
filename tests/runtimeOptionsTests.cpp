#include "configTestSupport.h"
#include "arbiterAI/runtimeOptions.h"
#include "arbiterAI/modelManager.h"
#ifdef ARBITERAI_TEST_SERVER_ROUTES
#include "routes.h"
#endif
#include <gtest/gtest.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <string>
#include <thread>

namespace arbiterAI
{

#ifdef ARBITERAI_TEST_SERVER_ROUTES
class RuntimeOptionsHttpTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        server::registerRoutes(m_server);
        m_port=m_server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(m_port, 0);
        m_thread=std::thread([this]() { m_server.listen_after_bind(); });
        m_server.wait_until_ready();
    }

    void TearDown() override
    {
        m_server.stop();
        if(m_thread.joinable())
            m_thread.join();
    }

    server::RequestLimitsServer m_server;
    std::thread m_thread;
    int m_port=0;
};

TEST_F(RuntimeOptionsHttpTest, InvalidMoeLoadReturns400AndTheServerStillAnswers)
{
    httplib::Client client("127.0.0.1", m_port);
    client.set_connection_timeout(2);
    client.set_read_timeout(2);
    client.set_write_timeout(2);
    // No model is configured: validation must finish before any load attempt.
    httplib::Result load=client.Post("/api/models/no-model-needed/load",
        R"({"runtime_options":{"n_cpu_moe":2147483647}})", "application/json");
    ASSERT_TRUE(load);
    EXPECT_EQ(load->status, 400);
    const nlohmann::json error=nlohmann::json::parse(load->body);
    EXPECT_EQ(error["error"]["code"], "invalid_runtime_option");
    EXPECT_EQ(error["error"]["message"], "runtime option 'n_cpu_moe' is out of range");

    httplib::Result health=client.Get("/health");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);
    EXPECT_EQ(nlohmann::json::parse(health->body)["status"], "ok");
    httplib::Result catalog=client.Get("/api/runtime-options");
    ASSERT_TRUE(catalog);
    EXPECT_EQ(catalog->status, 200);
    EXPECT_EQ(nlohmann::json::parse(catalog->body)["runtime_options"], runtimeOptionCatalog());
}

TEST_F(RuntimeOptionsHttpTest, InvalidAffinityProtectionIsRejectedBeforeModelLoad)
{
    httplib::Client client("127.0.0.1", m_port);
    for(const nlohmann::json &value:std::vector<nlohmann::json>{-1, nullptr, true, "300", 1.5, uint64_t(4294967296)})
    {
        SCOPED_TRACE(value.dump());
        const std::string body=nlohmann::json({{"runtime_options",
            {{"prompt_cache_affinity_protection_seconds", value}}}}).dump();
        const httplib::Result result=client.Post("/api/models/no-model-needed/load", body, "application/json");
        ASSERT_TRUE(result);
        EXPECT_EQ(result->status, 400);
        EXPECT_EQ(nlohmann::json::parse(result->body)["error"]["code"], "invalid_runtime_option");
        EXPECT_NE(nlohmann::json::parse(result->body)["error"]["message"].get<std::string>().find(
            "prompt_cache_affinity_protection_seconds"), std::string::npos);
    }
}

#endif

namespace
{

// A valid value for every registered option, derived from the registry alone;
// a group's in the group's object.
nlohmann::json sampleOptions()
{
    nlohmann::json sample=nlohmann::json::object();

    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        nlohmann::json &group=spec.group.empty()?sample:sample[spec.group];
        std::string type=spec.typeName();
        if(type=="boolean")
            group[spec.name]=true;
        else if(type=="integer")
            group[spec.name]=static_cast<int>(spec.minimum.value_or(0))+1;
        else if(type=="number")
            group[spec.name]=spec.maximum.has_value()?(spec.minimum.value_or(0)+spec.maximum.value())/2:spec.minimum.value_or(0)+0.5;
        else if(spec.itemTypeName()=="string")
            group[spec.name]=spec.validValues.empty()?std::vector<std::string>{"x", "y"}:std::vector<std::string>{spec.validValues.back(), spec.validValues.front()};
        else if(type=="array")
            group[spec.name]={0.75, 0.25};
        else
            group[spec.name]=spec.validValues.empty()?"sample":spec.validValues.back();
    }
    return sample;
}

// Option names a parser could plausibly accept that are not registered.
const std::vector<std::string> unlistedNames={"unlisted_option", "mlock", "cache_type_k", "ngl", "flashAttn"};

} // namespace

class RuntimeOptionsRegistryTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ModelManager::reset();
        std::filesystem::create_directories(test::configPath("runtime_options_cfg/models"));
        std::ofstream(test::configPath("runtime_options_cfg/models/base.json"))<<R"({"models": []})";
        ModelManager::instance().setConfigSync(false);
        ModelManager::instance().initialize({test::configPath("runtime_options_cfg")});
    }

    void TearDown() override
    {
        std::filesystem::remove_all(test::configPath("runtime_options_cfg"));
        ModelManager::reset();
    }

    nlohmann::json configRoundTrip(const nlohmann::json &runtimeOptions)
    {
        nlohmann::json modelJson={
            {"model", "runtime-options-model"},
            {"provider", "mock"},
            {"runtime_options", runtimeOptions}
        };
        std::string error;
        ModelManager::instance().removeModel("runtime-options-model");
        if(!ModelManager::instance().addModelFromJson(modelJson, error))
            return nlohmann::json::object();

        std::optional<ModelInfo> info=ModelManager::instance().getModelInfo("runtime-options-model");
        if(!info.has_value())
            return nlohmann::json::object();
        return ModelManager::modelInfoToJson(info.value()).value("runtime_options", nlohmann::json::object());
    }
};

TEST_F(RuntimeOptionsRegistryTest, EveryRegisteredOptionRoundTrips)
{
    nlohmann::json sample=sampleOptions();

    RuntimeOptions opts;
    std::vector<std::string> errors;
    EXPECT_TRUE(parseRuntimeOptions(sample, opts, errors))<<(errors.empty()?"":errors.front());
    EXPECT_EQ(runtimeOptionsToJson(opts), sample);

    RuntimeOptions merged;
    merged.mergeFrom(opts);
    EXPECT_EQ(runtimeOptionsToJson(merged), sample);

    EXPECT_EQ(configRoundTrip(sample), sample);
}

TEST_F(RuntimeOptionsRegistryTest, AffinityProtectionIsLoadTimeWithZeroAndDefault300)
{
    const std::string name="prompt_cache_affinity_protection_seconds";
    const RuntimeOptionSpec *spec=findRuntimeOption(name);
    ASSERT_NE(spec, nullptr);
    EXPECT_EQ(spec->typeName(), "integer");
    EXPECT_EQ(spec->apply, RuntimeOptionApply::LoadTime);
    EXPECT_EQ(spec->minimum, std::optional<double>(0));
    EXPECT_EQ(spec->defaultValue, 300);
    for(int seconds:{0, 300, std::numeric_limits<int>::max()})
    {
        const nlohmann::json input={{name, seconds}};
        RuntimeOptions parsed;
        std::vector<std::string> errors;
        ASSERT_TRUE(parseRuntimeOptions(input, parsed, errors));
        EXPECT_EQ(runtimeOptionsToJson(parsed), input);
        EXPECT_EQ(configRoundTrip(input), input);
        RuntimeOptions active;
        active.mergeFrom(parsed);
        active.takeLiveOptions(RuntimeOptions());
        EXPECT_EQ(runtimeOptionsToJson(active), input);
    }
    for(const nlohmann::json &value:std::vector<nlohmann::json>{-1, nullptr, true, "300", 1.5, uint64_t(4294967296)})
    {
        RuntimeOptions parsed;
        std::vector<std::string> errors;
        EXPECT_FALSE(parseRuntimeOptions({{name, value}}, parsed, errors));
        EXPECT_FALSE(errors.empty());
        EXPECT_EQ(runtimeOptionsToJson(parsed), nlohmann::json::object());
    }
}

TEST_F(RuntimeOptionsRegistryTest, ParsersRejectOptionsNotInRegistry)
{
    for(const std::string &name:unlistedNames)
    {
        ASSERT_EQ(findRuntimeOption(name), nullptr)<<name;

        nlohmann::json input={{name, true}};
        RuntimeOptions opts;
        std::vector<std::string> errors;
        EXPECT_FALSE(parseRuntimeOptions(input, opts, errors))<<"parser accepted unlisted option '"<<name<<"'";
        EXPECT_EQ(runtimeOptionsToJson(opts), nlohmann::json::object())<<name;

        nlohmann::json fromConfig=configRoundTrip(input);
        EXPECT_FALSE(fromConfig.contains(name))<<"model config parser accepted unlisted option '"<<name<<"'";
    }
}

TEST_F(RuntimeOptionsRegistryTest, InvalidValuesAreRejected)
{
    std::vector<nlohmann::json> invalid={
        {{"flash_attn", "yes"}},
        {{"kv_cache_type_k", "q9_9"}},
        {{"reasoning_budget", -2}},
        {{"load_mode", "mmap+mlock"}},
        {{"tensor_split", {1, "x"}}},
        {{"tensor_split", {1, -0.5}}},
        {{"tensor_split", 3}},
        {{"n_batch", 0}},
        {{"n_gpu_layers", 1.5}},
        {{"override_tensor", 3}},
        {{"sampling", 3}},
        {{"top_k", 1}},
        {{"sampling", {{"flash_attn", true}}}},
        {{"sampling", {{"temperature", "hot"}}}},
        {{"sampling", {{"temperature", -0.5}}}},
        {{"sampling", {{"top_p", 1.5}}}},
        {{"sampling", {{"top_k", 1.5}}}},
        {{"sampling", {{"mirostat", 3}}}},
        {{"sampling", {{"samplers", {"top_k", "bogus"}}}}},
        {{"sampling", {{"dry_sequence_breakers", {"\n", 1}}}}},
        {{"speculative", 3}},
        {{"n_max", 4}},
        {{"speculative", {{"temperature", 0.5}}}},
        {{"speculative", {{"types", {"ngram_simple", "eagle3"}}}}},
        {{"speculative", {{"types", "ngram_simple"}}}},
        {{"speculative", {{"n_max", -1}}}},
        {{"speculative", {{"p_min", 1.5}}}}
    };

    for(const nlohmann::json &input:invalid)
    {
        RuntimeOptions opts;
        std::vector<std::string> errors;
        EXPECT_FALSE(parseRuntimeOptions(input, opts, errors))<<input.dump();
        EXPECT_EQ(runtimeOptionsToJson(opts), nlohmann::json::object())<<input.dump();
    }
}

TEST_F(RuntimeOptionsRegistryTest, ValidOptionsSurviveAnInvalidNeighbour)
{
    RuntimeOptions opts;
    std::vector<std::string> errors;
    EXPECT_FALSE(parseRuntimeOptions({{"flash_attn", false}, {"unlisted_option", 1}}, opts, errors));
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(opts.flashAttn, std::optional<bool>(false));
}

TEST_F(RuntimeOptionsRegistryTest, EveryIntegerRejectsOverflowBeforeAssignment)
{
    const std::vector<nlohmann::json> overflow={
        int64_t(std::numeric_limits<int>::max())+1,
        int64_t(std::numeric_limits<int>::min())-1,
        uint64_t(4294967296),
        std::numeric_limits<uint64_t>::max()
    };
    const nlohmann::json initial=sampleOptions();
    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        if(spec.typeName()!="integer")
            continue;
        for(const nlohmann::json &value:overflow)
        {
            SCOPED_TRACE(spec.group+"."+spec.name+"="+value.dump());
            RuntimeOptions opts;
            std::vector<std::string> errors;
            ASSERT_TRUE(parseRuntimeOptions(initial, opts, errors));
            nlohmann::json input={{"flash_attn", false}};
            (spec.group.empty()?input:input[spec.group])[spec.name]=value;
            EXPECT_FALSE(parseRuntimeOptions(input, opts, errors));
            EXPECT_EQ(errors, std::vector<std::string>({"runtime option '"+spec.name+"' is out of range"}));
            nlohmann::json expected=initial;
            expected["flash_attn"]=false;
            EXPECT_EQ(runtimeOptionsToJson(opts), expected);

            RuntimeOptions unset;
            errors.clear();
            EXPECT_FALSE(parseRuntimeOptions(input, unset, errors));
            EXPECT_EQ(runtimeOptionsToJson(unset), nlohmann::json({{"flash_attn", false}}));
        }
        for(const nlohmann::json &value:{nlohmann::json(1.0), nlohmann::json("1"), nlohmann::json(true)})
        {
            RuntimeOptions opts;
            std::vector<std::string> errors;
            nlohmann::json input;
            (spec.group.empty()?input:input[spec.group])[spec.name]=value;
            EXPECT_FALSE(parseRuntimeOptions(input, opts, errors));
            EXPECT_EQ(errors, std::vector<std::string>({"runtime option '"+spec.name+"' must be of type integer"}));
            EXPECT_EQ(runtimeOptionsToJson(opts), nlohmann::json::object());
        }
    }
}

TEST_F(RuntimeOptionsRegistryTest, SharedFieldValidatorRejectsIntegerOverflow)
{
    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        if(spec.typeName()!="integer"||spec.group.empty())
            continue;
        for(const nlohmann::json &value:std::vector<nlohmann::json>{
            int64_t(std::numeric_limits<int>::max())+1,
            int64_t(std::numeric_limits<int>::min())-1,
            uint64_t(4294967296), std::numeric_limits<uint64_t>::max()})
        {
            SCOPED_TRACE(spec.group+"."+spec.name+"="+value.dump());
            std::vector<std::string> errors;
            EXPECT_FALSE(checkSamplingFields({{spec.name, value}}, errors, spec.group));
            EXPECT_EQ(errors, std::vector<std::string>({"runtime option '"+spec.name+"' is out of range"}));
        }
    }
}

TEST_F(RuntimeOptionsRegistryTest, IntegerBoundsAreAdvertisedAndInclusive)
{
    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
    {
        if(spec.typeName()!="integer")
            continue;
        SCOPED_TRACE(spec.group+"."+spec.name);
        const int maximum=spec.name=="n_cpu_moe"?256:
            (spec.name=="n_threads"||spec.name=="n_threads_batch"?512:
                (spec.name=="mirostat"?2:(spec.name=="prefill_yield"?90:std::numeric_limits<int>::max())));
        EXPECT_EQ(spec.maximum, std::optional<double>(maximum));
        ASSERT_TRUE(spec.minimum.has_value());
        for(const nlohmann::json &value:std::vector<nlohmann::json>{
            static_cast<int>(spec.minimum.value()), maximum, uint64_t(maximum)})
        {
            nlohmann::json input=nlohmann::json::object();
            (spec.group.empty()?input:input[spec.group])[spec.name]=value;
            RuntimeOptions opts;
            std::vector<std::string> errors;
            EXPECT_TRUE(parseRuntimeOptions(input, opts, errors));
            EXPECT_TRUE(errors.empty());
            EXPECT_EQ(runtimeOptionsToJson(opts), input);
            if(!spec.group.empty())
                EXPECT_TRUE(checkSamplingFields(input[spec.group], errors, spec.group));
        }
        for(int64_t value:{int64_t(spec.minimum.value())-1, int64_t(maximum)+1})
        {
            nlohmann::json input=nlohmann::json::object();
            (spec.group.empty()?input:input[spec.group])[spec.name]=value;
            RuntimeOptions opts;
            std::vector<std::string> errors;
            EXPECT_FALSE(parseRuntimeOptions(input, opts, errors));
            EXPECT_EQ(errors, std::vector<std::string>({"runtime option '"+spec.name+"' is out of range"}));
            EXPECT_EQ(runtimeOptionsToJson(opts), nlohmann::json::object());
        }
    }
    RuntimeOptions opts;
    std::vector<std::string> errors;
    EXPECT_FALSE(parseRuntimeOptions({{"n_cpu_moe", std::numeric_limits<int>::max()}}, opts, errors));
    EXPECT_EQ(errors, std::vector<std::string>({"runtime option 'n_cpu_moe' is out of range"}));
    EXPECT_FALSE(opts.nCpuMoe.has_value());
}

TEST_F(RuntimeOptionsRegistryTest, ModelConfigsRefuseIntegerOverflowWithDiagnostics)
{
    for(const nlohmann::json &runtime:std::vector<nlohmann::json>{
        {{"n_cpu_moe", 257}}, {{"n_threads", 513}}, {{"n_threads_batch", 513}},
        {{"n_batch", uint64_t(4294967296)}},
        {{"sampling", {{"top_k", int64_t(std::numeric_limits<int>::max())+1}}}},
        {{"speculative", {{"n_max", std::numeric_limits<uint64_t>::max()}}}}})
    {
        SCOPED_TRACE(runtime.dump());
        const nlohmann::json model={{"model", "invalid-integer"}, {"provider", "mock"}, {"runtime_options", runtime}};
        std::string error;
        EXPECT_FALSE(ModelManager::validateConfig({{"models", nlohmann::json::array({model})}}, error));
        EXPECT_NE(error.find("runtime_options"), std::string::npos)<<error;
        EXPECT_FALSE(ModelManager::instance().addModelFromJson(model, error));
        EXPECT_NE(error.find("runtime_options"), std::string::npos)<<error;
        EXPECT_FALSE(ModelManager::instance().getModelInfo("invalid-integer").has_value());
        ModelManager::instance().removeModel("invalid-integer");
    }
}

TEST_F(RuntimeOptionsRegistryTest, NoMmapIsAnAliasOfLoadModeAndLoadModeWins)
{
    RuntimeOptions opts;
    EXPECT_EQ(opts.resolvedLoadMode(), std::nullopt);
    opts.noMmap=true;
    EXPECT_EQ(opts.resolvedLoadMode(), std::optional<std::string>("none"));
    opts.noMmap=false;
    EXPECT_EQ(opts.resolvedLoadMode(), std::optional<std::string>("mmap"));
    opts.loadMode="mlock";
    EXPECT_EQ(opts.resolvedLoadMode(), std::optional<std::string>("mlock"));
}

TEST_F(RuntimeOptionsRegistryTest, TakeLiveOptionsLeavesTheLoadTimeOptions)
{
    RuntimeOptions active;
    active.flashAttn=true;
    active.nBatch=1024;
    active.reasoningBudget=4096;

    RuntimeOptions resolved;
    resolved.flashAttn=false;
    resolved.nBatch=256;
    active.takeLiveOptions(resolved);
    EXPECT_EQ(active.flashAttn, std::optional<bool>(true));
    EXPECT_EQ(active.nBatch, std::optional<int>(1024));
    // a live option the new resolution leaves unset is unset
    EXPECT_EQ(active.reasoningBudget, std::nullopt);

    resolved.reasoningBudget=0;
    active.takeLiveOptions(resolved);
    EXPECT_EQ(active.reasoningBudget, std::optional<int>(0));
}

TEST_F(RuntimeOptionsRegistryTest, CatalogListsEveryRegisteredOption)
{
    nlohmann::json catalog=runtimeOptionCatalog();
    ASSERT_EQ(catalog.size(), runtimeOptionRegistry().size());

    std::set<std::string> names;
    for(const nlohmann::json &entry:catalog)
    {
        names.insert(entry.at("name").get<std::string>());
        EXPECT_FALSE(entry.value("label", std::string()).empty())<<entry.dump();
        EXPECT_TRUE(entry.contains("type"));
        EXPECT_TRUE(entry.contains("default"));
        EXPECT_TRUE(entry.contains("description"));
        std::string apply=entry.at("apply").get<std::string>();
        EXPECT_TRUE(apply=="load"||apply=="live")<<apply;
    }
    for(const RuntimeOptionSpec &spec:runtimeOptionRegistry())
        EXPECT_EQ(names.count(spec.name), 1u)<<spec.name;

    EXPECT_EQ(names.count("vulkan_no_host_visible_vram"), 1u);
}

// The dashboard's tests build the Config tab from this fixture.
TEST_F(RuntimeOptionsRegistryTest, DashboardFixtureMatchesTheCatalog)
{
    std::ifstream file(std::string(ARBITERAI_SOURCE_DIR)+"/src/dashboard/tests/fixtures/runtimeOptions.json");
    ASSERT_TRUE(file.good());
    nlohmann::json fixture=nlohmann::json::parse(file, nullptr, false);
    nlohmann::json catalog=runtimeOptionCatalog();
    EXPECT_EQ(fixture.value("runtime_options", nlohmann::json()), catalog)
        <<"src/dashboard/tests/fixtures/runtimeOptions.json's runtime_options should read:\n"<<catalog.dump(2);
}

TEST_F(RuntimeOptionsRegistryTest, VulkanNoHostVisibleVramIsReadFromModelConfigs)
{
    nlohmann::json input={{"vulkan_no_host_visible_vram", true}};
    EXPECT_EQ(configRoundTrip(input), input);
}

} // namespace arbiterAI
