/**
 * Standalone First-Party Story Mode Extension — Native-to-Lua Bridge (`ark.story.*`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 */

#include "story_engine.hpp"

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

namespace ark_story_ext {

struct BridgeState {
    const ArkModContext* ctx = nullptr;
    const ArkHostLuaBridgeAPI* lua = nullptr;
    StandaloneStoryExtension* ext = nullptr;
};

static BridgeState g_bridge{};

static ArkLuaTableHandle encode_story_entry(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                                            const StoryEntrySpec& e, const StandaloneStoryExtension* ext);

#include "generated/idl_story_lua_bridge.generated.hpp"

static ArkLuaTableHandle encode_story_entry(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                                            const StoryEntrySpec& e, const StandaloneStoryExtension* ext) {
    const ArkLuaTableHandle t = lua->lua_create_table(call, 0, 12);
    idl_bridge::set_field_str(lua, call, t, "id", e.id);
    idl_bridge::set_field_str(lua, call, t, "act_id", e.act_id);
    idl_bridge::set_field_str(lua, call, t, "route_id", e.route_id);
    idl_bridge::set_field_str(lua, call, t, "owner_mod_id", e.owner_mod_id);
    idl_bridge::set_field_str(lua, call, t, "title", e.title);
    idl_bridge::set_field_str(lua, call, t, "summary", e.summary);
    idl_bridge::set_field_str(lua, call, t, "launch_song_id", e.launch_song_id);
    idl_bridge::set_field_int(lua, call, t, "launch_difficulty", e.launch_difficulty);
    idl_bridge::set_field_int(lua, call, t, "segment_count", static_cast<int64_t>(e.segments.size()));
    idl_bridge::set_field_bool(lua, call, t, "unlocked", ext && ext->is_entry_unlocked(e.id));
    idl_bridge::set_field_bool(lua, call, t, "completed", ext && ext->is_entry_completed(e.id));
    idl_bridge::set_field_table(lua, call, t, "prerequisites", idl_bridge::encode_string_array(lua, call, e.prerequisites));
    return t;
}

static bool lua_story_register_command(ArkLuaCallContext* call, const char* caller_mod_id,
                                       const ArkValue* args, size_t argc, void* ud) {
    auto* st = static_cast<BridgeState*>(ud);
    std::string_view name;
    ArkLuaCallbackRef transient = ARK_INVALID_LUA_CALLBACK_REF;
    if (!idl_bridge::check_string_arg(st->lua, call, args, argc, 0, name)) return false;
    if (!idl_bridge::check_fn_arg(st->lua, call, args, argc, 1, transient)) return false;
    if (!st->ext) { idl_bridge::push_mutation_status(st->lua, call, false, "StoryService unavailable"); return true; }

    const ArkLuaCallbackRef retained = st->lua->lua_retain_callback(st->ctx, call, transient);
    if (retained == ARK_INVALID_LUA_CALLBACK_REF) {
        idl_bridge::push_mutation_status(st->lua, call, false, "Failed to retain story command callback");
        return true;
    }
    std::string err;
    const bool ok = st->ext->register_lua_command(
        caller_mod_id ? caller_mod_id : "", std::string(name), retained, &err);
    if (!ok && st->lua->lua_release_callback) st->lua->lua_release_callback(st->ctx, retained);
    idl_bridge::push_mutation_status(st->lua, call, ok, err);
    return true;
}

static bool lua_story_advance(ArkLuaCallContext* call, const char*, const ArkValue*, size_t, void* ud) {
    auto* st = static_cast<BridgeState*>(ud);
    std::string err;
    const bool ok = st->ext && st->ext->advance_segment(&err);
    idl_bridge::push_bool(st->lua, call, ok);
    if (!ok) idl_bridge::push_str(st->lua, call, err);
    else idl_bridge::push_table(st->lua, call, encode_story_playback(st->lua, call, st->ext->playback_state()));
    return true;
}

static bool lua_story_on_native_vn_command(ArkLuaCallContext* call, const char* caller_mod_id,
                                           const ArkValue* args, size_t argc, void* ud) {
    auto* st = static_cast<BridgeState*>(ud);
    std::string_view filter = "*";
    size_t fn_idx = 0;
    if (args && argc >= 1 && args[0].type == ARK_VAL_STRING && args[0].str_val.data) {
        filter = std::string_view(args[0].str_val.data, args[0].str_val.length);
        fn_idx = 1;
    }
    ArkLuaCallbackRef transient = ARK_INVALID_LUA_CALLBACK_REF;
    if (!idl_bridge::check_fn_arg(st->lua, call, args, argc, fn_idx, transient)) return false;
    if (!st->ext) { idl_bridge::push_int(st->lua, call, 0); return true; }

    const ArkLuaCallbackRef retained = st->lua->lua_retain_callback(st->ctx, call, transient);
    if (retained == ARK_INVALID_LUA_CALLBACK_REF) { idl_bridge::push_int(st->lua, call, 0); return true; }
    const uint64_t h = st->ext->register_native_vn_command_interceptor_lua(
        caller_mod_id ? caller_mod_id : "", std::string(filter), retained);
    if (h == 0 && st->lua->lua_release_callback) st->lua->lua_release_callback(st->ctx, retained);
    idl_bridge::push_int(st->lua, call, static_cast<int64_t>(h));
    return true;
}

namespace {

bool story_play_active_root(uint64_t* out_root, void* ud) {
    auto* st = static_cast<BridgeState*>(ud);
    if (!st || !st->ext || !st->ext->is_vn_active()) return false;
    if (out_root) *out_root = st->ext->vn_root_handle();
    return true;
}

bool story_play_read(ArkLuaCallContext* call, const char* member, const char* key, void* ud) {
    auto* st = static_cast<BridgeState*>(ud);
    if (!st || !st->ext || !member || !key || std::string_view(member) != "Playback") return false;
    const auto pb = st->ext->playback_state();
    const std::string_view k(key);
    if (k == "active")           { idl_bridge::push_bool(st->lua, call, pb.active); return true; }
    if (k == "entry_id")         { idl_bridge::push_str(st->lua, call, pb.entry_id); return true; }
    if (k == "script_path")      { idl_bridge::push_str(st->lua, call, pb.script_path); return true; }
    if (k == "segment_index")    { idl_bridge::push_int(st->lua, call, pb.segment_index); return true; }
    if (k == "segment_count")    { idl_bridge::push_int(st->lua, call, pb.segment_count); return true; }
    if (k == "speaker")          { idl_bridge::push_str(st->lua, call, pb.speaker); return true; }
    if (k == "text")             { idl_bridge::push_str(st->lua, call, pb.text); return true; }
    if (k == "background")       { idl_bridge::push_str(st->lua, call, pb.background); return true; }
    if (k == "bgm")              { idl_bridge::push_str(st->lua, call, pb.bgm); return true; }
    if (k == "character_sprite") { idl_bridge::push_str(st->lua, call, pb.character_sprite); return true; }
    if (k == "completed")        { idl_bridge::push_bool(st->lua, call, pb.completed); return true; }
    if (k == "waiting_choice")   { idl_bridge::push_bool(st->lua, call, pb.waiting_choice); return true; }
    if (k == "native_vn_active") { idl_bridge::push_bool(st->lua, call, pb.native_vn_active); return true; }
    return false;
}

bool story_browser_active_root(uint64_t* out_root, void* ud) {
    auto* st = static_cast<BridgeState*>(ud);
    if (!st || !st->ext || !st->ext->is_browser_active()) return false;
    if (out_root) *out_root = st->ext->browser_root_handle();
    return true;
}

bool story_browser_read(ArkLuaCallContext* call, const char* member, const char* key, void* ud) {
    auto* st = static_cast<BridgeState*>(ud);
    if (!st || !st->ext || !member || !key) return false;
    const std::string_view m(member), k(key);
    if (m == "Selection") {
        const auto bs = st->ext->browser_state();
        if (k == "active")   { idl_bridge::push_bool(st->lua, call, bs.active); return true; }
        if (k == "route_id") { idl_bridge::push_str(st->lua, call, bs.route_id); return true; }
        if (k == "act_id")   { idl_bridge::push_str(st->lua, call, bs.act_id); return true; }
        if (k == "entry_id") { idl_bridge::push_str(st->lua, call, bs.entry_id); return true; }
    } else if (m == "List") {
        if (k == "route_count") { idl_bridge::push_int(st->lua, call, static_cast<int64_t>(st->ext->list_routes().size())); return true; }
        if (k == "act_count")   { idl_bridge::push_int(st->lua, call, static_cast<int64_t>(st->ext->list_acts().size())); return true; }
        if (k == "entry_count") { idl_bridge::push_int(st->lua, call, static_cast<int64_t>(st->ext->list_entries().size())); return true; }
    }
    return false;
}

bool story_script_hook_push(ArkLuaCallContext* call, const void* payload_data, void* ud) {
    auto* st = static_cast<BridgeState*>(ud);
    if (!st || !st->lua || !payload_data) return false;
    idl_bridge::push_table(st->lua, call, encode_story_script_hook_ctx(st->lua, call, *static_cast<const StoryScriptHookContext*>(payload_data)));
    return true;
}

void story_script_hook_apply_modify(ArkLuaCallContext* call, const ArkValue* result,
                                    ArkLuaTableHandle input_table, void* payload_data, void* ud) {
    auto* st = static_cast<BridgeState*>(ud);
    if (!st || !st->lua || !payload_data) return;
    auto* ctx = static_cast<StoryScriptHookContext*>(payload_data);
    const ArkLuaTableHandle tbl = (result && result->type == ARK_VAL_TABLE) ? result->table_handle : input_table;
    if (tbl == ARK_INVALID_LUA_TABLE_HANDLE) return;
    (void)idl_bridge::field_string_opt(st->lua, call, tbl, "speaker", ctx->speaker);
    (void)idl_bridge::field_string_opt(st->lua, call, tbl, "text", ctx->text);
    (void)idl_bridge::field_string_opt(st->lua, call, tbl, "background", ctx->background);
    (void)idl_bridge::field_string_opt(st->lua, call, tbl, "bgm", ctx->bgm);
    ArkValue skip_val{};
    if (st->lua->lua_table_get_field(call, tbl, "skip_segment", &skip_val) && skip_val.type == ARK_VAL_BOOL) {
        ctx->skip_segment = skip_val.bool_val;
    }
}

} // namespace

void push_story_playback_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const StoryPlaybackState& pb) {
    if (!call || !lua) return;
    idl_bridge::push_table(lua, call, encode_story_playback(lua, call, pb));
}

void push_story_command_ctx_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const StoryCommandContext& ctx) {
    if (!call || !lua) return;
    idl_bridge::push_table(lua, call, encode_story_command_ctx(lua, call, ctx));
}

void apply_story_command_result(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua,
                                const ArkValue& val, StoryPlaybackState* pb) {
    if (!call || !lua || !pb || val.type != ARK_VAL_TABLE) return;
    (void)idl_bridge::field_string_opt(lua, call, val.table_handle, "speaker", pb->speaker);
    (void)idl_bridge::field_string_opt(lua, call, val.table_handle, "text", pb->text);
    (void)idl_bridge::field_string_opt(lua, call, val.table_handle, "background", pb->background);
    (void)idl_bridge::field_string_opt(lua, call, val.table_handle, "bgm", pb->bgm);
}

void push_native_vn_inv_arg(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua, const NativeVnCommandInvocation& inv) {
    if (!call || !lua) return;
    idl_bridge::push_table(lua, call, encode_native_vn_inv(lua, call, inv));
}

void apply_native_vn_inv_result(ArkLuaCallContext* call, const ArkHostLuaBridgeAPI* lua,
                                const ArkValue& val, NativeVnCommandInvocation& inv) {
    if (!call || !lua) return;
    if (val.type == ARK_VAL_TABLE) {
        std::string ov;
        if (idl_bridge::field_string_opt(lua, call, val.table_handle, "override_text", ov)) inv.override_text = std::move(ov);
    } else if (val.type == ARK_VAL_STRING && val.str_val.data) {
        inv.override_text = std::string(val.str_val.data, val.str_val.length);
    }
}

bool register_story_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua, StandaloneStoryExtension* ext) {
    if (!ctx || !lua || !ext || !lua->register_lua_namespace) return false;
    g_bridge = BridgeState{ctx, lua, ext};
    if (lua->register_lua_hook_payload) {
        const ArkNativeLuaHookPayloadSpec hspec{"story_script", &story_script_hook_push, &story_script_hook_apply_modify, nullptr, &g_bridge};
        (void)lua->register_lua_hook_payload(ctx, &hspec);
    }
    if (lua->register_lua_scene_role) {
        const ArkNativeLuaSceneRoleSpec play_role{"StoryPlay", true, {0, 0, 0, 0, 0, 0, 0}, &story_play_active_root, &story_play_read, nullptr, &g_bridge};
        const ArkNativeLuaSceneRoleSpec browser_role{"StoryBrowser", false, {0, 0, 0, 0, 0, 0, 0}, &story_browser_active_root, &story_browser_read, nullptr, &g_bridge};
        (void)lua->register_lua_scene_role(ctx, &play_role);
        (void)lua->register_lua_scene_role(ctx, &browser_role);
    }
    return idl_register_story(ctx, lua);
}

void unregister_story_lua_bridge(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {
    if (ctx && lua) {
        idl_unregister_story(ctx, lua);
        if (lua->unregister_lua_scene_role) {
            (void)lua->unregister_lua_scene_role(ctx, "StoryPlay");
            (void)lua->unregister_lua_scene_role(ctx, "StoryBrowser");
        }
        if (lua->unregister_lua_hook_payload) (void)lua->unregister_lua_hook_payload(ctx, "story_script");
    }
    g_bridge = {};
}

} // namespace ark_story_ext
