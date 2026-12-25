/**
 * Standalone First-Party Live-Art Extension — Native-to-Lua Bridge (`ark.live_art.*`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include "live_art_engine.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ark_live_art_ext {

static LiveArtSpec parse_live_art_spec(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle tbl);
static std::vector<std::string> collect_live_art_backends(
    const ark::sdk::ExtensionCallGate<StandaloneLiveArtExtension>::Lease& ext);

#include "generated/idl_live_art_lua_bridge.generated.hpp"

static LiveArtSpec parse_live_art_spec(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle tbl) {
    LiveArtSpec spec{};
    const std::string backend_str = idl_bridge::field_string(lua, call, tbl, "backend");
    if (backend_str.empty() || backend_str == "layered" || backend_str == "rig") {
        spec.backend = LiveArtBackendKind::LayeredRig;
    } else if (backend_str == "frames" || backend_str == "flipbook" || backend_str == "sequence") {
        spec.backend = LiveArtBackendKind::FrameSequence;
    } else if (backend_str == "sprite3d" || backend_str == "3d") {
        spec.backend = LiveArtBackendKind::Sprite3D;
    } else if (backend_str == "alpha_video" || backend_str == "video") {
        spec.backend = LiveArtBackendKind::AlphaVideo;
    } else if (backend_str == "spine" || backend_str == "spine42") {
        spec.backend = LiveArtBackendKind::Spine;
    } else {
        spec.backend = LiveArtBackendKind::ExternalPlugin;
        spec.external_backend_name = backend_str;
    }

    spec.model_path = idl_bridge::field_string(lua, call, tbl, "model_path");
    if (spec.model_path.empty()) spec.model_path = idl_bridge::field_string(lua, call, tbl, "file");
    spec.config_json = idl_bridge::field_string(lua, call, tbl, "config_json");
    spec.alpha_video_top_bottom = idl_bridge::field_bool(lua, call, tbl, "alpha_video_top_bottom", spec.alpha_video_top_bottom);
    spec.x = idl_bridge::field_float(lua, call, tbl, "x", spec.x);
    spec.y = idl_bridge::field_float(lua, call, tbl, "y", spec.y);
    spec.scale_x = idl_bridge::field_float(lua, call, tbl, "scale_x", spec.scale_x);
    spec.scale_y = idl_bridge::field_float(lua, call, tbl, "scale_y", spec.scale_y);
    {
        ArkValue scv{};
        if (lua->lua_table_get_field(call, tbl, "scale", &scv)) {
            if (scv.type == ARK_VAL_NUMBER) {
                spec.scale_x = spec.scale_y = static_cast<float>(scv.num_val);
            } else if (scv.type == ARK_VAL_INT) {
                spec.scale_x = spec.scale_y = static_cast<float>(scv.int_val);
            }
        }
    }
    spec.rotation = idl_bridge::field_float(lua, call, tbl, "rotation", spec.rotation);
    spec.z_order = idl_bridge::field_int(lua, call, tbl, "z_order", spec.z_order);
    spec.parallax_x = idl_bridge::field_float(lua, call, tbl, "parallax_x", spec.parallax_x);
    spec.parallax_y = idl_bridge::field_float(lua, call, tbl, "parallax_y", spec.parallax_y);
    spec.speed = idl_bridge::field_float(lua, call, tbl, "speed", spec.speed);
    spec.paused = idl_bridge::field_bool(lua, call, tbl, "paused", spec.paused);
    spec.fps = idl_bridge::field_float(lua, call, tbl, "fps", spec.fps);
    spec.loop = idl_bridge::field_bool(lua, call, tbl, "loop", spec.loop);
    spec.ping_pong = idl_bridge::field_bool(lua, call, tbl, "ping_pong", spec.ping_pong);
    spec.spin_y_deg_per_sec = idl_bridge::field_float(lua, call, tbl, "spin_y_deg_per_sec", spec.spin_y_deg_per_sec);
    spec.gyro_rot_x_deg = idl_bridge::field_float(lua, call, tbl, "gyro_rot_x_deg", spec.gyro_rot_x_deg);
    spec.gyro_rot_y_deg = idl_bridge::field_float(lua, call, tbl, "gyro_rot_y_deg", spec.gyro_rot_y_deg);
    spec.spine_atlas_path = idl_bridge::field_string(lua, call, tbl, "atlas_path");
    if (spec.spine_atlas_path.empty()) spec.spine_atlas_path = idl_bridge::field_string(lua, call, tbl, "atlas");
    spec.spine_scale = idl_bridge::field_float(lua, call, tbl, "spine_scale", spec.spine_scale);
    spec.spine_two_color_tint = idl_bridge::field_bool(lua, call, tbl, "two_color_tint", spec.spine_two_color_tint);
    spec.spine_loop_initial = idl_bridge::field_bool(lua, call, tbl, "loop_initial", spec.spine_loop_initial);
    if (std::string init_anim = idl_bridge::field_string(lua, call, tbl, "initial_animation"); !init_anim.empty()) {
        spec.spine_initial_animation = init_anim;
    }
    if (std::string idle_anim = idl_bridge::field_string(lua, call, tbl, "idle_animation"); !idle_anim.empty()) {
        spec.spine_idle_animation = idle_anim;
    }
    spec.spine_skin = idl_bridge::field_string(lua, call, tbl, "skin");

    ArkValue parts_v{};
    if (lua->lua_table_get_field(call, tbl, "parts", &parts_v) && parts_v.type == ARK_VAL_TABLE) {
        const size_t n = lua->lua_table_length(call, parts_v.table_handle);
        for (size_t i = 1; i <= n; ++i) {
            ArkValue pv{};
            if (lua->lua_table_get_index(call, parts_v.table_handle, static_cast<int64_t>(i), &pv) &&
                pv.type == ARK_VAL_TABLE) {
                spec.parts.push_back(decode_live_art_part(lua, call, pv.table_handle));
            }
        }
    }

    ArkValue exprs_v{};
    if (lua->lua_table_get_field(call, tbl, "expressions", &exprs_v) && exprs_v.type == ARK_VAL_TABLE &&
        lua->lua_table_foreach) {
        struct ExprCtx { const ArkHostLuaBridgeAPI* lua; LiveArtSpec* spec; } ectx{lua, &spec};
        (void)lua->lua_table_foreach(
            call, exprs_v.table_handle,
            [](ArkLuaCallContext* c, const ArkValue* k, const ArkValue* v, void* ud) -> bool {
                if (!k || !v || k->type != ARK_VAL_STRING || !k->str_val.data || v->type != ARK_VAL_TABLE) return true;
                auto* ctx = static_cast<ExprCtx*>(ud);
                std::vector<LiveArtExpressionOverride> ovs;
                const size_t n = ctx->lua->lua_table_length(c, v->table_handle);
                for (size_t i = 1; i <= n; ++i) {
                    ArkValue ovv{};
                    if (!ctx->lua->lua_table_get_index(c, v->table_handle, static_cast<int64_t>(i), &ovv) ||
                        ovv.type != ARK_VAL_TABLE) continue;
                    const ArkLuaTableHandle ot = ovv.table_handle;
                    LiveArtExpressionOverride ov{};
                    ov.part_id = idl_bridge::field_string(ctx->lua, c, ot, "part_id");
                    ov.texture = idl_bridge::field_string(ctx->lua, c, ot, "texture");
                    ArkValue vis_v{};
                    if (ctx->lua->lua_table_get_field(c, ot, "visible", &vis_v) && vis_v.type == ARK_VAL_BOOL) {
                        ov.visible = vis_v.bool_val;
                    }
                    ArkValue op_v{};
                    if (ctx->lua->lua_table_get_field(c, ot, "opacity", &op_v)) {
                        if (op_v.type == ARK_VAL_INT) ov.opacity = static_cast<uint8_t>(std::clamp<int64_t>(op_v.int_val, 0, 255));
                        else if (op_v.type == ARK_VAL_NUMBER && std::isfinite(op_v.num_val)) ov.opacity = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(op_v.num_val), 0, 255));
                    }
                    ovs.push_back(std::move(ov));
                }
                ctx->spec->expressions[std::string(k->str_val.data, k->str_val.length)] = std::move(ovs);
                return true;
            },
            &ectx);
    }

    spec.frames = idl_bridge::field_string_array(lua, call, tbl, "frames", false);
    return spec;
}

static std::vector<std::string> collect_live_art_backends(
    const ark::sdk::ExtensionCallGate<StandaloneLiveArtExtension>::Lease& ext) {
    std::vector<std::string> out{"layered", "frames", "sprite3d", "alpha_video", "spine"};
    for (auto& name : ext->list_external_backends()) out.push_back(std::move(name));
    return out;
}

bool register_live_art_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    return idl_register_live_art(ctx, lua);
}

void unregister_live_art_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    idl_unregister_live_art(ctx, lua);
}

} // namespace ark_live_art_ext
