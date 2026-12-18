#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "history_service/history_service.hpp"
#include "sandbox_service/isolation_port.hpp"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace ark::runtime {

namespace {

const char* native_clear_type_to_lamp_name(int32_t clear_type, int32_t score) noexcept {
    switch (clear_type) {
        case 3: return "pure_memory";
        case 2: return "full_recall";
        case 5: return "hard_clear";
        case 1: return "normal_clear";
        case 4: return "easy_clear";
        case 0: return "track_lost";
        default: break;
    }
    if (score >= 10000000) return "pure_memory";
    if (score > 0) return "none";
    return "none";
}

} // namespace

int lua_history_list_native_bests(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* iso = host ? host->service<ISandboxIsolationPort>() : nullptr;
    if (!iso) {
        lua_newtable(L);
        return 1;
    }
    const auto rows = iso->read_native_local_scores();
    lua_createtable(L, static_cast<int>(rows.size()), 0);
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        const std::string grade = HistoryService::compute_grade(r.score);
        const char* lamp = native_clear_type_to_lamp_name(r.clear_type, r.score);
        lua_createtable(L, 0, 12);
        lua_pushlstring(L, r.song_id.data(), r.song_id.size());
        lua_setfield(L, -2, "song_id");
        lua_pushinteger(L, static_cast<lua_Integer>(r.difficulty));
        lua_setfield(L, -2, "difficulty");
        lua_pushinteger(L, static_cast<lua_Integer>(r.score));
        lua_setfield(L, -2, "best_score");
        lua_pushinteger(L, static_cast<lua_Integer>(r.score));
        lua_setfield(L, -2, "score");
        lua_pushinteger(L, static_cast<lua_Integer>(r.clear_type));
        lua_setfield(L, -2, "clear_type");
        lua_pushstring(L, lamp);
        lua_setfield(L, -2, "best_lamp");
        lua_pushlstring(L, grade.data(), grade.size());
        lua_setfield(L, -2, "best_grade");
        lua_pushinteger(L, static_cast<lua_Integer>(r.max_pure));
        lua_setfield(L, -2, "max_pure");
        lua_pushinteger(L, static_cast<lua_Integer>(r.pure));
        lua_setfield(L, -2, "pure");
        lua_pushinteger(L, static_cast<lua_Integer>(r.far));
        lua_setfield(L, -2, "far");
        lua_pushinteger(L, static_cast<lua_Integer>(r.lost));
        lua_setfield(L, -2, "lost");
        lua_pushinteger(L, static_cast<lua_Integer>(r.date));
        lua_setfield(L, -2, "updated_epoch");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int lua_history_migrate_custom_st3_to_offline(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* iso = host ? host->service<ISandboxIsolationPort>() : nullptr;
    auto* hist = host ? host->service<HistoryService>() : nullptr;

    bool dry_run = false;
    bool purge_st3 = false;
    bool backup = true;
    std::set<std::string> requested_ids;
    if (lua_istable(L, 1)) {
        lua_getfield(L, 1, "dry_run");
        if (lua_isboolean(L, -1)) dry_run = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);

        lua_getfield(L, 1, "purge_st3");
        if (lua_isboolean(L, -1)) purge_st3 = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);

        lua_getfield(L, 1, "backup");
        if (lua_isboolean(L, -1)) backup = (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);

        lua_getfield(L, 1, "song_ids");
        if (lua_istable(L, -1)) {
            const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, -1));
            for (lua_Integer i = 1; i <= n; ++i) {
                lua_rawgeti(L, -1, i);
                if (lua_type(L, -1) == LUA_TSTRING) {
                    size_t len = 0;
                    if (const char* s = lua_tolstring(L, -1, &len); s && len > 0) {
                        requested_ids.emplace(s, len);
                    }
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }

    lua_createtable(L, 0, 10);
    if (!iso || !hist) {
        lua_pushboolean(L, 0);
        lua_setfield(L, -2, "ok");
        lua_pushstring(L, "isolation or history service unavailable");
        lua_setfield(L, -2, "error");
        return 1;
    }

    const auto custom_song_ids_vec = iso->list_custom_st3_song_ids();
    std::set<std::string> allowed_ids(custom_song_ids_vec.begin(), custom_song_ids_vec.end());
    if (!requested_ids.empty()) {
        std::set<std::string> filtered;
        for (const auto& id : requested_ids) {
            if (allowed_ids.contains(id) && !iso->is_official_song(id)) {
                filtered.insert(id);
            }
        }
        allowed_ids = std::move(filtered);
    }

    const auto all_rows = iso->read_native_local_scores();
    std::vector<HistoryBestRecord> to_merge;
    std::set<std::string> matched_songs;
    for (const auto& r : all_rows) {
        if (!allowed_ids.contains(r.song_id) || iso->is_official_song(r.song_id)) continue;
        HistoryBestRecord rec{};
        rec.song_id = r.song_id;
        rec.difficulty = r.difficulty;
        rec.best_score = r.score;
        rec.best_grade = HistoryService::compute_grade(r.score);
        rec.best_lamp = HistoryService::parse_clear_lamp(native_clear_type_to_lamp_name(r.clear_type, r.score));
        rec.max_pure = r.max_pure;
        rec.pure = r.pure;
        rec.far = r.far;
        rec.lost = r.lost;
        rec.updated_epoch = r.date;
        to_merge.push_back(std::move(rec));
        matched_songs.insert(r.song_id);
    }

    size_t merged_count = 0;
    bool purged = false;
    std::string backup_path;
    std::string err_msg;

    if (!dry_run && !to_merge.empty()) {
        (void)hist->merge_best_records_batch(to_merge, &merged_count);
        if (purge_st3) {
            bool backup_ok = true;
            if (backup) {
                backup_ok = iso->backup_st3_database(&backup_path, &err_msg);
            }
            if (backup_ok) {
                std::vector<std::string> purge_ids(matched_songs.begin(), matched_songs.end());
                purged = iso->purge_custom_song_scores(purge_ids, &err_msg);
            }
        }
    }

    const bool ok = err_msg.empty();
    lua_pushboolean(L, ok ? 1 : 0);
    lua_setfield(L, -2, "ok");
    lua_pushboolean(L, dry_run ? 1 : 0);
    lua_setfield(L, -2, "dry_run");
    lua_pushinteger(L, static_cast<lua_Integer>(to_merge.size()));
    lua_setfield(L, -2, "matched_records");
    lua_pushinteger(L, static_cast<lua_Integer>(matched_songs.size()));
    lua_setfield(L, -2, "matched_songs");
    lua_pushinteger(L, static_cast<lua_Integer>(merged_count));
    lua_setfield(L, -2, "merged_records");
    lua_pushboolean(L, purged ? 1 : 0);
    lua_setfield(L, -2, "purged");
    if (!backup_path.empty()) {
        lua_pushlstring(L, backup_path.data(), backup_path.size());
        lua_setfield(L, -2, "backup_path");
    }
    if (!err_msg.empty()) {
        lua_pushlstring(L, err_msg.data(), err_msg.size());
        lua_setfield(L, -2, "error");
    }
    lua_createtable(L, static_cast<int>(matched_songs.size()), 0);
    lua_Integer idx = 1;
    for (const auto& sid : matched_songs) {
        lua_pushlstring(L, sid.data(), sid.size());
        lua_rawseti(L, -2, idx++);
    }
    lua_setfield(L, -2, "song_ids");
    return 1;
}

#include "generated/idl_history_lua_bind.generated.hpp"

namespace lua_bind {

void push_completed_run_table(lua_State* L, const CompletedRunRecord& r) {
    encode_completed_run(L, r);
}

void register_history(ILuaBindingRegistrar& reg) {
    idl_register_history(reg);
}

void register_profile(ILuaBindingRegistrar& reg) {
    idl_register_profile(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
