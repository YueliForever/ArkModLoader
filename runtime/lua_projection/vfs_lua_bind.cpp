#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ark/core/vfs.hpp"
#include "data/zip_archive.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "vfs_service/vfs_hook_service.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::arg_sv;

static std::optional<std::string> resolve_host_path_lua(LuaScriptHost* host, const char* vpath) {
    if (!host || !vpath || vpath[0] == '\0') return std::nullopt;
    if (auto* vfs_hook = host->service<VfsHookService>()) return vfs_hook->resolve_host_path(vpath);
    if (auto* vfs = host->service<core::VirtualFileSystem>()) {
        if (auto r = vfs->resolve(vpath)) return r->host_path;
    }
    return std::nullopt;
}

namespace {

namespace fs = std::filesystem;

int failed(lua_State* L, const char* message) {
    lua_pushnil(L);
    lua_pushstring(L, message);
    return 2;
}

fs::path utf8_path(std::string_view text) {
    return fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

bool safe_import_path(std::string_view path) {
    return SecureZipExtractor::is_safe_relative_entry_path(path) &&
           !SecureZipExtractor::is_blocked_executable_filename(path);
}

void read_str_or_array_field(lua_State* L, int idx, const char* field, std::vector<std::string>& out) {
    lua_getfield(L, idx, field);
    if (lua_istable(L, -1)) {
        const lua_Integer n = luaL_len(L, -1);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, -1, i);
            if (const char* s = lua_tostring(L, -1)) out.emplace_back(s);
            lua_pop(L, 1);
        }
    } else if (const char* single = lua_tostring(L, -1)) {
        out.emplace_back(single);
    }
    lua_pop(L, 1);
}

std::optional<uint64_t> add_rewrite_rule_lua(core::VirtualFileSystem& vfs, const std::string& mod,
                                             std::string_view scope, std::string_view pattern,
                                             std::string_view target, int32_t default_priority,
                                             lua_State* L, std::string* err) {
    core::VfsRewriteRuleSpec spec;
    spec.priority = default_priority;
    spec.match_mode = core::VfsRewriteMatchMode::Glob;
    spec.pattern.assign(pattern);
    spec.target.assign(target);
    if (lua_istable(L, 4)) {
        spec.priority = lua_bind::int_field(L, 4, "priority", spec.priority);
        const std::string mode = lua_bind::string_field(L, 4, "match_mode");
        if (mode == "exact") spec.match_mode = core::VfsRewriteMatchMode::Exact;
        else if (mode == "prefix") spec.match_mode = core::VfsRewriteMatchMode::Prefix;
        else if (!mode.empty() && mode != "glob") {
            if (err) *err = "match_mode must be 'exact', 'prefix', or 'glob'";
            return std::nullopt;
        }
        read_str_or_array_field(L, 4, "exclude", spec.excludes);
        read_str_or_array_field(L, 4, "excludes", spec.excludes);
        read_str_or_array_field(L, 4, "scenes", spec.scene_filters);
    }
    return vfs.add_rewrite_rule_scoped(mod, scope, std::move(spec), err);
}

core::VfsListOptions decode_vfs_list_options(lua_State* L) {
    core::VfsListOptions opts;
    if (!lua_istable(L, 2)) return opts;
    auto read_bool = [&](const char* k, bool& dst) {
        lua_getfield(L, 2, k);
        if (lua_isboolean(L, -1)) dst = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    };
    read_bool("recursive", opts.recursive);
    read_bool("include_apk", opts.include_apk);
    read_bool("include_vfs", opts.include_vfs);
    const int lim = lua_bind::int_field(L, 2, "limit", 0);
    if (lim > 0) opts.limit = static_cast<size_t>(lim);
    read_str_or_array_field(L, 2, "ext", opts.extensions);
    return opts;
}

} // namespace

int lua_vfs_find_song_asset(lua_State* L) {
    const auto song = arg_sv(L, 1);
    const auto filename = arg_sv(L, 2);
    auto* host = get_host(L);
    auto* vfs = host ? host->service<core::VirtualFileSystem>() : nullptr;
    if (!vfs || !is_valid_custom_song_id(song) || !safe_import_path(filename)) {
        return failed(L, "Invalid song asset path");
    }
    const std::string owner = "live_catalog:" + std::string(song);
    const auto resolved = vfs->resolve("songs/" + std::string(song) + "/" + std::string(filename));
    std::error_code ec;
    if (!resolved || (resolved->owner_mod_id != owner && resolved->owner_mod_id != caller_mod_id(L)) ||
        !fs::is_regular_file(utf8_path(resolved->host_path), ec)) {
        return failed(L, "Song asset is not mounted");
    }
    lua_pushlstring(L, resolved->host_path.data(), resolved->host_path.size());
    return 1;
}

int lua_vfs_read_song_text(lua_State* L) {
    const int results = lua_vfs_find_song_asset(L);
    if (results != 1) return results;
    const fs::path path = utf8_path(arg_sv(L, -1));
    std::error_code ec;
    const auto size = fs::is_regular_file(path, ec) ? fs::file_size(path, ec) : 0;
    if (ec || size == 0 || size > 2 * 1024 * 1024) return failed(L, "Invalid or oversized text asset");
    std::ifstream in(path, std::ios::binary);
    std::string data(static_cast<size_t>(size), '\0');
    if (!in || !in.read(data.data(), static_cast<std::streamsize>(size)) || data.find('\0') != std::string::npos) {
        return failed(L, "Invalid text asset");
    }
    lua_pushlstring(L, data.data(), data.size());
    return 1;
}

#include "generated/idl_vfs_lua_bind.generated.hpp"

namespace lua_bind {

void register_vfs(ILuaBindingRegistrar& reg)         { idl_register_vfs(reg); }
void register_song_assets(ILuaBindingRegistrar& reg) { idl_register_song_assets(reg); }

} // namespace lua_bind

} // namespace ark::runtime
