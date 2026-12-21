#include "sessionCacheSettings.h"
#include "widgets.h"

namespace arbiterAI
{
namespace dashboard
{

namespace
{

const int RowHeight=24;
const double BytesPerMb=1024.0*1024.0;

/// a whole number of MiB; an empty field is none, not 0
bool wholeMb(const std::string &text, long long &value)
{
    if(text.empty() || text.size()>9 || text.find_first_not_of("0123456789") != std::string::npos)
        return false;
    value=std::stoll(text);
    return true;
}

}//namespace

SessionCacheSettings::SessionCacheSettings(gweni::controls::Base *parent, DataSource &data):
    m_data(data)
{
    m_card=addCard(parent, "PROMPT CACHE (HOST RAM)", gweni::DockPosition::Top, 0, Height);

    gweni::controls::Label *about=m_card->newChild<gweni::controls::Label>();
    about->setText("Keeps finished conversations and prompt prefixes in RAM after their slot is reused, "
        "so a returning conversation is restored instead of prefilled again. Shared by all local models.");
    about->setDock(gweni::DockPosition::Top);
    about->setHeight(36);
    about->setWrap(true);
    about->setTextColor(gweni::Color(200, 204, 220));

    m_status=m_card->newChild<gweni::controls::Label>();
    m_status->setText("Now: ...");
    m_status->setDock(gweni::DockPosition::Top);
    m_status->setHeight(20);
    m_status->setTextColor(palette::muted);

    gweni::controls::Base *field=m_card->newChild<gweni::controls::Base>();
    field->setDock(gweni::DockPosition::Top);
    field->setHeight(RowHeight);
    field->setMargin(gweni::Margin(0, 6, 0, 1));
    gweni::controls::Label *label=field->newChild<gweni::controls::Label>();
    label->setText("RAM for the cache, MiB (0: off)");
    label->setDock(gweni::DockPosition::Left);
    fixWidth(label, 330);
    m_ramMb=field->newChild<gweni::controls::TextBoxNumeric>();
    m_ramMb->setDock(gweni::DockPosition::Left);
    fixWidth(m_ramMb, 100);
    m_ramMb->setText("0");

    gweni::controls::Base *row=m_card->newChild<gweni::controls::Base>();
    row->setDock(gweni::DockPosition::Top);
    row->setHeight(RowHeight+4);
    row->setMargin(gweni::Margin(0, 6, 0, 0));
    m_save=row->newChild<gweni::controls::Button>();
    m_save->setText("Save");
    m_save->setDock(gweni::DockPosition::Left);
    fixWidth(m_save, 90);
    m_save->onPressCaller.addCallback(m_save, [this](gweni::event::Handler &, gweni::event::Info)
    {
        save();
    });
    m_message=row->newChild<gweni::controls::Label>();
    m_message->setDock(gweni::DockPosition::Center);
    m_message->setMargin(gweni::Margin(12, 0, 0, 0));
    m_message->setText("");
}

void SessionCacheSettings::updateConfig(const nlohmann::json &config)
{
    if(!config.is_object())
        return;
    if(config.contains("session_cache_ram_mb") && config["session_cache_ram_mb"].is_number_integer())
        m_ramMb->setText(std::to_string(config["session_cache_ram_mb"].get<long long>()));

    if(!config.contains("session_cache") || !config["session_cache"].is_object())
    {
        m_status->setText("Now: unknown (this server does not report it)");
        m_status->setTextColor(palette::muted);
        return;
    }
    const nlohmann::json &cache=config["session_cache"];
    const double cap=number(cache, "cap_bytes");
    if(cap<=0)
    {
        m_status->setText("Now: off");
        m_status->setTextColor(palette::warn);
        return;
    }
    m_status->setText("Now: "+formatMb(cap/BytesPerMb)+" allowed, "+formatMb(number(cache, "retained_bytes")/BytesPerMb)
        +" held in "+formatThousands(static_cast<long long>(number(cache, "entries")))+" entries");
    m_status->setTextColor(palette::good);
}

nlohmann::json SessionCacheSettings::body() const
{
    long long value=0;
    return {{"session_cache_ram_mb", wholeMb(m_ramMb->getText(), value)?nlohmann::json(value):nlohmann::json(nullptr)}};
}

void SessionCacheSettings::save()
{
    long long value=0;
    if(!wholeMb(m_ramMb->getText(), value))
    {
        m_message->setText("The RAM must be a whole number of MiB (0: off)");
        m_message->setTextColor(palette::bad);
        return;
    }
    m_message->setText("Saving...");
    m_message->setTextColor(palette::muted);
    m_data.putJson("/api/server/config", body(), [this](const Response &response)
    {
        if(!response.ok)
        {
            m_message->setText("Save failed: "+response.error);
            m_message->setTextColor(palette::bad);
            return;
        }
        m_message->setText("Saved; in use now");
        m_message->setTextColor(palette::good);
        updateConfig(response.json);
    });
}

}//namespace dashboard
}//namespace arbiterAI
