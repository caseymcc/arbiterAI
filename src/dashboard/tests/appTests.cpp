#include "dashboardTest.h"
#include "panels/widgets.h"

#include <filesystem>

namespace palette=arbiterAI::dashboard::palette;

namespace
{

gweni::controls::Label *findLabel(gweni::controls::Base *parent, const std::string &text)
{
    if(auto *label=gweni::gweni_cast<gweni::controls::Label>(parent))
    {
        if(label->getText()==text)
            return label;
    }
    for(gweni::controls::Base *child:parent->getChildren())
    {
        if(gweni::controls::Label *label=findLabel(child, text))
            return label;
    }
    return nullptr;
}

}//namespace

using arbiterAI::dashboard::Route;
using arbiterAI::dashboard::Tab;
using arbiterAI::dashboard::routeForUrl;

TEST(Route, TabFromThePath)
{
    EXPECT_EQ(routeForUrl("/dashboard").tab, Tab::Overview);
    EXPECT_EQ(routeForUrl("/dashboard/").tab, Tab::Overview);
    EXPECT_EQ(routeForUrl("/dashboard/storage").tab, Tab::Storage);
    EXPECT_EQ(routeForUrl("/dashboard/config?x=1#y").tab, Tab::Config);
    EXPECT_EQ(routeForUrl("http://host:8080/dashboard/storage").tab, Tab::Storage);

    Route logs=routeForUrl("/dashboard/logs");
    EXPECT_EQ(logs.tab, Tab::Overview);
    EXPECT_TRUE(logs.logs);
    EXPECT_FALSE(routeForUrl("/dashboard").logs);
}

TEST(Route, EachTabHasItsPath)
{
    EXPECT_EQ(arbiterAI::dashboard::pathForTab(Tab::Overview), "/dashboard");
    EXPECT_EQ(arbiterAI::dashboard::pathForTab(Tab::Storage), "/dashboard/storage");
    EXPECT_EQ(arbiterAI::dashboard::pathForTab(Tab::Config), "/dashboard/config");
    // another page's path is the Overview
    EXPECT_EQ(routeForUrl("/elsewhere/storage").tab, Tab::Overview);
}

TEST_F(DashboardTest, ShowsTheServerVersion)
{
    start();
    EXPECT_EQ(m_app->version(), "v0.1.15   llama.cpp b9204");
}

TEST_F(DashboardTest, ShowsStatsFromTheServer)
{
    start();
    EXPECT_TRUE(m_app->connected());
    EXPECT_EQ(m_app->status(), "Connected");
    EXPECT_EQ(m_app->overview().stat("Prompt Speed"), "812.5 t/s");
    EXPECT_EQ(m_app->overview().stat("Generation Speed"), "41.8 t/s");
    EXPECT_EQ(m_app->overview().stat("Active Requests"), "2");
}

TEST_F(DashboardTest, FirstHeldStatsConnectsFromAMutedConnectingHeader)
{
    m_data.hold(true);
    start();
    shot("initial-connection");
    EXPECT_FALSE(m_app->connected());
    EXPECT_EQ(m_app->status(), "Connecting...");
    gweni::controls::Label *status=findLabel(m_headless->canvas(), m_app->status());
    ASSERT_NE(status, nullptr);
    EXPECT_TRUE(status->getTextColor()==palette::muted);

    m_data.hold(false);
    while(m_data.heldCount())
        m_data.answerHeld(0);
    EXPECT_TRUE(m_app->connected());
    EXPECT_EQ(m_app->status(), "Connected");
    EXPECT_TRUE(status->getTextColor()==palette::good);
    EXPECT_EQ(m_data.count("/api/stats"), 1u);
}

TEST_F(DashboardTest, FirstHeldStatsFailureDisconnectsThenRecoversAndRefetchesVersion)
{
    m_data.setFailure("/api/stats", 503, "server is starting");
    m_data.hold(true);
    start();
    EXPECT_FALSE(m_app->connected());
    EXPECT_EQ(m_app->status(), "Connecting...");
    gweni::controls::Label *status=findLabel(m_headless->canvas(), m_app->status());
    ASSERT_NE(status, nullptr);
    EXPECT_TRUE(status->getTextColor()==palette::muted);

    m_data.hold(false);
    while(m_data.heldCount())
        m_data.answerHeld(0);
    EXPECT_FALSE(m_app->connected());
    EXPECT_EQ(m_app->status(), "Disconnected: server is starting");
    EXPECT_TRUE(status->getTextColor()==palette::bad);

    m_data.setJson("/api/stats", loadFixture("stats.json"));
    frames(125);
    EXPECT_TRUE(m_app->connected());
    EXPECT_EQ(m_app->status(), "Connected");
    EXPECT_TRUE(status->getTextColor()==palette::good);
    EXPECT_EQ(m_data.count("/api/version"), 1u);

    m_data.setFailure("/api/stats", 503, "server is restarting");
    frames(120);
    EXPECT_FALSE(m_app->connected());
    EXPECT_EQ(m_app->status(), "Disconnected: server is restarting");
    EXPECT_TRUE(status->getTextColor()==palette::bad);
    nlohmann::json version=loadFixture("version.json");
    version["version"]="0.1.16";
    m_data.setJson("/api/version", version);
    m_data.setJson("/api/stats", loadFixture("stats.json"));
    frames(120);
    EXPECT_TRUE(m_app->connected());
    EXPECT_TRUE(status->getTextColor()==palette::good);
    frames(120);
    EXPECT_EQ(m_data.count("/api/version"), 2u);
    EXPECT_EQ(m_app->version(), "v0.1.16   llama.cpp b9204");
}

TEST_F(DashboardTest, PollsEveryTwoSeconds)
{
    start();
    EXPECT_EQ(m_data.count("/api/stats"), 1u);
    frames(60);
    EXPECT_EQ(m_data.count("/api/stats"), 1u);
    frames(65);
    EXPECT_EQ(m_data.count("/api/stats"), 2u);
    frames(120);
    EXPECT_EQ(m_data.count("/api/stats"), 3u);
    // the version is asked for once it has arrived
    EXPECT_EQ(m_data.count("/api/version"), 1u);
}

TEST_F(DashboardTest, ConfigPollRetriesAuxiliariesWithoutReloadingEditedConfig)
{
    const std::string path="/api/server/startup-options?accelerator=vulkan";
    m_data.setFailure(path, 503, "restarting");
    start("/dashboard/config");
    EXPECT_FALSE(m_app->config().loaded());
    EXPECT_FALSE(m_app->config().addButton()->isDisabled());
    m_app->config().setContextSize(0, 8192);
    auto *check=m_app->config().entries()[0].runtimeRows.at("flash_attn").check;
    m_app->config().scroll()->setVerticalScrollOffset(
        check->localPosToCanvas(gweni::Point(0, 0)).y-160);
    frames(2);
    click(check);
    const nlohmann::json overrides=m_app->config().models()[0].runtimeOptions;
    ASSERT_EQ(overrides["flash_attn"], false);
    frames(125);
    EXPECT_EQ(m_data.count(path), 2u);
    EXPECT_EQ(m_data.count("/api/server/config"), 1u);
    m_data.setJson(path, loadFixture("startupOptionsVulkan.json"));
    frames(120);
    EXPECT_TRUE(m_app->config().loaded());
    EXPECT_EQ(m_data.count(path), 3u);
    EXPECT_EQ(m_app->config().models()[0].contextSize, 8192);
    EXPECT_EQ(m_app->config().models()[0].runtimeOptions, overrides);
    EXPECT_FALSE(m_app->config().entries()[0].runtimeRows.at("flash_attn").check->isChecked());
    gweni::controls::HorizontalSlider *slider=m_app->config().entries()[0].context;
    frames(240);
    EXPECT_EQ(m_data.count(path), 3u);
    EXPECT_EQ(m_data.count("/api/server/config"), 1u);
    EXPECT_EQ(m_app->config().entries()[0].context, slider);
}

TEST_F(DashboardTest, NewStatsReplaceTheOldOnTheNextPoll)
{
    start();
    nlohmann::json stats=loadFixture("stats.json");
    stats["active_requests"]=7;
    m_data.setJson("/api/stats", stats);
    frames(125);
    EXPECT_EQ(m_app->overview().stat("Active Requests"), "7");
}

TEST_F(DashboardTest, ActiveRequestsAdvanceThroughSuccessiveTimerPolls)
{
    const std::string path="/api/scheduler/jobs";
    nlohmann::json jobs=loadFixture("jobs.json");
    jobs[0]["stage"]="waiting";
    jobs[0]["completion_tokens"]=0;
    for(const char *field:{"prompt_tokens_per_second", "generation_tokens_per_second", "latency_ms"})
        jobs[0].erase(field); // older servers
    m_data.setJson(path, jobs);
    start();
    auto cell=[&](int row, int column) { return m_app->overview().jobsTable()->getRow(row)->getCellText(column); };
    auto expectMetrics=[&](const std::string &output, const std::string &prompt, const std::string &generation, const std::string &latency)
    {
        ASSERT_EQ(m_app->overview().jobsTable()->rowCount(), 2);
        EXPECT_EQ(cell(0, 4), output);
        EXPECT_EQ(cell(0, 5), prompt);
        EXPECT_EQ(cell(0, 6), generation);
        EXPECT_EQ(cell(0, 7), latency);
        EXPECT_EQ(cell(1, 0), "#114");
        EXPECT_EQ(cell(1, 4), "0");
        EXPECT_EQ(cell(1, 5), "-");
        EXPECT_EQ(cell(1, 6), "-");
        EXPECT_EQ(cell(1, 7), "-");
    };
    expectMetrics("0", "-", "-", "-");
    EXPECT_EQ(cell(0, 2), "Waiting");
    frames(60);
    EXPECT_EQ(m_data.count(path), 1u);

    jobs[0]["stage"]="inferring"; // slot acquired, prefill still active
    jobs[0]["latency_ms"]=0.0;
    m_data.setJson(path, jobs);
    frames(65);
    EXPECT_EQ(m_data.count(path), 2u);
    EXPECT_EQ(cell(0, 2), "Inferring");
    expectMetrics("0", "-", "-", "0ms");

    jobs[0]["completion_tokens"]=2;
    jobs[0]["prompt_tokens_per_second"]=1000.0;
    jobs[0]["generation_tokens_per_second"]=4.0;
    jobs[0]["elapsed_ms"]=9000;
    m_data.setJson(path, jobs);
    frames(120);
    EXPECT_EQ(m_data.count(path), 3u);
    expectMetrics("2", "1000.0", "4.0", "0ms");
    EXPECT_EQ(cell(0, 8), "9.0s");

    jobs[0]["completion_tokens"]=6;
    jobs[0]["generation_tokens_per_second"]=3.0;
    jobs[0]["elapsed_ms"]=11000;
    m_data.setJson(path, jobs);
    // A pending response must leave the previous coherent row visible.
    m_data.hold(true);
    frames(120);
    EXPECT_EQ(m_data.count(path), 4u);
    expectMetrics("2", "1000.0", "4.0", "0ms");
    m_data.hold(false);
    while(m_data.heldCount())
        m_data.answerHeld(0);
    expectMetrics("6", "1000.0", "3.0", "0ms");
    EXPECT_EQ(cell(0, 8), "11.0s");

    m_data.setFailure(path, 503, "retry");
    frames(120);
    EXPECT_EQ(m_data.count(path), 5u);
    expectMetrics("6", "1000.0", "3.0", "0ms");
    m_data.setJson(path, nlohmann::json::array({jobs[1]}));
    frames(120);
    EXPECT_EQ(m_data.count(path), 6u);
    ASSERT_EQ(m_app->overview().jobsTable()->rowCount(), 1);
    EXPECT_EQ(cell(0, 0), "#114");
    m_data.setJson(path, nlohmann::json::array());
    frames(120);
    EXPECT_EQ(m_data.count(path), 7u);
    std::string placeholder;
    for(int column=0; column<9; ++column)
        placeholder+=cell(0, column);
    EXPECT_EQ(placeholder, "No active requests");
}

TEST_F(DashboardTest, FailedFetchShowsDisconnectedAndRecovers)
{
    m_data.setFailure("/api/stats", 0, "");
    start();
    EXPECT_FALSE(m_app->connected());
    EXPECT_EQ(m_app->status(), "Disconnected: the server cannot be reached");
    shot("disconnected");

    m_data.setFailure("/api/stats", 503, "server is restarting");
    frames(125);
    EXPECT_EQ(m_app->status(), "Disconnected: server is restarting");

    m_data.setJson("/api/stats", loadFixture("stats.json"));
    frames(120);
    EXPECT_TRUE(m_app->connected());
    EXPECT_EQ(m_app->status(), "Connected");
    EXPECT_EQ(m_app->overview().stat("Prompt Speed"), "812.5 t/s");
}

TEST_F(DashboardTest, VersionIsAskedAgainUntilItArrives)
{
    m_data.setFailure("/api/version", 0, "");
    start();
    EXPECT_EQ(m_app->version(), "");

    m_data.setJson("/api/version", loadFixture("version.json"));
    frames(125);
    EXPECT_EQ(m_app->version(), "v0.1.15   llama.cpp b9204");
    EXPECT_EQ(m_data.count("/api/version"), 2u);
}

TEST_F(DashboardTest, OpensTheTabFromThePath)
{
    start("/dashboard/config");
    EXPECT_EQ(m_app->currentTab(), Tab::Config);
    EXPECT_FALSE(m_app->logPanel().expanded());
    EXPECT_TRUE(m_pushed.empty());
}

TEST_F(DashboardTest, LogsPathExpandsTheLogPanel)
{
    start("/dashboard/logs");
    EXPECT_EQ(m_app->currentTab(), Tab::Overview);
    EXPECT_TRUE(m_app->logPanel().expanded());
    EXPECT_FALSE(m_app->logPanel().body()->hidden());
}

TEST_F(DashboardTest, ClickingATabShowsItAndPushesItsPath)
{
    start("/dashboard");
    click(m_app->tabButton(Tab::Storage));
    EXPECT_EQ(m_app->currentTab(), Tab::Storage);
    ASSERT_EQ(m_pushed.size(), 1u);
    EXPECT_EQ(m_pushed[0], "/dashboard/storage");

    click(m_app->tabButton(Tab::Overview));
    ASSERT_EQ(m_pushed.size(), 2u);
    EXPECT_EQ(m_pushed[1], "/dashboard");
}

TEST_F(DashboardTest, NavigatingShowsTheTabWithoutPushing)
{
    start();
    m_app->navigate("/dashboard/storage");
    EXPECT_EQ(m_app->currentTab(), Tab::Storage);
    m_app->navigate("/dashboard/logs");
    EXPECT_EQ(m_app->currentTab(), Tab::Overview);
    EXPECT_TRUE(m_app->logPanel().expanded());
    EXPECT_TRUE(m_pushed.empty());
}

TEST_F(DashboardTest, LogHeaderFoldsAndUnfoldsThePanel)
{
    start();
    ASSERT_FALSE(m_app->logPanel().expanded());
    click(m_app->logPanel().header());
    EXPECT_TRUE(m_app->logPanel().expanded());
    click(m_app->logPanel().header());
    EXPECT_FALSE(m_app->logPanel().expanded());
}

TEST_F(DashboardTest, WritesAPngPerTab)
{
    start();
    // a few polls of changing speeds, so the chart has lines to show
    nlohmann::json stats=loadFixture("stats.json");
    for(int poll=0; poll<12; ++poll)
    {
        stats["avg_prompt_tokens_per_second"]=600.0+40.0*(poll%5);
        stats["avg_generation_tokens_per_second"]=30.0+3.0*(poll%4);
        m_data.setJson("/api/stats", stats);
        frames(120);
    }
    const std::pair<Tab, const char *> tabs[]={{Tab::Overview, "overview"}, {Tab::Storage, "storage"}, {Tab::Config, "config"}};
    for(const auto &[tab, name]:tabs)
    {
        m_app->selectTab(tab);
        frames(2);
        ASSERT_EQ(m_app->currentTab(), tab);
        std::string path=shot(name);
        ASSERT_TRUE(std::filesystem::exists(path))<<path;
        EXPECT_GT(std::filesystem::file_size(path), 1000u)<<path;
    }
}

TEST_F(DashboardTest, ASelectionWithoutAPressPushesItsPath)
{
    start("/dashboard");
    // as TabButton's arrow keys select the next tab: through the TabControl,
    // with no press of the button
    gweni::controls::TabButton *storage=m_app->tabButton(Tab::Storage);
    gweni::event::Info info(storage);
    info.controlCaller=storage;
    storage->getTabControl()->onTabPressed(info);
    EXPECT_EQ(m_app->currentTab(), Tab::Storage);
    ASSERT_EQ(m_pushed.size(), 1u);
    EXPECT_EQ(m_pushed[0], "/dashboard/storage");
    EXPECT_GE(m_data.count("/api/storage"), 1u);
}

TEST_F(DashboardTest, PressingTheShownTabPushesNothing)
{
    start("/dashboard/storage");
    click(m_app->tabButton(Tab::Storage));
    EXPECT_TRUE(m_pushed.empty());
}

TEST_F(DashboardTest, AStorageLinkAsksForStorageOnce)
{
    start("/dashboard/storage");
    EXPECT_EQ(m_data.count("/api/storage"), 1u);
}

TEST_F(DashboardTest, AVersionThatIsNotAnObjectIsIgnored)
{
    m_data.setJson("/api/version", nlohmann::json::array());
    start();
    EXPECT_EQ(m_app->version(), "");
    EXPECT_TRUE(m_app->connected());
}

class DashboardPollingTest: public DashboardTest, public ::testing::WithParamInterface<Tab>
{
};

TEST_P(DashboardPollingTest, RequestsOnlyTheVisiblePanelsOnLinksEntriesAndPolls)
{
    const std::vector<std::string> paths={
        "/api/stats", "/api/hardware", "/api/stats/history?minutes=5&min_count=10", "/api/stats/swaps",
        "/api/scheduler/jobs", "/api/downloads", "/api/storage", "/api/storage/models",
        "/api/storage/cleanup/preview", "/api/server/config", "/api/runtime-options",
        "/api/server/startup-options?accelerator=vulkan", "/api/server/startup-options?accelerator=cuda"};
    auto expected=[&](Tab tab, bool entry)
    {
        return std::vector<size_t>{
            entry?0u:1u, tab==Tab::Overview || (tab==Tab::Config && entry)?1u:0u,
            tab==Tab::Overview?1u:0u, tab==Tab::Overview?1u:0u, tab==Tab::Overview?1u:0u,
            tab!=Tab::Config?1u:0u, tab==Tab::Storage?1u:0u, tab==Tab::Storage?1u:0u,
            tab==Tab::Storage?1u:0u, 0, 0, 0, 0};
    };
    start(arbiterAI::dashboard::pathForTab(GetParam()));
    std::vector<size_t> initial=expected(GetParam(), false);
    if(GetParam()==Tab::Config)
    {
        initial[1]=1;
        for(size_t i=9; i<paths.size(); ++i)
            initial[i]=1;
    }
    for(size_t i=0; i<paths.size(); ++i)
        EXPECT_EQ(m_data.count(paths[i]), initial[i])<<"initial "<<paths[i];

    auto check=[&](Tab tab, bool entry, const std::function<void()> &action)
    {
        std::vector<size_t> before;
        for(const std::string &path:paths)
            before.push_back(m_data.count(path));
        action();
        const std::vector<size_t> delta=expected(tab, entry);
        for(size_t i=0; i<paths.size(); ++i)
            EXPECT_EQ(m_data.count(paths[i])-before[i], delta[i])<<static_cast<int>(tab)<<" "<<paths[i];
    };
    // Warm all panels, checking each steady-state interval separately.
    for(Tab tab:{GetParam(), Tab::Overview, Tab::Storage, Tab::Config})
    {
        m_app->selectTab(tab);
        frames(2);
        for(int poll=0; poll<2; ++poll)
            check(tab, false, [this]() { frames(120); });
    }
    check(Tab::Overview, true, [this]() { m_app->navigate("/dashboard"); });
    check(Tab::Storage, true, [this]() { m_app->selectTab(Tab::Storage); });
    check(Tab::Config, true, [this]() { m_app->navigate("/dashboard/config"); });
    const size_t requests=m_data.requests().size();
    m_app->navigate("/dashboard/config");
    EXPECT_EQ(m_data.requests().size(), requests);
}

INSTANTIATE_TEST_SUITE_P(DirectLinks, DashboardPollingTest, ::testing::Values(
    Tab::Overview, Tab::Storage, Tab::Config),
    ([](const ::testing::TestParamInfo<Tab> &info)
    {
        return std::vector<std::string>{"Overview", "Storage", "Config"}[static_cast<int>(info.param)];
    }));

TEST_F(DashboardTest, CrossTabOverridesRefreshHardwareAndPreserveConfigEdits)
{
    m_data.setJson("/api/hardware/vram-override", nlohmann::json::object(), "POST");
    m_data.setJson("/api/hardware/vram-override/0", nlohmann::json::object(), "DELETE");
    m_data.setJson("/api/models/config", nlohmann::json::object(), "PUT");
    m_data.setJson("/api/server/config", nlohmann::json::object(), "PUT");
    m_data.setJson("/api/models/gpt-oss-120b/load", nlohmann::json::object(), "POST");
    start("/dashboard/config");
    auto &config=m_app->config();
    config.saveAndLoad(0);
    config.setContextSize(0, 8192);
    config.setRuntimeOption(0, "kv_cache_type_k", "f16");
    config.setDevice(0, 1, true);
    config.setApiFormat(0, "chatml");
    config.setLocked(0, true);
    config.addLoraAdapter(0);
    config.setLoraField(0, config.models()[0].loraAdapters.size()-1, "filename", "edited.gguf");
    const nlohmann::json edited=config.configBody();
    const nlohmann::json adapters=config.models()[0].loraAdapters;
    const uint64_t id=config.models()[0].id;
    const std::string status=config.entries()[0].status->getText();
    const std::string oldFit=config.entries()[0].fit->getText();
    m_app->selectTab(Tab::Overview);
    nlohmann::json hardware=loadFixture("hardware.json");
    hardware["gpus"][0]["vram_total_mb"]=65536;
    hardware["gpus"][0]["vram_free_mb"]=60000;
    hardware["gpus"][0]["vram_overridden"]=true;
    m_data.setJson("/api/hardware", hardware);
    m_app->overview().setVramOverride(0, "65536");
    const size_t before=m_data.count("/api/hardware");
    m_app->navigate("/dashboard/config");
    frames(2);
    config.scroll()->scrollToBottom();
    frames(4);
    shot("cross-tab-override");
    EXPECT_EQ(m_data.count("/api/hardware"), before+1);
    EXPECT_EQ(config.gpuRows()[0].name->getText(), "AMD Radeon Graphics (RADV GFX1151) (Vulkan)  [overridden]");
    EXPECT_EQ(config.gpuRows()[0].memory->getText(), "VRAM: 64.0 GB total  -  Free: 58.6 GB");
    EXPECT_FALSE(config.gpuRows()[0].clearButton->hidden());
    EXPECT_NE(config.entries()[0].devices[0]->label()->getText().find("64.0 GB"), std::string::npos);
    EXPECT_NE(config.entries()[0].fit->getText(), oldFit);
    EXPECT_EQ(config.configBody(), edited);
    EXPECT_EQ(config.models()[0].loraAdapters, adapters);
    EXPECT_TRUE(config.models()[0].loraEdited);
    EXPECT_EQ(config.models()[0].id, id);
    EXPECT_EQ(config.entries()[0].status->getText(), status);
    EXPECT_FALSE(config.entries()[0].save->isDisabled());
    gweni::controls::HorizontalSlider *slider=config.entries()[0].context;
    frames(240);
    EXPECT_EQ(config.entries()[0].context, slider);
    EXPECT_EQ(m_data.count("/api/hardware"), before+1);

    // Clear in Overview also propagates, and every real Config entry refreshes.
    m_app->selectTab(Tab::Overview);
    m_data.setJson("/api/hardware", loadFixture("hardware.json"));
    m_app->overview().clearVramOverride(0);
    m_app->selectTab(Tab::Config);
    EXPECT_TRUE(config.gpuRows()[0].clearButton->hidden());
    m_app->selectTab(Tab::Storage);
    const size_t reentry=m_data.count("/api/hardware");
    m_app->selectTab(Tab::Config);
    EXPECT_EQ(m_data.count("/api/hardware"), reentry+1);
    for(const std::string &path:{"/api/server/config", "/api/runtime-options",
        "/api/server/startup-options?accelerator=vulkan", "/api/server/startup-options?accelerator=cuda"})
        EXPECT_EQ(m_data.count(path), 1u)<<path;
}

TEST_F(DashboardTest, LocalOverrideRefreshRetriesFailuresAndClampsOnlyTheRealLimit)
{
    m_data.setJson("/api/hardware/vram-override", nlohmann::json::object(), "POST");
    m_data.setJson("/api/hardware/vram-override/0", nlohmann::json::object(), "DELETE");
    start("/dashboard/config");
    auto &config=m_app->config();
    const std::string oldMemory=config.gpuRows()[0].memory->getText();
    config.setContextSize(0, 131072);
    const nlohmann::json edited=config.configBody();
    const size_t hardware=m_data.count("/api/hardware");
    m_data.setFailure("/api/hardware", 503, "refresh unavailable");
    config.vram().set(0, "70000");
    EXPECT_FALSE(config.loaded());
    EXPECT_EQ(config.gpuRows()[0].memory->getText(), oldMemory);
    EXPECT_EQ(config.configBody(), edited);
    frames(240);
    EXPECT_EQ(m_data.count("/api/hardware"), hardware+3);
    nlohmann::json refreshed=loadFixture("hardware.json");
    refreshed["gpus"][0]["vram_total_mb"]=70000;
    refreshed["gpus"][0]["vram_overridden"]=true;
    m_data.setJson("/api/hardware", refreshed);
    frames(120);
    EXPECT_TRUE(config.loaded());
    EXPECT_FALSE(config.gpuRows()[0].clearButton->hidden());
    EXPECT_EQ(config.models()[0].contextSize, 38912);
    gweni::controls::HorizontalSlider *slider=config.entries()[0].context;
    frames(240);
    EXPECT_EQ(m_data.count("/api/hardware"), hardware+4);
    EXPECT_EQ(config.entries()[0].context, slider);
    m_data.setJson("/api/hardware", loadFixture("hardware.json"));
    config.vram().clear(0);
    EXPECT_EQ(m_data.count("/api/hardware"), hardware+5);
    EXPECT_TRUE(config.gpuRows()[0].clearButton->hidden());
    m_app->navigate("/dashboard");
    EXPECT_NE(m_app->overview().gpus()[0].memory->getText().find("120.0 GB"), std::string::npos);
    for(const std::string &path:{"/api/server/config", "/api/runtime-options",
        "/api/server/startup-options?accelerator=vulkan", "/api/server/startup-options?accelerator=cuda"})
        EXPECT_EQ(m_data.count(path), 1u)<<path;
}

TEST_F(DashboardTest, OverviewMutationInvalidatesAnOlderHeldConfigRefresh)
{
    m_data.setJson("/api/hardware/vram-override", nlohmann::json::object(), "POST");
    start("/dashboard/config");
    m_app->selectTab(Tab::Storage);
    m_data.hold(true);
    m_app->selectTab(Tab::Config);
    ASSERT_EQ(m_data.heldCount(), 1u);
    m_data.hold(false);
    m_app->selectTab(Tab::Overview);
    nlohmann::json hardware=loadFixture("hardware.json");
    hardware["gpus"][0]["vram_overridden"]=true;
    hardware["gpus"][0]["vram_total_mb"]=65536;
    m_data.setJson("/api/hardware", hardware);
    m_app->overview().setVramOverride(0, "65536");
    const size_t before=m_data.count("/api/hardware");
    m_app->selectTab(Tab::Config);
    EXPECT_FALSE(m_app->config().loaded());
    EXPECT_EQ(m_data.count("/api/hardware"), before);
    m_data.answerHeld(0);
    EXPECT_EQ(m_data.count("/api/hardware"), before+1);
    EXPECT_TRUE(m_app->config().loaded());
    EXPECT_FALSE(m_app->config().gpuRows()[0].clearButton->hidden());
}

TEST_F(DashboardTest, FailedConfigEntryRefreshRetainsControlsAndRetriesWithoutDuplicates)
{
    start("/dashboard/config");
    auto &config=m_app->config();
    config.setContextSize(0, 8192);
    const nlohmann::json edited=config.configBody();
    const std::string memory=config.gpuRows()[0].memory->getText();
    gweni::controls::HorizontalSlider *slider=config.entries()[0].context;
    m_app->selectTab(Tab::Storage);
    m_data.setFailure("/api/hardware", 503, "not ready");
    const size_t hardware=m_data.count("/api/hardware");
    m_app->navigate("/dashboard/config");
    EXPECT_FALSE(config.loaded());
    EXPECT_EQ(m_data.count("/api/hardware"), hardware+1);
    frames(240);
    EXPECT_EQ(m_data.count("/api/hardware"), hardware+3);
    EXPECT_EQ(config.entries()[0].context, slider);
    EXPECT_EQ(config.gpuRows()[0].memory->getText(), memory);
    EXPECT_EQ(config.configBody(), edited);

    m_data.hold(true);
    config.load(); // the failed snapshot is held while the tab keeps polling
    m_data.hold(false);
    const size_t heldHardware=m_data.count("/api/hardware");
    frames(240);
    config.load();
    EXPECT_EQ(m_data.count("/api/hardware"), heldHardware);
    ASSERT_EQ(m_data.heldCount(), 1u);
    m_data.setJson("/api/hardware", loadFixture("hardware.json"));
    m_data.answerHeld(0);
    EXPECT_FALSE(config.loaded()); // held replies are snapshots, still a failure
    EXPECT_EQ(config.entries()[0].context, slider);
    frames(120);
    EXPECT_TRUE(config.loaded());
    EXPECT_EQ(config.configBody(), edited);
    EXPECT_EQ(m_data.count("/api/hardware"), heldHardware+1);
    slider=config.entries()[0].context;
    frames(240);
    EXPECT_EQ(m_data.count("/api/hardware"), heldHardware+1);
    EXPECT_EQ(config.entries()[0].context, slider);
    EXPECT_EQ(m_data.count("/api/server/config"), 1u);
}
