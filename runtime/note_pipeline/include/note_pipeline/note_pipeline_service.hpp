#pragma once

#include "ark/core/activation.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "game/views/gameplay_views.hpp"
#include "note_pipeline/note_pipeline_port.hpp"

namespace ark::runtime {

class NoteGroupRenderService;

struct NotePipelineSignatureStatus {
    bool parse_note_dispatch_ok = false;
    bool logic_factory_ok = false;
    bool render_factory_ok = false;
    bool track_render_prepare_ok = false;
    bool touch_start_ok = false;
    bool register_judge_ok = false;
    bool register_miss_ok = false;

    [[nodiscard]] bool all_ok() const noexcept {
        return parse_note_dispatch_ok && logic_factory_ok && render_factory_ok &&
               track_render_prepare_ok && touch_start_ok &&
               register_judge_ok && register_miss_ok;
    }
};

/**
 * Universal 6-Stage Custom LogicNote / RenderNote & AFF Extension Pipeline.
 */
class NotePipelineService : public INotePipelinePort {
    core::ResourceDomain ownership_;
    bool track_owner(std::string_view owner) {
        return ownership_.track(owner, [this](std::string_view id) { remove_types_for_mod(id); remove_render_transforms_for_mod(id); }, 300);
    }

public:
    using PostRenderNoteHook = ark::runtime::PostRenderNoteHook;

    explicit NotePipelineService(const core::RttiResolver* resolver = nullptr);
    ~NotePipelineService() override;

    NotePipelineService(const NotePipelineService&) = delete;
    NotePipelineService& operator=(const NotePipelineService&) = delete;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    void bind_group_render_service(NoteGroupRenderService* group_render) noexcept {
        group_render_ = group_render;
    }
    bool bind_vtables(const core::RttiResolver& resolver);
    [[nodiscard]] const NotePipelineVTables& vtables() const noexcept override { return vtables_; }

    [[nodiscard]] NotePipelineSignatureStatus verify_host_signatures(const core::IBinaryImage& image) const;

    bool install_render_hooks(const core::RttiResolver& resolver,
                              core::NativeHookRegistry& hook_registry,
                              core::ILogger* logger = nullptr);
    void uninstall_render_hooks();
    [[nodiscard]] bool render_hooks_installed() const noexcept { return render_hooks_installed_; }
    void set_post_render_note_hook(PostRenderNoteHook cb) override;
    void set_pre_render_arc_hook(PreRenderArcHook cb) override;
    void begin_frame_snapshot();
    void rebase_render_state(void* render_note, bool visible, std::optional<uint8_t> opacity) override;
    void handle_native_render_update(StockNoteKind kind, void* render_note, int32_t time_ms,
                                     void (*orig)(void*, int32_t));

    bool install_long_note_hooks(const core::RttiResolver& resolver,
                                 core::NativeHookRegistry& hook_registry,
                                 LongNoteContinuationHandler continuation_cb,
                                 core::ILogger* logger = nullptr) override;
    void uninstall_long_note_hooks();
    void clear_long_note_continuation() noexcept override { long_note_continuation_ = {}; }
    [[nodiscard]] bool long_note_hooks_installed() const noexcept override { return long_note_hooks_installed_; }
    void handle_native_long_note_update(StockNoteKind kind, void* logic_note, int32_t time_ms, float floor_pos,
                                        void (*orig)(void*, int32_t, float));

    [[nodiscard]] bool has_custom_judgement_notes() const override;
    [[nodiscard]] std::optional<NoteJudgementWindow> judgement_window_for_note(const void* logic_note) const override;
    [[nodiscard]] std::optional<NoteJudgementDecision> evaluate_custom_judgement(
        const void* logic_note,
        StockNoteKind kind,
        int32_t hit_time_ms,
        uint64_t track_lane_handle,
        float hit_x,
        float hit_y,
        float hit_z) const override;
    [[nodiscard]] std::vector<void*> custom_controlled_notes() const override;

    bool register_aff_keyword(std::string mod_id, std::string keyword, AffKeywordHandler handler);
    bool register_type(std::string mod_id, NoteTypeDefinition definition) override;
    [[nodiscard]] bool has_aff_keyword(std::string_view keyword) const;
    [[nodiscard]] bool has_registered_aff_carriers() const override;
    [[nodiscard]] std::optional<StockNoteKind> registered_aff_carrier(std::string_view keyword) const override;
    [[nodiscard]] std::optional<CustomNoteMetadata> dispatch_aff_event(const AffParsedEvent& ev) const override;

    void attach_logic_note(void* logic_note_ptr, CustomNoteMetadata meta) override;
    void mark_synthetic_carrier_arc(void* logic_arc_ptr, const void* owner_chart) override;
    [[nodiscard]] bool is_synthetic_carrier_arc(const void* logic_arc_ptr) const override;
    [[nodiscard]] std::optional<CustomNoteMetadata> find_logic_note(const void* logic_note_ptr) const override;
    void forget_logic_note(const void* logic_note_ptr);
    size_t forget_chart(const void* logic_chart_ptr) override;
    [[nodiscard]] bool has_chart_notes(const void* logic_chart_ptr) const override;
    [[nodiscard]] size_t active_side_table_count() const;
    void track_chart_notes(const void* scene, std::span<void* const> notes) override;
    [[nodiscard]] bool is_live_note(uint64_t handle) const;
    [[nodiscard]] void* resolve_live_note(uint64_t handle) const override;
    [[nodiscard]] void* resolve_owned_note(uint64_t handle, std::string_view owner_mod_id) const override;
    [[nodiscard]] NoteComponents resolve_components(
        const void* logic_note, const void* scene, std::optional<NoteHitbox> stock) override;
    [[nodiscard]] std::optional<NoteHitbox> logic_hitbox(const void* logic_note) const;
    [[nodiscard]] bool matches_custom_input(const void* logic_note, NoteHitboxPlane plane,
                                            float x, float v, int32_t time_ms) const;
    bool set_custom_hitbox(const void* logic_note, std::string_view owner_mod_id, NoteHitbox hitbox);
    void forget_scene_notes(const void* scene) override;

    uint64_t add_render_transform(std::string mod_id, int32_t priority, RenderTransformHandler handler) override;
    bool remove_render_transform(std::string_view mod_id, uint64_t transform_id) override;
    void remove_render_transforms_for_mod(std::string_view mod_id);
    void remove_types_for_mod(std::string_view mod_id) override;
    [[nodiscard]] bool has_render_work(const void* logic_note) const;
    void dispatch_render_updated(RenderTransformContext& ctx) const;

    void set_active_run_context(void* scene, uint64_t run_id) noexcept override;
    void on_scene_exit_visuals(void* scene) noexcept override;
    void on_track_layer_visit_begin(void* track_layer, uint32_t camera_mask) noexcept override;
    void visit_displaced_notes(void* track_layer, void* renderer, const float* parent_transform,
                               uint32_t parent_flags, uint16_t camera_mask) noexcept override;
    void on_track_layer_visit_end(void* track_layer) noexcept override;
    [[nodiscard]] std::optional<float> held_arc_x_snapshot() const noexcept override;
    [[nodiscard]] bool map_authored_arc_color(int32_t authored_id,
                                              int32_t& out_safe_id) const noexcept override;
    void record_arc_color_state(void* color_state, int32_t authored_id) noexcept override;
    [[nodiscard]] bool resolve_arc_palette_rgb(const void* logic_arc,
                                               uint32_t& out_high_rgb,
                                               uint32_t& out_low_rgb,
                                               bool& out_has_high,
                                               bool& out_has_low) const noexcept override;
    [[nodiscard]] bool owns_group_angle(int32_t timing_group_idx) const noexcept override;
    void bind_depth_clip_backend(NoteDepthClipBackend backend) override;
    void notify_depth_clip_renderer_recreated() noexcept override;

private:
    struct TransformEntry {
        uint64_t id = 0;
        std::string mod_id;
        int32_t priority = 0;
        RenderTransformHandler handler;
        core::OwnerToken activation = core::current_owner();
    };

    struct ChildOpacityBackup {
        void* node = nullptr;
        uint8_t opacity = 255;
    };

    struct SavedRenderBaseline {
        float scale_x = 1.0f;
        float scale_y = 1.0f;
        float scale_z = 1.0f;
        float rot_x = 0.0f;
        float rot_y = 0.0f;
        float rot_z = 0.0f;
        uint8_t opacity = 255;
        bool visible = true;
        std::optional<uint8_t> arc_tap_model_opacity;
        bool arc_tap_shadow_visible = false;
        std::optional<uint8_t> arc_head_opacity;
        std::optional<uint8_t> arc_cap_opacity;
        uint8_t inline_mesh_child_count = 0;
        std::array<ChildOpacityBackup, 8> inline_mesh_children{};
        std::vector<ChildOpacityBackup> overflow_mesh_children;
    };

    struct PendingRenderRebase {
        void* render_note = nullptr;
        bool visible = true;
        std::optional<uint8_t> opacity;
    };

    struct CustomRenderEntry {
        CustomNoteMetadata meta;
        RenderTransformHandler render_fn;
    };

    struct BaselineSlot {
        SavedRenderBaseline baseline{};
        bool active = false;
        uint64_t last_frame = 0;
    };

    // GL-thread-private per-frame snapshot (zero per-note mutex locks / heap allocs).
    struct FrameRenderSnapshot {
        uint64_t synced_config_version = 0;
        uint64_t synced_baseline_epoch = 0;
        uint64_t frame_seq = 0;
        PreRenderArcHook pre_render_arc_hook;
        PostRenderNoteHook post_render_note_hook;
        std::vector<RenderTransformHandler> transforms;
        std::unordered_map<const void*, CustomRenderEntry> custom_render_notes;
        std::unordered_set<const void*> synthetic_arcs;
        bool has_custom_render_notes = false;
        bool has_synthetic_arcs = false;
        std::unordered_map<const void*, BaselineSlot> baselines;
    };

    void sync_frame_snapshot_if_needed();
    void bump_render_config_version_locked() noexcept {
        render_config_version_.fetch_add(1, std::memory_order_release);
    }

    NotePipelineVTables vtables_{};
    float (*native_floor_position_)(const void*, int32_t, int32_t) = nullptr;
    core::NativeHookRegistry* render_hook_registry_ = nullptr;
    core::NativeHookRegistry* long_note_hook_registry_ = nullptr;
    core::ILogger* logger_ = nullptr;
    bindings::BindingsHolder bindings_{};
    uint64_t render_hook_handles_[5]{};
    uint64_t long_note_hook_handles_[2]{};
    bool render_hooks_installed_ = false;
    bool long_note_hooks_installed_ = false;
    LongNoteContinuationHandler long_note_continuation_;
    PostRenderNoteHook post_render_note_hook_;
    PreRenderArcHook pre_render_arc_hook_;
    std::atomic<uint64_t> render_config_version_{1};
    std::atomic<uint64_t> baseline_epoch_{1};
    std::atomic<bool> has_pending_rebases_{false};
    mutable std::mutex mutex_;
    struct TypeEntry {
        std::string owner;
        NoteTypeDefinition definition;
        bool requires_hitbox = false;
        core::OwnerToken activation = core::current_owner();
    };
    [[nodiscard]] const TypeEntry* type_for_note_locked(const CustomNoteMetadata& note) const;
    std::unordered_map<std::string, TypeEntry> aff_handlers_;
    std::unordered_map<const void*, CustomNoteMetadata> side_table_;
    std::unordered_map<const void*, const void*> synthetic_carrier_arcs_;
    struct LiveNoteEntry {
        const void* scene = nullptr;
        uint64_t handle = 0;
        std::optional<NoteHitbox> stock_hitbox;
    };
    LiveNoteEntry& track_note_locked(const void* scene, const void* note);
    std::unordered_map<const void*, LiveNoteEntry> live_notes_;
    std::unordered_map<uint64_t, const void*> note_handles_;
    std::vector<PendingRenderRebase> pending_rebases_;
    uint64_t next_note_handle_ = 1;
    std::vector<TransformEntry> transforms_;
    uint64_t next_transform_id_ = 1;
    FrameRenderSnapshot frame_snap_{};
    NoteGroupRenderService* group_render_ = nullptr;
};

} // namespace ark::runtime
