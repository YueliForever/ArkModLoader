#include "arccreate_aff.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace ark_scenecontrol_ext {

namespace {

constexpr size_t kMaxAffBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxAffEvents = 250000u;
constexpr size_t kMaxTimingGroups = 4096u;
constexpr size_t kMaxArgsPerEvent = 128u;
constexpr size_t kMaxArctapsPerArc = 4096u;
constexpr int kHardMaxIncludeDepth = 4;
constexpr float kMaxSafeFloat = 1.0e9f;

std::string_view trim_sv(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return sv;
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

int hex_nibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int32_t sat_add_i32(int32_t a, int32_t b) noexcept {
    const int64_t sum = static_cast<int64_t>(a) + static_cast<int64_t>(b);
    if (sum < std::numeric_limits<int32_t>::min()) return std::numeric_limits<int32_t>::min();
    if (sum > std::numeric_limits<int32_t>::max()) return std::numeric_limits<int32_t>::max();
    return static_cast<int32_t>(sum);
}

std::string_view strip_trailing_comment(std::string_view line) noexcept {
    bool in_quote = false;
    bool escaped = false;
    int paren = 0;
    int bracket = 0;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (in_quote) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_quote = false;
            continue;
        }
        if (c == '"') in_quote = true;
        else if (c == '(') ++paren;
        else if (c == ')' && paren > 0) --paren;
        else if (c == '[') ++bracket;
        else if (c == ']' && bracket > 0) --bracket;
        else if (c == '/' && i + 1 < line.size() && line[i + 1] == '/' && paren == 0 && bracket == 0) {
            return trim_sv(line.substr(0, i));
        }
    }
    return trim_sv(line);
}

size_t find_matching_delim(std::string_view sv, size_t open_pos, char open_ch, char close_ch) noexcept {
    if (open_pos >= sv.size() || sv[open_pos] != open_ch) return std::string_view::npos;
    bool in_quote = false;
    bool escaped = false;
    int depth = 0;
    for (size_t i = open_pos; i < sv.size(); ++i) {
        const char c = sv[i];
        if (in_quote) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_quote = false;
            continue;
        }
        if (c == '"') in_quote = true;
        else if (c == open_ch) ++depth;
        else if (c == close_ch) {
            --depth;
            if (depth == 0) return i;
        }
    }
    return std::string_view::npos;
}

std::vector<std::string> split_csv(std::string_view sv, size_t max_parts = kMaxArgsPerEvent) {
    std::vector<std::string> parts;
    size_t start = 0;
    int depth = 0;
    bool in_quote = false;
    bool escaped = false;
    for (size_t i = 0; i <= sv.size(); ++i) {
        if (i < sv.size()) {
            const char c = sv[i];
            if (in_quote) {
                if (escaped) escaped = false;
                else if (c == '\\') escaped = true;
                else if (c == '"') in_quote = false;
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
    sv = trim_sv(sv);
    if (sv.empty() || sv.size() > 64u) {
        if (ok) *ok = false;
        return 0;
    }
    std::string tmp(sv);
    char* end = nullptr;
    const long long v = std::strtoll(tmp.c_str(), &end, 10);
    if (ok) *ok = (end != tmp.c_str() && *end == '\0');
    if (v < std::numeric_limits<int32_t>::min()) return std::numeric_limits<int32_t>::min();
    if (v > std::numeric_limits<int32_t>::max()) return std::numeric_limits<int32_t>::max();
    return static_cast<int32_t>(v);
}

float parse_f32(std::string_view sv, bool* ok = nullptr) noexcept {
    sv = trim_sv(sv);
    if (sv.empty() || sv.size() > 64u) {
        if (ok) *ok = false;
        return 0.0f;
    }
    std::string tmp(sv);
    char* end = nullptr;
    const float v = std::strtof(tmp.c_str(), &end);
    const bool valid = (end != tmp.c_str() && *end == '\0' && std::isfinite(v));
    if (ok) *ok = valid;
    if (!valid) return 0.0f;
    return std::clamp(v, -kMaxSafeFloat, kMaxSafeFloat);
}

std::string format_aff_float(float v) {
    if (!std::isfinite(v)) return "0.00";
    const float clamped = std::clamp(v, -kMaxSafeFloat, kMaxSafeFloat);
    const float normalized = (clamped == 0.0f) ? 0.0f : clamped;
    char buf2[64]{};
    std::snprintf(buf2, sizeof(buf2), "%.2f", static_cast<double>(normalized));
    for (char* p = buf2; *p; ++p) if (*p == ',') *p = '.';
    const float parsed2 = std::strtof(buf2, nullptr);
    if (std::fabs(parsed2 - normalized) <= 1e-6f * std::max(1.0f, std::fabs(normalized))) {
        return std::string(buf2);
    }
    char buf6[64]{};
    std::snprintf(buf6, sizeof(buf6), "%.6f", static_cast<double>(normalized));
    for (char* p = buf6; *p; ++p) if (*p == ',') *p = '.';
    std::string out(buf6);
    const size_t dot = out.find('.');
    if (dot != std::string::npos) {
        while (out.size() > dot + 3u && out.back() == '0') out.pop_back();
    }
    return out;
}

std::string format_lane(float lane) {
    if (!std::isfinite(lane)) return "0";
    const float clamped = std::clamp(lane, -kMaxSafeFloat, kMaxSafeFloat);
    const float rounded = std::round(clamped);
    if (clamped >= 0 && std::fabs(clamped - rounded) < 1e-4f) return std::to_string(static_cast<int32_t>(rounded));
    return format_aff_float(clamped);
}

std::string unquote_aff_string(std::string_view raw) {
    raw = trim_sv(raw);
    if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"') {
        std::string out;
        out.reserve(raw.size() - 2);
        for (size_t i = 1; i + 1 < raw.size(); ++i) {
            if (raw[i] == '\\' && i + 2 < raw.size() && (raw[i + 1] == '"' || raw[i + 1] == '\\')) {
                out.push_back(raw[++i]);
            } else {
                out.push_back(raw[i]);
            }
        }
        return out;
    }
    return std::string(raw);
}

bool is_valid_judgement_name(std::string_view lower) noexcept {
    static constexpr std::string_view kNames[] = {
        "max", "perfect", "perfectearly", "perfectlate",
        "good", "goodearly", "goodlate",
        "miss", "missearly", "misslate",
    };
    for (std::string_view n : kNames) if (lower == n) return true;
    return false;
}

int32_t degrees_to_native_tenths(float deg) noexcept {
    if (!std::isfinite(deg)) return 0;
    long long tenths = static_cast<long long>(std::round(static_cast<double>(deg) * 10.0)) % 3600ll;
    if (tenths < 0) tenths += 3600ll;
    return static_cast<int32_t>(tenths);
}

bool is_native_scenecontrol_type(std::string_view sc_type) noexcept {
    static constexpr std::string_view kNative[] = {
        "trackhide", "trackshow", "trackdisplay", "redline",
        "arcahvdistort", "arcahvdebris", "hidegroup",
        "enwidencamera", "enwidenlanes", "default",
    };
    for (std::string_view t : kNative) if (sc_type == t) return true;
    return false;
}

std::filesystem::path path_from_utf8(std::string_view s) {
    return std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::optional<std::string> read_confined_file(const std::string& base_dir, std::string_view rel) {
    namespace fs = std::filesystem;
    if (base_dir.empty() || rel.empty()) return std::nullopt;
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(path_from_utf8(base_dir), ec);
    if (ec || !fs::is_directory(root, ec)) return std::nullopt;

    fs::path cur = root;
    size_t pos = 0;
    while (pos < rel.size()) {
        const size_t slash = rel.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos) ? rel.substr(pos) : rel.substr(pos, slash - pos);
        cur /= path_from_utf8(seg);
        const auto st = fs::symlink_status(cur, ec);
        if (ec || fs::is_symlink(st)) return std::nullopt;
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    const fs::path target = fs::weakly_canonical(cur, ec);
    if (ec) return std::nullopt;
    auto rit = root.begin();
    auto tit = target.begin();
    for (; rit != root.end(); ++rit, ++tit) {
        if (tit == target.end() || *rit != *tit) return std::nullopt;
    }
    const auto st = fs::symlink_status(target, ec);
    if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) return std::nullopt;
    const auto sz = fs::file_size(target, ec);
    if (ec || sz > kMaxAffBytes) return std::nullopt;

    std::ifstream ifs(target, std::ios::binary);
    if (!ifs.is_open()) return std::nullopt;
    std::string out(static_cast<size_t>(sz), '\0');
    if (sz > 0) {
        ifs.read(out.data(), static_cast<std::streamsize>(sz));
        if (!ifs) return std::nullopt;
    }
    return out;
}

struct ParsedAcDoc {
    int32_t audio_offset = 0;
    float density_factor = 1.0f;
    bool has_density_factor = false;
    std::vector<std::pair<std::string, std::string>> extra_headers;
    std::vector<AcTimingGroup> timing_groups;
    std::unordered_map<std::string, int32_t> group_name_to_id;
    std::vector<AcEvent> events;
};

void merge_child_doc(ParsedAcDoc& parent, ParsedAcDoc&& child, bool is_fragment, int32_t offset_ms) {
    if (is_fragment && offset_ms != 0) {
        for (auto& ev : child.events) {
            if (ev.kind == AcEventKind::Timing && ev.time_ms == 0) continue;
            ev.time_ms = sat_add_i32(ev.time_ms, offset_ms);
            if (ev.kind == AcEventKind::Hold || ev.kind == AcEventKind::Arc || ev.kind == AcEventKind::Camera) {
                ev.end_time_ms = sat_add_i32(ev.end_time_ms, offset_ms);
            } else {
                ev.end_time_ms = ev.time_ms;
            }
            for (int32_t& at : ev.arctaps) at = sat_add_i32(at, offset_ms);
        }
    }

    size_t child_base_events = 0;
    bool child_base_has_non_timing = false;
    for (const auto& ev : child.events) {
        if (ev.timing_group == 0) {
            ++child_base_events;
            if (ev.kind != AcEventKind::Timing) child_base_has_non_timing = true;
        }
    }
    const bool drop_base = (child_base_events == 0u) || (child_base_events == 1u && !child_base_has_non_timing);

    int32_t next_id = 1;
    for (const auto& tg : parent.timing_groups) next_id = std::max(next_id, tg.id + 1);

    std::unordered_map<int32_t, int32_t> remap;
    for (auto& tg : child.timing_groups) {
        if (drop_base && tg.id == 0) continue;
        if (parent.timing_groups.size() >= kMaxTimingGroups) break;
        const int32_t nid = next_id++;
        remap[tg.id] = nid;
        tg.id = nid;
        if (!tg.props.name.empty()) parent.group_name_to_id[tg.props.name] = nid;
        parent.timing_groups.push_back(std::move(tg));
    }

    for (auto& ev : child.events) {
        if (drop_base && ev.timing_group == 0) continue;
        if (parent.events.size() >= kMaxAffEvents) break;
        auto it = remap.find(ev.timing_group);
        if (it == remap.end()) continue;
        ev.timing_group = it->second;
        parent.events.push_back(std::move(ev));
    }
}

ParsedAcDoc parse_ac_doc(std::string_view aff_text,
                         const AcAffParseOptions& options,
                         int depth,
                         std::unordered_set<std::string>& seen_includes,
                         std::unordered_set<std::string>& seen_fragments,
                         std::vector<std::string>& warnings) {
    ParsedAcDoc doc;
    doc.timing_groups.push_back(AcTimingGroup{0, "", {}});
    if (aff_text.size() > kMaxAffBytes) {
        warnings.push_back("AFF input exceeds 16 MiB limit");
        return doc;
    }

    const int max_depth = std::clamp(options.max_include_depth, 0, kHardMaxIncludeDepth);
    const bool can_resolve = static_cast<bool>(options.resolve_file) || !options.base_dir.empty();

    bool in_body = false;
    int32_t current_group = 0;
    int32_t next_group_id = 1;
    size_t line_no = 0;

    auto warn = [&](std::string_view msg) {
        if (warnings.size() < 256u) {
            warnings.push_back("Line " + std::to_string(line_no) + ": " + std::string(msg));
        }
    };

    struct PendingRef {
        bool is_fragment = false;
        int32_t offset_ms = 0;
        std::string rel_path;
    };
    std::vector<PendingRef> pending_refs;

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
            if (line == "-") {
                in_body = true;
                continue;
            }
            const size_t colon = line.find(':');
            if (colon != std::string_view::npos) {
                const std::string_view k = trim_sv(line.substr(0, colon));
                const std::string_view v = trim_sv(line.substr(colon + 1));
                if (k == "AudioOffset") {
                    doc.audio_offset = parse_i32(v);
                } else if (k == "TimingPointDensityFactor" || k == "TimingPointsDensityFactor") {
                    doc.density_factor = parse_f32(v);
                    doc.has_density_factor = true;
                } else {
                    doc.extra_headers.emplace_back(std::string(k), std::string(v));
                }
            }
            continue;
        }

        line = strip_trailing_comment(line);
        if (line.empty()) continue;

        if (line == "};" || line == "}") {
            if (!current_group) warn("unexpected timing group end");
            current_group = 0;
            continue;
        }

        if (line.rfind("timinggroup(", 0) == 0) {
            if (current_group) warn("nested timing group");
            if (doc.timing_groups.size() >= kMaxTimingGroups) {
                warn("timing group limit exceeded");
                continue;
            }
            const size_t open = line.find('(');
            const size_t close = find_matching_delim(line, open, '(', ')');
            std::string attrs;
            if (open != std::string_view::npos && close != std::string_view::npos && close > open) {
                attrs = std::string(trim_sv(line.substr(open + 1, close - open - 1)));
            } else {
                warn("missing timinggroup closing ')'");
            }
            current_group = next_group_id++;
            AcTimingGroup tg;
            tg.id = current_group;
            tg.raw_attributes = std::move(attrs);
            tg.props = AcTimingGroupProps::parse(tg.raw_attributes, &warnings);
            if (!tg.props.name.empty()) {
                doc.group_name_to_id[tg.props.name] = current_group;
            }
            doc.timing_groups.push_back(std::move(tg));
            continue;
        }

        if (doc.events.size() >= kMaxAffEvents) {
            warn("event count limit exceeded");
            break;
        }

        std::string_view stmt = line;
        if (!stmt.empty() && stmt.back() == ';') {
            stmt.remove_suffix(1);
            stmt = trim_sv(stmt);
        }

        AcEvent ev;
        ev.timing_group = current_group;

        if (!stmt.empty() && stmt.front() == '(') {
            const size_t close = find_matching_delim(stmt, 0, '(', ')');
            if (close != std::string_view::npos && close + 1 == stmt.size()) {
                const auto args = split_csv(stmt.substr(1, close - 1));
                if (args.size() >= 2) {
                    ev.kind = AcEventKind::Tap;
                    ev.time_ms = parse_i32(args[0]);
                    ev.end_time_ms = ev.time_ms;
                    ev.lane = parse_f32(args[1]);
                    doc.events.push_back(std::move(ev));
                }
                continue;
            }
        }

        const size_t lparen = stmt.find('(');
        if (lparen == std::string_view::npos) continue;
        const std::string_view kw = trim_sv(stmt.substr(0, lparen));
        const size_t rparen = find_matching_delim(stmt, lparen, '(', ')');
        if (rparen == std::string_view::npos) {
            warn("missing ')'");
            continue;
        }
        const auto args = split_csv(stmt.substr(lparen + 1, rparen - lparen - 1));

        if (kw == "include" || kw == "fragment") {
            std::string_view raw_ref;
            int32_t offset_ms = 0;
            bool ok_args = false;
            if (kw == "include" && args.size() == 1) {
                raw_ref = args[0];
                ok_args = true;
            } else if (kw == "fragment" && args.size() == 2) {
                bool ok_t = false;
                offset_ms = parse_i32(args[0], &ok_t);
                raw_ref = args[1];
                ok_args = ok_t;
            } else if (kw == "fragment" && args.size() == 1) {
                raw_ref = args[0];
                ok_args = true;
            }
            if (!ok_args) {
                warn("malformed include/fragment directive");
                continue;
            }
            if (depth >= max_depth) {
                warn("include/fragment depth limit exceeded (max 4)");
                continue;
            }
            const auto safe_rel = ArcCreateAffCompiler::sanitize_include_path(raw_ref);
            if (!safe_rel) {
                warn("unsafe include/fragment path rejected");
                continue;
            }
            if (!can_resolve) {
                warn("include/fragment resolver unavailable for: " + *safe_rel);
                continue;
            }
            const std::string key = to_lower_ascii(*safe_rel);
            if (kw == "include") {
                if (seen_includes.contains(key) || seen_fragments.contains(key)) {
                    warn("duplicate or cyclic include rejected: " + *safe_rel);
                    continue;
                }
                seen_includes.insert(key);
                pending_refs.push_back(PendingRef{false, 0, *safe_rel});
            } else {
                if (seen_includes.contains(key)) {
                    warn("fragment cannot reference an already-included file: " + *safe_rel);
                    continue;
                }
                seen_fragments.insert(key);
                pending_refs.push_back(PendingRef{true, offset_ms, *safe_rel});
            }
            continue;
        }

        if (kw == "timing" && args.size() >= 3) {
            ev.kind = AcEventKind::Timing;
            ev.time_ms = parse_i32(args[0]);
            ev.end_time_ms = ev.time_ms;
            ev.bpm = parse_f32(args[1]);
            ev.beats = parse_f32(args[2]);
        } else if (kw == "hold" && args.size() >= 3) {
            ev.kind = AcEventKind::Hold;
            ev.time_ms = parse_i32(args[0]);
            ev.end_time_ms = parse_i32(args[1]);
            ev.lane = parse_f32(args[2]);
        } else if (kw == "arc" && args.size() >= 10) {
            ev.kind = AcEventKind::Arc;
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
                bool ok_r = false;
                const float r = parse_f32(args[10], &ok_r);
                if (ok_r && r > 0.0f) {
                    ev.arc_resolution = r;
                    ev.has_arc_resolution = true;
                }
            }

            const size_t lb = stmt.find('[', rparen + 1);
            const size_t rb = (lb != std::string_view::npos) ? find_matching_delim(stmt, lb, '[', ']') : std::string_view::npos;
            if (lb != std::string_view::npos && rb != std::string_view::npos && rb > lb) {
                const auto taps = split_csv(stmt.substr(lb + 1, rb - lb - 1), kMaxArctapsPerArc);
                bool any_wide = false;
                for (const auto& tstr : taps) {
                    const std::string_view tsv = trim_sv(tstr);
                    const size_t ap = tsv.find('(');
                    const size_t bp = (ap != std::string_view::npos) ? find_matching_delim(tsv, ap, '(', ')') : std::string_view::npos;
                    if (ap != std::string_view::npos && bp != std::string_view::npos && bp > ap) {
                        const auto at_args = split_csv(tsv.substr(ap + 1, bp - ap - 1), 4);
                        if (!at_args.empty()) {
                            ev.arctaps.push_back(parse_i32(at_args[0]));
                            float width = 1.0f;
                            if (at_args.size() >= 2) {
                                bool ok_w = false;
                                const float w = parse_f32(at_args[1], &ok_w);
                                if (ok_w && w > 0.0f) {
                                    width = w;
                                    if (!any_wide) {
                                        any_wide = true;
                                        ev.arctap_widths.assign(ev.arctaps.size() - 1u, 1.0f);
                                    }
                                }
                            }
                            if (any_wide) ev.arctap_widths.push_back(width);
                        }
                    }
                }
            }
        } else if (kw == "camera" && args.size() >= 9) {
            ev.kind = AcEventKind::Camera;
            ev.time_ms = parse_i32(args[0]);
            ev.cam_tx = parse_f32(args[1]);
            ev.cam_ty = parse_f32(args[2]);
            ev.cam_tz = parse_f32(args[3]);
            ev.cam_rx = parse_f32(args[4]);
            ev.cam_ry = parse_f32(args[5]);
            ev.cam_rz = parse_f32(args[6]);
            ev.cam_easing = args[7];
            ev.duration_ms = parse_i32(args[8]);
            ev.end_time_ms = sat_add_i32(ev.time_ms, ev.duration_ms);
        } else if (kw == "scenecontrol" && args.size() >= 2) {
            ev.kind = AcEventKind::SceneControl;
            ev.time_ms = parse_i32(args[0]);
            ev.end_time_ms = ev.time_ms;
            ev.sc_type = args[1];
            for (size_t i = 2; i < args.size(); ++i) {
                ev.sc_params.push_back(args[i]);
                ev.sc_args.push_back(ArcCreateAffCompiler::parse_scenecontrol_arg(args[i]));
            }
        } else {
            ev.kind = AcEventKind::Custom;
            ev.raw_line = std::string(line);
        }

        doc.events.push_back(std::move(ev));
    }

    for (const auto& ref : pending_refs) {
        std::optional<std::string> child_text;
        if (options.resolve_file) child_text = options.resolve_file(ref.rel_path);
        else if (!options.base_dir.empty()) child_text = read_confined_file(options.base_dir, ref.rel_path);
        if (!child_text) {
            warn("unable to resolve referenced AFF file: " + ref.rel_path);
            continue;
        }
        ParsedAcDoc child = parse_ac_doc(*child_text, options, depth + 1, seen_includes, seen_fragments, warnings);
        merge_child_doc(doc, std::move(child), ref.is_fragment, ref.offset_ms);
    }

    return doc;
}

// The native lexer accepts a minus sign only in decimal literals. Timestamps
// require integer tokens, while lanes accept both integer and float tokens.
// Keep signed pre-roll values in the Scenecontrol event lists above this layer.
bool normalize_native_tokens(AcEvent& ev, bool& changed) {
    auto nonnegative = [&](int32_t& value) {
        if (value < 0) {
            value = 0;
            changed = true;
        }
    };
    nonnegative(ev.time_ms);
    nonnegative(ev.end_time_ms);
    nonnegative(ev.duration_ms);
    nonnegative(ev.color);
    for (auto& at : ev.arctaps) nonnegative(at);
    if (ev.lane < 0) changed = true;
    if (ev.kind == AcEventKind::SceneControl && !ev.sc_params.empty()) {
        // Native scenecontrol accepts either no parameters or (float, int).
        // Leave ArcCreate's variadic/string forms to the Scenecontrol compiler.
        if (ev.sc_args.size() != 2 || ev.sc_args[0].is_string || ev.sc_args[1].is_string ||
            ev.sc_args[1].number_val < 0 || std::trunc(ev.sc_args[1].number_val) != ev.sc_args[1].number_val) {
            return false;
        }
        const auto param1 = format_aff_float(ev.sc_args[0].number_val);
        const auto param2 = std::to_string(static_cast<int32_t>(ev.sc_args[1].number_val));
        if (ev.sc_params[0] != param1 || ev.sc_params[1] != param2) {
            ev.sc_params = {param1, param2};
            changed = true;
        }
    }
    return true;
}

std::string serialize_native_event(const AcEvent& ev) {
    std::ostringstream os;
    switch (ev.kind) {
        case AcEventKind::Timing:
            os << "timing(" << ev.time_ms << "," << format_aff_float(ev.bpm) << "," << format_aff_float(ev.beats) << ");";
            break;
        case AcEventKind::Tap:
            os << "(" << ev.time_ms << "," << format_lane(ev.lane) << ");";
            break;
        case AcEventKind::Hold:
            os << "hold(" << ev.time_ms << "," << ev.end_time_ms << "," << format_lane(ev.lane) << ");";
            break;
        case AcEventKind::Arc:
            os << "arc(" << ev.time_ms << "," << ev.end_time_ms << ","
               << format_aff_float(ev.x1) << "," << format_aff_float(ev.x2) << ","
               << (ev.easing.empty() ? "s" : ev.easing) << ","
               << format_aff_float(ev.y1) << "," << format_aff_float(ev.y2) << ","
               << ev.color << "," << (ev.fx.empty() ? "none" : ev.fx) << ","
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
        case AcEventKind::Camera:
            os << "camera(" << ev.time_ms << ","
               << format_aff_float(ev.cam_tx) << "," << format_aff_float(ev.cam_ty) << ","
               << format_aff_float(ev.cam_tz) << ","
               << format_aff_float(ev.cam_rx) << "," << format_aff_float(ev.cam_ry) << ","
               << format_aff_float(ev.cam_rz) << ","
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
    }
    return os.str();
}

} // namespace

AcTimingGroupProps AcTimingGroupProps::parse(std::string_view raw_attrs,
                                             std::vector<std::string>* out_warnings) {
    AcTimingGroupProps p{};
    raw_attrs = trim_sv(raw_attrs);
    if (raw_attrs.empty()) return p;

    const auto comma_tokens = split_csv(raw_attrs, 64);
    std::vector<std::string> tokens;
    for (const auto& raw_tok : comma_tokens) {
        const std::string_view sv = trim_sv(raw_tok);
        if (sv.empty()) continue;
        if (sv.find('=') != std::string_view::npos || sv.front() == '$') {
            tokens.emplace_back(sv);
            continue;
        }
        size_t pos = 0;
        while (pos <= sv.size()) {
            size_t us = sv.find('_', pos);
            if (us == std::string_view::npos) us = sv.size();
            const std::string_view sub = trim_sv(sv.substr(pos, us - pos));
            if (!sub.empty()) tokens.emplace_back(sub);
            if (us == sv.size()) break;
            pos = us + 1;
        }
    }

    for (const auto& tok : tokens) {
        const std::string_view sv = trim_sv(tok);
        if (sv.empty()) continue;
        if (sv.front() == '$' && sv.size() > 1) {
            p.name = std::string(sv.substr(1));
            continue;
        }
        const size_t eq = sv.find('=');
        if (eq != std::string_view::npos) {
            const std::string key = to_lower_ascii(trim_sv(sv.substr(0, eq)));
            const std::string_view val = trim_sv(sv.substr(eq + 1));
            if (key == "name") {
                p.name = unquote_aff_string(val);
            } else if (key == "anglex") {
                bool ok = false;
                const float deg = parse_f32(val, &ok);
                if (ok) { p.angle_x = deg; p.anglex_tenths = degrees_to_native_tenths(deg); p.has_angle_x = true; }
            } else if (key == "angley") {
                bool ok = false;
                const float deg = parse_f32(val, &ok);
                if (ok) { p.angle_y = deg; p.angley_tenths = degrees_to_native_tenths(deg); p.has_angle_y = true; }
            } else if (key == "judgeoffsetx") {
                bool ok = false;
                const float v = parse_f32(val, &ok);
                if (ok) { p.judge_offset_x = v; p.has_judge_offset = true; }
            } else if (key == "judgeoffsety") {
                bool ok = false;
                const float v = parse_f32(val, &ok);
                if (ok) { p.judge_offset_y = v; p.has_judge_offset = true; }
            } else if (key == "judgeoffsetz") {
                bool ok = false;
                const float v = parse_f32(val, &ok);
                if (ok) { p.judge_offset_z = v; p.has_judge_offset = true; }
            } else if (key == "judgesizex") {
                bool ok = false;
                const float v = parse_f32(val, &ok);
                if (ok) { p.judge_size_x = v; p.has_judge_size = true; }
            } else if (key == "judgesizey") {
                bool ok = false;
                const float v = parse_f32(val, &ok);
                if (ok) { p.judge_size_y = v; p.has_judge_size = true; }
            } else if (key == "droprate") {
                bool ok = false;
                const float v = parse_f32(val, &ok);
                if (ok) { p.drop_rate = v; p.has_drop_rate = true; }
            } else if (key == "arcresolution") {
                bool ok = false;
                const float v = parse_f32(val, &ok);
                if (ok) { p.arc_resolution = std::clamp(v, 0.1f, 10.0f); p.has_arc_resolution = true; }
            } else if (is_valid_judgement_name(key)) {
                const std::string dst = to_lower_ascii(unquote_aff_string(val));
                if (is_valid_judgement_name(dst)) {
                    p.judge_map.emplace_back(key, dst);
                } else if (out_warnings) {
                    out_warnings->push_back("timinggroup: invalid judgement remap target '" + dst + "'");
                }
            }
            continue;
        }

        const std::string lower = to_lower_ascii(sv);
        if (lower == "noinput") p.no_input = true;
        else if (lower == "noclip") p.no_clip = true;
        else if (lower == "noarccap") p.no_arc_cap = true;
        else if (lower == "noheightindicator") p.no_height_indicator = true;
        else if (lower == "nohead") p.no_head = true;
        else if (lower == "noshadow") p.no_shadow = true;
        else if (lower == "noconnection") p.no_connection = true;
        else if (lower == "fadingholds") p.fading_holds = true;
        else if (lower == "ignoremirror") p.ignore_mirror = true;
        else if (lower == "autoplay") p.autoplay = true;
        else if (lower == "earlyjudge") p.early_judge = true;
        else if (lower == "sloppyjudge") p.sloppy_judge = true;
        else if (lower == "light") p.side_override = AcSideOverride::Light;
        else if (lower == "conflict") p.side_override = AcSideOverride::Conflict;
        else if (lower.size() > 7 && lower.starts_with("anglexy")) {
            bool ok = false;
            const int32_t tenths = parse_i32(std::string_view(lower).substr(7), &ok);
            if (ok) {
                p.anglex_tenths = tenths; p.angley_tenths = tenths;
                p.angle_x = tenths * 0.1f; p.angle_y = tenths * 0.1f;
                p.has_angle_x = true; p.has_angle_y = true;
            }
        } else if (lower.size() > 6 && lower.starts_with("anglex")) {
            bool ok = false;
            const int32_t tenths = parse_i32(std::string_view(lower).substr(6), &ok);
            if (ok) { p.anglex_tenths = tenths; p.angle_x = tenths * 0.1f; p.has_angle_x = true; }
        } else if (lower.size() > 6 && lower.starts_with("angley")) {
            bool ok = false;
            const int32_t tenths = parse_i32(std::string_view(lower).substr(6), &ok);
            if (ok) { p.angley_tenths = tenths; p.angle_y = tenths * 0.1f; p.has_angle_y = true; }
        } else if (lower.starts_with("tracecol") || lower.starts_with("traceol")) {
            std::string_view hex = lower.starts_with("tracecol")
                                       ? std::string_view(lower).substr(8)
                                       : std::string_view(lower).substr(7);
            if (!hex.empty() && hex.front() == '#') hex.remove_prefix(1);
            if (hex.size() == 6 || hex.size() == 8) {
                const int r0 = hex_nibble(hex[0]), r1 = hex_nibble(hex[1]);
                const int g0 = hex_nibble(hex[2]), g1 = hex_nibble(hex[3]);
                const int b0 = hex_nibble(hex[4]), b1 = hex_nibble(hex[5]);
                if (r0 >= 0 && r1 >= 0 && g0 >= 0 && g1 >= 0 && b0 >= 0 && b1 >= 0) {
                    p.has_trace_color = true;
                    p.trace_r = static_cast<uint8_t>((r0 << 4) | r1);
                    p.trace_g = static_cast<uint8_t>((g0 << 4) | g1);
                    p.trace_b = static_cast<uint8_t>((b0 << 4) | b1);
                }
            }
        }
    }
    return p;
}

std::string AcTimingGroupProps::to_native_attributes() const {
    std::vector<std::string> parts;
    if (no_input) parts.emplace_back("noinput");
    if (fading_holds) parts.emplace_back("fadingholds");
    if (has_angle_x) parts.push_back("anglex" + std::to_string(anglex_tenths));
    if (has_angle_y) parts.push_back("angley" + std::to_string(angley_tenths));
    if (has_trace_color) {
        char buf[24]{};
        std::snprintf(buf, sizeof(buf), "tracecol%02x%02x%02x",
                      static_cast<unsigned>(trace_r),
                      static_cast<unsigned>(trace_g),
                      static_cast<unsigned>(trace_b));
        parts.emplace_back(buf);
    }
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out.push_back('_');
        out += parts[i];
    }
    return out;
}

std::optional<std::string> ArcCreateAffCompiler::read_song_file(
    const std::string& base_dir, std::string_view relative_path) {
    if (relative_path.empty() || relative_path.find_first_of(":\\") != std::string_view::npos ||
        relative_path.front() == '/' || relative_path.find('\0') != std::string_view::npos) return std::nullopt;
    for (const auto& part : path_from_utf8(relative_path)) {
        if (part == "." || part == "..") return std::nullopt;
    }
    return read_confined_file(base_dir, relative_path);
}

std::optional<std::string> ArcCreateAffCompiler::sanitize_include_path(std::string_view raw_path) {
    std::string cleaned = unquote_aff_string(raw_path);
    if (cleaned.empty() || cleaned.size() > 512u) return std::nullopt;
    for (char c : cleaned) {
        if (c == '\\' || c == ':' || c == '\0' || c == '\r' || c == '\n' || c == '\t') return std::nullopt;
    }
    if (cleaned.front() == '/' || cleaned.back() == '/') return std::nullopt;
    size_t pos = 0;
    size_t depth = 0;
    while (pos < cleaned.size()) {
        const size_t slash = cleaned.find('/', pos);
        const std::string_view seg = (slash == std::string::npos)
                                         ? std::string_view(cleaned).substr(pos)
                                         : std::string_view(cleaned).substr(pos, slash - pos);
        if (seg.empty() || seg == "." || seg == ".." || seg.size() > 180u || seg.back() == ' ') return std::nullopt;
        if (++depth > 8u) return std::nullopt;
        if (slash == std::string::npos) break;
        pos = slash + 1;
    }
    return cleaned;
}

AcScenecontrolArg ArcCreateAffCompiler::parse_scenecontrol_arg(std::string_view raw_token) {
    AcScenecontrolArg arg{};
    raw_token = trim_sv(raw_token);
    if (raw_token.size() >= 2 && raw_token.front() == '"' && raw_token.back() == '"') {
        arg.is_string = true;
        arg.string_val = unquote_aff_string(raw_token);
        return arg;
    }
    bool ok = false;
    const float v = parse_f32(raw_token, &ok);
    if (ok) {
        arg.is_string = false;
        arg.number_val = v;
        return arg;
    }
    arg.is_string = true;
    arg.string_val = std::string(raw_token);
    return arg;
}

int32_t AcAffCompileResult::effective_end_ms(int32_t audio_length_ms,
                                             bool has_scenecontrol_graph) const noexcept {
    if (audio_length_ms <= 0) return max_event_ms;
    const int64_t audio_chart_end = static_cast<int64_t>(audio_length_ms) - static_cast<int64_t>(audio_offset);
    const int64_t clamped = std::clamp<int64_t>(audio_chart_end, 0,
                                                static_cast<int64_t>(std::numeric_limits<int32_t>::max()));
    if (has_scenecontrol_graph || clamped > max_event_ms) {
        return std::max(max_event_ms, static_cast<int32_t>(clamped));
    }
    return max_event_ms;
}

AcAffCompileResult ArcCreateAffCompiler::compile(std::string_view aff_text,
                                                 const AcAffParseOptions& options) {
    AcAffCompileResult res;
    std::unordered_set<std::string> seen_inc;
    std::unordered_set<std::string> seen_frag;
    ParsedAcDoc doc = parse_ac_doc(aff_text, options, 0, seen_inc, seen_frag, res.warnings);

    res.audio_offset = doc.audio_offset;
    res.density_factor = doc.density_factor;
    res.has_density_factor = doc.has_density_factor;
    res.timing_groups = doc.timing_groups;
    res.group_name_to_id = doc.group_name_to_id;

    std::unordered_map<int32_t, AcTimingGroupProps> props_by_group;
    for (const auto& tg : doc.timing_groups) props_by_group[tg.id] = tg.props;

    // Lower events & serialize native runtime AFF
    std::vector<AcEvent> lowered_events;
    lowered_events.reserve(doc.events.size());

    int32_t camera_order = 0;
    for (const auto& ev : doc.events) {
        res.max_event_ms = std::max(res.max_event_ms, std::max(ev.time_ms, ev.end_time_ms));
        for (int32_t at : ev.arctaps) res.max_event_ms = std::max(res.max_event_ms, at);

        if (ev.kind == AcEventKind::Camera) {
            AcCameraEvent ce{};
            ce.time_ms = ev.time_ms;
            ce.duration_ms = ev.duration_ms;
            ce.tx = ev.cam_tx;
            ce.ty = ev.cam_ty;
            ce.tz = ev.cam_tz;
            ce.rx = ev.cam_rx;
            ce.ry = ev.cam_ry;
            ce.rz = ev.cam_rz;
            const std::string el = to_lower_ascii(ev.cam_easing);
            if (el == "qi" || el == "cubic_in") ce.ease = 1;
            else if (el == "qo" || el == "cubic_out") ce.ease = 2;
            else if (el == "reset") ce.ease = 3;
            else if (el == "s" || el == "si" || el == "so") ce.ease = 4;
            else ce.ease = 0;
            ce.timing_group = ev.timing_group;
            ce.order = camera_order++;
            if (auto git = props_by_group.find(ev.timing_group); git != props_by_group.end()) {
                ce.ignore_mirror = git->second.ignore_mirror;
            }
            res.camera_events.push_back(ce);
        }

        if (ev.kind == AcEventKind::SceneControl) {
            res.scenecontrol_events.push_back(AcScenecontrolEvent{
                ev.time_ms, ev.timing_group, ev.sc_type, ev.sc_params, ev.sc_args});
            if (!is_native_scenecontrol_type(ev.sc_type)) {
                res.modified_for_native = true;
                continue; // stripped from native AFF; consumed by ark.scenecontrol
            }
        }

        AcEvent nev = ev;
        if (nev.kind == AcEventKind::Timing) {
            if (std::fabs(nev.bpm) > 1e-6f && std::fabs(nev.beats) <= 1e-6f) {
                nev.beats = 4.0f;
                res.modified_for_native = true;
                res.warnings.push_back("timing.zero_beats: normalized beats=0 to 4.00 at " +
                                       std::to_string(nev.time_ms) + "ms");
            }
            res.timing_points.push_back(AcTimingPoint{nev.timing_group, nev.time_ms, nev.bpm, nev.beats});
        }
        if (!normalize_native_tokens(nev, res.modified_for_native)) {
            res.modified_for_native = true;
            continue;
        }
        if (nev.kind == AcEventKind::Arc) {
            auto git = props_by_group.find(nev.timing_group);
            const bool grp_has_res = (git != props_by_group.end() && git->second.has_arc_resolution);
            const float grp_res = grp_has_res ? git->second.arc_resolution : 1.0f;
            if (grp_has_res || nev.has_arc_resolution) {
                float combined = grp_res * (nev.has_arc_resolution ? nev.arc_resolution : 1.0f);
                if (combined < 1.0f) {
                    combined = 1.0f;
                    res.warnings.push_back("arcresolution.minimum: clamped native arcresolution to 1.0");
                }
                nev.arc_resolution = combined;
                nev.has_arc_resolution = true;
                res.modified_for_native = true;
            }
            if (!nev.arctap_widths.empty()) {
                for (size_t i = 0; i < nev.arctaps.size() && i < nev.arctap_widths.size(); ++i) {
                    if (std::fabs(nev.arctap_widths[i] - 1.0f) > 1e-4f) {
                        res.wide_arctaps.push_back(AcWideArcTap{nev.timing_group, nev.arctaps[i], nev.arctap_widths[i]});
                    }
                }
                nev.arctap_widths.clear();
                res.modified_for_native = true;
                res.warnings.push_back("arctap.width: wide arctap(t,w) widths applied by runtime wide-arctap hook");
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
                res.warnings.push_back("timinggroup.name: stripped group name '" + tg.props.name + "'");
            }
            if (tg.props.no_arc_cap || tg.props.no_height_indicator || tg.props.no_head ||
                tg.props.no_shadow || tg.props.no_connection || tg.props.no_clip ||
                tg.props.ignore_mirror || tg.props.autoplay || tg.props.has_judge_offset ||
                tg.props.has_judge_size || tg.props.has_drop_rate || !tg.props.judge_map.empty() ||
                tg.props.side_override != AcSideOverride::None) {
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
