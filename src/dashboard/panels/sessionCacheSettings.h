#ifndef _ARBITERAI_DASHBOARD_SESSIONCACHESETTINGS_H_
#define _ARBITERAI_DASHBOARD_SESSIONCACHESETTINGS_H_

#include "data/dataSource.h"

#include <gweni/controls.h>
#include <gweni/controls/textBox.h>

#include <nlohmann/json.hpp>

#include <string>

namespace arbiterAI
{
namespace dashboard
{

/// The Config tab's Prompt Cache card: session_cache_ram_mb, the host RAM the
/// shared session cache may hold (0: off), and what the running cache holds
/// (/api/server/config's "session_cache"). Saved with PUT /api/server/config,
/// which applies it at once.
class SessionCacheSettings {
public:
    static constexpr int Height=170;

    SessionCacheSettings(gweni::controls::Base *parent, DataSource &data);

    /// a /api/server/config reply
    void updateConfig(const nlohmann::json &config);

    /// the edited allowance as PUT /api/server/config takes it
    nlohmann::json body() const;
    void save();

    const std::string &statusText() const { return m_status->getText(); }
    const std::string &message() const { return m_message->getText(); }
    gweni::controls::TextBox *ramMb() const { return m_ramMb; }
    gweni::controls::Button *saveButton() const { return m_save; }
    gweni::controls::Base *card() const { return m_card; }

private:
    DataSource &m_data;
    gweni::controls::Base *m_card;
    gweni::controls::Label *m_status;
    gweni::controls::TextBox *m_ramMb;
    gweni::controls::Button *m_save;
    gweni::controls::Label *m_message;
};

}//namespace dashboard
}//namespace arbiterAI

#endif//_ARBITERAI_DASHBOARD_SESSIONCACHESETTINGS_H_
