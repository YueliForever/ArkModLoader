#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace ark::core {

/**
 * Lock-free, async-signal-safe crash attribution breadcrumb stack.
 *
 * Tracks which mod and execution phase are currently running on each thread using
 * fixed-size static buffers (zero heap allocations, zero mutexes, zero dynamic TLS).
 *
 * POSIX crash signal handlers (`SIGSEGV`/`SIGABRT`/`SIGBUS`/`SIGFPE`) can safely call
 * `current_thread_snapshot()` or `format_crash_report()` to emit an `ARKCRASH1`
 * marker file identifying the exact faulting mod without risking signal-handler
 * deadlocks or allocator corruption.
 */
class CrashBreadcrumb {
public:
    static constexpr size_t kMaxThreads = 16;
    static constexpr size_t kMaxDepth = 8;
    static constexpr size_t kModIdCapacity = 96;
    static constexpr size_t kPhaseCapacity = 48;

    struct Snapshot {
        bool valid = false;
        char mod_id[kModIdCapacity]{};
        char phase[kPhaseCapacity]{};
        uint32_t depth = 0;
    };

    class Scope {
    public:
        Scope() noexcept = default;
        Scope(std::string_view mod_id, std::string_view phase) noexcept;
        ~Scope() noexcept;

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
        Scope(Scope&& other) noexcept;
        Scope& operator=(Scope&& other) noexcept;

        [[nodiscard]] bool active() const noexcept { return active_; }

    private:
        bool active_ = false;
    };

    /* Push/pop an attribution frame on the calling thread (lock-free, no heap allocs). */
    static void push(std::string_view mod_id, std::string_view phase) noexcept;
    static void pop() noexcept;

    /* Async-signal-safe snapshot of the calling thread's innermost active mod frame. */
    [[nodiscard]] static Snapshot current_thread_snapshot() noexcept;

    /* Async-signal-safe formatter producing an `ARKCRASH1` key=value crash report.
     * Returns number of bytes written (excluding trailing NUL) into `out_buf`. */
    static size_t format_crash_report(int signal_num, char* out_buf, size_t out_cap) noexcept;

    /* Clears all thread slots (for deterministic unit tests). */
    static void reset_for_testing() noexcept;
};

} // namespace ark::core
