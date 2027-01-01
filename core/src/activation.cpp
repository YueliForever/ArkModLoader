#include "ark/core/activation.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace ark::core {
namespace {
thread_local OwnerToken executing;
thread_local NativeLuaScope* native_call = nullptr;

uint64_t unique_id() {
    static std::atomic<uint64_t> next{1};
    auto value = next.load(std::memory_order_relaxed);
    for (;;) {
        if (value == std::numeric_limits<uint64_t>::max()) throw std::overflow_error("Activation ID exhausted");
        if (next.compare_exchange_weak(value, value + 1, std::memory_order_relaxed)) return value;
    }
}
} // namespace

const OwnerToken& current_owner() noexcept { return executing; }

NativeLuaScope::NativeLuaScope(OwnerToken executor) noexcept
    : previous_(std::exchange(native_call, this)), executor_(std::move(executor)),
      entered_(!executor_ || executor_->enter()) {}

NativeLuaScope::~NativeLuaScope() {
    if (entered_ && executor_) executor_->leave();
    native_call = previous_;
}

const OwnerToken& native_lua_executor() noexcept {
    static const OwnerToken empty;
    return native_call ? native_call->executor_ : empty;
}

OwnerToken native_resource_owner(std::string_view mod_id) noexcept {
    const auto& executor = native_lua_executor();
    if (executing && executing->backend == Backend::Lua && executing->active() &&
        executor && executor->backend == Backend::Native) {
        // Revocation during a nested call must not fall back to the Lua grant.
        if (!executor->active() || executor->mod_id == mod_id) return executor;
    }
    return executing;
}

OwnerScope::OwnerScope(OwnerToken owner) noexcept
    : previous_(std::exchange(executing, std::move(owner))),
      previous_native_(std::exchange(native_call, nullptr)),
      entered_(!executing || executing->enter()) {}

OwnerScope::~OwnerScope() {
    if (entered_ && executing) executing->leave();
    native_call = previous_native_;
    executing = std::move(previous_);
}

OwnerToken issue_owner(const ModManifest& m, Backend backend, uint64_t generation,
                       const OwnerToken& package, Authority authority) {
    if (m.id.empty()) return {};
    if (package) {
        if (package->backend != Backend::Package || backend == Backend::Package ||
            !package->active() || package->mod_id != m.id || package->version != m.version ||
            (generation && package->generation != generation) ||
            (m.capabilities & ~package->capabilities.load()) != 0) return {};
        if ((backend == Backend::Lua && m.lua_memory_limit_mib > package->lua_budget_) ||
            (backend == Backend::Wasm && m.wasm_memory_limit_mib > package->wasm_budget_) ||
            (m.allows_experimental_apis() && !package->experimental_apis)) return {};
        for (const auto& id : m.effective_capability_ids()) {
            if (std::ranges::find(package->capability_ids, id) == package->capability_ids.end()) return {};
        }
        authority = backend == Backend::Lua ? package->authority : Authority::User;
        generation = package->generation;
    }
    const auto instance = package ? package->instance_id : unique_id();
    return OwnerToken(new ActivationOwner(m, backend, generation ? generation : instance, instance, unique_id(), authority, package));
}

ActivationOwner::ActivationOwner(const ModManifest& m, Backend kind, uint64_t epoch,
                                 uint64_t instance, uint64_t owner, Authority role, OwnerToken package)
    : mod_id(m.id), version(m.version), instance_id(instance), owner_id(owner),
      generation(epoch), backend(kind), authority(role),
      resource_key(m.id + "\x1f" + std::to_string(owner)),
      capabilities(m.capabilities), capability_ids(m.effective_capability_ids()),
      memory_limit_mib(kind == Backend::Lua ? m.lua_memory_limit_mib :
                       kind == Backend::Wasm ? m.wasm_memory_limit_mib : 0),
      experimental_apis(m.allows_experimental_apis()),
      chart_presenter(role == Authority::FirstParty && kind == Backend::Native &&
                      m.extension_group == "presentation"),
      package_(std::move(package)), lua_budget_(m.lua_memory_limit_mib), wasm_budget_(m.wasm_memory_limit_mib) {}

std::shared_ptr<ResourceBudgetLedger> ActivationOwner::budget_shared() const {
    if (package_) return package_->budget_shared();
    std::lock_guard lock(mutex_);
    if (!budget_ledger_) {
        budget_ledger_ = std::make_shared<ResourceBudgetLedger>(authority == Authority::Manager);
        if (lua_budget_ > 0) {
            budget_ledger_->set_limit(BudgetBucket::LuaVmBytes, static_cast<uint64_t>(lua_budget_) * 1024ull * 1024ull);
        }
        if (wasm_budget_ > 0) {
            budget_ledger_->set_limit(BudgetBucket::WasmVmBytes, static_cast<uint64_t>(wasm_budget_) * 1024ull * 1024ull);
        }
        budget_fast_.store(budget_ledger_.get(), std::memory_order_release);
    }
    return budget_ledger_;
}

ResourceBudgetLedger& ActivationOwner::budget() const {
    if (package_) return package_->budget();
    if (auto* fast = budget_fast_.load(std::memory_order_acquire)) return *fast;
    return *budget_shared();
}

ResourceBudgetLedger* ActivationOwner::budget_if_allocated() const noexcept {
    if (package_) return package_->budget_if_allocated();
    return budget_fast_.load(std::memory_order_acquire);
}

bool ActivationOwner::should_run_frame_callback() const noexcept {
    if (auto* ledger = budget_if_allocated()) {
        return ledger->should_run_frame_callback();
    }
    return true;
}

ExecutionPosture ActivationOwner::execution_posture() const noexcept {
    if (auto* ledger = budget_if_allocated()) {
        return ledger->posture();
    }
    return ExecutionPosture::Active;
}

InstanceBudgetSnapshot ActivationOwner::budget_snapshot() const {
    return budget().snapshot(mod_id, instance_id);
}

bool ActivationOwner::track(const void* domain, int order, ResourceThread thread,
                            std::function<void()> cleanup) noexcept {
    if (!domain || !cleanup) return false;
    try {
        std::lock_guard lock(mutex_);
        if (!active()) return false;
        for (const auto& entry : registrations_) {
            if (entry.domain == domain && entry.order == order) return entry.thread == thread;
        }
        auto pos = std::upper_bound(registrations_.begin(), registrations_.end(), order,
            [](int key, const Registration& entry) { return key < entry.order; });
        registrations_.insert(pos, Registration{domain, order, thread, std::move(cleanup)});
        return true;
    } catch (...) {
        return false;
    }
}

size_t ActivationOwner::resource_count() const {
    std::lock_guard lock(mutex_);
    return registrations_.size();
}

size_t ActivationOwner::resource_count(ResourceThread thread) const {
    std::lock_guard lock(mutex_);
    return static_cast<size_t>(std::count_if(registrations_.begin(), registrations_.end(),
        [thread](const Registration& entry) { return entry.thread == thread; }));
}

bool ActivationOwner::enter() noexcept {
    auto n = calls_.load(std::memory_order_relaxed);
    while (n < closed - 1) {
        if (calls_.compare_exchange_weak(n, n + 1, std::memory_order_acquire)) {
            if (!package_ || package_->active()) return true;
            leave();
            return false;
        }
    }
    return false;
}

void ActivationOwner::invalidate() noexcept {
    calls_.fetch_or(closed, std::memory_order_acq_rel);
    capabilities.store(0, std::memory_order_release);
}

void ActivationOwner::disconnect() noexcept { cleanup(true); }
void ActivationOwner::revoke() noexcept { cleanup(false); }

void ActivationOwner::cleanup(bool sources_only) noexcept {
    invalidate();
    // Requests (1110), queues (1100) and event subscriptions (1000) can
    // disconnect immediately. Keep VM references, leases and buffers until drain.
    OwnerScope scope(shared_from_this());
    {
        std::unique_lock lock(mutex_);
        if (cleaning_) {
            if (cleaning_thread_ == std::this_thread::get_id()) {
                // Upgrade same-thread reentrant revoke() during disconnect() only once
                // all active call scopes have drained; while a callback is still in flight
                // (!drained()), order < 1000 resources must stay alive until Releasing.
                if (!sources_only && drained()) revoke_requested_ = true;
                return;
            }
            if (sources_only) return;
            // Cross-thread revoke() waits for the active cleanup pass to finish and then
            // executes any remaining order < 1000 cleanups on the caller's own thread.
            cleanup_cv_.wait(lock, [this] { return !cleaning_; });
        }
        cleaning_ = true;
        cleaning_thread_ = std::this_thread::get_id();
        if (!sources_only) revoke_requested_ = true;
    }
    for (;;) {
        std::function<void()> action;
        {
            std::lock_guard lock(mutex_);
            const bool full_revoke = !sources_only || (revoke_requested_ && drained());
            if (registrations_.empty() || (!full_revoke && registrations_.back().order < 1000)) {
                cleaning_ = false;
                revoke_requested_ = false;
                cleaning_thread_ = {};
                cleanup_cv_.notify_all();
                break;
            }
            action = std::move(registrations_.back().cleanup);
            registrations_.pop_back();
        }
        try {
            action();
        } catch (...) {
            ++failures_;
        }
    }
}

} // namespace ark::core
