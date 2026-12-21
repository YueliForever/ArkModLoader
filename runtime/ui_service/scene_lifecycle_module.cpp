#include "ui_service/scene_c_abi.hpp"
#include "host/generated/ark_scene_api.generated.hpp"
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "game/resolved_bindings.hpp"
#include "generated/scene_lifecycle_deps.generated.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/scene_lifecycle_service.hpp"

namespace ark::runtime {
namespace {

class SceneLifecycleModule final : public SceneLifecycleModuleBase, public ISceneDelegateRegistryPort {
public:
    uint64_t register_scene_delegate(
        std::string_view scene_name,
        std::function<bool(void* scene_ptr)> is_active_fn,
        std::function<void(const RuntimeSceneEvent&)> on_exit_fn) override {
        if (scene_name.empty()) return 0;
        std::lock_guard<std::mutex> lock(delegate_mutex_);
        const auto token = ++last_delegate_token_;
        scene_delegates_.insert_or_assign(
            std::string(scene_name),
            SceneDelegate{std::move(is_active_fn), std::move(on_exit_fn), token});
        return token;
    }

    bool unregister_scene_delegate(std::string_view scene_name, uint64_t token) override {
        std::lock_guard<std::mutex> lock(delegate_mutex_);
        const auto it = scene_delegates_.find(std::string(scene_name));
        if (it == scene_delegates_.end() || it->second.token != token) return false;
        scene_delegates_.erase(it);
        return true;
    }

    bool on_init(RuntimeContext& ctx) override {
        events_ = ctx.events;
        cocos_bridge_ = deps().ui_bridge;
        if (deps().rtti_facet && deps().hook_facet) {
            scene_lifecycle_ = std::make_unique<SceneLifecycleService>(
                deps().rtti_facet->rtti_resolver(), deps().hook_facet->hook_registry(),
                *cocos_bridge_, *deps().tween, ctx.logger);
        }
        domain_.publish(scene_lifecycle_.get(), deps().mod_bus_facet, ctx.main_thread, scene_api(),
            [](auto& bus, const auto& api) { return idl::export_api(bus, api); },
            [](auto& bus, const auto& api) { idl::unexport_api(bus, api); });
        ctx.publish->provide_service(scene_lifecycle_.get());
        ctx.publish->provide_port<ISceneLifecyclePort>(scene_lifecycle_.get());
        ctx.publish->provide_port<ISceneDelegateRegistryPort>(this);
        return true;
    }

    bool install_hooks(RuntimeContext& ctx) override {
        if (!scene_lifecycle_ || !ctx.has_rtti()) return true;
        const size_t count = scene_lifecycle_->install_default_scenes();
        if (ctx.summary) ctx.summary->set_counter("scene_hooks", count);
        if (ctx.bindings && ctx.bindings->verified_layout) {
            (void)scene_lifecycle_->bind_scene_factory(*ctx.image);
        }
        return count > 0;
    }

    void on_runtime_ready(RuntimeContext&) override {
        if (!scene_lifecycle_) return;

        if (auto* rs = deps().runtime_services_registry) {
            RuntimeServicesLifecycleOps ops{};
            ops.ctx = scene_lifecycle_.get();
            ops.return_to_start_scene = [](void* ud) -> bool {
                auto* sl = static_cast<SceneLifecycleService*>(ud);
                return sl && sl->return_to_start_scene();
            };
            ops.purge_texture_cache = [](void* ud) -> bool {
                auto* sl = static_cast<SceneLifecycleService*>(ud);
                return sl && sl->purge_texture_cache();
            };
            rs->register_lifecycle_ops(ops);
        }
        if (cocos_bridge_) {
            cocos_bridge_->set_texture_purge_callback([sl = scene_lifecycle_.get()]() {
                return sl && sl->purge_texture_cache();
            });
        }

        scene_lifecycle_->set_custom_scene_enter_publisher(
            [this](std::string_view name, void* scene_ptr, ArkNodeHandle root, uint64_t generation) {
                if (!events_) return;
                const RuntimeSceneEvent ev{name, scene_ptr, root, false, true, generation, false, SceneRole::Main};
                events_->publish(SceneEnterEvent{ev});
            });

        scene_lifecycle_->add_pre_init_listener([this](std::string_view name, void* native_scene) {
            if (events_) {
                events_->publish(ScenePreInitEvent{name, native_scene});
            }
        });

        scene_lifecycle_->add_init_listener([this](std::string_view name, ArkNodeHandle root) {
            void* scene_ptr = cocos_bridge_ ? cocos_bridge_->owner_scene_of(root) : nullptr;
            const auto delegate = lookup_delegate(name);
            const RuntimeSceneEvent ev{name, scene_ptr, root,
                                       scene_ptr != nullptr && static_cast<bool>(delegate.on_exit_fn), true,
                                       scene_lifecycle_->init_root(root), false,
                                       SceneLifecycleService::classify_role(name)};
            if (events_) events_->publish(SceneInitEvent{ev});
        });

        scene_lifecycle_->add_enter_listener([this](std::string_view name, ArkNodeHandle root) {
            void* scene_ptr = cocos_bridge_ ? cocos_bridge_->owner_scene_of(root) : nullptr;
            const auto delegate = lookup_delegate(name);
            const bool active_game = scene_ptr != nullptr && static_cast<bool>(delegate.on_exit_fn);
            const bool initialized = scene_lifecycle_->is_scene_initialized(scene_ptr);
            const auto generation = scene_lifecycle_->enter_root(name, root, initialized);
            const RuntimeSceneEvent ev{name, scene_ptr, root, active_game, initialized, generation, false,
                                       SceneLifecycleService::classify_role(name)};
            if (events_) {
                events_->publish(SceneEnterEvent{ev});
                if (!cocos_bridge_->is_valid(root)) return;
                events_->publish(PostSceneEnterEvent{ev});
                scene_lifecycle_->post_enter(generation);
            }
        });

        scene_lifecycle_->add_exit_listener([this](std::string_view name, ArkNodeHandle root) {
            void* scene_ptr = cocos_bridge_ ? cocos_bridge_->owner_scene_of(root) : nullptr;
            exit_root(name, root, scene_ptr, false);
        });
        if (!events_) return;
        subs_.subscribe<SceneRootLostEvent>(*events_, [this](const SceneRootLostEvent& ev) {
            const auto name = scene_lifecycle_->forget_root(ev.identity, ev.handle);
            if (!name.empty()) exit_root(name, ev.handle, ev.identity, true);
        });
        subs_.subscribe<InputFocusEvent>(*events_, [this](const InputFocusEvent& ev) {
            scene_lifecycle_->set_focus(ev);
        });
        subs_.subscribe<WebFocusEvent>(*events_, [this](const WebFocusEvent& ev) {
            scene_lifecycle_->set_web_focus(ev.visible, ev.exclusive_gameplay_curtain_owner);
        });
        subs_.subscribe<PostFrameEvent>(*events_, [this](const PostFrameEvent&) {
            const bool ready = scene_lifecycle_->sample_running();
            scene_lifecycle_->flush_observers();
            const auto view = scene_lifecycle_->scene_snapshot();
            if (view.sequence == last_sequence_) return;
            last_sequence_ = view.sequence;
            events_->publish(SceneChangedEvent{view});
            if (ready) {
                const auto current = scene_lifecycle_->scene_snapshot();
                if (current.scene_generation == view.scene_generation && current.mounted &&
                    cocos_bridge_->is_valid(view.main)) events_->publish(SceneReadyEvent{current});
            }
        });
    }

    void exit_root(std::string_view name, ArkNodeHandle root, void* scene_ptr, bool lost) {
        const auto generation = scene_lifecycle_->leave_root(root);
        const auto delegate = lookup_delegate(name);
        const bool active_game = delegate.is_active_fn && delegate.is_active_fn(scene_ptr);
        const RuntimeSceneEvent ev{name, scene_ptr, root, active_game, false, generation, lost,
                                   SceneLifecycleService::classify_role(name)};
        // On destructor notification the address is an identity only. Disarm
        // readers before any script or overlay can query the old model.
        if (lost && delegate.on_exit_fn) delegate.on_exit_fn(ev);
        if (events_) events_->publish(SceneExitPreEvent{ev});
        if (!lost && delegate.on_exit_fn) delegate.on_exit_fn(ev);
        if (events_) events_->publish(SceneExitEvent{ev});
    }

    void shutdown() override {
        domain_.reset();
        subs_.clear();
        if (auto* rs = deps().runtime_services_registry) rs->withdraw(scene_lifecycle_.get());
        if (cocos_bridge_) cocos_bridge_->set_texture_purge_callback({});
        events_ = nullptr;
        {
            std::lock_guard<std::mutex> lock(delegate_mutex_);
            scene_delegates_.clear();
        }
        if (scene_lifecycle_) scene_lifecycle_->uninstall();
    }

    std::vector<std::string> provided_capabilities() const override {
        std::vector<std::string> out;
        if (scene_lifecycle_ && scene_lifecycle_->hooked_scene_count()) out.emplace_back("scenes");
        if (scene_lifecycle_ && scene_lifecycle_->has_native_scene_factory()) out.emplace_back("custom_scenes");
        return out;
    }

private:
    struct SceneDelegate {
        std::function<bool(void*)> is_active_fn;
        std::function<void(const RuntimeSceneEvent&)> on_exit_fn;
        uint64_t token = 0;
    };

    SceneDelegate lookup_delegate(std::string_view scene_name) const {
        std::lock_guard<std::mutex> lock(delegate_mutex_);
        const auto it = scene_delegates_.find(std::string(scene_name));
        if (it == scene_delegates_.end()) return {};
        return it->second;
    }

    uint64_t last_sequence_ = 0;
    SceneDomain domain_;
    EventSubscriptionScope subs_;
    TypedEventBus* events_ = nullptr;
    IUiBridgePort* cocos_bridge_ = nullptr;
    mutable std::mutex delegate_mutex_;
    uint64_t last_delegate_token_ = 0;
    std::unordered_map<std::string, SceneDelegate> scene_delegates_;
    std::unique_ptr<SceneLifecycleService> scene_lifecycle_;
};

} // namespace

std::unique_ptr<IRuntimeModule> create_scene_lifecycle_module() {
    return std::make_unique<SceneLifecycleModule>();
}

} // namespace ark::runtime
