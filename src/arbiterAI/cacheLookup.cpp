#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/modelManager.h"

#ifdef ARBITERAI_ENABLE_LLAMA
#include "arbiterAI/chatFormat.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/providers/llama.h"
#endif

#include <algorithm>
#include <limits>

namespace arbiterAI
{
namespace
{
bool textConversation(const CompletionRequest &request)
{
    for(const Message &message:request.messages)
    {
        for(const ContentPart &part:message.parts)
        {
            if(part.type!="text")
                return false;
        }
    }
    return true;
}

#ifdef ARBITERAI_ENABLE_LLAMA
ErrorCode lookupResident(const CompletionRequest &request, const ModelInfo &info,
    CacheLookupResult &result, const std::string &variant)
{
    ModelRuntime::ResidentRead read=ModelRuntime::instance().readResident(request.model);
    if(!read.acquired())
    {
        result.reason="runtime_transition";
        return ErrorCode::Success;
    }
    const LoadedModel *resident=read.get();
    if(resident&&!resident->variant.empty())
        result.residentVariant=resident->variant;
    if(resident&&(resident->state==ModelState::Loading||resident->state==ModelState::Unloading))
    {
        result.reason="model_transition";
        return ErrorCode::Success;
    }
    if(!resident||resident->state!=ModelState::Loaded||!resident->engine||!resident->llamaModel
        ||(!variant.empty()&&resident->variant!=variant))
    {
        result.status=CacheLookupResult::Status::NotLoaded;
        result.reason=resident&&!variant.empty()&&resident->variant!=variant?"variant_not_loaded":"model_not_loaded";
        result.estimatedReusableTokens=0;
        return ErrorCode::Success;
    }

    std::vector<float> scales;
    std::string error;
    if(!requestLoraScales(resident->loraAdapters, request, scales, error))
        return ErrorCode::InvalidRequest;
    const LoraSet selected=loraSet(resident->loraAdapters, scales);
    std::vector<SessionCache::Adapter> adapters;
    for(size_t i=0; i<selected.adapters.size(); ++i)
        adapters.push_back({reinterpret_cast<uintptr_t>(selected.adapters[i]), selected.scales[i]});

    // No runtime getters below: read pins every model/template/adapter input.
    Llama provider;
    std::vector<int32_t> tokens;
    std::string prompt;
    std::shared_ptr<ChatSession> session;
    const std::optional<int> reasoningBudget=completionReasoningBudget(request, resident->activeOptions.reasoningBudget);
    const ErrorCode code=provider.tokenizePrompt(resident->llamaModel, resident->chatFormat, request, info,
        reasoningBudget, tokens, prompt, &session);
    if(code!=ErrorCode::Success)
        return code;
    if(session&&!session->grammar().empty())
    {
        // Validate the template's effective grammar exactly as generation does,
        // without accepting or sampling tokens or accessing a llama_context.
        LlamaSampler validation(resident->llamaModel, request, resident->activeOptions,
            session.get(), reasoningBudget);
        if(!validation.valid())
            return ErrorCode::InvalidRequest;
    }
    if(tokens.empty()||tokens.size()>static_cast<size_t>(std::numeric_limits<int>::max()))
        return ErrorCode::InvalidRequest;

    const std::shared_ptr<SlotEngine> &engine=resident->engine;
    // Never queue an engine task or read live context memory. Two attempts bound
    // contention with decoding/publication and host-cache admissions.
    const std::string_view preferredKey=request.prompt_cache_key?std::string_view(*request.prompt_cache_key):std::string_view();
    for(int attempt=0; attempt<2; ++attempt)
    {
        const std::shared_ptr<const detail::CacheObservation> observation=engine->cacheObservation();
        if(!observation)
            break;
        if(tokens.size()>static_cast<size_t>(observation->slotContext))
            return ErrorCode::InvalidRequest;
        const bool cachePrompt=request.cache_prompt.value_or(true);
        const SessionCache::Observation host=cachePrompt
            ?engine->observeSession(*observation, tokens, adapters, preferredKey):SessionCache::Observation();
        detail::estimateCacheObservation(*observation, tokens, adapters, cachePrompt, host, result, preferredKey);
        if(!cachePrompt)
            return ErrorCode::Success;
        const std::shared_ptr<const detail::CacheObservation> current=engine->cacheObservation();
        if(current==observation&&(observation->transitioning||observation->stopped
            ||engine->sessionObservationCurrent(host, adapters.size())))
            return ErrorCode::Success;
    }
    result.status=CacheLookupResult::Status::Indeterminate;
    result.reason="cache_changed";
    result.source=CacheLookupResult::Source::None;
    result.slotId.reset();
    result.estimatedReusableTokens.reset();
    result.remainingPromptTokens.reset();
    return ErrorCode::Success;
}
#endif
}

ErrorCode ArbiterAI::lookupCache(const CompletionRequest &request, CacheLookupResult &result,
    const std::string &variant)
{
    result=CacheLookupResult();
    result.model=request.model;
    result.requestedVariant=variant;
    if(!initialized||request.model.empty()||request.messages.empty()
        ||(request.prompt_cache_key&&request.prompt_cache_key->size()>256))
        return ErrorCode::InvalidRequest;

    ModelManager &manager=ModelManager::instance();
    for(int attempt=0; attempt<2; ++attempt)
    {
        result=CacheLookupResult();
        result.model=request.model;
        result.requestedVariant=variant;
        uint64_t revision=0;
        std::optional<ModelInfo> info;
        if(!manager.tryGetModelInfo(request.model, info, revision))
        {
            result.reason="configuration_transition";
            return ErrorCode::Success;
        }
        if(!info)
            return ErrorCode::UnknownModel;
        if(!variant.empty()&&std::none_of(info->variants.begin(), info->variants.end(),
            [&variant](const ModelVariant &candidate) { return candidate.quantization==variant; }))
            return ErrorCode::UnknownModel;
        if(!validCompletionOutputLimit(request, info->provider))
            return ErrorCode::InvalidRequest;
        nlohmann::json sampling;
        samplingFieldsToJson(sampling, request);
        std::vector<std::string> errors;
        if(!checkSamplingFields(sampling, errors))
            return ErrorCode::InvalidRequest;

        ErrorCode code=ErrorCode::Success;
        if(info->provider!="llama"||info->mode!="chat"||!textConversation(request))
        {
            result.status=CacheLookupResult::Status::Unsupported;
            result.reason=!textConversation(request)?"unsupported_modality":
                info->provider!="llama"?"unsupported_provider":"unsupported_mode";
        }
        else
        {
#ifdef ARBITERAI_ENABLE_LLAMA
            code=lookupResident(request, *info, result, variant);
#else
            result.status=CacheLookupResult::Status::Unsupported;
            result.reason="llama_unavailable";
#endif
        }
        if(manager.modelRevisionCurrent(revision))
            return code;
    }
    result=CacheLookupResult();
    result.model=request.model;
    result.requestedVariant=variant;
    result.reason="configuration_changed";
    return ErrorCode::Success;
}
} // namespace arbiterAI
