#include "chart_service/aff_document.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace ark::runtime {

namespace {

constexpr size_t kMaxAffInputBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxAffEvents = 250000u;
constexpr size_t kMaxAffTimingGroups = 4096u;
constexpr size_t kMaxAffArgsPerEvent = 128u;
constexpr size_t kMaxAffArctapsPerArc = 4096u;
constexpr float kMaxSafeAffFloat = 1.0e9f;

std::string_view trim_sv(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return sv;
}

int32_t saturating_add_i32(int32_t a, int32_t b) noexcept {
    const int64_t sum = static_cast<int64_t>(a) + static_cast<int64_t>(b);
    if (sum < std::numeric_limits<int32_t>::min()) return std::numeric_limits<int32_t>::min();
    if (sum > std::numeric_limits<int32_t>::max()) return std::numeric_limits<int32_t>::max();
    return static_cast<int32_t>(sum);
}

/* Strip trailing `//` comment outside quotes and balanced `(...)`/`[...]` arguments.
 * Executed BEFORE `};` / `timinggroup(` checks so `}; // comment` closes cleanly
 * without stripping embedded slashes inside arguments like `custom(http://x); // note`. */
std::string_view strip_trailing_comment(std::string_view line) noexcept {
    bool in_quote = false;
    bool escaped = false;
    int paren_depth = 0;
    int bracket_depth = 0;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (in_quote) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_quote = false;
            }
            continue;
        }
        if (c == '"') {
            in_quote = true;
        } else if (c == '(') {
            ++paren_depth;
        } else if (c == ')' && paren_depth > 0) {
            --paren_depth;
        } else if (c == '[') {
            ++bracket_depth;
        } else if (c == ']' && bracket_depth > 0) {
            --bracket_depth;
        } else if (c == '/' && i + 1 < line.size() && line[i + 1] == '/' &&
                   paren_depth == 0 && bracket_depth == 0) {
            return trim_sv(line.substr(0, i));
        }
    }
    return trim_sv(line);
}

/* Balanced delimiter scan respecting nested delimiters and `"..."` string literals. */
size_t find_matching_delim(std::string_view sv, size_t open_pos, char open_ch, char close_ch) noexcept {
    if (open_pos >= sv.size() || sv[open_pos] != open_ch) return std::string_view::npos;
    bool in_quote = false;
    bool escaped = false;
    int depth = 0;
    for (size_t i = open_pos; i < sv.size(); ++i) {
        const char c = sv[i];
        if (in_quote) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_quote = false;
            }
            continue;
        }
        if (c == '"') {
            in_quote = true;
        } else if (c == open_ch) {
            ++depth;
        } else if (c == close_ch) {
            --depth;
            if (depth == 0) return i;
        }
    }
    return std::string_view::npos;
}

std::vector<std::string> split_csv(std::string_view sv, size_t max_parts = kMaxAffArgsPerEvent) {
    std::vector<std::string> parts;
    size_t start = 0;
    int depth = 0;
    bool in_quote = false;
    bool escaped = false;
    for (size_t i = 0; i <= sv.size(); ++i) {
        if (i < sv.size()) {
            const char c = sv[i];
            if (in_quote) {
                if (escaped) {
                    escaped = false;
                } else if (c == '\\') {
                    escaped = true;
                } else if (c == '"') {
                    in_quote = false;
                }
                continue;
            }
            if (c == '"') {
                in_quote = true;
                continue;
            }
            if (c == '(' || c == '[') ++depth;
            else if ((c == ')' || c == ']') && depth > 0) --depth;
        }
        if (i == sv.size() || (!in_quote && sv[i] == ',' && depth == 0)) {
            if (parts.size() >= max_parts) break;
            parts.emplace_back(trim_sv(sv.substr(start, i - start)));
            start = i + 1;
        }
    }
    if (parts.size() == 1 && parts[0].empty()) parts.clear();
    return parts;
}

int32_t parse_i32(std::string_view sv, bool* ok = nullptr) noexcept {
    const std::string_view trimmed = trim_sv(sv);
    if (trimmed.empty() || trimmed.size() > 64u) {
        if (ok) *ok = false;
        return 0;
    }
    std::string tmp(trimmed);
    char* end = nullptr;
    const long long v = std::strtoll(tmp.c_str(), &end, 10);
    if (ok) *ok = (end != tmp.c_str() && *end == '\0');
    if (v < std::numeric_limits<int32_t>::min()) return std::numeric_limits<int32_t>::min();
    if (v > std::numeric_limits<int32_t>::max()) return std::numeric_limits<int32_t>::max();
    return static_cast<int32_t>(v);
}

float parse_f32(std::string_view sv, bool* ok = nullptr) noexcept {
    const std::string_view trimmed = trim_sv(sv);
    if (trimmed.empty() || trimmed.size() > 64u) {
        if (ok) *ok = false;
        return 0.0f;
    }
    std::string tmp(trimmed);
    char* end = nullptr;
    const float v = std::strtof(tmp.c_str(), &end);
    const bool valid = (end != tmp.c_str() && *end == '\0' && std::isfinite(v));
    if (ok) *ok = valid;
    if (!valid) return 0.0f;
    return std::clamp(v, -kMaxSafeAffFloat, kMaxSafeAffFloat);
}

/* Precision-preserving AFF decimal formatter:
 * Uses at least 2 decimal places (`180.00`, `0.50`) for backward compatibility,
 * and emits up to 6 decimal digits whenever `%.2f` would lose authored float32
 * precision (preventing BPM drift on long charts) without scientific notation. */
std::string format_aff_float(float v) {
    if (!std::isfinite(v)) return "0.00";
    const float clamped = std::clamp(v, -kMaxSafeAffFloat, kMaxSafeAffFloat);
    const float normalized = (clamped == 0.0f) ? 0.0f : clamped;

    char buf2[64]{};
    std::snprintf(buf2, sizeof(buf2), "%.2f", static_cast<double>(normalized));
    for (char* p = buf2; *p != '\0'; ++p) {
        if (*p == ',') *p = '.';
    }
    const float parsed2 = std::strtof(buf2, nullptr);
    const float tol = 1e-6f * std::max(1.0f, std::fabs(normalized));
    if (std::fabs(parsed2 - normalized) <= tol) {
        return std::string(buf2);
    }

    char buf6[64]{};
    std::snprintf(buf6, sizeof(buf6), "%.6f", static_cast<double>(normalized));
    for (char* p = buf6; *p != '\0'; ++p) {
        if (*p == ',') *p = '.';
    }
    std::string out(buf6);
    const size_t dot = out.find('.');
    if (dot != std::string::npos) {
        while (out.size() > dot + 3u && out.back() == '0') {
            out.pop_back();
        }
    }
    return out;
}

std::string format_lane(float lane) {
    if (!std::isfinite(lane)) return "0";
    const float clamped = std::clamp(lane, -kMaxSafeAffFloat, kMaxSafeAffFloat);
    const float rounded = std::round(clamped);
    if (std::fabs(clamped - rounded) < 1e-4f &&
        rounded >= -kMaxSafeAffFloat && rounded <= kMaxSafeAffFloat) {
        return std::to_string(static_cast<int32_t>(rounded));
    }
    return format_aff_float(clamped);
}

std::string serialize_event_line(const AffEvent& ev) {
    std::ostringstream os;
    switch (ev.type) {
        case AffEventType::Timing:
            os << "timing(" << ev.time_ms << "," << format_aff_float(ev.bpm) << ","
               << format_aff_float(ev.beats) << ");";
            break;
        case AffEventType::Tap:
            os << "(" << ev.time_ms << "," << format_lane(ev.lane) << ");";
            break;
        case AffEventType::Hold:
            os << "hold(" << ev.time_ms << "," << ev.end_time_ms << "," << format_lane(ev.lane) << ");";
            break;
        case AffEventType::Arc:
            os << "arc(" << ev.time_ms << "," << ev.end_time_ms << ","
               << format_aff_float(ev.x1) << "," << format_aff_float(ev.x2) << ","
               << (ev.easing.empty() ? "s" : ev.easing) << ","
               << format_aff_float(ev.y1) << "," << format_aff_float(ev.y2) << ","
               << ev.color << ","
               << (ev.fx.empty() ? "none" : ev.fx) << ","
               << (!ev.arctype.empty() ? ev.arctype : (ev.is_skyline ? "true" : "false"));
            if (ev.has_arc_resolution) {
                os << "," << format_aff_float(ev.arc_resolution);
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
        case AffEventType::Camera:
            os << "camera(" << ev.time_ms << ","
               << format_aff_float(ev.cam_tx) << "," << format_aff_float(ev.cam_ty) << ","
               << format_aff_float(ev.cam_tz) << ","
               << format_aff_float(ev.cam_rx) << "," << format_aff_float(ev.cam_ry) << ","
               << format_aff_float(ev.cam_rz) << ","
               << (ev.cam_easing.empty() ? "l" : ev.cam_easing) << "," << ev.duration_ms << ");";
            break;
        case AffEventType::SceneControl:
            os << "scenecontrol(" << ev.time_ms << "," << ev.sc_type;
            for (const auto& p : ev.sc_params) {
                os << "," << p;
            }
            os << ");";
            break;
        case AffEventType::Custom:
            if (!ev.raw_line.empty()) {
                os << ev.raw_line;
            } else {
                os << ev.custom_keyword << "(";
                for (size_t i = 0; i < ev.custom_args.size(); ++i) {
                    if (i > 0) os << ",";
                    os << ev.custom_args[i];
                }
                os << ");";
            }
            break;
    }
    return os.str();
}

} // namespace

AffDocument AffDocument::parse(std::string_view aff_text, std::vector<std::string>* out_warnings,
                               AffSourceMap* source) {
    AffDocument doc;
    if (source) {
        *source = {};
        source->timing_groups.emplace_back(); // implicit root
    }
    doc.timing_groups.push_back(AffTimingGroup{0, ""});
    if (aff_text.size() > kMaxAffInputBytes) {
        if (out_warnings) {
            out_warnings->push_back("AFF input exceeds maximum allowed byte size");
        }
        return doc;
    }

    bool in_body = false;
    int32_t current_group = 0;
    int32_t next_group_id = 1;
    size_t line_no = 0;

    auto warn = [&](std::string_view message) {
        if (!out_warnings) return;
        constexpr size_t max_warnings = 128;
        if (out_warnings->size() < max_warnings) {
            out_warnings->push_back("Line " + std::to_string(line_no) + ": " + std::string(message));
        } else if (out_warnings->size() == max_warnings) {
            out_warnings->emplace_back("Further AFF warnings omitted");
        }
    };

    size_t pos = 0;
    while (pos <= aff_text.size()) {
        size_t nl = aff_text.find('\n', pos);
        if (nl == std::string_view::npos) nl = aff_text.size();
        std::string_view raw = aff_text.substr(pos, nl - pos);
        pos = nl + 1;
        ++line_no;

        if (!raw.empty() && raw.back() == '\r') raw.remove_suffix(1);
        if (line_no == 1 && raw.size() >= 3 &&
            static_cast<unsigned char>(raw[0]) == 0xEF &&
            static_cast<unsigned char>(raw[1]) == 0xBB &&
            static_cast<unsigned char>(raw[2]) == 0xBF) {
            raw.remove_prefix(3);
        }

        std::string_view line = trim_sv(raw);
        if (line.empty() || line.starts_with("//")) continue;

        if (!in_body) {
            const auto range = [&]() {
                const auto start = static_cast<int32_t>(line.data() - aff_text.data());
                return AffSourceRange{static_cast<int32_t>(line_no), start + 1,
                                      start + static_cast<int32_t>(line.size())};
            };
            if (line == "-") {
                in_body = true;
                continue;
            }
            const size_t colon = line.find(':');
            if (colon != std::string_view::npos) {
                const std::string_view k = trim_sv(line.substr(0, colon));
                const std::string_view v = trim_sv(line.substr(colon + 1));
                if (k == "AudioOffset") {
                    if (source) source->audio_offset = range();
                    doc.audio_offset = parse_i32(v);
                } else if (k == "TimingPointDensityFactor") {
                    if (source) source->density_factor = range();
                    doc.timing_point_density_factor = parse_f32(v);
                    doc.has_density_factor = true;
                } else {
                    if (source) source->extra_headers.push_back(range());
                    doc.extra_headers.emplace_back(std::string(k), std::string(v));
                }
            }
            continue;
        }

        // Body parsing: strip trailing `//` comment BEFORE `};` / `timinggroup(` checks
        line = strip_trailing_comment(line);
        if (line.empty()) continue;

        const auto range = [&]() {
            const auto start = static_cast<int32_t>(line.data() - aff_text.data());
            return AffSourceRange{static_cast<int32_t>(line_no), start + 1,
                                  start + static_cast<int32_t>(line.size())};
        };

        if (line == "};" || line == "}") {
            if (!current_group) warn("unexpected timing group end");
            current_group = 0;
            continue;
        }

        if (line.rfind("timinggroup(", 0) == 0) {
            if (current_group) warn("nested timing group");
            if (doc.timing_groups.size() >= kMaxAffTimingGroups) {
                warn("timing group limit exceeded");
                continue;
            }
            const size_t open = line.find('(');
            const size_t close = find_matching_delim(line, open, '(', ')');
            std::string attrs;
            if (open != std::string_view::npos && close != std::string_view::npos && close > open) {
                attrs = std::string(trim_sv(line.substr(open + 1, close - open - 1)));
            } else {
                warn("missing timing group closing parenthesis");
            }
            current_group = next_group_id++;
            if (source) source->timing_groups.push_back(range());
            doc.timing_groups.push_back(AffTimingGroup{current_group, std::move(attrs)});
            continue;
        }

        if (doc.events.size() >= kMaxAffEvents) {
            warn("event count limit exceeded");
            break;
        }

        // Strip trailing semicolon for statement parsing
        std::string_view stmt = line;
        if (!stmt.empty() && stmt.back() == ';') {
            stmt.remove_suffix(1);
            stmt = trim_sv(stmt);
        }

        AffEvent ev;
        ev.timing_group = current_group;
        ev.source_line = static_cast<int32_t>(line_no);

        // Ground Tap: (time, lane)
        if (!stmt.empty() && stmt.front() == '(') {
            const size_t close = find_matching_delim(stmt, 0, '(', ')');
            if (close != std::string_view::npos && close + 1 == stmt.size()) {
                const auto args = split_csv(stmt.substr(1, close - 1));
                if (args.size() >= 2) {
                    ev.type = AffEventType::Tap;
                    ev.time_ms = parse_i32(args[0]);
                    ev.end_time_ms = ev.time_ms;
                    ev.lane = parse_f32(args[1]);
                    if (source) source->events.push_back(range());
                    doc.events.push_back(std::move(ev));
                } else {
                    warn("malformed tap");
                }
                continue;
            }
        }

        const size_t lparen = stmt.find('(');
        if (lparen == std::string_view::npos) {
            warn("unrecognized statement");
            continue;
        }
        const std::string_view kw = trim_sv(stmt.substr(0, lparen));
        const size_t rparen = find_matching_delim(stmt, lparen, '(', ')');
        if (rparen == std::string_view::npos) {
            warn("missing ')'");
            continue;
        }
        const auto args = split_csv(stmt.substr(lparen + 1, rparen - lparen - 1));

        if (kw == "timing" && args.size() >= 3) {
            ev.type = AffEventType::Timing;
            ev.time_ms = parse_i32(args[0]);
            ev.bpm = parse_f32(args[1]);
            ev.beats = parse_f32(args[2]);
        } else if (kw == "hold" && args.size() >= 3) {
            ev.type = AffEventType::Hold;
            ev.time_ms = parse_i32(args[0]);
            ev.end_time_ms = parse_i32(args[1]);
            ev.lane = parse_f32(args[2]);
        } else if (kw == "arc" && args.size() >= 10) {
            ev.type = AffEventType::Arc;
            ev.time_ms = parse_i32(args[0]);
            ev.end_time_ms = parse_i32(args[1]);
            ev.x1 = parse_f32(args[2]);
            ev.x2 = parse_f32(args[3]);
            ev.easing = args[4];
            ev.y1 = parse_f32(args[5]);
            ev.y2 = parse_f32(args[6]);
            ev.color = parse_i32(args[7]);
            ev.fx = args[8];
            ev.arctype = args[9];
            ev.is_skyline = (args[9] == "true" || args[9] == "1" || args[9] == "designant");
            if (args.size() >= 11) {
                bool ok_res = false;
                const float res = parse_f32(args[10], &ok_res);
                if (ok_res && res > 0.0f) {
                    ev.arc_resolution = res;
                    ev.has_arc_resolution = true;
                }
            }

            // Optional trailing [arctap(t1),arctap(t2),...]
            const size_t lbrack = stmt.find('[', rparen + 1);
            const size_t rbrack = (lbrack != std::string_view::npos)
                                      ? find_matching_delim(stmt, lbrack, '[', ']')
                                      : std::string_view::npos;
            if (lbrack != std::string_view::npos && rbrack != std::string_view::npos && rbrack > lbrack) {
                const auto taps = split_csv(stmt.substr(lbrack + 1, rbrack - lbrack - 1), kMaxAffArctapsPerArc);
                for (const auto& tstr : taps) {
                    const std::string_view tsv = trim_sv(tstr);
                    const size_t ap = tsv.find('(');
                    const size_t bp = (ap != std::string_view::npos)
                                          ? find_matching_delim(tsv, ap, '(', ')')
                                          : std::string_view::npos;
                    if (ap != std::string_view::npos && bp != std::string_view::npos && bp > ap) {
                        ev.arctaps.push_back(parse_i32(tsv.substr(ap + 1, bp - ap - 1)));
                    }
                }
            }
        } else if (kw == "camera" && args.size() >= 9) {
            ev.type = AffEventType::Camera;
            ev.time_ms = parse_i32(args[0]);
            ev.cam_tx = parse_f32(args[1]);
            ev.cam_ty = parse_f32(args[2]);
            ev.cam_tz = parse_f32(args[3]);
            ev.cam_rx = parse_f32(args[4]);
            ev.cam_ry = parse_f32(args[5]);
            ev.cam_rz = parse_f32(args[6]);
            ev.cam_easing = args[7];
            ev.duration_ms = parse_i32(args[8]);
            ev.end_time_ms = saturating_add_i32(ev.time_ms, ev.duration_ms);
        } else if (kw == "scenecontrol" && args.size() >= 2) {
            ev.type = AffEventType::SceneControl;
            ev.time_ms = parse_i32(args[0]);
            ev.sc_type = args[1];
            for (size_t i = 2; i < args.size(); ++i) {
                ev.sc_params.push_back(args[i]);
            }
        } else {
            if (kw == "timing" || kw == "hold" || kw == "arc" || kw == "camera" || kw == "scenecontrol") {
                warn("too few event arguments");
            }
            ev.type = AffEventType::Custom;
            ev.custom_keyword = std::string(kw);
            ev.custom_args = args;
            ev.raw_line = std::string(line);
            if (!args.empty()) {
                bool ok = false;
                const int32_t t = parse_i32(args[0], &ok);
                if (ok) ev.time_ms = t;
            }
        }
        if (source) source->events.push_back(range());
        doc.events.push_back(std::move(ev));
    }
    if (!in_body) warn("missing header separator");
    if (current_group) warn("unterminated timing group");
    return doc;
}

std::string AffDocument::serialize() const {
    std::ostringstream os;
    os << "AudioOffset:" << audio_offset << "\n";
    if (has_density_factor) {
        os << "TimingPointDensityFactor:" << format_aff_float(timing_point_density_factor) << "\n";
    }
    for (const auto& [k, v] : extra_headers) {
        os << k << ":" << v << "\n";
    }
    os << "-\n";

    // Emit root timing group (id == 0) first
    for (const auto& ev : events) {
        if (ev.timing_group == 0) {
            os << serialize_event_line(ev) << "\n";
        }
    }

    // Track emitted groups so events referencing undeclared group IDs are never silently dropped
    std::unordered_set<int32_t> emitted_groups;
    emitted_groups.insert(0);

    for (const auto& tg : timing_groups) {
        if (tg.id == 0) continue;
        emitted_groups.insert(tg.id);
        os << "timinggroup(" << tg.attributes << "){\n";
        for (const auto& ev : events) {
            if (ev.timing_group == tg.id) {
                os << "  " << serialize_event_line(ev) << "\n";
            }
        }
        os << "};\n";
    }

    std::vector<int32_t> unknown_groups;
    for (const auto& ev : events) {
        if (emitted_groups.insert(ev.timing_group).second) {
            unknown_groups.push_back(ev.timing_group);
        }
    }
    for (int32_t gid : unknown_groups) {
        os << "timinggroup(){\n";
        for (const auto& ev : events) {
            if (ev.timing_group == gid) {
                os << "  " << serialize_event_line(ev) << "\n";
            }
        }
        os << "};\n";
    }
    return os.str();
}

AffStats AffDocument::compute_stats() const {
    AffStats st{};
    st.timing_group_count = std::max<size_t>(1, timing_groups.size());
    for (const auto& ev : events) {
        st.max_time_ms = std::max(st.max_time_ms, std::max(ev.time_ms, ev.end_time_ms));
        switch (ev.type) {
            case AffEventType::Timing: ++st.timing_count; break;
            case AffEventType::Tap: ++st.tap_count; break;
            case AffEventType::Hold: ++st.hold_count; break;
            case AffEventType::Arc:
                if (ev.is_skyline) ++st.skyline_count;
                else ++st.arc_count;
                st.arctap_count += ev.arctaps.size();
                for (int32_t at : ev.arctaps) st.max_time_ms = std::max(st.max_time_ms, at);
                break;
            case AffEventType::Camera: ++st.camera_count; break;
            case AffEventType::SceneControl: ++st.scenecontrol_count; break;
            case AffEventType::Custom: ++st.custom_count; break;
        }
    }
    return st;
}

int32_t AffDocument::compute_effective_end_ms(int32_t audio_length_ms,
                                              bool extend_to_audio) const noexcept {
    const int32_t max_event_ms = compute_stats().max_time_ms;
    if (audio_length_ms <= 0) return max_event_ms;
    const int64_t audio_chart_end =
        static_cast<int64_t>(audio_length_ms) - static_cast<int64_t>(audio_offset);
    const int64_t clamped_audio_end = std::clamp<int64_t>(
        audio_chart_end, 0, static_cast<int64_t>(std::numeric_limits<int32_t>::max()));
    if (extend_to_audio || clamped_audio_end > max_event_ms) {
        return std::max(max_event_ms, static_cast<int32_t>(clamped_audio_end));
    }
    return max_event_ms;
}

} // namespace ark::runtime
