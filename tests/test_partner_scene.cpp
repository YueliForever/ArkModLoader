#include "support/test_assert.hpp"
#include "../extensions/partners/partner_interaction.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace ark::tests {
namespace {
using namespace ark_partners_ext;

struct Visual {
    ArkUiNodeInfo info{};
    std::vector<uint64_t> children;
    ArkUiDesignRect zone{};
    bool attached = false;
    uint64_t handle() { return reinterpret_cast<uint64_t>(this); }
    static Visual& node(uint64_t h) { return *reinterpret_cast<Visual*>(h); }
    void init_sprite(float x) {
        std::memcpy(info.rtti_class, "Sprite", 7);
        info.local_z = 2147483647;
        info.width = 640;
        info.height = 960;
        info.x = x;
        info.y = 120;
        info.scale_x = info.scale_y = 0.5f;
    }
};

void test_partner_scene_recreation_and_repeated_calibration() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_partner_studio_scene_recreation";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    PartnerStore store;
    StoredPartnerRecord rec;
    ARK_CHECK(store.open(tmp));
    ARK_CHECK(store.create_from_json(R"({"id":"test.scene","name":"Scene"})", rec));
    ARK_CHECK(store.set_selected_partner(rec.id));
    ArkUiTreeAPI ui{};
    ui.struct_size = sizeof(ui);
    ui.is_handle_valid = [](uint64_t h) { return h != 0; };
    ui.raw_node_of = [](uint64_t h) { return reinterpret_cast<void*>(h); };
    ui.inspect_node = [](void* p, ArkUiNodeInfo* out) {
        *out = static_cast<Visual*>(p)->info;
        return true;
    };
    ui.get_handle_children = [](uint64_t h, uint64_t* out, size_t cap) {
        const auto& children = Visual::node(h).children;
        if (out) std::copy_n(children.begin(), std::min(cap, children.size()), out);
        return children.size();
    };
    ui.set_handle_position = [](uint64_t h, float x, float y) {
        auto& info = Visual::node(h).info;
        info.x = x;
        info.y = y;
        return true;
    };
    ui.set_handle_scale = [](uint64_t h, float x, float y) {
        auto& info = Visual::node(h).info;
        info.scale_x = x;
        info.scale_y = y;
        return true;
    };
    ui.set_handle_rotation = [](uint64_t h, float r) { Visual::node(h).info.rotation = r; return true; };
    ui.create_touch_region = [](const char*, uint64_t h, const ArkUiDesignRect* r, ArkUiButtonClickFn, void*) {
        Visual::node(h).attached = true;
        Visual::node(h).zone = *r;
        return h;
    };
    ui.remove_handle_node = [](uint64_t h) { Visual::node(h).attached = false; return true; };

    PartnerInteractionEngine engine;
    engine.bind(nullptr, &ui, nullptr, &store, {});
    Visual root, parent, sprite, dialog;
    sprite.init_sprite(400);
    root.children = {parent.handle()};
    parent.children = {sprite.handle()};
    engine.on_scene_enter("MainMenuScene", root.handle(), rec.id);
    ARK_CHECK(sprite.attached && std::abs(sprite.zone.cy - 0.51f) < 1e-5f);
    ARK_CHECK(engine.begin_drag_calibration(rec.id, "main_menu") && !sprite.attached);
    ARK_CHECK(engine.preview_transform(rec.id, "MainMenuScene", {32, -15, 1.5f, 12}));
    ARK_CHECK(sprite.info.x == 432 && sprite.info.y == 105 && sprite.info.scale_x == 0.75f);
    ARK_CHECK(engine.end_drag_calibration(true));
    engine.on_scene_enter("MainMenuScene", root.handle(), rec.id);
    ARK_CHECK(sprite.attached && sprite.info.x == 432 && sprite.info.rotation == 12);
    engine.on_scene_enter("PartnerSelectDialog", dialog.handle(), rec.id);
    ARK_CHECK(!sprite.attached);
    engine.on_scene_exit("PartnerSelectDialog", dialog.handle());
    ARK_CHECK(sprite.attached && sprite.info.x == 432);

    // The old scene exits after the new scene's init. Its handles are still valid.
    Visual next_root, next_parent, next_sprite, replacement;
    next_root.children = {next_parent.handle()};
    engine.on_scene_enter("MainMenuScene", next_root.handle(), rec.id);
    engine.on_scene_exit("MainMenuScene", root.handle());
    next_sprite.init_sprite(510);
    next_parent.children = {next_sprite.handle()};
    engine.refresh_scene_if_needed(1);
    ARK_CHECK(!sprite.attached && next_sprite.attached && next_sprite.info.x == 542);
    next_sprite.init_sprite(510);
    engine.refresh_scene_if_needed(1);
    ARK_CHECK(next_sprite.info.x == 542);
    replacement.init_sprite(615);
    next_parent.children = {replacement.handle()};
    engine.refresh_scene_if_needed(1);
    ARK_CHECK(!next_sprite.attached && replacement.attached && replacement.info.x == 647);
    ARK_CHECK(engine.begin_drag_calibration(rec.id, "main_menu"));
    ARK_CHECK(engine.preview_transform(rec.id, "main_menu", {13, 0, 1, 0}));
    ARK_CHECK(replacement.info.x == 628 && next_sprite.info.x == 542);
    engine.on_scene_enter("PartnerSelectDialog", dialog.handle(), rec.id);
    engine.on_scene_exit("PartnerSelectDialog", dialog.handle());
    ARK_CHECK(engine.is_drag_calibrating() && replacement.info.x == 628);
    ARK_CHECK(engine.end_drag_calibration(true));
    ARK_CHECK(store.get_transform(rec.id, "MainMenuScene").offset_x == 13);
    ARK_CHECK(engine.begin_drag_calibration(rec.id, "main_menu"));
    ARK_CHECK(engine.preview_transform(rec.id, "result", {44, 0, 1, 0}));
    ARK_CHECK(replacement.info.x == 628);
    ARK_CHECK(engine.end_drag_calibration(false));

    // Regression (LIVE-BUG-3): calibrating "default" on a live scene that already has a
    // per-scene override ("main_menu") must NOT snap back to the stale override on commit.
    ARK_CHECK(engine.begin_drag_calibration(rec.id, "default"));
    ARK_CHECK(engine.preview_transform(rec.id, "default", {-80, 24, 1.8f, 0}));
    ARK_CHECK(std::abs(replacement.info.x - 535.0f) < 1e-3f && std::abs(replacement.info.scale_x - 0.9f) < 1e-3f);
    ARK_CHECK(engine.end_drag_calibration(true));
    ARK_CHECK(std::abs(replacement.info.x - 535.0f) < 1e-3f && std::abs(replacement.info.scale_x - 0.9f) < 1e-3f);
    ARK_CHECK(std::abs(store.get_transform(rec.id, "MainMenuScene").offset_x - (-80.0f)) < 1e-3f);
    ARK_CHECK(std::abs(store.get_transform(rec.id, "default").scale - 1.8f) < 1e-3f);

    engine.on_scene_exit("MainMenuScene", next_root.handle());
    ARK_CHECK(!replacement.attached);
    engine.unbind();
    store.close();
    fs::remove_all(tmp, ec);
}

void test_partner_main_menu_greeting_waits_for_transition_end() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_partner_greeting_timing";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    PartnerStore store;
    StoredPartnerRecord rec;
    ARK_CHECK(store.open(tmp));
    ARK_CHECK(store.create_from_json(R"({
        "id": "test.greet",
        "name": "Greet",
        "dynamic_art": { "interaction": { "voice_enabled": true } }
    })", rec));
    const auto wav = tmp / "greet.wav";
    {
        std::ofstream f(wav, std::ios::binary);
        f << "RIFF\x24\x00\x00\x00WAVEfmt ";
    }
    std::string rel;
    ARK_CHECK(store.set_asset_file(rec.id, "voice:greeting", wav, rel));
    ARK_CHECK(store.set_selected_partner(rec.id));

    static int voice_plays = 0;
    voice_plays = 0;
    ArkRuntimeServicesAPI svcs{};
    svcs.struct_size = sizeof(svcs);
    svcs.audio_play_sfx_file = [](const char*, bool, float) -> bool {
        ++voice_plays;
        return true;
    };

    ArkUiTreeAPI ui{};
    ui.struct_size = sizeof(ui);
    ui.is_handle_valid = [](uint64_t h) { return h != 0; };
    ui.raw_node_of = [](uint64_t h) { return reinterpret_cast<void*>(h); };
    ui.inspect_node = [](void* p, ArkUiNodeInfo* out) {
        *out = static_cast<Visual*>(p)->info;
        return true;
    };
    ui.get_handle_children = [](uint64_t h, uint64_t* out, size_t cap) {
        const auto& children = Visual::node(h).children;
        if (out) std::copy_n(children.begin(), std::min(cap, children.size()), out);
        return children.size();
    };
    ui.create_touch_region = [](const char*, uint64_t h, const ArkUiDesignRect*, ArkUiButtonClickFn, void*) {
        return h;
    };
    ui.remove_handle_node = [](uint64_t) { return true; };

    PartnerInteractionEngine engine;
    engine.bind(nullptr, &ui, &svcs, &store, {});

    Visual root1, parent1, sp1;
    sp1.init_sprite(400);
    root1.children = {parent1.handle()};
    parent1.children = {sp1.handle()};

    // 1. MainMenuScene::init (mid-transition while curtain/shutter covers screen) MUST NOT play greeting.
    engine.on_scene_enter("MainMenuScene", root1.handle(), rec.id, /*is_init=*/true);
    engine.refresh_scene_if_needed(0.10f);
    engine.refresh_scene_if_needed(0.10f);
    engine.refresh_scene_if_needed(0.10f);
    engine.refresh_scene_if_needed(0.10f);
    engine.refresh_scene_if_needed(0.10f);
    engine.refresh_scene_if_needed(0.10f);
    ARK_CHECK(voice_plays == 0);

    // 2. MainMenuScene::onEnter arms deferred greeting; must NOT play immediately or mid-open.
    engine.on_scene_enter("MainMenuScene", root1.handle(), rec.id, /*is_init=*/false);
    ARK_CHECK(voice_plays == 0);
    engine.refresh_scene_if_needed(0.10f);
    engine.refresh_scene_if_needed(0.10f);
    ARK_CHECK(voice_plays == 0);

    // 3. Once post-transition delay (~0.55s) finishes, greeting plays exactly once!
    for (int i = 0; i < 6; ++i) engine.refresh_scene_if_needed(0.10f);
    ARK_CHECK(voice_plays == 1);
    for (int i = 0; i < 6; ++i) engine.refresh_scene_if_needed(0.10f);
    ARK_CHECK(voice_plays == 1);

    // 4. Leaving MainMenuScene before transition completes cancels pending greeting cleanly.
    Visual root2, parent2, sp2;
    sp2.init_sprite(400);
    root2.children = {parent2.handle()};
    parent2.children = {sp2.handle()};
    engine.on_scene_exit("MainMenuScene", root1.handle());
    engine.on_scene_enter("MainMenuScene", root2.handle(), rec.id, /*is_init=*/false);
    engine.refresh_scene_if_needed(0.10f);
    engine.on_scene_exit("MainMenuScene", root2.handle());
    for (int i = 0; i < 10; ++i) engine.refresh_scene_if_needed(0.10f);
    ARK_CHECK(voice_plays == 1);

    engine.unbind();
    store.close();
    fs::remove_all(tmp, ec);
}

void test_partner_result_scene_early_transform_and_topbar_icon_reload() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_partner_result_early_tf";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    PartnerStore store;
    StoredPartnerRecord rec;
    ARK_CHECK(store.open(tmp));
    ARK_CHECK(store.create_from_json(R"({"id":"test.res","name":"ResultPartner"})", rec));
    ARK_CHECK(store.set_selected_partner(rec.id));
    // Calibrate global default transform on MainMenu (scale=2.0, offset=(-483, 1203), rot=6.0)
    ARK_CHECK(store.set_transform(rec.id, "default", PartnerTransform{-483.0f, 1203.0f, 2.0f, 6.0f}));
    const auto saved_rec = store.get(rec.id);
    ARK_CHECK(saved_rec.has_value());

    struct NamedVisual : Visual {
        std::string node_name;
        std::string last_tex;
        int set_pos_calls = 0;
        int set_tex_calls = 0;
    };

    static NamedVisual* g_char_sp = nullptr;
    static NamedVisual* g_icon_container = nullptr;
    static NamedVisual* g_icon_sp = nullptr;
    NamedVisual result_root, result_char, top_icon_container, top_icon_sp;
    result_char.node_name = "character";
    std::memcpy(result_char.info.rtti_class, "N7cocos2d6SpriteE", 18);
    result_char.info.x = 750.0f;
    result_char.info.y = 670.0f;
    result_char.info.scale_x = result_char.info.scale_y = 1.0f;
    result_char.info.anchor_x = 0.0f;
    result_char.info.anchor_y = 1.0f;
    result_char.info.width = 900.0f;
    result_char.info.height = 1200.0f;

    top_icon_container.node_name = "character_icon_container";
    top_icon_sp.node_name = "";
    std::memcpy(top_icon_sp.info.rtti_class, "N7cocos2d6SpriteE", 18);
    top_icon_sp.info.width = 256.0f;
    top_icon_sp.info.height = 256.0f;
    top_icon_sp.info.scale_x = top_icon_sp.info.scale_y = 0.5f;
    top_icon_container.children = {top_icon_sp.handle()};
    result_root.children = {result_char.handle(), top_icon_container.handle()};

    g_char_sp = &result_char;
    g_icon_container = &top_icon_container;
    g_icon_sp = &top_icon_sp;

    ArkUiTreeAPI ui{};
    ui.struct_size = sizeof(ui);
    ui.is_handle_valid = [](uint64_t h) { return h != 0; };
    ui.raw_node_of = [](uint64_t h) { return reinterpret_cast<void*>(h); };
    ui.inspect_node = [](void* p, ArkUiNodeInfo* out) {
        *out = static_cast<Visual*>(p)->info;
        return true;
    };
    ui.get_handle_children = [](uint64_t h, uint64_t* out, size_t cap) {
        const auto& children = Visual::node(h).children;
        if (out) std::copy_n(children.begin(), std::min(cap, children.size()), out);
        return children.size();
    };
    ui.find_child_recursive_handle = [](uint64_t, const char* name, int32_t) -> uint64_t {
        if (!name) return 0;
        if (std::strcmp(name, "character") == 0 && g_char_sp) return g_char_sp->handle();
        if (std::strcmp(name, "character_icon_container") == 0 && g_icon_container) return g_icon_container->handle();
        return 0;
    };
    ui.set_handle_position = [](uint64_t h, float x, float y) {
        auto* nv = reinterpret_cast<NamedVisual*>(h);
        nv->info.x = x;
        nv->info.y = y;
        ++nv->set_pos_calls;
        return true;
    };
    ui.set_handle_scale = [](uint64_t h, float sx, float sy) {
        auto& n = Visual::node(h).info;
        n.scale_x = sx;
        n.scale_y = sy;
        return true;
    };
    ui.set_handle_rotation = [](uint64_t h, float r) {
        Visual::node(h).info.rotation = r;
        return true;
    };
    ui.set_handle_sprite_texture = [](uint64_t h, const char* path) {
        auto* nv = reinterpret_cast<NamedVisual*>(h);
        nv->last_tex = path ? path : "";
        ++nv->set_tex_calls;
        return true;
    };
    ui.create_touch_region = [](const char*, uint64_t h, const ArkUiDesignRect*, ArkUiButtonClickFn, void*) {
        return h;
    };
    ui.remove_handle_node = [](uint64_t) { return true; };

    PartnerInteractionEngine engine;
    engine.bind(nullptr, &ui, nullptr, &store, {});

    // 1. Transform applies IMMEDIATELY during NormalGameResultScene::init (is_init=true) before frame 0!
    engine.on_scene_enter("NormalGameResultScene", result_root.handle(), rec.id, /*is_init=*/true);
    ARK_CHECK(std::fabs(result_char.info.x - (750.0f - 483.0f)) < 1e-2f);
    ARK_CHECK(std::fabs(result_char.info.y - (670.0f + 1203.0f)) < 1e-2f);
    ARK_CHECK(std::fabs(result_char.info.scale_x - 2.0f) < 1e-3f);
    ARK_CHECK(std::fabs(result_char.info.scale_y - 2.0f) < 1e-3f);
    ARK_CHECK(std::fabs(result_char.info.rotation - 6.0f) < 1e-3f);
    ARK_CHECK(result_char.set_pos_calls == 1);

    // 2. Subsequent NormalGameResultScene::onEnter MUST NOT re-apply/clobber MoveBy(-200, 0) slide-in!
    result_char.info.x -= 40.0f; // simulated MoveBy progress
    engine.on_scene_enter("NormalGameResultScene", result_root.handle(), rec.id, /*is_init=*/false);
    ARK_CHECK(result_char.set_pos_calls == 1);
    ARK_CHECK(std::fabs(result_char.info.x - (750.0f - 483.0f - 40.0f)) < 1e-2f);

    // 3. Hot-reloading icon asset refreshes TopBar's sprite inside character_icon_container immediately!
    engine.refresh_live_partner_visuals(*saved_rec, /*reload_textures=*/true);
    ARK_CHECK(top_icon_sp.set_tex_calls >= 1);
    ARK_CHECK(top_icon_sp.last_tex == "char/" + std::to_string(saved_rec->native_id) + "_icon.png");
    ARK_CHECK(std::fabs(top_icon_sp.info.scale_x - 0.5f) < 1e-3f);

    g_char_sp = nullptr;
    g_icon_container = nullptr;
    g_icon_sp = nullptr;
    engine.unbind();
    store.close();
    fs::remove_all(tmp, ec);
}
} // namespace

ARK_REGISTER_TEST(partners_v2, test_partner_scene_recreation_and_repeated_calibration);
ARK_REGISTER_TEST(partners_v2, test_partner_main_menu_greeting_waits_for_transition_end);
ARK_REGISTER_TEST(partners_v2, test_partner_result_scene_early_transform_and_topbar_icon_reload);
} // namespace ark::tests
