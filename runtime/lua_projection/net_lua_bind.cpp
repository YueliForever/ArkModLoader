#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "net_service/net_service.hpp"

#include <string>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::retain_lua_ref;

inline NetRequest decode_net_request(lua_State* L, int idx) {
    NetRequest req{};
    luaL_checktype(L, idx, LUA_TTABLE);
    auto read_str = [&](const char* key, std::string& dst, bool keep_if_empty = false) {
        lua_getfield(L, idx, key);
        if (lua_type(L, -1) == LUA_TSTRING) {
            size_t len = 0;
            const char* s = lua_tolstring(L, -1, &len);
            if (s && (!keep_if_empty || len > 0)) dst.assign(s, len);
        }
        lua_pop(L, 1);
    };
    read_str("endpoint", req.endpoint);
    read_str("url", req.url);
    read_str("method", req.method, true);
    read_str("path", req.path);
    read_str("body", req.body);
    read_str("download_path", req.download_path);
    if (req.download_path.empty()) read_str("dest_path", req.download_path);
    read_str("expected_sha256", req.expected_sha256);

    lua_getfield(L, idx, "headers");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        while (lua_next(L, -2) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING) {
                size_t klen = 0, vlen = 0;
                const char* ks = lua_tolstring(L, -2, &klen);
                const char* vs = lua_tolstring(L, -1, &vlen);
                if (ks && vs) req.headers.emplace_back(std::string(ks, klen), std::string(vs, vlen));
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "follow_redirects");
    if (lua_isboolean(L, -1)) req.follow_redirects = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);

    auto read_u32 = [&](const char* key, uint32_t& dst) {
        lua_getfield(L, idx, key);
        if (lua_isnumber(L, -1)) {
            const lua_Integer v = lua_tointeger(L, -1);
            if (v > 0) dst = static_cast<uint32_t>(v);
        }
        lua_pop(L, 1);
    };
    read_u32("max_redirects", req.max_redirects);
    read_u32("connect_timeout_ms", req.connect_timeout_ms);
    read_u32("read_timeout_ms", req.read_timeout_ms);
    read_u32("total_timeout_ms", req.total_timeout_ms);
    lua_getfield(L, idx, "max_body_bytes");
    if (lua_isnumber(L, -1)) {
        const lua_Integer v = lua_tointeger(L, -1);
        if (v > 0) req.max_body_bytes = static_cast<size_t>(v);
    }
    lua_pop(L, 1);
    return req;
}

static void push_net_response_table(lua_State* L, const NetResponse& resp) {
    lua_createtable(L, 0, 8);
    lua_pushinteger(L, resp.status);
    lua_setfield(L, -2, "status");
    lua_bind::set_string_field(L, "body", resp.body);
    if (!resp.error.empty()) lua_bind::set_string_field(L, "error", resp.error);
    if (!resp.final_url.empty()) lua_bind::set_string_field(L, "final_url", resp.final_url);
    if (!resp.downloaded_path.empty()) lua_bind::set_string_field(L, "downloaded_path", resp.downloaded_path);
    if (!resp.sha256.empty()) lua_bind::set_string_field(L, "sha256", resp.sha256);
    lua_pushinteger(L, static_cast<lua_Integer>(resp.bytes_received));
    lua_setfield(L, -2, "bytes_received");
    if (!resp.headers.empty()) {
        lua_createtable(L, 0, static_cast<int>(resp.headers.size()));
        for (const auto& [k, v] : resp.headers) {
            lua_pushlstring(L, v.data(), v.size());
            lua_setfield(L, -2, k.c_str());
        }
        lua_setfield(L, -2, "headers");
    }
}

static int submit_lua_net_request(lua_State* L, bool require_download_path) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    std::string error;
    uint64_t id = 0;
    if (!host || !host->service<NetService>()) {
        error = "NetService unavailable";
    } else if (!host->has_capability(caller_mod_id(L), ARK_CAP_NET_ROUTE)) {
        error = "net_route capability required";
    } else {
        NetRequest req = decode_net_request(L, 1);
        if (require_download_path && req.download_path.empty()) {
            error = "download_path (or dest_path) is required for ark.net.download";
        } else {
            const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
            NetService::ResponseCallback cb;
            if (lua_isfunction(L, 2)) {
                auto fn_guard = retain_lua_ref(L, host, 2);
                cb = [host, fn_guard, owner](uint64_t req_id, const NetResponse& resp) {
                    invoke_lua_callback(host, fn_guard, owner, "net callback", 2, [&](lua_State* st) {
                        push_net_response_table(st, resp);
                        lua_pushinteger(st, static_cast<lua_Integer>(req_id));
                    });
                };
            }
            NetService::ProgressCallback prog_cb;
            if (lua_isfunction(L, 3)) {
                auto prog_guard = retain_lua_ref(L, host, 3);
                prog_cb = [host, prog_guard, owner](uint64_t req_id, uint64_t rx, int64_t total) {
                    invoke_lua_callback(host, prog_guard, owner, "net progress", 3, [&](lua_State* st) {
                        lua_pushinteger(st, static_cast<lua_Integer>(rx));
                        lua_pushinteger(st, static_cast<lua_Integer>(total));
                        lua_pushinteger(st, static_cast<lua_Integer>(req_id));
                    });
                };
            }
            id = host->service<NetService>()->submit(
                caller_mod_id(L), std::move(req), error, std::move(cb), std::move(prog_cb));
        }
    }
    if (id != 0) {
        lua_pushinteger(L, static_cast<lua_Integer>(id));
        return 1;
    }
    lua_pushnil(L);
    lua_pushlstring(L, error.data(), error.size());
    return 2;
}

int lua_net_request(lua_State* L) {
    return submit_lua_net_request(L, false);
}

int lua_net_download(lua_State* L) {
    return submit_lua_net_request(L, true);
}

int lua_net_poll(lua_State* L) {
    const auto req_id = static_cast<uint64_t>(luaL_checkinteger(L, 1));
    auto* host = get_host(L);
    auto* svc = host ? host->service<NetService>() : nullptr;
    if (!svc || !host->has_capability(caller_mod_id(L), ARK_CAP_NET_ROUTE)) {
        lua_pushnil(L);
        lua_pushliteral(L, "net_route capability and NetService required");
        return 2;
    }
    std::string state;
    const auto resp = svc->take_response(caller_mod_id(L), req_id, state);
    if (!resp) {
        lua_pushnil(L);
        lua_pushlstring(L, state.data(), state.size());
        return 2;
    }
    push_net_response_table(L, *resp);
    return 1;
}

#include "generated/idl_net_lua_bind.generated.hpp"

namespace lua_bind {

void register_net(ILuaBindingRegistrar& reg) {
    idl_register_net(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
