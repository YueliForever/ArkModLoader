#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ark_geometry_api.h"
#include "host/node_handle.hpp"

namespace ark::runtime {

struct Vec2f {
    float x = 0.0f;
    float y = 0.0f;
};

struct Color3u8 {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
};

struct Color4u8 {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
};

/* Binary-verified Cocos2d-x 3.12 V2F_C4B_T2F vertex (20 bytes, stride 0x14 in DrawNode::onDraw). */
struct DrawVertex {
    float x = 0.0f;
    float y = 0.0f;
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
    float u = 0.0f;
    float v = 0.0f;
};
static_assert(sizeof(DrawVertex) == 20, "Cocos2d-x V2F_C4B_T2F must be exactly 20 bytes");

struct NodeBounds {
    float cx = 0.0f;
    float cy = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    [[nodiscard]] bool contains(float x, float y) const noexcept {
        const float hw = width * 0.5f;
        const float hh = height * 0.5f;
        return x >= (cx - hw) && x <= (cx + hw) && y >= (cy - hh) && y <= (cy + hh);
    }
};

struct VisibleRect {
    float origin_x = 0.0f;
    float origin_y = 0.0f;
    float width = 1280.0f;
    float height = 720.0f;
};

/**
 * Narrow Pure-Virtual Service Port for Generation-Checked Scene/Node UI Bridge (`ui_bridge`).
 */
class IUiBridgePort {
public:
    static constexpr std::string_view kPortName = "IUiBridgePort";

    virtual ~IUiBridgePort() = default;

    [[nodiscard]] virtual bool is_valid(ArkNodeHandle h) const = 0;
    [[nodiscard]] virtual void* owner_scene_of(ArkNodeHandle h) const = 0;
    [[nodiscard]] virtual void* raw_node_of(ArkNodeHandle h) const = 0;
    virtual ArkNodeHandle register_scene_root(void* scene_ptr, std::string_view scene_name) = 0;
    virtual ArkNodeHandle wrap_borrowed_node(void* native_ptr, void* owner_scene) = 0;
    virtual ArkNodeHandle wrap_mod_node(std::string_view mod_id,
                                        void* native_ptr,
                                        void* owner_scene,
                                        ArkNodeHandle parent_handle = kInvalidNodeHandle) = 0;
    virtual ArkNodeHandle find_child(ArkNodeHandle parent, std::string_view name) = 0;
    virtual ArkNodeHandle find_child_recursive(ArkNodeHandle parent,
                                               std::string_view name,
                                               int max_depth = 12) = 0;
    virtual ArkNodeHandle find_child_by_vtable(ArkNodeHandle parent,
                                               uintptr_t vtable_vaddr,
                                               int max_depth = 6) = 0;
    virtual ArkNodeHandle get_parent(ArkNodeHandle h) = 0;
    virtual std::vector<ArkNodeHandle> get_children(ArkNodeHandle parent) = 0;
    virtual ArkNodeHandle get_main_menu_customize_button(ArkNodeHandle main_menu_root) = 0;
    virtual ArkNodeHandle get_dialog_v2_content_container(ArkNodeHandle dialog_root) = 0;

    [[nodiscard]] virtual Vec2f get_visible_size() const = 0;
    [[nodiscard]] virtual Vec2f get_win_size() const = 0;
    [[nodiscard]] virtual VisibleRect get_visible_rect() const = 0;
    [[nodiscard]] virtual std::optional<NodeBounds> get_design_bounds(ArkNodeHandle h) const = 0;

    virtual ArkNodeHandle create_sprite(std::string_view mod_id,
                                        ArkNodeHandle parent,
                                        std::string_view texture_path,
                                        int z_order = 0) = 0;
    virtual ArkNodeHandle load_csb(std::string_view mod_id,
                                   ArkNodeHandle parent,
                                   std::string_view csb_path,
                                   int z_order = 0) = 0;
    virtual ArkNodeHandle create_label(std::string_view mod_id,
                                       ArkNodeHandle parent,
                                       std::string_view text,
                                       float font_scale = 1.0f,
                                       int z_order = 10) = 0;
    virtual ArkNodeHandle create_dialog_panel(std::string_view mod_id,
                                              ArkNodeHandle parent,
                                              std::string_view title,
                                              int z_order = 50) = 0;
    virtual ArkNodeHandle create_custom_bar(std::string_view mod_id,
                                            ArkNodeHandle parent,
                                            std::string_view bg_texture,
                                            std::string_view fill_texture,
                                            float width,
                                            float height,
                                            bool horizontal = true,
                                            int z_order = 10) = 0;
    virtual bool set_bar_progress(ArkNodeHandle bar_root, float progress_0_to_1) = 0;
    [[nodiscard]] virtual std::optional<float> get_bar_progress(ArkNodeHandle bar_root) const = 0;

    virtual ArkNodeHandle create_native_button(std::string_view mod_id,
                                               ArkNodeHandle parent,
                                               std::string_view normal_tex,
                                               std::string_view pressed_tex,
                                               int z_order,
                                               std::function<void()> on_click) = 0;
    virtual ArkNodeHandle create_draw_node(std::string_view mod_id,
                                           ArkNodeHandle parent,
                                           int z_order = 0) = 0;
    [[nodiscard]] virtual bool supports_draw_node() const noexcept { return true; }

    virtual bool draw_clear(ArkNodeHandle draw_node) = 0;
    virtual bool draw_solid_rect(ArkNodeHandle draw_node,
                                 float x, float y, float w, float h,
                                 Color4u8 color) = 0;
    virtual bool draw_rect(ArkNodeHandle draw_node,
                           float x, float y, float w, float h,
                           float thickness, Color4u8 color) = 0;
    virtual bool draw_line(ArkNodeHandle draw_node,
                           float x1, float y1, float x2, float y2,
                           float thickness, Color4u8 color) = 0;
    virtual bool draw_solid_circle(ArkNodeHandle draw_node,
                                   float cx, float cy, float radius,
                                   Color4u8 color, int segments = 24) = 0;
    virtual bool draw_solid_poly(ArkNodeHandle draw_node,
                                 const std::vector<Vec2f>& points,
                                 Color4u8 color) = 0;
    virtual bool draw_poly_outline(ArkNodeHandle draw_node,
                                   const std::vector<Vec2f>& points,
                                   float thickness, Color4u8 color,
                                   bool closed = true) = 0;
    virtual bool draw_replace_triangles(ArkNodeHandle draw_node,
                                        std::span<const DrawVertex> vertices) = 0;
    virtual bool place_draw_node_in_world(ArkNodeHandle draw_node,
                                          void* camera,
                                          const std::array<float, 16>& world) = 0;

    virtual bool set_position(ArkNodeHandle h, float x, float y) = 0;
    [[nodiscard]] virtual std::optional<Vec2f> get_position(ArkNodeHandle h) const = 0;
    virtual bool set_anchor(ArkNodeHandle h, float ax, float ay) = 0;
    [[nodiscard]] virtual std::optional<Vec2f> get_anchor(ArkNodeHandle h) const = 0;
    virtual bool set_content_size(ArkNodeHandle h, float w, float h_size) = 0;
    [[nodiscard]] virtual std::optional<Vec2f> get_content_size(ArkNodeHandle h) const = 0;
    virtual bool set_scale(ArkNodeHandle h, float sx, float sy) = 0;
    [[nodiscard]] virtual std::optional<Vec2f> get_scale(ArkNodeHandle h) const = 0;
    virtual bool set_rotation(ArkNodeHandle h, float degrees) = 0;
    virtual bool set_visible(ArkNodeHandle h, bool visible) = 0;
    [[nodiscard]] virtual std::optional<bool> is_visible(ArkNodeHandle h) const = 0;
    [[nodiscard]] virtual bool is_visible_in_hierarchy(ArkNodeHandle h) const = 0;
    virtual bool set_opacity(ArkNodeHandle h, uint8_t opacity) = 0;
    virtual bool set_color(ArkNodeHandle h, Color3u8 color) = 0;
    virtual bool set_cascade_opacity(ArkNodeHandle h, bool enabled) = 0;
    virtual bool set_local_z_order(ArkNodeHandle h, int z_order) = 0;
    [[nodiscard]] virtual std::optional<int> get_local_z_order(ArkNodeHandle h) const = 0;
    virtual bool set_camera_mask(ArkNodeHandle h, uint16_t mask, bool apply_children = false) = 0;
    [[nodiscard]] virtual std::optional<uint16_t> get_camera_mask(ArkNodeHandle h) const = 0;
    virtual bool set_shader_float(ArkNodeHandle h, std::string_view uniform_name, float value) = 0;
    virtual bool set_text(ArkNodeHandle h, std::string_view text) = 0;
    [[nodiscard]] virtual std::optional<std::string> get_text(ArkNodeHandle h) const = 0;
    virtual bool set_sprite_texture(ArkNodeHandle h, std::string_view texture_path) = 0;
    virtual bool size_sprite(ArkNodeHandle h, float target_w, float target_h) = 0;
    virtual bool set_transform_3d(ArkNodeHandle h, ArkNodeTransform3D transform, const ArkVec3& value) = 0;
    virtual bool play_ui_sfx(int sfx_id = 13) const = 0;

    virtual bool remove_node(ArkNodeHandle h) = 0;
    virtual size_t remove_nodes_for_mod(std::string_view mod_id) = 0;
    virtual bool invalidate_node_tree(ArkNodeHandle h) = 0;
    virtual size_t cleanup_scene(void* scene_ptr, bool detach_from_parent = true) = 0;
};

[[nodiscard]] void* ui_current_init_scene() noexcept;
void ui_set_current_init_scene(void* scene) noexcept;

} // namespace ark::runtime
