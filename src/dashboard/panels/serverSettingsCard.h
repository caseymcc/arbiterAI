#ifndef _ARBITERAI_DASHBOARD_SERVERSETTINGSCARD_H_
#define _ARBITERAI_DASHBOARD_SERVERSETTINGSCARD_H_

#include "data/dataSource.h"

#include <gweni/controls.h>
#include <gweni/controls/textBox.h>

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace arbiterAI
{
namespace dashboard
{

/// The Config tab's Server Settings card: a form built from /api/server/config's
/// "settings" (key, label, type, value, limits, what is in use and whether it
/// applies now or after a restart). Saved with PUT /api/server/config
/// {"settings": {key: value}}, changed settings only.
class ServerSettingsCard {
public:
    ServerSettingsCard(gweni::controls::Base *parent, DataSource &data, std::function<void()> resized);

    /// a /api/server/config reply
    void updateConfig(const nlohmann::json &config);

    /// the changed settings as PUT /api/server/config takes them; empty with
    /// \p error set when a field does not hold a valid value
    nlohmann::json changes(std::string &error) const;
    void save();

    int height() const { return m_height; }

    /// the editor of \p key: a TextBox, a CheckBox or a ComboBox
    gweni::controls::Base *editor(const std::string &key) const;
    /// "in use" text of \p key
    std::string inUse(const std::string &key) const;
    const std::string &message() const { return m_message->getText(); }
    gweni::controls::Button *saveButton() const { return m_save; }
    gweni::controls::Base *card() const { return m_card; }

private:
    struct Row {
        std::string key;
        std::string label;
        std::string type;
        bool live=false;
        nlohmann::json loaded;
        long long minimum=0;
        long long maximum=0;
        bool hasMaximum=false;
        gweni::controls::TextBox *text=nullptr;
        gweni::controls::CheckBox *flag=nullptr;
        gweni::controls::ComboBox *choice=nullptr;
        gweni::controls::Label *inUse=nullptr;
    };

    void build(const nlohmann::json &settings);
    void show(Row &row, const nlohmann::json &setting);
    bool edited(const Row &row, nlohmann::json &value, std::string &error) const;
    void layout();

    DataSource &m_data;
    std::function<void()> m_resized;
    gweni::controls::Base *m_card;
    gweni::controls::Label *m_status;
    gweni::controls::Base *m_rows;
    gweni::controls::Button *m_save;
    gweni::controls::Label *m_message;
    std::vector<Row> m_rowList;
    std::vector<std::string> m_keys;
    int m_rowsHeight=0;
    int m_height=0;
};

}//namespace dashboard
}//namespace arbiterAI

#endif//_ARBITERAI_DASHBOARD_SERVERSETTINGSCARD_H_
