#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ark/core/json.hpp"
#include "ipc_service/ipc_bridge_service.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::LuaRefGuard;
using lua_bind::retain_lua_ref;

namespace {

void push_json_val_to_lua(lua_State* L, const core::json::JsonVal& val) {
    if (val.is_null()) {
        lua_pushnil(L);
    } else if (val.is_bool()) {
        lua_pushboolean(L, val.as_bool() ? 1 : 0);
    } else if (val.is_num()) {
        if (val.is_int()) lua_pushinteger(L, static_cast<lua_Integer>(val.as_int()));
        else lua_pushnumber(L, static_cast<lua_Number>(val.as_num()));
    } else if (val.is_str()) {
        const std::string s = val.as_str();
        lua_pushlstring(L, s.data(), s.size());
    } else if (const auto* arr = val.as_arr()) {
        lua_createtable(L, static_cast<int>(arr->size()), 0);
        for (size_t i = 0; i < arr->size(); ++i) {
            push_json_val_to_lua(L, (*arr)[i]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
    } else if (const auto* obj = val.as_obj()) {
        lua_createtable(L, 0, static_cast<int>(obj->size()));
        for (const auto& [k, v] : *obj) {
            lua_pushlstring(L, k.data(), k.size());
            push_json_val_to_lua(L, v);
            lua_rawset(L, -3);
        }
    } else {
        lua_pushnil(L);
    }
}

core::json::JsonVal lua_value_to_json(lua_State* L, int idx, int depth = 0) {
    using namespace core::json;
    if (depth > 16) return JsonVal{nullptr};
    const int abs_idx = lua_absindex(L, idx);
    switch (lua_type(L, abs_idx)) {
        case LUA_TNIL:
        case LUA_TNONE:
            return JsonVal{nullptr};
        case LUA_TBOOLEAN:
            return JsonVal{lua_toboolean(L, abs_idx) != 0};
        case LUA_TNUMBER: {
            const double d = static_cast<double>(lua_tonumber(L, abs_idx));
            return JsonVal{std::isfinite(d) ? d : 0.0};
        }
        case LUA_TSTRING: {
            size_t len = 0;
            const char* s = lua_tolstring(L, abs_idx, &len);
            return JsonVal{s ? std::string(s, len) : std::string{}};
        }
        case LUA_TTABLE: {
            bool is_seq = true;
            lua_Integer max_idx = 0;
            size_t key_count = 0;
            lua_pushnil(L);
            while (lua_next(L, abs_idx) != 0) {
                ++key_count;
                if (lua_type(L, -2) == LUA_TNUMBER && lua_isinteger(L, -2)) {
                    const lua_Integer ki = lua_tointeger(L, -2);
                    if (ki < 1) is_seq = false;
                    else if (ki > max_idx) max_idx = ki;
                } else {
                    is_seq = false;
                }
                lua_pop(L, 1);
            }
            if (is_seq && key_count > 0 && static_cast<size_t>(max_idx) == key_count) {
                JsonArray arr;
                arr.reserve(key_count);
                for (lua_Integer i = 1; i <= max_idx; ++i) {
                    lua_rawgeti(L, abs_idx, i);
                    arr.push_back(lua_value_to_json(L, -1, depth + 1));
                    lua_pop(L, 1);
                }
                return JsonVal{std::move(arr)};
            }
            JsonObject obj;
            lua_pushnil(L);
            while (lua_next(L, abs_idx) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING) {
                    size_t klen = 0;
                    const char* ks = lua_tolstring(L, -2, &klen);
                    obj.emplace_back(ks ? std::string(ks, klen) : std::string{},
                                     lua_value_to_json(L, -1, depth + 1));
                } else if (lua_type(L, -2) == LUA_TNUMBER && lua_isinteger(L, -2)) {
                    obj.emplace_back(std::to_string(static_cast<long long>(lua_tointeger(L, -2))),
                                     lua_value_to_json(L, -1, depth + 1));
                }
                lua_pop(L, 1);
            }
            return JsonVal{std::move(obj)};
        }
        default:
            return JsonVal{nullptr};
    }
}

template <typename PushArgsFn>
void invoke_ipc_lua_event(LuaScriptHost* host,
                          const std::shared_ptr<LuaRefGuard>& fn_ref,
                          const std::string& mod_id,
                          const char* phase,
                          const char* err_prefix,
                          PushArgsFn&& push_args) {
    if (fn_ref->vm_token.expired()) return;
    std::lock_guard lock(host->vm_mutex());
    lua_State* vm = host->vm_state();
    if (!vm || host->vm_token() != fn_ref->vm_token.lock()) return;
    LuaScriptHost::ScopedModExecution exec(host, mod_id, phase, false);
    lua_rawgeti(vm, LUA_REGISTRYINDEX, fn_ref->ref);
    push_args(vm);
    host->reset_watchdog();
    if (lua_pcall(vm, 3, 0, 0) != LUA_OK) {
        exec.mark_error();
        const char* emsg = lua_tostring(vm, -1);
        host->log(ARK_LOG_ERROR, std::string(err_prefix) + (emsg ? emsg : ""));
        lua_pop(vm, 1);
    }
}

bool is_ipc_pairing_privileged_caller(LuaScriptHost* host,
                                      const IpcBridgeService* ipc,
                                      std::string_view caller) {
    if (!host || !ipc || caller.empty()) return false;
    if (caller == "ark.mod_manager") return true;
    const std::string owner = ipc->owner_mod_id();
    return !owner.empty() && caller == owner && host->has_capability(caller, ARK_CAP_LOCAL_IPC);
}

int fail_pair(lua_State* L, bool bool_style, const char* msg) {
    if (bool_style) lua_pushboolean(L, 0);
    else lua_pushnil(L);
    lua_pushstring(L, msg);
    return 2;
}

bool require_ipc_privileged(lua_State* L,
                            bool bool_style,
                            const char* denied_msg,
                            IpcBridgeService*& out_ipc,
                            std::string& out_caller,
                            int& out_err_ret) {
    auto* host = get_host(L);
    out_ipc = host ? host->service<IpcBridgeService>() : nullptr;
    if (!host || !out_ipc) {
        out_err_ret = fail_pair(L, bool_style, "IpcBridgeService unavailable");
        return false;
    }
    out_caller = caller_mod_id(L);
    if (!is_ipc_pairing_privileged_caller(host, out_ipc, out_caller)) {
        out_err_ret = fail_pair(L, bool_style, denied_msg);
        return false;
    }
    return true;
}

} // namespace

int lua_ipc_start_server(lua_State* L) {
    auto* host = get_host(L);
    const lua_Integer raw_port = luaL_optinteger(L, 1, static_cast<lua_Integer>(IpcBridgeService::kDefaultPort));
    auto* ipc = host ? host->service<IpcBridgeService>() : nullptr;
    if (!host || !ipc) return fail_pair(L, true, "IpcBridgeService unavailable");
    if (!host->has_capability(caller_mod_id(L), ARK_CAP_LOCAL_IPC)) {
        return fail_pair(L, true, "Permission denied: requires ARK_CAP_LOCAL_IPC ('local_ipc') capability in mod.json");
    }
    if (raw_port < 0 || raw_port > 65535) return fail_pair(L, true, "Invalid TCP port (must be 0..65535)");
    std::string err;
    const bool ok = ipc->start_server(static_cast<uint16_t>(raw_port), caller_mod_id(L), &err);
    lua_pushboolean(L, ok ? 1 : 0);
    if (ok) lua_pushinteger(L, static_cast<lua_Integer>(ipc->bound_port()));
    else lua_pushlstring(L, err.data(), err.size());
    return 2;
}

int lua_ipc_on_message(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    auto* ipc = host ? host->service<IpcBridgeService>() : nullptr;
    if (!host || !ipc || !host->has_capability(caller_mod_id(L), ARK_CAP_LOCAL_IPC)) {
        return fail_pair(L, false, "Permission denied or IpcBridgeService unavailable (requires 'local_ipc')");
    }
    auto fn_ref = retain_lua_ref(L, host, 1);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t handle = ipc->subscribe_message(mod_id, [host, fn_ref, mod_id](const IpcInboundMessage& m) {
        invoke_ipc_lua_event(host, fn_ref, mod_id, "lua.ipc.on_message", "ark.ipc on_message error: ",
                             [&m](lua_State* vm) {
                                 lua_pushinteger(vm, static_cast<lua_Integer>(m.client_id));
                                 lua_pushlstring(vm, m.payload.data(), m.payload.size());
                                 lua_pushboolean(vm, m.is_websocket ? 1 : 0);
                             });
    });
    lua_pushinteger(L, static_cast<lua_Integer>(handle));
    return 1;
}

int lua_ipc_on_client(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    auto* ipc = host ? host->service<IpcBridgeService>() : nullptr;
    if (!host || !ipc || !host->has_capability(caller_mod_id(L), ARK_CAP_LOCAL_IPC)) {
        return fail_pair(L, false, "Permission denied or IpcBridgeService unavailable (requires 'local_ipc')");
    }
    auto fn_ref = retain_lua_ref(L, host, 1);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t handle = ipc->subscribe_client_event(mod_id, [host, fn_ref, mod_id](const IpcClientEvent& ev) {
        invoke_ipc_lua_event(host, fn_ref, mod_id, "lua.ipc.on_client", "ark.ipc on_client error: ",
                             [&ev](lua_State* vm) {
                                 lua_pushinteger(vm, static_cast<lua_Integer>(ev.client_id));
                                 lua_pushboolean(vm, ev.connected ? 1 : 0);
                                 lua_pushboolean(vm, ev.is_websocket ? 1 : 0);
                             });
    });
    lua_pushinteger(L, static_cast<lua_Integer>(handle));
    return 1;
}

int lua_ipc_register_rpc(lua_State* L) {
    auto* host = get_host(L);
    const char* method = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    auto* ipc = host ? host->service<IpcBridgeService>() : nullptr;
    if (!host || !ipc || !host->has_capability(caller_mod_id(L), ARK_CAP_LOCAL_IPC)) {
        return fail_pair(L, true, "Permission denied or IpcBridgeService unavailable (requires 'local_ipc')");
    }
    auto fn_ref = retain_lua_ref(L, host, 2);
    const std::string mod_id = caller_mod_id(L);
    std::string err;
    const bool ok = ipc->rpc_router().register_custom_method(
        mod_id, method,
        [host, fn_ref, mod_id](uint64_t client_id, const core::json::JsonVal& params)
            -> IpcJsonRpcRouter::RpcCallResult {
            IpcJsonRpcRouter::RpcCallResult out;
            out.error_code = IpcJsonRpcRouter::kErrInternalError;
            if (fn_ref->vm_token.expired()) { out.error_message = "Lua VM reloaded"; return out; }
            std::lock_guard lock(host->vm_mutex());
            lua_State* vm = host->vm_state();
            if (!vm || host->vm_token() != fn_ref->vm_token.lock()) {
                out.error_message = "Lua VM unavailable";
                return out;
            }
            LuaScriptHost::ScopedModExecution exec(host, mod_id, "lua.ipc.rpc", false);
            const int base_top = lua_gettop(vm);
            lua_rawgeti(vm, LUA_REGISTRYINDEX, fn_ref->ref);
            push_json_val_to_lua(vm, params);
            lua_pushinteger(vm, static_cast<lua_Integer>(client_id));
            host->reset_watchdog();
            if (lua_pcall(vm, 2, 2, 0) != LUA_OK) {
                exec.mark_error();
                const char* emsg = lua_tostring(vm, -1);
                out.error_message = emsg ? emsg : "RPC handler error";
                lua_settop(vm, base_top);
                return out;
            }
            if (lua_isnil(vm, base_top + 1) && lua_type(vm, base_top + 2) == LUA_TSTRING) {
                out.error_message = lua_tostring(vm, base_top + 2);
            } else {
                out.ok = true;
                out.result = lua_value_to_json(vm, base_top + 1);
            }
            lua_settop(vm, base_top);
            return out;
        },
        &err);
    lua_pushboolean(L, ok ? 1 : 0);
    if (!ok) {
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    return 1;
}

int lua_ipc_notify(lua_State* L) {
    auto* host = get_host(L);
    const char* method = luaL_checkstring(L, 1);
    auto* ipc = host ? host->service<IpcBridgeService>() : nullptr;
    if (!host || !ipc || !host->has_capability(caller_mod_id(L), ARK_CAP_LOCAL_IPC)) {
        lua_pushinteger(L, 0);
        return 1;
    }
    core::json::JsonVal params = (lua_gettop(L) >= 2 && !lua_isnoneornil(L, 2))
                                     ? lua_value_to_json(L, 2)
                                     : core::json::JsonVal{core::json::JsonObject{}};
    const uint64_t cid = (lua_gettop(L) >= 3 && !lua_isnoneornil(L, 3))
                             ? static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 3)))
                             : 0u;
    lua_pushinteger(L, static_cast<lua_Integer>(ipc->send_rpc_notification(method, std::move(params), cid)));
    return 1;
}

int lua_ipc_pairing_info(lua_State* L) {
    IpcBridgeService* ipc = nullptr;
    std::string caller;
    int err_ret = 0;
    if (!require_ipc_privileged(
            L, false, "Permission denied: pairing token is restricted to ark.mod_manager or the IPC server owner",
            ipc, caller, err_ret)) {
        return err_ret;
    }
    const std::string tok = ipc->pairing_token();
    const std::string tok_short =
        tok.size() >= 12u ? (tok.substr(0, 8) + "..." + tok.substr(tok.size() - 4)) : tok;
    const std::string tok_file = ipc->token_file_path();
    const std::string owner = ipc->owner_mod_id();
    const auto scopes = ipc->allowed_dev_mod_scopes();

    lua_createtable(L, 0, 9);
    lua_pushboolean(L, ipc->is_running() ? 1 : 0);                       lua_setfield(L, -2, "running");
    lua_pushinteger(L, static_cast<lua_Integer>(ipc->bound_port()));     lua_setfield(L, -2, "port");
    lua_bind::set_string_field(L, "token", tok);
    lua_bind::set_string_field(L, "token_short", tok_short);
    lua_bind::set_string_field(L, "token_file", tok_file);
    lua_pushboolean(L, ipc->is_developer_mode() ? 1 : 0);                lua_setfield(L, -2, "developer_mode");
    lua_bind::set_string_field(L, "owner_mod_id", owner);
    lua_pushinteger(L, static_cast<lua_Integer>(ipc->authenticated_client_count()));
    lua_setfield(L, -2, "paired_clients");
    lua_createtable(L, static_cast<int>(scopes.size()), 0);
    for (size_t i = 0; i < scopes.size(); ++i) {
        lua_pushlstring(L, scopes[i].data(), scopes[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "allowed_mod_scopes");
    return 1;
}

int lua_ipc_rotate_token(lua_State* L) {
    IpcBridgeService* ipc = nullptr;
    std::string caller;
    int err_ret = 0;
    if (!require_ipc_privileged(
            L, false, "Permission denied: token rotation is restricted to ark.mod_manager or the IPC server owner",
            ipc, caller, err_ret)) {
        return err_ret;
    }
    if (!ipc->is_running()) return fail_pair(L, false, "IPC server is not running");
    const std::string tok = ipc->rotate_pairing_token();
    lua_pushlstring(L, tok.data(), tok.size());
    return 1;
}

int lua_ipc_set_developer_mode(lua_State* L) {
    const bool enabled = lua_toboolean(L, 1) != 0;
    IpcBridgeService* ipc = nullptr;
    std::string caller;
    int err_ret = 0;
    if (!require_ipc_privileged(
            L, true, "Permission denied: developer mode is restricted to ark.mod_manager or the IPC server owner",
            ipc, caller, err_ret)) {
        return err_ret;
    }
    ipc->set_developer_mode(enabled);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_ipc_set_dev_mod_scope(lua_State* L) {
    IpcBridgeService* ipc = nullptr;
    std::string caller;
    int err_ret = 0;
    if (!require_ipc_privileged(
            L, true, "Permission denied: mod scope changes are restricted to ark.mod_manager or the IPC server owner",
            ipc, caller, err_ret)) {
        return err_ret;
    }
    std::vector<std::string> requested;
    if (lua_type(L, 1) == LUA_TSTRING) {
        size_t len = 0;
        if (const char* s = lua_tolstring(L, 1, &len); s && len > 0) requested.emplace_back(s, len);
    } else if (lua_type(L, 1) == LUA_TTABLE) {
        const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(L, 1, i);
            if (lua_type(L, -1) == LUA_TSTRING) {
                size_t len = 0;
                if (const char* s = lua_tolstring(L, -1, &len); s && len > 0) requested.emplace_back(s, len);
            }
            lua_pop(L, 1);
        }
    } else {
        return fail_pair(L, true, "Expected string or string[] of mod IDs");
    }

    const bool is_manager = (caller == "ark.mod_manager");
    for (const auto& mid : requested) {
        if (mid == "ark.mod_manager") {
            return fail_pair(L, true, "Protected system mod 'ark.mod_manager' cannot be added to IPC developer scope");
        }
        if (!is_manager && mid != caller && mid != "ark.repl") {
            lua_pushboolean(L, 0);
            lua_pushfstring(L, "Permission denied: non-manager mod '%s' cannot grant IPC developer scope to '%s'",
                            caller.c_str(), mid.c_str());
            return 2;
        }
    }
    ipc->set_allowed_dev_mod_scopes(std::move(requested));
    lua_pushboolean(L, 1);
    return 1;
}

static bool unregister_ipc_rpc(IpcBridgeService& ipc, const char* method, const std::string& mod_id) {
    return ipc.rpc_router().unregister_custom_method(method, mod_id);
}

#include "generated/idl_ipc_lua_bind.generated.hpp"

namespace lua_bind {

void register_ipc(ILuaBindingRegistrar& reg) {
    idl_register_ipc(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
