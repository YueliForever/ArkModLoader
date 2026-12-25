#include "gameplay_service/gameplay_timing_service.hpp"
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
#include "ark/core/vfs.hpp"
#include "ark_audio_api.h"
#include "audio_service/audio_c_abi.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "ui_service/cocos_bridge.hpp"

#include "host/runtime_host.hpp"
#include "support/test_files.hpp"
#include "support/test_runtime_config.hpp"
#include "support/result_isolation.hpp"

namespace ark::tests {

// -----------------------------------------------------------------------------
// Test 13: FmodAudioService C API + ChannelGroup unwrap & rate/seek sync
// -----------------------------------------------------------------------------

void test_fmod_audio_service_channelgroup_unwrap() {
    MockFmodChannel ch{};
    MockFmodGroup grp{&ch};
    ark::core::VirtualFileSystem vfs;
    ark::runtime::FmodAudioService audio(nullptr, nullptr, &vfs);
    audio.bind_api_table(make_mock_fmod_api());
    ARK_CHECK(audio.ready());
    ARK_CHECK(audio.resolve_channel(&grp) == &ch);
    ARK_CHECK(audio.song_length_ms(&grp) == 142845);

    ARK_CHECK(audio.set_rate(&grp, 0.75f));
    const auto measured = audio.rate_status();
    ARK_CHECK(measured.channel_resolved && measured.measured_rate == 0.75f);
    audio.set_interrupted(true);
    ARK_CHECK(!audio.rate_status().measured_rate && audio.rate_status().interrupted);
    ARK_CHECK(!audio.set_rate(&grp, 1.5f));
    audio.set_interrupted(false);
    ARK_CHECK(audio.source_generation() != measured.source_generation);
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
    ARK_CHECK(vfs.mount_file("test.base_vfs", 1, "audio/shutter_open.wav", "/external/audio/shutter_open.wav"));
    ARK_CHECK(audio.resolve_sfx_path("file:///android_asset/audio/shutter_open.wav") == "/external/audio/shutter_open.wav");
    ARK_CHECK(audio.resolve_sfx_path("/audio/shutter_open.wav") == "/audio/shutter_open.wav");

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
    int unload_bgm_calls = 0;
};
static MockAudioProviderState g_mock_ap{};

static void mock_ap_load_bgm(void*, const char* p, int ch) { g_mock_ap.last_bgm = p ? p : ""; g_mock_ap.last_channel = ch; }
static void mock_ap_play_bgm(void*, bool, int start_ms, int ch) { g_mock_ap.bgm_playing = true; g_mock_ap.bgm_pos_ms = start_ms; g_mock_ap.last_channel = ch; }
static void mock_ap_unload_bgm(void*, int) { g_mock_ap.bgm_playing = false; ++g_mock_ap.unload_bgm_calls; }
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
    ProtectedRunIsolation isolation;
    GameplayContext gameplay(&bridge, &isolation);

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.audio = &audio;
    sb.gameplay = &gameplay;
    sb.isolator = &isolation;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_STANDARD;
    ark::tests::TestLuaHost lua(std::move(sb));

    lua.set_mod_capabilities("demo.audio_mod", ARK_CAP_AUDIO_CONTROL);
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
        assert(not ark.audio.play_bgm(true, 10, 4294967296))
        assert(not ark.audio.set_bgm_position(4294967296 + 15, 0))
        assert(ark.audio.get_bgm_position(4294967296) == 0)
        assert(ark.audio.get_bgm_position(0) == 15000)
        assert(ark.audio.add_sfx_resolver(function() return "invalid" end, 4294967296) == 0)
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

    // 4. Null-sound guard: with verified provider layout, unloading an empty BGM slot
    //    must no-op instead of invoking AudioProviderFMOD::unloadBGM on nullptr (Bug #1).
    {
        FmodAudioService guarded_audio;
        guarded_audio.bind_provider_table(pt, /*gameplay_bgm_layout_verified=*/true);
        const auto& defaults = ark::bindings::ResolvedBindings::baseline();
        const size_t rec_sz = defaults.audio.fmod_channel_record_size;
        const size_t vec_off = defaults.audio.fmod_channel_vector_offset;
        std::vector<uint8_t> slots_buf(rec_sz * 2, 0);
        void* fake_sound = reinterpret_cast<void*>(static_cast<uintptr_t>(0x12340000));
        std::memcpy(slots_buf.data(), &fake_sound, sizeof(fake_sound));
        std::vector<uint8_t> verified_prov(vec_off + sizeof(void*) * 2 + 16, 0);
        uint8_t* begin_ptr = slots_buf.data();
        uint8_t* end_ptr = slots_buf.data() + slots_buf.size();
        std::memcpy(verified_prov.data() + vec_off, &begin_ptr, sizeof(begin_ptr));
        std::memcpy(verified_prov.data() + vec_off + sizeof(void*), &end_ptr, sizeof(end_ptr));
        guarded_audio.set_provider_override(verified_prov.data());

        g_mock_ap.unload_bgm_calls = 0;
        ARK_CHECK(guarded_audio.unload_bgm(0));
        ARK_CHECK(g_mock_ap.unload_bgm_calls == 1);

        // Simulate AudioProvider clearing bgmSlots_[0].sound = nullptr after first unload:
        void* null_sound = nullptr;
        std::memcpy(slots_buf.data(), &null_sound, sizeof(null_sound));
        ARK_CHECK(guarded_audio.unload_bgm(0));
        ARK_CHECK(g_mock_ap.unload_bgm_calls == 1); // Second unload MUST be suppressed!
        ARK_CHECK(guarded_audio.unload_bgm(1));
        ARK_CHECK(g_mock_ap.unload_bgm_calls == 1); // Slot 1 was already null -> suppressed!
    }

    // 5. Exception safety: native AudioProviderFMOD throws std::exception on FMOD_ERR_INVALID_HANDLE (30).
    //    FmodAudioService must catch all provider exceptions instead of terminating with SIGABRT.
    {
        AudioProviderApiTable throwing_pt{};
        throwing_pt.load_bgm = [](void*, const char*, int) { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.play_bgm = [](void*, bool, int, int) { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.unload_bgm = [](void*, int) { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.set_bgm_paused = [](void*, bool, int) { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.set_bgm_volume = [](void*, float, int) { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.get_bgm_position = [](void*, int) -> int { throw std::runtime_error("FMOD error 30"); };
        throwing_pt.set_bgm_position = [](void*, int, int) { throw std::runtime_error("FMOD error 30"); };

        FmodAudioService safe_audio;
        safe_audio.bind_provider_table(throwing_pt, /*gameplay_bgm_layout_verified=*/false);
        int dummy_prov = 1;
        safe_audio.set_provider_override(&dummy_prov);
        ARK_CHECK(!safe_audio.load_bgm("file:///android_asset/songs/x/preview.ogg", 0));
        ARK_CHECK(!safe_audio.play_bgm(true, 0, 0));
        ARK_CHECK(!safe_audio.unload_bgm(0));
        ARK_CHECK(!safe_audio.set_bgm_paused(true, 1));
        ARK_CHECK(!safe_audio.set_bgm_volume(0.0f, 1));
        ARK_CHECK(safe_audio.get_bgm_position(0) == 0);
        ARK_CHECK(!safe_audio.set_bgm_position(1000, 0));
    }

    // 6. Exclusive BGM control & native BGM suppression lifecycle
    {
        FmodAudioService ctrl_audio;
        int dummy_prov = 1;
        ctrl_audio.bind_provider_table(pt, /*gameplay_bgm_layout_verified=*/false);
        ctrl_audio.set_provider_override(&dummy_prov);

        ARK_CHECK(!ctrl_audio.is_native_bgm_blocked());
        ARK_CHECK(ctrl_audio.acquire_bgm_control("ark.chart_studio"));
        ARK_CHECK(ctrl_audio.is_native_bgm_blocked());
        ARK_CHECK(ctrl_audio.bgm_control_owner() == "ark.chart_studio");
        ARK_CHECK(!ctrl_audio.release_bgm_control("other.mod"));
        ARK_CHECK(ctrl_audio.is_native_bgm_blocked());
        ARK_CHECK(ctrl_audio.unregister_mod("ark.chart_studio") >= 1u);
        ARK_CHECK(!ctrl_audio.is_native_bgm_blocked());

        ctrl_audio.set_native_bgm_suppressed(true);
        ARK_CHECK(ctrl_audio.is_native_bgm_blocked());
        ctrl_audio.set_native_bgm_suppressed(false);
        ARK_CHECK(!ctrl_audio.is_native_bgm_blocked());
    }
}

static void* mock_ap_preload_sfx_internal(void*, const char* p) {
    g_mock_ap.last_sfx = p ? p : "";
    ++g_mock_ap.preload_sfx_calls;
    return nullptr;
}

void test_safe_mode_essential_audio_redirect_hooks() {
    using namespace ark::core;
    using namespace ark::runtime;

    class RecordingInlineBackend final : public IHookBackend {
    public:
        bool supports_strategy(HookStrategy s) const noexcept override {
            return s == HookStrategy::InlineCode || s == HookStrategy::VTableSlot;
        }
        ark::core::HookHandle hook_vtable_slot(void**, void*) override { return {}; }
        ark::core::HookHandle hook_inline(void* target, void* detour) override {
            hooked_targets.emplace_back(target, detour);
            ark::core::HookHandle h{};
            h.id = next_id++;
            h.strategy = HookStrategy::InlineCode;
            h.original_fn = target;
            return h;
        }
        bool unhook(const ark::core::HookHandle&) override { return true; }
        std::vector<std::pair<void*, void*>> hooked_targets;
        uint64_t next_id = 1;
    };

    RecordingInlineBackend backend;
    NativeHookRegistry registry(nullptr, &backend, nullptr);
    VirtualFileSystem vfs;
    ARK_CHECK(vfs.mount_file("test.base_vfs", -1000, "audio/bgm_title.ogg", "/external/audio/bgm_title.ogg"));
    ARK_CHECK(vfs.mount_file("test.base_vfs", -1000, "audio/shutter_open.wav", "/external/audio/shutter_open.wav"));

    FmodAudioService audio(nullptr, nullptr, &vfs);
    AudioProviderApiTable pt{};
    pt.load_bgm = &mock_ap_load_bgm;
    pt.play_bgm = &mock_ap_play_bgm;
    pt.unload_bgm = &mock_ap_unload_bgm;
    pt.preload_sfx_internal = &mock_ap_preload_sfx_internal;
    audio.bind_provider_table(pt, /*gameplay_bgm_layout_verified=*/true);

    // Safe Mode without essential VFS redirect enabled: neither full nor essential audio hooks install.
    registry.set_inline_hooking_enabled(false);
    registry.set_safe_mode_essential_inline_hooking_enabled(false);
    ARK_CHECK(!audio.install_provider_hooks(registry));
    ARK_CHECK(!audio.install_essential_vfs_redirect_hooks(registry));
    ARK_CHECK(backend.hooked_targets.empty());

    // Safe Mode WITH essential VFS redirect enabled: ordinary inline hooks remain blocked, while ONLY
    // loadBGM + preloadSFXInternal VFS redirect hooks install and redirect android_asset paths.
    registry.set_safe_mode_essential_inline_hooking_enabled(true);
    ArkHookResult blocked{};
    ARK_CHECK(!registry.hook_inline_verified("user.mod", reinterpret_cast<uintptr_t>(&mock_ap_play_bgm),
                                             false, nullptr, reinterpret_cast<void*>(&mock_ap_play_bgm),
                                             10, &blocked));
    ARK_CHECK(!audio.install_provider_hooks(registry));
    ARK_CHECK(audio.install_essential_vfs_redirect_hooks(registry));
    ARK_CHECK(backend.hooked_targets.size() == 2u);
    ARK_CHECK(backend.hooked_targets[0].first == reinterpret_cast<void*>(&mock_ap_load_bgm));
    ARK_CHECK(backend.hooked_targets[1].first == reinterpret_cast<void*>(&mock_ap_preload_sfx_internal));

    g_mock_ap = MockAudioProviderState{};
    auto load_detour = reinterpret_cast<void (*)(void*, const char*, int)>(backend.hooked_targets[0].second);
    auto sfx_detour = reinterpret_cast<void* (*)(void*, const char*)>(backend.hooked_targets[1].second);
    load_detour(nullptr, "file:///android_asset/audio/bgm_title.ogg", 0);
    ARK_CHECK(g_mock_ap.last_bgm == "/external/audio/bgm_title.ogg");
    (void)sfx_detour(nullptr, "file:///android_asset/audio/shutter_open.wav");
    ARK_CHECK(g_mock_ap.last_sfx == "/external/audio/shutter_open.wav");

    audio.uninstall_provider_hooks();
}

namespace {

struct StaticIosAudioState {
    volatile int stub_tag = 0;
    MockFmodChannel bgm_ch{};
    MockFmodChannel sfx_ch{};
    void* bgm_sound = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4100));
    void* sfx_sound = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4200));
    void* fmod_sys = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4300));
    void* group = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4400));
    int play_bgm_calls = 0;
    bool last_loop = false;
    int last_arg2_channel = -1;
    int last_arg3_delay = -1;
    int get_delay_calls = 0;
    int set_delay_calls = 0;
    uint64_t last_set_delay_start = 0;
    bool last_set_delay_stop = false;
    size_t sched_vec_off = 32;
    size_t sched_rec_sz = 40;
    size_t sched_snd_off = 24;
    size_t sched_ch_off = 32;
    std::vector<uint8_t> provider_buf;
    std::vector<uint8_t> bgm_slots_buf;
    std::vector<uint8_t> scheduled_voices_buf;
};
static StaticIosAudioState* g_static_ios = nullptr;

int st_ch_set_freq(void* c, float hz) {
    g_static_ios->stub_tag = 1;
    if (c == &g_static_ios->bgm_ch) g_static_ios->bgm_ch.freq = hz;
    else if (c == &g_static_ios->sfx_ch) g_static_ios->sfx_ch.freq = hz;
    return 0;
}
int st_ch_get_freq(void* c, float* hz) {
    g_static_ios->stub_tag = 2;
    *hz = (c == &g_static_ios->sfx_ch) ? g_static_ios->sfx_ch.freq : g_static_ios->bgm_ch.freq;
    return 0;
}
int st_ch_set_pos(void* c, uint32_t p, uint32_t) {
    g_static_ios->stub_tag = 3;
    if (c == &g_static_ios->bgm_ch) g_static_ios->bgm_ch.pos_ms = p;
    return 0;
}
int st_ch_get_pos(void* c, uint32_t* p, uint32_t) {
    g_static_ios->stub_tag = 4;
    *p = (c == &g_static_ios->bgm_ch) ? g_static_ios->bgm_ch.pos_ms : 0u;
    return 0;
}
int st_cc_set_paused(void* c, bool p) {
    g_static_ios->stub_tag = 5;
    if (c == &g_static_ios->bgm_ch) g_static_ios->bgm_ch.paused = p ? 1 : 0;
    return 0;
}
int st_cc_get_paused(void* c, bool* p) {
    g_static_ios->stub_tag = 6;
    *p = (c == &g_static_ios->bgm_ch) ? (g_static_ios->bgm_ch.paused != 0) : false;
    return 0;
}
int st_cc_is_playing(void* c, bool* pl) {
    g_static_ios->stub_tag = 7;
    *pl = (c == &g_static_ios->bgm_ch) ? (g_static_ios->bgm_ch.playing != 0) : false;
    return 0;
}
int st_ch_get_sound(void* c, void** s) {
    g_static_ios->stub_tag = 8;
    if (c == &g_static_ios->bgm_ch) { *s = g_static_ios->bgm_sound; return 0; }
    if (c == &g_static_ios->sfx_ch) { *s = g_static_ios->sfx_sound; return 0; }
    return 30;
}
int st_snd_get_len(void* s, uint32_t* len, uint32_t) {
    g_static_ios->stub_tag = 9;
    if (s == g_static_ios->bgm_sound) { *len = g_static_ios->bgm_ch.length_ms; return 0; }
    return 30;
}
int st_snd_get_defaults(void* s, float* freq, int* prio) {
    g_static_ios->stub_tag = 10;
    if (freq) *freq = (s == g_static_ios->sfx_sound) ? 44100.0f : g_static_ios->bgm_ch.default_freq;
    if (prio) *prio = 128;
    return 0;
}
int st_snd_get_name(void*, char* out, int cap) {
    g_static_ios->stub_tag = 11;
    if (out && cap > 0) out[0] = '\0';
    return 0;
}
int st_grp_get_num(void* g, int* c) {
    g_static_ios->stub_tag = 12;
    if (g != g_static_ios->group) return 30;
    *c = 1;
    return 0;
}
int st_grp_get_ch(void* g, int idx, void** out) {
    g_static_ios->stub_tag = 13;
    if (g != g_static_ios->group || idx != 0) return 30;
    *out = &g_static_ios->bgm_ch;
    return 0;
}
int st_cc_get_sys(void*, void** sys) { g_static_ios->stub_tag = 14; *sys = g_static_ios->fmod_sys; return 0; }
int st_sys_create_dsp(void*, int, void** dsp) { g_static_ios->stub_tag = 15; *dsp = reinterpret_cast<void*>(0x5500); return 0; }
int st_dsp_set_param(void*, int, float) { g_static_ios->stub_tag = 16; return 0; }
int st_cc_add_dsp(void*, int, void*) { g_static_ios->stub_tag = 17; return 0; }
int st_cc_remove_dsp(void*, void*) { g_static_ios->stub_tag = 18; return 0; }
int st_dsp_release(void*) { g_static_ios->stub_tag = 19; return 0; }
int st_sys_create_sound(void*, const char*, uint32_t, void*, void**) { g_static_ios->stub_tag = 20; return 1; }
int st_snd_get_format(void*, int*, int*, int*, int*) { g_static_ios->stub_tag = 21; return 1; }
int st_snd_read_data(void*, void*, uint32_t, uint32_t*) { g_static_ios->stub_tag = 22; return 1; }
int st_snd_release(void*) { g_static_ios->stub_tag = 23; return 0; }
int st_sys_get_sw_fmt(void*, int* rate, int* mode, int* speakers) {
    g_static_ios->stub_tag = 24;
    if (rate) *rate = 48000;
    if (mode) *mode = 3;
    if (speakers) *speakers = 2;
    return 0;
}
int st_cc_get_dsp_clock(void*, uint64_t* local, uint64_t* parent) {
    g_static_ios->stub_tag = 25;
    if (local) *local = 10000;
    if (parent) *parent = 20000;
    return 0;
}
int st_cc_get_delay(void*, uint64_t* start, uint64_t* end, bool* stop) {
    g_static_ios->stub_tag = 26;
    ++g_static_ios->get_delay_calls;
    if (start) *start = 68000;
    if (end) *end = 0;
    if (stop) *stop = true;
    return 0;
}
int st_cc_set_delay(void*, uint64_t start, uint64_t, bool stop) {
    g_static_ios->stub_tag = 27;
    ++g_static_ios->set_delay_calls;
    g_static_ios->last_set_delay_start = start;
    g_static_ios->last_set_delay_stop = stop;
    return 0;
}
int st_cc_stop(void*) { g_static_ios->stub_tag = 28; return 0; }

void st_ap_load_bgm(void* provider, const char*, int slot) {
    g_static_ios->stub_tag = 29;
    // A new primary sound starts with no scheduled voices in the provider.
    if (slot == 0) {
        std::memset(static_cast<uint8_t*>(provider) + g_static_ios->sched_vec_off, 0, 2 * sizeof(void*));
    }
}
void st_ap_play_bgm(void*, bool loop, int channel, int delay_ms) {
    g_static_ios->stub_tag = 30;
    ++g_static_ios->play_bgm_calls;
    g_static_ios->last_loop = loop;
    g_static_ios->last_arg2_channel = channel;
    g_static_ios->last_arg3_delay = delay_ms;
}
void st_ap_unload_bgm(void*, int) { g_static_ios->stub_tag = 31; }
void st_ap_set_paused(void*, bool, int) { g_static_ios->stub_tag = 32; }
void st_ap_set_vol(void*, float, int) { g_static_ios->stub_tag = 33; }
int st_ap_get_pos(void*, int) { g_static_ios->stub_tag = 34; return static_cast<int>(g_static_ios->bgm_ch.pos_ms); }
void st_ap_set_pos(void*, int ms, int) { g_static_ios->stub_tag = 35; g_static_ios->bgm_ch.pos_ms = static_cast<uint32_t>(std::max(0, ms)); }
void st_ap_play_sfx(void*, const char*, bool, bool, float, int, int) { g_static_ios->stub_tag = 36; }
void st_ap_stop_sfx(void*, const char*) { g_static_ios->stub_tag = 37; }
void st_ap_preload_sfx(void*, const char*) { g_static_ios->stub_tag = 38; }
void st_ap_set_sfx_vol(void*, const char*, float) { g_static_ios->stub_tag = 39; }
void* st_ap_preload_sfx_internal(void*, const char*) { g_static_ios->stub_tag = 40; return nullptr; }
void st_ap_schedule_sfx(void* provider, const void*) {
    g_static_ios->stub_tag = 41;
    g_static_ios->scheduled_voices_buf.assign(g_static_ios->sched_rec_sz, 0);
    std::memcpy(g_static_ios->scheduled_voices_buf.data() + g_static_ios->sched_snd_off,
                &g_static_ios->sfx_sound, sizeof(void*));
    void* sfx_ch_ptr = &g_static_ios->sfx_ch;
    std::memcpy(g_static_ios->scheduled_voices_buf.data() + g_static_ios->sched_ch_off,
                &sfx_ch_ptr, sizeof(void*));
    uint8_t* begin = g_static_ios->scheduled_voices_buf.data();
    uint8_t* end = begin + g_static_ios->scheduled_voices_buf.size();
    auto* prov_bytes = static_cast<uint8_t*>(provider);
    std::memcpy(prov_bytes + g_static_ios->sched_vec_off, &begin, sizeof(begin));
    std::memcpy(prov_bytes + g_static_ios->sched_vec_off + sizeof(void*), &end, sizeof(end));
}

} // namespace

void test_static_ios_audio_bindings_and_hooks() {
    using namespace ark::core;
    using namespace ark::runtime;
    using namespace ark::bindings;

    StaticIosAudioState state{};
    g_static_ios = &state;
    const auto& abi = ResolvedBindings::baseline().audio;
    state.bgm_slots_buf.assign(abi.fmod_channel_record_size, 0);
    std::memcpy(state.bgm_slots_buf.data(), &state.bgm_sound, sizeof(void*));
    void* bgm_ch_ptr = &state.bgm_ch;
    std::memcpy(state.bgm_slots_buf.data() + abi.fmod_channel_in_record_offset, &bgm_ch_ptr, sizeof(void*));
    state.provider_buf.assign(0x100, 0);
    std::memcpy(state.provider_buf.data() + abi.audio_provider_channel_group_offset, &state.group, sizeof(void*));
    uint8_t* slots_begin = state.bgm_slots_buf.data();
    uint8_t* slots_end = slots_begin + state.bgm_slots_buf.size();
    std::memcpy(state.provider_buf.data() + abi.fmod_channel_vector_offset, &slots_begin, sizeof(slots_begin));
    std::memcpy(state.provider_buf.data() + abi.fmod_channel_vector_offset + sizeof(void*), &slots_end, sizeof(slots_end));

    std::vector<std::pair<std::string, uintptr_t>> fns = {
        {"FMOD::Channel::setFrequency", reinterpret_cast<uintptr_t>(&st_ch_set_freq)},
        {"FMOD::Channel::getFrequency", reinterpret_cast<uintptr_t>(&st_ch_get_freq)},
        {"FMOD::Channel::setPosition", reinterpret_cast<uintptr_t>(&st_ch_set_pos)},
        {"FMOD::Channel::getPosition", reinterpret_cast<uintptr_t>(&st_ch_get_pos)},
        {"FMOD::ChannelControl::setPaused", reinterpret_cast<uintptr_t>(&st_cc_set_paused)},
        {"FMOD::ChannelControl::getPaused", reinterpret_cast<uintptr_t>(&st_cc_get_paused)},
        {"FMOD::ChannelControl::isPlaying", reinterpret_cast<uintptr_t>(&st_cc_is_playing)},
        {"FMOD::Channel::getCurrentSound", reinterpret_cast<uintptr_t>(&st_ch_get_sound)},
        {"FMOD::Sound::getLength", reinterpret_cast<uintptr_t>(&st_snd_get_len)},
        {"FMOD::Sound::getDefaults", reinterpret_cast<uintptr_t>(&st_snd_get_defaults)},
        {"FMOD::Sound::getName", reinterpret_cast<uintptr_t>(&st_snd_get_name)},
        {"FMOD::ChannelGroup::getNumChannels", reinterpret_cast<uintptr_t>(&st_grp_get_num)},
        {"FMOD::ChannelGroup::getChannel", reinterpret_cast<uintptr_t>(&st_grp_get_ch)},
        {"FMOD::ChannelControl::getSystemObject", reinterpret_cast<uintptr_t>(&st_cc_get_sys)},
        {"FMOD::System::createDSPByType", reinterpret_cast<uintptr_t>(&st_sys_create_dsp)},
        {"FMOD::DSP::setParameterFloat", reinterpret_cast<uintptr_t>(&st_dsp_set_param)},
        {"FMOD::ChannelControl::addDSP", reinterpret_cast<uintptr_t>(&st_cc_add_dsp)},
        {"FMOD::ChannelControl::removeDSP", reinterpret_cast<uintptr_t>(&st_cc_remove_dsp)},
        {"FMOD::DSP::release", reinterpret_cast<uintptr_t>(&st_dsp_release)},
        {"FMOD::System::createSound", reinterpret_cast<uintptr_t>(&st_sys_create_sound)},
        {"FMOD::Sound::getFormat", reinterpret_cast<uintptr_t>(&st_snd_get_format)},
        {"FMOD::Sound::readData", reinterpret_cast<uintptr_t>(&st_snd_read_data)},
        {"FMOD::Sound::release", reinterpret_cast<uintptr_t>(&st_snd_release)},
        {"FMOD::System::getSoftwareFormat", reinterpret_cast<uintptr_t>(&st_sys_get_sw_fmt)},
        {"FMOD::ChannelControl::getDSPClock", reinterpret_cast<uintptr_t>(&st_cc_get_dsp_clock)},
        {"FMOD::ChannelControl::getDelay", reinterpret_cast<uintptr_t>(&st_cc_get_delay)},
        {"FMOD::ChannelControl::setDelay", reinterpret_cast<uintptr_t>(&st_cc_set_delay)},
        {"FMOD::ChannelControl::stop", reinterpret_cast<uintptr_t>(&st_cc_stop)},
        {"AudioProvider::loadBGM", reinterpret_cast<uintptr_t>(&st_ap_load_bgm)},
        {"AudioProvider::playBGM", reinterpret_cast<uintptr_t>(&st_ap_play_bgm)},
        {"AudioProvider::unloadBGM", reinterpret_cast<uintptr_t>(&st_ap_unload_bgm)},
        {"AudioProvider::setBGMPaused", reinterpret_cast<uintptr_t>(&st_ap_set_paused)},
        {"AudioProvider::setBGMVolume", reinterpret_cast<uintptr_t>(&st_ap_set_vol)},
        {"AudioProvider::getBGMPosition", reinterpret_cast<uintptr_t>(&st_ap_get_pos)},
        {"AudioProvider::setBGMPosition", reinterpret_cast<uintptr_t>(&st_ap_set_pos)},
        {"AudioProvider::playSFX", reinterpret_cast<uintptr_t>(&st_ap_play_sfx)},
        {"AudioProvider::stopSFX", reinterpret_cast<uintptr_t>(&st_ap_stop_sfx)},
        {"AudioProvider::preloadSFX", reinterpret_cast<uintptr_t>(&st_ap_preload_sfx)},
        {"AudioProvider::setSFXVolume", reinterpret_cast<uintptr_t>(&st_ap_set_sfx_vol)},
        {"AudioProvider::preloadSFXInternal", reinterpret_cast<uintptr_t>(&st_ap_preload_sfx_internal)},
        {"AudioProvider::scheduleSFX", reinterpret_cast<uintptr_t>(&st_ap_schedule_sfx)},
    };
    uintptr_t min_addr = fns.front().second;
    uintptr_t max_addr = fns.front().second;
    for (const auto& [_, addr] : fns) {
        min_addr = std::min(min_addr, addr);
        max_addr = std::max(max_addr, addr);
    }
    const uintptr_t base = min_addr - 0x100u;

    auto profile = std::make_shared<BindingProfile>(*BindingProfileLoader::baseline_profile());
    profile->platform = "ios-arm64";
    profile->build_id = "e0598f23b9ad36739b2f86feeeea682a";
    for (const auto& [name, addr] : fns) {
        BindingSymbolEntry entry{};
        entry.rva = addr - base;
        std::memcpy(entry.expected_bytes.data(), reinterpret_cast<const void*>(addr), 16);
        profile->symbols[name] = std::move(entry);
    }

    class StaticAudioImage final : public IBinaryImage {
    public:
        StaticAudioImage(uintptr_t b, uintptr_t end_a, std::shared_ptr<BindingProfile> p)
            : base_(b), end_(end_a) { set_binding_profile(std::move(p)); }
        std::string image_name() const override { return "Arc-mobile"; }
        std::string build_id() const override { return "e0598f23b9ad36739b2f86feeeea682a"; }
        uintptr_t base_address() const override { return base_; }
        bool supports_native_game_abi() const noexcept override { return true; }
        std::optional<SectionView> text_section() const override {
            return SectionView{"__text", base_, reinterpret_cast<const uint8_t*>(base_), (end_ - base_) + 64u};
        }
        std::optional<SectionView> rodata_section() const override { return std::nullopt; }
        std::optional<SectionView> relro_section() const override { return std::nullopt; }
        std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
        void* find_exported_symbol(std::string_view) const override { return nullptr; }
    private:
        uintptr_t base_;
        uintptr_t end_;
    } image(base, max_addr, profile);

    class RecordingBackend final : public IHookBackend {
    public:
        bool supports_strategy(HookStrategy s) const noexcept override { return s == HookStrategy::InlineCode; }
        ark::core::HookHandle hook_vtable_slot(void**, void*) override { return {}; }
        ark::core::HookHandle hook_inline(void* target, void* detour) override {
            hooks[target] = detour;
            return ark::core::HookHandle{next_id++, HookStrategy::InlineCode, target};
        }
        bool unhook(const ark::core::HookHandle&) override { return true; }
        std::unordered_map<void*, void*> hooks;
        uint64_t next_id = 1;
    } backend;

    MainThreadDispatcher main_thread;
    main_thread.bind_current_thread_as_main();
    NativeHookRegistry registry(&image, &backend);
    FmodAudioService audio(nullptr, &main_thread);
    ARK_CHECK(audio.bind_game_image(image));
    ARK_CHECK(audio.ready());
    ARK_CHECK(audio.provider_ready());
    audio.set_provider_override(state.provider_buf.data());
    audio.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(audio.resolve_active_channel_group() == state.group);
    ARK_CHECK(audio.active_bgm_length_ms() == 142845);

    ARK_CHECK(audio.install_provider_hooks(registry));
    ARK_CHECK(audio.provider_hooks_installed());
    ARK_CHECK(audio.sfx_hook_installed());
    ARK_CHECK(audio.scheduled_sfx_hook_installed());
    ARK_CHECK(backend.hooks.size() == 7u);
    ARK_CHECK(backend.hooks.contains(reinterpret_cast<void*>(&st_ap_set_paused)));
    ARK_CHECK(backend.hooks.contains(reinterpret_cast<void*>(&st_ap_set_vol)));

    // Native iOS playBGM starts with delay=0 and seeks to start_ms via set_bgm_position.
    ARK_CHECK(audio.play_bgm(true, 250, 0));
    ARK_CHECK(state.play_bgm_calls == 1);
    ARK_CHECK(state.last_loop == true);
    ARK_CHECK(state.last_arg2_channel == 0);
    ARK_CHECK(state.last_arg3_delay == 0);
    ARK_CHECK(state.bgm_ch.pos_ms == 250);

    // Hooked loadBGM + playBGM with non-zero delay_ms must still re-apply desired_song_rate_.
    auto load_detour = reinterpret_cast<void (*)(void*, const char*, int)>(
        backend.hooks.at(reinterpret_cast<void*>(&st_ap_load_bgm)));
    auto play_detour = reinterpret_cast<void (*)(void*, bool, int, int)>(
        backend.hooks.at(reinterpret_cast<void*>(&st_ap_play_bgm)));
    auto sched_detour = reinterpret_cast<void (*)(void*, const void*)>(
        backend.hooks.at(reinterpret_cast<void*>(&st_ap_schedule_sfx)));

    audio.set_desired_song_rate(1.25f);
    load_detour(state.provider_buf.data(), "/var/containers/Bundle/Arc-mobile.app/songs/demo/base.ogg", 0);
    ARK_CHECK(audio.is_song_audio_active());
    state.bgm_ch.freq = 48000.0f;
    play_detour(state.provider_buf.data(), false, 0, 320);
    ARK_CHECK(std::fabs(state.bgm_ch.freq - 60000.0f) < 1.0f);

    // Scheduled chart SFX hook must retime using C++ bool getDelay/setDelay ABI.
    state.bgm_ch.pos_ms = 1000;
    ScheduledSfxEvent event{};
    event.time_ms = 2000;
    struct { const ScheduledSfxEvent* first; const ScheduledSfxEvent* last; } event_vec{&event, &event + 1};
    sched_detour(state.provider_buf.data(), &event_vec);
    ARK_CHECK(state.get_delay_calls == 1);
    ARK_CHECK(state.set_delay_calls == 1);
    ARK_CHECK(state.last_set_delay_stop == true);
    // delta=1000ms at 48000Hz / 1.25x = 38400 samples + parent_clock 20000 = 58400
    ARK_CHECK(state.last_set_delay_start == 58400u);
    ARK_CHECK(std::fabs(state.sfx_ch.freq - 44100.0f * 1.25f) < 1.0f);

    // The mock provider never decodes bytes. Use a known existing file to exercise
    // the actual override resolution and media/source conversion through its hooks.
    const auto fixture = std::filesystem::absolute(__FILE__).generic_string();
    ProtectedRunIsolation protection;
    int current = 0, incoming = 0;
    audio.bind_isolation(&protection);
    protection.begin_gameplay_session("previous", &current);
    protection.bind_result_run(&current, 1, 1, 2, 1);
    protection.begin_gameplay_session_for_scene(&incoming);
    protection.available = false;
    ARK_CHECK(audio.register_bgm_source_override("mod.audio", "demo", -1, 1.25f, fixture));
    load_detour(state.provider_buf.data(), "songs/demo/base.ogg", 0);
    ARK_CHECK(!audio.bgm_override_active() && !protection.is_session_modified());
    protection.available = true;
    for (const float rate : {0.5f, 1.0f, 2.0f}) {
        ARK_CHECK(audio.register_bgm_source_override("mod.audio", "demo", -1, rate, fixture));
        audio.set_desired_song_rate(rate);
        state.bgm_ch.length_ms = static_cast<uint32_t>(120000 / rate);
        load_detour(state.provider_buf.data(), "songs/demo/base.ogg", 0);
        play_detour(state.provider_buf.data(), false, 0, 0);
        const auto status = audio.rate_status();
        ARK_CHECK(status.source_override && status.source_rate == rate);
        ARK_CHECK(std::fabs(state.bgm_ch.freq - 48000.0f) < 1.0f);
        ARK_CHECK(audio.active_bgm_length_ms() == 120000);
        ARK_CHECK(audio.set_bgm_position(20000, 0));
        ARK_CHECK(state.bgm_ch.pos_ms == static_cast<uint32_t>(20000 / rate));
        ARK_CHECK(audio.get_bgm_position(0) == 20000);
        ARK_CHECK(audio.seek_gameplay_bgm(110000));
        ARK_CHECK(state.bgm_ch.pos_ms == static_cast<uint32_t>(110000 / rate));
        ARK_CHECK(!audio.seek_gameplay_bgm(120000));
    }
    ARK_CHECK(!protection.result_receipt(1)->modified);
    protection.end_gameplay_session(&current);
    protection.begin_gameplay_session("demo", &incoming);
    protection.bind_result_run(&incoming, 2, 2, 2, 1);
    ARK_CHECK(protection.result_receipt(2)->modified && !protection.result_receipt(1)->modified);
    audio.bind_isolation(nullptr);
    ARK_CHECK(audio.set_bgm_position(1000, 0));
    const int before_schedule = state.set_delay_calls;
    sched_detour(state.provider_buf.data(), &event_vec);
    ARK_CHECK(state.set_delay_calls == before_schedule + 1);
    ARK_CHECK(state.last_set_delay_start == 44000u); // 1000 source ms at 2x
    load_detour(state.provider_buf.data(), "songs/demo/preview.ogg", 0);
    ARK_CHECK(!audio.bgm_override_active() && audio.rate_status().source_rate == 1.0f);
    ARK_CHECK(audio.get_bgm_position(0) == 500);

    audio.uninstall_provider_hooks();
    g_static_ios = nullptr;
}


void test_fmod_mixer_resume_transient_recovery() {
    using namespace ark::runtime;

    // 1. Transient error classification (AudioFlinger / output-init errors vs non-transient errors)
    ARK_CHECK(!FmodAudioService::is_transient_mixer_resume_error(0));   // FMOD_OK
    ARK_CHECK(FmodAudioService::is_transient_mixer_resume_error(28));   // FMOD_ERR_INTERNAL
    ARK_CHECK(FmodAudioService::is_transient_mixer_resume_error(30));   // FMOD_ERR_INVALID_HANDLE
    ARK_CHECK(FmodAudioService::is_transient_mixer_resume_error(48));   // FMOD_ERR_OUTPUT_ALLOCATED
    ARK_CHECK(FmodAudioService::is_transient_mixer_resume_error(49));   // FMOD_ERR_OUTPUT_CREATEBUFFER
    ARK_CHECK(FmodAudioService::is_transient_mixer_resume_error(50));   // FMOD_ERR_OUTPUT_DRIVERCALL
    ARK_CHECK(FmodAudioService::is_transient_mixer_resume_error(51));   // FMOD_ERR_OUTPUT_FORMAT
    ARK_CHECK(FmodAudioService::is_transient_mixer_resume_error(52));   // FMOD_ERR_OUTPUT_INIT
    ARK_CHECK(!FmodAudioService::is_transient_mixer_resume_error(1));   // FMOD_ERR_BADCOMMAND
    ARK_CHECK(!FmodAudioService::is_transient_mixer_resume_error(18));  // FMOD_ERR_FILE_NOTFOUND
    ARK_CHECK(!FmodAudioService::is_transient_mixer_resume_error(99));

    // 2. handle_mixer_resume_call swallows transient errors -> returns FMOD_OK (0) & counts swallowed
    static int s_next_result = 28;
    static int s_call_count = 0;
    auto fake_orig = +[](void* /*sys*/) -> int {
        ++s_call_count;
        return s_next_result;
    };

    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    FmodAudioService audio(nullptr, &dispatcher, nullptr);
    int fake_system = 42;

    s_call_count = 0;
    s_next_result = 28; // FMOD_ERR_INTERNAL (AudioFlinger server died)
    ARK_CHECK(audio.handle_mixer_resume_call(&fake_system, fake_orig) == 0);
    ARK_CHECK(audio.mixer_resume_swallowed_count() == 1u);
    ARK_CHECK(s_call_count == 1);

    // Non-transient error MUST NOT be swallowed
    s_next_result = 18;
    ARK_CHECK(audio.handle_mixer_resume_call(&fake_system, fake_orig) == 18);
    ARK_CHECK(audio.mixer_resume_swallowed_count() == 1u);

    // Recovery back to FMOD_OK clears pending retry cleanly
    s_next_result = 0;
    ARK_CHECK(audio.handle_mixer_resume_call(&fake_system, fake_orig) == 0);
    ARK_CHECK(audio.mixer_resume_swallowed_count() == 1u);
    audio.tick_mixer_resume_retry();
    audio.drain_on_main_thread();
}

void test_activation_audio_control_and_timing() {
    using namespace ark::runtime;
    core::ModManifest manifest;
    manifest.id = "demo.practice";
    manifest.capabilities = ARK_CAP_TIMELINE_CONTROL | ARK_CAP_AUDIO_CONTROL;
    const auto first = core::issue_owner(manifest, core::Backend::Lua);
    const auto second = core::issue_owner(manifest, core::Backend::Lua);
    FmodAudioService audio(nullptr, nullptr, nullptr);
    AudioProviderApiTable provider{};
    provider.set_bgm_volume = &mock_ap_set_vol;
    audio.bind_provider_table(provider);
    std::array<uint8_t, 0x40> fake_provider{};
    audio.set_provider_override(fake_provider.data());
    struct NativeClock final : GameplayTimingService {
        NativeClock() : GameplayTimingService(nullptr, nullptr) {}
        bool clock_hooked() const noexcept override { return true; }
    } incomplete;
    incomplete.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    {
        core::OwnerScope caller(first);
        ARK_CHECK(!incomplete.set_clock_rate(0.75f) && incomplete.clock_rate() == 1.0f);
    }
    {
        core::OwnerScope caller(second);
        ARK_CHECK(incomplete.set_clock_rate(1.0f));
    }
    GameplayTimingService joint(&audio, nullptr);
    joint.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    {
        core::OwnerScope listener(first);
        ARK_CHECK(audio.acquire_bgm_control(manifest.id));
    }
    {
        core::OwnerScope other(second);
        ARK_CHECK(!joint.set_clock_rate(0.75f));
        ARK_CHECK(joint.clock_rate() == 1.0f && audio.bgm_control_owner() == manifest.id);
    }
    {
        core::OwnerScope listener(first);
        ARK_CHECK(joint.set_clock_rate(0.75f));
        ARK_CHECK(audio.release_bgm_control(manifest.id));
    }
    GameplayTimingService timing(nullptr, nullptr);
    timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    uint64_t resolver = 0;
    bool resolver_ran_as_owner = false;
    {
        core::OwnerScope caller(first);
        resolver = audio.add_sfx_path_resolver(manifest.id, [&](std::string_view) -> std::optional<std::string> {
            resolver_ran_as_owner = core::current_owner() == first;
            return "custom.ogg";
        });
        ARK_CHECK(resolver && audio.acquire_bgm_control(manifest.id));
        ARK_CHECK(audio.set_bgm_volume(0.5f, 0));
        ARK_CHECK(timing.set_clock_rate(0.5f));
        ARK_CHECK(timing.set_note_hide_before_ms(1200));
    }
    {
        core::OwnerScope caller(second);
        ARK_CHECK(audio.resolve_sfx_path("test.ogg") == "custom.ogg");
        ARK_CHECK(resolver_ran_as_owner && core::current_owner() == second);
        ARK_CHECK(!audio.remove_sfx_path_resolver(resolver));
        ARK_CHECK(!audio.release_bgm_control(manifest.id));
        ARK_CHECK(!audio.acquire_bgm_control(manifest.id));
        ARK_CHECK(!audio.set_bgm_volume(1.0f, 0));
        ARK_CHECK(!timing.set_clock_rate(1.5f));
        timing.unregister_mod(manifest.id);
        ARK_CHECK(timing.clock_rate() == 0.5f && timing.note_hide_before_ms() == 1200);
    }
    audio.set_desired_song_rate(1.25f);
    first->revoke();
    ARK_CHECK(audio.rate_status().requested_rate == 1.25f);
    ARK_CHECK(audio.resolve_sfx_path("test.ogg") == "test.ogg");
    ARK_CHECK(audio.bgm_control_owner().empty() && timing.clock_rate() == 1.0f);
    ARK_CHECK(timing.note_hide_before_ms() == INT32_MIN);
    {
        core::OwnerScope caller(second);
        ARK_CHECK(audio.acquire_bgm_control(manifest.id) && timing.set_clock_rate(1.5f));
    }
    {
        core::OwnerScope late(first);
        ARK_CHECK(!audio.release_bgm_control(manifest.id) && !timing.set_clock_rate(1.0f));
        timing.unregister_mod(manifest.id);
    }
    ARK_CHECK(audio.bgm_control_owner() == manifest.id && timing.clock_rate() == 1.5f);
    {
        core::OwnerScope caller(second);
        ARK_CHECK(joint.set_clock_rate(0.8f));
        audio.forget_song();
        second->capabilities.store(ARK_CAP_NONE);
        ARK_CHECK(!joint.set_clock_rate(1.5f));
    }
    second->revoke();
    ARK_CHECK(audio.rate_status().requested_rate == 0.8f);
    ARK_CHECK(!audio.song_busy(first));
    FmodAudioService absent;
    ARK_CHECK(!absent.acquire_bgm_control("missing.provider") && absent.bgm_control_owner().empty());
    ARK_CHECK(audio.bgm_control_owner().empty() && timing.clock_rate() == 1.0f);
}

void test_a11_red_counterexamples() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    int failures = 0;
    auto record = [&](const char* name, bool ok) {
        std::fprintf(stderr, "[A11-CHECK] %s: %s\n", name, ok ? "PASS" : "FAIL");
        if (!ok) ++failures;
    };

    // 1. practice_kit.apply_practice_state must NOT return true when sub-calls fail or loop API is missing
    {
        TestLuaBindings sb{};
        sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
        TestLuaHost lua(std::move(sb));
        const auto pk_src = files::read_text_file(
            fs::path(__FILE__).parent_path().parent_path() / "runtime/lua_stdlib/practice_kit.lua");
        std::string err;
        const bool ok = lua.execute_script("test.pk", 0, R"LUA(
            local ark = { get_sandbox_mode = function() return "offline" end, game = {
                timeline_ready = function() return true end,
                set_clock_rate = function() return false end,
            }}
            local kit = (function()
        )LUA" + pk_src + R"LUA(
            end)()
            local applied = kit.apply_practice_state({ rate = 1.25, loop_enabled = true, a_ms = 0, b_ms = 5000 })
            assert(applied == false, "apply_practice_state falsely reported success")
        )LUA", &err);
        record("practice_kit_rejects_failed_subcalls", ok);
    }

    // 2. FmodAudioService must not copy desired_rate into applied_rate before application,
    //    and pitch DSP failure at 1.5x (<= 2.0x) must not silently report clean success
    {
        MockFmodChannel ch{};
        MockFmodGroup grp{&ch};
        FmodAudioService audio;
        auto api = make_mock_fmod_api();
        static void* kFakeSys = reinterpret_cast<void*>(0x2000);
        api.channel_get_system_object = [](void*, void** s) -> int { *s = kFakeSys; return 0; };
        api.system_create_dsp_by_type = [](void*, int, void** d) -> int { *d = nullptr; return 1; };
        api.dsp_set_parameter_float = [](void*, int, float) -> int { return 0; };
        api.channel_add_dsp = [](void*, int, void*) -> int { return 0; };
        api.channel_remove_dsp = [](void*, void*) -> int { return 0; };
        api.dsp_release = [](void*) -> int { return 0; };
        audio.bind_api_table(api);

        audio.set_desired_song_rate(1.5f);
        const auto pre_st = audio.rate_status();
        record("audio_unapplied_rate_not_forged_as_applied",
               std::fabs(pre_st.applied_rate - 1.5f) > 1e-3f && !pre_st.measured_rate.has_value());

        audio.set_pitch_preserve(true);
        const bool rate_ok = audio.set_rate(&grp, 1.5f);
        const auto post_st = audio.rate_status();
        record("audio_pitch_dsp_failure_at_1_5x_honestly_reported",
               !rate_ok || post_st.fallback_active || !post_st.diagnostic_code.empty());
    }

    // 3. Waveform cache must NOT return stale cached data after underlying WAV file is overwritten
    {
        files::ScopedTempDir tmp("a11_red_wave");
        const fs::path wav = tmp.path() / "sample.wav";
        auto write_wav = [&](int16_t amp) {
            constexpr uint32_t sr = 8000;
            constexpr uint32_t samples = 800;
            const uint32_t data_bytes = samples * 2;
            const uint32_t riff_size = 36 + data_bytes;
            std::ofstream ofs(wav, std::ios::binary | std::ios::trunc);
            auto w32 = [&](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
            auto w16 = [&](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
            ofs.write("RIFF", 4); w32(riff_size); ofs.write("WAVE", 4);
            ofs.write("fmt ", 4); w32(16); w16(1); w16(1); w32(sr); w32(sr * 2); w16(2); w16(16);
            ofs.write("data", 4); w32(data_bytes);
            for (uint32_t i = 0; i < samples; ++i) {
                const int16_t v = (i % 2 == 0) ? amp : static_cast<int16_t>(-amp);
                ofs.write(reinterpret_cast<const char*>(&v), 2);
            }
        };
        write_wav(4000);
        MainThreadDispatcher disp;
        disp.bind_current_thread_as_main();
        FmodAudioService audio(nullptr, &disp, nullptr);
        WaveformRequest req{};
        req.resolved_path = wav.generic_string();
        req.bins = 16;
        req.rms_mode = false;
        WaveformResult r1{}, r2{};
        bool got1 = false, got2 = false;
        ARK_CHECK(audio.extract_waveform("test.wave", req, [&](uint64_t, const WaveformResult& r) { r1 = r; got1 = true; }) != 0);
        for (int i = 0; i < 200 && !got1; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); disp.drain(); }
        // Overwrite with much higher amplitude and different file length so mtime/size changes immediately
        {
            constexpr uint32_t sr = 8000;
            constexpr uint32_t samples = 1600;
            const uint32_t data_bytes = samples * 2;
            const uint32_t riff_size = 36 + data_bytes;
            std::ofstream ofs(wav, std::ios::binary | std::ios::trunc);
            auto w32 = [&](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
            auto w16 = [&](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
            ofs.write("RIFF", 4); w32(riff_size); ofs.write("WAVE", 4);
            ofs.write("fmt ", 4); w32(16); w16(1); w16(1); w32(sr); w32(sr * 2); w16(2); w16(16);
            ofs.write("data", 4); w32(data_bytes);
            for (uint32_t i = 0; i < samples; ++i) {
                const int16_t v = (i % 2 == 0) ? 28000 : -28000;
                ofs.write(reinterpret_cast<const char*>(&v), 2);
            }
        }
        ARK_CHECK(audio.extract_waveform("test.wave", req, [&](uint64_t, const WaveformResult& r) { r2 = r; got2 = true; }) != 0);
        for (int i = 0; i < 200 && !got2; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); disp.drain(); }
        record("waveform_cache_invalidates_on_file_overwrite",
               got1 && got2 && r1.ok && r2.ok && !r2.cache_hit && !r2.bins.empty() && r2.bins[0] > 0.7f);
    }

    // 4. GameplayTimingService::detach_scene must NOT unconditionally overwrite unowned external audio rate
    {
        FmodAudioService audio;
        audio.set_desired_song_rate(1.25f);
        GameplayTimingService timing(&audio, nullptr);
        timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        int fake_scene = 1;
        timing.attach_scene(&fake_scene);
        timing.detach_scene(&fake_scene);
        record("timing_detach_does_not_overwrite_unowned_audio_rate",
               std::fabs(audio.rate_status().requested_rate - 1.25f) < 1e-4f);
    }

    // 5. Timing A/B cutoffs must not allow transient illegal A > B state
    {
        GameplayTimingService timing(nullptr, nullptr);
        timing.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        const bool set_a = timing.set_note_hide_before_ms(20000);
        const bool set_b = timing.set_note_hide_after_ms(10000);
        const bool illegal_left = set_a && set_b && (timing.note_hide_before_ms() >= timing.note_hide_after_ms());
        record("timing_rejects_illegal_ab_range_a_ge_b", !illegal_left);
    }

    // 6. RuntimeHost must export independent ArkTimingAPI ("ark:timing") and ArkAudioAPI ("ark:audio")
    {
        files::ScopedTempDir tmp("a11_red_host");
        RuntimeHost host;
        (void)host.start(make_test_runtime_config(tmp.path()));
        const auto& api = host.loader()->host_api();
        ArkModApiExport t_exp{}, a_exp{};
        const bool has_timing = api.import_mod_api("ark", "timing", 0x00010000u, &t_exp);
        const bool has_audio = api.import_mod_api("ark", "audio", 0x00010000u, &a_exp);
        host.shutdown();
        record("host_exports_ark_timing_and_ark_audio_apis", has_timing && has_audio);
    }

    // 7. Chart Studio audio_preview.lua must check acquire_bgm_control() failure and not pass integer 0 to get_length_ms
    {
        TestLuaBindings sb{};
        sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
        TestLuaHost lua(std::move(sb));
        const auto preview_src = files::read_text_file(
            fs::path(__FILE__).parent_path().parent_path() / "examples/ark.chart_studio/bridge/audio_preview.lua");
        std::string err;
        const bool ok = lua.execute_script("test.preview", 0, R"LUA(
            local bad_len_arg = false
            local allow_acquire = false
            local require = function(name)
                if name == "core.utils" then
                    return {
                        clamp = function(v, lo, hi) return math.max(lo, math.min(hi, v)) end,
                        now_ms = function() return 1000 end,
                        join_path = function(a, b) return a .. "/" .. b end,
                    }
                elseif name == "core.state" then
                    return { data = { songs = {} }, settings = { auto_preview_bgm = true } }
                end
                error("unexpected require: " .. tostring(name))
            end
            local ark = {
                audio = {
                    is_ready = function() return true end,
                    acquire_bgm_control = function() return allow_acquire end,
                    release_bgm_control = function() return true end,
                    load_bgm = function() return true end,
                    play_bgm = function() return true end,
                    set_bgm_paused = function() return true end,
                    set_bgm_volume = function() return true end,
                    set_bgm_position = function() return true end,
                    get_bgm_position = function() return 1000 end,
                    get_length_ms = function(arg) if type(arg) == "number" then bad_len_arg = true end return 60000 end,
                }
            }
            local prev = (function()
        )LUA" + preview_src + R"LUA(
            end)()
            local acquired = prev.acquire_control()
            assert(acquired == false and prev.has_control == false, "acquire_control ignored denied lease")
            local played_denied = prev.play_song({ id = "demo", audio_preview = 1000, audio_preview_end = 15000 }, 2)
            assert(played_denied == false and prev.is_playing == false, "play_song played without control")
            allow_acquire = true
            local played_ok = prev.play_song({ id = "demo", audio_preview = 1000, audio_preview_end = 15000 }, 2)
            assert(played_ok == true and prev.track_len_ms == 60000)
            local st = prev.get_status()
            assert(st.is_playing == true)
            assert(not bad_len_arg, "get_length_ms received numeric channel")
        )LUA", &err);
        record("chart_studio_audio_preview_checks_acquire_and_length_args", ok);
    }

    ARK_CHECK(failures == 0);
}

void test_a11_audio_c_abi_contracts_and_isolation() {
    using namespace ark::core;
    using namespace ark::runtime;

    MockFmodChannel ch{};
    MockFmodGroup grp{&ch};
    VirtualFileSystem vfs;
    MainThreadDispatcher disp;
    disp.bind_current_thread_as_main();
    ProtectedRunIsolation isolator;
    int fake_scene = 1;
    isolator.begin_gameplay_session("song_cabi", &fake_scene);
    isolator.bind_result_run(&fake_scene, 1, 1, 2, 10);

    FmodAudioService audio(nullptr, &disp, &vfs);
    audio.bind_isolation(&isolator);
    audio.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    static int g_fail_dsp_call = 0;
    static int g_dsp_calls = 0;
    static void* g_fake_sys = reinterpret_cast<void*>(0x4400);
    static void* g_fake_dsps[2] = {reinterpret_cast<void*>(0x4401), reinterpret_cast<void*>(0x4402)};
    g_fail_dsp_call = 0;
    g_dsp_calls = 0;

    auto fmod_api = make_mock_fmod_api();
    fmod_api.channel_get_system_object = [](void*, void** s) -> int { *s = g_fake_sys; return 0; };
    fmod_api.system_create_dsp_by_type = [](void*, int, void** d) -> int {
        const int n = ++g_dsp_calls;
        if (g_fail_dsp_call > 0 && n >= g_fail_dsp_call) { *d = nullptr; return 1; }
        *d = g_fake_dsps[(n - 1) % 2];
        return 0;
    };
    fmod_api.dsp_set_parameter_float = [](void*, int, float) -> int { return 0; };
    fmod_api.channel_add_dsp = [](void*, int, void*) -> int { return 0; };
    fmod_api.channel_remove_dsp = [](void*, void*) -> int { return 0; };
    fmod_api.dsp_release = [](void*) -> int { return 0; };
    audio.bind_api_table(fmod_api);

    std::vector<uint8_t> provider_buf(0x400, 0);
    const auto b = ark::bindings::ResolvedBindings::baseline();
    std::vector<uint8_t> slot_vec(b.audio.fmod_channel_record_size, 0);
    void* ch_p = &ch;
    void* grp_p = &grp;
    uint8_t* sb_p = slot_vec.data();
    uint8_t* se_p = slot_vec.data() + slot_vec.size();
    std::memcpy(slot_vec.data() + b.audio.fmod_channel_in_record_offset, &ch_p, sizeof(ch_p));
    std::memcpy(provider_buf.data() + b.audio.fmod_channel_vector_offset, &sb_p, sizeof(sb_p));
    std::memcpy(provider_buf.data() + b.audio.fmod_channel_vector_offset + sizeof(void*), &se_p, sizeof(se_p));
    std::memcpy(provider_buf.data() + b.audio.audio_provider_channel_group_offset, &grp_p, sizeof(grp_p));

    g_mock_ap = {};
    AudioProviderApiTable ap{};
    ap.load_bgm = &mock_ap_load_bgm;
    ap.play_bgm = &mock_ap_play_bgm;
    ap.unload_bgm = &mock_ap_unload_bgm;
    ap.set_bgm_paused = &mock_ap_set_paused;
    ap.set_bgm_volume = &mock_ap_set_vol;
    ap.get_bgm_position = &mock_ap_get_pos;
    ap.set_bgm_position = &mock_ap_set_pos;
    ap.play_sfx = &mock_ap_play_sfx;
    ap.stop_sfx = &mock_ap_stop_sfx;
    ap.preload_sfx = &mock_ap_preload_sfx;
    audio.bind_provider_table(ap, false);
    audio.set_provider_override(provider_buf.data());

    ModManifest m_owner; m_owner.id = "cabi.owner"; m_owner.capabilities = ARK_CAP_AUDIO_CONTROL;
    ModManifest m_rival; m_rival.id = "cabi.rival"; m_rival.capabilities = ARK_CAP_AUDIO_CONTROL;
    ModManifest m_noperm; m_noperm.id = "cabi.noperm"; m_noperm.capabilities = ARK_CAP_NONE;
    auto t_owner = issue_owner(m_owner, Backend::Native);
    auto t_rival = issue_owner(m_rival, Backend::Native);
    auto t_noperm = issue_owner(m_noperm, Backend::Native);
    auto* ctx_owner = reinterpret_cast<const ArkModContext*>(t_owner.get());
    auto* ctx_rival = reinterpret_cast<const ArkModContext*>(t_rival.get());
    auto* ctx_noperm = reinterpret_cast<const ArkModContext*>(t_noperm.get());

    ModBus bus;
    AudioCAbiBridgeConfig cfg{};
    cfg.audio = &audio;
    cfg.isolation = &isolator;
    cfg.authenticate_context = [&](const ArkModContext* ctx) -> OwnerToken {
        if (ctx == ctx_owner) return t_owner;
        if (ctx == ctx_rival) return t_rival;
        if (ctx == ctx_noperm) return t_noperm;
        return {};
    };
    cfg.is_main_thread = [&]() { return disp.is_main_thread(); };
    AudioCAbiBridge bridge(std::move(cfg));
    ARK_CHECK(bridge.export_to_mod_bus(bus));

    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api(ARK_AUDIO_API_MOD_ID, ARK_AUDIO_API_NAME, ARK_AUDIO_API_VERSION, &exp));
    const auto* api = static_cast<const ArkAudioAPI*>(exp.api_table);
    ARK_CHECK(api && api->struct_size == sizeof(ArkAudioAPI));

    // 1. Read-only queries succeed even without audio_control permission
    ArkAudioStatus ast{}; ast.struct_size = sizeof(ast);
    ARK_CHECK(api->get_status(ctx_noperm, &ast) == ARK_AUDIO_OK && ast.backend_ready && ast.provider_ready);
    ArkAudioRateStatus rst{}; rst.struct_size = sizeof(rst);
    ARK_CHECK(api->get_rate_status(ctx_noperm, &rst) == ARK_AUDIO_OK && !rst.has_applied_rate);

    // 2. Unauthorized / permission denied / wrong thread rejections
    ARK_CHECK(api->acquire_bgm_control(nullptr, 0) == ARK_AUDIO_ERR_UNAUTHORIZED);
    ARK_CHECK(api->acquire_bgm_control(ctx_noperm, 0) == ARK_AUDIO_ERR_PERMISSION_DENIED);
    int32_t bg_rc = 0;
    std::thread bg([&] { bg_rc = api->acquire_bgm_control(ctx_owner, 0); });
    bg.join();
    ARK_CHECK(bg_rc == ARK_AUDIO_ERR_WRONG_THREAD);

    // 3. BGM lease + conflict refusal + BGM command dispatch
    ARK_CHECK(api->acquire_bgm_control(ctx_owner, 0) == ARK_AUDIO_OK);
    ARK_CHECK(api->acquire_bgm_control(ctx_rival, 0) == ARK_AUDIO_ERR_CONFLICT);
    ArkAudioBgmCommand cmd{}; cmd.struct_size = sizeof(cmd);
    cmd.op = ARK_AUDIO_BGM_LOAD;
    cmd.path = "/songs/demo/base.ogg";
    cmd.path_len = std::strlen(cmd.path);
    ArkAudioBgmReceipt brec{}; brec.struct_size = sizeof(brec);
    ARK_CHECK(api->control_bgm(ctx_rival, &cmd, &brec) == ARK_AUDIO_ERR_CONFLICT);
    ARK_CHECK(api->control_bgm(ctx_owner, &cmd, &brec) == ARK_AUDIO_OK && g_mock_ap.last_bgm == "/songs/demo/base.ogg");
    cmd.op = ARK_AUDIO_BGM_PLAY;
    ARK_CHECK(api->control_bgm(ctx_owner, &cmd, &brec) == ARK_AUDIO_OK && g_mock_ap.bgm_playing);
    cmd.op = ARK_AUDIO_BGM_SEEK; cmd.position_ms = 12345;
    ARK_CHECK(api->control_bgm(ctx_owner, &cmd, &brec) == ARK_AUDIO_OK && g_mock_ap.bgm_pos_ms == 12345);
    cmd.op = ARK_AUDIO_BGM_SET_VOLUME; cmd.volume = std::numeric_limits<float>::quiet_NaN();
    ARK_CHECK(api->control_bgm(ctx_owner, &cmd, &brec) == ARK_AUDIO_ERR_INVALID_ARG);
    cmd.volume = 0.65f;
    ARK_CHECK(api->control_bgm(ctx_owner, &cmd, &brec) == ARK_AUDIO_OK && std::fabs(g_mock_ap.bgm_vol - 0.65f) < 1e-4f);
    ARK_CHECK(api->release_bgm_control(ctx_owner) == ARK_AUDIO_OK);

    // 4. Direct song rate write latches pre-write isolation protection + honest DSP failure reporting
    ArkAudioRateRequest rreq{}; rreq.struct_size = sizeof(rreq);
    rreq.rate = std::numeric_limits<float>::infinity();
    ARK_CHECK(api->set_song_rate_policy(ctx_owner, &rreq, &rst) == ARK_AUDIO_ERR_INVALID_ARG);
    ARK_CHECK(!isolator.is_session_modified());

    // Result isolation unavailable -> fail closed BEFORE writing rate!
    isolator.available = false;
    rreq.rate = 1.25f;
    rreq.flags = ARK_AUDIO_RATE_FLAG_SYNC_NOW;
    ARK_CHECK(api->set_song_rate_policy(ctx_owner, &rreq, &rst) == ARK_AUDIO_ERR_NOT_OFFLINE);
    ARK_CHECK(!isolator.is_session_modified());
    isolator.available = true;

    // Simulate stage-1 pitch DSP failure at 1.50x (<= 2.0x) with allow_degrade flag -> honest diagnostic
    g_fail_dsp_call = 1;
    g_dsp_calls = 0;
    rreq.rate = 1.50f;
    rreq.flags = ARK_AUDIO_RATE_FLAG_PITCH_PRESERVE | ARK_AUDIO_RATE_FLAG_ALLOW_DEGRADE | ARK_AUDIO_RATE_FLAG_SYNC_NOW;
    const int32_t rc15 = api->set_song_rate_policy(ctx_owner, &rreq, &rst);
    ARK_CHECK(rc15 == ARK_AUDIO_DEGRADED);
    ARK_CHECK(isolator.is_session_modified() && isolator.should_force_result_not_saved("song_cabi"));
    ARK_CHECK(rst.fallback_active && std::string_view(rst.diagnostic_code) == "pitch_dsp_failed");

    // Simulate stage-2 pitch DSP failure at 2.25x (> 2.0x) -> rolls back to 2.00x with stage2 diagnostic
    g_fail_dsp_call = 2;
    g_dsp_calls = 0;
    rreq.rate = 2.25f;
    rreq.flags = ARK_AUDIO_RATE_FLAG_PITCH_PRESERVE | ARK_AUDIO_RATE_FLAG_ALLOW_DEGRADE | ARK_AUDIO_RATE_FLAG_SYNC_NOW;
    (void)api->set_song_rate_policy(ctx_owner, &rreq, &rst);
    ARK_CHECK(rst.fallback_active && std::string_view(rst.diagnostic_code) == "pitch_dsp_stage2_failed");
    ARK_CHECK(std::fabs(rst.applied_rate - 2.0f) < 1e-3f);
    g_fail_dsp_call = 0;

    // 5. BGM source override fail-closed without native hooks, plus clear & SFX resolver owner cleanup
    ArkAudioSourceOverrideSpec ov{}; ov.struct_size = sizeof(ov);
    ov.song_id = "song_cabi"; ov.song_id_len = 9;
    ov.difficulty = 2; ov.rate = 1.25f;
    ov.host_audio_path = "/custom/song_125.ogg"; ov.host_audio_path_len = 20;
    // Without verified native loadBGM/playBGM hooks and an existing file, C ABI register fails closed!
    ARK_CHECK(api->register_bgm_source_override(ctx_owner, &ov) == ARK_AUDIO_ERR_INVALID_ARG);
    {
        OwnerScope scope(t_owner);
        ARK_CHECK(audio.set_bgm_source_override("cabi.owner", "song_cabi", 2, 1.25f, "/custom/song_125.ogg"));
    }
    ARK_CHECK(audio.find_bgm_source_override("song_cabi", 2, 1.25f).value_or("") == "/custom/song_125.ogg");
    ARK_CHECK(api->clear_bgm_source_override(ctx_rival, "song_cabi", 9, 2) == ARK_AUDIO_ERR_NOT_FOUND);
    ARK_CHECK(api->clear_bgm_source_override(ctx_owner, "song_cabi", 9, 2) == ARK_AUDIO_OK);
    ARK_CHECK(!audio.find_bgm_source_override("song_cabi", 2, 1.25f).has_value());

    uint64_t r_handle = 0;
    auto sfx_cb = +[](const char* raw, size_t len, char* out, size_t cap, size_t* out_len, void*) -> bool {
        if (std::string_view(raw, len) != "tap.wav") return false;
        const std::string_view repl = "/override/tap_custom.wav";
        if (repl.size() >= cap) return false;
        std::memcpy(out, repl.data(), repl.size());
        out[repl.size()] = '\0';
        *out_len = repl.size();
        return true;
    };
    ARK_CHECK(api->register_sfx_resolver(ctx_owner, sfx_cb, nullptr, 10, &r_handle) == ARK_AUDIO_OK && r_handle != 0);
    ARK_CHECK(audio.resolve_sfx_path("tap.wav") == "/override/tap_custom.wav");
    ARK_CHECK(api->unregister_sfx_resolver(ctx_rival, r_handle) == ARK_AUDIO_ERR_NOT_FOUND);
    ARK_CHECK(api->unregister_sfx_resolver(ctx_owner, r_handle) == ARK_AUDIO_OK);
    ARK_CHECK(audio.resolve_sfx_path("tap.wav") == "tap.wav");

    t_owner->revoke();
    ARK_CHECK(api->acquire_bgm_control(ctx_owner, 0) == ARK_AUDIO_ERR_UNAUTHORIZED);
    t_rival->revoke();
    t_noperm->revoke();
    bridge.unexport();
}

void test_a11_waveform_budget_cancel_and_state_subscriptions() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    files::ScopedTempDir tmp("a11_wave_sub");
    auto write_wav = [&](const fs::path& p, uint32_t samples, int16_t amp) {
        const uint32_t data_bytes = samples * 2u;
        const uint32_t riff_size = 36u + data_bytes;
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        auto w32 = [&](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
        auto w16 = [&](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
        ofs.write("RIFF", 4); w32(riff_size); ofs.write("WAVE", 4);
        ofs.write("fmt ", 4); w32(16); w16(1); w16(1); w32(8000); w32(16000); w16(2); w16(16);
        ofs.write("data", 4); w32(data_bytes);
        for (uint32_t i = 0; i < samples; ++i) {
            const int16_t v = (i % 2 == 0) ? amp : static_cast<int16_t>(-amp);
            ofs.write(reinterpret_cast<const char*>(&v), 2);
        }
    };

    MainThreadDispatcher disp;
    disp.bind_current_thread_as_main();
    FmodAudioService audio(nullptr, &disp, nullptr);

    // 1. Waveform budget (2 MiB + 32 LRU), cancel, owner-scoped status, and overwrite invalidation
    for (int i = 0; i < 36; ++i) {
        const fs::path p = tmp.path() / ("w_" + std::to_string(i) + ".wav");
        write_wav(p, 800, static_cast<int16_t>(2000 + i * 200));
        WaveformRequest req{};
        req.resolved_path = p.generic_string();
        req.bins = 64;
        bool done = false;
        WaveformResult out{};
        const uint64_t id = audio.extract_waveform("wave.owner_a", req, [&](uint64_t, const WaveformResult& r) {
            out = r; done = true;
        });
        ARK_CHECK(id != 0);
        for (int t = 0; t < 200 && !done; ++t) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); disp.drain(); }
        ARK_CHECK(done && out.ok && out.bins.size() == 64u);
    }
    ARK_CHECK(audio.waveform_cache_size() <= 32u && audio.waveform_cache_bytes() <= (2u * 1024u * 1024u));
    // Verify w_0.wav was evicted (cache_hit == false on re-request) while w_35.wav is still cached (cache_hit == true)
    {
        WaveformRequest req0{};
        req0.resolved_path = (tmp.path() / "w_0.wav").generic_string();
        req0.bins = 64;
        bool done0 = false;
        WaveformResult out0{};
        (void)audio.extract_waveform("wave.owner_a", req0, [&](uint64_t, const WaveformResult& r) {
            out0 = r; done0 = true;
        });
        for (int t = 0; t < 200 && !done0; ++t) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); disp.drain(); }
        ARK_CHECK(done0 && out0.ok && !out0.cache_hit);

        WaveformRequest req35{};
        req35.resolved_path = (tmp.path() / "w_35.wav").generic_string();
        req35.bins = 64;
        bool done35 = false;
        WaveformResult out35{};
        (void)audio.extract_waveform("wave.owner_a", req35, [&](uint64_t, const WaveformResult& r) {
            out35 = r; done35 = true;
        });
        for (int t = 0; t < 200 && !done35; ++t) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); disp.drain(); }
        ARK_CHECK(done35 && out35.ok && out35.cache_hit);
    }

    // Owner isolation on waveform_status & cancel_waveform via OwnerScope
    const fs::path cancel_wav = tmp.path() / "cancel_target.wav";
    write_wav(cancel_wav, 8000, 12000);
    {
        ModManifest ma; ma.id = "wave.owner_a";
        ModManifest mb; mb.id = "wave.owner_b";
        auto tok_a = issue_owner(ma, Backend::Native);
        auto tok_b = issue_owner(mb, Backend::Native);

        WaveformRequest req{};
        req.resolved_path = cancel_wav.generic_string();
        req.bins = 32;
        bool delivered = false;
        uint64_t rid = 0;
        {
            OwnerScope scope(tok_a);
            rid = audio.extract_waveform("wave.owner_a", req, [&](uint64_t, const WaveformResult&) {
                delivered = true;
            });
        }
        ARK_CHECK(rid != 0);
        // Rival cannot inspect or cancel owner_a's waveform request
        {
            OwnerScope scope(tok_b);
            ARK_CHECK(!audio.waveform_status(rid).has_value());
            ARK_CHECK(!audio.cancel_waveform(rid));
        }
        {
            OwnerScope scope(tok_a);
            ARK_CHECK(audio.waveform_status(rid).has_value());
            (void)audio.cancel_waveform(rid);
        }
        for (int t = 0; t < 100; ++t) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); disp.drain(); }
        {
            OwnerScope scope(tok_a);
            const auto final_st = audio.waveform_status(rid);
            ARK_CHECK(final_st.has_value() && final_st->terminal);
        }
        tok_a->revoke();
        tok_b->revoke();
        (void)delivered;
    }

    // 2. F04 subscribe_audio_state: dedup, monotonic seq, unsubscribe-in-callback (no deadlock),
    //    unload one of two subscribers mid-flight, off-main-thread marshalling, interrupt/resume!
    std::vector<AudioStateEvent> ev_a, ev_b;
    uint64_t h_a = 0, h_b = 0;
    bool unsub_b_inside_a = false;
    h_a = audio.subscribe_audio_state("sub.a", [&](const AudioStateEvent& ev) {
        ARK_CHECK(disp.is_main_thread());
        ev_a.push_back(ev);
        if (unsub_b_inside_a && h_b != 0) {
            ARK_CHECK(audio.unsubscribe_audio_state(h_b));
            h_b = 0;
        }
    });
    h_b = audio.subscribe_audio_state("sub.b", [&](const AudioStateEvent& ev) {
        ARK_CHECK(disp.is_main_thread());
        ev_b.push_back(ev);
    });
    ARK_CHECK(h_a != 0 && h_b != 0);

    // Interruption emits Interrupted, duplicate set_interrupted(true) is deduplicated
    audio.set_interrupted(true);
    audio.set_interrupted(true);
    disp.drain();
    ARK_CHECK(ev_a.size() == 1u && ev_b.size() == 1u);
    ARK_CHECK(ev_a[0].kind == AudioStateEventKind::Interrupted && ev_a[0].interrupted);

    // Unsubscribe sibling B from INSIDE subscriber A's callback during Resumed dispatch:
    // zero deadlock AND B must NOT receive this event!
    unsub_b_inside_a = true;
    audio.set_interrupted(false);
    disp.drain();
    ARK_CHECK(ev_a.size() == 2u && ev_b.size() == 1u);
    ARK_CHECK(ev_a[1].kind == AudioStateEventKind::Recovered && ev_a[1].sequence > ev_a[0].sequence);
    unsub_b_inside_a = false;

    // Re-add subscriber B, then unload sub.b via unregister_mod; sub.a keeps receiving events!
    h_b = audio.subscribe_audio_state("sub.b", [&](const AudioStateEvent& ev) { ev_b.push_back(ev); });
    ARK_CHECK(h_b != 0);
    ARK_CHECK(audio.unregister_mod("sub.b") >= 1u);

    // Off-main-thread interruption must marshal delivery onto main thread via dispatcher!
    std::thread bg_int([&] { audio.set_interrupted(true); });
    bg_int.join();
    ARK_CHECK(ev_a.size() == 2u); // Not yet delivered before main-thread drain
    disp.drain();
    ARK_CHECK(ev_a.size() == 3u && ev_b.size() == 1u);
    ARK_CHECK(ev_a[2].sequence > ev_a[1].sequence);

    ARK_CHECK(audio.unsubscribe_audio_state(h_a));
    audio.set_interrupted(false);
    disp.drain();
    ARK_CHECK(ev_a.size() == 3u);
}

void test_single_writer_bgm_multislot_and_sfx_eviction_recovery() {
    using namespace ark::core;
    using namespace ark::runtime;

    struct MultiSlotMock {
        std::vector<void*> stopped_channels;
        std::vector<void*> released_sounds;
        int pause_calls = 0;
        int volume_calls = 0;
        int load_calls = 0;
        int unload_calls = 0;
        int sfx_preload_calls = 0;
        int sfx_play_calls = 0;
        std::unordered_set<std::string> sfx_map;
        void* next_sound_slot0 = reinterpret_cast<void*>(static_cast<uintptr_t>(0x880000));
        uint8_t* slots_buf = nullptr;
        size_t rec_sz = 16;
    };
    static MultiSlotMock* g_ms = nullptr;
    MultiSlotMock ms{};
    g_ms = &ms;

    // Build a verified 2-slot AudioProvider memory buffer matching baseline offsets
    // (slot 0 = intro on mainBGMGroup, slot 1 = delayed loop channel).
    const auto b = ark::bindings::ResolvedBindings::baseline();
    const size_t rec_sz = b.audio.fmod_channel_record_size;
    const size_t ch_in_rec = b.audio.fmod_channel_in_record_offset;
    const size_t vec_off = b.audio.fmod_channel_vector_offset;
    const size_t grp_off = b.audio.audio_provider_channel_group_offset;
    ms.rec_sz = rec_sz;

    std::vector<uint8_t> slots(rec_sz * 2, 0);
    ms.slots_buf = slots.data();
    MockFmodChannel ch_grp_orphan{};
    MockFmodChannel ch_slot0{};
    MockFmodChannel ch_slot1{};
    struct TwoChanGroup {
        void* chs[2];
    } grp{{&ch_grp_orphan, &ch_slot0}};

    void* snd0 = reinterpret_cast<void*>(static_cast<uintptr_t>(0x770000));
    void* snd1 = reinterpret_cast<void*>(static_cast<uintptr_t>(0x770001));
    void* p_ch0 = &ch_slot0;
    void* p_ch1 = &ch_slot1;
    void* p_grp = &grp;
    std::memcpy(slots.data() + 0 * rec_sz + 0, &snd0, sizeof(snd0));
    std::memcpy(slots.data() + 0 * rec_sz + ch_in_rec, &p_ch0, sizeof(p_ch0));
    std::memcpy(slots.data() + 1 * rec_sz + 0, &snd1, sizeof(snd1));
    std::memcpy(slots.data() + 1 * rec_sz + ch_in_rec, &p_ch1, sizeof(p_ch1));

    std::vector<uint8_t> prov_mem(std::max(vec_off + sizeof(void*) * 2, grp_off + sizeof(void*)) + 32, 0);
    uint8_t* sb = slots.data();
    uint8_t* se = slots.data() + slots.size();
    std::memcpy(prov_mem.data() + vec_off, &sb, sizeof(sb));
    std::memcpy(prov_mem.data() + vec_off + sizeof(void*), &se, sizeof(se));
    std::memcpy(prov_mem.data() + grp_off, &p_grp, sizeof(p_grp));

    FmodApiTable fapi = make_mock_fmod_api();
    fapi.group_get_num_channels = [](void*, int* n) -> int { *n = 2; return 0; };
    fapi.group_get_channel = [](void* g, int idx, void** out) -> int {
        auto* tg = static_cast<TwoChanGroup*>(g);
        if (!tg || idx < 0 || idx >= 2) return 1;
        *out = tg->chs[idx];
        return 0;
    };
    fapi.channel_stop = [](void* ch) -> int {
        if (g_ms) g_ms->stopped_channels.push_back(ch);
        return 0;
    };
    fapi.sound_release = [](void* snd) -> int {
        if (g_ms) g_ms->released_sounds.push_back(snd);
        return 0;
    };

    AudioProviderApiTable pt{};
    pt.load_bgm = [](void*, const char*, int slot) {
        if (!g_ms) return;
        ++g_ms->load_calls;
        if (slot == 0 && g_ms->slots_buf) {
            void* ns = g_ms->next_sound_slot0;
            g_ms->next_sound_slot0 = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(ns) + 1);
            std::memcpy(g_ms->slots_buf, &ns, sizeof(ns));
        }
    };
    pt.play_bgm = [](void*, bool, int, int) {};
    pt.unload_bgm = [](void*, int slot) {
        if (!g_ms) return;
        ++g_ms->unload_calls;
        if (g_ms->slots_buf && (slot == 0 || slot == 1)) {
            void* nul = nullptr;
            std::memcpy(g_ms->slots_buf + static_cast<size_t>(slot) * g_ms->rec_sz, &nul, sizeof(nul));
        }
    };
    pt.set_bgm_paused = [](void*, bool, int) { if (g_ms) ++g_ms->pause_calls; };
    pt.set_bgm_volume = [](void*, float, int) { if (g_ms) ++g_ms->volume_calls; };
    pt.get_bgm_position = [](void*, int) -> int { return 0; };
    pt.set_bgm_position = [](void*, int, int) {};
    pt.preload_sfx = [](void*, const char* path) {
        if (!g_ms || !path) return;
        ++g_ms->sfx_preload_calls;
        g_ms->sfx_map.insert(path);
    };
    pt.play_sfx = [](void*, const char* path, bool, bool, float, int, int) {
        if (!g_ms || !path) return;
        if (!g_ms->sfx_map.contains(path)) {
            throw std::out_of_range("map::at:  key not found");
        }
        ++g_ms->sfx_play_calls;
    };
    pt.stop_sfx = [](void*, const char*) {};

    class RecordingInlineBackend final : public IHookBackend {
    public:
        bool supports_strategy(HookStrategy s) const noexcept override {
            return s == HookStrategy::InlineCode || s == HookStrategy::VTableSlot;
        }
        ark::core::HookHandle hook_vtable_slot(void**, void*) override { return {}; }
        ark::core::HookHandle hook_inline(void* target, void* detour) override {
            detours[target] = detour;
            ark::core::HookHandle h{};
            h.id = next_id++;
            h.strategy = HookStrategy::InlineCode;
            h.original_fn = target;
            return h;
        }
        bool unhook(const ark::core::HookHandle&) override { return true; }
        std::unordered_map<void*, void*> detours;
        uint64_t next_id = 1;
    };

    RecordingInlineBackend backend;
    NativeHookRegistry registry(nullptr, &backend, nullptr);
    FmodAudioService audio;
    audio.bind_api_table(fapi);
    audio.bind_provider_table(pt, /*gameplay_bgm_layout_verified=*/true);
    audio.set_provider_override(prov_mem.data());
    ARK_CHECK(audio.install_provider_hooks(registry));
    ARK_CHECK(backend.detours.contains(reinterpret_cast<void*>(pt.load_bgm)));
    ARK_CHECK(backend.detours.contains(reinterpret_cast<void*>(pt.unload_bgm)));
    ARK_CHECK(backend.detours.contains(reinterpret_cast<void*>(pt.set_bgm_paused)));
    ARK_CHECK(backend.detours.contains(reinterpret_cast<void*>(pt.set_bgm_volume)));

    auto load_detour = reinterpret_cast<void (*)(void*, const char*, int)>(backend.detours[reinterpret_cast<void*>(pt.load_bgm)]);
    auto unload_detour = reinterpret_cast<void (*)(void*, int)>(backend.detours[reinterpret_cast<void*>(pt.unload_bgm)]);
    auto pause_detour = reinterpret_cast<void (*)(void*, bool, int)>(backend.detours[reinterpret_cast<void*>(pt.set_bgm_paused)]);
    auto volume_detour = reinterpret_cast<void (*)(void*, float, int)>(backend.detours[reinterpret_cast<void*>(pt.set_bgm_volume)]);

    // 1. acquire_bgm_control -> stop_all_bgm MUST stop BOTH mainBGMGroup children AND slot 1 channel!
    ARK_CHECK(audio.acquire_bgm_control("ark.chart_studio"));
    const auto has_stopped = [&](void* ch) {
        return std::find(ms.stopped_channels.begin(), ms.stopped_channels.end(), ch) != ms.stopped_channels.end();
    };
    ARK_CHECK(has_stopped(&ch_grp_orphan));
    ARK_CHECK(has_stopped(&ch_slot0));
    ARK_CHECK(has_stopped(&ch_slot1));

    // 2. While mod owns BGM control, native setBGMPaused / setBGMVolume / loadBGM MUST be blocked,
    //    while SDK set_bgm_paused / set_bgm_volume / load_bgm pass cleanly!
    const int p_before = ms.pause_calls;
    const int v_before = ms.volume_calls;
    const int l_before = ms.load_calls;
    pause_detour(prov_mem.data(), false, 1);
    volume_detour(prov_mem.data(), 1.0f, 1);
    load_detour(prov_mem.data(), "file:///android_asset/audio/bgm/mainmenu_konzetsu_full.ogg", 0);
    ARK_CHECK(ms.pause_calls == p_before);
    ARK_CHECK(ms.volume_calls == v_before);
    ARK_CHECK(ms.load_calls == l_before);

    // SDK load_bgm on slot 0 passes and releases overwritten prev_sound without leaking!
    ms.stopped_channels.clear();
    ms.released_sounds.clear();
    ARK_CHECK(audio.load_bgm("file:///android_asset/audio/bgm/mainmenu_konzetsu_loop.ogg", 0));
    // Simulate invoking through hooked provider table path for LoadBgmTag verification:
    ARK_CHECK(audio.set_bgm_paused(false, 0));
    ARK_CHECK(audio.set_bgm_volume(1.0f, 0));
    ARK_CHECK(ms.pause_calls == p_before + 1);
    ARK_CHECK(ms.volume_calls == v_before + 1);
    ARK_CHECK(audio.release_bgm_control("ark.chart_studio"));

    // 3. After releasing control (slot 0 is mod-restored looping menu BGM while slot 1 still holds
    //    native's old sound pointer), a stale native intro-end unloadBGM(0) MUST be suppressed!
    const int u_before = ms.unload_calls;
    unload_detour(prov_mem.data(), 0);
    ARK_CHECK(ms.unload_calls == u_before);

    // If native immediately follows with unloadBGM(1) (tearing down to silence), slot 0 MUST be stopped too!
    ms.stopped_channels.clear();
    unload_detour(prov_mem.data(), 1);
    ARK_CHECK(ms.unload_calls == u_before + 1);
    ARK_CHECK(has_stopped(&ch_slot0));

    // 4. Native loadBGM(0) without prior unloadBGM(0) MUST stop lingering slot 0 channels and release prev_sound!
    ms.stopped_channels.clear();
    ms.released_sounds.clear();
    void* cur_snd0 = nullptr;
    std::memcpy(&cur_snd0, slots.data(), sizeof(cur_snd0));
    ARK_CHECK(cur_snd0 != nullptr);
    load_detour(prov_mem.data(), "file:///android_asset/songs/demo/base.ogg", 0);
    ARK_CHECK(has_stopped(&ch_grp_orphan));
    ARK_CHECK(has_stopped(&ch_slot0));
    ARK_CHECK(std::find(ms.released_sounds.begin(), ms.released_sounds.end(), cur_snd0) != ms.released_sounds.end());

    // 5. play_sfx_file MUST transparently re-preload and succeed when native unloadSFX evicts the key!
    ARK_CHECK(audio.play_sfx_file("file:///android_asset/audio/shutter_close.wav", false, 0.9f));
    ARK_CHECK(ms.sfx_preload_calls == 1 && ms.sfx_play_calls == 1);
    // Healthy cached second call does NOT redundantly preload:
    ARK_CHECK(audio.play_sfx_file("file:///android_asset/audio/shutter_close.wav", false, 0.9f));
    ARK_CHECK(ms.sfx_preload_calls == 1 && ms.sfx_play_calls == 2);
    // Simulate Arcaea scene exit calling AudioProvider::unloadSFX(path):
    ms.sfx_map.erase("file:///android_asset/audio/shutter_close.wav");
    ARK_CHECK(audio.play_sfx_file("file:///android_asset/audio/shutter_close.wav", false, 0.9f));
    ARK_CHECK(ms.sfx_preload_calls == 2 && ms.sfx_play_calls == 3);

    audio.uninstall_provider_hooks();
    g_ms = nullptr;
}

ARK_REGISTER_TEST(audio_catalog, test_a11_red_counterexamples);
ARK_REGISTER_TEST(audio_catalog, test_a11_audio_c_abi_contracts_and_isolation);
ARK_REGISTER_TEST(audio_catalog, test_a11_waveform_budget_cancel_and_state_subscriptions);
ARK_REGISTER_TEST(audio_catalog, test_activation_audio_control_and_timing);
ARK_REGISTER_TEST(audio_catalog, test_fmod_audio_service_channelgroup_unwrap);
ARK_REGISTER_TEST(audio_catalog, test_audio_provider_and_lua_audio_sdk);
ARK_REGISTER_TEST(audio_catalog, test_safe_mode_essential_audio_redirect_hooks);
ARK_REGISTER_TEST(audio_catalog, test_static_ios_audio_bindings_and_hooks);
ARK_REGISTER_TEST(audio_catalog, test_fmod_mixer_resume_transient_recovery);
ARK_REGISTER_TEST(audio_catalog, test_single_writer_bgm_multislot_and_sfx_eviction_recovery);

} // namespace ark::tests
