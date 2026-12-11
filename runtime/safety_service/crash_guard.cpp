#include "safety_service/crash_guard.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "ark/core/fs_utf8.hpp"
#include "data/atomic_document_store.hpp"

namespace ark::runtime {

namespace {

std::string join_path(std::string_view dir, std::string_view file) {
    if (dir.empty()) return std::string(file);
    std::string out(dir);
    if (out.back() != '/' && out.back() != '\\') out.push_back('/');
    out.append(file);
    return out;
}

std::string sanitize_single_line(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\n' || c == '\r') out.push_back(' ');
        else out.push_back(c);
    }
    return out;
}

} // namespace

CrashGuard::CrashGuard(std::string cache_dir, core::ILogger* logger)
    : cache_dir_(std::move(cache_dir)), logger_(logger) {}

std::string CrashGuard::crash_marker_path() const {
    return join_path(cache_dir_, "last_crash.dat");
}

std::string CrashGuard::force_safe_mode_flag_path() const {
    return join_path(cache_dir_, "force_safe_mode.flag");
}

std::string CrashGuard::disable_recent_mod_flag_path() const {
    return join_path(cache_dir_, "disable_recent_mod.flag");
}

bool CrashGuard::schedule_one_shot_safe_mode(std::string_view reason) {
    if (cache_dir_.empty()) return false;
    std::lock_guard lock(mutex_);
    core::json::JsonObject obj;
    obj.emplace_back("reason", core::json::JsonVal{sanitize_single_line(
                                   reason.empty() ? std::string_view("Startup escape hatch") : reason)});
    const bool ok = data::save_versioned_document(
        core::path_from_utf8(force_safe_mode_flag_path()), "escape_safe_mode", 1,
        core::json::JsonVal{std::move(obj)});
    if (ok && logger_) {
        logger_->log(ARK_LOG_WARN, "CrashGuard", "Scheduled one-shot Safe Mode for next boot");
    }
    return ok;
}

bool CrashGuard::schedule_disable_recent_mod(std::string_view reason) {
    if (cache_dir_.empty()) return false;
    std::lock_guard lock(mutex_);
    core::json::JsonObject obj;
    obj.emplace_back("reason", core::json::JsonVal{sanitize_single_line(
                                   reason.empty() ? std::string_view("Startup escape hatch") : reason)});
    const bool ok = data::save_versioned_document(
        core::path_from_utf8(disable_recent_mod_flag_path()), "escape_disable_recent", 1,
        core::json::JsonVal{std::move(obj)});
    if (ok && logger_) {
        logger_->log(ARK_LOG_WARN, "CrashGuard", "Scheduled disabling most recent mod on next boot");
    }
    return ok;
}

bool CrashGuard::consume_disable_recent_mod_request(std::string* out_reason) {
    if (cache_dir_.empty()) return false;
    std::lock_guard lock(mutex_);
    const std::filesystem::path p = core::path_from_utf8(disable_recent_mod_flag_path());
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec) || ec) return false;

    std::string reason = "Startup escape hatch";
    const auto doc = data::load_versioned_document(p, "escape_disable_recent", 1);
    if (doc.ok() && doc.payload.is_obj()) {
        if (const auto* r = doc.payload.find("reason"); r && r->is_str() && !r->as_str().empty()) {
            reason = r->as_str();
        }
    } else {
        std::ifstream ifs(p);
        std::string line;
        if (ifs.is_open() && std::getline(ifs, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (!line.empty()) reason = line;
        }
    }
    std::filesystem::remove(p, ec);
    if (out_reason) *out_reason = std::move(reason);
    return true;
}

void CrashGuard::load_quarantines_locked() {
    quarantined_.clear();
    const std::filesystem::path p = core::path_from_utf8(join_path(cache_dir_, "quarantine.dat"));
    const auto doc = data::load_versioned_document(
        p, "crash_quarantine", /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        if (const auto* arr = doc.payload.find("mods"); arr && arr->is_arr()) {
            for (const auto& item : *arr->as_arr()) {
                if (!item.is_obj()) continue;
                QuarantineRecord rec;
                if (const auto* v = item.find("mod_id")) rec.mod_id = v->as_str();
                if (rec.mod_id.empty()) continue;
                if (const auto* v = item.find("error_count")) {
                    rec.error_count = static_cast<uint32_t>(std::max<int64_t>(0, v->as_int(1)));
                }
                if (const auto* v = item.find("reason")) rec.reason = v->as_str();
                quarantined_[rec.mod_id] = std::move(rec);
            }
        }
        return;
    }
    if (doc.status != data::DocumentLoadStatus::LegacyFormat) return;

    std::ifstream ifs(p);
    if (!ifs.is_open()) return;

    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t sep1 = line.find('|');
        if (sep1 == std::string::npos || sep1 == 0) continue;
        const size_t sep2 = line.find('|', sep1 + 1);
        QuarantineRecord rec;
        rec.mod_id = line.substr(0, sep1);
        if (sep2 != std::string::npos) {
            rec.error_count = static_cast<uint32_t>(std::atoi(line.substr(sep1 + 1, sep2 - sep1 - 1).c_str()));
            rec.reason = line.substr(sep2 + 1);
        } else {
            rec.error_count = 1;
            rec.reason = line.substr(sep1 + 1);
        }
        quarantined_[rec.mod_id] = std::move(rec);
    }
}

void CrashGuard::save_quarantines_locked() const {
    if (cache_dir_.empty()) return;
    std::vector<std::string> ids;
    ids.reserve(quarantined_.size());
    for (const auto& [id, _] : quarantined_) ids.push_back(id);
    std::sort(ids.begin(), ids.end());

    core::json::JsonArray mods_arr;
    mods_arr.reserve(ids.size());
    for (const auto& id : ids) {
        const auto& rec = quarantined_.at(id);
        core::json::JsonObject obj;
        obj.emplace_back("mod_id", core::json::JsonVal{rec.mod_id});
        obj.emplace_back("error_count", core::json::JsonVal{static_cast<double>(rec.error_count)});
        obj.emplace_back("reason", core::json::JsonVal{sanitize_single_line(rec.reason)});
        mods_arr.emplace_back(core::json::JsonVal{std::move(obj)});
    }
    core::json::JsonObject root;
    root.emplace_back("mods", core::json::JsonVal{std::move(mods_arr)});
    const std::string p = join_path(cache_dir_, "quarantine.dat");
    (void)data::save_versioned_document(
        core::path_from_utf8(p), "crash_quarantine", /*schema_version=*/1,
        core::json::JsonVal{std::move(root)});
}

void CrashGuard::load_sentinel_locked() {
    const std::filesystem::path p = core::path_from_utf8(join_path(cache_dir_, "boot_sentinel.dat"));
    const auto doc = data::load_versioned_document(
        p, "boot_sentinel", /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        boot_completed_ = false;
        consecutive_crashes_ = 0;
        active_loading_mod_.clear();
        if (const auto* v = doc.payload.find("stable")) boot_completed_ = v->as_bool(false);
        if (const auto* v = doc.payload.find("crashes")) {
            consecutive_crashes_ = static_cast<uint32_t>(std::max<int64_t>(0, v->as_int(0)));
        }
        if (const auto* v = doc.payload.find("loading_mod")) active_loading_mod_ = v->as_str();
        return;
    }
    if (doc.status == data::DocumentLoadStatus::NotFound) {
        boot_completed_ = true;
        consecutive_crashes_ = 0;
        active_loading_mod_.clear();
        return;
    }
    if (doc.status != data::DocumentLoadStatus::LegacyFormat) {
        // Corrupted sentinel fails safely as incomplete boot
        boot_completed_ = false;
        consecutive_crashes_ = 1;
        active_loading_mod_.clear();
        return;
    }

    std::ifstream ifs(p);
    if (!ifs.is_open()) {
        boot_completed_ = true;
        consecutive_crashes_ = 0;
        active_loading_mod_.clear();
        return;
    }

    boot_completed_ = false;
    consecutive_crashes_ = 0;
    active_loading_mod_.clear();

    std::string line;
    while (std::getline(ifs, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq);
        const std::string v = line.substr(eq + 1);
        if (k == "stable") {
            boot_completed_ = (v == "1" || v == "true");
        } else if (k == "crashes") {
            consecutive_crashes_ = static_cast<uint32_t>(std::atoi(v.c_str()));
        } else if (k == "loading_mod") {
            active_loading_mod_ = v;
        }
    }
}

void CrashGuard::save_sentinel_locked() const {
    if (cache_dir_.empty()) return;
    core::json::JsonObject root;
    root.emplace_back("stable", core::json::JsonVal{boot_completed_});
    root.emplace_back("crashes", core::json::JsonVal{static_cast<double>(consecutive_crashes_)});
    root.emplace_back("loading_mod", core::json::JsonVal{sanitize_single_line(active_loading_mod_)});
    const std::string p = join_path(cache_dir_, "boot_sentinel.dat");
    (void)data::save_versioned_document(
        core::path_from_utf8(p), "boot_sentinel", /*schema_version=*/1,
        core::json::JsonVal{std::move(root)});
}

BootGuardStatus CrashGuard::begin_boot() {
    std::lock_guard lock(mutex_);
    load_quarantines_locked();
    load_sentinel_locked();

    last_culprit_mod_.clear();
    last_crash_phase_.clear();
    last_crash_signal_ = 0;
    targeted_quarantine_applied_ = false;
    safe_mode_exit_scheduled_ = false;

    // Check one-shot active Safe Mode flag written by native startup escape hatch
    bool forced_one_shot_safe_mode = false;
    std::string forced_safe_mode_reason;
    if (!cache_dir_.empty()) {
        const std::filesystem::path flag_path = core::path_from_utf8(force_safe_mode_flag_path());
        std::error_code ec;
        if (std::filesystem::is_regular_file(flag_path, ec) && !ec) {
            forced_one_shot_safe_mode = true;
            forced_safe_mode_reason = "Requested via startup Safe Mode escape hatch";
            const auto doc = data::load_versioned_document(flag_path, "escape_safe_mode", 1);
            if (doc.ok() && doc.payload.is_obj()) {
                if (const auto* r = doc.payload.find("reason"); r && r->is_str() && !r->as_str().empty()) {
                    forced_safe_mode_reason = r->as_str();
                }
            } else {
                std::ifstream ffs(flag_path);
                std::string line;
                if (ffs.is_open() && std::getline(ffs, line)) {
                    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                    if (!line.empty()) forced_safe_mode_reason = line;
                }
            }
            std::filesystem::remove(flag_path, ec);
        }
    }

    // Check optional POSIX signal crash marker from previous hard native crash
    bool signal_file_present = false;
    std::string signal_culprit;
    std::string signal_phase;
    int32_t signal_num = 0;
    std::string signal_registers;
    {
        const auto crash_path = core::path_from_utf8(crash_marker_path());
        const auto doc = data::load_versioned_document(crash_path, "last_crash", /*current_schema_version=*/1);
        if (doc.ok() && doc.payload.is_obj()) {
            signal_file_present = true;
            if (const auto* m = doc.payload.find("mod_id"); m && m->is_str()) {
                signal_culprit = m->as_str();
            }
            if (const auto* ph = doc.payload.find("phase"); ph && ph->is_str()) {
                signal_phase = ph->as_str();
            }
            if (const auto* sg = doc.payload.find("signal"); sg && sg->is_num()) {
                signal_num = static_cast<int32_t>(sg->as_int(0));
            }
            std::error_code ec;
            std::filesystem::remove(crash_path, ec);
        } else if (doc.status == data::DocumentLoadStatus::LegacyFormat) {
            std::ifstream cfs(crash_path);
            if (cfs.is_open()) {
                signal_file_present = true;
                std::string first_line;
                if (std::getline(cfs, first_line)) {
                    while (!first_line.empty() &&
                           (first_line.back() == '\r' || first_line.back() == '\n')) {
                        first_line.pop_back();
                    }
                    if (first_line == "ARKCRASH1") {
                        std::string line;
                        while (std::getline(cfs, line)) {
                            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
                                line.pop_back();
                            }
                            const size_t eq = line.find('=');
                            if (eq == std::string::npos) continue;
                            const std::string k = line.substr(0, eq);
                            const std::string v = line.substr(eq + 1);
                            if (k == "mod_id") signal_culprit = v;
                            else if (k == "phase") signal_phase = v;
                            else if (k == "signal") signal_num = static_cast<int32_t>(std::atoi(v.c_str()));
                            else if ((k == "address" || k == "pc" || k == "lr" || k == "sp") &&
                                     v.size() == 18 && v.starts_with("0x") &&
                                     v.find_first_not_of("0123456789abcdef", 2) == std::string::npos &&
                                     signal_registers.size() < 96) {
                                signal_registers += " " + k + "=" + v;
                            }
                        }
                    } else if (first_line == "native_signal_crash") {
                        // Pre- unattributed marker: never create a bogus quarantine entry
                        signal_phase = "native_signal";
                    } else if (!first_line.empty()) {
                        signal_culprit = first_line;
                    }
                }
                cfs.close();
                std::error_code ec;
                std::filesystem::remove(crash_path, ec);
            }
        }
    }

    if (logger_ && !signal_registers.empty()) {
        logger_->log(ARK_LOG_WARN, "CrashGuard", "Recovered native crash registers:" + signal_registers);
    }
    const std::string culprit = !signal_culprit.empty() ? signal_culprit : active_loading_mod_;
    const std::string phase = !signal_phase.empty()
                                  ? signal_phase
                                  : (!active_loading_mod_.empty() ? std::string("boot.load_mod") : std::string{});

    if (!boot_completed_ || signal_file_present) {
        if (!culprit.empty()) {
            const bool newly_quarantined = (quarantined_.count(culprit) == 0);
            last_culprit_mod_ = culprit;
            last_crash_phase_ = phase;
            last_crash_signal_ = signal_num;
            targeted_quarantine_applied_ = newly_quarantined;

            QuarantineRecord rec;
            rec.mod_id = culprit;
            rec.error_count = newly_quarantined ? 1u : (quarantined_[culprit].error_count + 1u);
            if (signal_file_present) {
                rec.reason = "Auto-quarantined after native crash (signal=" +
                             std::to_string(signal_num) + ", phase=" +
                             (phase.empty() ? "unknown" : phase) + ")";
            } else {
                rec.reason = "Auto-quarantined after crash during previous boot";
            }
            quarantined_[culprit] = std::move(rec);
            save_quarantines_locked();
            if (logger_) {
                logger_->log(ARK_LOG_WARN, "CrashGuard",
                             "Targeted quarantine applied for offending mod '" + culprit +
                                 "' (signal=" + std::to_string(signal_num) +
                                 ", phase=" + (phase.empty() ? "unknown" : phase) + ")");
            }
        } else if (signal_file_present) {
            last_crash_phase_ = phase;
            last_crash_signal_ = signal_num;
        }

        if (!boot_completed_) {
            ++consecutive_crashes_;
        } else if (!targeted_quarantine_applied_) {
            // Post-boot unattributed native crash still counts toward Safe Mode protection
            ++consecutive_crashes_;
        }
    }

    const bool enter_safe_mode =
        (!targeted_quarantine_applied_ && consecutive_crashes_ >= kSafeModeThreshold) ||
        (consecutive_crashes_ >= kMaxAttributedCrashesBeforeSafeMode);

    if (forced_one_shot_safe_mode) {
        safe_mode_ = true;
        safe_mode_reason_ = forced_safe_mode_reason;
        consecutive_crashes_ = 0;
        // One-shot Safe Mode keeps the sentinel stable so the following launch resumes normal boot.
        boot_completed_ = true;
        active_loading_mod_.clear();
        save_sentinel_locked();
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "CrashGuard",
                         "ONE-SHOT SAFE MODE ACTIVE (" + safe_mode_reason_ + "): skipping all mods & inline hooks");
        }
    } else if (enter_safe_mode) {
        safe_mode_ = true;
        safe_mode_reason_ = "Triggered after " + std::to_string(consecutive_crashes_) +
                            " consecutive incomplete boots";
        if (logger_) {
            logger_->log(ARK_LOG_ERROR, "CrashGuard",
                         "SAFE MODE ACTIVE (" + safe_mode_reason_ + "): skipping all mods & inline hooks");
        }
        boot_completed_ = false;
        active_loading_mod_.clear();
        save_sentinel_locked();
    } else {
        safe_mode_ = false;
        safe_mode_reason_.clear();
        // Mark current boot as in-progress until mark_boot_stable() runs on MainMenuScene
        boot_completed_ = false;
        active_loading_mod_.clear();
        save_sentinel_locked();
    }

    return BootGuardStatus{safe_mode_,
                           safe_mode_exit_scheduled_,
                           consecutive_crashes_,
                           last_culprit_mod_,
                           last_crash_phase_,
                           last_crash_signal_,
                           targeted_quarantine_applied_,
                           safe_mode_reason_};
}

void CrashGuard::mark_boot_stable() {
    std::lock_guard lock(mutex_);
    boot_completed_ = true;
    consecutive_crashes_ = 0;
    active_loading_mod_.clear();
    save_sentinel_locked();
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "CrashGuard", "Boot marked STABLE (MainMenu reached)");
    }
}

void CrashGuard::set_active_loading_mod(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    active_loading_mod_ = std::string(mod_id);
    save_sentinel_locked();
}

void CrashGuard::clear_active_loading_mod() {
    std::lock_guard lock(mutex_);
    active_loading_mod_.clear();
    save_sentinel_locked();
}

bool CrashGuard::record_mod_error(std::string_view mod_id, std::string_view reason, bool fatal) {
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    const std::string id(mod_id);
    uint32_t& count = runtime_error_counts_[id];
    ++count;

    if (fatal || count >= kMaxRuntimeErrors) {
        QuarantineRecord rec;
        rec.mod_id = id;
        rec.error_count = count;
        rec.reason = std::string(reason);
        quarantined_[id] = std::move(rec);
        last_culprit_mod_ = id;
        save_quarantines_locked();
        if (logger_) {
            logger_->log(ARK_LOG_ERROR, "CrashGuard",
                         "Quarantined mod '" + id + "' (errors=" + std::to_string(count) +
                             "): " + std::string(reason));
        }
        return true;
    }
    return false;
}

bool CrashGuard::is_quarantined(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    return quarantined_.count(std::string(mod_id)) > 0;
}

std::optional<QuarantineRecord> CrashGuard::quarantine_info(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    auto it = quarantined_.find(std::string(mod_id));
    if (it == quarantined_.end()) return std::nullopt;
    return it->second;
}

std::vector<QuarantineRecord> CrashGuard::quarantined_mods() const {
    std::lock_guard lock(mutex_);
    std::vector<QuarantineRecord> out;
    out.reserve(quarantined_.size());
    for (const auto& [_, rec] : quarantined_) {
        out.push_back(rec);
    }
    std::sort(out.begin(), out.end(),
              [](const QuarantineRecord& a, const QuarantineRecord& b) { return a.mod_id < b.mod_id; });
    return out;
}

bool CrashGuard::clear_quarantine(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    const std::string id(mod_id);
    runtime_error_counts_.erase(id);
    if (quarantined_.erase(id) > 0) {
        save_quarantines_locked();
        return true;
    }
    return false;
}

void CrashGuard::clear_all_quarantines() {
    std::lock_guard lock(mutex_);
    runtime_error_counts_.clear();
    quarantined_.clear();
    save_quarantines_locked();
}

void CrashGuard::exit_safe_mode() {
    std::lock_guard lock(mutex_);
    consecutive_crashes_ = 0;
    boot_completed_ = true;
    safe_mode_exit_scheduled_ = safe_mode_;
    save_sentinel_locked();
    if (logger_ && safe_mode_) {
        logger_->log(ARK_LOG_INFO, "CrashGuard",
                     "Safe Mode exit scheduled for next boot (restart required; existing quarantines preserved)");
    }
}

bool CrashGuard::in_safe_mode() const {
    std::lock_guard lock(mutex_);
    return safe_mode_;
}

bool CrashGuard::safe_mode_exit_scheduled() const {
    std::lock_guard lock(mutex_);
    return safe_mode_exit_scheduled_;
}

BootGuardStatus CrashGuard::status() const {
    std::lock_guard lock(mutex_);
    return BootGuardStatus{safe_mode_,
                           safe_mode_exit_scheduled_,
                           consecutive_crashes_,
                           last_culprit_mod_,
                           last_crash_phase_,
                           last_crash_signal_,
                           targeted_quarantine_applied_,
                           safe_mode_reason_};
}

} // namespace ark::runtime
