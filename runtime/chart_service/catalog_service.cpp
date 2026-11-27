#include "chart_service/catalog_service.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include "data/json.hpp"

namespace ark::runtime {

namespace {

using json::JsonVal;

void read_localized_map(const JsonVal* obj_val, std::unordered_map<std::string, std::string>& dst) {
    if (!obj_val || !obj_val->is_obj()) return;
    for (const auto& [k, v] : *obj_val->as_obj()) {
        if (v.is_str()) {
            dst[k] = v.as_str();
        }
    }
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::optional<CatalogPack> parse_pack_object(const JsonVal& v, bool is_custom) {
    if (!v.is_obj()) return std::nullopt;
    const auto* id_v = v.find("id");
    if (!id_v || !id_v->is_str() || id_v->as_str().empty()) return std::nullopt;

    CatalogPack p;
    p.id = id_v->as_str();
    read_localized_map(v.find("name_localized"), p.name_localized);
    read_localized_map(v.find("description_localized"), p.description_localized);
    if (const auto* f = v.find("pack_parent")) p.pack_parent = f->as_str();
    if (const auto* f = v.find("section")) p.section = f->as_str();
    if (const auto* f = v.find("custom_banner")) p.custom_banner = f->as_bool();
    p.is_custom = is_custom;
    return p;
}

std::optional<CatalogSong> parse_song_object(const JsonVal& v, bool is_custom) {
    if (!v.is_obj()) return std::nullopt;
    const auto* id_v = v.find("id");
    if (!id_v || !id_v->is_str() || id_v->as_str().empty()) return std::nullopt;

    CatalogSong s;
    s.id = id_v->as_str();
    read_localized_map(v.find("title_localized"), s.title_localized);
    if (const auto* f = v.find("artist")) s.artist = f->as_str();
    if (const auto* f = v.find("bpm")) s.bpm = f->as_str();
    if (const auto* f = v.find("bpm_base")) s.bpm_base = f->as_num();
    if (const auto* f = v.find("set")) s.pack_id = f->as_str();
    if (const auto* f = v.find("side")) s.side = static_cast<int32_t>(f->as_num());
    if (const auto* f = v.find("bg")) s.bg = f->as_str();
    if (const auto* f = v.find("date")) s.date = static_cast<int64_t>(f->as_num());
    if (const auto* f = v.find("version")) s.version = f->as_str();
    if (const auto* f = v.find("audioPreview")) s.audio_preview = static_cast<int32_t>(f->as_num());
    if (const auto* f = v.find("audioPreviewEnd")) s.audio_preview_end = static_cast<int32_t>(f->as_num());
    s.is_custom = is_custom;

    if (const auto* diffs = v.find("difficulties"); diffs && diffs->is_arr()) {
        for (const auto& dv : *diffs->as_arr()) {
            if (!dv.is_obj()) continue;
            CatalogDifficulty d;
            if (const auto* f = dv.find("ratingClass")) d.rating_class = static_cast<int32_t>(f->as_num());
            if (const auto* f = dv.find("chartDesigner")) d.chart_designer = f->as_str();
            if (const auto* f = dv.find("jacketDesigner")) d.jacket_designer = f->as_str();
            if (const auto* f = dv.find("rating")) d.rating = static_cast<int32_t>(f->as_num());
            if (const auto* f = dv.find("ratingPlus")) d.rating_plus = f->as_bool();
            if (const auto* f = dv.find("jacketOverride")) d.jacket_override = f->as_bool();
            if (const auto* f = dv.find("audioOverride")) d.audio_override = f->as_bool();
            if (const auto* f = dv.find("bpm")) d.bpm_override = f->as_str();
            if (const auto* tl = dv.find("title_localized"); tl && tl->is_obj()) {
                if (const auto* en = tl->find("en")) d.title_override = en->as_str();
            }
            s.difficulties.push_back(std::move(d));
        }
    }
    return s;
}

} // namespace

std::string CatalogSong::display_title(std::string_view lang) const {
    if (auto it = title_localized.find(std::string(lang)); it != title_localized.end() && !it->second.empty()) {
        return it->second;
    }
    if (auto it = title_localized.find("en"); it != title_localized.end() && !it->second.empty()) {
        return it->second;
    }
    if (!title_localized.empty()) return title_localized.begin()->second;
    return id;
}

std::string CatalogPack::display_name(std::string_view lang) const {
    if (auto it = name_localized.find(std::string(lang)); it != name_localized.end() && !it->second.empty()) {
        return it->second;
    }
    if (auto it = name_localized.find("en"); it != name_localized.end() && !it->second.empty()) {
        return it->second;
    }
    if (!name_localized.empty()) return name_localized.begin()->second;
    return id;
}

CatalogService::CatalogService(CustomChartService* custom_charts,
                               IModStoragePort* storage,
                               core::ILogger* logger)
    : custom_charts_(custom_charts), storage_(storage), logger_(logger) {}

void CatalogService::set_asset_reader(AssetReaderFn reader) {
    std::lock_guard lock(mutex_);
    reader_ = std::move(reader);
    loaded_ = false;
}

void CatalogService::set_original_asset_reader(AssetReaderFn reader) {
    std::lock_guard lock(mutex_);
    original_reader_ = std::move(reader);
}

void CatalogService::set_sandbox_mode(ArkSandboxMode mode) noexcept {
    std::lock_guard lock(mutex_);
    sandbox_mode_ = mode;
}

bool CatalogService::is_loaded() const {
    std::lock_guard lock(mutex_);
    return loaded_;
}

bool CatalogService::reload() {
    std::lock_guard lock(mutex_);
    load_locked();
    return loaded_;
}

void CatalogService::ensure_loaded_locked() const {
    if (!loaded_) {
        load_locked();
    }
}

void CatalogService::load_locked() const {
    packs_.clear();
    songs_.clear();
    pack_index_.clear();
    song_index_.clear();

    auto upsert_pack = [&](CatalogPack p) {
        if (auto it = pack_index_.find(p.id); it != pack_index_.end()) {
            packs_[it->second] = std::move(p);
        } else {
            pack_index_[p.id] = packs_.size();
            packs_.push_back(std::move(p));
        }
    };
    auto upsert_song = [&](CatalogSong s) {
        if (auto it = song_index_.find(s.id); it != song_index_.end()) {
            songs_[it->second] = std::move(s);
        } else {
            song_index_[s.id] = songs_.size();
            songs_.push_back(std::move(s));
        }
    };

    // 1. Parse base / VFS packlist & songlist if reader is available
    if (reader_) {
        if (auto pack_json = reader_("songs/packlist"); pack_json && !pack_json->empty()) {
            if (auto root = json::parse(*pack_json); root && root->is_obj()) {
                if (const auto* arr = root->find("packs"); arr && arr->is_arr()) {
                    for (const auto& item : *arr->as_arr()) {
                        if (auto p = parse_pack_object(item, false)) upsert_pack(std::move(*p));
                    }
                }
            }
        }
        if (auto song_json = reader_("songs/songlist"); song_json && !song_json->empty()) {
            if (auto root = json::parse(*song_json); root && root->is_obj()) {
                if (const auto* arr = root->find("songs"); arr && arr->is_arr()) {
                    for (const auto& item : *arr->as_arr()) {
                        if (auto s = parse_song_object(item, false)) upsert_song(std::move(*s));
                    }
                }
            }
        }
    }

    // 2. Overlay registered CustomChartService entries (marked is_custom = true)
    if (custom_charts_) {
        for (const auto& entry : custom_charts_->charts()) {
            if (!entry.pack_json_object.empty()) {
                if (auto pv = json::parse(entry.pack_json_object)) {
                    if (auto p = parse_pack_object(*pv, true)) upsert_pack(std::move(*p));
                }
            }
            if (!entry.song_json_object.empty()) {
                if (auto sv = json::parse(entry.song_json_object)) {
                    if (auto s = parse_song_object(*sv, true)) {
                        if (s->pack_id.empty()) s->pack_id = entry.pack_id;
                        upsert_song(std::move(*s));
                    }
                }
            }
        }
    }

    // 3. Populate pack -> song_ids reverse index
    for (auto& p : packs_) p.song_ids.clear();
    for (const auto& s : songs_) {
        if (auto it = pack_index_.find(s.pack_id); it != pack_index_.end()) {
            packs_[it->second].song_ids.push_back(s.id);
        }
    }

    loaded_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "CatalogService",
                     "Indexed " + std::to_string(packs_.size()) + " pack(s) and " +
                         std::to_string(songs_.size()) + " song(s)");
    }
}

std::vector<CatalogPack> CatalogService::list_packs() const {
    std::lock_guard lock(mutex_);
    ensure_loaded_locked();
    return packs_;
}

std::optional<CatalogPack> CatalogService::get_pack(std::string_view pack_id) const {
    std::lock_guard lock(mutex_);
    ensure_loaded_locked();
    auto it = pack_index_.find(std::string(pack_id));
    if (it == pack_index_.end()) return std::nullopt;
    return packs_[it->second];
}

std::vector<CatalogSong> CatalogService::list_songs(const CatalogSongFilter& filter) const {
    std::lock_guard lock(mutex_);
    ensure_loaded_locked();
    const std::string q_lower = to_lower_ascii(filter.query);
    std::vector<CatalogSong> out;
    out.reserve(songs_.size());

    for (const auto& s : songs_) {
        if (filter.custom_only && !s.is_custom) continue;
        if (!filter.pack_id.empty() && s.pack_id != filter.pack_id) continue;
        if (filter.side && s.side != *filter.side) continue;

        if (filter.min_rating || filter.max_rating) {
            bool matched_diff = false;
            for (const auto& d : s.difficulties) {
                const bool ge_min = !filter.min_rating || d.rating >= *filter.min_rating;
                const bool le_max = !filter.max_rating || d.rating <= *filter.max_rating;
                if (ge_min && le_max) {
                    matched_diff = true;
                    break;
                }
            }
            if (!matched_diff) continue;
        }

        if (!q_lower.empty()) {
            bool hit = (to_lower_ascii(s.id).find(q_lower) != std::string::npos) ||
                       (to_lower_ascii(s.artist).find(q_lower) != std::string::npos);
            if (!hit) {
                for (const auto& [_, t] : s.title_localized) {
                    if (to_lower_ascii(t).find(q_lower) != std::string::npos) {
                        hit = true;
                        break;
                    }
                }
            }
            if (!hit) continue;
        }

        out.push_back(s);
    }
    return out;
}

std::optional<CatalogSong> CatalogService::get_song(std::string_view song_id) const {
    std::lock_guard lock(mutex_);
    ensure_loaded_locked();
    auto it = song_index_.find(std::string(song_id));
    if (it == song_index_.end()) return std::nullopt;
    return songs_[it->second];
}

std::optional<CatalogSong> CatalogService::get_local_custom_song(std::string_view song_id) const {
    auto song = get_song(song_id);
    if (!song || !song->is_custom || !custom_charts_) return std::nullopt;
    const auto charts = custom_charts_->charts();
    if (std::none_of(charts.begin(), charts.end(), [song_id](const auto& entry) {
            return entry.song_id == song_id && !entry.chart_host_dir.empty();
        })) return std::nullopt;

    AssetReaderFn reader;
    {
        std::lock_guard lock(mutex_);
        reader = original_reader_;
    }
    const auto json_text = reader ? reader("songs/songlist") : std::nullopt;
    if (!json_text) return std::nullopt;
    const auto root = json::parse(*json_text);
    const auto* entries = root ? root->find("songs") : nullptr;
    if (!entries || !entries->is_arr()) return std::nullopt;
    for (const auto& entry : *entries->as_arr()) {
        const auto* id = entry.find("id");
        if (id && id->is_str() && id->as_str() == song_id) return std::nullopt;
    }
    return song;
}

std::optional<std::set<std::string>> CatalogService::list_original_song_ids() const {
    AssetReaderFn reader;
    {
        std::lock_guard lock(mutex_);
        reader = original_reader_;
    }
    const auto json_text = reader ? reader("songs/songlist") : std::nullopt;
    if (!json_text) return std::nullopt;
    const auto root = json::parse(*json_text);
    const auto* entries = root ? root->find("songs") : nullptr;
    if (!entries || !entries->is_arr()) return std::nullopt;
    std::set<std::string> ids;
    for (const auto& entry : *entries->as_arr()) {
        const auto* id = entry.find("id");
        if (id && id->is_str() && !id->as_str().empty()) {
            ids.insert(id->as_str());
        }
    }
    return ids;
}

std::string CatalogService::get_chart_path(std::string_view song_id, int32_t rating_class) const {
    return "songs/" + std::string(song_id) + "/" + std::to_string(std::clamp(rating_class, 0, 4)) + ".aff";
}

std::string CatalogService::get_jacket_path(std::string_view song_id, int32_t rating_class) const {
    if (rating_class >= 0) {
        if (auto s = get_song(song_id)) {
            for (const auto& d : s->difficulties) {
                if (d.rating_class == rating_class && d.jacket_override) {
                    return "songs/" + std::string(song_id) + "/" + std::to_string(rating_class) + ".jpg";
                }
            }
        }
    }
    return "songs/" + std::string(song_id) + "/base.jpg";
}

std::string CatalogService::get_audio_path(std::string_view song_id, int32_t rating_class) const {
    if (rating_class >= 0) {
        if (auto s = get_song(song_id)) {
            for (const auto& d : s->difficulties) {
                if (d.rating_class == rating_class && d.audio_override) {
                    return "songs/" + std::string(song_id) + "/" + std::to_string(rating_class) + ".ogg";
                }
            }
        }
    }
    return "songs/" + std::string(song_id) + "/base.ogg";
}

std::optional<std::string> CatalogService::read_aff(std::string_view song_id, int32_t rating_class) const {
    AssetReaderFn fn;
    {
        std::lock_guard lock(mutex_);
        fn = reader_;
    }
    if (!fn || song_id.empty()) return std::nullopt;
    return fn(get_chart_path(song_id, rating_class));
}

std::optional<AffDocument> CatalogService::load_aff_document(std::string_view song_id,
                                                             int32_t rating_class,
                                                             std::vector<std::string>* out_warnings) const {
    auto raw = read_aff(song_id, rating_class);
    if (!raw) return std::nullopt;
    return AffDocument::parse(*raw, out_warnings);
}

bool CatalogService::is_allowed_custom_song_id_locked(std::string_view song_id) const {
    if (song_id.empty()) return false;
    if (custom_charts_) {
        for (const auto& c : custom_charts_->charts()) {
            if (c.song_id == song_id) return true;
        }
    }
    if (auto it = song_index_.find(std::string(song_id)); it != song_index_.end()) {
        return songs_[it->second].is_custom;
    }
    return song_id.rfind("custom_", 0) == 0;
}

bool CatalogService::register_unlock_rule(CustomUnlockRule rule, std::string* out_error) {
    if (rule.id.empty() || rule.song_id.empty()) {
        if (out_error) *out_error = "Unlock rule id and song_id are required";
        return false;
    }

    std::lock_guard lock(mutex_);
    if (!is_allowed_custom_song_id_locked(rule.song_id)) {
        if (out_error) {
            *out_error = "Custom unlock rules are restricted to custom/sandbox songs (official songs refused)";
        }
        return false;
    }

    if (rule.condition_type.empty()) rule.condition_type = "manual";

    bool persisted_unlocked = false;
    if (storage_) {
        if (auto b = storage_->get_bool("__ark_unlocks", "rule:" + rule.id)) {
            persisted_unlocked = *b;
        }
    }

    for (auto& existing : unlock_rules_) {
        if (existing.rule.id == rule.id) {
            if (existing.rule.owner_mod_id != rule.owner_mod_id) {
                if (out_error) *out_error = "Unlock rule ID belongs to another Mod";
                return false;
            }
            existing.rule = std::move(rule);
            return true;
        }
    }
    unlock_rules_.push_back(CustomUnlockState{std::move(rule), persisted_unlocked, 0, 0});
    return true;
}

void CatalogService::unregister_mod(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    unlock_rules_.erase(
        std::remove_if(unlock_rules_.begin(), unlock_rules_.end(),
                       [&](const CustomUnlockState& st) { return st.rule.owner_mod_id == mod_id; }),
        unlock_rules_.end());
    loaded_ = false;
}

bool CatalogService::set_rule_unlocked(std::string_view rule_id, bool unlocked) {
    std::lock_guard lock(mutex_);
    for (auto& st : unlock_rules_) {
        if (st.rule.id == rule_id) {
            st.unlocked = unlocked;
            if (storage_) {
                storage_->set_bool("__ark_unlocks", "rule:" + st.rule.id, unlocked);
                storage_->save_mod("__ark_unlocks");
            }
            return true;
        }
    }
    return false;
}

bool CatalogService::record_play_progress(std::string_view played_song_id, int32_t score, bool cleared) {
    bool any_unlocked = false;
    std::lock_guard lock(mutex_);
    for (auto& st : unlock_rules_) {
        if (st.unlocked) continue;
        if (!st.rule.target_song_id.empty() && st.rule.target_song_id != played_song_id) continue;

        ++st.progress_plays;
        st.best_score = std::max(st.best_score, score);

        bool satisfied = false;
        if (st.rule.condition_type == "play_count") {
            satisfied = (st.progress_plays >= std::max(1, st.rule.required_plays));
        } else if (st.rule.condition_type == "min_score") {
            satisfied = (st.best_score >= st.rule.min_score);
        } else if (st.rule.condition_type == "clear_song") {
            satisfied = cleared && (st.best_score >= st.rule.min_score);
        }

        if (satisfied) {
            st.unlocked = true;
            any_unlocked = true;
            if (storage_) {
                storage_->set_bool("__ark_unlocks", "rule:" + st.rule.id, true);
                storage_->save_mod("__ark_unlocks");
            }
        }
    }
    return any_unlocked;
}

bool CatalogService::evaluate_song_unlocked(std::string_view song_id, std::string* out_hint) const {
    std::lock_guard lock(mutex_);
    for (const auto& st : unlock_rules_) {
        if (st.rule.song_id == song_id && !st.unlocked) {
            if (out_hint) *out_hint = st.rule.hint;
            return false;
        }
    }
    return true;
}

std::vector<CustomUnlockState> CatalogService::list_unlock_rules() const {
    std::lock_guard lock(mutex_);
    return unlock_rules_;
}

} // namespace ark::runtime
