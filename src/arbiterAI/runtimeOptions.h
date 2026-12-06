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
    std::optional<bool> noKvOffload;
    std::optional<std::string> splitMode;
    std::optional<std::vector<double>> tensorSplit;
    std::optional<int> mainGpu;
    std::optional<bool> cpuMoe;
    std::optional<int> nCpuMoe;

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
    std::optional<std::vector<double>> RuntimeOptions::*>;

struct RuntimeOptionSpec {
    std::string name;                       ///< JSON name
    std::string label;                      ///< short display name (the dashboard's row label)
    RuntimeOptionField field;               ///< RuntimeOptions member; its type is the option's type
    RuntimeOptionApply apply;
    nlohmann::json defaultValue;            ///< null: llama.cpp / the model decides
    std::vector<std::string> validValues;   ///< strings only; empty = any
    std::optional<int> minimum;             ///< integers, and each number of a list
    std::optional<int> maximum;             ///< integers, and each number of a list
    std::string description;

    /// JSON Schema type name: "boolean", "integer", "string" or "array" (of numbers).
    std::string typeName() const;
};

/// The one table of runtime options.
const std::vector<RuntimeOptionSpec> &runtimeOptionRegistry();
const RuntimeOptionSpec *findRuntimeOption(const std::string &name);

/// Parse a runtime_options object into opts. Unknown names, wrong types and values
/// outside the valid values/range are reported in errors and skipped; the valid
/// options are still set. Returns true when errors is empty.
bool parseRuntimeOptions(const nlohmann::json &j, RuntimeOptions &opts, std::vector<std::string> &errors);

/// The set options as a runtime_options object (unset options are left out).
nlohmann::json runtimeOptionsToJson(const RuntimeOptions &opts);

/// The GET /api/runtime-options catalog: one entry per registered option.
nlohmann::json runtimeOptionCatalog();

/// The runtime_options object of the model config schema, generated from the registry.
nlohmann::json runtimeOptionsSchema();

} // namespace arbiterAI

#endif//_arbiterAI_runtimeOptions_h_
