#include <gtest/gtest.h>
#include "configTestSupport.h"
#include "loomVisionTestSupport.h"
#include "arbiterAI/computeGate.h"
#include "arbiterAI/providers/loom.h"
#include "arbiterAI/providers/loomController.h"
#include "arbiterAI/chatClient.h"
#include "arbiterAI/cacheManager.h"
#ifdef ARBITERAI_TEST_SERVER_ROUTES
#include "routes.h"
#endif

#include "arbiterAI/providers/loomOwner.h"
#include <adapter.h>

#include <chrono>
#include <fstream>
#include <stdexcept>
#include <vector>

using arbiterAI::ErrorCode;
using arbiterAI::detail::LoomBackend;
using arbiterAI::detail::LoomOwner;
using arbiterAI::detail::LoomResult;

namespace
{
arbiterAI::LoomBounds bounds()
{
    return {128, 1, 1, 1, 1, 1, 64};
}

struct Probe {
    std::mutex mutex;
    std::condition_variable wake;
    bool entered=false;
    bool release=false;
    bool block=true;
    bool failPrepare=false;
    bool failCall=false;
    int releaseFailures=0;
    int calls=0;
    int retirements=0;
    bool destroyed=false;
    std::vector<std::string> events;
};

class Backend : public LoomBackend
{
public:
    explicit Backend(std::shared_ptr<Probe> probe):m_probe(std::move(probe)) {}
    ~Backend() override { m_probe->destroyed=true; }
    LoomResult prepare() override
    {
        return m_probe->failPrepare ?
            LoomResult{ErrorCode::ModelLoadError, "injected preparation failure"} : LoomResult{};
    }
    LoomResult call(const std::string &input, const Output &output, const Cancel &cancel) override
    {
        {
            std::unique_lock<std::mutex> lock(m_probe->mutex);
            ++m_probe->calls;
            m_probe->events.push_back("begin:" + input);
            m_probe->entered=true;
            m_probe->wake.notify_all();
            m_probe->wake.wait(lock, [this] { return !m_probe->block || m_probe->release; });
        }
        if(output && !cancel())
        {
            output(input);
        }
        m_probe->events.push_back("collected:" + input);
        if(cancel())
        {
            return {ErrorCode::Cancelled, "injected safe-point cancellation"};
        }
        return m_probe->failCall ?
            LoomResult{ErrorCode::GenerationError, "injected terminal native failure", true} : LoomResult{};
    }
    LoomResult retire() override
    {
        ++m_probe->retirements;
        m_probe->events.push_back("retire");
        if(m_probe->releaseFailures-- > 0)
        {
            return {ErrorCode::GenerationError, "injected platform release failure"};
        }
        return {};
    }
private:
    std::shared_ptr<Probe> m_probe;
};

void entered(const std::shared_ptr<Probe> &probe)
{
    std::unique_lock<std::mutex> lock(probe->mutex);
    ASSERT_TRUE(probe->wake.wait_for(lock, std::chrono::seconds(5),
        [&probe] { return probe->entered; }));
}

void release(const std::shared_ptr<Probe> &probe)
{
    std::lock_guard<std::mutex> lock(probe->mutex);
    probe->release=true;
    probe->wake.notify_all();
}
}

TEST(LoomOwnerTests, BoundsQueueInputBytesAndFifo)
{
    std::shared_ptr<Probe> probe=std::make_shared<Probe>();
    LoomOwner owner(bounds(), std::make_unique<Backend>(probe));
    ASSERT_EQ(owner.ready().code, ErrorCode::Success);
    std::vector<std::string> output;
    std::future<LoomResult> first=owner.submit("one",
        [&output](const std::string &chunk) { output.push_back(chunk); });
    entered(probe);
    std::future<LoomResult> second=owner.submit("two",
        [&output](const std::string &chunk) { output.push_back(chunk); });
    EXPECT_EQ(owner.submit("three", {}).get().code, ErrorCode::ServerOverloaded);
    EXPECT_EQ(owner.snapshot().active, 1u);
    EXPECT_EQ(owner.snapshot().queued, 1u);
    EXPECT_EQ(owner.snapshot().inputBytes, 6u);
    EXPECT_FALSE(owner.snapshot().memory.managedPeakBytes.has_value());
    release(probe);
    EXPECT_EQ(first.get().code, ErrorCode::Success);
    EXPECT_EQ(second.get().code, ErrorCode::Success);
    EXPECT_EQ(output, (std::vector<std::string>{"one", "two"}));
    EXPECT_EQ(owner.submit(std::string(1024 * 1024 + 1, 'x'), {}).get().code,
        ErrorCode::ServerOverloaded);
    EXPECT_EQ(owner.close().code, ErrorCode::Success);
    EXPECT_EQ(owner.snapshot().inputBytes, 0u);
    EXPECT_EQ(probe->calls, 2);
}

TEST(LoomOwnerTests, ZeroQueueAndInvalidResidency)
{
    arbiterAI::LoomBounds limits=bounds();
    limits.maxQueue=0;
    std::shared_ptr<Probe> probe=std::make_shared<Probe>();
    LoomOwner owner(limits, std::make_unique<Backend>(probe));
    ASSERT_EQ(owner.ready().code, ErrorCode::Success);
    std::future<LoomResult> first=owner.submit("one", {});
    entered(probe);
    EXPECT_EQ(owner.submit("two", {}).get().code, ErrorCode::ServerOverloaded);
    release(probe);
    EXPECT_EQ(first.get().code, ErrorCode::Success);
    limits.maxResidentPackages=2;
    std::shared_ptr<Probe> invalidProbe=std::make_shared<Probe>();
    invalidProbe->block=false;
    LoomOwner invalid(limits, std::make_unique<Backend>(invalidProbe));
    EXPECT_EQ(invalid.ready().code, ErrorCode::InvalidRequest);
    EXPECT_EQ(invalid.submit("x", {}).get().code, ErrorCode::ModelNotLoaded);
}

TEST(LoomOwnerTests, ShutdownDrainsAndRetainsCallbackUntilCollection)
{
    std::shared_ptr<Probe> probe=std::make_shared<Probe>();
    LoomOwner owner(bounds(), std::make_unique<Backend>(probe));
    ASSERT_EQ(owner.ready().code, ErrorCode::Success);
    std::shared_ptr<int> lifetime=std::make_shared<int>(42);
    std::weak_ptr<int> borrowed=lifetime;
    std::future<LoomResult> first=owner.submit("one", [lifetime](const std::string &)
    {
        EXPECT_EQ(*lifetime, 42);
    });
    lifetime.reset();
    entered(probe);
    std::future<LoomResult> second=owner.submit("two", {});
    std::future<LoomResult> closing=std::async(std::launch::async, [&owner] { return owner.close(); });
    // Synchronize with the admission cut, independently of thread scheduling.
    for(int attempt=0; attempt < 5000 && owner.snapshot().accepting; ++attempt)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_FALSE(owner.snapshot().accepting);
    EXPECT_EQ(owner.submit("late", {}).get().code, ErrorCode::ModelNotLoaded);
    EXPECT_EQ(closing.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    EXPECT_FALSE(borrowed.expired());
    release(probe);
    EXPECT_EQ(first.get().code, ErrorCode::Success);
    EXPECT_EQ(second.get().code, ErrorCode::Success);
    EXPECT_EQ(closing.get().code, ErrorCode::Success);
    EXPECT_TRUE(borrowed.expired());
    EXPECT_TRUE(owner.snapshot().retired);
    EXPECT_EQ(probe->events, (std::vector<std::string>{
        "begin:one", "collected:one", "begin:two", "collected:two", "retire"}));
}

TEST(LoomOwnerTests, LoadAndReleaseFailuresPreserveOwnerForRetry)
{
    std::shared_ptr<Probe> probe=std::make_shared<Probe>();
    probe->failPrepare=true;
    probe->releaseFailures=1;
    {
        LoomOwner owner(bounds(), std::make_unique<Backend>(probe));
        const LoomResult ready=owner.ready();
        EXPECT_EQ(ready.code, ErrorCode::ModelLoadError);
        EXPECT_EQ(ready.diagnostic, "injected preparation failure");
        EXPECT_EQ(owner.submit("x", {}).get().code, ErrorCode::ModelNotLoaded);
        const LoomResult failed=owner.close();
        EXPECT_EQ(failed.code, ErrorCode::GenerationError);
        EXPECT_EQ(failed.diagnostic, "injected platform release failure");
        EXPECT_FALSE(owner.snapshot().retired);
        EXPECT_FALSE(probe->destroyed);
        EXPECT_EQ(owner.close().code, ErrorCode::Success);
        EXPECT_TRUE(owner.snapshot().retired);
        EXPECT_EQ(probe->retirements, 2);
        EXPECT_EQ(owner.close().code, ErrorCode::Success);
        EXPECT_EQ(probe->retirements, 2);
    }
    EXPECT_TRUE(probe->destroyed);
    EXPECT_EQ(probe->calls, 0);
}

TEST(LoomOwnerTests, CancellationCallbacksAndPartialFailure)
{
    std::shared_ptr<Probe> probe=std::make_shared<Probe>();
    probe->block=false;
    LoomOwner owner(bounds(), std::make_unique<Backend>(probe));
    ASSERT_EQ(owner.ready().code, ErrorCode::Success);
    const LoomResult callback=owner.submit("throwing", [](const std::string &)
    {
        throw std::runtime_error("user callback");
    }).get();
    EXPECT_EQ(callback.code, ErrorCode::GenerationError);
    EXPECT_EQ(callback.diagnostic, "Loom output callback failed");
    std::shared_ptr<std::atomic<bool>> cancelled=std::make_shared<std::atomic<bool>>(true);
    EXPECT_EQ(owner.submit("cancelled", {}, cancelled).get().code, ErrorCode::Cancelled);
    probe->failCall=true;
    std::string partial;
    const LoomResult failed=owner.submit("partial", [&partial, &owner](const std::string &chunk)
    {
        partial+=chunk;
        EXPECT_EQ(owner.close().code, ErrorCode::InvalidRequest);
        EXPECT_EQ(owner.submit("reentrant", {}).get().code, ErrorCode::InvalidRequest);
    }).get();
    EXPECT_EQ(partial, "partial");
    EXPECT_EQ(failed.code, ErrorCode::GenerationError);
    EXPECT_EQ(failed.diagnostic, "injected terminal native failure");
    EXPECT_FALSE(owner.snapshot().accepting);
    EXPECT_EQ(owner.close().code, ErrorCode::Success);
    EXPECT_EQ(probe->calls, 2);
    EXPECT_EQ(probe->events.back(), "retire");
}

TEST(LoomOwnerTests, MapsNativeErrorCategories)
{
    using arbiterAI::detail::loomNativeError;
    EXPECT_EQ(loomNativeError(ARBITER_LOOM_CAPACITY), ErrorCode::ServerOverloaded);
    EXPECT_EQ(loomNativeError(ARBITER_LOOM_CANCELLED), ErrorCode::Cancelled);
    EXPECT_EQ(loomNativeError(ARBITER_LOOM_FAILURE, true), ErrorCode::ModelLoadError);
    EXPECT_EQ(loomNativeError(ARBITER_LOOM_FAILURE), ErrorCode::GenerationError);
    EXPECT_EQ(loomNativeError(ARBITER_LOOM_UNSUPPORTED), ErrorCode::NotImplemented);
    EXPECT_EQ(loomNativeError(ARBITER_LOOM_INVALID), ErrorCode::InvalidRequest);
    EXPECT_EQ(loomNativeError(ARBITER_LOOM_OK), ErrorCode::Success);
}

TEST(LoomOwnerTests, CopiedDeclarationSurvivesFailedPreparation)
{
    arbiter_loom_session *session=nullptr;
    std::string declaration=R"({"name":"missing-definition"})";
    const arbiter_loom_session_options options={
        "xdna://0?columns=8", "/unused", declaration.c_str(), 1, 1, 128, 64 * 1024 * 1024};
    char error[512]={};
    ASSERT_EQ(arbiter_loom_session_allocate(&options, &session, error, sizeof(error)), ARBITER_LOOM_OK);
    declaration.assign(declaration.size(), 'x');
    EXPECT_EQ(arbiter_loom_session_prepare(session, error, sizeof(error)), ARBITER_LOOM_INVALID);
    EXPECT_NE(std::string(error).find("model requires 'definition' object"), std::string::npos) << error;
    EXPECT_EQ(arbiter_loom_session_release(&session, error, sizeof(error)), ARBITER_LOOM_OK);
    EXPECT_EQ(session, nullptr);
    EXPECT_EQ(arbiter_loom_session_release(&session, error, sizeof(error)), ARBITER_LOOM_OK);
    arbiter_loom_session_options invalid=options;
    invalid.workers=0;
    EXPECT_EQ(arbiter_loom_session_allocate(&invalid, &session, error, sizeof(error)), ARBITER_LOOM_INVALID);
    EXPECT_EQ(session, nullptr);
    arbiter_loom_session_release(&session, nullptr, 0);

    arbiterAI::LoomOptions nativeOptions;
    nativeOptions.device="xdna://0?columns=8";
    nativeOptions.packagePath="/unused";
    nativeOptions.bounds=bounds();
    LoomOwner failed(nativeOptions.bounds, arbiterAI::detail::makeLoomNativeBackend(
        nativeOptions, R"({"name":"missing-definition"})"));
    EXPECT_EQ(failed.ready().code, ErrorCode::InvalidRequest);
    EXPECT_FALSE(failed.snapshot().memory.managedPeakBytes.has_value());
    EXPECT_FALSE(failed.snapshot().memory.elasticBacking.has_value());
    EXPECT_EQ(failed.close().code, ErrorCode::Success);
}

TEST(LoomOwnerTests, CancellationWaitsForAcceptedBorrower)
{
    std::shared_ptr<Probe> probe=std::make_shared<Probe>();
    LoomOwner owner(bounds(), std::make_unique<Backend>(probe));
    ASSERT_EQ(owner.ready().code, ErrorCode::Success);
    std::shared_ptr<std::atomic<bool>> cancelled=std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<int> lifetime=std::make_shared<int>(7);
    std::weak_ptr<int> borrowed=lifetime;
    std::atomic<int> outputs{0};
    std::future<LoomResult> call=owner.submit("owned",
        [lifetime, &outputs](const std::string &) { ++outputs; }, cancelled);
    lifetime.reset();
    entered(probe);
    cancelled->store(true);
    EXPECT_EQ(call.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    EXPECT_FALSE(borrowed.expired());
    EXPECT_EQ(owner.snapshot().active, 1u);
    release(probe);
    EXPECT_EQ(call.get().code, ErrorCode::Cancelled);
    EXPECT_EQ(owner.close().code, ErrorCode::Success);
    EXPECT_EQ(outputs.load(), 0);
    EXPECT_TRUE(borrowed.expired());
    EXPECT_EQ(probe->events, (std::vector<std::string>{"begin:owned", "collected:owned", "retire"}));
}


TEST(LoomOwnerTests, GateRejectsAdmissionAndCancelsAcceptedTurnsAcrossEpochs)
{
    arbiterAI::ComputeGate &gate=arbiterAI::ComputeGate::instance();
    gate.open();
    std::shared_ptr<Probe> probe=std::make_shared<Probe>();
    LoomOwner owner(bounds(), std::make_unique<Backend>(probe));
    ASSERT_EQ(owner.ready().code, ErrorCode::Success);
    std::future<LoomResult> accepted=owner.submit("accepted", {});
    entered(probe);
    gate.close("Loom test");
    std::future<LoomResult> rejected=owner.submit("closed", {});
    std::shared_ptr<Probe> blocked=std::make_shared<Probe>();
    LoomOwner loading(bounds(), std::make_unique<Backend>(blocked));
    EXPECT_EQ(loading.ready().code, ErrorCode::ServerOverloaded);
    arbiterAI::Loom provider;
    arbiterAI::CompletionRequest request;
    arbiterAI::CompletionResponse response;
    arbiterAI::ModelInfo model;
    EXPECT_EQ(provider.completion(request, model, response), ErrorCode::ServerOverloaded);
    EXPECT_EQ(provider.streamingCompletion(request, {}), ErrorCode::ServerOverloaded);
    arbiterAI::EmbeddingRequest embedding;
    arbiterAI::EmbeddingResponse embeddings;
    EXPECT_EQ(provider.getEmbeddings(embedding, embeddings), ErrorCode::ServerOverloaded);
    arbiterAI::AudioTranscriptionRequest audio;
    arbiterAI::AudioTranscriptionResponse transcript;
    EXPECT_EQ(provider.transcribe(audio, model, transcript), ErrorCode::ServerOverloaded);
    arbiterAI::SpeechRequest speech;
    arbiterAI::SpeechResponse waveform;
    EXPECT_EQ(provider.synthesizeSpeech(speech, model, waveform), ErrorCode::ServerOverloaded);
    arbiterAI::ImageGenerationRequest image;
    arbiterAI::ImageGenerationResponse bitmap;
    EXPECT_EQ(provider.generateImage(image, model, bitmap), ErrorCode::ServerOverloaded);
    gate.open();
    release(probe);
    EXPECT_EQ(accepted.get().code, ErrorCode::Cancelled);
    EXPECT_EQ(rejected.get().code, ErrorCode::ServerOverloaded);
    EXPECT_EQ(owner.close().code, ErrorCode::Success);
    EXPECT_EQ(probe->calls, 1);
}


namespace arbiterAI
{
namespace detail
{
struct LoomControllerTestAccess {
    static LoomController::Factory replace(LoomController &controller, LoomController::Factory factory)
    {
        std::lock_guard<std::mutex> lock(controller.m_mutex);
        return std::exchange(controller.m_factory, std::move(factory));
    }
};
}
}

namespace
{
class LoomLifecycleTests : public ::testing::Test
{
protected:
    void SetUp() override
    {
        arbiterAI::ComputeGate::instance().open();
        root=arbiterAI::test::configTestRoot()/"loom-lifecycle";
        std::filesystem::create_directories(root);
        std::ofstream(root/"control.loom")<<"owned fixture";
        card={
            {"services", {{"embed", {{"kind", "embedding"}}}}},
            {"programs", {{"source", {{"inputs", {{{"path", "control.loom"}}}}}}}},
            {"variants", {{"bfp16ebs8", {{"services", {{"embed", {{"programs", {"source"}}}}}}}}}},
            {"presets", {{"embedding", {{"service", "embed"}, {"variant", "bfp16ebs8"}, {"programs", "source"}}}}}
        };
        writeCard();
        model.model="lifecycle";
        model.provider="loom";
        model.mode="embedding";
        arbiterAI::LoomOptions options;
        options.packagePath=root.string();
        options.cardPath="model.json";
        options.service="embed";
        options.preset="embedding";
        options.variant="bfp16ebs8";
        options.programs="source";
        options.device="xdna://0?columns=8";
        options.bounds=bounds();
        model.loomOptions=options;
        probe=std::make_shared<Probe>();
        probe->block=false;
    }
    void TearDown() override
    {
        arbiterAI::ComputeGate::instance().open();
    }
    void writeCard() { std::ofstream(root/"model.json")<<card.dump(); }
    arbiterAI::detail::LoomController::Factory factory()
    {
        return [this](const arbiterAI::LoomOptions &, std::string declaration)
        {
            lastDeclaration=std::move(declaration);
            return std::make_unique<Backend>(probe);
        };
    }
    std::filesystem::path root;
    nlohmann::json card;
    arbiterAI::ModelInfo model;
    std::shared_ptr<Probe> probe;
    std::string lastDeclaration;
};
}

TEST_F(LoomLifecycleTests, ValidatesPreparedPathsSelectionAndDevicePolicy)
{
    std::string declaration;
    ASSERT_EQ(arbiterAI::detail::loomDeclaration(model, declaration).code, ErrorCode::Success);
    EXPECT_EQ(nlohmann::json::parse(declaration).at("model").at("preset"), "embedding");
    const arbiterAI::ModelInfo valid=model;
    for(const std::string &change:{"card", "variant", "programs", "service", "preset", "mode", "device", "columns", "context"})
    {
        SCOPED_TRACE(change);
        model=valid;
        if(change == "card") model.loomOptions->cardPath="../model.json";
        if(change == "variant") model.loomOptions->variant="other";
        if(change == "programs") model.loomOptions->programs="other";
        if(change == "service") model.loomOptions->service="other";
        if(change == "preset") model.loomOptions->preset="other";
        if(change == "mode") model.mode="chat";
        if(change == "device") model.loomOptions->device="amdgpu://0";
        if(change == "columns") model.loomOptions->device="xdna://0?columns=4";
        if(change == "context") model.loomOptions->bounds.contextTokens=129;
        const LoomResult result=arbiterAI::detail::loomDeclaration(model, declaration);
        EXPECT_EQ(result.code, ErrorCode::InvalidRequest);
        EXPECT_FALSE(result.diagnostic.empty());
    }
    model=valid;
    const std::filesystem::path cached=arbiterAI::test::configTestRoot()/"cached.safetensors";
    std::ofstream(cached)<<"prepared cache blob";
    std::filesystem::create_symlink(cached, root/"weights.safetensors");
    card["variants"]["bfp16ebs8"]["services"]["embed"]["parameters"]=
        {{"model", {{"files", {{{"path", "weights.safetensors"}}}}}}};
    writeCard();
    EXPECT_EQ(arbiterAI::detail::loomDeclaration(model, declaration).code, ErrorCode::Success);
    card["presets"]["embedding"]["variant"]="other";
    writeCard();
    EXPECT_EQ(arbiterAI::detail::loomDeclaration(model, declaration).code, ErrorCode::InvalidRequest);
    card["presets"]["embedding"]["variant"]="bfp16ebs8";
    writeCard();
    std::filesystem::remove(root/"control.loom");
    EXPECT_EQ(arbiterAI::detail::loomDeclaration(model, declaration).code, ErrorCode::InvalidRequest);
    const std::filesystem::path outside=arbiterAI::test::configTestRoot()/"outside.loom";
    std::ofstream(outside)<<"outside";
    std::filesystem::create_symlink(outside, root/"control.loom");
    EXPECT_EQ(arbiterAI::detail::loomDeclaration(model, declaration).code, ErrorCode::InvalidRequest);
}

TEST_F(LoomLifecycleTests, StaleSelectionCannotReachReplacementResidency)
{
    for(const std::string &change:{"device", "bounds"})
    {
        SCOPED_TRACE(change);
        probe=std::make_shared<Probe>();
        probe->block=false;
        arbiterAI::detail::LoomController controller(factory());
        ASSERT_EQ(controller.load(model).code, ErrorCode::Success);
        ASSERT_EQ(controller.unload(model.model).code, ErrorCode::Success);
        arbiterAI::ModelInfo replacement=model;
        if(change == "device")
            replacement.loomOptions->device="xdna://1?columns=8";
        else
            replacement.loomOptions->bounds.maxQueue=0;
        ASSERT_EQ(controller.load(replacement).code, ErrorCode::Success);
        int callbacks=0;
        const LoomResult stale=controller.submit(model, "stale",
            [&callbacks](const std::string &) { ++callbacks; }).get();
        EXPECT_EQ(stale.code, ErrorCode::ModelNotLoaded);
        EXPECT_FALSE(stale.diagnostic.empty());
        EXPECT_EQ(callbacks, 0);
        EXPECT_EQ(probe->calls, 0);
        EXPECT_EQ(controller.submit(replacement, "current", {}).get().code, ErrorCode::Success);
        EXPECT_EQ(probe->calls, 1);
        EXPECT_EQ(controller.unload(replacement.model).code, ErrorCode::Success);
    }
}

TEST_F(LoomLifecycleTests, ResidencyReportsOnlySuccessfulLoadAndRealRetirement)
{
    arbiterAI::detail::LoomController controller(factory());
    ASSERT_EQ(controller.load(model).code, ErrorCode::Success);
    ASSERT_EQ(controller.loaded().size(), 1u);
    EXPECT_EQ(controller.loaded()[0].provider, "loom");
    EXPECT_EQ(controller.loaded()[0].state, arbiterAI::ModelState::Loaded);
    EXPECT_FALSE(controller.loaded()[0].memoryUsageAvailable);
    EXPECT_EQ(controller.loaded()[0].ramUsageMb, -1);
    EXPECT_EQ(controller.loaded()[0].vramUsageMb, -1);
#ifdef ARBITERAI_TEST_SERVER_ROUTES
    const nlohmann::json report=arbiterAI::server::loadedModelToJson(controller.loaded()[0]);
    EXPECT_TRUE(report.at("ram_usage_mb").is_null());
    EXPECT_TRUE(report.at("vram_usage_mb").is_null());
    EXPECT_TRUE(report.at("estimated_vram_mb").is_null());
#endif
    EXPECT_EQ(controller.load(model).code, ErrorCode::Success);
    arbiterAI::ModelInfo other=model;
    other.model="other";
    EXPECT_EQ(controller.load(other).code, ErrorCode::ServerOverloaded);
    other=model;
    ++other.loomOptions->bounds.maxQueue;
    EXPECT_EQ(controller.load(other).code, ErrorCode::ServerOverloaded);
    probe->releaseFailures=1;
    EXPECT_EQ(controller.unload(model.model).code, ErrorCode::GenerationError);
    EXPECT_EQ(controller.loaded().size(), 1u);
    EXPECT_FALSE(probe->destroyed);
    EXPECT_EQ(controller.submit(model, "closed", {}).get().code, ErrorCode::ModelNotLoaded);
    EXPECT_EQ(controller.unload(model.model).code, ErrorCode::Success);
    EXPECT_TRUE(controller.loaded().empty());
    EXPECT_TRUE(probe->destroyed);
    probe=std::make_shared<Probe>();
    probe->failPrepare=true;
    EXPECT_EQ(controller.load(model).code, ErrorCode::ModelLoadError);
    EXPECT_TRUE(controller.loaded().empty());
    EXPECT_TRUE(probe->destroyed);
    EXPECT_EQ(probe->retirements, 1);
    EXPECT_EQ(controller.shutdown().code, ErrorCode::Success);
}

TEST_F(LoomLifecycleTests, FailedPreparationRetainsUnreportedResidencyUntilReleaseRetry)
{
    probe->failPrepare=true;
    probe->releaseFailures=1;
    arbiterAI::detail::LoomController controller(factory());
    const LoomResult failed=controller.load(model);
    EXPECT_EQ(failed.code, ErrorCode::GenerationError);
    EXPECT_NE(failed.diagnostic.find("preparation failure"), std::string::npos);
    EXPECT_NE(failed.diagnostic.find("retirement: injected platform release failure"), std::string::npos);
    EXPECT_TRUE(controller.loaded().empty());
    EXPECT_FALSE(probe->destroyed);
    EXPECT_EQ(probe->retirements, 1);
    arbiterAI::ModelInfo replacement=model;
    replacement.model="replacement";
    EXPECT_EQ(controller.load(replacement).code, ErrorCode::ServerOverloaded);
    EXPECT_EQ(controller.submit(model, "unprepared", {}).get().code, ErrorCode::ModelNotLoaded);
    EXPECT_EQ(controller.shutdown().code, ErrorCode::Success);
    EXPECT_TRUE(probe->destroyed);
    EXPECT_EQ(probe->retirements, 2);
    EXPECT_TRUE(controller.loaded().empty());
    EXPECT_EQ(controller.start().code, ErrorCode::Success);
    probe=std::make_shared<Probe>();
    probe->block=false;
    EXPECT_EQ(controller.load(replacement).code, ErrorCode::Success);
    EXPECT_EQ(controller.unload(replacement.model).code, ErrorCode::Success);
}

TEST_F(LoomLifecycleTests, ShutdownSealsAdmissionDrainsAndCanRestart)
{
    probe->block=true;
    arbiterAI::detail::LoomController controller(factory());
    ASSERT_EQ(controller.load(model).code, ErrorCode::Success);
    std::future<LoomResult> call=controller.submit(model, "borrowed",
        [&controller](const std::string &)
        {
            EXPECT_EQ(controller.shutdown().code, ErrorCode::InvalidRequest);
        });
    entered(probe);
    std::future<LoomResult> stopped=std::async(std::launch::async, [&controller] { return controller.shutdown(); });
    // Retirement starts after the controller seals admission and the owner
    // closes its queue. Probe by a load: a resident idempotent load would pass.
    LoomResult admission;
    for(int attempt=0; attempt < 5000; ++attempt)
    {
        admission=controller.load(model);
        if(admission.code != ErrorCode::Success) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(admission.code, ErrorCode::ServerOverloaded);
    EXPECT_EQ(controller.submit(model, "late", {}).get().code, ErrorCode::ModelNotLoaded);
    EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    EXPECT_EQ(controller.loaded().size(), 1u);
    release(probe);
    EXPECT_EQ(call.get().code, ErrorCode::Success);
    EXPECT_EQ(stopped.get().code, ErrorCode::Success);
    EXPECT_TRUE(controller.loaded().empty());
    EXPECT_EQ(controller.load(model).code, ErrorCode::ServerOverloaded);
    EXPECT_EQ(controller.start().code, ErrorCode::Success);
    probe=std::make_shared<Probe>();
    probe->block=false;
    EXPECT_EQ(controller.load(model).code, ErrorCode::Success);
    EXPECT_EQ(controller.shutdown().code, ErrorCode::Success);
}

namespace
{
class LoomCrossModalityTests : public LoomLifecycleTests,
    public ::testing::WithParamInterface<std::string>
{
protected:
    void SetUp() override
    {
        LoomLifecycleTests::SetUp();
        const std::string kind=GetParam();
        model.model="cross-" + kind;
        model.mode=kind == "text" || kind == "vision" ? "chat" :
            kind == "recognition" ? "transcription" : kind;
        model.loomOptions->device=kind == "embedding" ? "xdna://0?columns=8" : "amdgpu://0";
        model.loomOptions->bounds.contextTokens=kind == "embedding" ? 128 : 512;
        card["services"]["embed"]["kind"]=kind == "vision" ? "text" : kind;
        if(kind == "vision")
        {
            model.inputModalities={"text", "image"};
            card["services"]["embed"]["components"]["image"]["version"]=1;
        }
        if(kind == "image")
        {
            card["model"]["id"]="krea/Krea-2-Turbo";
            card["services"]["embed"]["version"]=1;
            card["services"]["embed"]["interface"]["denoising_steps"]=8;
            card["variants"]["int8-convrot"]=card["variants"]["bfp16ebs8"];
            card["presets"]["image-bounded-workspace"]={{"service", "embed"}, {"variant", "int8-convrot"},
                {"programs", "source"}, {"execution", {{"width", 1024}, {"height", 1024}, {"text_tokens", 512}}},
                {"options", {{"workspace_limit_bytes", 805306368}}}};
            model.loomOptions->variant="int8-convrot";
            model.loomOptions->preset="image-bounded-workspace";
        }
        writeCard();
        probe->block=true;
    }
};
}

TEST_P(LoomCrossModalityTests, BoundsQueuedWorkAcrossGateEpochAndReleaseFailure)
{
    arbiterAI::detail::LoomController controller(factory());
    ASSERT_EQ(controller.load(model).code, ErrorCode::Success);
    const std::shared_ptr<Probe> firstOwner=probe;
    std::future<LoomResult> active=controller.submit(model, "active", {});
    entered(probe);
    std::future<LoomResult> queued=controller.submit(model, "queued", {});
    std::future<LoomResult> overflow=controller.submit(model, "overflow", {});
    // Never wait on an erroneously accepted overflow before releasing the borrower.
    EXPECT_EQ(overflow.wait_for(std::chrono::milliseconds(0)), std::future_status::ready);
    arbiterAI::ModelInfo next=model;
    next.model+="-next";
    EXPECT_EQ(controller.load(next).code, ErrorCode::ServerOverloaded);
    arbiterAI::ComputeGate::instance().close("cross-modality queued gate epoch");
    EXPECT_EQ(controller.submit(model, "closed", {}).get().code, ErrorCode::ServerOverloaded);
    arbiterAI::ComputeGate::instance().open();
    probe->releaseFailures=1;
    release(probe);
    EXPECT_EQ(active.get().code, ErrorCode::Cancelled);
    EXPECT_EQ(queued.get().code, ErrorCode::Cancelled);
    EXPECT_EQ(overflow.get().code, ErrorCode::ServerOverloaded);
    EXPECT_EQ(probe->calls, 1);
    EXPECT_EQ(controller.unload(model.model).code, ErrorCode::GenerationError);
    EXPECT_EQ(controller.loaded().size(), 1u);
    EXPECT_FALSE(probe->destroyed);
    EXPECT_EQ(controller.load(next).code, ErrorCode::ServerOverloaded);
    EXPECT_EQ(controller.unload(model.model).code, ErrorCode::Success);
    EXPECT_TRUE(controller.loaded().empty());
    EXPECT_TRUE(firstOwner->destroyed);
    EXPECT_EQ(firstOwner->retirements, 2);
    probe=std::make_shared<Probe>();
    probe->block=false;
    ASSERT_EQ(controller.load(next).code, ErrorCode::Success);
    EXPECT_EQ(controller.submit(next, "recovered", {}).get().code, ErrorCode::Success);
    ASSERT_EQ(controller.loaded().size(), 1u);
    EXPECT_EQ(controller.loaded()[0].modelName, next.model);
    EXPECT_EQ(controller.unload(next.model).code, ErrorCode::Success);
    EXPECT_TRUE(controller.loaded().empty());
}

TEST_P(LoomCrossModalityTests, ShutdownRetainsReportAndCallbacksUntilQueuedBorrowersRetire)
{
    arbiterAI::detail::LoomController controller(factory());
    ASSERT_EQ(controller.load(model).code, ErrorCode::Success);
    std::shared_ptr<int> borrowed=std::make_shared<int>(42);
    const std::weak_ptr<int> lifetime=borrowed;
    std::future<LoomResult> active=controller.submit(model, "active", {});
    entered(probe);
    std::future<LoomResult> queued=controller.submit(model, "queued",
        [borrowed, &controller, this](const std::string &)
        {
            EXPECT_EQ(*borrowed, 42);
            EXPECT_EQ(controller.unload(model.model).code, ErrorCode::ServerOverloaded);
            EXPECT_EQ(controller.shutdown().code, ErrorCode::InvalidRequest);
        });
    borrowed.reset();
    std::future<LoomResult> stopped=std::async(std::launch::async,
        [&controller] { return controller.shutdown(); });
    LoomResult admission;
    for(int attempt=0; attempt < 5000; ++attempt)
    {
        admission=controller.load(model);
        if(admission.code != ErrorCode::Success) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(admission.code, ErrorCode::ServerOverloaded);
    EXPECT_EQ(controller.submit(model, "late", {}).get().code, ErrorCode::ModelNotLoaded);
    EXPECT_EQ(stopped.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    EXPECT_EQ(controller.loaded().size(), 1u);
    EXPECT_FALSE(lifetime.expired());
    EXPECT_FALSE(probe->destroyed);
    release(probe);
    EXPECT_EQ(active.get().code, ErrorCode::Success);
    EXPECT_EQ(queued.get().code, ErrorCode::Success);
    EXPECT_EQ(stopped.get().code, ErrorCode::Success);
    EXPECT_TRUE(lifetime.expired());
    EXPECT_TRUE(probe->destroyed);
    EXPECT_EQ(probe->events, (std::vector<std::string>{
        "begin:active", "collected:active", "begin:queued", "collected:queued", "retire"}));
    EXPECT_TRUE(controller.loaded().empty());
    EXPECT_EQ(controller.load(model).code, ErrorCode::ServerOverloaded);
    EXPECT_EQ(controller.start().code, ErrorCode::Success);
}

INSTANTIATE_TEST_SUITE_P(AllServices, LoomCrossModalityTests,
    ::testing::Values("text", "vision", "embedding", "recognition", "speech", "image"),
    [](const ::testing::TestParamInfo<std::string> &info) { return info.param; });

TEST_F(LoomLifecycleTests, FacadeRoutesOwnershipRejectsLlamaOverridesAndDirectClientGate)
{
    arbiterAI::detail::LoomController &controller=arbiterAI::detail::LoomController::instance();
    ASSERT_EQ(controller.shutdown().code, ErrorCode::Success);
    const arbiterAI::detail::LoomController::Factory original=
        arbiterAI::detail::LoomControllerTestAccess::replace(controller, factory());
    struct Restore {
        arbiterAI::detail::LoomController &controller;
        arbiterAI::detail::LoomController::Factory original;
        ~Restore()
        {
            controller.shutdown();
            arbiterAI::detail::LoomControllerTestAccess::replace(controller, std::move(original));
            controller.start();
        }
    } restore{controller, original};
    arbiterAI::ArbiterAI ai;
    ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), ErrorCode::Success);
    std::string error;
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
    EXPECT_EQ(ai.loadModel(model.model, "other"), ErrorCode::InvalidRequest);
    EXPECT_EQ(ai.loadModel(model.model, "", 129), ErrorCode::InvalidRequest);
    EXPECT_EQ(ai.loadModel(model.model, "", 0, nullptr, {0}), ErrorCode::InvalidRequest);
#ifdef ARBITERAI_ENABLE_LLAMA
    arbiterAI::RuntimeOptions overrides;
    EXPECT_EQ(ai.loadModel(model.model, "", 0, &overrides), ErrorCode::InvalidRequest);
#endif
    EXPECT_EQ(ai.loadModel(model.model), ErrorCode::Success);
    arbiterAI::ArbiterAI peer;
    EXPECT_EQ(ai.getLoadedModels().size(), 1u);
    EXPECT_EQ(peer.getLoadedModels().size(), 1u);
    EXPECT_EQ(ai.getTelemetrySnapshot().models.size(), 1u);
    // Configuration removal must not orphan the native owner.
    ASSERT_TRUE(arbiterAI::ModelManager::instance().removeModel(model.model));
    EXPECT_EQ(peer.unloadModel(model.model), ErrorCode::Success);
    EXPECT_TRUE(ai.getLoadedModels().empty());
    EXPECT_TRUE(ai.getTelemetrySnapshot().models.empty());
    model.mode="chat";
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
    std::shared_ptr<arbiterAI::ChatClient> client=ai.createChatClient(model.model);
    ASSERT_NE(client, nullptr);
    arbiterAI::CompletionRequest request;
    request.model=model.model;
    request.messages={{"user", "gate"}};
    arbiterAI::CompletionResponse response;
    arbiterAI::ComputeGate::instance().close("Loom direct ChatClient test");
    EXPECT_EQ(client->completion(request, response), ErrorCode::ServerOverloaded);
    EXPECT_EQ(ai.loadModel(model.model), ErrorCode::ServerOverloaded);
    std::atomic<bool> waiting{false};
    std::future<ErrorCode> facade=std::async(std::launch::async, [&ai, &request, &waiting]
    {
        return ai.streamingCompletion(request, [](const std::string &) {}, [&waiting] { waiting=true; });
    });
    for(int attempt=0; attempt < 5000 && !waiting.load(); ++attempt)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    EXPECT_TRUE(waiting.load());
    EXPECT_EQ(facade.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    arbiterAI::ComputeGate::instance().open();
    EXPECT_EQ(facade.get(), ErrorCode::InvalidRequest);
    request.cache_prompt=false;
    EXPECT_EQ(ai.completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(client->completion(request, response), ErrorCode::InvalidRequest);
    arbiterAI::Loom provider;
    EXPECT_EQ(provider.completion(request, model, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(ai.shutdown(), ErrorCode::Success);
}

TEST(LoomOwnerTests, ControlledPreparationCancelsBeforeHostCreation)
{
    arbiter_loom_session *session=nullptr;
    const arbiter_loom_session_options options={
        "xdna://0?columns=8", "/unused", "{}", 1, 1, 128, 64 * 1024 * 1024};
    char error[512]={};
    ASSERT_EQ(arbiter_loom_session_allocate(&options, &session, error, sizeof(error)), ARBITER_LOOM_OK);
    EXPECT_EQ(arbiter_loom_session_prepare_controlled(session,
        [](void *) { return 1; }, nullptr, error, sizeof(error)), ARBITER_LOOM_CANCELLED)<<error;
    EXPECT_NE(std::string(error).find("before admission"), std::string::npos);
    EXPECT_EQ(arbiter_loom_session_release(&session, error, sizeof(error)), ARBITER_LOOM_OK);
    EXPECT_EQ(session, nullptr);
}

namespace
{
struct TextProbe {
    nlohmann::json request;
    std::string rawInput;
    std::vector<std::string> events;
    LoomResult result;
    int calls=0;
    bool delay=false;
    bool cancelled=false;
};

class TextBackend : public LoomBackend
{
public:
    explicit TextBackend(std::shared_ptr<TextProbe> probe):m_probe(std::move(probe)) {}
    LoomResult prepare() override { return {}; }
    LoomResult retire() override { return {}; }
    LoomResult call(const std::string &input, const Output &output, const Cancel &cancel) override
    {
        m_probe->rawInput=input;
        if(input.compare(0, 4, "ASR1") != 0) m_probe->request=nlohmann::json::parse(input);
        ++m_probe->calls;
        if(m_probe->delay) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if(cancel())
        {
            m_probe->cancelled=true;
            return {ErrorCode::Cancelled, "accepted text borrower retired after cancellation"};
        }
        for(const std::string &event:m_probe->events) output(event);
        return m_probe->result;
    }
private:
    std::shared_ptr<TextProbe> m_probe;
};

class LoomTextTests : public LoomLifecycleTests
{
protected:
    void SetUp() override
    {
        LoomLifecycleTests::SetUp();
        model.model="text";
        model.mode="chat";
        model.loomOptions->device="amdgpu://0";
        card["services"]["embed"]["kind"]="text";
        writeCard();
        text=std::make_shared<TextProbe>();
        text->events={final().dump()};
        arbiterAI::detail::LoomController &controller=arbiterAI::detail::LoomController::instance();
        ASSERT_EQ(controller.shutdown().code, ErrorCode::Success);
        original=arbiterAI::detail::LoomControllerTestAccess::replace(controller,
            [probe=text](const arbiterAI::LoomOptions &, std::string)
            { return std::make_unique<TextBackend>(probe); });
        ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), ErrorCode::Success);
        std::string error;
        ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
            arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
        request.model=model.model;
        request.messages={{"system", "Answer briefly."}, {"user", "Two plus two?"}};
        request.temperature=0;
        request.top_p=1;
        request.top_k=0;
        request.seed=-42;
        request.enable_thinking=false;
        request.max_tokens=16;
    }
    void TearDown() override
    {
        ai.shutdown();
        arbiterAI::detail::LoomController &controller=arbiterAI::detail::LoomController::instance();
        controller.shutdown();
        arbiterAI::detail::LoomControllerTestAccess::replace(controller, std::move(original));
        controller.start();
        LoomLifecycleTests::TearDown();
    }
    nlohmann::json final()
    {
        return {{"model", "text"}, {"choices", {{{"message", {{"content", "4"},
            {"reasoning_content", "calculation"}}}, {"finish_reason", "stop"}}}},
            {"usage", {{"prompt_tokens", 25}, {"completion_tokens", 2}, {"total_tokens", 27}}}};
    }
    arbiterAI::ArbiterAI ai;
    arbiterAI::CompletionRequest request;
    std::shared_ptr<TextProbe> text;
    arbiterAI::detail::LoomController::Factory original;
};
}

TEST_F(LoomTextTests, TranslatesMessagesSamplingAndCommittedResult)
{
    arbiterAI::Loom provider;
    arbiterAI::CompletionResponse response;
    ASSERT_EQ(provider.completion(request, model, response), ErrorCode::Success);
    EXPECT_EQ(text->request.at("messages"), nlohmann::json(request.messages));
    EXPECT_EQ(text->request.at("temperature"), 0);
    EXPECT_EQ(text->request.at("top_p"), 1);
    EXPECT_EQ(text->request.at("top_k"), 0);
    EXPECT_EQ(text->request.at("seed"), -42);
    EXPECT_EQ(text->request.at("enable_thinking"), false);
    EXPECT_EQ(text->request.at("max_tokens"), 16);
    EXPECT_EQ(text->request.at("stream"), false);
    EXPECT_FALSE(text->request.contains("api_key"));
    EXPECT_EQ(response.text, "4");
    EXPECT_EQ(response.reasoningContent, "calculation");
    EXPECT_EQ(response.finishReason, "stop");
    EXPECT_EQ(response.provider, "loom");
    EXPECT_EQ(response.model, model.model);
    EXPECT_EQ(response.usage.prompt_tokens, 25);
    EXPECT_EQ(response.usage.completion_tokens, 2);
    EXPECT_EQ(response.usage.total_tokens, 27);
    text->events[0]=final().dump();
    nlohmann::json tool=final();
    tool["choices"][0]["message"]["tool_calls"]={{{"id", "call-1"}, {"type", "function"},
        {"function", {{"name", "lookup"}, {"arguments", "{\"x\":1}"}}}}};
    tool["choices"][0]["finish_reason"]="tool_calls";
    text->events={tool.dump()};
    ASSERT_EQ(provider.completion(request, model, response), ErrorCode::Success);
    ASSERT_EQ(response.toolCalls.size(), 1u);
    EXPECT_EQ(response.toolCalls[0].name, "lookup");
    EXPECT_EQ(response.toolCalls[0].arguments, (nlohmann::json{{"x", 1}}));
    EXPECT_EQ(response.finishReason, "tool_calls");
    arbiterAI::ToolDefinition definition;
    definition.name="lookup";
    arbiterAI::ToolParameter parameter;
    parameter.name="x";
    parameter.type="integer";
    parameter.required=true;
    definition.parameters={parameter};
    request.tools=std::vector<arbiterAI::ToolDefinition>{definition};
    request.tool_choice="auto";
    arbiterAI::Message previous{"assistant", ""};
    previous.toolCalls=response.toolCalls;
    request.messages.push_back(previous);
    arbiterAI::Message toolResult{"tool", "found"};
    toolResult.toolCallId="call-1";
    request.messages.push_back(toolResult);
    ASSERT_EQ(provider.completion(request, model, response), ErrorCode::Success);
    EXPECT_EQ(text->request.at("tools").at(0).at("function").at("name"), "lookup");
    EXPECT_EQ(text->request.at("tools").at(0).at("function").at("parameters").at("required"),
        nlohmann::json::array({"x"}));
    EXPECT_EQ(text->request.at("tool_choice"), "auto");
    EXPECT_EQ(text->request.at("messages").at(2).at("tool_calls").at(0).at("function").at("arguments"), "{\"x\":1}");
    EXPECT_EQ(text->request.at("messages").at(3).at("tool_call_id"), "call-1");
}

TEST_F(LoomTextTests, RejectsUnsupportedControlsAndInvalidBoundsBeforeAdmission)
{
    arbiterAI::Loom provider;
    arbiterAI::CompletionResponse response;
    const arbiterAI::CompletionRequest valid=request;
    for(const std::string &field:{"min_p", "presence", "frequency", "stop", "format", "priority", "grammar",
        "temperature", "subnormal", "infinite", "top_p", "top_k", "max_tokens", "context", "image", "role", "utf8"})
    {
        SCOPED_TRACE(field);
        request=valid;
        if(field == "min_p") request.min_p=0;
        if(field == "presence") request.presence_penalty=0;
        if(field == "frequency") request.frequency_penalty=0;
        if(field == "stop") request.stop=std::vector<std::string>{};
        if(field == "format") request.response_format=nlohmann::json{{"type", "text"}};
        if(field == "priority") request.priority=0;
        if(field == "grammar") request.grammar="";
        if(field == "temperature") request.temperature=-1;
        if(field == "subnormal") request.temperature=1e-45;
        if(field == "infinite") request.temperature=std::numeric_limits<double>::infinity();
        if(field == "top_p") request.top_p=0;
        if(field == "top_k") request.top_k=-1;
        if(field == "max_tokens") request.max_tokens=0;
        if(field == "context") request.max_tokens=129;
        if(field == "image") { arbiterAI::ContentPart part; part.type="image"; request.messages[1].parts={part}; }
        if(field == "role") request.messages[1].role="unknown";
        if(field == "utf8") request.messages[1].content="\xff";
        EXPECT_EQ(provider.completion(request, model, response), ErrorCode::InvalidRequest);
        EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) {}), ErrorCode::InvalidRequest);
    }
    EXPECT_EQ(text->calls, 0);
    EXPECT_TRUE(ai.getLoadedModels().empty());
    request=valid;
    request.min_p=0;
    EXPECT_EQ(ai.completion(request, response), ErrorCode::InvalidRequest);
    std::shared_ptr<arbiterAI::ChatClient> client=ai.createChatClient(model.model);
    ASSERT_NE(client, nullptr);
    EXPECT_EQ(client->completion(request, response), ErrorCode::InvalidRequest);
    request=valid;
    request.messages[1].content.assign(1024 * 1024, 'x');
    EXPECT_EQ(provider.completion(request, model, response), ErrorCode::ServerOverloaded);
    EXPECT_EQ(text->calls, 0);
    EXPECT_TRUE(ai.getLoadedModels().empty());
}

TEST_F(LoomTextTests, RejectsCredentialsAndConflictingProviderAcrossCompletionPaths)
{
    arbiterAI::Loom provider;
    arbiterAI::CompletionResponse response;
    const arbiterAI::CompletionRequest valid=request;
    for(const std::string &field:{"api_key", "provider"})
    {
        SCOPED_TRACE(field);
        request=valid;
        if(field == "api_key") request.api_key="unsupported-secret";
        else request.provider="openai";
        std::shared_ptr<arbiterAI::ChatClient> client=ai.createChatClient(model.model);
        ASSERT_NE(client, nullptr);
        int callbacks=0;
        EXPECT_EQ(provider.completion(request, model, response), ErrorCode::InvalidRequest);
        EXPECT_EQ(provider.streamingCompletion(request, [&callbacks](const std::string &) { ++callbacks; }),
            ErrorCode::InvalidRequest);
        EXPECT_EQ(ai.completion(request, response), ErrorCode::InvalidRequest);
        EXPECT_EQ(ai.streamingCompletion(request, [&callbacks](const std::string &) { ++callbacks; }),
            ErrorCode::InvalidRequest);
        EXPECT_TRUE(ai.batchCompletion({request}).front().model.empty());
        EXPECT_EQ(client->completion(request, response), ErrorCode::InvalidRequest);
        EXPECT_EQ(client->streamingCompletion(request,
            [&callbacks](const std::string &, bool) { ++callbacks; }), ErrorCode::InvalidRequest);
        EXPECT_EQ(client->getHistorySize(), 0u);
        EXPECT_EQ(callbacks, 0);
        EXPECT_EQ(text->calls, 0);
        EXPECT_TRUE(ai.getLoadedModels().empty());
    }
    // Session credentials must be validated after assembling the full request too.
    arbiterAI::ChatConfig config;
    config.model=model.model;
    config.apiKey="unsupported-session-secret";
    std::shared_ptr<arbiterAI::ChatClient> client=ai.createChatClient(config);
    ASSERT_NE(client, nullptr);
    request=valid;
    EXPECT_EQ(client->completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(client->streamingCompletion(request, [](const std::string &, bool) {}), ErrorCode::InvalidRequest);
    EXPECT_EQ(text->calls, 0);
    EXPECT_TRUE(ai.getLoadedModels().empty());

    for(const bool explicitProvider:{false, true})
    {
        request=valid;
        request.api_key="";
        if(explicitProvider) request.provider="loom";
        client=ai.createChatClient(model.model);
        ASSERT_NE(client, nullptr);
        const int before=text->calls;
        EXPECT_EQ(provider.completion(request, model, response), ErrorCode::Success);
        EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) {}), ErrorCode::Success);
        EXPECT_EQ(ai.completion(request, response), ErrorCode::Success);
        EXPECT_EQ(ai.streamingCompletion(request, [](const std::string &) {}), ErrorCode::Success);
        EXPECT_EQ(ai.batchCompletion({request}).front().text, "4");
        EXPECT_EQ(client->completion(request, response), ErrorCode::Success);
        EXPECT_EQ(client->streamingCompletion(request, [](const std::string &, bool) {}), ErrorCode::Success);
        EXPECT_EQ(text->calls, before + 7);
    }
}

TEST_F(LoomTextTests, CachedCredentialsAndConflictingProviderCannotBypassValidation)
{
    const std::filesystem::path cachePath=arbiterAI::test::configTestRoot()/"loom-controls-cache";
    arbiterAI::CacheManager cache(cachePath, std::chrono::hours(1));
    arbiterAI::ArbiterAI cached(true, cachePath, std::chrono::hours(1));
    ASSERT_EQ(cached.initialize({arbiterAI::test::emptyLocalConfig()}), ErrorCode::Success);
    std::string error;
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
    arbiterAI::CompletionResponse stored{};
    stored.model=model.model;
    stored.provider="loom";
    stored.text="stale cached answer";
    const arbiterAI::CompletionRequest valid=request;
    for(const std::string &field:{"api_key", "provider"})
    {
        SCOPED_TRACE(field);
        request=valid;
        if(field == "api_key") request.api_key="unsupported-secret";
        else request.provider="openai";
        cache.put(request, stored);
        ASSERT_TRUE(cache.get(request).has_value());
        arbiterAI::ChatConfig config;
        config.model=model.model;
        config.enableCache=true;
        std::shared_ptr<arbiterAI::ChatClient> client=cached.createChatClient(config);
        ASSERT_NE(client, nullptr);
        const std::filesystem::path clientCachePath=std::filesystem::temp_directory_path()/
            "arbiterai_cache"/client->getSessionId();
        struct Cleanup {
            std::filesystem::path path;
            ~Cleanup() { std::filesystem::remove_all(path); }
        } cleanup{clientCachePath};
        arbiterAI::CacheManager clientCache(clientCachePath, std::chrono::hours(1));
        clientCache.put(request, stored);
        // Seed the former ChatClient key too: it used to discard the provider control.
        arbiterAI::CompletionRequest discarded=request;
        discarded.provider.reset();
        clientCache.put(discarded, stored);
        ASSERT_TRUE(clientCache.get(request).has_value());
        arbiterAI::CompletionResponse response{};
        EXPECT_EQ(cached.completion(request, response), ErrorCode::InvalidRequest);
        EXPECT_NE(response.text, stored.text);
        EXPECT_TRUE(cached.batchCompletion({request}).front().model.empty());
        EXPECT_EQ(client->completion(request, response), ErrorCode::InvalidRequest);
        EXPECT_NE(response.text, stored.text);
        EXPECT_EQ(client->getCachedResponseCount(), 0u);
        EXPECT_EQ(client->getHistorySize(), 0u);
        EXPECT_EQ(text->calls, 0);
        EXPECT_TRUE(cached.getLoadedModels().empty());

        request=valid;
        request.api_key="";
        request.provider="loom";
        cache.put(request, stored);
        clientCache.put(request, stored);
        ASSERT_TRUE(clientCache.get(request).has_value());
        EXPECT_EQ(cached.completion(request, response), ErrorCode::Success);
        EXPECT_EQ(response.text, stored.text);
        EXPECT_EQ(cached.batchCompletion({request}).front().text, stored.text);
        EXPECT_EQ(client->completion(request, response), ErrorCode::Success);
        EXPECT_EQ(response.text, stored.text);
        EXPECT_EQ(client->getCachedResponseCount(), 1u);
        EXPECT_EQ(text->calls, 0);
        EXPECT_TRUE(cached.getLoadedModels().empty());
    }
    EXPECT_EQ(cached.shutdown(), ErrorCode::Success);
}

TEST_F(LoomTextTests, StreamsInOrderAndPreservesTerminalFailures)
{
    arbiterAI::Loom provider;
    text->events={R"({"delta":{"content":"first"}})", R"({"delta":{"reasoning_content":"hidden"}})",
        R"({"delta":{"content":" second"}})", final().dump()};
    std::vector<std::string> chunks;
    ASSERT_EQ(provider.streamingCompletion(request, [&chunks](const std::string &chunk) { chunks.push_back(chunk); }),
        ErrorCode::Success);
    EXPECT_EQ(chunks, (std::vector<std::string>{"first", " second"}));
    EXPECT_EQ(text->request.at("stream"), true);
    text->events={R"({"delta":{"content":"partial"}})"};
    text->result={ErrorCode::ServerOverloaded, "native capacity failure after partial output"};
    chunks.clear();
    EXPECT_EQ(provider.streamingCompletion(request, [&chunks](const std::string &chunk) { chunks.push_back(chunk); }),
        ErrorCode::ServerOverloaded);
    EXPECT_EQ(chunks, (std::vector<std::string>{"partial"}));
    text->events.clear();
    EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) {}), ErrorCode::ServerOverloaded);
    text->result={};
    EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) {}), ErrorCode::GenerationError);
    text->events={"malformed"};
    EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) {}), ErrorCode::GenerationError);
    text->events={R"({"delta":{"content":"callback"}})", final().dump()};
    EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) { throw std::runtime_error("callback"); }),
        ErrorCode::GenerationError);
}

TEST_F(LoomTextTests, FacadeAndChatClientCompleteAndSignalStreamEnd)
{
    arbiterAI::CompletionResponse response;
    ASSERT_EQ(ai.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(response.text, "4");
    EXPECT_EQ(ai.getLoadedModels().size(), 1u);
    std::shared_ptr<arbiterAI::ChatClient> client=ai.createChatClient(model.model);
    ASSERT_NE(client, nullptr);
    ASSERT_EQ(client->completion(request, response), ErrorCode::Success);
    EXPECT_EQ(response.text, "4");
    text->events={R"({"delta":{"content":"4"}})", final().dump()};
    std::string streamed;
    ASSERT_EQ(ai.streamingCompletion(request, [&streamed](const std::string &chunk) { streamed+=chunk; }), ErrorCode::Success);
    EXPECT_EQ(streamed, "4");
    int finished=0;
    streamed.clear();
    EXPECT_EQ(client->streamingCompletion(request, [&streamed, &finished](const std::string &chunk, bool done)
        { streamed+=chunk; finished+=done; }), ErrorCode::Success);
    EXPECT_EQ(streamed, "4");
    EXPECT_EQ(finished, 1);
    EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    EXPECT_TRUE(ai.getLoadedModels().empty());
}

TEST_F(LoomTextTests, WaitCallbackFailureDrainsAcceptedTextBeforeReturn)
{
    arbiterAI::Loom provider;
    text->delay=true;
    bool notified=false;
    EXPECT_EQ(provider.streamingCompletion(request, [](const std::string &) {}, [&notified]
        { notified=true; throw std::runtime_error("wait"); }), ErrorCode::GenerationError);
    EXPECT_TRUE(notified);
    EXPECT_TRUE(text->cancelled);
    EXPECT_EQ(text->calls, 1);
    EXPECT_EQ(provider.lastErrorDetail(), "Loom wait callback failed; accepted work drained");
    EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
}

TEST_F(LoomTextTests, OwnsProviderHandlesThroughShutdownAndRestart)
{
    const std::shared_ptr<arbiterAI::BaseProvider> provider=ai.getSharedProvider("loom");
    EXPECT_GT(provider.use_count(), 0);
    // An alias with no owner cannot safely be invoked after shutdown.
    if(provider.use_count() == 0) return;
    EXPECT_EQ(ai.getSharedProvider("loom"), provider);
    const std::weak_ptr<arbiterAI::BaseProvider> lifetime=provider;
    const std::shared_ptr<arbiterAI::ChatClient> client=ai.createChatClient(model.model);
    ASSERT_NE(client, nullptr);
    arbiterAI::CompletionResponse response;
    ASSERT_EQ(client->completion(request, response), ErrorCode::Success);
    ASSERT_EQ(ai.shutdown(), ErrorCode::Success);
    EXPECT_FALSE(lifetime.expired());
    EXPECT_TRUE(ai.getLoadedModels().empty());
    EXPECT_EQ(provider->completion(request, model, response), ErrorCode::ServerOverloaded);
    EXPECT_EQ(client->completion(request, response), ErrorCode::ServerOverloaded);
    ASSERT_EQ(ai.initialize({arbiterAI::test::emptyLocalConfig()}), ErrorCode::Success);
    std::string error;
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
    EXPECT_EQ(client->completion(request, response), ErrorCode::Success);
    EXPECT_EQ(response.text, "4");
    EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
}

TEST_F(LoomTextTests, FailedRetirementDoesNotPublishCommittedTextOrUsage)
{
    arbiterAI::Loom provider;
    text->result={ErrorCode::GenerationError, "device failure after final callback", true};
    arbiterAI::CompletionResponse response;
    EXPECT_EQ(provider.completion(request, model, response), ErrorCode::GenerationError);
    EXPECT_TRUE(response.text.empty());
    EXPECT_TRUE(response.reasoningContent.empty());
    EXPECT_TRUE(response.finishReason.empty());
    EXPECT_EQ(response.usage.prompt_tokens, -1);
    EXPECT_EQ(response.usage.completion_tokens, -1);
    EXPECT_EQ(response.usage.total_tokens, -1);
    EXPECT_EQ(provider.lastErrorDetail(), "device failure after final callback");
    EXPECT_EQ(ai.getLoadedModels().size(), 1u);
    EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    text->result={};
    EXPECT_EQ(provider.completion(request, model, response), ErrorCode::Success);
    EXPECT_EQ(response.text, "4");
    EXPECT_EQ(response.usage.total_tokens, 27);
}

TEST_F(LoomTextTests, CachedResponseCannotBypassConfiguredContextBound)
{
    const std::filesystem::path cachePath=arbiterAI::test::configTestRoot()/"loom-text-cache";
    request.max_tokens=129;
    request.enable_thinking.reset();
    arbiterAI::CompletionResponse stored{};
    stored.model="cached-invalid-output-limit";
    stored.text="stale";
    arbiterAI::CacheManager cache(cachePath, std::chrono::hours(1));
    cache.put(request, stored);
    ASSERT_TRUE(cache.get(request).has_value());
    arbiterAI::ArbiterAI cached(true, cachePath, std::chrono::hours(1));
    ASSERT_EQ(cached.initialize({arbiterAI::test::emptyLocalConfig()}), ErrorCode::Success);
    std::string error;
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
    arbiterAI::CompletionResponse response;
    EXPECT_EQ(cached.completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_NE(response.model, stored.model);
    EXPECT_TRUE(cached.batchCompletion({request}).front().model.empty());
    EXPECT_EQ(cached.streamingCompletion(request, [](const std::string &) {}), ErrorCode::InvalidRequest);
    EXPECT_EQ(text->calls, 0);
    EXPECT_EQ(cached.shutdown(), ErrorCode::Success);
}

TEST_F(LoomTextTests, CachedSourceThinkingDoesNotInvokeLlamaValidation)
{
    const std::filesystem::path cachePath=arbiterAI::test::configTestRoot()/"loom-thinking-cache";
    arbiterAI::CompletionResponse stored{};
    stored.model=model.model;
    stored.provider="loom";
    stored.text="cached source answer";
    arbiterAI::CacheManager cache(cachePath, std::chrono::hours(1));
    cache.put(request, stored);
    ASSERT_TRUE(cache.get(request).has_value());
    arbiterAI::ArbiterAI cached(true, cachePath, std::chrono::hours(1));
    ASSERT_EQ(cached.initialize({arbiterAI::test::emptyLocalConfig()}), ErrorCode::Success);
    std::string error;
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
    arbiterAI::CompletionResponse response;
    EXPECT_EQ(cached.completion(request, response), ErrorCode::Success);
    EXPECT_EQ(response.text, stored.text);
    EXPECT_EQ(cached.batchCompletion({request}).front().text, stored.text);
    arbiterAI::ChatConfig config;
    config.model=model.model;
    config.enableCache=true;
    std::shared_ptr<arbiterAI::ChatClient> client=cached.createChatClient(config);
    ASSERT_NE(client, nullptr);
    const std::filesystem::path clientCachePath=std::filesystem::temp_directory_path()/"arbiterai_cache"/client->getSessionId();
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::filesystem::remove_all(path); }
    } cleanup{clientCachePath};
    arbiterAI::CacheManager clientCache(clientCachePath, std::chrono::hours(1));
    clientCache.put(request, stored);
    ASSERT_TRUE(clientCache.get(request).has_value());
    EXPECT_EQ(client->completion(request, response), ErrorCode::Success);
    EXPECT_EQ(response.text, stored.text);
    EXPECT_EQ(text->calls, 0);
    EXPECT_TRUE(cached.getLoadedModels().empty());
    EXPECT_EQ(cached.shutdown(), ErrorCode::Success);
}

namespace
{
class LoomVisionTests : public LoomTextTests
{
protected:
    void SetUp() override
    {
        LoomTextTests::SetUp();
        model.inputModalities={"text", "image"};
        card["services"]["embed"]["components"]["image"]={{"version", 1},
            {"constraints", {{"images_per_conversation", 4}, {"maximum_width", 4096},
                {"maximum_height", 4096}, {"maximum_compressed_bytes", 67108864},
                {"maximum_aspect_ratio", 200}}}};
        writeCard();
        std::string error;
        ASSERT_TRUE(arbiterAI::ModelManager::instance().updateModelFromJson(
            arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
        arbiterAI::ContentPart before;
        before.type="text";
        before.text="Before";
        arbiterAI::ContentPart after=before;
        after.text="After";
        request.messages[1].parts={before, arbiterAI::test::loomColorImage(0), after,
            arbiterAI::test::loomColorImage(1)};
    }
};
}

TEST_F(LoomVisionTests, PreservesOrderedImageBytesThroughCompleteAndStreamRetirement)
{
    arbiterAI::Loom provider;
    arbiterAI::CompletionResponse response;
    ASSERT_EQ(provider.completion(request, model, response), ErrorCode::Success)<<provider.lastErrorDetail();
    const nlohmann::json expected=nlohmann::json(request.messages).at(1).at("content");
    EXPECT_EQ(text->request.at("messages").at(1).at("content"), expected);
    EXPECT_EQ(response.text, "4");
    request.messages[1].parts.push_back(arbiterAI::test::loomRedJpeg());
    ASSERT_EQ(provider.completion(request, model, response), ErrorCode::Success)<<provider.lastErrorDetail();
    EXPECT_EQ(text->request.at("messages").at(1).at("content"),
        nlohmann::json(request.messages).at(1).at("content"));
    request.messages[1].parts.pop_back();
    text->events={R"({"delta":{"content":"Red"}})", final().dump()};
    std::string chunks;
    ASSERT_EQ(ai.streamingCompletion(request, [&chunks](const std::string &chunk) { chunks+=chunk; }), ErrorCode::Success);
    EXPECT_EQ(chunks, "Red");
    EXPECT_EQ(text->request.at("messages").at(1).at("content"), expected);
    EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    EXPECT_TRUE(ai.getLoadedModels().empty());
}

TEST_F(LoomVisionTests, RejectsInvalidImagesAndUnpreparedCapabilitiesBeforeAdmission)
{
    arbiterAI::Loom provider;
    arbiterAI::CompletionResponse response;
    const arbiterAI::CompletionRequest valid=request;
    for(const std::string &change:{"mime", "bytes", "count", "role", "type", "size", "geometry", "aspect", "capability", "component"})
    {
        SCOPED_TRACE(change);
        request=valid;
        arbiterAI::ModelInfo selected=model;
        arbiterAI::ContentPart &image=request.messages[1].parts[1];
        if(change == "mime") image.mimeType="image/jpeg";
        if(change == "bytes") image.imageData={1, 2, 3};
        if(change == "count") request.messages[1].parts.assign(5, image);
        if(change == "role") request.messages[1].role="assistant";
        if(change == "type") image.type="video";
        if(change == "size") image.imageData.resize(20 * 1024 * 1024 + 1);
        if(change == "geometry") card["services"]["embed"]["components"]["image"]["constraints"]["maximum_width"]=16;
        if(change == "aspect") card["services"]["embed"]["components"]["image"]["constraints"]["maximum_aspect_ratio"]=1;
        if(change == "capability") selected.inputModalities={"text"};
        if(change == "component") card["services"]["embed"]["components"].erase("image");
        writeCard();
        EXPECT_EQ(provider.completion(request, selected, response), ErrorCode::InvalidRequest);
        EXPECT_FALSE(provider.lastErrorDetail().empty());
        card["services"]["embed"]["components"]["image"]={{"version", 1},
            {"constraints", {{"images_per_conversation", 4}, {"maximum_width", 4096},
                {"maximum_height", 4096}, {"maximum_compressed_bytes", 67108864},
                {"maximum_aspect_ratio", 200}}}};
    }
    EXPECT_EQ(text->calls, 0);
    EXPECT_TRUE(ai.getLoadedModels().empty());
}

TEST_F(LoomVisionTests, CachedFacadeAndChatHistoryCannotBypassImageValidation)
{
    const std::filesystem::path cachePath=arbiterAI::test::configTestRoot()/"loom-vision-cache";
    request.messages[1].parts[1].mimeType="image/jpeg";
    arbiterAI::CompletionResponse stored{};
    stored.text="forbidden cached image";
    arbiterAI::CacheManager cache(cachePath, std::chrono::hours(1));
    cache.put(request, stored);
    ASSERT_TRUE(cache.get(request).has_value());
    arbiterAI::ArbiterAI cached(true, cachePath, std::chrono::hours(1));
    ASSERT_EQ(cached.initialize({arbiterAI::test::emptyLocalConfig()}), ErrorCode::Success);
    std::string error;
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
    arbiterAI::CompletionResponse response;
    EXPECT_EQ(cached.completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_NE(response.text, stored.text);
    EXPECT_NE(cached.batchCompletion({request})[0].text, stored.text);
    EXPECT_EQ(cached.streamingCompletion(request, [](const std::string &) {}), ErrorCode::InvalidRequest);
    arbiterAI::ChatConfig config;
    config.model=model.model;
    config.enableCache=true;
    std::shared_ptr<arbiterAI::ChatClient> client=cached.createChatClient(config);
    ASSERT_NE(client, nullptr);
    client->addMessage(request.messages[1]);
    request.messages={{"user", "Recall the image"}};
    arbiterAI::CompletionRequest full=request;
    full.messages=client->getHistory();
    full.messages.push_back(request.messages[0]);
    const std::filesystem::path clientCachePath=std::filesystem::temp_directory_path()/"arbiterai_cache"/client->getSessionId();
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::filesystem::remove_all(path); }
    } cleanup{clientCachePath};
    arbiterAI::CacheManager clientCache(clientCachePath, std::chrono::hours(1));
    clientCache.put(full, stored);
    ASSERT_TRUE(clientCache.get(full).has_value());
    EXPECT_EQ(client->completion(request, response), ErrorCode::InvalidRequest);
    EXPECT_NE(response.text, stored.text);
    EXPECT_EQ(client->streamingCompletion(request, [](const std::string &, bool) {}), ErrorCode::InvalidRequest);
    EXPECT_EQ(text->calls, 0);
    EXPECT_EQ(cached.shutdown(), ErrorCode::Success);
}


namespace
{
class LoomEmbeddingTests : public LoomTextTests
{
protected:
    void SetUp() override
    {
        LoomTextTests::SetUp();
        model.mode="embedding";
        model.loomOptions->device="xdna://0?columns=8";
        card["model"]["id"]="Qwen/Qwen3-Embedding-0.6B";
        card["services"]["embed"]={
            {"kind", "embedding"}, {"version", 1},
            {"interface", {{"output", {{"maximum_dimensions", 1024},
                {"normalization", "L2 normalization of the requested prefix"}}}}},
            {"constraints", {{"cohort", {{"token_capacity", 128}, {"sequence_capacity", 16},
                {"sequence_slot_alignment", 8}, {"maximum_sequence_tokens", 128}}},
                {"dimensions", {{"minimum", 1}, {"maximum", 1024}}}}}
        };
        writeCard();
        update();
        embedding.model=model.model;
        embedding.input=std::vector<std::string>{"first", "second"};
        embedding.dimensions=2;
        text->events={reply().dump()};
    }
    void update()
    {
        std::string error;
        ASSERT_TRUE(arbiterAI::ModelManager::instance().updateModelFromJson(
            arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
    }
    nlohmann::json reply()
    {
        return {{"object", "list"}, {"model", model.model}, {"data", {
            {{"index", 0}, {"embedding", {0.6, 0.8}}},
            {{"index", 1}, {"embedding", {-0.8, 0.6}}}}},
            {"usage", {{"prompt_tokens", 4}, {"total_tokens", 4}}}};
    }
    arbiterAI::EmbeddingRequest embedding;
};
}

TEST_F(LoomEmbeddingTests, MapsOrderedInputsDimensionsAndCommittedUsage)
{
    arbiterAI::EmbeddingResponse response;
    ASSERT_EQ(ai.getEmbeddings(embedding, response), ErrorCode::Success);
    EXPECT_EQ(text->request.at("input"), nlohmann::json::array({"first", "second"}));
    EXPECT_EQ(text->request.at("dimensions"), 2);
    EXPECT_EQ(text->request.at("encoding_format"), "float");
    ASSERT_EQ(response.data.size(), 2u);
    EXPECT_EQ(response.data[0].index, 0);
    EXPECT_EQ(response.data[1].index, 1);
    EXPECT_EQ(response.data[0].embedding, (std::vector<float>{0.6f, 0.8f}));
    EXPECT_EQ(response.data[1].embedding, (std::vector<float>{-0.8f, 0.6f}));
    EXPECT_EQ(response.model, model.model);
    EXPECT_EQ(response.usage.prompt_tokens, 4);
    EXPECT_EQ(response.usage.completion_tokens, 0);
    EXPECT_EQ(response.usage.total_tokens, 4);
    embedding.input="single";
    embedding.dimensions.reset();
    nlohmann::json single=reply();
    single["data"]=nlohmann::json::array({{{"index", 0}, {"embedding", std::vector<float>(1024, 0)}}});
    single["data"][0]["embedding"][0]=1;
    text->events={single.dump()};
    ASSERT_EQ(ai.getEmbeddings(embedding, response), ErrorCode::Success);
    EXPECT_EQ(text->request.at("input"), "single");
    EXPECT_EQ(text->request.at("dimensions"), 1024);
    EXPECT_EQ(response.data[0].embedding.size(), 1024u);
}

TEST_F(LoomEmbeddingTests, RejectsDimensionsCohortAndUnqualifiedSelectionBeforeAdmission)
{
    arbiterAI::Loom provider;
    arbiterAI::EmbeddingResponse response;
    for(int dimensions:{-1, 0, 1025})
    {
        embedding.dimensions=dimensions;
        EXPECT_EQ(provider.getEmbeddings(embedding, response), ErrorCode::InvalidRequest);
        EXPECT_NE(provider.lastErrorDetail().find("dimensions"), std::string::npos);
    }
    embedding.dimensions=2;
    embedding.input=std::vector<std::string>{};
    EXPECT_EQ(provider.getEmbeddings(embedding, response), ErrorCode::InvalidRequest);
    embedding.input=std::vector<std::string>(17, "x");
    EXPECT_EQ(provider.getEmbeddings(embedding, response), ErrorCode::InvalidRequest);
    embedding.input="x";
    const arbiterAI::ModelInfo valid=model;
    for(const std::string &bad:{"mode", "device", "context", "variant", "path"})
    {
        SCOPED_TRACE(bad);
        model=valid;
        if(bad == "mode") model.mode="chat";
        if(bad == "device") model.loomOptions->device="amdgpu://0";
        if(bad == "context") model.loomOptions->bounds.contextTokens=64;
        if(bad == "variant") model.loomOptions->variant="other";
        if(bad == "path") model.loomOptions->packagePath="/missing-loom-package";
        update();
        EXPECT_EQ(provider.getEmbeddings(embedding, response), ErrorCode::InvalidRequest);
        EXPECT_FALSE(provider.lastErrorDetail().empty());
    }
    model=valid;
    update();
    card["services"]["embed"]["constraints"]["cohort"]["token_capacity"]=256;
    writeCard();
    EXPECT_EQ(provider.getEmbeddings(embedding, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(text->calls, 0);
    EXPECT_TRUE(ai.getLoadedModels().empty());
    EXPECT_TRUE(response.data.empty());
    EXPECT_EQ(response.usage.total_tokens, -1);
}

TEST_F(LoomEmbeddingTests, RejectsMalformedOutputWithoutPublishingPartialRows)
{
    arbiterAI::Loom provider;
    arbiterAI::EmbeddingResponse response;
    for(const std::string &bad:{"index", "count", "dimension", "normalization", "range", "usage", "model", "missing", "duplicate"})
    {
        SCOPED_TRACE(bad);
        nlohmann::json event=reply();
        if(bad == "index") event["data"][1]["index"]=0;
        if(bad == "count") event["data"].erase(1);
        if(bad == "dimension") event["data"][0]["embedding"]={1};
        if(bad == "normalization") event["data"][0]["embedding"]={1, 1};
        if(bad == "range") event["data"][0]["embedding"]={1e300, 0};
        if(bad == "usage") event["usage"]["total_tokens"]=3;
        if(bad == "model") event["model"]="wrong";
        text->events=bad == "missing" ? std::vector<std::string>{} : std::vector<std::string>{event.dump()};
        if(bad == "duplicate") text->events.push_back(event.dump());
        response.data={{7, {99}}};
        EXPECT_EQ(provider.getEmbeddings(embedding, response), ErrorCode::GenerationError);
        EXPECT_TRUE(response.data.empty());
        EXPECT_EQ(response.usage.prompt_tokens, -1);
        EXPECT_EQ(response.usage.total_tokens, -1);
        EXPECT_FALSE(provider.lastErrorDetail().empty());
        // Each case starts with a fresh native owner.
        ASSERT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    }
}

TEST_F(LoomEmbeddingTests, DirectGateAndTerminalFailureRemainFailures)
{
    arbiterAI::Loom provider;
    arbiterAI::EmbeddingResponse response;
    arbiterAI::ComputeGate::instance().close("embedding gate test");
    EXPECT_EQ(provider.getEmbeddings(embedding, response), ErrorCode::ServerOverloaded);
    EXPECT_EQ(text->calls, 0);
    arbiterAI::ComputeGate::instance().open();
    text->result={ErrorCode::GenerationError, "NPU failed after output", true};
    EXPECT_EQ(provider.getEmbeddings(embedding, response), ErrorCode::GenerationError);
    EXPECT_TRUE(response.data.empty());
    EXPECT_EQ(response.usage.total_tokens, -1);
    EXPECT_NE(provider.lastErrorDetail().find("NPU failed"), std::string::npos);
    ASSERT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    text->result={ErrorCode::InvalidRequest, "128 aligned token slots exceeded"};
    text->events.clear();
    EXPECT_EQ(provider.getEmbeddings(embedding, response), ErrorCode::InvalidRequest);
    EXPECT_NE(provider.lastErrorDetail().find("128"), std::string::npos);
}

TEST_F(LoomEmbeddingTests, FacadeRejectsDimensionOverrideForOtherProviders)
{
    arbiterAI::ModelInfo other;
    other.model="embedding-other";
    other.provider="mock";
    other.mode="embedding";
    std::string error;
    ASSERT_TRUE(arbiterAI::ModelManager::instance().addModelFromJson(
        arbiterAI::ModelManager::modelInfoToJson(other), error))<<error;
    embedding.model=other.model;
    arbiterAI::EmbeddingResponse response;
    EXPECT_EQ(ai.getEmbeddings(embedding, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(text->calls, 0);
}

namespace
{
std::vector<uint8_t> recognitionWav(const std::vector<uint8_t> &pcm)
{
    std::vector<uint8_t> bytes;
    auto text=[&](const char *s) { bytes.insert(bytes.end(), s, s + 4); };
    auto integer=[&](uint32_t value, int count)
    { for(int i=0; i < count; ++i) bytes.push_back((value >> (8*i)) & 255); };
    text("RIFF"); integer(36 + pcm.size(), 4); text("WAVE");
    text("fmt "); integer(16, 4); integer(1, 2); integer(1, 2);
    integer(16000, 4); integer(32000, 4); integer(2, 2); integer(16, 2);
    text("data"); integer(pcm.size(), 4);
    bytes.insert(bytes.end(), pcm.begin(), pcm.end());
    return bytes;
}

class LoomRecognitionTests : public LoomTextTests
{
protected:
    void SetUp() override
    {
        LoomTextTests::SetUp();
        model.mode="transcription";
        card["model"]["id"]="moonshine-ai/moonshine-streaming-tiny";
        card["services"]["embed"]={
            {"kind", "recognition"}, {"version", 1},
            {"interface", {{"input", {{"encoding", "f32"}, {"sample_rate", 16000}, {"channels", 1}}},
                {"output", "revisable-transcript"}}},
            {"constraints", {{"input_samples", 655360}, {"encoder_positions", 2048},
                {"decoder_tokens", 512}, {"resident_requests", 4}}}};
        card["variants"]["original"]=card["variants"]["bfp16ebs8"];
        card["presets"]["embedding"]["variant"]="original";
        model.loomOptions->variant="original";
        // Retained input limit must cover the maximum supported recording.
        model.loomOptions->bounds.hostMemoryMb=4;
        model.loomOptions->bounds.contextTokens=512;
        writeCard();
        std::string error;
        ASSERT_TRUE(arbiterAI::ModelManager::instance().updateModelFromJson(
            arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
        audio.model=model.model;
        audio.filename="reference.pcm";
        audio.audio={0, 128, 0, 0, 255, 127};
        text->events={reply().dump()};
    }
    nlohmann::json reply()
    {
        return {{"text", "Hello."}, {"complete", true}, {"input_frames", 3},
            {"sample_rate", 16000}, {"channels", 1}};
    }
    arbiterAI::AudioTranscriptionRequest audio;
};
}

TEST_F(LoomRecognitionTests, MapsPcmAndWavToOwnedNativeInputAndFinalTranscript)
{
    arbiterAI::AudioTranscriptionResponse response;
    ASSERT_EQ(ai.transcribe(audio, response), ErrorCode::Success);
    EXPECT_EQ(text->rawInput, std::string("ASR1") + std::string(audio.audio.begin(), audio.audio.end()));
    EXPECT_EQ(response.text, "Hello.");
    EXPECT_EQ(response.model, model.model);
    EXPECT_EQ(response.provider, "loom");
    EXPECT_DOUBLE_EQ(response.duration, 3.0/16000);
    EXPECT_TRUE(response.language.empty());
    EXPECT_TRUE(response.segments.empty());
    EXPECT_DOUBLE_EQ(response.cost, 0.0);
    const std::string wire=text->rawInput;
    audio.audio=recognitionWav(audio.audio);
    audio.filename="reference.WAV";
    audio.language="en"; audio.prompt=""; audio.temperature=0;
    audio.wordTimestamps=false; audio.diarize=false; audio.responseFormat="text";
    ASSERT_EQ(ai.transcribe(audio, response), ErrorCode::Success);
    EXPECT_EQ(text->rawInput, wire);
    EXPECT_EQ(text->calls, 2);
    EXPECT_EQ(ai.getLoadedModels().size(), 1u);
    EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    EXPECT_TRUE(ai.getLoadedModels().empty());
}

TEST_F(LoomRecognitionTests, RejectsUnsupportedControlsAudioAndPackageBeforeAdmission)
{
    arbiterAI::Loom provider;
    arbiterAI::AudioTranscriptionResponse response;
    const auto valid=audio;
    for(const std::string &change:{"language", "prompt", "temperature", "nan", "format", "words", "diarize",
        "model", "empty", "odd", "long", "extension", "wav", "rate", "channels", "length", "duplicate"})
    {
        SCOPED_TRACE(change);
        audio=valid;
        if(change == "language") audio.language="fr";
        if(change == "prompt") audio.prompt="bias";
        if(change == "temperature") audio.temperature=0.2;
        if(change == "nan") audio.temperature=std::numeric_limits<double>::quiet_NaN();
        if(change == "format") audio.responseFormat="verbose_json";
        if(change == "words") audio.wordTimestamps=true;
        if(change == "diarize") audio.diarize=true;
        if(change == "model") audio.model="other";
        if(change == "empty") audio.audio.clear();
        if(change == "odd") audio.audio.push_back(0);
        if(change == "long") audio.audio.resize(655361*2);
        if(change == "extension") audio.filename="a.mp3";
        if(change == "wav") audio.filename="a.wav";
        if(change == "rate" || change == "channels" || change == "length" || change == "duplicate")
        {
            audio.audio=recognitionWav(audio.audio); audio.filename="a.wav";
            if(change == "rate") audio.audio[24]=0;
            if(change == "channels") audio.audio[22]=2;
            if(change == "length") audio.audio[4]++;
            if(change == "duplicate")
            {
                audio.audio.insert(audio.audio.end(), {'d','a','t','a',2,0,0,0,0,0});
                audio.audio[4]+=10;
            }
        }
        EXPECT_EQ(provider.transcribe(audio, model, response), ErrorCode::InvalidRequest);
        EXPECT_FALSE(provider.lastErrorDetail().empty());
    }
    audio=valid;
    const auto original=card;
    for(const std::string &change:{"identity", "version", "frames", "geometry", "variant", "device", "context"})
    {
        SCOPED_TRACE(change);
        auto selected=model;
        card=original;
        if(change == "context") selected.loomOptions->bounds.contextTokens=513;
        if(change == "identity") card["model"]["id"]="other";
        if(change == "version") card["services"]["embed"]["version"]=2;
        if(change == "frames") card["services"]["embed"]["constraints"]["input_samples"]=700000;
        if(change == "geometry") card["services"]["embed"]["interface"]["input"]["sample_rate"]=8000;
        if(change == "variant") selected.loomOptions->variant="bfp16ebs8";
        if(change == "device") selected.loomOptions->device="xdna://0?columns=8";
        writeCard();
        EXPECT_EQ(provider.transcribe(audio, selected, response), ErrorCode::InvalidRequest);
    }
    EXPECT_EQ(text->calls, 0);
    EXPECT_TRUE(ai.getLoadedModels().empty());
}

TEST_F(LoomRecognitionTests, PublishesOnlyValidatedSuccessfullyRetiredResult)
{
    arbiterAI::Loom provider;
    arbiterAI::AudioTranscriptionResponse response;
    for(const std::string &change:{"missing", "duplicate", "text", "complete", "frames", "rate", "terminal"})
    {
        SCOPED_TRACE(change);
        auto event=reply();
        if(change == "text") event["text"]=5;
        if(change == "complete") event["complete"]=false;
        if(change == "frames") event["input_frames"]=2;
        if(change == "rate") event["sample_rate"]=8000;
        text->events={event.dump()}; text->result={};
        if(change == "missing") text->events.clear();
        if(change == "duplicate") text->events.push_back(event.dump());
        if(change == "terminal") text->result={ErrorCode::GenerationError, "terminal device failure", true};
        response.text="stale";
        EXPECT_EQ(provider.transcribe(audio, model, response), ErrorCode::GenerationError);
        EXPECT_TRUE(response.text.empty());
        EXPECT_DOUBLE_EQ(response.duration, -1);
        EXPECT_FALSE(provider.lastErrorDetail().empty());
        EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    }
}

TEST_F(LoomRecognitionTests, DirectGateRejectsAndDurationBoundaryIsExact)
{
    arbiterAI::Loom provider;
    arbiterAI::AudioTranscriptionResponse response;
    const auto validAudio=audio.audio;
    audio.audio.clear();
    arbiterAI::ComputeGate::instance().close("recognition admission");
    EXPECT_EQ(provider.transcribe(audio, model, response), ErrorCode::ServerOverloaded);
    EXPECT_EQ(text->calls, 0);
    arbiterAI::ComputeGate::instance().open();
    audio.audio=validAudio;
    audio.audio.resize(655360*2);
    auto event=reply(); event["input_frames"]=655360; text->events={event.dump()};
    ASSERT_EQ(provider.transcribe(audio, model, response), ErrorCode::Success);
    EXPECT_EQ(text->rawInput.size(), 4u + 655360*2);
    EXPECT_DOUBLE_EQ(response.duration, 40.96);
    audio.audio.push_back(0); audio.audio.push_back(0);
    EXPECT_EQ(provider.transcribe(audio, model, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(text->calls, 1);
}

namespace
{
class LoomSynthesisTests : public LoomTextTests
{
protected:
    void SetUp() override
    {
        LoomTextTests::SetUp();
        model.mode="speech";
        model.loomOptions->bounds.contextTokens=512;
        model.loomOptions->bounds.hostMemoryMb=1;
        model.loomOptions->variant="english-three-voices";
        card["model"]["id"]="kyutai/pocket-tts";
        card["services"]["embed"]={{"kind", "speech"}, {"version", 2},
            {"interface", {{"output", {{"sample_rate", 24000}, {"channels", 1},
                {"block_samples", 1920}, {"internal_dtype", "f32"}, {"pcm_dtype", "s16le"}}}}}};
        card["variants"]["english-three-voices"]=card["variants"]["bfp16ebs8"];
        card["variants"]["english-three-voices"]["services"]["embed"]["voices"]=
            {{"alba", {{"file", {{"path", "alba.wav"}}}}}};
        std::ofstream(root/"alba.wav")<<"prepared fixture voice";
        card["presets"]["embedding"]["variant"]="english-three-voices";
        writeCard();
        std::string error;
        ASSERT_TRUE(arbiterAI::ModelManager::instance().updateModelFromJson(
            arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
        speech.model=model.model; speech.input="Good day."; speech.voice="alba";
        text->events={block(0), block(3), receipt().dump()};
    }
    std::string block(uint64_t position)
    {
        std::string bytes="PCM1";
        for(int i=0; i < 8; ++i) bytes.push_back((position >> (8*i)) & 255);
        bytes.append("\0\x80\0\0\xff\x7f", 6);
        return bytes;
    }
    nlohmann::json receipt()
    {
        return {{"complete", true}, {"output_frames", 6}, {"sample_rate", 24000}, {"channels", 1}};
    }
    arbiterAI::SpeechRequest speech;
};
}

TEST_F(LoomSynthesisTests, MapsStockVoiceAndOrderedPcmToDeclaredWavOrPcm)
{
    arbiterAI::SpeechResponse response;
    ASSERT_EQ(ai.synthesizeSpeech(speech, response), ErrorCode::Success);
    ASSERT_EQ(response.format, "wav");
    ASSERT_EQ(response.audio.size(), 56u);
    EXPECT_EQ(std::string(response.audio.begin(), response.audio.begin()+4), "RIFF");
    EXPECT_EQ(response.audio[24], 192); EXPECT_EQ(response.audio[25], 93);
    EXPECT_EQ(response.model, model.model); EXPECT_EQ(response.provider, "loom");
    EXPECT_DOUBLE_EQ(response.cost, 0);
    EXPECT_EQ(text->request.at("voice"), "alba");
    EXPECT_EQ(text->request.at("input"), "Good day.");
    EXPECT_EQ(text->request.at("speed"), 1); EXPECT_EQ(text->request.at("seed"), 0);
    EXPECT_EQ(text->request.at("response_format"), "pcm");
    const std::vector<uint8_t> pcm(response.audio.begin()+44, response.audio.end());
    EXPECT_EQ(pcm, (std::vector<uint8_t>{0,128,0,0,255,127,0,128,0,0,255,127}));
    speech.responseFormat="pcm"; speech.speed=1;
    ASSERT_EQ(ai.synthesizeSpeech(speech, response), ErrorCode::Success);
    EXPECT_EQ(response.format, "pcm"); EXPECT_EQ(response.audio, pcm);
    speech.responseFormat="wav";
    ASSERT_EQ(ai.synthesizeSpeech(speech, response), ErrorCode::Success);
    EXPECT_EQ(response.audio.size(), 56u);
    EXPECT_EQ(ai.getLoadedModels().size(), 1u);
    EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    EXPECT_TRUE(ai.getLoadedModels().empty());
    // The actual declaration is checked separately through the same builder.
    std::string built;
    ASSERT_EQ(arbiterAI::detail::loomDeclaration(model, built).code, ErrorCode::Success);
    const auto options=nlohmann::json::parse(built).at("definition").at("options");
    EXPECT_EQ(options.at("request_capacity"), 1); EXPECT_EQ(options.at("batch_capacity"), 1);
    EXPECT_EQ(options.at("context_capacity"), 512); EXPECT_EQ(options.at("input_tokens"), 4096);
}

TEST_F(LoomSynthesisTests, RejectsDefaultVoiceUnsupportedControlsAndUnqualifiedCards)
{
    arbiterAI::Loom provider;
    arbiterAI::SpeechResponse response;
    const auto valid=speech;
    for(const std::string &change:{"alloy", "jean", "marius", "emptyvoice", "empty", "nul", "utf8", "long",
        "speed", "nan", "format", "provider", "key", "model"})
    {
        SCOPED_TRACE(change); speech=valid;
        if(change == "alloy") speech.voice=arbiterAI::SpeechRequest{}.voice;
        if(change == "jean" || change == "marius") speech.voice=change;
        if(change == "emptyvoice") speech.voice="";
        if(change == "empty") speech.input="";
        if(change == "nul") speech.input=std::string("hi\0there", 8);
        if(change == "utf8") speech.input="\xff";
        if(change == "long") speech.input.assign(16385, 'a');
        if(change == "speed") speech.speed=1.1;
        if(change == "nan") speech.speed=std::numeric_limits<double>::quiet_NaN();
        if(change == "format") speech.responseFormat="mp3";
        if(change == "provider") speech.provider="openai";
        if(change == "key") speech.api_key="unexpected";
        if(change == "model") speech.model="other";
        EXPECT_EQ(provider.synthesizeSpeech(speech, model, response), ErrorCode::InvalidRequest);
        EXPECT_FALSE(provider.lastErrorDetail().empty());
    }
    speech=valid;
    const auto originalCard=card;
    for(const std::string &change:{"identity", "version", "geometry", "variant", "device", "context", "voice"})
    {
        SCOPED_TRACE(change); card=originalCard; auto selected=model;
        if(change == "identity") card["model"]["id"]="other";
        if(change == "version") card["services"]["embed"]["version"]=1;
        if(change == "geometry") card["services"]["embed"]["interface"]["output"]["sample_rate"]=16000;
        if(change == "variant") selected.loomOptions->variant="bfp16ebs8";
        if(change == "device") selected.loomOptions->device="xdna://0?columns=8";
        if(change == "context") selected.loomOptions->bounds.contextTokens=511;
        if(change == "voice") card["variants"]["english-three-voices"]["services"]["embed"]["voices"]=nlohmann::json::object();
        writeCard();
        EXPECT_EQ(provider.synthesizeSpeech(speech, selected, response), ErrorCode::InvalidRequest);
    }
    EXPECT_EQ(text->calls, 0); EXPECT_TRUE(ai.getLoadedModels().empty());
}

TEST_F(LoomSynthesisTests, PublishesOnlyBoundedOrderedSuccessfullyRetiredAudio)
{
    arbiterAI::Loom provider;
    arbiterAI::SpeechResponse response;
    for(const std::string &change:{"missing", "duplicate", "position", "odd", "oversized", "complete", "frames", "rate", "terminal", "overflow"})
    {
        SCOPED_TRACE(change);
        auto event=receipt(); text->result={};
        text->events={block(0), block(3)};
        if(change == "position") text->events[1]=block(2);
        if(change == "odd") text->events[0].push_back('a');
        if(change == "oversized") text->events[0].append(3840, 'a');
        if(change == "overflow")
        {
            text->events.clear();
            for(int i=0; i < 274; ++i)
            {
                std::string b=block(i*1920); b.resize(12+3840, 0); text->events.push_back(b);
            }
        }
        if(change == "complete") event["complete"]=false;
        if(change == "frames") event["output_frames"]=5;
        if(change == "rate") event["sample_rate"]=16000;
        if(change != "missing") text->events.push_back(event.dump());
        if(change == "duplicate") text->events.push_back(event.dump());
        if(change == "terminal") text->result={ErrorCode::GenerationError, "terminal synthesis failure", true};
        response.audio={1,2,3}; response.format="stale";
        EXPECT_NE(provider.synthesizeSpeech(speech, model, response), ErrorCode::Success);
        EXPECT_TRUE(response.audio.empty()); EXPECT_TRUE(response.format.empty());
        EXPECT_FALSE(provider.lastErrorDetail().empty());
        EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    }
}

TEST_F(LoomSynthesisTests, DirectGateAndInputAllowanceRejectBeforeNativeAdmission)
{
    arbiterAI::Loom provider;
    arbiterAI::SpeechResponse response;
    speech.input.clear();
    arbiterAI::ComputeGate::instance().close("synthesis admission");
    EXPECT_EQ(provider.synthesizeSpeech(speech, model, response), ErrorCode::ServerOverloaded);
    EXPECT_EQ(text->calls, 0);
    arbiterAI::ComputeGate::instance().open();
    speech.input.assign(16384, 'a');
    ASSERT_EQ(provider.synthesizeSpeech(speech, model, response), ErrorCode::Success);
    EXPECT_EQ(text->request.at("input").get<std::string>().size(), 16384u);
    EXPECT_EQ(text->calls, 1);
    speech.input.push_back('a');
    EXPECT_EQ(provider.synthesizeSpeech(speech, model, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(text->calls, 1);
}

namespace
{
class LoomImageTests : public LoomTextTests
{
protected:
    void SetUp() override
    {
        LoomTextTests::SetUp();
        model.mode="image";
        model.loomOptions->bounds.contextTokens=512;
        model.loomOptions->bounds.hostMemoryMb=8;
        model.loomOptions->variant="int8-convrot";
        model.loomOptions->preset="image-bounded-workspace";
        card["model"]["id"]="krea/Krea-2-Turbo";
        card["services"]["embed"]={{"kind", "image"}, {"version", 1},
            {"interface", {{"denoising_steps", 8}}}};
        card["variants"]["int8-convrot"]=card["variants"]["bfp16ebs8"];
        card["presets"]["image-bounded-workspace"]={{"service", "embed"}, {"variant", "int8-convrot"},
            {"programs", "source"}, {"execution", {{"width", 1024}, {"height", 1024}, {"text_tokens", 512}}},
            {"options", {{"workspace_limit_bytes", 805306368}}}};
        writeCard();
        std::string error;
        ASSERT_TRUE(arbiterAI::ModelManager::instance().updateModelFromJson(
            arbiterAI::ModelManager::modelInfoToJson(model), error))<<error;
        bitmap.model=model.model; bitmap.prompt="a red fox in the snow";
        bitmap.size="384x384"; bitmap.seed=42; bitmap.steps=8; bitmap.n=1;
        std::vector<uint8_t> bytes;
        ASSERT_TRUE(arbiterAI::base64Decode("iVBORw0KGgoAAAANSUhEUgAAAYAAAAGACAIAAAArpSLoAAAFWklEQVR4nO3OQQ0AMBAEofNvupUxjyVBAPfuABL9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmNUPgFn9AJjVD4BZ/QCY1Q+AWf0AmPUBmfbhlHRPnSIAAAAASUVORK5CYII=", bytes));
        png.assign(bytes.begin(), bytes.end());
        text->events={png};
    }
    arbiterAI::ImageGenerationRequest bitmap;
    std::string png;
};
}

TEST_F(LoomImageTests, MapsBoundedGeometrySeedAndPngResponseAfterRetirement)
{
    arbiterAI::ImageGenerationResponse response;
    ASSERT_EQ(ai.generateImage(bitmap, response), ErrorCode::Success);
    ASSERT_EQ(response.images.size(), 1u);
    EXPECT_EQ(text->request.at("prompt"), bitmap.prompt);
    EXPECT_EQ(text->request.at("size"), "384x384");
    EXPECT_EQ(text->request.at("seed"), 42);
    EXPECT_EQ(text->request.at("n"), 1);
    EXPECT_EQ(text->request.at("response_format"), "b64_json");
    EXPECT_FALSE(text->request.contains("steps"));
    EXPECT_EQ(response.images[0].b64Json, arbiterAI::base64Encode(std::vector<uint8_t>(png.begin(), png.end())));
    EXPECT_TRUE(response.images[0].url.empty()); EXPECT_TRUE(response.images[0].revisedPrompt.empty());
    EXPECT_EQ(response.model, model.model); EXPECT_EQ(response.provider, "loom");
    EXPECT_EQ(response.cost, 0);
    bitmap.responseFormat="url";
    ASSERT_EQ(ai.generateImage(bitmap, response), ErrorCode::Success);
    EXPECT_TRUE(response.images[0].b64Json.empty());
    EXPECT_EQ(response.images[0].url, "data:image/png;base64," + arbiterAI::base64Encode(std::vector<uint8_t>(png.begin(), png.end())));
    EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    EXPECT_TRUE(ai.getLoadedModels().empty());
    std::string built;
    ASSERT_EQ(arbiterAI::detail::loomDeclaration(model, built).code, ErrorCode::Success);
    const auto definition=nlohmann::json::parse(built).at("definition");
    EXPECT_EQ(definition.at("options").at("workspace_limit_bytes"), 805306368);
}

TEST_F(LoomImageTests, RejectsUnsupportedControlsAndUnqualifiedPackagesBeforeAdmission)
{
    arbiterAI::Loom provider;
    arbiterAI::ImageGenerationResponse response;
    const auto valid=bitmap;
    for(const std::string &change:{"empty", "nul", "utf8", "long", "negative", "count", "steps", "seed", "size", "format", "provider", "key", "model"})
    {
        SCOPED_TRACE(change); bitmap=valid;
        if(change == "empty") bitmap.prompt="";
        if(change == "nul") bitmap.prompt=std::string("a\0b",3);
        if(change == "utf8") bitmap.prompt="\xff";
        if(change == "long") bitmap.prompt.assign(16385, 'a');
        if(change == "negative") bitmap.negativePrompt="";
        if(change == "count") bitmap.n=2;
        if(change == "steps") bitmap.steps=7;
        if(change == "seed") bitmap.seed=-1;
        if(change == "size") bitmap.size="1024x384";
        if(change == "format") bitmap.responseFormat="jpeg";
        if(change == "provider") bitmap.provider="openai";
        if(change == "key") bitmap.api_key="unexpected";
        if(change == "model") bitmap.model="other";
        EXPECT_EQ(provider.generateImage(bitmap, model, response), ErrorCode::InvalidRequest);
        EXPECT_FALSE(provider.lastErrorDetail().empty());
    }
    bitmap=valid; const auto originalCard=card;
    for(const std::string &change:{"identity", "version", "steps", "workspace", "context", "variant", "preset", "device"})
    {
        SCOPED_TRACE(change); card=originalCard; auto selected=model;
        if(change == "identity") card["model"]["id"]="other";
        if(change == "version") card["services"]["embed"]["version"]=2;
        if(change == "steps") card["services"]["embed"]["interface"]["denoising_steps"]=7;
        if(change == "workspace") card["presets"]["image-bounded-workspace"]["options"]["workspace_limit_bytes"]=0;
        if(change == "context") selected.loomOptions->bounds.contextTokens=511;
        if(change == "variant") selected.loomOptions->variant="bfp16ebs8";
        if(change == "preset") selected.loomOptions->preset.reset();
        if(change == "device") selected.loomOptions->device="xdna://0?columns=8";
        writeCard();
        EXPECT_EQ(provider.generateImage(bitmap, selected, response), ErrorCode::InvalidRequest);
    }
    EXPECT_EQ(text->calls, 0); EXPECT_TRUE(ai.getLoadedModels().empty());
}

TEST_F(LoomImageTests, PublishesOnlyOneBoundedValidatedSuccessfullyRetiredPng)
{
    arbiterAI::Loom provider;
    arbiterAI::ImageGenerationResponse response;
    for(const std::string &change:{"missing", "duplicate", "signature", "geometry", "oversized", "terminal"})
    {
        SCOPED_TRACE(change); text->events={png}; text->result={};
        if(change == "missing") text->events.clear();
        if(change == "duplicate") text->events.push_back(png);
        if(change == "signature") text->events[0][0]='x';
        if(change == "geometry") { const auto image=arbiterAI::test::loomColorImage(0); text->events[0].assign(image.imageData.begin(), image.imageData.end()); }
        if(change == "oversized") text->events[0].resize(8*1024*1024, 'a');
        if(change == "terminal") text->result={ErrorCode::GenerationError, "terminal image failure", true};
        response.images.resize(1); response.images[0].url="stale";
        EXPECT_NE(provider.generateImage(bitmap, model, response), ErrorCode::Success);
        EXPECT_TRUE(response.images.empty()); EXPECT_TRUE(response.model.empty());
        EXPECT_FALSE(provider.lastErrorDetail().empty());
        EXPECT_EQ(ai.unloadModel(model.model), ErrorCode::Success);
    }
}

TEST_F(LoomImageTests, DirectGateAndDefaultControlsAreDeliberate)
{
    arbiterAI::Loom provider;
    arbiterAI::ImageGenerationResponse response;
    bitmap.prompt.clear();
    arbiterAI::ComputeGate::instance().close("image admission");
    EXPECT_EQ(provider.generateImage(bitmap, model, response), ErrorCode::ServerOverloaded);
    EXPECT_EQ(text->calls, 0);
    arbiterAI::ComputeGate::instance().open();
    bitmap.prompt="a red fox in the snow";
    bitmap.seed.reset(); bitmap.steps.reset(); bitmap.n.reset(); bitmap.responseFormat.reset();
    ASSERT_EQ(provider.generateImage(bitmap, model, response), ErrorCode::Success);
    EXPECT_EQ(text->request.at("seed"), 0);
    EXPECT_EQ(text->request.at("response_format"), "b64_json");
    bitmap.prompt.assign(16384, 'a');
    EXPECT_EQ(provider.generateImage(bitmap, model, response), ErrorCode::Success);
    bitmap.prompt.push_back('a');
    EXPECT_EQ(provider.generateImage(bitmap, model, response), ErrorCode::InvalidRequest);
    EXPECT_EQ(text->calls, 2);
}
