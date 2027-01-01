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

void hooked_track_layer_visit(void* self, void* renderer, const float* parent_transform, uint32_t parent_flags, uint16_t camera_mask) {
    auto& g = visuals_hooks();
    auto next = core::load_chained_next<GameplayVisualsService::TrackLayerVisitFn>(g.next_track_visit);
    auto* svc = g.owner.load(std::memory_order_acquire);
    if (!svc) {
        if (next) next(self, renderer, parent_transform, parent_flags, camera_mask);
        return;
    }
    svc->on_track_layer_visit(self, renderer, parent_transform, parent_flags, camera_mask, next);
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
    if (name == "videobg" || name == "video_bg" || name == "videoBackground") return ARK_VISUAL_TARGET_VIDEO_BG;
    if (name == "darken") return ARK_VISUAL_TARGET_DARKEN;
    if (name == "hud" || name == "HUD" || name == "ui_layer") return ARK_VISUAL_TARGET_HUD;
    if (name == "hp" || name == "hp_bar" || name == "hpbar") return ARK_VISUAL_TARGET_HP_BAR;
    if (name == "pause" || name == "pause_button" || name == "pauseButton") return ARK_VISUAL_TARGET_PAUSE_BUTTON;
    if (name == "info" || name == "info_panel" || name == "infoPanel") return ARK_VISUAL_TARGET_INFO_PANEL;
    if (name == "combo" || name == "combo_label") return ARK_VISUAL_TARGET_COMBO_LABEL;
    if (name == "score" || name == "score_label") return ARK_VISUAL_TARGET_SCORE_LABEL;
    if (name == "scoreTitle" || name == "score_title") return ARK_VISUAL_TARGET_SCORE_TITLE;
    if (name == "predictedGrade" || name == "predicted_grade") return ARK_VISUAL_TARGET_PREDICTED_GRADE;
    if (name == "predictedGradeBg" || name == "predicted_grade_bg" || name == "predictedGradeBackground") {
        return ARK_VISUAL_TARGET_PREDICTED_GRADE_BG;
    }
    if (name == "song_title" || name == "title") return ARK_VISUAL_TARGET_SONG_TITLE;
    if (name == "song_composer" || name == "artist" || name == "composer") return ARK_VISUAL_TARGET_SONG_COMPOSER;
    if (name == "difficulty" || name == "diff" || name == "difficultyText") return ARK_VISUAL_TARGET_DIFFICULTY;
    if (name == "diffBg" || name == "diff_bg" || name == "difficultyBackground") return ARK_VISUAL_TARGET_DIFF_BG;
    if (name == "jacket" || name == "jacketImage") return ARK_VISUAL_TARGET_JACKET;
    if (name == "jacketBg" || name == "jacket_bg" || name == "jacketBackground") return ARK_VISUAL_TARGET_JACKET_BG;
    if (name == "top_bar" || name == "topbar") return ARK_VISUAL_TARGET_TOP_BAR;
    if (name == "singlelinel" || name == "singleLineL" || name == "single_line_l") return ARK_VISUAL_TARGET_SINGLE_LINE_L;
    if (name == "singleliner" || name == "singleLineR" || name == "single_line_r") return ARK_VISUAL_TARGET_SINGLE_LINE_R;
    if (name == "skyinputline" || name == "skyInputLine" || name == "sky_input_line") return ARK_VISUAL_TARGET_SKY_INPUT_LINE;
    if (name == "skyinputlabel" || name == "skyInputLabel" || name == "sky_input_label") return ARK_VISUAL_TARGET_SKY_INPUT_LABEL;
    if (name == "divline01") return ARK_VISUAL_TARGET_DIVLINE_01;
    if (name == "divline12") return ARK_VISUAL_TARGET_DIVLINE_12;
    if (name == "divline23") return ARK_VISUAL_TARGET_DIVLINE_23;
    if (name == "divline34") return ARK_VISUAL_TARGET_DIVLINE_34;
    if (name == "divline45") return ARK_VISUAL_TARGET_DIVLINE_45;
    if (name == "critline0") return ARK_VISUAL_TARGET_CRITLINE_0;
    if (name == "critline1") return ARK_VISUAL_TARGET_CRITLINE_1;
    if (name == "critline2") return ARK_VISUAL_TARGET_CRITLINE_2;
    if (name == "critline3") return ARK_VISUAL_TARGET_CRITLINE_3;
    if (name == "critline4") return ARK_VISUAL_TARGET_CRITLINE_4;
    if (name == "critline5") return ARK_VISUAL_TARGET_CRITLINE_5;
    if (name == "extraL" || name == "extra_l") return ARK_VISUAL_TARGET_EXTRA_L;
    if (name == "extraR" || name == "extra_r") return ARK_VISUAL_TARGET_EXTRA_R;
    if (name == "edgeextraL" || name == "edge_extra_l") return ARK_VISUAL_TARGET_EDGE_EXTRA_L;
    if (name == "edgeextraR" || name == "edge_extra_r") return ARK_VISUAL_TARGET_EDGE_EXTRA_R;
    if (name == "beatlines") return ARK_VISUAL_TARGET_BEATLINES;
    if (name == "worldcanvas" || name == "worldCanvas") return ARK_VISUAL_TARGET_WORLD_CANVAS;
    if (name == "screencanvas" || name == "screenCanvas") return ARK_VISUAL_TARGET_SCREEN_CANVAS;
    if (name == "cameracanvas" || name == "cameraCanvas") return ARK_VISUAL_TARGET_CAMERA_CANVAS;
    return ARK_VISUAL_TARGET_NONE;
}

bool is_track_visual_target(uint32_t id) noexcept {
    switch (id) {
        case ARK_VISUAL_TARGET_TRACK:
        case ARK_VISUAL_TARGET_DIVLINE_01:
        case ARK_VISUAL_TARGET_DIVLINE_12:
        case ARK_VISUAL_TARGET_DIVLINE_23:
        case ARK_VISUAL_TARGET_DIVLINE_34:
        case ARK_VISUAL_TARGET_DIVLINE_45:
        case ARK_VISUAL_TARGET_CRITLINE_0:
        case ARK_VISUAL_TARGET_CRITLINE_1:
        case ARK_VISUAL_TARGET_CRITLINE_2:
        case ARK_VISUAL_TARGET_CRITLINE_3:
        case ARK_VISUAL_TARGET_CRITLINE_4:
        case ARK_VISUAL_TARGET_CRITLINE_5:
        case ARK_VISUAL_TARGET_EXTRA_L:
        case ARK_VISUAL_TARGET_EXTRA_R:
        case ARK_VISUAL_TARGET_EDGE_EXTRA_L:
        case ARK_VISUAL_TARGET_EDGE_EXTRA_R:
        case ARK_VISUAL_TARGET_BEATLINES:
            return true;
        default:
            return false;
    }
}

bool evaluate_timing_points(const std::vector<GameplayVisualsService::MockTimingPoint>& pts,
                            double time_ms,
                            double& out_floor_pos,
                            float& out_bpm,
                            float& out_divisor) noexcept {
    if (pts.empty()) return false;
    // Match ArcCreate TimingGroup.Timing.cs: BisectRight(time_ms) - 1, clamped >= 0.
    // On duplicate timestamps, the LAST timing point at that ms wins, while zero-length
    // segments contribute 0 to floor_position.
    size_t active_idx = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        if (static_cast<double>(pts[i].start_ms) <= time_ms) {
            active_idx = i;
        } else {
            break;
        }
    }
    double accum = 0.0;
    for (size_t i = 0; i < active_idx; ++i) {
        const double dt = static_cast<double>(pts[i + 1].start_ms) -
                          static_cast<double>(pts[i].start_ms);
        accum += dt * static_cast<double>(pts[i].bpm);
    }
    const auto& active = pts[active_idx];
    accum += (time_ms - static_cast<double>(active.start_ms)) * static_cast<double>(active.bpm);
    out_floor_pos = accum;
    out_bpm = active.bpm;
    out_divisor = active.divisor;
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
    const auto retain = sig.verify_entry(bindings::CocosFactorySignatures::kRefRetain);
    const auto release = sig.verify_entry(bindings::CocosFactorySignatures::kRefRelease);
    retain_ref_ = retain ? reinterpret_cast<void (*)(void*)>(*retain) : nullptr;
    release_ref_ = release ? reinterpret_cast<void (*)(void*)>(*release) : nullptr;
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
    auto fn_attach_target = +[](const ArkModContext* ctx, ArkNativeVisualTargetId id, const char* name,
                                uint32_t attach_flags, ArkNativeVisualTargetHandle* out_handle)
        -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->attach_native_visual_target(ctx, id, name, attach_flags, out_handle)
                    : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_apply_target = +[](const ArkModContext* ctx, const ArkNativeVisualTargetHandle* handle,
                               const ArkNativeTargetState* state) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->apply_native_target_state(ctx, handle, state) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_target_rect = +[](const ArkModContext* ctx, const ArkNativeVisualTargetHandle* handle,
                              ArkScreenRect2D* out_rect) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->get_native_target_screen_rect(ctx, handle, out_rect) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_pause_suspend = +[](const ArkModContext* ctx, bool paused) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->set_pause_menu_suspended(ctx, paused) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_reproject_track = +[](const ArkModContext* ctx) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->reproject_track_targets(ctx) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_release_targets = +[](const ArkModContext* ctx) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->release_native_visual_targets(ctx) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_attach_vbg = +[](const ArkModContext* ctx, const char* resource_id, int32_t offset_ms,
                             ArkNativeVisualTargetHandle* out_handle) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->attach_video_background(ctx, resource_id, offset_ms, out_handle)
                    : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_sync_vbg = +[](const ArkModContext* ctx, const ArkNativeVisualTargetHandle* handle,
                           const ArkVideoBgState* state) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->sync_video_background(ctx, handle, state) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_release_vbg = +[](const ArkModContext* ctx,
                              const ArkNativeVisualTargetHandle* handle) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->release_video_background(ctx, handle) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_set_anom = +[](const ArkModContext* ctx, const char* pattern,
                           ArkAnomalyControlPolicy policy) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->set_anomaly_policy(ctx, pattern, policy) : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    };
    auto fn_inspect_anom = +[](const ArkModContext* ctx, char* out_name, size_t out_cap,
                               size_t* out_len) -> ArkGameplayVisualsStatus {
        auto* self = active_instance();
        return self ? self->inspect_active_anomaly(ctx, out_name, out_cap, out_len)
                    : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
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
        fn_unregister,
        fn_attach_target,
        fn_apply_target,
        fn_target_rect,
        fn_pause_suspend,
        fn_reproject_track,
        fn_release_targets,
        fn_attach_vbg,
        fn_sync_vbg,
        fn_release_vbg,
        fn_set_anom,
        fn_inspect_anom);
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
        caps |= ARK_GAMEPLAY_VISUALS_CAP_NATIVE_TARGETS | ARK_GAMEPLAY_VISUALS_CAP_TARGET_BASELINE;
    }
    {
        std::lock_guard lock(control_mutex_);
        if (video_bg_backend_.attach && (!video_bg_backend_.is_ready || video_bg_backend_.is_ready())) {
            caps |= ARK_GAMEPLAY_VISUALS_CAP_VIDEO_BG;
        }
        if (anomaly_backend_.set_policy && (!anomaly_backend_.is_ready || anomaly_backend_.is_ready())) {
            caps |= ARK_GAMEPLAY_VISUALS_CAP_ANOMALY_CONTROL;
        }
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
                                                                       bool hot_path,
                                                                       const core::OwnerToken& owner) noexcept {
    if (!cfg_.isolator) return ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED;
    if (cfg_.isolator->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
        write_latched_ = false;
        write_latched_owner_.reset();
        return ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED;
    }
    const uint64_t run_id = current_run_id();
    const core::OwnerToken& eff_owner = owner ? owner : core::current_owner();
    if (hot_path && write_latched_ && write_latched_run_id_ == run_id &&
        write_latched_owner_ == eff_owner) {
        return ARK_GAMEPLAY_VISUALS_OK;
    }
    core::OwnerScope owner_scope(eff_owner);
    if (!cfg_.isolator->protect_write(current_scene_ptr(), run_id, reason)) {
        write_latched_ = false;
        write_latched_owner_.reset();
        return ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED;
    }
    write_latched_ = true;
    write_latched_run_id_ = run_id;
    write_latched_owner_ = eff_owner;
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
    baseline_.scene = current_scene_ptr();
    baseline_.controller = ctrl;
    if (ctrl) {
        baseline_.auto_aim = bindings::CameraControllerView(ctrl, bindings_.get()).automatic_aim();
    }
    capture_single_camera(ground, baseline_.ground);
    capture_single_camera(sky, baseline_.sky);
    baseline_.captured = baseline_.ground.valid || baseline_.sky.valid;
}

void GameplayVisualsService::restore_dual_baseline_locked(bool scene_alive) noexcept {
    if (!baseline_.captured) return;
    // Never dereference raw CameraController*/Camera* pointers if the owning GameScene has
    // already exited or been replaced (e.g. Retry Transition / GameScene::init of next run).
    if (scene_alive) {
        void* live_ctrl = nullptr;
        void* live_ground = nullptr;
        void* live_sky = nullptr;
        resolve_live_cameras(live_ctrl, live_ground, live_sky);
        const bool same_scene = mock_binding_.has_value() ||
                                (baseline_.scene != nullptr && current_scene_ptr() == baseline_.scene);
        if (same_scene) {
            if (baseline_.controller && live_ctrl == baseline_.controller) {
                bindings::CameraControllerView(baseline_.controller, bindings_.get())
                    .set_automatic_aim(baseline_.auto_aim);
            }
            if (baseline_.ground.valid && live_ground == baseline_.ground.camera) {
                restore_single_camera(baseline_.ground);
            }
            if (baseline_.sky.valid && live_sky == baseline_.sky.camera) {
                restore_single_camera(baseline_.sky);
            }
            if (cfg_.gameplay) cfg_.gameplay->bump_timing_group_transform_version();
        }
    }
    baseline_ = DualCameraBaseline{};
    pose_active_.store(false, std::memory_order_release);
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
                                                  uint16_t camera_mask,
                                                  TrackLayerVisitFn next) noexcept {
    if (lease_active_.load(std::memory_order_acquire) && pose_active_.load(std::memory_order_acquire)) {
        apply_cached_pose_to_cameras();
    }
    if (!hosted_targets_.empty()) {
        reproject_track_targets_locked();
    }
    if (cfg_.note_pipeline) {
        cfg_.note_pipeline->on_track_layer_visit_begin(track_layer, camera_mask);
    }
    if (next) {
        next(track_layer, renderer, parent_transform, parent_flags, camera_mask);
    }
    if (cfg_.note_pipeline) {
        if (next) cfg_.note_pipeline->visit_displaced_notes(track_layer, renderer, parent_transform, parent_flags, camera_mask);
        cfg_.note_pipeline->on_track_layer_visit_end(track_layer);
    }
}

void GameplayVisualsService::mark_discontinuity() noexcept {
    discontinuity_pending_.store(true, std::memory_order_release);
}

void GameplayVisualsService::on_scene_exit(void* scene, bool destroyed) noexcept {
    std::lock_guard lock(control_mutex_);
    void* active = current_scene_ptr();
    const bool owns_baseline = scene && baseline_.captured && baseline_.scene == scene;
    if (scene && active && scene != active && !owns_baseline) return;
    const bool scene_alive = !destroyed && (!scene || scene == active);
    if (!scene || scene == active) {
        release_active_video_bg_locked({});
        release_hosted_targets_locked({});
    }
    restore_dual_baseline_locked(scene_alive);
    if (!scene || scene == active || owns_baseline) {
        lease_active_.store(false, std::memory_order_release);
        active_lease_id_ = 0;
        lease_owner_mod_.clear();
        lease_owner_token_.reset();
    }
    write_latched_ = false;
    write_latched_run_id_ = 0;
    write_latched_owner_.reset();
    has_last_source_ms_ = false;
    discontinuity_pending_.store(true, std::memory_order_release);
}

void GameplayVisualsService::on_sandbox_mode_changed(ArkSandboxMode mode) noexcept {
    if (mode != ARK_SANDBOX_OFFLINE) {
        std::lock_guard lock(control_mutex_);
        write_latched_ = false;
        write_latched_owner_.reset();
        release_active_video_bg_locked({});
        release_hosted_targets_locked({});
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
        if (st.forced_theme) flags |= ARK_SOURCE_TIME_FLAG_FORCED_THEME;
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
        // LogicChart's offset belongs to the AFF. The music start offset is
        // the immutable sum of AFF and device offsets, unlike clock_offset.
        out_snapshot->global_offset_ms = 0;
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
                if (const auto total = gm.timeline().music_start_offset()) {
                    const int64_t device = static_cast<int64_t>(*total) - chart.audio_offset();
                    out_snapshot->global_offset_ms = static_cast<int32_t>(
                        std::clamp<int64_t>(device, INT32_MIN, INT32_MAX));
                }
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

    // Match ArcCreate TimingGroup.Timing.cs: last timing point with start_ms <= time_ms
    // (or first valid point when time_ms < first.start_ms).
    size_t first_valid = ev_count;
    size_t active_idx = ev_count;
    for (size_t i = 0; i < ev_count; ++i) {
        void* ev_ptr = ev_begin[i];
        if (!ev_ptr) continue;
        if (first_valid == ev_count) first_valid = i;
        const double seg_start = static_cast<double>(bindings::LogicTimingEventView(ev_ptr, b).start_ms());
        if (seg_start <= time_ms) {
            active_idx = i;
        } else {
            break;
        }
    }
    if (first_valid == ev_count) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
    if (active_idx == ev_count) active_idx = first_valid;

    double accum = 0.0;
    size_t prev_valid = first_valid;
    for (size_t i = first_valid + 1; i <= active_idx; ++i) {
        if (!ev_begin[i]) continue;
        const bindings::LogicTimingEventView prev_ev(ev_begin[prev_valid], b);
        const bindings::LogicTimingEventView next_ev(ev_begin[i], b);
        const double dt = static_cast<double>(next_ev.start_ms()) - static_cast<double>(prev_ev.start_ms());
        accum += dt * static_cast<double>(prev_ev.raw_bpm());
        prev_valid = i;
    }
    const bindings::LogicTimingEventView active_ev(ev_begin[active_idx], b);
    accum += (time_ms - static_cast<double>(active_ev.start_ms())) * static_cast<double>(active_ev.raw_bpm());
    const float cur_bpm = active_ev.raw_bpm();
    const float cur_div = active_ev.beats();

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
    if (const auto st = enforce_offline_write("gameplay_visuals.chart_end", /*hot_path=*/false, owner);
        st != ARK_GAMEPLAY_VISUALS_OK) {
        return st;
    }

    if (mock_binding_) {
        mock_binding_->chart_end_ms = std::max(mock_binding_->chart_end_ms, end_ms);
        return ARK_GAMEPLAY_VISUALS_OK;
    }
    if (!cfg_.gameplay || !cfg_.gameplay->is_active()) return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;
    const auto target_ms = static_cast<int32_t>(std::llround(end_ms));
    core::OwnerScope owner_scope(owner);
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
    if (const auto st = enforce_offline_write("gameplay_visuals.acquire_camera", /*hot_path=*/false, owner);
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

    if (const auto st = enforce_offline_write("gameplay_visuals.pose", /*hot_path=*/true, owner);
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

ArkNodeHandle GameplayVisualsService::resolve_target_handle_locked(
    ArkNativeVisualTargetId resolved_id,
    bool allow_create_fallback,
    std::string_view owner_mod_id,
    bool& out_owned_fallback) {
    out_owned_fallback = false;
    if (auto mit = mock_native_targets_.find(static_cast<uint32_t>(resolved_id));
        mit != mock_native_targets_.end() && mit->second != kInvalidNodeHandle) {
        if (!cfg_.cocos_bridge || cfg_.cocos_bridge->is_valid(mit->second)) {
            return mit->second;
        }
    }

    const bool has_live_gameplay = (cfg_.gameplay && cfg_.gameplay->is_active());
    void* scene = has_live_gameplay ? cfg_.gameplay->active_scene() : nullptr;
    const auto& b = bindings_.get();

    auto wrap_raw = [&](void* raw) -> ArkNodeHandle {
        if (!raw || !cfg_.cocos_bridge || !scene) return kInvalidNodeHandle;
        return cfg_.cocos_bridge->wrap_borrowed_node(raw, scene);
    };

    auto get_first_track_base = [&]() -> bindings::TrackBaseView {
        if (!scene) return bindings::TrackBaseView(nullptr, b);
        const auto tl = bindings::GameSceneView(scene, b).track_layer();
        if (!tl) return bindings::TrackBaseView(nullptr, b);
        void* const* tb_beg = tl.tracks_begin();
        void* const* tb_end = tl.tracks_end();
        if (!tb_beg || !tb_end || tb_end <= tb_beg) return bindings::TrackBaseView(nullptr, b);
        return bindings::TrackBaseView(tb_beg[0], b);
    };

    auto vec_elem = [&](void* const* beg, void* const* end, size_t idx) -> ArkNodeHandle {
        if (!beg || !end || end <= beg) return kInvalidNodeHandle;
        const size_t n = static_cast<size_t>(end - beg);
        return idx < n ? wrap_raw(beg[idx]) : kInvalidNodeHandle;
    };

    auto info_panel_handle = [&]() -> ArkNodeHandle {
        if (auto mit = mock_native_targets_.find(ARK_VISUAL_TARGET_INFO_PANEL);
            mit != mock_native_targets_.end() && mit->second != kInvalidNodeHandle) {
            return mit->second;
        }
        if (scene) {
            const auto ui = bindings::GameSceneView(scene, b).ui_layer();
            if (ui) {
                if (void* p = ui.info_panel().raw()) return wrap_raw(p);
            }
        }
        return kInvalidNodeHandle;
    };

    auto find_in_info_or_hud = [&](std::string_view primary, std::string_view fallback_name = {}) -> ArkNodeHandle {
        if (!cfg_.cocos_bridge) return kInvalidNodeHandle;
        const ArkNodeHandle info = info_panel_handle();
        if (info != kInvalidNodeHandle) {
            ArkNodeHandle h = cfg_.cocos_bridge->find_child_recursive(info, primary);
            if (h != kInvalidNodeHandle) return h;
            if (!fallback_name.empty()) {
                h = cfg_.cocos_bridge->find_child_recursive(info, fallback_name);
                if (h != kInvalidNodeHandle) return h;
            }
        }
        const ArkNodeHandle hud = has_live_gameplay ? cfg_.gameplay->ui_layer_handle() : kInvalidNodeHandle;
        if (hud != kInvalidNodeHandle && hud != info) {
            ArkNodeHandle h = cfg_.cocos_bridge->find_child_recursive(hud, primary);
            if (h != kInvalidNodeHandle) return h;
            if (!fallback_name.empty()) {
                return cfg_.cocos_bridge->find_child_recursive(hud, fallback_name);
            }
        }
        return kInvalidNodeHandle;
    };

    ArkNodeHandle handle = kInvalidNodeHandle;
    switch (resolved_id) {
        case ARK_VISUAL_TARGET_SCENE:
        case ARK_VISUAL_TARGET_WORLD_CANVAS:
            handle = has_live_gameplay ? cfg_.gameplay->scene_handle() : kInvalidNodeHandle;
            break;
        case ARK_VISUAL_TARGET_TRACK: {
            // TrackLayer also dispatches notes and hit effects. Only the road sprite is authored here.
            const auto base = get_first_track_base();
            if (base) handle = wrap_raw(base.track_sprite().raw());
            break;
        }
        case ARK_VISUAL_TARGET_BACKGROUND:
            if (scene) {
                const auto bg_layer = bindings::GameSceneView(scene, b).background_layer();
                if (bg_layer) {
                    const auto bg_img = bg_layer.background_image();
                    if (bg_img) {
                        if (void* sp = bg_img.primary_sprite().raw()) handle = wrap_raw(sp);
                        else if (void* sp2 = bg_img.bg_sprite().raw()) handle = wrap_raw(sp2);
                    }
                }
            }
            break;
        case ARK_VISUAL_TARGET_VIDEO_BG:
            if (active_video_bg_handle_ != kInvalidNodeHandle &&
                (!cfg_.cocos_bridge || cfg_.cocos_bridge->is_valid(active_video_bg_handle_))) {
                handle = active_video_bg_handle_;
            } else if (cfg_.cocos_bridge && has_live_gameplay) {
                handle = cfg_.cocos_bridge->find_child_recursive(cfg_.gameplay->background_layer_handle(), "videobg");
            }
            break;
        case ARK_VISUAL_TARGET_DARKEN:
            if (cfg_.cocos_bridge && has_live_gameplay) {
                handle = cfg_.cocos_bridge->find_child_recursive(cfg_.gameplay->background_layer_handle(), "darken");
            }
            if (handle == kInvalidNodeHandle && allow_create_fallback && cfg_.cocos_bridge) {
                ArkNodeHandle parent = kInvalidNodeHandle;
                if (auto mit = mock_native_targets_.find(ARK_VISUAL_TARGET_BACKGROUND);
                    mit != mock_native_targets_.end()) {
                    parent = mit->second;
                } else if (has_live_gameplay) {
                    parent = cfg_.gameplay->background_layer_handle();
                    if (parent == kInvalidNodeHandle) parent = cfg_.gameplay->scene_handle();
                }
                if (parent != kInvalidNodeHandle && cfg_.cocos_bridge->is_valid(parent)) {
                    const std::string_view owner = owner_mod_id.empty() ? std::string_view("ark:gameplay_visuals") : owner_mod_id;
                    handle = cfg_.cocos_bridge->create_sprite(owner, parent, "img/white.png", 10);
                    if (handle != kInvalidNodeHandle) {
                        (void)cfg_.cocos_bridge->set_content_size(handle, 1024.0f, 1024.0f);
                        (void)cfg_.cocos_bridge->set_color(handle, {0u, 0u, 0u});
                        (void)cfg_.cocos_bridge->set_opacity(handle, 0u);
                        out_owned_fallback = true;
                    }
                }
            }
            break;
        case ARK_VISUAL_TARGET_HUD:
        case ARK_VISUAL_TARGET_SCREEN_CANVAS:
            handle = has_live_gameplay ? cfg_.gameplay->ui_layer_handle() : kInvalidNodeHandle;
            break;
        case ARK_VISUAL_TARGET_TOP_BAR:
            handle = find_in_info_or_hud("topbar", "topBar");
            break;
        case ARK_VISUAL_TARGET_CAMERA_CANVAS:
            handle = has_live_gameplay ? cfg_.gameplay->scene_handle() : kInvalidNodeHandle;
            break;
        case ARK_VISUAL_TARGET_HP_BAR:
            if (scene) {
                const auto ui = bindings::GameSceneView(scene, b).ui_layer();
                if (ui) handle = wrap_raw(ui.recollection_node().raw());
            }
            if (handle == kInvalidNodeHandle && has_live_gameplay) {
                handle = cfg_.gameplay->hp_bar_handle();
            }
            break;
        case ARK_VISUAL_TARGET_PAUSE_BUTTON:
            if (scene) {
                const auto ui = bindings::GameSceneView(scene, b).ui_layer();
                if (ui) handle = wrap_raw(ui.pause_button().raw());
            }
            if (handle == kInvalidNodeHandle) handle = find_in_info_or_hud("pause");
            break;
        case ARK_VISUAL_TARGET_INFO_PANEL:
            handle = info_panel_handle();
            break;
        case ARK_VISUAL_TARGET_COMBO_LABEL:
            if (scene) {
                const auto ui = bindings::GameSceneView(scene, b).ui_layer();
                if (ui) handle = wrap_raw(ui.combo_node().raw());
            }
            if (handle == kInvalidNodeHandle) handle = find_in_info_or_hud("combo");
            break;
        case ARK_VISUAL_TARGET_SCORE_LABEL:
            if (scene) {
                const auto ui = bindings::GameSceneView(scene, b).ui_layer();
                if (ui) handle = wrap_raw(ui.score_label().raw());
            }
            if (handle == kInvalidNodeHandle) handle = find_in_info_or_hud("score");
            break;
        case ARK_VISUAL_TARGET_SCORE_TITLE:
            // IngameUIRight bakes SCORE into the backdrop. Moving that sprite
            // independently moves the whole panel a second time.
            handle = find_in_info_or_hud("scoreTitle");
            break;
        case ARK_VISUAL_TARGET_PREDICTED_GRADE:
            handle = find_in_info_or_hud("predictedGrade");
            break;
        case ARK_VISUAL_TARGET_PREDICTED_GRADE_BG:
            handle = find_in_info_or_hud("predictedGradeBg");
            break;
        case ARK_VISUAL_TARGET_JACKET:
            handle = find_in_info_or_hud("jacketImage", "jacket");
            break;
        case ARK_VISUAL_TARGET_JACKET_BG:
            handle = find_in_info_or_hud("jacketBg", "uiright_1");
            break;
        case ARK_VISUAL_TARGET_SONG_TITLE:
            handle = find_in_info_or_hud("titleLabel-fullnolocalize", "title");
            break;
        case ARK_VISUAL_TARGET_SONG_COMPOSER:
            handle = find_in_info_or_hud("artistLabel-fullnolocalize", "composer");
            break;
        case ARK_VISUAL_TARGET_DIFFICULTY:
            handle = find_in_info_or_hud("difficultyLabel-fullnolocalize", "diff");
            break;
        case ARK_VISUAL_TARGET_DIFF_BG:
            handle = find_in_info_or_hud("cutoff_dia", "diffBg");
            break;
        case ARK_VISUAL_TARGET_DIVLINE_01:
        case ARK_VISUAL_TARGET_DIVLINE_12:
        case ARK_VISUAL_TARGET_DIVLINE_23:
        case ARK_VISUAL_TARGET_DIVLINE_34:
        case ARK_VISUAL_TARGET_DIVLINE_45: {
            const auto tb = get_first_track_base();
            if (tb) {
                const size_t idx = static_cast<size_t>(resolved_id - ARK_VISUAL_TARGET_DIVLINE_01);
                handle = vec_elem(tb.dividers_begin(), tb.dividers_end(), idx);
            }
            break;
        }
        case ARK_VISUAL_TARGET_CRITLINE_0:
        case ARK_VISUAL_TARGET_CRITLINE_1:
        case ARK_VISUAL_TARGET_CRITLINE_2:
        case ARK_VISUAL_TARGET_CRITLINE_3:
        case ARK_VISUAL_TARGET_CRITLINE_4:
        case ARK_VISUAL_TARGET_CRITLINE_5: {
            const auto tb = get_first_track_base();
            if (tb) {
                const size_t idx = static_cast<size_t>(resolved_id - ARK_VISUAL_TARGET_CRITLINE_0);
                handle = vec_elem(tb.critlines_begin(), tb.critlines_end(), idx);
            }
            break;
        }
        case ARK_VISUAL_TARGET_EXTRA_L:
        case ARK_VISUAL_TARGET_EXTRA_R: {
            const auto tb = get_first_track_base();
            if (tb) {
                const size_t idx = (resolved_id == ARK_VISUAL_TARGET_EXTRA_R) ? 1u : 0u;
                handle = vec_elem(tb.extra_lanes_begin(), tb.extra_lanes_end(), idx);
            }
            break;
        }
        case ARK_VISUAL_TARGET_EDGE_EXTRA_L:
        case ARK_VISUAL_TARGET_EDGE_EXTRA_R: {
            const auto tb = get_first_track_base();
            if (tb) {
                const size_t idx = (resolved_id == ARK_VISUAL_TARGET_EDGE_EXTRA_R) ? 1u : 0u;
                handle = vec_elem(tb.edges_begin(), tb.edges_end(), idx);
            }
            break;
        }
        case ARK_VISUAL_TARGET_SINGLE_LINE_L:
        case ARK_VISUAL_TARGET_SINGLE_LINE_R: {
            if (cfg_.cocos_bridge && has_live_gameplay) {
                const std::string_view nm =
                    (resolved_id == ARK_VISUAL_TARGET_SINGLE_LINE_R) ? "singleliner" : "singlelinel";
                handle = cfg_.cocos_bridge->find_child_recursive(cfg_.gameplay->background_layer_handle(), nm);
            }
            break;
        }
        case ARK_VISUAL_TARGET_SKY_INPUT_LINE:
            if (scene) {
                const auto tl = bindings::GameSceneView(scene, b).track_layer();
                if (tl) handle = wrap_raw(tl.sky_input_line().raw());
            }
            break;
        case ARK_VISUAL_TARGET_SKY_INPUT_LABEL:
            if (scene) {
                const auto tl = bindings::GameSceneView(scene, b).track_layer();
                if (tl) handle = wrap_raw(tl.sky_input_label().raw());
            }
            break;
        case ARK_VISUAL_TARGET_BEATLINES:
            if (scene) {
                const auto tl = bindings::GameSceneView(scene, b).track_layer();
                if (tl) handle = vec_elem(tl.beatlines_begin(), tl.beatlines_end(), 0u);
            }
            break;
        default:
            break;
    }
    return handle;
}

void GameplayVisualsService::capture_node_baseline_locked(ArkNodeHandle handle) {
    if (handle == kInvalidNodeHandle || !cfg_.cocos_bridge || !cfg_.cocos_bridge->is_valid(handle)) return;
    if (captured_baselines_.contains(handle)) return; // Strict invariant: capture ONLY on first attach!

    NativeBaselineState base{};
    base.handle = handle;
    base.raw_node = cfg_.cocos_bridge->raw_node_of(handle);
    base.camera_mask = cfg_.cocos_bridge->get_camera_mask(handle);
    if (auto p = cfg_.cocos_bridge->get_position(handle)) {
        base.has_pos = true;
        base.pos_x = p->x;
        base.pos_y = p->y;
    }
    if (auto sc = cfg_.cocos_bridge->get_scale(handle)) {
        base.has_scale = true;
        base.scale_x = sc->x;
        base.scale_y = sc->y;
    }
    if (auto an = cfg_.cocos_bridge->get_anchor(handle)) {
        base.has_anchor = true;
        base.anchor_x = an->x;
        base.anchor_y = an->y;
    }
    if (auto sz = cfg_.cocos_bridge->get_content_size(handle)) {
        base.has_content_size = true;
        base.content_w = sz->x;
        base.content_h = sz->y;
    }
    if (auto vis = cfg_.cocos_bridge->is_visible(handle)) {
        base.has_visible = true;
        base.visible = *vis;
    }
    if (auto cc = cfg_.cocos_bridge->is_cascade_color(handle)) {
        base.has_cascade_color = true;
        base.cascade_color = *cc;
    }
    if (auto lz = cfg_.cocos_bridge->get_local_z_order(handle)) {
        base.has_local_z = true;
        base.local_z = *lz;
    }
    if (auto gz = cfg_.cocos_bridge->get_global_z_order(handle)) {
        base.has_global_z = true;
        base.global_z = *gz;
    }
    if (auto txt = cfg_.cocos_bridge->get_text(handle)) {
        base.has_text = true;
        base.text = std::move(*txt);
    }
    if (auto bf = cfg_.cocos_bridge->get_sprite_blend_func(handle)) {
        base.has_blend = true;
        base.blend_src = (*bf)[0];
        base.blend_dst = (*bf)[1];
    }

    // Read extended 3D / color / opacity fields on live native Cocos2d-x nodes safely
    const auto& b = bindings_.get();
    if (base.raw_node && cfg_.cocos_bridge->has_native_cocos_nodes() && cfg_.gameplay &&
        cfg_.gameplay->is_active() && mock_native_targets_.empty()) {
        const bindings::CocosNodeView nv(base.raw_node, b);
        base.pos_z = nv.position_z_field();
        const auto r3 = nv.rotation_3d();
        base.has_rot3d = true;
        base.rot_x = r3.x;
        base.rot_y = r3.y;
        base.rot_z = r3.z;
        base.scale_z = nv.scale_z();
        base.has_opacity = true;
        base.opacity = nv.opacity();
        const auto c3 = nv.color();
        base.has_color = true;
        base.color_r = c3.r;
        base.color_g = c3.g;
        base.color_b = c3.b;
        base.has_cascade_opacity = true;
        base.cascade_opacity = nv.cascade_opacity_field();
        // Replacing a program can release the node's only reference to its old state.
        if (retain_ref_ && release_ref_) {
            base.gl_program_state = nv.gl_program_state();
            if (base.gl_program_state) retain_ref_(base.gl_program_state);
        }
    } else {
        if (auto rot = cfg_.cocos_bridge->get_rotation(handle)) {
            base.has_rot3d = true;
            base.rot_z = *rot;
        }
        if (auto op = cfg_.cocos_bridge->get_opacity(handle)) {
            base.has_opacity = true;
            base.opacity = *op;
        }
        if (auto col = cfg_.cocos_bridge->get_color(handle)) {
            base.has_color = true;
            base.color_r = col->r;
            base.color_g = col->g;
            base.color_b = col->b;
        }
        if (auto co = cfg_.cocos_bridge->is_cascade_opacity(handle)) {
            base.has_cascade_opacity = true;
            base.cascade_opacity = *co;
        }
    }

    base.captured = true;
    captured_baselines_.emplace(handle, std::move(base));
    baseline_capture_order_.push_back(handle);
}

void GameplayVisualsService::restore_node_baseline_locked(const NativeBaselineState& base) noexcept {
    if (!base.captured || !cfg_.cocos_bridge || !cfg_.cocos_bridge->is_valid(base.handle)) return;
    if (base.has_pos) {
        (void)cfg_.cocos_bridge->set_position(base.handle, base.pos_x, base.pos_y);
        (void)cfg_.cocos_bridge->set_transform_3d(
            base.handle, ARK_NODE_POSITION_3D, {base.pos_x, base.pos_y, base.pos_z});
    }
    if (base.has_rot3d) {
        (void)cfg_.cocos_bridge->set_rotation(base.handle, base.rot_z);
        (void)cfg_.cocos_bridge->set_transform_3d(
            base.handle, ARK_NODE_ROTATION_3D, {base.rot_x, base.rot_y, base.rot_z});
    }
    if (base.has_scale) {
        (void)cfg_.cocos_bridge->set_scale(base.handle, base.scale_x, base.scale_y);
        (void)cfg_.cocos_bridge->set_transform_3d(
            base.handle, ARK_NODE_SCALE_3D, {base.scale_x, base.scale_y, base.scale_z});
    }
    if (base.has_anchor) (void)cfg_.cocos_bridge->set_anchor(base.handle, base.anchor_x, base.anchor_y);
    if (base.has_content_size) (void)cfg_.cocos_bridge->set_content_size(base.handle, base.content_w, base.content_h);
    if (base.has_color) {
        (void)cfg_.cocos_bridge->set_color(base.handle, {base.color_r, base.color_g, base.color_b});
    }
    if (base.has_opacity) (void)cfg_.cocos_bridge->set_opacity(base.handle, base.opacity);
    if (base.has_visible) (void)cfg_.cocos_bridge->set_visible(base.handle, base.visible);
    if (base.has_cascade_color) (void)cfg_.cocos_bridge->set_cascade_color(base.handle, base.cascade_color);
    if (base.has_cascade_opacity) (void)cfg_.cocos_bridge->set_cascade_opacity(base.handle, base.cascade_opacity);
    if (base.has_local_z) (void)cfg_.cocos_bridge->set_local_z_order(base.handle, base.local_z);
    if (base.has_global_z) (void)cfg_.cocos_bridge->set_global_z_order(base.handle, base.global_z);
    if (base.camera_mask) (void)cfg_.cocos_bridge->set_camera_mask(base.handle, *base.camera_mask, false);
    if (base.has_text) (void)cfg_.cocos_bridge->set_text(base.handle, base.text);
    if (base.has_blend) (void)cfg_.cocos_bridge->set_sprite_blend_func(base.handle, base.blend_src, base.blend_dst);
    if (base.gl_program_state && base.raw_node && cfg_.cocos_bridge->has_native_cocos_nodes() &&
        cfg_.cocos_bridge->raw_node_of(base.handle) == base.raw_node && mock_native_targets_.empty()) {
        bindings::CocosNodeView(base.raw_node, bindings_.get()).set_gl_program_state_vcall(base.gl_program_state);
    }
}

bool GameplayVisualsService::apply_state_to_hosted_locked(HostedNativeTarget& entry,
                                                          const ArkNativeTargetState& state) {
    if (&state != &entry.last_state) {
        // hosted_targets_ can grow while targets await attachment. Keep the string
        // itself, never its possibly inline buffer address, across vector moves.
        const bool preserve_text = (entry.last_state.state_mask & ARK_VISUAL_TARGET_STATE_TEXT) != 0;
        if (state.state_mask & ARK_VISUAL_TARGET_STATE_TEXT) {
            entry.last_text_owned = state.text_utf8 ? state.text_utf8 : "";
        }
        entry.last_state = state;
        if (preserve_text) entry.last_state.state_mask |= ARK_VISUAL_TARGET_STATE_TEXT;
        entry.last_state.text_utf8 = nullptr;
        entry.has_authored_state = true;
    }

    if (entry.handle == kInvalidNodeHandle || !cfg_.cocos_bridge || !cfg_.cocos_bridge->is_valid(entry.handle)) {
        return entry.deferred_video;
    }
    if (pause_menu_suspended_ && entry.target_id == ARK_VISUAL_TARGET_PAUSE_BUTTON && !entry.is_clone) {
        return true; // The stock button is restored for the menu. Reapply on resume.
    }

    bool ok = true;
    uint32_t mask = state.state_mask;
    if (entry.baked_jacket_background) {
        // Both SCORE and PACE textures include the white jacket underlay.
        // Fade their artwork only. Preserve the native positions, child HUD
        // visibility and the game's choice between the two panels.
        const bool hidden = (mask & ARK_VISUAL_TARGET_STATE_VISIBLE) && !state.visible;
        if (hidden || (mask & ARK_VISUAL_TARGET_STATE_OPACITY)) {
            const uint8_t alpha = hidden ? 0 : static_cast<uint8_t>(state.color_rgba);
            for (auto h : {entry.handle, entry.companion}) {
                if (!h || !cfg_.cocos_bridge->is_valid(h)) continue;
                (void)cfg_.cocos_bridge->set_cascade_opacity(h, false);
                ok &= cfg_.cocos_bridge->set_opacity(h, alpha);
            }
        }
        return ok;
    }
    if (entry.target_id == ARK_VISUAL_TARGET_JACKET && entry.companion &&
        ((mask & ARK_VISUAL_TARGET_STATE_OPACITY) || ((mask & ARK_VISUAL_TARGET_STATE_VISIBLE) && !state.visible))) {
        // The unused ImageView has Default/ImageFile.png as its placeholder.
        // It must not show through an authored fade or replacement.
        (void)cfg_.cocos_bridge->set_visible(entry.companion, false);
    }
    // Strict beatlines invariant: object-pooled beatline renderer manages its own positions;
    // only SCALE_X is exposed to scenecontrol.
    if (entry.target_id == ARK_VISUAL_TARGET_BEATLINES) {
        mask &= ARK_VISUAL_TARGET_STATE_SCALE_X;
    }

    const NativeBaselineState* base = nullptr;
    if (auto bit = captured_baselines_.find(entry.handle); bit != captured_baselines_.end()) {
        base = &bit->second;
    }

    const bool pose_delta = (mask & ARK_VISUAL_TARGET_STATE_POSE_DELTA) != 0u;
    if (mask & (ARK_VISUAL_TARGET_STATE_POS_X | ARK_VISUAL_TARGET_STATE_POS_Y | ARK_VISUAL_TARGET_STATE_POS_Z)) {
        const auto cur = cfg_.cocos_bridge->get_position(entry.handle).value_or(Vec2f{0.0f, 0.0f});
        const bool has_anchor = (base && base->has_pos) || entry.has_anchor_pos;
        const float anchor_x = (base && base->has_pos) ? base->pos_x : entry.anchor_pos[0];
        const float anchor_y = (base && base->has_pos) ? base->pos_y : entry.anchor_pos[1];
        const float anchor_z = (base && base->has_pos) ? base->pos_z : entry.anchor_pos[2];
        float px = cur.x, py = cur.y, pz = anchor_z;
        if (pose_delta) {
            const float bx = (base && base->has_pos) ? base->pos_x : cur.x;
            const float by = (base && base->has_pos) ? base->pos_y : cur.y;
            const float bz = (base && base->has_pos) ? base->pos_z : anchor_z;
            px = bx + ((mask & ARK_VISUAL_TARGET_STATE_POS_X) ? state.pos_x : 0.0f);
            py = by + ((mask & ARK_VISUAL_TARGET_STATE_POS_Y) ? state.pos_y : 0.0f);
            pz = bz + ((mask & ARK_VISUAL_TARGET_STATE_POS_Z) ? state.pos_z : 0.0f);
        } else {
            const bool anchored = (mask & ARK_VISUAL_TARGET_STATE_ANCHORED_OFFSET) && has_anchor;
            px = (mask & ARK_VISUAL_TARGET_STATE_POS_X) ? state.pos_x + (anchored ? anchor_x : 0.0f) : cur.x;
            py = (mask & ARK_VISUAL_TARGET_STATE_POS_Y) ? state.pos_y + (anchored ? anchor_y : 0.0f) : cur.y;
            pz = (mask & ARK_VISUAL_TARGET_STATE_POS_Z) ? state.pos_z + (anchored ? anchor_z : 0.0f)
                                                        : (has_anchor ? anchor_z : 0.0f);
        }
        ok &= cfg_.cocos_bridge->set_position(entry.handle, px, py);
        if (mask & ARK_VISUAL_TARGET_STATE_POS_Z) {
            ok &= cfg_.cocos_bridge->set_transform_3d(entry.handle, ARK_NODE_POSITION_3D, {px, py, pz});
        }
    }
    if (mask & (ARK_VISUAL_TARGET_STATE_ROT_X | ARK_VISUAL_TARGET_STATE_ROT_Y | ARK_VISUAL_TARGET_STATE_ROT_Z)) {
        const float brx = base ? base->rot_x : 0.0f;
        const float bry = base ? base->rot_y : 0.0f;
        const float brz = base ? base->rot_z : 0.0f;
        const float rx = pose_delta ? brx + ((mask & ARK_VISUAL_TARGET_STATE_ROT_X) ? state.rot_x : 0.0f)
                                    : ((mask & ARK_VISUAL_TARGET_STATE_ROT_X) ? state.rot_x : brx);
        const float ry = pose_delta ? bry + ((mask & ARK_VISUAL_TARGET_STATE_ROT_Y) ? state.rot_y : 0.0f)
                                    : ((mask & ARK_VISUAL_TARGET_STATE_ROT_Y) ? state.rot_y : bry);
        const float rz = pose_delta ? brz + ((mask & ARK_VISUAL_TARGET_STATE_ROT_Z) ? state.rot_z : 0.0f)
                                    : ((mask & ARK_VISUAL_TARGET_STATE_ROT_Z) ? state.rot_z : brz);
        ok &= cfg_.cocos_bridge->set_rotation(entry.handle, rz);
        if (mask & (ARK_VISUAL_TARGET_STATE_ROT_X | ARK_VISUAL_TARGET_STATE_ROT_Y)) {
            ok &= cfg_.cocos_bridge->set_transform_3d(entry.handle, ARK_NODE_ROTATION_3D, {rx, ry, rz});
        }
    }
    if (mask & (ARK_VISUAL_TARGET_STATE_SCALE_X | ARK_VISUAL_TARGET_STATE_SCALE_Y | ARK_VISUAL_TARGET_STATE_SCALE_Z)) {
        const auto cur = cfg_.cocos_bridge->get_scale(entry.handle).value_or(Vec2f{1.0f, 1.0f});
        const bool relative = pose_delta || (entry.target_id == ARK_VISUAL_TARGET_VIDEO_BG && base != nullptr);
        const float sx = (mask & ARK_VISUAL_TARGET_STATE_SCALE_X)
                             ? (relative && base ? base->scale_x * state.scale_x : state.scale_x) : cur.x;
        const float sy = (mask & ARK_VISUAL_TARGET_STATE_SCALE_Y)
                             ? (relative && base ? base->scale_y * state.scale_y : state.scale_y) : cur.y;
        const float sz = (mask & ARK_VISUAL_TARGET_STATE_SCALE_Z)
                             ? (pose_delta && base ? base->scale_z * state.scale_z : state.scale_z)
                             : (base ? base->scale_z : 1.0f);
        ok &= cfg_.cocos_bridge->set_scale(entry.handle, sx, sy);
        if (mask & ARK_VISUAL_TARGET_STATE_SCALE_Z) {
            ok &= cfg_.cocos_bridge->set_transform_3d(entry.handle, ARK_NODE_SCALE_3D, {sx, sy, sz});
        }
    }
    if (mask & ARK_VISUAL_TARGET_STATE_COLOR) {
        const uint8_t r = static_cast<uint8_t>((state.color_rgba >> 24) & 0xFFu);
        const uint8_t g = static_cast<uint8_t>((state.color_rgba >> 16) & 0xFFu);
        const uint8_t bl = static_cast<uint8_t>((state.color_rgba >> 8) & 0xFFu);
        ok &= cfg_.cocos_bridge->set_color(entry.handle, {r, g, bl});
    }
    if (mask & ARK_VISUAL_TARGET_STATE_OPACITY) {
        if (entry.target_id == ARK_VISUAL_TARGET_COMBO_LABEL) {
            ok &= cfg_.cocos_bridge->set_cascade_opacity(entry.handle, true);
        }
        ok &= cfg_.cocos_bridge->set_opacity(entry.handle, static_cast<uint8_t>(state.color_rgba & 0xFFu));
    }
    if (mask & ARK_VISUAL_TARGET_STATE_VISIBLE) {
        ok &= cfg_.cocos_bridge->set_visible(entry.handle, state.visible != 0u);
    }
    if (mask & ARK_VISUAL_TARGET_STATE_TEXT) {
        ok &= cfg_.cocos_bridge->set_text(entry.handle, entry.last_text_owned);
    }
    if (mask & ARK_VISUAL_TARGET_STATE_BLEND) {
        ok &= cfg_.cocos_bridge->set_sprite_blend_func(entry.handle, state.blend_src, state.blend_dst);
    }
    if (mask & ARK_VISUAL_TARGET_STATE_LOCAL_Z) {
        ok &= cfg_.cocos_bridge->set_local_z_order(entry.handle, state.local_z);
    }
    if (mask & ARK_VISUAL_TARGET_STATE_GLOBAL_Z) {
        ok &= cfg_.cocos_bridge->set_global_z_order(entry.handle, state.global_z);
    }
    return ok;
}

void GameplayVisualsService::reproject_track_targets_locked() noexcept {
    for (auto& entry : hosted_targets_) {
        if (entry.is_track_target && entry.has_authored_state) {
            apply_state_to_hosted_locked(entry, entry.last_state);
        }
    }
}

void GameplayVisualsService::release_hosted_targets_locked(std::string_view owner_filter) noexcept {
    // 1. Destroy owned fallback helper nodes in strict reverse creation order.
    for (auto it = hosted_targets_.rbegin(); it != hosted_targets_.rend(); ++it) {
        if (!owner_filter.empty() && it->owner_mod_id != owner_filter) continue;
        if (it->owned_fallback && it->handle != kInvalidNodeHandle && cfg_.cocos_bridge) {
            (void)cfg_.cocos_bridge->remove_node(it->handle);
        }
    }
    // 2. Remove hosted entries for this owner (or all if empty).
    std::erase_if(hosted_targets_, [&](const HostedNativeTarget& e) {
        return owner_filter.empty() || e.owner_mod_id == owner_filter;
    });
    // 3. Restore every captured native baseline no longer referenced by any remaining hosted target (reverse order).
    for (auto it = baseline_capture_order_.rbegin(); it != baseline_capture_order_.rend();) {
        const uint64_t h = *it;
        const bool still_referenced = std::any_of(hosted_targets_.begin(), hosted_targets_.end(),
                                                  [h](const HostedNativeTarget& e) {
                                                      return e.handle == h || e.companion == h;
                                                  });
        if (!still_referenced) {
            if (auto bit = captured_baselines_.find(h); bit != captured_baselines_.end()) {
                restore_node_baseline_locked(bit->second);
                if (release_ref_ && bit->second.gl_program_state) release_ref_(bit->second.gl_program_state);
                captured_baselines_.erase(bit);
            }
            it = std::reverse_iterator(baseline_capture_order_.erase(std::next(it).base()));
        } else {
            ++it;
        }
    }
    authors_pause_ = std::any_of(hosted_targets_.begin(), hosted_targets_.end(), [](const HostedNativeTarget& e) {
        return e.target_id == ARK_VISUAL_TARGET_PAUSE_BUTTON;
    });
    if (hosted_targets_.empty()) {
        pause_menu_suspended_ = false;
    }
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

    std::lock_guard lock(control_mutex_);
    if ((!cfg_.gameplay || !cfg_.gameplay->is_active()) && mock_native_targets_.empty()) {
        return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;
    }

    bool owned_fallback = false;
    const ArkNodeHandle handle =
        resolve_target_handle_locked(resolved_id, /*allow_create_fallback=*/false, mod_id, owned_fallback);
    if (handle == kInvalidNodeHandle) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;

    std::memset(out_handle, 0, sizeof(*out_handle));
    out_handle->struct_size = sizeof(ArkNativeVisualTargetHandle);
    out_handle->target_id = static_cast<uint32_t>(resolved_id);
    out_handle->node_handle = handle;
    out_handle->scene_generation = (cfg_.gameplay && cfg_.gameplay->is_active())
                                       ? cfg_.gameplay->scene_generation()
                                       : (mock_binding_ ? mock_binding_->scene_generation : 1u);
    out_handle->flags = 1u | (resolved_id == ARK_VISUAL_TARGET_BEATLINES ? ARK_VISUAL_TARGET_HANDLE_FLAG_SCALE_X_ONLY : 0u);
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::attach_native_visual_target(
    const ArkModContext* ctx,
    ArkNativeVisualTargetId target_id,
    const char* target_name,
    uint32_t attach_flags,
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

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("gameplay_visuals.attach_target", /*hot_path=*/false, owner);
        st != ARK_GAMEPLAY_VISUALS_OK) {
        return st;
    }
    if ((!cfg_.gameplay || !cfg_.gameplay->is_active()) && mock_native_targets_.empty()) {
        return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;
    }

    if (owner && !ownership_.track(mod_id, [this](std::string_view id) {
            std::string copy(id);
            unregister_mod(copy.c_str());
        }, 610, core::ResourceThread::Any)) {
        return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    }

    const bool is_clone = (attach_flags & ARK_VISUAL_TARGET_FLAG_CLONE) != 0u;

    // Reuse existing attachment if this mod already attached the same non-cloned target_id.
    if (!is_clone) {
        for (const auto& existing : hosted_targets_) {
            if (!existing.is_clone &&
                existing.target_id == static_cast<uint32_t>(resolved_id) &&
                existing.owner_mod_id == mod_id &&
                (existing.deferred_video || (existing.handle != kInvalidNodeHandle &&
                 (!cfg_.cocos_bridge || cfg_.cocos_bridge->is_valid(existing.handle))))) {
                std::memset(out_handle, 0, sizeof(*out_handle));
                out_handle->struct_size = sizeof(ArkNativeVisualTargetHandle);
                out_handle->target_id = existing.target_id;
                out_handle->node_handle = existing.handle;
                out_handle->scene_generation = existing.scene_generation;
                out_handle->flags = existing.handle_flags;
                return ARK_GAMEPLAY_VISUALS_OK;
            }
        }
    }

    const bool allow_fallback = (attach_flags & ARK_VISUAL_TARGET_FLAG_CREATE_FALLBACK) != 0u ||
                                (resolved_id == ARK_VISUAL_TARGET_DARKEN);
    bool owned_fallback = false;
    ArkNodeHandle handle = kInvalidNodeHandle;
    bool deferred_video = false;
    bool has_clone_anchor = false;
    float clone_anchor[3]{0.0f, 0.0f, 0.0f};

    if (is_clone) {
        if (!cfg_.cocos_bridge) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        bool unused = false;
        const auto tmpl = resolve_target_handle_locked(resolved_id, false, mod_id, unused);
        if (!tmpl || !cfg_.cocos_bridge->is_valid(tmpl)) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
        const auto parent = cfg_.cocos_bridge->get_parent(tmpl);
        if (!parent || !cfg_.cocos_bridge->is_valid(parent)) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
        handle = cfg_.cocos_bridge->create_visual_tree(mod_id, parent, tmpl);
        if (!handle) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        // Preserve the template's original native anchor so cloned HUD elements use
        // ARK_VISUAL_TARGET_STATE_ANCHORED_OFFSET identically to the stock target.
        if (auto bit = captured_baselines_.find(tmpl); bit != captured_baselines_.end() && bit->second.has_pos) {
            has_clone_anchor = true;
            clone_anchor[0] = bit->second.pos_x;
            clone_anchor[1] = bit->second.pos_y;
            clone_anchor[2] = bit->second.pos_z;
        } else if (auto pos = cfg_.cocos_bridge->get_position(handle)) {
            has_clone_anchor = true;
            clone_anchor[0] = pos->x;
            clone_anchor[1] = pos->y;
            if (void* raw = cfg_.cocos_bridge->raw_node_of(handle);
                raw && cfg_.cocos_bridge->has_native_cocos_nodes() && cfg_.gameplay &&
                cfg_.gameplay->is_active() && mock_native_targets_.empty()) {
                clone_anchor[2] = bindings::CocosNodeView(raw, bindings_.get()).position_z_field();
            }
        }
        owned_fallback = true;
    } else if ((resolved_id == ARK_VISUAL_TARGET_WORLD_CANVAS ||
                resolved_id == ARK_VISUAL_TARGET_SCREEN_CANVAS ||
                resolved_id == ARK_VISUAL_TARGET_CAMERA_CANVAS) &&
               !mock_native_targets_.contains(static_cast<uint32_t>(resolved_id))) {
        // Resolution returns the read-only mounting anchor. Never write a canvas
        // transform into GameScene or UILayer, where it would affect unrelated siblings.
        if (!cfg_.cocos_bridge) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        bool unused = false;
        const auto anchor = resolve_target_handle_locked(resolved_id, false, mod_id, unused);
        if (!anchor) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
        handle = cfg_.cocos_bridge->create_visual_tree(mod_id, anchor, kInvalidNodeHandle);
        if (!handle) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        owned_fallback = true;
    } else {
        handle = resolve_target_handle_locked(resolved_id, allow_fallback, mod_id, owned_fallback);
        if (handle == kInvalidNodeHandle) {
            if (resolved_id == ARK_VISUAL_TARGET_VIDEO_BG && (attach_flags & ARK_VISUAL_TARGET_FLAG_LAZY_BIND) != 0u) {
                deferred_video = true;
            } else {
                return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
            }
        }
    }

    if (!owned_fallback && handle != kInvalidNodeHandle) {
        for (const auto& other : hosted_targets_) {
            if (other.handle == handle && other.target_id != static_cast<uint32_t>(resolved_id)) {
                return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
            }
        }
        capture_node_baseline_locked(handle);
    }

    uint32_t hflags = 1u;
    if (resolved_id == ARK_VISUAL_TARGET_TRACK && handle && cfg_.cocos_bridge) {
        if (auto blend = cfg_.cocos_bridge->get_sprite_blend_func(handle); blend && (*blend)[0] == 1u) {
            hflags |= ARK_VISUAL_TARGET_HANDLE_FLAG_PREMULTIPLIED;
        }
    }
    if (owned_fallback) hflags |= ARK_VISUAL_TARGET_HANDLE_FLAG_OWNED_FALLBACK;
    if (is_clone) hflags |= ARK_VISUAL_TARGET_HANDLE_FLAG_CLONED;
    if (resolved_id == ARK_VISUAL_TARGET_BEATLINES) hflags |= ARK_VISUAL_TARGET_HANDLE_FLAG_SCALE_X_ONLY;
    if (deferred_video) hflags |= ARK_VISUAL_TARGET_HANDLE_FLAG_DEFERRED_VIDEO;

    const uint64_t scene_gen = (cfg_.gameplay && cfg_.gameplay->is_active())
                                   ? cfg_.gameplay->scene_generation()
                                   : (mock_binding_ ? mock_binding_->scene_generation : 1u);

    HostedNativeTarget entry{};
    entry.target_id = static_cast<uint32_t>(resolved_id);
    entry.owner_mod_id = std::string(mod_id);
    entry.handle = handle;
    entry.scene_generation = scene_gen;
    entry.handle_flags = hflags;
    entry.owned_fallback = owned_fallback;
    entry.is_clone = is_clone;
    entry.deferred_video = deferred_video;
    entry.is_track_target = is_track_visual_target(entry.target_id);
    if (!is_clone && cfg_.cocos_bridge && handle &&
        (resolved_id == ARK_VISUAL_TARGET_JACKET || resolved_id == ARK_VISUAL_TARGET_JACKET_BG)) {
        auto sibling = [&](const char* name) {
            const auto parent = cfg_.cocos_bridge->get_parent(handle);
            return parent ? cfg_.cocos_bridge->find_child_recursive(parent, name) : kInvalidNodeHandle;
        };
        if (resolved_id == ARK_VISUAL_TARGET_JACKET) {
            entry.companion = sibling("jacketImageHidden");
        } else if (sibling("uiright_1") == handle) {
            entry.baked_jacket_background = true;
            entry.companion = sibling("uiright_2");
        }
        if (entry.companion) capture_node_baseline_locked(entry.companion);
    }
    entry.has_anchor_pos = has_clone_anchor;
    entry.anchor_pos[0] = clone_anchor[0];
    entry.anchor_pos[1] = clone_anchor[1];
    entry.anchor_pos[2] = clone_anchor[2];
    hosted_targets_.push_back(std::move(entry));

    if (resolved_id == ARK_VISUAL_TARGET_PAUSE_BUTTON ||
        (attach_flags & ARK_VISUAL_TARGET_FLAG_AUTHORS_PAUSE) != 0u) {
        authors_pause_ = true;
    }

    std::memset(out_handle, 0, sizeof(*out_handle));
    out_handle->struct_size = sizeof(ArkNativeVisualTargetHandle);
    out_handle->target_id = static_cast<uint32_t>(resolved_id);
    out_handle->node_handle = handle;
    out_handle->scene_generation = scene_gen;
    out_handle->flags = hflags;
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::apply_native_target_state(
    const ArkModContext* ctx,
    const ArkNativeVisualTargetHandle* handle,
    const ArkNativeTargetState* state) {
    if (!handle || !state ||
        (handle->struct_size != 0 && handle->struct_size < sizeof(ArkNativeVisualTargetHandle)) ||
        (state->struct_size != 0 && state->struct_size < sizeof(ArkNativeTargetState))) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("gameplay_visuals.apply_target", /*hot_path=*/true, owner);
        st != ARK_GAMEPLAY_VISUALS_OK) {
        return st;
    }

    const bool lazy_video = handle->target_id == ARK_VISUAL_TARGET_VIDEO_BG &&
                            (handle->flags & ARK_VISUAL_TARGET_HANDLE_FLAG_DEFERRED_VIDEO) != 0;
    for (auto& entry : hosted_targets_) {
        if (entry.owner_mod_id != mod_id || entry.target_id != handle->target_id ||
            entry.scene_generation != handle->scene_generation) continue;
        // Only a deferred video token may survive a change of node handle.
        if (!(lazy_video && !entry.is_clone) &&
            (!handle->node_handle || entry.handle != handle->node_handle ||
             (cfg_.cocos_bridge && !cfg_.cocos_bridge->is_valid(entry.handle)))) continue;
        return apply_state_to_hosted_locked(entry, *state) ? ARK_GAMEPLAY_VISUALS_OK
                                                           : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
    }
    return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
}

ArkGameplayVisualsStatus GameplayVisualsService::get_native_target_screen_rect(
    const ArkModContext* ctx,
    const ArkNativeVisualTargetHandle* handle,
    ArkScreenRect2D* out_rect) {
    if (!handle || !out_rect ||
        (handle->struct_size != 0 && handle->struct_size < sizeof(ArkNativeVisualTargetHandle))) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::lock_guard lock(control_mutex_);
    ArkNodeHandle node_h = handle->node_handle;
    if (node_h == kInvalidNodeHandle) {
        for (const auto& entry : hosted_targets_) {
            if (entry.target_id == handle->target_id && entry.handle != kInvalidNodeHandle) {
                node_h = entry.handle;
                break;
            }
        }
    }
    if (node_h == kInvalidNodeHandle || !cfg_.cocos_bridge || !cfg_.cocos_bridge->is_valid(node_h)) {
        return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
    }
    if (auto bounds = cfg_.cocos_bridge->get_design_bounds(node_h)) {
        out_rect->x = bounds->cx - bounds->width * 0.5f;
        out_rect->y = bounds->cy - bounds->height * 0.5f;
        out_rect->width = bounds->width;
        out_rect->height = bounds->height;
        return ARK_GAMEPLAY_VISUALS_OK;
    }
    const auto pos = cfg_.cocos_bridge->get_position(node_h).value_or(Vec2f{0.0f, 0.0f});
    const auto sz = cfg_.cocos_bridge->get_content_size(node_h).value_or(Vec2f{0.0f, 0.0f});
    const auto sc = cfg_.cocos_bridge->get_scale(node_h).value_or(Vec2f{1.0f, 1.0f});
    const auto an = cfg_.cocos_bridge->get_anchor(node_h).value_or(Vec2f{0.5f, 0.5f});
    const float w = sz.x * std::fabs(sc.x);
    const float h = sz.y * std::fabs(sc.y);
    out_rect->x = pos.x - an.x * w;
    out_rect->y = pos.y - an.y * h;
    out_rect->width = w;
    out_rect->height = h;
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::set_pause_menu_suspended(const ArkModContext* ctx, bool paused) {
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("gameplay_visuals.pause_suspend", /*hot_path=*/false, owner);
        st != ARK_GAMEPLAY_VISUALS_OK) {
        return st;
    }
    if (pause_menu_suspended_ == paused) return ARK_GAMEPLAY_VISUALS_OK;
    pause_menu_suspended_ = paused;
    if (paused) {
        // Keep chart-authored visibility on the HUD, labels and jacket throughout pause.
        for (const auto& entry : hosted_targets_) {
            if (entry.target_id == ARK_VISUAL_TARGET_PAUSE_BUTTON && !entry.is_clone && entry.handle != kInvalidNodeHandle) {
                if (auto bit = captured_baselines_.find(entry.handle); bit != captured_baselines_.end()) {
                    restore_node_baseline_locked(bit->second);
                }
            }
        }
    } else {
        // Reapply the authored pause button state when play resumes.
        for (auto& entry : hosted_targets_) {
            if (entry.target_id == ARK_VISUAL_TARGET_PAUSE_BUTTON && !entry.is_clone && entry.has_authored_state) {
                apply_state_to_hosted_locked(entry, entry.last_state);
            }
        }
    }
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::reproject_track_targets(const ArkModContext* ctx) {
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("gameplay_visuals.reproject_track", /*hot_path=*/true, owner);
        st != ARK_GAMEPLAY_VISUALS_OK) {
        return st;
    }
    reproject_track_targets_locked();
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::release_native_visual_targets(const ArkModContext* ctx) {
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("gameplay_visuals.release_targets", /*hot_path=*/false, owner);
        st != ARK_GAMEPLAY_VISUALS_OK) {
        return st;
    }
    release_hosted_targets_locked(mod_id);
    return ARK_GAMEPLAY_VISUALS_OK;
}

void GameplayVisualsService::bind_video_background_backend(IGameplayPort::VideoBackgroundBackend backend) {
    std::lock_guard lock(control_mutex_);
    video_bg_backend_ = std::move(backend);
}

void GameplayVisualsService::bind_anomaly_control_backend(IGameplayPort::AnomalyControlBackend backend) {
    std::lock_guard lock(control_mutex_);
    anomaly_backend_ = std::move(backend);
}

void GameplayVisualsService::release_active_video_bg_locked(std::string_view owner_filter) noexcept {
    if (active_video_bg_handle_ == kInvalidNodeHandle) return;
    if (!owner_filter.empty() && active_video_bg_owner_ != owner_filter) return;
    const ArkNodeHandle h = active_video_bg_handle_;
    active_video_bg_handle_ = kInvalidNodeHandle;
    active_video_bg_owner_.clear();
    if (video_bg_backend_.release) {
        (void)video_bg_backend_.release(h);
    }
    for (auto& entry : hosted_targets_) {
        if (entry.target_id == ARK_VISUAL_TARGET_VIDEO_BG && entry.handle == h) {
            entry.handle = kInvalidNodeHandle;
            entry.deferred_video = true;
            entry.handle_flags |= ARK_VISUAL_TARGET_HANDLE_FLAG_DEFERRED_VIDEO;
        }
    }
}

void GameplayVisualsService::notify_video_background_ready_locked(ArkNodeHandle video_handle) {
    if (video_handle == kInvalidNodeHandle) return;
    active_video_bg_handle_ = video_handle;
    for (auto& entry : hosted_targets_) {
        if (entry.target_id == ARK_VISUAL_TARGET_VIDEO_BG && (entry.deferred_video || entry.handle == kInvalidNodeHandle)) {
            entry.handle = video_handle;
            entry.deferred_video = false;
            entry.handle_flags &= ~ARK_VISUAL_TARGET_HANDLE_FLAG_DEFERRED_VIDEO;
            capture_node_baseline_locked(video_handle);
            if (entry.has_authored_state) {
                apply_state_to_hosted_locked(entry, entry.last_state);
            }
        }
    }
}

void GameplayVisualsService::notify_video_background_ready(ArkNodeHandle video_handle) {
    if (video_handle == kInvalidNodeHandle) return;
    std::lock_guard lock(control_mutex_);
    notify_video_background_ready_locked(video_handle);
}

ArkGameplayVisualsStatus GameplayVisualsService::attach_video_background(
    const ArkModContext* ctx,
    const char* resource_id,
    int32_t offset_ms,
    ArkNativeVisualTargetHandle* out_handle) {
    if (!resource_id || !resource_id[0] || !out_handle ||
        (out_handle->struct_size != 0 && out_handle->struct_size < sizeof(ArkNativeVisualTargetHandle))) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    IGameplayPort::VideoBackgroundBackend backend;
    {
        std::lock_guard lock(control_mutex_);
        if (const auto st = enforce_offline_write("gameplay_visuals.attach_video_bg", /*hot_path=*/false, owner);
            st != ARK_GAMEPLAY_VISUALS_OK) {
            return st;
        }
        if ((!cfg_.gameplay || !cfg_.gameplay->is_active()) && mock_native_targets_.empty() && !mock_binding_) {
            return ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE;
        }
        if (!video_bg_backend_.attach || (video_bg_backend_.is_ready && !video_bg_backend_.is_ready())) {
            return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        }
        if (owner && !ownership_.track(mod_id, [this](std::string_view id) {
                std::string copy(id);
                unregister_mod(copy.c_str());
            }, 610, core::ResourceThread::Any)) {
            return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        }
        backend = video_bg_backend_;
    }

    const ArkNodeHandle vh = backend.attach(mod_id, resource_id, offset_ms);
    if (vh == kInvalidNodeHandle) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;

    std::lock_guard lock(control_mutex_);
    active_video_bg_handle_ = vh;
    active_video_bg_owner_.assign(mod_id.data(), mod_id.size());
    notify_video_background_ready_locked(vh);

    const uint64_t scene_gen = (cfg_.gameplay && cfg_.gameplay->is_active())
                                   ? cfg_.gameplay->scene_generation()
                                   : (mock_binding_ ? mock_binding_->scene_generation : 1u);
    std::memset(out_handle, 0, sizeof(*out_handle));
    out_handle->struct_size = sizeof(ArkNativeVisualTargetHandle);
    out_handle->target_id = static_cast<uint32_t>(ARK_VISUAL_TARGET_VIDEO_BG);
    out_handle->node_handle = vh;
    out_handle->scene_generation = scene_gen;
    out_handle->flags = 1u;
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::sync_video_background(
    const ArkModContext* ctx,
    const ArkNativeVisualTargetHandle* handle,
    const ArkVideoBgState* state) {
    if (!handle || !state ||
        (handle->struct_size != 0 && handle->struct_size < sizeof(ArkNativeVisualTargetHandle)) ||
        (state->struct_size != 0 && state->struct_size < sizeof(ArkVideoBgState)) ||
        !std::isfinite(state->source_ms) || !std::isfinite(state->rate)) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    IGameplayPort::VideoBackgroundBackend backend;
    ArkNodeHandle vh = kInvalidNodeHandle;
    {
        std::lock_guard lock(control_mutex_);
        if (const auto st = enforce_offline_write("gameplay_visuals.sync_video_bg", /*hot_path=*/true, owner);
            st != ARK_GAMEPLAY_VISUALS_OK) {
            return st;
        }
        if (active_video_bg_handle_ == kInvalidNodeHandle) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
        if (handle->node_handle != 0 && handle->node_handle != active_video_bg_handle_) {
            return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
        }
        if (!video_bg_backend_.sync) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        vh = active_video_bg_handle_;
        backend = video_bg_backend_;
    }
    return backend.sync(vh, *state) ? ARK_GAMEPLAY_VISUALS_OK : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
}

ArkGameplayVisualsStatus GameplayVisualsService::release_video_background(
    const ArkModContext* ctx,
    const ArkNativeVisualTargetHandle* handle) {
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    std::lock_guard lock(control_mutex_);
    if (const auto st = enforce_offline_write("gameplay_visuals.release_video_bg", /*hot_path=*/false, owner);
        st != ARK_GAMEPLAY_VISUALS_OK) {
        return st;
    }
    if (active_video_bg_handle_ == kInvalidNodeHandle) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
    if (handle && handle->node_handle != 0 && handle->node_handle != active_video_bg_handle_) {
        return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
    }
    release_active_video_bg_locked(mod_id);
    return ARK_GAMEPLAY_VISUALS_OK;
}

ArkGameplayVisualsStatus GameplayVisualsService::set_anomaly_policy(
    const ArkModContext* ctx,
    const char* class_pattern,
    ArkAnomalyControlPolicy policy) {
    if (!class_pattern || !class_pattern[0] ||
        static_cast<uint32_t>(policy) > static_cast<uint32_t>(ARK_ANOMALY_POLICY_CUSTOM_HOOK)) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    IGameplayPort::AnomalyControlBackend backend;
    {
        std::lock_guard lock(control_mutex_);
        if (const auto st = enforce_offline_write("gameplay_visuals.set_anomaly_policy", /*hot_path=*/false, owner);
            st != ARK_GAMEPLAY_VISUALS_OK) {
            return st;
        }
        if (!anomaly_backend_.set_policy || (anomaly_backend_.is_ready && !anomaly_backend_.is_ready())) {
            return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        }
        if (owner && !ownership_.track(mod_id, [this](std::string_view id) {
                std::string copy(id);
                unregister_mod(copy.c_str());
            }, 610, core::ResourceThread::Any)) {
            return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        }
        if (std::find(anomaly_policy_owners_.begin(), anomaly_policy_owners_.end(), mod_id) ==
            anomaly_policy_owners_.end()) {
            anomaly_policy_owners_.emplace_back(mod_id);
        }
        backend = anomaly_backend_;
    }
    return backend.set_policy(mod_id, class_pattern, policy) ? ARK_GAMEPLAY_VISUALS_OK
                                                             : ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
}

ArkGameplayVisualsStatus GameplayVisualsService::inspect_active_anomaly(
    const ArkModContext* ctx,
    char* out_name,
    size_t out_cap,
    size_t* out_len) {
    if ((!out_name && out_cap > 0) || (!out_name && !out_len)) {
        return ARK_GAMEPLAY_VISUALS_INVALID_ARG;
    }
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate(ctx, mod_id, owner); st != ARK_GAMEPLAY_VISUALS_OK) return st;

    IGameplayPort::AnomalyControlBackend backend;
    void* scene = nullptr;
    {
        std::lock_guard lock(control_mutex_);
        if (!anomaly_backend_.inspect_active) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        backend = anomaly_backend_;
        scene = current_scene_ptr();
    }
    const std::string active = scene ? backend.inspect_active(scene) : std::string{};
    if (out_len) *out_len = active.size();
    if (out_name && out_cap > 0) {
        const size_t n = std::min(active.size(), out_cap - 1u);
        if (n > 0) std::memcpy(out_name, active.data(), n);
        out_name[n] = '\0';
    }
    return ARK_GAMEPLAY_VISUALS_OK;
}

void GameplayVisualsService::unregister_mod(const char* mod_id) {
    if (!mod_id || !*mod_id) return;
    IGameplayPort::AnomalyControlBackend anom_backend;
    {
        std::lock_guard lock(control_mutex_);
        release_active_video_bg_locked(mod_id);
        release_hosted_targets_locked(mod_id);
        if (lease_active_.load(std::memory_order_acquire) && lease_owner_mod_ == mod_id) {
            restore_dual_baseline_locked();
            lease_active_.store(false, std::memory_order_release);
            active_lease_id_ = 0;
            lease_owner_mod_.clear();
            lease_owner_token_.reset();
        }
        if (std::erase(anomaly_policy_owners_, mod_id) > 0) {
            anom_backend = anomaly_backend_;
        }
    }
    if (anom_backend.unregister_mod) {
        anom_backend.unregister_mod(mod_id);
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

void GameplayVisualsService::set_mock_native_targets_for_test(std::unordered_map<uint32_t, ArkNodeHandle> targets) {
    std::lock_guard lock(control_mutex_);
    mock_native_targets_ = std::move(targets);
}

size_t GameplayVisualsService::hosted_target_count() const noexcept {
    std::lock_guard lock(control_mutex_);
    return hosted_targets_.size();
}

size_t GameplayVisualsService::captured_baseline_count() const noexcept {
    std::lock_guard lock(control_mutex_);
    return captured_baselines_.size();
}

void GameplayContext::bind_video_background_backend(VideoBackgroundBackend backend) {
    if (visuals_service_) visuals_service_->bind_video_background_backend(std::move(backend));
}

void GameplayContext::bind_anomaly_control_backend(AnomalyControlBackend backend) {
    if (visuals_service_) visuals_service_->bind_anomaly_control_backend(std::move(backend));
}

void GameplayContext::notify_video_background_ready(ArkNodeHandle video_handle) {
    if (visuals_service_) visuals_service_->notify_video_background_ready(video_handle);
}

} // namespace ark::runtime
