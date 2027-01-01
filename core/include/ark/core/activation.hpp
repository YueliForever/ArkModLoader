#pragma once

#include "ark/core/manifest.hpp"
#include "ark/core/resource_budget.hpp"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ark::core {

enum class Authority : uint8_t { User, FirstParty, Manager };
enum class Backend : uint8_t { Package, Native, Lua, Wasm };
enum class ResourceThread : uint8_t { MainGl, PlatformUi, Any };

class ActivationOwner;
using OwnerToken = std::shared_ptr<ActivationOwner>;

// Only the host issues a new identity. IDs are diagnostic values, never credentials.
OwnerToken issue_owner(const ModManifest& manifest, Backend backend,
                       uint64_t generation = 0, const OwnerToken& package = {},
                       Authority authority = Authority::User);

// Transfers an already authenticated token across synchronous internal calls.
// Install around protected calls, never across an unprotected Lua longjmp.
const OwnerToken& current_owner() noexcept;

// A native Lua function may either register a resource for its Lua caller
// or operate its own extension services. Keep the two authorities distinct.
// Entering any nested owner scope hides the outer native executor.
class NativeLuaScope final {
public:
    explicit NativeLuaScope(OwnerToken executor) noexcept;
    ~NativeLuaScope();
    [[nodiscard]] bool entered() const noexcept { return entered_; }
    NativeLuaScope(const NativeLuaScope&) = delete;
    NativeLuaScope& operator=(const NativeLuaScope&) = delete;
private:
    friend const OwnerToken& native_lua_executor() noexcept;
    NativeLuaScope* previous_;
    OwnerToken executor_;
    bool entered_;
};

const OwnerToken& native_lua_executor() noexcept;
OwnerToken native_resource_owner(std::string_view mod_id) noexcept;

class OwnerScope final {
public:
    explicit OwnerScope(OwnerToken owner) noexcept;
    ~OwnerScope();
    [[nodiscard]] bool entered() const noexcept { return entered_; }
    OwnerScope(const OwnerScope&) = delete;
    OwnerScope& operator=(const OwnerScope&) = delete;
private:
    OwnerToken previous_;
    NativeLuaScope* previous_native_;
    bool entered_;
};

class ActivationOwner final : public std::enable_shared_from_this<ActivationOwner> {
public:
    const std::string mod_id;
    const SemVer version;
    const uint64_t instance_id;
    const uint64_t owner_id;
    const uint64_t generation;
    const Backend backend;
    const Authority authority;
    const std::string resource_key;
    std::atomic<uint32_t> capabilities;
    const std::vector<std::string> capability_ids;
    const uint32_t memory_limit_mib;
    const bool experimental_apis;
    // Issued only to a verified native presentation extension. A package
    // name or a Lua permission alone cannot grant this role.
    const bool chart_presenter;
    [[nodiscard]] bool presents_charts() const noexcept {
        return chart_presenter && permits(ARK_CAP_CUSTOM_CHART | ARK_CAP_HUD_OVERLAY);
    }

    bool active() const noexcept {
        return !(calls_.load(std::memory_order_acquire) & closed) &&
               (!package_ || package_->active());
    }
    bool permits(uint32_t mask) const noexcept {
        return active() && (capabilities.load(std::memory_order_acquire) & mask) == mask;
    }

    // One revoker per domain bucket, ordered by dependency, then LIFO.
    // Domain operations serialize insertion with cleanup under their own locks.
    bool track(const void* domain, int order, ResourceThread thread, std::function<void()> cleanup) noexcept;
    size_t resource_count() const;
    size_t resource_count(ResourceThread thread) const;
    void invalidate() noexcept;
    // Admission and the outstanding count share one atomic modification order.
    bool drained() const noexcept { return (calls_.load(std::memory_order_acquire) & ~closed) == 0; }
    void disconnect() noexcept;
    void revoke() noexcept;
    size_t cleanup_failures() const noexcept { return failures_.load(); }

    // Lazy per-instance tiered resource budget ledger (shared across package & child backends).
    [[nodiscard]] ResourceBudgetLedger& budget() const;
    [[nodiscard]] std::shared_ptr<ResourceBudgetLedger> budget_shared() const;
    [[nodiscard]] ResourceBudgetLedger* budget_if_allocated() const noexcept;
    [[nodiscard]] bool should_run_frame_callback() const noexcept;
    [[nodiscard]] ExecutionPosture execution_posture() const noexcept;
    [[nodiscard]] InstanceBudgetSnapshot budget_snapshot() const;

private:
    friend OwnerToken issue_owner(const ModManifest&, Backend, uint64_t, const OwnerToken&, Authority);
    ActivationOwner(const ModManifest&, Backend, uint64_t, uint64_t, uint64_t, Authority, OwnerToken);
    // Children cannot outlive the package grant. Only the manager owns the child index.
    const OwnerToken package_;
    const uint32_t lua_budget_;
    const uint32_t wasm_budget_;
    struct Registration {
        const void* domain;
        int order;
        ResourceThread thread;
        std::function<void()> cleanup;
    };
    friend class NativeContextLease;
    friend class OwnerScope;
    friend class NativeLuaScope;
    bool enter() noexcept;
    void leave() noexcept { calls_.fetch_sub(1, std::memory_order_release); }
    void cleanup(bool sources_only) noexcept;
    static constexpr uint32_t closed = 1u << 31;
    std::atomic<uint32_t> calls_{0};
    std::atomic<size_t> failures_{0};
    mutable std::atomic<ResourceBudgetLedger*> budget_fast_{nullptr};
    mutable std::shared_ptr<ResourceBudgetLedger> budget_ledger_;
    mutable std::mutex mutex_;
    std::condition_variable cleanup_cv_;
    bool cleaning_ = false;
    bool revoke_requested_ = false;
    std::thread::id cleaning_thread_{};
    std::vector<Registration> registrations_;
};

inline bool is_manager() noexcept {
    const auto& token = current_owner();
    return token && token->active() && token->backend == Backend::Lua &&
           token->authority == Authority::Manager;
}

inline bool is_trusted_host_or_first_party() noexcept {
    // A first-party executor cannot lend package management authority
    // to the Lua caller that invoked an ordinary extension method.
    const auto& caller = current_owner();
    if (!caller) return !native_lua_executor();
    if (const auto& executor = native_lua_executor(); executor &&
        (!executor->active() || executor->authority != Authority::FirstParty)) return false;
    return caller->active() &&
           (caller->authority == Authority::FirstParty || caller->authority == Authority::Manager);
}

inline bool same_owner(const OwnerToken& recorded) noexcept {
    return recorded == current_owner() && (!recorded || recorded->active());
}

inline std::string resource_key(std::string_view mod_id) {
    const auto& token = current_owner();
    return token && token->mod_id == mod_id ? token->resource_key : std::string(mod_id);
}

// Owned by the service. The host borrows the service only during serialized
// teardown. A detached service cannot be called by an old activation.
class ResourceDomain final {
public:
    ResourceDomain() = default;
    ResourceDomain(const ResourceDomain&) = delete;
    ResourceDomain& operator=(const ResourceDomain&) = delete;

    template<class Cleanup>
    bool track(std::string_view mod_id, Cleanup cleanup, int order,
               ResourceThread thread = ResourceThread::MainGl) const noexcept {
        const auto& owner = current_owner();
        if (!owner) return true;
        if (!owner->active() || owner->mod_id != mod_id) return false;
        try {
            return owner->track(life_.get(), order, thread,
                [weak = std::weak_ptr(life_), cleanup = std::move(cleanup)] {
                    if (auto pin = weak.lock()) cleanup(current_owner()->mod_id);
                });
        } catch (...) {
            return false;
        }
    }
private:
    std::shared_ptr<char> life_ = std::make_shared<char>();
};

} // namespace ark::core
