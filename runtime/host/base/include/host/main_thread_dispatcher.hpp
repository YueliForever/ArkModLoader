#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ark/core/hal.hpp"
#include "host/async_request.hpp"

namespace ark::runtime {

using ModGenerationId = uint64_t;

struct MainThreadTaskStats {
    size_t pending = 0;
    uint64_t posted_total = 0;
    uint64_t executed_total = 0;
    uint64_t cancelled_total = 0;
    uint64_t dropped_total = 0;
    uint64_t exceptions_caught = 0;
};

struct AsyncRequestSummary {
    uint64_t id = 0;
    std::string domain;
    std::string mod_id;
    RequestPhase phase = RequestPhase::Preparing;
    bool retryable = false;
    std::string error;
};

struct AsyncRequestDiagnostics {
    size_t active_count = 0;
    size_t terminal_retained_count = 0;
    size_t preparing = 0;
    size_t committed = 0;
    size_t awaiting_confirmation = 0;
    size_t succeeded = 0;
    size_t failed = 0;
    size_t cancelled = 0;
    size_t timed_out = 0;
    size_t unconfirmed = 0;
    bool truncated = false;
    std::vector<AsyncRequestSummary> entries;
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
    struct Admission {
        std::atomic<bool> open{true};
        std::atomic<size_t> active{0};
    };

public:
    static constexpr size_t kDefaultMaxQueueSize = 4096;
    static constexpr size_t kDefaultDrainBudget = 256;
    static constexpr size_t kMaxReservedCompletions = 256;

    class CompletionSlot {
    public:
        CompletionSlot() = default;
        CompletionSlot(const CompletionSlot&) = delete;
        CompletionSlot& operator=(const CompletionSlot&) = delete;
        CompletionSlot(CompletionSlot&&) noexcept = default;
        CompletionSlot& operator=(CompletionSlot&& other) noexcept;
        ~CompletionSlot();
        [[nodiscard]] explicit operator bool() const noexcept { return bool(counter_); }

    private:
        friend class MainThreadDispatcher;
        friend struct RequestBook;
        bool managed_ = false;
        explicit CompletionSlot(std::shared_ptr<std::atomic<size_t>> counter)
            : counter_(std::move(counter)) {}
        std::shared_ptr<std::atomic<size_t>> counter_;
    };

    explicit MainThreadDispatcher(size_t max_queue_size = kDefaultMaxQueueSize,
                                  core::ILogger* logger = nullptr);

    ~MainThreadDispatcher();

    // Keep the dispatcher state alive across worker rebinding. Increment
    // before checking admission, so closing and observing zero can never
    // miss a job that has already entered. A null dispatcher is standalone.
    class Activity {
    public:
        explicit Activity(const MainThreadDispatcher* dispatcher)
            : state_(dispatcher ? dispatcher->admission_ : nullptr) {
            if (state_) ++state_->active;
        }
        Activity(const Activity&) = delete;
        Activity& operator=(const Activity&) = delete;
        ~Activity() { if (state_) --state_->active; }
        [[nodiscard]] bool accepting() const noexcept { return !state_ || state_->open.load(); }
    private:
        std::shared_ptr<Admission> state_;
    };

    // Shutdown is one-way. Existing submitted work retains its own receipt
    // until the final clear(), after workers have relinquished their borrows.
    void stop_accepting();
    [[nodiscard]] bool accepting() const noexcept { return admission_->open.load(); }
    [[nodiscard]] bool workers_drained() const noexcept { return !admission_->active.load(); }

    // During startup, policy changes must reach the assembling modules before
    // activation. This does not grant access to native scene objects.
    bool is_event_thread() const noexcept {
        return has_main_thread() ? is_main_thread() : std::this_thread::get_id() == assembly_thread_;
    }

    static constexpr size_t kMaxRequestRecords = 2 * kMaxReservedCompletions;
    static constexpr size_t kRequestsPerInstance = 32;
    static constexpr size_t kTasksPerInstance = 256;
    static constexpr auto kReceiptRetention = std::chrono::seconds(60);

    [[nodiscard]] AsyncRequest accept_request(std::string_view owner_mod_id, std::string_view domain,
        std::chrono::milliseconds timeout = std::chrono::seconds(60),
        std::shared_ptr<std::atomic<bool>> cancel_before_commit = {});
    [[nodiscard]] AsyncRequest find_request(uint64_t id, std::string_view domain = {}) const;
    size_t retire_requests(std::string_view domain, std::string_view owner_mod_id = {});

    MainThreadDispatcher(const MainThreadDispatcher&) = delete;
    MainThreadDispatcher& operator=(const MainThreadDispatcher&) = delete;

    /**
     * Enqueues a callback to execute on the main/GL thread.
     * Returns a non-zero task ID on success, or 0 if `fn` is empty or the queue is full.
     */
    uint64_t post(std::function<void()> fn, std::string_view owner_mod_id = {});

    /* Reserve bounded terminal delivery capacity before accepting an async request. */
    [[nodiscard]] CompletionSlot reserve_completion();
    /* Full queues defer reserved completions until the next drain frees space. */
    uint64_t post_completion(CompletionSlot slot, std::function<void()> fn,
                             std::string_view owner_mod_id = {});

    ModGenerationId begin_mod_generation(std::string_view owner_mod_id);
    size_t end_mod_generation(std::string_view owner_mod_id, ModGenerationId expected = 0);

    /**
     * Executes `fn` synchronously on the main/GL thread:
     *  - Executes inline on the bound thread. Before binding, rejects the callback.
     *  - Otherwise posts the callback and waits up to `timeout` for it to start. Once it
     *    starts, waits for it to finish so referenced caller state remains alive.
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
     * Cancels a queued task by ID until it begins execution, including within a drain batch.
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
    [[nodiscard]] AsyncRequestDiagnostics request_diagnostics(size_t max_entries = 32) const;

private:
    friend struct RequestBook;
    static constexpr ModGenerationId kImplicitGeneration = UINT64_MAX;
    bool cancel_task(uint64_t task_id, bool managed);
    enum class TaskState { Pending, Running, Cancelled };
    struct PendingTask {
        PendingTask(uint64_t task_id, std::string_view owner, std::function<void()> callback,
                    CompletionSlot completion,
                    std::shared_ptr<std::atomic<ModGenerationId>> current_generation,
                    ModGenerationId generation_id,
                    bool budget_reserved = false)
            : id(task_id), owner_mod_id(owner), fn(std::move(callback)),
              completion_slot(std::move(completion)),
              generation(std::move(current_generation)), generation_id(generation_id),
              budget_task_reserved(budget_reserved) {}

        ~PendingTask() { release_budget(); }

        void release_budget() noexcept {
            if (budget_task_reserved) {
                budget_task_reserved = false;
                if (owner) {
                    if (auto* ledger = owner->budget_if_allocated()) {
                        ledger->release(core::BudgetBucket::MainQueueTasks, 1);
                    }
                }
            }
        }

        uint64_t id;
        std::string owner_mod_id;
        std::function<void()> fn;
        CompletionSlot completion_slot;
        std::shared_ptr<std::atomic<ModGenerationId>> generation;
        ModGenerationId generation_id;
        core::OwnerToken owner = core::current_owner();
        bool budget_task_reserved = false;
        std::atomic<TaskState> state{TaskState::Pending};
    };

    using TaskList = std::list<PendingTask>;
    uint64_t post_task(CompletionSlot slot, std::function<void()> fn, std::string_view owner_mod_id);
    void sweep_requests(bool shutdown = false);
    const std::shared_ptr<Admission> admission_ = std::make_shared<Admission>();
    std::shared_ptr<RequestBook> requests_;
    core::ResourceDomain ownership_;
    size_t cancel_owner_locked(std::string_view owner_mod_id, TaskList& dropped,
                               const core::OwnerToken& instance = {});
    void refill_completions_locked();

    size_t max_queue_size_ = kDefaultMaxQueueSize;
    core::ILogger* logger_ = nullptr;
    std::atomic<bool> main_thread_known_{false};
    const std::thread::id assembly_thread_ = std::this_thread::get_id();
    std::thread::id main_thread_id_{};
    mutable std::mutex mutex_;
    TaskList queue_;
    TaskList ready_;
    TaskList deferred_completions_;
    PendingTask* current_task_ = nullptr;
    bool draining_ = false;
    std::unordered_map<uint64_t, size_t> queued_by_instance_;
    std::unordered_map<std::string, std::shared_ptr<std::atomic<ModGenerationId>>> mod_generations_;
    ModGenerationId next_generation_ = 1;
    std::shared_ptr<std::atomic<size_t>> reserved_completions_;
    uint64_t next_id_ = 1;
    uint64_t posted_total_ = 0;
    uint64_t executed_total_ = 0;
    uint64_t cancelled_total_ = 0;
    uint64_t dropped_total_ = 0;
    uint64_t exceptions_caught_ = 0;
};

} // namespace ark::runtime
