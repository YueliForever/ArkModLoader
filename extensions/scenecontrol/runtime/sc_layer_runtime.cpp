#include "sc_layer_runtime.hpp"
#include "../core/sc_builtin_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "sc_notegroup_adapter.hpp"

namespace ark_scenecontrol_ext {

namespace {

constexpr size_t kTextScratchCapacity = 4096u;
constexpr uint32_t kCameraMaskDefault = 0x0001u;
// The native gameplay camera uses bit 2, the background camera uses bit 3.
constexpr uint32_t kCameraMaskWorld = 0x0004u;
constexpr uint32_t kCameraMaskBackground = 0x0008u;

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

inline std::string_view trim_ws(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) sv.remove_suffix(1);
    return sv;
}

inline float parse_float_or(std::string_view sv, float fallback) noexcept {
    sv = trim_ws(sv);
    if (sv.empty() || sv.size() >= 64) return fallback;
    char buf[64];
    std::memcpy(buf, sv.data(), sv.size());
    buf[sv.size()] = '\0';
    char* end = nullptr;
    const float v = std::strtof(buf, &end);
    return (end && end == buf + sv.size() && std::isfinite(v)) ? v : fallback;
}

inline void split_csv(std::string_view sv, std::vector<std::string_view>& out) {
    out.clear();
    size_t start = 0;
    while (start <= sv.size()) {
        const size_t comma = sv.find(',', start);
        if (comma == std::string_view::npos) {
            out.push_back(sv.substr(start));
            break;
        }
        out.push_back(sv.substr(start, comma - start));
        start = comma + 1;
    }
}

inline uint32_t parse_wrap_mode(std::string_view sv) noexcept {
    sv = trim_ws(sv);
    if (iequals(sv, "clamp")) return ARK_TEX_WRAP_CLAMP;
    return ARK_TEX_WRAP_REPEAT;
}

inline void parse_alignment(std::string_view sv, uint32_t& h_align, uint32_t& v_align) noexcept {
    sv = trim_ws(sv);
    h_align = ARK_RICH_TEXT_ALIGN_CENTER;
    v_align = ARK_RICH_TEXT_VALIGN_MIDDLE;
    if (iequals(sv, "upperleft") || iequals(sv, "topleft")) {
        h_align = ARK_RICH_TEXT_ALIGN_LEFT;
        v_align = ARK_RICH_TEXT_VALIGN_TOP;
    } else if (iequals(sv, "uppercenter") || iequals(sv, "top")) {
        h_align = ARK_RICH_TEXT_ALIGN_CENTER;
        v_align = ARK_RICH_TEXT_VALIGN_TOP;
    } else if (iequals(sv, "upperright") || iequals(sv, "topright")) {
        h_align = ARK_RICH_TEXT_ALIGN_RIGHT;
        v_align = ARK_RICH_TEXT_VALIGN_TOP;
    } else if (iequals(sv, "middleleft") || iequals(sv, "left")) {
        h_align = ARK_RICH_TEXT_ALIGN_LEFT;
        v_align = ARK_RICH_TEXT_VALIGN_MIDDLE;
    } else if (iequals(sv, "middleright") || iequals(sv, "middlerigh") || iequals(sv, "right")) {
        h_align = ARK_RICH_TEXT_ALIGN_RIGHT;
        v_align = ARK_RICH_TEXT_VALIGN_MIDDLE;
    } else if (iequals(sv, "lowerleft") || iequals(sv, "bottomleft")) {
        h_align = ARK_RICH_TEXT_ALIGN_LEFT;
        v_align = ARK_RICH_TEXT_VALIGN_BOTTOM;
    } else if (iequals(sv, "lowercenter") || iequals(sv, "bottom")) {
        h_align = ARK_RICH_TEXT_ALIGN_CENTER;
        v_align = ARK_RICH_TEXT_VALIGN_BOTTOM;
    } else if (iequals(sv, "lowerright") || iequals(sv, "bottomright")) {
        h_align = ARK_RICH_TEXT_ALIGN_RIGHT;
        v_align = ARK_RICH_TEXT_VALIGN_BOTTOM;
    }
}

inline uint32_t pack_rgba(float r, float g, float b, float a) noexcept {
    const auto to_u8 = [](float v) noexcept -> uint8_t {
        const float c = std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f);
        return static_cast<uint8_t>(std::lround(c * 255.0f));
    };
    return (static_cast<uint32_t>(to_u8(r)) << 24) |
           (static_cast<uint32_t>(to_u8(g)) << 16) |
           (static_cast<uint32_t>(to_u8(b)) << 8) |
           static_cast<uint32_t>(to_u8(a));
}

// Resolve uniform or preroll-only (t < 0) keyframe value for fixed layer/sort channels.
bool resolve_preroll_string_channel(const ark_scenecontrol::ScGraph& graph,
                                    uint32_t ref_id,
                                    std::string_view& out_val) noexcept {
    if (ref_id == ark_scenecontrol::kInvalidNode) return false;
    const std::string_view t = graph.node_type(ref_id);
    if (t != "channel.string.key") return false;
    const size_t n = graph.property_count(ref_id);
    if (n == 0) return false;

    std::string_view first_val{};
    std::string_view latest_val{};
    double latest_t = -1e30;
    bool uniform = true;
    bool all_preroll = true;

    for (size_t i = 0; i < n; ++i) {
        const std::string_view kv = graph.property_string(ref_id, i);
        const size_t comma = kv.find(',');
        if (comma == std::string_view::npos) return false;
        const float kt = parse_float_or(kv.substr(0, comma), 0.0f);
        const std::string_view v = kv.substr(comma + 1);
        if (i == 0) first_val = v;
        else if (v != first_val) uniform = false;
        if (kt >= 0.0f) all_preroll = false;
        if (static_cast<double>(kt) >= latest_t) {
            latest_t = static_cast<double>(kt);
            latest_val = v;
        }
    }
    if (!uniform && !all_preroll) return false;
    out_val = uniform ? first_val : latest_val;
    return true;
}

bool resolve_preroll_sort_channel(const ark_scenecontrol::ScGraph& graph,
                                  uint32_t ref_id,
                                  int32_t& out_sort) noexcept {
    if (ref_id == ark_scenecontrol::kInvalidNode) return false;
    const std::string_view t = graph.node_type(ref_id);
    if (t == "channel.const") {
        double v = 0.0;
        if (!graph.number_value(ref_id, &v) || !std::isfinite(v)) return false;
        out_sort = static_cast<int32_t>(std::clamp(v, -32768.0, 32767.0));
        return true;
    }
    if (t != "channel.key") return false;
    const size_t n = graph.property_count(ref_id);
    if (n == 0) return false;

    float first_v = 0.0f;
    float latest_v = 0.0f;
    double latest_t = -1e30;
    bool uniform = true;
    bool all_preroll = true;
    for (size_t i = 0; i < n; ++i) {
        const std::string_view kv = graph.property_string(ref_id, i);
        const size_t c1 = kv.find(',');
        if (c1 == std::string_view::npos) return false;
        const size_t c2 = kv.find(',', c1 + 1);
        const float kt = parse_float_or(kv.substr(0, c1), 0.0f);
        const std::string_view v_str = (c2 == std::string_view::npos)
                                           ? kv.substr(c1 + 1)
                                           : kv.substr(c1 + 1, c2 - c1 - 1);
        const float val = parse_float_or(v_str, 0.0f);
        if (i == 0) first_v = val;
        else if (val != first_v) uniform = false;
        if (kt >= 0.0f) all_preroll = false;
        if (static_cast<double>(kt) >= latest_t) {
            latest_t = static_cast<double>(kt);
            latest_v = val;
        }
    }
    if (!uniform && !all_preroll) return false;
    const float chosen = uniform ? first_v : latest_v;
    out_sort = static_cast<int32_t>(std::clamp(chosen, -32768.0f, 32767.0f));
    return true;
}

inline uint64_t combine_revs(const ark_scenecontrol::ScGraph& g, const uint32_t* refs, size_t count) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < count; ++i) {
        const uint64_t r = (refs[i] != ark_scenecontrol::kInvalidNode) ? g.node_revision(refs[i]) : 0ULL;
        h ^= r;
        h *= 1099511628211ULL;
    }
    return h;
}

inline bool is_track_target_id(ArkNativeVisualTargetId id) noexcept {
    switch (id) {
        case ARK_VISUAL_TARGET_TRACK:
        case ARK_VISUAL_TARGET_DIVLINE_01:
        case ARK_VISUAL_TARGET_DIVLINE_12:
        case ARK_VISUAL_TARGET_DIVLINE_23:
        case ARK_VISUAL_TARGET_DIVLINE_34:
        case ARK_VISUAL_TARGET_DIVLINE_45:
        case ARK_VISUAL_TARGET_CRITLINE_0:
        case ARK_VISUAL_TARGET_CRITLINE_1:
        case ARK_VISUAL_TARGET_CRITLINE_2:
        case ARK_VISUAL_TARGET_CRITLINE_3:
        case ARK_VISUAL_TARGET_CRITLINE_4:
        case ARK_VISUAL_TARGET_CRITLINE_5:
        case ARK_VISUAL_TARGET_EXTRA_L:
        case ARK_VISUAL_TARGET_EXTRA_R:
        case ARK_VISUAL_TARGET_EDGE_EXTRA_L:
        case ARK_VISUAL_TARGET_EDGE_EXTRA_R:
        case ARK_VISUAL_TARGET_SINGLE_LINE_L:
        case ARK_VISUAL_TARGET_SINGLE_LINE_R:
        case ARK_VISUAL_TARGET_SKY_INPUT_LINE:
        case ARK_VISUAL_TARGET_SKY_INPUT_LABEL:
        case ARK_VISUAL_TARGET_BEATLINES:
            return true;
        default:
            return false;
    }
}

} // namespace

ScRenderLayer parse_sc_render_layer(std::string_view name, bool* out_known) noexcept {
    if (out_known) *out_known = true;
    name = trim_ws(name);
    if (name.empty() || iequals(name, "overlay") || iequals(name, "default")) return ScRenderLayer::Overlay;
    if (iequals(name, "background")) return ScRenderLayer::Background;
    if (iequals(name, "notes")) return ScRenderLayer::Notes;
    if (out_known) *out_known = false;
    return ScRenderLayer::Overlay;
}

ScSortLayer parse_sc_sort_layer(std::string_view name, bool* out_known) noexcept {
    if (out_known) *out_known = true;
    name = trim_ws(name);
    if (name.empty() || iequals(name, "default") || iequals(name, "overlay")) return ScSortLayer::Default;
    if (iequals(name, "background")) return ScSortLayer::Background;
    if (iequals(name, "track") || iequals(name, "notes")) return ScSortLayer::Track;
    if (iequals(name, "foreground")) return ScSortLayer::Foreground;
    if (iequals(name, "ui") || iequals(name, "hud")) return ScSortLayer::UI;
    if (iequals(name, "effect")) return ScSortLayer::Effect;
    if (iequals(name, "topmost")) return ScSortLayer::Topmost;
    if (out_known) *out_known = false;
    return ScSortLayer::Default;
}

ArkNativeVisualTargetId native_target_id_from_controller_name(std::string_view name) noexcept {
    if (!name.empty() && name.front() == '$') name.remove_prefix(1);
    struct Entry {
        std::string_view key;
        ArkNativeVisualTargetId id;
    };
    static constexpr Entry kTable[] = {
        {"bg",               ARK_VISUAL_TARGET_BACKGROUND},
        {"background",       ARK_VISUAL_TARGET_BACKGROUND},
        {"videobg",          ARK_VISUAL_TARGET_VIDEO_BG},
        {"darken",           ARK_VISUAL_TARGET_DARKEN},
        {"hud",              ARK_VISUAL_TARGET_HUD},
        {"pause",            ARK_VISUAL_TARGET_PAUSE_BUTTON},
        {"info",             ARK_VISUAL_TARGET_INFO_PANEL},
        {"combo",            ARK_VISUAL_TARGET_COMBO_LABEL},
        {"score",            ARK_VISUAL_TARGET_SCORE_LABEL},
        {"scoreTitle",       ARK_VISUAL_TARGET_SCORE_TITLE},
        {"predictedGrade",   ARK_VISUAL_TARGET_PREDICTED_GRADE},
        {"predictedGradeBg", ARK_VISUAL_TARGET_PREDICTED_GRADE_BG},
        {"title",            ARK_VISUAL_TARGET_SONG_TITLE},
        {"composer",         ARK_VISUAL_TARGET_SONG_COMPOSER},
        {"diff",             ARK_VISUAL_TARGET_DIFFICULTY},
        {"diffBg",           ARK_VISUAL_TARGET_DIFF_BG},
        {"jacket",           ARK_VISUAL_TARGET_JACKET},
        {"jacketBg",         ARK_VISUAL_TARGET_JACKET_BG},
        {"track",            ARK_VISUAL_TARGET_TRACK},
        {"divline01",        ARK_VISUAL_TARGET_DIVLINE_01},
        {"divline12",        ARK_VISUAL_TARGET_DIVLINE_12},
        {"divline23",        ARK_VISUAL_TARGET_DIVLINE_23},
        {"divline34",        ARK_VISUAL_TARGET_DIVLINE_34},
        {"divline45",        ARK_VISUAL_TARGET_DIVLINE_45},
        {"critline0",        ARK_VISUAL_TARGET_CRITLINE_0},
        {"critline1",        ARK_VISUAL_TARGET_CRITLINE_1},
        {"critline2",        ARK_VISUAL_TARGET_CRITLINE_2},
        {"critline3",        ARK_VISUAL_TARGET_CRITLINE_3},
        {"critline4",        ARK_VISUAL_TARGET_CRITLINE_4},
        {"critline5",        ARK_VISUAL_TARGET_CRITLINE_5},
        {"extraL",           ARK_VISUAL_TARGET_EXTRA_L},
        {"extraR",           ARK_VISUAL_TARGET_EXTRA_R},
        {"edgeextraL",       ARK_VISUAL_TARGET_EDGE_EXTRA_L},
        {"edgeextraR",       ARK_VISUAL_TARGET_EDGE_EXTRA_R},
        {"singlelinel",      ARK_VISUAL_TARGET_SINGLE_LINE_L},
        {"singleliner",      ARK_VISUAL_TARGET_SINGLE_LINE_R},
        {"skyinputline",     ARK_VISUAL_TARGET_SKY_INPUT_LINE},
        {"skyinputlabel",    ARK_VISUAL_TARGET_SKY_INPUT_LABEL},
        {"beatlines",        ARK_VISUAL_TARGET_BEATLINES},
        {"worldcanvas",      ARK_VISUAL_TARGET_WORLD_CANVAS},
        {"screencanvas",     ARK_VISUAL_TARGET_SCREEN_CANVAS},
        {"cameracanvas",     ARK_VISUAL_TARGET_CAMERA_CANVAS},
    };
    for (const auto& e : kTable) {
        if (iequals(name, e.key)) return e.id;
    }
    return ARK_VISUAL_TARGET_NONE;
}

struct NativeRestPose {
    float v[9];
    bool hud = false;
    float parent_scale = 1.0f;
    bool screen_fixed = false;
};

inline bool native_rest_pose(ArkNativeVisualTargetId id, NativeRestPose& r) noexcept {
    r = NativeRestPose{{0, 0, 0, 0, 0, 0, 1, 1, 1}, false, 1.0f, false};
    auto set9 = [&](std::initializer_list<float> vals) {
        int i = 0;
        for (float x : vals) r.v[i++] = x;
    };
    auto set_hud = [&](float x, float y, float s, float pscale) {
        r.v[0] = x; r.v[1] = y; r.v[2] = 0.0f;
        r.v[3] = r.v[4] = r.v[5] = 0.0f;
        r.v[6] = s; r.v[7] = s; r.v[8] = 1.0f;
        r.hud = true;
        r.parent_scale = pscale;
    };
    switch (id) {
        case ARK_VISUAL_TARGET_BACKGROUND: r.screen_fixed = true; return true;
        case ARK_VISUAL_TARGET_VIDEO_BG: set9({0.0f, -568.32f, -1.0f, 0.0f, 0.0f, 0.0f, 160.0f, 160.0f, 100.0f}); r.screen_fixed = true; return true;
        case ARK_VISUAL_TARGET_TRACK: set9({0.0f, 0.0f, 53.5f, 270.0f, 0.0f, 0.0f, 1.7896f, 1.0f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_DIVLINE_01: set9({-4.76f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5587685f, 12.43724f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_DIVLINE_12: set9({2.38f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5587685f, 12.43724f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_DIVLINE_23: set9({0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5587685f, 12.43724f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_DIVLINE_34: set9({-2.38f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5587685f, 12.43724f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_DIVLINE_45: set9({4.76f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5587685f, 12.43724f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_CRITLINE_0: set9({5.96f, 54.0f, 0.0f, 0.0f, 180.0f, 180.0f, 239.0f, 3.7f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_CRITLINE_1: set9({3.565f, 54.0f, 0.0f, 0.0f, 180.0f, 180.0f, 239.0f, 3.7f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_CRITLINE_2: set9({1.185f, 54.0f, 0.0f, 0.0f, 180.0f, 180.0f, 239.0f, 3.7f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_CRITLINE_3: set9({-1.185f, 54.0f, 0.0f, 0.0f, 180.0f, 180.0f, 239.0f, 3.7f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_CRITLINE_4: set9({-3.565f, 54.0f, 0.0f, 0.0f, 180.0f, 180.0f, 239.0f, 3.7f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_CRITLINE_5: set9({-5.96f, 54.0f, 0.0f, 0.0f, 180.0f, 180.0f, 239.0f, 3.7f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_EXTRA_L: set9({5.96f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 239.0f, 15.35f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_EXTRA_R: set9({-5.96f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 239.0f, 15.35f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_EDGE_EXTRA_L: set9({7.33f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_EDGE_EXTRA_R: set9({-7.33f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_SKY_INPUT_LINE: set9({0.0f, 5.5f, 0.0f, 0.0f, 0.0f, 0.0f, 5000.0f, 1.0f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_SKY_INPUT_LABEL: set9({-7.1f, 5.65f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_SINGLE_LINE_L: set9({4.0f, 7.15f, 50.0f, 325.0f, 270.0f, 90.0f, 1.0f, 1.0f, 1.0f}); return true;
        case ARK_VISUAL_TARGET_SINGLE_LINE_R: set9({-4.0f, 7.15f, 50.0f, 35.0f, 270.0f, 90.0f, 1.0f, 1.0f, 1.0f}); return true;
        // HUD rest poses (position, default scale, parent scale).
        case ARK_VISUAL_TARGET_HUD: set_hud(0.0f, 0.0f, 1.0f, 1.0f); return true;
        case ARK_VISUAL_TARGET_INFO_PANEL: set_hud(0.0f, -16.0f, 0.5f, 1.0f); return true;
        case ARK_VISUAL_TARGET_PAUSE_BUTTON: set_hud(-118.0f, -23.0f, 1.0f, 1.0f); return true;
        case ARK_VISUAL_TARGET_SONG_TITLE: set_hud(185.0f, -190.0f, 1.0f, 0.5f); return true;
        case ARK_VISUAL_TARGET_SONG_COMPOSER: set_hud(185.0f, -320.0f, 1.0f, 0.5f); return true;
        case ARK_VISUAL_TARGET_DIFFICULTY: set_hud(0.0f, 0.0f, 1.0f, 0.5f); return true;
        case ARK_VISUAL_TARGET_JACKET: set_hud(17.0f, 67.0f, 1.0f, 0.5f); return true;
        case ARK_VISUAL_TARGET_SCORE_LABEL: set_hud(180.0f, 110.0f, 1.0f, 0.5f); return true;
        case ARK_VISUAL_TARGET_DIFF_BG: set_hud(0.0f, 67.0f, 1.0f, 0.5f); return true;
        case ARK_VISUAL_TARGET_JACKET_BG: set_hud(-300.0f, 124.0f, 1.0f, 0.5f); return true;
        case ARK_VISUAL_TARGET_SCORE_TITLE: set_hud(185.0f, 145.0f, 1.0f, 0.5f); return true;
        case ARK_VISUAL_TARGET_PREDICTED_GRADE_BG: set_hud(0.0f, 0.0f, 1.0f, 1.0f); return true;
        default: return false;
    }
}

uint32_t camera_mask_for_layer(ScRenderSpace space,
                               ScRenderLayer render_layer,
                               ScSortLayer /*sort_layer*/) noexcept {
    // 3D World/Camera space sprites always render on the gameplay perspective camera (USER2 = 0x04),
    // never on the 2D orthographic background camera (USER3 = 0x08).
    if (space == ScRenderSpace::World || space == ScRenderSpace::Camera) {
        return kCameraMaskWorld;
    }
    // Screen-space sprites strictly follow ArcCreate's GameObject.layer (ScRenderLayer):
    //   - Background -> USER3 (0x08), rendered strictly before Track and all Notes
    //   - Notes / Overlay -> DEFAULT (0x01), 2D ortho camera (never perspective-distorted by USER2)
    if (render_layer == ScRenderLayer::Background) {
        return kCameraMaskBackground;
    }
    return kCameraMaskDefault;
}

float global_z_for_layer(ScRenderSpace space,
                         ScRenderLayer render_layer,
                         ScSortLayer sort_layer,
                         int32_t sort_order) noexcept {
    const int sort_rank = static_cast<int>(sort_layer); // 0=Default..6=Topmost (TagManager.asset order)
    const int32_t clamped_sort = std::clamp(sort_order, -32768, 32767);
    const float s_frac = static_cast<float>(clamped_sort) * 1e-4f; // [-3.2768, +3.2767]

    if (space == ScRenderSpace::World || space == ScRenderSpace::Camera) {
        // Inside USER2 (0x04), native queues occupy roughly [-1000010, +20]:
        //   Track road/dividers < Hold (-1000003) < Tap (-1000002) < ArcTap (-11)
        //   < ArcCap (-9) < Arc (0) < LaneFlash (+20).
        // Use exact integer sort_order steps (1.0f >= 4 ULPs even at +/-2e6) so
        // adjacent sorting orders (e.g. TrackPentiment sort=0 vs $critline1 sort=1
        // or Taiko UI sort=2..1000) never collapse under IEEE-754 float rounding,
        // while staying strictly outside [-1000010, +25].
        const float s_int = static_cast<float>(clamped_sort);
        switch (render_layer) {
            case ScRenderLayer::Background:
                return -2000000.0f + static_cast<float>(sort_rank) * 70000.0f + s_int;
            case ScRenderLayer::Notes:
                // Default(0), Background(1), Track(2) render behind notes; Foreground(3)..Topmost(6) above notes.
                if (sort_rank <= static_cast<int>(ScSortLayer::Track)) {
                    return -1350000.0f + static_cast<float>(sort_rank) * 100000.0f + s_int;
                }
                return 100000.0f + static_cast<float>(sort_rank - static_cast<int>(ScSortLayer::Foreground)) * 100000.0f + s_int;
            case ScRenderLayer::Overlay:
                return 1000000.0f + static_cast<float>(sort_rank) * 100000.0f + s_int;
        }
    }

    // Screen space:
    switch (render_layer) {
        case ScRenderLayer::Background:
            // On USER3 (0x08), stock BG renders at global_z == 0.0f. Base 10.0f ensures even
            // sort_order == -32768 (10 - 3.2768 = +6.7232) draws above stock BG while staying
            // strictly behind USER2 Track and all Notes.
            return 10.0f + static_cast<float>(sort_rank) * 10.0f + s_frac;
        case ScRenderLayer::Notes:
            // On DEFAULT (0x01), strictly below Screen+Overlay (min -3.2768) and HUD (0.0f).
            return -100.0f + static_cast<float>(sort_rank) * 10.0f + s_frac;
        case ScRenderLayer::Overlay:
            // Default + sort_order == 0 stays at exact 0.0f so GrabPass stays legal when disjoint.
            return static_cast<float>(sort_rank) * 10.0f + s_frac;
    }
    return 0.0f;
}

float track_global_z_for_layer(ScSortLayer sort_layer, int32_t sort_order) noexcept {
    // Native TrackBase queues on USER2:
    //   track_sprite = -1000007.0f, divlines/critlines/extra = -1000006.0f,
    //   shadows = -1000004.0f, Hold = -1000003.0f, Tap = -1000002.0f, Arc = 0.0f.
    // At ~1e6, IEEE-754 float ULP is 0.0625f (1/16), so each integer sort step advances
    // by 0.0625f to stay representable, strictly ordered, and strictly below -1000006.0f.
    if (sort_layer >= ScSortLayer::Foreground) {
        return global_z_for_layer(ScRenderSpace::World, ScRenderLayer::Notes, sort_layer, sort_order);
    }
    if (sort_order < 0) {
        const int32_t clamped = std::max(sort_order, -1000);
        return -1000007.0f + static_cast<float>(clamped) * 0.0625f;
    }
    if (sort_order > 0) {
        const int32_t clamped = std::min(sort_order, 15);
        return -1000007.0f + static_cast<float>(clamped) * 0.0625f;
    }
    return -1000007.0f;
}

uint32_t camera_mask_for_space_and_layer(ScRenderSpace space, ScSortLayer layer) noexcept {
    const ScRenderLayer rl =
        (layer == ScSortLayer::Background) ? ScRenderLayer::Background : ScRenderLayer::Overlay;
    return camera_mask_for_layer(space, rl, layer);
}

float global_z_for_space_and_layer(ScRenderSpace space, ScSortLayer layer, int32_t sort_order) noexcept {
    const ScRenderLayer rl =
        (layer == ScSortLayer::Background) ? ScRenderLayer::Background : ScRenderLayer::Overlay;
    return global_z_for_layer(space, rl, layer, sort_order);
}

bool parse_controller_descriptor(std::string_view type, ScControllerDescriptor& out) {
    out = ScControllerDescriptor{};
    if (type.empty()) return false;
    if (type.front() == '$') {
        out.is_clone = true;
        type.remove_prefix(1);
    }
    if (type == "camera" || type.starts_with("tg.")) {
        return false; // Managed by ScCameraAdapter / ScNoteGroupAdapter
    }

    std::vector<std::string_view> parts;
    if (type.starts_with("sprite.") || type.starts_with("image.")) {
        const bool is_sprite = type.starts_with("sprite.");
        out.kind = is_sprite ? ScLayerNodeKind::SelfSprite : ScLayerNodeKind::SelfImage;
        // Scene.CreateSprite instantiates under ScreenCanvas. An explicit
        // parent can move the sprite into world or camera space below.
        out.render_space = ScRenderSpace::Screen;
        split_csv(type.substr(is_sprite ? 7u : 6u), parts);
        if (!parts.empty()) out.asset_or_font = std::string(trim_ws(parts[0]));
        if (parts.size() >= 2) out.blend_mode = parse_sc_blend_mode(trim_ws(parts[1]), &out.blend_mode_known);
        if (parts.size() >= 3) out.render_layer = parse_sc_render_layer(parts[2]);
        out.initial_layer = ScSortLayer::Default;
        if (parts.size() >= 5) {
            out.pivot_x = parse_float_or(parts[3], 0.5f);
            out.pivot_y = parse_float_or(parts[4], 0.5f);
        }
        if (parts.size() >= 6) out.wrap_mode = parse_wrap_mode(parts[5]);
        return true;
    }

    if (type.starts_with("text.")) {
        out.kind = ScLayerNodeKind::SelfText;
        out.render_space = ScRenderSpace::Screen;
        split_csv(type.substr(5u), parts);
        if (!parts.empty()) out.asset_or_font = std::string(trim_ws(parts[0]));
        if (parts.size() >= 2) out.default_font_size = parse_float_or(parts[1], 40.0f);
        if (parts.size() >= 3) out.default_line_spacing = parse_float_or(parts[2], 1.0f);
        if (parts.size() >= 4) parse_alignment(parts[3], out.text_h_align, out.text_v_align);
        if (parts.size() >= 5) out.render_layer = parse_sc_render_layer(parts[4]);
        out.initial_layer = ScSortLayer::Default;
        return true;
    }

    if (type.starts_with("canvas.")) {
        out.kind = ScLayerNodeKind::SelfCanvas;
        const std::string_view ws = trim_ws(type.substr(7u));
        out.render_space = iequals(ws, "true") ? ScRenderSpace::World : ScRenderSpace::Screen;
        return true;
    }

    const ArkNativeVisualTargetId tid = native_target_id_from_controller_name(type);
    if (tid == ARK_VISUAL_TARGET_NONE) return false;
    out.kind = ScLayerNodeKind::NativeTarget;
    out.native_target_id = tid;
    out.native_target_name = std::string(type);
    const auto text = ark_scenecontrol::builtin_text(type);
    out.default_font_size = text.size;
    if (std::string_view(text.font) != "default") out.asset_or_font = text.font;
    if (tid == ARK_VISUAL_TARGET_BACKGROUND || tid == ARK_VISUAL_TARGET_VIDEO_BG ||
        tid == ARK_VISUAL_TARGET_DARKEN) {
        out.render_space = ScRenderSpace::Screen;
        out.render_layer = ScRenderLayer::Background;
    } else if (tid == ARK_VISUAL_TARGET_WORLD_CANVAS || is_track_target_id(tid)) {
        out.render_space = ScRenderSpace::World;
        out.render_layer = ScRenderLayer::Notes;
    } else if (tid == ARK_VISUAL_TARGET_CAMERA_CANVAS) {
        out.render_space = ScRenderSpace::Camera;
        out.render_layer = ScRenderLayer::Overlay;
    } else {
        out.render_space = ScRenderSpace::Screen;
        out.render_layer = ScRenderLayer::Overlay;
    }
    return true;
}

ScLayerRuntime::~ScLayerRuntime() {
    teardown();
}

void ScLayerRuntime::bind_host_apis(const ArkModContext* ctx,
                                    const ArkGameplayVisualsAPI* visuals_api,
                                    const ArkGraphicsPostAPI* graphics_post_api,
                                    const ArkUiTreeAPI* ui_api,
                                    const ArkGraphicsMediaAPI* media_api) noexcept {
    if ((attached_ || renderer_cb_token_) &&
        (ctx_ != ctx || visuals_api_ != visuals_api || graphics_post_api_ != graphics_post_api || ui_api_ != ui_api)) {
        teardown();
    }
    ctx_ = ctx;
    visuals_api_ = visuals_api;
    graphics_post_api_ = graphics_post_api;
    ui_api_ = ui_api;
    media_api_ = media_api;
}

bool ScLayerRuntime::bind_graph(const ark_scenecontrol::ScGraph* graph,
                                const ScViewportMetrics& viewport) {
    teardown();
    nodes_.clear();
    topo_order_.clear();
    diagnostics_.clear();
    world_canvas_entry_idx_ = -1;
    screen_canvas_entry_idx_ = -1;
    camera_canvas_entry_idx_ = -1;
    compiled_programs_.fill(false);
    set_viewport(viewport);
    native_count_ = 0;
    self_created_count_ = 0;
    tier2_draws_disjoint_ = true;
    has_authors_pause_ = false;
    has_track_targets_ = false;
    has_world_overlay_ui_ = false;
    pending_renderer_rebuild_ = false;

    if (!graph) return true;

    const auto& ctrls = graph->controller_nodes();
    nodes_.reserve(ctrls.size());
    std::vector<int32_t> graph_to_entry(graph->node_count(), -1);

    // NoteGroupController owns a Transform. Only materialize the ancestors
    // actually used by layer nodes. Note colors affect notes, not child sprites.
    std::vector<bool> group_parents(graph->node_count());
    for (uint32_t nid : ctrls) {
        if (!graph->node_is_runnable(nid) || graph->node_type(nid).starts_with("tg.")) continue;
        int32_t parent = -1;
        while (graph->property_ref(nid, 0, &parent) && parent >= 0 &&
               static_cast<size_t>(parent) < group_parents.size() && !group_parents[parent] &&
               graph->node_type(parent).starts_with("tg.")) {
            group_parents[parent] = true;
            nid = static_cast<uint32_t>(parent);
        }
    }

    size_t track_count = 0;
    for (uint32_t nid : ctrls) {
        if (!graph->node_is_runnable(nid)) continue;
        ScControllerDescriptor desc{};
        if (group_parents[nid]) {
            desc.kind = ScLayerNodeKind::SelfCanvas;
            desc.render_space = ScRenderSpace::World;
            desc.render_layer = ScRenderLayer::Notes;
        } else if (!parse_controller_descriptor(graph->node_type(nid), desc)) continue;

        LayerNode ln{};
        ln.group_transform = group_parents[nid];
        ln.world_canvas_axes = desc.native_target_id == ARK_VISUAL_TARGET_WORLD_CANVAS;
        ln.graph_node_id = nid;
        ln.desc = std::move(desc);
        ln.sort_layer = ln.desc.initial_layer;

        int32_t active_ref = -1;
        if (graph->property_ref(nid, 1, &active_ref) && active_ref >= 0) {
            ln.active_ref = static_cast<uint32_t>(active_ref);
        }

        auto fill_refs = [&](ark_scenecontrol::ScModuleId mod_id, uint32_t* dst, size_t max_n) -> bool {
            ark_scenecontrol::ScModuleSpan span{};
            if (!graph->module_span(nid, mod_id, &span) || !span.present || !span.enabled) return false;
            const size_t count = std::min<size_t>(span.prop_count, max_n);
            for (size_t k = 0; k < count; ++k) {
                int32_t r = -1;
                dst[k] = (graph->property_ref(nid, span.first_prop + k, &r) && r >= 0)
                             ? static_cast<uint32_t>(r)
                             : ark_scenecontrol::kInvalidNode;
            }
            return true;
        };

        for (auto& r : ln.pos_refs) r = ark_scenecontrol::kInvalidNode;
        for (auto& r : ln.color_refs) r = ark_scenecontrol::kInvalidNode;
        for (auto& r : ln.layer_refs) r = ark_scenecontrol::kInvalidNode;
        for (auto& r : ln.text_refs) r = ark_scenecontrol::kInvalidNode;
        for (auto& r : ln.rect_refs) r = ark_scenecontrol::kInvalidNode;
        for (auto& r : ln.tex_refs) r = ark_scenecontrol::kInvalidNode;
        for (auto& r : ln.track_refs) r = ark_scenecontrol::kInvalidNode;

        ln.has_pos = fill_refs(ark_scenecontrol::ScModuleId::Position, ln.pos_refs, 9);
        ln.has_color = !ln.group_transform && fill_refs(ark_scenecontrol::ScModuleId::Color, ln.color_refs, 7);
        ln.has_layer = fill_refs(ark_scenecontrol::ScModuleId::Layer, ln.layer_refs, 3);
        ln.has_rect = fill_refs(ark_scenecontrol::ScModuleId::Rect, ln.rect_refs, 8);
        // A disabled Rect module still records the source prefab's dimensions
        // and pivot. SpriteRenderer children use that pivot as their origin.
        if (ln.desc.kind == ScLayerNodeKind::NativeTarget) {
            ark_scenecontrol::ScModuleSpan span{};
            if (graph->module_span(nid, ark_scenecontrol::ScModuleId::Rect, &span) && span.prop_count >= 8) {
                auto reference = [&](unsigned k, float fallback) {
                    int32_t r = -1;
                    return graph->property_ref(nid, span.first_prop + k, &r) && r >= 0
                               ? graph->number_value_or(r, fallback) : fallback;
                };
                ln.reference_width = reference(0, 0.0f);
                ln.reference_height = reference(1, 0.0f);
                ln.desc.pivot_x = reference(6, 0.5f);
                ln.desc.pivot_y = reference(7, 0.5f);
            }
        }
        ln.has_texture = fill_refs(ark_scenecontrol::ScModuleId::Texture, ln.tex_refs, 4);
        ln.has_track = fill_refs(ark_scenecontrol::ScModuleId::Track, ln.track_refs, 6);
        // The serialized skin is independent of the lane-alpha module's enabled flag.
        if (ln.desc.native_target_id == ARK_VISUAL_TARGET_TRACK && ln.desc.is_clone) {
            ln.has_track = ln.has_track || ln.has_texture;
        }
        if (ln.has_track || (ln.desc.native_target_id == ARK_VISUAL_TARGET_TRACK && ln.desc.is_clone)) {
            // A GLProgramState can be shared by sprites using the same GLProgram.
            // Keep a distinct key per track and reuse the same ordinals across songs.
            ln.track_program = "ark.sc.track." + std::to_string(track_count++);
            ark_scenecontrol::ScModuleSpan span{};
            if (ln.desc.is_clone && graph->module_span(nid, ark_scenecontrol::ScModuleId::Track, &span) &&
                span.prop_count >= 7) {
                const auto skin = graph->property_string(nid, span.first_prop + 6);
                if (iequals(skin, "light")) ln.track_skin = "img/track.png";
                else if (iequals(skin, "conflict") || iequals(skin, "dark")) ln.track_skin = "img/track_dark.png";
                else if (iequals(skin, "finale")) ln.track_skin = "img/track_finale.png";
                else if (iequals(skin, "colorless")) ln.track_skin = "img/track_colorless.png";
                else if (!skin.empty()) {
                    ln.track_skin = resolve_sprite_asset_path(skin, song_dir_);
                    if (ln.track_skin.empty()) {
                        diagnostics_.push_back({nid, "track", ScBlendDiagnosticCode::None,
                                                "Invalid track skin path; preserving cloned texture"});
                    }
                }
            }
        }

        {
            ark_scenecontrol::ScModuleSpan span{};
            if (graph->module_span(nid, ark_scenecontrol::ScModuleId::Text, &span) &&
                span.present && span.enabled) {
                ln.has_text = true;
                for (size_t k = 0; k < 3 && k < span.prop_count; ++k) {
                    int32_t r = -1;
                    ln.text_refs[k] = (graph->property_ref(nid, span.first_prop + k, &r) && r >= 0)
                                          ? static_cast<uint32_t>(r)
                                          : ark_scenecontrol::kInvalidNode;
                }
                if (span.prop_count >= 4) {
                    const std::string_view cf = graph->property_string(nid, span.first_prop + 3);
                    if (!cf.empty()) ln.custom_font = std::string(cf);
                }
            }
        }

        // Resolve preroll fixed layer & sort order (AUPSceneControlLayers.h semantics)
        if (ln.has_layer) {
            std::string_view fixed_layer;
            if (resolve_preroll_string_channel(*graph, ln.layer_refs[0], fixed_layer)) {
                ln.sort_layer = parse_sc_sort_layer(fixed_layer);
            }
            int32_t fixed_sort = 0;
            if (resolve_preroll_sort_channel(*graph, ln.layer_refs[1], fixed_sort)) {
                ln.local_z = fixed_sort;
            }
        }

        if (ln.desc.kind == ScLayerNodeKind::NativeTarget) {
            ++native_count_;
            if (ln.desc.native_target_id == ARK_VISUAL_TARGET_PAUSE_BUTTON) {
                has_authors_pause_ = true;
            }
            if (is_track_target_id(ln.desc.native_target_id)) {
                has_track_targets_ = true;
            }
        } else {
            ++self_created_count_;
        }

        const int32_t entry_idx = static_cast<int32_t>(nodes_.size());
        if (ln.desc.kind == ScLayerNodeKind::NativeTarget && !ln.desc.is_clone) {
            if (ln.desc.native_target_id == ARK_VISUAL_TARGET_WORLD_CANVAS) {
                world_canvas_entry_idx_ = entry_idx;
            } else if (ln.desc.native_target_id == ARK_VISUAL_TARGET_SCREEN_CANVAS) {
                screen_canvas_entry_idx_ = entry_idx;
            } else if (ln.desc.native_target_id == ARK_VISUAL_TARGET_CAMERA_CANVAS) {
                camera_canvas_entry_idx_ = entry_idx;
            }
        }
        if (nid < graph_to_entry.size()) graph_to_entry[nid] = entry_idx;
        nodes_.push_back(std::move(ln));
    }

    // Resolve parent links from ScGraph controller property 0 (`customParent`)
    for (size_t i = 0; i < nodes_.size(); ++i) {
        int32_t pref = -1;
        if (graph->property_ref(nodes_[i].graph_node_id, 0, &pref) && pref >= 0 &&
            static_cast<size_t>(pref) < graph_to_entry.size()) {
            const int32_t pe = graph_to_entry[static_cast<size_t>(pref)];
            if (pe >= 0 && static_cast<size_t>(pe) != i) {
                // Persistent stock native targets cannot be reparented, but cloned native targets
                // (`$critline1`, `$divline12`, etc.) honor their authored SceneControl parent.
                if (nodes_[i].desc.kind != ScLayerNodeKind::NativeTarget || nodes_[i].desc.is_clone) {
                    nodes_[i].parent_idx = pe;
                }
            } else if (pe < 0 && graph->node_type(static_cast<uint32_t>(pref)).starts_with("tg.")) {
                // NoteGroups (`tg.*`) live in 3D World space; children parented to a NoteGroup
                // must adopt World space rather than defaulting to 2D Screen pixels.
                nodes_[i].desc.render_space = ScRenderSpace::World;
            }
        }
    }

    if (!rebuild_topo_order()) {
        // Fallback: break cycle by detaching offending parent references so we never crash
        for (auto& n : nodes_) n.parent_idx = -1;
        (void)rebuild_topo_order();
    }

    // Propagate render space from parent canvases down the topological tree
    for (size_t idx : topo_order_) {
        LayerNode& ln = nodes_[idx];
        if ((ln.desc.kind == ScLayerNodeKind::SelfSprite || ln.desc.kind == ScLayerNodeKind::SelfImage) &&
            !ln.has_children) {
            // Only leaves can be reclaimed independently of the Cocos ownership tree.
            ln.stream_leaf = graph->channel_varies(ln.active_ref) ||
                             graph->number_value_or(ln.active_ref, 1.0f) < 0.5f ||
                             (ln.has_color && (graph->channel_varies(ln.color_refs[3]) ||
                                               graph->number_value_or(ln.color_refs[3], 255.0f) <= 0.0f));
        }
        if (ln.parent_idx >= 0) {
            const LayerNode& p = nodes_[static_cast<size_t>(ln.parent_idx)];
            ln.world_canvas_axes = p.world_canvas_axes;
            if (ln.desc.kind == ScLayerNodeKind::SelfSprite ||
                ln.desc.is_clone ||
                p.desc.kind == ScLayerNodeKind::SelfCanvas ||
                p.desc.native_target_id == ARK_VISUAL_TARGET_JACKET ||
                p.desc.native_target_id == ARK_VISUAL_TARGET_JACKET_BG ||
                p.desc.native_target_id == ARK_VISUAL_TARGET_WORLD_CANVAS ||
                p.desc.native_target_id == ARK_VISUAL_TARGET_SCREEN_CANVAS ||
                p.desc.native_target_id == ARK_VISUAL_TARGET_CAMERA_CANVAS) {
                ln.desc.render_space = p.desc.render_space;
            }
            if (ln.desc.is_clone && p.desc.kind != ScLayerNodeKind::NativeTarget) {
                ln.desc.render_layer = p.desc.render_layer;
                if (!ln.has_layer) {
                    ln.sort_layer = p.sort_layer;
                    // Place cloned track children (e.g. $critline1 with disabled Layer module)
                    // strictly above their parent sprite while staying in the parent's render band.
                    ln.local_z = std::max<int32_t>(ln.local_z, p.local_z + 1);
                } else if (ln.sort_layer == p.sort_layer && ln.local_z == p.local_z) {
                    // Cloned track children (e.g. $divline12 with posZ=+0.01 on TrackPentiment)
                    // sit above their parent sprite when both share the same sorting layer & order.
                    ln.local_z = std::min<int32_t>(32767, p.local_z + 1);
                }
            }
        }
        if (ln.desc.render_space == ScRenderSpace::World &&
            ln.desc.render_layer == ScRenderLayer::Overlay &&
            (ln.sort_layer >= ScSortLayer::UI || ln.local_z > 0)) {
            has_world_overlay_ui_ = true;
        }
        ln.camera_mask = camera_mask_for_layer(ln.desc.render_space, ln.desc.render_layer, ln.sort_layer);
        ln.global_z = global_z_for_layer(ln.desc.render_space, ln.desc.render_layer, ln.sort_layer, ln.local_z);
    }

    // Collect Tier-2 destination-reading draw channels and ask ScGraph to prove pairwise disjointness
    std::vector<ark_scenecontrol::ScDrawChannels> tier2_draws;
    for (const auto& ln : nodes_) {
        if (ln.desc.kind != ScLayerNodeKind::SelfSprite && ln.desc.kind != ScLayerNodeKind::SelfImage) continue;
        if (!sc_blend_mode_reads_destination(ln.desc.blend_mode)) continue;
        ark_scenecontrol::ScDrawChannels dc{};
        dc.active = (ln.active_ref != ark_scenecontrol::kInvalidNode) ? static_cast<int32_t>(ln.active_ref) : -1;
        if (ln.parent_idx >= 0) {
            const uint32_t pa = nodes_[static_cast<size_t>(ln.parent_idx)].active_ref;
            dc.parent_active = (pa != ark_scenecontrol::kInvalidNode) ? static_cast<int32_t>(pa) : -1;
        }
        if (ln.has_pos && ln.pos_refs[6] != ark_scenecontrol::kInvalidNode) {
            dc.scale_x = static_cast<int32_t>(ln.pos_refs[6]);
        }
        tier2_draws.push_back(dc);
    }
    tier2_draws_disjoint_ = tier2_draws.size() <= 1u ||
                            graph->draws_disjoint(tier2_draws.data(), tier2_draws.size());

    // Resolve 22-mode blend plans against host capabilities
    const uint32_t caps = (graphics_post_api_ && graphics_post_api_->get_capabilities)
                              ? graphics_post_api_->get_capabilities()
                              : (ARK_GRAPHICS_POST_CAP_BLEND_FUNC | ARK_GRAPHICS_POST_CAP_CUSTOM_SHADER |
                                 ARK_GRAPHICS_POST_CAP_GRAB_PASS);
    cached_post_caps_ = caps;
    use_arm_fbfetch_ = ((caps & ARK_GRAPHICS_POST_CAP_FB_FETCH) == 0u) &&
                       ((caps & ARK_GRAPHICS_POST_CAP_FB_FETCH_ARM) != 0u);
    for (auto& ln : nodes_) {
        if (ln.desc.kind == ScLayerNodeKind::SelfText && graphics_post_api_ &&
            graphics_post_api_->get_capabilities && !(caps & ARK_GRAPHICS_POST_CAP_TEXT_RASTER) &&
            ARK_API_HAS_FIELD(graphics_post_api_, ArkGraphicsPostAPI, set_node_order) &&
            graphics_post_api_->set_node_order) {
            ln.native_label_text = true;
        }
        if (ln.desc.kind == ScLayerNodeKind::SelfSprite || ln.desc.kind == ScLayerNodeKind::SelfImage) {
            ln.blend_plan = resolve_blend_plan(ln.desc.blend_mode, caps, ln.global_z, tier2_draws_disjoint_);
            if (ln.blend_plan.degraded) {
                diagnostics_.push_back(ScLayerDiagnostic{
                    ln.graph_node_id,
                    std::string(graph->node_type(ln.graph_node_id)),
                    ln.blend_plan.diagnostic_code,
                    std::string(ln.blend_plan.diagnostic_reason),
                });
            }
        }
    }

    // When a chart mixes World+Overlay UI sprites
    // with a Screen-space SelfCanvas (`canvas.false`) containing only non-Background,
    // non-GrabPass overlay/notes sprites, project that SelfCanvas onto the 3D camera plane
    // (USER2) so both sort cleanly together by (sortLayer, sortOrder) while remaining behind
    // stock HUD (DEFAULT camera), faithfully matching ArcCreate's OverlayCamera + HUD stack.
    if (has_world_overlay_ui_) {
        std::vector<bool> subtree_eligible(nodes_.size(), true);
        for (size_t i = topo_order_.size(); i > 0; --i) {
            const size_t idx = topo_order_[i - 1];
            const LayerNode& ln = nodes_[idx];
            if (ln.desc.render_layer == ScRenderLayer::Background ||
                ln.blend_plan.strategy == ScBlendStrategy::GrabPassScratch ||
                ln.desc.kind == ScLayerNodeKind::SelfText) {
                subtree_eligible[idx] = false;
            }
            if (!subtree_eligible[idx] && ln.parent_idx >= 0) {
                subtree_eligible[static_cast<size_t>(ln.parent_idx)] = false;
            }
        }
        for (size_t idx : topo_order_) {
            LayerNode& ln = nodes_[idx];
            if (ln.parent_idx >= 0 && nodes_[static_cast<size_t>(ln.parent_idx)].on_world_camera_plane) {
                ln.on_world_camera_plane = true;
            } else if (ln.desc.kind == ScLayerNodeKind::SelfCanvas &&
                       ln.desc.render_space == ScRenderSpace::Screen &&
                       ln.has_children && subtree_eligible[idx]) {
                bool valid_root = (ln.parent_idx < 0);
                if (!valid_root) {
                    const LayerNode& p = nodes_[static_cast<size_t>(ln.parent_idx)];
                    valid_root = (p.desc.kind == ScLayerNodeKind::NativeTarget &&
                                  !p.has_pos &&
                                  (p.desc.native_target_id == ARK_VISUAL_TARGET_HUD ||
                                   p.desc.native_target_id == ARK_VISUAL_TARGET_SCREEN_CANVAS));
                }
                if (valid_root) {
                    ln.on_world_camera_plane = true;
                }
            }
        }
    }

    // Preallocate UTF-8 scratch buffer so hot-path text formatting allocates 0 bytes
    text_scratch_.resize(kTextScratchCapacity, '\0');
    return true;
}

bool ScLayerRuntime::rebuild_topo_order() {
    const size_t n = nodes_.size();
    topo_order_.clear();
    topo_order_.reserve(n);
    if (n == 0) return true;

    // 3-color iterative/recursive DFS cycle check + Kahn topological sort
    std::vector<uint8_t> color(n, 0); // 0=unvisited, 1=visiting, 2=done
    for (size_t start = 0; start < n; ++start) {
        if (color[start] == 2) continue;
        // Walk upward along parent chain to detect any cycle
        size_t cur = start;
        while (true) {
            if (color[cur] == 1) return false; // Cycle detected!
            if (color[cur] == 2) break;
            color[cur] = 1;
            const int32_t p = nodes_[cur].parent_idx;
            if (p < 0) break;
            if (static_cast<size_t>(p) >= n) return false;
            cur = static_cast<size_t>(p);
        }
        // Mark chain as done
        cur = start;
        while (color[cur] == 1) {
            color[cur] = 2;
            const int32_t p = nodes_[cur].parent_idx;
            if (p < 0) break;
            cur = static_cast<size_t>(p);
        }
    }

    // Kahn topological ordering: parents strictly before children
    std::vector<uint32_t> indeg(n, 0);
    std::vector<std::vector<size_t>> children(n);
    for (size_t i = 0; i < n; ++i) {
        if (nodes_[i].parent_idx >= 0) {
            indeg[i] = 1;
            children[static_cast<size_t>(nodes_[i].parent_idx)].push_back(i);
        }
    }
    for (size_t i = 0; i < n; ++i) {
        nodes_[i].has_children = !children[i].empty();
        if (indeg[i] == 0) topo_order_.push_back(i);
    }
    for (size_t head = 0; head < topo_order_.size(); ++head) {
        const size_t u = topo_order_[head];
        for (size_t v : children[u]) {
            if (--indeg[v] == 0) topo_order_.push_back(v);
        }
    }
    return topo_order_.size() == n;
}

bool ScLayerRuntime::set_parent(size_t child_entry_idx, int32_t parent_entry_idx) {
    if (child_entry_idx >= nodes_.size()) return false;
    if (parent_entry_idx >= static_cast<int32_t>(nodes_.size())) return false;
    if (parent_entry_idx == static_cast<int32_t>(child_entry_idx)) return false;
    if (nodes_[child_entry_idx].desc.kind == ScLayerNodeKind::NativeTarget &&
        !nodes_[child_entry_idx].desc.is_clone) return false;

    const int32_t prev = nodes_[child_entry_idx].parent_idx;
    // Raw native reparenting would leave the bridge's ownership tree stale.
    if (parent_entry_idx < -1 || (nodes_[child_entry_idx].self_handle && prev != parent_entry_idx)) return false;
    nodes_[child_entry_idx].parent_idx = parent_entry_idx;
    if (!rebuild_topo_order()) {
        nodes_[child_entry_idx].parent_idx = prev;
        (void)rebuild_topo_order();
        return false;
    }
    if (parent_entry_idx >= 0) nodes_[static_cast<size_t>(parent_entry_idx)].stream_leaf = false;
    return true;
}

void ScLayerRuntime::on_renderer_recreated_trampoline(uint64_t generation, void* user_data) noexcept {
    if (auto* self = static_cast<ScLayerRuntime*>(user_data)) {
        self->on_renderer_recreated(generation);
    }
}

void ScLayerRuntime::on_renderer_recreated(uint64_t /*generation*/) noexcept {
    ++renderer_recreated_events_;
    compiled_programs_.fill(false);
    pending_renderer_rebuild_ = true;
    for (auto& ln : nodes_) {
        ln.text_initialized = false;
        ln.track_material_bound = false;
        ln.state_pushed = false;
    }
}

bool ScLayerRuntime::ensure_blend_program_compiled(const ScBlendPlan& plan) {
    if (!graphics_post_api_ || !ctx_ || !plan.program_key) return false;
    if (plan.strategy != ScBlendStrategy::FramebufferFetchSinglePass &&
        plan.strategy != ScBlendStrategy::GrabPassScratch) {
        return false;
    }
    const size_t slot = static_cast<size_t>(plan.mode) * 2u +
                        (plan.strategy == ScBlendStrategy::GrabPassScratch ? 1u : 0u);
    if (slot >= compiled_programs_.size()) return false;
    if (compiled_programs_[slot]) return true;

    const std::string_view vert = build_blend_vertex_shader();
    const std::string frag = build_blend_fragment_shader(plan.mode, plan.strategy, use_arm_fbfetch_);
    if (graphics_post_api_->compile_custom_program &&
        graphics_post_api_->compile_custom_program(ctx_, plan.program_key, vert.data(), frag.c_str()) ==
            ARK_GRAPHICS_POST_OK) {
        compiled_programs_[slot] = true;
        return true;
    }
    return false;
}

void ScLayerRuntime::apply_blend_material_with_fallback(LayerNode& ln) {
    if (!graphics_post_api_ || !ctx_ || ln.self_handle == 0) return;

    auto downgrade_to_hardware = [&](ScBlendDiagnosticCode code, const char* reason) {
        const uint32_t stripped_caps = cached_post_caps_ &
                                       ~(ARK_GRAPHICS_POST_CAP_FB_FETCH | ARK_GRAPHICS_POST_CAP_FB_FETCH_ARM |
                                         ARK_GRAPHICS_POST_CAP_BLEND_EQUATION);
        ScBlendPlan fallback = resolve_blend_plan(ln.desc.blend_mode, stripped_caps, 1.0f, false);
        fallback.degraded = true;
        fallback.diagnostic_code = code;
        fallback.diagnostic_reason = reason;
        ln.blend_plan = fallback;
        diagnostics_.push_back(ScLayerDiagnostic{
            ln.graph_node_id,
            ln.desc.asset_or_font,
            code,
            reason,
        });
        if (graphics_post_api_->set_node_blend_func) {
            (void)graphics_post_api_->set_node_blend_func(ctx_, ln.self_handle,
                                                          ln.blend_plan.blend_src, ln.blend_plan.blend_dst);
        }
        if (graphics_post_api_->set_node_blend_equation) {
            (void)graphics_post_api_->set_node_blend_equation(ctx_, ln.self_handle, ln.blend_plan.blend_equation);
        }
        if (ARK_API_HAS_FIELD(graphics_post_api_, ArkGraphicsPostAPI, set_node_grab_pass_enabled) &&
            graphics_post_api_->set_node_grab_pass_enabled) {
            (void)graphics_post_api_->set_node_grab_pass_enabled(ctx_, ln.self_handle, false);
        }
    };

    if (ln.blend_plan.blend_equation != ARK_BLEND_EQ_ADD &&
        graphics_post_api_->set_node_blend_equation) {
        if (graphics_post_api_->set_node_blend_equation(ctx_, ln.self_handle, ln.blend_plan.blend_equation) !=
            ARK_GRAPHICS_POST_OK) {
            downgrade_to_hardware(ScBlendDiagnosticCode::BlendEquationUnavailable,
                                  "GL_MIN/GL_MAX blend equation rejected by host; degraded to hardware blend");
            return;
        }
    }

    if (!ln.blend_plan.program_key) return;

    auto try_bind_plan = [&](const ScBlendPlan& candidate) -> bool {
        if (!candidate.program_key) return false;
        if (!ensure_blend_program_compiled(candidate)) return false;
        if (!graphics_post_api_->apply_program_to_handle ||
            graphics_post_api_->apply_program_to_handle(ctx_, ln.self_handle, candidate.program_key) !=
                ARK_GRAPHICS_POST_OK) {
            return false;
        }
        if (candidate.strategy == ScBlendStrategy::GrabPassScratch) {
            if (ARK_API_HAS_FIELD(graphics_post_api_, ArkGraphicsPostAPI, set_node_grab_pass_enabled) &&
                graphics_post_api_->set_node_grab_pass_enabled) {
                if (graphics_post_api_->set_node_grab_pass_enabled(ctx_, ln.self_handle, true) !=
                    ARK_GRAPHICS_POST_OK) {
                    return false;
                }
            }
        }
        // Always initialize u_arkUvTransform to identity so sprites without a Texture module sample cleanly.
        if (graphics_post_api_->set_handle_uniform_vec4) {
            (void)graphics_post_api_->set_handle_uniform_vec4(
                ctx_, ln.self_handle, "u_arkUvTransform", 0.0f, 0.0f, 1.0f, 1.0f);
        }
        return true;
    };

    if (try_bind_plan(ln.blend_plan)) {
        return;
    }

    // If FramebufferFetch failed at compile/attach time, attempt GrabPass if eligible.
    if (ln.blend_plan.strategy == ScBlendStrategy::FramebufferFetchSinglePass) {
        const uint32_t no_fb_caps =
            cached_post_caps_ & ~(ARK_GRAPHICS_POST_CAP_FB_FETCH | ARK_GRAPHICS_POST_CAP_FB_FETCH_ARM);
        ScBlendPlan grab_candidate = resolve_blend_plan(
            ln.desc.blend_mode, no_fb_caps, ln.global_z, tier2_draws_disjoint_);
        if (grab_candidate.strategy == ScBlendStrategy::GrabPassScratch && try_bind_plan(grab_candidate)) {
            ln.blend_plan = grab_candidate;
            return;
        }
    }

    downgrade_to_hardware(
        ln.blend_plan.strategy == ScBlendStrategy::GrabPassScratch
            ? ScBlendDiagnosticCode::GrabPassUnavailable
            : ScBlendDiagnosticCode::ProgramCompileOrAttachFailed,
        "Blend shader compile/attach or GrabPass enable failed; restored hardware blend factors");
}

uint64_t ScLayerRuntime::resolve_parent_handle_for_node(const LayerNode& node) const noexcept {
    if (node.on_world_camera_plane && screen_overlay_plane_handle_ != 0) {
        if (node.parent_idx < 0 || !nodes_[static_cast<size_t>(node.parent_idx)].on_world_camera_plane) {
            return screen_overlay_plane_handle_;
        }
        return nodes_[static_cast<size_t>(node.parent_idx)].self_handle;
    }
    if (node.parent_idx >= 0 && static_cast<size_t>(node.parent_idx) < nodes_.size()) {
        const LayerNode& p = nodes_[static_cast<size_t>(node.parent_idx)];
        if (p.desc.kind == ScLayerNodeKind::NativeTarget && p.native_handle.node_handle != 0) {
            // SpriteRenderer does not inherit Unity CanvasGroup.alpha. Native
            // UILayer opacity would also hide authored sprites on a hidden HUD.
            if (scene_root_handle_ &&
                ((p.desc.native_target_id == ARK_VISUAL_TARGET_BACKGROUND &&
                  (node.desc.kind == ScLayerNodeKind::SelfSprite || node.desc.kind == ScLayerNodeKind::SelfText)) ||
                 (p.desc.native_target_id == ARK_VISUAL_TARGET_HUD && node.desc.kind == ScLayerNodeKind::SelfSprite))) {
                return scene_root_handle_;
            }
            return p.native_handle.node_handle;
        }
        return p.self_handle; // A missing explicit parent must wait, never jump to a root.
    }
    // When a canvas controller is authored, default self-nodes must parent to its
    // separated container (and wait if not attached yet) rather than the read-only anchor.
    auto authored_canvas = [&](int32_t entry_idx) noexcept -> uint64_t {
        if (entry_idx < 0 || static_cast<size_t>(entry_idx) >= nodes_.size()) return 0u;
        return nodes_[static_cast<size_t>(entry_idx)].native_handle.node_handle;
    };
    if (node.desc.render_space == ScRenderSpace::World) {
        // Created world canvases are under Scene.CanvasParent, not WorldCanvasRealign.
        if (node.desc.kind == ScLayerNodeKind::SelfCanvas) return scene_root_handle_;
        if (world_canvas_entry_idx_ >= 0) return authored_canvas(world_canvas_entry_idx_);
        if (world_canvas_handle_ != 0) return world_canvas_handle_;
        return scene_root_handle_;
    }
    if (node.desc.render_space == ScRenderSpace::Camera) {
        if (camera_canvas_entry_idx_ >= 0) return authored_canvas(camera_canvas_entry_idx_);
        if (camera_canvas_handle_ != 0) return camera_canvas_handle_;
        return scene_root_handle_;
    }
    if (screen_canvas_entry_idx_ >= 0) return authored_canvas(screen_canvas_entry_idx_);
    if (screen_canvas_handle_ != 0) return screen_canvas_handle_;
    return scene_root_handle_;
}

bool ScLayerRuntime::attach_self(LayerNode& ln) {
    // Self-created sprite / image / text / canvas
    if (!graphics_post_api_ || !graphics_post_api_->create_textured_sprite) return false;
    const uint64_t parent_h = resolve_parent_handle_for_node(ln);
    if (parent_h == 0) return false;

    ArkSpriteCreateDesc sdesc{};
    sdesc.struct_size = static_cast<uint32_t>(sizeof(sdesc));
    // Match Unity semantics: CanvasGroup.alpha (SelfCanvas) cascades opacity to descendants,
    // whereas SpriteRenderer.color (SelfSprite) and Image.color (SelfImage) never cascade
    // alpha or RGB tint to child transforms (e.g. alpha=0 white.png parent containers).
    sdesc.flags = ARK_SPRITE_CREATE_EXPLICIT_BLEND;
    if (ln.desc.kind == ScLayerNodeKind::SelfCanvas || ln.native_label_text) {
        sdesc.flags |= ARK_SPRITE_CREATE_CASCADE_OPACITY;
    }
    sdesc.pivot_x = ln.desc.pivot_x;
    sdesc.pivot_y = ln.desc.pivot_y;
    sdesc.wrap_mode = ln.desc.wrap_mode;
    sdesc.camera_mask = ln.camera_mask;
    sdesc.local_z = ln.local_z;
    sdesc.global_z = ln.global_z;
    sdesc.blend_src = ln.blend_plan.blend_src;
    sdesc.blend_dst = ln.blend_plan.blend_dst;
    sdesc.blend_equation = ln.blend_plan.blend_equation;
    sdesc.solid_rgba = (ln.desc.kind == ScLayerNodeKind::SelfCanvas) ? 0xFFFFFF00u : 0xFFFFFFFFu;
    if (ln.desc.kind == ScLayerNodeKind::SelfCanvas || ln.native_label_text) {
        sdesc.flags |= (ARK_API_HAS_FIELD(graphics_post_api_, ArkGraphicsPostAPI, set_node_order) &&
                        graphics_post_api_->set_node_order) ? ARK_SPRITE_CREATE_CONTAINER :
                                                              ARK_SPRITE_CREATE_SOLID_COLOR;
    }

    std::string resolved_asset;
    const char* asset_path = "img/white.png";
    if ((ln.desc.kind == ScLayerNodeKind::SelfSprite || ln.desc.kind == ScLayerNodeKind::SelfImage) &&
        !ln.desc.asset_or_font.empty()) {
        resolved_asset = resolve_sprite_asset_path(ln.desc.asset_or_font, song_dir_);
        if (resolved_asset.empty()) return false;
        asset_path = resolved_asset.c_str();
    }

    uint64_t out_h = 0;
    if (graphics_post_api_->create_textured_sprite(ctx_, parent_h, asset_path, &sdesc, &out_h) ==
            ARK_GRAPHICS_POST_OK &&
        out_h != 0) {
        ln.self_handle = out_h;
        if (ln.has_children &&
            (ln.desc.kind == ScLayerNodeKind::SelfSprite || ln.desc.kind == ScLayerNodeKind::SelfImage) &&
            ui_api_ && ui_api_->raw_node_of && ui_api_->inspect_node) {
            ArkUiNodeInfo info{};
            if (void* raw = ui_api_->raw_node_of(out_h); raw && ui_api_->inspect_node(raw, &info)) {
                ln.native_content_w = info.width;
                ln.native_content_h = info.height;
            }
        }
        apply_blend_material_with_fallback(ln);
        return true;
    }
    return false;
}

void ScLayerRuntime::update_sprite_lifetimes(const ark_scenecontrol::ScGraph& graph, bool discontinuity) {
    // Release expired frames first so their slots and texture references can
    // be reused even when the incoming frame precedes them in graph order.
    for (auto& ln : nodes_) {
        if (!ln.stream_leaf) continue;
        const bool visible = graph.number_value_or(ln.active_ref, 1.0f) >= 0.5f &&
                             (!ln.has_color || graph.number_value_or(ln.color_refs[3], 255.0f) > 0.0f);
        // Residency depends on the local channels. Keep the last effective
        // visibility until apply_self_node_frame has compared parent activity.
        ln.wants_sprite = visible;
        if (visible) continue;
        ln.active = false;
        ln.retry_after = 0;
        if (!ln.self_handle) continue;
        if (graphics_post_api_ && graphics_post_api_->destroy_node) {
            const auto status = graphics_post_api_->destroy_node(ctx_, ln.self_handle);
            if (status == ARK_GRAPHICS_POST_OK || status == ARK_GRAPHICS_POST_NOT_FOUND) {
                ln.self_handle = 0;
                ln.state_pushed = false;
                ln.has_uv_applied = false;
            }
        }
        if (ln.self_handle && ui_api_ && ui_api_->set_handle_visible) {
            (void)ui_api_->set_handle_visible(ln.self_handle, false);
            ln.state_pushed = false;
        }
    }
    unsigned failures = 0;
    for (auto& ln : nodes_) {
        if (!ln.stream_leaf || !ln.wants_sprite || ln.self_handle ||
            (!discontinuity && frame_number_ < ln.retry_after)) continue;
        if (!resolve_parent_handle_for_node(ln)) continue;
        if (attach_self(ln)) continue;
        ln.retry_after = frame_number_ + 60;
        if (!ln.attach_warning) {
            ln.attach_warning = true;
            diagnostics_.push_back({ln.graph_node_id, ln.desc.asset_or_font, ScBlendDiagnosticCode::None,
                                    "Sprite creation failed; deferring retry"});
        }
        if (++failures >= 4) break;
    }
}

bool ScLayerRuntime::attach_to_scene() {
    if (attached_ && !pending_attachments_) return true;
    if (!ctx_ || nodes_.empty()) return false;

    for (auto& cache : jackets_) cache = {};
    camera_plane_ = {};
    screen_overlay_plane_ = {};
    screen_overlay_plane_vp_rev_ = 0;
    scene_root_handle_ = 0;
    world_canvas_handle_ = 0;
    screen_canvas_handle_ = 0;
    camera_canvas_handle_ = 0;

    if (visuals_api_ && visuals_api_->resolve_native_visual_target) {
        auto resolve_canvas = [&](ArkNativeVisualTargetId id, const char* name) -> uint64_t {
            ArkNativeVisualTargetHandle h{};
            h.struct_size = static_cast<uint32_t>(sizeof(h));
            if (visuals_api_->resolve_native_visual_target(ctx_, id, name, &h) == ARK_GAMEPLAY_VISUALS_OK) {
                return h.node_handle;
            }
            return 0u;
        };
        scene_root_handle_ = resolve_canvas(ARK_VISUAL_TARGET_SCENE, "scene");
        world_canvas_handle_ = resolve_canvas(ARK_VISUAL_TARGET_WORLD_CANVAS, "worldcanvas");
        screen_canvas_handle_ = resolve_canvas(ARK_VISUAL_TARGET_SCREEN_CANVAS, "screencanvas");
        camera_canvas_handle_ = resolve_canvas(ARK_VISUAL_TARGET_CAMERA_CANVAS, "cameracanvas");
        if (screen_canvas_handle_ == 0) screen_canvas_handle_ = scene_root_handle_;
        if (world_canvas_handle_ == 0) world_canvas_handle_ = scene_root_handle_;
        if (camera_canvas_handle_ == 0) camera_canvas_handle_ = screen_canvas_handle_;
    }

    // If any Screen canvas subtree is marked for unified 3D camera-plane sorting with
    // World+Overlay nodes, materialize the shared camera-plane container on scene_root.
    // Fail-safe: if get_camera_plane is unavailable on this host/test, clear the flag
    // so affected subtrees render normally in Screen space on DEFAULT camera.
    bool need_camera_plane_root = false;
    for (const auto& ln : nodes_) {
        if (ln.on_world_camera_plane) {
            need_camera_plane_root = true;
            break;
        }
    }
    if (need_camera_plane_root && screen_overlay_plane_handle_ == 0) {
        bool plane_ok = false;
        if (scene_root_handle_ != 0 &&
            visuals_api_ && visuals_api_->get_camera_plane &&
            graphics_post_api_ && graphics_post_api_->create_textured_sprite &&
            ui_api_ && ui_api_->set_handle_transform_3d) {
            const float dw = viewport_.design_width > 1.0f ? viewport_.design_width : 1280.0f;
            const float dh = viewport_.design_height > 1.0f ? viewport_.design_height : 720.0f;
            ArkCameraPlane probe{};
            probe.struct_size = static_cast<uint32_t>(sizeof(probe));
            if (visuals_api_->get_camera_plane(ctx_, 100.0f * (dw / dh), 100.0f, &probe) ==
                ARK_GAMEPLAY_VISUALS_OK) {
                ArkSpriteCreateDesc pdesc{};
                pdesc.struct_size = static_cast<uint32_t>(sizeof(pdesc));
                pdesc.flags = ARK_SPRITE_CREATE_CONTAINER;
                pdesc.pivot_x = 0.0f;
                pdesc.pivot_y = 0.0f;
                pdesc.camera_mask = kCameraMaskWorld;
                pdesc.global_z = 0.0f;
                uint64_t ph = 0;
                if (graphics_post_api_->create_textured_sprite(
                        ctx_, scene_root_handle_, "img/white.png", &pdesc, &ph) ==
                        ARK_GRAPHICS_POST_OK &&
                    ph != 0) {
                    screen_overlay_plane_handle_ = ph;
                    plane_ok = true;
                }
            }
        }
        if (plane_ok) {
            for (auto& ln : nodes_) {
                if (!ln.on_world_camera_plane) continue;
                ln.camera_mask = camera_mask_for_layer(ScRenderSpace::World, ln.desc.render_layer, ln.sort_layer);
                ln.global_z = global_z_for_layer(ScRenderSpace::World, ln.desc.render_layer, ln.sort_layer, ln.local_z);
            }
            sync_screen_overlay_plane(true);
        } else {
            for (auto& ln : nodes_) ln.on_world_camera_plane = false;
        }
    }

    if (graphics_post_api_ && graphics_post_api_->register_renderer_recreated_callback && renderer_cb_token_ == 0) {
        uint64_t tok = 0;
        if (graphics_post_api_->register_renderer_recreated_callback(
                ctx_, &ScLayerRuntime::on_renderer_recreated_trampoline, this, &tok) == ARK_GRAPHICS_POST_OK) {
            renderer_cb_token_ = tok;
        }
    }

    bool any_attached = false;
    auto attach_native = [&](LayerNode& ln) {
        if (ln.native_handle.target_id != ARK_VISUAL_TARGET_NONE) {
            any_attached = true;
            return;
        }
        if (!visuals_api_ || !ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, attach_native_visual_target) ||
            !visuals_api_->attach_native_visual_target) {
            return;
        }
        uint64_t custom_parent_h = 0;
        if (ln.desc.is_clone && ln.parent_idx >= 0) {
            custom_parent_h = resolve_parent_handle_for_node(ln);
            if (custom_parent_h == 0) return; // Wait until authored parent attaches first.
        }
        uint32_t aflags = 0u;
        if (ln.desc.is_clone) {
            aflags |= ARK_VISUAL_TARGET_FLAG_CLONE;
        }
        if (ln.desc.native_target_id == ARK_VISUAL_TARGET_PAUSE_BUTTON) {
            aflags |= ARK_VISUAL_TARGET_FLAG_AUTHORS_PAUSE;
        } else if (ln.desc.native_target_id == ARK_VISUAL_TARGET_DARKEN) {
            aflags |= ARK_VISUAL_TARGET_FLAG_CREATE_FALLBACK;
        } else if (ln.desc.native_target_id == ARK_VISUAL_TARGET_VIDEO_BG) {
            aflags |= ARK_VISUAL_TARGET_FLAG_LAZY_BIND;
        }
        ArkNativeVisualTargetHandle h{};
        h.struct_size = static_cast<uint32_t>(sizeof(h));
        const auto st = visuals_api_->attach_native_visual_target(
            ctx_, ln.desc.native_target_id, ln.desc.native_target_name.c_str(), aflags, &h);
        if (st == ARK_GAMEPLAY_VISUALS_OK && h.target_id == static_cast<uint32_t>(ln.desc.native_target_id) &&
            (h.node_handle || (h.flags & ARK_VISUAL_TARGET_HANDLE_FLAG_DEFERRED_VIDEO))) {
            ln.native_handle = h;
            if (ln.desc.is_clone && h.node_handle != 0 && ui_api_ && ui_api_->raw_node_of) {
                void* raw_child = ui_api_->raw_node_of(h.node_handle);
                if (raw_child && ui_api_->inspect_node) {
                    ArkUiNodeInfo info{};
                    if (ui_api_->inspect_node(raw_child, &info)) {
                        if (std::fabs(info.scale_x) > 1e-5f) ln.clone_base_scale_x = info.scale_x;
                        if (std::fabs(info.scale_y) > 1e-5f) ln.clone_base_scale_y = info.scale_y;
                    }
                }
                if (custom_parent_h != 0 && ui_api_->reparent_node) {
                    if (void* raw_parent = ui_api_->raw_node_of(custom_parent_h);
                        raw_child && raw_parent && ui_api_->reparent_node(raw_child, raw_parent, ln.local_z)) {
                        ln.clone_reparented = true;
                        if (graphics_post_api_ &&
                            ARK_API_HAS_FIELD(graphics_post_api_, ArkGraphicsPostAPI, set_node_order) &&
                            graphics_post_api_->set_node_order) {
                            (void)graphics_post_api_->set_node_order(
                                ctx_, h.node_handle, ln.local_z, ln.global_z, ln.camera_mask);
                        }
                    }
                }
            }
            any_attached = true;
        }
    };

    // Attach authored canvas containers first so default-parented self nodes attach beneath them.
    for (int32_t canvas_idx : {world_canvas_entry_idx_, screen_canvas_entry_idx_, camera_canvas_entry_idx_}) {
        if (canvas_idx >= 0 && static_cast<size_t>(canvas_idx) < nodes_.size()) {
            attach_native(nodes_[static_cast<size_t>(canvas_idx)]);
        }
    }

    for (size_t idx : topo_order_) {
        LayerNode& ln = nodes_[idx];
        if (ln.self_handle || ln.native_handle.target_id != ARK_VISUAL_TARGET_NONE) {
            any_attached = true;
            continue;
        }
        if (ln.desc.kind == ScLayerNodeKind::NativeTarget) {
            attach_native(ln);
            continue;
        }

        if (ln.stream_leaf) {
            any_attached = true; // Intentionally dormant until the graph has been sampled.
        } else if (attach_self(ln)) {
            any_attached = true;
        }
    }

    pending_attachments_ = false;
    for (auto& ln : nodes_) {
        if (ln.stream_leaf || ln.self_handle || ln.native_handle.target_id != ARK_VISUAL_TARGET_NONE) continue;
        pending_attachments_ = true;
        if (!ln.attach_warning) {
            ln.attach_warning = true;
            diagnostics_.push_back({ln.graph_node_id, ln.desc.native_target_name.empty() ? ln.desc.asset_or_font :
                                   ln.desc.native_target_name, ScBlendDiagnosticCode::None,
                                   "Target, parent or resource unavailable; attachment pending"});
        }
    }
    // Allow next-frame recovery during scene construction. Missing optional
    // native targets must not trigger an unbounded attachment pass every frame.
    if (pending_attachments_) {
        retry_attachments_after_ = frame_number_ + (uint64_t{1} << std::min(attachment_failures_++, 6u));
    } else {
        attachment_failures_ = 0;
    }
    attached_ = any_attached || nodes_.empty();
    return attached_;
}

std::string ScLayerRuntime::resolve_sprite_asset_path(std::string_view raw_path,
                                                      std::string_view song_dir) {
    raw_path = trim_ws(raw_path);
    if (raw_path.empty()) return {};
    std::string norm(raw_path);
    std::replace(norm.begin(), norm.end(), '\\', '/');
    while (!norm.empty() && norm.front() == '/') norm.erase(norm.begin());
    if (norm.empty() || norm.find(':') != std::string::npos || norm.find('\0') != std::string::npos) {
        return {};
    }
    // Reject path traversal segments ("..")
    for (size_t pos = 0; pos < norm.size();) {
        const size_t slash = norm.find('/', pos);
        const std::string_view seg = (slash == std::string::npos)
                                         ? std::string_view(norm).substr(pos)
                                         : std::string_view(norm).substr(pos, slash - pos);
        if (seg == "..") return {};
        if (slash == std::string::npos) break;
        pos = slash + 1u;
    }
    if (song_dir.empty()) return norm;

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path base(std::u8string_view(reinterpret_cast<const char8_t*>(song_dir.data()), song_dir.size()));
    auto try_candidate = [&](const std::string& rel) -> std::optional<std::string> {
        const fs::path full = base / fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(rel.data()), rel.size()));
        if (fs::is_regular_file(full, ec) && !ec) {
            const auto u8 = full.generic_u8string();
            return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
        }
        return std::nullopt;
    };

    const bool has_sc_prefix = norm.starts_with("Scenecontrol/") || norm.starts_with("scenecontrol/");
    const std::string sc_rel = has_sc_prefix ? norm : ("Scenecontrol/" + norm);

    // 1. Exact path (covers extensionless Ace-Test files like Scenecontrol/EGDINNE)
    if (auto p = try_candidate(norm)) return *p;
    if (!has_sc_prefix) {
        if (auto p = try_candidate(sc_rel)) return *p;
    }
    // 2. Implicit image extension fallbacks for extensionless sprite declarations
    const size_t last_slash = norm.rfind('/');
    const size_t last_dot = norm.rfind('.');
    const bool has_ext = (last_dot != std::string::npos) &&
                         (last_slash == std::string::npos || last_dot > last_slash);
    if (!has_ext) {
        static constexpr std::string_view kExts[] = {".png", ".jpg", ".jpeg"};
        for (std::string_view ext : kExts) {
            if (auto p = try_candidate(norm + std::string(ext))) return *p;
            if (!has_sc_prefix) {
                if (auto p = try_candidate(sc_rel + std::string(ext))) return *p;
            }
        }
    }
    return norm;
}

void ScLayerRuntime::set_pause_menu_suspended(bool paused) noexcept {
    pause_suspended_ = paused;
    if (ctx_ && visuals_api_ &&
        ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, set_pause_menu_suspended) &&
        visuals_api_->set_pause_menu_suspended) {
        (void)visuals_api_->set_pause_menu_suspended(ctx_, paused);
    }
}

bool ScLayerRuntime::update_layer_order(LayerNode& node, const ark_scenecontrol::ScGraph& graph, bool force) {
    if (!node.has_layer) return true;
    const auto layer_name = graph.text_value(node.layer_refs[0]);
    const auto layer = layer_name.empty() ? node.desc.initial_layer : parse_sc_sort_layer(layer_name);
    const auto sort = static_cast<int32_t>(std::clamp(graph.number_value_or(node.layer_refs[1], 0.0f),
                                                       -32768.0f, 32767.0f));
    int32_t effective_sort = sort;
    if (node.clone_reparented && node.parent_idx >= 0) {
        const LayerNode& p = nodes_[static_cast<size_t>(node.parent_idx)];
        if (p.desc.kind != ScLayerNodeKind::NativeTarget && layer == p.sort_layer && effective_sort == p.local_z) {
            effective_sort = std::min<int32_t>(32767, p.local_z + 1);
        }
    }
    if (!force && layer == node.sort_layer && effective_sort == node.local_z) return true;
    // TrackBase has its own ordered negative queues for road (-1000007), dividers (-1000006),
    // judgement lines and notes on USER2. For Scene.track and its clones, map sort order into
    // exact IEEE-754 ULP steps around -1000007.0f while preserving the native USER2 camera mask.
    if (!node.clone_reparented && node.desc.native_target_id == ARK_VISUAL_TARGET_TRACK) {
        node.sort_layer = layer;
        node.local_z = effective_sort;
        node.global_z = track_global_z_for_layer(layer, effective_sort);
        return true;
    }
    if (!node.clone_reparented && is_track_target_id(node.desc.native_target_id)) {
        node.sort_layer = layer;
        node.local_z = effective_sort;
        return true;
    }
    const ScRenderSpace eff_space = node.on_world_camera_plane ? ScRenderSpace::World : node.desc.render_space;
    const float z = global_z_for_layer(eff_space, node.desc.render_layer, layer, effective_sort);
    const auto mask = camera_mask_for_layer(eff_space, node.desc.render_layer, layer);
    uint64_t handle = node.self_handle ? node.self_handle : node.native_handle.node_handle;
    if (!handle && node.desc.native_target_id == ARK_VISUAL_TARGET_VIDEO_BG &&
        visuals_api_ && ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, resolve_native_visual_target) &&
        visuals_api_->resolve_native_visual_target) {
        // Deferred video token holds node_handle == 0 in this runtime; resolve the live node.
        ArkNativeVisualTargetHandle vh{};
        vh.struct_size = static_cast<uint32_t>(sizeof(vh));
        if (visuals_api_->resolve_native_visual_target(ctx_, ARK_VISUAL_TARGET_VIDEO_BG, "videobg", &vh) ==
            ARK_GAMEPLAY_VISUALS_OK) {
            handle = vh.node_handle;
        }
    }
    const bool supported = graphics_post_api_ &&
                           ARK_API_HAS_FIELD(graphics_post_api_, ArkGraphicsPostAPI, set_node_order) &&
                           graphics_post_api_->set_node_order;
    if (handle && supported &&
        graphics_post_api_->set_node_order(ctx_, handle, effective_sort, z, mask) != ARK_GRAPHICS_POST_OK) {
        if (!node.order_warning) {
            diagnostics_.push_back({node.graph_node_id, node.desc.native_target_name,
                                    ScBlendDiagnosticCode::None, "Layer order write failed; retrying"});
            node.order_warning = true;
        }
        return false;
    }
    if (handle && !supported && (layer != node.sort_layer || effective_sort != node.local_z)) {
        // The original public table only exposes global Z for self-created nodes.
        if (node.self_handle && graphics_post_api_ && graphics_post_api_->set_node_global_z &&
            graphics_post_api_->set_node_global_z(ctx_, handle, z) != ARK_GRAPHICS_POST_OK) return false;
        if (!node.order_warning) {
            diagnostics_.push_back({node.graph_node_id, node.desc.native_target_name,
                                    ScBlendDiagnosticCode::None, "Host lacks dynamic camera mask/order support"});
            node.order_warning = true;
        }
    }
    if (node.self_handle && z != node.global_z && sc_blend_mode_reads_destination(node.desc.blend_mode)) {
        const auto revised = resolve_blend_plan(node.desc.blend_mode, cached_post_caps_, z, tier2_draws_disjoint_);
        if (revised.strategy != node.blend_plan.strategy) {
            node.blend_plan = revised;
            if (graphics_post_api_ &&
                ARK_API_HAS_FIELD(graphics_post_api_, ArkGraphicsPostAPI, set_node_grab_pass_enabled) &&
                graphics_post_api_->set_node_grab_pass_enabled) {
                (void)graphics_post_api_->set_node_grab_pass_enabled(ctx_, handle, false);
            }
            apply_blend_material_with_fallback(node);
            node.has_uv_applied = false;
        }
    }
    node.sort_layer = layer;
    node.local_z = effective_sort;
    node.global_z = z;
    node.camera_mask = mask;
    return true;
}

void ScLayerRuntime::apply_track_skin_if_needed(LayerNode& node) {
    const auto h = node.native_handle.node_handle;
    if (node.track_skin.empty() || node.track_skin_applied || !h) return;
    ArkUiNodeInfo before{};
    bool have_before = false;
    void* raw = (ui_api_ && ui_api_->raw_node_of) ? ui_api_->raw_node_of(h) : nullptr;
    ArkQuadVertex3D quad[4]{};
    const bool have_quad = raw && media_api_ && media_api_->get_sprite_quad_vertices &&
                           media_api_->set_sprite_quad_vertices && media_api_->get_sprite_quad_vertices(raw, quad);
    if (raw && ui_api_->inspect_node && ui_api_->inspect_node(raw, &before) &&
        before.width > 0.0f && before.height > 0.0f) {
        have_before = true;
    }
    if (!ui_api_ || !ui_api_->set_handle_sprite_texture ||
        !ui_api_->set_handle_sprite_texture(h, node.track_skin.c_str())) {
        diagnostics_.push_back({node.graph_node_id, node.track_skin, ScBlendDiagnosticCode::None,
                                "Track skin unavailable; preserving cloned texture"});
    } else if (have_before) {
        ArkUiNodeInfo after{};
        if (ui_api_->inspect_node(raw, &after) && after.width > 0.0f && after.height > 0.0f) {
            // A road is much longer than one tile. setTexture resets the UV
            // range to [0,1]. Keep the native number of repeats, independent
            // of the replacement texture's pixel size and the scale below.
            ArkQuadVertex3D replacement[4]{};
            if (have_quad && media_api_->get_sprite_quad_vertices(raw, replacement)) {
                for (size_t i = 0; i < 4; ++i) {
                    replacement[i].u = quad[i].u;
                    replacement[i].v = quad[i].v;
                }
                (void)media_api_->set_sprite_quad_vertices(raw, replacement);
            }
            node.track_skin_scale_x = before.width / after.width;
            node.track_skin_scale_y = before.height / after.height;
            node.track_skin_base_scale_x = (before.scale_x != 0.0f) ? before.scale_x : 1.0f;
            node.track_skin_base_scale_y = (before.scale_y != 0.0f) ? before.scale_y : 1.0f;
        }
    }
    // An unknown skin uses the original texture, never a white fallback.
    node.track_skin_applied = true;
}

bool ScLayerRuntime::update_track_material(LayerNode& node, const ark_scenecontrol::ScGraph& graph) {
    // ArcCreate Track.mat uses 3.5% margins and four equally wide lanes.
    static constexpr const char* fragment = R"glsl(
#ifdef GL_ES
precision mediump float;
varying lowp vec4 v_fragmentColor;
varying mediump vec2 v_texCoord;
#else
varying vec4 v_fragmentColor;
varying vec2 v_texCoord;
#endif
uniform vec4 u_scEdges;
uniform vec4 u_scLanes;
uniform vec4 u_arkUvTransform;
void main() {
    vec2 uv = vec2(v_texCoord.x, 1.0 - v_texCoord.y);
    uv = fract((uv + u_arkUvTransform.xy) * u_arkUvTransform.zw);
    uv.y = 1.0 - uv.y;
    float x = uv.x;
    float a = x <= 0.035 ? u_scEdges.x : x <= 0.2675 ? u_scLanes.x :
              x <= 0.5 ? u_scLanes.y : x <= 0.7325 ? u_scLanes.z :
              x <= 0.965 ? u_scLanes.w : u_scEdges.y;
    vec4 color = texture2D(CC_Texture0, uv) * v_fragmentColor;
    gl_FragColor = vec4(color.rgb * mix(1.0, a, u_scEdges.z), color.a * a);
}
)glsl";
    const auto h = node.native_handle.node_handle;
    apply_track_skin_if_needed(node);
    const auto* api = graphics_post_api_;
    if (!h || !api || !api->compile_custom_program || !api->apply_program_to_handle ||
        !api->set_handle_uniform_vec4) return false;
    if (!node.track_material_bound) {
        const auto* key = node.track_program.c_str();
        if (api->compile_custom_program(ctx_, key, nullptr, fragment) != ARK_GRAPHICS_POST_OK ||
            api->apply_program_to_handle(ctx_, h, key) != ARK_GRAPHICS_POST_OK) return false;
        node.track_material_bound = true;
    }
    auto alpha = [&](size_t k) {
        return std::clamp(graph.number_value_or(node.track_refs[k], 255.0f) / 255.0f, 0.0f, 1.0f);
    };
    auto uv = [&](size_t k) { return graph.number_value_or(node.tex_refs[k], k < 2 ? 0.0f : 1.0f); };
    // The road's V starts at the far end, opposite to Unity's Y. Keep the
    // fractional phase on the CPU to avoid mediump jitter in long songs.
    return api->set_handle_uniform_vec4(ctx_, h, "u_arkUvTransform",
                                        std::fmod(uv(0), 1.0f), -std::fmod(uv(1), 1.0f), uv(2), uv(3)) ==
               ARK_GRAPHICS_POST_OK &&
           api->set_handle_uniform_vec4(ctx_, h, "u_scEdges", alpha(0), alpha(1),
                                        (node.native_handle.flags & ARK_VISUAL_TARGET_HANDLE_FLAG_PREMULTIPLIED) ?
                                        1.0f : 0.0f, 0.0f) == ARK_GRAPHICS_POST_OK &&
           api->set_handle_uniform_vec4(ctx_, h, "u_scLanes", alpha(2), alpha(3), alpha(4), alpha(5)) ==
               ARK_GRAPHICS_POST_OK;
}

const char* ScLayerRuntime::select_font(const LayerNode& node, ArkRichTextDesc& rdesc) const {
    const std::string& font = !node.custom_font.empty() ? node.custom_font : node.desc.asset_or_font;
    const char* bold_face = nullptr;
    if (font == "Saira Regular" || font == "Saira-Regular" || font == "Saira" || font == "Saira-Regular SDF") {
        rdesc.font_vfs_path = regular_font_.c_str();
        bold_face = medium_font_.c_str();
    } else if (font == "Saira Medium" || font == "Saira-Medium" || font == "Saira-Medium SDF") {
        rdesc.font_vfs_path = medium_font_.c_str();
    } else if (font == "Source Code Pro" || font == "SourceCodePro-Regular SDF") {
        rdesc.font_vfs_path = mono_font_.c_str();
    } else if (font == "LiberationSans" || font == "LiberationSans SDF") {
        rdesc.font_vfs_path = liberation_font_.c_str();
    } else if (font.ends_with(".ttf") || font.ends_with(".otf")) {
        rdesc.font_vfs_path = font.c_str();
    } else {
        rdesc.font_vfs_path = default_font_.c_str();
        bold_face = bold_font_.c_str();
    }
    return bold_face;
}

void ScLayerRuntime::release_text(LayerNode& node) noexcept {
    if (!graphics_post_api_) return;
    node.text_layout.release(ctx_, *graphics_post_api_);
    if (node.native_text_root && graphics_post_api_->destroy_node)
        (void)graphics_post_api_->destroy_node(ctx_, node.native_text_root);
    node.native_text_root = 0;
    node.native_text_active = false;
}

// Native HUD labels are Cocos widgets. A child of the widget inherits its
// animation, anchor and parent changes without copying the HUD transform.
bool ScLayerRuntime::draw_native_text(LayerNode& node, const ark_scenecontrol::ScGraph& graph,
                                      std::string_view text, uint32_t rgba) {
    const auto* gfx = graphics_post_api_;
    const auto* ui = ui_api_;
    const auto parent = node.native_handle.node_handle;
    if (!gfx || gfx->api_version < 0x00010003u || !gfx->create_textured_sprite ||
        !gfx->destroy_node || !ui || !ui->set_handle_visible || !ui->set_handle_position ||
        !ui->raw_node_of || !ui->inspect_node || !parent ||
        (cached_post_caps_ & ARK_GRAPHICS_POST_CAP_TEXT_RASTER)) return false;

    ArkUiNodeInfo info{};
    void* raw = ui->raw_node_of(parent);
    if (!raw || !ui->inspect_node(raw, &info)) return false;
    auto& root = node.native_text_root;
    if (!root) {
        ArkSpriteCreateDesc sd{};
        sd.struct_size = sizeof(sd);
        sd.flags = ARK_SPRITE_CREATE_CONTAINER | ARK_SPRITE_CREATE_CASCADE_OPACITY;
        sd.camera_mask = node.camera_mask;
        sd.global_z = node.global_z;
        sd.pivot_x = info.anchor_x;
        sd.pivot_y = info.anchor_y;
        if (gfx->create_textured_sprite(ctx_, parent, nullptr, &sd, &root) != ARK_GRAPHICS_POST_OK || !root)
            return false;
        node.native_content_w = info.width;
        node.native_content_h = info.height;
    }
    // The native widget is already under the HUD scale. Match the original
    // line box once and apply authored font-size changes in local units.
    const float line_height = node.desc.asset_or_font.starts_with("Saira") ? 1.574f : 1.362f;
    const float units = node.native_content_h > 1.0f
        ? node.native_content_h / (line_height * node.desc.default_font_size) : 1.0f;
    ArkRichTextDesc d{};
    d.struct_size = sizeof(d);
    d.text_utf8 = text.data();
    d.text_len = text.size();
    d.text_revision = graph.text_revision(node.text_refs[2]);
    d.font_size = std::clamp(units * graph.number_value_or(node.text_refs[0], node.desc.default_font_size), 4.0f, 256.0f);
    d.line_spacing = graph.number_value_or(node.text_refs[1], 0.0f);
    d.max_width = std::max(node.native_content_w, d.font_size);
    d.max_height = std::max(node.native_content_h, d.font_size);
    d.max_chars = 1024;
    d.base_rgba = rgba;
    d.h_align = info.anchor_x <= 0.25f ? ARK_RICH_TEXT_ALIGN_LEFT :
                info.anchor_x >= 0.75f ? ARK_RICH_TEXT_ALIGN_RIGHT : ARK_RICH_TEXT_ALIGN_CENTER;
    d.v_align = info.anchor_y <= 0.25f ? ARK_RICH_TEXT_VALIGN_BOTTOM :
                info.anchor_y >= 0.75f ? ARK_RICH_TEXT_VALIGN_TOP : ARK_RICH_TEXT_VALIGN_MIDDLE;
    const char* bold_face = select_font(node, d);
    return node.text_layout.draw(ctx_, *gfx, *ui, root, d, units, node.global_z, node.camera_mask, bold_face)
        && ui->set_handle_visible(root, true);
}

void ScLayerRuntime::apply_native_node_frame(LayerNode& node,
                                             const ark_scenecontrol::ScGraph& graph,
                                             bool force) noexcept {
    if (!visuals_api_ || !ctx_ || node.native_handle.target_id == ARK_VISUAL_TARGET_NONE) return;
    if (!ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, apply_native_target_state) ||
        !visuals_api_->apply_native_target_state) {
        return;
    }

    const uint64_t act_rev =
        (node.active_ref != ark_scenecontrol::kInvalidNode) ? graph.node_revision(node.active_ref) : 0ULL;
    const uint64_t pos_rev = node.has_pos ? combine_revs(graph, node.pos_refs, 9) : 0ULL;
    const uint64_t col_rev = node.has_color ? combine_revs(graph, node.color_refs, 7) : 0ULL;
    const uint64_t lyr_rev = node.has_layer ? combine_revs(graph, node.layer_refs, 3) : 0ULL;
    const uint64_t track_rev = node.has_track ? combine_revs(graph, node.track_refs, 6) : 0ULL;
    const uint64_t tex_rev = node.has_track && node.has_texture ? combine_revs(graph, node.tex_refs, 4) : 0ULL;
    const uint64_t metrics_rev = node.has_text ? combine_revs(graph, node.text_refs, 2) : 0ULL;
    const uint64_t txt_rev = (node.has_text && node.text_refs[2] != ark_scenecontrol::kInvalidNode)
                                 ? graph.text_revision(node.text_refs[2])
                                 : 0ULL;

    const bool parent_active = (node.parent_idx < 0) || nodes_[static_cast<size_t>(node.parent_idx)].active;
    const bool changed = force || !node.state_pushed ||
                         parent_active != node.last_parent_active ||
                         node.last_viewport != viewport_revision_ ||
                         track_rev != node.last_track_rev || tex_rev != node.last_tex_rev ||
                         act_rev != node.last_active_rev ||
                         pos_rev != node.last_pos_rev ||
                         col_rev != node.last_color_rev ||
                         lyr_rev != node.last_layer_rev ||
                         metrics_rev != node.last_text_metrics_rev || txt_rev != node.last_text_rev;
    // UILayer animates its own label on every hit, including when the authored
    // channel is constant. Reapply only the properties owned by this controller.
    const bool combo_color = node.desc.native_target_id == ARK_VISUAL_TARGET_COMBO_LABEL && node.has_color;
    if (!changed && !combo_color) return;

    // Swap any custom cloned track skin before building ArkNativeTargetState so
    // resolution-compensation scale is stored in GameplayVisualsService and survives
    // subsequent reproject_track_targets() passes.
    apply_track_skin_if_needed(node);

    ArkNativeTargetState st{};
    st.struct_size = static_cast<uint32_t>(sizeof(st));

    const bool active = parent_active &&
                        ((node.active_ref == ark_scenecontrol::kInvalidNode) ||
                         (graph.number_value_or(node.active_ref, 1.0f) >= 0.5f));
    const bool reactivated = node.state_pushed && !node.active && active;
    node.active = active;
    node.last_parent_active = parent_active;
    st.state_mask |= ARK_VISUAL_TARGET_STATE_VISIBLE;
    st.visible = active ? 1u : 0u;

    if (node.has_pos && node.desc.native_target_id == ARK_VISUAL_TARGET_BEATLINES) {
        st.scale_x = graph.number_value_or(node.pos_refs[6], 1.0f) * node.track_skin_scale_x;
        st.state_mask |= ARK_VISUAL_TARGET_STATE_SCALE_X;
    } else if (node.has_pos) {
        NativeRestPose rest{};
        if (node.clone_reparented) {
            // Cloned native target reparented under an authored SceneControl parent (e.g.
            // $critline1 / $divline12 under TrackPentiment.png): express position/rotation in
            // the parent's local coordinate frame and normalize scale against the prefab's world rest scale.
            const float tx = graph.number_value_or(node.pos_refs[0], 0.0f);
            const float ty = graph.number_value_or(node.pos_refs[1], 0.0f);
            const float tz = graph.number_value_or(node.pos_refs[2], 0.0f);
            const float rx = graph.number_value_or(node.pos_refs[3], 0.0f);
            const float ry = graph.number_value_or(node.pos_refs[4], 0.0f);
            const float rz = graph.number_value_or(node.pos_refs[5], 0.0f);
            const float sx = graph.number_value_or(node.pos_refs[6], 1.0f);
            const float sy = graph.number_value_or(node.pos_refs[7], 1.0f);
            const float sz = graph.number_value_or(node.pos_refs[8], 1.0f);

            float rest_sx = 1.0f, rest_sy = 1.0f, rest_sz = 1.0f;
            if (native_rest_pose(node.desc.native_target_id, rest)) {
                const bool is_divline = node.desc.native_target_id >= ARK_VISUAL_TARGET_DIVLINE_01 &&
                                        node.desc.native_target_id <= ARK_VISUAL_TARGET_DIVLINE_45;
                // In Unity, stock divlines sit under Track (scaleX=1.7896), so world rest scaleX = 0.5587685 * 1.7896 = 1.0.
                rest_sx = is_divline ? 1.0f : (std::fabs(rest.v[6]) > 1e-4f ? rest.v[6] : 1.0f);
                rest_sy = std::fabs(rest.v[7]) > 1e-4f ? rest.v[7] : 1.0f;
                rest_sz = std::fabs(rest.v[8]) > 1e-4f ? rest.v[8] : 1.0f;
            }
            const float eff_sx = node.clone_base_scale_x * (sx / rest_sx) * node.track_skin_scale_x;
            const float eff_sy = node.clone_base_scale_y * (sy / rest_sy) * node.track_skin_scale_y;
            const float eff_sz = sz / rest_sz;

            if (node.desc.render_space == ScRenderSpace::World) {
                ScWorldTransformResult world{};
                resolve_world_space_transform(tx, ty, tz, rx, ry, rz, eff_sx, eff_sy, eff_sz, world, node.world_canvas_axes);
                const LayerNode* parent =
                    (node.parent_idx >= 0) ? &nodes_[static_cast<size_t>(node.parent_idx)] : nullptr;
                if (parent &&
                    (parent->desc.kind == ScLayerNodeKind::SelfSprite ||
                     parent->desc.kind == ScLayerNodeKind::SelfImage)) {
                    world.pos_x += parent->native_content_w * parent->desc.pivot_x;
                    world.pos_y += parent->native_content_h * parent->desc.pivot_y;
                }
                st.pos_x = world.pos_x;
                st.pos_y = world.pos_y;
                st.pos_z = world.pos_z;
                st.rot_x = world.rot_x;
                st.rot_y = world.rot_y;
                st.rot_z = world.rot_z;
                st.scale_x = world.scale_x;
                st.scale_y = world.scale_y;
                st.scale_z = world.scale_z;
            } else {
                const float scale = compute_canvas_scale(viewport_);
                st.pos_x = tx * scale;
                st.pos_y = ty * scale;
                st.pos_z = tz * scale;
                st.rot_x = rx;
                st.rot_y = ry;
                st.rot_z = rz;
                st.scale_x = eff_sx;
                st.scale_y = eff_sy;
                st.scale_z = eff_sz;
            }
            st.state_mask |= ARK_VISUAL_TARGET_STATE_POS_X | ARK_VISUAL_TARGET_STATE_POS_Y |
                             ARK_VISUAL_TARGET_STATE_POS_Z | ARK_VISUAL_TARGET_STATE_ROT_X |
                             ARK_VISUAL_TARGET_STATE_ROT_Y | ARK_VISUAL_TARGET_STATE_ROT_Z |
                             ARK_VISUAL_TARGET_STATE_SCALE_X | ARK_VISUAL_TARGET_STATE_SCALE_Y |
                             ARK_VISUAL_TARGET_STATE_SCALE_Z;
        } else if (!node.desc.is_clone && native_rest_pose(node.desc.native_target_id, rest)) {
            // C# position channels are absolute ACE local values whose defaults are the
            // prefab rest pose. Apply deltas and scale ratios to the native baseline.
            float vals[9];
            for (int k = 0; k < 9; ++k) {
                vals[k] = graph.number_value_or(node.pos_refs[k], rest.v[k]);
            }
            auto changed_axis = [&](int k) { return std::fabs(vals[k] - rest.v[k]) > 1e-4f; };
            st.state_mask |= ARK_VISUAL_TARGET_STATE_POSE_DELTA;
            if (rest.hud) {
                const float hud_units = compute_hud_scale(viewport_);
                const float pu = hud_units * rest.parent_scale;
                st.pos_x = (vals[0] - rest.v[0]) * pu;
                st.pos_y = (vals[1] - rest.v[1]) * pu;
                st.pos_z = (vals[2] - rest.v[2]) * hud_units;
                if (changed_axis(0)) st.state_mask |= ARK_VISUAL_TARGET_STATE_POS_X;
                if (changed_axis(1)) st.state_mask |= ARK_VISUAL_TARGET_STATE_POS_Y;
                if (changed_axis(2)) st.state_mask |= ARK_VISUAL_TARGET_STATE_POS_Z;
            } else if (rest.screen_fixed) {
                const float units = (viewport_.design_width > 1.0f ? viewport_.design_width : 1280.0f) / 2048.0f;
                st.pos_x = (vals[0] - rest.v[0]) * units;
                st.pos_y = (vals[1] - rest.v[1]) * units;
                st.pos_z = (vals[2] - rest.v[2]) * units;
                if (changed_axis(0)) st.state_mask |= ARK_VISUAL_TARGET_STATE_POS_X;
                if (changed_axis(1)) st.state_mask |= ARK_VISUAL_TARGET_STATE_POS_Y;
                if (changed_axis(2)) st.state_mask |= ARK_VISUAL_TARGET_STATE_POS_Z;
            } else {
                const bool track_child = node.desc.native_target_id >= ARK_VISUAL_TARGET_DIVLINE_01 &&
                                         node.desc.native_target_id <= ARK_VISUAL_TARGET_CRITLINE_5;
                const float units = 100.0f;
                st.pos_x = track_child ? (vals[0] - rest.v[0]) * (-178.96f) : (vals[0] - rest.v[0]) * (-units);
                st.pos_y = track_child ? (vals[2] - rest.v[2]) * units : (vals[1] - rest.v[1]) * units;
                st.pos_z = track_child ? (vals[1] - rest.v[1]) * (-units) : (vals[2] - rest.v[2]) * units;
                if (changed_axis(0) || changed_axis(1) || changed_axis(2)) {
                    st.state_mask |= ARK_VISUAL_TARGET_STATE_POS_X | ARK_VISUAL_TARGET_STATE_POS_Y |
                                     ARK_VISUAL_TARGET_STATE_POS_Z;
                }
            }
            st.rot_x = vals[3] - rest.v[3];
            st.rot_y = vals[4] - rest.v[4];
            st.rot_z = vals[5] - rest.v[5];
            if (changed_axis(3)) st.state_mask |= ARK_VISUAL_TARGET_STATE_ROT_X;
            if (changed_axis(4)) st.state_mask |= ARK_VISUAL_TARGET_STATE_ROT_Y;
            if (changed_axis(5)) st.state_mask |= ARK_VISUAL_TARGET_STATE_ROT_Z;
            const float rsx = std::fabs(rest.v[6]) > 1e-4f ? rest.v[6] : 1.0f;
            const float rsy = std::fabs(rest.v[7]) > 1e-4f ? rest.v[7] : 1.0f;
            const float rsz = std::fabs(rest.v[8]) > 1e-4f ? rest.v[8] : 1.0f;
            st.scale_x = (vals[6] / rsx) * node.track_skin_scale_x;
            st.scale_y = (vals[7] / rsy) * node.track_skin_scale_y;
            st.scale_z = vals[8] / rsz;
            if (changed_axis(6) || std::fabs(node.track_skin_scale_x - 1.0f) > 1e-4f) {
                st.state_mask |= ARK_VISUAL_TARGET_STATE_SCALE_X;
            }
            if (changed_axis(7) || std::fabs(node.track_skin_scale_y - 1.0f) > 1e-4f) {
                st.state_mask |= ARK_VISUAL_TARGET_STATE_SCALE_Y;
            }
            if (changed_axis(8)) st.state_mask |= ARK_VISUAL_TARGET_STATE_SCALE_Z;
        } else {
            // Non-prefab native targets without a fixed rest pose: canvas-relative offsets.
            st.pos_x = graph.number_value_or(node.pos_refs[0], 0.0f);
            st.pos_y = graph.number_value_or(node.pos_refs[1], 0.0f);
            st.pos_z = graph.number_value_or(node.pos_refs[2], 0.0f);
            st.rot_x = graph.number_value_or(node.pos_refs[3], 0.0f);
            st.rot_y = graph.number_value_or(node.pos_refs[4], 0.0f);
            st.rot_z = graph.number_value_or(node.pos_refs[5], 0.0f);
            st.scale_x = graph.number_value_or(node.pos_refs[6], 1.0f) * node.track_skin_scale_x;
            st.scale_y = graph.number_value_or(node.pos_refs[7], 1.0f) * node.track_skin_scale_y;
            st.scale_z = graph.number_value_or(node.pos_refs[8], 1.0f);
            if (node.desc.render_space == ScRenderSpace::World) {
                ScWorldTransformResult world{};
                resolve_world_space_transform(st.pos_x, st.pos_y, st.pos_z, st.rot_x, st.rot_y, st.rot_z,
                                              st.scale_x, st.scale_y, st.scale_z, world, node.world_canvas_axes);
                st.pos_x = world.pos_x;
                st.pos_y = world.pos_y;
                st.pos_z = world.pos_z;
                st.rot_x = world.rot_x;
                st.rot_y = world.rot_y;
                st.rot_z = world.rot_z;
            } else {
                const float scale = compute_canvas_scale(viewport_);
                st.pos_x *= scale;
                st.pos_y *= scale;
                st.pos_z *= scale;
                st.state_mask |= ARK_VISUAL_TARGET_STATE_ANCHORED_OFFSET;
            }
            st.state_mask |= ARK_VISUAL_TARGET_STATE_POS_X | ARK_VISUAL_TARGET_STATE_POS_Y |
                             ARK_VISUAL_TARGET_STATE_POS_Z | ARK_VISUAL_TARGET_STATE_ROT_X |
                             ARK_VISUAL_TARGET_STATE_ROT_Y | ARK_VISUAL_TARGET_STATE_ROT_Z |
                             ARK_VISUAL_TARGET_STATE_SCALE_X | ARK_VISUAL_TARGET_STATE_SCALE_Y |
                             ARK_VISUAL_TARGET_STATE_SCALE_Z;
        }
    } else if (std::fabs(node.track_skin_scale_x - 1.0f) > 1e-4f ||
               std::fabs(node.track_skin_scale_y - 1.0f) > 1e-4f) {
        st.scale_x = node.track_skin_base_scale_x * node.track_skin_scale_x;
        st.scale_y = node.track_skin_base_scale_y * node.track_skin_scale_y;
        st.state_mask |= ARK_VISUAL_TARGET_STATE_SCALE_X | ARK_VISUAL_TARGET_STATE_SCALE_Y;
    }

    st.color_rgba = 0xFFFFFFFFu;
    float resolved_rgba[4]{1.0f, 1.0f, 1.0f, 1.0f};
    if (node.has_color) {
        const float r = graph.number_value_or(node.color_refs[0], 255.0f);
        const float g = graph.number_value_or(node.color_refs[1], 255.0f);
        const float b = graph.number_value_or(node.color_refs[2], 255.0f);
        const float a = graph.number_value_or(node.color_refs[3], 255.0f);
        const float h = graph.number_value_or(node.color_refs[4], 0.0f);
        const float s = graph.number_value_or(node.color_refs[5], 0.0f);
        const float v = graph.number_value_or(node.color_refs[6], 0.0f);
        synthesize_arccreate_rgba_hsv(r, g, b, a, h, s, v, resolved_rgba, nullptr);
        st.color_rgba = pack_rgba(resolved_rgba[0], resolved_rgba[1], resolved_rgba[2], resolved_rgba[3]);
        st.state_mask |= ARK_VISUAL_TARGET_STATE_COLOR | ARK_VISUAL_TARGET_STATE_OPACITY;
        node.last_text_rgba = st.color_rgba;
    }

    if (node.has_layer) {
        // Never clobber Color.colorA on SpriteController targets (track/videobg/darken/etc.)
        // when Layer is enabled only to control sort order.
        if (!update_layer_order(node, graph, force || !node.state_pushed)) {
            node.state_pushed = false;
            return;
        }
        // SpriteController.UpdateLayer changes ordering only. Alpha belongs to CanvasGroup.
        if (node.desc.native_target_id == ARK_VISUAL_TARGET_WORLD_CANVAS ||
            node.desc.native_target_id == ARK_VISUAL_TARGET_SCREEN_CANVAS ||
            node.desc.native_target_id == ARK_VISUAL_TARGET_CAMERA_CANVAS ||
            node.desc.native_target_id == ARK_VISUAL_TARGET_HUD) {
            resolved_rgba[3] *= std::clamp(graph.number_value_or(node.layer_refs[2], 255.0f) / 255.0f, 0.0f, 1.0f);
            st.state_mask |= ARK_VISUAL_TARGET_STATE_OPACITY;
        }
        const uint8_t a8 = static_cast<uint8_t>(std::clamp(std::lround(resolved_rgba[3] * 255.0f), 0L, 255L));
        st.color_rgba = (st.color_rgba & 0xFFFFFF00u) | static_cast<uint32_t>(a8);
        st.local_z = node.local_z;
        st.global_z = node.global_z;
        if (!node.clone_reparented && node.desc.native_target_id == ARK_VISUAL_TARGET_TRACK) {
            st.state_mask |= ARK_VISUAL_TARGET_STATE_GLOBAL_Z;
        } else if (node.clone_reparented || !is_track_target_id(node.desc.native_target_id)) {
            st.state_mask |= ARK_VISUAL_TARGET_STATE_LOCAL_Z | ARK_VISUAL_TARGET_STATE_GLOBAL_Z;
        }
        node.last_text_rgba = st.color_rgba;
    } else if (node.clone_reparented) {
        st.local_z = node.local_z;
        st.global_z = node.global_z;
        st.state_mask |= ARK_VISUAL_TARGET_STATE_LOCAL_Z | ARK_VISUAL_TARGET_STATE_GLOBAL_Z;
    }
    const bool text_dirty = node.has_text && node.text_refs[2] != ark_scenecontrol::kInvalidNode &&
        (!node.text_initialized || txt_rev != node.last_text_rev ||
         (node.native_text_root && (force || metrics_rev != node.last_text_metrics_rev || col_rev != node.last_color_rev ||
                                    lyr_rev != node.last_layer_rev || node.last_viewport != viewport_revision_)));
    if (text_dirty) {
        const auto raw = graph.text_value(node.text_refs[2]);
        bool rendered = false;
        if (raw.find('<') != std::string_view::npos) {
            auto& doc = node.text_layout.document;
            ScRichTextParseOptions opt{};
            opt.max_codepoints = 1024;
            if (parse_tmp_rich_text(raw, opt, doc) && doc.has_markup) {
                rendered = draw_native_text(node, graph, raw, st.color_rgba);
                // Old hosts and exhausted node budgets still get readable text.
                st.text_utf8 = rendered ? "" : doc.plain_utf8.c_str();
            }
        }
        if (!st.text_utf8) {
            (void)decode_tmp_layout_tags_into(raw, text_scratch_.data(), text_scratch_.size(), 0u, nullptr);
            st.text_utf8 = text_scratch_.data();
        }
        if (node.native_text_root && !rendered) ui_api_->set_handle_visible(node.native_text_root, false);
        node.native_text_active = rendered;
        st.state_mask |= ARK_VISUAL_TARGET_STATE_TEXT;
    }

    if (combo_color && !node.desc.is_clone) {
        // Loss animates the stock label downwards and hides it. Forcing it
        // visible between hits replays that animation on a stale count.
        // Let UILayer decide when there is a real count to display.
        if (active && !reactivated) st.state_mask &= ~ARK_VISUAL_TARGET_STATE_VISIBLE;
        if (!node.has_pos) {
            st.state_mask |= ARK_VISUAL_TARGET_STATE_POS_Y | ARK_VISUAL_TARGET_STATE_ANCHORED_OFFSET;
            st.pos_y = 0.0f;
        }
        if (!changed && (st.color_rgba & 0xffu) == 255u) {
            st.state_mask &= ~(ARK_VISUAL_TARGET_STATE_COLOR | ARK_VISUAL_TARGET_STATE_OPACITY);
        }
    }
    if (node.desc.native_target_id == ARK_VISUAL_TARGET_VIDEO_BG &&
        (st.state_mask & ARK_VISUAL_TARGET_STATE_OPACITY) && (st.color_rgba & 0xffu) == 0) {
        st.visible = 0;
    }
    const auto status = visuals_api_->apply_native_target_state(ctx_, &node.native_handle, &st);
    if (status != ARK_GAMEPLAY_VISUALS_OK) {
        node.state_pushed = false;
        if (status == ARK_GAMEPLAY_VISUALS_NOT_FOUND || status == ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE) {
            release_text(node);
            node.native_handle = {};
            node.text_initialized = false;
            node.track_material_bound = false;
            node.track_skin_applied = false;
            node.track_skin_scale_x = 1.0f;
            node.track_skin_scale_y = 1.0f;
            node.track_skin_base_scale_x = 1.0f;
            node.track_skin_base_scale_y = 1.0f;
            pending_attachments_ = true;
        }
        return;
    }
    if (st.state_mask & ARK_VISUAL_TARGET_STATE_TEXT) {
        node.text_initialized = true;
        if (node.native_text_active) {
            // setString can resize its widget. Position after it has run.
            ArkUiNodeInfo info{};
            void* raw = ui_api_->raw_node_of(node.native_handle.node_handle);
            if (raw && ui_api_->inspect_node(raw, &info)) {
                ui_api_->set_handle_position(node.native_text_root, info.width * info.anchor_x,
                                             info.height * info.anchor_y);
            }
        }
    }
    node.last_text_metrics_rev = metrics_rev;
    if (node.has_track && (force || !node.state_pushed || track_rev != node.last_track_rev ||
                           tex_rev != node.last_tex_rev)) {
        if (!update_track_material(node, graph)) {
            if (!node.track_warning) {
                node.track_warning = true;
                diagnostics_.push_back({node.graph_node_id, "track", ScBlendDiagnosticCode::ProgramCompileOrAttachFailed,
                                        "Track program or uniforms unavailable; lane alpha not confirmed"});
            }
            node.state_pushed = false;
            return;
        }
        node.last_track_rev = track_rev;
        node.last_tex_rev = tex_rev;
    }

    node.last_viewport = viewport_revision_;
    node.state_pushed = true;
    node.last_active_rev = act_rev;
    node.last_pos_rev = pos_rev;
    node.last_color_rev = col_rev;
    node.last_layer_rev = lyr_rev;
    node.last_text_rev = txt_rev;
}

void ScLayerRuntime::apply_self_node_frame(LayerNode& node,
                                           const ark_scenecontrol::ScGraph& graph,
                                           const ScResolvedRect& parent_rect,
                                           bool force) noexcept {
    if (node.self_handle == 0) return;

    const bool parent_active = (node.parent_idx < 0) || nodes_[static_cast<size_t>(node.parent_idx)].active;
    const uint64_t act_rev =
        (node.active_ref != ark_scenecontrol::kInvalidNode) ? graph.node_revision(node.active_ref) : 0ULL;
    const uint64_t pos_rev = node.has_pos ? combine_revs(graph, node.pos_refs, 9) : 0ULL;
    const uint64_t col_rev = node.has_color ? combine_revs(graph, node.color_refs, 7) : 0ULL;
    const uint64_t rect_rev = node.has_rect ? combine_revs(graph, node.rect_refs, 8) : 0ULL;
    const uint64_t tex_rev = node.has_texture ? combine_revs(graph, node.tex_refs, 4) : 0ULL;
    const uint64_t lyr_rev = node.has_layer ? combine_revs(graph, node.layer_refs, 3) : 0ULL;

    const bool self_active = parent_active &&
                             ((node.active_ref == ark_scenecontrol::kInvalidNode) ||
                              (graph.number_value_or(node.active_ref, 1.0f) >= 0.5f));
    const bool active_changed = force || !node.state_pushed || (self_active != node.active) ||
                                (act_rev != node.last_active_rev);
    node.active = self_active;
    node.last_active_rev = act_rev;

    if (active_changed && ui_api_ && ui_api_->set_handle_visible) {
        (void)ui_api_->set_handle_visible(node.self_handle, self_active);
    }
    if (!self_active) {
        node.state_pushed = true;
        return;
    }

    const auto previous_camera = node.camera_mask;
    if ((active_changed || lyr_rev != node.last_layer_rev) &&
        !update_layer_order(node, graph, active_changed)) {
        node.state_pushed = false;
        return;
    }

    // 1. Transform + RectTransform resolution
    const auto* parent = node.parent_idx >= 0 ? &nodes_[static_cast<size_t>(node.parent_idx)] : nullptr;
    const auto target = parent ? parent->desc.native_target_id : ARK_VISUAL_TARGET_NONE;
    uint64_t parent_layout = parent ? parent->layout_revision : 0;
    const ArkScreenRect2D* jacket = nullptr;
    const ArkCameraPlane* plane = nullptr;
    if ((target == ARK_VISUAL_TARGET_JACKET || target == ARK_VISUAL_TARGET_JACKET_BG) &&
        visuals_api_ && ctx_ && ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, get_native_target_screen_rect) &&
        visuals_api_->get_native_target_screen_rect) {
        auto& cache = jackets_[target == ARK_VISUAL_TARGET_JACKET ? 0 : 1];
        if (!cache.queried) {
            ArkScreenRect2D rect{};
            const bool ok = visuals_api_->get_native_target_screen_rect(ctx_, &parent->native_handle, &rect)
                            == ARK_GAMEPLAY_VISUALS_OK;
            cache.update(rect, ok);
        }
        if (cache.valid) jacket = &cache.value;
        parent_layout = cache.revision;
    } else if (target == ARK_VISUAL_TARGET_CAMERA_CANVAS && visuals_api_ && ctx_ && visuals_api_->get_camera_plane) {
        if (!camera_plane_.queried) {
            ArkCameraPlane next{};
            next.struct_size = sizeof(next);
            const bool ok = visuals_api_->get_camera_plane(ctx_, viewport_.design_width * 0.5f,
                                                          viewport_.design_height * 0.5f, &next)
                            == ARK_GAMEPLAY_VISUALS_OK;
            camera_plane_.update(next, ok);
        }
        if (camera_plane_.valid) plane = &camera_plane_.value;
        parent_layout = camera_plane_.revision;
    }
    if (active_changed || previous_camera != node.camera_mask || pos_rev != node.last_pos_rev || rect_rev != node.last_rect_rev ||
        node.last_parent_layout != parent_layout || node.last_viewport != viewport_revision_) {
        const auto previous = node.resolved_rect;
        const float tx = node.has_pos ? graph.number_value_or(node.pos_refs[0], 0.0f) : 0.0f;
        const float ty = node.has_pos ? graph.number_value_or(node.pos_refs[1], 0.0f) : 0.0f;
        const float tz = node.has_pos ? graph.number_value_or(node.pos_refs[2], 0.0f) : 0.0f;
        const float rx = node.has_pos ? graph.number_value_or(node.pos_refs[3], 0.0f) : 0.0f;
        const float ry = node.has_pos ? graph.number_value_or(node.pos_refs[4], 0.0f) : 0.0f;
        const float rz = node.has_pos ? graph.number_value_or(node.pos_refs[5], 0.0f) : 0.0f;
        const float sx = node.has_pos ? graph.number_value_or(node.pos_refs[6], 1.0f) : 1.0f;
        const float sy = node.has_pos ? graph.number_value_or(node.pos_refs[7], 1.0f) : 1.0f;
        const float sz = node.has_pos ? graph.number_value_or(node.pos_refs[8], 1.0f) : 1.0f;

        if (node.desc.render_space == ScRenderSpace::World && !node.has_rect) {
            ScWorldTransformResult wt{};
            resolve_world_space_transform(tx, ty, tz, rx, ry, rz, sx, sy, sz, wt, node.world_canvas_axes);
            // Cocos2d-x positions children relative to a parent sprite's bottom-left corner (0,0),
            // whereas Unity positions children relative to the parent's pivot (w*px, h*py).
            if (parent &&
                (parent->desc.kind == ScLayerNodeKind::SelfSprite ||
                 parent->desc.kind == ScLayerNodeKind::SelfImage)) {
                wt.pos_x += parent->native_content_w * parent->desc.pivot_x;
                wt.pos_y += parent->native_content_h * parent->desc.pivot_y;
            }
            node.resolved_rect.pos_x = wt.pos_x;
            node.resolved_rect.pos_y = wt.pos_y;
            node.resolved_rect.pos_z = wt.pos_z;
            node.resolved_rect.scale_x = wt.scale_x;
            node.resolved_rect.scale_y = wt.scale_y;
            node.resolved_rect.scale_z = wt.scale_z;
            if (ui_api_ && ui_api_->set_handle_transform_3d) {
                (void)ui_api_->set_handle_transform_3d(node.self_handle, 0u, wt.pos_x, wt.pos_y, wt.pos_z);
                (void)ui_api_->set_handle_transform_3d(node.self_handle, 1u, wt.rot_x, wt.rot_y, wt.rot_z);
                (void)ui_api_->set_handle_transform_3d(node.self_handle, 2u, wt.scale_x, wt.scale_y, wt.scale_z);
            }
        } else {
            ScRectTransformInput ri{};
            ri.rect_w = node.has_rect ? graph.number_value_or(node.rect_refs[0], 100.0f) : 100.0f;
            ri.rect_h = node.has_rect ? graph.number_value_or(node.rect_refs[1], 100.0f) : 100.0f;
            ri.anchor_min_x = node.has_rect ? graph.number_value_or(node.rect_refs[2], 0.5f) : 0.5f;
            ri.anchor_min_y = node.has_rect ? graph.number_value_or(node.rect_refs[3], 0.5f) : 0.5f;
            ri.anchor_max_x = node.has_rect ? graph.number_value_or(node.rect_refs[4], 0.5f) : 0.5f;
            ri.anchor_max_y = node.has_rect ? graph.number_value_or(node.rect_refs[5], 0.5f) : 0.5f;
            ri.pivot_x = node.has_rect ? graph.number_value_or(node.rect_refs[6], node.desc.pivot_x) : node.desc.pivot_x;
            ri.pivot_y = node.has_rect ? graph.number_value_or(node.rect_refs[7], node.desc.pivot_y) : node.desc.pivot_y;
            ri.anchored_x = tx;
            ri.anchored_y = ty;
            ri.anchored_z = tz;
            ri.scale_x = sx;
            ri.scale_y = sy;
            ri.scale_z = sz;

            if (jacket) {
                // Jacket children already inherit the native parent's translation.
                resolve_jacket_anchor_rect(*jacket, viewport_, ri, node.resolved_rect);
            } else if (plane) {
                resolve_camera_canvas_rect(*plane, viewport_, ri, node.resolved_rect);
                // The camera canvas maps to the scene root. Transform its direct
                // children once, leaving deeper descendants in parent space.
                auto& rect = node.resolved_rect;
                const float x = rect.pos_x, y = rect.pos_y, z = rect.pos_z;
                const auto& m = plane->world_matrix;
                rect.pos_x = m[0]*x + m[4]*y + m[8]*z + m[12];
                rect.pos_y = m[1]*x + m[5]*y + m[9]*z + m[13];
                rect.pos_z = m[2]*x + m[6]*y + m[10]*z + m[14];
            } else {
                auto layout = parent_rect;
                if (target == ARK_VISUAL_TARGET_HUD) {
                    layout.canvas_scale = compute_hud_scale(viewport_);
                }
                resolve_rect_transform(layout, viewport_, ri, node.resolved_rect);
                if (parent && parent->desc.kind == ScLayerNodeKind::SelfCanvas && parent->has_rect) {
                    // A plain Cocos Node has no texture or content rectangle.
                    // Its local origin is the pivot of the logical canvas.
                    node.resolved_rect.pos_x -= layout.width * layout.anchor_x;
                    node.resolved_rect.pos_y -= layout.height * layout.anchor_y;
                }
            }

            if (node.desc.kind == ScLayerNodeKind::SelfSprite) {
                // Unity Sprite.Create defaults to 100 pixels per unit. The
                // parent's native transform already applies its own scale.
                auto& rect = node.resolved_rect;
                float unit_x = rect.canvas_scale, unit_y = rect.canvas_scale;
                if (target == ARK_VISUAL_TARGET_BACKGROUND && parent) {
                    // SelfSprite is mounted on the scene root (identity world transform),
                    // but drawn by its own camera mask. Background camera (8) has a shifted
                    // ortho centre; default/UI camera (1) uses the design visible centre.
                    float cx = rect.pos_x, cy = rect.pos_y;
                    if (node.camera_mask == kCameraMaskBackground &&
                        visuals_api_ && ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, get_native_target_screen_rect) &&
                        visuals_api_->get_native_target_screen_rect && parent->native_handle.node_handle != 0) {
                        ArkNativeVisualTargetHandle bh = parent->native_handle;
                        ArkScreenRect2D sr{};
                        if (visuals_api_->get_native_target_screen_rect(ctx_, &bh, &sr) == ARK_GAMEPLAY_VISUALS_OK &&
                            sr.width > 0.0f && sr.height > 0.0f) {
                            cx = sr.x + sr.width * 0.5f;
                            cy = sr.y + sr.height * 0.5f;
                        }
                    } else if (ui_api_->get_visible_rect) {
                        ArkUiVisibleRect vr{};
                        if (ui_api_->get_visible_rect(&vr) && vr.width > 0.0f && vr.height > 0.0f) {
                            cx = vr.origin_x + vr.width * 0.5f;
                            cy = vr.origin_y + vr.height * 0.5f;
                        }
                    }
                    rect.pos_x = cx + tx * unit_x;
                    rect.pos_y = cy + ty * unit_y;
                } else if (parent && parent->desc.kind == ScLayerNodeKind::SelfSprite) {
                    // The parent's scale has already converted sprite pixels
                    // into canvas units. Child transforms start at its pivot.
                    unit_x = unit_y = 100.0f;
                    rect.pos_x = parent->native_content_w * parent->desc.pivot_x + tx * unit_x;
                    rect.pos_y = parent->native_content_h * parent->desc.pivot_y + ty * unit_y;
                    rect.pos_z = tz * 100.0f;
                } else if (parent && jacket &&
                           parent->reference_width > 0 && parent->reference_height > 0) {
                    const auto& local = parent->resolved_rect;
                    const float w = local.width > 0 ? local.width : (jacket ? jacket->width : 0);
                    const float h = local.height > 0 ? local.height : (jacket ? jacket->height : 0);
                    if (w > 0 && h > 0) {
                        unit_x = w / parent->reference_width;
                        unit_y = h / parent->reference_height;
                        rect.pos_x = w * parent->desc.pivot_x + tx * unit_x;
                        rect.pos_y = h * parent->desc.pivot_y + ty * unit_y;
                    }
                }
                rect.scale_x *= unit_x / 100.0f;
                rect.scale_y *= unit_y / 100.0f;
            }

            if (target == ARK_VISUAL_TARGET_BACKGROUND && node.camera_mask == kCameraMaskDefault &&
                (node.desc.kind == ScLayerNodeKind::SelfText || node.desc.kind == ScLayerNodeKind::SelfSprite)) {
                auto& rect = node.resolved_rect;
                const float perspective = background_perspective_scale(viewport_, tz);
                const float cx = viewport_.design_width * 0.5f;
                const float cy = viewport_.design_height * 0.5f;
                rect.pos_x = cx + (rect.pos_x - cx) * perspective;
                rect.pos_y = cy + (rect.pos_y - cy) * perspective;
                rect.scale_x *= perspective;
                rect.scale_y *= perspective;
                rect.pos_z = 0.0f;
            }

            if (ui_api_) {
                if (ui_api_->set_handle_anchor) {
                    (void)ui_api_->set_handle_anchor(node.self_handle,
                                                     node.resolved_rect.anchor_x,
                                                     node.resolved_rect.anchor_y);
                }
                if (ui_api_->set_handle_transform_3d) {
                    (void)ui_api_->set_handle_transform_3d(
                        node.self_handle, 0u,
                        node.resolved_rect.pos_x, node.resolved_rect.pos_y, node.resolved_rect.pos_z);
                    (void)ui_api_->set_handle_transform_3d(node.self_handle, 1u, rx, ry, rz);
                    (void)ui_api_->set_handle_transform_3d(
                        node.self_handle, 2u,
                        node.resolved_rect.scale_x, node.resolved_rect.scale_y,
                        (node.on_world_camera_plane && node.desc.kind == ScLayerNodeKind::SelfCanvas &&
                         std::fabs(node.resolved_rect.scale_z) < 1e-4f)
                            ? 1.0f
                            : node.resolved_rect.scale_z);
                } else if (ui_api_->set_handle_position) {
                    (void)ui_api_->set_handle_position(node.self_handle,
                                                       node.resolved_rect.pos_x,
                                                       node.resolved_rect.pos_y);
                }
                if (node.has_rect && node.desc.kind == ScLayerNodeKind::SelfImage &&
                    ui_api_->size_handle_sprite &&
                    node.resolved_rect.width > 0.0f && node.resolved_rect.height > 0.0f) {
                    (void)ui_api_->size_handle_sprite(node.self_handle,
                                                      node.resolved_rect.width * node.resolved_rect.scale_x,
                                                      node.resolved_rect.height * node.resolved_rect.scale_y);
                }
            }
        }
        const auto& rect = node.resolved_rect;
        if (rect.width != previous.width || rect.height != previous.height ||
            rect.anchor_x != previous.anchor_x || rect.anchor_y != previous.anchor_y ||
            rect.canvas_scale != previous.canvas_scale) ++node.layout_revision;
        node.last_viewport = viewport_revision_;
        node.last_parent_layout = parent_layout;
        node.last_pos_rev = pos_rev;
        node.last_rect_rev = rect_rev;
    }

    // 2. Color + Opacity (including RGB tint for Sprite/Image and Exclusion premultiplied zero-alpha semantics)
    uint32_t current_rgba = node.last_text_rgba;
    if (active_changed || col_rev != node.last_color_rev || lyr_rev != node.last_layer_rev) {
        float rgba[4]{1.0f, 1.0f, 1.0f, 1.0f};
        if (node.has_color) {
            const float r = graph.number_value_or(node.color_refs[0], 255.0f);
            const float g = graph.number_value_or(node.color_refs[1], 255.0f);
            const float b = graph.number_value_or(node.color_refs[2], 255.0f);
            const float a = graph.number_value_or(node.color_refs[3], 255.0f);
            const float h = graph.number_value_or(node.color_refs[4], 0.0f);
            const float s = graph.number_value_or(node.color_refs[5], 0.0f);
            const float v = graph.number_value_or(node.color_refs[6], 0.0f);
            synthesize_arccreate_rgba_hsv(r, g, b, a, h, s, v, rgba, nullptr);
        }
        if (node.has_layer && node.desc.kind == ScLayerNodeKind::SelfCanvas) {
            const float layer_alpha = std::clamp(graph.number_value_or(node.layer_refs[2], 255.0f) / 255.0f, 0.0f, 1.0f);
            rgba[3] *= layer_alpha;
        }
        current_rgba = pack_rgba(rgba[0], rgba[1], rgba[2], rgba[3]);
        bool color_write_ok = true;
        if ((node.desc.kind == ScLayerNodeKind::SelfSprite || node.desc.kind == ScLayerNodeKind::SelfImage) &&
            graphics_post_api_ && ctx_ &&
            ARK_API_HAS_FIELD(graphics_post_api_, ArkGraphicsPostAPI, set_handle_color) &&
            graphics_post_api_->set_handle_color) {
            const float rgb_scale = node.blend_plan.premultiply_zero_alpha ? rgba[3] : 1.0f;
            const uint32_t rgb_packed = pack_rgba(rgba[0] * rgb_scale, rgba[1] * rgb_scale,
                                                  rgba[2] * rgb_scale, 1.0f);
            const uint8_t r8 = static_cast<uint8_t>((rgb_packed >> 24) & 0xFFu);
            const uint8_t g8 = static_cast<uint8_t>((rgb_packed >> 16) & 0xFFu);
            const uint8_t b8 = static_cast<uint8_t>((rgb_packed >> 8) & 0xFFu);
            color_write_ok = (graphics_post_api_->set_handle_color(ctx_, node.self_handle, r8, g8, b8) ==
                              ARK_GRAPHICS_POST_OK);
        }
        if (ui_api_ && ui_api_->set_handle_opacity) {
            // Plain Label owns its text alpha. Applying it to the cascading
            // container as well would square intermediate fade values.
            const uint8_t op = node.native_label_text ? 255u : node.blend_plan.premultiply_zero_alpha
                                   ? 0u
                                   : static_cast<uint8_t>(current_rgba & 0xFFu);
            if (!ui_api_->set_handle_opacity(node.self_handle, op)) {
                color_write_ok = false;
            }
        }
        if (color_write_ok) {
            node.last_color_rev = col_rev;
            node.last_layer_rev = lyr_rev;
            if (node.desc.kind != ScLayerNodeKind::SelfText) node.last_text_rgba = current_rgba;
        }
    }

    // 3. UV offset/scale (sprite.* / image.*)
    if (node.has_texture && graphics_post_api_ && ctx_ && graphics_post_api_->set_sprite_uv_transform &&
        (force || !node.has_uv_applied || tex_rev != node.last_tex_rev)) {
        const float ox = graph.number_value_or(node.tex_refs[0], 0.0f);
        const float oy = graph.number_value_or(node.tex_refs[1], 0.0f);
        const float sx = graph.number_value_or(node.tex_refs[2], 1.0f);
        const float sy = graph.number_value_or(node.tex_refs[3], 1.0f);
        if (force || !node.has_uv_applied ||
            ox != node.last_uv[0] || oy != node.last_uv[1] ||
            sx != node.last_uv[2] || sy != node.last_uv[3]) {
            if (graphics_post_api_->set_sprite_uv_transform(ctx_, node.self_handle, ox, oy, sx, sy) ==
                ARK_GRAPHICS_POST_OK) {
                node.last_uv[0] = ox;
                node.last_uv[1] = oy;
                node.last_uv[2] = sx;
                node.last_uv[3] = sy;
                node.has_uv_applied = true;
            } else {
                node.has_uv_applied = false;
            }
        }
        if (node.has_uv_applied && ox == node.last_uv[0] && oy == node.last_uv[1] &&
            sx == node.last_uv[2] && sy == node.last_uv[3]) node.last_tex_rev = tex_rev;
    }

    // 4. TMP Rich Text rasterization (strictly dirty-gated on text_revision + font metrics!)
    if (node.desc.kind == ScLayerNodeKind::SelfText && node.has_text &&
        graphics_post_api_ && ctx_ && graphics_post_api_->rasterize_rich_text_to_sprite) {
        const uint32_t tref = node.text_refs[2];
        const uint64_t trev = (tref != ark_scenecontrol::kInvalidNode) ? graph.text_revision(tref) : 0ULL;
        const float font_units = node.resolved_rect.canvas_scale > 0.0f ? node.resolved_rect.canvas_scale : 1.0f;
        const float fsz = font_units * ((node.text_refs[0] != ark_scenecontrol::kInvalidNode)
                              ? graph.number_value_or(node.text_refs[0], node.desc.default_font_size)
                              : node.desc.default_font_size);
        const float lsp = (node.text_refs[1] != ark_scenecontrol::kInvalidNode)
                              ? graph.number_value_or(node.text_refs[1], node.desc.default_line_spacing)
                              : node.desc.default_line_spacing;

        const float width = node.resolved_rect.width > 1.0f ? node.resolved_rect.width : 1024.0f;
        const float height = node.resolved_rect.height > 1.0f ? node.resolved_rect.height : 512.0f;
        const bool text_dirty = !node.text_initialized ||
                                width != node.last_text_width || height != node.last_text_height ||
                                trev != node.last_text_rev ||
                                fsz != node.last_font_size ||
                                lsp != node.last_line_spacing ||
                                current_rgba != node.last_text_rgba;
        if (text_dirty) {
            const std::string_view raw_text =
                (tref != ark_scenecontrol::kInvalidNode) ? graph.text_value(tref) : std::string_view{};
            ArkRichTextDesc rdesc{};
            rdesc.struct_size = static_cast<uint32_t>(sizeof(rdesc));
            rdesc.flags = ARK_RICH_TEXT_FLAG_PARSE_TMP | ARK_RICH_TEXT_FLAG_WORD_WRAP;
            rdesc.text_utf8 = raw_text.data();
            rdesc.text_len = raw_text.size();
            const char* bold_face = select_font(node, rdesc);
            // Combine graph text revision with style hash so style changes bypass service-side rev cache too
            uint64_t combined_rev = trev ^ (static_cast<uint64_t>(current_rgba) << 32);
            combined_rev ^= static_cast<uint64_t>(std::lround(fsz * 16.0f)) << 16;
            combined_rev ^= static_cast<uint64_t>(std::lround(lsp * 16.0f));
            rdesc.text_revision = combined_rev;
            rdesc.font_size = std::clamp(fsz, 4.0f, 256.0f);
            rdesc.line_spacing = lsp;
            rdesc.max_width = width;
            rdesc.max_height = height;
            rdesc.h_align = node.desc.text_h_align;
            rdesc.v_align = node.desc.text_v_align;
            rdesc.base_rgba = current_rgba;
            rdesc.max_chars = 1024u;

            bool painted = false;
            if (node.native_label_text && ui_api_ && graphics_post_api_->api_version >= 0x00010003u) {
                painted = node.text_layout.draw(ctx_, *graphics_post_api_, *ui_api_, node.self_handle, rdesc,
                                                font_units, node.global_z, node.camera_mask, bold_face);
            } else {
                ScRichTextDocument plain;
                if (node.native_label_text) {
                    ScRichTextParseOptions options{};
                    options.max_codepoints = rdesc.max_chars;
                    if (!parse_tmp_rich_text(raw_text, options, plain)) return;
                    rdesc.text_utf8 = plain.plain_utf8.c_str();
                    rdesc.text_len = plain.plain_utf8.size();
                    rdesc.flags = 0;
                }
                uint32_t pw = 0, ph = 0;
                painted = graphics_post_api_->rasterize_rich_text_to_sprite(ctx_, node.self_handle, &rdesc,
                                                                           &pw, &ph) == ARK_GRAPHICS_POST_OK;
            }
            if (painted) {
                ++text_rasterize_calls_;
                ++node.rasterize_count;
                node.text_initialized = true;
                node.last_text_rev = trev;
                node.last_text_width = width;
                node.last_text_height = height;
                node.last_font_size = fsz;
                node.last_line_spacing = lsp;
                node.last_text_rgba = current_rgba;
            }
        }
    }

    node.state_pushed = true;
}

void ScLayerRuntime::sync_screen_overlay_plane(bool force) noexcept {
    if (screen_overlay_plane_handle_ == 0 || !ctx_ || !visuals_api_ || !visuals_api_->get_camera_plane ||
        !ui_api_ || !ui_api_->set_handle_transform_3d) {
        return;
    }
    const float dw = viewport_.design_width > 1.0f ? viewport_.design_width : 1280.0f;
    const float dh = viewport_.design_height > 1.0f ? viewport_.design_height : 720.0f;
    const float half_h = 100.0f;
    const float half_w = half_h * (dw / dh);
    ArkCameraPlane next{};
    next.struct_size = static_cast<uint32_t>(sizeof(next));
    const bool ok =
        visuals_api_->get_camera_plane(ctx_, half_w, half_h, &next) == ARK_GAMEPLAY_VISUALS_OK;
    const uint64_t prev_rev = screen_overlay_plane_.revision;
    screen_overlay_plane_.update(next, ok);
    if (!ok) return;
    if (!force && screen_overlay_plane_.revision == prev_rev &&
        screen_overlay_plane_vp_rev_ == viewport_revision_) {
        return;
    }
    screen_overlay_plane_vp_rev_ = viewport_revision_;

    const auto& m = next.world_matrix;
    const float s = (2.0f * half_h) / dh;
    const float px = m[12] - m[0] * half_w - m[4] * half_h;
    const float py = m[13] - m[1] * half_w - m[5] * half_h;
    const float pz = m[14] - m[2] * half_w - m[6] * half_h;

    // Exact inverse of Cocos2d-x 3.12 Node::updateRotationQuat() = Ry(ry) * Rx(rx) * Rz(-rz).
    constexpr float kRadToDeg = 57.29577951308232f;
    const float rx = std::asin(std::clamp(-m[9], -1.0f, 1.0f));
    float ry = 0.0f;
    float rz = 0.0f;
    if (std::fabs(std::cos(rx)) > 1e-4f) {
        ry = std::atan2(m[8], m[10]);
        rz = std::atan2(-m[1], m[5]);
    } else {
        ry = std::atan2(-m[2], m[0]);
        rz = 0.0f;
    }
    (void)ui_api_->set_handle_transform_3d(screen_overlay_plane_handle_, 0u, px, py, pz);
    (void)ui_api_->set_handle_transform_3d(
        screen_overlay_plane_handle_, 1u, rx * kRadToDeg, ry * kRadToDeg, rz * kRadToDeg);
    (void)ui_api_->set_handle_transform_3d(screen_overlay_plane_handle_, 2u, s, s, s);
}

bool ScLayerRuntime::update_frame(const ark_scenecontrol::ScGraph* graph, bool discontinuity) noexcept {
    if (!graph || nodes_.empty()) return true;
    ++frame_number_;
    if ((!attached_ || pending_attachments_) && (discontinuity || frame_number_ >= retry_attachments_after_)) {
        if (!attach_to_scene()) return false;
    }
    if (!attached_) return false;
    update_sprite_lifetimes(*graph, discontinuity);

    const bool renderer_rebuilt = pending_renderer_rebuild_;
    const bool force = discontinuity || renderer_rebuilt;
    pending_renderer_rebuild_ = false;

    for (auto& cache : jackets_) cache.queried = false;
    camera_plane_.queried = false;
    sync_screen_overlay_plane(force);
    ScResolvedRect root_rect{};
    resolve_root_canvas_rect(viewport_, /*use_safe_area=*/false, root_rect);

    for (size_t idx : topo_order_) {
        LayerNode& ln = nodes_[idx];
        if (ln.desc.kind == ScLayerNodeKind::NativeTarget) {
            apply_native_node_frame(ln, *graph, force);
            if (ln.has_children && ln.native_handle.node_handle && ui_api_ &&
                ui_api_->raw_node_of && ui_api_->inspect_node) {
                ArkUiNodeInfo info{};
                auto* raw = ui_api_->raw_node_of(ln.native_handle.node_handle);
                if (raw && ui_api_->inspect_node(raw, &info)) {
                    auto& rect = ln.resolved_rect;
                    if (info.width != rect.width || info.height != rect.height) ++ln.layout_revision;
                    rect.width = info.width;
                    rect.height = info.height;
                    rect.canvas_scale = root_rect.canvas_scale;
                }
            }
        } else {
            if (!ln.self_handle || (ln.stream_leaf && !ln.wants_sprite)) continue;
            if (renderer_rebuilt && ln.blend_plan.program_key) {
                apply_blend_material_with_fallback(ln);
            }
            const auto* parent = ln.parent_idx >= 0 ? &nodes_[static_cast<size_t>(ln.parent_idx)] : nullptr;
            // A combo label can have zero content size between hits. Its
            // children still use local coordinates, never the screen centre.
            const bool plane_root = ln.on_world_camera_plane && (!parent || !parent->on_world_camera_plane);
            const bool scene_child = parent && scene_root_handle_ &&
                ((parent->desc.native_target_id == ARK_VISUAL_TARGET_BACKGROUND &&
                  (ln.desc.kind == ScLayerNodeKind::SelfText || ln.desc.kind == ScLayerNodeKind::SelfSprite)) ||
                 (parent->desc.native_target_id == ARK_VISUAL_TARGET_HUD && ln.desc.kind == ScLayerNodeKind::SelfSprite));
            const bool local = !plane_root && !scene_child && parent &&
                               (parent->resolved_rect.width > 0 ||
                                parent->desc.native_target_id == ARK_VISUAL_TARGET_COMBO_LABEL);
            const auto& parent_rect = local ? parent->resolved_rect : root_rect;
            apply_self_node_frame(ln, *graph, parent_rect, force);
        }
    }

    if (has_track_targets_ && ctx_ && visuals_api_ &&
        ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, reproject_track_targets) &&
        visuals_api_->reproject_track_targets) {
        (void)visuals_api_->reproject_track_targets(ctx_);
    }

    return true;
}

void ScLayerRuntime::teardown() noexcept {
    if (renderer_cb_token_ != 0 && ctx_ && graphics_post_api_ &&
        graphics_post_api_->unregister_renderer_recreated_callback) {
        (void)graphics_post_api_->unregister_renderer_recreated_callback(ctx_, renderer_cb_token_);
    }
    renderer_cb_token_ = 0;

    // 1. Destroy self-created nodes in STRICT REVERSE topological order (children before parents)
    if (ctx_ && graphics_post_api_ && graphics_post_api_->destroy_node) {
        for (size_t i = topo_order_.size(); i > 0; --i) {
            LayerNode& ln = nodes_[topo_order_[i - 1]];
            release_text(ln);
            if (ln.self_handle != 0) {
                (void)graphics_post_api_->destroy_node(ctx_, ln.self_handle);
                ln.self_handle = 0;
            }
        }
        if (screen_overlay_plane_handle_ != 0) {
            (void)graphics_post_api_->destroy_node(ctx_, screen_overlay_plane_handle_);
            screen_overlay_plane_handle_ = 0;
        }
    } else {
        for (auto& ln : nodes_) ln.self_handle = 0;
        screen_overlay_plane_handle_ = 0;
    }

    // 2. Restore 100% of attached native targets' baselines & destroy owned fallbacks
    if (ctx_ && visuals_api_ &&
        ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, release_native_visual_targets) &&
        visuals_api_->release_native_visual_targets) {
        (void)visuals_api_->release_native_visual_targets(ctx_);
    }

    for (auto& ln : nodes_) {
        ln.native_handle = ArkNativeVisualTargetHandle{};
        ln.retry_after = 0;
        ln.state_pushed = false;
        ln.text_initialized = false;
        ln.has_uv_applied = false;
        ln.track_material_bound = false;
        ln.track_skin_applied = false;
        ln.track_skin_scale_x = 1.0f;
        ln.track_skin_scale_y = 1.0f;
        ln.track_skin_base_scale_x = 1.0f;
        ln.track_skin_base_scale_y = 1.0f;
        ln.clone_base_scale_x = 1.0f;
        ln.clone_base_scale_y = 1.0f;
        ln.native_content_w = 0.0f;
        ln.native_content_h = 0.0f;
        ln.clone_reparented = false;
        ln.last_parent_active = true;
    }

    for (auto& cache : jackets_) cache = {};
    camera_plane_ = {};
    screen_overlay_plane_ = {};
    screen_overlay_plane_vp_rev_ = 0;
    scene_root_handle_ = 0;
    world_canvas_handle_ = 0;
    screen_canvas_handle_ = 0;
    camera_canvas_handle_ = 0;
    compiled_programs_.fill(false);
    frame_number_ = retry_attachments_after_ = 0;
    attachment_failures_ = 0;
    attached_ = false;
    pending_attachments_ = false;
    pending_renderer_rebuild_ = false;
    pause_suspended_ = false;
}

void ScLayerRuntime::reset_all() noexcept {
    teardown();
    nodes_.clear();
    topo_order_.clear();
    diagnostics_.clear();
    world_canvas_entry_idx_ = -1;
    screen_canvas_entry_idx_ = -1;
    camera_canvas_entry_idx_ = -1;
    native_count_ = 0;
    self_created_count_ = 0;
    tier2_draws_disjoint_ = true;
    has_authors_pause_ = false;
    has_track_targets_ = false;
}

bool ScLayerRuntime::inspect_node(size_t entry_idx, NodeInspection& out) const noexcept {
    if (entry_idx >= nodes_.size()) return false;
    const LayerNode& ln = nodes_[entry_idx];
    out.graph_node_id = ln.graph_node_id;
    out.kind = ln.desc.kind;
    out.native_target_id = ln.desc.native_target_id;
    out.parent_idx = ln.parent_idx;
    out.node_handle = (ln.desc.kind == ScLayerNodeKind::NativeTarget) ? ln.native_handle.node_handle : ln.self_handle;
    out.render_layer = ln.desc.render_layer;
    out.sort_layer = ln.sort_layer;
    out.local_z = ln.local_z;
    out.global_z = ln.global_z;
    out.camera_mask = ln.camera_mask;
    out.blend_plan = ln.blend_plan;
    out.resolved_rect = ln.resolved_rect;
    out.active = ln.active;
    out.has_uv_dirty_applied = ln.has_uv_applied;
    out.last_text_revision = ln.last_text_rev;
    out.rasterize_count = ln.rasterize_count;
    return true;
}

bool ScLayerRuntime::has_video_bg_controller() const noexcept {
    for (const auto& ln : nodes_) {
        if (ln.desc.kind == ScLayerNodeKind::NativeTarget &&
            ln.desc.native_target_id == ARK_VISUAL_TARGET_VIDEO_BG) {
            return true;
        }
    }
    return false;
}

bool ScLayerRuntime::video_bg_visual_state(bool& out_visible, uint32_t& out_rgba) const noexcept {
    for (const auto& ln : nodes_) {
        if (ln.desc.kind == ScLayerNodeKind::NativeTarget &&
            ln.desc.native_target_id == ARK_VISUAL_TARGET_VIDEO_BG) {
            out_visible = ln.active;
            out_rgba = ln.last_text_rgba;
            return true;
        }
    }
    return false;
}

ScVideoBackgroundController::~ScVideoBackgroundController() {
    release();
}

void ScVideoBackgroundController::bind_host_apis(const ArkModContext* ctx,
                                                 const ArkGameplayVisualsAPI* visuals_api,
                                                 const ArkNoteGroupRenderAPI* notegroup_api,
                                                 ScNoteGroupAdapter* notegroup_adapter) noexcept {
    if (active_ && (ctx_ != ctx || visuals_api_ != visuals_api)) {
        release();
    }
    ctx_ = ctx;
    visuals_api_ = visuals_api;
    notegroup_api_ = notegroup_api;
    notegroup_adapter_ = notegroup_adapter;
}

void ScVideoBackgroundController::set_entrance_clip_plane(const float plane[4]) noexcept {
    if (!plane) return;
    for (int i = 0; i < 4; ++i) {
        if (std::isfinite(plane[i])) entrance_plane_[static_cast<size_t>(i)] = plane[i];
    }
}

bool ScVideoBackgroundController::attach(std::string_view resource_id, int32_t offset_ms) {
    release();
    if (resource_id.empty() || !ctx_ || !visuals_api_ ||
        !ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, attach_video_background) ||
        !visuals_api_->attach_video_background) {
        return false;
    }
    const std::string res_owned(resource_id);
    ArkNativeVisualTargetHandle h{};
    h.struct_size = static_cast<uint32_t>(sizeof(h));
    if (visuals_api_->attach_video_background(ctx_, res_owned.c_str(), offset_ms, &h) !=
        ARK_GAMEPLAY_VISUALS_OK || !h.node_handle) {
        return false;
    }
    active_ = true;
    synced_once_ = false;
    offset_ms_ = offset_ms;
    last_source_ms_ = 0.0;
    handle_ = h;
    entrance_clip_enabled_ = false;

    // Automatically activate far-entrance depth-clip plane when VideoBackground coexists with NoteGroup.
    if (notegroup_adapter_ && notegroup_adapter_->has_work()) {
        const bool cap_ready = !notegroup_api_ || !notegroup_api_->get_capabilities ||
                               ((notegroup_api_->get_capabilities() & ARK_NOTE_GROUP_CAP_DEPTH_CLIP) != 0u);
        if (cap_ready) {
            constexpr uint32_t kEntranceClipMask =
                ARK_NOTE_DEPTH_CLIP_ENTRANCE_PLANE |
                ARK_NOTE_DEPTH_CLIP_HOLD |
                ARK_NOTE_DEPTH_CLIP_ARC |
                ARK_NOTE_DEPTH_CLIP_ARC_CAP;
            notegroup_adapter_->set_depth_clip_config(kEntranceClipMask, entrance_plane_.data());
            entrance_clip_enabled_ = true;
        }
    }
    return true;
}

bool ScVideoBackgroundController::sync_frame(double source_ms,
                                             float rate,
                                             bool paused,
                                             bool discontinuity,
                                             bool visible,
                                             uint32_t color_rgba) noexcept {
    if (!active_ || !ctx_ || !visuals_api_ ||
        !ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, sync_video_background) ||
        !visuals_api_->sync_video_background || !std::isfinite(source_ms)) {
        return false;
    }
    const double clamped_source_ms = std::max(0.0, source_ms);
    const bool jumped = discontinuity ||
                        (synced_once_ && std::fabs(clamped_source_ms - last_source_ms_) > 120.0);
    ArkVideoBgState st{};
    st.struct_size = static_cast<uint32_t>(sizeof(st));
    st.flags = (paused ? ARK_VIDEO_BG_FLAG_PAUSED : ARK_VIDEO_BG_FLAG_PLAYING) |
               (jumped ? ARK_VIDEO_BG_FLAG_SEEK : 0u) |
               (visible ? ARK_VIDEO_BG_FLAG_VISIBLE : 0u) |
               ARK_VIDEO_BG_FLAG_HIDE_STATIC_BG;
    st.source_ms = clamped_source_ms;
    st.rate = (std::isfinite(rate) && rate > 0.0f) ? rate : 1.0f;
    st.offset_ms = offset_ms_;
    st.color_rgba = color_rgba;

    const bool ok = (visuals_api_->sync_video_background(ctx_, &handle_, &st) == ARK_GAMEPLAY_VISUALS_OK);
    if (ok) {
        if (jumped) ++seek_discontinuities_;
        last_source_ms_ = clamped_source_ms;
        synced_once_ = true;
        ++sync_calls_;
    }
    return ok;
}

void ScVideoBackgroundController::release() noexcept {
    if (active_ && ctx_ && visuals_api_ &&
        ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, release_video_background) &&
        visuals_api_->release_video_background) {
        (void)visuals_api_->release_video_background(ctx_, &handle_);
    }
    if (entrance_clip_enabled_ && notegroup_adapter_) {
        notegroup_adapter_->set_depth_clip_config(ARK_NOTE_DEPTH_CLIP_NONE, nullptr);
    }
    active_ = false;
    entrance_clip_enabled_ = false;
    synced_once_ = false;
    handle_ = {};
    last_source_ms_ = 0.0;
}

} // namespace ark_scenecontrol_ext
