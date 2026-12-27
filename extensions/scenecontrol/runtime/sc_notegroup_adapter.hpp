#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "ark_note_group_render_api.h"
#include "../core/sc_graph.hpp"
#include "../core/sc_chart_timeline.hpp"
#include "../importer/arccreate_aff.hpp"

namespace ark_scenecontrol_ext {

/* Unity <-> Cocos NoteGroup transform & RGBA+HSV synthesis helpers (matches ArcCreate & ArcUIP) */
void unity_rotation_basis_col_major(double rx_deg,
                                    double ry_deg,
                                    double rz_deg,
                                    bool world_space,
                                    double out_r9[9]) noexcept;

bool build_cocos_notegroup_matrix(double tx, double ty, double tz,
                                  double rx_deg, double ry_deg, double rz_deg,
                                  double sx, double sy, double sz,
                                  const float* parent_mat16,
                                  float out_mat16[16]) noexcept;

bool build_cocos_individual_matrix(double rx_deg, double ry_deg, double rz_deg,
                                   double sx, double sy, double sz,
                                   float out_mat16[16]) noexcept;

void synthesize_arccreate_rgba_hsv(float r_255, float g_255, float b_255, float a_255,
                                   float dh_deg, float ds, float dv,
                                   float out_rgba[4],
                                   float* out_arc_gain = nullptr) noexcept;

[[nodiscard]] uint32_t build_static_notegroup_flags(const AcTimingGroupProps& props,
                                                    bool player_forced_theme) noexcept;

/**
 * Dirty-revision-driven NoteGroup controller & static AFF group attribute adapter.
 *
 * Works both WITH a compiled `ScGraph` (iterating ONLY dirty `tg.<id>` controllers per frame
 * with zero heap allocations) AND WITHOUT any `.sc.json`/Lua scenecontrol (applying static
 * AFF group flags such as `noarccap`/`noheightindicator`/`nohead`/`noshadow`/`noconnection`/
 * `light`/`conflict`, honoring player global forced theme priority).
 */
class ScNoteGroupAdapter {
public:
    ScNoteGroupAdapter() = default;
    ~ScNoteGroupAdapter();

    ScNoteGroupAdapter(const ScNoteGroupAdapter&) = delete;
    ScNoteGroupAdapter& operator=(const ScNoteGroupAdapter&) = delete;

    void bind_host_api(const ArkModContext* ctx, const ArkNoteGroupRenderAPI* api) noexcept;

    /* Prepare session metadata from compiled AFF (and optional ScGraph) before 120Hz loop */
    void prepare(const AcAffCompileResult* aff,
                 const ark_scenecontrol::ScGraph* graph,
                 uint32_t min_group_count,
                 bool player_forced_theme);

    void stage_build_palette(std::string_view song_id, int32_t difficulty, uint64_t scene_generation) noexcept;
    void clear_build_palette() noexcept;
    void set_player_forced_theme(bool forced) noexcept;
    void set_arc_palette_entries(std::span<const ArkArcColorEntry> entries);
    void set_depth_clip_config(uint32_t clip_mask, const float entrance_plane[4]) noexcept;

    [[nodiscard]] bool has_work() const noexcept { return has_any_work_; }
    [[nodiscard]] bool has_active_session() const noexcept { return session_id_ != 0; }
    [[nodiscard]] uint64_t session_id() const noexcept { return session_id_; }
    [[nodiscard]] uint32_t group_count() const noexcept { return group_count_; }
    [[nodiscard]] size_t bound_controller_count() const noexcept { return entries_.size(); }
    [[nodiscard]] size_t last_pushed_count() const noexcept { return last_pushed_count_; }

    /* Zero-alloc 120Hz frame step: pushes ONLY dirty groups (plus initial static groups) */
    ArkNoteGroupRenderStatus sample_and_push(const ark_scenecontrol::ScGraph* graph,
                                             bool discontinuity,
                                             bool mirror = false,
                                             float global_drop_rate = kDefaultDropRate) noexcept;

    /* Immediate fail-safe session teardown & cache cleanup (exit / retry / unload) */
    void end_session() noexcept;
    void reset_all() noexcept;

private:
    enum InputSlot : uint8_t {
        IN_ACTIVE = 0,
        IN_TX, IN_TY, IN_TZ,
        IN_RX, IN_RY, IN_RZ,
        IN_SX, IN_SY, IN_SZ,
        IN_CR, IN_CG, IN_CB, IN_CA,
        IN_CH, IN_CS, IN_CV,
        IN_ANGLE_X, IN_ANGLE_Y,
        IN_IND_RX, IN_IND_RY, IN_IND_RZ,
        IN_IND_SX, IN_IND_SY, IN_IND_SZ,
        IN_DROPRATE,
        IN_COUNT
    };

    struct StaticGroupEntry {
        uint32_t group_id = 0;
        uint32_t static_flags = 0;
        float angle_x = 0.0f;
        float angle_y = 0.0f;
        float drop_rate = 0.0f;
        bool has_angle = false;
        bool has_drop_rate = false;
        bool has_dynamic_controller = false;
        bool pushed = false;
    };

    struct BoundGroupController {
        uint32_t node_id = ark_scenecontrol::kInvalidNode;
        uint32_t group_id = 0;
        int32_t parent_entry_idx = -1; // topological parent tg entry index (if any)

        uint32_t input_refs[IN_COUNT]{};
        uint64_t last_revisions[IN_COUNT]{};
        uint32_t input_mask = 0;
        uint32_t varying_mask = 0;
        uint32_t base_state_flags = 0;

        uint64_t matrix_revision = 0;
        uint64_t parent_matrix_revision = 0;
        float aff_angle_x = 0.0f;
        float aff_angle_y = 0.0f;
        float aff_drop_rate = 0.0f;
        bool has_aff_drop_rate = false;
        bool sampled = false;
        bool active = true;

        ArkNoteGroupRenderState cached_state{};
    };

    void ensure_session_started_and_upload_static() noexcept;

    const ArkModContext* ctx_ = nullptr;
    const ArkNoteGroupRenderAPI* api_ = nullptr;
    uint64_t session_id_ = 0;
    uint32_t group_count_ = 0;
    bool has_any_work_ = false;
    bool palette_uploaded_ = false;
    bool forced_theme_ = false;
    bool mirror_ = false;
    float global_drop_rate_ = kDefaultDropRate;
    bool depth_clip_uploaded_ = false;
    bool has_depth_clip_ = false;
    uint32_t depth_clip_mask_ = 0;
    std::array<float, 4> entrance_plane_{0.0f, 0.0f, 0.0f, 0.0f};
    size_t last_pushed_count_ = 0;

    std::vector<StaticGroupEntry> static_groups_;
    std::vector<BoundGroupController> entries_;
    std::vector<ArkArcColorEntry> palette_;
};

} // namespace ark_scenecontrol_ext
