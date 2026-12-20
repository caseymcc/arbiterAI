#include "configTestSupport.h"
#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/cacheObservation.h"
#include "arbiterAI/modelManager.h"
#ifdef ARBITERAI_ENABLE_LLAMA
#include "arbiterAI/modelRuntime.h"
#endif

#include <gtest/gtest.h>

#include <future>

namespace
{
using namespace arbiterAI;
using Status=CacheLookupResult::Status;
using Source=CacheLookupResult::Source;

class CacheLookupApiTest: public ::testing::Test {
protected:
    void SetUp() override
    {
#ifdef ARBITERAI_ENABLE_LLAMA
        ModelRuntime::reset();
#endif
        ModelManager::reset();
        ai=std::make_unique<ArbiterAI>(false, test::configTestRoot()/"unused-responses", std::chrono::hours(1));
        ai->initialized=true;
        info.model="lookup-local";
        info.provider="llama";
        info.variants.resize(2);
        info.variants[0].quantization="q4";
        info.variants[1].quantization="q8";
        ModelManager::instance().addModel(info);
        request.model=info.model;
        request.messages={{"user", "inspect without loading"}};
    }
    std::unique_ptr<ArbiterAI> ai;
    ModelInfo info;
    CompletionRequest request;
};

TEST_F(CacheLookupApiTest, KnownUnloadedAndUnsupportedRequestsNeverLoadOrDispatch)
{
    CacheLookupResult result;
    result.promptTokens=999;
    result.estimatedReusableTokens=999;
    result.remainingPromptTokens=999;
    ASSERT_EQ(ai->lookupCache(request, result, "q8"), ErrorCode::Success);
#ifdef ARBITERAI_ENABLE_LLAMA
    EXPECT_EQ(result.status, Status::NotLoaded);
    EXPECT_EQ(result.estimatedReusableTokens, 0u);
    EXPECT_FALSE(ModelRuntime::instance().getModelState(info.model));
#else
    EXPECT_EQ(result.status, Status::Unsupported);
    EXPECT_FALSE(result.estimatedReusableTokens);
#endif
    EXPECT_EQ(result.model, info.model);
    EXPECT_EQ(result.requestedVariant, "q8");
    EXPECT_FALSE(result.promptTokens);
    EXPECT_FALSE(result.remainingPromptTokens);
    EXPECT_FALSE(result.incarnation);
    EXPECT_TRUE(ai->providers.empty());

    for(const std::string &provider:{"openai", "mock", "whisper", "llama"})
    {
        SCOPED_TRACE(provider);
        ModelInfo unsupported;
        unsupported.model="unsupported-"+provider;
        unsupported.provider=provider;
        if(provider=="llama")
            unsupported.mode="embedding";
        ModelManager::instance().addModel(unsupported);
        request.model=unsupported.model;
        ASSERT_EQ(ai->lookupCache(request, result), ErrorCode::Success);
        EXPECT_EQ(result.status, Status::Unsupported);
        EXPECT_FALSE(result.promptTokens);
        EXPECT_FALSE(result.estimatedReusableTokens);
        EXPECT_FALSE(result.remainingPromptTokens);
        EXPECT_TRUE(ai->providers.empty());
    }
    request.model=info.model;
    // Both recognized images and future modalities must stay observable.
    for(const std::string &type:{"image", "audio", "unknown"})
    {
        request.messages[0].parts={{type, "", {}, ""}};
        ASSERT_EQ(ai->lookupCache(request, result), ErrorCode::Success);
        EXPECT_EQ(result.status, Status::Unsupported);
        EXPECT_EQ(result.reason, "unsupported_modality");
        EXPECT_FALSE(result.estimatedReusableTokens);
    }
}

TEST_F(CacheLookupApiTest, IdentityAndMalformedInputUseNormalErrors)
{
    CacheLookupResult result;
    EXPECT_EQ(ai->lookupCache(request, result, "missing"), ErrorCode::UnknownModel);
    request.model="missing";
    EXPECT_EQ(ai->lookupCache(request, result), ErrorCode::UnknownModel);
    request.model=info.model+":q4";
    EXPECT_EQ(ai->lookupCache(request, result), ErrorCode::UnknownModel);
    request.model=info.model;
    request.max_tokens=-1;
    EXPECT_EQ(ai->lookupCache(request, result), ErrorCode::InvalidRequest);
    request.max_tokens=0;
    request.mirostat=3;
    EXPECT_EQ(ai->lookupCache(request, result), ErrorCode::InvalidRequest);
    request.mirostat.reset();
    request.messages.clear();
    EXPECT_EQ(ai->lookupCache(request, result), ErrorCode::InvalidRequest);
    request.messages={{"user", "valid"}};
    ai->initialized=false;
    EXPECT_EQ(ai->lookupCache(request, result), ErrorCode::InvalidRequest);
}

TEST_F(CacheLookupApiTest, ConfigurationCopiesHaveChangeRevisions)
{
    ModelManager &manager=ModelManager::instance();
    uint64_t firstRevision=0, currentRevision=0;
    std::optional<ModelInfo> first;
    ASSERT_TRUE(manager.tryGetModelInfo(info.model, first, firstRevision));
    ASSERT_TRUE(first);
    ASSERT_EQ(manager.modelRevision(), firstRevision);
    std::string error;
    ASSERT_TRUE(manager.updateModelFromJson({{"model", info.model}, {"provider", "llama"},
        {"api_format", "harmony"}}, error))<<error;
    const std::optional<ModelInfo> current=manager.getModelInfo(info.model, currentRevision);
    ASSERT_TRUE(current);
    EXPECT_GT(currentRevision, firstRevision);
    EXPECT_EQ(currentRevision, manager.modelRevision());
    EXPECT_FALSE(manager.modelRevisionCurrent(firstRevision));
    EXPECT_TRUE(manager.modelRevisionCurrent(currentRevision));
    EXPECT_EQ(first->apiFormat, "");
    EXPECT_EQ(current->apiFormat, "harmony");
    ASSERT_TRUE(manager.removeModel(info.model));
    EXPECT_GT(manager.modelRevision(), currentRevision);
}

#ifdef ARBITERAI_ENABLE_LLAMA
TEST_F(CacheLookupApiTest, ResidentReadContentionIsBoundedAndDoesNotMarkUsage)
{
    CacheLookupResult result;
    std::future<CacheLookupResult> probe;
    {
        ModelRuntime::ResidentRead read=ModelRuntime::instance().readResident(info.model);
        ASSERT_TRUE(read.acquired());
        EXPECT_EQ(read.get(), nullptr);
        std::promise<void> started;
        probe=std::async(std::launch::async, [&]()
        {
            started.set_value();
            CacheLookupResult observed;
            EXPECT_EQ(ai->lookupCache(request, observed), ErrorCode::Success);
            return observed;
        });
        started.get_future().wait();
        const std::future_status ready=probe.wait_for(std::chrono::seconds(2));
        EXPECT_EQ(ready, std::future_status::ready);
        if(ready==std::future_status::ready)
            result=probe.get();
    }
    if(probe.valid())
        result=probe.get();
    EXPECT_EQ(result.status, Status::Indeterminate);
    EXPECT_EQ(result.reason, "runtime_transition");
    EXPECT_FALSE(result.estimatedReusableTokens);
    EXPECT_FALSE(ModelRuntime::instance().getModelState(info.model));
    EXPECT_FALSE(ModelRuntime::instance().isInferenceActive(info.model));
}

TEST_F(CacheLookupApiTest, AdapterDefaultsAndExplicitOverridesShareGenerationResolution)
{
    std::vector<LoadedLora> loaded(2);
    loaded[0].scale=0.5f;
    loaded[1].scale=0.75f;
    loaded[0].adapter=reinterpret_cast<llama_adapter_lora *>(uintptr_t(71));
    loaded[1].adapter=reinterpret_cast<llama_adapter_lora *>(uintptr_t(72));
    std::vector<float> scales;
    std::string error;
    ASSERT_TRUE(requestLoraScales(loaded, request, scales, error));
    EXPECT_EQ(scales, (std::vector<float>{0.5f, 0.75f}));
    request.lora=std::vector<LoraRequest>{{1, 0.25}};
    ASSERT_TRUE(requestLoraScales(loaded, request, scales, error));
    EXPECT_EQ(scales, (std::vector<float>{0, 0.25f}));
    const LoraSet selected=loraSet(loaded, scales);
    EXPECT_EQ(selected.adapters, (std::vector<llama_adapter_lora *>{loaded[1].adapter}));
    EXPECT_EQ(selected.scales, (std::vector<float>{0.25f}));
    request.lora=std::vector<LoraRequest>{};
    ASSERT_TRUE(requestLoraScales(loaded, request, scales, error));
    EXPECT_EQ(scales, (std::vector<float>{0, 0}));
    EXPECT_TRUE(loraSet(loaded, scales).adapters.empty());
    request.lora=std::vector<LoraRequest>{{2, 1.0}};
    EXPECT_FALSE(requestLoraScales(loaded, request, scales, error));
}
#endif

detail::CacheObservation idleObservation()
{
    detail::CacheObservation observation;
    observation.incarnation="model-incarnation";
    observation.version=17;
    observation.capturedAt=std::chrono::system_clock::time_point(std::chrono::milliseconds(123456));
    observation.slotContext=1024;
    detail::CacheSlotObservation slot;
    slot.id=0;
    slot.record=std::make_shared<const std::vector<int32_t>>(std::vector<int32_t>{1, 2, 3, 4, 5});
    slot.promptCells=5;
    slot.posMax=4;
    slot.draftValid=true;
    slot.draftInSync=true;
    slot.lastUsed=std::chrono::steady_clock::time_point(std::chrono::seconds(1));
    observation.slots.push_back(slot);
    slot.id=1;
    slot.record=std::make_shared<const std::vector<int32_t>>();
    observation.slots.push_back(slot);
    return observation;
}

TEST(CacheLookupEstimateTest, SharedSelectionUsesAdaptersResumeStateAndHostCandidates)
{
    detail::CacheObservation observation=idleObservation();
    SessionCache::Observation host{9, 0, true, 0, 0};
    CacheLookupResult result;
    const auto estimate=[&](const std::vector<int32_t> &prompt, const std::vector<SessionCache::Adapter> &adapters={})
    {
        detail::estimateCacheObservation(observation, prompt, adapters, true, host, result);
    };
    estimate({1, 2, 3, 4, 5});
    ASSERT_EQ(result.status, Status::Estimated);
    EXPECT_EQ(result.estimatedReusableTokens, 4u);
    EXPECT_EQ(result.remainingPromptTokens, 1u);
    EXPECT_EQ(result.slotId, 0);
    EXPECT_EQ(result.source, Source::Resident);
    EXPECT_EQ(result.incarnation, "model-incarnation");
    EXPECT_EQ(result.snapshotVersion, 17u);
    EXPECT_EQ(result.hostRevision, 9u);
    EXPECT_EQ(result.capturedAtMs, 123456);
    observation.slots[0].posMax=-1;
    estimate({1, 2, 3, 4, 5});
    EXPECT_EQ(result.estimatedReusableTokens, 0u);
    observation.slots[0].posMax=4;
    estimate({1, 2, 9, 10}); // a larger prefix loses to the empty destination
    EXPECT_EQ(result.slotId, 1);
    EXPECT_EQ(result.estimatedReusableTokens, 0u);
    EXPECT_EQ(result.remainingPromptTokens, 4u);
    observation.slots[1].state=detail::CacheSlotObservation::State::Generating;
    estimate({8, 9});
    EXPECT_EQ(result.estimatedReusableTokens, 0u);
    EXPECT_EQ(result.source, Source::None);
    observation.slots[0].adapters={{71, 0.5f}};
    estimate({1, 2, 3, 4, 5});
    EXPECT_EQ(result.estimatedReusableTokens, 0u);
    estimate({1, 2, 3, 4, 5}, {{71, 0.5f}});
    EXPECT_EQ(result.estimatedReusableTokens, 4u);
    observation.resume={true, 0, true, true, true};
    observation.slots[0].posMin=4;
    observation.slots[0].checkpoints={{3, 0, 2}, {4, 0, 5}};
    estimate({1, 2, 3, 4, 5}, {{71, 0.5f}});
    EXPECT_EQ(result.estimatedReusableTokens, 3u); // checkpoint 4 fails posMax
    observation.slots[0].draftInSync=false;
    estimate({1, 2, 3, 4, 5}, {{71, 0.5f}});
    EXPECT_EQ(result.estimatedReusableTokens, 0u);
    observation.slots[1].state=detail::CacheSlotObservation::State::Idle;
    host.capBytes=1024;
    host.cells=4;
    estimate({1, 2, 3, 4, 5}, {{71, 0.5f}});
    EXPECT_EQ(result.source, Source::Host);
    EXPECT_EQ(result.slotId, 1);
    EXPECT_EQ(result.estimatedReusableTokens, 4u);
    EXPECT_EQ(result.remainingPromptTokens, 1u);
}

TEST(CacheLookupEstimateTest, BusyTransitionsAndHostPressureAreUnknownButDisabledCacheIsZero)
{
    detail::CacheObservation observation=idleObservation();
    SessionCache::Observation host{9, 1024, true, 7, 3};
    CacheLookupResult result;
    const auto estimate=[&](bool cache=true)
    {
        detail::estimateCacheObservation(observation, {1, 2, 3, 4, 5}, {}, cache, host, result);
    };
    for(detail::CacheSlotObservation &slot:observation.slots)
        slot.state=detail::CacheSlotObservation::State::Generating;
    estimate();
    EXPECT_EQ(result.status, Status::Indeterminate);
    EXPECT_EQ(result.reason, "all_slots_busy");
    EXPECT_FALSE(result.estimatedReusableTokens);
    EXPECT_FALSE(result.remainingPromptTokens);
    EXPECT_FALSE(result.slotId);
    observation.transitioning=true;
    estimate();
    EXPECT_EQ(result.reason, "engine_transition");
    estimate(false);
    EXPECT_EQ(result.status, Status::Estimated);
    EXPECT_EQ(result.reason, "cache_disabled");
    EXPECT_EQ(result.estimatedReusableTokens, 0u);
    EXPECT_EQ(result.remainingPromptTokens, 5u);
    EXPECT_FALSE(result.slotId);
    observation=idleObservation();
    host.workspaceAvailable=false;
    estimate();
    EXPECT_EQ(result.status, Status::Indeterminate);
    EXPECT_EQ(result.reason, "host_workspace_pressure");
    EXPECT_FALSE(result.estimatedReusableTokens);
}
}
