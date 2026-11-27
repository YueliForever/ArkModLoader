#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_service/catalog_port.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/telemetry_port.hpp"
#include "history_service/history_port.hpp"
#include "host/vfs_cache_port.hpp"
#include "registry_service/registry_port.hpp"
#include "song_select_service/song_select_service.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "ui_service/tween_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::check_handle;
using lua_bind::scene_api_name;

namespace {

enum class SceneObject {
    Hud, GameChart, SongChart, SongSelection, SongPresentation,
    PackSelection, PackList, ResultsRun, ResultsInfo,
    StoryBrowserSelection, StoryBrowserList, StoryPlayback,
    WorldSelection, WorldList, WorldProgress, WorldPresentation,
    CourseSelection, CourseList, CoursePresentation,
    Judgement, Track, Run
};

constexpr std::string_view kPrimaryScenes[] = {
    "Start", "MainMenu", "PackSelect", "SongSelect", "GameScene",
    "Results", "StoryBrowser", "StoryPlay", "WorldMap", "CourseSelect"
};

struct SceneCompatAlias { std::string_view legacy; std::string_view canonical; };
struct SceneObjectBinding { std::string_view role; const char* name; SceneObject object; };

constexpr SceneObjectBinding kSceneObjectBindings[] = {
    {"GameScene", "HUD", SceneObject::Hud},
    {"GameScene", "Chart", SceneObject::GameChart},
    {"GameScene", "chart", SceneObject::GameChart},
    {"GameScene", "Judgement", SceneObject::Judgement},
    {"GameScene", "Track", SceneObject::Track},
    {"GameScene", "Run", SceneObject::Run},
    {"SongSelect", "Chart", SceneObject::SongChart},
    {"SongSelect", "chart", SceneObject::SongChart},
    {"SongSelect", "Selection", SceneObject::SongSelection},
    {"SongSelect", "Presentation", SceneObject::SongPresentation},
    {"PackSelect", "Selection", SceneObject::PackSelection},
    {"PackSelect", "List", SceneObject::PackList},
    {"Results", "Run", SceneObject::ResultsRun},
    {"Results", "Result", SceneObject::ResultsInfo},
    {"StoryBrowser", "Selection", SceneObject::StoryBrowserSelection},
    {"StoryBrowser", "List", SceneObject::StoryBrowserList},
    {"StoryPlay", "Playback", SceneObject::StoryPlayback},
    {"WorldMap", "Selection", SceneObject::WorldSelection},
    {"WorldMap", "List", SceneObject::WorldList},
    {"WorldMap", "Progress", SceneObject::WorldProgress},
    {"WorldMap", "Presentation", SceneObject::WorldPresentation},
    {"CourseSelect", "Selection", SceneObject::CourseSelection},
    {"CourseSelect", "List", SceneObject::CourseList},
    {"CourseSelect", "Presentation", SceneObject::CoursePresentation},
};

int push_sv(lua_State* L, std::string_view s) { lua_pushlstring(L, s.data(), s.size()); return 1; }
int push_i(lua_State* L, lua_Integer v)       { lua_pushinteger(L, v); return 1; }
int push_n(lua_State* L, lua_Number v)        { lua_pushnumber(L, v); return 1; }
int push_b(lua_State* L, bool v)              { lua_pushboolean(L, v ? 1 : 0); return 1; }
int fail_nil(lua_State* L, std::string_view m) { lua_pushnil(L); lua_pushlstring(L, m.data(), m.size()); return 2; }

std::string qualify_scene_type_id(const std::string& mod_id, const char* raw_id) {
    std::string id(raw_id);
    if (id.find(':') == std::string::npos && !mod_id.empty()) id = mod_id + ":" + id;
    return id;
}

std::optional<HudText> hud_field(std::string_view key) {
    if (key == "artist" || key == "Artist") return HudText::Artist;
    if (key == "title" || key == "Title") return HudText::Title;
    if (key == "difficulty" || key == "Difficulty") return HudText::Difficulty;
    return std::nullopt;
}

std::string_view scene_role_for_object(SceneObject kind) noexcept {
    switch (kind) {
        case SceneObject::Hud: case SceneObject::GameChart: case SceneObject::Judgement:
        case SceneObject::Track: case SceneObject::Run: return "GameScene";
        case SceneObject::SongChart: case SceneObject::SongSelection:
        case SceneObject::SongPresentation: return "SongSelect";
        case SceneObject::PackSelection: case SceneObject::PackList: return "PackSelect";
        case SceneObject::ResultsRun: case SceneObject::ResultsInfo: return "Results";
        case SceneObject::StoryBrowserSelection: case SceneObject::StoryBrowserList: return "StoryBrowser";
        case SceneObject::StoryPlayback: return "StoryPlay";
        case SceneObject::WorldSelection: case SceneObject::WorldList:
        case SceneObject::WorldProgress: case SceneObject::WorldPresentation: return "WorldMap";
        case SceneObject::CourseSelection: case SceneObject::CourseList:
        case SceneObject::CoursePresentation: return "CourseSelect";
    }
    return {};
}

std::string_view extension_scene_member(SceneObject kind) noexcept {
    switch (kind) {
        case SceneObject::StoryBrowserSelection: case SceneObject::WorldSelection:
        case SceneObject::CourseSelection: return "Selection";
        case SceneObject::StoryBrowserList: case SceneObject::WorldList:
        case SceneObject::CourseList: return "List";
        case SceneObject::StoryPlayback: return "Playback";
        case SceneObject::WorldProgress: return "Progress";
        case SceneObject::WorldPresentation: case SceneObject::CoursePresentation: return "Presentation";
        default: return {};
    }
}

void push_scene_api_from_table(lua_State* L, int ark_backing_idx, std::string_view name) {
    lua_pushlstring(L, name.data(), name.size());
    lua_rawget(L, ark_backing_idx);
}

int push_scene_field_from_table(lua_State* L, int ark_backing_idx, std::string_view scene) {
    push_scene_api_from_table(L, ark_backing_idx, scene);
    if (!lua_istable(L, -1)) {
        lua_pushnil(L);
    } else {
        lua_pushvalue(L, 2);
        lua_gettable(L, -2);
    }
    return 1;
}

ArkNodeHandle fallback_active_root(const LuaScriptHost* host, std::string_view role) {
    if (!host) return kInvalidNodeHandle;
    if (role == "GameScene") {
        auto* game = host->service<IGameplayPort>();
        return (game && game->is_active()) ? game->scene_handle() : kInvalidNodeHandle;
    }
    if (role == "SongSelect" || role == "PackSelect") {
        auto* ss = host->service<SongSelectService>();
        return (ss && ss->is_scene_active()) ? ss->get_layer_handle("root") : kInvalidNodeHandle;
    }
    if (role == "Results") {
        auto* ss = host->service<SongSelectService>();
        return (ss && ss->is_results_active()) ? ss->results_root_handle() : kInvalidNodeHandle;
    }
    if (const auto* ext = host->find_scene_role(role)) {
        return ext->active_root().value_or(kInvalidNodeHandle);
    }
    return kInvalidNodeHandle;
}

} // namespace

static bool is_scene_handle_alive_impl(const LuaScriptHost* host,
                                       std::string_view role,
                                       ArkNodeHandle bound_root) {
    if (!host || role.empty()) return false;
    auto* game = host->service<IGameplayPort>();
    auto* ss = host->service<SongSelectService>();
    auto* ui = host->service<IUiBridgePort>();
    const auto* scene_role = host->find_scene_role(role);

    if (bound_root == kInvalidNodeHandle) {
        if (host->scenes().has_primary_role(role)) return true;
        if (role == "GameScene" && game && game->is_active()) return true;
        if ((role == "SongSelect" || role == "PackSelect") && ss && ss->is_scene_active()) return true;
        if (role == "Results" && ss && ss->is_results_active()) return true;
        return scene_role && scene_role->active_root().has_value();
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

int lua_scene_object_read(lua_State* L);
int lua_scene_object_write(lua_State* L);
int lua_scene_root_read(lua_State* L);

static bool is_bound_scene_alive(LuaScriptHost* host, std::string_view role, ArkNodeHandle bound_root) {
    return host && host->is_scene_handle_alive(role, bound_root);
}

static int lua_scene_namespace_write(lua_State* L) {
    return luaL_error(L, "assign to a scene object's property");
}

static void install_namespace_metatable(lua_State* L) {
    lua_pushcfunction(L, lua_scene_namespace_write);
    lua_setfield(L, -2, "__newindex");
    lua_pushstring(L, lua_bind::kReadOnlyProxyMetaTag);
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
}

static void push_read_proxy(lua_State* L, lua_CFunction read_fn, int identity_ud_idx, int ark_backing_idx) {
    const int id_abs = lua_absindex(L, identity_ud_idx);
    const int ark_abs = lua_absindex(L, ark_backing_idx);
    lua_newtable(L);
    lua_newtable(L);
    lua_pushvalue(L, id_abs);
    lua_pushvalue(L, ark_abs);
    lua_pushcclosure(L, read_fn, 2);
    lua_setfield(L, -2, "__index");
    install_namespace_metatable(L);
}

static void wrap_scene_proxy(lua_State* L, std::string_view name, int properties, ArkNodeHandle bound_root) {
    lua_newtable(L);
    lua_newtable(L);
    lua_pushlstring(L, name.data(), name.size());
    lua_pushvalue(L, properties);
    lua_pushinteger(L, static_cast<lua_Integer>(bound_root));
    lua_pushcclosure(L, lua_scene_root_read, 3);
    lua_setfield(L, -2, "__index");
    install_namespace_metatable(L);
    lua_remove(L, properties);
}

static void add_scene_object(lua_State* L, const char* name, SceneObject object,
                             ArkNodeHandle bound_root = kInvalidNodeHandle) {
    lua_newtable(L);
    lua_newtable(L);
    lua_pushinteger(L, static_cast<lua_Integer>(object));
    lua_pushinteger(L, static_cast<lua_Integer>(bound_root));
    lua_pushcclosure(L, lua_scene_object_read, 2);
    lua_setfield(L, -2, "__index");
    lua_pushinteger(L, static_cast<lua_Integer>(object));
    lua_pushinteger(L, static_cast<lua_Integer>(bound_root));
    lua_pushcclosure(L, lua_scene_object_write, 2);
    lua_setfield(L, -2, "__newindex");
    lua_pushstring(L, lua_bind::kReadOnlyProxyMetaTag);
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
    lua_setfield(L, -2, name);
}

static void push_scene_proxy_table(lua_State* L, std::string_view role_name,
                                   ArkNodeHandle bound_root = kInvalidNodeHandle) {
    lua_newtable(L);
    const int properties = lua_gettop(L);
    lua_bind::set_string_field(L, "name", role_name);
    lua_bind::set_string_field(L, "Name", role_name);
    for (const auto& b : kSceneObjectBindings) {
        if (b.role == role_name) add_scene_object(L, b.name, b.object, bound_root);
    }
    wrap_scene_proxy(L, role_name, properties, bound_root);
}

int lua_scene_root_read(lua_State* L) {
    auto* host = get_host(L);
    const std::string_view name = lua_tostring(L, lua_upvalueindex(1));
    const auto bound_root = static_cast<ArkNodeHandle>(lua_tointeger(L, lua_upvalueindex(3)));
    const std::string_view key = luaL_checkstring(L, 2);

    if (key == "valid") return push_b(L, is_bound_scene_alive(host, name, bound_root));
    if (key == "root" || key == "Root") {
        if (bound_root != kInvalidNodeHandle) {
            if (is_bound_scene_alive(host, name, bound_root)) return push_i(L, static_cast<lua_Integer>(bound_root));
            lua_pushnil(L);
            return 1;
        }
        if (host) {
            if (const auto h = host->scenes().latest_root_for_role(name)) return push_i(L, static_cast<lua_Integer>(*h));
            const auto h = (name == "GameScene" || name == "SongSelect" || name == "PackSelect" ||
                            name == "Results" || name == "CourseSelect")
                               ? fallback_active_root(host, name)
                               : kInvalidNodeHandle;
            if (h != kInvalidNodeHandle) return push_i(L, static_cast<lua_Integer>(h));
        }
        lua_pushnil(L);
        return 1;
    }
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(2));
    return 1;
}

int lua_custom_scene_object_read(lua_State* L) {
    auto* host = get_host(L);
    const auto bound_root = static_cast<ArkNodeHandle>(lua_tointeger(L, lua_upvalueindex(1)));
    const char* obj_name = lua_tostring(L, lua_upvalueindex(2));
    const std::string_view key = luaL_checkstring(L, 2);

    const auto* inst = (host && bound_root != kInvalidNodeHandle) ? host->scenes().find_active_custom(bound_root) : nullptr;
    const bool alive = inst && inst->alive && (!host->service<IUiBridgePort>() || host->service<IUiBridgePort>()->is_valid(bound_root));
    if (key == "valid") return push_b(L, alive);
    if (!alive || !obj_name || inst->objects_state_ref == LUA_NOREF) { lua_pushnil(L); return 1; }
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
    const bool alive = inst && inst->alive && (!host->service<IUiBridgePort>() || host->service<IUiBridgePort>()->is_valid(bound_root));
    if (!alive || !obj_name) {
        return luaL_error(L, "stale scene handle: cannot write '%s' on retired custom scene (root=%I)",
                          key, static_cast<lua_Integer>(bound_root));
    }
    if (inst->objects_state_ref == LUA_NOREF) return luaL_error(L, "custom scene object '%s' state is unavailable", obj_name);
    lua_rawgeti(L, LUA_REGISTRYINDEX, inst->objects_state_ref);
    lua_getfield(L, -1, obj_name);
    if (!lua_istable(L, -1)) { lua_pop(L, 2); return luaL_error(L, "custom scene object '%s' is undefined", obj_name); }
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    lua_rawset(L, -3);
    lua_pop(L, 2);
    return 0;
}

static void push_custom_scene_proxy_table_impl(LuaScriptHost* host, lua_State* L,
                                               std::string_view type_id, ArkNodeHandle root) {
    lua_newtable(L);
    const int properties = lua_gettop(L);
    lua_bind::set_string_field(L, "name", type_id);
    lua_bind::set_string_field(L, "Name", type_id);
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
    wrap_scene_proxy(L, type_id, properties, root);
}

static bool close_custom_scene_internal_impl(LuaScriptHost* host, ArkNodeHandle root) {
    if (!host) return false;
    const auto* existing = host->scenes().find_active_custom(root);
    if (!existing) return false;
    const std::string type_id = existing->type_id;
    const bool was_pushed = existing->was_pushed;
    const int state_ref = existing->objects_state_ref;
    const bool was_alive = existing->alive;
    const auto* spec = host->scenes().find_custom_type(type_id);
    const int on_exit_ref = spec ? spec->on_exit_ref : LUA_NOREF;

    lua_State* L_ = host->vm_state();
    if (L_ && was_alive && on_exit_ref != LUA_NOREF) {
        lua_rawgeti(L_, LUA_REGISTRYINDEX, on_exit_ref);
        push_custom_scene_proxy_table_impl(host, L_, type_id, root);
        host->reset_watchdog();
        if (lua_pcall(L_, 1, 0, 0) != LUA_OK) {
            const char* err = lua_tostring(L_, -1);
            host->log(ARK_LOG_ERROR, "custom scene on_exit error (" + type_id + "): " + (err ? err : "error"));
            lua_pop(L_, 1);
        }
    }
    (void)host->scenes().take_active_custom(root);
    host->scenes().erase_primary_by_root(root);
    host->dispatch_scene_exit(type_id, root);
    L_ = host->vm_state();
    if (L_ && state_ref != LUA_NOREF && state_ref != LUA_REFNIL) luaL_unref(L_, LUA_REGISTRYINDEX, state_ref);
    if (auto* scenes = host->service<ISceneLifecyclePort>()) {
        (void)scenes->dismiss_custom_scene(root, was_pushed);
    } else if (auto* ui = host->service<IUiBridgePort>()) {
        if (void* scene_ptr = ui->owner_scene_of(root)) {
            if (auto* fx = host->service<ITweenPort>()) fx->cancel_for_scene(scene_ptr);
            ui->cleanup_scene(scene_ptr, true);
        }
    }
    return true;
}

int lua_scene_now_read(lua_State* L) {
    if (auto* host = get_host(L)) {
        if (const auto top = host->scenes().top_primary_scene()) {
            if (host->scenes().is_active_custom(top->second)) {
                host->push_custom_scene_proxy(L, top->first, top->second);
                lua_pushvalue(L, 2);
                lua_gettable(L, -2);
                lua_remove(L, -2);
                return 1;
            }
            return push_scene_field_from_table(L, lua_upvalueindex(2), top->first);
        }
    }
    if (lua_isstring(L, 2) && std::string_view(lua_tostring(L, 2)) == "valid") return push_b(L, false);
    lua_pushnil(L);
    return 1;
}

int lua_scene_alias_read(lua_State* L) {
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(3));
    if (!lua_isnil(L, -1)) return 1;
    lua_pop(L, 1);
    auto* host = get_host(L);
    const char* alias = luaL_checkstring(L, 2);
    if (host) {
        if (const auto target = host->scenes().resolve_alias(caller_mod_id(L), alias)) {
            if (host->scenes().has_custom_type(*target)) {
                host->push_custom_scene_proxy(L, *target, host->scenes().latest_active_custom_root(*target).value_or(kInvalidNodeHandle));
                return 1;
            }
            push_scene_api_from_table(L, lua_upvalueindex(2), *target);
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

int lua_scene_alias_bind(lua_State* L) {
    auto* host = get_host(L);
    const std::string& mod_id = caller_mod_id(L);
    const std::string_view alias = luaL_checkstring(L, 1);
    if (alias.empty() || alias == "bind" || alias == "of" || alias == "current" || alias == "list" ||
        alias == "register_type" || alias == "unregister_type" || alias == "list_types" ||
        alias == "open" || alias == "close" || alias == "pop" ||
        alias == "return_to_start" || alias == "purge_caches" ||
        alias.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string_view::npos) {
        return luaL_argerror(L, 1, "expected a valid non-reserved scene alias");
    }
    const bool clear = lua_isnoneornil(L, 2);
    const std::string_view target = clear ? "" : luaL_checkstring(L, 2);
    bool unknown_target = false;
    bool handled = false;
    {
        std::string resolved_target;
        if (!clear) {
            if (target == "Now") {
                resolved_target = "Now";
            } else if (const auto canonical = scene_api_name(target); !canonical.empty()) {
                resolved_target = std::string(canonical);
            } else if (host) {
                std::string cand = qualify_scene_type_id(mod_id, std::string(target).c_str());
                if (host->scenes().has_custom_type(cand)) resolved_target = std::move(cand);
            }
            if (resolved_target.empty()) unknown_target = true;
        }
        if (!unknown_target && host && !mod_id.empty()) {
            if (clear) host->scenes().clear_alias(mod_id, alias);
            else host->scenes().set_alias(mod_id, alias, std::move(resolved_target));
            handled = true;
        }
    }
    if (unknown_target) return luaL_argerror(L, 2, "unknown scene target");
    return push_b(L, handled);
}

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
    push_scene_proxy_table(L, role, root);
    return 1;
}

int lua_scenes_current(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushnil(L); return 1; }
    if (const auto top = host->scenes().top_primary_scene(); top && is_bound_scene_alive(host, top->first, top->second)) {
        if (host->scenes().is_active_custom(top->second)) host->push_custom_scene_proxy(L, top->first, top->second);
        else push_scene_proxy_table(L, top->first, top->second);
        return 1;
    }
    if (const auto root = fallback_active_root(host, "GameScene");
        root != kInvalidNodeHandle && is_bound_scene_alive(host, "GameScene", root)) {
        push_scene_proxy_table(L, "GameScene", root);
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
        lua_pushinteger(L, static_cast<lua_Integer>(root));              lua_setfield(L, -2, "root");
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
    spec.description = lua_bind::string_field(L, 2, "description");

    lua_getfield(L, 2, "objects");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        while (lua_next(L, -2) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_istable(L, -1)) {
                const std::string_view obj_name = lua_tostring(L, -2);
                if (!obj_name.empty() && obj_name != "name" && obj_name != "Name" &&
                    obj_name != "root" && obj_name != "Root" && obj_name != "valid") {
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

    if (auto* reg = host->service<IRegistryPort>()) {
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
    (void)host->scenes().register_custom_type(std::move(spec));
    return push_sv(L, *qualified);
}

int lua_scenes_unregister_type(lua_State* L) {
    auto* host = get_host(L);
    const std::string& mod_id = caller_mod_id(L);
    const char* raw_id = luaL_checkstring(L, 1);
    if (!host || mod_id.empty()) return push_b(L, false);
    const std::string id = qualify_scene_type_id(mod_id, raw_id);
    const auto* spec = host->scenes().find_custom_type(id);
    if (!spec || spec->owner_mod_id != mod_id) return push_b(L, false);
    for (const auto root : host->scenes().active_custom_roots_for_type(id)) host->close_custom_scene(root);
    (void)host->scenes().unregister_custom_type(host->vm_state(), id, mod_id);
    if (auto* reg = host->service<IRegistryPort>()) reg->unregister_descriptor("scene", id, mod_id);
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
    const bool push_mode = std::string_view(luaL_optstring(L, 3, "push")) != "replace";
    if (!host) return fail_nil(L, "LuaScriptHost unavailable");
    const std::string id = qualify_scene_type_id(caller_mod_id(L), raw_id);
    const auto* spec = host->scenes().find_custom_type(id);
    if (!spec) return fail_nil(L, "unknown custom scene type");

    const std::string type_id = spec->id;
    const std::string owner_mod_id = spec->owner_mod_id;
    const auto object_names = spec->object_names;
    const int defaults_ref = spec->objects_defaults_ref;
    const int on_create_ref = spec->on_create_ref;
    const int on_enter_ref = spec->on_enter_ref;

    if (!push_mode) {
        if (const auto top = host->scenes().top_primary_scene(); top && host->scenes().is_active_custom(top->second)) {
            host->close_custom_scene(top->second);
        }
    }

    ArkNodeHandle root = kInvalidNodeHandle;
    if (auto* scenes = host->service<ISceneLifecyclePort>()) {
        root = scenes->create_and_present_custom_scene(type_id, push_mode);
    } else if (auto* ui = host->service<IUiBridgePort>()) {
        const uint64_t seq = host->scenes().allocate_custom_scene_seq();
        root = ui->register_scene_root(reinterpret_cast<void*>(static_cast<uintptr_t>(0x4B540000ull + (seq << 8))), type_id);
    } else {
        root = 0x50000000ull + host->scenes().allocate_custom_scene_seq();
    }
    if (root == kInvalidNodeHandle) return fail_nil(L, "failed to create custom scene instance");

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

    host->scenes().register_active_custom(LuaScriptHost::ActiveCustomScene{
        root, type_id, owner_mod_id, push_mode, true, objects_state_ref});
    host->scenes().push_primary_scene(type_id, root);

    auto invoke_lifecycle = [&](int fn_ref, const char* stage) {
        if (fn_ref == LUA_NOREF || !host->scenes().is_active_custom(root)) return;
        lua_rawgeti(L, LUA_REGISTRYINDEX, fn_ref);
        host->push_custom_scene_proxy(L, type_id, root);
        if (has_params) lua_pushvalue(L, 2); else lua_pushnil(L);
        host->reset_watchdog();
        if (lua_pcall(L, 2, 0, 0) != LUA_OK) {
            const char* err = lua_tostring(L, -1);
            host->log(ARK_LOG_ERROR, std::string("custom scene ") + stage + " error (" + type_id + "): " + (err ? err : "error"));
            lua_pop(L, 1);
        }
    };
    invoke_lifecycle(on_create_ref, "on_create");
    host->dispatch_scene_init(type_id, root);
    invoke_lifecycle(on_enter_ref, "on_enter");
    host->dispatch_scene_enter(type_id, root);

    host->push_custom_scene_proxy(L, type_id, root);
    return 1;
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
    return push_b(L, target_root != kInvalidNodeHandle && host->close_custom_scene(target_root));
}

int lua_scenes_purge_caches(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return push_b(L, false);
    bool any = false;
    if (auto* vfs_cache = host->service<IVfsCachePort>()) {
        vfs_cache->purge_cache();
        any = true;
    }
    if (auto* scenes = host->service<ISceneLifecyclePort>()) {
        if (scenes->purge_texture_cache()) any = true;
    }
    return push_b(L, any);
}

int lua_scenes_return_to_start(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return push_b(L, false);
    auto* scenes = host->service<ISceneLifecyclePort>();
    if (!scenes || !scenes->can_return_to_start_scene()) {
        return push_b(L, false);
    }
    while (const auto active_root = host->scenes().latest_active_custom_root()) {
        if (!host->close_custom_scene(*active_root)) break;
    }
    const bool purge = lua_isnoneornil(L, 1) ? true : (lua_toboolean(L, 1) != 0);
    if (purge) {
        if (auto* vfs_cache = host->service<IVfsCachePort>()) {
            vfs_cache->purge_cache();
        }
        (void)scenes->purge_texture_cache();
    }
    return push_b(L, scenes->return_to_start_scene());
}

int lua_scene_object_read(lua_State* L) {
    auto* host = get_host(L);
    const auto kind = static_cast<SceneObject>(lua_tointeger(L, lua_upvalueindex(1)));
    const auto bound_root = static_cast<ArkNodeHandle>(lua_tointeger(L, lua_upvalueindex(2)));
    const std::string_view key = luaL_checkstring(L, 2);
    const std::string_view role = scene_role_for_object(kind);
    const bool scene_alive = is_bound_scene_alive(host, role, bound_root);

    auto* game = host ? host->service<IGameplayPort>() : nullptr;
    auto* ss = host ? host->service<SongSelectService>() : nullptr;
    const bool gameplay_active = scene_alive && game && game->is_active();

    if (key == "valid") {
        if (!scene_alive) return push_b(L, false);
        bool obj_valid = false;
        switch (kind) {
            case SceneObject::Hud:       obj_valid = gameplay_active && game->ui_layer_handle() != kInvalidNodeHandle; break;
            case SceneObject::GameChart: obj_valid = gameplay_active && !game->chart_identity().song_id.empty(); break;
            case SceneObject::Judgement: obj_valid = gameplay_active && host->service<ITelemetryPort>() != nullptr; break;
            case SceneObject::Track:     obj_valid = gameplay_active && game->track_layer_handle() != kInvalidNodeHandle; break;
            case SceneObject::Run:       obj_valid = gameplay_active; break;
            case SceneObject::SongChart: case SceneObject::SongSelection: case SceneObject::SongPresentation:
            case SceneObject::PackSelection: case SceneObject::PackList:
                obj_valid = ss && ss->current_selection().active; break;
            case SceneObject::ResultsRun: case SceneObject::ResultsInfo:
                obj_valid = (host->service<IHistoryPort>() && host->service<IHistoryPort>()->last_completed_run().has_value()) ||
                            (ss && ss->last_completed_run().has_value()); break;
            default:
                if (const auto* ext = host->find_scene_role(role)) {
                    obj_valid = !ext->requires_active || ext->active_root().has_value();
                }
                break;
        }
        return push_b(L, obj_valid);
    }
    if (!scene_alive) { lua_pushnil(L); return 1; }

    if (const auto member = extension_scene_member(kind); !member.empty() && host) {
        if (const auto* ext = host->find_scene_role(role)) {
            if (const int results = ext->read(L, member, key)) return results;
        }
    }

    if (kind == SceneObject::Hud && gameplay_active) {
        if (key == "handle" || key == "Handle") return push_i(L, static_cast<lua_Integer>(game->ui_layer_handle()));
        if (const auto field = hud_field(key)) {
            if (const auto value = game->get_hud_text(*field)) return push_sv(L, *value);
        }
        if (key == "jacket" || key == "Jacket") {
            if (const auto ov = game->hud_jacket_override(); !ov.empty()) return push_sv(L, ov);
            const auto chart = game->chart_identity();
            if (!chart.song_id.empty() && host->service<ICatalogPort>()) {
                if (const auto j = host->service<ICatalogPort>()->get_jacket_path(chart.song_id, chart.difficulty); !j.empty()) {
                    return push_sv(L, j);
                }
            }
        }
    } else if (kind == SceneObject::Track && gameplay_active) {
        if (key == "handle" || key == "Handle") return push_i(L, static_cast<lua_Integer>(game->track_layer_handle()));
    } else if (kind == SceneObject::Run && gameplay_active) {
        const auto st = game->read_state();
        if (key == "time_ms")  return push_i(L, st.time_ms);
        if (key == "hp")       return push_n(L, st.hp);
        if (key == "score")    return push_i(L, st.score);
        if (key == "combo")    return push_i(L, st.combo);
        if (key == "max_pure") return push_i(L, st.max_pure);
        if (key == "pure")     return push_i(L, st.pure);
        if (key == "far")      return push_i(L, st.far);
        if (key == "lost")     return push_i(L, st.lost);
        if (key == "paused")   return push_b(L, st.paused);
        if (key == "finished") return push_b(L, st.finished);
    } else if (kind == SceneObject::Judgement && gameplay_active && host->service<ITelemetryPort>()) {
        const auto stats = host->service<ITelemetryPort>()->telemetry();
        if (key == "timed_hits") return push_i(L, stats.timed_hit_count);
        if (stats.timed_hit_count != 0) {
            if (key == "last_delta_ms") return push_i(L, stats.last_delta_ms);
            if (key == "mean_delta_ms") return push_n(L, stats.mean_delta_ms);
            if (key == "unstable_rate") return push_n(L, stats.unstable_rate);
        }
    } else if (kind == SceneObject::SongSelection && ss) {
        const auto sel = ss->current_selection();
        if (key == "active")           return push_b(L, sel.active);
        if (key == "song_id")          return push_sv(L, sel.song_id);
        if (key == "pack_id")          return push_sv(L, sel.pack_id);
        if (key == "difficulty")       return push_i(L, sel.difficulty);
        if (key == "partner_id")       return push_i(L, sel.partner_id);
        if (key == "native_ui_hidden") return push_b(L, sel.native_ui_hidden);
    } else if (kind == SceneObject::SongPresentation && ss) {
        if (key == "handle" || key == "Handle") return push_i(L, static_cast<lua_Integer>(ss->get_layer_handle("selected_song")));
        if (key == "title" || key == "Title" || key == "artist" || key == "Artist") {
            if (auto v = ss->get_presentation_text((key == "title" || key == "Title") ? "title" : "artist")) return push_sv(L, *v);
        }
        if (key == "jacket" || key == "Jacket") {
            if (const auto j = ss->get_presentation_jacket(); !j.empty()) return push_sv(L, j);
        }
    } else if (kind == SceneObject::PackSelection && ss) {
        const auto sel = ss->current_selection();
        if (key == "active")           return push_b(L, sel.active);
        if (key == "pack_id")          return push_sv(L, sel.pack_id);
        if (key == "partner_id")       return push_i(L, sel.partner_id);
        if (key == "native_ui_hidden") return push_b(L, !ss->is_pack_list_visible());
    } else if (kind == SceneObject::PackList && ss) {
        if (key == "handle" || key == "Handle") return push_i(L, static_cast<lua_Integer>(ss->get_layer_handle("pack_list")));
        if (key == "visible") return push_b(L, ss->is_pack_list_visible());
        if (key == "count")   return push_i(L, static_cast<lua_Integer>(ss->get_visible_packs().size()));
    } else if ((kind == SceneObject::ResultsRun || kind == SceneObject::ResultsInfo) && host) {
        if (key == "return_route" && ss) return push_sv(L, ss->results_return_route());
        std::optional<CompletedRunRecord> run;
        if (auto* hist = host->service<IHistoryPort>()) run = hist->last_completed_run();
        if (!run && ss) run = ss->last_completed_run();
        if (run) {
            if (key == "song_id")        return push_sv(L, run->song_id);
            if (key == "pack_id")        return push_sv(L, run->pack_id);
            if (key == "difficulty")     return push_i(L, run->difficulty);
            if (key == "game_mode")      return push_i(L, run->game_mode);
            if (key == "partner_id")     return push_i(L, run->partner_id);
            if (key == "score")          return push_i(L, run->score);
            if (key == "max_pure")       return push_i(L, run->max_pure);
            if (key == "pure")           return push_i(L, run->pure);
            if (key == "far")            return push_i(L, run->far);
            if (key == "lost")           return push_i(L, run->lost);
            if (key == "max_combo" || key == "combo") return push_i(L, run->max_combo);
            if (key == "hp")             return push_n(L, run->hp);
            if (key == "clear_lamp")     { lua_pushstring(L, history_clear_lamp_name(run->clear_lamp)); return 1; }
            if (key == "grade")          return push_sv(L, run->grade);
            if (key == "is_new_best")    return push_b(L, run->is_new_best);
            if (key == "is_new_lamp")    return push_b(L, run->is_new_lamp);
            if (key == "not_saved")      return push_b(L, run->not_saved);
            if (key == "is_custom_song") return push_b(L, run->is_custom_song);
            if (key == "cleared") return push_b(L, static_cast<int32_t>(run->clear_lamp) >= static_cast<int32_t>(ClearLamp::EasyClear));
        }
    } else if (host && (kind == SceneObject::SongChart || (kind == SceneObject::GameChart && gameplay_active))) {
        GameplayChartIdentity chart;
        std::string pack_id;
        if (kind == SceneObject::SongChart && ss) {
            if (const auto sel = ss->current_selection(); sel.active) { chart = {sel.song_id, sel.difficulty}; pack_id = sel.pack_id; }
        } else if (kind == SceneObject::GameChart) {
            chart = game->chart_identity();
            const auto st = game->read_scroll_timing_state();
            if (key == "revision")        return push_i(L, static_cast<lua_Integer>(st.chart_revision));
            if (key == "scroll_speed")    return push_n(L, st.scroll_speed);
            if (key == "scroll_factor")   return push_n(L, st.scroll_factor);
            if (key == "current_bpm")     return push_n(L, st.current_raw_bpm);
            if (key == "effective_bpm")   return push_n(L, st.current_effective_bpm);
            if (key == "audio_offset_ms") return push_i(L, st.audio_offset_ms);
            if (key == "timing_density")  return push_n(L, st.timing_density);
            if (key == "bpm_base" && st.has_bpm_base_override) return push_n(L, st.bpm_base_override);
        }
        if (!chart.song_id.empty()) {
            if (key == "song_id") return push_sv(L, chart.song_id);
            if (key == "difficulty" && chart.difficulty >= 0) return push_i(L, chart.difficulty);
            if (key == "pack_id" && !pack_id.empty()) return push_sv(L, pack_id);
            if (auto* cat = host->service<ICatalogPort>()) {
                if (const auto song = cat->get_song(chart.song_id)) {
                    if ((key == "bpm_base" || key == "catalog_bpm_base") && song->bpm_base > 0.0) return push_n(L, song->bpm_base);
                    if (key == "pack_id" && !song->pack_id.empty()) return push_sv(L, song->pack_id);
                    if (key == "artist") return push_sv(L, song->artist);
                    if (key == "bpm")    return push_sv(L, song->bpm);
                    if (key == "jacket") return push_sv(L, cat->get_jacket_path(chart.song_id, chart.difficulty));
                }
            }
        }
    }
    lua_pushnil(L);
    return 1;
}

int lua_scene_object_write(lua_State* L) {
    auto* host = get_host(L);
    const auto kind = static_cast<SceneObject>(lua_tointeger(L, lua_upvalueindex(1)));
    const auto bound_root = static_cast<ArkNodeHandle>(lua_tointeger(L, lua_upvalueindex(2)));
    const char* key = luaL_checkstring(L, 2);
    const std::string_view key_sv(key);
    const std::string_view role = scene_role_for_object(kind);

    if (bound_root != kInvalidNodeHandle && !is_bound_scene_alive(host, role, bound_root)) {
        char role_buf[64]{};
        const size_t n = std::min(role.size(), sizeof(role_buf) - 1);
        std::memcpy(role_buf, role.data(), n);
        return luaL_error(L, "stale scene handle: cannot write '%s' on retired %s (root=%I)",
                          key, role_buf, static_cast<lua_Integer>(bound_root));
    }

    auto* game = host ? host->service<IGameplayPort>() : nullptr;
    if (kind == SceneObject::GameChart && (key_sv == "scroll_speed" || key_sv == "bpm_base")) {
        if (!game || !is_bound_scene_alive(host, role, bound_root)) {
            return luaL_error(L, "GameScene.Chart property '%s' is unavailable", key);
        }
        const bool is_scroll = (key_sv == "scroll_speed");
        const float scroll_val = is_scroll ? static_cast<float>(luaL_checknumber(L, 3)) : 0.0f;
        std::optional<float> bpm;
        if (!is_scroll && !lua_isnil(L, 3)) bpm = static_cast<float>(luaL_checknumber(L, 3));
        void* expected_raw = (bound_root != kInvalidNodeHandle && host->service<IUiBridgePort>())
                                 ? host->service<IUiBridgePort>()->owner_scene_of(bound_root) : nullptr;
        char err_buf[256]{};
        bool edit_ok = false;
        {
            const ChartEditResult res = is_scroll ? game->set_scroll_speed(scroll_val, 0, expected_raw)
                                                  : game->set_bpm_base_override(bpm, 0, expected_raw);
            edit_ok = res.ok;
            if (!edit_ok) std::snprintf(err_buf, sizeof(err_buf), "%s", res.error.c_str());
        }
        if (!edit_ok) return luaL_error(L, "GameScene.Chart.%s write failed: %s", key, err_buf);
        return 0;
    }

    if (kind == SceneObject::SongPresentation &&
        (key_sv == "title" || key_sv == "Title" || key_sv == "artist" || key_sv == "Artist" ||
         key_sv == "jacket" || key_sv == "Jacket")) {
        auto* ss = host ? host->service<SongSelectService>() : nullptr;
        const std::string_view text = lua_bind::arg_sv(L, 3);
        const bool ok = ss && is_bound_scene_alive(host, role, bound_root) &&
                        ((key_sv == "jacket" || key_sv == "Jacket")
                             ? ss->set_presentation_jacket(text)
                             : ss->set_presentation_text((key_sv == "title" || key_sv == "Title") ? "title" : "artist", text));
        if (!ok) return luaL_error(L, "SongSelect.Presentation property '%s' is unavailable", key);
        return 0;
    }

    if ((kind == SceneObject::WorldPresentation && key_sv == "native_map_hidden") ||
        (kind == SceneObject::CoursePresentation && key_sv == "native_ui_hidden")) {
        const auto* ext = host ? host->find_scene_role(role) : nullptr;
        if (!ext || !ext->set_native_ui_hidden || !is_bound_scene_alive(host, role, bound_root) ||
            !ext->set_native_ui_hidden(lua_toboolean(L, 3) != 0)) {
            return luaL_error(L, "%s.Presentation property '%s' is unavailable", role.data(), key);
        }
        return 0;
    }

    if (kind == SceneObject::ResultsInfo && key_sv == "return_route") {
        auto* ss = host ? host->service<SongSelectService>() : nullptr;
        const char* route = luaL_checkstring(L, 3);
        if (!ss || !is_bound_scene_alive(host, role, bound_root)) {
            return luaL_error(L, "Results.Result.return_route is unavailable");
        }
        ss->set_results_return_route(route);
        return 0;
    }

    const auto field = (kind == SceneObject::Hud) ? hud_field(key_sv) : std::nullopt;
    const bool jacket = (kind == SceneObject::Hud) && (key_sv == "jacket" || key_sv == "Jacket");
    if (!field && !jacket) return luaL_error(L, "scene property '%s' is read-only or unknown", key);
    const std::string_view text = lua_bind::arg_sv(L, 3);
    if (!game || !is_bound_scene_alive(host, role, bound_root) ||
        !(jacket ? game->set_hud_jacket(text) : game->set_hud_text(*field, text))) {
        return luaL_error(L, "GameScene property '%s' is unavailable", key);
    }
    return 0;
}

#include "generated/idl_scenes_lua_bind.generated.hpp"

namespace lua_bind {

void register_scenes_for_mod(lua_State* L_, int ark_backing_idx, int identity_ud_idx) {
    const int ark_idx = lua_absindex(L_, ark_backing_idx);
    const int id_idx = lua_absindex(L_, identity_ud_idx);
    for (const auto name : kPrimaryScenes) {
        push_scene_proxy_table(L_, name, kInvalidNodeHandle);
        lua_setfield(L_, ark_idx, name.data());
    }
    static constexpr SceneCompatAlias kTopLevelCompatAliases[] = {
        {"StartScene", "Start"}, {"MainMenuScene", "MainMenu"},
        {"SongSelectScene", "SongSelect"}, {"NormalGameResultScene", "Results"},
    };
    for (const auto& alias : kTopLevelCompatAliases) {
        lua_getfield(L_, ark_idx, alias.canonical.data());
        lua_setfield(L_, ark_idx, alias.legacy.data());
    }
    push_read_proxy(L_, lua_scene_now_read, id_idx, ark_idx);
    lua_setfield(L_, ark_idx, "Now");

    static constexpr std::pair<const char*, lua_CFunction> kSceneMethods[] = {
        {"bind", lua_scene_alias_bind}, {"of", lua_scenes_of}, {"current", lua_scenes_current},
        {"list", lua_scenes_list}, {"register_type", lua_scenes_register_type},
        {"unregister_type", lua_scenes_unregister_type}, {"list_types", lua_scenes_list_types},
        {"open", lua_scenes_open}, {"close", lua_scenes_close}, {"pop", lua_scenes_close},
        {"return_to_start", lua_scenes_return_to_start}, {"purge_caches", lua_scenes_purge_caches},
    };
    lua_newtable(L_);
    const int methods_idx = lua_gettop(L_);
    for (const auto& [name, fn] : kSceneMethods) {
        lua_pushstring(L_, name);
        push_mod_cfunction(L_, fn, id_idx);
        lua_rawset(L_, methods_idx);
    }

    lua_newtable(L_);
    lua_newtable(L_);
    lua_pushvalue(L_, id_idx);
    lua_pushvalue(L_, ark_idx);
    lua_pushvalue(L_, methods_idx);
    lua_pushcclosure(L_, lua_scene_alias_read, 3);
    lua_setfield(L_, -2, "__index");
    install_namespace_metatable(L_);
    lua_setfield(L_, ark_idx, "scenes");
    lua_remove(L_, methods_idx);
}

void register_scenes(ILuaBindingRegistrar& reg) {
    idl_register_scenes(reg);
    reg.set_per_mod_scenes_hook(&register_scenes_for_mod);
    if (auto* host = dynamic_cast<LuaScriptHost*>(&reg)) {
        host->set_scene_hooks(&scene_api_name, &push_custom_scene_proxy_table_impl,
                              &close_custom_scene_internal_impl, &is_scene_handle_alive_impl);
    }
}

} // namespace lua_bind

} // namespace ark::runtime
