#include "host/main_thread_dispatcher.hpp"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <iterator>
#include <memory>

namespace ark::runtime {

MainThreadDispatcher::CompletionSlot& MainThreadDispatcher::CompletionSlot::operator=(
    CompletionSlot&& other) noexcept {
    if (this != &other) {
        if (counter_) counter_->fetch_sub(1, std::memory_order_relaxed);
        managed_ = other.managed_;
        counter_ = std::move(other.counter_);
    }
    return *this;
}

MainThreadDispatcher::CompletionSlot::~CompletionSlot() {
    if (counter_) counter_->fetch_sub(1, std::memory_order_relaxed);
}

MainThreadDispatcher::CompletionSlot MainThreadDispatcher::reserve_completion() {
    if (!accepting()) return {};
    auto current = reserved_completions_->load(std::memory_order_relaxed);
    while (current < kMaxReservedCompletions) {
        if (reserved_completions_->compare_exchange_weak(current, current + 1,
                                                        std::memory_order_relaxed)) {
            return CompletionSlot(reserved_completions_);
        }
    }
    return {};
}

uint64_t MainThreadDispatcher::post(std::function<void()> fn, std::string_view owner_mod_id) {
    return post_task({}, std::move(fn), owner_mod_id);
}

uint64_t MainThreadDispatcher::post_completion(CompletionSlot slot, std::function<void()> fn,
                                                std::string_view owner_mod_id) {
    if (!slot) return 0;
    return post_task(std::move(slot), std::move(fn), owner_mod_id);
}

uint64_t MainThreadDispatcher::post_task(CompletionSlot slot, std::function<void()> fn,
                                        std::string_view owner_mod_id) {
    if (!fn) return 0;
    const auto& owner = core::current_owner();
    std::lock_guard lock(mutex_);
    if (!accepting()) return 0;
    if (owner) {
        if (!ownership_.track(owner->mod_id, [this](std::string_view) {
                TaskList dropped;
                std::lock_guard guard(mutex_);
                cancel_owner_locked({}, dropped, core::current_owner());
            }, 1100, core::ResourceThread::Any)) return 0;
        if (owner_mod_id.empty()) owner_mod_id = owner->mod_id;
    }
    std::shared_ptr<std::atomic<ModGenerationId>> generation;
    ModGenerationId generation_id = 0;
    if (!owner_mod_id.empty()) {
        // A service label does not change the activation epoch of the caller.
        const auto found = mod_generations_.find(owner ? owner->mod_id : std::string(owner_mod_id));
        if (found != mod_generations_.end()) {
            generation = found->second;
            generation_id = generation->load(std::memory_order_relaxed);
            if (!generation_id || (owner && generation_id != kImplicitGeneration && generation_id != owner->generation)) return 0;
        }
    }
    const bool full = queue_.size() >= max_queue_size_;
    if (full && !slot) {
        ++dropped_total_;
        if (owner) {
            (void)owner->budget().record_violation(core::BudgetRejectCode::QueueLimit, 1);
        }
        return 0;
    }
    bool budget_reserved = false;
    if (!slot && owner) {
        const auto cur_it = queued_by_instance_.find(owner->instance_id);
        const size_t cur_count = (cur_it != queued_by_instance_.end()) ? cur_it->second : 0;
        if (cur_count >= kTasksPerInstance) {
            ++dropped_total_;
            (void)owner->budget().record_violation(core::BudgetRejectCode::QueueLimit, 1);
            return 0;
        }
        if (owner->budget().try_reserve(core::BudgetBucket::MainQueueTasks, 1) != core::BudgetRejectCode::Ok) {
            ++dropped_total_;
            return 0;
        }
        ++queued_by_instance_[owner->instance_id];
        budget_reserved = true;
    }
    const uint64_t id = next_id_++;
    auto& target = full ? deferred_completions_ : queue_;
    target.emplace_back(id, owner_mod_id, std::move(fn), std::move(slot),
                        std::move(generation), generation_id, budget_reserved);
    ++posted_total_;
    return id;
}

ModGenerationId MainThreadDispatcher::begin_mod_generation(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return 0;
    TaskList dropped;
    std::lock_guard lock(mutex_);
    if (!accepting()) return 0;
    auto& generation = mod_generations_[std::string(owner_mod_id)];
    if (!generation) generation = std::make_shared<std::atomic<ModGenerationId>>(0);
    const auto epoch = next_generation_++;
    generation->store(epoch, std::memory_order_release);
    (void)cancel_owner_locked(owner_mod_id, dropped);
    return epoch;
}

size_t MainThreadDispatcher::end_mod_generation(std::string_view owner_mod_id, ModGenerationId expected) {
    if (owner_mod_id.empty()) return 0;
    TaskList dropped;
    std::lock_guard lock(mutex_);
    const std::string key(owner_mod_id);
    if (expected) {
        const auto found = mod_generations_.find(key);
        if (found == mod_generations_.end() || found->second->load() != expected) return 0;
    }
    auto& generation = mod_generations_[key];
    if (generation) generation->store(0, std::memory_order_release);
    else generation = std::make_shared<std::atomic<ModGenerationId>>(0);
    return cancel_owner_locked(owner_mod_id, dropped);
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
    Activity activity(this);
    if (!activity.accepting()) {
        if (out_error) *out_error = "Dispatcher is stopping";
        return false;
    }
    if (const auto& owner = core::current_owner()) {
        std::lock_guard lock(mutex_);
        const auto it = mod_generations_.find(owner->mod_id);
        if (!owner->active() || (it != mod_generations_.end() && it->second->load() != kImplicitGeneration &&
                                 it->second->load() != owner->generation)) {
            if (out_error) *out_error = "Activation expired";
            return false;
        }
    }
    if (!fn) {
        if (out_error) *out_error = "Main-thread task callback is empty";
        return false;
    }
    if (!has_main_thread()) {
        if (out_error) *out_error = "Main/GL thread has not been bound";
        return false;
    }
    if (is_main_thread()) {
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
        if (out_error) *out_error = "Main-thread task queue is full or the Mod is inactive";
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
    return cancel_task(task_id, false);
}

bool MainThreadDispatcher::cancel_task(uint64_t task_id, bool managed) {
    if (task_id == 0) return false;
    TaskList dropped;
    std::lock_guard lock(mutex_);
    for (auto* tasks : {&queue_, &ready_, &deferred_completions_}) {
        const auto it = std::find_if(tasks->begin(), tasks->end(),
                                     [task_id](const PendingTask& t) { return t.id == task_id; });
        if (it != tasks->end()) {
            if (!managed && it->completion_slot.managed_) return false;
            if (core::current_owner() && it->owner != core::current_owner()) return false;
            if (it->budget_task_reserved && it->owner) {
                if (auto qit = queued_by_instance_.find(it->owner->instance_id); qit != queued_by_instance_.end()) {
                    if (qit->second > 1) --qit->second;
                    else queued_by_instance_.erase(qit);
                }
            }
            dropped.splice(dropped.end(), *tasks, it);
            ++cancelled_total_;
            refill_completions_locked();
            return true;
        }
    }
    if (current_task_ && current_task_->id == task_id) {
        if (!managed && current_task_->completion_slot.managed_) return false;
        if (core::current_owner() && current_task_->owner != core::current_owner()) return false;
        auto pending = TaskState::Pending;
        if (current_task_->state.compare_exchange_strong(pending, TaskState::Cancelled)) {
            ++cancelled_total_;
            return true;
        }
    }
    return false;
}

size_t MainThreadDispatcher::cancel_for_owner(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return 0;
    TaskList dropped;
    size_t count;
    {
        std::lock_guard lock(mutex_);
        count = cancel_owner_locked(owner_mod_id, dropped, core::current_owner());
    }
    retire_requests({}, owner_mod_id);
    return count;
}

size_t MainThreadDispatcher::cancel_owner_locked(std::string_view owner_mod_id, TaskList& dropped,
                                                  const core::OwnerToken& instance) {
    const auto matches = [&](const PendingTask& task) {
        if (instance && task.owner != instance) return false;
        if (owner_mod_id.empty()) return true;
        if (!instance && task.owner) return task.owner->mod_id == owner_mod_id;
        return task.owner_mod_id == owner_mod_id;
    };
    for (auto* tasks : {&queue_, &ready_, &deferred_completions_}) {
        for (auto it = tasks->begin(); it != tasks->end();) {
            const auto candidate = it++;
            if (matches(*candidate)) {
                if (candidate->budget_task_reserved && candidate->owner) {
                    if (auto qit = queued_by_instance_.find(candidate->owner->instance_id);
                        qit != queued_by_instance_.end()) {
                        if (qit->second > 1) --qit->second;
                        else queued_by_instance_.erase(qit);
                    }
                }
                dropped.splice(dropped.end(), *tasks, candidate);
            }
        }
    }
    size_t count = dropped.size();
    if (current_task_ && matches(*current_task_)) {
        auto pending = TaskState::Pending;
        if (current_task_->state.compare_exchange_strong(pending, TaskState::Cancelled)) ++count;
    }
    refill_completions_locked();
    cancelled_total_ += count;
    return count;
}

void MainThreadDispatcher::refill_completions_locked() {
    while (!deferred_completions_.empty() && queue_.size() < max_queue_size_) {
        queue_.splice(queue_.end(), deferred_completions_, deferred_completions_.begin());
    }
}

size_t MainThreadDispatcher::drain(size_t max_tasks) {
    Activity activity(this);
    if (!activity.accepting()) return 0;
    bind_current_thread_as_main();
    if (!is_main_thread()) return 0;
    {
        std::lock_guard lock(mutex_);
        if (draining_) return 0;
        draining_ = true;
    }
    sweep_requests();
    {
        std::lock_guard lock(mutex_);
        if (queue_.empty()) {
            draining_ = false;
            return 0;
        }
        const size_t count = (max_tasks == 0) ? queue_.size() : std::min(max_tasks, queue_.size());
        auto last = std::next(queue_.begin(), static_cast<TaskList::difference_type>(count));
        ready_.splice(ready_.end(), queue_, queue_.begin(), last);
        refill_completions_locked();
    }

    size_t executed = 0;
    uint64_t caught = 0;
    TaskList running;
    for (;;) {
        {
            std::lock_guard lock(mutex_);
            if (ready_.empty()) break;
            running.splice(running.end(), ready_, ready_.begin());
            current_task_ = &running.front();
            if (current_task_->budget_task_reserved && current_task_->owner) {
                if (auto qit = queued_by_instance_.find(current_task_->owner->instance_id);
                    qit != queued_by_instance_.end()) {
                    if (qit->second > 1) --qit->second;
                    else queued_by_instance_.erase(qit);
                }
            }
        }
        auto& task = running.front();
        task.release_budget();
        auto pending = TaskState::Pending;
        core::OwnerScope scope(task.owner);
        if (activity.accepting() && scope.entered() &&
            (!task.generation || task.generation->load(std::memory_order_acquire) == task.generation_id) &&
            task.state.compare_exchange_strong(pending, TaskState::Running)) {
            ++executed;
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
            if (task.state.exchange(TaskState::Cancelled) == TaskState::Pending) {
                ++cancelled_total_;
            }
            current_task_ = nullptr;
        }
        running.clear();
    }

    {
        std::lock_guard lock(mutex_);
        draining_ = false;
        executed_total_ += executed;
        exceptions_caught_ += caught;
    }
    return executed;
}

void MainThreadDispatcher::clear() {
    // Drop queued work first. Destructors reentering during the following
    // request sweep must never leave a new record without its queued task.
    TaskList dropped;
    {
        std::lock_guard lock(mutex_);
        dropped.splice(dropped.end(), queue_);
        dropped.splice(dropped.end(), ready_);
        dropped.splice(dropped.end(), deferred_completions_);
        queued_by_instance_.clear();
        cancelled_total_ += dropped.size();
        if (current_task_) {
            auto pending = TaskState::Pending;
            if (current_task_->state.compare_exchange_strong(pending, TaskState::Cancelled)) {
                ++cancelled_total_;
            }
        }
    }
    sweep_requests(true);
}

size_t MainThreadDispatcher::pending_count() const {
    std::lock_guard lock(mutex_);
    return queue_.size() + ready_.size() + deferred_completions_.size();
}

MainThreadTaskStats MainThreadDispatcher::stats() const {
    std::lock_guard lock(mutex_);
    return MainThreadTaskStats{
        queue_.size() + ready_.size() + deferred_completions_.size(),
        posted_total_,
        executed_total_,
        cancelled_total_,
        dropped_total_,
        exceptions_caught_,
    };
}

} // namespace ark::runtime
