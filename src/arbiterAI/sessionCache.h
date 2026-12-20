#ifndef _ARBITERAI_SESSIONCACHE_H_
#define _ARBITERAI_SESSIONCACHE_H_

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace arbiterAI
{

/// Host sequence snapshots, independent of llama.cpp and its response cache.
/// Callers never hold the cache mutex while saving, restoring or running inference.
class SessionCache {
    struct Impl;
public:
    using Clock=std::function<std::chrono::steady_clock::time_point()>;
    /// Owned by an engine. Invalidated before its context/adapters are destroyed.
    struct Generation {
    private:
        friend class SessionCache;
        friend struct Impl;
        std::atomic<bool> m_valid{true};
        int m_protectionSeconds=0;
        Clock m_now=[]() { return std::chrono::steady_clock::now(); };
    };
    using Scope=std::shared_ptr<Generation>;

    /// Identity belongs to the owning engine generation, never an execution slot.
    /// Copies describe the same successful publication and retain its timestamp.
    struct Affinity {
        std::string key;
        uint64_t order=0;
        std::chrono::steady_clock::time_point successfulUse;

        explicit operator bool() const { return order!=0&&!key.empty(); }
        static Affinity completed(const std::optional<std::string> &key, uint64_t order,
            bool cachePrompt, bool success, bool valid,
            std::chrono::steady_clock::time_point now);
        bool preferredTo(const Affinity &other) const;
        bool protectedAt(std::chrono::steady_clock::time_point now, int seconds) const;
    };

    struct Adapter {
        uintptr_t identity=0;
        float scale=0;
        bool operator==(const Adapter &other) const;
    };
    struct Blob {
        size_t offset=0;
        size_t size=0;
    };
    struct Anchor {
        size_t cells=0;
        int posMin=0;
        int posMax=0;
        uint64_t jobSerial=0;
        Blob target;
        Blob draft;
        Blob drafter;
    };
    struct Layout {
        size_t tokens=0;
        size_t adapters=0;
        size_t anchors=0;
        /// All final and anchor blobs, packed by the serializer.
        size_t stateBytes=0;
        size_t affinityBytes=0;
    };
    enum class CaptureReason : uint8_t {
        CompletedSession=0,
        InitialSystem=1,
        MessageEnd=2,
        InitialSystemAndMessageEnd=3
    };
    struct Snapshot {
        uint64_t revision=1; // searchable metadata, cap or ordering changed
        size_t capBytes=0;
        size_t retainedBytes=0; // includes pinned entries retired from lookup
        size_t reservedBytes=0; // allocations in progress, including invalidated reservations
        size_t peakOwnedBytes=0;
        size_t entries=0;       // searchable entries only
        size_t hits=0;          // confirmed restorations, never candidate matches
        size_t misses=0;        // lookups with no eligible candidate
        size_t evictions=0;     // capacity/LRU removals, excluding invalidation/failure
        size_t saveFailures=0;
        size_t restoreFailures=0;
        size_t saves=0;         // committed entries, excludes deduplicated saves
        size_t portableSaves=0;
        size_t savedBytes=0;    // cumulative owned entry bytes committed
        size_t restoredBytes=0; // payload bytes of confirmed snapshots (including saved anchors)
        size_t saveAttempts=0;
        size_t restoreAttempts=0;
        size_t boundaryStops=0; // successful prefill endpoints visited
        double saveMs=0;
        double restoreMs=0;
        double boundaryMs=0;    // planning/endpoint handling; includes nested saveMs
    };
    struct Observation {
        uint64_t revision=0;
        size_t capBytes=0;
        bool valid=false; // the requested engine generation is still valid
        uint64_t entryId=0; // cache-local identity, separate from a destination slot
        size_t cells=0;
        bool workspaceAvailable=true; // key scratch fits without evicting or depending on pins
        bool named=false; // chosen host entry is the newest requested owner
        std::vector<uint64_t> newestOrders; // host ownership in caller slot order
    };
    static constexpr size_t ChunkTokens=64;
    using Hash=uint64_t (*)(const int32_t *, size_t);

    /// Arrays have exact sizes, no spare vector capacity. Metadata and index
    /// storage are included in ownedBytes(); there is no separately allocated index.
    class Entry {
    public:
        const Layout &layout() const { return m_layout; }
        size_t ownedBytes() const { return m_ownedBytes; }
        int32_t *tokens() { return m_tokens.get(); }
        const int32_t *tokens() const { return m_tokens.get(); }
        Adapter *adapters() { return m_adapters.get(); }
        const Adapter *adapters() const { return m_adapters.get(); }
        Anchor *anchors() { return m_anchors.get(); }
        const Anchor *anchors() const { return m_anchors.get(); }
        uint8_t *state() { return m_state.get(); }
        const uint8_t *state() const { return m_state.get(); }
        std::string_view affinityKey() const
        {
            return m_affinityKey?std::string_view(m_affinityKey.get(), m_layout.affinityBytes):std::string_view();
        }
        uint64_t affinityOrder() const { return m_affinityOrder; }
        /// Materialize a resident copy outside the cache mutex.
        Affinity affinity() const;

        size_t promptCells=0;
        int posMin=0;
        int posMax=0;
        Blob target;
        Blob draft;
        Blob drafter;
        CaptureReason captureReason=CaptureReason::CompletedSession;
        int sourceSlot=-1;

    private:
        friend class SessionCache;
        friend struct Impl;
        Layout m_layout;
        Scope m_scope;
        size_t m_ownedBytes=0;
        std::unique_ptr<int32_t[]> m_tokens;
        std::unique_ptr<Adapter[]> m_adapters;
        std::unique_ptr<Anchor[]> m_anchors;
        std::unique_ptr<uint64_t[]> m_hashes;
        std::unique_ptr<uint8_t[]> m_state;
        std::unique_ptr<char[]> m_affinityKey;
        uint64_t m_affinityOrder=0;
        uint64_t m_residentOrder=0;
        std::chrono::steady_clock::time_point m_successfulUse;
        Entry *m_previous=nullptr;
        Entry *m_next=nullptr;
        size_t m_pins=0;
        bool m_searchable=false;
        uint64_t m_identity=0;
    };

    class Reservation {
    public:
        Reservation()=default;
        ~Reservation();
        Reservation(Reservation &&other) noexcept;
        Reservation &operator=(Reservation &&other) noexcept;
        explicit operator bool() const { return m_entry!=nullptr; }
        Entry *entry() { return m_entry.get(); }
        /// Publishes an immutable entry and consumes the reservation, including on failure.
        bool commit();
        /// Serializer failed; consumes the reservation and records a save failure.
        void fail();
    private:
        friend class SessionCache;
        Reservation(std::shared_ptr<Impl> impl, std::unique_ptr<Entry> entry);
        void release(bool failure);
        std::shared_ptr<Impl> m_impl;
        std::unique_ptr<Entry> m_entry;
    };

    /// Charges serializer scratch before allocation; owns no payload itself.
    class Workspace {
    public:
        Workspace()=default;
        ~Workspace();
        Workspace(Workspace &&other) noexcept;
        Workspace &operator=(Workspace &&other) noexcept;
        explicit operator bool() const { return m_impl!=nullptr; }
    private:
        friend class SessionCache;
        Workspace(std::shared_ptr<Impl> impl, size_t bytes);
        void release();
        std::shared_ptr<Impl> m_impl;
        size_t m_bytes=0;
    };

    class Pin {
    public:
        Pin()=default;
        ~Pin();
        Pin(Pin &&other) noexcept;
        Pin &operator=(Pin &&other) noexcept;
        explicit operator bool() const { return entry()!=nullptr; }
        const Entry *entry() const;
        size_t cells() const { return entry()?m_cells:0; }
        /// Only after target, draft and rollback restoration all succeeded.
        void restored();
        /// Retires this unusable candidate so another lookup can try the next.
        void failed();
    private:
        friend class SessionCache;
        Pin(std::shared_ptr<Impl> impl, Entry *entry, size_t cells);
        void release();
        std::shared_ptr<Impl> m_impl;
        Entry *m_entry=nullptr;
        size_t m_cells=0;
        bool m_reported=false;
    };

    /// The engine determines actual rollback eligibility from the saved memory
    /// and anchors. Return 0 to reject, or a prefix no longer than verifiedCells.
    /// Called under the cache mutex: pure metadata inspection, no cache/engine
    /// locks, inference, allocation or state restoration.
    using Eligibility=std::function<size_t(const Entry &, size_t verifiedCells)>;

    /// A custom hash must be deterministic, thread-safe and nonthrowing.
    explicit SessionCache(size_t capBytes=0, Hash hash=nullptr);
    ~SessionCache();
    SessionCache(const SessionCache &)=delete;
    SessionCache &operator=(const SessionCache &)=delete;
    static Scope newGeneration();
    /// Configure before publication; clock callbacks must be nonblocking and
    /// thread-safe. They run under the cache mutex, without engine locks.
    void setProtection(const Scope &scope, int seconds, Clock now);
    /// Returns 0 for arithmetic overflow or an empty layout.
    static size_t ownedBytes(const Layout &layout);
    Reservation reserve(const Scope &scope, const Layout &layout);
    /// Key storage is exact-sized and charged before allocation. No key index.
    Reservation reserve(const Scope &scope, const Layout &layout, const Affinity &affinity,
        uint64_t residentOrder=0);
    /// Bounded summaries on existing entries, without a key registry.
    void residentChanged(const Scope &scope, std::string_view key, uint64_t newestOrder);
    Workspace workspace(size_t bytes);
    /// Admission probe only: exact tokens plus caller-verified state identity.
    /// The predicate has the same locking restrictions as Eligibility.
    bool containsExact(const Scope &scope, const int32_t *tokens, size_t count,
        const std::function<bool(const Entry &)> &compatible) const;
    /// A usable newest named publication wins before prefix length.
    /// minimumOrder includes surviving resident owners.
    Pin findBest(const Scope &scope, const Adapter *adapters, size_t adapterCount,
        const int32_t *prompt, size_t promptTokens, const Eligibility &eligible,
        std::string_view preferredKey={}, uint64_t minimumOrder=0);
    /// Only searchable surviving copies participate; never creates a binding.
    uint64_t newestAffinityOrder(const Scope &scope, std::string_view key) const;
    /// Shares findBest's matching/eligibility rules, without pins, counters,
    /// LRU changes or payload copies. Allocates only caller-slot-bounded ownership
    /// metadata. No Entry escapes the cache mutex.
    Observation observe(const Scope &scope, const Adapter *adapters, size_t adapterCount,
        const int32_t *prompt, size_t promptTokens, const Eligibility &eligible,
        std::string_view preferredKey={}, uint64_t minimumOrder=0,
        const std::vector<std::string_view> &residentKeys={}) const;
    bool observationCurrent(const Scope &scope, const Observation &observation, size_t adapterCount) const;
    void invalidate(const Scope &scope);
    /// Evicts unpinned entries immediately. Existing pins/reservations remain
    /// charged until released; admissions cannot increase an excess after shrink.
    void setCap(size_t bytes);
    Snapshot snapshot() const;
    enum class Operation { Save, Restore, Boundary };
    /// Engine-worker elapsed time, including misses/failures and admission probes.
    void recordOperation(Operation operation, double milliseconds, size_t boundaryStops=0);

private:
    std::shared_ptr<Impl> m_impl;
};

} // namespace arbiterAI
#endif
