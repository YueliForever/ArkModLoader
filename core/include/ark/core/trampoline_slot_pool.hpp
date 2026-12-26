#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

#include "ark/core/native_hook_registry.hpp"

namespace ark::core {

/**
 * W^X-Safe Compile-Time Detour Trampoline Slot Pool.
 *
 * Eliminates file-scope `g_*` global singletons for native C/C++ detour functions without
 * emitting runtime JIT code (strictly compliant with non-jailbroken iOS W^X and Android
 * SELinux execute-only/W^X policies).
 *
 * Usage:
 *   struct MyHookTag {
 *       using Service = MyService;
 *       static Ret invoke(MyService* self, Ret (*next)(Args...), Args... args) {
 *           return self ? self->handle(next, args...) : (next ? next(args...) : Ret{});
 *       }
 *   };
 *   using MyPool = ark::core::TrampolineSlotPool<MyHookTag, Ret(Args...), 8>;
 *   auto lease = MyPool::acquire(this);
 *   // Pass `lease.fn_ptr()` and `lease.next_slot_sink()` to NativeHookRegistry.
 *   // On uninstall / destruction, `lease.release()` atomically detaches the slot for reuse.
 */
// One atomic transition closes admission without waiting on a callback that
// may itself be requesting shutdown. A closed generation is never reopened
// until every admitted reader has left.
class TrampolineAdmission {
public:
    static constexpr uint32_t closed = 1u << 31;
    explicit TrampolineAdmission(uint32_t initial = 0) noexcept : state_(initial) {}
    bool enter() noexcept {
        auto n = state_.load(std::memory_order_relaxed);
        while (n < closed - 1) {
            if (state_.compare_exchange_weak(n, n + 1, std::memory_order_acquire)) return true;
        }
        return false;
    }
    void leave() noexcept { state_.fetch_sub(1, std::memory_order_release); }
    void close() noexcept { state_.fetch_or(closed, std::memory_order_acq_rel); }
    uint32_t readers() const noexcept { return state_.load(std::memory_order_acquire) & ~closed; }
    void open() noexcept { state_.store(0, std::memory_order_release); }
private:
    std::atomic<uint32_t> state_;
};

// Hooks installed during host assembly share its shutdown boundary. Nested
// hosts restore the preceding boundary, and a restart gets a fresh one.
class TrampolineInstallScope {
public:
    explicit TrampolineInstallScope(std::shared_ptr<TrampolineAdmission> gate)
        : previous_(std::exchange(current(), std::move(gate))) {}
    ~TrampolineInstallScope() { current() = std::move(previous_); }
    TrampolineInstallScope(const TrampolineInstallScope&) = delete;
    static std::shared_ptr<TrampolineAdmission>& current() {
        static thread_local std::shared_ptr<TrampolineAdmission> gate;
        return gate;
    }
private:
    std::shared_ptr<TrampolineAdmission> previous_;
};

template <typename Tag, typename Signature, size_t Capacity, bool WithCaller>
class BasicTrampolineSlotPool;

template <typename Tag, typename Ret, typename... Args, size_t Capacity, bool WithCaller>
class BasicTrampolineSlotPool<Tag, Ret(Args...), Capacity, WithCaller> {
public:
    static_assert(Capacity > 0, "TrampolineSlotPool Capacity must be >= 1");

    using Service = typename Tag::Service;
    using FnPtr = Ret (*)(Args...);

    class Lease {
    public:
        Lease() = default;
        ~Lease() { release(); }

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

        Lease(Lease&& other) noexcept : index_(other.index_) {
            other.index_ = kInvalidIndex;
        }

        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                release();
                index_ = other.index_;
                other.index_ = kInvalidIndex;
            }
            return *this;
        }

        [[nodiscard]] bool valid() const noexcept { return index_ < Capacity; }
        explicit operator bool() const noexcept { return valid(); }

        [[nodiscard]] FnPtr fn() const noexcept {
            return valid() ? entry_table()[index_] : nullptr;
        }

        [[nodiscard]] void* fn_ptr() const noexcept {
            return reinterpret_cast<void*>(fn());
        }

        [[nodiscard]] std::atomic<void* const*>* next_slot_sink() noexcept {
            return valid() ? &slots()[index_].next_fn_slot : nullptr;
        }

        [[nodiscard]] FnPtr load_next() const noexcept {
            if (!valid()) return nullptr;
            return load_chained_next<FnPtr>(slots()[index_].next_fn_slot);
        }

        void release() noexcept {
            if (!valid()) return;
            auto& slot = slots()[index_];
            // Snapshot the current chained next pointer into a persistent retired cell so
            // any racing detour still forwards safely and never dereferences a freed slot.
            void* current_next = load_chained_next<void*>(slot.next_fn_slot);
            slot.retired_next.store(current_next, std::memory_order_release);
            slot.admission.close();
            slot.in_use.store(false, std::memory_order_release);
            index_ = kInvalidIndex;
        }

    private:
        friend class BasicTrampolineSlotPool;
        static constexpr size_t kInvalidIndex = Capacity;
        explicit Lease(size_t idx) noexcept : index_(idx) {}
        size_t index_ = kInvalidIndex;
    };

    [[nodiscard]] static Lease acquire(Service* service, void* const* next_fn_slot = nullptr) noexcept {
        auto& pool = slots();
        for (size_t i = 0; i < Capacity; ++i) {
            bool expected = false;
            if (pool[i].in_use.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
                if (pool[i].admission.readers() != 0) {
                    pool[i].in_use.store(false, std::memory_order_release);
                    continue;
                }
                pool[i].next_fn_slot.store(next_fn_slot, std::memory_order_release);
                pool[i].service = service;
                pool[i].host = TrampolineInstallScope::current();
                if constexpr (requires(Service* s) { s->weak_from_this(); }) {
                    pool[i].owner = service ? service->weak_from_this() : std::weak_ptr<Service>{};
                    pool[i].managed = !pool[i].owner.expired();
                }
                pool[i].admission.open();
                return Lease(i);
            }
        }
        return Lease{};
    }

    [[nodiscard]] static size_t active_count() noexcept {
        size_t n = 0;
        for (const auto& s : slots()) {
            if (s.in_use.load(std::memory_order_acquire)) ++n;
        }
        return n;
    }

    [[nodiscard]] static size_t in_flight_count() noexcept {
        size_t n = 0;
        for (const auto& s : slots()) {
            n += s.admission.readers();
        }
        return n;
    }

    static constexpr size_t capacity() noexcept { return Capacity; }

private:
    struct Slot {
        std::atomic<bool> in_use{false};
        TrampolineAdmission admission{TrampolineAdmission::closed};
        Service* service = nullptr;
        std::shared_ptr<TrampolineAdmission> host;
        std::weak_ptr<Service> owner;
        bool managed = false;
        std::atomic<void* const*> next_fn_slot{nullptr};
        std::atomic<void*> retired_next{nullptr};
    };

    struct InFlightGuard {
        TrampolineAdmission* gate;
        ~InFlightGuard() { if (gate) gate->leave(); }
    };

    static std::array<Slot, Capacity>& slots() noexcept {
        static std::array<Slot, Capacity> storage{};
        return storage;
    }

    template <size_t Index>
    static Ret entry(Args... args) {
        auto& slot = slots()[Index];
        const bool admitted = slot.admission.enter();
        InFlightGuard guard{admitted ? &slot.admission : nullptr};
        auto* host = admitted ? slot.host.get() : nullptr;
        const bool active = admitted && (!host || host->enter());
        InFlightGuard host_guard{active ? host : nullptr};
        // Borrowed services are covered by the host drain. Standalone shared
        // services also pin their own lifetime across next(), including self-unload.
        std::shared_ptr<Service> pin;
        Service* svc = active ? slot.service : nullptr;
        if (active && slot.managed) {
            pin = slot.owner.lock();
            svc = pin.get();
        }
        FnPtr next = admitted ? load_chained_next<FnPtr>(slot.next_fn_slot)
                              : reinterpret_cast<FnPtr>(slot.retired_next.load(std::memory_order_acquire));
        if constexpr (WithCaller) {
#if defined(__GNUC__) || defined(__clang__)
            const auto caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
#else
            const uintptr_t caller = 0;
#endif
            return Tag::invoke(svc, next, caller, std::forward<Args>(args)...);
        } else {
            return Tag::invoke(svc, next, std::forward<Args>(args)...);
        }
    }

    template <size_t... Is>
    static const std::array<FnPtr, Capacity>& build_table(std::index_sequence<Is...>) noexcept {
        static constexpr std::array<FnPtr, Capacity> kTable{&entry<Is>...};
        return kTable;
    }

    static const std::array<FnPtr, Capacity>& entry_table() noexcept {
        return build_table(std::make_index_sequence<Capacity>{});
    }
};

template <typename Tag, typename Signature, size_t Capacity = 8>
using TrampolineSlotPool = BasicTrampolineSlotPool<Tag, Signature, Capacity, false>;

template <typename Tag, typename Signature, size_t Capacity = 8>
using CallerTrampolineSlotPool = BasicTrampolineSlotPool<Tag, Signature, Capacity, true>;

/**
 * Stack-Safe RAII Active Service Slot for Context-Free C-ABI VTables.
 *
 * Replaces raw file-scope `std::atomic<Service*> g_active_*` globals across C-ABI ModBus
 * service exporters with deterministic RAII bind/unbind semantics that safely support both
 * LIFO nested and FIFO out-of-order multi-instance lifecycles while keeping `get()` wait-free.
 */
template <typename Service, typename Tag = void>
class ServiceInstanceSlot {
public:
    class Guard {
    public:
        Guard() = default;
        explicit Guard(Service* instance) noexcept { bind(instance); }
        ~Guard() { reset(); }

        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;

        Guard(Guard&& other) noexcept { steal_from(other); }
        Guard& operator=(Guard&& other) noexcept {
            if (this != &other) {
                reset();
                steal_from(other);
            }
            return *this;
        }

        void bind(Service* instance) noexcept {
            if (bound_ == instance) return;
            reset();
            if (!instance) return;
            std::lock_guard lock(state().mutex);
            bound_ = instance;
            prev_ = state().tail;
            next_ = nullptr;
            if (state().tail) {
                state().tail->next_ = this;
            } else {
                state().head = this;
            }
            state().tail = this;
            state().active.store(bound_, std::memory_order_release);
        }

        void reset() noexcept {
            if (!bound_) return;
            std::lock_guard lock(state().mutex);
            unlink_locked();
            bound_ = nullptr;
            state().active.store(state().tail ? state().tail->bound_ : nullptr,
                                 std::memory_order_release);
        }

        [[nodiscard]] bool active() const noexcept { return bound_ != nullptr; }
        [[nodiscard]] Service* bound() const noexcept { return bound_; }

    private:
        void unlink_locked() noexcept {
            if (prev_) {
                prev_->next_ = next_;
            } else if (state().head == this) {
                state().head = next_;
            }
            if (next_) {
                next_->prev_ = prev_;
            } else if (state().tail == this) {
                state().tail = prev_;
            }
            prev_ = nullptr;
            next_ = nullptr;
        }

        void steal_from(Guard& other) noexcept {
            if (!other.bound_) return;
            std::lock_guard lock(state().mutex);
            bound_ = other.bound_;
            prev_ = other.prev_;
            next_ = other.next_;
            if (prev_) {
                prev_->next_ = this;
            } else if (state().head == &other) {
                state().head = this;
            }
            if (next_) {
                next_->prev_ = this;
            } else if (state().tail == &other) {
                state().tail = this;
            }
            other.bound_ = nullptr;
            other.prev_ = nullptr;
            other.next_ = nullptr;
        }

        Service* bound_ = nullptr;
        Guard* prev_ = nullptr;
        Guard* next_ = nullptr;
    };

    [[nodiscard]] static Service* get() noexcept {
        return state().active.load(std::memory_order_acquire);
    }

    // For short callbacks racing unbind. Guard::reset waits for the reader.
    // Never bind, unbind, or wait for another thread while holding this access.
    class Access {
    public:
        Access() : lock_(state().mutex), service_(get()) {}
        Access(const Access&) = delete;
        Access& operator=(const Access&) = delete;
        explicit operator bool() const noexcept { return service_ != nullptr; }
        Service* operator->() const noexcept { return service_; }

    private:
        std::lock_guard<std::mutex> lock_;
        Service* service_;
    };

private:
    struct State {
        std::atomic<Service*> active{nullptr};
        std::mutex mutex;
        Guard* head = nullptr;
        Guard* tail = nullptr;
    };

    static State& state() noexcept {
        static State s;
        return s;
    }
};

} // namespace ark::core
