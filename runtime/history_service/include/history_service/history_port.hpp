#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ark::runtime {

enum class ClearLamp : int32_t {
    None        = 0,
    TrackLost   = 1,
    EasyClear   = 2,
    NormalClear = 3,
    HardClear   = 4,
    FullRecall  = 5,
    PureMemory  = 6,
};

struct HistoryBestRecord {
    std::string song_id;
    int32_t difficulty = 0;
    int32_t best_score = 0;
    ClearLamp best_lamp = ClearLamp::None;
    std::string best_grade = "D";
    int32_t max_pure = 0;
    int32_t pure = 0;
    int32_t far = 0;
    int32_t lost = 0;
    int32_t max_combo = 0;
    uint32_t play_count = 0;
    uint32_t clear_count = 0;
    int64_t updated_epoch = 0;
};

// recent_runs is memory-only. The v1 document stores aggregates, not runs.
enum class BestCommit : uint8_t { None, MemoryOnly, Saved, Failed, ProfileChanged };
struct CompletedRunRecord {
    std::string song_id;
    std::string pack_id;
    int32_t difficulty = 0;
    int32_t game_mode = 0;
    int32_t partner_id = 0;
    int32_t score = 0;
    int32_t max_pure = 0;
    int32_t pure = 0;
    int32_t far = 0;
    int32_t lost = 0;
    int32_t max_combo = 0;
    float hp = 0.0f;
    ClearLamp clear_lamp = ClearLamp::None;
    std::string grade = "D";
    bool is_new_best = false;
    bool is_new_lamp = false;
    bool not_saved = true;
    bool is_custom_song = false;
    bool skip_best_update = false;
    int64_t timestamp = 0;
    uint64_t run_id = 0;
    uint64_t profile_scope = 0;
    uint64_t request_id = 0, scene_generation = 0, catalog_revision = 0;
    std::string asset_revision;
    BestCommit best_commit = BestCommit::None;
};

struct OfflineProfileSummary {
    std::string display_name = "Offline Player";
    int32_t selected_partner_id = 0;
    uint64_t total_plays = 0;
    uint64_t total_clears = 0;
    uint64_t total_full_recalls = 0;
    uint64_t total_pure_memories = 0;
    uint64_t unique_charts_played = 0;
};

// The version is local to this history service. Even reselecting the same
// partner invalidates a launch prepared against an earlier choice.
struct PartnerSelection {
    int32_t id = 0;
    uint64_t version = 0;
};

/**
 * Narrow Pure-Virtual Service Port for Offline History & Profile Storage (`storage`).
 */
class IHistoryPort {
public:
    static constexpr std::string_view kPortName = "IHistoryPort";

    virtual ~IHistoryPort() = default;

    // Process-local storage instance. Names and partner choices are not identities.
    [[nodiscard]] virtual uint64_t profile_scope() const noexcept { return 0; }
    [[nodiscard]] virtual uint64_t score_revision() const noexcept { return 0; }
    virtual CompletedRunRecord record_run(CompletedRunRecord run, int32_t gauge_type = 0) = 0;
    [[nodiscard]] virtual std::optional<HistoryBestRecord> get_best(std::string_view song_id,
                                                                    int32_t difficulty) const = 0;
    [[nodiscard]] virtual std::vector<HistoryBestRecord> list_bests(std::string_view song_id_filter = {}) const = 0;
    [[nodiscard]] virtual std::vector<CompletedRunRecord> recent_runs(size_t limit = 20) const = 0;
    [[nodiscard]] virtual std::optional<CompletedRunRecord> last_completed_run() const = 0;
    virtual bool clear_chart_record(std::string_view song_id, int32_t difficulty) = 0;
    virtual bool merge_best_record(const HistoryBestRecord& rec) {
        (void)rec;
        return false;
    }

    [[nodiscard]] virtual OfflineProfileSummary profile() const = 0;
    virtual void set_display_name(std::string_view name) = 0;
    virtual void set_selected_partner(int32_t partner_id) = 0;
    [[nodiscard]] virtual bool try_set_selected_partner(int32_t partner_id, uint64_t expected_version) = 0;
    [[nodiscard]] virtual PartnerSelection partner_selection() const = 0;
    [[nodiscard]] int32_t selected_partner() const { return partner_selection().id; }
};

[[nodiscard]] std::string compute_history_grade(int32_t score);
[[nodiscard]] ClearLamp compute_history_clear_lamp(int32_t max_pure,
                                                   int32_t pure,
                                                   int32_t far,
                                                   int32_t lost,
                                                   float hp,
                                                   int32_t gauge_type = 0);
[[nodiscard]] const char* history_clear_lamp_name(ClearLamp lamp) noexcept;
[[nodiscard]] ClearLamp parse_history_clear_lamp(std::string_view name) noexcept;

} // namespace ark::runtime
