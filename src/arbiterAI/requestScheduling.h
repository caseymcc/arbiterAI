#ifndef _ARBITERAI_REQUESTSCHEDULING_H_
#define _ARBITERAI_REQUESTSCHEDULING_H_

#include <algorithm>
#include <cstdint>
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

class ActiveRequestCycle {
public:
    bool priorityTurn() const { return m_choices!=3; }
    uint64_t admitted() { return ++m_clock; }
    uint64_t complete(bool mixed)
    {
        if(mixed)
            m_choices=(m_choices+1)%4;
        return ++m_clock;
    }

private:
    unsigned m_choices=0;
    uint64_t m_clock=0;
};

template<typename Iterator, typename Runnable, typename Priority>
bool mixedActivePriorities(Iterator begin, Iterator end, Runnable runnable, Priority priority)
{
    Iterator first=end;
    for(Iterator it=begin; it!=end; ++it)
    {
        if(!runnable(*it))
            continue;
        if(first==end)
            first=it;
        else if(priority(*it)!=priority(*first))
            return true;
    }
    return false;
}

template<typename LegacyShare>
int activePrefillShare(bool mixed, double &yieldedMs, LegacyShare legacyShare)
{
    if(mixed)
    {
        yieldedMs=0.0;
        return -1;
    }
    return legacyShare();
}

template<typename Iterator, typename Runnable, typename Priority, typename LastService, typename Arrival>
Iterator selectActiveAnchor(Iterator begin, Iterator end, const ActiveRequestCycle &cycle,
    Runnable runnable, Priority priority, LastService lastService, Arrival arrival)
{
    Iterator selected=end;
    for(Iterator it=begin; it!=end; ++it)
    {
        if(!runnable(*it))
            continue;
        if(selected==end)
        {
            selected=it;
            continue;
        }
        if(cycle.priorityTurn()&&priority(*it)!=priority(*selected))
        {
            if(priority(*it)<priority(*selected))
                selected=it;
            continue;
        }
        if(lastService(*it)<lastService(*selected)
            ||(lastService(*it)==lastService(*selected)&&arrival(*it)<arrival(*selected)))
            selected=it;
    }
    return selected;
}

template<typename Iterator, typename Runnable, typename Text, typename Priority, typename LastService, typename Arrival>
Iterator selectMixedActiveAnchor(Iterator begin, Iterator end, const ActiveRequestCycle &cycle,
    Runnable runnable, Text text, Priority priority, LastService lastService, Arrival arrival)
{
    return selectActiveAnchor(begin, end, cycle,
        [&](const typename std::iterator_traits<Iterator>::value_type &request)
        {
            return runnable(request)&&(!cycle.priorityTurn()||text(request));
        }, priority, lastService, arrival);
}

// One shared prefill allowance, with one useful token held for the anchor.
class ActiveBatchBudget {
public:
    ActiveBatchBudget(int capacity, int prefillCap, int32_t priority, bool priorityTurn,
        bool anchorPrefilling=false)
        :m_remaining(capacity), m_prefill(std::min(capacity, prefillCap)),
        m_priority(priority), m_priorityTurn(priorityTurn), m_anchorPrefilling(anchorPrefilling) {}

    int available(bool anchor) const
    {
        return std::max(0, m_remaining-(!anchor&&m_anchorPending?1:0));
    }
    int prefill(bool anchor, int32_t priority) const
    {
        if(m_priorityTurn&&priority>m_priority)
            return 0;
        const int reserved=!anchor&&m_anchorPending&&m_anchorPrefilling?1:0;
        return std::min(available(anchor), std::max(0, m_prefill-reserved));
    }
    void consume(int count, bool prefill, bool anchor)
    {
        m_remaining-=count;
        if(prefill)
            m_prefill-=count;
        if(anchor&&count>0)
            m_anchorPending=false;
    }
    void abandonAnchor() { m_anchorPending=false; }

private:
    int m_remaining;
    int m_prefill;
    int32_t m_priority;
    bool m_priorityTurn;
    bool m_anchorPrefilling;
    bool m_anchorPending=true;
};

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
