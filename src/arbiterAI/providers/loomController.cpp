#include "arbiterAI/providers/loomController.h"
#include "arbiterAI/computeGate.h"

#include <fstream>

namespace arbiterAI
{
namespace detail
{
namespace
{
bool contained(const std::filesystem::path &root, const std::filesystem::path &path)
{
    const std::filesystem::path relative=path.lexically_relative(root);
    return !relative.empty() && !relative.is_absolute() &&
        *relative.begin() != "..";
}

bool preparedPaths(const nlohmann::json &value, const std::filesystem::path &root,
    bool allowAssetLinks=false)
{
    if(value.is_object())
    {
        for(const auto &entry:value.items())
        {
            if(entry.key() == "path" || entry.key() == "directory")
            {
                if(!entry.value().is_string())
                    return false;
                const std::filesystem::path input=entry.value().get<std::string>();
                const std::filesystem::path resolved=std::filesystem::canonical(root / input);
                if(input.is_absolute() || !contained(root, (root / input).lexically_normal()) ||
                    (!allowAssetLinks && !contained(root, resolved)))
                    return false;
            }
            else if(entry.key() != "origin" && !preparedPaths(entry.value(), root, allowAssetLinks))
                return false;
        }
    }
    else if(value.is_array())
    {
        for(const nlohmann::json &entry:value)
            if(!preparedPaths(entry, root, allowAssetLinks))
                return false;
    }
    return true;
}

std::future<LoomResult> refusal(ErrorCode code, const char *diagnostic)
{
    std::promise<LoomResult> result;
    result.set_value({code, diagnostic});
    return result.get_future();
}
}

LoomResult loomDeclaration(const ModelInfo &model, std::string &declaration)
{
    if(model.provider != "loom" || !model.loomOptions)
        return {ErrorCode::InvalidRequest, "Loom requires explicit loom_options"};
    const LoomOptions &options=*model.loomOptions;
    try
    {
        const std::filesystem::path root=std::filesystem::canonical(options.packagePath);
        const std::filesystem::path card=std::filesystem::canonical(root / options.cardPath);
        if(!std::filesystem::is_directory(root) || !contained(root, card) ||
            std::filesystem::path(options.cardPath).is_absolute())
            return {ErrorCode::InvalidRequest, "Loom card must be inside the prepared package"};
        std::ifstream file(card);
        const nlohmann::json contents=nlohmann::json::parse(file);
        const nlohmann::json &service=contents.at("services").at(options.service);
        const std::string kind=service.at("kind").get<std::string>();
        const std::map<std::string, std::string> modes={
            {"chat", "text"}, {"embedding", "embedding"}, {"transcription", "recognition"},
            {"speech", "speech"}, {"image", "image"}};
        if(modes.find(model.mode) == modes.end() || modes.at(model.mode) != kind)
            return {ErrorCode::InvalidRequest, "Loom service kind does not match model mode"};
        if(model.supportsImageInput() && (kind != "text" || !service.contains("components") ||
            !service.at("components").contains("image") ||
            service.at("components").at("image").value("version", 0) != 1))
            return {ErrorCode::InvalidRequest, "Loom advertised image input requires a native image component v1"};
        const std::string prefix="xdna://";
        const std::string suffix="?columns=8";
        const size_t selectorSize=options.device.size() > prefix.size() + suffix.size() ?
            options.device.size() - prefix.size() - suffix.size() : 0;
        const bool npu=options.device.rfind(prefix, 0) == 0 && selectorSize > 0 &&
            options.device.compare(prefix.size() + selectorSize, suffix.size(), suffix) == 0 &&
            options.device.find_first_not_of("0123456789", prefix.size()) == prefix.size() + selectorSize;
        if((kind == "embedding" && !npu) ||
            (kind != "embedding" && options.device.rfind("amdgpu://", 0) != 0))
            return {ErrorCode::InvalidRequest, "Loom package/service has no qualified path for this device"};
        if(kind == "embedding" && options.bounds.contextTokens != 128)
            return {ErrorCode::InvalidRequest, "Loom embedding context must equal the fixed 128-token-slot cohort"};
        if(kind == "recognition" && options.bounds.contextTokens != 512)
            return {ErrorCode::InvalidRequest, "Loom Moonshine context must equal its fixed 512-token decoder bound"};
        if(kind == "speech" && options.bounds.contextTokens != 512)
            return {ErrorCode::InvalidRequest, "Loom Pocket TTS context must equal its bounded 512-token preset"};
        const nlohmann::json &variant=contents.at("variants").at(options.variant)
            .at("services").at(options.service);
        const nlohmann::json &programs=variant.at("programs");
        if(std::find(programs.begin(), programs.end(), options.programs) == programs.end())
            return {ErrorCode::InvalidRequest, "Loom variant does not support selected programs"};
        if(options.preset)
        {
            const nlohmann::json &preset=contents.at("presets").at(*options.preset);
            if(preset.at("service") != options.service || preset.at("variant") != options.variant ||
                preset.at("programs") != options.programs)
                return {ErrorCode::InvalidRequest, "Loom preset disagrees with explicit selection"};
        }
        if(!preparedPaths(contents.at("programs").at(options.programs), root) ||
            !preparedPaths(variant, root, true))
            return {ErrorCode::InvalidRequest, "Loom selected assets must exist inside the prepared package"};
        nlohmann::json selection={{"path", options.cardPath}, {"service", options.service},
            {"variant", options.variant}, {"programs", options.programs}};
        if(options.preset)
            selection["preset"]=*options.preset;
        nlohmann::json definition={{"kind", kind}, {"pending_requests", 1}};
        if(kind == "speech")
            definition["options"]={{"context_capacity", 512}, {"rotary_capacity", 4096},
                {"chunk_tokens", 50}, {"input_tokens", 4096}, {"request_capacity", 1}, {"batch_capacity", 1},
                {"threads", options.bounds.workers}, {"voice_capacity", 3}, {"voice_frame_capacity", 192},
                {"voice_audio_capacity", 16777216}};
        if(kind == "image")
        {
            if(contents.at("model").at("id") != "krea/Krea-2-Turbo" ||
                service.at("version") != 1 || service.at("interface").at("denoising_steps") != 8 ||
                options.variant != "int8-convrot" || options.programs != "source" ||
                options.preset != std::optional<std::string>{"image-bounded-workspace"} ||
                options.bounds.contextTokens != 512)
                return {ErrorCode::InvalidRequest, "Loom image requires the bounded Krea int8-convrot/source preset and 512 text slots"};
            const nlohmann::json &preset=contents.at("presets").at(*options.preset);
            const nlohmann::json &execution=preset.at("execution");
            if(execution.at("width") != 1024 || execution.at("height") != 1024 ||
                execution.at("text_tokens") != 512 ||
                preset.at("options").at("workspace_limit_bytes") != 805306368)
                return {ErrorCode::InvalidRequest, "Loom image preset differs from the prepared geometry/workspace contract"};
            definition["width"]=1024;
            definition["height"]=1024;
            definition["text_tokens"]=512;
            definition["options"]={{"workspace_limit_bytes", 805306368}};
        }
        declaration=nlohmann::json{{"name", model.model}, {"model", selection},
            {"definition", definition}}.dump();
        return {};
    }
    catch(const std::exception &error)
    {
        return {ErrorCode::InvalidRequest, std::string("Invalid prepared Loom package/card/selection: ") + error.what()};
    }
}

LoomController::LoomController(Factory factory):m_factory(std::move(factory))
{
}

LoomController &LoomController::instance()
{
    // The gate outlives the controller's final native drain.
    ComputeGate::instance();
    static LoomController controller;
    return controller;
}

LoomController::~LoomController()
{
    while(shutdown().code != ErrorCode::Success)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

LoomResult LoomController::load(const ModelInfo &model)
{
    if(ComputeGate::instance().isClosed())
        return {ErrorCode::ServerOverloaded, "Loom compute gate is closed"};
    std::string declaration;
    const LoomResult valid=loomDeclaration(model, declaration);
    if(valid.code != ErrorCode::Success)
        return valid;
    const std::string selection=loomOptionsToJson(*model.loomOptions).dump();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_stopping || m_transition)
            return {ErrorCode::ServerOverloaded, "Loom lifecycle admission is closed"};
        if(m_owner)
        {
            if(m_loaded && m_model == model.model && m_selection == selection &&
                m_owner->snapshot().accepting)
                return {};
            return {ErrorCode::ServerOverloaded, "Loom residency is occupied; unload the resident package first"};
        }
        m_model=model.model;
        m_transition=true;
    }
    std::shared_ptr<LoomOwner> owner=std::make_shared<LoomOwner>(model.loomOptions->bounds,
        m_factory(*model.loomOptions, std::move(declaration)));
    const LoomResult result=owner->ready();
    // Even a failed prepare owns native resources until real retirement.
    const LoomResult retirement=result.code == ErrorCode::Success ? LoomResult{} : owner->close();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(result.code == ErrorCode::Success || retirement.code != ErrorCode::Success)
        {
            m_owner=std::move(owner);
            m_model=model.model;
            m_selection=selection;
            m_loaded=result.code == ErrorCode::Success;
            m_report={};
            m_report.modelName=model.model;
            m_report.variant=model.loomOptions->variant;
            m_report.provider="loom";
            m_report.mode=model.mode;
            m_report.providerManaged=true;
            m_report.contextSize=model.loomOptions->bounds.contextTokens;
            m_report.state=ModelState::Loaded;
            m_report.memoryUsageAvailable=false;
            m_report.ramUsageMb=-1;
            m_report.vramUsageMb=-1;
        }
        else
        {
            m_model.clear();
        }
        m_transition=false;
        m_changed.notify_all();
    }
    return result.code != ErrorCode::Success && retirement.code != ErrorCode::Success ?
        LoomResult{retirement.code, result.diagnostic + "; retirement: " + retirement.diagnostic} : result;
}

LoomResult LoomController::unload(const std::string &model)
{
    std::shared_ptr<LoomOwner> owner;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_model != model)
            return {ErrorCode::ModelNotLoaded, "Loom model is not resident"};
        if(m_transition)
            return {ErrorCode::ServerOverloaded, "Loom lifecycle transition in progress"};
        if(!m_owner)
            return {ErrorCode::ModelNotLoaded, "Loom model is not resident"};
        if(m_owner->onWorkerThread())
            return {ErrorCode::InvalidRequest, "Reentrant Loom lifecycle call"};
        m_transition=true;
        owner=m_owner;
    }
    const LoomResult result=owner->close();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(result.code == ErrorCode::Success)
        {
            m_owner.reset();
            m_loaded=false;
            m_model.clear();
            m_selection.clear();
        }
        m_transition=false;
        m_changed.notify_all();
    }
    return result;
}

LoomResult LoomController::shutdown()
{
    std::string model;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if(m_owner && m_owner->onWorkerThread())
            return {ErrorCode::InvalidRequest, "Reentrant Loom shutdown"};
        m_stopping=true;
        m_changed.wait(lock, [this] { return !m_transition; });
        if(!m_owner)
            return {};
        model=m_model;
    }
    return unload(model);
}

LoomResult LoomController::start()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if(!m_stopping)
        return {};
    if(m_transition || m_owner)
        return {ErrorCode::ServerOverloaded, "Loom cannot restart before native retirement"};
    m_stopping=false;
    return {};
}

std::vector<LoadedModel> LoomController::loaded() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_loaded ? std::vector<LoadedModel>{m_report} : std::vector<LoadedModel>{};
}

std::future<LoomResult> LoomController::submit(const ModelInfo &model, std::string input,
    LoomBackend::Output output, std::shared_ptr<std::atomic<bool>> cancelled)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if(ComputeGate::instance().isClosed())
        return refusal(ErrorCode::ServerOverloaded, "Loom compute gate is closed");
    if(m_stopping || m_transition || !m_loaded || m_model != model.model)
        return refusal(ErrorCode::ModelNotLoaded, "Loom model admission is closed");
    if(model.provider != "loom" || !model.loomOptions || m_report.mode != model.mode ||
        m_selection != loomOptionsToJson(*model.loomOptions).dump())
        return refusal(ErrorCode::ModelNotLoaded, "Loom resident selection changed before request admission");
    return m_owner->submit(std::move(input), std::move(output), std::move(cancelled));
}

}
}
