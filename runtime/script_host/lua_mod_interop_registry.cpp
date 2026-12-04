#include "script_host/lua_mod_interop_registry.hpp"

#include "ark/core/mod_bus.hpp"

#include <algorithm>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace ark::runtime {

std::string LuaModInteropRegistry::export_api(lua_State* L,
                                              std::string owner_mod_id,
                                              std::string api_name,
                                              std::string version,
                                              int table_ref) {
    const std::string key = owner_mod_id + ":" + api_name;
    auto it = exported_lua_apis_.find(key);
    if (it != exported_lua_apis_.end() && it->second.table_ref != LUA_NOREF && L) {
        luaL_unref(L, LUA_REGISTRYINDEX, it->second.table_ref);
    }
    exported_lua_apis_[key] = ExportedLuaApi{
        std::move(owner_mod_id), std::move(api_name), std::move(version), table_ref};
    return key;
}

bool LuaModInteropRegistry::unexport_api(lua_State* L,
                                         std::string_view owner_mod_id,
                                         std::string_view api_name,
                                         std::string* out_key) {
    std::string key;
    key.reserve(owner_mod_id.size() + 1 + api_name.size());
    key.append(owner_mod_id);
    key.push_back(':');
    key.append(api_name);
    const auto it = exported_lua_apis_.find(key);
    if (it == exported_lua_apis_.end()) return false;
    if (L && it->second.table_ref != LUA_NOREF) {
        luaL_unref(L, LUA_REGISTRYINDEX, it->second.table_ref);
    }
    exported_lua_apis_.erase(it);
    if (out_key) *out_key = std::move(key);
    return true;
}

const ExportedLuaApi* LuaModInteropRegistry::find_exported_api(std::string_view qualified_key) const {
    const auto it = exported_lua_apis_.find(std::string(qualified_key));
    return it == exported_lua_apis_.end() ? nullptr : &it->second;
}

bool LuaModInteropRegistry::has_exported_api(std::string_view qualified_key) const {
    return exported_lua_apis_.find(std::string(qualified_key)) != exported_lua_apis_.end();
}

bool LuaModInteropRegistry::has_exported_apis_for_owner(std::string_view owner_mod_id) const {
    for (const auto& [_, rec] : exported_lua_apis_) {
        if (rec.owner_mod_id == owner_mod_id) return true;
    }
    return false;
}

std::vector<ExportedLuaApi> LuaModInteropRegistry::list_exported_apis(std::string_view owner_filter) const {
    std::vector<ExportedLuaApi> out;
    out.reserve(exported_lua_apis_.size());
    for (const auto& [_, rec] : exported_lua_apis_) {
        if (!owner_filter.empty() && rec.owner_mod_id != owner_filter) continue;
        out.push_back(rec);
    }
    return out;
}

void LuaModInteropRegistry::add_event_sub(ModBusLuaSub sub) {
    mod_event_subs_.push_back(std::move(sub));
}

bool LuaModInteropRegistry::is_event_sub_live(uint64_t local_handle, int cb_ref) const {
    return std::any_of(
        mod_event_subs_.begin(), mod_event_subs_.end(),
        [&](const ModBusLuaSub& s) { return s.local_handle == local_handle && s.cb_ref == cb_ref; });
}

bool LuaModInteropRegistry::remove_event_sub(lua_State* L,
                                             core::ModBus* mod_bus,
                                             uint64_t local_handle,
                                             std::string_view caller_owner) {
    for (auto it = mod_event_subs_.begin(); it != mod_event_subs_.end(); ++it) {
        if (it->local_handle == local_handle &&
            (caller_owner.empty() || it->owner_mod_id == caller_owner)) {
            if (it->bus_handle != 0 && mod_bus) {
                mod_bus->unsubscribe(it->bus_handle, it->owner_mod_id);
            }
            if (L && it->cb_ref != LUA_NOREF) {
                luaL_unref(L, LUA_REGISTRYINDEX, it->cb_ref);
            }
            mod_event_subs_.erase(it);
            return true;
        }
    }
    return false;
}

std::vector<LuaModInteropRegistry::LocalSubTarget> LuaModInteropRegistry::matching_event_subs(
    std::string_view topic) const {
    std::vector<LocalSubTarget> targets;
    for (const auto& s : mod_event_subs_) {
        if (s.topic == topic || s.topic == "*") {
            targets.push_back({s.local_handle, s.cb_ref, s.owner_mod_id});
        }
    }
    return targets;
}

void LuaModInteropRegistry::prune_mod(lua_State* L,
                                      core::ModBus* mod_bus,
                                      std::string_view mod_id,
                                      const DescriptorUnregistrar& unreg) {
    for (auto it = exported_lua_apis_.begin(); it != exported_lua_apis_.end();) {
        if (it->second.owner_mod_id == mod_id) {
            const std::string key = it->first;
            if (L && it->second.table_ref != LUA_NOREF) {
                luaL_unref(L, LUA_REGISTRYINDEX, it->second.table_ref);
            }
            it = exported_lua_apis_.erase(it);
            if (unreg) unreg("mod_api", key, mod_id);
        } else {
            ++it;
        }
    }

    std::erase_if(dispatch_registrations_, [&](const DispatchRegistration& endpoint) {
        if (endpoint.owner != mod_id) return false;
        if (mod_bus) mod_bus->unregister_dispatch(endpoint.handle, endpoint.owner);
        return true;
    });

    mod_event_subs_.erase(
        std::remove_if(mod_event_subs_.begin(), mod_event_subs_.end(),
                       [&](const ModBusLuaSub& s) {
                           if (s.owner_mod_id == mod_id) {
                               if (s.bus_handle != 0 && mod_bus) {
                                   mod_bus->unsubscribe(s.bus_handle, s.owner_mod_id);
                               }
                               if (L && s.cb_ref != LUA_NOREF) {
                                   luaL_unref(L, LUA_REGISTRYINDEX, s.cb_ref);
                               }
                               return true;
                           }
                           return false;
                       }),
        mod_event_subs_.end());
}

void LuaModInteropRegistry::clear_all(core::ModBus* mod_bus) {
    if (mod_bus) {
        for (const auto& s : mod_event_subs_) {
            if (s.bus_handle != 0) {
                mod_bus->unsubscribe(s.bus_handle, s.owner_mod_id);
            }
        }
    }
    if (mod_bus) {
        for (const auto& endpoint : dispatch_registrations_) {
            mod_bus->unregister_dispatch(endpoint.handle, endpoint.owner);
        }
    }
    dispatch_registrations_.clear();
    mod_event_subs_.clear();
    exported_lua_apis_.clear();
}

} // namespace ark::runtime
