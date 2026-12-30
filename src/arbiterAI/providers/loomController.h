#ifndef _ARBITERAI_PROVIDERS_LOOMCONTROLLER_H_
#define _ARBITERAI_PROVIDERS_LOOMCONTROLLER_H_

#include "arbiterAI/providers/loomOwner.h"
#include "arbiterAI/telemetryCollector.h"

namespace arbiterAI
{
namespace detail
{

// One residency across facade instances and directly constructed providers.
class LoomController
{
public:
    using Factory=std::function<std::unique_ptr<LoomBackend>(const LoomOptions &, std::string)>;
    explicit LoomController(Factory factory=makeLoomNativeBackend);
    ~LoomController();
    static LoomController &instance();
    LoomResult load(const ModelInfo &model);
    LoomResult unload(const std::string &model);
    LoomResult shutdown();
    LoomResult start();
    std::vector<LoadedModel> loaded() const;
    // Compare the validated selection and enqueue under the same lifecycle lock.
    std::future<LoomResult> submit(const ModelInfo &model, std::string input,
        LoomBackend::Output output, std::shared_ptr<std::atomic<bool>> cancelled={});

private:
    friend struct LoomControllerTestAccess;
    Factory m_factory;
    mutable std::mutex m_mutex;
    std::condition_variable m_changed;
    std::shared_ptr<LoomOwner> m_owner;
    std::string m_model;
    std::string m_selection;
    LoadedModel m_report;
    bool m_loaded=false;
    bool m_transition=false;
    bool m_stopping=false;
};

LoomResult loomDeclaration(const ModelInfo &model, std::string &declaration);

}
}
#endif
