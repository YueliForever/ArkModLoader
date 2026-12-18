#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ark/core/core_facets.hpp"
#include "ark/core/hal.hpp"
#include "ark_api.h"
#include "host/capability_graph.hpp"
#include "host/module_manifests.generated.hpp"
#include "host/net_transport.hpp"
#include "host/node_handle.hpp"
#include "host/platform_adapters.hpp"
#include "host/reload_summary.hpp"
#include "host/runtime_events.hpp"
#include "host/scene_events.hpp"
#include "host/typed_event_bus.hpp"

namespace ark::bindings {
struct ResolvedBindings;
} // namespace ark::bindings

namespace ark::core {
class RttiResolver;
} // namespace ark::core

namespace ark::runtime {

class ILuaBindingRegistrar;
class INodeOps;
class MainThreadDispatcher;
class ServiceLocator;

struct BootTimingMetrics {
    uint64_t early_init_us = 0;
    uint64_t binding_coverage_us = 0;
    uint64_t module_init_us = 0;
    uint64_t phase0_hooks_us = 0;
    uint64_t phase1_hooks_us = 0;
    uint64_t phase2_hooks_us = 0;
    uint64_t script_host_us = 0;
    uint64_t runtime_ready_us = 0;
    uint64_t extensions_us = 0;
    uint64_t initial_mods_us = 0;
    uint64_t gl_ready_us = 0;
    uint64_t total_boot_us = 0;
    size_t phase0_modules = 0;
    size_t phase1_modules = 0;
    size_t phase2_modules = 0;
    size_t phase0_hooked = 0;
    size_t phase1_hooked = 0;
    size_t phase2_hooked = 0;
    bool phase1_deferred_to_gl_ready = false;
    bool phase1_hooks_completed = false;
};

struct RuntimeHostSummary {
    bool healthy = false;
    bool safe_mode = false;
    bool native_bridge = false;
    bool inline_hooks_ok = false;
    size_t modules_initialized = 0;
    size_t modules_hooked = 0;
    size_t modules_degraded_bindings = 0;
    size_t modules_skipped_safe_mode = 0;
    BootTimingMetrics boot_timings{};
    ReloadSummary reload{};
    std::string build_id;
    std::string binding_profile_id;
    std::string binding_profile_source;
    std::string error;

    /* Binding-coverage capability graph generated at startup */
    CapabilityGraph capability_graph{};

    /* Domain-free per-module health flags & counters (module states projected by RuntimeHost::summary) */
    std::unordered_map<std::string, bool> health_flags;
    std::unordered_map<std::string, size_t> counters;

    void set_health(std::string_view key, bool ok) {
        health_flags.insert_or_assign(std::string(key), ok);
    }
    [[nodiscard]] bool health(std::string_view key) const noexcept {
        const auto it = health_flags.find(std::string(key));
        return it != health_flags.end() && it->second;
    }
    void set_counter(std::string_view key, size_t value) {
        counters.insert_or_assign(std::string(key), value);
    }
    [[nodiscard]] size_t counter(std::string_view key) const noexcept {
        const auto it = counters.find(std::string(key));
        return it != counters.end() ? it->second : 0u;
    }

    [[nodiscard]] bool has_capability(std::string_view cap) const noexcept {
        return capability_graph.has_capability(cap);
    }
    [[nodiscard]] bool is_module_active(std::string_view module_id) const noexcept {
        return capability_graph.is_module_active(module_id);
    }
    [[nodiscard]] double binding_coverage_ratio() const noexcept {
        return capability_graph.binding_coverage_ratio;
    }
};

/**
 * Required service/port descriptor checked by `ModuleRegistry::start` BEFORE `on_init`.
 */
struct RequiredServiceSpec {
    std::type_index type;
    std::string_view name;
};

template <typename T>
[[nodiscard]] inline RequiredServiceSpec require_service(std::string_view name) noexcept {
    return RequiredServiceSpec{std::type_index(typeid(T*)), name};
}

/**
 * Write-only surface borrowed for one lifecycle callback. Do not retain a
 * publisher or a copy of the context. Modules register their services and ports through
 * this interface while consuming dependencies exclusively via generated `<Module>Deps`.
 */
class IModulePublisher {
public:
    virtual ~IModulePublisher() = default;

    virtual void provide_raw(std::type_index type, void* instance) = 0;
    virtual void provide_port_raw(std::string_view port_name, std::type_index type, void* instance) = 0;
    virtual void set_flag(std::string_view key, bool value) = 0;
    // This notification may outlive the callback. It can only update an existing
    // capability of the requesting module in this boot.
    [[nodiscard]] virtual std::function<void(bool)> readiness_sink(std::string_view capability) = 0;

    template <typename T>
    void provide_service(T* instance) {
        provide_raw(std::type_index(typeid(T*)), static_cast<void*>(instance));
    }

    template <typename PortT>
    void provide_port(PortT* instance) {
        static_assert(std::is_abstract_v<PortT>,
                      "IModulePublisher::provide_port<PortT> requires an abstract Port interface");
        provide_port_raw(PortT::kPortName, std::type_index(typeid(PortT*)), static_cast<void*>(instance));
    }
};

// Startup checks see the registry's binding evaluation, never an activation snapshot.
struct IBindingCoverage {
    virtual ~IBindingCoverage() = default;
    [[nodiscard]] virtual bool is_module_binding_ready(std::string_view id) const noexcept = 0;
    [[nodiscard]] virtual bool is_capability_binding_ready(std::string_view id, std::string_view cap) const noexcept = 0;
};

/**
 * Domain-free, platform-neutral context passed to every IRuntimeModule during lifecycle phases.
 * Shared identically across Android arm64, host test harnesses, and future iOS arm64.
 */
struct RuntimeContext {
    const core::IBinaryImage* image = nullptr;
    std::shared_ptr<const bindings::ResolvedBindings> bindings;
    core::ILogger* logger = nullptr;
    MainThreadDispatcher* main_thread = nullptr;
    IModulePublisher* publish = nullptr;
    TypedEventBus* events = nullptr;
    RuntimeHostSummary* summary = nullptr;
    const IBindingCoverage* binding_coverage = nullptr;
    const CapabilitySnapshot* published_capabilities = nullptr;

    size_t rtti_class_count = 0;
    [[nodiscard]] bool has_rtti() const noexcept { return rtti_class_count > 0; }

    bool safe_mode = false;
    bool enforce_binding_coverage = false;
    bool defer_phase1_hooks_to_gl_ready = false;
    bool inline_hooks_available = false;
    bool native_bridge = false;
    bool native_plugins_available = false;
    int32_t module_topo_order = 0;

    [[nodiscard]] int32_t mod_unload_priority() const noexcept { return module_topo_order; }

    [[nodiscard]] bool is_module_binding_ready(std::string_view id) const noexcept {
        return !binding_coverage || binding_coverage->is_module_binding_ready(id);
    }

    [[nodiscard]] bool is_capability_binding_ready(std::string_view id, std::string_view cap) const noexcept {
        return !binding_coverage || binding_coverage->is_capability_binding_ready(id, cap);
    }

    std::string platform = "unknown"; /* e.g. "android-arm64", "ios-arm64", "host-test" */
    std::string build_id;
    std::string base_files_dir;
    std::string cache_dir;
    std::string staging_root;

    /* Domain-free platform-provided adapters consumed by owning kernel modules */
    std::function<std::unique_ptr<INodeOps>(const core::IBinaryImage&,
                                            core::ILogger*,
                                            const core::RttiResolver*)> create_node_ops;
    NetTransport http_transport;
    PlatformAdapters platform_adapters;

    /* Host-level lifecycle bridges (strictly domain-neutral) */
    std::function<void(float dt)> on_director_frame;
    std::function<void()> on_gl_ready;
    std::function<ArkSandboxMode()> effective_sandbox_mode;
};

struct CapabilityRuntimeEvaluation {
    std::string capability;
    bool ready = true;
    std::string reason;
    std::vector<std::string> missing_prerequisites;
    bool supported = true;
};

/**
 * Pure Lifecycle Base Contract for Modular ArkModLoader Runtime Services.
 *
 * Domain-specific cross-module events (scene lifecycle, chart ready, gameplay frame,
 * note judgement, touch samples, settlement) flow exclusively through `RuntimeContext::events`
 * (`TypedEventBus`), keeping `IRuntimeModule` 100% free of domain types and virtual bloat.
 */
class IRuntimeModule {
public:
    virtual ~IRuntimeModule() = default;

    /**
     * Optional authoritative manifest descriptor generated from `runtime/<module>/module.yaml`.
     * Built-in runtime modules inherit `ManifestRuntimeModule` so `id()`, `depends_on()`, and
     * `required_in_safe_mode()` come from the startup manifest. Link dependencies have no lifecycle semantics.
     */
    [[nodiscard]] virtual const ModuleManifest* manifest() const noexcept { return nullptr; }

    [[nodiscard]] virtual std::string_view id() const noexcept = 0;
    // Manifest modules expose order_depends here. Required and optional ports
    // add their own ordering edges when a provider is present in the registry.
    [[nodiscard]] virtual std::vector<std::string_view> depends_on() const { return {}; }

    /**
     * Service/port types guaranteed non-null in `ServiceLocator` before `on_init` runs.
     * `ModuleRegistry::start()` enforces every entry and rolls back atomically if any is missing.
     */
    [[nodiscard]] virtual std::vector<RequiredServiceSpec> required_services() const { return {}; }

    /**
     * When true, `install_hooks()` still runs in CrashGuard Safe Mode (used for recovery
     * essentials such as VFS, TouchRouter, DirectorTick, SceneLifecycle, and ModManager).
     */
    [[nodiscard]] virtual bool required_in_safe_mode() const noexcept { return false; }

    /**
     * Startup phase for `install_hooks()`:
     *   0 = PreLaunch critical hooks (must install during early startup before AppDelegate launch)
     *   1 = DeferredGlReady gameplay/domain hooks (may defer to `on_gl_ready` when phased boot is enabled)
     *   2 = PostReadyDiagnostics non-blocking dev/tooling services
     */
    [[nodiscard]] virtual uint8_t boot_phase() const noexcept { return 0; }

    /* Phase 0: Bind manifest-declared ports and narrow core facets before lifecycle phases run. */
    virtual void bind_dependencies(const ServiceLocator& services, const core::CoreFacetBundle& facets) {
        (void)services;
        (void)facets;
    }

    // Compatibility for custom compositions needing optional services that
    // were not yet registered at bind time. Borrow only during active phases.
    virtual void bind_late_services(const ServiceLocator&) {}

    // Host-owned ports are supplied after module initialization. Generated
    // consumers resolve only those ports immediately before on_runtime_ready.
    virtual void bind_host_services(const ServiceLocator&) {}

    /* Phase 1: Construct/wire internal state after all declared dependencies are initialized. */
    virtual bool on_init(RuntimeContext& ctx) {
        (void)ctx;
        return true;
    }

    /* Phase 2: Install VTable / signature-verified inline hooks via NativeHookRegistry. */
    virtual bool install_hooks(RuntimeContext& ctx) {
        (void)ctx;
        return true;
    }

    /* Phase 3: Invoked after LuaScriptHost & HotReloadManager are created, before initial mods run. */
    virtual void on_runtime_ready(RuntimeContext& ctx) {
        (void)ctx;
    }

    /* Phase 4: Invoked once the Cocos2d-x engine / GL context finishes launching. */
    virtual void on_gl_ready(RuntimeContext& ctx) {
        (void)ctx;
    }

    /* Phase 5: Self-register this module's declarative Lua bindings. */
    virtual void register_lua(ILuaBindingRegistrar& registrar) {
        (void)registrar;
    }

    // Once bind_dependencies is entered, shutdown runs exactly once per attempt,
    // including a failed bind, rejected on_init or throwing readiness callback.
    // Own each resource immediately (e.g. EventSubscriptionScope) and only
    // withdraw registrations this attempt actually acquired. Providers outlive
    // their borrowers, including during rollback. Cleanup must not throw.
    virtual void shutdown() {}

    /* Host capability tags contributed to HostProfile after startup. */
    [[nodiscard]] virtual std::vector<std::string> provided_capabilities() const { return {}; }

    /* Optional per-capability runtime prerequisite diagnostics reported to CapabilityGraph. */
    [[nodiscard]] virtual std::vector<CapabilityRuntimeEvaluation> capability_diagnostics() const {
        return {};
    }
};

/**
 * Single-Source Manifest-Backed Runtime Module Base.
 *
 * All built-in kernel and extension modules inherit from `ManifestRuntimeModule` and bind to
 * their generated `manifests::k<Module>` descriptor. `id()`, `depends_on()`, and
 * `required_in_safe_mode()` are final so lifecycle metadata always comes from the manifest.
 */
class ManifestRuntimeModule : public IRuntimeModule {
public:
    explicit constexpr ManifestRuntimeModule(const ModuleManifest& manifest) noexcept
        : manifest_(manifest) {}

    [[nodiscard]] const ModuleManifest* manifest() const noexcept final { return &manifest_; }
    [[nodiscard]] const ModuleManifest& module_manifest() const noexcept { return manifest_; }

    [[nodiscard]] std::string_view id() const noexcept final { return manifest_.id; }

    [[nodiscard]] std::vector<std::string_view> depends_on() const final {
        return {manifest_.depends_on.begin(), manifest_.depends_on.end()};
    }

    [[nodiscard]] std::vector<RequiredServiceSpec> required_services() const final {
        return {};
    }

    [[nodiscard]] bool required_in_safe_mode() const noexcept final {
        return manifest_.required_in_safe_mode;
    }

    [[nodiscard]] uint8_t boot_phase() const noexcept final {
        return manifest_.boot_phase;
    }

    [[nodiscard]] std::vector<std::string> provided_capabilities() const override {
        std::vector<std::string> out;
        out.reserve(manifest_.declared_capabilities.size());
        for (const std::string_view cap : manifest_.declared_capabilities) {
            out.emplace_back(cap);
        }
        return out;
    }

private:
    const ModuleManifest& manifest_;
};

} // namespace ark::runtime
