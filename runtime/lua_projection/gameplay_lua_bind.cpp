#include "lua_catalog_values/catalog_values.hpp"
#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "ark/core/activation.hpp"
#include "chart_service/catalog_port.hpp"
#include "gameplay_service/live_chart_port.hpp"
#include "gameplay_service/gameplay_capabilities.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/telemetry_port.hpp"
#include "gameplay_service/timing_port.hpp"
#include "note_pipeline/note_pipeline_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "generated/gameplay_lua_deps.generated.hpp"

namespace ark::runtime {

using lua_bind::get_host;
using lua_bind::caller_mod_id;
using lua_bind::check_handle;
using lua_bind::float_field;

static void push_active_note(lua_State* L, const LiveNoteSnapshot& n);
static void push_track_quad(lua_State* L, const std::array<ArkVec3, 4>& quad);

static uint64_t register_mesh_3d_checked(IGameplayPort& game,
                                         ArkNodeHandle track,
                                         const std::string& mod_id,
                                         const char* id) {
    if (!id || !*id) return 0;
    return game.register_track_mesh_3d(track, mod_id, id);
}

template <typename Setter, typename Value>
static bool change_owned_timing(IGameplayTimingPort& timing, Setter setter,
                                const std::string& owner, Value value) {
    const auto& caller = core::current_owner();
    return caller && caller->mod_id == owner && (timing.*setter)(value);
}

static bool gameplay_capability(const LuaScriptHost* host, std::string_view name) noexcept {
    return gameplay_capability_ready(gameplay_ports(host).capability_snapshot, name);
}

static bool timeline_permitted(const LuaScriptHost* host, std::string_view caller) {
    return host && host->has_capability(caller, ARK_CAP_TIMELINE_CONTROL);
}

static GameplayEligibilitySnapshot gameplay_eligibility_for(const IGameplayPort& game,
                                                            const LuaScriptHost* host,
                                                            std::string_view caller) {
    return game.get_eligibility(timeline_permitted(host, caller));
}

static int32_t current_chart_time(const LuaScriptHost* host) {
    const auto* timing = gameplay_ports(host).gameplay_timing;
    const auto* game = gameplay_ports(host).gameplay;
    return timing && timing->clock_hooked() ? timing->chart_time_ms()
                                            : (game ? game->current_time_ms() : 0);
}

static const char* telemetry_source_name(const GameplayTelemetry& stats) {
    if (!stats.available) return "unavailable";
    return stats.source == JudgementSource::Delegate ? "delegate" : "scene";
}

static void push_float_value(lua_State* L, float v) {
    lua_pushnumber(L, static_cast<lua_Number>(v));
}

static const char* playback_plan_state_name(PlaybackPlanState s) noexcept {
    switch (s) {
        case PlaybackPlanState::Rejected: return "rejected";
        case PlaybackPlanState::Accepted: return "accepted";
        case PlaybackPlanState::Applying: return "applying";
        case PlaybackPlanState::Active: return "active";
        case PlaybackPlanState::Degraded: return "degraded";
        case PlaybackPlanState::Failed: return "failed";
        case PlaybackPlanState::Cancelled: return "cancelled";
        case PlaybackPlanState::TimedOut: return "timed_out";
        case PlaybackPlanState::Unconfirmed: return "unconfirmed";
        case PlaybackPlanState::HeldFailure: return "held_failure";
        default: return "none";
    }
}

#include "generated/idl_gameplay_lua_bind.generated.hpp"

static void push_active_note(lua_State* L, const LiveNoteSnapshot& n) {
    encode_active_note(L, n);
    if (!n.components.owner_mod_id.empty()) {
        lua_pushstring(L, n.components.owner_mod_id.c_str()); lua_setfield(L, -2, "owner_mod_id");
        lua_pushstring(L, n.components.custom_type.c_str());  lua_setfield(L, -2, "custom_type");
    }
}

static void push_track_quad(lua_State* L, const std::array<ArkVec3, 4>& quad) {
    lua_createtable(L, 4, 0);
    for (size_t i = 0; i < quad.size(); ++i) {
        encode_track_point(L, quad[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}

namespace {

struct LuaChartEditOpts {
    std::optional<int32_t> preserve_time_ms;
    uint64_t expected_revision = 0;
    void* expected_root = nullptr;
    const char* error = nullptr;
};

LuaChartEditOpts parse_chart_edit_opts(lua_State* L, int idx, IUiBridgePort* ui) {
    LuaChartEditOpts out;
    if (!lua_istable(L, idx)) return out;
    const int abs_idx = lua_absindex(L, idx);
    out.preserve_time_ms = lua_bind::integer_field<int32_t>(L, abs_idx, "preserve_time_ms");
    lua_getfield(L, abs_idx, "expected_revision");
    if (!lua_isnil(L, -1)) {
        int valid = 0;
        const lua_Integer r = lua_tointegerx(L, -1, &valid);
        if (!valid || r < 0) out.error = "expected_revision must be a non-negative integer";
        else out.expected_revision = static_cast<uint64_t>(r);
    }
    lua_pop(L, 1);
    lua_getfield(L, abs_idx, "root");
    if (!lua_isnil(L, -1)) {
        const ArkNodeHandle h = check_handle(L, -1);
        out.expected_root = ui ? ui->owner_scene_of(h) : nullptr;
        if (!out.expected_root) out.error = "Stale GameScene root handle";
    }
    lua_pop(L, 1);
    return out;
}

int push_chart_edit_result(lua_State* L, const ChartEditResult& res) {
    lua_pushboolean(L, res.ok ? 1 : 0);
    if (res.ok) lua_pushinteger(L, static_cast<lua_Integer>(res.revision));
    else lua_pushlstring(L, res.error.data(), res.error.size());
    return 2;
}

template <typename ServiceT>
bool prepare_chart_edit(lua_State* L, int opts_idx, ServiceT*& out_game,
                        LuaChartEditOpts& out_opts, int& out_err_ret) {
    auto* host = get_host(L);
    if constexpr (std::is_same_v<ServiceT, ILiveChartPort>) {
        out_game = gameplay_ports(host).live_chart;
    } else {
        out_game = gameplay_ports(host).gameplay;
    }
    if (!out_game) {
        out_err_ret = push_chart_edit_result(L, {false, 0, "GameplayContext unavailable"});
        return false;
    }
    out_opts = parse_chart_edit_opts(L, opts_idx, gameplay_ports(host).ui_bridge);
    if (out_opts.error) {
        out_err_ret = push_chart_edit_result(L, {false, out_game->chart_revision(), out_opts.error});
        return false;
    }
    return true;
}

bool matches_optional_scene(lua_State* L, int idx, const auto* game) {
    return game && (lua_isnoneornil(L, idx) || check_handle(L, idx) == game->scene_handle());
}

uint8_t mesh_channel(lua_State* L, int vertex, const char* key) {
    lua_pushstring(L, key);
    lua_rawget(L, vertex);
    const bool missing = lua_isnil(L, -1);
    const auto value = static_cast<uint8_t>(std::clamp<lua_Integer>(lua_tointeger(L, -1), 0, 255));
    lua_pop(L, 1);
    return missing ? uint8_t{255} : value;
}

float mesh_coord(lua_State* L, int vertex, const char* key) {
    lua_pushstring(L, key);
    lua_rawget(L, vertex);
    int valid = 0;
    const float value = static_cast<float>(lua_tonumberx(L, -1, &valid));
    lua_pop(L, 1);
    return valid ? value : std::numeric_limits<float>::quiet_NaN();
}

template <typename Vertex, typename MakeFn>
bool read_mesh_vertices(lua_State* L, size_t max_vertices, std::vector<Vertex>& out, MakeFn&& make_vertex) {
    const size_t count = lua_rawlen(L, 2);
    if (count > max_vertices || count % 3 != 0) return false;
    out.reserve(count);
    for (size_t i = 1; i <= count; ++i) {
        lua_rawgeti(L, 2, static_cast<lua_Integer>(i));
        const int vertex = lua_gettop(L);
        if (!lua_istable(L, vertex)) {
            lua_pop(L, 1);
            return false;
        }
        out.push_back(make_vertex(vertex));
        lua_pop(L, 1);
    }
    return true;
}

void push_note_judged_event_table(lua_State* L, int judge_type, int early_late, const NoteJudgedEvent* detail) {
    const NoteJudgedEvent fallback{};
    encode_note_judged_detail(L, detail ? *detail : fallback);
    lua_pushinteger(L, judge_type); lua_setfield(L, -2, "judge_type");
    lua_pushinteger(L, early_late); lua_setfield(L, -2, "early_late");
}

} // namespace

int lua_game_get_scene(lua_State* L) {
    auto* host = get_host(L);
    auto* game = gameplay_ports(host).gameplay;
    const auto root = game ? game->scene_handle() : kInvalidNodeHandle;
    if (root == kInvalidNodeHandle || (!lua_isnoneornil(L, 1) && check_handle(L, 1) != root)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 7);
    lua_pushinteger(L, static_cast<lua_Integer>(root));                            lua_setfield(L, -2, "root");
    lua_pushinteger(L, static_cast<lua_Integer>(game->ui_layer_handle()));         lua_setfield(L, -2, "hud");
    lua_pushinteger(L, static_cast<lua_Integer>(game->track_layer_handle()));      lua_setfield(L, -2, "track");
    lua_pushinteger(L, static_cast<lua_Integer>(game->background_layer_handle())); lua_setfield(L, -2, "background");
    lua_pushinteger(L, static_cast<lua_Integer>(game->hp_bar_handle()));           lua_setfield(L, -2, "hp_bar");
    encode_live_game_state(L, game->read_state());                                   lua_setfield(L, -2, "state");

    lua_createtable(L, 0, 4);
    const auto identity = game->chart_identity();
    lua_pushinteger(L, identity.difficulty);   lua_setfield(L, -2, "difficulty");
    lua_pushboolean(L, game->chart_is_mirrored()); lua_setfield(L, -2, "mirror");
    if (!identity.song_id.empty()) {
        lua_bind::set_string_field(L, "song_id", identity.song_id);
        if (auto* cat = gameplay_ports(host).catalog) {
            if (const auto song = cat->get_song(identity.song_id); song && song->bpm_base > 0.0) {
                lua_pushnumber(L, song->bpm_base);
                lua_setfield(L, -2, "bpm_base");
            }
        }
    }
    lua_setfield(L, -2, "chart");
    return 1;
}

int lua_game_get_not_saved_state(lua_State* L) {
    auto* host = get_host(L);
    auto* iso = gameplay_ports(host).sandbox_isolation;
    if (!iso) {
        lua_newtable(L);
        lua_pushboolean(L, 0); lua_setfield(L, -2, "not_saved");
        return 1;
    }
    const auto st = iso->runtime_status();
    const std::string sid = iso->active_song_id();
    encode_isolation_status(L, st);
    const auto requested = lua_isinteger(L, 1) ? static_cast<uint64_t>(lua_tointeger(L, 1)) : 0;
    if (const auto r = iso->result_receipt(requested)) {
        encode_result_receipt(L, *r);
        lua_setfield(L, -2, "receipt");
    }
    lua_pushboolean(L, iso->should_force_result_not_saved(sid) ? 1 : 0); lua_setfield(L, -2, "not_saved");
    lua_pushboolean(L, iso->is_session_modified() ? 1 : 0);              lua_setfield(L, -2, "session_modified");
    lua_pushstring(L, sid.c_str());                                      lua_setfield(L, -2, "active_song_id");
    lua_pushboolean(L, iso->should_block_online_submit(sid, 0) ? 1 : 0); lua_setfield(L, -2, "online_submit_blocked");
    lua_pushboolean(L, (st.cloud_scores_hooked && st.cloud_clears_hooked) ? 1 : 0);
    lua_setfield(L, -2, "cloud_filter_active");
    lua_newtable(L);
    int idx = 1;
    for (const auto& r : iso->modification_reasons()) {
        lua_pushlstring(L, r.data(), r.size());
        lua_rawseti(L, -2, idx++);
    }
    lua_setfield(L, -2, "reasons");
    return 1;
}

int lua_game_set_side(lua_State* L) {
    auto* host = get_host(L);
    const auto side = luaL_checkinteger(L, 1);
    const char* track_tex = luaL_optstring(L, 2, "");
    const char* bg_tex = luaL_optstring(L, 3, "");
    auto* game = gameplay_ports(host).gameplay;
    const bool ok = side >= 0 && side <= 2 && matches_optional_scene(L, 4, game) &&
                    game->set_side(static_cast<int32_t>(side), track_tex, bg_tex);
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_game_get_chart_doc(lua_State* L) {
    auto* host = get_host(L);
    auto* game = gameplay_ports(host).live_chart;
    if (matches_optional_scene(L, 1, game)) {
        if (auto chart = game->live_chart_snapshot()) {
            lua_bind::push_aff_document(L, chart->document);
            lua_pushinteger(L, static_cast<lua_Integer>(chart->revision));
            lua_setfield(L, -2, "revision");
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

int lua_game_apply_chart_aff(lua_State* L) {
    size_t len = 0;
    const char* src = luaL_checklstring(L, 1, &len);
    IGameplayPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;
    return push_chart_edit_result(
        L, game->apply_chart_aff(std::string_view(src, len), opts.preserve_time_ms,
                                 opts.expected_revision, opts.expected_root));
}

int lua_game_edit_chart(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    ILiveChartPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;

    std::vector<ChartMutationOp> ops;
    const lua_Integer n = luaL_len(L, 1);
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_geti(L, 1, i);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            return push_chart_edit_result(L, {false, game->chart_revision(), "Each edit op must be a table"});
        }
        ChartMutationOp op;
        const std::string kind = lua_bind::string_field(L, -1, "op");
        auto read_index1 = [&](const char* err_msg, size_t& out_idx) -> bool {
            lua_getfield(L, -1, "index");
            const lua_Integer idx1 = lua_isnumber(L, -1) ? lua_tointeger(L, -1) : 0;
            lua_pop(L, 1);
            if (idx1 < 1) {
                lua_pop(L, 1);
                err_ret = push_chart_edit_result(L, {false, game->chart_revision(), err_msg});
                return false;
            }
            out_idx = static_cast<size_t>(idx1 - 1);
            return true;
        };
        auto read_event_field = [&](const char* err_msg, AffEvent& out_ev) -> bool {
            lua_getfield(L, -1, "event");
            if (!lua_istable(L, -1)) {
                lua_pop(L, 2);
                err_ret = push_chart_edit_result(L, {false, game->chart_revision(), err_msg});
                return false;
            }
            out_ev = lua_bind::parse_aff_event(L, -1);
            lua_pop(L, 1);
            return true;
        };
        if (kind == "add") {
            op.kind = ChartMutationKind::AddEvent;
            if (!read_event_field("add op requires event table", op.event)) return err_ret;
        } else if (kind == "update") {
            op.kind = ChartMutationKind::UpdateEvent;
            if (!read_index1("update op requires 1-based index >= 1", op.index)) return err_ret;
            if (!read_event_field("update op requires event table", op.event)) return err_ret;
        } else if (kind == "remove") {
            op.kind = ChartMutationKind::RemoveEvent;
            if (!read_index1("remove op requires 1-based index >= 1", op.index)) return err_ret;
        } else if (kind == "set_header") {
            op.kind = ChartMutationKind::SetHeader;
            op.header_key = lua_bind::string_field(L, -1, "key");
            op.header_value = lua_bind::string_field(L, -1, "value");
        } else if (kind == "replace_all") {
            op.kind = ChartMutationKind::ReplaceAll;
            op.raw_aff = lua_bind::string_field(L, -1, "aff");
        } else {
            lua_pop(L, 1);
            return push_chart_edit_result(L, {false, game->chart_revision(), "Unknown chart edit op: " + kind});
        }
        lua_pop(L, 1);
        ops.push_back(std::move(op));
    }
    return push_chart_edit_result(
        L, game->apply_chart_batch(ops, opts.preserve_time_ms, opts.expected_revision, opts.expected_root));
}

int lua_game_add_note(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    ILiveChartPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;
    ChartMutationOp op{ChartMutationKind::AddEvent, 0, lua_bind::parse_aff_event(L, 1), {}, {}, {}};
    return push_chart_edit_result(
        L, game->apply_chart_batch({&op, 1}, opts.preserve_time_ms,
                                   opts.expected_revision, opts.expected_root));
}

int lua_game_update_note(lua_State* L) {
    const lua_Integer idx1 = luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    ILiveChartPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 3, game, opts, err_ret)) return err_ret;
    if (idx1 < 1) return push_chart_edit_result(L, {false, game->chart_revision(), "Index must be >= 1"});
    ChartMutationOp op{ChartMutationKind::UpdateEvent, static_cast<size_t>(idx1 - 1),
                       lua_bind::parse_aff_event(L, 2), {}, {}, {}};
    return push_chart_edit_result(
        L, game->apply_chart_batch({&op, 1}, opts.preserve_time_ms,
                                   opts.expected_revision, opts.expected_root));
}

int lua_game_remove_note(lua_State* L) {
    const lua_Integer idx1 = luaL_checkinteger(L, 1);
    ILiveChartPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;
    if (idx1 < 1) return push_chart_edit_result(L, {false, game->chart_revision(), "Index must be >= 1"});
    ChartMutationOp op{ChartMutationKind::RemoveEvent, static_cast<size_t>(idx1 - 1), {}, {}, {}, {}};
    return push_chart_edit_result(
        L, game->apply_chart_batch({&op, 1}, opts.preserve_time_ms,
                                   opts.expected_revision, opts.expected_root));
}

int lua_game_set_scroll_speed(lua_State* L) {
    const float speed = static_cast<float>(luaL_checknumber(L, 1));
    IGameplayPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;
    return push_chart_edit_result(L, game->set_scroll_speed(speed, opts.expected_revision, opts.expected_root));
}

int lua_game_set_bpm_base(lua_State* L) {
    std::optional<float> bpm;
    if (!lua_isnoneornil(L, 1)) bpm = static_cast<float>(luaL_checknumber(L, 1));
    IGameplayPort* game = nullptr;
    LuaChartEditOpts opts;
    int err_ret = 0;
    if (!prepare_chart_edit(L, 2, game, opts, err_ret)) return err_ret;
    return push_chart_edit_result(L, game->set_bpm_base_override(bpm, opts.expected_revision, opts.expected_root));
}

int lua_game_register_track_lane(lua_State* L) {
    auto* host = get_host(L);
    const auto track = check_handle(L, 1);
    size_t id_len = 0;
    const char* id = luaL_checklstring(L, 2, &id_len);
    luaL_checktype(L, 3, LUA_TTABLE);
    auto* game = (gameplay_capability(host, "track_lanes")) ? gameplay_ports(host).gameplay : nullptr;
    if (!game) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const auto missing = std::numeric_limits<float>::quiet_NaN();
    lua_getfield(L, 3, "origin");
    if (!lua_istable(L, -1)) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const int origin = lua_gettop(L);
    ArkTrackLaneSpec spec{};
    spec.origin = {float_field(L, origin, "x", missing), float_field(L, origin, "y", missing),
                   float_field(L, origin, "z", missing)};
    lua_pop(L, 1);
    spec.width = float_field(L, 3, "width", missing);
    spec.tilt_deg = float_field(L, 3, "tilt_deg", 0.0f);
    spec.min_z = float_field(L, 3, "min_z", missing);
    spec.max_z = float_field(L, 3, "max_z", missing);
    lua_pushinteger(L, static_cast<lua_Integer>(
                           game->register_track_lane(track, caller_mod_id(L), std::string_view(id, id_len), spec)));
    return 1;
}

int lua_game_set_track_lane_mesh(lua_State* L) {
    auto* host = get_host(L);
    const auto lane = check_handle(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    auto* game = (gameplay_capability(host, "track_lanes")) ? gameplay_ports(host).gameplay : nullptr;
    std::vector<ArkTrackMeshVertex> vertices;
    const bool ok = game &&
                    read_mesh_vertices(L, ARK_TRACK_MESH_MAX_VERTICES, vertices, [L](int v) {
                        return ArkTrackMeshVertex{mesh_coord(L, v, "x"), mesh_coord(L, v, "z"),
                                                  mesh_channel(L, v, "r"), mesh_channel(L, v, "g"),
                                                  mesh_channel(L, v, "b"), mesh_channel(L, v, "a")};
                    }) &&
                    game->set_track_lane_mesh(caller_mod_id(L), lane, vertices);
    lua_pushboolean(L, ok);
    return 1;
}

int lua_game_set_mesh_3d(lua_State* L) {
    auto* host = get_host(L);
    const auto mesh = check_handle(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    auto* game = (gameplay_capability(host, "track_mesh_3d")) ? gameplay_ports(host).gameplay : nullptr;
    std::vector<ArkTrackMesh3DVertex> vertices;
    const bool ok = game &&
                    read_mesh_vertices(L, ARK_TRACK_MESH_3D_MAX_VERTICES, vertices, [L](int v) {
                        return ArkTrackMesh3DVertex{mesh_coord(L, v, "x"), mesh_coord(L, v, "y"), mesh_coord(L, v, "z"),
                                                    mesh_channel(L, v, "r"), mesh_channel(L, v, "g"),
                                                    mesh_channel(L, v, "b"), mesh_channel(L, v, "a")};
                    }) &&
                    game->set_track_mesh_3d(caller_mod_id(L), mesh, vertices);
    lua_pushboolean(L, ok);
    return 1;
}

int lua_game_read_track_touches(lua_State* L) {
    auto* host = get_host(L);
    const lua_Integer after = luaL_optinteger(L, 1, 0);
    luaL_argcheck(L, after >= 0, 1, "sequence must be non-negative");
    std::array<ArkTrackTouch, 64> events{};
    auto* game = (gameplay_capability(host, "track_touches")) ? gameplay_ports(host).gameplay : nullptr;
    const size_t count = game ? game->read_track_touches(static_cast<uint64_t>(after), events.data(), events.size()) : 0;
    lua_createtable(L, static_cast<int>(count), 0);
    for (size_t i = 0; i < count; ++i) {
        encode_track_touch(L, events[i]);
        if (events[i].hit.lane) {
            encode_track_hit(L, events[i].hit);
            lua_setfield(L, -2, "hit");
        }
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

static IGameplayPort* preview_port(lua_State* L, PreviewSeekResult& res) {
    auto* host = get_host(L);
    if (!timeline_permitted(host, caller_mod_id(L))) {
        res.error_code = "denied";
        res.error = "Preview requires timeline_control";
    } else if (auto* game = gameplay_ports(host).gameplay) {
        return game;
    } else {
        res.error_code = "unavailable";
        res.error = "GameplayPort unavailable";
    }
    return nullptr;
}

static int invalid_preview_argument(lua_State* L) {
    PreviewSeekResult result{};
    result.error_code = "invalid_argument";
    result.error = "Expected signed 32-bit milliseconds or an exact nonnegative integer ID";
    encode_preview_seek_result(L, result);
    return 1;
}

int lua_game_preview_seek(lua_State* L) {
    PreviewSeekRequest req{};
    if (lua_istable(L, 1)) {
        lua_getfield(L, 1, "target_ms");
        if (!lua_isnil(L, -1)) {
            int valid = 0;
            const auto target = lua_tointegerx(L, -1, &valid);
            if (!valid || !std::in_range<int32_t>(target)) {
                lua_pop(L, 1);
                return invalid_preview_argument(L);
            }
            req.target_ms = static_cast<int32_t>(target);
        }
        lua_pop(L, 1);
        const auto read_id = [L](const char* name, uint64_t& id) {
            lua_getfield(L, 1, name);
            const bool valid = lua_isnil(L, -1) || (lua_isinteger(L, -1) && lua_tointeger(L, -1) >= 0);
            if (valid) id = static_cast<uint64_t>(lua_tointeger(L, -1));
            lua_pop(L, 1);
            return valid;
        };
        if (!read_id("preview_id", req.preview_id) ||
            !read_id("scene_generation", req.expected_scene_generation) ||
            !read_id("chart_revision", req.expected_chart_revision)) return invalid_preview_argument(L);
        lua_getfield(L, 1, "keep_audio_paused");
        if (!lua_isnil(L, -1)) req.keep_audio_paused = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
        lua_getfield(L, 1, "reset_notes");
        if (!lua_isnil(L, -1)) req.reset_notes = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
    } else {
        const auto target = luaL_checkinteger(L, 1);
        if (!std::in_range<int32_t>(target)) return invalid_preview_argument(L);
        req.target_ms = static_cast<int32_t>(target);
        if (!lua_isnoneornil(L, 2)) {
            if (!lua_isinteger(L, 2) || lua_tointeger(L, 2) < 0) return invalid_preview_argument(L);
            req.preview_id = static_cast<uint64_t>(lua_tointeger(L, 2));
        }
    }
    PreviewSeekResult res{};
    if (auto* game = preview_port(L, res)) res = game->execute_preview_transaction(req);
    encode_preview_seek_result(L, res);
    return 1;
}

int lua_game_cancel_preview(lua_State* L) {
    std::optional<int32_t> restore_ms;
    if (!lua_isnoneornil(L, 1)) {
        const auto target = luaL_checkinteger(L, 1);
        if (!std::in_range<int32_t>(target)) return invalid_preview_argument(L);
        restore_ms = static_cast<int32_t>(target);
    }
    PreviewSeekResult res{};
    if (auto* game = preview_port(L, res)) res = game->cancel_preview(restore_ms);
    encode_preview_seek_result(L, res);
    return 1;
}

static int push_rejected_plan_receipt(lua_State* L, int32_t code, std::string_view err_code) {
    PlaybackPlanReceipt r{};
    r.state = PlaybackPlanState::Rejected;
    r.status_code = code;
    r.ok = false;
    r.terminal = true;
    r.error_code = std::string(err_code);
    encode_playback_plan_receipt(L, r);
    return 1;
}

int lua_game_apply_playback(lua_State* L) {
    auto* host = get_host(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    auto* timing = gameplay_ports(host).gameplay_timing;
    if (!timing) {
        return push_rejected_plan_receipt(L, -4, "unavailable");
    }

    PlaybackPlanSpec spec{};
    const auto read_u64 = [L](int tbl, const char* key, uint64_t& dst) -> bool {
        lua_getfield(L, tbl, key);
        if (lua_isnil(L, -1)) { lua_pop(L, 1); return true; }
        int ok = 0;
        const lua_Integer v = lua_tointegerx(L, -1, &ok);
        lua_pop(L, 1);
        if (!ok || v < 0) return false;
        dst = static_cast<uint64_t>(v);
        return true;
    };
    const auto read_i32 = [L](int tbl, const char* key, int32_t& dst, bool& present) -> bool {
        present = false;
        lua_getfield(L, tbl, key);
        if (lua_isnil(L, -1)) { lua_pop(L, 1); return true; }
        int ok = 0;
        const lua_Integer v = lua_tointegerx(L, -1, &ok);
        lua_pop(L, 1);
        if (!ok || !std::in_range<int32_t>(v)) return false;
        dst = static_cast<int32_t>(v);
        present = true;
        return true;
    };

    lua_getfield(L, 1, "action");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TSTRING) { lua_pop(L, 1); return push_rejected_plan_receipt(L, -1, "invalid_action"); }
        const std::string_view act = lua_tostring(L, -1);
        if (act == "apply") spec.action = PlaybackAction::ApplyOnly;
        else if (act == "seek") spec.action = PlaybackAction::Seek;
        else if (act == "prepare_segment") spec.action = PlaybackAction::PrepareSegment;
        else if (act == "restart") spec.action = PlaybackAction::Restart;
        else { lua_pop(L, 1); return push_rejected_plan_receipt(L, -1, "invalid_action"); }
    }
    lua_pop(L, 1);

    lua_getfield(L, 1, "rate");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) == LUA_TSTRING && std::string_view(lua_tostring(L, -1)) == "clear") {
            spec.rate_op = PlaybackFieldOp::Clear;
        } else if (lua_type(L, -1) == LUA_TNUMBER) {
            spec.rate_op = PlaybackFieldOp::Set;
            spec.rate_value = static_cast<float>(lua_tonumber(L, -1));
        } else {
            lua_pop(L, 1);
            return push_rejected_plan_receipt(L, -1, "invalid_rate");
        }
    }
    lua_pop(L, 1);

    auto read_bool_or_clear = [L](const char* key, PlaybackFieldOp& op, bool& val) -> bool {
        lua_getfield(L, 1, key);
        if (lua_isnil(L, -1)) { lua_pop(L, 1); return true; }
        if (lua_type(L, -1) == LUA_TSTRING && std::string_view(lua_tostring(L, -1)) == "clear") {
            op = PlaybackFieldOp::Clear;
            lua_pop(L, 1);
            return true;
        }
        if (lua_type(L, -1) == LUA_TBOOLEAN) {
            op = PlaybackFieldOp::Set;
            val = (lua_toboolean(L, -1) != 0);
            lua_pop(L, 1);
            return true;
        }
        lua_pop(L, 1);
        return false;
    };
    if (!read_bool_or_clear("preserve_scroll", spec.preserve_scroll_op, spec.preserve_scroll_value) ||
        !read_bool_or_clear("pitch_preserve", spec.pitch_preserve_op, spec.pitch_preserve_value)) {
        return push_rejected_plan_receipt(L, -1, "invalid_boolean_field");
    }

    lua_getfield(L, 1, "range");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) == LUA_TSTRING && std::string_view(lua_tostring(L, -1)) == "clear") {
            spec.range_op = PlaybackFieldOp::Clear;
        } else if (lua_istable(L, -1)) {
            const int rtbl = lua_gettop(L);
            spec.range_op = PlaybackFieldOp::Set;
            bool has_a = false, has_b = false;
            int32_t a = INT32_MIN, b = INT32_MAX;
            if (!read_i32(rtbl, "a_ms", a, has_a) || !read_i32(rtbl, "b_ms", b, has_b)) {
                lua_pop(L, 1);
                return push_rejected_plan_receipt(L, -1, "invalid_range");
            }
            spec.range_a_ms = has_a ? a : INT32_MIN;
            spec.range_b_ms = has_b ? b : INT32_MAX;
        } else {
            lua_pop(L, 1);
            return push_rejected_plan_receipt(L, -1, "invalid_range");
        }
    }
    lua_pop(L, 1);

    bool present = false;
    int32_t tmp_i32 = 0;
    if (!read_i32(1, "target_ms", tmp_i32, present)) return push_rejected_plan_receipt(L, -1, "invalid_target_ms");
    if (present) spec.target_ms = tmp_i32;
    if (!read_i32(1, "preroll_real_ms", tmp_i32, present)) return push_rejected_plan_receipt(L, -1, "invalid_preroll");
    if (present) spec.preroll_real_ms = tmp_i32;
    if (!read_i32(1, "timeout_ms", tmp_i32, present) || (present && tmp_i32 < 0)) {
        return push_rejected_plan_receipt(L, -1, "invalid_timeout");
    }
    if (present) spec.timeout_ms = static_cast<uint32_t>(tmp_i32);

    if (!read_u64(1, "expected_scene_generation", spec.expected_scene_generation) ||
        !read_u64(1, "expected_run_id", spec.expected_run_id) ||
        !read_u64(1, "expected_chart_revision", spec.expected_chart_revision) ||
        !read_u64(1, "expected_source_generation", spec.expected_source_generation)) {
        return push_rejected_plan_receipt(L, -1, "invalid_generation");
    }

    auto read_opt_bool = [L](const char* key, bool& dst) {
        lua_getfield(L, 1, key);
        if (!lua_isnil(L, -1)) dst = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
    };
    read_opt_bool("allow_degrade", spec.allow_degrade);
    read_opt_bool("pause_after", spec.pause_after);
    read_opt_bool("keep_combo", spec.keep_combo);
    read_opt_bool("suppress_until_start", spec.suppress_until_start);
    read_opt_bool("freeze_enwiden", spec.freeze_enwiden);
    read_opt_bool("with_audio", spec.with_audio);

    const auto receipt = timing->apply_playback_plan(spec);
    encode_playback_plan_receipt(L, receipt);
    return 1;
}

int lua_game_get_playback_status(lua_State* L) {
    auto* host = get_host(L);
    auto* timing = gameplay_ports(host).gameplay_timing;
    if (!timing) {
        lua_pushnil(L);
        return 1;
    }
    uint64_t plan_id = 0;
    if (!lua_isnoneornil(L, 1)) {
        int ok = 0;
        const lua_Integer v = lua_tointegerx(L, 1, &ok);
        if (!ok || v < 0) {
            lua_pushnil(L);
            return 1;
        }
        plan_id = static_cast<uint64_t>(v);
    }
    if (const auto rec = timing->playback_plan_status(plan_id)) {
        encode_playback_plan_receipt(L, *rec);
    } else {
        lua_pushnil(L);
    }
    return 1;
}

int lua_game_cancel_playback(lua_State* L) {
    auto* host = get_host(L);
    auto* timing = gameplay_ports(host).gameplay_timing;
    if (!timing) {
        return push_rejected_plan_receipt(L, -4, "unavailable");
    }
    uint64_t plan_id = 0;
    if (!lua_isnoneornil(L, 1)) {
        int ok = 0;
        const lua_Integer v = lua_tointegerx(L, 1, &ok);
        if (!ok || v < 0) return push_rejected_plan_receipt(L, -1, "invalid_plan_id");
        plan_id = static_cast<uint64_t>(v);
    }
    encode_playback_plan_receipt(L, timing->cancel_playback_plan(plan_id));
    return 1;
}

int lua_game_recover_playback(lua_State* L) {
    auto* host = get_host(L);
    auto* timing = gameplay_ports(host).gameplay_timing;
    if (!timing) {
        return push_rejected_plan_receipt(L, -4, "unavailable");
    }
    const bool force_clear = !lua_isnoneornil(L, 1) && lua_toboolean(L, 1) != 0;
    encode_playback_plan_receipt(L, timing->recover_playback(force_clear));
    return 1;
}

int lua_game_request_restart(lua_State* L) {
    auto* host = get_host(L);
    auto* timing = gameplay_ports(host).gameplay_timing;
    if (!timing) {
        return push_rejected_plan_receipt(L, -4, "unavailable");
    }
    int ok = 0;
    const lua_Integer start = lua_tointegerx(L, 1, &ok);
    if (!ok || !std::in_range<int32_t>(start)) {
        return push_rejected_plan_receipt(L, -1, "invalid_start_ms");
    }
    uint64_t expected_gen = 0;
    uint32_t timeout_ms = 5000;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "expected_scene_generation");
        if (!lua_isnil(L, -1)) {
            int gok = 0;
            const lua_Integer gv = lua_tointegerx(L, -1, &gok);
            lua_pop(L, 1);
            if (!gok || gv < 0) return push_rejected_plan_receipt(L, -1, "invalid_generation");
            expected_gen = static_cast<uint64_t>(gv);
        } else {
            lua_pop(L, 1);
        }
        lua_getfield(L, 2, "timeout_ms");
        if (!lua_isnil(L, -1)) {
            int tok = 0;
            const lua_Integer tv = lua_tointegerx(L, -1, &tok);
            lua_pop(L, 1);
            if (!tok || tv < 0 || tv > 60000) return push_rejected_plan_receipt(L, -1, "invalid_timeout");
            timeout_ms = static_cast<uint32_t>(tv);
        } else {
            lua_pop(L, 1);
        }
    }
    encode_playback_plan_receipt(L, timing->request_restart(static_cast<int32_t>(start), expected_gen, timeout_ms));
    return 1;
}

static const char* geometry_status_str(int32_t st) noexcept {
    switch (st) {
        case ARK_GEOMETRY_OK: return "ok";
        case ARK_GEOMETRY_INVALID_ARGUMENT: return "invalid_argument";
        case ARK_GEOMETRY_UNAVAILABLE: return "unavailable";
        case ARK_GEOMETRY_STALE_GENERATION: return "stale_generation";
        case ARK_GEOMETRY_NOT_INVERTIBLE: return "not_invertible";
        case ARK_GEOMETRY_UNAUTHORIZED: return "unauthorized";
        case ARK_GEOMETRY_BUDGET_EXCEEDED: return "budget_exceeded";
        default: return "error";
    }
}

static void encode_frame_geometry_snapshot(lua_State* L, const FrameGeometrySnapshot& snap) {
    lua_createtable(L, 0, 36);
    auto set_u64 = [&](const char* k, uint64_t v) {
        lua_pushinteger(L, static_cast<lua_Integer>(v));
        lua_setfield(L, -2, k);
    };
    auto set_num = [&](const char* k, float v) {
        lua_pushnumber(L, static_cast<lua_Number>(v));
        lua_setfield(L, -2, k);
    };
    auto set_bool = [&](const char* k, bool v) {
        lua_pushboolean(L, v ? 1 : 0);
        lua_setfield(L, -2, k);
    };
    set_u64("frame_id", snap.frame_id);
    set_u64("run_id", snap.run_id);
    set_u64("scene_generation", snap.scene_generation);
    set_u64("viewport_generation", snap.viewport_generation);
    set_u64("geometry_revision", snap.geometry_revision);
    set_u64("timing_group_transform_version", snap.timing_group_transform_version);
    set_num("surface_width", snap.surface_width);
    set_num("surface_height", snap.surface_height);
    set_num("viewport_x", snap.viewport_x);
    set_num("viewport_y", snap.viewport_y);
    set_num("viewport_width", snap.viewport_width);
    set_num("viewport_height", snap.viewport_height);
    set_num("design_width", snap.design_width);
    set_num("design_height", snap.design_height);
    set_num("visible_origin_x", snap.visible_origin_x);
    set_num("visible_origin_y", snap.visible_origin_y);
    set_num("visible_width", snap.visible_width);
    set_num("visible_height", snap.visible_height);
    set_num("pixel_ratio", snap.pixel_ratio);
    set_num("scale_x", snap.glview_scale_x);
    set_num("scale_y", snap.glview_scale_y);

    lua_createtable(L, 0, 4);
    lua_pushnumber(L, snap.safe_top);    lua_setfield(L, -2, "top");
    lua_pushnumber(L, snap.safe_bottom); lua_setfield(L, -2, "bottom");
    lua_pushnumber(L, snap.safe_left);   lua_setfield(L, -2, "left");
    lua_pushnumber(L, snap.safe_right);  lua_setfield(L, -2, "right");
    lua_setfield(L, -2, "safe_area");

    set_bool("mirrored", snap.mirrored);
    set_bool("custom_mirror", snap.custom_mirror);
    set_bool("flipped_sky_plane", snap.flipped_sky_plane);
    set_bool("camera_valid", snap.camera_valid);
    set_bool("inv_vp_valid", snap.inv_vp_valid);
    set_num("cam_z", snap.cam_z);
    set_num("z_reference", snap.z_reference);
    set_num("cam_scale", snap.cam_scale);
    set_u64("track_camera_mask", snap.track_camera_mask);
    lua_pushliteral(L, "column_major_opengl_ndc_neg1_pos1");
    lua_setfield(L, -2, "matrix_convention");
    lua_pushliteral(L, "bottom_left");
    lua_setfield(L, -2, "design_coord_origin");
    lua_pushliteral(L, "top_left");
    lua_setfield(L, -2, "surface_coord_origin");

    lua_createtable(L, 16, 0);
    for (int i = 0; i < 16; ++i) {
        lua_pushnumber(L, static_cast<lua_Number>(snap.view_proj[static_cast<size_t>(i)]));
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "view_proj");

    lua_createtable(L, 16, 0);
    for (int i = 0; i < 16; ++i) {
        lua_pushnumber(L, static_cast<lua_Number>(snap.inv_view_proj[static_cast<size_t>(i)]));
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "inv_view_proj");
}

int lua_game_frame_geometry(lua_State* L) {
    auto* host = get_host(L);
    const auto ports = gameplay_ports(host);
    FrameGeometrySnapshot snap{};
    if (ports.gameplay) {
        snap = ports.gameplay->frame_geometry_snapshot();
    } else if (ports.ui_bridge) {
        snap = ports.ui_bridge->frame_geometry_snapshot();
    }
    encode_frame_geometry_snapshot(L, snap);
    return 1;
}

int lua_game_project_points(lua_State* L) {
    auto* host = get_host(L);
    auto* gp = gameplay_ports(host).gameplay;
    if (!gp) {
        lua_pushnil(L);
        lua_pushliteral(L, "unavailable");
        return 2;
    }
    if (!lua_istable(L, 1)) {
        lua_pushnil(L);
        lua_pushliteral(L, "invalid_argument");
        return 2;
    }
    uint64_t expected_gen = 0;
    if (!lua_isnoneornil(L, 2)) {
        int ok = 0;
        const lua_Integer v = lua_tointegerx(L, 2, &ok);
        if (!ok || v < 0) {
            lua_pushnil(L);
            lua_pushliteral(L, "invalid_argument");
            return 2;
        }
        expected_gen = static_cast<uint64_t>(v);
    }
    const lua_Integer len = static_cast<lua_Integer>(lua_rawlen(L, 1));
    if (len < 0 || static_cast<size_t>(len) > ARK_GEOMETRY_BATCH_MAX_POINTS) {
        lua_pushnil(L);
        lua_pushliteral(L, "invalid_argument");
        return 2;
    }
    std::vector<ArkVec3> pts;
    pts.reserve(static_cast<size_t>(len));
    for (lua_Integer i = 1; i <= len; ++i) {
        lua_rawgeti(L, 1, i);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            lua_pushnil(L);
            lua_pushliteral(L, "invalid_argument");
            return 2;
        }
        const int idx = lua_gettop(L);
        auto read_axis = [&](const char* key, lua_Integer arr_idx, float& dst) -> bool {
            lua_getfield(L, idx, key);
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                lua_rawgeti(L, idx, arr_idx);
            }
            int num_ok = 0;
            const lua_Number n = lua_tonumberx(L, -1, &num_ok);
            lua_pop(L, 1);
            if (!num_ok) return false;
            dst = static_cast<float>(n);
            return true;
        };
        ArkVec3 v{};
        if (!read_axis("x", 1, v.x) || !read_axis("y", 2, v.y) || !read_axis("z", 3, v.z)) {
            lua_pop(L, 1);
            lua_pushnil(L);
            lua_pushliteral(L, "invalid_argument");
            return 2;
        }
        lua_pop(L, 1);
        pts.push_back(v);
    }
    std::vector<ArkProjectedPoint> out(pts.size());
    size_t written = 0;
    const int32_t st = gp->project_points_batch(expected_gen, pts, out, written);
    if (st != ARK_GEOMETRY_OK) {
        lua_pushnil(L);
        lua_pushstring(L, geometry_status_str(st));
        return 2;
    }
    lua_createtable(L, static_cast<int>(written), 0);
    for (size_t i = 0; i < written; ++i) {
        lua_createtable(L, 0, 5);
        lua_pushnumber(L, out[i].x);        lua_setfield(L, -2, "x");
        lua_pushnumber(L, out[i].y);        lua_setfield(L, -2, "y");
        lua_pushnumber(L, out[i].ndc_z);    lua_setfield(L, -2, "ndc_z");
        lua_pushnumber(L, out[i].clip_w);   lua_setfield(L, -2, "clip_w");
        lua_pushboolean(L, out[i].visible); lua_setfield(L, -2, "visible");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int lua_game_unproject_points(lua_State* L) {
    auto* host = get_host(L);
    auto* gp = gameplay_ports(host).gameplay;
    if (!gp) {
        lua_pushnil(L);
        lua_pushliteral(L, "unavailable");
        return 2;
    }
    if (!lua_istable(L, 1)) {
        lua_pushnil(L);
        lua_pushliteral(L, "invalid_argument");
        return 2;
    }
    uint64_t expected_gen = 0;
    if (!lua_isnoneornil(L, 2)) {
        int ok = 0;
        const lua_Integer v = lua_tointegerx(L, 2, &ok);
        if (!ok || v < 0) {
            lua_pushnil(L);
            lua_pushliteral(L, "invalid_argument");
            return 2;
        }
        expected_gen = static_cast<uint64_t>(v);
    }
    const lua_Integer len = static_cast<lua_Integer>(lua_rawlen(L, 1));
    if (len < 0 || static_cast<size_t>(len) > ARK_GEOMETRY_BATCH_MAX_POINTS) {
        lua_pushnil(L);
        lua_pushliteral(L, "invalid_argument");
        return 2;
    }
    std::vector<ArkScreenPoint> pts;
    pts.reserve(static_cast<size_t>(len));
    for (lua_Integer i = 1; i <= len; ++i) {
        lua_rawgeti(L, 1, i);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            lua_pushnil(L);
            lua_pushliteral(L, "invalid_argument");
            return 2;
        }
        const int idx = lua_gettop(L);
        auto read_axis = [&](const char* key, lua_Integer arr_idx, float& dst) -> bool {
            lua_getfield(L, idx, key);
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                lua_rawgeti(L, idx, arr_idx);
            }
            int num_ok = 0;
            const lua_Number n = lua_tonumberx(L, -1, &num_ok);
            lua_pop(L, 1);
            if (!num_ok) return false;
            dst = static_cast<float>(n);
            return true;
        };
        ArkScreenPoint p{};
        if (!read_axis("x", 1, p.x) || !read_axis("y", 2, p.y)) {
            lua_pop(L, 1);
            lua_pushnil(L);
            lua_pushliteral(L, "invalid_argument");
            return 2;
        }
        lua_pop(L, 1);
        pts.push_back(p);
    }
    std::vector<ArkWorldRay> out(pts.size());
    size_t written = 0;
    const int32_t st = gp->unproject_points_batch(expected_gen, pts, out, written);
    if (st != ARK_GEOMETRY_OK) {
        lua_pushnil(L);
        lua_pushstring(L, geometry_status_str(st));
        return 2;
    }
    lua_createtable(L, static_cast<int>(written), 0);
    for (size_t i = 0; i < written; ++i) {
        lua_createtable(L, 0, 2);
        lua_createtable(L, 0, 3);
        lua_pushnumber(L, out[i].origin.x); lua_setfield(L, -2, "x");
        lua_pushnumber(L, out[i].origin.y); lua_setfield(L, -2, "y");
        lua_pushnumber(L, out[i].origin.z); lua_setfield(L, -2, "z");
        lua_setfield(L, -2, "origin");
        lua_createtable(L, 0, 3);
        lua_pushnumber(L, out[i].direction.x); lua_setfield(L, -2, "x");
        lua_pushnumber(L, out[i].direction.y); lua_setfield(L, -2, "y");
        lua_pushnumber(L, out[i].direction.z); lua_setfield(L, -2, "z");
        lua_setfield(L, -2, "direction");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int lua_game_on_viewport_changed(lua_State* L) {
    auto* host = get_host(L);
    auto* gp = gameplay_ports(host).gameplay;
    if (!gp || !lua_isfunction(L, 1)) {
        lua_pushinteger(L, 0);
        return 1;
    }
    auto guard = lua_bind::retain_lua_ref(L, host, 1);
    const std::string mod_id = caller_mod_id(L);
    const uint64_t tok = gp->subscribe_viewport_changed(
        [host, guard = std::move(guard), mod_id](const FrameGeometrySnapshot& snap, uint64_t prev_vp_gen) {
            lua_bind::invoke_lua_callback(
                host, guard, mod_id, "viewport.changed", 2,
                [&snap, prev_vp_gen](lua_State* vm) {
                    encode_frame_geometry_snapshot(vm, snap);
                    lua_pushinteger(vm, static_cast<lua_Integer>(prev_vp_gen));
                });
        });
    lua_pushinteger(L, static_cast<lua_Integer>(tok));
    return 1;
}

int lua_game_off_viewport_changed(lua_State* L) {
    auto* host = get_host(L);
    auto* gp = gameplay_ports(host).gameplay;
    int ok = 0;
    const lua_Integer tok = lua_tointegerx(L, 1, &ok);
    if (!gp || !ok || tok <= 0) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, gp->unsubscribe_viewport_changed(static_cast<uint64_t>(tok)) ? 1 : 0);
    return 1;
}

namespace lua_bind {

void register_game(ILuaBindingRegistrar& reg) {
    bind_gameplay_ports(reg);
    idl_register_game(reg);
    if (auto* host = dynamic_cast<LuaScriptHost*>(&reg)) {
        host->set_event_payload_pusher(idl::LuaEventSlot::FrameTick, [host](lua_State* L, const void* raw) {
            static int kReusableFrameStateKey = 0;
            lua_pushnumber(L, static_cast<lua_Number>(raw ? *static_cast<const float*>(raw) : 0.0f));
            auto* gp = gameplay_ports(host).gameplay;
            const LiveGameplayState st = gp ? gp->read_state() : LiveGameplayState{};
            lua_rawgetp(L, LUA_REGISTRYINDEX, &kReusableFrameStateKey);
            if (!lua_istable(L, -1)) {
                lua_pop(L, 1);
                lua_createtable(L, 0, 11);
                lua_pushvalue(L, -1);
                lua_rawsetp(L, LUA_REGISTRYINDEX, &kReusableFrameStateKey);
            }
            lua_pushboolean(L, st.active ? 1 : 0);      lua_setfield(L, -2, "active");
            lua_pushinteger(L, st.time_ms);             lua_setfield(L, -2, "time_ms");
            lua_pushnumber(L, st.hp);                   lua_setfield(L, -2, "hp");
            lua_pushinteger(L, st.score);               lua_setfield(L, -2, "score");
            lua_pushinteger(L, st.combo);               lua_setfield(L, -2, "combo");
            lua_pushinteger(L, st.max_pure);            lua_setfield(L, -2, "max_pure");
            lua_pushinteger(L, st.pure);                lua_setfield(L, -2, "pure");
            lua_pushinteger(L, st.far);                 lua_setfield(L, -2, "far");
            lua_pushinteger(L, st.lost);                lua_setfield(L, -2, "lost");
            lua_pushboolean(L, st.paused ? 1 : 0);      lua_setfield(L, -2, "paused");
            lua_pushboolean(L, st.finished ? 1 : 0);    lua_setfield(L, -2, "finished");
        });
        host->set_event_payload_pusher(idl::LuaEventSlot::NoteJudged, [](lua_State* L, const void* raw) {
            const auto* p = static_cast<const NoteJudgedLuaPayload*>(raw);
            const int judge_type = p ? p->judge_type : 0;
            const int early_late = p ? p->early_late : 0;
            lua_pushinteger(L, judge_type);
            lua_pushinteger(L, early_late);
            const GameplayTelemetry empty_stats{};
            encode_telemetry(L, (p && p->stats) ? *p->stats : empty_stats);
            push_note_judged_event_table(L, judge_type, early_late, p ? p->detail : nullptr);
        });
    }
}

} // namespace lua_bind

} // namespace ark::runtime
