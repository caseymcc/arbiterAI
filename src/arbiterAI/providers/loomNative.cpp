#include "arbiterAI/providers/loomOwner.h"
#include "arbiterAI/computeGate.h"

#include <adapter.h>

namespace arbiterAI
{
namespace detail
{

ErrorCode loomNativeError(int status, bool preparing)
{
    switch(status)
    {
        case ARBITER_LOOM_OK: return ErrorCode::Success;
        case ARBITER_LOOM_INVALID: return ErrorCode::InvalidRequest;
        case ARBITER_LOOM_CAPACITY: return ErrorCode::ServerOverloaded;
        case ARBITER_LOOM_UNSUPPORTED: return ErrorCode::NotImplemented;
        case ARBITER_LOOM_CANCELLED: return ErrorCode::Cancelled;
        default: return preparing ? ErrorCode::ModelLoadError : ErrorCode::GenerationError;
    }
}

namespace
{
class NativeBackend : public LoomBackend
{
public:
    NativeBackend(LoomOptions options, std::string declaration):
        m_options(std::move(options)), m_declaration(std::move(declaration))
    {
    }

    LoomResult prepare() override
    {
        const std::pair<bool, uint64_t> gate=ComputeGate::instance().observation();
        if(gate.first)
            return {ErrorCode::ServerOverloaded, "Loom compute gate is closed"};
        const arbiter_loom_session_options options={
            m_options.device.c_str(), m_options.packagePath.c_str(),
            m_declaration.c_str(), static_cast<uint32_t>(m_options.bounds.workers),
            static_cast<uint32_t>(m_options.bounds.maxConcurrency),
            static_cast<uint32_t>(m_options.bounds.contextTokens),
            static_cast<uint64_t>(m_options.bounds.deviceMemoryMb) * 1024 * 1024
        };
        char error[2048]={};
        int status=arbiter_loom_session_allocate(&options, &m_session, error, sizeof(error));
        if(status == ARBITER_LOOM_OK)
        {
            std::pair<bool, uint64_t> expected=gate;
            status=arbiter_loom_session_prepare_controlled(m_session,
                [](void *user) -> int
                {
                    return ComputeGate::instance().observation() !=
                        *static_cast<std::pair<bool, uint64_t> *>(user);
                }, &expected, error, sizeof(error));
        }
        return {loomNativeError(status, true), error};
    }

    LoomResult call(const std::string &input, const Output &output,
        const Cancel &cancel) override
    {
        struct Delivery {
            const Output &output;
            const Cancel &cancel;
            bool failed=false;
        } delivery{output, cancel};
        char error[2048]={};
        const int status=arbiter_loom_session_call(m_session, input.data(), input.size(),
            [](void *user, const char *data, size_t size) noexcept
            {
                Delivery &delivery=*static_cast<Delivery *>(user);
                try
                {
                    delivery.output(std::string(data, size));
                }
                catch(...)
                {
                    delivery.failed=true;
                }
            },
            [](void *user) -> int
            {
                Delivery &delivery=*static_cast<Delivery *>(user);
                return delivery.failed || delivery.cancel();
            }, &delivery, error, sizeof(error));
        if(delivery.failed)
        {
            return {ErrorCode::GenerationError, "Loom output delivery allocation failed", true};
        }
        return {loomNativeError(status), error,
            status == ARBITER_LOOM_FAILURE || status == ARBITER_LOOM_CANCELLED ||
            status == ARBITER_LOOM_CAPACITY};
    }

    LoomResult retire() override
    {
        m_retiredMemory=memory();
        char error[2048]={};
        const int status=arbiter_loom_session_release(&m_session, error, sizeof(error));
        return {loomNativeError(status), error};
    }

    LoomMemory memory() const override
    {
        if(!m_session)
        {
            return m_retiredMemory;
        }
        const arbiter_loom_session_memory native=arbiter_loom_session_memory_observation(m_session);
        if(!native.available)
        {
            return {};
        }
        return {native.managed_peak_bytes, native.elastic != 0};
    }

private:
    const LoomOptions m_options;
    const std::string m_declaration;
    arbiter_loom_session *m_session=nullptr;
    LoomMemory m_retiredMemory;
};
}

std::unique_ptr<LoomBackend> makeLoomNativeBackend(
    const LoomOptions &options, std::string declaration)
{
    return std::make_unique<NativeBackend>(options, std::move(declaration));
}

}
}
