#include "host/host_registrations.hpp"

#include <algorithm>
#include <cmath>
#include "ark/core/loader.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "ark/core/activation.hpp"
#include "host/reflect_host_port.hpp"
#include "host/script_debug_port.hpp"
#include "lua_projection/lua_projection.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "script_host/lua_script_host.hpp"
#include "ui_service/ui_tree_port.hpp"
#include "wasm_host/wasm_host_service.hpp"

namespace ark::runtime {

namespace {

class RuntimeReflectHostPort final : public IReflectHostPort {
public:
    RuntimeReflectHostPort(core::IBinaryImage* image,
                           core::ArkLoader* loader,
                           MainThreadDispatcher* main_thread,
                           IUiTreePort* ui)
        : image_(image), loader_(loader), main_thread_(main_thread), ui_(ui) {}

    std::shared_ptr<const core::BindingProfile> binding_profile() const override {
        return image_ ? image_->binding_profile() : nullptr;
    }

    const core::RttiResolver* rtti_resolver() const override {
        return loader_ ? &loader_->resolver() : nullptr;
    }

    core::ShadowVTableManager* shadow_vtables() const override {
        return loader_ ? &loader_->hook_registry().shadow_vtables() : nullptr;
    }

    bool is_main_thread() const override {
        return main_thread_ && main_thread_->is_main_thread();
    }

    bool is_safe_mode() const override {
        return !loader_ || loader_->is_safe_mode();
    }

    bool supports_native_game_abi() const override {
        return image_ && image_->supports_native_game_abi();
    }

    std::string identify_rtti_class(const void* obj) const override {
        return obj && ui_ ? ui_->identify_rtti_class(obj) : std::string{};
    }

    bool track_object_lifetime(void* obj,
                               std::string_view expected_rtti,
                               void*** out_orig_vtable,
                               size_t* out_vtable_slots) override {
        if (!obj || !ui_ || !loader_) return false;
        const auto profile = binding_profile();
        if (!profile) return false;
        const auto* resolved = loader_->resolver().find_class(expected_rtti);
        const auto len_it = profile->class_vtable_lengths.find(std::string(expected_rtti));
        if (!resolved || len_it == profile->class_vtable_lengths.end() ||
            len_it->second != resolved->vfunc_count()) {
            return false;
        }
        if (!ui_->track_node_lifetime(obj)) return false;
        if (out_orig_vtable) *out_orig_vtable = reinterpret_cast<void**>(resolved->vtable_vaddr);
        if (out_vtable_slots) *out_vtable_slots = len_it->second;
        return true;
    }

    bool track_hooks(core::ShadowVTableManager& shadow) override {
        const auto& owner = core::current_owner();
        return owner && ownership_.track(owner->mod_id, [&shadow](std::string_view) {
            shadow.unregister_mod(core::current_owner()->resource_key);
        }, 850);
    }

    void track_existing_class_objects() override {
        if (ui_) ui_->track_existing_class_nodes();
    }

private:
    core::ResourceDomain ownership_;
    core::IBinaryImage* image_ = nullptr;
    core::ArkLoader* loader_ = nullptr;
    MainThreadDispatcher* main_thread_ = nullptr;
    IUiTreePort* ui_ = nullptr;
};

} // namespace

ScriptEnvironment::ScriptEnvironment(ServiceLocator& services, core::ArkLoader& loader, core::IBinaryImage& image,
                                     core::ILogger* logger, MainThreadDispatcher& main_thread, IUiTreePort* ui)
    : services_(services), loader_(loader), ui_(ui), main_thread_(main_thread),
      reflect_(std::make_unique<RuntimeReflectHostPort>(&image, &loader, &main_thread, ui)) {
    ScriptHostConfig cfg;
    cfg.mod_bus = &loader.mod_bus();
    cfg.logger = logger;
    cfg.services = &services;
    cfg.sandbox_mode = ARK_SANDBOX_STANDARD;
    cfg.build_id = loader.diagnostics().build_id;
    cfg.loader_version = ARK_LOADER_VERSION;
    lua_host_ = std::make_unique<LuaScriptHost>(std::move(cfg));
    services_.provide_port<IReflectHostPort>(reflect_.get());
    services_.provide(lua_host_.get());
    services_.provide_port<IScriptDebugPort>(lua_host_.get());
    loader_.set_native_lua_bridge(lua_host_.get());
}

void ScriptEnvironment::bind_events(TypedEventBus& events, WasmHostService& wasm, CrashGuard& guard,
                                    std::weak_ptr<HotReloadManager> weak_manager,
                                    std::function<void(ArkSandboxMode)> sandbox_changed) {
    const auto live = weak_manager.lock();
    if (!live) return;
    auto& manager = *live;
    wasm_ = &wasm;
    manager_ = &manager;
    bind_kernel_lua_event_projections(events, *lua_host_, subscriptions_);
    subscriptions_.subscribe_raw<FrameTickEvent>(
        events,
        [](void* ctx, const FrameTickEvent& ev) {
            auto* self = static_cast<ScriptEnvironment*>(ctx);
            if (!self->main_thread_.accepting()) return;
            self->lua_host_->dispatch_frame(ev.dt);
            if (self->main_thread_.accepting() && self->wasm_ && std::isfinite(ev.dt) && ev.dt >= 0.0f) {
                const auto delta_us = static_cast<uint32_t>(std::min(ev.dt, 1.0f) * 1'000'000.0f);
                self->wasm_->dispatch_frame(delta_us);
            }
        },
        this,
        event_priority::kFrameLuaProjection);
    subscriptions_.subscribe<SceneInitEvent>(
        events,
        [this](const SceneInitEvent& ev) {
            lua_host_->dispatch_scene_init(ev.scene.name, ev.scene.root,
                                           ui_ ? ui_->get_node_id(ev.scene.root) : std::string{});
        },
        event_priority::kSceneInitLuaProjection);
    subscriptions_.subscribe<PostSceneEnterEvent>(
        events,
        [this, &guard, stable = false](const PostSceneEnterEvent& ev) mutable {
            lua_host_->dispatch_scene_enter(ev.scene.name, ev.scene.root,
                                            ui_ ? ui_->get_node_id(ev.scene.root) : std::string{});
            if (main_thread_.accepting() && !stable && !guard.in_safe_mode() &&
                (ev.scene.name == "MainMenuScene" || ev.scene.name == "SongSelectScene")) {
                stable = true;
                guard.mark_boot_stable();
            }
        },
        event_priority::kPostSceneEnterLuaProjection);
    subscriptions_.subscribe<SceneExitPreEvent>(
        events,
        [this](const SceneExitPreEvent& ev) {
            lua_host_->dispatch_scene_exit(ev.scene.name, ev.scene.root,
                                           ui_ ? ui_->get_node_id(ev.scene.root) : std::string{});
        },
        event_priority::kSceneExitPreLuaProjection);
    subscriptions_.subscribe<SandboxChangedEvent>(
        events,
        [this](const SandboxChangedEvent& ev) {
            lua_host_->set_sandbox_mode(ev.mode);
            loader_.set_sandbox_mode(ev.mode);
        },
        event_priority::kSandboxHostPropagation);
    subscriptions_.subscribe<ServerEnvironmentChangedEvent>(events, [&manager](const ServerEnvironmentChangedEvent& ev) {
        manager.set_server_environment(ev.is_official, ev.network_mode, ev.connected_url);
    });
    subscriptions_.subscribe<ModHighRiskEditEvent>(events, [&manager](const ModHighRiskEditEvent& ev) {
        manager.report_mod_high_risk_edit(ev.mod_id, ev.reason);
    });

    manager.set_sandbox_changed_callback(std::move(sandbox_changed));
    lua_host_->set_mod_error_callback(
        [&guard, weak_manager, &main = main_thread_](std::string_view mod_id, std::string_view err, bool fatal) {
            const auto token = core::current_owner();
            if (!token || !token->active() || token->backend != core::Backend::Lua || token->mod_id != mod_id) return;
            auto report = [weak_manager, &guard, &main, token, error = std::string(err), fatal] {
                if (!main.accepting()) return;
                const auto active = weak_manager.lock();
                if (active && token->active() && active->activation_owner(token->mod_id, core::Backend::Lua) == token &&
                    guard.record_mod_error(token->mod_id, error, fatal)) {
                    active->rollback_and_quarantine(token->mod_id, error);
                }
            };
            if (main.is_main_thread()) report();
            else (void)main.post(std::move(report), mod_id);
        });
}

void ScriptEnvironment::stop_dispatch() {
    services_.provide_port<IScriptDebugPort>(nullptr);
    services_.provide<LuaScriptHost>(nullptr);
    subscriptions_.clear();
    if (manager_) manager_->set_sandbox_changed_callback({});
    manager_ = nullptr;
    wasm_ = nullptr;
}

void ScriptEnvironment::detach_native_bridge() {
    // Do not wait for the VM execution lock while closing admission. Keep
    // scene and UI projections available through the last resource return.
    lua_host_->set_mod_error_callback({});
    lua_host_->revoke_projections();
    loader_.set_native_lua_bridge(nullptr);
    services_.provide_port<IReflectHostPort>(nullptr);
}

ScriptEnvironment::~ScriptEnvironment() {
    if (manager_ || loader_.native_lua_bridge() == lua_host_.get()) stop_dispatch();
    if (loader_.native_lua_bridge() == lua_host_.get()) detach_native_bridge();
}

} // namespace ark::runtime
