#include "arbiterAI/sessionCache.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <new>
#include <utility>

namespace arbiterAI
{
namespace
{
size_t chunkCount(size_t tokens)
{
    return tokens/SessionCache::ChunkTokens+(tokens%SessionCache::ChunkTokens!=0);
}

uint64_t tokenHash(const int32_t *tokens, size_t count)
{
    uint64_t result=14695981039346656037ULL;
    for(size_t i=0; i<count; ++i)
    {
        result^=static_cast<uint32_t>(tokens[i]);
        result*=1099511628211ULL;
    }
    return result;
}

bool addArray(size_t &bytes, size_t count, size_t element)
{
    if(count>(std::numeric_limits<size_t>::max()-bytes)/element)
        return false;
    bytes+=count*element;
    return true;
}

bool validBlob(SessionCache::Blob blob, size_t bytes)
{
    return blob.offset<=bytes&&blob.size<=bytes-blob.offset;
}
}

bool SessionCache::Adapter::operator==(const Adapter &other) const
{
    return identity==other.identity&&(scale==other.scale||(std::isnan(scale)&&std::isnan(other.scale)));
}

SessionCache::Affinity SessionCache::Affinity::completed(const std::optional<std::string> &key,
    uint64_t order, bool cachePrompt, bool success, bool valid, std::chrono::steady_clock::time_point now)
{
    if(!key||key->empty()||!order||!cachePrompt||!success||!valid)
        return {};
    return {*key, order, now};
}

bool SessionCache::Affinity::preferredTo(const Affinity &other) const
{
    return *this&&(!other||(key==other.key&&order>other.order));
}

bool SessionCache::Affinity::protectedAt(std::chrono::steady_clock::time_point now, int seconds) const
{
    return *this&&seconds>0&&now-successfulUse<std::chrono::seconds(seconds);
}

SessionCache::Affinity SessionCache::Entry::affinity() const
{
    return m_affinityOrder?Affinity{std::string(affinityKey()), m_affinityOrder, m_successfulUse}:Affinity();
}

struct SessionCache::Impl {
    mutable std::mutex mutex;
    Snapshot stats;
    Hash hash;
    Entry *first=nullptr;
    Entry *last=nullptr;
    uint64_t nextIdentity=0;

    explicit Impl(size_t cap, Hash hashFunction):hash(hashFunction?hashFunction:tokenHash)
    {
        stats.capBytes=cap;
    }
    ~Impl()
    {
        while(first)
        {
            Entry *entry=first;
            first=entry->m_next;
            delete entry;
        }
    }
    void unlink(Entry *entry)
    {
        if(entry->m_previous)
            entry->m_previous->m_next=entry->m_next;
        else
            first=entry->m_next;
        if(entry->m_next)
            entry->m_next->m_previous=entry->m_previous;
        else
            last=entry->m_previous;
    }
    void append(Entry *entry)
    {
        ++stats.revision;
        entry->m_previous=last;
        entry->m_next=nullptr;
        if(last)
            last->m_next=entry;
        else
            first=entry;
        last=entry;
    }
    void destroy(Entry *entry)
    {
        unlink(entry);
        stats.retainedBytes-=entry->m_ownedBytes;
        delete entry;
    }
    void retire(Entry *entry)
    {
        if(entry->m_searchable)
        {
            ++stats.revision;
            entry->m_searchable=false;
            --stats.entries;
        }
        if(entry->m_pins==0)
            destroy(entry);
    }
    bool protectedEntry(const Entry &entry) const
    {
        const Generation &scope=*entry.m_scope;
        if(!entry.m_searchable||!scope.m_valid||!entry.m_affinityOrder
            ||entry.m_residentOrder>=entry.m_affinityOrder||scope.m_protectionSeconds<=0
            ||scope.m_now()-entry.m_successfulUse>=std::chrono::seconds(scope.m_protectionSeconds))
            return false;
        // Protect one surviving copy of the newest publication, using the
        // existing LRU order to choose among equal-order copies.
        for(const Entry *other=first; other; other=other->m_next)
        {
            if(other->m_searchable&&other->m_scope==entry.m_scope&&other->affinityKey()==entry.affinityKey()
                &&other->m_affinityOrder>entry.m_affinityOrder)
                return false;
        }
        for(const Entry *other=entry.m_next; other; other=other->m_next)
        {
            if(other->m_searchable&&other->m_scope==entry.m_scope&&other->affinityKey()==entry.affinityKey()
                &&other->m_affinityOrder==entry.m_affinityOrder)
                return false;
        }
        return true;
    }
    bool makeRoom(size_t bytes)
    {
        // Subtraction avoids overflow even for a size_t-max budget.
        auto fits=[&]()
        {
            return bytes<=stats.capBytes&&stats.retainedBytes<=stats.capBytes-bytes
                &&stats.reservedBytes<=stats.capBytes-bytes-stats.retainedBytes;
        };
        if(bytes>stats.capBytes)
            return false;
        for(int pass=0; pass<2&&!fits(); ++pass)
        {
            for(Entry *entry=first; !fits()&&entry;)
            {
                Entry *next=entry->m_next;
                if(entry->m_pins==0&&(pass==1||!protectedEntry(*entry)))
                {
                    ++stats.evictions;
                    retire(entry);
                }
                entry=next;
            }
        }
        return fits();
    }
    void peak()
    {
        stats.peakOwnedBytes=std::max(stats.peakOwnedBytes, stats.retainedBytes+stats.reservedBytes);
    }
    bool keyWorkspaceFits(size_t adapterCount) const
    {
        if(adapterCount>std::numeric_limits<size_t>::max()/sizeof(Adapter))
            return false;
        const size_t bytes=adapterCount*sizeof(Adapter);
        return bytes<=stats.capBytes&&stats.retainedBytes<=stats.capBytes-bytes
            &&stats.reservedBytes<=stats.capBytes-bytes-stats.retainedBytes;
    }
    bool valid(const Entry &entry) const
    {
        if(entry.target.size==0||entry.promptCells>entry.m_layout.tokens
            ||!validBlob(entry.target, entry.m_layout.stateBytes)
            ||!validBlob(entry.draft, entry.m_layout.stateBytes)
            ||!validBlob(entry.drafter, entry.m_layout.stateBytes))
            return false;
        for(size_t i=0; i<entry.m_layout.anchors; ++i)
        {
            const Anchor &anchor=entry.m_anchors[i];
            if(anchor.cells==0||anchor.cells>entry.m_layout.tokens||anchor.target.size==0
                ||!validBlob(anchor.target, entry.m_layout.stateBytes)
                ||!validBlob(anchor.draft, entry.m_layout.stateBytes)
                ||!validBlob(anchor.drafter, entry.m_layout.stateBytes))
                return false;
        }
        return true;
    }
    size_t commonPrefix(const Entry &entry, const int32_t *prompt, size_t limit, size_t bestCells) const
    {
        size_t upperBound=limit;
        for(size_t offset=0; offset+ChunkTokens<=limit; offset+=ChunkTokens)
        {
            if(entry.m_hashes[offset/ChunkTokens]!=hash(prompt+offset, ChunkTokens))
            {
                upperBound=offset+ChunkTokens;
                break;
            }
        }
        // Skip token verification only when this candidate cannot beat the
        // current winner. Collisions can inflate this bound, never the result.
        if(upperBound<=bestCells)
            return 0;
        size_t common=0;
        while(common<upperBound&&entry.m_tokens[common]==prompt[common])
            ++common;
        return common;
    }
    Entry *find(const Scope &scope, const Adapter *adapters, size_t adapterCount,
        const int32_t *prompt, size_t promptTokens, const Eligibility &eligible, size_t &bestCells,
        std::string_view preferredKey={}, uint64_t minimumOrder=0) const
    {
        Entry *best=nullptr;
        bestCells=0;
        if(stats.capBytes>0&&scope&&scope->m_valid&&prompt&&promptTokens>1&&eligible)
        {
            uint64_t preferredOrder=minimumOrder;
            if(!preferredKey.empty())
            {
                for(Entry *entry=first; entry; entry=entry->m_next)
                {
                    if(entry->m_searchable&&entry->m_scope==scope&&entry->affinityKey()==preferredKey)
                        preferredOrder=std::max(preferredOrder, entry->affinityOrder());
                }
            }
            bool bestNamed=false;
            for(Entry *entry=last; entry; entry=entry->m_previous)
            {
                if(!entry->m_searchable||entry->m_scope!=scope||entry->m_layout.adapters!=adapterCount)
                    continue;
                if(adapterCount&&(!adapters||!std::equal(adapters, adapters+adapterCount, entry->adapters())))
                    continue;
                const bool named=!preferredKey.empty()&&entry->affinityKey()==preferredKey
                    &&entry->affinityOrder()!=0&&entry->affinityOrder()==preferredOrder;
                if(bestNamed&&!named)
                    continue;
                const size_t threshold=named&&!bestNamed?0:bestCells;
                const size_t common=commonPrefix(*entry, prompt,
                    std::min(promptTokens-1, entry->m_layout.tokens), threshold);
                if(common<=threshold)
                    continue;
                const size_t cells=eligible(*entry, common);
                if(cells>threshold&&cells<=common)
                {
                    best=entry;
                    bestCells=cells;
                    bestNamed=named;
                }
            }
        }
        return best;
    }

};

SessionCache::SessionCache(size_t capBytes, Hash hash):m_impl(std::make_shared<Impl>(capBytes, hash)) {}
SessionCache::~SessionCache()=default;

SessionCache::Scope SessionCache::newGeneration()
{
    return std::make_shared<Generation>();
}

void SessionCache::setProtection(const Scope &scope, int seconds, Clock now)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if(scope&&now)
    {
        scope->m_protectionSeconds=std::max(0, seconds);
        scope->m_now=std::move(now);
    }
}

size_t SessionCache::ownedBytes(const Layout &layout)
{
    size_t bytes=sizeof(Entry);
    if(layout.tokens==0||layout.stateBytes==0
        ||!addArray(bytes, layout.tokens, sizeof(int32_t))
        ||!addArray(bytes, layout.adapters, sizeof(Adapter))
        ||!addArray(bytes, layout.anchors, sizeof(Anchor))
        ||!addArray(bytes, chunkCount(layout.tokens), sizeof(uint64_t))
        ||!addArray(bytes, layout.stateBytes, sizeof(uint8_t))
        ||!addArray(bytes, layout.affinityBytes, sizeof(char))
        ||bytes>static_cast<size_t>(std::numeric_limits<ptrdiff_t>::max()))
        return 0;
    return bytes;
}

SessionCache::Reservation SessionCache::reserve(const Scope &scope, const Layout &layout)
{
    return reserve(scope, layout, {});
}

SessionCache::Reservation SessionCache::reserve(const Scope &scope, const Layout &requested,
    const Affinity &affinity, uint64_t residentOrder)
{
    Layout layout=requested;
    layout.affinityBytes=affinity?affinity.key.size():0;
    const size_t bytes=ownedBytes(layout);
    if(!scope||!scope->m_valid||bytes==0)
        return {};
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if(!scope->m_valid||!m_impl->makeRoom(bytes))
            return {};
        m_impl->stats.reservedBytes+=bytes;
        m_impl->peak();
    }
    // Charge before any entry/payload allocation. No copies or temporary index.
    std::unique_ptr<Entry> entry(new(std::nothrow) Entry);
    if(entry)
    {
        entry->m_layout=layout;
        entry->m_scope=scope;
        entry->m_ownedBytes=bytes;
        entry->m_tokens.reset(new(std::nothrow) int32_t[layout.tokens]());
        if(layout.adapters)
            entry->m_adapters.reset(new(std::nothrow) Adapter[layout.adapters]());
        if(layout.anchors)
            entry->m_anchors.reset(new(std::nothrow) Anchor[layout.anchors]());
        entry->m_hashes.reset(new(std::nothrow) uint64_t[chunkCount(layout.tokens)]());
        entry->m_state.reset(new(std::nothrow) uint8_t[layout.stateBytes]);
        if(layout.affinityBytes)
        {
            entry->m_affinityKey.reset(new(std::nothrow) char[layout.affinityBytes]);
            if(entry->m_affinityKey)
            {
                std::copy(affinity.key.begin(), affinity.key.end(), entry->m_affinityKey.get());
                entry->m_affinityOrder=affinity.order;
                entry->m_residentOrder=residentOrder;
                entry->m_successfulUse=affinity.successfulUse;
            }
        }
    }
    if(!entry||!entry->m_tokens||!entry->m_hashes||!entry->m_state
        ||(layout.adapters&&!entry->m_adapters)||(layout.anchors&&!entry->m_anchors)
        ||(layout.affinityBytes&&!entry->m_affinityKey))
    {
        // Free partially allocated arrays before releasing their charge.
        entry.reset();
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->stats.reservedBytes-=bytes;
        ++m_impl->stats.saveFailures;
        return {};
    }
    return Reservation(m_impl, std::move(entry));
}

SessionCache::Workspace SessionCache::workspace(size_t bytes)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if(!m_impl->makeRoom(bytes))
        return {};
    m_impl->stats.reservedBytes+=bytes;
    m_impl->peak();
    return Workspace(m_impl, bytes);
}
SessionCache::Workspace::Workspace(std::shared_ptr<Impl> impl, size_t bytes)
    :m_impl(std::move(impl)), m_bytes(bytes) {}
SessionCache::Workspace::~Workspace() { release(); }
SessionCache::Workspace::Workspace(Workspace &&other) noexcept
    :m_impl(std::move(other.m_impl)), m_bytes(other.m_bytes) {}
SessionCache::Workspace &SessionCache::Workspace::operator=(Workspace &&other) noexcept
{
    if(this!=&other)
    {
        release();
        m_impl=std::move(other.m_impl);
        m_bytes=other.m_bytes;
    }
    return *this;
}
void SessionCache::Workspace::release()
{
    if(!m_impl)
        return;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->stats.reservedBytes-=m_bytes;
    }
    m_impl.reset();
}

SessionCache::Reservation::Reservation(std::shared_ptr<Impl> impl, std::unique_ptr<Entry> entry)
    :m_impl(std::move(impl)), m_entry(std::move(entry)) {}
SessionCache::Reservation::~Reservation() { release(false); }
SessionCache::Reservation::Reservation(Reservation &&other) noexcept=default;
SessionCache::Reservation &SessionCache::Reservation::operator=(Reservation &&other) noexcept
{
    if(this!=&other)
    {
        release(false);
        m_impl=std::move(other.m_impl);
        m_entry=std::move(other.m_entry);
    }
    return *this;
}
void SessionCache::Reservation::release(bool failure)
{
    if(!m_entry)
        return;
    const size_t bytes=m_entry->m_ownedBytes;
    m_entry.reset();
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->stats.reservedBytes-=bytes;
    if(failure)
        ++m_impl->stats.saveFailures;
}
void SessionCache::Reservation::fail() { release(true); }
bool SessionCache::Reservation::commit()
{
    if(!m_entry)
        return false;
    if(!m_impl->valid(*m_entry))
    {
        fail();
        return false;
    }
    for(size_t i=0; i<m_entry->m_layout.tokens; i+=ChunkTokens)
        m_entry->m_hashes[i/ChunkTokens]=m_impl->hash(m_entry->m_tokens.get()+i,
            std::min(ChunkTokens, m_entry->m_layout.tokens-i));
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if(m_entry->m_scope->m_valid
            &&m_impl->stats.retainedBytes<=m_impl->stats.capBytes
            &&m_impl->stats.reservedBytes<=m_impl->stats.capBytes-m_impl->stats.retainedBytes)
        {
            Entry *entry=m_entry.release();
            m_impl->stats.reservedBytes-=entry->m_ownedBytes;
            m_impl->stats.retainedBytes+=entry->m_ownedBytes;
            entry->m_searchable=true;
            entry->m_identity=++m_impl->nextIdentity;
            ++m_impl->stats.entries;
            ++m_impl->stats.saves;
            if(entry->captureReason!=CaptureReason::CompletedSession)
                ++m_impl->stats.portableSaves;
            m_impl->stats.savedBytes+=entry->ownedBytes();
            m_impl->append(entry);
            return true;
        }
    }
    release(false);
    return false;
}

bool SessionCache::containsExact(const Scope &scope, const int32_t *tokens, size_t count,
    const std::function<bool(const Entry &)> &compatible) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if(!scope||!scope->m_valid||!tokens||!count||!compatible||m_impl->stats.capBytes==0)
        return false;
    for(const Entry *entry=m_impl->last; entry; entry=entry->m_previous)
    {
        if(entry->m_searchable&&entry->m_scope==scope&&entry->m_layout.tokens==count
            &&compatible(*entry)&&std::equal(tokens, tokens+count, entry->tokens()))
            return true;
    }
    return false;
}

SessionCache::Pin SessionCache::findBest(const Scope &scope, const Adapter *adapters, size_t adapterCount,
    const int32_t *prompt, size_t promptTokens, const Eligibility &eligible,
    std::string_view preferredKey, uint64_t minimumOrder)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    size_t bestCells=0;
    Entry *best=m_impl->find(scope, adapters, adapterCount, prompt, promptTokens, eligible, bestCells,
        preferredKey, minimumOrder);
    if(!best)
    {
        ++m_impl->stats.misses;
        return {};
    }
    ++best->m_pins;
    return Pin(m_impl, best, bestCells);
}

void SessionCache::residentChanged(const Scope &scope, std::string_view key, uint64_t newestOrder)
{
    if(key.empty())
        return;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    for(Entry *entry=m_impl->first; entry; entry=entry->m_next)
    {
        if(entry->m_searchable&&entry->m_scope==scope&&entry->affinityKey()==key)
            entry->m_residentOrder=newestOrder;
    }
}

uint64_t SessionCache::newestAffinityOrder(const Scope &scope, std::string_view key) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    uint64_t order=0;
    if(m_impl->stats.capBytes>0&&scope&&scope->m_valid&&!key.empty())
    {
        for(Entry *entry=m_impl->first; entry; entry=entry->m_next)
        {
            if(entry->m_searchable&&entry->m_scope==scope&&entry->affinityKey()==key)
                order=std::max(order, entry->affinityOrder());
        }
    }
    return order;
}

SessionCache::Observation SessionCache::observe(const Scope &scope, const Adapter *adapters, size_t adapterCount,
    const int32_t *prompt, size_t promptTokens, const Eligibility &eligible,
    std::string_view preferredKey, uint64_t minimumOrder, const std::vector<std::string_view> &residentKeys) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    size_t cells=0;
    const Entry *entry=m_impl->find(scope, adapters, adapterCount, prompt, promptTokens, eligible, cells,
        preferredKey, minimumOrder);
    Observation observation{m_impl->stats.revision, m_impl->stats.capBytes, scope&&scope->m_valid,
        entry?entry->m_identity:0, cells,
        m_impl->stats.capBytes==0||m_impl->keyWorkspaceFits(adapterCount)};
    uint64_t newest=minimumOrder;
    observation.newestOrders.resize(residentKeys.size());
    if(observation.valid&&observation.capBytes>0)
    {
        for(const Entry *candidate=m_impl->first; candidate; candidate=candidate->m_next)
        {
            if(!candidate->m_searchable||candidate->m_scope!=scope)
                continue;
            if(!preferredKey.empty()&&candidate->affinityKey()==preferredKey)
                newest=std::max(newest, candidate->affinityOrder());
            for(size_t i=0; i<residentKeys.size(); ++i)
            {
                if(!residentKeys[i].empty()&&candidate->affinityKey()==residentKeys[i])
                    observation.newestOrders[i]=std::max(observation.newestOrders[i], candidate->affinityOrder());
            }
        }
    }
    observation.named=entry&&!preferredKey.empty()&&entry->affinityKey()==preferredKey
        &&entry->affinityOrder()!=0&&entry->affinityOrder()==newest;
    return observation;
}

bool SessionCache::observationCurrent(const Scope &scope, const Observation &observation, size_t adapterCount) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return scope&&scope->m_valid&&observation.valid&&observation.revision==m_impl->stats.revision
        &&observation.workspaceAvailable==(m_impl->stats.capBytes==0||m_impl->keyWorkspaceFits(adapterCount));
}

SessionCache::Pin::Pin(std::shared_ptr<Impl> impl, Entry *entry, size_t cells)
    :m_impl(std::move(impl)), m_entry(entry), m_cells(cells) {}
SessionCache::Pin::~Pin() { release(); }
SessionCache::Pin::Pin(Pin &&other) noexcept
    :m_impl(std::move(other.m_impl)), m_entry(std::exchange(other.m_entry, nullptr)),
    m_cells(other.m_cells), m_reported(other.m_reported) {}
SessionCache::Pin &SessionCache::Pin::operator=(Pin &&other) noexcept
{
    if(this!=&other)
    {
        release();
        m_impl=std::move(other.m_impl);
        m_entry=std::exchange(other.m_entry, nullptr);
        m_cells=other.m_cells;
        m_reported=other.m_reported;
    }
    return *this;
}
const SessionCache::Entry *SessionCache::Pin::entry() const
{
    return m_entry&&m_entry->m_scope->m_valid?m_entry:nullptr;
}
void SessionCache::Pin::release()
{
    if(!m_entry)
        return;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    --m_entry->m_pins;
    if(m_entry->m_pins==0&&(!m_entry->m_searchable
        ||m_impl->stats.retainedBytes>m_impl->stats.capBytes))
    {
        if(m_entry->m_searchable)
            ++m_impl->stats.evictions;
        m_impl->retire(m_entry);
    }
    m_entry=nullptr;
}
void SessionCache::Pin::restored()
{
    if(!m_entry||m_reported)
        return;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if(m_entry->m_searchable&&m_entry->m_scope->m_valid)
    {
        ++m_impl->stats.hits;
        m_impl->stats.restoredBytes+=m_entry->layout().stateBytes;
        m_impl->unlink(m_entry);
        m_impl->append(m_entry);
    }
    m_reported=true;
}
void SessionCache::Pin::failed()
{
    if(!m_entry||m_reported)
        return;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    ++m_impl->stats.restoreFailures;
    m_impl->retire(m_entry);
    m_reported=true;
}

void SessionCache::invalidate(const Scope &scope)
{
    if(!scope)
        return;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    scope->m_valid=false;
    ++m_impl->stats.revision;
    for(Entry *entry=m_impl->first; entry;)
    {
        Entry *next=entry->m_next;
        if(entry->m_scope==scope)
            m_impl->retire(entry);
        entry=next;
    }
}
void SessionCache::setCap(size_t bytes)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if(m_impl->stats.capBytes!=bytes)
        ++m_impl->stats.revision;
    m_impl->stats.capBytes=bytes;
    m_impl->makeRoom(0);
}
SessionCache::Snapshot SessionCache::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->stats;
}
void SessionCache::recordOperation(Operation operation, double milliseconds, size_t boundaryStops)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if(operation==Operation::Save)
    {
        ++m_impl->stats.saveAttempts;
        m_impl->stats.saveMs+=milliseconds;
    }
    else if(operation==Operation::Restore)
    {
        ++m_impl->stats.restoreAttempts;
        m_impl->stats.restoreMs+=milliseconds;
    }
    else
    {
        m_impl->stats.boundaryStops+=boundaryStops;
        m_impl->stats.boundaryMs+=milliseconds;
    }
}
} // namespace arbiterAI
