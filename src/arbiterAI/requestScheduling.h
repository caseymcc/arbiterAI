#ifndef _ARBITERAI_REQUESTSCHEDULING_H_
#define _ARBITERAI_REQUESTSCHEDULING_H_

#include <algorithm>
#include <utility>

namespace arbiterAI
{
namespace detail
{

// Internal scheduling decisions shared by the workers and model-free tests.
template<typename Queue>
typename Queue::value_type takeWaitingRequest(Queue &queue)
{
    typename Queue::value_type request=std::move(queue.front());
    queue.pop_front();
    return request;
}

template<typename Iterator, typename Runnable, typename LastService>
Iterator selectActiveRequest(Iterator begin, Iterator end, Runnable runnable, LastService lastService)
{
    Iterator selected=end;
    for(Iterator it=begin; it!=end; ++it)
    {
        if(runnable(*it)&&(selected==end||lastService(*it)<lastService(*selected)))
            selected=it;
    }
    return selected;
}

inline int prefillTokenBudget(int budget, int reservedGenerating, int share)
{
    const int room=budget-reservedGenerating;
    return share>0?std::min(room, share):room;
}

inline int draftTokenBudget(int contextRoom, int tokensLeft, int budget, int generating,
    int maxDraft, int requestMax)
{
    int count=std::min({contextRoom-2, tokensLeft-1, budget/generating-1, maxDraft});
    if(requestMax>=0)
        count=std::min(count, requestMax);
    return count;
}

} // namespace detail
} // namespace arbiterAI

#endif//_ARBITERAI_REQUESTSCHEDULING_H_
