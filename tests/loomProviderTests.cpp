#include <gtest/gtest.h>

#include "arbiterAI/providers/loomOwner.h"
#include <adapter.h>

#include <chrono>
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
