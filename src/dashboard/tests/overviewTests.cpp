#include "dashboardTest.h"
#include "panels/widgets.h"

#include <gweni/controls/textBox.h>
#include <gweni/controls/toast.h>
#include <gweni/platforms/renderers/slotRenderer.h>

using arbiterAI::dashboard::OverviewPanel;
namespace palette=arbiterAI::dashboard::palette;

namespace
{

/// The control named \p name under \p parent, depth first.
gweni::controls::Base *findNamed(gweni::controls::Base *parent, const std::string &name)
{
    for(gweni::controls::Base *child:parent->getChildren())
    {
        if(child->getName()==name)
            return child;
        if(gweni::controls::Base *found=findNamed(child, name))
            return found;
    }
    return nullptr;
}

gweni::controls::Base *cardWithHeading(gweni::controls::Base *parent, const std::string &heading)
{
    if(auto *label=gweni::gweni_cast<gweni::controls::Label>(parent))
    {
        if(label->getText()==heading)
            return label->getParent();
    }
    for(gweni::controls::Base *child:parent->getChildren())
    {
        if(gweni::controls::Base *card=cardWithHeading(child, heading))
            return card;
    }
    return nullptr;
}

std::vector<std::string> rowCells(gweni::controls::DataTable *table, int row)
{
    std::vector<std::string> cells;
    gweni::controls::DataTableRow *tableRow=table->getRow(row);
    if(!tableRow)
        return cells;
    for(int i=0; i<tableRow->getCellCount(); ++i)
        cells.push_back(tableRow->getCellText(i));
    return cells;
}

/// The text of row 0's one filled cell: an empty table's placeholder.
std::string placeholder(gweni::controls::DataTable *table)
{
    std::string shown;
    for(const std::string &cell:rowCells(table, 0))
    {
        if(!cell.empty())
            shown=cell;
    }
    return table->rowCount()==1?shown:std::string();
}

}//namespace

class OverviewTest: public DashboardTest
{
protected:
    OverviewPanel &overview() { return m_app->overview(); }

    /// the toasts' texts, oldest first
    std::vector<std::string> toasts()
    {
        std::vector<std::string> texts;
        for(gweni::controls::Toast *toast:m_headless->canvas()->toasts())
            texts.push_back(toast->getText());
        return texts;
    }
};

class OverviewViewportTest: public OverviewTest, public ::testing::WithParamInterface<int>
{
protected:
    gweni::Point initialSize() const override { return gweni::Point(GetParam(), 800); }

    void populateChart()
    {
        nlohmann::json stats=loadFixture("stats.json");
        for(int poll=0; poll<12; ++poll)
        {
            stats["avg_prompt_tokens_per_second"]=600.0+40.0*(poll%5);
            stats["avg_generation_tokens_per_second"]=30.0+3.0*(poll%4);
            m_data.setJson("/api/stats", stats);
            frames(120);
        }
    }
};

TEST_P(OverviewViewportTest, InitialSizeAndPopulatedEvidence)
{
    start();
    EXPECT_EQ(m_headless->canvas()->getWidth(), GetParam());
    EXPECT_EQ(m_headless->canvas()->getHeight(), 800);
    EXPECT_EQ(m_headless->renderer()->viewRect().w, GetParam());
    RecordProperty("overviewViewportWidth", overview().scroll()->getViewport().w);
    RecordProperty("verticalScrollRange", overview().scroll()->getMaxVerticalScrollOffset());
    populateChart();
    ASSERT_EQ(overview().chart()->getSeriesPoints(0).size(), 13u);
    ASSERT_EQ(overview().chart()->getSeriesPoints(1).size(), 13u);
    const std::string name="overview-"+std::to_string(GetParam());
    shot(name+"-top");
    overview().scroll()->setVerticalScrollOffset(660);
    frames(2);
    EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), 660);
    shot(name+"-middle");
    overview().scroll()->scrollToBottom();
    frames(2);
    EXPECT_GT(overview().scroll()->getVerticalScrollOffset(), 660);
    EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), overview().scroll()->getMaxVerticalScrollOffset());
    shot(name+"-bottom");
}

TEST_P(OverviewViewportTest, ResizeKeepsTheExistingSceneAndUpdates)
{
    start();
    populateChart();
    gweni::controls::Chart *chart=overview().chart();
    const double first=chart->getSeriesPoints(0).front().y;
    const int initialViewport=overview().scroll()->getViewport().w;
    overview().scroll()->setVerticalScrollOffset(200);
    frames(2);
    const gweni::Point sizes[]={{1920, 800}, {640, 800}, {900, 800}, {1280, 800},
        {640, 800}, {GetParam(), 600}, {GetParam(), 800}};
    for(const gweni::Point &size:sizes)
    {
        SCOPED_TRACE(std::to_string(size.x)+"x"+std::to_string(size.y));
        resize(size);
        EXPECT_EQ(m_headless->canvas()->getWidth(), size.x);
        EXPECT_EQ(m_headless->canvas()->getHeight(), size.y);
        EXPECT_EQ(m_headless->renderer()->viewRect().w, size.x);
        EXPECT_EQ(m_headless->renderer()->viewRect().h, size.y);
        EXPECT_EQ(overview().scroll()->getViewport().w-initialViewport, size.x-GetParam());
        EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), 200);
        EXPECT_EQ(overview().chart(), chart);
        EXPECT_EQ(chart->getSeriesPoints(0).size(), 13u);
        EXPECT_EQ(chart->getSeriesPoints(1).size(), 13u);
        EXPECT_DOUBLE_EQ(chart->getSeriesPoints(0).front().y, first);
    }
    nlohmann::json stats=loadFixture("stats.json");
    stats["avg_prompt_tokens_per_second"]=901.0;
    stats["avg_generation_tokens_per_second"]=56.0;
    m_data.setJson("/api/stats", stats);
    frames(120);
    EXPECT_EQ(overview().chart(), chart);
    ASSERT_EQ(chart->getSeriesPoints(0).size(), 14u);
    ASSERT_EQ(chart->getSeriesPoints(1).size(), 14u);
    EXPECT_DOUBLE_EQ(chart->getSeriesPoints(0).back().y, 901.0);
    EXPECT_DOUBLE_EQ(chart->getSeriesPoints(1).back().y, 56.0);
    shot("overview-"+std::to_string(GetParam())+"-resized");
}

// Enabled with --gtest_also_run_disabled_tests to record the missing layout
// against the baseline; enable normally when Overview gains reflow.
TEST_P(OverviewViewportTest, DISABLED_CardsReflowWithinTheOverviewViewport)
{
    start();
    gweni::controls::Base *performance=cardWithHeading(m_headless->canvas(), "PERFORMANCE");
    gweni::controls::Base *memory=cardWithHeading(m_headless->canvas(), "SYSTEM MEMORY");
    gweni::controls::Base *speed=cardWithHeading(m_headless->canvas(), "PROCESSING SPEED OVER TIME");
    gweni::controls::Base *gpus=cardWithHeading(m_headless->canvas(), "GPUS");
    ASSERT_NE(performance, nullptr);
    ASSERT_NE(memory, nullptr);
    ASSERT_NE(speed, nullptr);
    ASSERT_NE(gpus, nullptr);
    const int available=overview().scroll()->getViewport().w;
    const gweni::Point perfPos=performance->localPosToCanvas(gweni::Point());
    const gweni::Point memoryPos=memory->localPosToCanvas(gweni::Point());
    const gweni::Point speedPos=speed->localPosToCanvas(gweni::Point());
    RecordProperty("overviewViewportWidth", available);
    RecordProperty("performanceWidth", performance->getWidth());
    RecordProperty("memoryWidth", memory->getWidth());
    RecordProperty("chartCardWidth", speed->getWidth());
    RecordProperty("performanceY", perfPos.y);
    RecordProperty("memoryY", memoryPos.y);
    RecordProperty("chartCardY", speedPos.y);
    EXPECT_GT(speed->getWidth(), 0);
    if(GetParam()==640)
    {
        EXPECT_GT(memoryPos.y, perfPos.y);
        EXPECT_GT(speedPos.y, memoryPos.y);
        EXPECT_EQ(performance->getWidth()+performance->getMargin().right, available);
        EXPECT_EQ(memory->getWidth()+memory->getMargin().right, available);
    }
    else
    {
        EXPECT_EQ(performance->getWidth(), 360);
        EXPECT_EQ(memory->getWidth(), 360);
        EXPECT_EQ(perfPos.y, memoryPos.y);
        EXPECT_GE(memoryPos.x, perfPos.x+performance->getWidth()+performance->getMargin().right);
        if(GetParam()==900)
            EXPECT_GT(speedPos.y, memoryPos.y);
        else
        {
            EXPECT_EQ(speedPos.y, perfPos.y);
            EXPECT_GE(speed->getWidth(), 360);
        }
    }
    if(GetParam()<=900)
    {
        EXPECT_EQ(speedPos.x, perfPos.x);
        EXPECT_EQ(speed->getWidth()+speed->getMargin().right, available);
    }
    EXPECT_GE(gpus->localPosToCanvas(gweni::Point()).y, speedPos.y+speed->getHeight()+speed->getMargin().bottom);
}

INSTANTIATE_TEST_SUITE_P(Viewports, OverviewViewportTest, ::testing::Values(640, 900, 1280, 1920),
    ([](const ::testing::TestParamInfo<int> &info) { return "Width"+std::to_string(info.param); }));

TEST_F(OverviewTest, PerformanceAndMemoryCardsFromStatsHistoryAndSwaps)
{
    start();
    EXPECT_EQ(overview().stat("Prompt Speed"), "812.5 t/s");
    EXPECT_EQ(overview().stat("Total Inferences"), "12");
    EXPECT_EQ(overview().stat("Model Swaps"), "3");
    EXPECT_EQ(overview().stat("Total RAM"), "121.2 GB");
    EXPECT_EQ(overview().stat("Free RAM"), "57.9 GB");
    EXPECT_EQ(overview().stat("CPU Cores"), "32");
    EXPECT_EQ(overview().stat("CPU Usage"), "2.1%");
    EXPECT_NEAR(overview().cpuBar()->getProgress(), 0.0207f, 0.001f);
}

TEST_F(OverviewTest, ChartHasAPointPerPollForBothSeries)
{
    start();
    nlohmann::json stats=loadFixture("stats.json");
    stats["avg_prompt_tokens_per_second"]=900.0;
    stats["avg_generation_tokens_per_second"]=55.0;
    m_data.setJson("/api/stats", stats);
    frames(125);

    const auto &prompt=overview().chart()->getSeriesPoints(0);
    const auto &generation=overview().chart()->getSeriesPoints(1);
    ASSERT_EQ(prompt.size(), 2u);
    ASSERT_EQ(generation.size(), 2u);
    EXPECT_DOUBLE_EQ(prompt[0].y, 812.5);
    EXPECT_DOUBLE_EQ(prompt[1].y, 900.0);
    EXPECT_DOUBLE_EQ(generation[1].y, 55.0);
    // the newest point is at the right edge
    EXPECT_DOUBLE_EQ(prompt[1].x, static_cast<double>(OverviewPanel::ChartPoints-1));
    EXPECT_DOUBLE_EQ(prompt[0].x, static_cast<double>(OverviewPanel::ChartPoints-2));
}

TEST_F(OverviewTest, ChartShowsZeroWhileIdleAndKeepsTwoMinutes)
{
    start();
    nlohmann::json stats=loadFixture("stats.json");
    stats["active_requests"]=0;
    m_data.setJson("/api/stats", stats);
    frames(125);
    EXPECT_DOUBLE_EQ(overview().chart()->getSeriesPoints(0).back().y, 0.0);
    EXPECT_DOUBLE_EQ(overview().chart()->getSeriesPoints(1).back().y, 0.0);

    for(size_t i=0; i<OverviewPanel::ChartPoints+5; ++i)
        overview().updateStats(stats);
    EXPECT_EQ(overview().chart()->getSeriesPoints(0).size(), OverviewPanel::ChartPoints);
}

TEST_F(OverviewTest, GpusFromHardwareWithHeapsOverridesAndModels)
{
    start();
    const auto &gpus=overview().gpus();
    ASSERT_EQ(gpus.size(), 2u);

    EXPECT_EQ(gpus[0].name->getText(), "AMD Radeon Graphics (RADV GFX1151) (Vulkan)  Unified");
    EXPECT_EQ(gpus[0].memory->getText(), "GPU Memory (unified): 32.8 GB / 120.0 GB");
    EXPECT_NE(gpus[0].memory->getToolTipText().find("Heap 1 [DEVICE_LOCAL]: size 86.7 GB, budget 53.9 GB"), std::string::npos)
        <<gpus[0].memory->getToolTipText();
    EXPECT_EQ(gpus[0].utilization->getText(), "Utilization  N/A (Vulkan)");
    EXPECT_EQ(gpus[0].models->getText(), "gpt-oss-120b 65536MB");
    EXPECT_TRUE(gpus[0].clearButton->hidden());

    EXPECT_EQ(gpus[1].name->getText(), "NVIDIA GeForce RTX 4090 (CUDA)  [VRAM overridden]");
    EXPECT_EQ(gpus[1].memory->getText(), "VRAM: 18.0 GB / 24.0 GB");
    EXPECT_NEAR(gpus[1].memoryBar->getProgress(), 0.75f, 0.001f);
    EXPECT_EQ(gpus[1].utilization->getText(), "Utilization  87%");
    EXPECT_EQ(gpus[1].models->getText(), "llama-3.1-8b 6100MB");
    EXPECT_FALSE(gpus[1].clearButton->hidden());
}

TEST_F(OverviewTest, VramOverridePromptPostsTheValueAndRefreshes)
{
    m_data.setJson("/api/hardware/vram-override", {{"success", true}}, "POST");
    start();
    click(overview().gpus()[0].overrideButton);
    gweni::dialogs::PromptDialog *dialog=overview().vramPrompt();
    ASSERT_NE(dialog, nullptr);
    EXPECT_EQ(dialog->getField()->getText(), "122880");
    shot("overview-vram-prompt");

    const size_t polls=m_data.count("/api/stats");
    dialog->getField()->setText("65536");
    dialog->close(gweni::dialogs::Result::Ok);
    frames(2);

    ASSERT_EQ(m_data.count("/api/hardware/vram-override", "POST"), 1u);
    bool found=false;
    for(const auto &request:m_data.requests())
    {
        if(request.method=="POST" && request.path=="/api/hardware/vram-override")
        {
            EXPECT_EQ(request.body, nlohmann::json({{"gpu_index", 0}, {"vram_mb", 65536}}));
            found=true;
        }
    }
    EXPECT_TRUE(found);
    EXPECT_EQ(m_data.count("/api/stats"), polls+1);
}

TEST_F(OverviewTest, InvalidVramValueWarnsAndPostsNothing)
{
    start();
    overview().setVramOverride(0, "12abc");
    overview().setVramOverride(0, "-5");
    frames(2);
    EXPECT_EQ(m_data.count("/api/hardware/vram-override", "POST"), 0u);
    std::vector<std::string> texts=toasts();
    ASSERT_FALSE(texts.empty());
    EXPECT_EQ(texts.back(), "Invalid value: enter a positive whole number of MB.");
}

TEST_F(OverviewTest, ClearButtonDeletesTheOverride)
{
    start();
    click(overview().gpus()[1].clearButton);
    EXPECT_EQ(m_data.count("/api/hardware/vram-override/1", "DELETE"), 1u);
}

TEST_F(OverviewTest, ModelsTableRowsAndTheirActions)
{
    start();
    gweni::controls::DataTable *models=overview().modelsTable();
    ASSERT_EQ(models->rowCount(), 3);
    std::vector<std::string> first=rowCells(models, 0);
    EXPECT_EQ(first[0], "gpt-oss-120b");
    EXPECT_EQ(first[2], "Loaded");
    EXPECT_EQ(first[3], "32,768");
    EXPECT_EQ(first[4], "131,072");
    EXPECT_EQ(first[5], "0");
    EXPECT_EQ(first[6], "65536");
    EXPECT_EQ(first[8], "Pinned");
    EXPECT_EQ(models->getRow(0)->getCell(6)->getToolTipText(),
        "AMD Radeon Graphics: Model 60000 MB | KV 4096 MB | Compute 1440 MB | 65536 MB total"
        "\nCPU: 512 MB mapped\nGraph splits: 2");
    EXPECT_EQ(rowCells(models, 1)[3], "-");

    // a Loaded, pinned model offers Unload and Unpin; a Ready one Load and Pin
    gweni::controls::Base *loadedActions=models->getRow(0)->getCell(9);
    EXPECT_NE(findNamed(loadedActions, "unload"), nullptr);
    EXPECT_NE(findNamed(loadedActions, "unpin"), nullptr);
    EXPECT_EQ(findNamed(loadedActions, "load"), nullptr);
    gweni::controls::Base *readyActions=models->getRow(1)->getCell(9);
    EXPECT_NE(findNamed(readyActions, "load"), nullptr);
    EXPECT_NE(findNamed(readyActions, "pin"), nullptr);

    gweni::controls::Base *unload=findNamed(loadedActions, "unload");
    ASSERT_NE(unload, nullptr);
    click(unload);
    EXPECT_EQ(m_data.count("/api/models/gpt-oss-120b/unload", "POST"), 1u);
}

TEST_F(OverviewTest, MissingAndEmptyVariantsShowADash)
{
    nlohmann::json stats=loadFixture("stats.json");
    stats["models"][0].erase("variant");
    stats["models"][1]["variant"]="";
    stats["models"][2]["variant"]="Q4_K_M";
    m_data.setJson("/api/stats", stats);
    start();
    EXPECT_EQ(rowCells(overview().modelsTable(), 0)[1], "-");
    EXPECT_EQ(rowCells(overview().modelsTable(), 1)[1], "-");
    EXPECT_EQ(rowCells(overview().modelsTable(), 2)[1], "Q4_K_M");
    shot("overview-variants");
}

TEST_F(OverviewTest, RecurrentAllocationAppearsOnlyWhenPositive)
{
    start();
    // Representative LFM3 iSWA capture: 1041 model + (48+40) KV + 1 RS + 274 compute.
    // Keep the estimate and mapped-memory detail independent of measured totals.
    nlohmann::json stats=loadFixture("stats.json");
    stats["models"][0]["device_allocations"]={
        {"Vulkan0", {
            {"device_name", "Vulkan0"}, {"model_buffer_mb", 1041},
            {"kv_cache_buffer_mb", 88}, {"rs_buffer_mb", 1},
            {"compute_buffer_mb", 274}, {"total_mb", 1404}
        }}
    };
    overview().updateStats(stats);
    frames(2);
    gweni::controls::Base *cell=overview().modelsTable()->getRow(0)->getCell(6);
    EXPECT_EQ(rowCells(overview().modelsTable(), 0)[6], "65536");
    EXPECT_EQ(cell->getToolTipText(),
        "Vulkan0: Model 1041 MB | KV 88 MB | Recurrent state 1 MB | Compute 274 MB | 1404 MB total"
        "\nCPU: 512 MB mapped\nGraph splits: 2");

    for(bool present:{true, false})
    {
        nlohmann::json &allocation=stats["models"][0]["device_allocations"]["Vulkan0"];
        if(present)
            allocation["rs_buffer_mb"]=0;
        else
            allocation.erase("rs_buffer_mb");
        allocation["total_mb"]=1403;
        overview().updateStats(stats);
        frames(2);
        EXPECT_EQ(overview().modelsTable()->getRow(0)->getCell(6)->getToolTipText(),
            "Vulkan0: Model 1041 MB | KV 88 MB | Compute 274 MB | 1403 MB total"
            "\nCPU: 512 MB mapped\nGraph splits: 2")<<(present?"zero RS":"missing RS");
    }
}

// a locked model offers Unlock and no Unload; a Loaded one Lock, a Ready one neither
TEST_F(OverviewTest, ALockedModelOffersUnlockAndNoUnload)
{
    nlohmann::json stats=loadFixture("stats.json");
    start();
    stats["models"][0]["locked"]=true;
    overview().updateStats(stats);
    frames(2);

    gweni::controls::DataTable *models=overview().modelsTable();
    EXPECT_EQ(rowCells(models, 0)[8], "Pinned, Locked");
    gweni::controls::Base *actions=models->getRow(0)->getCell(9);
    EXPECT_EQ(findNamed(actions, "unload"), nullptr);
    EXPECT_EQ(findNamed(actions, "lock"), nullptr);
    EXPECT_EQ(findNamed(models->getRow(1)->getCell(9), "lock"), nullptr);
    gweni::controls::Base *unlock=findNamed(actions, "unlock");
    ASSERT_NE(unlock, nullptr);
    click(unlock);
    EXPECT_EQ(m_data.count("/api/models/gpt-oss-120b/unlock", "POST"), 1u);
}

TEST_F(OverviewTest, SlotsTableShowsEachSlotOfTheLoadedModels)
{
    start();
    gweni::controls::DataTable *slots=overview().slotsTable();
    ASSERT_EQ(slots->rowCount(), 5);
    EXPECT_EQ(rowCells(slots, 0), std::vector<std::string>({"gpt-oss-120b", "#0", "Generating", "#113", "15,646"}));
    EXPECT_EQ(rowCells(slots, 1), std::vector<std::string>({"gpt-oss-120b", "#1", "Prefill", "#115", "2,048"}));
    // an idle slot has no job and keeps its last request's cells
    EXPECT_EQ(rowCells(slots, 2), std::vector<std::string>({"gpt-oss-120b", "#2", "Idle", "-", "1,621"}));
    EXPECT_EQ(rowCells(slots, 4), std::vector<std::string>({"llama-3.1-8b", "#0", "Idle", "-", "0"}));
    EXPECT_TRUE(slots->getRow(0)->getCell(2)->getTextColor()==palette::good);
    EXPECT_TRUE(slots->getRow(2)->getCell(2)->getTextColor()==palette::muted);
}

TEST_F(OverviewTest, LoraTableShowsEachAdapterOfTheLoadedModelsAndItsScale)
{
    start();
    gweni::controls::DataTable *lora=overview().loraTable();
    ASSERT_EQ(lora->rowCount(), 2);
    EXPECT_EQ(rowCells(lora, 0), std::vector<std::string>({"gpt-oss-120b", "#0", "shakespeare", "0.75"}));
    EXPECT_EQ(rowCells(lora, 1), std::vector<std::string>({"gpt-oss-120b", "#1", "sql-assistant", "0 (off)"}));
    EXPECT_TRUE(lora->getRow(0)->getCell(3)->getTextColor()==palette::good);
    EXPECT_TRUE(lora->getRow(1)->getCell(3)->getTextColor()==palette::muted);
}

TEST_F(OverviewTest, ModelActionEncodesTheName)
{
    start();
    overview().modelAction("org/model name", "load");
    EXPECT_EQ(m_data.count("/api/models/org%2Fmodel%20name/load", "POST"), 1u);
}

TEST_F(OverviewTest, FailedModelActionShowsAToast)
{
    m_data.setFailure("/api/models/gpt-oss-120b/unload", 409, "model is busy", "POST");
    start();
    overview().modelAction("gpt-oss-120b", "unload");
    frames(2);
    std::vector<std::string> texts=toasts();
    ASSERT_FALSE(texts.empty());
    EXPECT_EQ(texts.back(), "unload gpt-oss-120b failed: model is busy");
    EXPECT_TRUE(m_app->connected());
}

TEST_F(OverviewTest, ActiveRequestsAndDownloads)
{
    start();
    gweni::controls::DataTable *jobs=overview().jobsTable();
    ASSERT_EQ(jobs->rowCount(), 2);
    EXPECT_EQ(rowCells(jobs, 0), std::vector<std::string>({"#113", "gpt-oss-120b", "Inferring", "15,234", "412", "-", "-", "-", "8.3s"}));
    EXPECT_EQ(rowCells(jobs, 1)[2], "Queued");

    gweni::controls::Base::List downloads=overview().downloads()->getChildren();
    ASSERT_EQ(downloads.size(), 1u);
    std::vector<std::string> texts;
    for(gweni::controls::Base *child:downloads.front()->getChildren())
    {
        if(auto *bar=gweni::gweni_cast<gweni::controls::ProgressBar>(child))
            EXPECT_NEAR(bar->getProgress(), 0.425f, 0.001f);
        else if(auto *label=gweni::gweni_cast<gweni::controls::Label>(child))
            texts.push_back(label->getText());
    }
    ASSERT_EQ(texts.size(), 2u);
    EXPECT_EQ(texts[0], "qwen3-32b Q4_K_M  Downloading");
    EXPECT_EQ(texts[1], "42.5%   8.0 GB / 18.8 GB   95.3 MB/s   ~122s left");
}

TEST_F(OverviewTest, RecentInferencesAndSwapsNewestFirst)
{
    start();
    gweni::controls::DataTable *inferences=overview().inferencesTable();
    ASSERT_EQ(inferences->rowCount(), 10);
    // the draft acceptance rate of a run that speculated; "-" for one that did not
    EXPECT_EQ(rowCells(inferences, 0), std::vector<std::string>({"#111", "Cancelled", "gpt-oss-120b", "811.0", "41.1", "1310", "311", "70%", "361ms", "12.5s", "12.9s"}));
    EXPECT_EQ(rowCells(inferences, 1)[7], "-");
    EXPECT_EQ(rowCells(inferences, 9)[0], "#102");

    gweni::controls::DataTable *swaps=overview().swapsTable();
    ASSERT_EQ(swaps->rowCount(), 3);
    EXPECT_EQ(rowCells(swaps, 0), std::vector<std::string>({"qwen3-8b", "gpt-oss-120b", "1236.5"}));
    EXPECT_EQ(rowCells(swaps, 2)[0], "-");
}

TEST_F(OverviewTest, EmptyListsShowTheirPlaceholders)
{
    nlohmann::json stats=loadFixture("stats.json");
    stats["models"]=nlohmann::json::array();
    m_data.setJson("/api/stats", stats);
    m_data.setJson("/api/stats/history?minutes=5", nlohmann::json::array());
    m_data.setJson("/api/stats/swaps", nlohmann::json::array());
    m_data.setJson("/api/scheduler/jobs", nlohmann::json::array());
    m_data.setJson("/api/downloads", {{"downloads", nlohmann::json::array()}});
    start();

    EXPECT_EQ(placeholder(overview().modelsTable()), "No models loaded");
    EXPECT_EQ(placeholder(overview().jobsTable()), "No active requests");
    EXPECT_EQ(placeholder(overview().inferencesTable()), "No recent inferences");
    EXPECT_EQ(placeholder(overview().swapsTable()), "No recent swaps");
    EXPECT_TRUE(overview().downloads()->getChildren().empty());
}

TEST_F(OverviewTest, WritesTheWholeOverview)
{
    start();
    shot("overview-top");
    // the parallel slots and LoRA adapters cards
    overview().scroll()->setVerticalScrollOffset(660);
    frames(2);
    shot("overview-middle");
    overview().scroll()->scrollToBottom();
    frames(2);
    shot("overview-bottom");
}

TEST_F(OverviewTest, ASplitModelShowsItsShareOnEachGpu)
{
    nlohmann::json stats=loadFixture("stats.json");
    nlohmann::json &split=stats["models"][2];
    split["gpu_indices"]={0, 1};
    split["per_gpu_vram_mb"]={{"0", 4000}, {"1", 2100}};
    m_data.setJson("/api/stats", stats);
    start();

    const auto &gpus=overview().gpus();
    ASSERT_EQ(gpus.size(), 2u);
    EXPECT_EQ(gpus[0].models->getText(), "gpt-oss-120b 65536MB   llama-3.1-8b 4000MB");
    EXPECT_EQ(gpus[1].models->getText(), "llama-3.1-8b 2100MB");
    // without device_allocations the VRAM cell lists the shares itself
    EXPECT_EQ(rowCells(overview().modelsTable(), 2)[6], "6100 (GPU0:4000, GPU1:2100)");
    EXPECT_EQ(rowCells(overview().modelsTable(), 0)[6], "65536");
}
