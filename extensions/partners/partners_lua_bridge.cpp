/**
 * Standalone First-Party Partners Extension — Native-to-Lua Bridge (`ark.partners.*`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include "partners_engine.hpp"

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

namespace ark_partners_ext {

// Forward declarations for custom v1.2 Lua callbacks referenced in generated registration table.
static bool lua_partners_create_partner_json(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_update_partner_json(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_delete_partner(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_duplicate_partner(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_get_partner_json(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_list_partners_json(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_set_partner_asset(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_set_partner_transform(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_get_partner_transform(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_set_global_toggles(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_get_global_toggles(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_preview_partner_transform(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_set_partner_skill_binding(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_get_skill_mod_status(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_export_partner_archive(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);
static bool lua_partners_import_partner_archive(ArkLuaCallContext* call, const char* caller_mod, const ArkValue* args, size_t argc, void* ud);

#include "generated/idl_partners_lua_bridge.generated.hpp"

namespace {

PartnerTransform parse_transform_table(const ArkHostLuaBridgeAPI* lua,
                                       ArkLuaCallContext* call,
                                       ArkLuaTableHandle tbl) {
    PartnerTransform tf{};
    tf.offset_x = idl_bridge::field_float(lua, call, tbl, "offset_x",
                                          idl_bridge::field_float(lua, call, tbl, "x", 0.0f));
    tf.offset_y = idl_bridge::field_float(lua, call, tbl, "offset_y",
                                          idl_bridge::field_float(lua, call, tbl, "y", 0.0f));
    tf.scale = idl_bridge::field_float(lua, call, tbl, "scale", 1.0f);
    tf.rotation = idl_bridge::field_float(lua, call, tbl, "rotation", 0.0f);
    return tf;
}

ArkLuaTableHandle encode_json_object_to_lua(const ArkHostLuaBridgeAPI* lua,
                                            ArkLuaCallContext* call,
                                            const JsonValue& val);

ArkValue json_to_ark_value(const ArkHostLuaBridgeAPI* lua,
                           ArkLuaCallContext* call,
                           const JsonValue& val) {
    switch (val.kind) {
        case JsonValue::Kind::Null:   return idl_bridge::make_nil();
        case JsonValue::Kind::Bool:   return idl_bridge::make_bool(val.bool_val);
        case JsonValue::Kind::Int:    return idl_bridge::make_int(val.int_val);
        case JsonValue::Kind::Double: return idl_bridge::make_num(val.double_val);
        case JsonValue::Kind::String: return idl_bridge::make_str(val.str_val);
        case JsonValue::Kind::Array: {
            const auto arr = lua->lua_create_table(call, val.arr_val.size(), 0);
            if (arr != ARK_INVALID_LUA_TABLE_HANDLE) {
                for (size_t i = 0; i < val.arr_val.size(); ++i) {
                    const ArkValue av = json_to_ark_value(lua, call, val.arr_val[i]);
                    (void)lua->lua_table_set_index(call, arr, static_cast<int64_t>(i + 1), &av);
                }
            }
            return idl_bridge::make_table(arr);
        }
        case JsonValue::Kind::Object:
            return idl_bridge::make_table(encode_json_object_to_lua(lua, call, val));
    }
    return idl_bridge::make_nil();
}

ArkLuaTableHandle encode_json_object_to_lua(const ArkHostLuaBridgeAPI* lua,
                                            ArkLuaCallContext* call,
                                            const JsonValue& val) {
    const auto tbl = lua->lua_create_table(call, 0, val.obj_val.size());
    if (tbl == ARK_INVALID_LUA_TABLE_HANDLE) return tbl;
    for (const auto& [k, v] : val.obj_val) {
        const ArkValue av = json_to_ark_value(lua, call, v);
        (void)lua->lua_table_set_field(call, tbl, k.c_str(), &av);
    }
    return tbl;
}

} // namespace

static bool lua_partners_create_partner_json(ArkLuaCallContext* call, const char*,
                                             const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view json;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, json)) return false;
    std::string id;
    int32_t nid = 0;
    std::string err;
    if (!ext->create_partner_json(json, id, nid, &err)) {
        idl_bridge::push_nil(lua, call);
        idl_bridge::push_str(lua, call, err);
        return true;
    }
    idl_bridge::push_str(lua, call, id);
    idl_bridge::push_int(lua, call, nid);
    return true;
}

static bool lua_partners_update_partner_json(ArkLuaCallContext* call, const char*,
                                             const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view pid, patch;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, pid)) return false;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 1, patch)) return false;
    std::string err;
    const bool ok = ext->update_partner_json(pid, patch, &err);
    idl_bridge::push_mutation_status(lua, call, ok, err);
    return true;
}

static bool lua_partners_delete_partner(ArkLuaCallContext* call, const char*,
                                        const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view pid;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, pid)) return false;
    std::string err;
    const bool ok = ext->delete_partner(pid, &err);
    idl_bridge::push_mutation_status(lua, call, ok, err);
    return true;
}

static bool lua_partners_duplicate_partner(ArkLuaCallContext* call, const char*,
                                           const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view src_id, new_name;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, src_id)) return false;
    if (!idl_bridge::nil_or_string_arg(lua, call, args, argc, 1, new_name)) return false;
    std::string out_id;
    int32_t out_nid = 0;
    std::string err;
    if (!ext->duplicate_partner(src_id, new_name, out_id, out_nid, &err)) {
        idl_bridge::push_nil(lua, call);
        idl_bridge::push_str(lua, call, err);
        return true;
    }
    idl_bridge::push_str(lua, call, out_id);
    idl_bridge::push_int(lua, call, out_nid);
    return true;
}

static bool lua_partners_get_partner_json(ArkLuaCallContext* call, const char*,
                                          const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view pid;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, pid)) return false;
    std::string out_json;
    if (!ext->get_partner_json(pid, out_json)) {
        idl_bridge::push_nil(lua, call);
        return true;
    }
    idl_bridge::push_str(lua, call, out_json);
    return true;
}

static bool lua_partners_list_partners_json(ArkLuaCallContext* call, const char*,
                                            const ArkValue*, size_t, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    idl_bridge::push_str(lua, call, ext->list_partners_json());
    return true;
}

static bool lua_partners_set_partner_asset(ArkLuaCallContext* call, const char*,
                                           const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view pid, slot, src;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, pid)) return false;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 1, slot)) return false;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 2, src)) return false;
    std::string rel, err;
    if (!ext->set_partner_asset(pid, slot, src, rel, &err)) {
        idl_bridge::push_nil(lua, call);
        idl_bridge::push_str(lua, call, err);
        return true;
    }
    idl_bridge::push_str(lua, call, rel);
    return true;
}

static bool lua_partners_set_partner_transform(ArkLuaCallContext* call, const char*,
                                               const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view pid, scene;
    ArkLuaTableHandle tbl = ARK_INVALID_LUA_TABLE_HANDLE;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, pid)) return false;
    if (!idl_bridge::nil_or_string_arg(lua, call, args, argc, 1, scene)) return false;
    if (!idl_bridge::check_table_arg(lua, call, args, argc, 2, tbl)) return false;
    const PartnerTransform tf = parse_transform_table(lua, call, tbl);
    idl_bridge::push_bool(lua, call, ext->set_partner_transform(pid, scene, tf));
    return true;
}

static bool lua_partners_get_partner_transform(ArkLuaCallContext* call, const char*,
                                               const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view pid, scene;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, pid)) return false;
    if (!idl_bridge::nil_or_string_arg(lua, call, args, argc, 1, scene)) return false;
    const PartnerTransform tf = ext->get_partner_transform(pid, scene);
    const auto tbl = lua->lua_create_table(call, 0, 4);
    if (tbl != ARK_INVALID_LUA_TABLE_HANDLE) {
        idl_bridge::set_field_num(lua, call, tbl, "offset_x", tf.offset_x);
        idl_bridge::set_field_num(lua, call, tbl, "offset_y", tf.offset_y);
        idl_bridge::set_field_num(lua, call, tbl, "scale", tf.scale);
        idl_bridge::set_field_num(lua, call, tbl, "rotation", tf.rotation);
    }
    idl_bridge::push_table(lua, call, tbl);
    return true;
}

static bool lua_partners_set_global_toggles(ArkLuaCallContext* call, const char*,
                                            const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    ArkLuaTableHandle tbl = ARK_INVALID_LUA_TABLE_HANDLE;
    if (!idl_bridge::check_table_arg(lua, call, args, argc, 0, tbl)) return false;
    PartnerGlobalToggles cur = ext->get_global_toggles();
    cur.spine_enabled = idl_bridge::field_bool(lua, call, tbl, "spine_enabled", cur.spine_enabled);
    cur.interaction_enabled = idl_bridge::field_bool(lua, call, tbl, "interaction_enabled", cur.interaction_enabled);
    cur.voice_enabled = idl_bridge::field_bool(lua, call, tbl, "voice_enabled", cur.voice_enabled);
    cur.lip_sync_enabled = idl_bridge::field_bool(lua, call, tbl, "lip_sync_enabled", cur.lip_sync_enabled);
    cur.native_catalog_enabled = idl_bridge::field_bool(lua, call, tbl, "native_catalog_enabled", cur.native_catalog_enabled);
    idl_bridge::push_bool(lua, call, ext->set_global_toggles(cur));
    return true;
}

static bool lua_partners_get_global_toggles(ArkLuaCallContext* call, const char*,
                                            const ArkValue*, size_t, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    const PartnerGlobalToggles t = ext->get_global_toggles();
    const auto tbl = lua->lua_create_table(call, 0, 5);
    if (tbl != ARK_INVALID_LUA_TABLE_HANDLE) {
        idl_bridge::set_field_bool(lua, call, tbl, "spine_enabled", t.spine_enabled);
        idl_bridge::set_field_bool(lua, call, tbl, "interaction_enabled", t.interaction_enabled);
        idl_bridge::set_field_bool(lua, call, tbl, "voice_enabled", t.voice_enabled);
        idl_bridge::set_field_bool(lua, call, tbl, "lip_sync_enabled", t.lip_sync_enabled);
        idl_bridge::set_field_bool(lua, call, tbl, "native_catalog_enabled", t.native_catalog_enabled);
    }
    idl_bridge::push_table(lua, call, tbl);
    return true;
}

static bool lua_partners_preview_partner_transform(ArkLuaCallContext* call, const char*,
                                                   const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view pid, scene;
    ArkLuaTableHandle tbl = ARK_INVALID_LUA_TABLE_HANDLE;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, pid)) return false;
    if (!idl_bridge::nil_or_string_arg(lua, call, args, argc, 1, scene)) return false;
    if (!idl_bridge::check_table_arg(lua, call, args, argc, 2, tbl)) return false;
    idl_bridge::push_bool(lua, call, ext->preview_partner_transform(pid, scene, parse_transform_table(lua, call, tbl)));
    return true;
}

static bool lua_partners_set_partner_skill_binding(ArkLuaCallContext* call, const char*,
                                                   const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view pid, mid, sid;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, pid)) return false;
    if (!idl_bridge::nil_or_string_arg(lua, call, args, argc, 1, mid)) return false;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 2, sid)) return false;
    const bool enabled = idl_bridge::arg_to_bool(args, argc, 3, true);
    std::optional<std::string_view> cfg;
    if (args && argc > 4 && args[4].type == ARK_VAL_STRING && args[4].str_val.data) {
        cfg = std::string_view(args[4].str_val.data, args[4].str_val.length);
    }
    std::string err;
    const bool ok = ext->set_partner_skill_binding(pid, mid, sid, enabled, cfg, &err);
    idl_bridge::push_mutation_status(lua, call, ok, err);
    return true;
}

static bool lua_partners_get_skill_mod_status(ArkLuaCallContext* call, const char*,
                                              const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view mid;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, mid)) return false;
    idl_bridge::push_str(lua, call, ext->get_skill_mod_status_json(mid));
    return true;
}

static bool lua_partners_export_partner_archive(ArkLuaCallContext* call, const char*,
                                                const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view pid, dst_zip;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, pid)) return false;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 1, dst_zip)) return false;
    std::string report, err;
    if (!ext->export_partner_archive(pid, dst_zip, report, &err)) {
        idl_bridge::push_nil(lua, call);
        idl_bridge::push_str(lua, call, err);
        return true;
    }
    idl_bridge::push_str(lua, call, report);
    return true;
}

static bool lua_partners_import_partner_archive(ArkLuaCallContext* call, const char*,
                                                const ArkValue* args, size_t argc, void*) {
    auto* ext = active_extension();
    if (!ext || !ext->lua_bridge()) return false;
    const auto* lua = ext->lua_bridge();
    std::string_view src_zip, policy;
    if (!idl_bridge::check_string_arg(lua, call, args, argc, 0, src_zip)) return false;
    if (!idl_bridge::nil_or_string_arg(lua, call, args, argc, 1, policy)) return false;
    std::string report, err;
    if (!ext->import_partner_archive(src_zip, policy, report, &err)) {
        idl_bridge::push_nil(lua, call);
        idl_bridge::push_str(lua, call, err);
        return true;
    }
    idl_bridge::push_str(lua, call, report);
    return true;
}

void push_skill_tick_state_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkSkillTickState& st) {
    if (!call || !lua || !lua->lua_create_table || !lua->lua_push_result) return;
    idl_bridge::push_table(lua, call, encode_skill_tick_state(lua, call, st));
}

void push_skill_event_context_arg(ArkLuaCallContext* call,
                                  const ArkHostLuaBridgeAPI* lua,
                                  const ArkPartnerSkillEventContext& ev) {
    if (!call || !lua || !lua->lua_create_table || !lua->lua_push_result) return;
    const ArkLuaTableHandle tbl = encode_skill_tick_state(lua, call, ev.tick_state);
    if (tbl != ARK_INVALID_LUA_TABLE_HANDLE) {
        idl_bridge::set_field_int(lua, call, tbl, "event_kind", ev.event_kind);
        idl_bridge::set_field_num(lua, call, tbl, "dt", ev.dt);
        idl_bridge::set_field_int(lua, call, tbl, "native_partner_id", ev.native_partner_id);
        idl_bridge::set_field_bool(lua, call, tbl, "cleared", ev.cleared != 0);
        idl_bridge::set_field_bool(lua, call, tbl, "track_lost", ev.track_lost != 0);
        idl_bridge::set_field_bool(lua, call, tbl, "full_recall", ev.full_recall != 0);
        idl_bridge::set_field_bool(lua, call, tbl, "pure_memory", ev.pure_memory != 0);
        if (ev.partner_id) idl_bridge::set_field_str(lua, call, tbl, "partner_id", ev.partner_id);
        if (ev.scene_name) idl_bridge::set_field_str(lua, call, tbl, "scene_name", ev.scene_name);
        if (ev.zone_id) idl_bridge::set_field_str(lua, call, tbl, "zone_id", ev.zone_id);
        if (ev.config_json) idl_bridge::set_field_str(lua, call, tbl, "config_json", ev.config_json);
    }
    idl_bridge::push_table(lua, call, tbl);

    // Second arg: parsed config table for convenient `function(ctx, cfg)` Lua skill mods!
    JsonValue cfg_j;
    if (ev.config_json && ev.config_json[0] && json_parse(ev.config_json, cfg_j) && cfg_j.is_object()) {
        idl_bridge::push_table(lua, call, encode_json_object_to_lua(lua, call, cfg_j));
    } else {
        idl_bridge::push_table(lua, call, lua->lua_create_table(call, 0, 0));
    }
}

SkillRuntimeDecision parse_skill_decision_value(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const ArkValue& val) {
    if (!call || !lua || val.type != ARK_VAL_TABLE) return SkillRuntimeDecision{};
    return decode_skill_decision(lua, call, val.table_handle);
}

bool register_partners_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    return idl_register_partners(ctx, lua);
}

void unregister_partners_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    idl_unregister_partners(ctx, lua);
}

} // namespace ark_partners_ext
