#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ark::runtime {

struct CatalogDifficulty {
    int32_t rating_class = 0; /* 0=PST, 1=PRS, 2=FTR, 3=BYD, 4=ETR */
    std::string chart_designer;
    std::string jacket_designer;
    int32_t rating = 0;
    bool rating_plus = false;
    bool jacket_override = false;
    bool audio_override = false;
    std::string title_override;
    std::string bpm_override;
};

struct CatalogSong {
    std::string id;
    std::unordered_map<std::string, std::string> title_localized;
    std::string artist;
    std::string bpm;
    double bpm_base = 0.0;
    std::string pack_id;      /* JSON field "set" */
    int32_t side = 0;         /* 0=Light, 1=Conflict, 2=Colorless, 3=Lephon */
    std::string bg;
    int64_t date = 0;
    std::string version;
    int32_t audio_preview = 0;
    int32_t audio_preview_end = 0;
    bool is_custom = false;
    std::vector<CatalogDifficulty> difficulties;

    [[nodiscard]] std::string display_title(std::string_view lang = "en") const;
};

struct CatalogPack {
    std::string id;
    std::unordered_map<std::string, std::string> name_localized;
    std::unordered_map<std::string, std::string> description_localized;
    std::string pack_parent;
    std::string section;
    bool custom_banner = false;
    bool is_custom = false;
    std::vector<std::string> song_ids;

    [[nodiscard]] std::string display_name(std::string_view lang = "en") const;
};

struct CatalogSongFilter {
    std::string pack_id;
    std::optional<int32_t> side;
    std::optional<int32_t> min_rating;
    std::optional<int32_t> max_rating;
    std::string query;        /* Case-insensitive substring on id, title, artist */
    bool custom_only = false;
};

/**
 * Narrow Pure-Virtual Service Port for Song/Pack Catalog & Custom Unlocks (`catalog`).
 */
class ICatalogPort {
public:
    static constexpr std::string_view kPortName = "ICatalogPort";

    virtual ~ICatalogPort() = default;

    virtual bool reload() = 0;
    [[nodiscard]] virtual bool is_loaded() const = 0;
    [[nodiscard]] virtual std::vector<CatalogPack> list_packs() const = 0;
    [[nodiscard]] virtual std::optional<CatalogPack> get_pack(std::string_view pack_id) const = 0;
    [[nodiscard]] virtual std::vector<CatalogSong> list_songs(const CatalogSongFilter& filter = {}) const = 0;
    [[nodiscard]] virtual std::optional<CatalogSong> get_song(std::string_view song_id) const = 0;
    [[nodiscard]] virtual std::optional<CatalogSong> get_local_custom_song(std::string_view song_id) const = 0;
    [[nodiscard]] virtual std::optional<std::set<std::string>> list_original_song_ids() const = 0;

    [[nodiscard]] virtual std::string get_chart_path(std::string_view song_id, int32_t rating_class) const = 0;
    [[nodiscard]] virtual std::string get_jacket_path(std::string_view song_id, int32_t rating_class = -1) const = 0;
    [[nodiscard]] virtual std::string get_audio_path(std::string_view song_id, int32_t rating_class = -1) const = 0;
    [[nodiscard]] virtual std::optional<std::string> read_aff(std::string_view song_id, int32_t rating_class) const = 0;

    virtual bool record_play_progress(std::string_view played_song_id, int32_t score, bool cleared) = 0;
    [[nodiscard]] virtual bool evaluate_song_unlocked(std::string_view song_id,
                                                      std::string* out_hint = nullptr) const = 0;
};

} // namespace ark::runtime
