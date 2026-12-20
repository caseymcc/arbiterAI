#include "dashboardTest.h"
#include "panels/widgets.h"

#include <gweni/controls/textBox.h>
#include <gweni/controls/toast.h>

#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>

using arbiterAI::dashboard::ConfigPanel;
using arbiterAI::dashboard::ContextFit;
using arbiterAI::dashboard::StartupModel;
using arbiterAI::dashboard::Tab;
using arbiterAI::dashboard::contextFit;
namespace palette=arbiterAI::dashboard::palette;

namespace
{

std::string selected(gweni::controls::ComboBox *combo)
{
    gweni::controls::Label *item=combo->getSelectedItem();
    return item?item->getName():std::string();
}

}//namespace

class ConfigTest: public DashboardTest
{
protected:
    ConfigPanel &config() { return m_app->config(); }

    void ok(const std::string &path, const std::string &method, const nlohmann::json &reply=nlohmann::json::object())
    {
        m_data.setJson(path, reply, method);
    }

    /// the methods and paths of the requests that are not polls (GETs)
    std::vector<std::string> writes()
    {
        std::vector<std::string> list;
        for(const auto &request:m_data.requests())
        {
            if(request.method!="GET")
                list.push_back(request.method+" "+request.path);
        }
        return list;
    }

    const nlohmann::json *lastBody(const std::string &method, const std::string &path)
    {
        const nlohmann::json *body=nullptr;
        for(const auto &request:m_data.requests())
        {
            if(request.method==method && request.path==path)
                body=&request.body;
        }
        return body;
    }
};

class ConfigInitializationTest: public DashboardTest
{
protected:
    void TearDown() override
    {
        m_panel.reset();
        m_page.reset();
        DashboardTest::TearDown();
    }

    void openPanel()
    {
        m_page.reset(m_headless->canvas()->newChild<gweni::controls::Base>());
        m_panel=std::make_unique<ConfigPanel>(m_page.get(), m_data);
        m_panel->load();
    }

    const std::vector<std::string> m_paths={
        "/api/runtime-options", "/api/server/config", "/api/hardware",
        "/api/server/startup-options?accelerator=vulkan", "/api/server/startup-options?accelerator=cuda"};
    std::unique_ptr<gweni::controls::Base> m_page;
    std::unique_ptr<ConfigPanel> m_panel;
};

TEST_F(ConfigInitializationTest, ConfigFailureRetriesOnlyConfig)
{
    m_data.setFailure("/api/server/config", 503, "restarting");
    openPanel();
    EXPECT_FALSE(m_panel->loaded());
    EXPECT_TRUE(m_panel->addButton()->isDisabled());
    m_panel->load();
    for(const std::string &path:m_paths)
        EXPECT_EQ(m_data.count(path), path=="/api/server/config"?2u:1u)<<path;

    m_data.setJson("/api/server/config", loadFixture("serverConfig.json"));
    m_panel->load();
    EXPECT_TRUE(m_panel->loaded());
    EXPECT_FALSE(m_panel->addButton()->isDisabled());
    m_panel->load();
    for(const std::string &path:m_paths)
        EXPECT_EQ(m_data.count(path), path=="/api/server/config"?3u:1u)<<path;
}

class ConfigAuxiliaryTest: public ConfigInitializationTest, public ::testing::WithParamInterface<std::string>
{
};

TEST_P(ConfigAuxiliaryTest, RetriesOnlyTheFailedAuxiliaryAndPreservesEdits)
{
    const std::string path=GetParam();
    m_data.setFailure(path, 503, "try again");
    openPanel();
    EXPECT_FALSE(m_panel->loaded());
    EXPECT_FALSE(m_panel->addButton()->isDisabled());
    ASSERT_EQ(m_panel->models().size(), 2u);

    m_data.setJson("/api/models/config", nlohmann::json::object(), "PUT");
    m_data.setJson("/api/server/config", nlohmann::json::object(), "PUT");
    m_data.setJson("/api/models/gpt-oss-120b/load", nlohmann::json::object(), "POST");
    m_panel->saveAndLoad(0);
    const std::string status=m_panel->entries()[0].status->getText();
    ASSERT_EQ(status, "Model loaded successfully.");
    m_panel->setContextSize(0, 8192);
    m_panel->setDevice(0, 1, true);
    m_panel->setApiFormat(0, "chatml");
    m_panel->setLocked(0, true);
    m_panel->addLoraAdapter(0);
    m_panel->setLoraField(0, m_panel->models()[0].loraAdapters.size()-1, "filename", "edited.gguf");
    m_panel->addModel();
    const nlohmann::json edited=m_panel->configBody();
    const nlohmann::json adapters=m_panel->models()[0].loraAdapters;
    const uint64_t id=m_panel->models()[0].id;

    m_data.hold(true);
    m_panel->load();
    ASSERT_EQ(m_data.heldCount(), 1u);
    m_panel->load();
    EXPECT_EQ(m_data.count(path), 2u);
    m_data.answerHeld(0);
    EXPECT_FALSE(m_panel->loaded());
    EXPECT_EQ(m_panel->configBody(), edited);

    const std::string fixture=path=="/api/hardware"?"hardware.json":
        path=="/api/runtime-options"?"runtimeOptions.json":
        path.find("vulkan")!=std::string::npos?"startupOptionsVulkan.json":"startupOptionsCuda.json";
    m_data.setJson(path, loadFixture(fixture));
    m_panel->load();
    ASSERT_EQ(m_data.heldCount(), 1u);
    m_panel->load();
    EXPECT_EQ(m_data.count(path), 3u);
    m_data.answerHeld(0);
    EXPECT_TRUE(m_panel->loaded());
    EXPECT_EQ(m_panel->configBody(), edited);
    EXPECT_EQ(m_panel->models()[0].loraAdapters, adapters);
    EXPECT_TRUE(m_panel->models()[0].loraEdited);
    EXPECT_EQ(m_panel->models()[0].id, id);
    EXPECT_EQ(m_panel->entries()[0].status->getText(), status);
    EXPECT_FALSE(m_panel->entries()[0].save->isDisabled());

    gweni::controls::HorizontalSlider *slider=m_panel->entries()[0].context;
    m_panel->load();
    m_panel->load();
    EXPECT_EQ(m_panel->entries()[0].context, slider);
    EXPECT_EQ(m_data.heldCount(), 0u);
    for(const std::string &requested:m_paths)
        EXPECT_EQ(m_data.count(requested), requested==path?3u:1u)<<requested;
}

INSTANTIATE_TEST_SUITE_P(EachAuxiliary, ConfigAuxiliaryTest, ::testing::Values(
    "/api/hardware", "/api/server/startup-options?accelerator=vulkan",
    "/api/server/startup-options?accelerator=cuda", "/api/runtime-options"),
    ([](const ::testing::TestParamInfo<std::string> &info)
    {
        return std::vector<std::string>{"Hardware", "Vulkan", "Cuda", "Catalog"}[info.index];
    }));

TEST_F(ConfigInitializationTest, HeldRequestsCompleteIndependentlyWithVulkanPrecedence)
{
    nlohmann::json vulkan=loadFixture("startupOptionsVulkan.json");
    nlohmann::json cuda=loadFixture("startupOptionsCuda.json");
    vulkan["options"][0]["api_format"]="vulkan-wins";
    cuda["options"].push_back(vulkan["options"][0]);
    cuda["options"].back()["api_format"]="cuda-loses";
    m_data.setJson(m_paths[3], vulkan);
    m_data.setJson(m_paths[4], cuda);
    m_data.hold(true);
    openPanel();
    ASSERT_EQ(m_data.heldCount(), 5u);
    EXPECT_TRUE(m_panel->addButton()->isDisabled());
    m_panel->load();
    EXPECT_EQ(m_data.heldCount(), 5u);
    m_data.answerHeld(1); // config before catalog, hardware or options
    EXPECT_FALSE(m_panel->addButton()->isDisabled());
    m_panel->setContextSize(0, 8192);
    m_data.answerHeld(0); // catalog
    EXPECT_FALSE(m_panel->loaded());
    m_panel->load();
    EXPECT_EQ(m_data.heldCount(), 3u);
    m_data.answerHeld(2); // CUDA first
    EXPECT_FALSE(m_panel->loaded());
    m_data.answerHeld(1); // then Vulkan
    EXPECT_FALSE(m_panel->loaded());
    ASSERT_FALSE(m_panel->options().empty());
    EXPECT_EQ(m_panel->options()[0]["api_format"], "vulkan-wins");
    m_panel->load();
    EXPECT_EQ(m_data.heldCount(), 1u);
    m_data.answerHeld(0); // hardware last
    EXPECT_TRUE(m_panel->loaded());
    EXPECT_EQ(m_panel->models()[0].contextSize, 8192);
    m_panel->load();
    EXPECT_EQ(m_data.heldCount(), 0u);
    for(const std::string &path:m_paths)
        EXPECT_EQ(m_data.count(path), 1u)<<path;
}

TEST_F(ConfigInitializationTest, MutationDuringInitialHardwareWaitCoalescesAndDiscardsTheOldReply)
{
    m_data.setJson("/api/hardware/vram-override", nlohmann::json::object(), "POST");
    m_data.hold(true);
    openPanel();
    m_data.answerHeld(0); // catalog
    m_data.answerHeld(0); // config
    m_data.answerHeld(1); // Vulkan
    m_data.answerHeld(1); // CUDA; only the original hardware reply remains
    m_panel->setContextSize(0, 4096);
    const nlohmann::json edited=m_panel->configBody();
    m_panel->vram().set(0, "65536");
    nlohmann::json hardware=loadFixture("hardware.json");
    hardware["gpus"][0]["vram_total_mb"]=65536;
    hardware["gpus"][0]["vram_overridden"]=true;
    m_data.setJson("/api/hardware", hardware);
    m_data.answerHeld(1); // successful mutation while the old hardware waits
    EXPECT_EQ(m_data.count("/api/hardware"), 1u);
    EXPECT_EQ(m_data.heldCount(), 1u);
    m_panel->load();
    EXPECT_EQ(m_data.count("/api/hardware"), 1u);
    m_data.answerHeld(0); // obsolete snapshot must not render or complete
    EXPECT_FALSE(m_panel->loaded());
    EXPECT_TRUE(m_panel->gpuRows().empty());
    EXPECT_EQ(m_data.count("/api/hardware"), 2u);
    ASSERT_EQ(m_data.heldCount(), 1u);
    m_panel->load();
    EXPECT_EQ(m_data.count("/api/hardware"), 2u);
    m_data.answerHeld(0);
    EXPECT_TRUE(m_panel->loaded());
    ASSERT_EQ(m_panel->gpuRows().size(), 2u);
    EXPECT_FALSE(m_panel->gpuRows()[0].clearButton->hidden());
    EXPECT_EQ(m_panel->configBody(), edited);
    m_panel->load();
    for(const std::string &path:m_paths)
        EXPECT_EQ(m_data.count(path), path=="/api/hardware"?2u:1u)<<path;
}

TEST(ConfigFit, LikelyAtEightyFivePercentTightAtAllOfTheVram)
{
    const nlohmann::json option={{"base_memory_mb", 65536}, {"base_context_size", 4096}, {"memory_per_1k_context_mb", 128}};
    ContextFit fit=contextFit(option, 122880);
    EXPECT_EQ(fit.likely, 315392);
    EXPECT_EQ(fit.tight, 462848);

    EXPECT_TRUE(fit.known);

    EXPECT_EQ(contextFit(option, 0).tight, 0);
    EXPECT_FALSE(contextFit(option, 0).known);
    EXPECT_FALSE(contextFit({{"base_memory_mb", 1}}, 1000).known);
    // less VRAM than the base: nothing fits, which is known
    EXPECT_EQ(contextFit(option, 32768).tight, 0);
    EXPECT_TRUE(contextFit(option, 32768).known);
}

TEST_F(ConfigTest, LoadsOnceWhenTheTabFirstShows)
{
    start("/dashboard");
    frames(125);
    EXPECT_EQ(m_data.count("/api/server/config"), 0u);

    click(m_app->tabButton(Tab::Config));
    EXPECT_EQ(m_data.count("/api/server/config"), 1u);
    EXPECT_TRUE(config().loaded());
    frames(250);
    EXPECT_EQ(m_data.count("/api/server/config"), 1u);
}

TEST_F(ConfigTest, ShowsTheSavedStartupModels)
{
    start("/dashboard/config");
    ASSERT_EQ(config().models().size(), 2u);
    ASSERT_EQ(config().entries().size(), 2u);

    const ConfigPanel::Entry &first=config().entries()[0];
    EXPECT_EQ(selected(first.model), "gpt-oss-120b||Q4_K_M");
    EXPECT_EQ(first.contextLabel->getText(), "Context Size  32K");
    EXPECT_FLOAT_EQ(first.context->getFloatValue(), 32768.0f);
    ASSERT_EQ(first.devices.size(), 2u);
    EXPECT_TRUE(first.devices[0]->checkBox()->isChecked());
    EXPECT_FALSE(first.devices[1]->checkBox()->isChecked());
    EXPECT_EQ(first.devices[1]->label()->getText(), "GPU1: NVIDIA GeForce RTX 4090 (24.0 GB)");
    EXPECT_TRUE(first.noDevices->hidden());
    EXPECT_EQ(selected(first.apiFormat), "harmony");
    EXPECT_EQ(selected(first.runtimeChoices.at("kv_cache_type_k")), "q8_0");
    EXPECT_EQ(selected(first.runtimeChoices.at("kv_cache_type_v")), "");
    EXPECT_EQ(selected(first.runtimeChoices.at("flash_attn")), "true");
    EXPECT_EQ(selected(first.runtimeChoices.at("vulkan_no_host_visible_vram")), "");

    const ConfigPanel::Entry &second=config().entries()[1];
    EXPECT_EQ(second.contextLabel->getText(), "Context Size  Auto");
    EXPECT_EQ(second.fit->getText(), "Auto: the server picks the largest context that fits the assigned devices' VRAM.");
    EXPECT_FALSE(second.noDevices->hidden());
}

TEST_F(ConfigTest, ModelListMergesTheVulkanAndCudaOptions)
{
    start("/dashboard/config");
    ASSERT_EQ(config().options().size(), 4u);
    EXPECT_EQ(arbiterAI::dashboard::text(config().options()[3], "model"), "llama-3.1-8b");
}

TEST_F(ConfigTest, ContextNoteShowsTheFitOnTheChosenDevices)
{
    start("/dashboard/config");
    gweni::controls::Label *fit=config().entries()[0].fit;
    EXPECT_EQ(fit->getText(), "Fits comfortably up to 128K, tight up to 128K on 120.0 GB of VRAM");
    EXPECT_TRUE(fit->getTextColor()==palette::good);

    // on GPU1 alone (24 GB) the model does not fit at all
    config().setDevice(0, 1, true);
    config().setDevice(0, 0, false);
    EXPECT_EQ(fit->getText(), "Does not fit in 24.0 GB of VRAM");
    EXPECT_TRUE(fit->getTextColor()==palette::bad);
}

class ContextControlTest: public ConfigTest
{
protected:
    void openContext(int maximum, int context=0)
    {
        nlohmann::json saved=loadFixture("serverConfig.json");
        saved["startup_models"].erase(1);
        saved["startup_models"][0]["context_size"]=context;
        m_data.setJson("/api/server/config", saved);
        nlohmann::json options=loadFixture("startupOptionsVulkan.json");
        options["options"][0]["max_context_size"]=maximum;
        m_data.setJson("/api/server/startup-options?accelerator=vulkan", options);
        ok("/api/models/config", "PUT");
        ok("/api/server/config", "PUT");
        ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
        start("/dashboard/config");
    }

    void expectSavedContext(int context)
    {
        click(config().entries()[0].save);
        const nlohmann::json *body=lastBody("PUT", "/api/server/config");
        ASSERT_NE(body, nullptr);
        EXPECT_EQ((*body)["startup_models"][0]["context_size"], context);
    }
};

class SmallContextTest: public ContextControlTest, public ::testing::WithParamInterface<int> {};
class ContextKeyboardTest: public ContextControlTest, public ::testing::WithParamInterface<int> {};

TEST_P(SmallContextTest, SmallContextsOfferOnlyAutoAndTheSupportedMaximum)
{
    const int maximum=GetParam();
    openContext(maximum, maximum);
    const ConfigPanel::Entry &entry=config().entries()[0];
    if(maximum==512)
        shot("small-context");
    EXPECT_TRUE(std::isfinite(entry.context->getFloatValue()));
    EXPECT_EQ(entry.maxContext, maximum);
    EXPECT_EQ(entry.contextLabel->getText(), "Context Size  "+std::to_string(maximum));
    EXPECT_EQ(entry.fit->getText(), "Fits comfortably up to "+std::to_string(maximum)
        +", tight up to "+std::to_string(maximum)+" on 120.0 GB of VRAM");

    // Go through the control's value-change callback, including track positions
    // between endpoints: there are no smaller context presets.
    for(const auto &[fraction, expected]:std::vector<std::pair<float, int>>{
        {0.0f, 0}, {0.25f, 0}, {0.75f, maximum}, {1.0f, maximum}, {0.0f, 0}, {1.0f, maximum}})
    {
        entry.context->setFloatValue(maximum*fraction, true);
        EXPECT_TRUE(std::isfinite(entry.context->getFloatValue()));
        EXPECT_FLOAT_EQ(entry.context->getFloatValue(), static_cast<float>(expected));
        EXPECT_EQ(config().models()[0].contextSize, expected);
    }
    expectSavedContext(maximum);
    entry.context->setFloatValue(0.0f, true);
    EXPECT_EQ(entry.fit->getText(), "Auto: the server picks the largest context that fits the assigned devices' VRAM.");
    expectSavedContext(0);
}

TEST_P(ContextKeyboardTest, ArrowKeysSelectContextsInBothDirectionsAndSaveThem)
{
    const int maximum=GetParam();
    openContext(maximum);
    gweni::controls::HorizontalSlider *slider=config().entries()[0].context;
    slider->focus();
    auto key=[&](const std::string &name, int expected)
    {
        ASSERT_TRUE(m_headless->key(name));
        EXPECT_TRUE(std::isfinite(slider->getFloatValue()));
        EXPECT_FLOAT_EQ(slider->getFloatValue(), static_cast<float>(expected));
        EXPECT_EQ(config().models()[0].contextSize, expected);
    };
    key("left", 0);
    key("down", 0);
    const int step=std::min(1024, maximum);
    key("right", step);
    expectSavedContext(step);
    slider->focus();
    key("left", 0);
    key("up", step);
    if(maximum>1024)
    {
        key("right", 2048);
        key("up", maximum);
    }
    key("right", maximum);
    key("up", maximum);
    expectSavedContext(maximum);
    slider->focus();
    key("down", maximum>1024?2048:0);
    if(maximum>1024)
    {
        key("left", 1024);
        key("down", 0);
    }
    key("left", 0);
    expectSavedContext(0);
}

INSTANTIATE_TEST_SUITE_P(SmallMaxima, SmallContextTest, ::testing::Values(1, 511, 512, 1023));
// The same keyboard path also covers ordinary 1K steps and a partial final step.
INSTANTIATE_TEST_SUITE_P(AllMaxima, ContextKeyboardTest, ::testing::Values(1, 511, 512, 1023, 3072, 2560));

TEST_F(ConfigTest, SmallSupportedLimitsStayBelowTheDeviceFitFloor)
{
    start("/dashboard/config");
    nlohmann::json options=loadFixture("startupOptionsVulkan.json");
    options["options"][0]["max_context_size"]=512;
    options["options"][0]["base_context_size"]=0;
    options["options"][0]["base_memory_mb"]=122752;
    options["options"][0]["memory_per_1k_context_mb"]=512;
    // 120 GB supports only 256 tokens; the 1K device-fit floor must not
    // enlarge a model's supported maximum.
    config().updateOptions(options);
    EXPECT_EQ(contextFit(options["options"][0], 122880).tight, 256);
    EXPECT_EQ(config().entries()[0].maxContext, 512);
    EXPECT_FLOAT_EQ(config().entries()[0].context->getMax(), 512.0f);
    EXPECT_TRUE(std::isfinite(config().entries()[0].context->getFloatValue()));
    EXPECT_EQ(config().entries()[0].fit->getText(),
        "Fits comfortably up to 0, tight up to 256 on 120.0 GB of VRAM");
}

TEST_F(ConfigTest, ChoosingAModelTakesItsDefaults)
{
    start("/dashboard/config");
    config().addModel();
    ASSERT_EQ(config().entries().size(), 3u);
    config().entries()[2].model->selectItemByName("llama-3.1-8b||Q4_K_M");
    frames(2);

    ASSERT_EQ(config().models().size(), 3u);
    EXPECT_EQ(config().models()[2].model, "llama-3.1-8b");
    EXPECT_EQ(config().models()[2].variant, "Q4_K_M");
    EXPECT_EQ(config().models()[2].contextSize, 16384);
    EXPECT_EQ(config().models()[2].apiFormat, "");
}

TEST_F(ConfigTest, EditsInTheControlsReachTheSavedBody)
{
    start("/dashboard/config");
    const ConfigPanel::Entry &second=config().entries()[1];
    second.devices[1]->checkBox()->setChecked(true);
    second.runtimeChoices.at("kv_cache_type_v")->selectItemByName("f16");
    second.runtimeChoices.at("vulkan_no_host_visible_vram")->selectItemByName("true");
    second.apiFormat->selectItemByName("harmony");
    second.context->setFloatValue(20480.0f, true);
    frames(2);

    const nlohmann::json body=config().configBody();
    ASSERT_EQ(body["startup_models"].size(), 2u);
    EXPECT_EQ(body["startup_models"][1], nlohmann::json({{"model", "qwen3-8b"}, {"variant", "Q8_0"}, {"context_size", 20480},
        {"runtime_options", {{"kv_cache_type_v", "f16"}, {"vulkan_no_host_visible_vram", true}, {"reasoning_budget", 4096}}},
        {"devices", {1}}, {"api_format", "harmony"}}));
    EXPECT_EQ(body["startup_models"][0]["runtime_options"], nlohmann::json({{"kv_cache_type_k", "q8_0"}, {"flash_attn", true}}));
}

TEST_F(ConfigTest, SaveAndLoadSavesTheConfigThenLoadsTheModel)
{
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT", loadFixture("serverConfig.json"));
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    click(config().entries()[0].save);

    EXPECT_EQ(writes(), std::vector<std::string>({"PUT /api/models/config", "PUT /api/server/config", "POST /api/models/gpt-oss-120b/load"}));
    ASSERT_NE(lastBody("PUT", "/api/models/config"), nullptr);
    ASSERT_NE(lastBody("PUT", "/api/server/config"), nullptr);
    ASSERT_NE(lastBody("POST", "/api/models/gpt-oss-120b/load"), nullptr);
    EXPECT_EQ(*lastBody("PUT", "/api/models/config"), nlohmann::json({{"model", "gpt-oss-120b"}, {"api_format", "harmony"}}));
    EXPECT_EQ((*lastBody("PUT", "/api/server/config"))["startup_models"].size(), 2u);
    EXPECT_EQ(*lastBody("POST", "/api/models/gpt-oss-120b/load"), nlohmann::json({{"variant", "Q4_K_M"}, {"context_size", 32768},
        {"runtime_options", {{"kv_cache_type_k", "q8_0"}, {"flash_attn", true}}}, {"devices", {0}}, {"locked", false}}));
    EXPECT_EQ(config().entries()[0].status->getText(), "Model loaded successfully.");
    EXPECT_TRUE(config().entries()[0].status->getTextColor()==palette::good);
    EXPECT_FALSE(config().entries()[0].save->isDisabled());
    shot("config-saved");
}

// the lock is saved with the startup entry, and given to the load call, which
// may reload a locked model
TEST_F(ConfigTest, TheLockIsSavedAndLoadedWithTheEntry)
{
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT", loadFixture("serverConfig.json"));
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    EXPECT_FALSE(config().entries()[0].locked->checkBox()->isChecked());
    config().entries()[0].locked->checkBox()->setChecked(true);
    click(config().entries()[0].save);

    ASSERT_NE(lastBody("PUT", "/api/server/config"), nullptr);
    const nlohmann::json saved=(*lastBody("PUT", "/api/server/config"))["startup_models"];
    EXPECT_EQ(saved[0]["locked"], true);
    EXPECT_FALSE(saved[1].contains("locked"));
    ASSERT_NE(lastBody("POST", "/api/models/gpt-oss-120b/load"), nullptr);
    EXPECT_EQ((*lastBody("POST", "/api/models/gpt-oss-120b/load"))["locked"], true);
    EXPECT_TRUE(StartupModel::fromJson(saved[0]).locked);
    EXPECT_FALSE(StartupModel::fromJson(saved[1]).locked);
}

TEST_F(ConfigTest, LoraAdaptersShowWithTheirDefaultScales)
{
    start("/dashboard/config");
    const ConfigPanel::Entry &first=config().entries()[0];
    ASSERT_EQ(first.lora.size(), 2u);
    EXPECT_EQ(first.lora[0].name->getText(), "shakespeare");
    EXPECT_EQ(first.lora[0].filename->getText(), "moe_shakespeare15M.gguf");
    EXPECT_EQ(first.lora[0].url->getText(), "https://huggingface.co/ggml-org/stories15M_MOE/resolve/main/moe_shakespeare15M.gguf");
    EXPECT_EQ(first.lora[0].scale->getText(), "1");
    EXPECT_EQ(first.lora[1].name->getText(), "sql-assistant");
    EXPECT_EQ(first.lora[1].url->getText(), "");
    EXPECT_EQ(first.lora[1].scale->getText(), "0.5");

    // a local model without adapters can add one
    const ConfigPanel::Entry &second=config().entries()[1];
    EXPECT_TRUE(second.lora.empty());
    ASSERT_NE(second.addLora, nullptr);
    // below the fold for a click: the button's handler
    config().addLoraAdapter(1);
    ASSERT_EQ(config().entries()[1].lora.size(), 1u);
    EXPECT_EQ(config().entries()[1].lora[0].scale->getText(), "1");
    EXPECT_TRUE(config().models()[1].loraEdited);
}

TEST_F(ConfigTest, EditedLoraAdaptersAreSavedIntoTheModelConfig)
{
    const nlohmann::json modelConfig={{"model", "gpt-oss-120b"}, {"provider", "llama"}, {"ranking", 80},
        {"lora_adapters", loadFixture("startupOptionsVulkan.json")["options"][0]["lora_adapters"]}};
    ok("/api/models/config/gpt-oss-120b", "GET", modelConfig);
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT", loadFixture("serverConfig.json"));
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    ASSERT_EQ(config().entries()[0].lora.size(), 2u);

    config().entries()[0].lora[0].scale->setText("0.25");
    frames(2);
    click(config().entries()[0].lora[1].remove);
    click(config().entries()[0].addLora);
    ASSERT_EQ(config().entries()[0].lora.size(), 2u);
    config().entries()[0].lora[1].filename->setText("new.gguf");
    frames(2);
    click(config().entries()[0].save);

    EXPECT_EQ(writes(), std::vector<std::string>({"PUT /api/models/config", "PUT /api/models/config", "PUT /api/server/config",
        "POST /api/models/gpt-oss-120b/load"}));
    // the whole config, with the edited list
    nlohmann::json expected=modelConfig;
    expected["lora_adapters"]=nlohmann::json::array({modelConfig["lora_adapters"][0],
        {{"name", ""}, {"download", {{"url", ""}, {"filename", "new.gguf"}}}, {"scale", 1.0}}});
    expected["lora_adapters"][0]["scale"]=0.25;
    ASSERT_NE(lastBody("PUT", "/api/models/config"), nullptr);
    EXPECT_EQ(*lastBody("PUT", "/api/models/config"), expected);
    // the adapters are the model's, not the startup entry's
    EXPECT_FALSE((*lastBody("PUT", "/api/server/config"))["startup_models"][0].contains("lora_adapters"));
    EXPECT_EQ(config().entries()[0].status->getText(), "Model loaded successfully.");
}

TEST_F(ConfigTest, RemovingEveryLoraAdapterSavesAnEmptyList)
{
    const nlohmann::json modelConfig={{"model", "gpt-oss-120b"}, {"provider", "llama"}, {"ranking", 80},
        {"lora_adapters", loadFixture("startupOptionsVulkan.json")["options"][0]["lora_adapters"]}};
    ok("/api/models/config/gpt-oss-120b", "GET", modelConfig);
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT", loadFixture("serverConfig.json"));
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    ASSERT_EQ(config().entries()[0].lora.size(), 2u);

    click(config().entries()[0].lora[1].remove);
    click(config().entries()[0].lora[0].remove);
    ASSERT_TRUE(config().entries()[0].lora.empty());
    click(config().entries()[0].save);

    // a config without the field would keep the old adapters
    ASSERT_NE(lastBody("PUT", "/api/models/config"), nullptr);
    nlohmann::json expected=modelConfig;
    expected["lora_adapters"]=nlohmann::json::array();
    EXPECT_EQ(*lastBody("PUT", "/api/models/config"), expected);
    EXPECT_EQ(config().entries()[0].status->getText(), "Model loaded successfully.");
}

TEST_F(ConfigTest, AnInvalidLoraScaleIsNotStoredAndAnAdapterWithoutAFileIsNotSaved)
{
    ok("/api/models/config", "PUT");
    start("/dashboard/config");
    ASSERT_FALSE(config().entries()[0].lora.empty());
    gweni::controls::TextBox *scale=config().entries()[0].lora[0].scale;
    scale->setText("half");
    frames(2);
    EXPECT_TRUE(scale->getTextColor()==palette::bad);
    EXPECT_EQ(config().models()[0].loraAdapters[0]["scale"], 1.0);

    click(config().entries()[0].addLora);
    click(config().entries()[0].save);
    EXPECT_EQ(writes(), std::vector<std::string>({"PUT /api/models/config"}));
    EXPECT_EQ(config().entries()[0].status->getText(), "Failed to save the LoRA adapters: adapter 2 has no file name");
    EXPECT_TRUE(config().entries()[0].status->getTextColor()==palette::bad);
}

TEST_F(ConfigTest, NonFiniteAndOutOfRangeLoraEditsLeaveTheDefaultAndEditStateUnchanged)
{
    nlohmann::json modelConfig={{"model", "gpt-oss-120b"}, {"provider", "llama"},
        {"lora_adapters", loadFixture("startupOptionsVulkan.json")["options"][0]["lora_adapters"]}};
    ok("/api/models/config/gpt-oss-120b", "GET", modelConfig);
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT", loadFixture("serverConfig.json"));
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    gweni::controls::TextBox *scale=config().entries()[0].lora[0].scale;
    const gweni::Color normal=scale->getTextColor();
    scale->setText("1e300");
    frames(2);
    const int top=scale->localPosToCanvas(gweni::Point(0, 0)).y-config().scroll()->localPosToCanvas(gweni::Point(0, 0)).y;
    config().scroll()->setVerticalScrollOffset(top-260);
    frames(4);
    shot("lora-invalid-default");

    const double limit=std::numeric_limits<float>::max();
    std::vector<std::string> invalid={"nan", "inf", "-inf", "1e300", "-1e300"};
    for(double value:{std::nextafter(limit, INFINITY), std::nextafter(-limit, -INFINITY)})
    {
        std::ostringstream text;
        text<<std::setprecision(17)<<value;
        invalid.push_back(text.str());
    }
    for(const std::string &value:invalid)
    {
        SCOPED_TRACE(value);
        scale->setText(value);
        frames(2);
        EXPECT_TRUE(scale->getTextColor()==palette::bad);
        EXPECT_EQ(scale->getToolTipText(), "The scale must be a number");
        EXPECT_EQ(config().models()[0].loraAdapters[0]["scale"], 1.0);
        EXPECT_FALSE(config().models()[0].loraEdited);
    }
    scale->setText("-1.5");
    frames(2);
    EXPECT_TRUE(scale->getTextColor()==normal);
    EXPECT_TRUE(scale->getToolTipText().empty());
    EXPECT_EQ(config().models()[0].loraAdapters[0]["scale"], -1.5);
    EXPECT_TRUE(config().models()[0].loraEdited);
    config().scroll()->setVerticalScrollOffset(0);
    frames(2);
    click(config().entries()[0].save);
    ASSERT_NE(lastBody("PUT", "/api/models/config"), nullptr);
    EXPECT_EQ((*lastBody("PUT", "/api/models/config"))["lora_adapters"][0]["scale"], -1.5);
    EXPECT_EQ(config().entries()[0].status->getText(), "Model loaded successfully.");
}

TEST_F(ConfigTest, NegativeFractionalZeroAndInclusiveFloatBoundsAreSavedAsLoraDefaults)
{
    nlohmann::json modelConfig={{"model", "gpt-oss-120b"}, {"provider", "llama"},
        {"lora_adapters", loadFixture("startupOptionsVulkan.json")["options"][0]["lora_adapters"]}};
    ok("/api/models/config/gpt-oss-120b", "GET", modelConfig);
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT", loadFixture("serverConfig.json"));
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    const double limit=std::numeric_limits<float>::max();
    for(double value:{-1.5, 0.0, 0.25, -limit, limit})
    {
        SCOPED_TRACE(value);
        std::ostringstream text;
        text<<std::setprecision(17)<<value;
        gweni::controls::TextBox *scale=config().entries()[0].lora[0].scale;
        scale->setText(text.str());
        frames(2);
        EXPECT_FALSE(scale->getTextColor()==palette::bad);
        EXPECT_TRUE(scale->getToolTipText().empty());
        EXPECT_EQ(config().models()[0].loraAdapters[0]["scale"], value);
        click(config().entries()[0].save);
        ASSERT_NE(lastBody("PUT", "/api/models/config"), nullptr);
        EXPECT_EQ((*lastBody("PUT", "/api/models/config"))["lora_adapters"][0]["scale"], value);
    }
}

TEST_F(ConfigTest, ReasoningBudgetShowsTheSavedPreset)
{
    start("/dashboard/config");
    EXPECT_EQ(selected(config().entries()[0].runtimeChoices.at("reasoning_budget")), "");
    EXPECT_EQ(selected(config().entries()[1].runtimeChoices.at("reasoning_budget")), "4096");
    EXPECT_EQ(config().entries()[1].runtimeChoices.at("reasoning_budget")->getSelectedItem()->getText(), "4K");
}

TEST_F(ConfigTest, ReasoningBudgetIsSavedAndLoadedAsAnInteger)
{
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT", loadFixture("serverConfig.json"));
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    config().entries()[0].runtimeChoices.at("reasoning_budget")->selectItemByName("0");
    frames(2);
    click(config().entries()[0].save);

    ASSERT_NE(lastBody("PUT", "/api/server/config"), nullptr);
    ASSERT_NE(lastBody("POST", "/api/models/gpt-oss-120b/load"), nullptr);
    const nlohmann::json saved=(*lastBody("PUT", "/api/server/config"))["startup_models"][0]["runtime_options"]["reasoning_budget"];
    const nlohmann::json loaded=(*lastBody("POST", "/api/models/gpt-oss-120b/load"))["runtime_options"]["reasoning_budget"];
    EXPECT_TRUE(saved.is_number_integer())<<saved.dump();
    EXPECT_EQ(saved, 0);
    EXPECT_TRUE(loaded.is_number_integer())<<loaded.dump();
    EXPECT_EQ(loaded, 0);

    config().entries()[0].runtimeChoices.at("reasoning_budget")->selectItemByName("16384");
    frames(2);
    EXPECT_EQ(config().configBody()["startup_models"][0]["runtime_options"]["reasoning_budget"], 16384);
}

/// the label of the row \p control sits in
std::string rowLabel(gweni::controls::Base *control)
{
    for(gweni::controls::Base *child:control->getParent()->getChildren())
    {
        if(gweni::controls::Label *label=gweni::gweni_cast<gweni::controls::Label>(child))
        {
            if(child!=control)
                return label->getText();
        }
    }
    return std::string();
}

/// a non-default value in every catalog row of \p entry, as a user would pick or
/// type it; \return the runtime_options the edits save
nlohmann::json editEveryRuntimeOption(ConfigPanel &panel, size_t index)
{
    const ConfigPanel::Entry &entry=panel.entries()[index];
    nlohmann::json expected=nlohmann::json::object();
    for(const nlohmann::json &option:panel.catalog())
    {
        const std::string name=arbiterAI::dashboard::text(option, "name");
        const std::string type=arbiterAI::dashboard::text(option, "type");
        std::string value;
        auto choice=entry.runtimeChoices.find(name);
        if(choice!=entry.runtimeChoices.end())
        {
            // a value, never the default
            if(type=="boolean")
                value="true";
            else if(option.contains("valid_values"))
                value=option["valid_values"].back().get<std::string>();
            else
                value="16384";
            choice->second->selectItemByName(value);
            EXPECT_EQ(selected(choice->second), value)<<name;
        }
        else
        {
            const bool strings=arbiterAI::dashboard::text(option, "items")=="string";
            if(type=="integer")
                value=option.contains("maximum")?option["maximum"].dump():"7";
            else if(type=="number")
                value=option.contains("maximum")?"0.5":"1.25";
            else if(type=="array" && strings)
                value=option.contains("valid_values")?option["valid_values"].back().get<std::string>()+";"
                    +option["valid_values"][1].get<std::string>():"\\n;.";
            else if(type=="array")
                value="3,1";
            else
                value="blk\\.0\\.ffn_up.*=CPU";
            entry.runtimeFields.at(name)->setText(value);
        }
        const std::string group=arbiterAI::dashboard::text(option, "group");
        nlohmann::json &saved=group.empty()?expected:expected[group];
        if(type=="boolean")
            saved[name]=value=="true";
        else if(type=="integer")
            saved[name]=std::stoi(value);
        else if(type=="number")
            saved[name]=std::stod(value);
        else if(type=="array" && arbiterAI::dashboard::text(option, "items")=="string")
            saved[name]=option.contains("valid_values")?nlohmann::json({option["valid_values"].back(), option["valid_values"][1]})
                :nlohmann::json({"\n", "."});
        else if(type=="array")
            saved[name]={3.0, 1.0};
        else
            saved[name]=value;
    }
    return expected;
}

TEST_F(ConfigTest, RuntimeOptionRowsComeFromTheCatalog)
{
    nlohmann::json catalog=loadFixture("runtimeOptions.json");
    // an option the dashboard has never heard of gets a row too
    catalog["runtime_options"].push_back({{"name", "future_option"}, {"label", "Future Option"}, {"type", "integer"},
        {"apply", "load"}, {"description", "An option a later server adds."}, {"default", 2048}, {"minimum", 1}});
    m_data.setJson("/api/runtime-options", catalog);
    start("/dashboard/config");

    ASSERT_EQ(config().catalog().size(), catalog["runtime_options"].size());
    for(const ConfigPanel::Entry &entry:config().entries())
    {
        EXPECT_EQ(entry.runtimeNote, nullptr);
        EXPECT_EQ(entry.runtimeChoices.size()+entry.runtimeFields.size(), catalog["runtime_options"].size());
        for(const nlohmann::json &option:catalog["runtime_options"])
        {
            const std::string name=option["name"];
            const std::string type=option["type"];
            // a list of strings is typed, even with valid values
            const bool listed=option.contains("valid_values") && type=="string";
            const bool choice=type=="boolean" || listed || name=="reasoning_budget";
            gweni::controls::Base *control=choice?static_cast<gweni::controls::Base *>(entry.runtimeChoices.count(name)?entry.runtimeChoices.at(name):nullptr):
                static_cast<gweni::controls::Base *>(entry.runtimeFields.count(name)?entry.runtimeFields.at(name):nullptr);
            ASSERT_NE(control, nullptr)<<name<<(choice?" has no combo":" has no text box");
            EXPECT_EQ(rowLabel(control), option["label"].get<std::string>())<<name;
            if(listed)
            {
                // the default, then every valid value
                gweni::controls::ComboBox *combo=entry.runtimeChoices.at(name);
                for(const nlohmann::json &value:option["valid_values"])
                {
                    combo->selectItemByName(value.get<std::string>(), false);
                    EXPECT_EQ(selected(combo), value.get<std::string>())<<name<<" lacks "<<value;
                }
            }
        }
    }
    EXPECT_EQ(config().entries()[0].runtimeFields.at("future_option")->getText(), "");
    EXPECT_EQ(config().entries()[0].runtimeFields.at("future_option")->getPlaceholder(), "Default (2048)");
    EXPECT_EQ(rowLabel(config().entries()[0].runtimeChoices.at("kv_cache_type_k")), "KV Cache (K)");
}

TEST_F(ConfigTest, RuntimeRowsContainOnlyExplicitOverrides)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["runtime_options"]["sampling"]={{"temperature", 0.8}};
    saved["startup_models"][1]["runtime_options"]=nlohmann::json::object();
    m_data.setJson("/api/server/config", saved);
    nlohmann::json catalog=loadFixture("runtimeOptions.json");
    catalog["runtime_options"].push_back({{"name", "future_option"}, {"label", "Future Option"},
        {"type", "integer"}, {"default", 2048}, {"minimum", 1}, {"apply", "load"}});
    m_data.setJson("/api/runtime-options", catalog);
    nlohmann::json options=loadFixture("startupOptionsVulkan.json");
    options["options"][0]["runtime_options"]={{"kv_cache_type_v", "f16"}, {"sampling", {{"top_p", 0.9}}}};
    m_data.setJson("/api/server/startup-options?accelerator=vulkan", options);
    start("/dashboard/config");

    ASSERT_EQ(config().entries().size(), 2u);
    const ConfigPanel::Entry &populated=config().entries()[0];
    EXPECT_EQ(populated.runtimeChoices.size()+populated.runtimeFields.size(), 3u);
    EXPECT_EQ(populated.runtimeChoices.count("flash_attn"), 1u);
    EXPECT_EQ(populated.runtimeChoices.count("kv_cache_type_k"), 1u);
    EXPECT_EQ(populated.runtimeFields.count("temperature"), 1u);
    EXPECT_EQ(populated.runtimeChoices.count("kv_cache_type_v"), 0u);
    EXPECT_EQ(populated.runtimeFields.count("top_p"), 0u);
    EXPECT_EQ(populated.runtimeFields.count("future_option"), 0u);
    const ConfigPanel::Entry &empty=config().entries()[1];
    EXPECT_TRUE(empty.runtimeChoices.empty());
    EXPECT_TRUE(empty.runtimeFields.empty());
    for(size_t i=0; i<2; ++i)
        EXPECT_EQ(config().configBody()["startup_models"][i]["runtime_options"],
            saved["startup_models"][i]["runtime_options"]);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, EmptyStringEditKeepsOtherExplicitValues)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    const nlohmann::json overrides={
        {"flash_attn", false}, {"n_gpu_layers", 0}, {"reasoning_budget", -1},
        {"kv_cache_type_k", "f16"}, {"chat_template", ""}, {"tensor_split", nlohmann::json::array()},
        {"sampling", {{"temperature", 0.8}, {"samplers", nlohmann::json::array()}}}};
    saved["startup_models"][0]["runtime_options"]=overrides;
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");

    EXPECT_EQ(config().models()[0].runtimeOptions, overrides);
    const ConfigPanel::Entry &entry=config().entries()[0];
    EXPECT_EQ(selected(entry.runtimeChoices.at("flash_attn")), "false");
    EXPECT_EQ(selected(entry.runtimeChoices.at("reasoning_budget")), "-1");
    EXPECT_EQ(selected(entry.runtimeChoices.at("kv_cache_type_k")), "f16");
    EXPECT_EQ(entry.runtimeFields.at("n_gpu_layers")->getText(), "0");
    EXPECT_EQ(entry.runtimeFields.at("temperature")->getText(), "0.8");

    gweni::controls::TextBox *field=entry.runtimeFields.at("chat_template");
    const int top=field->localPosToCanvas(gweni::Point(0, 0)).y
        -config().scroll()->localPosToCanvas(gweni::Point(0, 0)).y;
    config().scroll()->setVerticalScrollOffset(top-60);
    frames(2);
    click(field);
    m_headless->type("draft");
    frames(2);
    ASSERT_EQ(config().models()[0].runtimeOptions.at("chat_template"), "draft");
    ASSERT_TRUE(m_headless->key("ctrl+a"));
    ASSERT_TRUE(m_headless->key("backspace"));
    frames(2);

    EXPECT_EQ(field->getText(), "");
    EXPECT_EQ(config().models()[0].runtimeOptions, overrides);
    EXPECT_EQ(config().configBody()["startup_models"][0]["runtime_options"], overrides);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, InvalidRuntimeEditsPreserveTheCompleteDraft)
{
    start("/dashboard/config");
    const nlohmann::json before=config().configBody();
    gweni::controls::TextBox *topP=config().entries()[0].runtimeFields.at("top_p");
    topP->setText("1.5");
    EXPECT_EQ(config().configBody(), before)<<"invalid nested edits must not create an empty group";
    EXPECT_TRUE(topP->getTextColor()==palette::bad);

    gweni::controls::TextBox *temperature=config().entries()[0].runtimeFields.at("temperature");
    temperature->setText("0.5");
    const nlohmann::json valid=config().configBody();
    for(const std::string &invalid:{"nan", "inf", "1e999", "-0.1", "broken"})
    {
        temperature->setText(invalid);
        EXPECT_EQ(config().configBody(), valid)<<invalid;
        EXPECT_TRUE(temperature->getTextColor()==palette::bad)<<invalid;
    }
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, TypedRuntimeValuesPreservePresenceAndUnsupportedKeys)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    const nlohmann::json unknown={{"future", {{"raw", {false, 0, "", nullptr}}}},
        {"sampling", {{"future_sampler", {" a;\\b\n", ""}}}},
        {"speculative", {{"future_setting", {{"nested", true}}}}}};
    saved["startup_models"][0]["runtime_options"]=unknown;
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    const nlohmann::json other=config().models()[1].toJson();
    gweni::controls::TextBox *retained=config().entries()[0].runtimeFields.at("n_gpu_layers");
    struct Value {
        std::string group;
        std::string key;
        nlohmann::json value;
    };
    const std::vector<Value> values={
        {"", "flash_attn", false}, {"", "n_gpu_layers", 0}, {"", "reasoning_budget", -1},
        {"", "kv_cache_type_k", "f16"}, {"", "chat_template", ""},
        {"", "tensor_split", nlohmann::json::array()},
        {"sampling", "temperature", 0.8}, {"sampling", "samplers", nlohmann::json::array()},
        {"sampling", "dry_sequence_breakers", {" a;b ", "\\n", "", "\n", "a,b"}},
        {"", "tensor_split", {0, 1, 2, 3, 4, 5.25}},
        {"sampling", "samplers", {"temperature", "top_k", "temperature"}},
        {"", "chat_template", "  {{ message }}\n; , \\n\n"}, {"", "chat_template", ""},
        {"", "reasoning_budget", 12345}};
    nlohmann::json expected=unknown;
    for(const Value &value:values)
    {
        SCOPED_TRACE(value.group+"."+value.key+"="+value.value.dump());
        EXPECT_EQ(config().setRuntimeValue(0, value.group, value.key, value.value), "");
        (value.group.empty()?expected:expected[value.group])[value.key]=value.value;
        EXPECT_EQ(config().models()[0].runtimeOptions, expected);
        EXPECT_EQ(config().configBody()["startup_models"][0]["runtime_options"], expected);
    }
    EXPECT_EQ(config().models()[1].toJson(), other);
    EXPECT_EQ(config().entries()[0].runtimeFields.at("n_gpu_layers"), retained);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, TypedRuntimeValidationRejectsCompleteValuesAtomically)
{
    nlohmann::json catalog=loadFixture("runtimeOptions.json");
    catalog["runtime_options"].push_back({{"name", "future_weights"}, {"group", "sampling"},
        {"label", "Future weights"}, {"type", "array"}, {"items", "integer"},
        {"minimum", 0}, {"maximum", 5}, {"valid_values", {0, 2, 5}}, {"default", nullptr}});
    m_data.setJson("/api/runtime-options", catalog);
    start("/dashboard/config");
    const nlohmann::json before=config().configBody();
    const double nan=std::numeric_limits<double>::quiet_NaN();
    const double inf=std::numeric_limits<double>::infinity();
    struct Invalid {
        std::string group;
        std::string key;
        nlohmann::json value;
        std::string error;
    };
    const std::vector<Invalid> invalid={
        {"", "flash_attn", 0, "true or false"}, {"", "flash_attn", "false", "true or false"},
        {"", "flash_attn", nullptr, "true or false"},
        {"", "n_gpu_layers", 1.5, "a whole number"}, {"", "n_gpu_layers", "2", "a whole number"},
        {"", "n_gpu_layers", std::numeric_limits<uint64_t>::max(), "at most"},
        {"", "reasoning_budget", -2, "at least"}, {"", "n_threads", 513, "at most"},
        {"sampling", "top_p", -0.1, "at least"}, {"sampling", "top_p", 1.1, "at most"},
        {"sampling", "temperature", nan, "a finite number"},
        {"sampling", "temperature", inf, "a finite number"},
        {"sampling", "temperature", -inf, "a finite number"},
        {"sampling", "temperature", "0.8", "a number"},
        {"", "chat_template", false, "text"}, {"", "kv_cache_type_k", "bogus", "one of"},
        {"", "tensor_split", 2, "a list"}, {"", "tensor_split", {0, "2"}, "item 2"},
        {"", "tensor_split", {0, -1}, "item 2"}, {"", "tensor_split", {0, nan}, "item 2"},
        {"sampling", "samplers", {"top_k", "bogus"}, "item 2"},
        {"sampling", "dry_sequence_breakers", {"", 1}, "item 2"},
        {"sampling", "future_weights", {0, 2, 6}, "at most"},
        {"sampling", "future_weights", {0, 2.5}, "a whole number"},
        {"sampling", "future_weights", {0, 3}, "one of"},
        {"sampling", "unregistered", true, "not in"}};
    for(const Invalid &value:invalid)
    {
        SCOPED_TRACE(value.group+"."+value.key+"="+value.value.dump());
        const std::string error=config().setRuntimeValue(0, value.group, value.key, value.value);
        EXPECT_NE(error.find(value.error), std::string::npos)<<error;
        EXPECT_EQ(config().configBody(), before);
    }
    EXPECT_EQ(config().setRuntimeValue(99, "", "flash_attn", false), "no such entry");
    EXPECT_EQ(config().configBody(), before);
    EXPECT_EQ(config().setRuntimeValue(0, "sampling", "future_weights", {0, 2, 5}), "");
    EXPECT_EQ(config().models()[0].runtimeOptions.at("sampling").at("future_weights"), nlohmann::json({0, 2, 5}));
    EXPECT_EQ(config().setRuntimeValue(0, "sampling", "future_weights", nlohmann::json::array()), "");
    EXPECT_EQ(config().models()[0].runtimeOptions.at("sampling").at("future_weights"), nlohmann::json::array());
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, RuntimeRemovalUsesQualifiedIdentityWithoutCatalog)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    nlohmann::json expected={{"same", "root"}, {"sampling", {{"same", "nested"}, {"sibling", {"", "x"}}}},
        {"speculative", {{"same", {{"raw", nullptr}}}}}, {"unknown_group", {{"only", {1, false}}}},
        {"empty_group", nlohmann::json::object()}};
    saved["startup_models"][0]["runtime_options"]=expected;
    m_data.setJson("/api/server/config", saved);
    m_data.setFailure("/api/runtime-options", 503, "offline");
    start("/dashboard/config");
    const nlohmann::json other=config().models()[1].toJson();
    config().removeRuntimeOption(0, "sampling", "same");
    expected["sampling"].erase("same");
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    config().removeRuntimeOption(0, "speculative", "same");
    expected.erase("speculative");
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    config().removeRuntimeOption(0, "", "same");
    expected.erase("same");
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    config().removeRuntimeOption(0, "sampling", "sibling");
    expected.erase("sampling");
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    config().removeRuntimeOption(0, "unknown_group", "only");
    expected.erase("unknown_group");
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    config().removeRuntimeOption(0, "absent", "same");
    config().removeRuntimeOption(0, "empty_group", "absent");
    config().removeRuntimeOption(0, "", "absent");
    config().removeRuntimeOption(99, "", "same");
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    config().removeRuntimeOption(0, "", "empty_group");
    EXPECT_EQ(config().models()[0].runtimeOptions, nlohmann::json::object());
    EXPECT_EQ(config().models()[1].toJson(), other);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, RuntimeCatalogIdentityUsesGroupAndKey)
{
    nlohmann::json catalog=loadFixture("runtimeOptions.json");
    for(const std::string &group:{"", "sampling", "speculative"})
    {
        catalog["runtime_options"].push_back({{"name", "shared_key"}, {"group", group},
            {"label", "Same label"}, {"type", "string"}, {"default", nullptr},
            {"valid_values", group.empty()?nlohmann::json({"root"}):
                group=="sampling"?nlohmann::json({"sampler", "qualified"}):nlohmann::json({"draft"})}});
    }
    m_data.setJson("/api/runtime-options", catalog);
    start("/dashboard/config");
    ASSERT_EQ(config().setRuntimeValue(0, "", "shared_key", "root"), "");
    ASSERT_EQ(config().setRuntimeValue(0, "sampling", "shared_key", "sampler"), "");
    ASSERT_EQ(config().setRuntimeValue(0, "speculative", "shared_key", "draft"), "");
    const nlohmann::json before=config().configBody();
    EXPECT_FALSE(config().setRuntimeOption(0, "shared_key", "ambiguous").empty());
    EXPECT_EQ(config().configBody(), before);
    EXPECT_EQ(config().setRuntimeOption(0, "sampling.shared_key", "qualified"), "");
    const nlohmann::json &options=config().models()[0].runtimeOptions;
    EXPECT_EQ(options.at("shared_key"), "root");
    EXPECT_EQ(options.at("sampling").at("shared_key"), "qualified");
    EXPECT_EQ(options.at("speculative").at("shared_key"), "draft");
    EXPECT_FALSE(config().setRuntimeValue(0, "unknown", "shared_key", "x").empty());
    EXPECT_EQ(config().setRuntimeValue(0, "", "chat_template", std::string("a\0b", 3)), "");
    EXPECT_EQ(config().models()[0].runtimeOptions.at("chat_template"), std::string("a\0b", 3));
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["runtime_options"]["sampling"]="unsupported saved group";
    config().updateConfig(saved);
    const nlohmann::json collision=config().configBody();
    EXPECT_EQ(config().setRuntimeValue(0, "sampling", "temperature", 0.5), "sampling must be an object");
    EXPECT_EQ(config().configBody(), collision);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, EveryCatalogOptionEditReachesBothSavePaths)
{
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT", loadFixture("serverConfig.json"));
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    ASSERT_FALSE(config().catalog().empty());

    const nlohmann::json expected=editEveryRuntimeOption(config(), 0);
    ASSERT_EQ(expected.size()-2+expected.value("sampling", nlohmann::json::object()).size()
        +expected.value("speculative", nlohmann::json::object()).size(), config().catalog().size());
    frames(2);
    click(config().entries()[0].save);

    ASSERT_NE(lastBody("PUT", "/api/server/config"), nullptr);
    ASSERT_NE(lastBody("POST", "/api/models/gpt-oss-120b/load"), nullptr);
    EXPECT_EQ((*lastBody("PUT", "/api/server/config"))["startup_models"][0]["runtime_options"], expected);
    EXPECT_EQ((*lastBody("POST", "/api/models/gpt-oss-120b/load"))["runtime_options"], expected);
}

TEST_F(ConfigTest, SamplingOptionsAreSavedInTheSamplingObject)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][1]["runtime_options"]["sampling"]={{"temperature", 0.6}, {"dry_sequence_breakers", {"\n", ":"}}};
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    const ConfigPanel::Entry &entry=config().entries()[1];
    EXPECT_EQ(entry.runtimeFields.at("temperature")->getText(), "0.6");
    EXPECT_EQ(entry.runtimeFields.at("dry_sequence_breakers")->getText(), "\\n;:");
    EXPECT_EQ(entry.runtimeFields.at("samplers")->getPlaceholder(),
        "Default (penalties;dry;top_n_sigma;top_k;typ_p;top_p;min_p;xtc;temperature)");
    auto options=[this]() { return config().configBody()["startup_models"][1]["runtime_options"]; };

    gweni::controls::TextBox *samplers=entry.runtimeFields.at("samplers");
    samplers->setText("top_k;temperature");
    EXPECT_EQ(options()["sampling"]["samplers"], nlohmann::json({"top_k", "temperature"}));
    EXPECT_FALSE(options().contains("samplers"));
    samplers->setText("top_k;bogus");
    EXPECT_EQ(options()["sampling"]["samplers"], nlohmann::json({"top_k", "temperature"}));
    EXPECT_TRUE(samplers->getTextColor()==palette::bad);

    gweni::controls::TextBox *topP=entry.runtimeFields.at("top_p");
    topP->setText("1.5");
    EXPECT_FALSE(options()["sampling"].contains("top_p"));
    EXPECT_EQ(topP->getToolTipText(), "Top-P must be at most 1");
    topP->setText("0.9");
    EXPECT_EQ(options()["sampling"]["top_p"], 0.9);

    entry.runtimeFields.at("temperature")->setText("");
    entry.runtimeFields.at("dry_sequence_breakers")->setText("");
    samplers->setText("");
    topP->setText("");
    EXPECT_FALSE(options().contains("sampling"));
}

TEST_F(ConfigTest, AnInvalidNumberIsNotSavedAndShowsWhy)
{
    start("/dashboard/config");
    gweni::controls::TextBox *layers=config().entries()[0].runtimeFields.at("n_gpu_layers");
    const gweni::Color normal=layers->getTextColor();
    auto saved=[this]() { return config().configBody()["startup_models"][0]["runtime_options"]; };

    layers->setText("abc");
    EXPECT_FALSE(saved().contains("n_gpu_layers"));
    EXPECT_TRUE(layers->getTextColor()==palette::bad);
    EXPECT_EQ(layers->getToolTipText(), "GPU Layers must be a whole number");

    layers->setText("-1");
    EXPECT_FALSE(saved().contains("n_gpu_layers"));
    EXPECT_EQ(layers->getToolTipText(), "GPU Layers must be at least 0");

    layers->setText("12");
    EXPECT_EQ(saved()["n_gpu_layers"], 12);
    EXPECT_TRUE(layers->getTextColor()==normal);

    layers->setText("");
    EXPECT_FALSE(saved().contains("n_gpu_layers"));
}

TEST_F(ConfigTest, ATensorSplitIsSavedAsAListOfNumbers)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][1]["runtime_options"]["tensor_split"]={0.75, 0.25};
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    gweni::controls::TextBox *split=config().entries()[1].runtimeFields.at("tensor_split");
    EXPECT_EQ(split->getText(), "0.75,0.25");
    auto options=[this]() { return config().configBody()["startup_models"][1]["runtime_options"]; };

    split->setText("3/1, 2");
    EXPECT_EQ(options()["tensor_split"], nlohmann::json({3.0, 1.0, 2.0}));

    split->setText("3,x");
    EXPECT_EQ(options()["tensor_split"], nlohmann::json({3.0, 1.0, 2.0}));
    EXPECT_EQ(split->getToolTipText(), "Tensor Split must be numbers separated by commas");
    split->setText("1,-1");
    EXPECT_EQ(split->getToolTipText(), "Tensor Split must be numbers of at least 0");
}

TEST_F(ConfigTest, AMissingCatalogSaysSoAndIsAskedAgain)
{
    m_data.setFailure("/api/runtime-options", 500, "boom");
    start("/dashboard/config");
    EXPECT_FALSE(config().loaded());
    ASSERT_NE(config().entries()[0].runtimeNote, nullptr);
    EXPECT_EQ(config().entries()[0].runtimeNote->getText().rfind("The runtime options are unavailable: ", 0), 0u)
        <<config().entries()[0].runtimeNote->getText();
    EXPECT_TRUE(config().entries()[0].runtimeChoices.empty());

    // an edit made meanwhile is not lost when the catalog comes
    config().setContextSize(0, 8192);
    m_data.setJson("/api/runtime-options", loadFixture("runtimeOptions.json"));
    frames(125);
    EXPECT_TRUE(config().loaded());
    EXPECT_EQ(m_data.count("/api/server/config"), 1u);
    EXPECT_EQ(config().models()[0].contextSize, 8192);
    EXPECT_EQ(config().entries()[0].runtimeNote, nullptr);
    EXPECT_EQ(selected(config().entries()[0].runtimeChoices.at("kv_cache_type_k")), "q8_0");
}

TEST_F(ConfigTest, MalformedCatalogSuccessRendersImmediatelyAndRecoversWithoutLosingEdits)
{
    m_data.setJson("/api/runtime-options", nlohmann::json::object());
    start("/dashboard/config");
    frames(4);
    shot("catalog-malformed");
    ASSERT_NE(config().entries()[0].runtimeNote, nullptr);
    EXPECT_EQ(config().entries()[0].runtimeNote->getText(),
        "The runtime options are unavailable: the reply has no runtime_options list");
    EXPECT_FALSE(config().loaded());
    EXPECT_EQ(m_data.count("/api/runtime-options"), 1u);

    config().setContextSize(0, 8192);
    config().setLocked(0, true);
    const nlohmann::json edited=config().configBody();
    const std::vector<std::pair<nlohmann::json, std::string>> malformed={
        {nlohmann::json::array(), "the reply is not an object"},
        {nullptr, "the reply is not an object"},
        {{{"runtime_options", 5}}, "runtime_options is not a list"},
        {{{"runtime_options", nlohmann::json::object()}}, "runtime_options is not a list"}
    };
    size_t requests=1;
    for(const auto &reply:malformed)
    {
        SCOPED_TRACE(reply.first.dump());
        m_data.setJson("/api/runtime-options", reply.first);
        m_data.hold(true);
        config().load();
        EXPECT_EQ(m_data.heldCount(), 1u);
        EXPECT_EQ(m_data.count("/api/runtime-options"), ++requests);
        config().load();
        EXPECT_EQ(m_data.count("/api/runtime-options"), requests);
        m_data.answerHeld(0);
        m_data.hold(false);
        ASSERT_NE(config().entries()[0].runtimeNote, nullptr);
        EXPECT_EQ(config().entries()[0].runtimeNote->getText(), "The runtime options are unavailable: "+reply.second);
        EXPECT_FALSE(config().loaded());
        EXPECT_EQ(config().configBody(), edited);
        EXPECT_EQ(m_data.count("/api/server/config"), 1u);
    }

    m_data.setJson("/api/runtime-options", loadFixture("runtimeOptions.json"));
    frames(125);
    EXPECT_TRUE(config().loaded());
    EXPECT_EQ(m_data.count("/api/runtime-options"), requests+1);
    EXPECT_EQ(m_data.count("/api/server/config"), 1u);
    EXPECT_EQ(config().configBody(), edited);
    EXPECT_EQ(config().entries()[0].runtimeNote, nullptr);
    EXPECT_EQ(selected(config().entries()[0].runtimeChoices.at("kv_cache_type_k")), "q8_0");
    frames(125);
    EXPECT_EQ(m_data.count("/api/runtime-options"), requests+1);
}

TEST_F(ConfigTest, EmptyAndNamelessCatalogsCompleteWithoutRetries)
{
    m_data.setJson("/api/runtime-options", {{"runtime_options", nlohmann::json::array()}});
    start("/dashboard/config");
    frames(4);
    shot("catalog-empty");
    for(const nlohmann::json &options:{nlohmann::json::array(),
        nlohmann::json::array({nullptr, 5, "nameless", nlohmann::json::object(),
            {{"name", ""}}, {{"name", 5}}})})
    {
        config().updateCatalog({{"runtime_options", options}});
        EXPECT_TRUE(config().loaded());
        EXPECT_TRUE(config().catalog().empty());
        for(const ConfigPanel::Entry &entry:config().entries())
        {
            ASSERT_NE(entry.runtimeNote, nullptr);
            EXPECT_EQ(entry.runtimeNote->getText(), "The server lists no runtime options.");
            EXPECT_TRUE(entry.runtimeChoices.empty());
            EXPECT_TRUE(entry.runtimeFields.empty());
        }
        frames(125);
        config().load();
        EXPECT_EQ(m_data.count("/api/runtime-options"), 1u);
        EXPECT_EQ(m_data.count("/api/server/config"), 1u);
    }
}

TEST_F(ConfigTest, OnlyAnUnfinishedCatalogRequestSaysLoading)
{
    start("/dashboard");
    m_data.hold(true);
    click(m_app->tabButton(Tab::Config));
    // The catalog request is first. Finish only the server config request.
    ASSERT_GE(m_data.heldCount(), 2u);
    m_data.answerHeld(1);
    ASSERT_FALSE(config().entries().empty());
    ASSERT_NE(config().entries()[0].runtimeNote, nullptr);
    EXPECT_EQ(config().entries()[0].runtimeNote->getText(), "Loading the runtime options...");
    EXPECT_FALSE(config().loaded());
    frames(125);
    EXPECT_EQ(m_data.count("/api/runtime-options"), 1u);
    m_data.answerHeld(0);
    EXPECT_FALSE(config().loaded());
    // Completion also waits for hardware and both accelerator options.
    m_data.answerHeld(0);
    m_data.answerHeld(0);
    m_data.answerHeld(0);
    EXPECT_TRUE(config().loaded());
    EXPECT_EQ(config().entries()[0].runtimeNote, nullptr);
}

TEST_F(ConfigTest, RuntimeOptionsShot)
{
    start("/dashboard/config");
    frames(2);
    gweni::controls::Base *anchor=config().entries()[0].runtimeChoices.at("flash_attn")->getParent();
    const int top=anchor->localPosToCanvas(gweni::Point(0, 0)).y-config().scroll()->localPosToCanvas(gweni::Point(0, 0)).y;
    config().scroll()->setVerticalScrollOffset(top-60);
    frames(4);
    shot("runtime-options");
}

// the rows after the sampling group's last
TEST_F(ConfigTest, RuntimeOptionsAfterSamplingShot)
{
    start("/dashboard/config");
    frames(2);
    gweni::controls::Base *anchor=config().entries()[0].runtimeFields.at("samplers")->getParent();
    const int top=anchor->localPosToCanvas(gweni::Point(0, 0)).y-config().scroll()->localPosToCanvas(gweni::Point(0, 0)).y;
    config().scroll()->setVerticalScrollOffset(top-60);
    frames(4);
    shot("runtime-options-after-sampling");
}

TEST_F(ConfigTest, DefaultReasoningBudgetRemovesTheKey)
{
    start("/dashboard/config");
    config().entries()[1].runtimeChoices.at("reasoning_budget")->selectItemByName("");
    frames(2);

    const nlohmann::json options=config().configBody()["startup_models"][1]["runtime_options"];
    EXPECT_FALSE(options.contains("reasoning_budget"))<<options.dump();
}

TEST_F(ConfigTest, ANonPresetReasoningBudgetShowsAsItselfAndIsKept)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][1]["runtime_options"]["reasoning_budget"]=2000;
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");

    gweni::controls::ComboBox *budget=config().entries()[1].runtimeChoices.at("reasoning_budget");
    EXPECT_EQ(selected(budget), "2000");
    EXPECT_EQ(budget->getSelectedItem()->getText(), "2000 tokens");
    // an unrelated edit on the same entry keeps it
    config().entries()[1].runtimeChoices.at("kv_cache_type_v")->selectItemByName("f16");
    frames(2);
    EXPECT_EQ(config().configBody()["startup_models"][1]["runtime_options"]["reasoning_budget"], 2000);
}

TEST_F(ConfigTest, ADownloadingModelSaysItWillLoadWhenReady)
{
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT");
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "downloading"}});
    start("/dashboard/config");
    config().saveAndLoad(0);
    EXPECT_EQ(config().entries()[0].status->getText(), "Model is downloading. It will load automatically when ready.");
}

TEST_F(ConfigTest, AFailedSaveShowsInPlaceAndLoadsNothing)
{
    ok("/api/models/config", "PUT");
    m_data.setFailure("/api/server/config", 500, "disk full", "PUT");
    start("/dashboard/config");
    config().saveAndLoad(0);
    EXPECT_EQ(config().entries()[0].status->getText(), "Failed to save config: disk full");
    EXPECT_TRUE(config().entries()[0].status->getTextColor()==palette::bad);
    EXPECT_EQ(m_data.count("/api/models/gpt-oss-120b/load", "POST"), 0u);
}

TEST_F(ConfigTest, AFailedLoadShowsTheServersReason)
{
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT");
    m_data.setFailure("/api/models/gpt-oss-120b/load", 409, "not enough VRAM", "POST");
    start("/dashboard/config");
    config().saveAndLoad(0);
    EXPECT_EQ(config().entries()[0].status->getText(), "not enough VRAM");
    EXPECT_TRUE(config().entries()[0].status->getTextColor()==palette::bad);
}

TEST_F(ConfigTest, SavingAnEntryWithoutAModelAsksForOne)
{
    start("/dashboard/config");
    config().addModel();
    config().saveAndLoad(2);
    EXPECT_EQ(config().entries()[2].status->getText(), "Select a model first.");
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, RemoveUnloadsTheModelAndSavesWithoutIt)
{
    ok("/api/models/gpt-oss-120b/unload", "POST");
    ok("/api/server/config", "PUT");
    start("/dashboard/config");
    click(config().entries()[0].remove);

    ASSERT_EQ(config().models().size(), 1u);
    EXPECT_EQ(config().models()[0].model, "qwen3-8b");
    EXPECT_EQ(writes(), std::vector<std::string>({"POST /api/models/gpt-oss-120b/unload", "PUT /api/server/config"}));
    const nlohmann::json *body=lastBody("PUT", "/api/server/config");
    ASSERT_NE(body, nullptr);
    ASSERT_EQ((*body)["startup_models"].size(), 1u);
    EXPECT_EQ((*body)["startup_models"][0]["model"], "qwen3-8b");
}

TEST_F(ConfigTest, AnUnreachableServerShowsAMessageAndIsAskedAgain)
{
    m_data.setFailure("/api/server/config", 0, "");
    start("/dashboard/config");
    EXPECT_FALSE(config().loaded());
    EXPECT_EQ(config().message(), "Failed to load the server configuration: the server cannot be reached");

    m_data.setJson("/api/server/config", loadFixture("serverConfig.json"));
    frames(125);
    EXPECT_TRUE(config().loaded());
    EXPECT_EQ(config().message(), "");
    EXPECT_EQ(config().models().size(), 2u);
}

TEST_F(ConfigTest, VramOverridesForEachGpu)
{
    ok("/api/hardware/vram-override", "POST");
    start("/dashboard/config");
    const auto &rows=config().gpuRows();
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].name->getText(), "AMD Radeon Graphics (RADV GFX1151) (Vulkan)");
    EXPECT_EQ(rows[0].memory->getText(), "VRAM: 120.0 GB total  -  Free: 87.2 GB");
    EXPECT_TRUE(rows[0].clearButton->hidden());
    EXPECT_EQ(rows[1].name->getText(), "NVIDIA GeForce RTX 4090 (CUDA)  [overridden]");
    EXPECT_FALSE(rows[1].clearButton->hidden());

    const size_t hardware=m_data.count("/api/hardware");
    // the VRAM card is below the startup models
    config().scroll()->scrollToBottom();
    frames(2);
    shot("config-vram");
    click(rows[0].overrideButton);
    ASSERT_NE(config().vram().dialog(), nullptr);
    config().vram().dialog()->getField()->setText("65536");
    config().vram().dialog()->close(gweni::dialogs::Result::Ok);
    ASSERT_NE(lastBody("POST", "/api/hardware/vram-override"), nullptr);
    EXPECT_EQ(*lastBody("POST", "/api/hardware/vram-override"), nlohmann::json({{"gpu_index", 0}, {"vram_mb", 65536}}));
    // the GPU list is read again once the server took it
    EXPECT_GT(m_data.count("/api/hardware"), hardware);
}

TEST_F(ConfigTest, EntriesWithoutAModelAreNotSaved)
{
    start("/dashboard/config");
    config().addModel();
    ASSERT_EQ(config().models().size(), 3u);
    const nlohmann::json body=config().configBody();
    ASSERT_EQ(body["startup_models"].size(), 2u);
    EXPECT_EQ(body["startup_models"][1]["model"], "qwen3-8b");
}

TEST_F(ConfigTest, ASavedContextAboveThePlaceholderMaxIsKept)
{
    // the config arrives before the options: until then the slider's max is
    // a placeholder, which must not lower the saved value
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["context_size"]=262144;
    m_data.setJson("/api/server/config", saved);
    nlohmann::json vulkan=loadFixture("startupOptionsVulkan.json");
    vulkan["options"][0]["max_context_size"]=262144;
    m_data.setJson("/api/server/startup-options?accelerator=vulkan", vulkan);
    start("/dashboard/config");

    EXPECT_EQ(config().models()[0].contextSize, 262144);
    EXPECT_EQ(config().configBody()["startup_models"][0]["context_size"], 262144);
    EXPECT_FLOAT_EQ(config().entries()[0].context->getFloatValue(), 262144.0f);
}

TEST_F(ConfigTest, AContextPastWhatTheDevicesHoldIsLowered)
{
    // 120 GB holds 452K of this model, so a saved 512K is lowered, as the old page did
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["context_size"]=524288;
    m_data.setJson("/api/server/config", saved);
    nlohmann::json vulkan=loadFixture("startupOptionsVulkan.json");
    vulkan["options"][0]["max_context_size"]=1048576;
    m_data.setJson("/api/server/startup-options?accelerator=vulkan", vulkan);
    start("/dashboard/config");

    EXPECT_EQ(config().models()[0].contextSize, 462848);
}

TEST_F(ConfigTest, VulkanOptionsWinWhicheverReplyArrivesFirst)
{
    start("/dashboard");
    config().updateOptions(loadFixture("startupOptionsCuda.json"));
    config().updateOptions(loadFixture("startupOptionsVulkan.json"));

    const std::vector<nlohmann::json> &options=config().options();
    ASSERT_EQ(options.size(), 4u);
    // Vulkan's own order, then what only CUDA offers
    EXPECT_EQ(arbiterAI::dashboard::text(options[0], "model"), "gpt-oss-120b");
    EXPECT_EQ(arbiterAI::dashboard::text(options[2], "model"), "qwen3-8b");
    EXPECT_EQ(arbiterAI::dashboard::number(options[2], "base_memory_mb"), 9000);
    EXPECT_EQ(arbiterAI::dashboard::text(options[3], "model"), "llama-3.1-8b");
}

TEST_F(ConfigTest, RepliesThatAreNotObjectsAreIgnored)
{
    start("/dashboard/config");
    EXPECT_NO_THROW(config().updateHardware(nlohmann::json::array()));
    EXPECT_NO_THROW(config().updateOptions(nlohmann::json("busy")));
    EXPECT_NO_THROW(config().updateConfig(nlohmann::json::array()));
    EXPECT_EQ(config().gpuRows().size(), 2u);
    EXPECT_EQ(config().options().size(), 4u);
    EXPECT_EQ(config().models().size(), 2u);
}

TEST_F(ConfigTest, NoSavedApiFormatShowsAndSavesTheOptionsOwn)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["api_format"]="";
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");

    // gpt-oss-120b's option says harmony; qwen3-8b's says nothing
    EXPECT_EQ(selected(config().entries()[0].apiFormat), "harmony");
    EXPECT_EQ(config().configBody()["startup_models"][0]["api_format"], "harmony");
    EXPECT_EQ(config().configBody()["startup_models"][1]["api_format"], "");
}

TEST_F(ConfigTest, TheSliderEndStaysWithinAMaxBetweenNotches)
{
    nlohmann::json vulkan=loadFixture("startupOptionsVulkan.json");
    vulkan["options"][2]["max_context_size"]=40500;
    m_data.setJson("/api/server/startup-options?accelerator=vulkan", vulkan);
    start("/dashboard/config");

    config().entries()[1].context->setFloatValue(40500.0f, true);
    frames(2);
    EXPECT_EQ(config().models()[1].contextSize, 40500);
}

TEST_F(ConfigTest, ADeviceToggledOffLowersTheContextToWhatTheRestHold)
{
    // 24 GB holds 68K of this model, 120 GB more than its 128K max
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["context_size"]=131072;
    m_data.setJson("/api/server/config", saved);
    nlohmann::json vulkan=loadFixture("startupOptionsVulkan.json");
    vulkan["options"][0]["base_memory_mb"]=16384;
    m_data.setJson("/api/server/startup-options?accelerator=vulkan", vulkan);
    start("/dashboard/config");
    ASSERT_EQ(config().models()[0].contextSize, 131072);

    config().setDevice(0, 1, true);
    config().setDevice(0, 0, false);
    EXPECT_EQ(config().models()[0].contextSize, 69632);
    EXPECT_EQ(config().entries()[0].maxContext, 69632);
    EXPECT_FLOAT_EQ(config().entries()[0].context->getFloatValue(), 69632.0f);
}

TEST_F(ConfigTest, AddModelWaitsForTheConfig)
{
    // what was added before the config arrives would be replaced by it
    m_data.setFailure("/api/server/config", 0, "");
    start("/dashboard/config");
    EXPECT_TRUE(config().addButton()->isDisabled());

    m_data.setJson("/api/server/config", loadFixture("serverConfig.json"));
    frames(125);
    ASSERT_TRUE(config().loaded());
    EXPECT_FALSE(config().addButton()->isDisabled());
}

TEST_F(ConfigTest, SaveAndLoadStatusFollowsItsEntryWhenAnEarlierOneIsRemoved)
{
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT");
    ok("/api/models/qwen3-8b/load", "POST", {{"status", "loaded"}});
    ok("/api/models/gpt-oss-120b/unload", "POST");
    start("/dashboard/config");

    m_data.hold(true);
    config().saveAndLoad(1);
    config().removeModel(0);
    frames(2);
    ASSERT_EQ(config().entries().size(), 1u);
    EXPECT_EQ(config().entries()[0].status->getText(), "Saving config...");
    EXPECT_TRUE(config().entries()[0].save->isDisabled());

    m_data.hold(false);
    while(m_data.heldCount()>0)
        m_data.answerHeld(0);
    EXPECT_EQ(m_data.count("/api/models/qwen3-8b/load", "POST"), 1u);
    EXPECT_EQ(config().entries()[0].status->getText(), "Model loaded successfully.");
    EXPECT_FALSE(config().entries()[0].save->isDisabled());
}

TEST_F(DashboardTest, TheUpdatesCardShowsTheSupervisorTheAutoStatusAndThePolicy)
{
    m_data.setJson("/api/update", loadFixture("updateInProgress.json"));
    start("/dashboard/config");
    arbiterAI::dashboard::UpdateSettings &updates=m_app->config().updates();

    EXPECT_EQ(updates.supervisorText(), "Restart on crash: systemd");
    EXPECT_EQ(updates.autoText(), "Auto-update: installing v0.1.16");
    EXPECT_EQ(updates.applyText(), "Installing from the dashboard: allowed (updates.allow_apply, set in the config file)");
    EXPECT_FALSE(updates.autoApply()->checkBox()->isChecked());
    EXPECT_EQ(updates.delay()->getText(), "24");
    EXPECT_EQ(updates.idle()->getText(), "10");

    m_app->config().scroll()->scrollToBottom();
    frames(4);
    shot("config-updates");
}

TEST_F(DashboardTest, TheUpdatesCardSaysWhenNoSupervisorIsDeclared)
{
    m_data.setJson("/api/update", loadFixture("updateBlocked.json"));
    start("/dashboard/config");
    EXPECT_EQ(m_app->config().updates().supervisorText(), "Restart on crash: none (no supervisor declared, see README)");
}

TEST_F(DashboardTest, SavingTheUpdatesCardPutsThePolicy)
{
    m_data.setJson("/api/update", loadFixture("updateCanApply.json"));
    m_data.setJson("/api/server/config", loadFixture("serverConfig.json"), "PUT");
    start("/dashboard/config");
    arbiterAI::dashboard::UpdateSettings &updates=m_app->config().updates();

    updates.autoApply()->checkBox()->setChecked(true);
    updates.scope()->selectItemByName("minor", false);
    updates.window()->setText("02:00-04:00");
    updates.idle()->setText("30");
    m_app->config().scroll()->scrollToBottom();
    frames(4);
    click(updates.saveButton());

    ASSERT_EQ(m_data.count("/api/server/config", "PUT"), 1u);
    nlohmann::json body;
    for(const auto &request:m_data.requests())
    {
        if(request.method=="PUT")
            body=request.body;
    }
    EXPECT_EQ(body, (nlohmann::json{{"updates", {{"auto_apply", true}, {"auto_apply_scope", "minor"},
        {"auto_apply_delay_hours", 24}, {"auto_apply_window", "02:00-04:00"}, {"idle_minutes", 30}}}}));
    EXPECT_FALSE(body["updates"].contains("allow_apply"));
    EXPECT_EQ(updates.message(), "Saved; auto-update uses it at its next check");
}

TEST_F(DashboardTest, AnEmptyIdleFieldIsNotSavedAsZero)
{
    m_data.setJson("/api/update", loadFixture("updateCanApply.json"));
    m_data.setJson("/api/server/config", loadFixture("serverConfig.json"), "PUT");
    start("/dashboard/config");
    arbiterAI::dashboard::UpdateSettings &updates=m_app->config().updates();

    updates.idle()->setText("");
    m_app->config().scroll()->scrollToBottom();
    frames(4);
    click(updates.saveButton());

    EXPECT_EQ(m_data.count("/api/server/config", "PUT"), 0u);
    EXPECT_EQ(updates.message(), "The delay and the idle time must be whole numbers");
}
