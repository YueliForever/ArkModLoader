#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "game/views/memory_view.hpp"

namespace ark::bindings {

// Slot 103 tests the visiting camera's mask against the node mask. They are independent.
using CocosVisitFn = void (*)(void* self, void* renderer, const float* parent_transform,
                              uint32_t parent_flags, uint16_t camera_mask);

struct RawVec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct RawVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct RawQuat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

struct RawBlendFunc {
    uint32_t src = 0;
    uint32_t dst = 0;
};

struct RawRect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

struct RawTexParams {
    uint32_t min_filter = 0x2601u; // GL_LINEAR
    uint32_t mag_filter = 0x2601u; // GL_LINEAR
    uint32_t wrap_s = 0x812Fu;     // GL_CLAMP_TO_EDGE
    uint32_t wrap_t = 0x812Fu;     // GL_CLAMP_TO_EDGE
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
static_assert(sizeof(RawQuat) == 16);
static_assert(sizeof(RawBlendFunc) == 8);
static_assert(sizeof(RawColor3B) == 3);
static_assert(sizeof(RawMat4) == 64);

class CocosNodeView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    // Direct field accessors (profile-driven offsets)
#include "generated/views/CocosNodeView.generated.hpp"
    [[nodiscard]] GameStdString* name_ptr() const noexcept { return at<GameStdString>(layout().name_offset); }
    [[nodiscard]] std::optional<std::string_view> name_field_view() const noexcept {
        return detail::read_game_string_view(ptr_, layout().name_offset, 256);
    }
    void set_gl_program_state(void* state) const noexcept { write<void*>(layout().gl_program_state_offset, state); }
    void set_transform_dirty_bits(uint32_t bits) const noexcept {
        const auto off = layout().transform_dirty_offset;
        if (ptr_ && off) write<uint32_t>(off, read<uint32_t>(off) | bits);
    }
    void set_real_opacity_field(uint8_t op) const noexcept { write<uint8_t>(layout().real_opacity_offset, op); }
    void set_real_color_field(const RawColor3B& c) const noexcept { write<RawColor3B>(layout().real_color_offset, c); }
    void set_displayed_opacity_field(uint8_t op) const noexcept { write<uint8_t>(layout().displayed_opacity_offset, op); }
    void set_displayed_color_field(const RawColor3B& c) const noexcept { write<RawColor3B>(layout().displayed_color_offset, c); }
    void set_user_object_field(void* obj) const noexcept {
        if (const auto off = layout().user_object_offset) write<void*>(off, obj);
    }
    void set_position_3d_or_field(const RawVec3& p) const {
        if (auto fn = vslot<void (*)(void*, const RawVec3&)>(layout().set_position_3d_slot)) {
            fn(ptr_, p);
        } else if (ptr_) {
            write<RawVec2>(layout().position_offset, RawVec2{p.x, p.y});
            write<float>(layout().position_z_offset, p.z);
            set_transform_dirty_bits(0x31u);
        }
    }
    void set_rotation_3d_or_field(const RawVec3& r) const {
        if (auto fn = vslot<void (*)(void*, const RawVec3&)>(layout().set_rotation_3d_slot)) {
            fn(ptr_, r);
        } else if (ptr_) {
            write<RawVec3>(layout().rotation_3d_offset, r);
            set_transform_dirty_bits(0x31u);
        }
    }
    void set_scale_x_or_field(float s) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_scale_x_slot)) {
            fn(ptr_, s);
        } else if (ptr_) {
            write<float>(layout().scale_x_offset, s);
            set_transform_dirty_bits(0x31u);
        }
    }
    void set_scale_y_or_field(float s) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_scale_y_slot)) {
            fn(ptr_, s);
        } else if (ptr_) {
            write<float>(layout().scale_y_offset, s);
            set_transform_dirty_bits(0x31u);
        }
    }
    void set_scale_z_or_field(float s) const {
        if (auto fn = vslot<void (*)(void*, float)>(layout().set_scale_z_slot)) {
            fn(ptr_, s);
        } else if (ptr_) {
            write<float>(layout().scale_z_offset, s);
            set_transform_dirty_bits(0x31u);
        }
    }
    [[nodiscard]] bool visible_field() const noexcept { return read<uint8_t>(layout().visible_offset) != 0; }
    void set_visible_field(bool v) const noexcept { write<uint8_t>(layout().visible_offset, v ? 1u : 0u); }
    [[nodiscard]] bool ignore_anchor_point_field() const noexcept {
        return read<uint8_t>(layout().ignore_anchor_point_offset) != 0;
    }
    [[nodiscard]] bool cascade_color_field() const noexcept {
        return read<uint8_t>(layout().cascade_color_offset) != 0;
    }
    [[nodiscard]] bool cascade_opacity_field() const noexcept {
        return read<uint8_t>(layout().cascade_opacity_offset) != 0;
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
    [[nodiscard]] float get_global_z_order() const {
        if (auto fn = vslot<float (*)(void*)>(layout().get_global_z_order_slot)) return fn(ptr_);
        return global_z_order_field();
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
    void set_rotation_quat(const RawQuat& q) const {
        if (auto fn = vslot<void (*)(void*, const RawQuat&)>(layout().set_rotation_quat_slot)) {
            fn(ptr_, q);
        } else if (layout().rotation_quat_offset) {
            write<RawQuat>(layout().rotation_quat_offset, q);
            set_transform_dirty_bits(0x31u);
        }
    }
    [[nodiscard]] RawQuat get_rotation_quat() const noexcept {
        // Cocos returns its non-trivial Quaternion indirectly (x8 on arm64).
        // RawQuat would return in floating-point registers. Read the same field
        // the native getter copies, without calling it with an incompatible ABI.
        return layout().rotation_quat_offset ? rotation_quat() : RawQuat{};
    }
    void set_user_object(void* obj) const {
        if (auto fn = vslot<void (*)(void*, void*)>(layout().set_user_object_slot)) fn(ptr_, obj);
    }
    void update_displayed_opacity(uint8_t parent_opacity) const {
        if (auto fn = vslot<void (*)(void*, uint8_t)>(layout().update_displayed_opacity_slot)) {
            fn(ptr_, parent_opacity);
        } else if (ptr_) {
            const uint8_t real = real_opacity_field();
            write<uint8_t>(layout().displayed_opacity_offset,
                           static_cast<uint8_t>((static_cast<uint32_t>(real) * parent_opacity) / 255u));
        }
    }
    void update_displayed_color(const RawColor3B& parent_color) const {
        if (auto fn = vslot<void (*)(void*, const RawColor3B&)>(layout().update_displayed_color_slot)) {
            fn(ptr_, parent_color);
        } else if (ptr_) {
            const RawColor3B real = real_color_field();
            RawColor3B disp{
                static_cast<uint8_t>((static_cast<uint32_t>(real.r) * parent_color.r) / 255u),
                static_cast<uint8_t>((static_cast<uint32_t>(real.g) * parent_color.g) / 255u),
                static_cast<uint8_t>((static_cast<uint32_t>(real.b) * parent_color.b) / 255u),
            };
            write<RawColor3B>(layout().displayed_color_offset, disp);
        }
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
    void set_gl_program_state_vcall(void* state) const {
        if (auto fn = vslot<void (*)(void*, void*)>(layout().set_gl_program_state_slot)) {
            fn(ptr_, state);
        } else {
            set_gl_program_state(state);
        }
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
    // Cocos2d-x 3.12 ui::Widget bool fields at enabled_offset are contiguous:
    //   +0: _enabled (0x312 Android / 0x2b2 iOS)
    //   +1: _bright  (0x313 / 0x2b3)
    //   +2: _touchEnabled (0x314 / 0x2b4, verified in Widget::setTouchEnabled slot 172)
    // Legacy profile keys `CocosWidgetSlots.SetTouchEnabled` (174) / `IsTouchEnabled` (175) /
    // `SetSwallowTouches` (176) / `IsSwallowTouches` (177) / `TouchEnabledOffset` (0x370) /
    // `SwallowTouchesOffset` (0x371) actually map to `setFlippedX` / `isFlippedX` /
    // `setFlippedY` / `isFlippedY` / `_flippedX` / `_flippedY`.
    [[nodiscard]] bool touch_enabled_field() const noexcept {
        return read<uint8_t>(wlayout().enabled_offset + 2) != 0;
    }
    [[nodiscard]] bool flipped_x_field() const noexcept { return read<uint8_t>(wlayout().touch_enabled_offset) != 0; }
    [[nodiscard]] bool flipped_y_field() const noexcept { return read<uint8_t>(wlayout().swallow_touches_offset) != 0; }
    [[nodiscard]] bool swallow_touches_field() const noexcept {
        return touch_enabled_field();
    }
    [[nodiscard]] std::optional<std::string_view> text_font_name_view() const noexcept {
        return detail::read_game_string_view(ptr_, wlayout().text_font_name_offset, 256);
    }
    [[nodiscard]] float text_font_size_field() const noexcept {
        return read<float>(wlayout().text_font_size_offset);
    }
    void set_text_font_size_field(float size) const noexcept {
        write<float>(wlayout().text_font_size_offset, size);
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
        // Widget::setTouchEnabled(bool) immediately follows Widget::setEnabled(bool) (slot 172).
        if (wlayout().set_enabled_slot > 0) {
            if (auto fn = vslot<void (*)(void*, bool)>(wlayout().set_enabled_slot + 1)) fn(ptr_, enabled);
        }
    }
    [[nodiscard]] bool is_touch_enabled() const {
        return touch_enabled_field();
    }
    [[nodiscard]] bool touch_enabled() const {
        return touch_enabled_field();
    }
    void set_swallow_touches(bool) const {
        // Widget::setSwallowTouches(bool) is non-virtual in Cocos2d-x 3.12; Widget::setTouchEnabled(true)
        // automatically configures `_touchListener->setSwallowTouches(true)`. Never invoke slot 176
        // (`Widget::setFlippedY`) here, as doing so flips widgets and all child labels upside down.
    }
    [[nodiscard]] bool is_swallow_touches() const {
        return touch_enabled_field();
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
    void set_system_font_name(const GameStdString* font_name) const {
        if (auto fn = vslot<void (*)(void*, const GameStdString*)>(wlayout().label_set_system_font_name_slot)) {
            fn(ptr_, font_name);
        }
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
    void set_string(const GameStdString* text) const {
        if (auto fn = vslot<void (*)(void*, const GameStdString*)>(wlayout().label_set_string_slot)) {
            fn(ptr_, text);
        }
    }
    [[nodiscard]] const GameStdString* get_string() const {
        auto fn = vslot<const GameStdString* (*)(void*)>(wlayout().label_get_string_slot);
        return fn ? fn(ptr_) : nullptr;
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

#include "generated/views/GLViewView.generated.hpp"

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
#include "generated/views/DirectorView.generated.hpp"
    void set_next_scene(void* s) const noexcept { write<void*>(layout().next_scene_offset, s); }
    void set_send_cleanup_to_scene(uint8_t v) const noexcept { write<uint8_t>(layout().send_cleanup_to_scene_offset, v); }
    void set_scenes_stack_end(void** end) const noexcept { write<void**>(layout().scenes_stack_end_offset, end); }
    void set_notification_node(void* n) const noexcept { write<void*>(layout().notification_node_offset, n); }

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
    void set_projection_mat4(const RawMat4& m) const noexcept { write<RawMat4>(clayout().projection_mat4_offset, m); }
    [[nodiscard]] RawMat4 view_mat4() const noexcept { return read<RawMat4>(clayout().view_mat4_offset); }
    [[nodiscard]] RawMat4 view_projection_mat4() const noexcept {
        return read<RawMat4>(clayout().view_projection_mat4_offset);
    }
    [[nodiscard]] float field_of_view() const noexcept { return read<float>(clayout().field_of_view_offset); }
    void set_field_of_view(float fov) const noexcept { write<float>(clayout().field_of_view_offset, fov); }
    [[nodiscard]] float aspect_ratio() const noexcept { return read<float>(clayout().aspect_ratio_offset); }
    void set_aspect_ratio(float aspect) const noexcept { write<float>(clayout().aspect_ratio_offset, aspect); }
    [[nodiscard]] float near_plane() const noexcept { return read<float>(clayout().near_plane_offset); }
    void set_near_plane(float near_p) const noexcept { write<float>(clayout().near_plane_offset, near_p); }
    [[nodiscard]] float far_plane() const noexcept { return read<float>(clayout().far_plane_offset); }
    void set_far_plane(float far_p) const noexcept { write<float>(clayout().far_plane_offset, far_p); }
    [[nodiscard]] uint8_t view_projection_dirty() const noexcept {
        return read<uint8_t>(clayout().view_projection_dirty_offset);
    }
    void set_view_projection_dirty(uint8_t v) const noexcept {
        write<uint8_t>(clayout().view_projection_dirty_offset, v);
    }
    [[nodiscard]] uint16_t camera_flag() const noexcept { return read<uint16_t>(clayout().camera_flag_offset); }
    [[nodiscard]] uint8_t frustum_dirty() const noexcept { return read<uint8_t>(clayout().frustum_dirty_offset); }
    void set_frustum_dirty(uint8_t v) const noexcept {
        if (clayout().frustum_dirty_offset) write<uint8_t>(clayout().frustum_dirty_offset, v);
    }

private:
    [[nodiscard]] const ResolvedBindings::CameraLayout& clayout() const noexcept {
        return bindings().camera;
    }
};

class CameraControllerView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] uint8_t automatic_aim() const noexcept {
        const auto off = bindings().camera.camera_controller_auto_aim_offset;
        return off ? read<uint8_t>(off) : 0u;
    }
    void set_automatic_aim(uint8_t v) const noexcept {
        const auto off = bindings().camera.camera_controller_auto_aim_offset;
        if (off) write<uint8_t>(off, v);
    }
    [[nodiscard]] CocosCameraView camera() const noexcept {
        return CocosCameraView(read<void*>(bindings().camera.camera_controller_camera_ptr_offset), bindings());
    }
    [[nodiscard]] CocosCameraView ground_camera() const noexcept { return camera(); }
    [[nodiscard]] CocosCameraView sky_camera() const noexcept {
        const auto off = bindings().camera.camera_controller_sky_camera_ptr_offset;
        return CocosCameraView(off ? read<void*>(off) : nullptr, bindings());
    }
};

class CocosTouchView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

#include "generated/views/CocosTouchView.generated.hpp"
};

struct RawQuadVert {
    float x, y, z;
    uint8_t r, g, b, a;
    float u, v;
};
using RawSpriteQuad = std::array<RawQuadVert, 4>;
static_assert(sizeof(RawQuadVert) == 24, "V3F_C4B_T2F vertex stride");

class CocosSprite3DView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;
    struct MeshVector {
        void** begin;
        void** end;
        void** capacity;
        [[nodiscard]] bool valid() const noexcept {
            const auto start = reinterpret_cast<uintptr_t>(begin);
            const auto stop = reinterpret_cast<uintptr_t>(end);
            return start && stop > start && stop <= reinterpret_cast<uintptr_t>(capacity) &&
                   (stop - start) % sizeof(void*) == 0 && (stop - start) <= 16 * sizeof(void*);
        }
    };
    [[nodiscard]] MeshVector meshes() const noexcept {
        const auto off = bindings().cocos_sprite.sprite3d_meshes_offset;
        return off ? read<MeshVector>(off) : MeshVector{};
    }
    void set_meshes(const MeshVector& meshes) const noexcept {
        const auto off = bindings().cocos_sprite.sprite3d_meshes_offset;
        if (off) write(off, meshes);
    }
};

class CocosSpriteView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] void* quad_ptr() const noexcept { return at<uint8_t>(bindings().gameplay.sprite_quad_offset); }
    // Sprite::draw borrows PolygonInfo::_triangles.verts. Only redirect ordinary quads.
    [[nodiscard]] bool uses_inline_quad() const noexcept {
        const auto off = slayout().triangles_offset;
        return ptr_ && off && bindings().gameplay.sprite_quad_offset &&
               read<void*>(off) == quad_ptr() && read<int32_t>(off + 2 * sizeof(void*)) == 4;
    }
    void set_triangle_vertices(void* vertices) const noexcept {
        const auto off = slayout().triangles_offset;
        if (off) write(off, vertices);
    }
    [[nodiscard]] RawBlendFunc blend_func() const noexcept {
        const auto off = bindings().gameplay.sprite_blend_func_offset;
        return off ? read<RawBlendFunc>(off) : RawBlendFunc{};
    }
    void set_blend_func(const RawBlendFunc& bf) const noexcept {
        const auto off = bindings().gameplay.sprite_blend_func_offset;
        if (off) write<RawBlendFunc>(off, bf);
    }
    void set_blend_func_vcall(const RawBlendFunc& bf) const {
        if (auto fn = vslot<void (*)(void*, const RawBlendFunc&)>(slayout().set_blend_func_slot)) {
            fn(ptr_, bf);
        } else {
            set_blend_func(bf);
        }
    }
    [[nodiscard]] RawBlendFunc get_blend_func_vcall() const {
        if (auto fn = vslot<const RawBlendFunc& (*)(void*)>(slayout().get_blend_func_slot)) {
            return fn(ptr_);
        }
        return blend_func();
    }
    [[nodiscard]] void* texture() const noexcept {
        const auto off = bindings().gameplay.sprite_texture_offset;
        return off ? read<void*>(off) : nullptr;
    }
    void set_texture(void* tex) const noexcept {
        const auto off = bindings().gameplay.sprite_texture_offset;
        if (off) write<void*>(off, tex);
    }
    void set_texture_vcall(void* tex) const {
        if (auto fn = vslot<void (*)(void*, void*)>(slayout().set_texture_slot)) {
            fn(ptr_, tex);
        } else {
            set_texture(tex);
        }
    }
    [[nodiscard]] void* get_texture_vcall() const {
        if (auto fn = vslot<void* (*)(void*)>(slayout().get_texture_slot)) {
            return fn(ptr_);
        }
        return texture();
    }
    void set_texture_rect_vcall(const RawRect& rect) const {
        if (auto fn = vslot<void (*)(void*, const RawRect&)>(slayout().set_texture_rect_slot)) {
            fn(ptr_, rect);
        }
    }
    [[nodiscard]] bool opacity_modify_rgb_field() const noexcept {
        const auto off = slayout().opacity_modify_rgb_offset;
        return off ? (read<uint8_t>(off) != 0) : false;
    }
    [[nodiscard]] bool flipped_x_field() const noexcept {
        const auto off = slayout().flipped_x_offset;
        return off ? (read<uint8_t>(off) != 0) : false;
    }
    [[nodiscard]] bool flipped_y_field() const noexcept {
        const auto off = slayout().flipped_y_offset;
        return off ? (read<uint8_t>(off) != 0) : false;
    }

private:
    [[nodiscard]] const ResolvedBindings::CocosSpriteLayout& slayout() const noexcept {
        return bindings().cocos_sprite;
    }
};

class CocosClippingNodeView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] CocosNodeView stencil() const noexcept {
        const auto off = slayout().clipping_stencil_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] void* stencil_state_manager() const noexcept {
        const auto off = slayout().clipping_stencil_state_mgr_offset;
        return off ? read<void*>(off) : nullptr;
    }
    [[nodiscard]] float alpha_threshold() const noexcept {
        auto* mgr = stencil_state_manager();
        return mgr ? detail::read_mem<float>(mgr, slayout().stencil_mgr_alpha_threshold_offset) : 1.0f;
    }
    void set_alpha_threshold(float v) const noexcept {
        if (auto* mgr = stencil_state_manager()) {
            detail::write_mem<float>(mgr, slayout().stencil_mgr_alpha_threshold_offset, v);
        }
    }
    [[nodiscard]] bool inverted() const noexcept {
        auto* mgr = stencil_state_manager();
        return mgr ? (detail::read_mem<uint8_t>(mgr, slayout().stencil_mgr_inverted_offset) != 0) : false;
    }
    void set_inverted(bool v) const noexcept {
        if (auto* mgr = stencil_state_manager()) {
            detail::write_mem<uint8_t>(mgr, slayout().stencil_mgr_inverted_offset, v ? 1u : 0u);
        }
    }

private:
    [[nodiscard]] const ResolvedBindings::CocosSpriteLayout& slayout() const noexcept {
        return bindings().cocos_sprite;
    }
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
