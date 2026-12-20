#include "song_select_service/song_select_c_abi.hpp"
#include "song_select_service/song_select_service.hpp"
#include "host/generated/ark_song_select_api.generated.hpp"

namespace ark::runtime {
namespace {

using Api = SongSelectDomain;

ArkSongSelection selection(const SongSelectionState& s) {
    ArkSongSelection out{};
    out.struct_size = sizeof(out);
    out.scene_generation = s.scene_generation;
    out.selection_seq = s.selection_seq;
    out.catalog_revision = s.catalog_revision;
    out.model_revision = s.model_revision;
    out.difficulty = s.difficulty;
    out.partner_id = s.partner_id;
    out.active = s.active;
    out.catalog_loaded = s.catalog_loaded;
    out.programmatic = s.programmatic;
    copy_api_string(out.song_id, s.song_id);
    copy_api_string(out.pack_id, s.pack_id);
    return out;
}

void project(const SongViewEntry& s, ArkSongRow& out) {
    out = {};
    out.struct_size = sizeof(out);
    copy_api_string(out.song_id, s.song.id);
    copy_api_string(out.pack_id, s.song.pack_id);
    copy_api_string(out.title, s.display_title);
    copy_api_string(out.artist, s.display_artist);
    copy_api_string(out.jacket, s.display_jacket);
    out.best_score = s.best_score;
    out.unlocked = s.unlocked;
    for (const auto& chart : s.song.difficulties)
        if (chart.rating_class >= 0 && chart.rating_class <= 4) out.difficulty_mask |= 1u << chart.rating_class;
}

void project(const PackViewEntry& p, ArkPackRow& out) {
    out = {};
    out.struct_size = sizeof(out);
    copy_api_string(out.pack_id, p.pack.id);
    copy_api_string(out.name, p.pack.display_name());
    out.visible_song_count = p.visible_song_count;
    out.cleared_song_count = p.cleared_song_count;
}

template<class Row>
int32_t page(const ArkModContext* ctx, ArkSelectionPage* p, Row* rows) {
    return Api::call(ctx, [&](SongSelectService& service) {
        if (!p || p->struct_size < sizeof(*p) || (p->capacity && !rows) || (!p->revision && p->cursor))
            return ARK_SONG_SELECT_INVALID_ARGUMENT;
        const auto revision = service.current_selection().model_revision;
        if (p->revision && p->revision != revision) return ARK_SONG_SELECT_STALE_REVISION;
        const auto list = [&] {
            if constexpr (std::is_same_v<Row, ArkSongRow>) return service.get_visible_songs();
            else return service.get_visible_packs();
        }();
        // A display extension may itself change the filter or publish a new song.
        if (service.current_selection().model_revision != revision) return ARK_SONG_SELECT_STALE_REVISION;
        if (p->cursor > list.size()) return ARK_SONG_SELECT_INVALID_ARGUMENT;
        const auto count = std::min<uint64_t>(p->capacity, list.size() - p->cursor);
        for (size_t i = 0; i < count; ++i)
            if (rows[i].struct_size < sizeof(Row)) return ARK_SONG_SELECT_INVALID_ARGUMENT;
        for (size_t i = 0; i < count; ++i) project(list[p->cursor + i], rows[i]);
        p->count = static_cast<uint32_t>(count);
        p->revision = revision;
        p->total = list.size();
        p->cursor += count;
        return ARK_SONG_SELECT_OK;
    });
}

int32_t request(const ArkModContext* ctx, const ArkSongLaunchSpec* spec, uint64_t* id) {
    return Api::call(ctx, [&](auto& service) {
        if (!spec || spec->struct_size < sizeof(*spec) || !spec->song_id || !id)
            return ARK_SONG_SELECT_INVALID_ARGUMENT;
        LaunchSpec s;
        s.song_id = spec->song_id;
        s.difficulty = spec->difficulty;
        if (spec->provider) s.provider = spec->provider;
        if (spec->asset_revision) s.asset_version = spec->asset_revision;
        if (spec->idempotency_key) s.idempotency_key = spec->idempotency_key;
        s.expected_catalog_revision = spec->expected_catalog_revision;
        s.expected_scene_generation = spec->expected_scene_generation;
        s.timeout_ms = spec->timeout_ms;
        s.options.game_mode = spec->game_mode;
        if (spec->has_partner) s.options.partner_id = spec->partner_id;
        if (spec->has_scroll_speed) s.options.scroll_speed = spec->scroll_speed;
        if (spec->aff_override) s.options.aff_override = spec->aff_override;
        if (spec->title) s.options.title = spec->title;
        std::string error;
        *id = service.request_launch(std::move(s), error);
        if (*id) return ARK_SONG_SELECT_OK;
        return error == "busy" || error == "idempotency_conflict" ? ARK_SONG_SELECT_BUSY
                                                                  : ARK_SONG_SELECT_INVALID_ARGUMENT;
    }, ARK_CAP_SONG_SELECT);
}

int32_t status(const ArkModContext* ctx, uint64_t id, ArkSongLaunchStatus* out) {
    return Api::call(ctx, [&](auto& service) {
        if (!out || out->struct_size < sizeof(*out)) return ARK_SONG_SELECT_INVALID_ARGUMENT;
        const auto s = service.launch_status(id);
        if (!s) return ARK_SONG_SELECT_NOT_FOUND;
        const auto& t = s->target;
        *out = {};
        out->struct_size = sizeof(*out);
        out->request_id = id;
        out->run_id = t.run_id;
        out->game_generation = t.scene_generation;
        out->scene_generation = t.root_generation;
        out->source_generation = t.source_generation;
        out->catalog_revision = t.catalog_revision;
        out->asset_epoch = t.asset_revision;
        out->difficulty = t.difficulty;
        out->phase = static_cast<uint32_t>(s->phase);
        out->retryable = s->retryable;
        copy_api_string(out->song_id, t.song_id);
        copy_api_string(out->asset_revision, t.asset_version);
        copy_api_string(out->provider, t.provider);
        copy_api_string(out->diagnostic, s->diagnostic);
        return ARK_SONG_SELECT_OK;
    });
}

} // namespace

const ArkSongSelectAPI& song_select_api() {
    static const auto table = idl::make_ArkSongSelectAPI(
        [](const ArkModContext* ctx, ArkSongSelection* out) {
            return Api::call(ctx, [&](auto& s) {
                if (!out || out->struct_size < sizeof(*out)) return ARK_SONG_SELECT_INVALID_ARGUMENT;
                *out = selection(s.current_selection());
                return ARK_SONG_SELECT_OK;
            });
        },
        [](const ArkModContext* ctx, const char* song, int32_t diff, bool preview) {
            return Api::call(ctx, [&](auto& s) {
                if (!song || !s.chart_available(song, diff)) return ARK_SONG_SELECT_INVALID_ARGUMENT;
                return s.select_song(song, diff, preview) ? ARK_SONG_SELECT_OK : ARK_SONG_SELECT_REJECTED;
            }, ARK_CAP_SONG_SELECT);
        },
        [](const ArkModContext* ctx, const char* pack) {
            return Api::call(ctx, [&](auto& s) {
                if (!pack || !*pack) return ARK_SONG_SELECT_INVALID_ARGUMENT;
                return s.select_pack(pack) ? ARK_SONG_SELECT_OK : ARK_SONG_SELECT_REJECTED;
            }, ARK_CAP_SONG_SELECT);
        },
        [](const ArkModContext* ctx, int32_t diff) {
            return Api::call(ctx, [&](auto& s) {
                if (!s.chart_available(s.current_selection().song_id, diff)) return ARK_SONG_SELECT_INVALID_ARGUMENT;
                return s.set_difficulty(diff) ? ARK_SONG_SELECT_OK : ARK_SONG_SELECT_REJECTED;
            }, ARK_CAP_SONG_SELECT);
        },
        page<ArkSongRow>, page<ArkPackRow>,
        [](const ArkModContext* ctx, const ArkSongSelectFilter* f) {
            return Api::call(ctx, [&](auto& s) {
                if (!f || f->struct_size < sizeof(*f) || !std::memchr(f->pack_id, 0, sizeof(f->pack_id)) ||
                    !std::memchr(f->query, 0, sizeof(f->query)) || f->difficulty < -1 || f->difficulty > 4 ||
                    f->side < -1 || f->side > 2 || f->min_rating > f->max_rating)
                    return ARK_SONG_SELECT_INVALID_ARGUMENT;
                return s.set_filter({f->pack_id, f->query, f->side, f->min_rating, f->max_rating,
                    f->difficulty, bool(f->custom_only), bool(f->cleared_only), bool(f->uncleared_only)})
                    ? ARK_SONG_SELECT_OK : ARK_SONG_SELECT_BUSY;
            }, ARK_CAP_SONG_SELECT);
        },
        [](const ArkModContext* ctx, const ArkSongSelectSort* sort) {
            return Api::call(ctx, [&](auto& s) {
                if (!sort || sort->struct_size < sizeof(*sort) || sort->key > ARK_SONG_SELECT_CLEAR_LAMP)
                    return ARK_SONG_SELECT_INVALID_ARGUMENT;
                return s.set_sort(static_cast<SongSortKey>(sort->key), sort->ascending != 0)
                    ? ARK_SONG_SELECT_OK : ARK_SONG_SELECT_BUSY;
            }, ARK_CAP_SONG_SELECT);
        },
        [](const ArkModContext* ctx, ArkSelectionObserver cb, void* data, uint64_t* id) {
            return Api::call(ctx, [&](auto& s) {
                if (!cb || !id) return ARK_SONG_SELECT_INVALID_ARGUMENT;
                *id = s.add_selection_listener(core::current_owner()->mod_id, [cb, data](const auto& v) {
                    auto copy = selection(v);
                    cb(&copy, data);
                });
                return *id ? ARK_SONG_SELECT_OK : ARK_SONG_SELECT_BUSY;
            });
        },
        request,
        [](const ArkModContext* ctx, uint64_t id) {
            return Api::call(ctx, [&](auto& s) {
                switch (s.cancel_launch(id)) {
                case RequestCancel::Cancelled: return ARK_SONG_SELECT_OK;
                case RequestCancel::TooLate: case RequestCancel::Finished: return ARK_SONG_SELECT_TOO_LATE;
                default: return ARK_SONG_SELECT_NOT_FOUND;
                }
            });
        },
        status,
        [](const ArkModContext* ctx, ArkSongSelectFilter* out) {
            return Api::call(ctx, [&](auto& s) {
                if (!out || out->struct_size < sizeof(*out)) return ARK_SONG_SELECT_INVALID_ARGUMENT;
                *out = {};
                out->struct_size = sizeof(*out);
                auto f = s.get_filter();
                copy_api_string(out->pack_id, f.pack_id);
                copy_api_string(out->query, f.query);
                out->side = f.side;
                out->min_rating = f.min_rating;
                out->max_rating = f.max_rating;
                out->difficulty = f.difficulty;
                out->custom_only = f.custom_only;
                out->cleared_only = f.cleared_only;
                out->uncleared_only = f.uncleared_only;
                return ARK_SONG_SELECT_OK;
            });
        },
        [](const ArkModContext* ctx) {
            return Api::call(ctx, [](auto& s) {
                return s.clear_filter() ? ARK_SONG_SELECT_OK : ARK_SONG_SELECT_BUSY;
            }, ARK_CAP_SONG_SELECT);
        },
        [](const ArkModContext* ctx, ArkSongSelectSort* out) {
            return Api::call(ctx, [&](auto& s) {
                if (!out || out->struct_size < sizeof(*out)) return ARK_SONG_SELECT_INVALID_ARGUMENT;
                const auto [key, asc] = s.get_sort();
                *out = {sizeof(*out), static_cast<uint32_t>(key), static_cast<uint8_t>(asc)};
                return ARK_SONG_SELECT_OK;
            });
        },
        [](const ArkModContext* ctx, uint64_t id) {
            return Api::call(ctx, [&](auto& s) {
                return s.remove_selection_listener(id) ? ARK_SONG_SELECT_OK : ARK_SONG_SELECT_NOT_FOUND;
            });
        },
        [](const ArkModContext* ctx) {
            return Api::call(ctx, [](auto& s) {
                return s.set_sort(SongSortKey::Default) ? ARK_SONG_SELECT_OK : ARK_SONG_SELECT_BUSY;
            }, ARK_CAP_SONG_SELECT);
        },
        [](const ArkModContext* ctx, uint64_t* id) {
            return Api::call(ctx, [&](auto& s) {
                if (!id) return ARK_SONG_SELECT_INVALID_ARGUMENT;
                *id = s.last_launch_request_id();
                return *id ? ARK_SONG_SELECT_OK : ARK_SONG_SELECT_NOT_FOUND;
            });
        });
    return table;
}

} // namespace ark::runtime
