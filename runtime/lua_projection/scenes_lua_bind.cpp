#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_json_codec.hpp"

#include "gameplay_service/gameplay_port.hpp"
#include "host/vfs_cache_port.hpp"
#include "host/registry_port.hpp"
#include "song_select_service/song_select_service.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/tween_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/json.hpp"
#include "generated/scenes_lua_deps.generated.hpp"

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::check_handle;
using lua_bind::get_host;
using lua_bind::scene_api_name;

namespace {

int push_sv(lua_State* L, std::string_view s) { lua_pushlstring(L, s.data(), s.size()); return 1; }
int push_i(lua_State* L, lua_Integer v)       { lua_pushinteger(L, v); return 1; }
int push_b(lua_State* L, bool v)              { lua_pushboolean(L, v ? 1 : 0); return 1; }
int fail_nil(lua_State* L, std::string_view m) { lua_pushnil(L); lua_pushlstring(L, m.data(), m.size()); return 2; }

std::string qualify_scene_type_id(const std::string& mod_id, const char* raw_id) {
    std::string id(raw_id);
    if (id.find(':') == std::string::npos && !mod_id.empty()) id = mod_id + ":" + id;
    return id;
}

ArkNodeHandle fallback_active_root(const LuaScriptHost* host, std::string_view role) {
    if (!host) return kInvalidNodeHandle;
    if (role == "GameScene") {
        auto* game = scenes_ports(host).gameplay;
        return (game && game->is_active()) ? game->scene_handle() : kInvalidNodeHandle;
    }
    if (role == "SongSelect" || role == "PackSelect") {
        auto* ss = scenes_ports(host).song_select_service;
        return (ss && ss->is_scene_active()) ? ss->get_layer_handle("root") : kInvalidNodeHandle;
    }
    if (role == "Results") {
        auto* ss = scenes_ports(host).song_select_service;
        return (ss && ss->is_results_active()) ? ss->results_root_handle() : kInvalidNodeHandle;
    }
    return kInvalidNodeHandle;
}

bool is_scene_handle_alive_impl(const LuaScriptHost* host,
                                std::string_view role,
                                ArkNodeHandle bound_root) {
    if (!host || role.empty()) return false;
    auto* game = scenes_ports(host).gameplay;
    auto* ss = scenes_ports(host).song_select_service;
    auto* ui = scenes_ports(host).ui_bridge;

    if (bound_root == kInvalidNodeHandle) {
        if (host->scenes().has_primary_role(role)) return true;
        if (role == "GameScene" && game && game->is_active()) return true;
        if ((role == "SongSelect" || role == "PackSelect") && ss && ss->is_scene_active()) return true;
        if (role == "Results" && ss && ss->is_results_active()) return true;
        return false;
    }
    if (const auto* active_custom = host->scenes().find_active_custom(bound_root)) {
        return active_custom->alive && active_custom->type_id == role && (!ui || ui->is_valid(bound_root));
    }
    if (ui && !ui->is_valid(bound_root)) return false;
    if (role == "GameScene" && game && (!game->is_active() || game->scene_handle() != bound_root)) return false;
    if ((role == "SongSelect" || role == "PackSelect") && ss && ss->is_scene_active()) {
        const auto active_root = ss->get_layer_handle("root");
        if (active_root != kInvalidNodeHandle && active_root != bound_root) return false;
    }
    if (role == "Results" && ss && ss->is_results_active()) {
        const auto active_root = ss->results_root_handle();
        if (active_root != kInvalidNodeHandle && active_root != bound_root) return false;
    }
    if (host->scenes().has_primary_entry(role, bound_root)) return true;
    if (host->scenes().has_primary_role(role)) return false;
    return fallback_active_root(host, role) == bound_root;
}

bool is_bound_scene_alive(LuaScriptHost* host, std::string_view role, ArkNodeHandle bound_root) {
    return host && host->is_scene_handle_alive(role, bound_root);
}

void push_primary_scene_info(lua_State* L, std::string_view role, ArkNodeHandle root, bool valid) {
    lua_createtable(L, 0, 4);
    lua_bind::set_string_field(L, "name", role);
    lua_pushinteger(L, static_cast<lua_Integer>(root));
    lua_setfield(L, -2, "root");
    lua_pushboolean(L, valid ? 1 : 0);
    lua_setfield(L, -2, "valid");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "custom");
}

int lua_custom_scene_readonly_write(lua_State* L) {
    return luaL_error(L, "assign to a custom scene object's property");
}

int lua_custom_scene_root_read(lua_State* L) {
    auto* host = get_host(L);
    const std::string_view name = lua_tostring(L, lua_upvalueindex(1));
    const auto bound_root = static_cast<ArkNodeHandle>(lua_tointeger(L, lua_upvalueindex(3)));
    const std::string_view key = luaL_checkstring(L, 2);

    if (key == "valid") return push_b(L, is_bound_scene_alive(host, name, bound_root));
    if (key == "custom") return push_b(L, true);
    if (key == "root" || key == "Root") {
        if (bound_root != kInvalidNodeHandle && is_bound_scene_alive(host, name, bound_root)) {
            return push_i(L, static_cast<lua_Integer>(bound_root));
        }
        lua_pushnil(L);
        return 1;
    }
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(2));
    return 1;
}

bool can_edit(const ActiveCustomScene* scene) {
    return scene && scene->alive && scene->vm && scene->vm->owner->active() &&
           (core::same_owner(scene->vm->owner) || (scene->opener && core::same_owner(scene->opener->owner)));
}

int lua_custom_scene_object_read(lua_State* L) {
    auto* host = get_host(L);
    const auto bound_root = static_cast<ArkNodeHandle>(lua_tointeger(L, lua_upvalueindex(1)));
    const char* obj_name = lua_tostring(L, lua_upvalueindex(2));
    const std::string_view key = luaL_checkstring(L, 2);

    const auto* inst = (host && bound_root != kInvalidNodeHandle) ? host->scenes().find_active_custom(bound_root) : nullptr;
    const bool alive = inst && inst->alive && (!scenes_ports(host).ui_bridge || scenes_ports(host).ui_bridge->is_valid(bound_root));
    if (key == "valid") return push_b(L, alive);
    if (!alive || !obj_name || inst->objects_state_ref == LUA_NOREF) { lua_pushnil(L); return 1; }
    if (inst->vm != host->vm_token()) {
        core::json::JsonVal copied;
        {
            LuaScriptHost::ScopedVm selected(*host, inst->vm);
            auto read = [&](lua_State* owner) {
                lua_rawgeti(owner, LUA_REGISTRYINDEX, inst->objects_state_ref);
                lua_getfield(owner, -1, obj_name);
                if (!lua_istable(owner, -1)) return;
                lua_pushlstring(owner, key.data(), key.size());
                lua_rawget(owner, -2);
                std::string serialized;
                if (lua_bind::encode_json(owner, -1, serialized)) {
                    (void)core::json::MiniJsonParser(serialized).parse(copied);
                }
            };
            (void)lua_bind::protected_invoke(selected.state(), read);
        }
        if (!lua_checkstack(L, lua_bind::kJsonDecodeStackSlots)) { lua_pushnil(L); return 1; }
        lua_bind::push_json(L, copied, true);
        return 1;
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, inst->objects_state_ref);
    lua_getfield(L, -1, obj_name);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); lua_pushnil(L); return 1; }
    lua_pushvalue(L, 2);
    lua_rawget(L, -2);
    lua_replace(L, -3);
    lua_pop(L, 1);
    return 1;
}

int lua_custom_scene_object_write(lua_State* L) {
    auto* host = get_host(L);
    const auto bound_root = static_cast<ArkNodeHandle>(lua_tointeger(L, lua_upvalueindex(1)));
    const char* obj_name = lua_tostring(L, lua_upvalueindex(2));
    const char* key = luaL_checkstring(L, 2);
    if (std::string_view(key) == "valid") return luaL_error(L, "scene object property 'valid' is read-only");
    const auto* inst = (host && bound_root != kInvalidNodeHandle) ? host->scenes().find_active_custom(bound_root) : nullptr;
    const bool alive = inst && inst->alive && (!scenes_ports(host).ui_bridge || scenes_ports(host).ui_bridge->is_valid(bound_root));
    if (!alive || !obj_name) {
        return luaL_error(L, "stale scene handle: cannot write '%s' on retired custom scene (root=%I)",
                          key, static_cast<lua_Integer>(bound_root));
    }
    if (inst->objects_state_ref == LUA_NOREF) return luaL_error(L, "custom scene object '%s' state is unavailable", obj_name);
    if (!can_edit(inst)) return luaL_error(L, "scene property requires the owner or opener");
    if (inst->vm != host->vm_token()) {
        bool written = false;
        {
            // Encode on the caller's stack before selecting the owner's VM.
            std::string serialized;
            core::json::JsonVal copied;
            if (lua_bind::encode_json(L, 3, serialized) && core::json::MiniJsonParser(serialized).parse(copied)) {
                LuaScriptHost::ScopedVm selected(*host, inst->vm);
                auto write = [&](lua_State* owner) {
                    luaL_checkstack(owner, lua_bind::kJsonDecodeStackSlots, "scene property nesting");
                    lua_rawgeti(owner, LUA_REGISTRYINDEX, inst->objects_state_ref);
                    lua_getfield(owner, -1, obj_name);
                    if (!lua_istable(owner, -1)) return;
                    lua_pushstring(owner, key);
                    lua_bind::push_json(owner, copied, true);
                    lua_rawset(owner, -3);
                    written = true;
                };
                (void)lua_bind::protected_invoke(selected.state(), write);
            }
        }
        if (written) return 0;
        return luaL_error(L, "scene property '%s' could not be transferred to its owner", key);
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, inst->objects_state_ref);
    lua_getfield(L, -1, obj_name);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); return luaL_error(L, "custom scene object '%s' is undefined", obj_name); }
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    lua_rawset(L, -3);
    lua_pop(L, 2);
    return 0;
}

void push_custom_scene_proxy_table_impl(LuaScriptHost* host, lua_State* L,
                                        std::string_view type_id, ArkNodeHandle root) {
    lua_newtable(L);
    const int properties = lua_gettop(L);
    lua_bind::set_string_field(L, "name", type_id);
    if (host) {
        if (const auto* spec = host->scenes().find_custom_type(type_id)) {
            for (const auto& obj_name : spec->object_names) {
                lua_newtable(L);
                lua_newtable(L);
                for (const auto& [mf, fn] : std::initializer_list<std::pair<const char*, lua_CFunction>>{
                         {"__index", lua_custom_scene_object_read}, {"__newindex", lua_custom_scene_object_write}}) {
                    lua_pushinteger(L, static_cast<lua_Integer>(root));
                    lua_pushlstring(L, obj_name.data(), obj_name.size());
                    lua_pushcclosure(L, fn, 2);
                    lua_setfield(L, -2, mf);
                }
                lua_pushstring(L, lua_bind::kReadOnlyProxyMetaTag);
                lua_setfield(L, -2, "__metatable");
                lua_setmetatable(L, -2);
                lua_setfield(L, -2, obj_name.c_str());
            }
        }
    }
    lua_newtable(L);
    lua_newtable(L);
    lua_pushlstring(L, type_id.data(), type_id.size());
    lua_pushvalue(L, properties);
    lua_pushinteger(L, static_cast<lua_Integer>(root));
    lua_pushcclosure(L, lua_custom_scene_root_read, 3);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, lua_custom_scene_readonly_write);
    lua_setfield(L, -2, "__newindex");
    lua_pushstring(L, lua_bind::kReadOnlyProxyMetaTag);
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
    lua_remove(L, properties);
}

bool close_custom_scene_internal_impl(LuaScriptHost* host, ArkNodeHandle root) {
    if (!host) return false;
    const auto* existing = host->scenes().begin_close(root);
    if (!existing) return false;
    const std::string owner = existing->owner_mod_id;
    LuaScriptHost::ScopedVm selected(*host, existing->vm);
    const std::string type_id = existing->type_id;
    const bool was_pushed = existing->was_pushed;
    const int state_ref = existing->objects_state_ref;
    const bool was_alive = existing->alive;
    const auto* spec = host->scenes().find_custom_type(type_id);
    const int on_exit_ref = spec ? spec->on_exit_ref : LUA_NOREF;

    lua_State* L_ = selected.state();
    if (L_ && was_alive && on_exit_ref != LUA_NOREF) {
        LuaScriptHost::ScopedModExecution exec(host, owner, "lua.custom_scene.on_exit");
        std::string error;
        host->reset_watchdog();
        if (!lua_bind::protected_invoke(L_, [&](lua_State* state) {
                lua_rawgeti(state, LUA_REGISTRYINDEX, on_exit_ref);
                push_custom_scene_proxy_table_impl(host, state, type_id, root);
                lua_call(state, 1, 0);
            }, &error)) {
            exec.mark_error();
            host->log(ARK_LOG_ERROR, "custom scene on_exit error (" + type_id + "): " + error);
        }
    }
    (void)host->scenes().take_active_custom(root);
    host->scenes().erase_primary_by_root(root);
    host->dispatch_scene_exit(type_id, root);
    if (L_ && state_ref != LUA_NOREF && state_ref != LUA_REFNIL) luaL_unref(L_, LUA_REGISTRYINDEX, state_ref);
    if (auto* scenes = scenes_ports(host).scene_lifecycle) {
        (void)scenes->dismiss_custom_scene(root, was_pushed);
    } else if (auto* ui = scenes_ports(host).ui_bridge) {
        if (void* scene_ptr = ui->owner_scene_of(root)) {
            if (auto* fx = scenes_ports(host).tween) fx->cancel_for_scene(scene_ptr);
            ui->cleanup_scene(scene_ptr, true);
        }
    }
    return true;
}

const char* native_transition_phase_name(NativeTransitionPhase p) noexcept {
    switch (p) {
        case NativeTransitionPhase::Idle:     return "idle";
        case NativeTransitionPhase::Closing:  return "closing";
        case NativeTransitionPhase::Midpoint: return "midpoint";
        case NativeTransitionPhase::Opening:  return "opening";
        case NativeTransitionPhase::Custom:   return "custom";
    }
    return "idle";
}

const char* scene_role_name(std::string_view name) noexcept {
    if (name == "TopBar") return "embedded";
    if (name == "PauseLayer" || name == "SettingsLayerV2" || name == "PartnerSelectDialog" ||
        name == "HiddenSongIntroLayer" || name == "FinaleSongIntroLayer" ||
        name == "KonzetsuChallengeHubLayer" || name == "KonzetsuSongIntroLayer" ||
        name == "KonzetsuChallengeDialog") {
        return "overlay";
    }
    return "main";
}

void read_string_or_list_field(lua_State* L, int idx, const char* key, std::vector<std::string>& out) {
    lua_getfield(L, idx, key);
    if (lua_type(L, -1) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, -1, &len);
        if (s && len > 0) out.emplace_back(s, len);
    } else if (lua_istable(L, -1)) {
        const lua_Integer n = std::min<lua_Integer>(static_cast<lua_Integer>(lua_rawlen(L, -1)), 64);
        out.reserve(out.size() + static_cast<size_t>(n));
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(L, -1, i);
            if (lua_type(L, -1) == LUA_TSTRING) {
                size_t len = 0;
                const char* s = lua_tolstring(L, -1, &len);
                if (s && len > 0) out.emplace_back(s, len);
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

void push_string_array(lua_State* L, const std::vector<std::string>& items) {
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); ++i) {
        lua_pushlstring(L, items[i].data(), items[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}

void push_return_route_info(lua_State* L, const ReturnRouteInfo& info) {
    lua_createtable(L, 0, 9);
    lua_pushinteger(L, static_cast<lua_Integer>(info.id));
    lua_setfield(L, -2, "id");
    lua_bind::set_string_field(L, "owner_mod_id", info.owner_mod_id);
    push_string_array(L, info.spec.intercept_targets);
    lua_setfield(L, -2, "intercept");
    push_string_array(L, info.spec.from_scenes);
    lua_setfield(L, -2, "from");
    push_string_array(L, info.spec.keep_across);
    lua_setfield(L, -2, "keep_across");
    lua_bind::set_string_field(L, "target", info.spec.target_scene);
    lua_bind::set_string_field(L, "transition", info.spec.use_shutter ? "shutter" : "none");
    lua_pushinteger(L, info.spec.shutter_style);
    lua_setfield(L, -2, "shutter_style");
    lua_pushboolean(L, info.spec.once ? 1 : 0);
    lua_setfield(L, -2, "once");
    lua_pushboolean(L, info.spec.defer_redirect ? 1 : 0);
    lua_setfield(L, -2, "deferred");
}

RedirectSceneResult construct_custom_scene_for_redirect(LuaScriptHost* host,
                                                        const ReturnRouteInfo& route,
                                                        std::string_view /*intercepted_scene*/) {
    RedirectSceneResult result{};
    if (!host) return result;
    const auto* spec = host->scenes().find_custom_type(route.spec.target_scene);
    if (!spec) return result;
    const std::string type_id = spec->id;
    const std::string owner_mod_id = spec->owner_mod_id;
    const auto owner_vm = spec->vm;
    if (!owner_vm || !owner_vm->owner || !owner_vm->owner->active()) return result;
    const auto object_names = spec->object_names;
    const int defaults_ref = spec->objects_defaults_ref;
    const int on_create_ref = spec->on_create_ref;
    const int on_enter_ref = spec->on_enter_ref;

    core::json::JsonVal params;
    bool has_params = false;
    if (!route.spec.params_json.empty()) {
        if (auto parsed = core::json::parse(route.spec.params_json)) {
            params = std::move(*parsed);
            has_params = true;
        }
    }

    auto* scenes = scenes_ports(host).scene_lifecycle;
    void* native_scene = nullptr;
    ArkNodeHandle root = kInvalidNodeHandle;
    if (scenes) {
        std::string err;
        root = scenes->create_custom_scene_detached(type_id, &native_scene, &err);
    } else if (auto* ui = scenes_ports(host).ui_bridge) {
        const uint64_t seq = host->scenes().allocate_custom_scene_seq();
        native_scene = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4B540000ull + (seq << 8)));
        root = ui->register_scene_root(native_scene, type_id);
    }
    if (root == kInvalidNodeHandle) return result;

    const auto still_open = [&] {
        const auto* current = host->scenes().find_active_custom(root);
        return current && current->alive && !current->closing && current->vm == owner_vm &&
               owner_vm->owner->active();
    };

    bool registered = false;
    bool initialized = false;
    {
        LuaScriptHost::ScopedVm selected(*host, owner_vm);
        if (selected.state()) {
            LuaScriptHost::ScopedModExecution exec(host, owner_mod_id, "lua.custom_scene.redirect");
            auto run_init = [&](lua_State* st) {
                luaL_checkstack(st, lua_bind::kJsonDecodeStackSlots, "redirect scene parameters nesting");
                lua_newtable(st);
                const int state_tbl = lua_gettop(st);
                if (defaults_ref != LUA_NOREF) {
                    lua_rawgeti(st, LUA_REGISTRYINDEX, defaults_ref);
                    const int def_tbl = lua_gettop(st);
                    for (const auto& obj_name : object_names) {
                        lua_newtable(st);
                        const int dst_obj = lua_gettop(st);
                        lua_getfield(st, def_tbl, obj_name.c_str());
                        if (lua_istable(st, -1)) {
                            lua_pushnil(st);
                            while (lua_next(st, -2) != 0) {
                                lua_pushvalue(st, -2);
                                lua_insert(st, -2);
                                lua_rawset(st, dst_obj);
                            }
                        }
                        lua_pop(st, 1);
                        lua_setfield(st, state_tbl, obj_name.c_str());
                    }
                    lua_pop(st, 1);
                } else {
                    for (const auto& obj_name : object_names) {
                        lua_newtable(st);
                        lua_setfield(st, state_tbl, obj_name.c_str());
                    }
                }
                const int objects_state_ref = luaL_ref(st, LUA_REGISTRYINDEX);
                if (!host->scenes().register_active_custom(LuaScriptHost::ActiveCustomScene{
                        root, type_id, owner_mod_id, false, true, owner_vm, objects_state_ref, owner_vm})) {
                    luaL_unref(st, LUA_REGISTRYINDEX, objects_state_ref);
                    return;
                }
                registered = true;
                host->scenes().push_primary_scene(type_id, root);

                auto invoke_lifecycle = [&](int fn_ref, const char* stage) {
                    if (fn_ref == LUA_NOREF || !still_open()) return;
                    lua_rawgeti(st, LUA_REGISTRYINDEX, fn_ref);
                    host->push_custom_scene_proxy(st, type_id, root);
                    if (has_params) lua_bind::push_json(st, params, true);
                    else lua_pushnil(st);
                    host->reset_watchdog();
                    if (lua_pcall(st, 2, 0, 0) != LUA_OK) {
                        const char* err = lua_tostring(st, -1);
                        host->log(ARK_LOG_ERROR,
                                  std::string("redirect custom scene ") + stage + " error (" + type_id + "): " +
                                      (err ? err : "error"));
                        lua_pop(st, 1);
                    }
                };
                invoke_lifecycle(on_create_ref, "on_create");
                if (still_open()) host->dispatch_scene_init(type_id, root);
                invoke_lifecycle(on_enter_ref, "on_enter");
                if (still_open()) host->dispatch_scene_enter(type_id, root);
            };
            initialized = lua_bind::protected_invoke(selected.state(), run_init);
            if (!initialized) exec.mark_error();
        }
    }

    if (!registered || !initialized || !still_open()) {
        if (registered) (void)host->close_custom_scene(root);
        else if (scenes) (void)scenes->dismiss_custom_scene(root, false);
        return {};
    }

    result.native_scene = native_scene;
    result.root = root;
    result.scene_name = type_id;
    return result;
}

} // namespace

int lua_scenes_of(lua_State* L) {
    auto* host = get_host(L);
    const ArkNodeHandle root = check_handle(L, 1);
    if (!host || root == kInvalidNodeHandle) { lua_pushnil(L); return 1; }
    if (const auto* active_custom = host->scenes().find_active_custom(root)) {
        if (!is_bound_scene_alive(host, active_custom->type_id, root)) { lua_pushnil(L); return 1; }
        host->push_custom_scene_proxy(L, active_custom->type_id, root);
        return 1;
    }
    std::string role = host->scenes().latest_role_for_root(root).value_or(std::string{});
    for (const char* cand : {"GameScene", "SongSelect", "Results"}) {
        if (role.empty() && fallback_active_root(host, cand) == root) role = cand;
    }
    if (role.empty() || !is_bound_scene_alive(host, role, root)) { lua_pushnil(L); return 1; }
    push_primary_scene_info(L, role, root, true);
    return 1;
}

int lua_scenes_current(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushnil(L); return 1; }
    if (const auto top = host->scenes().top_primary_scene(); top && is_bound_scene_alive(host, top->first, top->second)) {
        if (host->scenes().is_active_custom(top->second)) host->push_custom_scene_proxy(L, top->first, top->second);
        else push_primary_scene_info(L, top->first, top->second, true);
        return 1;
    }
    if (const auto root = fallback_active_root(host, "GameScene");
        root != kInvalidNodeHandle && is_bound_scene_alive(host, "GameScene", root)) {
        push_primary_scene_info(L, "GameScene", root, true);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

int lua_scenes_list(lua_State* L) {
    auto* host = get_host(L);
    lua_newtable(L);
    if (!host) return 1;
    int idx = 1;
    for (const auto& [role, root] : host->scenes().snapshot_primary_scenes()) {
        lua_createtable(L, 0, 4);
        lua_bind::set_string_field(L, "name", role);
        lua_pushinteger(L, static_cast<lua_Integer>(root));                  lua_setfield(L, -2, "root");
        lua_pushboolean(L, is_bound_scene_alive(host, role, root) ? 1 : 0); lua_setfield(L, -2, "valid");
        lua_pushboolean(L, host->scenes().is_active_custom(root) ? 1 : 0);  lua_setfield(L, -2, "custom");
        lua_rawseti(L, -2, idx++);
    }
    return 1;
}

int lua_scenes_register_type(lua_State* L) {
    auto* host = get_host(L);
    const std::string& mod_id = caller_mod_id(L);
    const char* local_name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    if (!host || mod_id.empty()) return fail_nil(L, "active mod context required");
    std::string qual_err;
    const auto qualified = qualify_registry_id(mod_id, local_name, false, &qual_err);
    if (!qualified) return fail_nil(L, qual_err);
    if (host->scenes().has_custom_type(*qualified)) return fail_nil(L, "custom scene type already registered");

    LuaScriptHost::CustomSceneTypeSpec spec;
    spec.id = *qualified;
    spec.owner_mod_id = mod_id;
    spec.vm = host->vm_token();
    if (!host->track_custom_scene(mod_id)) return fail_nil(L, "retired scene owner");
    spec.description = lua_bind::string_field(L, 2, "description");

    lua_getfield(L, 2, "objects");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        while (lua_next(L, -2) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_istable(L, -1)) {
                const std::string_view obj_name = lua_tostring(L, -2);
                if (!obj_name.empty() && obj_name != "name" && obj_name != "Name" &&
                    obj_name != "root" && obj_name != "Root" && obj_name != "valid" && obj_name != "custom") {
                    spec.object_names.emplace_back(obj_name);
                }
            }
            lua_pop(L, 1);
        }
        std::sort(spec.object_names.begin(), spec.object_names.end());
        spec.objects_defaults_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    } else {
        lua_pop(L, 1);
    }

    auto capture_fn = [&](const char* field, int& out_ref) {
        lua_getfield(L, 2, field);
        if (lua_isfunction(L, -1)) out_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        else lua_pop(L, 1);
    };
    capture_fn("on_create", spec.on_create_ref);
    capture_fn("on_enter", spec.on_enter_ref);
    capture_fn("on_exit", spec.on_exit_ref);
    capture_fn("on_update", spec.on_update_ref);

    if (auto* reg = scenes_ports(host).registry) {
        TypeDescriptor td;
        td.description = spec.description.empty() ? ("Mod-owned scene " + spec.id) : spec.description;
        td.access_tier = AccessTier::Standard;
        std::string obj_csv;
        for (size_t i = 0; i < spec.object_names.size(); ++i) {
            if (i > 0) obj_csv.push_back(',');
            obj_csv.append(spec.object_names[i]);
        }
        td.attributes["objects"] = std::move(obj_csv);
        std::string reg_err;
        if (!reg->register_descriptor(spec.owner_mod_id, "scene", spec.id, std::move(td), &reg_err)) {
            host->release_custom_scene_type_refs(spec);
            return fail_nil(L, reg_err);
        }
    }
    if (!host->scenes().register_custom_type(std::move(spec))) {
        if (auto* reg = scenes_ports(host).registry) reg->unregister_descriptor("scene", *qualified, mod_id);
        host->release_custom_scene_type_refs(spec);
        return fail_nil(L, "could not register scene type");
    }
    return push_sv(L, *qualified);
}

int lua_scenes_unregister_type(lua_State* L) {
    auto* host = get_host(L);
    const std::string& mod_id = caller_mod_id(L);
    const char* raw_id = luaL_checkstring(L, 1);
    if (!host || mod_id.empty()) return push_b(L, false);
    const std::string id = qualify_scene_type_id(mod_id, raw_id);
    const auto* spec = host->scenes().find_custom_type(id);
    if (!spec || !spec->vm || !core::same_owner(spec->vm->owner)) return push_b(L, false);
    for (const auto root : host->scenes().active_custom_roots_for_type(id)) host->close_custom_scene(root);
    (void)host->scenes().unregister_custom_type(host->vm_state(), id, mod_id);
    if (auto* reg = scenes_ports(host).registry) reg->unregister_descriptor("scene", id, mod_id);
    return push_b(L, true);
}

int lua_scenes_list_types(lua_State* L) {
    auto* host = get_host(L);
    lua_newtable(L);
    if (!host) return 1;
    int idx = 1;
    for (const auto& id : host->scenes().list_custom_type_ids_sorted()) {
        const auto* spec = host->scenes().find_custom_type(id);
        if (!spec) continue;
        lua_createtable(L, 0, 4);
        lua_bind::set_string_field(L, "id", spec->id);
        lua_bind::set_string_field(L, "owner_mod_id", spec->owner_mod_id);
        lua_bind::set_string_field(L, "description", spec->description);
        lua_createtable(L, static_cast<int>(spec->object_names.size()), 0);
        for (size_t i = 0; i < spec->object_names.size(); ++i) {
            lua_pushlstring(L, spec->object_names[i].data(), spec->object_names[i].size());
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        lua_setfield(L, -2, "objects");
        lua_rawseti(L, -2, idx++);
    }
    return 1;
}

int lua_scenes_open(lua_State* L) {
    auto* host = get_host(L);
    const char* raw_id = luaL_checkstring(L, 1);
    const bool has_params = !lua_isnoneornil(L, 2);
    bool push_mode = true;
    bool use_shutter = false;
    int32_t shutter_style = 0;
    if (lua_type(L, 3) == LUA_TSTRING) {
        push_mode = std::string_view(lua_tostring(L, 3)) != "replace";
    } else if (lua_istable(L, 3)) {
        const std::string mode_str = lua_bind::string_field(L, 3, "mode");
        if (!mode_str.empty()) push_mode = (mode_str != "replace");
        const std::string trans = lua_bind::string_field(L, 3, "transition");
        use_shutter = (trans == "shutter");
        shutter_style = lua_bind::int_field(L, 3, "shutter_style", 0);
        if (use_shutter && mode_str.empty()) push_mode = false;
    }
    if (!host) return fail_nil(L, "LuaScriptHost unavailable");
    const std::string id = qualify_scene_type_id(caller_mod_id(L), raw_id);
    const auto* spec = host->scenes().find_custom_type(id);
    if (!spec) return fail_nil(L, "unknown custom scene type");

    const std::string type_id = spec->id;
    const std::string owner_mod_id = spec->owner_mod_id;
    const auto owner_vm = spec->vm;
    const auto opener = host->vm_token();
    if (!opener || !host->track_custom_scene(caller_mod_id(L))) return fail_nil(L, "retired scene opener");
    if (!owner_vm || !owner_vm->owner->active()) return fail_nil(L, "retired scene owner");
    const auto object_names = spec->object_names;
    const int defaults_ref = spec->objects_defaults_ref;
    const int on_create_ref = spec->on_create_ref;
    const int on_enter_ref = spec->on_enter_ref;

    core::json::JsonVal params;
    if (owner_vm != host->vm_token() && has_params) {
        std::string serialized;
        if (!lua_bind::encode_json(L, 2, serialized) || !core::json::MiniJsonParser(serialized).parse(params)) {
            return fail_nil(L, "cross-mod custom scene parameters must be serializable");
        }
    }

    auto* scenes = scenes_ports(host).scene_lifecycle;
    if (scenes && scenes->is_transitioning()) {
        const auto st = scenes->native_transition_state();
        const bool caller_owns_custom = st.custom_owned && st.custom_owner_mod == caller_mod_id(L);
        if (!caller_owns_custom) {
            return fail_nil(L, "transition_in_progress");
        }
    }

    if (!push_mode && !use_shutter) {
        if (const auto top = host->scenes().top_primary_scene(); top && host->scenes().is_active_custom(top->second)) {
            if (!can_edit(host->scenes().find_active_custom(top->second)) || !host->close_custom_scene(top->second)) {
                return fail_nil(L, "cannot replace another activation's scene");
            }
        }
    }

    ArkNodeHandle root = kInvalidNodeHandle;
    std::string create_err;
    bool using_detached_present = false;
    if (scenes) {
        void* native_scene = nullptr;
        root = scenes->create_custom_scene_detached(type_id, &native_scene, &create_err);
        if (root != kInvalidNodeHandle) {
            using_detached_present = true;
        } else {
            CustomScenePresentOptions popts;
            popts.push_mode = push_mode;
            popts.use_shutter = use_shutter;
            popts.shutter_style = shutter_style;
            root = scenes->create_and_present_custom_scene_ex(type_id, popts, nullptr, &create_err);
        }
    } else if (auto* ui = scenes_ports(host).ui_bridge) {
        const uint64_t seq = host->scenes().allocate_custom_scene_seq();
        root = ui->register_scene_root(reinterpret_cast<void*>(static_cast<uintptr_t>(0x4B540000ull + (seq << 8))), type_id);
    } else {
        root = 0x50000000ull + host->scenes().allocate_custom_scene_seq();
    }
    if (root == kInvalidNodeHandle) {
        return fail_nil(L, create_err.empty() ? "failed to create custom scene instance" : create_err);
    }

    // Creation and event delivery may close the scene or retire either
    // participant. Never deliver another stage to a previous generation.
    const auto still_open = [&] {
        const auto* current = host->scenes().find_active_custom(root);
        return current && current->alive && !current->closing && current->vm == owner_vm &&
               current->opener == opener && owner_vm->owner->active() && opener->owner->active();
    };
    bool registered = false;
    bool present_failed = false;
    std::string present_err;
    auto initialize = [&](lua_State* L, const core::json::JsonVal* serialized_params) {
        lua_newtable(L);
        const int state_tbl = lua_gettop(L);
        if (defaults_ref != LUA_NOREF) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, defaults_ref);
            const int def_tbl = lua_gettop(L);
            for (const auto& obj_name : object_names) {
                lua_newtable(L);
                const int dst_obj = lua_gettop(L);
                lua_getfield(L, def_tbl, obj_name.c_str());
                if (lua_istable(L, -1)) {
                    lua_pushnil(L);
                    while (lua_next(L, -2) != 0) {
                        lua_pushvalue(L, -2);
                        lua_insert(L, -2);
                        lua_rawset(L, dst_obj);
                    }
                }
                lua_pop(L, 1);
                lua_setfield(L, state_tbl, obj_name.c_str());
            }
            lua_pop(L, 1);
        } else {
            for (const auto& obj_name : object_names) { lua_newtable(L); lua_setfield(L, state_tbl, obj_name.c_str()); }
        }
        const int objects_state_ref = luaL_ref(L, LUA_REGISTRYINDEX);

        if (!host->scenes().register_active_custom(LuaScriptHost::ActiveCustomScene{
                root, type_id, owner_mod_id, push_mode, true, owner_vm, objects_state_ref, opener})) {
            luaL_unref(L, LUA_REGISTRYINDEX, objects_state_ref);
            return;
        }
        registered = true;
        host->scenes().push_primary_scene(type_id, root);

        auto invoke_lifecycle = [&](int fn_ref, const char* stage) {
            if (fn_ref == LUA_NOREF || !still_open()) return;
            lua_rawgeti(L, LUA_REGISTRYINDEX, fn_ref);
            host->push_custom_scene_proxy(L, type_id, root);
            if (has_params) {
                if (serialized_params) lua_bind::push_json(L, *serialized_params, true);
                else lua_pushvalue(L, 2);
            } else lua_pushnil(L);
            host->reset_watchdog();
            if (lua_pcall(L, 2, 0, 0) != LUA_OK) {
                const char* err = lua_tostring(L, -1);
                host->log(ARK_LOG_ERROR, std::string("custom scene ") + stage + " error (" + type_id + "): " + (err ? err : "error"));
                lua_pop(L, 1);
            }
        };
        invoke_lifecycle(on_create_ref, "on_create");
        if (still_open()) host->dispatch_scene_init(type_id, root);
        if (using_detached_present && still_open() && scenes) {
            CustomScenePresentOptions popts;
            popts.push_mode = push_mode;
            popts.use_shutter = use_shutter;
            popts.shutter_style = shutter_style;
            if (!scenes->present_custom_scene_detached(root, type_id, popts, &present_err)) {
                present_failed = true;
                return;
            }
        }
        invoke_lifecycle(on_enter_ref, "on_enter");
        if (still_open()) host->dispatch_scene_enter(type_id, root);

    };
    bool initialized = false;
    if (owner_vm == opener) {
        if (lua_checkstack(L, 3)) {
            lua_pushcfunction(L, [](lua_State* state) {
                auto* initialize_scene = static_cast<decltype(initialize)*>(lua_touserdata(state, 1));
                (*initialize_scene)(state, nullptr);
                return 0;
            });
            lua_pushlightuserdata(L, &initialize);
            if (has_params) lua_pushvalue(L, 2);
            initialized = lua_pcall(L, has_params ? 2 : 1, 0, 0) == LUA_OK;
            if (!initialized) lua_pop(L, 1);
        }
    } else {
        LuaScriptHost::ScopedVm selected(*host, owner_vm);
        if (selected.state()) {
            LuaScriptHost::ScopedModExecution exec(host, owner_mod_id, "lua.custom_scene.open");
            auto open = [&](lua_State* owner) {
                luaL_checkstack(owner, lua_bind::kJsonDecodeStackSlots, "scene parameters nesting");
                initialize(owner, &params);
            };
            initialized = lua_bind::protected_invoke(selected.state(), open);
            if (!initialized) exec.mark_error();
        }
    }
    if (present_failed) {
        if (registered) (void)host->close_custom_scene(root);
        else if (scenes) (void)scenes->dismiss_custom_scene(root, false);
        return fail_nil(L, present_err.empty() ? "failed to present custom scene" : present_err);
    }
    if (registered && !still_open()) return fail_nil(L, "scene closed during initialization");
    if (!registered || !initialized) {
        if (registered) (void)host->close_custom_scene(root);
        else if (scenes) (void)scenes->dismiss_custom_scene(root, push_mode);
        else if (auto* ui = scenes_ports(host).ui_bridge) {
            if (auto* ptr = ui->owner_scene_of(root)) ui->cleanup_scene(ptr, true);
        }
        return fail_nil(L, "could not initialize scene in its owner's Lua VM");
    }
    host->push_custom_scene_proxy(L, type_id, root);
    return 1;
}

int lua_scenes_open_native(lua_State* L) {
    auto* host = get_host(L);
    const std::string_view scene_name = lua_bind::arg_sv(L, 1);
    bool use_shutter = true;
    int32_t shutter_style = 0;
    if (lua_istable(L, 2)) {
        const std::string trans = lua_bind::string_field(L, 2, "transition");
        if (trans == "none") use_shutter = false;
        else if (trans == "shutter") use_shutter = true;
        shutter_style = lua_bind::int_field(L, 2, "shutter_style", 0);
    }
    auto* scenes = scenes_ports(host).scene_lifecycle;
    if (!scenes) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "SceneLifecycleService unavailable");
        return 2;
    }
    std::string err;
    const bool ok = scenes->present_native_scene(scene_name, use_shutter, shutter_style, &err);
    return lua_bind::push_mutation_status(L, ok, err);
}

int lua_scenes_close(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return push_b(L, false);
    ArkNodeHandle target_root = kInvalidNodeHandle;
    if (!lua_isnoneornil(L, 1)) {
        if (lua_istable(L, 1)) {
            lua_getfield(L, 1, "root");
            if (lua_isinteger(L, -1)) target_root = static_cast<ArkNodeHandle>(lua_tointeger(L, -1));
            lua_pop(L, 1);
        } else {
            target_root = check_handle(L, 1);
        }
    } else {
        target_root = host->scenes().latest_active_custom_root().value_or(kInvalidNodeHandle);
    }
    return push_b(L, can_edit(host->scenes().find_active_custom(target_root)) && host->close_custom_scene(target_root));
}

int lua_scenes_purge_caches(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return push_b(L, false);
    bool any = false;
    if (auto* vfs_cache = scenes_ports(host).vfs_cache) {
        vfs_cache->purge_cache();
        any = true;
    }
    if (auto* scenes = scenes_ports(host).scene_lifecycle) {
        if (scenes->purge_texture_cache()) any = true;
    }
    return push_b(L, any);
}

int lua_scenes_return_to_start(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return push_b(L, false);
    auto* scenes = scenes_ports(host).scene_lifecycle;
    if (!scenes || !scenes->can_return_to_start_scene()) {
        return push_b(L, false);
    }
    while (const auto active_root = host->scenes().latest_active_custom_root()) {
        if (!can_edit(host->scenes().find_active_custom(*active_root)) || !host->close_custom_scene(*active_root)) {
            return push_b(L, false);
        }
    }
    const bool purge = lua_isnoneornil(L, 1) ? true : (lua_toboolean(L, 1) != 0);
    if (purge) {
        if (auto* vfs_cache = scenes_ports(host).vfs_cache) {
            vfs_cache->purge_cache();
        }
        (void)scenes->purge_texture_cache();
    }
    return push_b(L, scenes->return_to_start_scene());
}

static void push_scene_state(lua_State* L, const SceneSnapshot& v) {
    static constexpr const char* states[] = {"none", "pending", "completed", "cancelled", "superseded"};
    static constexpr const char* phases[] = {"absent", "entered", "posted", "visible", "ready", "exited"};
    static constexpr const char* reasons[] = {"none", "unknown", "background", "picker", "webview",
                                               "modal", "layer", "not_ready"};
    lua_createtable(L, 0, 17);
    lua_bind::set_string_field(L, "name", v.name);
    lua_bind::set_string_field(L, "top_name", v.top_name);
    lua_pushinteger(L, v.scene_generation);
    lua_setfield(L, -2, "generation");
    lua_pushinteger(L, v.top_generation);
    lua_setfield(L, -2, "top_generation");
    lua_pushinteger(L, v.sequence);
    lua_setfield(L, -2, "sequence");
    lua_pushinteger(L, v.main);
    lua_setfield(L, -2, "main_root");
    lua_pushinteger(L, v.top);
    lua_setfield(L, -2, "top_root");
    lua_bind::set_string_field(L, "phase", phases[unsigned(v.phase)]);
    lua_pushboolean(L, v.ready());
    lua_setfield(L, -2, "ready");
    lua_pushboolean(L, v.interactive);
    lua_setfield(L, -2, "interactive");
    lua_pushboolean(L, v.paused);
    lua_setfield(L, -2, "paused");
    lua_bind::set_string_field(L, "blocked", reasons[unsigned(v.blocked)]);
    lua_pushinteger(L, v.transition.id);
    lua_setfield(L, -2, "transition_id");
    lua_bind::set_string_field(L, "transition_state", states[unsigned(v.transition.state)]);
    lua_pushinteger(L, v.transition.from);
    lua_setfield(L, -2, "from_root");
    lua_pushinteger(L, v.transition.to);
    lua_setfield(L, -2, "to_root");
}

int lua_scenes_snapshot(lua_State* L) {
    auto* service = scenes_ports(get_host(L)).scene_lifecycle;
    if (!service) { lua_pushnil(L); return 1; }
    push_scene_state(L, service->scene_snapshot());
    return 1;
}

int lua_scenes_is_ready(lua_State* L) {
    auto* service = scenes_ports(get_host(L)).scene_lifecycle;
    return push_b(L, service && service->scene_snapshot().ready());
}

int lua_scenes_is_interactive(lua_State* L) {
    auto* service = scenes_ports(get_host(L)).scene_lifecycle;
    return push_b(L, service && service->scene_snapshot().interactive);
}

int lua_scenes_generation(lua_State* L) {
    auto* service = scenes_ports(get_host(L)).scene_lifecycle;
    return push_i(L, service ? service->generation_of(luaL_optinteger(L, 1, 0)) : 0);
}

static int observe_scene(lua_State* L, SceneSignal signal) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    auto* host = get_host(L);
    auto* service = scenes_ports(host).scene_lifecycle;
    if (!service) return push_i(L, 0);
    auto ref = lua_bind::retain_lua_ref(L, host, 1);
    const std::string owner = caller_mod_id(L);
    return push_i(L, service->subscribe_scene(signal, [host, ref, owner](const SceneSnapshot& v) {
        lua_bind::invoke_lua_callback(host, ref, owner, "scenes.observe", 1,
            [&](lua_State* vm) { push_scene_state(vm, v); });
    }));
}

int lua_scenes_on_ready(lua_State* L) { return observe_scene(L, SceneSignal::Ready); }
int lua_scenes_on_transition_begin(lua_State* L) { return observe_scene(L, SceneSignal::Begin); }
int lua_scenes_on_transition_midpoint(lua_State* L) { return observe_scene(L, SceneSignal::Midpoint); }
int lua_scenes_on_transition_end(lua_State* L) { return observe_scene(L, SceneSignal::End); }
int lua_scenes_on_interactivity_changed(lua_State* L) { return observe_scene(L, SceneSignal::Interactivity); }
int lua_scenes_on_mount_lost(lua_State* L) { return observe_scene(L, SceneSignal::MountLost); }

int lua_scenes_unsubscribe(lua_State* L) {
    auto* service = scenes_ports(get_host(L)).scene_lifecycle;
    return push_b(L, service && service->unsubscribe_scene(luaL_checkinteger(L, 1)));
}

int lua_scenes_resolve_mount(lua_State* L) {
    auto* service = scenes_ports(get_host(L)).scene_lifecycle;
    auto mount = service ? service->resolve_mount(luaL_checkstring(L, 1)) : SceneMount{};
    if (!mount.token) return fail_nil(L, "unsupported");
    lua_createtable(L, 0, 3);
    lua_pushinteger(L, mount.token);
    lua_setfield(L, -2, "token");
    lua_pushinteger(L, mount.root);
    lua_setfield(L, -2, "root");
    lua_pushinteger(L, mount.generation);
    lua_setfield(L, -2, "generation");
    return 1;
}

int lua_scenes_release_mount(lua_State* L) {
    auto* service = scenes_ports(get_host(L)).scene_lifecycle;
    return push_b(L, service && service->release_mount(luaL_checkinteger(L, 1)));
}

int lua_scenes_is_transitioning(lua_State* L) {
    auto* service = scenes_ports(get_host(L)).scene_lifecycle;
    return push_b(L, service && service->is_transitioning());
}

int lua_scenes_transition_state(lua_State* L) {
    auto* service = scenes_ports(get_host(L)).scene_lifecycle;
    const NativeTransitionState st = service ? service->native_transition_state() : NativeTransitionState{};
    lua_createtable(L, 0, 10);
    lua_pushboolean(L, (service ? service->is_transitioning() : st.active) ? 1 : 0);
    lua_setfield(L, -2, "active");
    lua_bind::set_string_field(L, "phase", native_transition_phase_name(st.phase));
    lua_bind::set_string_field(L, "from_scene", st.from_scene);
    lua_bind::set_string_field(L, "to_scene", st.to_scene);
    lua_pushinteger(L, static_cast<lua_Integer>(st.transition_id));
    lua_setfield(L, -2, "transition_id");
    lua_pushinteger(L, st.shutter_style);
    lua_setfield(L, -2, "shutter_style");
    lua_pushboolean(L, st.used_shutter ? 1 : 0);
    lua_setfield(L, -2, "used_shutter");
    lua_pushboolean(L, st.redirected ? 1 : 0);
    lua_setfield(L, -2, "redirected");
    lua_pushboolean(L, st.custom_owned ? 1 : 0);
    lua_setfield(L, -2, "custom_owned");
    lua_bind::set_string_field(L, "custom_owner_mod", st.custom_owner_mod);
    return 1;
}

int lua_scenes_begin_custom_transition(lua_State* L) {
    auto* host = get_host(L);
    auto* service = scenes_ports(host).scene_lifecycle;
    const std::string& mod_id = caller_mod_id(L);
    if (!service) return fail_nil(L, "SceneLifecycleService unavailable");
    const std::string_view to_scene = lua_isnoneornil(L, 1) ? std::string_view{} : lua_bind::arg_sv(L, 1);
    std::string err;
    const uint64_t tok = service->begin_custom_transition(mod_id, to_scene, &err);
    if (tok == 0) return fail_nil(L, err.empty() ? "transition_in_progress" : err);
    return push_i(L, static_cast<lua_Integer>(tok));
}

int lua_scenes_end_custom_transition(lua_State* L) {
    auto* host = get_host(L);
    auto* service = scenes_ports(host).scene_lifecycle;
    if (!service) return push_b(L, false);
    const uint64_t tok = lua_isnoneornil(L, 1) ? 0ull : static_cast<uint64_t>(luaL_checkinteger(L, 1));
    return push_b(L, service->end_custom_transition(tok, caller_mod_id(L)));
}

int lua_scenes_overlay_root(lua_State* L) {
    auto* host = get_host(L);
    const std::string& mod_id = caller_mod_id(L);
    if (!host || !host->has_capability(mod_id, ARK_CAP_HUD_OVERLAY)) {
        lua_pushnil(L);
        return 1;
    }
    auto* service = scenes_ports(host).scene_lifecycle;
    if (!service) {
        lua_pushnil(L);
        return 1;
    }
    const ArkNodeHandle root = service->persistent_overlay_root();
    if (root == kInvalidNodeHandle) {
        lua_pushnil(L);
        return 1;
    }
    return push_i(L, static_cast<lua_Integer>(root));
}

int lua_scenes_capabilities(lua_State* L) {
    auto* service = scenes_ports(get_host(L)).scene_lifecycle;
    const SceneTransitionCapabilities c = service ? service->transition_capabilities() : SceneTransitionCapabilities{};
    lua_createtable(L, 0, 8);
    lua_pushboolean(L, c.custom_scenes ? 1 : 0);         lua_setfield(L, -2, "custom_scenes");
    lua_pushboolean(L, c.shutter_transition ? 1 : 0);    lua_setfield(L, -2, "shutter_transition");
    lua_pushboolean(L, c.song_banner_shutter ? 1 : 0);   lua_setfield(L, -2, "song_banner_shutter");
    lua_pushboolean(L, c.return_route_redirect ? 1 : 0); lua_setfield(L, -2, "return_route_redirect");
    lua_pushboolean(L, c.persistent_overlay ? 1 : 0);    lua_setfield(L, -2, "persistent_overlay");
    lua_pushboolean(L, c.native_start_scene ? 1 : 0);    lua_setfield(L, -2, "native_start_scene");
    lua_pushboolean(L, c.native_main_menu ? 1 : 0);      lua_setfield(L, -2, "native_main_menu");
    lua_pushboolean(L, c.native_song_select ? 1 : 0);    lua_setfield(L, -2, "native_song_select");
    return 1;
}

int lua_scenes_role(lua_State* L) {
    const std::string_view name = lua_bind::arg_sv(L, 1);
    return push_sv(L, scene_role_name(name));
}

int lua_scenes_set_return_route(lua_State* L) {
    auto* host = get_host(L);
    const std::string& mod_id = caller_mod_id(L);
    auto* service = scenes_ports(host).scene_lifecycle;
    if (!host || mod_id.empty()) return fail_nil(L, "active mod context required");
    if (!service) return fail_nil(L, "SceneLifecycleService unavailable");
    luaL_checktype(L, 1, LUA_TTABLE);

    ReturnRouteSpec spec;
    read_string_or_list_field(L, 1, "intercept", spec.intercept_targets);
    read_string_or_list_field(L, 1, "from", spec.from_scenes);
    read_string_or_list_field(L, 1, "keep_across", spec.keep_across);
    std::string raw_target = lua_bind::string_field(L, 1, "target");
    if (!raw_target.empty()) {
        const bool is_native =
            raw_target == "MainMenuScene" || raw_target == "MainMenu" ||
            raw_target == "SongSelectScene" || raw_target == "SongSelect" ||
            raw_target == "StartScene" || raw_target == "Start";
        spec.target_scene = is_native ? raw_target : qualify_scene_type_id(mod_id, raw_target.c_str());
    }
    const std::string trans = lua_bind::string_field(L, 1, "transition");
    if (trans == "none") spec.use_shutter = false;
    else spec.use_shutter = true;
    spec.shutter_style = lua_bind::int_field(L, 1, "shutter_style", 0);
    lua_getfield(L, 1, "once");
    if (!lua_isnil(L, -1)) spec.once = (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);

    lua_getfield(L, 1, "params");
    if (!lua_isnil(L, -1)) {
        if (!lua_bind::encode_json(L, -1, spec.params_json)) {
            lua_pop(L, 1);
            return fail_nil(L, "return route params must be JSON-serializable");
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, 1, "on_intercept");
    if (lua_isfunction(L, -1)) {
        auto cb_guard = lua_bind::retain_lua_ref(L, host, -1);
        const std::string owner_copy = mod_id;
        spec.defer_redirect = true;
        spec.on_intercept = [host, cb_guard, owner_copy](const ReturnRouteInfo& info,
                                                         std::string_view intercepted,
                                                         std::string_view from_scene) -> bool {
            bool handled = false;
            lua_bind::invoke_lua_callback_ret(
                host, cb_guard, owner_copy, "scenes.return_route.on_intercept", 1, 1,
                [&](lua_State* vm) {
                    lua_createtable(vm, 0, 6);
                    lua_pushinteger(vm, static_cast<lua_Integer>(info.id));
                    lua_setfield(vm, -2, "route_id");
                    lua_bind::set_string_field(vm, "from", from_scene);
                    lua_bind::set_string_field(vm, "intercepted", intercepted);
                    lua_bind::set_string_field(vm, "target", info.spec.target_scene);
                    lua_bind::set_string_field(vm, "transition", info.spec.use_shutter ? "shutter" : "none");
                    if (!info.spec.params_json.empty()) {
                        if (auto parsed = core::json::parse(info.spec.params_json)) {
                            lua_bind::push_json(vm, *parsed, true);
                        } else {
                            lua_pushnil(vm);
                        }
                    } else {
                        lua_pushnil(vm);
                    }
                    lua_setfield(vm, -2, "params");
                },
                [&](lua_State* vm) {
                    // Explicit `false` declines interception and lets original replaceScene proceed;
                    // `nil` or truthy means the mod accepted ownership of the deferred transition.
                    handled = !(lua_isboolean(vm, -1) && lua_toboolean(vm, -1) == 0);
                });
            return handled;
        };
    } else if (!lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return fail_nil(L, "on_intercept must be a function");
    }
    lua_pop(L, 1);

    std::string err;
    const uint64_t id = service->set_return_route(mod_id, std::move(spec), &err);
    if (id == 0) return fail_nil(L, err.empty() ? "failed to set return route" : err);
    return push_i(L, static_cast<lua_Integer>(id));
}

int lua_scenes_clear_return_route(lua_State* L) {
    auto* host = get_host(L);
    auto* service = scenes_ports(host).scene_lifecycle;
    if (!service) return push_b(L, false);
    const uint64_t route_id = lua_isnoneornil(L, 1) ? 0ull : static_cast<uint64_t>(luaL_checkinteger(L, 1));
    return push_b(L, service->clear_return_route(caller_mod_id(L), route_id));
}

int lua_scenes_get_return_routes(lua_State* L) {
    auto* host = get_host(L);
    auto* service = scenes_ports(host).scene_lifecycle;
    lua_newtable(L);
    if (!service) return 1;
    const bool all = lua_toboolean(L, 1) != 0;
    const auto routes = service->list_return_routes(all ? std::string_view{} : std::string_view(caller_mod_id(L)));
    for (size_t i = 0; i < routes.size(); ++i) {
        push_return_route_info(L, routes[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

#include "generated/idl_scenes_lua_bind.generated.hpp"

namespace lua_bind {

void register_scenes(ILuaBindingRegistrar& reg) {
    bind_scenes_ports(reg);
    idl_register_scenes(reg);
    if (auto* host = dynamic_cast<LuaScriptHost*>(&reg)) {
        host->set_scene_hooks(&scene_api_name, &push_custom_scene_proxy_table_impl,
                              &close_custom_scene_internal_impl, &is_scene_handle_alive_impl);
        if (auto* scenes = scenes_ports(host).scene_lifecycle) {
            scenes->set_return_route_resolver(
                [host](const ReturnRouteInfo& route, std::string_view intercepted) -> RedirectSceneResult {
                    return construct_custom_scene_for_redirect(host, route, intercepted);
                });
        }
    }
}

} // namespace lua_bind

} // namespace ark::runtime
