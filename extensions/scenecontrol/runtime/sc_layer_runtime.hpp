#pragma once

#include <array>
#include <cstring>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ark_gameplay_visuals_api.h"
#include "ark_graphics_media_api.h"
#include "ark_graphics_post_api.h"
#include "ark_note_group_render_api.h"
#include "ark_ui_tree_api.h"

#include "../core/sc_graph.hpp"
#include "sc_blend_modes.hpp"
#include "sc_rect_transform.hpp"
#include "sc_rich_text.hpp"
#include "sc_text_layout.hpp"

namespace ark_scenecontrol_ext {

class ScNoteGroupAdapter;

enum class ScLayerNodeKind : uint8_t {
    NativeTarget = 0,
    SelfSprite,
    SelfImage,
    SelfText,
    SelfCanvas,
};

enum class ScRenderSpace : uint8_t {
    Screen = 0,
    World = 1,
    Camera = 2,
};

// Matches ArcCreate Scene.GetLayer(string) / Unity GameObject.layer:
//   "background" -> GameplayBackground (layer 8, rendered before Track & Notes)
//   "notes"      -> GameplayNotes      (layer 9, rendered with Notes)
//   "overlay"    -> GameplayUI         (layer 10, rendered above Notes; default)
// Strictly orthogonal to ScSortLayer (SpriteRenderer.sortingLayerName).
enum class ScRenderLayer : uint8_t {
    Background = 0,
    Notes = 1,
    Overlay = 2,
};

// Matches ArcCreate ProjectSettings/TagManager.asset m_SortingLayers order (bottom -> top).
enum class ScSortLayer : uint8_t {
    Default = 0,
    Background,
    Track,
    Foreground,
    UI,
    Effect,
    Topmost,
};

struct ScControllerDescriptor {
    ScLayerNodeKind kind = ScLayerNodeKind::NativeTarget;
    ArkNativeVisualTargetId native_target_id = ARK_VISUAL_TARGET_NONE;
    std::string native_target_name;
    bool is_clone = false;

    // Self-created sprite/image/text/canvas attributes parsed from serialized type
    std::string asset_or_font;
    ScBlendMode blend_mode = ScBlendMode::Default;
    bool blend_mode_known = true;
    ScRenderLayer render_layer = ScRenderLayer::Overlay;
    ScSortLayer initial_layer = ScSortLayer::Default;
    ScRenderSpace render_space = ScRenderSpace::Screen;
    float pivot_x = 0.5f;
    float pivot_y = 0.5f;
    uint32_t wrap_mode = ARK_TEX_WRAP_REPEAT;
    float default_font_size = 40.0f;
    float default_line_spacing = 1.0f;
    uint32_t text_h_align = ARK_RICH_TEXT_ALIGN_CENTER;
    uint32_t text_v_align = ARK_RICH_TEXT_VALIGN_MIDDLE;
};

struct ScLayerDiagnostic {
    uint32_t node_id = ark_scenecontrol::kInvalidNode;
    std::string controller_type;
    ScBlendDiagnosticCode code = ScBlendDiagnosticCode::None;
    std::string message;
};

/**
 * Pure descriptor parser for ArcCreate controller serialized type strings:
 *   - `sprite.<path>,<mat>,<layer>,<px>,<py>[,<wrap>]`
 *   - `image.<path>,<mat>,<layer>,<px>,<py>[,<wrap>]`
 *   - `text.<font>,<fontSize>,<lineSpacing>,<align>,<layer>`
 *   - `canvas.<worldSpace>`
 *   - All 35+ fixed native GameScene targets (`bg`, `videobg`, `darken`, `hud`, `pause`,
 *     `info`, `combo`, `score`, `scoreTitle`, `predictedGrade`, `predictedGradeBg`,
 *     `title`, `composer`, `diff`, `diffBg`, `jacket`, `jacketBg`, `track`,
 *     `divline01..45`, `critline0..5`, `extraL`, `extraR`, `edgeextraL`, `edgeextraR`,
 *     `singlelinel`, `singleliner`, `skyinputline`, `skyinputlabel`, `beatlines`,
 *     `worldcanvas`, `screencanvas`, `cameracanvas`)
 */
[[nodiscard]] bool parse_controller_descriptor(std::string_view type,
                                               ScControllerDescriptor& out);

[[nodiscard]] ScRenderLayer parse_sc_render_layer(std::string_view name, bool* out_known = nullptr) noexcept;
[[nodiscard]] ScSortLayer parse_sc_sort_layer(std::string_view name, bool* out_known = nullptr) noexcept;
[[nodiscard]] ArkNativeVisualTargetId native_target_id_from_controller_name(std::string_view name) noexcept;
[[nodiscard]] uint32_t camera_mask_for_layer(ScRenderSpace space,
                                             ScRenderLayer render_layer,
                                             ScSortLayer sort_layer) noexcept;
[[nodiscard]] float global_z_for_layer(ScRenderSpace space,
                                       ScRenderLayer render_layer,
                                       ScSortLayer sort_layer,
                                       int32_t sort_order) noexcept;
[[nodiscard]] uint32_t camera_mask_for_space_and_layer(ScRenderSpace space, ScSortLayer layer) noexcept;
[[nodiscard]] float global_z_for_space_and_layer(ScRenderSpace space, ScSortLayer layer, int32_t sort_order) noexcept;

/**
 * Phase 3 Runtime Coordinator (`ark.scenecontrol` standalone extension):
 *
 * Manages all 35+ native GameScene visual targets (via `ArkGameplayVisualsAPI` v1.1)
 * and all self-created `sprite.*` / `image.*` / `text.*` / `canvas.*` controller trees
 * (via `ArkGraphicsPostAPI` v1.0 + `ArkUiTreeAPI`).
 *
 * Invariants:
 *  - Compiles strictly against public SDK headers ONLY.
 *  - Enforces acyclic `SetParent` hierarchy with precomputed topological evaluation order.
 *  - Performs ZERO heap allocations and ZERO redundant text rasterizations during
 *    120Hz steady-state `update_frame()` ticks once attached.
 *  - Destroys all self-created nodes in reverse topological order and restores 100% of
 *    native target baselines on `teardown()` (scene exit / retry / song switch / unload).
 */
class ScLayerRuntime {
public:
    ScLayerRuntime() = default;
    ~ScLayerRuntime();

    ScLayerRuntime(const ScLayerRuntime&) = delete;
    ScLayerRuntime& operator=(const ScLayerRuntime&) = delete;

    void bind_host_apis(const ArkModContext* ctx,
                        const ArkGameplayVisualsAPI* visuals_api,
                        const ArkGraphicsPostAPI* graphics_post_api,
                        const ArkUiTreeAPI* ui_api,
                        const ArkGraphicsMediaAPI* media_api = nullptr) noexcept;

    /**
     * Parses controllers from `graph`, validates parent hierarchy (cycle detection),
     * computes topological order, evaluates `ScGraph::draws_disjoint()` for Tier-2
     * blend modes, resolves blend plans & diagnostics, and preallocates all buffers.
     */
    bool bind_graph(const ark_scenecontrol::ScGraph* graph,
                    const ScViewportMetrics& viewport = ScViewportMetrics::make_16_by_9());

    /**
     * Explicitly updates a self-created node's parent index with cycle detection.
     * Rejects self-parenting, cycles, invalid indices, or reparenting persistent native targets.
     */
    bool set_parent(size_t child_entry_idx, int32_t parent_entry_idx);

    /**
     * Attaches native targets and persistent nodes. Animated leaf sprites are
     * materialized after sampling and released when no longer visible.
     */
    bool attach_to_scene();

    /**
     * Sets the song root directory used during cold `attach_to_scene()` to resolve
     * extensionless sprite/image paths (e.g. `EGDINNE` or `Scenecontrol/foo.png`).
     */
    void set_default_fonts(std::string regular, std::string medium, std::string fallback = {},
                           std::string bold = {}, std::string mono = {}, std::string liberation = {}) {
        default_font_ = std::move(fallback);
        bold_font_ = std::move(bold);
        mono_font_ = std::move(mono);
        liberation_font_ = std::move(liberation);
        regular_font_ = std::move(regular);
        medium_font_ = std::move(medium);
    }
    void set_song_dir(std::string song_dir) { song_dir_ = std::move(song_dir); }
    [[nodiscard]] const std::string& song_dir() const noexcept { return song_dir_; }

    /**
     * Resolves an ArcCreate sprite/image asset path safely against `song_dir`, supporting
     * extensionless files under `<song_dir>/` and `<song_dir>/Scenecontrol/` as well as
     * implicit `.png`/`.jpg`/`.jpeg` fallbacks while rejecting path traversal escapes.
     */
    [[nodiscard]] static std::string resolve_sprite_asset_path(std::string_view raw_path,
                                                               std::string_view song_dir);

    /**
     * Updates viewport metrics (e.g. from `ArkSourceTimeSnapshot` screen/design dimensions).
     */
    void set_viewport(const ScViewportMetrics& viewport) noexcept {
        if (viewport_ != viewport) {
            viewport_ = viewport;
            ++viewport_revision_;
        }
    }

    /**
     * Notifies the host whether the pause menu is open so `authors_pause` restores
     * native pause button accessibility cleanly.
     */
    void set_pause_menu_suspended(bool paused) noexcept;

    /**
     * Per-frame synchronization. Unchanged nodes require no allocations.
     * Assumes `graph->sample(ctx)` has already run for the current frame.
     */
    bool update_frame(const ark_scenecontrol::ScGraph* graph, bool discontinuity) noexcept;

    /**
     * Reverse-order destruction of all self-created nodes and 100% baseline restoration
     * of all attached native targets. Safe to call repeatedly.
     */
    void teardown() noexcept;

    /**
     * Full reset (teardown + clear bound graph plan).
     */
    void reset_all() noexcept;

    [[nodiscard]] bool has_work() const noexcept { return !nodes_.empty(); }
    [[nodiscard]] bool is_attached() const noexcept { return attached_ && !pending_attachments_; }
    [[nodiscard]] bool has_pending_attachments() const noexcept { return pending_attachments_; }
    [[nodiscard]] size_t node_count() const noexcept { return nodes_.size(); }
    [[nodiscard]] size_t native_node_count() const noexcept { return native_count_; }
    [[nodiscard]] size_t self_created_node_count() const noexcept { return self_created_count_; }
    [[nodiscard]] bool tier2_draws_disjoint() const noexcept { return tier2_draws_disjoint_; }
    [[nodiscard]] bool has_authors_pause() const noexcept { return has_authors_pause_; }
    [[nodiscard]] uint64_t text_rasterize_calls() const noexcept { return text_rasterize_calls_; }
    [[nodiscard]] uint64_t renderer_recreated_events() const noexcept { return renderer_recreated_events_; }
    [[nodiscard]] const std::vector<size_t>& topo_order() const noexcept { return topo_order_; }
    [[nodiscard]] const std::vector<ScLayerDiagnostic>& diagnostics() const noexcept { return diagnostics_; }

    struct NodeInspection {
        uint32_t graph_node_id = ark_scenecontrol::kInvalidNode;
        ScLayerNodeKind kind = ScLayerNodeKind::NativeTarget;
        ArkNativeVisualTargetId native_target_id = ARK_VISUAL_TARGET_NONE;
        int32_t parent_idx = -1;
        uint64_t node_handle = 0;
        ScRenderLayer render_layer = ScRenderLayer::Overlay;
        ScSortLayer sort_layer = ScSortLayer::Default;
        int32_t local_z = 0;
        float global_z = 0.0f;
        uint32_t camera_mask = 1u;
        ScBlendPlan blend_plan{};
        ScResolvedRect resolved_rect{};
        bool active = true;
        bool has_uv_dirty_applied = false;
        uint64_t last_text_revision = 0;
        uint64_t rasterize_count = 0;
    };

    [[nodiscard]] bool inspect_node(size_t entry_idx, NodeInspection& out) const noexcept;
    [[nodiscard]] bool has_video_bg_controller() const noexcept;
    [[nodiscard]] bool video_bg_visual_state(bool& out_visible, uint32_t& out_rgba) const noexcept;

private:
    struct LayerNode {
        uint32_t graph_node_id = ark_scenecontrol::kInvalidNode;
        ScControllerDescriptor desc{};
        int32_t parent_idx = -1;

        // Channel refs into ScGraph (kInvalidNode if absent/disabled)
        uint32_t active_ref = ark_scenecontrol::kInvalidNode;
        bool has_pos = false;
        uint32_t pos_refs[9]{};
        bool has_color = false;
        uint32_t color_refs[7]{};
        bool has_layer = false;
        uint32_t layer_refs[3]{};
        bool has_text = false;
        uint32_t text_refs[3]{};
        std::string custom_font;
        bool has_rect = false;
        uint32_t rect_refs[8]{};
        bool has_texture = false;
        uint32_t tex_refs[4]{};
        bool has_track = false;
        uint32_t track_refs[6]{};
        std::string track_skin;
        std::string track_program;
        float track_skin_scale_x = 1.0f;
        float track_skin_scale_y = 1.0f;
        float track_skin_base_scale_x = 1.0f;
        float track_skin_base_scale_y = 1.0f;
        float clone_base_scale_x = 1.0f;
        float clone_base_scale_y = 1.0f;
        float native_content_w = 0.0f;
        float native_content_h = 0.0f;
        bool clone_reparented = false;
        bool on_world_camera_plane = false;
        bool world_canvas_axes = false;
        bool group_transform = false;
        bool last_parent_active = true;
        bool track_material_bound = false;
        bool track_skin_applied = false;
        bool track_warning = false;
        bool attach_warning = false;
        bool has_children = false;
        bool stream_leaf = false;
        bool wants_sprite = false;
        float reference_width = 0, reference_height = 0;
        uint64_t retry_after = 0;
        bool order_warning = false;
        uint64_t last_track_rev = 0;

        // Resolved layer/sorting/blend plan
        ScSortLayer sort_layer = ScSortLayer::Default;
        int32_t local_z = 0;
        float global_z = 0.0f;
        uint32_t camera_mask = 1u;
        ScBlendPlan blend_plan{};

        // Live host handles
        ArkNativeVisualTargetHandle native_handle{};
        uint64_t self_handle = 0;

        // Cached per-frame state for dirty-skip & zero-alloc updates
        ScResolvedRect resolved_rect{};
        bool active = true;
        bool state_pushed = false;
        bool native_label_text = false;
        ScTextLayout text_layout;
        uint64_t native_text_root = 0;
        bool native_text_active = false;
        uint64_t last_text_metrics_rev = 0;
        bool text_initialized = false;
        uint64_t last_active_rev = 0;
        uint64_t last_pos_rev = 0;
        uint64_t last_color_rev = 0;
        uint64_t last_layer_rev = 0;
        uint64_t last_rect_rev = 0;
        uint64_t last_tex_rev = 0;
        uint64_t last_text_rev = 0;
        uint64_t layout_revision = 0;
        uint64_t last_parent_layout = 0;
        uint64_t last_viewport = 0;
        float last_text_width = 0, last_text_height = 0;
        float last_font_size = 0.0f;
        float last_line_spacing = 0.0f;
        uint32_t last_text_rgba = 0xFFFFFFFFu;
        float last_uv[4]{0.0f, 0.0f, 1.0f, 1.0f};
        bool has_uv_applied = false;
        uint64_t rasterize_count = 0;
    };

    static void on_renderer_recreated_trampoline(uint64_t generation, void* user_data) noexcept;
    void on_renderer_recreated(uint64_t generation) noexcept;
    bool rebuild_topo_order();
    bool attach_self(LayerNode& node);
    void update_sprite_lifetimes(const ark_scenecontrol::ScGraph& graph, bool discontinuity);
    bool update_layer_order(LayerNode& node, const ark_scenecontrol::ScGraph& graph, bool force);
    void apply_track_skin_if_needed(LayerNode& node);
    bool update_track_material(LayerNode& node, const ark_scenecontrol::ScGraph& graph);
    bool ensure_blend_program_compiled(const ScBlendPlan& plan);
    void apply_blend_material_with_fallback(LayerNode& ln);
    uint64_t resolve_parent_handle_for_node(const LayerNode& node) const noexcept;
    void sync_screen_overlay_plane(bool force) noexcept;
    const char* select_font(const LayerNode& node, ArkRichTextDesc& desc) const;
    bool draw_native_text(LayerNode& node, const ark_scenecontrol::ScGraph& graph, std::string_view text, uint32_t rgba);
    void release_text(LayerNode& node) noexcept;
    void apply_native_node_frame(LayerNode& node, const ark_scenecontrol::ScGraph& graph, bool force) noexcept;
    void apply_self_node_frame(LayerNode& node, const ark_scenecontrol::ScGraph& graph,
                               const ScResolvedRect& parent_rect, bool force) noexcept;

    const ArkModContext* ctx_ = nullptr;
    const ArkGameplayVisualsAPI* visuals_api_ = nullptr;
    const ArkGraphicsPostAPI* graphics_post_api_ = nullptr;
    const ArkUiTreeAPI* ui_api_ = nullptr;
    const ArkGraphicsMediaAPI* media_api_ = nullptr;

    template <class T>
    struct FrameGeometry {
        T value{};
        uint64_t revision = 0;
        bool queried = false;
        bool valid = false;
        void update(const T& next, bool ok) noexcept {
            if (valid != ok || (ok && std::memcmp(&value, &next, sizeof(T)) != 0)) ++revision;
            value = next;
            valid = ok;
            queried = true;
        }
    };
    std::array<FrameGeometry<ArkScreenRect2D>, 2> jackets_{};
    FrameGeometry<ArkCameraPlane> camera_plane_{};
    uint64_t viewport_revision_ = 1;
    ScViewportMetrics viewport_ = ScViewportMetrics::make_16_by_9();
    std::vector<LayerNode> nodes_;
    std::vector<size_t> topo_order_;
    std::vector<ScLayerDiagnostic> diagnostics_;
    std::string song_dir_;
    std::string regular_font_, medium_font_, default_font_, bold_font_, mono_font_, liberation_font_;
    std::vector<char> text_scratch_; // Preallocated UTF-8 scratch buffer (zero alloc on hot path)

    std::array<bool, kScBlendModeCount * 2u> compiled_programs_{};

    uint64_t scene_root_handle_ = 0;
    uint64_t world_canvas_handle_ = 0;
    uint64_t screen_canvas_handle_ = 0;
    uint64_t camera_canvas_handle_ = 0;
    uint64_t screen_overlay_plane_handle_ = 0;
    FrameGeometry<ArkCameraPlane> screen_overlay_plane_{};
    uint64_t screen_overlay_plane_vp_rev_ = 0;
    int32_t world_canvas_entry_idx_ = -1;
    int32_t screen_canvas_entry_idx_ = -1;
    int32_t camera_canvas_entry_idx_ = -1;
    uint64_t renderer_cb_token_ = 0;

    uint64_t frame_number_ = 0;
    uint64_t retry_attachments_after_ = 0;
    unsigned attachment_failures_ = 0;
    bool attached_ = false;
    bool pending_attachments_ = false;
    bool tier2_draws_disjoint_ = true;
    bool use_arm_fbfetch_ = false;
    uint32_t cached_post_caps_ = 0;
    bool has_authors_pause_ = false;
    bool has_track_targets_ = false;
    bool has_world_overlay_ui_ = false;
    bool pending_renderer_rebuild_ = false;
    bool pause_suspended_ = false;

    size_t native_count_ = 0;
    size_t self_created_count_ = 0;
    uint64_t text_rasterize_calls_ = 0;
    uint64_t renderer_recreated_events_ = 0;
};

/**
 * Source-time synchronized VideoBackground coordinator with automatic NoteGroup
 * far-entrance depth-clip activation (`ARK_NOTE_DEPTH_CLIP_ENTRANCE_PLANE`).
 * Strictly zero-allocation on 120Hz `sync_frame()` calls.
 */
class ScVideoBackgroundController {
public:
    ScVideoBackgroundController() = default;
    ~ScVideoBackgroundController();

    ScVideoBackgroundController(const ScVideoBackgroundController&) = delete;
    ScVideoBackgroundController& operator=(const ScVideoBackgroundController&) = delete;

    void bind_host_apis(const ArkModContext* ctx,
                        const ArkGameplayVisualsAPI* visuals_api,
                        const ArkNoteGroupRenderAPI* notegroup_api = nullptr,
                        ScNoteGroupAdapter* notegroup_adapter = nullptr) noexcept;

    void set_entrance_clip_plane(const float plane[4]) noexcept;

    bool attach(std::string_view resource_id, int32_t offset_ms = 0);

    bool sync_frame(double source_ms,
                    float rate,
                    bool paused,
                    bool discontinuity,
                    bool visible = true,
                    uint32_t color_rgba = 0xFFFFFFFFu) noexcept;

    void release() noexcept;

    [[nodiscard]] bool is_active() const noexcept { return active_; }
    [[nodiscard]] bool entrance_clip_auto_enabled() const noexcept { return entrance_clip_enabled_; }
    [[nodiscard]] ArkNativeVisualTargetHandle handle() const noexcept { return handle_; }
    [[nodiscard]] uint64_t sync_calls() const noexcept { return sync_calls_; }
    [[nodiscard]] uint64_t seek_discontinuities() const noexcept { return seek_discontinuities_; }

private:
    const ArkModContext* ctx_ = nullptr;
    const ArkGameplayVisualsAPI* visuals_api_ = nullptr;
    const ArkNoteGroupRenderAPI* notegroup_api_ = nullptr;
    ScNoteGroupAdapter* notegroup_adapter_ = nullptr;

    bool active_ = false;
    bool entrance_clip_enabled_ = false;
    bool synced_once_ = false;
    int32_t offset_ms_ = 0;
    double last_source_ms_ = 0.0;
    uint64_t sync_calls_ = 0;
    uint64_t seek_discontinuities_ = 0;
    ArkNativeVisualTargetHandle handle_{};
    // Positive Z points toward the player, the entrance is at Z = -10000.
    std::array<float, 4> entrance_plane_{0.0f, 0.0f, 1.0f, 10000.0f};
};

} // namespace ark_scenecontrol_ext
