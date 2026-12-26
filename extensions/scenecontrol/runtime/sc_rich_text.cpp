#include "sc_rich_text.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace ark_scenecontrol_ext {

namespace {

constexpr size_t kMaxTagStackDepth = 64u;
constexpr float kMinFontSize = 1.0f;
constexpr float kMaxFontSize = 512.0f;

inline char ascii_lower(char ch) noexcept {
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

inline bool iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    }
    return true;
}

inline bool istarts_with(std::string_view s, std::string_view prefix) noexcept {
    if (s.size() < prefix.size()) return false;
    return iequals(s.substr(0, prefix.size()), prefix);
}

inline std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) sv.remove_suffix(1);
    return sv;
}

inline std::string_view unquote(std::string_view sv) noexcept {
    sv = trim_ascii(sv);
    if (sv.size() >= 2 &&
        ((sv.front() == '"' && sv.back() == '"') || (sv.front() == '\'' && sv.back() == '\''))) {
        sv.remove_prefix(1);
        sv.remove_suffix(1);
    }
    return trim_ascii(sv);
}

inline int hex_nibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

inline bool parse_hex_byte(std::string_view s, uint8_t* out) noexcept {
    if (s.size() != 2) return false;
    const int hi = hex_nibble(s[0]);
    const int lo = hex_nibble(s[1]);
    if (hi < 0 || lo < 0) return false;
    *out = static_cast<uint8_t>((hi << 4) | lo);
    return true;
}

inline bool parse_float_strict(std::string_view s, float* out) noexcept {
    s = trim_ascii(s);
    if (s.empty() || s.size() >= 64) return false;
    char buf[64];
    std::memcpy(buf, s.data(), s.size());
    buf[s.size()] = '\0';
    char* end = nullptr;
    const float v = std::strtof(buf, &end);
    if (!end || end != buf + s.size() || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

inline bool parse_size_spec(std::string_view raw,
                            float base_size,
                            float current_size,
                            float* out_size) noexcept {
    std::string_view v = unquote(raw);
    if (v.empty()) return false;

    if (v.back() == '%') {
        float pct = 0.0f;
        if (!parse_float_strict(v.substr(0, v.size() - 1), &pct) || pct <= 0.0f) return false;
        *out_size = std::clamp(base_size * (pct * 0.01f), kMinFontSize, kMaxFontSize);
        return true;
    }
    if (v.size() >= 2 && iequals(v.substr(v.size() - 2), "em")) {
        float em = 0.0f;
        if (!parse_float_strict(v.substr(0, v.size() - 2), &em) || em <= 0.0f) return false;
        *out_size = std::clamp(base_size * em, kMinFontSize, kMaxFontSize);
        return true;
    }
    if (v.size() >= 2 && iequals(v.substr(v.size() - 2), "px")) {
        v.remove_suffix(2);
    }
    const bool is_relative = (!v.empty() && (v.front() == '+' || v.front() == '-'));
    float num = 0.0f;
    if (!parse_float_strict(v, &num)) return false;
    const float resolved = is_relative ? (current_size + num) : num;
    if (resolved <= 0.0f) return false;
    *out_size = std::clamp(resolved, kMinFontSize, kMaxFontSize);
    return true;
}

inline bool is_utf8_cont(uint8_t b) noexcept {
    return (b & 0xC0u) == 0x80u;
}

} // namespace

size_t utf8_codepoint_byte_len(std::string_view utf8, size_t offset) noexcept {
    if (offset >= utf8.size()) return 0;
    const uint8_t b0 = static_cast<uint8_t>(utf8[offset]);
    if (b0 < 0x80u) return 1;
    const size_t rem = utf8.size() - offset;
    if (b0 >= 0xC2u && b0 <= 0xDFu) {
        if (rem >= 2 && is_utf8_cont(static_cast<uint8_t>(utf8[offset + 1]))) return 2;
        return 1;
    }
    if (b0 >= 0xE0u && b0 <= 0xEFu) {
        if (rem >= 3) {
            const uint8_t b1 = static_cast<uint8_t>(utf8[offset + 1]);
            const uint8_t b2 = static_cast<uint8_t>(utf8[offset + 2]);
            if (is_utf8_cont(b1) && is_utf8_cont(b2)) {
                const bool overlong = (b0 == 0xE0u && b1 < 0xA0u);
                const bool surrogate = (b0 == 0xEDu && b1 >= 0xA0u);
                if (!overlong && !surrogate) return 3;
            }
        }
        return 1;
    }
    if (b0 >= 0xF0u && b0 <= 0xF4u) {
        if (rem >= 4) {
            const uint8_t b1 = static_cast<uint8_t>(utf8[offset + 1]);
            const uint8_t b2 = static_cast<uint8_t>(utf8[offset + 2]);
            const uint8_t b3 = static_cast<uint8_t>(utf8[offset + 3]);
            if (is_utf8_cont(b1) && is_utf8_cont(b2) && is_utf8_cont(b3)) {
                const bool overlong = (b0 == 0xF0u && b1 < 0x90u);
                const bool above_max = (b0 == 0xF4u && b1 >= 0x90u);
                if (!overlong && !above_max) return 4;
            }
        }
        return 1;
    }
    return 1;
}

bool is_valid_utf8(std::string_view utf8) noexcept {
    size_t i = 0;
    while (i < utf8.size()) {
        const uint8_t b0 = static_cast<uint8_t>(utf8[i]);
        if (b0 < 0x80u) {
            ++i;
            continue;
        }
        const size_t len = utf8_codepoint_byte_len(utf8, i);
        if (len == 1) return false; // non-ASCII byte did not start a valid multi-byte sequence
        i += len;
    }
    return true;
}

std::string_view truncate_utf8_safe(std::string_view utf8,
                                    size_t max_bytes,
                                    size_t max_codepoints,
                                    bool* out_truncated,
                                    size_t* out_codepoints) noexcept {
    size_t off = 0;
    size_t cps = 0;
    bool trunc = false;

    while (off < utf8.size()) {
        const size_t step = utf8_codepoint_byte_len(utf8, off);
        if (step == 0) break;
        if (max_codepoints > 0 && cps >= max_codepoints) {
            trunc = true;
            break;
        }
        if (max_bytes > 0 && off + step > max_bytes) {
            trunc = true;
            break;
        }
        off += step;
        ++cps;
    }

    if (out_truncated) *out_truncated = trunc;
    if (out_codepoints) *out_codepoints = cps;
    return utf8.substr(0, off);
}

bool parse_tmp_color(std::string_view value,
                     uint32_t base_rgba,
                     uint32_t* out_rgba) noexcept {
    if (!out_rgba) return false;
    const std::string_view v = unquote(value);
    if (v.empty()) return false;

    if (v.front() == '#') {
        const std::string_view hex = v.substr(1);
        const uint8_t base_a = static_cast<uint8_t>(base_rgba & 0xFFu);
        if (hex.size() == 3 || hex.size() == 4) {
            const int r = hex_nibble(hex[0]);
            const int g = hex_nibble(hex[1]);
            const int b = hex_nibble(hex[2]);
            const int a = (hex.size() == 4) ? hex_nibble(hex[3]) : -2;
            if (r < 0 || g < 0 || b < 0 || (hex.size() == 4 && a < 0)) return false;
            const uint8_t rb = static_cast<uint8_t>((r << 4) | r);
            const uint8_t gb = static_cast<uint8_t>((g << 4) | g);
            const uint8_t bb = static_cast<uint8_t>((b << 4) | b);
            const uint8_t ab = (hex.size() == 4) ? static_cast<uint8_t>((a << 4) | a) : base_a;
            *out_rgba = (static_cast<uint32_t>(rb) << 24) |
                        (static_cast<uint32_t>(gb) << 16) |
                        (static_cast<uint32_t>(bb) << 8) |
                        static_cast<uint32_t>(ab);
            return true;
        }
        if (hex.size() == 6 || hex.size() == 8) {
            uint8_t rb = 0, gb = 0, bb = 0, ab = base_a;
            if (!parse_hex_byte(hex.substr(0, 2), &rb) ||
                !parse_hex_byte(hex.substr(2, 2), &gb) ||
                !parse_hex_byte(hex.substr(4, 2), &bb)) {
                return false;
            }
            if (hex.size() == 8 && !parse_hex_byte(hex.substr(6, 2), &ab)) {
                return false;
            }
            *out_rgba = (static_cast<uint32_t>(rb) << 24) |
                        (static_cast<uint32_t>(gb) << 16) |
                        (static_cast<uint32_t>(bb) << 8) |
                        static_cast<uint32_t>(ab);
            return true;
        }
        return false;
    }

    struct NamedColor {
        std::string_view name;
        uint32_t rgba;
    };
    static constexpr NamedColor kNamedColors[] = {
        {"black",       0x000000FFu},
        {"blue",        0x0000FFFFu},
        {"clear",       0x00000000u},
        {"cyan",        0x00FFFFFFu},
        {"gray",        0x808080FFu},
        {"green",       0x008000FFu},
        {"grey",        0x808080FFu},
        {"lightblue",   0xADD8E6FFu},
        {"lime",        0x00FF00FFu},
        {"magenta",     0xFF00FFFFu},
        {"orange",      0xFFA500FFu},
        {"purple",      0x800080FFu},
        {"red",         0xFF0000FFu},
        {"transparent", 0x00000000u},
        {"white",       0xFFFFFFFFu},
        {"yellow",      0xFFFF00FFu},
    };
    for (const auto& entry : kNamedColors) {
        if (iequals(v, entry.name)) {
            *out_rgba = entry.rgba;
            return true;
        }
    }
    return false;
}

size_t decode_tmp_layout_tags_into(std::string_view input,
                                   char* out_buf,
                                   size_t out_cap,
                                   size_t max_codepoints,
                                   bool* out_truncated) noexcept {
    if (out_truncated) *out_truncated = false;
    if (!out_buf || out_cap == 0) {
        if (out_truncated && !input.empty()) *out_truncated = true;
        return 0;
    }
    const size_t max_bytes = out_cap - 1u;
    size_t read = 0;
    size_t written = 0;
    size_t cps = 0;
    bool literal = false;
    bool trunc = false;

    auto emit_bytes = [&](const char* data, size_t n) noexcept -> bool {
        if ((max_codepoints > 0 && cps >= max_codepoints) || (written + n > max_bytes)) {
            trunc = true;
            return false;
        }
        std::memcpy(out_buf + written, data, n);
        written += n;
        ++cps;
        return true;
    };

    while (read < input.size()) {
        if (input[read] == '<') {
            const std::string_view rem = input.substr(read);
            if (literal && istarts_with(rem, "</noparse>")) {
                literal = false;
                read += sizeof("</noparse>") - 1u;
                continue;
            }
            if (!literal) {
                if (istarts_with(rem, "<noparse>")) {
                    literal = true;
                    read += sizeof("<noparse>") - 1u;
                    continue;
                }
                if (istarts_with(rem, "<br>") || istarts_with(rem, "<br/>")) {
                    const size_t skip = istarts_with(rem, "<br/>") ? 5u : 4u;
                    const char nl = '\n';
                    if (!emit_bytes(&nl, 1u)) break;
                    read += skip;
                    continue;
                }
                if (istarts_with(rem, "<nbsp>")) {
                    static constexpr char kNbsp[2] = {'\xC2', '\xA0'};
                    if (!emit_bytes(kNbsp, 2u)) break;
                    read += sizeof("<nbsp>") - 1u;
                    continue;
                }
                if (istarts_with(rem, "<zwsp>")) {
                    static constexpr char kZwsp[3] = {'\xE2', '\x80', '\x8B'};
                    if (!emit_bytes(kZwsp, 3u)) break;
                    read += sizeof("<zwsp>") - 1u;
                    continue;
                }
            }
        }
        if (input[read] == '\r' && read + 1 < input.size() && input[read + 1] == '\n') {
            const char nl = '\n';
            if (!emit_bytes(&nl, 1u)) break;
            read += 2;
            continue;
        }
        const size_t step = utf8_codepoint_byte_len(input, read);
        if (step == 0) break;
        if (!emit_bytes(input.data() + read, step)) break;
        read += step;
    }

    out_buf[written] = '\0';
    if (out_truncated) *out_truncated = trunc;
    return written;
}

bool parse_tmp_rich_text(std::string_view input,
                         const ScRichTextParseOptions& opts,
                         ScRichTextDocument& out) {
    out.clear();

    const float base_size = std::clamp(
        std::isfinite(opts.base_font_size) && opts.base_font_size > 0.0f ? opts.base_font_size : 40.0f,
        kMinFontSize, kMaxFontSize);

    std::array<uint32_t, kMaxTagStackDepth> color_stack{};
    size_t color_depth = 1;
    color_stack[0] = opts.base_rgba;

    std::array<uint8_t, kMaxTagStackDepth> alpha_stack{};
    size_t alpha_depth = 1;
    alpha_stack[0] = static_cast<uint8_t>(opts.base_rgba & 0xFFu);
    bool alpha_override_active = false;

    std::array<float, kMaxTagStackDepth> size_stack{};
    size_t size_depth = 1;
    size_stack[0] = base_size;

    uint32_t bold_depth = 0;
    uint32_t italic_depth = 0;
    uint32_t underline_depth = 0;
    uint32_t strike_depth = 0;
    bool noparse = false;

    auto current_style = [&]() noexcept -> ScRichTextStyle {
        ScRichTextStyle st{};
        st.rgba = color_stack[color_depth - 1];
        if (alpha_override_active) {
            st.rgba = (st.rgba & 0xFFFFFF00u) | static_cast<uint32_t>(alpha_stack[alpha_depth - 1]);
        }
        st.font_size = size_stack[size_depth - 1];
        st.bold = bold_depth > 0;
        st.italic = italic_depth > 0;
        st.underline = underline_depth > 0;
        st.strikethrough = strike_depth > 0;
        return st;
    };

    auto append_cp = [&](const char* data, size_t n, bool is_newline) -> bool {
        if (opts.max_codepoints > 0 && out.codepoint_count >= opts.max_codepoints) {
            out.truncated = true;
            return false;
        }
        if (opts.max_bytes > 0 && out.plain_utf8.size() + n > opts.max_bytes) {
            out.truncated = true;
            return false;
        }
        const ScRichTextStyle st = current_style();
        const uint32_t off = static_cast<uint32_t>(out.plain_utf8.size());
        out.plain_utf8.append(data, n);
        ++out.codepoint_count;
        if (is_newline) ++out.line_count;

        if (!out.spans.empty() && out.spans.back().style == st &&
            out.spans.back().byte_offset + out.spans.back().byte_len == off) {
            out.spans.back().byte_len += static_cast<uint32_t>(n);
        } else {
            out.spans.push_back(ScRichTextSpan{off, static_cast<uint32_t>(n), st});
        }
        return true;
    };

    size_t i = 0;
    while (i < input.size()) {
        if (opts.parse_tmp_tags && input[i] == '<') {
            const size_t close = input.find('>', i + 1);
            if (close != std::string_view::npos) {
                const std::string_view tag_inner = trim_ascii(input.substr(i + 1, close - i - 1));
                if (noparse) {
                    if (iequals(tag_inner, "/noparse")) {
                        noparse = false;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                } else {
                    if (iequals(tag_inner, "noparse")) {
                        noparse = true;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "br") || iequals(tag_inner, "br/")) {
                        out.has_markup = true;
                        const char nl = '\n';
                        if (!append_cp(&nl, 1u, true)) break;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "nbsp")) {
                        out.has_markup = true;
                        static constexpr char kNbsp[2] = {'\xC2', '\xA0'};
                        if (!append_cp(kNbsp, 2u, false)) break;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "zwsp")) {
                        out.has_markup = true;
                        static constexpr char kZwsp[3] = {'\xE2', '\x80', '\x8B'};
                        if (!append_cp(kZwsp, 3u, false)) break;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "b")) {
                        ++bold_depth;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "/b")) {
                        if (bold_depth > 0) --bold_depth;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "i")) {
                        ++italic_depth;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "/i")) {
                        if (italic_depth > 0) --italic_depth;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "u")) {
                        ++underline_depth;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "/u")) {
                        if (underline_depth > 0) --underline_depth;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "s")) {
                        ++strike_depth;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "/s")) {
                        if (strike_depth > 0) --strike_depth;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "/color")) {
                        if (color_depth > 1) --color_depth;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "/alpha")) {
                        if (alpha_depth > 1) --alpha_depth;
                        alpha_override_active = (alpha_depth > 1);
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }
                    if (iequals(tag_inner, "/size")) {
                        if (size_depth > 1) --size_depth;
                        out.has_markup = true;
                        i = close + 1;
                        continue;
                    }

                    // Shorthand `<#RRGGBB>` or `<color=...>`
                    if (!tag_inner.empty() && tag_inner.front() == '#') {
                        uint32_t parsed = 0;
                        if (parse_tmp_color(tag_inner, color_stack[color_depth - 1], &parsed)) {
                            if (color_depth < kMaxTagStackDepth) color_stack[color_depth++] = parsed;
                            else color_stack[color_depth - 1] = parsed;
                            out.has_markup = true;
                            i = close + 1;
                            continue;
                        }
                    }

                    const size_t eq = tag_inner.find('=');
                    if (eq != std::string_view::npos) {
                        const std::string_view name = trim_ascii(tag_inner.substr(0, eq));
                        const std::string_view val = tag_inner.substr(eq + 1);
                        if (iequals(name, "color")) {
                            uint32_t parsed = 0;
                            if (parse_tmp_color(val, color_stack[color_depth - 1], &parsed)) {
                                if (color_depth < kMaxTagStackDepth) color_stack[color_depth++] = parsed;
                                else color_stack[color_depth - 1] = parsed;
                                out.has_markup = true;
                                i = close + 1;
                                continue;
                            }
                        } else if (iequals(name, "alpha")) {
                            std::string_view av = unquote(val);
                            if (!av.empty() && av.front() == '#') av.remove_prefix(1);
                            uint8_t ab = 0;
                            if (parse_hex_byte(av, &ab)) {
                                if (alpha_depth < kMaxTagStackDepth) alpha_stack[alpha_depth++] = ab;
                                else alpha_stack[alpha_depth - 1] = ab;
                                alpha_override_active = true;
                                out.has_markup = true;
                                i = close + 1;
                                continue;
                            }
                        } else if (iequals(name, "size")) {
                            float next_sz = base_size;
                            if (parse_size_spec(val, base_size, size_stack[size_depth - 1], &next_sz)) {
                                if (size_depth < kMaxTagStackDepth) size_stack[size_depth++] = next_sz;
                                else size_stack[size_depth - 1] = next_sz;
                                out.has_markup = true;
                                i = close + 1;
                                continue;
                            }
                        }
                    }
                }
            }
        }

        if (input[i] == '\r' && i + 1 < input.size() && input[i + 1] == '\n') {
            const char nl = '\n';
            if (!append_cp(&nl, 1u, true)) break;
            i += 2;
            continue;
        }
        const size_t step = utf8_codepoint_byte_len(input, i);
        if (step == 0) break;
        const bool is_nl = (step == 1 && input[i] == '\n');
        if (!append_cp(input.data() + i, step, is_nl)) break;
        i += step;
    }

    return true;
}

} // namespace ark_scenecontrol_ext
