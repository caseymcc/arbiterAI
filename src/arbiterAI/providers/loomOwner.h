#ifndef _ARBITERAI_PROVIDERS_LOOMOWNER_H_
#define _ARBITERAI_PROVIDERS_LOOMOWNER_H_

#include "arbiterAI/arbiterAI.h"
#include "arbiterAI/modelManager.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace arbiterAI
{
namespace detail
{

struct LoomResult {
    ErrorCode code=ErrorCode::Success;
    std::string diagnostic;
    bool terminal=false;
};

struct LoomMemory {
    std::optional<uint64_t> managedPeakBytes;
    std::optional<bool> elasticBacking;
};

// Private C++17 boundary. A backend returns from call only after its receipt's
// CPU borrowers retire; retire additionally joins native model/device captures.
// Every method and output callback runs on the same outer owner thread.
class LoomBackend
{
public:
    using Output=std::function<void(const std::string &)>;
    using Cancel=std::function<bool()>;
    virtual ~LoomBackend()=default;
    virtual LoomResult prepare()=0;
    virtual LoomResult call(const std::string &input, const Output &output,
        const Cancel &cancel)=0;
    virtual LoomResult retire()=0;
    virtual LoomMemory memory() const { return {}; }
};

struct LoomOwnerSnapshot {
    size_t active=0;
    size_t queued=0;
    uint64_t inputBytes=0;
    bool accepting=false;
    bool retired=false;
    LoomMemory memory;
};

class LoomOwner
{
public:
    LoomOwner(const LoomBounds &bounds, std::unique_ptr<LoomBackend> backend);
    ~LoomOwner();
    LoomOwner(const LoomOwner &)=delete;
    LoomOwner &operator=(const LoomOwner &)=delete;

    LoomResult ready();
    std::future<LoomResult> submit(std::string input, LoomBackend::Output output,
        std::shared_ptr<std::atomic<bool>> cancelled={});
    // Closes admission atomically, drains accepted commands, then retires.
    // Failure preserves the backend; a subsequent close explicitly retries.
    LoomResult close();
    LoomOwnerSnapshot snapshot() const;
    bool onWorkerThread() const { return std::this_thread::get_id() == m_thread.get_id(); }

private:
    struct Command {
        std::string input;
        LoomBackend::Output output;
        std::shared_ptr<std::atomic<bool>> cancelled;
        uint64_t gateEpoch=0;
        std::promise<LoomResult> result;
    };
    void work();
    const LoomBounds m_bounds;
    std::unique_ptr<LoomBackend> m_backend;
    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<Command> m_queue;
    LoomOwnerSnapshot m_snapshot;
    std::promise<LoomResult> m_readyPromise;
    std::shared_future<LoomResult> m_ready;
    std::promise<LoomResult> m_closePromise;
    std::shared_future<LoomResult> m_closing;
    bool m_closeRequested=false;
    bool m_terminalFailure=false;
    std::thread m_thread;
};

// Descriptor is a local, upstream-validated deployment declaration. The facade
// builds it only after its path/package/capability checks (lifecycle step).
std::unique_ptr<LoomBackend> makeLoomNativeBackend(
    const LoomOptions &options, std::string declaration);
ErrorCode loomNativeError(int status, bool preparing=false);

}
}

#endif
