#include "support/test_assert.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_audio_fixtures.hpp"
#include "support/test_nodes.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "audio_service/fmod_audio_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "ui_service/cocos_bridge.hpp"

namespace ark::tests {

// -----------------------------------------------------------------------------
// Test 13: FmodAudioService C API + ChannelGroup unwrap & rate/seek sync
// -----------------------------------------------------------------------------

void test_fmod_audio_service_channelgroup_unwrap() {
    MockFmodChannel ch{};
    MockFmodGroup grp{&ch};
    ark::runtime::FmodAudioService audio;
    audio.bind_api_table(make_mock_fmod_api());
    ARK_CHECK(audio.ready());
    ARK_CHECK(audio.resolve_channel(&grp) == &ch);
    ARK_CHECK(audio.song_length_ms(&grp) == 142845);

    ARK_CHECK(audio.set_rate(&grp, 0.75f));
    ARK_CHECK(ch.freq > 35999.0f && ch.freq < 36001.0f); // 48000 * 0.75

    // Repeated forget_song() + set_rate() MUST NOT compound frequency (uses FMOD_Sound_GetDefaults)!
    audio.forget_song();
    ARK_CHECK(audio.set_rate(&grp, 1.3f));
    ARK_CHECK(ch.freq > 62399.0f && ch.freq < 62401.0f); // 48000 * 1.3
    audio.forget_song();
    ARK_CHECK(audio.set_rate(&grp, 1.3f));
    ARK_CHECK(ch.freq > 62399.0f && ch.freq < 62401.0f); // Still 62400, NEVER 81120!

    // Empty ChannelGroup (count == 0) must return nullptr instead of raw ChannelGroup* (prevents rc=30 spam).
    MockFmodGroup empty_grp{nullptr};
    ARK_CHECK(audio.resolve_channel(&empty_grp) == nullptr);
    ARK_CHECK(!audio.set_rate(&empty_grp, 1.2f));

    // Channel handle swap (e.g. FMOD song relaunch allocating a new Channel*) must
    // reset cached base_frequency_ / applied_rate_ and re-apply rate on the new handle.
    MockFmodChannel ch2{};
    ch2.default_freq = 44100.0f;
    ch2.freq = 44100.0f;
    grp.child = &ch2;
    ARK_CHECK(audio.resolve_channel(&grp) == &ch2);
    ARK_CHECK(audio.set_rate(&grp, 0.75f));
    ARK_CHECK(ch2.freq > 33074.0f && ch2.freq < 33076.0f); // 44100 * 0.75

    // Composable SFX path resolver pipeline (used for special ArcTap SFX redirection).
    const uint64_t r1 = audio.add_sfx_path_resolver("mod.sfx", [](std::string_view p) -> std::optional<std::string> {
        if (p == "file:///android_asset/songs/demo/glass.ogg") {
            return "/data/user/0/moe.zkd.arc/files/cb/active/songs/demo/glass.ogg";
        }
        return std::nullopt;
    });
    ARK_CHECK(r1 != 0);
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/songs/demo/glass.ogg") ==
              "/data/user/0/moe.zkd.arc/files/cb/active/songs/demo/glass.ogg");
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/songs/demo/missing.ogg") ==
              "file:///android_asset/songs/demo/missing.ogg");
    ARK_CHECK(audio.unregister_mod("mod.sfx") == 1);
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/songs/demo/glass.ogg") ==
              "file:///android_asset/songs/demo/glass.ogg");

    // Song-audio path classifier must never speed-mod menu/title BGM
    ARK_CHECK(ark::runtime::FmodAudioService::is_song_audio_path("songs/cryogenic/base.ogg"));
    ARK_CHECK(ark::runtime::FmodAudioService::is_song_audio_path("/data/user/0/moe.zkd.arc/files/songs/mulimuli/base.ogg"));
    ARK_CHECK(!ark::runtime::FmodAudioService::is_song_audio_path("audio/bgm_menu.ogg"));
    ARK_CHECK(!ark::runtime::FmodAudioService::is_song_audio_path("songs/cryogenic/preview.ogg"));
    ARK_CHECK(!ark::runtime::FmodAudioService::is_song_audio_path(""));

    ARK_CHECK(audio.seek_ms(&grp, 24500));
    ARK_CHECK(audio.position_ms(&grp) == 24500);
    ARK_CHECK(audio.set_paused(&grp, true));
    ARK_CHECK(ch2.paused == 1);
    ARK_CHECK(audio.is_playing(&grp));
}

// -----------------------------------------------------------------------------
// Test 35 (M1.2): AudioProviderFMODAndroid bindings & Lua ark.audio.* SDK
// -----------------------------------------------------------------------------
struct MockAudioProviderState {
    std::string last_bgm;
    int last_channel = -1;
    bool bgm_playing = false;
    bool bgm_paused = false;
    float bgm_vol = 1.0f;
    int bgm_pos_ms = 0;
    std::string last_sfx;
    float last_sfx_vol = 0.0f;
    int stop_sfx_calls = 0;
    int preload_sfx_calls = 0;
};
static MockAudioProviderState g_mock_ap{};

static void mock_ap_load_bgm(void*, const char* p, int ch) { g_mock_ap.last_bgm = p ? p : ""; g_mock_ap.last_channel = ch; }
static void mock_ap_play_bgm(void*, bool, int start_ms, int ch) { g_mock_ap.bgm_playing = true; g_mock_ap.bgm_pos_ms = start_ms; g_mock_ap.last_channel = ch; }
static void mock_ap_unload_bgm(void*, int) { g_mock_ap.bgm_playing = false; }
static void mock_ap_set_paused(void*, bool p, int) { g_mock_ap.bgm_paused = p; }
static void mock_ap_set_vol(void*, float v, int) { g_mock_ap.bgm_vol = v; }
static int  mock_ap_get_pos(void*, int) { return g_mock_ap.bgm_pos_ms; }
static void mock_ap_set_pos(void*, int ms, int) { g_mock_ap.bgm_pos_ms = ms; }
static void mock_ap_play_sfx(void*, const char* p, bool, bool, float v, int, int) { g_mock_ap.last_sfx = p ? p : ""; g_mock_ap.last_sfx_vol = v; }
static void mock_ap_stop_sfx(void*, const char*) { ++g_mock_ap.stop_sfx_calls; }
static void mock_ap_preload_sfx(void*, const char*) { ++g_mock_ap.preload_sfx_calls; }
static void mock_ap_set_sfx_vol(void*, const char*, float v) { g_mock_ap.last_sfx_vol = v; }

void test_audio_provider_and_lua_audio_sdk() {
    using namespace ark::core;
    using namespace ark::runtime;

    g_mock_ap = MockAudioProviderState{};
    FmodAudioService audio;
    AudioProviderApiTable pt{};
    pt.load_bgm = &mock_ap_load_bgm;
    pt.play_bgm = &mock_ap_play_bgm;
    pt.unload_bgm = &mock_ap_unload_bgm;
    pt.set_bgm_paused = &mock_ap_set_paused;
    pt.set_bgm_volume = &mock_ap_set_vol;
    pt.get_bgm_position = &mock_ap_get_pos;
    pt.set_bgm_position = &mock_ap_set_pos;
    pt.play_sfx = &mock_ap_play_sfx;
    pt.stop_sfx = &mock_ap_stop_sfx;
    pt.preload_sfx = &mock_ap_preload_sfx;
    pt.set_sfx_volume = &mock_ap_set_sfx_vol;
    audio.bind_provider_table(pt);

    std::vector<uint8_t> fake_provider(0x40, 0);
    audio.set_provider_override(fake_provider.data());
    ARK_CHECK(audio.provider_ready());

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    CocosBridge bridge(std::move(ops));
    GameplayContext gameplay(&bridge, nullptr);

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.audio = &audio;
    sb.gameplay = &gameplay;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_STANDARD;
    ark::tests::TestLuaHost lua(std::move(sb));

    // 1. In menus (GameScene inactive): preview BGM & custom SFX work even in STANDARD mode!
    std::string err;
    ARK_CHECK(lua.execute_script("demo.audio_mod", 50, R"(
        assert(ark.audio.is_ready())
        assert(ark.audio.play_sfx(13))
        assert(ark.audio.preload_sfx_file("audio/custom_tap.wav"))
        assert(ark.audio.play_sfx_file("audio/custom_tap.wav", false, 0.75))
        assert(ark.audio.set_sfx_volume("audio/custom_tap.wav", 0.5))
        assert(ark.audio.stop_sfx_file("audio/custom_tap.wav"))
        assert(ark.audio.load_bgm("songs/demo/preview.ogg", 0))
        assert(ark.audio.play_bgm(true, 15000, 0))
        assert(ark.audio.set_bgm_volume(0.8, 0))
        assert(ark.audio.get_bgm_position(0) == 15000)
        assert(ark.audio.set_bgm_position(22000, 0))
        assert(ark.audio.get_bgm_position(0) == 22000)
    )", &err));

    ARK_CHECK(!ops_raw->played_sfx_ids.empty() && ops_raw->played_sfx_ids.back() == 13);
    ARK_CHECK(g_mock_ap.last_bgm == "songs/demo/preview.ogg");
    ARK_CHECK(g_mock_ap.bgm_pos_ms == 22000);
    ARK_CHECK(g_mock_ap.last_sfx == "audio/custom_tap.wav");
    ARK_CHECK(g_mock_ap.preload_sfx_calls == 1 && g_mock_ap.stop_sfx_calls == 1);

    // 2. While GameScene is active in STANDARD mode: seeking/pausing BGM MUST be blocked!
    std::vector<uint8_t> fake_gs(0x500, 0);
    gameplay.attach_game_scene(fake_gs.data(), "official_song");
    ARK_CHECK(lua.execute_script("demo.audio_mod", 50, R"(
        assert(ark.audio.set_bgm_position(0, 0) == false)
        assert(ark.audio.set_bgm_paused(true, 0) == false)
        local guarded, value = pcall(ark.audio.load_bgm, {})
        assert(guarded and value == false)
        assert(ark.audio.set_bgm_volume(0.6, 0) == true)
    )", &err));

    // 3. In OFFLINE sandbox mode: seeking/pausing BGM during gameplay is allowed!
    lua.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(lua.execute_script("demo.audio_mod", 50, R"(
        assert(not pcall(ark.audio.load_bgm, {}))
        assert(ark.audio.set_bgm_position(5000, 0) == true)
        assert(ark.audio.set_bgm_paused(true, 0) == true)
        assert(ark.audio.get_bgm_position(0) == 5000)
    )", &err));
    ARK_CHECK(g_mock_ap.bgm_paused == true && g_mock_ap.bgm_pos_ms == 5000);
    gameplay.detach_game_scene(fake_gs.data());
}


ARK_REGISTER_TEST(audio_catalog, test_fmod_audio_service_channelgroup_unwrap);
ARK_REGISTER_TEST(audio_catalog, test_audio_provider_and_lua_audio_sdk);

} // namespace ark::tests
