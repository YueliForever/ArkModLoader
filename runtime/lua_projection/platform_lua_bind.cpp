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

int lua_platform_show_form(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_PLATFORM_UI, "platform_ui")) return 2;
    auto* bridge = host->service<PlatformBridgeService>();
    if (!bridge) {
        lua_pushnil(L);
        lua_pushliteral(L, "platform_bridge unavailable");
        return 2;
    }
    luaL_checktype(L, 1, LUA_TTABLE);
    auto read_opt_str = [&](int tbl_idx, const char* key, const char* fallback) -> std::string {
        lua_getfield(L, tbl_idx, key);
        std::string out = fallback;
        if (lua_type(L, -1) == LUA_TSTRING) {
            size_t len = 0;
            if (const char* s = lua_tolstring(L, -1, &len)) out.assign(s, len);
        }
        lua_pop(L, 1);
        return out;
    };
    const std::string title = read_opt_str(1, "title", "");
    const std::string message = read_opt_str(1, "message", "");
    const std::string ok_label = read_opt_str(1, "ok_label", "OK");
    const std::string cancel_label = read_opt_str(1, "cancel_label", "Cancel");

    std::vector<FormFieldSpec> fields;
    lua_getfield(L, 1, "fields");
    if (lua_istable(L, -1)) {
        const lua_Integer n = std::min<lua_Integer>(luaL_len(L, -1), 16);
        fields.reserve(static_cast<size_t>(std::max<lua_Integer>(0, n)));
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, -1, i);
            if (lua_istable(L, -1)) {
                const int ftbl = lua_gettop(L);
                FormFieldSpec f;
                f.key = read_opt_str(ftbl, "key", "");
                f.label = read_opt_str(ftbl, "label", f.key.c_str());
                f.hint = read_opt_str(ftbl, "hint", "");
                f.initial_value = read_opt_str(ftbl, "initial", "");
                lua_getfield(L, ftbl, "password");
                f.is_password = (lua_toboolean(L, -1) != 0);
                lua_pop(L, 1);
                if (!f.key.empty()) fields.push_back(std::move(f));
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    PlatformBridgeService::DialogCallback cb;
    if (lua_isfunction(L, 2)) {
        const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
        auto fn_guard = retain_lua_ref(L, host, 2);
        cb = [host, fn_guard, owner](uint64_t req_id, bool accepted, const std::string& json_text) {
            invoke_lua_callback(host, fn_guard, owner, "platform form", 3, [&](lua_State* st) {
                lua_pushboolean(st, accepted ? 1 : 0);
                if (accepted && !json_text.empty()) {
                    if (auto parsed = core::json::parse(json_text); parsed && parsed->is_obj()) {
                        lua_newtable(st);
                        for (const auto& [k, v] : *parsed->as_obj()) {
                            const std::string sv = v.as_str();
                            lua_pushlstring(st, sv.data(), sv.size());
                            lua_setfield(st, -2, k.c_str());
                        }
                    } else {
                        lua_pushnil(st);
                    }
                } else {
                    lua_pushnil(st);
                }
                lua_pushinteger(st, static_cast<lua_Integer>(req_id));
            });
        };
    }

    const uint64_t id = bridge->show_form(caller_mod_id(L), title, message, fields, ok_label, cancel_label, std::move(cb));
    lua_pushinteger(L, static_cast<lua_Integer>(id));
    return 1;
}

int lua_platform_pick_file(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    if (!host->service<PlatformBridgeService>()) {
        lua_pushnil(L); lua_pushliteral(L, "platform_bridge unavailable"); return 2;
    }
    const char* mime = lua_type(L, 1) == LUA_TSTRING ? lua_tostring(L, 1) : "*/*";
    const int cb_idx = (lua_type(L, 1) == LUA_TFUNCTION) ? 1 : 2;
    const uint64_t id = host->service<PlatformBridgeService>()->pick_file(
        caller_mod_id(L), mime, make_lua_picker_cb(L, host, cb_idx));
    lua_pushinteger(L, static_cast<lua_Integer>(id));
    return 1;
}

namespace {

bool is_privileged_store_caller(std::string_view active_mod_id, std::string_view ns) noexcept {
    return active_mod_id.empty() || active_mod_id == "ark.mod_manager" || ns == active_mod_id;
}

bool path_within_root(const std::filesystem::path& root, const std::filesystem::path& target) {
    if (root.empty() || target.empty()) return false;
    return std::mismatch(root.begin(), root.end(), target.begin(), target.end()).first == root.end();
}

bool is_confined_import_path(LuaScriptHost* host, const PlatformBridgeService* bridge, std::string_view active_mod_id,
                             std::string_view raw_path, bool allow_store, bool require_strict_subdir) {
    if (!bridge || active_mod_id.empty() || active_mod_id == "ark.mod_manager") return true;
    const auto status = bridge->status();
    if (status.staging_root.empty() && status.store_root.empty()) return true;
    if (raw_path.empty() || raw_path.find('\0') != std::string_view::npos) return false;

    namespace fs = std::filesystem;
    auto to_u8 = [](std::string_view s) {
        return fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(s.data()), s.size()));
    };
    std::error_code ec;
    const fs::path target = fs::weakly_canonical(to_u8(raw_path), ec);
    if (ec || target.empty()) return false;

    auto under = [&](const fs::path& base) {
        ec.clear();
        const fs::path canon = fs::weakly_canonical(base, ec);
        return !ec && path_within_root(canon, target) && (!require_strict_subdir || target != canon);
    };
    if (!status.staging_root.empty() && under(to_u8(status.staging_root))) return true;
    if (allow_store && !status.store_root.empty() && PlatformBridgeService::is_valid_store_token(active_mod_id) &&
        under(to_u8(status.store_root) / to_u8(active_mod_id))) {
        return true;
    }
    if (host) {
        if (auto* storage = host->service<IModStoragePort>()) {
            const std::string mod_files = storage->mod_files_root(active_mod_id);
            if (!mod_files.empty() && under(to_u8(mod_files))) return true;
        }
    }
    return false;
}

} // namespace

int lua_platform_extract_zip_secure(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    const char* zip_p = luaL_checkstring(L, 1);
    const char* dst_p = luaL_checkstring(L, 2);
    if (!is_confined_import_path(host, host->service<PlatformBridgeService>(), caller_mod_id(L), zip_p, true, false) ||
        !is_confined_import_path(host, host->service<PlatformBridgeService>(), caller_mod_id(L), dst_p, false, true)) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "ZIP extraction paths must stay within import staging or mod private data directory");
        return 2;
    }
    const auto res = PlatformBridgeService::extract_zip_secure(zip_p, dst_p);
    lua_pushboolean(L, res.ok ? 1 : 0);
    if (!res.ok) {
        lua_pushlstring(L, res.error.data(), res.error.size());
        return 2;
    }
    lua_pushinteger(L, res.file_count);
    lua_pushinteger(L, static_cast<lua_Integer>(res.total_bytes));
    return 3;
}

int lua_platform_sha256_file(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    const char* path = luaL_checkstring(L, 1);
    if (!is_confined_import_path(host, host->service<PlatformBridgeService>(), caller_mod_id(L), path, true, false)) {
        lua_pushnil(L); lua_pushliteral(L, "sha256_file path must stay within staging, mod data, or asset store"); return 2;
    }
    std::string err;
    auto hex = PlatformBridgeService::sha256_file(path, &err);
    if (!hex) {
        lua_pushnil(L); lua_pushlstring(L, err.data(), err.size()); return 2;
    }
    lua_pushlstring(L, hex->data(), hex->size());
    return 1;
}

int lua_platform_store_commit(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    if (!host->service<PlatformBridgeService>()) {
        lua_pushnil(L); lua_pushliteral(L, "platform_bridge unavailable"); return 2;
    }
    const char* ns = luaL_checkstring(L, 1);
    const char* item_id = luaL_checkstring(L, 2);
    const char* staged = luaL_checkstring(L, 3);
    if (!is_privileged_store_caller(caller_mod_id(L), ns)) {
        lua_pushnil(L); lua_pushliteral(L, "store namespace must match active mod id"); return 2;
    }
    if (!is_confined_import_path(host, host->service<PlatformBridgeService>(), caller_mod_id(L), staged, true, false)) {
        lua_pushnil(L); lua_pushliteral(L, "staged directory must stay within staging, mod data, or asset store"); return 2;
    }
    std::string err;
    auto rec = host->service<PlatformBridgeService>()->store_commit(ns, item_id, staged, &err);
    if (!rec) {
        lua_pushnil(L); lua_pushlstring(L, err.data(), err.size()); return 2;
    }
    push_asset_record(L, *rec);
    return 1;
}

int lua_platform_store_get(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    if (!host->service<PlatformBridgeService>()) { lua_pushnil(L); return 1; }
    const char* ns = luaL_checkstring(L, 1);
    const char* item_id = luaL_checkstring(L, 2);
    if (!is_privileged_store_caller(caller_mod_id(L), ns)) {
        lua_pushnil(L); lua_pushliteral(L, "store namespace must match active mod id"); return 2;
    }
    if (auto rec = host->service<PlatformBridgeService>()->store_get(ns, item_id)) push_asset_record(L, *rec);
    else lua_pushnil(L);
    return 1;
}

int lua_platform_store_list(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    const char* ns = luaL_checkstring(L, 1);
    if (!is_privileged_store_caller(caller_mod_id(L), ns)) {
        lua_pushnil(L); lua_pushliteral(L, "store namespace must match active mod id"); return 2;
    }
    lua_newtable(L);
    if (!host->service<PlatformBridgeService>()) return 1;
    const auto list = host->service<PlatformBridgeService>()->store_list(ns);
    for (size_t i = 0; i < list.size(); ++i) {
        push_asset_record(L, list[i]);
        lua_seti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int lua_platform_store_delete(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    if (!host->service<PlatformBridgeService>()) {
        lua_pushboolean(L, 0); lua_pushliteral(L, "platform_bridge unavailable"); return 2;
    }
    const char* ns = luaL_checkstring(L, 1);
    const char* item_id = luaL_checkstring(L, 2);
    if (!is_privileged_store_caller(caller_mod_id(L), ns)) {
        lua_pushboolean(L, 0); lua_pushliteral(L, "store namespace must match active mod id"); return 2;
    }
    std::string err;
    return lua_bind::push_mutation_status(L, host->service<PlatformBridgeService>()->store_delete(ns, item_id, &err), err);
}

int lua_platform_store_gc(lua_State* L) {
    auto* host = get_host(L);
    if (!check_platform_cap(L, host, ARK_CAP_FILE_IMPORT, "file_import")) return 2;
    const char* ns = luaL_checkstring(L, 1);
    const char* item_id = luaL_checkstring(L, 2);
    if (!is_privileged_store_caller(caller_mod_id(L), ns)) {
        lua_pushinteger(L, 0); lua_pushliteral(L, "store namespace must match active mod id"); return 2;
    }
    lua_pushinteger(L, host->service<PlatformBridgeService>()
                           ? host->service<PlatformBridgeService>()->store_gc(ns, item_id)
                           : 0);
    return 1;
}

#include "generated/idl_platform_lua_bind.generated.hpp"

namespace lua_bind {

void register_platform(ILuaBindingRegistrar& reg) {
    idl_register_platform(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
