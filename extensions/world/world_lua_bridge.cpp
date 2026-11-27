/**
 * Standalone First-Party World Mode Extension — Native-to-Lua Bridge (`ark.world.*`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include "world_engine.hpp"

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

namespace ark_world_ext {

inline std::string world_id(std::string_view owner, std::string_view id) {
    if (id.empty() || id.find(':') != std::string_view::npos) return std::string(id);
    return std::string(owner) + ":" + std::string(id);
}

#include "generated/idl_world_lua_bridge.generated.hpp"

static bool lua_world_register_map(ArkLuaCallContext* call, const char* caller_mod,
                                   const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    ArkLuaTableHandle tbl = 0;
    if (!idl_bridge::check_table_arg(lua, call, args, argc, 0, tbl)) return false;

    WorldMapSpec map;
    map.owner_mod_id = caller_mod ? caller_mod : "";
    map.id = idl_bridge::field_string(lua, call, tbl, "id");
    map.chapter_id = idl_bridge::field_string(lua, call, tbl, "chapter_id");
    map.title = idl_bridge::field_string(lua, call, tbl, "title");
    map.description = idl_bridge::field_string(lua, call, tbl, "description");
    map.is_beyond = idl_bridge::field_bool(lua, call, tbl, "is_beyond");
    map.repeatable = idl_bridge::field_bool(lua, call, tbl, "repeatable");

    ArkValue steps_v{};
    if (!lua->lua_table_get_field(call, tbl, "steps", &steps_v) || steps_v.type != ARK_VAL_TABLE) {
        idl_bridge::push_mutation_status(lua, call, false, "steps must be an array");
        return true;
    }
    const size_t count = lua->lua_table_length(call, steps_v.table_handle);
    for (size_t i = 1; i <= count; ++i) {
        ArkValue sv{};
        if (!lua->lua_table_get_index(call, steps_v.table_handle, static_cast<int64_t>(i), &sv) ||
            sv.type != ARK_VAL_TABLE) {
            idl_bridge::push_mutation_status(lua, call, false, "each step must be a table");
            return true;
        }
        const ArkLuaTableHandle st = sv.table_handle;
        WorldStepSpec step;
        step.required_steps = idl_bridge::field_float(lua, call, st, "required_steps", step.required_steps);
        step.restrict_song_id = idl_bridge::field_string(lua, call, st, "restrict_song_id");
        step.restrict_pack_id = idl_bridge::field_string(lua, call, st, "restrict_pack_id");
        step.restrict_difficulty = idl_bridge::field_int(lua, call, st, "restrict_difficulty", -1);

        ArkValue pool_v{};
        if (lua->lua_table_get_field(call, st, "random_pool", &pool_v) && pool_v.type != ARK_VAL_NIL) {
            if (pool_v.type != ARK_VAL_TABLE) {
                idl_bridge::push_mutation_status(lua, call, false, "random_pool must be an array");
                return true;
            }
            const size_t songs = lua->lua_table_length(call, pool_v.table_handle);
            for (size_t j = 1; j <= songs; ++j) {
                ArkValue item{};
                if (!lua->lua_table_get_index(call, pool_v.table_handle, static_cast<int64_t>(j), &item) ||
                    item.type != ARK_VAL_STRING || !item.str_val.data || item.str_val.length == 0) {
                    idl_bridge::push_mutation_status(lua, call, false, "random_pool requires song ids");
                    return true;
                }
                step.random_pool.emplace_back(item.str_val.data, item.str_val.length);
            }
        }

        ArkValue rew_v{};
        if (lua->lua_table_get_field(call, st, "reward", &rew_v) && rew_v.type != ARK_VAL_NIL) {
            if (rew_v.type != ARK_VAL_TABLE) {
                idl_bridge::push_mutation_status(lua, call, false, "reward must be a table");
                return true;
            }
            const ArkLuaTableHandle rt = rew_v.table_handle;
            auto& reward = step.reward.emplace();
            reward.id = idl_bridge::field_string(lua, call, rt, "id");
            const std::string kind = idl_bridge::field_string(lua, call, rt, "kind");
            if (!kind.empty()) reward.kind = kind;
            reward.target_id = idl_bridge::field_string(lua, call, rt, "target_id");
            reward.label = idl_bridge::field_string(lua, call, rt, "label");
            reward.amount = idl_bridge::field_int(lua, call, rt, "amount", 1);
        }
        map.steps.push_back(std::move(step));
    }

    std::string err;
    idl_bridge::push_mutation_status(lua, call, ext->register_map(std::move(map), &err), err);
    return true;
}

static bool lua_world_compute_step(ArkLuaCallContext* call, const char* caller_mod,
                                   const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    ArkLuaTableHandle tbl = 0;
    if (!idl_bridge::check_table_arg(lua, call, args, argc, 0, tbl)) return false;

    WorldStepFormulaContext formula;
    formula.map_id = world_id(caller_mod ? caller_mod : "", idl_bridge::field_string(lua, call, tbl, "map_id"));
    formula.step_index = idl_bridge::field_int(lua, call, tbl, "step_index", 0);
    formula.song_id = idl_bridge::field_string(lua, call, tbl, "song_id");
    formula.difficulty = idl_bridge::field_int(lua, call, tbl, "difficulty", 2);
    formula.score = idl_bridge::field_int(lua, call, tbl, "score", 0);
    formula.cleared = idl_bridge::field_bool(lua, call, tbl, "cleared");
    formula.partner_step_stat = idl_bridge::field_float(lua, call, tbl, "partner_step_stat", 50.0f);

    const auto map = ext->get_map(formula.map_id);
    if (!map || formula.step_index < 0 || static_cast<size_t>(formula.step_index) >= map->steps.size()) {
        idl_bridge::push_nil(lua, call);
        return true;
    }
    idl_bridge::push_num(lua, call, ext->compute_step_progress(formula));
    return true;
}

namespace {

std::optional<float> read_formula_progress(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                                           const ArkValue* val, ArkLuaTableHandle fallback_tbl) {
    auto extract_num = [](const ArkValue& v) -> std::optional<double> {
        if (v.type == ARK_VAL_NUMBER && std::isfinite(v.num_val)) return v.num_val;
        if (v.type == ARK_VAL_INT) return static_cast<double>(v.int_val);
        return std::nullopt;
    };
    if (val && (val->type == ARK_VAL_NUMBER || val->type == ARK_VAL_INT)) {
        if (auto d = extract_num(*val)) return static_cast<float>(std::clamp(*d, 0.0, 1'000'000.0));
    }
    ArkLuaTableHandle tbl = 0;
    if (val && val->type == ARK_VAL_TABLE) tbl = val->table_handle;
    else if ((!val || val->type == ARK_VAL_NIL) && fallback_tbl != 0) tbl = fallback_tbl;
    if (tbl != 0) {
        ArkValue fv{};
        if (lua->lua_table_get_field(call, tbl, "final_progress", &fv)) {
            if (auto d = extract_num(fv)) return static_cast<float>(std::clamp(*d, 0.0, 1'000'000.0));
        }
    }
    return std::nullopt;
}

bool world_scene_active_root(uint64_t* out_root, void* ud) {
    auto* ext = static_cast<StandaloneWorldExtension*>(ud);
    if (!ext || !out_root || !ext->is_scene_active()) return false;
    *out_root = ext->active_root_handle();
    return true;
}

bool world_scene_read(ArkLuaCallContext* call, const char* member_c, const char* key_c, void* ud) {
    auto* ext = static_cast<StandaloneWorldExtension*>(ud);
    if (!ext || !ext->lua_bridge() || !member_c || !key_c) return false;
    const auto* lua = ext->lua_bridge();
    const std::string_view member(member_c), key(key_c);

    if (member == "Selection") {
        const auto vw = ext->view_state();
        if (key == "active")                { idl_bridge::push_bool(lua, call, vw.active); return true; }
        if (key == "chapter_id")            { idl_bridge::push_str(lua, call, vw.chapter_id); return true; }
        if (key == "map_id")                { idl_bridge::push_str(lua, call, vw.map_id); return true; }
        if (key == "step_index")            { idl_bridge::push_int(lua, call, vw.selected_step_index); return true; }
        if (key == "active_attempt_map_id") { idl_bridge::push_str(lua, call, vw.active_attempt_map_id); return true; }
    } else if (member == "List") {
        if (key == "chapter_count") { idl_bridge::push_int(lua, call, static_cast<int64_t>(ext->list_chapters().size())); return true; }
        if (key == "map_count")     { idl_bridge::push_int(lua, call, static_cast<int64_t>(ext->list_maps().size())); return true; }
    } else if (member == "Progress") {
        const auto vw = ext->view_state();
        if (const auto prog = ext->get_progress(vw.map_id)) {
            if (key == "map_id")        { idl_bridge::push_str(lua, call, prog->map_id); return true; }
            if (key == "current_step")  { idl_bridge::push_int(lua, call, prog->current_step_index); return true; }
            if (key == "step_progress") { idl_bridge::push_num(lua, call, prog->step_progress); return true; }
            if (key == "total_steps")   { idl_bridge::push_num(lua, call, prog->total_steps_climbed); return true; }
            if (key == "completed")     { idl_bridge::push_bool(lua, call, prog->completed); return true; }
            if (key == "claimed_count") { idl_bridge::push_int(lua, call, static_cast<int64_t>(prog->claimed_reward_ids.size())); return true; }
        }
    } else if (member == "Presentation") {
        const auto pr = ext->presentation_state();
        if (key == "active")            { idl_bridge::push_bool(lua, call, pr.active); return true; }
        if (key == "native_map_hidden") { idl_bridge::push_bool(lua, call, pr.native_map_hidden); return true; }
        if (key == "map_id")            { idl_bridge::push_str(lua, call, pr.rendered_map_id); return true; }
        if (key == "window_start_step") { idl_bridge::push_int(lua, call, pr.window_start_step); return true; }
        if (key == "visible_tiles")     { idl_bridge::push_int(lua, call, pr.visible_tile_count); return true; }
        if (key == "marker_step")       { idl_bridge::push_int(lua, call, pr.marker_step_index); return true; }
        if (key == "animating")         { idl_bridge::push_bool(lua, call, pr.animating); return true; }
        if (key == "root")              { idl_bridge::push_int(lua, call, static_cast<int64_t>(pr.root_node)); return true; }
        if (key == "marker")            { idl_bridge::push_int(lua, call, static_cast<int64_t>(pr.marker_node)); return true; }
    }
    return false;
}

bool world_scene_set_hidden(bool hidden, void* ud) {
    auto* ext = static_cast<StandaloneWorldExtension*>(ud);
    return ext && ext->set_native_map_hidden(hidden);
}

bool push_formula_payload(ArkLuaCallContext* call, const void* data, void* ud) {
    auto* ext = static_cast<StandaloneWorldExtension*>(ud);
    if (!ext || !ext->lua_bridge() || !data) return false;
    idl_bridge::push_table(ext->lua_bridge(), call, encode_formula(ext->lua_bridge(), call, *static_cast<const WorldStepFormulaContext*>(data)));
    return true;
}

void modify_formula_payload(ArkLuaCallContext* call, const ArkValue* result,
                            ArkLuaTableHandle input_table, void* data, void* ud) {
    auto* ext = static_cast<StandaloneWorldExtension*>(ud);
    if (!ext || !ext->lua_bridge() || !data) return;
    if (const auto progress = read_formula_progress(ext->lua_bridge(), call, result, input_table)) {
        static_cast<WorldStepFormulaContext*>(data)->final_progress = *progress;
    }
}

bool replace_formula_payload(ArkLuaCallContext* call, const ArkValue* result, void* data, void* ud) {
    auto* ext = static_cast<StandaloneWorldExtension*>(ud);
    if (!ext || !ext->lua_bridge() || !data) return false;
    if (const auto progress = read_formula_progress(ext->lua_bridge(), call, result, 0)) {
        static_cast<WorldStepFormulaContext*>(data)->final_progress = *progress;
        return true;
    }
    return false;
}

bool push_outcome_payload(ArkLuaCallContext* call, const void* data, void* ud) {
    auto* ext = static_cast<StandaloneWorldExtension*>(ud);
    if (!ext || !ext->lua_bridge() || !data) return false;
    idl_bridge::push_table(ext->lua_bridge(), call, encode_outcome(ext->lua_bridge(), call, *static_cast<const WorldAttemptOutcome*>(data)));
    return true;
}

} // namespace

bool register_world_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua, StandaloneWorldExtension* ext) {
    if (!ctx || !lua || !ext || !lua->register_lua_namespace) return false;
    if (lua->register_lua_hook_payload) {
        const ArkNativeLuaHookPayloadSpec formula_spec{"world_step_formula", &push_formula_payload, &modify_formula_payload, &replace_formula_payload, ext};
        const ArkNativeLuaHookPayloadSpec outcome_spec{"world_attempt_result", &push_outcome_payload, nullptr, nullptr, ext};
        (void)lua->register_lua_hook_payload(ctx, &formula_spec);
        (void)lua->register_lua_hook_payload(ctx, &outcome_spec);
    }
    if (lua->register_lua_scene_role) {
        const ArkNativeLuaSceneRoleSpec role_spec{
            "WorldMap", false, {0, 0, 0, 0, 0, 0, 0},
            &world_scene_active_root, &world_scene_read, &world_scene_set_hidden, ext,
        };
        (void)lua->register_lua_scene_role(ctx, &role_spec);
    }
    return idl_register_world(ctx, lua);
}

void unregister_world_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    if (!ctx || !lua) return;
    idl_unregister_world(ctx, lua);
    if (lua->unregister_lua_scene_role) (void)lua->unregister_lua_scene_role(ctx, "WorldMap");
    if (lua->unregister_lua_hook_payload) {
        (void)lua->unregister_lua_hook_payload(ctx, "world_step_formula");
        (void)lua->unregister_lua_hook_payload(ctx, "world_attempt_result");
    }
}

} // namespace ark_world_ext
