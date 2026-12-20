#ifndef _ARBITERAI_INFERENCEPROGRESS_H_
#define _ARBITERAI_INFERENCEPROGRESS_H_

#include <chrono>
#include <mutex>

namespace arbiterAI
{

/// One request's live accounting, independent of reusable engine slots.
/// Engine/provider writers only copy scalars under this lock; they must never
/// call callbacks or acquire scheduler/runtime/engine locks while holding it.
class InferenceProgress {
public:
    using Clock=std::chrono::steady_clock;
    struct Snapshot {
        int completionTokens=0;
        bool slotStarted=false;
        Clock::time_point slotStart;
        bool promptFinished=false;
        int promptTokens=0;
        int cachedPromptTokens=0;
        double promptTimeMs=0.0;
        Clock::time_point generationStart;
        bool finished=false;
        double generationTimeMs=0.0;
    };

    Snapshot snapshot() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_snapshot;
    }

    void startSlot(Clock::time_point now)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(!m_snapshot.finished&&!m_snapshot.slotStarted)
        {
            m_snapshot.slotStart=now;
            m_snapshot.slotStarted=true;
        }
    }

    void beginGeneration(int promptTokens, int cachedPromptTokens, double promptTimeMs, Clock::time_point now)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_snapshot.finished||m_snapshot.promptFinished)
            return;
        m_snapshot.promptTokens=promptTokens;
        m_snapshot.cachedPromptTokens=cachedPromptTokens;
        m_snapshot.promptTimeMs=promptTimeMs;
        m_snapshot.generationStart=now;
        m_snapshot.promptFinished=true;
    }

    /// Called at the provider's successful final-usage count increments.
    void countedToken(int count)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(!m_snapshot.finished)
            m_snapshot.completionTokens=count;
    }

    void finish(double generationTimeMs)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_snapshot.finished)
            return;
        m_snapshot.generationTimeMs=generationTimeMs;
        m_snapshot.finished=true;
    }

private:
    mutable std::mutex m_mutex;
    Snapshot m_snapshot;
};

} // namespace arbiterAI

#endif
