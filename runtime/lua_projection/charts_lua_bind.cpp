#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "chart_service/aff_document.hpp"
#include "chart_service/catalog_service.hpp"
#include "chart_service/custom_chart_service.hpp"
#include "sandbox_service/isolation_port.hpp"

#include <string>
#include <utility>
#include <vector>

namespace ark::runtime {

static bool register_custom_chart_impl(CustomChartService& charts,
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
    if (ok && host && host->service<ISandboxIsolationPort>()) {
        host->service<ISandboxIsolationPort>()->register_protected_song(song_id);
    }
    return ok;
}

#include "generated/idl_charts_lua_bind.generated.hpp"

namespace {

const char* aff_type_name(AffEventType t) noexcept {
    switch (t) {
        case AffEventType::Timing:       return "timing";
        case AffEventType::Tap:          return "tap";
        case AffEventType::Hold:         return "hold";
        case AffEventType::Arc:          return "arc";
        case AffEventType::Camera:       return "camera";
        case AffEventType::SceneControl: return "scenecontrol";
        default:                         return "custom";
    }
}

void push_string_list(lua_State* L, const std::vector<std::string>& items) {
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); ++i) {
        lua_pushstring(L, items[i].c_str());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}

void read_string_list(lua_State* L, int table_idx, const char* key, std::vector<std::string>& out) {
    lua_getfield(L, table_idx, key);
    if (lua_istable(L, -1)) {
        const lua_Integer n = luaL_len(L, -1);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, -1, i);
            if (const char* s = lua_tostring(L, -1)) out.emplace_back(s);
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

} // namespace

namespace lua_bind {

void push_pack_table(lua_State* L, const CatalogPack& p) {
    encode_catalog_pack(L, p);
    lua_pushstring(L, p.display_name("en").c_str());
    lua_setfield(L, -2, "name");
}

void push_song_table(lua_State* L, const CatalogSong& s) {
    encode_catalog_song(L, s);
    lua_pushstring(L, s.display_title("en").c_str());
    lua_setfield(L, -2, "title");
}

void push_aff_document(lua_State* L, const AffDocument& doc, bool include_arctype) {
    lua_createtable(L, 0, include_arctype ? 8 : 7);
    lua_pushinteger(L, doc.audio_offset);
    lua_setfield(L, -2, "audio_offset");
    if (doc.has_density_factor) {
        lua_pushnumber(L, doc.timing_point_density_factor);
        lua_setfield(L, -2, "density_factor");
    }

    lua_createtable(L, 0, static_cast<int>(doc.extra_headers.size()));
    for (const auto& [k, v] : doc.extra_headers) {
        lua_pushlstring(L, v.data(), v.size());
        lua_setfield(L, -2, k.c_str());
    }
    lua_setfield(L, -2, "headers");

    lua_createtable(L, static_cast<int>(doc.timing_groups.size()), 0);
    for (size_t i = 0; i < doc.timing_groups.size(); ++i) {
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, doc.timing_groups[i].id);                lua_setfield(L, -2, "id");
        lua_pushstring(L, doc.timing_groups[i].attributes.c_str()); lua_setfield(L, -2, "attributes");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "timing_groups");

    lua_createtable(L, static_cast<int>(doc.events.size()), 0);
    for (size_t i = 0; i < doc.events.size(); ++i) {
        const auto& ev = doc.events[i];
        lua_createtable(L, 0, 12);
        lua_pushstring(L, aff_type_name(ev.type)); lua_setfield(L, -2, "type");
        lua_pushinteger(L, ev.timing_group);       lua_setfield(L, -2, "timing_group");
        lua_pushinteger(L, ev.time_ms);            lua_setfield(L, -2, "time_ms");
        switch (ev.type) {
            case AffEventType::Timing:
                lua_pushnumber(L, ev.bpm);   lua_setfield(L, -2, "bpm");
                lua_pushnumber(L, ev.beats); lua_setfield(L, -2, "beats");
                break;
            case AffEventType::Tap:
                lua_pushnumber(L, ev.lane);  lua_setfield(L, -2, "lane");
                break;
            case AffEventType::Hold:
                lua_pushinteger(L, ev.end_time_ms); lua_setfield(L, -2, "end_time_ms");
                lua_pushnumber(L, ev.lane);         lua_setfield(L, -2, "lane");
                break;
            case AffEventType::Arc:
                lua_pushinteger(L, ev.end_time_ms);        lua_setfield(L, -2, "end_time_ms");
                lua_pushnumber(L, ev.x1);                  lua_setfield(L, -2, "x1");
                lua_pushnumber(L, ev.x2);                  lua_setfield(L, -2, "x2");
                lua_pushnumber(L, ev.y1);                  lua_setfield(L, -2, "y1");
                lua_pushnumber(L, ev.y2);                  lua_setfield(L, -2, "y2");
                lua_pushstring(L, ev.easing.c_str());      lua_setfield(L, -2, "easing");
                lua_pushinteger(L, ev.color);              lua_setfield(L, -2, "color");
                lua_pushstring(L, ev.fx.c_str());          lua_setfield(L, -2, "fx");
                if (include_arctype) {
                    lua_pushstring(L, !ev.arctype.empty() ? ev.arctype.c_str() : (ev.is_skyline ? "true" : "false"));
                    lua_setfield(L, -2, "arctype");
                }
                lua_pushboolean(L, ev.is_skyline ? 1 : 0); lua_setfield(L, -2, "is_skyline");
                lua_createtable(L, static_cast<int>(ev.arctaps.size()), 0);
                for (size_t j = 0; j < ev.arctaps.size(); ++j) {
                    lua_pushinteger(L, ev.arctaps[j]);
                    lua_rawseti(L, -2, static_cast<lua_Integer>(j + 1));
                }
                lua_setfield(L, -2, "arctaps");
                break;
            case AffEventType::Camera:
                lua_pushnumber(L, ev.cam_tx);             lua_setfield(L, -2, "tx");
                lua_pushnumber(L, ev.cam_ty);             lua_setfield(L, -2, "ty");
                lua_pushnumber(L, ev.cam_tz);             lua_setfield(L, -2, "tz");
                lua_pushnumber(L, ev.cam_rx);             lua_setfield(L, -2, "rx");
                lua_pushnumber(L, ev.cam_ry);             lua_setfield(L, -2, "ry");
                lua_pushnumber(L, ev.cam_rz);             lua_setfield(L, -2, "rz");
                lua_pushstring(L, ev.cam_easing.c_str()); lua_setfield(L, -2, "easing");
                lua_pushinteger(L, ev.duration_ms);       lua_setfield(L, -2, "duration_ms");
                break;
            case AffEventType::SceneControl:
                lua_pushstring(L, ev.sc_type.c_str());    lua_setfield(L, -2, "sc_type");
                push_string_list(L, ev.sc_params);        lua_setfield(L, -2, "params");
                break;
            case AffEventType::Custom:
                lua_pushstring(L, ev.custom_keyword.c_str()); lua_setfield(L, -2, "keyword");
                lua_pushstring(L, ev.raw_line.c_str());       lua_setfield(L, -2, "raw");
                push_string_list(L, ev.custom_args);          lua_setfield(L, -2, "args");
                break;
        }
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "events");

    encode_aff_stats(L, doc.compute_stats());
    lua_setfield(L, -2, "stats");
}

AffEvent parse_aff_event(lua_State* L, int idx) {
    const int abs_idx = lua_absindex(L, idx);
    AffEvent ev;
    auto get_i = [&](const char* f, int32_t def = 0) {
        lua_getfield(L, abs_idx, f);
        int32_t v = lua_isnumber(L, -1) ? static_cast<int32_t>(lua_tointeger(L, -1)) : def;
        lua_pop(L, 1);
        return v;
    };
    auto get_f = [&](const char* f, float def = 0.0f) {
        lua_getfield(L, abs_idx, f);
        float v = lua_isnumber(L, -1) ? static_cast<float>(lua_tonumber(L, -1)) : def;
        lua_pop(L, 1);
        return v;
    };
    auto get_s = [&](const char* f, std::string def = {}) {
        lua_getfield(L, abs_idx, f);
        std::string v = lua_isstring(L, -1) ? std::string(lua_tostring(L, -1)) : std::move(def);
        lua_pop(L, 1);
        return v;
    };
    auto get_b = [&](const char* f, bool def = false) {
        lua_getfield(L, abs_idx, f);
        bool v = lua_isboolean(L, -1) ? (lua_toboolean(L, -1) != 0) : def;
        lua_pop(L, 1);
        return v;
    };

    const std::string t = get_s("type", "custom");
    ev.timing_group = get_i("timing_group", 0);
    ev.time_ms = get_i("time_ms", 0);
    if (t == "timing") {
        ev.type = AffEventType::Timing;
        ev.bpm = get_f("bpm", 120.0f);
        ev.beats = get_f("beats", 4.0f);
    } else if (t == "tap") {
        ev.type = AffEventType::Tap;
        ev.lane = get_f("lane", 1.0f);
    } else if (t == "hold") {
        ev.type = AffEventType::Hold;
        ev.end_time_ms = get_i("end_time_ms", ev.time_ms);
        ev.lane = get_f("lane", 1.0f);
    } else if (t == "arc") {
        ev.type = AffEventType::Arc;
        ev.end_time_ms = get_i("end_time_ms", ev.time_ms);
        ev.x1 = get_f("x1"); ev.x2 = get_f("x2");
        ev.y1 = get_f("y1"); ev.y2 = get_f("y2");
        ev.easing = get_s("easing", "s");
        ev.color = get_i("color", 0);
        ev.fx = get_s("fx", "none");
        ev.is_skyline = get_b("is_skyline", false);
        lua_getfield(L, abs_idx, "arctaps");
        if (lua_istable(L, -1)) {
            const lua_Integer an = luaL_len(L, -1);
            for (lua_Integer j = 1; j <= an; ++j) {
                lua_geti(L, -1, j);
                if (lua_isnumber(L, -1)) ev.arctaps.push_back(static_cast<int32_t>(lua_tointeger(L, -1)));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    } else if (t == "camera") {
        ev.type = AffEventType::Camera;
        ev.cam_tx = get_f("tx"); ev.cam_ty = get_f("ty"); ev.cam_tz = get_f("tz");
        ev.cam_rx = get_f("rx"); ev.cam_ry = get_f("ry"); ev.cam_rz = get_f("rz");
        ev.cam_easing = get_s("easing", "l");
        ev.duration_ms = get_i("duration_ms", 0);
    } else if (t == "scenecontrol") {
        ev.type = AffEventType::SceneControl;
        ev.sc_type = get_s("sc_type");
        read_string_list(L, abs_idx, "params", ev.sc_params);
    } else {
        ev.type = AffEventType::Custom;
        ev.custom_keyword = get_s("keyword");
        ev.raw_line = get_s("raw");
        read_string_list(L, abs_idx, "args", ev.custom_args);
    }
    return ev;
}

} // namespace lua_bind

int lua_aff_parse(lua_State* L) {
    size_t len = 0;
    const char* src = luaL_checklstring(L, 1, &len);
    std::vector<std::string> warnings;
    lua_bind::push_aff_document(L, AffDocument::parse(std::string_view(src, len), &warnings), false);
    return 1;
}

int lua_aff_serialize(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    AffDocument doc;

    lua_getfield(L, 1, "audio_offset");
    if (lua_isnumber(L, -1)) doc.audio_offset = static_cast<int32_t>(lua_tointeger(L, -1));
    lua_pop(L, 1);

    lua_getfield(L, 1, "density_factor");
    if (lua_isnumber(L, -1)) {
        doc.timing_point_density_factor = static_cast<float>(lua_tonumber(L, -1));
        doc.has_density_factor = true;
    }
    lua_pop(L, 1);

    lua_getfield(L, 1, "timing_groups");
    if (lua_istable(L, -1)) {
        const lua_Integer n = luaL_len(L, -1);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, -1, i);
            if (lua_istable(L, -1)) {
                AffTimingGroup tg;
                lua_getfield(L, -1, "id");
                if (lua_isnumber(L, -1)) tg.id = static_cast<int32_t>(lua_tointeger(L, -1));
                lua_pop(L, 1);
                lua_getfield(L, -1, "attributes");
                if (const char* s = lua_tostring(L, -1)) tg.attributes = s;
                lua_pop(L, 1);
                doc.timing_groups.push_back(std::move(tg));
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    if (doc.timing_groups.empty()) doc.timing_groups.push_back(AffTimingGroup{0, ""});

    lua_getfield(L, 1, "events");
    if (lua_istable(L, -1)) {
        const lua_Integer n = luaL_len(L, -1);
        for (lua_Integer i = 1; i <= n; ++i) {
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

namespace lua_bind {

void register_charts(ILuaBindingRegistrar& reg)  { idl_register_charts(reg); }
void register_aff(ILuaBindingRegistrar& reg)     { idl_register_aff(reg); }
void register_unlocks(ILuaBindingRegistrar& reg) { idl_register_unlocks(reg); }

} // namespace lua_bind

} // namespace ark::runtime
