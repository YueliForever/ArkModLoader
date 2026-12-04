#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"

namespace ark::runtime {

struct QuarantineRecord {
    std::string mod_id;
    std::string reason;
    uint32_t error_count = 0;
};

struct BootGuardStatus {
    bool safe_mode = false;
    bool safe_mode_exit_scheduled = false;
    uint32_t consecutive_crashes = 0;
    std::string last_culprit_mod;
    std::string last_crash_phase;
    int32_t last_crash_signal = 0;
    bool targeted_quarantine_applied = false;
    std::string safe_mode_reason;
};

/**
 * CrashGuard - Bootloop Prevention, Safe Mode & Per-Mod Fault Quarantine.
 *
 * Prevents broken mods from causing infinite startup crash loops:
 *  1. `begin_boot()` checks `<cache_dir>/boot_sentinel.dat` & `<cache_dir>/last_crash.dat`.
 *     - Parses async-signal-safe `ARKCRASH1` crash breadcrumbs, versioned `ARKDOC`
 *       crash records, or legacy markers.
 *     - If a specific offending mod is cleanly attributed and newly quarantined, isolates
 *       ONLY that mod without needlessly forcing the whole host into global Safe Mode
 *       (up to `kMaxAttributedCrashesBeforeSafeMode` consecutive boot crashes).
 *     - If `consecutive_crashes >= kSafeModeThreshold` (default 2) on unattributed crashes
 *       (or >= `kMaxAttributedCrashesBeforeSafeMode` attributed boot crashes), enters Safe Mode:
 *       all mods & inline hooks are skipped so the game launches into MainMenu cleanly
 *       with the built-in Mod Manager recovery UI available.
 *  2. `record_mod_error()` tracks Lua/runtime exceptions per mod and trips quarantine
 *     automatically on fatal load errors or >= kMaxRuntimeErrors consecutive errors.
 *  3. `mark_boot_stable()` clears the crash counter once MainMenuScene enters cleanly.
 */
class CrashGuard {
public:
    static constexpr uint32_t kSafeModeThreshold = 2;
    static constexpr uint32_t kMaxAttributedCrashesBeforeSafeMode = 4;
    static constexpr uint32_t kMaxRuntimeErrors = 3;

    explicit CrashGuard(std::string cache_dir, core::ILogger* logger = nullptr);

    BootGuardStatus begin_boot();
    void mark_boot_stable();

    void set_active_loading_mod(std::string_view mod_id);
    void clear_active_loading_mod();

    /* Returns true if this error triggered quarantine for `mod_id`. */
    bool record_mod_error(std::string_view mod_id, std::string_view reason, bool fatal = false);

    [[nodiscard]] bool is_quarantined(std::string_view mod_id) const;
    [[nodiscard]] std::optional<QuarantineRecord> quarantine_info(std::string_view mod_id) const;
    [[nodiscard]] std::vector<QuarantineRecord> quarantined_mods() const;

    bool clear_quarantine(std::string_view mod_id);
    void clear_all_quarantines();
    /* Schedules exiting Safe Mode on the next cold boot while keeping the current
     * process in Safe Mode (consistent with ArkLoader and ModuleRegistry) and
     * preserving existing per-mod quarantine records. */
    void exit_safe_mode();

    [[nodiscard]] bool in_safe_mode() const;
    [[nodiscard]] bool safe_mode_exit_scheduled() const;
    [[nodiscard]] BootGuardStatus status() const;

    /* Async-signal-safe path for platform POSIX crash signal handlers (Android/iOS) */
    [[nodiscard]] std::string crash_marker_path() const;

    /* Native view-layer startup escape hatch one-shot recovery flags */
    [[nodiscard]] std::string force_safe_mode_flag_path() const;
    [[nodiscard]] std::string disable_recent_mod_flag_path() const;
    bool schedule_one_shot_safe_mode(std::string_view reason = "Startup escape hatch");
    bool schedule_disable_recent_mod(std::string_view reason = "Startup escape hatch");
    bool consume_disable_recent_mod_request(std::string* out_reason = nullptr);

private:
    void load_quarantines_locked();
    void save_quarantines_locked() const;
    void save_sentinel_locked() const;
    void load_sentinel_locked();

    std::string cache_dir_;
    core::ILogger* logger_ = nullptr;
    mutable std::mutex mutex_;

    bool boot_completed_ = false;
    bool safe_mode_ = false;
    bool safe_mode_exit_scheduled_ = false;
    uint32_t consecutive_crashes_ = 0;
    std::string active_loading_mod_;
    std::string last_culprit_mod_;
    std::string last_crash_phase_;
    int32_t last_crash_signal_ = 0;
    bool targeted_quarantine_applied_ = false;
    std::string safe_mode_reason_;
    std::unordered_map<std::string, uint32_t> runtime_error_counts_;
    std::unordered_map<std::string, QuarantineRecord> quarantined_;
};

} // namespace ark::runtime
