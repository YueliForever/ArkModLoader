#pragma once

#include "ark/core/activation.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"

namespace ark::runtime {

enum class StockNoteKind : uint8_t {
    Tap    = 0,
    Hold   = 1,
    Arc    = 2,
    ArcTap = 3,
    Flick  = 4
};

struct NotePipelineVTables {
    uintptr_t logic_tap = 0;
    uintptr_t logic_hold = 0;
    uintptr_t logic_arc = 0;
    uintptr_t logic_arctap = 0;
    uintptr_t ast_simple_note = 0;
    uintptr_t ast_hold_note = 0;
    uintptr_t ast_arc_note = 0;
    uintptr_t render_tap = 0;
    uintptr_t render_hold = 0;
    uintptr_t render_arc = 0;
    uintptr_t render_arctap = 0;
    uintptr_t render_flick = 0;

    [[nodiscard]] bool complete() const noexcept {
        return logic_tap && logic_hold && logic_arc &&
               ast_simple_note && ast_hold_note && ast_arc_note &&
               render_tap && render_hold && render_arc;
    }
};

struct AffParsedEvent {
    std::string keyword;
    std::vector<std::string> args;
    int32_t line_number = 0;
    int32_t timing_ms = 0;
    int32_t timing_group = 0;
};

enum class NoteHitboxPlane : uint8_t { GroundXZ, SkyXY };

struct NoteHitbox {
    NoteHitboxPlane plane = NoteHitboxPlane::GroundXZ;
    float min_x = 0.0f;
    float max_x = 0.0f;
    float min_v = 0.0f;
    float max_v = 0.0f;
    float depth = 0.0f;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool contains(float x, float v) const noexcept;
    bool operator==(const NoteHitbox&) const = default;
};

struct CustomNoteMetadata {
    std::string owner_mod_id;
    std::string custom_type;
    int32_t timing_ms = 0;
    int32_t end_timing_ms = 0;
    float x_start = 0.0f;
    float x_end = 0.0f;
    float y_coord = 0.0f;
    uint32_t flags = 0;
    void* owner_chart = nullptr;
    std::optional<NoteHitbox> hitbox;
    std::string type_keyword;
    std::optional<int32_t> carrier_lane;
    std::optional<float> y_end;
    std::string track_lane_id;
    std::optional<float> lane_min_x;
    std::optional<float> lane_max_x;
    std::optional<float> lane_min_z;
    std::optional<float> lane_max_z;
    core::OwnerToken activation = core::current_owner();
};

struct RenderTransformContext {
    void* render_note = nullptr;
    void* logic_note = nullptr;
    StockNoteKind kind = StockNoteKind::Tap;
    int32_t time_ms = 0;
    const CustomNoteMetadata* custom_meta = nullptr;
    float pos_x = 0.0f;
    float pos_y = 0.0f;
    float pos_z = 0.0f;
    float offset_x = 0.0f;
    float offset_y = 0.0f;
    float offset_z = 0.0f;
    float rot_x = 0.0f;
    float rot_y = 0.0f;
    float rot_z = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float scale_z = 1.0f;
    float alpha = 1.0f;
    bool flipped_sky = false;
    bool hidden = false;
    std::optional<float> judge_x;
    std::optional<float> judge_y;
};

using AffKeywordHandler = std::function<bool(const AffParsedEvent& ev, CustomNoteMetadata& out_meta)>;
using RenderTransformHandler = std::function<void(RenderTransformContext& ctx)>;

struct NoteJudgementDecision {
    int32_t judge_type = 0;
    int32_t early_late = 0;
    bool consume_touch = true;
};

struct CustomJudgementContext {
    const void* logic_note = nullptr;
    StockNoteKind kind = StockNoteKind::Tap;
    const CustomNoteMetadata* custom_meta = nullptr;
    int32_t note_time_ms = 0;
    int32_t note_end_ms = 0;
    int32_t hit_time_ms = 0;
    int32_t delta_ms = 0;
    uint64_t track_lane_handle = 0;
    float hit_x = 0.0f;
    float hit_y = 0.0f;
    float hit_z = 0.0f;
};

using CustomJudgementHandler = std::function<std::optional<NoteJudgementDecision>(const CustomJudgementContext&)>;
using LongNoteContinuationHandler = std::function<void(StockNoteKind kind, void* logic_note, int32_t time_ms)>;
using PostRenderNoteHook = std::function<void(void* render_note, void* logic_note, StockNoteKind kind)>;
using PreRenderArcHook = std::function<void(void* render_note)>;

struct NoteJudgementWindow {
    int32_t early_ms = 0;
    int32_t late_ms = 0;
};

struct NoteTypeDefinition {
    std::string id;
    std::string aff_keyword;
    StockNoteKind carrier = StockNoteKind::Tap;
    AffKeywordHandler parse;
    RenderTransformHandler render;
    NoteJudgementWindow judgement;
    CustomJudgementHandler judge;
};

struct NoteComponents {
    std::optional<NoteHitbox> hitbox;
    std::string custom_type;
    std::string owner_mod_id;
    uint64_t handle = 0;
    std::string track_lane_id;
};

struct NoteDepthClipBackend {
    std::function<void*(uint32_t clip_mask, const float entrance_plane[4])> ensure_program_state;
    std::function<bool()> is_ready;
    std::function<std::shared_ptr<void>(std::string_view)> retain_note_texture;
    std::function<std::shared_ptr<void>(std::string_view)> retain_note_model;
};

/**
 * Narrow Pure-Virtual Service Port for Custom LogicNote/RenderNote Pipeline (`note_pipeline`).
 */
class INotePipelinePort {
public:
    static constexpr std::string_view kPortName = "INotePipelinePort";

    virtual ~INotePipelinePort() = default;

    [[nodiscard]] virtual const NotePipelineVTables& vtables() const noexcept = 0;
    virtual void set_pre_render_arc_hook(PreRenderArcHook cb) = 0;
    virtual void set_post_render_note_hook(PostRenderNoteHook cb) = 0;
    virtual void rebase_render_state(void* render_note, bool visible,
                                     std::optional<uint8_t> opacity) = 0;
    virtual bool install_long_note_hooks(const core::RttiResolver& resolver,
                                         core::NativeHookRegistry& hook_registry,
                                         LongNoteContinuationHandler continuation_cb,
                                         core::ILogger* logger = nullptr) = 0;
    // Gameplay withdraws its callback before the pipeline releases its native hooks.
    virtual void clear_long_note_continuation() noexcept = 0;
    [[nodiscard]] virtual bool long_note_hooks_installed() const noexcept = 0;

    [[nodiscard]] virtual bool has_custom_judgement_notes() const = 0;
    [[nodiscard]] virtual std::optional<NoteJudgementWindow> judgement_window_for_note(const void* logic_note) const = 0;
    [[nodiscard]] virtual std::optional<NoteJudgementDecision> evaluate_custom_judgement(
        const void* logic_note,
        StockNoteKind kind,
        int32_t hit_time_ms,
        uint64_t track_lane_handle,
        float hit_x,
        float hit_y,
        float hit_z) const = 0;
    [[nodiscard]] virtual std::vector<void*> custom_controlled_notes() const = 0;

    virtual bool register_type(std::string mod_id, NoteTypeDefinition definition) = 0;
    [[nodiscard]] virtual bool has_registered_aff_carriers() const = 0;
    [[nodiscard]] virtual std::optional<StockNoteKind> registered_aff_carrier(std::string_view keyword) const = 0;
    [[nodiscard]] virtual std::optional<CustomNoteMetadata> dispatch_aff_event(const AffParsedEvent& ev) const = 0;

    virtual void attach_logic_note(void* logic_note_ptr, CustomNoteMetadata meta) = 0;
    virtual void mark_synthetic_carrier_arc(void* logic_arc_ptr, const void* owner_chart) = 0;
    [[nodiscard]] virtual bool is_synthetic_carrier_arc(const void* logic_arc_ptr) const = 0;
    [[nodiscard]] virtual std::optional<CustomNoteMetadata> find_logic_note(const void* logic_note_ptr) const = 0;
    virtual size_t forget_chart(const void* logic_chart_ptr) = 0;
    [[nodiscard]] virtual bool has_chart_notes(const void* logic_chart_ptr) const = 0;
    virtual void track_chart_notes(const void* scene, std::span<void* const> notes) = 0;
    [[nodiscard]] virtual void* resolve_live_note(uint64_t handle) const = 0;
    [[nodiscard]] virtual void* resolve_owned_note(uint64_t handle, std::string_view owner_mod_id) const = 0;
    [[nodiscard]] virtual NoteComponents resolve_components(
        const void* logic_note, const void* scene, std::optional<NoteHitbox> stock) = 0;
    virtual void forget_scene_notes(const void* scene) = 0;

    virtual uint64_t add_render_transform(std::string mod_id, int32_t priority, RenderTransformHandler handler) = 0;
    virtual bool remove_render_transform(std::string_view mod_id, uint64_t transform_id) = 0;
    virtual void remove_types_for_mod(std::string_view mod_id) = 0;

    /* Phase 2: Lock-free TrackLayer render pass, held-arc tilt & ArcPalette integration */
    virtual void set_active_run_context(void* scene, uint64_t run_id) noexcept {
        (void)scene;
        (void)run_id;
    }
    virtual void on_scene_exit_visuals(void* scene) noexcept { (void)scene; }
    virtual void on_track_layer_visit_begin(void* track_layer, uint32_t camera_mask) noexcept {
        (void)track_layer;
        (void)camera_mask;
    }
    virtual void visit_displaced_notes(void*, void*, const float*, uint32_t, uint16_t) noexcept {}
    virtual void on_track_layer_visit_end(void* track_layer) noexcept { (void)track_layer; }
    [[nodiscard]] virtual std::optional<float> held_arc_x_snapshot() const noexcept {
        return std::nullopt;
    }
    [[nodiscard]] virtual bool map_authored_arc_color(int32_t authored_id,
                                                      int32_t& out_safe_id) const noexcept {
        (void)authored_id;
        (void)out_safe_id;
        return false;
    }
    virtual void record_arc_color_state(void* color_state, int32_t authored_id) noexcept {
        (void)color_state;
        (void)authored_id;
    }
    [[nodiscard]] virtual bool resolve_arc_palette_rgb(const void* logic_arc,
                                                       uint32_t& out_high_rgb,
                                                       uint32_t& out_low_rgb,
                                                       bool& out_has_high,
                                                       bool& out_has_low) const noexcept {
        (void)logic_arc;
        (void)out_high_rgb;
        (void)out_low_rgb;
        (void)out_has_high;
        (void)out_has_low;
        return false;
    }
    [[nodiscard]] virtual bool owns_group_angle(int32_t timing_group_idx) const noexcept {
        (void)timing_group_idx;
        return false;
    }
    virtual void bind_depth_clip_backend(NoteDepthClipBackend backend) { (void)backend; }
    virtual void notify_depth_clip_renderer_recreated() noexcept {}
};

} // namespace ark::runtime
