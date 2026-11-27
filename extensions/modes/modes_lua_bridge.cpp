/**
 * Standalone First-Party Extended Modes Extension — Native-to-Lua Bridge (`ark.modes.*`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include "modes_engine.hpp"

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

namespace ark_modes_ext {

#include "generated/idl_modes_lua_bridge.generated.hpp"

static bool lua_modes_register_course(ArkLuaCallContext* call, const char* caller_mod,
                                      const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    ArkLuaTableHandle tbl = 0;
    if (!idl_bridge::check_table_arg(lua, call, args, argc, 0, tbl)) return false;

    CourseSpec spec;
    spec.owner_mod_id = idl_bridge::owner_or_unknown(caller_mod);
    spec.id = idl_bridge::field_string(lua, call, tbl, "id");
    spec.title = idl_bridge::field_string(lua, call, tbl, "title");
    spec.subtitle = idl_bridge::field_string(lua, call, tbl, "subtitle");
    spec.badge_label = idl_bridge::field_string(lua, call, tbl, "badge_label");
    spec.banner_path = idl_bridge::field_string(lua, call, tbl, "banner_path");
    spec.tier = idl_bridge::field_int(lua, call, tbl, "tier", 1);
    const std::string gm = idl_bridge::field_string(lua, call, tbl, "gauge_mode");
    if (!gm.empty()) {
        if (auto parsed = StandaloneModesExtension::parse_gauge_mode(gm)) {
            spec.gauge_mode = *parsed;
        } else {
            idl_bridge::push_mutation_status(lua, call, false, "invalid gauge_mode");
            return true;
        }
    }
    spec.initial_hp = idl_bridge::field_float(lua, call, tbl, "initial_hp", 100.0f);
    spec.min_hp_clear = idl_bridge::field_float(lua, call, tbl, "min_hp_clear", 1.0f);
    spec.carryover_hp = idl_bridge::field_bool(lua, call, tbl, "carryover_hp", true);
    spec.min_total_score = idl_bridge::field_int(lua, call, tbl, "min_total_score", 0);

    ArkValue stages_v{};
    if (lua->lua_table_get_field(call, tbl, "stages", &stages_v) && stages_v.type == ARK_VAL_TABLE) {
        const size_t n = lua->lua_table_length(call, stages_v.table_handle);
        for (size_t i = 1; i <= n; ++i) {
            ArkValue stv{};
            if (!lua->lua_table_get_index(call, stages_v.table_handle, static_cast<int64_t>(i), &stv) ||
                stv.type != ARK_VAL_TABLE) continue;
            const ArkLuaTableHandle stt = stv.table_handle;
            CourseStageSpec st;
            st.song_id = idl_bridge::field_string(lua, call, stt, "song_id");
            st.difficulty = idl_bridge::field_int(lua, call, stt, "difficulty", 2);
            st.title_override = idl_bridge::field_string(lua, call, stt, "title_override");
            st.aff_override = idl_bridge::field_string(lua, call, stt, "aff_override");
            ArkValue ssv{};
            if (lua->lua_table_get_field(call, stt, "scroll_speed", &ssv)) {
                if (ssv.type == ARK_VAL_NUMBER) st.scroll_speed_override = static_cast<float>(ssv.num_val);
                else if (ssv.type == ARK_VAL_INT) st.scroll_speed_override = static_cast<float>(ssv.int_val);
            }
            ArkValue pool_v{};
            if (lua->lua_table_get_field(call, stt, "random_pool", &pool_v) && pool_v.type == ARK_VAL_TABLE) {
                const size_t pn = lua->lua_table_length(call, pool_v.table_handle);
                for (size_t j = 1; j <= pn; ++j) {
                    ArkValue pev{};
                    if (!lua->lua_table_get_index(call, pool_v.table_handle, static_cast<int64_t>(j), &pev)) continue;
                    if (pev.type == ARK_VAL_TABLE) {
                        CoursePoolEntry pe;
                        pe.song_id = idl_bridge::field_string(lua, call, pev.table_handle, "song_id");
                        pe.difficulty = idl_bridge::field_int(lua, call, pev.table_handle, "difficulty", st.difficulty);
                        if (!pe.song_id.empty()) st.random_pool.push_back(std::move(pe));
                    } else if (pev.type == ARK_VAL_STRING && pev.str_val.data && pev.str_val.length > 0) {
                        st.random_pool.push_back({std::string(pev.str_val.data, pev.str_val.length), st.difficulty});
                    }
                }
            }
            spec.stages.push_back(std::move(st));
        }
    }

    std::string err;
    const bool ok = ext->register_course(std::move(spec), &err);
    idl_bridge::push_mutation_status(lua, call, ok, err);
    return true;
}

static bool lua_modes_list_modifiers(ArkLuaCallContext* call, const char*, const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::optional<ArkModifierCategory> filter;
    if (args && argc > 0 && args[0].type == ARK_VAL_STRING && args[0].str_val.data) {
        filter = StandaloneModesExtension::parse_category(std::string_view(args[0].str_val.data, args[0].str_val.length));
        if (!filter) {
            idl_bridge::push_table(lua, call, lua->lua_create_table(call, 0, 0));
            return true;
        }
    }
    const auto list = ext->list_modifiers(filter);
    const ArkLuaTableHandle arr = lua->lua_create_table(call, list.size(), 0);
    for (size_t i = 0; i < list.size(); ++i) {
        const ArkValue v = idl_bridge::make_table(encode_modifier_state(lua, call, list[i]));
        (void)lua->lua_table_set_index(call, arr, static_cast<int64_t>(i + 1), &v);
    }
    idl_bridge::push_table(lua, call, arr);
    return true;
}

static bool lua_modes_set_modifier_enabled(ArkLuaCallContext* call, const char*,
                                           const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view mid;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, mid)) return false;
    const auto res = ext->set_modifier_enabled(
        mid, idl_bridge::arg_to_bool(args, argc, 1, false), idl_bridge::arg_to_bool(args, argc, 2, false));
    idl_bridge::push_bool(lua, call, res.ok);
    if (!res.ok) {
        idl_bridge::push_str(lua, call, res.error);
        return true;
    }
    const ArkLuaTableHandle details = lua->lua_create_table(call, 0, 2);
    idl_bridge::set_field_table(lua, call, details, "disabled_conflicts", idl_bridge::encode_string_array(lua, call, res.disabled_conflicts));
    idl_bridge::set_field_table(lua, call, details, "disabled_dependents", idl_bridge::encode_string_array(lua, call, res.disabled_dependents));
    idl_bridge::push_table(lua, call, details);
    return true;
}

static bool lua_modes_set_modifier_config(ArkLuaCallContext* call, const char*,
                                          const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view mid, key;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, mid)) return false;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 1, key)) return false;
    if (!args || argc <= 2) {
        lua->lua_set_error(call, "expected string, number, or boolean");
        return false;
    }
    std::string val;
    if (args[2].type == ARK_VAL_STRING && args[2].str_val.data) {
        val.assign(args[2].str_val.data, args[2].str_val.length);
    } else if (args[2].type == ARK_VAL_INT) {
        val = std::to_string(args[2].int_val);
    } else if (args[2].type == ARK_VAL_NUMBER) {
        if (!std::isfinite(args[2].num_val)) {
            idl_bridge::push_mutation_status(lua, call, false, "config number must be finite");
            return true;
        }
        val = std::to_string(args[2].num_val);
    } else if (args[2].type == ARK_VAL_BOOL) {
        val = args[2].bool_val ? "true" : "false";
    } else {
        lua->lua_set_error(call, "expected string, number, or boolean");
        return false;
    }
    std::string err;
    idl_bridge::push_mutation_status(lua, call, ext->set_modifier_config(mid, key, val, &err), err);
    return true;
}

namespace {

bool course_scene_active_root(uint64_t* out_root, void* ud) {
    auto* ext = static_cast<StandaloneModesExtension*>(ud);
    if (!ext || !out_root || !ext->is_course_scene_active()) return false;
    *out_root = ext->active_course_root();
    return true;
}

bool course_scene_read(ArkLuaCallContext* call, const char* member_c, const char* key_c, void* ud) {
    auto* ext = static_cast<StandaloneModesExtension*>(ud);
    if (!ext || !ext->lua_bridge() || !member_c || !key_c) return false;
    const auto* lua = ext->lua_bridge();
    const std::string_view member(member_c), key(key_c);

    if (member == "Selection") {
        if (key == "active")    { idl_bridge::push_bool(lua, call, ext->is_course_scene_active()); return true; }
        if (key == "course_id") { idl_bridge::push_str(lua, call, ext->selected_course_id()); return true; }
    } else if (member == "List") {
        if (key == "course_count")          { idl_bridge::push_int(lua, call, static_cast<int64_t>(ext->list_courses().size())); return true; }
        if (key == "active_modifier_count") { idl_bridge::push_int(lua, call, static_cast<int64_t>(ext->active_modifier_ids().size())); return true; }
    } else if (member == "Presentation") {
        const auto pr = ext->presentation_state();
        if (key == "active")             { idl_bridge::push_bool(lua, call, pr.active); return true; }
        if (key == "native_ui_hidden")   { idl_bridge::push_bool(lua, call, pr.native_ui_hidden); return true; }
        if (key == "visible_courses")    { idl_bridge::push_int(lua, call, static_cast<int64_t>(pr.visible_course_count)); return true; }
        if (key == "selected_course_id") { idl_bridge::push_str(lua, call, pr.selected_course_id); return true; }
        if (key == "root")               { idl_bridge::push_int(lua, call, static_cast<int64_t>(pr.root_node)); return true; }
    }
    return false;
}

bool course_scene_set_hidden(bool hidden, void* ud) {
    auto* ext = static_cast<StandaloneModesExtension*>(ud);
    return ext && ext->set_native_course_ui_hidden(hidden);
}

} // namespace

void push_string_array_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const std::vector<std::string>& items) {
    if (!call || !lua || !lua->lua_push_result) return;
    idl_bridge::push_table(lua, call, idl_bridge::encode_string_array(lua, call, items));
}

void push_course_run_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ActiveCourseRun& run) {
    if (!call || !lua || !lua->lua_push_result) return;
    idl_bridge::push_table(lua, call, encode_course_run(lua, call, run));
}

bool register_modes_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua, StandaloneModesExtension* ext) {
    if (!ctx || !lua || !ext || !lua->register_lua_namespace) return false;
    if (lua->register_lua_scene_role) {
        const ArkNativeLuaSceneRoleSpec role_spec{
            "CourseSelect", false, {0, 0, 0, 0, 0, 0, 0},
            &course_scene_active_root, &course_scene_read, &course_scene_set_hidden, ext,
        };
        (void)lua->register_lua_scene_role(ctx, &role_spec);
    }
    return idl_register_modes(ctx, lua);
}

void unregister_modes_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    if (!ctx || !lua) return;
    idl_unregister_modes(ctx, lua);
    if (lua->unregister_lua_scene_role) (void)lua->unregister_lua_scene_role(ctx, "CourseSelect");
}

} // namespace ark_modes_ext
