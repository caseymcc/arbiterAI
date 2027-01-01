#include "overviewPanel.h"
#include "widgets.h"

#include <gweni/skin.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>

namespace arbiterAI
{
namespace dashboard
{

namespace
{

const int StatisticsWidth=360;
const int ChartMinimumWidth=360;
const int TableHeight=170;
const int LoraTableHeight=110;
const size_t CacheSlotSummaries=8;

const nlohmann::json &field(const nlohmann::json &object, const char *name)
{
    static const nlohmann::json unavailable;
    if(!object.is_object())
        return unavailable;
    const auto found=object.find(name);
    return found==object.end()?unavailable:*found;
}

std::optional<uint64_t> cacheInteger(const nlohmann::json &value)
{
    if(value.is_number_unsigned())
        return value.get<uint64_t>();
    if(value.is_number_integer() && value.get<int64_t>()>=0)
        return static_cast<uint64_t>(value.get<int64_t>());
    return std::nullopt;
}

std::string cacheNumber(const nlohmann::json &value, const std::string &unit="")
{
    const std::optional<uint64_t> integer=cacheInteger(value);
    return integer?std::to_string(*integer)+unit:"Unavailable";
}

std::string cacheSize(const nlohmann::json &value)
{
    const std::optional<uint64_t> bytes=cacheInteger(value);
    if(!bytes)
        return "Unavailable";
    if(*bytes<1024)
        return std::to_string(*bytes)+" B";
    double amount=static_cast<double>(*bytes)/1024;
    for(const char *unit:{"KiB", "MiB", "GiB", "TiB", "PiB", "EiB"})
    {
        if(amount<1024 || std::string(unit)=="EiB")
            return formatFixed(amount, 1)+" "+unit;
        amount/=1024;
    }
    return "Unavailable";
}

std::string cacheCount(const nlohmann::json &value)
{
    const std::optional<uint64_t> count=cacheInteger(value);
    if(!count || *count<100000)
        return cacheNumber(value);
    double amount=static_cast<double>(*count)/1000;
    for(const char *suffix:{"k", "M", "G", "T", "P", "E"})
    {
        if(amount<1000 || std::string(suffix)=="E")
            return formatFixed(amount, 1)+suffix;
        amount/=1000;
    }
    return "Unavailable";
}

void updateDiagnosticRows(gweni::controls::DataTable *table,
    const std::vector<std::vector<std::string>> &rows, const std::string &empty)
{
    const int count=static_cast<int>(std::max(size_t(1), rows.size()));
    while(table->rowCount()>count)
        table->removeRow(table->getRow(table->rowCount()-1));
    while(table->rowCount()<count)
        table->addRow();
    for(int index=0; index<count; ++index)
    {
        gweni::controls::DataTableRow *row=table->getRow(index);
        for(int column=0; column<table->getColumnCount(); ++column)
        {
            const std::string value=rows.empty()?(column==0?empty:""):
                rows[static_cast<size_t>(index)][static_cast<size_t>(column)];
            row->setCellText(column, value);
            row->getCell(column)->setToolTipText(value);
            if(rows.empty())
                row->getCell(column)->setTextColor(palette::muted);
            else
                row->getCell(column)->clearTextColor();
        }
    }
}

std::string checkpointState(const nlohmann::json &checkpoints)
{
    const nlohmann::json &applicable=field(checkpoints, "applicable");
    const nlohmann::json &enabled=field(checkpoints, "enabled");
    if(!applicable.is_boolean())
        return "Unavailable";
    if(!applicable.get<bool>())
        return "Not applicable";
    if(!enabled.is_boolean())
        return "Unavailable";
    if(!enabled.get<bool>())
        return "Disabled";
    const std::optional<uint64_t> count=cacheInteger(field(checkpoints, "count"));
    return count && *count==0?"Enabled, empty":"Enabled";
}

std::string reuseAge(const nlohmann::json &event)
{
    const std::optional<uint64_t> events=cacheInteger(field(event, "events"));
    if(!events)
        return "Unavailable";
    if(*events==0)
        return "Never used";
    const std::optional<uint64_t> age=cacheInteger(field(event, "last_success_age_ms"));
    if(!age)
        return "Unavailable";
    if(*age<1000)
        return std::to_string(*age)+"ms ago";
    const uint64_t seconds=*age/1000;
    if(seconds<60)
        return std::to_string(seconds)+"s ago";
    if(seconds<3600)
        return std::to_string(seconds/60)+"m "+std::to_string(seconds%60)+"s ago";
    return std::to_string(seconds/3600)+"h "+std::to_string(seconds%3600/60)+"m ago";
}

struct CacheTotal {
    uint64_t known=0;
    bool complete=true;
    bool overflow=false;

    void add(const nlohmann::json &value)
    {
        const std::optional<uint64_t> integer=cacheInteger(value);
        if(!integer)
            complete=false;
        else if(*integer>std::numeric_limits<uint64_t>::max()-known)
        {
            complete=false;
            overflow=true;
        }
        else
            known+=*integer;
    }

    std::string shown(const std::string &unit="") const
    {
        if(overflow)
            return "Unavailable (overflow)";
        const std::string amount=std::to_string(known)+unit;
        return complete?amount:"Incomplete ("+amount+" known)";
    }
};

class OverviewScroll: public gweni::controls::ScrollControl
{
    GWENI_CONTROL_INLINE(OverviewScroll, gweni::controls::ScrollControl) {}

protected:
    void arrange(gweni::skin::Base *skin, gweni::Dim dim) override
    {
        const int offset=getVerticalScrollOffset();
        const bool preserve=dim==gweni::Dim::Y && m_pendingEdge[1]==ScrollEdge::None
            && m_verticalScrollBar->getScrolledAmount()==m_shownAmount[1];
        ParentClass::arrange(skin, dim);
        const int validOffset=std::clamp(offset, 0, getMaxVerticalScrollOffset());
        if(preserve && getVerticalScrollOffset()!=validOffset)
        {
            // The first placement can clamp against the old width's height.
            // Restore against the final range after width-dependent measurement.
            setVerticalScrollOffset(validOffset);
            ParentClass::arrange(skin, dim);
        }
    }
};

class OverviewCards: public gweni::controls::Base
{
    GWENI_CONTROL_INLINE(OverviewCards, gweni::controls::Base) {}

public:
    GWENI_DRAWS_NOTHING

protected:
    void onChildAdded(Base *child) override
    {
        child->setPlacement(gweni::controls::Placement::Owner);
        Base::onChildAdded(child);
    }

    void calculateSize(gweni::skin::Base *skin, gweni::Dim dim) override
    {
        Base::calculateSize(skin, dim);
        if(dim==gweni::Dim::X)
        {
            m_preferredSize.width=0;
            return;
        }
        int y=0;
        int rowHeight=0;
        size_t index=0;
        for(Base *card:m_children)
        {
            if(startsRow(index++))
            {
                y+=rowHeight;
                rowHeight=0;
            }
            const gweni::Margin &margin=card->getMargin();
            rowHeight=std::max(rowHeight, card->getPreferredSize().height+margin.top+margin.bottom);
        }
        m_preferredSize.height=y+rowHeight;
    }

    void arrange(gweni::skin::Base *skin, gweni::Dim dim) override
    {
        int x=0;
        int y=0;
        int rowHeight=0;
        size_t index=0;
        for(Base *card:getChildren())
        {
            if(startsRow(index))
            {
                x=0;
                y+=rowHeight;
                rowHeight=0;
            }
            const gweni::Margin &margin=card->getMargin();
            const int width=index<2 && statisticsFit()?StatisticsWidth:
                std::max(0, getWidth()-x-margin.left-margin.right);
            const int height=card->getPreferredSize().height;
            if(dim==gweni::Dim::X)
                placeChild(card, x+margin.left, card->getY(), width, card->getHeight());
            else
                placeChild(card, card->getX(), y+margin.top, card->getWidth(), height);
            x+=width+margin.left+margin.right;
            rowHeight=std::max(rowHeight, height+margin.top+margin.bottom);
            ++index;
        }
        Base::arrange(skin, dim);
    }

private:
    bool statisticsFit() const
    {
        return getWidth()>=2*StatisticsWidth+horizontalMargins(2);
    }

    bool startsRow(size_t index) const
    {
        if(index==0)
            return false;
        if(index==1)
            return !statisticsFit();
        return getWidth()<2*StatisticsWidth+ChartMinimumWidth+horizontalMargins(3);
    }

    int horizontalMargins(size_t count) const
    {
        int width=0;
        for(Base *card:m_children)
        {
            if(count--==0)
                break;
            width+=card->getMargin().left+card->getMargin().right;
        }
        return width;
    }
};

class OverviewDiagnostics: public gweni::controls::Base
{
    GWENI_CONTROL_INLINE(OverviewDiagnostics, gweni::controls::Base) {}

public:
    GWENI_DRAWS_NOTHING

    void setContent(gweni::controls::DataTable *slots, gweni::controls::DataTable *caches)
    {
        m_slots=slots;
        m_caches=caches;
    }

protected:
    void onChildAdded(Base *child) override
    {
        child->setPlacement(gweni::controls::Placement::Owner);
        Base::onChildAdded(child);
    }

    void calculateSize(gweni::skin::Base *skin, gweni::Dim dim) override
    {
        Base::calculateSize(skin, dim);
        if(dim==gweni::Dim::X)
        {
            measureMinimumWidths(skin);
            m_preferredSize.width=0;
            return;
        }
        int height=0;
        for(Base *card:m_children)
        {
            const gweni::Margin &margin=card->getMargin();
            const int outer=card->getPreferredSize().height+margin.top+margin.bottom;
            height=beside()?std::max(height, outer):height+outer;
        }
        m_preferredSize.height=height;
    }

    void arrange(gweni::skin::Base *skin, gweni::Dim dim) override
    {
        int x=0;
        int y=0;
        size_t index=0;
        const int extra=std::max(0, getWidth()-minimumWidth());
        for(Base *card:m_children)
        {
            const gweni::Margin &margin=card->getMargin();
            const int width=beside()?(index==0?m_slotsWidth+extra/2:m_cachesWidth+extra-extra/2):
                std::max(0, getWidth()-margin.left-margin.right);
            const int height=card->getPreferredSize().height;
            if(dim==gweni::Dim::X)
                placeChild(card, x+margin.left, card->getY(), width, card->getHeight());
            else
                placeChild(card, card->getX(), y+margin.top, card->getWidth(), height);
            if(beside())
                x+=width+margin.left+margin.right;
            else
                y+=height+margin.top+margin.bottom;
            ++index;
        }
        Base::arrange(skin, dim);
    }

private:
    int tableWidth(gweni::controls::DataTable *table, gweni::skin::Base *skin)
    {
        Base *body=table->getBody();
        int width=table->getPadding().left+table->getPadding().right
            +body->getPadding().left+body->getPadding().right
            +body->getMargin().left+body->getMargin().right+skin->Metrics.ScrollBarThickness;
        for(int column=0; column<table->getColumnCount(); ++column)
        {
            auto *header=table->getHeader()->getCells()[static_cast<size_t>(column)];
            const int caption=measureText(header->getFont(), header->getText()).x
                +header->getTextPadding().left+header->getTextPadding().right;
            table->setColumnWidth(column, std::max(table->getColumnWidth(column), caption));
            width+=table->getColumnWidth(column);
        }
        return width;
    }

    void measureMinimumWidths(gweni::skin::Base *skin)
    {
        if(!m_slots || !m_caches)
            return;
        Base *slots=m_slots->getParent();
        m_slotsWidth=tableWidth(m_slots, skin)+slots->getPadding().left+slots->getPadding().right;
        Base *caches=m_caches->getParent();
        m_cachesWidth=tableWidth(m_caches, skin);
        for(Base *child:caches->getChildren())
        {
            int width=0;
            if(auto *label=gweni::gweni_cast<gweni::controls::Label>(child))
            {
                // Stable bounds for the compact summary and subset: polls must not move the breakpoint.
                const std::string sample=label->getName()=="cache-summary"?
                    "Enabled, empty | Unavailable / Unavailable | Unavailable entries | Unavailable hits":
                    (label->getName()=="cache-subset"?
                        "Displayed slots: 8 of 18446744073709551615 | Other telemetry: Unavailable":label->getText());
                width=measureText(label->getFont(), sample).x
                    +label->getTextPadding().left+label->getTextPadding().right;
            }
            else if(child!=m_caches)
            {
                for(Base *control:child->getChildren())
                    width+=control->getPreferredSize().width+control->getMargin().left+control->getMargin().right;
                width+=child->getPadding().left+child->getPadding().right;
            }
            m_cachesWidth=std::max(m_cachesWidth, width+child->getMargin().left+child->getMargin().right);
        }
        m_cachesWidth+=caches->getPadding().left+caches->getPadding().right;
    }

    int minimumWidth() const
    {
        int width=m_slotsWidth+m_cachesWidth;
        for(Base *card:m_children)
            width+=card->getMargin().left+card->getMargin().right;
        return width;
    }

    bool beside() const { return getWidth()>=minimumWidth(); }

    gweni::controls::DataTable *m_slots=nullptr;
    gweni::controls::DataTable *m_caches=nullptr;
    int m_slotsWidth=0;
    int m_cachesWidth=0;
};

std::string heapToolTip(const nlohmann::json &gpu)
{
    if(!gpu.is_object())
        return std::string();
    const nlohmann::json heaps=gpu.value("memory_heaps", nlohmann::json::array());
    if(!heaps.is_array() || heaps.empty())
        return std::string();

    const bool budget=flag(gpu, "has_memory_budget");
    std::string tip=budget?"Vulkan Memory Heaps (VK_EXT_memory_budget)":"Vulkan Memory Heaps";
    for(const nlohmann::json &heap:heaps)
    {
        tip+="\nHeap "+std::to_string(static_cast<int>(number(heap, "index")))+" ["
            +(flag(heap, "device_local")?"DEVICE_LOCAL":"host")+"]: size "+formatMb(number(heap, "size_mb"));
        if(budget)
        {
            const double available=std::max(0.0, number(heap, "budget_mb")-number(heap, "usage_mb"));
            tip+=", budget "+formatMb(number(heap, "budget_mb"))+", used "+formatMb(number(heap, "usage_mb"))
                +", avail "+formatMb(available);
        }
    }
    if(!budget)
        tip+="\nVK_EXT_memory_budget not available";
    return tip;
}

std::string allocationToolTip(const nlohmann::json &model)
{
    std::string tip;
    if(!model.is_object())
        return tip;
    const nlohmann::json allocations=model.value("device_allocations", nlohmann::json::object());

    if(allocations.is_object())
    {
        for(auto it=allocations.begin(); it!=allocations.end(); ++it)
        {
            const nlohmann::json &allocation=it.value();
            if(!tip.empty())
                tip+="\n";
            tip+=text(allocation, "device_name", it.key())+": Model "+formatFixed(number(allocation, "model_buffer_mb"), 0)
                +" MB | KV "+formatFixed(number(allocation, "kv_cache_buffer_mb"), 0)+" MB";
            if(number(allocation, "rs_buffer_mb")>0)
                tip+=" | Recurrent state "+formatFixed(number(allocation, "rs_buffer_mb"), 0)+" MB";
            tip+=" | Compute "+formatFixed(number(allocation, "compute_buffer_mb"), 0)
                +" MB | "+formatFixed(number(allocation, "total_mb"), 0)+" MB total";
        }
    }
    if(number(model, "cpu_mapped_buffer_mb")>0)
        tip+="\nCPU: "+formatFixed(number(model, "cpu_mapped_buffer_mb"), 0)+" MB mapped";
    if(number(model, "graph_splits")>1)
        tip+="\nGraph splits: "+formatFixed(number(model, "graph_splits"), 0);
    return tip;
}

std::string joinIndices(const nlohmann::json &indices)
{
    std::string out;
    if(!indices.is_array())
        return out;
    for(const nlohmann::json &index:indices)
    {
        if(!out.empty())
            out+=", ";
        out+=index.is_number()?std::to_string(index.get<int>()):index.dump();
    }
    return out;
}

/// A slot's state as the table shows it, and its colour.
std::pair<std::string, gweni::Color> slotState(const std::string &state)
{
    if(state=="generating")
        return {"Generating", palette::good};
    if(state=="prefill")
        return {"Prefill", palette::accent};
    return {state=="idle"?"Idle":state, palette::muted};
}

std::string stageName(const std::string &stage)
{
    static const std::map<std::string, std::string> names={
        {"queued", "Queued"}, {"tokenizing", "Tokenizing"}, {"waiting", "Waiting"}, {"inferring", "Inferring"}};
    auto name=names.find(stage);
    return name==names.end()?stage:name->second;
}

}//namespace

OverviewPanel::OverviewPanel(gweni::controls::Base *page, DataSource &data, std::function<void()> refresh):
    m_data(data),
    m_refresh(std::move(refresh)),
    m_page(page),
    m_vram(page, data, m_refresh)
{
    m_scroll=page->newChild<OverviewScroll>();
    m_scroll->setDock(gweni::DockPosition::Center);
    m_scroll->setScroll(false, true);
    m_scroll->setAutoHideBars(false);

    gweni::controls::Base *content=m_scroll->newChild<gweni::controls::Base>();
    content->setDock(gweni::DockPosition::Top);

    gweni::controls::Base *topRow=content->newChild<OverviewCards>();
    topRow->setDock(gweni::DockPosition::Top);

    gweni::controls::Base *performance=addCard(topRow, "PERFORMANCE", gweni::DockPosition::None, 0, 138);
    performance->setSizeFlags({gweni::SizeFlag::Expand, gweni::SizeFlag::Fixed});
    for(const char *name:{"Prompt Speed", "Generation Speed", "Active Requests", "Total Inferences", "Model Swaps"})
        m_stats.emplace_back(name, addStatRow(performance, name));

    gweni::controls::Base *memory=addCard(topRow, "SYSTEM MEMORY", gweni::DockPosition::None, 0, 138);
    memory->setSizeFlags({gweni::SizeFlag::Expand, gweni::SizeFlag::Fixed});
    for(const char *name:{"Total RAM", "Free RAM", "CPU Cores", "CPU Usage"})
        m_stats.emplace_back(name, addStatRow(memory, name));
    m_cpuBar=memory->newChild<gweni::controls::ProgressBar>();
    m_cpuBar->setDock(gweni::DockPosition::Top);
    m_cpuBar->setHeight(10);
    m_cpuBar->setAutoLabel(false);
    m_cpuBar->setProgress(0.0f);

    gweni::controls::Base *speed=addCard(topRow, "PROCESSING SPEED OVER TIME", gweni::DockPosition::None, 0, 210);
    speed->setSizeFlags({gweni::SizeFlag::Expand, gweni::SizeFlag::Fixed});
    m_chart=speed->newChild<gweni::controls::Chart>();
    m_chart->setDock(gweni::DockPosition::Center);
    m_promptSeries=m_chart->addSeries("Prompt (tokens in/s)", gweni::controls::ChartSeriesType::Line, gweni::controls::ChartAxisSide::Left);
    m_generationSeries=m_chart->addSeries("Generation (tokens out/s)", gweni::controls::ChartSeriesType::Line, gweni::controls::ChartAxisSide::Right);
    m_chart->setXAxisType(gweni::controls::ChartXAxisType::Value);
    m_chart->setXRange(0.0, static_cast<double>(ChartPoints-1));
    m_chart->setLegendVisible(false);
    for(const char *text:{"Right axis, green: generation tokens out/s", "Left axis, blue: prompt tokens in/s"})
    {
        gweni::controls::Label *legend=speed->newChild<gweni::controls::Label>();
        legend->setText(text);
        legend->setTextColor(palette::muted);
        legend->setDock(gweni::DockPosition::Bottom);
    }

    gweni::controls::Base *gpus=addCard(content, "GPUS", gweni::DockPosition::Top, 0, 170);
    m_gpuList=gpus->newChild<gweni::controls::Base>();
    m_gpuList->setDock(gweni::DockPosition::Center);
    m_noGpus=m_gpuList->newChild<gweni::controls::Label>();
    m_noGpus->setText("No GPUs detected");
    m_noGpus->setTextColor(palette::muted);
    m_noGpus->setDock(gweni::DockPosition::Top);

    gweni::controls::Base *models=addCard(content, "LOADED MODELS", gweni::DockPosition::Top, 0, TableHeight+40);
    m_models=addTable(models, TableHeight, {{"Model", 200}, {"Variant", 90}, {"State", 90}, {"Context", 90}, {"Max Context", 100},
        {"GPU(s)", 70}, {"VRAM (MB)", 160}, {"RAM (MB)", 80}, {"Pinned / Locked", 110}, {"Actions", 190}});
    setRows(m_models, {}, "No models loaded");

    OverviewDiagnostics *diagnostics=content->newChild<OverviewDiagnostics>();
    diagnostics->setDock(gweni::DockPosition::Top);
    gweni::controls::Base *slots=addCard(diagnostics, "PARALLEL SLOTS", gweni::DockPosition::None, 0, TableHeight+40);
    m_slots=addTable(slots, TableHeight, {{"Model", 200}, {"Slot", 60}, {"State", 100}, {"Job", 80}, {"Tokens", 100}});
    setRows(m_slots, {}, "No slots");

    m_caches=addCard(diagnostics, "CHECKPOINTS & CACHES", gweni::DockPosition::None, 0, 210);
    m_caches->setSizeFlags({gweni::SizeFlag::Expand, gweni::SizeFlag::Fixed});
    auto cacheLabel=[this](const std::string &name, const std::string &caption)
    {
        gweni::controls::Label *label=m_caches->newChild<gweni::controls::Label>();
        label->setName(name);
        label->setText(caption);
        label->setDock(gweni::DockPosition::Top);
        return label;
    };
    cacheLabel("cache-shared-label", "Shared RAM snapshots — sessions + portable prefixes");
    m_cacheSummary=cacheLabel("cache-summary", "");
    m_cacheSummary->setToolTipText("Retained shared RAM / runtime-wide cap; entries are searchable snapshots. "
        "Hits are confirmed host restores. Large counts use decimal k/M/G/T/P/E; sizes use binary units. Exact bytes and full counters are in Details.");
    gweni::controls::Label *scope=cacheLabel("cache-scope",
        "Runtime-wide cap; restore within compatible engine generation/config.");
    scope->setTextColor(palette::muted);
    scope->setToolTipText("Any available compatible slot may restore shared portable prefixes while the source is busy "
        "or overwritten. Source slot IDs identify provenance, not ownership. Zero shared cap disables session "
        "snapshots and portable capture; resident reuse and slot rollback can still work.");
    gweni::controls::Base *rollback=m_caches->newChild<gweni::controls::Base>();
    rollback->setDock(gweni::DockPosition::Top);
    rollback->setHeight(22);
    rollback->setSizeFlags({gweni::SizeFlag::Expand, gweni::SizeFlag::Fixed});
    gweni::controls::Button *details=rollback->newChild<gweni::controls::Button>();
    details->setName("cache-details-button");
    details->setText("Details");
    details->setDock(gweni::DockPosition::Right);
    details->onPressCaller.addCallback(details, [this](gweni::event::Handler &, gweni::event::Info)
    {
        renderCaches(m_latestCacheStats);
        m_cacheDetails->setHidden(false);
        m_cacheDetails->makeModal();
    });
    gweni::controls::Label *rollbackLabel=rollback->newChild<gweni::controls::Label>();
    rollbackLabel->setText("Slot rollback checkpoints");
    rollbackLabel->setDock(gweni::DockPosition::Center);
    rollbackLabel->setToolTipText("Count / limit is per slot. Payload is serialized target + draft + drafter checkpoint "
        "bytes, separate from shared RAM and device allocations. Up to eight live Loaded-engine slots are displayed.");
    m_cacheSubset=cacheLabel("cache-subset", "");
    m_cacheSubset->setTextColor(palette::muted);
    m_cacheSlots=addTable(m_caches, 105, {{"Model", 140}, {"Slot", 60}, {"State", 110},
        {"Count / limit", 100}, {"Payload", 100}});
    m_cacheSlots->setName("cache-slots");
    m_cacheSlots->setDock(gweni::DockPosition::Center);
    diagnostics->setContent(m_slots, m_cacheSlots);

    m_cacheDetails=page->newChild<gweni::controls::WindowControl>();
    m_cacheDetails->setName("cache-details");
    m_cacheDetails->setTitle("Checkpoints & Caches — Details");
    m_cacheDetails->setDock(gweni::DockPosition::Center);
    m_cacheDetails->setMargin(gweni::Margin(8, 8, 8, 8));
    m_cacheDetails->setMinimumSize({0, 0});
    m_cacheDetails->disableResizing();
    m_cacheDetails->setDeleteOnClose(false);
    m_cacheDetails->setHidden(true);
    gweni::controls::Button *close=m_cacheDetails->newChild<gweni::controls::Button>();
    close->setName("cache-details-close");
    close->setText("Close Details");
    close->setDock(gweni::DockPosition::Bottom);
    close->onPressCaller.addCallback(close, [this](gweni::event::Handler &, gweni::event::Info)
    {
        m_cacheDetails->setHidden(true);
    });
    m_cacheDetailScroll=m_cacheDetails->newChild<OverviewScroll>();
    m_cacheDetailScroll->setName("cache-details-scroll");
    m_cacheDetailScroll->setDock(gweni::DockPosition::Center);
    m_cacheDetailScroll->setScroll(false, true);
    m_cacheDetailScroll->setAutoHideBars(false);

    gweni::controls::Base *lora=addCard(content, "LORA ADAPTERS", gweni::DockPosition::Top, 0, LoraTableHeight+40);
    m_lora=addTable(lora, LoraTableHeight, {{"Model", 200}, {"Id", 60}, {"Adapter", 300}, {"Scale", 100}});
    setRows(m_lora, {}, "No LoRA adapters loaded");

    gweni::controls::Base *requests=addCard(content, "ACTIVE REQUESTS", gweni::DockPosition::Top, 0, TableHeight+60);
    m_downloads=requests->newChild<gweni::controls::Base>();
    m_downloads->setDock(gweni::DockPosition::Top);
    m_downloads->setHeight(0);
    m_jobs=addTable(requests, TableHeight, {{"Job", 60}, {"Model", 200}, {"Status", 90}, {"Input Tokens", 100}, {"Output Tokens", 100},
        {"Prompt t/s", 80}, {"Gen t/s", 80}, {"Latency", 80}, {"Total Time", 80}});
    setRows(m_jobs, {}, "No active requests");

    gweni::controls::Base *recent=content->newChild<gweni::controls::Base>();
    recent->setDock(gweni::DockPosition::Top);
    recent->setHeight(TableHeight+40);
    gweni::controls::Base *inferences=addCard(recent, "RECENT INFERENCES", gweni::DockPosition::Left, 930, 0);
    m_inferences=addTable(inferences, TableHeight, {{"Job", 60}, {"Status", 90}, {"Model", 170}, {"Prompt t/s", 80},
        {"Gen t/s", 80}, {"Input", 70}, {"Output", 70}, {"Accepted", 70}, {"Wait", 60}, {"Processing", 80}, {"Total", 60}});
    setRows(m_inferences, {}, "No recent inferences");
    gweni::controls::Base *swaps=addCard(recent, "RECENT SWAPS", gweni::DockPosition::Center, 0, 0);
    m_swaps=addTable(swaps, TableHeight, {{"From", 150}, {"To", 150}, {"Time (ms)", 80}});
    setRows(m_swaps, {}, "No recent swaps");

    updateStats(nlohmann::json::object());
}

std::string OverviewPanel::stat(const std::string &name) const
{
    for(const auto &entry:m_stats)
    {
        if(entry.first==name)
            return entry.second->getText();
    }
    return std::string();
}

void OverviewPanel::setStat(const std::string &name, const std::string &value)
{
    for(const auto &entry:m_stats)
    {
        if(entry.first==name)
            entry.second->setText(value);
    }
}

void OverviewPanel::updateStats(const nlohmann::json &stats)
{
    const double promptRate=number(stats, "avg_prompt_tokens_per_second");
    const double generationRate=number(stats, "avg_generation_tokens_per_second");
    const double active=number(stats, "active_requests");
    setStat("Prompt Speed", formatRate(promptRate));
    setStat("Generation Speed", formatRate(generationRate));
    setStat("Active Requests", formatFixed(active, 0));

    if(stats.contains("hardware") && stats["hardware"].is_object())
    {
        const nlohmann::json &hardware=stats["hardware"];
        const double cpu=number(hardware, "cpu_utilization_percent");
        setStat("Total RAM", formatMb(number(hardware, "total_ram_mb")));
        setStat("Free RAM", formatMb(number(hardware, "free_ram_mb")));
        setStat("CPU Cores", formatFixed(number(hardware, "cpu_cores"), 0));
        setStat("CPU Usage", formatFixed(cpu, 1)+"%");
        m_cpuBar->setProgress(static_cast<float>(std::clamp(cpu/100.0, 0.0, 1.0)));
        if(!m_haveHardware && hardware.contains("gpus"))
            renderGpus(hardware["gpus"]);
    }

    if(stats.is_object() && !stats.empty())
    {
        // a rolling average outlives its requests: an idle server charts 0
        const bool idle=active==0;
        m_promptHistory.push_back(idle?0.0:promptRate);
        m_generationHistory.push_back(idle?0.0:generationRate);
        while(m_promptHistory.size()>ChartPoints)
            m_promptHistory.pop_front();
        while(m_generationHistory.size()>ChartPoints)
            m_generationHistory.pop_front();
        renderChart();
    }

    if(stats.contains("models") && stats["models"].is_array())
    {
        m_lastModels=stats["models"];
        // Cache-only updates must not rebuild the existing tables or GPU rows.
        for(nlohmann::json &model:m_lastModels)
        {
            if(!model.is_object() || !field(model, "slots").is_array())
                continue;
            for(nlohmann::json &slot:model["slots"])
            {
                if(!slot.is_object())
                    continue;
                slot.erase("checkpoints");
                slot.erase("reuse");
            }
        }
        renderModels(m_lastModels);
    }
    m_latestCacheStats=stats;
    renderCaches(m_latestCacheStats);
}

void OverviewPanel::updateHardware(const nlohmann::json &hardware)
{
    if(!hardware.is_object() || !hardware.contains("gpus"))
        return;
    m_haveHardware=true;
    renderGpus(hardware["gpus"]);
}

void OverviewPanel::updateHistory(const nlohmann::json &history)
{
    if(!history.is_array())
        return;

    setStat("Total Inferences", std::to_string(history.size()));

    std::vector<std::vector<std::string>> rows;
    for(size_t i=0; i<history.size() && i<10; ++i)
    {
        const nlohmann::json &run=history[history.size()-1-i];
        const bool cancelled=flag(run, "cancelled");
        // speculative decoding: the share of the drafted tokens the model kept
        const double drafted=number(run, "draft_tokens");
        std::string promptSpeed=formatFixed(number(run, "prompt_tokens_per_second"), 1);
        std::string generationSpeed=formatFixed(number(run, "generation_tokens_per_second"), 1);
        std::string input=formatFixed(number(run, "prompt_tokens"), 0);
        std::string output=formatFixed(number(run, "completion_tokens"), 0);
        const std::string modality=text(run, "modality");
        if(modality=="speech" || modality=="transcription")
        {
            // no tokens: characters, seconds of audio, and the speed as a multiple of real time
            const std::string seconds=number(run, "audio_seconds")>0?formatFixed(number(run, "audio_seconds"), 1)+" s":"-";
            promptSpeed="-";
            generationSpeed=number(run, "realtime_factor")>0?formatFixed(number(run, "realtime_factor"), 1)+"x":"-";
            input=modality=="speech"?formatFixed(number(run, "audio_characters"), 0)+" ch":seconds;
            output=modality=="speech"?seconds:"text";
        }
        rows.push_back({number(run, "job_id")>0?"#"+run["job_id"].dump():"-",
            cancelled?"Cancelled":"Complete",
            text(run, "model"),
            promptSpeed,
            generationSpeed,
            input,
            output,
            drafted>0?formatFixed(100.0*number(run, "draft_accepted_tokens")/drafted, 0)+"%":"-",
            formatElapsedMs(number(run, "latency_ms")),
            formatElapsedMs(number(run, "total_time_ms")),
            formatElapsedMs(number(run, "latency_ms")+number(run, "total_time_ms"))});
    }
    setRows(m_inferences, rows, "No recent inferences");
    for(int i=0; i<static_cast<int>(rows.size()); ++i)
        m_inferences->getRow(i)->getCell(1)->setTextColor(rows[i][1]=="Cancelled"?palette::bad:palette::good);
}

void OverviewPanel::updateSwaps(const nlohmann::json &swaps)
{
    if(!swaps.is_array())
        return;

    setStat("Model Swaps", std::to_string(swaps.size()));

    std::vector<std::vector<std::string>> rows;
    for(size_t i=0; i<swaps.size() && i<10; ++i)
    {
        const nlohmann::json &swap=swaps[swaps.size()-1-i];
        const std::string from=text(swap, "from");
        rows.push_back({from.empty()?"-":from, text(swap, "to"), formatFixed(number(swap, "time_ms"), 1)});
    }
    setRows(m_swaps, rows, "No recent swaps");
}

void OverviewPanel::updateJobs(const nlohmann::json &jobs)
{
    std::vector<std::vector<std::string>> rows;
    auto metric=[](const nlohmann::json &job, const char *key, bool elapsed=false)
    {
        const auto value=job.find(key);
        if(value==job.end() || !value->is_number())
            return std::string("-");
        const double measured=value->get<double>();
        if(!std::isfinite(measured) || measured<0.0)
            return std::string("-");
        return elapsed?formatElapsedMs(measured):formatFixed(measured, 1);
    };

    if(jobs.is_array())
    {
        for(const nlohmann::json &job:jobs)
        {
            rows.push_back({job.contains("id")?"#"+job["id"].dump():"-",
                text(job, "model"),
                stageName(text(job, "stage")),
                formatThousands(static_cast<long long>(number(job, "prompt_tokens"))),
                formatThousands(static_cast<long long>(number(job, "completion_tokens"))),
                metric(job, "prompt_tokens_per_second"),
                metric(job, "generation_tokens_per_second"),
                metric(job, "latency_ms", true),
                formatFixed(number(job, "elapsed_ms")/1000.0, 1)+"s"});
        }
    }
    setRows(m_jobs, rows, "No active requests");
}

void OverviewPanel::updateDownloads(const nlohmann::json &downloads)
{
    const nlohmann::json list=downloads.is_object()?downloads.value("downloads", nlohmann::json::array()):nlohmann::json::array();
    const std::string shown=list.dump();
    if(shown==m_shownDownloads)
        return;
    m_shownDownloads=shown;
    showDownloads(m_downloads, list);
}

void OverviewPanel::renderChart()
{
    std::vector<gweni::controls::ChartPoint> prompt;
    std::vector<gweni::controls::ChartPoint> generation;

    // the newest point at the right edge, the older ones to its left
    const double first=static_cast<double>(ChartPoints-m_promptHistory.size());
    for(size_t i=0; i<m_promptHistory.size(); ++i)
        prompt.emplace_back(first+static_cast<double>(i), m_promptHistory[i]);
    for(size_t i=0; i<m_generationHistory.size(); ++i)
        generation.emplace_back(first+static_cast<double>(i), m_generationHistory[i]);
    m_chart->setSeriesPoints(m_promptSeries, std::move(prompt));
    m_chart->setSeriesPoints(m_generationSeries, std::move(generation));
}

void OverviewPanel::renderGpus(const nlohmann::json &gpus)
{
    if(!gpus.is_array())
        return;
    const std::string shown=gpus.dump()+m_lastModels.dump();
    if(shown==m_shownGpus)
        return;
    m_shownGpus=shown;

    // the models loaded on each GPU, with their share of its memory
    std::map<int, std::string> gpuModels;
    for(const nlohmann::json &model:m_lastModels)
    {
        if(text(model, "state")!="Loaded" || !model.contains("gpu_indices") || !model["gpu_indices"].is_array())
            continue;
        for(const nlohmann::json &index:model["gpu_indices"])
        {
            if(!index.is_number())
                continue;
            const int gpu=index.get<int>();
            // its share of this GPU, the whole estimate when there is none
            double vram=model.contains("per_gpu_vram_mb")?number(model["per_gpu_vram_mb"], std::to_string(gpu).c_str()):0.0;
            if(vram==0)
                vram=number(model, "estimated_vram_mb");
            std::string &line=gpuModels[gpu];
            line+=(line.empty()?"":"   ")+text(model, "model")+" "+formatFixed(vram, 0)+"MB";
        }
    }

    if(m_gpuRows.size()!=gpus.size())
    {
        for(GpuRow &row:m_gpuRows)
            row.row->delayedDelete();
        m_gpuRows.clear();
        for(size_t i=0; i<gpus.size(); ++i)
        {
            GpuRow row;
            row.row=m_gpuList->newChild<gweni::controls::Base>();
            row.row->setDock(gweni::DockPosition::Top);
            row.row->setHeight(66);

            gweni::controls::Base *line=row.row->newChild<gweni::controls::Base>();
            line->setDock(gweni::DockPosition::Top);
            line->setHeight(22);
            row.name=line->newChild<gweni::controls::Label>();
            row.name->setDock(gweni::DockPosition::Left);
            row.overrideButton=line->newChild<gweni::controls::Button>();
            row.overrideButton->setText("Override VRAM");
            row.overrideButton->setDock(gweni::DockPosition::Left);
            fixWidth(row.overrideButton, 100);
            row.overrideButton->setMargin(gweni::Margin(8, 1, 0, 1));
            row.clearButton=line->newChild<gweni::controls::Button>();
            row.clearButton->setText("Clear");
            row.clearButton->setDock(gweni::DockPosition::Left);
            fixWidth(row.clearButton, 50);
            row.clearButton->setMargin(gweni::Margin(4, 1, 0, 1));
            row.memory=line->newChild<gweni::controls::Label>();
            row.memory->setDock(gweni::DockPosition::Center);
            row.memory->setTextAlignment(gweni::Alignment::Right | gweni::Alignment::CenterV);

            row.memoryBar=row.row->newChild<gweni::controls::ProgressBar>();
            row.memoryBar->setDock(gweni::DockPosition::Top);
            row.memoryBar->setHeight(10);
            row.memoryBar->setAutoLabel(false);

            row.utilization=row.row->newChild<gweni::controls::Label>();
            row.utilization->setDock(gweni::DockPosition::Top);
            row.models=row.row->newChild<gweni::controls::Label>();
            row.models->setDock(gweni::DockPosition::Top);
            row.models->setTextColor(palette::accent);
            m_gpuRows.push_back(row);
        }
    }
    m_noGpus->setHidden(!gpus.empty());

    for(size_t i=0; i<gpus.size(); ++i)
    {
        const nlohmann::json &gpu=gpus[i];
        GpuRow &row=m_gpuRows[i];
        const int index=static_cast<int>(number(gpu, "index"));
        const std::string backend=text(gpu, "backend");
        const bool unified=flag(gpu, "unified_memory");
        const bool overridden=flag(gpu, "vram_overridden");

        std::string memoryLabel="VRAM";
        double total=number(gpu, "vram_total_mb");
        double used=total-number(gpu, "vram_free_mb");
        if(unified && number(gpu, "gpu_accessible_ram_mb")>0)
        {
            memoryLabel="GPU Memory (unified)";
            total=number(gpu, "gpu_accessible_ram_mb");
            used=total-number(gpu, "gpu_accessible_ram_free_mb");
        }

        row.name->setText(text(gpu, "name")+" ("+backend+")"+(unified?"  Unified":"")+(overridden?"  [VRAM overridden]":""));
        row.memory->setText(memoryLabel+": "+formatMb(used)+" / "+formatMb(total));
        row.memory->setToolTipText(heapToolTip(gpu));
        row.memoryBar->setProgress(total>0?static_cast<float>(std::clamp(used/total, 0.0, 1.0)):0.0f);
        if(backend=="CUDA")
            row.utilization->setText("Utilization  "+formatFixed(number(gpu, "utilization_percent"), 0)+"%");
        else
            row.utilization->setText("Utilization  N/A ("+backend+")");
        row.models->setText(gpuModels[index]);
        row.clearButton->setHidden(!overridden);

        row.overrideButton->onPressCaller.removeHandler(row.overrideButton);
        row.overrideButton->onPressCaller.addCallback(row.overrideButton, [this, index, total](gweni::event::Handler &, gweni::event::Info)
        {
            promptVramOverride(index, total);
        });
        row.clearButton->onPressCaller.removeHandler(row.clearButton);
        row.clearButton->onPressCaller.addCallback(row.clearButton, [this, index](gweni::event::Handler &, gweni::event::Info)
        {
            clearVramOverride(index);
        });
    }
}

void OverviewPanel::renderModels(const nlohmann::json &models)
{
    const std::string shown=models.dump();
    if(shown==m_shownModels)
        return;
    m_shownModels=shown;

    renderSlots(models);
    renderLora(models);
    m_models->clear();
    if(models.empty())
    {
        setRows(m_models, {}, "No models loaded");
        return;
    }

    for(const nlohmann::json &model:models)
    {
        if(!model.is_object())
            continue;
        const std::string name=text(model, "model");
        const std::string state=text(model, "state");
        const bool pinned=flag(model, "pinned");
        const bool locked=flag(model, "locked");
        double vram=number(model, "estimated_vram_mb");
        if(vram==0)
            vram=number(model, "vram_usage_mb");

        gweni::controls::DataTableRow *row=m_models->addRow();
        row->setCellText(0, name);
        const std::string variant=text(model, "variant");
        row->setCellText(1, variant.empty()?"-":variant);
        row->setCellText(2, state);
        row->getCell(2)->setTextColor(stateColor(state));
        row->setCellText(3, number(model, "context_size")>0?formatThousands(static_cast<long long>(number(model, "context_size"))):"-");
        row->setCellText(4, number(model, "max_context_size")>0?formatThousands(static_cast<long long>(number(model, "max_context_size"))):"-");
        std::string gpus=joinIndices(model.value("gpu_indices", nlohmann::json::array()));
        row->setCellText(5, gpus.empty()?"-":gpus);
        std::string vramText=formatFixed(vram, 0);
        const nlohmann::json allocations=model.value("device_allocations", nlohmann::json::object());
        const nlohmann::json perGpu=model.value("per_gpu_vram_mb", nlohmann::json::object());
        if((!allocations.is_object() || allocations.empty()) && perGpu.is_object() && perGpu.size()>1)
        {
            std::string parts;
            for(auto it=perGpu.begin(); it!=perGpu.end(); ++it)
                parts+=(parts.empty()?"":", ")+std::string("GPU")+it.key()+":"+formatFixed(number(perGpu, it.key().c_str()), 0);
            vramText+=" ("+parts+")";
        }
        row->setCellText(6, vramText);
        row->getCell(6)->setToolTipText(allocationToolTip(model));
        row->setCellText(7, formatFixed(number(model, "ram_usage_mb"), 0));
        row->setCellText(8, pinned&&locked?"Pinned, Locked":(locked?"Locked":(pinned?"Pinned":"No")));

        gweni::controls::Base *actions=m_models->newChild<gweni::controls::Base>();
        std::vector<std::pair<std::string, std::string>> buttons;
        if(state=="Loaded" && !locked)
            buttons.push_back({"Unload", "unload"});
        if(state=="Ready" || state=="Unloaded")
            buttons.push_back({"Load", "load"});
        buttons.push_back(pinned?std::make_pair(std::string("Unpin"), std::string("unpin")):std::make_pair(std::string("Pin"), std::string("pin")));
        if(locked)
            buttons.push_back({"Unlock", "unlock"});
        else if(state=="Loaded")
            buttons.push_back({"Lock", "lock"});
        for(const auto &[caption, action]:buttons)
        {
            gweni::controls::Button *button=actions->newChild<gweni::controls::Button>();
            button->setText(caption);
            button->setName(action);
            button->setDock(gweni::DockPosition::Left);
            fixWidth(button, 56);
            button->setMargin(gweni::Margin(0, 0, 4, 0));
            button->onPressCaller.addCallback(button, [this, name, action=action](gweni::event::Handler &, gweni::event::Info)
            {
                modelAction(name, action);
            });
        }
        row->setCellContents(9, actions);
    }
}

void OverviewPanel::renderSlots(const nlohmann::json &models)
{
    std::vector<std::vector<std::string>> rows;
    std::vector<gweni::Color> colors;
    for(const nlohmann::json &model:models)
    {
        if(!model.is_object() || !model.contains("slots") || !model["slots"].is_array())
            continue;
        for(const nlohmann::json &slot:model["slots"])
        {
            const std::pair<std::string, gweni::Color> state=slotState(text(slot, "state"));
            const bool hasJob=slot.contains("job_id") && slot["job_id"].is_number();
            rows.push_back({text(model, "model"),
                "#"+formatFixed(number(slot, "id"), 0),
                state.first,
                hasJob?"#"+slot["job_id"].dump():"-",
                formatThousands(static_cast<long long>(number(slot, "tokens_used")))});
            colors.push_back(state.second);
        }
    }
    updateDiagnosticRows(m_slots, rows, "No slots");
    for(int i=0; i<static_cast<int>(rows.size()); ++i)
        m_slots->getRow(i)->getCell(2)->setTextColor(colors[i]);
}

void OverviewPanel::renderCaches(const nlohmann::json &stats)
{
    struct Line {
        std::string name;
        std::string text;
        bool muted=false;
    };
    std::vector<Line> lines;
    const nlohmann::json &host=field(stats, "session_cache");
    const std::optional<uint64_t> cap=cacheInteger(field(host, "cap_bytes"));
    const std::optional<uint64_t> entries=cacheInteger(field(host, "entries"));
    const std::string hostState=!cap?"Unavailable":(*cap==0?"Disabled (cap = 0 bytes)":
        (entries && *entries==0?"Enabled, empty":"Enabled"));
    m_cacheSummary->setText((!cap?"Unavailable":(*cap==0?"Disabled":(entries && *entries==0?"Enabled, empty":"Enabled")))
        +std::string(" | ")+cacheSize(field(host, "retained_bytes"))+" / "+cacheSize(field(host, "cap_bytes"))
        +" | "+cacheCount(field(host, "entries"))+" entries | "+cacheCount(field(host, "hits"))+" hits");
    lines.push_back({"cache-host-state", "Shared host snapshots: "+hostState+" | No TTL"});
    for(const char *name:{"retained_bytes", "reserved_bytes", "cap_bytes", "peak_owned_bytes",
        "entries", "hits", "misses", "evictions", "save_failures", "restore_failures", "portable_saves"})
    {
        const std::string unit=std::string(name).find("bytes")!=std::string::npos?" bytes":"";
        lines.push_back({"cache-host-"+std::string(name), std::string(name)+": "+cacheNumber(field(host, name), unit)});
    }
    lines.push_back({"cache-host-accounting",
        "Shared across all models. Retained includes pinned entries retired from lookup; reserved is in-progress allocations. "
        "Peak owned is the retained + reserved high-water mark; entries counts searchable snapshots only.", true});
    lines.push_back({"cache-host-events",
        "Runtime history: hits are confirmed host restores; misses have no eligible candidate. Evictions are capacity/LRU removals, "
        "excluding invalidation and failed entries. Counters and peak persist until runtime reset or process exit.", true});
    lines.push_back({"cache-portable-publications",
        "portable_saves counts cumulative successful portable publications, not currently retained portable entries. "
        "Shared RAM holds completed sessions and portable prefixes under one runtime-wide allowance. Restore eligibility "
        "requires the matching loaded-engine generation/configuration. Any available compatible slot can restore while the "
        "source is busy or overwritten; source slot IDs identify provenance, not ownership.", true});

    const nlohmann::json &models=field(stats, "models");
    struct Summary {
        const nlohmann::json *model;
        const nlohmann::json *slot;
    };
    std::vector<Summary> summaries;
    size_t liveSlots=0;
    bool unavailable=!models.is_array();
    bool hasLoaded=false;
    if(models.is_array())
    {
        for(const nlohmann::json &model:models)
        {
            if(!model.is_object() || !field(model, "state").is_string())
            {
                unavailable=true;
                continue;
            }
            if(text(model, "state")!="Loaded")
                continue;
            hasLoaded=true;
            const nlohmann::json &slots=field(model, "slots");
            if(!slots.is_array())
            {
                unavailable=true;
                continue;
            }
            liveSlots+=slots.size();
            for(const nlohmann::json &slot:slots)
            {
                if(summaries.size()<CacheSlotSummaries)
                    summaries.push_back({&model, &slot});
            }
        }
    }
    CacheTotal count;
    CacheTotal payload;
    for(const Summary &summary:summaries)
    {
        const nlohmann::json &checkpoints=field(*summary.slot, "checkpoints");
        count.add(field(checkpoints, "count"));
        payload.add(field(checkpoints, "payload_bytes"));
    }
    std::string totals;
    if(unavailable && summaries.empty())
        totals="Live slot telemetry: Unavailable";
    else if(summaries.empty())
        totals=std::string(hasLoaded?"No live slots (not applicable or no engine)":"No live slots")
            +" | Checkpoints: 0 | Payload: 0 bytes";
    else
        totals="Displayed live slots: "+std::to_string(summaries.size())+" of "+std::to_string(liveSlots)
            +" | Checkpoints: "+count.shown()+" | Payload: "+payload.shown(" bytes")
            +(unavailable?" | Other slot telemetry: Unavailable":"");
    m_cacheSubset->setText((unavailable && summaries.empty()?"Live slot telemetry: Unavailable":
        "Displayed slots: "+std::to_string(summaries.size())+" of "+std::to_string(liveSlots))
        +(unavailable && !summaries.empty()?" | Other telemetry: Unavailable":""));
    std::vector<std::vector<std::string>> rows;
    for(const Summary &summary:summaries)
    {
        const nlohmann::json &checkpoints=field(*summary.slot, "checkpoints");
        rows.push_back({text(*summary.model, "model", "Unknown model"), "#"+cacheNumber(field(*summary.slot, "id")),
            checkpointState(checkpoints), cacheNumber(field(checkpoints, "count"))+" / "
                +cacheNumber(field(checkpoints, "max_per_slot")), cacheSize(field(checkpoints, "payload_bytes"))});
    }
    updateDiagnosticRows(m_cacheSlots, rows, unavailable?"Unavailable":"No live slots");
    lines.push_back({"cache-totals", totals});
    lines.push_back({"cache-payload-accounting",
        "Resident checkpoints: No TTL. Payload bytes = serialized target + draft + drafter; not allocator usage or total process RAM. "
        "Totals cover displayed slots only (up to 8); limits are per slot.", true});
    for(size_t i=0; i<summaries.size(); ++i)
    {
        const Summary &summary=summaries[i];
        const nlohmann::json &checkpoints=field(*summary.slot, "checkpoints");
        const std::string suffix="-"+std::to_string(i);
        lines.push_back({"cache-slot"+suffix, text(*summary.model, "model", "Unknown model")
            +" | Slot #"+cacheNumber(field(*summary.slot, "id"))});
        lines.push_back({"cache-checkpoints"+suffix, checkpointState(checkpoints)
            +" | Checkpoints: "+cacheNumber(field(checkpoints, "count"))
            +" | Limit: "+cacheNumber(field(checkpoints, "max_per_slot"))+" per slot"
            +" | Payload: "+cacheNumber(field(checkpoints, "payload_bytes"), " bytes")});
        const nlohmann::json &reuse=field(*summary.slot, "reuse");
        for(const auto &event:std::vector<std::pair<std::string, std::string>>{
            {"resident", "Resident prefix"}, {"host_session", "Host restore"}, {"checkpoint", "Checkpoint restore"}})
        {
            const nlohmann::json &value=field(reuse, event.first.c_str());
            lines.push_back({"cache-"+event.first+suffix, event.second+": "+cacheNumber(field(value, "events"))
                +" events | Last: "+reuseAge(value), true});
        }
    }
    lines.push_back({"cache-reuse-policy",
        "Events and last-success ages belong to current engine incarnations. Resident prefix includes checkpoint restores; "
        "host restores are separate. Do not sum overlapping counts. Never used means zero confirmed events; unavailable ages are untracked.", true});
    lines.push_back({"cache-retention",
        "Host snapshots: capacity/LRU-managed, invalidated with engine generation. Resident checkpoints: pruned/replaced with prompt state "
        "or checkpoint limits; cleared on invalidation. Configured affinity protection is a soft replacement preference, not guaranteed retention or expiry.", true});
    lines.push_back({"cache-memory-policy",
        "A zero host cap disables shared session snapshots and portable capture; resident prompt reuse and rollback checkpointing can still work. "
        "Resident prompt state, host snapshots, "
        "checkpoint payloads and device KV/recurrent allocations are separate measures. Host snapshots already include their rollback anchors.", true});

    while(m_cacheLines.size()<lines.size())
    {
        auto *label=m_cacheDetailScroll->newChild<gweni::controls::Label>();
        label->setDock(gweni::DockPosition::Top);
        label->setWrap(true);
        m_cacheLines.push_back(label);
    }
    for(size_t i=0; i<m_cacheLines.size(); ++i)
    {
        auto *label=m_cacheLines[i];
        label->setHidden(i>=lines.size());
        if(i<lines.size())
        {
            const bool section=lines[i].name=="cache-host-state" || lines[i].name=="cache-totals"
                || lines[i].name.find("cache-slot")==0;
            label->setName(lines[i].name);
            label->setText(lines[i].text);
            if(lines[i].muted)
                label->setTextColor(palette::muted);
            else if(section)
                label->setTextColor(palette::accent);
            else
                label->clearTextColor();
            label->setMargin(gweni::Margin(0, i>0 && section?8:0, 0, 2));
        }
    }
}

void OverviewPanel::renderLora(const nlohmann::json &models)
{
    std::vector<std::vector<std::string>> rows;
    std::vector<bool> off;
    for(const nlohmann::json &model:models)
    {
        if(!model.is_object() || !model.contains("lora_adapters") || !model["lora_adapters"].is_array())
            continue;
        for(const nlohmann::json &adapter:model["lora_adapters"])
        {
            const double scale=number(adapter, "scale");
            rows.push_back({text(model, "model"), "#"+formatFixed(number(adapter, "id"), 0), text(adapter, "name"),
                scale==0.0?"0 (off)":formatFixed(scale, 2)});
            off.push_back(scale==0.0);
        }
    }
    setRows(m_lora, rows, "No LoRA adapters loaded");
    for(int i=0; i<static_cast<int>(rows.size()); ++i)
        m_lora->getRow(i)->getCell(3)->setTextColor(off[i]?palette::muted:palette::good);
}

bool OverviewPanel::reportFailure(const Response &response, const std::string &what)
{
    if(response.ok || (response.status>=200 && response.status<300))
        return false;
    notify(m_page, gweni::controls::ToastKind::Negative, what+" failed: "+response.error);
    return true;
}

void OverviewPanel::modelAction(const std::string &name, const std::string &action)
{
    m_data.postJson("/api/models/"+urlEncode(name)+"/"+action, nlohmann::json::object(), [this, name, action](const Response &response)
    {
        if(!reportFailure(response, action+" "+name) && m_refresh)
            m_refresh();
    });
}

void OverviewPanel::promptVramOverride(int gpuIndex, double currentMb)
{
    m_vram.prompt(gpuIndex, currentMb);
}

void OverviewPanel::setVramOverride(int gpuIndex, const std::string &input)
{
    m_vram.set(gpuIndex, input);
}

void OverviewPanel::clearVramOverride(int gpuIndex)
{
    m_vram.clear(gpuIndex);
}

}//namespace dashboard
}//namespace arbiterAI
