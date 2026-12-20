#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "history_service/history_port.hpp"

namespace ark::runtime {

/**
 * Isolated Offline History & Profile Domain (`HistoryService`).
 */
class HistoryService : public IHistoryPort {
public:
    [[nodiscard]] uint64_t score_revision() const noexcept override { return score_revision_.load(); }
    static constexpr size_t kMaxRecentRuns = 100u;

    explicit HistoryService(std::string storage_file_path = {},
                            core::ILogger* logger = nullptr);
    ~HistoryService() override = default;

    static std::string compute_grade(int32_t score);
    static ClearLamp compute_clear_lamp(int32_t max_pure,
                                        int32_t pure,
                                        int32_t far,
                                        int32_t lost,
                                        float hp,
                                        int32_t gauge_type = 0);
    static const char* clear_lamp_name(ClearLamp lamp) noexcept;
    static ClearLamp parse_clear_lamp(std::string_view name) noexcept;

    [[nodiscard]] uint64_t profile_scope() const noexcept override { return scope_.load(); }
    void set_result_guard(std::function<bool()> guard) { std::lock_guard lock(mutex_); result_guard_ = std::move(guard); }
    CompletedRunRecord record_run(CompletedRunRecord run, int32_t gauge_type = 0) override;

    [[nodiscard]] std::optional<HistoryBestRecord> get_best(std::string_view song_id,
                                                            int32_t difficulty) const override;
    [[nodiscard]] std::vector<HistoryBestRecord> list_bests(std::string_view song_id_filter = {}) const override;
    [[nodiscard]] std::vector<CompletedRunRecord> recent_runs(size_t limit = 20) const override;
    [[nodiscard]] std::optional<CompletedRunRecord> last_completed_run() const override;
    bool clear_chart_record(std::string_view song_id, int32_t difficulty) override;

    [[nodiscard]] OfflineProfileSummary profile() const override;
    void set_display_name(std::string_view name) override;
    void set_selected_partner(int32_t partner_id) override;
    [[nodiscard]] bool try_set_selected_partner(int32_t partner_id, uint64_t expected_version) override;
    [[nodiscard]] PartnerSelection partner_selection() const override;

    using ChangeCallback = std::function<void(const HistoryBestRecord* updated,
                                              std::string_view removed_song_id,
                                              int32_t removed_difficulty)>;

    void set_change_callback(ChangeCallback cb);
    bool merge_best_record(const HistoryBestRecord& rec) override;
    bool merge_best_records_batch(const std::vector<HistoryBestRecord>& recs, size_t* out_merged = nullptr);

    bool save() const;
    bool load();

private:
    bool save_profile(uint64_t expected) const;
    static std::string make_key(std::string_view song_id, int32_t difficulty);
    static std::string unescape_field(std::string_view s);
    bool update_partner(int32_t partner_id, std::optional<uint64_t> expected_version);
    void assign_partner_locked(int32_t partner_id);

    std::atomic<uint64_t> score_revision_{1};
    static inline std::atomic<uint64_t> next_scope_{1};
    std::atomic<uint64_t> scope_{next_scope_.fetch_add(1)};
    std::function<bool()> result_guard_;
    mutable std::mutex file_mutex_;
    std::string storage_path_;
    mutable std::mutex mutex_;
    std::string display_name_ = "Offline Player";
    PartnerSelection partner_;
    std::unordered_map<std::string, HistoryBestRecord> bests_;
    std::vector<CompletedRunRecord> recent_;
    std::optional<CompletedRunRecord> last_run_;
    ChangeCallback change_cb_;
};

} // namespace ark::runtime
