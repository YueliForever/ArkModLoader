#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>

#include "chart_service/aff_document.hpp"
#include "game/resolved_bindings.hpp"
#include "note_pipeline/note_pipeline_port.hpp"

namespace ark::runtime {

struct AffCarrierKey {
    AffEventType kind = AffEventType::Custom;
    int32_t group = 0;
    int32_t time_ms = 0;
    int32_t end_ms = 0;
    std::array<float, 4> coordinates{};
    bool skyline = false;

    bool operator==(const AffCarrierKey& o) const noexcept {
        return std::tie(kind, group, time_ms, end_ms, coordinates, skyline) ==
               std::tie(o.kind, o.group, o.time_ms, o.end_ms, o.coordinates, o.skyline);
    }
    bool operator<(const AffCarrierKey& o) const noexcept {
        return std::tie(kind, group, time_ms, end_ms, coordinates, skyline) <
               std::tie(o.kind, o.group, o.time_ms, o.end_ms, o.coordinates, o.skyline);
    }
};

struct PendingAffCarrier {
    CustomNoteMetadata metadata;
    int32_t line = 0;
    void* logic_note = nullptr;
    void* carrier_arc_note = nullptr; /* synthetic 0ms skyline LogicArcNote carrying a custom ArcTap */
};

using PendingAffCarriers = std::map<AffCarrierKey, PendingAffCarrier>;
using StockNoteClassifierFn = std::function<std::optional<StockNoteKind>(const void* logic_note)>;

[[nodiscard]] float canonical_aff_coordinate(double value) noexcept;
[[nodiscard]] std::optional<AffCarrierKey> aff_carrier_key(const AffEvent& event) noexcept;

/**
 * Lowers registered custom AFF carrier statements (from `NotePipelineService::register_type`)
 * into native stock Tap / Hold / Arc / skyline-ArcTap carrier statements while preserving
 * all stock statements, directives (`allowmemes();`), and `timinggroup(...){ ... };` blocks.
 */
bool lower_custom_aff(INotePipelinePort& notes,
                      std::string_view aff_text,
                      std::string& native_aff,
                      PendingAffCarriers& pending,
                      std::string& error);

/**
 * Resolves each lowered carrier in `pending` to its compiled native `LogicNote*` inside
 * `LogicChart::m_allNotes`. Returns `true` only when every carrier matches uniquely.
 */
bool match_pending_carriers_in_logic_chart(void* logic_chart,
                                           bool is_mirror,
                                           PendingAffCarriers& pending,
                                           const StockNoteClassifierFn& classify,
                                           std::string* out_error = nullptr,
                                           const bindings::ResolvedBindings* bindings = nullptr);

/**
 * Attaches all resolved carriers (`carrier.logic_note != nullptr`) to `INotePipelinePort`
 * with `owner_chart = logic_chart` and aligns native late-miss expiry when `late_ms > 100`.
 */
size_t attach_matched_carriers(INotePipelinePort& notes,
                               void* logic_chart,
                               PendingAffCarriers& pending,
                               const StockNoteClassifierFn& classify,
                               const bindings::ResolvedBindings* bindings = nullptr);

} // namespace ark::runtime
