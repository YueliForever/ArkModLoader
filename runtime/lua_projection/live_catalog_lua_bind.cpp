#include "lua_catalog_values/catalog_values.hpp"
#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_json_codec.hpp"

#include "chart_service/catalog_port.hpp"
#include "chart_service/custom_chart_port.hpp"
#include "chart_service/live_catalog_service.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

#include <optional>
#include <string>
#include <string_view>

#include "generated/live_catalog_lua_deps.generated.hpp"

namespace ark::runtime {

using lua_bind::push_pack_table;
using lua_bind::push_song_table;

inline LiveSongSpec decode_live_song_spec(lua_State* L, int idx, const std::string& owner);

namespace {

void read_rc_file_map(lua_State* L, int table_idx, const char* field, std::map<int32_t, std::string>& out) {
    lua_getfield(L, lua_absindex(L, table_idx), field);
    if (lua_istable(L, -1)) {
        for (lua_pushnil(L); lua_next(L, -2) != 0; lua_pop(L, 1)) {
            lua_Integer rc = -1;
            if (lua_isinteger(L, -2)) {
                rc = lua_tointeger(L, -2);
            } else if (lua_type(L, -2) == LUA_TSTRING) {
                // Never coerce numeric keys while iterating with lua_next.
                size_t size = 0;
                const char* key = lua_tolstring(L, -2, &size);
                if (size == 1 && key[0] >= '0' && key[0] <= '4') rc = key[0] - '0';
            }
            if (rc >= 0 && rc <= 4 && lua_isstring(L, -1)) {
                size_t len = 0;
                if (const char* v = lua_tolstring(L, -1, &len); v && len > 0) out[static_cast<int32_t>(rc)].assign(v, len);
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

std::optional<std::string> opt_string_field(lua_State* L, int idx, const char* key) {
    lua_getfield(L, idx, key);
    std::optional<std::string> out;
    if (lua_type(L, -1) == LUA_TSTRING) {
        size_t len = 0;
        if (const char* s = lua_tolstring(L, -1, &len)) out.emplace(s, len);
    }
    lua_pop(L, 1);
    return out;
}

std::optional<std::string> opt_json_string_or_table(lua_State* L, int idx, const char* key,
                                                    const char* alias, std::string& out_err) {
    auto try_key = [&](const char* k) -> std::optional<std::string> {
        lua_getfield(L, idx, k);
        std::optional<std::string> out;
        if (lua_type(L, -1) == LUA_TSTRING) {
            size_t len = 0;
            if (const char* s = lua_tolstring(L, -1, &len)) out.emplace(s, len);
        } else if (lua_istable(L, -1)) {
            std::string encoded;
            if (lua_bind::encode_json(L, -1, encoded)) {
                out = std::move(encoded);
            } else {
                out_err = std::string("Field '") + k + "' is not JSON-encodable";
            }
        }
        lua_pop(L, 1);
        return out;
    };
    if (auto v = try_key(key); v || !out_err.empty()) return v;
    return alias ? try_key(alias) : std::nullopt;
}

std::optional<std::map<int32_t, std::string>> opt_rc_file_map(lua_State* L, int idx, const char* field) {
    lua_getfield(L, idx, field);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return std::nullopt;
    }
    lua_pop(L, 1);
    std::map<int32_t, std::string> map;
    read_rc_file_map(L, idx, field, map);
    return map;
}

std::vector<std::string> opt_string_list_field(lua_State* L, int idx, const char* field) {
    std::vector<std::string> out;
    lua_getfield(L, idx, field);
    if (lua_istable(L, -1)) {
        const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, -1));
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(L, -1, i);
            if (lua_type(L, -1) == LUA_TSTRING) {
                size_t len = 0;
                if (const char* s = lua_tolstring(L, -1, &len); s && len > 0) out.emplace_back(s, len);
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    return out;
}

std::optional<CustomSongScorePolicy> parse_custom_score_policy(std::string_view sv) noexcept {
    if (sv == "local_only") return CustomSongScorePolicy::LocalOnly;
    if (sv == "isolated_native") return CustomSongScorePolicy::IsolatedNative;
    return sv == "not_saved" ? std::optional{CustomSongScorePolicy::NotSaved} : std::nullopt;
}

} // namespace

int lua_catalog_get_score_isolation_status(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* iso = live_catalog_ports(host).sandbox_isolation;
    lua_createtable(L, 0, 8);
    if (!iso) {
        lua_pushstring(L, "not_saved");
        lua_setfield(L, -2, "policy");
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "native_isolated_scores_hooked");
        lua_pushinteger(L, 0);
        lua_setfield(L, -2, "isolated_score_count");
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "sqlite_ready");
        lua_pushinteger(L, 0);
        lua_setfield(L, -2, "custom_st3_song_count");
        return 1;
    }
    const auto st = iso->runtime_status();
    const auto custom_st3 = iso->list_custom_st3_song_ids();
    lua_pushstring(L, custom_score_policy_name(st.custom_song_policy));
    lua_setfield(L, -2, "policy");
    lua_pushboolean(L, st.native_isolated_scores_hooked ? 1 : 0);
    lua_setfield(L, -2, "native_isolated_scores_hooked");
    lua_pushboolean(L, st.score_manager_get_score_hooked ? 1 : 0);
    lua_setfield(L, -2, "get_score_hooked");
    lua_pushboolean(L, st.score_manager_get_clear_hooked ? 1 : 0);
    lua_setfield(L, -2, "get_clear_hooked");
    lua_pushboolean(L, st.score_manager_save_score_hooked ? 1 : 0);
    lua_setfield(L, -2, "save_score_hooked");
    lua_pushboolean(L, st.score_manager_save_clear_hooked ? 1 : 0);
    lua_setfield(L, -2, "save_clear_hooked");
    lua_pushinteger(L, static_cast<lua_Integer>(iso->isolated_custom_score_count()));
    lua_setfield(L, -2, "isolated_score_count");
    lua_pushboolean(L, st.sqlite_ready ? 1 : 0);
    lua_setfield(L, -2, "sqlite_ready");
    lua_pushinteger(L, static_cast<lua_Integer>(custom_st3.size()));
    lua_setfield(L, -2, "custom_st3_song_count");
    return 1;
}

std::optional<std::string> read_record_json_lua(ICatalogPort& catalog, LuaScriptHost* host,
                                                std::string_view kind, std::string_view id) {
    if (id.empty() || (kind != "song" && kind != "pack")) return std::nullopt;
    const auto type = kind == "song" ? CatalogRecordKind::Song : CatalogRecordKind::Pack;
    if (auto* live = live_catalog_ports(host).live_catalog_service) {
        if (auto json = live->live_record_json(type, id)) return json;
    }
    return catalog.read_record_json(type, id);
}

int64_t get_catalog_revision_lua(ICatalogPort& catalog, LuaScriptHost* host) {
    if (auto* live = live_catalog_ports(host).live_catalog_service) {
        return static_cast<int64_t>(live->catalog_revision());
    }
    return static_cast<int64_t>(catalog.catalog_revision());
}

int lua_catalog_hot_update_song(lua_State* L) {
    const char* sid = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    if (!live) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "live_catalog unavailable");
        return 2;
    }

    LiveSongUpdateSpec patch;
    patch.owner_mod_id = lua_bind::caller_mod_id(L);
    patch.song_id = sid ? sid : "";
    if (auto p = opt_string_field(L, 2, "pack_id")) patch.pack_id = std::move(p);
    else if (auto p2 = opt_string_field(L, 2, "set")) patch.pack_id = std::move(p2);

    std::string encode_err;
    if (auto sj = opt_json_string_or_table(L, 2, "song_json", "json", encode_err)) {
        patch.song_json = std::move(sj);
    } else if (!encode_err.empty()) {
        lua_pushboolean(L, 0);
        lua_pushlstring(L, encode_err.data(), encode_err.size());
        return 2;
    }

    patch.directory = opt_string_field(L, 2, "directory");
    patch.aff_filename = opt_string_field(L, 2, "aff_filename");
    patch.jacket_filename = opt_string_field(L, 2, "jacket_filename");
    patch.small_jacket_filename = opt_string_field(L, 2, "small_jacket_filename");
    patch.audio_filename = opt_string_field(L, 2, "audio_filename");
    patch.preview_audio_filename = opt_string_field(L, 2, "preview_audio_filename");
    patch.background_filename = opt_string_field(L, 2, "background_filename");
    patch.revision = opt_string_field(L, 2, "revision");
    patch.aff_files = opt_rc_file_map(L, 2, "aff_files");
    patch.jacket_files = opt_rc_file_map(L, 2, "jacket_files");
    patch.small_jacket_files = opt_rc_file_map(L, 2, "small_jacket_files");
    patch.audio_files = opt_rc_file_map(L, 2, "audio_files");
    patch.background_files = opt_rc_file_map(L, 2, "background_files");

    lua_getfield(L, 2, "rating_class");
    if (lua_isinteger(L, -1)) patch.rating_class = static_cast<int32_t>(lua_tointeger(L, -1));
    lua_pop(L, 1);

    lua_getfield(L, 2, "declared_class_mask");
    if (lua_isinteger(L, -1)) patch.declared_class_mask = static_cast<uint32_t>(lua_tointeger(L, -1));
    lua_pop(L, 1);

    lua_getfield(L, 2, "keep_local_scores");
    if (lua_isboolean(L, -1)) patch.keep_local_scores = (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);

    std::string err;
    const bool ok = live->hot_update_song(patch, &err);
    lua_pushboolean(L, ok ? 1 : 0);
    if (!ok) {
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    return 1;
}

int lua_catalog_invalidate(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    auto* catalog = live_catalog_ports(host).catalog;
    CatalogInvalidation scope{};
    if (lua_istable(L, 1)) {
        auto read_bool = [&](const char* key) {
            lua_getfield(L, 1, key);
            const bool v = lua_isboolean(L, -1) && lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            return v;
        };
        scope.metadata = read_bool("metadata");
        scope.covers = read_bool("covers");
        scope.assets = read_bool("assets");
        scope.song_select = read_bool("song_select");
        scope.song_ids = opt_string_list_field(L, 1, "song_ids");
        scope.pack_ids = opt_string_list_field(L, 1, "pack_ids");
    }

    bool ok = false;
    bool refreshed_list = false;
    uint64_t rev = 0;
    if (live) {
        ok = live->invalidate_caches(scope, &refreshed_list);
        rev = live->catalog_revision();
    } else if (catalog) {
        ok = catalog->reload();
        rev = catalog->catalog_revision();
    }

    lua_createtable(L, 0, 3);
    lua_pushboolean(L, ok ? 1 : 0); lua_setfield(L, -2, "ok");
    lua_pushinteger(L, static_cast<lua_Integer>(rev)); lua_setfield(L, -2, "revision");
    lua_pushboolean(L, refreshed_list ? 1 : 0); lua_setfield(L, -2, "refreshed_list");
    return 1;
}

namespace {

std::vector<std::string> parse_json_pointer_str(std::string_view ptr) {
    std::vector<std::string> out;
    if (ptr.empty() || ptr == "/") return out;
    size_t pos = ptr.front() == '/' ? 1 : 0;
    while (pos <= ptr.size()) {
        const size_t slash = ptr.find('/', pos);
        const std::string_view raw = (slash == std::string_view::npos) ? ptr.substr(pos) : ptr.substr(pos, slash - pos);
        std::string seg;
        seg.reserve(raw.size());
        for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '~' && i + 1 < raw.size()) {
                if (raw[i + 1] == '1') { seg.push_back('/'); ++i; continue; }
                if (raw[i + 1] == '0') { seg.push_back('~'); ++i; continue; }
            }
            seg.push_back(raw[i]);
        }
        out.push_back(std::move(seg));
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return out;
}

bool decode_json_patch_ops(lua_State* L, int idx, std::vector<JsonPatchOp>& out, std::string& err) {
    lua_getfield(L, idx, "json_ops");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return true;
    }
    const int arr_idx = lua_gettop(L);
    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, arr_idx));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, arr_idx, i);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 2);
            err = "json_ops entries must be tables";
            return false;
        }
        const int item_idx = lua_gettop(L);
        JsonPatchOp op;
        const std::string kind = opt_string_field(L, item_idx, "op").value_or("set");
        if (kind == "set") op.kind = JsonPatchOp::Kind::Set;
        else if (kind == "delete" || kind == "remove") op.kind = JsonPatchOp::Kind::Delete;
        else if (kind == "merge") op.kind = JsonPatchOp::Kind::Merge;
        else {
            lua_pop(L, 2);
            err = "Unknown json_ops op '" + kind + "' (expected set, delete, or merge)";
            return false;
        }

        lua_getfield(L, item_idx, "path");
        if (lua_type(L, -1) == LUA_TSTRING) {
            size_t len = 0;
            const char* p = lua_tolstring(L, -1, &len);
            op.path = parse_json_pointer_str(std::string_view(p ? p : "", len));
        } else if (lua_istable(L, -1)) {
            const int pidx = lua_gettop(L);
            const lua_Integer pn = static_cast<lua_Integer>(lua_rawlen(L, pidx));
            for (lua_Integer k = 1; k <= pn; ++k) {
                lua_rawgeti(L, pidx, k);
                if (lua_type(L, -1) == LUA_TSTRING) {
                    size_t len = 0;
                    const char* s = lua_tolstring(L, -1, &len);
                    op.path.emplace_back(s ? s : "", len);
                } else if (lua_isinteger(L, -1)) {
                    op.path.push_back(std::to_string(lua_tointeger(L, -1)));
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);

        if (op.kind != JsonPatchOp::Kind::Delete) {
            if (auto raw_vj = opt_string_field(L, item_idx, "value_json")) {
                op.value_json = std::move(*raw_vj);
            } else {
                lua_getfield(L, item_idx, "value");
                if (lua_isnil(L, -1)) {
                    lua_pop(L, 3);
                    err = "json_ops set/merge requires value (use ark.json.null for JSON null)";
                    return false;
                }
                std::string encoded;
                if (!lua_bind::encode_json(L, -1, encoded)) {
                    lua_pop(L, 3);
                    err = "json_ops value is not JSON-encodable";
                    return false;
                }
                op.value_json = std::move(encoded);
                lua_pop(L, 1);
            }
        }

        out.push_back(std::move(op));
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return true;
}

LiveSongUpdateSpec decode_song_update_table(lua_State* L, int idx, const std::string& owner,
                                            const std::string& song_id, std::string& err) {
    LiveSongUpdateSpec patch;
    patch.owner_mod_id = owner;
    patch.song_id = song_id;
    if (auto p = opt_string_field(L, idx, "pack_id")) patch.pack_id = std::move(p);
    else if (auto p2 = opt_string_field(L, idx, "set")) patch.pack_id = std::move(p2);
    patch.song_json = opt_json_string_or_table(L, idx, "song_json", "json", err);
    patch.directory = opt_string_field(L, idx, "directory");
    patch.aff_filename = opt_string_field(L, idx, "aff_filename");
    patch.jacket_filename = opt_string_field(L, idx, "jacket_filename");
    patch.small_jacket_filename = opt_string_field(L, idx, "small_jacket_filename");
    patch.audio_filename = opt_string_field(L, idx, "audio_filename");
    patch.preview_audio_filename = opt_string_field(L, idx, "preview_audio_filename");
    patch.background_filename = opt_string_field(L, idx, "background_filename");
    patch.revision = opt_string_field(L, idx, "revision");
    patch.aff_files = opt_rc_file_map(L, idx, "aff_files");
    patch.jacket_files = opt_rc_file_map(L, idx, "jacket_files");
    patch.small_jacket_files = opt_rc_file_map(L, idx, "small_jacket_files");
    patch.audio_files = opt_rc_file_map(L, idx, "audio_files");
    patch.background_files = opt_rc_file_map(L, idx, "background_files");
    lua_getfield(L, idx, "rating_class");
    if (lua_isinteger(L, -1)) patch.rating_class = static_cast<int32_t>(lua_tointeger(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, idx, "declared_class_mask");
    if (lua_isinteger(L, -1)) patch.declared_class_mask = static_cast<uint32_t>(lua_tointeger(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, idx, "keep_local_scores");
    if (lua_isboolean(L, -1)) patch.keep_local_scores = (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);
    return patch;
}

LivePackSpec decode_pack_spec_table(lua_State* L, int idx, const std::string& owner,
                                    const std::string& pack_id, std::string& err) {
    LivePackSpec spec;
    spec.owner_mod_id = owner;
    spec.pack_id = pack_id;
    if (auto id2 = opt_string_field(L, idx, "pack_id"); spec.pack_id.empty() && id2) spec.pack_id = *id2;
    else if (auto id3 = opt_string_field(L, idx, "id"); spec.pack_id.empty() && id3) spec.pack_id = *id3;
    if (auto pj = opt_json_string_or_table(L, idx, "pack_json", "json", err)) spec.pack_json = std::move(*pj);
    if (auto v = opt_string_field(L, idx, "after_pack_id")) spec.after_pack_id = std::move(*v);
    if (auto v = opt_string_field(L, idx, "before_pack_id")) spec.before_pack_id = std::move(*v);
    if (auto v = opt_string_field(L, idx, "cover_path")) spec.cover_path = std::move(*v);
    if (auto v = opt_string_field(L, idx, "custom_category")) spec.custom_category = std::move(*v);
    return spec;
}

LivePackUpdateSpec decode_pack_update_table(lua_State* L, int idx, const std::string& owner,
                                            const std::string& pack_id, std::string& err) {
    LivePackUpdateSpec patch;
    patch.owner_mod_id = owner;
    patch.pack_id = pack_id;
    if (auto pj = opt_json_string_or_table(L, idx, "pack_json", "json", err)) patch.pack_json = std::move(*pj);
    if (auto v = opt_string_field(L, idx, "cover_path")) patch.cover_path = std::move(*v);
    if (auto v = opt_string_field(L, idx, "after_pack_id")) patch.after_pack_id = std::move(*v);
    if (auto v = opt_string_field(L, idx, "before_pack_id")) patch.before_pack_id = std::move(*v);
    patch.custom_category = opt_string_field(L, idx, "custom_category");
    return patch;
}

bool decode_transaction_request(lua_State* L, int idx, const std::string& owner,
                                CatalogTransactionRequest& out, std::string& err) {
    out.owner_mod_id = owner;
    lua_getfield(L, idx, "expected_revision");
    if (lua_isinteger(L, -1)) out.expected_revision = static_cast<uint64_t>(std::max<lua_Integer>(0, lua_tointeger(L, -1)));
    lua_pop(L, 1);

    lua_getfield(L, idx, "verify_media");
    if (lua_isboolean(L, -1)) out.verify_media = (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);

    lua_getfield(L, idx, "strict_refs");
    if (lua_isboolean(L, -1)) out.strict_refs = (lua_toboolean(L, -1) != 0);
    lua_pop(L, 1);

    lua_getfield(L, idx, "ops");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_getfield(L, idx, "changes");
    }
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return true; // empty ops allowed
    }

    const int ops_idx = lua_gettop(L);
    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, ops_idx));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, ops_idx, i);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 2);
            err = "Transaction ops entries must be tables";
            return false;
        }
        const int op_idx = lua_gettop(L);
        CatalogChangeOp cop;
        const std::string kind = opt_string_field(L, op_idx, "kind").value_or("song");
        if (kind == "song") cop.kind = CatalogRecordKind::Song;
        else if (kind == "pack") cop.kind = CatalogRecordKind::Pack;
        else {
            lua_pop(L, 2);
            err = "Unknown record kind '" + kind + "' (expected 'song' or 'pack')";
            return false;
        }

        const std::string op_name = opt_string_field(L, op_idx, "op").value_or("update");
        if (op_name == "insert") cop.op = CatalogChangeOpKind::Insert;
        else if (op_name == "update") cop.op = CatalogChangeOpKind::Update;
        else if (op_name == "patch") cop.op = CatalogChangeOpKind::Patch;
        else if (op_name == "remove" || op_name == "delete") cop.op = CatalogChangeOpKind::Remove;
        else {
            lua_pop(L, 2);
            err = "Unknown transaction op '" + op_name + "'";
            return false;
        }

        cop.id = opt_string_field(L, op_idx, "id").value_or("");
        if (!decode_json_patch_ops(L, op_idx, cop.json_ops, err)) {
            lua_pop(L, 2);
            return false;
        }

        // Support nested `spec` or `patch` subtable OR inline fields directly on the op table
        lua_getfield(L, op_idx, "spec");
        int payload_idx = lua_istable(L, -1) ? lua_gettop(L) : 0;
        if (!payload_idx) {
            lua_pop(L, 1);
            lua_getfield(L, op_idx, "patch");
            payload_idx = lua_istable(L, -1) ? lua_gettop(L) : 0;
        }
        const int src_idx = payload_idx ? payload_idx : op_idx;

        if (cop.kind == CatalogRecordKind::Song) {
            if (cop.op == CatalogChangeOpKind::Insert) {
                LiveSongSpec spec = decode_live_song_spec_ext(L, src_idx, owner);
                if (spec.song_id.empty()) spec.song_id = cop.id;
                if (cop.id.empty()) cop.id = spec.song_id;
                if (spec.song_json.empty()) {
                    if (auto sj = opt_json_string_or_table(L, src_idx, "song_json", "json", err)) {
                        spec.song_json = std::move(*sj);
                    }
                    if (!err.empty()) { lua_pop(L, 3); return false; }
                }
                cop.song_spec = std::move(spec);
            } else if (cop.op == CatalogChangeOpKind::Update || cop.op == CatalogChangeOpKind::Patch) {
                if (cop.op == CatalogChangeOpKind::Update && payload_idx != 0) {
                    lua_getfield(L, op_idx, "spec");
                    const bool has_full_spec = lua_istable(L, -1);
                    lua_pop(L, 1);
                    if (has_full_spec) {
                        LiveSongSpec spec = decode_live_song_spec_ext(L, src_idx, owner);
                        if (spec.song_id.empty()) spec.song_id = cop.id;
                        if (cop.id.empty()) cop.id = spec.song_id;
                        if (spec.song_json.empty()) {
                            if (auto sj = opt_json_string_or_table(L, src_idx, "song_json", "json", err)) {
                                spec.song_json = std::move(*sj);
                            }
                            if (!err.empty()) { lua_pop(L, 3); return false; }
                        }
                        cop.song_spec = std::move(spec);
                    } else {
                        cop.song_update = decode_song_update_table(L, src_idx, owner, cop.id, err);
                    }
                } else {
                    cop.song_update = decode_song_update_table(L, src_idx, owner, cop.id, err);
                }
                if (!err.empty()) { lua_pop(L, 3); return false; }
            }
        } else {
            if (cop.op == CatalogChangeOpKind::Insert) {
                cop.pack_spec = decode_pack_spec_table(L, src_idx, owner, cop.id, err);
                if (cop.id.empty()) cop.id = cop.pack_spec->pack_id;
                if (!err.empty()) { lua_pop(L, 3); return false; }
            } else if (cop.op == CatalogChangeOpKind::Update || cop.op == CatalogChangeOpKind::Patch) {
                if (cop.op == CatalogChangeOpKind::Update) {
                    lua_getfield(L, op_idx, "spec");
                    const bool has_full_spec = lua_istable(L, -1);
                    lua_pop(L, 1);
                    if (has_full_spec) {
                        cop.pack_spec = decode_pack_spec_table(L, src_idx, owner, cop.id, err);
                    } else {
                        cop.pack_update = decode_pack_update_table(L, src_idx, owner, cop.id, err);
                    }
                } else {
                    cop.pack_update = decode_pack_update_table(L, src_idx, owner, cop.id, err);
                }
                if (!err.empty()) { lua_pop(L, 3); return false; }
            } else if (cop.op == CatalogChangeOpKind::Remove) {
                const std::string policy = opt_string_field(L, op_idx, "policy").value_or("");
                if (policy == "cascade") {
                    cop.pack_remove_policy = PackRemovePolicy::Cascade;
                } else if (policy == "reassign") {
                    cop.pack_remove_policy = PackRemovePolicy::Reassign;
                } else {
                    lua_getfield(L, op_idx, "cascade_songs");
                    if (lua_isboolean(L, -1) && lua_toboolean(L, -1) != 0) {
                        cop.pack_remove_policy = PackRemovePolicy::Cascade;
                    }
                    lua_pop(L, 1);
                }
                if (auto rp = opt_string_field(L, op_idx, "reassign_pack_id")) {
                    cop.reassign_pack_id = std::move(*rp);
                }
            }
        }

        lua_getfield(L, op_idx, "retain_assets");
        if (lua_isboolean(L, -1)) cop.retain_assets = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);

        lua_pop(L, 2); // pop spec/patch probe + op table
        out.ops.push_back(std::move(cop));
    }
    lua_pop(L, 1); // pop ops table
    return true;
}

void push_transaction_result(lua_State* L, const CatalogTransactionResult& res) {
    lua_createtable(L, 0, 9);
    lua_pushboolean(L, res.ok ? 1 : 0); lua_setfield(L, -2, "ok");
    lua_pushinteger(L, static_cast<lua_Integer>(res.previous_revision)); lua_setfield(L, -2, "previous_revision");
    lua_pushinteger(L, static_cast<lua_Integer>(res.revision)); lua_setfield(L, -2, "revision");
    lua_pushboolean(L, res.rolled_back ? 1 : 0); lua_setfield(L, -2, "rolled_back");
    lua_pushboolean(L, res.conflict ? 1 : 0); lua_setfield(L, -2, "conflict");
    if (!res.error.empty()) {
        lua_pushlstring(L, res.error.data(), res.error.size());
        lua_setfield(L, -2, "error");
    }

    auto push_str_array = [&](const char* key, const std::vector<std::string>& vals) {
        lua_createtable(L, static_cast<int>(vals.size()), 0);
        for (size_t i = 0; i < vals.size(); ++i) {
            lua_pushlstring(L, vals[i].data(), vals[i].size());
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        lua_setfield(L, -2, key);
    };
    push_str_array("affected_song_ids", res.affected_song_ids);
    push_str_array("affected_pack_ids", res.affected_pack_ids);

    lua_createtable(L, static_cast<int>(res.issues.size()), 0);
    for (size_t i = 0; i < res.issues.size(); ++i) {
        const auto& iss = res.issues[i];
        lua_createtable(L, 0, 7);
        lua_pushlstring(L, iss.code.data(), iss.code.size()); lua_setfield(L, -2, "code");
        lua_pushlstring(L, iss.severity.data(), iss.severity.size()); lua_setfield(L, -2, "severity");
        lua_pushlstring(L, iss.record_kind.data(), iss.record_kind.size()); lua_setfield(L, -2, "record_kind");
        lua_pushlstring(L, iss.record_id.data(), iss.record_id.size()); lua_setfield(L, -2, "record_id");
        lua_pushlstring(L, iss.field_path.data(), iss.field_path.size()); lua_setfield(L, -2, "field_path");
        lua_pushlstring(L, iss.message.data(), iss.message.size()); lua_setfield(L, -2, "message");
        if (iss.op_index > 0) {
            lua_pushinteger(L, iss.op_index);
            lua_setfield(L, -2, "op_index");
        }
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "issues");
}

} // namespace

int lua_catalog_validate_changes(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    if (!live) {
        CatalogTransactionResult res;
        res.error = "live_catalog unavailable";
        push_transaction_result(L, res);
        return 1;
    }
    CatalogTransactionRequest req;
    std::string err;
    if (!decode_transaction_request(L, 1, lua_bind::caller_mod_id(L), req, err)) {
        CatalogTransactionResult res;
        res.error = err;
        res.issues.push_back(CatalogValidationIssue{
            .code = "invalid_request", .severity = "error", .field_path = "/", .message = err});
        push_transaction_result(L, res);
        return 1;
    }
    push_transaction_result(L, live->validate_changes(req));
    return 1;
}

int lua_catalog_apply_changes(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    if (!live) {
        CatalogTransactionResult res;
        res.error = "live_catalog unavailable";
        push_transaction_result(L, res);
        return 1;
    }
    CatalogTransactionRequest req;
    std::string err;
    if (!decode_transaction_request(L, 1, lua_bind::caller_mod_id(L), req, err)) {
        CatalogTransactionResult res;
        res.error = err;
        res.issues.push_back(CatalogValidationIssue{
            .code = "invalid_request", .severity = "error", .field_path = "/", .message = err});
        push_transaction_result(L, res);
        return 1;
    }
    push_transaction_result(L, live->apply_changes(req));
    return 1;
}

int lua_catalog_undo_changes(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    if (!live) {
        CatalogTransactionResult res;
        res.error = "live_catalog unavailable";
        push_transaction_result(L, res);
        return 1;
    }
    std::optional<uint64_t> target_rev;
    if (lua_isinteger(L, 1)) {
        target_rev = static_cast<uint64_t>(std::max<lua_Integer>(0, lua_tointeger(L, 1)));
    } else if (lua_istable(L, 1)) {
        lua_getfield(L, 1, "revision");
        if (lua_isinteger(L, -1)) {
            target_rev = static_cast<uint64_t>(std::max<lua_Integer>(0, lua_tointeger(L, -1)));
        }
        lua_pop(L, 1);
    }
    push_transaction_result(L, live->undo_changes(lua_bind::caller_mod_id(L), target_rev));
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

int lua_catalog_set_pack_order(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    if (!live) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "LiveCatalogService unavailable");
        return 2;
    }
    if (!lua_istable(L, 1)) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "ordered pack_ids table expected");
        return 2;
    }
    std::vector<std::string> ids;
    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    ids.reserve(static_cast<size_t>(std::max<lua_Integer>(0, n)));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, 1, i);
        if (lua_type(L, -1) == LUA_TSTRING) {
            size_t len = 0;
            const char* s = lua_tolstring(L, -1, &len);
            if (s && len > 0) ids.emplace_back(s, len);
        }
        lua_pop(L, 1);
    }
    std::string err;
    const bool ok = live->set_pack_order(lua_bind::caller_mod_id(L), std::move(ids), &err);
    lua_pushboolean(L, ok ? 1 : 0);
    if (!ok) {
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    return 1;
}

int lua_catalog_get_pack_order(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    lua_newtable(L);
    if (!live) return 1;
    const auto ids = live->get_pack_order();
    lua_Integer idx = 1;
    for (const auto& id : ids) {
        lua_pushlstring(L, id.data(), id.size());
        lua_rawseti(L, -2, idx++);
    }
    return 1;
}

int lua_catalog_get_difficulty_unlocks(lua_State* L) {
    const std::string_view song_id = lua_bind::arg_sv(L, 1);
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    lua_createtable(L, 5, 2);
    if (!live || song_id.empty()) {
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "valid");
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "song_unlocked");
        return 1;
    }
    const auto info = live->query_song_unlock_state(song_id);
    lua_pushboolean(L, info.valid ? 1 : 0);
    lua_setfield(L, -2, "valid");
    lua_pushboolean(L, info.song_unlocked ? 1 : 0);
    lua_setfield(L, -2, "song_unlocked");
    for (int rc = 0; rc < 5; ++rc) {
        if (info.diff_present[rc]) {
            lua_pushboolean(L, info.diff_unlocked[rc] ? 1 : 0);
            lua_rawseti(L, -2, rc);
        }
    }
    return 1;
}

namespace {

const char* origin_name(CatalogSongOrigin o) noexcept {
    switch (o) {
        case CatalogSongOrigin::Official: return "official";
        case CatalogSongOrigin::Custom: return "custom";
        default: return "unknown";
    }
}

const char* native_apply_state_name(CatalogNativeApplyState s) noexcept {
    switch (s) {
        case CatalogNativeApplyState::Pending: return "pending";
        case CatalogNativeApplyState::Applied: return "applied";
        case CatalogNativeApplyState::Failed: return "failed";
        default: return "not_applicable";
    }
}

const char* publish_stage_name(CatalogPublishStage s) noexcept {
    switch (s) {
        case CatalogPublishStage::Parsed: return "parsed";
        case CatalogPublishStage::PreflightFailed: return "preflight_failed";
        case CatalogPublishStage::Staged: return "staged";
        case CatalogPublishStage::Committed: return "committed";
        case CatalogPublishStage::NativePending: return "native_pending";
        case CatalogPublishStage::NativeApplied: return "native_applied";
        case CatalogPublishStage::NativeFailed: return "native_failed";
        case CatalogPublishStage::RolledBack: return "rolled_back";
        default: return "none";
    }
}

const char* asset_status_name(CatalogAssetSupportStatus s) noexcept {
    switch (s) {
        case CatalogAssetSupportStatus::Supported: return "supported";
        case CatalogAssetSupportStatus::OptionalMissing: return "optional_missing";
        case CatalogAssetSupportStatus::OptionalIgnored: return "optional_ignored";
        case CatalogAssetSupportStatus::RequiredMissing: return "required_missing";
        case CatalogAssetSupportStatus::UnsupportedFormat: return "unsupported_format";
        default: return "supported";
    }
}

void push_str_kv(lua_State* L, const char* k, const std::string& v) {
    lua_pushlstring(L, v.data(), v.size());
    lua_setfield(L, -2, k);
}

void push_assets_array(lua_State* L, const std::vector<CatalogAssetEntry>& assets) {
    lua_createtable(L, static_cast<int>(assets.size()), 0);
    for (size_t i = 0; i < assets.size(); ++i) {
        const auto& a = assets[i];
        lua_createtable(L, 0, 9);
        push_str_kv(L, "purpose", a.purpose);
        lua_pushinteger(L, a.difficulty); lua_setfield(L, -2, "difficulty");
        push_str_kv(L, "relative_path", a.relative_path);
        push_str_kv(L, "host_path", a.host_path);
        push_str_kv(L, "vfs_path", a.vfs_path);
        push_str_kv(L, "digest", a.digest);
        lua_pushboolean(L, a.required ? 1 : 0); lua_setfield(L, -2, "required");
        lua_pushstring(L, asset_status_name(a.status)); lua_setfield(L, -2, "status");
        if (!a.detail.empty()) push_str_kv(L, "detail", a.detail);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}

void push_resolved_song(lua_State* L, const ResolvedSongSnapshot& snap) {
    lua_createtable(L, 0, 32);
    lua_pushboolean(L, snap.found ? 1 : 0); lua_setfield(L, -2, "found");
    lua_pushstring(L, origin_name(snap.origin)); lua_setfield(L, -2, "origin");
    push_str_kv(L, "song_id", snap.song_id);
    push_str_kv(L, "provider_mod_id", snap.provider_mod_id);
    push_str_kv(L, "pack_id", snap.pack_id);
    lua_pushinteger(L, static_cast<lua_Integer>(snap.catalog_revision)); lua_setfield(L, -2, "catalog_revision");
    push_str_kv(L, "asset_revision", snap.asset_revision);
    lua_pushinteger(L, static_cast<lua_Integer>(snap.asset_epoch)); lua_setfield(L, -2, "asset_epoch");
    push_str_kv(L, "content_digest", snap.content_digest);
    lua_pushstring(L, native_apply_state_name(snap.native_state)); lua_setfield(L, -2, "native_state");
    push_str_kv(L, "native_diagnostic", snap.native_diagnostic);
    lua_pushboolean(L, snap.playable ? 1 : 0); lua_setfield(L, -2, "playable");
    lua_pushboolean(L, snap.deactivated ? 1 : 0); lua_setfield(L, -2, "deactivated");
    lua_pushinteger(L, static_cast<lua_Integer>(snap.pinned_count)); lua_setfield(L, -2, "pinned_count");
    lua_pushinteger(L, snap.difficulty); lua_setfield(L, -2, "difficulty");
    lua_pushinteger(L, snap.rating_class); lua_setfield(L, -2, "rating_class");
    lua_pushinteger(L, static_cast<lua_Integer>(snap.declared_class_mask)); lua_setfield(L, -2, "declared_class_mask");
    push_str_kv(L, "directory", snap.directory);
    push_str_kv(L, "aff_path", snap.aff_path);
    push_str_kv(L, "aff_vfs_path", snap.aff_vfs_path);
    push_str_kv(L, "audio_path", snap.audio_path);
    push_str_kv(L, "audio_vfs_path", snap.audio_vfs_path);
    push_str_kv(L, "preview_audio_path", snap.preview_audio_path);
    push_str_kv(L, "preview_audio_vfs_path", snap.preview_audio_vfs_path);
    push_str_kv(L, "jacket_path", snap.jacket_path);
    push_str_kv(L, "jacket_vfs_path", snap.jacket_vfs_path);
    push_str_kv(L, "small_jacket_path", snap.small_jacket_path);
    push_str_kv(L, "small_jacket_vfs_path", snap.small_jacket_vfs_path);
    push_str_kv(L, "background_path", snap.background_path);
    push_str_kv(L, "background_vfs_path", snap.background_vfs_path);
    push_str_kv(L, "bg_day_path", snap.bg_day_path);
    push_str_kv(L, "bg_night_path", snap.bg_night_path);
    push_assets_array(L, snap.assets);
    lua_setfield(L, -2, "assets");
}

void push_publish_receipt(lua_State* L, const CatalogPublishReceipt& rec) {
    lua_createtable(L, 0, 18);
    lua_pushinteger(L, static_cast<lua_Integer>(rec.receipt_id)); lua_setfield(L, -2, "receipt_id");
    push_str_kv(L, "owner_mod_id", rec.owner_mod_id);
    lua_pushboolean(L, rec.atomic_batch ? 1 : 0); lua_setfield(L, -2, "atomic_batch");
    lua_pushboolean(L, rec.ok ? 1 : 0); lua_setfield(L, -2, "ok");
    lua_pushinteger(L, static_cast<lua_Integer>(rec.previous_catalog_revision));
    lua_setfield(L, -2, "previous_catalog_revision");
    lua_pushinteger(L, static_cast<lua_Integer>(rec.catalog_revision));
    lua_setfield(L, -2, "catalog_revision");
    lua_pushstring(L, publish_stage_name(rec.stage)); lua_setfield(L, -2, "stage");
    lua_pushstring(L, native_apply_state_name(rec.native_state)); lua_setfield(L, -2, "native_state");
    lua_pushboolean(L, rec.playable ? 1 : 0); lua_setfield(L, -2, "playable");
    lua_pushinteger(L, static_cast<lua_Integer>(rec.committed_count)); lua_setfield(L, -2, "committed_count");
    lua_pushinteger(L, static_cast<lua_Integer>(rec.idempotent_count)); lua_setfield(L, -2, "idempotent_count");
    lua_pushinteger(L, static_cast<lua_Integer>(rec.failed_count)); lua_setfield(L, -2, "failed_count");
    lua_pushinteger(L, static_cast<lua_Integer>(rec.native_pending_count)); lua_setfield(L, -2, "native_pending_count");
    lua_pushinteger(L, static_cast<lua_Integer>(rec.native_applied_count)); lua_setfield(L, -2, "native_applied_count");
    lua_pushinteger(L, static_cast<lua_Integer>(rec.native_failed_count)); lua_setfield(L, -2, "native_failed_count");
    push_str_kv(L, "diagnostic_code", rec.diagnostic_code);
    if (!rec.error.empty()) push_str_kv(L, "error", rec.error);

    lua_createtable(L, static_cast<int>(rec.items.size()), 0);
    for (size_t i = 0; i < rec.items.size(); ++i) {
        const auto& it = rec.items[i];
        lua_createtable(L, 0, 14);
        push_str_kv(L, "song_id", it.song_id);
        push_str_kv(L, "provider_mod_id", it.provider_mod_id);
        push_str_kv(L, "asset_revision", it.asset_revision);
        push_str_kv(L, "content_digest", it.content_digest);
        lua_pushinteger(L, static_cast<lua_Integer>(it.catalog_revision)); lua_setfield(L, -2, "catalog_revision");
        lua_pushstring(L, publish_stage_name(it.stage)); lua_setfield(L, -2, "stage");
        lua_pushstring(L, native_apply_state_name(it.native_state)); lua_setfield(L, -2, "native_state");
        lua_pushboolean(L, it.committed ? 1 : 0); lua_setfield(L, -2, "committed");
        lua_pushboolean(L, it.idempotent_reuse ? 1 : 0); lua_setfield(L, -2, "idempotent_reuse");
        lua_pushboolean(L, it.rejected ? 1 : 0); lua_setfield(L, -2, "rejected");
        lua_pushboolean(L, it.playable ? 1 : 0); lua_setfield(L, -2, "playable");
        push_str_kv(L, "diagnostic_code", it.diagnostic_code);
        if (!it.error.empty()) push_str_kv(L, "error", it.error);
        push_assets_array(L, it.assets);
        lua_setfield(L, -2, "assets");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "items");
}

void push_revision_event(lua_State* L, const CatalogInvalidation& inv) {
    lua_createtable(L, 0, 8);
    lua_pushinteger(L, static_cast<lua_Integer>(inv.revision)); lua_setfield(L, -2, "revision");
    lua_bind::push_string_list(L, inv.song_ids); lua_setfield(L, -2, "song_ids");
    lua_bind::push_string_list(L, inv.pack_ids); lua_setfield(L, -2, "pack_ids");
    lua_createtable(L, 0, static_cast<int>(inv.song_asset_revisions.size()));
    for (const auto& [sid, rev] : inv.song_asset_revisions) {
        lua_pushlstring(L, rev.data(), rev.size());
        lua_setfield(L, -2, sid.c_str());
    }
    lua_setfield(L, -2, "song_asset_revisions");
    lua_pushboolean(L, inv.metadata ? 1 : 0); lua_setfield(L, -2, "metadata");
    lua_pushboolean(L, inv.covers ? 1 : 0); lua_setfield(L, -2, "covers");
    lua_pushboolean(L, inv.assets ? 1 : 0); lua_setfield(L, -2, "assets");
    lua_pushboolean(L, inv.song_select ? 1 : 0); lua_setfield(L, -2, "song_select");
}

} // namespace

int lua_catalog_resolve_song(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    if (!live) {
        lua_pushnil(L);
        return 1;
    }
    LogicalSongRef ref;
    if (lua_type(L, 1) == LUA_TSTRING) {
        ref.song_id = std::string(lua_bind::arg_sv(L, 1));
        if (lua_isinteger(L, 2)) ref.difficulty = static_cast<int32_t>(lua_tointeger(L, 2));
    } else if (lua_istable(L, 1)) {
        ref.song_id = opt_string_field(L, 1, "song_id").value_or("");
        if (auto p = opt_string_field(L, 1, "provider_mod_id")) ref.provider_mod_id = std::move(*p);
        else if (auto p2 = opt_string_field(L, 1, "provider")) ref.provider_mod_id = std::move(*p2);
        if (auto r = opt_string_field(L, 1, "asset_revision")) ref.asset_revision = std::move(*r);
        lua_getfield(L, 1, "difficulty");
        if (lua_isinteger(L, -1)) ref.difficulty = static_cast<int32_t>(lua_tointeger(L, -1));
        lua_pop(L, 1);
        if (lua_isinteger(L, 2)) ref.difficulty = static_cast<int32_t>(lua_tointeger(L, 2));
    } else {
        lua_pushnil(L);
        return 1;
    }
    const auto snap = live->resolve_song_ref(ref);
    if (!snap.found) {
        lua_pushnil(L);
        return 1;
    }
    push_resolved_song(L, snap);
    return 1;
}

int lua_catalog_publish_batch(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    const std::string owner = lua_bind::caller_mod_id(L);
    if (!live) {
        CatalogPublishReceipt rec;
        rec.owner_mod_id = owner;
        rec.diagnostic_code = "unavailable";
        rec.error = "live_catalog unavailable";
        push_publish_receipt(L, rec);
        return 1;
    }

    CatalogPublishOptions opts;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "atomic");
        if (lua_isboolean(L, -1)) opts.atomic_batch = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
        lua_getfield(L, 2, "verify_assets");
        if (lua_isboolean(L, -1)) opts.verify_assets = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
        lua_getfield(L, 2, "stage_files");
        if (lua_isboolean(L, -1)) opts.stage_files = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
        lua_getfield(L, 2, "expected_catalog_revision");
        if (lua_isinteger(L, -1)) {
            opts.expected_catalog_revision = static_cast<uint64_t>(std::max<lua_Integer>(0, lua_tointeger(L, -1)));
        }
        lua_pop(L, 1);
    }

    std::vector<LiveSongSpec> specs;
    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    specs.reserve(static_cast<size_t>(std::max<lua_Integer>(0, n)));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, 1, i);
        if (lua_istable(L, -1)) {
            const int idx = lua_gettop(L);
            LiveSongSpec spec = decode_live_song_spec_ext(L, idx, owner);
            if (spec.song_json.empty()) {
                std::string jerr;
                if (auto sj = opt_json_string_or_table(L, idx, "song_json", "json", jerr)) {
                    spec.song_json = std::move(*sj);
                }
            }
            specs.push_back(std::move(spec));
        }
        lua_pop(L, 1);
    }
    push_publish_receipt(L, live->publish_songs_batch(owner, specs, opts));
    return 1;
}

int lua_catalog_publish_status(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    const uint64_t id = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    if (!live || id == 0) {
        lua_pushnil(L);
        return 1;
    }
    const auto rec = live->get_publish_receipt(id);
    if (!rec) {
        lua_pushnil(L);
        return 1;
    }
    push_publish_receipt(L, *rec);
    return 1;
}

int lua_catalog_on_revision_changed(lua_State* L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    if (!host || !live) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const std::string owner = lua_bind::caller_mod_id(L);
    auto cb_ref = lua_bind::retain_lua_ref(L, host, 1);
    const uint64_t handle = live->on_revision_changed(
        owner,
        [host, cb_ref = std::move(cb_ref), owner](const CatalogInvalidation& inv) {
            lua_bind::invoke_lua_callback(
                host, cb_ref, owner, "catalog.on_revision_changed", 1,
                [&](lua_State* vm_) { push_revision_event(vm_, inv); });
        });
    lua_pushinteger(L, static_cast<lua_Integer>(handle));
    return 1;
}

int lua_catalog_off_revision_changed(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    lua_pushboolean(L, (live && h != 0 && live->unregister_revision_changed(h)) ? 1 : 0);
    return 1;
}

int lua_catalog_pin_song(lua_State* L) {
    const auto song_id = lua_bind::arg_sv(L, 1);
    const int32_t diff = lua_isinteger(L, 2) ? static_cast<int32_t>(lua_tointeger(L, 2)) : 2;
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    if (!live || song_id.empty()) {
        lua_pushnil(L);
        return 1;
    }
    SongSnapshotPinRequest req;
    req.owner_mod_id = lua_bind::caller_mod_id(L);
    req.song_id = std::string(song_id);
    req.difficulty = diff;
    ResolvedSongSnapshot snap;
    const uint64_t h = live->pin_song_snapshot(req, &snap);
    if (h == 0) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(h));
    push_resolved_song(L, snap);
    return 2;
}

int lua_catalog_release_song_pin(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    const uint64_t h = static_cast<uint64_t>(std::max<lua_Integer>(0, luaL_checkinteger(L, 1)));
    lua_pushboolean(L, (live && h != 0 && live->release_song_snapshot(h)) ? 1 : 0);
    return 1;
}

int lua_catalog_reclaim_retired(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    CatalogReclaimReport rep;
    if (live) rep = live->reclaim_retired_resources();
    lua_createtable(L, 0, 6);
    lua_pushinteger(L, static_cast<lua_Integer>(rep.reclaimed_snapshots)); lua_setfield(L, -2, "reclaimed_snapshots");
    lua_pushinteger(L, static_cast<lua_Integer>(rep.reclaimed_dirs)); lua_setfield(L, -2, "reclaimed_dirs");
    lua_pushinteger(L, static_cast<lua_Integer>(rep.reclaimed_index_buffers)); lua_setfield(L, -2, "reclaimed_index_buffers");
    lua_pushinteger(L, static_cast<lua_Integer>(rep.deferred_pinned_snapshots)); lua_setfield(L, -2, "deferred_pinned_snapshots");
    lua_pushinteger(L, static_cast<lua_Integer>(rep.reclaimed_index_bytes)); lua_setfield(L, -2, "reclaimed_index_bytes");
    lua_pushinteger(L, static_cast<lua_Integer>(rep.remaining_retired_index_bytes)); lua_setfield(L, -2, "remaining_retired_index_bytes");
    return 1;
}

int lua_catalog_delete_song(lua_State* L) {
    const auto song_id = lua_bind::arg_sv(L, 1);
    auto* host = lua_bind::get_host(L);
    auto* live = live_catalog_ports(host).live_catalog_service;
    if (!live) {
        lua_pushboolean(L, 0);
        lua_pushliteral(L, "live_catalog unavailable");
        return 2;
    }
    bool delete_assets = false;
    std::string confined_root;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "delete_assets");
        if (lua_isboolean(L, -1)) delete_assets = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
        if (auto r = opt_string_field(L, 2, "confined_root")) confined_root = std::move(*r);
    }
    std::string err;
    const bool ok = live->delete_song(lua_bind::caller_mod_id(L), song_id, delete_assets, confined_root, &err);
    lua_pushboolean(L, ok ? 1 : 0);
    if (!ok) {
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    return 1;
}

#include "generated/idl_live_catalog_lua_bind.generated.hpp"

namespace lua_bind {

void register_catalog(ILuaBindingRegistrar& reg) {
    bind_live_catalog_ports(reg);
    idl_register_catalog(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
