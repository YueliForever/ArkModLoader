#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace ark::sdk {

// Lifecycle transitions are serialized by the host. Calls may arrive on any thread.
template <class Extension>
class ExtensionCallGate {
public:
    class Lease {
    public:
        ~Lease() { release(); }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

        explicit operator bool() const noexcept { return instance_ != nullptr; }
        Extension* operator->() const noexcept { return instance_; }
        Extension& operator*() const noexcept { return *instance_; }
        Extension* get() const noexcept { return instance_; }

        void release() noexcept {
            if (!instance_) return;
            instance_ = nullptr;
            gate_->leave();
        }

    private:
        friend class ExtensionCallGate;
        explicit Lease(ExtensionCallGate* gate = nullptr, Extension* instance = nullptr) noexcept
            : gate_(gate), instance_(instance) {}

        ExtensionCallGate* gate_;
        Extension* instance_;
    };

    void publish(Extension* instance) noexcept {
        ++generation_;
        instance_.store(instance, std::memory_order_relaxed);
        readers_.store(0, std::memory_order_release);
    }

    // The host APIs treat user_data as an opaque token. A late callback from an
    // old activation must never be routed to a newly published instance.
    void* callback_token() const noexcept { return reinterpret_cast<void*>(generation_); }

    [[nodiscard]] Lease acquire() noexcept { return acquire_impl(nullptr); }

    [[nodiscard]] Lease acquire_callback(void* token) noexcept {
        if (!token) return Lease{};
        return acquire_impl(token);
    }

    void close_and_wait() noexcept {
        readers_.fetch_or(kClosed, std::memory_order_acq_rel);
        instance_.exchange(nullptr, std::memory_order_acq_rel);
        std::unique_lock lock(wait_mutex_);
        drained_.wait(lock, [this] { return readers_.load(std::memory_order_acquire) == kClosed; });
    }

private:
    [[nodiscard]] Lease acquire_impl(void* token) noexcept {
        auto count = readers_.load(std::memory_order_acquire);
        while ((count & kClosed) == 0) {
            if (readers_.compare_exchange_weak(count, count + 1, std::memory_order_acquire)) {
                auto* instance = instance_.load(std::memory_order_acquire);
                if (instance && (!token || token == callback_token())) return Lease(this, instance);
                leave();
                break;
            }
        }
        return Lease{};
    }

    void leave() noexcept {
        if (readers_.fetch_sub(1, std::memory_order_release) == (kClosed | 1)) {
            std::lock_guard lock(wait_mutex_);
            drained_.notify_all();
        }
    }

    static constexpr uint32_t kClosed = uint32_t{1} << 31;
    std::atomic<uint32_t> readers_{kClosed};
    std::atomic<Extension*> instance_{nullptr};
    uintptr_t generation_ = 0;
    std::mutex wait_mutex_;
    std::condition_variable drained_;
};

} // namespace ark::sdk
