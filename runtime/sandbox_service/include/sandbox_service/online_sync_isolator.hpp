#pragma once

#include <array>
#include <deque>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "game/views/memory_view.hpp"
#include "sandbox_service/isolation_port.hpp"

namespace ark::runtime {

struct OnlineIsolationSignatureStatus {
    bool online_eligible_ok = false;
    bool cloud_scores_ok = false;
    bool cloud_clears_ok = false;
    bool reload_score_rows_ok = false;
    bool rebuild_score_objects_ok = false;
    bool score_manager_get_score_ok = false;
    bool score_manager_get_clear_ok = false;
    bool score_manager_save_score_ok = false;
    bool score_manager_save_clear_ok = false;
    bool game_result_create_ok = false;
    bool normal_submit_ok = false;
    bool normal_offline_ok = false;
    bool http_send_ok = false;
    size_t result_submits_matched = 0;
    size_t result_offlines_matched = 0;
    size_t result_builders_matched = 0;
    bool result_builders_ok = false;

    [[nodiscard]] bool all_ok() const noexcept {
        return online_eligible_ok && cloud_scores_ok && cloud_clears_ok &&
               reload_score_rows_ok && rebuild_score_objects_ok &&
               normal_submit_ok && normal_offline_ok && http_send_ok &&
               result_submits_matched == 7 && result_offlines_matched == 7 &&
               result_builders_ok;
    }

    [[nodiscard]] bool native_isolated_scores_ok() const noexcept {
        return score_manager_get_score_ok && score_manager_get_clear_ok &&
               score_manager_save_score_ok && score_manager_save_clear_ok &&
               game_result_create_ok;
    }
};

/**
 * OnlineSyncIsolator - Strict Two-Tier Offline Sandbox & Leaderboard Isolation Guard.
 *
 * Tier A (NOT SAVED Latch):
 *  - Hooks all 5 native result-panel builders (`0x1489FA8`, `0x1063CF0`, `0xF57350`, `0xB87EBC`,
 *    `0x777364`) to write `ResultData + 172 = 1`, which BOTH displays `notsaved_back`/`notsaved_text`
 *    AND prevents local SQLite score persistence at `0x1337E1C` + online upload at `0x1337EB0`.
 *  - Latched from chart construction time so disabling Practice/SpecialChallenge mid-run cannot
 *    un-taint an already modified session.
 *
 * Tier B (Custom Song Local-Only Retention & Cloud Protection):
 *  - Hooks `ScorePolicy::online_eligible` (`0x184D530`) and `ScorePolicy::normal_submit`
 *    (`0x0BF10F8` -> `normal_offline` `0x11A5D80`) so protected custom songs never upload to servers.
 *  - Hooks `ScorePolicy::cloud_scores` (`0x106F5CC`) and `ScorePolicy::cloud_clears` (`0x0FDB150`)
 *    with a 336-byte shadow-vector filter stripping custom song IDs before cloud serialization.
 *  - Provides transactional (`SAVEPOINT`) custom-song SQLite score/clear purge + in-memory cache
 *    rebuild (`reload_score_rows` + `rebuild_score_objects`) + durable retry queue (strictly
 *    refusing official song IDs).
 *
 * Does NOT touch DRM, purchases, or official paid-pack unlocks.
 */
class OnlineSyncIsolator : public ISandboxIsolationPort {
public:
    explicit OnlineSyncIsolator(core::ILogger* logger = nullptr);
    ~OnlineSyncIsolator() override;

    /* Validate custom song IDs (alphanumeric, '_', '-', 1..96 chars) */
    static bool is_valid_song_id(std::string_view song_id) noexcept;

    /* Check if a return RVA belongs to the verified post-panel result upload checks (all 8 ResultScenes) */
    static bool is_result_upload_check_rva(uintptr_t return_rva,
                                           const bindings::ResolvedBindings& bindings) noexcept;
    static bool is_result_upload_check_rva(uintptr_t return_rva) noexcept;

    /* Check if a native HttpClient request is a score submission POST (/score/song) */
    static bool is_score_upload_http_request(int32_t req_type, std::string_view url) noexcept;

    /* Check if a native HttpClient request is a partner/character mutation (/user/me/character*) */
    static bool is_character_sync_http_request(int32_t req_type, std::string_view url) noexcept;

    /* Returns true if URL targets an official *.lowiro.com host (always strictly isolated). */
    static bool is_official_server_url(std::string_view url) noexcept;

    /* Verify all online-isolation & NOT SAVED native entry signatures on the host binary */
    [[nodiscard]] OnlineIsolationSignatureStatus verify_host_signatures(const core::IBinaryImage& image) const;

    /**
     * Installs all 9 chained inline hooks via `NativeHookRegistry` (5 NOT SAVED result
     * builders + online_eligible + normal_submit + cloud_scores + cloud_clears) and resolves
     * host SQLite symbols for safe custom-song score cleanup.
     */
    bool install_chained_hooks(const core::IBinaryImage& image, core::NativeHookRegistry& registry);

    void uninstall_inline_hooks();
    [[nodiscard]] bool inline_hooks_installed() const noexcept override { return inline_installed_; }
    [[nodiscard]] IsolationRuntimeStatus runtime_status() const override;

    /* Sandbox mode (ARK_SANDBOX_OFFLINE unconditionally blocks ALL score uploads to official servers) */
    void set_sandbox_mode(ArkSandboxMode mode);
    [[nodiscard]] ArkSandboxMode sandbox_mode() const noexcept override;

    /* Network mode & optional verified non-official Community Server policy.
     * Official *.lowiro.com traffic ALWAYS ignores community relaxations. */
    void set_network_mode(ArkNetworkMode mode, const CommunityIsolationPolicy& policy = {}) override;
    [[nodiscard]] ArkNetworkMode network_mode() const noexcept override;
    [[nodiscard]] CommunityIsolationPolicy community_policy() const;

    /* Two-tier custom song score policy */
    void set_custom_song_score_policy(CustomSongScorePolicy policy) override;
    [[nodiscard]] CustomSongScorePolicy custom_song_score_policy() const override;

    /* Official song ID guard set (loaded from pristine songs/songlist; strictly protected from purge) */
    void set_official_song_ids(std::set<std::string> official_ids) override;
    [[nodiscard]] bool is_official_song(std::string_view song_id) const override;

    /* Custom / sandbox song registry (automatically excluded from cloud sync & online submit) */
    bool register_protected_song(std::string_view song_id, bool keep_local_scores = false) override;
    std::vector<bool> register_protected_songs_batch(const std::vector<std::pair<std::string, bool>>& entries) override;
    void set_local_score_ids_path(std::string file_path);
    void set_st3_backup_dir(std::string dir_path);
    void register_protected_songs(const std::vector<std::string>& song_ids);
    bool unregister_protected_song(std::string_view song_id) override;
    [[nodiscard]] bool is_protected_song(std::string_view song_id) const override;
    [[nodiscard]] size_t protected_song_count() const;

    /* Gameplay session tracking */
    void begin_gameplay_session_for_scene(void* scene_ptr) override;
    void begin_gameplay_session(std::string_view song_id, void* scene_ptr = nullptr) override;
    void end_gameplay_session(const void* expected_scene = nullptr) override;
    [[nodiscard]] std::string active_song_id() const override;
    void set_last_result_song_id(std::string_view song_id);
    [[nodiscard]] std::string last_result_song_id() const;
    void drain_retired_synthetic_results(bool include_active = false);

    /* Internal logging helper for blocked uploads & NOT SAVED latches */
    void log_isolation_event(std::string_view stage, std::string_view detail) const;

    /* Session modification flags (sticky latch until next clean begin_gameplay_session) */
    void bind_result_run(const void* scene, uint64_t id, uint64_t generation,
                         int32_t difficulty, uint64_t revision) override;
    void bind_result_profile(uint64_t id, uint64_t scope) override;
    std::optional<ResultReceipt> claim_result(uint64_t id, std::string_view song,
                                              int32_t difficulty, uint64_t revision) override;
    void complete_result(const ResultReceipt& evidence) override;
    [[nodiscard]] std::optional<ResultReceipt> result_receipt(uint64_t id = 0) const override;
    [[nodiscard]] bool has_result_session() const override;
    [[nodiscard]] bool block_native_write(std::string_view song_id) const;
    bool protect_write(const void* scene, uint64_t run, std::string_view reason) override;
    bool protect_build(std::string_view reason) override;
    void mark_session_modified(std::string_view reason) override;
    void latch_chart_not_saved(std::string_view reason) override;
    void bind_presented_chart(std::string_view song, int32_t difficulty) override;
    void latch_chart_feature(std::string_view reason) override;
    bool protect_chart_feature(std::string_view reason) override;
    void set_force_not_saved(bool force) override;
    [[nodiscard]] bool is_session_modified() const override;
    [[nodiscard]] bool is_force_not_saved() const;
    [[nodiscard]] std::vector<std::string> modification_reasons() const override;

    /**
     * Tier A predicate: returns true if `ResultData + 172` MUST be set to 1 (displaying NOT SAVED
     * and blocking native local SQLite persistence).
     */
    [[nodiscard]] bool should_force_result_not_saved(std::string_view song_id = {}, const void* expected_scene = nullptr) const override;
    [[nodiscard]] bool is_gameplay_modified_not_saved(std::string_view song_id = {}) const override;
    [[nodiscard]] bool should_isolate_native_scores(std::string_view song_id) const;
    [[nodiscard]] static int32_t lamp_to_native_clear_type(int32_t clear_lamp) noexcept;
    [[nodiscard]] static int32_t native_clear_type_to_lamp(int32_t native_clear_type) noexcept;

    /**
     * Tier A + B online-submission guard predicate.
     * - If `return_rva != 0` and NOT one of the 6 verified result-upload return RVAs,
     *   returns false so unrelated network calls (settings, login) are unaffected.
     * - Returns true if `song_id` (or active_song_id) is a protected custom song, OR
     *   the current gameplay session was modified by any gameplay/practice/challenge mod,
     *   OR `force_not_saved` was explicitly set.
     */
    [[nodiscard]] bool should_block_online_submit(std::string_view song_id = {},
                                                  uintptr_t return_rva = 0) const override;

    /**
     * Defense-in-depth HTTP score upload guard predicate (called by HttpClient::send hook).
     * Even when Community Mode is active, any score POST targeting *.lowiro.com STILL obeys
     * the strict official isolation rules.
     */
    [[nodiscard]] bool should_block_http_score_upload(std::string_view target_url,
                                                      std::string_view song_id = {}) const override;

    /* Defense-in-depth guard preventing custom partner IDs (>= 10000) from syncing to official *.lowiro.com */
    void set_custom_partner_active(bool active, int32_t native_partner_id) override;
    void set_partner_catalog_active(bool active) noexcept { partner_catalog_active_.store(active); }
    [[nodiscard]] bool is_custom_partner_active() const noexcept override;
    [[nodiscard]] int32_t active_custom_partner_native_id() const noexcept override;
    [[nodiscard]] bool should_block_http_character_sync(std::string_view target_url) const override;

    /**
     * Cloud-sync filter predicate: returns true if the song record must be stripped
     * from cloud score/clear synchronization payloads.
     */
    [[nodiscard]] bool should_exclude_from_cloud_sync(std::string_view song_id) const override;

    /* Controlled engine reflection offline guard: requires ARK_SANDBOX_OFFLINE, latches NOT SAVED
     * permanently for the runtime session, and hard-blocks official *.lowiro.com traffic. */
    [[nodiscard]] bool is_reflect_isolation_latched() const override;
    [[nodiscard]] bool should_block_official_http_request(std::string_view target_url) const override;
    bool enforce_offline_reflect_guard(std::string_view mod_id,
                                       std::string_view action,
                                       bool require_native_hooks,
                                       std::string* out_error = nullptr) override;

    /* Safe Custom-Song SQLite Purge & Durable Retry Queue (NEVER touches official song IDs) */
    void set_purge_queue_path(std::string file_path);
    bool queue_custom_song_score_purge(const std::vector<std::string>& song_ids,
                                       std::string* out_error = nullptr);
    bool purge_custom_song_scores(const std::vector<std::string>& song_ids,
                                  std::string* out_error = nullptr) override;
    size_t flush_pending_score_purges(std::string* out_error = nullptr) override;
    [[nodiscard]] std::vector<std::string> pending_score_purges() const;
    [[nodiscard]] std::vector<NativeLocalScoreRecord> read_native_local_scores() const override;

    /* Phase 2B (Route A2): Zero-pollution st3 read/write router & cache */
    void sync_isolated_custom_scores(const std::vector<IsolatedScoreEntry>& entries) override;
    void upsert_isolated_custom_score(const IsolatedScoreEntry& entry) override;
    void remove_isolated_custom_score(std::string_view song_id, int32_t difficulty) override;
    [[nodiscard]] std::optional<IsolatedScoreEntry> get_isolated_custom_score(
        std::string_view song_id, int32_t difficulty) const override;
    [[nodiscard]] size_t isolated_custom_score_count() const override;
    [[nodiscard]] std::vector<std::string> list_custom_st3_song_ids() const override;
    bool backup_st3_database(std::string* out_backup_path, std::string* out_error = nullptr) const override;

    /* Hook-dispatch & lifecycle helpers (also directly unit-testable on host) */
    [[nodiscard]] std::optional<IsolatedScoreEntry> query_isolated_score_for_native(
        std::string_view song_id, int32_t difficulty) const;
    [[nodiscard]] int32_t query_isolated_clear_type_for_native(
        std::string_view song_id, int32_t difficulty) const;
    bool intercept_native_save_score(std::string_view song_id, int32_t difficulty,
                                     int32_t score, int32_t max_pure, int32_t pure,
                                     int32_t far, int32_t lost, int32_t gauge_type,
                                     float hp, int64_t date);
    bool intercept_native_save_clear_type(std::string_view song_id, int32_t difficulty,
                                          int32_t native_clear_type);
    void clear_pre_run_score_snapshot();
    void* get_or_build_synthetic_game_result(const IsolatedScoreEntry& entry);
    void set_native_isolated_scores_hooked_for_test(bool hooked) noexcept;

private:
    struct SqliteApi {
        using ExecFn        = int (*)(void*, const char*, void*, void*, char**);
        using PrepareFn     = int (*)(void*, const char*, int, void**, const char**);
        using BindTextFn    = int (*)(void*, int, const char*, int, void (*)(void*));
        using StepFn        = int (*)(void*);
        using FinalizeFn    = int (*)(void*);
        using ColumnTextFn  = const unsigned char* (*)(void*, int);
        using ColumnIntFn   = int (*)(void*, int);
        using ColumnInt64Fn = int64_t (*)(void*, int);

        ExecFn exec = nullptr;
        PrepareFn prepare = nullptr;
        BindTextFn bind_text = nullptr;
        StepFn step = nullptr;
        FinalizeFn finalize = nullptr;
        ColumnTextFn column_text = nullptr;
        ColumnIntFn column_int = nullptr;
        ColumnInt64Fn column_int64 = nullptr;

        [[nodiscard]] bool ready() const noexcept {
            return exec && prepare && bind_text && step && finalize;
        }
        [[nodiscard]] bool read_ready() const noexcept {
            return prepare && step && finalize && column_text && column_int;
        }
    };

    void bind_host_sqlite_and_helpers(const core::IBinaryImage& image);
    bool validate_purgeable_custom_id_locked(std::string_view song_id, std::string* out_error) const;
    void load_purge_queue_locked();
    void save_purge_queue_locked() const;
    bool execute_sqlite_purge_locked(const std::vector<std::string>& song_ids,
                                     bool* out_db_unavailable,
                                     std::string* out_error);

    core::ILogger* logger_ = nullptr;
    core::NativeHookRegistry* registry_ = nullptr;
    std::vector<uint64_t> chained_handles_;
    uintptr_t host_base_ = 0;
    std::array<uintptr_t, 7> result_offline_addrs_{};
    uintptr_t reload_score_rows_addr_ = 0;
    uintptr_t rebuild_score_objects_addr_ = 0;
    uintptr_t game_result_create_addr_ = 0;
    uintptr_t ref_retain_addr_ = 0;
    uintptr_t ref_release_addr_ = 0;
    SqliteApi sqlite_{};
    mutable std::mutex sqlite_mutex_;

    bool inline_installed_ = false;
    bool online_eligible_hooked_ = false;
    bool normal_submit_hooked_ = false;
    size_t result_submits_hooked_ = 0;
    bool http_send_guard_hooked_ = false;
    bool cloud_scores_hooked_ = false;
    bool cloud_clears_hooked_ = false;
    size_t result_builders_hooked_ = 0;
    bool score_manager_get_score_hooked_ = false;
    bool score_manager_get_clear_hooked_ = false;
    bool score_manager_save_score_hooked_ = false;
    bool score_manager_save_clear_hooked_ = false;
    std::atomic<bool> native_isolated_scores_hooked_{false};

    std::atomic<ArkSandboxMode> sandbox_mode_{ARK_SANDBOX_STANDARD};
    bindings::BindingsHolder bindings_{};
    std::atomic<ArkNetworkMode> network_mode_{ARK_NET_MODE_OFFICIAL};
    std::atomic<bool> custom_partner_active_{false};
    std::atomic<bool> partner_catalog_active_{false};
    std::atomic<int32_t> active_custom_partner_native_id_{-1};

    mutable std::mutex mutex_;
    CommunityIsolationPolicy community_policy_{};
    void* session_scene_ = nullptr;
    CustomSongScorePolicy custom_song_policy_ = CustomSongScorePolicy::NotSaved;
    std::set<std::string> official_songs_;
    bool official_songs_known_ = false;
    std::set<std::string> protected_songs_;
    std::set<std::string> local_score_songs_;
    std::string local_score_ids_path_;
    std::string active_song_id_;
    std::string last_result_song_id_;
    std::set<std::string> session_reasons_;
    std::set<std::string> chart_native_reasons_;
    // A second scene can prepare during the outgoing run. Only entered runs
    // receive an ID. Completed snapshots contain no game pointers or Mod leases.
    void reset_session_locked(void* scene);
    struct PresentedChart {
        std::string song;
        int32_t difficulty = -1;
        uint64_t owner = 0;
    };
    PresentedChart presented_, preparing_presentation_;
    // Cloud requests only identify songs. Keep the exclusion across scene changes.
    std::set<std::string, std::less<>> local_chart_songs_;
    void latch_build_locked(std::string_view reason, bool authored);
    bool protect_build_impl(std::string_view reason, bool authored);
    void protect_locked(std::string_view reason, bool modified, bool authored = false);
    void remember_local_chart_locked();
    [[nodiscard]] bool local_chart_locked(std::string_view song) const noexcept;
    [[nodiscard]] bool can_save_presented_chart_locked() const noexcept;
    bool custom_locked(std::string_view song) const;
    static constexpr size_t kReceiptLimit = 100;
    ResultReceipt current_;
    std::deque<ResultReceipt> previous_;
    void* preparing_scene_ = nullptr;
    std::set<std::string> preparing_reasons_;
    std::set<std::string> preparing_chart_native_reasons_;
    int64_t preparing_since_ = 0;
    bool reflect_isolation_latched_ = false;
    std::string purge_queue_path_;
    std::string st3_backup_dir_;
    std::set<std::string> pending_purges_;

    struct CachedSyntheticScore {
        IsolatedScoreEntry entry{};
        void* native_result_ptr = nullptr;
    };
    std::unordered_map<std::string, IsolatedScoreEntry> isolated_scores_;
    std::string pre_run_snapshot_song_id_;
    std::unordered_map<int32_t, IsolatedScoreEntry> pre_run_score_snapshot_;
    bool pre_run_snapshot_active_ = false;
    mutable std::mutex synthetic_cache_mutex_;
    std::unordered_map<std::string, CachedSyntheticScore> synthetic_game_results_;
    std::vector<void*> retired_synthetic_results_;
};

} // namespace ark::runtime
