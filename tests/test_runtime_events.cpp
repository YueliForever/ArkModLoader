#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>
#include <utility>

#include "ark/core/loader.hpp"
#include "ark/core/vfs.hpp"
#include "ark_api.h"
#include "ark_sdk.hpp"
#include "ark_gameplay_api.h"
#include "ark_host_lifecycle_api.h"
#include "cocos312/game_string.hpp"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/gameplay_c_abi_bridge.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "host/c_abi_event_projection.hpp"
#include "host/generated/ark_events.generated.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/live_chart_port.hpp"
#include "history_service/history_service.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/scene_events.hpp"
#include "host/typed_event_bus.hpp"
#include "webview_service/webview_service.hpp"
#include "script_host/lua_script_host.hpp"
#include "song_select_service/song_select_port.hpp"
#include "song_select_service/song_select_service.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_runtime_config.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "ui_service/settings_ui_injector.hpp"
#include "vfs_service/vfs_hook_service.hpp"
#include "game/resolved_bindings.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"
#include "cocos312/node_abi.hpp"

namespace ark::tests {

void test_launch_confirmation_through_runtime_events() {
    using namespace ark::runtime;
    using G = bindings::GameplaySeams;
    using Slots = bindings::CocosNodeSlots;
    files::ScopedTempDir tmp("ark_launch_events");
    // Keep the synthetic scene and its host-only table alive through shutdown.
    alignas(16) std::array<uint8_t, G::kGameSceneSizeBytes> scene{};
    alignas(16) std::array<uint8_t, G::kGameSceneSizeBytes> incoming{};
    void* table[G::kGameSceneExpectedSlots]{};
    table[Slots::kInit] = reinterpret_cast<void*>(+[](void*) { return true; });
    table[Slots::kOnEnter] = table[Slots::kOnExit] = reinterpret_cast<void*>(+[](void*) {});
    void** vptr = table;
    std::memcpy(scene.data(), &vptr, sizeof(vptr));
    std::memcpy(incoming.data(), &vptr, sizeof(vptr));

    RuntimeHost host;
    (void)host.start(make_test_runtime_config(tmp));
    ARK_CHECK(host.is_started() && host.gameplay_c_abi_bridge());
    // The synthetic lifecycle below bypasses the first director tick.
    host.main_thread()->bind_current_thread_as_main();
    const auto& api = host.gameplay_c_abi_bridge()->gameplay_api();
    auto& modules = host.module_registry();
    auto& bus = modules.events();
    auto& source = modules.services().require<IGameplayLaunchSourcePort>();
    auto& songs = modules.services().require<SongSelectService>();
    auto& gameplay = modules.services().require<GameplayContext>();
    auto& lifecycle = modules.services().require<SceneLifecycleService>();
    songs.set_retry_launcher([](std::string_view, int32_t, int32_t, std::string*) { return true; });
    // Both C launch methods borrow the same owner as the settlement fallback.
    // Revocation must take effect even after the C table has been published.
    auto& binding = gameplay.launch_binding();
    ARK_CHECK(binding.source() == &source && !binding.bind(source));
    ARK_CHECK(binding.unbind(source) && !binding.unbind(source));
    core::ModManifest client;
    client.id = "test.events";
    client.capabilities = ARK_CAP_SONG_SELECT | ARK_CAP_TIMELINE_CONTROL;
    core::OwnerScope caller(core::issue_owner(client, core::Backend::Native));
    char unavailable[96]{};
    ARK_CHECK(!api.launch_song("withdrawn", 2, 0));
    ARK_CHECK(!api.launch_song_ex("withdrawn", 2, nullptr, unavailable, sizeof(unavailable)));
    ARK_CHECK(std::string_view(unavailable) == "SongSelectService unavailable");
    ARK_CHECK(songs.last_launched_session().song_id.empty());
    ARK_CHECK(binding.bind(source));
    ARK_CHECK(lifecycle.install_scene_vtable("GameScene", table, G::kGameSceneExpectedSlots));
    using SceneFn = void (*)(void*);
    const auto init = reinterpret_cast<bool (*)(void*)>(table[Slots::kInit]);
    const auto enter = reinterpret_cast<SceneFn>(table[Slots::kOnEnter]);
    const auto leave = reinterpret_cast<SceneFn>(table[Slots::kOnExit]);

    // The chart is available at init. Only entry can confirm the accepted request.
    bool chart_ready = false;
    EventSubscriptionScope probe;
    probe.subscribe<ChartReadyEvent>(bus, [&](const ChartReadyEvent& ev) {
        chart_ready = ev.chart.scene == scene.data() && ev.chart.song_id == "early";
    });
    ARK_CHECK(api.launch_song("early", 2, 0));
    ARK_CHECK(songs.last_launched_session().song_id == "early");
    gameplay.attach_game_scene(scene.data(), "early", 2);
    bus.publish(SceneInitEvent{RuntimeSceneEvent{"GameScene", scene.data(), kInvalidNodeHandle, true, true}});
    ARK_CHECK(chart_ready && source.last_launched_song().first.empty() && !songs.retry_last_song());
    probe.clear();
    enter(scene.data());
    ARK_CHECK(gameplay.is_gameplay_thread() && source.last_launched_song().first == "early");
    leave(scene.data());
    ARK_CHECK(!gameplay.is_active() && source.last_launched_song().first.empty());

    // Reuse the exact same address. Exercise chart-ready after enter and the
    // frame fallback independently, without a second post-enter notification.
    for (bool by_frame : {false, true}) {
        const char* id = by_frame ? "frame" : "late";
        ARK_CHECK(api.launch_song(id, 3, 0));
        gameplay.attach_game_scene(scene.data(), id, 3);
        gameplay.mark_gameplay_entered(scene.data());
        ARK_CHECK(source.last_launched_song().first.empty());
        if (by_frame) {
            bus.publish(FrameTickEvent{0.016f});
        } else {
            bus.publish(ChartReadyEvent{RuntimeChartEvent{scene.data(), kInvalidNodeHandle, id, 3, 1}});
        }
        const auto confirmed = source.last_launched_song();
        ARK_CHECK(confirmed.first == id && confirmed.second == 3);
        gameplay.detach_game_scene(scene.data());
    }

    modules.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    ArkPlayLaunchOptions options{};
    options.title_override = "Requested";
    for (bool wrong_song : {false, true}) {
        char error[128]{};
        ARK_CHECK(api.launch_song_ex("wanted", 2, &options, error, sizeof(error)));
        ARK_CHECK(gameplay.has_pending_sandbox());
        gameplay.attach_game_scene(scene.data(), wrong_song ? "other" : "wanted", wrong_song ? 2 : 1);
        enter(scene.data());
        ARK_CHECK(source.last_launched_song().first.empty() && !gameplay.has_pending_sandbox());
        leave(scene.data());
    }

    // Exercise the actual exit delegate. With no HUD to identify the finished
    // chart, a new request must never supply a song id for the outgoing score.
    bool saw_finished_exit = false;
    probe.subscribe<SettleGameplayEvent>(bus, [&](const SettleGameplayEvent& ev) {
        saw_finished_exit = ev.exit && ev.exit->state && ev.exit->state->finished;
        ARK_EXPECT(ev.exit && !ev.exit->result);
    });
    enter(scene.data());
    ARK_CHECK(gameplay.is_active() && gameplay.chart_identity().song_id.empty());
    ARK_CHECK(api.launch_song("next", 2, 0));
    ARK_CHECK(source.last_launched_song().first.empty());
    bindings::GameSceneView(scene.data(), gameplay.resolved_bindings()).set_is_finished(true);
    leave(scene.data());
    ARK_CHECK(saw_finished_exit && !songs.last_completed_run() && !gameplay.is_active());
    probe.clear();

    // A live partner can differ from both the launch request and a later profile change.
    const auto scene_view = bindings::GameSceneView(scene.data(), gameplay.resolved_bindings());
    for (bool valid : {true, false}) {
        ARK_CHECK(songs.set_partner(42));
        ARK_CHECK(api.launch_song("partner", 2, 0));
        scene_view.set_is_finished(false);
        gameplay.attach_game_scene(scene.data(), "partner", 2);
        enter(scene.data());
        ARK_CHECK(source.last_launched_song().first == "partner");
        ARK_CHECK(songs.set_partner(19));
        ArkGameplayGaugeContext gauge{};
        gauge.valid = valid;
        gauge.partner_id = 23;
        gameplay.set_mock_gauge_context_for_test(gauge);
        ARK_CHECK(api.get_selected_partner() == (valid ? 23 : 19));
        scene_view.set_is_finished(true);
        leave(scene.data());
        gameplay.set_mock_gauge_context_for_test(std::nullopt);
        const auto run = songs.last_completed_run();
        ARK_CHECK(run && run->song_id == "partner" && run->partner_id == (valid ? 23 : 42));
        ARK_CHECK(songs.get_partner() == 19 && songs.last_launched_session().partner_id == 42);
    }
    // 7.3.1 TransitionShutter can enter the new GameScene before the outgoing
    // scene exits and before the new init succeeds. No HUD exists in this path.
    gameplay.set_bindings(bindings::ResolvedBindings::from_profile(nullptr, bindings::kAndroidArm64BaselineBuildId));
    const auto& layout = gameplay.resolved_bindings();
    ARK_CHECK(layout.verified_layout);
    bindings::GameSceneView(scene.data(), layout).set_is_finished(false);
    enter(scene.data());
    ARK_CHECK(api.launch_song("overlap", 3, 1));
    alignas(8) std::array<uint8_t, 0x100> native_song{}, character{};
    const auto id = bindings::GameStdString::make_borrowed("overlap");
    std::memcpy(native_song.data() + layout.song_select.song_id_string_offset, &id, sizeof(id));
    const bindings::GameSceneView next(incoming.data(), layout);
    next.set_song_ptr(native_song.data());
    next.set_difficulty(3);
    next.set_game_mode(0);
    int ready_count = 0;
    probe.subscribe<ChartReadyEvent>(bus, [&](const ChartReadyEvent& ev) {
        if (ev.chart.scene == incoming.data()) ++ready_count;
    });
    enter(incoming.data());
    const auto generation = gameplay.scene_generation();
    leave(scene.data());
    bus.publish(FrameTickEvent{0.016f});
    ARK_CHECK(gameplay.active_scene() == incoming.data() && gameplay.scene_generation() == generation);
    ARK_CHECK(ready_count == 0 && source.last_launched_song().first.empty());
    const int32_t partner = 72;
    void* character_ptr = character.data();
    std::memcpy(character.data() + bindings::CharacterView::kCharacterIdOffset, &partner, sizeof(partner));
    std::memcpy(incoming.data() + layout.gameplay.game_scene_character_ability_offset - sizeof(void*),
                &character_ptr, sizeof(character_ptr));
    ARK_CHECK(init(incoming.data()));
    ARK_CHECK(ready_count == 1 && source.last_launched_song().first == "overlap");
    ARK_CHECK(gameplay.scene_generation() == generation && gameplay.chart_identity().difficulty == 3);
    const auto old_run = gameplay.run_snapshot();
    next.set_is_finished(true);
    leave(incoming.data());
    const auto previous = songs.last_completed_run();
    ARK_CHECK(previous && previous->song_id == "overlap");
    probe.clear();
    next.set_is_finished(false);
    enter(incoming.data());
    ARK_CHECK(gameplay.run_snapshot().run_id != old_run.run_id);
    const RuntimeSceneEvent old{"GameScene", incoming.data(), old_run.root, true, true, old_run.scene_generation};
    PlayResultInfo stale;
    stale.song_id = "overlap";
    stale.difficulty = 3;
    stale.score = 123456;
    const RuntimeGameExitEvent old_exit{old, nullptr, nullptr, &stale, "overlap", 3, old_run.run_id};
    bus.publish(SettleGameplayEvent{&old_exit});
    ARK_CHECK(songs.last_completed_run()->score == previous->score);
    next.set_is_finished(false);
    leave(incoming.data());
    probe.clear();
    const auto run = songs.last_completed_run();
    ARK_CHECK(run && run->song_id == "overlap" && run->game_mode == 0 && run->partner_id == partner);
    ARK_CHECK(songs.last_launched_session().game_mode == 1 && songs.get_partner() == 19);

    auto& bridge = modules.services().require<CocosBridge>();
    enter(incoming.data());
    const auto dying = gameplay.run_snapshot();
    const auto old_handle = host.c_abi_event_projection().last_entered_scene_handle();
    ARK_CHECK(dying.entered() && dying.root && bridge.is_valid(dying.root) && old_handle);
    int lost = 0;
    probe.subscribe<GameplayExitEvent>(bus, [&](const GameplayExitEvent& ev) {
        if (ev.exit && ev.exit->scene.destroyed) {
            ++lost;
            ARK_EXPECT(!ev.exit->state && !gameplay.is_active() && !gameplay.ui_layer_handle());
        }
    });
    bridge.on_native_node_destroyed(incoming.data());
    ARK_CHECK(lost == 1 && !bridge.is_valid(dying.root) && !lifecycle.scene_snapshot().main);
    ARK_CHECK(!gameplay.is_active() && !gameplay.scene_handle());
    enter(incoming.data());
    ARK_CHECK(gameplay.run_snapshot().run_id != dying.run_id && gameplay.scene_handle() != dying.root);
    ARK_CHECK(old_handle != host.c_abi_event_projection().last_entered_scene_handle());
    bus.publish(SceneRootLostEvent{dying.root, incoming.data()});
    ARK_CHECK(gameplay.is_active() && lost == 1);
    leave(incoming.data());
    probe.clear();
    host.shutdown();
}

void test_event_transport_backbone_convergence() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. FrameTickEvent single-backbone priority ordering: modules (100) -> Lua (0) -> C-ABI (-100)
    //    and SceneEnter/SceneExit validity + C-ABI projection bound to TypedEventBus.
    {
        files::ScopedTempDir workspace("ark_m11_2_event_backbone");
        const auto& tmp = workspace.path();

        auto cfg = make_test_runtime_config(tmp);

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(host.loader() && host.loader()->native_event_bridge() == &host.c_abi_event_projection());

        std::vector<std::string> order;
        auto& bus = host.module_registry().events();
        EventSubscriptionScope probe_subs;
        probe_subs.subscribe<PreFrameEvent>(bus, [&](const PreFrameEvent&) { order.push_back("pre_frame"); });
        probe_subs.subscribe<FrameTickEvent>(bus, [&](const FrameTickEvent&) {
            order.push_back("module_tick");
        }, event_priority::kFrameModule);
        probe_subs.subscribe<PostFrameEvent>(bus, [&](const PostFrameEvent&) { order.push_back("post_frame"); });

        std::string err;
        ARK_CHECK(host.lua_host()->execute_script("m11_2.probe", 0, R"LUA(
            _G.m11_2_frames = 0
            _G.m11_2_enters = 0
            _G.m11_2_exits = 0
            ark.events.on_frame(function(dt) _G.m11_2_frames = _G.m11_2_frames + 1 end)
            ark.events.on_scene_enter(function(name, root) _G.m11_2_enters = _G.m11_2_enters + 1 end)
            ark.events.on_scene_exit(function(name, root) _G.m11_2_exits = _G.m11_2_exits + 1 end)
        )LUA", &err));

        const ArkModContext* native_ctx = host.loader()->issue_test_mod_context("m11_2.native", ARK_CAP_NONE);
        ARK_CHECK(native_ctx != nullptr);
        const ArkHostAPI& api = host.loader()->host_api();
        const auto* lc = ark::sdk::import_api<ArkHostLifecycleAPI>(&api);
        ARK_CHECK(lc != nullptr);

        struct NativeProbe {
            std::vector<std::string>* order;
            const ArkHostLifecycleAPI* lc;
            ArkSceneHandle enter_handle = ARK_INVALID_SCENE_HANDLE;
            bool exit_saw_valid_handle = false;
        } nprobe{&order, lc};

        const uint64_t f_sub = lc->subscribe_frame_tick(
            native_ctx,
            [](float, void* ud) {
                static_cast<NativeProbe*>(ud)->order->push_back("cabi_frame");
            },
            &nprobe);
        const uint64_t se_sub = lc->subscribe_scene_enter(
            native_ctx,
            [](const ArkSceneEventInfo* ev, void* ud) {
                auto* p = static_cast<NativeProbe*>(ud);
                p->enter_handle = ev ? ev->scene_handle : ARK_INVALID_SCENE_HANDLE;
                p->order->push_back("cabi_scene_enter");
            },
            &nprobe);
        const uint64_t sx_sub = lc->subscribe_scene_exit(
            native_ctx,
            [](const ArkSceneEventInfo* ev, void* ud) {
                auto* p = static_cast<NativeProbe*>(ud);
                p->exit_saw_valid_handle = ev && p->lc->is_scene_handle_valid(ev->scene_handle);
                p->order->push_back("cabi_scene_exit");
            },
            &nprobe);
        ARK_CHECK(f_sub != 0 && se_sub != 0 && sx_sub != 0);

        // Single FrameTickEvent through TypedEventBus drives module -> Lua -> C-ABI in order!
        bus.publish(PreFrameEvent{0.016f});
        bus.publish(FrameTickEvent{0.016f});
        bus.publish(PostFrameEvent{0.016f});
        ARK_CHECK(order.size() == 4u);
        ARK_CHECK(order[0] == "pre_frame" && order[1] == "module_tick" &&
                  order[2] == "cabi_frame" && order[3] == "post_frame");
        ARK_CHECK(host.lua_host()->execute_script("m11_2.probe", 0, "assert(_G.m11_2_frames == 1)", &err));

        // Scene lifecycle through TypedEventBus drives C-ABI handle creation/retirement AND Lua projection!
        int fake_scene = 42;
        order.clear();
        const RuntimeSceneEvent sev{"SongSelectScene", &fake_scene, 555u, false};
        bus.publish(SceneEnterEvent{sev});
        bus.publish(PostSceneEnterEvent{sev});
        ARK_CHECK(nprobe.enter_handle != ARK_INVALID_SCENE_HANDLE);
        ARK_CHECK(lc->is_scene_handle_valid(nprobe.enter_handle));
        ARK_CHECK(order.size() == 1u && order[0] == "cabi_scene_enter");
        ARK_CHECK(host.lua_host()->execute_script("m11_2.probe", 0, "assert(_G.m11_2_enters == 1)", &err));

        order.clear();
        bus.publish(SceneExitPreEvent{sev});
        bus.publish(SceneExitEvent{sev});
        ARK_CHECK(nprobe.exit_saw_valid_handle);
        ARK_CHECK(!lc->is_scene_handle_valid(nprobe.enter_handle));
        ARK_CHECK(order.size() == 1u && order[0] == "cabi_scene_exit");
        ARK_CHECK(host.lua_host()->execute_script("m11_2.probe", 0, "assert(_G.m11_2_exits == 1)", &err));

        // SandboxChangedEvent propagates to modules, LuaScriptHost, AND ArkLoader in one publish!
        ARK_CHECK(host.loader()->sandbox_mode() == ARK_SANDBOX_STANDARD);
        host.module_registry().notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(host.loader()->sandbox_mode() == ARK_SANDBOX_OFFLINE);
        ARK_CHECK(host.lua_host()->sandbox_mode() == ARK_SANDBOX_OFFLINE);

        // Revoking native mod context auto-removes subscriptions via INativeEventBridge!
        host.loader()->revoke_mod_context(native_ctx);
        ARK_CHECK(host.c_abi_event_projection().frame_subscriber_count() == 0u);
        ARK_CHECK(host.c_abi_event_projection().scene_enter_subscriber_count() == 0u);
        ARK_CHECK(host.c_abi_event_projection().scene_exit_subscriber_count() == 0u);

        probe_subs.clear();
        host.shutdown();
    }

    // 2. Verify IDL event catalog now binds cpp_type for all converged core runtime events
    {
        const auto* ft = idl::find_event_descriptor("frame_tick");
        const auto* sb = idl::find_event_descriptor("sandbox_changed");
        const auto* nm = idl::find_event_descriptor("network_mode_changed");
        const auto* mu = idl::find_event_descriptor("mod_unloaded");
        ARK_CHECK(ft && ft->cpp_type == "FrameTickEvent");
        ARK_CHECK(sb && sb->cpp_type == "SandboxChangedEvent");
        ARK_CHECK(nm && nm->cpp_type == "NetworkModeChangedEvent");
        ARK_CHECK(mu && mu->cpp_type == "ModUnloadEvent");
    }
}

ARK_REGISTER_TEST(runtime_contracts, test_launch_confirmation_through_runtime_events);
ARK_REGISTER_TEST(runtime_contracts, test_event_transport_backbone_convergence);

} // namespace ark::tests
