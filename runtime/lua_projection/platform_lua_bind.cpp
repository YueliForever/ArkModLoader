#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ark/core/json.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "storage_service/mod_storage_port.hpp"

#include <algorithm>
#include <filesystem>
#include <string>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::retain_lua_ref;

inline void push_asset_record(lua_State* L, const AssetStoreRecord& value);
inline void encode_image_process_result(lua_State* L, const ImageProcessResult& value);
inline ImageProcessSpec decode_image_process_spec(lua_State* L, int idx);
inline PlaceholderCoverSpec decode_placeholder_cover_spec(lua_State* L, int idx);

bool check_platform_cap(lua_State* L, LuaScriptHost* host, uint32_t cap, const char* cap_name) {
    if (!host) return false;
    if (host->has_capability(caller_mod_id(L), cap)) return true;
    lua_pushnil(L);
    lua_pushfstring(L, "missing required capability '%s'", cap_name);
    return false;
}

PlatformBridgeService::DialogCallback make_lua_dialog_cb(lua_State* L, LuaScriptHost* host, int arg_idx) {
    if (!lua_isfunction(L, arg_idx)) return {};
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_guard = retain_lua_ref(L, host, arg_idx);
    return [host, fn_guard, owner](uint64_t req_id, bool accepted, const std::string& text) {
        invoke_lua_callback(host, fn_guard, owner, "platform dialog", 3, [&](lua_State* st) {
            lua_pushboolean(st, accepted ? 1 : 0);
            lua_pushlstring(st, text.data(), text.size());
            lua_pushinteger(st, static_cast<lua_Integer>(req_id));
        });
    };
}

PlatformBridgeService::PickerCallback make_lua_picker_cb(lua_State* L, LuaScriptHost* host, int arg_idx) {
    luaL_checktype(L, arg_idx, LUA_TFUNCTION);
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_guard = retain_lua_ref(L, host, arg_idx);
    return [host, fn_guard, owner](uint64_t req_id, bool ok, const std::string& path, const std::string& err_str) {
        invoke_lua_callback(host, fn_guard, owner, "platform picker", 4, [&](lua_State* st) {
            lua_pushboolean(st, ok ? 1 : 0);
            lua_pushlstring(st, path.data(), path.size());
            lua_pushlstring(st, err_str.data(), err_str.size());
            lua_pushinteger(st, static_cast<lua_Integer>(req_id));
        });
    };
}

static uint64_t show_form_lua(PlatformBridgeService& bridge, LuaScriptHost* host,
                              const std::string& mod_id, lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    auto opt_s = [&](int idx, const char* k, const char* fb) {
        auto v = lua_bind::string_field(L, idx, k);
        return v.empty() ? std::string(fb) : v;
    };
    std::vector<FormFieldSpec> fields;
    lua_getfield(L, 1, "fields");
    if (lua_istable(L, -1)) {
        for (lua_Integer i = 1, n = std::min<lua_Integer>(luaL_len(L, -1), 16); i <= n; ++i) {
            lua_geti(L, -1, i);
            if (lua_istable(L, -1)) {
                const int ft = lua_gettop(L);
                FormFieldSpec f;
                f.key = lua_bind::string_field(L, ft, "key");
                f.label = opt_s(ft, "label", f.key.c_str());
                f.hint = lua_bind::string_field(L, ft, "hint");
                f.initial_value = lua_bind::string_field(L, ft, "initial");
                lua_getfield(L, ft, "password"); f.is_password = lua_toboolean(L, -1) != 0; lua_pop(L, 1);
                if (!f.key.empty()) fields.push_back(std::move(f));
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    PlatformBridgeService::DialogCallback cb;
    if (lua_isfunction(L, 2)) {
        const std::string owner = mod_id.empty() ? "unknown" : mod_id;
        auto g = retain_lua_ref(L, host, 2);
        cb = [host, g, owner](uint64_t rid, bool acc, const std::string& jt) {
            invoke_lua_callback(host, g, owner, "platform form", 3, [&](lua_State* st) {
                lua_pushboolean(st, acc ? 1 : 0);
                if (acc && !jt.empty()) {
                    if (auto p = core::json::parse(jt); p && p->is_obj()) {
                        lua_newtable(st);
                        for (const auto& [k, v] : *p->as_obj()) { auto sv = v.as_str(); lua_pushlstring(st, sv.data(), sv.size()); lua_setfield(st, -2, k.c_str()); }
                    } else lua_pushnil(st);
                } else lua_pushnil(st);
                lua_pushinteger(st, static_cast<lua_Integer>(rid));
            });
        };
    }
    return bridge.show_form(mod_id, opt_s(1, "title", ""), opt_s(1, "message", ""), fields,
                            opt_s(1, "ok_label", "OK"), opt_s(1, "cancel_label", "Cancel"), std::move(cb));
}

static uint64_t pick_file_lua(PlatformBridgeService& bridge, LuaScriptHost* host,
                              const std::string& mod_id, lua_State* L) {
    const char* mime = lua_type(L, 1) == LUA_TSTRING ? lua_tostring(L, 1) : "*/*";
    return bridge.pick_file(mod_id, mime, make_lua_picker_cb(L, host, lua_type(L, 1) == LUA_TFUNCTION ? 1 : 2));
}

namespace {
bool is_privileged_store_caller(std::string_view m, std::string_view ns) noexcept {
    return m.empty() || m == "ark.mod_manager" || ns == m;
}
bool is_confined_import_path(LuaScriptHost* host, const PlatformBridgeService* b, std::string_view m,
                             std::string_view p, bool allow_store, bool strict_sub) {
    if (!b) return true;
    const std::string root = (host && host->service<IModStoragePort>()) ? host->service<IModStoragePort>()->mod_files_root(m) : "";
    return b->is_confined_import_path(m, p, root, allow_store, strict_sub);
}
} // namespace

int lua_platform_extract_zip_secure(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    const char *zp = luaL_checkstring(L, 1), *dp = luaL_checkstring(L, 2);
    auto* b = host->service<PlatformBridgeService>();
    if (!is_confined_import_path(host, b, caller_mod_id(L), zp, true, false) ||
        !is_confined_import_path(host, b, caller_mod_id(L), dp, false, true)) {
        lua_pushboolean(L, 0); lua_pushliteral(L, "ZIP extraction paths must stay within import staging or mod private data directory"); return 2;
    }
    const auto res = PlatformBridgeService::extract_zip_secure(zp, dp);
    lua_pushboolean(L, res.ok ? 1 : 0);
    if (!res.ok) { lua_pushlstring(L, res.error.data(), res.error.size()); return 2; }
    lua_pushinteger(L, res.file_count); lua_pushinteger(L, static_cast<lua_Integer>(res.total_bytes));
    return 3;
}

static std::optional<std::string> sha256_file_lua(PlatformBridgeService& b, LuaScriptHost* host, const std::string& m, const char* p, std::string* err) {
    if (!is_confined_import_path(host, &b, m, p, true, false)) { if (err) *err = "sha256_file path must stay within staging, mod data, or asset store"; return std::nullopt; }
    return PlatformBridgeService::sha256_file(p, err);
}

static std::optional<AssetStoreRecord> store_commit_lua(PlatformBridgeService& b, LuaScriptHost* host, const std::string& m, const char* ns, const char* id, const char* staged, std::string* err) {
    if (!is_privileged_store_caller(m, ns)) { if (err) *err = "store namespace must match active mod id"; return std::nullopt; }
    if (!is_confined_import_path(host, &b, m, staged, true, false)) { if (err) *err = "staged directory must stay within staging, mod data, or asset store"; return std::nullopt; }
    return b.store_commit(ns, id, staged, err);
}

int lua_platform_store_get(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    auto* b = host->service<PlatformBridgeService>();
    if (!b) { lua_pushnil(L); return 1; }
    const char *ns = luaL_checkstring(L, 1), *id = luaL_checkstring(L, 2);
    if (!is_privileged_store_caller(caller_mod_id(L), ns)) { lua_pushnil(L); lua_pushliteral(L, "store namespace must match active mod id"); return 2; }
    if (auto rec = b->store_get(ns, id)) push_asset_record(L, *rec); else lua_pushnil(L);
    return 1;
}

int lua_platform_store_list(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    const char* ns = luaL_checkstring(L, 1);
    if (!is_privileged_store_caller(caller_mod_id(L), ns)) { lua_pushnil(L); lua_pushliteral(L, "store namespace must match active mod id"); return 2; }
    lua_newtable(L);
    if (auto* b = host->service<PlatformBridgeService>()) {
        const auto list = b->store_list(ns);
        for (size_t i = 0; i < list.size(); ++i) { push_asset_record(L, list[i]); lua_seti(L, -2, static_cast<lua_Integer>(i + 1)); }
    }
    return 1;
}

static bool store_delete_lua(PlatformBridgeService& b, const std::string& m, const char* ns, const char* id, std::string* err) {
    if (!is_privileged_store_caller(m, ns)) { if (err) *err = "store namespace must match active mod id"; return false; }
    return b.store_delete(ns, id, err);
}

int lua_platform_store_gc(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    const char *ns = luaL_checkstring(L, 1), *id = luaL_checkstring(L, 2);
    if (!is_privileged_store_caller(caller_mod_id(L), ns)) { lua_pushinteger(L, 0); lua_pushliteral(L, "store namespace must match active mod id"); return 2; }
    auto* b = host->service<PlatformBridgeService>();
    lua_pushinteger(L, b ? b->store_gc(ns, id) : 0);
    return 1;
}

static bool parse_toast_long(lua_State* L) {
    return lua_isstring(L, 2) ? std::string_view(lua_tostring(L, 2)) == "long" : (lua_isboolean(L, 2) && lua_toboolean(L, 2) != 0);
}

static PlatformBridgeService::ImageCallback make_lua_image_cb(lua_State* L, LuaScriptHost* host, int idx) {
    if (!lua_isfunction(L, idx)) return {};
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto g = retain_lua_ref(L, host, idx);
    return [host, g, owner](uint64_t rid, const ImageProcessResult& res) {
        invoke_lua_callback(host, g, owner, "platform image", 2, [&](lua_State* st) {
            encode_image_process_result(st, res); lua_pushinteger(st, static_cast<lua_Integer>(rid));
        });
    };
}

static std::optional<uint64_t> process_image_lua(PlatformBridgeService& b, LuaScriptHost* host, const std::string& m, const ImageProcessSpec& s, lua_State* L, std::string* err) {
    if (!is_confined_import_path(host, &b, m, s.src_path, true, false) || !is_confined_import_path(host, &b, m, s.dst_path, true, true)) {
        if (err) *err = "Image paths must stay within staging, mod data, or asset store";
        return std::nullopt;
    }
    return b.process_image(m, s, make_lua_image_cb(L, host, 4));
}

static std::optional<uint64_t> render_placeholder_cover_lua(PlatformBridgeService& b, LuaScriptHost* host, const std::string& m, const PlaceholderCoverSpec& s, lua_State* L, std::string* err) {
    if (!is_confined_import_path(host, &b, m, s.dst_path, true, true)) {
        if (err) *err = "Placeholder output path must stay within staging, mod data, or asset store";
        return std::nullopt;
    }
    return b.render_placeholder_cover(m, s, make_lua_image_cb(L, host, 3));
}

#include "generated/idl_platform_lua_bind.generated.hpp"

namespace lua_bind {

void register_platform(ILuaBindingRegistrar& reg) {
    idl_register_platform(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
