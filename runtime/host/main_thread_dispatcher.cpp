#include "host/main_thread_dispatcher.hpp"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <memory>
#include <vector>

namespace ark::runtime {

MainThreadDispatcher::MainThreadDispatcher(size_t max_queue_size, core::ILogger* logger)
    : max_queue_size_(max_queue_size == 0 ? 1 : max_queue_size),
      logger_(logger) {}

uint64_t MainThreadDispatcher::post(std::function<void()> fn, std::string_view owner_mod_id) {
    if (!fn) return 0;
    std::lock_guard lock(mutex_);
    if (queue_.size() >= max_queue_size_) {
        ++dropped_total_;
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "MainThread",
                         "Task queue full (" + std::to_string(max_queue_size_) +
                             "); dropping task for owner='" + std::string(owner_mod_id) + "'");
        }
        return 0;
    }
    const uint64_t id = next_id_++;
    queue_.push_back(PendingTask{id, std::string(owner_mod_id), std::move(fn)});
    ++posted_total_;
    return id;
}

void MainThreadDispatcher::bind_current_thread_as_main() noexcept {
    if (main_thread_known_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
    if (!main_thread_known_.load(std::memory_order_relaxed)) {
        main_thread_id_ = std::this_thread::get_id();
        main_thread_known_.store(true, std::memory_order_release);
    }
}

bool MainThreadDispatcher::has_main_thread() const noexcept {
    return main_thread_known_.load(std::memory_order_acquire);
}

bool MainThreadDispatcher::is_main_thread() const noexcept {
    return main_thread_known_.load(std::memory_order_acquire) &&
           std::this_thread::get_id() == main_thread_id_;
}

bool MainThreadDispatcher::post_and_wait(std::function<bool(std::string*)> fn,
                                         std::chrono::milliseconds timeout,
                                         std::string_view owner_mod_id,
                                         std::string* out_error) {
    if (!fn) {
        if (out_error) *out_error = "Main-thread task callback is empty";
        return false;
    }
    if (!has_main_thread() || is_main_thread()) {
        return fn(out_error);
    }

    struct SyncState {
        std::mutex mutex;
        std::condition_variable cv;
        enum class Phase : uint8_t { Pending, Running, Cancelled, Done } phase = Phase::Pending;
        bool ok = false;
        std::string error;
    };

    struct DropWakeGuard {
        std::shared_ptr<SyncState> state;
        explicit DropWakeGuard(std::shared_ptr<SyncState> s) : state(std::move(s)) {}
        DropWakeGuard(const DropWakeGuard&) = delete;
        DropWakeGuard& operator=(const DropWakeGuard&) = delete;
        ~DropWakeGuard() {
            if (!state) return;
            bool should_notify = false;
            {
                std::lock_guard lk(state->mutex);
                if (state->phase == SyncState::Phase::Pending) {
                    state->phase = SyncState::Phase::Cancelled;
                    state->ok = false;
                    if (state->error.empty()) {
                        state->error = "Main-thread task was cancelled before execution";
                    }
                    should_notify = true;
                }
            }
            if (should_notify) {
                state->cv.notify_all();
            }
        }
    };

    auto state = std::make_shared<SyncState>();
    auto drop_guard = std::make_shared<DropWakeGuard>(state);
    auto fn_holder = std::make_shared<std::function<bool(std::string*)>>(std::move(fn));

    const uint64_t task_id = post(
        [state, drop_guard, fn_holder]() {
            {
                std::lock_guard lk(state->mutex);
                if (state->phase != SyncState::Phase::Pending) return;
                state->phase = SyncState::Phase::Running;
            }
            std::string err;
            bool ok = false;
            try {
                ok = (*fn_holder)(&err);
            } catch (const std::exception& ex) {
                ok = false;
                err = ex.what();
            } catch (...) {
                ok = false;
                err = "Unknown exception on main thread";
            }
            {
                std::lock_guard lk(state->mutex);
                state->ok = ok;
                state->error = std::move(err);
                state->phase = SyncState::Phase::Done;
            }
            state->cv.notify_all();
        },
        owner_mod_id);

    // Release our local drop_guard ref so only the queued task owns it; if the task is
    // removed by cancel()/clear() before running, DropWakeGuard wakes our wait immediately.
    drop_guard.reset();

    if (task_id == 0) {
        if (out_error) *out_error = "Main-thread task queue is full";
        return false;
    }

    std::unique_lock lk(state->mutex);
    const auto finished = [&]() {
        return state->phase == SyncState::Phase::Done || state->phase == SyncState::Phase::Cancelled;
    };
    if (!state->cv.wait_for(lk, timeout, finished)) {
        if (state->phase == SyncState::Phase::Pending) {
            state->phase = SyncState::Phase::Cancelled;
            lk.unlock();
            (void)cancel(task_id);
            if (out_error) *out_error = "Timed out waiting for main/GL thread";
            return false;
        }
        state->cv.wait(lk, finished);
    }
    if (!state->ok && out_error) {
        *out_error = state->error;
    }
    return state->ok;
}

bool MainThreadDispatcher::cancel(uint64_t task_id) {
    if (task_id == 0) return false;
    PendingTask dropped;
    bool removed = false;
    {
        std::lock_guard lock(mutex_);
        const auto it = std::find_if(queue_.begin(), queue_.end(),
                                     [task_id](const PendingTask& t) { return t.id == task_id; });
        if (it != queue_.end()) {
            dropped = std::move(*it);
            queue_.erase(it);
            ++cancelled_total_;
            removed = true;
        }
    }
    return removed;
}

size_t MainThreadDispatcher::cancel_for_owner(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return 0;
    std::vector<PendingTask> dropped;
    {
        std::lock_guard lock(mutex_);
        for (auto it = queue_.begin(); it != queue_.end();) {
            if (it->owner_mod_id == owner_mod_id) {
                dropped.push_back(std::move(*it));
                it = queue_.erase(it);
            } else {
                ++it;
            }
        }
        cancelled_total_ += dropped.size();
    }
    return dropped.size();
}

size_t MainThreadDispatcher::drain(size_t max_tasks) {
    bind_current_thread_as_main();
    std::vector<PendingTask> batch;
    {
        std::lock_guard lock(mutex_);
        if (queue_.empty()) return 0;
        const size_t count = (max_tasks == 0) ? queue_.size() : std::min(max_tasks, queue_.size());
        batch.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            batch.push_back(std::move(queue_.front()));
            queue_.pop_front();
        }
    }

    uint64_t caught = 0;
    for (auto& task : batch) {
        if (!task.fn) continue;
        try {
            task.fn();
        } catch (const std::exception& ex) {
            ++caught;
            if (logger_) {
                logger_->log(ARK_LOG_ERROR, "MainThread",
                             "Unhandled exception in queued task #" + std::to_string(task.id) +
                                 " (owner='" + task.owner_mod_id + "'): " + ex.what());
            }
        } catch (...) {
            ++caught;
            if (logger_) {
                logger_->log(ARK_LOG_ERROR, "MainThread",
                             "Unknown exception in queued task #" + std::to_string(task.id) +
                                 " (owner='" + task.owner_mod_id + "')");
            }
        }
    }

    {
        std::lock_guard lock(mutex_);
        executed_total_ += batch.size();
        exceptions_caught_ += caught;
    }
    return batch.size();
}

void MainThreadDispatcher::clear() {
    std::deque<PendingTask> dropped;
    {
        std::lock_guard lock(mutex_);
        cancelled_total_ += queue_.size();
        dropped.swap(queue_);
    }
}

size_t MainThreadDispatcher::pending_count() const {
    std::lock_guard lock(mutex_);
    return queue_.size();
}

MainThreadTaskStats MainThreadDispatcher::stats() const {
    std::lock_guard lock(mutex_);
    return MainThreadTaskStats{
        queue_.size(),
        posted_total_,
        executed_total_,
        cancelled_total_,
        dropped_total_,
        exceptions_caught_,
    };
}

} // namespace ark::runtime
