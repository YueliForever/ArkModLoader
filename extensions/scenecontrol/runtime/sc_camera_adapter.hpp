#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "ark_gameplay_visuals_api.h"
#include "../core/sc_graph.hpp"
#include "../importer/arccreate_aff.hpp"

namespace ark_scenecontrol_ext {

struct ScQuat {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double w = 1.0;
};

struct AceResetGeometry {
    float aspect_adjustment = 0.0f;
    float reset_z = 9.0f;
    float reset_pitch_deg = 26.565f;
    float reset_fov_deg = 50.0f;
    float level_correction_deg = 0.0f;
};

struct CameraMotionSample {
    float move[3]{0.0f, 0.0f, 0.0f};      // AFF hundredths of a Unity world unit (Cocos units)
    float rotation[3]{0.0f, 0.0f, 0.0f};  // AFF degrees in (Ry/pitch, Rx/yaw, Rz/roll) matching AFF camera()
    int32_t time_ms = 0;
    bool manual = false;
    float held_arc_x = 0.0f;
};

struct ExternalCameraInputs {
    float position[3]{0.0f, 0.0f, 0.0f};  // Unity world units (meters)
    float rotation[3]{0.0f, 0.0f, 0.0f};  // Unity Z-X-Y Euler degrees
    float fov_offset_deg = 0.0f;
    float tilt_factor = 1.0f;
    bool active = true;
};

inline constexpr float kAceFarPlaneCocos = 1000000.0f;

struct ScCameraViewProj {
    float view[16]{};        // Column-major Cocos3D view matrix (world -> camera)
    float proj[16]{};        // Column-major perspective projection matrix (OpenGL NDC [-1,1])
    float view_proj[16]{};   // proj * view (column-major)
};

/* Unity <-> Cocos camera math helpers (matches ArcCreate CameraService & ArcUIP camera_render) */
[[nodiscard]] float ace_aspect_adjustment(float aspect) noexcept;
[[nodiscard]] AceResetGeometry compute_ace_reset_geometry(float aspect) noexcept;
[[nodiscard]] ScQuat quat_multiply(const ScQuat& a, const ScQuat& b) noexcept;
[[nodiscard]] ScQuat quat_axis_deg(double degrees, unsigned axis) noexcept;
[[nodiscard]] ScQuat unity_euler_zxy_to_quat(double rx_deg, double ry_deg, double rz_deg) noexcept;
[[nodiscard]] ScQuat unity_to_cocos_camera_quat(const ScQuat& ace_quat) noexcept;
[[nodiscard]] bool build_camera_view_proj(const ArkCameraPose& pose,
                                          float aspect,
                                          ScCameraViewProj& out) noexcept;
[[nodiscard]] bool project_cocos_world_to_ndc(const ScCameraViewProj& vp,
                                              float wx,
                                              float wy,
                                              float wz,
                                              float out_ndc[3]) noexcept;
[[nodiscard]] int32_t parse_aff_camera_ease(std::string_view ease_name) noexcept;
[[nodiscard]] float eval_aff_camera_progress(const AcCameraEvent& ev, int32_t time_ms) noexcept;

/**
 * Zero-allocation runtime AFF `camera(...)` event cursor.
 *
 * Events are stably sorted at bind time by `(time_ms, duration_ms, order)` so shorter
 * events (including 0ms `reset`) win at identical timestamps. Supports forward incremental
 * sampling, negative-time openings, overlapping transitions, reset-with-offset, global
 * mirror with per-group `ignoremirror`, and arbitrary seek/rewind recomputation.
 */
class CameraMotionCursor {
public:
    CameraMotionCursor() = default;

    void bind(std::span<const AcCameraEvent> events);
    void clear() noexcept;

    [[nodiscard]] bool empty() const noexcept { return events_.empty(); }
    [[nodiscard]] size_t event_count() const noexcept { return events_.size(); }
    [[nodiscard]] const std::vector<AcCameraEvent>& ordered_events() const noexcept { return events_; }

    void sample(int32_t time_ms, bool mirror, CameraMotionSample& out) noexcept;

private:
    static void add_motion(CameraMotionSample& out,
                           const AcCameraEvent& ev,
                           float progress,
                           bool apply_mirror) noexcept;
    void complete_event(const AcCameraEvent& ev) noexcept;

    std::vector<AcCameraEvent> events_;
    std::vector<int32_t> active_indices_;
    size_t next_index_ = 0;
    size_t active_count_ = 0;
    int32_t last_time_ms_ = 0;
    bool sampled_ = false;
    CameraMotionSample completed_{};
    CameraMotionSample completed_mirrored_{};
};

/**
 * Composes AFF camera events, Scenecontrol `camera` controller channels, follow-tilt,
 * and 16:9<->4:3 perspective geometry into `ArkCameraPose` and publishes it over
 * `ArkGameplayVisualsAPI`.
 */
class ScCameraAdapter {
public:
    ScCameraAdapter() = default;
    ~ScCameraAdapter();

    ScCameraAdapter(const ScCameraAdapter&) = delete;
    ScCameraAdapter& operator=(const ScCameraAdapter&) = delete;

    void bind_host_api(const ArkModContext* ctx, const ArkGameplayVisualsAPI* api) noexcept;
    void bind_aff_cameras(std::span<const AcCameraEvent> events);
    void bind_graph(const ark_scenecontrol::ScGraph* graph) noexcept;
    void configure_aspect(float aspect) noexcept;

    [[nodiscard]] bool has_work() const noexcept {
        return !cursor_.empty() || has_sc_camera_;
    }
    [[nodiscard]] bool has_active_lease() const noexcept { return lease_id_ != 0; }
    [[nodiscard]] uint64_t lease_id() const noexcept { return lease_id_; }
    [[nodiscard]] const AceResetGeometry& reset_geometry() const noexcept { return reset_; }
    [[nodiscard]] const ArkCameraPose& last_pose() const noexcept { return last_pose_; }

    /* Pure math composition helper (zero heap allocations, testable without host API) */
    bool compose_pose(const CameraMotionSample& motion,
                      const ExternalCameraInputs& ext,
                      bool discontinuity,
                      ArkCameraPose& out_pose) noexcept;

    /* Acquires camera lease on first active frame and pushes composed pose via C-ABI */
    ArkGameplayVisualsStatus update_and_push(const ark_scenecontrol::ScGraph* graph,
                                             int32_t source_time_ms,
                                             bool mirror,
                                             bool discontinuity,
                                             bool has_held_arc,
                                             float held_arc_x) noexcept;

    /* Immediate fail-safe lease release & state reset (exit / retry / unload) */
    void release() noexcept;
    void reset_state() noexcept;

private:
    [[nodiscard]] float compute_follow_tilt(const CameraMotionSample& motion,
                                            float factor,
                                            bool discontinuity) const noexcept;
    void read_sc_camera_inputs(const ark_scenecontrol::ScGraph& graph,
                               ExternalCameraInputs& out) const noexcept;

    const ArkModContext* ctx_ = nullptr;
    const ArkGameplayVisualsAPI* api_ = nullptr;
    uint64_t lease_id_ = 0;

    CameraMotionCursor cursor_;
    AceResetGeometry reset_ = compute_ace_reset_geometry(16.0f / 9.0f);

    /* Resolved ScGraph camera controller channel IDs (zero-alloc hot reads) */
    bool has_sc_camera_ = false;
    bool sc_has_position_ = false;
    bool sc_has_camera_mod_ = false;
    uint32_t sc_active_ref_ = ark_scenecontrol::kInvalidNode;
    uint32_t sc_pos_refs_[6] = {
        ark_scenecontrol::kInvalidNode, ark_scenecontrol::kInvalidNode, ark_scenecontrol::kInvalidNode,
        ark_scenecontrol::kInvalidNode, ark_scenecontrol::kInvalidNode, ark_scenecontrol::kInvalidNode,
    };
    uint32_t sc_fov_ref_ = ark_scenecontrol::kInvalidNode;
    uint32_t sc_tilt_ref_ = ark_scenecontrol::kInvalidNode;

    /* Follow-tilt & pose cache state */
    bool pose_sampled_ = false;
    float current_tilt_ = 0.0f;
    CameraMotionSample last_motion_{};
    ArkCameraPose last_pose_{};
};

} // namespace ark_scenecontrol_ext
