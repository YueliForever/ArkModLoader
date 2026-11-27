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

namespace {

std::optional<CustomSongScorePolicy> parse_custom_score_policy(std::string_view sv) noexcept {
    if (sv == "local_only") return CustomSongScorePolicy::LocalOnly;
    if (sv == "not_saved") return CustomSongScorePolicy::NotSaved;
    return std::nullopt;
}

const char* custom_score_policy_name(CustomSongScorePolicy pol) noexcept {
    return pol == CustomSongScorePolicy::LocalOnly ? "local_only" : "not_saved";
}

void push_str_vec_field(lua_State* L, const char* key, const std::vector<std::string>& items) {
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); ++i) {
        lua_pushlstring(L, items[i].data(), items[i].size());
        lua_seti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, key);
}

} // namespace

int lua_catalog_on_custom_favorite(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    const int32_t priority = static_cast<int32_t>(luaL_optinteger(L, 2, 0));
    if (!host || !host->service<LiveCatalogService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_guard = retain_lua_ref(L, host, 1);
    const uint64_t h = host->service<LiveCatalogService>()->on_custom_favorite_click(
        owner,
        [host, fn_guard, owner](const std::string& song_id, const std::string& pack_id,
                                void* /*cell*/, bool is_active) -> bool {
            bool consumed = false;
            invoke_lua_callback_ret(
                host, fn_guard, owner, "catalog.on_custom_favorite", 3, 1,
                [&](lua_State* st) {
                    lua_pushlstring(st, song_id.data(), song_id.size());
                    lua_pushlstring(st, pack_id.data(), pack_id.size());
                    lua_pushboolean(st, is_active ? 1 : 0);
                },
                [&](lua_State* st) { consumed = lua_toboolean(st, -1) != 0; });
            return consumed;
        },
        priority);
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_catalog_on_custom_cell_update(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    const int32_t priority = static_cast<int32_t>(luaL_optinteger(L, 2, 0));
    if (!host || !host->service<LiveCatalogService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_guard = retain_lua_ref(L, host, 1);
    const uint64_t h = host->service<LiveCatalogService>()->on_custom_cell_update(
        owner,
        [host, fn_guard, owner](const std::string& song_id, int32_t rc, void* cell_ptr) {
            ArkNodeHandle cell_h = 0;
            if (host->service<IUiBridgePort>() && cell_ptr) {
                cell_h = host->service<IUiBridgePort>()->wrap_borrowed_node(cell_ptr, nullptr);
            }
            invoke_lua_callback(host, fn_guard, owner, "catalog.on_custom_cell_update", 3, [&](lua_State* st) {
                lua_pushlstring(st, song_id.data(), song_id.size());
                lua_pushinteger(st, rc);
                lua_pushinteger(st, static_cast<lua_Integer>(cell_h));
            });
        },
        priority);
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_catalog_on_collision_notice(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (!host || !host->service<LiveCatalogService>()) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = caller_mod_id(L).empty() ? "unknown" : caller_mod_id(L);
    auto fn_guard = retain_lua_ref(L, host, 1);
    const uint64_t h = host->service<LiveCatalogService>()->on_collision_notice(
        owner, [host, fn_guard, owner](const CollisionReport& rep) {
            invoke_lua_callback(host, fn_guard, owner, "catalog.on_collision_notice", 1,
                                [&](lua_State* st) { encode_collision_report(st, rep); });
        });
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    return 1;
}

int lua_catalog_live_status(lua_State* L) {
    auto* host = get_host(L);
    auto* svc = host ? host->service<LiveCatalogService>() : nullptr;
    if (!svc) {
        lua_newtable(L);
        return 1;
    }
    encode_live_catalog_status(L, svc->status());
    push_str_vec_field(L, "custom_songs", svc->list_live_custom_song_ids());
    push_str_vec_field(L, "custom_packs", svc->list_live_custom_pack_ids());
    return 1;
}

#include "generated/idl_live_catalog_lua_bind.generated.hpp"

namespace lua_bind {

void register_catalog(ILuaBindingRegistrar& reg) {
    idl_register_catalog(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
