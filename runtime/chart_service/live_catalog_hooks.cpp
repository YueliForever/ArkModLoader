#include "chart_service/live_catalog_internal.hpp"
#include "host/generated/ark_live_catalog_api.generated.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

#include "ark/core/trampoline_slot_pool.hpp"
#include "cocos312/game_string.hpp"
#include "game/catalog_tree_adapter.hpp"
#include "game/platform_bindings.hpp"
#include "game/targets.hpp"

namespace ark::runtime {

namespace {

using bindings::GameStdString;
using bindings::GameStdStringBridge;
using bindings::HostPointerVector;
using bindings::LiveCatalogSignatures;
using ListRow = LiveCatalogService::ListRow;

struct RowVector {
    ListRow* begin = nullptr;
    ListRow* end = nullptr;
    ListRow* capacity = nullptr;
};

static_assert(sizeof(ListRow) == 16, "Native SongListLayer row must be 16 bytes");

void write_c_string(const std::string& src, char* dst, size_t cap) {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

using GetStringFn     = GameStdString (*)(const void* self, const GameStdString* path);
using AffPathFn       = GameStdString (*)(void* song, uint32_t rc);
using PackImagePathFn = GameStdString (*)(void* pack);
using PackSongsFn     = HostPointerVector (*)(void* catalog, const GameStdString* pack_id, int32_t rc, bool children);
using PackClickFn     = void (*)(void* callback);
using JacketPathFn    = GameStdString (*)(void* song, uint32_t rc, bool small_img, bool check);
using AudioPathFn     = GameStdString (*)(void* song, uint32_t rc, bool preview);
using DifficultyFn    = void* (*)(void* song, uint32_t rc);
using UnlockedFn      = bool (*)(void* obj);
using PackOwnedFn     = bool (*)(void* self, const void* pack_id_str);
using PackOwnedPtrFn  = bool (*)(void* self, const void* pack_ptr);
using SongOwnedFn     = bool (*)(void* self, const void* song_ptr);
using FavoriteClickFn = uintptr_t (*)(void* closure, long double pass);
using CellUpdateFn    = void (*)(void* cell, void* song, int32_t rc, int32_t a3, int32_t a4);
using ListUpdateFn    = void (*)(void* self, void* songs, uint32_t rc, int32_t filter,
                                 uint32_t group, uint32_t sort, void* tags, int32_t special,
                                 void* pack, void* query, bool flag, int32_t order);
using ListDestroyFn   = void (*)(void* self);
using SongDownloadStatusFn = int32_t (*)(void* song, uint32_t rc, bool pack_wide, bool allow_update);

const std::string*& tls_songlist_override() noexcept {
    static thread_local const std::string* ptr = nullptr;
    return ptr;
}

const std::string*& tls_packlist_override() noexcept {
    static thread_local const std::string* ptr = nullptr;
    return ptr;
}

struct GetStringTag {
    using Service = LiveCatalogService;
    static GameStdString invoke(LiveCatalogService*, GetStringFn next,
                                const void* self, const GameStdString* path) {
        if (path) {
            const auto sv = path->view();
            const auto* override_text = sv == "songs/songlist" ? tls_songlist_override()
                                      : sv == "songs/packlist" ? tls_packlist_override() : nullptr;
            if (override_text) {
                GameStdString out{};
                if (GameStdStringBridge::init_from_view(&out, *override_text)) return out;
            }
        }
        if (next) return next(self, path);
        return {};
    }
};

struct AffPathTag {
    using Service = LiveCatalogService;
    static GameStdString invoke(LiveCatalogService* svc, AffPathFn next, void* song, uint32_t rc) {
        if (svc) {
            std::string custom_path;
            if (svc->handle_aff_path(song, rc, &custom_path)) {
                GameStdString out{};
                std::memset(&out, 0, sizeof(out));
                if (GameStdStringBridge::init_from_view(&out, custom_path)) return out;
            }
        }
        if (next) return next(song, rc);
        GameStdString empty{};
        std::memset(&empty, 0, sizeof(empty));
        return empty;
    }
};

struct PackImagePathTag {
    using Service = LiveCatalogService;
    static GameStdString invoke(LiveCatalogService* svc, PackImagePathFn next, void* pack) {
        if (svc) {
            std::string path;
            GameStdString result{};
            if (svc->handle_pack_image_path(pack, &path) &&
                GameStdStringBridge::init_from_view(&result, path)) return result;
        }
        return next ? next(pack) : GameStdString{};
    }
};

thread_local bool probing_pack_click = false;

struct PackClickTag {
    using Service = LiveCatalogService;
    static void invoke(LiveCatalogService* svc, PackClickFn next, void* callback) {
        if (svc) svc->handle_pack_click();
        if (!next) return;
        struct Scope {
            bool previous = std::exchange(probing_pack_click, true);
            ~Scope() { probing_pack_click = previous; }
        } scope;
        next(callback);
    }
};

struct PackSongsTag {
    using Service = LiveCatalogService;
    static HostPointerVector invoke(LiveCatalogService* svc, PackSongsFn next, void* catalog,
                                const GameStdString* pack, int32_t rc, bool children) {
        if (!next) return {};
        auto result = next(catalog, pack, rc, children);
        if (!probing_pack_click || !svc || !pack || rc != 0 || !children ||
            result.begin || !svc->is_registered_custom_pack(pack->view())) return result;
        for (const auto difficulty : {2, 3, 4, 1}) {
            result = next(catalog, pack, difficulty, children);
            if (result.begin) break;
        }
        return result;
    }
};

struct JacketPathTag {
    using Service = LiveCatalogService;
    static GameStdString invoke(LiveCatalogService* svc, JacketPathFn next,
                                void* song, uint32_t rc, bool small_img, bool check) {
        if (svc) {
            std::string custom_path;
            if (svc->handle_jacket_path(song, rc, small_img, &custom_path)) {
                GameStdString out{};
                std::memset(&out, 0, sizeof(out));
                if (GameStdStringBridge::init_from_view(&out, custom_path)) return out;
            }
        }
        if (next) return next(song, rc, small_img, check);
        GameStdString empty{};
        std::memset(&empty, 0, sizeof(empty));
        return empty;
    }
};

struct AudioPathTag {
    using Service = LiveCatalogService;
    static GameStdString invoke(LiveCatalogService* svc, AudioPathFn next,
                                void* song, uint32_t rc, bool preview) {
        if (svc) {
            std::string custom_path;
            if (svc->handle_audio_path(song, rc, preview, &custom_path)) {
                GameStdString out{};
                std::memset(&out, 0, sizeof(out));
                if (GameStdStringBridge::init_from_view(&out, custom_path)) return out;
            }
        }
        if (next) return next(song, rc, preview);
        GameStdString empty{};
        std::memset(&empty, 0, sizeof(empty));
        return empty;
    }
};

struct DifficultyTag {
    using Service = LiveCatalogService;
    static void* invoke(LiveCatalogService* svc, DifficultyFn next, void* song, uint32_t rc) {
        if (svc) {
            void* custom_diff = nullptr;
            if (svc->handle_difficulty(song, rc, &custom_diff)) return custom_diff;
        }
        return next ? next(song, rc) : nullptr;
    }
};

struct DiffUnlockedTag {
    using Service = LiveCatalogService;
    static bool invoke(LiveCatalogService* svc, UnlockedFn next, void* diff) {
        if (svc && svc->handle_diff_unlocked(diff)) return true;
        return next ? next(diff) : false;
    }
};

struct SongUnlockedTag {
    using Service = LiveCatalogService;
    static bool invoke(LiveCatalogService* svc, UnlockedFn next, void* song) {
        if (svc && svc->handle_song_unlocked(song)) return true;
        return next ? next(song) : false;
    }
};

struct SongDownloadStatusTag {
    using Service = LiveCatalogService;
    static int32_t invoke(LiveCatalogService* svc, SongDownloadStatusFn next,
                          void* song, uint32_t rc, bool pack_wide, bool allow_update) {
        if (svc && svc->handle_song_download_status(song)) return 0;
        return next ? next(song, rc, pack_wide, allow_update) : 0;
    }
};

struct PackOwnedTag {
    using Service = LiveCatalogService;
    static bool invoke(LiveCatalogService* svc, PackOwnedFn next,
                       void* self, const void* pack_id_str) {
        if (svc && svc->handle_pack_unlocked(pack_id_str)) return true;
        return next ? next(self, pack_id_str) : false;
    }
};

struct PackOwnedPtrTag {
    using Service = LiveCatalogService;
    static bool invoke(LiveCatalogService* svc, PackOwnedPtrFn next,
                       void* self, const void* pack_ptr) {
        if (svc && svc->handle_pack_ptr_unlocked(pack_ptr)) return true;
        return next ? next(self, pack_ptr) : false;
    }
};

struct SongOwnedTag {
    using Service = LiveCatalogService;
    static bool invoke(LiveCatalogService* svc, SongOwnedFn next,
                       void* self, const void* song_ptr) {
        if (svc && svc->handle_song_owned(song_ptr)) return true;
        return next ? next(self, song_ptr) : false;
    }
};

struct FavoriteClickTag {
    using Service = LiveCatalogService;
    static uintptr_t invoke(LiveCatalogService* svc, FavoriteClickFn next, void* closure, long double pass) {
        if (svc && svc->handle_favorite_click(closure)) return 0;
        return next ? next(closure, pass) : 0;
    }
};

struct CellUpdateTag {
    using Service = LiveCatalogService;
    static void invoke(LiveCatalogService* svc, CellUpdateFn next,
                       void* cell, void* song, int32_t rc, int32_t a3, int32_t a4) {
        if (next) next(cell, song, rc, a3, a4);
        if (svc) svc->handle_cell_update_post(cell, song, rc);
    }
};

struct ListUpdateTag {
    using Service = LiveCatalogService;
    static void invoke(LiveCatalogService* svc, ListUpdateFn next,
                       void* self, void* songs, uint32_t rc, int32_t filter,
                       uint32_t group, uint32_t sort, void* tags, int32_t special,
                       void* pack, void* query, bool flag, int32_t order) {
        const uint64_t view_epoch = svc ? svc->handle_list_update_pre(self) : 0;
        std::vector<ListRow> clamped_rows;
        RowVector clamped_vec{};
        void* effective_songs = songs;
        if (svc && view_epoch != 0 && svc->clamp_list_rows_to_cell_pool(self, songs, clamped_rows)) {
            if (!clamped_rows.empty()) {
                clamped_vec.begin = clamped_rows.data();
                clamped_vec.end = clamped_rows.data() + clamped_rows.size();
                clamped_vec.capacity = clamped_rows.data() + clamped_rows.size();
            }
            effective_songs = &clamped_vec;
        }
        if (next) next(self, effective_songs, rc, filter, group, sort, tags, special, pack, query, flag, order);
        if (svc && view_epoch != 0) {
            svc->handle_list_update_post(self, effective_songs, rc, filter, group, sort, special, pack, flag, order,
                                         view_epoch);
        }
    }
};

struct ListDestroyTag {
    using Service = LiveCatalogService;
    static void invoke(LiveCatalogService* svc, ListDestroyFn next, void* self) {
        if (svc) svc->handle_list_destroy(self);
        if (next) next(self);
    }
};

using GetStringPool     = core::TrampolineSlotPool<GetStringTag, GameStdString(const void*, const GameStdString*), 8>;
using AffPathPool       = core::TrampolineSlotPool<AffPathTag, GameStdString(void*, uint32_t), 8>;
using PackImagePathPool = core::TrampolineSlotPool<PackImagePathTag, GameStdString(void*), 8>;
using PackSongsPool     = core::TrampolineSlotPool<PackSongsTag, HostPointerVector(void*, const GameStdString*, int32_t, bool), 8>;
using PackClickPool     = core::TrampolineSlotPool<PackClickTag, void(void*), 8>;
using JacketPathPool    = core::TrampolineSlotPool<JacketPathTag, GameStdString(void*, uint32_t, bool, bool), 8>;
using AudioPathPool     = core::TrampolineSlotPool<AudioPathTag, GameStdString(void*, uint32_t, bool), 8>;
using DifficultyPool    = core::TrampolineSlotPool<DifficultyTag, void*(void*, uint32_t), 8>;
using DiffUnlockedPool  = core::TrampolineSlotPool<DiffUnlockedTag, bool(void*), 8>;
using SongUnlockedPool  = core::TrampolineSlotPool<SongUnlockedTag, bool(void*), 8>;
using SongDownloadStatusPool =
    core::TrampolineSlotPool<SongDownloadStatusTag, int32_t(void*, uint32_t, bool, bool), 8>;
using PackOwnedPool     = core::TrampolineSlotPool<PackOwnedTag, bool(void*, const void*), 8>;
using PackOwnedPtrPool  = core::TrampolineSlotPool<PackOwnedPtrTag, bool(void*, const void*), 8>;
using SongOwnedPool     = core::TrampolineSlotPool<SongOwnedTag, bool(void*, const void*), 8>;
using FavoriteClickPool = core::TrampolineSlotPool<FavoriteClickTag, uintptr_t(void*, long double), 8>;
using CellUpdatePool    = core::TrampolineSlotPool<CellUpdateTag, void(void*, void*, int32_t, int32_t, int32_t), 8>;
using ListUpdatePool    = core::TrampolineSlotPool<ListUpdateTag,
                                                   void(void*, void*, uint32_t, int32_t, uint32_t, uint32_t,
                                                        void*, int32_t, void*, void*, bool, int32_t), 8>;
using ListDestroyPool   = core::TrampolineSlotPool<ListDestroyTag, void(void*), 8>;

/* C-ABI static dispatch trampolines */
void capi_get_status(ArkLiveCatalogStatus* out_status) {
    if (!out_status) return;
    std::memset(out_status, 0, sizeof(*out_status));
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc) return;
    const auto s = svc->status();
    out_status->hooks_installed = s.hooks_installed ? 1 : 0;
    out_status->file_utils_hooked = s.file_utils_hooked ? 1 : 0;
    out_status->catalogue_ready = s.catalogue_ready ? 1 : 0;
    out_status->has_active_list_view = s.has_active_list_view ? 1 : 0;
    out_status->active_custom_songs = s.active_custom_songs;
    out_status->active_custom_packs = s.active_custom_packs;
    out_status->live_song_count = s.live_song_count;
    out_status->live_pack_count = s.live_pack_count;
    out_status->retired_index_bytes = s.retired_index_bytes;
    out_status->collision_count = s.collision_count;
}

int32_t capi_hot_register_pack(const char* owner_mod_id,
                               const ArkLivePackSpec* spec,
                               char* out_err,
                               size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !spec || !spec->pack_id || !spec->pack_json) {
        write_c_string("invalid live pack spec", out_err, out_err_cap);
        return 0;
    }
    LivePackSpec cpp_spec;
    cpp_spec.owner_mod_id = owner_mod_id ? owner_mod_id : "";
    cpp_spec.pack_id = spec->pack_id;
    cpp_spec.pack_json = spec->pack_json;
    if (spec->after_pack_id) cpp_spec.after_pack_id = spec->after_pack_id;
    if (spec->before_pack_id) cpp_spec.before_pack_id = spec->before_pack_id;
    std::string err;
    const bool ok = svc->hot_register_pack(cpp_spec, &err);
    if (!ok) write_c_string(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_hot_register_song(const char* owner_mod_id,
                               const ArkLiveSongSpec* spec,
                               char* out_err,
                               size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !spec || !spec->song_id || !spec->pack_id || !spec->song_json) {
        write_c_string("invalid live song spec", out_err, out_err_cap);
        return 0;
    }
    LiveSongSpec cpp_spec;
    cpp_spec.owner_mod_id = owner_mod_id ? owner_mod_id : "";
    cpp_spec.song_id = spec->song_id;
    cpp_spec.pack_id = spec->pack_id;
    cpp_spec.song_json = spec->song_json;
    if (spec->directory) cpp_spec.directory = spec->directory;
    if (spec->aff_filename) cpp_spec.aff_filename = spec->aff_filename;
    if (spec->jacket_filename) cpp_spec.jacket_filename = spec->jacket_filename;
    if (spec->small_jacket_filename) cpp_spec.small_jacket_filename = spec->small_jacket_filename;
    if (spec->audio_filename) cpp_spec.audio_filename = spec->audio_filename;
    if (spec->background_filename) cpp_spec.background_filename = spec->background_filename;
    if (spec->revision) cpp_spec.revision = spec->revision;
    cpp_spec.rating_class = spec->rating_class;
    cpp_spec.declared_class_mask = spec->declared_class_mask;
    std::string err;
    const bool ok = svc->hot_register_song(cpp_spec, &err);
    if (!ok) write_c_string(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_hot_unregister_song(const char* song_id, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !song_id) {
        write_c_string("invalid song_id", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->hot_unregister_song(song_id, &err);
    if (!ok) write_c_string(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_refresh_song_list(void) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    return (svc && svc->refresh_song_list()) ? 1 : 0;
}

size_t capi_check_and_purge_collisions(const char* const* candidate_ids,
                                       size_t count,
                                       char* out_summary,
                                       size_t out_summary_cap) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc) return 0;
    std::vector<std::string> ids;
    ids.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        if (candidate_ids && candidate_ids[i] && candidate_ids[i][0] != '\0') {
            ids.emplace_back(candidate_ids[i]);
        }
    }
    const auto report = svc->check_and_purge_collisions(ids);
    write_c_string(report.summary, out_summary, out_summary_cap);
    return report.collided_ids.size();
}

uint64_t capi_on_custom_favorite_click(const char* owner_mod_id,
                                       ArkCustomFavoriteClickFn cb,
                                       void* user_data,
                                       int32_t priority) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !cb) return 0;
    return svc->on_custom_favorite_click(
        owner_mod_id ? owner_mod_id : "",
        [cb, user_data](const std::string& song_id, const std::string& pack_id, void* cell, bool active) {
            return cb(song_id.c_str(), pack_id.c_str(), cell, active ? 1 : 0, user_data) != 0;
        },
        priority);
}

int32_t capi_unregister_favorite_click(uint64_t handle) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    return (svc && svc->unregister_favorite_click(handle)) ? 1 : 0;
}

uint64_t capi_on_custom_cell_update(const char* owner_mod_id,
                                    ArkCustomCellUpdateFn cb,
                                    void* user_data,
                                    int32_t priority) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !cb) return 0;
    return svc->on_custom_cell_update(
        owner_mod_id ? owner_mod_id : "",
        [cb, user_data](const std::string& song_id, int32_t rc, void* cell) {
            cb(song_id.c_str(), rc, cell, user_data);
        },
        priority);
}

int32_t capi_unregister_cell_update(uint64_t handle) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    return (svc && svc->unregister_cell_update(handle)) ? 1 : 0;
}

uint64_t capi_on_collision_notice(const char* owner_mod_id,
                                  ArkCollisionNoticeFn cb,
                                  void* user_data) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !cb) return 0;
    return svc->on_collision_notice(
        owner_mod_id ? owner_mod_id : "",
        [cb, user_data](const CollisionReport& rep) {
            std::vector<const char*> ptrs;
            ptrs.reserve(rep.collided_ids.size());
            for (const auto& s : rep.collided_ids) ptrs.push_back(s.c_str());
            cb(ptrs.empty() ? nullptr : ptrs.data(), ptrs.size(), rep.summary.c_str(), user_data);
        });
}

int32_t capi_unregister_collision_notice(uint64_t handle) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    return (svc && svc->unregister_collision_notice(handle)) ? 1 : 0;
}

void capi_unregister_mod(const char* owner_mod_id) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (svc && owner_mod_id) svc->unregister_mod(owner_mod_id);
}

size_t capi_hot_register_songs_batch(const char* owner_mod_id,
                                     const ArkLiveSongSpec* specs,
                                     size_t count,
                                     char* out_first_err,
                                     size_t out_first_err_cap) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !specs || count == 0) return 0;
    std::vector<LiveSongSpec> cpp_specs;
    cpp_specs.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const auto& s = specs[i];
        LiveSongSpec item;
        item.owner_mod_id = owner_mod_id ? owner_mod_id : "";
        if (s.song_id) item.song_id = s.song_id;
        if (s.pack_id) item.pack_id = s.pack_id;
        if (s.song_json) item.song_json = s.song_json;
        if (s.directory) item.directory = s.directory;
        if (s.aff_filename) item.aff_filename = s.aff_filename;
        if (s.jacket_filename) item.jacket_filename = s.jacket_filename;
        if (s.small_jacket_filename) item.small_jacket_filename = s.small_jacket_filename;
        if (s.audio_filename) item.audio_filename = s.audio_filename;
        if (s.background_filename) item.background_filename = s.background_filename;
        if (s.revision) item.revision = s.revision;
        item.rating_class = s.rating_class;
        item.declared_class_mask = s.declared_class_mask;
        cpp_specs.push_back(std::move(item));
    }
    const auto res = svc->hot_register_songs(cpp_specs);
    if (!res.failed.empty() && out_first_err && out_first_err_cap > 0) {
        write_c_string(res.failed.front().first + ": " + res.failed.front().second,
                       out_first_err, out_first_err_cap);
    }
    return res.succeeded_ids.size();
}

size_t capi_hot_unregister_songs_batch(const char* const* song_ids,
                                       size_t count,
                                       char* out_first_err,
                                       size_t out_first_err_cap) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !song_ids || count == 0) return 0;
    std::vector<std::string> ids;
    ids.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        if (song_ids[i] && song_ids[i][0] != '\0') ids.emplace_back(song_ids[i]);
    }
    const auto res = svc->hot_unregister_songs(ids);
    if (!res.failed.empty() && out_first_err && out_first_err_cap > 0) {
        write_c_string(res.failed.front().first + ": " + res.failed.front().second,
                       out_first_err, out_first_err_cap);
    }
    return res.succeeded_ids.size();
}

int32_t capi_hot_unregister_pack(const char* owner_mod_id,
                                 const char* pack_id,
                                 int32_t cascade_songs,
                                 char* out_err,
                                 size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !pack_id) {
        write_c_string("invalid pack_id", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->hot_unregister_pack(owner_mod_id ? owner_mod_id : "", pack_id,
                                             cascade_songs != 0, &err);
    if (!ok) write_c_string(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_hot_update_pack(const char* owner_mod_id,
                             const ArkLivePackSpec* spec,
                             const char* cover_path,
                             const char* custom_category,
                             char* out_err,
                             size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !spec || !spec->pack_id) {
        write_c_string("invalid pack update spec", out_err, out_err_cap);
        return 0;
    }
    LivePackUpdateSpec patch;
    patch.owner_mod_id = owner_mod_id ? owner_mod_id : "";
    patch.pack_id = spec->pack_id;
    if (spec->pack_json) patch.pack_json = spec->pack_json;
    if (spec->after_pack_id) patch.after_pack_id = spec->after_pack_id;
    if (spec->before_pack_id) patch.before_pack_id = spec->before_pack_id;
    if (cover_path) patch.cover_path = cover_path;
    if (custom_category) patch.custom_category = std::string(custom_category);
    std::string err;
    const bool ok = svc->hot_update_pack(patch, &err);
    if (!ok) write_c_string(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_move_custom_song(const char* owner_mod_id,
                              const char* song_id,
                              const char* target_pack_id,
                              char* out_err,
                              size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !song_id || !target_pack_id) {
        write_c_string("invalid song_id or target_pack_id", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->move_custom_song(owner_mod_id ? owner_mod_id : "", song_id, target_pack_id, &err);
    if (!ok) write_c_string(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_set_pack_cover(const char* owner_mod_id,
                            const char* pack_id,
                            const char* host_image_path,
                            char* out_err,
                            size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !pack_id || !host_image_path) {
        write_c_string("invalid pack_id or host_image_path", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->set_pack_cover(owner_mod_id ? owner_mod_id : "", pack_id, host_image_path, &err);
    if (!ok) write_c_string(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

void fill_c_resolved_song(const ResolvedSongSnapshot& src, ArkResolvedSong* dst) noexcept {
    if (!dst) return;
    const uint32_t sz = dst->struct_size;
    std::memset(dst, 0, sizeof(*dst));
    dst->struct_size = sz ? sz : static_cast<uint32_t>(sizeof(ArkResolvedSong));
    dst->found = src.found ? 1 : 0;
    dst->catalog_revision = src.catalog_revision;
    dst->asset_epoch = src.asset_epoch;
    dst->origin = static_cast<uint32_t>(src.origin);
    dst->native_state = static_cast<uint32_t>(src.native_state);
    dst->playable = src.playable ? 1 : 0;
    dst->deactivated = src.deactivated ? 1 : 0;
    dst->difficulty = src.difficulty;
    dst->rating_class = src.rating_class;
    dst->declared_class_mask = src.declared_class_mask;
    dst->pinned_count = src.pinned_count;
    write_c_string(src.song_id, dst->song_id, sizeof(dst->song_id));
    write_c_string(src.provider_mod_id, dst->provider_mod_id, sizeof(dst->provider_mod_id));
    write_c_string(src.pack_id, dst->pack_id, sizeof(dst->pack_id));
    write_c_string(src.asset_revision, dst->asset_revision, sizeof(dst->asset_revision));
    write_c_string(src.content_digest, dst->content_digest, sizeof(dst->content_digest));
    write_c_string(src.directory, dst->directory, sizeof(dst->directory));
    write_c_string(src.aff_path, dst->aff_path, sizeof(dst->aff_path));
    write_c_string(src.audio_path, dst->audio_path, sizeof(dst->audio_path));
    write_c_string(src.preview_audio_path, dst->preview_audio_path, sizeof(dst->preview_audio_path));
    write_c_string(src.jacket_path, dst->jacket_path, sizeof(dst->jacket_path));
    write_c_string(src.small_jacket_path, dst->small_jacket_path, sizeof(dst->small_jacket_path));
    write_c_string(src.background_path, dst->background_path, sizeof(dst->background_path));
    write_c_string(src.native_diagnostic, dst->native_diagnostic, sizeof(dst->native_diagnostic));
}

void fill_c_publish_receipt(const CatalogPublishReceipt& src, ArkCatalogPublishReceipt* dst) noexcept {
    if (!dst) return;
    const uint32_t sz = dst->struct_size;
    std::memset(dst, 0, sizeof(*dst));
    dst->struct_size = sz ? sz : static_cast<uint32_t>(sizeof(ArkCatalogPublishReceipt));
    dst->stage = static_cast<uint32_t>(src.stage);
    dst->receipt_id = src.receipt_id;
    dst->previous_catalog_revision = src.previous_catalog_revision;
    dst->catalog_revision = src.catalog_revision;
    dst->native_state = static_cast<uint32_t>(src.native_state);
    dst->committed_count = src.committed_count;
    dst->idempotent_count = src.idempotent_count;
    dst->failed_count = src.failed_count;
    dst->native_pending_count = src.native_pending_count;
    dst->native_applied_count = src.native_applied_count;
    dst->native_failed_count = src.native_failed_count;
    dst->ok = src.ok ? 1 : 0;
    dst->playable = src.playable ? 1 : 0;
    dst->atomic_batch = src.atomic_batch ? 1 : 0;
    write_c_string(src.diagnostic_code, dst->diagnostic_code, sizeof(dst->diagnostic_code));
    write_c_string(src.error, dst->error, sizeof(dst->error));
}

uint64_t capi_get_catalog_revision() {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    return svc ? svc->catalog_revision() : 0;
}

int32_t capi_resolve_song_ref(const ArkSongRef* ref, ArkResolvedSong* out_resolved) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc) return ARK_CATALOG_ERR_UNAVAILABLE;
    if (!ref || ref->struct_size < sizeof(ArkSongRef) ||
        !out_resolved || out_resolved->struct_size < sizeof(ArkResolvedSong)) {
        return ARK_CATALOG_ERR_INVALID_ARG;
    }
    LogicalSongRef lref;
    lref.song_id = std::string(ref->song_id, strnlen(ref->song_id, sizeof(ref->song_id)));
    lref.provider_mod_id = std::string(ref->provider_mod_id, strnlen(ref->provider_mod_id, sizeof(ref->provider_mod_id)));
    lref.asset_revision = std::string(ref->asset_revision, strnlen(ref->asset_revision, sizeof(ref->asset_revision)));
    lref.difficulty = ref->difficulty;
    if (lref.song_id.empty()) return ARK_CATALOG_ERR_INVALID_ARG;
    const auto snap = svc->resolve_song_ref(lref);
    fill_c_resolved_song(snap, out_resolved);
    return snap.found ? ARK_CATALOG_OK : ARK_CATALOG_ERR_NOT_FOUND;
}

int32_t capi_publish_songs_batch_v2(const ArkCatalogPublishBatchRequest* req,
                                    ArkCatalogPublishReceipt* out_receipt) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc) return ARK_CATALOG_ERR_UNAVAILABLE;
    if (!req || req->struct_size < sizeof(ArkCatalogPublishBatchRequest)) {
        return ARK_CATALOG_ERR_INVALID_ARG;
    }
    if (out_receipt && out_receipt->struct_size < sizeof(ArkCatalogPublishReceipt)) {
        return ARK_CATALOG_ERR_INVALID_ARG;
    }
    if (req->spec_count > 0 && !req->specs) return ARK_CATALOG_ERR_INVALID_ARG;

    const std::string owner = req->owner_mod_id ? req->owner_mod_id : "";
    CatalogPublishOptions opts;
    opts.atomic_batch = (req->flags & ARK_CATALOG_PUBLISH_FLAG_ATOMIC) != 0;
    opts.verify_assets = (req->flags & ARK_CATALOG_PUBLISH_FLAG_VERIFY_ASSETS) != 0;
    opts.stage_files = (req->flags & ARK_CATALOG_PUBLISH_FLAG_STAGE_FILES) != 0;
    if (req->expected_catalog_revision != 0) {
        opts.expected_catalog_revision = req->expected_catalog_revision;
    }

    std::vector<LiveSongSpec> specs;
    specs.reserve(req->spec_count);
    for (size_t i = 0; i < req->spec_count; ++i) {
        const auto& s2 = req->specs[i];
        if (s2.struct_size < sizeof(ArkLiveSongSpecV2) || !s2.base) {
            return ARK_CATALOG_ERR_INVALID_ARG;
        }
        const auto& base = *s2.base;
        LiveSongSpec item;
        item.owner_mod_id = owner;
        if (base.song_id) item.song_id = base.song_id;
        if (base.pack_id) item.pack_id = base.pack_id;
        if (base.song_json) item.song_json = base.song_json;
        if (base.directory) item.directory = base.directory;
        if (base.aff_filename) item.aff_filename = base.aff_filename;
        if (base.jacket_filename) item.jacket_filename = base.jacket_filename;
        if (base.small_jacket_filename) item.small_jacket_filename = base.small_jacket_filename;
        if (base.audio_filename) item.audio_filename = base.audio_filename;
        if (base.background_filename) item.background_filename = base.background_filename;
        if (base.revision) item.revision = base.revision;
        item.rating_class = base.rating_class;
        item.declared_class_mask = base.declared_class_mask;
        if (s2.preview_audio_filename) item.preview_audio_filename = s2.preview_audio_filename;
        if (s2.bg_day_filename) item.bg_day_filename = s2.bg_day_filename;
        if (s2.bg_night_filename) item.bg_night_filename = s2.bg_night_filename;
        item.keep_local_scores = (s2.keep_local_scores != 0);
        specs.push_back(std::move(item));
    }

    const auto rec = svc->publish_songs_batch(owner, specs, opts);
    if (out_receipt) fill_c_publish_receipt(rec, out_receipt);

    if (!rec.ok) {
        if (rec.diagnostic_code == "official_id_collision") return ARK_CATALOG_ERR_COLLISION;
        if (rec.diagnostic_code == "expected_revision_mismatch") return ARK_CATALOG_ERR_STALE_REVISION;
        if (rec.diagnostic_code == "same_revision_content_mismatch" || rec.diagnostic_code == "owner_conflict") {
            return ARK_CATALOG_ERR_CONFLICT;
        }
        if (rec.diagnostic_code == "stage_failed") return ARK_CATALOG_ERR_STAGE_FAILED;
        if (rec.diagnostic_code == "native_failed") return ARK_CATALOG_ERR_NATIVE_FAILED;
        if (rec.diagnostic_code == "unauthorized_owner") return ARK_CATALOG_ERR_UNAUTHORIZED;
        return ARK_CATALOG_ERR_PREFLIGHT;
    }
    if (rec.idempotent_count > 0 && rec.committed_count == 0) return ARK_CATALOG_IDEMPOTENT;
    if (rec.native_state == CatalogNativeApplyState::Pending) return ARK_CATALOG_PENDING;
    return ARK_CATALOG_OK;
}

int32_t capi_get_publish_receipt(uint64_t receipt_id, ArkCatalogPublishReceipt* out_receipt) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc) return ARK_CATALOG_ERR_UNAVAILABLE;
    if (receipt_id == 0 || !out_receipt || out_receipt->struct_size < sizeof(ArkCatalogPublishReceipt)) {
        return ARK_CATALOG_ERR_INVALID_ARG;
    }
    const auto rec = svc->get_publish_receipt(receipt_id);
    if (!rec) return ARK_CATALOG_ERR_NOT_FOUND;
    fill_c_publish_receipt(*rec, out_receipt);
    return ARK_CATALOG_OK;
}

uint64_t capi_subscribe_catalog_changed(const char* owner_mod_id,
                                        ArkCatalogRevisionCallbackFn cb,
                                        void* user_data) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc || !cb) return 0;
    return svc->on_revision_changed(
        owner_mod_id ? owner_mod_id : "",
        [cb, user_data](const CatalogInvalidation& inv) {
            ArkCatalogRevisionEvent ev{};
            ev.struct_size = static_cast<uint32_t>(sizeof(ArkCatalogRevisionEvent));
            ev.catalog_revision = inv.revision;
            ev.song_count = static_cast<uint32_t>(inv.song_ids.size());
            ev.pack_count = static_cast<uint32_t>(inv.pack_ids.size());
            ev.metadata_changed = inv.metadata ? 1 : 0;
            ev.covers_changed = inv.covers ? 1 : 0;
            ev.assets_changed = inv.assets ? 1 : 0;
            ev.song_select_changed = inv.song_select ? 1 : 0;
            if (!inv.song_ids.empty()) {
                write_c_string(inv.song_ids.front(), ev.first_song_id, sizeof(ev.first_song_id));
                if (auto it = inv.song_asset_revisions.find(inv.song_ids.front());
                    it != inv.song_asset_revisions.end()) {
                    write_c_string(it->second, ev.first_asset_revision, sizeof(ev.first_asset_revision));
                }
            }
            cb(&ev, user_data);
        });
}

int32_t capi_unsubscribe_catalog_changed(uint64_t handle) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc) return ARK_CATALOG_ERR_UNAVAILABLE;
    if (handle == 0) return ARK_CATALOG_ERR_INVALID_ARG;
    return svc->unregister_revision_changed(handle) ? ARK_CATALOG_OK : ARK_CATALOG_ERR_NOT_FOUND;
}

int32_t capi_pin_song_snapshot(const ArkSongPinRequest* req,
                               uint64_t* out_pin_handle,
                               ArkResolvedSong* out_resolved) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc) return ARK_CATALOG_ERR_UNAVAILABLE;
    if (!req || req->struct_size < sizeof(ArkSongPinRequest) || !out_pin_handle) {
        return ARK_CATALOG_ERR_INVALID_ARG;
    }
    if (out_resolved && out_resolved->struct_size < sizeof(ArkResolvedSong)) {
        return ARK_CATALOG_ERR_INVALID_ARG;
    }
    SongSnapshotPinRequest pin_req;
    pin_req.owner_mod_id = std::string(req->owner_mod_id, strnlen(req->owner_mod_id, sizeof(req->owner_mod_id)));
    pin_req.song_id = std::string(req->song_id, strnlen(req->song_id, sizeof(req->song_id)));
    pin_req.difficulty = req->difficulty;
    pin_req.run_id = req->run_id;
    pin_req.scene_generation = req->scene_generation;
    pin_req.chart_revision = req->chart_revision;
    if (pin_req.song_id.empty()) return ARK_CATALOG_ERR_INVALID_ARG;

    ResolvedSongSnapshot snap;
    const uint64_t handle = svc->pin_song_snapshot(pin_req, &snap);
    if (handle == 0) return ARK_CATALOG_ERR_NOT_FOUND;
    *out_pin_handle = handle;
    if (out_resolved) fill_c_resolved_song(snap, out_resolved);
    return ARK_CATALOG_OK;
}

int32_t capi_release_song_snapshot(uint64_t pin_handle) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc) return ARK_CATALOG_ERR_UNAVAILABLE;
    if (pin_handle == 0) return ARK_CATALOG_ERR_INVALID_ARG;
    return svc->release_song_snapshot(pin_handle) ? ARK_CATALOG_OK : ARK_CATALOG_ERR_NOT_FOUND;
}

int32_t capi_reclaim_retired_resources(ArkCatalogReclaimReport* out_report) {
    auto* svc = core::ServiceInstanceSlot<LiveCatalogService>::get();
    if (!svc) return ARK_CATALOG_ERR_UNAVAILABLE;
    if (out_report && out_report->struct_size < sizeof(ArkCatalogReclaimReport)) {
        return ARK_CATALOG_ERR_INVALID_ARG;
    }
    const auto rep = svc->reclaim_retired_resources();
    if (out_report) {
        const uint32_t sz = out_report->struct_size;
        std::memset(out_report, 0, sizeof(*out_report));
        out_report->struct_size = sz;
        out_report->reclaimed_snapshots = rep.reclaimed_snapshots;
        out_report->reclaimed_dirs = rep.reclaimed_dirs;
        out_report->reclaimed_index_buffers = rep.reclaimed_index_buffers;
        out_report->deferred_pinned_snapshots = rep.deferred_pinned_snapshots;
        out_report->reclaimed_index_bytes = rep.reclaimed_index_bytes;
        out_report->remaining_retired_index_bytes = rep.remaining_retired_index_bytes;
    }
    return ARK_CATALOG_OK;
}

} // namespace

struct LiveCatalogService::DetourSlots {
    GetStringPool::Lease get_string;
    AffPathPool::Lease aff_path;
    PackImagePathPool::Lease pack_image_path;
    PackSongsPool::Lease pack_songs;
    PackClickPool::Lease pack_click;
    JacketPathPool::Lease jacket_path;
    AudioPathPool::Lease audio_path;
    DifficultyPool::Lease difficulty;
    DiffUnlockedPool::Lease diff_unlocked;
    SongUnlockedPool::Lease song_unlocked;
    SongDownloadStatusPool::Lease song_download_status;
    PackOwnedPool::Lease pack_owned;
    PackOwnedPtrPool::Lease pack_owned_ptr;
    SongOwnedPool::Lease song_owned;
    FavoriteClickPool::Lease favorite_click;
    CellUpdatePool::Lease cell_update;
    ListUpdatePool::Lease list_update;
    ListDestroyPool::Lease list_destroy;
    core::ServiceInstanceSlot<LiveCatalogService>::Guard bus_guard;

    void release_hooks() {
        get_string.release();
        aff_path.release();
        pack_image_path.release();
        pack_songs.release();
        pack_click.release();
        jacket_path.release();
        audio_path.release();
        difficulty.release();
        diff_unlocked.release();
        song_unlocked.release();
        song_download_status.release();
        pack_owned.release();
        pack_owned_ptr.release();
        song_owned.release();
        favorite_click.release();
        cell_update.release();
        list_update.release();
        list_destroy.release();
    }
};


LiveCatalogService::LiveCatalogService(core::VirtualFileSystem* vfs,
                                       ICatalogPort* catalog,
                                       ICustomChartPort* custom_charts,
                                       ISandboxIsolationPort* online_isolator,
                                       core::ILogger* logger,
                                       MainThreadDispatcher* main_thread)
    : vfs_(vfs),
      catalog_(catalog),
      custom_charts_(custom_charts),
      online_isolator_(online_isolator),
      logger_(logger),
      main_thread_(main_thread),
      alive_(std::make_shared<std::atomic<bool>>(true)),
      slots_(std::make_unique<DetourSlots>()) {
    static std::atomic<uint64_t> s_live_catalog_seq{1};
    dispatcher_owner_ = "ark:live_catalog#" +
                        std::to_string(s_live_catalog_seq.fetch_add(1, std::memory_order_relaxed));
    c_api_ = idl::make_ArkLiveCatalogAPI(
        &capi_get_status,
        &capi_hot_register_pack,
        &capi_hot_register_song,
        &capi_hot_unregister_song,
        &capi_refresh_song_list,
        &capi_check_and_purge_collisions,
        &capi_on_custom_favorite_click,
        &capi_unregister_favorite_click,
        &capi_on_custom_cell_update,
        &capi_unregister_cell_update,
        &capi_on_collision_notice,
        &capi_unregister_collision_notice,
        &capi_unregister_mod,
        &capi_hot_register_songs_batch,
        &capi_hot_unregister_songs_batch,
        &capi_hot_unregister_pack,
        &capi_hot_update_pack,
        &capi_move_custom_song,
        &capi_set_pack_cover,
        &capi_get_catalog_revision,
        &capi_resolve_song_ref,
        &capi_publish_songs_batch_v2,
        &capi_get_publish_receipt,
        &capi_subscribe_catalog_changed,
        &capi_unsubscribe_catalog_changed,
        &capi_pin_song_snapshot,
        &capi_release_song_snapshot,
        &capi_reclaim_retired_resources);
}

LiveCatalogService::~LiveCatalogService() {
    alive_->store(false, std::memory_order_release);
    bind_main_thread(nullptr);
    uninstall();
}

void LiveCatalogService::bind_main_thread(MainThreadDispatcher* main_thread) noexcept {
    if (auto* prev = main_thread_.exchange(main_thread, std::memory_order_acq_rel);
        prev && prev != main_thread) {
        prev->retire_requests(dispatcher_owner_);
        prev->cancel_for_owner(dispatcher_owner_);
        std::lock_guard lock(data_mutex_);
        for (const auto& entry : restore_queue_) {
            if (entry.batch && !entry.batch->request.terminal()) {
                entry.batch->request.finish(RequestPhase::Unconfirmed, "Catalogue dispatcher detached");
            }
        }
    }
}

void LiveCatalogService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "LiveCatalog", msg);
}

bool LiveCatalogService::export_to_mod_bus(core::ModBus& bus) {
    if (mod_bus_ && mod_bus_ != &bus) return false;
    slots_->bus_guard.bind(this);
    if (!idl::export_api(bus, c_api_)) {
        if (!mod_bus_ && !registry_) slots_->bus_guard.reset();
        return false;
    }
    mod_bus_ = &bus;
    return true;
}

bool LiveCatalogService::install(const core::IBinaryImage& image,
                                 const core::RttiResolver& rtti,
                                 core::NativeHookRegistry& registry) {
    if (hooks_installed_) return true;

    registry_ = &registry;
    bindings_.set_from_image(image);
    host_base_ = bindings::has_baseline_game_layout(image) ? image.base_address() : 0;
    slots_->bus_guard.bind(this);

    if (host_base_ == 0) {
        log(ARK_LOG_WARN, "No supported native catalogue layout; running in simulation mode");
        return false;
    }

    core::SignatureResolver sigs(image);
    if (auto op_new = sigs.verify_entry(bindings::GameplayRewindSignatures::kOperatorNewPlt)) {
        host_operator_new_ = reinterpret_cast<void* (*)(size_t)>(*op_new);
    }

    /* 1. Chain the FileUtils text reader. */
    if (!file_utils_hooked_) {
        if (const auto* fu_cls = bindings::PlatformBindings(image).find_file_utils(rtti)) {
            if (auto slot_va = fu_cls->slot_vaddr(bindings_.get().file_utils.get_string_from_file_slot)) {
                slots_->get_string = GetStringPool::acquire(this);
                if (slots_->get_string) {
                    void** slot = reinterpret_cast<void**>(*slot_va);
                    ArkHookResult res{};
                    if (registry.hook_vtable_slot("ark:live_catalog",
                                                  slot,
                                                  slots_->get_string.fn_ptr(),
                                                  /*priority=*/50,
                                                  &res, slots_->get_string.next_slot_sink())) {
                        hook_handles_.push_back(res.handle);
                        file_utils_hooked_ = true;
                    } else {
                        slots_->get_string.release();
                    }
                }
            }
        }
    }

    /* 2. Verify required direct-call parser / tree helper signatures before installing hooks */
    using S = LiveCatalogSignatures;
    NativeHelpers helpers;
    const std::pair<const core::VerifiedEntry*, uintptr_t*> required_helpers[] = {
        {&S::kPackParser, &helpers.pack_parser},
        {&S::kCatalogueCtor, &helpers.catalogue_ctor},
        {&S::kPackIdInsert, &helpers.pack_id_insert},
        {&S::kSongParser, &helpers.song_parser},
        {&S::kSongIdInsert, &helpers.song_id_insert},
        {&S::kRbTreeBalance, &helpers.rb_tree_balance},
        {&S::kClearIdTree, &helpers.songs_by_id_destroy},
        {&S::kClearIdxTree, &helpers.songs_by_idx_destroy},
        {&S::kFavoriteAdd, &helpers.favorite_add},
        {&S::kFavoriteRemove, &helpers.favorite_remove},
        {&S::kUnlockCtor, &helpers.unlock_ctor},
    };
    if (auto addr = registry.resolve_verified_entry(S::kSongGetDifficulty)) helpers.song_get_difficulty = *addr;
    if (auto addr = registry.resolve_verified_entry(S::kDiffUnlocked)) helpers.diff_unlocked = *addr;
    if (auto addr = registry.resolve_verified_entry(S::kSongUnlocked)) helpers.song_unlocked = *addr;
    for (const auto& [entry, destination] : required_helpers) {
        const auto address = registry.resolve_verified_entry(*entry);
        if (!address) {
            log(ARK_LOG_WARN, "Signature mismatch on helper " + std::string(entry->name) +
                                  "; native live catalog hooks disabled");
            return false;
        }
        if (destination) *destination = *address;
    }
    native_helpers_ = helpers;

    if (!registry.is_inline_hooking_available()) {
        log(ARK_LOG_INFO, "Inline hooking unavailable (Houdini/safe mode); LiveCatalogService VTable hook only");
        return file_utils_hooked_;
    }

    /* 3. Install all 13 chained custom-song/pack-scoped hooks via NativeHookRegistry */
    size_t installed_count = 0;
    auto install_inline = [&](const core::VerifiedEntry& entry, auto& lease, auto acquire_fn, int32_t priority) {
        lease = acquire_fn();
        if (!lease) {
            log(ARK_LOG_WARN, "Trampoline slot pool exhausted for " + std::string(entry.name));
            return;
        }
        ArkHookResult res{};
        if (registry.hook_inline_verified("ark:live_catalog", entry, lease.fn_ptr(), priority, &res, lease.next_slot_sink())) {
            hook_handles_.push_back(res.handle);
            ++installed_count;
        } else {
            lease.release();
            log(ARK_LOG_WARN, "Failed to chain hook " + std::string(entry.name));
        }
    };

    install_inline(S::kAffPath,           slots_->aff_path,       [this] { return AffPathPool::acquire(this); },       10);
    install_inline(S::kJacketPath,        slots_->jacket_path,    [this] { return JacketPathPool::acquire(this); },    10);
    install_inline(S::kAudioPath,         slots_->audio_path,     [this] { return AudioPathPool::acquire(this); },     10);
    install_inline(S::kSongGetDifficulty, slots_->difficulty,     [this] { return DifficultyPool::acquire(this); },    10);
    install_inline(S::kDiffUnlocked,      slots_->diff_unlocked,  [this] { return DiffUnlockedPool::acquire(this); },  10);
    install_inline(S::kSongUnlocked,      slots_->song_unlocked,  [this] { return SongUnlockedPool::acquire(this); },  10);
    install_inline(S::kPackOwned,         slots_->pack_owned,     [this] { return PackOwnedPool::acquire(this); },     10);
    install_inline(S::kPackOwnedByPtr,    slots_->pack_owned_ptr, [this] { return PackOwnedPtrPool::acquire(this); },  10);
    install_inline(S::kSongOwned,         slots_->song_owned,     [this] { return SongOwnedPool::acquire(this); },     10);
    install_inline(S::kFavoriteClick,     slots_->favorite_click, [this] { return FavoriteClickPool::acquire(this); }, 10);
    install_inline(S::kCellUpdate,        slots_->cell_update,    [this] { return CellUpdatePool::acquire(this); },    10);
    install_inline(S::kListUpdate,        slots_->list_update,    [this] { return ListUpdatePool::acquire(this); },    10);
    install_inline(S::kListDestroy,       slots_->list_destroy,   [this] { return ListDestroyPool::acquire(this); },   10);

    hooks_installed_ = (installed_count == 13u) && file_utils_hooked_;
    if (hooks_installed_) {
        log(ARK_LOG_INFO, "Installed LiveCatalogService (FileUtils slot[5] + 13 chained SongDatabase/UserData hooks)");
    } else {
        log(ARK_LOG_WARN, "LiveCatalogService partially installed (" + std::to_string(installed_count) + "/13 inline)");
    }
    install_inline(S::kPackImagePath, slots_->pack_image_path,
                   [this] { return PackImagePathPool::acquire(this); }, 10);
    install_inline(S::kPackSongs, slots_->pack_songs,
                   [this] { return PackSongsPool::acquire(this); }, 10);
    if (slots_->pack_songs) {
        install_inline(S::kPackClick, slots_->pack_click,
                       [this] { return PackClickPool::acquire(this); }, 10);
    }
    // Custom BYD (ratingClass == 3) charts are stored locally, but Arcaea unconditionally
    // routes rc == 3 through DownloadManager::getRequiredRemoteFiles and prompts login when
    // offline unless getSongDownloadStatus returns 0 for registered custom songs.
    static constexpr core::VerifiedEntry kSongDownloadStatus{"CommunityMode::getSongDownloadStatus"};
    install_inline(kSongDownloadStatus, slots_->song_download_status,
                   [this] { return SongDownloadStatusPool::acquire(this); }, 10);
    return hooks_installed_;
}

LiveCatalogService::SongDifficultyUnlockInfo
LiveCatalogService::query_song_unlock_state(std::string_view song_id) const {
    SongDifficultyUnlockInfo info{};
    if (song_id.empty()) return info;

    {
        std::lock_guard lock(data_mutex_);
        if (auto it = active_songs_.find(std::string(song_id)); it != active_songs_.end() && it->second) {
            const auto& spec = it->second->spec;
            info.valid = true;
            info.song_unlocked = true;
            uint32_t mask = spec.declared_class_mask;
            if (mask == 0u) {
                for (const auto& [rc, path] : spec.aff_files) {
                    if (rc >= 0 && rc < 5 && !path.empty()) {
                        mask |= (1u << static_cast<uint32_t>(rc));
                    }
                }
                if (mask == 0u) {
                    if (spec.rating_class >= 0 && spec.rating_class < 5) {
                        mask |= (1u << static_cast<uint32_t>(spec.rating_class));
                    } else {
                        mask = (1u << 2u);
                    }
                }
            }
            for (int rc = 0; rc < 5; ++rc) {
                info.diff_present[rc] = ((mask & (1u << static_cast<uint32_t>(rc))) != 0u);
                info.diff_unlocked[rc] = true;
            }
            return info;
        }
    }

    if (!native_helpers_.diff_unlocked) {
        return info;
    }
    void* list = current_native_catalogue();
    if (!list) return info;

    const auto& b = bindings_.get();
    if (b.live_catalog.song_diff_present_offset == 0 || b.live_catalog.song_diff_ptrs_offset == 0) {
        return info;
    }
    bool corrupt = false;
    void* node = bindings::CatalogTreeAdapter::rbtree_find_string(
        bindings::CatalogTreeAdapter::songs_by_id(list, b), song_id, &corrupt);
    if (corrupt || !node) return info;
    void* song_ptr = bindings::CatalogTreeAdapter::rbtree_node_ptr_value(node);
    if (!song_ptr) return info;

    const bindings::SongView sview(song_ptr, b);
    auto is_diff_unlocked = reinterpret_cast<UnlockedFn>(native_helpers_.diff_unlocked);
    auto is_song_unlocked = reinterpret_cast<UnlockedFn>(native_helpers_.song_unlocked);

    info.valid = true;
    info.song_unlocked = is_song_unlocked ? is_song_unlocked(song_ptr) : false;
    bool any_diff_unlocked = false;
    for (uint32_t rc = 0; rc < 5; ++rc) {
        // Arcaea leaves Song::diff_ptrs[rc] uninitialized (e.g. 0x7 / -1) when diff_present[rc] == 0;
        // Song::isUnlocked always checks diff_present[rc] != 0 before calling SongDifficulty::isUnlocked.
        if (!sview.has_difficulty(rc)) {
            info.diff_present[rc] = false;
            info.diff_unlocked[rc] = false;
            continue;
        }
        void* diff_ptr = sview.difficulty_at(rc).raw();
        const uintptr_t raw_addr = reinterpret_cast<uintptr_t>(diff_ptr);
        const uintptr_t untagged = raw_addr & 0x00ffffffffffffffull;
        if (diff_ptr && raw_addr != static_cast<uintptr_t>(-1) && untagged >= 0x10000u) {
            info.diff_present[rc] = true;
            const bool unlocked = is_diff_unlocked(diff_ptr);
            info.diff_unlocked[rc] = unlocked;
            if (unlocked) any_diff_unlocked = true;
        } else {
            info.diff_present[rc] = false;
            info.diff_unlocked[rc] = false;
        }
    }
    if (any_diff_unlocked) info.song_unlocked = true;
    return info;
}

void LiveCatalogService::uninstall() {
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, c_api_);
        mod_bus_ = nullptr;
    }
    if (registry_) {
        for (uint64_t h : hook_handles_) {
            registry_->unhook(h, "ark:live_catalog");
        }
    }
    hook_handles_.clear();
    if (slots_) slots_->release_hooks();
    hooks_installed_ = false;
    file_utils_hooked_ = false;
    native_helpers_ = {};
    host_base_ = 0;

    if (slots_) slots_->bus_guard.reset();
    {
        std::lock_guard lock(view_mutex_);
        active_song_select_scene_ = nullptr;
        active_song_select_generation_ = 0;
        ++song_select_view_epoch_;
        last_view_ = {};
        selected_pack_ = nullptr;
    }
}


const std::string*& LiveCatalogService::temp_songlist_override() noexcept {
    return tls_songlist_override();
}

const std::string*& LiveCatalogService::temp_packlist_override() noexcept {
    return tls_packlist_override();
}

void LiveCatalogService::invoke_list_update_hook(void* self, void* songs, uint32_t rc, int32_t filter,
                                                 uint32_t group, uint32_t sort, void* tags, int32_t special,
                                                 void* pack, void* query, bool flag, int32_t order) {
    ListUpdateTag::invoke(this, slots_ ? slots_->list_update.load_next() : nullptr,
                          self, songs, rc, filter, group, sort, tags, special, pack, query, flag, order);
}

bool LiveCatalogService::native_pack_cover_available() const noexcept {
    return slots_ && slots_->pack_image_path.valid();
}

bool LiveCatalogService::native_pack_click_fallback_available() const noexcept {
    return slots_ && slots_->pack_click.valid() && slots_->pack_songs.valid();
}

} // namespace ark::runtime
