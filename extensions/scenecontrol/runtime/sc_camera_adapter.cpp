#include "sc_camera_adapter.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace ark_scenecontrol_ext {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kHalfDegToRad = kPi / 360.0;
constexpr double kRadToDeg = 180.0 / kPi;

bool is_finite_f(float v) noexcept {
    return std::isfinite(v);
}

bool camera_event_less(const AcCameraEvent& a, const AcCameraEvent& b) noexcept {
    if (a.time_ms != b.time_ms) return a.time_ms < b.time_ms;
    if (a.duration_ms != b.duration_ms) return a.duration_ms < b.duration_ms;
    return a.order < b.order;
}

} // namespace

float ace_aspect_adjustment(float aspect) noexcept {
    if (!std::isfinite(aspect) || aspect <= 1e-4f) return 0.0f;
    const float adj = (16.0f / aspect - 9.0f) / 3.0f;
    return std::clamp(adj, 0.0f, 1.0f);
}

AceResetGeometry compute_ace_reset_geometry(float aspect) noexcept {
    AceResetGeometry g{};
    g.aspect_adjustment = ace_aspect_adjustment(aspect);
    g.reset_z = 9.0f - g.aspect_adjustment;
    g.reset_pitch_deg = 26.565f + (27.378f - 26.565f) * g.aspect_adjustment;
    g.reset_fov_deg = 50.0f + 15.0f * g.aspect_adjustment;
    g.level_correction_deg =
        g.reset_pitch_deg -
        static_cast<float>(std::atan2(14.5, 20.0 + static_cast<double>(g.reset_z)) * kRadToDeg);
    return g;
}

ScQuat quat_multiply(const ScQuat& a, const ScQuat& b) noexcept {
    return ScQuat{
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

ScQuat quat_axis_deg(double degrees, unsigned axis) noexcept {
    const double half = degrees * kHalfDegToRad;
    const double s = std::sin(half);
    const double c = std::cos(half);
    return ScQuat{
        axis == 0 ? s : 0.0,
        axis == 1 ? s : 0.0,
        axis == 2 ? s : 0.0,
        c,
    };
}

ScQuat unity_euler_zxy_to_quat(double rx_deg, double ry_deg, double rz_deg) noexcept {
    // Unity Quaternion.Euler applies Z, then X, then Y: q = Ry * Rx * Rz
    return quat_multiply(quat_multiply(quat_axis_deg(ry_deg, 1), quat_axis_deg(rx_deg, 0)),
                         quat_axis_deg(rz_deg, 2));
}

ScQuat unity_to_cocos_camera_quat(const ScQuat& ace_quat) noexcept {
    // Reflect world X and switch from Unity +Z forward to Cocos -Z forward:
    // Sx * R * Sz = (Sx * R * Sx) * Ry(180 deg)
    const ScQuat reflected{ace_quat.x, -ace_quat.y, -ace_quat.z, ace_quat.w};
    const ScQuat native = quat_multiply(reflected, ScQuat{0.0, 1.0, 0.0, 0.0});
    const double sign = (native.w < 0.0) ? -1.0 : 1.0;
    return ScQuat{sign * native.x, sign * native.y, sign * native.z, sign * native.w};
}

bool build_camera_view_proj(const ArkCameraPose& pose,
                            float aspect,
                            ScCameraViewProj& out) noexcept {
    if (!std::isfinite(aspect) || aspect <= 1e-4f) return false;
    if (!is_finite_f(pose.pos_x) || !is_finite_f(pose.pos_y) || !is_finite_f(pose.pos_z) ||
        !is_finite_f(pose.quat_x) || !is_finite_f(pose.quat_y) ||
        !is_finite_f(pose.quat_z) || !is_finite_f(pose.quat_w) ||
        !is_finite_f(pose.fov_deg)) {
        return false;
    }

    const double qlen = std::sqrt(
        static_cast<double>(pose.quat_x) * pose.quat_x +
        static_cast<double>(pose.quat_y) * pose.quat_y +
        static_cast<double>(pose.quat_z) * pose.quat_z +
        static_cast<double>(pose.quat_w) * pose.quat_w);
    if (qlen <= 1e-9) return false;
    const double x = pose.quat_x / qlen;
    const double y = pose.quat_y / qlen;
    const double z = pose.quat_z / qlen;
    const double w = pose.quat_w / qlen;

    // Camera-to-world rotation matrix R (column-major): R = [right, up, back]
    const double r00 = 1.0 - 2.0 * (y * y + z * z);
    const double r10 = 2.0 * (x * y + w * z);
    const double r20 = 2.0 * (x * z - w * y);

    const double r01 = 2.0 * (x * y - w * z);
    const double r11 = 1.0 - 2.0 * (x * x + z * z);
    const double r21 = 2.0 * (y * z + w * x);

    const double r02 = 2.0 * (x * z + w * y);
    const double r12 = 2.0 * (y * z - w * x);
    const double r22 = 1.0 - 2.0 * (x * x + y * y);

    // View = R^T * T(-pos)
    const double px = pose.pos_x;
    const double py = pose.pos_y;
    const double pz = pose.pos_z;
    double v[16]{};
    v[0] = r00; v[4] = r10; v[8]  = r20; v[12] = -(r00 * px + r10 * py + r20 * pz);
    v[1] = r01; v[5] = r11; v[9]  = r21; v[13] = -(r01 * px + r11 * py + r21 * pz);
    v[2] = r02; v[6] = r12; v[10] = r22; v[14] = -(r02 * px + r12 * py + r22 * pz);
    v[3] = 0.0; v[7] = 0.0; v[11] = 0.0; v[15] = 1.0;

    // Standard OpenGL perspective projection (Cocos2d-x Camera::createPerspective)
    const double fov_rad = std::clamp<double>(pose.fov_deg, 1.0, 179.0) * kDegToRad;
    const double f = 1.0 / std::tan(fov_rad * 0.5);
    const double z_near = (pose.near_plane > 1e-3f && std::isfinite(pose.near_plane))
                              ? static_cast<double>(pose.near_plane) : 10.0;
    const double z_far = (pose.far_plane > z_near + 1.0 && std::isfinite(pose.far_plane))
                             ? static_cast<double>(pose.far_plane) : static_cast<double>(kAceFarPlaneCocos);
    double p[16]{};
    p[0] = f / static_cast<double>(aspect);
    p[5] = f;
    p[10] = (z_far + z_near) / (z_near - z_far);
    p[11] = -1.0;
    p[14] = (2.0 * z_far * z_near) / (z_near - z_far);

    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            out.view[col * 4 + row] = static_cast<float>(v[col * 4 + row]);
            out.proj[col * 4 + row] = static_cast<float>(p[col * 4 + row]);
            double s = 0.0;
            for (int k = 0; k < 4; ++k) s += p[k * 4 + row] * v[col * 4 + k];
            out.view_proj[col * 4 + row] = static_cast<float>(s);
        }
    }
    return true;
}

bool project_cocos_world_to_ndc(const ScCameraViewProj& vp,
                                float wx,
                                float wy,
                                float wz,
                                float out_ndc[3]) noexcept {
    if (!out_ndc) return false;
    const auto& m = vp.view_proj;
    const double cx = m[0] * wx + m[4] * wy + m[8]  * wz + m[12];
    const double cy = m[1] * wx + m[5] * wy + m[9]  * wz + m[13];
    const double cz = m[2] * wx + m[6] * wy + m[10] * wz + m[14];
    const double cw = m[3] * wx + m[7] * wy + m[11] * wz + m[15];
    if (!std::isfinite(cw) || std::fabs(cw) <= 1e-7) return false;
    out_ndc[0] = static_cast<float>(cx / cw);
    out_ndc[1] = static_cast<float>(cy / cw);
    out_ndc[2] = static_cast<float>(cz / cw);
    return std::isfinite(out_ndc[0]) && std::isfinite(out_ndc[1]) && std::isfinite(out_ndc[2]);
}

int32_t parse_aff_camera_ease(std::string_view ease_name) noexcept {
    if (ease_name.empty()) return 0;
    auto eq_ci = [](std::string_view a, std::string_view b) noexcept -> bool {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) !=
                std::tolower(static_cast<unsigned char>(b[i]))) {
                return false;
            }
        }
        return true;
    };
    if (eq_ci(ease_name, "qi") || eq_ci(ease_name, "cubic_in")) return 1;
    if (eq_ci(ease_name, "qo") || eq_ci(ease_name, "cubic_out")) return 2;
    if (eq_ci(ease_name, "reset")) return 3;
    if (eq_ci(ease_name, "s") || eq_ci(ease_name, "si") || eq_ci(ease_name, "so")) return 4;
    return 0; // linear ("l")
}

float eval_aff_camera_progress(const AcCameraEvent& ev, int32_t time_ms) noexcept {
    if (time_ms < ev.time_ms) return 0.0f;
    const double elapsed = static_cast<double>(time_ms) - static_cast<double>(ev.time_ms);
    if (ev.duration_ms <= 0 || elapsed >= static_cast<double>(ev.duration_ms)) return 1.0f;
    const float p = static_cast<float>(elapsed / static_cast<double>(ev.duration_ms));
    if (ev.ease == 1) return p * p * p;
    if (ev.ease == 2) {
        const float q = p - 1.0f;
        return q * q * q + 1.0f;
    }
    if (ev.ease == 4) return p * p * (3.0f - 2.0f * p);
    return p;
}

void CameraMotionCursor::bind(std::span<const AcCameraEvent> events) {
    events_.assign(events.begin(), events.end());
    std::stable_sort(events_.begin(), events_.end(), camera_event_less);
    active_indices_.assign(events_.size(), 0);
    next_index_ = 0;
    active_count_ = 0;
    last_time_ms_ = 0;
    sampled_ = false;
    completed_ = {};
    completed_mirrored_ = {};
}

void CameraMotionCursor::clear() noexcept {
    events_.clear();
    active_indices_.clear();
    next_index_ = 0;
    active_count_ = 0;
    last_time_ms_ = 0;
    sampled_ = false;
    completed_ = {};
    completed_mirrored_ = {};
}

void CameraMotionCursor::add_motion(CameraMotionSample& out,
                                    const AcCameraEvent& ev,
                                    float progress,
                                    bool apply_mirror) noexcept {
    // Exact ArcCreate CameraService.cs:199-200 & AffChartReader.Line.cs:270-280:
    // AFF camera(t, mx, my, mz, rx, ry, rz, ease, dur) maps:
    //   rotation.x (Unity pitch) = ResetRotation.x - cam.Rotate.y  (ev.ry, unmirrored)
    //   rotation.y (Unity yaw)   = 180             - cam.Rotate.x  (ev.rx, mirrored)
    //   rotation.z (Unity roll)  = 0               + cam.Rotate.z  (ev.rz, mirrored)
    const float mx = apply_mirror ? -1.0f : 1.0f;
    const float mr = apply_mirror ? -1.0f : 1.0f;
    out.move[0] += ev.tx * progress * mx;
    out.move[1] += ev.ty * progress;
    out.move[2] += ev.tz * progress;
    out.rotation[0] += ev.ry * progress;
    out.rotation[1] += ev.rx * progress * mr;
    out.rotation[2] += ev.rz * progress * mr;
}

void CameraMotionCursor::complete_event(const AcCameraEvent& ev) noexcept {
    add_motion(completed_, ev, 1.0f, /*apply_mirror=*/false);
    add_motion(completed_mirrored_, ev, 1.0f, /*apply_mirror=*/!ev.ignore_mirror);
}

void CameraMotionCursor::sample(int32_t time_ms, bool mirror, CameraMotionSample& out) noexcept {
    if (events_.empty()) {
        out = CameraMotionSample{};
        out.time_ms = time_ms;
        last_time_ms_ = time_ms;
        sampled_ = true;
        return;
    }

    // Rewind / backward seek: binary-search upper bound of time_ms, walk back to preceding reset
    if (sampled_ && time_ms < last_time_ms_) {
        size_t first = 0;
        size_t last = events_.size();
        while (first < last) {
            const size_t mid = first + ((last - first) >> 1);
            if (events_[mid].time_ms <= time_ms) first = mid + 1;
            else last = mid;
        }
        while (first > 0 && events_[--first].ease != 3) {}
        next_index_ = first;
        active_count_ = 0;
        completed_ = {};
        completed_mirrored_ = {};
    }

    // Advance newly reached events (resets clear prior sum while keeping their own offset!)
    while (next_index_ < events_.size() && events_[next_index_].time_ms <= time_ms) {
        const size_t idx = next_index_++;
        const AcCameraEvent& ev = events_[idx];
        if (ev.ease == 3) {
            completed_ = {};
            completed_mirrored_ = {};
            active_count_ = 0;
        }
        const double elapsed = static_cast<double>(time_ms) - static_cast<double>(ev.time_ms);
        if (ev.duration_ms <= 0 || elapsed >= static_cast<double>(ev.duration_ms)) {
            complete_event(ev);
        } else {
            active_indices_[active_count_++] = static_cast<int32_t>(idx);
        }
    }

    out = mirror ? completed_mirrored_ : completed_;
    out.time_ms = time_ms;
    out.manual = (next_index_ > 0 && events_[next_index_ - 1].ease != 3);

    size_t kept = 0;
    for (size_t i = 0; i < active_count_; ++i) {
        const size_t idx = static_cast<size_t>(active_indices_[i]);
        const AcCameraEvent& ev = events_[idx];
        const float p = eval_aff_camera_progress(ev, time_ms);
        add_motion(out, ev, p, mirror && !ev.ignore_mirror);
        const double elapsed = static_cast<double>(time_ms) - static_cast<double>(ev.time_ms);
        if (ev.duration_ms <= 0 || elapsed >= static_cast<double>(ev.duration_ms)) {
            complete_event(ev);
        } else {
            active_indices_[kept++] = static_cast<int32_t>(idx);
        }
    }
    active_count_ = kept;
    last_time_ms_ = time_ms;
    sampled_ = true;
}

ScCameraAdapter::~ScCameraAdapter() {
    release();
}

void ScCameraAdapter::bind_host_api(const ArkModContext* ctx, const ArkGameplayVisualsAPI* api) noexcept {
    if (lease_id_ != 0 && (ctx_ != ctx || api_ != api)) {
        release();
    }
    ctx_ = ctx;
    api_ = api;
}

void ScCameraAdapter::bind_aff_cameras(std::span<const AcCameraEvent> events) {
    cursor_.bind(events);
    pose_sampled_ = false;
    current_tilt_ = 0.0f;
}

void ScCameraAdapter::configure_aspect(float aspect) noexcept {
    reset_ = compute_ace_reset_geometry(aspect);
}

void ScCameraAdapter::bind_graph(const ark_scenecontrol::ScGraph* graph) noexcept {
    has_sc_camera_ = false;
    sc_has_position_ = false;
    sc_has_camera_mod_ = false;
    sc_active_ref_ = ark_scenecontrol::kInvalidNode;
    for (auto& r : sc_pos_refs_) r = ark_scenecontrol::kInvalidNode;
    sc_fov_ref_ = ark_scenecontrol::kInvalidNode;
    sc_tilt_ref_ = ark_scenecontrol::kInvalidNode;

    if (!graph) return;
    for (uint32_t uid : graph->controller_nodes()) {
        if (!graph->node_is_runnable(uid)) continue;
        std::string_view type = graph->node_type(uid);
        if (!type.empty() && type.front() == '$') type.remove_prefix(1);
        if (type != "camera") continue;

        has_sc_camera_ = true;
        int32_t ref = -1;
        if (graph->property_ref(uid, 1, &ref) && ref >= 0) {
            sc_active_ref_ = static_cast<uint32_t>(ref);
        }

        ark_scenecontrol::ScModuleSpan pos_span{};
        if (graph->module_span(uid, ark_scenecontrol::ScModuleId::Position, &pos_span) &&
            pos_span.present && pos_span.enabled && pos_span.prop_count >= 6) {
            sc_has_position_ = true;
            for (uint32_t k = 0; k < 6; ++k) {
                int32_t pref = -1;
                if (graph->property_ref(uid, static_cast<size_t>(pos_span.first_prop) + k, &pref) && pref >= 0) {
                    sc_pos_refs_[k] = static_cast<uint32_t>(pref);
                }
            }
        }

        ark_scenecontrol::ScModuleSpan cam_span{};
        if (graph->module_span(uid, ark_scenecontrol::ScModuleId::Camera, &cam_span) &&
            cam_span.present && cam_span.enabled && cam_span.prop_count >= 2) {
            sc_has_camera_mod_ = true;
            int32_t fref = -1, tref = -1;
            if (graph->property_ref(uid, cam_span.first_prop, &fref) && fref >= 0) {
                sc_fov_ref_ = static_cast<uint32_t>(fref);
            }
            if (graph->property_ref(uid, static_cast<size_t>(cam_span.first_prop) + 1u, &tref) && tref >= 0) {
                sc_tilt_ref_ = static_cast<uint32_t>(tref);
            }
        }
        break;
    }
}

void ScCameraAdapter::read_sc_camera_inputs(const ark_scenecontrol::ScGraph& graph,
                                            ExternalCameraInputs& out) const noexcept {
    out = ExternalCameraInputs{};
    if (!has_sc_camera_) return;
    if (sc_active_ref_ != ark_scenecontrol::kInvalidNode) {
        out.active = graph.number_value_or(sc_active_ref_, 1.0f) >= 0.5f;
    }
    if (!out.active) {
        out.fov_offset_deg = 0.0f;
        out.tilt_factor = 1.0f;
        return;
    }
    if (sc_has_position_) {
        for (int i = 0; i < 3; ++i) {
            if (sc_pos_refs_[i] != ark_scenecontrol::kInvalidNode) {
                out.position[i] = graph.number_value_or(sc_pos_refs_[i], 0.0f);
            }
            if (sc_pos_refs_[3 + i] != ark_scenecontrol::kInvalidNode) {
                out.rotation[i] = graph.number_value_or(sc_pos_refs_[3 + i], 0.0f);
            }
        }
    }
    if (sc_has_camera_mod_) {
        if (sc_fov_ref_ != ark_scenecontrol::kInvalidNode) {
            out.fov_offset_deg = graph.number_value_or(sc_fov_ref_, 0.0f);
        }
        if (sc_tilt_ref_ != ark_scenecontrol::kInvalidNode) {
            out.tilt_factor = graph.number_value_or(sc_tilt_ref_, 1.0f);
        }
    }
}

float ScCameraAdapter::compute_follow_tilt(const CameraMotionSample& motion,
                                           float factor,
                                           bool discontinuity) const noexcept {
    if (!pose_sampled_ || discontinuity || motion.manual || motion.time_ms < last_motion_.time_ms) {
        return 0.0f;
    }
    if (motion.time_ms == last_motion_.time_ms) {
        return current_tilt_;
    }
    const float x = std::clamp(motion.held_arc_x / 4.25f, -1.0f, 1.0f);
    const float target = -0.05f * x;
    const float delta = target - current_tilt_;
    const double elapsed = static_cast<double>(motion.time_ms) - static_cast<double>(last_motion_.time_ms);
    const float step = (elapsed >= 100.0) ? 0.6f : static_cast<float>(0.006 * elapsed);
    const float next = (std::fabs(delta) < 0.001f) ? target : (current_tilt_ + step * delta);
    return next * factor;
}

bool ScCameraAdapter::compose_pose(const CameraMotionSample& motion,
                                   const ExternalCameraInputs& ext,
                                   bool discontinuity,
                                   ArkCameraPose& out_pose) noexcept {
    for (int i = 0; i < 3; ++i) {
        if (!is_finite_f(motion.move[i]) || !is_finite_f(motion.rotation[i]) ||
            !is_finite_f(ext.position[i]) || !is_finite_f(ext.rotation[i])) {
            return false;
        }
    }
    if (!is_finite_f(ext.fov_offset_deg) || !is_finite_f(ext.tilt_factor)) return false;

    const float tilt = compute_follow_tilt(motion, ext.tilt_factor, discontinuity);
    if (!is_finite_f(tilt)) return false;

    const float pos_x = motion.move[0] - 100.0f * ext.position[0];
    const float pos_y = 900.0f + motion.move[1] + 100.0f * ext.position[1];
    const float pos_z = 100.0f * reset_.reset_z + motion.move[2] + 100.0f * ext.position[2];

    ScQuat correction = quat_axis_deg(static_cast<double>(reset_.level_correction_deg), 0);
    if (std::fabs(tilt) > 1e-7f) {
        const double pitch = static_cast<double>(reset_.reset_pitch_deg - reset_.level_correction_deg) * kDegToRad;
        const double c = std::cos(pitch);
        const double half = 0.5 * std::atan2(static_cast<double>(tilt), (1.0 - static_cast<double>(tilt)) * c);
        const double s = std::sin(half);
        const ScQuat follow{0.0, -std::sin(pitch) * s, -c * s, std::cos(half)};
        correction = quat_multiply(follow, correction);
    }

    const ScQuat ext_rot = unity_euler_zxy_to_quat(ext.rotation[0], ext.rotation[1], ext.rotation[2]);
    const ScQuat roll = quat_axis_deg(static_cast<double>(motion.rotation[2]), 2);
    const ScQuat pitch_yaw = unity_euler_zxy_to_quat(
        static_cast<double>(reset_.reset_pitch_deg) - static_cast<double>(motion.rotation[0]),
        180.0 - static_cast<double>(motion.rotation[1]),
        0.0);
    const ScQuat ace = quat_multiply(quat_multiply(correction, ext_rot), quat_multiply(roll, pitch_yaw));
    const ScQuat native_q = unity_to_cocos_camera_quat(ace);

    const float eff_fov = std::clamp(reset_.reset_fov_deg + ext.fov_offset_deg, 1.0f, 179.0f);

    std::memset(&out_pose, 0, sizeof(out_pose));
    out_pose.struct_size = static_cast<uint32_t>(sizeof(ArkCameraPose));
    out_pose.flags = ARK_CAMERA_POSE_FLAG_POSITION |
                     ARK_CAMERA_POSE_FLAG_QUATERNION |
                     ARK_CAMERA_POSE_FLAG_FOV |
                     ARK_CAMERA_POSE_FLAG_ABSOLUTE_FOV |
                     ARK_CAMERA_POSE_FLAG_FAR_PLANE |
                     ARK_CAMERA_POSE_FLAG_DISABLE_AUTO_AIM |
                     (discontinuity ? ARK_CAMERA_POSE_FLAG_REPROJECT : 0u);
    out_pose.pos_x = pos_x;
    out_pose.pos_y = pos_y;
    out_pose.pos_z = pos_z;
    out_pose.quat_x = static_cast<float>(native_q.x);
    out_pose.quat_y = static_cast<float>(native_q.y);
    out_pose.quat_z = static_cast<float>(native_q.z);
    out_pose.quat_w = static_cast<float>(native_q.w);
    out_pose.fov_deg = eff_fov;
    out_pose.far_plane = kAceFarPlaneCocos;
    out_pose.near_plane = 0.0f;

    last_motion_ = motion;
    current_tilt_ = tilt;
    last_pose_ = out_pose;
    pose_sampled_ = true;
    return true;
}

ArkGameplayVisualsStatus ScCameraAdapter::update_and_push(const ark_scenecontrol::ScGraph* graph,
                                                          int32_t source_time_ms,
                                                          bool mirror,
                                                          bool discontinuity,
                                                          bool has_held_arc,
                                                          float held_arc_x) noexcept {
    if (!has_work()) return ARK_GAMEPLAY_VISUALS_OK;
    if (!api_ || !ctx_) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;

    if (lease_id_ == 0) {
        if (!api_->acquire_camera_control) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        const ArkGameplayVisualsStatus acq = api_->acquire_camera_control(ctx_, &lease_id_);
        if (acq != ARK_GAMEPLAY_VISUALS_OK) {
            lease_id_ = 0;
            return acq;
        }
    }

    CameraMotionSample motion{};
    cursor_.sample(source_time_ms, mirror, motion);
    motion.held_arc_x = has_held_arc ? held_arc_x : 0.0f;

    ExternalCameraInputs ext{};
    if (graph && has_sc_camera_) {
        read_sc_camera_inputs(*graph, ext);
    }

    ArkCameraPose pose{};
    if (!compose_pose(motion, ext, discontinuity, pose)) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }

    if (!api_->set_camera_pose) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    return api_->set_camera_pose(ctx_, lease_id_, &pose);
}

void ScCameraAdapter::release() noexcept {
    if (lease_id_ != 0 && api_ && api_->release_camera_control && ctx_) {
        (void)api_->release_camera_control(ctx_, lease_id_);
    }
    lease_id_ = 0;
    pose_sampled_ = false;
    current_tilt_ = 0.0f;
}

void ScCameraAdapter::reset_state() noexcept {
    release();
    cursor_.clear();
    has_sc_camera_ = false;
    sc_has_position_ = false;
    sc_has_camera_mod_ = false;
    last_motion_ = {};
    last_pose_ = {};
}

} // namespace ark_scenecontrol_ext
