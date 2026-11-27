#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/mod_bus.hpp"
#include "game/resolved_bindings.hpp"
#include "generated/registry_deps.generated.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "registry_service/registry_service.hpp"

namespace ark::runtime {
namespace {

void copy_cstr_out(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

class RegistryModule final : public RegistryModuleBase {
public:
    bool on_init(RuntimeContext& ctx) override {
        registry_service_ = std::make_unique<RegistryService>(ctx.logger);
        hook_arbitration_ = std::make_unique<HookArbitrationService>(registry_service_.get(), ctx.logger);
        if (ctx.events) {
            TypedEventBus* events = ctx.events;
            hook_arbitration_->set_high_risk_hook_callback(
                [events](std::string_view mod_id, std::string_view reason) {
                    events->publish(ModHighRiskEditEvent{std::string(mod_id), std::string(reason)});
                });
        }
        ctx.publish->provide_service(registry_service_.get());
        ctx.publish->provide_port<IRegistryPort>(registry_service_.get());
        ctx.publish->provide_service(hook_arbitration_.get());
        ctx.publish->provide_port<IHookArbitrationPort>(hook_arbitration_.get());
        if (ctx.events) {
            subs_.subscribe<SandboxChangedEvent>(*ctx.events, [this](const SandboxChangedEvent& ev) {
                if (registry_service_) registry_service_->set_sandbox_mode(ev.mode);
            }, event_priority::kSandboxModule);
            subs_.subscribe<ModUnloadEvent>(*ctx.events, [this](const ModUnloadEvent& ev) {
                if (hook_arbitration_) hook_arbitration_->unregister_mod(ev.mod_id);
                if (deps().mod_bus_facet) deps().mod_bus_facet->mod_bus().unregister_mod(ev.mod_id);
                if (registry_service_) registry_service_->unregister_mod(ev.mod_id);
            }, ctx.mod_unload_priority());
        }
        return true;
    }

    void on_runtime_ready(RuntimeContext& ctx) override {
        if (!registry_service_) return;

        HostProfile hp;
        hp.platform = ctx.platform;
        hp.build_id = ctx.build_id;
        hp.loader_version = ARK_LOADER_VERSION;
        hp.api_version = ARK_API_VERSION_PACKED;
        hp.native_bridge = ctx.native_bridge;
        hp.inline_hooks_available = ctx.inline_hooks_available;
        hp.safe_mode = ctx.safe_mode;
        hp.sandbox_mode = ARK_SANDBOX_STANDARD;
        hp.network_mode = deps().network_mode_facet
            ? deps().network_mode_facet->network_mode()
            : ARK_NET_MODE_OFFICIAL;
        if (ctx.summary) {
            hp.binding_profile_id = ctx.summary->binding_profile_id;
            hp.binding_profile_source = ctx.summary->binding_profile_source;
        }
        hp.supported_capabilities = {
            "registry", "hooks", "scenes", "ui", "fx", "settings", "storage",
            "history", "profile", "results", "catalog", "aff", "local_ipc",
            "main_thread_dispatcher", "net_community_mode", "runtime_host_modules",
            "runtime_binding_profiles", "native_hook_chain", "mod_interop"
        };

        const CapabilityGraph empty_graph{};
        const auto& cap_graph = ctx.capability_graph ? *ctx.capability_graph : empty_graph;
        hp.binding_enforcement_active = cap_graph.binding_enforcement_active;
        hp.binding_coverage_ratio = cap_graph.binding_coverage_ratio;
        hp.total_required_bindings = cap_graph.total_required_bindings;
        hp.satisfied_required_bindings = cap_graph.satisfied_required_bindings;
        hp.degraded_capabilities = cap_graph.degraded_capabilities;
        hp.degraded_modules = cap_graph.degraded_modules;
        hp.module_capabilities = cap_graph.modules;
        hp.capability_statuses = cap_graph.capability_statuses;

        for (const auto& c : cap_graph.active_capabilities) {
            if (std::ranges::find(hp.supported_capabilities, c) == hp.supported_capabilities.end()) {
                hp.supported_capabilities.push_back(c);
            }
        }
        const bool has_story = cap_graph.has_capability("story") ||
                               cap_graph.has_capability("story_graph_injection");
        const bool has_world = cap_graph.has_capability("world");
        if (ctx.summary) ctx.summary->set_health("story", has_story);

        const bool verified_layout = ctx.bindings && ctx.bindings->verified_layout;
        if (ctx.native_plugins_available) hp.supported_capabilities.emplace_back("native_plugins");
        if (ctx.summary && ctx.summary->health("iso_inline") &&
            cap_graph.is_module_active("isolation") && cap_graph.is_module_active("song_select") &&
            verified_layout && has_world) {
            hp.supported_capabilities.emplace_back("world_play");
        }
        if (ctx.inline_hooks_available) {
            hp.supported_capabilities.emplace_back("native_hook_inline");
            hp.supported_capabilities.emplace_back("inline_hooks");
        }

        registry_service_->set_host_profile(std::move(hp));

        if (auto* rs = deps().runtime_services_registry) {
            register_c_abi_ops(*rs);
        }
    }

    void shutdown() override {
        subs_.clear();
    }

private:
    void register_c_abi_ops(IRuntimeServicesRegistryPort& rs) const noexcept {
        RuntimeServicesRegistryOps reg_ops{};
        reg_ops.ctx = registry_service_.get();
        reg_ops.register_descriptor = [](void* ud, const char* owner_mod_id, const char* kind, const char* id,
                                         const ArkRegistryDescriptorSpec* spec, bool allow_internal,
                                         char* out_err, size_t out_err_cap) -> bool {
            auto* reg = static_cast<RegistryService*>(ud);
            if (!reg || !owner_mod_id || !kind || !id || !spec) {
                copy_cstr_out(out_err, out_err_cap, "RegistryService unavailable");
                return false;
            }
            TypeDescriptor td;
            td.kind = kind;
            td.id = id;
            td.owner_mod_id = owner_mod_id;
            if (spec->base_id) td.base_id = spec->base_id;
            if (spec->description) td.description = spec->description;
            if (spec->required_capability) td.required_capability = spec->required_capability;
            td.access_tier = static_cast<AccessTier>(std::min<uint32_t>(spec->access_tier, 2u));
            td.builtin = (spec->builtin != 0);
            if (spec->attributes && spec->attribute_count > 0) {
                for (size_t i = 0; i < spec->attribute_count; ++i) {
                    if (spec->attributes[i].key) {
                        td.attributes[spec->attributes[i].key] =
                            spec->attributes[i].value ? spec->attributes[i].value : "";
                    }
                }
            }
            if (allow_internal) {
                return reg->register_or_update_internal(std::move(td));
            }
            std::string err;
            const auto qid = reg->register_descriptor(owner_mod_id, kind, id, std::move(td), &err);
            if (!qid) {
                copy_cstr_out(out_err, out_err_cap, err);
                return false;
            }
            return true;
        };
        reg_ops.unregister_descriptor = [](void* ud, const char* kind, const char* id, const char* owner_mod_id) -> bool {
            auto* reg = static_cast<RegistryService*>(ud);
            if (!reg || !kind || !id) return false;
            return reg->unregister_descriptor(kind, id, owner_mod_id ? owner_mod_id : "");
        };
        reg_ops.add_host_capabilities = [](void* ud, const char* const* caps, size_t count) -> bool {
            auto* reg = static_cast<RegistryService*>(ud);
            if (!reg || (!caps && count > 0)) return false;
            std::vector<std::string> vec;
            vec.reserve(count);
            for (size_t i = 0; i < count; ++i) {
                if (caps[i] && caps[i][0]) vec.emplace_back(caps[i]);
            }
            reg->add_host_capabilities(vec);
            return true;
        };
        reg_ops.has_capability = [](void* ud, const char* capability) -> bool {
            auto* reg = static_cast<RegistryService*>(ud);
            return reg && capability && capability[0] != '\0' && reg->has_host_capability(capability);
        };
        reg_ops.is_module_active = [](void* ud, const char* module_id) -> bool {
            auto* reg = static_cast<RegistryService*>(ud);
            return reg && module_id && module_id[0] != '\0' && reg->is_host_module_active(module_id);
        };
        reg_ops.get_binding_coverage = [](void* ud, size_t* out_satisfied, size_t* out_total) -> double {
            auto* reg = static_cast<RegistryService*>(ud);
            if (!reg) {
                if (out_satisfied) *out_satisfied = 0;
                if (out_total) *out_total = 0;
                return 0.0;
            }
            const auto hp = reg->host_profile();
            if (out_satisfied) *out_satisfied = hp.satisfied_required_bindings;
            if (out_total) *out_total = hp.total_required_bindings;
            return hp.binding_coverage_ratio;
        };
        reg_ops.list_capabilities = [](void* ud, bool degraded_only, ArkCapabilityVisitor visitor, void* user_data) -> size_t {
            auto* reg = static_cast<RegistryService*>(ud);
            if (!reg) return 0;
            const auto hp = reg->host_profile();
            const auto& list = degraded_only ? hp.degraded_capabilities : hp.supported_capabilities;
            size_t visited = 0;
            for (const auto& cap : list) {
                ++visited;
                if (visitor && !visitor(cap.c_str(), user_data)) break;
            }
            return visited;
        };
        rs.register_registry_ops(reg_ops);

        RuntimeServicesHooksOps hook_ops{};
        hook_ops.ctx = hook_arbitration_.get();
        hook_ops.set_default_fallback = [](void* ud, const char* point_id, ArkVoidCallback fallback_fn, void* fud) -> bool {
            auto* hooks = static_cast<HookArbitrationService*>(ud);
            if (!hooks || !point_id) return false;
            if (!fallback_fn) {
                return hooks->set_default_fallback(point_id, {});
            }
            return hooks->set_default_fallback(point_id, [fallback_fn, fud]() { fallback_fn(fud); });
        };
        hook_ops.dispatch_observers = [](void* ud, const char* point_id, const char* type_tag, const void* payload_data) -> size_t {
            auto* hooks = static_cast<HookArbitrationService*>(ud);
            if (!hooks || !point_id || !type_tag) return 0;
            const HookPayload payload{type_tag, const_cast<void*>(payload_data)};
            return hooks->dispatch_observers(point_id, payload);
        };
        hook_ops.run_modifiers = [](void* ud, const char* point_id, const char* type_tag, void* payload_data) -> size_t {
            auto* hooks = static_cast<HookArbitrationService*>(ud);
            if (!hooks || !point_id || !type_tag) return 0;
            HookPayload payload{type_tag, payload_data};
            return hooks->run_modifiers(point_id, payload);
        };
        hook_ops.invoke_replacement = [](void* ud, const char* point_id, const char* type_tag, void* payload_data) -> bool {
            auto* hooks = static_cast<HookArbitrationService*>(ud);
            if (!hooks || !point_id || !type_tag) return false;
            HookPayload payload{type_tag, payload_data};
            return hooks->invoke_replacement(point_id, payload);
        };
        rs.register_hooks_ops(hook_ops);
    }

    EventSubscriptionScope subs_;
    std::unique_ptr<RegistryService> registry_service_;
    std::unique_ptr<HookArbitrationService> hook_arbitration_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_registry_module() {
    return std::make_unique<RegistryModule>();
}

} // namespace ark::runtime
