#include "support/test_assert.hpp"
#include "../extensions/partners/live_partner_catalog.hpp"
#include "../extensions/partners/partner_interaction.hpp"

#include <algorithm>
#include <array>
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

void test_p0_a1_live_partner_catalog_no_deadlock_with_set_owned_hook() {
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / "ark_p0_a1_catalog_deadlock";
    std::error_code ec;
    fs::remove_all(tmp, ec);

    PartnerStore store;
    StoredPartnerRecord rec;
    ARK_CHECK(store.open(tmp));
    ARK_CHECK(store.create_from_json(R"({"id":"test.deadlock","name":"NoDeadlock"})", rec));
    ARK_CHECK(rec.native_id >= kPartnerNativeIdMin && rec.native_id <= kPartnerNativeIdMax);

    // Synthetic Character & CharacterManager matching Android/iOS libc++ 3-pointer vector layout.
    struct FakeChar {
        uint8_t pad0[12]{};
        int32_t character_id = 0;
        uint8_t pad1[0x100]{};
    };
    struct FakeVecPtrs {
        void* begin = nullptr;
        void* end = nullptr;
        void* cap = nullptr;
    };
    struct FakeCharMgr {
        FakeVecPtrs owned_ids{};      // offset 0x00
        FakeVecPtrs all_characters{}; // offset 0x18
        uint8_t pad_mid[0x28]{};      // offset 0x30..0x57
        void* selected_char = nullptr;// offset 0x58 (default CharacterManagerSelectedCharOffset)
    };
    static_assert(offsetof(FakeCharMgr, selected_char) == 0x58);

    static FakeChar s_official_ch{};
    static FakeChar s_custom_ch{};
    s_official_ch.character_id = 0;
    s_custom_ch.character_id = rec.native_id;
    static std::array<void*, 2> s_all_ptrs{&s_official_ch, &s_custom_ch};
    static std::vector<int32_t> s_owned_storage{0};
    static FakeCharMgr s_mgr{};
    s_mgr.all_characters = {s_all_ptrs.data(), s_all_ptrs.data() + s_all_ptrs.size(),
                            s_all_ptrs.data() + s_all_ptrs.size()};
    s_mgr.owned_ids = {s_owned_storage.data(), s_owned_storage.data() + s_owned_storage.size(),
                       s_owned_storage.data() + s_owned_storage.size()};
    s_mgr.selected_char = &s_official_ch;

    static void* s_installed_detour = nullptr;
    static std::atomic<void*> s_next_slot{nullptr};
    static int s_orig_set_owned_calls = 0;
    static int s_hooked_entry_reentries = 0;
    static std::vector<int32_t> s_last_synced_ids;
    s_installed_detour = nullptr;
    s_next_slot.store(nullptr, std::memory_order_relaxed);
    s_orig_set_owned_calls = 0;
    s_hooked_entry_reentries = 0;
    s_last_synced_ids.clear();

    // The real target function that reads the 3-pointer GameInt32VectorView!
    static auto real_set_owned = +[](void* mgr, const void* vec_view) {
        ++s_orig_set_owned_calls;
        ARK_CHECK(mgr == &s_mgr && vec_view != nullptr);
        const int32_t* beg = nullptr;
        const int32_t* end = nullptr;
        std::memcpy(&beg, static_cast<const uint8_t*>(vec_view) + 0, sizeof(beg));
        std::memcpy(&end, static_cast<const uint8_t*>(vec_view) + sizeof(void*), sizeof(end));
        ARK_CHECK(beg != nullptr && end != nullptr && end >= beg);
        s_last_synced_ids.assign(beg, end);
        s_owned_storage = s_last_synced_ids;
        s_mgr.owned_ids = {s_owned_storage.data(), s_owned_storage.data() + s_owned_storage.size(),
                           s_owned_storage.data() + s_owned_storage.size()};
    };
    // Simulates calling the hooked entry point `fn_set_owned_chars_` directly — jumps to the detour!
    static auto hooked_set_owned_entry = +[](void* mgr, const void* vec_view) {
        ++s_hooked_entry_reentries;
        if (s_installed_detour) {
            reinterpret_cast<void (*)(void*, const void*)>(s_installed_detour)(mgr, vec_view);
        } else {
            real_set_owned(mgr, vec_view);
        }
    };
    static auto get_char_mgr = +[]() -> void* { return &s_mgr; };

    static ArkHostBindingAPI s_binding{};
    s_binding.api_version = ARK_HOST_BINDING_API_VERSION;
    s_binding.struct_size = sizeof(s_binding);
    s_binding.query_symbol = [](const ArkModContext*, const char* name, ArkVerifiedSymbolInfo* out) -> bool {
        if (!name || !out) return false;
        std::memset(out, 0, sizeof(*out));
        if (std::strcmp(name, "CommunityMode::getCharacterManager") == 0) {
            out->verified = true;
            out->resolved_addr = reinterpret_cast<uintptr_t>(get_char_mgr);
            return true;
        }
        if (std::strcmp(name, "CommunityMode::setOwnedCharacters") == 0) {
            out->verified = true;
            out->has_prologue = true;
            out->rva = 0x1234;
            out->resolved_addr = reinterpret_cast<uintptr_t>(hooked_set_owned_entry);
            return true;
        }
        return false;
    };
    s_binding.query_struct_offset = [](const ArkModContext*, const char* key, size_t* out) -> bool {
        if (!key || !out) return false;
        if (std::strstr(key, "OwnedIdsOffset")) { *out = offsetof(FakeCharMgr, owned_ids); return true; }
        if (std::strstr(key, "AllCharsOffset")) { *out = offsetof(FakeCharMgr, all_characters); return true; }
        if (std::strstr(key, "SelectedCharOffset")) { *out = offsetof(FakeCharMgr, selected_char); return true; }
        if (std::strcmp(key, "CharacterIdOffset") == 0) { *out = offsetof(FakeChar, character_id); return true; }
        return false;
    };

    static ArkHostHookAPI s_hook{};
    s_hook.api_version = ARK_HOST_HOOK_API_VERSION;
    s_hook.struct_size = sizeof(s_hook);
    s_hook.hook_inline_verified = [](const ArkModContext*, uintptr_t, bool, const uint8_t*,
                                     void* detour_fn, int32_t, ArkHookResult* out) -> bool {
        s_installed_detour = detour_fn;
        s_next_slot.store(reinterpret_cast<void*>(real_set_owned), std::memory_order_release);
        if (out) {
            out->handle = 42;
            out->original_fn = reinterpret_cast<void*>(real_set_owned);
            out->next_fn_slot = reinterpret_cast<void* const*>(&s_next_slot);
        }
        return true;
    };
    s_hook.unhook_native = [](const ArkModContext*, uint64_t h) -> bool {
        if (h == 42) s_installed_detour = nullptr;
        return true;
    };

    static ArkHostVfsAPI s_vfs{};
    s_vfs.api_version = ARK_HOST_VFS_API_VERSION;
    s_vfs.struct_size = sizeof(s_vfs);
    s_vfs.mount_file_scoped = [](const ArkModContext*, const char*, int32_t, const char*, const char*) { return true; };
    s_vfs.unmount_scoped = [](const ArkModContext*, const char*) {};

    static ArkHostAPI s_host{};
    s_host.api_version = ARK_API_MAKE_VERSION(2u, 2u);
    s_host.struct_size = sizeof(s_host);
    s_host.get_sandbox_mode = []() { return ARK_SANDBOX_OFFLINE; };
    s_host.import_mod_api = [](const char*, const char* api_name, uint32_t, ArkModApiExport* out) -> bool {
        if (!api_name || !out) return false;
        std::memset(out, 0, sizeof(*out));
        if (std::strcmp(api_name, ARK_HOST_BINDING_API_NAME) == 0) {
            out->api_table = &s_binding; out->struct_size = sizeof(s_binding); out->api_version = s_binding.api_version; return true;
        }
        if (std::strcmp(api_name, ARK_HOST_HOOK_API_NAME) == 0) {
            out->api_table = &s_hook; out->struct_size = sizeof(s_hook); out->api_version = s_hook.api_version; return true;
        }
        if (std::strcmp(api_name, ARK_HOST_VFS_API_NAME) == 0) {
            out->api_table = &s_vfs; out->struct_size = sizeof(s_vfs); out->api_version = s_vfs.api_version; return true;
        }
        return false;
    };

    static ArkRuntimeServicesAPI s_services{};
    s_services.struct_size = sizeof(s_services);
    s_services.isolation_set_partner_catalog_active = [](bool) { return true; };
    s_services.vfs_read_original_string = [](const char*, char* buf, size_t cap, size_t* out_len) -> bool {
        static constexpr std::string_view kOrig = R"([{"character_id":0,"name":"Hikari"}])";
        if (out_len) *out_len = kOrig.size();
        if (buf && cap > kOrig.size()) {
            std::memcpy(buf, kOrig.data(), kOrig.size());
            buf[kOrig.size()] = '\0';
        }
        return true;
    };

    const auto* fake_ctx = reinterpret_cast<const ArkModContext*>(uintptr_t{0x1000});
    ark::sdk::HostClient client;
    ARK_CHECK(client.bind(fake_ctx, &s_host));

    LivePartnerCatalog catalog;
    catalog.bind(&client, &s_services, nullptr, &store);
    ARK_CHECK(s_installed_detour != nullptr);

    // Must NOT deadlock when setOwnedCharacters hook is installed during rebuild_and_mount / on_gl_scene_ready!
    ARK_CHECK(catalog.rebuild_and_mount(ARK_SANDBOX_OFFLINE, ARK_NET_MODE_OFFLINE));
    catalog.on_gl_scene_ready("MainMenuScene", /*user_data_ready=*/true,
                              ARK_SANDBOX_OFFLINE, ARK_NET_MODE_OFFLINE);
    ARK_CHECK(s_orig_set_owned_calls == 1);
    ARK_CHECK(s_hooked_entry_reentries == 0);
    ARK_CHECK(std::find(s_last_synced_ids.begin(), s_last_synced_ids.end(), rec.native_id) != s_last_synced_ids.end());

    // Calling the hooked entry directly (simulating game calling setOwnedCharacters) must also append custom ID cleanly!
    const std::array<int32_t, 1> game_only{0};
    struct { const int32_t* b; const int32_t* e; const int32_t* c; } view{
        game_only.data(), game_only.data() + 1, game_only.data() + 1};
    hooked_set_owned_entry(&s_mgr, &view);
    ARK_CHECK(s_orig_set_owned_calls == 2);
    ARK_CHECK(std::find(s_last_synced_ids.begin(), s_last_synced_ids.end(), rec.native_id) != s_last_synced_ids.end());

    // Unbinding must cleanly remove the custom ID without deadlocking, and unhook before draining!
    catalog.unbind();
    ARK_CHECK(s_installed_detour == nullptr);
    ARK_CHECK(std::find(s_last_synced_ids.begin(), s_last_synced_ids.end(), rec.native_id) == s_last_synced_ids.end());
    store.close();
    fs::remove_all(tmp, ec);
}
} // namespace

ARK_REGISTER_TEST(partners_v2, test_partner_scene_recreation_and_repeated_calibration);
ARK_REGISTER_TEST(partners_v2, test_partner_main_menu_greeting_waits_for_transition_end);
ARK_REGISTER_TEST(partners_v2, test_partner_result_scene_early_transform_and_topbar_icon_reload);
ARK_REGISTER_TEST(partners_v2, test_p0_a1_live_partner_catalog_no_deadlock_with_set_owned_hook);
} // namespace ark::tests
