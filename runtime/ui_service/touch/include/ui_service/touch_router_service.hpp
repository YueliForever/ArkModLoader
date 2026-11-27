#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark_geometry_api.h"
#include "game/views/memory_view.hpp"
#include "ui_service/touch_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

/**
 * Cross-Platform Touch & Modal Overlay Router (`TouchRouterService`).
 */
class TouchRouterService : public ITouchRouterPort {
public:
    TouchRouterService(const core::RttiResolver& resolver,
                       core::NativeHookRegistry& hook_registry,
                       IUiBridgePort* bridge = nullptr,
                       core::ILogger* logger = nullptr);
    ~TouchRouterService() override;

    TouchRouterService(const TouchRouterService&) = delete;
    TouchRouterService& operator=(const TouchRouterService&) = delete;

    bool install();
    bool install_on_vtable(void** glview_vtable, size_t slot_count);
    void uninstall();
    [[nodiscard]] bool installed() const noexcept { return installed_; }
    bool set_forwarded_touch_observer(ForwardedTouchObserver observer) override;
    bool set_gameplay_touch_filter(GameplayTouchFilter filter) override;
    [[nodiscard]] GameplayTouchFilter gameplay_touch_filter() const override;
    void observe_forwarded_touches(ArkTrackTouchPhase phase, const void* glview, int count,
                                   const int64_t* ids, const float* xs, const float* ys);

    uint64_t register_button(std::string mod_id,
                             void* owner_scene,
                             ArkNodeHandle visual_handle,
                             DesignRect fallback_rect,
                             bool modal_only,
                             ButtonClickCallback on_click,
                             ButtonPressCallback on_press = nullptr) override;

    uint64_t register_scroll_area(std::string mod_id,
                                  void* owner_scene,
                                  ArkNodeHandle bounds_handle,
                                  DesignRect fallback_rect,
                                  bool modal_only,
                                  ScrollDeltaCallback on_scroll) override;

    uint64_t register_drag_area(std::string mod_id,
                                void* owner_scene,
                                ArkNodeHandle bounds_handle,
                                DesignRect fallback_rect,
                                bool modal_only,
                                Drag2DCallback on_drag) override;

    uint64_t register_drag_area_filter(std::string mod_id,
                                       void* owner_scene,
                                       ArkNodeHandle bounds_handle,
                                       DesignRect fallback_rect,
                                       bool modal_only,
                                       Drag2DFilterCallback on_drag) override;

    bool unregister_button(uint64_t button_id) override;
    bool unregister_scroll_area(uint64_t scroll_id) override;
    size_t unregister_mod(std::string_view mod_id) override;
    size_t cleanup_scene(void* scene_ptr) override;

    void push_modal(std::string modal_id, void* owner_scene = nullptr, std::string owner_mod_id = {}) override;
    void pop_modal(std::string_view modal_id) override;
    [[nodiscard]] bool has_active_modal() const override;

    bool dispatch_design_touch(int phase /*0=begin,1=move,2=end*/, float design_x, float design_y);

    void set_last_design_size(Vec2f size);
    [[nodiscard]] Vec2f last_design_size() const;

    static bool surface_to_design(const void* glview, float sx, float sy,
                                  float& out_dx, float& out_dy,
                                  Vec2f* out_design_size = nullptr,
                                  const bindings::ResolvedBindings* bindings = nullptr) noexcept;

    [[nodiscard]] const bindings::ResolvedBindings& bindings() const noexcept { return bindings_.get(); }

private:
    struct ButtonEntry {
        uint64_t id = 0;
        std::string mod_id;
        void* owner_scene = nullptr;
        ArkNodeHandle handle = kInvalidNodeHandle;
        DesignRect fallback_rect{};
        bool modal_only = false;
        ButtonClickCallback on_click;
        ButtonPressCallback on_press;
    };

    struct ScrollAreaEntry {
        uint64_t id = 0;
        std::string mod_id;
        void* owner_scene = nullptr;
        ArkNodeHandle bounds_handle = kInvalidNodeHandle;
        DesignRect fallback_rect{};
        bool modal_only = false;
        ScrollDeltaCallback on_scroll;
        Drag2DFilterCallback on_drag;
    };

    struct ModalEntry {
        std::string id;
        void* owner_scene = nullptr;
        std::string mod_id;
    };

    [[nodiscard]] DesignRect resolve_rect(ArkNodeHandle h, const DesignRect& fallback) const;
    [[nodiscard]] bool is_handle_interactive(ArkNodeHandle h) const;

    const core::RttiResolver& resolver_;
    core::NativeHookRegistry& hook_registry_;
    IUiBridgePort* bridge_ = nullptr;
    core::ILogger* logger_ = nullptr;

    uint64_t begin_handle_ = 0;
    uint64_t move_handle_ = 0;
    uint64_t end_handle_ = 0;
    bool installed_ = false;
    ForwardedTouchObserver forwarded_touch_observer_{};
    GameplayTouchFilter gameplay_filter_{};

    mutable std::mutex mutex_;
    std::vector<ButtonEntry> buttons_;
    std::vector<ScrollAreaEntry> scroll_areas_;
    std::vector<ModalEntry> modals_;
    uint64_t next_id_ = 1;

    uint64_t pressed_btn_id_ = 0;
    bool pressed_btn_inside_ = false;
    uint64_t active_scroll_id_ = 0;
    bool scroll_dragging_ = false;
    bool active_drag_began_ = false;
    float touch_start_x_ = 0.0f;
    float touch_start_y_ = 0.0f;
    float touch_last_x_ = 0.0f;
    float touch_last_y_ = 0.0f;
    Vec2f last_design_size_{1280.0f, 720.0f};
    bindings::BindingsHolder bindings_{};
};

} // namespace ark::runtime
