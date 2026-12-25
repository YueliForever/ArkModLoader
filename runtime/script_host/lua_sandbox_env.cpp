#include "script_host/lua_sandbox_env.hpp"

#include "ark/core/fs_utf8.hpp"
#include "ark/core/manifest.hpp"
#include "lua_stdlib_bundle.hpp"
#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/lua_script_host.hpp"
#include "script_host/native_lua_bridge_adapter.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <new>
#include <sstream>

#include "lauxlib.h"
#include "lua.h"

namespace ark::runtime {

int LuaSandboxEnv::lua_capability_gate_trampoline(lua_State* L) {
    const auto* id = lua_bind::get_mod_identity(L, 1);
    const auto* marker = static_cast<const OwnedFunctionSpec* const*>(lua_touserdata(L, lua_upvalueindex(2)));
    const auto* entry = marker ? *marker : nullptr;
    const auto* spec = entry ? &entry->spec : nullptr;
    if (!id || !id->host || !spec || !spec->fn) {
        lua_pushnil(L);
        lua_pushliteral(L, "LuaScriptHost unavailable");
        return 2;
    }
    const char* api_label = entry->full_name.c_str();
    if (spec->auto_gate_capability &&
        spec->required_capability != ARK_CAP_NONE &&
        !id->host->has_capability(id->mod_id, spec->required_capability)) {
        lua_pushnil(L);
        lua_pushfstring(L, "missing required capability for '%s'", api_label);
        return 2;
    }
    if (spec->stability == LuaApiStability::Experimental &&
        !id->host->allows_experimental_apis(id->mod_id)) {
        lua_pushnil(L);
        lua_pushfstring(
            L,
            "experimental API '%s' requires '\"experimental_apis\": true' in mod.json (ADR-003)",
            api_label);
        return 2;
    }
    if (spec->stability == LuaApiStability::Deprecated) {
        id->host->warn_deprecated_api_once(id->mod_id, api_label);
    }
    return spec->fn(L);
}

namespace {

int lua_readonly_newindex(lua_State* L) {
    return luaL_error(L, "attempt to modify read-only Ark API table");
}

int lua_readonly_next(lua_State* L) {
    lua_settop(L, 2);
    if (lua_next(L, lua_upvalueindex(1)) != 0) {
        return 2;
    }
    lua_pushnil(L);
    return 1;
}

int lua_readonly_pairs(lua_State* L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushcclosure(L, lua_readonly_next, 1);
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

int lua_readonly_len(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(lua_rawlen(L, lua_upvalueindex(1))));
    return 1;
}

int lua_sandbox_rawset(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checkany(L, 2);
    luaL_checkany(L, 3);
    if (lua_getmetatable(L, 1)) {
        lua_getfield(L, -1, "__metatable");
        bool blocked = false;
        if (lua_type(L, -1) == LUA_TSTRING) {
            const std::string_view tag = lua_tostring(L, -1);
            blocked = (tag == lua_bind::kReadOnlyProxyMetaTag || tag == lua_bind::kLockedMetaTag);
        }
        lua_pop(L, 2);
        if (blocked) {
            return luaL_error(L, "attempt to modify read-only Ark API table via rawset");
        }
    }
    lua_settop(L, 3);
    lua_rawset(L, 1);
    return 1;
}

bool normalize_sandbox_module_path(std::string_view raw, std::string& out_rel) {
    if (raw.empty() || raw.size() > 128u) return false;
    if (raw.ends_with(".lua")) raw.remove_suffix(4);
    if (raw.empty()) return false;
    if (raw.front() == '/' || raw.front() == '.' || raw.back() == '/' || raw.back() == '.') return false;

    std::string rel;
    rel.reserve(raw.size());
    bool prev_sep = false;
    for (char ch : raw) {
        if (ch == '.' || ch == '/') {
            if (prev_sep) return false; // rejects ".." and "//"
            rel.push_back('/');
            prev_sep = true;
            continue;
        }
        const unsigned char uc = static_cast<unsigned char>(ch);
        if (!std::isalnum(uc) && ch != '_' && ch != '-') return false;
        rel.push_back(ch);
        prev_sep = false;
    }
    if (rel.empty() || prev_sep) return false;
    out_rel = std::move(rel);
    return true;
}

bool is_path_strictly_inside_root(const std::filesystem::path& root_canon,
                                  const std::filesystem::path& target_canon) {
    auto r_it = root_canon.begin();
    auto t_it = target_canon.begin();
    for (; r_it != root_canon.end(); ++r_it, ++t_it) {
        if (t_it == target_canon.end() || *t_it != *r_it) return false;
    }
    return t_it != target_canon.end();
}

void push_readonly_table_proxy(lua_State* L, int backing_idx, const char* meta_tag);

void push_readonly_stdlib_value(lua_State* L, int val_idx, int depth = 0) {
    if (depth > 8 || !lua_istable(L, val_idx)) {
        lua_pushvalue(L, val_idx);
        return;
    }
    luaL_checkstack(L, 12, "ark_stdlib proxy stack overflow");
    const int src = lua_absindex(L, val_idx);
    lua_newtable(L);
    const int backing = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, src) != 0) {
        lua_pushvalue(L, -2);
        push_readonly_stdlib_value(L, -2, depth + 1);
        lua_rawset(L, backing);
        lua_pop(L, 1);
    }
    push_readonly_table_proxy(L, backing, lua_bind::kReadOnlyProxyMetaTag);
    lua_remove(L, backing);
}

// Helper so all C++ RAII locals (std::string, fs::path, std::ifstream) are destroyed
// before lua_error() performs longjmp. On error, pushes the error message onto the Lua stack
// and returns -1; on success, leaves the module result on the stack and returns 1.
int lua_sandbox_require_impl(lua_State* L) {
    size_t name_len = 0;
    const char* raw_cstr = luaL_checklstring(L, 1, &name_len);
    const std::string_view raw_name(raw_cstr, name_len);

    const auto* id = lua_bind::get_mod_identity(L, 1);
    const int env_upval = lua_upvalueindex(2);
    const int loaded_upval = lua_upvalueindex(3);
    if (lua_isnil(L, loaded_upval)) {
        lua_newtable(L);
        lua_replace(L, loaded_upval);
    }

    auto fail = [L](const std::string& msg) -> int {
        lua_pushlstring(L, msg.data(), msg.size());
        return -1;
    };

    if (!id || !id->host) {
        return fail("require('" + std::string(raw_name) + "'): mod sandbox host unavailable");
    }

    std::string rel;
    if (!normalize_sandbox_module_path(raw_name, rel)) {
        return fail("require('" + std::string(raw_name) + "'): invalid or unsafe module path");
    }

    // The private cache itself marks an in-progress load. No module can
    // return this table. False is a valid, cached module result.
    lua_pushlstring(L, rel.data(), rel.size());
    lua_rawget(L, loaded_upval);
    if (lua_rawequal(L, -1, loaded_upval)) {
        lua_pop(L, 1);
        return fail("require('" + std::string(raw_name) + "'): circular module dependency detected");
    }
    if (!lua_isnil(L, -1)) return 1;
    lua_pop(L, 1);

    /* Embedded read-only standard library namespace (`ark_stdlib` / `ark_stdlib.*`).
     * Never falls through to host filesystem or mod script root. */
    if (rel == "ark_stdlib" || rel.starts_with("ark_stdlib/")) {
        const auto* mod = find_lua_stdlib_module(rel);
        if (!mod || !mod->source) {
            return fail("require('" + std::string(raw_name) + "'): unknown ark_stdlib module");
        }
        lua_pushlstring(L, rel.data(), rel.size());
        lua_pushvalue(L, loaded_upval);
        lua_rawset(L, loaded_upval);

        const std::string chunk_name = "@" + rel + ".lua";
        if (luaL_loadbufferx(L, mod->source, mod->size, chunk_name.c_str(), "t") != LUA_OK) {
            lua_pushlstring(L, rel.data(), rel.size());
            lua_pushnil(L);
            lua_rawset(L, loaded_upval);
            return -1;
        }
        lua_pushvalue(L, env_upval);
        if (!lua_setupvalue(L, -2, 1)) {
            lua_pop(L, 1);
        }
        if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
            lua_pushlstring(L, rel.data(), rel.size());
            lua_pushnil(L);
            lua_rawset(L, loaded_upval);
            return -1;
        }
        lua_pushlstring(L, rel.data(), rel.size());
        lua_pushnil(L);
        lua_rawset(L, loaded_upval);

        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_pushboolean(L, 1);
        } else if (lua_istable(L, -1)) {
            push_readonly_stdlib_value(L, -1);
            lua_remove(L, -2);
        }
        lua_pushlstring(L, rel.data(), rel.size());
        lua_pushvalue(L, -2);
        lua_rawset(L, loaded_upval);
        return 1;
    }

    std::string code;
    const auto embedded = id->host->embedded_manager_reader();
    if (embedded) {
        const std::string prefix = "ark.mod_manager/" + rel;
        if (!embedded(prefix + ".lua", code) && !embedded(prefix + "/init.lua", code)) {
            return fail("require('" + std::string(raw_name) + "'): embedded module not found");
        }
    } else {
        const std::string root_str = id->host->mod_script_root(id->mod_id);
        if (root_str.empty()) {
            return fail("require('" + std::string(raw_name) + "'): mod has no script root directory");
        }

        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path root_canon = fs::weakly_canonical(core::path_from_utf8(root_str), ec);
        if (ec || root_canon.empty()) {
            return fail("require('" + std::string(raw_name) + "'): invalid mod root directory");
        }

        const fs::path cand1 = root_canon / core::path_from_utf8(rel + ".lua");
        const fs::path cand2 = root_canon / core::path_from_utf8(rel) / "init.lua";
        fs::path chosen;
        for (const fs::path& cand : {cand1, cand2}) {
            std::error_code cec;
            if (!fs::is_regular_file(cand, cec) || cec) continue;
            const fs::path canon = fs::weakly_canonical(cand, cec);
            if (cec || !is_path_strictly_inside_root(root_canon, canon)) continue;
            chosen = canon;
            break;
        }
        if (chosen.empty()) {
            return fail("require('" + std::string(raw_name) + "'): module not found in mod directory");
        }

        constexpr uintmax_t kMaxModuleBytes = 2u * 1024u * 1024u;
        const uintmax_t fsize = fs::file_size(chosen, ec);
        if (ec || fsize > kMaxModuleBytes) {
            return fail("require('" + std::string(raw_name) + "'): module file exceeds size limit");
        }

        {
            std::ifstream ifs(chosen, std::ios::binary);
            if (!ifs) {
                return fail("require('" + std::string(raw_name) + "'): failed to open module file");
            }
            std::ostringstream ss;
            ss << ifs.rdbuf();
            code = ss.str();
        }
    }

    lua_pushlstring(L, rel.data(), rel.size());
    lua_pushvalue(L, loaded_upval);
    lua_rawset(L, loaded_upval);

    const std::string chunk_name = "@" + id->mod_id + "/" + rel + ".lua";
    /* Strictly text-only ("t") — blocks precompiled Lua bytecode inside sandbox! */
    if (luaL_loadbufferx(L, code.data(), code.size(), chunk_name.c_str(), "t") != LUA_OK) {
        lua_pushlstring(L, rel.data(), rel.size());
        lua_pushnil(L);
        lua_rawset(L, loaded_upval);
        return -1;
    }

    lua_pushvalue(L, env_upval);
    if (!lua_setupvalue(L, -2, 1)) {
        lua_pop(L, 1);
    }

    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        lua_pushlstring(L, rel.data(), rel.size());
        lua_pushnil(L);
        lua_rawset(L, loaded_upval);
        return -1;
    }

    /* Clear loading guard */
    lua_pushlstring(L, rel.data(), rel.size());
    lua_pushnil(L);
    lua_rawset(L, loaded_upval);

    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushboolean(L, 1);
    }
    lua_pushlstring(L, rel.data(), rel.size());
    lua_pushvalue(L, -2);
    lua_rawset(L, loaded_upval);
    return 1;
}

int lua_sandbox_require(lua_State* L) {
    const int rc = lua_sandbox_require_impl(L);
    if (rc < 0) return lua_error(L);
    return rc;
}

void push_shallow_table_copy(lua_State* L, int src_idx) {
    const int src = lua_absindex(L, src_idx);
    lua_newtable(L);
    const int dst = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, src) != 0) {
        lua_pushvalue(L, -2);
        lua_insert(L, -2);
        lua_rawset(L, dst);
    }
}

void push_readonly_table_proxy(lua_State* L, int backing_idx, const char* meta_tag) {
    const int backing = lua_absindex(L, backing_idx);
    lua_newtable(L); // proxy
    lua_newtable(L); // metatable
    lua_pushvalue(L, backing);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, lua_readonly_newindex);
    lua_setfield(L, -2, "__newindex");
    lua_pushvalue(L, backing);
    lua_pushcclosure(L, lua_readonly_pairs, 1);
    lua_setfield(L, -2, "__pairs");
    lua_pushvalue(L, backing);
    lua_pushcclosure(L, lua_readonly_len, 1);
    lua_setfield(L, -2, "__len");
    lua_pushstring(L, meta_tag);
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
}

void build_mod_ark_proxy(lua_State* L, int template_idx, int identity_ud_idx, int depth);

void push_bound_template_value(lua_State* L, int val_idx, int identity_ud_idx, int depth) {
    const int val = lua_absindex(L, val_idx);
    const int id_ud = lua_absindex(L, identity_ud_idx);
    if (auto* native_marker = static_cast<NativeLuaBridgeAdapter::NativeLuaFnMarker*>(
            luaL_testudata(L, val, NativeLuaBridgeAdapter::kNativeLuaFnMarkerMetaName));
        native_marker && native_marker->entry) {
        lua_pushvalue(L, id_ud);
        lua_pushvalue(L, val); // The closure keeps the marker alive until GC.
        lua_pushcclosure(L, NativeLuaBridgeAdapter::lua_native_bridge_trampoline, 2);
    } else if (luaL_testudata(L, val, LuaSandboxEnv::kGatedFnMarkerMetaName)) {
        lua_pushvalue(L, id_ud);
        lua_pushvalue(L, val);
        lua_pushcclosure(L, LuaSandboxEnv::lua_capability_gate_trampoline, 2);
    } else if (lua_iscfunction(L, val)) {
        lua_bind::push_mod_cfunction(L, lua_tocfunction(L, val), id_ud);
    } else if (lua_istable(L, val)) {
        build_mod_ark_proxy(L, val, id_ud, depth);
    } else {
        lua_pushvalue(L, val);
    }
}

void build_mod_ark_proxy(lua_State* L, int template_idx, int identity_ud_idx, int depth) {
    luaL_checkstack(L, 16, "ark proxy build stack overflow");
    const int src = lua_absindex(L, template_idx);
    const int id_ud = lua_absindex(L, identity_ud_idx);

    lua_newtable(L);
    const int backing = lua_gettop(L);

    lua_pushnil(L);
    while (lua_next(L, src) != 0) {
        lua_pushvalue(L, -2); // push key copy
        push_bound_template_value(L, -2, id_ud, depth + 1);
        lua_rawset(L, backing);
        lua_pop(L, 1); // pop value, keep key
    }

    push_readonly_table_proxy(L, backing, lua_bind::kReadOnlyProxyMetaTag);
    lua_remove(L, backing); // leave only proxy on top
}

int lua_ark_root_index(lua_State* L) {
    const int id_ud = lua_upvalueindex(1);
    const int cache = lua_upvalueindex(2);
    const int tpl = lua_upvalueindex(3);
    auto* env = static_cast<LuaSandboxEnv*>(lua_touserdata(L, lua_upvalueindex(4)));

    lua_pushvalue(L, 2);
    lua_rawget(L, cache);
    if (!lua_isnil(L, -1)) {
        return 1;
    }
    lua_pop(L, 1);

    if (env && lua_type(L, 2) == LUA_TSTRING) {
        size_t klen = 0;
        const char* kstr = lua_tolstring(L, 2, &klen);
        if (kstr && klen > 0) {
            env->materialize_top_key_locked(L, std::string_view(kstr, klen));
        }
    }

    lua_pushvalue(L, 2);
    lua_rawget(L, tpl);
    if (lua_isnil(L, -1)) {
        return 1;
    }

    push_bound_template_value(L, lua_gettop(L), id_ud, 1);
    lua_remove(L, -2); // remove raw template value, keep bound proxy/closure

    lua_pushvalue(L, 2);
    lua_pushvalue(L, -2);
    lua_rawset(L, cache);
    return 1;
}

int lua_ark_root_pairs(lua_State* L) {
    const int id_ud = lua_upvalueindex(1);
    const int cache = lua_upvalueindex(2);
    const int tpl = lua_upvalueindex(3);
    auto* env = static_cast<LuaSandboxEnv*>(lua_touserdata(L, lua_upvalueindex(4)));
    if (env) {
        env->materialize_all_namespaces_locked(L);
    }

    lua_pushnil(L);
    while (lua_next(L, tpl) != 0) {
        lua_pushvalue(L, -2);
        lua_rawget(L, cache);
        const bool cached = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (!cached) {
            lua_pushvalue(L, -2); // key copy
            push_bound_template_value(L, -2, id_ud, 1);
            lua_rawset(L, cache);
        }
        lua_pop(L, 1); // pop tpl_val, keep key
    }

    lua_pushvalue(L, cache);
    lua_pushcclosure(L, lua_readonly_next, 1);
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

int push_lazy_mod_ark_proxy(lua_State* L, int template_idx, int identity_ud_idx, LuaSandboxEnv* env) {
    const int tpl = lua_absindex(L, template_idx);
    const int id_ud = lua_absindex(L, identity_ud_idx);

    lua_newtable(L); // per-mod lazy cache
    const int cache = lua_gettop(L);
    lua_pushvalue(L, cache);
    const int cache_ref = luaL_ref(L, LUA_REGISTRYINDEX);

    lua_newtable(L); // empty read-only root `ark` proxy
    lua_newtable(L); // metatable

    lua_pushvalue(L, id_ud);
    lua_pushvalue(L, cache);
    lua_pushvalue(L, tpl);
    lua_pushlightuserdata(L, env);
    lua_pushcclosure(L, lua_ark_root_index, 4);
    lua_setfield(L, -2, "__index");

    lua_pushcfunction(L, lua_readonly_newindex);
    lua_setfield(L, -2, "__newindex");

    lua_pushvalue(L, id_ud);
    lua_pushvalue(L, cache);
    lua_pushvalue(L, tpl);
    lua_pushlightuserdata(L, env);
    lua_pushcclosure(L, lua_ark_root_pairs, 4);
    lua_setfield(L, -2, "__pairs");

    lua_pushstring(L, lua_bind::kReadOnlyProxyMetaTag);
    lua_setfield(L, -2, "__metatable");

    lua_setmetatable(L, -2);
    lua_remove(L, cache);
    return cache_ref;
}

lua_State* main_thread_state(lua_State* L) {
    if (!L) return nullptr;
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    lua_State* main_L = lua_tothread(L, -1);
    lua_pop(L, 1);
    return main_L ? main_L : L;
}

} // namespace

int LuaSandboxEnv::lua_mod_identity_gc(lua_State* L) {
    auto* ud = static_cast<lua_bind::ModIdentityUserdata*>(
        luaL_testudata(L, 1, lua_bind::kModIdentityMetaName));
    if (ud) {
        ud->~ModIdentityUserdata();
    }
    return 0;
}

bool LuaSandboxEnv::has_top_level_namespace_locked(std::string_view key) const {
    if (key.empty()) return false;
    for (const auto& ns : registered_namespaces_) {
        if (ns.path.empty()) continue;
        const size_t dot = ns.path.find('.');
        const std::string_view seg = (dot == std::string::npos)
                                         ? std::string_view(ns.path)
                                         : std::string_view(ns.path).substr(0, dot);
        if (seg == key) return true;
    }
    return false;
}

void LuaSandboxEnv::run_custom_hooks_for_key_locked(lua_State* L, std::string_view key) {
    const int template_ref = ark_template_ref(L);
    if (template_ref == LUA_NOREF) return;
    for (const auto& [hk, hook] : custom_namespace_hooks_) {
        if (hook && hk == key) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, template_ref);
            hook(L, lua_gettop(L));
            lua_pop(L, 1);
        }
    }
}

void LuaSandboxEnv::init_template_locked(lua_State* L, bool system,
                                         const std::function<void()>& replay_native_namespaces) {
    if (!L) return;
    lua_State* vm_L = main_thread_state(L);
    lua_newtable(L);
    const int template_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    if (system) system_vm_ = vm_L;
    ark_templates_.insert_or_assign(vm_L, template_ref);
    materialized_top_keys_.erase(vm_L);
    all_materialized_.erase(vm_L);

    // Eagerly materialize only root-level `ark.*` functions; named namespaces
    // materialize on first `ark.<ns>` index or `pairs(ark)` to keep per-mod VM memory compact.
    for (const auto& ns : registered_namespaces_) {
        if (ns.path.empty()) {
            apply_namespace_to_template_locked(L, ns);
        }
    }
    if (replay_native_namespaces) {
        replay_native_namespaces();
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, template_ref);
    const int tpl_idx = lua_gettop(L);
    for (const auto& [key, hook] : custom_namespace_hooks_) {
        if (hook && !has_top_level_namespace_locked(key)) {
            hook(L, tpl_idx);
        }
    }
    lua_pop(L, 1);
}

void LuaSandboxEnv::materialize_top_key_locked(lua_State* L, std::string_view top_key) {
    if (!L || top_key.empty()) return;
    lua_State* vm_L = main_thread_state(L);
    if (all_materialized_.contains(vm_L)) return;
    auto& keys = materialized_top_keys_[vm_L];
    const std::string k(top_key);
    if (!keys.insert(k).second) return;
    for (const auto& ns : registered_namespaces_) {
        if (ns.path.empty()) continue;
        const size_t dot = ns.path.find('.');
        const std::string_view seg = (dot == std::string::npos)
                                         ? std::string_view(ns.path)
                                         : std::string_view(ns.path).substr(0, dot);
        if (seg == top_key) {
            apply_namespace_to_template_locked(L, ns);
        }
    }
    run_custom_hooks_for_key_locked(L, top_key);
}

void LuaSandboxEnv::materialize_all_namespaces_locked(lua_State* L) {
    if (!L) return;
    lua_State* vm_L = main_thread_state(L);
    if (all_materialized_.contains(vm_L)) return;
    all_materialized_.insert(vm_L);
    auto& keys = materialized_top_keys_[vm_L];
    std::unordered_set<std::string> newly_materialized;
    for (const auto& ns : registered_namespaces_) {
        if (ns.path.empty()) continue;
        const size_t dot = ns.path.find('.');
        const std::string seg = (dot == std::string::npos) ? ns.path : ns.path.substr(0, dot);
        if (keys.contains(seg)) continue;
        apply_namespace_to_template_locked(L, ns);
        newly_materialized.insert(seg);
    }
    for (const auto& seg : newly_materialized) {
        run_custom_hooks_for_key_locked(L, seg);
    }
    keys.clear();
}

void LuaSandboxEnv::reset_for_vm_close_locked() {
    mod_envs_.clear();
    deprecated_warned_.clear();
    system_vm_ = nullptr;
    ark_templates_.clear();
    materialized_top_keys_.clear();
    all_materialized_.clear();
}

void LuaSandboxEnv::forget_vm_locked(lua_State* L) {
    lua_State* vm_L = main_thread_state(L);
    if (system_vm_ == vm_L) system_vm_ = nullptr;
    ark_templates_.erase(vm_L);
    materialized_top_keys_.erase(vm_L);
    all_materialized_.erase(vm_L);
}

int LuaSandboxEnv::ark_template_ref(lua_State* L) const noexcept {
    lua_State* vm_L = main_thread_state(L);
    const auto it = ark_templates_.find(vm_L);
    return it == ark_templates_.end() ? LUA_NOREF : it->second;
}

void LuaSandboxEnv::apply_namespace_to_template_locked(lua_State* L, const OwnedNamespaceRecord& ns) {
    const int template_ref = ark_template_ref(L);
    if (template_ref == LUA_NOREF) return;

    lua_rawgeti(L, LUA_REGISTRYINDEX, template_ref);
    int target_idx = lua_gettop(L);

    if (!ns.path.empty()) {
        size_t pos = 0;
        while (pos < ns.path.size()) {
            const size_t dot = ns.path.find('.', pos);
            const std::string seg = (dot == std::string::npos)
                                        ? ns.path.substr(pos)
                                        : ns.path.substr(pos, dot - pos);
            if (!seg.empty()) {
                lua_pushlstring(L, seg.data(), seg.size());
                lua_rawget(L, target_idx);
                if (!lua_istable(L, -1)) {
                    lua_pop(L, 1);
                    lua_newtable(L);
                    lua_pushlstring(L, seg.data(), seg.size());
                    lua_pushvalue(L, -2);
                    lua_rawset(L, target_idx);
                }
                lua_remove(L, target_idx);
                target_idx = lua_gettop(L);
            }
            if (dot == std::string::npos) break;
            pos = dot + 1;
        }
    }

    for (const OwnedFunctionSpec* entry : ns.functions) {
        if (!entry || !entry->spec.fn || entry->name.empty()) continue;
        if (entry->spec.tier == LuaAccessTier::Manager && main_thread_state(L) != system_vm_) continue;
        lua_pushlstring(L, entry->name.data(), entry->name.size());
        const bool needs_gate =
            (entry->spec.auto_gate_capability && entry->spec.required_capability != ARK_CAP_NONE) ||
            entry->spec.stability != LuaApiStability::Stable;
        if (needs_gate) {
            // The host's append-only deque keeps the complete definition stable across
            // namespace replacement. Each VM and bound closure can share a single reference.
            auto* marker = static_cast<const OwnedFunctionSpec**>(
                lua_newuserdatauv(L, sizeof(const OwnedFunctionSpec*), 0));
            *marker = entry;
            luaL_setmetatable(L, kGatedFnMarkerMetaName);
        } else {
            lua_pushcfunction(L, entry->spec.fn);
        }
        lua_rawset(L, target_idx);
    }

    lua_pop(L, 1);
}

int LuaSandboxEnv::ensure_mod_env_locked(lua_State* L,
                                         LuaScriptHost* host,
                                         const std::string& key,
                                         int32_t priority) {
    if (auto it = mod_envs_.find(key); it != mod_envs_.end() && it->second.env_ref != LUA_NOREF) {
        if (it->second.priority_slot) {
            *it->second.priority_slot = priority;
        }
        return it->second.env_ref;
    }

    auto* mem = lua_newuserdatauv(L, sizeof(lua_bind::ModIdentityUserdata), 0);
    luaL_setmetatable(L, lua_bind::kModIdentityMetaName);
    auto* identity = new (mem) lua_bind::ModIdentityUserdata{
        std::make_shared<lua_bind::ModIdentity>(lua_bind::ModIdentity{host, key, priority, host->vm_token()->owner})};
    const int identity_ud_idx = lua_gettop(L);

    lua_newtable(L);
    const int env_idx = lua_gettop(L);

    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    const int base_g_idx = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, base_g_idx) != 0) {
        bool skip = false;
        if (lua_type(L, -2) == LUA_TSTRING) {
            const std::string_view k = lua_tostring(L, -2);
            if (k == "_G" || k == "ark" || k == "rawset") {
                skip = true;
            }
        }
        if (!skip) {
            lua_pushvalue(L, -2);
            if (lua_istable(L, -2)) {
                push_shallow_table_copy(L, -2);
            } else {
                lua_pushvalue(L, -2);
            }
            lua_rawset(L, env_idx);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    lua_pushvalue(L, env_idx);
    lua_setfield(L, env_idx, "_G");

    lua_pushcfunction(L, lua_sandbox_rawset);
    lua_setfield(L, env_idx, "rawset");

    /* Strictly confined, text-only, per-mod sandboxed `require(modname)` */
    lua_pushvalue(L, identity_ud_idx);
    lua_pushvalue(L, env_idx);
    lua_pushnil(L); // Private cache allocated on first require.
    lua_pushcclosure(L, lua_sandbox_require, 3);
    lua_setfield(L, env_idx, "require");

    int ark_cache_ref = LUA_NOREF;
    if (const int template_ref = ark_template_ref(L); template_ref != LUA_NOREF) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, template_ref);
        const int tpl_idx = lua_gettop(L);
        ark_cache_ref = push_lazy_mod_ark_proxy(L, tpl_idx, identity_ud_idx, this);
        lua_setfield(L, env_idx, "ark");
        lua_pop(L, 1);
    }

    lua_pushvalue(L, env_idx);
    const int env_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_pop(L, 2);

    int32_t* prio_slot = &identity->identity->priority;
    mod_envs_[key] = ModEnvRecord{L, env_ref, ark_cache_ref, identity->identity, prio_slot};
    return env_ref;
}

void LuaSandboxEnv::remove_mod_locked(lua_State* L, std::string_view mod_id) {
    const std::string key(mod_id);
    const std::string prefix = key + "|";
    for (auto it = deprecated_warned_.begin(); it != deprecated_warned_.end();) {
        if (it->starts_with(prefix)) {
            it = deprecated_warned_.erase(it);
        } else {
            ++it;
        }
    }

    if (auto eit = mod_envs_.find(key); eit != mod_envs_.end()) {
        if (L && eit->second.env_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, eit->second.env_ref);
        }
        if (L && eit->second.ark_cache_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, eit->second.ark_cache_ref);
        }
        mod_envs_.erase(eit);
    }
}

void LuaSandboxEnv::invalidate_mod_ark_cache_locked(lua_State* L, std::string_view top_key) {
    if (!L || top_key.empty()) return;
    for (const auto& [_, rec] : mod_envs_) {
        if (rec.state != L) continue;
        if (rec.ark_cache_ref == LUA_NOREF || rec.ark_cache_ref == LUA_REFNIL) continue;
        (void)lua_bind::protected_invoke(L, [&](lua_State* vm) {
            lua_rawgeti(vm, LUA_REGISTRYINDEX, rec.ark_cache_ref);
            if (lua_istable(vm, -1)) {
                lua_pushlstring(vm, top_key.data(), top_key.size());
                lua_pushnil(vm);
                lua_rawset(vm, -3);
            }
            lua_pop(vm, 1);
        });
    }
}

void LuaSandboxEnv::register_namespace_locked(lua_State* L, const LuaNamespaceSpec& spec) {
    const std::string path = spec.path ? spec.path : "";
    auto ns_it = std::find_if(registered_namespaces_.begin(), registered_namespaces_.end(),
                              [&](const OwnedNamespaceRecord& r) { return r.path == path; });
    if (ns_it == registered_namespaces_.end()) {
        OwnedNamespaceRecord rec;
        rec.path = path;
        rec.since = spec.since ? spec.since : "0.1";
        rec.doc = spec.doc ? spec.doc : "";
        registered_namespaces_.push_back(std::move(rec));
        ns_it = std::prev(registered_namespaces_.end());
    }

    for (size_t i = 0; i < spec.function_count; ++i) {
        const auto& fn = spec.functions[i];
        if (!fn.name || !fn.name[0] || !fn.fn) continue;
        const std::string fname(fn.name);

        auto dup_it = std::find_if(ns_it->functions.begin(), ns_it->functions.end(),
                                   [&](const OwnedFunctionSpec* e) { return e && e->name == fname; });

        OwnedFunctionSpec owned;
        owned.namespace_path = path;
        owned.name = fname;
        owned.full_name = path.empty() ? ("ark." + fname) : ("ark." + path + "." + fname);
        owned.signature = fn.signature ? fn.signature : "";
        owned.since = fn.since ? fn.since : ns_it->since;
        owned.doc = fn.doc ? fn.doc : "";
        owned.spec = fn;
        if (owned.spec.stability == LuaApiStability::Stable &&
            spec.default_stability != LuaApiStability::Stable) {
            owned.spec.stability = spec.default_stability;
        }
        owned_fn_specs_.push_back(std::move(owned));
        OwnedFunctionSpec& stored = owned_fn_specs_.back();
        stored.spec.name = stored.name.c_str();
        stored.spec.signature = stored.signature.c_str();
        stored.spec.since = stored.since.c_str();
        stored.spec.doc = stored.doc.c_str();

        if (dup_it != ns_it->functions.end()) {
            *dup_it = &stored;
        } else {
            ns_it->functions.push_back(&stored);
        }
    }

    (void)L;
    const size_t dot = ns_it->path.find('.');
    const std::string top_key = (dot == std::string::npos) ? ns_it->path : ns_it->path.substr(0, dot);
    for (const auto& [state, _] : ark_templates_) {
        if (ns_it->path.empty() || all_materialized_.contains(state) ||
            (materialized_top_keys_.contains(state) && materialized_top_keys_[state].contains(top_key))) {
            (void)lua_bind::protected_invoke(state, [&](lua_State* vm) {
                apply_namespace_to_template_locked(vm, *ns_it);
                if (!top_key.empty()) {
                    run_custom_hooks_for_key_locked(vm, top_key);
                }
            });
        }
    }
}

void LuaSandboxEnv::register_custom_namespace_hook_locked(lua_State* L,
                                                          std::string_view key,
                                                          CustomNamespaceHook hook) {
    const std::string k(key);
    auto it = std::find_if(custom_namespace_hooks_.begin(), custom_namespace_hooks_.end(),
                           [&](const auto& kv) { return kv.first == k; });
    if (it != custom_namespace_hooks_.end()) {
        it->second = std::move(hook);
    } else {
        custom_namespace_hooks_.emplace_back(k, std::move(hook));
        it = std::prev(custom_namespace_hooks_.end());
    }
    (void)L;
    if (it->second) {
        const bool is_named_ns = has_top_level_namespace_locked(k);
        for (const auto& [state, ref] : ark_templates_) {
            if (is_named_ns && !all_materialized_.contains(state) &&
                (!materialized_top_keys_.contains(state) || !materialized_top_keys_[state].contains(k))) {
                continue;
            }
            (void)lua_bind::protected_invoke(state, [&](lua_State* vm) {
                lua_rawgeti(vm, LUA_REGISTRYINDEX, ref);
                it->second(vm, lua_gettop(vm));
                lua_pop(vm, 1);
            });
        }
    }
}

bool LuaSandboxEnv::has_builtin_namespace_locked(std::string_view path) const {
    return std::any_of(registered_namespaces_.begin(), registered_namespaces_.end(),
                       [&](const OwnedNamespaceRecord& r) { return r.path == path; });
}

void LuaSandboxEnv::append_builtin_bindings_locked(std::string_view ns_filter,
                                                   std::vector<LuaBindingMetaEntry>& out) const {
    for (const auto& ns : registered_namespaces_) {
        if (!ns_filter.empty() && ns.path != ns_filter) continue;
        for (const OwnedFunctionSpec* e : ns.functions) {
            if (!e) continue;
            LuaBindingMetaEntry item;
            item.namespace_path = e->namespace_path;
            item.name = e->name;
            item.required_capability = e->spec.required_capability;
            item.tier = e->spec.tier;
            item.thread = e->spec.thread;
            item.stability = e->spec.stability;
            item.signature = e->signature;
            item.since = e->since;
            item.doc = e->doc;
            out.push_back(std::move(item));
        }
    }
}

void LuaSandboxEnv::register_hook_payload_locked(std::string_view type_tag, LuaHookPayloadSpec spec) {
    auto it = std::ranges::find(hook_payloads_, type_tag, &decltype(hook_payloads_)::value_type::first);
    if (it == hook_payloads_.end()) {
        hook_payloads_.emplace_back(type_tag, std::move(spec));
    } else {
        it->second = std::move(spec);
    }
}

void LuaSandboxEnv::unregister_hook_payload_locked(std::string_view type_tag) {
    std::erase_if(hook_payloads_, [&](const auto& p) { return p.first == type_tag; });
}

const LuaHookPayloadSpec* LuaSandboxEnv::find_hook_payload_locked(std::string_view type_tag) const {
    const auto it = std::ranges::find(hook_payloads_, type_tag, &decltype(hook_payloads_)::value_type::first);
    return it == hook_payloads_.end() ? nullptr : &it->second;
}

bool LuaSandboxEnv::record_deprecated_warning_locked(std::string_view mod_id,
                                                     std::string_view full_api_name) {
    std::string key;
    key.reserve(mod_id.size() + 1 + full_api_name.size());
    key.append(mod_id);
    key.push_back('|');
    key.append(full_api_name);
    return deprecated_warned_.insert(std::move(key)).second;
}

} // namespace ark::runtime
