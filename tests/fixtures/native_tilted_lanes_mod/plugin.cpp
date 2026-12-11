#include "ark_sdk.hpp"
#include "ark_geometry_api.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace {

constexpr ArkModMetadata kMetadata{
    "example.native_tilted_lanes", "Native Tilted Lanes", "1.0.0", ARK_CAP_NONE, 0,
};

constexpr ArkTrackLaneSpec kLeft{{-1050.0f, 0.0f, 0.0f}, 400.0f, -25.0f, -500.0f, 500.0f};
constexpr ArkTrackLaneSpec kRight{{1050.0f, 0.0f, 0.0f}, 400.0f, 25.0f, -500.0f, 500.0f};
constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

struct TiltedNoteRole {
    const char* lane_id;
    const ArkTrackLaneSpec* spec;
    bool is_hold;
};

constexpr TiltedNoteRole kLeftTapRole{"left", &kLeft, false};
constexpr TiltedNoteRole kRightTapRole{"right", &kRight, false};
constexpr TiltedNoteRole kLeftHoldRole{"left", &kLeft, true};
constexpr TiltedNoteRole kRightHoldRole{"right", &kRight, true};

ark::sdk::HostClient sdk;
ark::sdk::ScopedFrameTickSub frame_subscription;
const ArkGeometryAPI* geom = nullptr;
uint64_t current_track = 0;
uint64_t left_lane = 0;
uint64_t right_lane = 0;
uint64_t rails_mesh_3d = 0;
uint64_t touch_cursor = 0;
bool custom_notes_registered = false;

template <typename Table, typename MemberPtr>
bool has_api_member(const Table* api, size_t member_offset, MemberPtr ptr) {
    return api && api->struct_size >= member_offset + sizeof(ptr) && ptr != nullptr;
}

void remove_lanes_and_meshes() {
    if (geom) {
        if (left_lane) geom->unregister_track_lane(kMetadata.id, left_lane);
        if (right_lane) geom->unregister_track_lane(kMetadata.id, right_lane);
        if (rails_mesh_3d &&
            has_api_member(geom, offsetof(ArkGeometryAPI, unregister_track_mesh_3d), geom->unregister_track_mesh_3d)) {
            geom->unregister_track_mesh_3d(kMetadata.id, rails_mesh_3d);
        }
    }
    left_lane = 0;
    right_lane = 0;
    rails_mesh_3d = 0;
}

bool pick_lane_center(uint64_t lane, const ArkTrackLaneSpec& spec) {
    ArkVec3 corners[4]{};
    ArkProjectedPoint point{};
    ArkTrackLaneHit hit{};
    return geom->get_track_lane_quad(lane, corners) &&
           geom->project_world_to_screen(&spec.origin, &point) && point.visible &&
           geom->pick_track_lane(point.x, point.y, &hit) && hit.lane == lane;
}

bool draw_lane(uint64_t lane, const ArkTrackLaneSpec& spec, uint8_t r, uint8_t g, uint8_t b) {
    const float x = spec.width * 0.5f;
    const ArkTrackMeshVertex near_left{-x, spec.min_z, r, g, b, 192};
    const ArkTrackMeshVertex near_right{x, spec.min_z, r, g, b, 192};
    const ArkTrackMeshVertex far_left{-x, spec.max_z, r, g, b, 64};
    const ArkTrackMeshVertex far_right{x, spec.max_z, r, g, b, 64};
    const ArkTrackMeshVertex triangles[]{near_left, near_right, far_left, near_right, far_right, far_left};
    return geom->set_track_lane_mesh(kMetadata.id, lane, triangles, 6);
}

ArkTrackMesh3DVertex make_lane_point_3d(const ArkTrackLaneSpec& spec,
                                        float lane_x,
                                        float normal_h,
                                        float lane_z,
                                        uint8_t r,
                                        uint8_t g,
                                        uint8_t b,
                                        uint8_t a) {
    const float rad = spec.tilt_deg * kDegToRad;
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float wx = spec.origin.x + lane_x * c - normal_h * s;
    const float wy = spec.origin.y + lane_x * s + normal_h * c;
    const float wz = spec.origin.z + lane_z;
    return {wx, wy, wz, r, g, b, a};
}

void append_quad_3d(ArkTrackMesh3DVertex* out,
                    size_t& count,
                    const ArkTrackMesh3DVertex& a,
                    const ArkTrackMesh3DVertex& b,
                    const ArkTrackMesh3DVertex& c,
                    const ArkTrackMesh3DVertex& d) {
    out[count++] = a; out[count++] = b; out[count++] = c;
    out[count++] = a; out[count++] = c; out[count++] = d;
}

bool draw_nonplanar_3d_rails(uint64_t track) {
    if (!has_api_member(geom, offsetof(ArkGeometryAPI, register_track_mesh_3d), geom->register_track_mesh_3d) ||
        !has_api_member(geom, offsetof(ArkGeometryAPI, set_track_mesh_3d), geom->set_track_mesh_3d)) {
        return false;
    }
    rails_mesh_3d = geom->register_track_mesh_3d(track, kMetadata.id, "beveled_rails_3d");
    if (!rails_mesh_3d) return false;

    /* 2 lanes * (outer beveled wall: 2 faces + judgement bar: 2 sloped faces) = 8 quads = 48 vertices */
    ArkTrackMesh3DVertex verts[48]{};
    size_t n = 0;

    auto add_lane_rails = [&](const ArkTrackLaneSpec& spec, bool outer_is_left,
                              uint8_t r, uint8_t g, uint8_t b) {
        const float half_w = spec.width * 0.5f;
        const float outer_x = outer_is_left ? -half_w : half_w;
        const float inner_bevel_x = outer_is_left ? (-half_w + 26.0f) : (half_w - 26.0f);
        const float outer_ridge_x = outer_is_left ? (-half_w - 18.0f) : (half_w + 18.0f);
        const float rail_h = 40.0f;

        /* Inner sloped bevel face rising along the lane normal */
        const auto in_near = make_lane_point_3d(spec, inner_bevel_x, 0.0f, spec.min_z, r, g, b, 210);
        const auto in_far  = make_lane_point_3d(spec, inner_bevel_x, 0.0f, spec.max_z, r, g, b, 90);
        const auto top_near = make_lane_point_3d(spec, outer_x, rail_h, spec.min_z, 255, 255, 255, 235);
        const auto top_far  = make_lane_point_3d(spec, outer_x, rail_h, spec.max_z, r, g, b, 120);
        append_quad_3d(verts, n, in_near, top_near, top_far, in_far);

        /* Outer wall descending from the raised ridge */
        const auto out_near = make_lane_point_3d(spec, outer_ridge_x, -12.0f, spec.min_z, r / 2, g / 2, b / 2, 200);
        const auto out_far  = make_lane_point_3d(spec, outer_ridge_x, -12.0f, spec.max_z, r / 2, g / 2, b / 2, 80);
        append_quad_3d(verts, n, top_near, out_near, out_far, top_far);

        /* Raised 3D triangular-ridge judgement line bar at z = 0 */
        const auto jl_front_l = make_lane_point_3d(spec, -half_w, 2.0f, -18.0f, r, g, b, 220);
        const auto jl_front_r = make_lane_point_3d(spec,  half_w, 2.0f, -18.0f, r, g, b, 220);
        const auto jl_ridge_l = make_lane_point_3d(spec, -half_w, 16.0f, 0.0f, 255, 255, 255, 255);
        const auto jl_ridge_r = make_lane_point_3d(spec,  half_w, 16.0f, 0.0f, 255, 255, 255, 255);
        const auto jl_back_l  = make_lane_point_3d(spec, -half_w, 2.0f, 18.0f, r, g, b, 220);
        const auto jl_back_r  = make_lane_point_3d(spec,  half_w, 2.0f, 18.0f, r, g, b, 220);
        append_quad_3d(verts, n, jl_front_l, jl_front_r, jl_ridge_r, jl_ridge_l);
        append_quad_3d(verts, n, jl_ridge_l, jl_ridge_r, jl_back_r, jl_back_l);
    };

    add_lane_rails(kLeft, true, 75, 205, 255);
    add_lane_rails(kRight, false, 255, 115, 185);
    return geom->set_track_mesh_3d(kMetadata.id, rails_mesh_3d, verts, n);
}

bool parse_tilted_note(const ArkCustomAffParseInput* in, ArkCustomAffParseOutput* out, void* ud) {
    if (!in || !out || !ud) return false;
    const auto* role = static_cast<const TiltedNoteRole*>(ud);
    if (in->arg_count < (role->is_hold ? 2u : 1u)) return false;

    char* end0 = nullptr;
    const long t0 = std::strtol(in->args[0], &end0, 10);
    if (!end0 || *end0 != '\0' || t0 < 0) return false;
    out->time_ms = static_cast<int32_t>(t0);
    out->end_ms = out->time_ms;

    if (role->is_hold) {
        char* end1 = nullptr;
        const long t1 = std::strtol(in->args[1], &end1, 10);
        if (!end1 || *end1 != '\0' || t1 <= t0) return false;
        out->end_ms = static_cast<int32_t>(t1);
    }

    out->carrier_lane = -1; /* Let the compiler pick a free stock carrier lane */
    out->hitbox.valid = 0;  /* Bound directly to the tilted TrackLane for ray-hit judgement */
    std::strncpy(out->track_lane_id, role->lane_id, sizeof(out->track_lane_id) - 1);
    out->track_lane_id[sizeof(out->track_lane_id) - 1] = '\0';
    return true;
}

void render_tilted_note(ArkNoteRenderContext* ctx, void* ud) {
    if (!ctx || !ud) return;
    const auto* role = static_cast<const TiltedNoteRole*>(ud);
    ctx->pos_x = role->spec->origin.x;
    ctx->pos_y = role->spec->origin.y;
    ctx->rot_z = role->spec->tilt_deg;
}

bool judge_tilted_note(const ArkNoteJudgeContext* ctx, ArkNoteJudgeDecision* out, void*) {
    if (!ctx || !out) return false;
    const int32_t abs_d = ctx->delta_ms < 0 ? -ctx->delta_ms : ctx->delta_ms;
    if (abs_d > 120) return false;
    if (abs_d <= 25) {
        out->judge_type = 0; /* MAX_PURE */
        out->early_late = 0;
    } else if (abs_d <= 50) {
        out->judge_type = 1; /* PURE */
        out->early_late = ctx->delta_ms < 0 ? 1 : 2;
    } else if (abs_d <= 100) {
        out->judge_type = 2; /* FAR */
        out->early_late = ctx->delta_ms < 0 ? 1 : 2;
    } else {
        out->judge_type = 3; /* LOST */
        out->early_late = ctx->delta_ms < 0 ? 1 : 2;
    }
    out->consume_touch = 1;
    return true;
}

void register_tilted_note_types() {
    if (!has_api_member(geom, offsetof(ArkGeometryAPI, register_custom_note_type), geom->register_custom_note_type)) {
        return;
    }
    const ArkCustomNoteTypeDesc defs[]{
        {"tilted_left_tap",  "ltap",  ARK_NOTE_CARRIER_TAP,  120, 120, parse_tilted_note, render_tilted_note,
         judge_tilted_note, const_cast<TiltedNoteRole*>(&kLeftTapRole)},
        {"tilted_right_tap", "rtap",  ARK_NOTE_CARRIER_TAP,  120, 120, parse_tilted_note, render_tilted_note,
         judge_tilted_note, const_cast<TiltedNoteRole*>(&kRightTapRole)},
        {"tilted_left_hold", "lhold", ARK_NOTE_CARRIER_HOLD, 120, 120, parse_tilted_note, render_tilted_note,
         nullptr, const_cast<TiltedNoteRole*>(&kLeftHoldRole)},
        {"tilted_right_hold","rhold", ARK_NOTE_CARRIER_HOLD, 120, 120, parse_tilted_note, render_tilted_note,
         nullptr, const_cast<TiltedNoteRole*>(&kRightHoldRole)},
    };
    bool ok = true;
    for (const auto& d : defs) {
        ok = geom->register_custom_note_type(kMetadata.id, &d) && ok;
    }
    custom_notes_registered = ok;
    if (ok) {
        sdk.log(ARK_LOG_INFO, kMetadata.id,
                "Registered tilted-lane AFF note types (ltap/rtap/lhold/rhold) via ModBus ark:geometry");
    }
}

void on_frame(float, void*) {
    if (!geom) return;
    const uint64_t track = geom->get_gameplay_track_node();
    if (track == current_track) {
        if (!track || !has_api_member(geom, offsetof(ArkGeometryAPI, read_track_touches), geom->read_track_touches)) {
            return;
        }
        ArkTrackTouch touches[16]{};
        const size_t count = geom->read_track_touches(touch_cursor, touches, 16);
        for (size_t i = 0; i < count; ++i) {
            const auto& touch = touches[i];
            touch_cursor = touch.sequence;
            if (touch.phase != ARK_TRACK_TOUCH_BEGIN || !touch.hit.lane) continue;
            if (touch.hit.lane == left_lane) sdk.log(ARK_LOG_INFO, kMetadata.id, "Left lane touched");
            if (touch.hit.lane == right_lane) sdk.log(ARK_LOG_INFO, kMetadata.id, "Right lane touched");
        }
        return;
    }
    remove_lanes_and_meshes();
    current_track = track;
    if (!track) return;

    left_lane = geom->register_track_lane(track, kMetadata.id, "left", &kLeft);
    right_lane = geom->register_track_lane(track, kMetadata.id, "right", &kRight);
    if (!left_lane || !right_lane) {
        remove_lanes_and_meshes();
        sdk.log(ARK_LOG_WARN, kMetadata.id, "The current track rejected the reference lanes");
        return;
    }
    if (has_api_member(geom, offsetof(ArkGeometryAPI, set_track_lane_mesh), geom->set_track_lane_mesh)) {
        const bool left_drawn = draw_lane(left_lane, kLeft, 55, 174, 234);
        const bool right_drawn = draw_lane(right_lane, kRight, 237, 99, 164);
        if (!left_drawn || !right_drawn) {
            sdk.log(ARK_LOG_WARN, kMetadata.id, "The current camera rejected a reference lane mesh");
        }
    }
    (void)draw_nonplanar_3d_rails(track);
    if (pick_lane_center(left_lane, kLeft) && pick_lane_center(right_lane, kRight)) {
        sdk.log(ARK_LOG_INFO, kMetadata.id, "Registered both tilted lanes, 3D rails, and picked their centers");
    } else {
        sdk.log(ARK_LOG_INFO, kMetadata.id, "Registered both tilted lanes");
    }
}

} // namespace

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version() {
    return ARK_API_MAKE_VERSION(2u, 0u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* api,
                                        const ArkModMetadata** metadata) {
    if (!ctx || !api || !metadata || !sdk.bind(ctx, api) || !sdk.lifecycle() || !api->log) {
        return false;
    }

    const auto* g = sdk.import_api<ArkGeometryAPI>(ARK_GEOMETRY_API_MOD_ID, ARK_GEOMETRY_API_NAME,
                                                   ARK_GEOMETRY_API_VERSION);
    if (!g || !g->get_gameplay_track_node || !g->register_track_lane || !g->unregister_track_lane ||
        !g->project_world_to_screen || !g->pick_track_lane || !g->get_track_lane_quad) {
        sdk.reset();
        return false;
    }

    geom = g;
    register_tilted_note_types();
    frame_subscription = sdk.on_frame_tick(on_frame, nullptr);
    if (!frame_subscription) {
        if (custom_notes_registered &&
            has_api_member(geom, offsetof(ArkGeometryAPI, unregister_mod_note_types), geom->unregister_mod_note_types)) {
            geom->unregister_mod_note_types(kMetadata.id);
        }
        custom_notes_registered = false;
        geom = nullptr;
        sdk.reset();
        return false;
    }
    *metadata = &kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown() {
    if (!sdk.bound()) return;
    frame_subscription.reset();
    remove_lanes_and_meshes();
    if (custom_notes_registered && geom &&
        has_api_member(geom, offsetof(ArkGeometryAPI, unregister_mod_note_types), geom->unregister_mod_note_types)) {
        geom->unregister_mod_note_types(kMetadata.id);
    }
    custom_notes_registered = false;
    current_track = 0;
    touch_cursor = 0;
    geom = nullptr;
    sdk.reset();
}
