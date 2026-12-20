#ifndef _arbiterAI_runtimeOptions_h_
#define _arbiterAI_runtimeOptions_h_

#include <string>
#include <vector>
#include <optional>
#include <variant>
#include <nlohmann/json.hpp>

namespace arbiterAI
{

/// Runtime options that control llama.cpp model loading and inference behavior.
/// These can be set per-model in the config and overridden at load time via the API.
/// Every field is declared once in runtimeOptionRegistry(), which drives parsing,
/// JSON output, merging and the GET /api/runtime-options catalog.
struct RuntimeOptions {
    std::optional<bool> flashAttn;
    std::optional<std::string> kvCacheTypeK;
    std::optional<std::string> kvCacheTypeV;
    std::optional<bool> noMmap;
    std::optional<int> reasoningBudget;
    std::optional<bool> swaFull;
    std::optional<int> nGpuLayers;
    std::optional<std::string> overrideTensor;
    std::optional<bool> vulkanNoHostVisibleVram;
    std::optional<int> nBatch;
    std::optional<int> nUbatch;
    std::optional<int> nThreads;
    std::optional<int> nThreadsBatch;
    std::optional<std::string> loadMode;
    std::optional<std::string> lazyMode;
    std::optional<bool> noKvOffload;
    std::optional<std::string> splitMode;
    std::optional<std::vector<double>> tensorSplit;
    std::optional<int> mainGpu;
    std::optional<bool> cpuMoe;
    std::optional<int> nCpuMoe;
    std::optional<std::string> chatTemplate;
    std::optional<bool> mmprojUseGpu;
    std::optional<int> imageMinTokens;
    std::optional<int> imageMaxTokens;
    std::optional<int> nParallel;
    std::optional<int> prefillYield;
    std::optional<int> promptCacheAffinityProtectionSeconds;
    std::optional<int> ctxCheckpoints;
    std::optional<int> checkpointMinStep;
    std::optional<bool> kvUnified;

    // the "sampling" group: per-model defaults of llama-server's request fields
    std::optional<double> temperature;
    std::optional<int> topK;
    std::optional<double> topP;
    std::optional<double> minP;
    std::optional<double> typicalP;
    std::optional<double> topNSigma;
    std::optional<int> minKeep;
    std::optional<double> repeatPenalty;
    std::optional<int> repeatLastN;
    std::optional<double> presencePenalty;
    std::optional<double> frequencyPenalty;
    std::optional<double> dryMultiplier;
    std::optional<double> dryBase;
    std::optional<int> dryAllowedLength;
    std::optional<int> dryPenaltyLastN;
    std::optional<std::vector<std::string>> drySequenceBreakers;
    std::optional<double> xtcProbability;
    std::optional<double> xtcThreshold;
    std::optional<int> mirostat;
    std::optional<double> mirostatTau;
    std::optional<double> mirostatEta;
    std::optional<double> dynatempRange;
    std::optional<double> dynatempExponent;
    std::optional<std::vector<std::string>> samplers;

    // the "speculative" group: speculative decoding
    std::optional<std::vector<std::string>> specTypes;
    std::optional<std::string> specDraftModel;
    std::optional<std::string> specDraftVariant;
    std::optional<int> specDraftNGpuLayers;
    std::optional<std::string> specCacheTypeK;
    std::optional<std::string> specCacheTypeV;
    std::optional<int> specNMax;
    std::optional<int> specNMin;
    std::optional<double> specPMin;

    /// Merge another set of options on top of this one (override only non-empty fields).
    void mergeFrom(const RuntimeOptions &other);
    /// Take \p other's value of every live option (set or unset); load-time
    /// options keep theirs.
    void takeLiveOptions(const RuntimeOptions &other);

    /// load_mode, or the no_mmap alias (true: "none", false: "mmap") when
    /// load_mode is unset; nullopt when neither is set.
    std::optional<std::string> resolvedLoadMode() const;

    /// Whether these options keep weights off the GPU: cpu_moe, n_cpu_moe > 0 or
    /// an override_tensor entry to a CPU buffer type. Whether n_gpu_layers does
    /// takes the model's layer count (WeightPlacement::layersOffGpu).
    bool movesWeightsOffGpu() const;
};

enum class RuntimeOptionApply
{
    LoadTime,   ///< Takes effect when the model is (re)loaded
    Live        ///< Applied to an already loaded model by a load call
};

using RuntimeOptionField=std::variant<
    std::optional<bool> RuntimeOptions::*,
    std::optional<int> RuntimeOptions::*,
    std::optional<std::string> RuntimeOptions::*,
    std::optional<std::vector<double>> RuntimeOptions::*,
    std::optional<double> RuntimeOptions::*,
    std::optional<std::vector<std::string>> RuntimeOptions::*>;

/// The groups whose options a runtime_options object holds in an object of
/// the group's name.
extern const char *const SamplingGroup;
extern const char *const SpeculativeGroup;

struct RuntimeOptionGroup {
    std::string name;
    std::string label;          ///< the dashboard's header of the group
    std::string description;    ///< the schema's description of the group's object
};

/// The groups, in the registry's order.
const std::vector<RuntimeOptionGroup> &runtimeOptionGroups();

struct RuntimeOptionSpec {
    std::string name;                       ///< JSON name
    std::string label;                      ///< short display name (the dashboard's row label)
    RuntimeOptionField field;               ///< RuntimeOptions member; its type is the option's type
    RuntimeOptionApply apply;
    nlohmann::json defaultValue;            ///< null: llama.cpp / the model decides
    std::vector<std::string> validValues;   ///< strings, and each string of a list; empty = any
    std::optional<double> minimum;          ///< numbers, and each number of a list
    std::optional<double> maximum;          ///< numbers, and each number of a list
    std::string description;
    std::string group;                      ///< empty, or a runtimeOptionGroups() name

    /// JSON Schema type name: "boolean", "integer", "string", "number" or "array".
    std::string typeName() const;
    /// The JSON Schema type of a list's items: "number" or "string"; empty for other types.
    std::string itemTypeName() const;
};

/// The one table of runtime options.
const std::vector<RuntimeOptionSpec> &runtimeOptionRegistry();
/// The option \p name of \p group (empty: a top-level option); null when none.
const RuntimeOptionSpec *findRuntimeOption(const std::string &name, const std::string &group=std::string());

/// Parse a runtime_options object into opts; a group's options are read from
/// the group's object. Unknown names, wrong types and values
/// outside the valid values/range are reported in errors and skipped; the valid
/// options are still set. Returns true when errors is empty.
bool parseRuntimeOptions(const nlohmann::json &j, RuntimeOptions &opts, std::vector<std::string> &errors);

/// Check a request's sampling fields (samplingFieldsToJson's object) against
/// the sampling group's types, ranges and valid values, or the fields of
/// another \p group by its options' names; fields outside the group are not
/// checked. Returns true when errors is empty.
bool checkSamplingFields(const nlohmann::json &fields, std::vector<std::string> &errors,
    const std::string &group=SamplingGroup);

/// The set options as a runtime_options object (unset options are left out;
/// a group's go in the group's object).
nlohmann::json runtimeOptionsToJson(const RuntimeOptions &opts);

/// The GET /api/runtime-options catalog: one entry per registered option (a
/// group's carry "group": its name).
nlohmann::json runtimeOptionCatalog();

/// The runtime_options object of the model config schema, generated from the registry.
nlohmann::json runtimeOptionsSchema();

} // namespace arbiterAI

#endif//_arbiterAI_runtimeOptions_h_
