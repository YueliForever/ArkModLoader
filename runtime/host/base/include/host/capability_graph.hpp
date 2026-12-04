#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace ark::runtime {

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
    bool active = false;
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
    ModuleActivationState state = ModuleActivationState::Active;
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
        return !is_activation_state_degraded(state);
    }
};

/**
 * Domain-free Binding-Coverage Capability Graph computed at RuntimeHost startup.
 *
 * Drives:
 *  - Per-module hook gating (modules with missing required_binding_keys skip install_hooks)
 *  - Per-capability binding & runtime prerequisite degradation reporting
 *  - Dynamic HostProfile capability synthesis (Lua `ark.registry.host_profile()` & C-ABI)
 *  - RuntimeHostSummary operational readiness reporting (replacing static booleans)
 */
struct CapabilityGraph {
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
        return m != nullptr && !m->is_active();
    }

    [[nodiscard]] bool has_capability(std::string_view cap) const noexcept {
        return std::ranges::find(active_capabilities, cap) != active_capabilities.end();
    }

    [[nodiscard]] bool is_capability_degraded(std::string_view cap) const noexcept {
        return std::ranges::find(degraded_capabilities, cap) != degraded_capabilities.end();
    }
};

class CapabilitySnapshot {
public:
    void publish(std::shared_ptr<const CapabilityGraph> graph) {
        std::lock_guard lock(mutex_);
        graph_ = std::move(graph);
    }

    [[nodiscard]] std::shared_ptr<const CapabilityGraph> load() const {
        std::lock_guard lock(mutex_);
        return graph_;
    }

private:
    mutable std::mutex mutex_;
    std::shared_ptr<const CapabilityGraph> graph_;
};

} // namespace ark::runtime
