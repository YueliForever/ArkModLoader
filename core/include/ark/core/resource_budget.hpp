#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace ark::core {

/**
 * Structured budget rejection / protection codes shared across all four resource tiers.
 *
 * Honest process-boundary caveat (A14):
 *   Host-managed tiered budgets accurately bound Script VM allocations (Lua / Wasm),
 *   host-proxied resources (UI nodes, overlays, mounts, subscriptions, listeners),
 *   texture & audio caches/buffers, and queues/files/callbacks. Arbitrary native heap
 *   allocations (`malloc`/`new`/`mmap`) made directly by in-process C/C++ native mods
 *   cannot be intercepted or capped by these budgets.
 */
enum class BudgetRejectCode : int32_t {
    Ok = 0,
    VmMemoryExceeded = 1,
    GlobalVmMemoryExceeded = 2,
    WatchdogExceeded = 3,
    HostResourceLimit = 4,
    TextureLimit = 5,
    AudioLimit = 6,
    QueueLimit = 7,
    FileLimit = 8,
    CallbackLimit = 9,
    InstanceThrottled = 10,
    InstancePaused = 11,
};

[[nodiscard]] constexpr std::string_view budget_reject_code_name(BudgetRejectCode code) noexcept {
    switch (code) {
        case BudgetRejectCode::Ok:                     return "ok";
        case BudgetRejectCode::VmMemoryExceeded:       return "budget_vm_memory_exceeded";
        case BudgetRejectCode::GlobalVmMemoryExceeded: return "budget_global_vm_memory_exceeded";
        case BudgetRejectCode::WatchdogExceeded:       return "budget_watchdog_exceeded";
        case BudgetRejectCode::HostResourceLimit:      return "budget_host_resource_limit";
        case BudgetRejectCode::TextureLimit:           return "budget_texture_limit";
        case BudgetRejectCode::AudioLimit:             return "budget_audio_limit";
        case BudgetRejectCode::QueueLimit:             return "budget_queue_limit";
        case BudgetRejectCode::FileLimit:              return "budget_file_limit";
        case BudgetRejectCode::CallbackLimit:          return "budget_callback_limit";
        case BudgetRejectCode::InstanceThrottled:      return "budget_instance_throttled";
        case BudgetRejectCode::InstancePaused:         return "budget_instance_paused";
    }
    return "budget_unknown";
}

enum class ExecutionPosture : uint8_t {
    Active = 0,
    Throttled = 1,  // Offending instance runs at reduced cadence (1 in N frames)
    Paused = 2,     // Offending instance frame callbacks & new resource admissions paused
};

enum class BudgetBucket : size_t {
    // Tier 1: Script VM memory
    LuaVmBytes = 0,
    WasmVmBytes = 1,
    // Tier 2: Host-proxied mod resources
    UiNodes = 2,
    UiOverlays = 3,
    MountsAndSubscriptions = 4,
    // Tier 3: Texture & Audio
    TextureBytes = 5,
    AudioWaveformBytes = 6,
    AudioWaveformItems = 7,
    AudioPreloadSfx = 8,
    // Tier 4: Queues, Files & Callbacks
    MainQueueTasks = 9,
    AsyncRequests = 10,
    WebViewSessions = 11,
    WebViewVirtualBytes = 12,
    StorageBytes = 13,
    StorageFiles = 14,
    CallbackRefs = 15,
    PlatformWorkerTasks = 16,
    StoreWatches = 17,
    Count = 18,
};

constexpr size_t kBudgetBucketCount = static_cast<size_t>(BudgetBucket::Count);

[[nodiscard]] constexpr BudgetRejectCode reject_code_for_bucket(BudgetBucket bucket, bool global_hit) noexcept {
    switch (bucket) {
        case BudgetBucket::LuaVmBytes:
        case BudgetBucket::WasmVmBytes:
            return global_hit ? BudgetRejectCode::GlobalVmMemoryExceeded : BudgetRejectCode::VmMemoryExceeded;
        case BudgetBucket::UiNodes:
        case BudgetBucket::UiOverlays:
        case BudgetBucket::MountsAndSubscriptions:
            return BudgetRejectCode::HostResourceLimit;
        case BudgetBucket::TextureBytes:
            return BudgetRejectCode::TextureLimit;
        case BudgetBucket::AudioWaveformBytes:
        case BudgetBucket::AudioWaveformItems:
        case BudgetBucket::AudioPreloadSfx:
            return BudgetRejectCode::AudioLimit;
        case BudgetBucket::MainQueueTasks:
        case BudgetBucket::AsyncRequests:
        case BudgetBucket::WebViewSessions:
        case BudgetBucket::PlatformWorkerTasks:
        case BudgetBucket::StoreWatches:
            return BudgetRejectCode::QueueLimit;
        case BudgetBucket::WebViewVirtualBytes:
        case BudgetBucket::StorageBytes:
        case BudgetBucket::StorageFiles:
            return BudgetRejectCode::FileLimit;
        case BudgetBucket::CallbackRefs:
            return BudgetRejectCode::CallbackLimit;
        case BudgetBucket::Count:
            break;
    }
    return BudgetRejectCode::HostResourceLimit;
}

struct BudgetCounterSnapshot {
    uint64_t current = 0;
    uint64_t peak = 0;
    uint64_t limit = 0;
    uint64_t rejections = 0;
};

struct InstanceBudgetSnapshot {
    std::string mod_id;
    uint64_t instance_id = 0;
    ExecutionPosture posture = ExecutionPosture::Active;
    uint32_t strikes = 0;
    uint32_t throttle_divisor = 4;
    BudgetRejectCode last_reject = BudgetRejectCode::Ok;
    std::array<BudgetCounterSnapshot, kBudgetBucketCount> buckets{};
};

struct GlobalBudgetSnapshot {
    std::array<BudgetCounterSnapshot, kBudgetBucketCount> buckets{};
    uint64_t total_throttled_events = 0;
    uint64_t total_paused_events = 0;
    bool native_heap_unbounded_caveat = true;
};

struct AtomicBudgetCounter {
    std::atomic<uint64_t> current{0};
    std::atomic<uint64_t> peak{0};
    std::atomic<uint64_t> limit{0};
    std::atomic<uint64_t> rejections{0};

    void update_peak(uint64_t value) noexcept {
        uint64_t prev = peak.load(std::memory_order_relaxed);
        while (value > prev && !peak.compare_exchange_weak(prev, value, std::memory_order_relaxed)) {}
    }

    bool try_reserve(uint64_t amount) noexcept {
        if (amount == 0) return true;
        const uint64_t cap = limit.load(std::memory_order_relaxed);
        uint64_t cur = current.load(std::memory_order_relaxed);
        for (;;) {
            if (cap != 0 && (amount > cap || cur > cap - amount)) {
                rejections.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            const uint64_t next = cur + amount;
            if (current.compare_exchange_weak(cur, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                update_peak(next);
                return true;
            }
        }
    }

    void record_usage(uint64_t new_current) noexcept {
        current.store(new_current, std::memory_order_relaxed);
        update_peak(new_current);
    }

    void release(uint64_t amount) noexcept {
        if (amount == 0) return;
        uint64_t cur = current.load(std::memory_order_relaxed);
        for (;;) {
            const uint64_t next = (cur > amount) ? (cur - amount) : 0;
            if (current.compare_exchange_weak(cur, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                return;
            }
        }
    }

    [[nodiscard]] BudgetCounterSnapshot snapshot() const noexcept {
        return BudgetCounterSnapshot{
            current.load(std::memory_order_relaxed),
            peak.load(std::memory_order_relaxed),
            limit.load(std::memory_order_relaxed),
            rejections.load(std::memory_order_relaxed),
        };
    }
};

class GlobalResourceBudget {
public:
    static GlobalResourceBudget& instance() noexcept;

    void reset_defaults() noexcept;
    void set_limit(BudgetBucket bucket, uint64_t limit) noexcept;
    [[nodiscard]] uint64_t limit(BudgetBucket bucket) const noexcept;
    [[nodiscard]] AtomicBudgetCounter& counter(BudgetBucket bucket) noexcept {
        return buckets_[static_cast<size_t>(bucket)];
    }
    [[nodiscard]] const AtomicBudgetCounter& counter(BudgetBucket bucket) const noexcept {
        return buckets_[static_cast<size_t>(bucket)];
    }
    void record_throttle_escalation() noexcept {
        throttled_events_.fetch_add(1, std::memory_order_relaxed);
    }
    void record_pause_escalation() noexcept {
        paused_events_.fetch_add(1, std::memory_order_relaxed);
    }
    [[nodiscard]] GlobalBudgetSnapshot snapshot() const noexcept;

private:
    GlobalResourceBudget() noexcept;
    std::array<AtomicBudgetCounter, kBudgetBucketCount> buckets_{};
    std::atomic<uint64_t> throttled_events_{0};
    std::atomic<uint64_t> paused_events_{0};
};

class ResourceBudgetLedger final {
public:
    explicit ResourceBudgetLedger(bool is_manager = false) noexcept;
    ~ResourceBudgetLedger() noexcept;

    void set_limit(BudgetBucket bucket, uint64_t limit) noexcept;
    [[nodiscard]] uint64_t limit(BudgetBucket bucket) const noexcept;
    void set_strike_thresholds(uint32_t throttle_strikes, uint32_t pause_strikes, uint32_t divisor = 4) noexcept;
    void set_unbounded(bool unbounded) noexcept;
    [[nodiscard]] bool is_unbounded() const noexcept {
        return unbounded_.load(std::memory_order_acquire);
    }

    // Atomically reserves against both per-instance and global ceilings.
    // Returns BudgetRejectCode::Ok on success; on failure increments strikes & returns structured code.
    [[nodiscard]] BudgetRejectCode try_reserve(BudgetBucket bucket, uint64_t amount = 1,
                                               bool allow_when_paused = false) noexcept;

    // Releases a previously reserved amount from both per-instance and global counters.
    void release(BudgetBucket bucket, uint64_t amount = 1) noexcept;

    // Records externally metered usage (e.g., Lua VM allocator or Wasm memory) without double-reserving.
    void sync_external_usage(BudgetBucket bucket, uint64_t current_bytes, uint64_t peak_bytes, uint64_t limit_bytes) noexcept;

    // Records a budget/watchdog/frame-overrun violation and escalates posture (Active -> Throttled -> Paused).
    ExecutionPosture record_violation(BudgetRejectCode code, uint32_t weight = 1) noexcept;

    // Fast path for frame callbacks: single atomic load when Active.
    [[nodiscard]] bool should_run_frame_callback() noexcept;

    void reset_posture() noexcept;

    [[nodiscard]] ExecutionPosture posture() const noexcept {
        return static_cast<ExecutionPosture>(posture_.load(std::memory_order_acquire));
    }
    [[nodiscard]] uint32_t strikes() const noexcept {
        return strikes_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] BudgetRejectCode last_reject() const noexcept {
        return static_cast<BudgetRejectCode>(last_reject_.load(std::memory_order_relaxed));
    }
    [[nodiscard]] uint64_t current(BudgetBucket bucket) const noexcept {
        return buckets_[static_cast<size_t>(bucket)].current.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t peak(BudgetBucket bucket) const noexcept {
        return buckets_[static_cast<size_t>(bucket)].peak.load(std::memory_order_relaxed);
    }
    [[nodiscard]] InstanceBudgetSnapshot snapshot(std::string mod_id, uint64_t instance_id) const noexcept;

private:
    std::array<AtomicBudgetCounter, kBudgetBucketCount> buckets_{};
    std::atomic<uint8_t> posture_{static_cast<uint8_t>(ExecutionPosture::Active)};
    std::atomic<uint32_t> strikes_{0};
    std::atomic<uint32_t> throttle_threshold_{5};
    std::atomic<uint32_t> pause_threshold_{12};
    std::atomic<uint32_t> throttle_divisor_{4};
    std::atomic<uint64_t> frame_gate_counter_{0};
    std::atomic<int32_t> last_reject_{static_cast<int32_t>(BudgetRejectCode::Ok)};
    std::atomic<bool> unbounded_{false};
};

// Default per-instance limits (user mods vs built-in manager)
[[nodiscard]] uint64_t default_instance_budget_limit(BudgetBucket bucket, bool is_manager) noexcept;
[[nodiscard]] uint64_t default_global_budget_limit(BudgetBucket bucket) noexcept;

} // namespace ark::core
