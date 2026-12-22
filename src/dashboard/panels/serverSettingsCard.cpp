#include "serverSettingsCard.h"
#include "widgets.h"

namespace arbiterAI
{
namespace dashboard
{

namespace
{

const int RowHeight=24;
const int RowStep=RowHeight+2;
const int GroupHeight=26;
const int Chrome=30+20+RowHeight+10+14;

std::string stringField(const nlohmann::json &object, const char *key)
{
    if(object.contains(key) && object[key].is_string())
        return object[key].get<std::string>();
    return "";
}

/// a whole number; an empty field is none, not 0
bool wholeNumber(const std::string &value, long long &number)
{
    std::string digits=value;
    bool negative=!digits.empty() && digits[0]=='-';
    if(negative)
        digits.erase(0, 1);
    if(digits.empty() || digits.size()>18 || digits.find_first_not_of("0123456789")!=std::string::npos)
        return false;
    number=std::stoll(digits);
    if(negative)
        number=-number;
    return true;
}

std::string selectedName(gweni::controls::ComboBox *combo)
{
    gweni::controls::Label *item=combo->getSelectedItem();
    return item?item->getName():std::string();
}

}//namespace

ServerSettingsCard::ServerSettingsCard(gweni::controls::Base *parent, DataSource &data, std::function<void()> resized):
    m_data(data),
    m_resized(std::move(resized))
{
    m_card=addCard(parent, "SERVER SETTINGS", gweni::DockPosition::Top, 0, 0);

    m_status=m_card->newChild<gweni::controls::Label>();
    m_status->setText("The server's configuration file. Settings marked \"now\" apply when saved; the others after a restart.");
    m_status->setDock(gweni::DockPosition::Top);
    m_status->setHeight(20);
    m_status->setTextColor(gweni::Color(200, 204, 220));

    m_rows=m_card->newChild<gweni::controls::Base>();
    m_rows->setDock(gweni::DockPosition::Top);
    m_rows->setHeight(0);

    gweni::controls::Base *row=m_card->newChild<gweni::controls::Base>();
    row->setDock(gweni::DockPosition::Top);
    row->setHeight(RowHeight+4);
    row->setMargin(gweni::Margin(0, 6, 0, 0));
    m_save=row->newChild<gweni::controls::Button>();
    m_save->setText("Save");
    m_save->setDock(gweni::DockPosition::Left);
    fixWidth(m_save, 90);
    m_save->setDisabled(true);
    m_save->onPressCaller.addCallback(m_save, [this](gweni::event::Handler &, gweni::event::Info)
    {
        save();
    });
    m_message=row->newChild<gweni::controls::Label>();
    m_message->setDock(gweni::DockPosition::Center);
    m_message->setMargin(gweni::Margin(12, 0, 0, 0));
    m_message->setText("");

    layout();
}

void ServerSettingsCard::layout()
{
    m_rows->setHeight(m_rowsHeight);
    m_height=Chrome+m_rowsHeight;
    m_card->setHeight(m_height);
}

void ServerSettingsCard::build(const nlohmann::json &settings)
{
    gweni::controls::Base::List previous=m_rows->getChildren();
    for(gweni::controls::Base *child:previous)
        child->delayedDelete();
    m_rowList.clear();
    m_keys.clear();
    m_rowsHeight=0;

    std::string group;
    for(const nlohmann::json &setting:settings)
    {
        if(!setting.is_object() || stringField(setting, "key").empty())
            continue;
        if(stringField(setting, "group")!=group)
        {
            group=stringField(setting, "group");
            gweni::controls::Label *heading=m_rows->newChild<gweni::controls::Label>();
            heading->setText(group);
            heading->setDock(gweni::DockPosition::Top);
            heading->setHeight(GroupHeight-4);
            heading->setMargin(gweni::Margin(0, 4, 0, 0));
            heading->setTextColor(palette::info);
            m_rowsHeight+=GroupHeight;
        }

        Row row;
        row.key=stringField(setting, "key");
        row.label=stringField(setting, "label");
        row.type=stringField(setting, "type");
        row.live=stringField(setting, "applies")=="now";
        if(setting.contains("minimum") && setting["minimum"].is_number_integer())
            row.minimum=setting["minimum"].get<long long>();
        if(setting.contains("maximum") && setting["maximum"].is_number_integer())
        {
            row.maximum=setting["maximum"].get<long long>();
            row.hasMaximum=true;
        }

        gweni::controls::Base *line=m_rows->newChild<gweni::controls::Base>();
        line->setDock(gweni::DockPosition::Top);
        line->setHeight(RowHeight);
        line->setMargin(gweni::Margin(0, 1, 0, 1));
        gweni::controls::Label *label=line->newChild<gweni::controls::Label>();
        label->setText(row.label.empty()?row.key:row.label);
        label->setDock(gweni::DockPosition::Left);
        fixWidth(label, 360);

        if(row.type=="flag")
        {
            gweni::controls::Base *holder=line->newChild<gweni::controls::Base>();
            holder->setDock(gweni::DockPosition::Left);
            fixWidth(holder, 200);
            row.flag=holder->newChild<gweni::controls::CheckBox>();
            row.flag->setDock(gweni::DockPosition::Left);
            fixWidth(row.flag, 20);
        }
        else if(row.type=="choice")
        {
            row.choice=line->newChild<gweni::controls::ComboBox>();
            if(setting.contains("choices") && setting["choices"].is_array())
            {
                for(const nlohmann::json &option:setting["choices"])
                {
                    if(option.is_string())
                        row.choice->addItem(option.get<std::string>(), option.get<std::string>());
                }
            }
            row.choice->setDock(gweni::DockPosition::Left);
            fixWidth(row.choice, 200);
        }
        else if(row.type=="integer")
        {
            row.text=line->newChild<gweni::controls::TextBoxNumeric>();
            row.text->setDock(gweni::DockPosition::Left);
            fixWidth(row.text, 200);
        }
        else
        {
            row.text=line->newChild<gweni::controls::TextBox>();
            row.text->setDock(gweni::DockPosition::Left);
            fixWidth(row.text, 200);
        }

        row.inUse=line->newChild<gweni::controls::Label>();
        row.inUse->setDock(gweni::DockPosition::Center);
        row.inUse->setMargin(gweni::Margin(12, 0, 0, 0));

        m_rowsHeight+=RowStep;
        m_keys.push_back(row.key);
        m_rowList.push_back(row);
    }
    layout();
}

void ServerSettingsCard::show(Row &row, const nlohmann::json &setting)
{
    row.loaded=setting.contains("value")?setting["value"]:nlohmann::json();
    if(row.flag)
        row.flag->setChecked(row.loaded.is_boolean() && row.loaded.get<bool>());
    else if(row.choice)
        row.choice->selectItemByName(row.loaded.is_string()?row.loaded.get<std::string>():std::string(), false);
    else if(row.text)
    {
        if(row.loaded.is_string())
            row.text->setText(row.loaded.get<std::string>());
        else if(row.loaded.is_number_integer())
            row.text->setText(std::to_string(row.loaded.get<long long>()));
        else
            row.text->setText("");
    }

    std::string inUse=stringField(setting, "in_use");
    bool pending=setting.contains("restart_pending") && setting["restart_pending"].is_boolean() && setting["restart_pending"].get<bool>();
    if(row.live)
    {
        row.inUse->setText("now: "+inUse);
        row.inUse->setTextColor(palette::good);
    }
    else if(pending)
    {
        row.inUse->setText("restart to use; running with "+inUse);
        row.inUse->setTextColor(palette::warn);
    }
    else
    {
        row.inUse->setText("after a restart; running with "+inUse);
        row.inUse->setTextColor(palette::muted);
    }
}

void ServerSettingsCard::updateConfig(const nlohmann::json &config)
{
    if(!config.is_object())
        return;
    if(!config.contains("settings") || !config["settings"].is_array())
    {
        m_status->setText("This server does not report its settings; update it to edit them here.");
        m_status->setTextColor(palette::muted);
        m_save->setDisabled(true);
        return;
    }

    const nlohmann::json &settings=config["settings"];
    std::vector<std::string> keys;
    for(const nlohmann::json &setting:settings)
    {
        if(setting.is_object() && !stringField(setting, "key").empty())
            keys.push_back(stringField(setting, "key"));
    }
    if(keys!=m_keys)
    {
        build(settings);
        if(m_resized)
            m_resized();
    }

    for(const nlohmann::json &setting:settings)
    {
        if(!setting.is_object())
            continue;
        std::string key=stringField(setting, "key");
        for(Row &row:m_rowList)
        {
            if(row.key==key)
                show(row, setting);
        }
    }
    m_save->setDisabled(m_rowList.empty());
}

bool ServerSettingsCard::edited(const Row &row, nlohmann::json &value, std::string &error) const
{
    const std::string name=row.label.empty()?row.key:row.label;
    if(row.flag)
    {
        value=row.flag->isChecked();
        return true;
    }
    if(row.choice)
    {
        value=selectedName(row.choice);
        return true;
    }
    if(row.type=="integer")
    {
        long long number=0;
        if(!wholeNumber(row.text->getText(), number))
        {
            error=name+": a whole number, please";
            return false;
        }
        if(number<row.minimum || (row.hasMaximum && number>row.maximum))
        {
            error=name+": at least "+std::to_string(row.minimum)
                +(row.hasMaximum?" and at most "+std::to_string(row.maximum):std::string());
            return false;
        }
        value=number;
        return true;
    }
    value=row.text->getText();
    return true;
}

nlohmann::json ServerSettingsCard::changes(std::string &error) const
{
    nlohmann::json changed=nlohmann::json::object();
    for(const Row &row:m_rowList)
    {
        nlohmann::json value;
        if(!edited(row, value, error))
            return nlohmann::json::object();
        if(value!=row.loaded)
            changed[row.key]=value;
    }
    error.clear();
    return changed;
}

void ServerSettingsCard::save()
{
    std::string error;
    nlohmann::json changed=changes(error);
    if(!error.empty())
    {
        m_message->setText(error);
        m_message->setTextColor(palette::bad);
        return;
    }
    if(changed.empty())
    {
        m_message->setText("Nothing changed");
        m_message->setTextColor(palette::muted);
        return;
    }

    std::string restart;
    for(const Row &row:m_rowList)
    {
        if(!row.live && changed.contains(row.key))
            restart+=(restart.empty()?"":", ")+(row.label.empty()?row.key:row.label);
    }

    m_message->setText("Saving...");
    m_message->setTextColor(palette::muted);
    m_data.putJson("/api/server/config", nlohmann::json{{"settings", changed}}, [this, restart](const Response &response)
    {
        if(!response.ok)
        {
            m_message->setText("Save failed: "+response.error);
            m_message->setTextColor(palette::bad);
            return;
        }
        if(restart.empty())
        {
            m_message->setText("Saved; in use now");
            m_message->setTextColor(palette::good);
        }
        else
        {
            m_message->setText("Saved; restart the server for: "+restart);
            m_message->setTextColor(palette::warn);
        }
        updateConfig(response.json);
    });
}

gweni::controls::Base *ServerSettingsCard::editor(const std::string &key) const
{
    for(const Row &row:m_rowList)
    {
        if(row.key!=key)
            continue;
        if(row.flag)
            return row.flag;
        if(row.choice)
            return row.choice;
        return row.text;
    }
    return nullptr;
}

std::string ServerSettingsCard::inUse(const std::string &key) const
{
    for(const Row &row:m_rowList)
    {
        if(row.key==key)
            return row.inUse->getText();
    }
    return "";
}

}//namespace dashboard
}//namespace arbiterAI
