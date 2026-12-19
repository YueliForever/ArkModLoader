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
#include "sandbox_service/isolation_port.hpp"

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

std::optional<ProjectedPoint> GameplayContext::project_world_to_screen(float wx, float wy, float wz) const {
    void* scene = active_scene();
    if (!scene) return std::nullopt;
    void* game = bindings::GameSceneView(scene, bindings_.get()).game_model().raw();
    void* camera = resolve_active_camera(scene, game);
    float vp[16]{};
    if (!read_view_projection_matrix(camera, vp)) return std::nullopt;
    const Vec2f win = cocos_ ? cocos_->get_win_size() : Vec2f{1280.0f, 720.0f};
    return project_with_matrix(vp, win, wx, wy, wz);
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
    if (!is_gameplay_thread() || !std::isfinite(x) || !std::isfinite(y)) return std::nullopt;
    void* scene = active_scene();
    void* game = bindings::GameSceneView(scene, bindings_.get()).game_model().raw();
    void* camera = resolve_active_camera(scene, game);
    float vp[16]{};
    if (!read_view_projection_matrix(camera, vp)) return std::nullopt;
    const Vec2f viewport = cocos_ ? cocos_->get_win_size() : Vec2f{1280.0f, 720.0f};
    if (!std::isfinite(viewport.x) || viewport.x <= 0.0f ||
        !std::isfinite(viewport.y) || viewport.y <= 0.0f) return std::nullopt;

    const double ndc_x = 2.0 * x / viewport.x - 1.0;
    const double ndc_y = 2.0 * y / viewport.y - 1.0;
    const std::array<double, 4> near_clip{ndc_x, ndc_y, -1.0, 1.0};
    const std::array<double, 4> far_clip{ndc_x, ndc_y, 1.0, 1.0};
    // Solve VP * world = clip for both endpoints using the same row operations.
    std::array<std::array<double, 6>, 4> equations{};
    for (size_t row = 0; row < equations.size(); ++row) {
        for (size_t col = 0; col < equations.size(); ++col) {
            const float value = vp[col * 4 + row];
            if (!std::isfinite(value)) return std::nullopt;
            equations[row][col] = value;
        }
        equations[row][4] = near_clip[row];
        equations[row][5] = far_clip[row];
    }
    for (size_t col = 0; col < equations.size(); ++col) {
        size_t pivot = col;
        for (size_t row = col + 1; row < equations.size(); ++row) {
            if (std::abs(equations[row][col]) > std::abs(equations[pivot][col])) pivot = row;
        }
        const double divisor = equations[pivot][col];
        if (std::abs(divisor) < 1e-12) return std::nullopt;
        std::swap(equations[col], equations[pivot]);
        for (double& value : equations[col]) value /= divisor;
        for (size_t row = 0; row < equations.size(); ++row) {
            if (row == col) continue;
            const double factor = equations[row][col];
            for (size_t idx = col; idx < equations[row].size(); ++idx) {
                equations[row][idx] -= factor * equations[col][idx];
            }
        }
    }

    const double near_w = equations[3][4];
    const double far_w = equations[3][5];
    if (std::abs(near_w) < 1e-12) return std::nullopt;
    std::array<double, 3> origin{};
    std::array<double, 3> direction{};
    for (size_t axis = 0; axis < origin.size(); ++axis) {
        origin[axis] = equations[axis][4] / near_w;
        if (!std::isfinite(origin[axis]) || std::abs(origin[axis]) > std::numeric_limits<float>::max()) {
            return std::nullopt;
        }
        direction[axis] = std::abs(far_w) < 1e-12
                              ? equations[axis][5] * std::copysign(1.0, near_w)
                              : equations[axis][5] / far_w - origin[axis];
    }
    const double length = std::hypot(direction[0], direction[1], direction[2]);
    if (!std::isfinite(length) || length < 1e-12) return std::nullopt;
    return WorldRay{
        {static_cast<float>(origin[0]), static_cast<float>(origin[1]), static_cast<float>(origin[2])},
        {static_cast<float>(direction[0] / length), static_cast<float>(direction[1] / length),
         static_cast<float>(direction[2] / length)}
    };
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
    std::lock_guard lock(mutex_);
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
        float vp[16]{};
        const bool has_vp = read_view_projection_matrix(camera, vp);
        const Vec2f win = has_vp ? cocos_->get_win_size() : Vec2f{};
        for (auto& mesh : track_meshes_3d_) {
            if (!mesh.draw_node || mesh.vertices.empty()) continue;
            if (has_vp) {
                render_track_mesh_3d_locked(mesh, vp, win);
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
    {
        std::lock_guard lock(mutex_);
        if (track_lanes_.empty()) return;
        track = lanes_track_;
    }
    if (track != track_layer_handle()) return;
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
