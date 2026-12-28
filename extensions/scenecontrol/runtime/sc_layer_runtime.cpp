#include "sc_layer_runtime.hpp"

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

uint32_t camera_mask_for_space_and_layer(ScRenderSpace space, ScSortLayer layer) noexcept {
    if (layer == ScSortLayer::Background) return kCameraMaskBackground;
    if (space == ScRenderSpace::World || space == ScRenderSpace::Camera || layer == ScSortLayer::Track) {
        return kCameraMaskWorld;
    }
    return kCameraMaskDefault;
}

float global_z_for_space_and_layer(ScRenderSpace space, ScSortLayer layer, int32_t sort_order) noexcept {
    // Keep default Screen/Overlay layer at global_z == 0 so GrabPass can legally operate
    // when draws are disjoint and FBFetch is unavailable.
    if (space == ScRenderSpace::Screen && layer == ScSortLayer::Default) {
        return 0.0f;
    }
    float base = 0.0f;
    switch (layer) {
        case ScSortLayer::Background: base = -100.0f; break;
        case ScSortLayer::Track:      base = -20.0f;  break;
        case ScSortLayer::Default:    base = 0.0f;    break;
        case ScSortLayer::Foreground: base = 10.0f;   break;
        case ScSortLayer::UI:         base = 20.0f;   break;
        case ScSortLayer::Effect:     base = 50.0f;   break;
        case ScSortLayer::Topmost:    base = 100.0f;  break;
    }
    return base + static_cast<float>(std::clamp(sort_order, -32768, 32767)) * 1e-4f;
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
        out.render_space = is_sprite ? ScRenderSpace::World : ScRenderSpace::Screen;
        split_csv(type.substr(is_sprite ? 7u : 6u), parts);
        if (!parts.empty()) out.asset_or_font = std::string(trim_ws(parts[0]));
        if (parts.size() >= 2) out.blend_mode = parse_sc_blend_mode(trim_ws(parts[1]), &out.blend_mode_known);
        if (parts.size() >= 3) out.initial_layer = parse_sc_sort_layer(parts[2]);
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
        if (parts.size() >= 5) out.initial_layer = parse_sc_sort_layer(parts[4]);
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
    if (tid == ARK_VISUAL_TARGET_WORLD_CANVAS || is_track_target_id(tid)) {
        out.render_space = ScRenderSpace::World;
    } else if (tid == ARK_VISUAL_TARGET_CAMERA_CANVAS) {
        out.render_space = ScRenderSpace::Camera;
    } else {
        out.render_space = ScRenderSpace::Screen;
    }
    return true;
}

ScLayerRuntime::~ScLayerRuntime() {
    teardown();
}

void ScLayerRuntime::bind_host_apis(const ArkModContext* ctx,
                                    const ArkGameplayVisualsAPI* visuals_api,
                                    const ArkGraphicsPostAPI* graphics_post_api,
                                    const ArkUiTreeAPI* ui_api) noexcept {
    if ((attached_ || renderer_cb_token_) &&
        (ctx_ != ctx || visuals_api_ != visuals_api || graphics_post_api_ != graphics_post_api || ui_api_ != ui_api)) {
        teardown();
    }
    ctx_ = ctx;
    visuals_api_ = visuals_api;
    graphics_post_api_ = graphics_post_api;
    ui_api_ = ui_api;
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
    pending_renderer_rebuild_ = false;

    if (!graph) return true;

    const auto& ctrls = graph->controller_nodes();
    nodes_.reserve(ctrls.size());
    std::vector<int32_t> graph_to_entry(graph->node_count(), -1);

    size_t track_count = 0;
    for (uint32_t nid : ctrls) {
        if (!graph->node_is_runnable(nid)) continue;
        ScControllerDescriptor desc{};
        if (!parse_controller_descriptor(graph->node_type(nid), desc)) continue;

        LayerNode ln{};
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
        ln.has_color = fill_refs(ark_scenecontrol::ScModuleId::Color, ln.color_refs, 7);
        ln.has_layer = fill_refs(ark_scenecontrol::ScModuleId::Layer, ln.layer_refs, 3);
        ln.has_rect = fill_refs(ark_scenecontrol::ScModuleId::Rect, ln.rect_refs, 8);
        ln.has_texture = fill_refs(ark_scenecontrol::ScModuleId::Texture, ln.tex_refs, 4);
        ln.has_track = fill_refs(ark_scenecontrol::ScModuleId::Track, ln.track_refs, 6);
        if (ln.has_track) {
            // A GLProgramState can be shared by sprites using the same GLProgram.
            // Keep a distinct key per track and reuse the same ordinals across songs.
            ln.track_program = "ark.sc.track." + std::to_string(track_count++);
            ark_scenecontrol::ScModuleSpan span{};
            if (ln.desc.is_clone && graph->module_span(nid, ark_scenecontrol::ScModuleId::Track, &span) &&
                span.prop_count >= 7) {
                const auto skin = graph->property_string(nid, span.first_prop + 6);
                if (iequals(skin, "light")) ln.track_skin = "img/track.png";
                else if (iequals(skin, "conflict") || iequals(skin, "dark")) ln.track_skin = "img/track_dark.png";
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
                // Persistent native targets cannot be reparented.
                if (nodes_[i].desc.kind != ScLayerNodeKind::NativeTarget) {
                    nodes_[i].parent_idx = pe;
                }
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
        if (ln.parent_idx >= 0) {
            const LayerNode& p = nodes_[static_cast<size_t>(ln.parent_idx)];
            if (p.desc.kind == ScLayerNodeKind::SelfCanvas ||
                p.desc.native_target_id == ARK_VISUAL_TARGET_JACKET ||
                p.desc.native_target_id == ARK_VISUAL_TARGET_JACKET_BG ||
                p.desc.native_target_id == ARK_VISUAL_TARGET_WORLD_CANVAS ||
                p.desc.native_target_id == ARK_VISUAL_TARGET_SCREEN_CANVAS ||
                p.desc.native_target_id == ARK_VISUAL_TARGET_CAMERA_CANVAS) {
                ln.desc.render_space = p.desc.render_space;
            }
        }
        ln.camera_mask = camera_mask_for_space_and_layer(ln.desc.render_space, ln.sort_layer);
        ln.global_z = global_z_for_space_and_layer(ln.desc.render_space, ln.sort_layer, ln.local_z);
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
            ln.native_plain_text = true;
            diagnostics_.push_back({ln.graph_node_id, "text", ScBlendDiagnosticCode::None,
                                    "Font rasterizer unavailable; using native plain text without TMP styles"});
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
    if (nodes_[child_entry_idx].desc.kind == ScLayerNodeKind::NativeTarget) return false;

    const int32_t prev = nodes_[child_entry_idx].parent_idx;
    // Raw native reparenting would leave the bridge's ownership tree stale.
    if (parent_entry_idx < -1 || (nodes_[child_entry_idx].self_handle && prev != parent_entry_idx)) return false;
    nodes_[child_entry_idx].parent_idx = parent_entry_idx;
    if (!rebuild_topo_order()) {
        nodes_[child_entry_idx].parent_idx = prev;
        (void)rebuild_topo_order();
        return false;
    }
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
    if (node.parent_idx >= 0 && static_cast<size_t>(node.parent_idx) < nodes_.size()) {
        const LayerNode& p = nodes_[static_cast<size_t>(node.parent_idx)];
        if (p.desc.kind == ScLayerNodeKind::NativeTarget && p.native_handle.node_handle != 0) {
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

bool ScLayerRuntime::attach_to_scene() {
    if (attached_ && !pending_attachments_) return true;
    if (!ctx_ || nodes_.empty()) return false;

    for (auto& cache : jackets_) cache = {};
    camera_plane_ = {};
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

        // Self-created sprite / image / text / canvas
        if (!graphics_post_api_ || !graphics_post_api_->create_textured_sprite) continue;
        const uint64_t parent_h = resolve_parent_handle_for_node(ln);
        if (parent_h == 0) continue;

        ArkSpriteCreateDesc sdesc{};
        sdesc.struct_size = static_cast<uint32_t>(sizeof(sdesc));
        sdesc.flags = ARK_SPRITE_CREATE_CASCADE_COLOR | ARK_SPRITE_CREATE_CASCADE_OPACITY |
                      ARK_SPRITE_CREATE_EXPLICIT_BLEND;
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
        if (ln.desc.kind == ScLayerNodeKind::SelfCanvas || ln.native_plain_text) {
            sdesc.flags |= (ARK_API_HAS_FIELD(graphics_post_api_, ArkGraphicsPostAPI, set_node_order) &&
                            graphics_post_api_->set_node_order) ? ARK_SPRITE_CREATE_CONTAINER :
                                                                  ARK_SPRITE_CREATE_SOLID_COLOR;
        }

        std::string resolved_asset;
        const char* asset_path = "img/white.png";
        if ((ln.desc.kind == ScLayerNodeKind::SelfSprite || ln.desc.kind == ScLayerNodeKind::SelfImage) &&
            !ln.desc.asset_or_font.empty()) {
            resolved_asset = resolve_sprite_asset_path(ln.desc.asset_or_font, song_dir_);
            if (resolved_asset.empty()) continue;
            asset_path = resolved_asset.c_str();
        }

        uint64_t out_h = 0;
        if (graphics_post_api_->create_textured_sprite(ctx_, parent_h, asset_path, &sdesc, &out_h) ==
                ARK_GRAPHICS_POST_OK &&
            out_h != 0) {
            ln.self_handle = out_h;
            any_attached = true;
            apply_blend_material_with_fallback(ln);
        }
    }

    pending_attachments_ = false;
    for (auto& ln : nodes_) {
        if (ln.self_handle || ln.native_handle.target_id != ARK_VISUAL_TARGET_NONE) continue;
        pending_attachments_ = true;
        if (!ln.attach_warning) {
            ln.attach_warning = true;
            diagnostics_.push_back({ln.graph_node_id, ln.desc.native_target_name.empty() ? ln.desc.asset_or_font :
                                   ln.desc.native_target_name, ScBlendDiagnosticCode::None,
                                   "Target, parent or resource unavailable; attachment pending"});
        }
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
    if (!force && layer == node.sort_layer && sort == node.local_z) return true;
    const float z = global_z_for_space_and_layer(node.desc.render_space, layer, sort);
    const auto mask = camera_mask_for_space_and_layer(node.desc.render_space, layer);
    const uint64_t handle = node.self_handle ? node.self_handle : node.native_handle.node_handle;
    const bool supported = graphics_post_api_ &&
                           ARK_API_HAS_FIELD(graphics_post_api_, ArkGraphicsPostAPI, set_node_order) &&
                           graphics_post_api_->set_node_order;
    if (handle && supported &&
        graphics_post_api_->set_node_order(ctx_, handle, sort, z, mask) != ARK_GRAPHICS_POST_OK) {
        if (!node.order_warning) {
            diagnostics_.push_back({node.graph_node_id, node.desc.native_target_name,
                                    ScBlendDiagnosticCode::None, "Layer order write failed; retrying"});
            node.order_warning = true;
        }
        return false;
    }
    if (handle && !supported && (layer != node.sort_layer || sort != node.local_z)) {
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
    node.local_z = sort;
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
    vec2 uv = fract((v_texCoord + u_arkUvTransform.xy) * u_arkUvTransform.zw);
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
    return api->set_handle_uniform_vec4(ctx_, h, "u_arkUvTransform", uv(0), uv(1), uv(2), uv(3)) ==
               ARK_GRAPHICS_POST_OK &&
           api->set_handle_uniform_vec4(ctx_, h, "u_scEdges", alpha(0), alpha(1),
                                        (node.native_handle.flags & ARK_VISUAL_TARGET_HANDLE_FLAG_PREMULTIPLIED) ?
                                        1.0f : 0.0f, 0.0f) == ARK_GRAPHICS_POST_OK &&
           api->set_handle_uniform_vec4(ctx_, h, "u_scLanes", alpha(2), alpha(3), alpha(4), alpha(5)) ==
               ARK_GRAPHICS_POST_OK;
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
    const uint64_t txt_rev = (node.has_text && node.text_refs[2] != ark_scenecontrol::kInvalidNode)
                                 ? graph.text_revision(node.text_refs[2])
                                 : 0ULL;

    const bool changed = force || !node.state_pushed ||
                         node.last_viewport != viewport_revision_ ||
                         track_rev != node.last_track_rev || tex_rev != node.last_tex_rev ||
                         act_rev != node.last_active_rev ||
                         pos_rev != node.last_pos_rev ||
                         col_rev != node.last_color_rev ||
                         lyr_rev != node.last_layer_rev ||
                         txt_rev != node.last_text_rev;
    if (!changed) return;

    // Swap any custom cloned track skin before building ArkNativeTargetState so
    // resolution-compensation scale is stored in GameplayVisualsService and survives
    // subsequent reproject_track_targets() passes.
    if (node.has_track) {
        apply_track_skin_if_needed(node);
    }

    ArkNativeTargetState st{};
    st.struct_size = static_cast<uint32_t>(sizeof(st));

    const bool active = (node.active_ref == ark_scenecontrol::kInvalidNode) ||
                        (graph.number_value_or(node.active_ref, 1.0f) >= 0.5f);
    node.active = active;
    st.state_mask |= ARK_VISUAL_TARGET_STATE_VISIBLE;
    st.visible = active ? 1u : 0u;

    if (node.has_pos) {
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
                                          st.scale_x, st.scale_y, st.scale_z, world);
            st.pos_x = world.pos_x;
            st.pos_y = world.pos_y;
            st.pos_z = world.pos_z;
            st.rot_x = world.rot_x;
            st.rot_y = world.rot_y;
            st.rot_z = world.rot_z;
        } else {
            // The original HUD already has a native anchor. Apply the Unity canvas
            // offset relative to the captured position, never to last frame's result.
            const float scale = compute_canvas_scale(viewport_);
            st.pos_x *= scale;
            st.pos_y *= scale;
            st.pos_z *= scale;
            st.state_mask |= ARK_VISUAL_TARGET_STATE_ANCHORED_OFFSET;
        }
        if (node.desc.native_target_id == ARK_VISUAL_TARGET_BEATLINES) {
            st.state_mask |= ARK_VISUAL_TARGET_STATE_SCALE_X;
        } else {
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
        st.state_mask |= ARK_VISUAL_TARGET_STATE_LOCAL_Z | ARK_VISUAL_TARGET_STATE_GLOBAL_Z;
        node.last_text_rgba = st.color_rgba;
    }

    if (node.has_text && node.text_refs[2] != ark_scenecontrol::kInvalidNode &&
        (!node.text_initialized || txt_rev != node.last_text_rev)) {
        const std::string_view raw_tv = graph.text_value(node.text_refs[2]);
        const size_t n = decode_tmp_layout_tags_into(
            raw_tv, text_scratch_.data(), text_scratch_.size(), 0u, nullptr);
        (void)n;
        st.text_utf8 = text_scratch_.data();
        st.state_mask |= ARK_VISUAL_TARGET_STATE_TEXT;
    }

    const auto status = visuals_api_->apply_native_target_state(ctx_, &node.native_handle, &st);
    if (status != ARK_GAMEPLAY_VISUALS_OK) {
        node.state_pushed = false;
        if (status == ARK_GAMEPLAY_VISUALS_NOT_FOUND || status == ARK_GAMEPLAY_VISUALS_NO_ACTIVE_SCENE) {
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
    if (st.state_mask & ARK_VISUAL_TARGET_STATE_TEXT) node.text_initialized = true;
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
    if (active_changed || pos_rev != node.last_pos_rev || rect_rev != node.last_rect_rev ||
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
            resolve_world_space_transform(tx, ty, tz, rx, ry, rz, sx, sy, sz, wt);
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
                resolve_rect_transform(parent_rect, viewport_, ri, node.resolved_rect);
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
                        node.resolved_rect.scale_x, node.resolved_rect.scale_y, node.resolved_rect.scale_z);
                } else if (ui_api_->set_handle_position) {
                    (void)ui_api_->set_handle_position(node.self_handle,
                                                       node.resolved_rect.pos_x,
                                                       node.resolved_rect.pos_y);
                }
                if (node.has_rect && ui_api_->size_handle_sprite &&
                    node.resolved_rect.width > 0.0f && node.resolved_rect.height > 0.0f) {
                    (void)ui_api_->size_handle_sprite(node.self_handle,
                                                      node.resolved_rect.width,
                                                      node.resolved_rect.height);
                }
            }
        }
        const auto& rect = node.resolved_rect;
        if (rect.width != previous.width || rect.height != previous.height ||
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
            const uint8_t op = node.blend_plan.premultiply_zero_alpha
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
        const float fsz = (node.text_refs[0] != ark_scenecontrol::kInvalidNode)
                              ? graph.number_value_or(node.text_refs[0], node.desc.default_font_size)
                              : node.desc.default_font_size;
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
            const std::string& font = !node.custom_font.empty() ? node.custom_font : node.desc.asset_or_font;
            rdesc.font_vfs_path = font.empty() ? nullptr : font.c_str();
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

            ScRichTextDocument plain;
            if (node.native_plain_text) {
                ScRichTextParseOptions options{};
                options.max_codepoints = rdesc.max_chars;
                if (!parse_tmp_rich_text(raw_text, options, plain)) return;
                rdesc.text_utf8 = plain.plain_utf8.c_str();
                rdesc.text_len = plain.plain_utf8.size();
                rdesc.flags = 0;
            }

            uint32_t pw = 0, ph = 0;
            if (graphics_post_api_->rasterize_rich_text_to_sprite(ctx_, node.self_handle, &rdesc, &pw, &ph) ==
                ARK_GRAPHICS_POST_OK) {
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

bool ScLayerRuntime::update_frame(const ark_scenecontrol::ScGraph* graph, bool discontinuity) noexcept {
    if (!graph || nodes_.empty()) return true;
    if (!attached_ || pending_attachments_) {
        if (!attach_to_scene()) return false;
    }

    const bool renderer_rebuilt = pending_renderer_rebuild_;
    const bool force = discontinuity || renderer_rebuilt;
    pending_renderer_rebuild_ = false;

    for (auto& cache : jackets_) cache.queried = false;
    camera_plane_.queried = false;
    ScResolvedRect root_rect{};
    resolve_root_canvas_rect(viewport_, /*use_safe_area=*/false, root_rect);

    for (size_t idx : topo_order_) {
        LayerNode& ln = nodes_[idx];
        if (ln.desc.kind == ScLayerNodeKind::NativeTarget) {
            apply_native_node_frame(ln, *graph, force);
        } else {
            if (renderer_rebuilt && ln.self_handle != 0 && ln.blend_plan.program_key) {
                apply_blend_material_with_fallback(ln);
            }
            const ScResolvedRect& parent_rect =
                (ln.parent_idx >= 0 && nodes_[static_cast<size_t>(ln.parent_idx)].resolved_rect.width > 0.0f)
                    ? nodes_[static_cast<size_t>(ln.parent_idx)].resolved_rect
                    : root_rect;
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
            if (ln.self_handle != 0) {
                (void)graphics_post_api_->destroy_node(ctx_, ln.self_handle);
                ln.self_handle = 0;
            }
        }
    } else {
        for (auto& ln : nodes_) ln.self_handle = 0;
    }

    // 2. Restore 100% of attached native targets' baselines & destroy owned fallbacks
    if (ctx_ && visuals_api_ &&
        ARK_API_HAS_FIELD(visuals_api_, ArkGameplayVisualsAPI, release_native_visual_targets) &&
        visuals_api_->release_native_visual_targets) {
        (void)visuals_api_->release_native_visual_targets(ctx_);
    }

    for (auto& ln : nodes_) {
        ln.native_handle = ArkNativeVisualTargetHandle{};
        ln.state_pushed = false;
        ln.text_initialized = false;
        ln.has_uv_applied = false;
        ln.track_material_bound = false;
        ln.track_skin_applied = false;
        ln.track_skin_scale_x = 1.0f;
        ln.track_skin_scale_y = 1.0f;
        ln.track_skin_base_scale_x = 1.0f;
        ln.track_skin_base_scale_y = 1.0f;
    }

    for (auto& cache : jackets_) cache = {};
    camera_plane_ = {};
    scene_root_handle_ = 0;
    world_canvas_handle_ = 0;
    screen_canvas_handle_ = 0;
    camera_canvas_handle_ = 0;
    compiled_programs_.fill(false);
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
