#ifndef _ARBITERAI_CACHEREUSEPOLICY_H_
#define _ARBITERAI_CACHEREUSEPOLICY_H_

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace arbiterAI
{
namespace detail
{

inline int textPrefixReuse(const std::vector<int32_t> &record, const std::vector<int32_t> &prompt)
{
    const size_t limit=std::min(record.size(), prompt.empty()?size_t(0):prompt.size()-1);
    size_t cells=0;
    while(cells<limit&&record[cells]==prompt[cells])
        ++cells;
    return static_cast<int>(cells);
}

inline bool rollbackReachable(int posMin, int cells, int swaReuse)
{
    const int threshold=std::max(0, swaReuse>0?cells-swaReuse+2:cells);
    return posMin<threshold||posMin==0;
}

/// Accepts either resident checkpoints or host anchors without copying their payloads.
template<class CheckpointAt>
int reusableCheckpoint(size_t count, const CheckpointAt &at, int cells, int swaReuse)
{
    for(size_t i=count; i>0; --i)
    {
        const auto &checkpoint=at(i-1);
        if(checkpoint.cells<=static_cast<size_t>(cells)&&checkpoint.posMax<=cells
            &&rollbackReachable(checkpoint.posMin, cells, swaReuse))
            return static_cast<int>(i-1);
    }
    return -1;
}

struct ResumePolicy {
    bool limitedRollback=false;
    int swaReuse=0;
    bool checkpointing=false;
    bool speculative=false;
    bool requiresBoundaryState=false;
};

struct ResumeState {
    int sharedCells=0;
    size_t recordCells=0;
    int posMin=0;
    bool draftInSync=true;
    bool draftValid=true;
    bool multimodal=false;
};

template<class CheckpointAt>
int resumableCells(const ResumePolicy &policy, const ResumeState &state, size_t count, const CheckpointAt &at)
{
    if(policy.speculative&&!state.multimodal&&(!state.draftInSync||!state.draftValid))
        return 0;
    const int cells=state.sharedCells;
    const bool rewind=policy.speculative&&!state.multimodal&&policy.requiresBoundaryState
        &&static_cast<size_t>(cells)<state.recordCells;
    if(cells<=0||(!rewind&&(!policy.limitedRollback||state.multimodal
        ||rollbackReachable(state.posMin, cells, policy.swaReuse))))
        return cells;
    if(!policy.checkpointing)
        return 0;
    const int checkpoint=reusableCheckpoint(count, at, cells, policy.swaReuse);
    return checkpoint<0?0:static_cast<int>(at(checkpoint).cells);
}

enum class ReuseSource { None, Resident, Host };

struct ReuseDecision {
    ReuseSource source=ReuseSource::None;
    int slot=-1;
    size_t cells=0;
};

/// Streaming reduction in slot order: no allocation or token-record copies.
class ReuseSelection {
public:
    explicit ReuseSelection(int promptCells):m_promptCells(promptCells) {}

    void consider(int slot, bool idle, size_t recordCells, int promptBoundary, int sharedCells,
        int usableCells, std::chrono::steady_clock::time_point lastUsed)
    {
        if(!idle)
            return;
        if(usableCells>m_bestCells)
        {
            m_best=slot;
            m_bestCells=usableCells;
        }
        if(usableCells>m_continuedCells&&sharedCells>=std::min(promptBoundary, m_promptCells-1))
        {
            m_continued=slot;
            m_continuedCells=usableCells;
        }
        if(m_empty<0&&recordCells==0)
        {
            m_empty=slot;
            m_emptyCells=usableCells;
        }
        if(m_oldest<0||lastUsed<m_oldestTime)
        {
            m_oldest=slot;
            m_oldestCells=usableCells;
            m_oldestTime=lastUsed;
        }
    }

    int replacement() const { return m_empty>=0?m_empty:m_oldest; }

    ReuseDecision choose(bool hostEnabled=false, size_t hostCells=0, bool namedHost=false) const
    {
        if(m_oldest<0)
            return {};
        if(hostEnabled)
        {
            if(m_best>=0&&!namedHost&&static_cast<size_t>(m_bestCells)>=hostCells)
                return {ReuseSource::Resident, m_best, static_cast<size_t>(m_bestCells)};
            return {hostCells?ReuseSource::Host:ReuseSource::None, replacement(), hostCells};
        }
        if(m_continued>=0)
            return {ReuseSource::Resident, m_continued, static_cast<size_t>(m_continuedCells)};
        const int cells=m_empty>=0?m_emptyCells:m_oldestCells;
        return {cells>0?ReuseSource::Resident:ReuseSource::None, replacement(), static_cast<size_t>(cells)};
    }

private:
    int m_promptCells;
    int m_best=-1;
    int m_bestCells=0;
    int m_continued=-1;
    int m_continuedCells=0;
    int m_empty=-1;
    int m_emptyCells=0;
    int m_oldest=-1;
    int m_oldestCells=0;
    std::chrono::steady_clock::time_point m_oldestTime;
};

} // namespace detail
} // namespace arbiterAI
#endif
