#include "sc_text_layout.hpp"

#include <algorithm>
#include <cmath>

namespace ark_scenecontrol_ext {
namespace {

struct Piece {
    ScRichTextStyle style;
    uint64_t label;
    float x, width, height;
    uint64_t weight_label;
};

struct Line {
    size_t first;
    float width = 0, ascent = 0, descent = 0;
};

constexpr size_t kMaxRuns = 256;
constexpr std::string_view kBreak = "\xE2\x80\x8B";

float fallback_advance(std::string_view s, float em) {
    float units = 0;
    for (size_t i = 0; i < s.size();) {
        const auto bytes = utf8_codepoint_byte_len(s, i);
        units += bytes >= 3 ? 1.0f : s[i] == ' ' ? 0.26f : 0.56f;
        i += bytes;
    }
    return units * em;
}

} // namespace

void ScTextLayout::release(const ArkModContext* ctx, const ArkGraphicsPostAPI& gfx) noexcept {
    for (auto* pool : {&rules, &labels}) {
        for (auto h : *pool) if (gfx.destroy_node) (void)gfx.destroy_node(ctx, h);
        pool->clear();
    }
}

bool ScTextLayout::draw(const ArkModContext* ctx, const ArkGraphicsPostAPI& gfx, const ArkUiTreeAPI& ui,
                        uint64_t root, const ArkRichTextDesc& desc, float scale, float z,
                        uint32_t mask, const char* bold_face) {
    if (!ui.set_handle_position || !ui.set_handle_visible || !gfx.create_textured_sprite ||
        !gfx.rasterize_rich_text_to_sprite || !gfx.set_node_order) return false;
    const std::string_view input(desc.text_utf8 ? desc.text_utf8 : "", desc.text_len);
    ScRichTextParseOptions options{};
    options.base_font_size = desc.font_size / scale;
    options.base_rgba = desc.base_rgba;
    options.max_codepoints = desc.max_chars;
    if (!parse_tmp_rich_text(input, options, document)) return false;
    const std::string_view plain = document.plain_utf8;
    ArkRichTextDesc d = desc;
    d.flags = 0;
    auto hide_from = [&](const auto& pool, size_t start) {
        for (size_t i = start; i < pool.size(); ++i) ui.set_handle_visible(pool[i], false);
    };
    auto single = [&]() {
        hide_from(labels, 0);
        hide_from(rules, 0);
        d = desc;
        d.flags = 0;
        d.text_utf8 = document.plain_utf8.c_str();
        d.text_len = plain.size();
        return gfx.rasterize_rich_text_to_sprite(ctx, root, &d, nullptr, nullptr) == ARK_GRAPHICS_POST_OK;
    };
    // Preserve native shaping and kerning for ordinary one-line labels.
    if (plain.empty() || (!document.has_markup && document.line_count == 1 &&
        document.codepoint_count * desc.font_size <= desc.max_width)) return single();

    d.text_utf8 = "";
    d.text_len = 0;
    if (gfx.rasterize_rich_text_to_sprite(ctx, root, &d, nullptr, nullptr) != ARK_GRAPHICS_POST_OK)
        return false;

    size_t used_labels = 0, used_rules = 0;
    auto acquire = [&](bool rule) -> uint64_t {
        auto& pool = rule ? rules : labels;
        auto& used = rule ? used_rules : used_labels;
        if (used >= kMaxRuns) return 0;
        if (used == pool.size()) {
            ArkSpriteCreateDesc sd{};
            sd.struct_size = sizeof(sd);
            sd.flags = rule ? ARK_SPRITE_CREATE_SOLID_COLOR :
                              ARK_SPRITE_CREATE_CONTAINER | ARK_SPRITE_CREATE_CASCADE_OPACITY;
            sd.solid_rgba = 0xffffffffu;
            sd.global_z = z;
            sd.camera_mask = mask;
            uint64_t h = 0;
            if (gfx.create_textured_sprite(ctx, root, "img/white.png", &sd, &h) != ARK_GRAPHICS_POST_OK || !h)
                return 0;
            pool.push_back(h);
        }
        const auto h = pool[used++];
        if (gfx.set_node_order(ctx, h, rule ? 1 : 0, z, mask) != ARK_GRAPHICS_POST_OK ||
            !ui.set_handle_visible(h, true)) return 0;
        return h;
    };

    const bool saira = desc.font_vfs_path && std::string_view(desc.font_vfs_path).find("Saira-") != std::string_view::npos;
    // Ratios from the Saira and Noto Sans TMP face metrics in Gameplay.
    const float ascent = saira ? 1.135f : 1.069f, descent = saira ? 0.439f : 0.293f;
    std::vector<Piece> pieces;
    std::vector<Line> lines(1, Line{0});
    auto newline = [&]() {
        if (lines.back().ascent == 0) {
            lines.back().ascent = ascent * desc.font_size;
            lines.back().descent = descent * desc.font_size;
        }
        lines.push_back(Line{pieces.size()});
    };
    d.flags = ARK_RICH_TEXT_FLAG_INTRINSIC_SIZE;
    d.h_align = ARK_RICH_TEXT_ALIGN_LEFT;
    d.v_align = ARK_RICH_TEXT_VALIGN_MIDDLE;
    auto paint = [&](uint64_t h, std::string_view s, const ScRichTextStyle& style, float& w, float& height) {
        d.text_utf8 = s.data();
        d.text_len = s.size();
        d.base_rgba = style.rgba;
        d.font_size = style.font_size;
        d.font_vfs_path = style.bold && bold_face && *bold_face ? bold_face : desc.font_vfs_path;
        d.max_width = std::max(1.0f, fallback_advance(s, d.font_size));
        d.max_height = (ascent + descent) * d.font_size;
        uint32_t pw = 0, ph = 0;
        if (!h || gfx.rasterize_rich_text_to_sprite(ctx, h, &d, &pw, &ph) != ARK_GRAPHICS_POST_OK)
            return false;
        w = pw ? float(pw) : d.max_width;
        height = ph ? float(ph) : d.max_height;
        if (ui.set_handle_skew) ui.set_handle_skew(h, style.italic ? 12.0f : 0.0f, 0.0f);
        return true;
    };
    const bool wrap = (desc.flags & ARK_RICH_TEXT_FLAG_WORD_WRAP) && desc.max_width > 1;
    for (const auto& span : document.spans) {
        auto s = plain.substr(span.byte_offset, span.byte_len);
        auto style = span.style;
        style.font_size = std::clamp(style.font_size * scale, 4.0f, 256.0f);
        // TMP limits rich-text vertex alpha by the component's own opacity.
        style.rgba = (style.rgba & 0xffffff00u) | std::min(style.rgba & 255u, desc.base_rgba & 255u);
        while (!s.empty()) {
            if (s.front() == '\n') { newline(); s.remove_prefix(1); continue; }
            if (s.starts_with(kBreak)) { s.remove_prefix(kBreak.size()); continue; }
            const auto end = std::min({s.find('\n'), s.find(kBreak), s.size()});
            auto part = s.substr(0, end);
            const uint64_t h = acquire(false);
            float w = 0, height = 0;
            if (!paint(h, part, style, w, height)) return single();
            if (wrap && lines.back().width + w > desc.max_width) {
                if (lines.back().width > 0 && part.find(' ') == std::string_view::npos) newline();
                if (lines.back().width + w > desc.max_width) {
                    const float available = desc.max_width - lines.back().width;
                    size_t lo = 0, hi = part.size();
                    while (lo + 1 < hi) {
                        size_t mid = (lo + hi) / 2;
                        while (mid > lo && (uint8_t(part[mid]) & 0xc0u) == 0x80u) --mid;
                        if (mid == lo) break;
                        if (!paint(h, part.substr(0, mid), style, w, height)) return single();
                        if (w <= available) lo = mid;
                        else hi = mid;
                    }
                    const auto space = part.rfind(' ', lo);
                    if (space == std::string_view::npos && lines.back().width > 0) {
                        newline();
                        --used_labels;
                        continue;
                    }
                    const auto fit = space != std::string_view::npos && space ? space : lo;
                    part = part.substr(0, fit ? fit : utf8_codepoint_byte_len(part, 0));
                    if (!paint(h, part, style, w, height)) return single();
                }
            }
            uint64_t overprint = 0;
            if (style.bold && (!bold_face || !*bold_face)) {
                overprint = acquire(false);
                if (!paint(overprint, part, style, w, height)) return single();
            }
            auto& line = lines.back();
            pieces.push_back({style, h, line.width, w, height, overprint});
            line.width += w;
            line.ascent = std::max(line.ascent, ascent * style.font_size);
            line.descent = std::max(line.descent, descent * style.font_size);
            s.remove_prefix(part.size());
            if (part.size() < end) {
                while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
                newline();
            }
        }
    }

    if (lines.back().ascent == 0) {
        lines.back().ascent = ascent * desc.font_size;
        lines.back().descent = descent * desc.font_size;
    }
    const float spacing = desc.line_spacing * desc.font_size / 100.0f;
    float block = spacing * float(lines.size()-1);
    for (const auto& line : lines) block += line.ascent + line.descent;
    float top = desc.v_align == ARK_RICH_TEXT_VALIGN_TOP ? desc.max_height :
                desc.v_align == ARK_RICH_TEXT_VALIGN_BOTTOM ? block : (desc.max_height + block) * 0.5f;
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto& line = lines[i];
        const float left = (desc.max_width - line.width) *
            (desc.h_align == ARK_RICH_TEXT_ALIGN_CENTER ? 0.5f : desc.h_align == ARK_RICH_TEXT_ALIGN_RIGHT ? 1.0f : 0.0f);
        const float baseline = top - line.ascent;
        const size_t end = i+1 < lines.size() ? lines[i+1].first : pieces.size();
        for (size_t j = line.first; j < end; ++j) {
            const auto& p = pieces[j];
            const float em = p.style.font_size;
            const float x = left + p.x;
            const float y = baseline + 0.5f * ((ascent - descent) * em - p.height);
            const float shift = p.style.italic ? 0.5f * p.height * std::tan(12.0f * 0.017453293f) : 0.0f;
            ui.set_handle_position(p.label, x - shift, y);
            if (p.weight_label) ui.set_handle_position(p.weight_label, x - shift + 0.028f * em, y);
            auto rule = [&](float offset) {
                const auto r = acquire(true);
                const auto c = p.style.rgba;
                return r && gfx.set_handle_color && ui.set_handle_opacity && ui.size_handle_sprite &&
                    gfx.set_handle_color(ctx, r, uint8_t(c >> 24), uint8_t(c >> 16), uint8_t(c >> 8)) == ARK_GRAPHICS_POST_OK &&
                    ui.set_handle_opacity(r, uint8_t(c)) && ui.set_handle_position(r, x, baseline + offset * em) &&
                    ui.size_handle_sprite(r, p.width, std::max(1.0f, em * 0.035f));
            };
            if (p.style.underline && !rule(saira ? -0.177f : -0.125f)) return single();
            if (p.style.strikethrough && !rule(0.206f)) return single();
        }
        top -= line.ascent + line.descent + spacing;
    }
    hide_from(labels, used_labels);
    hide_from(rules, used_rules);
    return true;
}
} // namespace ark_scenecontrol_ext
