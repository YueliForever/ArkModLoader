#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ark/core/event_result.hpp"
#include "host/main_thread_dispatcher.hpp"

namespace ark::runtime {

/* Domain-neutral engine frame-phase lifecycle events */
struct PreFrameEvent {
    float dt = 0.0f;
    uint64_t frame = 0;
};

struct FrameTickEvent {
    float dt = 0.0f;
    uint64_t frame = 0;
};

struct PostFrameEvent {
    float dt = 0.0f;
    uint64_t frame = 0;
};

// Scoped metadata is separate from the public ABI payload. Borrowed engine
// events never escape the publishing stack.
struct EventContext {
    std::string_view source;
    uint64_t owner_id;
    uint64_t sequence;
    uint64_t frame;
    uint64_t scene;
    uint64_t revision;
};

namespace detail {

struct Publication {
    const void* channel;
    EventContext context;
    Publication* previous;
    static inline thread_local Publication* current = nullptr;
    static inline std::atomic<uint64_t> sequence{1};

    Publication(const void* slot, EventContext value) noexcept
        : channel(slot), context(value), previous(std::exchange(current, this)) {}
    ~Publication() { current = previous; }
    static bool active(const void* slot) noexcept {
        for (auto* p = current; p; p = p->previous)
            if (p->channel == slot) return true;
        return false;
    }
};

inline size_t next_event_type_id() noexcept {
    static std::atomic<size_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed);
}

template <typename EventT>
inline size_t event_type_id() noexcept {
    static const size_t id = next_event_type_id();
    return id;
}

template <typename T>
struct IsStdFunction : std::false_type {};

template <typename Sig>
struct IsStdFunction<std::function<Sig>> : std::true_type {};

template <typename T>
inline bool is_empty_callable(const T& fn) noexcept {
    if constexpr (std::is_pointer_v<T> || std::is_null_pointer_v<T> || IsStdFunction<T>::value) {
        return !fn;
    } else {
        (void)fn;
        return false;
    }
}

} // namespace detail

/**
 * Type-Safe, Domain-Free Internal Runtime Event Bus with Copy-on-Write Pre-Bound Fast Dispatch.
 *
 * Replaces domain virtual methods on `IRuntimeModule` so the runtime module contract
 * stays 100% pure lifecycle with zero coupling to gameplay, geometry, or scene types.
 *
 * Performance & re-entrancy guarantees:
 *  - Compile-time per-type slot IDs map directly to a flat fixed-capacity `ChannelSlot` array
 *    (zero `std::type_index` hashing and zero bus-level locking on `publish<E>()`).
 *  - Each channel owns an immutable Copy-on-Write `DispatchTable` (`std::shared_ptr<const DispatchTable>`):
 *    `publish<E>()` performs ZERO heap allocations, ZERO `std::vector` copies, ZERO `std::function` copies,
 *    and ZERO locks when the channel has no subscribers.
 *  - Hot 60-120fps publishers can pre-bind a `FastChannel<E>` handle via `bind_channel<E>()` to dispatch
 *    directly through a cached `ChannelSlot*` pointer.
 *  - Listeners may safely `subscribe`, `unsubscribe`, or publish nested events during dispatch without deadlocking.
 */
class TypedEventBus {
public:
    static constexpr size_t kFastSlotCapacity = 64u;

    using ErasedFn = void (*)();
    using LegacyInvoke = void (*)(void*, const void*, ErasedFn);
    using ResultInvoke = ArkEventResult (*)(void*, const void*, ErasedFn);

    struct DispatchEntry {
        uint64_t id = 0;
        int32_t priority = 0;
        bool intercepts = false;
        ErasedFn invoke = nullptr;
        void* ctx = nullptr;
        ErasedFn raw_fn = nullptr;
        std::shared_ptr<void> owned_state;
    };

    struct DispatchTable {
        std::vector<DispatchEntry> entries;
        bool intercepts = false;
    };

private:
    struct ChannelSlot {
        mutable std::mutex mutex;
        std::atomic<size_t> count{0};
        std::atomic<uint64_t> generation{1};
        std::shared_ptr<const DispatchTable> table;

        core::EventDelivery publish_erased(const void* event_ptr, uint64_t expected = 0) const {
            if (count.load(std::memory_order_acquire) == 0u) return {};
            std::shared_ptr<const DispatchTable> snap;
            {
                std::lock_guard lock(mutex);
                if (!expected) expected = generation.load(std::memory_order_relaxed);
                snap = table;
            }
            if (!snap) return {};
            core::EventDelivery delivery;
            if (!snap->intercepts) {
                for (const auto& entry : snap->entries) {
                    if (generation.load(std::memory_order_acquire) != expected) break;
                    reinterpret_cast<LegacyInvoke>(entry.invoke)(entry.ctx, event_ptr, entry.raw_fn);
                    ++delivery.count;
                }
                return delivery;
            }
            for (const auto& entry : snap->entries) {
                // An ordinary unsubscribe keeps COW semantics for this dispatch.
                // A bus reset ends the lifetime of every captured module instead.
                if (generation.load(std::memory_order_acquire) != expected) break;
                if (entry.intercepts) {
                    const auto result = reinterpret_cast<ResultInvoke>(entry.invoke)(entry.ctx, event_ptr, entry.raw_fn);
                    if (!delivery.add(result)) break;
                } else {
                    reinterpret_cast<LegacyInvoke>(entry.invoke)(entry.ctx, event_ptr, entry.raw_fn);
                    ++delivery.count;
                }
            }
            return delivery;
        }
    };

public:
    TypedEventBus() = default;
    void bind_dispatcher(MainThreadDispatcher* main) noexcept { main_ = main; }
    static EventContext current_event() noexcept {
        return detail::Publication::current ? detail::Publication::current->context : EventContext{};
    }
    uint64_t rejected_changes() const noexcept { return rejected_.load(); }
    ~TypedEventBus() = default;

    TypedEventBus(const TypedEventBus&) = delete;
    TypedEventBus& operator=(const TypedEventBus&) = delete;

    struct SubscriptionHandle {
        size_t type_id = 0;
        uint64_t id = 0;

        [[nodiscard]] bool valid() const noexcept { return id != 0; }
        explicit operator bool() const noexcept { return valid(); }
    };

    /**
     * Pre-bound zero-lookup publisher handle for hot 60-120fps paths.
     * Borrowed from the owning bus. A clear() permanently retires old handles.
     */
    template <typename EventT>
    class FastChannel {
    public:
        FastChannel() = default;

        [[nodiscard]] bool bound() const noexcept {
            return slot_ && slot_->generation.load(std::memory_order_acquire) == generation_;
        }
        [[nodiscard]] size_t subscriber_count() const noexcept {
            return bound() ? slot_->count.load(std::memory_order_acquire) : 0u;
        }
        size_t publish(const EventT& event) const {
            return publish_v2(event).count;
        }
        core::EventDelivery publish_v2(const EventT& event) const {
            return slot_ ? bus_->dispatch(*slot_, event, generation_) : core::EventDelivery{};
        }

    private:
        friend class TypedEventBus;
        FastChannel(const TypedEventBus* bus, const ChannelSlot* slot) noexcept
            : bus_(bus), slot_(slot), generation_(slot->generation.load(std::memory_order_acquire)) {}
        const TypedEventBus* bus_ = nullptr;
        const ChannelSlot* slot_ = nullptr;
        uint64_t generation_ = 0;
    };

    template <typename EventT>
    [[nodiscard]] FastChannel<EventT> bind_channel() {
        return FastChannel<EventT>(this, &slot_for(detail::event_type_id<EventT>()));
    }

    template <typename EventT, typename Fn>
    SubscriptionHandle subscribe(Fn&& callback, int32_t priority = 0) {
        using Decayed = std::decay_t<Fn>;
        if (detail::is_empty_callable(callback)) return {};

        auto state = std::make_shared<Decayed>(std::forward<Fn>(callback));
        constexpr bool intercepts = std::is_same_v<std::invoke_result_t<Decayed&, const EventT&>, ArkEventResult>;
        using Return = std::conditional_t<intercepts, ArkEventResult, void>;
        const auto invoker = +[](void* raw_ctx, const void* raw_ev, ErasedFn) -> Return {
            auto& fn = *static_cast<Decayed*>(raw_ctx);
            const auto& event = *static_cast<const EventT*>(raw_ev);
            if constexpr (intercepts) return fn(event);
            else fn(event);
        };
        const size_t tid = detail::event_type_id<EventT>();
        auto& slot = slot_for(tid);
        const uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
        insert_entry(slot, DispatchEntry{id, priority, intercepts, reinterpret_cast<ErasedFn>(invoker),
                                         state.get(), nullptr, std::move(state)});
        return SubscriptionHandle{tid, id};
    }

    /**
     * Zero-allocation raw function-pointer subscription for C-style hot-path listeners.
     */
    template <typename EventT>
    SubscriptionHandle subscribe_raw(void (*fn)(void*, const EventT&), void* ctx, int32_t priority = 0) {
        if (!fn) return {};
        using TypedFn = void (*)(void*, const EventT&);
        const size_t tid = detail::event_type_id<EventT>();
        auto& slot = slot_for(tid);
        const uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
        const auto invoker = +[](void* raw_ctx, const void* raw_ev, ErasedFn erased_fn) {
            const auto typed = reinterpret_cast<TypedFn>(erased_fn);
            typed(raw_ctx, *static_cast<const EventT*>(raw_ev));
        };
        insert_entry(slot, DispatchEntry{id, priority, false, reinterpret_cast<ErasedFn>(invoker),
                                         ctx, reinterpret_cast<ErasedFn>(fn), {}});
        return SubscriptionHandle{tid, id};
    }

    bool unsubscribe(const SubscriptionHandle& handle) {
        if (!handle) return false;
        ChannelSlot* slot = find_slot(handle.type_id);
        if (!slot) return false;
        std::shared_ptr<const DispatchTable> retired;
        std::lock_guard lock(slot->mutex);
        if (!slot->table || slot->table->entries.empty()) return false;
        auto next = std::make_shared<DispatchTable>(*slot->table);
        const size_t before = next->entries.size();
        next->entries.erase(
            std::remove_if(next->entries.begin(), next->entries.end(),
                           [&](const DispatchEntry& e) { return e.id == handle.id; }),
            next->entries.end());
        if (next->entries.size() == before) return false;
        const size_t after = next->entries.size();
        if (next->intercepts) {
            next->intercepts = std::any_of(next->entries.begin(), next->entries.end(),
                                           [](const DispatchEntry& entry) { return entry.intercepts; });
        }
        retired = std::move(slot->table);
        slot->table = (after == 0u) ? nullptr : std::move(next);
        slot->count.store(after, std::memory_order_release);
        return true;
    }

    template <typename EventT>
    size_t publish(const EventT& event) const {
        return publish_v2(event).count;
    }

    template <typename EventT>
    core::EventDelivery publish_v2(const EventT& event) const {
        const ChannelSlot* slot = find_slot_const(detail::event_type_id<EventT>());
        return slot ? dispatch(*slot, event, 0) : core::EventDelivery{};
    }

    template <typename EventT>
    [[nodiscard]] size_t subscriber_count() const {
        const ChannelSlot* slot = find_slot_const(detail::event_type_id<EventT>());
        return slot ? slot->count.load(std::memory_order_acquire) : 0u;
    }

    /**
     * Returns the current immutable snapshot pointer address for testing COW reuse.
     */
    template <typename EventT>
    [[nodiscard]] const void* dispatch_table_identity() const {
        const ChannelSlot* slot = find_slot_const(detail::event_type_id<EventT>());
        if (!slot) return nullptr;
        std::lock_guard lock(slot->mutex);
        return slot->table.get();
    }

    [[nodiscard]] size_t total_subscriptions() const {
        size_t total = 0;
        for (const auto& slot : fast_slots_) {
            total += slot.count.load(std::memory_order_acquire);
        }
        std::lock_guard lock(overflow_mutex_);
        for (const auto& [_, slot] : overflow_slots_) {
            if (slot) total += slot->count.load(std::memory_order_acquire);
        }
        return total;
    }

    void clear() {
        main_ = nullptr;
        std::vector<std::shared_ptr<const DispatchTable>> retired;
        for (auto& slot : fast_slots_) {
            std::lock_guard lock(slot.mutex);
            slot.generation.fetch_add(1, std::memory_order_release);
            if (slot.table) retired.push_back(std::move(slot.table));
            slot.count.store(0u, std::memory_order_release);
        }
        std::lock_guard lock(overflow_mutex_);
        for (auto& [_, slot] : overflow_slots_) {
            if (!slot) continue;
            std::lock_guard slock(slot->mutex);
            slot->generation.fetch_add(1, std::memory_order_release);
            if (slot->table) retired.push_back(std::move(slot->table));
            slot->count.store(0u, std::memory_order_release);
        }
    }

private:
    template<class Event>
    core::EventDelivery dispatch(const ChannelSlot& slot, const Event& event, uint64_t expected) const {
        if (!slot.count.load(std::memory_order_acquire)) return {};
        const auto& owner = core::current_owner();
        auto context = current_event();
        context.owner_id = owner ? owner->owner_id : 0;
        context.source = "runtime";
        if constexpr (requires { Event::change_source; }) {
            context.source = Event::change_source;
            if constexpr (requires { event.revision; }) context.revision = event.revision;
            // Only value-owned change notifications can be deferred. Vetoes,
            // borrowed scenes, exit and settlement retain synchronous ordering.
            auto* main = main_.load(std::memory_order_acquire);
            if (main && (detail::Publication::active(&slot) || !main->is_event_thread())) {
                const auto epoch = expected ? expected : slot.generation.load();
                if (!main->post([life = std::weak_ptr(life_), &slot, event, context, epoch]() mutable {
                        if (life.expired() || slot.generation.load() != epoch) return;
                        context.frame = current_event().frame;
                        context.sequence = detail::Publication::sequence.fetch_add(1, std::memory_order_relaxed);
                        detail::Publication guard(&slot, context);
                        slot.publish_erased(&event, epoch);
                    })) ++rejected_;
                return {};
            }
        } else if constexpr (requires { event.scene.root; }) {
            context.source = "scene";
            context.scene = event.scene.root;
        } else if constexpr (requires { event.chart.revision; }) {
            context.source = "gameplay";
            context.revision = event.chart.revision;
            context.scene = event.chart.root;
        }
        context.sequence = detail::Publication::sequence.fetch_add(1, std::memory_order_relaxed);
        if constexpr (std::is_same_v<Event, FrameTickEvent> || std::is_same_v<Event, PreFrameEvent> ||
                      std::is_same_v<Event, PostFrameEvent>) {
            context.source = "frame";
            context.frame = event.frame ? event.frame : context.sequence;
        }
        detail::Publication guard(&slot, context);
        return slot.publish_erased(&event, expected);
    }

    std::atomic<MainThreadDispatcher*> main_{nullptr};
    std::shared_ptr<char> life_ = std::make_shared<char>();
    mutable std::atomic<uint64_t> rejected_{0};

    static void insert_entry(ChannelSlot& slot, DispatchEntry entry) {
        std::lock_guard lock(slot.mutex);
        auto next = slot.table ? std::make_shared<DispatchTable>(*slot.table)
                               : std::make_shared<DispatchTable>();
        const int32_t priority = entry.priority;
        next->intercepts |= entry.intercepts;
        next->entries.push_back(std::move(entry));
        if (next->entries.size() > 1 && next->entries[next->entries.size() - 2].priority < priority) {
            std::stable_sort(next->entries.begin(), next->entries.end(),
                             [](const DispatchEntry& a, const DispatchEntry& b) {
                                 return a.priority > b.priority;
                             });
        }
        const size_t new_count = next->entries.size();
        slot.table = std::move(next);
        slot.count.store(new_count, std::memory_order_release);
    }

    ChannelSlot& slot_for(size_t tid) {
        if (tid < kFastSlotCapacity) return fast_slots_[tid];
        std::lock_guard lock(overflow_mutex_);
        auto& ptr = overflow_slots_[tid];
        if (!ptr) ptr = std::make_unique<ChannelSlot>();
        return *ptr;
    }

    ChannelSlot* find_slot(size_t tid) {
        if (tid < kFastSlotCapacity) return &fast_slots_[tid];
        std::lock_guard lock(overflow_mutex_);
        const auto it = overflow_slots_.find(tid);
        return (it != overflow_slots_.end()) ? it->second.get() : nullptr;
    }

    const ChannelSlot* find_slot_const(size_t tid) const {
        if (tid < kFastSlotCapacity) return &fast_slots_[tid];
        std::lock_guard lock(overflow_mutex_);
        const auto it = overflow_slots_.find(tid);
        return (it != overflow_slots_.end()) ? it->second.get() : nullptr;
    }

    std::array<ChannelSlot, kFastSlotCapacity> fast_slots_;
    mutable std::mutex overflow_mutex_;
    std::unordered_map<size_t, std::unique_ptr<ChannelSlot>> overflow_slots_;
    std::atomic<uint64_t> next_id_{1};
};

/**
 * RAII subscription collector owned by each `IRuntimeModule`.
 * Calling `clear()` in `shutdown()` (or letting the scope destruct) unsubscribes every
 * event listener cleanly and deterministically.
 */
class EventSubscriptionScope {
public:
    EventSubscriptionScope() = default;
    ~EventSubscriptionScope() { clear(); }

    EventSubscriptionScope(const EventSubscriptionScope&) = delete;
    EventSubscriptionScope& operator=(const EventSubscriptionScope&) = delete;

    void bind(TypedEventBus* bus) noexcept {
        if (bus_ != bus) {
            clear();
            bus_ = bus;
        }
    }

    template <typename EventT, typename Fn>
    void subscribe(TypedEventBus& bus, Fn&& callback, int32_t priority = 0) {
        if (bus_ == nullptr) bus_ = &bus;
        if (bus_ != &bus) {
            clear();
            bus_ = &bus;
        }
        auto h = bus.subscribe<EventT>(std::forward<Fn>(callback), priority);
        if (h) handles_.push_back(h);
    }

    template <typename EventT, typename Fn>
    void subscribe(Fn&& callback, int32_t priority = 0) {
        if (!bus_) return;
        auto h = bus_->subscribe<EventT>(std::forward<Fn>(callback), priority);
        if (h) handles_.push_back(h);
    }

    template <typename EventT>
    void subscribe_raw(TypedEventBus& bus,
                       void (*fn)(void*, const EventT&),
                       void* ctx,
                       int32_t priority = 0) {
        if (bus_ == nullptr) bus_ = &bus;
        if (bus_ != &bus) {
            clear();
            bus_ = &bus;
        }
        auto h = bus.subscribe_raw<EventT>(fn, ctx, priority);
        if (h) handles_.push_back(h);
    }

    void clear() {
        if (bus_) {
            for (auto it = handles_.rbegin(); it != handles_.rend(); ++it) {
                (void)bus_->unsubscribe(*it);
            }
        }
        handles_.clear();
    }

    [[nodiscard]] size_t size() const noexcept { return handles_.size(); }

private:
    TypedEventBus* bus_ = nullptr;
    std::vector<TypedEventBus::SubscriptionHandle> handles_;
};

} // namespace ark::runtime
