#include "chart_service/aff_carrier_lowering.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <utility>

#include "game/views/gameplay_views.hpp"

namespace ark::runtime {

float canonical_aff_coordinate(double value) noexcept {
    return static_cast<float>(std::round(value * 100.0) / 100.0);
}

std::optional<AffCarrierKey> aff_carrier_key(const AffEvent& event) noexcept {
    AffCarrierKey key{event.type, event.timing_group, event.time_ms, event.end_time_ms};
    if ((event.type == AffEventType::Tap || event.type == AffEventType::Hold) &&
        event.lane >= 0 && event.lane < 6) {
        key.coordinates[0] = std::trunc(event.lane);
        return key;
    }
    if (event.type != AffEventType::Arc || !std::isfinite(event.x1) || !std::isfinite(event.y1) ||
        !std::isfinite(event.x2) || !std::isfinite(event.y2)) {
        return std::nullopt;
    }
    key.coordinates = {canonical_aff_coordinate(event.x1), canonical_aff_coordinate(event.y1),
                       canonical_aff_coordinate(event.x2), canonical_aff_coordinate(event.y2)};
    key.skyline = event.is_skyline;
    return key;
}

bool lower_custom_aff(INotePipelinePort& notes,
                      std::string_view aff_text,
                      std::string& native_aff,
                      PendingAffCarriers& pending,
                      std::string& error) {
    auto document = AffDocument::parse(aff_text);
    std::set<AffCarrierKey> occupied;
    for (const auto& event : document.events) {
        if (const auto key = aff_carrier_key(event)) occupied.insert(*key);
    }

    for (auto& event : document.events) {
        if (event.type != AffEventType::Custom) continue;
        const auto carrier = notes.registered_aff_carrier(event.custom_keyword);
        if (!carrier) continue;
        const std::string context = "AFF line " + std::to_string(event.source_line) +
                                    " (" + event.custom_keyword + "): ";
        auto meta = notes.dispatch_aff_event(
            {event.custom_keyword, event.custom_args, event.source_line, event.time_ms, event.timing_group});
        if (!meta) {
            error = context + "parser rejected the event or returned an invalid hitbox";
            return false;
        }
        const bool sustained = *carrier == StockNoteKind::Hold || *carrier == StockNoteKind::Arc;
        if (sustained && meta->end_timing_ms <= meta->timing_ms) {
            error = context + "end_ms must be after time_ms";
            return false;
        }

        event.time_ms = meta->timing_ms;
        event.end_time_ms = sustained ? meta->end_timing_ms : meta->timing_ms;
        meta->end_timing_ms = event.end_time_ms;
        if (*carrier == StockNoteKind::Tap || *carrier == StockNoteKind::Hold) {
            const AffEventType carrier_type =
                *carrier == StockNoteKind::Hold ? AffEventType::Hold : AffEventType::Tap;
            auto lane_free = [&](int32_t cand) -> bool {
                AffEvent probe = event;
                probe.type = carrier_type;
                probe.lane = static_cast<float>(cand);
                const auto probe_key = aff_carrier_key(probe);
                return probe_key && !occupied.contains(*probe_key);
            };
            int32_t chosen_lane = -1;
            const bool has_custom_bounds = !meta->track_lane_id.empty() || meta->hitbox.has_value();
            if (meta->carrier_lane && *meta->carrier_lane >= 0 && *meta->carrier_lane <= 5) {
                if (lane_free(*meta->carrier_lane) || !has_custom_bounds) {
                    chosen_lane = *meta->carrier_lane;
                }
            }
            if (chosen_lane < 0 && has_custom_bounds) {
                // Auto-assign a free native carrier lane when omitted or colliding for custom-hitbox
                // or custom-lane notes, preferring standard 4K lanes [1..4] before 6K outer lanes [0, 5].
                static constexpr int32_t kCandidateLanes[] = {1, 2, 3, 4, 0, 5};
                for (const int32_t cand : kCandidateLanes) {
                    if (lane_free(cand)) {
                        chosen_lane = cand;
                        break;
                    }
                }
            }
            if (chosen_lane < 0 || chosen_lane > 5) {
                error = context + "parser must return an integer carrier lane from 0 to 5";
                return false;
            }
            meta->carrier_lane = chosen_lane;
            event.type = carrier_type;
            event.lane = static_cast<float>(chosen_lane);
        } else {
            event.type = AffEventType::Arc;
            event.arctype.clear();
            event.is_skyline = *carrier == StockNoteKind::ArcTap;
            event.x1 = canonical_aff_coordinate(meta->x_start);
            event.y1 = canonical_aff_coordinate(meta->y_coord);
            event.x2 = event.is_skyline ? event.x1 : canonical_aff_coordinate(meta->x_end);
            event.y2 = event.is_skyline ? event.y1 : canonical_aff_coordinate(meta->y_end.value_or(meta->y_coord));
            if (event.is_skyline) event.arctaps = {event.time_ms};
        }

        const auto key = aff_carrier_key(event);
        if (!key) {
            error = context + "carrier coordinates must be finite";
            return false;
        }
        if (!occupied.insert(*key).second) {
            error = context + "carrier duplicates a note in the same timing group";
            return false;
        }
        pending.emplace(*key, PendingAffCarrier{std::move(*meta), event.source_line, nullptr, nullptr});
    }
    if (!pending.empty()) native_aff = document.serialize();
    return true;
}

bool match_pending_carriers_in_logic_chart(void* logic_chart,
                                           bool is_mirror,
                                           PendingAffCarriers& pending,
                                           const StockNoteClassifierFn& classify,
                                           std::string* out_error,
                                           const bindings::ResolvedBindings* bindings) {
    if (pending.empty()) return true;
    if (!logic_chart || !classify) {
        if (out_error) *out_error = "Missing LogicChart or note classifier for custom AFF carrier matching";
        return false;
    }

    const auto& b = bindings ? *bindings : bindings::ResolvedBindings::baseline();
    const bindings::LogicChartView chart_view(logic_chart, b);
    const auto begin_addr = reinterpret_cast<uintptr_t>(chart_view.all_notes_begin());
    const auto end_addr = reinterpret_cast<uintptr_t>(chart_view.all_notes_end());
    if (!begin_addr || end_addr < begin_addr || (end_addr - begin_addr) % sizeof(void*) != 0 ||
        (end_addr - begin_addr) / sizeof(void*) > 65536u) {
        if (out_error) *out_error = "Compiled chart has an invalid native note range";
        return false;
    }

    const auto* begin = reinterpret_cast<void* const*>(begin_addr);
    const auto* end = reinterpret_cast<void* const*>(end_addr);
    for (auto it = begin; it != end; ++it) {
        void* note = *it;
        if (!note) continue;
        const auto kind = classify(note);
        if (!kind || (*kind != StockNoteKind::Tap && *kind != StockNoteKind::Hold && *kind != StockNoteKind::Arc)) {
            continue;
        }
        const bindings::LogicNoteView note_view(note, b);
        const auto position = note_view.start_pos();
        if (!position) continue;
        AffCarrierKey key{AffEventType::Arc,
                          note_view.timing_group_idx(),
                          note_view.start_time_ms(),
                          note_view.end_time_ms()};
        if (*kind == StockNoteKind::Arc) {
            const bindings::LogicArcNoteView arc_view(note, b);
            const auto end_position = arc_view.end_pos();
            if (!end_position) continue;
            const double start_x = position.sky_touch();
            const double end_x = end_position.sky_touch();
            key.coordinates = {canonical_aff_coordinate(is_mirror ? 1.0 - start_x : start_x),
                               canonical_aff_coordinate(arc_view.start_y_factor()),
                               canonical_aff_coordinate(is_mirror ? 1.0 - end_x : end_x),
                               canonical_aff_coordinate(arc_view.end_y_factor())};
            if (!std::all_of(key.coordinates.begin(), key.coordinates.end(),
                             [](float value) { return std::isfinite(value); })) {
                continue;
            }
            key.skyline = arc_view.void_type() != 0;
        } else {
            const int32_t native_lane = position.touch_lane();
            if (native_lane < 1 || native_lane > 6) continue;
            key.kind = *kind == StockNoteKind::Tap ? AffEventType::Tap : AffEventType::Hold;
            key.coordinates[0] = static_cast<float>(is_mirror ? 6 - native_lane : native_lane - 1);
        }

        const auto match = pending.find(key);
        if (match == pending.end()) continue;
        if (match->second.logic_note) {
            if (out_error) {
                *out_error = "Ambiguous native carrier for AFF line " + std::to_string(match->second.line);
            }
            return false;
        }
        if (key.skyline) {
            const bindings::LogicArcNoteView arc_view(note, b);
            void* const* taps = arc_view.arctaps_begin();
            const auto first = reinterpret_cast<uintptr_t>(taps);
            const auto last = reinterpret_cast<uintptr_t>(arc_view.arctaps_end());
            void* tap = first && last >= first && last - first == sizeof(void*) ? taps[0] : nullptr;
            if (!tap || classify(tap) != StockNoteKind::ArcTap ||
                bindings::LogicNoteView(tap, b).start_time_ms() != key.time_ms) {
                if (out_error) {
                    *out_error = "Expected one matching ArcTap in the carrier for AFF line " +
                                 std::to_string(match->second.line);
                }
                return false;
            }
            match->second.carrier_arc_note = note;
            note = tap;
        }
        match->second.logic_note = note;
    }

    for (const auto& [_, carrier] : pending) {
        if (!carrier.logic_note) {
            if (out_error) {
                *out_error = "Missing native carrier for AFF line " + std::to_string(carrier.line);
            }
            return false;
        }
    }
    return true;
}

size_t attach_matched_carriers(INotePipelinePort& notes,
                               void* logic_chart,
                               PendingAffCarriers& pending,
                               const StockNoteClassifierFn& classify,
                               const bindings::ResolvedBindings* bindings) {
    const auto& b = bindings ? *bindings : bindings::ResolvedBindings::baseline();
    size_t attached = 0;
    for (auto& [_, carrier] : pending) {
        void* logic_ptr = carrier.logic_note;
        if (!logic_ptr) continue;
        carrier.metadata.owner_chart = logic_chart;
        notes.attach_logic_note(logic_ptr, std::move(carrier.metadata));
        if (carrier.carrier_arc_note) {
            notes.mark_synthetic_carrier_arc(carrier.carrier_arc_note, logic_chart);
        }
        ++attached;
        // Align native late-miss expiry ([tap + 0x1c] + 100 in 0xcea958) when custom late_ms > 100.
        const auto nk = classify ? classify(logic_ptr) : std::nullopt;
        if (nk == StockNoteKind::Tap || nk == StockNoteKind::ArcTap) {
            if (const auto win = notes.judgement_window_for_note(logic_ptr); win && win->late_ms > 100) {
                const bindings::LogicNoteView note_view(logic_ptr, b);
                note_view.set_end_time_ms(note_view.start_time_ms() + (win->late_ms - 100));
            }
        }
    }
    return attached;
}

} // namespace ark::runtime
