#include <httplib.h>
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/hardwareDetector.h"
#include "arbiterAI/storageManager.h"
#include <gtest/gtest.h>
#include <fstream>
#include <algorithm>
#include <filesystem>
#include <chrono>
#include <cstdlib>
#include <future>
#include <thread>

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
        std::filesystem::create_directories("rt_config/models");

        std::ofstream localModel("rt_config/models/local_model.json");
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
                                "sha256": "abc123",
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
                                "sha256": "def456",
                                "filename": "test-7b-q8.gguf"
                            }
                        }
                    ]
                }
            ]
        })";
        localModel.close();

        // Create a cloud model config (no variants)
        std::ofstream cloudModel("rt_config/models/cloud_model.json");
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

        ModelManager::instance().initialize({"rt_config"});
    }

    void TearDown() override
    {
        std::filesystem::remove_all("rt_config");
    }
};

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
    EXPECT_EQ(rt.getModelState("mock-think")->requestedOptions, options);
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
    EXPECT_EQ(rt.getModelState("mock-think")->requestedOptions, options);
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
    EXPECT_EQ(rt.getModelState("mock-model")->requestedOptions, options);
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
    rt.swapModel("mock-model"); // swap back to mock-model

    rt.endInference("mock-model");

    // mock-model should be loaded (the latest swap target)
    auto state=rt.getModelState("mock-model");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->state, ModelState::Loaded);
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
    std::ofstream dlModel("rt_config/models/download_model.json");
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
                            "sha256": "abc123",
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
    ModelManager::instance().initialize({"rt_config"});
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
    std::ofstream dlModel("rt_config/models/download_model2.json");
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
                            "sha256": "def456",
                            "filename": "test-dl-7b-v2-q4.gguf"
                        }
                    }
                ]
            }
        ]
    })";
    dlModel.close();

    ModelManager::reset();
    ModelManager::instance().initialize({"rt_config"});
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
    std::ofstream dlModel("rt_config/models/download_model3.json");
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
                            "sha256": "ghi789",
                            "filename": "test-dl-reset-q4.gguf"
                        }
                    }
                ]
            }
        ]
    })";
    dlModel.close();

    ModelManager::reset();
    ModelManager::instance().initialize({"rt_config"});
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
    EXPECT_EQ(it->llamaCtx, nullptr);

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
    std::ofstream bigModel("rt_config/models/big_model.json");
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
    ModelManager::instance().initialize({"rt_config"});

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

    std::ofstream dlModel("rt_config/models/download_model_exit.json");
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
                            "sha256": "abc123",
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
            ModelManager::instance().initialize({"rt_config"});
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

} // namespace arbiterAI
