#include "host/main_thread_dispatcher.hpp"

#include <algorithm>
#include <map>
#include <vector>

namespace ark::runtime {

using Clock = std::chrono::steady_clock;
using Phase = RequestPhase;
using Receipt = std::shared_ptr<const RequestReceipt>;

namespace {

uint64_t allocate_request_id() {
    static std::atomic<uint64_t> next{1};
    auto id = next.load(std::memory_order_relaxed);
    while (id && !next.compare_exchange_weak(id, id + 1, std::memory_order_relaxed)) {}
    return id;
}

bool final_phase(Phase phase) { return phase >= Phase::Succeeded; }

} // namespace

struct RequestRecord {
    std::weak_ptr<RequestBook> book;
    uint64_t id = 0;
    std::string domain;
    std::string mod;
    core::OwnerToken owner;
    std::shared_ptr<std::atomic<ModGenerationId>> epoch;
    ModGenerationId generation = 0;
    ModGenerationId captured_epoch = 0;
    Clock::time_point deadline;
    std::atomic<Phase> phase{Phase::Preparing};
    std::shared_ptr<std::atomic<bool>> cancel_before_commit;

    // Accessed under RequestBook::mutex. The payload belongs to the domain.
    MainThreadDispatcher::CompletionSlot slot;
    uint64_t task = 0;
    uint64_t progress_task = 0;
    std::function<void()> progress;
    uint64_t next_listener = 1;
    std::map<uint64_t, AsyncRequest::Listener> listeners;
    std::atomic<bool> released{false};
    Receipt candidate;
    Receipt outcome;
    Clock::time_point expires;
    bool budget_request_reserved = false;

    ~RequestRecord() { release_request_budget(); }

    void release_request_budget() noexcept {
        if (budget_request_reserved) {
            budget_request_reserved = false;
            if (owner) {
                if (auto* ledger = owner->budget_if_allocated()) {
                    ledger->release(core::BudgetBucket::AsyncRequests, 1);
                }
            }
        }
    }

    bool valid() const noexcept {
        return (!owner || owner->active()) && (!epoch || epoch->load() == captured_epoch);
    }

    Receipt make(Phase value, std::string error, std::any result = {}, bool retryable = false) const {
        return std::make_shared<RequestReceipt>(RequestReceipt{
            id, generation, value, std::move(error), std::move(result), retryable});
    }

    // Sole terminal write. A deadline is an observation limit, never evidence
    // that an external write, dialog or game transition was undone.
    void settle(Receipt value) {
        if (cancel_before_commit && phase == Phase::Preparing &&
            (value->phase == Phase::Cancelled || value->phase == Phase::TimedOut)) {
            cancel_before_commit->store(true, std::memory_order_release);
        }
        expires = Clock::now() + MainThreadDispatcher::kReceiptRetention;
        outcome = std::move(value);
        phase.store(outcome->phase);
        slot = {};
        release_request_budget();
    }

    // The caller keeps any discarded payload until after releasing the lock.
    Receipt adjudicate() {
        if (!candidate) return {};
        auto result = std::move(candidate);
        const bool before = phase == Phase::Preparing;
        if (before && !valid()) {
            settle(make(Phase::Cancelled, "retired"));
        } else if (Clock::now() >= deadline) {
            settle(make(before ? Phase::TimedOut : Phase::Unconfirmed, "timeout", {}, before));
        } else {
            settle(std::move(result));
        }
        return result;
    }
};

// Lock order is book -> task queue. Queued closures own only weak references.
// Draining, listener destruction and resource revocation never enter the book
// with the task queue locked.
struct RequestBook {
    explicit RequestBook(MainThreadDispatcher* target) : dispatcher(target) {}
    std::mutex mutex;
    MainThreadDispatcher* dispatcher;
    bool detached = false;
    std::unordered_map<uint64_t, std::shared_ptr<RequestRecord>> entries;
    core::ResourceDomain ownership;

    bool schedule(const std::shared_ptr<RequestRecord>& r) {
        if (r->task) return true;
        if (!dispatcher) return false;
        if (!r->slot) r->slot = dispatcher->reserve_completion();
        if (!r->slot) return false;
        r->slot.managed_ = true;
        const bool host = r->phase != Phase::Preparing && !final_phase(r->phase);
        core::OwnerScope scope(host ? nullptr : r->owner);
        r->task = dispatcher->post_completion(std::move(r->slot), [weak = std::weak_ptr(r)] {
            if (auto record = weak.lock()) deliver(record);
        }, host ? std::string_view{} : std::string_view(r->mod));
        return r->task != 0;
    }

    static void deliver(const std::shared_ptr<RequestRecord>& r) {
        auto book = r->book.lock();
        if (!book) return;
        Receipt receipt, discarded;
        uint64_t end;
        {
            std::lock_guard guard(book->mutex);
            r->task = 0;
            if (!book->dispatcher || !book->dispatcher->accepting()) return;
            discarded = r->adjudicate();
            receipt = r->outcome;
            if (r->released) {
                r->outcome.reset();
                book->entries.erase(r->id);
                return;
            }
            if (!receipt || !r->valid()) return;
            end = r->next_listener;
        }
        // Keep undelivered listeners addressable for unsubscribe during a
        // sibling callback. A newly added listener belongs to the next drain.
        std::exception_ptr failure;
        for (;;) {
            AsyncRequest::Listener fn;
            {
                std::lock_guard guard(book->mutex);
                auto it = r->listeners.begin();
                if (it == r->listeners.end() || it->first >= end || r->released || !r->valid() ||
                    !book->dispatcher || !book->dispatcher->accepting()) break;
                fn = std::move(it->second);
                r->listeners.erase(it);
            }
            core::OwnerScope scope(r->owner);
            if (!scope.entered()) break;
            try { fn(*receipt); }
            catch (...) { if (!failure) failure = std::current_exception(); }
        }
        if (failure) std::rethrow_exception(failure);
    }

    void stop_task(uint64_t& task) const {
        if (task && dispatcher) {
            core::OwnerScope host({});
            dispatcher->cancel_task(task, true);
        }
        task = 0;
    }
};

MainThreadDispatcher::MainThreadDispatcher(size_t max_queue_size, core::ILogger* logger)
    : requests_(std::make_shared<RequestBook>(this)),
      max_queue_size_(max_queue_size == 0 ? 1 : max_queue_size),
      logger_(logger),
      reserved_completions_(std::make_shared<std::atomic<size_t>>(0)) {}

MainThreadDispatcher::~MainThreadDispatcher() {
    stop_accepting();
    {
        std::lock_guard lock(requests_->mutex);
        requests_->dispatcher = nullptr;
    }
    clear();
}

void MainThreadDispatcher::stop_accepting() {
    Activity closing(this);
    std::vector<AsyncRequest> retiring;
    std::vector<Receipt> dropped;
    {
        // Serializes shutdown with the commit point. A submitted worker may
        // still report evidence, but no further action may cross commit().
        std::unique_lock lock(requests_->mutex);
        admission_->open.store(false);
        // A platform shutdown only closes admission. Destructors of queued
        // script references must run when shutdown resumes on Main/GL.
        if (!is_event_thread()) return;
        if (requests_->detached) {
            // A retained native provider can keep shutdown pending indefinitely.
            // Continue adjudicating deadlines without dispatching callbacks.
            lock.unlock();
            sweep_requests(false);
            return;
        }
        requests_->detached = true;
        for (const auto& [_, r] : requests_->entries) {
            if (r->phase != Phase::Preparing && r->candidate) dropped.push_back(r->adjudicate());
            retiring.push_back(AsyncRequest(r));
        }
    }
    TaskList pending;
    {
        std::lock_guard lock(mutex_);
        cancel_owner_locked({}, pending);
    }
    for (const auto& request : retiring) request.retire();
}

AsyncRequest MainThreadDispatcher::accept_request(std::string_view mod, std::string_view domain,
                                                  std::chrono::milliseconds timeout,
                                                  std::shared_ptr<std::atomic<bool>> cancel_before_commit) {
    auto owner = core::current_owner();
    if (mod.empty() && owner) mod = owner->mod_id;
    if (domain.empty() || (owner && (!owner->active() || owner->mod_id != mod))) return {};
    auto r = std::make_shared<RequestRecord>();
    r->book = requests_;
    r->mod = mod;
    r->owner = owner;
    r->cancel_before_commit = std::move(cancel_before_commit);
    r->domain = domain;
    r->slot = reserve_completion();
    if (!r->slot) return {};
    r->deadline = Clock::now() + std::clamp(timeout, std::chrono::milliseconds::zero(),
                                            std::chrono::milliseconds(std::chrono::hours(24)));
    Receipt evicted;
    std::function<void()> progress;
    std::shared_ptr<RequestRecord> expired;
    std::lock_guard lock(requests_->mutex);
    if (!requests_->dispatcher || !accepting()) return {};
    if (!mod.empty()) {
        std::lock_guard tasks(mutex_);
        auto& current = mod_generations_[r->mod];
        if (!current) current = std::make_shared<std::atomic<ModGenerationId>>(kImplicitGeneration);
        r->epoch = current;
        r->captured_epoch = current->load();
        if (!r->captured_epoch) return {};
        if (r->captured_epoch == kImplicitGeneration) r->generation = owner ? owner->generation : 0;
        else {
            r->generation = r->captured_epoch;
            if (owner && r->generation != owner->generation) return {};
        }
    }
    auto& entries = requests_->entries;
    auto oldest = entries.end();
    size_t active = 0;
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        const auto& other = *it->second;
        if (final_phase(other.phase) && !other.task && other.listeners.empty()) {
            if (oldest == entries.end() || other.expires < oldest->second->expires) oldest = it;
        } else if (owner ? other.owner && other.owner->instance_id == owner->instance_id
                         : !other.owner && other.mod == mod) ++active;
    }
    if ((owner || !mod.empty()) && active >= kRequestsPerInstance) return {};
    if (owner) {
        if (owner->budget().try_reserve(core::BudgetBucket::AsyncRequests, 1) != core::BudgetRejectCode::Ok) {
            return {};
        }
        r->budget_request_reserved = true;
    }
    if (entries.size() >= kMaxRequestRecords) {
        if (oldest == entries.end()) return {};
        expired = std::move(oldest->second);
        entries.erase(oldest);
        expired->released = true;
        requests_->stop_task(expired->progress_task);
        progress.swap(expired->progress);
        evicted = std::move(expired->outcome);
    }
    if (owner && !requests_->ownership.track(mod, [this](std::string_view name) {
            retire_requests({}, name);
        }, 1110, core::ResourceThread::Any)) return {};
    r->id = allocate_request_id();
    if (!r->id) return {};
    entries.emplace(r->id, r);
    return AsyncRequest(std::move(r));
}

AsyncRequest MainThreadDispatcher::find_request(uint64_t id, std::string_view domain) const {
    std::lock_guard lock(requests_->mutex);
    if (!accepting()) return {};
    auto it = requests_->entries.find(id);
    if (it == requests_->entries.end()) return {};
    const auto& r = it->second;
    if ((!domain.empty() && r->domain != domain) || !core::same_owner(r->owner) || !r->valid() || r->released ||
        (r->outcome && r->expires <= Clock::now() && !r->task)) return {};
    return AsyncRequest(r);
}

size_t MainThreadDispatcher::retire_requests(std::string_view domain, std::string_view mod) {
    std::vector<AsyncRequest> closing;
    {
        std::lock_guard lock(requests_->mutex);
        for (auto& [_, r] : requests_->entries) {
            if ((!domain.empty() && r->domain != domain) ||
                (!mod.empty() && r->mod != mod) ||
                (core::current_owner() && r->owner != core::current_owner())) continue;
            closing.push_back(AsyncRequest(r));
        }
    }
    for (auto& r : closing) r.retire();
    return closing.size();
}

void MainThreadDispatcher::sweep_requests(bool shutdown) {
    const auto now = Clock::now();
    std::vector<AsyncRequest> retired;
    std::vector<Receipt> dropped;
    {
        std::lock_guard lock(requests_->mutex);
        for (auto& [_, r] : requests_->entries) {
            const bool stale = !r->valid();
            if (!final_phase(r->phase) &&
                (shutdown || now >= r->deadline || (stale && r->phase == Phase::Preparing))) {
                const bool expired = !shutdown && !stale;
                auto phase = r->phase != Phase::Preparing ? Phase::Unconfirmed :
                             expired ? Phase::TimedOut : Phase::Cancelled;
                if (r->candidate) dropped.push_back(std::move(r->candidate));
                if (!shutdown && !stale && !r->listeners.empty()) requests_->schedule(r);
                r->settle(r->make(phase, expired ? "timeout" : "retired", {}, phase == Phase::TimedOut));
            }
            if (shutdown || (stale && !r->released) || (r->outcome && (r->released || (!r->task && r->expires <= now)))) {
                retired.push_back(AsyncRequest(r));
            }
        }
    }
    for (auto& r : retired) r.release();
}

AsyncRequestDiagnostics MainThreadDispatcher::request_diagnostics(size_t max_entries) const {
    AsyncRequestDiagnostics out{};
    if (!requests_) return out;
    const auto now = Clock::now();
    std::vector<AsyncRequestSummary> all;
    {
        std::lock_guard lock(requests_->mutex);
        all.reserve(requests_->entries.size());
        for (const auto& [_, r] : requests_->entries) {
            if (!r || r->released) continue;
            const auto phase = r->phase.load();
            if (r->outcome && !r->task && r->expires <= now) continue;
            if (final_phase(phase)) ++out.terminal_retained_count;
            else ++out.active_count;
            switch (phase) {
                case Phase::Preparing: ++out.preparing; break;
                case Phase::Committed: ++out.committed; break;
                case Phase::AwaitingConfirmation: ++out.awaiting_confirmation; break;
                case Phase::Succeeded: ++out.succeeded; break;
                case Phase::Failed: ++out.failed; break;
                case Phase::Cancelled: ++out.cancelled; break;
                case Phase::TimedOut: ++out.timed_out; break;
                case Phase::Unconfirmed: ++out.unconfirmed; break;
            }
            AsyncRequestSummary item{};
            item.id = r->id;
            item.domain = r->domain.substr(0, 48);
            item.mod_id = r->mod;
            item.phase = phase;
            if (r->outcome) {
                item.retryable = r->outcome->retryable;
                item.error = r->outcome->error.substr(0, 64);
            }
            all.push_back(std::move(item));
        }
    }
    std::sort(all.begin(), all.end(), [](const AsyncRequestSummary& a, const AsyncRequestSummary& b) {
        return a.id > b.id;
    });
    if (all.size() > max_entries) {
        out.truncated = true;
        all.resize(max_entries);
    }
    out.entries = std::move(all);
    return out;
}

uint64_t AsyncRequest::id() const noexcept { return record_ ? record_->id : 0; }
core::OwnerToken AsyncRequest::owner() const noexcept { return record_ ? record_->owner : nullptr; }
RequestPhase AsyncRequest::phase() const noexcept { return record_ ? record_->phase.load() : Phase::Cancelled; }
bool AsyncRequest::terminal() const noexcept { return final_phase(phase()); }
bool AsyncRequest::live() const noexcept {
    return !terminal() && record_->valid() && Clock::now() < record_->deadline;
}

bool AsyncRequest::commit() const {
    auto book = record_ ? record_->book.lock() : nullptr;
    if (!book) return false;
    std::lock_guard lock(book->mutex);
    if (!book->dispatcher || !book->dispatcher->accepting() || !live() ||
        phase() != Phase::Preparing || record_->candidate) return false;
    record_->phase = Phase::Committed;
    return true;
}

bool AsyncRequest::await_confirmation() const {
    auto book = record_ ? record_->book.lock() : nullptr;
    if (!book) return false;
    std::lock_guard lock(book->mutex);
    if (phase() != Phase::Committed || record_->candidate) return false;
    record_->phase = Phase::AwaitingConfirmation;
    return true;
}

bool AsyncRequest::finish(Phase phase, std::string error, std::any result, bool retryable) const {
    return resolve(false, phase, std::move(error), std::move(result), retryable);
}

bool AsyncRequest::complete(Phase phase, std::string error, std::any result, bool retryable) const {
    return resolve(true, phase, std::move(error), std::move(result), retryable);
}

bool AsyncRequest::resolve(bool defer, Phase value, std::string error, std::any result, bool retryable) const {
    auto book = record_ ? record_->book.lock() : nullptr;
    if (!book || !final_phase(value)) return false;
    auto& r = *record_;
    auto receipt = r.make(value, std::move(error), std::move(result), retryable);
    Receipt discarded;
    std::lock_guard lock(book->mutex);
    if (!book->dispatcher || terminal() || r.candidate ||
        (phase() == Phase::Preparing && !r.valid()) ||
        (phase() != Phase::Preparing && (value == Phase::Cancelled || value == Phase::TimedOut))) return false;
    const bool expired = Clock::now() >= r.deadline;
    if (expired) {
        const auto limit = phase() == Phase::Preparing ? Phase::TimedOut : Phase::Unconfirmed;
        discarded = std::exchange(receipt, r.make(limit, "timeout", {}, limit == Phase::TimedOut));
    }
    // After shutdown no future frame is guaranteed. Commit already won
    // admission, so adjudicate this evidence without reviving observers.
    const bool stopping = !book->dispatcher->accepting();
    if (stopping && phase() == Phase::Preparing) return false;
    if (!stopping && (defer || !r.listeners.empty()) && !book->schedule(record_)) return false;
    if (defer && !stopping) r.candidate = std::move(receipt);
    else {
        r.settle(std::move(receipt));
        if (r.released) {
            receipt = std::move(r.outcome);
            book->entries.erase(r.id);
        }
    }
    return defer || !expired;
}

RequestCancel AsyncRequest::cancel() const {
    auto book = record_ ? record_->book.lock() : nullptr;
    if (!book) return RequestCancel::Denied;
    Receipt dropped;
    std::lock_guard lock(book->mutex);
    auto& r = *record_;
    if (terminal()) return RequestCancel::Finished;
    if (phase() != Phase::Preparing) return RequestCancel::TooLate;
    dropped = std::move(r.candidate);
    if (r.listeners.empty() || !r.valid()) book->stop_task(r.task);
    else book->schedule(record_);
    r.settle(r.make(Phase::Cancelled, "cancelled"));
    if (r.released) book->entries.erase(r.id);
    return RequestCancel::Cancelled;
}

Receipt AsyncRequest::receipt() const {
    auto book = record_ ? record_->book.lock() : nullptr;
    if (!book) return {};
    std::lock_guard lock(book->mutex);
    return record_->released || (record_->outcome && !record_->task && record_->expires <= Clock::now())
        ? nullptr : record_->outcome;
}

uint64_t AsyncRequest::subscribe(Listener fn) const {
    auto book = record_ ? record_->book.lock() : nullptr;
    if (!fn || !book) return 0;
    std::lock_guard lock(book->mutex);
    auto& r = *record_;
    if (!book->dispatcher || !book->dispatcher->accepting() ||
        !r.valid() || r.released || r.listeners.size() >= 32 ||
        (terminal() && (r.expires <= Clock::now() || !book->schedule(record_)))) return 0;
    const auto id = r.next_listener++;
    r.listeners.emplace(id, std::move(fn));
    return id;
}

bool AsyncRequest::unsubscribe(uint64_t subscription) const {
    auto book = record_ ? record_->book.lock() : nullptr;
    if (!book) return false;
    Listener fn;
    std::lock_guard lock(book->mutex);
    auto& listeners = record_->listeners;
    auto it = listeners.find(subscription);
    if (it == listeners.end()) return false;
    fn = std::move(it->second);
    listeners.erase(it);
    if (listeners.empty() && terminal()) book->stop_task(record_->task);
    return true;
}

bool AsyncRequest::progress(std::function<void()> fn) const {
    auto book = record_ ? record_->book.lock() : nullptr;
    if (!book || !fn) return false;
    std::lock_guard lock(book->mutex);
    auto& r = *record_;
    if (!book->dispatcher || !book->dispatcher->accepting() || r.released || !live() || r.candidate) return false;
    if (!r.progress_task) {
        core::OwnerScope scope(r.owner);
        r.progress_task = book->dispatcher->post([weak = std::weak_ptr(record_)] {
            auto record = weak.lock();
            if (!record) return;
            auto registry = record->book.lock();
            if (!registry) return;
            std::function<void()> callback;
            {
                std::lock_guard guard(registry->mutex);
                record->progress_task = 0;
                callback = std::move(record->progress);
                if (!registry->dispatcher || !registry->dispatcher->accepting() || record->released ||
                    !record->valid() || Clock::now() >= record->deadline || final_phase(record->phase)) return;
            }
            if (callback) callback();
        }, r.mod);
        if (!r.progress_task) return false;
    }
    r.progress.swap(fn);
    return true;
}

bool AsyncRequest::released() const {
    return !record_ || record_->released.load();
}

bool AsyncRequest::detach(bool retiring) const {
    auto book = record_ ? record_->book.lock() : nullptr;
    if (!book) return false;
    decltype(record_->listeners) listeners;
    std::function<void()> progress;
    Receipt receipt, discarded;
    std::lock_guard lock(book->mutex);
    auto& r = *record_;
    if (retiring && r.phase == Phase::Preparing) {
        discarded = std::move(r.candidate);
        r.settle(r.make(Phase::Cancelled, "retired"));
    }
    const bool changed = !r.released.exchange(true);
    listeners.swap(r.listeners);
    progress.swap(r.progress);
    book->stop_task(r.progress_task);
    if (terminal()) {
        book->stop_task(r.task);
        receipt = std::move(r.outcome);
        book->entries.erase(r.id);
    }
    return changed;
}

} // namespace ark::runtime
