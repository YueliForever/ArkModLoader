#include "gameplay_service/gameplay_context.hpp"

#include <algorithm>
#include <cmath>
#include <compare>
#include <cstring>
#include <numbers>
#include <unordered_map>
#include <limits>
#include <map>
#include <set>
#include <utility>

#include "ark/core/shadow_vtable_manager.hpp"
#include "host/registry_port.hpp"
#include "host/typed_event_bus.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/touch_port.hpp"

namespace ark::runtime {
/* ========================================================================= */
/* Live LogicChart Introspection & 3D Camera::project Bridge */
/* ========================================================================= */

void GameplayContext::bind_note_vtables(const core::RttiResolver& resolver) {
    std::lock_guard lock(mutex_);
    if (const auto* c = resolver.find_class("LogicTapNote"))    tap_vt_ = c->vtable_vaddr;
    if (const auto* c = resolver.find_class("LogicHoldNote"))   hold_vt_ = c->vtable_vaddr;
    if (const auto* c = resolver.find_class("LogicArcNote"))    arc_vt_ = c->vtable_vaddr;
    if (const auto* c = resolver.find_class("LogicArcTapNote")) arctap_vt_ = c->vtable_vaddr;
    if (const auto* c = resolver.find_class("LogicFlickNote"))  flick_vt_ = c->vtable_vaddr;
}

void GameplayContext::set_note_vtables(uintptr_t tap_vt,
                                       uintptr_t hold_vt,
                                       uintptr_t arc_vt,
                                       uintptr_t arctap_vt,
                                       uintptr_t flick_vt) noexcept {
    std::lock_guard lock(mutex_);
    tap_vt_ = tap_vt;
    hold_vt_ = hold_vt;
    arc_vt_ = arc_vt;
    arctap_vt_ = arctap_vt;
    flick_vt_ = flick_vt;
}

NoteKind GameplayContext::classify_logic_note(const void* note_ptr) const noexcept {
    if (!note_ptr) return NoteKind::Unknown;
    const uintptr_t vt = reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(note_ptr));
    if (vt == 0) return NoteKind::Unknown;
    if (vt == tap_vt_)    return NoteKind::Tap;
    if (vt == hold_vt_)   return NoteKind::Hold;
    if (vt == arc_vt_)    return NoteKind::Arc;
    if (vt == arctap_vt_) return NoteKind::ArcTap;
    if (vt == flick_vt_)  return NoteKind::Flick;
    return NoteKind::Unknown;
}

void* GameplayContext::resolve_active_camera(void* scene, void* game) const noexcept {
    const auto& b = bindings_.get();
    bindings::CameraControllerView cam_ctrl(nullptr, b);
    if (scene) {
        if (const auto track = bindings::GameSceneView(scene, b).track_layer()) {
            cam_ctrl = track.camera_controller();
        }
    }
    if (!cam_ctrl && game) {
        cam_ctrl = bindings::GameModelView(game, b).camera_controller();
    }
    return cam_ctrl ? cam_ctrl.camera().raw() : nullptr;
}

uint16_t GameplayContext::track_camera_mask() const {
    const auto& b = bindings_.get();
    void* scene = active_scene();
    if (!scene) return 0;
    void* game = bindings::GameSceneView(scene, b).game_model().raw();
    void* camera = resolve_active_camera(scene, game);
    if (!camera) return 0;
    return bindings::CocosCameraView(camera, b).camera_flag();
}

bool GameplayContext::read_view_projection_matrix(void* camera, float out_vp[16]) const noexcept {
    if (!camera || !out_vp) return false;
    const bindings::CocosCameraView cv(camera, bindings_.get());
    if (cv.view_projection_dirty() == 0) {
        const auto vp = cv.view_projection_mat4();
        std::memcpy(out_vp, vp.values.data(), 16 * sizeof(float));
        return true;
    }
    // Recompute VP = Projection * View in OpenGL column-major order without mutating game memory
    const auto p = cv.projection_mat4().values;
    const auto v = cv.view_mat4().values;
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            out_vp[col * 4 + row] =
                p[0 * 4 + row] * v[col * 4 + 0] +
                p[1 * 4 + row] * v[col * 4 + 1] +
                p[2 * 4 + row] * v[col * 4 + 2] +
                p[3 * 4 + row] * v[col * 4 + 3];
        }
    }
    return true;
}

ProjectedPoint GameplayContext::project_with_matrix(const float vp[16],
                                                    const Vec2f& win_size,
                                                    float wx,
                                                    float wy,
                                                    float wz) noexcept {
    ProjectedPoint out{};
    const float cx = vp[0] * wx + vp[4] * wy + vp[8]  * wz + vp[12];
    const float cy = vp[1] * wx + vp[5] * wy + vp[9]  * wz + vp[13];
    const float cz = vp[2] * wx + vp[6] * wy + vp[10] * wz + vp[14];
    const float cw = vp[3] * wx + vp[7] * wy + vp[11] * wz + vp[15];
    out.clip_w = cw;
    if (cw <= 1e-4f) {
        out.visible = false;
        return out;
    }
    const float inv_w = 1.0f / cw;
    const float ndc_x = cx * inv_w;
    const float ndc_y = cy * inv_w;
    const float ndc_z = cz * inv_w;
    out.x = (ndc_x + 1.0f) * 0.5f * win_size.x;
    out.y = (ndc_y + 1.0f) * 0.5f * win_size.y;
    out.ndc_z = ndc_z;
    out.visible = std::isfinite(out.x) && std::isfinite(out.y) && (ndc_z >= -1.05f && ndc_z <= 1.05f);
    return out;
}

void GameplayContext::set_mock_camera_vp_for_test(std::optional<std::array<float, 16>> vp,
                                                 bool mirrored,
                                                 bool flipped_sky,
                                                 uint64_t scene_gen_override,
                                                 float cam_z) {
    std::lock_guard lock(mutex_);
    if (vp.has_value()) {
        mock_camera_override_ = MockCameraOverride{*vp, mirrored, flipped_sky, scene_gen_override, cam_z};
    } else {
        mock_camera_override_.reset();
    }
    cached_geom_frame_ = 0;
}

FrameGeometrySnapshot GameplayContext::frame_geometry_snapshot() const {
    FrameGeometrySnapshot base = cocos_ ? cocos_->frame_geometry_snapshot() : FrameGeometrySnapshot{};
    const uint64_t ev_frame = TypedEventBus::current_event().frame;
    if (base.frame_id == 0 && ev_frame != 0) base.frame_id = ev_frame;

    void* scene = nullptr;
    GameRun run_copy{};
    std::optional<MockCameraOverride> mock_cam;
    {
        std::lock_guard lock(mutex_);
        scene = active_scene_;
        run_copy = run_;
        mock_cam = mock_camera_override_;
    }

    uint64_t scene_gen = base.scene_generation;
    if (mock_cam && mock_cam->scene_gen_override != 0) {
        scene_gen = mock_cam->scene_gen_override;
    } else if (scene) {
        scene_gen = run_copy.scene_generation != 0 ? run_copy.scene_generation : run_copy.game_generation;
    } else if (scene_lifecycle_) {
        const auto ssnap = scene_lifecycle_->scene_snapshot();
        if (ssnap.scene_generation != 0) scene_gen = ssnap.scene_generation;
    }

    const uint64_t tg_ver = timing_group_transform_version_.load(std::memory_order_acquire);
    const uint64_t run_id = scene ? run_copy.run_id : 0;

    // Fast path: reuse cached per-frame snapshot when frame_id, scene_generation,
    // viewport_generation, run_id, and timing-group transform version all match.
    {
        std::lock_guard lock(mutex_);
        if (base.frame_id != 0 &&
            cached_geom_frame_ == base.frame_id &&
            cached_geom_scene_gen_ == scene_gen &&
            cached_geom_vp_gen_ == base.viewport_generation &&
            cached_geom_tg_ver_ == tg_ver &&
            cached_geom_run_id_ == run_id) {
            return cached_frame_geom_;
        }
    }

    FrameGeometrySnapshot snap = base;
    snap.run_id = run_id;
    snap.scene_generation = scene_gen;
    snap.timing_group_transform_version = tg_ver;
    snap.geometry_revision = base.geometry_revision ^ (tg_ver << 16) ^ (scene_gen << 32);

    if (mock_cam) {
        snap.camera_valid = true;
        snap.view_proj = mock_cam->vp;
        snap.inv_vp_valid = invert_mat4_col_major(snap.view_proj.data(), snap.inv_view_proj.data());
        snap.mirrored = mock_cam->mirrored;
        snap.cam_z = mock_cam->cam_z;
        bool computed_flip = false;
        compute_camera_scale_and_sky_flip(snap.cam_z, snap.visible_height, mock_cam->flipped_sky,
                                          snap.z_reference, snap.cam_scale, computed_flip);
        snap.flipped_sky_plane = mock_cam->flipped_sky || computed_flip;
        snap.track_camera_mask = 1;
    } else if (scene) {
        const auto& b = bindings_.get();
        void* game = bindings::GameSceneView(scene, b).game_model().raw();
        if (game) {
            const bindings::GameModelView gm(game, b);
            const auto lc = gm.logic_chart();
            if (lc) {
                snap.mirrored = lc.is_mirror() != 0;
                snap.custom_mirror = lc.custom_mirror_map_flag() != 0;
            }
            void* camera = resolve_active_camera(scene, game);
            if (camera) {
                float vp[16]{};
                if (read_view_projection_matrix(camera, vp)) {
                    snap.camera_valid = true;
                    std::memcpy(snap.view_proj.data(), vp, sizeof(vp));
                    snap.inv_vp_valid = invert_mat4_col_major(snap.view_proj.data(), snap.inv_view_proj.data());
                }
                snap.cam_z = bindings::CocosNodeView(camera, b).position_z_field();
                snap.track_camera_mask = bindings::CocosCameraView(camera, b).camera_flag();
                const bool sky_flip_rule = lc && lc.sky_input_flip() != 0;
                compute_camera_scale_and_sky_flip(snap.cam_z, snap.visible_height, sky_flip_rule,
                                                  snap.z_reference, snap.cam_scale, snap.flipped_sky_plane);
            }
        }
    }

    if (snap.frame_id != 0) {
        std::lock_guard lock(mutex_);
        cached_frame_geom_ = snap;
        cached_geom_frame_ = snap.frame_id;
        cached_geom_scene_gen_ = scene_gen;
        cached_geom_vp_gen_ = base.viewport_generation;
        cached_geom_tg_ver_ = tg_ver;
        cached_geom_run_id_ = run_id;
    }
    return snap;
}

int32_t GameplayContext::project_points_batch(uint64_t expected_scene_generation,
                                              std::span<const ArkVec3> world_points,
                                              std::span<ArkProjectedPoint> out_points,
                                              size_t& out_written) const {
    out_written = 0;
    if (world_points.size() > ARK_GEOMETRY_BATCH_MAX_POINTS || out_points.size() < world_points.size()) {
        return ARK_GEOMETRY_INVALID_ARGUMENT;
    }
    const FrameGeometrySnapshot snap = frame_geometry_snapshot();
    if (expected_scene_generation != 0 && snap.scene_generation != expected_scene_generation) {
        return ARK_GEOMETRY_STALE_GENERATION;
    }
    if (!snap.camera_valid) {
        return ARK_GEOMETRY_UNAVAILABLE;
    }
    for (size_t i = 0; i < world_points.size(); ++i) {
        const auto& w = world_points[i];
        if (!std::isfinite(w.x) || !std::isfinite(w.y) || !std::isfinite(w.z)) {
            return ARK_GEOMETRY_INVALID_ARGUMENT;
        }
        float sx = 0.0f, sy = 0.0f, ndc_z = 0.0f, clip_w = 0.0f;
        bool vis = false;
        if (!project_world_with_snapshot(snap, w.x, w.y, w.z, sx, sy, ndc_z, clip_w, vis)) {
            return ARK_GEOMETRY_UNAVAILABLE;
        }
        out_points[i] = ArkProjectedPoint{sx, sy, ndc_z, clip_w, static_cast<uint8_t>(vis ? 1 : 0), {0, 0, 0}};
        ++out_written;
    }
    return ARK_GEOMETRY_OK;
}

int32_t GameplayContext::unproject_points_batch(uint64_t expected_scene_generation,
                                                std::span<const ArkScreenPoint> screen_points,
                                                std::span<ArkWorldRay> out_rays,
                                                size_t& out_written) const {
    out_written = 0;
    if (screen_points.size() > ARK_GEOMETRY_BATCH_MAX_POINTS || out_rays.size() < screen_points.size()) {
        return ARK_GEOMETRY_INVALID_ARGUMENT;
    }
    const FrameGeometrySnapshot snap = frame_geometry_snapshot();
    if (expected_scene_generation != 0 && snap.scene_generation != expected_scene_generation) {
        return ARK_GEOMETRY_STALE_GENERATION;
    }
    if (!snap.camera_valid) {
        return ARK_GEOMETRY_UNAVAILABLE;
    }
    if (!snap.inv_vp_valid) {
        return ARK_GEOMETRY_NOT_INVERTIBLE;
    }
    for (size_t i = 0; i < screen_points.size(); ++i) {
        const auto& p = screen_points[i];
        if (!std::isfinite(p.x) || !std::isfinite(p.y)) {
            return ARK_GEOMETRY_INVALID_ARGUMENT;
        }
        float org[3]{};
        float dir[3]{};
        if (!unproject_screen_with_snapshot(snap, p.x, p.y, org, dir)) {
            return ARK_GEOMETRY_NOT_INVERTIBLE;
        }
        out_rays[i] = ArkWorldRay{{org[0], org[1], org[2]}, {dir[0], dir[1], dir[2]}};
        ++out_written;
    }
    return ARK_GEOMETRY_OK;
}

uint64_t GameplayContext::subscribe_viewport_changed(ViewportChangedCallback cb) {
    if (!cb) return 0;
    std::lock_guard lock(mutex_);
    const auto owner = core::current_owner();
    if (owner) {
        if (!owner->active()) return 0;
        if (!viewport_sub_domain_.track(owner->mod_id, [this](std::string_view) {
                remove_viewport_subscriptions_for_owner(core::current_owner());
            }, 990)) {
            return 0;
        }
    }
    bool reserved = false;
    if (owner) {
        if (owner->budget().try_reserve(core::BudgetBucket::MountsAndSubscriptions, 1) != core::BudgetRejectCode::Ok) {
            return 0;
        }
        reserved = true;
    }
    const uint64_t tok = next_viewport_sub_token_++;
    viewport_subs_.push_back(ViewportSubscription{tok, owner, std::move(cb), reserved});
    return tok;
}

bool GameplayContext::unsubscribe_viewport_changed(uint64_t token) {
    if (token == 0) return false;
    std::lock_guard lock(mutex_);
    const auto it = std::find_if(viewport_subs_.begin(), viewport_subs_.end(),
                                 [token](const ViewportSubscription& s) { return s.token == token; });
    if (it == viewport_subs_.end() || !core::same_owner(it->owner)) return false;
    if (it->budget_reserved && it->owner) {
        if (auto* ledger = it->owner->budget_if_allocated()) {
            ledger->release(core::BudgetBucket::MountsAndSubscriptions, 1);
        }
    }
    viewport_subs_.erase(it);
    return true;
}

void GameplayContext::remove_viewport_subscriptions_for_owner(const core::OwnerToken& owner) {
    std::lock_guard lock(mutex_);
    viewport_subs_.erase(std::remove_if(viewport_subs_.begin(), viewport_subs_.end(),
                                        [&](const ViewportSubscription& s) {
                                            if (s.owner == owner) {
                                                if (s.budget_reserved && s.owner) {
                                                    if (auto* ledger = s.owner->budget_if_allocated()) {
                                                        ledger->release(core::BudgetBucket::MountsAndSubscriptions, 1);
                                                    }
                                                }
                                                return true;
                                            }
                                            return false;
                                        }),
                         viewport_subs_.end());
}

void GameplayContext::on_viewport_changed(const FrameGeometrySnapshot&, uint64_t prev_vp_gen) {
    invalidate_frame_sample();
    {
        std::lock_guard lock(mutex_);
        // Rotation / viewport resize invalidates held finger rays from the old geometry.
        active_fingers_.clear();
    }
    const FrameGeometrySnapshot full = frame_geometry_snapshot();
    std::vector<std::pair<core::OwnerToken, ViewportChangedCallback>> cbs;
    {
        std::lock_guard lock(mutex_);
        cbs.reserve(viewport_subs_.size());
        for (const auto& s : viewport_subs_) {
            if (!s.owner || s.owner->active()) cbs.emplace_back(s.owner, s.cb);
        }
    }
    for (const auto& [owner, cb] : cbs) {
        if (!cb) continue;
        core::OwnerScope scope(owner);
        if (owner && !scope.entered()) continue;
        cb(full, prev_vp_gen);
    }
}

std::optional<ProjectedPoint> GameplayContext::project_world_to_screen(float wx, float wy, float wz) const {
    const FrameGeometrySnapshot snap = frame_geometry_snapshot();
    if (!snap.camera_valid) return std::nullopt;
    ProjectedPoint out{};
    if (!project_world_with_snapshot(snap, wx, wy, wz, out.x, out.y, out.ndc_z, out.clip_w, out.visible)) {
        return std::nullopt;
    }
    return out;
}

void GameplayContext::mark_gameplay_entered(void* scene) {
    static std::atomic<uint64_t> next_run{1};
    if (dispatcher_->has_main_thread() && !dispatcher_->is_main_thread()) return;
    uint64_t id;
    {
        std::lock_guard lock(mutex_);
        if (!scene || active_scene_ != scene || run_.run_id) return;
        gameplay_thread_ = std::this_thread::get_id();
        id = run_.run_id = next_run.fetch_add(1, std::memory_order_relaxed);
        run_.phase = RunPhase::Entered;
    }
    if (isolator_) {
        const auto run = run_snapshot();
        isolator_->bind_result_run(scene, id, run.scene_generation, run.chart.difficulty, run.chart_revision);
    }
    if (telemetry_) telemetry_->begin_run(scene, id);
    refresh_run_facts();
    track_chart_notes(scene);
}

bool GameplayContext::is_gameplay_thread() const noexcept {
    std::lock_guard lock(mutex_);
    return active_scene_ && gameplay_thread_ == std::this_thread::get_id();
}

std::optional<WorldRay> GameplayContext::unproject_screen_ray(float x, float y) const {
    if (!std::isfinite(x) || !std::isfinite(y)) return std::nullopt;
    {
        std::lock_guard lock(mutex_);
        if (!mock_camera_override_.has_value() && (!active_scene_ || gameplay_thread_ != std::this_thread::get_id())) {
            return std::nullopt;
        }
    }
    const FrameGeometrySnapshot snap = frame_geometry_snapshot();
    float org[3]{};
    float dir[3]{};
    if (!unproject_screen_with_snapshot(snap, x, y, org, dir)) return std::nullopt;
    return WorldRay{{org[0], org[1], org[2]}, {dir[0], dir[1], dir[2]}};
}

uint64_t GameplayContext::register_track_lane(ArkNodeHandle track, std::string_view mod,
                                             std::string_view id, const ArkTrackLaneSpec& spec) {
    if (!track_owner(mod)) return 0;
    if (!track || !is_gameplay_thread() || track_layer_handle() != track) return 0;
    if (!std::isfinite(spec.origin.x) || !std::isfinite(spec.origin.y) || !std::isfinite(spec.origin.z) ||
        !std::isfinite(spec.width) || spec.width <= 0.0f || !std::isfinite(spec.tilt_deg) ||
        !std::isfinite(spec.min_z) || !std::isfinite(spec.max_z) || spec.min_z >= spec.max_z ||
        !is_valid_registry_local_name(mod)) return 0;
    const auto qualified_id = qualify_registry_id(mod, id, false);
    if (!qualified_id) return 0;

    const double radians = std::remainder(static_cast<double>(spec.tilt_deg), 360.0) *
                           std::numbers::pi / 180.0;
    const double cosine = std::cos(radians);
    const double sine = std::sin(radians);
    const double half_width = 0.5 * spec.width;
    const auto corner = [&](double local_x, double local_z) {
        return std::array<double, 3>{spec.origin.x + local_x * cosine,
                                     spec.origin.y + local_x * sine,
                                     spec.origin.z + local_z};
    };
    const std::array points{corner(-half_width, spec.min_z), corner(-half_width, spec.max_z),
                            corner(half_width, spec.max_z), corner(half_width, spec.min_z)};
    std::array<ArkVec3, 4> corners{};
    for (size_t i = 0; i < points.size(); ++i) {
        for (double coordinate : points[i]) {
            if (std::abs(coordinate) > std::numeric_limits<float>::max()) return 0;
        }
        corners[i] = {static_cast<float>(points[i][0]), static_cast<float>(points[i][1]),
                      static_cast<float>(points[i][2])};
    }
    if (corners[0].z == corners[1].z ||
        (corners[0].x == corners[3].x && corners[0].y == corners[3].y)) return 0;

    std::vector<TrackLane> retired;
    uint64_t handle = 0;
    {
        std::lock_guard lock(mutex_);
        if (lanes_track_ != track) {
            retired.swap(track_lanes_);
            lanes_track_ = track;
            track_touch_count_ = 0;
        }
        if (std::any_of(track_lanes_.begin(), track_lanes_.end(),
                        [&](const TrackLane& lane) { return lane.qualified_id == *qualified_id; })) return 0;
        handle = next_track_lane_++;
        track_lanes_.push_back({handle, std::string(mod), *qualified_id, spec, cosine, sine, corners});
    }
    remove_track_lane_meshes(retired);
    return handle;
}

bool GameplayContext::unregister_track_lane(std::string_view mod, uint64_t lane) {
    if (!is_gameplay_thread()) return false;
    ArkNodeHandle mesh;
    {
        std::lock_guard lock(mutex_);
        const auto entry = std::find_if(track_lanes_.begin(), track_lanes_.end(), [&](const TrackLane& item) {
            return item.handle == lane && item.mod == mod && core::same_owner(item.activation);
        });
        if (entry == track_lanes_.end()) return false;
        mesh = entry->mesh;
        track_lanes_.erase(entry);
        if (track_lanes_.empty()) track_touch_count_ = 0;
    }
    if (mesh) cocos_->remove_node(mesh);
    return true;
}

void GameplayContext::remove_track_lanes_for_mod(std::string_view mod) {
    std::vector<ArkNodeHandle> meshes;
    {
        std::lock_guard lock(mutex_);
        std::erase_if(track_lanes_, [&](const TrackLane& entry) {
            if (entry.mod != mod || entry.activation != core::current_owner()) return false;
            if (entry.mesh) meshes.push_back(entry.mesh);
            return true;
        });
        if (track_lanes_.empty()) track_touch_count_ = 0;
    }
    if (cocos_) {
        for (const auto mesh : meshes) cocos_->remove_node(mesh);
    }
    remove_track_meshes_3d_for_mod(mod);
}

void GameplayContext::clear_track_lanes(void* scene) {
    std::vector<TrackLane> retired;
    {
        std::lock_guard lock(mutex_);
        if (scene != active_scene_) return;
        retired.swap(track_lanes_);
        lanes_track_ = kInvalidNodeHandle;
        track_touch_count_ = 0;
    }
    remove_track_lane_meshes(retired);
    clear_track_meshes_3d(scene);
}

void GameplayContext::remove_track_lane_meshes(const std::vector<TrackLane>& lanes) {
    if (!cocos_) return;
    for (const auto& lane : lanes) {
        if (lane.mesh) cocos_->remove_node(lane.mesh);
    }
}

void GameplayContext::remove_track_meshes_3d_for_mod(std::string_view mod) {
    std::vector<ArkNodeHandle> nodes;
    {
        std::lock_guard lock(mutex_);
        std::erase_if(track_meshes_3d_, [&](const TrackMesh3D& entry) {
            if (entry.mod != mod || entry.activation != core::current_owner()) return false;
            if (entry.draw_node) nodes.push_back(entry.draw_node);
            return true;
        });
    }
    if (cocos_) {
        for (const auto node : nodes) cocos_->remove_node(node);
    }
}

void GameplayContext::clear_track_meshes_3d(void* scene) {
    std::vector<TrackMesh3D> retired;
    {
        std::lock_guard lock(mutex_);
        if (scene != active_scene_) return;
        retired.swap(track_meshes_3d_);
        meshes_3d_track_ = kInvalidNodeHandle;
    }
    if (cocos_) {
        for (const auto& entry : retired) {
            if (entry.draw_node) cocos_->remove_node(entry.draw_node);
        }
    }
}

uint64_t GameplayContext::register_track_mesh_3d(ArkNodeHandle track,
                                                 std::string_view mod,
                                                 std::string_view id) {
    if (!track_owner(mod)) return 0;
    if (!is_gameplay_thread() || !track || mod.empty() || id.empty()) return 0;
    const ArkNodeHandle active_track = track_layer_handle();
    if (!active_track || track != active_track) return 0;

    std::string qualified;
    if (id.find(':') != std::string_view::npos) {
        qualified.assign(id);
    } else {
        qualified.reserve(mod.size() + 1 + id.size());
        qualified.append(mod).push_back(':');
        qualified.append(id);
    }

    std::vector<TrackMesh3D> retired;
    uint64_t handle = 0;
    {
        std::lock_guard lock(mutex_);
        if (meshes_3d_track_ != track) {
            retired.swap(track_meshes_3d_);
            meshes_3d_track_ = track;
        }
        const bool dup = std::any_of(track_meshes_3d_.begin(), track_meshes_3d_.end(),
                                     [&](const TrackMesh3D& entry) {
                                         return entry.mod == mod && entry.qualified_id == qualified;
                                     });
        if (dup) return 0;
        handle = next_track_mesh_3d_++;
        track_meshes_3d_.push_back(TrackMesh3D{handle, std::string(mod), std::move(qualified), {}, kInvalidNodeHandle});
    }
    if (cocos_) {
        for (const auto& entry : retired) {
            if (entry.draw_node) cocos_->remove_node(entry.draw_node);
        }
    }
    return handle;
}

bool GameplayContext::unregister_track_mesh_3d(std::string_view mod, uint64_t mesh) {
    if (!is_gameplay_thread()) return false;
    ArkNodeHandle node = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        const auto it = std::find_if(track_meshes_3d_.begin(), track_meshes_3d_.end(),
                                     [&](const TrackMesh3D& item) {
                                         return item.handle == mesh && item.mod == mod && core::same_owner(item.activation);
                                     });
        if (it == track_meshes_3d_.end()) return false;
        node = it->draw_node;
        track_meshes_3d_.erase(it);
    }
    if (cocos_ && node) cocos_->remove_node(node);
    return true;
}

bool GameplayContext::render_track_mesh_3d_locked(TrackMesh3D& mesh, const float vp[16], const Vec2f& win) {
    if (!cocos_ || !mesh.draw_node || !cocos_->is_valid(mesh.draw_node)) return false;
    if (mesh.vertices.empty()) {
        cocos_->draw_clear(mesh.draw_node);
        cocos_->set_visible(mesh.draw_node, false);
        return true;
    }

    struct ClipVert {
        float cx, cy, cz, cw;
        float r, g, b, a;
    };
    struct ProjectedTri {
        DrawVertex v[3];
        float avg_ndc_z;
    };

    auto clip_plane = [](const ClipVert* in, int in_count, ClipVert* out, auto eval_dist) -> int {
        if (in_count <= 0) return 0;
        int out_count = 0;
        ClipVert prev = in[in_count - 1];
        float prev_d = eval_dist(prev);
        for (int i = 0; i < in_count; ++i) {
            const ClipVert cur = in[i];
            const float cur_d = eval_dist(cur);
            const bool prev_in = prev_d >= 0.0f;
            const bool cur_in = cur_d >= 0.0f;
            if (prev_in != cur_in) {
                const float denom = prev_d - cur_d;
                const float t = (std::abs(denom) > 1e-8f) ? std::clamp(prev_d / denom, 0.0f, 1.0f) : 0.0f;
                if (out_count < 8) {
                    out[out_count++] = ClipVert{
                        prev.cx + (cur.cx - prev.cx) * t,
                        prev.cy + (cur.cy - prev.cy) * t,
                        prev.cz + (cur.cz - prev.cz) * t,
                        prev.cw + (cur.cw - prev.cw) * t,
                        prev.r + (cur.r - prev.r) * t,
                        prev.g + (cur.g - prev.g) * t,
                        prev.b + (cur.b - prev.b) * t,
                        prev.a + (cur.a - prev.a) * t,
                    };
                }
            }
            if (cur_in && out_count < 8) {
                out[out_count++] = cur;
            }
            prev = cur;
            prev_d = cur_d;
        }
        return out_count;
    };

    auto to_clip = [&](const ArkTrackMesh3DVertex& src) -> ClipVert {
        return ClipVert{
            vp[0] * src.x + vp[4] * src.y + vp[8]  * src.z + vp[12],
            vp[1] * src.x + vp[5] * src.y + vp[9]  * src.z + vp[13],
            vp[2] * src.x + vp[6] * src.y + vp[10] * src.z + vp[14],
            vp[3] * src.x + vp[7] * src.y + vp[11] * src.z + vp[15],
            static_cast<float>(src.r),
            static_cast<float>(src.g),
            static_cast<float>(src.b),
            static_cast<float>(src.a),
        };
    };

    auto to_u8 = [](float v) -> uint8_t {
        return static_cast<uint8_t>(std::clamp(std::lround(v), 0l, 255l));
    };

    std::vector<ProjectedTri> tris;
    tris.reserve(mesh.vertices.size() / 3);
    const float guard_min_x = -win.x;
    const float guard_max_x = win.x * 2.0f;
    const float guard_min_y = -win.y;
    const float guard_max_y = win.y * 2.0f;

    for (size_t i = 0; i + 2 < mesh.vertices.size(); i += 3) {
        ClipVert buf_a[8];
        ClipVert buf_b[8];
        buf_a[0] = to_clip(mesh.vertices[i]);
        buf_a[1] = to_clip(mesh.vertices[i + 1]);
        buf_a[2] = to_clip(mesh.vertices[i + 2]);

        int cnt = clip_plane(buf_a, 3, buf_b, [](const ClipVert& v) { return v.cw - 1e-4f; });
        if (cnt < 3) continue;
        cnt = clip_plane(buf_b, cnt, buf_a, [](const ClipVert& v) { return v.cz + v.cw; });
        if (cnt < 3) continue;
        cnt = clip_plane(buf_a, cnt, buf_b, [](const ClipVert& v) { return v.cw - v.cz; });
        if (cnt < 3) continue;

        auto project_vert = [&](const ClipVert& cv, float& out_ndc_z) -> DrawVertex {
            const float inv_w = 1.0f / cv.cw;
            out_ndc_z = cv.cz * inv_w;
            return DrawVertex{
                (cv.cx * inv_w + 1.0f) * 0.5f * win.x,
                (cv.cy * inv_w + 1.0f) * 0.5f * win.y,
                to_u8(cv.r), to_u8(cv.g), to_u8(cv.b), to_u8(cv.a),
            };
        };

        float z0 = 0.0f;
        const DrawVertex dv0 = project_vert(buf_b[0], z0);
        for (int k = 1; k + 1 < cnt; ++k) {
            float z1 = 0.0f;
            float z2 = 0.0f;
            const DrawVertex dv1 = project_vert(buf_b[k], z1);
            const DrawVertex dv2 = project_vert(buf_b[k + 1], z2);
            if (!std::isfinite(dv0.x) || !std::isfinite(dv0.y) ||
                !std::isfinite(dv1.x) || !std::isfinite(dv1.y) ||
                !std::isfinite(dv2.x) || !std::isfinite(dv2.y)) {
                continue;
            }
            const float min_x = std::min({dv0.x, dv1.x, dv2.x});
            const float max_x = std::max({dv0.x, dv1.x, dv2.x});
            const float min_y = std::min({dv0.y, dv1.y, dv2.y});
            const float max_y = std::max({dv0.y, dv1.y, dv2.y});
            if (max_x < guard_min_x || min_x > guard_max_x ||
                max_y < guard_min_y || min_y > guard_max_y) {
                continue;
            }
            tris.push_back(ProjectedTri{{dv0, dv1, dv2}, (z0 + z1 + z2) * (1.0f / 3.0f)});
        }
    }

    if (tris.empty()) {
        cocos_->draw_clear(mesh.draw_node);
        cocos_->set_visible(mesh.draw_node, false);
        return true;
    }

    std::stable_sort(tris.begin(), tris.end(), [](const ProjectedTri& a, const ProjectedTri& b) {
        return a.avg_ndc_z > b.avg_ndc_z; // Painter's order: farthest (+1) first, nearest (-1) last
    });

    std::vector<DrawVertex> batch;
    batch.reserve(tris.size() * 3);
    for (const auto& t : tris) {
        batch.push_back(t.v[0]);
        batch.push_back(t.v[1]);
        batch.push_back(t.v[2]);
    }

    if (!cocos_->draw_replace_triangles(mesh.draw_node, batch)) {
        cocos_->set_visible(mesh.draw_node, false);
        return false;
    }
    cocos_->set_visible(mesh.draw_node, true);
    return true;
}

bool GameplayContext::set_track_mesh_3d(std::string_view mod,
                                        uint64_t mesh,
                                        std::span<const ArkTrackMesh3DVertex> vertices) {
    if (!cocos_ || !is_gameplay_thread() || vertices.size() > ARK_TRACK_MESH_3D_MAX_VERTICES ||
        vertices.size() % 3 != 0) {
        return false;
    }
    for (const auto& v : vertices) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) return false;
    }
    const ArkNodeHandle track = track_layer_handle();
    std::unique_lock lock(mutex_);
    if (!track || track != meshes_3d_track_) return false;
    const auto entry = std::find_if(track_meshes_3d_.begin(), track_meshes_3d_.end(),
                                    [&](const TrackMesh3D& item) {
                                        return item.handle == mesh && item.mod == mod && core::same_owner(item.activation);
                                    });
    if (entry == track_meshes_3d_.end()) return false;

    if (vertices.empty()) {
        entry->vertices.clear();
        const auto node = std::exchange(entry->draw_node, kInvalidNodeHandle);
        lock.unlock();
        if (node) cocos_->remove_node(node);
        return true;
    }

    auto node = entry->draw_node;
    const bool create = !node || !cocos_->is_valid(node);
    if (create) {
        const auto root = cocos_->wrap_borrowed_node(active_scene_, active_scene_);
        node = cocos_->create_draw_node(mod, root, 0);
        if (!node) return false;
    }
    entry->draw_node = node;
    entry->vertices.assign(vertices.begin(), vertices.end());

    void* camera = resolve_active_camera(
        active_scene_, bindings::GameSceneView(active_scene_, bindings_.get()).game_model().raw());
    float vp[16]{};
    if (read_view_projection_matrix(camera, vp)) {
        render_track_mesh_3d_locked(*entry, vp, cocos_->get_win_size());
    } else {
        cocos_->set_visible(node, false);
    }
    return true;
}

std::array<float, 16> GameplayContext::TrackLane::world_matrix() const noexcept {
    const float c = static_cast<float>(cosine);
    const float s = static_cast<float>(sine);
    // DrawNode XY maps to the lane's width and world +Z.
    return {c, s, 0, 0,  0, 0, 1, 0,  s, -c, 0, 0,  spec.origin.x, spec.origin.y, spec.origin.z, 1};
}

bool GameplayContext::set_track_lane_mesh(std::string_view mod, uint64_t lane,
                                          std::span<const ArkTrackMeshVertex> vertices) {
    if (!cocos_ || !is_gameplay_thread() || vertices.size() > ARK_TRACK_MESH_MAX_VERTICES ||
        vertices.size() % 3 != 0) return false;
    const ArkNodeHandle track = track_layer_handle();
    std::unique_lock lock(mutex_);
    if (!track || track != lanes_track_) return false;
    const auto entry = std::find_if(track_lanes_.begin(), track_lanes_.end(), [&](const TrackLane& item) {
        return item.handle == lane && item.mod == mod && core::same_owner(item.activation);
    });
    if (entry == track_lanes_.end()) return false;
    if (vertices.empty()) {
        const auto mesh = std::exchange(entry->mesh, kInvalidNodeHandle);
        lock.unlock();
        if (mesh) cocos_->remove_node(mesh);
        return true;
    }

    std::vector<DrawVertex> batch;
    batch.reserve(vertices.size());
    for (const auto& vertex : vertices) {
        if (!std::isfinite(vertex.lane_x) || !std::isfinite(vertex.lane_z) ||
            std::abs(vertex.lane_x) > 0.5 * entry->spec.width ||
            vertex.lane_z < entry->spec.min_z || vertex.lane_z > entry->spec.max_z) return false;
        batch.push_back({vertex.lane_x, vertex.lane_z, vertex.r, vertex.g, vertex.b, vertex.a});
    }
    void* camera = resolve_active_camera(
        active_scene_, bindings::GameSceneView(active_scene_, bindings_.get()).game_model().raw());
    if (!camera) return false;
    auto mesh = entry->mesh;
    const bool create = !mesh || !cocos_->is_valid(mesh);
    if (create) {
        // TrackLayer::visit traverses named fields. GameScene visits managed children in the same camera pass.
        const auto root = cocos_->wrap_borrowed_node(active_scene_, active_scene_);
        mesh = cocos_->create_draw_node(mod, root, 0);
        if (!mesh) return false;
    }
    if (!cocos_->place_draw_node_in_world(mesh, camera, entry->world_matrix()) ||
        !cocos_->draw_replace_triangles(mesh, batch)) {
        lock.unlock();
        if (create) cocos_->remove_node(mesh);
        return false;
    }
    entry->mesh = mesh;
    cocos_->set_visible(mesh, true);
    return true;
}

void GameplayContext::refresh_track_lane_meshes() {
    std::unique_lock lock(mutex_);
    if (!active_scene_ || gameplay_thread_ != std::this_thread::get_id()) return;
    const bool has_planar = std::any_of(track_lanes_.begin(), track_lanes_.end(),
                                        [](const TrackLane& lane) { return lane.mesh != kInvalidNodeHandle; });
    const bool has_3d = std::any_of(track_meshes_3d_.begin(), track_meshes_3d_.end(),
                                    [](const TrackMesh3D& m) {
                                        return m.draw_node != kInvalidNodeHandle && !m.vertices.empty();
                                    });
    if (!has_planar && !has_3d) return;

    void* camera = resolve_active_camera(
        active_scene_, bindings::GameSceneView(active_scene_, bindings_.get()).game_model().raw());
    if (has_planar && cocos_) {
        for (const auto& lane : track_lanes_) {
            if (!lane.mesh) continue;
            const bool placed = cocos_->place_draw_node_in_world(lane.mesh, camera, lane.world_matrix());
            cocos_->set_visible(lane.mesh, placed);
        }
    }
    if (has_3d && cocos_) {
        lock.unlock();
        const FrameGeometrySnapshot geom = frame_geometry_snapshot();
        lock.lock();
        if (!active_scene_ || gameplay_thread_ != std::this_thread::get_id() || !cocos_) return;
        const bool has_vp = geom.camera_valid;
        const Vec2f win = has_vp ? Vec2f{geom.design_width, geom.design_height} : Vec2f{};
        for (auto& mesh : track_meshes_3d_) {
            if (!mesh.draw_node || mesh.vertices.empty()) continue;
            if (has_vp) {
                render_track_mesh_3d_locked(mesh, geom.view_proj.data(), win);
            } else {
                cocos_->set_visible(mesh.draw_node, false);
            }
        }
    }
}

std::optional<std::array<ArkVec3, 4>> GameplayContext::track_lane_quad(uint64_t lane) const {
    if (!is_gameplay_thread()) return std::nullopt;
    const ArkNodeHandle track = track_layer_handle();
    std::lock_guard lock(mutex_);
    if (!track || track != lanes_track_) return std::nullopt;
    const auto found = std::find_if(track_lanes_.begin(), track_lanes_.end(),
                                    [&](const TrackLane& entry) { return entry.handle == lane; });
    if (found == track_lanes_.end()) return std::nullopt;
    return found->corners;
}

std::optional<ArkTrackLaneHit> GameplayContext::pick_track_lane(float x, float y) const {
    const auto ray = unproject_screen_ray(x, y);
    if (!ray) return std::nullopt;
    const ArkNodeHandle track = track_layer_handle();

    std::optional<ArkTrackLaneHit> best;
    double best_distance = std::numeric_limits<float>::max();
    std::lock_guard lock(mutex_);
    if (!track || track != lanes_track_) return std::nullopt;
    for (const auto& lane : track_lanes_) {
        const double dx = static_cast<double>(ray->origin.x) - lane.spec.origin.x;
        const double dy = static_cast<double>(ray->origin.y) - lane.spec.origin.y;
        const double dz = static_cast<double>(ray->origin.z) - lane.spec.origin.z;
        const double denominator = -lane.sine * ray->direction.x + lane.cosine * ray->direction.y;
        if (std::abs(denominator) < 1e-6) continue;
        const double distance = (lane.sine * dx - lane.cosine * dy) / denominator;
        if (distance < 0.0 || distance >= best_distance) continue;
        const double lane_x = lane.cosine * (dx + distance * ray->direction.x) +
                              lane.sine * (dy + distance * ray->direction.y);
        const double lane_z = dz + distance * ray->direction.z;
        if (std::abs(lane_x) > 0.5 * lane.spec.width ||
            lane_z < lane.spec.min_z || lane_z > lane.spec.max_z) continue;
        best_distance = distance;
        best = ArkTrackLaneHit{
            lane.handle,
            {static_cast<float>(lane.spec.origin.x + lane_x * lane.cosine),
             static_cast<float>(lane.spec.origin.y + lane_x * lane.sine),
             static_cast<float>(lane.spec.origin.z + lane_z)},
            static_cast<float>(lane_x), static_cast<float>(lane_z), static_cast<float>(distance),
        };
    }
    return best;
}

void GameplayContext::record_track_touch(ArkTrackTouchPhase phase, int64_t id, float x, float y) {
    if (!std::isfinite(x) || !std::isfinite(y) || !is_gameplay_thread()) return;
    ArkNodeHandle track;
    uint64_t expected_scene_gen = 0;
    {
        std::lock_guard lock(mutex_);
        if (track_lanes_.empty()) return;
        track = lanes_track_;
        expected_scene_gen = run_.scene_generation != 0 ? run_.scene_generation : run_.game_generation;
    }
    if (track != track_layer_handle()) return;
    const FrameGeometrySnapshot geom = frame_geometry_snapshot();
    if (expected_scene_gen != 0 && geom.scene_generation != 0 && geom.scene_generation != expected_scene_gen) {
        // Stale scene generation: refuse interactive track-touch projection while keeping display alive.
        return;
    }
    const auto hit = pick_track_lane(x, y);
    std::lock_guard lock(mutex_);
    if (track_lanes_.empty() || track != lanes_track_) return;

    const size_t index = (track_touch_begin_ + track_touch_count_) % track_touches_.size();
    track_touches_[index] = {next_track_touch_++, id, phase, x, y, hit.value_or(ArkTrackLaneHit{})};
    if (track_touch_count_ == track_touches_.size()) {
        track_touch_begin_ = (track_touch_begin_ + 1) % track_touches_.size();
    } else {
        ++track_touch_count_;
    }
}

size_t GameplayContext::read_track_touches(uint64_t after, ArkTrackTouch* out, size_t capacity) const {
    if (!out || !capacity || !is_gameplay_thread()) return 0;
    const ArkNodeHandle track = track_layer_handle();
    std::lock_guard lock(mutex_);
    if (!track || track != lanes_track_) return 0;

    size_t written = 0;
    for (size_t i = 0; i < track_touch_count_ && written < capacity; ++i) {
        const auto& event = track_touches_[(track_touch_begin_ + i) % track_touches_.size()];
        if (event.sequence > after) out[written++] = event;
    }
    return written;
}

} // namespace ark::runtime
