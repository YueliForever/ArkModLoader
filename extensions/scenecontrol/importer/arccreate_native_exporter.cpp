#include "arccreate_native_exporter.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ark_scenecontrol_ext {

namespace {

constexpr float kMaxNativeSafeFloat = 1.0e9f;

std::string serialize_native_event(const AcEvent& ev) {
    std::ostringstream os;
    switch (ev.kind) {
        case AcEventKind::Timing:
            os << "timing(" << ev.time_ms << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.bpm) << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.beats) << ");";
            break;
        case AcEventKind::Tap:
            os << "(" << ev.time_ms << "," << ArcCreateNativeAffExporter::format_lane(ev.lane) << ");";
            break;
        case AcEventKind::Hold:
            os << "hold(" << ev.time_ms << "," << ev.end_time_ms << ","
               << ArcCreateNativeAffExporter::format_lane(ev.lane) << ");";
            break;
        case AcEventKind::Arc:
            os << "arc(" << ev.time_ms << "," << ev.end_time_ms << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.x1) << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.x2) << ","
               << (ev.easing.empty() ? "s" : ev.easing) << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.y1) << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.y2) << ","
               << ev.color << "," << (ev.fx.empty() ? "none" : ev.fx) << ","
               << (!ev.arctype.empty() ? ev.arctype : (ev.is_skyline ? "true" : "false"));
            if (ev.has_arc_resolution) {
                os << "," << ArcCreateNativeAffExporter::format_aff_float(ev.arc_resolution);
            }
            os << ")";
            if (!ev.arctaps.empty()) {
                os << "[";
                for (size_t i = 0; i < ev.arctaps.size(); ++i) {
                    if (i > 0) os << ",";
                    os << "arctap(" << ev.arctaps[i] << ")";
                }
                os << "]";
            }
            os << ";";
            break;
        case AcEventKind::Camera:
            os << "camera(" << ev.time_ms << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.cam_tx) << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.cam_ty) << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.cam_tz) << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.cam_rx) << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.cam_ry) << ","
               << ArcCreateNativeAffExporter::format_aff_float(ev.cam_rz) << ","
               << (ev.cam_easing.empty() ? "l" : ev.cam_easing) << "," << ev.duration_ms << ");";
            break;
        case AcEventKind::SceneControl:
            os << "scenecontrol(" << ev.time_ms << "," << ev.sc_type;
            for (const auto& p : ev.sc_params) os << "," << p;
            os << ");";
            break;
        case AcEventKind::Custom:
            os << ev.raw_line;
            break;
        case AcEventKind::Include:
        case AcEventKind::Fragment:
            break;
    }
    return os.str();
}

// The native lexer accepts a minus sign only in decimal literals. Timestamps
// require integer tokens, while lanes accept both integer and float tokens.
// Keep signed pre-roll values untouched in AcChartDocument above this layer.
bool normalize_native_tokens(AcEvent& nev,
                             const AcEvent& orig,
                             bool& changed,
                             std::vector<AcNativeLossyItem>& lossy) {
    auto clamp_nonnegative_i32 = [&](int32_t& value,
                                     AcLossyCategory cat,
                                     AcEventId eid,
                                     const char* field_name) {
        if (value < 0) {
            lossy.push_back(AcNativeLossyItem{
                cat,
                eid,
                orig.timing_group,
                field_name,
                std::to_string(value),
                "0",
                "Native AFF lexer requires non-negative integer token",
            });
            value = 0;
            changed = true;
        }
    };

    clamp_nonnegative_i32(nev.time_ms, AcLossyCategory::NegativeTimestampClamped, orig.id, "time_ms");
    clamp_nonnegative_i32(nev.end_time_ms, AcLossyCategory::NegativeTimestampClamped, orig.id, "end_time_ms");
    clamp_nonnegative_i32(nev.duration_ms, AcLossyCategory::NegativeDurationClamped, orig.id, "duration_ms");
    clamp_nonnegative_i32(nev.color, AcLossyCategory::NegativeColorClamped, orig.id, "color");

    for (size_t i = 0; i < nev.arctaps.size(); ++i) {
        const AcEventId at_id = (i < orig.arctap_items.size()) ? orig.arctap_items[i].event_id : orig.id;
        clamp_nonnegative_i32(nev.arctaps[i], AcLossyCategory::NegativeTimestampClamped, at_id, "arctap.time_ms");
    }

    if ((nev.kind == AcEventKind::Tap || nev.kind == AcEventKind::Hold) && nev.lane < 0.0f) {
        lossy.push_back(AcNativeLossyItem{
            AcLossyCategory::NegativeLaneFormattedAsFloat,
            orig.id,
            orig.timing_group,
            "lane",
            orig.raw_lane_token.empty() ? ArcCreateNativeAffExporter::format_aff_float(orig.lane) : orig.raw_lane_token,
            ArcCreateNativeAffExporter::format_lane(nev.lane),
            "Native AFF lexer requires signed lane to be formatted as decimal float",
        });
        changed = true;
    }

    if (nev.kind == AcEventKind::SceneControl && !nev.sc_params.empty()) {
        // Native scenecontrol accepts either no parameters or (float, non-negative int).
        // Leave ArcCreate's variadic/string forms to the Scenecontrol compiler.
        if (nev.sc_args.size() != 2 || nev.sc_args[0].is_string || nev.sc_args[1].is_string ||
            !std::isfinite(nev.sc_args[1].number_val) || nev.sc_args[1].number_val < 0.0f ||
            static_cast<double>(nev.sc_args[1].number_val) > std::numeric_limits<int32_t>::max() ||
            std::trunc(nev.sc_args[1].number_val) != nev.sc_args[1].number_val) {
            lossy.push_back(AcNativeLossyItem{
                AcLossyCategory::SceneControlUnsupportedSignatureStripped,
                orig.id,
                orig.timing_group,
                "scenecontrol.args",
                orig.raw_line,
                "",
                "Native scenecontrol only accepts () or (float, uint); stripped for native AFF",
            });
            return false;
        }
        const std::string param1 = ArcCreateNativeAffExporter::format_aff_float(nev.sc_args[0].number_val);
        const std::string param2 = std::to_string(static_cast<int32_t>(nev.sc_args[1].number_val));
        if (nev.sc_params.size() == 2u && (nev.sc_params[0] != param1 || nev.sc_params[1] != param2)) {
            lossy.push_back(AcNativeLossyItem{
                AcLossyCategory::SceneControlArgsNormalized,
                orig.id,
                orig.timing_group,
                "scenecontrol.args",
                nev.sc_params[0] + "," + nev.sc_params[1],
                param1 + "," + param2,
                "Normalized native scenecontrol numeric tokens",
            });
            nev.sc_params = {param1, param2};
            changed = true;
        }
    }
    return true;
}

} // namespace

bool ArcCreateNativeAffExporter::is_native_scenecontrol_type(std::string_view sc_type) noexcept {
    static constexpr std::string_view kNative[] = {
        "trackhide", "trackshow", "trackdisplay", "redline",
        "arcahvdistort", "arcahvdebris", "hidegroup",
        "enwidencamera", "enwidenlanes", "default",
    };
    for (std::string_view t : kNative) {
        if (sc_type == t) return true;
    }
    return false;
}

std::string ArcCreateNativeAffExporter::format_aff_float(float v) {
    if (!std::isfinite(v)) return "0.00";
    const float clamped = std::clamp(v, -kMaxNativeSafeFloat, kMaxNativeSafeFloat);
    const float normalized = (clamped == 0.0f) ? 0.0f : clamped;
    char buf2[64]{};
    std::snprintf(buf2, sizeof(buf2), "%.2f", static_cast<double>(normalized));
    for (char* p = buf2; *p; ++p) {
        if (*p == ',') *p = '.';
    }
    const float parsed2 = std::strtof(buf2, nullptr);
    if (std::fabs(parsed2 - normalized) <= 1e-6f * std::max(1.0f, std::fabs(normalized))) {
        return std::string(buf2);
    }
    char buf6[64]{};
    std::snprintf(buf6, sizeof(buf6), "%.6f", static_cast<double>(normalized));
    for (char* p = buf6; *p; ++p) {
        if (*p == ',') *p = '.';
    }
    std::string out(buf6);
    const size_t dot = out.find('.');
    if (dot != std::string::npos) {
        while (out.size() > dot + 3u && out.back() == '0') out.pop_back();
    }
    return out;
}

std::string ArcCreateNativeAffExporter::format_lane(float lane) {
    if (!std::isfinite(lane)) return "0";
    const float clamped = std::clamp(lane, -kMaxNativeSafeFloat, kMaxNativeSafeFloat);
    const float rounded = std::round(clamped);
    if (clamped >= 0.0f && std::fabs(clamped - rounded) < 1e-4f) {
        return std::to_string(static_cast<int32_t>(rounded));
    }
    return format_aff_float(clamped);
}

AcNativeExportResult ArcCreateNativeAffExporter::export_native(const AcChartDocument& doc) {
    AcNativeExportResult res;

    std::unordered_map<int32_t, const AcTimingGroupProps*> props_by_group;
    props_by_group.reserve(doc.timing_groups.size());
    for (const auto& tg : doc.timing_groups) {
        props_by_group[tg.id] = &tg.props;
    }

    std::vector<AcEvent> lowered_events;
    lowered_events.reserve(doc.events.size());

    for (const auto& ev : doc.events) {
        if (ev.kind == AcEventKind::Include || ev.kind == AcEventKind::Fragment) {
            res.modified_for_native = true;
            res.lossy_items.push_back(AcNativeLossyItem{
                AcLossyCategory::ReferenceDirectiveFlattened,
                ev.id,
                ev.timing_group,
                ev.kind == AcEventKind::Include ? "include" : "fragment",
                ev.raw_line,
                "",
                "Flattened reference directive into inline timing groups for native AFF",
            });
            continue;
        }

        if (ev.kind == AcEventKind::SceneControl && !is_native_scenecontrol_type(ev.sc_type)) {
            res.modified_for_native = true;
            res.lossy_items.push_back(AcNativeLossyItem{
                AcLossyCategory::SceneControlCustomStripped,
                ev.id,
                ev.timing_group,
                "scenecontrol.type",
                ev.sc_type,
                "",
                "Non-native ArcCreate scenecontrol stripped from native AFF; consumed by ark.scenecontrol",
            });
            continue;
        }

        AcEvent nev = ev;
        if (nev.kind == AcEventKind::Timing) {
            if (std::fabs(nev.bpm) > 1e-6f && std::fabs(nev.beats) <= 1e-6f) {
                res.lossy_items.push_back(AcNativeLossyItem{
                    AcLossyCategory::TimingZeroBeatsNormalized,
                    ev.id,
                    ev.timing_group,
                    "beats",
                    format_aff_float(ev.beats),
                    "4.00",
                    "Normalized zero beat divisor on non-zero BPM timing point for native AFF",
                });
                nev.beats = 4.0f;
                res.modified_for_native = true;
                res.warnings.push_back("timing.zero_beats: normalized beats=0 to 4.00 at " +
                                       std::to_string(nev.time_ms) + "ms");
            }
        }

        if (!normalize_native_tokens(nev, ev, res.modified_for_native, res.lossy_items)) {
            res.modified_for_native = true;
            continue;
        }

        if (nev.kind == AcEventKind::Arc) {
            const auto git = props_by_group.find(nev.timing_group);
            const bool grp_has_res = (git != props_by_group.end() && git->second->has_arc_resolution);
            const float grp_res = grp_has_res ? git->second->arc_resolution : 1.0f;
            if (grp_has_res || nev.has_arc_resolution) {
                const float raw_combined = grp_res * (nev.has_arc_resolution ? nev.arc_resolution : 1.0f);
                float combined = raw_combined;
                if (combined < 1.0f) {
                    combined = 1.0f;
                    res.lossy_items.push_back(AcNativeLossyItem{
                        AcLossyCategory::ArcResolutionClampedToOne,
                        ev.id,
                        ev.timing_group,
                        "arc_resolution",
                        format_aff_float(raw_combined),
                        "1.00",
                        "Clamped combined arc resolution below native minimum 1.0",
                    });
                    res.warnings.push_back("arcresolution.minimum: clamped native arcresolution to 1.0");
                } else if (grp_has_res) {
                    res.lossy_items.push_back(AcNativeLossyItem{
                        AcLossyCategory::ArcResolutionCombined,
                        ev.id,
                        ev.timing_group,
                        "arc_resolution",
                        "group=" + format_aff_float(grp_res) + ",arc=" +
                            format_aff_float(ev.has_arc_resolution ? ev.arc_resolution : 1.0f),
                        format_aff_float(combined),
                        "Folded timinggroup arcresolution into native arc 11th parameter",
                    });
                }
                nev.arc_resolution = combined;
                nev.has_arc_resolution = true;
                if (grp_has_res || raw_combined < 1.0f) {
                    res.modified_for_native = true;
                }
            }

            bool degraded_wide = false;
            for (const auto& item : ev.arctap_items) {
                if (item.has_explicit_width && std::fabs(item.width - 1.0f) > 1e-4f) {
                    degraded_wide = true;
                    res.lossy_items.push_back(AcNativeLossyItem{
                        AcLossyCategory::WideArcTapDegraded,
                        item.event_id,
                        ev.timing_group,
                        "arctap.width",
                        format_aff_float(item.width),
                        "1.00",
                        "Degraded wide arctap(t,w) to native arctap(t); original width kept in Chart IR",
                    });
                }
            }
            if (degraded_wide || !nev.arctap_widths.empty()) {
                nev.arctap_widths.clear();
                if (degraded_wide) {
                    res.modified_for_native = true;
                    res.warnings.push_back("arctap.width: wide arctap(t,w) widths applied by runtime wide-arctap hook");
                }
            }
        }

        lowered_events.push_back(std::move(nev));
    }

    // Serialize clean native runtime AFF
    std::ostringstream os;
    os << "AudioOffset:" << doc.audio_offset << "\n";
    if (doc.has_density_factor) {
        os << "TimingPointDensityFactor:" << format_aff_float(doc.density_factor) << "\n";
    }
    for (const auto& [k, v] : doc.extra_headers) {
        os << k << ":" << v << "\n";
    }
    os << "-\n";

    for (const auto& ev : lowered_events) {
        if (ev.timing_group == 0) os << serialize_native_event(ev) << "\n";
    }

    std::unordered_set<int32_t> emitted;
    emitted.insert(0);
    for (const auto& tg : doc.timing_groups) {
        if (tg.id == 0) continue;
        emitted.insert(tg.id);
        const std::string nat_attrs = tg.props.to_native_attributes();
        if (nat_attrs != tg.raw_attributes) {
            res.modified_for_native = true;
            if (!tg.props.name.empty()) {
                res.lossy_items.push_back(AcNativeLossyItem{
                    AcLossyCategory::TimingGroupNameStripped,
                    kInvalidEventId,
                    tg.id,
                    "timinggroup.name",
                    tg.props.name,
                    "",
                    "Stripped timinggroup name from native AFF header",
                });
                res.warnings.push_back("timinggroup.name: stripped group name '" + tg.props.name + "'");
            }
            if (tg.props.no_arc_cap || tg.props.no_height_indicator || tg.props.no_head ||
                tg.props.no_shadow || tg.props.no_connection || tg.props.no_clip ||
                tg.props.ignore_mirror || tg.props.autoplay || tg.props.early_judge ||
                tg.props.sloppy_judge || tg.props.has_judge_offset || tg.props.has_judge_size ||
                tg.props.has_drop_rate || tg.props.has_arc_resolution || !tg.props.judge_map.empty() ||
                tg.props.side_override != AcSideOverride::None || !tg.props.unknown_attributes.empty()) {
                res.lossy_items.push_back(AcNativeLossyItem{
                    AcLossyCategory::TimingGroupArcCreateAttrsStripped,
                    kInvalidEventId,
                    tg.id,
                    "timinggroup.attributes",
                    tg.raw_attributes,
                    nat_attrs,
                    "Stripped ArcCreate-specific timinggroup attributes for native AFF",
                });
                res.warnings.push_back("timinggroup.arccreate: stripped ArcCreate attributes for group " +
                                       std::to_string(tg.id));
            }
        }
        os << "timinggroup(" << nat_attrs << "){\n";
        for (const auto& ev : lowered_events) {
            if (ev.timing_group == tg.id) os << "  " << serialize_native_event(ev) << "\n";
        }
        os << "};\n";
    }

    std::vector<int32_t> orphan_groups;
    for (const auto& ev : lowered_events) {
        if (emitted.insert(ev.timing_group).second) orphan_groups.push_back(ev.timing_group);
    }
    for (int32_t gid : orphan_groups) {
        os << "timinggroup(){\n";
        for (const auto& ev : lowered_events) {
            if (ev.timing_group == gid) os << "  " << serialize_native_event(ev) << "\n";
        }
        os << "};\n";
    }

    res.native_aff = os.str();
    res.ok = true;
    return res;
}

} // namespace ark_scenecontrol_ext
