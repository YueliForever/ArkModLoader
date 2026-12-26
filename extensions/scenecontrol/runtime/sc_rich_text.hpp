#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ark_scenecontrol_ext {

struct ScRichTextStyle {
    uint32_t rgba = 0xFFFFFFFFu; // 0xRRGGBBAA
    float font_size = 40.0f;
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;

    [[nodiscard]] bool operator==(const ScRichTextStyle& o) const noexcept {
        return rgba == o.rgba &&
               font_size == o.font_size &&
               bold == o.bold &&
               italic == o.italic &&
               underline == o.underline &&
               strikethrough == o.strikethrough;
    }
};

struct ScRichTextSpan {
    uint32_t byte_offset = 0;
    uint32_t byte_len = 0;
    ScRichTextStyle style{};
};

struct ScRichTextParseOptions {
    uint32_t base_rgba = 0xFFFFFFFFu;
    float base_font_size = 40.0f;
    size_t max_codepoints = 0; // 0 = unlimited
    size_t max_bytes = 0;      // 0 = unlimited
    bool parse_tmp_tags = true;
};

struct ScRichTextDocument {
    std::string plain_utf8;
    std::vector<ScRichTextSpan> spans;
    size_t codepoint_count = 0;
    size_t line_count = 1;
    bool truncated = false;
    bool has_markup = false;

    void clear() noexcept {
        plain_utf8.clear();
        spans.clear();
        codepoint_count = 0;
        line_count = 1;
        truncated = false;
        has_markup = false;
    }
};

/**
 * Returns byte length (1..4) of the UTF-8 codepoint starting at `offset`,
 * safely clamping truncated/invalid byte sequences to 1 byte without OOB reads.
 */
[[nodiscard]] size_t utf8_codepoint_byte_len(std::string_view utf8, size_t offset) noexcept;

/**
 * Validates that `utf8` contains only well-formed UTF-8 sequences.
 */
[[nodiscard]] bool is_valid_utf8(std::string_view utf8) noexcept;

/**
 * Truncates `utf8` strictly on a valid UTF-8 codepoint boundary so the result
 * never exceeds `max_bytes` (if non-zero) or `max_codepoints` (if non-zero).
 * Zero heap allocations.
 */
[[nodiscard]] std::string_view truncate_utf8_safe(std::string_view utf8,
                                                  size_t max_bytes,
                                                  size_t max_codepoints,
                                                  bool* out_truncated = nullptr,
                                                  size_t* out_codepoints = nullptr) noexcept;

/**
 * Parses a TMP color specification (`#RGB`, `#RGBA`, `#RRGGBB`, `#RRGGBBAA`,
 * or standard named color such as `red`, `white`, `cyan`, `orange`, etc.).
 */
[[nodiscard]] bool parse_tmp_color(std::string_view value,
                                   uint32_t base_rgba,
                                   uint32_t* out_rgba) noexcept;

/**
 * Zero-allocation layout-only TMP decoder (`<br>`, `<nbsp>`, `<zwsp>`,
 * `<noparse>...</noparse>`, `\r\n` -> `\n`) with UTF-8 boundary-safe truncation
 * into a caller-owned buffer. Always NUL-terminates when `out_cap > 0`.
 */
[[nodiscard]] size_t decode_tmp_layout_tags_into(std::string_view input,
                                                 char* out_buf,
                                                 size_t out_cap,
                                                 size_t max_codepoints = 0,
                                                 bool* out_truncated = nullptr) noexcept;

/**
 * Parses the ArcCreate / TextMeshPro rich-text subset:
 *   - Nested `<color=...>...</color>` & `<alpha=#AA>...</alpha>`
 *   - Nested `<b>...</b>`, `<i>...</i>`, `<u>...</u>`, `<s>...</s>`
 *   - Nested `<size=N|Npx|N%|Nem|+N|-N>...</size>`
 *   - Literal passthrough `<noparse>...</noparse>`
 *   - Layout escapes `<br>`, `<nbsp>`, `<zwsp>`, `\n`, `\r\n`
 *   - Graceful recovery for unclosed/mismatched/unknown tags
 *   - Strict UTF-8 codepoint-boundary truncation (`max_codepoints` / `max_bytes`)
 */
bool parse_tmp_rich_text(std::string_view input,
                         const ScRichTextParseOptions& opts,
                         ScRichTextDocument& out);

} // namespace ark_scenecontrol_ext
