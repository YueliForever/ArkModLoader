#include "lua_catalog_values/catalog_values.hpp"
#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_service/aff_document.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/custom_chart_port.hpp"
#include "chart_service/parser_extension_port.hpp"
#include "sandbox_service/isolation_port.hpp"

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "generated/charts_lua_deps.generated.hpp"

namespace ark::runtime {

static bool register_custom_chart_impl(ICustomChartPort& charts,
                                       LuaScriptHost* host,
                                       const std::string& owner_mod_id,
                                       int32_t priority,
                                       const char* song_id,
                                       const char* song_json,
                                       const char* pack_id,
                                       const char* pack_json,
                                       const char* chart_dir,
                                       std::string* err) {
    CustomChartEntry entry;
    entry.owner_mod_id = owner_mod_id;
    entry.song_id = song_id;
    entry.song_json_object = song_json;
    entry.pack_id = pack_id;
    entry.pack_json_object = pack_json;
    entry.chart_host_dir = chart_dir;
    entry.priority = priority;
    const bool ok = charts.register_chart(std::move(entry), err);
    if (ok && host && charts_ports(host).sandbox_isolation) {
        charts_ports(host).sandbox_isolation->register_protected_song(song_id);
    }
    return ok;
}

namespace {

void read_aff_headers(lua_State* L, AffDocument& doc) {
    std::map<std::string, std::string> values;
    lua_getfield(L, 1, "headers");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_isstring(L, -1)) {
                const std::string key = lua_tostring(L, -2);
                if (key != "AudioOffset" && key != "TimingPointDensityFactor") {
                    values[key] = lua_tostring(L, -1);
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, 1, "source_headers");
    if (lua_istable(L, -1)) {
        for (size_t i = 1, count = lua_rawlen(L, -1); i <= count; ++i) {
            lua_rawgeti(L, -1, static_cast<lua_Integer>(i));
            if (lua_istable(L, -1)) {
                auto key = lua_bind::string_field(L, -1, "key");
                if (values.contains(key)) {
                    doc.extra_headers.emplace_back(std::move(key), lua_bind::string_field(L, -1, "value"));
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    for (auto it = doc.extra_headers.rbegin(); it != doc.extra_headers.rend(); ++it) {
        if (auto node = values.extract(it->first); node) it->second = std::move(node.mapped());
    }
    doc.extra_headers.insert(doc.extra_headers.end(), values.begin(), values.end());
}

} // namespace

int lua_aff_parse(lua_State* L) {
    size_t len = 0;
    const char* src = luaL_checklstring(L, 1, &len);
    std::string working(src ? src : "", len);
    std::vector<std::string> warnings;
    if (auto* host = lua_bind::get_host(L)) {
        if (auto* pext = charts_ports(host).parser_extension; pext && pext->has_hooks_for("aff")) {
            ParserSourceContext pctx;
            pctx.target = "aff";
            pctx.origin = "direct_parse";
            pctx.format = "aff";
            pctx.owner_mod_id = lua_bind::caller_mod_id(L);
            auto pres = pext->process_source("aff", working, pctx);
            if (!pres.text.empty()) working = std::move(pres.text);
            for (const auto& d : pres.diagnostics) {
                if (d.code != "aff_warning") {
                    warnings.push_back(d.severity + ":" + d.code + ": " + d.message);
                }
            }
            if (!pres.ok && !pres.error.empty()) {
                warnings.push_back("error: " + pres.error);
            }
        }
    }
    AffSourceMap source;
    const auto doc = AffDocument::parse(working, &warnings, &source);
    lua_bind::push_aff_document(L, doc, &source);
    lua_bind::push_string_list(L, warnings);
    lua_setfield(L, -2, "warnings");
    return 1;
}

int lua_aff_serialize(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    AffDocument doc;
    read_aff_headers(L, doc);
    doc.audio_offset = lua_bind::int_field(L, 1, "audio_offset", 0);
    lua_getfield(L, 1, "density_factor");
    if (lua_isnumber(L, -1)) { doc.timing_point_density_factor = static_cast<float>(lua_tonumber(L, -1)); doc.has_density_factor = true; }
    lua_pop(L, 1);
    lua_getfield(L, 1, "timing_groups");
    if (lua_istable(L, -1)) {
        for (lua_Integer i = 1, n = luaL_len(L, -1); i <= n; ++i) {
            lua_geti(L, -1, i);
            if (lua_istable(L, -1)) doc.timing_groups.push_back(AffTimingGroup{lua_bind::int_field(L, -1, "id", 0), lua_bind::string_field(L, -1, "attributes")});
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    if (doc.timing_groups.empty()) doc.timing_groups.push_back(AffTimingGroup{0, ""});
    lua_getfield(L, 1, "events");
    if (lua_istable(L, -1)) {
        for (lua_Integer i = 1, n = luaL_len(L, -1); i <= n; ++i) {
            lua_geti(L, -1, i);
            if (lua_istable(L, -1)) doc.events.push_back(lua_bind::parse_aff_event(L, -1));
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    const std::string out = doc.serialize();
    lua_pushlstring(L, out.data(), out.size());
    return 1;
}

#include "generated/idl_charts_lua_bind.generated.hpp"

namespace lua_bind {

void register_charts(ILuaBindingRegistrar& reg)  {
    bind_charts_ports(reg);
    idl_register_charts(reg);
}
void register_aff(ILuaBindingRegistrar& reg)     {
    bind_charts_ports(reg);
    idl_register_aff(reg);
}
void register_unlocks(ILuaBindingRegistrar& reg) {
    bind_charts_ports(reg);
    idl_register_unlocks(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
