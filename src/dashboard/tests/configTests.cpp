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

std::string selected(gweni::controls::SearchComboBox *combo)
{
    return combo->getValue();
}

void choose(gweni::controls::SearchComboBox *combo, const std::string &name)
{
    for(size_t i=0; i<combo->getOptionCount(); ++i)
    {
        if(combo->getOption(i).name==name)
        {
            combo->setSelectedIndex(static_cast<int>(i));
            combo->onSelection.call(combo);
            return;
        }
    }
    ADD_FAILURE()<<"Missing picker option "<<name;
}

void numberText(gweni::controls::DragNumber *number, const std::string &value)
{
    number->beginEdit();
    number->getEditBox()->setText(value);
    number->commitEdit();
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

    void reveal(gweni::controls::Base *control)
    {
        frames(2);
        const int top=control->localPosToCanvas(gweni::Point(0, 0)).y
            -config().scroll()->localPosToCanvas(gweni::Point(0, 0)).y;
        config().scroll()->setVerticalScrollOffset(config().scroll()->getVerticalScrollOffset()+top-80);
        frames(2);
    }

    void pick(gweni::controls::SearchComboBox *combo, const std::string &query)
    {
        reveal(combo);
        click(combo->getField());
        ASSERT_TRUE(m_headless->key("ctrl+a"));
        m_headless->type(query);
        frames(2);
        ASSERT_TRUE(m_headless->key("return"));
        frames(2);
    }

    void addProperty(size_t index, const std::string &qualified)
    {
        pick(config().entries()[index].addProperty, "("+qualified+")");
        ASSERT_NE(config().entries()[index].confirmProperty, nullptr)<<qualified;
        ASSERT_FALSE(config().entries()[index].confirmProperty->isDisabled())<<qualified;
        reveal(config().entries()[index].confirmProperty);
        click(config().entries()[index].confirmProperty);
        frames(2);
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
    EXPECT_EQ(first.runtimeRows.count("kv_cache_type_v"), 0u);
    EXPECT_TRUE(first.runtimeRows.at("flash_attn").check->isChecked());
    EXPECT_EQ(first.runtimeRows.count("vulkan_no_host_visible_vram"), 0u);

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
    addProperty(1, "kv_cache_type_v");
    addProperty(1, "vulkan_no_host_visible_vram");
    const ConfigPanel::Entry &second=config().entries()[1];
    second.devices[1]->checkBox()->setChecked(true);
    choose(second.runtimeChoices.at("kv_cache_type_v"), "f16");
    second.runtimeRows.at("vulkan_no_host_visible_vram").check->setChecked(true);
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

TEST_F(ConfigTest, CatalogFailureShowsServerErrorAndStopsSaveAndLoad)
{
    m_data.setFailure("/api/models/config", 400, "catalog update rejected: provider is required", "PUT");
    ok("/api/server/config", "PUT", loadFixture("serverConfig.json"));
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    const nlohmann::json draft=config().models()[0].runtimeOptions;
    reveal(config().entries()[0].save);
    click(config().entries()[0].save);
    frames(4);
    shot("catalog-put-failure");

    EXPECT_EQ(config().entries()[0].status->getText(), "catalog update rejected: provider is required");
    EXPECT_TRUE(config().entries()[0].status->getTextColor()==palette::bad);
    EXPECT_FALSE(config().entries()[0].save->isDisabled());
    EXPECT_EQ(writes(), std::vector<std::string>({"PUT /api/models/config"}));
    EXPECT_EQ(m_data.count("/api/models/config/gpt-oss-120b"), 0u);
    EXPECT_EQ(config().models()[0].runtimeOptions, draft);
}

TEST_F(ConfigTest, CatalogFailureStopsBeforeSavingEditedLoraAdapters)
{
    m_data.setFailure("/api/models/config", 400, "catalog rejected the format", "PUT");
    ok("/api/models/config/gpt-oss-120b", "GET", {{"model", "gpt-oss-120b"}, {"provider", "llama"}});
    ok("/api/server/config", "PUT");
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    config().entries()[0].lora[0].scale->setText("0.25");
    frames(2);
    ASSERT_TRUE(config().models()[0].loraEdited);
    const nlohmann::json adapters=config().models()[0].loraAdapters;
    reveal(config().entries()[0].save);
    click(config().entries()[0].save);

    EXPECT_EQ(config().entries()[0].status->getText(), "catalog rejected the format");
    EXPECT_TRUE(config().entries()[0].status->getTextColor()==palette::bad);
    EXPECT_FALSE(config().entries()[0].save->isDisabled());
    EXPECT_EQ(writes(), std::vector<std::string>({"PUT /api/models/config"}));
    EXPECT_EQ(m_data.count("/api/models/config/gpt-oss-120b"), 0u);
    EXPECT_EQ(config().models()[0].loraAdapters, adapters);
    EXPECT_TRUE(config().models()[0].loraEdited);
}

TEST_F(ConfigTest, HeldCatalogFailureFollowsMovedEntryAndPreservesNewRuntimeDraft)
{
    m_data.setFailure("/api/models/config", 400, "held catalog rejection", "PUT");
    ok("/api/server/config", "PUT");
    ok("/api/models/qwen3-8b/load", "POST", {{"status", "loaded"}});
    ok("/api/models/gpt-oss-120b/unload", "POST");
    start("/dashboard/config");
    const uint64_t id=config().models()[1].id;
    m_data.hold(true);
    reveal(config().entries()[1].save);
    click(config().entries()[1].save);
    ASSERT_EQ(m_data.heldCount(), 1u);
    EXPECT_TRUE(config().entries()[1].save->isDisabled());
    reveal(config().entries()[1].runtimeRows.at("reasoning_budget").number);
    numberText(config().entries()[1].runtimeRows.at("reasoning_budget").number, "2048");
    frames(2);
    const nlohmann::json draft=config().models()[1].runtimeOptions;
    ASSERT_EQ(draft["reasoning_budget"], 2048);
    config().removeModel(0);
    frames(2);
    ASSERT_EQ(config().models().size(), 1u);
    ASSERT_EQ(config().models()[0].id, id);
    const size_t requests=m_data.requests().size();
    m_data.answerHeld(0); // the catalog reply, before the unrelated removal reply
    frames(2);

    EXPECT_EQ(m_data.requests().size(), requests);
    EXPECT_EQ(m_data.count("/api/models/qwen3-8b/load", "POST"), 0u);
    EXPECT_EQ(m_data.count("/api/server/config", "PUT"), 0u);
    EXPECT_EQ(config().entries()[0].status->getText(), "held catalog rejection");
    EXPECT_TRUE(config().entries()[0].status->getTextColor()==palette::bad);
    EXPECT_FALSE(config().entries()[0].save->isDisabled());
    EXPECT_EQ(config().models()[0].runtimeOptions, draft);
    EXPECT_EQ(config().entries()[0].runtimeRows.at("reasoning_budget").number->getNumber(), 2048);
}

TEST_F(ConfigTest, HeldCatalogFailureForRemovedEntryDoesNotSaveLoraOrTouchSurvivor)
{
    m_data.setFailure("/api/models/config", 400, "removed entry rejection", "PUT");
    ok("/api/models/config/gpt-oss-120b", "GET", {{"model", "gpt-oss-120b"}, {"provider", "llama"}});
    ok("/api/models/gpt-oss-120b/unload", "POST");
    start("/dashboard/config");
    config().entries()[0].lora[0].scale->setText("0.25");
    frames(2);
    ASSERT_TRUE(config().models()[0].loraEdited);
    const uint64_t survivor=config().models()[1].id;
    const nlohmann::json draft=config().models()[1].runtimeOptions;
    m_data.hold(true);
    reveal(config().entries()[0].save);
    click(config().entries()[0].save);
    ASSERT_EQ(m_data.heldCount(), 1u);
    config().removeModel(0);
    frames(2);
    ASSERT_EQ(config().models()[0].id, survivor);
    const std::string status=config().entries()[0].status->getText();
    const size_t requests=m_data.requests().size();
    m_data.answerHeld(0);
    frames(2);

    EXPECT_EQ(m_data.requests().size(), requests);
    EXPECT_EQ(m_data.count("/api/models/config/gpt-oss-120b"), 0u);
    EXPECT_EQ(m_data.count("/api/server/config", "PUT"), 0u);
    EXPECT_EQ(m_data.count("/api/models/gpt-oss-120b/load", "POST"), 0u);
    EXPECT_EQ(config().entries()[0].status->getText(), status);
    EXPECT_FALSE(config().entries()[0].save->isDisabled());
    EXPECT_EQ(config().models()[0].runtimeOptions, draft);
}

TEST_F(ConfigTest, EmptyApiFormatOffersOnlyModelDefaultHarmonyAndThinkTags)
{
    start("/dashboard/config");
    gweni::controls::ComboBox *format=config().entries()[1].apiFormat;
    ASSERT_NE(format->getSelectedItem(), nullptr);
    EXPECT_EQ(format->getSelectedItem()->getText(), "Model default");
    EXPECT_EQ(selected(format), "");
    format->selectItemByName("harmony", true);
    EXPECT_EQ(config().models()[1].apiFormat, "harmony");
    format->selectItemByName("think_tags", true);
    EXPECT_EQ(config().models()[1].apiFormat, "think_tags");
    format->selectItemByName("", true);
    EXPECT_EQ(config().models()[1].apiFormat, "");
    EXPECT_EQ(config().configBody()["startup_models"][1]["api_format"], "");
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

TEST_F(ConfigTest, ReasoningBudgetShowsTheSavedInteger)
{
    start("/dashboard/config");
    EXPECT_EQ(config().entries()[0].runtimeRows.count("reasoning_budget"), 0u);
    EXPECT_EQ(config().entries()[1].runtimeRows.at("reasoning_budget").number->getNumber(), 4096);
    EXPECT_TRUE(config().entries()[1].runtimeRows.at("reasoning_budget").number->isInteger());
}

TEST_F(ConfigTest, ReasoningBudgetIsSavedAndLoadedAsAnInteger)
{
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT", loadFixture("serverConfig.json"));
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    pick(config().entries()[0].addProperty, "(reasoning_budget)");
    ASSERT_NE(config().entries()[0].pendingProperty.number, nullptr);
    numberText(config().entries()[0].pendingProperty.number, "0");
    reveal(config().entries()[0].confirmProperty);
    click(config().entries()[0].confirmProperty);
    frames(2);
    frames(2);
    reveal(config().entries()[0].save);
    click(config().entries()[0].save);

    ASSERT_NE(lastBody("PUT", "/api/server/config"), nullptr);
    ASSERT_NE(lastBody("POST", "/api/models/gpt-oss-120b/load"), nullptr);
    const nlohmann::json saved=(*lastBody("PUT", "/api/server/config"))["startup_models"][0]["runtime_options"]["reasoning_budget"];
    const nlohmann::json loaded=(*lastBody("POST", "/api/models/gpt-oss-120b/load"))["runtime_options"]["reasoning_budget"];
    EXPECT_TRUE(saved.is_number_integer())<<saved.dump();
    EXPECT_EQ(saved, 0);
    EXPECT_TRUE(loaded.is_number_integer())<<loaded.dump();
    EXPECT_EQ(loaded, 0);

    numberText(config().entries()[0].runtimeRows.at("reasoning_budget").number, "16385");
    frames(2);
    EXPECT_EQ(config().configBody()["startup_models"][0]["runtime_options"]["reasoning_budget"], 16385);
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
    for(const nlohmann::json &option:panel.catalog())
    {
        const std::string type=option["type"];
        nlohmann::json initial;
        if(option.contains("default") && !option["default"].is_null())
            initial=option["default"];
        else if(type=="boolean") initial=false;
        else if(type=="integer") initial=option.value("minimum", nlohmann::json(0));
        else if(type=="number") initial=option.value("minimum", nlohmann::json(0.0));
        else if(type=="array") initial=nlohmann::json::array();
        else if(option.contains("valid_values")) initial=option["valid_values"].front();
        else initial="initial";
        EXPECT_EQ(panel.setRuntimeValue(index, arbiterAI::dashboard::text(option, "group"), option["name"], initial), "");
    }
    panel.updateHardware(loadFixture("hardware.json"));
    nlohmann::json expected=nlohmann::json::object();
    for(const nlohmann::json &option:panel.catalog())
    {
        const std::string name=option["name"];
        const std::string group=arbiterAI::dashboard::text(option, "group");
        const std::string qualified=group.empty()?name:group+"."+name;
        const std::string type=option["type"];
        const ConfigPanel::Entry::RuntimeRow &row=panel.entries()[index].runtimeRows.at(qualified);
        nlohmann::json value;
        if(type=="boolean")
        {
            value=true;
            row.check->setChecked(false);
            row.check->setChecked(true);
        }
        else if(row.choice)
        {
            value=option["valid_values"].back();
            choose(row.choice, value.get<std::string>());
        }
        else if(type=="integer")
        {
            value=option.contains("maximum")?option["maximum"]:nlohmann::json(7);
            numberText(row.number, value.dump());
        }
        else if(type=="number")
        {
            value=option.contains("maximum")?0.5:1.25;
            numberText(row.number, value.dump());
        }
        else if(type=="array")
        {
            const auto list=row.list;
            if(!list)
            {
                ADD_FAILURE()<<qualified<<" must use ordered item controls";
                return expected;
            }
            const bool strings=arbiterAI::dashboard::text(option, "items")=="string";
            if(strings && option.contains("valid_values"))
                value={option["valid_values"].back(), option["valid_values"][1]};
            else if(strings)
                value={"\n", "."};
            else
                value={3.0, 1.0};
            while(!list->items.empty())
                list->remove.back()->onPressCaller.call(list->remove.back());
            for(size_t i=0; i<value.size(); ++i)
            {
                list->add->onPressCaller.call(list->add);
                if(list->items[i].choice)
                    choose(list->items[i].choice, value[i].get<std::string>());
                else if(strings)
                    list->items[i].field->setText(value[i].get<std::string>());
                else
                    numberText(list->items[i].number, value[i].dump());
            }
        }
        else
        {
            value="blk\\.0\\.ffn_up.*=CPU";
            row.field->setText(value.get<std::string>());
        }
        (group.empty()?expected:expected[group])[name]=value;
    }
    return expected;
}

TEST_F(ConfigTest, RuntimeOptionRowsComeFromTheCatalog)
{
    nlohmann::json catalog=loadFixture("runtimeOptions.json");
    catalog["runtime_options"].push_back({{"name", "future_option"}, {"group", "sampling"}, {"label", "Future Option"},
        {"type", "integer"}, {"apply", "load"}, {"default", 2048}, {"minimum", 1}});
    m_data.setJson("/api/runtime-options", catalog);
    start("/dashboard/config");
    ASSERT_EQ(config().catalog().size(), catalog["runtime_options"].size());
    EXPECT_EQ(config().entries()[0].runtimeRows.size(), 2u);
    EXPECT_EQ(config().entries()[0].addProperty->getOptionCount(), catalog["runtime_options"].size()-2+1);
    EXPECT_EQ(config().entries()[0].runtimeRows.count("sampling.future_option"), 0u);
    const nlohmann::json before=config().configBody();
    pick(config().entries()[0].addProperty, "(sampling.future_option)");
    EXPECT_EQ(config().configBody(), before);
    ASSERT_NE(config().entries()[0].pendingProperty.number, nullptr);
    EXPECT_EQ(config().entries()[0].pendingProperty.number->getNumber(), 2048);
    numberText(config().entries()[0].pendingProperty.number, "12345");
    EXPECT_EQ(config().configBody(), before);
    click(config().entries()[0].confirmProperty);
    frames(2);
    ASSERT_EQ(config().entries()[0].runtimeRows.count("sampling.future_option"), 1u);
    EXPECT_EQ(config().models()[0].runtimeOptions["sampling"]["future_option"], 12345);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, AddPropertyFiltersExplicitKeysAndCancelsWithoutChangingTheDraft)
{
    nlohmann::json catalog=loadFixture("runtimeOptions.json");
    catalog["runtime_options"].push_back({{"name", "exact_count"}, {"group", "sampling"},
        {"label", "Future exact count"}, {"type", "integer"}, {"default", nullptr}, {"minimum", 1}});
    m_data.setJson("/api/runtime-options", catalog);
    start("/dashboard/config");
    const nlohmann::json before=config().configBody();
    const auto offers=[this](const std::string &key)
    {
        auto *picker=config().entries()[0].addProperty;
        for(size_t i=0; i<picker->getOptionCount(); ++i)
            if(picker->getOption(i).name==key)
                return true;
        return false;
    };
    EXPECT_FALSE(offers("flash_attn"));
    EXPECT_FALSE(offers("kv_cache_type_k"));
    EXPECT_TRUE(offers("sampling.exact_count"));
    reveal(config().entries()[0].addProperty);
    click(config().entries()[0].addProperty->getField());
    ASSERT_TRUE(m_headless->key("ctrl+a"));
    m_headless->type("sampling");
    frames(2);
    shot("runtime-add-picker");
    ASSERT_TRUE(m_headless->key("escape"));
    // Labels and qualified keys are both searchable; arbitrary text cannot add.
    pick(config().entries()[0].addProperty, "unregistered property");
    EXPECT_EQ(config().entries()[0].confirmProperty, nullptr);
    EXPECT_EQ(config().configBody(), before);
    pick(config().entries()[0].addProperty, "Future exact count");
    ASSERT_NE(config().entries()[0].confirmProperty, nullptr);
    EXPECT_TRUE(config().entries()[0].confirmProperty->isDisabled());
    auto *number=config().entries()[0].pendingProperty.number;
    ASSERT_NE(number, nullptr);
    reveal(number);
    click(number);
    ASSERT_TRUE(m_headless->key("return"));
    ASSERT_TRUE(number->isEditing());
    m_headless->type("19");
    ASSERT_TRUE(m_headless->key("escape"));
    EXPECT_EQ(config().configBody(), before);
    EXPECT_TRUE(config().entries()[0].confirmProperty->isDisabled());
    reveal(config().entries()[0].cancelProperty);
    click(config().entries()[0].cancelProperty);
    frames(2);
    EXPECT_EQ(config().configBody(), before);
    EXPECT_EQ(config().entries()[0].confirmProperty, nullptr);
    EXPECT_TRUE(offers("sampling.exact_count"));

    pick(config().entries()[0].addProperty, "sampling.exact_count");
    number=config().entries()[0].pendingProperty.number;
    numberText(number, "12345");
    EXPECT_FALSE(config().entries()[0].confirmProperty->isDisabled());
    numberText(number, "0");
    EXPECT_TRUE(config().entries()[0].confirmProperty->isDisabled());
    EXPECT_EQ(config().entries()[0].pendingProperty.error->getText(), "Future exact count must be at least 1");
    EXPECT_EQ(config().configBody(), before);
    numberText(number, "12345");
    reveal(config().entries()[0].confirmProperty);
    click(config().entries()[0].confirmProperty);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions["sampling"]["exact_count"], 12345);
    EXPECT_FALSE(offers("sampling.exact_count"));
    reveal(config().entries()[0].runtimeRows.at("sampling.exact_count").remove);
    click(config().entries()[0].runtimeRows.at("sampling.exact_count").remove);
    frames(2);
    EXPECT_TRUE(offers("sampling.exact_count"));
    EXPECT_EQ(config().configBody(), before);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, ScalarWidgetEventsKeepExactNumbersAndRestoreCancelledDrags)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["runtime_options"]["reasoning_budget"]=12345;
    saved["startup_models"][0]["runtime_options"]["future_integer"]=INT64_C(9007199254740993);
    saved["startup_models"][0]["runtime_options"]["sampling"]["temperature"]=0.12345678901234566;
    nlohmann::json catalog=loadFixture("runtimeOptions.json");
    catalog["runtime_options"].push_back({{"name", "future_integer"}, {"label", "Future integer"}, {"type", "integer"}});
    m_data.setJson("/api/runtime-options", catalog);
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    auto *number=config().entries()[0].runtimeRows.at("reasoning_budget").number;
    auto *form=config().entries()[0].box;
    reveal(number);
    click(number);
    ASSERT_TRUE(m_headless->key("return"));
    ASSERT_TRUE(number->isEditing());
    m_headless->type("12347");
    ASSERT_TRUE(m_headless->key("return"));
    EXPECT_EQ(config().models()[0].runtimeOptions["reasoning_budget"], 12347);
    EXPECT_TRUE(config().models()[0].runtimeOptions["reasoning_budget"].is_number_integer());
    number=config().entries()[0].runtimeRows.at("future_integer").number;
    reveal(number);
    click(number);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("9007199254740993");
    ASSERT_TRUE(m_headless->key("return"));
    EXPECT_EQ(config().models()[0].runtimeOptions["future_integer"], nlohmann::json(INT64_C(9007199254740993)));
    EXPECT_EQ(number->getText(), "9007199254740993");
    // Reopening exact entry must retain all digits, including beyond double precision.
    click(number);
    ASSERT_TRUE(m_headless->key("return"));
    EXPECT_EQ(number->getEditBox()->getText(), "9007199254740993");
    ASSERT_TRUE(m_headless->key("escape"));
    number=config().entries()[0].runtimeRows.at("sampling.temperature").number;
    reveal(number);
    click(number);
    ASSERT_TRUE(m_headless->key("return"));
    ASSERT_TRUE(number->isEditing());
    EXPECT_EQ(number->getEditBox()->getText(), "0.12345678901234566");
    ASSERT_TRUE(m_headless->key("return"));
    EXPECT_EQ(config().models()[0].runtimeOptions["sampling"]["temperature"], 0.12345678901234566);
    number=config().entries()[0].runtimeRows.at("reasoning_budget").number;
    reveal(number);
    const auto before=config().configBody();
    const gweni::Point at=number->localPosToCanvas(gweni::Point(number->getWidth()/2, number->getHeight()/2));
    m_headless->press(at.x, at.y);
    m_headless->move(at.x+40, at.y);
    frames(2);
    EXPECT_NE(config().configBody(), before);
    EXPECT_EQ(config().entries()[0].box, form);
    ASSERT_TRUE(m_headless->key("escape"));
    m_headless->release(at.x+40, at.y);
    frames(2);
    EXPECT_EQ(config().configBody(), before);
    EXPECT_EQ(config().entries()[0].box, form);
    reveal(config().entries()[0].runtimeRows.at("flash_attn").check);
    click(config().entries()[0].runtimeRows.at("flash_attn").check);
    EXPECT_EQ(config().models()[0].runtimeOptions["flash_attn"], false);
    pick(config().entries()[0].runtimeChoices.at("kv_cache_type_k"), "f16");
    EXPECT_EQ(config().models()[0].runtimeOptions["kv_cache_type_k"], "f16");
    EXPECT_EQ(config().models()[1].runtimeOptions, saved["startup_models"][1]["runtime_options"]);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, UnsupportedPropertiesRemainVisibleAndRemoveTheirExactNestedKey)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    const nlohmann::json original={{"future_top", {false, " ", nullptr}},
        {"sampling", {{"future_nested", {"a;b", "\\", "\n", ""}}, {"temperature", 0}}},
        {"speculative", {{"future_only", {{"raw", true}}}}}};
    saved["startup_models"][0]["runtime_options"]=original;
    saved["startup_models"][1]["runtime_options"]=nlohmann::json::object();
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    EXPECT_EQ(config().entries()[0].runtimeRows.size(), 4u);
    EXPECT_FALSE(config().entries()[0].runtimeRows.at("future_top").supported);
    EXPECT_FALSE(config().entries()[0].runtimeRows.at("sampling.future_nested").supported);
    EXPECT_FALSE(config().entries()[0].runtimeRows.at("speculative.future_only").supported);
    EXPECT_TRUE(config().entries()[1].runtimeRows.empty());
    ASSERT_NE(config().entries()[1].runtimeNote, nullptr);
    EXPECT_EQ(config().entries()[1].runtimeNote->getText(), "No explicit runtime overrides. Add a property to override an inherited value.");
    EXPECT_FALSE(config().entries()[1].addProperty->isDisabled());
    reveal(config().entries()[1].runtimeNote);
    shot("runtime-empty");
    resize(gweni::Point(960, 800));
    reveal(config().entries()[1].runtimeNote);
    shot("runtime-empty-narrow");
    resize(gweni::Point(1280, 800));
    numberText(config().entries()[0].runtimeRows.at("sampling.temperature").number, "0.75");
    nlohmann::json expected=original;
    expected["sampling"]["temperature"]=0.75;
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    reveal(config().entries()[0].runtimeRows.at("speculative.future_only").remove);
    click(config().entries()[0].runtimeRows.at("speculative.future_only").remove);
    frames(2);
    expected.erase("speculative");
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    EXPECT_EQ(config().entries()[0].runtimeRows.count("speculative.future_only"), 0u);
    reveal(config().entries()[0].runtimeRows.at("sampling.future_nested").remove);
    click(config().entries()[0].runtimeRows.at("sampling.future_nested").remove);
    frames(2);
    expected["sampling"].erase("future_nested");
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    saved["startup_models"][0]["runtime_options"]={{"sampling", "unsupported saved group"}};
    config().updateConfig(saved);
    const auto blocked=config().configBody();
    pick(config().entries()[0].addProperty, "(sampling.top_p)");
    ASSERT_NE(config().entries()[0].confirmProperty, nullptr);
    reveal(config().entries()[0].confirmProperty);
    click(config().entries()[0].confirmProperty);
    EXPECT_EQ(config().configBody(), blocked);
    EXPECT_EQ(config().entries()[0].pendingProperty.error->getText(), "Cannot add property: sampling must be an object");
    reveal(config().entries()[0].runtimeRows.at("sampling").remove);
    click(config().entries()[0].runtimeRows.at("sampling").remove);
    frames(2);
    reveal(config().entries()[0].confirmProperty);
    click(config().entries()[0].confirmProperty);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions, nlohmann::json({{"sampling", {{"top_p", 0.95}}}}));
    EXPECT_TRUE(writes().empty());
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
    EXPECT_EQ(populated.runtimeRows.size(), 3u);
    EXPECT_EQ(populated.runtimeRows.count("flash_attn"), 1u);
    EXPECT_EQ(populated.runtimeChoices.count("kv_cache_type_k"), 1u);
    EXPECT_EQ(populated.runtimeRows.count("sampling.temperature"), 1u);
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
    EXPECT_FALSE(entry.runtimeRows.at("flash_attn").check->isChecked());
    EXPECT_EQ(entry.runtimeRows.at("reasoning_budget").number->getNumber(), -1);
    EXPECT_EQ(selected(entry.runtimeChoices.at("kv_cache_type_k")), "f16");
    EXPECT_EQ(entry.runtimeRows.at("n_gpu_layers").number->getNumber(), 0);
    EXPECT_EQ(entry.runtimeRows.at("sampling.temperature").number->getNumber(), 0.8);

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
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["runtime_options"]["sampling"]={{"temperature", 0.5}, {"top_p", 0.9}};
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    const nlohmann::json before=config().configBody();
    const auto &row=config().entries()[0].runtimeRows.at("sampling.top_p");
    numberText(row.number, "1.5");
    EXPECT_EQ(config().configBody(), before);
    EXPECT_EQ(row.error->getText(), "Top-P must be at most 1");
    row.number->cancelEdit();
    const auto &temperature=config().entries()[0].runtimeRows.at("sampling.temperature");
    for(const std::string &invalid:{"nan", "inf", "1e999", "-0.1", "broken"})
    {
        numberText(temperature.number, invalid);
        EXPECT_EQ(config().configBody(), before)<<invalid;
        EXPECT_FALSE(temperature.error->getText().empty())<<invalid;
        temperature.number->cancelEdit();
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
    gweni::controls::Base *retained=config().entries()[0].runtimeRows.at("future.raw").editor;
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
    EXPECT_EQ(config().entries()[0].runtimeRows.at("future.raw").editor, retained);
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

TEST_F(ConfigTest, PropertyPickerUsesGroupAndKeyWhenLabelsAndNamesAreShared)
{
    nlohmann::json catalog=loadFixture("runtimeOptions.json");
    for(const std::string &group:{"", "sampling", "speculative"})
        catalog["runtime_options"].push_back({{"name", "shared_key"}, {"group", group},
            {"label", "Same label"}, {"type", "string"}, {"default", "initial"}});
    m_data.setJson("/api/runtime-options", catalog);
    start("/dashboard/config");
    for(const std::string &key:{"shared_key", "sampling.shared_key", "speculative.shared_key"})
    {
        pick(config().entries()[0].addProperty, "("+key+")");
        ASSERT_NE(config().entries()[0].confirmProperty, nullptr)<<key;
        ASSERT_NE(config().entries()[0].pendingProperty.field, nullptr)<<key;
        reveal(config().entries()[0].pendingProperty.field);
        click(config().entries()[0].pendingProperty.field);
        ASSERT_TRUE(m_headless->key("ctrl+a"));
        m_headless->type(key);
        reveal(config().entries()[0].confirmProperty);
        click(config().entries()[0].confirmProperty);
        frames(2);
        EXPECT_EQ(config().entries()[0].runtimeRows.count(key), 1u);
    }
    const auto &options=config().models()[0].runtimeOptions;
    EXPECT_EQ(options.at("shared_key"), "shared_key");
    EXPECT_EQ(options.at("sampling").at("shared_key"), "sampling.shared_key");
    EXPECT_EQ(options.at("speculative").at("shared_key"), "speculative.shared_key");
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
    addProperty(1, "sampling.samplers");
    addProperty(1, "sampling.top_p");
    const ConfigPanel::Entry &entry=config().entries()[1];
    EXPECT_EQ(entry.runtimeRows.at("sampling.temperature").number->getNumber(), 0.6);
    const auto breakers=entry.runtimeRows.at("sampling.dry_sequence_breakers").list;
    const auto samplers=entry.runtimeRows.at("sampling.samplers").list;
    ASSERT_NE(breakers, nullptr);
    ASSERT_NE(samplers, nullptr);
    ASSERT_EQ(breakers->items.size(), 2u);
    EXPECT_EQ(breakers->items[0].field->getText(), "\n");
    EXPECT_EQ(breakers->items[1].field->getText(), ":");
    auto options=[this]() { return config().configBody()["startup_models"][1]["runtime_options"]; };
    ASSERT_GE(samplers->items.size(), 2u);
    while(samplers->items.size()>2)
    {
        reveal(samplers->remove.back());
        click(samplers->remove.back());
        frames(2);
    }
    pick(samplers->items[0].choice, "top_k");
    pick(samplers->items[1].choice, "temperature");
    EXPECT_EQ(options()["sampling"]["samplers"], nlohmann::json({"top_k", "temperature"}));
    EXPECT_FALSE(options().contains("samplers"));
    reveal(samplers->up[1]);
    click(samplers->up[1]);
    frames(2);
    EXPECT_EQ(options()["sampling"]["samplers"], nlohmann::json({"temperature", "top_k"}));
    reveal(samplers->items[0].choice);
    click(samplers->items[0].choice->getField());
    ASSERT_TRUE(m_headless->key("ctrl+a"));
    m_headless->type("bogus");
    ASSERT_TRUE(m_headless->key("return"));
    ASSERT_TRUE(m_headless->key("escape"));
    EXPECT_EQ(options()["sampling"]["samplers"], nlohmann::json({"temperature", "top_k"}));

    const auto &topP=entry.runtimeRows.at("sampling.top_p");
    const auto previous=options()["sampling"]["top_p"];
    numberText(topP.number, "1.5");
    EXPECT_EQ(options()["sampling"]["top_p"], previous);
    EXPECT_EQ(topP.error->getText(), "Top-P must be at most 1");
    numberText(topP.number, "0.9");
    EXPECT_EQ(options()["sampling"]["top_p"], 0.9);

    for(const std::string &key:{"temperature", "dry_sequence_breakers", "samplers", "top_p"})
    {
        reveal(config().entries()[1].runtimeRows.at("sampling."+key).remove);
        click(config().entries()[1].runtimeRows.at("sampling."+key).remove);
        frames(2);
    }
    EXPECT_FALSE(options().contains("sampling"));
}

TEST_F(ConfigTest, AnInvalidNumberIsNotSavedAndShowsWhy)
{
    start("/dashboard/config");
    addProperty(0, "n_gpu_layers");
    const auto &row=config().entries()[0].runtimeRows.at("n_gpu_layers");
    const auto before=config().models()[0].runtimeOptions;
    numberText(row.number, "abc");
    EXPECT_EQ(config().models()[0].runtimeOptions, before);
    EXPECT_EQ(row.error->getText(), "GPU Layers must be a whole number");
    numberText(row.number, "-1");
    EXPECT_EQ(config().models()[0].runtimeOptions, before);
    EXPECT_EQ(row.error->getText(), "GPU Layers must be at least 0");
    numberText(row.number, "12");
    EXPECT_EQ(config().models()[0].runtimeOptions["n_gpu_layers"], 12);
    EXPECT_TRUE(row.error->getText().empty());
    reveal(row.remove);
    click(row.remove);
    frames(2);
    EXPECT_FALSE(config().models()[0].runtimeOptions.contains("n_gpu_layers"));
}

TEST_F(ConfigTest, RemovingAnOverrideWithInvalidNumericInputDoesNotRestoreIt)
{
    start("/dashboard/config");
    const nlohmann::json other=config().models()[0].toJson();
    const auto &row=config().entries()[1].runtimeRows.at("reasoning_budget");
    reveal(row.number);
    click(row.number);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("invalid");
    ASSERT_TRUE(m_headless->key("return"));
    ASSERT_TRUE(row.number->isEditing());
    ASSERT_FALSE(row.error->getText().empty());
    reveal(row.remove);
    shot("invalid-number-before-remove");
    click(row.remove);
    frames(2);
    EXPECT_FALSE(config().models()[1].runtimeOptions.contains("reasoning_budget"));
    EXPECT_EQ(config().entries()[1].runtimeRows.count("reasoning_budget"), 0u);
    EXPECT_EQ(config().models()[0].toJson(), other);
    EXPECT_TRUE(writes().empty());
    reveal(config().entries()[1].addProperty);
    shot("invalid-number-after-remove");
}

TEST_F(ConfigTest, RemovingAnOverrideWithInvalidNumericListInputDoesNotRestoreIt)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["runtime_options"]["tensor_split"]={0.75, 0.25};
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    const nlohmann::json other=config().models()[1].toJson();
    nlohmann::json expected=config().models()[0].runtimeOptions;
    expected.erase("tensor_split");
    const auto &row=config().entries()[0].runtimeRows.at("tensor_split");
    ASSERT_EQ(row.list->items.size(), 2u);
    reveal(row.list->items[1].number);
    click(row.list->items[1].number);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("invalid");
    ASSERT_TRUE(m_headless->key("return"));
    ASSERT_TRUE(row.list->items[1].number->isEditing());
    ASSERT_FALSE(row.list->items[1].error->getText().empty());
    reveal(row.remove);
    click(row.remove);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    EXPECT_EQ(config().entries()[0].runtimeRows.count("tensor_split"), 0u);
    EXPECT_EQ(config().models()[1].toJson(), other);
    pick(config().entries()[0].addProperty, "(tensor_split)");
    ASSERT_NE(config().entries()[0].confirmProperty, nullptr);
    reveal(config().entries()[0].cancelProperty);
    click(config().entries()[0].cancelProperty);
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, DottedUnsupportedKeysKeepNestedDragCancellationAcrossHeldRefreshes)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    const nlohmann::json expected={{"sampling", {{"temperature", 0.5}}},
        {"sampling.temperature", "opaque saved top-level key"}};
    saved["startup_models"][0]["runtime_options"]=expected;
    m_data.setJson("/api/server/config", saved);
    start("/dashboard");
    m_data.hold(true);
    click(m_app->tabButton(Tab::Config));
    m_data.answerHeld(1); // server config
    m_data.answerHeld(0); // catalog; hardware remains held
    const nlohmann::json other=config().models()[1].toJson();
    std::function<gweni::controls::DragNumber *(gweni::controls::Base *)> findNumber;
    findNumber=[&findNumber](gweni::controls::Base *control)->gweni::controls::DragNumber *
    {
        if(auto *number=gweni::gweni_cast<gweni::controls::DragNumber>(control))
            return number;
        for(auto *child:control->getChildren())
        {
            if(auto *number=findNumber(child))
                return number;
        }
        return nullptr;
    };
    for(bool hardware:{true, false})
    {
        SCOPED_TRACE(hardware?"held hardware reply":"catalog replacement");
        auto *number=findNumber(config().entries()[0].box);
        ASSERT_NE(number, nullptr);
        reveal(number);
        const gweni::Point at=number->localPosToCanvas(gweni::Point(number->getWidth()/2, number->getHeight()/2));
        m_headless->press(at.x, at.y);
        m_headless->move(at.x+40, at.y);
        EXPECT_NE(config().models()[0].runtimeOptions["sampling"]["temperature"], 0.5);
        if(hardware)
            m_data.answerHeld(0);
        else
            config().updateCatalog(loadFixture("runtimeOptions.json"));
        m_headless->key("escape");
        m_headless->release(at.x+40, at.y);
        frames(2);
        EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    }
    EXPECT_EQ(config().entries()[0].runtimeRows.size(), 2u);
    // Remove the unsupported literal key without touching the nested override.
    for(const auto &property:config().entries()[0].runtimeRows)
    {
        if(!property.second.supported)
        {
            reveal(property.second.remove);
            click(property.second.remove);
            break;
        }
    }
    frames(2);
    EXPECT_FALSE(config().models()[0].runtimeOptions.contains("sampling.temperature"));
    EXPECT_EQ(config().models()[0].runtimeOptions["sampling"]["temperature"], 0.5);
    EXPECT_EQ(config().entries()[0].runtimeRows.size(), 1u);
    EXPECT_EQ(config().models()[1].toJson(), other);
    EXPECT_TRUE(writes().empty());
    m_data.hold(false);
    while(m_data.heldCount())
        m_data.answerHeld(0);
    EXPECT_EQ(config().models()[0].runtimeOptions["sampling"]["temperature"], 0.5);
}

TEST_F(ConfigTest, ATensorSplitIsSavedAsAListOfNumbers)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][1]["runtime_options"]["tensor_split"]={0.75, 0.25};
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    const auto list=config().entries()[1].runtimeRows.at("tensor_split").list;
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->items.size(), 2u);
    EXPECT_EQ(list->items[0].number->getNumber(), 0.75);
    EXPECT_EQ(list->items[1].number->getNumber(), 0.25);
    auto options=[this]() { return config().configBody()["startup_models"][1]["runtime_options"]; };
    reveal(list->items[0].number);
    click(list->items[0].number);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("3");
    ASSERT_TRUE(m_headless->key("return"));
    reveal(list->items[1].number);
    click(list->items[1].number);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("1");
    ASSERT_TRUE(m_headless->key("return"));
    EXPECT_EQ(options()["tensor_split"], nlohmann::json({3.0, 1.0}));
    for(const std::string &invalid:{"x", "-1", "nan", "inf", "1e999"})
    {
        reveal(list->items[1].number);
        click(list->items[1].number);
        ASSERT_TRUE(m_headless->key("return"));
        m_headless->type(invalid);
        ASSERT_TRUE(m_headless->key("return"));
        EXPECT_EQ(options()["tensor_split"], nlohmann::json({3.0, 1.0}));
        EXPECT_FALSE(list->items[1].error->getText().empty())<<invalid;
        ASSERT_TRUE(m_headless->key("escape"));
    }
    reveal(list->items[1].number);
    click(list->items[1].number);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("2.5e-1");
    ASSERT_TRUE(m_headless->key("return"));
    EXPECT_EQ(options()["tensor_split"], nlohmann::json({3.0, 0.25}));
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, MultilineRuntimeStringsKeepExactContent)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["runtime_options"]["chat_template"]="original\nsecond line";
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    const auto &row=config().entries()[0].runtimeRows.at("chat_template");
    ASSERT_NE(gweni::gweni_cast<gweni::controls::TextBoxMultiline>(row.field), nullptr);
    EXPECT_GE(row.field->getHeight(), 60);
    EXPECT_EQ(row.field->getText(), "original\nsecond line");
    reveal(row.field);
    click(row.field);
    ASSERT_TRUE(m_headless->key("ctrl+a"));
    m_headless->type("  {{ message }}; , \\path");
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("last line  ");
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions["chat_template"], "  {{ message }}; , \\path\nlast line  ");
    shot("runtime-multiline");
    ASSERT_TRUE(m_headless->key("ctrl+a"));
    ASSERT_TRUE(m_headless->key("backspace"));
    EXPECT_EQ(config().models()[0].runtimeOptions["chat_template"], "");
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, NumericListBlurRejectsInvalidInput)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["runtime_options"]["tensor_split"]={0.75, 0.25};
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    const auto list=config().entries()[0].runtimeRows.at("tensor_split").list;
    ASSERT_NE(list, nullptr);
    const nlohmann::json before=config().configBody();
    reveal(list->items[0].number);
    click(list->items[0].number);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("-2");
    click(list->items[1].number);
    frames(2);
    EXPECT_EQ(config().configBody(), before);
    EXPECT_EQ(list->items[0].error->getText(), "Item 1 must be at least 0");
    list->items[0].number->cancelEdit();
    click(list->items[0].number);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("2.25");
    click(list->items[1].number);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions["tensor_split"], nlohmann::json({2.25, 0.25}));
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, NumericListWidgetsKeepLengthOrderAndCancelledEdits)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["runtime_options"]["tensor_split"]={0, 1, 2, 3, 4, 5};
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    const auto list=config().entries()[0].runtimeRows.at("tensor_split").list;
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->items.size(), 6u);
    gweni::controls::Base *box=config().entries()[0].box;
    const int height=box->getHeight();
    reveal(list->items[5].number);
    click(list->items[5].number);
    ASSERT_TRUE(m_headless->key("return"));
    ASSERT_TRUE(m_headless->key("ctrl+a"));
    m_headless->type("6.125");
    ASSERT_TRUE(m_headless->key("return"));
    EXPECT_EQ(config().models()[0].runtimeOptions["tensor_split"], nlohmann::json({0, 1, 2, 3, 4, 6.125}));
    EXPECT_EQ(config().entries()[0].box, box);
    reveal(list->items[5].number);
    click(list->items[5].number);
    ASSERT_TRUE(m_headless->key("return"));
    ASSERT_TRUE(m_headless->key("ctrl+a"));
    m_headless->type("99");
    ASSERT_TRUE(m_headless->key("escape"));
    EXPECT_EQ(config().models()[0].runtimeOptions["tensor_split"][5], 6.125);
    const auto beforeDrag=config().models()[0].runtimeOptions;
    auto *number=list->items[5].number;
    const gweni::Point at=number->localPosToCanvas(gweni::Point(number->getWidth()/2, number->getHeight()/2));
    m_headless->press(at.x, at.y);
    m_headless->move(at.x+40, at.y);
    frames(2);
    EXPECT_NE(config().models()[0].runtimeOptions, beforeDrag);
    EXPECT_EQ(config().entries()[0].box, box);
    ASSERT_TRUE(m_headless->key("escape"));
    m_headless->release(at.x+40, at.y);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions, beforeDrag);
    reveal(list->up[5]);
    click(list->up[5]);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions["tensor_split"], nlohmann::json({0, 1, 2, 3, 6.125, 4}));
    reveal(list->down[4]);
    click(list->down[4]);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions["tensor_split"], nlohmann::json({0, 1, 2, 3, 4, 6.125}));
    reveal(list->add);
    click(list->add);
    frames(2);
    ASSERT_EQ(list->items.size(), 7u);
    EXPECT_EQ(config().models()[0].runtimeOptions["tensor_split"][6], 0);
    EXPECT_GT(box->getHeight(), height);
    reveal(list->items[0].number);
    shot("runtime-numeric-list");
    while(!list->items.empty())
    {
        reveal(list->remove.back());
        click(list->remove.back());
        frames(2);
    }
    EXPECT_EQ(config().models()[0].runtimeOptions["tensor_split"], nlohmann::json::array());
    EXPECT_LT(box->getHeight(), height);
    EXPECT_EQ(config().entries()[0].box, box);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, StringListWidgetsPreserveEachItemAndOrder)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][0]["runtime_options"]["sampling"]["dry_sequence_breakers"]={"one", "", "two\r\nlines\t"};
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");
    const auto list=config().entries()[0].runtimeRows.at("sampling.dry_sequence_breakers").list;
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->items.size(), 3u);
    EXPECT_EQ(list->items[1].field->getText(), "");
    EXPECT_EQ(list->items[2].field->getText(), "two\r\nlines\t");
    ASSERT_NE(gweni::gweni_cast<gweni::controls::TextBoxMultiline>(list->items[0].field), nullptr);
    EXPECT_GE(list->items[0].field->getHeight(), 60);
    reveal(list->items[2].field);
    click(list->items[2].field);
    ASSERT_TRUE(m_headless->key("ctrl+end"));
    m_headless->type("!");
    reveal(list->items[0].field);
    click(list->items[0].field);
    ASSERT_TRUE(m_headless->key("ctrl+a"));
    m_headless->type("  ;,\\literal\\n");
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("last  ");
    const std::string exact="  ;,\\literal\\n\nlast  ";
    EXPECT_EQ(config().models()[0].runtimeOptions["sampling"]["dry_sequence_breakers"], nlohmann::json({exact, "", "two\r\nlines\t!"}));
    reveal(list->down[0]);
    click(list->down[0]);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions["sampling"]["dry_sequence_breakers"], nlohmann::json({"", exact, "two\r\nlines\t!"}));
    reveal(list->add);
    click(list->add);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions["sampling"]["dry_sequence_breakers"], nlohmann::json({"", exact, "two\r\nlines\t!", ""}));
    reveal(list->items[0].field);
    shot("runtime-string-list");
    resize(gweni::Point(960, 800));
    reveal(list->items[0].field);
    shot("runtime-string-list-narrow");
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, ListPropertyComposerConfirmsOrCancelsWholeValues)
{
    start("/dashboard/config");
    const nlohmann::json before=config().models()[0].runtimeOptions;
    pick(config().entries()[0].addProperty, "(tensor_split)");
    auto list=config().entries()[0].pendingProperty.list;
    ASSERT_NE(list, nullptr);
    ASSERT_TRUE(list->items.empty());
    reveal(list->add);
    click(list->add);
    frames(2);
    ASSERT_EQ(list->items.size(), 1u);
    reveal(list->items[0].number);
    click(list->items[0].number);
    ASSERT_TRUE(m_headless->key("return"));
    ASSERT_TRUE(m_headless->key("ctrl+a"));
    m_headless->type("-1");
    ASSERT_TRUE(m_headless->key("return"));
    EXPECT_TRUE(config().entries()[0].confirmProperty->isDisabled());
    EXPECT_EQ(config().models()[0].runtimeOptions, before);
    reveal(config().entries()[0].cancelProperty);
    click(config().entries()[0].cancelProperty);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions, before);
    pick(config().entries()[0].addProperty, "(tensor_split)");
    list=config().entries()[0].pendingProperty.list;
    ASSERT_NE(list, nullptr);
    EXPECT_TRUE(config().entries()[0].confirmProperty->isDisabled());
    reveal(list->add);
    click(list->add);
    frames(2);
    reveal(list->remove[0]);
    click(list->remove[0]);
    frames(2);
    EXPECT_FALSE(config().entries()[0].confirmProperty->isDisabled());
    reveal(config().entries()[0].confirmProperty);
    click(config().entries()[0].confirmProperty);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions["tensor_split"], nlohmann::json::array());
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, RegisteredIntegerListsUseItemBoundsAndNullDefaults)
{
    nlohmann::json catalog=loadFixture("runtimeOptions.json");
    catalog["runtime_options"].push_back({{"name", "future_counts"}, {"group", "sampling"},
        {"label", "Future counts"}, {"type", "array"}, {"items", "integer"},
        {"minimum", 2}, {"maximum", 9}, {"default", nullptr}});
    m_data.setJson("/api/runtime-options", catalog);
    start("/dashboard/config");
    const auto before=config().models()[0].runtimeOptions;
    pick(config().entries()[0].addProperty, "(sampling.future_counts)");
    const auto list=config().entries()[0].pendingProperty.list;
    ASSERT_NE(list, nullptr);
    EXPECT_TRUE(config().entries()[0].confirmProperty->isDisabled());
    reveal(list->add);
    click(list->add);
    frames(2);
    ASSERT_EQ(list->items.size(), 1u);
    EXPECT_TRUE(list->items[0].number->isInteger());
    EXPECT_EQ(list->items[0].number->getMin(), 2);
    EXPECT_EQ(list->items[0].number->getMax(), 9);
    EXPECT_EQ(list->items[0].number->getNumber(), 2);
    for(const std::string &invalid:{"1", "10", "2.5", "nan"})
    {
        reveal(list->items[0].number);
        click(list->items[0].number);
        ASSERT_TRUE(m_headless->key("return"));
        ASSERT_TRUE(m_headless->key("ctrl+a"));
        m_headless->type(invalid);
        ASSERT_TRUE(m_headless->key("return"));
        EXPECT_TRUE(config().entries()[0].confirmProperty->isDisabled())<<invalid;
        EXPECT_FALSE(list->items[0].error->getText().empty())<<invalid;
        EXPECT_EQ(config().models()[0].runtimeOptions, before);
        ASSERT_TRUE(m_headless->key("escape"));
    }
    reveal(list->items[0].number);
    click(list->items[0].number);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("7");
    ASSERT_TRUE(m_headless->key("return"));
    EXPECT_FALSE(config().entries()[0].confirmProperty->isDisabled());
    reveal(config().entries()[0].confirmProperty);
    click(config().entries()[0].confirmProperty);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions["sampling"]["future_counts"], nlohmann::json({7}));
    EXPECT_TRUE(writes().empty());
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
            EXPECT_FALSE(entry.runtimeRows.empty());
            EXPECT_TRUE(entry.addProperty->isDisabled());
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

TEST_F(ConfigTest, RebuiltPropertyComposerIgnoresDelayedInvalidEditorFeedback)
{
    start("/dashboard/config");
    pick(config().entries()[0].addProperty, "(n_gpu_layers)");
    auto *old=config().entries()[0].pendingProperty.number;
    ASSERT_NE(old, nullptr);
    reveal(old);
    click(old);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("invalid");
    const auto before=config().configBody();
    config().updateHardware(loadFixture("hardware.json"));
    // delayedDelete keeps the old focused control alive until the next frame.
    old->beginEdit();
    old->getEditBox()->setText("invalid");
    old->commitEdit();
    frames(2);
    ASSERT_NE(config().entries()[0].confirmProperty, nullptr);
    EXPECT_FALSE(config().entries()[0].confirmProperty->isDisabled());
    EXPECT_EQ(config().configBody(), before);
    reveal(config().entries()[0].confirmProperty);
    click(config().entries()[0].confirmProperty);
    EXPECT_TRUE(config().models()[0].runtimeOptions.contains("n_gpu_layers"));
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, UnavailableCatalogDisablesAddingAndRetainsThePendingDraftUntilRetry)
{
    start("/dashboard/config");
    pick(config().entries()[0].addProperty, "(reasoning_budget)");
    numberText(config().entries()[0].pendingProperty.number, "12345");
    const auto before=config().configBody();
    config().updateCatalog(nlohmann::json::object());
    ASSERT_NE(config().entries()[0].runtimeNote, nullptr);
    EXPECT_EQ(config().entries()[0].runtimeNote->getText(),
        "The runtime options are unavailable: the reply has no runtime_options list");
    EXPECT_TRUE(config().entries()[0].addProperty->isDisabled());
    ASSERT_NE(config().entries()[0].confirmProperty, nullptr);
    EXPECT_TRUE(config().entries()[0].confirmProperty->isDisabled());
    reveal(config().entries()[0].runtimeNote);
    shot("catalog-unavailable-retained");
    config().load();
    frames(2);
    EXPECT_EQ(m_data.count("/api/server/config"), 1u);
    EXPECT_EQ(m_data.count("/api/runtime-options"), 2u);
    EXPECT_EQ(config().configBody(), before);
    ASSERT_NE(config().entries()[0].pendingProperty.number, nullptr);
    EXPECT_EQ(config().entries()[0].pendingProperty.number->getText(), "12345");
    EXPECT_FALSE(config().entries()[0].confirmProperty->isDisabled());
    config().updateCatalog({{"runtime_options", nlohmann::json::array()}});
    EXPECT_TRUE(config().entries()[0].addProperty->isDisabled());
    EXPECT_EQ(config().entries()[0].confirmProperty, nullptr);
    EXPECT_EQ(config().configBody(), before);
    config().updateCatalog(loadFixture("runtimeOptions.json"));
    ASSERT_NE(config().entries()[0].pendingProperty.number, nullptr);
    EXPECT_EQ(config().entries()[0].pendingProperty.number->getText(), "12345");
    reveal(config().entries()[0].confirmProperty);
    click(config().entries()[0].confirmProperty);
    EXPECT_EQ(config().models()[0].runtimeOptions["reasoning_budget"], 12345);
    EXPECT_TRUE(writes().empty());
}

TEST_F(ConfigTest, RuntimeEditorsFollowTheSurvivorAcrossRemovalAndHeldAuxiliaryReplies)
{
    start("/dashboard");
    m_data.hold(true);
    click(m_app->tabButton(Tab::Config));
    ASSERT_GE(m_data.heldCount(), 5u);
    m_data.answerHeld(1); // server config before any metadata
    const uint64_t survivor=config().models()[1].id;
    reveal(config().entries()[0].remove);
    click(config().entries()[0].remove);
    m_data.answerHeld(0); // runtime metadata after the structural edit
    EXPECT_EQ(config().models()[0].id, survivor);
    ASSERT_EQ(config().entries().size(), 1u);
    auto *old=config().entries()[0].runtimeRows.at("reasoning_budget").number;
    numberText(old, "12345");
    reveal(old);
    const gweni::Point at=old->localPosToCanvas(gweni::Point(old->getWidth()/2, old->getHeight()/2));
    m_headless->press(at.x, at.y);
    m_headless->move(at.x+40, at.y);
    EXPECT_NE(config().models()[0].runtimeOptions["reasoning_budget"], 12345);
    m_data.answerHeld(0); // hardware rebuild; old controls await delayedDelete
    m_headless->key("escape");
    m_headless->release(at.x+40, at.y);
    EXPECT_EQ(config().models()[0].runtimeOptions["reasoning_budget"], 12345);
    frames(2);
    auto *current=config().entries()[0].runtimeRows.at("reasoning_budget").number;
    reveal(current);
    click(current);
    ASSERT_TRUE(m_headless->key("return"));
    m_headless->type("23457");
    ASSERT_TRUE(m_headless->key("return"));
    m_data.answerHeld(0); // Vulkan options
    m_data.answerHeld(0); // CUDA options
    EXPECT_EQ(config().models()[0].id, survivor);
    EXPECT_EQ(config().models()[0].runtimeOptions["reasoning_budget"], 23457);
    current=config().entries()[0].runtimeRows.at("reasoning_budget").number;
    reveal(current);
    const gweni::Point atCatalog=current->localPosToCanvas(gweni::Point(current->getWidth()/2, current->getHeight()/2));
    m_headless->press(atCatalog.x, atCatalog.y);
    m_headless->move(atCatalog.x+40, atCatalog.y);
    EXPECT_NE(config().models()[0].runtimeOptions["reasoning_budget"], 23457);
    config().updateCatalog({{"runtime_options", nlohmann::json::array()}});
    m_headless->key("escape");
    m_headless->release(atCatalog.x+40, atCatalog.y);
    EXPECT_EQ(config().models()[0].runtimeOptions["reasoning_budget"], 23457);
    config().updateCatalog(loadFixture("runtimeOptions.json"));
    EXPECT_EQ(config().entries()[0].runtimeRows.at("reasoning_budget").number->getNumber(), 23457);
    pick(config().entries()[0].addProperty, "(tensor_split)");
    reveal(config().entries()[0].cancelProperty);
    click(config().entries()[0].cancelProperty);
    EXPECT_FALSE(config().models()[0].runtimeOptions.contains("tensor_split"));
    // Model removal retains its established unload/save behavior. Property edits
    // made while those replies wait must not enqueue another write.
    EXPECT_EQ(writes(), std::vector<std::string>({"POST /api/models/gpt-oss-120b/unload"}));
    m_data.hold(false);
    while(m_data.heldCount())
        m_data.answerHeld(0);
    EXPECT_EQ(config().models()[0].runtimeOptions["reasoning_budget"], 23457);
}

TEST_F(ConfigTest, ExplicitPropertyWidgetsSaveLoadAndReopenWithoutNormalizingUnknownValues)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    nlohmann::json expected={{"flash_attn", false}, {"n_gpu_layers", 0}, {"reasoning_budget", -1},
        {"chat_template", ""}, {"tensor_split", nlohmann::json::array()},
        {"sampling", {{"temperature", 0.8}, {"dry_sequence_breakers", {"", " ;,\\\r\n\t "}},
            {"future", {{"raw", {nullptr, false, 0, ""}}}}}},
        {"speculative", {{"future", {1, "exact"}}}}, {"unknown", nlohmann::json::object()}};
    saved["startup_models"][0]["runtime_options"]=expected;
    m_data.setJson("/api/server/config", saved);
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT");
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    reveal(config().entries()[0].runtimeRows.at("flash_attn").check);
    click(config().entries()[0].runtimeRows.at("flash_attn").check);
    expected["flash_attn"]=true;
    addProperty(0, "kv_cache_type_k");
    expected["kv_cache_type_k"]="f16";
    reveal(config().entries()[0].runtimeRows.at("speculative.future").remove);
    click(config().entries()[0].runtimeRows.at("speculative.future").remove);
    expected.erase("speculative");
    EXPECT_TRUE(writes().empty());
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    reveal(config().entries()[0].save);
    click(config().entries()[0].save);
    ASSERT_NE(lastBody("PUT", "/api/server/config"), nullptr);
    ASSERT_NE(lastBody("POST", "/api/models/gpt-oss-120b/load"), nullptr);
    const nlohmann::json persisted=*lastBody("PUT", "/api/server/config");
    EXPECT_EQ(persisted["startup_models"][0]["runtime_options"], expected);
    EXPECT_EQ((*lastBody("POST", "/api/models/gpt-oss-120b/load"))["runtime_options"], expected);
    EXPECT_EQ(persisted["startup_models"][1]["runtime_options"], saved["startup_models"][1]["runtime_options"]);
    config().updateConfig(persisted);
    frames(2);
    EXPECT_EQ(config().models()[0].runtimeOptions, expected);
    EXPECT_EQ(config().configBody()["startup_models"][0]["runtime_options"], expected);
    EXPECT_FALSE(config().entries()[0].runtimeRows.at("sampling.future").supported);
    EXPECT_EQ(config().entries()[0].runtimeRows.at("tensor_split").list->items.size(), 0u);
    EXPECT_EQ(config().entries()[0].runtimeFields.at("chat_template")->getText(), "");
    EXPECT_EQ(config().entries()[0].runtimeRows.count("speculative.future"), 0u);
}

TEST_F(ConfigTest, HeldSaveUsesOneOverrideSnapshotWhileNewWidgetEditsStayInTheDraft)
{
    ok("/api/models/config", "PUT");
    ok("/api/server/config", "PUT");
    ok("/api/models/gpt-oss-120b/load", "POST", {{"status", "loaded"}});
    start("/dashboard/config");
    const auto snapshot=config().models()[0].runtimeOptions;
    m_data.hold(true);
    reveal(config().entries()[0].save);
    click(config().entries()[0].save);
    ASSERT_EQ(m_data.heldCount(), 1u);
    reveal(config().entries()[0].runtimeRows.at("flash_attn").check);
    click(config().entries()[0].runtimeRows.at("flash_attn").check);
    EXPECT_EQ(config().models()[0].runtimeOptions["flash_attn"], false);
    EXPECT_EQ(writes(), std::vector<std::string>({"PUT /api/models/config"}));
    m_data.answerHeld(0);
    ASSERT_NE(lastBody("PUT", "/api/server/config"), nullptr);
    EXPECT_EQ((*lastBody("PUT", "/api/server/config"))["startup_models"][0]["runtime_options"], snapshot);
    m_data.hold(false);
    while(m_data.heldCount())
        m_data.answerHeld(0);
    ASSERT_NE(lastBody("POST", "/api/models/gpt-oss-120b/load"), nullptr);
    EXPECT_EQ((*lastBody("POST", "/api/models/gpt-oss-120b/load"))["runtime_options"], snapshot);
    EXPECT_EQ(config().models()[0].runtimeOptions["flash_attn"], false);
    EXPECT_EQ(config().entries()[0].status->getText(), "Model loaded successfully.");
    EXPECT_FALSE(config().entries()[0].save->isDisabled());
}

TEST_F(ConfigTest, RuntimeOptionsShot)
{
    start("/dashboard/config");
    frames(2);
    gweni::controls::Base *anchor=config().entries()[0].runtimeRows.at("flash_attn").editor->getParent();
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
    addProperty(0, "sampling.samplers");
    config().scroll()->setVerticalScrollOffset(0);
    frames(2);
    gweni::controls::Base *anchor=config().entries()[0].runtimeRows.at("sampling.samplers").editor->getParent();
    const int top=anchor->localPosToCanvas(gweni::Point(0, 0)).y-config().scroll()->localPosToCanvas(gweni::Point(0, 0)).y;
    config().scroll()->setVerticalScrollOffset(top-60);
    frames(4);
    shot("runtime-options-after-sampling");
}

TEST_F(ConfigTest, RemoveReasoningBudgetDeletesTheKey)
{
    start("/dashboard/config");
    reveal(config().entries()[1].runtimeRows.at("reasoning_budget").remove);
    click(config().entries()[1].runtimeRows.at("reasoning_budget").remove);
    frames(2);

    const nlohmann::json options=config().configBody()["startup_models"][1]["runtime_options"];
    EXPECT_FALSE(options.contains("reasoning_budget"))<<options.dump();
}

TEST_F(ConfigTest, AnArbitraryReasoningBudgetShowsAsItselfAndIsKept)
{
    nlohmann::json saved=loadFixture("serverConfig.json");
    saved["startup_models"][1]["runtime_options"]["reasoning_budget"]=2000;
    m_data.setJson("/api/server/config", saved);
    start("/dashboard/config");

    gweni::controls::DragNumber *budget=config().entries()[1].runtimeRows.at("reasoning_budget").number;
    EXPECT_EQ(budget->getNumber(), 2000);
    EXPECT_TRUE(budget->isInteger());
    // an unrelated edit on the same entry keeps it
    addProperty(1, "kv_cache_type_v");
    pick(config().entries()[1].runtimeChoices.at("kv_cache_type_v"), "f16");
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

namespace
{

nlohmann::json serverSettings()
{
    return nlohmann::json::array({
        {{"key", "session_cache_ram_mb"}, {"group", "Memory"}, {"label", "Prompt cache in host RAM, MiB (0: off)"}, {"type", "integer"},
            {"default", 0}, {"value", 512}, {"applies", "now"}, {"minimum", 0}, {"in_use", "512 MiB, 100 MiB held in 3 entries"},
            {"restart_pending", false}},
        {{"key", "storage.cleanup_enabled"}, {"group", "Downloads and storage"}, {"label", "Delete models that go unused"}, {"type", "flag"},
            {"default", true}, {"value", true}, {"applies", "now"}, {"in_use", "yes"}, {"restart_pending", false}},
        {{"key", "logging.level"}, {"group", "Logging"}, {"label", "Log level"}, {"type", "choice"}, {"default", "info"}, {"value", "info"},
            {"applies", "now"}, {"choices", {"trace", "debug", "info", "warn", "error"}}, {"in_use", "info"}, {"restart_pending", false}},
        {{"key", "port"}, {"group", "Network"}, {"label", "Port"}, {"type", "integer"}, {"default", 8080}, {"value", 8081},
            {"applies", "restart"}, {"minimum", 1}, {"maximum", 65535}, {"in_use", "8080"}, {"restart_pending", true}},
        {{"key", "models_dir"}, {"group", "Paths"}, {"label", "Model files directory"}, {"type", "text"}, {"default", "/models"},
            {"value", "/models"}, {"applies", "restart"}, {"in_use", "/models"}, {"restart_pending", false}}
    });
}

}//namespace

TEST_F(DashboardTest, TheServerSettingsCardShowsEachSettingAndWhatIsInUse)
{
    nlohmann::json config=loadFixture("serverConfig.json");
    config["settings"]=serverSettings();
    m_data.setJson("/api/server/config", config);
    resize(gweni::Point(1280, 2400));
    start("/dashboard/config");
    arbiterAI::dashboard::ServerSettingsCard &settings=m_app->config().serverSettings();

    auto *cache=dynamic_cast<gweni::controls::TextBox *>(settings.editor("session_cache_ram_mb"));
    ASSERT_NE(cache, nullptr);
    EXPECT_EQ(cache->getText(), "512");
    EXPECT_EQ(settings.inUse("session_cache_ram_mb"), "now: 512 MiB, 100 MiB held in 3 entries");
    auto *cleanup=dynamic_cast<gweni::controls::CheckBox *>(settings.editor("storage.cleanup_enabled"));
    ASSERT_NE(cleanup, nullptr);
    EXPECT_TRUE(cleanup->isChecked());
    auto *port=dynamic_cast<gweni::controls::TextBox *>(settings.editor("port"));
    ASSERT_NE(port, nullptr);
    EXPECT_EQ(port->getText(), "8081");
    EXPECT_EQ(settings.inUse("port"), "restart to use; running with 8080");
    EXPECT_EQ(settings.inUse("models_dir"), "after a restart; running with /models");
    EXPECT_FALSE(settings.saveButton()->isDisabled());

    frames(4);
    shot("config-server-settings");
}

TEST_F(DashboardTest, SavingServerSettingsPutsOnlyTheChangedOnes)
{
    nlohmann::json config=loadFixture("serverConfig.json");
    config["settings"]=serverSettings();
    m_data.setJson("/api/server/config", config);
    nlohmann::json saved=config;
    saved["settings"][0]["value"]=2048;
    saved["settings"][0]["in_use"]="2.0 GiB, 0 MiB held in 0 entries";
    saved["settings"][3]["value"]=8082;
    m_data.setJson("/api/server/config", saved, "PUT");
    resize(gweni::Point(1280, 2400));
    start("/dashboard/config");
    arbiterAI::dashboard::ServerSettingsCard &settings=m_app->config().serverSettings();

    dynamic_cast<gweni::controls::TextBox *>(settings.editor("session_cache_ram_mb"))->setText("2048");
    dynamic_cast<gweni::controls::TextBox *>(settings.editor("port"))->setText("8082");
    frames(2);
    click(settings.saveButton());

    ASSERT_EQ(m_data.count("/api/server/config", "PUT"), 1u);
    nlohmann::json body;
    for(const auto &request:m_data.requests())
    {
        if(request.method=="PUT")
            body=request.body;
    }
    EXPECT_EQ(body, (nlohmann::json{{"settings", {{"session_cache_ram_mb", 2048}, {"port", 8082}}}}));
    EXPECT_EQ(settings.message(), "Saved; restart the server for: Port");
    EXPECT_EQ(settings.inUse("session_cache_ram_mb"), "now: 2.0 GiB, 0 MiB held in 0 entries");
}

TEST_F(DashboardTest, SavingOnlyLiveServerSettingsSaysTheyAreInUse)
{
    nlohmann::json config=loadFixture("serverConfig.json");
    config["settings"]=serverSettings();
    m_data.setJson("/api/server/config", config);
    m_data.setJson("/api/server/config", config, "PUT");
    resize(gweni::Point(1280, 2400));
    start("/dashboard/config");
    arbiterAI::dashboard::ServerSettingsCard &settings=m_app->config().serverSettings();

    dynamic_cast<gweni::controls::CheckBox *>(settings.editor("storage.cleanup_enabled"))->setChecked(false);
    frames(2);
    click(settings.saveButton());

    ASSERT_EQ(m_data.count("/api/server/config", "PUT"), 1u);
    nlohmann::json body;
    for(const auto &request:m_data.requests())
    {
        if(request.method=="PUT")
            body=request.body;
    }
    EXPECT_EQ(body, (nlohmann::json{{"settings", {{"storage.cleanup_enabled", false}}}}));
    EXPECT_EQ(settings.message(), "Saved; in use now");
}

TEST_F(DashboardTest, AServerSettingOutsideItsLimitsIsNotSaved)
{
    nlohmann::json config=loadFixture("serverConfig.json");
    config["settings"]=serverSettings();
    m_data.setJson("/api/server/config", config);
    resize(gweni::Point(1280, 2400));
    start("/dashboard/config");
    arbiterAI::dashboard::ServerSettingsCard &settings=m_app->config().serverSettings();

    dynamic_cast<gweni::controls::TextBox *>(settings.editor("port"))->setText("70000");
    frames(2);
    click(settings.saveButton());
    EXPECT_EQ(m_data.count("/api/server/config", "PUT"), 0u);
    EXPECT_EQ(settings.message(), "Port: at least 1 and at most 65535");

    dynamic_cast<gweni::controls::TextBox *>(settings.editor("port"))->setText("");
    click(settings.saveButton());
    EXPECT_EQ(m_data.count("/api/server/config", "PUT"), 0u);
    EXPECT_EQ(settings.message(), "Port: a whole number, please");

    dynamic_cast<gweni::controls::TextBox *>(settings.editor("port"))->setText("8081");
    click(settings.saveButton());
    EXPECT_EQ(m_data.count("/api/server/config", "PUT"), 0u);
    EXPECT_EQ(settings.message(), "Nothing changed");
}

TEST_F(DashboardTest, AServerThatDoesNotReportItsSettingsShowsNoForm)
{
    m_data.setJson("/api/server/config", loadFixture("serverConfig.json"));
    start("/dashboard/config");
    arbiterAI::dashboard::ServerSettingsCard &settings=m_app->config().serverSettings();

    EXPECT_EQ(settings.editor("port"), nullptr);
    EXPECT_TRUE(settings.saveButton()->isDisabled());
}
