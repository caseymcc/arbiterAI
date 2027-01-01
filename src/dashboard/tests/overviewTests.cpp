#include "dashboardTest.h"
#include "panels/widgets.h"

#include <gweni/controls/textBox.h>
#include <gweni/controls/toast.h>
#include <gweni/platforms/renderers/slotRenderer.h>
#include <gweni/skin.h>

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

    std::string cacheText(const std::string &name)
    {
        auto *label=gweni::gweni_cast<gweni::controls::Label>(findNamed(m_headless->canvas(), name));
        EXPECT_NE(label, nullptr)<<name;
        EXPECT_TRUE(label && !label->hidden())<<name;
        return label?label->getText():std::string();
    }

    gweni::controls::DataTable *cacheTable()
    {
        return gweni::gweni_cast<gweni::controls::DataTable>(findNamed(m_headless->canvas(), "cache-slots"));
    }

    void openCacheDetails()
    {
        auto *card=cardWithHeading(m_headless->canvas(), "CHECKPOINTS & CACHES");
        ASSERT_NE(card, nullptr);
        overview().scroll()->setVerticalScrollOffset(card->getParent()->getY()+card->getY());
        frames(2);
        auto *button=findNamed(card, "cache-details-button");
        ASSERT_NE(button, nullptr);
        click(button);
        auto *details=findNamed(m_headless->canvas(), "cache-details");
        ASSERT_NE(details, nullptr);
        EXPECT_FALSE(details->hidden());
    }

    void pollCacheStats(const nlohmann::json &stats)
    {
        m_data.setJson("/api/stats", stats);
        const size_t polls=m_data.count("/api/stats");
        frames(120);
        EXPECT_EQ(m_data.count("/api/stats"), polls+1);
    }

    std::pair<int, int> diagnosticsMinimumWidths()
    {
        auto *table=overview().slotsTable();
        auto *body=table->getBody();
        int slots=table->getPadding().left+table->getPadding().right
            +body->getPadding().left+body->getPadding().right
            +body->getMargin().left+body->getMargin().right;
        for(int column=0; column<table->getColumnCount(); ++column)
            slots+=table->getColumnWidth(column);
        slots+=body->getSkin()->Metrics.ScrollBarThickness;
        auto *card=table->getParent();
        slots+=card->getPadding().left+card->getPadding().right;
        auto *cacheCard=cardWithHeading(m_headless->canvas(), "CHECKPOINTS & CACHES");
        auto *cacheTable=gweni::gweni_cast<gweni::controls::DataTable>(findNamed(cacheCard, "cache-slots"));
        if(!cacheTable)
        {
            for(auto *child:cacheCard->getChildren())
            {
                if((cacheTable=gweni::gweni_cast<gweni::controls::DataTable>(child)))
                    break;
            }
        }
        int caches=cacheTable->getPadding().left+cacheTable->getPadding().right
            +cacheTable->getBody()->getPadding().left+cacheTable->getBody()->getPadding().right
            +cacheTable->getBody()->getMargin().left+cacheTable->getBody()->getMargin().right
            +body->getSkin()->Metrics.ScrollBarThickness;
        for(int column=0; column<cacheTable->getColumnCount(); ++column)
            caches+=cacheTable->getColumnWidth(column);
        caches+=cacheCard->getPadding().left+cacheCard->getPadding().right;
        return {slots, caches};
    }

    void expectDiagnosticsGeometry()
    {
        auto *slots=overview().slotsTable()->getParent();
        auto *caches=cardWithHeading(m_headless->canvas(), "CHECKPOINTS & CACHES");
        auto *lora=overview().loraTable()->getParent();
        ASSERT_NE(caches, nullptr);
        auto *row=slots->getParent();
        ASSERT_EQ(caches->getParent(), row);
        ASSERT_EQ(row->getParent(), lora->getParent());
        const auto minimum=diagnosticsMinimumWidths();
        const int margins=slots->getMargin().left+slots->getMargin().right
            +caches->getMargin().left+caches->getMargin().right;
        const int available=overview().scroll()->getViewport().w;
        const bool beside=available>=minimum.first+minimum.second+margins;
        EXPECT_EQ(row->getWidth(), available);
        EXPECT_EQ(slots->getY(), slots->getMargin().top);
        EXPECT_EQ(slots->getX(), slots->getMargin().left);
        if(beside)
        {
            EXPECT_EQ(caches->getY(), caches->getMargin().top);
            EXPECT_EQ(caches->getX(), slots->right()+caches->getMargin().left);
            EXPECT_GE(slots->getWidth(), minimum.first);
            EXPECT_GE(caches->getWidth(), minimum.second);
            EXPECT_EQ(overview().slotsTable()->getBody()->getMaxHorizontalScrollOffset(), 0);
            auto *cacheTable=gweni::gweni_cast<gweni::controls::DataTable>(caches->getChildren().back());
            ASSERT_NE(cacheTable, nullptr);
            EXPECT_EQ(cacheTable->getBody()->getMaxHorizontalScrollOffset(), 0);
            EXPECT_EQ(row->getHeight(), std::max(slots->getHeight()+slots->getMargin().top+slots->getMargin().bottom,
                caches->getHeight()+caches->getMargin().top+caches->getMargin().bottom));
        }
        else
        {
            EXPECT_EQ(caches->getX(), caches->getMargin().left);
            EXPECT_EQ(caches->getY(), slots->bottom()+caches->getMargin().top);
            EXPECT_EQ(slots->getWidth(), available-slots->getMargin().left-slots->getMargin().right);
            EXPECT_EQ(row->getHeight(), caches->bottom());
        }
        EXPECT_EQ(caches->right(), available);
        EXPECT_EQ(lora->getY(), row->bottom());
    }

    void expectCardGeometry()
    {
        gweni::controls::Base *performance=cardWithHeading(m_headless->canvas(), "PERFORMANCE");
        gweni::controls::Base *memory=cardWithHeading(m_headless->canvas(), "SYSTEM MEMORY");
        gweni::controls::Base *speed=cardWithHeading(m_headless->canvas(), "PROCESSING SPEED OVER TIME");
        ASSERT_NE(performance, nullptr);
        ASSERT_NE(memory, nullptr);
        ASSERT_NE(speed, nullptr);
        const int width=overview().scroll()->getViewport().w;
        gweni::controls::Base *top=performance->getParent();
        EXPECT_EQ(top->getWidth(), width);
        EXPECT_EQ(memory->getParent(), top);
        EXPECT_EQ(speed->getParent(), top);
        const bool stacked=width<744;
        const bool wrapped=width<1116;
        EXPECT_EQ(performance->getX(), 0);
        EXPECT_EQ(performance->getY(), 0);
        EXPECT_EQ(performance->getWidth(), stacked?width-12:360);
        EXPECT_EQ(memory->getX(), stacked?0:372);
        EXPECT_EQ(memory->getY(), stacked?150:0);
        EXPECT_EQ(memory->getWidth(), stacked?width-12:360);
        EXPECT_EQ(speed->getX(), wrapped?0:744);
        EXPECT_EQ(speed->getY(), stacked?300:(wrapped?150:0));
        EXPECT_EQ(speed->getWidth(), width-(wrapped?12:756));
        EXPECT_EQ(speed->getHeight(), 210);
        EXPECT_EQ(top->getHeight(), stacked?522:(wrapped?372:222));
        EXPECT_GE(overview().chart()->getWidth(), 280);
        EXPECT_GE(overview().chart()->getHeight(), 100);

        int bottom=top->getY()+top->getHeight();
        for(const char *heading:{"GPUS", "LOADED MODELS", "LORA ADAPTERS", "ACTIVE REQUESTS"})
        {
            SCOPED_TRACE(heading);
            gweni::controls::Base *card=cardWithHeading(m_headless->canvas(), heading);
            ASSERT_NE(card, nullptr);
            if(std::string(heading)=="LORA ADAPTERS")
            {
                auto *row=overview().slotsTable()->getParent()->getParent();
                EXPECT_EQ(row->getParent(), top->getParent());
                EXPECT_EQ(row->getY(), bottom);
                bottom=row->bottom()+row->getMargin().bottom;
            }
            EXPECT_EQ(card->getParent(), top->getParent());
            EXPECT_EQ(card->getY(), bottom);
            bottom=card->getY()+card->getHeight()+card->getMargin().bottom;
        }
        gweni::controls::Base *recent=overview().inferencesTable()->getParent()->getParent();
        EXPECT_EQ(recent->getY(), bottom);
        EXPECT_EQ(top->getParent()->getHeight(), bottom+recent->getHeight()+recent->getMargin().bottom);
        expectDiagnosticsGeometry();
    }

    std::vector<int> layoutSnapshot()
    {
        std::vector<int> result={overview().scroll()->getViewport().w,
            overview().scroll()->getVerticalScrollOffset(), overview().scroll()->getMaxVerticalScrollOffset()};
        for(const char *heading:{"PERFORMANCE", "SYSTEM MEMORY", "PROCESSING SPEED OVER TIME", "GPUS",
            "PARALLEL SLOTS", "CHECKPOINTS & CACHES", "LORA ADAPTERS", "RECENT INFERENCES"})
        {
            gweni::controls::Base *card=cardWithHeading(m_headless->canvas(), heading);
            const gweni::Rect &bounds=card->getBounds();
            const gweni::Point pos=card->localPosToCanvas(gweni::Point());
            result.insert(result.end(), {pos.x, pos.y, bounds.w, bounds.h});
        }
        return result;
    }

    void expectBottomReachable()
    {
        overview().scroll()->scrollToBottom();
        frames(2);
        EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), overview().scroll()->getMaxVerticalScrollOffset());
        gweni::controls::Base *recent=overview().inferencesTable()->getParent();
        const gweni::Point position=recent->localPosToCanvas(gweni::Point());
        const gweni::Rect &viewport=overview().scroll()->getViewport();
        const gweni::Point visible=overview().scroll()->localPosToCanvas(gweni::Point(viewport.x, viewport.y));
        EXPECT_GE(position.y, visible.y);
        EXPECT_LE(position.y+recent->getHeight(), visible.y+viewport.h);
    }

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
    const std::vector<gweni::controls::ChartPoint> prompt=chart->getSeriesPoints(0);
    const std::vector<gweni::controls::ChartPoint> generation=chart->getSeriesPoints(1);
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
        ASSERT_EQ(chart->getSeriesPoints(0).size(), 13u);
        ASSERT_EQ(chart->getSeriesPoints(1).size(), 13u);
        for(size_t i=0; i<prompt.size(); ++i)
        {
            EXPECT_DOUBLE_EQ(chart->getSeriesPoints(0)[i].x, prompt[i].x);
            EXPECT_DOUBLE_EQ(chart->getSeriesPoints(0)[i].y, prompt[i].y);
            EXPECT_DOUBLE_EQ(chart->getSeriesPoints(1)[i].x, generation[i].x);
            EXPECT_DOUBLE_EQ(chart->getSeriesPoints(1)[i].y, generation[i].y);
        }
        expectCardGeometry();
        const std::vector<int> settled=layoutSnapshot();
        frames(8);
        EXPECT_EQ(layoutSnapshot(), settled);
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

TEST_P(OverviewViewportTest, CardsReflowWithinTheOverviewViewport)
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

class OverviewBreakpointTest: public OverviewViewportTest {};

TEST_P(OverviewBreakpointTest, InitialAndResizedEdgesHaveStableGeometry)
{
    start();
    if(GetParam()==1190)
    {
        populateChart();
        shot("overview-minimum-chart-1190");
    }
    EXPECT_EQ(overview().scroll()->getViewport().w, GetParam()-74);
    RecordProperty("overviewViewportWidth", overview().scroll()->getViewport().w);
    gweni::controls::Base *speed=overview().chart()->getParent();
    RecordProperty("chartCardWidth", speed->getWidth());
    RecordProperty("chartCardY", speed->getY());
    RecordProperty("topSectionHeight", speed->getParent()->getHeight());
    expectCardGeometry();
    const std::vector<int> initial=layoutSnapshot();
    frames(8);
    EXPECT_EQ(layoutSnapshot(), initial);
    for(int width:{1920, 640, GetParam(), 900, GetParam()})
    {
        resize({width, 800});
        EXPECT_EQ(overview().scroll()->getViewport().w, width-74);
        expectCardGeometry();
        const std::vector<int> settled=layoutSnapshot();
        frames(8);
        EXPECT_EQ(layoutSnapshot(), settled);
    }
    expectBottomReachable();
}

INSTANTIATE_TEST_SUITE_P(Edges, OverviewBreakpointTest, ::testing::Values(817, 818, 819, 1189, 1190, 1191),
    ([](const ::testing::TestParamInfo<int> &info) { return "Width"+std::to_string(info.param); }));

TEST_F(OverviewTest, MeasuredDiagnosticsBreakpointRetainsRowsAndOffsetsAcrossResizes)
{
    start();
    nlohmann::json stats=loadFixture("stats.json");
    nlohmann::json model=stats["models"][0];
    const nlohmann::json slot=model["slots"][0];
    model["slots"]=nlohmann::json::array();
    for(int id=0; id<8; ++id)
    {
        model["slots"].push_back(slot);
        model["slots"].back()["id"]=id;
    }
    stats["models"]=nlohmann::json::array({model});
    m_data.setJson("/api/stats", stats);
    overview().updateStats(stats);
    frames(2);
    auto *slots=overview().slotsTable();
    auto *firstRow=slots->getRow(0);
    firstRow->setName("preserved-across-layout");
    const auto minimum=diagnosticsMinimumWidths();
    auto *slotCard=slots->getParent();
    auto *caches=cardWithHeading(m_headless->canvas(), "CHECKPOINTS & CACHES");
    const int breakpoint=minimum.first+minimum.second+slotCard->getMargin().left+slotCard->getMargin().right
        +caches->getMargin().left+caches->getMargin().right;
    const int chrome=m_headless->canvas()->getWidth()-overview().scroll()->getViewport().w;
    RecordProperty("slotsMinimumContentWidth", minimum.first);
    RecordProperty("cachesMinimumContentWidth", minimum.second);
    RecordProperty("diagnosticsViewportBreakpoint", breakpoint);
    RecordProperty("diagnosticsWindowBreakpoint", breakpoint+chrome);
    auto *cacheTable=gweni::gweni_cast<gweni::controls::DataTable>(caches->getChildren().back());
    ASSERT_NE(cacheTable, nullptr);
    auto *cacheFirstRow=cacheTable->getRow(0);
    cacheFirstRow->setName("preserved-rollback-across-layout");
    int tableX[2]={0, 0};
    int tableY[2]={0, 0};
    int offset=0;
    for(const gweni::Point &size:{gweni::Point(1920, 800), gweni::Point(640, 600), gweni::Point(520, 600),
        gweni::Point(breakpoint+chrome-1, 800), gweni::Point(breakpoint+chrome, 800),
        gweni::Point(breakpoint+chrome+1, 800), gweni::Point(breakpoint+chrome, 5000),
        gweni::Point(breakpoint+chrome-1, 5000), gweni::Point(breakpoint+chrome, 600),
        gweni::Point(640, 800), gweni::Point(1920, 800)})
    {
        SCOPED_TRACE(std::to_string(size.x)+"x"+std::to_string(size.y));
        resize(size);
        EXPECT_EQ(overview().scroll()->getViewport().w, size.x-chrome);
        EXPECT_EQ(caches->localPosToCanvas(gweni::Point()).y==slotCard->localPosToCanvas(gweni::Point()).y,
            overview().scroll()->getViewport().w>=breakpoint);
        offset=std::min(offset, overview().scroll()->getMaxVerticalScrollOffset());
        EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), offset);
        expectCardGeometry();
        ASSERT_EQ(slots->getRow(0), firstRow);
        EXPECT_EQ(firstRow->getName(), "preserved-across-layout");
        ASSERT_EQ(cacheTable->getRow(0), cacheFirstRow);
        EXPECT_EQ(cacheFirstRow->getName(), "preserved-rollback-across-layout");
        ASSERT_EQ(cacheTable->rowCount(), 8);
        EXPECT_EQ(cacheTable->getRow(7)->getCellText(1), "#7");
        EXPECT_EQ(caches->getHeight(), 210);
        EXPECT_GT(cacheTable->getBody()->getMaxVerticalScrollOffset(), 0);
        for(auto *line:caches->getChildren())
        {
            if(!line->hidden())
            {
                EXPECT_GE(line->getY(), 0);
                EXPECT_LE(line->bottom(), caches->getHeight());
                EXPECT_LE(line->right(), caches->getWidth());
            }
        }
        int tableIndex=0;
        for(auto *table:{slots, cacheTable})
        {
            auto *body=table->getBody();
            tableX[tableIndex]=std::min(tableX[tableIndex], body->getMaxHorizontalScrollOffset());
            tableY[tableIndex]=std::min(tableY[tableIndex], body->getMaxVerticalScrollOffset());
            EXPECT_EQ(body->getHorizontalScrollOffset(), tableX[tableIndex]);
            EXPECT_EQ(body->getVerticalScrollOffset(), tableY[tableIndex]);
            ++tableIndex;
        }
        const auto settled=layoutSnapshot();
        frames(8);
        EXPECT_EQ(layoutSnapshot(), settled);
        expectBottomReachable();
        offset=std::max(0, overview().scroll()->getMaxVerticalScrollOffset()-10);
        overview().scroll()->setVerticalScrollOffset(offset);
        tableIndex=0;
        for(auto *table:{slots, cacheTable})
        {
            auto *body=table->getBody();
            tableX[tableIndex]=std::min(20, body->getMaxHorizontalScrollOffset());
            tableY[tableIndex]=std::min(10, body->getMaxVerticalScrollOffset());
            body->setHorizontalScrollOffset(tableX[tableIndex]);
            body->setVerticalScrollOffset(tableY[tableIndex]);
            ++tableIndex;
        }
        frames(2);
    }
    stats["models"]=nlohmann::json::array();
    m_data.setJson("/api/stats", stats);
    const int previous=overview().scroll()->getVerticalScrollOffset();
    overview().updateStats(stats);
    frames(2);
    EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(),
        std::min(previous, overview().scroll()->getMaxVerticalScrollOffset()));
    EXPECT_EQ(placeholder(cacheTable), "No live slots");
    expectCardGeometry();
    expectBottomReachable();
}

TEST_F(OverviewTest, DiagnosticsTelemetryUpdatesKeepRowsAndTableOffsets)
{
    start();
    resize({520, 800});
    nlohmann::json stats=loadFixture("stats.json");
    const nlohmann::json slot=stats["models"][0]["slots"][0];
    stats["models"][0]["slots"]=nlohmann::json::array();
    for(int id=0; id<8; ++id)
    {
        stats["models"][0]["slots"].push_back(slot);
        stats["models"][0]["slots"].back()["id"]=id;
    }
    overview().updateStats(stats);
    frames(2);
    auto *slots=overview().slotsTable();
    auto *caches=cardWithHeading(m_headless->canvas(), "CHECKPOINTS & CACHES");
    auto *rollback=gweni::gweni_cast<gweni::controls::DataTable>(caches->getChildren().back());
    ASSERT_NE(rollback, nullptr);
    auto *slotRow=slots->getRow(0);
    auto *rollbackRow=rollback->getRow(0);
    slotRow->setName("stable-slot-row");
    rollbackRow->setName("stable-rollback-row");
    slots->setSelectedRow(slotRow);
    rollback->setSelectedRow(rollbackRow);
    for(auto *table:{slots, rollback})
    {
        table->getBody()->setVerticalScrollOffset(10);
        table->getBody()->setHorizontalScrollOffset(20);
    }
    overview().scroll()->setVerticalScrollOffset(200);
    frames(2);
    const int slotX=slots->getBody()->getHorizontalScrollOffset();
    const int rollbackX=rollback->getBody()->getHorizontalScrollOffset();
    ASSERT_GT(slotX, 0);
    ASSERT_GT(rollbackX, 0);
    stats["models"][0]["slots"][0]["tokens_used"]=9876;
    stats["models"][0]["slots"][0]["state"]="prefill";
    stats["models"][0]["slots"][0]["checkpoints"]["count"]=3;
    m_data.setJson("/api/stats", stats);
    overview().updateStats(stats);
    frames(2);
    EXPECT_EQ(slots->getRow(0)->getName(), "stable-slot-row");
    EXPECT_EQ(rollback->getRow(0)->getName(), "stable-rollback-row");
    EXPECT_EQ(slots->getSelectedRow(), slotRow);
    EXPECT_EQ(rollback->getSelectedRow(), rollbackRow);
    EXPECT_EQ(slots->getRow(0)->getCellText(2), "Prefill");
    EXPECT_EQ(slots->getRow(0)->getCellText(4), "9,876");
    EXPECT_EQ(slots->getRow(0)->getCell(2)->getTextColor(), palette::accent);
    EXPECT_EQ(rollback->getRow(0)->getCellText(3), "3 / 4");
    for(auto *table:{slots, rollback})
        EXPECT_EQ(table->getBody()->getVerticalScrollOffset(), 10);
    EXPECT_EQ(slots->getBody()->getHorizontalScrollOffset(), slotX);
    EXPECT_EQ(rollback->getBody()->getHorizontalScrollOffset(), rollbackX);
    EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), 200);
}

TEST_F(OverviewTest, ResizingPreservesValidOffsetsAndClampsOnlyToTheNewRange)
{
    start();
    resize({640, 800});
    expectCardGeometry();
    const int requested=overview().scroll()->getMaxVerticalScrollOffset()-10;
    overview().scroll()->setVerticalScrollOffset(requested);
    frames(2);
    ASSERT_EQ(overview().scroll()->getVerticalScrollOffset(), requested);
    resize({900, 800});
    expectCardGeometry();
    const int mediumRange=overview().scroll()->getMaxVerticalScrollOffset();
    EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), std::min(requested, mediumRange));
    resize({1920, 800});
    expectCardGeometry();
    const int wideOffset=std::min(std::min(requested, mediumRange), overview().scroll()->getMaxVerticalScrollOffset());
    EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), wideOffset);
    resize({640, 800});
    expectCardGeometry();
    EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), wideOffset);
    resize({1920, 500});
    overview().scroll()->setVerticalScrollOffset(900);
    frames(2);
    ASSERT_EQ(overview().scroll()->getVerticalScrollOffset(), 900);
    resize({640, 800});
    expectCardGeometry();
    EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), 900);
    overview().scroll()->setVerticalScrollOffset(200);
    frames(2);
    for(const gweni::Point &size:{gweni::Point(1920, 1000), gweni::Point(640, 600), gweni::Point(900, 800)})
    {
        resize(size);
        expectCardGeometry();
        EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), 200);
        const std::vector<int> settled=layoutSnapshot();
        frames(8);
        EXPECT_EQ(layoutSnapshot(), settled);
    }
    expectBottomReachable();
}

TEST_F(OverviewTest, TallViewportReservesTheSameGutterWithoutOscillating)
{
    start();
    for(int width:{817, 818, 819, 1189, 1190, 1191, 640, 1920})
    {
        resize({width, 5000});
        expectCardGeometry();
        EXPECT_EQ(overview().scroll()->getViewport().w, width-74);
        EXPECT_EQ(overview().scroll()->getMaxVerticalScrollOffset(), 0);
        EXPECT_EQ(overview().scroll()->getVerticalScrollOffset(), 0);
        const std::vector<int> settled=layoutSnapshot();
        frames(8);
        EXPECT_EQ(layoutSnapshot(), settled);
        resize({width, 800});
        expectCardGeometry();
        EXPECT_EQ(overview().scroll()->getViewport().w, width-74);
        EXPECT_GT(overview().scroll()->getMaxVerticalScrollOffset(), 0);
        expectBottomReachable();
    }
}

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

TEST_F(OverviewTest, RecentInferencesShowAudioInItsOwnUnits)
{
    m_data.setJson("/api/stats/history?minutes=5&min_count=10", nlohmann::json::array({
        {{"job_id", 0}, {"model", "parakeet"}, {"modality", "transcription"}, {"audio_seconds", 11.0}, {"realtime_factor", 142.9}, {"total_time_ms", 77.0}},
        {{"job_id", 0}, {"model", "qwen3-tts"}, {"modality", "speech"}, {"audio_characters", 102}, {"audio_seconds", 6.08}, {"realtime_factor", 3.9}, {"total_time_ms", 1556.0}}}));
    start();

    const auto cell=[this](int row, int column) { return overview().inferencesTable()->getRow(row)->getCell(column)->getText(); };
    EXPECT_EQ(cell(0, 0), "-");
    EXPECT_EQ(cell(0, 2), "qwen3-tts");
    EXPECT_EQ(cell(0, 3), "-");
    EXPECT_EQ(cell(0, 4), "3.9x");
    EXPECT_EQ(cell(0, 5), "102 ch");
    EXPECT_EQ(cell(0, 6), "6.1 s");
    EXPECT_EQ(cell(1, 4), "142.9x");
    EXPECT_EQ(cell(1, 5), "11.0 s");
    EXPECT_EQ(cell(1, 6), "text");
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
    EXPECT_EQ(rowCells(jobs, 0), std::vector<std::string>({"#113", "gpt-oss-120b", "Inferring", "15,234", "412", "1000.0", "60.0", "300ms", "8.3s"}));
    EXPECT_EQ(rowCells(jobs, 1)[2], "Queued");
    EXPECT_EQ(rowCells(jobs, 1)[5], "-");
    EXPECT_EQ(rowCells(jobs, 1)[6], "-");
    EXPECT_EQ(rowCells(jobs, 1)[7], "-");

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

TEST_F(OverviewTest, ActiveRequestMetricsDistinguishUnknownAndZero)
{
    start();
    nlohmann::json jobs=loadFixture("jobs.json");
    for(const auto &sample:std::vector<std::pair<nlohmann::json, std::vector<std::string>>>{
        {12.26, {"12.3", "12.3", "12ms"}},
        {0.0, {"0.0", "0.0", "0ms"}},
        {1260.0, {"1260.0", "1260.0", "1.3s"}},
        {61000.0, {"61000.0", "61000.0", "1m 1s"}},
        {nullptr, {"-", "-", "-"}}})
    {
        SCOPED_TRACE(sample.first.dump());
        for(const char *field:{"prompt_tokens_per_second", "generation_tokens_per_second", "latency_ms"})
            jobs[0][field]=sample.first;
        overview().updateJobs(jobs);
        const std::vector<std::string> cells=rowCells(overview().jobsTable(), 0);
        EXPECT_EQ(std::vector<std::string>(cells.begin()+5, cells.begin()+8), sample.second);
    }
    for(const char *field:{"prompt_tokens_per_second", "generation_tokens_per_second", "latency_ms"})
        jobs[0].erase(field);
    overview().updateJobs(jobs);
    const std::vector<std::string> cells=rowCells(overview().jobsTable(), 0);
    EXPECT_EQ(std::vector<std::string>(cells.begin()+5, cells.begin()+8), std::vector<std::string>({"-", "-", "-"}));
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
    m_data.setJson("/api/stats/history?minutes=5&min_count=10", nlohmann::json::array());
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

TEST_F(OverviewTest, CachesKeepDefaultCardBoundedAcrossSlotCounts)
{
    start();
    const nlohmann::json fixture=loadFixture("stats.json");
    auto *caches=cardWithHeading(m_headless->canvas(), "CHECKPOINTS & CACHES");
    auto *slots=overview().slotsTable()->getParent();
    auto *lora=overview().loraTable()->getParent();
    ASSERT_NE(caches, nullptr);
    auto *heading=gweni::gweni_cast<gweni::controls::Label>(caches->getChildren().front());
    ASSERT_NE(heading, nullptr);
    RecordProperty("cacheHeadingHeight", heading->getHeight());
    RecordProperty("cacheHeadingTopMargin", heading->getMargin().top);
    RecordProperty("cacheHeadingBottomMargin", heading->getMargin().bottom);
    RecordProperty("scrollbarThickness", heading->getSkin()->Metrics.ScrollBarThickness);
    RecordProperty("tableHeaderHeight", overview().slotsTable()->getHeader()->getHeight());
    RecordProperty("tableRowHeight", overview().slotsTable()->getRowHeight());
    RecordProperty("summaryLineHeight",
        m_headless->renderer()->measureText(heading->getFont(), "Enabled | 48 MiB / 256 MiB").y);
    for(const auto &sample:std::vector<std::pair<std::string, std::string>>{
        {"sharedLabelWidth", "Shared RAM snapshots — sessions + portable prefixes"},
        {"sharedSummaryWidth", "Enabled | 48 MiB / 256 MiB | 3 entries | 17 restores"},
        {"sharedScopeWidth", "Runtime-wide cap; restore within compatible engine generation/config."},
        {"rollbackLabelWidth", "Slot rollback checkpoints"},
        {"subsetWidth", "8 of 13 slots | Other telemetry: Unavailable"},
        {"detailsTextWidth", "Details"},
        {"rollbackStateWidth", "Not applicable"},
        {"rollbackCountWidth", "18446744073709551615 / 18446744073709551615"}})
        RecordProperty(sample.first, m_headless->renderer()->measureText(heading->getFont(), sample.second).x);

    for(int width:{1920, 640})
    {
        resize({width, 800});
        int followingY=-1;
        for(int count:{5, 0, 13})
        {
            SCOPED_TRACE(std::to_string(width)+"px, "+std::to_string(count)+" slots");
            nlohmann::json stats=fixture;
            nlohmann::json model=fixture["models"][0];
            model["slots"]=nlohmann::json::array();
            for(int id=0; id<count; ++id)
            {
                model["slots"].push_back(fixture["models"][0]["slots"][0]);
                model["slots"].back()["id"]=id;
            }
            stats["models"]=nlohmann::json::array({model});
            m_data.setJson("/api/stats", stats);
            overview().updateStats(stats);
            overview().scroll()->setVerticalScrollOffset(0);
            frames(2);
            RecordProperty("cacheHeight"+std::to_string(width)+"Slots"+std::to_string(count), caches->getHeight());
            EXPECT_LE(caches->getHeight(), slots->getHeight()+40);
            EXPECT_EQ(caches->getHeight(), 210);
            if(followingY>=0)
                EXPECT_EQ(lora->getY(), followingY);
            followingY=lora->getY();
            if(count==5)
            {
                overview().scroll()->setVerticalScrollOffset(slots->getParent()->getY());
                frames(2);
                shot("caches-bounded-"+std::to_string(width)+"x800");
            }
            expectBottomReachable();
        }
    }
}

TEST_F(OverviewTest, CacheDetailsOpensClosesAndUsesLatestPollWithoutRequests)
{
    start();
    resize({640, 800});
    auto *caches=cardWithHeading(m_headless->canvas(), "CHECKPOINTS & CACHES");
    ASSERT_NE(caches, nullptr);
    overview().scroll()->setVerticalScrollOffset(caches->getParent()->getY()+caches->getY());
    frames(2);
    auto *button=findNamed(caches, "cache-details-button");
    ASSERT_NE(button, nullptr);
    auto *details=findNamed(m_headless->canvas(), "cache-details");
    ASSERT_NE(details, nullptr);
    EXPECT_TRUE(details->hidden());
    const size_t polls=m_data.count("/api/stats");
    click(button);
    EXPECT_FALSE(details->hidden());
    EXPECT_EQ(m_data.count("/api/stats"), polls);
    auto *close=findNamed(details, "cache-details-close");
    ASSERT_NE(close, nullptr);
    auto *hits=gweni::gweni_cast<gweni::controls::Label>(findNamed(details, "cache-host-hits"));
    ASSERT_NE(hits, nullptr);
    EXPECT_EQ(hits->getText(), "hits: 17");
    shot("cache-details-640x800");
    click(close);
    EXPECT_TRUE(details->hidden());
    // Headless clicks advance the clock by a second; the second click reaches
    // the existing two-second poll, which must remain the only new request.
    EXPECT_EQ(m_data.count("/api/stats"), polls+1);

    nlohmann::json stats=loadFixture("stats.json");
    stats["session_cache"]["hits"]=9007199254740993ULL;
    overview().updateStats(stats);
    frames(2);
    click(button);
    EXPECT_FALSE(details->hidden());
    EXPECT_EQ(hits->getText(), "hits: 9007199254740993");
    stats["session_cache"]["hits"]=18446744073709551615ULL;
    overview().updateStats(stats);
    frames(2);
    EXPECT_EQ(hits->getText(), "hits: 18446744073709551615");
    EXPECT_EQ(m_data.count("/api/stats"), polls+1);
    click(close);
    EXPECT_TRUE(details->hidden());
}

TEST_F(OverviewTest, CachesShowSharedAccountingAndConfirmedReuseOnTheExistingPoll)
{
    start();
    for(int width:{1920, 640})
    {
        resize({width, 3000});
        overview().scroll()->setVerticalScrollOffset(0);
        frames(2);
        shot("caches-"+std::to_string(width));
    }
    ASSERT_NE(cacheTable(), nullptr);
    EXPECT_EQ(cacheTable()->rowCount(), 5);
    EXPECT_EQ(cacheText("cache-shared-label"), "Shared RAM snapshots — sessions + portable prefixes");
    EXPECT_EQ(cacheText("cache-summary"), "Enabled | 48.0 MiB / 256.0 MiB | 3 entries | 17 hits");
    EXPECT_EQ(cacheText("cache-subset"), "Displayed slots: 5 of 5");
    EXPECT_EQ(rowCells(cacheTable(), 0), std::vector<std::string>({"gpt-oss-120b", "#0", "Enabled", "2 / 4", "6.0 MiB"}));
    EXPECT_EQ(rowCells(cacheTable(), 2), std::vector<std::string>({"gpt-oss-120b", "#2", "Enabled, empty", "0 / 4", "0 B"}));
    EXPECT_EQ(rowCells(cacheTable(), 4), std::vector<std::string>({"llama-3.1-8b", "#0", "Not applicable", "0 / 0", "0 B"}));
    resize({640, 800});
    auto *details=findNamed(m_headless->canvas(), "cache-details");
    ASSERT_NE(details, nullptr);
    EXPECT_TRUE(details->hidden());
    const size_t beforeOpen=m_data.count("/api/stats");
    const size_t requestsBeforeOpen=m_data.requests().size();
    openCacheDetails();
    EXPECT_EQ(m_data.count("/api/stats"), beforeOpen);
    EXPECT_EQ(m_data.requests().size(), requestsBeforeOpen);
    for(const auto &value:std::vector<std::pair<std::string, std::string>>{
        {"retained_bytes", "50331648 bytes"}, {"reserved_bytes", "1048576 bytes"},
        {"cap_bytes", "268435456 bytes"}, {"peak_owned_bytes", "75497472 bytes"},
        {"entries", "3"}, {"hits", "17"}, {"misses", "9"}, {"evictions", "2"},
        {"save_failures", "1"}, {"restore_failures", "4"}, {"portable_saves", "12"}})
        EXPECT_EQ(cacheText("cache-host-"+value.first), value.first+": "+value.second);
    EXPECT_EQ(cacheText("cache-totals"), "Displayed live slots: 5 of 5 | Checkpoints: 3 | Payload: 9437184 bytes");
    EXPECT_EQ(cacheText("cache-resident-0"), "Resident prefix: 7 events | Last: 12s ago");
    EXPECT_EQ(cacheText("cache-host_session-0"), "Host restore: 2 events | Last: 1m 30s ago");
    EXPECT_EQ(cacheText("cache-checkpoint-0"), "Checkpoint restore: 3 events | Last: 30s ago");
    EXPECT_EQ(cacheText("cache-checkpoint-1"), "Checkpoint restore: 0 events | Last: Never used");
    EXPECT_NE(cacheText("cache-portable-publications").find("cumulative successful portable publications"), std::string::npos);
    auto *body=gweni::gweni_cast<gweni::controls::ScrollControl>(findNamed(details, "cache-details-scroll"));
    auto *close=findNamed(details, "cache-details-close");
    ASSERT_NE(body, nullptr);
    ASSERT_NE(close, nullptr);
    EXPECT_GT(body->getMaxVerticalScrollOffset(), 0);
    body->scrollToBottom();
    frames(2);
    auto *policy=findNamed(details, "cache-memory-policy");
    ASSERT_NE(policy, nullptr);
    const gweni::Point policyPosition=policy->localPosToCanvas(gweni::Point());
    const gweni::Point bodyPosition=body->localPosToCanvas(gweni::Point(body->getViewport().x, body->getViewport().y));
    EXPECT_GE(policyPosition.y, bodyPosition.y);
    EXPECT_LE(policyPosition.y+policy->getHeight(), bodyPosition.y+body->getViewport().h);
    const gweni::Point closePosition=close->localPosToCanvas(gweni::Point());
    EXPECT_GE(closePosition.y, 0);
    EXPECT_LE(closePosition.y+close->getHeight(), 800);

    nlohmann::json stats=loadFixture("stats.json");
    stats["session_cache"]["hits"]=18;
    stats["session_cache"]["portable_saves"]=13;
    stats["models"][0]["slots"][0]["checkpoints"]["count"]=1;
    stats["models"][0]["slots"][0]["checkpoints"]["payload_bytes"]=1048576;
    stats["models"][0]["slots"][0]["reuse"]["resident"]["last_success_age_ms"]=14000;
    overview().modelsTable()->getRow(0)->setName("unchanged-model-row");
    cacheTable()->getRow(0)->setName("unchanged-cache-row");
    pollCacheStats(stats);
    EXPECT_EQ(cacheText("cache-summary"), "Enabled | 48.0 MiB / 256.0 MiB | 3 entries | 18 hits");
    EXPECT_EQ(rowCells(cacheTable(), 0)[3], "1 / 4");
    EXPECT_EQ(rowCells(cacheTable(), 0)[4], "1.0 MiB");
    EXPECT_EQ(cacheText("cache-host-hits"), "hits: 18");
    EXPECT_EQ(cacheText("cache-host-portable_saves"), "portable_saves: 13");
    EXPECT_EQ(cacheText("cache-totals"), "Displayed live slots: 5 of 5 | Checkpoints: 2 | Payload: 4194304 bytes");
    EXPECT_EQ(cacheText("cache-resident-0"), "Resident prefix: 7 events | Last: 14s ago");
    EXPECT_EQ(overview().modelsTable()->getRow(0)->getName(), "unchanged-model-row");
    EXPECT_EQ(cacheTable()->getRow(0)->getName(), "unchanged-cache-row");
    click(close);
    EXPECT_TRUE(details->hidden());
    stats["session_cache"]["hits"]=19;
    stats["session_cache"]["portable_saves"]=14;
    pollCacheStats(stats);
    EXPECT_EQ(cacheText("cache-summary"), "Enabled | 48.0 MiB / 256.0 MiB | 3 entries | 19 hits");
    const size_t beforeReopen=m_data.count("/api/stats");
    const size_t requestsBeforeReopen=m_data.requests().size();
    openCacheDetails();
    EXPECT_EQ(m_data.count("/api/stats"), beforeReopen);
    EXPECT_EQ(m_data.requests().size(), requestsBeforeReopen);
    EXPECT_EQ(cacheText("cache-host-hits"), "hits: 19");
    EXPECT_EQ(cacheText("cache-host-portable_saves"), "portable_saves: 14");
    for(const auto &request:m_data.requests())
        EXPECT_EQ(request.method, "GET");
}

TEST_F(OverviewTest, CachesDistinguishPartialUnavailableDisabledAndNeverUsed)
{
    start();
    openCacheDetails();
    ASSERT_NE(cacheTable(), nullptr);
    nlohmann::json stats=loadFixture("stats.json");
    stats["session_cache"]["cap_bytes"]=0;
    stats["session_cache"]["reserved_bytes"]=nullptr;
    stats["session_cache"].erase("hits");
    stats["models"][0]["slots"][0]["reuse"]["resident"]["last_success_age_ms"]=nullptr;
    stats["models"][0]["slots"][1]["checkpoints"]["enabled"]=false;
    stats["models"][0]["slots"][2]["checkpoints"]=nullptr;
    stats["models"][0]["slots"][2]["reuse"]=nullptr;
    stats["models"][0]["slots"][3]["checkpoints"].erase("payload_bytes");
    stats["models"][2]["slots"][0]["reuse"]["resident"]["events"]=-1;
    overview().updateStats(stats);
    frames(2);
    EXPECT_EQ(cacheText("cache-summary"), "Disabled | 48.0 MiB / 0 B | 3 entries | Unavailable hits");
    EXPECT_EQ(rowCells(cacheTable(), 0)[2], "Enabled");
    EXPECT_EQ(rowCells(cacheTable(), 1)[2], "Disabled");
    EXPECT_EQ(rowCells(cacheTable(), 2), std::vector<std::string>({"gpt-oss-120b", "#2", "Unavailable", "Unavailable / Unavailable", "Unavailable"}));
    EXPECT_EQ(cacheText("cache-host-state"), "Shared host snapshots: Disabled (cap = 0 bytes) | No TTL");
    EXPECT_EQ(cacheText("cache-host-reserved_bytes"), "reserved_bytes: Unavailable");
    EXPECT_EQ(cacheText("cache-host-hits"), "hits: Unavailable");
    EXPECT_EQ(cacheText("cache-resident-0"), "Resident prefix: 7 events | Last: Unavailable");
    EXPECT_EQ(cacheText("cache-resident-2"), "Resident prefix: Unavailable events | Last: Unavailable");
    EXPECT_EQ(cacheText("cache-resident-4"), "Resident prefix: Unavailable events | Last: Unavailable");
    EXPECT_EQ(cacheText("cache-totals"), "Displayed live slots: 5 of 5 | Checkpoints: Incomplete (3 known) | Payload: Incomplete (9437184 bytes known)");

    for(const nlohmann::json &invalid:std::vector<nlohmann::json>{nullptr, -1, 1.5, "12", true, nlohmann::json::array(), nlohmann::json::object()})
    {
        SCOPED_TRACE(invalid.dump());
        stats["session_cache"]={{"cap_bytes", invalid}, {"entries", invalid}, {"hits", invalid}, {"retained_bytes", invalid}, {"portable_saves", invalid}};
        auto &slot=stats["models"][0]["slots"][0];
        slot["checkpoints"]={{"applicable", invalid}, {"enabled", invalid}, {"count", invalid}, {"max_per_slot", invalid}, {"payload_bytes", invalid}};
        slot["reuse"]["resident"]={{"events", invalid}, {"last_success_age_ms", invalid}};
        slot["reuse"]["host_session"]={{"events", 7}, {"last_success_age_ms", invalid}};
        overview().updateStats(stats);
        EXPECT_EQ(cacheText("cache-summary"), "Unavailable | Unavailable / Unavailable | Unavailable entries | Unavailable hits");
        // A real boolean applicable flag still has its documented meaning.
        if(!invalid.is_boolean())
            EXPECT_EQ(rowCells(cacheTable(), 0)[2], "Unavailable");
        EXPECT_EQ(rowCells(cacheTable(), 0)[3], "Unavailable / Unavailable");
        EXPECT_EQ(rowCells(cacheTable(), 0)[4], "Unavailable");
        EXPECT_EQ(cacheText("cache-host-portable_saves"), "portable_saves: Unavailable");
        EXPECT_EQ(cacheText("cache-resident-0"), "Resident prefix: Unavailable events | Last: Unavailable");
        EXPECT_EQ(cacheText("cache-host_session-0"), "Host restore: 7 events | Last: Unavailable");
        EXPECT_EQ(cacheText("cache-totals"), "Displayed live slots: 5 of 5 | Checkpoints: Incomplete (1 known) | Payload: Incomplete (3145728 bytes known)");
        slot["checkpoints"]["applicable"]=true;
        overview().updateStats(stats);
        if(!invalid.is_boolean())
            EXPECT_EQ(rowCells(cacheTable(), 0)[2], "Unavailable");
        slot["checkpoints"]["enabled"]=true;
        overview().updateStats(stats);
        EXPECT_EQ(rowCells(cacheTable(), 0)[2], "Enabled");
    }
    stats["session_cache"]={{"cap_bytes", 1}, {"entries", 0}, {"retained_bytes", 0}, {"hits", 0}};
    stats["models"][0]["slots"][0]["checkpoints"]={{"applicable", true}, {"enabled", true}, {"count", 0}, {"max_per_slot", 4}, {"payload_bytes", 0}};
    stats["models"][0]["slots"][0]["reuse"]["resident"]={{"events", 0}, {"last_success_age_ms", nullptr}};
    overview().updateStats(stats);
    EXPECT_EQ(cacheText("cache-summary"), "Enabled, empty | 0 B / 1 B | 0 entries | 0 hits");
    EXPECT_EQ(rowCells(cacheTable(), 0)[2], "Enabled, empty");
    EXPECT_EQ(cacheText("cache-resident-0"), "Resident prefix: 0 events | Last: Never used");
    stats.erase("session_cache");
    stats.erase("models");
    overview().updateStats(stats);
    EXPECT_EQ(cacheText("cache-summary"), "Unavailable | Unavailable / Unavailable | Unavailable entries | Unavailable hits");
    EXPECT_EQ(cacheText("cache-subset"), "Live slot telemetry: Unavailable");
    EXPECT_EQ(placeholder(cacheTable()), "Unavailable");
    EXPECT_EQ(cacheText("cache-host-state"), "Shared host snapshots: Unavailable | No TTL");
    EXPECT_EQ(cacheText("cache-totals"), "Live slot telemetry: Unavailable");
}

TEST_F(OverviewTest, CachesReplaceCurrentIncarnationsAndBoundDisplayedTotals)
{
    start();
    openCacheDetails();
    ASSERT_NE(cacheTable(), nullptr);
    nlohmann::json stats=loadFixture("stats.json");
    stats["models"][0]["state"]="Ready";
    pollCacheStats(stats);
    EXPECT_EQ(cacheTable()->rowCount(), 1);
    EXPECT_EQ(rowCells(cacheTable(), 0), std::vector<std::string>({"llama-3.1-8b", "#0", "Not applicable", "0 / 0", "0 B"}));
    EXPECT_EQ(cacheText("cache-slot-0"), "llama-3.1-8b | Slot #0");
    EXPECT_EQ(cacheText("cache-totals"), "Displayed live slots: 1 of 1 | Checkpoints: 0 | Payload: 0 bytes");
    stats["models"]=nlohmann::json::array();
    pollCacheStats(stats);
    EXPECT_EQ(placeholder(cacheTable()), "No live slots");
    EXPECT_EQ(cacheText("cache-totals"), "No live slots | Checkpoints: 0 | Payload: 0 bytes");
    EXPECT_EQ(cacheText("cache-host-hits"), "hits: 17");
    EXPECT_EQ(cacheText("cache-host-portable_saves"), "portable_saves: 12");
    auto *oldSlot=findNamed(m_headless->canvas(), "cache-slot-0");
    EXPECT_TRUE(!oldSlot || oldSlot->hidden());
    stats=loadFixture("stats.json");
    nlohmann::json slot=stats["models"][0]["slots"][2];
    stats["models"][0]["slots"]=nlohmann::json::array();
    for(int id=0; id<13; ++id)
    {
        slot["id"]=id;
        stats["models"][0]["slots"].push_back(slot);
    }
    stats["models"].erase(2);
    pollCacheStats(stats);
    EXPECT_EQ(cacheTable()->rowCount(), 8);
    EXPECT_EQ(cacheText("cache-subset"), "Displayed slots: 8 of 13");
    EXPECT_EQ(rowCells(cacheTable(), 7), std::vector<std::string>({"gpt-oss-120b", "#7", "Enabled, empty", "0 / 4", "0 B"}));
    EXPECT_EQ(cacheText("cache-totals"), "Displayed live slots: 8 of 13 | Checkpoints: 0 | Payload: 0 bytes");
    EXPECT_EQ(cacheText("cache-checkpoint-0"), "Checkpoint restore: 0 events | Last: Never used");
    EXPECT_EQ(cacheText("cache-resident-0"), "Resident prefix: 0 events | Last: Never used");
    EXPECT_EQ(cacheText("cache-host-hits"), "hits: 17");
    EXPECT_EQ(cacheText("cache-host-portable_saves"), "portable_saves: 12");
    EXPECT_EQ(findNamed(m_headless->canvas(), "cache-slot-8"), nullptr);
    EXPECT_GT(cacheTable()->getBody()->getMaxVerticalScrollOffset(), 0);
    cacheTable()->getBody()->scrollToBottom();
    frames(2);
    EXPECT_EQ(rowCells(cacheTable(), 7)[1], "#7");
    stats["models"][0]["slots"]=nullptr;
    pollCacheStats(stats);
    EXPECT_EQ(placeholder(cacheTable()), "Unavailable");
    EXPECT_EQ(cacheText("cache-totals"), "Live slot telemetry: Unavailable");
    oldSlot=findNamed(m_headless->canvas(), "cache-slot-0");
    EXPECT_TRUE(!oldSlot || oldSlot->hidden());
    stats["models"][0]["slots"]=nlohmann::json::array();
    pollCacheStats(stats);
    EXPECT_EQ(placeholder(cacheTable()), "No live slots");
    EXPECT_EQ(cacheText("cache-totals"), "No live slots (not applicable or no engine) | Checkpoints: 0 | Payload: 0 bytes");
    slot["id"]=42;
    stats["models"][0]["slots"].push_back(slot);
    pollCacheStats(stats);
    EXPECT_EQ(cacheTable()->rowCount(), 1);
    EXPECT_EQ(rowCells(cacheTable(), 0)[1], "#42");
    EXPECT_EQ(cacheText("cache-slot-0"), "gpt-oss-120b | Slot #42");
    EXPECT_EQ(cacheText("cache-host_session-0"), "Host restore: 0 events | Last: Never used");
    EXPECT_EQ(cacheText("cache-host-hits"), "hits: 17");
    click(findNamed(m_headless->canvas(), "cache-details-close"));
    expectBottomReachable();
}

TEST_F(OverviewTest, CachesPreserveExactLargeCountersAndDisplayedSubsetTotals)
{
    start();
    openCacheDetails();
    ASSERT_NE(cacheTable(), nullptr);
    nlohmann::json stats=loadFixture("stats.json");
    nlohmann::json slot=stats["models"][0]["slots"][2];
    auto &slots=stats["models"][0]["slots"];
    slots=nlohmann::json::array();
    for(int id=0; id<13; ++id)
    {
        slot["id"]=id;
        slots.push_back(slot);
    }
    stats["models"][2]["slots"]=nullptr;
    slots[0]["checkpoints"]["count"]=9007199254740993ULL;
    slots[0]["checkpoints"]["max_per_slot"]=18446744073709551615ULL;
    slots[0]["checkpoints"]["payload_bytes"]=18446744073709551614ULL;
    slots[1]["checkpoints"]["payload_bytes"]=1;
    // Outside the displayed subset: neither this payload nor count belongs in totals.
    slots[8]["checkpoints"]["count"]=18446744073709551615ULL;
    slots[8]["checkpoints"]["payload_bytes"]=18446744073709551615ULL;
    for(const char *name:{"retained_bytes", "reserved_bytes", "cap_bytes", "peak_owned_bytes", "entries", "hits", "misses", "evictions", "save_failures", "restore_failures", "portable_saves"})
        stats["session_cache"][name]=18446744073709551615ULL;
    for(const char *name:{"resident", "host_session", "checkpoint"})
        slots[0]["reuse"][name]={{"events", 9007199254740993ULL}, {"last_success_age_ms", 999}};
    overview().updateStats(stats);
    frames(2);
    EXPECT_EQ(cacheTable()->rowCount(), 8);
    EXPECT_EQ(cacheText("cache-summary"), "Enabled | 16.0 EiB / 16.0 EiB | 18.4E entries | 18.4E hits");
    EXPECT_EQ(cacheText("cache-subset"), "Displayed slots: 8 of 13 | Other telemetry: Unavailable");
    EXPECT_EQ(rowCells(cacheTable(), 0)[3], "9007199254740993 / 18446744073709551615");
    EXPECT_EQ(rowCells(cacheTable(), 0)[4], "16.0 EiB");
    EXPECT_EQ(cacheText("cache-checkpoints-0"), "Enabled | Checkpoints: 9007199254740993 | Limit: 18446744073709551615 per slot | Payload: 18446744073709551614 bytes");
    EXPECT_EQ(cacheText("cache-totals"), "Displayed live slots: 8 of 13 | Checkpoints: 9007199254740993 | Payload: 18446744073709551615 bytes | Other slot telemetry: Unavailable");
    for(const char *name:{"retained_bytes", "reserved_bytes", "cap_bytes", "peak_owned_bytes", "entries", "hits", "misses", "evictions", "save_failures", "restore_failures", "portable_saves"})
        EXPECT_EQ(cacheText(std::string("cache-host-")+name), std::string(name)+": 18446744073709551615"+(std::string(name).find("bytes")!=std::string::npos?" bytes":""));
    EXPECT_EQ(cacheText("cache-resident-0"), "Resident prefix: 9007199254740993 events | Last: 999ms ago");
    EXPECT_EQ(cacheText("cache-host_session-0"), "Host restore: 9007199254740993 events | Last: 999ms ago");
    EXPECT_EQ(cacheText("cache-checkpoint-0"), "Checkpoint restore: 9007199254740993 events | Last: 999ms ago");
    slots[0]["checkpoints"]["count"]=18446744073709551615ULL;
    slots[1]["checkpoints"]["count"]=1;
    slots[1]["checkpoints"]["payload_bytes"]=2;
    overview().updateStats(stats);
    EXPECT_EQ(cacheText("cache-totals"), "Displayed live slots: 8 of 13 | Checkpoints: Unavailable (overflow) | Payload: Unavailable (overflow) | Other slot telemetry: Unavailable");
    slots[1]["checkpoints"].erase("count");
    slots[1]["checkpoints"]["payload_bytes"]=nullptr;
    overview().updateStats(stats);
    EXPECT_EQ(cacheText("cache-totals"), "Displayed live slots: 8 of 13 | Checkpoints: Incomplete (18446744073709551615 known) | Payload: Incomplete (18446744073709551614 bytes known) | Other slot telemetry: Unavailable");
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
