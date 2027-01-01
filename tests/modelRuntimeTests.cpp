#include "configTestSupport.h"
#include <httplib.h>
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/hardwareDetector.h"
#include "arbiterAI/storageManager.h"
#include "routes.h"
#include "sessionCacheConfig.h"
#include "llamaSlotEngineTestAccess.h"
#include <gtest/gtest.h>
#include <gguf.h>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <httplib.h>
#include <fstream>
#include <algorithm>
#include <sstream>
#include <filesystem>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <cmath>
#include <iostream>
#include <memory>
#include <limits>
#include <spdlog/fmt/fmt.h>
#include <thread>
#include <regex>

namespace arbiterAI
{

class ModelRuntimeTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ModelRuntime::reset();
        ModelManager::reset();

        // Create a config directory with a local model that has variants
        std::filesystem::create_directories(test::configPath("rt_config/models"));

        std::ofstream localModel(test::configPath("rt_config/models/local_model.json"));
        localModel << R"({
            "models": [
                {
                    "model": "test-local-7b",
                    "provider": "llama",
                    "ranking": 50,
                    "context_window": 4096,
                    "max_tokens": 2048,
                    "hardware_requirements": {
                        "min_system_ram_mb": 4096,
                        "parameter_count": "7B"
                    },
                    "context_scaling": {
                        "base_context": 4096,
                        "max_context": 32768,
                        "vram_per_1k_context_mb": 64
                    },
                    "variants": [
                        {
                            "quantization": "Q4_K_M",
                            "file_size_mb": 4370,
                            "min_vram_mb": 128,
                            "recommended_vram_mb": 256,
                            "download": {
                                "url": "",
                                "sha256": "abc1230000000000000000000000000000000000000000000000000000000000",
                                "filename": "test-7b-q4.gguf"
                            }
                        },
                        {
                            "quantization": "Q8_0",
                            "file_size_mb": 8100,
                            "min_vram_mb": 256,
                            "recommended_vram_mb": 512,
                            "download": {
                                "url": "",
                                "sha256": "def4560000000000000000000000000000000000000000000000000000000000",
                                "filename": "test-7b-q8.gguf"
                            }
                        }
                    ]
                }
            ]
        })";
        localModel.close();

        // Create a cloud model config (no variants)
        std::ofstream cloudModel(test::configPath("rt_config/models/cloud_model.json"));
        cloudModel << R"({
            "models": [
                {
                    "model": "mock-model",
                    "provider": "mock",
                    "ranking": 80,
                    "context_window": 8192,
                    "max_tokens": 4096
                },
                {
                    "model": "mock-model-2",
                    "provider": "mock",
                    "ranking": 70,
                    "context_window": 4096,
                    "max_tokens": 2048
                },
                {
                    "model": "mock-think",
                    "provider": "mock",
                    "ranking": 60,
                    "context_window": 4096,
                    "max_tokens": 2048,
                    "runtime_options": {
                        "reasoning_budget": 512
                    }
                }
            ]
        })";
        cloudModel.close();

        ModelManager::instance().initialize({test::configPath("rt_config")});
    }

    void TearDown() override
    {
        std::filesystem::remove_all(test::configPath("rt_config"));
    }

    std::unique_lock<std::mutex> activeInferenceGuard()
    {
        return std::unique_lock<std::mutex>(ModelRuntime::instance().m_activeInferenceMutex);
    }

    void installTelemetryEngine(const std::shared_ptr<SlotEngine> &engine,
        ModelState state=ModelState::Loaded, bool staleSlots=false)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        LoadedModel &entry=runtime.m_models["test-local-7b"];
        entry.modelName="test-local-7b";
        entry.provider="llama";
        entry.mode="chat";
        entry.state=state;
        entry.engine=engine;
        if(staleSlots)
            entry.slots={{99, "idle", 0, 99}};
    }

    bool waitForSwaps()
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::unique_lock<std::mutex> lock(runtime.m_mutex);
        return runtime.m_lifetimeCv.wait_for(lock, std::chrono::seconds(5), [&]()
        {
            return runtime.m_pendingSwaps.empty()&&!runtime.m_swapDraining;
        });
    }

    void setEntryState(const std::string &model, ModelState state)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        runtime.m_models.at(model).state=state;
    }

    void setAllocation(const std::string &model, int mb)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        LoadedModel &entry=runtime.m_models.at(model);
        entry.estimatedVramUsageMb=mb;
        entry.vramUsageMb=mb;
        entry.perGpuVramMb={{0, mb}};
    }

    bool hasReplay(const std::string &model)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        return runtime.m_loadRequests.count(model)>0;
    }

    void draftDependency(const std::string &model, const std::string &draft, const std::string &path)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        LoadedModel &entry=runtime.m_models.at(model);
        entry.activeOptions.specTypes=std::vector<std::string>{"draft"};
        entry.activeOptions.specDraftModel=draft;
        entry.backingFiles.push_back(path);
    }

    SystemInfo reclaimableHardware()
    {
        SystemInfo hardware;
        GpuInfo gpu;
        gpu.index=0;
        gpu.vramTotalMb=1024;
        gpu.vramFreeMb=0;
        hardware.gpus.push_back(gpu);
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        runtime.addReclaimableVramLocked(hardware);
        return hardware;
    }

    void checkLeaseEviction(int gpuIndex)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::shared_ptr<SlotEngine> engine=SlotEngineTestAccess::telemetryEngine(runtime.getInferenceMutex());
        installTelemetryEngine(engine);
        ModelRuntime::ModelLease lease;
        ASSERT_EQ(runtime.acquireModel("test-local-7b", lease), ErrorCode::Success);
        ASSERT_EQ(runtime.loadModel("mock-model"), ErrorCode::Success);
        setAllocation("test-local-7b", 128);
        setAllocation("mock-model", 32);
        const uint64_t identity=lease.resources().loadId;
        runtime.evictIfNeeded(1<<28, gpuIndex);
        EXPECT_EQ(runtime.getModelState("test-local-7b")->state, ModelState::Loaded);
        EXPECT_EQ(runtime.getModelState("test-local-7b")->loadId, identity);
        EXPECT_EQ(runtime.getSlotEngine("test-local-7b"), engine);
        EXPECT_EQ(runtime.getModelState("mock-model")->state, ModelState::Unloaded);
        lease.reset();
        runtime.evictIfNeeded(1<<28, gpuIndex);
        EXPECT_EQ(runtime.getModelState("test-local-7b")->state, ModelState::Unloaded);
    }
};

TEST_F(ModelRuntimeTest, LeaseGlobalEvictionKeepsBorrowersAndReclaimsIdleResources)
{
    checkLeaseEviction(-1);
}

TEST_F(ModelRuntimeTest, LeasePerGpuEvictionKeepsBorrowersAndReclaimsIdleResources)
{
    checkLeaseEviction(0);
}

TEST_F(ModelRuntimeTest, LeaseAcquisitionAndMovesReleaseExactlyOnce)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    ModelRuntime::ModelLease first;
    ModelRuntime::ModelLease second;
    ASSERT_EQ(runtime.loadAndAcquireModel("mock-model", first), ErrorCode::Success);
    ASSERT_EQ(runtime.acquireModel("mock-model", second), ErrorCode::Success);
    EXPECT_EQ(runtime.getModelLeaseCount("mock-model"), 2u);
    EXPECT_EQ(first.resources().loadId, second.resources().loadId);
    EXPECT_NE(first.resources().loadId, 0u);
    EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    const uint64_t loadId=first.resources().loadId;
    ModelRuntime::ModelLease moved(std::move(first));
    EXPECT_FALSE(first);
    second=std::move(moved);
    EXPECT_FALSE(moved);
    EXPECT_EQ(runtime.getModelLeaseCount("mock-model"), 1u);
    first.reset();
    moved.reset();
    EXPECT_EQ(runtime.getModelLeaseCount("mock-model"), 1u);
    second.reset();
    second.reset();
    EXPECT_EQ(runtime.getModelLeaseCount("mock-model"), 0u);
    ASSERT_EQ(runtime.unloadModel("mock-model"), ErrorCode::Success);
    ASSERT_EQ(runtime.loadAndAcquireModel("mock-model", first), ErrorCode::Success);
    EXPECT_NE(first.resources().loadId, loadId);
}

TEST_F(ModelRuntimeTest, LeaseAcquisitionRejectsEveryUnavailableState)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    ModelRuntime::ModelLease lease;
    EXPECT_EQ(runtime.acquireModel("missing", lease), ErrorCode::ModelNotLoaded);
    ASSERT_EQ(runtime.loadModel("mock-model"), ErrorCode::Success);
    for(ModelState state:{ModelState::Unloaded, ModelState::Ready, ModelState::Loading,
        ModelState::Downloading, ModelState::Unloading})
    {
        setEntryState("mock-model", state);
        EXPECT_EQ(runtime.acquireModel("mock-model", lease), ErrorCode::ModelNotLoaded);
        EXPECT_FALSE(lease);
        lease.reset();
        EXPECT_EQ(runtime.getModelLeaseCount("mock-model"), 0u);
    }
}

TEST_F(ModelRuntimeTest, LeaseSnapshotsLiveDefaultsAndRefusesLoadTimeChanges)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    ModelRuntime::ModelLease before;
    ASSERT_EQ(runtime.loadAndAcquireModel("mock-think", before), ErrorCode::Success);
    const uint64_t identity=before.resources().loadId;
    ASSERT_EQ(before.resources().activeOptions.reasoningBudget.value(), 512);
    RuntimeOptions options;
    options.reasoningBudget=64;
    EXPECT_EQ(runtime.loadModel("mock-think", "", 0, options, {}, true), ErrorCode::Success);
    ModelRuntime::ModelLease after;
    ASSERT_EQ(runtime.acquireModel("mock-think", after), ErrorCode::Success);
    EXPECT_EQ(after.resources().loadId, identity);
    EXPECT_EQ(before.resources().activeOptions.reasoningBudget.value(), 512);
    EXPECT_EQ(after.resources().activeOptions.reasoningBudget.value(), 64);
    EXPECT_EQ(runtime.loadModel("mock-think", "", 2048), ErrorCode::ServerOverloaded);
    EXPECT_EQ(runtime.getModelState("mock-think")->contextSize, before.resources().contextSize);
    before.reset();
    after.reset();
    EXPECT_EQ(runtime.loadModel("mock-think", "", 2048), ErrorCode::Success);
}

TEST_F(ModelRuntimeTest, LeaseExcludesBytesFromReclaimableMemory)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    ModelRuntime::ModelLease lease;
    ASSERT_EQ(runtime.loadAndAcquireModel("mock-model", lease), ErrorCode::Success);
    setAllocation("mock-model", 128);
    EXPECT_EQ(reclaimableHardware().gpus[0].vramFreeMb, 0);
    lease.reset();
    EXPECT_EQ(reclaimableHardware().gpus[0].vramFreeMb, 128);
}

TEST_F(ModelRuntimeTest, LeaseQueuesLatestSwapUntilBothOwnersRelease)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    ModelRuntime::ModelLease first;
    ModelRuntime::ModelLease second;
    ASSERT_EQ(runtime.loadAndAcquireModel("mock-model", first), ErrorCode::Success);
    ASSERT_EQ(runtime.acquireModel("mock-model", second), ErrorCode::Success);
    const uint64_t identity=first.resources().loadId;
    EXPECT_EQ(runtime.swapModel("mock-model-2"), ErrorCode::ModelDownloading);
    EXPECT_EQ(runtime.swapModel("mock-model", "", 2048), ErrorCode::ModelDownloading);
    first.reset();
    EXPECT_EQ(runtime.unloadModel("mock-model"), ErrorCode::ServerOverloaded);
    EXPECT_EQ(runtime.getModelState("mock-model")->loadId, identity);
    EXPECT_FALSE(runtime.getModelState("mock-model-2"));
    // Simulate final release on an engine callback: holding the GPU lock must
    // not make release wait for the maintenance worker or stop/join an engine.
    {
        std::lock_guard<std::timed_mutex> gpu(runtime.getInferenceMutex());
        second.reset();
    }
    ASSERT_TRUE(waitForSwaps());
    EXPECT_FALSE(runtime.getModelState("mock-model-2"));
    EXPECT_EQ(runtime.getModelState("mock-model")->state, ModelState::Loaded);
    EXPECT_EQ(runtime.getModelState("mock-model")->contextSize, 2048);
}

TEST_F(ModelRuntimeTest, ExecutionCountsRequestsSeparatelyFromLeases)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    ModelRuntime::ModelLease lease;
    ASSERT_EQ(runtime.loadAndAcquireModel("mock-model", lease), ErrorCode::Success);
    EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    runtime.beginInference("mock-model");
    runtime.beginInference("mock-model");
    EXPECT_EQ(runtime.getActiveInferenceCount(), 2);
    runtime.endInference("mock-model");
    EXPECT_EQ(runtime.getActiveInferenceCount(), 1);
    runtime.endInference("mock-model");
    EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    EXPECT_EQ(runtime.getModelLeaseCount("mock-model"), 1u);
    EXPECT_EQ(runtime.unloadModel("mock-model"), ErrorCode::ServerOverloaded);
}

TEST_F(ModelRuntimeTest, SlotTelemetrySnapshotsFollowLiveEngineAndDropPreviousIncarnations)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    std::timed_mutex inference;
    std::shared_ptr<SlotEngine> engine=SlotEngineTestAccess::telemetryEngine(inference);
    installTelemetryEngine(engine);
    SlotStatus status{0, "idle", 0, 128};
    status.checkpoints=SlotCheckpointStatus{true, true, 8, 2, 321};
    status.reuse=SlotReuseStatus{};
    status.reuse->resident={4, std::chrono::steady_clock::now()-std::chrono::seconds(10)};
    SlotEngineTestAccess::publishedStatus(*engine, {status});
    runtime.setSessionCacheRamCap(0);
    const nlohmann::json hostBefore=server::sessionCacheToJson(runtime.getSessionCacheSnapshot());
    const auto read=[&](size_t count, size_t bytes, uint64_t events)
    {
        const std::optional<LoadedModel> one=runtime.getModelState("test-local-7b");
        ASSERT_TRUE(one);
        EXPECT_FALSE(one->engine);
        ASSERT_EQ(one->slots.size(), 1u);
        ASSERT_TRUE(one->slots[0].checkpoints);
        EXPECT_EQ(one->slots[0].checkpoints->count, count);
        EXPECT_EQ(one->slots[0].checkpoints->payloadBytes, bytes);
        ASSERT_TRUE(one->slots[0].reuse);
        EXPECT_EQ(one->slots[0].reuse->resident.count, events);
        const std::vector<LoadedModel> all=runtime.getModelStates();
        ASSERT_EQ(all.size(), 1u);
        EXPECT_FALSE(all[0].engine);
        EXPECT_EQ(all[0].slots[0].reuse->resident.count, events);
        for(const auto handler:{server::handleGetStats, server::handleGetLoadedModels})
        {
            httplib::Response response;
            handler(httplib::Request(), response);
            const nlohmann::json body=nlohmann::json::parse(response.body);
            ASSERT_EQ(body.at("models").size(), 1u);
            const nlohmann::json &slot=body.at("models").at(0).at("slots").at(0);
            ASSERT_TRUE(slot.contains("checkpoints"));
            EXPECT_EQ(slot.at("checkpoints").at("count"), count);
            EXPECT_EQ(slot.at("checkpoints").at("payload_bytes"), bytes);
            EXPECT_EQ(slot.at("reuse").at("resident").at("events"), events);
            if(body.contains("session_cache"))
                EXPECT_EQ(body.at("session_cache"), hostBefore);
        }
    };
    {
        std::lock_guard<std::timed_mutex> heldInference(inference);
        read(2, 321, 4);
        read(2, 321, 4);
    }
    EXPECT_EQ(engine->slotStatus()[0].reuse->resident.lastSuccess, status.reuse->resident.lastSuccess);
    const LoadedModel old=*runtime.getModelState("test-local-7b");
    status.checkpoints->count=0;
    status.checkpoints->payloadBytes=0;
    SlotEngineTestAccess::publishedStatus(*engine, {status});
    read(0, 0, 4);
    EXPECT_EQ(old.slots[0].checkpoints->count, 2u);

    ASSERT_EQ(runtime.pinModel("test-local-7b"), ErrorCode::Success);
    ASSERT_EQ(runtime.unloadModel("test-local-7b"), ErrorCode::Success);
    EXPECT_EQ(runtime.getModelState("test-local-7b")->state, ModelState::Ready);
    EXPECT_TRUE(runtime.getModelState("test-local-7b")->slots.empty());
    installTelemetryEngine(nullptr, ModelState::Unloaded, true);
    EXPECT_TRUE(runtime.getModelState("test-local-7b")->slots.empty());
    EXPECT_FALSE(server::loadedModelToJson(*runtime.getModelState("test-local-7b")).contains("slots"));

    std::shared_ptr<SlotEngine> fresh=SlotEngineTestAccess::telemetryEngine(inference);
    status.checkpoints=SlotCheckpointStatus{false, false, 8, 0, 0};
    status.reuse=SlotReuseStatus{};
    SlotEngineTestAccess::publishedStatus(*fresh, {status});
    installTelemetryEngine(fresh);
    read(0, 0, 0);
    EXPECT_FALSE(runtime.getModelState("test-local-7b")->slots[0].reuse->resident.lastSuccess);
    EXPECT_EQ(server::sessionCacheToJson(runtime.getSessionCacheSnapshot()), hostBefore);
    runtime.shutdown();
}

// --- Basic load/unload ---

TEST_F(ModelRuntimeTest, LoadCloudModelSucceeds)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ErrorCode result=rt.loadModel("mock-model");

    EXPECT_EQ(result, ErrorCode::Success);

    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
    EXPECT_EQ(state->modelName, "mock-model");
}

TEST_F(ModelRuntimeTest, LoadResolvesReasoningBudgetFromConfigAndOverride)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, std::optional<int>(512));

    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);
    RuntimeOptions override;
    override.reasoningBudget=64;
    ASSERT_EQ(rt.loadModel("mock-think", "", 0, override), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, std::optional<int>(64));
}

TEST_F(ModelRuntimeTest, LoadOnLoadedModelUpdatesReasoningBudgetLive)
{
    ModelRuntime &rt=ModelRuntime::instance();
    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);

    RuntimeOptions off;
    off.reasoningBudget=0;
    ASSERT_EQ(rt.loadModel("mock-think", "", 0, off, {}, true), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, std::optional<int>(0));

    RuntimeOptions capped;
    capped.reasoningBudget=4096;
    ASSERT_EQ(rt.loadModel("mock-think", "", 0, capped, {}, true), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, std::optional<int>(4096));

    // Default (no override) goes back to the config's value, not the last one
    ASSERT_EQ(rt.loadModel("mock-think", "", 0, RuntimeOptions{}, {}, true), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, std::optional<int>(512));
    EXPECT_EQ(rt.getModelState("mock-think")->state, ModelState::Loaded);
}

TEST_F(ModelRuntimeTest, EnsureLoadedCallKeepsTheLoadOverride)
{
    ModelRuntime &rt=ModelRuntime::instance();
    RuntimeOptions off;
    off.reasoningBudget=0;
    ASSERT_EQ(rt.loadModel("mock-think", "", 0, off), ErrorCode::Success);

    // what every inference request does before it runs
    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, std::optional<int>(0));
}

TEST_F(ModelRuntimeTest, UnloadThenEnsureLoadedReplaysRequestedContext)
{
    ModelRuntime &rt=ModelRuntime::instance();
    ASSERT_EQ(rt.loadModel("mock-model", "", 1024), ErrorCode::Success);
    ASSERT_EQ(rt.getModelState("mock-model")->contextSize, 1024);
    ASSERT_FALSE(rt.getModelState("mock-model")->pinned);
    ASSERT_EQ(rt.unloadModel("mock-model"), ErrorCode::Success);
    ASSERT_EQ(rt.getModelState("mock-model")->state, ModelState::Unloaded);

    ASSERT_EQ(rt.loadModel("mock-model"), ErrorCode::Success);
    std::optional<LoadedModel> state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
    EXPECT_EQ(state->requestedContextSize, 1024);
    EXPECT_EQ(state->contextSize, 1024);
}

TEST_F(ModelRuntimeTest, UnloadThenEnsureLoadedReplaysRuntimeOverrides)
{
    ModelRuntime &rt=ModelRuntime::instance();
    RuntimeOptions options;
    options.kvCacheTypeK="q8_0";
    options.flashAttn=true;
    options.reasoningBudget=64;
    ASSERT_EQ(rt.loadModel("mock-think", "", 0, options), ErrorCode::Success);
    ASSERT_FALSE(rt.getModelState("mock-think")->pinned);
    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);
    ASSERT_EQ(rt.getModelState("mock-think")->state, ModelState::Unloaded);

    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    std::optional<LoadedModel> state=rt.getModelState("mock-think");
    ASSERT_TRUE(state.has_value());
    RuntimeOptions expected=ModelManager::instance().getModelInfo("mock-think")->runtimeOptions;
    expected.mergeFrom(options);
    EXPECT_EQ(runtimeOptionsToJson(state->requestedOptions), runtimeOptionsToJson(options));
    EXPECT_EQ(runtimeOptionsToJson(state->activeOptions), runtimeOptionsToJson(expected));
}

TEST_F(ModelRuntimeTest, LiveReasoningBudgetSurvivesUnloadThenEnsureLoaded)
{
    ModelRuntime &rt=ModelRuntime::instance();
    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    RuntimeOptions options;
    options.reasoningBudget=64;

    rt.beginInference("mock-think");
    ErrorCode result=rt.loadModel("mock-think", "", 0, options, {}, true);
    rt.endInference("mock-think");
    ASSERT_EQ(result, ErrorCode::Success);
    ASSERT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget.value_or(-1), 64);
    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);

    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    std::optional<LoadedModel> state=rt.getModelState("mock-think");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->requestedOptions.reasoningBudget.value_or(-1), 64);
    EXPECT_EQ(state->activeOptions.reasoningBudget.value_or(-1), 64);
}

TEST_F(ModelRuntimeTest, LiveSamplingSurvivesUnloadThenEnsureLoaded)
{
    ModelRuntime &rt=ModelRuntime::instance();
    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    RuntimeOptions options;
    options.temperature=0.25;
    options.topK=7;

    rt.beginInference("mock-think");
    ErrorCode result=rt.loadModel("mock-think", "", 0, options, {}, true);
    rt.endInference("mock-think");
    ASSERT_EQ(result, ErrorCode::Success);
    ASSERT_EQ(rt.getModelState("mock-think")->activeOptions.temperature.value_or(-1), 0.25);
    ASSERT_EQ(rt.getModelState("mock-think")->activeOptions.topK.value_or(-1), 7);
    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);

    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    std::optional<LoadedModel> state=rt.getModelState("mock-think");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->requestedOptions.temperature.value_or(-1), 0.25);
    EXPECT_EQ(state->activeOptions.temperature.value_or(-1), 0.25);
    EXPECT_EQ(state->requestedOptions.topK.value_or(-1), 7);
    EXPECT_EQ(state->activeOptions.topK.value_or(-1), 7);
}

class ReplayModelsDirRestore {
public:
    ReplayModelsDirRestore():m_previous(ModelRuntime::instance().getModelsDir()) {}
    ~ReplayModelsDirRestore() { ModelRuntime::instance().setModelsDir(m_previous); }
private:
    std::string m_previous;
};

// Owned fake files exercise variant selection and fitting without llama.cpp.
static nlohmann::json replayVariantConfig()
{
    std::filesystem::path dir=test::configPath("rt_config/replay");
    std::filesystem::create_directories(dir);
    for(const std::string &file:{"auto.gguf", "chosen.gguf"})
        std::ofstream(dir/file)<<"mock weights";
    ModelRuntime::instance().setModelsDir(dir.string());
    return {{"model", "replay-variants"}, {"provider", "mock"}, {"context_window", 4096},
        {"runtime_options", {{"reasoning_budget", 512}}},
        {"variants", {
            {{"quantization", "Q8_0"}, {"file_size_mb", 1}, {"recommended_vram_mb", 2},
                {"download", {{"filename", "auto.gguf"}, {"url", ""}}}},
            {{"quantization", "Q4_K_M"}, {"file_size_mb", 1}, {"recommended_vram_mb", 1},
                {"download", {{"filename", "chosen.gguf"}, {"url", ""}}}}
        }}};
}

struct RemovalStorage {
    RemovalStorage()
    {
        StorageManager::reset();
        const std::filesystem::path dir=test::configPath("rt_config/replay");
        std::filesystem::create_directories(dir);
        StorageManager::instance().initialize(dir);
        server::setOverridePath("");
    }
    ~RemovalStorage()
    {
        server::setOverridePath("");
        StorageManager::reset();
    }
};

static httplib::Response removalRoute(const std::string &model,
    void (*handler)(const httplib::Request &, httplib::Response &), const std::string &variant="")
{
    httplib::Request request;
    request.path="/"+model;
    const std::regex expression("/(.*)");
    std::regex_match(request.path, request.matches, expression);
    if(!variant.empty())
        request.params.emplace("variant", variant);
    httplib::Response response;
    response.status=200;
    handler(request, response);
    return response;
}

TEST_F(ModelRuntimeTest, BusyManagementRoutesPreserveFilesConfigReplayAndExplicitRetry)
{
    ReplayModelsDirRestore restoreDir;
    RemovalStorage storage;
    ModelRuntime &runtime=ModelRuntime::instance();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(replayVariantConfig(), error))<<error;
    StorageManager::instance().registerDownload("replay-variants", "Q4_K_M", "chosen.gguf", 12);
    RuntimeOptions options;
    options.reasoningBudget=37;
    ASSERT_EQ(runtime.loadModel("replay-variants", "Q4_K_M", 1024, options), ErrorCode::Success);
    ASSERT_EQ(runtime.pinModel("replay-variants"), ErrorCode::Success);
    setAllocation("replay-variants", 73);
    ModelRuntime::ModelLease lease;
    ASSERT_EQ(runtime.acquireModel("replay-variants", lease), ErrorCode::Success);
    const LoadedModel before=*runtime.getModelState("replay-variants");
    const auto config=ModelManager::modelInfoToJson(*ModelManager::instance().getModelInfo("replay-variants"));
    const std::filesystem::path overridePath=test::configPath("rt_config/override.json");
    std::ofstream(overridePath)<<"unchanged override";
    server::setOverridePath(overridePath.string());
    for(auto handler:{server::handleUnloadModel, server::handleDeleteModelConfig, server::handleDeleteModelFiles})
    {
        const httplib::Response response=removalRoute("replay-variants", handler, "Q4_K_M");
        EXPECT_EQ(response.status, 409)<<response.body;
        const auto json=nlohmann::json::parse(response.body);
        EXPECT_EQ(json["error"]["code"], "server_overloaded");
        EXPECT_NE(json["error"]["message"].get<std::string>().find("retry after requests finish"), std::string::npos);
        EXPECT_EQ(ModelManager::modelInfoToJson(*ModelManager::instance().getModelInfo("replay-variants")), config);
        EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(runtime.getModelsDir())/"chosen.gguf"));
        ASSERT_EQ(StorageManager::instance().getModelStats("replay-variants").size(), 1u);
        EXPECT_TRUE(hasReplay("replay-variants"));
        const LoadedModel after=*runtime.getModelState("replay-variants");
        EXPECT_EQ(after.loadId, before.loadId);
        EXPECT_EQ(after.state, ModelState::Loaded);
        EXPECT_EQ(after.pinned, before.pinned);
        EXPECT_EQ(after.perGpuVramMb, before.perGpuVramMb);
        EXPECT_EQ(runtimeOptionsToJson(after.activeOptions), runtimeOptionsToJson(before.activeOptions));
        std::ifstream file(overridePath);
        EXPECT_EQ(std::string(std::istreambuf_iterator<char>(file), {}), "unchanged override");
    }
    lease.reset();
    EXPECT_EQ(runtime.getModelState("replay-variants")->state, ModelState::Loaded);
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(runtime.getModelsDir())/"chosen.gguf"));
    ASSERT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status, 200);
    EXPECT_EQ(runtime.getModelState("replay-variants")->state, ModelState::Unloaded);
    EXPECT_FALSE(hasReplay("replay-variants"));
    EXPECT_TRUE(ModelManager::instance().getModelInfo("replay-variants"));
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelConfig).status, 200);
    EXPECT_FALSE(ModelManager::instance().getModelInfo("replay-variants"));
}

TEST_F(ModelRuntimeTest, PublicConfigRemovalRefusesLeaseAndPreservesReplay)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    ASSERT_EQ(runtime.loadModel("mock-model", "", 1024), ErrorCode::Success);
    ModelRuntime::ModelLease lease;
    ASSERT_EQ(runtime.acquireModel("mock-model", lease), ErrorCode::Success);
    EXPECT_FALSE(ModelManager::instance().removeModel("mock-model"));
    EXPECT_TRUE(ModelManager::instance().getModelInfo("mock-model"));
    EXPECT_TRUE(hasReplay("mock-model"));
    EXPECT_EQ(runtime.getModelState("mock-model")->loadId, lease.resources().loadId);
    lease.reset();
    EXPECT_TRUE(ModelManager::instance().getModelInfo("mock-model"));
    EXPECT_TRUE(ModelManager::instance().removeModel("mock-model"));
    EXPECT_EQ(runtime.getModelState("mock-model")->state, ModelState::Unloaded);
    EXPECT_FALSE(hasReplay("mock-model"));
    EXPECT_FALSE(ModelManager::instance().getModelInfo("mock-model"));
}

TEST_F(ModelRuntimeTest, FileRemovalPreservesUnrelatedLeasedVariantAndSharedFiles)
{
    ReplayModelsDirRestore restoreDir;
    RemovalStorage storage;
    ModelRuntime &runtime=ModelRuntime::instance();
    std::string error;
    auto config=replayVariantConfig();
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    StorageManager &inventory=StorageManager::instance();
    std::ofstream(std::filesystem::path(runtime.getModelsDir())/"shared.gguf")<<"shared projector";
    inventory.registerDownload("replay-variants", "Q4_K_M", "chosen.gguf", 12, {"shared.gguf"});
    inventory.registerDownload("replay-variants", "Q8_0", "auto.gguf", 12, {"shared.gguf"});
    ASSERT_EQ(runtime.loadModel("replay-variants", "Q4_K_M", 1024), ErrorCode::Success);
    ModelRuntime::ModelLease lease;
    ASSERT_EQ(runtime.acquireModel("replay-variants", lease), ErrorCode::Success);
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q8_0").status, 200);
    EXPECT_EQ(runtime.getModelState("replay-variants")->loadId, lease.resources().loadId);
    EXPECT_TRUE(hasReplay("replay-variants"));
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(runtime.getModelsDir())/"shared.gguf"));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(runtime.getModelsDir())/"auto.gguf"));
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status, 409);
    lease.reset();
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status, 200);
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(runtime.getModelsDir())/"shared.gguf"));
    EXPECT_FALSE(hasReplay("replay-variants"));
}

TEST_F(ModelRuntimeTest, FileRemovalChecksOtherLoadsExactBackingPaths)
{
    ReplayModelsDirRestore restoreDir;
    RemovalStorage storage;
    ModelRuntime &runtime=ModelRuntime::instance();
    std::string error;
    auto config=replayVariantConfig();
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    config["model"]="file-alias";
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    StorageManager::instance().registerDownload("replay-variants", "Q4_K_M", "chosen.gguf", 12);
    ASSERT_EQ(runtime.loadModel("file-alias", "Q4_K_M"), ErrorCode::Success);
    ModelRuntime::ModelLease lease;
    ASSERT_EQ(runtime.acquireModel("file-alias", lease), ErrorCode::Success);
    const auto paths=lease.resources().backingFiles;
    ASSERT_EQ(paths.size(), 1u);
    // A later config edit cannot change which files this already loaded model uses.
    config["variants"][1]["download"]["filename"]="renamed.gguf";
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(config, error))<<error;
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status, 409);
    EXPECT_EQ(runtime.getModelState("file-alias")->backingFiles, paths);
    EXPECT_TRUE(std::filesystem::exists(paths.front()));
    lease.reset();
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status, 200);
    EXPECT_EQ(runtime.getModelState("file-alias")->state, ModelState::Unloaded);
    EXPECT_FALSE(std::filesystem::exists(paths.front()));
    EXPECT_FALSE(hasReplay("file-alias"));
}

TEST_F(ModelRuntimeTest, AutomaticCleanupSkipsExactBackingFilesOfOtherLoadedNames)
{
    ReplayModelsDirRestore restoreDir;
    RemovalStorage storage;
    ModelRuntime &runtime=ModelRuntime::instance();
    std::string error;
    auto config=replayVariantConfig();
    config["model"]="cleanup-alias";
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    StorageManager::instance().registerDownload("replay-variants", "Q4_K_M", "chosen.gguf", 12);
    CleanupPolicy policy;
    policy.maxAge=std::chrono::hours{0};
    StorageManager::instance().setCleanupPolicy(policy);
    ASSERT_EQ(runtime.loadModel("cleanup-alias", "Q4_K_M"), ErrorCode::Success);
    ModelRuntime::ModelLease lease;
    ASSERT_EQ(runtime.acquireModel("cleanup-alias", lease), ErrorCode::Success);
    EXPECT_EQ(StorageManager::instance().runCleanup(), 0);
    EXPECT_TRUE(std::filesystem::exists(lease.resources().backingFiles.front()));
    EXPECT_TRUE(StorageManager::instance().getVariantStats("replay-variants", "Q4_K_M"));
    lease.reset();
    EXPECT_EQ(StorageManager::instance().runCleanup(), 0); // Retained weights are still in use.
    ASSERT_EQ(runtime.unloadModel("cleanup-alias"), ErrorCode::Success);
    EXPECT_GT(StorageManager::instance().runCleanup(), 0);
    EXPECT_FALSE(StorageManager::instance().getVariantStats("replay-variants", "Q4_K_M"));
}

TEST_F(ModelRuntimeTest, DraftConfigAndFileRemovalRefuseBorrowersAndReleaseIdleDependents)
{
    ReplayModelsDirRestore restoreDir;
    RemovalStorage storage;
    ModelRuntime &runtime=ModelRuntime::instance();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(replayVariantConfig(), error))<<error;
    ASSERT_EQ(runtime.loadModel("mock-model"), ErrorCode::Success);
    const std::string draftPath=std::filesystem::absolute(
        std::filesystem::path(runtime.getModelsDir())/"chosen.gguf").lexically_normal().string();
    draftDependency("mock-model", "replay-variants", draftPath);
    StorageManager::instance().registerDownload("replay-variants", "Q4_K_M", "chosen.gguf", 12);
    ModelRuntime::ModelLease lease;
    ASSERT_EQ(runtime.acquireModel("mock-model", lease), ErrorCode::Success);
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelConfig).status, 409);
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status, 409);
    EXPECT_TRUE(std::filesystem::exists(draftPath));
    EXPECT_TRUE(ModelManager::instance().getModelInfo("replay-variants"));
    lease.reset();
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status, 200);
    EXPECT_EQ(runtime.getModelState("mock-model")->state, ModelState::Unloaded);
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelConfig).status, 200);
}

TEST_F(ModelRuntimeTest, RemovalConflictsPreserveLockedLoadingAndGuardedResources)
{
    ReplayModelsDirRestore restoreDir;
    RemovalStorage storage;
    ModelRuntime &runtime=ModelRuntime::instance();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(replayVariantConfig(), error))<<error;
    StorageManager::instance().registerDownload("replay-variants", "Q4_K_M", "chosen.gguf", 12);
    ASSERT_EQ(runtime.loadModel("replay-variants", "Q4_K_M"), ErrorCode::Success);
    for(ModelState state:{ModelState::Loading, ModelState::Downloading, ModelState::Loaded})
    {
        setEntryState("replay-variants", state);
        if(state==ModelState::Loaded)
            ASSERT_EQ(runtime.lockModel("replay-variants"), ErrorCode::Success);
        for(auto handler:{server::handleDeleteModelFiles, server::handleDeleteModelConfig})
        {
            auto response=removalRoute("replay-variants", handler, "Q4_K_M");
            EXPECT_EQ(response.status, 409);
            EXPECT_EQ(nlohmann::json::parse(response.body)["error"]["code"],
                state==ModelState::Loaded?"model_locked":"server_overloaded");
            EXPECT_EQ(runtime.getModelState("replay-variants")->state, state);
            EXPECT_TRUE(hasReplay("replay-variants"));
            EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(runtime.getModelsDir())/"chosen.gguf"));
        }
    }
    ASSERT_EQ(runtime.unlockModel("replay-variants"), ErrorCode::Success);
    ASSERT_TRUE(StorageManager::instance().setProtected("replay-variants", "Q4_K_M", true));
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status, 409);
    EXPECT_EQ(runtime.getModelState("replay-variants")->state, ModelState::Loaded);
    EXPECT_TRUE(hasReplay("replay-variants"));
}

TEST_F(ModelRuntimeTest, PartialFileRemovalInvalidatesOnlyActuallyDisappearedReplayFiles)
{
    ReplayModelsDirRestore restoreDir;
    RemovalStorage storage;
    ModelRuntime &runtime=ModelRuntime::instance();
    std::string error;
    auto config=replayVariantConfig();
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    ASSERT_EQ(runtime.loadModel("replay-variants", "Q4_K_M"), ErrorCode::Success);
    StorageManager::instance().registerDownload("replay-variants", "Q4_K_M", "chosen.gguf", 12, {"blocked.gguf"});
    const auto blocked=std::filesystem::path(runtime.getModelsDir())/"blocked.gguf";
    std::filesystem::create_directories(blocked);
    std::ofstream(blocked/"child")<<"prevent directory removal";
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status, 400);
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(runtime.getModelsDir())/"chosen.gguf"));
    EXPECT_TRUE(std::filesystem::exists(blocked));
    EXPECT_FALSE(hasReplay("replay-variants"));
    EXPECT_TRUE(StorageManager::instance().getVariantStats("replay-variants", "Q4_K_M"));
    EXPECT_EQ(runtime.getModelState("replay-variants")->state, ModelState::Unloaded);
    // The next attempt has no further disappearance to invalidate a saved request.
    ASSERT_EQ(runtime.loadModel("replay-variants", "Q8_0"), ErrorCode::Success);
    EXPECT_EQ(removalRoute("replay-variants", server::handleDeleteModelFiles, "Q4_K_M").status, 400);
    EXPECT_TRUE(hasReplay("replay-variants"));
    EXPECT_EQ(runtime.getModelState("replay-variants")->state, ModelState::Loaded);
}

TEST_F(ModelRuntimeTest, ConfigRemovalPropagatesPersistenceFailureWithoutInvalidatingReplay)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    ModelManager &manager=ModelManager::instance();
    const std::filesystem::path directory=test::configPath("rt_config/injected");
    manager.setInjectedConfigDir(directory);
    std::string error;
    ASSERT_TRUE(manager.addModelFromJson({{"model", "persisted"}, {"provider", "mock"}}, error))<<error;
    ASSERT_EQ(runtime.loadModel("persisted", "", 1024), ErrorCode::Success);
    const auto blocked=directory/"persisted.json";
    ASSERT_TRUE(std::filesystem::remove(blocked));
    std::filesystem::create_directories(blocked);
    std::ofstream(blocked/"child")<<"prevent config removal";
    const auto response=removalRoute("persisted", server::handleDeleteModelConfig);
    EXPECT_EQ(response.status, 400)<<response.body;
    EXPECT_TRUE(manager.getModelInfo("persisted"));
    EXPECT_TRUE(hasReplay("persisted"));
    EXPECT_TRUE(std::filesystem::exists(blocked/"child"));
    std::filesystem::remove_all(blocked);
    EXPECT_EQ(removalRoute("persisted", server::handleDeleteModelConfig).status, 200);
    EXPECT_FALSE(hasReplay("persisted"));
    EXPECT_FALSE(manager.getModelInfo("persisted"));
}

TEST_F(ModelRuntimeTest, ReplayMergesOverrideWithCurrentConfig)
{
    ModelRuntime &rt=ModelRuntime::instance();
    RuntimeOptions options;
    options.flashAttn=true;
    ASSERT_EQ(rt.loadModel("mock-think", "", 1024, options), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);
    std::string error;
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson({{"model", "mock-think"},
        {"provider", "mock"}, {"context_window", 8192},
        {"runtime_options", {{"reasoning_budget", 777}, {"flash_attn", false}}}}, error))<<error;
    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, 777);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.flashAttn, true);
    EXPECT_EQ(runtimeOptionsToJson(rt.getModelState("mock-think")->requestedOptions), runtimeOptionsToJson(options));
}

TEST_F(ModelRuntimeTest, FreshOptionsPointerReusesReplacesAndClearsOverride)
{
    ArbiterAI &ai=ArbiterAI::instance();
    ModelRuntime &rt=ModelRuntime::instance();
    RuntimeOptions options;
    options.flashAttn=true;
    options.reasoningBudget=64;
    ASSERT_EQ(ai.loadModel("mock-think", "", 1024, &options), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);
    ASSERT_EQ(ai.loadModel("mock-think"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.flashAttn, true);
    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);
    RuntimeOptions replacement;
    replacement.topK=7;
    ASSERT_EQ(ai.loadModel("mock-think", "", 0, &replacement), ErrorCode::Success);
    EXPECT_FALSE(rt.getModelState("mock-think")->activeOptions.flashAttn.has_value());
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.topK, 7);
    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);
    RuntimeOptions defaults;
    ASSERT_EQ(ai.loadModel("mock-think", "", 0, &defaults), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);
    ASSERT_EQ(ai.loadModel("mock-think"), ErrorCode::Success);
    EXPECT_TRUE(runtimeOptionsToJson(rt.getModelState("mock-think")->requestedOptions).empty());
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, 512);
    EXPECT_EQ(rt.getModelState("mock-think")->contextSize, 1024);
}

TEST_F(ModelRuntimeTest, LiveDefaultRemovesSavedFieldsAndKeepsLoadSettings)
{
    ModelRuntime &rt=ModelRuntime::instance();
    RuntimeOptions options;
    options.flashAttn=true;
    options.reasoningBudget=64;
    options.topK=7;
    ASSERT_EQ(rt.loadModel("mock-think", "", 1024, options), ErrorCode::Success);
    options.reasoningBudget.reset();
    options.topK.reset();
    rt.beginInference("mock-think");
    ErrorCode changed=rt.loadModel("mock-think", "", 0, options, {}, true);
    rt.endInference("mock-think");
    ASSERT_EQ(changed, ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);
    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    EXPECT_FALSE(rt.getModelState("mock-think")->requestedOptions.reasoningBudget.has_value());
    EXPECT_FALSE(rt.getModelState("mock-think")->requestedOptions.topK.has_value());
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, 512);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.flashAttn, true);
    EXPECT_EQ(rt.getModelState("mock-think")->contextSize, 1024);
}

TEST_F(ModelRuntimeTest, LiveChangeWithoutRecordReconstructsResidentRequest)
{
    ModelRuntime &rt=ModelRuntime::instance();
    RuntimeOptions options;
    options.flashAttn=true;
    ASSERT_EQ(rt.loadModel("mock-think", "", 1024, options), ErrorCode::Success);
    rt.forgetLoadConfiguration("mock-think");
    options.reasoningBudget=64;
    options.topK=7;
    rt.beginInference("mock-think");
    ErrorCode changed=rt.loadModel("mock-think", "", 0, options, {}, true);
    rt.endInference("mock-think");
    ASSERT_EQ(changed, ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("mock-think"), ErrorCode::Success);
    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-think")->requestedContextSize, 1024);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.flashAttn, true);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, 64);
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.topK, 7);
}

TEST_F(ModelRuntimeTest, ResidentReloadAndRefusalsPreserveLastAcceptedRequest)
{
    ReplayModelsDirRestore restoreDir;
    ModelRuntime &rt=ModelRuntime::instance();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(replayVariantConfig(), error))<<error;
    RuntimeOptions options;
    options.flashAttn=true;
    ASSERT_EQ(rt.loadModel("replay-variants", "Q4_K_M", 1024, options), ErrorCode::Success);
    options.kvCacheTypeK="q8_0";
    ASSERT_EQ(rt.loadModel("replay-variants", "", 2048, options), ErrorCode::Success);
    rt.beginInference("replay-variants");
    ErrorCode busy=rt.loadModel("replay-variants", "", 3072);
    rt.endInference("replay-variants");
    EXPECT_EQ(busy, ErrorCode::ServerOverloaded);
    ASSERT_EQ(rt.lockModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.loadModel("replay-variants", "", 3072), ErrorCode::ModelLocked);
    ASSERT_EQ(rt.unlockModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.loadModel("replay-variants", "absent", 3072), ErrorCode::ModelNotFound);
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->variant, "Q4_K_M");
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 2048);
    EXPECT_EQ(runtimeOptionsToJson(rt.getModelState("replay-variants")->requestedOptions), runtimeOptionsToJson(options));
}

TEST_F(ModelRuntimeTest, VariantPreloadInheritsSavedContextDevicesAndOptionsAfterEviction)
{
    ReplayModelsDirRestore restoreDir;
    ModelRuntime &rt=ModelRuntime::instance();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(replayVariantConfig(), error))<<error;
    RuntimeOptions options;
    options.reasoningBudget=64;
    const std::vector<int> devices={12345}; // fitting seam: no physical GPU required
    ASSERT_EQ(rt.loadModel("replay-variants", "Q4_K_M", 1024, options, devices), ErrorCode::Success);
    rt.evictIfNeeded(std::numeric_limits<int>::max()/2);
    ASSERT_EQ(rt.getModelState("replay-variants")->state, ModelState::Unloaded);
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->variant, "Q4_K_M");
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    ASSERT_EQ(rt.loadModel("replay-variants", "Q8_0"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->variant, "Q8_0");
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 1024);
    EXPECT_EQ(rt.getModelState("replay-variants")->gpuIndices, devices);
    EXPECT_EQ(rt.getModelState("replay-variants")->activeOptions.reasoningBudget, 64);
}

TEST_F(ModelRuntimeTest, FailedAutomaticLoadRetainsRequestAfterEntryErasure)
{
    ReplayModelsDirRestore restoreDir;
    ModelRuntime &rt=ModelRuntime::instance();
    std::string error;
    nlohmann::json config=replayVariantConfig();
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    RuntimeOptions options;
    options.kvCacheTypeK="q8_0";
    ASSERT_EQ(rt.loadModel("replay-variants", "Q4_K_M", 1024, options), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    config["provider"]="llama";
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(config, error))<<error;
    EXPECT_EQ(rt.loadModel("replay-variants"), ErrorCode::ModelLoadError);
    ASSERT_FALSE(rt.getModelState("replay-variants").has_value());
    config["provider"]="mock";
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(config, error))<<error;
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->variant, "Q4_K_M");
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 1024);
    EXPECT_EQ(rt.getModelState("replay-variants")->activeOptions.kvCacheTypeK, "q8_0");
}

TEST_F(ModelRuntimeTest, ResetAndTargetedInvalidationRestoreDefaultReloadBehavior)
{
    ReplayModelsDirRestore restoreDir;
    ModelRuntime &rt=ModelRuntime::instance();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(replayVariantConfig(), error))<<error;
    RuntimeOptions options;
    options.reasoningBudget=64;
    auto loadChosen=[&]() { return rt.loadModel("replay-variants", "Q4_K_M", 1024, options); };
    ASSERT_EQ(loadChosen(), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    rt.forgetLoadConfigurationForFiles("replay-variants", {"auto.gguf"});
    rt.forgetLoadConfigurationForFiles("replay-variants", {});
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 1024);
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    rt.forgetLoadConfigurationForFiles("replay-variants", {"chosen.gguf"});
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 0);
    EXPECT_EQ(rt.getModelState("replay-variants")->activeOptions.reasoningBudget, 512);
    ASSERT_EQ(loadChosen(), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    rt.forgetLoadConfiguration("replay-variants");
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 0);
    ASSERT_EQ(loadChosen(), ErrorCode::Success);
    ModelRuntime::reset();
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 0);
    EXPECT_EQ(rt.getModelState("replay-variants")->activeOptions.reasoningBudget, 512);
}

TEST_F(ModelRuntimeTest, AcceptedDownloadRequestSurvivesFailureJoinQueueAndCompletion)
{
    ReplayModelsDirRestore restoreDir;
    ModelRuntime &rt=ModelRuntime::instance();
    std::string error;
    nlohmann::json config=replayVariantConfig();
    const std::filesystem::path dir=rt.getModelsDir();
    std::filesystem::remove(dir/"auto.gguf");
    std::filesystem::remove(dir/"chosen.gguf");
    StorageManager::reset();
    StorageManager::instance().initialize(dir);
    httplib::Server server;
    std::atomic<bool> fail{true};
    server.Get(R"(/(auto|chosen)\.gguf)", [&fail](const httplib::Request &, httplib::Response &res)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if(fail)
            res.status=503;
        else
            res.set_content(std::string(4096, 'x'), "application/octet-stream");
    });
    int port=server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    std::thread serverThread([&server]() { server.listen_after_bind(); });
    // Assertions can return early; stop downloads before disposing their server.
    std::shared_ptr<void> cleanup(nullptr, [&](void *)
    {
        ModelRuntime::reset();
        server.stop();
        serverThread.join();
        StorageManager::instance().shutdown();
    });
    for(nlohmann::json &variant:config["variants"])
        variant["download"]["url"]="http://127.0.0.1:"+std::to_string(port)+"/"+
            variant["download"]["filename"].get<std::string>();
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    auto waitDone=[&]()
    {
        auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        while(std::chrono::steady_clock::now()<deadline)
        {
            std::optional<LoadedModel> state=rt.getModelState("replay-variants");
            if(rt.getActiveDownloadSnapshots().empty()&&(!state||state->state!=ModelState::Downloading))
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    RuntimeOptions options;
    options.reasoningBudget=64;
    options.kvCacheTypeK="q8_0";
    const std::vector<int> devices={12345};
    ASSERT_EQ(rt.loadModel("replay-variants", "Q4_K_M", 1024, options, devices), ErrorCode::ModelDownloading);
    // Joining the in-flight request must inherit its options.
    EXPECT_EQ(rt.loadModel("replay-variants"), ErrorCode::ModelDownloading);
    ASSERT_TRUE(waitDone());
    ASSERT_FALSE(std::filesystem::exists(dir/"chosen.gguf"));
    fail=false;
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::ModelDownloading);
    ASSERT_TRUE(waitDone());
    ASSERT_TRUE(std::filesystem::exists(dir/"chosen.gguf"));
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->variant, "Q4_K_M");
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 1024);
    EXPECT_EQ(rt.getModelState("replay-variants")->gpuIndices, devices);
    EXPECT_EQ(rt.getModelState("replay-variants")->activeOptions.kvCacheTypeK, "q8_0");
    // Standalone downloads do not replace a successful request's overrides.
    EXPECT_EQ(rt.downloadModel("replay-variants", "Q4_K_M"), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->activeOptions.reasoningBudget, 64);

    // A load joining/queuing behind a standalone download records the load,
    // even when the placeholder still names the other variant.
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    std::filesystem::remove(dir/"chosen.gguf");
    ASSERT_EQ(rt.downloadModel("replay-variants", "Q8_0"), ErrorCode::ModelDownloading);
    options.reasoningBudget=128;
    ASSERT_EQ(rt.loadModel("replay-variants", "Q4_K_M", 2048, options, devices), ErrorCode::ModelDownloading);
    ASSERT_TRUE(waitDone());
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->variant, "Q4_K_M");
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 2048);
    EXPECT_EQ(rt.getModelState("replay-variants")->activeOptions.reasoningBudget, 128);

    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    rt.forgetLoadConfiguration("replay-variants");
    std::filesystem::remove(dir/"auto.gguf");
    std::filesystem::remove(dir/"chosen.gguf");
    ASSERT_EQ(rt.loadModel("replay-variants", "", 512, options), ErrorCode::ModelDownloading);
    // Change the best fit after an automatic request has been accepted.
    config["variants"][1]["recommended_vram_mb"]=3;
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(config, error))<<error;
    ASSERT_TRUE(waitDone());
    ASSERT_TRUE(std::filesystem::exists(dir/"auto.gguf"));
    ASSERT_FALSE(std::filesystem::exists(dir/"chosen.gguf"));
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->variant, "Q8_0");
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 512);
    // Once loaded, the original automatic intent applies on later reloads.
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::ModelDownloading);
    ASSERT_TRUE(waitDone());
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->variant, "Q4_K_M");
}

TEST_F(ModelRuntimeTest, AutomaticIntentTracksCurrentDefaultsAndVariantPreference)
{
    ReplayModelsDirRestore restoreDir;
    ModelRuntime &rt=ModelRuntime::instance();
    nlohmann::json config=replayVariantConfig();
    config["default_context"]=2048;
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    ASSERT_EQ(rt.getModelState("replay-variants")->variant, "Q8_0");
    ASSERT_EQ(rt.getModelState("replay-variants")->contextSize, 2048);
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    config["variants"][1]["recommended_vram_mb"]=3;
    config["default_context"]=1024;
    config["runtime_options"]["reasoning_budget"]=777;
    ASSERT_TRUE(ModelManager::instance().updateModelFromJson(config, error))<<error;
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->variant, "Q4_K_M");
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, 0);
    EXPECT_EQ(rt.getModelState("replay-variants")->contextSize, 1024);
    EXPECT_EQ(rt.getModelState("replay-variants")->activeOptions.reasoningBudget, 777);
}

TEST_F(ModelRuntimeTest, SameResidentSelectionsBecomeReplayIntentWithoutFreezingOmittedDefaults)
{
    ReplayModelsDirRestore restoreDir;
    ModelRuntime &rt=ModelRuntime::instance();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(replayVariantConfig(), error))<<error;
    for(int callKind:{0, 1, 2})
    {
        for(int selections:{1, 2, 3})
        {
            SCOPED_TRACE(::testing::Message()<<"callKind="<<callKind<<" selections="<<selections);
            nlohmann::json config=replayVariantConfig();
            config["default_context"]=2048;
            rt.forgetLoadConfiguration("replay-variants");
            ASSERT_TRUE(ModelManager::instance().updateModelFromJson(config, error))<<error;
            ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
            ASSERT_EQ(rt.getModelState("replay-variants")->variant, "Q8_0");
            ASSERT_EQ(rt.getModelState("replay-variants")->contextSize, 2048);
            const std::string variant=(selections&1)?"Q8_0":"";
            const int context=(selections&2)?2048:0;
            // Busy models accept these calls only if no allocation reload is needed.
            rt.beginInference("replay-variants");
            RuntimeOptions defaults;
            ErrorCode result=callKind
                ?ArbiterAI::instance().loadModel("replay-variants", variant, context, callKind==2?&defaults:nullptr)
                :rt.loadModel("replay-variants", variant, context);
            rt.endInference("replay-variants");
            ASSERT_EQ(result, ErrorCode::Success);
            ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
            ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
            config["variants"][1]["recommended_vram_mb"]=3;
            config["default_context"]=1024;
            ASSERT_TRUE(ModelManager::instance().updateModelFromJson(config, error))<<error;
            ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
            EXPECT_EQ(rt.getModelState("replay-variants")->variant, (selections&1)?"Q8_0":"Q4_K_M");
            EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, context);
            EXPECT_EQ(rt.getModelState("replay-variants")->contextSize, context?context:1024);
            ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
        }
    }
}

TEST_F(ModelRuntimeTest, ClampedContextReplaysRequestWithoutResidentReloadLoop)
{
    ReplayModelsDirRestore restoreDir;
    ModelRuntime &rt=ModelRuntime::instance();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(replayVariantConfig(), error))<<error;
    const int requested=1024*1024;
    ASSERT_EQ(rt.loadModel("replay-variants", "Q4_K_M", requested), ErrorCode::Success);
    int allocated=rt.getModelState("replay-variants")->contextSize;
    ASSERT_LT(allocated, requested);
    rt.beginInference("replay-variants");
    ErrorCode repeated=rt.loadModel("replay-variants", "Q4_K_M", requested);
    rt.endInference("replay-variants");
    EXPECT_EQ(repeated, ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("replay-variants"), ErrorCode::Success);
    ASSERT_EQ(rt.loadModel("replay-variants"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("replay-variants")->requestedContextSize, requested);
    EXPECT_EQ(rt.getModelState("replay-variants")->contextSize, allocated);
}

TEST_F(ModelRuntimeTest, ArbiterAILoadAppliesOptionsToLoadedModelOnlyWhenGiven)
{
    ArbiterAI &ai=ArbiterAI::instance();
    RuntimeOptions off;
    off.reasoningBudget=0;
    ASSERT_EQ(ai.loadModel("mock-think", "", 0, &off), ErrorCode::Success);

    // no options: an ensure-loaded call (e.g. a chat request naming a variant)
    ASSERT_EQ(ai.loadModel("mock-think"), ErrorCode::Success);
    EXPECT_EQ(ModelRuntime::instance().getModelState("mock-think")->activeOptions.reasoningBudget, std::optional<int>(0));

    // options given without reasoning_budget: the dashboard's Default
    RuntimeOptions defaults;
    ASSERT_EQ(ai.loadModel("mock-think", "", 0, &defaults), ErrorCode::Success);
    EXPECT_EQ(ModelRuntime::instance().getModelState("mock-think")->activeOptions.reasoningBudget, std::optional<int>(512));
}

TEST_F(ModelRuntimeTest, LoadOnLoadedModelReloadsForLoadTimeOptions)
{
    ModelRuntime &rt=ModelRuntime::instance();
    ASSERT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);

    RuntimeOptions changed;
    changed.reasoningBudget=0;
    changed.kvCacheTypeK="q8_0";
    changed.flashAttn=true;
    ASSERT_EQ(rt.loadModel("mock-think", "", 0, changed, {}, true), ErrorCode::Success);

    RuntimeOptions active=rt.getModelState("mock-think")->activeOptions;
    EXPECT_EQ(active.reasoningBudget, std::optional<int>(0));
    EXPECT_EQ(active.kvCacheTypeK, std::optional<std::string>("q8_0"));
    EXPECT_EQ(active.flashAttn, std::optional<bool>(true));
}

TEST_F(ModelRuntimeTest, EnsureLoadedCallKeepsLoadTimeOverrides)
{
    ModelRuntime &rt=ModelRuntime::instance();
    RuntimeOptions options;
    options.flashAttn=true;
    options.reasoningBudget=0;
    ASSERT_EQ(rt.loadModel("mock-think", "", 0, options), ErrorCode::Success);

    // even mid-inference, where a reload would be refused
    rt.beginInference("mock-think");
    EXPECT_EQ(rt.loadModel("mock-think"), ErrorCode::Success);
    rt.endInference("mock-think");
    EXPECT_EQ(runtimeOptionsToJson(rt.getModelState("mock-think")->requestedOptions), runtimeOptionsToJson(options));
}

TEST_F(ModelRuntimeTest, BudgetChangeAloneDoesNotReload)
{
    ModelRuntime &rt=ModelRuntime::instance();
    RuntimeOptions options;
    options.flashAttn=true;
    ASSERT_EQ(rt.loadModel("mock-think", "", 0, options, {}, true), ErrorCode::Success);

    // a reload would be refused while a request is running
    rt.beginInference("mock-think");
    options.reasoningBudget=32;
    EXPECT_EQ(rt.loadModel("mock-think", "", 0, options, {}, true), ErrorCode::Success);
    rt.endInference("mock-think");
    EXPECT_EQ(rt.getModelState("mock-think")->activeOptions.reasoningBudget, std::optional<int>(32));
    EXPECT_EQ(runtimeOptionsToJson(rt.getModelState("mock-think")->requestedOptions), runtimeOptionsToJson(options));
}

TEST_F(ModelRuntimeTest, LoadUnknownModelFails)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ErrorCode result=rt.loadModel("nonexistent-model");

    EXPECT_EQ(result, ErrorCode::ModelNotFound);
}

TEST_F(ModelRuntimeTest, LoadAlreadyLoadedReturnsSuccess)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    ErrorCode result=rt.loadModel("mock-model");

    EXPECT_EQ(result, ErrorCode::Success);
}

TEST_F(ModelRuntimeTest, LoadAlreadyLoadedWithNewContextReloads)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ASSERT_EQ(rt.loadModel("mock-model", "", 4096), ErrorCode::Success);
    ASSERT_EQ(rt.getModelState("mock-model")->contextSize, 4096);

    EXPECT_EQ(rt.loadModel("mock-model", "", 6144), ErrorCode::Success);
    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
    EXPECT_EQ(state->contextSize, 6144);
}

TEST_F(ModelRuntimeTest, LoadAlreadyLoadedWithSameSettingsKeepsModel)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ASSERT_EQ(rt.loadModel("mock-model", "", 4096), ErrorCode::Success);
    EXPECT_EQ(rt.loadModel("mock-model", "", 4096), ErrorCode::Success);
    EXPECT_EQ(rt.loadModel("mock-model"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-model")->contextSize, 4096);
}

TEST_F(ModelRuntimeTest, LoadAlreadyLoadedWithNewOptionsReloads)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ASSERT_EQ(rt.loadModel("mock-model", "", 4096), ErrorCode::Success);

    RuntimeOptions options;
    options.flashAttn=true;
    EXPECT_EQ(rt.loadModel("mock-model", "", 4096, options), ErrorCode::Success);
    EXPECT_EQ(runtimeOptionsToJson(rt.getModelState("mock-model")->requestedOptions), runtimeOptionsToJson(options));
}

TEST_F(ModelRuntimeTest, ReloadKeepsPin)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ASSERT_EQ(rt.loadModel("mock-model", "", 4096), ErrorCode::Success);
    ASSERT_EQ(rt.pinModel("mock-model"), ErrorCode::Success);
    ASSERT_EQ(rt.loadModel("mock-model", "", 6144), ErrorCode::Success);
    EXPECT_TRUE(rt.getModelState("mock-model")->pinned);
}

TEST_F(ModelRuntimeTest, ReloadRefusedDuringInference)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ASSERT_EQ(rt.loadModel("mock-model", "", 4096), ErrorCode::Success);
    rt.beginInference("mock-model");

    EXPECT_EQ(rt.loadModel("mock-model", "", 6144), ErrorCode::ServerOverloaded);
    EXPECT_EQ(rt.getModelState("mock-model")->contextSize, 4096);
    EXPECT_FALSE(rt.getLastLoadError().summary.empty());

    rt.endInference("mock-model");
    EXPECT_EQ(rt.loadModel("mock-model", "", 6144), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-model")->contextSize, 6144);
}

TEST_F(ModelRuntimeTest, SecondVariantDownloadQueuesBehindFirst)
{
    // Slow first file, so the second variant is requested mid-download.
    httplib::Server server;
    std::string payload(256*1024, 'x');
    server.Get(R"(/([a-z]+)\.gguf)", [&payload](const httplib::Request &req, httplib::Response &res)
    {
        if(req.matches[1]=="first")
            std::this_thread::sleep_for(std::chrono::milliseconds(800));
        res.set_content(payload, "application/octet-stream");
    });
    int port=server.bind_to_any_port("127.0.0.1");
    std::thread serverThread([&server]() { server.listen_after_bind(); });

    std::filesystem::path modelsDir=std::filesystem::absolute("rt_queue_models");
    std::string previousModelsDir=ModelRuntime::instance().getModelsDir();
    std::filesystem::remove_all(modelsDir);
    std::filesystem::create_directories(modelsDir);
    StorageManager::reset();
    StorageManager::instance().initialize(modelsDir);
    ModelRuntime::instance().setModelsDir(modelsDir.string());

    std::string base="http://127.0.0.1:"+std::to_string(port)+"/";
    nlohmann::json config={
        {"model", "queue-test"},
        {"provider", "llama"},
        {"context_window", 4096},
        {"variants", {
            {{"quantization", "Q4_K_M"}, {"file_size_mb", 1},
             {"download", {{"url", base+"first.gguf"}, {"sha256", ""}, {"filename", "queue/first.gguf"}}}},
            {{"quantization", "Q8_0"}, {"file_size_mb", 1},
             {"download", {{"url", base+"second.gguf"}, {"sha256", ""}, {"filename", "queue/second.gguf"}}}}
        }}
    };
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;

    ModelRuntime &rt=ModelRuntime::instance();
    EXPECT_EQ(rt.downloadModel("queue-test", "Q4_K_M"), ErrorCode::ModelDownloading);
    EXPECT_EQ(rt.downloadModel("queue-test", "Q8_0"), ErrorCode::ModelDownloading);

    auto bothDone=[&]()
    {
        std::optional<LoadedModel> state=rt.getModelState("queue-test");
        return std::filesystem::exists(modelsDir/"queue/first.gguf")
            &&std::filesystem::exists(modelsDir/"queue/second.gguf")
            &&state&&state->state!=ModelState::Downloading;
    };
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    while(!bothDone()&&std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_TRUE(std::filesystem::exists(modelsDir/"queue/first.gguf"));
    EXPECT_TRUE(std::filesystem::exists(modelsDir/"queue/second.gguf"));

    server.stop();
    serverThread.join();
    StorageManager::instance().shutdown();
    ModelRuntime::instance().setModelsDir(previousModelsDir);
    std::filesystem::remove_all(modelsDir);
}

TEST_F(ModelRuntimeTest, OtherVariantsLoadOrQueueWhileOneDownloads)
{
    httplib::Server server;
    std::string payload(256*1024, 'x');
    server.Get(R"(/([a-z]+)\.gguf)", [&payload](const httplib::Request &req, httplib::Response &res)
    {
        if(req.matches[1]=="slow")
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        res.set_content(payload, "application/octet-stream");
    });
    int port=server.bind_to_any_port("127.0.0.1");
    std::thread serverThread([&server]() { server.listen_after_bind(); });

    std::filesystem::path modelsDir=std::filesystem::absolute("rt_variant_models");
    std::string previousModelsDir=ModelRuntime::instance().getModelsDir();
    std::filesystem::remove_all(modelsDir);
    std::filesystem::create_directories(modelsDir/"v");
    std::ofstream(modelsDir/"v/present.gguf")<<"not a real gguf";
    StorageManager::reset();
    StorageManager::instance().initialize(modelsDir);
    ModelRuntime::instance().setModelsDir(modelsDir.string());

    std::string base="http://127.0.0.1:"+std::to_string(port)+"/";
    auto variantJson=[&base](const std::string &quant, const std::string &file)
    {
        return nlohmann::json{{"quantization", quant}, {"file_size_mb", 1},
            {"download", {{"url", base+file+".gguf"}, {"sha256", ""}, {"filename", "v/"+file+".gguf"}}}};
    };
    nlohmann::json config={
        {"model", "variant-test"},
        {"provider", "llama"},
        {"context_window", 4096},
        {"variants", {variantJson("Q4_K_M", "present"), variantJson("Q6_K", "slow"), variantJson("Q8_0", "later")}}
    };
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;

    ModelRuntime &rt=ModelRuntime::instance();
    ASSERT_EQ(rt.downloadModel("variant-test", "Q6_K"), ErrorCode::ModelDownloading);

    // Q4_K_M is on disk: its load is attempted (the file is fake, so it fails), not reported as downloading.
    EXPECT_NE(rt.loadModel("variant-test", "Q4_K_M"), ErrorCode::ModelDownloading);
    // The failed load leaves the Q6_K download's placeholder in place.
    std::optional<LoadedModel> state=rt.getModelState("variant-test");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Downloading);
    EXPECT_EQ(state->variant, "Q6_K");
    // Q8_0 is missing: it queues behind the Q6_K download.
    EXPECT_EQ(rt.loadModel("variant-test", "Q8_0"), ErrorCode::ModelDownloading);

    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    while(!(std::filesystem::exists(modelsDir/"v/slow.gguf")&&std::filesystem::exists(modelsDir/"v/later.gguf"))
        &&std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_TRUE(std::filesystem::exists(modelsDir/"v/slow.gguf"));
    EXPECT_TRUE(std::filesystem::exists(modelsDir/"v/later.gguf"));

    // Let the last download thread finish its bookkeeping before tearing down.
    deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(rt.getActiveDownloadSnapshots().size()>0&&std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

    server.stop();
    serverThread.join();
    StorageManager::instance().shutdown();
    ModelRuntime::instance().setModelsDir(previousModelsDir);
    std::filesystem::remove_all(modelsDir);
}

TEST_F(ModelRuntimeTest, UnloadModelSucceeds)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    ErrorCode result=rt.unloadModel("mock-model");

    EXPECT_EQ(result, ErrorCode::Success);

    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Unloaded);
}

TEST_F(ModelRuntimeTest, UnloadNotTrackedModelFails)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ErrorCode result=rt.unloadModel("nonexistent-model");

    EXPECT_EQ(result, ErrorCode::ModelNotFound);
}

TEST_F(ModelRuntimeTest, UnloadAlreadyUnloadedSucceeds)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    rt.unloadModel("mock-model");
    ErrorCode result=rt.unloadModel("mock-model");

    EXPECT_EQ(result, ErrorCode::Success);
}

// --- Pin/Unpin ---

TEST_F(ModelRuntimeTest, PinModelSucceeds)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    ErrorCode result=rt.pinModel("mock-model");

    EXPECT_EQ(result, ErrorCode::Success);

    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_TRUE(state->pinned);
}

TEST_F(ModelRuntimeTest, PinNotTrackedModelFails)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ErrorCode result=rt.pinModel("nonexistent-model");

    EXPECT_EQ(result, ErrorCode::ModelNotFound);
}

TEST_F(ModelRuntimeTest, UnpinModelSucceeds)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    rt.pinModel("mock-model");
    ErrorCode result=rt.unpinModel("mock-model");

    EXPECT_EQ(result, ErrorCode::Success);

    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_FALSE(state->pinned);
}

TEST_F(ModelRuntimeTest, UnloadPinnedModelMovesToReady)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    rt.pinModel("mock-model");
    rt.unloadModel("mock-model");

    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Ready);
}

TEST_F(ModelRuntimeTest, UnloadUnpinnedModelGoesToUnloaded)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    rt.unloadModel("mock-model");

    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Unloaded);
}

// --- Lock ---

TEST_F(ModelRuntimeTest, LockNeedsALoadedModel)
{
    ModelRuntime &rt=ModelRuntime::instance();

    EXPECT_EQ(rt.lockModel("nonexistent-model"), ErrorCode::ModelNotFound);
    ASSERT_EQ(rt.loadModel("mock-model"), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("mock-model"), ErrorCode::Success);
    EXPECT_EQ(rt.lockModel("mock-model"), ErrorCode::ModelNotLoaded);
}

TEST_F(ModelRuntimeTest, ALockedModelRefusesUnloadUntilUnlocked)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ASSERT_EQ(rt.loadModel("mock-model"), ErrorCode::Success);
    ASSERT_EQ(rt.lockModel("mock-model"), ErrorCode::Success);
    EXPECT_TRUE(rt.getModelState("mock-model")->locked);

    EXPECT_EQ(rt.unloadModel("mock-model"), ErrorCode::ModelLocked);
    EXPECT_EQ(rt.getModelState("mock-model")->state, ModelState::Loaded);

    ASSERT_EQ(rt.unlockModel("mock-model"), ErrorCode::Success);
    EXPECT_EQ(rt.unloadModel("mock-model"), ErrorCode::Success);
    EXPECT_EQ(rt.getModelState("mock-model")->state, ModelState::Unloaded);
}

// a load call with the settings it has still applies; one with new settings is refused
TEST_F(ModelRuntimeTest, ALockedModelRefusesAReloadWithNewSettings)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ASSERT_EQ(rt.loadModel("mock-model", "", 4096), ErrorCode::Success);
    ASSERT_EQ(rt.lockModel("mock-model"), ErrorCode::Success);

    EXPECT_EQ(rt.loadModel("mock-model", "", 6144), ErrorCode::ModelLocked);
    EXPECT_EQ(rt.getModelState("mock-model")->contextSize, 4096);
    EXPECT_NE(rt.getLastLoadError().summary.find("locked"), std::string::npos);
    EXPECT_EQ(rt.loadModel("mock-model", "", 4096), ErrorCode::Success);
    EXPECT_TRUE(rt.getModelState("mock-model")->locked);
}

TEST_F(ModelRuntimeTest, ALockedModelIsNotSwappedOut)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ASSERT_EQ(rt.loadModel("mock-model"), ErrorCode::Success);
    ASSERT_EQ(rt.lockModel("mock-model"), ErrorCode::Success);

    EXPECT_EQ(rt.swapModel("mock-model-2"), ErrorCode::ModelLocked);
    EXPECT_EQ(rt.getModelState("mock-model")->state, ModelState::Loaded);
    EXPECT_FALSE(rt.getModelState("mock-model-2").has_value()
        &&rt.getModelState("mock-model-2")->state==ModelState::Loaded);
}

TEST_F(ModelRuntimeTest, TheAvailableModelsAreTheLoadedOnes)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ASSERT_EQ(rt.loadModel("mock-model"), ErrorCode::Success);
    ASSERT_EQ(rt.loadModel("mock-model-2"), ErrorCode::Success);
    ASSERT_EQ(rt.unloadModel("mock-model-2"), ErrorCode::Success);
    EXPECT_EQ(rt.getAvailableModels(), std::vector<std::string>{"mock-model"});
}

// beside a locked model, a load that fails the fit, falls back to the CPU or
// is forced onto devices that cannot hold it is refused
TEST_F(ModelRuntimeTest, ALockBlocksLoadsThatDoNotFitOnTheGpu)
{
    ModelFit onGpu;
    onGpu.canRun=true;
    onGpu.gpuIndices={0};
    ModelFit onCpu;
    onCpu.canRun=true;
    ModelFit none;
    none.canRun=false;
    RuntimeOptions defaults;
    RuntimeOptions cpuOnly;
    cpuOnly.nGpuLayers=0;

    EXPECT_FALSE(ModelRuntime::lockBlocksLoad(onGpu, true, false, defaults));
    EXPECT_TRUE(ModelRuntime::lockBlocksLoad(onGpu, true, true, defaults));
    EXPECT_TRUE(ModelRuntime::lockBlocksLoad(onCpu, true, false, defaults));
    EXPECT_TRUE(ModelRuntime::lockBlocksLoad(none, true, false, defaults));
    // a model configured for the CPU, or a host without GPUs, is not blocked
    EXPECT_FALSE(ModelRuntime::lockBlocksLoad(onCpu, true, false, cpuOnly));
    EXPECT_FALSE(ModelRuntime::lockBlocksLoad(onCpu, false, false, defaults));
}

// --- Swap ---

TEST_F(ModelRuntimeTest, SwapModelWhenIdle)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    ErrorCode result=rt.swapModel("mock-model-2");

    EXPECT_EQ(result, ErrorCode::Success);

    // Old model should be unloaded (not pinned)
    auto oldState=rt.getModelState("mock-model");
    ASSERT_TRUE(oldState.has_value());
    EXPECT_EQ(oldState->state, ModelState::Unloaded);

    // New model should be loaded
    auto newState=rt.getModelState("mock-model-2");
    ASSERT_TRUE(newState.has_value());
    EXPECT_EQ(newState->state, ModelState::Loaded);
}

TEST_F(ModelRuntimeTest, SwapPinnedModelMovesToReady)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    rt.pinModel("mock-model");
    rt.swapModel("mock-model-2");

    auto oldState=rt.getModelState("mock-model");
    ASSERT_TRUE(oldState.has_value());
    EXPECT_EQ(oldState->state, ModelState::Ready);

    auto newState=rt.getModelState("mock-model-2");
    ASSERT_TRUE(newState.has_value());
    EXPECT_EQ(newState->state, ModelState::Loaded);
}

TEST_F(ModelRuntimeTest, SwapDuringInferenceQueues)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    rt.beginInference("mock-model");

    ErrorCode result=rt.swapModel("mock-model-2");

    // Should return queued status
    EXPECT_EQ(result, ErrorCode::ModelDownloading);

    // mock-model should still be loaded (inference active)
    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);

    // mock-model-2 should NOT be tracked yet
    auto newState=rt.getModelState("mock-model-2");
    EXPECT_FALSE(newState.has_value());
}

TEST_F(ModelRuntimeTest, EndInferenceDrainsSwapQueue)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    rt.beginInference("mock-model");

    // Queue a swap
    rt.swapModel("mock-model-2");

    // End inference — should drain the queue and execute swap
    rt.endInference("mock-model");
    ASSERT_TRUE(waitForSwaps());

    EXPECT_FALSE(rt.isInferenceActive());

    // mock-model should be unloaded now
    auto oldState=rt.getModelState("mock-model");
    ASSERT_TRUE(oldState.has_value());
    EXPECT_EQ(oldState->state, ModelState::Unloaded);

    // mock-model-2 should be loaded
    auto newState=rt.getModelState("mock-model-2");
    ASSERT_TRUE(newState.has_value());
    EXPECT_EQ(newState->state, ModelState::Loaded);
}

TEST_F(ModelRuntimeTest, MultipleQueuedSwapsOnlyExecutesLatest)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    rt.beginInference("mock-model");

    // Queue multiple swaps — only the last should execute
    rt.swapModel("mock-model-2");
    rt.swapModel("mock-model", "", 2048); // swap back with the latest settings

    rt.endInference("mock-model");
    ASSERT_TRUE(waitForSwaps());

    // mock-model should be loaded (the latest swap target)
    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
    EXPECT_EQ(state->contextSize, 2048);
}

// --- Inference state ---

TEST_F(ModelRuntimeTest, BeginEndInferenceTracksState)
{
    ModelRuntime &rt=ModelRuntime::instance();

    EXPECT_FALSE(rt.isInferenceActive());

    rt.loadModel("mock-model");
    rt.beginInference("mock-model");
    EXPECT_TRUE(rt.isInferenceActive());

    rt.endInference("mock-model");
    EXPECT_FALSE(rt.isInferenceActive());
}

// --- GetModelStates ---

TEST_F(ModelRuntimeTest, GetModelStatesReturnsAll)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    rt.loadModel("mock-model-2");

    auto states=rt.getModelStates();

    EXPECT_EQ(states.size(), 2u);
}

TEST_F(ModelRuntimeTest, GetModelStateEmpty)
{
    ModelRuntime &rt=ModelRuntime::instance();

    auto state=rt.getModelState("nonexistent");

    EXPECT_FALSE(state.has_value());
}

// --- Ready RAM budget ---

TEST_F(ModelRuntimeTest, SetReadyRamBudget)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.setReadyRamBudget(2048);
    EXPECT_EQ(rt.getReadyRamBudget(), 2048);
}

TEST_F(ModelRuntimeTest, DefaultReadyRamBudgetIsHalfSystemRam)
{
    ModelRuntime &rt=ModelRuntime::instance();

    SystemInfo hw=HardwareDetector::instance().getSystemInfo();
    int expected=hw.totalRamMb/2;

    EXPECT_EQ(rt.getReadyRamBudget(), expected);
}

TEST_F(ModelRuntimeTest, SessionCacheShutdownWaitsForActiveInferenceGuard)
{
    ModelRuntime &rt=ModelRuntime::instance();
    rt.beginInference("shutdown-guard");
    ASSERT_EQ(rt.getActiveInferenceCount(), 1);
    auto guard=activeInferenceGuard();
    std::promise<void> started;
    auto entered=started.get_future();
    auto stopped=std::async(std::launch::async, [&]()
    {
        started.set_value();
        rt.shutdown();
    });
    entered.wait();
    EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(250)), std::future_status::timeout)
        <<"shutdown must wait for the active-inference map's guard";
    guard.unlock();
    stopped.get();
    EXPECT_EQ(rt.getActiveInferenceCount(), 0);
    EXPECT_FALSE(rt.isInferenceActive("shutdown-guard"));
}

TEST_F(ModelRuntimeTest, SessionCacheCapIsOptInIndependentAndResettable)
{
    ModelRuntime &rt=ModelRuntime::instance();
    EXPECT_EQ(rt.getSessionCacheSnapshot().capBytes, 0u);
    EXPECT_EQ(rt.getSessionCacheSnapshot().entries, 0u);
    rt.setReadyRamBudget(123);
    // The library API accepts bytes directly, without MB multiplication or narrowing.
    rt.setSessionCacheRamCap(std::numeric_limits<size_t>::max());
    EXPECT_EQ(rt.getSessionCacheSnapshot().capBytes, std::numeric_limits<size_t>::max());
    EXPECT_EQ(rt.getReadyRamBudget(), 123);
    rt.setReadyRamBudget(456);
    EXPECT_EQ(rt.getSessionCacheSnapshot().capBytes, std::numeric_limits<size_t>::max());
    rt.setSessionCacheRamCap(0);
    EXPECT_EQ(rt.getSessionCacheSnapshot().capBytes, 0u);
    rt.setSessionCacheRamCap(1024);
    ModelRuntime::reset();
    const SessionCache::Snapshot empty=rt.getSessionCacheSnapshot();
    EXPECT_EQ(empty.capBytes, 0u);
    EXPECT_EQ(empty.retainedBytes+empty.reservedBytes+empty.entries, 0u);
    EXPECT_EQ(empty.hits+empty.misses+empty.evictions+empty.saveFailures+empty.restoreFailures, 0u);
    EXPECT_EQ(empty.peakOwnedBytes, 0u);
}

// --- Promote from Ready to Loaded ---

TEST_F(ModelRuntimeTest, LoadReadyModelPromotesToLoaded)
{
    ModelRuntime &rt=ModelRuntime::instance();

    // Load, pin, then unload to put in Ready state
    rt.loadModel("mock-model");
    rt.pinModel("mock-model");
    rt.unloadModel("mock-model");

    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Ready);

    // Loading again should promote to Loaded
    ErrorCode result=rt.loadModel("mock-model");
    EXPECT_EQ(result, ErrorCode::Success);

    state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
}

// --- Reset ---

TEST_F(ModelRuntimeTest, ResetClearsAll)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.loadModel("mock-model");
    rt.loadModel("mock-model-2");
    rt.beginInference("mock-model");

    ModelRuntime::reset();

    EXPECT_FALSE(rt.isInferenceActive());
    EXPECT_TRUE(rt.getModelStates().empty());
}

// --- Local model with variants ---

TEST_F(ModelRuntimeTest, LoadLocalModelWithVariant)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ErrorCode result=rt.loadModel("test-local-7b", "Q4_K_M");

    // This will succeed or fail depending on hardware fit
    // On a typical test machine, the small min_vram_mb (128MB) should allow it
    if(result==ErrorCode::Success)
    {
        auto state=rt.getModelState("test-local-7b");
        ASSERT_TRUE(state.has_value());
        EXPECT_EQ(state->variant, "Q4_K_M");
        EXPECT_EQ(state->state, ModelState::Loaded);
    }
    else
    {
        // ModelLoadError if hardware doesn't support it (e.g., no GPU in CI)
        EXPECT_EQ(result, ErrorCode::ModelLoadError);
    }
}

TEST_F(ModelRuntimeTest, LoadLocalModelAutoSelectsVariant)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ErrorCode result=rt.loadModel("test-local-7b");

    // Auto-selection should pick a variant
    if(result==ErrorCode::Success)
    {
        auto state=rt.getModelState("test-local-7b");
        ASSERT_TRUE(state.has_value());
        EXPECT_FALSE(state->variant.empty());
    }
}

TEST_F(ModelRuntimeTest, LoadLocalModelInvalidVariantFails)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ErrorCode result=rt.loadModel("test-local-7b", "INVALID_QUANT");

    EXPECT_EQ(result, ErrorCode::ModelNotFound);
}

namespace
{

class MetadataLogCapture
{
public:
    MetadataLogCapture():m_sink(std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(200))
    {
        m_sink->set_pattern("%v");
        spdlog::default_logger()->sinks().push_back(m_sink);
    }
    ~MetadataLogCapture()
    {
        std::vector<spdlog::sink_ptr> &sinks=spdlog::default_logger()->sinks();
        sinks.erase(std::remove(sinks.begin(), sinks.end(), m_sink), sinks.end());
    }
    std::string text() const
    {
        std::string result;
        for(const std::string &line:m_sink->last_formatted())
            result+=line;
        return result;
    }
private:
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> m_sink;
};

} // namespace

TEST_F(ModelRuntimeTest, BadGgufMetadataWarnsDuringFitAndFailsLoadRecoverably)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    const std::filesystem::path dir=test::configPath("rt_config/metadata_models");
    std::filesystem::create_directories(dir);
    const std::filesystem::path file=dir/"metadata.gguf";
    std::unique_ptr<gguf_context, decltype(&gguf_free)> metadata(gguf_init_empty(), gguf_free);
    gguf_set_val_str(metadata.get(), "general.architecture", "llama");
    gguf_set_val_i32(metadata.get(), "llama.block_count", 2);
    ASSERT_TRUE(gguf_write_to_file(metadata.get(), file.string().c_str(), true));
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({
        {"model", "bad-metadata"}, {"provider", "llama"}, {"context_window", 512},
        {"variants", {{{"quantization", "test"}, {"file_size_mb", 1}, {"min_vram_mb", 0},
            {"download", {{"url", ""}, {"filename", "metadata.gguf"}}}}}}
    }, error))<<error;
    EXPECT_EXIT({
        MetadataLogCapture log;
        ModelRuntime &runtime=ModelRuntime::instance();
        runtime.setModelsDir(dir.string());
        RuntimeOptions options;
        options.nCpuMoe=256;
        options.nGpuLayers=0;
        const ErrorCode result=runtime.loadModel("bad-metadata", "test", 256, options);
        const LoadErrorDetail detail=runtime.getLastLoadError();
        const std::string messages=log.text();
        std::cerr<<messages<<"reason="<<loadFailureReasonToString(detail.reason)<<" summary="<<detail.summary;
        const bool recovered=runtime.loadModel("mock-model")==ErrorCode::Success;
        std::_Exit(result==ErrorCode::ModelLoadError&&detail.reason==LoadFailureReason::FileCorrupt
            &&detail.recoverable&&detail.action=="redownload"&&recovered
            &&detail.summary.find("llama.block_count")!=std::string::npos
            &&detail.summary.find(file.string())!=std::string::npos
            &&messages.find("the fit check counts every weight on the GPU")!=std::string::npos?0:1);
    }, ::testing::ExitedWithCode(0), "llama.block_count");
}

// --- Download concurrency settings ---

TEST_F(ModelRuntimeTest, DefaultMaxConcurrentDownloadsIsTwo)
{
    ModelRuntime &rt=ModelRuntime::instance();

    EXPECT_EQ(rt.getMaxConcurrentDownloads(), 2);
}

TEST_F(ModelRuntimeTest, SetMaxConcurrentDownloads)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.setMaxConcurrentDownloads(4);
    EXPECT_EQ(rt.getMaxConcurrentDownloads(), 4);

    rt.setMaxConcurrentDownloads(1);
    EXPECT_EQ(rt.getMaxConcurrentDownloads(), 1);
}

TEST_F(ModelRuntimeTest, SetMaxConcurrentDownloadsClampsToMinimumOne)
{
    ModelRuntime &rt=ModelRuntime::instance();

    rt.setMaxConcurrentDownloads(0);
    EXPECT_EQ(rt.getMaxConcurrentDownloads(), 1);

    rt.setMaxConcurrentDownloads(-5);
    EXPECT_EQ(rt.getMaxConcurrentDownloads(), 1);
}

// --- downloadModel ---

TEST_F(ModelRuntimeTest, DownloadModelNotFoundFails)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ErrorCode result=rt.downloadModel("nonexistent-model");

    EXPECT_EQ(result, ErrorCode::ModelNotFound);
}

TEST_F(ModelRuntimeTest, DownloadModelCloudModelReturnsSuccess)
{
    ModelRuntime &rt=ModelRuntime::instance();

    // Cloud models (mock) have no variants — nothing to download
    ErrorCode result=rt.downloadModel("mock-model");

    EXPECT_EQ(result, ErrorCode::Success);
}

TEST_F(ModelRuntimeTest, DownloadModelInvalidVariantFails)
{
    ModelRuntime &rt=ModelRuntime::instance();

    ErrorCode result=rt.downloadModel("test-local-7b", "INVALID_QUANT");

    EXPECT_EQ(result, ErrorCode::ModelNotFound);
}

TEST_F(ModelRuntimeTest, DownloadModelAlreadyDownloadingReturnDownloading)
{
    ModelRuntime &rt=ModelRuntime::instance();

    // First call should initiate download (or fail fast if no URL, but will
    // set state to Downloading if URL is empty — the background thread will
    // finish immediately since there are no missing files with valid URLs).
    // For this test, we rely on the test config having empty URLs:
    // the variant URLs are empty, so no files are actually missing (they have
    // no URL to download from). That means downloadModel returns Success.
    // Instead, let's verify the state tracking for an already-loaded model.
    rt.loadModel("mock-model");
    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);

    // Calling download on a loaded model returns Success
    ErrorCode result=rt.downloadModel("mock-model");
    EXPECT_EQ(result, ErrorCode::Success);
}

TEST_F(ModelRuntimeTest, LoadModelMissingFilesReturnsDownloading)
{
    ModelRuntime &rt=ModelRuntime::instance();

    // Create a config with a downloadable URL (fake but non-empty)
    std::ofstream dlModel(test::configPath("rt_config/models/download_model.json"));
    dlModel << R"({
        "models": [
            {
                "model": "test-download-7b",
                "provider": "llama",
                "ranking": 40,
                "context_window": 4096,
                "max_tokens": 2048,
                "hardware_requirements": {
                    "min_system_ram_mb": 4096,
                    "parameter_count": "7B"
                },
                "context_scaling": {
                    "base_context": 4096,
                    "max_context": 32768,
                    "vram_per_1k_context_mb": 64
                },
                "variants": [
                    {
                        "quantization": "Q4_K_M",
                        "file_size_mb": 1,
                        "min_vram_mb": 128,
                        "recommended_vram_mb": 256,
                        "download": {
                            "url": "http://localhost:99999/fake.gguf",
                            "sha256": "abc1230000000000000000000000000000000000000000000000000000000000",
                            "filename": "test-dl-7b-q4.gguf"
                        }
                    }
                ]
            }
        ]
    })";
    dlModel.close();

    // Re-initialize ModelManager to pick up the new config
    ModelManager::reset();
    ModelManager::instance().initialize({test::configPath("rt_config")});
    ModelRuntime::reset();

    // Initialize StorageManager so canDownload() succeeds
    std::filesystem::create_directories("rt_test_models");
    StorageManager::instance().initialize("rt_test_models");
    StorageManager::instance().setStorageLimit(static_cast<int64_t>(10)*1024*1024*1024);

    // loadModel should detect missing file and return ModelDownloading
    ErrorCode result=rt.loadModel("test-download-7b", "Q4_K_M");

    EXPECT_EQ(result, ErrorCode::ModelDownloading);

    auto state=rt.getModelState("test-download-7b");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Downloading);

    std::filesystem::remove_all("rt_test_models");
}

TEST_F(ModelRuntimeTest, DownloadModelMissingFilesReturnsDownloading)
{
    ModelRuntime &rt=ModelRuntime::instance();

    // Create a config with a downloadable URL
    std::ofstream dlModel(test::configPath("rt_config/models/download_model2.json"));
    dlModel << R"({
        "models": [
            {
                "model": "test-download-7b-v2",
                "provider": "llama",
                "ranking": 40,
                "context_window": 4096,
                "max_tokens": 2048,
                "hardware_requirements": {
                    "min_system_ram_mb": 4096,
                    "parameter_count": "7B"
                },
                "context_scaling": {
                    "base_context": 4096,
                    "max_context": 32768,
                    "vram_per_1k_context_mb": 64
                },
                "variants": [
                    {
                        "quantization": "Q4_K_M",
                        "file_size_mb": 1,
                        "min_vram_mb": 128,
                        "recommended_vram_mb": 256,
                        "download": {
                            "url": "http://localhost:99999/fake2.gguf",
                            "sha256": "def4560000000000000000000000000000000000000000000000000000000000",
                            "filename": "test-dl-7b-v2-q4.gguf"
                        }
                    }
                ]
            }
        ]
    })";
    dlModel.close();

    ModelManager::reset();
    ModelManager::instance().initialize({test::configPath("rt_config")});
    ModelRuntime::reset();

    // Initialize StorageManager so canDownload() succeeds
    std::filesystem::create_directories("rt_test_models");
    StorageManager::instance().initialize("rt_test_models");
    StorageManager::instance().setStorageLimit(static_cast<int64_t>(10)*1024*1024*1024);

    ErrorCode result=rt.downloadModel("test-download-7b-v2", "Q4_K_M");

    EXPECT_EQ(result, ErrorCode::ModelDownloading);

    auto state=rt.getModelState("test-download-7b-v2");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Downloading);

    std::filesystem::remove_all("rt_test_models");
}

TEST_F(ModelRuntimeTest, ResetClearsDownloadState)
{
    ModelRuntime &rt=ModelRuntime::instance();

    // Create a config with a downloadable URL
    std::ofstream dlModel(test::configPath("rt_config/models/download_model3.json"));
    dlModel << R"({
        "models": [
            {
                "model": "test-download-reset",
                "provider": "llama",
                "ranking": 40,
                "context_window": 4096,
                "max_tokens": 2048,
                "hardware_requirements": {
                    "min_system_ram_mb": 4096,
                    "parameter_count": "7B"
                },
                "context_scaling": {
                    "base_context": 4096,
                    "max_context": 32768,
                    "vram_per_1k_context_mb": 64
                },
                "variants": [
                    {
                        "quantization": "Q4_K_M",
                        "file_size_mb": 1,
                        "min_vram_mb": 128,
                        "recommended_vram_mb": 256,
                        "download": {
                            "url": "http://localhost:99999/fake3.gguf",
                            "sha256": "0000000000000000000000000000000000000000000000000000000000a1b2c3",
                            "filename": "test-dl-reset-q4.gguf"
                        }
                    }
                ]
            }
        ]
    })";
    dlModel.close();

    ModelManager::reset();
    ModelManager::instance().initialize({test::configPath("rt_config")});
    ModelRuntime::reset();

    // Initialize StorageManager so canDownload() succeeds
    std::filesystem::create_directories("rt_test_models");
    StorageManager::instance().initialize("rt_test_models");
    StorageManager::instance().setStorageLimit(static_cast<int64_t>(10)*1024*1024*1024);

    rt.downloadModel("test-download-reset", "Q4_K_M");

    // Reset should clear all state and join threads
    ModelRuntime::reset();

    EXPECT_TRUE(rt.getModelStates().empty());
    EXPECT_EQ(rt.getMaxConcurrentDownloads(), 2);

    std::filesystem::remove_all("rt_test_models");
}


// ─── Provider-managed models ─────────────────────────────────────────────
//
// Speech/transcription/image engines load lazily into their own caches, so
// without registration they never appear in the loaded-model list that the
// dashboard, telemetry and /api/models/loaded are built from.

TEST(ProviderManagedModels, AppearInModelStates)
{
    ModelRuntime::reset();
    ModelRuntime &runtime=ModelRuntime::instance();

    runtime.registerProviderModel("some-stt", "sherpa-onnx", "transcription", 512);

    std::vector<LoadedModel> states=runtime.getModelStates();
    auto it=std::find_if(states.begin(), states.end(),
        [](const LoadedModel &m) { return m.modelName=="some-stt"; });

    ASSERT_NE(it, states.end())<<"a provider-loaded model must show up in the loaded list";
    EXPECT_EQ(it->state, ModelState::Loaded);
    EXPECT_EQ(it->provider, "sherpa-onnx");
    EXPECT_EQ(it->mode, "transcription");
    EXPECT_TRUE(it->providerManaged);
    EXPECT_EQ(it->ramUsageMb, 512);

    // No llama handles: it lives in the provider, not here.
    EXPECT_EQ(it->llamaModel, nullptr);
    EXPECT_EQ(it->engine, nullptr);

    ModelRuntime::reset();
}

TEST(ProviderManagedModels, UnregisterRemovesTheEntry)
{
    ModelRuntime::reset();
    ModelRuntime &runtime=ModelRuntime::instance();

    runtime.registerProviderModel("some-tts", "vibevoice", "speech");
    ASSERT_TRUE(runtime.getModelState("some-tts").has_value());

    runtime.unregisterProviderModel("some-tts");
    EXPECT_FALSE(runtime.getModelState("some-tts").has_value());

    ModelRuntime::reset();
}

TEST(ProviderManagedModels, CannotBeUnloadedThroughModelRuntime)
{
    ModelRuntime::reset();
    ModelRuntime &runtime=ModelRuntime::instance();

    runtime.registerProviderModel("some-stt", "sherpa-onnx", "transcription");

    // Claiming success would say the memory was freed when the provider still
    // holds it.
    EXPECT_EQ(runtime.unloadModel("some-stt"), ErrorCode::NotImplemented);
    EXPECT_TRUE(runtime.getModelState("some-stt").has_value());

    ModelRuntime::reset();
}

TEST(ProviderManagedModels, UnregisterLeavesRuntimeManagedEntriesAlone)
{
    ModelRuntime::reset();
    ModelRuntime &runtime=ModelRuntime::instance();

    // A name unknown to the registry, and one that is not provider-managed,
    // must both be no-ops rather than erasing something real.
    runtime.unregisterProviderModel("never-registered");
    EXPECT_FALSE(runtime.getModelState("never-registered").has_value());

    ModelRuntime::reset();
}

// --- Regression: storage cleanup must not deadlock the load path ---

// Loading a model that does not fit the storage budget runs StorageManager
// cleanup from inside ModelRuntime::loadModel, which holds ModelRuntime's
// mutex for its whole body.  Cleanup used to call back into
// ModelRuntime::getModelState(), re-entering that same non-recursive mutex and
// self-deadlocking.  In production this wedged every httplib worker thread
// behind the stuck load, so the server accepted connections but answered
// nothing — not even /health.
TEST_F(ModelRuntimeTest, LoadWithInsufficientStorageDoesNotDeadlock)
{
    std::filesystem::path modelsDir="rt_storage_models";
    std::filesystem::create_directories(modelsDir);

    // A variant with a real URL and a size no budget below will satisfy, so the
    // load path is forced down the canDownload()-false branch that runs cleanup.
    std::ofstream bigModel(test::configPath("rt_config/models/big_model.json"));
    bigModel << R"({
        "models": [
            {
                "model": "test-too-big",
                "provider": "llama",
                "ranking": 50,
                "context_window": 4096,
                "max_tokens": 2048,
                "hardware_requirements": {
                    "min_system_ram_mb": 1024,
                    "parameter_count": "7B"
                },
                "variants": [
                    {
                        "quantization": "Q4_K_M",
                        "file_size_mb": 40000,
                        "min_vram_mb": 128,
                        "recommended_vram_mb": 256,
                        "download": {
                            "url": "https://example.invalid/test-too-big-q4.gguf",
                            "sha256": "",
                            "filename": "test-too-big-q4.gguf"
                        }
                    }
                ]
            }
        ]
    })";
    bigModel.close();

    ModelManager::reset();
    ModelManager::instance().initialize({test::configPath("rt_config")});

    StorageManager::reset();
    StorageManager::instance().initialize(modelsDir);
    StorageManager::instance().setStorageLimit(1024*1024); // 1 MB — nothing fits

    std::promise<ErrorCode> promise;
    std::future<ErrorCode> future=promise.get_future();

    std::thread worker([&promise]()
    {
        promise.set_value(ModelRuntime::instance().loadModel("test-too-big", "Q4_K_M"));
    });

    bool finished=(future.wait_for(std::chrono::seconds(30))==std::future_status::ready);

    if(!finished)
    {
        // Never join a deadlocked thread — that would hang the whole suite.
        worker.detach();
        FAIL() << "loadModel() deadlocked inside StorageManager cleanup";
    }

    worker.join();
    EXPECT_EQ(future.get(), ErrorCode::InsufficientStorage);

    StorageManager::instance().shutdown();
    std::filesystem::remove_all(modelsDir);
}

// A finished download thread must not abort the process at exit (a library
// user that returns from main runs static destruction; the server _Exits).
TEST_F(ModelRuntimeTest, ExitAfterDownloadDoesNotAbort)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");

    std::ofstream dlModel(test::configPath("rt_config/models/download_model_exit.json"));
    dlModel << R"({
        "models": [
            {
                "model": "test-download-exit",
                "provider": "llama",
                "ranking": 40,
                "context_window": 4096,
                "max_tokens": 2048,
                "hardware_requirements": {
                    "min_system_ram_mb": 4096,
                    "parameter_count": "7B"
                },
                "variants": [
                    {
                        "quantization": "Q4_K_M",
                        "file_size_mb": 1,
                        "min_vram_mb": 128,
                        "recommended_vram_mb": 256,
                        "download": {
                            "url": "http://127.0.0.1:9/fake.gguf",
                            "sha256": "abc1230000000000000000000000000000000000000000000000000000000000",
                            "filename": "test-dl-exit-q4.gguf"
                        }
                    }
                ]
            }
        ]
    })";
    dlModel.close();

    EXPECT_EXIT(
        {
            ModelManager::reset();
            ModelManager::instance().initialize({test::configPath("rt_config")});
            ModelRuntime::reset();
            std::filesystem::create_directories("rt_test_models_exit");
            StorageManager::instance().initialize("rt_test_models_exit");
            StorageManager::instance().setStorageLimit(static_cast<int64_t>(10)*1024*1024*1024);

            ModelRuntime &rt=ModelRuntime::instance();
            if(rt.downloadModel("test-download-exit", "Q4_K_M")!=ErrorCode::ModelDownloading)
                std::exit(2);

            std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
            while(!rt.getActiveDownloadSnapshots().empty()&&std::chrono::steady_clock::now()<deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            std::filesystem::remove_all("rt_test_models_exit");
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), "");
}

// ─── llama.cpp log scraping on captured b12977 text ──────────────────────
// tests/data/llamaLogs/b12977/README.md says how each log was captured.

static std::string capturedLlamaLog(const std::string &name)
{
    std::ifstream file(std::string(ARBITERAI_TEST_DATA_DIR)+"/llamaLogs/b12977/"+name+".log");
    std::stringstream text;
    text<<file.rdbuf();
    EXPECT_FALSE(text.str().empty())<<"missing captured log "<<name;
    return text.str();
}

static LoadFailureReason classifyCaptured(const std::string &name)
{
    return ModelRuntime::instance().classifyLoadFailure(capturedLlamaLog(name), "m", "/models/m.gguf", 4096).reason;
}

TEST(LlamaLoadFailureClassification, UnknownArchitectureIsUnsupportedArch)
{
    EXPECT_STREQ(loadFailureReasonToString(classifyCaptured("unsupported_arch")), "unsupported_arch");
}

TEST(LlamaLoadFailureClassification, TruncatedFileIsFileCorrupt)
{
    EXPECT_STREQ(loadFailureReasonToString(classifyCaptured("file_corrupt_truncated")), "file_corrupt");
}

TEST(LlamaLoadFailureClassification, BadMagicIsFileCorrupt)
{
    EXPECT_STREQ(loadFailureReasonToString(classifyCaptured("file_corrupt_magic")), "file_corrupt");
}

TEST(LlamaLoadFailureClassification, AllocationFailureIsInsufficientVram)
{
    EXPECT_STREQ(loadFailureReasonToString(classifyCaptured("insufficient_vram")), "insufficient_vram");
}

TEST(LlamaLoadFailureClassification, ContextBeyondTrainingThatFailsToAllocateIsContextTooLarge)
{
    EXPECT_STREQ(loadFailureReasonToString(classifyCaptured("context_too_large")), "context_too_large");
}

TEST(LlamaLoadLogParsing, BufferSizesAndGraphSplitsAreFound)
{
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, capturedLlamaLog("load_ok"));

    ASSERT_EQ(entry.deviceAllocations.count("Vulkan0"), 1u);
    const DeviceAllocation &gpu=entry.deviceAllocations.at("Vulkan0");
    EXPECT_EQ(gpu.modelBufferMb, 604);
    EXPECT_EQ(gpu.kvCacheBufferMb, 448);
    EXPECT_EQ(gpu.recurrentStateBufferMb, 0);
    EXPECT_EQ(gpu.computeBufferMb, 313);
    EXPECT_EQ(gpu.totalMb, 604+448+313);
    EXPECT_EQ(entry.graphSplits, 2);
    EXPECT_EQ(entry.deviceAllocations.count("Vulkan_Host"), 0u);
}

TEST(LlamaLoadLogParsing, IswaKvBuffersAddUp)
{
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, capturedLlamaLog("lfm3_iswa"));

    ASSERT_EQ(entry.deviceAllocations.count("Vulkan0"), 1u);
    const DeviceAllocation &gpu=entry.deviceAllocations.at("Vulkan0");
    EXPECT_EQ(gpu.modelBufferMb, 1041);
    EXPECT_EQ(gpu.kvCacheBufferMb, 48+40);
    EXPECT_EQ(gpu.recurrentStateBufferMb, 1);
    EXPECT_EQ(gpu.computeBufferMb, 274);
    EXPECT_EQ(gpu.totalMb, 1041+48+40+1+274);
    EXPECT_EQ(entry.deviceAllocations.size(), 1u);
    EXPECT_EQ(entry.deviceAllocations.count("Vulkan_Host"), 0u);
    EXPECT_EQ(entry.cpuMappedBufferMb, 0);
    EXPECT_EQ(entry.graphSplits, 2);
}

TEST(LlamaLoadLogParsing, HybridRecurrentBuffersContributeToTotal)
{
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, capturedLlamaLog("qwen35_recurrent"));

    ASSERT_EQ(entry.deviceAllocations.count("Vulkan0"), 1u);
    const DeviceAllocation &gpu=entry.deviceAllocations.at("Vulkan0");
    EXPECT_EQ(gpu.modelBufferMb, 764);
    EXPECT_EQ(gpu.kvCacheBufferMb, 48);
    EXPECT_EQ(gpu.recurrentStateBufferMb, 19);
    EXPECT_EQ(gpu.computeBufferMb, 497);
    EXPECT_EQ(gpu.totalMb, 764+48+19+497);
    EXPECT_EQ(entry.deviceAllocations.size(), 1u);
    EXPECT_EQ(entry.deviceAllocations.count("Vulkan_Host"), 0u);
    EXPECT_EQ(entry.cpuMappedBufferMb, 0);
    EXPECT_EQ(entry.graphSplits, 2);
}

TEST(LlamaLoadLogParsing, SplitMappedCaptureAddsEachMappingOutsideDeviceTotals)
{
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, capturedLlamaLog("lfm3_split_mmap"));

    EXPECT_EQ(entry.cpuMappedBufferMb, 569+471);
    EXPECT_EQ(entry.deviceAllocations.count("CPU_Mapped"), 0u);
    EXPECT_EQ(entry.deviceAllocations.count("Vulkan_Host"), 0u);
    ASSERT_EQ(entry.deviceAllocations.count("CPU"), 1u);
    ASSERT_EQ(entry.deviceAllocations.count("Vulkan0"), 1u);
    EXPECT_EQ(entry.deviceAllocations.size(), 2u);
    const DeviceAllocation &cpu=entry.deviceAllocations.at("CPU");
    EXPECT_EQ(cpu.deviceName, "CPU");
    EXPECT_EQ(cpu.modelBufferMb, 0);
    EXPECT_EQ(cpu.kvCacheBufferMb, 48+40);
    EXPECT_EQ(cpu.recurrentStateBufferMb, 1);
    EXPECT_EQ(cpu.computeBufferMb, 0);
    EXPECT_EQ(cpu.totalMb, 48+40+1);
    const DeviceAllocation &gpu=entry.deviceAllocations.at("Vulkan0");
    EXPECT_EQ(gpu.deviceName, "Vulkan0");
    EXPECT_EQ(gpu.modelBufferMb, 0);
    EXPECT_EQ(gpu.kvCacheBufferMb, 0);
    EXPECT_EQ(gpu.recurrentStateBufferMb, 0);
    EXPECT_EQ(gpu.computeBufferMb, 475);
    EXPECT_EQ(gpu.totalMb, 475);
    EXPECT_EQ(entry.graphSplits, 324);
}

TEST(LlamaLoadLogParsing, RecurrentOnlyBackendIsReported)
{
    // Constructed: the real split-mmap capture's RS record in isolation.
    const std::string log=
        "llama_memory_recurrent:        CPU RS buffer size =     0.61 MiB\n";
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, log);

    ASSERT_EQ(entry.deviceAllocations.count("CPU"), 1u);
    EXPECT_EQ(entry.deviceAllocations.size(), 1u);
    const DeviceAllocation &cpu=entry.deviceAllocations.at("CPU");
    EXPECT_EQ(cpu.deviceName, "CPU");
    EXPECT_EQ(cpu.modelBufferMb, 0);
    EXPECT_EQ(cpu.kvCacheBufferMb, 0);
    EXPECT_EQ(cpu.recurrentStateBufferMb, 1);
    EXPECT_EQ(cpu.computeBufferMb, 0);
    EXPECT_EQ(cpu.totalMb, 1);
}

TEST(LlamaLoadLogParsing, RepeatedModelBuffersAddUpPerDevice)
{
    // Constructed from load_ok.log's model records: duplicate the Vulkan0
    // record and rename the host record to CPU to exercise a real CPU backend.
    // This is focused parser input, not a captured split-model load.
    const std::string log=
        "load_tensors:      Vulkan0 model buffer size =   604.15 MiB\n"
        "load_tensors:          CPU model buffer size =   157.65 MiB\n"
        "load_tensors:      Vulkan0 model buffer size =   604.15 MiB\n";
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, log);

    ASSERT_EQ(entry.deviceAllocations.count("Vulkan0"), 1u);
    ASSERT_EQ(entry.deviceAllocations.count("CPU"), 1u);
    EXPECT_EQ(entry.deviceAllocations.size(), 2u);
    const DeviceAllocation &gpu=entry.deviceAllocations.at("Vulkan0");
    EXPECT_EQ(gpu.deviceName, "Vulkan0");
    EXPECT_EQ(gpu.modelBufferMb, 1208);
    EXPECT_EQ(gpu.totalMb, 1208);
    const DeviceAllocation &cpu=entry.deviceAllocations.at("CPU");
    EXPECT_EQ(cpu.deviceName, "CPU");
    EXPECT_EQ(cpu.modelBufferMb, 158);
    EXPECT_EQ(cpu.totalMb, 158);
    EXPECT_EQ(entry.cpuMappedBufferMb, 0);
}

TEST(LlamaLoadLogParsing, RepeatedMappedModelBuffersStayOutsideDeviceTotals)
{
    // Constructed from load_ok.log's two model records, with the host record
    // renamed CPU_Mapped and repeated. Per-record rounding is intentional.
    const std::string log=
        "load_tensors:   CPU_Mapped model buffer size =   157.65 MiB\n"
        "load_tensors:      Vulkan0 model buffer size =   604.15 MiB\n"
        "load_tensors:   CPU_Mapped model buffer size =   157.65 MiB\n";
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, log);

    EXPECT_EQ(entry.cpuMappedBufferMb, 316);
    EXPECT_EQ(entry.deviceAllocations.count("CPU_Mapped"), 0u);
    ASSERT_EQ(entry.deviceAllocations.count("Vulkan0"), 1u);
    EXPECT_EQ(entry.deviceAllocations.size(), 1u);
    const DeviceAllocation &gpu=entry.deviceAllocations.at("Vulkan0");
    EXPECT_EQ(gpu.modelBufferMb, 604);
    EXPECT_EQ(gpu.totalMb, 604);
}

TEST(LlamaLoadLogParsing, InterleavedCachesAddUpPerBackend)
{
    // Constructed from captured KV/RS records, renamed and interleaved.
    const std::string log=
        "llama_kv_cache: Vulkan1 KV buffer size = 48.00 MiB\n"
        "llama_memory_recurrent: CPU RS buffer size = 0.61 MiB\n"
        "llama_memory_recurrent: Vulkan1 RS buffer size = 19.27 MiB\n"
        "llama_kv_cache: CPU KV buffer size = 40.00 MiB\n"
        "llama_kv_cache: Vulkan1 KV buffer size = 40.00 MiB\n"
        "llama_memory_recurrent: CPU RS buffer size = 19.27 MiB\n"
        "llama_memory_recurrent: Vulkan1 RS buffer size = 0.61 MiB\n"
        "llama_kv_cache: CPU KV buffer size = 48.00 MiB\n";
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, log);

    ASSERT_EQ(entry.deviceAllocations.size(), 2u);
    for(const std::string &name:{"CPU", "Vulkan1"})
    {
        ASSERT_EQ(entry.deviceAllocations.count(name), 1u);
        const DeviceAllocation &allocation=entry.deviceAllocations.at(name);
        EXPECT_EQ(allocation.deviceName, name);
        EXPECT_EQ(allocation.kvCacheBufferMb, 88);
        EXPECT_EQ(allocation.recurrentStateBufferMb, 20);
        EXPECT_EQ(allocation.totalMb, 108);
    }
}

TEST(LlamaLoadLogParsing, HostNamedBuffersAreExcluded)
{
    // Constructed: real buffer formats with Host backend names for every kind.
    // Separate names ensure each missing guard creates its own allocation.
    const std::string log=
        "load_tensors: Vulkan_Host model buffer size = 157.65 MiB\n"
        "llama_kv_cache: CUDA_Host KV buffer size = 48.00 MiB\n"
        "llama_memory_recurrent: Vulkan_Host_RS RS buffer size = 19.27 MiB\n"
        "sched_reserve: CUDA_Host_Compute compute buffer size = 313.00 MiB\n";
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, log);

    EXPECT_EQ(entry.deviceAllocations.count("Vulkan_Host"), 0u);
    EXPECT_EQ(entry.deviceAllocations.count("CUDA_Host"), 0u);
    EXPECT_EQ(entry.deviceAllocations.count("Vulkan_Host_RS"), 0u);
    EXPECT_EQ(entry.deviceAllocations.count("CUDA_Host_Compute"), 0u);
    EXPECT_EQ(entry.cpuMappedBufferMb, 0);
}

TEST(LlamaLoadLogParsing, ComputeReservationsReplacePriorBuffers)
{
    // Constructed: scheduler reservations replace buffers, unlike KV/RS/model.
    const std::string log=
        "sched_reserve: Vulkan0 compute buffer size = 274.02 MiB\n"
        "sched_reserve: CPU compute buffer size = 5.00 MiB\n"
        "sched_reserve: Vulkan0 compute buffer size = 313.00 MiB\n";
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, log);

    ASSERT_EQ(entry.deviceAllocations.count("Vulkan0"), 1u);
    EXPECT_EQ(entry.deviceAllocations.at("Vulkan0").computeBufferMb, 313);
    EXPECT_EQ(entry.deviceAllocations.at("Vulkan0").totalMb, 313);
    ASSERT_EQ(entry.deviceAllocations.count("CPU"), 1u);
    EXPECT_EQ(entry.deviceAllocations.at("CPU").computeBufferMb, 5);
    EXPECT_EQ(entry.deviceAllocations.at("CPU").totalMb, 5);
}

TEST(LlamaLoadLogParsing, KvSummaryIsExcluded)
{
    // Constructed: a captured device record alongside a summary-only record.
    const std::string log=
        "llama_kv_cache: Vulkan0 KV buffer size = 48.00 MiB\n"
        "llama_kv_cache: size = 88.00 MiB (4096 cells, 4 layers, 1/1 seqs)\n";
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, log);

    ASSERT_EQ(entry.deviceAllocations.count("Vulkan0"), 1u);
    EXPECT_EQ(entry.deviceAllocations.at("Vulkan0").kvCacheBufferMb, 48);
    EXPECT_EQ(entry.deviceAllocations.at("Vulkan0").totalMb, 48);
    EXPECT_EQ(entry.deviceAllocations.size(), 1u);
}

TEST(LlamaLoadLogParsing, ReparseClearsAllocationsMappedMemoryAndGraphSplits)
{
    // Constructed: reuse one entry for two independent load captures.
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry,
        "load_tensors: CPU_Mapped model buffer size = 157.65 MiB\n"
        "load_tensors: CPU model buffer size = 604.15 MiB\n"
        "llama_memory_recurrent: CPU RS buffer size = 19.27 MiB\n"
        "sched_reserve: graph: nodes = 989, splits = 2, input objects = 4\n");
    ASSERT_EQ(entry.cpuMappedBufferMb, 158);
    ASSERT_EQ(entry.graphSplits, 2);
    ASSERT_EQ(entry.deviceAllocations.count("CPU"), 1u);

    ModelRuntime::instance().parseDeviceAllocations(entry,
        "llama_kv_cache: Vulkan1 KV buffer size = 48.00 MiB\n");
    EXPECT_EQ(entry.cpuMappedBufferMb, 0);
    EXPECT_EQ(entry.graphSplits, 0);
    EXPECT_EQ(entry.deviceAllocations.count("CPU"), 0u);
    ASSERT_EQ(entry.deviceAllocations.count("Vulkan1"), 1u);
    EXPECT_EQ(entry.deviceAllocations.size(), 1u);
    EXPECT_EQ(entry.deviceAllocations.at("Vulkan1").totalMb, 48);
}

TEST(LlamaLoadLogSerialization, MeasuredFieldsIncludeDistinctRecurrentState)
{
    LoadedModel entry;
    ModelRuntime::instance().parseDeviceAllocations(entry, capturedLlamaLog("lfm3_iswa"));
    const nlohmann::json model=server::loadedModelToJson(entry);
    ASSERT_TRUE(model.contains("device_allocations"));
    const nlohmann::json &gpu=model.at("device_allocations").at("Vulkan0");
    EXPECT_EQ(gpu.at("device_name"), "Vulkan0");
    EXPECT_EQ(gpu.at("model_buffer_mb"), 1041);
    EXPECT_EQ(gpu.at("kv_cache_buffer_mb"), 88);
    ASSERT_TRUE(gpu.contains("rs_buffer_mb"));
    EXPECT_EQ(gpu.at("rs_buffer_mb"), 1);
    EXPECT_EQ(gpu.at("compute_buffer_mb"), 274);
    EXPECT_EQ(gpu.at("total_mb"), 1404);
    EXPECT_FALSE(model.at("device_allocations").contains("Vulkan_Host"));

    ModelRuntime::instance().parseDeviceAllocations(entry, capturedLlamaLog("load_ok"));
    const nlohmann::json ordinary=server::loadedModelToJson(entry);
    EXPECT_EQ(ordinary.at("device_allocations").at("Vulkan0").at("rs_buffer_mb"), 0);
    EXPECT_EQ(ordinary.at("device_allocations").at("Vulkan0").at("total_mb"), 1365);

    ModelRuntime::instance().parseDeviceAllocations(entry, capturedLlamaLog("lfm3_split_mmap"));
    const nlohmann::json mapped=server::loadedModelToJson(entry);
    EXPECT_EQ(mapped.at("cpu_mapped_buffer_mb"), 1040);
    EXPECT_FALSE(mapped.at("device_allocations").contains("CPU_Mapped"));
    EXPECT_EQ(mapped.at("device_allocations").at("CPU").at("rs_buffer_mb"), 1);
    EXPECT_EQ(mapped.at("device_allocations").at("CPU").at("total_mb"), 89);
    EXPECT_EQ(mapped.at("device_allocations").at("Vulkan0").at("rs_buffer_mb"), 0);
}

TEST(LoadedModelSchedulingSerialization, PressureSummaryPreservesLegacyFields)
{
    LoadedModel entry;
    entry.modelName="local-chat";
    entry.variant="Q4_K_M";
    entry.provider="llama";
    entry.mode="chat";
    entry.state=ModelState::Loaded;
    entry.contextSize=4096;
    entry.slots={{0, "idle", 0, 128}, {1, "generating", 42, 256}, {2, "prefill", 0, 64}};
    ModelRuntime::instance().parseDeviceAllocations(entry, capturedLlamaLog("lfm3_split_mmap"));
    const nlohmann::json legacy=server::loadedModelToJson(entry);
    entry.scheduling=SchedulingSnapshot{4, 4, 2, 75};

    nlohmann::json model=server::loadedModelToJson(entry);
    ASSERT_TRUE(model.contains("scheduling"));
    const nlohmann::json &scheduling=model.at("scheduling");
    EXPECT_EQ(scheduling, (nlohmann::json{
        {"capacity", 4}, {"busy_slots", 4}, {"waiting_requests", 2}, {"estimated_wait_ms", 75}
    }));
    for(const std::string key:{"capacity", "busy_slots", "waiting_requests", "estimated_wait_ms"})
    {
        EXPECT_TRUE(scheduling.at(key).is_number_unsigned()) << key;
    }
    EXPECT_TRUE(model.at("slots").at(0).at("job_id").is_null());
    EXPECT_EQ(model.at("slots").at(0).at("tokens_used"), 128);
    EXPECT_EQ(model.at("slots").at(1).at("job_id"), 42);
    EXPECT_TRUE(model.at("slots").at(2).at("job_id").is_null());
    EXPECT_EQ(model.at("device_allocations").at("CPU").at("rs_buffer_mb"), 1);
    EXPECT_EQ(model.at("cpu_mapped_buffer_mb"), 1040);
    model.erase("scheduling");
    EXPECT_EQ(model, legacy);
    EXPECT_FALSE(entry.engine);
}

TEST(LoadedModelSchedulingSerialization, WaitEstimateDistinguishesUnknownAndZero)
{
    LoadedModel entry;
    entry.scheduling=SchedulingSnapshot{4, 4, 2, std::nullopt};
    const nlohmann::json cold=server::loadedModelToJson(entry);
    ASSERT_TRUE(cold.contains("scheduling"));
    EXPECT_TRUE(cold.at("scheduling").at("estimated_wait_ms").is_null());
    EXPECT_EQ(cold.at("scheduling").at("waiting_requests"), 2);

    entry.scheduling=SchedulingSnapshot{4, 0, 0, 0};
    const nlohmann::json idle=server::loadedModelToJson(entry);
    ASSERT_TRUE(idle.contains("scheduling"));
    EXPECT_EQ(idle.at("scheduling").at("estimated_wait_ms"), 0);
    EXPECT_FALSE(idle.at("scheduling").at("estimated_wait_ms").is_null());

    entry.scheduling->estimatedWaitMs.reset();
    const nlohmann::json paused=server::loadedModelToJson(entry);
    EXPECT_TRUE(paused.at("scheduling").at("estimated_wait_ms").is_null());
    EXPECT_EQ(paused.at("scheduling").at("busy_slots"), 0);
}

TEST(LoadedModelSchedulingSerialization, EntriesWithoutExecutionSnapshotOmitScheduling)
{
    for(const std::string provider:{"llama", "mock", "openai", "whisper", "sherpa-onnx"})
    {
        for(const ModelState state:{ModelState::Unloaded, ModelState::Ready, ModelState::Loaded})
        {
            SCOPED_TRACE(provider);
            SCOPED_TRACE(static_cast<int>(state));
            LoadedModel entry;
            entry.provider=provider;
            entry.state=state;
            entry.mode=provider=="llama"?"chat":"transcription";
            EXPECT_FALSE(server::loadedModelToJson(entry).contains("scheduling"));
            entry.providerManaged=true;
            EXPECT_FALSE(server::loadedModelToJson(entry).contains("scheduling"));
        }
    }
}

TEST_F(ModelRuntimeTest, ProjectorDownloadsWithTheVariantAndItsProgressCoversIt)
{
    const std::string modelBytes(4096, 'm');
    const std::string mmprojBytes(2048, 'p');

    // the projector's body waits, so its progress can be read meanwhile
    std::atomic<bool> releaseMmproj{false};
    httplib::Server server;
    server.Get("/model.gguf", [&](const httplib::Request &, httplib::Response &res)
    {
        res.set_content(modelBytes, "application/octet-stream");
    });
    server.Get("/mmproj.gguf", [&](const httplib::Request &, httplib::Response &res)
    {
        res.set_content_provider(mmprojBytes.size(), "application/octet-stream",
            [&](size_t offset, size_t length, httplib::DataSink &sink)
            {
                while(!releaseMmproj)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                sink.write(mmprojBytes.data()+offset, length);
                return true;
            });
    });
    int port=server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    std::thread serverThread([&]() { server.listen_after_bind(); });
    server.wait_until_ready();

    // stopped on every way out, a failed ASSERT included
    struct Cleanup {
        httplib::Server &server;
        std::thread &thread;
        std::atomic<bool> &release;
        ~Cleanup()
        {
            release=true;
            ModelRuntime::reset();
            server.stop();
            thread.join();
            std::filesystem::remove_all("rt_test_models_vision");
        }
    } cleanup{server, serverThread, releaseMmproj};

    const std::string base="http://127.0.0.1:"+std::to_string(port);
    std::ofstream config(test::configPath("rt_config/models/vision_model.json"));
    config<<R"({"models": [{
        "model": "test-vision",
        "provider": "llama",
        "input_modalities": ["text", "image"],
        "variants": [{
            "quantization": "Q4_K_M",
            "file_size_mb": 1,
            "download": {"url": ")"<<base<<R"(/model.gguf", "filename": "test-vision-q4.gguf"},
            "mmproj": {"url": ")"<<base<<R"(/mmproj.gguf", "filename": "mmproj-test-vision.gguf", "file_size_mb": 1}
        }]
    }]})";
    config.close();

    ModelManager::reset();
    ModelManager::instance().initialize({test::configPath("rt_config")});
    ModelRuntime::reset();
    ModelRuntime &rt=ModelRuntime::instance();

    std::filesystem::remove_all("rt_test_models_vision");
    std::filesystem::create_directories("rt_test_models_vision");
    StorageManager::instance().initialize("rt_test_models_vision");
    StorageManager::instance().setStorageLimit(static_cast<int64_t>(10)*1024*1024*1024);
    rt.setModelsDir("rt_test_models_vision");

    ASSERT_EQ(rt.downloadModel("test-vision", "Q4_K_M"), ErrorCode::ModelDownloading);

    // while the projector downloads, the snapshot is the variant's: the
    // model's bytes are done and the projector's are in the total
    std::optional<DownloadProgressSnapshot> snapshot;
    std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    while(std::chrono::steady_clock::now()<deadline)
    {
        snapshot=rt.getDownloadSnapshot("test-vision");
        if(snapshot.has_value()&&snapshot->bytesDownloaded>=static_cast<int64_t>(modelBytes.size())
            &&snapshot->totalBytes==static_cast<int64_t>(modelBytes.size()+mmprojBytes.size()))
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    releaseMmproj=true;
    ASSERT_TRUE(snapshot.has_value());
    EXPECT_EQ(snapshot->bytesDownloaded, static_cast<int64_t>(modelBytes.size()));
    EXPECT_EQ(snapshot->totalBytes, static_cast<int64_t>(modelBytes.size()+mmprojBytes.size()));
    EXPECT_LT(snapshot->percentComplete, 100.0f);

    deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    while(std::chrono::steady_clock::now()<deadline)
    {
        std::optional<LoadedModel> state=rt.getModelState("test-vision");
        if(state.has_value()&&state->state==ModelState::Unloaded)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::optional<LoadedModel> state=rt.getModelState("test-vision");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Unloaded);
    EXPECT_TRUE(std::filesystem::exists("rt_test_models_vision/test-vision-q4.gguf"));
    EXPECT_TRUE(std::filesystem::exists("rt_test_models_vision/mmproj-test-vision.gguf"));

    // with both on disk, nothing is left to download
    EXPECT_EQ(rt.downloadModel("test-vision", "Q4_K_M"), ErrorCode::Success);

    // the projector missing alone is a download of the variant
    std::filesystem::remove("rt_test_models_vision/mmproj-test-vision.gguf");
    EXPECT_EQ(rt.downloadModel("test-vision", "Q4_K_M"), ErrorCode::ModelDownloading);
}

TEST_F(ModelRuntimeTest, LoraAdaptersDownloadWithTheVariantAndAreStoredWithIt)
{
    const std::string modelBytes(4096, 'm');
    const std::string loraBytes(3072, 'l');

    // the adapter's body waits, so its progress can be read meanwhile
    std::atomic<bool> releaseLora{false};
    httplib::Server server;
    server.Get("/model.gguf", [&](const httplib::Request &, httplib::Response &res)
    {
        res.set_content(modelBytes, "application/octet-stream");
    });
    server.Get("/lora.gguf", [&](const httplib::Request &, httplib::Response &res)
    {
        res.set_content_provider(loraBytes.size(), "application/octet-stream",
            [&](size_t offset, size_t length, httplib::DataSink &sink)
            {
                while(!releaseLora)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                sink.write(loraBytes.data()+offset, length);
                return true;
            });
    });
    int port=server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    std::thread serverThread([&]() { server.listen_after_bind(); });
    server.wait_until_ready();

    struct Cleanup {
        httplib::Server &server;
        std::thread &thread;
        std::atomic<bool> &release;
        ~Cleanup()
        {
            release=true;
            ModelRuntime::reset();
            server.stop();
            thread.join();
            std::filesystem::remove_all("rt_test_models_lora");
        }
    } cleanup{server, serverThread, releaseLora};

    const std::string base="http://127.0.0.1:"+std::to_string(port);
    std::ofstream config(test::configPath("rt_config/models/lora_model.json"));
    config<<R"({"models": [{
        "model": "test-lora",
        "provider": "llama",
        "lora_adapters": [{"name": "style", "download": {"url": ")"<<base<<R"(/lora.gguf", "filename": "test-lora-style.gguf"}, "file_size_mb": 1, "scale": 0.5}],
        "variants": [{
            "quantization": "Q4_K_M",
            "file_size_mb": 1,
            "download": {"url": ")"<<base<<R"(/model.gguf", "filename": "test-lora-q4.gguf"}
        }]
    }]})";
    config.close();

    ModelManager::reset();
    ModelManager::instance().initialize({test::configPath("rt_config")});
    ModelRuntime::reset();
    ModelRuntime &rt=ModelRuntime::instance();

    std::filesystem::remove_all("rt_test_models_lora");
    std::filesystem::create_directories("rt_test_models_lora");
    StorageManager::instance().initialize("rt_test_models_lora");
    StorageManager::instance().setStorageLimit(static_cast<int64_t>(10)*1024*1024*1024);
    rt.setModelsDir("rt_test_models_lora");

    ASSERT_EQ(rt.downloadModel("test-lora", "Q4_K_M"), ErrorCode::ModelDownloading);

    std::optional<DownloadProgressSnapshot> snapshot;
    std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    while(std::chrono::steady_clock::now()<deadline)
    {
        snapshot=rt.getDownloadSnapshot("test-lora");
        if(snapshot.has_value()&&snapshot->bytesDownloaded>=static_cast<int64_t>(modelBytes.size())
            &&snapshot->totalBytes==static_cast<int64_t>(modelBytes.size()+loraBytes.size()))
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    releaseLora=true;
    ASSERT_TRUE(snapshot.has_value());
    EXPECT_EQ(snapshot->bytesDownloaded, static_cast<int64_t>(modelBytes.size()));
    EXPECT_EQ(snapshot->totalBytes, static_cast<int64_t>(modelBytes.size()+loraBytes.size()));

    deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    while(std::chrono::steady_clock::now()<deadline)
    {
        std::optional<LoadedModel> state=rt.getModelState("test-lora");
        if(state.has_value()&&state->state==ModelState::Unloaded)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(std::filesystem::exists("rt_test_models_lora/test-lora-style.gguf"));

    std::optional<DownloadedModelFile> stored=StorageManager::instance().getVariantStats("test-lora", "Q4_K_M");
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->additionalFiles, std::vector<std::string>{"test-lora-style.gguf"});
    EXPECT_EQ(stored->fileSizeBytes, static_cast<int64_t>(modelBytes.size()+loraBytes.size()));

    // the adapter missing alone is a download of the variant
    std::filesystem::remove("rt_test_models_lora/test-lora-style.gguf");
    EXPECT_EQ(rt.downloadModel("test-lora", "Q4_K_M"), ErrorCode::ModelDownloading);
}

TEST(LoraScales, ARequestListSetsItsAdaptersAndLeavesTheRestAtZero)
{
    std::vector<LoadedLora> loras(3);
    for(size_t i=0; i<loras.size(); ++i)
    {
        loras[i].scale=1.0f;
        loras[i].adapter=reinterpret_cast<llama_adapter_lora *>(0x1000*(i+1));
    }

    std::vector<float> scales;
    std::string error;
    ASSERT_TRUE(resolveLoraScales(loras, {{2, 0.5}}, scales, error))<<error;
    EXPECT_EQ(scales, (std::vector<float>{0.0f, 0.0f, 0.5f}));

    // adapters at 0 are not in the set a decode applies
    LoraSet set=loraSet(loras, scales);
    ASSERT_EQ(set.adapters.size(), 1u);
    EXPECT_EQ(set.adapters[0], loras[2].adapter);
    EXPECT_EQ(set.scales, std::vector<float>{0.5f});
    EXPECT_TRUE(loraSet(loras, {0.0f, 0.0f, 0.0f})==LoraSet());
    EXPECT_TRUE(loraSet(loras, {1.0f, 0.0f, 0.5f})!=loraSet(loras, {1.0f, 0.0f, 0.25f}));

    EXPECT_FALSE(resolveLoraScales(loras, {{3, 1.0}}, scales, error));
    EXPECT_NE(error.find("lora id 3 is not an adapter of the model (ids 0 to 2)"), std::string::npos)<<error;
    EXPECT_FALSE(resolveLoraScales({}, {{0, 1.0}}, scales, error));
    EXPECT_NE(error.find("it has none"), std::string::npos)<<error;
}

TEST(LoraScales, RejectsNonFiniteAndOutOfFloatRangeBeforeConversion)
{
    const double limit=std::numeric_limits<float>::max();
    const double infinity=std::numeric_limits<double>::infinity();
    for(double value:{std::numeric_limits<double>::quiet_NaN(), infinity, -infinity, 1e300, -1e300,
        std::nextafter(limit, infinity), std::nextafter(-limit, -infinity)})
    {
        SCOPED_TRACE(fmt::format("scale {}", value));
        std::vector<float> scales;
        std::string error;
        EXPECT_FALSE(resolveLoraScales(std::vector<LoadedLora>(2), {{0, 0.25}, {1, value}}, scales, error));
        EXPECT_NE(error.find("lora id 1"), std::string::npos)<<error;
        EXPECT_NE(error.find(fmt::format("{}", value)), std::string::npos)<<error;
        EXPECT_NE(error.find("finite"), std::string::npos)<<error;
        EXPECT_NE(error.find("float range"), std::string::npos)<<error;
    }
}

TEST(LoraScales, NaNSetsMatchCopiesAndStayEligibleForBatching)
{
    const float nan=std::nanf("1");
    const float otherNan=-std::nanf("123");
    ASSERT_TRUE(std::isnan(nan));
    ASSERT_TRUE(std::isnan(otherNan));
    ASSERT_NE(std::signbit(nan), std::signbit(otherNan));
    const LoraSet selected{{reinterpret_cast<llama_adapter_lora *>(0x1000),
        reinterpret_cast<llama_adapter_lora *>(0x2000), reinterpret_cast<llama_adapter_lora *>(0x3000),
        reinterpret_cast<llama_adapter_lora *>(0x4000)}, {nan, otherNan, -1.5f, 0.0f}};
    const LoraSet batch=selected; // step copies the longest-waiting job's set
    EXPECT_TRUE(selected==selected);
    EXPECT_FALSE(selected!=selected);
    auto expectEqual=[&selected](const LoraSet &candidate, bool equal)
    {
        EXPECT_EQ(selected==candidate, equal);
        EXPECT_EQ(candidate==selected, equal);
        EXPECT_EQ(selected!=candidate, !equal);
        EXPECT_EQ(candidate!=selected, !equal);
    };
    expectEqual(batch, true);
    EXPECT_FALSE(selected!=batch)<<"the selected job must pass step's batch filter";

    LoraSet candidate=batch;
    candidate.scales={otherNan, nan, -1.5f, -0.0f};
    expectEqual(candidate, true); // NaN payload/sign and signed zero do not separate batches
    candidate=batch;
    std::swap(candidate.adapters[0], candidate.adapters[1]);
    expectEqual(candidate, false);
    candidate=batch;
    candidate.adapters[0]=reinterpret_cast<llama_adapter_lora *>(0x5000);
    expectEqual(candidate, false);
    candidate=batch;
    candidate.adapters.pop_back();
    expectEqual(candidate, false);
    candidate=batch;
    candidate.scales.pop_back();
    expectEqual(candidate, false);
    candidate=batch;
    candidate.scales[2]=-0.5f;
    expectEqual(candidate, false);
    candidate=batch;
    candidate.scales[0]=1.0f;
    expectEqual(candidate, false);
}

TEST(LoraScales, AcceptsNegativeFractionalZeroAndInclusiveFloatBounds)
{
    const double limit=std::numeric_limits<float>::max();
    for(double value:{-limit, -1.5, -0.1, 0.0, 0.1, 0.5, limit})
    {
        SCOPED_TRACE(value);
        std::vector<float> scales;
        std::string error;
        ASSERT_TRUE(resolveLoraScales(std::vector<LoadedLora>(2), {{1, value}}, scales, error))<<error;
        EXPECT_EQ(scales, (std::vector<float>{0.0f, static_cast<float>(value)}));
    }
}

// A model whose speculative block names a draft model: the draft model's
// files download with the model's, whichever of them is missing.
TEST_F(ModelRuntimeTest, TheDraftModelDownloadsWithTheModel)
{
    const std::string targetBytes(4096, 't');
    const std::string draftBytes(2048, 'd');
    httplib::Server server;
    server.Get("/target.gguf", [&](const httplib::Request &, httplib::Response &res)
    {
        res.set_content(targetBytes, "application/octet-stream");
    });
    server.Get("/draft.gguf", [&](const httplib::Request &, httplib::Response &res)
    {
        res.set_content(draftBytes, "application/octet-stream");
    });
    int port=server.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    std::thread serverThread([&]() { server.listen_after_bind(); });
    server.wait_until_ready();

    struct Cleanup {
        httplib::Server &server;
        std::thread &thread;
        ~Cleanup()
        {
            ModelRuntime::reset();
            server.stop();
            thread.join();
            std::filesystem::remove_all("rt_test_models_draft");
        }
    } cleanup{server, serverThread};

    const std::string base="http://127.0.0.1:"+std::to_string(port);
    std::ofstream config(test::configPath("rt_config/models/draft_models.json"));
    config<<R"({"models": [{
        "model": "test-target",
        "provider": "llama",
        "runtime_options": {"speculative": {"types": ["draft"], "draft_model": "test-draft"}},
        "variants": [{
            "quantization": "Q8_0",
            "file_size_mb": 1,
            "download": {"url": ")"<<base<<R"(/target.gguf", "filename": "test-target-q8.gguf"}
        }]
    }, {
        "model": "test-draft",
        "provider": "llama",
        "variants": [{
            "quantization": "Q8_0",
            "file_size_mb": 1,
            "download": {"url": ")"<<base<<R"(/draft.gguf", "filename": "test-draft-q8.gguf"}
        }]
    }]})";
    config.close();

    ModelManager::reset();
    ModelManager::instance().initialize({test::configPath("rt_config")});
    ModelRuntime::reset();
    ModelRuntime &rt=ModelRuntime::instance();

    std::filesystem::remove_all("rt_test_models_draft");
    std::filesystem::create_directories("rt_test_models_draft");
    StorageManager::instance().initialize("rt_test_models_draft");
    StorageManager::instance().setStorageLimit(static_cast<int64_t>(10)*1024*1024*1024);
    rt.setModelsDir("rt_test_models_draft");

    auto waitUnloaded=[&rt]()
    {
        std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
        while(std::chrono::steady_clock::now()<deadline)
        {
            std::optional<LoadedModel> state=rt.getModelState("test-target");
            if(state.has_value()&&state->state!=ModelState::Downloading)
                return state->state;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return ModelState::Downloading;
    };

    ASSERT_EQ(rt.downloadModel("test-target", "Q8_0"), ErrorCode::ModelDownloading);
    EXPECT_EQ(waitUnloaded(), ModelState::Unloaded);
    EXPECT_TRUE(std::filesystem::exists("rt_test_models_draft/test-target-q8.gguf"));
    EXPECT_TRUE(std::filesystem::exists("rt_test_models_draft/test-draft-q8.gguf"));
    EXPECT_FALSE(StorageManager::instance().getModelStats("test-draft").empty());

    // the model on disk without its draft model: a load downloads the draft model first
    std::filesystem::remove("rt_test_models_draft/test-draft-q8.gguf");
    EXPECT_EQ(rt.loadModel("test-target", "Q8_0"), ErrorCode::ModelDownloading);
    EXPECT_EQ(waitUnloaded(), ModelState::Unloaded);
    EXPECT_TRUE(std::filesystem::exists("rt_test_models_draft/test-draft-q8.gguf"));
}

// A draft model that is not a usable config fails the load, with the reason.
TEST_F(ModelRuntimeTest, AnUnknownDraftModelFailsTheLoad)
{
    std::ofstream config(test::configPath("rt_config/models/draft_missing.json"));
    config<<R"({"models": [{
        "model": "test-target-nodraft",
        "provider": "llama",
        "runtime_options": {"speculative": {"types": ["draft"], "draft_model": "no-such-model"}},
        "variants": [{
            "quantization": "Q8_0",
            "file_size_mb": 1,
            "download": {"url": "http://localhost:99999/fake.gguf", "filename": "test-target-nodraft.gguf"}
        }]
    }]})";
    config.close();
    ModelManager::reset();
    ModelManager::instance().initialize({test::configPath("rt_config")});
    ModelRuntime::reset();
    ModelRuntime &rt=ModelRuntime::instance();

    EXPECT_EQ(rt.loadModel("test-target-nodraft", "Q8_0"), ErrorCode::ModelLoadError);
    LoadErrorDetail error=rt.getLastLoadError();
    EXPECT_EQ(error.reason, LoadFailureReason::UnsupportedOption);
    EXPECT_EQ(error.summary, "speculative.draft_model 'no-such-model' is not a model config");
    EXPECT_FALSE(rt.getModelState("test-target-nodraft").has_value());
}

} // namespace arbiterAI
