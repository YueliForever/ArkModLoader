#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ark::runtime {

// Lifecycle progress and degradation are orthogonal. For example a module in
// safe mode still owns its initialized services and must unwind them on stop.
enum class ModuleStage : uint8_t {
    Registered,
    Binding,
    Bound,
    Initialized,
    Deferred,     // Initialized, hooks scheduled for the GL notification
    WaitingForGl, // Runtime callback completed, deferred hooks still pending
    RuntimeReady,
    GlReady,
    Stopping,
    Stopped,
    Failed,
};

[[nodiscard]] constexpr std::string_view module_stage_name(ModuleStage stage) noexcept {
    switch (stage) {
        case ModuleStage::Registered: return "registered";
        case ModuleStage::Binding: return "binding";
        case ModuleStage::Bound: return "bound";
        case ModuleStage::Initialized: return "initialized";
        case ModuleStage::Deferred: return "deferred";
        case ModuleStage::WaitingForGl: return "waiting_for_gl";
        case ModuleStage::RuntimeReady: return "runtime_ready";
        case ModuleStage::GlReady: return "gl_ready";
        case ModuleStage::Stopping: return "stopping";
        case ModuleStage::Stopped: return "stopped";
        case ModuleStage::Failed: return "failed";
    }
    return "unknown";
}

[[nodiscard]] constexpr bool is_runtime_ready(ModuleStage stage) noexcept {
    return stage == ModuleStage::RuntimeReady || stage == ModuleStage::GlReady;
}

/**
 * Runtime activation state of a registered module or first-party extension
 * determined by `module.yaml` binding coverage, Safe Mode, and hook installation.
 */
enum class ModuleActivationState : uint8_t {
    Active = 0,                  /* Required bindings satisfied & hooks installed (or no hooks needed) */
    HostStubMode = 1,            /* Non-native host image (no .text/RTTI sections; binding check deferred) */
    DegradedSafeMode = 2,        /* Skipped in CrashGuard Safe Mode (!required_in_safe_mode) */
    DegradedMissingBindings = 3, /* One or more required_binding_keys missing/disabled/unverified */
    DegradedHookFailed = 4,      /* Bindings verified, but install_hooks() or extension init degraded */
    DegradedQuarantined = 5,     /* Skipped because CrashGuard quarantined this module/extension */
};

[[nodiscard]] constexpr std::string_view module_activation_state_name(ModuleActivationState state) noexcept {
    switch (state) {
        case ModuleActivationState::Active: return "active";
        case ModuleActivationState::HostStubMode: return "host_stub";
        case ModuleActivationState::DegradedSafeMode: return "degraded_safe_mode";
        case ModuleActivationState::DegradedMissingBindings: return "degraded_missing_bindings";
        case ModuleActivationState::DegradedHookFailed: return "degraded_hook_failed";
        case ModuleActivationState::DegradedQuarantined: return "degraded_quarantined";
    }
    return "unknown";
}

[[nodiscard]] constexpr bool is_activation_state_degraded(ModuleActivationState state) noexcept {
    return state == ModuleActivationState::DegradedSafeMode ||
           state == ModuleActivationState::DegradedMissingBindings ||
           state == ModuleActivationState::DegradedHookFailed ||
           state == ModuleActivationState::DegradedQuarantined;
}

/**
 * Per-capability binding coverage & runtime readiness status node in the CapabilityGraph.
 */
struct CapabilityStatus {
    std::string capability;
    std::string owner_module_id;
    bool supported = true;
    bool active = false; // Compatibility spelling of runtime readiness, never permission.
    bool operator==(const CapabilityStatus&) const = default;
    std::string reason;
    size_t required_bindings_total = 0;
    size_t required_bindings_satisfied = 0;
    std::vector<std::string> missing_bindings;
    std::vector<std::string> missing_prerequisites;

    [[nodiscard]] double coverage_ratio() const noexcept {
        if (required_bindings_total == 0) return 1.0;
        return static_cast<double>(required_bindings_satisfied) /
               static_cast<double>(required_bindings_total);
    }
};

/**
 * Per-module binding coverage & capability status node in the runtime CapabilityGraph.
 */
struct ModuleCapabilityStatus {
    std::string module_id;
    bool user_mod = false;
    // Set only after a trusted first-party activation has successfully initialized.
    uint64_t first_party_instance_id = 0;
    bool operator==(const ModuleCapabilityStatus&) const = default;
    ModuleActivationState state = ModuleActivationState::Active;
    ModuleStage stage = ModuleStage::RuntimeReady; // External nodes register on activation
    std::string reason;
    size_t required_bindings_total = 0;
    size_t required_bindings_satisfied = 0;
    std::vector<std::string> missing_bindings;
    std::vector<std::string> declared_capabilities;
    std::vector<std::string> active_capabilities;
    std::vector<std::string> degraded_capabilities;
    std::vector<CapabilityStatus> capability_statuses;

    [[nodiscard]] double coverage_ratio() const noexcept {
        if (required_bindings_total == 0) return 1.0;
        return static_cast<double>(required_bindings_satisfied) /
               static_cast<double>(required_bindings_total);
    }

    [[nodiscard]] bool is_active() const noexcept {
        return is_runtime_ready(stage) && !is_activation_state_degraded(state);
    }
};

// A single revision contains global facts only. A caller's grants, resource
// ownership and current operation eligibility must be checked at point of use.
struct CapabilityGraph {
    uint64_t version = 0;
    uint64_t scene_generation = 0;
    bool scene_active = false;
    bool operator==(const CapabilityGraph&) const = default;
    bool binding_enforcement_active = false;
    size_t total_required_bindings = 0;
    size_t satisfied_required_bindings = 0;
    double binding_coverage_ratio = 1.0;

    std::vector<ModuleCapabilityStatus> modules;
    std::vector<CapabilityStatus> capability_statuses;
    std::vector<std::string> active_capabilities;
    std::vector<std::string> degraded_capabilities;
    std::vector<std::string> degraded_modules;

    [[nodiscard]] const ModuleCapabilityStatus* find_module(std::string_view module_id) const noexcept {
        for (const auto& m : modules) {
            if (m.module_id == module_id) return &m;
        }
        return nullptr;
    }

    [[nodiscard]] const CapabilityStatus* find_capability(std::string_view cap) const noexcept {
        for (const auto& c : capability_statuses) {
            if (c.capability == cap) return &c;
        }
        return nullptr;
    }

    [[nodiscard]] bool is_module_active(std::string_view module_id) const noexcept {
        const auto* m = find_module(module_id);
        return m != nullptr && m->is_active();
    }

    [[nodiscard]] bool is_module_degraded(std::string_view module_id) const noexcept {
        const auto* m = find_module(module_id);
        return m != nullptr && is_activation_state_degraded(m->state);
    }

    [[nodiscard]] bool has_capability(std::string_view cap) const noexcept {
        return std::ranges::binary_search(active_capabilities, cap);
    }

    [[nodiscard]] bool is_capability_degraded(std::string_view cap) const noexcept {
        return std::ranges::find(degraded_capabilities, cap) != degraded_capabilities.end();
    }
};

// One publisher per start. Readers pin a complete immutable revision and do
// not take the writer lock or call into a provider. Stopping is terminal.
class CapabilitySnapshot {
public:
    using Policy = std::function<CapabilityStatus(const CapabilityGraph&)>;
    void submit_modules(CapabilityGraph modules);
    void submit_host(std::vector<CapabilityStatus> facts, Policy policy);
    uint64_t submit_external(ModuleCapabilityStatus node);
    bool withdraw(std::string_view id, uint64_t registration);
    void scene_changed(uint64_t generation, bool active) const;
    void stop();

    [[nodiscard]] std::shared_ptr<const CapabilityGraph> load() const {
        std::lock_guard lock(read_mutex_);
        return graph_;
    }

    // The frozen native registration method has no context argument. Its
    // synchronous init scope owns additions until the provider actually succeeds.
    class Registration {
    public:
        explicit Registration(CapabilitySnapshot* source);
        ~Registration();
        Registration(const Registration&) = delete;
        Registration& operator=(const Registration&) = delete;
        void attach(ModuleCapabilityStatus& owner);
        void reset();
    private:
        friend class CapabilitySnapshot;
        CapabilitySnapshot* source_;
        std::thread::id thread_;
        std::vector<std::string> pending_;
    };
    bool add_registered(const std::vector<std::string>& names);

private:
    friend class ModuleRegistry;
    void set_readiness(std::string_view owner, std::string_view capability, bool ready);
    struct External {
        uint64_t registration;
        ModuleCapabilityStatus node;
    };
    void publish_locked(std::unique_lock<std::mutex>& lock);
    void replace_locked(CapabilityGraph graph) const;

    mutable std::mutex read_mutex_;
    mutable std::shared_ptr<const CapabilityGraph> graph_;
    mutable std::mutex writer_mutex_;
    bool stopped_ = false;
    uint64_t next_registration_ = 0;
    mutable uint64_t change_ = 0;
    CapabilityGraph modules_;
    std::vector<External> external_;
    std::vector<CapabilityStatus> host_;
    std::vector<Registration*> registrations_;
    Policy policy_ = nullptr;
    mutable uint64_t scene_generation_ = 0;
    mutable bool scene_active_ = false;
};

} // namespace ark::runtime
