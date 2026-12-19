#pragma once

#include "ark/core/activation.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ark_api.h"

namespace ark::runtime {

struct CustomChartEntry {
    std::string owner_mod_id;
    std::string song_id;
    std::string pack_id;
    std::string song_json_object; /* Valid JSON object for songs/songlist "songs" array */
    std::string pack_json_object; /* Optional JSON object for songs/packlist "packs" array */
    std::string chart_host_dir;   /* Host directory containing 0.aff/1.aff/2.aff, base.ogg, base.jpg */
    int32_t priority = 100;
    core::OwnerToken activation = core::current_owner();
};

struct CatalogMergeResult {
    bool ok = false;
    size_t merged_songs = 0;
    size_t merged_packs = 0;
    std::string merged_songlist_path;
    std::string merged_packlist_path;
    std::string error;
};

/**
 * Narrow Pure-Virtual Service Port for Custom Chart Registration (`catalog`).
 */
class ICustomChartPort {
public:
    static constexpr std::string_view kPortName = "ICustomChartPort";

    virtual ~ICustomChartPort() = default;

    virtual bool register_chart(CustomChartEntry entry, std::string* out_error = nullptr) = 0;
    virtual void unregister_mod(std::string_view mod_id) = 0;
    virtual void clear() = 0;
    [[nodiscard]] virtual size_t chart_count() const = 0;
    [[nodiscard]] virtual std::vector<CustomChartEntry> charts() const = 0;
};

} // namespace ark::runtime
