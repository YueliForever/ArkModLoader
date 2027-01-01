#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_nodes.hpp"
#include "support/test_runtime_config.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "ark/core/loader.hpp"
#include "ark_gameplay_visuals_api.h"
#include "ark_graphics_post_api.h"
#include "ark_note_group_render_api.h"
#include "ark_ui_tree_api.h"
#include "game/resolved_bindings.hpp"
#include "game/views/cocos_views.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_visuals_service.hpp"
#include "graphics_service/graphics_post_service.hpp"
#include "host/runtime_host.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "ui_service/cocos_bridge.hpp"

extern "C" {
uint32_t ark_c11_phase2_visuals_abi_smoke_check(const ArkGameplayVisualsAPI* visuals_api,
                                                const ArkNoteGroupRenderAPI* notegroup_api);
uint32_t ark_c11_phase3_graphics_post_abi_smoke_check(const ArkGraphicsPostAPI* post_api);
int ark_test_cpp_p2_visuals_and_notegroup(const ArkHostAPI* host, const ArkModContext* ctx);
int ark_test_cpp_p3_graphics_post(const ArkHostAPI* host, const ArkModContext* ctx);
}

#include "../extensions/scenecontrol/compiler/sc_lua_compiler.hpp"
#include "../extensions/scenecontrol/core/sc_graph.hpp"
#include "../extensions/scenecontrol/runtime/sc_blend_modes.hpp"
#include "../extensions/scenecontrol/runtime/sc_layer_runtime.hpp"
#include "../extensions/scenecontrol/runtime/sc_rect_transform.hpp"
#include "../extensions/scenecontrol/runtime/sc_rich_text.hpp"

namespace ark::tests {

void sc_test_begin_alloc_counting() noexcept;
uint64_t sc_test_end_alloc_counting() noexcept;

namespace {

constexpr float kEps = 1e-3f;

bool near_f(float a, float b, float eps = kEps) noexcept {
    return std::fabs(a - b) <= eps;
}

class P3TestOnlineSyncIsolator final : public runtime::OnlineSyncIsolator {
public:
    bool hooks_ready = true;

    runtime::IsolationRuntimeStatus runtime_status() const override {
        auto st = OnlineSyncIsolator::runtime_status();
        if (hooks_ready) {
            st.result_builders_hooked = 5;
            st.online_eligible_hooked = true;
            st.normal_submit_hooked = true;
            st.result_submits_hooked = 7;
            st.http_send_guard_hooked = true;
            st.cloud_scores_hooked = true;
            st.cloud_clears_hooked = true;
            st.score_manager_save_score_hooked = true;
            st.score_manager_save_clear_hooked = true;
        }
        return st;
    }
};

struct P3DummyModCtx {
    uint64_t magic = 0x53435033ULL;
};

// Lightweight ArkUiTreeAPI harness forwarding handle operations directly onto a CocosBridge instance.
struct P3UiApiHarness {
    static inline runtime::CocosBridge* s_bridge = nullptr;
    ArkUiTreeAPI table{};

    explicit P3UiApiHarness(runtime::CocosBridge* bridge) {
        s_bridge = bridge;
        table.api_version = ARK_UI_TREE_API_VERSION;
        table.struct_size = static_cast<uint32_t>(sizeof(ArkUiTreeAPI));
        table.set_handle_position = [](uint64_t h, float x, float y) -> bool {
            return s_bridge && s_bridge->set_position(h, x, y);
        };
        table.set_handle_scale = [](uint64_t h, float sx, float sy) -> bool {
            return s_bridge && s_bridge->set_scale(h, sx, sy);
        };
        table.set_handle_rotation = [](uint64_t h, float deg) -> bool {
            return s_bridge && s_bridge->set_rotation(h, deg);
        };
        table.set_handle_anchor = [](uint64_t h, float ax, float ay) -> bool {
            return s_bridge && s_bridge->set_anchor(h, ax, ay);
        };
        table.set_handle_opacity = [](uint64_t h, uint8_t op) -> bool {
            return s_bridge && s_bridge->set_opacity(h, op);
        };
        table.set_handle_visible = [](uint64_t h, bool vis) -> bool {
            return s_bridge && s_bridge->set_visible(h, vis);
        };
        table.size_handle_sprite = [](uint64_t h, float w, float h_val) -> bool {
            return s_bridge && s_bridge->set_content_size(h, w, h_val);
        };
        table.set_handle_transform_3d = [](uint64_t h, uint32_t kind, float x, float y, float z) -> bool {
            return s_bridge && kind <= 2u &&
                   s_bridge->set_transform_3d(h, static_cast<ArkNodeTransform3D>(kind), ArkVec3{x, y, z});
        };
    }

    ~P3UiApiHarness() { s_bridge = nullptr; }
};

} // namespace

// -----------------------------------------------------------------------------
// P3-3a: RectTransform multi-resolution (16:9, 4:3, 21:9 notched), JacketAnchor,
//        CameraCanvas & WorldCanvas layout conversion
// -----------------------------------------------------------------------------
void test_p3_rect_transform_multi_resolution() {
    using namespace ark_scenecontrol_ext;

    // Check the two stock Unity scalers, then exercise an explicit height-matched descriptor.
    auto vp169 = ScViewportMetrics::make_16_by_9(1280.0f, 720.0f);
    ARK_CHECK(near_f(compute_canvas_scale(vp169), 1280.0f / 2048.0f));
    ARK_CHECK(near_f(compute_hud_scale(vp169), 1.0f));
    ARK_CHECK(near_f(background_perspective_scale(vp169, 0), 1.0f));
    ARK_CHECK(near_f(background_perspective_scale(vp169, 900), 0.5785f, 0.001f));
    ARK_CHECK(near_f(background_perspective_scale(ScViewportMetrics::make_16_by_9(2560, 1440), 900),
                     background_perspective_scale(vp169, 900)));
    ARK_CHECK(background_perspective_scale(vp169, -2000) == 0);
    vp169.reference_width = 1920;
    vp169.reference_height = 1080;
    vp169.match_width_or_height = 1;
    ARK_CHECK(near_f(compute_canvas_scale(vp169), 720.0f / 1080.0f));

    ScRectTransformInput centered{};
    centered.rect_w = 300.0f;
    centered.rect_h = 150.0f;
    centered.anchor_min_x = 0.5f;
    centered.anchor_min_y = 0.5f;
    centered.anchor_max_x = 0.5f;
    centered.anchor_max_y = 0.5f;
    centered.pivot_x = 0.5f;
    centered.pivot_y = 0.5f;
    centered.anchored_x = 150.0f;
    centered.anchored_y = -90.0f;

    ScResolvedRect out{};
    resolve_screen_rect_transform(vp169, centered, out);
    ARK_CHECK(near_f(out.width, 200.0f));
    ARK_CHECK(near_f(out.height, 100.0f));
    ARK_CHECK(near_f(out.pos_x, 640.0f + 100.0f));
    ARK_CHECK(near_f(out.pos_y, 360.0f - 60.0f));
    ARK_CHECK(near_f(out.world_left, 640.0f));
    ARK_CHECK(near_f(out.world_right, 840.0f));
    ARK_CHECK(near_f(out.world_bottom, 250.0f));
    ARK_CHECK(near_f(out.world_top, 350.0f));

    // 2. 4:3 tablet (1024x768 -> height-matched scale = 768/1080) with top-left anchor & pivot (0, 1)
    auto vp43 = ScViewportMetrics::make_4_by_3(1024.0f, 768.0f);
    ARK_CHECK(near_f(compute_canvas_scale(vp43), 0.5f));
    ARK_CHECK(near_f(compute_hud_scale(vp43), std::sqrt(0.8f * 768.0f / 720.0f)));
    vp43.reference_width = 1920;
    vp43.reference_height = 1080;
    vp43.match_width_or_height = 1;
    const float sc43 = 768.0f / 1080.0f;
    ARK_CHECK(near_f(compute_canvas_scale(vp43), sc43));

    ScRectTransformInput top_left{};
    top_left.rect_w = 270.0f;
    top_left.rect_h = 135.0f;
    top_left.anchor_min_x = 0.0f;
    top_left.anchor_min_y = 1.0f;
    top_left.anchor_max_x = 0.0f;
    top_left.anchor_max_y = 1.0f;
    top_left.pivot_x = 0.0f;
    top_left.pivot_y = 1.0f;
    top_left.anchored_x = 54.0f;
    top_left.anchored_y = -27.0f;

    resolve_screen_rect_transform(vp43, top_left, out);
    ARK_CHECK(near_f(out.width, 270.0f * sc43));
    ARK_CHECK(near_f(out.height, 135.0f * sc43));
    ARK_CHECK(near_f(out.pos_x, 54.0f * sc43));
    ARK_CHECK(near_f(out.pos_y, 768.0f - 27.0f * sc43));
    ARK_CHECK(near_f(out.world_left, 54.0f * sc43));
    ARK_CHECK(near_f(out.world_top, 768.0f - 27.0f * sc43));

    // 3. 21:9 notched ultrawide (1680x720 with 88px left/right cutout)
    const auto vp219 = ScViewportMetrics::make_21_by_9_notched(1680.0f, 720.0f, 88.0f);
    ScRectTransformInput full_bleed{};
    full_bleed.anchor_min_x = 0.0f;
    full_bleed.anchor_min_y = 0.0f;
    full_bleed.anchor_max_x = 1.0f;
    full_bleed.anchor_max_y = 1.0f;
    full_bleed.rect_w = 0.0f;
    full_bleed.rect_h = 0.0f;
    full_bleed.use_size_delta = true;
    full_bleed.use_safe_area = false;
    resolve_screen_rect_transform(vp219, full_bleed, out);
    ARK_CHECK(near_f(out.width, 1680.0f));
    ARK_CHECK(near_f(out.height, 720.0f));
    ARK_CHECK(near_f(out.world_left, 0.0f));
    ARK_CHECK(near_f(out.world_right, 1680.0f));

    // Safe-area HUD mode clamps strictly inside [88, 1592]
    ScRectTransformInput hud_safe = full_bleed;
    hud_safe.use_safe_area = true;
    resolve_screen_rect_transform(vp219, hud_safe, out);
    ARK_CHECK(near_f(out.width, 1680.0f - 176.0f));
    ARK_CHECK(near_f(out.world_left, 88.0f));
    ARK_CHECK(near_f(out.world_right, 1680.0f - 88.0f));

    ARK_CHECK(camera_mask_for_space_and_layer(ScRenderSpace::World, ScSortLayer::Default) == 4u);
    ARK_CHECK(camera_mask_for_space_and_layer(ScRenderSpace::Screen, ScSortLayer::Background) == 8u);
    ARK_CHECK(camera_mask_for_space_and_layer(ScRenderSpace::Screen, ScSortLayer::UI) == 1u);

    // 4. JacketAnchor attachment
    ArkScreenRect2D jacket_rect{40.0f, 520.0f, 160.0f, 160.0f};
    ScRectTransformInput badge{};
    badge.rect_w = 60.0f;
    badge.rect_h = 60.0f;
    badge.anchor_min_x = 1.0f;
    badge.anchor_min_y = 0.0f;
    badge.anchor_max_x = 1.0f;
    badge.anchor_max_y = 0.0f;
    badge.pivot_x = 0.5f;
    badge.pivot_y = 0.5f;
    resolve_jacket_anchor_rect(jacket_rect, vp169, badge, out);
    ARK_CHECK(near_f(out.origin_x + out.width * 0.5f, 200.0f));
    ARK_CHECK(near_f(out.origin_y + out.height * 0.5f, 520.0f));

    // 5. CameraCanvas & WorldCanvas coordinate mappings
    ArkCameraPlane plane{};
    plane.struct_size = sizeof(plane);
    plane.half_width = 640.0f;
    plane.half_height = 360.0f;
    plane.units_per_point = 1.0f;
    resolve_camera_canvas_rect(plane, vp169, centered, out);
    ARK_CHECK(near_f(out.pos_x, 100.0f));
    ARK_CHECK(near_f(out.pos_y, -60.0f));

    ScWorldTransformResult wt{};
    resolve_world_space_transform(2.5f, 3.0f, -4.0f, 15.0f, 20.0f, -30.0f, 1.5f, 2.0f, 1.0f, wt);
    ARK_CHECK(near_f(wt.pos_x, -250.0f));
    ARK_CHECK(near_f(wt.pos_y, 300.0f));
    ARK_CHECK(near_f(wt.pos_z, -400.0f));
    ARK_CHECK(near_f(wt.rot_x, 15.0f));
    ARK_CHECK(near_f(wt.rot_y, -20.0f));
    ARK_CHECK(near_f(wt.rot_z, -30.0f));

    // Gameplay.unity: WorldCanvasRealign mirrors X and Z relative to the note space.
    resolve_world_space_transform(2.5f, 3, -4, 15, 20, -30, 1, 1, 1, wt, true);
    ARK_CHECK(near_f(wt.pos_x, 250) && near_f(wt.pos_z, 400));
    ARK_CHECK(near_f(wt.rot_x, -15) && near_f(wt.rot_y, -20) && near_f(wt.rot_z, 30));
}

// -----------------------------------------------------------------------------
// P3-3b: Pure C++20 TMP rich-text subset parser & UTF-8 boundary-safe truncation
// -----------------------------------------------------------------------------
void test_p3_rich_hud_widget_and_plain_restore() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;
    files::ScopedTempDir dir("sc_native_label");
    files::write_text_file(dir / "init.lua", R"(
        Scene.difficultyText.text = TextChannel.create()
            :addKey(0, "A<b>B</b>", "cn")
            :addKey(1000, "plain", "cn")
    )");
    ScLuaCompileOptions opts{};
    opts.scenecontrol_dir = dir.path().string();
    auto result = ScenecontrolLuaCompiler::compile(opts);
    ARK_CHECK(result.ok);
    struct NativeBridge final : CocosBridge {
        using CocosBridge::CocosBridge;
        bool has_native_cocos_nodes() const noexcept override { return true; }
    };
    auto ops = std::make_unique<MockNodeOps>();
    auto* label = ops->alloc_node("diff");
    label->text = "original";
    label->anchor = {1, 0.5f};
    label->size = {140, 47.22f};
    auto* scene = ops->alloc_node("scene");
    NativeBridge bridge(std::move(ops));
    P3UiApiHarness ui(&bridge);
    ui.table.raw_node_of = [](uint64_t h) { return P3UiApiHarness::s_bridge->raw_node_of(h); };
    ui.table.inspect_node = [](void* raw, ArkUiNodeInfo* out) {
        auto* n = static_cast<MockNode*>(raw);
        out->width = n->size.x;
        out->height = n->size.y;
        out->anchor_x = n->anchor.x;
        out->anchor_y = n->anchor.y;
        return true;
    };
    P3TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    isolator.begin_gameplay_session("native_label", scene);
    isolator.bind_result_run(scene, 999u, 77u, 2, 1u);
    GameplayVisualsServiceConfig config{};
    config.isolator = &isolator;
    config.cocos_bridge = &bridge;
    GameplayVisualsService visuals(config);
    GameplayVisualsService::MockCameraBinding camera{};
    camera.scene = scene;
    camera.run_id = 999u;
    visuals.set_mock_camera_binding_for_test(camera);
    visuals.set_mock_native_targets_for_test({
        {ARK_VISUAL_TARGET_SCENE, bridge.wrap_borrowed_node(scene, scene)},
        {ARK_VISUAL_TARGET_DIFFICULTY, bridge.wrap_borrowed_node(label, scene)},
    });
    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
    P3DummyModCtx dummy{};
    ScLayerRuntime rt;
    rt.bind_host_apis(reinterpret_cast<const ArkModContext*>(&dummy), &visuals.api_table(), &post.api_table(), &ui.table);
    ARK_CHECK(rt.bind_graph(&result.graph, ScViewportMetrics::make_16_by_9(2560, 1440)));
    ARK_CHECK(rt.attach_to_scene());
    ScContext frame{};
    ARK_CHECK(result.graph.sample(frame) && rt.update_frame(&result.graph, true));
    ARK_CHECK(label->text.empty() && label->children.size() == 1);
    const auto* root = label->children.front();
    ARK_CHECK(root->visible && root->children.size() >= 2);
    ARK_CHECK(root->children[0]->children.size() == 1);
    const auto* a = root->children[0]->children.front();
    ARK_CHECK(a->text == "A" && near_f(a->scale.x, 30.0f / 24.0f));
    frame.timing = 1500;
    ARK_CHECK(result.graph.sample(frame) && rt.update_frame(&result.graph, false));
    ARK_CHECK(label->text == "plain" && !root->visible);
    rt.teardown();
    ARK_CHECK(post.managed_handle_count() == 0 && label->text == "original");
}

void test_p3_native_rich_text_runs() {
    using namespace ark_scenecontrol_ext;
    struct Node {
        std::string text, face;
        uint32_t rgba = 0;
        float x = 0, y = 0, size = 0, skew = 0, width = 0;
        bool visible = false;
    };
    static std::array<Node, 32> nodes;
    static unsigned created, destroyed;
    nodes = {};
    created = destroyed = 0;
    ArkGraphicsPostAPI gfx{};
    gfx.create_textured_sprite = [](const ArkModContext*, uint64_t, const char*, const ArkSpriteCreateDesc*, uint64_t* out) {
        *out = ++created;
        return ARK_GRAPHICS_POST_OK;
    };
    gfx.rasterize_rich_text_to_sprite = [](const ArkModContext*, uint64_t h, const ArkRichTextDesc* d,
                                          uint32_t* w, uint32_t* height) {
        auto& node = nodes.at(h);
        node.text.assign(d->text_utf8, d->text_len);
        node.face = d->font_vfs_path;
        node.rgba = d->base_rgba;
        node.size = d->font_size;
        if (w) *w = static_cast<uint32_t>(node.text.size() * d->font_size / 2);
        if (height) *height = static_cast<uint32_t>(d->font_size);
        return ARK_GRAPHICS_POST_OK;
    };
    gfx.set_node_order = [](const ArkModContext*, uint64_t, int32_t, float, uint32_t) { return ARK_GRAPHICS_POST_OK; };
    gfx.destroy_node = [](const ArkModContext*, uint64_t) { ++destroyed; return ARK_GRAPHICS_POST_OK; };
    gfx.set_handle_color = [](const ArkModContext*, uint64_t, uint8_t, uint8_t, uint8_t) { return ARK_GRAPHICS_POST_OK; };
    ArkUiTreeAPI ui{};
    ui.set_handle_visible = [](uint64_t h, bool v) { nodes.at(h).visible = v; return true; };
    ui.set_handle_position = [](uint64_t h, float x, float y) { nodes.at(h).x = x; nodes.at(h).y = y; return true; };
    ui.set_handle_opacity = [](uint64_t, uint8_t) { return true; };
    ui.set_handle_skew = [](uint64_t h, float x, float) { nodes.at(h).skew = x; return true; };
    ui.size_handle_sprite = [](uint64_t h, float w, float) { nodes.at(h).width = w; return true; };

    ScTextLayout layout;
    ArkRichTextDesc d{};
    d.struct_size = sizeof(d);
    d.base_rgba = 0xffffff80u;
    d.font_vfs_path = "regular";
    d.font_size = 20;
    d.max_width = 100;
    d.max_height = 160;
    d.flags = ARK_RICH_TEXT_FLAG_WORD_WRAP;
    d.h_align = ARK_RICH_TEXT_ALIGN_CENTER;
    const auto draw = [&](std::string_view s) {
        d.text_utf8 = s.data();
        d.text_len = s.size();
        return layout.draw(nullptr, gfx, ui, 0, d, 2, 0, 1, "bold");
    };
    constexpr auto sample = "A<color=#FF0000><size=150%><i><b><u>BC</u></b></i></size></color><br><s>D</s>";
    ARK_CHECK(draw(sample));
    ARK_CHECK(nodes[0].text.empty() && layout.labels.size() == 3 && layout.rules.size() == 2);
    ARK_CHECK(nodes[1].text == "A" && nodes[1].face == "regular" && nodes[1].x == 30);
    ARK_CHECK(nodes[2].text == "BC" && nodes[2].face == "bold" && nodes[2].size == 30);
    ARK_CHECK(nodes[2].skew != 0 && nodes[2].rgba == 0xff000080u);
    ARK_CHECK(nodes[3].text == "D" && nodes[3].y < nodes[1].y && nodes[3].x == 45);
    ARK_CHECK(nodes[4].width == 30 && nodes[5].width == 10);
    ARK_CHECK(draw("plain") && nodes[0].text == "plain");
    for (unsigned i = 1; i <= created; ++i) ARK_CHECK(!nodes[i].visible);
    ARK_CHECK(draw(sample) && created == 5);
    d.max_width = 32;
    ARK_CHECK(draw("abc def") && nodes[1].text == "abc" && nodes[2].text == "def");
    ARK_CHECK(nodes[1].y > nodes[2].y && !nodes[3].visible && nodes[2].skew == 0);
    layout.release(nullptr, gfx);
    ARK_CHECK(created == destroyed && layout.labels.empty() && layout.rules.empty());
}

void test_p3_tmp_rich_text_parser_edge_cases() {
    using namespace ark_scenecontrol_ext;

    // 1. Nested <color>, <b>, <i>, <u>, <s>, <size>, <alpha>, <br>, <nbsp>, <zwsp>, <noparse>
    const std::string_view sample =
        "A<color=#FF0000>B<b><color=cyan>C</color>D</b></color>"
        "<size=150%>E<size=+10>F</size></size>"
        "<alpha=#80>G</alpha>"
        "<br>H<nbsp>I<zwsp>J\r\n"
        "<noparse><b><color=#00FF00><br></noparse><i>K</i>";

    ScRichTextParseOptions opts{};
    opts.base_rgba = 0xFFFFFFFFu;
    opts.base_font_size = 40.0f;
    ScRichTextDocument doc{};
    ARK_CHECK(parse_tmp_rich_text(sample, opts, doc));
    ARK_CHECK(doc.has_markup);
    ARK_CHECK(!doc.truncated);
    ARK_CHECK(is_valid_utf8(doc.plain_utf8));
    ARK_CHECK(doc.line_count == 3u); // <br> + \r\n (NOT the <br> inside <noparse>!)

    // Check literal <noparse> contents preserved verbatim
    ARK_CHECK(doc.plain_utf8.find("<b><color=#00FF00><br>") != std::string::npos);
    // Check NBSP (U+00A0 = C2 A0) and ZWSP (U+200B = E2 80 8B) decoded
    ARK_CHECK(doc.plain_utf8.find("H\xC2\xA0I\xE2\x80\x8BJ") != std::string::npos);

    // Verify nested spans:
    //  'A': white 40
    //  'B': red 40
    //  'C': cyan 40 bold
    //  'D': red 40 bold (stack restored!)
    //  'E': white 60 (150% of 40)
    //  'F': white 70 (+10)
    //  'G': white alpha 0x80
    //  'K': white 40 italic
    auto find_span_for = [&](std::string_view needle) -> const ScRichTextSpan* {
        const size_t pos = doc.plain_utf8.find(needle);
        if (pos == std::string::npos) return nullptr;
        for (const auto& sp : doc.spans) {
            if (pos >= sp.byte_offset && pos < sp.byte_offset + sp.byte_len) return &sp;
        }
        return nullptr;
    };
    const auto* sp_a = find_span_for("A");
    const auto* sp_b = find_span_for("B");
    const auto* sp_c = find_span_for("C");
    const auto* sp_d = find_span_for("D");
    const auto* sp_e = find_span_for("E");
    const auto* sp_f = find_span_for("F");
    const auto* sp_g = find_span_for("G");
    const auto* sp_k = find_span_for("K");
    ARK_CHECK(sp_a && sp_a->style.rgba == 0xFFFFFFFFu && !sp_a->style.bold);
    ARK_CHECK(sp_b && sp_b->style.rgba == 0xFF0000FFu && !sp_b->style.bold);
    ARK_CHECK(sp_c && sp_c->style.rgba == 0x00FFFFFFu && sp_c->style.bold);
    ARK_CHECK(sp_d && sp_d->style.rgba == 0xFF0000FFu && sp_d->style.bold);
    ARK_CHECK(sp_e && near_f(sp_e->style.font_size, 60.0f));
    ARK_CHECK(sp_f && near_f(sp_f->style.font_size, 70.0f));
    ARK_CHECK(sp_g && (sp_g->style.rgba & 0xFFu) == 0x80u);
    ARK_CHECK(sp_k && sp_k->style.italic && sp_k->style.rgba == 0xFFFFFFFFu);

    // 2. Malformed / unmatched / unclosed tags never underflow or crash
    const std::string_view broken = "</b></color></size></alpha><color=notacolor><unknown>hi<color=#0F0";
    ARK_CHECK(parse_tmp_rich_text(broken, opts, doc));
    ARK_CHECK(doc.plain_utf8.find("hi") != std::string::npos);

    // 3. Strict UTF-8 multi-byte boundary-safe truncation (ASCII + 3B CJK + 4B Emoji + NBSP)
    const std::string utf8_mix = "Hi\xE5\x85\x89\xE4\xB8\x8E\xE5\xAF\xB9\xE7\xAB\x8B\xF0\x9F\x8E\xB5\xF0\x9F\x92\xAB";
    ARK_CHECK(is_valid_utf8(utf8_mix));
    for (size_t cap = 1; cap <= utf8_mix.size() + 2; ++cap) {
        bool trunc = false;
        const std::string_view cut = truncate_utf8_safe(utf8_mix, cap, 0u, &trunc);
        ARK_CHECK(cut.size() <= cap);
        ARK_CHECK(is_valid_utf8(cut));
        if (cap < utf8_mix.size()) ARK_CHECK(trunc);
        else ARK_CHECK(!trunc);

        ScRichTextParseOptions topts = opts;
        topts.max_bytes = cap;
        ARK_CHECK(parse_tmp_rich_text("<color=#123456>" + utf8_mix + "</color>", topts, doc));
        ARK_CHECK(doc.plain_utf8.size() <= cap);
        ARK_CHECK(is_valid_utf8(doc.plain_utf8));
    }

    // Codepoint truncation check: 2 ASCII + 4 CJK + 2 Emoji = 8 codepoints; limit to 5 -> "Hi光与对"
    ScRichTextParseOptions cp_opts = opts;
    cp_opts.max_codepoints = 5u;
    ARK_CHECK(parse_tmp_rich_text("<b>" + utf8_mix + "</b>", cp_opts, doc));
    ARK_CHECK(doc.truncated);
    ARK_CHECK(doc.codepoint_count == 5u);
    ARK_CHECK(doc.plain_utf8 == "Hi\xE5\x85\x89\xE4\xB8\x8E\xE5\xAF\xB9");
    ARK_CHECK(is_valid_utf8(doc.plain_utf8));

    // 4. Zero-alloc layout decoder into stack buffer
    char buf[16]{};
    bool ltrunc = false;
    const size_t n = decode_tmp_layout_tags_into("A<br>B<nbsp>C<noparse><br></noparse>", buf, sizeof(buf), 0u, &ltrunc);
    ARK_CHECK(n < sizeof(buf) && buf[n] == '\0');
    ARK_CHECK(is_valid_utf8(std::string_view(buf, n)));
    ARK_CHECK(std::string_view(buf, n) == "A\nB\xC2\xA0" "C<br>");
    ARK_CHECK(!ltrunc);
}

// -----------------------------------------------------------------------------
// P3-3c: 22 Blend modes tiering, FBFetch / GrabPass disjointness proof & honest degradation
// -----------------------------------------------------------------------------
void test_p3_blend_modes_tiering_fbfetch_grabpass_and_degradation() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // 1. Parse all 22 modes + "add"/"fastadd" alias
    bool known = false;
    ARK_CHECK(parse_sc_blend_mode("add", &known) == ScBlendMode::Add && known);
    ARK_CHECK(parse_sc_blend_mode("FASTADD", &known) == ScBlendMode::Add && known);
    ARK_CHECK(parse_sc_blend_mode("unknown_mat", &known) == ScBlendMode::Default && !known);

    size_t tier1_cnt = 0;
    size_t tier2_cnt = 0;
    const uint32_t caps_full =
        ARK_GRAPHICS_POST_CAP_BLEND_FUNC | ARK_GRAPHICS_POST_CAP_BLEND_EQUATION |
        ARK_GRAPHICS_POST_CAP_CUSTOM_SHADER | ARK_GRAPHICS_POST_CAP_FB_FETCH;
    const uint32_t caps_no_fb =
        ARK_GRAPHICS_POST_CAP_BLEND_FUNC | ARK_GRAPHICS_POST_CAP_BLEND_EQUATION |
        ARK_GRAPHICS_POST_CAP_CUSTOM_SHADER;

    for (size_t i = 0; i < kScBlendModeCount; ++i) {
        const auto m = static_cast<ScBlendMode>(i);
        const std::string_view name = sc_blend_mode_name(m);
        bool k = false;
        ARK_CHECK(parse_sc_blend_mode(name, &k) == m && k);

        if (sc_blend_mode_tier(m) == ScBlendTier::Tier1Hardware) {
            ++tier1_cnt;
            const auto plan = resolve_blend_plan(m, caps_no_fb, 15.0f, false);
            ARK_CHECK(plan.strategy == ScBlendStrategy::HardwareBlend);
            ARK_CHECK(!plan.degraded);
            if (m == ScBlendMode::Exclusion) {
                ARK_CHECK(plan.blend_src == 0x0307u && plan.blend_dst == 0x0301u && plan.premultiply_zero_alpha);
            }
            if (m == ScBlendMode::FastDarken) ARK_CHECK(plan.blend_equation == ARK_BLEND_EQ_MIN);
            if (m == ScBlendMode::FastLighten) ARK_CHECK(plan.blend_equation == ARK_BLEND_EQ_MAX);
        } else {
            ++tier2_cnt;
            // With FBFetch -> single-pass in-place even at global_z != 0 & overlapping draws
            const auto fb_plan = resolve_blend_plan(m, caps_full, 25.0f, false);
            ARK_CHECK(fb_plan.strategy == ScBlendStrategy::FramebufferFetchSinglePass);
            ARK_CHECK(!fb_plan.degraded && fb_plan.program_key != nullptr);
            const std::string fb_ext = build_blend_fragment_shader(m, fb_plan.strategy, false);
            const std::string fb_arm = build_blend_fragment_shader(m, fb_plan.strategy, true);
            ARK_CHECK(fb_ext.find("GL_EXT_shader_framebuffer_fetch") != std::string::npos);
            ARK_CHECK(fb_ext.find("gl_LastFragData[0]") != std::string::npos);
            ARK_CHECK(fb_arm.find("GL_ARM_shader_framebuffer_fetch") != std::string::npos);

            // Without FBFetch, global_z == 0 & draws_disjoint == true -> GrabPassScratch
            const auto gp_plan = resolve_blend_plan(m, caps_no_fb, 0.0f, true);
            ARK_CHECK(gp_plan.strategy == ScBlendStrategy::GrabPassScratch);
            ARK_CHECK(!gp_plan.degraded && gp_plan.program_key != nullptr);
            const std::string gp_frag = build_blend_fragment_shader(m, gp_plan.strategy, false);
            ARK_CHECK(gp_frag.find("u_arkGrabTex") != std::string::npos);

            // Without FBFetch, global_z != 0 -> HonestDegradedHardware + diagnostic
            const auto nz_plan = resolve_blend_plan(m, caps_no_fb, 10.0f, true);
            ARK_CHECK(nz_plan.strategy == ScBlendStrategy::HonestDegradedHardware);
            ARK_CHECK(nz_plan.degraded);
            ARK_CHECK(nz_plan.diagnostic_code == ScBlendDiagnosticCode::NoFbFetchNonZeroGlobalZ);
            ARK_CHECK(!nz_plan.diagnostic_reason.empty());

            // Without FBFetch, global_z == 0 & overlapping draws -> HonestDegradedHardware + diagnostic
            const auto ov_plan = resolve_blend_plan(m, caps_no_fb, 0.0f, false);
            ARK_CHECK(ov_plan.strategy == ScBlendStrategy::HonestDegradedHardware);
            ARK_CHECK(ov_plan.degraded);
            ARK_CHECK(ov_plan.diagnostic_code == ScBlendDiagnosticCode::NoFbFetchOverlappingDraws);
            ARK_CHECK(!ov_plan.diagnostic_reason.empty());
        }
    }
    ARK_CHECK(tier1_cnt == 7u && tier2_cnt == 15u && (tier1_cnt + tier2_cnt) == 22u);

    // FastDarken without GL_MIN degrades honestly unless FBFetch available
    const auto fd_deg = resolve_blend_plan(ScBlendMode::FastDarken, ARK_GRAPHICS_POST_CAP_BLEND_FUNC, 0.0f, true);
    ARK_CHECK(fd_deg.strategy == ScBlendStrategy::HonestDegradedHardware);
    ARK_CHECK(fd_deg.diagnostic_code == ScBlendDiagnosticCode::BlendEquationUnavailable);

    // 2. Real ScGraph::draws_disjoint() integration inside ScLayerRuntime (disjoint vs overlapping)
    auto compile_two_overlay_sprites = [](const std::string& lua_body) {
        const std::string tmp = "build/test_tmp_p3_blend_disjoint";
        std::error_code ec;
        std::filesystem::remove_all(tmp, ec);
        std::filesystem::create_directories(tmp, ec);
        {
            std::ofstream ofs(tmp + "/init.lua", std::ios::binary);
            ofs << lua_body;
        }
        ScLuaCompileOptions copts{};
        copts.scenecontrol_dir = tmp;
        auto res = ScenecontrolLuaCompiler::compile(copts);
        std::filesystem::remove_all(tmp, ec);
        return res;
    };

    // Case A: Disjoint windows [0..999] and [2000..3000] on Screen/Default layer (global_z == 0)
    const auto disjoint_res = compile_two_overlay_sprites(
        "local a = Scene.createImage('a.png', 'overlay', 'overlay')\n"
        "a.active = Channel.keyframe():addKey(0, 1, 'cn'):addKey(1000, 0, 'cn')\n"
        "local b = Scene.createImage('b.png', 'difference', 'overlay')\n"
        "b.active = Channel.keyframe():addKey(0, 0, 'cn'):addKey(2000, 1, 'cn')\n");
    ARK_CHECK(disjoint_res.ok);

    ScLayerRuntime rt_disjoint;
    ARK_CHECK(rt_disjoint.bind_graph(&disjoint_res.graph));
    ARK_CHECK(rt_disjoint.tier2_draws_disjoint());
    ARK_CHECK(rt_disjoint.diagnostics().empty());
    ScLayerRuntime::NodeInspection ni{};
    ARK_CHECK(rt_disjoint.inspect_node(0, ni));
    ARK_CHECK(ni.blend_plan.strategy == ScBlendStrategy::GrabPassScratch);

    // Case B: Overlapping windows [0..2000] and [1000..3000] -> GrabPass disqualified -> honest degrade
    const auto overlap_res = compile_two_overlay_sprites(
        "local a = Scene.createImage('a.png', 'overlay', 'overlay')\n"
        "a.active = Channel.keyframe():addKey(0, 1, 'cn'):addKey(2000, 0, 'cn')\n"
        "local b = Scene.createImage('b.png', 'difference', 'overlay')\n"
        "b.active = Channel.keyframe():addKey(0, 0, 'cn'):addKey(1000, 1, 'cn')\n");
    ARK_CHECK(overlap_res.ok);

    ScLayerRuntime rt_overlap;
    ARK_CHECK(rt_overlap.bind_graph(&overlap_res.graph));
    ARK_CHECK(!rt_overlap.tier2_draws_disjoint());
    ARK_CHECK(rt_overlap.diagnostics().size() == 2u);
    ARK_CHECK(rt_overlap.diagnostics()[0].code == ScBlendDiagnosticCode::NoFbFetchOverlappingDraws);

    // 3. Exact CPU math check for key ArcCreate BlendModes.cginc equations
    const float base[3]{0.25f, 0.75f, 0.5f};
    const float src[3]{0.8f, 0.4f, 0.2f};
    float rgb[3]{};
    eval_blend_mode_rgb(ScBlendMode::Difference, base, src, 1.0f, rgb);
    ARK_CHECK(near_f(rgb[0], 0.55f) && near_f(rgb[1], 0.35f) && near_f(rgb[2], 0.3f));
    eval_blend_mode_rgb(ScBlendMode::Exclusion, base, src, 1.0f, rgb);
    ARK_CHECK(near_f(rgb[0], 0.25f + 0.8f - 2.0f * 0.25f * 0.8f));
    eval_blend_mode_rgb(ScBlendMode::Overlay, base, src, 1.0f, rgb);
    ARK_CHECK(near_f(rgb[0], 2.0f * 0.25f * 0.8f)); // base < 0.5
    ARK_CHECK(near_f(rgb[1], 1.0f - 2.0f * 0.25f * 0.6f)); // base >= 0.5
}

// -----------------------------------------------------------------------------
// P3-2: All 35+ native GameScene targets, first-attach baseline capture, beatlines
//       SCALE_X-only, authors_pause, darken fallback, videobg lazy bind, JacketAnchor,
//       reproject_track_targets & 100% lossless restore across exit/retry/sandbox/unload
// -----------------------------------------------------------------------------
void test_p3_native_targets_35_baseline_and_zero_residue_restore() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    struct FailableBridge final : CocosBridge {
        using CocosBridge::CocosBridge;
        bool reject_visible = false;
        bool set_visible(ArkNodeHandle h, bool visible) override {
            return !reject_visible && CocosBridge::set_visible(h, visible);
        }
    } bridge(std::move(ops_owned));

    P3TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 9;
    isolator.begin_gameplay_session("test_p3_native_35", &fake_scene);
    isolator.bind_result_run(&fake_scene, 777u, 9u, 2, 1u);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.cocos_bridge = &bridge;
    GameplayVisualsService visuals(vcfg);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.scene = &fake_scene;
    mock.run_id = 777u;
    mock.scene_generation = 11u;
    visuals.set_mock_camera_binding_for_test(mock);

    // Populate all 35+ native targets (omitting darken & videobg to verify fallback & lazy bind!)
    struct TargetSeed {
        const char* name;
        ArkNativeVisualTargetId id;
        float px, py, sx, sy;
        Color3u8 col;
        uint8_t op;
        const char* text;
    };
    const TargetSeed seeds[] = {
        {"bg",               ARK_VISUAL_TARGET_BACKGROUND,         640.0f, 360.0f, 1.0f, 1.0f, {250, 240, 230}, 255, nullptr},
        {"hud",              ARK_VISUAL_TARGET_HUD,                  0.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"pause",            ARK_VISUAL_TARGET_PAUSE_BUTTON,      1220.0f, 670.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"info",             ARK_VISUAL_TARGET_INFO_PANEL,         100.0f, 650.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"combo",            ARK_VISUAL_TARGET_COMBO_LABEL,        640.0f, 540.0f, 1.0f, 1.0f, {240, 220, 255}, 240, "123"},
        {"score",            ARK_VISUAL_TARGET_SCORE_LABEL,       1100.0f, 680.0f, 1.0f, 1.0f, {255, 255, 255}, 255, "09950000"},
        {"scoreTitle",       ARK_VISUAL_TARGET_SCORE_TITLE,       1050.0f, 700.0f, 1.0f, 1.0f, {220, 220, 220}, 255, "SCORE"},
        {"predictedGrade",   ARK_VISUAL_TARGET_PREDICTED_GRADE,    960.0f, 680.0f, 1.0f, 1.0f, {255, 215, 0},   255, "EX+"},
        {"predictedGradeBg", ARK_VISUAL_TARGET_PREDICTED_GRADE_BG, 960.0f, 680.0f, 1.0f, 1.0f, {255, 255, 255}, 200, nullptr},
        {"title",            ARK_VISUAL_TARGET_SONG_TITLE,         180.0f, 680.0f, 1.0f, 1.0f, {255, 255, 255}, 255, "Testify"},
        {"composer",         ARK_VISUAL_TARGET_SONG_COMPOSER,      180.0f, 650.0f, 1.0f, 1.0f, {200, 200, 220}, 255, "void"},
        {"diff",             ARK_VISUAL_TARGET_DIFFICULTY,         180.0f, 620.0f, 1.0f, 1.0f, {255, 80,  120}, 255, "BYD 12"},
        {"diffBg",           ARK_VISUAL_TARGET_DIFF_BG,            160.0f, 620.0f, 1.0f, 1.0f, {180, 40,  60},  255, nullptr},
        {"jacket",           ARK_VISUAL_TARGET_JACKET,             120.0f, 600.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"jacketBg",         ARK_VISUAL_TARGET_JACKET_BG,          120.0f, 600.0f, 1.0f, 1.0f, {240, 240, 240}, 255, nullptr},
        {"track",            ARK_VISUAL_TARGET_TRACK,                0.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"divline01",        ARK_VISUAL_TARGET_DIVLINE_01,        -200.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 200, nullptr},
        {"divline12",        ARK_VISUAL_TARGET_DIVLINE_12,        -100.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 200, nullptr},
        {"divline23",        ARK_VISUAL_TARGET_DIVLINE_23,           0.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 200, nullptr},
        {"divline34",        ARK_VISUAL_TARGET_DIVLINE_34,         100.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 200, nullptr},
        {"divline45",        ARK_VISUAL_TARGET_DIVLINE_45,         200.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 200, nullptr},
        {"critline0",        ARK_VISUAL_TARGET_CRITLINE_0,        -250.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"critline1",        ARK_VISUAL_TARGET_CRITLINE_1,        -150.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"critline2",        ARK_VISUAL_TARGET_CRITLINE_2,         -50.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"critline3",        ARK_VISUAL_TARGET_CRITLINE_3,          50.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"critline4",        ARK_VISUAL_TARGET_CRITLINE_4,         150.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"critline5",        ARK_VISUAL_TARGET_CRITLINE_5,         250.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"extraL",           ARK_VISUAL_TARGET_EXTRA_L,           -300.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"extraR",           ARK_VISUAL_TARGET_EXTRA_R,            300.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"edgeextraL",       ARK_VISUAL_TARGET_EDGE_EXTRA_L,      -350.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"edgeextraR",       ARK_VISUAL_TARGET_EDGE_EXTRA_R,       350.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"singlelinel",      ARK_VISUAL_TARGET_SINGLE_LINE_L,     -180.0f,  50.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"singleliner",      ARK_VISUAL_TARGET_SINGLE_LINE_R,      180.0f,  50.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"skyinputline",     ARK_VISUAL_TARGET_SKY_INPUT_LINE,       0.0f, 180.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"skyinputlabel",    ARK_VISUAL_TARGET_SKY_INPUT_LABEL,      0.0f, 200.0f, 1.0f, 1.0f, {255, 255, 255}, 255, "SKY"},
        {"beatlines",        ARK_VISUAL_TARGET_BEATLINES,           12.0f,  34.0f, 1.0f, 2.0f, {255, 255, 255}, 255, nullptr},
        {"worldcanvas",      ARK_VISUAL_TARGET_WORLD_CANVAS,         0.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"screencanvas",     ARK_VISUAL_TARGET_SCREEN_CANVAS,        0.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
        {"cameracanvas",     ARK_VISUAL_TARGET_CAMERA_CANVAS,        0.0f,   0.0f, 1.0f, 1.0f, {255, 255, 255}, 255, nullptr},
    };

    std::unordered_map<uint32_t, ArkNodeHandle> target_map;
    std::unordered_map<uint32_t, MockNode*> mock_nodes;
    for (const auto& s : seeds) {
        MockNode* n = ops->alloc_node(s.name);
        n->pos = {s.px, s.py};
        n->scale = {s.sx, s.sy};
        n->color = s.col;
        n->opacity = s.op;
        n->size = (s.id == ARK_VISUAL_TARGET_JACKET) ? Vec2f{160.0f, 160.0f} : Vec2f{100.0f, 40.0f};
        if (s.text) n->text = s.text;
        const ArkNodeHandle h = bridge.wrap_borrowed_node(n, &fake_scene);
        target_map[static_cast<uint32_t>(s.id)] = h;
        mock_nodes[static_cast<uint32_t>(s.id)] = n;
        // Also verify extension name-mapping parity for every single target
        ARK_CHECK(native_target_id_from_controller_name(s.name) == s.id);
    }
    ARK_CHECK(native_target_id_from_controller_name("darken") == ARK_VISUAL_TARGET_DARKEN);
    ARK_CHECK(native_target_id_from_controller_name("videobg") == ARK_VISUAL_TARGET_VIDEO_BG);
    visuals.set_mock_native_targets_for_test(target_map);

    P3DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);
    const auto& api = visuals.api_table();

    // 1. Attach ALL 39 present targets + darken (creates 1024x1024 fallback) + videobg (lazy bind)
    std::unordered_map<uint32_t, ArkNativeVisualTargetHandle> attached;
    for (const auto& s : seeds) {
        ArkNativeVisualTargetHandle h{};
        h.struct_size = sizeof(h);
        const uint32_t aflags = (s.id == ARK_VISUAL_TARGET_PAUSE_BUTTON) ? ARK_VISUAL_TARGET_FLAG_AUTHORS_PAUSE : 0u;
        ARK_CHECK(api.attach_native_visual_target(ctx, ARK_VISUAL_TARGET_NONE, s.name, aflags, &h) ==
                  ARK_GAMEPLAY_VISUALS_OK);
        ARK_CHECK(h.target_id == static_cast<uint32_t>(s.id));
        ARK_CHECK(h.node_handle == target_map[static_cast<uint32_t>(s.id)]);
        attached[h.target_id] = h;
    }
    ARK_CHECK(visuals.authors_pause());

    ArkNativeTargetState probe{};
    probe.struct_size = sizeof(probe);
    probe.state_mask = ARK_VISUAL_TARGET_STATE_VISIBLE;
    bridge.reject_visible = true;
    ARK_CHECK(api.apply_native_target_state(ctx, &attached[ARK_VISUAL_TARGET_TRACK], &probe) ==
              ARK_GAMEPLAY_VISUALS_UNAVAILABLE);
    bridge.reject_visible = false;
    ARK_CHECK(api.apply_native_target_state(ctx, &attached[ARK_VISUAL_TARGET_TRACK], &probe) ==
              ARK_GAMEPLAY_VISUALS_OK);

    // Darken fallback creation (1024x1024 black sprite)
    ArkNativeVisualTargetHandle darken_h{};
    darken_h.struct_size = sizeof(darken_h);
    ARK_CHECK(api.attach_native_visual_target(ctx, ARK_VISUAL_TARGET_DARKEN, "darken",
                                              ARK_VISUAL_TARGET_FLAG_CREATE_FALLBACK, &darken_h) ==
              ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK((darken_h.flags & ARK_VISUAL_TARGET_HANDLE_FLAG_OWNED_FALLBACK) != 0u);
    ARK_CHECK(bridge.is_valid(darken_h.node_handle));
    const auto darken_sz = bridge.get_content_size(darken_h.node_handle);
    ARK_CHECK(darken_sz && near_f(darken_sz->x, 1024.0f) && near_f(darken_sz->y, 1024.0f));

    // VideoBg lazy bind -> cache authored opacity -> notify_video_background_ready replays authored state!
    ArkNativeVisualTargetHandle vbg_h{};
    vbg_h.struct_size = sizeof(vbg_h);
    ARK_CHECK(api.attach_native_visual_target(ctx, ARK_VISUAL_TARGET_VIDEO_BG, "videobg",
                                              ARK_VISUAL_TARGET_FLAG_LAZY_BIND, &vbg_h) ==
              ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK((vbg_h.flags & ARK_VISUAL_TARGET_HANDLE_FLAG_DEFERRED_VIDEO) != 0u);
    ArkNativeTargetState vbg_state{};
    vbg_state.struct_size = sizeof(vbg_state);
    vbg_state.state_mask = ARK_VISUAL_TARGET_STATE_OPACITY | ARK_VISUAL_TARGET_STATE_POS_X;
    vbg_state.color_rgba = 0xFFFFFF66u;
    vbg_state.pos_x = 42.0f;
    ARK_CHECK(api.apply_native_target_state(ctx, &vbg_h, &vbg_state) == ARK_GAMEPLAY_VISUALS_OK);

    MockNode* late_vbg = ops->alloc_node("late_videobg");
    late_vbg->pos = {640.0f, 360.0f};
    late_vbg->opacity = 255u;
    const ArkNodeHandle late_vbg_handle = bridge.wrap_borrowed_node(late_vbg, &fake_scene);
    visuals.notify_video_background_ready(late_vbg_handle);
    ARK_CHECK(late_vbg->opacity == 0x66u && near_f(late_vbg->pos.x, 42.0f));

    // 2. Mutate all targets and check beatlines SCALE_X-only invariant + JacketAnchor screen rect
    for (const auto& s : seeds) {
        ArkNativeTargetState st{};
        st.struct_size = sizeof(st);
        st.state_mask = ARK_VISUAL_TARGET_STATE_POS_X | ARK_VISUAL_TARGET_STATE_POS_Y |
                        ARK_VISUAL_TARGET_STATE_SCALE_X | ARK_VISUAL_TARGET_STATE_SCALE_Y |
                        ARK_VISUAL_TARGET_STATE_COLOR | ARK_VISUAL_TARGET_STATE_OPACITY |
                        ARK_VISUAL_TARGET_STATE_VISIBLE | (s.text ? ARK_VISUAL_TARGET_STATE_TEXT : 0u);
        st.pos_x = -99.0f;
        st.pos_y = -88.0f;
        st.scale_x = 2.5f;
        st.scale_y = 3.5f;
        st.color_rgba = 0x11223344u;
        st.visible = 0u;
        st.text_utf8 = "MODIFIED";
        ARK_CHECK(api.apply_native_target_state(ctx, &attached[static_cast<uint32_t>(s.id)], &st) ==
                  ARK_GAMEPLAY_VISUALS_OK);
    }

    // Beatlines MUST ONLY mutate scale_x (pos, scale_y, color, opacity, visible untouched!)
    const MockNode* bl = mock_nodes[ARK_VISUAL_TARGET_BEATLINES];
    ARK_CHECK(near_f(bl->scale.x, 2.5f));
    ARK_CHECK(near_f(bl->scale.y, 2.0f));
    ARK_CHECK(near_f(bl->pos.x, 12.0f) && near_f(bl->pos.y, 34.0f));
    ARK_CHECK(bl->visible && bl->opacity == 255u);

    // JacketAnchor screen rect query
    ArkScreenRect2D jrect{};
    ARK_CHECK(api.get_native_target_screen_rect(ctx, &attached[ARK_VISUAL_TARGET_JACKET], &jrect) ==
              ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(jrect.width > 0.0f && jrect.height > 0.0f);

    // Pause restores the native button only. Hidden labels and the jacket must stay hidden.
    ARK_CHECK(api.set_pause_menu_suspended(ctx, true) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(mock_nodes[ARK_VISUAL_TARGET_PAUSE_BUTTON]->visible);
    ARK_CHECK(near_f(mock_nodes[ARK_VISUAL_TARGET_PAUSE_BUTTON]->pos.x, 1220.0f));
    ARK_CHECK(mock_nodes[ARK_VISUAL_TARGET_COMBO_LABEL]->text == "MODIFIED");
    ARK_CHECK(!mock_nodes[ARK_VISUAL_TARGET_COMBO_LABEL]->visible);
    ARK_CHECK(!mock_nodes[ARK_VISUAL_TARGET_SONG_TITLE]->visible);
    ARK_CHECK(!mock_nodes[ARK_VISUAL_TARGET_JACKET]->visible);
    ARK_CHECK(api.set_pause_menu_suspended(ctx, false) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(!mock_nodes[ARK_VISUAL_TARGET_PAUSE_BUTTON]->visible);
    ARK_CHECK(mock_nodes[ARK_VISUAL_TARGET_COMBO_LABEL]->text == "MODIFIED");

    // Reproject track targets after simulated TrackLayer::update overwrite
    mock_nodes[ARK_VISUAL_TARGET_DIVLINE_01]->opacity = 255u;
    mock_nodes[ARK_VISUAL_TARGET_TRACK]->scale.x = 1.0f;
    ARK_CHECK(api.reproject_track_targets(ctx) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(mock_nodes[ARK_VISUAL_TARGET_DIVLINE_01]->opacity == 0x44u);
    ARK_CHECK(near_f(mock_nodes[ARK_VISUAL_TARGET_TRACK]->scale.x, 2.5f));

    // 3. Release targets -> 100% lossless baseline restoration + owned fallback destroyed!
    ARK_CHECK(api.release_native_visual_targets(ctx) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(visuals.hosted_target_count() == 0u);
    ARK_CHECK(visuals.captured_baseline_count() == 0u);
    ARK_CHECK(!bridge.is_valid(darken_h.node_handle)); // Darken fallback destroyed!
    ARK_CHECK(late_vbg->opacity == 255u && near_f(late_vbg->pos.x, 640.0f));
    for (const auto& s : seeds) {
        const MockNode* n = mock_nodes[static_cast<uint32_t>(s.id)];
        ARK_CHECK(near_f(n->pos.x, s.px) && near_f(n->pos.y, s.py));
        ARK_CHECK(near_f(n->scale.x, s.sx) && near_f(n->scale.y, s.sy));
        ARK_CHECK(n->color.r == s.col.r && n->color.g == s.col.g && n->color.b == s.col.b);
        ARK_CHECK(n->opacity == s.op && n->visible);
        if (s.text) ARK_CHECK(n->text == s.text);
    }

    // Reapply short text after the hosted vector moves and a later non-text frame.
    ArkNativeVisualTargetHandle pause{};
    ARK_CHECK(api.attach_native_visual_target(ctx, ARK_VISUAL_TARGET_PAUSE_BUTTON, nullptr, 0u, &pause) ==
              ARK_GAMEPLAY_VISUALS_OK);
    probe.state_mask = ARK_VISUAL_TARGET_STATE_TEXT;
    probe.text_utf8 = "PAUSE";
    ARK_CHECK(api.apply_native_target_state(ctx, &pause, &probe) == ARK_GAMEPLAY_VISUALS_OK);
    ops->add_child(mock_nodes[ARK_VISUAL_TARGET_HUD], mock_nodes[ARK_VISUAL_TARGET_JACKET], 0);
    for (size_t i = 0; i < 128; ++i) {
        ArkNativeVisualTargetHandle overlay{};
        ARK_CHECK(api.attach_native_visual_target(ctx, ARK_VISUAL_TARGET_JACKET, "jacket",
                                                 ARK_VISUAL_TARGET_FLAG_CLONE, &overlay) == ARK_GAMEPLAY_VISUALS_OK);
    }
    ARK_CHECK(visuals.hosted_target_count() == 129u);
    probe.state_mask = ARK_VISUAL_TARGET_STATE_VISIBLE;
    probe.text_utf8 = nullptr;
    ARK_CHECK(api.apply_native_target_state(ctx, &pause, &probe) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(api.set_pause_menu_suspended(ctx, true) == ARK_GAMEPLAY_VISUALS_OK);
    mock_nodes[ARK_VISUAL_TARGET_PAUSE_BUTTON]->text = "menu";
    ARK_CHECK(api.set_pause_menu_suspended(ctx, false) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(mock_nodes[ARK_VISUAL_TARGET_PAUSE_BUTTON]->text == "PAUSE");
    ARK_CHECK(api.release_native_visual_targets(ctx) == ARK_GAMEPLAY_VISUALS_OK);

    // Distinct target IDs cannot control the same fallback, and a forged ID is rejected.
    target_map[ARK_VISUAL_TARGET_PREDICTED_GRADE_BG] = target_map[ARK_VISUAL_TARGET_JACKET_BG];
    visuals.set_mock_native_targets_for_test(target_map);
    ArkNativeVisualTargetHandle jacket{}, grade{};
    ARK_CHECK(api.attach_native_visual_target(ctx, ARK_VISUAL_TARGET_JACKET_BG, nullptr, 0u, &jacket) ==
              ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(api.attach_native_visual_target(ctx, ARK_VISUAL_TARGET_PREDICTED_GRADE_BG, nullptr, 0u, &grade) ==
              ARK_GAMEPLAY_VISUALS_UNAVAILABLE);
    jacket.target_id = ARK_VISUAL_TARGET_PREDICTED_GRADE_BG;
    ARK_CHECK(api.apply_native_target_state(ctx, &jacket, &vbg_state) == ARK_GAMEPLAY_VISUALS_NOT_FOUND);
    ARK_CHECK(api.release_native_visual_targets(ctx) == ARK_GAMEPLAY_VISUALS_OK);

    // 4. Verify on_scene_exit, on_sandbox_mode_changed, and unregister_mod also restore 100%
    auto attach_and_mutate_combo = [&]() {
        ArkNativeVisualTargetHandle ch{};
        ch.struct_size = sizeof(ch);
        ARK_CHECK(api.attach_native_visual_target(ctx, ARK_VISUAL_TARGET_COMBO_LABEL, "combo", 0u, &ch) ==
                  ARK_GAMEPLAY_VISUALS_OK);
        ArkNativeTargetState st{};
        st.struct_size = sizeof(st);
        st.state_mask = ARK_VISUAL_TARGET_STATE_POS_X | ARK_VISUAL_TARGET_STATE_TEXT;
        st.pos_x = 12.0f;
        st.text_utf8 = "999";
        ARK_CHECK(api.apply_native_target_state(ctx, &ch, &st) == ARK_GAMEPLAY_VISUALS_OK);
        ARK_CHECK(mock_nodes[ARK_VISUAL_TARGET_COMBO_LABEL]->text == "999");
    };

    attach_and_mutate_combo();
    visuals.on_scene_exit(&fake_scene);
    ARK_CHECK(mock_nodes[ARK_VISUAL_TARGET_COMBO_LABEL]->text == "123");
    ARK_CHECK(near_f(mock_nodes[ARK_VISUAL_TARGET_COMBO_LABEL]->pos.x, 640.0f));

    attach_and_mutate_combo();
    visuals.on_sandbox_mode_changed(ARK_SANDBOX_STANDARD);
    ARK_CHECK(mock_nodes[ARK_VISUAL_TARGET_COMBO_LABEL]->text == "123");

    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    attach_and_mutate_combo();
    api.unregister_mod("test.caller");
    ARK_CHECK(mock_nodes[ARK_VISUAL_TARGET_COMBO_LABEL]->text == "123");
    ARK_CHECK(visuals.hosted_target_count() == 0u);
}

// -----------------------------------------------------------------------------
// P3-1 / P3-2: Mandatory OnlineSyncIsolator write gates + C11/C++20 SDK consumer verification
// -----------------------------------------------------------------------------
void test_p3_graphics_post_and_visuals_offline_isolation_gates() {
    using namespace ark::runtime;

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));

    P3TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_STANDARD); // Online / NOT offline!
    isolator.hooks_ready = true;
    int fake_scene = 12;
    isolator.begin_gameplay_session("test_p3_iso", &fake_scene);
    isolator.bind_result_run(&fake_scene, 88u, 12u, 2, 1u);

    MockNode* root_node = ops->alloc_node("root");
    const ArkNodeHandle root_h = bridge.wrap_borrowed_node(root_node, &fake_scene);

    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
    const auto& papi = post.api_table();

    P3DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    // Every single mutating entry point in ArkGraphicsPostAPI MUST reject with OFFLINE_REQUIRED when non-offline
    uint64_t sh = 0;
    ArkSpriteCreateDesc sdesc{};
    sdesc.struct_size = sizeof(sdesc);
    ArkRichTextDesc rdesc{};
    rdesc.struct_size = sizeof(rdesc);
    rdesc.text_utf8 = "hi";
    rdesc.text_len = 2;
    uint64_t cb_tok = 0;
    auto dummy_cb = +[](uint64_t, void*) {};

    ARK_CHECK(papi.create_textured_sprite(ctx, root_h, "img/white.png", &sdesc, &sh) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.destroy_node(ctx, root_h) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_node_blend_func(ctx, root_h, 0x0302u, 0x0303u) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_node_blend_equation(ctx, root_h, ARK_BLEND_EQ_MIN) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_node_global_z(ctx, root_h, 5.0f) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_node_order(ctx, root_h, 3, 5.0f, 4u) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_node_cascade_color(ctx, root_h, true) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_sprite_flipped(ctx, root_h, true, false) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_sprite_texture_rect(ctx, root_h, 0, 0, 16, 16) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_sprite_uv_transform(ctx, root_h, 0.1f, 0.2f, 2.0f, 2.0f) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_clipping_params(ctx, root_h, true, 0.5f) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.compile_custom_program(ctx, "k", "void main(){}", "void main(){}") == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.apply_program_to_handle(ctx, root_h, "k") == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_handle_uniform_float(ctx, root_h, "u_a", 1.0f) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_handle_uniform_vec2(ctx, root_h, "u_b", 1.0f, 2.0f) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_handle_uniform_vec4(ctx, root_h, "u_c", 1.0f, 2.0f, 3.0f, 4.0f) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_handle_uniform_int(ctx, root_h, "u_d", 7) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.set_handle_uniform_texture(ctx, root_h, "u_t", "img/white.png") == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.rasterize_rich_text_to_sprite(ctx, root_h, &rdesc, nullptr, nullptr) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.register_renderer_recreated_callback(ctx, dummy_cb, nullptr, &cb_tok) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
    ARK_CHECK(papi.unregister_renderer_recreated_callback(ctx, 1u) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);

    // Offline mode with hooks_ready = false MUST STILL return OFFLINE_REQUIRED!
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    isolator.hooks_ready = false;
    ARK_CHECK(papi.create_textured_sprite(ctx, root_h, "img/white.png", &sdesc, &sh) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);

    // Offline + hooks_ready = true -> succeeds!
    isolator.hooks_ready = true;
    ARK_CHECK(papi.create_textured_sprite(ctx, root_h, "img/white.png", &sdesc, &sh) == ARK_GRAPHICS_POST_OK);
    ARK_CHECK(sh != 0u);
    ARK_CHECK(papi.destroy_node(ctx, sh) == ARK_GRAPHICS_POST_OK);

    // The graph host can simulate shaders, a native renderer without bindings cannot.
    {
        struct UnboundNativeBridge final : CocosBridge {
            using CocosBridge::CocosBridge;
            bool has_native_cocos_nodes() const noexcept override { return true; }
        };
        auto native_ops = std::make_unique<MockNodeOps>();
        auto* dummy = native_ops->alloc_node("unbound");
        UnboundNativeBridge native(std::move(native_ops));
        const auto h = native.wrap_borrowed_node(dummy, &fake_scene);
        GraphicsPostService unbound(&native, nullptr, &isolator, nullptr, nullptr);
        const auto& api = unbound.api_table();
        ARK_CHECK(!(api.get_capabilities() & ARK_GRAPHICS_POST_CAP_CUSTOM_SHADER));
        ARK_CHECK(api.compile_custom_program(ctx, "missing", nullptr, "void main(){}") == ARK_GRAPHICS_POST_UNAVAILABLE);
        ARK_CHECK(api.set_handle_uniform_float(ctx, h, "f", 1) == ARK_GRAPHICS_POST_UNAVAILABLE);
        ARK_CHECK(api.set_handle_uniform_vec2(ctx, h, "v", 1, 2) == ARK_GRAPHICS_POST_UNAVAILABLE);
        ARK_CHECK(api.set_handle_uniform_vec4(ctx, h, "c", 1, 2, 3, 4) == ARK_GRAPHICS_POST_UNAVAILABLE);
        ARK_CHECK(api.set_handle_uniform_int(ctx, h, "k", 1) == ARK_GRAPHICS_POST_UNAVAILABLE);
        ARK_CHECK(api.set_handle_uniform_texture(ctx, h, "tex", "a") == ARK_GRAPHICS_POST_UNAVAILABLE);
        ARK_CHECK(api.set_sprite_uv_transform(ctx, h, 1, 2, 3, 4) == ARK_GRAPHICS_POST_UNAVAILABLE);
        ARK_CHECK(!(api.get_capabilities() & ARK_GRAPHICS_POST_CAP_TEXT_RASTER));
        ArkSpriteCreateDesc box{};
        box.struct_size = sizeof(box);
        box.flags = ARK_SPRITE_CREATE_CONTAINER | ARK_SPRITE_CREATE_CASCADE_OPACITY;
        uint64_t box_h = 0;
        ARK_CHECK(api.create_textured_sprite(ctx, h, nullptr, &box, &box_h) == ARK_GRAPHICS_POST_OK);
        ArkRichTextDesc plain{};
        plain.struct_size = sizeof(plain);
        plain.max_width = 100.0f;
        plain.max_height = 80.0f;
        plain.font_size = 48.0f;
        plain.base_rgba = 0x123456FFu;
        plain.text_utf8 = "ABC";
        plain.text_len = 3;
        plain.h_align = ARK_RICH_TEXT_ALIGN_CENTER;
        ARK_CHECK(api.rasterize_rich_text_to_sprite(ctx, box_h, &plain, nullptr, nullptr) == ARK_GRAPHICS_POST_OK);
        auto* parent = static_cast<MockNode*>(native.raw_node_of(box_h));
        ARK_CHECK(parent && parent->texture.empty() && parent->children.size() == 1u);
        auto* label = parent->children.front();
        ARK_CHECK(label && label->text == "ABC" && label->color.g == 0x34);
        ARK_CHECK(near_f(label->pos.x, 50.0f) && near_f(label->scale.x, 2.0f));
        plain.text_utf8 = "XYZ";
        ARK_CHECK(api.rasterize_rich_text_to_sprite(ctx, box_h, &plain, nullptr, nullptr) == ARK_GRAPHICS_POST_OK);
        ARK_CHECK(parent->children.size() == 1u && label->text == "XYZ");
        ARK_CHECK(api.set_node_order(ctx, box_h, 4, 10.0f, 8) == ARK_GRAPHICS_POST_OK);
        ARK_CHECK(label->camera_mask == 8 && near_f(label->global_z, 10.0f));
        ARK_CHECK(api.destroy_node(ctx, box_h) == ARK_GRAPHICS_POST_OK);
    }

    // Live RuntimeHost export + C11 + C++20 independent consumer verification
    const auto temp_root = files::make_temp_dir("p3_sdk_consumer");
    RuntimeHost host;
    auto cfg = make_test_runtime_config(temp_root);
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());

    const ArkHostAPI& host_api = host.loader()->host_api();
    ArkModApiExport gp_exp{}, v_exp{}, n_exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_GRAPHICS_POST_API_MOD_ID, ARK_GRAPHICS_POST_API_NAME, ARK_GRAPHICS_POST_API_VERSION, &gp_exp));
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_GAMEPLAY_VISUALS_API_MOD_ID, ARK_GAMEPLAY_VISUALS_API_NAME, ARK_GAMEPLAY_VISUALS_API_VERSION, &v_exp));
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_NOTE_GROUP_RENDER_API_MOD_ID, ARK_NOTE_GROUP_RENDER_API_NAME, ARK_NOTE_GROUP_RENDER_API_VERSION, &n_exp));

    const auto* gp_api = static_cast<const ArkGraphicsPostAPI*>(gp_exp.api_table);
    const auto* v_api = static_cast<const ArkGameplayVisualsAPI*>(v_exp.api_table);
    const auto* n_api = static_cast<const ArkNoteGroupRenderAPI*>(n_exp.api_table);
    ARK_CHECK(ark_c11_phase3_graphics_post_abi_smoke_check(gp_api) == ARK_GRAPHICS_POST_API_VERSION);
    ARK_CHECK(ark_c11_phase2_visuals_abi_smoke_check(v_api, n_api) ==
              (ARK_GAMEPLAY_VISUALS_API_VERSION | ARK_NOTE_GROUP_RENDER_API_VERSION));

    const auto context = host.loader()->contexts().issue_context("p3.cpp20.consumer");
    ARK_CHECK(context && context->token != nullptr);
    ARK_CHECK(ark_test_cpp_p3_graphics_post(&host_api, context->token) == 0);
    ARK_CHECK(ark_test_cpp_p2_visuals_and_notegroup(&host_api, context->token) == 0);

    host.shutdown();
    std::error_code ec;
    std::filesystem::remove_all(temp_root, ec);
}

// -----------------------------------------------------------------------------
// P3-3d: Self-created layer tree, SetParent cycle rejection, UV scroll, renderer
//        recreated callback, AND 1,000-frame 120Hz 0 heap allocs & 0 text re-rasterizations
// -----------------------------------------------------------------------------
void test_p3_layer_tree_set_parent_cycle_uv_and_120hz_zero_alloc_steady_frame() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    const std::string lua_src =
        "local root_canvas = Scene.createCanvas(false)\n"
        "local bg_spr = Scene.createSprite('fx_scroll.png', 'overlay', 'overlay')\n"
        "bg_spr:setParent(root_canvas)\n"
        "bg_spr.layer = StringChannel.create():addKey(0, 'Default'):addKey(5000, 'Background')\n"
        "bg_spr.sort = Channel.keyframe():addKey(0, 1):addKey(5000, 9, 'l')\n"
        "bg_spr.translationX = Channel.keyframe():addKey(0, 0):addKey(2000, 120, 'l')\n"
        "bg_spr.textureOffsetX = Channel.keyframe():addKey(0, 0):addKey(2000, 4, 'l')\n"
        "bg_spr.textureScaleX = Channel.constant(2)\n"
        "local badge = Scene.createImage('badge.png', 'exclusion', 'overlay')\n"
        "badge:setParent(bg_spr)\n"
        "bg_spr.active = Channel.keyframe():addKey(0, 1):addKey(5999, 1):addKey(6000, 0):addKey(6999, 0):addKey(7000, 1)\n"
        "badge.colorA = Channel.keyframe():addKey(0, 255):addKey(6000, 255):addKey(8000, 200, 'l')\n"
        "badge.rectW = Channel.constant(200)\n"
        "badge.rectH = Channel.constant(80)\n"
        "local lyric = Scene.createText('default', 44, 1.2, 'middlecenter', 'overlay')\n"
        "lyric:setParent(root_canvas)\n"
        "lyric.text = TextChannel.create():addKey(0, '<color=#FF5500><b>Steady</b></color><br>Line2', 'cn'):addKey(4999, '<color=#FF5500><b>Steady</b></color><br>Line2', 'cn'):addKey(5000, '<color=#00FFAA>Changed!</color>', 'cn')\n"
        "local combo = Scene.combo\n"
        "combo.translationY = Channel.keyframe():addKey(0, 500):addKey(2000, 620, 'l')\n";

    const std::string temp_dir = "build/test_tmp_p3_layer_tree";
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);
    {
        std::ofstream ofs(temp_dir + "/init.lua", std::ios::binary);
        ofs << lua_src;
    }
    ScLuaCompileOptions copts{};
    copts.scenecontrol_dir = temp_dir;
    auto compiled = ScenecontrolLuaCompiler::compile(copts);
    std::filesystem::remove_all(temp_dir, ec);
    ARK_CHECK(compiled.ok);

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));
    P3UiApiHarness ui_harness(&bridge);

    P3TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 77;
    isolator.begin_gameplay_session("test_p3_hot", &fake_scene);
    isolator.bind_result_run(&fake_scene, 999u, 77u, 2, 1u);

    MockNode* scene_node = ops->alloc_node("GameScene");
    MockNode* screen_canvas = ops->alloc_node("ScreenCanvas");
    MockNode* combo_node = ops->alloc_node("combo");
    combo_node->pos = {640.0f, 540.0f};
    combo_node->opacity = 255u;

    const ArkNodeHandle scene_h = bridge.wrap_borrowed_node(scene_node, &fake_scene);
    const ArkNodeHandle screen_h = bridge.wrap_borrowed_node(screen_canvas, &fake_scene);
    const ArkNodeHandle combo_h = bridge.wrap_borrowed_node(combo_node, &fake_scene);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.cocos_bridge = &bridge;
    GameplayVisualsService visuals(vcfg);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.scene = &fake_scene;
    mock.run_id = 999u;
    visuals.set_mock_camera_binding_for_test(mock);
    visuals.set_mock_native_targets_for_test({
        {ARK_VISUAL_TARGET_SCENE, scene_h},
        {ARK_VISUAL_TARGET_SCREEN_CANVAS, screen_h},
        {ARK_VISUAL_TARGET_WORLD_CANVAS, scene_h},
        {ARK_VISUAL_TARGET_CAMERA_CANVAS, screen_h},
        {ARK_VISUAL_TARGET_COMBO_LABEL, combo_h},
    });

    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
    post.set_gpu_feature_flags(true, true);

    P3DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    ScLayerRuntime layer_rt;
    layer_rt.bind_host_apis(ctx, &visuals.api_table(), &post.api_table(), &ui_harness.table);
    ARK_CHECK(layer_rt.bind_graph(&compiled.graph, ScViewportMetrics::make_16_by_9()));
    ARK_CHECK(layer_rt.self_created_node_count() == 4u);
    ARK_CHECK(layer_rt.native_node_count() == 1u);

    // Locate indices of canvas, sprite, image, text, and native combo
    size_t idx_canvas = 999, idx_spr = 999, idx_img = 999, idx_text = 999, idx_combo = 999;
    for (size_t i = 0; i < layer_rt.node_count(); ++i) {
        ScLayerRuntime::NodeInspection ni{};
        ARK_CHECK(layer_rt.inspect_node(i, ni));
        if (ni.kind == ScLayerNodeKind::SelfCanvas) idx_canvas = i;
        else if (ni.kind == ScLayerNodeKind::SelfSprite) idx_spr = i;
        else if (ni.kind == ScLayerNodeKind::SelfImage) idx_img = i;
        else if (ni.kind == ScLayerNodeKind::SelfText) idx_text = i;
        else if (ni.kind == ScLayerNodeKind::NativeTarget) idx_combo = i;
    }
    ARK_CHECK(idx_canvas < 999 && idx_spr < 999 && idx_img < 999 && idx_text < 999 && idx_combo < 999);

    // Verify SetParent cycle detection & persistent native target reparent rejection
    ARK_CHECK(!layer_rt.set_parent(idx_canvas, static_cast<int32_t>(idx_canvas))); // Self-parent rejected
    ARK_CHECK(!layer_rt.set_parent(idx_canvas, static_cast<int32_t>(idx_spr)));    // 2-cycle rejected
    ARK_CHECK(!layer_rt.set_parent(idx_canvas, static_cast<int32_t>(idx_img)));    // 3-cycle rejected
    ARK_CHECK(!layer_rt.set_parent(idx_combo, static_cast<int32_t>(idx_canvas)));  // Native target rejected

    // Verify topological order: canvas precedes spr, spr precedes img!
    auto topo_pos = [&](size_t entry) -> size_t {
        const auto& ord = layer_rt.topo_order();
        for (size_t k = 0; k < ord.size(); ++k) {
            if (ord[k] == entry) return k;
        }
        return 9999;
    };
    ARK_CHECK(topo_pos(idx_canvas) < topo_pos(idx_spr));
    ARK_CHECK(topo_pos(idx_spr) < topo_pos(idx_img));
    ARK_CHECK(topo_pos(idx_canvas) < topo_pos(idx_text));

    // Attach to scene & verify initial warm-up frame
    ARK_CHECK(layer_rt.attach_to_scene());
    ARK_CHECK(post.managed_handle_count() == 3u); // streamed image waits for the first sample
    ScLayerRuntime::NodeInspection canvas_info{};
    ARK_CHECK(layer_rt.inspect_node(idx_canvas, canvas_info));
    ARK_CHECK(ops->as_mock(bridge.raw_node_of(canvas_info.node_handle))->texture.empty());
    ARK_CHECK(post.has_compiled_program("ark.sc.fb.overlay")); // FBFetch shader compiled once!

    ScContext sc_ctx{};
    sc_ctx.timing = 0.0;
    ARK_CHECK(compiled.graph.sample(sc_ctx));
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, true));
    ARK_CHECK(!layer_rt.set_parent(idx_img, static_cast<int32_t>(idx_canvas)));
    ARK_CHECK(post.managed_handle_count() == 4u);
    ARK_CHECK(layer_rt.text_rasterize_calls() == 1u);
    ARK_CHECK(post.total_text_rasterizations() == 1u);

    // Check EVENT_RENDERER_RECREATED notification propagates to ScLayerRuntime
    post.notify_renderer_recreated();
    ARK_CHECK(layer_rt.renderer_recreated_events() == 1u);
    // Warm-up rebuild frame after renderer recreated
    sc_ctx.timing = 100.0;
    ARK_CHECK(compiled.graph.sample(sc_ctx));
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));

    const uint64_t rasters_before_steady = layer_rt.text_rasterize_calls();
    const uint64_t svc_rasters_before_steady = post.total_text_rasterizations();

    // 1,000 consecutive 120Hz steady frames (t=101..1100ms, text_revision unchanged while UV & pos animate!):
    // MUST perform 0 heap allocations AND 0 text re-rasterizations!
    sc_test_begin_alloc_counting();
    for (int frame = 1; frame <= 1000; ++frame) {
        sc_ctx.timing = 100.0 + static_cast<double>(frame);
        ARK_CHECK(compiled.graph.sample(sc_ctx));
        ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    }
    const uint64_t steady_allocs = sc_test_end_alloc_counting();
    ARK_CHECK(steady_allocs == 0u);
    ARK_CHECK(layer_rt.text_rasterize_calls() == rasters_before_steady);
    ARK_CHECK(post.total_text_rasterizations() == svc_rasters_before_steady);

    // Verify UV transform updated smoothly on sprite handle
    ScLayerRuntime::NodeInspection spr_info{};
    ARK_CHECK(layer_rt.inspect_node(idx_spr, spr_info));
    const auto spr_rec = post.inspect_handle(spr_info.node_handle);
    ARK_CHECK(spr_rec.has_value());
    ARK_CHECK(near_f(spr_rec->uv_transform[0], 2.2f, 0.02f)); // t=1100/2000 * 4 = 2.2
    ARK_CHECK(near_f(spr_rec->uv_transform[2], 2.0f));

    // Advance past t=5000ms where text_revision changes -> MUST re-rasterize exactly ONCE!
    sc_ctx.timing = 5500.0;
    ARK_CHECK(compiled.graph.sample(sc_ctx));
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    ARK_CHECK(layer_rt.text_rasterize_calls() == rasters_before_steady + 1u);
    ARK_CHECK(post.total_text_rasterizations() == svc_rasters_before_steady + 1u);
    ARK_CHECK(layer_rt.inspect_node(idx_spr, spr_info));
    const auto* sorted = ops->as_mock(bridge.raw_node_of(spr_info.node_handle));
    // bg_spr was created with renderLayer='overlay', so .layer='Background' changes its
    // sorting layer inside Overlay (camera_mask=1) without dropping behind notes (camera_mask=8).
    ARK_CHECK(sorted && sorted->z_order == 9 && sorted->camera_mask == 1);
    ARK_CHECK(near_f(sorted->global_z, 10.0f + 9e-4f));
    ARK_CHECK(near_f(combo_node->pos.y, 540.0f + 620.0f * 1280.0f / 2048.0f));

    ScLayerRuntime::NodeInspection txt_info{};
    ARK_CHECK(layer_rt.inspect_node(idx_text, txt_info));
    const auto bmp = post.last_rasterized_bitmap(txt_info.node_handle);
    ARK_CHECK(bmp.has_value() && bmp->width > 0 && bmp->height > 0 && !bmp->rgba.empty());

    // A streamed child with constant local activity remains resident while its
    // parent is inactive. Restoring the parent must re-enable that same sprite.
    ArkNodeHandle resident = 0;
    for (double t : {5600.0, 6500.0, 7500.0}) {
        sc_ctx.timing = t;
        ARK_CHECK(compiled.graph.sample(sc_ctx));
        ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
        ScLayerRuntime::NodeInspection info{};
        ARK_CHECK(layer_rt.inspect_node(idx_img, info));
        if (!resident) resident = info.node_handle;
        ARK_CHECK(resident != 0 && resident == info.node_handle);
        const auto* sprite = ops->as_mock(bridge.raw_node_of(resident));
        ARK_CHECK(sprite && sprite->visible == (t != 6500.0));
    }

    // All handles and native target overrides must be released.
    layer_rt.teardown();
    ARK_CHECK(!layer_rt.is_attached());
    ARK_CHECK(post.managed_handle_count() == 0u);
    ARK_CHECK(visuals.hosted_target_count() == 0u);
    ARK_CHECK(near_f(combo_node->pos.x, 640.0f) && near_f(combo_node->pos.y, 540.0f));

    // Simulate repeated native combo losses and hits with a constant color
    // channel. No graph revision occurs between consecutive losses.
    std::filesystem::create_directories(temp_dir, ec);
    {
        std::ofstream ofs(temp_dir + "/init.lua", std::ios::binary);
        ofs << "Scene.combo.colorA = Channel.keyframe():addKey(0, 0):addKey(999, 0):addKey(1000, 255)";
    }
    auto color_graph = ScenecontrolLuaCompiler::compile(copts);
    std::filesystem::remove_all(temp_dir, ec);
    ARK_CHECK(color_graph.ok);
    ScLayerRuntime color_rt;
    color_rt.bind_host_apis(ctx, &visuals.api_table(), &post.api_table(), &ui_harness.table);
    ARK_CHECK(color_rt.bind_graph(&color_graph.graph, ScViewportMetrics::make_16_by_9()));
    ARK_CHECK(color_rt.attach_to_scene());
    for (int frame = 0; frame < 12; ++frame) {
        sc_ctx.timing = frame * 100;
        combo_node->visible = frame % 2 == 0;
        combo_node->opacity = 255;
        if (frame != 0) combo_node->pos.y -= 35;
        ARK_CHECK(color_graph.graph.sample(sc_ctx));
        ARK_CHECK(color_rt.update_frame(&color_graph.graph, frame == 0));
        ARK_CHECK(near_f(combo_node->pos.y, 540.0f));
        ARK_CHECK(combo_node->opacity == (frame < 10 ? 0u : 255u));
        ARK_CHECK(combo_node->visible == (frame % 2 == 0));
    }
    color_rt.teardown();
}

// -----------------------------------------------------------------------------
// FIX-14: Parent layout, 16:9->4:3 viewport, JacketAnchor bounds, CameraCanvas
//         pose, shared per-frame geometry queries, no double translation, and
//         text wrap-width invalidation (1 re-raster + 1,000 frames 0 allocs/0 raster)
// -----------------------------------------------------------------------------
void test_p3_fix14_layout_invalidation_and_text_wrap_dirty() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // Graph with static child nodes under animated parent canvas, JacketAnchor, CameraCanvas,
    // and a text container whose rectW narrows at t=4000ms while text string & style stay constant.
    const std::string lua_src =
        "local parent_canvas = Scene.createCanvas(false)\n"
        "parent_canvas.rectW = Channel.keyframe():addKey(0, 600, 'inconst'):addKey(1000, 300, 'inconst')\n"
        "parent_canvas.rectH = Channel.constant(200)\n"
        "parent_canvas.translationX = Channel.keyframe():addKey(0, 0, 'inconst'):addKey(2000, 150, 'inconst')\n"
        "local child_img = Scene.createImage('badge.png', 'normal', 'overlay')\n"
        "child_img:setParent(parent_canvas)\n"
        "child_img.anchorMinX = Channel.constant(1)\n"
        "child_img.anchorMaxX = Channel.constant(1)\n"
        "child_img.rectW = Channel.constant(120)\n"
        "child_img.rectH = Channel.constant(60)\n"
        "local wrap_text = Scene.createText('default', 36, 1.1, 'middlecenter', 'overlay')\n"
        "wrap_text:setParent(parent_canvas)\n"
        "wrap_text.rectW = Channel.keyframe():addKey(0, 600, 'inconst'):addKey(4000, 180, 'inconst')\n"
        "wrap_text.rectH = Channel.constant(120)\n"
        "wrap_text.text = TextChannel.create():addKey(0, 'A long wrapping lyric line for FIX-14', 'cn')\n"
        "local j1 = Scene.createImage('j1.png', 'normal', 'overlay')\n"
        "j1:setParent(Scene.jacket)\n"
        "j1.anchorMinX = Channel.constant(1)\n"
        "j1.anchorMaxX = Channel.constant(1)\n"
        "j1.rectW = Channel.constant(40)\n"
        "j1.rectH = Channel.constant(40)\n"
        "local j2 = Scene.createImage('j2.png', 'normal', 'overlay')\n"
        "j2:setParent(Scene.jacket)\n"
        "j2.anchorMinX = Channel.constant(0.5)\n"
        "j2.anchorMaxX = Channel.constant(0.5)\n"
        "j2.rectW = Channel.constant(30)\n"
        "j2.rectH = Channel.constant(30)\n"
        "local js = Scene.createSprite('js.png', 'normal', 'overlay')\n"
        "js:setParent(Scene.jacket)\n"
        "js.translationX = Channel.constant(10)\n"
        "local cam_panel = Scene.createImage('cam1.png', 'normal', 'overlay')\n"
        "cam_panel:setParent(Scene.cameraCanvas)\n"
        "cam_panel.rectW = Channel.constant(200)\n"
        "cam_panel.rectH = Channel.constant(100)\n"
        "local cam_child = Scene.createImage('cam2.png', 'normal', 'overlay')\n"
        "cam_child:setParent(cam_panel)\n"
        "cam_child.anchorMinX = Channel.constant(0.5)\n"
        "cam_child.anchorMaxX = Channel.constant(0.5)\n"
        "cam_child.rectW = Channel.constant(50)\n"
        "cam_child.rectH = Channel.constant(50)\n"
        "local cam_panel2 = Scene.createImage('cam3.png', 'normal', 'overlay')\n"
        "cam_panel2:setParent(Scene.cameraCanvas)\n"
        "cam_panel2.rectW = Channel.constant(100)\n"
        "cam_panel2.rectH = Channel.constant(50)\n";

    const std::string temp_dir = "build/test_tmp_p3_fix14";
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);
    {
        std::ofstream ofs(temp_dir + "/init.lua", std::ios::binary);
        ofs << lua_src;
    }
    ScLuaCompileOptions copts{};
    copts.scenecontrol_dir = temp_dir;
    auto compiled = ScenecontrolLuaCompiler::compile(copts);
    std::filesystem::remove_all(temp_dir, ec);
    ARK_CHECK(compiled.ok);

    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    const auto& b = *bindings_ptr;

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));
    P3UiApiHarness ui_harness(&bridge);

    P3TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 88;
    isolator.begin_gameplay_session("test_p3_fix14", &fake_scene);
    isolator.bind_result_run(&fake_scene, 1001u, 88u, 2, 1u);

    MockNode* scene_node = ops->alloc_node("GameScene");
    MockNode* screen_canvas = ops->alloc_node("ScreenCanvas");
    MockNode* jacket_node = ops->alloc_node("Jacket");
    jacket_node->pos = {120.0f, 520.0f};
    jacket_node->size = {160.0f, 160.0f};
    jacket_node->anchor = {0.5f, 0.5f};

    const ArkNodeHandle scene_h = bridge.wrap_borrowed_node(scene_node, &fake_scene);
    const ArkNodeHandle screen_h = bridge.wrap_borrowed_node(screen_canvas, &fake_scene);
    const ArkNodeHandle jacket_h = bridge.wrap_borrowed_node(jacket_node, &fake_scene);

    // Synthetic Cocos Camera buffer so GameplayVisualsService::get_camera_plane returns live pose
    struct alignas(16) P3CameraBuf {
        std::array<uint8_t, 2048> bytes{};
        void* ptr() noexcept { return bytes.data(); }
        void set_pose(const bindings::ResolvedBindings& rb, float fov, float x, float y, float z) {
            std::memset(bytes.data(), 0, bytes.size());
            const bindings::CocosCameraView cv(ptr(), rb);
            cv.set_field_of_view(fov);
            cv.set_aspect_ratio(16.0f / 9.0f);
            cv.set_near_plane(10.0f);
            cv.set_far_plane(10000.0f);
            cv.set_position_3d_or_field(bindings::RawVec3{x, y, z});
            cv.set_rotation_quat(bindings::RawQuat{0.0f, 0.0f, 0.0f, 1.0f});
        }
    } cam_buf;
    cam_buf.set_pose(b, 50.0f, 0.0f, 900.0f, 900.0f);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.cocos_bridge = &bridge;
    GameplayVisualsService visuals(vcfg);
    visuals.set_bindings(bindings_ptr);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.ground_camera = cam_buf.ptr();
    mock.scene = &fake_scene;
    mock.run_id = 1001u;
    visuals.set_mock_camera_binding_for_test(mock);
    visuals.set_mock_native_targets_for_test({
        {ARK_VISUAL_TARGET_SCENE, scene_h},
        {ARK_VISUAL_TARGET_SCREEN_CANVAS, screen_h},
        {ARK_VISUAL_TARGET_WORLD_CANVAS, scene_h},
        {ARK_VISUAL_TARGET_CAMERA_CANVAS, scene_h},
        {ARK_VISUAL_TARGET_JACKET, jacket_h},
    });

    // Wrap ArkGameplayVisualsAPI to verify per-frame shared geometry query counts (<= 1 per frame!)
    static const ArkGameplayVisualsAPI* s_real_vapi = nullptr;
    static uint32_t s_jacket_queries = 0;
    static uint32_t s_plane_queries = 0;
    s_real_vapi = &visuals.api_table();
    ArkGameplayVisualsAPI wrapped_vapi = visuals.api_table();
    wrapped_vapi.get_native_target_screen_rect =
        [](const ArkModContext* c, const ArkNativeVisualTargetHandle* h, ArkScreenRect2D* out) {
            ++s_jacket_queries;
            return s_real_vapi->get_native_target_screen_rect(c, h, out);
        };
    wrapped_vapi.get_camera_plane =
        [](const ArkModContext* c, float hw, float hh, ArkCameraPlane* out) {
            ++s_plane_queries;
            return s_real_vapi->get_camera_plane(c, hw, hh, out);
        };

    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
    post.set_gpu_feature_flags(true, true);

    P3DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    ScLayerRuntime layer_rt;
    layer_rt.bind_host_apis(ctx, &wrapped_vapi, &post.api_table(), &ui_harness.table);
    ARK_CHECK(layer_rt.bind_graph(&compiled.graph, ScViewportMetrics::make_16_by_9(1280.0f, 720.0f)));
    ARK_CHECK(layer_rt.attach_to_scene());

    auto find_handle_by_kind_and_asset = [&](ScLayerNodeKind kind, int nth = 0) -> uint64_t {
        int seen = 0;
        for (size_t i = 0; i < layer_rt.node_count(); ++i) {
            ScLayerRuntime::NodeInspection ni{};
            if (!layer_rt.inspect_node(i, ni)) return 0u;
            if (ni.kind == kind) {
                if (seen == nth) return ni.node_handle;
                ++seen;
            }
        }
        return 0u;
    };
    const uint64_t h_canvas = find_handle_by_kind_and_asset(ScLayerNodeKind::SelfCanvas, 0);
    const uint64_t h_child = find_handle_by_kind_and_asset(ScLayerNodeKind::SelfImage, 0);
    const uint64_t h_js = find_handle_by_kind_and_asset(ScLayerNodeKind::SelfSprite, 0);
    ARK_CHECK(h_js != 0);
    const uint64_t h_j1 = find_handle_by_kind_and_asset(ScLayerNodeKind::SelfImage, 1);
    const uint64_t h_cam1 = find_handle_by_kind_and_asset(ScLayerNodeKind::SelfImage, 3);
    const uint64_t h_cam_child = find_handle_by_kind_and_asset(ScLayerNodeKind::SelfImage, 4);
    const uint64_t h_text = find_handle_by_kind_and_asset(ScLayerNodeKind::SelfText, 0);
    ARK_CHECK(h_canvas && h_child && h_j1 && h_cam1 && h_cam_child && h_text);

    auto node_of = [&](uint64_t h) -> MockNode* {
        return static_cast<MockNode*>(bridge.raw_node_of(h));
    };

    // The empty container has no texture. Its local origin is the logical canvas pivot.
    ScContext sc_ctx{};
    s_jacket_queries = s_plane_queries = 0;
    sc_ctx.timing = 0.0;
    ARK_CHECK(compiled.graph.sample(sc_ctx));
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, true));
    ARK_CHECK(s_jacket_queries == 1u); // Shared across j1 & j2!
    ARK_CHECK(s_plane_queries == 1u);  // Shared across cam_panel & cam_panel2!
    const float sc169 = 1280.0f / 2048.0f;
    ARK_CHECK(near_f(node_of(h_child)->pos.x, 300.0f * sc169));
    ARK_CHECK(near_f(node_of(h_child)->size.x, 120.0f * sc169));
    ARK_CHECK(near_f(node_of(h_j1)->pos.x, 160.0f));
    ARK_CHECK(near_f(node_of(h_js)->pos.x, 10.0f * 160.0f / 201.0f));
    const float cam1_x0 = node_of(h_cam1)->pos.x;
    const float cam_child_x0 = node_of(h_cam_child)->pos.x;
    ARK_CHECK(layer_rt.text_rasterize_calls() == 1u && post.total_text_rasterizations() == 1u);

    // 1. Parent width changes (600 -> 300 at t=1000ms), child channels UNCHANGED -> child local offset halves.
    sc_ctx.timing = 1000.0;
    ARK_CHECK(compiled.graph.sample(sc_ctx));
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    ARK_CHECK(near_f(node_of(h_child)->pos.x, 150.0f * sc169));

    // 2. Parent pure translation (tx: 0 -> 150 at t=2000ms, width stays 300) -> parent moves, child keeps its local offset.
    const float canvas_x_before = node_of(h_canvas)->pos.x;
    sc_ctx.timing = 2000.0;
    ARK_CHECK(compiled.graph.sample(sc_ctx));
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    ARK_CHECK(std::fabs(node_of(h_canvas)->pos.x - canvas_x_before) > 10.0f);
    ARK_CHECK(near_f(node_of(h_child)->pos.x, 150.0f * sc169));

    // 3. Viewport changes 16:9 (1280x720) -> 4:3 (1024x768), child channels UNCHANGED -> position & size update!
    const float sc43 = 1024.0f / 2048.0f;
    layer_rt.set_viewport(ScViewportMetrics::make_4_by_3(1024.0f, 768.0f));
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    ARK_CHECK(near_f(node_of(h_child)->pos.x, 150.0f * sc43));
    ARK_CHECK(near_f(node_of(h_child)->size.x, 120.0f * sc43));
    // Restore 16:9 before testing Jacket & Camera independently
    layer_rt.set_viewport(ScViewportMetrics::make_16_by_9(1280.0f, 720.0f));
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    ARK_CHECK(near_f(node_of(h_child)->pos.x, 150.0f * sc169));

    // 4. Jacket bounds: moving jacket does NOT double-translate child; resizing jacket (160 -> 240) moves child 160 -> 240!
    jacket_node->pos = {260.0f, 520.0f};
    s_jacket_queries = 0;
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    ARK_CHECK(s_jacket_queries == 1u);
    ARK_CHECK(near_f(node_of(h_j1)->pos.x, 160.0f));
    jacket_node->size = {240.0f, 160.0f};
    s_jacket_queries = 0;
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    ARK_CHECK(s_jacket_queries == 1u);
    ARK_CHECK(near_f(node_of(h_j1)->pos.x, 240.0f));

    // 5. Camera pose changes (X: 0 -> 175, FOV: 50 -> 65): cam_panel moves with camera plane, cam_child does NOT double-translate!
    cam_buf.set_pose(b, 65.0f, 175.0f, 900.0f, 900.0f);
    s_plane_queries = 0;
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    ARK_CHECK(s_plane_queries == 1u);
    ARK_CHECK(near_f(node_of(h_cam1)->pos.x, cam1_x0 + 175.0f, 1e-1f));
    ARK_CHECK(near_f(node_of(h_cam_child)->pos.x, cam_child_x0, 1e-2f));

    // 6. Narrow ONLY the text container width (600 -> 180 at t=4000ms, text/font/color unchanged):
    //    MUST re-rasterize EXACTLY ONCE, then 1,000 steady frames with 0 re-rasterizations AND 0 heap allocations!
    const uint64_t rasters_before_narrow = layer_rt.text_rasterize_calls();
    const uint64_t svc_rasters_before_narrow = post.total_text_rasterizations();
    sc_ctx.timing = 4000.0;
    ARK_CHECK(compiled.graph.sample(sc_ctx));
    ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    ARK_CHECK(layer_rt.text_rasterize_calls() == rasters_before_narrow + 1u);
    ARK_CHECK(post.total_text_rasterizations() == svc_rasters_before_narrow + 1u);

    sc_test_begin_alloc_counting();
    for (int f = 1; f <= 1000; ++f) {
        sc_ctx.timing = 4000.0 + static_cast<double>(f);
        ARK_CHECK(compiled.graph.sample(sc_ctx));
        ARK_CHECK(layer_rt.update_frame(&compiled.graph, false));
    }
    ARK_CHECK(sc_test_end_alloc_counting() == 0u);
    ARK_CHECK(layer_rt.text_rasterize_calls() == rasters_before_narrow + 1u);
    ARK_CHECK(post.total_text_rasterizations() == svc_rasters_before_narrow + 1u);

    layer_rt.teardown();
    s_real_vapi = nullptr;
}

void test_p3_track_resolves_road_sprite_without_mock_target_map() {
    using namespace ark::runtime;
    auto ops = std::make_unique<MockNodeOps>();
    auto* road = ops->alloc_node("road");
    CocosBridge bridge(std::move(ops));
    const auto& layout = bindings::ResolvedBindings::baseline().gameplay;
    alignas(16) std::array<uint8_t, 4096> scene{}, layer{}, base{};
    void* tracks[] = {base.data()};
    auto put = [](auto& bytes, size_t offset, void* value) {
        ARK_CHECK(offset + sizeof(value) <= bytes.size());
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    };
    put(scene, layout.game_scene_track_layer_offset, layer.data());
    put(layer, layout.track_layer_tracks_vec_begin_offset, tracks);
    put(layer, layout.track_layer_tracks_vec_begin_offset + sizeof(void*), tracks + 1);
    put(base, layout.track_base_sprite_offset, road);

    GameplayContext gameplay(&bridge);
    gameplay.attach_game_scene(scene.data(), "track_fixture", 2);
    P3TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    isolator.begin_gameplay_session("track_fixture", scene.data());
    isolator.bind_result_run(scene.data(), 91u, 2u, 2, 1u);
    GameplayVisualsServiceConfig config{};
    config.gameplay = &gameplay;
    config.cocos_bridge = &bridge;
    config.isolator = &isolator;
    GameplayVisualsService visuals(config);
    P3DummyModCtx dummy{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);
    ArkNativeVisualTargetHandle handle{};
    ARK_CHECK(visuals.resolve_native_visual_target(ctx, ARK_VISUAL_TARGET_TRACK, nullptr, &handle) ==
              ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(bridge.raw_node_of(handle.node_handle) == road);
    road->opacity = 137;
    ARK_CHECK(visuals.attach_native_visual_target(ctx, ARK_VISUAL_TARGET_TRACK, nullptr, 0u, &handle) ==
              ARK_GAMEPLAY_VISUALS_OK);
    ArkNativeTargetState state{};
    state.state_mask = ARK_VISUAL_TARGET_STATE_OPACITY;
    state.color_rgba = 0xFFFFFF10u;
    ARK_CHECK(visuals.apply_native_target_state(ctx, &handle, &state) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(road->opacity == 16);
    ARK_CHECK(visuals.release_native_visual_targets(ctx) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(road->opacity == 137);
    // An unready track must not fall back to its shared render parent.
    put(base, layout.track_base_sprite_offset, nullptr);
    ARK_CHECK(visuals.resolve_native_visual_target(ctx, ARK_VISUAL_TARGET_TRACK, nullptr, &handle) ==
              ARK_GAMEPLAY_VISUALS_NOT_FOUND);
}

void test_p3_delayed_target_track_uniforms_and_retry() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;
    ScLuaCompileOptions options{};
    options.init_lua_source = R"lua(
        local track = Scene.track
        track.edgeLAlpha = Channel.constant(20)
        track.edgeRAlpha = Channel.constant(40)
        track.lane1Alpha = Channel.constant(60)
        track.lane2Alpha = Channel.constant(80)
        track.lane3Alpha = Channel.constant(100)
        track.lane4Alpha = Channel.keyframe():addKey(0, 120):addKey(1000, 240, 'l')
        local badge = Scene.createImage("badge.png", "default", "overlay")
        badge:setParent(Scene.jacket)
    )lua";
    auto compiled = ScenecontrolLuaCompiler::compile(options);
    ARK_CHECK(compiled.ok);
    struct Sink {
        int track_attaches = 0;
        int track_writes = 0;
        int parent_attaches = 0;
        int sprites = 0;
        uint64_t parent = 0;
        int compiles = 0;
        std::array<float, 4> lanes{};
        std::array<float, 2> edges{};
    } sink;
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&sink);
    ArkGameplayVisualsAPI vis{};
    vis.struct_size = sizeof(vis);
    vis.resolve_native_visual_target = [](const ArkModContext*, ArkNativeVisualTargetId id, const char*,
                                          ArkNativeVisualTargetHandle* h) {
        h->target_id = id;
        h->node_handle = 12u;
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vis.attach_native_visual_target = [](const ArkModContext* c, ArkNativeVisualTargetId id, const char*, uint32_t,
                                         ArkNativeVisualTargetHandle* h) {
        auto& s = *reinterpret_cast<Sink*>(const_cast<ArkModContext*>(c));
        h->target_id = id;
        if (id == ARK_VISUAL_TARGET_TRACK) {
            ++s.track_attaches;
            h->node_handle = 22;
        } else if (id == ARK_VISUAL_TARGET_JACKET) {
            if (++s.parent_attaches == 1) return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
            h->node_handle = 33;
        } else return ARK_GAMEPLAY_VISUALS_NOT_FOUND;
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vis.apply_native_target_state = [](const ArkModContext* c, const ArkNativeVisualTargetHandle* h,
                                       const ArkNativeTargetState*) {
        auto& s = *reinterpret_cast<Sink*>(const_cast<ArkModContext*>(c));
        if (h->node_handle == 22 && ++s.track_writes == 1) return ARK_GAMEPLAY_VISUALS_UNAVAILABLE;
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    ArkGraphicsPostAPI post{};
    post.struct_size = sizeof(post);
    post.create_textured_sprite = [](const ArkModContext* c, uint64_t p, const char*, const ArkSpriteCreateDesc*, uint64_t* h) {
        auto& s = *reinterpret_cast<Sink*>(const_cast<ArkModContext*>(c));
        ++s.sprites;
        s.parent = p;
        *h = 44;
        return ARK_GRAPHICS_POST_OK;
    };
    post.compile_custom_program = [](const ArkModContext* c, const char*, const char*, const char*) {
        ++reinterpret_cast<Sink*>(const_cast<ArkModContext*>(c))->compiles;
        return ARK_GRAPHICS_POST_OK;
    };
    post.apply_program_to_handle = [](const ArkModContext*, uint64_t h, const char*) {
        return h == 22 ? ARK_GRAPHICS_POST_OK : ARK_GRAPHICS_POST_INVALID_ARG;
    };
    post.set_handle_uniform_vec4 = [](const ArkModContext* c, uint64_t, const char* key,
                                      float x, float y, float z, float w) {
        auto& s = *reinterpret_cast<Sink*>(const_cast<ArkModContext*>(c));
        if (std::strcmp(key, "u_scEdges") == 0) s.edges = {x, y};
        if (std::strcmp(key, "u_scLanes") == 0) s.lanes = {x, y, z, w};
        return ARK_GRAPHICS_POST_OK;
    };
    ScLayerRuntime runtime;
    runtime.bind_host_apis(ctx, &vis, &post, nullptr);
    ARK_CHECK(runtime.bind_graph(&compiled.graph));
    ScContext at{};
    ARK_CHECK(compiled.graph.sample(at));
    ARK_CHECK(runtime.update_frame(&compiled.graph, false));
    ARK_CHECK(runtime.has_pending_attachments() && !runtime.is_attached());
    ARK_CHECK(sink.track_attaches == 1 && sink.sprites == 0 && sink.compiles == 0);
    ARK_CHECK(runtime.update_frame(&compiled.graph, false));
    ARK_CHECK(runtime.is_attached() && sink.track_attaches == 1 && sink.parent_attaches == 2);
    ARK_CHECK(sink.sprites == 1 && sink.parent == 33 && sink.track_writes == 2);
    ARK_CHECK(sink.compiles == 1);
    ARK_CHECK(near_f(sink.edges[0], 20.0f/255) && near_f(sink.edges[1], 40.0f/255));
    for (size_t i = 0; i < 4; ++i) ARK_CHECK(near_f(sink.lanes[i], (60.0f + 20.0f * i)/255));
    at.timing = 1000;
    ARK_CHECK(compiled.graph.sample(at) && runtime.update_frame(&compiled.graph, false));
    ARK_CHECK(sink.compiles == 1 && sink.sprites == 1 && near_f(sink.lanes[3], 240.0f/255));
}

void test_p3_canvas_separation_clone_anchor_track_skin_and_plain_label_z() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // 1. Authored Scene.worldCanvas separates its own container inheriting parent camera_mask,
    //    default-parented world self-nodes attach under that separated container, and native
    //    world anchor remains untouched. Also verifies cloned native target anchor preservation
    //    and custom-resolution cloned track skin scale compensation.
    {
        auto ops = std::make_unique<MockNodeOps>();
        MockNodeOps* ops_raw = ops.get();
        ops_raw->on_set_sprite_texture = [](MockNode* n, std::string_view tex) {
            if (tex.find("custom_hd_track.png") != std::string_view::npos) {
                n->size = {1024.0f, 2048.0f};
            }
        };
        MockNode* scene_n = ops_raw->alloc_node("GameScene");
        MockNode* world_anchor = ops_raw->alloc_node("TrackLayer");
        world_anchor->camera_mask = 4u;
        world_anchor->pos = {10.0f, 20.0f};
        MockNode* screen_anchor = ops_raw->alloc_node("UILayer");
        screen_anchor->camera_mask = 1u;
        MockNode* jacket_n = ops_raw->alloc_node("jacket");
        jacket_n->pos = {320.0f, 480.0f};
        jacket_n->pos_z = -50.0f;
        jacket_n->size = {256.0f, 256.0f};
        MockNode* score_n = ops_raw->alloc_node("score");
        score_n->pos = {600.0f, 700.0f};
        MockNode* track_n = ops_raw->alloc_node("track");
        track_n->size = {512.0f, 1024.0f};
        track_n->scale = {1.0f, 1.0f};
        ops_raw->add_child(scene_n, world_anchor, 0);
        ops_raw->add_child(scene_n, screen_anchor, 1);
        ops_raw->add_child(screen_anchor, jacket_n, 2);
        ops_raw->add_child(screen_anchor, score_n, 3);
        ops_raw->add_child(world_anchor, track_n, 4);

        CocosBridge bridge(std::move(ops));
        int fake_scene = 0;
        const ArkNodeHandle scene_h = bridge.wrap_borrowed_node(scene_n, &fake_scene);
        const ArkNodeHandle world_h = bridge.wrap_borrowed_node(world_anchor, &fake_scene);
        const ArkNodeHandle screen_h = bridge.wrap_borrowed_node(screen_anchor, &fake_scene);
        const ArkNodeHandle jacket_h = bridge.wrap_borrowed_node(jacket_n, &fake_scene);
        const ArkNodeHandle score_h = bridge.wrap_borrowed_node(score_n, &fake_scene);
        const ArkNodeHandle track_h = bridge.wrap_borrowed_node(track_n, &fake_scene);

        P3TestOnlineSyncIsolator isolator;
        isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        isolator.begin_gameplay_session("p3_fix_suite", &fake_scene);
        isolator.bind_result_run(&fake_scene, 511u, 51u, 2, 1u);

        GameplayVisualsServiceConfig vcfg{};
        vcfg.isolator = &isolator;
        vcfg.cocos_bridge = &bridge;
        GameplayVisualsService visuals(vcfg);
        GameplayVisualsService::MockCameraBinding mock_cam{};
        mock_cam.scene = &fake_scene;
        mock_cam.run_id = 511u;
        visuals.set_mock_camera_binding_for_test(mock_cam);
        visuals.set_mock_native_targets_for_test({
            {ARK_VISUAL_TARGET_SCENE, scene_h},
            {ARK_VISUAL_TARGET_WORLD_CANVAS, world_h},
            {ARK_VISUAL_TARGET_SCREEN_CANVAS, screen_h},
            {ARK_VISUAL_TARGET_JACKET, jacket_h},
            {ARK_VISUAL_TARGET_SCORE_LABEL, score_h},
            {ARK_VISUAL_TARGET_TRACK, track_h},
        });

        GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
        P3UiApiHarness ui_harness(&bridge);
        ui_harness.table.raw_node_of = [](uint64_t h) -> void* {
            return P3UiApiHarness::s_bridge ? P3UiApiHarness::s_bridge->raw_node_of(h) : nullptr;
        };
        ui_harness.table.set_handle_sprite_texture = [](uint64_t h, const char* path) -> bool {
            return P3UiApiHarness::s_bridge && path && P3UiApiHarness::s_bridge->set_sprite_texture(h, path);
        };
        ui_harness.table.inspect_node = [](void* raw, ArkUiNodeInfo* out) -> bool {
            if (!raw || !out) return false;
            const auto* mn = static_cast<const MockNode*>(raw);
            std::memset(out, 0, sizeof(*out));
            out->node_ptr = raw;
            out->width = mn->size.x;
            out->height = mn->size.y;
            out->scale_x = mn->scale.x;
            out->scale_y = mn->scale.y;
            return true;
        };

        P3DummyModCtx dummy{};
        const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);

        // (a) Cloned native target anchor preservation:
        // First attach & move native jacket away from its baseline {320, 480}.
        ArkNativeVisualTargetHandle orig_jacket{};
        ARK_CHECK(visuals.attach_native_visual_target(ctx, ARK_VISUAL_TARGET_JACKET, nullptr, 0u, &orig_jacket) ==
                  ARK_GAMEPLAY_VISUALS_OK);
        ArkNativeTargetState move_orig{};
        move_orig.struct_size = sizeof(move_orig);
        move_orig.state_mask = ARK_VISUAL_TARGET_STATE_POS_X | ARK_VISUAL_TARGET_STATE_POS_Y;
        move_orig.pos_x = 100.0f;
        move_orig.pos_y = 100.0f;
        ARK_CHECK(visuals.apply_native_target_state(ctx, &orig_jacket, &move_orig) == ARK_GAMEPLAY_VISUALS_OK);
        ARK_CHECK(near_f(jacket_n->pos.x, 100.0f) && near_f(jacket_n->pos.y, 100.0f));

        // Clone jacket: must inherit original template baseline {320, 480} (NOT mutated {100, 100} or {0, 0})!
        ArkNativeVisualTargetHandle cloned_jacket{};
        ARK_CHECK(visuals.attach_native_visual_target(
                      ctx, ARK_VISUAL_TARGET_JACKET, nullptr, ARK_VISUAL_TARGET_FLAG_CLONE, &cloned_jacket) ==
                  ARK_GAMEPLAY_VISUALS_OK);
        ArkNativeTargetState offset_st{};
        offset_st.struct_size = sizeof(offset_st);
        offset_st.state_mask = ARK_VISUAL_TARGET_STATE_POS_X | ARK_VISUAL_TARGET_STATE_POS_Y |
                               ARK_VISUAL_TARGET_STATE_ANCHORED_OFFSET;
        offset_st.pos_x = 50.0f;
        offset_st.pos_y = -30.0f;
        ARK_CHECK(visuals.apply_native_target_state(ctx, &cloned_jacket, &offset_st) == ARK_GAMEPLAY_VISUALS_OK);
        auto* cloned_jacket_raw = static_cast<MockNode*>(bridge.raw_node_of(cloned_jacket.node_handle));
        ARK_CHECK(cloned_jacket_raw != nullptr && cloned_jacket_raw != jacket_n);
        ARK_CHECK(near_f(cloned_jacket_raw->pos.x, 370.0f) && near_f(cloned_jacket_raw->pos.y, 450.0f));

        // Clone score (template never attached -> no baseline entry): captures score's initial pos {600, 700}.
        ArkNativeVisualTargetHandle cloned_score{};
        ARK_CHECK(visuals.attach_native_visual_target(
                      ctx, ARK_VISUAL_TARGET_SCORE_LABEL, nullptr, ARK_VISUAL_TARGET_FLAG_CLONE, &cloned_score) ==
                  ARK_GAMEPLAY_VISUALS_OK);
        offset_st.pos_x = 10.0f;
        offset_st.pos_y = 20.0f;
        ARK_CHECK(visuals.apply_native_target_state(ctx, &cloned_score, &offset_st) == ARK_GAMEPLAY_VISUALS_OK);
        auto* cloned_score_raw = static_cast<MockNode*>(bridge.raw_node_of(cloned_score.node_handle));
        ARK_CHECK(cloned_score_raw != nullptr && cloned_score_raw != score_n);
        ARK_CHECK(near_f(cloned_score_raw->pos.x, 610.0f) && near_f(cloned_score_raw->pos.y, 720.0f));
        ARK_CHECK(visuals.release_native_visual_targets(ctx) == ARK_GAMEPLAY_VISUALS_OK);

        // (b) Authored Scene.worldCanvas + default-parented world image + cloned track HD skin scale compensation
        // Use a live GameplayContext (no mock_native_targets_ override on WORLD_CANVAS) so
        // GameplayVisualsService exercises the real separated-container creation path.
        {
            auto live_ops = std::make_unique<MockNodeOps>();
            MockNodeOps* live_ops_raw = live_ops.get();
            live_ops_raw->on_set_sprite_texture = [](MockNode* n, std::string_view tex) {
                if (tex.find("custom_hd_track.png") != std::string_view::npos) {
                    n->size = {1024.0f, 2048.0f};
                }
            };
            MockNode* live_scene_n = live_ops_raw->alloc_node("GameScene");
            live_scene_n->camera_mask = 4u;
            live_scene_n->pos = {10.0f, 20.0f};
            MockNode* live_track_n = live_ops_raw->alloc_node("track");
            live_track_n->size = {512.0f, 1024.0f};
            live_track_n->scale = {1.0f, 1.0f};
            live_ops_raw->add_child(live_scene_n, live_track_n, 0);

            CocosBridge live_bridge(std::move(live_ops));
            GameplayContext live_gameplay(&live_bridge);
            live_gameplay.attach_game_scene(live_scene_n, "p3_world_canvas_sep", 2);
            const ArkNodeHandle live_scene_h = live_gameplay.scene_handle();
            const ArkNodeHandle live_track_h = live_bridge.wrap_borrowed_node(live_track_n, live_scene_n);

            P3TestOnlineSyncIsolator live_iso;
            live_iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
            live_iso.begin_gameplay_session("p3_world_canvas_sep", live_scene_n);
            live_iso.bind_result_run(live_scene_n, 513u, 53u, 2, 1u);

            GameplayVisualsServiceConfig live_vcfg{};
            live_vcfg.gameplay = &live_gameplay;
            live_vcfg.isolator = &live_iso;
            live_vcfg.cocos_bridge = &live_bridge;
            GameplayVisualsService live_visuals(live_vcfg);
            // Mock ONLY Track so WORLD_CANVAS resolves through GameplayContext and takes the
            // real separated-container creation path in attach_native_visual_target.
            live_visuals.set_mock_native_targets_for_test({
                {ARK_VISUAL_TARGET_TRACK, live_track_h},
            });

            GraphicsPostService live_post(&live_bridge, nullptr, &live_iso, nullptr, nullptr);
            P3UiApiHarness live_ui(&live_bridge);
            live_ui.table.raw_node_of = [](uint64_t h) -> void* {
                return P3UiApiHarness::s_bridge ? P3UiApiHarness::s_bridge->raw_node_of(h) : nullptr;
            };
            live_ui.table.set_handle_sprite_texture = [](uint64_t h, const char* path) -> bool {
                return P3UiApiHarness::s_bridge && path && P3UiApiHarness::s_bridge->set_sprite_texture(h, path);
            };
            live_ui.table.inspect_node = [](void* raw, ArkUiNodeInfo* out) -> bool {
                if (!raw || !out) return false;
                const auto* mn = static_cast<const MockNode*>(raw);
                std::memset(out, 0, sizeof(*out));
                out->node_ptr = raw;
                out->width = mn->size.x;
                out->height = mn->size.y;
                out->scale_x = mn->scale.x;
                out->scale_y = mn->scale.y;
                return true;
            };

            ScLuaCompileOptions opts{};
            opts.init_lua_source = R"lua(
                Scene.worldCanvas.translationX = Channel.constant(1.5)
                Scene.worldCanvas.alpha = Channel.constant(180)
                local spr = Scene.createSprite("test.png", "default", "default")
                spr.setParent(Scene.worldCanvas)
                local t2 = Scene.track:copy()
                t2:setTrackSprite("custom_hd_track.png")
                t2.scaleX = Channel.constant(2.0)
                t2.scaleY = Channel.constant(1.5)
            )lua";
            auto compiled = ScenecontrolLuaCompiler::compile(opts);
            ARK_CHECK(compiled.ok);

            ScLayerRuntime rt;
            rt.bind_host_apis(ctx, &live_visuals.api_table(), &live_post.api_table(), &live_ui.table);
            ARK_CHECK(rt.bind_graph(&compiled.graph));
            ARK_CHECK(rt.attach_to_scene());
            ScContext sc_ctx{};
            ARK_CHECK(compiled.graph.sample(sc_ctx));
            ARK_CHECK(rt.update_frame(&compiled.graph, true));

            uint64_t world_canvas_h = 0, img_h = 0, track_clone_h = 0;
            for (size_t i = 0; i < rt.node_count(); ++i) {
                ScLayerRuntime::NodeInspection ni{};
                ARK_CHECK(rt.inspect_node(i, ni));
                if (ni.native_target_id == ARK_VISUAL_TARGET_WORLD_CANVAS) world_canvas_h = ni.node_handle;
                else if (ni.kind == ScLayerNodeKind::SelfImage || ni.kind == ScLayerNodeKind::SelfSprite) img_h = ni.node_handle;
                else if (ni.native_target_id == ARK_VISUAL_TARGET_TRACK && ni.node_handle != live_track_h) {
                    track_clone_h = ni.node_handle;
                }
            }
            ARK_CHECK(world_canvas_h != 0 && world_canvas_h != live_scene_h);
            ARK_CHECK(img_h != 0 && track_clone_h != 0 && track_clone_h != live_track_h);

            auto* canvas_raw = static_cast<MockNode*>(live_bridge.raw_node_of(world_canvas_h));
            auto* img_raw = static_cast<MockNode*>(live_bridge.raw_node_of(img_h));
            auto* track_clone_raw = static_cast<MockNode*>(live_bridge.raw_node_of(track_clone_h));
            ARK_CHECK(canvas_raw != nullptr && img_raw != nullptr && track_clone_raw != nullptr);

            // The explicit worldCanvas parent inherits the world camera mask (4),
            // while native live_scene_n anchor remains untouched!
            ARK_CHECK(canvas_raw->parent == live_scene_n);
            ARK_CHECK(canvas_raw->camera_mask == 4u);
            ARK_CHECK(canvas_raw->opacity == 180u);
            ARK_CHECK(img_raw->parent == canvas_raw);
            ARK_CHECK(near_f(live_scene_n->pos.x, 10.0f) && near_f(live_scene_n->pos.y, 20.0f));
            ARK_CHECK(live_scene_n->opacity == 255u);

            // Cloned track with 2x-res HD skin (512x1024 -> 1024x2048) compensates scale: 2.0*0.5=1.0, 1.5*0.5=0.75!
            ARK_CHECK(track_clone_raw->texture.find("custom_hd_track.png") != std::string::npos);
            ARK_CHECK(near_f(track_clone_raw->scale.x, 1.0f) && near_f(track_clone_raw->scale.y, 0.75f));
            // Second frame re-apply preserves compensation rather than clobbering back to 2.0 / 1.5.
            ARK_CHECK(rt.update_frame(&compiled.graph, true));
            ARK_CHECK(near_f(track_clone_raw->scale.x, 1.0f) && near_f(track_clone_raw->scale.y, 0.75f));

            rt.teardown();
        }
    }

    // 2. GraphicsPostService::set_node_global_z syncs plain_label, and both set_node_order &
    //    set_node_global_z recover cleanly if plain_label was removed externally.
    {
        auto ops = std::make_unique<MockNodeOps>();
        MockNodeOps* ops_raw = ops.get();
        ops_raw->simulate_native_cocos_ops = true;
        MockNode* scene_n = ops_raw->alloc_node("GameScene");
        MockNode* root_n = ops_raw->alloc_node("UILayer");
        ops_raw->add_child(scene_n, root_n, 0);

        CocosBridge bridge(std::move(ops));
        int fake_scene = 0;
        const ArkNodeHandle root_h = bridge.wrap_borrowed_node(root_n, &fake_scene);

        P3TestOnlineSyncIsolator isolator;
        isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        isolator.begin_gameplay_session("p3_plain_label_z", &fake_scene);
        isolator.bind_result_run(&fake_scene, 512u, 52u, 2, 1u);

        GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
        P3DummyModCtx dummy{};
        const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);

        ArkSpriteCreateDesc sdesc{};
        sdesc.struct_size = sizeof(sdesc);
        sdesc.flags = ARK_SPRITE_CREATE_CONTAINER;
        uint64_t text_h = 0;
        ARK_CHECK(post.create_textured_sprite(ctx, root_h, nullptr, &sdesc, &text_h) == ARK_GRAPHICS_POST_OK);
        ARK_CHECK(text_h != 0);

        ArkRichTextDesc tdesc{};
        tdesc.struct_size = sizeof(tdesc);
        tdesc.text_utf8 = "Hello";
        tdesc.text_len = 5u;
        tdesc.font_size = 24.0f;
        tdesc.max_width = 200.0f;
        tdesc.max_height = 60.0f;
        tdesc.base_rgba = 0xFFFFFFFFu;
        uint32_t pw = 0, ph = 0;
        ARK_CHECK(post.rasterize_rich_text_to_sprite(ctx, text_h, &tdesc, &pw, &ph) == ARK_GRAPHICS_POST_OK);

        const auto rec1 = post.inspect_handle(text_h);
        ARK_CHECK(rec1.has_value() && rec1->plain_label != kInvalidNodeHandle);
        const uint64_t label_h = rec1->plain_label;
        auto* text_raw = static_cast<MockNode*>(bridge.raw_node_of(text_h));
        auto* label_raw = static_cast<MockNode*>(bridge.raw_node_of(label_h));
        ARK_CHECK(text_raw != nullptr && label_raw != nullptr);

        // set_node_global_z must synchronize BOTH container and plain_label!
        ARK_CHECK(post.set_node_global_z(ctx, text_h, 42.5f) == ARK_GRAPHICS_POST_OK);
        ARK_CHECK(near_f(text_raw->global_z, 42.5f) && near_f(label_raw->global_z, 42.5f));

        // External removal of plain_label must NOT break subsequent set_node_order or set_node_global_z!
        ARK_CHECK(bridge.remove_node(label_h));
        ARK_CHECK(!bridge.is_valid(label_h));
        ARK_CHECK(post.set_node_order(ctx, text_h, 7, 13.5f, 2u) == ARK_GRAPHICS_POST_OK);
        ARK_CHECK(text_raw->z_order == 7 && near_f(text_raw->global_z, 13.5f) && text_raw->camera_mask == 2u);
        const auto rec2 = post.inspect_handle(text_h);
        ARK_CHECK(rec2.has_value() && rec2->plain_label == kInvalidNodeHandle);
        ARK_CHECK(post.set_node_global_z(ctx, text_h, 9.0f) == ARK_GRAPHICS_POST_OK);
        ARK_CHECK(near_f(text_raw->global_z, 9.0f));
    }
}

void test_p3_faithful_arccreate_render_layer_and_sorting_layer_separation() {
    using namespace ark_scenecontrol_ext;

    // 1. parse_sc_render_layer matches ArcCreate Scene.GetLayer(string)
    bool known = false;
    ARK_CHECK(parse_sc_render_layer("background", &known) == ScRenderLayer::Background && known);
    ARK_CHECK(parse_sc_render_layer("Background", &known) == ScRenderLayer::Background && known);
    ARK_CHECK(parse_sc_render_layer("notes", &known) == ScRenderLayer::Notes && known);
    ARK_CHECK(parse_sc_render_layer("overlay", &known) == ScRenderLayer::Overlay && known);
    ARK_CHECK(parse_sc_render_layer("default", &known) == ScRenderLayer::Overlay && known);
    ARK_CHECK(parse_sc_render_layer("topmost", &known) == ScRenderLayer::Overlay && !known);

    // 2. Descriptor parsing separates render_layer from initial_layer (sorting layer)
    ScControllerDescriptor desc{};
    ARK_CHECK(parse_controller_descriptor("sprite.bg_art.png,default,background,0.5,0.5", desc));
    ARK_CHECK(desc.render_layer == ScRenderLayer::Background);
    ARK_CHECK(desc.initial_layer == ScSortLayer::Default);

    ARK_CHECK(parse_controller_descriptor("text.default,40,1.0,middlecenter,notes", desc));
    ARK_CHECK(desc.render_layer == ScRenderLayer::Notes);
    ARK_CHECK(desc.initial_layer == ScSortLayer::Default);

    // 3. Screen-space renderLayer strictly governs camera mask (never kicked onto 3D USER2=4!)
    const ScSortLayer all_sorts[] = {
        ScSortLayer::Default, ScSortLayer::Background, ScSortLayer::Track,
        ScSortLayer::Foreground, ScSortLayer::UI, ScSortLayer::Effect, ScSortLayer::Topmost,
    };
    for (ScSortLayer sl : all_sorts) {
        ARK_CHECK(camera_mask_for_layer(ScRenderSpace::Screen, ScRenderLayer::Background, sl) == 8u);
        ARK_CHECK(camera_mask_for_layer(ScRenderSpace::Screen, ScRenderLayer::Notes, sl) == 1u);
        ARK_CHECK(camera_mask_for_layer(ScRenderSpace::Screen, ScRenderLayer::Overlay, sl) == 1u);
        // World/Camera space ALWAYS stays on 3D USER2 (4u), never kicked to 2D ortho USER3 (8u)!
        ARK_CHECK(camera_mask_for_layer(ScRenderSpace::World, ScRenderLayer::Background, sl) == 4u);
        ARK_CHECK(camera_mask_for_layer(ScRenderSpace::World, ScRenderLayer::Notes, sl) == 4u);
        ARK_CHECK(camera_mask_for_layer(ScRenderSpace::World, ScRenderLayer::Overlay, sl) == 4u);
    }

    // 4. Strict GlobalZOrder monotonicity matching ArcCreate TagManager.asset (Default..Topmost)
    //    and non-overlapping separation across renderLayers & native note queues [-1000010, +25].
    for (size_t i = 0; i + 1 < std::size(all_sorts); ++i) {
        ARK_CHECK(global_z_for_layer(ScRenderSpace::Screen, ScRenderLayer::Background, all_sorts[i], 32767) <
                  global_z_for_layer(ScRenderSpace::Screen, ScRenderLayer::Background, all_sorts[i + 1], -32768));
        ARK_CHECK(global_z_for_layer(ScRenderSpace::Screen, ScRenderLayer::Notes, all_sorts[i], 32767) <
                  global_z_for_layer(ScRenderSpace::Screen, ScRenderLayer::Notes, all_sorts[i + 1], -32768));
        ARK_CHECK(global_z_for_layer(ScRenderSpace::Screen, ScRenderLayer::Overlay, all_sorts[i], 32767) <
                  global_z_for_layer(ScRenderSpace::Screen, ScRenderLayer::Overlay, all_sorts[i + 1], -32768));
        ARK_CHECK(global_z_for_layer(ScRenderSpace::World, ScRenderLayer::Background, all_sorts[i], 32767) <
                  global_z_for_layer(ScRenderSpace::World, ScRenderLayer::Background, all_sorts[i + 1], -32768));
        ARK_CHECK(global_z_for_layer(ScRenderSpace::World, ScRenderLayer::Notes, all_sorts[i], 32767) <
                  global_z_for_layer(ScRenderSpace::World, ScRenderLayer::Notes, all_sorts[i + 1], -32768));
        ARK_CHECK(global_z_for_layer(ScRenderSpace::World, ScRenderLayer::Overlay, all_sorts[i], 32767) <
                  global_z_for_layer(ScRenderSpace::World, ScRenderLayer::Overlay, all_sorts[i + 1], -32768));
    }
    // Background camera sprites always render strictly above stock BG (0.0f)
    ARK_CHECK(global_z_for_layer(ScRenderSpace::Screen, ScRenderLayer::Background, ScSortLayer::Default, -32768) > 0.0f);
    // Screen Notes sits strictly below Screen Overlay; Screen Overlay Default+0 == exact 0.0f (GrabPass legal)
    ARK_CHECK(global_z_for_layer(ScRenderSpace::Screen, ScRenderLayer::Notes, ScSortLayer::Topmost, 32767) <
              global_z_for_layer(ScRenderSpace::Screen, ScRenderLayer::Overlay, ScSortLayer::Default, -32768));
    ARK_CHECK(global_z_for_layer(ScRenderSpace::Screen, ScRenderLayer::Overlay, ScSortLayer::Default, 0) == 0.0f);

    // World space NEVER slices into native Track/Hold/Tap/ArcTap/ArcCap/Arc/LaneFlash queue [-1000010, +25]
    for (ScRenderLayer rl : {ScRenderLayer::Background, ScRenderLayer::Notes, ScRenderLayer::Overlay}) {
        for (ScSortLayer sl : all_sorts) {
            for (int32_t s : {-32768, 0, 32767}) {
                const float gz = global_z_for_layer(ScRenderSpace::World, rl, sl, s);
                ARK_CHECK(gz < -1000010.0f || gz > 25.0f);
            }
        }
    }
    // taishou/grid.lua pattern: WorldCanvas + renderLayer='background' renders strictly behind Hold (-1000003) & Tap (-1000002)
    ARK_CHECK(global_z_for_layer(ScRenderSpace::World, ScRenderLayer::Background, ScSortLayer::Topmost, 32767) < -1000010.0f);
}

void test_p3_track_pose_delta_and_clone_sort_ulp_order() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // 1. Hz regression: Scene.track with Position enabled (rest pos/rot, scaleX = 2 * 1.7896)
    //    MUST emit ARK_VISUAL_TARGET_STATE_POSE_DELTA and leave POS/ROT untouched!
    {
        const std::string track_pose_json = R"([
          {"Type":"versioning","Properties":[0]},
          {"Type":"channel.const","Properties":[1]},
          {"Type":"channel.const","Properties":[0]},
          {"Type":"channel.const","Properties":[53.5]},
          {"Type":"channel.const","Properties":[270]},
          {"Type":"channel.const","Properties":[3.5792]},
          {"Type":"channel.const","Properties":[255]},
          {"Type":"channel.string.key","Properties":["0,Track"]},
          {"Type":"track","Properties":[null,1,true,2,2,3,4,2,2,5,1,1,false,6,6,6,6,2,2,2,false,7,2,6,false,2,2,1,1,false,6,6,6,6,6,6,null]}
        ])";
        ScGraph g;
        std::string err;
        ARK_CHECK(ScGraph::parse_sc_json(track_pose_json, &g, &err));

        struct Sink {
            ArkNativeTargetState last{};
            bool applied = false;
        } sink{};
        ArkGameplayVisualsAPI vapi{};
        vapi.struct_size = static_cast<uint32_t>(sizeof(vapi));
        vapi.api_version = ARK_GAMEPLAY_VISUALS_API_VERSION;
        vapi.attach_native_visual_target = +[](const ArkModContext*, ArkNativeVisualTargetId id, const char*, uint32_t,
                                               ArkNativeVisualTargetHandle* out) -> ArkGameplayVisualsStatus {
            out->target_id = id;
            out->node_handle = 10u;
            return ARK_GAMEPLAY_VISUALS_OK;
        };
        vapi.release_native_visual_targets = +[](const ArkModContext*) -> ArkGameplayVisualsStatus {
            return ARK_GAMEPLAY_VISUALS_OK;
        };
        vapi.apply_native_target_state = +[](const ArkModContext* c, const ArkNativeVisualTargetHandle*,
                                             const ArkNativeTargetState* st) -> ArkGameplayVisualsStatus {
            auto* s = const_cast<Sink*>(reinterpret_cast<const Sink*>(c));
            s->last = *st;
            s->applied = true;
            return ARK_GAMEPLAY_VISUALS_OK;
        };

        ScLayerRuntime rt;
        rt.bind_host_apis(reinterpret_cast<const ArkModContext*>(&sink), &vapi, nullptr, nullptr);
        ARK_CHECK(rt.bind_graph(&g));
        ARK_CHECK(rt.attach_to_scene());
        ScContext sc_ctx{};
        ARK_CHECK(g.sample(sc_ctx));
        ARK_CHECK(rt.update_frame(&g, true));
        ARK_CHECK(sink.applied);
        ARK_CHECK((sink.last.state_mask & ARK_VISUAL_TARGET_STATE_POSE_DELTA) != 0u);
        ARK_CHECK((sink.last.state_mask & (ARK_VISUAL_TARGET_STATE_POS_X | ARK_VISUAL_TARGET_STATE_POS_Y |
                                           ARK_VISUAL_TARGET_STATE_POS_Z | ARK_VISUAL_TARGET_STATE_ROT_X |
                                           ARK_VISUAL_TARGET_STATE_ROT_Y | ARK_VISUAL_TARGET_STATE_ROT_Z)) == 0u);
        ARK_CHECK((sink.last.state_mask & ARK_VISUAL_TARGET_STATE_SCALE_X) != 0u);
        ARK_CHECK(near_f(sink.last.scale_x, 2.0f, 1e-3f));
        rt.reset_all();
    }

    // 2. grode regression: Scene.track clones ($track) with sort = -1, 0, 1, 2 on Track layer
    //    MUST map to strictly ordered IEEE-754 representable globalZ values around -1000007.0f
    //    and strictly below divlines (-1000006.0f), emitting GLOBAL_Z without LOCAL_Z!
    {
        const std::string clone_sort_json = R"([
          {"Type":"versioning","Properties":[0]},
          {"Type":"channel.const","Properties":[1]},
          {"Type":"channel.const","Properties":[0]},
          {"Type":"channel.const","Properties":[-1]},
          {"Type":"channel.const","Properties":[2]},
          {"Type":"channel.const","Properties":[255]},
          {"Type":"channel.string.key","Properties":["0,Track"]},
          {"Type":"channel.string.key","Properties":["0,Foreground"]},
          {"Type":"track","Properties":[null,1,false,2,2,2,2,2,2,1,1,1,false,5,5,5,5,2,2,2,true,6,2,5,false,2,2,1,1,false,5,5,5,5,5,5,null]},
          {"Type":"$track","Properties":[null,1,false,2,2,2,2,2,2,1,1,1,false,5,5,5,5,2,2,2,true,6,3,5,false,2,2,1,1,false,5,5,5,5,5,5,null]},
          {"Type":"$track","Properties":[null,1,false,2,2,2,2,2,2,1,1,1,false,5,5,5,5,2,2,2,true,6,1,5,false,2,2,1,1,false,5,5,5,5,5,5,null]},
          {"Type":"$track","Properties":[null,1,false,2,2,2,2,2,2,1,1,1,false,5,5,5,5,2,2,2,true,6,4,5,false,2,2,1,1,false,5,5,5,5,5,5,null]},
          {"Type":"$track","Properties":[null,1,false,2,2,2,2,2,2,1,1,1,false,5,5,5,5,2,2,2,true,7,2,5,false,2,2,1,1,false,5,5,5,5,5,5,null]}
        ])";
        ScGraph g;
        std::string err;
        ARK_CHECK(ScGraph::parse_sc_json(clone_sort_json, &g, &err));

        struct MultiSink {
            uint64_t next_h = 100u;
            std::unordered_map<uint64_t, ArkNativeTargetState> states;
        } msink{};
        ArkGameplayVisualsAPI vapi{};
        vapi.struct_size = static_cast<uint32_t>(sizeof(vapi));
        vapi.api_version = ARK_GAMEPLAY_VISUALS_API_VERSION;
        vapi.attach_native_visual_target = +[](const ArkModContext* c, ArkNativeVisualTargetId id, const char*, uint32_t,
                                               ArkNativeVisualTargetHandle* out) -> ArkGameplayVisualsStatus {
            auto* s = const_cast<MultiSink*>(reinterpret_cast<const MultiSink*>(c));
            out->target_id = id;
            out->node_handle = s->next_h++;
            return ARK_GAMEPLAY_VISUALS_OK;
        };
        vapi.release_native_visual_targets = +[](const ArkModContext*) -> ArkGameplayVisualsStatus {
            return ARK_GAMEPLAY_VISUALS_OK;
        };
        vapi.apply_native_target_state = +[](const ArkModContext* c, const ArkNativeVisualTargetHandle* h,
                                             const ArkNativeTargetState* st) -> ArkGameplayVisualsStatus {
            auto* s = const_cast<MultiSink*>(reinterpret_cast<const MultiSink*>(c));
            s->states[h->node_handle] = *st;
            return ARK_GAMEPLAY_VISUALS_OK;
        };

        ScLayerRuntime rt;
        rt.bind_host_apis(reinterpret_cast<const ArkModContext*>(&msink), &vapi, nullptr, nullptr);
        ARK_CHECK(rt.bind_graph(&g));
        ARK_CHECK(rt.attach_to_scene());
        ScContext sc_ctx{};
        ARK_CHECK(g.sample(sc_ctx));
        ARK_CHECK(rt.update_frame(&g, true));
        ARK_CHECK(msink.states.size() == 5u);

        const auto& s_base = msink.states[100u]; // sort 0
        const auto& s_neg1 = msink.states[101u]; // sort -1
        const auto& s_pos1 = msink.states[102u]; // sort 1
        const auto& s_pos2 = msink.states[103u]; // sort 2
        const auto& s_fg   = msink.states[104u]; // Foreground, sort 0

        for (const auto* st : {&s_base, &s_neg1, &s_pos1, &s_pos2, &s_fg}) {
            ARK_CHECK((st->state_mask & ARK_VISUAL_TARGET_STATE_GLOBAL_Z) != 0u);
            ARK_CHECK((st->state_mask & ARK_VISUAL_TARGET_STATE_LOCAL_Z) == 0u);
        }
        ARK_CHECK(s_neg1.global_z < s_base.global_z);
        ARK_CHECK(s_base.global_z == -1000007.0f);
        ARK_CHECK(s_base.global_z < s_pos1.global_z);
        ARK_CHECK(s_pos1.global_z < s_pos2.global_z);
        ARK_CHECK(s_pos2.global_z < -1000006.0f); // Strictly behind divlines/critlines/Hold/Tap!
        ARK_CHECK(s_fg.global_z > 25.0f);        // Foreground sits above notes!
        rt.reset_all();
    }
}

void test_p3_c0pyf0x_non_cascade_pivot_reparented_clones_and_world_overlay_plane() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // Covers all c0pyf0x Taiko minigame & split-track fixes end-to-end:
    //  1. SelfSprite/SelfImage do NOT cascade opacity/color (alpha=0 parent does not hide children),
    //     while SelfCanvas keeps cascade_opacity == true.
    //  2. World children of SelfSprite receive parent pivot offset (w*px, h*py).
    //  3. Sprite with customParent referencing tg.0 resolves to World space (camera_mask == 4).
    //  4. Cloned $critline1 and $divline12 reparented under TrackPentiment.png (1024x256, pivot 0.5,0)
    //     reparent via ui_api.reparent_node, get +512 pivot offset, rest-scale normalization,
    //     strictly higher IEEE-754 global_z than TrackPentiment.png (< -1000010), and hide with parent.
    //  5. Mixed canvas.false (scaleZ=0, taiko/background.jpg + taiko/scroller.png) + World+Overlay
    //     Taiko notes mount canvas.false on screen_overlay_plane_handle_ (USER2=4, scale_z=1.0)
    //     for unified global_z ordering: TrackPentiment < $divline12 < -1000010 < background < scroller < note!
    ScLuaCompileOptions lopts{};
    lopts.init_lua_source = R"lua(
        local c = Scene.createCanvas(false)
        c:setParent(Scene.hud)
        c.scaleZ = Channel.constant(0)
        c.layer = "UI"
        c.sort = Channel.constant(0)

        local bg = Scene.createSprite("taiko/background.jpg", "default", "notes", xy(0.5, 0.5))
        bg:setParent(c)
        bg.layer = "UI"
        bg.sort = Channel.constant(1)

        local scroller = Scene.createSprite("taiko/scroller.png", "default", "overlay", xy(0.5, 0.5))
        scroller:setParent(c)
        scroller.layer = "UI"
        scroller.sort = Channel.constant(2)

        local judge = Scene.createSprite("taiko/judgement_center.png", "default", "overlay", xy(0.5, 0.5))
        judge:setParent(Scene.worldCanvas)
        judge.colorA = Channel.constant(0)
        judge.layer = "UI"
        judge.sort = Channel.constant(10)

        local note = Scene.createSprite("taiko/note_don_big.png", "default", "overlay", xy(0.5, 0.5))
        note:setParent(judge)
        note.translationX = Channel.constant(0)
        note.translationY = Channel.constant(0)
        note.colorA = Channel.constant(255)
        note.layer = "UI"
        note.sort = Channel.constant(1000)

        local track_spr = Scene.createSprite("TrackPentiment.png", "default", "background", xy(0.5, 0))
        track_spr:setParent(Scene.worldCanvas)
        track_spr.layer = "Track"
        track_spr.sort = Channel.constant(0)

        local div = Scene.divideLine12:copy()
        div:setParent(track_spr)
        div.translationX = Channel.constant(5.1)
        div.translationY = Channel.constant(0)
        div.translationZ = Channel.constant(0.01)
        div.scaleX = Channel.constant(1)
        div.scaleY = Channel.constant(12.43724)
        div.layer = "Track"
        div.sort = Channel.constant(0)

        local crit = Scene.criticalLine1:copy()
        crit:setParent(track_spr)
        crit.translationX = Channel.constant(0)
        crit.translationY = Channel.constant(0.88275)
        crit.translationZ = Channel.constant(0)
        crit.scaleX = Channel.constant(1024)
        crit.scaleY = Channel.constant(-0.0625)
        crit.layer = "Track"
        crit.sort = Channel.constant(0)

        local tg0 = Scene.getNoteGroup(0)
        tg0.translationX = Channel.constant(1.75)
        tg0.colorA = Channel.constant(0)
        local tg_spr = Scene.createSprite("tg_marker.png", "default", "notes", xy(0.5, 0.5))
        tg_spr:setParent(tg0)
    )lua";
    auto compiled = ScenecontrolLuaCompiler::compile(lopts);
    ARK_CHECK(compiled.ok);
    ScGraph& g = compiled.graph;

    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    const auto& b = *bindings_ptr;

    auto ops_owned = std::make_unique<MockNodeOps>();
    MockNodeOps* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));
    P3TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 93;
    isolator.begin_gameplay_session("test_p3_c0pyf0x", &fake_scene);
    isolator.bind_result_run(&fake_scene, 930u, 93u, 2, 1u);

    MockNode* scene_n = ops->alloc_node("GameScene");
    MockNode* hud_n = ops->alloc_node("HUD");
    MockNode* divline_n = ops->alloc_node("divline12");
    divline_n->scale = {1.0f, 1.0f};
    MockNode* critline_n = ops->alloc_node("critline1");
    critline_n->scale = {1.0f, 1.0f};
    ops->add_child(scene_n, hud_n, 0);
    ops->add_child(scene_n, divline_n, 1);
    ops->add_child(scene_n, critline_n, 2);

    const ArkNodeHandle scene_h = bridge.wrap_borrowed_node(scene_n, &fake_scene);
    const ArkNodeHandle hud_h = bridge.wrap_borrowed_node(hud_n, &fake_scene);
    const ArkNodeHandle divline_h = bridge.wrap_borrowed_node(divline_n, &fake_scene);
    const ArkNodeHandle critline_h = bridge.wrap_borrowed_node(critline_n, &fake_scene);

    // Give specific textures realistic pixel dimensions for pivot-offset assertions.
    ops->on_set_sprite_texture = nullptr;
    struct alignas(16) P3CamBuf {
        std::array<uint8_t, 2048> bytes{};
        void* ptr() noexcept { return bytes.data(); }
        void init(const bindings::ResolvedBindings& rb) {
            bytes.fill(0);
            const bindings::CocosCameraView cv(ptr(), rb);
            cv.set_field_of_view(50.0f);
            cv.set_aspect_ratio(16.0f / 9.0f);
            cv.set_near_plane(10.0f);
            cv.set_far_plane(10000.0f);
            cv.set_position_3d_or_field(bindings::RawVec3{0.0f, 900.0f, 900.0f});
            cv.set_rotation_quat(bindings::RawQuat{0.0f, 0.0f, 0.0f, 1.0f});
        }
    } cam_buf;
    cam_buf.init(b);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.cocos_bridge = &bridge;
    GameplayVisualsService visuals(vcfg);
    visuals.set_bindings(bindings_ptr);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.ground_camera = cam_buf.ptr();
    mock.scene = &fake_scene;
    mock.run_id = 930u;
    visuals.set_mock_camera_binding_for_test(mock);
    visuals.set_mock_native_targets_for_test({
        {ARK_VISUAL_TARGET_SCENE, scene_h},
        {ARK_VISUAL_TARGET_SCREEN_CANVAS, scene_h},
        {ARK_VISUAL_TARGET_WORLD_CANVAS, scene_h},
        {ARK_VISUAL_TARGET_HUD, hud_h},
        {ARK_VISUAL_TARGET_DIVLINE_12, divline_h},
        {ARK_VISUAL_TARGET_CRITLINE_1, critline_h},
    });

    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
    P3UiApiHarness ui(&bridge);
    ui.table.raw_node_of = [](uint64_t h) -> void* {
        return P3UiApiHarness::s_bridge ? P3UiApiHarness::s_bridge->raw_node_of(h) : nullptr;
    };
    ui.table.inspect_node = [](void* raw, ArkUiNodeInfo* out) -> bool {
        if (!raw || !out) return false;
        const auto* mn = static_cast<const MockNode*>(raw);
        std::memset(out, 0, sizeof(*out));
        out->node_ptr = raw;
        if (mn->texture.find("judgement_center.png") != std::string::npos) {
            out->width = 160.0f;
            out->height = 160.0f;
        } else if (mn->texture.find("TrackPentiment.png") != std::string::npos) {
            out->width = 1024.0f;
            out->height = 256.0f;
        } else {
            out->width = mn->size.x;
            out->height = mn->size.y;
        }
        out->scale_x = mn->scale.x;
        out->scale_y = mn->scale.y;
        return true;
    };
    static MockNodeOps* s_ops = nullptr;
    s_ops = ops;
    ui.table.reparent_node = [](void* child, void* new_parent, int z) -> bool {
        if (!s_ops || !child || !new_parent) return false;
        auto* c = static_cast<MockNode*>(child);
        auto* p = static_cast<MockNode*>(new_parent);
        if (c->parent) {
            auto& ch = c->parent->children;
            ch.erase(std::remove(ch.begin(), ch.end(), c), ch.end());
        }
        c->parent = p;
        c->z_order = z;
        p->children.push_back(c);
        s_ops->parent_map[child] = new_parent;
        return true;
    };

    P3DummyModCtx dummy{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);
    ScLayerRuntime rt;
    rt.bind_host_apis(ctx, &visuals.api_table(), &post.api_table(), &ui.table);
    ARK_CHECK(rt.bind_graph(&g, ScViewportMetrics::make_16_by_9(1280.0f, 720.0f)));
    ARK_CHECK(rt.attach_to_scene());

    ScContext sc_ctx{};
    sc_ctx.timing = 0.0;
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(rt.update_frame(&g, true));

    auto inspect_by_type = [&](std::string_view needle) -> ScLayerRuntime::NodeInspection {
        for (size_t i = 0; i < rt.node_count(); ++i) {
            ScLayerRuntime::NodeInspection ni{};
            if (rt.inspect_node(i, ni) && g.node_type(ni.graph_node_id).find(needle) != std::string_view::npos) {
                return ni;
            }
        }
        return {};
    };
    auto raw_of = [&](uint64_t h) -> MockNode* {
        return static_cast<MockNode*>(bridge.raw_node_of(h));
    };

    const auto ni_canvas   = inspect_by_type("canvas.false");
    const auto ni_bg       = inspect_by_type("taiko/background.jpg");
    const auto ni_scroller = inspect_by_type("taiko/scroller.png");
    const auto ni_judge    = inspect_by_type("taiko/judgement_center.png");
    const auto ni_note     = inspect_by_type("taiko/note_don_big.png");
    const auto ni_track    = inspect_by_type("TrackPentiment.png");
    const auto ni_div      = inspect_by_type("$divline12");
    const auto ni_crit     = inspect_by_type("$critline1");
    const auto ni_tg_spr   = inspect_by_type("tg_marker.png");

    ARK_CHECK(ni_canvas.node_handle && ni_bg.node_handle && ni_scroller.node_handle);
    ARK_CHECK(ni_judge.node_handle && ni_note.node_handle && ni_track.node_handle);
    ARK_CHECK(ni_div.node_handle && ni_crit.node_handle && ni_tg_spr.node_handle);

    auto* canvas_raw   = raw_of(ni_canvas.node_handle);
    auto* bg_raw       = raw_of(ni_bg.node_handle);
    auto* scroller_raw = raw_of(ni_scroller.node_handle);
    auto* judge_raw    = raw_of(ni_judge.node_handle);
    auto* note_raw     = raw_of(ni_note.node_handle);
    auto* track_raw    = raw_of(ni_track.node_handle);
    auto* div_raw      = raw_of(ni_div.node_handle);
    auto* crit_raw     = raw_of(ni_crit.node_handle);

    // 1. Non-cascading SelfSprite (alpha=0 parent does NOT cascade to child!) vs cascading SelfCanvas
    ARK_CHECK(canvas_raw->cascade_opacity);
    ARK_CHECK(!judge_raw->cascade_opacity && !judge_raw->cascade_color);
    ARK_CHECK(judge_raw->opacity == 0u && note_raw->opacity == 255u);

    // 2. World child pivot offset (+80, +80 from 160x160 pivot=(0.5,0.5) parent)
    ARK_CHECK(near_f(note_raw->pos.x, 80.0f) && near_f(note_raw->pos.y, 80.0f));

    // 3. Sprite parented to tg.0 resolves to World space (camera_mask == 4)
    ARK_CHECK(ni_tg_spr.camera_mask == 4u);
    auto* group_node = raw_of(ni_tg_spr.node_handle)->parent;
    ARK_CHECK(group_node && near_f(group_node->pos.x, -175.0f) && group_node->opacity == 255u);

    // 4. Cloned $divline12 and $critline1 reparented under TrackPentiment.png with +512 pivot offset,
    //    rest-scale normalization, and strictly greater IEEE-754 global_z than TrackPentiment!
    ARK_CHECK(div_raw->parent == track_raw);
    ARK_CHECK(crit_raw->parent == track_raw);
    ARK_CHECK(near_f(div_raw->pos.x, 510.0f + 512.0f, 1e-1f) && near_f(div_raw->pos.y, 0.0f, 1e-1f));
    ARK_CHECK(near_f(crit_raw->pos.x, 512.0f, 1e-1f) && near_f(crit_raw->pos.y, 88.275f, 1e-1f));
    ARK_CHECK(near_f(crit_raw->scale.x, 1024.0f / 239.0f, 1e-2f));
    ARK_CHECK(near_f(crit_raw->scale.y, -0.0625f / 3.7f, 1e-3f));
    ARK_CHECK(ni_track.global_z < ni_div.global_z && ni_div.global_z < -1000010.0f);
    ARK_CHECK(ni_track.global_z < ni_crit.global_z && ni_crit.global_z < -1000010.0f);

    // 5. Unified 3D camera-plane sorting: canvas.false mounts on USER2 (4) with scale_z clamped to 1.0,
    //    and strict global_z order: TrackPentiment < $divline12 < -1000010 < bg < scroller < note!
    ARK_CHECK(canvas_raw->camera_mask == 4u && near_f(canvas_raw->scale_z, 1.0f));
    ARK_CHECK(bg_raw->camera_mask == 4u && scroller_raw->camera_mask == 4u && note_raw->camera_mask == 4u);
    ARK_CHECK(ni_div.global_z < -1000010.0f);
    ARK_CHECK(ni_bg.global_z > 25.0f);
    ARK_CHECK(ni_bg.global_z < ni_scroller.global_z);
    ARK_CHECK(ni_scroller.global_z < ni_note.global_z);

    // 6. Clean teardown leaves zero leaked managed handles!
    rt.teardown();
    ARK_CHECK(post.managed_handle_count() == 0u);
    s_ops = nullptr;
}

ARK_REGISTER_TEST(scenecontrol_p3, test_p3_c0pyf0x_non_cascade_pivot_reparented_clones_and_world_overlay_plane);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_track_pose_delta_and_clone_sort_ulp_order);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_faithful_arccreate_render_layer_and_sorting_layer_separation);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_canvas_separation_clone_anchor_track_skin_and_plain_label_z);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_delayed_target_track_uniforms_and_retry);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_track_resolves_road_sprite_without_mock_target_map);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_rect_transform_multi_resolution);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_rich_hud_widget_and_plain_restore);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_native_rich_text_runs);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_tmp_rich_text_parser_edge_cases);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_blend_modes_tiering_fbfetch_grabpass_and_degradation);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_native_targets_35_baseline_and_zero_residue_restore);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_graphics_post_and_visuals_offline_isolation_gates);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_layer_tree_set_parent_cycle_uv_and_120hz_zero_alloc_steady_frame);
ARK_REGISTER_TEST(scenecontrol_p3, test_p3_fix14_layout_invalidation_and_text_wrap_dirty);

} // namespace ark::tests
