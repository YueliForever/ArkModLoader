#pragma once

#include <memory>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/activation.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "game/views/memory_view.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/tween_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

struct SceneLifecycleState;

using ScenePreInitListener = std::function<void(std::string_view scene_name, void* native_scene)>;
using SceneInitListener  = std::function<void(std::string_view scene_name, ArkNodeHandle root_handle)>;
using SceneEnterListener = std::function<void(std::string_view scene_name, ArkNodeHandle root_handle)>;
using SceneExitListener  = std::function<void(std::string_view scene_name, ArkNodeHandle root_handle)>;

/**
 * Universal Frontend & Gameplay Scene Lifecycle Hook Service.
 */
class SceneLifecycleService : public ISceneLifecyclePort {
public:
    SceneLifecycleService(const core::RttiResolver& resolver,
                          core::NativeHookRegistry& hook_registry,
                          IUiBridgePort& bridge,
                          ITweenPort& tweens,
                          core::ILogger* logger = nullptr);
    ~SceneLifecycleService() override;

    SceneLifecycleService(const SceneLifecycleService&) = delete;
    SceneLifecycleService& operator=(const SceneLifecycleService&) = delete;

    [[nodiscard]] SceneSnapshot scene_snapshot() const override;
    [[nodiscard]] bool is_launch_interactive_for(std::string_view owner_mod_id) const override;
    uint64_t generation_of(ArkNodeHandle) const override;
    uint64_t subscribe_scene(SceneSignal signal, SceneObserver cb) override;
    bool unsubscribe_scene(uint64_t token) override;
    SceneMount resolve_mount(std::string_view slot) override;
    bool release_mount(uint64_t token) override;
    void flush_observers();
    uint64_t init_root(ArkNodeHandle root);
    uint64_t enter_root(std::string_view name, ArkNodeHandle root, bool initialized);
    void post_enter(uint64_t generation);
    uint64_t leave_root(ArkNodeHandle root);
    void set_focus(InputFocusEvent focus);
    void set_web_focus(uint32_t count, std::string exclusive_curtain_owner = {});
    bool observe_running(ArkNodeHandle root, bool visible, bool layout_valid);
    bool sample_running();
    std::string forget_root(void* identity, ArkNodeHandle handle);

    size_t install_default_scenes();
    bool install_scene_vtable(std::string scene_name, void** vtable_base, size_t slot_count);
    void uninstall();

    uint64_t add_pre_init_listener(ScenePreInitListener cb);
    uint64_t add_init_listener(SceneInitListener cb);
    uint64_t add_enter_listener(SceneEnterListener cb);
    uint64_t add_exit_listener(SceneExitListener cb);
    void remove_listener(uint64_t id);

    [[nodiscard]] size_t hooked_scene_count() const;
    [[nodiscard]] bool is_scene_initialized(void* scene) const;
    [[nodiscard]] static SceneRole classify_role(std::string_view name) noexcept;

    [[nodiscard]] static void* current_init_scene() noexcept;

    bool bind_scene_factory(const core::IBinaryImage& image);
    [[nodiscard]] bool has_native_scene_factory() const noexcept;
    ArkNodeHandle create_and_present_custom_scene(std::string_view scene_id,
                                                  bool push_mode = true,
                                                  void** out_native_scene = nullptr) override;
    bool dismiss_custom_scene(ArkNodeHandle root, bool was_pushed = true) override;
    [[nodiscard]] bool can_return_to_start_scene() const noexcept override;
    bool return_to_start_scene() override;
    bool purge_texture_cache() override;

private:
    bool track_observer();
    void retire_observers();
    core::ResourceDomain ownership_;
    std::shared_ptr<SceneLifecycleState> state_;
    const core::RttiResolver& resolver_;
    core::NativeHookRegistry& hook_registry_;
    IUiBridgePort& bridge_;
    ITweenPort& tweens_;
    core::ILogger* logger_ = nullptr;
    std::vector<uint64_t> handles_;

    void* (*native_op_new_)(size_t) = nullptr;
    void (*native_scene_ctor_)(void*) = nullptr;
    void (*native_start_scene_ctor_)(void*) = nullptr;
    void* (*native_ref_autorelease_)(void*) = nullptr;
    void (*native_ref_release_)(void*) = nullptr;
    void* (*native_director_get_instance_)() = nullptr;
    void (*native_director_push_scene_)(void* director, void* scene) = nullptr;
    void (*native_director_replace_scene_)(void* director, void* scene) = nullptr;
    void* (*native_director_get_texture_cache_)(void* director) = nullptr;
    void (*native_texture_cache_remove_unused_)(void* tex_cache) = nullptr;
    uint64_t next_synthetic_scene_id_ = 1;
    bindings::BindingsHolder bindings_{};
};

} // namespace ark::runtime
