#include "support/test_assert.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"
#include "support/test_audio_fixtures.hpp"
#include "support/test_game_scene_fixtures.hpp"
#include "support/test_elf.hpp"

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
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "cocos312/node_abi.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_lua_host.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "storage_service/settings_registry.hpp"
#include "ui_service/touch_router_service.hpp"

namespace ark::tests {

// -----------------------------------------------------------------------------
// Test 9: GameplayTelemetryService on live 169-slot GameScene vtable
// -----------------------------------------------------------------------------

void test_gameplay_telemetry_live_vtable() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    void* gs_vtable[GameplaySeams::kGameSceneExpectedSlots]{};
    gs_vtable[GameplaySeams::kGameSceneUpdateSlot]     = reinterpret_cast<void*>(&mock_gs_update);
    gs_vtable[GameplaySeams::kGameSceneSetPausedSlot]  = reinterpret_cast<void*>(&mock_gs_set_paused);
    gs_vtable[GameplaySeams::kGameSceneNoteJudgedSlot] = reinterpret_cast<void*>(&mock_gs_note_judged);
    void* delegate_vtable[] = {
        reinterpret_cast<void*>(&mock_gs_note_missed),
        reinterpret_cast<void*>(&mock_gs_note_judged)
    };

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    GameplayTelemetryService svc(resolver, hook_reg);

    ARK_CHECK(svc.install_on_vtable(gs_vtable, GameplaySeams::kGameSceneExpectedSlots,
                                   ARK_SANDBOX_STANDARD, delegate_vtable));
    svc.reset_telemetry();

    using UpdateFn = void (*)(void*, float);
    using PauseFn = void (*)(void*, bool, bool);
    using JudgeFn = void (*)(void*, void*, int, int);
    auto call_update = reinterpret_cast<UpdateFn>(gs_vtable[GameplaySeams::kGameSceneUpdateSlot]);
    auto call_pause  = reinterpret_cast<PauseFn>(gs_vtable[GameplaySeams::kGameSceneSetPausedSlot]);
    auto call_judge  = reinterpret_cast<JudgeFn>(gs_vtable[GameplaySeams::kGameSceneNoteJudgedSlot]);

    std::array<uint8_t, 0x500> fake_scene{};

    // Forward the original frame delta in standard mode.
    g_last_received_dt = 0.0f;
    call_update(fake_scene.data(), 0.1f);
    ARK_CHECK(g_last_received_dt > 0.099f && g_last_received_dt < 0.101f); // Unmodified dt in standard mode!

    int listener_hits = 0;
    uint64_t sub = svc.add_note_judged_listener([&](int, int, const GameplayTelemetry&) { ++listener_hits; });
    call_judge(&fake_scene, nullptr, GameplaySeams::kJudgeMaxPure, GameplaySeams::kEarlyLateNone);  // MAX PURE
    call_judge(&fake_scene, nullptr, GameplaySeams::kJudgePure,    GameplaySeams::kEarlyLateEarly); // PURE, early
    call_judge(&fake_scene, nullptr, GameplaySeams::kJudgeFar,     GameplaySeams::kEarlyLateLate);  // FAR, late
    call_judge(&fake_scene, nullptr, GameplaySeams::kJudgeLost,    GameplaySeams::kEarlyLateNone);  // LOST
    auto st = svc.telemetry();
    ARK_CHECK(st.max_pure_count == 1 && st.pure_count == 2 && st.far_count == 1 && st.lost_count == 1);
    ARK_CHECK(st.early_count == 1 && st.late_count == 1 && st.max_combo == 3 && st.current_combo == 0);
    ARK_CHECK(listener_hits == 4);
    svc.remove_note_judged_listener(sub);

    auto* delegate = fake_scene.data() + GameplaySeams::kGameModelDelegateOffset;
    const auto delegate_judge = reinterpret_cast<JudgeFn>(delegate_vtable[GameplaySeams::kModelDelegateNoteJudgedSlot]);
    using MissFn = void (*)(void*, void*);
    const auto delegate_miss = reinterpret_cast<MissFn>(delegate_vtable[GameplaySeams::kModelDelegateNoteMissedSlot]);
    const int original_calls = g_orig_judge_calls;
    delegate_judge(delegate, nullptr, GameplaySeams::kJudgeMaxPure, GameplaySeams::kEarlyLateNone);
    delegate_miss(delegate, nullptr);
    ARK_CHECK(svc.telemetry().max_pure_count == 2 && svc.telemetry().lost_count == 2);
    ARK_CHECK(g_orig_judge_calls == original_calls + 2);

    // Telemetry uses the same native frame delta in offline mode.
    svc.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    svc.reset_telemetry();
    call_update(fake_scene.data(), 1.0f);
    ARK_CHECK(g_last_received_dt == 1.0f && svc.telemetry().elapsed_ms == 1000.0);

    call_pause(fake_scene.data(), true, true);
    ARK_CHECK(g_last_pause_arg == true);
    ARK_CHECK(svc.telemetry().paused == true);

    svc.uninstall();
    ARK_CHECK(gs_vtable[GameplaySeams::kGameSceneUpdateSlot] == reinterpret_cast<void*>(&mock_gs_update));
    ARK_CHECK(delegate_vtable[GameplaySeams::kModelDelegateNoteJudgedSlot] == reinterpret_cast<void*>(&mock_gs_note_judged));
    ARK_CHECK(delegate_vtable[GameplaySeams::kModelDelegateNoteMissedSlot] == reinterpret_cast<void*>(&mock_gs_note_missed));
}

// -----------------------------------------------------------------------------
// Test 21: GameplayContext live offsets (time_ms, HP, score/combo/PURE/FAR/LOST, end_game)
// -----------------------------------------------------------------------------
void test_gameplay_context_live_offsets_hp_and_end_game() {
    using namespace ark::bindings;
    using namespace ark::runtime;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* ui_layer = ops_raw->alloc_node("UILayer");
    MockNode* track_layer = ops_raw->alloc_node("TrackLayer");
    MockNode* hp_bar = ops_raw->alloc_node("HPBar");
    hp_bar->pos = {1100.0f, 360.0f};

    CocosBridge bridge(std::move(ops));
    OnlineSyncIsolator iso;
    GameplayContext ctx(&bridge, &iso);

    // Construct memory-accurate replicas of GameScene, GameBackground, Game, GameTimeline, GameState
    void* gs_vtable[GameplaySeams::kGameSceneExpectedSlots]{};
    gs_vtable[GameplaySeams::kGameSceneFinishSlot] = reinterpret_cast<void*>(&mock_gs_finish);

    std::vector<uint8_t> fake_scene(0x500, 0);
    std::vector<uint8_t> fake_bg(0x300, 0);
    std::vector<uint8_t> fake_game(0x180, 0);
    std::vector<uint8_t> fake_timeline(0x60, 0);
    std::vector<uint8_t> fake_state(0x100, 0);

    auto put_ptr = [](std::vector<uint8_t>& buf, size_t off, void* p) {
        std::memcpy(buf.data() + off, &p, sizeof(p));
    };
    auto put_i32 = [](std::vector<uint8_t>& buf, size_t off, int32_t v) {
        std::memcpy(buf.data() + off, &v, sizeof(v));
    };
    auto put_f32 = [](std::vector<uint8_t>& buf, size_t off, float v) {
        std::memcpy(buf.data() + off, &v, sizeof(v));
    };

    put_ptr(fake_scene, 0, gs_vtable);
    put_ptr(fake_scene, GameplaySeams::kGameSceneTrackLayerOffset, track_layer);
    put_ptr(fake_scene, GameplaySeams::kGameSceneBackgroundLayerOffset, fake_bg.data());
    put_ptr(fake_scene, GameplaySeams::kGameSceneUILayerOffset, ui_layer);
    put_ptr(fake_scene, GameplaySeams::kGameSceneGameModelOffset, fake_game.data());
    put_ptr(fake_bg,    GameplaySeams::kBackgroundHpBarOffset, hp_bar);
    put_ptr(fake_game,  GameplaySeams::kGameTimelineOffset, fake_timeline.data());
    put_ptr(fake_game,  GameplaySeams::kGameStateOffset, fake_state.data());

    // Populate timeline (raw_audio = 45100ms, audio_offset = 100ms -> 45000ms)
    put_i32(fake_timeline, GameplaySeams::kTimelineRawAudioMsOffset, 45100);
    put_i32(fake_timeline, GameplaySeams::kTimelineAudioOffsetMsOffset, 100);
    fake_timeline[GameplaySeams::kTimelineUseOverrideOffset] = 0;

    // Populate live GameState
    put_i32(fake_state, GameplaySeams::kGameStateScoreOffset, 9876543);
    put_f32(fake_state, GameplaySeams::kGameStateHpOffset, 72.5f);
    put_i32(fake_state, GameplaySeams::kGameStateComboOffset, 321);
    put_i32(fake_state, GameplaySeams::kGameStateMaxPureOffset, 300);
    put_i32(fake_state, GameplaySeams::kGameStatePureOffset, 315);
    put_i32(fake_state, GameplaySeams::kGameStateFarOffset, 6);
    put_i32(fake_state, GameplaySeams::kGameStateLostOffset, 2);

    ctx.attach_game_scene(fake_scene.data(), "sayonarahatsukoi");
    ARK_CHECK(ctx.is_active());

    // 1. Read-only telemetry works accurately in STANDARD mode
    auto st = ctx.read_state();
    ARK_CHECK(st.active);
    ARK_CHECK(st.time_ms == 45000);
    ARK_CHECK(st.score == 9876543);
    ARK_CHECK(st.hp > 72.4f && st.hp < 72.6f);
    ARK_CHECK(st.combo == 321);
    ARK_CHECK(st.max_pure == 300 && st.pure == 315 && st.far == 6 && st.lost == 2);
    ARK_CHECK(!st.paused && !st.finished);

    // Pre-roll negative audio formula check (`raw <= 0` subtracts 3000ms)
    put_i32(fake_timeline, GameplaySeams::kTimelineRawAudioMsOffset, 0);
    ARK_CHECK(ctx.current_time_ms() == -3100);
    // Override timeline branch check
    fake_timeline[GameplaySeams::kTimelineUseOverrideOffset] = 1;
    put_i32(fake_timeline, GameplaySeams::kTimelineOverrideMsOffset, 12300);
    ARK_CHECK(ctx.current_time_ms() == 12200);

    // 2. Managed handles resolve UILayer, HPBar, and TrackLayer cleanly
    ArkNodeHandle h_ui = ctx.ui_layer_handle();
    ArkNodeHandle h_hp = ctx.hp_bar_handle();
    ArkNodeHandle h_tr = ctx.track_layer_handle();
    ARK_CHECK(bridge.is_valid(h_ui) && bridge.is_valid(h_hp) && bridge.is_valid(h_tr));
    auto hp_pos = bridge.get_position(h_hp);
    ARK_CHECK(hp_pos.has_value() && hp_pos->x > 1099.0f && hp_pos->y > 359.0f);

    // 3. STANDARD mode blocks mutating calls (set_hp, end_game)
    ctx.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    g_mock_finish_calls = 0;
    ARK_CHECK(!ctx.set_hp(10.0f));
    ARK_CHECK(!ctx.end_game(true));
    ARK_CHECK(g_mock_finish_calls == 0);
    ARK_CHECK(!iso.is_session_modified());

    // 4. OFFLINE sandbox allows set_hp / add_hp / end_game, clamps values, prevents double-finish,
    //    and automatically marks OnlineSyncIsolator!
    ctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(ctx.set_hp(145.0f));
    ARK_CHECK(ctx.current_hp() == 100.0f);
    ARK_CHECK(ctx.add_hp(-65.0f));
    ARK_CHECK(ctx.current_hp() > 34.9f && ctx.current_hp() < 35.1f);
    ARK_CHECK(iso.is_session_modified());

    ARK_CHECK(ctx.end_game(true));
    ARK_CHECK(g_mock_finish_calls == 1 && g_mock_finish_lost == true);
    ARK_CHECK(ctx.read_state().finished == true);
    // Second end_game MUST be ignored safely (no double-finish crash!)
    ARK_CHECK(!ctx.end_game(true));
    ARK_CHECK(g_mock_finish_calls == 1);

    ctx.detach_game_scene(fake_scene.data());
    bridge.cleanup_scene(fake_scene.data());
    ARK_CHECK(!ctx.is_active());
    ARK_CHECK(!bridge.is_valid(h_hp));
}

// -----------------------------------------------------------------------------
// Test 32 (M1.1): Precision delta_ms, LogicNote/NotePosition reading & UR stats
// -----------------------------------------------------------------------------
void test_precision_telemetry_and_logic_note_delta_ms() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    void* gs_vtable[GameplaySeams::kGameSceneExpectedSlots]{};
    gs_vtable[GameplaySeams::kGameSceneUpdateSlot]     = reinterpret_cast<void*>(&mock_gs_update);
    gs_vtable[GameplaySeams::kGameSceneSetPausedSlot]  = reinterpret_cast<void*>(&mock_gs_set_paused);
    gs_vtable[GameplaySeams::kGameSceneNoteJudgedSlot] = reinterpret_cast<void*>(&mock_gs_note_judged);

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    GameplayTelemetryService svc(resolver, hook_reg);

    constexpr uintptr_t kFakeTapVt    = 0x10001000ull;
    constexpr uintptr_t kFakeHoldVt   = 0x10002000ull;
    constexpr uintptr_t kFakeArcVt    = 0x10003000ull;
    constexpr uintptr_t kFakeArcTapVt = 0x10004000ull;
    svc.set_note_vtables(kFakeTapVt, kFakeHoldVt, kFakeArcVt, kFakeArcTapVt, 0);

    ARK_CHECK(svc.install_on_vtable(gs_vtable, GameplaySeams::kGameSceneExpectedSlots, ARK_SANDBOX_STANDARD));
    svc.reset_telemetry();

    // Build memory-accurate synthetic GameScene -> Game -> GameTimeline + LogicNote -> NotePosition
    std::vector<uint8_t> fake_scene(0x500, 0);
    std::vector<uint8_t> fake_game(0x180, 0);
    std::vector<uint8_t> fake_tl(0x60, 0);
    std::vector<uint8_t> fake_note(0x80, 0);
    std::vector<uint8_t> fake_pos(0x20, 0);

    auto put_u8 = [](std::vector<uint8_t>& b, size_t off, uint8_t v) { std::memcpy(b.data() + off, &v, 1); };
    auto put_i32 = [](std::vector<uint8_t>& b, size_t off, int32_t v) { std::memcpy(b.data() + off, &v, 4); };
    auto put_f32 = [](std::vector<uint8_t>& b, size_t off, float v) { std::memcpy(b.data() + off, &v, 4); };
    auto put_u64 = [](std::vector<uint8_t>& b, size_t off, uint64_t v) { std::memcpy(b.data() + off, &v, 8); };
    auto put_ptr = [](std::vector<uint8_t>& b, size_t off, void* p) { std::memcpy(b.data() + off, &p, sizeof(p)); };

    put_ptr(fake_scene, GameplaySeams::kGameSceneGameModelOffset, fake_game.data());
    put_ptr(fake_game, GameplaySeams::kGameTimelineOffset, fake_tl.data());
    put_u8(fake_tl, GameplaySeams::kTimelineUseOverrideOffset, 0);
    put_i32(fake_tl, GameplaySeams::kTimelineAudioOffsetMsOffset, 10);

    std::vector<NoteJudgedEvent> events;
    uint64_t sub = svc.add_note_judged_detail_listener(
        [&](const NoteJudgedEvent& ev, const GameplayTelemetry&) { events.push_back(ev); });

    using JudgeFn = void (*)(void*, void*, int, int);
    auto call_judge = reinterpret_cast<JudgeFn>(gs_vtable[GameplaySeams::kGameSceneNoteJudgedSlot]);

    // 1. Tap note at 1000ms, hit at raw 990ms - offset 10ms = 980ms -> delta = -20ms (EARLY PURE)
    put_u64(fake_note, 0, kFakeTapVt);
    put_i32(fake_note, GameplaySeams::kLogicNoteTimingGroupOffset, 2);
    put_i32(fake_note, GameplaySeams::kLogicNoteStartTimeMsOffset, 1000);
    put_i32(fake_note, GameplaySeams::kLogicNoteEndTimeMsOffset, 1000);
    put_i32(fake_note, GameplaySeams::kLogicNoteIdOffset, 42);
    put_ptr(fake_note, GameplaySeams::kLogicNoteStartPosOffset, fake_pos.data());
    put_f32(fake_pos, GameplaySeams::kNotePosXOffset, 0.0f);
    put_f32(fake_pos, GameplaySeams::kNotePosYOffset, 0.0f);
    put_f32(fake_pos, GameplaySeams::kNotePosLaneOffset, 3.0f);
    put_i32(fake_tl, GameplaySeams::kTimelineRawAudioMsOffset, 990);
    call_judge(fake_scene.data(), fake_note.data(), GameplaySeams::kJudgePure, GameplaySeams::kEarlyLateEarly);

    // 2. ArcTap note at 2000ms, hit at 2040ms (raw 2050 - 10) -> delta = +40ms (LATE PURE)
    put_u64(fake_note, 0, kFakeArcTapVt);
    put_i32(fake_note, GameplaySeams::kLogicNoteStartTimeMsOffset, 2000);
    put_i32(fake_note, GameplaySeams::kLogicNoteEndTimeMsOffset, 2000);
    put_f32(fake_pos, GameplaySeams::kNotePosXOffset, 0.75f);
    put_f32(fake_pos, GameplaySeams::kNotePosYOffset, 1.0f);
    put_f32(fake_pos, GameplaySeams::kNotePosLaneOffset, -100.0f);
    put_i32(fake_tl, GameplaySeams::kTimelineRawAudioMsOffset, 2050);
    call_judge(fake_scene.data(), fake_note.data(), GameplaySeams::kJudgePure, GameplaySeams::kEarlyLateLate);

    // 3. Hold note tick (start=3000, end=4000) -> has_timing_delta MUST be false (doesn't pollute UR!)
    put_u64(fake_note, 0, kFakeHoldVt);
    put_i32(fake_note, GameplaySeams::kLogicNoteStartTimeMsOffset, 3000);
    put_i32(fake_note, GameplaySeams::kLogicNoteEndTimeMsOffset, 4000);
    put_i32(fake_tl, GameplaySeams::kTimelineRawAudioMsOffset, 3500);
    call_judge(fake_scene.data(), fake_note.data(), GameplaySeams::kJudgeMaxPure, GameplaySeams::kEarlyLateNone);

    ARK_CHECK(events.size() == 3);
    ARK_CHECK(events[0].note_kind == NoteKind::Tap);
    ARK_CHECK(events[0].note_id == 42 && events[0].timing_group == 2);
    ARK_CHECK(events[0].has_timing_delta && events[0].delta_ms == -20);
    ARK_CHECK(events[0].lane > 2.9f && events[0].lane < 3.1f);

    ARK_CHECK(events[1].note_kind == NoteKind::ArcTap);
    ARK_CHECK(events[1].has_timing_delta && events[1].delta_ms == 40);
    ARK_CHECK(events[1].x > 0.74f && events[1].y > 0.99f && events[1].lane < -99.0f);

    ARK_CHECK(events[2].note_kind == NoteKind::Hold);
    ARK_CHECK(!events[2].has_timing_delta);

    // Mean of {-20, +40} = +10.0ms; population stddev = 30.0ms -> UR = 300.0!
    const auto st = svc.telemetry();
    ARK_CHECK(st.timed_hit_count == 2);
    ARK_CHECK(st.last_delta_ms == 40);
    ARK_CHECK(st.mean_delta_ms > 9.9 && st.mean_delta_ms < 10.1);
    ARK_CHECK(st.unstable_rate > 299.5 && st.unstable_rate < 300.5);
    ARK_CHECK(st.max_pure_count == 1 && st.pure_count == 3 && st.early_count == 1 && st.late_count == 1);

    svc.remove_note_judged_listener(sub);
    svc.uninstall();

    // Verify DrawNode::create (0x0B2FC08) 16-byte signature against clean libcocos2dcpp.so if present
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image bin;
        ARK_CHECK(bin.load(so_path));
        SignatureResolver sig(bin);
        auto dn_addr = sig.verify_entry(CocosFactorySignatures::kDrawNodeCreate);
        ARK_CHECK(dn_addr.has_value());
        ARK_CHECK(*dn_addr == bin.base_address() + 0x0B2FC08);
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_gameplay:draw_node_create_sig");
    }
}

// -----------------------------------------------------------------------------
// Test 41 (M2.2): Bidirectional Seek/Rewind, Freeze, Blank Sandbox & Side/Meta
// -----------------------------------------------------------------------------
int g_m22_finish_calls = 0;
int g_m22_quit_calls = 0;
bool g_m22_reject_nonforced_pause = false;
void mock_m22_game_finish(void*, bool) {
    ++g_m22_finish_calls;
}
bool mock_m22_game_quit(void*, bool) {
    ++g_m22_quit_calls;
    return true;
}

void mock_m22_game_pause(void* scene, bool paused, bool force) {
    if (paused && !force && g_m22_reject_nonforced_pause) return;
    using G = ark::bindings::GameplaySeams;
    auto* scene_bytes = static_cast<uint8_t*>(scene);
    uint8_t* game = nullptr;
    std::memcpy(&game, scene_bytes + G::kGameSceneGameModelOffset, sizeof(game));
    scene_bytes[G::kGameSceneIsPausedOffset] = paused;
    game[G::kGameIsPausedOffset] = paused;
}

void test_seek_rewind_freeze_blank_sandbox_and_side_meta_switch() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();

    MockNode* track_layer = ops_raw->alloc_node("TrackLayer");
    MockNode* track_base  = ops_raw->alloc_node("TrackBase");
    track_base->texture   = "img/track.png";
    ops_raw->add_child(track_layer, track_base, 0);

    MockNode* bg_layer = ops_raw->alloc_node("BackgroundLayer");
    MockNode* bg_img   = ops_raw->alloc_node("BackgroundImage");
    bg_img->texture    = "img/bg/1080/base_light.jpg";
    ops_raw->add_child(bg_layer, bg_img, 0);

    MockNode* ui_layer  = ops_raw->alloc_node("UILayer");
    MockNode* title_lbl = ops_raw->alloc_node("titleLabel-fullnolocalize");
    MockNode* art_lbl   = ops_raw->alloc_node("artistLabel-fullnolocalize");
    MockNode* diff_lbl  = ops_raw->alloc_node("difficultyLabel-fullnolocalize");
    MockNode* jacket    = ops_raw->alloc_node("jacketImage");
    ops_raw->add_child(ui_layer, title_lbl, 1);
    ops_raw->add_child(ui_layer, art_lbl, 1);
    ops_raw->add_child(ui_layer, diff_lbl, 1);
    ops_raw->add_child(ui_layer, jacket, 1);

    std::vector<uint8_t> scene_buf(0x500, 0);
    std::vector<uint8_t> game_buf(0x180, 0);
    std::vector<uint8_t> tl_buf(0x60, 0);
    std::vector<uint8_t> gs_buf(0x100, 0);

    auto put_u8  = [](std::vector<uint8_t>& b, size_t off, uint8_t v)  { std::memcpy(b.data() + off, &v, 1); };
    auto put_i32 = [](std::vector<uint8_t>& b, size_t off, int32_t v)  { std::memcpy(b.data() + off, &v, 4); };
    auto put_f32 = [](std::vector<uint8_t>& b, size_t off, float v)    { std::memcpy(b.data() + off, &v, 4); };
    auto put_ptr = [](std::vector<uint8_t>& b, size_t off, void* p)    { std::memcpy(b.data() + off, &p, sizeof(p)); };
    auto get_u8  = [](const std::vector<uint8_t>& b, size_t off) -> uint8_t { return b[off]; };
    auto get_i32 = [](const std::vector<uint8_t>& b, size_t off) -> int32_t { int32_t v=0; std::memcpy(&v, b.data()+off, 4); return v; };

    put_ptr(scene_buf, GameplaySeams::kGameSceneTrackLayerOffset, track_layer);
    put_ptr(scene_buf, GameplaySeams::kGameSceneBackgroundLayerOffset, bg_layer);
    put_ptr(scene_buf, GameplaySeams::kGameSceneUILayerOffset, ui_layer);
    put_ptr(scene_buf, GameplaySeams::kGameSceneGameModelOffset, game_buf.data());
    put_ptr(game_buf, GameplaySeams::kGameTimelineOffset, tl_buf.data());
    put_ptr(game_buf, GameplaySeams::kGameStateOffset, gs_buf.data());

    put_i32(tl_buf, GameplaySeams::kTimelineAudioOffsetMsOffset, 20);
    put_i32(tl_buf, GameplaySeams::kTimelineAudioStartChartMsOffset, -20);
    put_u8(tl_buf, GameplaySeams::kTimelineAudioStartedOffset, 1);
    put_i32(tl_buf, GameplaySeams::kTimelineRawAudioMsOffset, 5020); // cur_ms = 5000
    put_i32(gs_buf, GameplaySeams::kGameStateScoreOffset, 4200000);
    put_f32(gs_buf, GameplaySeams::kGameStateHpOffset, 62.5f);
    put_i32(gs_buf, GameplaySeams::kGameStateComboOffset, 150);

    // 2 notes: note1 at 1000ms (already hit), note2 at 3000ms (already hit & hidden RenderNote)
    std::vector<uint8_t> n1(0x100, 0), rn1(0x300, 0);
    std::vector<uint8_t> n2(0x100, 0), rn2(0x300, 0);
    put_i32(n1, GameplaySeams::kLogicNoteStartTimeMsOffset, 1000);
    put_i32(n1, GameplaySeams::kLogicNoteEndTimeMsOffset, 1000);
    put_u8(n1, GameplaySeams::kLogicNoteJudgedFlagOffset, 1);
    put_i32(n1, GameplaySeams::kLogicNoteJudgeResultOffset, 0);
    put_ptr(n1, GameplaySeams::kLogicNoteRenderNoteOffset, rn1.data());
    put_u8(rn1, CocosNodeOffsets::kVisible, 0);

    put_i32(n2, GameplaySeams::kLogicNoteStartTimeMsOffset, 3000);
    put_i32(n2, GameplaySeams::kLogicNoteEndTimeMsOffset, 3000);
    put_u8(n2, GameplaySeams::kLogicNoteJudgedFlagOffset, 1);
    put_u8(n2, GameplaySeams::kLogicNoteMissedFlagOffset, 1);
    put_i32(n2, GameplaySeams::kLogicNoteJudgeResultOffset, 3);
    put_ptr(n2, GameplaySeams::kLogicNoteRenderNoteOffset, rn2.data());
    put_u8(rn2, CocosNodeOffsets::kVisible, 0);

    std::vector<void*> notes_vec = {n1.data(), n2.data()};
    put_ptr(game_buf, GameplaySeams::kGameNotesVectorBeginOffset, notes_vec.data());
    put_ptr(game_buf, GameplaySeams::kGameNotesVectorEndOffset, notes_vec.data() + notes_vec.size());

    void* gs_vt[GameplaySeams::kGameSceneExpectedSlots]{};
    gs_vt[GameplaySeams::kGameSceneUpdateSlot]     = reinterpret_cast<void*>(&mock_gs_update);
    gs_vt[GameplaySeams::kGameSceneSetPausedSlot]  = reinterpret_cast<void*>(&mock_m22_game_pause);
    gs_vt[GameplaySeams::kGameSceneQuitRequestedSlot] = reinterpret_cast<void*>(&mock_m22_game_quit);
    gs_vt[GameplaySeams::kGameSceneNoteJudgedSlot] = reinterpret_cast<void*>(&mock_gs_note_judged);
    gs_vt[GameplaySeams::kGameSceneFinishSlot]     = reinterpret_cast<void*>(&mock_m22_game_finish);
    put_ptr(scene_buf, 0, gs_vt);

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    GameplayTelemetryService practice(resolver, hook_reg);
    ARK_CHECK(practice.install_on_vtable(gs_vt, GameplaySeams::kGameSceneExpectedSlots, ARK_SANDBOX_STANDARD));

    CocosBridge bridge(std::move(ops));
    (void)bridge.register_scene_root(scene_buf.data(), "GameScene");
    OnlineSyncIsolator isolator;
    MockFmodChannel channel{};
    channel.pos_ms = 5020;
    std::vector<uint8_t> provider(0x100, 0);
    std::vector<uint8_t> channels(FmodProviderBgmAbi::kChannelRecordSize, 0);
    put_ptr(channels, FmodProviderBgmAbi::kChannelInRecord, &channel);
    put_ptr(provider, FmodProviderBgmAbi::kChannelVector, channels.data());
    put_ptr(provider, FmodProviderBgmAbi::kChannelVector + sizeof(void*), channels.data() + channels.size());
    AudioProviderApiTable provider_api{};
    provider_api.set_bgm_position = [](void* self, int target, int index) {
        uint8_t* records = nullptr;
        std::memcpy(&records, static_cast<uint8_t*>(self) + FmodProviderBgmAbi::kChannelVector, sizeof(records));
        MockFmodChannel* ch = nullptr;
        std::memcpy(&ch, records + static_cast<size_t>(index) * FmodProviderBgmAbi::kChannelRecordSize +
                            FmodProviderBgmAbi::kChannelInRecord, sizeof(ch));
        if (!ch->reject_seek) ch->pos_ms = static_cast<uint32_t>(target);
    };
    FmodAudioService audio;
    audio.bind_api_table(make_mock_fmod_api());
    audio.bind_provider_table(provider_api, true);
    audio.set_provider_override(provider.data());
    GameplayContext gctx(&bridge, &isolator);
    gctx.bind_auxiliary_services(&audio, &practice);
    gctx.attach_game_scene(scene_buf.data(), "custom_editor_song");

    // 1. Standard mode MUST refuse seek, freeze, finish suppress & blank sandbox!
    ARK_CHECK(!gctx.seek_to_ms(2000, true, false));
    ARK_CHECK(!gctx.set_time_frozen(true, 1000));
    ARK_CHECK(!gctx.set_finish_suppressed(true));
    ARK_CHECK(!gctx.set_blank_sandbox_mode(true));

    // 2. Enable offline sandbox -> test all M2.2 Lua SDK controls!
    gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    practice.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    ARK_CHECK(!gctx.seek_to_ms(-21));
    ARK_CHECK(!gctx.seek_to_ms(static_cast<int32_t>(channel.length_ms)));
    channel.reject_seek = true;
    ARK_CHECK(!gctx.seek_to_ms(2000, true, true));
    ARK_CHECK(!gctx.set_time_frozen(true, 2000));
    ARK_CHECK(!gctx.read_state().paused && !gctx.is_time_frozen());
    ARK_CHECK(gctx.current_time_ms() == 5000 && gctx.read_state().score == 4200000);
    ARK_CHECK(get_u8(n2, GameplaySeams::kLogicNoteJudgedFlagOffset) == 1);
    ARK_CHECK(!isolator.is_session_modified());
    channel.reject_seek = false;

    ConsoleLogger logger;
    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.gameplay = &gctx;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(sb));

    g_m22_finish_calls = 0;
    std::string err;
    ARK_CHECK(lua.execute_script("demo.editor_preview", 50, R"LUA(
        -- Rewind to 2000ms with reset_notes=true, reset_score=true
        assert(ark.game.seek(2000, true, true) == true)
        assert(ark.game.seek(4294969296, true, true) == false)
        assert(ark.game.get_time_ms() == 2000)
        local st = ark.game.get_state()
        assert(st.score == 0 and st.combo == 0 and st.hp == 100)

        -- Freeze timeline at 4200ms
        assert(ark.game.set_time_frozen(true, 4200) == true)
        assert(ark.game.is_time_frozen() == true)
        assert(ark.game.get_time_ms() == 4200)
        assert(ark.game.set_time_frozen(false, 4200) == true)
        assert(ark.game.is_time_frozen() == false)

        -- Suppress GameScene::finish
        assert(ark.game.set_finish_suppressed(true) == true)
        assert(ark.game.is_finish_suppressed() == true)

        -- Hot-switch Side (1=Conflict, 2=Colorless) & custom BG + HUD Metadata!
        assert(ark.game.set_side(1, nil, "mod_assets/conflict.jpg") == true)
        assert(ark.game.set_metadata("Testify", "void (Mournfinale)", "BYD 12", "songs/testify/base.jpg") == true)
        assert(ark.GameScene.Chart.song_id == "custom_editor_song")
        assert(ark.GameScene.chart.song_id == "custom_editor_song")
        assert(ark.GameScene.HUD.artist == "void (Mournfinale)")
        assert(ark.GameScene.HUD.Artist == "void (Mournfinale)")
        ark.GameScene.HUD.artist = "Editor artist"
        assert(ark.GameScene.HUD.artist == "Editor artist")
        ark.GameScene.HUD.jacket = "mod_assets/editor_jacket.jpg"
        assert(ark.GameScene.HUD.jacket == "mod_assets/editor_jacket.jpg")
        assert(not pcall(function() ark.GameScene.Chart.artist = "blocked" end))
        assert(not pcall(function() ark.GameScene.Chart.jacket = "blocked.jpg" end))
        assert(not pcall(function() ark.GameScene.Chart.bpm_base = 280 end))
    )LUA", &err));

    // Verify note1 (1000ms < 2000ms) stayed judged, while note2 (3000ms >= 2000ms) was atomically reset & made visible!
    ARK_CHECK(get_u8(n1, GameplaySeams::kLogicNoteJudgedFlagOffset) == 1);
    ARK_CHECK(get_u8(n2, GameplaySeams::kLogicNoteJudgedFlagOffset) == 0);
    ARK_CHECK(get_u8(n2, GameplaySeams::kLogicNoteMissedFlagOffset) == 0);
    ARK_CHECK(get_i32(n2, GameplaySeams::kLogicNoteJudgeResultOffset) == -1);
    ARK_CHECK(get_u8(rn2, CocosNodeOffsets::kVisible) == 1);
    ARK_CHECK(channel.pos_ms == 4220);
    ARK_CHECK(get_u8(tl_buf, GameplaySeams::kTimelineAudioStartedOffset) == 1);
    ARK_CHECK(isolator.should_block_online_submit());

    // Verify Side & Metadata live mutations!
    ARK_CHECK(track_base->texture == "img/track_dark.png");
    ARK_CHECK(bg_img->texture == "mod_assets/conflict.jpg");
    ARK_CHECK(title_lbl->text == "Testify");
    ARK_CHECK(art_lbl->text == "Editor artist");
    ARK_CHECK(diff_lbl->text == "BYD 12");
    ARK_CHECK(jacket->texture == "mod_assets/editor_jacket.jpg");

    // Verify finish suppression intercepts slot[168], then releasing allows it through!
    using FinishFn = void (*)(void*, bool);
    auto call_finish = reinterpret_cast<FinishFn>(gs_vt[GameplaySeams::kGameSceneFinishSlot]);
    call_finish(scene_buf.data(), false);
    ARK_CHECK(g_m22_finish_calls == 0);
    ARK_CHECK(!gctx.end_game(false));
    std::vector<uint8_t> other_scene(0x500, 0);
    call_finish(other_scene.data(), false);
    ARK_CHECK(g_m22_finish_calls == 1);

    // Blank preview holds the current chart time and preserves prior visibility and finish state.
    ARK_CHECK(lua.execute_script("demo.editor_blank", 50, R"(
        assert(ark.game.set_blank_sandbox(true) == true)
        assert(ark.game.is_blank_sandbox() == true)
        assert(ark.game.is_time_frozen() == true)
        assert(ark.game.get_time_ms() == 4200)
        assert(ark.game.seek(1000) == false)
        assert(ark.game.set_time_frozen(false) == false)
        assert(ark.game.set_side(2) == true)
        assert(ark.game.set_background("img/bg/custom_editor.jpg") == true)
    )", &err));
    ARK_CHECK(get_u8(rn2, CocosNodeOffsets::kVisible) == 0);
    ARK_CHECK(track_base->texture == "img/track_colorless.png");
    ARK_CHECK(bg_img->texture == "img/bg/custom_editor.jpg");

    ARK_CHECK(gctx.set_blank_sandbox_mode(false));
    ARK_CHECK(get_u8(rn1, CocosNodeOffsets::kVisible) == 0);
    ARK_CHECK(get_u8(rn2, CocosNodeOffsets::kVisible) == 1);
    ARK_CHECK(gctx.is_finish_suppressed());
    ARK_CHECK(gctx.set_finish_suppressed(false));
    ARK_CHECK(!gctx.is_finish_suppressed());
    ARK_CHECK(gctx.end_game(false));
    ARK_CHECK(g_m22_finish_calls == 2);

    ARK_CHECK(practice.request_pause_for_scene(scene_buf.data(), true, true));
    ARK_CHECK(gctx.set_time_frozen(true));
    ARK_CHECK(gctx.set_time_frozen(false));
    ARK_CHECK(gctx.read_state().paused);
    ARK_CHECK(practice.request_pause_for_scene(scene_buf.data(), false, false));

    put_u8(tl_buf, GameplaySeams::kTimelineUseOverrideOffset, 1);
    put_i32(tl_buf, GameplaySeams::kTimelineOverrideMsOffset, 4220);
    put_i32(tl_buf, GameplaySeams::kTimelineStartMonoMsOffset, 123456);
    ARK_CHECK(gctx.seek_to_ms(6000, false, false));
    ARK_CHECK(gctx.current_time_ms() == 6000 && channel.pos_ms == 6020);
    ARK_CHECK(get_u8(tl_buf, GameplaySeams::kTimelineUseOverrideOffset) == 1);
    ARK_CHECK(gctx.set_blank_sandbox_mode(true));
    gctx.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    ARK_CHECK(!gctx.is_blank_sandbox_mode() && !gctx.is_time_frozen());
    ARK_CHECK(!gctx.is_finish_suppressed() && !gctx.read_state().paused);
    ARK_CHECK(isolator.should_block_online_submit());

    // Regression (Tier-3 ARM64): LogicChart::m_allNotes (+0x20) must supply notes when
    // GameModel::m_activeNotes (+0xA0) is empty, and set_time_frozen(true) must retry with
    // force=true when PauseLayer::pause(force=false) rejects re-pausing during unpause fade-out.
    {
        gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        practice.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        std::vector<uint8_t> cam_ctrl_buf(0x300, 0);
        std::vector<uint8_t> track_buf(GameplaySeams::kTrackLayerSizeBytes, 0);
        put_ptr(track_buf, GameplaySeams::kTrackLayerCameraOffset, cam_ctrl_buf.data());
        put_ptr(scene_buf, GameplaySeams::kGameSceneTrackLayerOffset, track_buf.data());
        put_ptr(game_buf, GameplaySeams::kGameCameraControllerOffset, cam_ctrl_buf.data());
        std::vector<uint8_t> chart_buf(0x140, 0);
        put_ptr(chart_buf, GameplaySeams::kLogicChartAllNotesBeginOffset, notes_vec.data());
        put_ptr(chart_buf, GameplaySeams::kLogicChartAllNotesEndOffset, notes_vec.data() + notes_vec.size());
        put_ptr(game_buf, GameplaySeams::kGameLogicChartOffset, chart_buf.data());
        put_ptr(game_buf, GameplaySeams::kGameNotesVectorBeginOffset, nullptr);
        put_ptr(game_buf, GameplaySeams::kGameNotesVectorEndOffset, nullptr);

        const auto queried = gctx.query_active_notes(6000, 6000, true, false);
        ARK_CHECK(queried.size() == 2);
        put_ptr(scene_buf, GameplaySeams::kGameSceneTrackLayerOffset, track_layer);

        g_m22_reject_nonforced_pause = true;
        ARK_CHECK(gctx.set_time_frozen(true));
        ARK_CHECK(gctx.is_time_frozen() && get_u8(scene_buf, GameplaySeams::kGameSceneIsPausedOffset) == 1);
        ARK_CHECK(gctx.set_time_frozen(false));
        ARK_CHECK(!gctx.is_time_frozen() && get_u8(scene_buf, GameplaySeams::kGameSceneIsPausedOffset) == 0);
        g_m22_reject_nonforced_pause = false;

        // Blank sandbox MUST NOT pause GameScene (no PauseOverlay), freezes GameModel/Timeline silently,
        // and supports direct exit_sandbox() via GameScene::quitRequested!
        g_m22_quit_calls = 0;
        ARK_CHECK(gctx.set_blank_sandbox_mode(true));
        ARK_CHECK(gctx.is_blank_sandbox_mode() && gctx.is_time_frozen());
        ARK_CHECK(get_u8(scene_buf, GameplaySeams::kGameSceneIsPausedOffset) == 0);
        ARK_CHECK(get_u8(game_buf, GameplaySeams::kGameIsPausedOffset) == 1);
        ARK_CHECK(get_u8(tl_buf, GameplayTimelineOffsets::kClockFrozenOffset) == 1);
        ARK_CHECK(get_u8(rn2, CocosNodeOffsets::kVisible) == 0);
        ARK_CHECK(gctx.exit_sandbox());
        ARK_CHECK(g_m22_quit_calls == 1);
        ARK_CHECK(gctx.set_blank_sandbox_mode(false));
        ARK_CHECK(get_u8(game_buf, GameplaySeams::kGameIsPausedOffset) == 0);
        ARK_CHECK(get_u8(tl_buf, GameplayTimelineOffsets::kClockFrozenOffset) == 0);
        ARK_CHECK(get_u8(rn2, CocosNodeOffsets::kVisible) == 1);
        put_ptr(game_buf, GameplaySeams::kGameLogicChartOffset, nullptr);
        put_ptr(game_buf, GameplaySeams::kGameCameraControllerOffset, nullptr);
    }

    auto verified = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    verified->verified_layout = true;
    verified->gameplay.game_scene_no_fail_offset = GameplaySeams::kGameSceneNoFailOffset;
    gctx.set_bindings(verified);
    gctx.mark_gameplay_entered(scene_buf.data());
    gctx.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    ARK_CHECK(!gctx.set_no_fail(true) && !gctx.quit_to_song_select());
    gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(gctx.set_no_fail(true) && gctx.is_no_fail());
    ARK_CHECK(get_u8(scene_buf, GameplaySeams::kGameSceneNoFailOffset) == 1);
    ARK_CHECK(gctx.set_no_fail(false) && !gctx.is_no_fail());
    ARK_CHECK(get_u8(scene_buf, GameplaySeams::kGameSceneNoFailOffset) == 0);
    g_m22_quit_calls = 0;
    ARK_CHECK(gctx.quit_to_song_select() && g_m22_quit_calls == 1 && isolator.is_session_modified());

    // Verify native node identities and both texture entry signatures against the baseline.
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image bin;
        ARK_CHECK(bin.load(so_path));
        RttiResolver rtti(bin);
        ARK_CHECK(rtti.build_index() > 0);
        ARK_CHECK(rtti.find_class(CoreTargetNames::kTrackBase) != nullptr);
        ARK_CHECK(rtti.find_class(CoreTargetNames::kBackgroundImage) != nullptr);
        const auto* sprite = rtti.find_class("N7cocos2d6SpriteE");
        ARK_CHECK(sprite && sprite->vfunc_count() > 163);
        ARK_CHECK(rtti.find_class("N7cocos2d2ui9ImageViewE") != nullptr);
        SignatureResolver sig(bin);
        ARK_CHECK(sig.verify_entry(CocosFactorySignatures::kSpriteSetTexture) == sprite->vfuncs[163]);
        ARK_CHECK(sig.verify_entry(CocosFactorySignatures::kImageViewLoadTexture).has_value());
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_gameplay:m2_2_sprite_texture_rtti");
    }

    gctx.detach_game_scene(scene_buf.data());
    practice.uninstall();
    bridge.cleanup_scene(scene_buf.data(), false);
}

// -----------------------------------------------------------------------------
// Test 44 (M2.2 Full Rewind): Camera/SceneControl/Hold/Arc/ScoreState + Spawn Sandbox & 2D Drag
// -----------------------------------------------------------------------------
void test_full_rewind_camera_scenecontrol_longnotes_score_and_spawn_sandbox() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    auto put_ptr = [](std::vector<uint8_t>& buf, size_t off, const void* p) {
        std::memcpy(buf.data() + off, &p, sizeof(p));
    };
    auto put_i32 = [](std::vector<uint8_t>& buf, size_t off, int32_t v) {
        std::memcpy(buf.data() + off, &v, sizeof(v));
    };
    auto put_f32 = [](std::vector<uint8_t>& buf, size_t off, float v) {
        std::memcpy(buf.data() + off, &v, sizeof(v));
    };
    auto put_u8 = [](std::vector<uint8_t>& buf, size_t off, uint8_t v) {
        buf[off] = v;
    };
    auto put_u64 = [](std::vector<uint8_t>& buf, size_t off, uint64_t v) {
        std::memcpy(buf.data() + off, &v, sizeof(v));
    };
    auto get_i32 = [](const std::vector<uint8_t>& buf, size_t off) {
        int32_t v = 0; std::memcpy(&v, buf.data() + off, sizeof(v)); return v;
    };
    auto get_f32 = [](const std::vector<uint8_t>& buf, size_t off) {
        float v = 0; std::memcpy(&v, buf.data() + off, sizeof(v)); return v;
    };
    auto get_u64 = [](const std::vector<uint8_t>& buf, size_t off) {
        uint64_t v = 0; std::memcpy(&v, buf.data() + off, sizeof(v)); return v;
    };

    auto ops = std::make_unique<MockNodeOps>();
    MockNodeOps* ops_raw = ops.get();
    MockNode* track_layer = ops_raw->alloc_node("TrackLayer");
    MockNode* track_base  = ops_raw->alloc_node("TrackBase");
    ops_raw->add_child(track_layer, track_base, 0);
    MockNode* bg_layer = ops_raw->alloc_node("BackgroundLayer");
    MockNode* bg_img   = ops_raw->alloc_node("BackgroundImage");
    ops_raw->add_child(bg_layer, bg_img, 0);
    MockNode* ui_layer  = ops_raw->alloc_node("UILayer");
    MockNode* title_lbl = ops_raw->alloc_node("titleLabel-fullnolocalize");
    MockNode* art_lbl   = ops_raw->alloc_node("artistLabel-fullnolocalize");
    MockNode* diff_lbl  = ops_raw->alloc_node("difficultyLabel-fullnolocalize");
    MockNode* jacket    = ops_raw->alloc_node("jacketImage");
    ops_raw->add_child(ui_layer, title_lbl, 1);
    ops_raw->add_child(ui_layer, art_lbl, 1);
    ops_raw->add_child(ui_layer, diff_lbl, 1);
    ops_raw->add_child(ui_layer, jacket, 1);

    constexpr uintptr_t kTapVt = 0x5101;
    constexpr uintptr_t kHoldVt = 0x5102;
    constexpr uintptr_t kArcVt = 0x5103;
    constexpr uintptr_t kCamEvVt = 0x5201;
    constexpr uintptr_t kScEvVt = 0x5202;
    constexpr uintptr_t kVisualHandlerVt = 0x5203;
    constexpr uintptr_t kScoreStateVt = 0x5204;

    std::vector<uint8_t> scene_buf(0x500, 0);
    std::vector<uint8_t> game_buf(0x180, 0);
    std::vector<uint8_t> chart_buf(0x100, 0);
    std::vector<uint8_t> tl_buf(0x60, 0);
    std::vector<uint8_t> ss_buf(0x120, 0);
    std::vector<uint8_t> vh_buf(0x2e0, 0);
    std::vector<uint8_t> cam_ctrl_buf(0x2e0, 0);
    std::vector<uint8_t> replay_q_obj(0x50, 0);

    // Visual handler & ScoreState vtables
    put_u64(vh_buf, 0, kVisualHandlerVt);
    put_ptr(vh_buf, GameplaySeams::kVisualHandlerGameModelOffset, game_buf.data());
    put_ptr(vh_buf, GameplaySeams::kVisualHandlerCameraCtrlOffset, cam_ctrl_buf.data());
    put_ptr(vh_buf, GameplaySeams::kVisualHandlerLogicChartOffset, chart_buf.data());
    put_i32(vh_buf, GameplaySeams::kVisualHandlerTrackAlphaOffset, 128);

    put_u64(ss_buf, 0, kScoreStateVt);
    put_i32(ss_buf, GameplaySeams::kGameStateMaxComboOffset, 321);
    put_i32(ss_buf, GameplaySeams::kGameStateScoreOffset, 7777777);
    put_i32(ss_buf, GameplaySeams::kGameStateScoreShadowOffset, 2592592);
    put_f32(ss_buf, GameplaySeams::kGameStateHpOffset, 55.0f);
    put_f32(ss_buf, GameplaySeams::kGameStateInitialHpOffset, 0.0f); // Normal gauge starts at 0.0
    put_i32(ss_buf, GameplaySeams::kGameStateComboOffset, 150);
    put_i32(ss_buf, GameplaySeams::kGameStateMaxPureOffset, 100);
    put_i32(ss_buf, GameplaySeams::kGameStatePureOffset, 140);
    put_i32(ss_buf, GameplaySeams::kGameStateFarOffset, 10);
    put_i32(ss_buf, GameplaySeams::kGameStateLostOffset, 2);
    put_i32(ss_buf, GameplaySeams::kGameStateMaxPureShadowOffset, 16);
    put_i32(ss_buf, GameplaySeams::kGameStatePureShadowOffset, 28);
    put_i32(ss_buf, GameplaySeams::kGameStateFarShadowOffset, 20);
    put_i32(ss_buf, GameplaySeams::kGameStateFarLateOffset, 4);
    put_i32(ss_buf, GameplaySeams::kGameStateFarEarlyOffset, 6);
    put_i32(ss_buf, GameplaySeams::kGameStatePureLateOffset, 19);
    put_i32(ss_buf, GameplaySeams::kGameStatePureEarlyOffset, 21);
    put_i32(ss_buf, GameplaySeams::kGameStatePartnerComboTrigOffset, 3);
    put_i32(ss_buf, GameplaySeams::kGameStateDeltaSumOffset, -450);
    put_i32(ss_buf, GameplaySeams::kGameStateTimedCountOffset, 95);

    // Timeline at 6000ms
    put_i32(tl_buf, GameplaySeams::kTimelineRawAudioMsOffset, 6020);
    put_i32(tl_buf, GameplaySeams::kTimelineAudioOffsetMsOffset, 20);
    put_i32(tl_buf, GameplaySeams::kTimelineAudioStartChartMsOffset, -20);
    put_u8(tl_buf, GameplaySeams::kTimelineAudioStartedOffset, 1);

    // Timing group attributes (groups 0 and 1)
    std::vector<uint8_t> tg0(0x10, 0), tg1(0x10, 0);
    tg1[GameplaySeams::kTimingGroupHiddenFlagOffset] = 1; // currently hidden
    std::vector<void*> tg_vec = {tg0.data(), tg1.data()};
    put_ptr(chart_buf, GameplaySeams::kLogicChartTimingGrpBeginOffset, tg_vec.data());
    put_ptr(chart_buf, GameplaySeams::kLogicChartTimingGrpEndOffset, tg_vec.data() + tg_vec.size());

    // LogicArcGroup (currently locked & holding)
    std::vector<uint8_t> arc_grp(0x40, 0);
    put_u8(arc_grp, GameplaySeams::kLogicArcGroupLockFlag0Offset, 1);
    put_u8(arc_grp, GameplaySeams::kLogicArcGroupLockFlag1Offset, 1);
    put_u8(arc_grp, GameplaySeams::kLogicArcGroupLockFlag2Offset, 1);
    put_i32(arc_grp, GameplaySeams::kLogicArcGroupLockExpireMsOffset, 6400);
    put_u8(arc_grp, GameplaySeams::kLogicArcGroupTouchedFrameOffset, 1);
    put_u8(arc_grp, GameplaySeams::kLogicArcGroupHoldingOffset, 1);
    put_i32(arc_grp, GameplaySeams::kLogicArcGroupHighlightTimerOff, 320);
    put_i32(arc_grp, GameplaySeams::kLogicArcGroupLastTouchMsOffset, 5990);
    std::vector<void*> ag_vec = {arc_grp.data()};
    put_ptr(chart_buf, GameplaySeams::kLogicChartArcGroupsBeginOffset, ag_vec.data());
    put_ptr(chart_buf, GameplaySeams::kLogicChartArcGroupsEndOffset, ag_vec.data() + ag_vec.size());

    // Replay timed visual queue [GameScene+0x380] with 3 entries at 1000, 3500, 5000ms (cursor currently 3)
    std::vector<uint8_t> rq_entries(3 * GameplaySeams::kReplayQueueEntryStride, 0);
    put_i32(rq_entries, 0 * GameplaySeams::kReplayQueueEntryStride, 1000);
    put_i32(rq_entries, 1 * GameplaySeams::kReplayQueueEntryStride, 3500);
    put_i32(rq_entries, 2 * GameplaySeams::kReplayQueueEntryStride, 5000);
    put_ptr(replay_q_obj, GameplaySeams::kReplayQueueVecBeginOffset, rq_entries.data());
    put_ptr(replay_q_obj, GameplaySeams::kReplayQueueVecEndOffset, rq_entries.data() + rq_entries.size());
    put_u64(replay_q_obj, GameplaySeams::kReplayQueueCursorOffset, 3);

    // Active touch entries [GameModel+0x120..0x128]
    std::vector<uint8_t> active_touches(2 * GameplaySeams::kGameActiveTouchStride, 0);
    active_touches[0 * GameplaySeams::kGameActiveTouchStride + GameplaySeams::kGameActiveTouchAliveOffset] = 1;
    active_touches[1 * GameplaySeams::kGameActiveTouchStride + GameplaySeams::kGameActiveTouchAliveOffset] = 1;
    put_ptr(game_buf, GameplaySeams::kGameActiveTouchesBeginOffset, active_touches.data());
    put_ptr(game_buf, GameplaySeams::kGameActiveTouchesEndOffset, active_touches.data() + active_touches.size());

    // Build LogicNotes: HoldNote (1500..4500ms with 3 JudgePoints), Camera events (1000ms & 4000ms),
    // SceneControl events (enwidenlanes@1200ms, enwidencamera@1200ms, hidegroup1@1500ms, hidegroup1_off@4200ms)
    std::vector<uint8_t> hold_note(0x100, 0);
    put_u64(hold_note, 0, kHoldVt);
    put_i32(hold_note, GameplaySeams::kLogicNoteStartTimeMsOffset, 1500);
    put_i32(hold_note, GameplaySeams::kLogicNoteEndTimeMsOffset, 4500);
    put_i32(hold_note, GameplaySeams::kLogicNoteTimingGroupIdxOffset, 1);
    put_u8(hold_note, GameplaySeams::kLogicNoteJudgedFlagOffset, 1);
    put_u8(hold_note, GameplaySeams::kLogicLongNoteHeldFlag0Offset, 1);
    put_u8(hold_note, GameplaySeams::kLogicLongNoteHeldFlag1Offset, 1);
    put_u8(hold_note, GameplaySeams::kLogicLongNoteTickedFlagOffset, 1);
    std::vector<uint8_t> hold_jps(3 * GameplaySeams::kLogicLongNoteJudgePtStride, 0);
    // ticks at 2000ms (<3000), 3000ms (>=3000), 4000ms (>=3000) — all previously judged=1
    int32_t jp_times[3] = {2000, 3000, 4000};
    for (int i = 0; i < 3; ++i) {
        const size_t base = static_cast<size_t>(i) * GameplaySeams::kLogicLongNoteJudgePtStride;
        put_i32(hold_jps, base + GameplaySeams::kLogicLongNoteJudgePtTimeOff, jp_times[i]);
        put_u8(hold_jps, base + GameplaySeams::kLogicLongNoteJudgePtJudgedOff, 1);
    }
    put_ptr(hold_note, GameplaySeams::kLogicLongNoteJudgePtsBeginOff, hold_jps.data());
    put_ptr(hold_note, GameplaySeams::kLogicLongNoteJudgePtsEndOff, hold_jps.data() + hold_jps.size());

    std::vector<uint8_t> cam1(0xA0, 0), cam2(0xA0, 0);
    put_u64(cam1, 0, kCamEvVt);
    put_i32(cam1, GameplaySeams::kLogicNoteStartTimeMsOffset, 1000);
    put_i32(cam1, GameplaySeams::kLogicNoteEndTimeMsOffset, 1000);
    put_i32(cam1, GameplaySeams::kLogicCameraControlDurMsOffset, 500);
    put_u8(cam1, GameplaySeams::kLogicNoteJudgedFlagOffset, 1);

    put_u64(cam2, 0, kCamEvVt);
    put_i32(cam2, GameplaySeams::kLogicNoteStartTimeMsOffset, 4000);
    put_i32(cam2, GameplaySeams::kLogicNoteEndTimeMsOffset, 4000);
    put_i32(cam2, GameplaySeams::kLogicCameraControlDurMsOffset, 750);
    put_u8(cam2, GameplaySeams::kLogicNoteJudgedFlagOffset, 1);

    // SceneControls:
    // sc_cam: enwidencamera@1200ms dur=1000ms enable=1
    // sc_lane: enwidenlanes@1200ms dur=1000ms enable=1
    // sc_hide_on: hidegroup(group=1)@1500ms hidden=1
    // sc_hide_off: hidegroup(group=1)@4200ms hidden=0
    std::vector<uint8_t> sc_cam(0x80, 0), sc_lane(0x80, 0), sc_hide_on(0x80, 0), sc_hide_off(0x80, 0);
    auto init_sc = [&](std::vector<uint8_t>& b, int32_t t, int32_t type, float p1, int32_t p2, int32_t tg = 0) {
        put_u64(b, 0, kScEvVt);
        put_i32(b, GameplaySeams::kLogicNoteStartTimeMsOffset, t);
        put_i32(b, GameplaySeams::kLogicNoteEndTimeMsOffset, t);
        put_i32(b, GameplaySeams::kLogicNoteTimingGroupIdxOffset, tg);
        put_i32(b, GameplaySeams::kLogicSceneControlTypeOffset, type);
        put_f32(b, GameplaySeams::kLogicSceneControlParam1Offset, p1);
        put_i32(b, GameplaySeams::kLogicSceneControlParam2Offset, p2);
        put_u8(b, GameplaySeams::kLogicNoteJudgedFlagOffset, 1);
    };
    init_sc(sc_cam, 1200, 5, 1000.0f, 1);
    init_sc(sc_lane, 1200, 6, 1000.0f, 1);
    init_sc(sc_hide_on, 1500, 4, 0.0f, 1, 1);
    init_sc(sc_hide_off, 4200, 4, 0.0f, 0, 1);

    std::vector<void*> all_notes = {
        hold_note.data(), cam1.data(), cam2.data(),
        sc_cam.data(), sc_lane.data(), sc_hide_on.data(), sc_hide_off.data()
    };
    put_ptr(game_buf, GameplaySeams::kGameCameraControllerOffset, cam_ctrl_buf.data());
    put_ptr(game_buf, GameplaySeams::kGameLogicChartOffset, chart_buf.data());
    put_ptr(game_buf, GameplaySeams::kGameTimelineOffset, tl_buf.data());
    put_ptr(game_buf, GameplaySeams::kGameStateOffset, ss_buf.data());
    put_ptr(game_buf, GameplaySeams::kGameNotesVectorBeginOffset, all_notes.data());
    put_ptr(game_buf, GameplaySeams::kGameNotesVectorEndOffset, all_notes.data() + all_notes.size());

    put_ptr(scene_buf, GameplaySeams::kGameSceneVisualHandlerOffset, vh_buf.data());
    put_ptr(scene_buf, GameplaySeams::kGameSceneReplayCursorObjOffset, replay_q_obj.data());
    put_ptr(scene_buf, GameplaySeams::kGameSceneTrackLayerOffset, track_layer);
    put_ptr(scene_buf, GameplaySeams::kGameSceneBackgroundLayerOffset, bg_layer);
    put_ptr(scene_buf, GameplaySeams::kGameSceneUILayerOffset, ui_layer);
    put_ptr(scene_buf, GameplaySeams::kGameSceneGameModelOffset, game_buf.data());

    void* gs_vt[GameplaySeams::kGameSceneExpectedSlots]{};
    gs_vt[GameplaySeams::kGameSceneUpdateSlot]     = reinterpret_cast<void*>(&mock_gs_update);
    gs_vt[GameplaySeams::kGameSceneSetPausedSlot]  = reinterpret_cast<void*>(&mock_m22_game_pause);
    gs_vt[GameplaySeams::kGameSceneQuitRequestedSlot] = reinterpret_cast<void*>(&mock_m22_game_quit);
    gs_vt[GameplaySeams::kGameSceneNoteJudgedSlot] = reinterpret_cast<void*>(&mock_gs_note_judged);
    gs_vt[GameplaySeams::kGameSceneFinishSlot]     = reinterpret_cast<void*>(&mock_m22_game_finish);
    put_ptr(scene_buf, 0, gs_vt);

    DummyBinaryImage img;
    RttiResolver resolver(img);
    WritableVTableHookBackend hooks;
    ark::core::NativeHookRegistry hook_reg(&img, &hooks);
    GameplayTelemetryService practice(resolver, hook_reg);
    ARK_CHECK(practice.install_on_vtable(gs_vt, GameplaySeams::kGameSceneExpectedSlots, ARK_SANDBOX_OFFLINE));

    MockFmodChannel channel{};
    channel.pos_ms = 6020;
    std::vector<uint8_t> provider(0x100, 0);
    std::vector<uint8_t> channels(FmodProviderBgmAbi::kChannelRecordSize, 0);
    put_ptr(channels, FmodProviderBgmAbi::kChannelInRecord, &channel);
    put_ptr(provider, FmodProviderBgmAbi::kChannelVector, channels.data());
    put_ptr(provider, FmodProviderBgmAbi::kChannelVector + sizeof(void*), channels.data() + channels.size());
    AudioProviderApiTable provider_api{};
    provider_api.set_bgm_position = [](void* self, int target, int index) {
        uint8_t* records = nullptr;
        std::memcpy(&records, static_cast<uint8_t*>(self) + FmodProviderBgmAbi::kChannelVector, sizeof(records));
        MockFmodChannel* ch = nullptr;
        std::memcpy(&ch, records + static_cast<size_t>(index) * FmodProviderBgmAbi::kChannelRecordSize +
                            FmodProviderBgmAbi::kChannelInRecord, sizeof(ch));
        ch->pos_ms = static_cast<uint32_t>(target);
    };
    FmodAudioService audio;
    audio.bind_api_table(make_mock_fmod_api());
    audio.bind_provider_table(provider_api, true);
    audio.set_provider_override(provider.data());

    CocosBridge bridge(std::move(ops));
    const ArkNodeHandle gs_root = bridge.register_scene_root(scene_buf.data(), "GameScene");
    OnlineSyncIsolator isolator;
    GameplayContext gctx(&bridge, &isolator);
    gctx.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    gctx.bind_auxiliary_services(&audio, &practice);
    gctx.set_note_vtables(kTapVt, kHoldVt, kArcVt, 0, 0);
    gctx.set_rewind_vtables(kCamEvVt, kScEvVt, kVisualHandlerVt, kScoreStateVt);

    int cam_reset_calls = 0;
    std::vector<void*> replayed_cams;
    int32_t observed_cam_dur_during_replay = -1;
    gctx.set_rewind_callbacks(
        [&](void* cc) { ARK_CHECK(cc == cam_ctrl_buf.data()); ++cam_reset_calls; },
        [&](void* vh, void* ev) {
            ARK_CHECK(vh == vh_buf.data());
            replayed_cams.push_back(ev);
            std::memcpy(&observed_cam_dur_during_replay,
                        static_cast<uint8_t*>(ev) + GameplaySeams::kLogicCameraControlDurMsOffset,
                        sizeof(int32_t));
        },
        nullptr);

    gctx.attach_game_scene(scene_buf.data(), "rewind_test_song", 2);

    // Rewind to 3000ms (after cam1@1000, enwiden@1200, hide_on@1500; BEFORE cam2@4000, hide_off@4200, hold ticks 3000/4000)!
    ARK_CHECK(gctx.seek_to_ms(3000, true, true));

    // 1. CameraController reset called; ONLY cam1 replayed instantaneously (dur=0, restored to 500); cam2 reset to unjudged!
    ARK_CHECK(cam_reset_calls == 1);
    ARK_CHECK(replayed_cams.size() == 1 && replayed_cams[0] == cam1.data());
    ARK_CHECK(observed_cam_dur_during_replay == 0);
    ARK_CHECK(get_i32(cam1, GameplaySeams::kLogicCameraControlDurMsOffset) == 500);
    ARK_CHECK(cam1[GameplaySeams::kLogicNoteJudgedFlagOffset] == 1);
    ARK_CHECK(cam2[GameplaySeams::kLogicNoteJudgedFlagOffset] == 0);

    // 2. SceneControl state at 3000ms: enwidencamera=1.5, enwidenlanes=1.0, group 1 hidden=1, hide_off reset to unjudged!
    ARK_CHECK(std::fabs(get_f32(game_buf, GameplaySeams::kGameEnwidenCamFactorOffset) - 1.5f) < 1e-4f);
    ARK_CHECK(std::fabs(get_f32(game_buf, GameplaySeams::kGameExtraLanesAlphaOffset) - 1.0f) < 1e-4f);
    ARK_CHECK(tg1[GameplaySeams::kTimingGroupHiddenFlagOffset] == 1);
    ARK_CHECK(hold_note[GameplaySeams::kLogicNoteGroupHiddenOffset] == 1);
    ARK_CHECK(sc_hide_on[GameplaySeams::kLogicNoteJudgedFlagOffset] == 1);
    ARK_CHECK(sc_hide_off[GameplaySeams::kLogicNoteJudgedFlagOffset] == 0);
    ARK_CHECK(get_i32(vh_buf, GameplaySeams::kVisualHandlerTrackAlphaOffset) == 255);
    ARK_CHECK(get_u64(replay_q_obj, GameplaySeams::kReplayQueueCursorOffset) == 1); // 1000<=3000, next is 3500

    // 3. HoldNote ticks: 2000ms stayed judged=1; 3000ms & 4000ms reset to 0; hold flags & ArcGroup & active touches cleared!
    ARK_CHECK(hold_note[GameplaySeams::kLogicLongNoteHeldFlag0Offset] == 0);
    ARK_CHECK(hold_note[GameplaySeams::kLogicLongNoteHeldFlag1Offset] == 0);
    ARK_CHECK(hold_note[GameplaySeams::kLogicLongNoteTickedFlagOffset] == 0);
    ARK_CHECK(hold_jps[0 * GameplaySeams::kLogicLongNoteJudgePtStride + GameplaySeams::kLogicLongNoteJudgePtJudgedOff] == 1);
    ARK_CHECK(hold_jps[1 * GameplaySeams::kLogicLongNoteJudgePtStride + GameplaySeams::kLogicLongNoteJudgePtJudgedOff] == 0);
    ARK_CHECK(hold_jps[2 * GameplaySeams::kLogicLongNoteJudgePtStride + GameplaySeams::kLogicLongNoteJudgePtJudgedOff] == 0);
    ARK_CHECK(arc_grp[GameplaySeams::kLogicArcGroupLockFlag0Offset] == 0);
    ARK_CHECK(arc_grp[GameplaySeams::kLogicArcGroupHoldingOffset] == 0);
    ARK_CHECK(get_i32(arc_grp, GameplaySeams::kLogicArcGroupLockExpireMsOffset) == -1);
    ARK_CHECK(get_i32(arc_grp, GameplaySeams::kLogicArcGroupHighlightTimerOff) == -1);
    ARK_CHECK(active_touches[GameplaySeams::kGameActiveTouchAliveOffset] == 0);
    ARK_CHECK(active_touches[GameplaySeams::kGameActiveTouchStride + GameplaySeams::kGameActiveTouchAliveOffset] == 0);

    // 4. Full ScoreState reset (including shadows, max_combo, early/late, delta_sum, initial_hp=0.0 for Normal gauge!)
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStateMaxComboOffset) == 0);
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStateScoreOffset) == 0);
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStateScoreShadowOffset) == 0);
    ARK_CHECK(std::fabs(get_f32(ss_buf, GameplaySeams::kGameStateHpOffset) - 0.0f) < 1e-4f);
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStateMaxPureShadowOffset) == 0);
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStatePureShadowOffset) == 0);
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStateFarShadowOffset) == 0);
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStateFarLateOffset) == 0);
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStatePureEarlyOffset) == 0);
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStatePartnerComboTrigOffset) == 0);
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStateDeltaSumOffset) == 0);
    ARK_CHECK(get_i32(ss_buf, GameplaySeams::kGameStateTimedCountOffset) == 0);

    // 5. Seek earlier to 500ms -> ALL events undone (enwiden back to 1.0/0.0, group 1 unhidden, cursor 0)!
    replayed_cams.clear();
    ARK_CHECK(gctx.seek_to_ms(500, true, false));
    ARK_CHECK(replayed_cams.empty());
    ARK_CHECK(std::fabs(get_f32(game_buf, GameplaySeams::kGameEnwidenCamFactorOffset) - 1.0f) < 1e-4f);
    ARK_CHECK(std::fabs(get_f32(game_buf, GameplaySeams::kGameExtraLanesAlphaOffset) - 0.0f) < 1e-4f);
    ARK_CHECK(tg1[GameplaySeams::kTimingGroupHiddenFlagOffset] == 0);
    ARK_CHECK(hold_note[GameplaySeams::kLogicNoteGroupHiddenOffset] == 0);
    ARK_CHECK(get_u64(replay_q_obj, GameplaySeams::kReplayQueueCursorOffset) == 0);

    // 6. Standalone Blank Sandbox launch from OUTSIDE GameScene + Example 4b 2D Drag Calibration!
    gctx.detach_game_scene(scene_buf.data());
    std::string spawned_song;
    int32_t spawned_diff = -1;
    gctx.set_sandbox_launcher([&](std::string_view sid, int32_t diff, std::string*) -> bool {
        spawned_song = std::string(sid);
        spawned_diff = diff;
        return true;
    });

    const auto tmp_dir = std::filesystem::temp_directory_path() / "ark_m22_sandbox_test";
    std::filesystem::remove_all(tmp_dir);
    ModStorageService storage(tmp_dir.string());
    SettingsRegistry settings;
    TouchRouterService touch(resolver, hook_reg, &bridge);
    ConsoleLogger logger;

    ark::tests::TestLuaBindings sb;
    sb.ui = &bridge;
    sb.touch = &touch;
    sb.settings = &settings;
    sb.storage = &storage;
    sb.gameplay = &gctx;
    sb.logger = &logger;
    sb.sandbox_mode = ARK_SANDBOX_OFFLINE;
    ark::tests::TestLuaHost lua(std::move(sb));

    std::string err;
    ARK_CHECK(lua.execute_file("demo.judgement_bar", 80, "examples/judgement_bar_mod/main.lua", &err));
    // Verify demo.judgement_bar registers BOTH Native Settings UI AND Per-Mod Private Config UI (2-level)
    ARK_CHECK(settings.has_mod_config("demo.judgement_bar"));
    ARK_CHECK(settings.mod_categories("demo.judgement_bar").size() == 2);
    ARK_CHECK(settings.mod_item_snapshots("demo.judgement_bar").size() == 4);
    // Trigger Settings action -> spawns blank calibration sandbox!
    ARK_CHECK(settings.trigger_action("jbar.open_sandbox"));
    ARK_CHECK(spawned_song == "sayonarahatsukoi" && spawned_diff == 0);
    ARK_CHECK(gctx.has_pending_sandbox());

    // Now simulate carrier GameScene entering & tick_pending_sandbox()
    gctx.attach_game_scene(scene_buf.data(), spawned_song, spawned_diff);
    ARK_CHECK(gctx.tick_pending_sandbox());
    ARK_CHECK(!gctx.has_pending_sandbox());
    ARK_CHECK(gctx.is_blank_sandbox_mode() && gctx.is_time_frozen() && gctx.is_finish_suppressed());
    ARK_CHECK(scene_buf[GameplaySeams::kGameSceneIsPausedOffset] == 0); // Must NOT trigger PauseOverlay!
    ARK_CHECK(game_buf[GameplaySeams::kGameIsPausedOffset] == 1);      // Silently frozen!
    ARK_CHECK(title_lbl->text == "判定条位置校准");
    ARK_CHECK(art_lbl->text == "拖动判定条调整位置");
    ARK_CHECK(diff_lbl->text == "校准模式");
    ARK_CHECK(isolator.should_block_online_submit());

    lua.dispatch_scene_enter("GameScene", gs_root);
    // Touch starting inside the top-right Exit button zone MUST pass through (return false, unconsumed)
    // so the native/TouchRouter Exit button receives it cleanly without nudging the bar!
    ARK_CHECK(!touch.dispatch_design_touch(0, 1220.0f, 680.0f));
    ARK_CHECK(!touch.dispatch_design_touch(1, 1140.0f, 620.0f));
    ARK_CHECK(!touch.dispatch_design_touch(2, 1140.0f, 620.0f));
    ARK_CHECK(!storage.get_number("demo.judgement_bar", "bar_x").has_value());

    // Drag bar +120px right, +90px up via TouchRouter 2D drag, then release to save!
    ARK_CHECK(touch.dispatch_design_touch(0, 640.0f, 100.0f));
    ARK_CHECK(touch.dispatch_design_touch(1, 760.0f, 190.0f));
    ARK_CHECK(touch.dispatch_design_touch(2, 760.0f, 190.0f));
    ARK_CHECK(std::fabs(storage.get_number("demo.judgement_bar", "bar_x").value_or(0.0) - 760.0) < 1.0);
    ARK_CHECK(std::fabs(storage.get_number("demo.judgement_bar", "bar_y").value_or(0.0) - 190.8) < 2.0);
    g_m22_quit_calls = 0;
    ARK_CHECK(lua.execute_script("demo.judgement_bar", 80, "assert(ark.game.exit_sandbox() == true)", &err));
    ARK_CHECK(g_m22_quit_calls == 1);
    lua.dispatch_scene_exit("GameScene", gs_root);

    // 7. Verify all 10 M2.2 Rewind, Launcher & Silent-Freeze 16-byte signatures against clean libcocos2dcpp.so!
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image bin;
        ARK_CHECK(bin.load(so_path));
        SignatureResolver sig(bin);
        ARK_CHECK(sig.verify_entry(GameplayRewindSignatures::kCameraControllerReset).has_value());
        ARK_CHECK(sig.verify_entry(GameplayRewindSignatures::kVisualHandlerApplyCamera).has_value());
        ARK_CHECK(sig.verify_entry(GameplayRewindSignatures::kVisualHandlerApplySceneControl).has_value());
        ARK_CHECK(sig.verify_entry(GameplayRewindSignatures::kLogicChartSetTimingGroupHidden).has_value());
        ARK_CHECK(sig.verify_entry(GameplayRewindSignatures::kGameSceneCtor).has_value());
        ARK_CHECK(sig.verify_entry(GameplayRewindSignatures::kGameLoadingSceneCreate).has_value());
        ARK_CHECK(sig.verify_entry(GameplayRewindSignatures::kDirectorGetInstance).has_value());
        ARK_CHECK(sig.verify_entry(GameplayRewindSignatures::kDirectorReplaceScene).has_value());
        ARK_CHECK(sig.verify_entry(GameplayRewindSignatures::kOperatorNewPlt).has_value());
        ARK_CHECK(sig.verify_entry(GameplayRewindSignatures::kGameModelSetPaused).has_value());
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_gameplay:m2_2_rewind_signatures");
    }

    gctx.detach_game_scene(scene_buf.data());
    practice.uninstall();
    bridge.cleanup_scene(scene_buf.data(), false);
    std::filesystem::remove_all(tmp_dir);
}


ARK_REGISTER_TEST(gameplay_charts, test_gameplay_telemetry_live_vtable);
ARK_REGISTER_TEST(gameplay_charts, test_gameplay_context_live_offsets_hp_and_end_game);
ARK_REGISTER_TEST(gameplay_charts, test_precision_telemetry_and_logic_note_delta_ms);
ARK_REGISTER_TEST(gameplay_charts, test_seek_rewind_freeze_blank_sandbox_and_side_meta_switch);
ARK_REGISTER_TEST(gameplay_charts, test_full_rewind_camera_scenecontrol_longnotes_score_and_spawn_sandbox);

} // namespace ark::tests
