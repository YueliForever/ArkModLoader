#include "history_service/history_service.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "ark/core/fs_utf8.hpp"
#include "ark/core/activation.hpp"
#include "data/atomic_document_store.hpp"

namespace ark::runtime {

namespace {

int64_t current_epoch_seconds() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

std::vector<std::string> split_tabs(std::string_view line) {
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= line.size()) {
        const size_t tab = line.find('\t', pos);
        if (tab == std::string_view::npos) {
            parts.emplace_back(line.substr(pos));
            break;
        }
        parts.emplace_back(line.substr(pos, tab - pos));
        pos = tab + 1;
    }
    return parts;
}

} // namespace

HistoryService::HistoryService(std::string storage_file_path, core::ILogger* logger)
    : storage_path_(std::move(storage_file_path)) {
    (void)logger;
    if (!storage_path_.empty()) {
        (void)load();
    }
}

std::string HistoryService::make_key(std::string_view song_id, int32_t difficulty) {
    return std::string(song_id) + "#" + std::to_string(difficulty);
}

std::string HistoryService::unescape_field(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char n = s[++i];
            if (n == 't') out.push_back('\t');
            else if (n == 'n') out.push_back('\n');
            else if (n == 'r') out.push_back('\r');
            else out.push_back(n);
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string HistoryService::compute_grade(int32_t score) {
    if (score >= 9900000) return "EX+";
    if (score >= 9800000) return "EX";
    if (score >= 9500000) return "AA";
    if (score >= 9200000) return "A";
    if (score >= 8900000) return "B";
    if (score >= 8600000) return "C";
    return "D";
}

ClearLamp HistoryService::compute_clear_lamp(int32_t max_pure,
                                             int32_t pure,
                                             int32_t far,
                                             int32_t lost,
                                             float hp,
                                             int32_t gauge_type) {
    // Native Arcaea gauge_type enum (verified in ResultData::getClearType & CharacterAbility::getGaugeType):
    // 0 = Normal, 1 = Easy, 2 = Hard, 5 = Conditional (Fracture), 6..13 = Survival variants.
    const bool is_survival = (gauge_type == 2) || (gauge_type >= 6 && gauge_type <= 13);
    const int32_t total_hits = max_pure + pure + far + lost;
    if (is_survival) {
        if (hp <= 0.0f) return ClearLamp::TrackLost;
    } else {
        if (hp < 70.0f) return ClearLamp::TrackLost;
    }
    if (total_hits > 0 && lost == 0 && far == 0) return ClearLamp::PureMemory;
    if (total_hits > 0 && lost == 0) return ClearLamp::FullRecall;
    if (is_survival) return ClearLamp::HardClear;
    if (gauge_type == 1 || gauge_type == 5) return ClearLamp::EasyClear;
    return ClearLamp::NormalClear;
}

const char* HistoryService::clear_lamp_name(ClearLamp lamp) noexcept {
    switch (lamp) {
        case ClearLamp::None:        return "none";
        case ClearLamp::TrackLost:   return "track_lost";
        case ClearLamp::EasyClear:   return "easy_clear";
        case ClearLamp::NormalClear: return "normal_clear";
        case ClearLamp::HardClear:   return "hard_clear";
        case ClearLamp::FullRecall:  return "full_recall";
        case ClearLamp::PureMemory:  return "pure_memory";
    }
    return "none";
}

ClearLamp HistoryService::parse_clear_lamp(std::string_view name) noexcept {
    if (name == "track_lost")   return ClearLamp::TrackLost;
    if (name == "easy_clear")   return ClearLamp::EasyClear;
    if (name == "normal_clear") return ClearLamp::NormalClear;
    if (name == "hard_clear")   return ClearLamp::HardClear;
    if (name == "full_recall")  return ClearLamp::FullRecall;
    if (name == "pure_memory")  return ClearLamp::PureMemory;
    return ClearLamp::None;
}

std::string compute_history_grade(int32_t score) {
    return HistoryService::compute_grade(score);
}

ClearLamp compute_history_clear_lamp(int32_t max_pure, int32_t pure, int32_t far,
                                     int32_t lost, float hp, int32_t gauge_type) {
    return HistoryService::compute_clear_lamp(max_pure, pure, far, lost, hp, gauge_type);
}

const char* history_clear_lamp_name(ClearLamp lamp) noexcept {
    return HistoryService::clear_lamp_name(lamp);
}

ClearLamp parse_history_clear_lamp(std::string_view name) noexcept {
    return HistoryService::parse_clear_lamp(name);
}

void HistoryService::set_change_callback(ChangeCallback cb) {
    std::lock_guard lock(mutex_);
    change_cb_ = std::move(cb);
}

bool HistoryService::merge_best_record(const HistoryBestRecord& rec) {
    size_t merged = 0;
    return merge_best_records_batch({rec}, &merged) && merged > 0;
}

bool HistoryService::merge_best_records_batch(const std::vector<HistoryBestRecord>& recs, size_t* out_merged) {
    if (out_merged) *out_merged = 0;
    if (recs.empty()) return true;
    std::vector<HistoryBestRecord> changed;
    ChangeCallback cb;
    {
        std::lock_guard lock(mutex_);
        cb = change_cb_;
        for (const auto& rec : recs) {
            if (rec.song_id.empty() || rec.difficulty < 0 || rec.difficulty > 4) continue;
            const std::string key = make_key(rec.song_id, rec.difficulty);
            auto& cur = bests_[key];
            ++score_revision_;
            bool updated = false;
            if (cur.song_id.empty()) {
                cur.song_id = rec.song_id;
                cur.difficulty = rec.difficulty;
                cur.best_score = rec.best_score;
                cur.best_lamp = rec.best_lamp;
                cur.best_grade = !rec.best_grade.empty() ? rec.best_grade : compute_grade(rec.best_score);
                cur.max_pure = rec.max_pure;
                cur.pure = rec.pure;
                cur.far = rec.far;
                cur.lost = rec.lost;
                cur.max_combo = rec.max_combo;
                cur.play_count = std::max<uint32_t>(1u, rec.play_count);
                cur.clear_count = (static_cast<int32_t>(rec.best_lamp) >= static_cast<int32_t>(ClearLamp::EasyClear))
                                      ? std::max<uint32_t>(1u, rec.clear_count)
                                      : rec.clear_count;
                cur.updated_epoch = rec.updated_epoch > 0 ? rec.updated_epoch : current_epoch_seconds();
                updated = true;
            } else {
                if (rec.best_score > cur.best_score) {
                    cur.best_score = rec.best_score;
                    cur.best_grade = !rec.best_grade.empty() ? rec.best_grade : compute_grade(rec.best_score);
                    cur.max_pure = rec.max_pure;
                    cur.pure = rec.pure;
                    cur.far = rec.far;
                    cur.lost = rec.lost;
                    cur.max_combo = std::max(cur.max_combo, rec.max_combo);
                    if (rec.updated_epoch > cur.updated_epoch) cur.updated_epoch = rec.updated_epoch;
                    updated = true;
                }
                if (static_cast<int32_t>(rec.best_lamp) > static_cast<int32_t>(cur.best_lamp)) {
                    cur.best_lamp = rec.best_lamp;
                    if (static_cast<int32_t>(rec.best_lamp) >= static_cast<int32_t>(ClearLamp::EasyClear) &&
                        cur.clear_count == 0) {
                        cur.clear_count = 1;
                    }
                    updated = true;
                }
            }
            if (updated) {
                changed.push_back(cur);
            }
        }
    }
    if (out_merged) *out_merged = changed.size();
    bool saved = true;
    if (!changed.empty()) {
        if (!storage_path_.empty()) saved = save();
        if (cb) {
            for (const auto& item : changed) {
                cb(&item, {}, 0);
            }
        }
    }
    return saved;
}

CompletedRunRecord HistoryService::record_run(CompletedRunRecord run, int32_t gauge_type) {
    if (run.grade.empty() || run.grade == "D") {
        run.grade = compute_grade(run.score);
    }
    if (run.clear_lamp == ClearLamp::None) {
        run.clear_lamp = compute_clear_lamp(run.max_pure, run.pure, run.far, run.lost, run.hp, gauge_type);
    }
    if (run.timestamp <= 0) {
        run.timestamp = current_epoch_seconds();
    }

    // Direct SDK records are not an alternate settlement path. Keep their
    // existing return shape, but never mint a second best during a native run.
    if (!run.run_id) {
        std::function<bool()> guard;
        {
            std::lock_guard lock(mutex_);
            guard = result_guard_;
        }
        if (guard && guard()) run.skip_best_update = true;
    }
    run.best_commit = BestCommit::None;
    std::optional<HistoryBestRecord> updated_best;
    ChangeCallback cb;
    {
        std::lock_guard lock(mutex_);
        cb = change_cb_;
        if (run.profile_scope && run.profile_scope != scope_) {
            run.best_commit = BestCommit::ProfileChanged;
            return run;
        }
        run.profile_scope = scope_;
        if (!run.song_id.empty() && !run.skip_best_update) {
            const std::string key = make_key(run.song_id, run.difficulty);
            auto& best = bests_[key];
            ++score_revision_;
            if (best.song_id.empty()) {
                best.song_id = run.song_id;
                best.difficulty = run.difficulty;
            }
            best.play_count += 1;
            if (static_cast<int32_t>(run.clear_lamp) >= static_cast<int32_t>(ClearLamp::EasyClear)) {
                best.clear_count += 1;
            }
            if (best.play_count == 1 || run.score > best.best_score) {
                run.is_new_best = true;
                best.best_score = run.score;
                best.best_grade = run.grade;
                best.max_pure = run.max_pure;
                best.pure = run.pure;
                best.far = run.far;
                best.lost = run.lost;
                best.max_combo = std::max(best.max_combo, run.max_combo);
            }
            if (static_cast<int32_t>(run.clear_lamp) > static_cast<int32_t>(best.best_lamp)) {
                run.is_new_lamp = true;
                best.best_lamp = run.clear_lamp;
            }
            best.updated_epoch = run.timestamp;
            updated_best = best;
        }

        last_run_ = run;
        recent_.push_back(run);
        if (recent_.size() > kMaxRecentRuns) {
            recent_.erase(recent_.begin(), recent_.begin() + static_cast<std::ptrdiff_t>(recent_.size() - kMaxRecentRuns));
        }
    }

    if (updated_best) {
        run.best_commit = storage_path_.empty() ? BestCommit::MemoryOnly :
            save_profile(run.profile_scope) ? BestCommit::Saved : BestCommit::Failed;
    }
    if (updated_best) {
        std::lock_guard lock(mutex_);
        if (scope_ != run.profile_scope) return run;
        if (last_run_ && last_run_->run_id == run.run_id && last_run_->song_id == run.song_id &&
            last_run_->difficulty == run.difficulty && last_run_->score == run.score) {
            last_run_->best_commit = run.best_commit;
            if (!recent_.empty()) recent_.back().best_commit = run.best_commit;
        }
        const auto it = bests_.find(make_key(run.song_id, run.difficulty));
        if (it == bests_.end() || it->second.play_count != updated_best->play_count) cb = {};
    }
    if (cb && updated_best.has_value()) {
        cb(&*updated_best, {}, 0);
    }
    return run;
}

std::optional<HistoryBestRecord> HistoryService::get_best(std::string_view song_id,
                                                          int32_t difficulty) const {
    std::lock_guard lock(mutex_);
    auto it = bests_.find(make_key(song_id, difficulty));
    if (it == bests_.end()) return std::nullopt;
    return it->second;
}

std::vector<HistoryBestRecord> HistoryService::list_bests(std::string_view song_id_filter) const {
    std::lock_guard lock(mutex_);
    std::vector<HistoryBestRecord> out;
    out.reserve(bests_.size());
    for (const auto& [k, rec] : bests_) {
        (void)k;
        if (!song_id_filter.empty() && rec.song_id != song_id_filter) continue;
        out.push_back(rec);
    }
    std::sort(out.begin(), out.end(), [](const HistoryBestRecord& a, const HistoryBestRecord& b) {
        if (a.song_id != b.song_id) return a.song_id < b.song_id;
        return a.difficulty < b.difficulty;
    });
    return out;
}

std::vector<CompletedRunRecord> HistoryService::recent_runs(size_t limit) const {
    std::lock_guard lock(mutex_);
    std::vector<CompletedRunRecord> out;
    const size_t n = std::min(limit, recent_.size());
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        out.push_back(recent_[recent_.size() - 1 - i]); // Most recent first
    }
    return out;
}

std::optional<CompletedRunRecord> HistoryService::last_completed_run() const {
    std::lock_guard lock(mutex_);
    return last_run_;
}

bool HistoryService::clear_chart_record(std::string_view song_id, int32_t difficulty) {
    ChangeCallback cb;
    uint64_t scope;
    {
        std::lock_guard lock(mutex_);
        if (!bests_.erase(make_key(song_id, difficulty))) return false;
        ++score_revision_;
        scope = scope_;
        cb = change_cb_;
    }
    const bool saved = storage_path_.empty() || save_profile(scope);
    if (cb && scope == profile_scope()) cb(nullptr, song_id, difficulty);
    return saved;
}

OfflineProfileSummary HistoryService::profile() const {
    std::lock_guard lock(mutex_);
    OfflineProfileSummary out;
    out.display_name = display_name_;
    out.selected_partner_id = partner_.id;
    out.unique_charts_played = bests_.size();
    for (const auto& [k, rec] : bests_) {
        (void)k;
        out.total_plays += rec.play_count;
        out.total_clears += rec.clear_count;
        if (rec.best_lamp == ClearLamp::FullRecall || rec.best_lamp == ClearLamp::PureMemory) {
            out.total_full_recalls += 1;
        }
        if (rec.best_lamp == ClearLamp::PureMemory) {
            out.total_pure_memories += 1;
        }
    }
    return out;
}

void HistoryService::set_display_name(std::string_view name) {
    {
        std::lock_guard lock(mutex_);
        display_name_ = name.empty() ? "Offline Player" : std::string(name);
    }
    if (!storage_path_.empty()) (void)save();
}

void HistoryService::set_selected_partner(int32_t partner_id) {
    (void)update_partner(partner_id, std::nullopt);
}

bool HistoryService::try_set_selected_partner(int32_t partner_id, uint64_t expected_version) {
    return update_partner(partner_id, expected_version);
}

bool HistoryService::update_partner(int32_t partner_id, std::optional<uint64_t> expected_version) {
    {
        std::lock_guard lock(mutex_);
        if (expected_version && partner_.version != *expected_version) return false;
        assign_partner_locked(std::max<int32_t>(0, partner_id));
    }
    if (!storage_path_.empty()) (void)save();
    return true;
}

void HistoryService::assign_partner_locked(int32_t partner_id) {
    partner_.id = partner_id;
    ++partner_.version;
}

PartnerSelection HistoryService::partner_selection() const {
    std::lock_guard lock(mutex_);
    return partner_;
}

bool HistoryService::save() const { return save_profile(profile_scope()); }

bool HistoryService::save_profile(uint64_t expected) const {
    if (storage_path_.empty()) return false;
    // Serialize snapshots through replacement. The state mutex never spans I/O.
    std::lock_guard file(file_mutex_);
    if (scope_ != expected) return false;
    const auto path = core::path_from_utf8(storage_path_);
    const auto existing = data::load_versioned_document(path, "offline_history", 1);
    if (existing.status == data::DocumentLoadStatus::LegacyFormat) {
        if (!existing.legacy_bytes.starts_with("ARK_OFFLINE_HISTORY_V1") ||
            !data::prepare_document_update(path, "offline_history", 1)) return false;
    } else if (existing.status != data::DocumentLoadStatus::NotFound &&
               (!existing.ok() || !existing.payload.is_obj())) return false;
    core::json::JsonObject root;
    {
        std::lock_guard lock(mutex_);
        core::json::JsonObject profile;
        profile.emplace_back("display_name", core::json::JsonVal{display_name_});
        profile.emplace_back("selected_partner_id", core::json::JsonVal{static_cast<double>(partner_.id)});
        root.emplace_back("profile", core::json::JsonVal{std::move(profile)});

        std::vector<std::string> keys;
        keys.reserve(bests_.size());
        for (const auto& [k, _] : bests_) keys.push_back(k);
        std::sort(keys.begin(), keys.end());

        core::json::JsonArray bests_arr;
        bests_arr.reserve(keys.size());
        for (const auto& k : keys) {
            const auto& r = bests_.at(k);
            core::json::JsonObject entry;
            entry.emplace_back("song_id", core::json::JsonVal{r.song_id});
            entry.emplace_back("difficulty", core::json::JsonVal{static_cast<double>(r.difficulty)});
            entry.emplace_back("best_score", core::json::JsonVal{static_cast<double>(r.best_score)});
            entry.emplace_back("best_lamp", core::json::JsonVal{static_cast<double>(static_cast<int32_t>(r.best_lamp))});
            entry.emplace_back("best_grade", core::json::JsonVal{r.best_grade});
            entry.emplace_back("max_pure", core::json::JsonVal{static_cast<double>(r.max_pure)});
            entry.emplace_back("pure", core::json::JsonVal{static_cast<double>(r.pure)});
            entry.emplace_back("far", core::json::JsonVal{static_cast<double>(r.far)});
            entry.emplace_back("lost", core::json::JsonVal{static_cast<double>(r.lost)});
            entry.emplace_back("max_combo", core::json::JsonVal{static_cast<double>(r.max_combo)});
            entry.emplace_back("play_count", core::json::JsonVal{static_cast<double>(r.play_count)});
            entry.emplace_back("clear_count", core::json::JsonVal{static_cast<double>(r.clear_count)});
            entry.emplace_back("updated_epoch", core::json::JsonVal{static_cast<double>(r.updated_epoch)});
            bests_arr.emplace_back(core::json::JsonVal{std::move(entry)});
        }
        root.emplace_back("bests", core::json::JsonVal{std::move(bests_arr)});
    }
    return data::save_versioned_document(
        core::path_from_utf8(storage_path_), "offline_history", /*schema_version=*/1,
        core::json::JsonVal{std::move(root)});
}

bool HistoryService::load() {
    std::lock_guard file(file_mutex_);
    if (storage_path_.empty()) return false;
    const auto doc = data::load_versioned_document(
        core::path_from_utf8(storage_path_), "offline_history", /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        std::lock_guard lock(mutex_);
        bests_.clear();
        ++score_revision_;
        recent_.clear();
        last_run_.reset();
        scope_.store(next_scope_.fetch_add(1));
        if (const auto* p = doc.payload.find("profile"); p && p->is_obj()) {
            if (const auto* dn = p->find("display_name"); dn && dn->is_str() && !dn->as_str().empty()) {
                display_name_ = dn->as_str();
            }
            if (const auto* sp = p->find("selected_partner_id"); sp && sp->is_num()) {
                assign_partner_locked(std::max<int32_t>(0, static_cast<int32_t>(sp->as_int())));
            }
        }
        if (const auto* arr = doc.payload.find("bests"); arr && arr->is_arr()) {
            for (const auto& item : *arr->as_arr()) {
                if (!item.is_obj()) continue;
                HistoryBestRecord r;
                if (const auto* v = item.find("song_id"))       r.song_id = v->as_str();
                if (r.song_id.empty()) continue;
                if (const auto* v = item.find("difficulty"))    r.difficulty = static_cast<int32_t>(v->as_int(2));
                if (const auto* v = item.find("best_score"))    r.best_score = static_cast<int32_t>(v->as_int(0));
                if (const auto* v = item.find("best_lamp"))     r.best_lamp = static_cast<ClearLamp>(v->as_int(0));
                if (const auto* v = item.find("best_grade"))    r.best_grade = v->as_str();
                if (const auto* v = item.find("max_pure"))      r.max_pure = static_cast<int32_t>(v->as_int(0));
                if (const auto* v = item.find("pure"))          r.pure = static_cast<int32_t>(v->as_int(0));
                if (const auto* v = item.find("far"))           r.far = static_cast<int32_t>(v->as_int(0));
                if (const auto* v = item.find("lost"))          r.lost = static_cast<int32_t>(v->as_int(0));
                if (const auto* v = item.find("max_combo"))     r.max_combo = static_cast<int32_t>(v->as_int(0));
                if (const auto* v = item.find("play_count"))    r.play_count = static_cast<uint32_t>(std::max<int64_t>(0, v->as_int(0)));
                if (const auto* v = item.find("clear_count"))   r.clear_count = static_cast<uint32_t>(std::max<int64_t>(0, v->as_int(0)));
                if (const auto* v = item.find("updated_epoch")) r.updated_epoch = v->as_int(0);
                bests_[make_key(r.song_id, r.difficulty)] = std::move(r);
            }
        }
        return true;
    }
    if (doc.status != data::DocumentLoadStatus::LegacyFormat) return false;

    // Seamless fallback for pre- legacy `ARK_OFFLINE_HISTORY_V1` tab-delimited format
    std::ifstream ifs(core::path_from_utf8(storage_path_), std::ios::binary);
    if (!ifs) return false;

    std::string line;
    if (!std::getline(ifs, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line != "ARK_OFFLINE_HISTORY_V1") return false;

    std::lock_guard lock(mutex_);
    bests_.clear();
    ++score_revision_;
    recent_.clear();
    last_run_.reset();
    scope_.store(next_scope_.fetch_add(1));
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const auto parts = split_tabs(line);
        if (parts.empty()) continue;
        if (parts[0] == "PROFILE" && parts.size() >= 3) {
            display_name_ = unescape_field(parts[1]);
            try { assign_partner_locked(std::stoi(parts[2])); } catch (...) {}
        } else if (parts[0] == "BEST" && parts.size() >= 14) {
            HistoryBestRecord r;
            r.song_id = unescape_field(parts[1]);
            try {
                r.difficulty    = std::stoi(parts[2]);
                r.best_score    = std::stoi(parts[3]);
                r.best_lamp     = static_cast<ClearLamp>(std::stoi(parts[4]));
                r.best_grade    = unescape_field(parts[5]);
                r.max_pure      = std::stoi(parts[6]);
                r.pure          = std::stoi(parts[7]);
                r.far           = std::stoi(parts[8]);
                r.lost          = std::stoi(parts[9]);
                r.max_combo     = std::stoi(parts[10]);
                r.play_count    = static_cast<uint32_t>(std::stoul(parts[11]));
                r.clear_count   = static_cast<uint32_t>(std::stoul(parts[12]));
                r.updated_epoch = std::stoll(parts[13]);
            } catch (...) {
                continue;
            }
            if (!r.song_id.empty()) {
                bests_[make_key(r.song_id, r.difficulty)] = std::move(r);
            }
        }
    }
    return true;
}

} // namespace ark::runtime
