#include "ark/core/resource_budget.hpp"

#include <algorithm>

namespace ark::core {

uint64_t default_instance_budget_limit(BudgetBucket bucket, bool is_manager) noexcept {
    constexpr uint64_t kMiB = 1024ull * 1024ull;
    switch (bucket) {
        case BudgetBucket::LuaVmBytes:             return 16ull * kMiB;
        case BudgetBucket::WasmVmBytes:            return 16ull * kMiB;
        case BudgetBucket::UiNodes:                return is_manager ? 1024ull : 512ull;
        case BudgetBucket::UiOverlays:             return is_manager ? 32ull : 16ull;
        case BudgetBucket::MountsAndSubscriptions: return is_manager ? 512ull : 256ull;
        case BudgetBucket::TextureBytes:           return is_manager ? 32ull * kMiB : 24ull * kMiB;
        case BudgetBucket::AudioWaveformBytes:     return 1ull * kMiB;
        case BudgetBucket::AudioWaveformItems:     return 8ull;
        case BudgetBucket::AudioPreloadSfx:        return 64ull;
        case BudgetBucket::MainQueueTasks:         return 256ull;
        case BudgetBucket::AsyncRequests:          return 32ull;
        case BudgetBucket::WebViewSessions:        return is_manager ? 4ull : 2ull;
        case BudgetBucket::WebViewVirtualBytes:    return 32ull * kMiB;
        case BudgetBucket::StorageBytes:           return 64ull * kMiB;
        case BudgetBucket::StorageFiles:           return 1024ull;
        case BudgetBucket::CallbackRefs:           return is_manager ? 512ull : 256ull;
        case BudgetBucket::PlatformWorkerTasks:    return is_manager ? 16ull : 8ull;
        case BudgetBucket::StoreWatches:           return 16ull;
        case BudgetBucket::Count:                  break;
    }
    return 0;
}

uint64_t default_global_budget_limit(BudgetBucket bucket) noexcept {
    constexpr uint64_t kMiB = 1024ull * 1024ull;
    switch (bucket) {
        case BudgetBucket::LuaVmBytes:             return 96ull * kMiB;
        case BudgetBucket::WasmVmBytes:            return 64ull * kMiB;
        case BudgetBucket::UiNodes:                return 4096ull;
        case BudgetBucket::UiOverlays:             return 64ull;
        case BudgetBucket::MountsAndSubscriptions: return 2048ull;
        case BudgetBucket::TextureBytes:           return 64ull * kMiB;
        case BudgetBucket::AudioWaveformBytes:     return 2ull * kMiB;
        case BudgetBucket::AudioWaveformItems:     return 32ull;
        case BudgetBucket::AudioPreloadSfx:        return 256ull;
        case BudgetBucket::MainQueueTasks:         return 4096ull;
        case BudgetBucket::AsyncRequests:          return 512ull;
        case BudgetBucket::WebViewSessions:        return 16ull;
        case BudgetBucket::WebViewVirtualBytes:    return 64ull * kMiB;
        case BudgetBucket::StorageBytes:           return 512ull * kMiB;
        case BudgetBucket::StorageFiles:           return 8192ull;
        case BudgetBucket::CallbackRefs:           return 2048ull;
        case BudgetBucket::PlatformWorkerTasks:    return 32ull;
        case BudgetBucket::StoreWatches:           return 128ull;
        case BudgetBucket::Count:                  break;
    }
    return 0;
}

GlobalResourceBudget::GlobalResourceBudget() noexcept {
    reset_defaults();
}

GlobalResourceBudget& GlobalResourceBudget::instance() noexcept {
    static GlobalResourceBudget s;
    return s;
}

void GlobalResourceBudget::reset_defaults() noexcept {
    for (size_t i = 0; i < kBudgetBucketCount; ++i) {
        buckets_[i].limit.store(default_global_budget_limit(static_cast<BudgetBucket>(i)), std::memory_order_relaxed);
    }
}

void GlobalResourceBudget::set_limit(BudgetBucket bucket, uint64_t limit) noexcept {
    const size_t idx = static_cast<size_t>(bucket);
    if (idx < kBudgetBucketCount) {
        buckets_[idx].limit.store(limit, std::memory_order_relaxed);
    }
}

uint64_t GlobalResourceBudget::limit(BudgetBucket bucket) const noexcept {
    const size_t idx = static_cast<size_t>(bucket);
    return idx < kBudgetBucketCount ? buckets_[idx].limit.load(std::memory_order_relaxed) : 0;
}

GlobalBudgetSnapshot GlobalResourceBudget::snapshot() const noexcept {
    GlobalBudgetSnapshot snap{};
    for (size_t i = 0; i < kBudgetBucketCount; ++i) {
        snap.buckets[i] = buckets_[i].snapshot();
    }
    snap.total_throttled_events = throttled_events_.load(std::memory_order_relaxed);
    snap.total_paused_events = paused_events_.load(std::memory_order_relaxed);
    snap.native_heap_unbounded_caveat = true;
    return snap;
}

ResourceBudgetLedger::ResourceBudgetLedger(bool is_manager) noexcept {
    for (size_t i = 0; i < kBudgetBucketCount; ++i) {
        buckets_[i].limit.store(default_instance_budget_limit(static_cast<BudgetBucket>(i), is_manager),
                                std::memory_order_relaxed);
    }
}

ResourceBudgetLedger::~ResourceBudgetLedger() noexcept {
    const bool unbounded = unbounded_.load(std::memory_order_acquire);
    auto& global = GlobalResourceBudget::instance();
    for (size_t i = 0; i < kBudgetBucketCount; ++i) {
        const uint64_t remaining = buckets_[i].current.exchange(0, std::memory_order_acq_rel);
        if (remaining > 0 && !unbounded) {
            global.counter(static_cast<BudgetBucket>(i)).release(remaining);
        }
    }
}

void ResourceBudgetLedger::set_unbounded(bool unbounded) noexcept {
    const bool prev = unbounded_.exchange(unbounded, std::memory_order_acq_rel);
    if (unbounded) {
        if (!prev) {
            // Release any prior global reservations so global ceilings aren't permanently held.
            auto& global = GlobalResourceBudget::instance();
            for (size_t i = 0; i < kBudgetBucketCount; ++i) {
                const uint64_t cur = buckets_[i].current.load(std::memory_order_acquire);
                if (cur > 0) global.counter(static_cast<BudgetBucket>(i)).release(cur);
            }
        }
        for (size_t i = 0; i < kBudgetBucketCount; ++i) {
            buckets_[i].limit.store(0, std::memory_order_relaxed);
        }
        reset_posture();
    }
}

void ResourceBudgetLedger::set_limit(BudgetBucket bucket, uint64_t limit) noexcept {
    const size_t idx = static_cast<size_t>(bucket);
    if (idx < kBudgetBucketCount) {
        buckets_[idx].limit.store(limit, std::memory_order_relaxed);
    }
}

uint64_t ResourceBudgetLedger::limit(BudgetBucket bucket) const noexcept {
    const size_t idx = static_cast<size_t>(bucket);
    return idx < kBudgetBucketCount ? buckets_[idx].limit.load(std::memory_order_relaxed) : 0;
}

void ResourceBudgetLedger::set_strike_thresholds(uint32_t throttle_strikes,
                                                 uint32_t pause_strikes,
                                                 uint32_t divisor) noexcept {
    throttle_threshold_.store(std::max<uint32_t>(1u, throttle_strikes), std::memory_order_relaxed);
    pause_threshold_.store(std::max<uint32_t>(throttle_strikes + 1u, pause_strikes), std::memory_order_relaxed);
    throttle_divisor_.store(std::max<uint32_t>(2u, divisor), std::memory_order_relaxed);
}

BudgetRejectCode ResourceBudgetLedger::try_reserve(BudgetBucket bucket, uint64_t amount,
                                                   bool allow_when_paused) noexcept {
    const size_t idx = static_cast<size_t>(bucket);
    if (idx >= kBudgetBucketCount) return BudgetRejectCode::HostResourceLimit;
    if (unbounded_.load(std::memory_order_acquire)) {
        if (amount > 0) {
            const uint64_t next = buckets_[idx].current.fetch_add(amount, std::memory_order_acq_rel) + amount;
            buckets_[idx].update_peak(next);
        }
        return BudgetRejectCode::Ok;
    }
    if (!allow_when_paused && posture() == ExecutionPosture::Paused) {
        buckets_[idx].rejections.fetch_add(1, std::memory_order_relaxed);
        last_reject_.store(static_cast<int32_t>(BudgetRejectCode::InstancePaused), std::memory_order_relaxed);
        return BudgetRejectCode::InstancePaused;
    }
    if (!buckets_[idx].try_reserve(amount)) {
        const auto code = reject_code_for_bucket(bucket, false);
        (void)record_violation(code, 1);
        return code;
    }
    auto& global = GlobalResourceBudget::instance();
    if (!global.counter(bucket).try_reserve(amount)) {
        buckets_[idx].release(amount);
        const auto code = reject_code_for_bucket(bucket, true);
        last_reject_.store(static_cast<int32_t>(code), std::memory_order_relaxed);
        return code;
    }
    return BudgetRejectCode::Ok;
}

void ResourceBudgetLedger::release(BudgetBucket bucket, uint64_t amount) noexcept {
    const size_t idx = static_cast<size_t>(bucket);
    if (idx >= kBudgetBucketCount) return;
    buckets_[idx].release(amount);
    if (!unbounded_.load(std::memory_order_acquire)) {
        GlobalResourceBudget::instance().counter(bucket).release(amount);
    }
}

void ResourceBudgetLedger::sync_external_usage(BudgetBucket bucket, uint64_t current_bytes,
                                               uint64_t peak_bytes, uint64_t limit_bytes) noexcept {
    const size_t idx = static_cast<size_t>(bucket);
    if (idx >= kBudgetBucketCount) return;
    auto& c = buckets_[idx];
    const uint64_t prev = c.current.exchange(current_bytes, std::memory_order_acq_rel);
    c.update_peak(std::max(current_bytes, peak_bytes));
    if (limit_bytes != 0) c.limit.store(limit_bytes, std::memory_order_relaxed);

    auto& g = GlobalResourceBudget::instance().counter(bucket);
    if (current_bytes > prev) {
        const uint64_t delta = current_bytes - prev;
        const uint64_t next = g.current.fetch_add(delta, std::memory_order_acq_rel) + delta;
        g.update_peak(next);
    } else if (prev > current_bytes) {
        g.release(prev - current_bytes);
    }
}

ExecutionPosture ResourceBudgetLedger::record_violation(BudgetRejectCode code, uint32_t weight) noexcept {
    if (unbounded_.load(std::memory_order_acquire)) {
        return ExecutionPosture::Active;
    }
    last_reject_.store(static_cast<int32_t>(code), std::memory_order_relaxed);
    const uint32_t delta = std::max<uint32_t>(1u, weight);
    const uint32_t count = strikes_.fetch_add(delta, std::memory_order_acq_rel) + delta;
    const uint32_t pause_at = pause_threshold_.load(std::memory_order_relaxed);
    const uint32_t throttle_at = throttle_threshold_.load(std::memory_order_relaxed);
    ExecutionPosture target = ExecutionPosture::Active;
    if (count >= pause_at) {
        target = ExecutionPosture::Paused;
    } else if (count >= throttle_at) {
        target = ExecutionPosture::Throttled;
    }
    const uint8_t target_u8 = static_cast<uint8_t>(target);
    uint8_t prev_u8 = posture_.load(std::memory_order_acquire);
    while (target_u8 > prev_u8) {
        if (posture_.compare_exchange_weak(prev_u8, target_u8,
                                           std::memory_order_acq_rel,
                                           std::memory_order_acquire)) {
            if (target == ExecutionPosture::Throttled) {
                GlobalResourceBudget::instance().record_throttle_escalation();
            } else if (target == ExecutionPosture::Paused) {
                GlobalResourceBudget::instance().record_pause_escalation();
            }
            return target;
        }
    }
    return static_cast<ExecutionPosture>(prev_u8);
}

bool ResourceBudgetLedger::should_run_frame_callback() noexcept {
    if (unbounded_.load(std::memory_order_acquire)) return true;
    const auto p = posture();
    if (p == ExecutionPosture::Active) return true;
    if (p == ExecutionPosture::Paused) return false;
    const uint32_t div = std::max<uint32_t>(2u, throttle_divisor_.load(std::memory_order_relaxed));
    const uint64_t tick = frame_gate_counter_.fetch_add(1, std::memory_order_relaxed);
    return (tick % div) == 0;
}

void ResourceBudgetLedger::reset_posture() noexcept {
    posture_.store(static_cast<uint8_t>(ExecutionPosture::Active), std::memory_order_release);
    strikes_.store(0, std::memory_order_relaxed);
    frame_gate_counter_.store(0, std::memory_order_relaxed);
    last_reject_.store(static_cast<int32_t>(BudgetRejectCode::Ok), std::memory_order_relaxed);
}

InstanceBudgetSnapshot ResourceBudgetLedger::snapshot(std::string mod_id, uint64_t instance_id) const noexcept {
    InstanceBudgetSnapshot snap{};
    snap.mod_id = std::move(mod_id);
    snap.instance_id = instance_id;
    snap.posture = posture();
    snap.strikes = strikes();
    snap.throttle_divisor = throttle_divisor_.load(std::memory_order_relaxed);
    snap.last_reject = last_reject();
    for (size_t i = 0; i < kBudgetBucketCount; ++i) {
        snap.buckets[i] = buckets_[i].snapshot();
    }
    return snap;
}

} // namespace ark::core
