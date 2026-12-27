#include "arccreate_aff.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <queue>
#include <sstream>
#include <unordered_set>

namespace ark_scenecontrol_ext {

namespace {

constexpr size_t kMaxAffBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxAffEvents = 250000u;
constexpr size_t kMaxTimingGroups = 4096u;
constexpr size_t kMaxArgsPerEvent = 128u;
constexpr size_t kMaxArctapsPerArc = 4096u;
constexpr size_t kMaxLegacyWarnings = 256u;
constexpr size_t kMaxDiagnostics = 1024u;
constexpr int kHardMaxIncludeDepth = 4;
constexpr size_t kMaxExprLen = 128u;
constexpr int kMaxExprDepth = 8;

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

struct CsvPartSpan {
    std::string text;
    size_t start = 0;
    size_t length = 0;
};

std::vector<CsvPartSpan> split_csv_spans(std::string_view sv, size_t max_parts = kMaxArgsPerEvent) {
    std::vector<CsvPartSpan> parts;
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
            size_t seg_start = start;
            size_t seg_end = i;
            while (seg_start < seg_end && std::isspace(static_cast<unsigned char>(sv[seg_start]))) ++seg_start;
            while (seg_end > seg_start && std::isspace(static_cast<unsigned char>(sv[seg_end - 1]))) --seg_end;
            parts.push_back(CsvPartSpan{
                std::string(sv.substr(seg_start, seg_end - seg_start)),
                seg_start,
                seg_end - seg_start,
            });
            start = i + 1;
        }
    }
    if (parts.size() == 1 && parts[0].text.empty()) parts.clear();
    return parts;
}

// Bounded arithmetic expression evaluator matching ArcCreate's Evaluator.cs (+, -, *, /, parens).
// Strictly bounded in length and recursion depth to prevent untrusted input DoS.
class BoundedMathExprParser {
public:
    explicit BoundedMathExprParser(std::string_view s) noexcept : s_(s) {}

    bool parse(double& out) noexcept {
        if (s_.empty() || s_.size() > kMaxExprLen) return false;
        double val = 0.0;
        if (!parse_expr(val, 0)) return false;
        skip_ws();
        if (pos_ != s_.size() || !std::isfinite(val)) return false;
        out = val;
        return true;
    }

private:
    void skip_ws() noexcept {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }

    bool parse_expr(double& out, int depth) noexcept {
        if (depth > kMaxExprDepth) return false;
        if (!parse_term(out, depth + 1)) return false;
        while (true) {
            skip_ws();
            if (pos_ >= s_.size()) break;
            const char op = s_[pos_];
            if (op != '+' && op != '-') break;
            ++pos_;
            double rhs = 0.0;
            if (!parse_term(rhs, depth + 1)) return false;
            out = (op == '+') ? (out + rhs) : (out - rhs);
            if (!std::isfinite(out)) return false;
        }
        return true;
    }

    bool parse_term(double& out, int depth) noexcept {
        if (depth > kMaxExprDepth) return false;
        if (!parse_unary(out, depth + 1)) return false;
        while (true) {
            skip_ws();
            if (pos_ >= s_.size()) break;
            const char op = s_[pos_];
            if (op != '*' && op != '/') break;
            ++pos_;
            double rhs = 0.0;
            if (!parse_unary(rhs, depth + 1)) return false;
            if (op == '*') {
                out *= rhs;
            } else {
                if (rhs == 0.0) return false;
                out /= rhs;
            }
            if (!std::isfinite(out)) return false;
        }
        return true;
    }

    bool parse_unary(double& out, int depth) noexcept {
        if (depth > kMaxExprDepth) return false;
        skip_ws();
        if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) {
            const char op = s_[pos_++];
            if (!parse_unary(out, depth + 1)) return false;
            if (op == '-') out = -out;
            return std::isfinite(out);
        }
        return parse_primary(out, depth + 1);
    }

    bool parse_primary(double& out, int depth) noexcept {
        if (depth > kMaxExprDepth) return false;
        skip_ws();
        if (pos_ >= s_.size()) return false;
        if (s_[pos_] == '(') {
            ++pos_;
            if (!parse_expr(out, depth + 1)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ')') return false;
            ++pos_;
            return true;
        }
        const size_t start = pos_;
        bool seen_digit = false;
        bool seen_dot = false;
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c >= '0' && c <= '9') {
                seen_digit = true;
                ++pos_;
            } else if (c == '.' && !seen_dot) {
                seen_dot = true;
                ++pos_;
            } else {
                break;
            }
        }
        if (!seen_digit) return false;
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            const size_t exp_pos = pos_++;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            bool exp_digit = false;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                exp_digit = true;
                ++pos_;
            }
            if (!exp_digit) pos_ = exp_pos;
        }
        char buf[kMaxExprLen + 1]{};
        const size_t len = pos_ - start;
        if (len == 0 || len > kMaxExprLen) return false;
        std::memcpy(buf, s_.data() + start, len);
        buf[len] = '\0';
        char* end = nullptr;
        const double v = std::strtod(buf, &end);
        if (!end || static_cast<size_t>(end - buf) != len || !std::isfinite(v)) return false;
        out = v;
        return true;
    }

    std::string_view s_;
    size_t pos_ = 0;
};

bool has_math_expr_chars(std::string_view sv) noexcept {
    for (size_t i = 0; i < sv.size(); ++i) {
        const char c = sv[i];
        if (c == '*' || c == '/' || c == '(' || c == ')') return true;
        if ((c == '+' || c == '-') && i > 0 && sv[i - 1] != 'e' && sv[i - 1] != 'E') return true;
    }
    return false;
}

int32_t parse_i32(std::string_view sv, bool* ok = nullptr) noexcept {
    sv = trim_sv(sv);
    if (sv.empty() || sv.size() > kMaxExprLen) {
        if (ok) *ok = false;
        return 0;
    }
    char buf[kMaxExprLen + 1]{};
    std::memcpy(buf, sv.data(), sv.size());
    buf[sv.size()] = '\0';
    char* end = nullptr;
    const long long v = std::strtoll(buf, &end, 10);
    if (end != buf && *end == '\0') {
        if (ok) *ok = true;
        if (v < std::numeric_limits<int32_t>::min()) return std::numeric_limits<int32_t>::min();
        if (v > std::numeric_limits<int32_t>::max()) return std::numeric_limits<int32_t>::max();
        return static_cast<int32_t>(v);
    }
    // ArcCreate Evaluator.TryInt evaluates math expressions & rounds to nearest integer.
    if (has_math_expr_chars(sv)) {
        double expr_val = 0.0;
        if (BoundedMathExprParser(sv).parse(expr_val)) {
            const double rounded = std::round(expr_val);
            if (ok) *ok = true;
            if (rounded <= static_cast<double>(std::numeric_limits<int32_t>::min())) {
                return std::numeric_limits<int32_t>::min();
            }
            if (rounded >= static_cast<double>(std::numeric_limits<int32_t>::max())) {
                return std::numeric_limits<int32_t>::max();
            }
            return static_cast<int32_t>(rounded);
        }
    }
    if (ok) *ok = false;
    return 0;
}

float parse_f32_raw(std::string_view sv, bool* ok = nullptr) noexcept {
    sv = trim_sv(sv);
    if (sv.empty() || sv.size() > kMaxExprLen) {
        if (ok) *ok = false;
        return 0.0f;
    }
    char buf[kMaxExprLen + 1]{};
    std::memcpy(buf, sv.data(), sv.size());
    buf[sv.size()] = '\0';
    char* end = nullptr;
    const double d = std::strtod(buf, &end);
    if (end != buf && *end == '\0' && std::isfinite(d)) {
        const float f = static_cast<float>(d);
        if (std::isfinite(f)) {
            if (ok) *ok = true;
            return f;
        }
    }
    if (has_math_expr_chars(sv)) {
        double expr_val = 0.0;
        if (BoundedMathExprParser(sv).parse(expr_val)) {
            const float f = static_cast<float>(expr_val);
            if (std::isfinite(f)) {
                if (ok) *ok = true;
                return f;
            }
        }
    }
    if (ok) *ok = false;
    return 0.0f;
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
    // Limit the magnitude before conversion. A finite AFF float may still exceed int64.
    const double wrapped = std::fmod(static_cast<double>(deg), 360.0);
    const int32_t tenths = static_cast<int32_t>(std::round(wrapped * 10.0)) % 3600;
    return tenths < 0 ? tenths + 3600 : tenths;
}

std::string normalize_arc_sfx_path(std::string_view sfx) {
    std::string out(trim_sv(sfx));
    if (out.empty() || out == "none") return {};
    if (out.size() >= 4u && out.compare(out.size() - 4u, 4u, "_wav") == 0) {
        out.replace(out.size() - 4u, 4u, ".wav");
    }
    if (out.size() < 4u || out.compare(out.size() - 4u, 4u, ".wav") != 0) {
        out += ".wav";
    }
    return out;
}

std::string dirname_posix(std::string_view path) {
    const size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) return {};
    return std::string(path.substr(0, slash));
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

bool parse_single_flag_token(std::string_view sv, AcTimingGroupProps& p) {
    const std::string lower = to_lower_ascii(sv);
    if (lower == "noinput") { p.no_input = true; return true; }
    if (lower == "noclip") { p.no_clip = true; return true; }
    if (lower == "noarccap") { p.no_arc_cap = true; return true; }
    if (lower == "noheightindicator") { p.no_height_indicator = true; return true; }
    if (lower == "nohead") { p.no_head = true; return true; }
    if (lower == "noshadow") { p.no_shadow = true; return true; }
    if (lower == "noconnection") { p.no_connection = true; return true; }
    if (lower == "fadingholds") { p.fading_holds = true; return true; }
    if (lower == "ignoremirror") { p.ignore_mirror = true; return true; }
    if (lower == "autoplay") { p.autoplay = true; return true; }
    if (lower == "earlyjudge") { p.early_judge = true; return true; }
    if (lower == "sloppyjudge") { p.sloppy_judge = true; return true; }
    if (lower == "light") { p.side_override = AcSideOverride::Light; return true; }
    if (lower == "conflict") { p.side_override = AcSideOverride::Conflict; return true; }
    if (lower.size() > 7 && lower.starts_with("anglexy")) {
        bool ok = false;
        const int32_t tenths = parse_i32(std::string_view(lower).substr(7), &ok);
        if (ok) {
            p.anglex_tenths = tenths;
            p.angley_tenths = tenths;
            p.angle_x = static_cast<float>(tenths) * 0.1f;
            p.angle_y = static_cast<float>(tenths) * 0.1f;
            p.has_angle_x = true;
            p.has_angle_y = true;
            return true;
        }
        return false;
    }
    if (lower.size() > 6 && lower.starts_with("anglex")) {
        bool ok = false;
        const int32_t tenths = parse_i32(std::string_view(lower).substr(6), &ok);
        if (ok) {
            p.anglex_tenths = tenths;
            p.angle_x = static_cast<float>(tenths) * 0.1f;
            p.has_angle_x = true;
            return true;
        }
        return false;
    }
    if (lower.size() > 6 && lower.starts_with("angley")) {
        bool ok = false;
        const int32_t tenths = parse_i32(std::string_view(lower).substr(6), &ok);
        if (ok) {
            p.angley_tenths = tenths;
            p.angle_y = static_cast<float>(tenths) * 0.1f;
            p.has_angle_y = true;
            return true;
        }
        return false;
    }
    if (lower.starts_with("tracecol") || lower.starts_with("traceol")) {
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
                if (hex.size() == 8) {
                    const int a0 = hex_nibble(hex[6]), a1 = hex_nibble(hex[7]);
                    if (a0 >= 0 && a1 >= 0) {
                        p.trace_a = static_cast<uint8_t>((a0 << 4) | a1);
                        p.has_trace_alpha = true;
                    }
                }
                return true;
            }
        }
        return false;
    }
    return false;
}

struct GroupAttrDiagSink {
    std::vector<AcDiagnostic>* diagnostics = nullptr;
    std::vector<std::string>* legacy_warnings = nullptr;
    std::string source_file;
    uint32_t line = 0;
    AcExpansionInstanceId expansion_id = kRootExpansionId;

    void emit(AcDiagnosticSeverity sev, AcDiagnosticCode code, std::string msg, bool also_legacy = false) const {
        if (diagnostics && diagnostics->size() < kMaxDiagnostics) {
            diagnostics->push_back(AcDiagnostic{sev, code, msg, source_file, line, expansion_id, kInvalidEventId});
        }
        if (also_legacy && legacy_warnings && legacy_warnings->size() < kMaxLegacyWarnings) {
            legacy_warnings->push_back(std::move(msg));
        }
    }
};

AcTimingGroupProps parse_timing_group_props_impl(std::string_view raw_attrs,
                                                 const GroupAttrDiagSink* sink) {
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
        if (sv.find('_') == std::string_view::npos) {
            tokens.emplace_back(sv);
            continue;
        }
        // Native Arcaea concatenates flags with '_' (e.g. "noinput_fadingholds_anglex300").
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
            p.name_from_dollar_syntax = true;
            continue;
        }
        const size_t eq = sv.find('=');
        if (eq != std::string_view::npos) {
            const std::string key = to_lower_ascii(trim_sv(sv.substr(0, eq)));
            const std::string_view val = trim_sv(sv.substr(eq + 1));
            if (key == "name") {
                p.name = unquote_aff_string(val);
                p.name_from_dollar_syntax = false;
            } else if (key == "anglex") {
                bool ok = false;
                const float deg = parse_f32_raw(val, &ok);
                if (ok) {
                    p.angle_x = deg;
                    p.anglex_tenths = degrees_to_native_tenths(deg);
                    p.has_angle_x = true;
                } else if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                               "timinggroup: invalid anglex value '" + std::string(val) + "'");
                }
            } else if (key == "angley") {
                bool ok = false;
                const float deg = parse_f32_raw(val, &ok);
                if (ok) {
                    p.angle_y = deg;
                    p.angley_tenths = degrees_to_native_tenths(deg);
                    p.has_angle_y = true;
                } else if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                               "timinggroup: invalid angley value '" + std::string(val) + "'");
                }
            } else if (key == "judgeoffsetx") {
                bool ok = false;
                const float v = parse_f32_raw(val, &ok);
                if (ok) { p.judge_offset_x = v; p.has_judge_offset = true; }
                else if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                               "timinggroup: invalid judgeoffsetx value '" + std::string(val) + "'");
                }
            } else if (key == "judgeoffsety") {
                bool ok = false;
                const float v = parse_f32_raw(val, &ok);
                if (ok) { p.judge_offset_y = v; p.has_judge_offset = true; }
                else if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                               "timinggroup: invalid judgeoffsety value '" + std::string(val) + "'");
                }
            } else if (key == "judgeoffsetz") {
                bool ok = false;
                const float v = parse_f32_raw(val, &ok);
                if (ok) { p.judge_offset_z = v; p.has_judge_offset = true; }
                else if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                               "timinggroup: invalid judgeoffsetz value '" + std::string(val) + "'");
                }
            } else if (key == "judgesizex") {
                bool ok = false;
                const float v = parse_f32_raw(val, &ok);
                if (ok) { p.judge_size_x = v; p.has_judge_size = true; }
                else if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                               "timinggroup: invalid judgesizex value '" + std::string(val) + "'");
                }
            } else if (key == "judgesizey") {
                bool ok = false;
                const float v = parse_f32_raw(val, &ok);
                if (ok) { p.judge_size_y = v; p.has_judge_size = true; }
                else if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                               "timinggroup: invalid judgesizey value '" + std::string(val) + "'");
                }
            } else if (key == "droprate") {
                bool ok = false;
                const float v = parse_f32_raw(val, &ok);
                if (ok) { p.drop_rate = v; p.has_drop_rate = true; }
                else if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                               "timinggroup: invalid droprate value '" + std::string(val) + "'");
                }
            } else if (key == "arcresolution") {
                bool ok = false;
                const float v = parse_f32_raw(val, &ok);
                if (ok) {
                    p.raw_arc_resolution = v;
                    p.arc_resolution = std::clamp(v, 0.1f, 10.0f);
                    p.has_arc_resolution = true;
                } else if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                               "timinggroup: invalid arcresolution value '" + std::string(val) + "'");
                }
            } else if (is_valid_judgement_name(key)) {
                const std::string dst = to_lower_ascii(unquote_aff_string(val));
                if (is_valid_judgement_name(dst)) {
                    p.judge_map.emplace_back(key, dst);
                } else if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidJudgementRemap,
                               "timinggroup: invalid judgement remap target '" + dst + "'", true);
                }
            } else {
                p.unknown_attributes.emplace_back(sv);
                if (sink) {
                    sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::UnknownTimingGroupAttribute,
                               "timinggroup: unknown attribute '" + std::string(sv) + "'");
                }
            }
            continue;
        }

        if (!parse_single_flag_token(sv, p)) {
            p.unknown_attributes.emplace_back(sv);
            if (sink) {
                sink->emit(AcDiagnosticSeverity::Warning, AcDiagnosticCode::UnknownTimingGroupAttribute,
                           "timinggroup: unknown attribute '" + std::string(sv) + "'");
            }
        }
    }
    return p;
}

// -----------------------------------------------------------------------------
// Stage 1 & 2: Single-unit reader + recursive reference expander
// -----------------------------------------------------------------------------

struct PendingChildRef {
    size_t directive_event_index = 0;
    bool is_fragment = false;
    int32_t local_offset_ms = 0;
    std::string raw_path;
    std::string resolved_rel_path;
    uint32_t directive_line = 0;
};

struct ParsedFileUnit {
    AcExpansionInstanceId expansion_id = kRootExpansionId;
    int32_t audio_offset = 0;
    bool has_audio_offset = false;
    float density_factor = 1.0f;
    bool has_density_factor = false;
    std::string raw_density_factor;
    std::vector<AcHeaderEntry> headers;
    std::vector<std::pair<std::string, std::string>> extra_headers;
    std::vector<AcTimingGroup> timing_groups;
    std::vector<AcEvent> events;
    std::vector<PendingChildRef> pending_refs;
};

struct ParseSession {
    explicit ParseSession(const AcAffParseOptions& opts) : options(opts) {}
    const AcAffParseOptions& options;
    int max_depth = kHardMaxIncludeDepth;
    bool can_resolve = false;
    AcExpansionInstanceId next_expansion_id = 1;
    uint32_t next_source_order = 0;

    std::unordered_set<std::string> all_includes;
    std::unordered_set<std::string> all_fragments;
    std::unordered_set<std::string> active_stack;

    std::vector<AcExpansionInstance> expansions;
    std::vector<AcDiagnostic> diagnostics;
    std::vector<std::string> legacy_warnings;

    void add_diag(AcDiagnosticSeverity sev,
                  AcDiagnosticCode code,
                  std::string_view file,
                  uint32_t line,
                  AcExpansionInstanceId exp_id,
                  std::string msg,
                  bool push_legacy = true,
                  AcEventId event_id = kInvalidEventId) {
        if (diagnostics.size() < kMaxDiagnostics) {
            diagnostics.push_back(AcDiagnostic{
                sev, code, msg, std::string(file), line, exp_id, event_id});
        }
        if (push_legacy && legacy_warnings.size() < kMaxLegacyWarnings) {
            if (line > 0) {
                legacy_warnings.push_back("Line " + std::to_string(line) + ": " + msg);
            } else {
                legacy_warnings.push_back(std::move(msg));
            }
        }
    }

    std::optional<std::string> resolve_child_text(std::string_view rel_path) const {
        if (options.resolve_file) return options.resolve_file(rel_path);
        if (!options.base_dir.empty()) return read_confined_file(options.base_dir, rel_path);
        return std::nullopt;
    }

    std::optional<std::string> resolve_safe_relative(std::string_view raw_ref,
                                                     std::string_view current_file) const {
        const auto sanitized = ArcCreateAffCompiler::sanitize_include_path(raw_ref);
        if (!sanitized) return std::nullopt;
        const std::string parent_dir = dirname_posix(current_file);
        if (parent_dir.empty()) return sanitized;
        // Prefer path relative to current file directory (matching ArcCreate SwitchFileName),
        // while keeping strict sanitization and falling back to root-relative if needed.
        const auto combined = ArcCreateAffCompiler::sanitize_include_path(parent_dir + "/" + *sanitized);
        if (combined && resolve_child_text(*combined).has_value()) {
            return combined;
        }
        return sanitized;
    }
};

ParsedFileUnit parse_single_file_unit(std::string_view aff_text,
                                      AcExpansionInstanceId exp_id,
                                      const std::string& source_file,
                                      uint32_t depth,
                                      bool editable,
                                      int32_t cumulative_offset_ms,
                                      ParseSession& session) {
    ParsedFileUnit unit;
    unit.expansion_id = exp_id;

    AcTimingGroup root_tg{};
    root_tg.id = 0;
    root_tg.local_id = 0;
    root_tg.expansion_id = exp_id;
    root_tg.source_file = source_file;
    root_tg.editable = editable;
    root_tg.origin = AcSourceOrigin{exp_id, 0, 0, 0, 0, cumulative_offset_ms};
    unit.timing_groups.push_back(std::move(root_tg));

    if (aff_text.size() > kMaxAffBytes) {
        session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::InputTooLarge,
                         source_file, 0, exp_id, "AFF input exceeds 16 MiB limit", true);
        return unit;
    }

    bool in_body = false;
    int32_t current_group = 0;
    int32_t next_group_id = 1;
    uint32_t line_no = 0;
    bool found_base_timing = false;

    size_t pos = 0;
    while (pos <= aff_text.size()) {
        size_t nl = aff_text.find('\n', pos);
        if (nl == std::string_view::npos) nl = aff_text.size();
        std::string_view raw = aff_text.substr(pos, nl - pos);
        pos = nl + 1;
        ++line_no;

        if (!raw.empty() && raw.back() == '\r') raw.remove_suffix(1);
        size_t bom_skip = 0;
        if (line_no == 1 && raw.size() >= 3 &&
            static_cast<unsigned char>(raw[0]) == 0xEF &&
            static_cast<unsigned char>(raw[1]) == 0xBB &&
            static_cast<unsigned char>(raw[2]) == 0xBF) {
            raw.remove_prefix(3);
            bom_skip = 3;
        }

        size_t lead = 0;
        while (lead < raw.size() && std::isspace(static_cast<unsigned char>(raw[lead]))) ++lead;
        std::string_view line = trim_sv(raw);
        if (line.empty() || line.starts_with("//")) continue;

        const uint32_t col_start = static_cast<uint32_t>(lead + bom_skip);

        if (!in_body) {
            if (line == "-") {
                in_body = true;
                continue;
            }
            const size_t colon = line.find(':');
            if (colon != std::string_view::npos) {
                const std::string_view k = trim_sv(line.substr(0, colon));
                const std::string_view v = trim_sv(line.substr(colon + 1));
                AcHeaderEntry hdr{};
                hdr.key = std::string(k);
                hdr.value = std::string(v);
                hdr.origin = AcSourceOrigin{exp_id, session.next_source_order++, line_no, col_start,
                                            static_cast<uint32_t>(line.size()), cumulative_offset_ms};
                if (k == "AudioOffset") {
                    bool ok = false;
                    unit.audio_offset = parse_i32(v, &ok);
                    unit.has_audio_offset = true;
                    hdr.known = true;
                    if (!ok) {
                        session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                         source_file, line_no, exp_id,
                                         "invalid AudioOffset header value: " + std::string(v), false);
                    }
                } else if (k == "TimingPointDensityFactor" || k == "TimingPointsDensityFactor") {
                    bool ok = false;
                    unit.density_factor = parse_f32_raw(v, &ok);
                    unit.has_density_factor = true;
                    unit.raw_density_factor = std::string(v);
                    hdr.known = true;
                    if (!ok) {
                        session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                         source_file, line_no, exp_id,
                                         "invalid TimingPointDensityFactor header value: " + std::string(v), false);
                    }
                } else {
                    hdr.known = false;
                    unit.extra_headers.emplace_back(std::string(k), std::string(v));
                    session.add_diag(AcDiagnosticSeverity::Info, AcDiagnosticCode::UnknownHeader,
                                     source_file, line_no, exp_id,
                                     "unknown AFF header: " + std::string(k), false);
                }
                unit.headers.push_back(std::move(hdr));
            } else {
                session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidHeader,
                                 source_file, line_no, exp_id,
                                 "malformed header line without ':'", false);
            }
            continue;
        }

        line = strip_trailing_comment(line);
        if (line.empty()) continue;

        if (line == "};" || line == "}") {
            if (!current_group) {
                session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::UnexpectedTimingGroupEnd,
                                 source_file, line_no, exp_id, "unexpected timing group end", true);
            }
            current_group = 0;
            continue;
        }

        if (line.rfind("timinggroup(", 0) == 0) {
            if (current_group) {
                session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::NestedTimingGroup,
                                 source_file, line_no, exp_id, "nested timing group", true);
            }
            if (unit.timing_groups.size() >= kMaxTimingGroups) {
                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::TimingGroupLimitExceeded,
                                 source_file, line_no, exp_id, "timing group limit exceeded", true);
                continue;
            }
            const size_t open = line.find('(');
            const size_t close = find_matching_delim(line, open, '(', ')');
            std::string attrs;
            if (open != std::string_view::npos && close != std::string_view::npos && close > open) {
                attrs = std::string(trim_sv(line.substr(open + 1, close - open - 1)));
            } else {
                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::MissingClosingParen,
                                 source_file, line_no, exp_id, "missing timinggroup closing ')'", true);
            }
            current_group = next_group_id++;
            AcTimingGroup tg{};
            tg.id = current_group;
            tg.local_id = current_group;
            tg.expansion_id = exp_id;
            tg.source_file = source_file;
            tg.editable = editable;
            tg.raw_attributes = std::move(attrs);
            tg.origin = AcSourceOrigin{exp_id, session.next_source_order++, line_no, col_start,
                                       static_cast<uint32_t>(line.size()), cumulative_offset_ms};
            GroupAttrDiagSink sink{&session.diagnostics, &session.legacy_warnings, source_file, line_no, exp_id};
            tg.props = parse_timing_group_props_impl(tg.raw_attributes, &sink);
            unit.timing_groups.push_back(std::move(tg));
            continue;
        }

        if (unit.events.size() >= kMaxAffEvents) {
            session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::EventLimitExceeded,
                             source_file, line_no, exp_id, "event count limit exceeded", true);
            break;
        }

        std::string_view stmt = line;
        if (!stmt.empty() && stmt.back() == ';') {
            stmt.remove_suffix(1);
            stmt = trim_sv(stmt);
        }

        AcEvent ev{};
        ev.timing_group = current_group;
        ev.raw_line = std::string(line);
        ev.origin = AcSourceOrigin{exp_id, session.next_source_order++, line_no, col_start,
                                   static_cast<uint32_t>(line.size()), cumulative_offset_ms};

        if (!stmt.empty() && stmt.front() == '(') {
            const size_t close = find_matching_delim(stmt, 0, '(', ')');
            if (close != std::string_view::npos && close + 1 == stmt.size()) {
                const auto args = split_csv(stmt.substr(1, close - 1));
                if (args.size() >= 2) {
                    bool ok_t = false, ok_l = false;
                    ev.kind = AcEventKind::Tap;
                    ev.raw_time_ms = parse_i32(args[0], &ok_t);
                    ev.raw_end_time_ms = ev.raw_time_ms;
                    ev.time_ms = ev.raw_time_ms;
                    ev.end_time_ms = ev.raw_time_ms;
                    ev.lane = parse_f32_raw(args[1], &ok_l);
                    ev.raw_lane_token = args[1];
                    ev.lane_is_float = (args[1].find('.') != std::string::npos);
                    if (!ok_t || !ok_l) {
                        session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                         source_file, line_no, exp_id, "invalid numeric token in tap", false);
                    }
                    unit.events.push_back(std::move(ev));
                    continue;
                }
            }
        }

        const size_t lparen = stmt.find('(');
        if (lparen == std::string_view::npos) {
            ev.kind = AcEventKind::Custom;
            ev.custom_keyword = std::string(stmt);
            session.add_diag(AcDiagnosticSeverity::Info, AcDiagnosticCode::UnknownStatement,
                             source_file, line_no, exp_id, "unrecognized AFF statement: " + std::string(stmt), false);
            unit.events.push_back(std::move(ev));
            continue;
        }
        const std::string_view kw = trim_sv(stmt.substr(0, lparen));
        const size_t rparen = find_matching_delim(stmt, lparen, '(', ')');
        if (rparen == std::string_view::npos) {
            session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::MissingClosingParen,
                             source_file, line_no, exp_id, "missing ')'", true);
            continue;
        }
        const auto args = split_csv(stmt.substr(lparen + 1, rparen - lparen - 1));

        if (kw == "include" || kw == "fragment") {
            const bool is_frag = (kw == "fragment");
            std::string_view raw_ref;
            int32_t offset_ms = 0;
            bool ok_args = false;
            if (!is_frag && args.size() == 1) {
                raw_ref = args[0];
                ok_args = true;
            } else if (is_frag && args.size() == 2) {
                bool ok_t = false;
                offset_ms = parse_i32(args[0], &ok_t);
                raw_ref = args[1];
                ok_args = ok_t;
            } else if (is_frag && args.size() == 1) {
                raw_ref = args[0];
                ok_args = true;
            }

            ev.kind = is_frag ? AcEventKind::Fragment : AcEventKind::Include;
            ev.raw_time_ms = is_frag ? offset_ms : 0;
            ev.raw_end_time_ms = ev.raw_time_ms;
            ev.time_ms = ev.raw_time_ms;
            ev.end_time_ms = ev.raw_time_ms;
            ev.ref_raw_path = std::string(raw_ref);
            ev.ref_offset_ms = offset_ms;

            const size_t ev_idx = unit.events.size();
            unit.events.push_back(std::move(ev));

            if (!ok_args) {
                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::MalformedDirective,
                                 source_file, line_no, exp_id, "malformed include/fragment directive", true);
                continue;
            }
            if (static_cast<int>(depth) >= session.max_depth) {
                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::IncludeDepthExceeded,
                                 source_file, line_no, exp_id, "include/fragment depth limit exceeded (max 4)", true);
                continue;
            }
            const auto safe_rel = session.resolve_safe_relative(raw_ref, source_file);
            if (!safe_rel) {
                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::UnsafeReferencePath,
                                 source_file, line_no, exp_id, "unsafe include/fragment path rejected", true);
                continue;
            }
            unit.events[ev_idx].ref_sanitized_path = *safe_rel;

            if (!session.can_resolve) {
                session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::ResolverUnavailable,
                                 source_file, line_no, exp_id,
                                 "include/fragment resolver unavailable for: " + *safe_rel, true);
                continue;
            }

            const std::string key = to_lower_ascii(*safe_rel);
            if (!is_frag) {
                if (session.active_stack.contains(key)) {
                    session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::CyclicReference,
                                     source_file, line_no, exp_id,
                                     "duplicate or cyclic include rejected: " + *safe_rel, true);
                    continue;
                }
                if (session.all_includes.contains(key)) {
                    session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::DuplicateInclude,
                                     source_file, line_no, exp_id,
                                     "duplicate or cyclic include rejected: " + *safe_rel, true);
                    continue;
                }
                if (session.all_fragments.contains(key)) {
                    session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::IncludeReferencesFragmentedFile,
                                     source_file, line_no, exp_id,
                                     "duplicate or cyclic include rejected: " + *safe_rel, true);
                    continue;
                }
                session.all_includes.insert(key);
            } else {
                if (session.active_stack.contains(key)) {
                    session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::CyclicReference,
                                     source_file, line_no, exp_id,
                                     "cyclic fragment rejected: " + *safe_rel, true);
                    continue;
                }
                if (session.all_includes.contains(key)) {
                    session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::FragmentReferencesIncludedFile,
                                     source_file, line_no, exp_id,
                                     "fragment cannot reference an already-included file: " + *safe_rel, true);
                    continue;
                }
                session.all_fragments.insert(key);
            }

            unit.pending_refs.push_back(PendingChildRef{
                ev_idx,
                is_frag,
                offset_ms,
                std::string(raw_ref),
                *safe_rel,
                line_no,
            });
            continue;
        }

        if (kw == "timing" && args.size() >= 3) {
            bool ok_t = false, ok_bpm = false, ok_beats = false;
            ev.kind = AcEventKind::Timing;
            ev.raw_time_ms = parse_i32(args[0], &ok_t);
            ev.raw_end_time_ms = ev.raw_time_ms;
            ev.time_ms = ev.raw_time_ms;
            ev.end_time_ms = ev.raw_time_ms;
            ev.bpm = parse_f32_raw(args[1], &ok_bpm);
            ev.beats = parse_f32_raw(args[2], &ok_beats);
            ev.raw_bpm_token = args[1];
            ev.raw_beats_token = args[2];
            if (ev.raw_time_ms == 0) {
                ev.origin.applied_time_offset_ms = 0;
            }
            if (current_group == 0 && ev.raw_time_ms == 0) found_base_timing = true;
            if (!ok_t || !ok_bpm || !ok_beats) {
                session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                 source_file, line_no, exp_id, "invalid numeric token in timing", false);
            }
            if (ev.beats < 0.0f) {
                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::NegativeTimingDivisor,
                                 source_file, line_no, exp_id,
                                 "timing divisor is negative (" + args[2] + ")", false);
            }
        } else if (kw == "hold" && args.size() >= 3) {
            bool ok_t1 = false, ok_t2 = false, ok_l = false;
            ev.kind = AcEventKind::Hold;
            ev.raw_time_ms = parse_i32(args[0], &ok_t1);
            ev.raw_end_time_ms = parse_i32(args[1], &ok_t2);
            ev.time_ms = ev.raw_time_ms;
            ev.end_time_ms = ev.raw_end_time_ms;
            ev.lane = parse_f32_raw(args[2], &ok_l);
            ev.raw_lane_token = args[2];
            ev.lane_is_float = (args[2].find('.') != std::string::npos);
            if (!ok_t1 || !ok_t2 || !ok_l) {
                session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                 source_file, line_no, exp_id, "invalid numeric token in hold", false);
            }
            if (ev.raw_end_time_ms <= ev.raw_time_ms) {
                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::HoldDurationNonPositive,
                                 source_file, line_no, exp_id,
                                 "hold end timing <= start timing", false);
            }
        } else if (kw == "arc" && args.size() >= 10) {
            bool ok_t1 = false, ok_t2 = false, ok_x1 = false, ok_x2 = false;
            bool ok_y1 = false, ok_y2 = false, ok_col = false;
            ev.kind = AcEventKind::Arc;
            ev.raw_time_ms = parse_i32(args[0], &ok_t1);
            ev.raw_end_time_ms = parse_i32(args[1], &ok_t2);
            ev.time_ms = ev.raw_time_ms;
            ev.end_time_ms = ev.raw_end_time_ms;
            ev.x1 = parse_f32_raw(args[2], &ok_x1);
            ev.x2 = parse_f32_raw(args[3], &ok_x2);
            ev.easing = args[4];
            ev.y1 = parse_f32_raw(args[5], &ok_y1);
            ev.y2 = parse_f32_raw(args[6], &ok_y2);
            ev.color = parse_i32(args[7], &ok_col);
            ev.fx = args[8];
            ev.arctype = args[9];
            ev.is_skyline = (args[9] == "true" || args[9] == "1" || args[9] == "designant");
            if (!ok_t1 || !ok_t2 || !ok_x1 || !ok_x2 || !ok_y1 || !ok_y2 || !ok_col) {
                session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                 source_file, line_no, exp_id, "invalid numeric token in arc", false);
            }
            if (ev.color < 0) {
                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::ArcColorNegative,
                                 source_file, line_no, exp_id, "arc color is negative", false);
            }
            if (ev.raw_end_time_ms < ev.raw_time_ms) {
                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::ArcDurationNegative,
                                 source_file, line_no, exp_id, "arc end timing < start timing", false);
            }
            if (args.size() >= 11) {
                bool ok_r = false;
                const float r = parse_f32_raw(args[10], &ok_r);
                ev.raw_arc_resolution_token = args[10];
                if (ok_r && r > 0.0f) {
                    ev.arc_resolution = r;
                    ev.has_arc_resolution = true;
                } else {
                    session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                     source_file, line_no, exp_id,
                                     "invalid arc resolution multiplier: " + args[10], false);
                }
            }

            const size_t lb = stmt.find('[', rparen + 1);
            const size_t rb = (lb != std::string_view::npos) ? find_matching_delim(stmt, lb, '[', ']') : std::string_view::npos;
            if (lb != std::string_view::npos && rb != std::string_view::npos && rb > lb) {
                const std::string_view bracket_body = stmt.substr(lb + 1, rb - lb - 1);
                const auto tap_spans = split_csv_spans(bracket_body, kMaxArctapsPerArc);
                bool any_wide = false;
                for (const auto& tspan : tap_spans) {
                    const std::string_view tsv = trim_sv(tspan.text);
                    const size_t ap = tsv.find('(');
                    const size_t bp = (ap != std::string_view::npos) ? find_matching_delim(tsv, ap, '(', ')') : std::string_view::npos;
                    if (ap != std::string_view::npos && bp != std::string_view::npos && bp > ap) {
                        const auto at_args = split_csv(tsv.substr(ap + 1, bp - ap - 1), 4);
                        if (!at_args.empty()) {
                            bool ok_at_t = false;
                            const int32_t at_time = parse_i32(at_args[0], &ok_at_t);
                            if (!ok_at_t) {
                                session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                                 source_file, line_no, exp_id,
                                                 "invalid arctap timing: " + at_args[0], false);
                            }
                            if (at_time < ev.raw_time_ms || at_time > ev.raw_end_time_ms) {
                                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::ArcTapOutOfRange,
                                                 source_file, line_no, exp_id,
                                                 "arctap timing " + std::to_string(at_time) +
                                                     " outside parent arc range [" +
                                                     std::to_string(ev.raw_time_ms) + "," +
                                                     std::to_string(ev.raw_end_time_ms) + "]",
                                                 false);
                            }

                            float width = 1.0f;
                            bool has_explicit_w = false;
                            std::string raw_w;
                            if (at_args.size() >= 2) {
                                raw_w = at_args[1];
                                bool ok_w = false;
                                const float w = parse_f32_raw(at_args[1], &ok_w);
                                if (ok_w) {
                                    width = w;
                                    has_explicit_w = true;
                                    if (!any_wide && std::fabs(w - 1.0f) > 1e-4f) {
                                        any_wide = true;
                                        ev.arctap_widths.assign(ev.arctaps.size(), 1.0f);
                                    }
                                } else {
                                    session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                                     source_file, line_no, exp_id,
                                                     "invalid arctap width: " + at_args[1], false);
                                }
                            }

                            const uint32_t child_idx = static_cast<uint32_t>(ev.arctap_items.size());
                            AcArcTapItem item{};
                            item.child_index = child_idx;
                            item.timing_group = current_group;
                            item.raw_time_ms = at_time;
                            item.time_ms = at_time;
                            item.width = width;
                            item.has_explicit_width = has_explicit_w;
                            item.raw_time_token = at_args[0];
                            item.raw_width_token = std::move(raw_w);
                            item.origin = AcSourceOrigin{
                                exp_id,
                                session.next_source_order++,
                                line_no,
                                col_start + static_cast<uint32_t>(lb + 1u + tspan.start),
                                static_cast<uint32_t>(tspan.length),
                                cumulative_offset_ms,
                            };

                            ev.arctap_items.push_back(std::move(item));
                            ev.arctaps.push_back(at_time);
                            if (any_wide) ev.arctap_widths.push_back(width);
                        }
                    }
                }
            }
        } else if (kw == "camera" && args.size() >= 9) {
            bool ok_t = false, ok_dur = false;
            ev.kind = AcEventKind::Camera;
            ev.raw_time_ms = parse_i32(args[0], &ok_t);
            ev.time_ms = ev.raw_time_ms;
            ev.cam_tx = parse_f32_raw(args[1]);
            ev.cam_ty = parse_f32_raw(args[2]);
            ev.cam_tz = parse_f32_raw(args[3]);
            ev.cam_rx = parse_f32_raw(args[4]);
            ev.cam_ry = parse_f32_raw(args[5]);
            ev.cam_rz = parse_f32_raw(args[6]);
            ev.cam_easing = args[7];
            ev.duration_ms = parse_i32(args[8], &ok_dur);
            ev.raw_end_time_ms = sat_add_i32(ev.raw_time_ms, ev.duration_ms);
            ev.end_time_ms = ev.raw_end_time_ms;
            if (!ok_t || !ok_dur) {
                session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                 source_file, line_no, exp_id, "invalid numeric token in camera", false);
            }
            if (ev.duration_ms < 0) {
                session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::CameraDurationNegative,
                                 source_file, line_no, exp_id, "camera duration is negative", false);
            }
        } else if (kw == "scenecontrol" && args.size() >= 2) {
            bool ok_t = false;
            ev.kind = AcEventKind::SceneControl;
            ev.raw_time_ms = parse_i32(args[0], &ok_t);
            ev.raw_end_time_ms = ev.raw_time_ms;
            ev.time_ms = ev.raw_time_ms;
            ev.end_time_ms = ev.raw_time_ms;
            ev.sc_type = args[1];
            if (!ok_t) {
                session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::InvalidNumericToken,
                                 source_file, line_no, exp_id, "invalid timing in scenecontrol", false);
            }
            for (size_t i = 2; i < args.size(); ++i) {
                ev.sc_params.push_back(args[i]);
                AcScenecontrolArg arg = ArcCreateAffCompiler::parse_scenecontrol_arg(args[i]);
                if (arg.is_string && !arg.was_quoted) {
                    session.add_diag(AcDiagnosticSeverity::Info, AcDiagnosticCode::UnquotedSceneControlString,
                                     source_file, line_no, exp_id,
                                     "unquoted non-numeric scenecontrol argument: " + args[i], false);
                }
                ev.sc_args.push_back(std::move(arg));
            }
        } else {
            ev.kind = AcEventKind::Custom;
            ev.custom_keyword = std::string(kw);
            ev.custom_args = args;
            session.add_diag(AcDiagnosticSeverity::Info, AcDiagnosticCode::UnknownStatement,
                             source_file, line_no, exp_id,
                             "unrecognized AFF statement: " + std::string(kw), false);
        }

        unit.events.push_back(std::move(ev));
    }

    if (current_group != 0) {
        session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::UnclosedTimingGroup,
                         source_file, line_no, exp_id, "unclosed timinggroup block at end of file", false);
    }
    if (in_body && !found_base_timing) {
        session.add_diag(AcDiagnosticSeverity::Warning, AcDiagnosticCode::MissingBaseTiming,
                         source_file, 0, exp_id, "missing base timing(0,...) in timing group 0", false);
    }

    return unit;
}

void merge_expanded_child(ParsedFileUnit& parent,
                          ParsedFileUnit&& child,
                          AcExpansionInstance& child_exp,
                          bool is_fragment,
                          int32_t offset_ms) {
    if (is_fragment && offset_ms != 0) {
        for (auto& ev : child.events) {
            if (ev.kind == AcEventKind::Timing && ev.raw_time_ms == 0) {
                // Base t=0 timing stays pinned at 0 per ArcCreate AffChartReader.File.cs:320.
                ev.origin.applied_time_offset_ms = 0;
                continue;
            }
            ev.time_ms = sat_add_i32(ev.time_ms, offset_ms);
            if (ev.kind == AcEventKind::Hold || ev.kind == AcEventKind::Arc || ev.kind == AcEventKind::Camera) {
                ev.end_time_ms = sat_add_i32(ev.end_time_ms, offset_ms);
            } else {
                ev.end_time_ms = ev.time_ms;
            }
            for (int32_t& at : ev.arctaps) at = sat_add_i32(at, offset_ms);
            for (auto& item : ev.arctap_items) {
                item.time_ms = sat_add_i32(item.time_ms, offset_ms);
            }
        }
    }

    // Count group-0 non-directive events to apply ArcCreate's base timing group drop rule.
    size_t child_base_events = 0;
    bool child_base_has_non_timing = false;
    for (const auto& ev : child.events) {
        if (ev.kind == AcEventKind::Include || ev.kind == AcEventKind::Fragment) continue;
        if (ev.timing_group == 0) {
            ++child_base_events;
            if (ev.kind != AcEventKind::Timing) child_base_has_non_timing = true;
        }
    }
    const bool drop_base = (child_base_events == 0u) || (child_base_events == 1u && !child_base_has_non_timing);
    child_exp.dropped_base_group = drop_base;

    int32_t next_id = 1;
    for (const auto& tg : parent.timing_groups) next_id = std::max(next_id, tg.id + 1);

    std::unordered_map<int32_t, int32_t> remap;
    for (auto& tg : child.timing_groups) {
        if (drop_base && tg.id == 0) continue;
        if (parent.timing_groups.size() >= kMaxTimingGroups) break;
        const int32_t old_id = tg.id;
        const int32_t nid = next_id++;
        remap[old_id] = nid;
        child_exp.group_id_remap.emplace_back(old_id, nid);
        tg.id = nid;
        parent.timing_groups.push_back(std::move(tg));
    }

    for (auto& ev : child.events) {
        if (ev.kind == AcEventKind::Include || ev.kind == AcEventKind::Fragment) {
            // Preserve nested reference directives in IR for full provenance; remap group if kept.
            if (auto it = remap.find(ev.timing_group); it != remap.end()) {
                ev.timing_group = it->second;
            } else {
                ev.timing_group = 0;
            }
            if (parent.events.size() < kMaxAffEvents) {
                parent.events.push_back(std::move(ev));
            }
            continue;
        }
        if (drop_base && ev.timing_group == 0) continue;
        if (parent.events.size() >= kMaxAffEvents) break;
        const auto it = remap.find(ev.timing_group);
        if (it == remap.end()) continue;
        ev.timing_group = it->second;
        for (auto& item : ev.arctap_items) {
            item.timing_group = it->second;
        }
        parent.events.push_back(std::move(ev));
    }
}

ParsedFileUnit parse_and_expand_unit(std::string_view aff_text,
                                     AcExpansionInstanceId exp_id,
                                     const std::string& source_file,
                                     uint32_t depth,
                                     bool editable,
                                     int32_t cumulative_offset_ms,
                                     ParseSession& session) {
    ParsedFileUnit unit = parse_single_file_unit(
        aff_text, exp_id, source_file, depth, editable, cumulative_offset_ms, session);

    for (const auto& ref : unit.pending_refs) {
        std::optional<std::string> child_text = session.resolve_child_text(ref.resolved_rel_path);
        if (!child_text) {
            session.add_diag(AcDiagnosticSeverity::Error, AcDiagnosticCode::MissingReferencedFile,
                             source_file, ref.directive_line, exp_id,
                             "unable to resolve referenced AFF file: " + ref.resolved_rel_path, true);
            continue;
        }

        const AcExpansionInstanceId child_exp_id = session.next_expansion_id++;
        const int32_t child_cum_offset = ref.is_fragment
                                             ? sat_add_i32(cumulative_offset_ms, ref.local_offset_ms)
                                             : cumulative_offset_ms;
        const bool child_editable = editable && !ref.is_fragment;

        const size_t exp_vec_idx = session.expansions.size();
        session.expansions.push_back(AcExpansionInstance{
            child_exp_id,
            exp_id,
            depth + 1u,
            ref.is_fragment,
            child_editable,
            ref.is_fragment ? ref.local_offset_ms : 0,
            child_cum_offset,
            ref.resolved_rel_path,
            ref.raw_path,
            kInvalidEventId,
            ref.directive_line,
            false,
            {},
        });

        unit.events[ref.directive_event_index].target_expansion_id = child_exp_id;
        unit.events[ref.directive_event_index].ref_resolved = true;

        const std::string stack_key = to_lower_ascii(ref.resolved_rel_path);
        session.active_stack.insert(stack_key);
        ParsedFileUnit child = parse_and_expand_unit(
            *child_text, child_exp_id, ref.resolved_rel_path, depth + 1u,
            child_editable, child_cum_offset, session);
        session.active_stack.erase(stack_key);

        merge_expanded_child(unit, std::move(child), session.expansions[exp_vec_idx],
                             ref.is_fragment, ref.local_offset_ms);
    }

    return unit;
}

// -----------------------------------------------------------------------------
// Stage 3: Document Finalization, Stable IDs, Indexing & Structural Fingerprint
// -----------------------------------------------------------------------------

uint64_t fnv1a_mix(uint64_t h, const void* data, size_t len) noexcept {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ull;
    }
    return h;
}

template <typename T>
uint64_t fnv1a_val(uint64_t h, const T& v) noexcept {
    return fnv1a_mix(h, &v, sizeof(T));
}

uint64_t fnv1a_str(uint64_t h, std::string_view sv) noexcept {
    const uint64_t len = sv.size();
    h = fnv1a_val(h, len);
    return fnv1a_mix(h, sv.data(), sv.size());
}

uint64_t compute_document_fingerprint(const AcChartDocument& doc) noexcept {
    uint64_t h = 14695981039346656037ull;
    h = fnv1a_val(h, doc.audio_offset);
    h = fnv1a_val(h, doc.has_density_factor);
    h = fnv1a_val(h, doc.density_factor);
    for (const auto& hdr : doc.headers) {
        h = fnv1a_str(h, hdr.key);
        h = fnv1a_str(h, hdr.value);
    }
    for (const auto& exp : doc.expansions) {
        h = fnv1a_val(h, exp.id);
        h = fnv1a_val(h, exp.parent_id);
        h = fnv1a_val(h, exp.is_fragment);
        h = fnv1a_val(h, exp.cumulative_offset_ms);
        h = fnv1a_str(h, exp.source_file);
    }
    for (const auto& tg : doc.timing_groups) {
        h = fnv1a_val(h, tg.id);
        h = fnv1a_val(h, tg.expansion_id);
        h = fnv1a_str(h, tg.raw_attributes);
        h = fnv1a_str(h, tg.props.name);
    }
    for (const auto& ev : doc.events) {
        h = fnv1a_val(h, ev.id);
        h = fnv1a_val(h, ev.kind);
        h = fnv1a_val(h, ev.timing_group);
        h = fnv1a_val(h, ev.raw_time_ms);
        h = fnv1a_val(h, ev.time_ms);
        h = fnv1a_val(h, ev.end_time_ms);
        h = fnv1a_val(h, ev.bpm);
        h = fnv1a_val(h, ev.beats);
        h = fnv1a_val(h, ev.lane);
        h = fnv1a_val(h, ev.x1);
        h = fnv1a_val(h, ev.x2);
        h = fnv1a_val(h, ev.y1);
        h = fnv1a_val(h, ev.y2);
        h = fnv1a_str(h, ev.easing);
        h = fnv1a_val(h, ev.color);
        h = fnv1a_str(h, ev.fx);
        h = fnv1a_str(h, ev.arctype);
        h = fnv1a_val(h, ev.arc_resolution);
        h = fnv1a_val(h, ev.duration_ms);
        h = fnv1a_str(h, ev.sc_type);
        for (const auto& p : ev.sc_params) h = fnv1a_str(h, p);
        for (const auto& at : ev.arctap_items) {
            h = fnv1a_val(h, at.event_id);
            h = fnv1a_val(h, at.parent_arc_id);
            h = fnv1a_val(h, at.child_index);
            h = fnv1a_val(h, at.raw_time_ms);
            h = fnv1a_val(h, at.time_ms);
            h = fnv1a_val(h, at.width);
        }
        h = fnv1a_val(h, ev.origin.expansion_id);
        h = fnv1a_val(h, ev.origin.local_line);
        h = fnv1a_val(h, ev.origin.source_order);
        h = fnv1a_str(h, ev.raw_line);
    }
    return h;
}

std::string build_event_structural_key(const AcChartDocument& doc, const AcEvent& ev) {
    std::ostringstream os;
    os << static_cast<int>(ev.kind) << '|'
       << doc.source_file_for(ev.origin) << '|'
       << ev.origin.applied_time_offset_ms << '|'
       << ev.timing_group << '|'
       << ev.time_ms << '|'
       << ev.end_time_ms << '|';
    switch (ev.kind) {
        case AcEventKind::Timing:
            os << ev.bpm << '|' << ev.beats;
            break;
        case AcEventKind::Tap:
        case AcEventKind::Hold:
            os << ev.lane;
            break;
        case AcEventKind::Arc:
            os << ev.x1 << '|' << ev.x2 << '|' << ev.y1 << '|' << ev.y2 << '|'
               << ev.easing << '|' << ev.color << '|' << ev.fx << '|' << ev.arctype;
            break;
        case AcEventKind::Camera:
            os << ev.cam_tx << '|' << ev.cam_ty << '|' << ev.cam_tz << '|'
               << ev.cam_rx << '|' << ev.cam_ry << '|' << ev.cam_rz << '|'
               << ev.cam_easing << '|' << ev.duration_ms;
            break;
        case AcEventKind::SceneControl:
            os << ev.sc_type;
            for (const auto& p : ev.sc_params) os << '|' << p;
            break;
        case AcEventKind::Include:
        case AcEventKind::Fragment:
            os << ev.ref_sanitized_path << '|' << ev.ref_offset_ms;
            break;
        case AcEventKind::Custom:
            os << ev.raw_line;
            break;
    }
    return os.str();
}

std::string build_event_line_key(const AcChartDocument& doc, const AcEvent& ev) {
    std::ostringstream os;
    os << static_cast<int>(ev.kind) << '|'
       << doc.source_file_for(ev.origin) << '|'
       << ev.origin.expansion_id << '|'
       << ev.origin.local_line << '|'
       << ev.timing_group;
    return os.str();
}

} // namespace

// -----------------------------------------------------------------------------
// AcTimingGroupProps public API
// -----------------------------------------------------------------------------

AcTimingGroupProps AcTimingGroupProps::parse(std::string_view raw_attrs,
                                             std::vector<std::string>* out_warnings) {
    GroupAttrDiagSink sink{nullptr, out_warnings, {}, 0, kRootExpansionId};
    return parse_timing_group_props_impl(raw_attrs, out_warnings ? &sink : nullptr);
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

// -----------------------------------------------------------------------------
// AcChartDocument queries & cross-edit mapping
// -----------------------------------------------------------------------------

const AcEvent* AcChartDocument::find_event(AcEventId id) const noexcept {
    if (id == kInvalidEventId) return nullptr;
    const auto it = event_id_to_index.find(id);
    if (it == event_id_to_index.end() || it->second >= events.size()) return nullptr;
    return &events[it->second];
}

const AcArcTapItem* AcChartDocument::find_arctap(AcEventId id,
                                                 const AcEvent** out_parent_arc) const noexcept {
    if (out_parent_arc) *out_parent_arc = nullptr;
    if (id == kInvalidEventId) return nullptr;
    const auto it = arctap_id_to_handle_index.find(id);
    if (it == arctap_id_to_handle_index.end() || it->second >= all_arctaps.size()) return nullptr;
    const AcArcTapHandle& h = all_arctaps[it->second];
    if (h.arc_event_index >= events.size()) return nullptr;
    const AcEvent& arc = events[h.arc_event_index];
    if (h.child_index >= arc.arctap_items.size()) return nullptr;
    if (out_parent_arc) *out_parent_arc = &arc;
    return &arc.arctap_items[h.child_index];
}

const AcTimingGroup* AcChartDocument::find_group(int32_t group_id) const noexcept {
    const auto it = group_id_to_index.find(group_id);
    if (it == group_id_to_index.end() || it->second >= timing_groups.size()) return nullptr;
    return &timing_groups[it->second];
}

const AcExpansionInstance* AcChartDocument::find_expansion(AcExpansionInstanceId id) const noexcept {
    for (const auto& exp : expansions) {
        if (exp.id == id) return &exp;
    }
    return nullptr;
}

const std::vector<int32_t>* AcChartDocument::find_groups_by_name(std::string_view name) const noexcept {
    const auto it = group_name_to_ids.find(std::string(name));
    if (it == group_name_to_ids.end()) return nullptr;
    return &it->second;
}

std::string_view AcChartDocument::source_file_for(const AcSourceOrigin& origin) const noexcept {
    if (const auto* exp = find_expansion(origin.expansion_id)) {
        return exp->source_file;
    }
    return {};
}

int32_t AcChartDocument::effective_end_ms(int32_t audio_length_ms,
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

bool AcChartDocument::equals_structural(const AcChartDocument& other) const noexcept {
    return audio_offset == other.audio_offset &&
           has_audio_offset == other.has_audio_offset &&
           density_factor == other.density_factor &&
           has_density_factor == other.has_density_factor &&
           raw_density_factor == other.raw_density_factor &&
           max_event_ms == other.max_event_ms &&
           min_event_ms == other.min_event_ms &&
           has_any_timed_event == other.has_any_timed_event &&
           headers == other.headers &&
           extra_headers == other.extra_headers &&
           expansions == other.expansions &&
           timing_groups == other.timing_groups &&
           group_name_to_id == other.group_name_to_id &&
           group_name_to_ids == other.group_name_to_ids &&
           events == other.events &&
           all_arctaps == other.all_arctaps &&
           resource_refs == other.resource_refs &&
           diagnostics == other.diagnostics &&
           content_fingerprint == other.content_fingerprint;
}

AcEventEditMapping AcChartDocument::map_event_identities(const AcChartDocument& prev,
                                                         const AcChartDocument& next) {
    AcEventEditMapping m;
    m.from_fingerprint = prev.content_fingerprint;
    m.to_fingerprint = next.content_fingerprint;

    std::unordered_map<std::string, std::queue<size_t>> next_by_struct;
    for (size_t j = 0; j < next.events.size(); ++j) {
        next_by_struct[build_event_structural_key(next, next.events[j])].push(j);
    }

    std::vector<bool> prev_matched(prev.events.size(), false);
    std::vector<bool> next_matched(next.events.size(), false);

    auto match_arc_children = [&](const AcEvent& old_arc, const AcEvent& new_arc) {
        if (old_arc.kind != AcEventKind::Arc || new_arc.kind != AcEventKind::Arc) return;
        std::vector<bool> new_used(new_arc.arctap_items.size(), false);
        for (const auto& old_at : old_arc.arctap_items) {
            int best = -1;
            for (size_t k = 0; k < new_arc.arctap_items.size(); ++k) {
                if (new_used[k]) continue;
                const auto& cand = new_arc.arctap_items[k];
                if (cand.time_ms == old_at.time_ms && std::fabs(cand.width - old_at.width) <= 1e-4f) {
                    best = static_cast<int>(k);
                    break;
                }
            }
            if (best < 0 && old_at.child_index < new_arc.arctap_items.size() && !new_used[old_at.child_index]) {
                best = static_cast<int>(old_at.child_index);
            }
            if (best >= 0) {
                new_used[static_cast<size_t>(best)] = true;
                const AcEventId nid = new_arc.arctap_items[static_cast<size_t>(best)].event_id;
                m.old_to_new[old_at.event_id] = nid;
                m.new_to_old[nid] = old_at.event_id;
            } else {
                m.removed_ids.push_back(old_at.event_id);
            }
        }
        for (size_t k = 0; k < new_arc.arctap_items.size(); ++k) {
            if (!new_used[k]) m.added_ids.push_back(new_arc.arctap_items[k].event_id);
        }
    };

    // Pass 1: exact structural match
    for (size_t i = 0; i < prev.events.size(); ++i) {
        const std::string key = build_event_structural_key(prev, prev.events[i]);
        auto it = next_by_struct.find(key);
        if (it == next_by_struct.end() || it->second.empty()) continue;
        const size_t j = it->second.front();
        it->second.pop();
        prev_matched[i] = true;
        next_matched[j] = true;
        m.old_to_new[prev.events[i].id] = next.events[j].id;
        m.new_to_old[next.events[j].id] = prev.events[i].id;
        match_arc_children(prev.events[i], next.events[j]);
    }

    // Pass 2: in-place edit match by (kind, source_file, expansion_id, line, timing_group)
    std::unordered_map<std::string, std::queue<size_t>> next_by_line;
    for (size_t j = 0; j < next.events.size(); ++j) {
        if (!next_matched[j]) {
            next_by_line[build_event_line_key(next, next.events[j])].push(j);
        }
    }
    for (size_t i = 0; i < prev.events.size(); ++i) {
        if (prev_matched[i]) continue;
        const std::string key = build_event_line_key(prev, prev.events[i]);
        auto it = next_by_line.find(key);
        if (it == next_by_line.end() || it->second.empty()) continue;
        const size_t j = it->second.front();
        it->second.pop();
        prev_matched[i] = true;
        next_matched[j] = true;
        m.old_to_new[prev.events[i].id] = next.events[j].id;
        m.new_to_old[next.events[j].id] = prev.events[i].id;
        match_arc_children(prev.events[i], next.events[j]);
    }

    for (size_t i = 0; i < prev.events.size(); ++i) {
        if (!prev_matched[i]) {
            m.removed_ids.push_back(prev.events[i].id);
            for (const auto& at : prev.events[i].arctap_items) {
                m.removed_ids.push_back(at.event_id);
            }
        }
    }
    for (size_t j = 0; j < next.events.size(); ++j) {
        if (!next_matched[j]) {
            m.added_ids.push_back(next.events[j].id);
            for (const auto& at : next.events[j].arctap_items) {
                m.added_ids.push_back(at.event_id);
            }
        }
    }

    return m;
}

// -----------------------------------------------------------------------------
// ArcCreateAffCompiler public entrypoints
// -----------------------------------------------------------------------------

std::optional<std::string> ArcCreateAffCompiler::read_song_file(
    const std::string& base_dir, std::string_view relative_path) {
    if (relative_path.empty() || relative_path.find_first_of(":\\") != std::string_view::npos ||
        relative_path.front() == '/' || relative_path.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }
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
    arg.raw_token = std::string(raw_token);
    if (raw_token.size() >= 2 && raw_token.front() == '"' && raw_token.back() == '"') {
        arg.is_string = true;
        arg.was_quoted = true;
        arg.string_val = unquote_aff_string(raw_token);
        return arg;
    }
    bool ok = false;
    const float v = parse_f32_raw(raw_token, &ok);
    if (ok) {
        arg.is_string = false;
        arg.number_val = v;
        return arg;
    }
    arg.is_string = true;
    arg.was_quoted = false;
    arg.string_val = std::string(raw_token);
    return arg;
}

int32_t AcAffCompileResult::effective_end_ms(int32_t audio_length_ms,
                                             bool has_scenecontrol_graph) const noexcept {
    if (document) return document->effective_end_ms(audio_length_ms, has_scenecontrol_graph);
    if (audio_length_ms <= 0) return max_event_ms;
    const int64_t audio_chart_end = static_cast<int64_t>(audio_length_ms) - static_cast<int64_t>(audio_offset);
    const int64_t clamped = std::clamp<int64_t>(audio_chart_end, 0,
                                                static_cast<int64_t>(std::numeric_limits<int32_t>::max()));
    if (has_scenecontrol_graph || clamped > max_event_ms) {
        return std::max(max_event_ms, static_cast<int32_t>(clamped));
    }
    return max_event_ms;
}

AcAffParseResult ArcCreateAffCompiler::parse_document(std::string_view aff_text,
                                                      const AcAffParseOptions& options) {
    AcAffParseResult out;
    ParseSession session{options};
    session.max_depth = std::clamp(options.max_include_depth, 0, kHardMaxIncludeDepth);
    session.can_resolve = static_cast<bool>(options.resolve_file) || !options.base_dir.empty();

    std::string root_file = options.root_filename.empty() ? std::string("<root>.aff") : options.root_filename;
    if (!options.root_filename.empty()) {
        if (const auto safe_root = sanitize_include_path(options.root_filename)) {
            root_file = *safe_root;
            const std::string root_key = to_lower_ascii(root_file);
            session.all_includes.insert(root_key);
            session.active_stack.insert(root_key);
        }
    }

    session.expansions.push_back(AcExpansionInstance{
        kRootExpansionId,
        kRootExpansionId,
        0u,
        false,
        true,
        0,
        0,
        root_file,
        {},
        kInvalidEventId,
        0u,
        false,
        {},
    });

    ParsedFileUnit root_unit = parse_and_expand_unit(
        aff_text, kRootExpansionId, root_file, 0u, true, 0, session);

    auto doc = std::make_shared<AcChartDocument>();
    doc->audio_offset = root_unit.audio_offset;
    doc->has_audio_offset = root_unit.has_audio_offset;
    doc->density_factor = root_unit.density_factor;
    doc->has_density_factor = root_unit.has_density_factor;
    doc->raw_density_factor = std::move(root_unit.raw_density_factor);
    doc->headers = std::move(root_unit.headers);
    doc->extra_headers = std::move(root_unit.extra_headers);
    doc->expansions = std::move(session.expansions);
    doc->timing_groups = std::move(root_unit.timing_groups);
    doc->events = std::move(root_unit.events);

    // Build group indices & detect duplicate group names cleanly
    doc->group_id_to_index.reserve(doc->timing_groups.size());
    for (size_t i = 0; i < doc->timing_groups.size(); ++i) {
        const auto& tg = doc->timing_groups[i];
        doc->group_id_to_index[tg.id] = i;
        if (!tg.props.name.empty()) {
            auto& ids = doc->group_name_to_ids[tg.props.name];
            if (!ids.empty()) {
                session.add_diag(
                    AcDiagnosticSeverity::Warning,
                    AcDiagnosticCode::DuplicateGroupName,
                    tg.source_file,
                    tg.origin.local_line,
                    tg.expansion_id,
                    "duplicate timinggroup name '" + tg.props.name + "' (group " +
                        std::to_string(ids.front()) + " and group " + std::to_string(tg.id) + ")",
                    false);
            }
            ids.push_back(tg.id);
            doc->group_name_to_id[tg.props.name] = tg.id;
        }
    }

    // Assign stable monotonic document-local EventIds, link parent Arc -> child ArcTaps,
    // link expansion directive_event_ids, collect resource references & bounds.
    AcEventId next_id = 1u;
    int32_t camera_order = 0;
    doc->event_id_to_index.reserve(doc->events.size());

    for (size_t i = 0; i < doc->events.size(); ++i) {
        AcEvent& ev = doc->events[i];
        ev.id = next_id++;
        doc->event_id_to_index[ev.id] = i;

        if (ev.kind != AcEventKind::Include && ev.kind != AcEventKind::Fragment && ev.kind != AcEventKind::Custom) {
            const int32_t lo = std::min(ev.time_ms, ev.end_time_ms);
            const int32_t hi = std::max(ev.time_ms, ev.end_time_ms);
            if (!doc->has_any_timed_event) {
                doc->min_event_ms = lo;
                doc->max_event_ms = hi;
                doc->has_any_timed_event = true;
            } else {
                doc->min_event_ms = std::min(doc->min_event_ms, lo);
                doc->max_event_ms = std::max(doc->max_event_ms, hi);
            }
        }

        if (ev.kind == AcEventKind::Camera) {
            ev.camera_order = camera_order++;
        } else if (ev.kind == AcEventKind::Arc) {
            for (uint32_t j = 0; j < ev.arctap_items.size(); ++j) {
                auto& item = ev.arctap_items[j];
                item.event_id = next_id++;
                item.parent_arc_id = ev.id;
                item.child_index = j;
                item.timing_group = ev.timing_group;

                const size_t handle_idx = doc->all_arctaps.size();
                doc->all_arctaps.push_back(AcArcTapHandle{item.event_id, ev.id, i, j});
                doc->arctap_id_to_handle_index[item.event_id] = handle_idx;

                if (!doc->has_any_timed_event) {
                    doc->min_event_ms = item.time_ms;
                    doc->max_event_ms = item.time_ms;
                    doc->has_any_timed_event = true;
                } else {
                    doc->min_event_ms = std::min(doc->min_event_ms, item.time_ms);
                    doc->max_event_ms = std::max(doc->max_event_ms, item.time_ms);
                }
            }
            const std::string norm_sfx = normalize_arc_sfx_path(ev.fx);
            if (!norm_sfx.empty()) {
                doc->resource_refs.push_back(AcResourceRef{
                    AcResourceRefKind::ArcSfx,
                    ev.id,
                    ev.origin.expansion_id,
                    ev.fx,
                    norm_sfx,
                    false,
                });
            }
        } else if (ev.kind == AcEventKind::Include || ev.kind == AcEventKind::Fragment) {
            if (ev.ref_resolved && ev.target_expansion_id != kRootExpansionId) {
                for (auto& exp : doc->expansions) {
                    if (exp.id == ev.target_expansion_id) {
                        exp.directive_event_id = ev.id;
                        break;
                    }
                }
            }
            doc->resource_refs.push_back(AcResourceRef{
                ev.kind == AcEventKind::Include ? AcResourceRefKind::AffInclude : AcResourceRefKind::AffFragment,
                ev.id,
                ev.origin.expansion_id,
                ev.ref_raw_path,
                ev.ref_sanitized_path,
                ev.ref_resolved,
            });
        }
    }

    doc->diagnostics = std::move(session.diagnostics);
    doc->content_fingerprint = compute_document_fingerprint(*doc);

    out.document = std::move(doc);
    out.warnings = std::move(session.legacy_warnings);
    out.ok = true;
    return out;
}

AcNativeExportResult ArcCreateAffCompiler::export_native(const AcChartDocument& doc) {
    return ArcCreateNativeAffExporter::export_native(doc);
}

AcAffCompileResult ArcCreateAffCompiler::compile(std::string_view aff_text,
                                                 const AcAffParseOptions& options) {
    AcAffCompileResult res;
    AcAffParseResult parsed = parse_document(aff_text, options);
    if (!parsed.ok || !parsed.document) {
        res.error = parsed.error.empty() ? "Failed to parse ArcCreate AFF document" : parsed.error;
        res.warnings = std::move(parsed.warnings);
        return res;
    }

    const AcChartDocument& doc = *parsed.document;
    AcNativeExportResult exported = ArcCreateNativeAffExporter::export_native(doc);
    if (!exported.ok) {
        res.error = exported.error.empty() ? "Failed to export native AFF" : exported.error;
        res.document = std::move(parsed.document);
        res.warnings = std::move(parsed.warnings);
        return res;
    }

    res.audio_offset = doc.audio_offset;
    res.density_factor = doc.density_factor;
    res.has_density_factor = doc.has_density_factor;
    res.max_event_ms = std::max(0, doc.max_event_ms);
    res.timing_groups = doc.timing_groups;
    res.group_name_to_id = doc.group_name_to_id;

    // Populate legacy event views directly from the immutable Chart IR
    for (const auto& ev : doc.events) {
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
            ce.order = ev.camera_order;
            ce.event_id = ev.id;
            if (const auto* tg = doc.find_group(ev.timing_group)) {
                ce.ignore_mirror = tg->props.ignore_mirror;
            }
            res.camera_events.push_back(ce);
        } else if (ev.kind == AcEventKind::SceneControl) {
            res.scenecontrol_events.push_back(AcScenecontrolEvent{
                ev.time_ms, ev.timing_group, ev.sc_type, ev.sc_params, ev.sc_args, ev.id});
        } else if (ev.kind == AcEventKind::Timing) {
            // Preserve legacy behavior for timing_points (zero beats normalized to 4.0f in legacy view,
            // while doc.events preserves the untouched original beats!).
            float legacy_beats = ev.beats;
            if (std::fabs(ev.bpm) > 1e-6f && std::fabs(legacy_beats) <= 1e-6f) {
                legacy_beats = 4.0f;
            }
            res.timing_points.push_back(AcTimingPoint{
                ev.timing_group, ev.time_ms, ev.bpm, legacy_beats, ev.id});
        } else if (ev.kind == AcEventKind::Arc) {
            for (const auto& item : ev.arctap_items) {
                if (item.has_explicit_width && std::fabs(item.width - 1.0f) > 1e-4f) {
                    res.wide_arctaps.push_back(AcWideArcTap{
                        ev.timing_group,
                        std::max<int32_t>(0, item.time_ms),
                        item.width,
                        item.event_id,
                        item.parent_arc_id,
                        item.child_index,
                    });
                }
            }
        }
    }

    res.warnings = std::move(parsed.warnings);
    res.warnings.insert(res.warnings.end(),
                        std::make_move_iterator(exported.warnings.begin()),
                        std::make_move_iterator(exported.warnings.end()));

    res.native_aff = std::move(exported.native_aff);
    res.modified_for_native = exported.modified_for_native;
    res.lossy_items = std::move(exported.lossy_items);
    res.document = std::move(parsed.document);
    res.ok = true;
    return res;
}

} // namespace ark_scenecontrol_ext
