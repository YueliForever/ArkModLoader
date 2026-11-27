#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ark/core/manifest.hpp"
#include "ark/core/mod_bus.hpp"
#include "data/json.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "host/registry_port.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;

namespace {

bool split_mod_api_key(std::string_view arg1,
                       std::optional<std::string_view> arg2,
                       std::string& out_owner,
                       std::string& out_name) {
    if (arg2 && !arg2->empty()) {
        if (arg1.empty()) return false;
        out_owner = std::string(arg1);
        out_name = std::string(*arg2);
        return true;
    }
    const size_t colon = arg1.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 >= arg1.size()) return false;
    out_owner = std::string(arg1.substr(0, colon));
    out_name = std::string(arg1.substr(colon + 1));
    return true;
}

void encode_lua_value_json(lua_State* L, int idx, int depth, std::string& out) {
    idx = lua_absindex(L, idx);
    if (depth > 8) { out.append("null"); return; }
    switch (lua_type(L, idx)) {
        case LUA_TBOOLEAN:
            out.append(lua_toboolean(L, idx) ? "true" : "false");
            return;
        case LUA_TNUMBER: {
            if (lua_isinteger(L, idx)) {
                out.append(std::to_string(static_cast<long long>(lua_tointeger(L, idx))));
            } else {
                const double v = static_cast<double>(lua_tonumber(L, idx));
                if (std::isfinite(v)) {
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "%.12g", v);
                    out.append(buf);
                } else {
                    out.append("null");
                }
            }
            return;
        }
        case LUA_TSTRING: {
            size_t len = 0;
            const char* s = lua_tolstring(L, idx, &len);
            json::serialize_string(std::string_view(s ? s : "", len), out);
            return;
        }
        case LUA_TTABLE: {
            size_t arr_len = 0;
            bool is_array = true;
            lua_pushnil(L);
            while (lua_next(L, idx) != 0) {
                if (lua_isinteger(L, -2) && lua_tointeger(L, -2) >= 1) {
                    const auto k = static_cast<size_t>(lua_tointeger(L, -2));
                    if (k > arr_len) arr_len = k;
                } else {
                    is_array = false;
                }
                lua_pop(L, 1);
            }
            if (is_array && arr_len > 0) {
                out.push_back('[');
                for (size_t i = 1; i <= arr_len; ++i) {
                    if (i > 1) out.push_back(',');
                    lua_geti(L, idx, static_cast<lua_Integer>(i));
                    encode_lua_value_json(L, -1, depth + 1, out);
                    lua_pop(L, 1);
                }
                out.push_back(']');
            } else {
                out.push_back('{');
                bool first = true;
                lua_pushnil(L);
                while (lua_next(L, idx) != 0) {
                    if (lua_type(L, -2) == LUA_TSTRING) {
                        if (!first) out.push_back(',');
                        first = false;
                        size_t klen = 0;
                        const char* k = lua_tolstring(L, -2, &klen);
                        json::serialize_string(std::string_view(k ? k : "", klen), out);
                        out.push_back(':');
                        encode_lua_value_json(L, -1, depth + 1, out);
                    }
                    lua_pop(L, 1);
                }
                out.push_back('}');
            }
            return;
        }
        default:
            out.append("null");
            return;
    }
}

void push_mod_api_entry(lua_State* L, int& idx, const std::string& owner, const std::string& name,
                        const std::string& version, const char* kind) {
    const std::string qid = owner + ":" + name;
    lua_createtable(L, 0, 5);
    lua_pushstring(L, qid.c_str());     lua_setfield(L, -2, "qualified_id");
    lua_pushstring(L, owner.c_str());   lua_setfield(L, -2, "owner_mod_id");
    lua_pushstring(L, name.c_str());    lua_setfield(L, -2, "api_name");
    lua_pushstring(L, version.c_str()); lua_setfield(L, -2, "version");
    lua_pushstring(L, kind);            lua_setfield(L, -2, "kind");
    lua_rawseti(L, -2, idx++);
}

void invoke_mod_event_cb(LuaScriptHost* host, lua_State* vm, int ref, const std::string& owner,
                         std::string_view topic, std::string_view sender, std::string_view payload) {
    LuaScriptHost::ScopedModExecution exec(host, owner, "lua.mods.on_event", false);
    host->reset_watchdog();
    lua_rawgeti(vm, LUA_REGISTRYINDEX, ref);
    lua_pushlstring(vm, topic.data(), topic.size());
    lua_pushlstring(vm, sender.data(), sender.size());
    lua_pushlstring(vm, payload.data(), payload.size());
    if (lua_pcall(vm, 3, 0, 0) != LUA_OK) {
        exec.mark_error();
        const char* err = lua_tostring(vm, -1);
        host->log(ARK_LOG_ERROR, "ark.mods.on_event error (" + owner + "): " + (err ? err : "unknown"));
        lua_pop(vm, 1);
    }
}

std::string owner_or_unknown(lua_State* L) {
    const auto& id = caller_mod_id(L);
    return id.empty() ? "unknown" : id;
}

} // namespace

int lua_mods_export(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return 0;
    const char* api_name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    const char* version = luaL_optstring(L, 3, "1.0.0");

    const std::string owner = owner_or_unknown(L);
    if (!is_valid_registry_local_name(api_name)) {
        lua_pushnil(L); lua_pushstring(L, "invalid api_name"); return 2;
    }
    if (!core::SemVer::parse(version)) {
        lua_pushnil(L); lua_pushstring(L, "invalid semver version"); return 2;
    }

    lua_pushvalue(L, 2);
    const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    const std::string key = host->mod_interop().export_api(L, owner, api_name, version, ref);
    if (auto* reg = host->service<IRegistryPort>()) {
        TypeDescriptor td;
        td.kind = "mod_api"; td.id = key; td.owner_mod_id = owner; td.version = version;
        td.description = "Mod-exported Lua API"; td.access_tier = AccessTier::Standard;
        td.attributes["runtime"] = "lua";
        (void)reg->register_or_update_internal(std::move(td));
    }
    lua_pushstring(L, key.c_str());
    return 1;
}

int lua_mods_unexport(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushboolean(L, 0); return 1; }
    const char* api_name = luaL_checkstring(L, 1);
    const std::string owner = owner_or_unknown(L);
    std::string key;
    if (!host->mod_interop().unexport_api(L, owner, api_name, &key)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (auto* reg = host->service<IRegistryPort>()) reg->unregister_descriptor("mod_api", key, owner);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_mods_require(lua_State* L) {
    auto* host = get_host(L);
    if (!host) return 0;
    const char* arg1 = luaL_checkstring(L, 1);
    const bool has_colon = std::strchr(arg1, ':') != nullptr;
    const char* arg2 = has_colon ? nullptr : luaL_checkstring(L, 2);
    const char* min_ver_str = luaL_optstring(L, has_colon ? 2 : 3, nullptr);

    std::string owner, name;
    if (!split_mod_api_key(arg1, arg2 ? std::optional<std::string_view>(arg2) : std::nullopt, owner, name)) {
        lua_pushnil(L); lua_pushstring(L, "expected '<mod_id>:<api_name>' or (mod_id, api_name)"); return 2;
    }
    const std::string key = owner + ":" + name;
    const auto* rec = host->mod_interop().find_exported_api(key);
    if (!rec || rec->table_ref == LUA_NOREF) {
        lua_pushnil(L); lua_pushfstring(L, "mod API not found: %s", key.c_str()); return 2;
    }
    if (min_ver_str && min_ver_str[0] != '\0') {
        auto req_v = core::SemVer::parse(min_ver_str);
        auto have_v = core::SemVer::parse(rec->version);
        if (!req_v || !have_v || *have_v < *req_v) {
            lua_pushnil(L);
            lua_pushfstring(L, "mod API '%s' version %s < required %s", key.c_str(), rec->version.c_str(), min_ver_str);
            return 2;
        }
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, rec->table_ref);
    return 1;
}

int lua_mods_has_api(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushboolean(L, 0); return 1; }
    const char* arg1 = luaL_checkstring(L, 1);
    const char* arg2 = luaL_optstring(L, 2, nullptr);
    std::string owner, name;
    if (!split_mod_api_key(arg1, arg2 ? std::optional<std::string_view>(arg2) : std::nullopt, owner, name)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    ArkModApiExport exp{};
    const bool found = host->mod_interop().has_exported_api(owner + ":" + name) ||
                       (host->mod_bus() && host->mod_bus()->import_native_api(owner, name, 0, &exp));
    lua_pushboolean(L, found ? 1 : 0);
    return 1;
}

int lua_mods_list_apis(lua_State* L) {
    auto* host = get_host(L);
    lua_newtable(L);
    if (!host) return 1;
    const char* owner_filter = luaL_optstring(L, 1, "");
    const std::string_view filter(owner_filter ? owner_filter : "");
    int idx = 1;
    for (const auto& rec : host->mod_interop().list_exported_apis(filter)) {
        push_mod_api_entry(L, idx, rec.owner_mod_id, rec.api_name, rec.version, "lua");
    }
    if (host->mod_bus()) {
        for (const auto& rec : host->mod_bus()->list_native_apis(filter)) {
            const std::string ver = std::to_string(rec.api_version >> 16) + "." +
                                    std::to_string(rec.api_version & 0xFFFFu) + ".0";
            push_mod_api_entry(L, idx, rec.owner_mod_id, rec.api_name, ver, "native");
        }
    }
    return 1;
}

int lua_mods_emit(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushinteger(L, 0); return 1; }
    const char* topic = luaL_checkstring(L, 1);
    std::string payload;
    if (lua_gettop(L) >= 2 && !lua_isnoneornil(L, 2)) {
        if (lua_type(L, 2) == LUA_TSTRING) {
            size_t len = 0;
            if (const char* s = lua_tolstring(L, 2, &len)) payload.assign(s, len);
        } else {
            encode_lua_value_json(L, 2, 0, payload);
        }
    }
    const std::string sender = owner_or_unknown(L);
    if (host->mod_bus()) {
        lua_pushinteger(L, static_cast<lua_Integer>(host->mod_bus()->publish(sender, topic, payload)));
        return 1;
    }
    const auto vm_tok = host->vm_token();
    size_t delivered = 0;
    for (const auto& t : host->mod_interop().matching_event_subs(topic)) {
        if (host->vm_state() != L || host->vm_token() != vm_tok) break;
        if (!host->mod_interop().is_event_sub_live(t.handle, t.ref)) continue;
        invoke_mod_event_cb(host, L, t.ref, t.owner, topic, sender, payload);
        ++delivered;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(delivered));
    return 1;
}

int lua_mods_on_event(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushinteger(L, 0); return 1; }
    const char* topic = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const std::string owner = owner_or_unknown(L);
    lua_pushvalue(L, 2);
    const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    const uint64_t local_handle = host->mod_interop().allocate_event_handle();

    uint64_t bus_handle = 0;
    if (host->mod_bus()) {
        std::weak_ptr<bool> weak_token = host->vm_token();
        bus_handle = host->mod_bus()->subscribe(
            owner, topic,
            [host, weak_token, local_handle, ref, owner](std::string_view ev_topic,
                                                         std::string_view sender,
                                                         std::string_view payload) {
                auto tok = weak_token.lock();
                if (!tok) return;
                std::lock_guard lock(host->vm_mutex());
                lua_State* vm = host->vm_state();
                if (!vm || host->vm_token() != tok) return;
                if (!host->mod_interop().is_event_sub_live(local_handle, ref)) return;
                invoke_mod_event_cb(host, vm, ref, owner, ev_topic, sender, payload);
            });
        if (bus_handle == 0) {
            luaL_unref(L, LUA_REGISTRYINDEX, ref);
            lua_pushinteger(L, 0);
            return 1;
        }
    }
    host->mod_interop().add_event_sub(ModBusLuaSub{local_handle, bus_handle, owner, topic, ref});
    lua_pushinteger(L, static_cast<lua_Integer>(local_handle));
    return 1;
}

int lua_mods_off_event(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushboolean(L, 0); return 1; }
    const uint64_t h = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, host->mod_interop().remove_event_sub(L, host->mod_bus(), h, caller_mod_id(L)) ? 1 : 0);
    return 1;
}

int lua_mods_is_loaded(lua_State* L) {
    auto* host = get_host(L);
    if (!host) { lua_pushboolean(L, 0); return 1; }
    const char* mod_id = luaL_checkstring(L, 1);
    if (auto* mgr = host->service<HotReloadManager>()) {
        for (const auto& m : mgr->list_mods()) {
            if (m.id == mod_id) { lua_pushboolean(L, m.loaded ? 1 : 0); return 1; }
        }
    }
    const bool loaded = host->has_mod_capability_entry(mod_id) ||
                        host->mod_interop().has_exported_apis_for_owner(mod_id);
    lua_pushboolean(L, loaded ? 1 : 0);
    return 1;
}

#include "generated/idl_mods_lua_bind.generated.hpp"

namespace lua_bind {

void register_mods(ILuaBindingRegistrar& reg) {
    idl_register_mods(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
