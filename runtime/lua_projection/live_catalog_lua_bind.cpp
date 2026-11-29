#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_service/catalog_port.hpp"
#include "chart_service/custom_chart_port.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::invoke_lua_callback_ret;
using lua_bind::push_pack_table;
using lua_bind::push_song_table;
using lua_bind::retain_lua_ref;

inline void encode_collision_report(lua_State* L, const CollisionReport& value);
inline void encode_live_catalog_status(lua_State* L, const LiveCatalogStatus& value);
inline LiveSongSpec decode_live_song_spec(lua_State* L, int idx, const std::string& owner);

namespace {

void read_rc_file_map(lua_State* L, int table_idx, const char* field, std::map<int32_t, std::string>& out) {
    lua_getfield(L, lua_absindex(L, table_idx), field);
    if (lua_istable(L, -1)) {
        for (lua_pushnil(L); lua_next(L, -2) != 0; lua_pop(L, 1)) {
            int ok = 0;
            int32_t rc = -1;
            if (lua_isinteger(L, -2)) rc = static_cast<int32_t>(lua_tointegerx(L, -2, &ok));
            else if (const char* ks = lua_tostring(L, -2); ks && ks[0] >= '0' && ks[0] <= '4' && ks[1] == '\0') { rc = ks[0] - '0'; ok = 1; }
            if (ok && rc >= 0 && rc <= 4 && lua_isstring(L, -1)) {
                size_t len = 0;
                if (const char* v = lua_tolstring(L, -1, &len); v && len > 0) out[rc].assign(v, len);
            }
        }
    }
    lua_pop(L, 1);
}

LiveSongSpec decode_live_song_spec_ext(lua_State* L, int idx, const std::string& owner) {
    LiveSongSpec spec = decode_live_song_spec(L, idx, owner);
    read_rc_file_map(L, idx, "aff_files", spec.aff_files);
    read_rc_file_map(L, idx, "jacket_files", spec.jacket_files);
    read_rc_file_map(L, idx, "small_jacket_files", spec.small_jacket_files);
    read_rc_file_map(L, idx, "audio_files", spec.audio_files);
    read_rc_file_map(L, idx, "background_files", spec.background_files);
    return spec;
}

std::optional<CustomSongScorePolicy> parse_custom_score_policy(std::string_view sv) noexcept {
    if (sv == "local_only") return CustomSongScorePolicy::LocalOnly;
    return sv == "not_saved" ? std::optional{CustomSongScorePolicy::NotSaved} : std::nullopt;
}
const char* custom_score_policy_name(CustomSongScorePolicy pol) noexcept {
    return pol == CustomSongScorePolicy::LocalOnly ? "local_only" : "not_saved";
}
void push_str_vec_field(lua_State* L, const char* key, const std::vector<std::string>& items) {
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); ++i) { lua_pushlstring(L, items[i].data(), items[i].size()); lua_seti(L, -2, static_cast<lua_Integer>(i + 1)); }
    lua_setfield(L, -2, key);
}

} // namespace

int lua_catalog_on_custom_favorite(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 2, 0));
    auto* svc = host ? host->service<LiveCatalogService>() : nullptr;
    if (!svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto g = retain_lua_ref(L, host, 1);
    lua_pushinteger(L, static_cast<lua_Integer>(svc->on_custom_favorite_click(owner,
        [host, g, owner](const std::string& sid, const std::string& pid, void*, bool act) {
            bool c = false;
            invoke_lua_callback_ret(host, g, owner, "catalog.on_custom_favorite", 3, 1,
                [&](lua_State* st) { lua_pushlstring(st, sid.data(), sid.size()); lua_pushlstring(st, pid.data(), pid.size()); lua_pushboolean(st, act ? 1 : 0); },
                [&](lua_State* st) { c = lua_toboolean(st, -1) != 0; });
            return c;
        }, prio)));
    return 1;
}

int lua_catalog_on_custom_cell_update(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    const int32_t prio = static_cast<int32_t>(luaL_optinteger(L, 2, 0));
    auto* svc = host ? host->service<LiveCatalogService>() : nullptr;
    if (!svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto g = retain_lua_ref(L, host, 1);
    lua_pushinteger(L, static_cast<lua_Integer>(svc->on_custom_cell_update(owner,
        [host, g, owner](const std::string& sid, int32_t rc, void* cell) {
            const ArkNodeHandle ch = (cell && host->service<IUiBridgePort>()) ? host->service<IUiBridgePort>()->wrap_borrowed_node(cell, nullptr) : 0;
            invoke_lua_callback(host, g, owner, "catalog.on_custom_cell_update", 3, [&](lua_State* st) {
                lua_pushlstring(st, sid.data(), sid.size()); lua_pushinteger(st, rc); lua_pushinteger(st, static_cast<lua_Integer>(ch));
            });
        }, prio)));
    return 1;
}

int lua_catalog_on_collision_notice(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    auto* svc = host ? host->service<LiveCatalogService>() : nullptr;
    if (!svc) { lua_pushinteger(L, 0); return 1; }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto g = retain_lua_ref(L, host, 1);
    lua_pushinteger(L, static_cast<lua_Integer>(svc->on_collision_notice(owner,
        [host, g, owner](const CollisionReport& rep) {
            invoke_lua_callback(host, g, owner, "catalog.on_collision_notice", 1, [&](lua_State* st) { encode_collision_report(st, rep); });
        })));
    return 1;
}

int lua_catalog_live_status(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = host ? host->service<LiveCatalogService>() : nullptr;
    if (!svc) { lua_newtable(L); return 1; }
    encode_live_catalog_status(L, svc->status());
    push_str_vec_field(L, "custom_songs", svc->list_live_custom_song_ids());
    push_str_vec_field(L, "custom_packs", svc->list_live_custom_pack_ids());
    return 1;
}

std::optional<std::string> resolve_bg_path_lua(ICatalogPort& catalog, lua_State* L) {
    const char* song_id = luaL_checkstring(L, 1);
    if (!song_id || song_id[0] == '\0') return std::nullopt;
    int32_t diff = -1;
    int oi = 0;
    if (lua_isinteger(L, 2)) {
        diff = static_cast<int32_t>(lua_tointeger(L, 2));
        if (lua_istable(L, 3)) oi = 3;
    } else if (lua_istable(L, 2)) {
        oi = 2;
    }
    CatalogBgResolveOptions opts;
    if (oi > 0) {
        lua_getfield(L, oi, "prefer_inverse");
        if (lua_isboolean(L, -1)) opts.prefer_inverse = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        if (lua_bind::string_field(L, oi, "time_of_day") == "night") opts.night = true;
        if (auto res = lua_bind::string_field(L, oi, "resolution"); !res.empty()) opts.resolution = std::move(res);
    }
    return catalog.resolve_bg_path(song_id, diff, opts);
}

bool read_cascade_flag(lua_State* L) {
    if (lua_isboolean(L, 2)) return lua_toboolean(L, 2) != 0;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "cascade_songs");
        const bool v = lua_isboolean(L, -1) && lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        return v;
    }
    return false;
}

#include "generated/idl_live_catalog_lua_bind.generated.hpp"

namespace lua_bind {

void register_catalog(ILuaBindingRegistrar& reg) {
    idl_register_catalog(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
