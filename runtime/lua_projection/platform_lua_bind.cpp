#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ark/core/json.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "storage_service/mod_storage_port.hpp"

#include <algorithm>
#include <filesystem>
#include <string>

#include "generated/platform_lua_deps.generated.hpp"

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::retain_lua_ref;

inline void push_asset_record(lua_State* L, const AssetStoreRecord& value);
inline void encode_image_process_result(lua_State* L, const ImageProcessResult& value);
inline ImageProcessSpec decode_image_process_spec(lua_State* L, int idx);
inline PlaceholderCoverSpec decode_placeholder_cover_spec(lua_State* L, int idx);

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
    const auto& token = core::current_owner();
    return core::is_manager() || (token && token->active() && token->mod_id == m && ns == m);
}
bool is_confined_import_path(LuaScriptHost* host, const PlatformBridgeService* b, std::string_view m,
                             std::string_view p, bool allow_store, bool strict_sub) {
    if (!b) return false;
    const std::string root = (host && platform_ports(host).mod_storage) ? platform_ports(host).mod_storage->mod_files_root(m) : "";
    return b->is_confined_import_path(m, p, root, allow_store, strict_sub);
}
} // namespace

static ZipExtractResult extract_zip_secure_lua(LuaScriptHost* host, const std::string& mod_id,
                                               const char* zp, const char* dp, lua_State* L) {
    auto* b = platform_ports(host).platform_bridge_service;
    if (!is_confined_import_path(host, b, mod_id, zp, true, false) ||
        !is_confined_import_path(host, b, mod_id, dp, false, true)) {
        return {false, 0, 0, "ZIP extraction paths must stay within import staging or mod private data directory"};
    }
    uint32_t max_entries = 0;
    if (L && lua_istable(L, 3)) {
        lua_getfield(L, 3, "max_entries");
        if (lua_isinteger(L, -1)) {
            const lua_Integer v = lua_tointeger(L, -1);
            if (v > 0) {
                max_entries = static_cast<uint32_t>(std::min<lua_Integer>(v, 32768));
            }
        }
        lua_pop(L, 1);
    }
    if (max_entries > 0) {
        return PlatformBridgeService::extract_zip_secure(zp, dp, max_entries);
    }
    return PlatformBridgeService::extract_zip_secure(zp, dp);
}

static ZipExtractResult create_zip_secure_lua(LuaScriptHost* host, const std::string& mod_id,
                                              const char* src_dir, const char* zip_path) {
    auto* b = platform_ports(host).platform_bridge_service;
    if (!is_confined_import_path(host, b, mod_id, src_dir, true, false) ||
        !is_confined_import_path(host, b, mod_id, zip_path, false, true)) {
        return {false, 0, 0, "ZIP creation paths must stay within import staging, asset store, or mod private data directory"};
    }
    return PlatformBridgeService::create_zip_secure(src_dir ? src_dir : "", zip_path ? zip_path : "");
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

static PlatformBridgeService::ImportCallback import_callback(
    LuaScriptHost* host, const std::string& owner, lua_State* L, int index, const char* name) {
    return [host, owner, name, ref = retain_lua_ref(L, host, index)](const RequestReceipt& receipt) {
        invoke_lua_callback(host, ref, owner, name, 3, [&](lua_State* vm) {
            const auto* record = std::any_cast<AssetStoreRecord>(&receipt.result);
            if (record && receipt.phase == RequestPhase::Succeeded) push_asset_record(vm, *record);
            else if (const auto* count = std::any_cast<uint32_t>(&receipt.result)) lua_pushinteger(vm, *count);
            else lua_pushnil(vm);
            if (receipt.phase == RequestPhase::Unconfirmed) lua_pushliteral(vm, "unconfirmed");
            else lua_pushlstring(vm, receipt.error.data(), receipt.error.size());
            lua_pushinteger(vm, static_cast<lua_Integer>(receipt.id));
        });
    };
}

static std::optional<uint64_t> stage_import_async_lua(PlatformBridgeService& bridge, LuaScriptHost* host,
    const std::string& owner, lua_State* L, std::string* err, bool zip) {
    const auto src = lua_bind::arg_sv(L, 1);
    const auto dst = lua_bind::arg_sv(L, 2);
    const int index = zip ? 4 : 3;
    luaL_checktype(L, index, LUA_TFUNCTION);
    std::optional<uint32_t> limit;
    if (zip) limit = static_cast<uint32_t>(std::clamp<lua_Integer>(luaL_checkinteger(L, 3), 1, 32768));
    auto* storage = platform_ports(host).mod_storage;
    auto id = bridge.stage_import_async(owner, std::string(src), std::string(dst), limit,
        storage ? storage->mod_files_root(owner) : std::string{},
        import_callback(host, owner, L, index, zip ? "platform.extract_zip_secure_async" : "platform.copy_import_file_async"), err);
    if (!id) return std::nullopt;
    return id;
}

static std::optional<uint64_t> copy_import_file_async_lua(PlatformBridgeService& bridge, LuaScriptHost* host,
    const std::string& owner, lua_State* L, std::string* err) {
    return stage_import_async_lua(bridge, host, owner, L, err, false);
}

static std::optional<uint64_t> extract_zip_secure_async_lua(PlatformBridgeService& bridge, LuaScriptHost* host,
    const std::string& owner, lua_State* L, std::string* err) {
    return stage_import_async_lua(bridge, host, owner, L, err, true);
}

static std::optional<uint64_t> store_commit_async_lua(PlatformBridgeService& bridge, LuaScriptHost* host,
                                                      const std::string& owner, lua_State* L, std::string* err) {
    const auto ns = lua_bind::arg_sv(L, 1);
    const auto item = lua_bind::arg_sv(L, 2);
    const auto dir = lua_bind::arg_sv(L, 3);
    luaL_checktype(L, 4, LUA_TFUNCTION);
    if (!is_privileged_store_caller(owner, ns)) {
        if (err) *err = "store namespace must match active mod id";
        return std::nullopt;
    }
    auto* storage = platform_ports(host).mod_storage;
    auto callback = import_callback(host, owner, L, 4, "platform.store_commit_async");
    const auto id = bridge.store_commit_async(owner, std::string(ns), std::string(item), std::string(dir),
                                              storage ? storage->mod_files_root(owner) : std::string{},
                                              std::move(callback), err);
    if (!id) return std::nullopt;
    return id;
}

static bool copy_import_file_lua(PlatformBridgeService& b, LuaScriptHost* host, const std::string& m, const char* src, const char* dst, std::string* err) {
    if (!is_confined_import_path(host, &b, m, src, true, false) ||
        !is_confined_import_path(host, &b, m, dst, false, true)) {
        if (err) *err = "copy_import_file paths must stay within staging, mod data, or asset store (dst must be inside staging or mod data)";
        return false;
    }
    return b.copy_import_file(src ? src : "", dst ? dst : "", err);
}

static std::optional<AssetStoreRecord> store_patch_file_lua(PlatformBridgeService& b, LuaScriptHost* host, const std::string& m, const char* ns, const char* id, const char* rel_path, const char* src_path, std::string* err) {
    if (!is_privileged_store_caller(m, ns)) { if (err) *err = "store namespace must match active mod id"; return std::nullopt; }
    if (src_path && src_path[0] != '\0' && !is_confined_import_path(host, &b, m, src_path, true, false)) {
        if (err) *err = "store_patch_file source path must stay within staging, mod data, or asset store";
        return std::nullopt;
    }
    return b.store_patch_file(ns ? ns : "", id ? id : "", rel_path ? rel_path : "", src_path ? src_path : "", err);
}

static bool store_delete_lua(PlatformBridgeService& b, const std::string& m, const char* ns, const char* id, std::string* err) {
    if (!is_privileged_store_caller(m, ns)) { if (err) *err = "store namespace must match active mod id"; return false; }
    return b.store_delete(ns, id, err);
}

static bool parse_toast_long(lua_State* L) {
    return lua_isstring(L, 2) ? std::string_view(lua_tostring(L, 2)) == "long" : (lua_isboolean(L, 2) && lua_toboolean(L, 2) != 0);
}

static std::optional<uint64_t> process_image_lua(PlatformBridgeService& b, LuaScriptHost* host, const std::string& m, const ImageProcessSpec& s, PlatformBridgeService::ImageCallback cb, std::string* err) {
    if (!is_confined_import_path(host, &b, m, s.src_path, true, false) || !is_confined_import_path(host, &b, m, s.dst_path, true, true)) {
        if (err) *err = "Image paths must stay within staging, mod data, or asset store";
        return std::nullopt;
    }
    return b.process_image(m, s, std::move(cb));
}

static std::optional<uint64_t> render_placeholder_cover_lua(PlatformBridgeService& b, LuaScriptHost* host, const std::string& m, const PlaceholderCoverSpec& s, PlatformBridgeService::ImageCallback cb, std::string* err) {
    if (!is_confined_import_path(host, &b, m, s.dst_path, true, true)) {
        if (err) *err = "Placeholder output path must stay within staging, mod data, or asset store";
        return std::nullopt;
    }
    return b.render_placeholder_cover(m, s, std::move(cb));
}

static std::optional<uint64_t> export_file_to_directory_lua(PlatformBridgeService& b, LuaScriptHost* host,
                                                            const std::string& m, lua_State* L, std::string* err) {
    const char* src_path = luaL_checkstring(L, 1);
    std::string suggested_name;
    std::string mime_type = "application/octet-stream";
    int cb_idx = 2;
    if (lua_type(L, 2) == LUA_TSTRING) {
        suggested_name = lua_tostring(L, 2);
        cb_idx = 3;
        if (lua_type(L, 3) == LUA_TSTRING) {
            mime_type = lua_tostring(L, 3);
            cb_idx = 4;
        }
    }
    if (!is_confined_import_path(host, &b, m, src_path, true, false)) {
        if (err) *err = "Export source path must stay within staging, mod data, or asset store";
        return std::nullopt;
    }
    PlatformBridgeService::PickerCallback cb;
    if (lua_isfunction(L, cb_idx)) {
        cb = make_lua_picker_cb(L, host, cb_idx);
    }
    const uint64_t req_id = b.export_file_to_directory(m, src_path, suggested_name, mime_type, std::move(cb));
    if (req_id == 0) {
        if (err) *err = "Failed to start file export request";
        return std::nullopt;
    }
    return req_id;
}

static std::optional<uint64_t> watch_store_lua(PlatformBridgeService& b, LuaScriptHost* host,
                                               const std::string& m, lua_State* L, std::string* err) {
    StoreWatchOptions opts{};
    int cb_idx = 1;
    if (lua_istable(L, 1)) {
        opts.key = lua_bind::string_field(L, 1, "key");
        opts.path = lua_bind::string_field(L, 1, "path");
        opts.ns = lua_bind::string_field(L, 1, "namespace");
        if (opts.ns.empty()) opts.ns = lua_bind::string_field(L, 1, "ns");
        opts.poll_interval_ms = static_cast<uint32_t>(
            std::max<int>(50, lua_bind::int_field(L, 1, "poll_interval_ms", 1000)));
        opts.max_entries = static_cast<uint32_t>(
            std::max<int>(16, lua_bind::int_field(L, 1, "max_entries", 4096)));
        lua_getfield(L, 1, "recursive");
        if (lua_isboolean(L, -1)) opts.recursive = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 1, "emit_initial");
        if (lua_isboolean(L, -1)) opts.emit_initial = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        cb_idx = 2;
    }
    if (!lua_isfunction(L, cb_idx)) {
        if (err) *err = "watch_store requires a callback function";
        return std::nullopt;
    }
    const std::string owner = m.empty() ? "unknown" : m;
    auto fn_guard = retain_lua_ref(L, host, cb_idx);
    auto cb = [host, fn_guard, owner](const StoreWatchEvent& ev) {
        invoke_lua_callback(host, fn_guard, owner, "platform watch_store", 1, [&](lua_State* st) {
            lua_newtable(st);
            lua_pushinteger(st, static_cast<lua_Integer>(ev.watch_id));
            lua_setfield(st, -2, "watch_id");
            lua_pushlstring(st, ev.key.data(), ev.key.size());
            lua_setfield(st, -2, "key");
            lua_pushlstring(st, ev.scope_kind.data(), ev.scope_kind.size());
            lua_setfield(st, -2, "scope_kind");
            lua_pushlstring(st, ev.ns.data(), ev.ns.size());
            lua_setfield(st, -2, "namespace");
            auto push_vec = [&](const char* k, const std::vector<std::string>& vec) {
                lua_createtable(st, static_cast<int>(vec.size()), 0);
                for (size_t i = 0; i < vec.size(); ++i) {
                    lua_pushlstring(st, vec[i].data(), vec[i].size());
                    lua_rawseti(st, -2, static_cast<lua_Integer>(i + 1));
                }
                lua_setfield(st, -2, k);
            };
            push_vec("added", ev.added);
            push_vec("modified", ev.modified);
            push_vec("removed", ev.removed);
            lua_pushinteger(st, static_cast<lua_Integer>(ev.total_files));
            lua_setfield(st, -2, "total_files");
            lua_pushinteger(st, static_cast<lua_Integer>(ev.generation));
            lua_setfield(st, -2, "generation");
            lua_pushinteger(st, static_cast<lua_Integer>(ev.scanned_at_ms));
            lua_setfield(st, -2, "scanned_at_ms");
        });
    };
    const std::string mod_files_root =
        (host && platform_ports(host).mod_storage) ? platform_ports(host).mod_storage->mod_files_root(m) : "";
    return b.watch_store(m, opts, mod_files_root, std::move(cb), err);
}

static uint32_t poll_store_watches_lua(PlatformBridgeService& b, const std::string& m, lua_State* L) {
    uint64_t watch_id = 0;
    if (lua_isinteger(L, 1)) {
        const lua_Integer v = lua_tointeger(L, 1);
        if (v > 0) watch_id = static_cast<uint64_t>(v);
    }
    return b.poll_store_watches(m, watch_id);
}

int lua_platform_capabilities(lua_State* L) {
    auto* host = get_host(L);
    auto* bridge = platform_ports(host).platform_bridge_service;
    const PlatformCapabilities caps = bridge ? bridge->capabilities() : PlatformCapabilities{};
    lua_createtable(L, 0, 28);
    lua_pushlstring(L, caps.platform.data(), caps.platform.size());
    lua_setfield(L, -2, "platform");
    auto set_u32 = [&](const char* k, uint32_t v) {
        lua_pushinteger(L, static_cast<lua_Integer>(v));
        lua_setfield(L, -2, k);
    };
    auto set_b = [&](const char* k, bool v) {
        lua_pushboolean(L, v ? 1 : 0);
        lua_setfield(L, -2, k);
    };
    set_u32("supported_mask", caps.supported_mask);
    set_u32("file_storage_mask", caps.file_storage_mask);
    set_u32("system_ui_mask", caps.system_ui_mask);
    set_u32("lifecycle_input_mask", caps.lifecycle_input_mask);
    set_u32("background_task_mask", caps.background_task_mask);
    set_b("file_picker", caps.file_picker);
    set_b("directory_picker", caps.directory_picker);
    set_b("file_export", caps.file_export);
    set_b("asset_store", caps.asset_store);
    set_b("secure_zip", caps.secure_zip);
    set_b("zlib_deflate", caps.zlib_deflate);
    set_b("alert_dialog", caps.alert_dialog);
    set_b("confirm_dialog", caps.confirm_dialog);
    set_b("text_input_dialog", caps.text_input_dialog);
    set_b("form_dialog", caps.form_dialog);
    set_b("toast", caps.toast);
    set_b("clipboard", caps.clipboard);
    set_b("share_file", caps.share_file);
    set_b("open_url", caps.open_url);
    set_b("safe_area", caps.safe_area);
    set_b("window_input_block", caps.window_input_block);
    set_b("key_forwarding", caps.key_forwarding);
    set_b("host_app_info", caps.host_app_info);
    set_b("diagnostics", caps.diagnostics);
    set_b("image_process", caps.image_process);
    set_b("placeholder_cover", caps.placeholder_cover);
    set_b("package_updater", caps.package_updater);
    return 1;
}

#include "generated/idl_platform_lua_bind.generated.hpp"

namespace lua_bind {

void register_platform(ILuaBindingRegistrar& reg) {
    bind_platform_ports(reg);
    idl_register_platform(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
