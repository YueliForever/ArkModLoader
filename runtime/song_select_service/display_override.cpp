#include "song_select_service/detail/song_select_state.hpp"
#include <algorithm>
#include <cctype>
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

namespace {
std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

int32_t song_rating_for(const CatalogSong& s, int32_t diff) {
    if (diff >= 0) {
        for (const auto& d : s.difficulties) {
            if (d.rating_class == diff) return d.rating * 2 + (d.rating_plus ? 1 : 0);
        }
    }
    int32_t best = 0;
    for (const auto& d : s.difficulties) {
        best = std::max(best, d.rating * 2 + (d.rating_plus ? 1 : 0));
    }
    return best;
}

} // namespace

bool SongSelectService::set_display_override(std::string mod_id, std::string song_id, SongDisplayOverride ov) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed()) return false;
    if (!track_owner(mod_id)) return false;
    if (song_id.empty()) return true;
    std::lock_guard lock(state_->mutex);
    ++state_->model.revision;
    auto& vec = state_->display.display_overrides;
    for (auto& e : vec) {
        if (core::same_owner(e.activation) && e.mod_id == mod_id && e.song_id == song_id) {
            e.ov = std::move(ov);
            return true;
        }
    }
    vec.push_back(DisplayOverrideRecord{std::move(mod_id), std::move(song_id), std::move(ov)});
    return true;
}

bool SongSelectService::clear_display_override(std::string_view mod_id, std::string_view song_id) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed()) return false;
    std::lock_guard lock(state_->mutex);
    ++state_->model.revision;
    auto& vec = state_->display.display_overrides;
    vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const DisplayOverrideRecord& e) {
                  if (!core::same_owner(e.activation) || (!mod_id.empty() && e.mod_id != mod_id)) return false;
                  if (!song_id.empty() && e.song_id != song_id) return false;
                  return true;
              }),
              vec.end());
    return true;
}

std::optional<SongDisplayOverride> SongSelectService::get_display_override(std::string_view song_id) const {
    std::lock_guard lock(state_->mutex);
    const auto& vec = state_->display.display_overrides;
    for (auto it = vec.rbegin(); it != vec.rend(); ++it) {
        if (it->song_id == song_id) return it->ov;
    }
    return std::nullopt;
}

namespace {

template <typename Visit>
void visit_visible_songs(ICatalogPort& catalog, IHistoryPort* history, const SongSelectFilter& flt,
                         std::string_view pack_id_override, int32_t score_diff, Visit visit) {
    CatalogSongFilter cat_flt;
    if (!pack_id_override.empty() && pack_id_override != "*") {
        cat_flt.pack_id = std::string(pack_id_override);
    } else if (pack_id_override.empty() && !flt.pack_id.empty()) {
        cat_flt.pack_id = flt.pack_id;
    }
    if (flt.side >= 0) cat_flt.side = flt.side;
    if (flt.min_rating > 0) cat_flt.min_rating = flt.min_rating;
    if (flt.max_rating < 99) cat_flt.max_rating = flt.max_rating;
    cat_flt.query = flt.query;
    cat_flt.custom_only = flt.custom_only;

    const auto songs = catalog.list_songs(cat_flt);
    for (const auto& s : songs) {
        if (flt.difficulty >= 0) {
            bool has_diff = false;
            for (const auto& d : s.difficulties) {
                if (d.rating_class == flt.difficulty) { has_diff = true; break; }
            }
            if (!has_diff) continue;
        }

        const auto best = history ? history->get_best(s.id, score_diff) : std::nullopt;
        const bool cleared = best && best->best_lamp >= ClearLamp::EasyClear;
        if (flt.cleared_only && !cleared) continue;
        if (flt.uncleared_only && cleared) continue;
        visit(s, best, cleared);
    }
}

} // namespace

std::vector<SongViewEntry> SongSelectService::get_visible_songs(std::string_view pack_id_override,
                                                                int32_t difficulty_for_score) const {
    std::vector<SongViewEntry> out;
    if (!catalog_) return out;

    SongSelectFilter flt;
    SongSortKey sk = SongSortKey::Default;
    bool asc = true;
    int32_t active_diff = 2;
    {
        std::lock_guard lock(state_->mutex);
        flt = state_->model.filter;
        sk = state_->model.sort_key;
        asc = state_->model.sort_ascending;
        active_diff = state_->model.cur_difficulty;
    }
    const int32_t score_diff = (difficulty_for_score >= 0) ? difficulty_for_score : active_diff;

    visit_visible_songs(*catalog_, history_, flt, pack_id_override, score_diff,
                        [&](const CatalogSong& s, const auto& best, bool) {
        SongViewEntry e;
        e.song = s;
        e.display_title = s.display_title("en");
        e.display_artist = s.artist;
        e.display_jacket = catalog_->get_jacket_path(s.id, score_diff);

        if (auto ov = get_display_override(s.id)) {
            if (!ov->title.empty()) e.display_title = ov->title;
            if (!ov->artist.empty()) e.display_artist = ov->artist;
            if (!ov->jacket_path.empty()) e.display_jacket = ov->jacket_path;
        }

        if (best) {
            e.best_score = best->best_score;
            e.best_lamp = best->best_lamp;
            e.best_grade = best->best_grade;
            e.play_count = best->play_count;
        }

        std::string hint;
        e.unlocked = catalog_->evaluate_chart_unlocked(s.id, score_diff, &hint);
        e.lock_hint = std::move(hint);

        if (parser_ext_ && parser_ext_->has_field_appliers("song", "song_select_display")) {
            const auto rec_json = catalog_->read_record_json(CatalogRecordKind::Song, s.id);
            FieldApplyDisplayState ds{e.display_title, e.display_artist, e.display_jacket, e.unlocked, e.lock_hint, false};
            parser_ext_->apply_song_select_display(s.id, score_diff, rec_json ? std::string_view(*rec_json) : std::string_view{}, ds);
            if (ds.changed) {
                e.display_title = std::move(ds.title);
                e.display_artist = std::move(ds.artist);
                e.display_jacket = std::move(ds.jacket);
                e.unlocked = ds.unlocked;
                e.lock_hint = std::move(ds.lock_hint);
            }
        }
        out.push_back(std::move(e));
    });

    if (sk != SongSortKey::Default) {
        std::stable_sort(out.begin(), out.end(), [&](const SongViewEntry& a, const SongViewEntry& b) {
            int cmp = 0;
            switch (sk) {
                case SongSortKey::Title: {
                    const auto ta = to_lower_ascii(a.display_title);
                    const auto tb = to_lower_ascii(b.display_title);
                    cmp = (ta < tb) ? -1 : (ta > tb ? 1 : 0);
                    break;
                }
                case SongSortKey::Artist: {
                    const auto aa = to_lower_ascii(a.display_artist);
                    const auto ab = to_lower_ascii(b.display_artist);
                    cmp = (aa < ab) ? -1 : (aa > ab ? 1 : 0);
                    break;
                }
                case SongSortKey::Rating: {
                    const int32_t ra = song_rating_for(a.song, score_diff);
                    const int32_t rb = song_rating_for(b.song, score_diff);
                    cmp = (ra < rb) ? -1 : (ra > rb ? 1 : 0);
                    break;
                }
                case SongSortKey::Date:
                    cmp = (a.song.date < b.song.date) ? -1 : (a.song.date > b.song.date ? 1 : 0);
                    break;
                case SongSortKey::Score:
                    cmp = (a.best_score < b.best_score) ? -1 : (a.best_score > b.best_score ? 1 : 0);
                    break;
                case SongSortKey::ClearLamp: {
                    const int32_t la = static_cast<int32_t>(a.best_lamp);
                    const int32_t lb = static_cast<int32_t>(b.best_lamp);
                    cmp = (la < lb) ? -1 : (la > lb ? 1 : 0);
                    break;
                }
                case SongSortKey::Default:
                    break;
            }
            if (cmp == 0) cmp = (a.song.id < b.song.id) ? -1 : (a.song.id > b.song.id ? 1 : 0);
            return asc ? (cmp < 0) : (cmp > 0);
        });
    }
    return out;
}

std::vector<PackViewEntry> SongSelectService::get_visible_packs() const {
    std::vector<PackViewEntry> out;
    if (!catalog_) return out;

    const auto packs = catalog_->list_packs();
    SongSelectFilter filter;
    int32_t difficulty;
    {
        std::lock_guard lock(state_->mutex);
        filter = state_->model.filter;
        difficulty = state_->model.cur_difficulty;
    }
    std::unordered_map<std::string, std::pair<size_t, size_t>> counts;
    visit_visible_songs(*catalog_, history_, filter, "*", difficulty,
                        [&](const CatalogSong& song, const auto&, bool cleared) {
        auto& count = counts[song.pack_id];
        ++count.first;
        if (cleared) ++count.second;
    });
    out.reserve(packs.size());
    for (const auto& p : packs) {
        PackViewEntry pe;
        pe.pack = p;
        if (auto it = counts.find(p.id); it != counts.end()) {
            pe.visible_song_count = it->second.first;
            pe.cleared_song_count = it->second.second;
        }
        out.push_back(std::move(pe));
    }
    return out;
}

bool SongSelectService::set_presentation_text(std::string_view field, std::string_view text) {
    if (!dispatcher_->is_main_thread()) return false;
    ArkNodeHandle target_root = kInvalidNodeHandle;
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        if (!st.native.active_scene) return false;
        if (field == "title")       st.display.pres_title = std::string(text);
        else if (field == "artist") st.display.pres_artist = std::string(text);
        else return false;
        target_root = (st.native.selected_song_handle != kInvalidNodeHandle) ? st.native.selected_song_handle : st.native.root_handle;
    }
    if (bridge_ && target_root != kInvalidNodeHandle && bridge_->is_valid(target_root)) {
        static constexpr std::string_view kTitleCandidates[] = {
            "titleLabel-fullnolocalize", "titleLabel-nolocalize", "titleLabel"
        };
        static constexpr std::string_view kArtistCandidates[] = {
            "artistLabel-fullnolocalize", "artistLabel-nolocalize", "artistLabel"
        };
        if (field == "title") {
            for (auto n : kTitleCandidates) {
                const auto h = bridge_->find_child_recursive(target_root, n, 6);
                if (h != kInvalidNodeHandle) {
                    (void)bridge_->set_text(h, text);
                    break;
                }
            }
        } else {
            for (auto n : kArtistCandidates) {
                const auto h = bridge_->find_child_recursive(target_root, n, 6);
                if (h != kInvalidNodeHandle) {
                    (void)bridge_->set_text(h, text);
                    break;
                }
            }
        }
    }
    return true;
}

std::optional<std::string> SongSelectService::get_presentation_text(std::string_view field) const {
    std::string cached;
    std::string sid;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->native.active_scene) return std::nullopt;
        sid = state_->model.cur_song_id;
        if (field == "title") cached = state_->display.pres_title;
        else if (field == "artist") cached = state_->display.pres_artist;
        else return std::nullopt;
    }
    if (!cached.empty()) return cached;
    if (!sid.empty()) {
        if (auto ov = get_display_override(sid)) {
            if (field == "title" && !ov->title.empty()) return ov->title;
            if (field == "artist" && !ov->artist.empty()) return ov->artist;
        }
        if (catalog_) {
            if (auto s = catalog_->get_song(sid)) {
                return (field == "title") ? s->display_title("en") : s->artist;
            }
        }
    }
    return std::nullopt;
}

bool SongSelectService::set_presentation_jacket(std::string_view path) {
    if (!dispatcher_->is_main_thread()) return false;
    ArkNodeHandle target_root = kInvalidNodeHandle;
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        if (!st.native.active_scene) return false;
        st.display.pres_jacket = std::string(path);
        target_root = (st.native.selected_song_handle != kInvalidNodeHandle) ? st.native.selected_song_handle : st.native.root_handle;
    }
    if (bridge_ && !path.empty() && target_root != kInvalidNodeHandle && bridge_->is_valid(target_root)) {
        const auto h = bridge_->find_child_recursive(target_root, "jacketImage", 6);
        if (h != kInvalidNodeHandle) {
            (void)bridge_->set_sprite_texture(h, path);
        }
    }
    return true;
}

std::string SongSelectService::get_presentation_jacket() const {
    std::string cached;
    std::string sid;
    int32_t diff = 2;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->native.active_scene) return {};
        cached = state_->display.pres_jacket;
        sid = state_->model.cur_song_id;
        diff = state_->model.cur_difficulty;
    }
    if (!cached.empty()) return cached;
    if (!sid.empty()) {
        if (auto ov = get_display_override(sid)) {
            if (!ov->jacket_path.empty()) return ov->jacket_path;
        }
        if (catalog_) return catalog_->get_jacket_path(sid, diff);
    }
    return {};
}

} // namespace ark::runtime
