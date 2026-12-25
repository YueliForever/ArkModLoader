#include "ark/core/crash_breadcrumb.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>

#if defined(_WIN32)
#include <functional>
#include <thread>
#else
#include <pthread.h>
#endif

namespace ark::core {

namespace {

static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "CrashBreadcrumb requires lock-free 64-bit atomics for async-signal safety");
static_assert(std::atomic<uint32_t>::is_always_lock_free,
              "CrashBreadcrumb requires lock-free 32-bit atomics for async-signal safety");

enum LeaseState : uint32_t {
    kLeaseFree      = 0u,
    kLeaseAcquiring = 1u,
    kLeaseActive    = 2u,
    kLeaseIdle      = 3u,
};

struct BreadcrumbFrame {
    char mod_id[CrashBreadcrumb::kModIdCapacity]{};
    char phase[CrashBreadcrumb::kPhaseCapacity]{};
};

struct ThreadBreadcrumbSlot {
    std::atomic<uint32_t> lease_state{kLeaseFree};
    std::atomic<uint64_t> thread_id{0};
    std::atomic<uint32_t> depth{0};
    std::atomic<uint32_t> overflow_depth{0};
    BreadcrumbFrame frames[CrashBreadcrumb::kMaxDepth]{};
};

struct BreadcrumbRegistry {
    std::array<ThreadBreadcrumbSlot, CrashBreadcrumb::kMaxThreads> slots{};
};

constinit BreadcrumbRegistry g_breadcrumb_registry{};

BreadcrumbRegistry& registry() noexcept {
    return g_breadcrumb_registry;
}

uint64_t current_thread_key() noexcept {
#if defined(_WIN32)
    const size_t h = std::hash<std::thread::id>{}(std::this_thread::get_id());
    return static_cast<uint64_t>(h) | 1ull;
#else
    const pthread_t self = pthread_self();
    uint64_t tid = 0;
    const size_t copy_len = sizeof(self) < sizeof(tid) ? sizeof(self) : sizeof(tid);
    std::memcpy(&tid, &self, copy_len);
    return tid | 1ull;
#endif
}

void copy_sanitized(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    for (size_t i = 0; i < n; ++i) {
        const char c = src[i];
        dst[i] = (c == '\r' || c == '\n' || c == '\0') ? ' ' : c;
    }
    dst[n] = '\0';
}

ThreadBreadcrumbSlot* find_active_thread_slot(uint64_t tid) noexcept {
    auto& slots = registry().slots;
    for (auto& slot : slots) {
        if (slot.lease_state.load(std::memory_order_acquire) == kLeaseActive &&
            slot.thread_id.load(std::memory_order_acquire) == tid) {
            return &slot;
        }
    }
    return nullptr;
}

ThreadBreadcrumbSlot* acquire_thread_slot(uint64_t tid) noexcept {
    auto& slots = registry().slots;
    // Fast path 1: nested push on a slot already actively owned by this thread.
    if (auto* active = find_active_thread_slot(tid)) {
        return active;
    }
    // Fast path 2: re-acquire an Idle slot still tagged with this thread's ID via atomic CAS.
    for (auto& slot : slots) {
        if (slot.thread_id.load(std::memory_order_acquire) != tid) continue;
        uint32_t expected = kLeaseIdle;
        if (slot.lease_state.compare_exchange_strong(
                expected, kLeaseAcquiring, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            slot.depth.store(0, std::memory_order_relaxed);
            slot.overflow_depth.store(0, std::memory_order_relaxed);
            slot.thread_id.store(tid, std::memory_order_release);
            return &slot;
        }
    }
    // Pass 1: claim an unused Free slot (Free -> Acquiring).
    for (auto& slot : slots) {
        uint32_t expected = kLeaseFree;
        if (slot.lease_state.compare_exchange_strong(
                expected, kLeaseAcquiring, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            slot.depth.store(0, std::memory_order_relaxed);
            slot.overflow_depth.store(0, std::memory_order_relaxed);
            slot.thread_id.store(tid, std::memory_order_release);
            return &slot;
        }
    }
    // Pass 2: reclaim an Idle slot (Idle -> Acquiring) atomically before rewriting thread_id.
    for (auto& slot : slots) {
        uint32_t expected = kLeaseIdle;
        if (slot.lease_state.compare_exchange_strong(
                expected, kLeaseAcquiring, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            slot.depth.store(0, std::memory_order_relaxed);
            slot.overflow_depth.store(0, std::memory_order_relaxed);
            slot.thread_id.store(tid, std::memory_order_release);
            return &slot;
        }
    }
    return nullptr;
}

void append_str(char* dst, size_t cap, size_t& pos, const char* s) noexcept {
    if (!dst || !s || cap == 0) return;
    while (*s && pos + 1 < cap) {
        dst[pos++] = *s++;
    }
}

void append_int(char* dst, size_t cap, size_t& pos, int value) noexcept {
    if (!dst || cap == 0) return;
    uint32_t u = 0;
    if (value < 0) {
        if (pos + 1 < cap) dst[pos++] = '-';
        u = static_cast<uint32_t>(-(value + 1)) + 1u;
    } else {
        u = static_cast<uint32_t>(value);
    }
    char digits[16]{};
    size_t count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (u % 10u));
        u /= 10u;
    } while (u > 0 && count < sizeof(digits));
    while (count > 0 && pos + 1 < cap) {
        dst[pos++] = digits[--count];
    }
}

} // namespace

CrashBreadcrumb::Scope::Scope(std::string_view mod_id, std::string_view phase) noexcept {
    if (!mod_id.empty()) {
        CrashBreadcrumb::push(mod_id, phase);
        active_ = true;
    }
}

CrashBreadcrumb::Scope::~Scope() noexcept {
    if (active_) {
        CrashBreadcrumb::pop();
        active_ = false;
    }
}

CrashBreadcrumb::Scope::Scope(Scope&& other) noexcept : active_(other.active_) {
    other.active_ = false;
}

CrashBreadcrumb::Scope& CrashBreadcrumb::Scope::operator=(Scope&& other) noexcept {
    if (this != &other) {
        if (active_) CrashBreadcrumb::pop();
        active_ = other.active_;
        other.active_ = false;
    }
    return *this;
}

void CrashBreadcrumb::push(std::string_view mod_id, std::string_view phase) noexcept {
    if (mod_id.empty()) return;
    const uint64_t tid = current_thread_key();
    ThreadBreadcrumbSlot* slot = acquire_thread_slot(tid);
    if (!slot) return;

    const uint32_t d = slot->depth.load(std::memory_order_relaxed);
    if (d >= kMaxDepth) {
        slot->overflow_depth.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    // Write payload into frames[d] BEFORE publishing depth = d + 1 so an interrupting
    // signal always observes a completely initialized frame at frames[depth - 1].
    copy_sanitized(slot->frames[d].mod_id, kModIdCapacity, mod_id);
    copy_sanitized(slot->frames[d].phase, kPhaseCapacity, phase.empty() ? "unknown" : phase);
    std::atomic_signal_fence(std::memory_order_release);
    slot->depth.store(d + 1u, std::memory_order_release);
    if (d == 0u) {
        slot->lease_state.store(kLeaseActive, std::memory_order_release);
    }
}

void CrashBreadcrumb::pop() noexcept {
    const uint64_t tid = current_thread_key();
    ThreadBreadcrumbSlot* slot = find_active_thread_slot(tid);
    if (!slot) return;

    const uint32_t overflow = slot->overflow_depth.load(std::memory_order_relaxed);
    if (overflow > 0) {
        slot->overflow_depth.store(overflow - 1u, std::memory_order_relaxed);
        return;
    }

    const uint32_t d = slot->depth.load(std::memory_order_relaxed);
    if (d > 1u) {
        std::atomic_signal_fence(std::memory_order_release);
        slot->depth.store(d - 1u, std::memory_order_release);
    } else {
        std::atomic_signal_fence(std::memory_order_release);
        slot->depth.store(0u, std::memory_order_release);
        slot->lease_state.store(kLeaseIdle, std::memory_order_release);
    }
}

CrashBreadcrumb::Snapshot CrashBreadcrumb::current_thread_snapshot() noexcept {
    Snapshot snap{};
    const uint64_t tid = current_thread_key();
    const auto& slots = registry().slots;
    for (const auto& slot : slots) {
        // Load depth with acquire first so any slot being reclaimed by another thread
        // (thread_id stored with release before depth=1) cannot misattribute stale tid.
        const uint32_t d = slot.depth.load(std::memory_order_acquire);
        if (d == 0u || d > kMaxDepth) continue;
        const uint32_t state = slot.lease_state.load(std::memory_order_acquire);
        if (state != kLeaseActive && state != kLeaseAcquiring) continue;
        if (slot.thread_id.load(std::memory_order_acquire) != tid) continue;
        std::atomic_signal_fence(std::memory_order_acquire);

        const BreadcrumbFrame& top = slot.frames[d - 1u];
        snap.valid = (top.mod_id[0] != '\0');
        snap.depth = d;
        std::memcpy(snap.mod_id, top.mod_id, kModIdCapacity);
        snap.mod_id[kModIdCapacity - 1] = '\0';
        std::memcpy(snap.phase, top.phase, kPhaseCapacity);
        snap.phase[kPhaseCapacity - 1] = '\0';
        return snap;
    }
    return snap;
}

size_t CrashBreadcrumb::format_crash_report(int signal_num, char* out_buf, size_t out_cap) noexcept {
    if (!out_buf || out_cap == 0) return 0;
    const Snapshot snap = current_thread_snapshot();
    size_t pos = 0;
    append_str(out_buf, out_cap, pos, "ARKCRASH1\nmod_id=");
    if (snap.valid) {
        append_str(out_buf, out_cap, pos, snap.mod_id);
    }
    append_str(out_buf, out_cap, pos, "\nphase=");
    if (snap.valid && snap.phase[0] != '\0') {
        append_str(out_buf, out_cap, pos, snap.phase);
    } else {
        append_str(out_buf, out_cap, pos, "host");
    }
    append_str(out_buf, out_cap, pos, "\nsignal=");
    append_int(out_buf, out_cap, pos, signal_num);
    append_str(out_buf, out_cap, pos, "\n");
    out_buf[pos] = '\0';
    return pos;
}

void CrashBreadcrumb::reset_for_testing() noexcept {
    auto& slots = registry().slots;
    for (auto& slot : slots) {
        slot.depth.store(0, std::memory_order_release);
        slot.overflow_depth.store(0, std::memory_order_release);
        slot.thread_id.store(0, std::memory_order_release);
        for (auto& frame : slot.frames) {
            frame.mod_id[0] = '\0';
            frame.phase[0] = '\0';
        }
        slot.lease_state.store(kLeaseFree, std::memory_order_release);
    }
}

} // namespace ark::core
