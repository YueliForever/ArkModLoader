#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "note_pipeline/note_pipeline_service.hpp"
#include "host/registry_port.hpp"

#include <limits>
#include <string>

#include "generated/note_pipeline_lua_deps.generated.hpp"

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::raw_get_field;
using lua_bind::retain_lua_ref;
using lua_bind::invoke_lua_callback_ret;

#include "generated/idl_note_pipeline_lua_bind.generated.hpp"

namespace {

std::optional<NoteHitbox> read_note_hitbox(lua_State* L, int index) {
    const int table = lua_absindex(L, index);
    if (!lua_istable(L, table)) return std::nullopt;
    raw_get_field(L, table, "plane");
    const char* plane = lua_tostring(L, -1);
    const std::string_view name = plane ? std::string_view(plane) : std::string_view{};
    const bool ground = name == "xz";
    const bool sky = name == "xy";
    lua_pop(L, 1);
    if (!ground && !sky) return std::nullopt;

    auto field = [&](const char* key) {
        raw_get_field(L, table, key);
        const float value = lua_isnumber(L, -1) ? static_cast<float>(lua_tonumber(L, -1))
                                                : std::numeric_limits<float>::quiet_NaN();
        lua_pop(L, 1);
        return value;
    };
    NoteHitbox box{ground ? NoteHitboxPlane::GroundXZ : NoteHitboxPlane::SkyXY,
                   field("min_x"), field("max_x"), field("min_v"), field("max_v"), field("depth")};
    return box.valid() ? std::optional{box} : std::nullopt;
}

AffKeywordHandler capture_aff_handler(LuaScriptHost* host, lua_State* L, int function_index) {
    auto ref = retain_lua_ref(L, host, function_index);
    return [host, ref](const AffParsedEvent& ev, CustomNoteMetadata& out_meta) {
        bool accepted = false;
        invoke_lua_callback_ret(
            host, ref, {}, "AFF handler error", 1, 1,
            [&ev](lua_State* vm) { encode_aff_parsed_event(vm, ev); },
            [&accepted, &out_meta](lua_State* vm) {
                if (lua_istable(vm, -1)) {
                    accepted = true;
                    raw_get_field(vm, -1, "type");
                    if (const char* s = lua_tostring(vm, -1)) out_meta.custom_type = s;
                    lua_pop(vm, 1);
                    const auto read_timing = [&](const char* field, int32_t& out) {
                        raw_get_field(vm, -1, field);
                        if (!lua_isnil(vm, -1)) {
                            int integer = 0;
                            const lua_Integer time = lua_tointegerx(vm, -1, &integer);
                            if (integer && time >= INT32_MIN && time <= INT32_MAX) out = static_cast<int32_t>(time);
                            else accepted = false;
                        }
                        lua_pop(vm, 1);
                    };
                    read_timing("time_ms", out_meta.timing_ms);
                    out_meta.end_timing_ms = out_meta.timing_ms;
                    read_timing("end_ms", out_meta.end_timing_ms);
                    raw_get_field(vm, -1, "lane");
                    int integer_lane = 0;
                    const lua_Integer lane = lua_tointegerx(vm, -1, &integer_lane);
                    if (integer_lane && lane >= 0 && lane <= 5) out_meta.carrier_lane = static_cast<int32_t>(lane);
                    lua_pop(vm, 1);
                    auto read_opt_f = [&](const char* key, auto& dst) {
                        raw_get_field(vm, -1, key);
                        if (lua_isnumber(vm, -1)) dst = static_cast<float>(lua_tonumber(vm, -1));
                        lua_pop(vm, 1);
                    };
                    read_opt_f("x", out_meta.x_start);
                    out_meta.x_end = out_meta.x_start;
                    read_opt_f("x_end", out_meta.x_end);
                    read_opt_f("y", out_meta.y_coord);
                    read_opt_f("y_end", out_meta.y_end);
                    raw_get_field(vm, -1, "hitbox");
                    if (!lua_isnil(vm, -1)) {
                        out_meta.hitbox = read_note_hitbox(vm, -1);
                        accepted = accepted && out_meta.hitbox.has_value();
                    }
                    lua_pop(vm, 1);
                    raw_get_field(vm, -1, "track_lane");
                    if (lua_isstring(vm, -1)) {
                        size_t len = 0;
                        const char* s = lua_tolstring(vm, -1, &len);
                        if (s && len > 0) out_meta.track_lane_id.assign(s, len);
                    }
                    lua_pop(vm, 1);
                    read_opt_f("lane_min_x", out_meta.lane_min_x);
                    read_opt_f("lane_max_x", out_meta.lane_max_x);
                    read_opt_f("lane_min_z", out_meta.lane_min_z);
                    read_opt_f("lane_max_z", out_meta.lane_max_z);
                } else if (lua_isboolean(vm, -1)) {
                    accepted = (lua_toboolean(vm, -1) != 0);
                }
            },
            /*notify_error_cb=*/false);
        return accepted;
    };
}

RenderTransformHandler capture_note_renderer(LuaScriptHost* host, lua_State* L, int function_index) {
    auto ref = retain_lua_ref(L, host, function_index);
    return [host, ref](RenderTransformContext& ctx) {
        invoke_lua_callback_ret(
            host, ref, {}, "RenderTransform error", 1, 1,
            [&ctx](lua_State* vm) {
                encode_render_transform_ctx(vm, ctx);
                if (ctx.custom_meta) {
                    lua_pushstring(vm, ctx.custom_meta->custom_type.c_str()); lua_setfield(vm, -2, "custom_type");
                    lua_pushinteger(vm, ctx.custom_meta->timing_ms);          lua_setfield(vm, -2, "note_time_ms");
                    lua_pushinteger(vm, ctx.custom_meta->end_timing_ms);      lua_setfield(vm, -2, "note_end_ms");
                    if (!ctx.custom_meta->track_lane_id.empty()) {
                        lua_pushstring(vm, ctx.custom_meta->track_lane_id.c_str());
                        lua_setfield(vm, -2, "track_lane");
                    }
                    if (ctx.custom_meta->hitbox) {
                        encode_note_hitbox(vm, *ctx.custom_meta->hitbox);
                        lua_setfield(vm, -2, "hitbox");
                    }
                }
            },
            [&ctx](lua_State* vm) {
                if (!lua_istable(vm, -1)) return;
                auto read_f = [&](const char* key, auto& target) {
                    raw_get_field(vm, -1, key);
                    if (lua_isnumber(vm, -1)) target = static_cast<float>(lua_tonumber(vm, -1));
                    lua_pop(vm, 1);
                };
                read_f("pos_x", ctx.pos_x);       read_f("pos_y", ctx.pos_y);       read_f("pos_z", ctx.pos_z);
                read_f("offset_x", ctx.offset_x); read_f("offset_y", ctx.offset_y); read_f("offset_z", ctx.offset_z);
                read_f("rot_x", ctx.rot_x);       read_f("rot_y", ctx.rot_y);       read_f("rot_z", ctx.rot_z);
                read_f("scale_x", ctx.scale_x);   read_f("scale_y", ctx.scale_y);   read_f("scale_z", ctx.scale_z);
                read_f("alpha", ctx.alpha);       read_f("judge_x", ctx.judge_x);   read_f("judge_y", ctx.judge_y);
                raw_get_field(vm, -1, "flipped_sky");
                if (lua_isboolean(vm, -1)) ctx.flipped_sky = (lua_toboolean(vm, -1) != 0);
                lua_pop(vm, 1);
                raw_get_field(vm, -1, "hidden");
                if (lua_isboolean(vm, -1)) ctx.hidden = (lua_toboolean(vm, -1) != 0);
                lua_pop(vm, 1);
            },
            /*notify_error_cb=*/false);
    };
}

CustomJudgementHandler capture_note_judge(LuaScriptHost* host, lua_State* L, int function_index) {
    auto ref = retain_lua_ref(L, host, function_index);
    return [host, ref](const CustomJudgementContext& ctx) -> std::optional<NoteJudgementDecision> {
        std::optional<NoteJudgementDecision> result;
        invoke_lua_callback_ret(
            host, ref, {}, "CustomJudge error", 1, 1,
            [&ctx](lua_State* vm) {
                encode_custom_judgement_ctx(vm, ctx);
                if (ctx.custom_meta) {
                    lua_pushstring(vm, ctx.custom_meta->custom_type.c_str()); lua_setfield(vm, -2, "custom_type");
                    if (!ctx.custom_meta->track_lane_id.empty()) {
                        lua_pushstring(vm, ctx.custom_meta->track_lane_id.c_str());
                        lua_setfield(vm, -2, "track_lane");
                    }
                }
            },
            [&ctx, &result](lua_State* vm) {
                if (!lua_istable(vm, -1)) return;
                raw_get_field(vm, -1, "judge_type");
                if (lua_isinteger(vm, -1)) {
                    NoteJudgementDecision dec{};
                    dec.judge_type = static_cast<int32_t>(lua_tointeger(vm, -1));
                    result = dec;
                }
                lua_pop(vm, 1);
                if (!result) return;
                raw_get_field(vm, -1, "early_late");
                result->early_late = lua_isinteger(vm, -1)
                                         ? static_cast<int32_t>(lua_tointeger(vm, -1))
                                         : (ctx.delta_ms < 0 ? 1 : (ctx.delta_ms > 0 ? 2 : 0));
                lua_pop(vm, 1);
                raw_get_field(vm, -1, "consume_touch");
                if (lua_isboolean(vm, -1)) result->consume_touch = (lua_toboolean(vm, -1) != 0);
                lua_pop(vm, 1);
            },
            /*notify_error_cb=*/false);
        return result;
    };
}

} // namespace

int lua_notes_register_aff_keyword(lua_State* L) {
    auto* host = get_host(L);
    const char* keyword = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const bool ok = host && note_pipeline_ports(host).note_pipeline_service &&
                    note_pipeline_ports(host).note_pipeline_service->register_aff_keyword(
                        caller_mod_id(L), keyword, capture_aff_handler(host, L, 2));
    lua_pushboolean(L, ok);
    return 1;
}

int lua_notes_register_type(lua_State* L) {
    auto* host = get_host(L);
    const char* id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    auto* pipeline = note_pipeline_ports(host).note_pipeline_service;
    if (!pipeline) {
        lua_pushboolean(L, 0);
        return 1;
    }

    lua_getfield(L, 2, "carrier");
    const std::string_view carrier = luaL_checkstring(L, -1);
    auto kind = StockNoteKind::Tap;
    if (carrier == "hold") kind = StockNoteKind::Hold;
    else if (carrier == "arc") kind = StockNoteKind::Arc;
    else if (carrier == "arctap") kind = StockNoteKind::ArcTap;
    else if (carrier != "tap") return luaL_error(L, "unsupported note carrier");

    lua_getfield(L, 2, "aff");
    const int aff = lua_gettop(L);
    luaL_checktype(L, aff, LUA_TTABLE);
    lua_getfield(L, aff, "keyword");
    const char* keyword = luaL_checkstring(L, -1);
    lua_getfield(L, aff, "parse");
    const int parse = lua_gettop(L);
    luaL_checktype(L, parse, LUA_TFUNCTION);
    lua_getfield(L, 2, "render");
    const int render = lua_gettop(L);
    luaL_checktype(L, render, LUA_TFUNCTION);
    lua_getfield(L, 2, "judgement");
    const int judgement = lua_gettop(L);
    luaL_checktype(L, judgement, LUA_TTABLE);
    lua_getfield(L, judgement, "early_ms");
    const lua_Integer early = luaL_checkinteger(L, -1);
    lua_getfield(L, judgement, "late_ms");
    const lua_Integer late = luaL_checkinteger(L, -1);
    if (early < 0 || late < 0 || early > INT32_MAX || late > INT32_MAX) {
        return luaL_error(L, "judgement windows must be nonnegative 32-bit milliseconds");
    }

    NoteTypeDefinition definition;
    definition.id = id;
    definition.aff_keyword = keyword;
    definition.carrier = kind;
    definition.parse = capture_aff_handler(host, L, parse);
    definition.render = capture_note_renderer(host, L, render);
    definition.judgement = {static_cast<int32_t>(early), static_cast<int32_t>(late)};
    lua_getfield(L, judgement, "evaluate");
    if (lua_isfunction(L, -1)) definition.judge = capture_note_judge(host, L, lua_gettop(L));
    lua_pop(L, 1);

    const std::string& owner = caller_mod_id(L);
    const bool ok = pipeline->register_type(owner, std::move(definition));
    if (ok && note_pipeline_ports(host).registry && !owner.empty()) {
        if (auto qid = qualify_registry_id(owner, id, false)) {
            TypeDescriptor td;
            td.kind = "note_type";
            td.id = *qid;
            td.owner_mod_id = owner;
            td.base_id = std::string("ark:") + std::string(carrier);
            td.description = "Mod-registered composable note type";
            td.access_tier = AccessTier::OfflineNotSaved;
            td.attributes = {
                {"aff_keyword", keyword},
                {"carrier", std::string(carrier)},
                {"early_ms", std::to_string(early)},
                {"late_ms", std::to_string(late)},
            };
            (void)note_pipeline_ports(host).registry->register_or_update_internal(std::move(td));
        }
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_notes_add_render_transform(lua_State* L) {
    auto* host = get_host(L);
    const int32_t prio = static_cast<int32_t>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const auto tid = host && note_pipeline_ports(host).note_pipeline_service
                         ? note_pipeline_ports(host).note_pipeline_service->add_render_transform(
                               caller_mod_id(L), prio, capture_note_renderer(host, L, 2))
                         : 0;
    lua_pushinteger(L, static_cast<lua_Integer>(tid));
    return 1;
}

namespace lua_bind {

void register_notes(ILuaBindingRegistrar& reg) {
    bind_note_pipeline_ports(reg);
    idl_register_notes(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
