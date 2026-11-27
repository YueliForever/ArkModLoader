#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include "ark/core/hal.hpp"

namespace ark::runtime {

struct MainThreadTaskStats {
    size_t pending = 0;
    uint64_t posted_total = 0;
    uint64_t executed_total = 0;
    uint64_t cancelled_total = 0;
    uint64_t dropped_total = 0;
    uint64_t exceptions_caught = 0;
};

/**
 * Platform-neutral Main / GL Thread Dispatcher (Stage A1 / A4).
 *
 * Provides a single authoritative Snapshot/Edit marshaling queue drained on the
 * Cocos2d-x GL/main thread (via DirectorTickService) so background subsystems
 * (IPC, Network, Platform Bridge, Live Catalog, Audio) never touch live scene
 * objects off-thread and never need to maintain separate ad-hoc queues.
 *
 * Guarantees:
 *  - Thread-safe `post()`, `cancel()`, `cancel_for_owner()`, and `drain()`.
 *  - Re-entrancy safe: locks are released before executing each task so callbacks
 *    may enqueue follow-up tasks or cancel sibling tasks without deadlocking.
 *  - Per-mod cleanup: `cancel_for_owner(mod_id)` drops queued tasks owned by an
 *    unloading mod before they can execute against torn-down state.
 *  - Bounded queue capacity to prevent runaway background producers from OOM.
 */
class MainThreadDispatcher {
public:
    static constexpr size_t kDefaultMaxQueueSize = 4096;
    static constexpr size_t kDefaultDrainBudget = 256;

    explicit MainThreadDispatcher(size_t max_queue_size = kDefaultMaxQueueSize,
                                  core::ILogger* logger = nullptr);

    MainThreadDispatcher(const MainThreadDispatcher&) = delete;
    MainThreadDispatcher& operator=(const MainThreadDispatcher&) = delete;

    /**
     * Enqueues a callback to execute on the main/GL thread.
     * Returns a non-zero task ID on success, or 0 if `fn` is empty or the queue is full.
     */
    uint64_t post(std::function<void()> fn, std::string_view owner_mod_id = {});

    /**
     * Executes `fn` synchronously on the main/GL thread:
     *  - If no main thread has been bound yet (e.g., single-threaded host tests before first drain)
     *    OR the caller is already on the main/GL thread, executes `fn` inline immediately.
     *  - Otherwise posts `fn` onto this dispatcher and waits up to `timeout` for completion,
     *    cancelling the queued task on timeout and waking immediately if the dispatcher clears.
     */
    bool post_and_wait(std::function<bool(std::string*)> fn,
                       std::chrono::milliseconds timeout = std::chrono::seconds(10),
                       std::string_view owner_mod_id = {},
                       std::string* out_error = nullptr);

    /**
     * Explicitly binds the calling thread as the main/GL thread (also auto-bound on first `drain()`).
     */
    void bind_current_thread_as_main() noexcept;

    [[nodiscard]] bool has_main_thread() const noexcept;
    [[nodiscard]] bool is_main_thread() const noexcept;

    /**
     * Cancels a queued task by ID if it has not yet been dequeued for execution.
     */
    bool cancel(uint64_t task_id);

    /**
     * Cancels all pending tasks owned by `owner_mod_id` (invoked on mod unload).
     */
    size_t cancel_for_owner(std::string_view owner_mod_id);

    /**
     * Executes up to `max_tasks` queued callbacks on the calling (main/GL) thread.
     * Passing `max_tasks == 0` drains all currently queued tasks.
     * Returns the number of tasks executed in this call.
     */
    size_t drain(size_t max_tasks = kDefaultDrainBudget);

    /**
     * Discards all pending tasks (invoked during runtime shutdown).
     */
    void clear();

    [[nodiscard]] size_t pending_count() const;
    [[nodiscard]] MainThreadTaskStats stats() const;

private:
    struct PendingTask {
        uint64_t id = 0;
        std::string owner_mod_id;
        std::function<void()> fn;
    };

    size_t max_queue_size_ = kDefaultMaxQueueSize;
    core::ILogger* logger_ = nullptr;
    std::atomic<bool> main_thread_known_{false};
    std::thread::id main_thread_id_{};
    mutable std::mutex mutex_;
    std::deque<PendingTask> queue_;
    uint64_t next_id_ = 1;
    uint64_t posted_total_ = 0;
    uint64_t executed_total_ = 0;
    uint64_t cancelled_total_ = 0;
    uint64_t dropped_total_ = 0;
    uint64_t exceptions_caught_ = 0;
};

} // namespace ark::runtime
