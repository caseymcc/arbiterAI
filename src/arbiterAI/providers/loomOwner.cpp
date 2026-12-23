#include "arbiterAI/providers/loomOwner.h"
#include "arbiterAI/computeGate.h"

#include <chrono>
#include <exception>

namespace arbiterAI
{
namespace detail
{

namespace
{
std::future<LoomResult> rejected(ErrorCode code, const char *message)
{
    std::promise<LoomResult> promise;
    promise.set_value({code, message});
    return promise.get_future();
}
}

LoomOwner::LoomOwner(const LoomBounds &bounds, std::unique_ptr<LoomBackend> backend):
    m_bounds(bounds), m_backend(std::move(backend)),
    m_ready(m_readyPromise.get_future().share()), m_thread(&LoomOwner::work, this)
{
}

LoomOwner::~LoomOwner()
{
    // A platform release failure never permits deleting a live backend. Explicit
    // close exposes that error for retry; final destruction must keep joining.
    while(close().code != ErrorCode::Success)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    m_thread.join();
}

LoomResult LoomOwner::ready()
{
    if(std::this_thread::get_id() == m_thread.get_id())
    {
        return {ErrorCode::InvalidRequest, "Reentrant Loom owner wait"};
    }
    return m_ready.get();
}

std::future<LoomResult> LoomOwner::submit(std::string input, LoomBackend::Output output,
    std::shared_ptr<std::atomic<bool>> cancelled)
{
    if(std::this_thread::get_id() == m_thread.get_id())
    {
        return rejected(ErrorCode::InvalidRequest, "Reentrant Loom owner submission");
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::pair<bool, uint64_t> gate=ComputeGate::instance().observation();
    if(gate.first)
    {
        return rejected(ErrorCode::ServerOverloaded, "Loom compute gate is closed");
    }
    if(!m_snapshot.accepting)
    {
        return rejected(ErrorCode::ModelNotLoaded, "Loom admission is closed");
    }
    // Count the reserved execution slot before the worker takes its first turn.
    // max_queue=0 allows one executing request and no waiting request.
    if(m_snapshot.active + m_queue.size() >= 1u + static_cast<size_t>(m_bounds.maxQueue))
    {
        return rejected(ErrorCode::ServerOverloaded, "Loom request queue is full");
    }
    const uint64_t limit=static_cast<uint64_t>(m_bounds.hostMemoryMb) * 1024 * 1024;
    if(input.size() > limit - m_snapshot.inputBytes)
    {
        return rejected(ErrorCode::ServerOverloaded, "Loom retained input byte budget exhausted");
    }
    Command command;
    command.input=std::move(input);
    command.output=std::move(output);
    command.cancelled=std::move(cancelled);
    command.gateEpoch=gate.second;
    std::future<LoomResult> result=command.result.get_future();
    const size_t bytes=command.input.size();
    m_queue.push_back(std::move(command));
    m_snapshot.inputBytes+=bytes;
    m_snapshot.queued=m_queue.size();
    m_wake.notify_one();
    return result;
}

LoomResult LoomOwner::close()
{
    if(std::this_thread::get_id() == m_thread.get_id())
    {
        return {ErrorCode::InvalidRequest, "Reentrant Loom owner close"};
    }
    std::shared_future<LoomResult> closing;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_snapshot.retired)
        {
            return {};
        }
        m_snapshot.accepting=false;
        if(!m_closeRequested)
        {
            m_closePromise=std::promise<LoomResult>();
            m_closing=m_closePromise.get_future().share();
            m_closeRequested=true;
        }
        closing=m_closing;
        m_wake.notify_one();
    }
    return closing.get();
}

LoomOwnerSnapshot LoomOwner::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

void LoomOwner::work()
{
    LoomResult prepared;
    const std::pair<bool, uint64_t> gate=ComputeGate::instance().observation();
    if(gate.first)
    {
        prepared={ErrorCode::ServerOverloaded, "Loom compute gate is closed"};
    }
    else if(!m_backend || m_bounds.maxConcurrency < 1 || m_bounds.maxConcurrency > 64 ||
        m_bounds.maxQueue < 0 || m_bounds.maxQueue > 1024 ||
        m_bounds.maxResidentPackages != 1 || m_bounds.workers < 1 ||
        m_bounds.workers > 64 || m_bounds.contextTokens < 1 ||
        m_bounds.hostMemoryMb < 1 || m_bounds.deviceMemoryMb < 1)
    {
        prepared={ErrorCode::InvalidRequest, "Invalid Loom owner bounds/backend"};
    }
    else
    {
        prepared=m_backend->prepare();
        if(prepared.code == ErrorCode::Success &&
            ComputeGate::instance().observation() != gate)
        {
            prepared={ErrorCode::Cancelled, "Loom load interrupted by compute gate", true};
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot.accepting=prepared.code == ErrorCode::Success && !m_closeRequested;
        m_snapshot.memory=m_backend ? m_backend->memory() : LoomMemory{};
    }
    m_readyPromise.set_value(prepared);
    for(;;)
    {
        Command command;
        bool terminalFailure=false;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_wake.wait(lock, [this] { return m_closeRequested || !m_queue.empty(); });
            if(m_queue.empty())
            {
                lock.unlock();
                const LoomResult retired=m_backend ? m_backend->retire() : LoomResult{};
                const LoomMemory memory=m_backend ? m_backend->memory() : LoomMemory{};
                lock.lock();
                m_snapshot.memory=memory;
                m_snapshot.retired=retired.code == ErrorCode::Success;
                m_closeRequested=false;
                m_closePromise.set_value(retired);
                if(m_snapshot.retired)
                {
                    return;
                }
                continue;
            }
            command=std::move(m_queue.front());
            m_queue.pop_front();
            m_snapshot.queued=m_queue.size();
            m_snapshot.active=1;
            terminalFailure=m_terminalFailure;
        }
        bool callbackFailed=false;
        const LoomBackend::Cancel cancel=[&command, &callbackFailed]
        {
            const std::pair<bool, uint64_t> gate=ComputeGate::instance().observation();
            return callbackFailed || gate.first || gate.second != command.gateEpoch ||
                (command.cancelled && command.cancelled->load());
        };
        const LoomBackend::Output output=[&command, &callbackFailed](const std::string &chunk)
        {
            if(!callbackFailed && command.output)
            {
                try
                {
                    command.output(chunk);
                }
                catch(...)
                {
                    // Exceptions must not cross a native callback. Cancellation
                    // withdraws interest; the backend still joins its borrower.
                    callbackFailed=true;
                }
            }
        };
        LoomResult result=terminalFailure ?
            LoomResult{ErrorCode::ModelNotLoaded, "Loom native session has failed"} : cancel() ?
            LoomResult{ErrorCode::Cancelled, "Loom request cancelled before admission"} :
            m_backend->call(command.input, output, cancel);
        if(callbackFailed)
        {
            result={ErrorCode::GenerationError, "Loom output callback failed", result.terminal};
        }
        const LoomMemory memory=m_backend->memory();
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snapshot.active=0;
            m_snapshot.inputBytes-=command.input.size();
            m_snapshot.memory=memory;
            if(result.terminal)
            {
                m_snapshot.accepting=false;
                m_terminalFailure=true;
            }
        }
        command.result.set_value(result);
    }
}

}
}
