#include "support/test_assert.hpp"
#include "support/test_elf.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_nodes.hpp"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "ark/core/crc32.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark_gameplay_api.h"
#include "ark_modes_api.h"
#include "ark_replay_api.h"
#include "extensions/first_party_extensions.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "hook_service/hook_arbitration_service.hpp"
#include "host/runtime_host.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "note_pipeline/note_pipeline_service.hpp"
#include "registry_service/registry_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_dso.hpp"
#include "support/test_lua_host.hpp"
#include "song_select_service/song_select_service.hpp"
#include "storage_service/mod_storage_service.hpp"
#include "ui_service/cocos_bridge.hpp"
#include "storage_service/settings_registry.hpp"

namespace ark::tests {

namespace fs = std::filesystem;

namespace {

class ReplayTestStorage final : public ark::core::IStorageProvider {
public:
    explicit ReplayTestStorage(fs::path root) : root_(std::move(root)) {}
    std::string mods_root_dir() const override { return (root_ / "mods").generic_string(); }
    std::string cache_dir() const override { return (root_ / "cache").generic_string(); }
    std::string logs_dir() const override { return (root_ / "logs").generic_string(); }
    bool file_exists(std::string_view p) const override {
        std::error_code ec;
        return fs::is_regular_file(fs::path(p), ec);
    }

private:
    fs::path root_;
};

ark::runtime::RuntimeHostConfig make_replay_host_config(const fs::path& root, MockNodeOps** out_ops = nullptr) {
    ark::runtime::RuntimeHostConfig cfg;
    ark::runtime::configure_first_party_extensions(cfg);
    cfg.open_first_party_extension = make_test_first_party_dso_opener();
    cfg.platform = "host-test";
    cfg.base_files_dir = root.generic_string();
    cfg.auto_provision_builtin_manager = false;
    cfg.image = std::make_unique<DummyBinaryImage>();
    cfg.hook_backend = std::make_unique<WritableVTableHookBackend>();
    cfg.logger = std::make_unique<ConsoleLogger>();
    cfg.storage = std::make_unique<ReplayTestStorage>(root);
    cfg.create_node_ops = [out_ops](const ark::core::IBinaryImage&, ark::core::ILogger*,
                                    const ark::core::RttiResolver*) {
        auto ops = std::make_unique<MockNodeOps>();
        if (out_ops) *out_ops = ops.get();
        return ops;
    };
    return cfg;
}

} // namespace

void test_courses_modifiers_and_real_binary_rtti() {
    using namespace ark::core;
    using namespace ark::runtime;
    using namespace ark::bindings;

    // 1. Verify clean-baseline RTTI & vtable slot counts for all M6.5 Course/Parallel classes
    const std::string so_path = ark::tests::find_baseline_so_path();
    if (!so_path.empty()) {
        OfflineElf64Image elf;
        ARK_CHECK(elf.load(so_path));
        RttiResolver resolver(elf);
        const size_t n = resolver.build_index();
        ARK_CHECK(n >= 900);

        auto check_rtti = [&](std::string_view cls, size_t expected_slots) {
            const auto* info = resolver.find_class(cls);
            ARK_CHECK(info != nullptr);
            ARK_CHECK(info->vfunc_count() == expected_slots);
        };
        check_rtti(CoreTargetNames::kCourseSelectScene, CourseModeSeams::kCourseSelectExpectedSlots);
        check_rtti(CoreTargetNames::kCourseCardNode, CourseModeSeams::kCourseCardExpectedSlots);
        check_rtti(CoreTargetNames::kCourseDetails, 2);
        check_rtti(CoreTargetNames::kCourseGameResultScene, CourseModeSeams::kCourseResultExpectedSlots);
        check_rtti(CoreTargetNames::kOngoingCourseState, 2);
        check_rtti(CoreTargetNames::kParallelEventLayer, CourseModeSeams::kParallelEventExpectedSlots);
        check_rtti(CoreTargetNames::kParallelGameResultScene, CourseModeSeams::kParallelResultExpectedSlots);
    } else {
        ARK_NOTE_SKIPPED_BASELINE_SO("test_modes_replay:m6_5_course_rtti");
    }

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m6_5_modes";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    MockNodeOps* mock_ops = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_replay_host_config(tmp_dir, &mock_ops));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& loader = *host.loader();
    auto& bus = loader.mod_bus();
    auto& modules = host.module_registry();
    auto* isolator = modules.service<OnlineSyncIsolator>();
    auto* input_pipe = modules.service<AdvancedInputService>();
    auto* note_pipe = modules.service<NotePipelineService>();
    auto* settings = modules.service<SettingsRegistry>();
    auto* registry = modules.service<RegistryService>();
    auto* song_select = modules.service<SongSelectService>();
    auto* cocos = modules.service<CocosBridge>();
    auto* lua = host.lua_host();
    ARK_CHECK(isolator && input_pipe && note_pipe && settings && registry && song_select && cocos && lua && mock_ops);

    std::string launched_stage_song;
    int32_t launched_stage_diff = -1;
    song_select->set_retry_launcher([&](std::string_view sid, int32_t diff, int32_t, std::string*) -> bool {
        launched_stage_song = std::string(sid);
        launched_stage_diff = diff;
        return true;
    });

    auto set_sandbox = [&](ArkSandboxMode m) {
        modules.notify_sandbox_changed(m);
        lua->set_sandbox_mode(m);
        loader.set_sandbox_mode(m);
    };

    std::string lua_err;
    auto run = [&](std::string_view code, std::string_view mod_id = "my_pack") {
        const bool ok = lua->execute_script(mod_id, 0, code, &lua_err);
        if (!ok) std::cerr << lua_err << '\n';
        return ok;
    };

    // Verify ModBus C-ABI v1.1 export from standalone ark_modes_ext
    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api("ark", "modes", ARK_MODES_API_VERSION, &exp));
    const auto* capi = static_cast<const ArkModesAPI*>(exp.api_table);
    ARK_CHECK(capi != nullptr);
    ARK_CHECK(exp.api_version == ARK_MODES_API_VERSION);
    ARK_CHECK(capi->struct_size == sizeof(ArkModesAPI));
    ARK_CHECK(capi->is_ready());

    // 2. Composable Modifier Registry & Conflict/Requires Rules
    ARK_CHECK(!capi->has_gameplay_affecting_modifiers());
    ARK_CHECK(run(R"LUA(
        local mods = ark.modes.list_modifiers()
        assert(#mods >= 7)
    )LUA"));

    // Fail-closed in standard sandbox for gameplay-affecting modifier
    set_sandbox(ARK_SANDBOX_STANDARD);
    ARK_CHECK(!capi->set_modifier_enabled("ark:mirror", true, false));

    set_sandbox(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(run(R"LUA(
        -- Enable Mirror, then try Random (same conflict_group "lane_layout") with reject vs replace
        local ok1 = ark.modes.set_modifier_enabled("ark:mirror", true, false)
        assert(ok1 and ark.modes.is_modifier_enabled("ark:mirror"))

        local ok2 = ark.modes.set_modifier_enabled("ark:random_lanes", true, false)
        assert(not ok2 and ark.modes.is_modifier_enabled("ark:mirror"))

        local ok3, info3 = ark.modes.set_modifier_enabled("ark:random_lanes", true, true)
        assert(ok3 and not ark.modes.is_modifier_enabled("ark:mirror") and ark.modes.is_modifier_enabled("ark:random_lanes"))
        assert(#info3.disabled_conflicts == 1 and info3.disabled_conflicts[1] == "ark:mirror")
    )LUA"));

    const size_t settings_before = settings->item_count();
    ARK_CHECK(run(R"LUA(
        assert(ark.modes.register_modifier({
            id = "my_pack:precision_base",
            name = "Precision Base",
            category = "challenge",
            expose_in_settings = true,
        }))
        assert(ark.modes.register_modifier({
            id = "my_pack:precision_plus",
            name = "Precision Plus",
            category = "challenge",
            requires = { "my_pack:precision_base" },
            conflicts_with = { "ark:autoplay" },
        }))
        -- Cannot enable dependent before requirement
        assert(not ark.modes.set_modifier_enabled("my_pack:precision_plus", true, false))
        assert(ark.modes.set_modifier_enabled("my_pack:precision_base", true, false))
        assert(ark.modes.set_modifier_enabled("my_pack:precision_plus", true, false))
        -- Symmetric conflict: enabling ark:autoplay conflicts with my_pack:precision_plus
        assert(not ark.modes.set_modifier_enabled("ark:autoplay", true, false))
        -- Disabling base transitively disables dependent
        local okd, infod = ark.modes.set_modifier_enabled("my_pack:precision_base", false, false)
        assert(okd and not ark.modes.is_modifier_enabled("my_pack:precision_plus"))
        assert(#infod.disabled_dependents == 1 and infod.disabled_dependents[1] == "my_pack:precision_plus")
        -- Reject NaN/Inf numeric configs (SOP Class E)
        assert(not ark.modes.set_modifier_config("ark:sudden_plus", "ratio", "nan"))
        assert(not ark.modes.set_modifier_config("ark:sudden_plus", "ratio", "1.5"))
        assert(ark.modes.set_modifier_config("ark:sudden_plus", "ratio", "0.45"))
        assert(ark.modes.get_modifier_config("ark:sudden_plus", "ratio") == "0.45")
    )LUA", "my_pack"));
    ARK_CHECK(registry->has("modifier", "my_pack:precision_base"));
    ARK_CHECK(settings->item_count() == settings_before + 1);

    // Verify gameplay runtime application (Autoplay + Strict Timing + Sudden+ RenderTransform + NOT SAVED)
    ARK_CHECK(capi->set_modifier_enabled("ark:autoplay", true, false));
    ARK_CHECK(capi->set_modifier_enabled("ark:strict_timing", true, false));
    ARK_CHECK(capi->set_modifier_enabled("ark:sudden_plus", true, false));

    isolator->begin_gameplay_session("sayonarahatsukoi");
    MockNode* fake_game_scene = mock_ops->alloc_node("GameScene");
    const ArkNodeHandle game_root = cocos->register_scene_root(fake_game_scene, "GameScene");
    modules.events().publish(ChartReadyEvent{
        RuntimeChartEvent{fake_game_scene, game_root, "sayonarahatsukoi", 2, 1}});
    ARK_CHECK(isolator->should_force_result_not_saved("sayonarahatsukoi"));
    ARK_CHECK(input_pipe->status().autoplay_active);
    ARK_CHECK(input_pipe->status().timing_override_active);
    ARK_CHECK(note_pipe->has_render_work(nullptr));

    // Verify Sudden+ hides far notes (z < cutoff) and keeps close notes visible
    RenderTransformContext far_ctx{};
    far_ctx.pos_z = -15000.0f;
    note_pipe->dispatch_render_updated(far_ctx);
    ARK_CHECK(far_ctx.hidden && far_ctx.alpha == 0.0f);

    RenderTransformContext near_ctx{};
    near_ctx.pos_z = -2000.0f;
    note_pipe->dispatch_render_updated(near_ctx);
    ARK_CHECK(!near_ctx.hidden && near_ctx.alpha == 1.0f);

    {
        const RuntimeSceneEvent sc{"GameScene", fake_game_scene, game_root, true};
        RuntimeGameExitEvent exit_ev{sc, nullptr, nullptr, nullptr, {}, 2};
        modules.events().publish(SettleGameplayEvent{&exit_ev});
    }
    ARK_CHECK(!input_pipe->status().autoplay_active);
    ARK_CHECK(!input_pipe->status().timing_override_active);
    ARK_CHECK(!note_pipe->has_render_work(nullptr));

    // 3. Custom Offline Course / Medley State Machine + Random Pool + Carryover HP + Persistence
    ARK_CHECK(run(R"LUA(
        local bad_ok = ark.modes.register_course({
            id = "ark:official_hijack",
            stages = { { song_id = "s1", difficulty = 2 } },
        })
        assert(not bad_ok)

        assert(ark.modes.register_course({
            id = "dan_mod:phase_1",
            title = "First Dan",
            badge_label = "DAN-I",
            tier = 1,
            gauge_mode = "carryover",
            initial_hp = 100.0,
            min_hp_clear = 1.0,
            carryover_hp = true,
            min_total_score = 18000000,
            stages = {
                { song_id = "song_a", difficulty = 2 },
                { random_pool = {
                    { song_id = "song_b", difficulty = 2 },
                    { song_id = "song_c", difficulty = 2 },
                    { song_id = "song_d", difficulty = 2 },
                } },
            },
        }))
        _G.course_events = {}
        local sub = ark.modes.on_course_event(function(ev_name, run_tbl)
            table.insert(_G.course_events, ev_name)
        end)
        assert(sub ~= 0)
    )LUA", "dan_mod"));
    ARK_CHECK(registry->has("course", "dan_mod:phase_1"));
    ARK_CHECK(capi->course_count() == 1);

    // Standard sandbox refuses starting custom course
    set_sandbox(ARK_SANDBOX_STANDARD);
    ARK_CHECK(run(R"LUA(
        assert(not ark.modes.start_course("dan_mod:phase_1", { seed = 12345, auto_launch = false }))
    )LUA", "dan_mod"));
    set_sandbox(ARK_SANDBOX_OFFLINE);

    ARK_CHECK(run(R"LUA(
        assert(ark.modes.start_course("dan_mod:phase_1", { seed = 42, auto_launch = false }))
        local r0 = ark.modes.get_active_course()
        assert(r0 and r0.active and r0.stage_index == 0 and r0.stage_count == 2)
        assert(r0.resolved_stages[1].song_id == "song_a")
        assert(r0.resolved_stages[2].song_id ~= "song_a")
        _G.stage2_song = r0.resolved_stages[2].song_id
        _G.stage2_diff = r0.resolved_stages[2].difficulty
    )LUA", "dan_mod"));

    // Stage 1 clear -> carryover HP 78.5
    modules.events().publish(ChartReadyEvent{
        RuntimeChartEvent{fake_game_scene, game_root, "song_a", 2, 2}});
    {
        PlayResultInfo r_stage1{};
        r_stage1.song_id = "song_a";
        r_stage1.difficulty = 2;
        r_stage1.score = 9850000;
        r_stage1.hp = 78.5f;
        r_stage1.combo = 512;
        r_stage1.max_pure = 400;
        r_stage1.pure = 100;
        r_stage1.far = 10;
        r_stage1.lost = 2;
        r_stage1.cleared = true;
        const RuntimeSceneEvent sc{"GameScene", fake_game_scene, game_root, true};
        RuntimeGameExitEvent exit_ev{sc, nullptr, nullptr, &r_stage1, {}, 2};
        modules.events().publish(SettleGameplayEvent{&exit_ev});
    }

    ARK_CHECK(run(R"LUA(
        local r1 = ark.modes.get_active_course()
        assert(r1 and r1.active and r1.stage_index == 1 and r1.awaiting_next_stage)
        assert(math.abs(r1.current_hp - 78.5) < 0.01)
        assert(ark.modes.advance_stage())
    )LUA", "dan_mod"));

    // Read stage 2 song_id via C-ABI snapshot
    ArkCourseRunSnapshot snap2{};
    ARK_CHECK(capi->get_active_course_run(&snap2));
    const std::string st2_song(snap2.current_song_id);
    const int32_t st2_diff = snap2.current_difficulty;

    // Stage 2 clear -> course cleared with badge & persisted progress
    modules.events().publish(ChartReadyEvent{
        RuntimeChartEvent{fake_game_scene, game_root, st2_song, st2_diff, 3}});
    {
        PlayResultInfo r_stage2{};
        r_stage2.song_id = st2_song;
        r_stage2.difficulty = st2_diff;
        r_stage2.score = 9920000;
        r_stage2.hp = 62.0f;
        r_stage2.combo = 640;
        r_stage2.max_pure = 550;
        r_stage2.pure = 90;
        r_stage2.cleared = true;
        const RuntimeSceneEvent sc{"GameScene", fake_game_scene, game_root, true};
        RuntimeGameExitEvent exit_ev{sc, nullptr, nullptr, &r_stage2, {}, 2};
        modules.events().publish(SettleGameplayEvent{&exit_ev});
    }

    ARK_CHECK(run(R"LUA(
        assert(ark.modes.get_active_course() == nil)
        local last = ark.modes.get_last_course()
        assert(last and last.completed and not last.failed)
        assert(last.total_score == 19770000 and last.grade == "EX")
        local prog = ark.modes.get_course_progress("dan_mod:phase_1")
        assert(prog and prog.cleared and prog.attempts == 1)
        assert(prog.best_total_score == 19770000 and prog.badge_earned == "DAN-I")
        assert(#_G.course_events >= 3 and _G.course_events[#_G.course_events] == "course_cleared")
    )LUA", "dan_mod"));

    // 4. CourseSelectScene Overlay & Mod Unload Cleanup
    MockNode* fake_course_scene = mock_ops->alloc_node("CourseSelectScene");
    const ArkNodeHandle cs_root = cocos->register_scene_root(fake_course_scene, "CourseSelectScene");
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"CourseSelectScene", fake_course_scene, cs_root, false}});
    ARK_CHECK(capi->is_course_scene_active());
    ARK_CHECK(run(R"LUA(
        assert(ark.modes.render_course_overlay())
        local pres = ark.modes.get_course_presentation()
        assert(pres.active and pres.visible_courses == 1)
    )LUA", "dan_mod"));

    modules.notify_mod_unload("dan_mod");
    ARK_CHECK(run(R"LUA(
        assert(not ark.modes.get_course_presentation().active)
        assert(#ark.modes.list_courses() == 0)
    )LUA", "dan_mod"));
    ARK_CHECK(!registry->has("course", "dan_mod:phase_1"));

    modules.notify_mod_unload("my_pack");
    ARK_CHECK(run(R"LUA(
        assert(ark.modes.get_modifier("my_pack:precision_base") == nil)
        assert(ark.modes.get_modifier("my_pack:precision_plus") == nil)
    )LUA", "my_pack"));

    host.shutdown();
    fs::remove_all(tmp_dir, ec);
}

void test_replay_recorder_playback_rewind_and_ghost_pace() {
    using namespace ark::core;
    using namespace ark::runtime;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m6_5_replay";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    MockNodeOps* mock_ops = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_replay_host_config(tmp_dir, &mock_ops));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& loader = *host.loader();
    auto& bus = loader.mod_bus();
    auto& modules = host.module_registry();
    auto* isolator = modules.service<OnlineSyncIsolator>();
    auto* input_pipe = modules.service<AdvancedInputService>();
    auto* cocos = modules.service<CocosBridge>();
    ARK_CHECK(isolator && input_pipe && cocos && mock_ops && host.lua_host());

    auto set_sandbox = [&](ArkSandboxMode m) {
        modules.notify_sandbox_changed(m);
        host.lua_host()->set_sandbox_mode(m);
        loader.set_sandbox_mode(m);
    };
    set_sandbox(ARK_SANDBOX_OFFLINE);

    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api("ark", "replay", ARK_REPLAY_API_VERSION, &exp));
    const auto* capi = static_cast<const ArkReplayAPI*>(exp.api_table);
    ARK_CHECK(capi != nullptr && exp.api_version == ARK_REPLAY_API_VERSION && capi->is_ready());

    // 1. Deterministic Recording & Persistence + PB Tracking via standalone C-ABI v1.1 extension
    std::string lua_err;
    auto run = [&](std::string_view code, std::string_view mod_id = "replay_mod") {
        const bool ok = host.lua_host()->execute_script(mod_id, 0, code, &lua_err);
        if (!ok) std::cerr << lua_err << '\n';
        return ok;
    };

    ARK_CHECK(run(R"LUA(
        _G.recorded_count = 0
        _G.rec_listener = ark.replay.on_replay_recorded(function(sum)
            _G.recorded_count = _G.recorded_count + 1
            _G.last_recorded_id = sum.replay_id
        end)
        assert(_G.rec_listener > 0)
        assert(ark.modes.set_modifier_enabled("ark:mirror", true, false))
        assert(ark.replay.start_recording("test_song", 2, 7))
        assert(ark.replay.is_recording())
    )LUA"));

    auto pub_touch = [&](ArkTrackTouchPhase ph, int64_t tid, float x, float y, int32_t t_ms) {
        ArkGameplayTouchSampleEvent tev{};
        tev.phase = ph;
        tev.touch_id = tid;
        tev.design_x = x;
        tev.design_y = y;
        tev.time_ms = t_ms;
        (void)bus.publish_binary("ark", ARK_GAMEPLAY_TOPIC_TOUCH_SAMPLE,
                                 ARK_GAMEPLAY_TAG_TOUCH_SAMPLE, &tev, sizeof(tev));
    };
    pub_touch(ARK_TRACK_TOUCH_BEGIN, 101, 320.0f, 180.0f, 1000);
    pub_touch(ARK_TRACK_TOUCH_MOVE,  101, 325.0f, 185.0f, 1500);
    pub_touch(ARK_TRACK_TOUCH_END,   101, 325.0f, 185.0f, 2000);
    pub_touch(ARK_TRACK_TOUCH_BEGIN, 102, 900.0f, 200.0f, 2500);
    pub_touch(ARK_TRACK_TOUCH_END,   102, 900.0f, 200.0f, 3000);

    auto pub_judge = [&](int32_t t_ms, int32_t note_t, int32_t delta, int32_t jtype,
                         int32_t score, int32_t combo, int32_t mp, int32_t p, float hp) {
        ArkGameplayNoteJudgedEvent nev{};
        nev.note.hit_time_ms = t_ms;
        nev.note.note_time_ms = note_t;
        nev.note.delta_ms = delta;
        nev.note.judge_type = jtype;
        nev.note.mean_delta_ms = -2.5;
        nev.note.unstable_rate = 42.0;
        nev.snapshot.active = 1;
        nev.snapshot.time_ms = t_ms;
        nev.snapshot.score = score;
        nev.snapshot.combo = combo;
        nev.snapshot.max_pure = mp;
        nev.snapshot.pure = p;
        nev.snapshot.hp = hp;
        (void)bus.publish_binary("ark", ARK_GAMEPLAY_TOPIC_NOTE_JUDGED,
                                 ARK_GAMEPLAY_TAG_NOTE_JUDGED, &nev, sizeof(nev));
    };
    pub_judge(1000, 1002, -2, 0, 3000000, 1, 1, 0, 100.0f);
    pub_judge(2000, 2003, -3, 0, 6500000, 2, 2, 0, 100.0f);
    pub_judge(3000, 3000,  0, 1, 9800000, 3, 2, 1,  98.0f);

    ARK_CHECK(run(R"LUA(
        local sum = assert(ark.replay.stop_recording(true))
        assert(sum.total_score == 9800000)
        assert(sum.ex_score == 5, "expected Arcaea EX score 2*2 + 1 = 5, got " .. tostring(sum.ex_score))
        assert(sum.touch_count == 5 and sum.judge_count == 3)
        assert(sum.chart_revision == 7)
        assert(#sum.active_modifiers == 1 and sum.active_modifiers[1] == "ark:mirror")
        assert(ark.replay.get_pb("test_song", 2) == sum.replay_id)
        assert(_G.recorded_count == 1 and _G.last_recorded_id == sum.replay_id)
        assert(ark.replay.off_replay_recorded(_G.rec_listener))
        local detail = assert(ark.replay.get(sum.replay_id))
        assert(detail.touch_count == 5 and detail.judge_count == 3 and detail.checkpoint_count == 3)
        -- Path traversal rejection
        assert(ark.replay.get("../escape") == nil)
        assert(ark.replay.get("dir/file") == nil)
        assert(ark.replay.get(".hidden") == nil)
        _G.saved_replay_id = sum.replay_id
    )LUA"));

    char pb_id[128]{};
    ARK_CHECK(capi->get_pb_replay_id("test_song", 2, pb_id, sizeof(pb_id)));
    ARK_CHECK(pb_id[0] != '\0');

    // Verify on-disk ARKREP01 binary magic + CRC32 integrity + corrupt tamper rejection in fresh RuntimeHost
    const fs::path rep_file = tmp_dir / "mod_data" / "ark.replay" / (std::string(pb_id) + ".arkrep");
    ARK_CHECK(fs::is_regular_file(rep_file));
    {
        std::ifstream in(rep_file, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
        ARK_CHECK(bytes.size() > 16 && std::memcmp(bytes.data(), "ARKREP01", 8) == 0);
        const uint32_t crc =
            static_cast<uint32_t>(bytes[8]) | (static_cast<uint32_t>(bytes[9]) << 8) |
            (static_cast<uint32_t>(bytes[10]) << 16) | (static_cast<uint32_t>(bytes[11]) << 24);
        ARK_CHECK(crc32_compute(bytes.data() + 12, bytes.size() - 12) == crc);

        // Write a tampered copy on disk and confirm standalone extension rejects CRC mismatch!
        bytes.back() ^= 0x55;
        std::ofstream bad_out(tmp_dir / "mod_data" / "ark.replay" / "tampered_rep.arkrep",
                              std::ios::binary | std::ios::trunc);
        bad_out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    ARK_CHECK(run("assert(ark.replay.get('tampered_rep') == nil)"));

    // 2. Offline Replay Playback + M2.2 Backward Rewind + active_touches + Free Camera
    set_sandbox(ARK_SANDBOX_STANDARD);
    ARK_CHECK(run("local ok = ark.replay.start_playback(_G.saved_replay_id, {launch_song=false}); assert(not ok)"));
    set_sandbox(ARK_SANDBOX_OFFLINE);

    isolator->begin_gameplay_session("test_song");
    ARK_CHECK(run("assert(ark.replay.start_playback(_G.saved_replay_id, {launch_song=false, free_camera=true}))"));
    ARK_CHECK(isolator->should_force_result_not_saved("test_song"));
    ARK_CHECK(input_pipe->status().autoplay_active);

    // Advance to t=1500ms -> finger 101 is held, score checkpoint=3,000,000
    LiveGameplayState pb_live{};
    pb_live.active = true;
    pb_live.time_ms = 1500;
    modules.events().publish(GameplayFrameEvent{&pb_live});
    ARK_CHECK(run(R"LUA(
        local ps = ark.replay.get_playback_state()
        assert(ps.active and ps.free_camera)
        assert(ps.expected_score == 3000000 and ps.expected_combo == 1)
        assert(#ps.active_touches == 1 and ps.active_touches[1].id == 101)
    )LUA"));

    // Advance to t=2600ms -> finger 101 ended, finger 102 held, score checkpoint=6,500,000
    pb_live.time_ms = 2600;
    modules.events().publish(GameplayFrameEvent{&pb_live});
    ARK_CHECK(run(R"LUA(
        local ps = ark.replay.get_playback_state()
        assert(ps.expected_score == 6500000 and ps.expected_combo == 2)
        assert(#ps.active_touches == 1 and ps.active_touches[1].id == 102)
    )LUA"));

    // Rewind backwards to t=1200ms -> cursors & held fingers cleanly re-sync to finger 101!
    ARK_CHECK(run(R"LUA(
        assert(ark.replay.seek_playback(1200))
        local ps = ark.replay.get_playback_state()
        assert(ps.expected_score == 3000000 and ps.expected_combo == 1)
        assert(#ps.active_touches == 1 and ps.active_touches[1].id == 101)
        -- Reject NaN free camera pose & accept finite pose
        local bad_ok = ark.replay.set_free_camera_pose({ rot_x = 0/0 })
        assert(not bad_ok)
        assert(ark.replay.set_free_camera_pose({ pos_x=0, pos_y=50, pos_z=-120, rot_x=15, rot_y=0, rot_z=0 }))
        ark.replay.stop_playback()
        assert(not ark.replay.get_playback_state().active)
    )LUA"));
    ARK_CHECK(!input_pipe->status().autoplay_active);

    // 3. Real-Time Ghost / PB Pace Delta Engine + Auto-PB + HUD + Lua Listener
    MockNode* fake_scene = mock_ops->alloc_node("GameScene");
    const ArkNodeHandle root = cocos->register_scene_root(fake_scene, "GameScene");
    ARK_CHECK(run(R"LUA(
        ark.replay.set_auto_pb_ghost(true)
        ark.replay.set_ghost_hud_enabled(true)
        assert(ark.replay.is_auto_pb_ghost() and ark.replay.is_ghost_hud_enabled())
        _G.ghost_updates = 0
        _G.last_delta = 0
        _G.gl = ark.replay.on_ghost_update(function(p)
            _G.ghost_updates = _G.ghost_updates + 1
            _G.last_delta = p.score_delta
        end)
        assert(_G.gl > 0)
    )LUA", "ghost_mod"));

    modules.events().publish(ChartReadyEvent{RuntimeChartEvent{fake_scene, root, "test_song", 2, 7}});
    ARK_CHECK(run("local gp = ark.replay.get_ghost_pace(); assert(gp.active and gp.ghost_label == 'PB')", "ghost_mod"));

    LiveGameplayState live_ahead{};
    live_ahead.active = true;
    live_ahead.time_ms = 2100;
    live_ahead.score = 6750000; // Ghost at 2000ms was 6,500,000 -> +250,000 ahead
    live_ahead.combo = 2;
    live_ahead.max_pure = 2;
    modules.events().publish(GameplayFrameEvent{&live_ahead});

    ARK_CHECK(run(R"LUA(
        local p = ark.replay.get_ghost_pace()
        assert(p.active and p.score_delta == 250000 and p.pace_sign == 1 and p.pace_status == "ahead")
        assert(p.ghost_score == 6500000 and p.ex_delta == 0)
        assert(_G.ghost_updates >= 1 and _G.last_delta == 250000)
    )LUA", "ghost_mod"));

    ArkGhostPaceSnapshot cpace{};
    ARK_CHECK(capi->get_ghost_pace(&cpace));
    ARK_CHECK(cpace.active && cpace.score_delta == 250000 && cpace.pace_sign == 1);

    {
        const RuntimeSceneEvent sc{"GameScene", fake_scene, root, true};
        const RuntimeGameExitEvent ge{sc, nullptr, nullptr, nullptr, {}, 2};
        modules.events().publish(GameplayExitEvent{&ge});
    }
    ARK_CHECK(run("assert(not ark.replay.get_ghost_pace().active)", "ghost_mod"));
    host.shutdown();

    // Reload from disk in a fresh RuntimeHost instance (PB index & .arkrep persist across restart!)
    {
        RuntimeHost host2;
        const auto s2 = host2.start(make_replay_host_config(tmp_dir));
        ARK_CHECK(s2.error.empty() && host2.is_started());
        std::string err2;
        ARK_CHECK(host2.lua_host()->execute_script("verify.reload", 0,
            std::string("assert(ark.replay.get_pb('test_song', 2) == '") + pb_id + "')\n"
            "assert(#ark.replay.list('test_song', 2) == 1)\n", &err2));
        host2.shutdown();
    }

    fs::remove_all(tmp_dir, ec);
}

void test_lua_sdk_course_select_and_sample_mod_e2e() {
    using namespace ark::runtime;

    const fs::path tmp_dir = fs::temp_directory_path() / "ark_test_m6_5_lua";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);

    MockNodeOps* mock_ops = nullptr;
    RuntimeHost host;
    const auto summary = host.start(make_replay_host_config(tmp_dir, &mock_ops));
    ARK_CHECK(summary.error.empty() && host.is_started());

    auto& modules = host.module_registry();
    auto& loader = *host.loader();
    auto* cocos = modules.service<CocosBridge>();
    auto* lua = host.lua_host();
    ARK_CHECK(cocos && lua && mock_ops);

    modules.notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    lua->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    loader.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    // Attach CourseSelectScene & verify ark.CourseSelect + lifetime-bound SceneHandle
    MockNode* fake_cs = mock_ops->alloc_node("CourseSelectScene");
    const ArkNodeHandle cs_root = cocos->register_scene_root(fake_cs, "CourseSelectScene");
    modules.events().publish(SceneEnterEvent{RuntimeSceneEvent{"CourseSelectScene", fake_cs, cs_root, false}});
    modules.events().publish(PostSceneEnterEvent{RuntimeSceneEvent{"CourseSelectScene", fake_cs, cs_root, false}});

    const char* script = R"lua(
        assert(ark.modes.is_ready(), "modes not ready")
        assert(ark.replay.is_ready(), "replay not ready")

        -- Register custom course & verify ark.CourseSelect scene object
        local ok, err = ark.modes.register_course({
            id = "lua_dan:test_1",
            title = "Lua Test Dan",
            badge_label = "LUA-I",
            tier = 2,
            gauge_mode = "carryover",
            stages = {
                { song_id = "sayonarahatsukoi", difficulty = 2 },
                { random_pool = { { song_id = "fairytale", difficulty = 2 }, { song_id = "vexaria", difficulty = 2 } } },
            },
        })
        assert(ok, "register_course failed: " .. tostring(err))
        assert(ark.modes.select_course("lua_dan:test_1"))
        assert(ark.CourseSelect.valid)
        assert(ark.CourseSelect.Selection.course_id == "lua_dan:test_1")
        assert(ark.CourseSelect.List.course_count == 1)

        local ov_ok, ov_err = ark.modes.render_course_overlay({ width = 760, height = 420 })
        assert(ov_ok, "render_course_overlay failed: " .. tostring(ov_err))
        assert(ark.CourseSelect.Presentation.active)
        assert(ark.CourseSelect.Presentation.visible_courses == 1)

        -- Capture lifetime-bound handle
        _G.cs_handle = ark.scenes.of(ark.CourseSelect.root)
        assert(_G.cs_handle.valid)

        -- Custom modifier + conflict replacement
        assert(ark.modes.register_modifier({
            id = "lua_dan:hard_vision",
            name = "Hard Vision",
            category = "visual",
            affects_gameplay = true,
            conflict_group = "visibility",
            expose_in_settings = true,
        }))
        local m1, info1 = ark.modes.set_modifier_enabled("ark:sudden_plus", true, false)
        assert(m1 and type(info1) == "table")
        local m2, err2 = ark.modes.set_modifier_enabled("lua_dan:hard_vision", true, false)
        assert(not m2 and type(err2) == "string")
        local m3, info3 = ark.modes.set_modifier_enabled("lua_dan:hard_vision", true, true)
        assert(m3 and #info3.disabled_conflicts == 1 and info3.disabled_conflicts[1] == "ark:sudden_plus")

        -- Start course & check active run
        local sc_ok, sc_err = ark.modes.start_course("lua_dan:test_1", { seed = 99, auto_launch = false })
        assert(sc_ok, "start_course failed: " .. tostring(sc_err))
        local run = ark.modes.get_active_course()
        assert(run and run.active and run.stage_count == 2)
        assert(ark.modes.abort_course("done_test"))

        -- Replay & Ghost Lua API (served strictly by standalone ark_replay_ext via C-ABI v1.1)
        ark.replay.set_auto_record(true)
        assert(ark.replay.is_auto_record())
        assert(ark.replay.start_recording("sayonarahatsukoi", 2, 1))
        assert(ark.replay.is_recording())
        local rec_sum = ark.replay.stop_recording(true)
        assert(rec_sum and rec_sum.song_id == "sayonarahatsukoi")
        assert(ark.replay.get_pb("sayonarahatsukoi", 2) == rec_sum.replay_id)
        local g_ok = ark.replay.load_ghost(rec_sum.replay_id, "TEST-PB")
        assert(g_ok)
        assert(ark.replay.get_ghost_pace().active)
        ark.replay.clear_ghost()
    )lua";

    std::string lua_err;
    if (!lua->execute_script("lua_dan", 0, script, &lua_err)) {
        std::cerr << lua_err << '\n';
        ARK_CHECK(false);
    }

    // Exit CourseSelectScene -> captured lifetime-bound handle must invalidate & refuse writes!
    modules.events().publish(SceneExitPreEvent{RuntimeSceneEvent{"CourseSelectScene", fake_cs, cs_root, false}});
    modules.events().publish(SceneExitEvent{RuntimeSceneEvent{"CourseSelectScene", fake_cs, cs_root, false}});
    cocos->cleanup_scene(fake_cs, true);

    const char* stale_check = R"lua(
        assert(not _G.cs_handle.valid)
        local ok = pcall(function() _G.cs_handle.Presentation.native_ui_hidden = true end)
        assert(not ok, "stale CourseSelect handle should reject write")
    )lua";
    ARK_CHECK(lua->execute_script("lua_dan", 0, stale_check, &lua_err));

    // Execute showcase fixture mod `tests/fixtures/mods/course_replay_mod/main.lua` end-to-end
    const fs::path sample_path = fs::path("tests/fixtures/mods/course_replay_mod/main.lua");
    if (fs::exists(sample_path)) {
        if (!lua->execute_file("ark.course_replay_demo", 0, sample_path.string(), &lua_err)) {
            std::cerr << lua_err << '\n';
            ARK_CHECK(false);
        }
        ArkModApiExport mexp{};
        ARK_CHECK(loader.mod_bus().import_native_api("ark", "modes", ARK_MODES_API_VERSION, &mexp));
        const auto* mapi = static_cast<const ArkModesAPI*>(mexp.api_table);
        ARK_CHECK(mapi && mapi->course_count() > 0);
    }

    host.shutdown();
    fs::remove_all(tmp_dir, ec);
}


ARK_REGISTER_TEST(extensions, test_courses_modifiers_and_real_binary_rtti);
ARK_REGISTER_TEST(extensions, test_replay_recorder_playback_rewind_and_ghost_pace);
ARK_REGISTER_TEST(extensions, test_lua_sdk_course_select_and_sample_mod_e2e);

} // namespace ark::tests
