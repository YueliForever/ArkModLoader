#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "host/runtime_module.hpp"
#include "host/service_locator.hpp"

namespace ark::runtime {

struct ModuleStartSummary {
    bool ok = false;
    size_t initialized = 0;
    size_t hooks_installed = 0;
    size_t skipped_safe_mode = 0;
    size_t skipped_missing_bindings = 0;
    size_t phase0_modules = 0;
    size_t phase1_modules = 0;
    size_t phase2_modules = 0;
    size_t phase0_hooked = 0;
    size_t phase1_hooked = 0;
    size_t phase2_hooked = 0;
    size_t deferred_hook_modules = 0;
    uint64_t binding_coverage_us = 0;
    uint64_t module_init_us = 0;
    uint64_t phase0_hooks_us = 0;
    uint64_t phase1_hooks_us = 0;
    uint64_t phase2_hooks_us = 0;
    std::vector<std::string> startup_order;
    std::vector<std::string> failed_hooks;
    std::vector<std::string> degraded_modules;
    std::string error;
};

/**
 * Deterministic Dependency-Ordered Runtime Module Registry (Stage A1).
 *
 * Owns every registered `IRuntimeModule` and the single unified `ServiceLocator` shared
 * across C++ modules and `LuaScriptHost`.
 */
class ModuleRegistry : private IBindingCoverage {
public:
    ModuleRegistry() = default;
    ~ModuleRegistry();

    ModuleRegistry(const ModuleRegistry&) = delete;
    ModuleRegistry& operator=(const ModuleRegistry&) = delete;

    bool register_module(std::unique_ptr<IRuntimeModule> module, std::string* out_error = nullptr);

    bool resolve_order(std::vector<std::string_view>& out_order,
                       std::string* out_error = nullptr) const;

    void bind_core_facets(const core::CoreFacetBundle& facets) noexcept { core_facets_ = facets; }
    [[nodiscard]] const core::CoreFacetBundle& core_facets() const noexcept { return core_facets_; }

    ModuleStartSummary start(RuntimeContext& ctx);

    /* Lifecycle broadcasts (topological order for forward events, reverse for teardown) */
    // An embedding host must detach its own registrations before their borrowed
    // providers stop. A standalone registry performs the same rollback locally.
    void notify_runtime_ready(RuntimeContext& ctx, const std::function<void()>& on_failure = {});
    void notify_gl_ready(RuntimeContext& ctx, const std::function<void()>& on_failure = {});
    void register_lua_bindings(ILuaBindingRegistrar& registrar, const std::function<void()>& on_failure = {});
    void notify_sandbox_changed(ArkSandboxMode mode);
    void notify_network_mode_changed(ArkNetworkMode mode);
    void notify_frame_tick(float dt);
    void notify_mod_unload(std::string_view mod_id);

    /* Type-safe internal runtime event bus */
    [[nodiscard]] TypedEventBus& events() noexcept { return events_; }
    [[nodiscard]] const TypedEventBus& events() const noexcept { return events_; }

    /* Unified non-owning ServiceLocator shared with LuaScriptHost */
    [[nodiscard]] ServiceLocator& services() noexcept { return services_; }
    [[nodiscard]] const ServiceLocator& services() const noexcept { return services_; }

    template <typename T>
    void provide_service(T* instance) {
        services_.provide(instance);
    }

    template <typename PortT>
    void provide_port(PortT* instance) {
        services_.provide_port<PortT>(instance);
    }

    [[nodiscard]] bool has_port(std::string_view port_name) const noexcept {
        return services_.has_port(port_name);
    }

    template <typename T>
    [[nodiscard]] T* service() const noexcept {
        return services_.get<T>();
    }

    template <typename T>
    [[nodiscard]] T& require_service() const {
        return services_.require<T>();
    }

    void set_flag(std::string_view key, bool value) { services_.set_flag(key, value); }
    [[nodiscard]] bool flag(std::string_view key) const noexcept { return services_.flag(key); }

    // A nested shutdown cannot release a module or its host-owned providers
    // while the calling module is still executing. The outer transition unwinds.
    [[nodiscard]] bool request_stop_if_transitioning() noexcept;
    /* Shuts down all started modules in strict reverse topological order (idempotent). */
    void shutdown();
    /* Discards module registrations so the host can select a new composition at its next start. */
    void clear();

    [[nodiscard]] bool is_started() const noexcept;
    [[nodiscard]] bool has_pending_deferred_hooks() const noexcept;
    [[nodiscard]] std::optional<ModuleStage> stage(std::string_view id) const noexcept;
    [[nodiscard]] size_t module_count() const noexcept { return modules_.size(); }
    [[nodiscard]] IRuntimeModule* find(std::string_view id) const noexcept;

    template <typename T>
    [[nodiscard]] T* find_as(std::string_view id) const noexcept {
        return dynamic_cast<T*>(find(id));
    }

    [[nodiscard]] std::vector<std::string_view> startup_order() const;
    [[nodiscard]] std::vector<std::string> collect_capabilities() const;

    /* Binding-coverage capability graph & dynamic module activation queries */
    struct BindingKeyCheckResult {
        bool enforcement_active = false;
        size_t total = 0;
        size_t satisfied = 0;
        std::vector<std::string> missing;

        [[nodiscard]] bool ok() const noexcept { return !enforcement_active || missing.empty(); }
    };

    [[nodiscard]] std::shared_ptr<CapabilitySnapshot> capability_snapshot() const { return snapshot_; }
    [[nodiscard]] CapabilityGraph capability_graph() const {
        const auto view = snapshot_->load();
        return view ? *view : CapabilityGraph{};
    }
    [[nodiscard]] bool is_module_active(std::string_view id) const noexcept;
    [[nodiscard]] bool is_module_binding_ready(std::string_view id) const noexcept override;
    [[nodiscard]] bool is_capability_binding_ready(std::string_view module_id,
                                                   std::string_view capability) const noexcept override;
    [[nodiscard]] BindingKeyCheckResult evaluate_binding_keys(const std::vector<std::string>& keys) const;
    uint64_t record_external_capability_node(ModuleCapabilityStatus node) {
        return snapshot_->submit_external(std::move(node));
    }

private:
    void rebuild_capability_graph();
    struct CapabilityBindingEval {
        std::string capability;
        size_t required_bindings_total = 0;
        size_t required_bindings_satisfied = 0;
        std::vector<std::string> missing_bindings;
    };

    struct Entry {
        std::string id;
        std::unique_ptr<IRuntimeModule> module;
        ModuleStage stage = ModuleStage::Registered;
        ModuleActivationState activation_state = ModuleActivationState::Active;
        [[nodiscard]] bool ready() const noexcept {
            return is_runtime_ready(stage) && !is_activation_state_degraded(activation_state);
        }
        [[nodiscard]] bool hooks_pending() const noexcept {
            return stage == ModuleStage::Deferred || stage == ModuleStage::WaitingForGl;
        }
        size_t required_bindings_total = 0;
        size_t required_bindings_satisfied = 0;
        std::vector<std::string> missing_bindings;
        std::vector<CapabilityBindingEval> capability_bindings;
    };

    class PublisherAdapter final : public IModulePublisher {
    public:
        PublisherAdapter(RuntimeContext& ctx, ServiceLocator& services, const Entry& entry,
                         size_t step, const std::shared_ptr<CapabilitySnapshot>& source)
            : ctx_(ctx), services_(services), owner_(entry.module.get()), source_(source) {
            ctx_.publish = this;
            ctx_.module_topo_order = static_cast<int32_t>(step);
        }
        ~PublisherAdapter() override { ctx_.publish = nullptr; }

        void provide_raw(std::type_index type, void* instance) override {
            services_.provide_raw(type, instance, owner_);
        }
        void provide_port_raw(std::string_view port_name, std::type_index type, void* instance) override {
            services_.provide_port_raw(port_name, type, instance, owner_);
        }
        void set_flag(std::string_view key, bool value) override {
            services_.set_flag(key, value, owner_);
        }

        std::function<void(bool)> readiness_sink(std::string_view capability) override {
            return [weak = std::weak_ptr<CapabilitySnapshot>(source_), owner = std::string(owner_->id()),
                    name = std::string(capability)](bool ready) {
                if (auto source = weak.lock()) source->set_readiness(owner, name, ready);
            };
        }

    private:
        RuntimeContext& ctx_;
        ServiceLocator& services_;
        const IRuntimeModule* owner_;
        const std::shared_ptr<CapabilitySnapshot>& source_;
    };

    bool resolve_indices(std::vector<size_t>& out_indices, std::string* out_error) const;
    void initialize(RuntimeContext& ctx, ModuleStartSummary& summary);
    void advance(RuntimeContext& ctx, ModuleStage target, const std::function<void()>& on_failure);
    void rollback(const std::function<void()>& on_failure);
    void stop_modules();
    void evaluate_binding_coverage(const RuntimeContext& ctx, const std::vector<size_t>& indices);
    void install_hooks_for_phase(RuntimeContext& ctx,
                                 uint8_t target_phase,
                                 ModuleStartSummary* out_summary,
                                 uint64_t* out_elapsed_us,
                                 size_t* out_hooked_count);

    std::vector<Entry> modules_;
    std::unordered_map<std::string, size_t> index_by_id_;
    std::vector<size_t> order_;
    std::vector<size_t> teardown_order_;
    std::shared_ptr<CapabilitySnapshot> snapshot_ = std::make_shared<CapabilitySnapshot>();
    bool binding_enforcement_active_ = false;
    const core::IBinaryImage* binding_image_ = nullptr;
    core::CoreFacetBundle core_facets_{};
    size_t unique_required_bindings_ = 0;
    size_t unique_satisfied_bindings_ = 0;
    ServiceLocator services_;
    TypedEventBus events_;
    TypedEventBus::FastChannel<FrameTickEvent> frame_tick_ch_;
    // Progress of the batch, including guards against reentrant callbacks.
    enum class Phase { Idle, Starting, Initialized, RegisteringLua, NotifyingRuntime, RuntimeReady,
                       NotifyingGl, GlReady, StopRequested, Failed, Stopping };
    Phase phase_ = Phase::Idle;
};

} // namespace ark::runtime
