#include "configTestSupport.h"
#include "arbiterAI/inferenceScheduler.h"
#include "arbiterAI/modelManager.h"
#include "arbiterAI/modelRuntime.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/chatBoundaryTemplates.h"
#include "arbiterAI/modelScheduling.h"
#include "arbiterAI/slotEngine.h"
#include "arbiterAI/llamaSampler.h"
#include "arbiterAI/providers/llama.h"
#include "routes.h"
#include "chatCompletionResponse.h"
#include "arbiterAI/telemetryCollector.h"
#include "arbiterAI/storageManager.h"

#include <gtest/gtest.h>
#include <gguf.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <future>
#include <fstream>
#include <limits>
#include <thread>

namespace arbiterAI
{

struct SchedulingTestAccess {
    static std::unique_lock<std::mutex> holdTemplate(const ChatFormat &format)
    {
        return std::unique_lock<std::mutex>(format.m_startMutex);
    }

    static void snapshotClock(std::function<InferenceProgress::Clock::time_point()> now)
    {
        InferenceScheduler::instance().m_snapshotNow=std::move(now);
    }

    static void vocabulary(SlotEngine &engine, llama_model *model) { engine.m_model=model; }

    static void runtimeSessionCache(SlotEngine &engine)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        engine.m_sessionCache=runtime.m_sessionCache;
    }

    static void leaveTokenizer(const std::shared_ptr<InferenceJob> &job)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        {
            std::lock_guard<std::mutex> lock(scheduler.m_tokenizerMutex);
            std::deque<std::shared_ptr<InferenceJob>> &jobs=scheduler.m_tokenizerQueue;
            jobs.erase(std::find(jobs.begin(), jobs.end(), job));
        }
        job->stage=InferenceStage::WaitingAccelerator;
    }

    static void handOff(AcceleratorQueue &queue, const std::shared_ptr<InferenceJob> &job)
    {
        leaveTokenizer(job);
        // These fixtures bypass tokenization but must model its ownership
        // boundary before entering the production handoff.
        job->modelLease=std::make_shared<ModelRuntime::ModelLease>();
        if(ModelRuntime::instance().acquireModel(job->request.model, *job->modelLease)==ErrorCode::Success)
            job->modelInfo=ModelManager::instance().getModelInfo(job->request.model).value_or(ModelInfo{});
        InferenceScheduler::instance().handOff(queue, job);
    }

    static void completeHanded(AcceleratorQueue &queue)
    {
        std::vector<std::pair<uint64_t, ErrorCode>> ended;
        {
            std::lock_guard<std::mutex> lock(queue.mutex);
            ended.swap(queue.ended);
        }
        for(const std::pair<uint64_t, ErrorCode> &end:ended)
            InferenceScheduler::instance().completeHanded(queue, end.first, end.second);
    }

    static void acceptWithoutWorkers()
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        std::lock_guard<std::mutex> lock(scheduler.m_tokenizerMutex);
        scheduler.m_running=true;
    }

    static std::unique_ptr<SlotEngine> engine(int slots, std::timed_mutex &gpu, const std::string &model,
        EngineDemand::Now now=EngineDemand::Clock::now)
    {
        std::unique_ptr<SlotEngine> result(new SlotEngine(slots, gpu, modelDemand(model)));
        result->m_demand=std::make_shared<EngineDemand>(modelDemand(model), slots, std::move(now));
        return result;
    }

    static std::shared_ptr<SlotJob> dequeue(SlotEngine &engine)
    {
        std::lock_guard<std::mutex> lock(engine.m_mutex);
        std::shared_ptr<SlotJob> job=engine.m_queue.front();
        engine.m_queue.pop_front();
        return job;
    }

    static bool withdraw(SlotEngine &engine, const SlotJob *job) { return engine.withdraw(job); }
    static void endQueued(const std::shared_ptr<SlotJob> &job, ErrorCode result)
    {
        SlotEngine::finishQueued(job, result);
    }

    static bool startOversized(SlotEngine &engine, const std::shared_ptr<SlotJob> &job)
    {
        return engine.start(engine.m_slots[0], job);
    }

    // No backend calls: model only the successful preparation's resulting slot.
    static void occupy(SlotEngine &engine, const std::shared_ptr<SlotJob> &job, int slot=0)
    {
        ASSERT_TRUE(engine.acquire(job));
        engine.m_slots[slot].job=job;
        engine.m_slots[slot].state=SlotEngine::SlotState::Prefill;
        engine.m_slots[slot].startTime=std::chrono::steady_clock::now();
    }

    static void release(SlotEngine &engine, ErrorCode result)
    {
        engine.finish(engine.m_slots[0], result);
    }

    static void phaseClock(SlotEngine &engine, EngineDemand::Now now)
    {
        engine.m_phaseNow=std::move(now);
    }

    // Backend-free seam at the successful prefill boundary, shared by decoded
    // prefill and already-prefilled prompts. No output counters are assigned.
    static void prefill(SlotEngine &engine, int prompt, int cached,
        std::chrono::steady_clock::time_point start, int id=0)
    {
        SlotEngine::Slot &slot=engine.m_slots[id];
        slot.startTime=start;
        slot.job->promptCells=prompt;
        slot.job->cachedCells=cached;
        engine.beginGeneration(slot);
    }

    static void releaseSlot(SlotEngine &engine, ErrorCode result, int id)
    {
        engine.finish(engine.m_slots[id], result);
    }

    static bool exclusive(SlotEngine &engine, const std::function<void()> &task)
    {
        return engine.runExclusive(task);
    }

    static void failEmbedding(SlotEngine &engine, std::function<int32_t()> failure)
    {
        engine.m_backendFailureForTest=[failure=std::move(failure)](SlotEngine::BackendCall call)
        {
            return call==SlotEngine::BackendCall::Embedding?failure():0;
        };
    }

    static std::function<void()> takeExclusive(SlotEngine &engine)
    {
        std::unique_lock<std::mutex> lock(engine.m_mutex);
        engine.m_cv.wait(lock, [&]() { return !engine.m_tasks.empty(); });
        std::function<void()> task=std::move(engine.m_tasks.front());
        engine.m_tasks.pop_front();
        return task;
    }

    static std::string profile(SlotEngine &engine, const SlotJob &job)
    {
        return engine.schedulingProfile(job);
    }

    static void stopWorker(SlotEngine &engine)
    {
        engine.m_stopping=true;
        engine.workerLoop();
    }

    static void launchWorker(SlotEngine &engine)
    {
        engine.m_thread=std::thread(&SlotEngine::workerLoop, &engine);
    }

    static void launchTokenizer()
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        scheduler.m_tokenizerThread=std::thread(&InferenceScheduler::tokenizerLoop, &scheduler);
    }

    static void launchAccelerator(AcceleratorQueue &queue)
    {
        queue.running=true;
        queue.workerThread=std::thread(&InferenceScheduler::acceleratorLoop, &InferenceScheduler::instance(),
            std::ref(queue));
    }

    static void handOffWithoutEngine(const std::shared_ptr<InferenceJob> &job)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        {
            std::lock_guard<std::mutex> lock(scheduler.m_tokenizerMutex);
            scheduler.m_tokenizerQueue.clear();
        }
        AcceleratorQueue queue;
        job->stage=InferenceStage::WaitingAccelerator;
        scheduler.handOff(queue, job);
    }

    static bool queueEmpty(SlotEngine &engine)
    {
        std::lock_guard<std::mutex> lock(engine.m_mutex);
        return engine.m_queue.empty();
    }

    static void install(const std::string &model, const std::shared_ptr<SlotEngine> &engine)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        LoadedModel &entry=runtime.m_models[model];
        entry.modelName=model;
        entry.provider="llama";
        entry.state=ModelState::Loaded;
        entry.engine=engine;
    }

    static void ownResources(const std::string &model, llama_model *vocabulary,
        std::shared_ptr<ChatFormat> format)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        LoadedModel &entry=runtime.m_models.at(model);
        entry.llamaModel=vocabulary;
        entry.chatFormat=std::move(format);
        entry.variant="Q4_K_M";
        entry.contextSize=128;
        entry.requestedContextSize=128;
    }

    static void backingFile(const std::string &model, const std::string &path)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        runtime.m_models.at(model).backingFiles={path};
    }

    static void beforeTemplateRelease(const std::string &model, std::function<void()> pause)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::lock_guard<std::mutex> lock(runtime.m_mutex);
        auto &format=runtime.m_models.at(model).chatFormat;
        ChatFormat *borrowed=format.get();
        format=std::shared_ptr<ChatFormat>(borrowed, [owner=std::move(format), pause](ChatFormat *) mutable
        {
            pause();
            owner.reset();
        });
    }

    static bool removalLocksHeld()
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        std::unique_lock<std::mutex> load(runtime.m_loadMutex, std::try_to_lock);
        std::unique_lock<std::mutex> entries(runtime.m_mutex, std::try_to_lock);
        return !load.owns_lock()&&!entries.owns_lock();
    }

    static AcceleratorQueue &acceleratorWithoutWorker()
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        scheduler.m_accelerators.push_back(std::make_unique<AcceleratorQueue>());
        return *scheduler.m_accelerators.back();
    }

    static bool tokenizeNow(const std::shared_ptr<InferenceJob> &job)
    {
        leaveTokenizer(job);
        return InferenceScheduler::instance().tokenize(job);
    }

    static void handOffPrepared(AcceleratorQueue &queue, const std::shared_ptr<InferenceJob> &job)
    {
        {
            std::lock_guard<std::mutex> lock(queue.mutex);
            queue.jobs.erase(std::find(queue.jobs.begin(), queue.jobs.end(), job));
        }
        InferenceScheduler::instance().handOff(queue, job);
    }

    static bool stopped(const SlotEngine &engine) { return engine.m_stopping.load(); }

    static void publish(SlotEngine &engine) { engine.publishStatus(); }

    static void finishScheduler(const std::shared_ptr<InferenceJob> &job, ErrorCode result)
    {
        InferenceScheduler &scheduler=InferenceScheduler::instance();
        {
            std::lock_guard<std::mutex> lock(scheduler.m_tokenizerMutex);
            scheduler.m_tokenizerQueue.clear();
        }
        scheduler.finishJob(job, result);
    }
};

// Only a deadlock watchdog: assertions never depend on elapsed wall time.
template<typename Predicate>
bool rendezvous(Predicate ready)
{
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(!ready())
    {
        if(std::chrono::steady_clock::now()>=deadline)
            return false;
        std::this_thread::yield();
    }
    return true;
}

struct StopScheduler {
    ~StopScheduler() { InferenceScheduler::instance().shutdown(); }
};

// A generated vocabulary only: real sampler/preparation, no weights or decode.
std::unique_ptr<llama_model, decltype(&llama_model_free)> schedulingVocabulary(
    bool progress=false, bool byteFallback=false)
{
    std::unique_ptr<gguf_context, decltype(&gguf_free)> metadata(gguf_init_empty(), gguf_free);
    gguf_set_val_str(metadata.get(), "general.architecture", "llama");
    gguf_set_val_u32(metadata.get(), "llama.context_length", 128);
    gguf_set_val_u32(metadata.get(), "llama.embedding_length", 32);
    gguf_set_val_u32(metadata.get(), "llama.block_count", 1);
    gguf_set_val_u32(metadata.get(), "llama.feed_forward_length", 64);
    gguf_set_val_u32(metadata.get(), "llama.attention.head_count", 1);
    gguf_set_val_f32(metadata.get(), "llama.attention.layer_norm_rms_epsilon", 1e-5f);
    gguf_set_val_str(metadata.get(), "tokenizer.ggml.model", "llama");
    const char *tokens[]={"<unk>", "<s>", "</s>", "a", "b", "\n", "▁"};
    const float scores[]={0, 0, 0, 0, 0, 0, 0};
    const int32_t types[]={2, 3, 3, 1, 1, 1, 1};
    gguf_set_arr_str(metadata.get(), "tokenizer.ggml.tokens", tokens, 7);
    gguf_set_arr_data(metadata.get(), "tokenizer.ggml.scores", GGUF_TYPE_FLOAT32, scores, 7);
    gguf_set_arr_data(metadata.get(), "tokenizer.ggml.token_type", GGUF_TYPE_INT32, types, 7);
    if(progress)
    {
        const char *pieces[]={"<unk>", "<s>", "</s>", "a", "b", "\n", "▁",
            "\xE2", "\x82", "\xAC", "<think>a</think>b", "<|call|>", "<|return|>"};
        const float pieceScores[13]={};
        const int32_t pieceTypes[]={2, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1, 3, 3};
        gguf_set_arr_str(metadata.get(), "tokenizer.ggml.tokens", pieces, 13);
        gguf_set_arr_data(metadata.get(), "tokenizer.ggml.scores", GGUF_TYPE_FLOAT32, pieceScores, 13);
        gguf_set_arr_data(metadata.get(), "tokenizer.ggml.token_type", GGUF_TYPE_INT32, pieceTypes, 13);
    }
    if(byteFallback)
    {
        std::vector<std::string> pieces(tokens, tokens+7);
        for(int i=0; i<256; ++i)
        {
            char byte[7];
            std::snprintf(byte, sizeof(byte), "<0x%02X>", i);
            pieces.emplace_back(byte);
        }
        std::vector<const char *> pointers;
        for(const auto &piece:pieces)
            pointers.push_back(piece.c_str());
        std::vector<float> byteScores(pieces.size(), 0);
        std::vector<int32_t> byteTypes(types, types+7);
        byteTypes.resize(pieces.size(), 6); // SentencePiece byte fallback tokens
        gguf_set_arr_str(metadata.get(), "tokenizer.ggml.tokens", pointers.data(), pointers.size());
        gguf_set_arr_data(metadata.get(), "tokenizer.ggml.scores", GGUF_TYPE_FLOAT32,
            byteScores.data(), byteScores.size());
        gguf_set_arr_data(metadata.get(), "tokenizer.ggml.token_type", GGUF_TYPE_INT32,
            byteTypes.data(), byteTypes.size());
    }
    gguf_set_val_u32(metadata.get(), "tokenizer.ggml.bos_token_id", 1);
    gguf_set_val_u32(metadata.get(), "tokenizer.ggml.eos_token_id", 2);
    const std::string path=test::configPath("scheduling-vocabulary.gguf");
    if(!gguf_write_to_file(metadata.get(), path.c_str(), true))
        return {nullptr, llama_model_free};
    llama_model_params params=llama_model_default_params();
    ggml_backend_dev_t devices[]={nullptr};
    params.devices=devices;
    params.vocab_only=true;
    params.n_gpu_layers=0;
    std::unique_ptr<llama_model, decltype(&llama_model_free)> model(
        llama_model_load_from_file(path.c_str(), params), llama_model_free);
    std::filesystem::remove(path);
    return model;
}

// These regressions use a real vocabulary, template/parser and sampler, but no
// context, tensors, backend execution or external GGUF. The runtime owns them.
class RequestLifetimeRegressionTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        InferenceScheduler::instance().shutdown();
        ModelRuntime::reset();
        ModelManager::reset();
        std::string error;
        ASSERT_TRUE(ModelManager::instance().addModelFromJson({
            {"model", name}, {"provider", "llama"}, {"mode", "chat"}, {"ranking", 1},
            {"context_window", 128}, {"max_tokens", 8},
            {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
        }, error))<<error;
        auto vocabulary=schedulingVocabulary(false, true);
        ASSERT_TRUE(vocabulary);
        std::shared_ptr<ChatFormat> format=ChatFormat::create(vocabulary.get(), "", error);
        ASSERT_TRUE(format)<<error;
        modelIdentity=vocabulary.get();
        formatIdentity=format;
        engine=SchedulingTestAccess::engine(1, gpu, name);
        SchedulingTestAccess::vocabulary(*engine, vocabulary.get());
        SchedulingTestAccess::install(name, engine);
        SchedulingTestAccess::ownResources(name, vocabulary.release(), std::move(format));
        SchedulingTestAccess::acceptWithoutWorkers();
        queue=&SchedulingTestAccess::acceleratorWithoutWorker();
    }

    void TearDown() override
    {
        // Finish manually driven jobs before releasing accelerator storage.
        if(queue)
        {
            SchedulingTestAccess::stopWorker(*engine);
            SchedulingTestAccess::completeHanded(*queue);
            for(const auto &job:queue->jobs)
                SchedulingTestAccess::finishScheduler(job, ErrorCode::Cancelled);
        }
        InferenceScheduler::instance().shutdown();
        ModelRuntime::reset();
        engine.reset();
        ModelManager::reset();
    }

    std::shared_ptr<InferenceJob> prepare(bool streaming=false)
    {
        CompletionRequest request;
        request.model=name;
        request.messages={{"user", "a"}};
        request.max_tokens=8;
        request.cache_prompt=false;
        auto job=InferenceScheduler::instance().submit(request, streaming);
        if(!SchedulingTestAccess::tokenizeNow(job))
        {
            ADD_FAILURE()<<job->errorDetail;
            return nullptr;
        }
        EXPECT_EQ(job->stage.load(), InferenceStage::WaitingAccelerator);
        EXPECT_FALSE(job->tokens.empty());
        EXPECT_TRUE(job->chatSession);
        return job;
    }

    void expectSameLoad()
    {
        EXPECT_EQ(ModelRuntime::instance().getLlamaModel(name), modelIdentity);
        EXPECT_EQ(ModelRuntime::instance().getSlotEngine(name), engine);
        EXPECT_FALSE(formatIdentity.expired());
        EXPECT_FALSE(SchedulingTestAccess::stopped(*engine));
    }

    void checkBusyUnload(bool pinned)
    {
        ModelRuntime &runtime=ModelRuntime::instance();
        if(pinned)
            ASSERT_EQ(runtime.pinModel(name), ErrorCode::Success);
        ModelRuntime::ModelLease first;
        ModelRuntime::ModelLease second;
        ASSERT_EQ(runtime.acquireModel(name, first), ErrorCode::Success);
        ASSERT_EQ(runtime.acquireModel(name, second), ErrorCode::Success);
        EXPECT_EQ(runtime.unloadModel(name), ErrorCode::ServerOverloaded);
        expectSameLoad();
        EXPECT_EQ(runtime.getModelState(name)->state, ModelState::Loaded);
        EXPECT_EQ(runtime.getModelState(name)->pinned, pinned);
        first.reset();
        EXPECT_EQ(runtime.unloadModel(name), ErrorCode::ServerOverloaded);
        expectSameLoad();
        second.reset();
        // Ending a request must not perform the refused unload automatically.
        expectSameLoad();
        EXPECT_EQ(runtime.unloadModel(name), ErrorCode::Success);
        EXPECT_EQ(runtime.getModelState(name)->state, pinned?ModelState::Ready:ModelState::Unloaded);
    }

    CompletionRequest directRequest() const
    {
        CompletionRequest request;
        request.model=name;
        request.messages={{"user", "a"}};
        request.max_tokens=8;
        request.cache_prompt=false;
        return request;
    }

    ErrorCode direct(Llama &provider, const CompletionRequest &request, int mode)
    {
        if(mode==0)
        {
            CompletionResponse response;
            return provider.completion(request, *ModelManager::instance().getModelInfo(name), response);
        }
        if(mode==1)
            return provider.streamingCompletion(request, [](const std::string &) {});
        return provider.streamingCompletion(request, [](const std::string &) {}, []() {});
    }

    const std::string name="request-lifetime";
    std::timed_mutex gpu;
    std::shared_ptr<SlotEngine> engine;
    AcceleratorQueue *queue=nullptr;
    llama_model *modelIdentity=nullptr; // compare only; never dereference after a failing unload
    std::weak_ptr<ChatFormat> formatIdentity;
};

TEST_F(RequestLifetimeRegressionTest, ConfigRemovalFreesPinnedReadyVocabularyAndTemplate)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    ASSERT_EQ(runtime.pinModel(name), ErrorCode::Success);
    ASSERT_EQ(runtime.unloadModel(name), ErrorCode::Success);
    EXPECT_EQ(runtime.getModelState(name)->state, ModelState::Ready);
    EXPECT_EQ(runtime.getModelState(name)->llamaModel, modelIdentity);
    EXPECT_FALSE(formatIdentity.expired());
    ASSERT_EQ(runtime.removeModelConfig(name), ErrorCode::Success);
    EXPECT_EQ(runtime.getModelState(name)->state, ModelState::Unloaded);
    EXPECT_EQ(runtime.getModelState(name)->llamaModel, nullptr);
    EXPECT_TRUE(formatIdentity.expired());
    EXPECT_FALSE(ModelManager::instance().getModelInfo(name));
}

TEST_F(RequestLifetimeRegressionTest, FileRemovalRefusesPreparedParserAndFreesPinnedLoadOnRetry)
{
    StorageManager::reset();
    const std::filesystem::path directory=test::configPath("removal");
    StorageManager::instance().initialize(directory);
    struct ResetStorage { ~ResetStorage() { StorageManager::reset(); } } resetStorage;
    const std::filesystem::path file=std::filesystem::absolute(directory/"weights.gguf");
    std::ofstream(file)<<"backing vocabulary";
    StorageManager::instance().registerDownload(name, "Q4_K_M", "weights.gguf", 18);
    SchedulingTestAccess::backingFile(name, file.string());
    auto job=prepare();
    ASSERT_TRUE(job);
    std::weak_ptr<ChatSession> parser=job->chatSession;
    ASSERT_EQ(ModelRuntime::instance().pinModel(name), ErrorCode::Success);
    int64_t freed=-1;
    // Exercise the public storage entry point as well as the runtime operation.
    EXPECT_FALSE(StorageManager::instance().deleteModelFile(name, "Q4_K_M", freed));
    EXPECT_EQ(freed, 0);
    EXPECT_EQ(ModelRuntime::instance().deleteModelFiles(name, "Q4_K_M", freed), ErrorCode::ServerOverloaded);
    expectSameLoad();
    EXPECT_FALSE(parser.expired());
    EXPECT_TRUE(std::filesystem::exists(file));
    SchedulingTestAccess::finishScheduler(job, ErrorCode::Cancelled);
    EXPECT_TRUE(parser.expired());
    EXPECT_TRUE(job->complete.load()); // HTTP retains this job through retry.
    expectSameLoad();
    EXPECT_EQ(ModelRuntime::instance().deleteModelFiles(name, "Q4_K_M", freed), ErrorCode::Success);
    EXPECT_GT(freed, 0);
    EXPECT_FALSE(std::filesystem::exists(file));
    EXPECT_TRUE(formatIdentity.expired());
    EXPECT_EQ(ModelRuntime::instance().getLlamaModel(name), nullptr);
    EXPECT_TRUE(SchedulingTestAccess::stopped(*engine));
    EXPECT_EQ(ModelRuntime::instance().getModelState(name)->state, ModelState::Unloaded);
}

TEST_F(RequestLifetimeRegressionTest, RemovalExcludesAcquisitionAndLoadThroughResourceDestruction)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    std::promise<void> destroying;
    std::promise<void> continueDestruction;
    auto resume=continueDestruction.get_future().share();
    SchedulingTestAccess::beforeTemplateRelease(name, [&]()
    {
        destroying.set_value();
        resume.wait();
    });
    auto removal=std::async(std::launch::async, [&]() { return runtime.removeModelConfig(name); });
    destroying.get_future().wait();
    EXPECT_TRUE(SchedulingTestAccess::removalLocksHeld());
    EXPECT_FALSE(formatIdentity.expired()); // Real model-bound template still exists.
    std::promise<void> acquiring;
    std::promise<void> loading;
    auto acquisition=std::async(std::launch::async, [&]()
    {
        acquiring.set_value();
        ModelRuntime::ModelLease lease;
        return runtime.acquireModel(name, lease);
    });
    auto load=std::async(std::launch::async, [&]()
    {
        loading.set_value();
        return runtime.loadModel(name);
    });
    acquiring.get_future().wait();
    loading.get_future().wait();
    EXPECT_EQ(acquisition.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    EXPECT_EQ(load.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    continueDestruction.set_value();
    EXPECT_EQ(removal.get(), ErrorCode::Success);
    EXPECT_EQ(acquisition.get(), ErrorCode::ModelNotLoaded);
    EXPECT_EQ(load.get(), ErrorCode::ModelNotFound);
    EXPECT_TRUE(formatIdentity.expired());
    EXPECT_EQ(runtime.getLlamaModel(name), nullptr);
}

TEST_F(RequestLifetimeRegressionTest, FileRemovalExcludesAcquisitionAndLoadThroughResourceDestruction)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    StorageManager::reset();
    const std::filesystem::path directory=test::configPath("removal-boundary");
    StorageManager::instance().initialize(directory);
    struct ResetStorage { ~ResetStorage() { StorageManager::reset(); } } resetStorage;
    const auto file=std::filesystem::absolute(directory/"weights.gguf");
    std::ofstream(file)<<"backing vocabulary";
    StorageManager::instance().registerDownload(name, "Q4_K_M", "weights.gguf", 18);
    SchedulingTestAccess::backingFile(name, file.string());
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(
        {{"model", "removal-contender"}, {"provider", "mock"}}, error))<<error;
    std::promise<void> destroying;
    std::promise<void> continueDestruction;
    auto resume=continueDestruction.get_future().share();
    SchedulingTestAccess::beforeTemplateRelease(name, [&]()
    {
        destroying.set_value();
        resume.wait();
    });
    int64_t freed=0;
    auto removal=std::async(std::launch::async, [&]() { return runtime.deleteModelFiles(name, "Q4_K_M", freed); });
    destroying.get_future().wait();
    EXPECT_TRUE(SchedulingTestAccess::removalLocksHeld());
    EXPECT_FALSE(formatIdentity.expired());
    EXPECT_TRUE(std::filesystem::exists(file)); // Backing bytes outlive the real template.
    std::promise<void> acquiring;
    std::promise<void> loading;
    auto acquisition=std::async(std::launch::async, [&]()
    {
        acquiring.set_value();
        ModelRuntime::ModelLease lease;
        return runtime.acquireModel(name, lease);
    });
    auto load=std::async(std::launch::async, [&]()
    {
        loading.set_value();
        // An unrelated model avoids requiring a backend/model asset after removal.
        return runtime.loadModel("removal-contender");
    });
    acquiring.get_future().wait();
    loading.get_future().wait();
    EXPECT_EQ(acquisition.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    EXPECT_EQ(load.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    continueDestruction.set_value();
    EXPECT_EQ(removal.get(), ErrorCode::Success);
    EXPECT_EQ(acquisition.get(), ErrorCode::ModelNotLoaded);
    EXPECT_EQ(load.get(), ErrorCode::Success);
    EXPECT_TRUE(formatIdentity.expired());
    EXPECT_FALSE(std::filesystem::exists(file));
    EXPECT_EQ(runtime.getLlamaModel(name), nullptr);
}

TEST_F(RequestLifetimeRegressionTest, DirectModesPinPreparationQueueAndCallbackRetirement)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    for(int mode=0; mode<3; ++mode)
    {
        SCOPED_TRACE(mode);
        Llama provider;
        CompletionRequest request=directRequest();
        auto hold=SchedulingTestAccess::holdTemplate(*formatIdentity.lock());
        auto result=std::async(std::launch::async, [&]() { return direct(provider, request, mode); });
        EXPECT_TRUE(rendezvous([&]() { return runtime.getModelLeaseCount(name)==1; }));
        EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
        if(runtime.getModelLeaseCount(name)>0)
            EXPECT_EQ(runtime.unloadModel(name), ErrorCode::ServerOverloaded);
        expectSameLoad();
        hold.unlock();
        ASSERT_TRUE(rendezvous([&]() { return !SchedulingTestAccess::queueEmpty(*engine); }));
        EXPECT_EQ(runtime.getModelLeaseCount(name), 1u);
        EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
        auto submitted=SchedulingTestAccess::dequeue(*engine);
        ASSERT_NE(submitted->sampler, nullptr); // a real vocabulary-dependent sampler
        SchedulingTestAccess::occupy(*engine, submitted);
        submitted->onStart();
        EXPECT_EQ(runtime.getActiveInferenceCount(), 1);
        std::promise<void> signalled, resume;
        auto signal=signalled.get_future();
        auto resumed=resume.get_future();
        auto notify=std::move(submitted->onFinish);
        submitted->onFinish=[&, notify=std::move(notify)](ErrorCode code)
        {
            notify(code);
            signalled.set_value();
            resumed.wait();
        };
        auto ending=std::async(std::launch::async, [&]()
        {
            SchedulingTestAccess::release(*engine, ErrorCode::Success);
        });
        signal.get();
        EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
        EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout)
            <<"completion notification must not release stack dependencies during its callback";
        EXPECT_EQ(runtime.getModelLeaseCount(name), 1u);
        if(runtime.getModelLeaseCount(name)>0)
            EXPECT_EQ(runtime.unloadModel(name), ErrorCode::ServerOverloaded);
        expectSameLoad();
        resume.set_value();
        ending.get();
        EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout)
            <<"the remaining engine-local job alias must retire before direct cleanup";
        submitted.reset();
        EXPECT_EQ(result.get(), ErrorCode::Success);
        EXPECT_EQ(runtime.getModelLeaseCount(name), 0u);
        EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    }
    EXPECT_EQ(runtime.unloadModel(name), ErrorCode::Success);
    EXPECT_TRUE(formatIdentity.expired());
}

TEST_F(RequestLifetimeRegressionTest, DirectModesBalanceOwnershipAndExecutionOnPreparationAndSubmitFailure)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    for(int mode=0; mode<3; ++mode)
    {
        SCOPED_TRACE(mode);
        Llama provider;
        CompletionRequest request=directRequest();
        request.min_p=2.0;
        EXPECT_EQ(direct(provider, request, mode), ErrorCode::InvalidRequest);
        EXPECT_EQ(runtime.getModelLeaseCount(name), 0u);
        EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
        EXPECT_TRUE(SchedulingTestAccess::queueEmpty(*engine));
    }
    SchedulingTestAccess::stopWorker(*engine);
    for(int mode=0; mode<3; ++mode)
    {
        SCOPED_TRACE(mode);
        Llama provider;
        EXPECT_EQ(direct(provider, directRequest(), mode), ErrorCode::ModelNotLoaded);
        EXPECT_EQ(runtime.getModelLeaseCount(name), 0u);
        EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    }
}

TEST_F(RequestLifetimeRegressionTest, EmbeddingPinsVocabularyQueueExecutionAndExclusiveRetirement)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    std::promise<void> entered, resume;
    auto entry=entered.get_future();
    auto resumed=resume.get_future();
    SchedulingTestAccess::failEmbedding(*engine, [&]()
    {
        entered.set_value();
        resumed.wait();
        return -1;
    });
    Llama provider;
    EmbeddingRequest request;
    request.model=name;
    request.input=std::string("a");
    EmbeddingResponse response;
    auto result=std::async(std::launch::async, [&]() { return provider.getEmbeddings(request, response); });
    std::function<void()> task=SchedulingTestAccess::takeExclusive(*engine);
    EXPECT_EQ(runtime.getModelLeaseCount(name), 1u);
    EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    if(runtime.getModelLeaseCount(name)>0)
        EXPECT_EQ(runtime.unloadModel(name), ErrorCode::ServerOverloaded);
    expectSameLoad();
    auto running=std::async(std::launch::async, [&]() { task(); });
    entry.get();
    EXPECT_EQ(runtime.getModelLeaseCount(name), 1u);
    EXPECT_EQ(runtime.getActiveInferenceCount(), 1);
    if(runtime.getModelLeaseCount(name)>0)
        EXPECT_EQ(runtime.unloadModel(name), ErrorCode::ServerOverloaded);
    expectSameLoad();
    resume.set_value();
    running.get();
    EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout)
        <<"the engine-local exclusive closure must retire before releasing its captured inputs";
    EXPECT_EQ(runtime.getModelLeaseCount(name), 1u);
    task=nullptr;
    EXPECT_EQ(result.get(), ErrorCode::GenerationError);
    EXPECT_EQ(runtime.getModelLeaseCount(name), 0u);
    EXPECT_TRUE(response.data.empty());
    EXPECT_EQ(runtime.unloadModel(name), ErrorCode::Success);
}

TEST_F(RequestLifetimeRegressionTest, ThinkingValidationPinsTemplateThroughCapabilityProbe)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    std::string error;
    std::shared_ptr<ChatFormat> reasoning=ChatFormat::create(modelIdentity, boundaryTemplates::Qwen3, error);
    ASSERT_TRUE(reasoning)<<error;
    formatIdentity=reasoning;
    SchedulingTestAccess::ownResources(name, modelIdentity, std::move(reasoning));
    Llama provider;
    CompletionRequest request=directRequest();
    request.enable_thinking=false;
    auto hold=SchedulingTestAccess::holdTemplate(*formatIdentity.lock());
    auto result=std::async(std::launch::async, [&]()
    {
        return provider.validateThinkingRequest(request, *ModelManager::instance().getModelInfo(name));
    });
    EXPECT_TRUE(rendezvous([&]() { return runtime.getModelLeaseCount(name)==1; }));
    EXPECT_EQ(runtime.getModelLeaseCount(name), 1u);
    EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    if(runtime.getModelLeaseCount(name)>0)
        EXPECT_EQ(runtime.unloadModel(name), ErrorCode::ServerOverloaded);
    expectSameLoad();
    hold.unlock();
    EXPECT_EQ(result.get(), ErrorCode::Success);
    EXPECT_EQ(runtime.getModelLeaseCount(name), 0u);
}

TEST_F(RequestLifetimeRegressionTest, GenerationHelperOwnsCapturedLoadUntilSamplerDestruction)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    ModelRuntime::ModelLease preparing;
    ASSERT_EQ(runtime.acquireModel(name, preparing), ErrorCode::Success);
    CompletionRequest request=directRequest();
    const ModelInfo info=*ModelManager::instance().getModelInfo(name);
    Llama provider;
    std::vector<int32_t> tokens;
    std::string prompt, result;
    std::shared_ptr<ChatSession> session;
    ASSERT_EQ(provider.tokenizePrompt(modelIdentity, request, info, std::nullopt, tokens, prompt, &session),
        ErrorCode::Success);
    std::shared_ptr<LlamaGeneration> generation;
    ASSERT_EQ(provider.prepareGeneration(*engine, request, info, tokens, std::nullopt, session.get(),
        result, nullptr, nullptr, nullptr, generation), ErrorCode::Success);
    ASSERT_NE(generation->sampler, nullptr);
    generation->sessionOwner=std::move(session);
    EXPECT_EQ(runtime.getModelLeaseCount(name), 2u);
    preparing.reset();
    EXPECT_EQ(runtime.getModelLeaseCount(name), 1u);
    if(runtime.getModelLeaseCount(name)>0)
        EXPECT_EQ(runtime.unloadModel(name), ErrorCode::ServerOverloaded);
    expectSameLoad();
    // Session and sampler destruction precede the generation's lease release.
    generation.reset();
    EXPECT_EQ(runtime.getModelLeaseCount(name), 0u);
    EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    EXPECT_EQ(runtime.unloadModel(name), ErrorCode::Success);
}

TEST_F(RequestLifetimeRegressionTest, DirectReplyFlushPinsSamplerAndLoadUntilCallbackReturns)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    CompletionRequest request=directRequest();
    ModelInfo info=*ModelManager::instance().getModelInfo(name);
    const std::vector<int32_t> tokens{3};
    Llama provider;
    std::promise<void> flushing, resume;
    auto flush=flushing.get_future();
    auto resumed=resume.get_future();
    std::string result;
    int prompt=0, generated=0;
    double promptMs=0, generatedMs=0;
    auto response=std::async(std::launch::async, [&]()
    {
        return provider.runInferenceWithTokens(*engine, request, info, tokens, std::nullopt, nullptr,
            result, prompt, generated, promptMs, generatedMs, [&](const ChatDelta &delta)
            {
                EXPECT_EQ(delta.content, std::string(1, '\xE2'));
                flushing.set_value();
                resumed.wait();
            });
    });
    ASSERT_TRUE(rendezvous([&]() { return !SchedulingTestAccess::queueEmpty(*engine); }));
    auto submitted=SchedulingTestAccess::dequeue(*engine);
    SchedulingTestAccess::occupy(*engine, submitted);
    submitted->onStart();
    // One incomplete UTF-8 byte: ReplyWriter must defer it until complete().
    ASSERT_FALSE(submitted->onToken(7+0xE2));
    EXPECT_EQ(flush.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    SchedulingTestAccess::release(*engine, ErrorCode::Success);
    submitted.reset();
    flush.get();
    EXPECT_EQ(runtime.getModelLeaseCount(name), 1u);
    EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    if(runtime.getModelLeaseCount(name)>0)
        EXPECT_EQ(runtime.unloadModel(name), ErrorCode::ServerOverloaded);
    expectSameLoad();
    resume.set_value();
    EXPECT_EQ(response.get(), ErrorCode::Success);
    EXPECT_EQ(generated, 1);
    EXPECT_EQ(runtime.getModelLeaseCount(name), 0u);
    EXPECT_EQ(runtime.unloadModel(name), ErrorCode::Success);
}

TEST_F(RequestLifetimeRegressionTest, TokenRunTimeoutAndStoppedEmbeddingReleaseOwnershipWithoutExecution)
{
    ModelRuntime &runtime=ModelRuntime::instance();
    CompletionRequest request=directRequest();
    const ModelInfo info=*ModelManager::instance().getModelInfo(name);
    Llama provider;
    const std::vector<int32_t> tokens{3};
    std::string result;
    int prompt=0, generated=0;
    double promptMs=0, generatedMs=0;
    EXPECT_EQ(provider.runInferenceWithTokens(*engine, request, info, tokens, std::nullopt, nullptr,
        result, prompt, generated, promptMs, generatedMs, nullptr, nullptr, nullptr, nullptr,
        std::chrono::milliseconds(1)), ErrorCode::ServerOverloaded);
    EXPECT_TRUE(SchedulingTestAccess::queueEmpty(*engine));
    EXPECT_EQ(runtime.getModelLeaseCount(name), 0u);
    EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
    SchedulingTestAccess::stopWorker(*engine);
    EmbeddingRequest embedding;
    embedding.model=name;
    embedding.input=std::string("a");
    EmbeddingResponse response;
    EXPECT_EQ(provider.getEmbeddings(embedding, response), ErrorCode::ModelNotLoaded);
    EXPECT_EQ(runtime.getModelLeaseCount(name), 0u);
    EXPECT_EQ(runtime.getActiveInferenceCount(), 0);
}

TEST_F(RequestLifetimeRegressionTest, UnpinnedUnloadRefusesTwoBorrowersUntilExplicitRetry)
{
    checkBusyUnload(false);
}

TEST_F(RequestLifetimeRegressionTest, PinnedUnloadRefusesTwoBorrowersUntilExplicitRetry)
{
    checkBusyUnload(true);
}

TEST_F(RequestLifetimeRegressionTest, TokenizedWaitingJobPreservesItsExactLoad)
{
    auto job=prepare();
    ASSERT_TRUE(job);
    ASSERT_FALSE(job->complete.load());
    EXPECT_EQ(ModelRuntime::instance().getActiveInferenceCount(), 0);
    EXPECT_EQ(ModelRuntime::instance().unloadModel(name), ErrorCode::ServerOverloaded);
    expectSameLoad();
    EXPECT_EQ(ModelRuntime::instance().getModelState(name)->state, ModelState::Loaded);
}

TEST_F(RequestLifetimeRegressionTest, FinalizationDestroysParserDespiteRetainedHttpJob)
{
    auto job=prepare(true);
    ASSERT_TRUE(job);
    std::weak_ptr<ChatSession> parser=job->chatSession;
    // Drive the existing failure/cancellation finalizer without a worker.
    SchedulingTestAccess::finishScheduler(job, ErrorCode::Cancelled);
    EXPECT_TRUE(job->complete.load());
    EXPECT_TRUE(job->channel->isDone());
    EXPECT_EQ(job->channel->getResult(), ErrorCode::Cancelled);
    EXPECT_TRUE(parser.expired())<<"HTTP retaining a completed job must not retain its parser";
    EXPECT_FALSE(job->chatSession);
}

TEST_F(RequestLifetimeRegressionTest, EngineCompletionSignalDoesNotEndDependentOwnership)
{
    auto job=prepare();
    ASSERT_TRUE(job);
    SchedulingTestAccess::handOffPrepared(*queue, job);
    ASSERT_EQ(queue->handed.size(), 1u)<<job->errorDetail;
    auto generation=queue->handed.front().generation;
    ASSERT_EQ(SchedulingTestAccess::dequeue(*engine), generation);
    SchedulingTestAccess::occupy(*engine, generation);
    generation->onStart();
    std::weak_ptr<LlamaGeneration> remaining=generation;
    std::promise<void> signalled;
    auto signal=signalled.get_future();
    std::promise<void> resume;
    auto resumed=resume.get_future();
    auto notify=std::move(generation->onFinish);
    generation->onFinish=[&, notify=std::move(notify)](ErrorCode code)
    {
        notify(code);
        signalled.set_value();
        resumed.wait();
    };
    generation.reset();
    std::thread engineTurn([&]() { SchedulingTestAccess::release(*engine, ErrorCode::Cancelled); });
    const auto ready=signal.wait_for(std::chrono::seconds(5));
    EXPECT_EQ(ready, std::future_status::ready);
    if(ready==std::future_status::ready)
    {
        SchedulingTestAccess::completeHanded(*queue);
        EXPECT_TRUE(queue->handed.empty());
        EXPECT_FALSE(remaining.expired())<<"the engine's finish frame still owns the sampler";
        const size_t leases=ModelRuntime::instance().getModelLeaseCount(name);
        EXPECT_EQ(leases, 1u)
            <<"protection ended while the engine's completion callback was still unwinding";
        // Keep a deliberately broken implementation from freeing the real
        // vocabulary while the sampler still borrows it during falsification.
        if(leases>0)
            EXPECT_EQ(ModelRuntime::instance().unloadModel(name), ErrorCode::ServerOverloaded);
        expectSameLoad();
    }
    resume.set_value();
    engineTurn.join();
    SchedulingTestAccess::completeHanded(*queue);
    EXPECT_TRUE(remaining.expired());
    EXPECT_EQ(ModelRuntime::instance().getModelLeaseCount(name), 0u);
}

TEST_F(RequestLifetimeRegressionTest, PreparationOwnsLoadWhileWaitingForTemplate)
{
    auto format=formatIdentity.lock();
    ASSERT_TRUE(format);
    auto templateLock=SchedulingTestAccess::holdTemplate(*format);
    CompletionRequest request;
    request.model=name;
    request.messages={{"user", "a"}};
    auto job=InferenceScheduler::instance().submit(request, false);
    std::promise<bool> prepared;
    auto result=prepared.get_future();
    std::thread tokenizer([&]() { prepared.set_value(SchedulingTestAccess::tokenizeNow(job)); });
    const bool acquired=rendezvous([&]() { return ModelRuntime::instance().getModelLeaseCount(name)==1; });
    EXPECT_TRUE(acquired);
    if(acquired)
    {
        EXPECT_EQ(ModelRuntime::instance().unloadModel(name), ErrorCode::ServerOverloaded);
        EXPECT_EQ(ModelRuntime::instance().loadModel(name, "", 64), ErrorCode::ServerOverloaded);
        EXPECT_EQ(ModelRuntime::instance().getActiveInferenceCount(), 0);
        expectSameLoad();
    }
    templateLock.unlock();
    tokenizer.join();
    EXPECT_TRUE(result.get());
    EXPECT_EQ(job->stage.load(), InferenceStage::WaitingAccelerator);
    EXPECT_FALSE(job->tokens.empty());
}

TEST_F(RequestLifetimeRegressionTest, EngineQueuePinsLoadAndCountsOnlySlotExecution)
{
    auto job=prepare();
    ASSERT_TRUE(job);
    SchedulingTestAccess::handOffPrepared(*queue, job);
    ASSERT_EQ(queue->handed.size(), 1u)<<job->errorDetail;
    EXPECT_EQ(ModelRuntime::instance().getActiveInferenceCount(), 0);
    EXPECT_EQ(ModelRuntime::instance().getModelLeaseCount(name), 1u);
    EXPECT_EQ(ModelRuntime::instance().unloadModel(name), ErrorCode::ServerOverloaded);
    expectSameLoad();
    auto generation=SchedulingTestAccess::dequeue(*engine);
    SchedulingTestAccess::occupy(*engine, generation);
    generation->onStart();
    EXPECT_EQ(ModelRuntime::instance().getActiveInferenceCount(), 1);
    SchedulingTestAccess::release(*engine, ErrorCode::Cancelled);
    EXPECT_EQ(ModelRuntime::instance().getActiveInferenceCount(), 0);
    generation.reset();
    SchedulingTestAccess::completeHanded(*queue);
    EXPECT_TRUE(job->complete.load());
    EXPECT_FALSE(job->modelLease);
    EXPECT_FALSE(job->chatSession);
    EXPECT_EQ(ModelRuntime::instance().getModelLeaseCount(name), 0u);
    EXPECT_EQ(ModelRuntime::instance().unloadModel(name), ErrorCode::Success);
}

TEST_F(RequestLifetimeRegressionTest, QueuedOwnershipHasNoSharedEngineBackReference)
{
    auto job=prepare();
    ASSERT_TRUE(job);
    SchedulingTestAccess::handOffPrepared(*queue, job);
    ASSERT_EQ(queue->handed.size(), 1u)<<job->errorDetail;
    EXPECT_EQ(job->modelLease->engine(), engine.get());
    // The fixture and runtime own the engine; its queued generation owns only
    // the counted lease, never an engine shared_ptr through that lease.
    EXPECT_EQ(engine.use_count(), 2);
    EXPECT_EQ(ModelRuntime::instance().getModelLeaseCount(name), 1u);
}

TEST_F(RequestLifetimeRegressionTest, FailedSubmissionReleasesPreparedDependencies)
{
    auto job=prepare(true);
    ASSERT_TRUE(job);
    std::weak_ptr<ChatSession> parser=job->chatSession;
    engine->stop();
    SchedulingTestAccess::handOffPrepared(*queue, job);
    EXPECT_TRUE(job->complete.load());
    EXPECT_TRUE(job->channel->isDone());
    EXPECT_EQ(job->result, ErrorCode::ModelNotLoaded);
    EXPECT_TRUE(queue->handed.empty());
    EXPECT_TRUE(parser.expired());
    EXPECT_FALSE(job->modelLease);
    EXPECT_EQ(ModelRuntime::instance().getModelLeaseCount(name), 0u);
    EXPECT_EQ(ModelRuntime::instance().getActiveInferenceCount(), 0);
}

TEST_F(RequestLifetimeRegressionTest, InvalidSamplerFinalizesPreparedOwnership)
{
    auto job=prepare(true);
    ASSERT_TRUE(job);
    std::weak_ptr<ChatSession> parser=job->chatSession;
    job->request.min_p=2.0;
    SchedulingTestAccess::handOffPrepared(*queue, job);
    EXPECT_TRUE(job->complete.load());
    EXPECT_EQ(job->result, ErrorCode::InvalidRequest);
    EXPECT_TRUE(parser.expired());
    EXPECT_FALSE(job->modelLease);
    EXPECT_EQ(ModelRuntime::instance().getModelLeaseCount(name), 0u);
    EXPECT_EQ(ModelRuntime::instance().getActiveInferenceCount(), 0);
}

TEST_F(RequestLifetimeRegressionTest, WaitingRequestUsesPreparationDefaultsAfterLiveUpdate)
{
    RuntimeOptions original;
    original.temperature=0.25f;
    original.reasoningBudget=16;
    ASSERT_EQ(ModelRuntime::instance().loadModel(name, "", 0, original, {}, true), ErrorCode::Success);
    auto job=prepare();
    ASSERT_TRUE(job);
    ASSERT_EQ(job->reasoningBudget, 16);
    RuntimeOptions updated=original;
    updated.temperature=0.75f;
    updated.reasoningBudget=32;
    ASSERT_EQ(ModelRuntime::instance().loadModel(name, "", 0, updated, {}, true), ErrorCode::Success);
    auto later=prepare();
    ASSERT_TRUE(later);
    EXPECT_EQ(later->reasoningBudget, 32);
    EXPECT_EQ(job->modelLease->resources().activeOptions.temperature, 0.25f);
    SchedulingTestAccess::handOffPrepared(*queue, job);
    ASSERT_EQ(queue->handed.size(), 1u)<<job->errorDetail;
    const std::string profile=queue->handed.front().generation->sampler->schedulingProfile();
    LlamaSampler expected(modelIdentity, job->request, original, job->chatSession.get(), job->reasoningBudget);
    ASSERT_TRUE(expected.valid())<<expected.error();
    ASSERT_FALSE(expected.schedulingProfile().empty());
    EXPECT_EQ(profile, expected.schedulingProfile());
    auto generation=SchedulingTestAccess::dequeue(*engine);
    SchedulingTestAccess::endQueued(generation, ErrorCode::Cancelled);
    generation.reset();
    SchedulingTestAccess::completeHanded(*queue);
}

TEST_F(RequestLifetimeRegressionTest, ShutdownFinalizesEngineQueuedJobDespiteRetainedHttpOwner)
{
    auto job=prepare(true);
    ASSERT_TRUE(job);
    std::weak_ptr<ChatSession> parser=job->chatSession;
    SchedulingTestAccess::launchAccelerator(*queue);
    const bool handed=rendezvous([&]() { return !SchedulingTestAccess::queueEmpty(*engine); });
    EXPECT_TRUE(handed);
    std::thread shutdown([]() { InferenceScheduler::instance().shutdown(); });
    EXPECT_TRUE(rendezvous([&]() { return job->cancelled.load(); }));
    // Let the actual engine thread consume the cancelled waiting job. No
    // context or decode is needed; it releases its last sampler owner there.
    SchedulingTestAccess::launchWorker(*engine);
    shutdown.join();
    queue=nullptr; // shutdown destroyed the accelerator storage
    EXPECT_TRUE(job->complete.load());
    EXPECT_EQ(job->result, ErrorCode::Cancelled);
    EXPECT_TRUE(job->channel->isDone());
    EXPECT_FALSE(job->modelLease);
    EXPECT_TRUE(rendezvous([&]() { return ModelRuntime::instance().getModelLeaseCount(name)==0; }));
    EXPECT_TRUE(parser.expired());
    EXPECT_EQ(ModelRuntime::instance().getActiveInferenceCount(), 0);
}

TEST(ModelSchedulingTest, MixedDemandTransfersCoherentlyAndModelsStayIndependent)
{
    std::shared_ptr<EngineDemand> engine=std::make_shared<EngineDemand>(modelDemand("mixed"), 4);
    std::shared_ptr<EngineDemand> other=std::make_shared<EngineDemand>(modelDemand("other"), 2);
    std::vector<std::shared_ptr<SchedulingRequest>> running;
    for(int i=0; i<4; ++i)
    {
        running.push_back(engine->accept());
        ASSERT_TRUE(running.back()->acquire());
    }
    std::shared_ptr<SchedulingRequest> scheduler=SchedulingRequest::accept("mixed");
    std::shared_ptr<SchedulingRequest> library=engine->accept();
    EXPECT_EQ(engine->snapshot().capacity, 4u);
    EXPECT_EQ(engine->snapshot().busySlots, 4u);
    EXPECT_EQ(engine->snapshot().waitingRequests, 2u);
    ASSERT_TRUE(scheduler->handOff(engine));
    EXPECT_EQ(engine->snapshot().waitingRequests, 2u);
    running.back()->finish();
    ASSERT_TRUE(scheduler->acquire());
    EXPECT_EQ(engine->snapshot().busySlots, 4u);
    EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
    EXPECT_EQ(other->snapshot().busySlots, 0u);
    EXPECT_EQ(other->snapshot().waitingRequests, 0u);
    library->cancelWaiting();
    EXPECT_FALSE(library->acquire());
    scheduler->cancelWaiting(); // Running work keeps its slot until release.
    EXPECT_EQ(engine->snapshot().busySlots, 4u);
    scheduler->finish();
    scheduler->finish();
    running.clear();
    EXPECT_EQ(engine->snapshot().busySlots, 0u);
    EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingTest, ReplacementEngineKeepsEarlyDemandAndExcludesOldEngineWork)
{
    std::shared_ptr<ModelDemand> model=modelDemand("reload");
    std::shared_ptr<EngineDemand> old=std::make_shared<EngineDemand>(model, 4);
    std::shared_ptr<SchedulingRequest> submitted=old->accept();
    std::shared_ptr<SchedulingRequest> early=SchedulingRequest::accept("reload");
    std::shared_ptr<EngineDemand> replacement=std::make_shared<EngineDemand>(model, 2);
    EXPECT_EQ(old->snapshot().waitingRequests, 2u);
    EXPECT_EQ(replacement->snapshot().capacity, 2u);
    EXPECT_EQ(replacement->snapshot().waitingRequests, 1u);
    submitted->finish();
    ASSERT_TRUE(early->handOff(replacement));
    EXPECT_EQ(old->snapshot().waitingRequests, 0u);
    EXPECT_EQ(replacement->snapshot().waitingRequests, 1u);
    early.reset();
    EXPECT_EQ(replacement->snapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingTest, EngineSubmissionTransitWithdrawalAndRejectionReleaseDemand)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(4, gpu, "transit");
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> library=std::make_shared<SlotJob>();
    library->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(library), ErrorCode::Success);
    EXPECT_EQ(library->jobId, 0u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
    std::shared_ptr<SlotJob> transit=SchedulingTestAccess::dequeue(*engine);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    SchedulingTestAccess::endQueued(transit, ErrorCode::Cancelled);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);

    std::shared_ptr<SlotJob> timeout=std::make_shared<SlotJob>();
    timeout->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(timeout), ErrorCode::Success);
    EXPECT_TRUE(SchedulingTestAccess::withdraw(*engine, timeout.get()));
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    EXPECT_FALSE(SchedulingTestAccess::withdraw(*engine, timeout.get()));

    std::shared_ptr<SlotJob> rejected=std::make_shared<SlotJob>();
    rejected->scheduling=SchedulingRequest::accept("transit");
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
    EXPECT_EQ(engine->submit(rejected), ErrorCode::InvalidRequest);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    engine->stop();
    rejected->promptTokens=&prompt;
    rejected->scheduling=SchedulingRequest::accept("transit");
    EXPECT_EQ(engine->submit(rejected), ErrorCode::ModelNotLoaded);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingTest, EnginePreparationFailureAndSlotReleaseFinishBeforeCallbacks)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "failure");
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    SchedulingTestAccess::dequeue(*engine);
    bool callback=false;
    job->onFinish=[&](ErrorCode result)
    {
        callback=true;
        EXPECT_EQ(result, ErrorCode::GenerationError);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
        EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    };
    EXPECT_FALSE(SchedulingTestAccess::startOversized(*engine, job));
    EXPECT_TRUE(callback);

    job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    SchedulingTestAccess::dequeue(*engine);
    SchedulingTestAccess::occupy(*engine, job);
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    SchedulingTestAccess::release(*engine, ErrorCode::GenerationError);
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingTest, LibraryJobCanBeSubmittedAgainAfterRelease)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "reuse");
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    SchedulingTestAccess::dequeue(*engine);
    SchedulingTestAccess::endQueued(job, ErrorCode::Cancelled);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
    EXPECT_TRUE(SchedulingTestAccess::withdraw(*engine, job.get()));
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingTest, SchedulerBothResponsePathsCountEarlyStagesAndCancelOrFinish)
{
    ModelManager::reset();
    std::string error;
    nlohmann::json config={
        {"model", "scheduler-demand"}, {"provider", "llama"}, {"ranking", 1},
        {"context_window", 4096}, {"max_tokens", 16},
        {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
    };
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    std::shared_ptr<EngineDemand> engine=std::make_shared<EngineDemand>(modelDemand("scheduler-demand"), 4);
    SchedulingTestAccess::acceptWithoutWorkers();
    StopScheduler cleanup;
    for(bool streaming:{false, true})
    {
        CompletionRequest request;
        request.model="scheduler-demand";
        request.max_tokens=1;
        std::shared_ptr<InferenceJob> job=InferenceScheduler::instance().submit(request, streaming);
        EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
        for(InferenceStage stage:{InferenceStage::Queued, InferenceStage::Tokenizing, InferenceStage::WaitingAccelerator})
        {
            job->stage=stage;
            EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
            EXPECT_EQ(engine->snapshot().busySlots, 0u);
        }
        InferenceScheduler::instance().cancel(job->id);
        EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
        SchedulingTestAccess::finishScheduler(job, ErrorCode::Cancelled);
        EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
        job=InferenceScheduler::instance().submit(request, streaming);
        EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
        SchedulingTestAccess::finishScheduler(job, ErrorCode::InvalidRequest);
        EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
    }
    ModelManager::reset();
}

TEST(ModelSchedulingTest, StoppedSchedulerRejectsWithoutDemandAndShutdownDrainsAcceptedWork)
{
    ModelManager::reset();
    std::string error;
    nlohmann::json config={
        {"model", "stopped-demand"}, {"provider", "llama"}, {"ranking", 1},
        {"context_window", 4096}, {"max_tokens", 16},
        {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
    };
    ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
    std::shared_ptr<EngineDemand> engine=std::make_shared<EngineDemand>(modelDemand("stopped-demand"), 4);
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    scheduler.shutdown();
    StopScheduler cleanup;
    for(bool streaming:{false, true})
    {
        CompletionRequest request;
        request.model="stopped-demand";
        request.max_tokens=1;
        std::shared_ptr<InferenceJob> rejected=scheduler.submit(request, streaming);
        EXPECT_TRUE(rejected->complete.load());
        EXPECT_EQ(rejected->result, ErrorCode::Cancelled);
        EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
        // Also clean up the pre-fix accepted request during the red run.
        SchedulingTestAccess::finishScheduler(rejected, ErrorCode::Cancelled);
        SchedulingTestAccess::acceptWithoutWorkers();
        std::shared_ptr<InferenceJob> accepted=scheduler.submit(request, streaming);
        EXPECT_FALSE(accepted->complete.load());
        EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
        scheduler.shutdown();
        EXPECT_TRUE(accepted->complete.load());
        EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
        EXPECT_TRUE(scheduler.getActiveJobs().empty());
    }
    ModelManager::reset();
}

TEST(ModelSchedulingTest, WorkerShutdownDrainsEngineDemandAndPreservesEarlierSchedulerWork)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "shutdown");
    std::shared_ptr<SchedulingRequest> early=SchedulingRequest::accept("shutdown");
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> running=std::make_shared<SlotJob>();
    running->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(running), ErrorCode::Success);
    SchedulingTestAccess::dequeue(*engine);
    SchedulingTestAccess::occupy(*engine, running);
    std::shared_ptr<SlotJob> waiting=std::make_shared<SlotJob>();
    waiting->promptTokens=&prompt;
    ASSERT_EQ(engine->submit(waiting), ErrorCode::Success);
    int ended=0;
    running->onFinish=waiting->onFinish=[&](ErrorCode code)
    {
        ++ended;
        EXPECT_EQ(code, ErrorCode::ModelNotLoaded);
    };
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 2u);
    SchedulingTestAccess::stopWorker(*engine);
    EXPECT_EQ(ended, 2);
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
    std::unique_ptr<SlotEngine> replacement=SchedulingTestAccess::engine(2, gpu, "shutdown");
    EXPECT_EQ(replacement->schedulingSnapshot().capacity, 2u);
    EXPECT_EQ(replacement->schedulingSnapshot().waitingRequests, 1u);
    early->cancelWaiting();
    EXPECT_EQ(replacement->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingLifecycleTest, BothSchedulerResponsePathsShareEngineOwnershipAndCancellation)
{
    ModelManager::reset();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({
        {"model", "handoff-paths"}, {"provider", "llama"}, {"ranking", 1},
        {"context_window", 4096}, {"max_tokens", 16},
        {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
    }, error))<<error;
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "handoff-paths");
    std::unique_ptr<SlotEngine> other=SchedulingTestAccess::engine(2, gpu, "handoff-other");
    SchedulingTestAccess::acceptWithoutWorkers();
    StopScheduler cleanup;
    std::vector<int32_t> prompt{1};
    for(bool streaming:{false, true})
    {
        CompletionRequest request;
        request.model="handoff-paths";
        request.max_tokens=1;
        std::shared_ptr<InferenceJob> job=InferenceScheduler::instance().submit(request, streaming);
        std::shared_ptr<SlotJob> generation=std::make_shared<SlotJob>();
        generation->promptTokens=&prompt;
        generation->jobId=job->id;
        generation->scheduling=job->scheduling;
        std::shared_ptr<SlotJob> library=std::make_shared<SlotJob>();
        library->promptTokens=&prompt;
        SchedulingTestAccess::leaveTokenizer(job);
        ASSERT_EQ(engine->submit(library), ErrorCode::Success);
        ASSERT_EQ(engine->submit(generation), ErrorCode::Success);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 2u);
        EXPECT_EQ(SchedulingTestAccess::dequeue(*engine), library);
        SchedulingTestAccess::occupy(*engine, library);
        EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
        SchedulingTestAccess::release(*engine, ErrorCode::Success);
        EXPECT_EQ(SchedulingTestAccess::dequeue(*engine), generation);
        SchedulingTestAccess::occupy(*engine, generation);
        InferenceScheduler::instance().cancel(job->id);
        // Cancellation of running work cannot advertise a free slot early.
        EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
        SchedulingTestAccess::release(*engine, ErrorCode::Cancelled);
        SchedulingTestAccess::finishScheduler(job, ErrorCode::Cancelled);
        EXPECT_TRUE(job->complete.load());
        EXPECT_EQ(job->result, ErrorCode::Cancelled);
        if(streaming)
        {
            EXPECT_TRUE(job->channel->isDone());
            EXPECT_EQ(job->channel->getResult(), ErrorCode::Cancelled);
        }
        EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);

        job=InferenceScheduler::instance().submit(request, streaming);
        generation=std::make_shared<SlotJob>();
        generation->promptTokens=&prompt;
        generation->scheduling=job->scheduling;
        InferenceScheduler::instance().cancel(job->id);
        EXPECT_EQ(engine->submit(generation), ErrorCode::Cancelled);
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
        SchedulingTestAccess::finishScheduler(job, ErrorCode::Cancelled);
        EXPECT_EQ(other->schedulingSnapshot().waitingRequests, 0u);
        EXPECT_EQ(other->schedulingSnapshot().busySlots, 0u);
    }
    ModelManager::reset();
}

TEST(ModelSchedulingLifecycleTest, ProductionHandoffTransfersDemandForBothResponsePaths)
{
    ModelRuntime::reset();
    std::unique_ptr<llama_model, decltype(&llama_model_free)> vocabulary=schedulingVocabulary();
    ASSERT_TRUE(vocabulary);
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({
        {"model", "production-handoff"}, {"provider", "llama"}, {"mode", "chat"}, {"ranking", 1},
        {"context_window", 128}, {"max_tokens", 8},
        {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
    }, error))<<error;
    std::timed_mutex gpu;
    std::shared_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "production-handoff");
    SchedulingTestAccess::vocabulary(*engine, vocabulary.get());
    SchedulingTestAccess::install("production-handoff", engine);
    struct ResetRuntime {
        ~ResetRuntime() { ModelRuntime::reset(); }
    } resetRuntime;
    SchedulingTestAccess::acceptWithoutWorkers();
    StopScheduler cleanup;
    AcceleratorQueue queue;
    for(bool streaming:{false, true})
    {
        for(ErrorCode result:{ErrorCode::Success, ErrorCode::Cancelled})
        {
            SCOPED_TRACE(streaming);
            SCOPED_TRACE(static_cast<int>(result));
            CompletionRequest request;
            request.model="production-handoff";
            request.max_tokens=8;
            request.cache_prompt=false;
            std::shared_ptr<InferenceJob> job=InferenceScheduler::instance().submit(request, streaming);
            job->tokens={3};
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
            SchedulingTestAccess::handOff(queue, job);
            ASSERT_EQ(queue.handed.size(), 1u)<<job->errorDetail;
            std::shared_ptr<LlamaGeneration> generation=queue.handed.front().generation;
            EXPECT_EQ(generation->scheduling, job->scheduling);
            EXPECT_EQ(generation->jobId, job->id);
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
            EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
            EXPECT_EQ(job->stage.load(), InferenceStage::WaitingAccelerator);

            std::shared_ptr<SlotJob> library=std::make_shared<SlotJob>();
            library->promptTokens=&job->tokens;
            EXPECT_EQ(engine->submit(library), ErrorCode::Success);
            EXPECT_EQ(library->jobId, 0u);
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 2u);
            EXPECT_EQ(SchedulingTestAccess::dequeue(*engine), generation);
            SchedulingTestAccess::occupy(*engine, generation);
            generation->onStart();
            EXPECT_EQ(job->stage.load(), InferenceStage::Inferring);
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
            EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
            if(result==ErrorCode::Cancelled)
            {
                InferenceScheduler::instance().cancel(job->id);
                EXPECT_TRUE(generation->shouldAbort());
                EXPECT_EQ(engine->schedulingSnapshot().busySlots, 1u);
            }
            else
                EXPECT_FALSE(generation->onToken(3));
            SchedulingTestAccess::release(*engine, result);
            EXPECT_FALSE(job->complete.load());
            SchedulingTestAccess::completeHanded(queue);
            EXPECT_TRUE(queue.handed.empty());
            EXPECT_TRUE(job->complete.load());
            EXPECT_EQ(job->result, result);
            if(result==ErrorCode::Success)
                EXPECT_EQ(job->reply.content, "a");
            if(streaming)
            {
                EXPECT_TRUE(job->channel->isDone());
                EXPECT_EQ(job->channel->getResult(), result);
                ChatDelta delta;
                std::string content;
                while(job->channel->pop(delta))
                    content+=delta.content;
                EXPECT_EQ(content, result==ErrorCode::Success?"a":"");
            }
            EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
            EXPECT_TRUE(SchedulingTestAccess::withdraw(*engine, library.get()));
            EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
        }
    }
}

class LiveInferenceProgressTest : public ::testing::TestWithParam<bool> {
protected:
    void SetUp() override
    {
        ModelRuntime::reset();
        vocabulary=schedulingVocabulary(true);
        ASSERT_TRUE(vocabulary);
        engine=SchedulingTestAccess::engine(2, gpu, "live-progress");
        SchedulingTestAccess::vocabulary(*engine, vocabulary.get());
        SchedulingTestAccess::phaseClock(*engine, [this]() { return now; });
        modelConfig={
            {"model", "live-progress"}, {"provider", "llama"}, {"mode", "chat"}, {"ranking", 1},
            {"api_format", ""}, {"context_window", 128}, {"max_tokens", 128},
            {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
        };
        std::string error;
        ASSERT_TRUE(ModelManager::instance().addModelFromJson(modelConfig, error))<<error;
        SchedulingTestAccess::install("live-progress", engine);
        SchedulingTestAccess::acceptWithoutWorkers();
    }

    void TearDown() override
    {
        // Drain held completions before scheduler shutdown releases queue storage.
        engine->stop();
        SchedulingTestAccess::completeHanded(queue);
        InferenceScheduler::instance().shutdown();
        ModelRuntime::reset();
        engine.reset();
    }

    std::shared_ptr<InferenceJob> submit(const std::string &format="", int maxTokens=128,
        const std::vector<std::string> &stops={})
    {
        CompletionRequest request;
        request.model="live-progress";
        modelConfig["api_format"]=format;
        std::string error;
        EXPECT_TRUE(ModelManager::instance().updateModelFromJson(modelConfig, error))<<error;
        request.max_tokens=maxTokens;
        request.cache_prompt=false;
        if(!stops.empty())
            request.stop=stops;
        std::shared_ptr<InferenceJob> job=InferenceScheduler::instance().submit(request, GetParam());
        job->tokens={3, 4, 3, 4};
        SchedulingTestAccess::handOff(queue, job);
        return job;
    }

    std::shared_ptr<LlamaGeneration> start(const std::shared_ptr<InferenceJob> &job, int slot=0)
    {
        std::shared_ptr<LlamaGeneration> generation;
        for(const HandedJob &handed:queue.handed)
            if(handed.job==job)
                generation=handed.generation;
        EXPECT_TRUE(generation)<<job->errorDetail;
        if(!generation)
            return {};
        EXPECT_EQ(SchedulingTestAccess::dequeue(*engine), generation);
        SchedulingTestAccess::occupy(*engine, generation, slot);
        generation->onStart();
        return generation;
    }

    int liveCount(uint64_t id)
    {
        for(const JobSnapshot &job:InferenceScheduler::instance().getActiveJobs())
            if(job.id==id)
                return job.completionTokens;
        return -1;
    }

    std::timed_mutex gpu;
    std::unique_ptr<llama_model, decltype(&llama_model_free)> vocabulary{nullptr, llama_model_free};
    std::shared_ptr<SlotEngine> engine;
    AcceleratorQueue queue;
    nlohmann::json modelConfig;
    InferenceProgress::Clock::time_point now{std::chrono::seconds(10)};
};

TEST_P(LiveInferenceProgressTest, CountsAccountedTokensDespiteBufferedOutputAndFinalFlush)
{
    const auto job=submit();
    const auto generation=start(job);
    ASSERT_TRUE(generation);
    SchedulingTestAccess::prefill(*engine, 4, 0, now-std::chrono::milliseconds(200));
    EXPECT_FALSE(generation->onToken(7)); // Incomplete UTF-8: no delta yet.
    EXPECT_EQ(liveCount(job->id), 1);
    EXPECT_FALSE(generation->onToken(8));
    EXPECT_EQ(liveCount(job->id), 2);
    EXPECT_FALSE(generation->onToken(9)); // Three counted tokens, one text delta.
    EXPECT_EQ(liveCount(job->id), 3);
    EXPECT_FALSE(generation->onToken(1)); // Suppressed control piece.
    EXPECT_EQ(liveCount(job->id), 3);
    EXPECT_FALSE(generation->onToken(7)); // Held text will flush after engine finish.
    EXPECT_EQ(liveCount(job->id), 4);
    EXPECT_TRUE(generation->onToken(2)); // Ordinary EOG is not counted.
    EXPECT_EQ(liveCount(job->id), 4);
    if(GetParam())
    {
        ChatDelta delta;
        ASSERT_TRUE(job->channel->pop(delta, std::chrono::milliseconds(0)));
        EXPECT_EQ(delta.content, "\xE2\x82\xAC");
        delta={};
        EXPECT_TRUE(job->channel->pop(delta, std::chrono::milliseconds(0)));
        EXPECT_TRUE(delta.empty());
    }
    now+=std::chrono::milliseconds(500);
    SchedulingTestAccess::release(*engine, ErrorCode::Success);
    EXPECT_EQ(liveCount(job->id), 4); // Held completion still visible.
    EXPECT_EQ(generation->completionTokens(), 4);
    SchedulingTestAccess::completeHanded(queue);
    EXPECT_EQ(job->progress->snapshot().completionTokens, 4);
    EXPECT_EQ(job->completionTokens.load(), 4);
    EXPECT_EQ(liveCount(job->id), -1);
    EXPECT_EQ(server::localChatCompletionAccounting(*job)["usage"]["completion_tokens"], 4);
    if(GetParam())
    {
        int promptTokens=0;
        int completionTokens=0;
        std::string finishReason;
        nlohmann::json timings;
        EXPECT_EQ(server::readLocalChatCompletionStreamResult(*job, promptTokens,
            completionTokens, finishReason, timings), ErrorCode::Success);
        EXPECT_EQ(completionTokens, 4);
        EXPECT_EQ(promptTokens, 4);
        ChatDelta tail;
        ASSERT_TRUE(job->channel->pop(tail, std::chrono::milliseconds(0)));
        EXPECT_EQ(tail.content, "\xE2");
        EXPECT_FALSE(job->channel->pop(tail, std::chrono::milliseconds(0)));
    }
    const auto stopped=submit("", 128, {"ab"});
    const auto stopGeneration=start(stopped);
    ASSERT_TRUE(stopGeneration);
    SchedulingTestAccess::prefill(*engine, 4, 0, now);
    EXPECT_FALSE(stopGeneration->onToken(3));
    EXPECT_TRUE(stopGeneration->onToken(4)); // Stop-string token still counts.
    EXPECT_EQ(liveCount(stopped->id), 2);
    EXPECT_TRUE(stopped->resultText.empty()); // Stop text stripped, usage retained.
    SchedulingTestAccess::release(*engine, ErrorCode::Success);
    SchedulingTestAccess::completeHanded(queue);
    EXPECT_EQ(stopped->completionTokens.load(), 2);
}

TEST_P(LiveInferenceProgressTest, PublishesAndFreezesMeasuredPhaseBoundaries)
{
    // Equal-cache is a lifecycle input, not a change to textPrefixReuse's
    // fresh-logit policy. The same beginGeneration handles both prefill paths.
    for(int cached:{0, 2, 4})
    {
        for(int duration:{0, 200})
        {
            for(int maxTokens:{0, 8})
            {
                SCOPED_TRACE(::testing::Message()<<cached<<"/"<<duration<<"/"<<maxTokens);
                const auto job=submit("", maxTokens);
                const auto waiting=job->progress->snapshot();
                EXPECT_FALSE(waiting.slotStarted);
                EXPECT_FALSE(waiting.promptFinished);
                EXPECT_FALSE(waiting.finished);
                const auto generation=start(job);
                ASSERT_TRUE(generation);
                std::optional<InferenceProgress::Snapshot> atFinish;
                const auto originalFinish=generation->onFinish;
                generation->onFinish=[&, progress=job->progress](ErrorCode result)
                {
                    atFinish=progress->snapshot();
                    originalFinish(result);
                };
                const auto prefill=job->progress->snapshot();
                EXPECT_TRUE(prefill.slotStarted);
                EXPECT_EQ(prefill.slotStart, job->inferenceStartTime);
                EXPECT_FALSE(prefill.promptFinished);
                SchedulingTestAccess::prefill(*engine, 4, cached, now-std::chrono::milliseconds(duration));
                const auto generating=job->progress->snapshot();
                EXPECT_TRUE(generating.promptFinished);
                EXPECT_EQ(generating.promptTokens, 4);
                EXPECT_EQ(generating.cachedPromptTokens, cached);
                EXPECT_DOUBLE_EQ(generating.promptTimeMs, duration);
                EXPECT_EQ(generating.generationStart, now);
                if(maxTokens>0)
                {
                    EXPECT_FALSE(generating.finished);
                    EXPECT_FALSE(generation->onToken(3));
                    now+=std::chrono::milliseconds(500);
                    SchedulingTestAccess::release(*engine, ErrorCode::Success);
                }
                const auto finished=job->progress->snapshot();
                ASSERT_TRUE(atFinish.has_value());
                EXPECT_TRUE(atFinish->finished);
                EXPECT_DOUBLE_EQ(atFinish->generationTimeMs, maxTokens>0?500:0);
                EXPECT_TRUE(finished.finished);
                EXPECT_DOUBLE_EQ(finished.generationTimeMs, maxTokens>0?500:0);
                now+=std::chrono::seconds(1);
                EXPECT_DOUBLE_EQ(job->progress->snapshot().generationTimeMs, finished.generationTimeMs);
                EXPECT_DOUBLE_EQ(generation->promptTimeMs, finished.promptTimeMs);
                EXPECT_DOUBLE_EQ(generation->generationTimeMs, finished.generationTimeMs);
                SchedulingTestAccess::completeHanded(queue);
                const auto accounting=server::localChatCompletionAccounting(*job);
                EXPECT_EQ(accounting["usage"]["completion_tokens"], finished.completionTokens);
                EXPECT_EQ(accounting["timings"]["prompt_per_second"],
                    InferenceStats::promptRate(finished.promptTokens, finished.cachedPromptTokens, finished.promptTimeMs));
                EXPECT_EQ(accounting["timings"]["predicted_per_second"],
                    finished.generationTimeMs>0?finished.completionTokens/(finished.generationTimeMs/1000):0);
                const auto history=TelemetryCollector::instance().getHistory(std::chrono::minutes(1));
                const auto stats=std::find_if(history.begin(), history.end(),
                    [&](const InferenceStats &item) { return item.jobId==job->id; });
                ASSERT_NE(stats, history.end());
                EXPECT_EQ(stats->completionTokens, finished.completionTokens);
                EXPECT_EQ(stats->promptTokens, finished.promptTokens);
                EXPECT_EQ(stats->cachedPromptTokens, finished.cachedPromptTokens);
                EXPECT_DOUBLE_EQ(stats->promptTimeMs, finished.promptTimeMs);
                EXPECT_DOUBLE_EQ(stats->generationTimeMs, finished.generationTimeMs);
                EXPECT_EQ(accounting["timings"]["prompt_per_second"], stats->promptTokensPerSecond);
                EXPECT_EQ(accounting["timings"]["predicted_per_second"], stats->generationTokensPerSecond);
            }
        }
    }
}

TEST_P(LiveInferenceProgressTest, IndependentJobsStayRemovedAfterTerminalCallbacksAndSlotReuse)
{
    for(ErrorCode result:{ErrorCode::Success, ErrorCode::GenerationError, ErrorCode::Cancelled})
    {
        SCOPED_TRACE(static_cast<int>(result));
        const auto waiting=submit();
        ASSERT_FALSE(queue.handed.empty());
        const auto queuedGeneration=queue.handed.back().generation;
        EXPECT_EQ(SchedulingTestAccess::dequeue(*engine), queuedGeneration);
        SchedulingTestAccess::endQueued(queuedGeneration, ErrorCode::Cancelled);
        const auto withdrawn=waiting->progress->snapshot();
        EXPECT_TRUE(withdrawn.finished);
        EXPECT_FALSE(withdrawn.slotStarted);
        EXPECT_FALSE(withdrawn.promptFinished);
        SchedulingTestAccess::completeHanded(queue);
        EXPECT_EQ(liveCount(waiting->id), -1);
        const auto first=submit();
        const auto second=submit();
        const auto firstGeneration=start(first);
        const auto secondGeneration=start(second, 1);
        ASSERT_TRUE(firstGeneration);
        ASSERT_TRUE(secondGeneration);
        SchedulingTestAccess::prefill(*engine, 4, 0, now);
        SchedulingTestAccess::prefill(*engine, 4, 2, now-std::chrono::milliseconds(100), 1);
        EXPECT_FALSE(firstGeneration->onToken(3));
        EXPECT_FALSE(secondGeneration->onToken(4));
        EXPECT_FALSE(secondGeneration->onToken(4));
        EXPECT_EQ(liveCount(first->id), 1);
        EXPECT_EQ(liveCount(second->id), 2);
        if(result==ErrorCode::Cancelled)
        {
            InferenceScheduler::instance().cancel(first->id);
            EXPECT_EQ(liveCount(first->id), -1);
        }
        const auto lateFinish=firstGeneration->onFinish;
        SchedulingTestAccess::release(*engine, result);
        SchedulingTestAccess::completeHanded(queue);
        EXPECT_EQ(liveCount(first->id), -1);
        const auto replacement=submit();
        const auto replacementGeneration=start(replacement);
        ASSERT_TRUE(replacementGeneration);
        SchedulingTestAccess::prefill(*engine, 4, 0, now);
        EXPECT_FALSE(replacementGeneration->onToken(3));
        lateFinish(result); // Duplicate completion retains its original job id.
        SchedulingTestAccess::completeHanded(queue);
        EXPECT_FALSE(firstGeneration->onToken(3)); // An old record is frozen.
        EXPECT_EQ(first->progress->snapshot().completionTokens, 1);
        EXPECT_EQ(liveCount(first->id), -1);
        EXPECT_EQ(liveCount(replacement->id), 1);
        EXPECT_EQ(liveCount(second->id), 2);
        EXPECT_EQ(second->progress->snapshot().cachedPromptTokens, 2);
        SchedulingTestAccess::release(*engine, ErrorCode::Success);
        SchedulingTestAccess::releaseSlot(*engine, ErrorCode::Success, 1);
        SchedulingTestAccess::completeHanded(queue);
        EXPECT_TRUE(InferenceScheduler::instance().getActiveJobs().empty());
        if(result==ErrorCode::Cancelled)
        {
            const auto history=TelemetryCollector::instance().getHistory(std::chrono::minutes(1));
            const auto cancelled=std::find_if(history.begin(), history.end(),
                [&](const InferenceStats &stats) { return stats.jobId==first->id; });
            ASSERT_NE(cancelled, history.end());
            EXPECT_TRUE(cancelled->cancelled);
            EXPECT_DOUBLE_EQ(cancelled->tokensPerSecond, 0);
            EXPECT_DOUBLE_EQ(cancelled->promptTokensPerSecond, 0);
            EXPECT_DOUBLE_EQ(cancelled->generationTokensPerSecond, 0);
        }
    }
}

TEST_P(LiveInferenceProgressTest, ParserAndHarmonyControlTokensShareFinalAccounting)
{
    for(const std::string &format:{"think_tags", "harmony"})
    {
        for(int endToken:{11, 12})
        {
            SCOPED_TRACE(format);
            SCOPED_TRACE(endToken);
            const auto job=submit(format);
            const auto generation=start(job);
            ASSERT_TRUE(generation);
            SchedulingTestAccess::prefill(*engine, 4, 0, now);
            EXPECT_FALSE(generation->onToken(10)); // One token may split reasoning/content.
            EXPECT_EQ(liveCount(job->id), 1);
            if(format=="harmony")
            {
                EXPECT_TRUE(generation->onToken(endToken));
                EXPECT_EQ(liveCount(job->id), 2);
            }
            else if(GetParam())
            {
                ChatDelta delta;
                ASSERT_TRUE(job->channel->pop(delta, std::chrono::milliseconds(0)));
                EXPECT_EQ(delta.reasoningContent, "a");
                EXPECT_EQ(delta.content, "b");
            }
            SchedulingTestAccess::release(*engine, ErrorCode::Success);
            const int count=job->progress->snapshot().completionTokens;
            EXPECT_EQ(generation->completionTokens(), count);
            SchedulingTestAccess::completeHanded(queue);
            EXPECT_EQ(server::localChatCompletionAccounting(*job)["usage"]["completion_tokens"], count);
        }
    }
}

TEST_P(LiveInferenceProgressTest, ConcurrentReadersSeeCoherentProductionProgress)
{
    const auto job=submit();
    const auto generation=start(job);
    ASSERT_TRUE(generation);
    EXPECT_FALSE(job->progress->snapshot().promptFinished);
    std::mutex barrierMutex;
    std::condition_variable barrier;
    int ready=0;
    int observed=0;
    bool stop=false;
    std::thread writer([&]()
    {
        SchedulingTestAccess::prefill(*engine, 4, 2, now-std::chrono::milliseconds(200));
        for(int i=1; i<=64; ++i)
        {
            generation->onToken(3);
            std::unique_lock<std::mutex> lock(barrierMutex);
            ready=i;
            barrier.notify_all();
            barrier.wait(lock, [&]() { return observed>=i||stop; });
            if(stop)
                break;
        }
    });
    for(int i=1; i<=64; ++i)
    {
        std::unique_lock<std::mutex> lock(barrierMutex);
        const bool reached=barrier.wait_for(lock, std::chrono::seconds(5), [&]() { return ready>=i; });
        EXPECT_TRUE(reached);
        if(!reached)
        {
            stop=true;
            barrier.notify_all();
            break;
        }
        const auto progress=job->progress->snapshot();
        EXPECT_TRUE(progress.slotStarted);
        EXPECT_TRUE(progress.promptFinished);
        EXPECT_EQ(progress.promptTokens, 4);
        EXPECT_EQ(progress.cachedPromptTokens, 2);
        EXPECT_DOUBLE_EQ(progress.promptTimeMs, 200);
        EXPECT_EQ(progress.generationStart, now);
        EXPECT_EQ(progress.completionTokens, i);
        EXPECT_EQ(liveCount(job->id), i);
        observed=i;
        barrier.notify_all();
    }
    writer.join();
    SchedulingTestAccess::release(*engine, ErrorCode::Success);
    SchedulingTestAccess::completeHanded(queue);
    EXPECT_EQ(job->completionTokens.load(), 64);
}

INSTANTIATE_TEST_SUITE_P(ResponseModes, LiveInferenceProgressTest, ::testing::Bool());

class JobsProgressHttpTest : public LiveInferenceProgressTest {
protected:
    void SetUp() override
    {
        LiveInferenceProgressTest::SetUp();
        SchedulingTestAccess::snapshotClock([this]() { return now; });
        server.new_task_queue=[]() { return new httplib::ThreadPool(2); };
        server::registerRoutes(server);
        port=server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        listener=std::thread([this]() { server.listen_after_bind(); });
        server.wait_until_ready();
    }

    void TearDown() override
    {
        server.stop();
        if(listener.joinable())
            listener.join();
        SchedulingTestAccess::snapshotClock(InferenceProgress::Clock::now);
        LiveInferenceProgressTest::TearDown();
    }

    nlohmann::json poll()
    {
        httplib::Client client("127.0.0.1", port);
        client.set_read_timeout(5);
        const auto response=client.Get("/api/scheduler/jobs");
        EXPECT_TRUE(response);
        if(!response)
            return nlohmann::json::array();
        EXPECT_EQ(response->status, 200);
        return nlohmann::json::parse(response->body);
    }

    nlohmann::json row(uint64_t id)
    {
        const auto jobs=poll();
        for(const auto &item:jobs)
        {
            if(item["id"]!=id)
                continue;
            const auto snapshots=InferenceScheduler::instance().getActiveJobs();
            const auto snapshot=std::find_if(snapshots.begin(), snapshots.end(),
                [id](const JobSnapshot &job) { return job.id==id; });
            EXPECT_NE(snapshot, snapshots.end());
            if(snapshot!=snapshots.end())
            {
                EXPECT_EQ(item["completion_tokens"], snapshot->completionTokens);
                EXPECT_EQ(item["elapsed_ms"], snapshot->elapsedMs);
                EXPECT_EQ(item["prompt_tokens_per_second"].is_number(), snapshot->promptTokensPerSecond.has_value());
                EXPECT_EQ(item["generation_tokens_per_second"].is_number(), snapshot->generationTokensPerSecond.has_value());
                EXPECT_EQ(item["latency_ms"].is_number(), snapshot->latencyMs.has_value());
                EXPECT_EQ(item.value("prompt_tokens_per_second", nlohmann::json()),
                    snapshot->promptTokensPerSecond?nlohmann::json(*snapshot->promptTokensPerSecond):nlohmann::json());
                EXPECT_EQ(item.value("generation_tokens_per_second", nlohmann::json()),
                    snapshot->generationTokensPerSecond?nlohmann::json(*snapshot->generationTokensPerSecond):nlohmann::json());
                EXPECT_EQ(item.value("latency_ms", nlohmann::json()),
                    snapshot->latencyMs?nlohmann::json(*snapshot->latencyMs):nlohmann::json());
            }
            return item;
        }
        ADD_FAILURE()<<"Missing active job "<<id;
        return nlohmann::json::object();
    }

    void unavailable(const nlohmann::json &item, bool latency=true)
    {
        for(const char *key:{"prompt_tokens_per_second", "generation_tokens_per_second", "latency_ms"})
        {
            EXPECT_TRUE(item.contains(key))<<key;
            if(latency||std::string(key)!="latency_ms")
                EXPECT_TRUE(item.value(key, nlohmann::json()).is_null())<<key<<": "<<item;
        }
    }

    server::RequestLimitsServer server;
    std::thread listener;
    int port=0;
};

TEST_P(JobsProgressHttpTest, SuccessivePollsUseMeasuredPhasesAndFrozenFinalRates)
{
    for(int cached:{0, 2, 4})
    {
        SCOPED_TRACE(cached);
        const auto job=submit();
        const auto generation=start(job);
        ASSERT_TRUE(generation);
        const auto slot=job->progress->snapshot().slotStart;
        now=slot;
        const double latency=std::chrono::duration<double, std::milli>(slot-job->submitTime).count();
        unavailable(row(job->id), false);
        EXPECT_EQ(row(job->id)["latency_ms"], latency);
        SchedulingTestAccess::prefill(*engine, 4, cached, now-std::chrono::milliseconds(200));
        EXPECT_EQ(row(job->id)["prompt_tokens_per_second"], (4-cached)/0.2);
        EXPECT_TRUE(row(job->id)["generation_tokens_per_second"].is_null());
        now-=std::chrono::milliseconds(1);
        EXPECT_TRUE(row(job->id)["generation_tokens_per_second"].is_null());
        now+=std::chrono::milliseconds(1);
        now+=std::chrono::milliseconds(250);
        EXPECT_EQ(row(job->id)["generation_tokens_per_second"], 0.0);
        EXPECT_FALSE(generation->onToken(7)); // Buffered UTF-8, still counted.
        auto item=row(job->id);
        EXPECT_EQ(item["completion_tokens"], 1);
        EXPECT_EQ(item["generation_tokens_per_second"], 4.0);
        EXPECT_EQ(item["streaming"], GetParam());
        now+=std::chrono::milliseconds(250);
        EXPECT_FALSE(generation->onToken(8));
        EXPECT_FALSE(generation->onToken(9));
        item=row(job->id);
        EXPECT_EQ(item["completion_tokens"], 3); // One delta, three accounted tokens.
        EXPECT_EQ(item["generation_tokens_per_second"], 6.0);
        EXPECT_EQ(item["prompt_tokens_per_second"], (4-cached)/0.2);
        EXPECT_EQ(item["latency_ms"], latency);
        EXPECT_EQ(item["elapsed_ms"],
            (std::chrono::duration<double, std::milli>(now-job->submitTime).count()));
        SchedulingTestAccess::release(*engine, ErrorCode::Success); // Completion held.
        now+=std::chrono::seconds(10);
        item=row(job->id);
        EXPECT_EQ(item["generation_tokens_per_second"], 6.0);
        EXPECT_EQ(item["prompt_tokens_per_second"], (4-cached)/0.2);
        EXPECT_EQ(item["latency_ms"], latency);
        SchedulingTestAccess::completeHanded(queue);
        EXPECT_TRUE(poll().empty());
        const auto accounting=server::localChatCompletionAccounting(*job);
        EXPECT_EQ(accounting["usage"]["completion_tokens"], item["completion_tokens"]);
        EXPECT_EQ(accounting["timings"]["prompt_per_second"], item["prompt_tokens_per_second"]);
        EXPECT_EQ(accounting["timings"]["predicted_per_second"], item["generation_tokens_per_second"]);
        const auto history=TelemetryCollector::instance().getHistory(std::chrono::minutes(1));
        const auto stats=std::find_if(history.begin(), history.end(),
            [&](const InferenceStats &value) { return value.jobId==job->id; });
        ASSERT_NE(stats, history.end());
        EXPECT_EQ(item["prompt_tokens_per_second"], stats->promptTokensPerSecond);
        EXPECT_EQ(item["generation_tokens_per_second"], stats->generationTokensPerSecond);
        EXPECT_EQ(item["latency_ms"], stats->latencyMs);
    }
}

TEST_P(JobsProgressHttpTest, AvailabilityDistinguishesUnknownInvalidAndMeasuredZero)
{
    CompletionRequest request;
    request.model="live-progress";
    const auto queued=InferenceScheduler::instance().submit(request, GetParam());
    unavailable(row(queued->id));
    queued->stage=InferenceStage::Tokenizing;
    unavailable(row(queued->id));
    SchedulingTestAccess::finishScheduler(queued, ErrorCode::Cancelled);
    EXPECT_TRUE(poll().empty());

    for(int duration:{0, 200})
    {
        for(int maxTokens:{0, 8})
        {
            SCOPED_TRACE(::testing::Message()<<duration<<"/"<<maxTokens);
            const auto job=submit("", maxTokens);
            unavailable(row(job->id));
            const auto generation=start(job);
            ASSERT_TRUE(generation);
            job->submitTime=job->progress->snapshot().slotStart;
            now=job->submitTime;
            unavailable(row(job->id), false);
            EXPECT_EQ(row(job->id)["latency_ms"], 0.0);
            SchedulingTestAccess::prefill(*engine, 4, 4, now-std::chrono::milliseconds(duration));
            now+=std::chrono::seconds(1);
            const auto item=row(job->id);
            if(duration>0)
                EXPECT_EQ(item["prompt_tokens_per_second"], 0.0);
            else
                EXPECT_TRUE(item["prompt_tokens_per_second"].is_null());
            if(maxTokens>0)
            {
                EXPECT_EQ(item["generation_tokens_per_second"], 0.0);
                SchedulingTestAccess::release(*engine, ErrorCode::Success);
            }
            else
                EXPECT_TRUE(item["generation_tokens_per_second"].is_null());
            SchedulingTestAccess::completeHanded(queue);
            EXPECT_TRUE(poll().empty());
        }
    }

    // Normal lifecycle produces finite, nonnegative durations. Exercise
    // defensive API guards without undefined conversions to clock ticks.
    struct Invalid {
        int prompt;
        int cached;
        double promptMs;
        double generationMs;
    };
    const double nan=std::numeric_limits<double>::quiet_NaN();
    const double infinity=std::numeric_limits<double>::infinity();
    const double tiny=std::numeric_limits<double>::denorm_min();
    for(const Invalid &invalid:std::vector<Invalid>{
        {4, 0, -1, -1}, {4, 0, nan, nan}, {4, 0, infinity, infinity},
        {4, 0, tiny, tiny}, {4, 5, 200, 0}, {4, -1, 200, 0}})
    {
        SCOPED_TRACE(::testing::Message()<<invalid.promptMs<<"/"<<invalid.generationMs<<"/"<<invalid.cached);
        const auto job=submit();
        const auto generation=start(job);
        ASSERT_TRUE(generation);
        now=job->progress->snapshot().slotStart;
        job->progress->beginGeneration(invalid.prompt, invalid.cached, invalid.promptMs, now);
        EXPECT_FALSE(generation->onToken(3));
        job->progress->finish(invalid.generationMs);
        const auto item=row(job->id);
        EXPECT_TRUE(item["prompt_tokens_per_second"].is_null());
        EXPECT_TRUE(item["generation_tokens_per_second"].is_null());
        EXPECT_GE(item["elapsed_ms"].get<double>(), 0.0);
        const auto submitTime=job->submitTime;
        job->submitTime=now+std::chrono::milliseconds(1);
        EXPECT_TRUE(row(job->id)["latency_ms"].is_null());
        EXPECT_EQ(row(job->id)["elapsed_ms"], 0.0);
        job->submitTime=submitTime;
        SchedulingTestAccess::release(*engine, ErrorCode::GenerationError);
        SchedulingTestAccess::completeHanded(queue);
    }
    InferenceScheduler::instance().shutdown();
    EXPECT_TRUE(poll().empty());
}

TEST_P(JobsProgressHttpTest, IndependentJobsAndTerminalFilteringSurviveHeldCompletions)
{
    for(ErrorCode result:{ErrorCode::Success, ErrorCode::GenerationError, ErrorCode::Cancelled})
    {
        SCOPED_TRACE(static_cast<int>(result));
        const auto first=submit();
        const auto second=submit();
        const auto firstGeneration=start(first);
        const auto secondGeneration=start(second, 1);
        ASSERT_TRUE(firstGeneration);
        ASSERT_TRUE(secondGeneration);
        now=second->progress->snapshot().slotStart;
        SchedulingTestAccess::prefill(*engine, 4, 0, now-std::chrono::milliseconds(200));
        SchedulingTestAccess::prefill(*engine, 4, 2, now-std::chrono::milliseconds(100), 1);
        EXPECT_FALSE(firstGeneration->onToken(3));
        EXPECT_FALSE(secondGeneration->onToken(7));
        EXPECT_FALSE(secondGeneration->onToken(8));
        const auto lateFinish=firstGeneration->onFinish;
        now+=std::chrono::milliseconds(500);
        EXPECT_EQ(row(first->id)["generation_tokens_per_second"], 2.0);
        EXPECT_EQ(row(second->id)["generation_tokens_per_second"], 4.0);
        if(result==ErrorCode::Cancelled)
        {
            InferenceScheduler::instance().cancel(first->id);
            ASSERT_EQ(poll().size(), 1u);
            EXPECT_EQ(poll()[0]["id"], second->id);
        }
        SchedulingTestAccess::release(*engine, result);
        SchedulingTestAccess::completeHanded(queue);
        ASSERT_EQ(poll().size(), 1u);
        EXPECT_EQ(row(second->id)["completion_tokens"], 2);
        now+=std::chrono::milliseconds(500);
        EXPECT_EQ(row(second->id)["generation_tokens_per_second"], 2.0);
        const auto replacement=submit();
        const auto replacementGeneration=start(replacement);
        ASSERT_TRUE(replacementGeneration);
        unavailable(row(replacement->id), false);
        SchedulingTestAccess::release(*engine, ErrorCode::GenerationError);
        unavailable(row(replacement->id), false); // Interrupted prefill has no rates.
        EXPECT_FALSE(firstGeneration->onToken(4));
        EXPECT_EQ(row(second->id)["completion_tokens"], 2);
        lateFinish(result); // Late completion cannot resurrect first.
        SchedulingTestAccess::completeHanded(queue);
        ASSERT_EQ(poll().size(), 1u);
        EXPECT_EQ(poll()[0]["id"], second->id);
        SchedulingTestAccess::releaseSlot(*engine, ErrorCode::Success, 1);
        SchedulingTestAccess::completeHanded(queue);
        EXPECT_TRUE(poll().empty());
        if(result==ErrorCode::Cancelled)
        {
            const auto history=TelemetryCollector::instance().getHistory(std::chrono::minutes(1));
            const auto stats=std::find_if(history.begin(), history.end(),
                [&](const InferenceStats &value) { return value.jobId==first->id; });
            ASSERT_NE(stats, history.end());
            EXPECT_DOUBLE_EQ(stats->promptTokensPerSecond, 0.0);
            EXPECT_DOUBLE_EQ(stats->generationTokensPerSecond, 0.0);
        }
    }
}

INSTANTIATE_TEST_SUITE_P(ResponseModes, JobsProgressHttpTest, ::testing::Bool());

TEST(ModelSchedulingLifecycleTest, RealWorkerKeepsPausedWaitingDemandUntilCancelled)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "paused-worker");
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
    job->promptTokens=&prompt;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> inspected{false};
    job->shouldAbort=[&]()
    {
        inspected=true;
        return cancelled.load();
    };
    std::promise<ErrorCode> ended;
    job->onFinish=[&](ErrorCode code)
    {
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
        EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
        ended.set_value(code);
    };
    ComputeGate::instance().close("worker admission rendezvous");
    EXPECT_EQ(engine->submit(job), ErrorCode::Success);
    SchedulingTestAccess::launchWorker(*engine);
    EXPECT_TRUE(rendezvous([&]() { return inspected.load(); }));
    // Admission now selects requests after the gate and compute lock open.
    EXPECT_FALSE(SchedulingTestAccess::queueEmpty(*engine));
    SchedulingSnapshot paused=engine->schedulingSnapshot();
    EXPECT_EQ(paused.waitingRequests, 1u);
    EXPECT_EQ(paused.busySlots, 0u);
    EXPECT_FALSE(paused.estimatedWaitMs.has_value());
    cancelled=true;
    ComputeGate::instance().open();
    std::future<ErrorCode> result=ended.get_future();
    EXPECT_EQ(result.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    engine->stop();
    EXPECT_EQ(result.get(), ErrorCode::Cancelled);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingLifecycleTest, TokenizerLoadFailureAndUnavailableHandoffReleaseAcceptedDemand)
{
    ModelRuntime::reset();
    ModelManager::reset();
    const nlohmann::json config={
        {"model", "scheduler-failures"}, {"provider", "llama"}, {"ranking", 1},
        {"context_window", 4096}, {"max_tokens", 16},
        {"variants", nlohmann::json::array({{{"quantization", "Q4_K_M"}, {"file_size_mb", 1}}})}
    };
    std::shared_ptr<EngineDemand> observed=std::make_shared<EngineDemand>(modelDemand("scheduler-failures"), 1);
    InferenceScheduler &scheduler=InferenceScheduler::instance();
    StopScheduler cleanup;
    for(bool streaming:{false, true})
    {
        std::string error;
        ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
        SchedulingTestAccess::acceptWithoutWorkers();
        CompletionRequest request;
        request.model="scheduler-failures";
        request.max_tokens=1;
        std::shared_ptr<InferenceJob> job=scheduler.submit(request, streaming);
        EXPECT_EQ(observed->snapshot().waitingRequests, 1u);
        // Disappear before the real tokenizer's load, without model/backend work.
        ASSERT_TRUE(ModelManager::instance().removeModel(request.model));
        SchedulingTestAccess::launchTokenizer();
        {
            std::unique_lock<std::mutex> lock(job->completionMutex);
            EXPECT_TRUE(job->completionCv.wait_for(lock, std::chrono::seconds(5),
                [&]() { return job->complete.load(); }));
        }
        scheduler.shutdown();
        EXPECT_EQ(job->result, ErrorCode::ModelNotFound);
        EXPECT_EQ(observed->snapshot().waitingRequests, 0u);
        EXPECT_EQ(observed->snapshot().busySlots, 0u);
        if(streaming)
        {
            EXPECT_TRUE(job->channel->isDone());
            EXPECT_EQ(job->channel->getResult(), ErrorCode::ModelNotFound);
        }

        ASSERT_TRUE(ModelManager::instance().addModelFromJson(config, error))<<error;
        SchedulingTestAccess::acceptWithoutWorkers();
        job=scheduler.submit(request, streaming);
        EXPECT_EQ(observed->snapshot().waitingRequests, 1u);
        SchedulingTestAccess::handOffWithoutEngine(job);
        EXPECT_TRUE(job->complete.load());
        EXPECT_EQ(job->result, ErrorCode::ModelNotLoaded);
        EXPECT_EQ(observed->snapshot().waitingRequests, 0u);
        scheduler.shutdown();
        ModelManager::reset();
    }
    ModelRuntime::reset();
}

TEST(ModelSchedulingLifecycleTest, RealWorkerAccountsComputeTransitAndPreparationFailures)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(4, gpu, "blocked-worker");
    std::vector<int32_t> prompt{1};
    std::atomic<int> ended{0};
    for(int i=0; i<2; ++i)
    {
        std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
        job->promptTokens=&prompt; // zero test context forces real start() rejection
        job->onFinish=[&](ErrorCode code)
        {
            EXPECT_EQ(code, ErrorCode::GenerationError);
            EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
            ++ended;
        };
        ASSERT_EQ(engine->submit(job), ErrorCode::Success);
    }
    gpu.lock();
    SchedulingTestAccess::launchWorker(*engine);
    // Spare slots would otherwise permit zero without history. Rendezvous on
    // the real worker observing the held compute mutex, not elapsed time.
    EXPECT_TRUE(rendezvous([&]() { return !engine->schedulingSnapshot().estimatedWaitMs.has_value(); }));
    EXPECT_FALSE(SchedulingTestAccess::queueEmpty(*engine));
    SchedulingSnapshot blocked=engine->schedulingSnapshot();
    EXPECT_EQ(blocked.capacity, 4u);
    EXPECT_EQ(blocked.busySlots, 0u);
    EXPECT_EQ(blocked.waitingRequests, 2u);
    EXPECT_FALSE(blocked.estimatedWaitMs.has_value());
    gpu.unlock();
    EXPECT_TRUE(rendezvous([&]() { return ended.load()==2; }));
    engine->stop();
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
}

TEST(ModelSchedulingLifecycleTest, DirectRunTimeoutAndCompletionReleaseDemandAndDetachCallbacks)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "run-lifecycle");
    std::vector<int32_t> prompt{1};
    SlotJob job;
    job.promptTokens=&prompt;
    std::future<ErrorCode> result=std::async(std::launch::async, [&]()
    {
        return engine->run(job, nullptr, std::chrono::milliseconds(1));
    });
    EXPECT_EQ(result.get(), ErrorCode::ServerOverloaded);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    EXPECT_EQ(engine->schedulingSnapshot().busySlots, 0u);
    EXPECT_FALSE(job.onStart);
    EXPECT_FALSE(job.onFinish);

    result=std::async(std::launch::async, [&]() { return engine->run(job); });
    const bool queued=rendezvous([&]() { return !SchedulingTestAccess::queueEmpty(*engine); });
    EXPECT_TRUE(queued);
    if(queued)
    {
        EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 1u);
        std::shared_ptr<SlotJob> submitted=SchedulingTestAccess::dequeue(*engine);
        SchedulingTestAccess::endQueued(submitted, ErrorCode::Cancelled);
    }
    EXPECT_EQ(result.get(), ErrorCode::Cancelled);
    EXPECT_EQ(engine->schedulingSnapshot().waitingRequests, 0u);
    EXPECT_FALSE(job.onStart);
    EXPECT_FALSE(job.onFinish);
}

TEST(ModelSchedulingLifecycleTest, ConcurrentHandoffAndAcquisitionSnapshotsConserveAcceptedDemand)
{
    constexpr uint64_t count=32;
    std::shared_ptr<EngineDemand> engine=std::make_shared<EngineDemand>(modelDemand("concurrent"), count);
    std::vector<std::shared_ptr<SchedulingRequest>> requests;
    for(uint64_t i=0; i<count; ++i)
        requests.push_back(SchedulingRequest::accept("concurrent"));
    std::promise<void> proceed;
    std::shared_future<void> ready=proceed.get_future().share();
    std::atomic<bool> acquired{false};
    std::thread worker([&]()
    {
        ready.wait();
        for(const std::shared_ptr<SchedulingRequest> &request:requests)
        {
            EXPECT_TRUE(request->handOff(engine));
            EXPECT_TRUE(request->acquire());
        }
        acquired=true;
    });
    EXPECT_EQ(engine->snapshot().waitingRequests, count);
    // Observe throughout both transitions; the final state is checked as well.
    size_t observations=0;
    proceed.set_value();
    do
    {
        SchedulingSnapshot snapshot=engine->snapshot();
        EXPECT_EQ(snapshot.capacity, count);
        EXPECT_LE(snapshot.busySlots, count);
        EXPECT_EQ(snapshot.busySlots+snapshot.waitingRequests, count);
        ++observations;
    } while(!acquired.load());
    worker.join();
    EXPECT_GT(observations, 0u);
    EXPECT_EQ(engine->snapshot().busySlots, count);
    EXPECT_EQ(engine->snapshot().waitingRequests, 0u);
    requests.clear();
    EXPECT_EQ(engine->snapshot().busySlots, 0u);
}

TEST(ModelSchedulingLifecycleTest, RuntimeSnapshotsCopyLiveGenerationAndUnloadOmitsScheduling)
{
    ModelRuntime::reset();
    ModelManager::reset();
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({
        {"model", "runtime-scheduling"}, {"provider", "llama"}, {"mode", "chat"},
        {"context_window", 4096}, {"max_tokens", 16}
    }, error))<<error;
    std::timed_mutex gpu;
    int64_t timeMs=0;
    auto now=[&]() { return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs)); };
    std::shared_ptr<SlotEngine> engine=SchedulingTestAccess::engine(1, gpu, "runtime-scheduling", now);
    SchedulingTestAccess::install("runtime-scheduling", engine);
    std::vector<int32_t> prompt{1};
    std::shared_ptr<SlotJob> active;
    for(int i=0; i<4; ++i)
    {
        active=std::make_shared<SlotJob>();
        active->promptTokens=&prompt;
        ASSERT_EQ(engine->submit(active), ErrorCode::Success);
        SchedulingTestAccess::dequeue(*engine);
        SchedulingTestAccess::occupy(*engine, active);
        if(i<3)
        {
            timeMs+=100;
            SchedulingTestAccess::release(*engine, ErrorCode::Success);
        }
    }
    std::shared_ptr<SchedulingRequest> early=SchedulingRequest::accept("runtime-scheduling");
    std::optional<LoadedModel> single=ModelRuntime::instance().getModelState("runtime-scheduling");
    std::vector<LoadedModel> all=ModelRuntime::instance().getModelStates();
    ASSERT_TRUE(single.has_value());
    ASSERT_TRUE(single->scheduling.has_value());
    ASSERT_EQ(all.size(), 1u);
    ASSERT_TRUE(all[0].scheduling.has_value());
    EXPECT_FALSE(single->engine);
    EXPECT_FALSE(all[0].engine);
    EXPECT_EQ(single->scheduling->capacity, 1u);
    EXPECT_EQ(single->scheduling->busySlots, 1u);
    EXPECT_EQ(single->scheduling->waitingRequests, 1u);
    EXPECT_EQ(single->scheduling->estimatedWaitMs, 100u);
    EXPECT_EQ(all[0].scheduling->capacity, 1u);
    EXPECT_EQ(all[0].scheduling->busySlots, 1u);
    EXPECT_EQ(all[0].scheduling->waitingRequests, 1u);
    EXPECT_EQ(all[0].scheduling->estimatedWaitMs, 100u);
    SchedulingTestAccess::stopWorker(*engine);
    EXPECT_EQ(ModelRuntime::instance().unloadModel("runtime-scheduling"), ErrorCode::Success);
    EXPECT_FALSE(ModelRuntime::instance().getModelState("runtime-scheduling")->scheduling.has_value());
    EXPECT_FALSE(ModelRuntime::instance().getModelStates()[0].scheduling.has_value());
    EXPECT_EQ(single->scheduling->busySlots, 1u); // earlier observations remain plain values

    std::shared_ptr<SlotEngine> replacement=SchedulingTestAccess::engine(2, gpu, "runtime-scheduling", now);
    SchedulingTestAccess::install("runtime-scheduling", replacement);
    std::optional<LoadedModel> reloaded=ModelRuntime::instance().getModelState("runtime-scheduling");
    ASSERT_TRUE(reloaded->scheduling.has_value());
    EXPECT_EQ(reloaded->scheduling->capacity, 2u);
    EXPECT_EQ(reloaded->scheduling->busySlots, 0u);
    EXPECT_EQ(reloaded->scheduling->waitingRequests, 1u);
    EXPECT_EQ(reloaded->scheduling->estimatedWaitMs, 0u);
    for(int i=0; i<2; ++i)
    {
        active=std::make_shared<SlotJob>();
        active->promptTokens=&prompt;
        ASSERT_EQ(replacement->submit(active), ErrorCode::Success);
        SchedulingTestAccess::dequeue(*replacement);
        SchedulingTestAccess::occupy(*replacement, active, i);
    }
    EXPECT_FALSE(ModelRuntime::instance().getModelState("runtime-scheduling")->scheduling->estimatedWaitMs.has_value());
    SchedulingTestAccess::stopWorker(*replacement);
    EXPECT_EQ(replacement->schedulingSnapshot().waitingRequests, 1u);
    early->cancelWaiting();
    EXPECT_EQ(replacement->schedulingSnapshot().waitingRequests, 0u);
    ModelRuntime::reset();
}

TEST(ModelSchedulingLifecycleTest, LiveEmbeddingEngineOmitsSchedulingAndPreservesLegacySlots)
{
    ModelRuntime::reset();
    ModelManager::reset();
    std::timed_mutex gpu;
    std::string error;
    ASSERT_TRUE(ModelManager::instance().addModelFromJson({
        {"model", "embedding-scheduling"}, {"provider", "llama"}, {"mode", "embedding"},
        {"context_window", 4096}, {"max_tokens", 16}
    }, error))<<error;
    std::shared_ptr<SlotEngine> engine=SchedulingTestAccess::engine(2, gpu, "embedding-scheduling");
    SchedulingTestAccess::install("embedding-scheduling", engine);
    SchedulingTestAccess::publish(*engine);

    const std::optional<LoadedModel> single=ModelRuntime::instance().getModelState("embedding-scheduling");
    const std::vector<LoadedModel> all=ModelRuntime::instance().getModelStates();
    ASSERT_TRUE(single.has_value());
    ASSERT_EQ(all.size(), 1u);
    for(const LoadedModel *snapshot:{&*single, &all[0]})
    {
        EXPECT_FALSE(snapshot->scheduling.has_value());
        EXPECT_FALSE(snapshot->engine);
        EXPECT_EQ(snapshot->slots.size(), 2u);
        const nlohmann::json json=server::loadedModelToJson(*snapshot);
        EXPECT_FALSE(json.contains("scheduling"));
        ASSERT_TRUE(json.contains("slots"));
        ASSERT_EQ(json.at("slots").size(), 2u);
        EXPECT_EQ(json.at("slots").at(0).at("state"), "idle");
        EXPECT_TRUE(json.at("slots").at(0).at("job_id").is_null());
        EXPECT_EQ(json.at("slots").at(0).at("tokens_used"), 0);
    }
    EXPECT_EQ(engine->schedulingSnapshot().capacity, 2u);
    ModelRuntime::reset();
    ModelManager::reset();
}

// A monotonic clock controlled by the test; no sleeping or backend timing.
class ModelSchedulingEstimatorTest : public ::testing::Test {
protected:
    int64_t timeMs=0;
    std::shared_ptr<EngineDemand> engine;

    void SetUp() override
    {
        ComputeGate::instance().open();
        engine=makeEngine("estimate", 1);
    }

    void TearDown() override { ComputeGate::instance().open(); }

    std::shared_ptr<EngineDemand> makeEngine(const std::string &model, uint64_t capacity)
    {
        return std::make_shared<EngineDemand>(modelDemand(model), capacity, [this]()
        {
            return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
        });
    }

    std::shared_ptr<SchedulingRequest> start(const std::string &profile="plain")
    {
        std::shared_ptr<SchedulingRequest> job=engine->accept(profile);
        EXPECT_TRUE(job->acquire());
        return job;
    }

    void train(int samples=3, int duration=100, bool success=true)
    {
        for(int i=0; i<samples; ++i)
        {
            std::shared_ptr<SchedulingRequest> job=start();
            timeMs+=duration;
            job->finish(success);
        }
    }
};

TEST_F(ModelSchedulingEstimatorTest, IdleColdAndEarlyStagesHaveDistinctMeaning)
{
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 0u);
    std::shared_ptr<SchedulingRequest> early=SchedulingRequest::accept("estimate");
    EXPECT_EQ(engine->snapshot().waitingRequests, 1u);
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 0u);
    std::shared_ptr<SchedulingRequest> running=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    std::shared_ptr<SchedulingRequest> queued=engine->accept("plain");
    EXPECT_EQ(engine->snapshot().waitingRequests, 2u);
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    queued->cancelWaiting();
    running->finish();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 0u);
    early->cancelWaiting();
    engine=makeEngine("zero-capacity", 0);
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
}

TEST_F(ModelSchedulingEstimatorTest, ParallelQueueSimulationAndLateActiveRequestsStayPositive)
{
    engine=makeEngine("parallel-estimate", 4);
    std::vector<std::shared_ptr<SchedulingRequest>> running;
    for(int i=0; i<4; ++i)
        running.push_back(start());
    timeMs+=100;
    for(const std::shared_ptr<SchedulingRequest> &job:running)
        job->finish(true);
    running.clear();
    for(int i=0; i<4; ++i)
        running.push_back(start());
    timeMs+=25;
    std::vector<std::shared_ptr<SchedulingRequest>> queued;
    for(int i=0; i<2; ++i)
        queued.push_back(engine->accept("plain"));
    SchedulingSnapshot snapshot=engine->snapshot();
    EXPECT_EQ(snapshot.capacity, 4u);
    EXPECT_EQ(snapshot.busySlots, 4u);
    EXPECT_EQ(snapshot.waitingRequests, 2u);
    EXPECT_EQ(snapshot.estimatedWaitMs, 75u);
    for(int i=0; i<2; ++i)
        queued.push_back(engine->accept("plain"));
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 175u);
    timeMs+=125; // age 150 > historical mean 100: residual floor is 25.
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 125u);
    queued.back()->cancelWaiting();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 25u);
    running.back()->finish();
    EXPECT_TRUE(queued.front()->acquire());
    EXPECT_EQ(engine->snapshot().busySlots, 4u);
    EXPECT_EQ(engine->snapshot().waitingRequests, 2u);
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 25u);
}

TEST_F(ModelSchedulingEstimatorTest, MinimumSuccessfulSamplesBoundAndFreshness)
{
    train(2, 10);
    train(3, 10, false); // failed/cancelled service is not a normal sample.
    std::shared_ptr<SchedulingRequest> active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    timeMs+=10;
    active->finish(true);
    active=start();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 10u);
    active->finish();
    train(40, 100); // all earlier durations must fall out of the 32-entry bound.
    active=start();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 100u);
    timeMs+=60001;
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    train(2, 100); // only two fresh samples remain.
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
}

TEST_F(ModelSchedulingEstimatorTest, PauseExclusiveContentionAndStopInvalidateService)
{
    ComputeGate::instance().close("idle admission paused");
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    ComputeGate::instance().open();
    train();
    std::shared_ptr<SchedulingRequest> active=start();
    ComputeGate::instance().close("deterministic estimator test");
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    ComputeGate::instance().open(); // no worker step/poll required during pause.
    timeMs+=100;
    active->finish(true);
    train(2);
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    timeMs+=100;
    active->finish(true);
    active=start();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 100u);
    engine->beginExclusive();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    engine->endExclusive();
    timeMs+=100;
    active->finish(true);
    train(2);
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    engine->computeBlocked(true);
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    engine->computeBlocked(false);
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 0u);
    // Gate can close between worker's waitOpen and slot acquisition.
    ComputeGate::instance().close("admission race");
    active=start();
    ComputeGate::instance().open();
    timeMs+=100;
    active->finish(true);
    train(2);
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    engine->stop();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
}

TEST_F(ModelSchedulingEstimatorTest, ProfilesBatchOccupancyAndReplacementRequireComparableHistory)
{
    train();
    std::shared_ptr<SchedulingRequest> active=start();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 100u);
    std::shared_ptr<SchedulingRequest> changed=engine->accept("different prompt or sampling settings");
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    changed->cancelWaiting();
    active->finish();
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    train();
    active=start(""); // unsupported cost profile invalidates historical settings.
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    train();
    std::shared_ptr<ModelDemand> model=modelDemand("estimate");
    engine=std::make_shared<EngineDemand>(model, 1, [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    active->finish();
    engine=makeEngine("mixed-cost-batch", 2);
    std::shared_ptr<SchedulingRequest> unsupported=start("");
    std::shared_ptr<SchedulingRequest> comparable=start();
    timeMs+=100;
    unsupported->finish();
    comparable->finish(true); // its service overlapped an unsupported cost profile.
    std::vector<std::shared_ptr<SchedulingRequest>> cleanBatch{start(), start()};
    timeMs+=100;
    for(const std::shared_ptr<SchedulingRequest> &job:cleanBatch)
        job->finish(true);
    cleanBatch={start(), start()};
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value()); // only two comparable samples.
    cleanBatch.clear();
    engine=makeEngine("batch-occupancy", 4);
    train(); // solo history cannot predict saturated continuous batching.
    std::vector<std::shared_ptr<SchedulingRequest>> batch;
    for(int i=0; i<4; ++i)
        batch.push_back(start());
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    batch.clear();
    engine=makeEngine("bounded-queue", 1);
    train();
    active=start();
    std::vector<std::shared_ptr<SchedulingRequest>> backlog;
    for(int i=0; i<257; ++i)
        backlog.push_back(engine->accept("plain"));
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    backlog.back()->cancelWaiting();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 25700u);
}

TEST_F(ModelSchedulingEstimatorTest, OtherEnginesInvalidateSharedComputeSamples)
{
    train();
    std::shared_ptr<SchedulingRequest> active=start();
    std::shared_ptr<EngineDemand> other=makeEngine("other-shared", 1);
    EXPECT_FALSE(other->snapshot().estimatedWaitMs.has_value());
    std::shared_ptr<SchedulingRequest> overlap=other->accept("plain");
    EXPECT_TRUE(overlap->acquire());
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    timeMs+=100;
    active->finish(true);
    overlap->finish(true); // started during contention, finishes after the other engine.
    // Train the second engine, whose acquisition observed the new overlap epoch.
    engine=other;
    train(2);
    active=start();
    EXPECT_FALSE(engine->snapshot().estimatedWaitMs.has_value());
    timeMs+=100;
    active->finish(true);
    active=start();
    EXPECT_EQ(engine->snapshot().estimatedWaitMs, 100u);
}

TEST_F(ModelSchedulingEstimatorTest, ActualEngineLifecycleSamplesLibraryAndSchedulerService)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "engine-service", [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    std::vector<int32_t> prompt{1, 2};
    std::shared_ptr<SlotJob> active;
    for(int i=0; i<4; ++i)
    {
        active=std::make_shared<SlotJob>();
        active->promptTokens=&prompt;
        if(i%2)
            active->scheduling=SchedulingRequest::accept("engine-service");
        ASSERT_EQ(local->submit(active), ErrorCode::Success);
        timeMs+=1000; // submission/queue time must never become slot-service time.
        EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active); // in transit still queued.
        if(i==3)
        {
            EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 100u);
            break;
        }
        SchedulingTestAccess::occupy(*local, active);
        timeMs+=100;
        SchedulingTestAccess::release(*local, ErrorCode::Success);
    }
    SchedulingTestAccess::occupy(*local, active);
    timeMs+=20;
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 80u);
    // A job can be removed from m_queue before slot acquisition; simulation keeps it.
    std::shared_ptr<SlotJob> transit=std::make_shared<SlotJob>();
    transit->promptTokens=&prompt;
    ASSERT_EQ(local->submit(transit), ErrorCode::Success);
    SchedulingTestAccess::dequeue(*local);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 180u);
    SchedulingTestAccess::endQueued(transit, ErrorCode::Cancelled);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 80u);
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);

    std::future<bool> exclusive=std::async(std::launch::async, [&]()
    {
        return SchedulingTestAccess::exclusive(*local, [&]()
        {
            EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
        });
    });
    std::function<void()> task=SchedulingTestAccess::takeExclusive(*local);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    task();
    task=nullptr; // runExclusive waits for its engine-local closure to retire.
    EXPECT_TRUE(exclusive.get());
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 0u);
    local->stop();
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
}

TEST_F(ModelSchedulingEstimatorTest, ActualRequestProfilesRejectUnmodelledCostsAndSettingsChanges)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "profiles");
    std::vector<int32_t> prompt{1, 2};
    SlotJob job;
    job.promptTokens=&prompt;
    const std::string plain=SchedulingTestAccess::profile(*local, job);
    ASSERT_FALSE(plain.empty());
    job.cachePrompt=true;
    EXPECT_TRUE(SchedulingTestAccess::profile(*local, job).empty());
    job.cachePrompt=false;
    job.lora.adapters.push_back(nullptr);
    EXPECT_TRUE(SchedulingTestAccess::profile(*local, job).empty());
    job.lora.adapters.clear();
    MultimodalPrompt multimodal;
    job.multimodal=&multimodal;
    EXPECT_TRUE(SchedulingTestAccess::profile(*local, job).empty());
    job.multimodal=nullptr;
    job.maxTokens=20;
    EXPECT_NE(SchedulingTestAccess::profile(*local, job), plain);
    job.maxTokens=0;
    prompt.push_back(3);
    EXPECT_NE(SchedulingTestAccess::profile(*local, job), plain);
}

TEST_F(ModelSchedulingEstimatorTest, ActualPrioritiesInvalidateMixedExecutionHistory)
{
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "priority-service", [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    std::vector<int32_t> prompt{1, 2};
    auto submit=[&](int32_t priority)
    {
        std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
        job->promptTokens=&prompt;
        job->priority=priority;
        EXPECT_EQ(local->submit(job), ErrorCode::Success);
        return job;
    };
    auto train=[&](int count)
    {
        for(int i=0; i<count; ++i)
        {
            std::shared_ptr<SlotJob> job=submit(7);
            EXPECT_EQ(SchedulingTestAccess::dequeue(*local), job);
            SchedulingTestAccess::occupy(*local, job);
            timeMs+=100;
            SchedulingTestAccess::release(*local, ErrorCode::Success);
        }
    };
    train(3);
    std::shared_ptr<SlotJob> active=submit(7);
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    timeMs+=20;
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 80u);
    std::shared_ptr<SlotJob> urgent=submit(-5);
    EXPECT_EQ(local->schedulingSnapshot().waitingRequests, 1u);
    EXPECT_EQ(local->schedulingSnapshot().busySlots, 1u);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    EXPECT_TRUE(SchedulingTestAccess::withdraw(*local, urgent.get()));
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    SchedulingTestAccess::release(*local, ErrorCode::Success);
    train(2);
    active=submit(7);
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
    train(1);
    active=submit(7);
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 100u);
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
}

TEST_F(ModelSchedulingEstimatorTest, LiveHostCacheChangesInvalidateExecutionHistory)
{
    ModelRuntime::reset();
    ModelRuntime &runtime=ModelRuntime::instance();
    std::timed_mutex gpu;
    std::shared_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "cache-service", [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    SchedulingTestAccess::runtimeSessionCache(*local);
    SchedulingTestAccess::install("cache-service", local);
    struct ResetRuntime {
        ~ResetRuntime() { ModelRuntime::reset(); }
    } resetRuntime;
    std::vector<int32_t> prompt{1, 2};
    auto submit=[&]()
    {
        std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
        job->promptTokens=&prompt;
        EXPECT_EQ(local->submit(job), ErrorCode::Success);
        return job;
    };
    auto train=[&](int count)
    {
        for(int i=0; i<count; ++i)
        {
            std::shared_ptr<SlotJob> job=submit();
            EXPECT_EQ(SchedulingTestAccess::dequeue(*local), job);
            SchedulingTestAccess::occupy(*local, job);
            timeMs+=100;
            SchedulingTestAccess::release(*local, ErrorCode::Success);
        }
    };
    train(3);
    std::shared_ptr<SlotJob> active=submit();
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 100u);
    // Enable and disable between polls and admissions: old and active samples
    // must remain invalid even though the setting is back to its original value.
    runtime.setSessionCacheRamCap(1024);
    runtime.setSessionCacheRamCap(0);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    timeMs+=100;
    SchedulingTestAccess::release(*local, ErrorCode::Success);
    train(2);
    active=submit();
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
    train(1);
    active=submit();
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 100u);
    runtime.setSessionCacheRamCap(0); // No change preserves comparable history.
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 100u);
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
    runtime.setSessionCacheRamCap(1024);
    train(3);
    active=submit();
    EXPECT_TRUE(SchedulingTestAccess::profile(*local, *active).empty());
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    EXPECT_EQ(local->schedulingSnapshot().busySlots, 1u);
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
}

TEST_F(ModelSchedulingEstimatorTest, QueuedBeforeHostCacheEnableCannotTrainSupportedHistory)
{
    ModelRuntime::reset();
    ModelRuntime &runtime=ModelRuntime::instance();
    std::timed_mutex gpu;
    std::shared_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "queued-cache-service", [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    SchedulingTestAccess::runtimeSessionCache(*local);
    SchedulingTestAccess::install("queued-cache-service", local);
    struct ResetRuntime {
        ~ResetRuntime() { ModelRuntime::reset(); }
    } resetRuntime;
    std::vector<int32_t> prompt{1, 2};
    std::vector<std::shared_ptr<SlotJob>> accepted;
    for(int i=0; i<4; ++i)
    {
        std::shared_ptr<SlotJob> job=std::make_shared<SlotJob>();
        job->promptTokens=&prompt;
        ASSERT_EQ(local->submit(job), ErrorCode::Success);
        accepted.push_back(job);
    }
    runtime.setSessionCacheRamCap(1024);
    EXPECT_TRUE(SchedulingTestAccess::profile(*local, *accepted.front()).empty());
    for(int i=0; i<3; ++i)
    {
        EXPECT_EQ(SchedulingTestAccess::dequeue(*local), accepted[i]);
        SchedulingTestAccess::occupy(*local, accepted[i]);
        EXPECT_EQ(local->schedulingSnapshot().waitingRequests, static_cast<uint64_t>(3-i));
        EXPECT_EQ(local->schedulingSnapshot().busySlots, 1u);
        timeMs+=100;
        SchedulingTestAccess::release(*local, ErrorCode::Success);
    }
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), accepted[3]);
    SchedulingTestAccess::occupy(*local, accepted[3]);
    const SchedulingSnapshot snapshot=local->schedulingSnapshot();
    EXPECT_EQ(snapshot.waitingRequests, 0u);
    EXPECT_EQ(snapshot.busySlots, 1u);
    EXPECT_FALSE(snapshot.estimatedWaitMs.has_value())
        <<"enabled host cache must keep delayed estimates unknown; got "<<snapshot.estimatedWaitMs.value_or(0);
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
    EXPECT_EQ(local->schedulingSnapshot().busySlots, 0u);
}

TEST_F(ModelSchedulingEstimatorTest, ProductionSamplerProfilesEnablePositiveServiceEstimate)
{
    std::unique_ptr<llama_model, decltype(&llama_model_free)> vocabulary=schedulingVocabulary();
    ASSERT_TRUE(vocabulary);
    std::timed_mutex gpu;
    std::unique_ptr<SlotEngine> local=SchedulingTestAccess::engine(1, gpu, "sampler-service", [this]()
    {
        return EngineDemand::Clock::time_point(std::chrono::milliseconds(timeMs));
    });
    SchedulingTestAccess::vocabulary(*local, vocabulary.get());
    CompletionRequest request;
    request.model="sampler-service";
    request.max_tokens=8;
    request.cache_prompt=false;
    request.temperature=0.5;
    ModelInfo info;
    info.maxOutputTokens=8;
    std::vector<int32_t> prompt{3};
    std::string output;
    Llama provider;
    LoadedModel resources; // This fixture owns its vocabulary directly, outside the runtime.
    resources.llamaModel=vocabulary.get();
    auto prepare=[&]()
    {
        std::shared_ptr<LlamaGeneration> generation;
        EXPECT_EQ(provider.prepareGeneration(*local, resources, request, info, prompt, std::nullopt, nullptr,
            output, nullptr, nullptr, nullptr, generation), ErrorCode::Success)<<provider.lastErrorDetail();
        return generation;
    };
    for(int i=0; i<3; ++i)
    {
        std::shared_ptr<LlamaGeneration> generation=prepare();
        ASSERT_TRUE(generation);
        ASSERT_TRUE(generation->sampler);
        EXPECT_TRUE(generation->sampler->valid());
        ASSERT_EQ(local->submit(generation), ErrorCode::Success);
        timeMs+=1000; // Only the controlled 100ms slot-service interval is a sample.
        EXPECT_EQ(SchedulingTestAccess::dequeue(*local), generation);
        SchedulingTestAccess::occupy(*local, generation);
        timeMs+=100;
        SchedulingTestAccess::release(*local, ErrorCode::Success);
    }
    std::shared_ptr<LlamaGeneration> active=prepare();
    ASSERT_TRUE(active);
    ASSERT_EQ(local->submit(active), ErrorCode::Success);
    EXPECT_EQ(SchedulingTestAccess::dequeue(*local), active);
    SchedulingTestAccess::occupy(*local, active);
    timeMs+=20;
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 80u);
    std::shared_ptr<LlamaGeneration> waiting=prepare();
    ASSERT_TRUE(waiting);
    ASSERT_EQ(local->submit(waiting), ErrorCode::Success);
    EXPECT_EQ(local->schedulingSnapshot().estimatedWaitMs, 180u);
    EXPECT_EQ(local->schedulingSnapshot().waitingRequests, 1u);
    EXPECT_TRUE(SchedulingTestAccess::withdraw(*local, waiting.get()));

    // The constructor's resolved sampling settings participate in comparability.
    request.temperature=0.9;
    std::shared_ptr<LlamaGeneration> changed=prepare();
    ASSERT_TRUE(changed);
    EXPECT_NE(SchedulingTestAccess::profile(*local, *active),
        SchedulingTestAccess::profile(*local, *changed));
    ASSERT_EQ(local->submit(changed), ErrorCode::Success);
    EXPECT_FALSE(local->schedulingSnapshot().estimatedWaitMs.has_value());
    EXPECT_TRUE(SchedulingTestAccess::withdraw(*local, changed.get()));
    SchedulingTestAccess::release(*local, ErrorCode::Cancelled);
    EXPECT_EQ(local->schedulingSnapshot().waitingRequests, 0u);
    EXPECT_EQ(local->schedulingSnapshot().busySlots, 0u);
}

} // namespace arbiterAI
