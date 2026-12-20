#ifndef _ARBITERAI_REQUESTSCHEDULING_H_
#define _ARBITERAI_REQUESTSCHEDULING_H_

#include <algorithm>
#include <iterator>
#include <mutex>
#include <utility>

namespace arbiterAI
{
namespace detail
{

// Each worker owns a cycle; queue order is arrival at that stage.
class WaitingRequestCycle {
public:
    bool priorityTurn() const { return m_choices!=3; }
    void complete(bool served)
    {
        if(served)
            m_choices=(m_choices+1)%4;
    }

private:
    unsigned m_choices=0;
};

template<typename Queue, typename Priority, typename Ready, typename Service>
bool serveWaitingRequest(Queue &queue, std::mutex &mutex, WaitingRequestCycle &cycle,
    Priority priority, Ready ready, Service service)
{
    typename Queue::value_type request;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if(queue.empty()||!ready())
            return false;
        typename Queue::iterator selected=queue.begin();
        if(cycle.priorityTurn())
        {
            for(typename Queue::iterator it=std::next(selected); it!=queue.end(); ++it)
            {
                if(priority(*it)<priority(*selected))
                    selected=it;
            }
        }
        request=std::move(*selected);
        queue.erase(selected);
    }
    cycle.complete(service(request));
    return true;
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
