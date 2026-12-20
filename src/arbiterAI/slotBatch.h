#ifndef _ARBITERAI_SLOTBATCH_H_
#define _ARBITERAI_SLOTBATCH_H_

#include "arbiterAI/requestScheduling.h"

#include <vector>

namespace arbiterAI
{
namespace detail
{

template<typename Slots, typename Active, typename Compatible>
std::vector<typename Slots::value_type *> compatibleSlotOrder(Slots &slots,
    typename Slots::value_type *anchor, bool mixed, Active active, Compatible compatible)
{
    std::vector<typename Slots::value_type *> ordered;
    if(mixed&&active(*anchor)&&compatible(*anchor))
        ordered.push_back(anchor);
    for(typename Slots::value_type &slot:slots)
    {
        if((!mixed||&slot!=anchor)&&active(slot)&&compatible(slot))
            ordered.push_back(&slot);
    }
    return ordered;
}

// A step's compatible slots, anchor first. Callbacks append to the real
// target/draft batches; only successful appends spend capacity.
struct SlotBatchRequest {
    bool anchor=false;
    bool speculating=false;
    bool generating=false;
    bool prefilling=false;
    bool yielding=false;
    int32_t priority=0;
    int draftTokens=0;
    std::vector<int> indices;
    int prefillTokens=0;
};

template<typename Pending, typename Draft, typename Prefill>
void assembleSlotBatch(std::vector<SlotBatchRequest> &requests, int capacity, int prefillCap,
    bool mixed, bool priorityTurn, int32_t anchorPriority, int share,
    Pending pending, Draft draft, Prefill prefill)
{
    int remaining=capacity;
    const bool anchorPrefilling=std::any_of(requests.begin(), requests.end(),
        [](const SlotBatchRequest &request) { return request.anchor&&request.prefilling; });
    ActiveBatchBudget activeBudget(capacity, prefillCap, anchorPriority, priorityTurn, anchorPrefilling);
    const int reservedGenerating=static_cast<int>(std::count_if(requests.begin(), requests.end(),
        [](const SlotBatchRequest &request) { return !request.speculating&&request.generating; }));
    for(bool speculating:{true, false})
    {
        for(size_t i=0; i<requests.size(); ++i)
        {
            SlotBatchRequest &request=requests[i];
            if(share>0||request.speculating!=speculating||!request.generating||remaining<=0)
                continue;
            if(mixed&&activeBudget.available(request.anchor)==0)
                continue;
            const int index=pending(i);
            if(index<0)
            {
                if(mixed&&request.anchor)
                    activeBudget.abandonAnchor();
                continue;
            }
            request.indices.push_back(index);
            --remaining;
            if(mixed)
                activeBudget.consume(1, false, request.anchor);
            for(int j=0; j<request.draftTokens; ++j)
            {
                const int room=mixed?activeBudget.available(false):remaining;
                const int draftIndex=room>0?draft(i, j):-1;
                if(draftIndex<0)
                    break;
                request.indices.push_back(draftIndex);
                --remaining;
                if(mixed)
                    activeBudget.consume(1, false, false);
            }
        }
        for(size_t i=0; i<requests.size(); ++i)
        {
            SlotBatchRequest &request=requests[i];
            if(request.speculating!=speculating||!request.prefilling||remaining<=0)
                continue;
            if(share>=0&&request.yielding!=(share>0))
                continue;
            const int room=mixed?activeBudget.prefill(request.anchor, request.priority)
                :prefillTokenBudget(remaining, speculating?reservedGenerating:0, share);
            if(room<=0)
                continue;
            request.prefillTokens=prefill(i, room);
            if(mixed&&request.anchor&&request.prefillTokens==0)
                activeBudget.abandonAnchor();
            remaining-=request.prefillTokens;
            if(mixed)
                activeBudget.consume(request.prefillTokens, true, request.anchor);
        }
    }
}

// Drafts belong to one attempted target batch, including slots skipped for
// capacity. Never carry a proposal into a later turn.
template<typename Tokens, typename Indices>
void retainBatchDraft(Tokens &draft, Indices &indices, const std::vector<int> &batchIndices)
{
    const size_t count=batchIndices.empty()?0:batchIndices.size()-1;
    draft.resize(count);
    indices.clear();
    if(count>0)
        indices.assign(batchIndices.begin(), batchIndices.end());
}

template<typename Iterator, typename Useful, typename Stamp>
bool recordUsefulBatch(ActiveRequestCycle &cycle, bool mixed, Iterator begin, Iterator end,
    Useful useful, Stamp stamp)
{
    if(std::none_of(begin, end, useful))
        return false;
    const uint64_t service=cycle.complete(mixed);
    for(Iterator it=begin; it!=end; ++it)
    {
        if(useful(*it))
            stamp(*it, service);
    }
    return true;
}

class ActiveService {
public:
    uint64_t last() const { return m_last; }
    void admit(ActiveRequestCycle &cycle) { m_last=cycle.admitted(); }
    void served(uint64_t service) { m_last=service; }
    void clear() { m_last=0; }

private:
    uint64_t m_last=0;
};

} // namespace detail
} // namespace arbiterAI

#endif//_ARBITERAI_SLOTBATCH_H_
