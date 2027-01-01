#include "configPanel.h"
#include "widgets.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <sstream>

namespace arbiterAI
{
namespace dashboard
{

namespace
{

const int RowHeight=24;
const int LabelHeight=18;

std::string runtimePropertyKey(const std::string &group, const std::string &key)
{
    const auto escaped=[](const std::string &part)
    {
        std::string result;
        for(char c:part)
        {
            if(c=='.' || c=='\\')
                result+='\\';
            result+=c;
        }
        return result;
    };
    return group.empty()?escaped(key):escaped(group)+"."+escaped(key);
}

std::string modelKey(const std::string &model, const std::string &variant)
{
    return model+"||"+variant;
}

std::string modelLabel(const std::string &model, const std::string &variant)
{
    return variant.empty()?model:model+" ("+variant+")";
}

std::string tokenLabel(int contextSize)
{
    return contextSize<1024?std::to_string(contextSize):formatFixed(contextSize/1024.0, 0)+"K";
}

std::string contextLabel(int contextSize)
{
    return contextSize<=0?"Auto":tokenLabel(contextSize);
}

// Context presets are Auto, whole 1K steps, and the supported maximum.
// Gweni's uniform notches cannot express that last, possibly partial step.
class ContextSlider: public gweni::controls::HorizontalSlider {
    GWENI_CONTROL_INLINE(ContextSlider, gweni::controls::HorizontalSlider) {}

public:
    void setFloatValue(float value, bool /*forceUpdate*/=true) override
    {
        // Gweni's setter now maps directly, bypassing setValueInternal.
        setValueInternal(positionForValue(value));
        redraw();
    }

    bool onKeyRight(bool down) override { return step(down, true); }
    bool onKeyUp(bool down) override { return step(down, true); }
    bool onKeyLeft(bool down) override { return step(down, false); }
    bool onKeyDown(bool down) override { return step(down, false); }

protected:
    void setValueInternal(float value) override
    {
        const float maximum=getMax();
        const float tokens=std::clamp(value, 0.0f, 1.0f)*maximum;
        const float lower=std::floor(tokens/1024.0f)*1024.0f;
        const float upper=std::min(lower+1024.0f, maximum);
        const float selected=tokens-lower<upper-tokens?lower:upper;
        // The base updates the thumb and sends the normal onValueChanged event.
        const bool clamp=m_clampToNotches;
        m_clampToNotches=false;
        gweni::controls::HorizontalSlider::setValueInternal(selected/maximum);
        m_clampToNotches=clamp;
    }

private:
    bool step(bool down, bool forward)
    {
        if(down)
        {
            const int current=static_cast<int>(std::lround(getFloatValue()));
            const int next=forward?(current/1024+1)*1024:std::max(0, (current-1)/1024)*1024;
            setFloatValue(std::min(static_cast<float>(next), getMax()), true);
        }
        return true;
    }
};

/// a label docked at the top of \p parent, \p height units
gweni::controls::Label *addLine(gweni::controls::Base *parent, const std::string &text, int height,
    const gweni::Color &color=palette::muted)
{
    gweni::controls::Label *label=parent->newChild<gweni::controls::Label>();
    label->setText(text);
    label->setTextColor(color);
    label->setDock(gweni::DockPosition::Top);
    label->setHeight(height);
    return label;
}

/// "name  [combo]" docked at the top of \p parent
gweni::controls::ComboBox *addChoice(gweni::controls::Base *parent, const std::string &name,
    const std::vector<std::pair<std::string, std::string>> &items, const std::string &selected, int labelWidth=170)
{
    gweni::controls::Base *row=parent->newChild<gweni::controls::Base>();
    row->setDock(gweni::DockPosition::Top);
    row->setHeight(RowHeight);
    row->setMargin(gweni::Margin(0, 1, 0, 1));
    if(!name.empty())
    {
        gweni::controls::Label *label=row->newChild<gweni::controls::Label>();
        label->setText(name);
        label->setDock(gweni::DockPosition::Left);
        fixWidth(label, labelWidth);
    }
    gweni::controls::ComboBox *combo=row->newChild<gweni::controls::ComboBox>();
    combo->setDock(gweni::DockPosition::Center);
    for(const auto &[label, value]:items)
        combo->addItem(label, value);
    combo->selectItemByName(selected, false);
    return combo;
}

/// "name  [text box]" docked at the top of \p parent
gweni::controls::TextBox *addField(gweni::controls::Base *parent, const std::string &name, const std::string &value, int labelWidth=170)
{
    gweni::controls::Base *row=parent->newChild<gweni::controls::Base>();
    row->setDock(gweni::DockPosition::Top);
    row->setHeight(RowHeight);
    row->setMargin(gweni::Margin(0, 1, 0, 1));
    gweni::controls::Label *label=row->newChild<gweni::controls::Label>();
    label->setText(name);
    label->setDock(gweni::DockPosition::Left);
    fixWidth(label, labelWidth);
    gweni::controls::TextBox *field=row->newChild<gweni::controls::TextBox>();
    field->setDock(gweni::DockPosition::Center);
    field->setText(value);
    return field;
}

std::string boolOption(const nlohmann::json &options, const std::string &key)
{
    if(!options.is_object() || !options.contains(key) || !options[key].is_boolean())
        return std::string();
    return options[key].get<bool>()?"true":"false";
}

/// an integer option as the combo item name it selects; empty when unset
std::string intOption(const nlohmann::json &options, const std::string &key)
{
    if(!options.is_object() || !options.contains(key) || !options[key].is_number_integer())
        return std::string();
    return std::to_string(options[key].get<int>());
}

/// \p value without trailing zeros: 3, 0.75
std::string formatNumber(double value)
{
    std::ostringstream out;
    out<<value;
    return out.str();
}

/// a list of strings as a row shows it: ";"-separated, a newline as \n
std::string stringListText(const nlohmann::json &value)
{
    std::string list;
    for(const nlohmann::json &item:value)
    {
        std::string text=item.is_string()?item.get<std::string>():item.dump();
        std::string escaped;
        for(char c:text)
            escaped+=c=='\n'?std::string("\\n"):std::string(1, c);
        list+=(list.empty()?"":";")+escaped;
    }
    return list;
}

/// \p text as strings separated by ";", \n as a newline; false when it holds none
bool stringList(const std::string &text, std::vector<std::string> &values)
{
    values.clear();
    std::string item;
    std::istringstream in(text);
    while(std::getline(in, item, ';'))
    {
        std::string unescaped;
        for(size_t i=0; i<item.size(); ++i)
        {
            if(item[i]=='\\' && i+1<item.size() && item[i+1]=='n')
            {
                unescaped+='\n';
                ++i;
            }
            else
                unescaped+=item[i];
        }
        if(!unescaped.empty())
            values.push_back(unescaped);
    }
    return !values.empty();
}

/// the object of \p options that holds \p option: its "group" object (the
/// sampling options' "sampling"), else \p options itself
const nlohmann::json &optionGroup(const nlohmann::json &options, const nlohmann::json &option)
{
    static const nlohmann::json empty=nlohmann::json::object();
    const std::string group=text(option, "group");
    if(group.empty())
        return options;
    if(!options.is_object() || !options.contains(group))
        return empty;
    return options[group];
}

/// the header above the rows of the options of \p group
std::string groupHeader(const std::string &group)
{
    if(group=="sampling")
        return "Sampling (defaults of a request's fields)";
    if(group=="speculative")
        return "Speculative Decoding";
    if(group.empty())
        return "Runtime Options";
    return group;
}

/// a saved option as the text a row shows; empty when unset
std::string optionText(const nlohmann::json &options, const std::string &key)
{
    if(!options.is_object() || !options.contains(key))
        return std::string();
    const nlohmann::json &value=options[key];
    if(value.is_string())
        return value.get<std::string>();
    if(value.is_boolean())
        return value.get<bool>()?"true":"false";
    if(value.is_array() && !value.empty() && value[0].is_string())
        return stringListText(value);
    if(value.is_array())
    {
        std::string list;
        for(const nlohmann::json &item:value)
            list+=(list.empty()?"":",")+formatNumber(item.is_number()?item.get<double>():0.0);
        return list;
    }
    if(value.is_number_float())
        return formatNumber(value.get<double>());
    return value.dump();
}

/// "Default", with the catalog's default when it has one
std::string defaultLabel(const nlohmann::json &option)
{
    if(!option.contains("default") || option["default"].is_null())
        return "Default";
    const nlohmann::json &value=option["default"];
    if(value.is_boolean())
        return std::string("Default (")+(value.get<bool>()?"Enabled":"Disabled")+")";
    if(value.is_array() && !value.empty() && value[0].is_string())
        return "Default ("+stringListText(value)+")";
    if(value.is_number_float())
        return "Default ("+formatNumber(value.get<double>())+")";
    return "Default ("+(value.is_string()?value.get<std::string>():value.dump())+")";
}

/// \p text as numbers separated by "," or "/" (llama.cpp's -ts); false for
/// anything else
bool numberList(const std::string &text, std::vector<double> &values)
{
    values.clear();
    std::string item;
    std::istringstream in(text);
    while(std::getline(in, item, ','))
    {
        std::istringstream parts(item);
        std::string part;
        while(std::getline(parts, part, '/'))
        {
            part.erase(0, part.find_first_not_of(' '));
            part.erase(part.find_last_not_of(' ')+1);
            char *end=nullptr;
            const double value=std::strtod(part.c_str(), &end);
            if(part.empty() || end!=part.c_str()+part.size())
                return false;
            values.push_back(value);
        }
    }
    return !values.empty();
}

/// \p text as a whole number; false for anything else
bool integerValue(const std::string &text, long long &value)
{
    if(text.empty())
        return false;
    const std::from_chars_result parsed=std::from_chars(text.data(), text.data()+text.size(), value);
    return parsed.ec==std::errc() && parsed.ptr==text.data()+text.size();
}

/// Validate a complete JSON value before touching the startup draft. For arrays,
/// the catalog's bounds and allowed values describe each item.
std::string runtimeValueError(const nlohmann::json &spec, const nlohmann::json &value)
{
    const std::string type=text(spec, "type");
    if(type=="array")
    {
        if(!value.is_array())
            return "a list";
        const std::string items=text(spec, "items");
        if(items!="number" && items!="integer" && items!="string")
            return "a supported list item type";
        nlohmann::json itemSpec=spec;
        itemSpec["type"]=items;
        for(size_t i=0; i<value.size(); ++i)
        {
            const std::string error=runtimeValueError(itemSpec, value[i]);
            if(!error.empty())
                return "item "+std::to_string(i+1)+" must be "+error;
        }
        return std::string();
    }
    if(type=="boolean")
    {
        if(!value.is_boolean())
            return "true or false";
    }
    else if(type=="integer")
    {
        if(!value.is_number_integer())
            return "a whole number";
    }
    else if(type=="number")
    {
        if(!value.is_number())
            return "a number";
    }
    else if(type=="string")
    {
        if(!value.is_string())
            return "text";
    }
    else
        return "a supported catalog type";

    if(value.is_number())
    {
        if(!std::isfinite(value.get<double>()))
            return "a finite number";
        if(spec.contains("minimum") && spec["minimum"].is_number() && value<spec["minimum"])
            return "at least "+spec["minimum"].dump();
        if(spec.contains("maximum") && spec["maximum"].is_number() && value>spec["maximum"])
            return "at most "+spec["maximum"].dump();
    }
    if(spec.contains("valid_values") && spec["valid_values"].is_array()
        && std::find(spec["valid_values"].begin(), spec["valid_values"].end(), value)==spec["valid_values"].end())
        return "one of "+spec["valid_values"].dump();
    return std::string();
}

class RuntimeMultiline: public gweni::controls::TextBoxMultiline {
    GWENI_CONTROL_INLINE(RuntimeMultiline, gweni::controls::TextBoxMultiline) {}
protected:
    // Saved JSON strings keep their original line endings and whitespace.
    bool normalizeText(const gweni::String &, gweni::String &) const override { return false; }
};

class RuntimeNumberInput: public gweni::controls::internal::DragNumberTextBox {
    GWENI_CONTROL_INLINE(RuntimeNumberInput, gweni::controls::internal::DragNumberTextBox) {}
protected:
    // Validate the complete input, including exponents and invalid text.
    bool isTextAllowed(const gweni::String &, int) override { return true; }
};

/// Keep invalid keyboard input visible rather than DragNumber's normal clamp.
class RuntimeNumber: public gweni::controls::DragNumber {
    GWENI_CONTROL_INLINE(RuntimeNumber, gweni::controls::DragNumber)
    {
        m_editBox=newChild<RuntimeNumberInput>();
        m_editBox->setOwner(this);
        m_editBox->setPlacement(gweni::controls::Placement::Owner);
        m_editBox->setHidden(true);
        m_editBox->onLostFocusCaller.addCallback(this, [this](gweni::event::Handler &, gweni::event::Info)
        {
            commitEdit(false);
        });
    }
public:
    nlohmann::json spec;
    std::function<void(const std::string &)> feedback;
    std::function<std::string(const nlohmann::json &)> submit;

    std::function<nlohmann::json()> currentValue;

    void exactInput(bool wasEditing)
    {
        if(!wasEditing && isEditing() && currentValue && currentValue().is_number())
        {
            getEditBox()->setText(currentValue().dump());
            getEditBox()->setSelectAllOnFocus(true);
        }
    }

    bool onKeyReturn(bool down) override
    {
        const bool editing=isEditing();
        const bool handled=gweni::controls::DragNumber::onKeyReturn(down);
        exactInput(editing);
        return handled;
    }

    void onMouseDoubleClickLeft(int x, int y) override
    {
        const bool editing=isEditing();
        gweni::controls::DragNumber::onMouseDoubleClickLeft(x, y);
        exactInput(editing);
    }

    void onMouseClickLeft(int x, int y, bool down) override
    {
        const bool editing=isEditing();
        gweni::controls::DragNumber::onMouseClickLeft(x, y, down);
        exactInput(editing);
    }

    void commitEdit(bool refocus=true) override
    {
        if(!isEditing())
            return;
        nlohmann::json value;
        std::string error;
        const std::string input=getEditBox()->getText();
        if(isInteger())
        {
            long long integer=0;
            if(integerValue(input, integer))
                value=integer;
            else
            {
                uint64_t positive=0;
                const std::from_chars_result parsed=std::from_chars(input.data(), input.data()+input.size(), positive);
                if(input.empty() || parsed.ec!=std::errc() || parsed.ptr!=input.data()+input.size())
                    error="a whole number";
                else
                    value=positive;
            }
        }
        else
        {
            char *end=nullptr;
            const double number=std::strtod(input.c_str(), &end);
            if(input.empty() || end!=input.c_str()+input.size())
                error="a number";
            else
                value=number;
        }
        if(error.empty())
            error=runtimeValueError(spec, value);
        if(!error.empty())
        {
            feedback(error);
            return;
        }
        gweni::controls::DragNumber::commitEdit(refocus);
        feedback(submit(value));
    }
};

std::string selectedName(gweni::controls::ComboBox *combo)
{
    gweni::controls::Label *item=combo->getSelectedItem();
    return item?item->getName():std::string();
}

}//namespace

nlohmann::json StartupModel::toJson() const
{
    nlohmann::json json={{"model", model}, {"variant", variant}, {"context_size", contextSize},
        {"runtime_options", runtimeOptions.is_object()?runtimeOptions:nlohmann::json::object()},
        {"devices", devices}, {"api_format", apiFormat}};
    if(locked)
        json["locked"]=true;
    return json;
}

StartupModel StartupModel::fromJson(const nlohmann::json &json)
{
    StartupModel entry;
    entry.model=text(json, "model");
    entry.variant=text(json, "variant");
    entry.contextSize=static_cast<int>(number(json, "context_size"));
    if(json.contains("runtime_options") && json["runtime_options"].is_object())
        entry.runtimeOptions=json["runtime_options"];
    if(json.contains("devices") && json["devices"].is_array())
    {
        for(const nlohmann::json &device:json["devices"])
        {
            if(device.is_number_integer())
                entry.devices.push_back(device.get<int>());
        }
    }
    entry.apiFormat=text(json, "api_format");
    entry.locked=flag(json, "locked");
    return entry;
}

ContextFit contextFit(const nlohmann::json &option, double vramMb)
{
    ContextFit fit;
    const double perThousand=number(option, "memory_per_1k_context_mb");
    if(perThousand<=0 || vramMb<=0)
        return fit;
    fit.known=true;
    const double baseMemory=number(option, "base_memory_mb");
    const double baseContext=number(option, "base_context_size");
    const int maximum=static_cast<int>(number(option, "max_context_size"));
    auto atMemory=[&](double memory)
    {
        const double context=baseContext+(memory-baseMemory)/perThousand*1024.0;
        if(context<=0)
            return 0;
        if(maximum>0 && context>=maximum)
            return maximum;
        return context<1024?static_cast<int>(std::floor(context)):static_cast<int>(std::floor(context/1024.0))*1024;
    };
    fit.likely=atMemory(0.85*vramMb);
    fit.tight=atMemory(vramMb);
    return fit;
}

ConfigPanel::ConfigPanel(gweni::controls::Base *page, DataSource &data):
    m_data(data),
    m_page(page),
    m_vram(page, data, [this]()
    {
        invalidateHardware();
        loadHardware();
    })
{
    m_scroll=page->newChild<gweni::controls::ScrollControl>();
    m_scroll->setDock(gweni::DockPosition::Center);
    m_scroll->setScroll(false, true);
    m_content=m_scroll->newChild<gweni::controls::Base>();
    m_content->setDock(gweni::DockPosition::Top);

    gweni::controls::Base *intro=addCard(m_content, "STARTUP CONFIGURATION", gweni::DockPosition::Top, 0, 60);
    addLine(intro, "Models listed here are loaded on server startup. Save & Load saves the server configuration and loads", LabelHeight, gweni::Color(200, 204, 220));
    addLine(intro, "the model now; Remove unloads it and removes it from the configuration.", LabelHeight, gweni::Color(200, 204, 220));

    m_message=m_content->newChild<gweni::controls::Label>();
    m_message->setDock(gweni::DockPosition::Top);
    m_message->setHeight(0);
    m_message->setText("");

    gweni::controls::Base *header=m_content->newChild<gweni::controls::Base>();
    header->setDock(gweni::DockPosition::Top);
    header->setHeight(RowHeight+8);
    gweni::controls::Label *title=header->newChild<gweni::controls::Label>();
    title->setText("STARTUP MODELS  - select models to load on startup and assign compute devices");
    title->setTextColor(palette::muted);
    title->setDock(gweni::DockPosition::Left);
    m_add=header->newChild<gweni::controls::Button>();
    m_add->setText("+ Add Model");
    m_add->setDock(gweni::DockPosition::Right);
    fixWidth(m_add, 110);
    // until the config arrives, which would replace what was added
    m_add->setDisabled(true);
    m_add->onPressCaller.addCallback(m_add, [this](gweni::event::Handler &, gweni::event::Info)
    {
        addModel();
    });

    m_list=m_content->newChild<gweni::controls::Base>();
    m_list->setDock(gweni::DockPosition::Top);

    m_gpuCard=addCard(m_content, "VRAM OVERRIDES", gweni::DockPosition::Top, 0, 0);
    addLine(m_gpuCard, "Override the reported VRAM of a GPU when the driver reports a wrong value, or to simulate other hardware. "
        "It applies to fit calculations at once.", LabelHeight, gweni::Color(200, 204, 220));
    m_gpuList=m_gpuCard->newChild<gweni::controls::Base>();
    m_gpuList->setDock(gweni::DockPosition::Top);

    m_serverSettings=std::make_unique<ServerSettingsCard>(m_content, m_data, [this]() { layoutContent(); });
    m_updates=std::make_unique<UpdateSettings>(m_content, m_data);

    renderModels();
    renderGpus();
}

bool ConfigPanel::loaded() const
{
    return m_configRequest.complete && m_catalogRequest.complete && m_hardwareRequest.complete
        && m_optionRequests.at("vulkan").complete && m_optionRequests.at("cuda").complete;
}

void ConfigPanel::load()
{
    if(!m_catalogRequest.complete && !m_catalogRequest.inFlight)
    {
        m_catalogRequest.inFlight=true;
        m_data.getJson("/api/runtime-options", [this](const Response &response)
        {
            m_catalogRequest.inFlight=false;
            if(!response.ok)
            {
                m_catalogError=response.error;
                renderModels();
                return;
            }
            updateCatalog(response.json);
        });
    }
    if(!m_configRequest.complete && !m_configRequest.inFlight)
    {
        m_configRequest.inFlight=true;
        m_data.getJson("/api/server/config", [this](const Response &response)
        {
            m_configRequest.inFlight=false;
            if(!response.ok)
            {
                m_message->setText("Failed to load the server configuration: "+response.error);
                m_message->setTextColor(palette::bad);
                m_message->setHeight(RowHeight);
                layoutContent();
                return;
            }
            m_message->setText("");
            m_message->setHeight(0);
            updateConfig(response.json);
        });
    }
    loadHardware();
    for(const char *accelerator:{"vulkan", "cuda"})
    {
        RequestState &request=m_optionRequests.at(accelerator);
        if(request.complete || request.inFlight)
            continue;
        request.inFlight=true;
        m_data.getJson(std::string("/api/server/startup-options?accelerator=")+accelerator,
            [this, accelerator](const Response &response)
        {
            RequestState &request=m_optionRequests.at(accelerator);
            request.inFlight=false;
            if(response.ok && response.json.is_object()
                && response.json.contains("options") && response.json["options"].is_array())
            {
                request.complete=true;
                updateOptions(response.json);
            }
        });
    }
}

void ConfigPanel::refreshHardware()
{
    m_hardwareRequest.complete=false;
    load();
}

void ConfigPanel::invalidateHardware()
{
    ++m_hardwareRevision;
    m_hardwareRequest.complete=false;
}

void ConfigPanel::loadHardware()
{
    if(m_hardwareRequest.complete || m_hardwareRequest.inFlight)
        return;
    m_hardwareRequest.inFlight=true;
    const uint64_t revision=m_hardwareRevision;
    m_data.getJson("/api/hardware", [this, revision](const Response &response)
    {
        m_hardwareRequest.inFlight=false;
        if(revision!=m_hardwareRevision)
        {
            loadHardware();
            return;
        }
        if(response.ok)
            updateHardware(response.json);
    });
}

void ConfigPanel::updateConfig(const nlohmann::json &config)
{
    if(!config.is_object())
        return;
    m_configRequest.complete=true;
    m_add->setDisabled(false);
    m_models.clear();
    m_statuses.clear();
    m_pendingProperties.clear();
    if(config.contains("startup_models") && config["startup_models"].is_array())
    {
        for(const nlohmann::json &entry:config["startup_models"])
            addEntry(StartupModel::fromJson(entry));
    }
    m_serverSettings->updateConfig(config);
    if(config.contains("updates"))
        m_updates->updateConfig(config["updates"]);
    renderModels();
}

void ConfigPanel::updateCatalog(const nlohmann::json &catalog)
{
    cancelRuntimeEdits();
    if(!catalog.is_object())
        m_catalogError="the reply is not an object";
    else if(!catalog.contains("runtime_options"))
        m_catalogError="the reply has no runtime_options list";
    else if(!catalog["runtime_options"].is_array())
        m_catalogError="runtime_options is not a list";
    else
        m_catalogError.clear();
    if(!m_catalogError.empty())
    {
        m_catalogRequest.complete=false;
        renderModels();
        return;
    }
    m_catalog.clear();
    for(const nlohmann::json &option:catalog["runtime_options"])
    {
        if(option.is_object() && !text(option, "name").empty())
            m_catalog.push_back(option);
    }
    m_catalogRequest.complete=true;
    m_catalogError.clear();
    renderModels();
}

const nlohmann::json *ConfigPanel::findCatalogOption(const std::string &name) const
{
    const nlohmann::json *found=nullptr;
    for(const nlohmann::json &option:m_catalog)
    {
        const std::string group=text(option, "group");
        const std::string key=text(option, "name");
        if(key==name || (!group.empty() && group+"."+key==name))
        {
            if(found)
                return nullptr;
            found=&option;
        }
    }
    return found;
}

const nlohmann::json *ConfigPanel::findCatalogOption(const std::string &group, const std::string &key) const
{
    for(const nlohmann::json &option:m_catalog)
    {
        if(text(option, "group")==group && text(option, "name")==key)
            return &option;
    }
    return nullptr;
}

void ConfigPanel::addEntry(StartupModel entry)
{
    entry.id=m_nextId++;
    m_models.push_back(std::move(entry));
}

size_t ConfigPanel::indexOf(uint64_t id) const
{
    for(size_t i=0; i<m_models.size(); ++i)
    {
        if(m_models[i].id==id)
            return i;
    }
    return m_models.size();
}

void ConfigPanel::updateHardware(const nlohmann::json &hardware)
{
    if(!hardware.is_object())
        return;
    m_hardwareRequest.complete=true;
    m_gpus=hardware.value("gpus", nlohmann::json::array());
    renderGpus();
    renderModels();
}

void ConfigPanel::updateOptions(const nlohmann::json &options)
{
    if(!options.is_object() || !options.contains("options") || !options["options"].is_array())
        return;
    m_optionReplies[text(options, "accelerator")]=options["options"];

    // Vulkan's entries first, then those only another accelerator offers, as
    // the old page merged them, whichever reply arrives first
    m_options.clear();
    auto merge=[this](const nlohmann::json &list)
    {
        for(const nlohmann::json &option:list)
        {
            if(!findOption(text(option, "model"), text(option, "variant")))
                m_options.push_back(option);
        }
    };
    auto vulkan=m_optionReplies.find("vulkan");
    if(vulkan!=m_optionReplies.end())
        merge(vulkan->second);
    for(const auto &[accelerator, list]:m_optionReplies)
    {
        if(accelerator!="vulkan")
            merge(list);
    }
    renderModels();
}

const nlohmann::json *ConfigPanel::findOption(const std::string &model, const std::string &variant) const
{
    for(const nlohmann::json &option:m_options)
    {
        if(text(option, "model")==model && text(option, "variant")==variant)
            return &option;
    }
    return nullptr;
}

double ConfigPanel::devicesVram(const StartupModel &entry) const
{
    double total=0;
    for(const nlohmann::json &gpu:m_gpus)
    {
        const int index=static_cast<int>(number(gpu, "index"));
        if(entry.devices.empty() || std::find(entry.devices.begin(), entry.devices.end(), index)!=entry.devices.end())
            total+=number(gpu, "vram_total_mb");
    }
    return total;
}

void ConfigPanel::addModel()
{
    addEntry(StartupModel());
    renderModels();
}

void ConfigPanel::removeModel(size_t index)
{
    if(index>=m_models.size())
        return;
    const std::string name=m_models[index].model;
    m_statuses.erase(m_models[index].id);
    m_pendingProperties.erase(m_models[index].id);
    m_models.erase(m_models.begin()+static_cast<std::ptrdiff_t>(index));
    renderModels();

    auto save=[this]()
    {
        saveAll([this](bool ok, const std::string &error)
        {
            if(!ok)
                notify(m_page, gweni::controls::ToastKind::Negative, "Saving the configuration failed: "+error);
        });
    };
    if(name.empty())
    {
        save();
        return;
    }
    // unloaded whether or not it was loaded, as the old page did
    m_data.postJson("/api/models/"+urlEncode(name)+"/unload", nlohmann::json::object(), [this, save](const Response &response)
    {
        if(response.status==409)
            notify(m_page, gweni::controls::ToastKind::Negative, "Still loaded: "+response.error);
        save();
    });
}

nlohmann::json ConfigPanel::configBody() const
{
    nlohmann::json models=nlohmann::json::array();
    for(const StartupModel &entry:m_models)
    {
        if(!entry.model.empty())
            models.push_back(entry.toJson());
    }
    return {{"startup_models", models}};
}

void ConfigPanel::saveAll(std::function<void(bool ok, const std::string &error)> done)
{
    m_data.putJson("/api/server/config", configBody(), [done](const Response &response)
    {
        done(response.ok, response.error);
    });
}

void ConfigPanel::saveAndLoad(size_t index)
{
    if(index>=m_models.size())
        return;
    const StartupModel entry=m_models[index];
    // by id: a removal or a re-render may move the entry before the replies come
    const uint64_t id=entry.id;
    if(entry.model.empty())
    {
        setStatus(id, "Select a model first.", palette::bad);
        return;
    }

    setSaving(id, true);
    setStatus(id, "Saving config...", palette::muted);

    auto finish=[this, id](const std::string &text, const gweni::Color &color)
    {
        setStatus(id, text, color);
        setSaving(id, false);
    };

    auto saveConfig=[this, entry, id, finish]()
    {
        if(indexOf(id)>=m_models.size())
            return;
        // Save the same selected-entry snapshot that the load will apply.
        // Other entries use their current drafts, including structural edits.
        nlohmann::json body={{"startup_models", nlohmann::json::array()}};
        for(const StartupModel &draft:m_models)
        {
            const StartupModel &saved=draft.id==id?entry:draft;
            if(!saved.model.empty())
                body["startup_models"].push_back(saved.toJson());
        }
        m_data.putJson("/api/server/config", body, [this, entry, id, finish](const Response &response)
        {
            if(!response.ok)
            {
                finish("Failed to save config: "+response.error, palette::bad);
                return;
            }
            if(indexOf(id)>=m_models.size())
                return;
            setStatus(id, "Loading model...", palette::muted);
            const nlohmann::json body={{"variant", entry.variant}, {"context_size", entry.contextSize},
                {"runtime_options", entry.runtimeOptions}, {"devices", entry.devices}, {"locked", entry.locked}};
            m_data.postJson("/api/models/"+urlEncode(entry.model)+"/load", body, [finish](const Response &response)
            {
                if(!response.ok)
                    finish(response.error, palette::bad);
                else if(text(response.json, "status")=="downloading")
                    finish("Model is downloading. It will load automatically when ready.", palette::good);
                else
                    finish("Model loaded successfully.", palette::good);
            });
        });
    };
    m_data.putJson("/api/models/config", {{"model", entry.model}, {"api_format", entry.apiFormat}}, [this, entry, id, finish, saveConfig](const Response &response)
    {
        if(indexOf(id)>=m_models.size())
            return;
        if(!response.ok)
        {
            finish(response.error, palette::bad);
            return;
        }
        if(!entry.loraEdited)
        {
            saveConfig();
            return;
        }
        saveLora(entry, [finish, saveConfig](bool ok, const std::string &error)
        {
            if(ok)
                saveConfig();
            else
                finish("Failed to save the LoRA adapters: "+error, palette::bad);
        });
    });
}

void ConfigPanel::saveLora(const StartupModel &entry, std::function<void(bool ok, const std::string &error)> done)
{
    for(size_t i=0; i<entry.loraAdapters.size(); ++i)
    {
        const nlohmann::json &lora=entry.loraAdapters[i];
        if(!lora.contains("download") || text(lora["download"], "filename").empty())
        {
            done(false, "adapter "+std::to_string(i)+" has no file name");
            return;
        }
    }
    // the whole config back with the new list, as the server validates a whole entry
    const nlohmann::json adapters=entry.loraAdapters;
    m_data.getJson("/api/models/config/"+urlEncode(entry.model), [this, adapters, done](const Response &response)
    {
        if(!response.ok || !response.json.is_object())
        {
            done(false, response.error.empty()?"the model's config is unavailable":response.error);
            return;
        }
        nlohmann::json config=response.json;
        // an empty list is sent too: a config without the field keeps its old adapters
        config["lora_adapters"]=adapters.is_array()?adapters:nlohmann::json::array();
        m_data.putJson("/api/models/config", config, [done](const Response &saved)
        {
            done(saved.ok, saved.error);
        });
    });
}

void ConfigPanel::selectModel(size_t index, const std::string &model, const std::string &variant)
{
    if(index>=m_models.size())
        return;
    StartupModel &entry=m_models[index];
    entry.model=model;
    entry.variant=variant;
    // the option's defaults, as the old page took them
    if(const nlohmann::json *option=findOption(model, variant))
    {
        if(number(*option, "effective_context_size")>0)
            entry.contextSize=static_cast<int>(number(*option, "effective_context_size"));
        entry.apiFormat=text(*option, "api_format");
    }
    else
    {
        entry.apiFormat.clear();
    }
    const nlohmann::json *chosen=findOption(model, variant);
    entry.loraAdapters=chosen && chosen->contains("lora_adapters") && (*chosen)["lora_adapters"].is_array()
        ?(*chosen)["lora_adapters"]:nlohmann::json::array();
    entry.loraEdited=false;
    renderModels();
}

void ConfigPanel::setContextSize(size_t index, int contextSize)
{
    if(index>=m_models.size())
        return;
    m_models[index].contextSize=std::max(0, contextSize);
    renderEntryContext(index);
}

void ConfigPanel::setDevice(size_t index, int gpu, bool on)
{
    if(index>=m_models.size())
        return;
    std::vector<int> &devices=m_models[index].devices;
    devices.erase(std::remove(devices.begin(), devices.end(), gpu), devices.end());
    if(on)
    {
        devices.push_back(gpu);
        std::sort(devices.begin(), devices.end());
    }
    if(index<m_entries.size())
        m_entries[index].noDevices->setHidden(!devices.empty());
    // fewer devices may hold less, as the old page re-clamped on a toggle
    setSliderRange(index);
    renderEntryContext(index);
}

void ConfigPanel::setApiFormat(size_t index, const std::string &format)
{
    if(index<m_models.size())
        m_models[index].apiFormat=format;
}

void ConfigPanel::setLocked(size_t index, bool locked)
{
    if(index<m_models.size())
        m_models[index].locked=locked;
}

void ConfigPanel::addLoraAdapter(size_t index)
{
    if(index>=m_models.size())
        return;
    m_models[index].loraAdapters.push_back({{"name", ""}, {"download", {{"url", ""}, {"filename", ""}}}, {"scale", 1.0}});
    m_models[index].loraEdited=true;
    renderModels();
}

void ConfigPanel::removeLoraAdapter(size_t index, size_t adapter)
{
    if(index>=m_models.size() || adapter>=m_models[index].loraAdapters.size())
        return;
    m_models[index].loraAdapters.erase(adapter);
    m_models[index].loraEdited=true;
    renderModels();
}

std::string ConfigPanel::setLoraField(size_t index, size_t adapter, const std::string &field, const std::string &value)
{
    if(index>=m_models.size() || adapter>=m_models[index].loraAdapters.size())
        return "no such adapter";
    nlohmann::json &lora=m_models[index].loraAdapters[adapter];
    if(field=="scale")
    {
        char *end=nullptr;
        const double parsed=std::strtod(value.c_str(), &end);
        if(value.empty() || *end!='\0' || !std::isfinite(parsed) || std::fabs(parsed)>std::numeric_limits<float>::max())
            return "a number";
        lora["scale"]=parsed;
    }
    else if(field=="name")
    {
        lora["name"]=value;
    }
    else if(field=="filename" || field=="url")
    {
        if(!lora.contains("download") || !lora["download"].is_object())
            lora["download"]=nlohmann::json::object();
        lora["download"][field]=value;
    }
    else
    {
        return "not an adapter field";
    }
    m_models[index].loraEdited=true;
    return std::string();
}

std::string ConfigPanel::setRuntimeValue(size_t index, const std::string &group, const std::string &key, const nlohmann::json &value)
{
    if(index>=m_models.size())
        return "no such entry";
    const nlohmann::json *spec=findCatalogOption(group, key);
    if(!spec)
        return "not in the server's catalog";
    const std::string error=runtimeValueError(*spec, value);
    if(!error.empty())
        return error;
    nlohmann::json &options=m_models[index].runtimeOptions;
    if(!options.is_object())
        return "runtime options must be an object";
    if(!group.empty() && options.contains(group) && !options[group].is_object())
        return group+" must be an object";
    if(group.empty())
        options[key]=value;
    else
        options[group][key]=value;
    return std::string();
}

void ConfigPanel::removeRuntimeOption(size_t index, const std::string &group, const std::string &key)
{
    if(index>=m_models.size())
        return;
    nlohmann::json &options=m_models[index].runtimeOptions;
    if(!options.is_object())
        return;
    if(group.empty())
    {
        options.erase(key);
        return;
    }
    auto parent=options.find(group);
    if(parent==options.end() || !parent->is_object())
        return;
    if(parent->erase(key)==0)
        return;
    if(parent->empty())
        options.erase(parent);
}

std::string ConfigPanel::setRuntimeOption(size_t index, const std::string &option, const std::string &value)
{
    if(index>=m_models.size())
        return "no such entry";
    const nlohmann::json *spec=findCatalogOption(option);
    if(!spec)
        return "not in the server's catalog";
    const std::string group=text(*spec, "group");
    const std::string key=text(*spec, "name");
    const std::string type=text(*spec, "type");
    // Compatibility adapter for text callers; typed editors never infer
    // absence from a value, including empty strings and arrays.
    if(value.empty() && type!="string")
    {
        removeRuntimeOption(index, group, key);
        return std::string();
    }
    nlohmann::json parsed;
    if(type=="string")
        parsed=value;
    else if(type=="boolean")
    {
        if(value!="true" && value!="false")
            return "true or false";
        parsed=value=="true";
    }
    else if(type=="integer")
    {
        long long number=0;
        if(!integerValue(value, number))
            return "a whole number";
        parsed=number;
    }
    else if(type=="number")
    {
        char *end=nullptr;
        const double number=std::strtod(value.c_str(), &end);
        if(value.empty() || end!=value.c_str()+value.size())
            return "a number";
        parsed=number;
    }
    else if(type=="array" && text(*spec, "items")=="string")
    {
        std::vector<std::string> strings;
        if(!stringList(value, strings))
            return "strings separated by ;";
        parsed=strings;
    }
    else if(type=="array")
    {
        std::vector<double> numbers;
        if(!numberList(value, numbers))
            return "numbers separated by commas";
        parsed=numbers;
    }
    else
        return "a supported catalog type";
    const std::string error=setRuntimeValue(index, group, key, parsed);
    if(type=="array" && text(*spec, "items")=="number" && error.find(" must be at least ")!=std::string::npos)
        return "numbers of at least "+(*spec)["minimum"].dump();
    return error;
}

void ConfigPanel::setStatus(uint64_t id, const std::string &text, const gweni::Color &color)
{
    const size_t index=indexOf(id);
    if(index>=m_models.size())
        return;
    EntryStatus &status=m_statuses[id];
    status.text=text;
    status.color=color;
    if(index<m_entries.size())
    {
        m_entries[index].status->setText(text);
        m_entries[index].status->setTextColor(color);
    }
}

void ConfigPanel::setSaving(uint64_t id, bool saving)
{
    const size_t index=indexOf(id);
    if(index>=m_models.size())
        return;
    m_statuses[id].saving=saving;
    if(index<m_entries.size())
        m_entries[index].save->setDisabled(saving);
}

int ConfigPanel::limitContext(size_t index)
{
    StartupModel &entry=m_models[index];
    const nlohmann::json *option=findOption(entry.model, entry.variant);
    int maxContext=option && number(*option, "max_context_size")>0?static_cast<int>(number(*option, "max_context_size")):131072;
    if(option)
    {
        const ContextFit fit=contextFit(*option, devicesVram(entry));
        if(fit.tight>0 && fit.tight<maxContext)
        {
            maxContext=std::min(maxContext, std::max(fit.tight, 1024));
            if(entry.contextSize>maxContext)
                entry.contextSize=maxContext;
        }
    }
    return maxContext;
}

void ConfigPanel::setSliderRange(size_t index)
{
    if(index>=m_entries.size() || index>=m_models.size())
        return;
    Entry &view=m_entries[index];
    view.maxContext=limitContext(index);
    // a new range moves the value, which is not an edit
    m_settingSlider=true;
    view.context->setRange(0.0f, static_cast<float>(view.maxContext));
    view.context->setNotchCount(std::max(1, (view.maxContext+1023)/1024));
    view.context->setClampToNotches(true);
    view.context->setFloatValue(static_cast<float>(std::min(m_models[index].contextSize, view.maxContext)), false);
    m_settingSlider=false;
}

void ConfigPanel::renderEntryContext(size_t index)
{
    if(index>=m_entries.size() || index>=m_models.size())
        return;
    const StartupModel &entry=m_models[index];
    Entry &view=m_entries[index];

    const nlohmann::json *option=findOption(entry.model, entry.variant);
    const double vram=devicesVram(entry);
    const ContextFit fit=option?contextFit(*option, vram):ContextFit();

    view.contextLabel->setText("Context Size  "+contextLabel(entry.contextSize));
    if(entry.contextSize==0)
    {
        view.fit->setText("Auto: the server picks the largest context that fits the assigned devices' VRAM.");
        view.fit->setTextColor(palette::info);
    }
    else if(fit.known && fit.tight==0)
    {
        view.fit->setText("Does not fit in "+formatMb(vram)+" of VRAM");
        view.fit->setTextColor(palette::bad);
    }
    else if(fit.tight>0)
    {
        view.fit->setText("Fits comfortably up to "+tokenLabel(fit.likely)+", tight up to "+tokenLabel(fit.tight)
            +" on "+formatMb(vram)+" of VRAM");
        view.fit->setTextColor(entry.contextSize<=fit.likely?palette::good:(entry.contextSize<=fit.tight?palette::warn:palette::bad));
    }
    else
    {
        view.fit->setText("");
    }
}

void ConfigPanel::cancelRuntimeEdits()
{
    // Finish cancellations while the old form still owns its draft callbacks.
    // A hardware/metadata reply can arrive between a drag update and Escape.
    std::function<void(const Entry::RuntimeRow &)> cancelEditing;
    cancelEditing=[&cancelEditing](const Entry::RuntimeRow &row)
    {
        if(row.number)
        {
            row.number->onKeyEscape(true);
            row.number->cancelEdit(false);
        }
        if(row.list)
        {
            for(const Entry::RuntimeRow &item:row.list->items)
                cancelEditing(item);
        }
    };
    for(const Entry &view:m_entries)
    {
        for(const auto &property:view.runtimeRows)
            cancelEditing(property.second);
        cancelEditing(view.pendingProperty);
    }
}

void ConfigPanel::renderModels()
{
    cancelRuntimeEdits();
    gweni::controls::Base::List previous=m_list->getChildren();
    for(gweni::controls::Base *child:previous)
        child->delayedDelete();
    m_entries.clear();
    ++m_runtimeGeneration;

    int listHeight=0;
    if(m_models.empty())
    {
        addLine(m_list, "No startup models configured. Click \"+ Add Model\" to add one.", RowHeight);
        listHeight=RowHeight;
    }

    std::vector<std::pair<std::string, std::string>> modelItems={{"-- Select Model --", modelKey("", "")}};
    for(const nlohmann::json &option:m_options)
        modelItems.push_back({modelLabel(text(option, "model"), text(option, "variant")), modelKey(text(option, "model"), text(option, "variant"))});

    for(size_t i=0; i<m_models.size(); ++i)
    {
        const StartupModel &entry=m_models[i];
        Entry view;
        int height=0;

        view.box=m_list->newChild<gweni::controls::Base>();
        view.box->setDock(gweni::DockPosition::Top);
        view.box->setPadding(gweni::Padding(10, 8, 10, 8));
        view.box->setMargin(gweni::Margin(0, 0, 12, 10));

        gweni::controls::Base *top=view.box->newChild<gweni::controls::Base>();
        top->setDock(gweni::DockPosition::Top);
        top->setHeight(RowHeight);
        height+=RowHeight;
        gweni::controls::Label *title=top->newChild<gweni::controls::Label>();
        title->setText("Model "+std::to_string(i+1));
        title->setTextColor(palette::accent);
        title->setDock(gweni::DockPosition::Left);
        view.remove=top->newChild<gweni::controls::Button>();
        view.remove->setText("Remove");
        view.remove->setTextColor(palette::bad);
        view.remove->setDock(gweni::DockPosition::Right);
        fixWidth(view.remove, 80);
        view.save=top->newChild<gweni::controls::Button>();
        view.save->setText("Save & Load");
        view.save->setDock(gweni::DockPosition::Right);
        fixWidth(view.save, 100);
        view.save->setMargin(gweni::Margin(0, 0, 6, 0));
        view.save->onPressCaller.addCallback(view.save, [this, i](gweni::event::Handler &, gweni::event::Info) { saveAndLoad(i); });
        view.remove->onPressCaller.addCallback(view.remove, [this, i](gweni::event::Handler &, gweni::event::Info) { removeModel(i); });

        view.status=addLine(view.box, "", LabelHeight);
        height+=LabelHeight;

        addLine(view.box, "Model & Variant", LabelHeight);
        view.model=addChoice(view.box, "", modelItems, modelKey(entry.model, entry.variant));
        height+=LabelHeight+RowHeight+2;
        if(!entry.model.empty() && !findOption(entry.model, entry.variant))
        {
            // a saved model missing from the catalog still shows as itself
            view.model->addItem(modelLabel(entry.model, entry.variant)+"  (not in the catalog)", modelKey(entry.model, entry.variant));
            view.model->selectItemByName(modelKey(entry.model, entry.variant), false);
        }
        view.model->onSelection.addCallback(view.model, [this, i](gweni::event::Handler &, gweni::event::Info)
        {
            const std::string key=selectedName(m_entries[i].model);
            const size_t split=key.find("||");
            selectModel(i, key.substr(0, split), split==std::string::npos?std::string():key.substr(split+2));
        });

        view.contextLabel=addLine(view.box, "", LabelHeight);
        view.context=view.box->newChild<ContextSlider>();
        view.context->setDock(gweni::DockPosition::Top);
        view.context->setHeight(RowHeight);
        view.context->onValueChanged.addCallback(view.context, [this, i](gweni::event::Handler &, gweni::event::Info)
        {
            if(m_settingSlider)
                return;
            const float value=m_entries[i].context->getFloatValue();
            setContextSize(i, std::min(static_cast<int>(std::lround(value)), m_entries[i].maxContext));
        });
        view.fit=addLine(view.box, "", LabelHeight);
        height+=LabelHeight+RowHeight+LabelHeight;

        addLine(view.box, "Compute Devices", LabelHeight);
        height+=LabelHeight;
        for(const nlohmann::json &gpu:m_gpus)
        {
            const int index=static_cast<int>(number(gpu, "index"));
            gweni::controls::CheckBoxWithLabel *device=view.box->newChild<gweni::controls::CheckBoxWithLabel>();
            device->setDock(gweni::DockPosition::Top);
            device->setHeight(22);
            device->label()->setText("GPU"+std::to_string(index)+": "+text(gpu, "name")+" ("+formatMb(number(gpu, "vram_total_mb"))+")");
            device->checkBox()->setChecked(std::find(entry.devices.begin(), entry.devices.end(), index)!=entry.devices.end());
            device->checkBox()->onCheckChanged.addCallback(device, [this, i, index, device](gweni::event::Handler &, gweni::event::Info)
            {
                setDevice(i, index, device->checkBox()->isChecked());
            });
            view.devices.push_back(device);
            height+=22;
        }
        view.noDevices=addLine(view.box, "No devices selected - auto-assignment will be used.", LabelHeight, palette::warn);
        view.noDevices->setHidden(!entry.devices.empty());
        height+=LabelHeight;

        view.locked=view.box->newChild<gweni::controls::CheckBoxWithLabel>();
        view.locked->setDock(gweni::DockPosition::Top);
        view.locked->setHeight(22);
        view.locked->label()->setText("Lock: keep it loaded; a model that does not fit beside it is refused");
        view.locked->checkBox()->setChecked(entry.locked);
        view.locked->checkBox()->onCheckChanged.addCallback(view.locked, [this, i](gweni::event::Handler &, gweni::event::Info)
        {
            setLocked(i, m_entries[i].locked->checkBox()->isChecked());
        });
        height+=22;

        // none saved: the option's, shown and saved, as the old page did
        if(entry.apiFormat.empty())
        {
            if(const nlohmann::json *option=findOption(entry.model, entry.variant))
                m_models[i].apiFormat=text(*option, "api_format");
        }
        view.apiFormat=addChoice(view.box, "API Format", {{"Model default", ""}, {"Harmony (auto-convert to OpenAI)", "harmony"}, {"Think tags (<think> as reasoning)", "think_tags"}}, entry.apiFormat);
        view.apiFormat->onSelection.addCallback(view.apiFormat, [this, i](gweni::event::Handler &, gweni::event::Info)
        {
            setApiFormat(i, selectedName(m_entries[i].apiFormat));
        });
        addLine(view.box, "Harmony: the server parses the model's channel tags and converts the output to the OpenAI format.", LabelHeight);
        height+=RowHeight+2+LabelHeight;

        height+=addLoraRows(view, i);

        height+=addRuntimeProperties(view, i);

        view.box->setHeight(height+16);
        listHeight+=height+16+10;
        auto status=m_statuses.find(entry.id);
        if(status!=m_statuses.end())
        {
            view.status->setText(status->second.text);
            view.status->setTextColor(status->second.color);
            view.save->setDisabled(status->second.saving);
        }
        m_entries.push_back(view);
        setSliderRange(i);
        renderEntryContext(i);
    }

    m_list->setHeight(listHeight);
    m_listHeight=listHeight;
    layoutContent();
}

int ConfigPanel::addLoraRows(Entry &view, size_t index)
{
    StartupModel &entry=m_models[index];
    const nlohmann::json *option=findOption(entry.model, entry.variant);
    // local models only: an adapter is a llama.cpp file
    if(!option || text(*option, "provider")!="llama")
        return 0;
    if(!entry.loraEdited)
    {
        entry.loraAdapters=option->contains("lora_adapters") && (*option)["lora_adapters"].is_array()
            ?(*option)["lora_adapters"]:nlohmann::json::array();
    }

    gweni::controls::Base *header=view.box->newChild<gweni::controls::Base>();
    header->setDock(gweni::DockPosition::Top);
    header->setHeight(RowHeight);
    header->setMargin(gweni::Margin(0, 4, 0, 1));
    gweni::controls::Label *title=header->newChild<gweni::controls::Label>();
    title->setText("LoRA Adapters (default scales; a request's lora field or the Overview's live scales override them)");
    title->setTextColor(palette::muted);
    title->setDock(gweni::DockPosition::Center);
    view.addLora=header->newChild<gweni::controls::Button>();
    view.addLora->setText("+ Add Adapter");
    view.addLora->setDock(gweni::DockPosition::Right);
    fixWidth(view.addLora, 110);
    view.addLora->onPressCaller.addCallback(view.addLora, [this, index](gweni::event::Handler &, gweni::event::Info) { addLoraAdapter(index); });
    int height=RowHeight+5;

    if(entry.loraAdapters.empty())
    {
        addLine(view.box, "No LoRA adapters.", LabelHeight);
        return height+LabelHeight;
    }

    for(size_t a=0; a<entry.loraAdapters.size(); ++a)
    {
        const nlohmann::json &lora=entry.loraAdapters[a];
        const nlohmann::json download=lora.contains("download") && lora["download"].is_object()?lora["download"]:nlohmann::json::object();
        Entry::LoraRow row;

        gweni::controls::Base *top=view.box->newChild<gweni::controls::Base>();
        top->setDock(gweni::DockPosition::Top);
        top->setHeight(RowHeight);
        top->setMargin(gweni::Margin(0, 1, 0, 1));
        gweni::controls::Label *label=top->newChild<gweni::controls::Label>();
        label->setText("Adapter id "+std::to_string(a));
        label->setTextColor(palette::accent);
        label->setDock(gweni::DockPosition::Left);
        fixWidth(label, 170);
        row.remove=top->newChild<gweni::controls::Button>();
        row.remove->setText("Remove");
        row.remove->setTextColor(palette::bad);
        row.remove->setDock(gweni::DockPosition::Right);
        fixWidth(row.remove, 80);
        row.remove->onPressCaller.addCallback(row.remove, [this, index, a](gweni::event::Handler &, gweni::event::Info) { removeLoraAdapter(index, a); });
        row.name=top->newChild<gweni::controls::TextBox>();
        row.name->setDock(gweni::DockPosition::Center);
        row.name->setMargin(gweni::Margin(0, 0, 6, 0));
        row.name->setText(text(lora, "name"));
        row.name->setPlaceholder("Name (default: the file name)");

        row.filename=addField(view.box, "  File", text(download, "filename"));
        row.filename->setPlaceholder("adapter.gguf, in the models directory");
        row.url=addField(view.box, "  Download URL", text(download, "url"));
        row.url->setPlaceholder("None: the file is provided locally");
        row.scale=addField(view.box, "  Default Scale", formatNumber(lora.contains("scale") && lora["scale"].is_number()?lora["scale"].get<double>():1.0));
        row.scale->setToolTipText("The scale requests apply the adapter at; 0 leaves it out.");

        const std::vector<std::pair<std::string, gweni::controls::TextBox *>> fields={
            {"name", row.name}, {"filename", row.filename}, {"url", row.url}, {"scale", row.scale}};
        for(const auto &[field, box]:fields)
        {
            const gweni::Color normal=box->getTextColor();
            gweni::controls::TextBox *target=box;
            const std::string name=field;
            box->onTextChangedCaller.addCallback(box, [this, index, a, target, name, normal](gweni::event::Handler &, gweni::event::Info)
            {
                const std::string error=setLoraField(index, a, name, target->getText());
                target->setTextColor(error.empty()?normal:palette::bad);
                target->setToolTipText(error.empty()?std::string():"The "+name+" must be "+error);
            });
        }
        view.lora.push_back(row);
        height+=4*(RowHeight+2);
    }
    return height;
}

int ConfigPanel::addRuntimeEditor(gweni::controls::Base *parent, Entry::RuntimeRow &row,
    const nlohmann::json &option, const nlohmann::json &value,
    std::function<std::string(const nlohmann::json &)> submit, std::function<void(bool)> validity,
    std::function<void(int)> resized)
{
    const std::string type=text(option, "type");
    const std::string name=text(option, "name");
    const std::string label=text(option, "label").empty()?name:text(option, "label");
    const std::string tip=text(option, "description")+
        (text(option, "apply")=="live"?" Applies to a loaded model on Save & Load.":" Applies on Save & Load.");
    int editorHeight=RowHeight;
    gweni::controls::Base *line=parent->newChild<gweni::controls::Base>();
    line->setDock(gweni::DockPosition::Top);
    line->setHeight(RowHeight);
    gweni::controls::Label *title=line->newChild<gweni::controls::Label>();
    title->setText(label);
    title->setToolTipText(text(option, "group").empty()?name:text(option, "group")+"."+name);
    title->setDock(gweni::DockPosition::Left);
    fixWidth(title, option.value("list_item", false)?60:220);
    // Reserve one error line: validation never moves the focused control.
    row.error=addLine(parent, "", LabelHeight, palette::bad);
    const auto feedback=[error=row.error, label, validity](const std::string &message)
    {
        error->setText(message.empty()?"":label+" must be "+message);
        error->setToolTipText(error->getText());
        if(validity)
            validity(message.empty());
    };
    const auto current=std::make_shared<nlohmann::json>(value);
    const auto update=[submit, feedback, current](const nlohmann::json &next)
    {
        const std::string error=submit(next);
        feedback(error);
        if(error.empty())
            *current=next;
        return error;
    };
    if(type=="array")
    {
        row.list=std::make_shared<Entry::RuntimeList>();
        const auto list=row.list;
        list->add=line->newChild<gweni::controls::Button>();
        list->add->setText("+ Add item");
        list->add->setDock(gweni::DockPosition::Right);
        fixWidth(list->add, 100);
        gweni::controls::Base *items=parent->newChild<gweni::controls::Base>();
        items->setDock(gweni::DockPosition::Top);
        items->setHeight(0);
        nlohmann::json itemSpec=option;
        itemSpec["type"]=text(option, "items");
        itemSpec["multiline"]=true;
        itemSpec["list_item"]=true;
        itemSpec.erase("default");
        nlohmann::json initial;
        if(itemSpec.contains("valid_values") && !itemSpec["valid_values"].empty())
            initial=itemSpec["valid_values"].front();
        else if(text(itemSpec, "type")=="string")
            initial="";
        else if(text(itemSpec, "type")=="boolean")
            initial=false;
        else
            initial=itemSpec.value("minimum", nlohmann::json(0));
        const auto initialized=std::make_shared<bool>(false);
        const auto version=std::make_shared<uint64_t>(0);
        const auto valid=std::make_shared<std::vector<bool>>();
        const auto build=std::make_shared<std::function<void()>>();
        const std::weak_ptr<std::function<void()>> weakBuild=build;
        *build=[this, list, items, current, update, itemSpec, version, valid, validity, resized, initialized, weakBuild]()
        {
            const auto rebuild=weakBuild.lock();
            if(!rebuild)
                return;
            const uint64_t revision=++*version;
            const gweni::controls::Base::List previous=items->getChildren();
            for(gweni::controls::Base *child:previous)
            {
                child->setHidden(true);
                child->delayedDelete();
            }
            list->items.clear();
            list->remove.clear();
            list->up.clear();
            list->down.clear();
            valid->assign(current->size(), true);
            int height=0;
            for(size_t i=0; i<current->size(); ++i)
            {
                gweni::controls::Base *holder=items->newChild<gweni::controls::Base>();
                holder->setDock(gweni::DockPosition::Top);
                gweni::controls::Base *actions=holder->newChild<gweni::controls::Base>();
                actions->setDock(gweni::DockPosition::Right);
                fixWidth(actions, 104);
                gweni::controls::Base *toolbar=actions->newChild<gweni::controls::Base>();
                toolbar->setDock(gweni::DockPosition::Top);
                toolbar->setHeight(RowHeight);
                const auto action=[toolbar](const std::string &label, int width)
                {
                    gweni::controls::Button *button=toolbar->newChild<gweni::controls::Button>();
                    button->setText(label);
                    button->setDock(gweni::DockPosition::Left);
                    fixWidth(button, width);
                    return button;
                };
                auto *up=action("Up", 28);
                auto *down=action("Down", 40);
                auto *remove=action("-", 28);
                up->setToolTipText("Move item "+std::to_string(i+1)+" up");
                down->setToolTipText("Move item "+std::to_string(i+1)+" down");
                remove->setToolTipText("Remove item "+std::to_string(i+1));
                up->setDisabled(i==0);
                down->setDisabled(i+1==current->size());
                const auto change=[current, update, rebuild, version, revision, i](int direction)
                {
                    if(*version!=revision)
                        return;
                    nlohmann::json next=*current;
                    if(direction==0)
                        next.erase(next.begin()+static_cast<nlohmann::json::difference_type>(i));
                    else
                        std::swap(next[i], next[static_cast<size_t>(static_cast<int>(i)+direction)]);
                    if(update(next).empty())
                        (*rebuild)();
                };
                up->onPressCaller.addCallback(up, [change](gweni::event::Handler &, gweni::event::Info) { change(-1); });
                down->onPressCaller.addCallback(down, [change](gweni::event::Handler &, gweni::event::Info) { change(1); });
                remove->onPressCaller.addCallback(remove, [change](gweni::event::Handler &, gweni::event::Info) { change(0); });
                gweni::controls::Base *content=holder->newChild<gweni::controls::Base>();
                content->setDock(gweni::DockPosition::Center);
                nlohmann::json spec=itemSpec;
                spec["label"]="Item "+std::to_string(i+1);
                Entry::RuntimeRow item;
                const int itemHeight=addRuntimeEditor(content, item, spec, (*current)[i],
                    [current, update, version, revision, i](const nlohmann::json &value)
                {
                    if(*version!=revision)
                        return std::string("an active item editor");
                    nlohmann::json next=*current;
                    next[i]=value;
                    return update(next);
                }, [valid, validity, version, revision, i](bool ok)
                {
                    if(*version!=revision)
                        return;
                    (*valid)[i]=ok;
                    if(validity)
                        validity(std::all_of(valid->begin(), valid->end(), [](bool value) { return value; }));
                });
                holder->setHeight(itemHeight);
                height+=itemHeight;
                list->items.push_back(item);
                list->remove.push_back(remove);
                list->up.push_back(up);
                list->down.push_back(down);
            }
            if(current->empty())
            {
                addLine(items, "Empty list (0 items)", LabelHeight);
                height=LabelHeight;
            }
            const int delta=height-items->getHeight();
            items->setHeight(height);
            if(*initialized && resized && delta!=0)
                resized(delta);
        };
        // Initial height is returned to the caller; only later structural edits
        // propagate height deltas through the existing page's layout.
        (*build)();
        *initialized=true;
        list->add->onPressCaller.addCallback(list->add, [current, update, build, initial](gweni::event::Handler &, gweni::event::Info)
        {
            nlohmann::json next=current->is_array()?*current:nlohmann::json::array();
            next.push_back(initial);
            if(update(next).empty())
                (*build)();
        });
        row.editor=line;
        row.editor->setToolTipText(tip);
        row.supported=true;
        return RowHeight+LabelHeight+items->getHeight();
    }
    if(type=="boolean")
    {
        row.check=line->newChild<gweni::controls::CheckBox>();
        row.check->setChecked(value.is_boolean() && value.get<bool>());
        row.check->onCheckChanged.addCallback(row.check, [check=row.check, update](gweni::event::Handler &, gweni::event::Info)
        {
            update(check->isChecked());
        });
        row.editor=row.check;
    }
    else if(type=="string" && option.contains("valid_values") && option["valid_values"].is_array())
    {
        row.choice=line->newChild<gweni::controls::SearchComboBox>();
        row.choice->setFilterable(true);
        for(const nlohmann::json &item:option["valid_values"])
        {
            if(item.is_string())
                row.choice->addOption(item.get<std::string>(), item.get<std::string>());
        }
        row.choice->setSelectedIndex(gweni::controls::SearchComboBox::NoOption);
        for(size_t i=0; i<row.choice->getOptionCount(); ++i)
        {
            if(value==row.choice->getOption(i).name)
                row.choice->setSelectedIndex(static_cast<int>(i));
        }
        row.choice->onSelection.addCallback(row.choice, [choice=row.choice, update](gweni::event::Handler &, gweni::event::Info)
        {
            update(choice->getValue());
        });
        row.editor=row.choice;
    }
    else if(type=="integer" || type=="number")
    {
        RuntimeNumber *number=line->newChild<RuntimeNumber>();
        row.number=number;
        number->spec=option;
        number->setInteger(type=="integer");
        number->setFormat(type=="integer"?"%.0f":"%.17g");
        const double minimum=option.contains("minimum") && option["minimum"].is_number()?option["minimum"].get<double>():-std::numeric_limits<double>::max();
        const double maximum=option.contains("maximum") && option["maximum"].is_number()?option["maximum"].get<double>():std::numeric_limits<double>::max();
        number->setRange(minimum, maximum);
        number->setNumber(value.is_number()?value.get<double>():std::clamp(0.0, minimum, maximum), false);
        number->feedback=feedback;
        number->submit=[number, update](const nlohmann::json &value)
        {
            const std::string error=update(value);
            if(error.empty())
                number->setText(value.dump());
            return error;
        };
        number->currentValue=[current]() { return *current; };
        if(value.is_number())
            number->setText(value.dump());
        number->onValueChanged.addCallback(number, [number, update](gweni::event::Handler &, gweni::event::Info)
        {
            const double next=number->getNumber();
            if(number->isInteger())
            {
                if(next>=static_cast<double>(std::numeric_limits<long long>::max()))
                {
                    if(next<static_cast<double>(std::numeric_limits<uint64_t>::max()))
                        update(static_cast<uint64_t>(next));
                }
                else if(next>=static_cast<double>(std::numeric_limits<long long>::min()))
                    update(static_cast<long long>(next));
            }
            else
                update(next);
        });
        // A drag updates the draft without rebuilding it; Escape restores it.
        const auto before=std::make_shared<nlohmann::json>(value);
        number->asValueEditor()->onEdit.addCallback(number, [number, before, current, update, feedback](gweni::event::Handler &, gweni::event::Info info)
        {
            const gweni::controls::EditPhase phase=static_cast<gweni::controls::EditPhase>(info.integer);
            if(phase==gweni::controls::EditPhase::Begin)
            {
                *before=*current;
            }
            else if(phase==gweni::controls::EditPhase::Cancel)
            {
                update(*before);
                if(!before->is_null())
                    feedback("");
            }
        });
        row.editor=number;
    }
    else
    {
        const bool multiline=name=="chat_template" || option.value("multiline", false);
        row.field=multiline?line->newChild<RuntimeMultiline>():line->newChild<gweni::controls::TextBox>();
        if(multiline)
        {
            editorHeight=72;
            line->setHeight(editorHeight);
            row.field->setSizeFlags({gweni::SizeFlag::Expand, gweni::SizeFlag::Expand});
            row.field->setHeight(editorHeight);
        }
        row.field->setText(value.is_string()?value.get<std::string>():std::string());
        row.field->setPlaceholder(value.is_string()?"Empty string":defaultLabel(option));
        const gweni::Color normal=row.field->getTextColor();
        row.field->onTextChangedCaller.addCallback(row.field, [field=row.field, update, normal](gweni::event::Handler &, gweni::event::Info)
        {
            const std::string error=update(field->getText());
            field->setTextColor(error.empty()?normal:palette::bad);
        });
        row.editor=row.field;
    }
    row.editor->setDock(row.check?gweni::DockPosition::Left:gweni::DockPosition::Center);
    if(row.check)
        fixWidth(row.check, RowHeight);
    row.editor->setToolTipText(tip);
    row.supported=true;
    return editorHeight+LabelHeight;
}

int ConfigPanel::addRuntimeRow(Entry &view, size_t index, const std::string &group, const std::string &key,
    const nlohmann::json &value, const nlohmann::json *option)
{
    const uint64_t id=m_models[index].id;
    const uint64_t generation=m_runtimeGeneration;
    const std::string qualified=group.empty()?key:group+"."+key;
    Entry::RuntimeRow row;
    gweni::controls::Base *holder=view.box->newChild<gweni::controls::Base>();
    holder->setDock(gweni::DockPosition::Top);
    gweni::controls::Base *actions=holder->newChild<gweni::controls::Base>();
    actions->setDock(gweni::DockPosition::Right);
    fixWidth(actions, 120);
    row.remove=actions->newChild<gweni::controls::Button>();
    row.remove->setText("Remove override");
    row.remove->setToolTipText("Remove "+qualified+" and resume inheritance on Save & Load.");
    row.remove->setDock(gweni::DockPosition::Top);
    row.remove->setHeight(RowHeight);
    row.remove->onPressCaller.addCallback(row.remove, [this, id, generation, group, key](gweni::event::Handler &, gweni::event::Info)
    {
        if(generation!=m_runtimeGeneration || indexOf(id)>=m_models.size())
            return;
        // Cancellation restores pre-edit JSON; finish it before erasing the key.
        cancelRuntimeEdits();
        removeRuntimeOption(indexOf(id), group, key);
        renderModels();
    });
    gweni::controls::Base *content=holder->newChild<gweni::controls::Base>();
    content->setDock(gweni::DockPosition::Center);
    int height=RowHeight+LabelHeight;
    if(option && runtimeValueError(*option, value).empty())
    {
        height=addRuntimeEditor(content, row, *option, value, [this, id, generation, group, key](const nlohmann::json &next)
        {
            if(generation!=m_runtimeGeneration)
                return std::string("an active editor");
            return setRuntimeValue(indexOf(id), group, key, next);
        }, {}, [this, id, generation, holder](int delta)
        {
            if(generation!=m_runtimeGeneration || indexOf(id)>=m_entries.size())
                return;
            holder->setHeight(holder->getHeight()+delta);
            resizeRuntimeEntry(id, delta);
        });
    }
    else
    {
        gweni::controls::Label *label=addLine(content, qualified+"  (unsupported property)", LabelHeight, palette::warn);
        label->setToolTipText(option?"Saved value does not match the current catalog. Remove and add it to change its type.":"Not registered in the current runtime catalog.");
        gweni::controls::Label *raw=addLine(content, value.dump(), RowHeight);
        raw->setToolTipText(value.dump());
        row.editor=raw;
    }
    holder->setHeight(height);
    const std::string identity=runtimePropertyKey(group, key);
    view.runtimeRows[identity]=row;
    if(row.choice)
        view.runtimeChoices[identity]=row.choice;
    if(row.field)
        view.runtimeFields[identity]=row.field;
    return height;
}

int ConfigPanel::addRuntimeProperties(Entry &view, size_t index)
{
    const uint64_t id=m_models[index].id;
    const uint64_t generation=m_runtimeGeneration;
    const nlohmann::json &overrides=m_models[index].runtimeOptions;
    const bool canAdd=m_catalogRequest.complete && m_catalogError.empty() && !m_catalog.empty();
    addLine(view.box, "Runtime Options", LabelHeight);
    int height=LabelHeight;
    view.addProperty=view.box->newChild<gweni::controls::SearchComboBox>();
    view.addProperty->setDock(gweni::DockPosition::Top);
    view.addProperty->setHeight(RowHeight);
    view.addProperty->setFilterable(true);
    view.addProperty->setToolTipText("Add property: search by label, group or qualified key. Changes remain a draft until Save & Load.");
    view.addProperty->addOption("+ Add property...", "");
    for(const nlohmann::json &option:m_catalog)
    {
        const std::string group=text(option, "group");
        const std::string key=text(option, "name");
        const nlohmann::json &parent=optionGroup(overrides, option);
        if(parent.contains(key))
            continue;
        const std::string qualified=group.empty()?key:group+"."+key;
        view.addProperty->addOption(text(option, "label")+"  ("+qualified+")", qualified);
    }
    view.addProperty->setDisabled(!canAdd);
    height+=RowHeight;
    view.addProperty->onSelection.addCallback(view.addProperty, [this, id, generation, canAdd, picker=view.addProperty](gweni::event::Handler &, gweni::event::Info)
    {
        if(!canAdd || generation!=m_runtimeGeneration || indexOf(id)>=m_models.size())
            return;
        const nlohmann::json *option=nullptr;
        for(const nlohmann::json &registered:m_catalog)
        {
            const std::string group=text(registered, "group");
            const std::string qualified=group.empty()?text(registered, "name"):group+"."+text(registered, "name");
            if(qualified==picker->getValue())
            {
                option=&registered;
                break;
            }
        }
        if(!option)
            return;
        const auto pending=std::make_shared<PendingProperty>();
        pending->group=text(*option, "group");
        pending->key=text(*option, "name");
        if(option->contains("default") && !(*option)["default"].is_null() && runtimeValueError(*option, (*option)["default"]).empty())
        {
            pending->value=(*option)["default"];
            pending->hasValue=true;
        }
        m_pendingProperties[id]=pending;
        renderModels();
    });
    const auto pendingIt=m_pendingProperties.find(id);
    if(pendingIt!=m_pendingProperties.end())
    {
        const auto pending=pendingIt->second;
        const auto active=[this, id, generation, pending]()
        {
            const auto found=m_pendingProperties.find(id);
            return generation==m_runtimeGeneration && indexOf(id)<m_models.size()
                && found!=m_pendingProperties.end() && found->second==pending;
        };
        const nlohmann::json *option=findCatalogOption(pending->group, pending->key);
        if(option)
        {
            gweni::controls::Base *buttons=view.box->newChild<gweni::controls::Base>();
            buttons->setDock(gweni::DockPosition::Top);
            buttons->setHeight(RowHeight);
            view.cancelProperty=buttons->newChild<gweni::controls::Button>();
            view.cancelProperty->setText("Cancel");
            view.cancelProperty->setDock(gweni::DockPosition::Right);
            fixWidth(view.cancelProperty, 80);
            view.confirmProperty=buttons->newChild<gweni::controls::Button>();
            view.confirmProperty->setText("Add override");
            view.confirmProperty->setDock(gweni::DockPosition::Right);
            fixWidth(view.confirmProperty, 120);
            view.confirmProperty->setDisabled(!canAdd || !pending->hasValue);
            height+=RowHeight;
            height+=addRuntimeEditor(view.box, view.pendingProperty, *option, pending->value,
                [active, canAdd, pending, spec=*option, confirm=view.confirmProperty](const nlohmann::json &value)
            {
                if(!active())
                    return std::string("an active editor");
                const std::string error=runtimeValueError(spec, value);
                pending->hasValue=error.empty();
                confirm->setDisabled(!canAdd || !pending->hasValue);
                if(error.empty())
                    pending->value=value;
                return error;
            }, [active, canAdd, pending, confirm=view.confirmProperty](bool valid)
            {
                if(!active())
                    return;
                pending->hasValue=valid;
                confirm->setDisabled(!canAdd || !valid);
            }, [this, id, generation](int delta)
            {
                if(generation==m_runtimeGeneration)
                    resizeRuntimeEntry(id, delta);
            });
            if(!pending->hasValue)
                view.pendingProperty.error->setText("Enter a value before adding this property.");
            view.cancelProperty->onPressCaller.addCallback(view.cancelProperty, [this, id, generation](gweni::event::Handler &, gweni::event::Info)
            {
                if(generation!=m_runtimeGeneration)
                    return;
                m_pendingProperties.erase(id);
                renderModels();
            });
            view.confirmProperty->onPressCaller.addCallback(view.confirmProperty, [this, id, active, canAdd, pending, errorLabel=view.pendingProperty.error](gweni::event::Handler &, gweni::event::Info)
            {
                if(!active() || !canAdd || !pending->hasValue)
                    return;
                const std::string error=setRuntimeValue(indexOf(id), pending->group, pending->key, pending->value);
                if(error.empty())
                {
                    m_pendingProperties.erase(id);
                    renderModels();
                }
                else
                {
                    errorLabel->setText("Cannot add property: "+error);
                    errorLabel->setToolTipText(errorLabel->getText());
                }
            });
        }
    }
    if(!canAdd)
    {
        const std::string note=!m_catalogError.empty()?"The runtime options are unavailable: "+m_catalogError:
            m_catalogRequest.complete?"The server lists no runtime options.":"Loading the runtime options...";
        view.runtimeNote=addLine(view.box, note, LabelHeight, m_catalogError.empty()?palette::muted:palette::bad);
        height+=LabelHeight;
    }
    if(overrides.empty())
    {
        gweni::controls::Label *empty=addLine(view.box, "No explicit runtime overrides. Add a property to override an inherited value.", LabelHeight);
        if(!view.runtimeNote)
            view.runtimeNote=empty;
        return height+LabelHeight;
    }
    // Enumerate the draft, never model values or catalog defaults. Objects are
    // groups unless registered as a top-level property; unknown children stay.
    for(auto property=overrides.begin(); property!=overrides.end(); ++property)
    {
        if(property.value().is_object() && !findCatalogOption("", property.key()) && !property.value().empty())
        {
            addLine(view.box, groupHeader(property.key()), LabelHeight);
            height+=LabelHeight;
            for(auto nested=property.value().begin(); nested!=property.value().end(); ++nested)
                height+=addRuntimeRow(view, index, property.key(), nested.key(), nested.value(), findCatalogOption(property.key(), nested.key()));
        }
        else
            height+=addRuntimeRow(view, index, "", property.key(), property.value(), findCatalogOption("", property.key()));
    }
    return height;
}

void ConfigPanel::resizeRuntimeEntry(uint64_t id, int delta)
{
    const size_t index=indexOf(id);
    if(index>=m_entries.size())
        return;
    Entry &view=m_entries[index];
    view.box->setHeight(view.box->getHeight()+delta);
    m_listHeight+=delta;
    m_list->setHeight(m_listHeight);
    layoutContent();
}

void ConfigPanel::layoutContent()
{
    // the scrolled content is as tall as its parts: the intro card, the
    // message, the header, the models, the GPU card, the server settings card
    // and the updates card, with their margins
    m_content->setHeight(60+12+(m_message->getText().empty()?0:RowHeight)+RowHeight+8+m_listHeight+m_gpuCardHeight+12
        +m_serverSettings->height()+12+UpdateSettings::Height+12);
}

void ConfigPanel::renderGpus()
{
    gweni::controls::Base::List previous=m_gpuList->getChildren();
    for(gweni::controls::Base *child:previous)
        child->delayedDelete();
    m_gpuRows.clear();

    if(m_gpus.empty())
    {
        addLine(m_gpuList, "No GPUs detected.", RowHeight);
        m_gpuList->setHeight(RowHeight);
        m_gpuCardHeight=RowHeight+LabelHeight+40;
        m_gpuCard->setHeight(m_gpuCardHeight);
        layoutContent();
        return;
    }

    for(const nlohmann::json &gpu:m_gpus)
    {
        const int index=static_cast<int>(number(gpu, "index"));
        const double total=number(gpu, "vram_total_mb");
        const bool overridden=flag(gpu, "vram_overridden");

        gweni::controls::Base *row=m_gpuList->newChild<gweni::controls::Base>();
        row->setDock(gweni::DockPosition::Top);
        row->setHeight(40);
        row->setMargin(gweni::Margin(0, 2, 0, 2));

        GpuRow view;
        // Override rightmost, so the rows line up whether Clear shows or not
        view.overrideButton=row->newChild<gweni::controls::Button>();
        view.overrideButton->setText("Override");
        view.overrideButton->setDock(gweni::DockPosition::Right);
        fixWidth(view.overrideButton, 80);
        view.overrideButton->onPressCaller.addCallback(view.overrideButton, [this, index, total](gweni::event::Handler &, gweni::event::Info) { m_vram.prompt(index, total); });
        view.clearButton=row->newChild<gweni::controls::Button>();
        view.clearButton->setText("Clear");
        view.clearButton->setDock(gweni::DockPosition::Right);
        fixWidth(view.clearButton, 60);
        view.clearButton->setMargin(gweni::Margin(0, 0, 6, 0));
        view.clearButton->setHidden(!overridden);
        view.clearButton->onPressCaller.addCallback(view.clearButton, [this, index](gweni::event::Handler &, gweni::event::Info) { m_vram.clear(index); });

        view.name=addLine(row, text(gpu, "name")+" ("+text(gpu, "backend")+")"+(overridden?"  [overridden]":""), 20, gweni::Color(220, 224, 240));
        view.memory=addLine(row, "VRAM: "+formatMb(total)+" total  -  Free: "+formatMb(number(gpu, "vram_free_mb")), 18);
        m_gpuRows.push_back(view);
    }
    m_gpuList->setHeight(static_cast<int>(m_gpus.size())*44);
    m_gpuCardHeight=static_cast<int>(m_gpus.size())*44+LabelHeight+40;
    m_gpuCard->setHeight(m_gpuCardHeight);
    layoutContent();
}

}//namespace dashboard
}//namespace arbiterAI
