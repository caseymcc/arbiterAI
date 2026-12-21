#ifndef _ARBITERAI_DASHBOARD_CONFIGPANEL_H_
#define _ARBITERAI_DASHBOARD_CONFIGPANEL_H_

#include "data/dataSource.h"
#include "panels/sessionCacheSettings.h"
#include "panels/updateSettings.h"
#include "panels/vramOverride.h"

#include <gweni/controls.h>
#include <gweni/controls/checkBox.h>
#include <gweni/controls/comboBox.h>
#include <gweni/controls/dragNumber.h>
#include <gweni/controls/horizontalSlider.h>
#include <gweni/controls/scrollControl.h>
#include <gweni/controls/searchComboBox.h>
#include <gweni/controls/textBox.h>

#include <nlohmann/json.hpp>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace arbiterAI
{
namespace dashboard
{

/// One startup model as /api/server/config's startup_models holds it.
struct StartupModel {
    std::string model;
    std::string variant;
    /// 0: the largest that fits the devices (the server's "auto")
    int contextSize=0;
    /// Explicit startup overrides, including unsupported saved keys. This is
    /// the in-memory draft; catalog defaults and model values are never merged.
    nlohmann::json runtimeOptions=nlohmann::json::object();
    std::vector<int> devices;
    std::string apiFormat;
    /// locked once loaded: the server keeps it loaded until it is unlocked
    bool locked=false;
    /// the model's lora_adapters, from its startup option; saved to the
    /// model config (not the startup entry) once edited
    nlohmann::json loraAdapters=nlohmann::json::array();
    bool loraEdited=false;
    /// the panel's handle for the entry while it is edited; not saved
    uint64_t id=0;

    nlohmann::json toJson() const;
    static StartupModel fromJson(const nlohmann::json &json);
};

/// The context limits a model fits on some VRAM, from its startup option's
/// memory figures (base memory at a base context, plus memory per 1K tokens):
/// "likely" at 85% of the VRAM, "tight" at all of it. 0 when unknown or when
/// nothing fits; \a known tells the two apart.
struct ContextFit {
    int likely=0;
    int tight=0;
    bool known=false;
};
ContextFit contextFit(const nlohmann::json &option, double vramMb);

/// The Config tab (the old Configuration page): the startup models, each with
/// its model and variant, context size, compute devices, API format, LoRA
/// adapters (the model config's lora_adapters and their default scales) and
/// explicit runtime overrides (editors from /api/runtime-options), saved to
/// /api/server/config and loaded at once; the VRAM overrides; and
/// the prompt cache's RAM (SessionCacheSettings); and the update settings
/// (UpdateSettings).
/// Each initialization request retries until it succeeds; successful config
/// is never loaded again, so edits are never overwritten.
class ConfigPanel {
public:
    ConfigPanel(gweni::controls::Base *page, DataSource &data);

    /// /api/server/config, /api/hardware, the vulkan and cuda startup options
    /// and /api/runtime-options; only unfinished requests not already in flight
    void load();
    /// all five requests have completed, including any required hardware refresh
    bool loaded() const;
    /// a Config entry asks for current hardware, coalescing an outstanding fetch
    void refreshHardware();
    /// a successful mutation makes pre-mutation hardware replies obsolete
    void invalidateHardware();
    /// startup entries can be edited before auxiliary data finishes loading
    bool configReady() const { return m_configRequest.complete; }

    void updateConfig(const nlohmann::json &config);
    /// a /api/runtime-options reply: property editor metadata and add choices
    void updateCatalog(const nlohmann::json &catalog);
    void updateHardware(const nlohmann::json &hardware);
    /// a /api/server/startup-options reply, merged into the model list:
    /// Vulkan's entry wins for a model and variant both accelerators offer
    void updateOptions(const nlohmann::json &options);

    void addModel();
    /// the model is unloaded and the config saved without it
    void removeModel(size_t index);
    /// PUT /api/models/config (api_format); with edited adapters, the model's
    /// config (GET /api/models/config/<model>) with them, PUT back; PUT
    /// /api/server/config, then POST /api/models/<model>/load; each step's
    /// outcome in the entry's status. Both paths use the selected entry's
    /// save-time snapshot; later edits remain in its draft.
    void saveAndLoad(size_t index);
    /// the edited entries as PUT /api/server/config takes them
    nlohmann::json configBody() const;

    void selectModel(size_t index, const std::string &model, const std::string &variant);
    void setContextSize(size_t index, int contextSize);
    void setDevice(size_t index, int gpu, bool on);
    void setApiFormat(size_t index, const std::string &format);
    void setLocked(size_t index, bool locked);
    /// Validate a complete value against the catalog before changing the draft.
    /// Empty strings/lists are values; only removeRuntimeOption erases a key.
    /// \return an error, or empty when stored. Neither operation rebuilds controls
    /// or sends requests. An empty group identifies a top-level property.
    std::string setRuntimeValue(size_t index, const std::string &group, const std::string &key, const nlohmann::json &value);
    /// Remove even an unsupported saved key; erase its enclosing group if empty.
    void removeRuntimeOption(size_t index, const std::string &group, const std::string &key);
    /// Transitional text adapter for existing controls/callers. Names may be
    /// qualified as group.key; unqualified names must be unique in the catalog.
    /// Empty non-string text removes an override; empty string text is stored.
    std::string setRuntimeOption(size_t index, const std::string &option, const std::string &value);
    /// a new adapter (scale 1) at the end of the entry's list
    void addLoraAdapter(size_t index);
    void removeLoraAdapter(size_t index, size_t adapter);
    /// \p field "name", "filename", "url" or "scale" of an adapter. \return
    /// why \p value is not valid ("a number"), empty when it was stored
    std::string setLoraField(size_t index, size_t adapter, const std::string &field, const std::string &value);

    const std::vector<StartupModel> &models() const { return m_models; }
    const std::vector<nlohmann::json> &options() const { return m_options; }
    const std::vector<nlohmann::json> &catalog() const { return m_catalog; }
    const std::string &message() const { return m_message->getText(); }

    /// the controls of an entry, as built for it
    struct Entry {
        gweni::controls::Base *box=nullptr;
        gweni::controls::Label *status=nullptr;
        gweni::controls::Button *save=nullptr;
        gweni::controls::Button *remove=nullptr;
        gweni::controls::ComboBox *model=nullptr;
        gweni::controls::HorizontalSlider *context=nullptr;
        /// the slider's max: the option's, lowered to what the devices hold
        int maxContext=0;
        gweni::controls::Label *contextLabel=nullptr;
        gweni::controls::Label *fit=nullptr;
        std::vector<gweni::controls::CheckBoxWithLabel *> devices;
        gweni::controls::Label *noDevices=nullptr;
        gweni::controls::CheckBoxWithLabel *locked=nullptr;
        gweni::controls::ComboBox *apiFormat=nullptr;
        struct RuntimeList;
        struct RuntimeRow {
            gweni::controls::Base *editor=nullptr;
            gweni::controls::CheckBox *check=nullptr;
            gweni::controls::SearchComboBox *choice=nullptr;
            gweni::controls::DragNumber *number=nullptr;
            gweni::controls::TextBox *field=nullptr;
            gweni::controls::Label *error=nullptr;
            gweni::controls::Button *remove=nullptr;
            bool supported=false;
            std::shared_ptr<RuntimeList> list;
        };
        /// Current ordered item controls; structural edits replace these handles.
        struct RuntimeList {
            std::vector<RuntimeRow> items;
            std::vector<gweni::controls::Button *> remove;
            std::vector<gweni::controls::Button *> up;
            std::vector<gweni::controls::Button *> down;
            gweni::controls::Button *add=nullptr;
        };
        /// Only explicit overrides, indexed by qualified group.key identity.
        /// Literal dots/backslashes in either component are backslash-escaped.
        /// Unsupported saved JSON also has a row and an exact-key removal action.
        std::map<std::string, RuntimeRow> runtimeRows;
        /// String/enum lookup, using the same escaped qualified keys.
        std::map<std::string, gweni::controls::TextBox *> runtimeFields;
        std::map<std::string, gweni::controls::SearchComboBox *> runtimeChoices;
        gweni::controls::SearchComboBox *addProperty=nullptr;
        /// Unconfirmed values stay outside StartupModel::runtimeOptions.
        RuntimeRow pendingProperty;
        gweni::controls::Button *confirmProperty=nullptr;
        gweni::controls::Button *cancelProperty=nullptr;
        /// Loading, unavailable, empty catalog or empty override state.
        gweni::controls::Label *runtimeNote=nullptr;
        struct LoraRow {
            gweni::controls::TextBox *name=nullptr;
            gweni::controls::TextBox *filename=nullptr;
            gweni::controls::TextBox *url=nullptr;
            gweni::controls::TextBox *scale=nullptr;
            gweni::controls::Button *remove=nullptr;
        };
        std::vector<LoraRow> lora;
        gweni::controls::Button *addLora=nullptr;
    };
    const std::vector<Entry> &entries() const { return m_entries; }
    gweni::controls::Button *addButton() const { return m_add; }
    struct GpuRow {
        gweni::controls::Label *name=nullptr;
        gweni::controls::Label *memory=nullptr;
        gweni::controls::Button *overrideButton=nullptr;
        gweni::controls::Button *clearButton=nullptr;
    };
    const std::vector<GpuRow> &gpuRows() const { return m_gpuRows; }
    VramOverride &vram() { return m_vram; }
    SessionCacheSettings &sessionCache() { return *m_sessionCache; }
    UpdateSettings &updates() { return *m_updates; }
    gweni::controls::ScrollControl *scroll() const { return m_scroll; }

private:
    void loadHardware();
    const nlohmann::json *findOption(const std::string &model, const std::string &variant) const;
    const nlohmann::json *findCatalogOption(const std::string &name) const;
    const nlohmann::json *findCatalogOption(const std::string &group, const std::string &key) const;
    /// One explicit property; a null option preserves unsupported JSON. Returns its height.
    int addRuntimeRow(Entry &view, size_t index, const std::string &group, const std::string &key,
        const nlohmann::json &value, const nlohmann::json *option);
    int addRuntimeProperties(Entry &view, size_t index);
    int addRuntimeEditor(gweni::controls::Base *parent, Entry::RuntimeRow &row, const nlohmann::json &option,
        const nlohmann::json &value, std::function<std::string(const nlohmann::json &)> submit,
        std::function<void(bool)> validity={}, std::function<void(int)> resized={});
    void resizeRuntimeEntry(uint64_t id, int delta);
    struct PendingProperty {
        std::string group;
        std::string key;
        nlohmann::json value;
        bool hasValue=false;
    };
    /// Stable entry IDs preserve unconfirmed values through metadata rebuilds.
    std::map<uint64_t, std::shared_ptr<PendingProperty>> m_pendingProperties;
    /// Delayed deletion can deliver editor feedback from a previous form.
    uint64_t m_runtimeGeneration=0;
    /// the entry's LoRA adapter rows and their add button; \return their height
    int addLoraRows(Entry &view, size_t index);
    /// the edited adapters into the model's config; \p done with the outcome
    void saveLora(const StartupModel &entry, std::function<void(bool ok, const std::string &error)> done);
    /// the devices' VRAM, or every GPU's with none chosen
    double devicesVram(const StartupModel &entry) const;
    /// Restore gestures before retiring controls or replacing their metadata.
    void cancelRuntimeEdits();
    void renderModels();
    void renderEntryContext(size_t index);
    /// the entry's context max, lowering its saved value to what its devices
    /// hold; the placeholder max (no option yet) lowers nothing
    int limitContext(size_t index);
    void setSliderRange(size_t index);
    void renderGpus();
    void layoutContent();
    /// the entry's index now, or m_models.size() once it is removed
    size_t indexOf(uint64_t id) const;
    void setStatus(uint64_t id, const std::string &text, const gweni::Color &color);
    void setSaving(uint64_t id, bool saving);
    void addEntry(StartupModel entry);
    void saveAll(std::function<void(bool ok, const std::string &error)> done);

    DataSource &m_data;
    gweni::controls::Base *m_page;
    VramOverride m_vram;
    gweni::controls::ScrollControl *m_scroll;
    gweni::controls::Base *m_content;
    gweni::controls::Label *m_message;
    gweni::controls::Button *m_add;
    gweni::controls::Base *m_list;
    gweni::controls::Base *m_gpuCard;
    gweni::controls::Base *m_gpuList;
    std::unique_ptr<SessionCacheSettings> m_sessionCache;
    std::unique_ptr<UpdateSettings> m_updates;

    std::vector<StartupModel> m_models;
    std::vector<Entry> m_entries;
    /// each entry's status line and whether a save is in flight, kept by id
    /// across re-renders
    struct EntryStatus {
        std::string text;
        gweni::Color color;
        bool saving=false;
    };
    std::map<uint64_t, EntryStatus> m_statuses;
    uint64_t m_nextId=1;
    std::vector<nlohmann::json> m_options;
    /// each accelerator's options, as its reply gave them
    std::map<std::string, nlohmann::json> m_optionReplies;
    /// /api/runtime-options' runtime_options, in its order
    std::vector<nlohmann::json> m_catalog;
    std::string m_catalogError;
    struct RequestState {
        bool complete=false;
        bool inFlight=false;
    };
    RequestState m_configRequest;
    RequestState m_catalogRequest;
    RequestState m_hardwareRequest;
    uint64_t m_hardwareRevision=0;
    std::map<std::string, RequestState> m_optionRequests={{"vulkan", {}}, {"cuda", {}}};
    nlohmann::json m_gpus=nlohmann::json::array();
    std::vector<GpuRow> m_gpuRows;
    int m_listHeight=0;
    int m_gpuCardHeight=0;
    bool m_settingSlider=false;
};

}//namespace dashboard
}//namespace arbiterAI

#endif//_ARBITERAI_DASHBOARD_CONFIGPANEL_H_
