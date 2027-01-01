#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "game/views/cocos_views.hpp"

namespace ark::bindings {

/**
 * Semantic gameplay constants (non-offset domain dimensions and engine enum values).
 */
struct GameplayConstants {
    static constexpr float kWorldLaneWidth         = 425.0f;
    static constexpr float kWorldTrackHalfWidth    = 850.0f;
    static constexpr float kWorldGroundTouchZMin   = -500.0f;
    static constexpr float kWorldGroundTouchZMax   = 500.0f;
    static constexpr float kWorldArcTapHalfWidth   = 302.0f;
    static constexpr float kWorldArcTapUpHeight    = 250.0f;
    static constexpr float kWorldArcTapDownHeight  = 310.0f;
    static constexpr float kWorldArcHalfWidth      = 190.0f;
    static constexpr float kWorldArcHalfHeight     = 250.0f;

    static constexpr int32_t kJudgeMaxPure         = 0;
    static constexpr int32_t kJudgePure            = 1;
    static constexpr int32_t kJudgeFar             = 2;
    static constexpr int32_t kJudgeLost            = 3;
    static constexpr int32_t kEarlyLateNone        = 0;
    static constexpr int32_t kEarlyLateEarly       = 1;
    static constexpr int32_t kEarlyLateLate        = 2;
};

class NotePositionView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] float x() const noexcept { return read<float>(gl().note_pos_x_offset); }
    void set_x(float v) const noexcept { write<float>(gl().note_pos_x_offset, v); }
    [[nodiscard]] int32_t lane_mode() const noexcept { return read<int32_t>(gl().note_pos_x_offset); }
    void set_lane_mode(int32_t v) const noexcept { write<int32_t>(gl().note_pos_x_offset, v); }
    [[nodiscard]] float y() const noexcept { return read<float>(gl().note_pos_y_offset); }
    void set_y(float v) const noexcept { write<float>(gl().note_pos_y_offset, v); }
    [[nodiscard]] float lane() const noexcept { return read<float>(gl().note_pos_lane_offset); }
    void set_lane(float v) const noexcept { write<float>(gl().note_pos_lane_offset, v); }
    [[nodiscard]] int32_t touch_lane() const noexcept { return read<int32_t>(gl().note_pos_touch_lane_offset); }
    void set_touch_lane(int32_t v) const noexcept { write<int32_t>(gl().note_pos_touch_lane_offset, v); }
    [[nodiscard]] float sky_touch() const noexcept { return read<float>(gl().note_pos_sky_touch_offset); }
    void set_sky_touch(float v) const noexcept { write<float>(gl().note_pos_sky_touch_offset, v); }

    // Native float ground positions use the full four-lane span. Sky X
    // uses a two-lane span even though both are stored in the same field.
    [[nodiscard]] static constexpr float ground_u(float authored_lane) noexcept {
        return (authored_lane - 0.5f) * 0.25f;
    }
    [[nodiscard]] float ground_touch_lane() const noexcept {
        return lane_mode() == 0 ? lane() * 4.0f + 1.5f : static_cast<float>(touch_lane());
    }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class LogicTimingEventView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] int32_t start_ms() const noexcept { return read<int32_t>(gl().logic_timing_event_start_ms_offset); }
    void set_start_ms(int32_t v) const noexcept { write<int32_t>(gl().logic_timing_event_start_ms_offset, v); }
    [[nodiscard]] int32_t end_ms() const noexcept { return read<int32_t>(gl().logic_timing_event_end_ms_offset); }
    void set_end_ms(int32_t v) const noexcept { write<int32_t>(gl().logic_timing_event_end_ms_offset, v); }
    [[nodiscard]] float eff_bpm() const noexcept { return read<float>(gl().logic_timing_event_eff_bpm_offset); }
    void set_eff_bpm(float v) const noexcept { write<float>(gl().logic_timing_event_eff_bpm_offset, v); }
    [[nodiscard]] float beats() const noexcept { return read<float>(gl().logic_timing_event_beats_offset); }
    void set_beats(float v) const noexcept { write<float>(gl().logic_timing_event_beats_offset, v); }
    [[nodiscard]] float raw_bpm() const noexcept { return read<float>(gl().logic_timing_event_raw_bpm_offset); }
    void set_raw_bpm(float v) const noexcept { write<float>(gl().logic_timing_event_raw_bpm_offset, v); }
    [[nodiscard]] float sec_per_beat() const noexcept { return read<float>(gl().logic_timing_event_sec_per_beat_offset); }
    void set_sec_per_beat(float v) const noexcept { write<float>(gl().logic_timing_event_sec_per_beat_offset, v); }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class TimingGroupAttrView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] bool hidden() const noexcept {
        return read<uint8_t>(bindings().gameplay.timing_group_hidden_flag_offset) != 0;
    }
    void set_hidden(bool v) const noexcept {
        write<uint8_t>(bindings().gameplay.timing_group_hidden_flag_offset, v ? 1u : 0u);
    }
    bool restore_render_activity(int32_t chart_ms) const noexcept {
        const auto end_offset = bindings().gameplay.timing_group_render_end_ms_offset;
        if (!ptr_ || !end_offset) return false;
        // GameModel retires the first byte after the group's render deadline.
        const bool active = chart_ms <= read<int32_t>(end_offset);
        const bool reactivated = active && !read<uint8_t>(0);
        write<uint8_t>(0, active ? 1u : 0u);
        return reactivated;
    }
};

class RenderNoteView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] int32_t judge_x() const noexcept { return read<int32_t>(gl().render_note_judge_x_offset); }
    void set_judge_x(int32_t v) const noexcept { write<int32_t>(gl().render_note_judge_x_offset, v); }
    [[nodiscard]] int32_t judge_y() const noexcept { return read<int32_t>(gl().render_note_judge_y_offset); }
    void set_judge_y(int32_t v) const noexcept { write<int32_t>(gl().render_note_judge_y_offset, v); }
    [[nodiscard]] void* logic_note() const {
        if (auto fn = vslot<void* (*)(void*)>(gl().render_note_get_logic_note_slot)) {
            return fn(ptr_);
        }
        return read<void*>(gl().render_note_logic_note_offset);
    }
    [[nodiscard]] CocosSpriteView tap_body_sprite() const noexcept {
        const auto off = gl().render_tap_body_sprite_offset;
        return CocosSpriteView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosSpriteView hold_body_sprite() const noexcept {
        const auto off = gl().render_hold_body_sprite_offset;
        return CocosSpriteView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosNodeView arc_body_node() const noexcept {
        return CocosNodeView(read<void*>(gl().render_arc_body_node_offset), bindings());
    }
    [[nodiscard]] CocosNodeView arc_mesh_child() const noexcept {
        return CocosNodeView(read<void*>(gl().render_arc_mesh_child_offset), bindings());
    }
    [[nodiscard]] CocosNodeView arc_head_node() const noexcept {
        const auto off = gl().render_arc_head_node_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] bool arctap_supports_side() const noexcept {
        return gl().render_arctap_variant_offset && gl().render_arctap_sfx_offset &&
               read<int32_t>(gl().render_arctap_variant_offset) != 1; // special model
    }
    [[nodiscard]] bool arctap_sfx() const noexcept {
        return gl().render_arctap_sfx_offset && read<uint8_t>(gl().render_arctap_sfx_offset) != 0;
    }
    [[nodiscard]] CocosSprite3DView arctap_model() const noexcept {
        return CocosSprite3DView(read<void*>(gl().render_arctap_model_offset), bindings());
    }
    [[nodiscard]] CocosNodeView arc_cap_sprite() const noexcept {
        const auto off = gl().render_arc_cap_sprite_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosNodeView arctap_ground_shadow() const noexcept {
        return CocosNodeView(read<void*>(gl().render_arctap_ground_shadow_offset), bindings());
    }
    [[nodiscard]] bool arctap_maya_hidden() const noexcept {
        return read<uint8_t>(gl().render_arctap_maya_hidden_offset) != 0;
    }
    void set_arctap_maya_hidden(bool v) const noexcept {
        write<uint8_t>(gl().render_arctap_maya_hidden_offset, v ? 1u : 0u);
    }

    [[nodiscard]] void* get_logic_note_vcall() const {
        auto fn = vslot<void* (*)(void*)>(gl().render_note_get_logic_note_slot);
        return fn ? fn(ptr_) : nullptr;
    }
    void update_position_vcall() const {
        if (auto fn = vslot<void (*)(void*)>(gl().render_note_update_pos_slot)) fn(ptr_);
    }
    void update_vcall(int32_t time_ms) const {
        if (auto fn = vslot<void (*)(void*, int32_t)>(gl().render_note_update_slot)) fn(ptr_, time_ms);
    }
    [[nodiscard]] bool try_enable_arc_clip_vcall() const {
        if (!ptr_ || gl().render_arc_enable_clip_slot == 0) return false;
        auto fn = vslot<void (*)(void*)>(gl().render_arc_enable_clip_slot);
        if (!fn) return false;
        fn(ptr_);
        return true;
    }

    void clear_arc_force_clip() const noexcept {
        if (const auto offset = gl().render_arc_force_clip_offset) write<uint8_t>(offset, 0);
    }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class ArcMeshSegmentView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] CocosSpriteView left_face() const noexcept {
        const auto off = gl().arc_segment_left_face_offset;
        return CocosSpriteView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosSpriteView right_face() const noexcept {
        const auto off = gl().arc_segment_right_face_offset;
        return CocosSpriteView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosSpriteView shadow_sprite() const noexcept {
        const auto off = gl().arc_segment_shadow_offset;
        return CocosSpriteView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] void* logic_arc_note() const noexcept {
        const auto off = gl().arc_segment_logic_note_offset;
        return off ? read<void*>(off) : nullptr;
    }
    [[nodiscard]] CocosSpriteView height_indicator() const noexcept {
        const auto off = gl().arc_segment_height_indicator_offset;
        return CocosSpriteView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosSpriteView left_head() const noexcept {
        const auto off = gl().arc_segment_left_head_offset;
        return CocosSpriteView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosSpriteView right_head() const noexcept {
        const auto off = gl().arc_segment_right_head_offset;
        return CocosSpriteView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] std::optional<RawVec3> start_position() const noexcept {
        const auto off = gl().arc_segment_start_position_offset;
        if (!*this || !off) return std::nullopt;
        return read<RawVec3>(off);
    }
    [[nodiscard]] std::optional<RawVec3> end_position() const noexcept {
        const auto off = gl().arc_segment_end_position_offset;
        if (!*this || !off) return std::nullopt;
        return read<RawVec3>(off);
    }
    [[nodiscard]] const float* mesh_vertices_xyz() const noexcept {
        const auto off = gl().arc_segment_mesh_vertices_offset;
        return (*this && off) ? at<float>(off) : nullptr;
    }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class LogicNoteView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] uint8_t missed_flag() const noexcept { return read<uint8_t>(gl().logic_note_missed_flag_offset); }
    void set_missed_flag(uint8_t v) const noexcept { write<uint8_t>(gl().logic_note_missed_flag_offset, v); }
    [[nodiscard]] uint8_t judged_flag() const noexcept { return read<uint8_t>(gl().logic_note_judged_flag_offset); }
    void set_judged_flag(uint8_t v) const noexcept { write<uint8_t>(gl().logic_note_judged_flag_offset, v); }
    [[nodiscard]] int32_t judge_result() const noexcept { return read<int32_t>(gl().logic_note_judge_result_offset); }
    void set_judge_result(int32_t v) const noexcept { write<int32_t>(gl().logic_note_judge_result_offset, v); }
    [[nodiscard]] int32_t timing_group() const noexcept { return read<int32_t>(gl().logic_note_timing_group_offset); }
    void set_timing_group(int32_t v) const noexcept { write<int32_t>(gl().logic_note_timing_group_offset, v); }
    [[nodiscard]] int32_t start_time_ms() const noexcept { return read<int32_t>(gl().logic_note_start_time_ms_offset); }
    void set_start_time_ms(int32_t v) const noexcept { write<int32_t>(gl().logic_note_start_time_ms_offset, v); }
    [[nodiscard]] int32_t end_time_ms() const noexcept { return read<int32_t>(gl().logic_note_end_time_ms_offset); }
    void set_end_time_ms(int32_t v) const noexcept { write<int32_t>(gl().logic_note_end_time_ms_offset, v); }
    [[nodiscard]] NotePositionView start_pos() const noexcept {
        return NotePositionView(read<void*>(gl().logic_note_start_pos_offset), bindings());
    }
    [[nodiscard]] NotePositionView end_pos() const noexcept {
        return NotePositionView(read<void*>(gl().logic_note_end_pos_offset), bindings());
    }
    [[nodiscard]] int32_t progress_z() const noexcept { return read<int32_t>(gl().logic_note_progress_z_offset); }
    void set_progress_z(int32_t v) const noexcept { write<int32_t>(gl().logic_note_progress_z_offset, v); }
    [[nodiscard]] int32_t end_progress_z() const noexcept {
        const auto off = gl().logic_note_end_progress_z_offset;
        return off ? read<int32_t>(off) : progress_z();
    }
    void set_end_progress_z(int32_t v) const noexcept {
        if (const auto off = gl().logic_note_end_progress_z_offset) write<int32_t>(off, v);
    }
    [[nodiscard]] RenderNoteView render_note() const noexcept {
        return RenderNoteView(read<void*>(gl().logic_note_render_note_offset), bindings());
    }
    void set_render_note(void* rn) const noexcept { write<void*>(gl().logic_note_render_note_offset, rn); }
    [[nodiscard]] LogicTimingEventView timing_event() const noexcept {
        return LogicTimingEventView(read<void*>(gl().logic_note_timing_event_offset), bindings());
    }
    void set_timing_event(void* ev) const noexcept { write<void*>(gl().logic_note_timing_event_offset, ev); }
    // Native floor position and group visibility both use this index, including group zero.
    [[nodiscard]] int32_t timing_group_idx() const noexcept {
        return read<int32_t>(gl().logic_note_timing_group_idx_offset);
    }
    void set_timing_group_idx(int32_t v) const noexcept { write<int32_t>(gl().logic_note_timing_group_idx_offset, v); }
    [[nodiscard]] uint8_t active_flag() const noexcept { return read<uint8_t>(gl().logic_note_active_flag_offset); }
    void set_active_flag(uint8_t v) const noexcept { write<uint8_t>(gl().logic_note_active_flag_offset, v); }
    [[nodiscard]] uint8_t group_hidden() const noexcept { return read<uint8_t>(gl().logic_note_group_hidden_offset); }
    void set_group_hidden(uint8_t v) const noexcept { write<uint8_t>(gl().logic_note_group_hidden_offset, v); }
    [[nodiscard]] int32_t note_id() const noexcept { return read<int32_t>(gl().logic_note_id_offset); }
    void set_note_id(int32_t v) const noexcept { write<int32_t>(gl().logic_note_id_offset, v); }

    [[nodiscard]] void* const* tap_connections_begin() const noexcept {
        const auto off = gl().logic_tap_connections_begin_offset;
        return off ? read<void* const*>(off) : nullptr;
    }
    [[nodiscard]] void* const* tap_connections_end() const noexcept {
        const auto off = gl().logic_tap_connections_end_offset;
        return off ? read<void* const*>(off) : nullptr;
    }

    void update_vcall(int32_t time_ms, float floor_pos) const {
        if (auto fn = vslot<void (*)(void*, int32_t, float)>(gl().logic_note_update_slot)) fn(ptr_, time_ms, floor_pos);
    }

protected:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class LogicLongNoteView : public LogicNoteView {
public:
    using LogicNoteView::LogicNoteView;

    [[nodiscard]] uint8_t held_flag0() const noexcept { return read<uint8_t>(gl().logic_long_note_held_flag0_offset); }
    void set_held_flag0(uint8_t v) const noexcept { write<uint8_t>(gl().logic_long_note_held_flag0_offset, v); }
    [[nodiscard]] uint8_t held_flag1() const noexcept { return read<uint8_t>(gl().logic_long_note_held_flag1_offset); }
    void set_held_flag1(uint8_t v) const noexcept { write<uint8_t>(gl().logic_long_note_held_flag1_offset, v); }
    [[nodiscard]] uint8_t ticked_flag() const noexcept { return read<uint8_t>(gl().logic_long_note_ticked_flag_offset); }
    void set_ticked_flag(uint8_t v) const noexcept { write<uint8_t>(gl().logic_long_note_ticked_flag_offset, v); }
    [[nodiscard]] uint8_t hold_touched_flag() const noexcept {
        return read<uint8_t>(gl().logic_hold_touched_flag_offset);
    }
    void set_hold_touched_flag(uint8_t v) const noexcept { write<uint8_t>(gl().logic_hold_touched_flag_offset, v); }
    void clear_started_flag() const noexcept {
        if (const auto offset = gl().logic_arc_started_offset) write<uint8_t>(offset, 0);
    }

    [[nodiscard]] uint8_t* judge_points_begin() const noexcept {
        return read<uint8_t*>(gl().logic_long_note_judge_pts_begin_offset);
    }
    [[nodiscard]] uint8_t* judge_points_end() const noexcept {
        return read<uint8_t*>(gl().logic_long_note_judge_pts_end_offset);
    }
    [[nodiscard]] size_t judge_point_stride() const noexcept { return gl().logic_long_note_judge_pt_stride; }
    [[nodiscard]] size_t judge_point_count() const noexcept {
        const auto* b = judge_points_begin();
        const auto* e = judge_points_end();
        const size_t stride = judge_point_stride();
        if (!b || !e || e <= b || stride == 0) return 0;
        return static_cast<size_t>(e - b) / stride;
    }
    [[nodiscard]] int32_t judge_point_time(size_t index) const noexcept {
        const auto* b = judge_points_begin();
        if (!b || index >= judge_point_count()) return 0;
        return detail::read_mem<int32_t>(b + index * judge_point_stride(), gl().logic_long_note_judge_pt_time_offset);
    }
    [[nodiscard]] uint8_t judge_point_judged(size_t index) const noexcept {
        const auto* b = judge_points_begin();
        if (!b || index >= judge_point_count()) return 0;
        return detail::read_mem<uint8_t>(b + index * judge_point_stride(), gl().logic_long_note_judge_pt_judged_offset);
    }
    void set_judge_point_judged(size_t index, uint8_t v) const noexcept {
        auto* b = judge_points_begin();
        if (!b || index >= judge_point_count()) return;
        detail::write_mem<uint8_t>(b + index * judge_point_stride(), gl().logic_long_note_judge_pt_judged_offset, v);
    }

    [[nodiscard]] bool try_on_held_vcall(void* touch, int32_t time_ms) const {
        auto fn = vslot<void (*)(void*, void*, int32_t)>(gl().logic_long_note_on_held_slot);
        if (!fn) return false;
        fn(ptr_, touch, time_ms);
        return true;
    }
};

class LogicArcGroupView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] uint8_t lock_flag0() const noexcept { return read<uint8_t>(gl().logic_arc_group_lock_flag0_offset); }
    void set_lock_flag0(uint8_t v) const noexcept { write<uint8_t>(gl().logic_arc_group_lock_flag0_offset, v); }
    [[nodiscard]] uint8_t lock_flag1() const noexcept { return read<uint8_t>(gl().logic_arc_group_lock_flag1_offset); }
    void set_lock_flag1(uint8_t v) const noexcept { write<uint8_t>(gl().logic_arc_group_lock_flag1_offset, v); }
    [[nodiscard]] uint8_t lock_flag2() const noexcept { return read<uint8_t>(gl().logic_arc_group_lock_flag2_offset); }
    void set_lock_flag2(uint8_t v) const noexcept { write<uint8_t>(gl().logic_arc_group_lock_flag2_offset, v); }
    [[nodiscard]] float lock_expire_ms_f() const noexcept {
        return read<float>(gl().logic_arc_group_lock_expire_ms_offset);
    }
    void set_lock_expire_ms_f(float v) const noexcept { write<float>(gl().logic_arc_group_lock_expire_ms_offset, v); }
    void reset_lock() const noexcept {
        set_lock_flag0(0);
        set_lock_flag1(0);
        set_lock_flag2(0);
        set_lock_expire_ms_f(0.0f);
    }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class LogicColorView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] int32_t color_id() const noexcept {
        const auto off = bindings().gameplay.arc_color_state_id_offset;
        return ptr_ && off ? read<int32_t>(off) : 0;
    }
    void set_color_id(int32_t id) const noexcept {
        const auto off = bindings().gameplay.arc_color_state_id_offset;
        if (ptr_ && off) write<int32_t>(off, id);
    }
    [[nodiscard]] int32_t touch_owner() const noexcept {
        const auto offset = bindings().gameplay.arc_color_touch_owner_offset;
        return ptr_ && offset ? read<int32_t>(offset) : -1;
    }
    void clear_red_tint() const noexcept {
        const auto& gl = bindings().gameplay;
        if (gl.arc_color_state_red_timer_offset) write<int32_t>(gl.arc_color_state_red_timer_offset, -1);
        if (gl.arc_color_state_red_start_offset) write<int32_t>(gl.arc_color_state_red_start_offset, -1);
    }
    void reset_contact_state() const noexcept {
        const auto& gl = bindings().gameplay;
        if (gl.arc_color_touch_claimed_offset) write<uint8_t>(gl.arc_color_touch_claimed_offset, 0);
        if (gl.arc_color_release_time_offset) write<int32_t>(gl.arc_color_release_time_offset, -1);
        if (gl.logic_color_touched_frame_offset) write<uint8_t>(gl.logic_color_touched_frame_offset, 0);
        if (gl.logic_color_conflict_flag_offset) write<uint8_t>(gl.logic_color_conflict_flag_offset, 0);
        clear_red_tint();
    }
};

class LogicArcNoteView : public LogicLongNoteView {
public:
    using LogicLongNoteView::LogicLongNoteView;

    [[nodiscard]] int32_t void_type() const noexcept { return read<int32_t>(gl().logic_arc_void_type_offset); }
    void set_void_type(int32_t v) const noexcept { write<int32_t>(gl().logic_arc_void_type_offset, v); }
    [[nodiscard]] float start_y_factor() const noexcept { return read<float>(gl().logic_arc_start_y_factor_offset); }
    void set_start_y_factor(float v) const noexcept { write<float>(gl().logic_arc_start_y_factor_offset, v); }
    [[nodiscard]] float end_y_factor() const noexcept { return read<float>(gl().logic_arc_end_y_factor_offset); }
    void set_end_y_factor(float v) const noexcept { write<float>(gl().logic_arc_end_y_factor_offset, v); }
    [[nodiscard]] RawVec2 touch_point() const noexcept { return read<RawVec2>(gl().logic_arc_touch_point_offset); }
    void set_touch_point(RawVec2 v) const noexcept { write<RawVec2>(gl().logic_arc_touch_point_offset, v); }
    [[nodiscard]] LogicArcGroupView arc_group() const noexcept {
        return LogicArcGroupView(read<void*>(gl().logic_arc_group_ptr_offset), bindings());
    }
    [[nodiscard]] void* color_state() const noexcept { return read<void*>(gl().logic_arc_color_state_offset); }
    void clear_color_red_tint() const noexcept {
        LogicColorView(color_state(), bindings()).clear_red_tint();
    }
    void reset_advance_flags() const noexcept {
        clear_started_flag();
        if (const auto offset = gl().logic_arc_end_handled_offset) write<uint8_t>(offset, 0);
    }
    [[nodiscard]] void* const* arctaps_begin() const noexcept {
        return read<void* const*>(gl().logic_arc_arctaps_begin_offset);
    }
    [[nodiscard]] void* const* arctaps_end() const noexcept {
        return read<void* const*>(gl().logic_arc_arctaps_end_offset);
    }
    [[nodiscard]] int32_t color() const noexcept { return read<int32_t>(gl().logic_arc_color_offset); }
    void set_color(int32_t v) const noexcept { write<int32_t>(gl().logic_arc_color_offset, v); }
};

class LogicArcTapNoteView : public LogicNoteView {
public:
    using LogicNoteView::LogicNoteView;

    [[nodiscard]] RawVec3 world_pos() const noexcept { return read<RawVec3>(gl().logic_arctap_world_pos_offset); }
    void set_world_pos(RawVec3 v) const noexcept { write<RawVec3>(gl().logic_arctap_world_pos_offset, v); }
    [[nodiscard]] void* parent_arc() const noexcept {
        const auto off = gl().logic_arctap_parent_arc_offset;
        return off ? read<void*>(off) : nullptr;
    }

    // Native ArcTap X is relative to its carrier. Interpolation on an
    // instantaneous arc can produce NaN for all three coordinates.
    [[nodiscard]] std::optional<RawVec2> local_center() const noexcept {
        const auto pos = world_pos();
        RawVec2 center{pos.x, pos.y};
        if (!std::isfinite(center.x) || !std::isfinite(center.y)) {
            const LogicArcNoteView arc(parent_arc(), bindings());
            if (!arc || arc.start_time_ms() != arc.end_time_ms()) return std::nullopt;
            if (!std::isfinite(center.x)) center.x = 0.0f;
            if (!std::isfinite(center.y)) center.y = 100.0f + 450.0f * arc.start_y_factor();
            if (!std::isfinite(center.y)) return std::nullopt;
        }
        return center;
    }

    [[nodiscard]] std::optional<RawVec2> judge_center() const noexcept {
        const LogicArcNoteView arc(parent_arc(), bindings());
        if (!arc || !arc.start_pos()) return std::nullopt;
        auto center = local_center();
        if (!center) return std::nullopt;
        center->x += std::trunc(850.0f * arc.start_pos().sky_touch() - 425.0f);
        if (!std::isfinite(center->x)) return std::nullopt;
        return center;
    }
};

class LogicCameraControlView : public LogicNoteView {
public:
    using LogicNoteView::LogicNoteView;

    [[nodiscard]] int32_t duration_ms() const noexcept {
        return read<int32_t>(gl().logic_camera_control_dur_ms_offset);
    }
    void set_duration_ms(int32_t v) const noexcept {
        write<int32_t>(gl().logic_camera_control_dur_ms_offset, v);
    }
};

class LogicSceneControlView : public LogicNoteView {
public:
    using LogicNoteView::LogicNoteView;

    [[nodiscard]] int32_t control_type() const noexcept { return read<int32_t>(gl().logic_scene_control_type_offset); }
    [[nodiscard]] float param1() const noexcept { return read<float>(gl().logic_scene_control_param1_offset); }
    void set_param1(float v) const noexcept { write<float>(gl().logic_scene_control_param1_offset, v); }
    [[nodiscard]] int32_t param2() const noexcept { return read<int32_t>(gl().logic_scene_control_param2_offset); }
};

class LogicChartView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] GameStdString* song_id_ptr() const noexcept {
        return read<GameStdString*>(gl().logic_chart_song_id_ptr_offset);
    }
    [[nodiscard]] void** all_notes_begin() const noexcept {
        return read<void**>(gl().logic_chart_all_notes_begin_offset);
    }
    [[nodiscard]] void** all_notes_end() const noexcept {
        return read<void**>(gl().logic_chart_all_notes_end_offset);
    }
    [[nodiscard]] void** timing_vecs_begin() const noexcept {
        return read<void**>(gl().logic_chart_timing_vecs_begin_offset);
    }
    [[nodiscard]] void** timing_vecs_end() const noexcept {
        return read<void**>(gl().logic_chart_timing_vecs_end_offset);
    }
    [[nodiscard]] void** timing_groups_begin() const noexcept {
        return read<void**>(gl().logic_chart_timing_grp_begin_offset);
    }
    [[nodiscard]] void** timing_groups_end() const noexcept {
        return read<void**>(gl().logic_chart_timing_grp_end_offset);
    }
    [[nodiscard]] void** arc_colors_begin() const noexcept {
        return read<void**>(gl().logic_chart_arc_groups_begin_offset);
    }
    [[nodiscard]] void** arc_colors_end() const noexcept {
        return read<void**>(gl().logic_chart_arc_groups_end_offset);
    }
    [[nodiscard]] int32_t max_note_ms() const noexcept { return read<int32_t>(gl().logic_chart_max_note_ms_offset); }
    void set_max_note_ms(int32_t v) const noexcept { write<int32_t>(gl().logic_chart_max_note_ms_offset, v); }
    [[nodiscard]] int32_t audio_offset() const noexcept { return read<int32_t>(gl().logic_chart_audio_offset_offset); }
    void set_audio_offset(int32_t v) const noexcept { write<int32_t>(gl().logic_chart_audio_offset_offset, v); }
    [[nodiscard]] float timing_density() const noexcept { return read<float>(gl().logic_chart_timing_density_offset); }
    void set_timing_density(float v) const noexcept { write<float>(gl().logic_chart_timing_density_offset, v); }
    [[nodiscard]] bool is_mirror() const noexcept { return read<uint8_t>(gl().logic_chart_is_mirror_offset) != 0; }
    void set_is_mirror(bool v) const noexcept { write<uint8_t>(gl().logic_chart_is_mirror_offset, v ? 1u : 0u); }
    [[nodiscard]] uint8_t custom_mirror_map_flag() const noexcept {
        return read<uint8_t>(gl().logic_chart_custom_mirror_map_flag_offset);
    }
    void set_custom_mirror_map_flag(uint8_t v) const noexcept {
        write<uint8_t>(gl().logic_chart_custom_mirror_map_flag_offset, v);
    }
    [[nodiscard]] float note_speed() const noexcept { return read<float>(gl().logic_chart_note_speed_offset); }
    void set_note_speed(float v) const noexcept { write<float>(gl().logic_chart_note_speed_offset, v); }
    [[nodiscard]] float scroll_factor() const noexcept { return read<float>(gl().logic_chart_scroll_factor_offset); }
    void set_scroll_factor(float v) const noexcept { write<float>(gl().logic_chart_scroll_factor_offset, v); }
    [[nodiscard]] uint8_t sky_input_flip() const noexcept {
        return read<uint8_t>(gl().logic_chart_sky_input_flip_offset);
    }
    void set_sky_input_flip(uint8_t v) const noexcept { write<uint8_t>(gl().logic_chart_sky_input_flip_offset, v); }
    [[nodiscard]] uint8_t preserve_extra_arc_color() const noexcept {
        return read<uint8_t>(gl().logic_chart_preserve_extra_arc_color_offset);
    }
    void set_preserve_extra_arc_color(uint8_t v) const noexcept {
        write<uint8_t>(gl().logic_chart_preserve_extra_arc_color_offset, v);
    }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class GameTimelineView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] int32_t start_mono_ms() const noexcept { return read<int32_t>(gl().timeline_start_mono_ms_offset); }
    void set_start_mono_ms(int32_t v) const noexcept { write<int32_t>(gl().timeline_start_mono_ms_offset, v); }
    [[nodiscard]] int32_t override_ms() const noexcept { return read<int32_t>(gl().timeline_override_ms_offset); }
    void set_override_ms(int32_t v) const noexcept { write<int32_t>(gl().timeline_override_ms_offset, v); }
    [[nodiscard]] int32_t paused_time_base() const noexcept {
        return read<int32_t>(gl().timeline_paused_time_base_offset);
    }
    void set_paused_time_base(int32_t v) const noexcept { write<int32_t>(gl().timeline_paused_time_base_offset, v); }
    [[nodiscard]] int32_t audio_offset_ms() const noexcept {
        return read<int32_t>(gl().timeline_audio_offset_ms_offset);
    }
    void set_audio_offset_ms(int32_t v) const noexcept { write<int32_t>(gl().timeline_audio_offset_ms_offset, v); }
    [[nodiscard]] uint8_t use_override() const noexcept { return read<uint8_t>(gl().timeline_use_override_offset); }
    void set_use_override(uint8_t v) const noexcept { write<uint8_t>(gl().timeline_use_override_offset, v); }
    [[nodiscard]] uint8_t audio_started() const noexcept { return read<uint8_t>(gl().timeline_audio_started_offset); }
    void set_audio_started(uint8_t v) const noexcept { write<uint8_t>(gl().timeline_audio_started_offset, v); }
    [[nodiscard]] std::optional<int32_t> music_start_offset() const noexcept {
        if (!*this || gl().timeline_music_start_offset == 0) return std::nullopt;
        return read<int32_t>(gl().timeline_music_start_offset);
    }
    [[nodiscard]] int32_t raw_audio_ms() const noexcept { return read<int32_t>(gl().timeline_raw_audio_ms_offset); }
    void set_raw_audio_ms(int32_t v) const noexcept { write<int32_t>(gl().timeline_raw_audio_ms_offset, v); }
    [[nodiscard]] int32_t audio_start_chart_ms() const noexcept {
        return read<int32_t>(gl().timeline_audio_start_chart_ms_offset);
    }
    void set_audio_start_chart_ms(int32_t v) const noexcept {
        write<int32_t>(gl().timeline_audio_start_chart_ms_offset, v);
    }

    // Clock fields (GameplayTimelineOffsets)
    [[nodiscard]] int32_t clock_origin() const noexcept { return read<int32_t>(gl().clock_origin_offset); }
    void set_clock_origin(int32_t v) const noexcept { write<int32_t>(gl().clock_origin_offset, v); }
    [[nodiscard]] int32_t clock_current() const noexcept { return read<int32_t>(gl().clock_current_offset); }
    void set_clock_current(int32_t v) const noexcept { write<int32_t>(gl().clock_current_offset, v); }
    [[nodiscard]] int32_t clock_reference() const noexcept { return read<int32_t>(gl().clock_reference_offset); }
    void set_clock_reference(int32_t v) const noexcept { write<int32_t>(gl().clock_reference_offset, v); }
    [[nodiscard]] int32_t clock_offset() const noexcept { return read<int32_t>(gl().clock_offset_field); }
    void set_clock_offset(int32_t v) const noexcept { write<int32_t>(gl().clock_offset_field, v); }
    [[nodiscard]] uint8_t clock_frozen() const noexcept { return read<uint8_t>(gl().clock_frozen_offset); }
    void set_clock_frozen(uint8_t v) const noexcept { write<uint8_t>(gl().clock_frozen_offset, v); }
    [[nodiscard]] uint8_t clock_arrived() const noexcept { return read<uint8_t>(gl().clock_arrived_offset); }
    void set_clock_arrived(uint8_t v) const noexcept { write<uint8_t>(gl().clock_arrived_offset, v); }
    [[nodiscard]] int32_t clock_seek() const noexcept { return read<int32_t>(gl().clock_seek_offset); }
    void set_clock_seek(int32_t v) const noexcept { write<int32_t>(gl().clock_seek_offset, v); }

    [[nodiscard]] int32_t effective_time_ms() const noexcept {
        const int32_t audio_off = audio_offset_ms();
        if (use_override() != 0) {
            return override_ms() - audio_off;
        }
        const int32_t raw_ms = raw_audio_ms();
        return raw_ms - audio_off + (raw_ms <= 0 ? -3000 : 0);
    }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class ScoreStateView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] int32_t max_combo() const noexcept { return read<int32_t>(gl().score_state_max_combo_offset); }
    void set_max_combo(int32_t v) const noexcept { write<int32_t>(gl().score_state_max_combo_offset, v); }
    [[nodiscard]] int32_t score() const noexcept { return read<int32_t>(gl().score_state_score_offset); }
    void set_score(int32_t v) const noexcept { write<int32_t>(gl().score_state_score_offset, v); }
    [[nodiscard]] int32_t score_shadow() const noexcept { return read<int32_t>(gl().score_state_score_shadow_offset); }
    void set_score_shadow(int32_t v) const noexcept { write<int32_t>(gl().score_state_score_shadow_offset, v); }
    [[nodiscard]] void* active_lifebar_state() const noexcept {
        const auto& layout = gl();
        if (layout.score_state_lifebar_vec_begin_offset == 0 ||
            layout.score_state_lifebar_vec_end_offset == 0) {
            return nullptr;
        }
        auto* const* begin = read<void* const*>(layout.score_state_lifebar_vec_begin_offset);
        auto* const* end = read<void* const*>(layout.score_state_lifebar_vec_end_offset);
        if (!begin || !end || end <= begin) return nullptr;
        const size_t count = static_cast<size_t>(end - begin);
        const int32_t raw_idx = layout.score_state_lifebar_active_idx_offset != 0
                                    ? read<int32_t>(layout.score_state_lifebar_active_idx_offset)
                                    : 0;
        const size_t idx = (raw_idx >= 0 && static_cast<size_t>(raw_idx) < count)
                               ? static_cast<size_t>(raw_idx)
                               : 0u;
        return begin[idx];
    }

    [[nodiscard]] float hp() const noexcept {
        const auto& layout = gl();
        if (layout.score_state_lifebar_vec_begin_offset != 0 && layout.lifebar_state_hp_offset != 0) {
            void* lb = active_lifebar_state();
            if (!lb) return 0.0f;
            return detail::read_mem<float>(lb, layout.lifebar_state_hp_offset);
        }
        return read<float>(layout.score_state_hp_offset);
    }
    void set_hp(float v) const noexcept {
        const auto& layout = gl();
        if (layout.score_state_lifebar_vec_begin_offset != 0 && layout.lifebar_state_hp_offset != 0) {
            if (void* lb = active_lifebar_state()) {
                detail::write_mem<float>(lb, layout.lifebar_state_hp_offset, v);
            }
            return;
        }
        write<float>(layout.score_state_hp_offset, v);
    }
    [[nodiscard]] float initial_hp() const noexcept {
        const auto& layout = gl();
        if (layout.score_state_lifebar_vec_begin_offset != 0 && layout.lifebar_state_initial_hp_offset != 0) {
            void* lb = active_lifebar_state();
            if (!lb) return 0.0f;
            return detail::read_mem<float>(lb, layout.lifebar_state_initial_hp_offset);
        }
        return read<float>(layout.score_state_initial_hp_offset);
    }
    void set_initial_hp(float v) const noexcept {
        const auto& layout = gl();
        if (layout.score_state_lifebar_vec_begin_offset != 0 && layout.lifebar_state_initial_hp_offset != 0) {
            if (void* lb = active_lifebar_state()) {
                detail::write_mem<float>(lb, layout.lifebar_state_initial_hp_offset, v);
            }
            return;
        }
        write<float>(layout.score_state_initial_hp_offset, v);
    }
    [[nodiscard]] int32_t combo() const noexcept { return read<int32_t>(gl().score_state_combo_offset); }
    void set_combo(int32_t v) const noexcept { write<int32_t>(gl().score_state_combo_offset, v); }
    [[nodiscard]] int32_t max_pure() const noexcept { return read<int32_t>(gl().score_state_max_pure_offset); }
    void set_max_pure(int32_t v) const noexcept { write<int32_t>(gl().score_state_max_pure_offset, v); }
    [[nodiscard]] int32_t pure() const noexcept { return read<int32_t>(gl().score_state_pure_offset); }
    void set_pure(int32_t v) const noexcept { write<int32_t>(gl().score_state_pure_offset, v); }
    [[nodiscard]] int32_t far() const noexcept { return read<int32_t>(gl().score_state_far_offset); }
    void set_far(int32_t v) const noexcept { write<int32_t>(gl().score_state_far_offset, v); }
    [[nodiscard]] int32_t lost() const noexcept { return read<int32_t>(gl().score_state_lost_offset); }
    void set_lost(int32_t v) const noexcept { write<int32_t>(gl().score_state_lost_offset, v); }
    [[nodiscard]] int32_t max_pure_shadow() const noexcept {
        return read<int32_t>(gl().score_state_max_pure_shadow_offset);
    }
    void set_max_pure_shadow(int32_t v) const noexcept { write<int32_t>(gl().score_state_max_pure_shadow_offset, v); }
    [[nodiscard]] int32_t pure_shadow() const noexcept { return read<int32_t>(gl().score_state_pure_shadow_offset); }
    void set_pure_shadow(int32_t v) const noexcept { write<int32_t>(gl().score_state_pure_shadow_offset, v); }
    [[nodiscard]] int32_t far_shadow() const noexcept { return read<int32_t>(gl().score_state_far_shadow_offset); }
    void set_far_shadow(int32_t v) const noexcept { write<int32_t>(gl().score_state_far_shadow_offset, v); }
    void set_lost_shadow(int32_t v) const noexcept { write<int32_t>(gl().score_state_lost_shadow_offset, v); }
    [[nodiscard]] int32_t far_late() const noexcept { return read<int32_t>(gl().score_state_far_late_offset); }
    void set_far_late(int32_t v) const noexcept { write<int32_t>(gl().score_state_far_late_offset, v); }
    [[nodiscard]] int32_t far_early() const noexcept { return read<int32_t>(gl().score_state_far_early_offset); }
    void set_far_early(int32_t v) const noexcept { write<int32_t>(gl().score_state_far_early_offset, v); }
    [[nodiscard]] int32_t pure_late() const noexcept { return read<int32_t>(gl().score_state_pure_late_offset); }
    void set_pure_late(int32_t v) const noexcept { write<int32_t>(gl().score_state_pure_late_offset, v); }
    [[nodiscard]] int32_t pure_early() const noexcept { return read<int32_t>(gl().score_state_pure_early_offset); }
    void set_pure_early(int32_t v) const noexcept { write<int32_t>(gl().score_state_pure_early_offset, v); }
    [[nodiscard]] void* final_score_ptr() const noexcept {
        return read<void*>(gl().score_state_final_score_ptr_offset);
    }
    void set_final_score_ptr(void* p) const noexcept { write<void*>(gl().score_state_final_score_ptr_offset, p); }
    [[nodiscard]] int32_t partner_combo_triggers() const noexcept {
        return read<int32_t>(gl().score_state_partner_combo_trig_offset);
    }
    void set_partner_combo_triggers(int32_t v) const noexcept {
        write<int32_t>(gl().score_state_partner_combo_trig_offset, v);
    }
    [[nodiscard]] int32_t delta_sum() const noexcept { return read<int32_t>(gl().score_state_delta_sum_offset); }
    void set_delta_sum(int32_t v) const noexcept { write<int32_t>(gl().score_state_delta_sum_offset, v); }
    [[nodiscard]] int32_t timed_count() const noexcept { return read<int32_t>(gl().score_state_timed_count_offset); }
    void set_timed_count(int32_t v) const noexcept { write<int32_t>(gl().score_state_timed_count_offset, v); }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class ActiveTouchRecordView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] CocosTouchView touch() const noexcept {
        return CocosTouchView(read<void*>(bindings().gameplay.game_active_touch_ptr_offset), bindings());
    }
#include "generated/views/ActiveTouchRecordView.generated.hpp"
    void set_alive(uint8_t v) const noexcept {
        write<uint8_t>(bindings().gameplay.game_active_touch_alive_offset, v);
    }
};

class GameModelView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] CameraControllerView camera_controller() const noexcept {
        return CameraControllerView(read<void*>(gl().game_camera_controller_offset), bindings());
    }
    [[nodiscard]] LogicChartView logic_chart() const noexcept {
        return LogicChartView(read<void*>(gl().game_logic_chart_offset), bindings());
    }
    [[nodiscard]] GameTimelineView timeline() const noexcept {
        return GameTimelineView(read<void*>(gl().game_timeline_offset), bindings());
    }
    [[nodiscard]] ScoreStateView score_state() const noexcept {
        return ScoreStateView(read<void*>(gl().game_state_offset), bindings());
    }
    [[nodiscard]] void* delegate() const noexcept { return read<void*>(gl().game_delegate_offset); }
    void set_delegate(void* d) const noexcept { write<void*>(gl().game_delegate_offset, d); }
    void notify_note_judged(void* logic_note, int32_t judge_type, int32_t early_late) const {
        void* d = delegate();
        if (!d) return;
        if (auto fn = detail::vslot_fn<void (*)(void*, void*, int32_t, int32_t)>(
                d, gl().model_delegate_note_judged_slot)) {
            fn(d, logic_note, judge_type, early_late);
        }
    }
    void notify_note_missed(void* logic_note) const {
        void* d = delegate();
        if (!d) return;
        if (auto fn = detail::vslot_fn<void (*)(void*, void*)>(
                d, gl().model_delegate_note_missed_slot)) {
            fn(d, logic_note);
        }
    }

    [[nodiscard]] float current_effective_bpm() const noexcept {
        return read<float>(gl().game_current_effective_bpm_offset);
    }
    void set_current_effective_bpm(float v) const noexcept { write<float>(gl().game_current_effective_bpm_offset, v); }
    [[nodiscard]] float current_raw_bpm() const noexcept { return read<float>(gl().game_current_raw_bpm_offset); }
    void set_current_raw_bpm(float v) const noexcept { write<float>(gl().game_current_raw_bpm_offset, v); }

    [[nodiscard]] int32_t enwiden_cam_start_ms() const noexcept {
        return read<int32_t>(gl().game_enwiden_cam_start_ms_offset);
    }
    void set_enwiden_cam_start_ms(int32_t v) const noexcept { write<int32_t>(gl().game_enwiden_cam_start_ms_offset, v); }
    [[nodiscard]] int32_t enwiden_cam_enable() const noexcept {
        return read<int32_t>(gl().game_enwiden_cam_enable_offset);
    }
    void set_enwiden_cam_enable(int32_t v) const noexcept { write<int32_t>(gl().game_enwiden_cam_enable_offset, v); }
    [[nodiscard]] float enwiden_cam_dur_ms() const noexcept {
        return read<float>(gl().game_enwiden_cam_dur_ms_offset);
    }
    void set_enwiden_cam_dur_ms(float v) const noexcept { write<float>(gl().game_enwiden_cam_dur_ms_offset, v); }
    [[nodiscard]] float enwiden_cam_factor() const noexcept {
        return read<float>(gl().game_enwiden_cam_factor_offset);
    }
    void set_enwiden_cam_factor(float v) const noexcept { write<float>(gl().game_enwiden_cam_factor_offset, v); }
    [[nodiscard]] float enwiden_cam_prev_factor() const noexcept {
        return read<float>(gl().game_enwiden_cam_prev_factor_offset);
    }
    void set_enwiden_cam_prev_factor(float v) const noexcept {
        write<float>(gl().game_enwiden_cam_prev_factor_offset, v);
    }

    [[nodiscard]] int32_t enwiden_lane_start_ms() const noexcept {
        return read<int32_t>(gl().game_enwiden_lane_start_ms_offset);
    }
    void set_enwiden_lane_start_ms(int32_t v) const noexcept {
        write<int32_t>(gl().game_enwiden_lane_start_ms_offset, v);
    }
    [[nodiscard]] int32_t enwiden_lane_enable() const noexcept {
        return read<int32_t>(gl().game_enwiden_lane_enable_offset);
    }
    void set_enwiden_lane_enable(int32_t v) const noexcept { write<int32_t>(gl().game_enwiden_lane_enable_offset, v); }
    [[nodiscard]] float enwiden_lane_dur_ms() const noexcept {
        return read<float>(gl().game_enwiden_lane_dur_ms_offset);
    }
    void set_enwiden_lane_dur_ms(float v) const noexcept { write<float>(gl().game_enwiden_lane_dur_ms_offset, v); }
    [[nodiscard]] float extra_lanes_alpha() const noexcept {
        return read<float>(gl().game_extra_lanes_alpha_offset);
    }
    void set_extra_lanes_alpha(float v) const noexcept { write<float>(gl().game_extra_lanes_alpha_offset, v); }
    [[nodiscard]] int32_t flag_78() const noexcept { return read<int32_t>(gl().game_flag_78_offset); }
    void set_flag_78(int32_t v) const noexcept { write<int32_t>(gl().game_flag_78_offset, v); }

    [[nodiscard]] void** notes_begin() const noexcept { return read<void**>(gl().game_notes_vector_begin_offset); }
    [[nodiscard]] void** notes_end() const noexcept { return read<void**>(gl().game_notes_vector_end_offset); }
    [[nodiscard]] uint8_t* active_touches_begin() const noexcept {
        return read<uint8_t*>(gl().game_active_touches_begin_offset);
    }
    [[nodiscard]] uint8_t* active_touches_end() const noexcept {
        return read<uint8_t*>(gl().game_active_touches_end_offset);
    }
    [[nodiscard]] size_t active_touch_stride() const noexcept { return gl().game_active_touch_stride; }
    [[nodiscard]] size_t active_touch_count() const noexcept {
        const auto* b = active_touches_begin();
        const auto* e = active_touches_end();
        const size_t stride = active_touch_stride();
        if (!b || !e || e <= b || stride == 0) return 0;
        return static_cast<size_t>(e - b) / stride;
    }
    [[nodiscard]] ActiveTouchRecordView active_touch_at(size_t idx) const noexcept {
        auto* b = active_touches_begin();
        if (!b || idx >= active_touch_count()) return ActiveTouchRecordView(nullptr, bindings());
        return ActiveTouchRecordView(b + idx * active_touch_stride(), bindings());
    }

    [[nodiscard]] bool is_paused() const noexcept { return read<uint8_t>(gl().game_is_paused_offset) != 0; }
    void set_is_paused(bool v) const noexcept { write<uint8_t>(gl().game_is_paused_offset, v ? 1u : 0u); }
    [[nodiscard]] uint8_t input_bypass() const noexcept { return read<uint8_t>(gl().game_input_bypass_offset); }
    void set_input_bypass(uint8_t v) const noexcept { write<uint8_t>(gl().game_input_bypass_offset, v); }
    [[nodiscard]] uint8_t flag_13d() const noexcept { return read<uint8_t>(gl().game_flag_13d_offset); }
    void set_flag_13d(uint8_t v) const noexcept { write<uint8_t>(gl().game_flag_13d_offset, v); }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class TrackLayerView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    void set_render_time_ms(int32_t time_ms) const noexcept {
        if (const auto offset = bindings().gameplay.track_layer_render_time_ms_offset) write<int32_t>(offset, time_ms);
    }

    [[nodiscard]] CameraControllerView camera_controller() const noexcept {
        return CameraControllerView(read<void*>(gl().track_layer_camera_offset), bindings());
    }
    [[nodiscard]] void* const* tracks_begin() const noexcept {
        const auto off = gl().track_layer_tracks_vec_begin_offset;
        return off ? read<void* const*>(off) : nullptr;
    }
    [[nodiscard]] void* const* tracks_end() const noexcept {
        const auto off = gl().track_layer_tracks_vec_begin_offset;
        return off ? read<void* const*>(off + sizeof(void*)) : nullptr;
    }
    [[nodiscard]] CocosNodeView sky_guide_parent() const noexcept {
        const auto off = gl().track_layer_sky_guide_parent_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] void* const* beatlines_begin() const noexcept {
        const auto off = gl().track_layer_beatlines_vec_begin_offset;
        return off ? read<void* const*>(off) : nullptr;
    }
    [[nodiscard]] void* const* beatlines_end() const noexcept {
        const auto off = gl().track_layer_beatlines_vec_begin_offset;
        return off ? read<void* const*>(off + sizeof(void*)) : nullptr;
    }
    [[nodiscard]] CocosNodeView arc_caps_container() const noexcept {
        const auto off = gl().track_layer_arc_caps_container_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosNodeView sky_input_line() const noexcept {
        const auto off = gl().track_layer_sky_input_line_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosNodeView sky_input_label() const noexcept {
        const auto off = gl().track_layer_sky_input_label_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] uint8_t flag_3c0() const noexcept { return read<uint8_t>(gl().track_layer_flag_3c0_offset); }
    void set_flag_3c0(uint8_t v) const noexcept { write<uint8_t>(gl().track_layer_flag_3c0_offset, v); }
    [[nodiscard]] uint64_t tail_3c4() const noexcept { return read<uint64_t>(gl().track_layer_tail_3c4_offset); }
    void set_tail_3c4(uint64_t v) const noexcept { write<uint64_t>(gl().track_layer_tail_3c4_offset, v); }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class TrackBaseView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] void* const* dividers_begin() const noexcept {
        const auto off = gl().track_base_dividers_vec_offset;
        return off ? read<void* const*>(off) : nullptr;
    }
    [[nodiscard]] void* const* dividers_end() const noexcept {
        const auto off = gl().track_base_dividers_vec_offset;
        return off ? read<void* const*>(off + sizeof(void*)) : nullptr;
    }
    [[nodiscard]] void* const* critlines_begin() const noexcept {
        const auto off = gl().track_base_critlines_vec_offset;
        return off ? read<void* const*>(off) : nullptr;
    }
    [[nodiscard]] void* const* critlines_end() const noexcept {
        const auto off = gl().track_base_critlines_vec_offset;
        return off ? read<void* const*>(off + sizeof(void*)) : nullptr;
    }
    [[nodiscard]] void* const* extra_lanes_begin() const noexcept {
        const auto off = gl().track_base_extra_lanes_vec_offset;
        return off ? read<void* const*>(off) : nullptr;
    }
    [[nodiscard]] void* const* extra_lanes_end() const noexcept {
        const auto off = gl().track_base_extra_lanes_vec_offset;
        return off ? read<void* const*>(off + sizeof(void*)) : nullptr;
    }
    [[nodiscard]] CocosSpriteView track_sprite() const noexcept {
        return CocosSpriteView(read<void*>(gl().track_base_sprite_offset), bindings());
    }
    [[nodiscard]] void* const* edges_begin() const noexcept {
        const auto off = gl().track_base_edges_vec_offset;
        return off ? read<void* const*>(off) : nullptr;
    }
    [[nodiscard]] void* const* edges_end() const noexcept {
        const auto off = gl().track_base_edges_vec_offset;
        return off ? read<void* const*>(off + sizeof(void*)) : nullptr;
    }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class BackgroundImageView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] CocosSpriteView primary_sprite() const noexcept {
        const auto off = bindings().gameplay.background_image_primary_sprite_offset;
        return CocosSpriteView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosSpriteView bg_sprite() const noexcept {
        return CocosSpriteView(read<void*>(bindings().gameplay.background_image_sprite_offset), bindings());
    }
};

class GameBackgroundView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] CocosNodeView hp_bar() const noexcept {
        return CocosNodeView(read<void*>(bindings().gameplay.background_hp_bar_offset), bindings());
    }
    [[nodiscard]] BackgroundImageView background_image() const noexcept {
        return BackgroundImageView(read<void*>(bindings().gameplay.background_hp_bar_offset), bindings());
    }
};

class UILayerView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

#include "generated/views/UILayerView.generated.hpp"
    [[nodiscard]] CocosNodeView combo_node() const noexcept {
        const auto off = bindings().gameplay.ui_layer_combo_node_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosNodeView recollection_node() const noexcept {
        const auto off = bindings().gameplay.ui_layer_recollection_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosNodeView info_panel() const noexcept {
        const auto off = bindings().gameplay.ui_layer_info_panel_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosNodeView score_label() const noexcept {
        const auto off = bindings().gameplay.ui_layer_score_label_offset;
        return CocosNodeView(off ? read<void*>(off) : nullptr, bindings());
    }
    [[nodiscard]] CocosWidgetView pause_button() const noexcept {
        return CocosWidgetView(read<void*>(bindings().gameplay.ui_layer_pause_button_offset), bindings());
    }
};

class VisualControlHandlerView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] GameModelView game_model() const noexcept {
        return GameModelView(read<void*>(gl().visual_handler_game_model_offset), bindings());
    }
    void set_game_model(void* m) const noexcept { write<void*>(gl().visual_handler_game_model_offset, m); }
    [[nodiscard]] CameraControllerView camera_controller() const noexcept {
        return CameraControllerView(read<void*>(gl().visual_handler_camera_ctrl_offset), bindings());
    }
    void set_camera_controller(void* c) const noexcept { write<void*>(gl().visual_handler_camera_ctrl_offset, c); }
    [[nodiscard]] TrackLayerView track_layer() const noexcept {
        return TrackLayerView(read<void*>(gl().visual_handler_track_layer_offset), bindings());
    }
    void set_track_layer(void* t) const noexcept { write<void*>(gl().visual_handler_track_layer_offset, t); }
    [[nodiscard]] LogicChartView logic_chart() const noexcept {
        return LogicChartView(read<void*>(gl().visual_handler_logic_chart_offset), bindings());
    }
    void set_logic_chart(void* c) const noexcept { write<void*>(gl().visual_handler_logic_chart_offset, c); }
    [[nodiscard]] int32_t track_alpha() const noexcept { return read<int32_t>(gl().visual_handler_track_alpha_offset); }
    void set_track_alpha(int32_t v) const noexcept { write<int32_t>(gl().visual_handler_track_alpha_offset, v); }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class ReplayQueueView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] uint8_t* vec_begin() const noexcept { return read<uint8_t*>(gl().replay_queue_vec_begin_offset); }
    [[nodiscard]] uint8_t* vec_end() const noexcept { return read<uint8_t*>(gl().replay_queue_vec_end_offset); }
    [[nodiscard]] size_t cursor() const noexcept { return read<size_t>(gl().replay_queue_cursor_offset); }
    void set_cursor(size_t idx) const noexcept { write<size_t>(gl().replay_queue_cursor_offset, idx); }
    [[nodiscard]] size_t entry_stride() const noexcept { return gl().replay_queue_entry_stride; }
    [[nodiscard]] int32_t entry_time_ms(size_t index) const noexcept {
        const auto* b = vec_begin();
        const auto* e = vec_end();
        const size_t stride = entry_stride();
        if (!b || !e || e <= b || stride == 0 || index >= static_cast<size_t>(e - b) / stride) return 0;
        return detail::read_mem<int32_t>(b + index * stride, 0);
    }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class GameSceneView : public CocosNodeView {
public:
    [[nodiscard]] std::optional<bool> no_fail() const noexcept {
        const size_t off = bindings().gameplay.game_scene_no_fail_offset;
        if (!*this || off == 0) return std::nullopt;
        return read<uint8_t>(off) != 0;
    }
    void set_no_fail_flag(bool enabled) const noexcept {
        const size_t off = bindings().gameplay.game_scene_no_fail_offset;
        if (*this && off != 0) write<uint8_t>(off, enabled ? 1 : 0);
    }

public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] VisualControlHandlerView visual_handler() const noexcept {
        return VisualControlHandlerView(read<void*>(gl().game_scene_visual_handler_offset), bindings());
    }
    [[nodiscard]] void* special_modifier() const noexcept {
        return read<void*>(gl().game_scene_special_modifier_offset);
    }
    [[nodiscard]] int32_t game_mode() const noexcept { return read<int32_t>(gl().game_scene_game_mode_offset); }
    void set_game_mode(int32_t v) const noexcept { write<int32_t>(gl().game_scene_game_mode_offset, v); }
    [[nodiscard]] void* song_ptr() const noexcept { return read<void*>(gl().game_scene_song_ptr_offset); }
    void set_song_ptr(void* p) const noexcept { write<void*>(gl().game_scene_song_ptr_offset, p); }
    [[nodiscard]] int32_t difficulty() const noexcept { return read<int32_t>(gl().game_scene_difficulty_offset); }
    void set_difficulty(int32_t v) const noexcept { write<int32_t>(gl().game_scene_difficulty_offset, v); }
    [[nodiscard]] int32_t gauge_type() const noexcept { return read<int32_t>(gl().game_scene_gauge_type_offset); }
    void set_gauge_type(int32_t v) const noexcept { write<int32_t>(gl().game_scene_gauge_type_offset, v); }
    [[nodiscard]] void* character_ptr() const noexcept {
        const size_t off = gl().game_scene_character_ability_offset;
        return (off >= sizeof(void*)) ? read<void*>(off - sizeof(void*)) : nullptr;
    }
    [[nodiscard]] void* character_ability() const noexcept {
        return read<void*>(gl().game_scene_character_ability_offset);
    }
    [[nodiscard]] std::optional<int32_t> ability_gauge_type() const {
        void* ab = character_ability();
        const size_t slot = bindings().partner.ability_get_gauge_type_slot;
        if (!ab || slot == 0) return std::nullopt;
        const auto* vt = *reinterpret_cast<void* const* const*>(ab);
        if (!vt || !vt[slot]) return std::nullopt;
        return reinterpret_cast<int32_t (*)(void*)>(vt[slot])(ab);
    }
    [[nodiscard]] std::optional<int32_t> ability_gauge_visual() const {
        void* ab = character_ability();
        const size_t slot = bindings().partner.ability_get_gauge_visual_slot;
        if (!ab || slot == 0) return std::nullopt;
        const auto* vt = *reinterpret_cast<void* const* const*>(ab);
        if (!vt || !vt[slot]) return std::nullopt;
        return reinterpret_cast<int32_t (*)(void*)>(vt[slot])(ab);
    }
    [[nodiscard]] uint8_t flag_344() const noexcept { return read<uint8_t>(gl().game_scene_flag_344_offset); }
    void set_flag_344(uint8_t v) const noexcept { write<uint8_t>(gl().game_scene_flag_344_offset, v); }
    [[nodiscard]] int32_t flag_348() const noexcept { return read<int32_t>(gl().game_scene_flag_348_offset); }
    void set_flag_348(int32_t v) const noexcept { write<int32_t>(gl().game_scene_flag_348_offset, v); }
    [[nodiscard]] int32_t initial_hp() const noexcept { return read<int32_t>(gl().game_scene_initial_hp_offset); }
    void set_initial_hp(int32_t v) const noexcept { write<int32_t>(gl().game_scene_initial_hp_offset, v); }
    [[nodiscard]] ReplayQueueView replay_queue() const noexcept {
        return ReplayQueueView(read<void*>(gl().game_scene_replay_cursor_obj_offset), bindings());
    }
    [[nodiscard]] TrackLayerView track_layer() const noexcept {
        return TrackLayerView(read<void*>(gl().game_scene_track_layer_offset), bindings());
    }
    [[nodiscard]] GameBackgroundView background_layer() const noexcept {
        return GameBackgroundView(read<void*>(gl().game_scene_background_layer_offset), bindings());
    }
    [[nodiscard]] UILayerView ui_layer() const noexcept {
        return UILayerView(read<void*>(gl().game_scene_ui_layer_offset), bindings());
    }
    [[nodiscard]] CocosNodeView screen_fx_host() const noexcept {
        return CocosNodeView(read<void*>(gl().game_scene_screen_fx_host_offset), bindings());
    }
    void set_screen_fx_host(void* host) const noexcept {
        write<void*>(gl().game_scene_screen_fx_host_offset, host);
    }
    [[nodiscard]] GameModelView game_model() const noexcept {
        return GameModelView(read<void*>(gl().game_scene_game_model_offset), bindings());
    }
    [[nodiscard]] LogicChartView logic_chart() const noexcept {
        return LogicChartView(read<void*>(gl().game_scene_logic_chart_offset), bindings());
    }
    void set_logic_chart(void* chart) const noexcept { write<void*>(gl().game_scene_logic_chart_offset, chart); }
    [[nodiscard]] void* delegate_ptr() const noexcept { return at<uint8_t>(gl().game_model_delegate_offset); }
    [[nodiscard]] bool is_finished() const {
        if (auto fn = vslot<bool (*)(void*)>(gl().game_scene_is_finished_slot)) {
            return fn(ptr_);
        }
        return read<uint8_t>(gl().game_scene_is_finished_offset) != 0;
    }
    void set_is_finished(bool v) const noexcept { write<uint8_t>(gl().game_scene_is_finished_offset, v ? 1u : 0u); }
    [[nodiscard]] bool is_paused() const noexcept { return read<uint8_t>(gl().game_scene_is_paused_offset) != 0; }
    void set_is_paused(bool v) const noexcept { write<uint8_t>(gl().game_scene_is_paused_offset, v ? 1u : 0u); }
    [[nodiscard]] int32_t mid_start_ms() const noexcept { return read<int32_t>(gl().game_scene_mid_start_ms_offset); }
    void set_mid_start_ms(int32_t v) const noexcept { write<int32_t>(gl().game_scene_mid_start_ms_offset, v); }
    [[nodiscard]] uint8_t flag_4b8() const noexcept { return read<uint8_t>(gl().game_scene_flag_4b8_offset); }
    void set_flag_4b8(uint8_t v) const noexcept { write<uint8_t>(gl().game_scene_flag_4b8_offset, v); }
    [[nodiscard]] int32_t override_speed_int() const noexcept {
        return read<int32_t>(gl().game_scene_override_speed_int_offset);
    }
    void set_override_speed_int(int32_t v) const noexcept {
        write<int32_t>(gl().game_scene_override_speed_int_offset, v);
    }

    // Virtual calls
    void set_paused_vcall(bool paused, bool show_overlay) const {
        if (auto fn = vslot<void (*)(void*, bool, bool)>(gl().game_scene_set_paused_slot)) {
            fn(ptr_, paused, show_overlay);
        }
    }
    [[nodiscard]] bool has_finish_vcall() const noexcept {
        return vslot<void (*)(void*, bool)>(gl().game_scene_finish_slot) != nullptr;
    }
    void finish_vcall(bool is_early_or_lost) const {
        if (auto fn = vslot<void (*)(void*, bool)>(gl().game_scene_finish_slot)) {
            fn(ptr_, is_early_or_lost);
        }
    }
    [[nodiscard]] bool try_quit_requested_vcall(bool force) const {
        auto fn = vslot<bool (*)(void*, bool)>(gl().game_scene_quit_requested_slot);
        if (!fn) return false;
        (void)fn(ptr_, force);
        return true;
    }

private:
    [[nodiscard]] const ResolvedBindings::GameplayLayout& gl() const noexcept { return bindings().gameplay; }
};

class ChartAstView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] void* notes_vec_ptr() const noexcept { return at<uint8_t>(bindings().gameplay.ast_notes_vec_offset); }
    [[nodiscard]] void* timing_groups_vec_ptr() const noexcept {
        return at<uint8_t>(bindings().gameplay.ast_timing_groups_vec_offset);
    }
};

class PauseOverlayView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] bool interactive() const noexcept {
        return read<uint8_t>(bindings().native_menu.pause_overlay_interactive_offset) != 0;
    }
    void set_interactive(bool v) const noexcept {
        write<uint8_t>(bindings().native_menu.pause_overlay_interactive_offset, v ? 1u : 0u);
    }
    [[nodiscard]] CocosNodeView overlay_root() const noexcept {
        return CocosNodeView(read<void*>(bindings().native_menu.pause_overlay_root_offset), bindings());
    }
    [[nodiscard]] CocosNodeView pause_layer_overlay_root() const noexcept {
        return CocosNodeView(read<void*>(bindings().gameplay.pause_layer_overlay_root_offset), bindings());
    }
    [[nodiscard]] CocosWidgetView resume_button() const noexcept {
        return CocosWidgetView(read<void*>(bindings().native_menu.pause_overlay_resume_btn_offset), bindings());
    }
    [[nodiscard]] CocosWidgetView retry_button() const noexcept {
        return CocosWidgetView(read<void*>(bindings().native_menu.pause_overlay_retry_btn_offset), bindings());
    }
    [[nodiscard]] CocosWidgetView quit_button() const noexcept {
        return CocosWidgetView(read<void*>(bindings().native_menu.pause_overlay_quit_btn_offset), bindings());
    }
};

class MainMenuSceneView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] CocosWidgetView customize_button() const noexcept {
        return CocosWidgetView(read<void*>(bindings().gameplay.main_menu_customize_button_offset), bindings());
    }
};

} // namespace ark::bindings
