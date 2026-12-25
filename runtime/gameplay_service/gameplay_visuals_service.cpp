#include "gameplay_service/gameplay_visuals_service.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "ark/core/signature_resolver.hpp"
#include "audio_service/audio_port.hpp"
#include "cocos312/node_abi.hpp"
#include "game/targets.hpp"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/timing_port.hpp"
#include "host/generated/ark_gameplay_visuals_api.generated.hpp"
#include "note_pipeline/note_pipeline_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kVisualsHookOwner = "ark:gameplay_visuals";
constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

struct VisualsHookGlobals {
    std::atomic<GameplayVisualsService*> owner{nullptr};
    std::atomic<GameplayVisualsService*> c_abi_owner{nullptr};
    std::atomic<void* const*> next_track_visit{nullptr};
    std::atomic<void* const*> next_camera_update{nullptr};
};

VisualsHookGlobals& visuals_hooks() {
    static VisualsHookGlobals g;
    return g;
}

void hooked_track_layer_visit(void* self, void* renderer, const float* parent_transform, uint32_t parent_flags) {
    auto& g = visuals_hooks();
    auto next = core::load_chained_next<GameplayVisualsService::TrackLayerVisitFn>(g.next_track_visit);
    auto* svc = g.owner.load(std::memory_order_acquire);
    if (!svc) {
        if (next) next(self, renderer, parent_transform, parent_flags);
        return;
    }
    svc->on_track_layer_visit(self, renderer, parent_transform, parent_flags, next);
}

void hooked_camera_controller_update(void* self, float tilt_input) {
    auto& g = visuals_hooks();
    auto next = core::load_chained_next<GameplayVisualsService::CameraControllerUpdateFn>(g.next_camera_update);
    auto* svc = g.owner.load(std::memory_order_acquire);
    if (!svc) {
        if (next) next(self, tilt_input);
        return;
    }
    svc->on_camera_controller_update(self, tilt_input, next);
}

void quat_to_mat3_col_major(const bindings::RawQuat& q, float out_m16[16]) noexcept {
    float x = q.x, y = q.y, z = q.z, w = q.w;
    const float len = std::sqrt(x * x + y * y + z * z + w * w);
    if (len > 1e-6f) {
        const float inv = 1.0f / len;
        x *= inv;
        y *= inv;
        z *= inv;
        w *= inv;
    } else {
        x = y = z = 0.0f;
        w = 1.0f;
    }
    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;

    std::memset(out_m16, 0, 16 * sizeof(float));
    // Column 0 (Right)
    out_m16[0] = 1.0f - 2.0f * (yy + zz);
    out_m16[1] = 2.0f * (xy + wz);
    out_m16[2] = 2.0f * (xz - wy);
    // Column 1 (Up)
    out_m16[4] = 2.0f * (xy - wz);
    out_m16[5] = 1.0f - 2.0f * (xx + zz);
    out_m16[6] = 2.0f * (yz + wx);
    // Column 2 (Back / +Z)
    out_m16[8]  = 2.0f * (xz + wy);
    out_m16[9]  = 2.0f * (yz - wx);
    out_m16[10] = 1.0f - 2.0f * (xx + yy);
    out_m16[15] = 1.0f;
}

ArkNativeVisualTargetId target_id_from_name(std::string_view name) noexcept {
    if (name == "scene" || name == "gamescene") return ARK_VISUAL_TARGET_SCENE;
    if (name == "track" || name == "track_layer") return ARK_VISUAL_TARGET_TRACK;
    if (name == "bg" || name == "background") return ARK_VISUAL_TARGET_BACKGROUND;
    if (name == "hud" || name == "ui_layer") return ARK_VISUAL_TARGET_HUD;
    if (name == "hp" || name == "hp_bar" || name == "hpbar") return ARK_VISUAL_TARGET_HP_BAR;
    if (name == "pause" || name == "pause_button") return ARK_VISUAL_TARGET_PAUSE_BUTTON;
    if (name == "song_title" || name == "title") return ARK_VISUAL_TARGET_SONG_TITLE;
    if (name == "song_composer" || name == "artist" || name == "composer") return ARK_VISUAL_TARGET_SONG_COMPOSER;
    if (name == "difficulty" || name == "diff") return ARK_VISUAL_TARGET_DIFFICULTY;
    if (name == "jacket") return ARK_VISUAL_TARGET_JACKET;
    return ARK_VISUAL_TARGET_NONE;
}

bool evaluate_timing_points(const std::vector<GameplayVisualsService::MockTimingPoint>& pts,
                            double time_ms,
                            double& out_floor_pos,
                            float& out_bpm,
                            float& out_divisor) noexcept {
    if (pts.empty()) return false;
    out_bpm = pts.front().bpm;
    out_divisor = pts.front().divisor;
    double accum = 0.0;
    for (size_t i = 0; i < pts.size(); ++i) {
        const auto& seg = pts[i];
        const double seg_start = static_cast<double>(seg.start_ms);
        const double seg_end = (i + 1 < pts.size())
                                   ? static_cast<double>(pts[i + 1].start_ms)
                                   : static_cast<double>(seg.end_ms);
        if (time_ms >= seg_start) {
            out_bpm = seg.bpm;
            out_divisor = seg.divisor;
        }
        if (i == 0 && time_ms < seg_start) {
            accum += (time_ms - seg_start) * static_cast<double>(seg.bpm);
            break;
        }
        if (time_ms <= seg_start) break;
        const double upper = (i + 1 < pts.size()) ? std::min(time_ms, seg_end) : time_ms;
        accum += (upper - seg_start) * static_cast<double>(seg.bpm);
        if (time_ms <= seg_end) break;
    }
    out_floor_pos = accum;
    return true;
}

} // namespace

GameplayVisualsService::GameplayVisualsService(GameplayVisualsServiceConfig config)
    : cfg_(std::move(config)) {
    prev_active_instance_ = visuals_hooks().c_abi_owner.exchange(this, std::memory_order_acq_rel);
    init_api_table();
}

GameplayVisualsService::~GameplayVisualsService() {
    on_scene_exit(nullptr);
    uninstall_hooks();
    unexport();
    auto* expected = this;
    visuals_hooks().c_abi_owner.compare_exchange_strong(expected, prev_active_instance_, std::memory_order_acq_rel);
}

GameplayVisualsService* GameplayVisualsService::active_instance() noexcept {
    return visuals_hooks().c_abi_owner.load(std::memory_order_acquire);
}

void GameplayVisualsService::compute_perspective_mat4(float fov_deg,
                                                      float aspect,
                                                      float z_near,
                                                      float z_far,
                                                      bindings::RawMat4& out_mat) noexcept {
    out_mat.values.fill(0.0f);
    const float clamped_fov = std::clamp(fov_deg, 1.0f, 179.0f);
    const float safe_aspect = (std::isfinite(aspect) && aspect > 1e-4f) ? aspect : (16.0f / 9.0f);
    const float safe_near = (std::isfinite(z_near) && z_near > 1e-4f) ? z_near : 10.0f;
    const float safe_far = (std::isfinite(z_far) && z_far > safe_near + 1.0f) ? z_far : 1000000.0f;

    const float half_tan = std::tan(clamped_fov * 0.5f * kDegToRad);
    if (half_tan <= 1e-6f) return;
    const float f = 1.0f / half_tan;
    const float nf = 1.0f / (safe_near - safe_far);

    out_mat.values[0]  = f / safe_aspect;
    out_mat.values[5]  = f;
    out_mat.values[10] = (safe_far + safe_near) * nf;
    out_mat.values[11] = -1.0f;
    out_mat.values[14] = 2.0f * safe_far * safe_near * nf;
}

void GameplayVisualsService::create_perspective(float fov_deg,
                                                float aspect,
                                                float z_near,
                                                float z_far,
                                                bindings::RawMat4& out_mat) const noexcept {
    if (native_create_perspective_) {
        native_create_perspective_(fov_deg, aspect, z_near, z_far, &out_mat);
        return;
    }
    compute_perspective_mat4(fov_deg, aspect, z_near, z_far, out_mat);
}

void GameplayVisualsService::bind_game_image(const core::IBinaryImage& image) noexcept {
    bindings_.set_from_image(image);
    core::SignatureResolver sig(image);
    if (auto addr = sig.verify_entry(bindings::CocosFactorySignatures::kMat4CreatePerspective)) {
        native_create_perspective_ = reinterpret_cast<CreatePerspectiveFn>(*addr);
    }
}

void GameplayVisualsService::init_api_table() {
    auto fn_get_caps = +[]() -> uint32_t {
        auto* self = active_instance();
        return self ? self->get_capabilities() : 0u;
    };
    auto fn_source_time = +[](const ArkModContext* ctx, ArkSourceTimeSnapshot* out_snap) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->get_source_time_snapshot(ctx, out_snap) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_query_timing = +[](const ArkModContext* ctx, uint32_t group_id, double time_ms,
                               ArkTimingQueryResult* out_res) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->query_timing(ctx, group_id, time_ms, out_res) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_set_end = +[](const ArkModContext* ctx, double end_ms) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->set_chart_end_time_ms(ctx, end_ms) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_acquire = +[](const ArkModContext* ctx, uint64_t* out_lease) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->acquire_camera_control(ctx, out_lease) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_release = +[](const ArkModContext* ctx, uint64_t lease) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->release_camera_control(ctx, lease) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_set_pose = +[](const ArkModContext* ctx, uint64_t lease, const ArkCameraPose* pose) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->set_camera_pose(ctx, lease, pose) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_cam_plane = +[](const ArkModContext* ctx, float hw, float hh, ArkCameraPlane* out_plane) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->get_camera_plane(ctx, hw, hh, out_plane) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_target = +[](const ArkModContext* ctx, ArkNativeVisualTargetId id, const char* name,
                         ArkNativeVisualTargetHandle* out_handle) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->resolve_native_visual_target(ctx, id, name, out_handle) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_unregister = +[](const char* mod_id) {
        if (auto* self = active_instance()) self->unregister_mod(mod_id);
    };

    api_ = idl::make_ArkGameplayVisualsAPI(
        fn_get_caps,
        fn_source_time,
        fn_query_timing,
        fn_set_end,
        fn_acquire,
        fn_release,
        fn_set_pose,
        fn_cam_plane,
        fn_target,
        fn_unregister);
}

bool GameplayVisualsService::export_to_mod_bus(core::ModBus& bus) {
    if (exported_ && bus_ == &bus) return true;
    bus_ = &bus;
    exported_ = idl::export_api(*bus_, api_);
    return exported_;
}

void GameplayVisualsService::unexport() {
    if (exported_ && bus_) {
        idl::unexport_api(*bus_, api_);
    }
    exported_ = false;
    bus_ = nullptr;
}

bool GameplayVisualsService::install_hooks(const core::RttiResolver& resolver,
                                           core::NativeHookRegistry& hook_registry,
                                           bool inline_hooks_available,
                                           core::ILogger* logger) {
    hook_registry_ = &hook_registry;
    auto& g = visuals_hooks();
    g.owner.store(this, std::memory_order_release);

    bool any_installed = false;
    const size_t visit_slot = bindings_.get().gameplay.track_layer_visit_slot;
    if (hook_registry.is_vtable_hooking_available() && visit_slot > 0 && track_visit_hook_handle_ == 0) {
        if (const auto* tl = resolver.find_class(bindings::CoreTargetNames::kTrackLayer);
            tl && tl->vtable_vaddr != 0 && visit_slot < tl->vfunc_count()) {
            auto** vt = reinterpret_cast<void**>(tl->vtable_vaddr);
            ArkHookResult res{};
            if (hook_registry.hook_vtable_slot(
                    kVisualsHookOwner,
                    &vt[visit_slot],
                    reinterpret_cast<void*>(&hooked_track_layer_visit),
                    15,
                    &res)) {
                track_visit_hook_handle_ = res.handle;
                g.next_track_visit.store(res.next_fn_slot, std::memory_order_release);
                any_installed = true;
            }
        }
    }

    if (inline_hooks_available && hook_registry.is_inline_hooking_available() && camera_update_hook_handle_ == 0) {
        ArkHookResult res{};
        if (hook_registry.hook_inline_verified(
                kVisualsHookOwner,
                bindings::GameplaySeams::kCameraControllerUpdate,
                reinterpret_cast<void*>(&hooked_camera_controller_update),
                15,
                &res)) {
            camera_update_hook_handle_ = res.handle;
            g.next_camera_update.store(res.next_fn_slot, std::memory_order_release);
            any_installed = true;
        }
    }

    if (logger && any_installed) {
        logger->log(ARK_LOG_INFO, "GameplayVisuals",
                    "Installed dual-camera visuals hooks (TrackLayer::visit=" +
                        std::string(track_visit_hook_handle_ ? "1" : "0") +
                        ", CameraController::update=" +
                        std::string(camera_update_hook_handle_ ? "1" : "0") + ")");
    }
    return any_installed;
}

void GameplayVisualsService::uninstall_hooks() {
    auto& g = visuals_hooks();
    if (hook_registry_) {
        if (track_visit_hook_handle_ != 0) {
            hook_registry_->unhook(track_visit_hook_handle_, kVisualsHookOwner);
            track_visit_hook_handle_ = 0;
        }
        if (camera_update_hook_handle_ != 0) {
            hook_registry_->unhook(camera_update_hook_handle_, kVisualsHookOwner);
            camera_update_hook_handle_ = 0;
        }
        g.next_track_visit.store(nullptr, std::memory_order_release);
        g.next_camera_update.store(nullptr, std::memory_order_release);
        hook_registry_ = nullptr;
    }
    if (g.owner.load(std::memory_order_acquire) == this) {
        g.owner.store(nullptr, std::memory_order_release);
    }
}

uint32_t GameplayVisualsService::get_capabilities() const noexcept {
    const auto& b = bindings_.get();
    uint32_t caps = ARK_GAMEPLAY_VISUALS_CAP_SOURCE_TIME |
                    ARK_GAMEPLAY_VISUALS_CAP_TIMING_QUERY |
                    ARK_GAMEPLAY_VISUALS_CAP_CHART_END_EXTEND;
    if (b.camera.field_of_view_offset != 0 &&
        b.camera.far_plane_offset != 0 &&
        b.camera.projection_mat4_offset != 0 &&
        b.camera.camera_controller_sky_camera_ptr_offset != 0) {
        caps |= ARK_GAMEPLAY_VISUALS_CAP_DUAL_CAMERA | ARK_GAMEPLAY_VISUALS_CAP_CAMERA_PLANE;
    }
    if (cfg_.cocos_bridge || cfg_.gameplay) {
        caps |= ARK_GAMEPLAY_VISUALS_CAP_NATIVE_TARGETS;
    }
    return caps;
}

ArkGameplayVisualsStatus GameplayVisualsService::authenticate(const ArkModContext* ctx,
                                                              std::string_view& out_mod_id,
                                                              core::OwnerToken& out_owner) const noexcept {
    if (!ctx) return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    if (cfg_.mod_bus_facet) {
        out_owner = cfg_.mod_bus_facet->authenticate_context(ctx);
        if (!out_owner || !out_owner->active()) return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
        out_mod_id = out_owner->mod_id;
        return ARK_GAMEPLAY_VISUALS_OK;
    }
    out_owner = core::current_owner();
    if (out_owner && !out_owner->active()) return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    out_mod_id = out_owner ? std::string_view(out_owner->mod_id) : std::string_view("test.caller");
    return ARK_GAMEPLAY_VISUALS_OK;
}

void* GameplayVisualsService::current_scene_ptr() const noexcept {
    if (mock_binding_) return mock_binding_->scene;
    return cfg_.gameplay ? cfg_.gameplay->active_scene() : nullptr;
}

uint64_t GameplayVisualsService::current_run_id() const noexcept {
    if (mock_binding_) return mock_binding_->run_id;
    return (cfg_.gameplay && cfg_.gameplay->is_active()) ? cfg_.gameplay->run_snapshot().run_id : 0u;
}

ArkGameplayVisualsStatus GameplayVisualsService::enforce_offline_write(std::string_view reason,
                                                                       bool hot_path) noexcept {
    if (!cfg_.isolator) return ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED;
    if (cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
        write_latched_ = false;
        return ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED;
    }
    const uint64_t run_id = current_run_id();
    if (hot_path && write_latched_ && write_latched_run_id_ == run_id) {
        return ARK_GAMEPLAY_VISUALS_OK;
    }
    if (!cfg_.isolator->protect_write(current_scene_ptr(), run_id, reason)) {
        write_latched_ = false;
        return ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED;
    }
    write_latched_ = true;
    write_latched_run_id_ = run_id;
    return ARK_GAMEPLAY_VISUALS_OK;
}

void GameplayVisualsService::resolve_live_cameras(void*& out_ctrl,
                                                  void*& out_ground,
                                                  void*& out_sky) const noexcept {
    out_ctrl = nullptr;
    out_ground = nullptr;
    out_sky = nullptr;
    const auto& b = bindings_.get();

    if (mock_binding_) {
        out_ctrl = mock_binding_->camera_controller;
        out_ground = mock_binding_->ground_camera;
        out_sky = mock_binding_->sky_camera;
        if (out_ctrl && (!out_ground || !out_sky)) {
            const bindings::CameraControllerView cv(out_ctrl, b);
            if (!out_ground) out_ground = cv.ground_camera().raw();
            if (!out_sky) out_sky = cv.sky_camera().raw();
        }
        return;
    }

    if (!cfg_.gameplay) return;
    void* scene = cfg_.gameplay->active_scene();
    if (!scene) return;
    const bindings::GameSceneView gs(scene, b);
    bindings::CameraControllerView ctrl(nullptr, b);
    if (const auto tl = gs.track_layer()) {
        ctrl = tl.camera_controller();
    }
    if (!ctrl) {
        if (const auto gm = gs.game_model()) {
            ctrl = gm.camera_controller();
        }
    }
    if (!ctrl) return;
    out_ctrl = ctrl.raw();
    out_ground = ctrl.ground_camera().raw();
    out_sky = ctrl.sky_camera().raw();
}

void GameplayVisualsService::capture_single_camera(void* camera, CameraBaseline& out) const noexcept {
    out = CameraBaseline{};
    if (!camera) return;
    const bindings::CocosCameraView cv(camera, bindings_.get());
    out.camera = camera;
    out.pos2 = cv.position_field();
    out.pos_z = cv.position_z_field();
    out.rot3d = cv.rotation_3d();
    out.quat = cv.get_rotation_quat();
    out.fov = cv.field_of_view();
    out.aspect = cv.aspect_ratio();
    out.near_plane = cv.near_plane();
    out.far_plane = cv.far_plane();
    out.projection = cv.projection_mat4();
    out.vp_dirty = cv.view_projection_dirty();
    out.frustum_dirty = cv.frustum_dirty();
    out.valid = true;
}

void GameplayVisualsService::restore_single_camera(const CameraBaseline& base) const noexcept {
    if (!base.valid || !base.camera) return;
    const bindings::CocosCameraView cv(base.camera, bindings_.get());
    cv.set_position_3d_or_field(bindings::RawVec3{base.pos2.x, base.pos2.y, base.pos_z});
    cv.set_rotation_3d_or_field(base.rot3d);
    cv.set_rotation_quat(base.quat);
    cv.set_field_of_view(base.fov);
    cv.set_aspect_ratio(base.aspect);
    cv.set_near_plane(base.near_plane);
    cv.set_far_plane(base.far_plane);
    cv.set_projection_mat4(base.projection);
    cv.set_view_projection_dirty(1);
    cv.set_frustum_dirty(1);
}

void GameplayVisualsService::capture_dual_baseline_locked() noexcept {
    baseline_ = DualCameraBaseline{};
    void* ctrl = nullptr;
    void* ground = nullptr;
    void* sky = nullptr;
    resolve_live_cameras(ctrl, ground, sky);
    baseline_.controller = ctrl;
    if (ctrl) {
        baseline_.auto_aim = bindings::CameraControllerView(ctrl, bindings_.get()).automatic_aim();
    }
    capture_single_camera(ground, baseline_.ground);
    capture_single_camera(sky, baseline_.sky);
    baseline_.captured = baseline_.ground.valid || baseline_.sky.valid;
}

void GameplayVisualsService::restore_dual_baseline_locked() noexcept {
    if (!baseline_.captured) return;
    if (baseline_.controller) {
        bindings::CameraControllerView(baseline_.controller, bindings_.get())
            .set_automatic_aim(baseline_.auto_aim);
    }
    restore_single_camera(baseline_.ground);
    restore_single_camera(baseline_.sky);
    baseline_ = DualCameraBaseline{};
    pose_active_.store(false, std::memory_order_release);
    if (cfg_.gameplay) cfg_.gameplay->bump_timing_group_transform_version();
}

void GameplayVisualsService::apply_pose_to_single_camera(void* camera,
                                                         const CameraBaseline& base,
                                                         const ArkCameraPose& pose,
                                                         bool is_sky) const noexcept {
    if (!camera) return;
    const bindings::CocosCameraView cv(camera, bindings_.get());
    const uint32_t f = pose.flags;

    if (f & ARK_CAMERA_POSE_FLAG_POSITION) {
        cv.set_position_3d_or_field(bindings::RawVec3{pose.pos_x, pose.pos_y, pose.pos_z});
    }
    if (f & ARK_CAMERA_POSE_FLAG_QUATERNION) {
        float qx = pose.quat_x, qy = pose.quat_y, qz = pose.quat_z, qw = pose.quat_w;
        const float len = std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
        if (len > 1e-6f) {
            const float inv = 1.0f / len;
            qx *= inv;
            qy *= inv;
            qz *= inv;
            qw *= inv;
        } else {
            qx = qy = qz = 0.0f;
            qw = 1.0f;
        }
        cv.set_rotation_quat(bindings::RawQuat{qx, qy, qz, qw});
    }

    const bool apply_fov = (f & ARK_CAMERA_POSE_FLAG_FOV) != 0 &&
                           (!((f & ARK_CAMERA_POSE_FLAG_SKY_ONLY_FOV) != 0) || is_sky);
    const bool apply_far = (f & ARK_CAMERA_POSE_FLAG_FAR_PLANE) != 0;
    const bool reproject = (f & ARK_CAMERA_POSE_FLAG_REPROJECT) != 0 || apply_fov || apply_far;

    if (reproject) {
        const float base_fov = base.valid ? base.fov : cv.field_of_view();
        const float target_fov = apply_fov
                                     ? std::clamp(((f & ARK_CAMERA_POSE_FLAG_ABSOLUTE_FOV) != 0)
                                                      ? pose.fov_deg
                                                      : (base_fov + pose.fov_deg),
                                                  1.0f, 179.0f)
                                     : base_fov;
        const float aspect = (base.valid && base.aspect > 1e-4f) ? base.aspect : cv.aspect_ratio();
        const float near_p = (pose.near_plane > 1e-4f && std::isfinite(pose.near_plane))
                                 ? pose.near_plane
                                 : (base.valid ? base.near_plane : cv.near_plane());
        const float far_p = apply_far
                                ? pose.far_plane
                                : (base.valid ? base.far_plane : cv.far_plane());

        bindings::RawMat4 proj{};
        create_perspective(target_fov, aspect, near_p, far_p, proj);
        cv.set_field_of_view(target_fov);
        cv.set_near_plane(near_p);
        cv.set_far_plane(far_p);
        cv.set_projection_mat4(proj);
        cv.set_view_projection_dirty(1);
        cv.set_frustum_dirty(1);
    } else if ((f & (ARK_CAMERA_POSE_FLAG_POSITION | ARK_CAMERA_POSE_FLAG_QUATERNION)) != 0) {
        cv.set_view_projection_dirty(1);
        cv.set_frustum_dirty(1);
    }
}

void GameplayVisualsService::apply_cached_pose_to_cameras() noexcept {
    if (!lease_active_.load(std::memory_order_acquire) || !pose_active_.load(std::memory_order_acquire)) {
        return;
    }
    void* ctrl = nullptr;
    void* ground = nullptr;
    void* sky = nullptr;
    resolve_live_cameras(ctrl, ground, sky);

    const ArkCameraPose& pose = cached_pose_;
    if (ctrl && (pose.flags & ARK_CAMERA_POSE_FLAG_DISABLE_AUTO_AIM) != 0) {
        bindings::CameraControllerView(ctrl, bindings_.get()).set_automatic_aim(0);
    }

    const bool explicit_target = (pose.flags & (ARK_CAMERA_POSE_FLAG_GROUND_CAMERA |
                                                ARK_CAMERA_POSE_FLAG_SKY_CAMERA)) != 0;
    const bool apply_ground = !explicit_target || ((pose.flags & ARK_CAMERA_POSE_FLAG_GROUND_CAMERA) != 0);
    const bool apply_sky = !explicit_target || ((pose.flags & ARK_CAMERA_POSE_FLAG_SKY_CAMERA) != 0);

    if (apply_ground && ground) {
        apply_pose_to_single_camera(ground, baseline_.ground, pose, /*is_sky=*/false);
    }
    if (apply_sky && sky) {
        apply_pose_to_single_camera(sky, baseline_.sky, pose, /*is_sky=*/true);
    }
}

void GameplayVisualsService::on_camera_controller_update(void* camera_ctrl,
                                                         float tilt_input,
                                                         CameraControllerUpdateFn next) noexcept {
    const bool controlled = lease_active_.load(std::memory_order_acquire) &&
                            pose_active_.load(std::memory_order_acquire);
    if (controlled && camera_ctrl && (cached_pose_.flags & ARK_CAMERA_POSE_FLAG_DISABLE_AUTO_AIM) != 0) {
        bindings::CameraControllerView(camera_ctrl, bindings_.get()).set_automatic_aim(0);
    }
    if (next) next(camera_ctrl, tilt_input);
    if (controlled) {
        apply_cached_pose_to_cameras();
    }
}

void GameplayVisualsService::on_track_layer_visit(void* track_layer,
                                                  void* renderer,
                                                  const float* parent_transform,
                                                  uint32_t parent_flags,
                                                  TrackLayerVisitFn next) noexcept {
    if (lease_active_.load(std::memory_order_acquire) && pose_active_.load(std::memory_order_acquire)) {
        apply_cached_pose_to_cameras();
    }
    uint32_t cam_mask = 0;
    if (track_layer) {
        cam_mask = bindings::CocosNodeView(track_layer, bindings_.get()).camera_mask_field();
    }
    if (cfg_.note_pipeline) {
        cfg_.note_pipeline->on_track_layer_visit_begin(track_layer, cam_mask);
    }
    if (next) {
        next(track_layer, renderer, parent_transform, parent_flags);
    }
    if (cfg_.note_pipeline) {
        cfg_.note_pipeline->on_track_layer_visit_end(track_layer);
    }
}

void GameplayVisualsService::mark_discontinuity() noexcept {
    discontinuity_pending_.store(true, std::memory_order_release);
}

void GameplayVisualsService::on_scene_exit(void* scene) noexcept {
    std::lock_guard lock(control_mutex_);
    void* active = current_scene_ptr();
    if (scene && active && scene != active) return;
    restore_dual_baseline_locked();
    lease_active_.store(false, std::memory_order_release);
    active_lease_id_ = 0;
    lease_owner_mod_.clear();
    lease_owner_token_.reset();
    write_latched_ = false;
    write_latched_run_id_ = 0;
    has_last_source_ms_ = false;
    discontinuity_pending_.store(true, std::memory_order_release);
}

void GameplayVisualsService::on_sandbox_mode_changed(ArkSandboxMode mode) noexcept {
    if (mode != ARK_SANDBOX_OFFLINE) {
        std::lock_guard lock(control_mutex_);
        write_latched_ = false;
        restore_dual_baseline_locked();
        lease_active_.store(false, std::memory_order_release);
        active_lease_id_ = 0;
        lease_owner_mod_.clear();
        lease_owner_token_.reset();
    }
}

ArkGameplayVisualsStatus GameplayVisualsService::get_source_time_snapshot(
    const ArkModContext* ctx,
    ArkSourceTimeSnapshot* out_snapshot) {
    if (!out_snapshot || (out_snapshot->struct_size != 0 && out_snapshot->struct_size < sizeof(ArkSourceTimeSnapshot))) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::memset(out_snapshot, 0, sizeof(*out_snapshot));
    out_snapshot->struct_size = sizeof(ArkSourceTimeSnapshot);
    out_snapshot->current_bpm = 120.0f;
    out_snapshot->current_divisor = 4.0f;
    out_snapshot->timing_group_count = 1u;

    uint32_t flags = 0;
    double source_ms = 0.0;
    uint64_t scene_gen = 0;

    if (mock_binding_) {
        const auto& m = *mock_binding_;
        flags |= ARK_SOURCE_TIME_FLAG_ACTIVE;
        if (m.mirrored) flags |= ARK_SOURCE_TIME_FLAG_MIRROR;
        if (m.paused) flags |= ARK_SOURCE_TIME_FLAG_PAUSED;
        if (m.finished) flags |= ARK_SOURCE_TIME_FLAG_FINISHED;
        if (m.practice) flags |= ARK_SOURCE_TIME_FLAG_PRACTICE;
        if (m.replay) flags |= ARK_SOURCE_TIME_FLAG_REPLAY;
        if (m.forced_theme) flags |= ARK_SOURCE_TIME_FLAG_FORCED_THEME;
        scene_gen = m.scene_generation;
        source_ms = m.source_ms;
        out_snapshot->raw_chart_ms = m.source_ms;
        out_snapshot->chart_end_ms = m.chart_end_ms;
        out_snapshot->drop_rate = m.drop_rate;
        out_snapshot->global_offset_ms = m.global_offset_ms;
        out_snapshot->screen_width = m.screen_width;
        out_snapshot->screen_height = m.screen_height;
        out_snapshot->design_width = m.design_width;
        out_snapshot->design_height = m.design_height;
        out_snapshot->score = m.score;
        out_snapshot->combo = m.combo;
        out_snapshot->max_combo = m.max_combo;
        out_snapshot->timing_group_count = std::max(m.timing_group_count, 1u);
    } else {
        if (!cfg_.gameplay || !cfg_.gameplay->is_active()) {
            return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;
        }
        const LiveGameplayState st = cfg_.gameplay->read_state();
        const FrameGeometrySnapshot geom = cfg_.gameplay->frame_geometry_snapshot();
        const LiveScrollTimingState scroll = cfg_.gameplay->read_scroll_timing_state();
        const auto& b = bindings_.get();

        flags |= ARK_SOURCE_TIME_FLAG_ACTIVE;
        if (cfg_.gameplay->chart_is_mirrored() || geom.mirrored) flags |= ARK_SOURCE_TIME_FLAG_MIRROR;
        if (st.paused) flags |= ARK_SOURCE_TIME_FLAG_PAUSED;
        if (st.finished) flags |= ARK_SOURCE_TIME_FLAG_FINISHED;
        if (cfg_.isolator && cfg_.isolator->is_playfield_controlled()) flags |= ARK_SOURCE_TIME_FLAG_REPLAY;

        int32_t raw_ms = st.time_ms;
        if (cfg_.timing) {
            const TimelineStatusSnapshot ts = cfg_.timing->timeline_status();
            if (ts.active) {
                raw_ms = cfg_.timing->chart_time_ms();
                if (ts.has_range_a || ts.has_range_b || std::fabs(ts.clock_rate - 1.0f) > 1e-4f) {
                    flags |= ARK_SOURCE_TIME_FLAG_PRACTICE;
                }
            }
        }
        scene_gen = geom.scene_generation != 0 ? geom.scene_generation : cfg_.gameplay->scene_generation();
        source_ms = static_cast<double>(raw_ms);
        out_snapshot->raw_chart_ms = source_ms;
        out_snapshot->chart_end_ms = static_cast<double>(cfg_.gameplay->effective_chart_end_ms());
        out_snapshot->drop_rate = scroll.scroll_speed;
        out_snapshot->global_offset_ms = scroll.audio_offset_ms;
        out_snapshot->screen_width = geom.surface_width > 0.0f ? geom.surface_width : geom.design_width;
        out_snapshot->screen_height = geom.surface_height > 0.0f ? geom.surface_height : geom.design_height;
        out_snapshot->design_width = geom.design_width > 0.0f ? geom.design_width : cfg_.gameplay->win_size().x;
        out_snapshot->design_height = geom.design_height > 0.0f ? geom.design_height : cfg_.gameplay->win_size().y;
        out_snapshot->score = st.score;
        out_snapshot->combo = st.combo;
        out_snapshot->max_combo = st.max_combo;
        if (scroll.current_raw_bpm > 0.0f) out_snapshot->current_bpm = scroll.current_raw_bpm;

        if (void* scene = cfg_.gameplay->active_scene()) {
            const auto gm = bindings::GameSceneView(scene, b).game_model();
            if (const auto chart = gm ? gm.logic_chart() : bindings::LogicChartView(nullptr, b)) {
                auto* tb = chart.timing_vecs_begin();
                auto* te = chart.timing_vecs_end();
                if (tb && te && te >= tb) {
                    const size_t cnt = static_cast<size_t>(te - tb);
                    if (cnt >= 1 && cnt <= 4096u) {
                        out_snapshot->timing_group_count = static_cast<uint32_t>(cnt);
                    }
                }
            }
        }
    }

    // Discontinuity detection (explicit seek/restart latch, scene generation change, or time jump)
    bool discontinuity = discontinuity_pending_.exchange(false, std::memory_order_acq_rel);
    if (!has_last_source_ms_ || last_scene_gen_ != scene_gen) {
        discontinuity = true;
    } else if (source_ms < last_source_ms_ - 25.0 || source_ms > last_source_ms_ + 250.0) {
        discontinuity = true;
    }
    has_last_source_ms_ = true;
    last_source_ms_ = source_ms;
    last_scene_gen_ = scene_gen;
    if (discontinuity) flags |= ARK_SOURCE_TIME_FLAG_DISCONTINUITY;

    out_snapshot->flags = flags;
    out_snapshot->scene_generation = scene_gen;
    out_snapshot->source_ms = source_ms;

    if (cfg_.note_pipeline) {
        if (auto hx = cfg_.note_pipeline->held_arc_x_snapshot()) {
            out_snapshot->held_arc_x = *hx;
            out_snapshot->has_held_arc = 1u;
        }
    }

    ArkTimingQueryResult tq{};
    tq.struct_size = sizeof(tq);
    if (query_timing(ctx, 0, source_ms, &tq) == ARK_GAMEPLAY_VISUALS_OK) {
        out_snapshot->current_bpm = tq.bpm;
        out_snapshot->current_divisor = tq.divisor;
    }
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::query_timing(const ArkModContext* ctx,
                                                              uint32_t timing_group_id,
                                                              double time_ms,
                                                              ArkTimingQueryResult* out_result) {
    if (!out_result || !std::isfinite(time_ms) ||
        (out_result->struct_size != 0 && out_result->struct_size < sizeof(ArkTimingQueryResult))) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::memset(out_result, 0, sizeof(*out_result));
    out_result->struct_size = sizeof(ArkTimingQueryResult);
    out_result->timing_group_id = timing_group_id;

    if (!mock_timing_groups_.empty()) {
        if (timing_group_id >= mock_timing_groups_.size()) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
        double fp = 0.0;
        float bpm = 120.0f;
        float div = 4.0f;
        if (!evaluate_timing_points(mock_timing_groups_[timing_group_id], time_ms, fp, bpm, div)) {
            return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
        }
        out_result->floor_position = fp;
        out_result->bpm = bpm;
        out_result->divisor = div;
        return ARK_GAMEPLAY_VISUALS_OK;
    }

    if (!cfg_.gameplay || !cfg_.gameplay->is_active()) return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;
    void* scene = cfg_.gameplay->active_scene();
    if (!scene) return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;

    const auto& b = bindings_.get();
    const auto gm = bindings::GameSceneView(scene, b).game_model();
    const auto chart = gm ? gm.logic_chart() : bindings::LogicChartView(nullptr, b);
    if (!chart) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;

    auto* grp_begin = chart.timing_vecs_begin();
    auto* grp_end = chart.timing_vecs_end();
    if (!grp_begin || !grp_end || grp_end <= grp_begin) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
    const size_t grp_count = static_cast<size_t>(grp_end - grp_begin);
    if (timing_group_id >= grp_count) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;

    void* vec_ptr = grp_begin[timing_group_id];
    if (!vec_ptr) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
    auto* ev_begin = bindings::detail::read_mem<void**>(vec_ptr, 0);
    auto* ev_end = bindings::detail::read_mem<void**>(vec_ptr, sizeof(void*));
    if (!ev_begin || !ev_end || ev_end <= ev_begin) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
    const size_t ev_count = std::min<size_t>(static_cast<size_t>(ev_end - ev_begin), 65536u);

    double accum = 0.0;
    float cur_bpm = 120.0f;
    float cur_div = 4.0f;
    for (size_t i = 0; i < ev_count; ++i) {
        void* ev_ptr = ev_begin[i];
        if (!ev_ptr) continue;
        const bindings::LogicTimingEventView ev(ev_ptr, b);
        const double seg_start = static_cast<double>(ev.start_ms());
        const double seg_end = (i + 1 < ev_count && ev_begin[i + 1])
                                   ? static_cast<double>(bindings::LogicTimingEventView(ev_begin[i + 1], b).start_ms())
                                   : static_cast<double>(ev.end_ms());
        const float seg_bpm = ev.raw_bpm();
        const float seg_div = ev.beats();
        if (i == 0 || time_ms >= seg_start) {
            cur_bpm = seg_bpm;
            cur_div = seg_div;
        }
        if (i == 0 && time_ms < seg_start) {
            accum += (time_ms - seg_start) * static_cast<double>(seg_bpm);
            break;
        }
        if (time_ms <= seg_start) break;
        const double upper = (i + 1 < ev_count) ? std::min(time_ms, seg_end) : time_ms;
        accum += (upper - seg_start) * static_cast<double>(seg_bpm);
        if (time_ms <= seg_end) break;
    }

    out_result->floor_position = accum;
    out_result->bpm = cur_bpm;
    out_result->divisor = cur_div;
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::set_chart_end_time_ms(const ArkModContext* ctx,
                                                                       double end_ms) {
    if (!std::isfinite(end_ms) || end_ms <= 0.0 || end_ms > 3600000.0) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("gameplay_visuals.chart_end", /*hot_path=*/false);
        st != ARK_GAMEPLAY_VISUALS_OK) {
        return st;
    }

    if (mock_binding_) {
        mock_binding_->chart_end_ms = std::max(mock_binding_->chart_end_ms, end_ms);
        return ARK_GAMEPLAY_VISUALS_OK;
    }
    if (!cfg_.gameplay || !cfg_.gameplay->is_active()) return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;
    const auto target_ms = static_cast<int32_t>(std::llround(end_ms));
    return cfg_.gameplay->set_chart_tail_extension_ms(target_ms)
               ? ARK_GAMEPLAY_VISUALS_OK
               : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
}

ArkGameplayVisualsStatus GameplayVisualsService::acquire_camera_control(const ArkModContext* ctx,
                                                                        uint64_t* out_lease_id) {
    if (!out_lease_id) return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    *out_lease_id = 0;

    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("gameplay_visuals.acquire_camera", /*hot_path=*/false);
        st != ARK_GAMEPLAY_VISUALS_OK) {
        return st;
    }

    void* ctrl = nullptr;
    void* ground = nullptr;
    void* sky = nullptr;
    resolve_live_cameras(ctrl, ground, sky);
    if (!ground && !sky) {
        return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;
    }

    if (lease_active_.load(std::memory_order_acquire)) {
        return ARK_GAMEPLAY_VISUALS_LEASE_CONFLICT;
    }

    if (owner && !ownership_.track(mod_id, [this](std::string_view id) {
            std::string copy(id);
            unregister_mod(copy.c_str());
        }, 610, core::ResourceThread::Any)) {
        return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    }

    capture_dual_baseline_locked();
    cached_pose_ = {};
    pose_active_.store(false, std::memory_order_release);
    active_lease_id_ = next_lease_id_++;
    lease_owner_mod_.assign(mod_id.data(), mod_id.size());
    lease_owner_token_ = std::move(owner);
    lease_active_.store(true, std::memory_order_release);
    *out_lease_id = active_lease_id_;
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::release_camera_control(const ArkModContext* ctx,
                                                                        uint64_t lease_id) {
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (!lease_active_.load(std::memory_order_acquire) || lease_id == 0 || lease_id != active_lease_id_) {
        return ARK_GAMEPLAY_VISUALS_INVALID_LEASE;
    }
    if (lease_owner_mod_ != mod_id) return ARK_GAMEPLAY_VISUALS_INVALID_LEASE;

    restore_dual_baseline_locked();
    lease_active_.store(false, std::memory_order_release);
    active_lease_id_ = 0;
    lease_owner_mod_.clear();
    lease_owner_token_.reset();
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::set_camera_pose(const ArkModContext* ctx,
                                                                 uint64_t lease_id,
                                                                 const ArkCameraPose* pose) noexcept {
    if (!pose || (pose->struct_size != 0 && pose->struct_size < sizeof(ArkCameraPose))) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    if (const auto st = enforce_offline_write("gameplay_visuals.pose", /*hot_path=*/true);
        st != ARK_GAMEPLAY_VISUALS_OK) {
        return st;
    }

    if (!lease_active_.load(std::memory_order_acquire) || lease_id == 0 || lease_id != active_lease_id_) {
        return ARK_GAMEPLAY_VISUALS_INVALID_LEASE;
    }
    if (lease_owner_mod_ != mod_id) return ARK_GAMEPLAY_VISUALS_INVALID_LEASE;

    const uint32_t f = pose->flags;
    if ((f & ARK_CAMERA_POSE_FLAG_POSITION) != 0 &&
        (!std::isfinite(pose->pos_x) || !std::isfinite(pose->pos_y) || !std::isfinite(pose->pos_z))) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    if ((f & ARK_CAMERA_POSE_FLAG_QUATERNION) != 0 &&
        (!std::isfinite(pose->quat_x) || !std::isfinite(pose->quat_y) ||
         !std::isfinite(pose->quat_z) || !std::isfinite(pose->quat_w))) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    if ((f & ARK_CAMERA_POSE_FLAG_FOV) != 0 && !std::isfinite(pose->fov_deg)) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    if ((f & ARK_CAMERA_POSE_FLAG_FAR_PLANE) != 0 &&
        (!std::isfinite(pose->far_plane) || pose->far_plane <= 1.0f)) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }

    cached_pose_ = *pose;
    pose_active_.store(true, std::memory_order_release);
    apply_cached_pose_to_cameras();
    if (cfg_.gameplay) cfg_.gameplay->bump_timing_group_transform_version();
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::get_camera_plane(const ArkModContext* ctx,
                                                                  float half_w,
                                                                  float half_h,
                                                                  ArkCameraPlane* out_plane) {
    if (!out_plane || !std::isfinite(half_w) || !std::isfinite(half_h) || half_w <= 0.0f || half_h <= 0.0f ||
        (out_plane->struct_size != 0 && out_plane->struct_size < sizeof(ArkCameraPlane))) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    void* ctrl = nullptr;
    void* ground = nullptr;
    void* sky = nullptr;
    resolve_live_cameras(ctrl, ground, sky);
    void* cam = ground ? ground : sky;
    if (!cam) return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;

    const bindings::CocosCameraView cv(cam, bindings_.get());
    const float fov_deg = std::clamp(cv.field_of_view(), 1.0f, 179.0f);
    const float half_tan = std::tan(fov_deg * 0.5f * kDegToRad);
    if (half_tan <= 1e-6f) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;

    const float depth = half_h / half_tan;
    const auto pos2 = cv.position_field();
    const float pos_z = cv.position_z_field();
    const auto quat = cv.get_rotation_quat();

    float mat[16];
    quat_to_mat3_col_major(quat, mat);
    // Camera looks along local -Z (negated column 2 of rotation matrix)
    mat[12] = pos2.x - mat[8]  * depth;
    mat[13] = pos2.y - mat[9]  * depth;
    mat[14] = pos_z  - mat[10] * depth;
    mat[15] = 1.0f;

    float design_h = 720.0f;
    if (mock_binding_ && mock_binding_->design_height > 0.0f) {
        design_h = mock_binding_->design_height;
    } else if (cfg_.gameplay) {
        const auto ws = cfg_.gameplay->win_size();
        if (ws.y > 0.0f) design_h = ws.y;
    }

    std::memset(out_plane, 0, sizeof(*out_plane));
    out_plane->struct_size = sizeof(ArkCameraPlane);
    out_plane->flags = 1u;
    std::memcpy(out_plane->world_matrix, mat, sizeof(mat));
    out_plane->depth = depth;
    out_plane->half_width = half_w;
    out_plane->half_height = half_h;
    out_plane->units_per_point = (2.0f * half_h) / design_h;
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::resolve_native_visual_target(
    const ArkModContext* ctx,
    ArkNativeVisualTargetId target_id,
    const char* target_name,
    ArkNativeVisualTargetHandle* out_handle) {
    if (!out_handle || (out_handle->struct_size != 0 && out_handle->struct_size < sizeof(ArkNativeVisualTargetHandle))) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    ArkNativeVisualTargetId resolved_id = target_id;
    if (resolved_id == ARK_VISUAL_TARGET_NONE && target_name && *target_name) {
        resolved_id = target_id_from_name(target_name);
    }
    if (resolved_id == ARK_VISUAL_TARGET_NONE) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
    if (!cfg_.gameplay || !cfg_.gameplay->is_active()) return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;

    ArkNodeHandle handle = kInvalidNodeHandle;
    switch (resolved_id) {
        case ARK_VISUAL_TARGET_SCENE:
            handle = cfg_.gameplay->scene_handle();
            break;
        case ARK_VISUAL_TARGET_TRACK:
            handle = cfg_.gameplay->track_layer_handle();
            break;
        case ARK_VISUAL_TARGET_BACKGROUND:
            handle = cfg_.gameplay->background_layer_handle();
            break;
        case ARK_VISUAL_TARGET_HUD:
            handle = cfg_.gameplay->ui_layer_handle();
            break;
        case ARK_VISUAL_TARGET_HP_BAR:
            handle = cfg_.gameplay->hp_bar_handle();
            break;
        case ARK_VISUAL_TARGET_PAUSE_BUTTON: {
            if (cfg_.cocos_bridge) {
                void* scene = cfg_.gameplay->active_scene();
                if (scene) {
                    const auto ui = bindings::GameSceneView(scene, bindings_.get()).ui_layer();
                    if (ui) {
                        if (void* pause = ui.pause_button().raw()) {
                            handle = cfg_.cocos_bridge->wrap_borrowed_node(pause, scene);
                        }
                    }
                }
            }
            break;
        }
        default:
            return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
    }

    if (handle == kInvalidNodeHandle) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;

    std::memset(out_handle, 0, sizeof(*out_handle));
    out_handle->struct_size = sizeof(ArkNativeVisualTargetHandle);
    out_handle->target_id = static_cast<uint32_t>(resolved_id);
    out_handle->node_handle = handle;
    out_handle->scene_generation = cfg_.gameplay->scene_generation();
    out_handle->flags = 1u;
    return ARK_GAMEPLAY_VISUALS_OK;
}

void GameplayVisualsService::unregister_mod(const char* mod_id) {
    if (!mod_id || !*mod_id) return;
    std::lock_guard lock(control_mutex_);
    if (lease_active_.load(std::memory_order_acquire) && lease_owner_mod_ == mod_id) {
        restore_dual_baseline_locked();
        lease_active_.store(false, std::memory_order_release);
        active_lease_id_ = 0;
        lease_owner_mod_.clear();
        lease_owner_token_.reset();
    }
}

void GameplayVisualsService::set_mock_camera_binding_for_test(std::optional<MockCameraBinding> mock) {
    std::lock_guard lock(control_mutex_);
    mock_binding_ = std::move(mock);
    write_latched_ = false;
    write_latched_run_id_ = 0;
}

void GameplayVisualsService::set_mock_timing_groups_for_test(std::vector<std::vector<MockTimingPoint>> groups) {
    std::lock_guard lock(control_mutex_);
    mock_timing_groups_ = std::move(groups);
}

} // namespace ark::runtime
