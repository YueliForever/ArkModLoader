#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "game/views/memory_view.hpp"

namespace ark::bindings {

struct RawVec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct RawVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct RawColor3B {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
};

struct alignas(16) RawMat4 {
    std::array<float, 16> values{};
};

static_assert(sizeof(RawVec2) == 8);
static_assert(sizeof(RawVec3) == 12);
static_assert(sizeof(RawColor3B) == 3);
static_assert(sizeof(RawMat4) == 64);

class CocosNodeView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    // Direct field accessors (profile-driven offsets)
    [[nodiscard]] uint32_t ref_count() const noexcept { return read<uint32_t>(layout().ref_count_offset); }
    [[nodiscard]] RawVec3 rotation_3d() const noexcept { return read<RawVec3>(layout().rotation_3d_offset); }
    [[nodiscard]] float scale_x_field() const noexcept { return read<float>(layout().scale_x_offset); }
    [[nodiscard]] float scale_y_field() const noexcept { return read<float>(layout().scale_y_offset); }
    [[nodiscard]] float scale_z_field() const noexcept { return read<float>(layout().scale_z_offset); }
    [[nodiscard]] RawVec2 position_field() const noexcept { return read<RawVec2>(layout().position_offset); }
    [[nodiscard]] float position_z_field() const noexcept { return read<float>(layout().position_z_offset); }
    [[nodiscard]] float skew_x_field() const noexcept { return read<float>(layout().skew_x_offset); }
    [[nodiscard]] float skew_y_field() const noexcept { return read<float>(layout().skew_y_offset); }
    [[nodiscard]] RawVec2 anchor_in_points_field() const noexcept { return read<RawVec2>(layout().anchor_in_points_offset); }
    [[nodiscard]] RawVec2 anchor_point_field() const noexcept { return read<RawVec2>(layout().anchor_point_offset); }
    [[nodiscard]] RawVec2 content_size_field() const noexcept { return read<RawVec2>(layout().content_size_offset); }
    [[nodiscard]] void* children_ptr_field() const noexcept { return read<void*>(layout().children_ptr_offset); }
    [[nodiscard]] void* parent_field() const noexcept { return read<void*>(layout().parent_offset); }
    [[nodiscard]] int32_t tag_field() const noexcept { return read<int32_t>(layout().tag_offset); }
    [[nodiscard]] GameStdString* name_ptr() const noexcept { return at<GameStdString>(layout().name_offset); }
    [[nodiscard]] std::optional<std::string_view> name_field_view() const noexcept {
        return detail::read_game_string_view(ptr_, layout().name_offset, 256);
    }
    [[nodiscard]] void* gl_program_state() const noexcept { return read<void*>(layout().gl_program_state_offset); }
    void set_gl_program_state(void* state) const noexcept { write<void*>(layout().gl_program_state_offset, state); }
    [[nodiscard]] bool visible_field() const noexcept { return read<uint8_t>(layout().visible_offset) != 0; }
    void set_visible_field(bool v) const noexcept { write<uint8_t>(layout().visible_offset, v ? 1u : 0u); }
    [[nodiscard]] bool ignore_anchor_point_field() const noexcept {
        return read<uint8_t>(layout().ignore_anchor_point_offset) != 0;
    }
    [[nodiscard]] uint8_t displayed_opacity_field() const noexcept {
        return read<uint8_t>(layout().displayed_opacity_offset);
    }
    [[nodiscard]] uint8_t real_opacity_field() const noexcept {
        return read<uint8_t>(layout().real_opacity_offset);
    }
    [[nodiscard]] RawColor3B displayed_color_field() const noexcept {
        return read<RawColor3B>(layout().displayed_color_offset);
    }
    [[nodiscard]] RawColor3B real_color_field() const noexcept {
        return read<RawColor3B>(layout().real_color_offset);
    }
    [[nodiscard]] bool cascade_color_field() const noexcept {
        return read<uint8_t>(layout().cascade_color_offset) != 0;
    }
    [[nodiscard]] bool cascade_opacity_field() const noexcept {
        return read<uint8_t>(layout().cascade_opacity_offset) != 0;
    }
    [[nodiscard]] uint16_t camera_mask_field() const noexcept {
        return read<uint16_t>(layout().camera_mask_offset);
    }

    // Virtual calls (profile-driven vtable slots)
    void set_local_z_order(int z) const {
        if (auto fn = vslot<void (*)(void*, int)>(layout().set_local_z_order_slot)) fn(ptr_, z);
    }
    [[nodiscard]] int get_local_z_order() const {
        auto fn = vslot<int (*)(void*)>(layout().get_local_z_order_slot);
        return fn ? fn(ptr_) : 0;
    }
    void set_global_z_order(float z) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_global_z_order_slot)) fn(ptr_, z);
    }
    void set_scale_x(float s) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_scale_x_slot)) fn(ptr_, s);
    }
    [[nodiscard]] float get_scale_x() const {
        auto fn = vslot<float (*)(void*)>(layout().get_scale_x_slot);
        return fn ? fn(ptr_) : 1.0f;
    }
    void set_scale_y(float s) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_scale_y_slot)) fn(ptr_, s);
    }
    [[nodiscard]] float get_scale_y() const {
        auto fn = vslot<float (*)(void*)>(layout().get_scale_y_slot);
        return fn ? fn(ptr_) : 1.0f;
    }
    void set_scale_z(float s) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_scale_z_slot)) fn(ptr_, s);
    }
    [[nodiscard]] float get_scale_z() const {
        auto fn = vslot<float (*)(void*)>(layout().get_scale_z_slot);
        return fn ? fn(ptr_) : 1.0f;
    }
    void set_scale(float s) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_scale_slot)) fn(ptr_, s);
    }
    void set_scale_xy(float sx, float sy) const {
        if (auto fn = vslot<void (*)(void*, float, float)>(layout().set_scale_xy_slot)) fn(ptr_, sx, sy);
    }
    void set_position(const RawVec2& p) const {
        if (auto fn = vslot<void (*)(void*, const RawVec2&)>(layout().set_position_slot)) fn(ptr_, p);
    }
    void set_position(float x, float y) const { set_position(RawVec2{x, y}); }
    void set_position_x(float x) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_position_x_slot)) fn(ptr_, x);
    }
    [[nodiscard]] float get_position_x() const {
        auto fn = vslot<float (*)(void*)>(layout().get_position_x_slot);
        return fn ? fn(ptr_) : 0.0f;
    }
    void set_position_y(float y) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_position_y_slot)) fn(ptr_, y);
    }
    [[nodiscard]] float get_position_y() const {
        auto fn = vslot<float (*)(void*)>(layout().get_position_y_slot);
        return fn ? fn(ptr_) : 0.0f;
    }
    void set_position_3d(const RawVec3& p) const {
        if (auto fn = vslot<void (*)(void*, const RawVec3&)>(layout().set_position_3d_slot)) fn(ptr_, p);
    }
    void set_skew_x(float v) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_skew_x_slot)) fn(ptr_, v);
    }
    [[nodiscard]] float get_skew_x() const {
        auto fn = vslot<float (*)(void*)>(layout().get_skew_x_slot);
        return fn ? fn(ptr_) : 0.0f;
    }
    void set_skew_y(float v) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_skew_y_slot)) fn(ptr_, v);
    }
    [[nodiscard]] float get_skew_y() const {
        auto fn = vslot<float (*)(void*)>(layout().get_skew_y_slot);
        return fn ? fn(ptr_) : 0.0f;
    }
    void set_anchor_point(const RawVec2& a) const {
        if (auto fn = vslot<void (*)(void*, const RawVec2&)>(layout().set_anchor_point_slot)) fn(ptr_, a);
    }
    void set_content_size(const RawVec2& s) const {
        if (auto fn = vslot<void (*)(void*, const RawVec2&)>(layout().set_content_size_slot)) fn(ptr_, s);
    }
    void set_visible(bool v) const {
        if (auto fn = vslot<void (*)(void*, bool)>(layout().set_visible_slot)) fn(ptr_, v);
    }
    [[nodiscard]] bool is_visible() const {
        auto fn = vslot<bool (*)(void*)>(layout().is_visible_slot);
        return fn ? fn(ptr_) : false;
    }
    void set_rotation(float deg) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_rotation_slot)) fn(ptr_, deg);
    }
    [[nodiscard]] float get_rotation() const {
        auto fn = vslot<float (*)(void*)>(layout().get_rotation_slot);
        return fn ? fn(ptr_) : 0.0f;
    }
    void set_rotation_3d(const RawVec3& r) const {
        if (auto fn = vslot<void (*)(void*, const RawVec3&)>(layout().set_rotation_3d_slot)) fn(ptr_, r);
    }
    [[nodiscard]] RawVec3 get_rotation_3d() const {
        auto fn = vslot<RawVec3 (*)(void*)>(layout().get_rotation_3d_slot);
        return fn ? fn(ptr_) : RawVec3{};
    }
    void set_ignore_anchor(bool ignore) const {
        if (auto fn = vslot<void (*)(void*, bool)>(layout().set_ignore_anchor_slot)) fn(ptr_, ignore);
    }
    [[nodiscard]] bool is_ignore_anchor() const {
        auto fn = vslot<bool (*)(void*)>(layout().is_ignore_anchor_slot);
        return fn ? fn(ptr_) : false;
    }
    void add_child(void* child) const {
        if (auto fn = vslot<void (*)(void*, void*)>(layout().add_child_slot)) fn(ptr_, child);
    }
    void add_child(void* child, int z_order) const {
        if (auto fn = vslot<void (*)(void*, void*, int)>(layout().add_child_z_order_slot)) fn(ptr_, child, z_order);
    }
    [[nodiscard]] void* get_child_by_tag(int tag) const {
        auto fn = vslot<void* (*)(void*, int)>(layout().get_child_by_tag_slot);
        return fn ? fn(ptr_, tag) : nullptr;
    }
    [[nodiscard]] void* get_child_by_name(const GameStdString* name) const {
        auto fn = vslot<void* (*)(void*, const GameStdString*)>(layout().get_child_by_name_slot);
        return fn ? fn(ptr_, name) : nullptr;
    }
    [[nodiscard]] void* get_children_vector() const {
        auto fn = vslot<void* (*)(void*)>(layout().get_children_slot);
        return fn ? fn(ptr_) : nullptr;
    }
    [[nodiscard]] ptrdiff_t get_children_count() const {
        auto fn = vslot<ptrdiff_t (*)(void*)>(layout().get_children_count_slot);
        return fn ? fn(ptr_) : 0;
    }
    [[nodiscard]] void* get_parent() const {
        auto fn = vslot<void* (*)(void*)>(layout().get_parent_slot);
        return fn ? fn(ptr_) : nullptr;
    }
    void remove_from_parent() const {
        if (auto fn = vslot<void (*)(void*)>(layout().remove_from_parent_slot)) fn(ptr_);
    }
    void remove_from_parent_and_cleanup(bool cleanup) const {
        if (auto fn = vslot<void (*)(void*, bool)>(layout().remove_with_cleanup_slot)) fn(ptr_, cleanup);
    }
    void remove_child(void* child, bool cleanup) const {
        if (auto fn = vslot<void (*)(void*, void*, bool)>(layout().remove_child_slot)) fn(ptr_, child, cleanup);
    }
    void remove_all_children() const {
        if (auto fn = vslot<void (*)(void*)>(layout().remove_all_children_slot)) fn(ptr_);
    }
    void remove_all_children_with_cleanup(bool cleanup) const {
        if (auto fn = vslot<void (*)(void*, bool)>(layout().remove_all_cleanup_slot)) fn(ptr_, cleanup);
    }
    [[nodiscard]] int get_tag() const {
        auto fn = vslot<int (*)(void*)>(layout().get_tag_slot);
        return fn ? fn(ptr_) : -1;
    }
    void set_tag(int tag) const {
        if (auto fn = vslot<void (*)(void*, int)>(layout().set_tag_slot)) fn(ptr_, tag);
    }
    [[nodiscard]] const GameStdString* get_name() const {
        auto fn = vslot<const GameStdString* (*)(void*)>(layout().get_name_slot);
        return fn ? fn(ptr_) : nullptr;
    }
    void set_name(const GameStdString* name) const {
        if (auto fn = vslot<void (*)(void*, const GameStdString*)>(layout().set_name_slot)) fn(ptr_, name);
    }
    void set_gl_program(void* prog) const {
        if (auto fn = vslot<void (*)(void*, void*)>(layout().set_gl_program_slot)) fn(ptr_, prog);
    }
    [[nodiscard]] bool try_set_gl_program(void* prog) const {
        auto fn = vslot<void (*)(void*, void*)>(layout().set_gl_program_slot);
        if (!fn) return false;
        fn(ptr_, prog);
        return true;
    }
    void set_node_to_parent_transform(const RawMat4& mat) const {
        if (auto fn = vslot<void (*)(void*, const RawMat4&)>(layout().set_node_to_parent_transform_slot)) {
            fn(ptr_, mat);
        }
    }
    [[nodiscard]] RawMat4 get_node_to_world_transform() const {
        auto fn = vslot<RawMat4 (*)(void*)>(layout().get_node_to_world_transform_slot);
        return fn ? fn(ptr_) : RawMat4{};
    }
    [[nodiscard]] uint8_t get_opacity() const {
        auto fn = vslot<uint8_t (*)(void*)>(layout().get_opacity_slot);
        return fn ? fn(ptr_) : 255u;
    }
    [[nodiscard]] uint8_t get_displayed_opacity() const {
        auto fn = vslot<uint8_t (*)(void*)>(layout().get_displayed_opacity_slot);
        return fn ? fn(ptr_) : 255u;
    }
    void set_opacity(uint8_t op) const {
        if (auto fn = vslot<void (*)(void*, uint8_t)>(layout().set_opacity_slot)) fn(ptr_, op);
    }
    [[nodiscard]] bool is_cascade_opacity() const {
        auto fn = vslot<bool (*)(void*)>(layout().is_cascade_opacity_slot);
        return fn ? fn(ptr_) : false;
    }
    void set_cascade_opacity(bool v) const {
        if (auto fn = vslot<void (*)(void*, bool)>(layout().set_cascade_opacity_slot)) fn(ptr_, v);
    }
    [[nodiscard]] const RawColor3B* get_color() const {
        auto fn = vslot<const RawColor3B* (*)(void*)>(layout().get_color_slot);
        return fn ? fn(ptr_) : nullptr;
    }
    [[nodiscard]] const RawColor3B* get_displayed_color() const {
        auto fn = vslot<const RawColor3B* (*)(void*)>(layout().get_displayed_color_slot);
        return fn ? fn(ptr_) : nullptr;
    }
    void set_color(const RawColor3B& c) const {
        if (auto fn = vslot<void (*)(void*, const RawColor3B&)>(layout().set_color_slot)) fn(ptr_, c);
    }
    [[nodiscard]] bool is_cascade_color() const {
        auto fn = vslot<bool (*)(void*)>(layout().is_cascade_color_slot);
        return fn ? fn(ptr_) : false;
    }
    void set_cascade_color(bool v) const {
        if (auto fn = vslot<void (*)(void*, bool)>(layout().set_cascade_color_slot)) fn(ptr_, v);
    }
    void set_camera_mask(uint16_t mask, bool apply_children) const {
        if (auto fn = vslot<void (*)(void*, uint16_t, bool)>(layout().set_camera_mask_slot)) {
            fn(ptr_, mask, apply_children);
        }
    }
    [[nodiscard]] bool init() const {
        auto fn = vslot<bool (*)(void*)>(layout().init_slot);
        return fn ? fn(ptr_) : false;
    }

    // Virtual-getter-first accessors (prefer verified Cocos2d-x vtable getters on live nodes;
    // fall back to profile-driven struct offsets only when vtable/slot is absent in synthetic buffers).
    [[nodiscard]] void* parent() const {
        if (auto fn = vslot<void* (*)(void*)>(layout().get_parent_slot)) return fn(ptr_);
        return parent_field();
    }
    [[nodiscard]] void* children_vector() const {
        if (auto fn = vslot<void* (*)(void*)>(layout().get_children_slot)) return fn(ptr_);
        return children_ptr_field();
    }
    [[nodiscard]] int32_t tag() const {
        if (auto fn = vslot<int (*)(void*)>(layout().get_tag_slot)) return static_cast<int32_t>(fn(ptr_));
        return tag_field();
    }
    [[nodiscard]] const GameStdString* name_c_ptr() const {
        if (auto fn = vslot<const GameStdString* (*)(void*)>(layout().get_name_slot)) return fn(ptr_);
        return name_ptr();
    }
    [[nodiscard]] std::optional<std::string_view> name_view() const {
        if (auto fn = vslot<const GameStdString* (*)(void*)>(layout().get_name_slot)) {
            const auto* gs = fn(ptr_);
            return gs ? detail::read_game_string_view(gs, 0, 256) : std::nullopt;
        }
        return name_field_view();
    }
    [[nodiscard]] RawVec2 position() const {
        auto fx = vslot<float (*)(void*)>(layout().get_position_x_slot);
        auto fy = vslot<float (*)(void*)>(layout().get_position_y_slot);
        if (fx && fy) return RawVec2{fx(ptr_), fy(ptr_)};
        return position_field();
    }
    [[nodiscard]] float scale_x() const {
        if (auto fn = vslot<float (*)(void*)>(layout().get_scale_x_slot)) return fn(ptr_);
        return scale_x_field();
    }
    [[nodiscard]] float scale_y() const {
        if (auto fn = vslot<float (*)(void*)>(layout().get_scale_y_slot)) return fn(ptr_);
        return scale_y_field();
    }
    [[nodiscard]] float scale_z() const {
        if (auto fn = vslot<float (*)(void*)>(layout().get_scale_z_slot)) return fn(ptr_);
        return scale_z_field();
    }
    [[nodiscard]] float skew_x() const {
        if (auto fn = vslot<float (*)(void*)>(layout().get_skew_x_slot)) return fn(ptr_);
        return skew_x_field();
    }
    [[nodiscard]] float skew_y() const {
        if (auto fn = vslot<float (*)(void*)>(layout().get_skew_y_slot)) return fn(ptr_);
        return skew_y_field();
    }
    [[nodiscard]] float rotation() const {
        if (auto fn = vslot<float (*)(void*)>(layout().get_rotation_slot)) return fn(ptr_);
        return rotation_3d().z;
    }
    [[nodiscard]] bool visible() const {
        if (auto fn = vslot<bool (*)(void*)>(layout().is_visible_slot)) return fn(ptr_);
        return visible_field();
    }
    [[nodiscard]] uint8_t opacity() const {
        if (auto fn = vslot<uint8_t (*)(void*)>(layout().get_opacity_slot)) return fn(ptr_);
        return real_opacity_field();
    }
    [[nodiscard]] RawColor3B color() const {
        if (auto fn = vslot<const RawColor3B* (*)(void*)>(layout().get_color_slot)) {
            if (const auto* c = fn(ptr_)) return *c;
        }
        return real_color_field();
    }

private:
    [[nodiscard]] const ResolvedBindings::CocosNodeLayout& layout() const noexcept {
        return bindings().cocos_node;
    }
};

class CocosWidgetView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] bool enabled_field() const noexcept { return read<uint8_t>(wlayout().enabled_offset) != 0; }
    [[nodiscard]] uint8_t ignore_content_adapt_field() const noexcept {
        return read<uint8_t>(wlayout().ignore_content_adapt_offset);
    }
    void set_ignore_content_adapt_field(uint8_t v) const noexcept {
        write<uint8_t>(wlayout().ignore_content_adapt_offset, v);
    }
    [[nodiscard]] float custom_size_width_field() const noexcept {
        return read<float>(wlayout().custom_size_width_offset);
    }
    void set_custom_size_width_field(float w) const noexcept {
        write<float>(wlayout().custom_size_width_offset, w);
    }
    [[nodiscard]] float custom_size_height_field() const noexcept {
        return read<float>(wlayout().custom_size_height_offset);
    }
    void set_custom_size_height_field(float h) const noexcept {
        write<float>(wlayout().custom_size_height_offset, h);
    }
    [[nodiscard]] bool touch_enabled_field() const noexcept { return read<uint8_t>(wlayout().touch_enabled_offset) != 0; }
    [[nodiscard]] bool swallow_touches_field() const noexcept {
        return read<uint8_t>(wlayout().swallow_touches_offset) != 0;
    }
    [[nodiscard]] std::optional<std::string_view> text_font_name_view() const noexcept {
        return detail::read_game_string_view(ptr_, wlayout().text_font_name_offset, 256);
    }
    [[nodiscard]] float text_font_size_field() const noexcept {
        return read<float>(wlayout().text_font_size_offset);
    }
    [[nodiscard]] void* text_label_renderer() const noexcept {
        return read<void*>(wlayout().text_label_renderer_offset);
    }
    [[nodiscard]] int32_t text_type_field() const noexcept {
        return read<int32_t>(wlayout().text_type_offset);
    }
    void set_text_type_field(int32_t type) const noexcept {
        write<int32_t>(wlayout().text_type_offset, type);
    }
    [[nodiscard]] void* button_title_renderer() const noexcept {
        return read<void*>(wlayout().button_title_renderer_offset);
    }

    void set_enabled(bool enabled) const {
        if (auto fn = vslot<void (*)(void*, bool)>(wlayout().set_enabled_slot)) fn(ptr_, enabled);
    }
    void set_touch_enabled(bool enabled) const {
        if (auto fn = vslot<void (*)(void*, bool)>(wlayout().set_touch_enabled_slot)) fn(ptr_, enabled);
    }
    [[nodiscard]] bool is_touch_enabled() const {
        auto fn = vslot<bool (*)(void*)>(wlayout().is_touch_enabled_slot);
        return fn ? fn(ptr_) : false;
    }
    [[nodiscard]] bool touch_enabled() const {
        if (auto fn = vslot<bool (*)(void*)>(wlayout().is_touch_enabled_slot)) return fn(ptr_);
        return touch_enabled_field();
    }
    void set_swallow_touches(bool swallow) const {
        if (auto fn = vslot<void (*)(void*, bool)>(wlayout().set_swallow_touches_slot)) fn(ptr_, swallow);
    }
    [[nodiscard]] bool is_swallow_touches() const {
        auto fn = vslot<bool (*)(void*)>(wlayout().is_swallow_touches_slot);
        return fn ? fn(ptr_) : false;
    }
    [[nodiscard]] void* create_clone_instance() const {
        auto fn = vslot<void* (*)(void*)>(wlayout().create_clone_instance_slot);
        return fn ? fn(ptr_) : nullptr;
    }
    void copy_special_properties(void* model) const {
        if (auto fn = vslot<void (*)(void*, void*)>(wlayout().copy_special_properties_slot)) fn(ptr_, model);
    }

private:
    [[nodiscard]] const ResolvedBindings::CocosWidgetLayout& wlayout() const noexcept {
        return bindings().cocos_widget;
    }
};

class CocosLabelView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    static constexpr int32_t kLabelTypeTtf = 0;
    static constexpr int32_t kLabelTypeStringTexture = 3;

    [[nodiscard]] int32_t current_label_type_field() const noexcept {
        return read<int32_t>(wlayout().label_current_type_offset);
    }
    void set_system_font_size(float size) const {
        if (auto fn = vslot<void (*)(void*, float)>(wlayout().label_set_system_font_size_slot)) {
            fn(ptr_, size);
        }
    }
    void request_system_font_refresh() const {
        if (auto fn = vslot<void (*)(void*)>(wlayout().label_request_system_font_refresh_slot)) {
            fn(ptr_);
        }
    }

private:
    [[nodiscard]] const ResolvedBindings::CocosWidgetLayout& wlayout() const noexcept {
        return bindings().cocos_widget;
    }
};

class CocosLayoutView : public CocosWidgetView {
public:
    using CocosWidgetView::CocosWidgetView;

    void set_clipping_enabled(bool enabled) const {
        if (auto fn = vslot<void (*)(void*, bool)>(llayout().set_clipping_enabled_slot)) fn(ptr_, enabled);
    }
    [[nodiscard]] bool is_clipping_enabled() const {
        auto fn = vslot<bool (*)(void*)>(llayout().is_clipping_enabled_slot);
        return fn ? fn(ptr_) : false;
    }
    void set_layout_type(int32_t type) const {
        if (auto fn = vslot<void (*)(void*, int32_t)>(llayout().set_layout_type_slot)) fn(ptr_, type);
    }
    [[nodiscard]] int32_t get_layout_type() const {
        auto fn = vslot<int32_t (*)(void*)>(llayout().get_layout_type_slot);
        return fn ? fn(ptr_) : 0;
    }
    void force_do_layout() const {
        if (auto fn = vslot<void (*)(void*)>(llayout().force_do_layout_slot)) fn(ptr_);
    }

private:
    [[nodiscard]] const ResolvedBindings::CocosWidgetLayout& llayout() const noexcept {
        return bindings().cocos_widget;
    }
};

class GLViewView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] float surface_width() const noexcept { return read<float>(layout().surface_width_offset); }
    [[nodiscard]] float surface_height() const noexcept { return read<float>(layout().surface_height_offset); }
    [[nodiscard]] float design_width() const noexcept { return read<float>(layout().design_width_offset); }
    [[nodiscard]] float design_height() const noexcept { return read<float>(layout().design_height_offset); }
    [[nodiscard]] float viewport_x() const noexcept { return read<float>(layout().viewport_x_offset); }
    [[nodiscard]] float viewport_y() const noexcept { return read<float>(layout().viewport_y_offset); }
    [[nodiscard]] float viewport_width() const noexcept { return read<float>(layout().viewport_width_offset); }
    [[nodiscard]] float viewport_height() const noexcept { return read<float>(layout().viewport_height_offset); }
    [[nodiscard]] float scale_x() const noexcept { return read<float>(layout().scale_x_offset); }
    [[nodiscard]] float scale_y() const noexcept { return read<float>(layout().scale_y_offset); }
    [[nodiscard]] int32_t resolution_policy() const noexcept { return read<int32_t>(layout().resolution_policy_offset); }

    [[nodiscard]] const RawVec2* get_design_resolution_size() const {
        auto fn = vslot<const RawVec2* (*)(void*)>(layout().get_design_resolution_size_slot);
        return fn ? fn(ptr_) : nullptr;
    }

private:
    [[nodiscard]] const ResolvedBindings::GLViewLayout& layout() const noexcept {
        return bindings().gl_view;
    }
};

class DirectorView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] GLViewView open_gl_view() const noexcept {
        return GLViewView(read<void*>(layout().open_gl_view_offset), bindings());
    }
    [[nodiscard]] void* running_scene() const noexcept { return read<void*>(layout().running_scene_offset); }
    [[nodiscard]] void* next_scene() const noexcept { return read<void*>(layout().next_scene_offset); }
    void set_next_scene(void* s) const noexcept { write<void*>(layout().next_scene_offset, s); }
    [[nodiscard]] uint8_t send_cleanup_to_scene() const noexcept {
        return read<uint8_t>(layout().send_cleanup_to_scene_offset);
    }
    void set_send_cleanup_to_scene(uint8_t v) const noexcept { write<uint8_t>(layout().send_cleanup_to_scene_offset, v); }
    [[nodiscard]] void** scenes_stack_begin() const noexcept {
        return read<void**>(layout().scenes_stack_begin_offset);
    }
    [[nodiscard]] void** scenes_stack_end() const noexcept {
        return read<void**>(layout().scenes_stack_end_offset);
    }
    void set_scenes_stack_end(void** end) const noexcept { write<void**>(layout().scenes_stack_end_offset, end); }

private:
    [[nodiscard]] const ResolvedBindings::DirectorLayout& layout() const noexcept {
        return bindings().director;
    }
};

class CocosDrawNodeView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] int32_t buffer_capacity() const noexcept { return read<int32_t>(dlayout().buffer_capacity_offset); }
    void set_buffer_capacity(int32_t cap) const noexcept { write<int32_t>(dlayout().buffer_capacity_offset, cap); }
    [[nodiscard]] int32_t buffer_count() const noexcept { return read<int32_t>(dlayout().buffer_count_offset); }
    void set_buffer_count(int32_t count) const noexcept { write<int32_t>(dlayout().buffer_count_offset, count); }
    [[nodiscard]] void* buffer_ptr() const noexcept { return read<void*>(dlayout().buffer_ptr_offset); }
    void set_buffer_ptr(void* buf) const noexcept { write<void*>(dlayout().buffer_ptr_offset, buf); }
    [[nodiscard]] uint8_t dirty() const noexcept { return read<uint8_t>(dlayout().dirty_offset); }
    void set_dirty(uint8_t dirty) const noexcept { write<uint8_t>(dlayout().dirty_offset, dirty); }

private:
    [[nodiscard]] const ResolvedBindings::DrawNodeLayout& dlayout() const noexcept {
        return bindings().draw_node;
    }
};

class CocosCameraView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] RawMat4 projection_mat4() const noexcept { return read<RawMat4>(clayout().projection_mat4_offset); }
    [[nodiscard]] RawMat4 view_mat4() const noexcept { return read<RawMat4>(clayout().view_mat4_offset); }
    [[nodiscard]] RawMat4 view_projection_mat4() const noexcept {
        return read<RawMat4>(clayout().view_projection_mat4_offset);
    }
    [[nodiscard]] uint8_t view_projection_dirty() const noexcept {
        return read<uint8_t>(clayout().view_projection_dirty_offset);
    }
    [[nodiscard]] uint16_t camera_flag() const noexcept { return read<uint16_t>(clayout().camera_flag_offset); }

private:
    [[nodiscard]] const ResolvedBindings::CameraLayout& clayout() const noexcept {
        return bindings().camera;
    }
};

class CameraControllerView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] CocosCameraView camera() const noexcept {
        return CocosCameraView(read<void*>(bindings().camera.camera_controller_camera_ptr_offset), bindings());
    }
};

class CocosTouchView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] int32_t id() const noexcept { return read<int32_t>(bindings().gameplay.cocos_touch_id_offset); }
    [[nodiscard]] float point_x() const noexcept { return read<float>(bindings().gameplay.cocos_touch_point_x_offset); }
    [[nodiscard]] float point_y() const noexcept { return read<float>(bindings().gameplay.cocos_touch_point_y_offset); }
};

class CocosSpriteView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] void* quad_ptr() const noexcept { return at<uint8_t>(bindings().gameplay.sprite_quad_offset); }
};

class CocosFileUtilsView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    void purge_cached_entries() const {
        if (auto fn = vslot<void (*)(void*)>(bindings().file_utils.purge_cached_entries_slot)) fn(ptr_);
    }

    template <typename Fn>
    [[nodiscard]] Fn full_path_for_filename_fn() const noexcept {
        return vslot<Fn>(bindings().file_utils.full_path_for_filename_slot);
    }
};

} // namespace ark::bindings
