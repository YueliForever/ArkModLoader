#include "arccreate_provenance.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace ark_scenecontrol_ext {

namespace {

uint64_t fnv1a64_raw(std::string_view data, uint64_t seed = 14695981039346656037ULL) noexcept {
    uint64_t h = seed;
    for (unsigned char c : data) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

std::string u64_to_hex(uint64_t v) {
    char buf[17]{};
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return std::string(buf, 16u);
}

void append_json_escaped(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char esc[7]{};
                    std::snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(c));
                    out += esc;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

class MiniJsonCursor {
public:
    explicit MiniJsonCursor(std::string_view s) : s_(s) {}

    void skip_ws() noexcept {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool consume(char c) noexcept {
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool peek(char c) noexcept {
        skip_ws();
        return pos_ < s_.size() && s_[pos_] == c;
    }

    bool read_string(std::string& out) {
        skip_ws();
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) return false;
                const char e = s_[pos_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u':
                        if (pos_ + 4 > s_.size()) return false;
                        pos_ += 4;
                        out.push_back('?');
                        break;
                    default:
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool read_int64(int64_t& out) noexcept {
        skip_ws();
        const size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        bool digits = false;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            digits = true;
            ++pos_;
        }
        if (!digits) return false;
        const std::string tok(s_.substr(start, pos_ - start));
        char* endp = nullptr;
        const long long v = std::strtoll(tok.c_str(), &endp, 10);
        if (!endp || *endp != '\0') return false;
        out = static_cast<int64_t>(v);
        return true;
    }

    bool skip_value(int depth = 0) {
        if (depth > 32) return false;
        skip_ws();
        if (pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '"') {
            std::string dummy;
            return read_string(dummy);
        }
        if (c == '{') {
            ++pos_;
            if (consume('}')) return true;
            for (;;) {
                std::string k;
                if (!read_string(k) || !consume(':') || !skip_value(depth + 1)) return false;
                if (consume('}')) return true;
                if (!consume(',')) return false;
            }
        }
        if (c == '[') {
            ++pos_;
            if (consume(']')) return true;
            for (;;) {
                if (!skip_value(depth + 1)) return false;
                if (consume(']')) return true;
                if (!consume(',')) return false;
            }
        }
        while (pos_ < s_.size() &&
               s_[pos_] != ',' && s_[pos_] != '}' && s_[pos_] != ']' &&
               s_[pos_] != ' ' && s_[pos_] != '\t' && s_[pos_] != '\r' && s_[pos_] != '\n') {
            ++pos_;
        }
        return true;
    }

private:
    std::string_view s_;
    size_t pos_ = 0;
};

} // namespace

const char* provenance_origin_name(AcProvenanceOrigin origin) noexcept {
    switch (origin) {
        case AcProvenanceOrigin::CompatExport:   return "CompatExport";
        case AcProvenanceOrigin::EditorSaved:    return "EditorSaved";
        case AcProvenanceOrigin::UserReplaced:   return "UserReplaced";
        case AcProvenanceOrigin::LegacyMigrated: return "LegacyMigrated";
        case AcProvenanceOrigin::DirectAff:      return "DirectAff";
        default:                                 return "Unknown";
    }
}

AcProvenanceOrigin parse_provenance_origin(std::string_view name) noexcept {
    if (name == "CompatExport") return AcProvenanceOrigin::CompatExport;
    if (name == "EditorSaved") return AcProvenanceOrigin::EditorSaved;
    if (name == "UserReplaced") return AcProvenanceOrigin::UserReplaced;
    if (name == "LegacyMigrated") return AcProvenanceOrigin::LegacyMigrated;
    if (name == "DirectAff") return AcProvenanceOrigin::DirectAff;
    return AcProvenanceOrigin::Unknown;
}

std::string fnv1a64_hex(std::string_view data) {
    return u64_to_hex(fnv1a64_raw(data));
}

void compute_ir_summary_stats(const AcChartDocument& doc,
                              uint32_t& out_note_count,
                              int32_t& out_duration_ms,
                              uint32_t& out_wide_arctap_count,
                              uint32_t& out_timing_group_count) noexcept {
    uint32_t notes = 0;
    int32_t max_t = 0;
    uint32_t wide_at = 0;

    for (const auto& ev : doc.events) {
        switch (ev.kind) {
            case AcEventKind::Tap:
                ++notes;
                max_t = std::max(max_t, ev.time_ms);
                break;
            case AcEventKind::Hold:
                ++notes;
                max_t = std::max(max_t, std::max(ev.time_ms, ev.end_time_ms));
                break;
            case AcEventKind::Arc:
                if (!ev.is_skyline) {
                    ++notes;
                }
                max_t = std::max(max_t, std::max(ev.time_ms, ev.end_time_ms));
                if (!ev.arctap_items.empty()) {
                    for (const auto& item : ev.arctap_items) {
                        ++notes;
                        max_t = std::max(max_t, item.time_ms);
                        if (item.has_explicit_width && std::fabs(item.width - 1.0f) > 1e-4f) {
                            ++wide_at;
                        }
                    }
                } else {
                    for (size_t i = 0; i < ev.arctaps.size(); ++i) {
                        ++notes;
                        max_t = std::max(max_t, ev.arctaps[i]);
                        if (i < ev.arctap_widths.size() && std::fabs(ev.arctap_widths[i] - 1.0f) > 1e-4f) {
                            ++wide_at;
                        }
                    }
                }
                break;
            case AcEventKind::Camera:
                max_t = std::max(max_t, ev.time_ms + std::max(0, ev.duration_ms));
                break;
            case AcEventKind::Timing:
            case AcEventKind::SceneControl:
                max_t = std::max(max_t, ev.time_ms);
                break;
            default:
                break;
        }
    }

    out_note_count = notes;
    out_duration_ms = max_t;
    out_wide_arctap_count = wide_at;
    out_timing_group_count = static_cast<uint32_t>(doc.timing_groups.size());
}

std::string serialize_provenance_json(const AcChartProvenance& prov) {
    std::string out;
    out.reserve(512u + prov.dependencies.size() * 64u);
    out += "{";
    out += "\"format_version\":" + std::to_string(prov.format_version);
    out += ",\"compiler_version\":";
    append_json_escaped(out, prov.compiler_version);
    out += ",\"arccreate_baseline\":";
    append_json_escaped(out, prov.arccreate_baseline);
    out += ",\"chart_stem\":";
    append_json_escaped(out, prov.chart_stem);
    out += ",\"origin\":";
    append_json_escaped(out, provenance_origin_name(prov.origin));
    out += ",\"source_aff_hash\":";
    append_json_escaped(out, prov.source_aff_hash);
    out += ",\"exported_native_aff_hash\":";
    append_json_escaped(out, prov.exported_native_aff_hash);
    out += ",\"ir_content_fingerprint\":";
    append_json_escaped(out, prov.ir_content_fingerprint);
    out += ",\"ir_note_count\":" + std::to_string(prov.ir_note_count);
    out += ",\"ir_duration_ms\":" + std::to_string(prov.ir_duration_ms);
    out += ",\"ir_audio_offset\":" + std::to_string(prov.ir_audio_offset);
    out += ",\"ir_wide_arctap_count\":" + std::to_string(prov.ir_wide_arctap_count);
    out += ",\"ir_timing_group_count\":" + std::to_string(prov.ir_timing_group_count);
    out += ",\"dependencies\":[";
    std::vector<AcProvenanceDep> sorted_deps = prov.dependencies;
    std::sort(sorted_deps.begin(), sorted_deps.end(),
              [](const AcProvenanceDep& a, const AcProvenanceDep& b) { return a.rel_path < b.rel_path; });
    for (size_t i = 0; i < sorted_deps.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += "{\"path\":";
        append_json_escaped(out, sorted_deps[i].rel_path);
        out += ",\"hash\":";
        append_json_escaped(out, sorted_deps[i].hash_hex);
        out.push_back('}');
    }
    out += "]}";
    return out;
}

bool parse_provenance_json(std::string_view json, AcChartProvenance& out) {
    out = AcChartProvenance{};
    MiniJsonCursor cur(json);
    if (!cur.consume('{')) return false;
    if (cur.consume('}')) return false;

    bool seen_version = false;
    bool seen_origin = false;
    for (;;) {
        std::string key;
        if (!cur.read_string(key) || !cur.consume(':')) return false;

        if (key == "format_version") {
            int64_t v = 0;
            if (!cur.read_int64(v) || v <= 0) return false;
            out.format_version = static_cast<uint32_t>(v);
            seen_version = true;
        } else if (key == "compiler_version") {
            if (!cur.read_string(out.compiler_version)) return false;
        } else if (key == "arccreate_baseline") {
            if (!cur.read_string(out.arccreate_baseline)) return false;
        } else if (key == "chart_stem") {
            if (!cur.read_string(out.chart_stem)) return false;
        } else if (key == "origin") {
            std::string s;
            if (!cur.read_string(s)) return false;
            out.origin = parse_provenance_origin(s);
            seen_origin = (out.origin != AcProvenanceOrigin::Unknown);
        } else if (key == "source_aff_hash") {
            if (!cur.read_string(out.source_aff_hash)) return false;
        } else if (key == "exported_native_aff_hash") {
            if (!cur.read_string(out.exported_native_aff_hash)) return false;
        } else if (key == "ir_content_fingerprint") {
            if (!cur.read_string(out.ir_content_fingerprint)) return false;
        } else if (key == "ir_note_count") {
            int64_t v = 0;
            if (!cur.read_int64(v) || v < 0) return false;
            out.ir_note_count = static_cast<uint32_t>(v);
        } else if (key == "ir_duration_ms") {
            int64_t v = 0;
            if (!cur.read_int64(v)) return false;
            out.ir_duration_ms = static_cast<int32_t>(v);
        } else if (key == "ir_audio_offset") {
            int64_t v = 0;
            if (!cur.read_int64(v)) return false;
            out.ir_audio_offset = static_cast<int32_t>(v);
        } else if (key == "ir_wide_arctap_count") {
            int64_t v = 0;
            if (!cur.read_int64(v) || v < 0) return false;
            out.ir_wide_arctap_count = static_cast<uint32_t>(v);
        } else if (key == "ir_timing_group_count") {
            int64_t v = 0;
            if (!cur.read_int64(v) || v < 0) return false;
            out.ir_timing_group_count = static_cast<uint32_t>(v);
        } else if (key == "dependencies") {
            if (!cur.consume('[')) return false;
            if (!cur.consume(']')) {
                for (;;) {
                    if (!cur.consume('{')) return false;
                    AcProvenanceDep dep{};
                    if (!cur.consume('}')) {
                        for (;;) {
                            std::string dk;
                            if (!cur.read_string(dk) || !cur.consume(':')) return false;
                            if (dk == "path") {
                                if (!cur.read_string(dep.rel_path)) return false;
                            } else if (dk == "hash") {
                                if (!cur.read_string(dep.hash_hex)) return false;
                            } else {
                                if (!cur.skip_value()) return false;
                            }
                            if (cur.consume('}')) break;
                            if (!cur.consume(',')) return false;
                        }
                    }
                    if (!dep.rel_path.empty()) out.dependencies.push_back(std::move(dep));
                    if (cur.consume(']')) break;
                    if (!cur.consume(',')) return false;
                }
            }
        } else {
            if (!cur.skip_value()) return false;
        }

        if (cur.consume('}')) break;
        if (!cur.consume(',')) return false;
    }

    return seen_version && seen_origin;
}

AcSlotSourceDecision classify_slot_source(
    std::string_view incoming_aff,
    const std::optional<std::string>& source_aff,
    const std::optional<std::string>& provenance_json,
    const std::function<std::optional<std::string>(const std::string& rel_path)>& read_song_file) {
    AcSlotSourceDecision dec{};
    const std::string incoming_hash = fnv1a64_hex(incoming_aff);

    if (!source_aff.has_value()) {
        dec.resolved_origin = AcProvenanceOrigin::DirectAff;
        dec.use_source_aff = false;
        dec.combined_dependency_fingerprint = incoming_hash;
        return dec;
    }

    const std::string source_hash = fnv1a64_hex(*source_aff);
    AcChartProvenance prov{};
    const bool parsed_prov = provenance_json.has_value() && parse_provenance_json(*provenance_json, prov);
    dec.provenance_loaded = parsed_prov;

    if (!parsed_prov) {
        // Legacy pre-P13 folder with .source/<stem>.aff and no provenance manifest
        dec.resolved_origin = AcProvenanceOrigin::LegacyMigrated;
        dec.use_source_aff = true;
        dec.combined_dependency_fingerprint = u64_to_hex(fnv1a64_raw(incoming_hash, fnv1a64_raw(source_hash)));
        return dec;
    }

    // Check every recorded dependency hash (fragments, includes, .sc.json, Lua helpers)
    uint64_t dep_mix = fnv1a64_raw(source_hash);
    if (prov.compiler_version != kAcProvenanceCompilerVersion ||
        prov.format_version != kAcProvenanceFormatVersion) {
        dec.dependency_stale = true;
        dec.stale_dependencies.push_back("<compiler_or_format_version>");
    }
    if (prov.source_aff_hash != source_hash) {
        dec.dependency_stale = true;
        dec.stale_dependencies.push_back(".source/" + prov.chart_stem + ".aff");
    }
    for (const auto& dep : prov.dependencies) {
        std::string cur_hash = "<missing>";
        if (read_song_file) {
            if (auto content = read_song_file(dep.rel_path)) {
                cur_hash = fnv1a64_hex(*content);
            }
        }
        dep_mix = fnv1a64_raw(dep.rel_path, dep_mix);
        dep_mix = fnv1a64_raw(cur_hash, dep_mix);
        if (cur_hash != dep.hash_hex) {
            dec.dependency_stale = true;
            dec.stale_dependencies.push_back(dep.rel_path);
        }
    }
    dec.combined_dependency_fingerprint = u64_to_hex(dep_mix);

    // Provenance-verified source selection:
    // If incoming <stem>.aff still equals the recorded CompatExport native hash (or exact .source hash),
    // use authoritative .source/<stem>.aff. If the user modified/replaced <stem>.aff so its hash no longer
    // matches the recorded CompatExport hash, treat incoming_aff as authoritative UserReplaced!
    if (incoming_aff.empty() ||
        incoming_hash == prov.exported_native_aff_hash ||
        incoming_hash == source_hash) {
        dec.resolved_origin = (prov.origin == AcProvenanceOrigin::EditorSaved)
                                  ? AcProvenanceOrigin::EditorSaved
                                  : AcProvenanceOrigin::CompatExport;
        dec.use_source_aff = true;
    } else {
        dec.resolved_origin = AcProvenanceOrigin::UserReplaced;
        dec.use_source_aff = false;
        dec.dependency_stale = true;
        dec.combined_dependency_fingerprint = incoming_hash;
    }
    return dec;
}

} // namespace ark_scenecontrol_ext
