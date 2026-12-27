#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/activation.hpp"
#include "ark/core/core_facets.hpp"
#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_note_group_render_api.h"
#include "game/resolved_bindings.hpp"
#include "game/views/cocos_views.hpp"
#include "note_pipeline/note_pipeline_port.hpp"

namespace ark::runtime {

class ISandboxIsolationPort;

struct NoteGroupRenderServiceConfig {
    ISandboxIsolationPort* isolator = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
    core::ILogger* logger = nullptr;
};

/**
 * Lock-Free 120Hz TimingGroup Note Rendering, ArcPalette & Depth-Clip Kernel Service.
 *
 * Pre-allocates a contiguous `TimingGroupRenderState[group_count]` array once at
 * `begin_group_session` so 120Hz `set_group_render_state` and Cocos `Node::visit` hooks
 * perform zero heap allocations and zero per-note mutex locks.
 * Every write entry point enforces `OnlineSyncIsolator::protect_write()`.
 */
class NoteGroupRenderService {
public:
    using VisitFn = bindings::CocosVisitFn;

    struct TimingGroupRenderState {
        std::array<float, 16> matrix{
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
        };
        std::array<float, 16> individual{
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
        };
        std::array<float, 4> color{1.0f, 1.0f, 1.0f, 1.0f};
        float angle_x = 0.0f;
        float angle_y = 0.0f;
        float drop_rate = 0.0f;
        float arc_gain = 1.0f;
        uint32_t active_flags = 0;
        uint32_t static_flags = 0;
        uint32_t revision = 0;
        bool visible = true;
        bool matrix_is_identity = true;
        bool individual_is_identity = true;
        bool color_is_white = true;
        float depth_multiplier = 1.0f;
        float depth_offset = 0.0f;
        bool sampled_floor = false;
        float frame_floor = 0.0f;
    };

    explicit NoteGroupRenderService(NoteGroupRenderServiceConfig config = {});
    ~NoteGroupRenderService();

    NoteGroupRenderService(const NoteGroupRenderService&) = delete;
    NoteGroupRenderService& operator=(const NoteGroupRenderService&) = delete;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    [[nodiscard]] const bindings::ResolvedBindings& resolved_bindings() const noexcept {
        return bindings_.get();
    }

    bool install_visit_hooks(const core::RttiResolver& resolver,
                             core::NativeHookRegistry& hook_registry,
                             core::ILogger* logger = nullptr);
    void uninstall_visit_hooks();
    [[nodiscard]] bool visit_hooks_installed() const noexcept { return visit_hooks_installed_; }

    bool export_to_mod_bus(core::ModBus& bus);
    void unexport();
    [[nodiscard]] const ArkNoteGroupRenderAPI& api_table() const noexcept { return api_; }

    static NoteGroupRenderService* active_instance() noexcept;

    /* Run / TrackLayer lifecycle hooks (called by GameplayModule & ChartCompilationService) */
    void set_active_run_context(void* scene, uint64_t run_id) noexcept;
    void on_scene_exit(void* scene) noexcept;
    void on_sandbox_mode_changed(ArkSandboxMode mode) noexcept;
    void on_track_layer_visit_begin(void* track_layer, uint32_t camera_mask) noexcept;
    [[nodiscard]] bool has_visit_hook(StockNoteKind kind) const noexcept {
        const auto index = static_cast<size_t>(kind);
        return index < visit_hook_handles_.size() && visit_hook_handles_[index] != 0;
    }
    [[nodiscard]] std::optional<int32_t> point_depth_for_render(void* logic_note) const noexcept;
    using FloorPositionFn = float (*)(const void*, int32_t, int32_t);
    void visit_displaced_notes(void* track_layer, void* renderer, const float* parent_transform,
                               uint32_t parent_flags, uint16_t camera_mask,
                               const NotePipelineVTables& types, FloorPositionFn floor_position) noexcept;
    void on_track_layer_visit_end(void* track_layer) noexcept;
    [[nodiscard]] std::optional<float> held_arc_x_snapshot() const noexcept;

    /* ArcPalette bridge for ChartCompilationService */
    [[nodiscard]] bool map_authored_arc_color(int32_t authored_id, int32_t& out_safe_id) const noexcept;
    void record_arc_color_state(void* color_state, int32_t authored_id) noexcept;
    [[nodiscard]] bool resolve_arc_palette_rgb(const void* logic_arc,
                                               uint32_t& out_high_rgb,
                                               uint32_t& out_low_rgb,
                                               bool& out_has_high,
                                               bool& out_has_low) const noexcept;

    /* C-ABI implementation methods */
    [[nodiscard]] uint32_t get_capabilities() const noexcept;
    ArkNoteGroupRenderStatus begin_group_session(const ArkModContext* ctx,
                                                 uint32_t group_count,
                                                 uint64_t* out_session_id);
    ArkNoteGroupRenderStatus end_group_session(const ArkModContext* ctx, uint64_t session_id);
    ArkNoteGroupRenderStatus set_group_render_state(const ArkModContext* ctx,
                                                    uint64_t session_id,
                                                    uint32_t group_id,
                                                    const ArkNoteGroupRenderState* state) noexcept;
    ArkNoteGroupRenderStatus set_arc_palette(const ArkModContext* ctx,
                                             uint64_t session_id,
                                             const ArkArcColorEntry* entries,
                                             size_t count);
    ArkNoteGroupRenderStatus set_note_depth_clip(const ArkModContext* ctx,
                                                 uint64_t session_id,
                                                 uint32_t clip_mask,
                                                 const float entrance_plane[4]);
    ArkNoteGroupRenderStatus reproject_groups(const ArkModContext* ctx, uint64_t session_id);
    ArkNoteGroupRenderStatus stage_chart_build_palette(const ArkModContext* ctx,
                                                       const ArkChartBuildPaletteDesc* desc,
                                                       const ArkArcColorEntry* entries,
                                                       size_t count);
    void unregister_mod(const char* mod_id);

    /* Hot-path visit handlers (invoked from vtable slot 103 hooks & host unit tests) */
    void handle_render_note_visit(StockNoteKind kind,
                                  void* render_note,
                                  void* renderer,
                                  const float* parent_transform,
                                  uint32_t parent_flags,
                                  uint16_t camera_mask,
                                  VisitFn orig) noexcept;
    void handle_arc_segment_visit(void* arc_segment,
                                  void* renderer,
                                  const float* parent_transform,
                                  uint32_t parent_flags,
                                  uint16_t camera_mask,
                                  VisitFn orig) noexcept;

    /* Depth-clip real shader backend binding & renderer-recreated invalidation */
    void bind_depth_clip_backend(NoteDepthClipBackend backend);
    void notify_depth_clip_renderer_recreated() noexcept;

    /* Test inspection & synthetic shader injection helpers */
    void set_depth_clip_program_state_for_test(void* state) noexcept {
        depth_clip_program_state_ = state;
        depth_clip_test_override_ = (state != nullptr);
    }
    [[nodiscard]] bool has_active_session() const noexcept {
        return session_active_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint32_t active_group_count() const noexcept {
        return session_active_.load(std::memory_order_acquire) ? static_cast<uint32_t>(groups_.size()) : 0u;
    }
    [[nodiscard]] const TimingGroupRenderState* inspect_group_state(uint32_t group_id) const noexcept {
        if (!session_active_.load(std::memory_order_acquire) || group_id >= groups_.size()) return nullptr;
        return &groups_[group_id];
    }
    [[nodiscard]] uint32_t depth_clip_mask() const noexcept { return depth_clip_mask_; }
    [[nodiscard]] std::array<float, 4> entrance_plane() const noexcept { return entrance_plane_; }
    [[nodiscard]] uint64_t reproject_epoch() const noexcept { return reproject_epoch_; }

private:
    struct ArcColorStateMapping {
        const void* color_state = nullptr;
        int32_t authored_id = 0;
        bool shared = false;
    };

    enum class VisitClassKind : uint8_t {
        RenderTap = 0,
        RenderHold = 1,
        RenderArc = 2,
        RenderArcTap = 3,
        RenderFlick = 4,
        ArcSegment = 5,
        Count = 6,
    };

    void init_api_table();
    ArkNoteGroupRenderStatus authenticate(const ArkModContext* ctx,
                                          std::string_view& out_mod_id,
                                          core::OwnerToken& out_owner) const noexcept;
    ArkNoteGroupRenderStatus enforce_offline_write(std::string_view reason, bool hot_path) noexcept;
    void clear_session_state_locked() noexcept;
    void clear_staged_palette_locked() noexcept;
    [[nodiscard]] const ArkArcColorEntry* find_palette_entry(int32_t authored_id) const noexcept;
    [[nodiscard]] const ArkArcColorEntry* palette_for_arc(const void* logic_arc) const noexcept;

    NoteGroupRenderServiceConfig cfg_;
    bindings::BindingsHolder bindings_{};
    core::ModBus* bus_ = nullptr;
    bool exported_ = false;
    ArkNoteGroupRenderAPI api_{};

    core::NativeHookRegistry* hook_registry_ = nullptr;
    std::array<uint64_t, static_cast<size_t>(VisitClassKind::Count)> visit_hook_handles_{};
    bool visit_hooks_installed_ = false;

    mutable std::mutex control_mutex_;
    core::ResourceDomain ownership_;
    std::atomic<bool> session_active_{false};
    uint64_t active_session_id_ = 0;
    uint64_t next_session_id_ = 1;
    std::string session_owner_mod_;
    core::OwnerToken session_owner_token_;
    void* active_scene_ = nullptr;
    uint64_t active_run_id_ = 0;
    bool write_latched_ = false;
    uint64_t write_latched_run_id_ = 0;

    /* Pre-allocated contiguous render state (GL thread hot-path, zero allocs per frame) */
    std::vector<TimingGroupRenderState> groups_;
    std::vector<ArkArcColorEntry> arc_palette_;
    std::vector<ArcColorStateMapping> arc_color_states_;
    std::atomic<bool> staged_palette_active_{false};
    bool staged_palette_pending_ = false;
    std::string staged_palette_owner_mod_;
    std::string staged_song_id_;
    int32_t staged_difficulty_ = -1;
    uint64_t staged_scene_generation_ = 0;
    std::vector<ArkArcColorEntry> staged_arc_palette_;
    std::vector<ArcColorStateMapping> staged_arc_color_states_;
    uint32_t depth_clip_mask_ = 0;
    std::array<float, 4> entrance_plane_{0.0f, 0.0f, 0.0f, 0.0f};
    NoteDepthClipBackend depth_clip_backend_{};
    void* depth_clip_program_state_ = nullptr;
    bool depth_clip_test_override_ = false;
    uint64_t reproject_epoch_ = 0;

    /* TrackLayer visit pass state (GL thread) */
    bool in_track_layer_pass_ = false;
    bool collect_visits_ = false;
    std::vector<uintptr_t> visited_notes_;
    uint32_t current_camera_mask_ = 0;
    void* active_track_layer_ = nullptr;
    float held_arc_x_sum_ = 0.0f;
    uint32_t held_arc_count_ = 0;
    std::atomic<bool> has_last_held_arc_x_{false};
    std::atomic<float> last_held_arc_x_{0.0f};

    NoteGroupRenderService* prev_active_instance_ = nullptr;
};

} // namespace ark::runtime
