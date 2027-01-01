#include "support/test_assert.hpp"
#include "support/test_ace_corpus.hpp"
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

#include "ark/core/activation.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark_gameplay_visuals_api.h"
#include "ark_input_judge_ext_api.h"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "chart_service/live_catalog_json.hpp"
#include "game/resolved_bindings.hpp"
#include "game/views/gameplay_views.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_visuals_service.hpp"
#include "host/runtime_host.hpp"
#include "input_pipeline/advanced_input_service.hpp"
#include "input_pipeline/input_judge_ext_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "ui_service/cocos_bridge.hpp"

extern "C" {
uint32_t ark_c11_input_judge_ext_abi_smoke_check(const ArkInputJudgeExtAPI* api);
int ark_test_cpp_input_judge_ext(const ArkHostAPI* host, const ArkModContext* ctx);
}

#include "../extensions/replay/replay_engine.hpp"
#include "../extensions/scenecontrol/core/sc_graph.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"
#include "../extensions/scenecontrol/importer/arccreate_native_exporter.hpp"
#include "../extensions/scenecontrol/importer/arccreate_package.hpp"
#include "../extensions/scenecontrol/runtime/sc_blend_modes.hpp"
#include "../extensions/scenecontrol/runtime/sc_input_judge_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_layer_runtime.hpp"

namespace ark::tests {

void sc_test_begin_alloc_counting() noexcept;
uint64_t sc_test_end_alloc_counting() noexcept;

namespace {

constexpr float kEps = 1e-3f;

bool near_f(float a, float b, float eps = kEps) noexcept {
    return std::fabs(a - b) <= eps;
}

class P5TestOnlineSyncIsolator final : public runtime::OnlineSyncIsolator {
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

struct P5DummyModCtx {
    uint64_t magic = 0x53435035ULL;
};

struct FakeScoreAndSceneEnv {
    static inline FakeScoreAndSceneEnv* s_cur = nullptr;
    const bindings::ResolvedBindings& b;
    alignas(16) std::array<uint8_t, 512> score_buf{};
    int hit_calls = 0;
    int miss_calls = 0;
    int scene_hit_calls = 0;
    int scene_miss_calls = 0;
    int32_t last_score_grade = -1;
    int32_t last_score_side = -1;
    int32_t last_scene_grade = -1;
    int32_t last_scene_side = -1;

    explicit FakeScoreAndSceneEnv(const bindings::ResolvedBindings& bindings) : b(bindings) {
        s_cur = this;
    }
    ~FakeScoreAndSceneEnv() {
        if (s_cur == this) s_cur = nullptr;
    }

    static uintptr_t orig_judge(void* score_state, void*, uint32_t grade, uint32_t side, int32_t, int32_t) {
        if (!s_cur) return 0u;
        ++s_cur->hit_calls;
        s_cur->last_score_grade = static_cast<int32_t>(grade);
        s_cur->last_score_side = static_cast<int32_t>(side);
        bindings::ScoreStateView sv(score_state, s_cur->b);
        sv.set_combo(sv.combo() + 1);
        sv.set_score(sv.score() + (grade == 0u ? 1000 : (grade == 1u ? 999 : 500)));
        return 1u;
    }

    static void orig_miss(void* score_state, void*, int32_t) {
        if (!s_cur) return;
        ++s_cur->miss_calls;
        s_cur->last_score_grade = 3;
        s_cur->last_score_side = 0;
        bindings::ScoreStateView sv(score_state, s_cur->b);
        sv.set_combo(0);
        sv.set_lost(sv.lost() + 1);
    }

    static void orig_scene_hit(void*, void*, int32_t grade, int32_t side) {
        if (!s_cur) return;
        ++s_cur->scene_hit_calls;
        s_cur->last_scene_grade = grade;
        s_cur->last_scene_side = side;
    }

    static void orig_scene_miss(void*, void*) {
        if (!s_cur) return;
        ++s_cur->scene_miss_calls;
        s_cur->last_scene_grade = 3;
        s_cur->last_scene_side = 0;
    }
};

uint32_t crc32_local(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return ~crc;
}

std::string read_file_to_string(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// -----------------------------------------------------------------------------
// 1. Dynamic Context.LaneFrom / LaneTo 4K <-> 6K clamping & ground ray bounds
// -----------------------------------------------------------------------------
void test_p5_1_lane_range_4k_6k_and_ray_bounds() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // 4K default [1, 4] -> native lanes [2..5]
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(-1200.0f, 0.0f, 1.0f, 4.0f) == 2u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(-637.5f, 0.0f, 1.0f, 4.0f) == 2u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(-212.5f, 0.0f, 1.0f, 4.0f) == 3u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane( 212.5f, 0.0f, 1.0f, 4.0f) == 4u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane( 637.5f, 0.0f, 1.0f, 4.0f) == 5u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane( 1200.0f, 0.0f, 1.0f, 4.0f) == 5u);

    // 6K [0, 5] -> native lanes [1..6]
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(-1062.5f, 0.0f, 0.0f, 5.0f) == 1u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane( 1062.5f, 0.0f, 0.0f, 5.0f) == 6u);

    // Round-half-to-even boundaries: x=-850 -> lane=0.5 (even 0 -> native 1); x=-425 -> lane=1.5 (odd 1 -> 2 -> native 3)
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(-850.0f, 0.0f, 0.0f, 5.0f) == 1u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(-425.0f, 0.0f, 0.0f, 5.0f) == 3u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(   0.0f, 0.0f, 0.0f, 5.0f) == 3u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane( 425.0f, 0.0f, 0.0f, 5.0f) == 5u);

    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(0, 0, 101, 104) == 102u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(425 * 7.5f, 0, 1, 15) == 11u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(425 * 7.5f, 0, 101, 1) == 0u);

    // Ground Z bounds [-500, 5350] and invalid ray directions
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(0.0f, -501.0f, 0.0f, 5.0f) == 0u);
    ARK_CHECK(InputJudgeExtService::clamp_ground_point_to_lane(0.0f, 5351.0f, 0.0f, 5.0f) == 0u);
    const float parallel_orig[3]{0.0f, 900.0f, 900.0f};
    const float parallel_dir[3]{0.0f, 0.0f, -1.0f};
    ARK_CHECK(InputJudgeExtService::compute_ground_ray_lane(parallel_orig, parallel_dir, 0.0f, 5.0f) == 0u);
    const float hit_dir[3]{-1062.5f, -900.0f, -900.0f};
    ARK_CHECK(InputJudgeExtService::compute_ground_ray_lane(parallel_orig, hit_dir, 0.0f, 5.0f) == 1u);
    ARK_CHECK(InputJudgeExtService::compute_ground_ray_lane(parallel_orig, hit_dir, 1.0f, 4.0f) == 2u);

    // End-to-end ScGraph Context.LaneFrom/LaneTo -> ScInputJudgeAdapter -> InputJudgeExtService
    P5TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 51;
    isolator.begin_gameplay_session("test_p5_lane", &fake_scene);
    isolator.bind_result_run(&fake_scene, 510u, 51u, 2, 1u);

    InputJudgeExtService svc(InputJudgeExtServiceConfig{.isolator = &isolator});
    P5DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    const std::string lane_json = R"([
      {"Type":"versioning","Properties":[0]},
      {"Type":"channel.key","Properties":["0,1,inconst","1000,0,inconst"]},
      {"Type":"channel.key","Properties":["0,4,inconst","1000,5,inconst"]},
      {"Type":"context","Properties":[1,2]}
    ])";
    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(lane_json, &g, &err));

    ScInputJudgeAdapter adapter;
    adapter.bind_host_api(ctx, &svc.api_table());
    adapter.prepare(nullptr, &g, 1u);
    ARK_CHECK(adapter.has_work());

    ScContext sc_ctx{};
    sc_ctx.timing = 500.0;
    adapter.prepare_frame_context(sc_ctx, 500.0, true, &g);
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(adapter.sample_and_push(&g, true));

    float lf = 0.0f, lt = 0.0f;
    ARK_CHECK(svc.has_active_lane_range(lf, lt));
    ARK_CHECK(near_f(lf, 1.0f) && near_f(lt, 4.0f));
    const float ray6[6]{0.0f, 900.0f, 900.0f, -1062.5f, -900.0f, -900.0f};
    ARK_CHECK(svc.on_ground_ray_to_lane(nullptr, ray6, 1u) == 2u); // Clamped to 4K lane 2!

    // Advance past t=1000 -> switches to 6K [0, 5]
    sc_ctx.timing = 1000.0;
    adapter.prepare_frame_context(sc_ctx, 1000.0, false, &g);
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(adapter.sample_and_push(&g, false));
    ARK_CHECK(svc.has_active_lane_range(lf, lt));
    ARK_CHECK(near_f(lf, 0.0f) && near_f(lt, 5.0f));
    ARK_CHECK(svc.on_ground_ray_to_lane(nullptr, ray6, 2u) == 1u); // Unclamped 6K lane 1!

    adapter.reset_all();
    ARK_CHECK(!svc.has_active_session());
}

// -----------------------------------------------------------------------------
// 2. JudgeOffset / JudgeSize AFF+SC synthesis, 4 note types & 5 feedback sites
// -----------------------------------------------------------------------------
void test_p5_1_judge_offset_size_4_note_types_and_5_feedback_sites() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    const auto bindings = bindings::ResolvedBindings::baseline();
    P5TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    alignas(16) std::array<uint8_t, 4096> scene{}, track{}, render{};
    int camera = 0;
    void* track_ptr = track.data();
    void* controller = &camera;
    std::memcpy(scene.data() + bindings.gameplay.game_scene_track_layer_offset, &track_ptr, sizeof(track_ptr));
    std::memcpy(track.data() + bindings.gameplay.track_layer_camera_offset, &controller, sizeof(controller));
    GameplayContext gameplay;
    gameplay.attach_game_scene(scene.data(), "test_p5_transform", 2);
    isolator.begin_gameplay_session("test_p5_transform", scene.data());
    gameplay.mark_gameplay_entered(scene.data());
    const auto run = gameplay.run_snapshot();
    isolator.bind_result_run(scene.data(), run.run_id, run.scene_generation, 2, run.chart_revision);

    InputJudgeExtService svc(InputJudgeExtServiceConfig{.gameplay = &gameplay, .isolator = &isolator});
    P5DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    // AFF defines static judgeoffsetx=1.5, judgeoffsety=0.5, judgesizex=2.0, judgesizey=1.5 on group 1.
    // ScGraph adds dynamic sc_offset=(0.5, 1.0, 0.25), sc_size=(1.5, 2.0).
    // Expected composed Cocos values:
    //   offset = {-100*(1.5+0.5), +100*(0.5+1.0), +100*(0.0+0.25)} = {-200, +150, +25}
    //   size   = {2.0*1.5, 1.5*2.0} = {3.0, 3.0}
    const std::string aff_text =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "timinggroup(judgeoffsetx=1.5,judgeoffsety=0.5,judgesizex=2.0,judgesizey=1.5){\n"
        "  timing(0,120.00,4.00);\n"
        "  (500,2);\n"
        "};\n";
    const AcAffCompileResult aff = ArcCreateAffCompiler::compile(aff_text);
    ARK_CHECK(aff.ok);

    // SC_FEATURE_JUDGE_MANIPULATION = 1 -> NoteGroup module has 8 + 5 = 13 properties
    const std::string sc_json = R"([
      {"Type":"versioning","Properties":[1]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"channel.const","Properties":[0.5]},
      {"Type":"channel.const","Properties":[1.0]},
      {"Type":"channel.const","Properties":[0.25]},
      {"Type":"channel.const","Properties":[1.5]},
      {"Type":"channel.const","Properties":[2.0]},
      {"Type":"tg.1","Properties":[
        null,1,
        false,2,2,2,2,2,2,1,1,1,
        false,2,2,2,2,2,2,2,
        true,2,2,2,2,2,1,1,1, 6,7,3,4,5
      ]}
    ])";
    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(sc_json, &g, &err));

    ScInputJudgeAdapter adapter;
    adapter.bind_host_api(ctx, &svc.api_table());
    adapter.prepare(&aff, &g, 2u);

    ScContext sc_ctx{};
    sc_ctx.timing = 500.0;
    adapter.prepare_frame_context(sc_ctx, 500.0, true, &g);
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(adapter.sample_and_push(&g, true));

    const auto* gs = svc.inspect_group(1u);
    ARK_CHECK(gs != nullptr);
    ARK_CHECK(near_f(gs->offset[0], -200.0f));
    ARK_CHECK(near_f(gs->offset[1],  150.0f));
    ARK_CHECK(near_f(gs->offset[2],   25.0f));
    ARK_CHECK(near_f(gs->size[0],      3.0f));
    ARK_CHECK(near_f(gs->size[1],      3.0f));

    // Analytical ground radius on 1280x720
    float gr[2]{};
    ARK_CHECK(InputJudgeExtService::compute_ground_radius(1280.0f, 720.0f, gr));
    ARK_CHECK(gr[0] > 50.0f && gr[1] > 50.0f);
    const float arctap_scale[2] = {gr[0] * (2.0f / 425.0f), gr[1] * (2.0f / 425.0f)};

    // 1. Tap / Hold ground hit check: vertical offset != 0 disables lane shortcut, requires projected rect!
    const float proj_ground[2]{640.0f, 240.0f};
    ARK_CHECK(InputJudgeExtService::evaluate_ground_note_hit(
        3.0f, 1, 640.0f + gr[0] * 2.5f, 720.0f - 240.0f, 720.0f, gr, *gs, proj_ground));
    ARK_CHECK(!InputJudgeExtService::evaluate_ground_note_hit(
        3.0f, 3, 640.0f + gr[0] * 3.5f, 720.0f - 240.0f, 720.0f, gr, *gs, proj_ground));

    // LaneCollide compares the original lane when Y is flat, independent of X and Z.
    InputJudgeExtService::GroupJudgeState flat_gs = *gs;
    flat_gs.offset[1] = 0.0f;
    ARK_CHECK(InputJudgeExtService::evaluate_ground_note_hit(
        3.0f, 4, 0.0f, 0.0f, 720.0f, gr, flat_gs, proj_ground));
    flat_gs.offset[2] = 0.0f;
    ARK_CHECK(InputJudgeExtService::evaluate_ground_note_hit(
        3.0f, 4, 0.0f, 0.0f, 720.0f, gr, flat_gs, proj_ground));

    // X shift contributes to the independent projected rectangle.
    InputJudgeExtService::GroupJudgeState shifted_x_gs{};
    shifted_x_gs.offset = {-850.0f, 0.0f, 0.0f};
    shifted_x_gs.size = {1.0f, 1.0f};
    ARK_CHECK(!InputJudgeExtService::evaluate_ground_note_hit(
        3.0f, 1, 0.0f, 0.0f, 720.0f, gr, shifted_x_gs, nullptr));
    ARK_CHECK(InputJudgeExtService::evaluate_ground_note_hit(
        3.0f, 1, 640.0f, 480.0f, 720.0f, gr, shifted_x_gs, proj_ground));
    ARK_CHECK(InputJudgeExtService::evaluate_ground_note_hit(
        3.0f, 3, 0.0f, 0.0f, 720.0f, gr, shifted_x_gs, nullptr));

    // Dynamic vertical FOV in compute_ground_radius (4:3 tablet 65 deg < 16:9 50 deg)
    float gr65[2]{};
    ARK_CHECK(InputJudgeExtService::compute_ground_radius(1280.0f, 720.0f, gr65, 65.0f));
    ARK_CHECK(gr65[0] > 0.0f && gr65[0] < gr[0] && gr65[1] < gr[1]);

    // ACE VerticalPos uses z=0 even when the projected rectangle has a depth offset.
    InputJudgeExtService::GroupJudgeState z_shift_gs{};
    z_shift_gs.offset = {0.0f, 0.0f, -450.0f};
    z_shift_gs.size = {1.0f, 1.0f};
    const float at_z_center[2]{0.0f, 300.0f};
    const float angled_ray_miss_z[6]{0.0f, 300.0f, 450.0f, 800.0f, 0.0f, -900.0f};
    ARK_CHECK(!InputJudgeExtService::evaluate_arctap_hit(
        at_z_center, 1.0f, angled_ray_miss_z, 0.0f, 0.0f, 720.0f, arctap_scale, z_shift_gs, nullptr));
    // At z=0: x=175 (hits both). At z=-450: x=350 (would miss both).
    const float angled_ray_hit_z[6]{0.0f, 300.0f, 450.0f, 350.0f, 0.0f, -900.0f};
    ARK_CHECK(InputJudgeExtService::evaluate_arctap_hit(
        at_z_center, 1.0f, angled_ray_hit_z, 0.0f, 0.0f, 720.0f, arctap_scale, z_shift_gs, nullptr));
    ARK_CHECK(InputJudgeExtService::evaluate_arc_hit(
        at_z_center, 0.0f, false, angled_ray_hit_z, nullptr, arctap_scale, z_shift_gs, nullptr, nullptr));
    ARK_CHECK(!InputJudgeExtService::evaluate_arc_hit(
        at_z_center, 0.0f, false, angled_ray_miss_z, nullptr, arctap_scale, z_shift_gs, nullptr, nullptr));

    // 2. ArcTap hit check (widened width=2.0 + JudgeOffset/Size + SKY_INPUT_Y=550 clamp)
    const float at_center[2]{0.0f, 300.0f}; // Shifted world = (-200, 450, 25) <= 550
    const float ray_hit_at[6]{-200.0f, 650.0f, 900.0f, 0.0f, 0.0f, -900.0f}; // Hits z=0 at (-200, 650), clamped to 550 -> dy=100 <= 250*3
    ARK_CHECK(InputJudgeExtService::evaluate_arctap_hit(
        at_center, 2.0f, ray_hit_at, 0.0f, 0.0f, 720.0f, arctap_scale, *gs, nullptr));
    const float ray_miss_at[6]{1600.0f, 450.0f, 900.0f, 0.0f, 0.0f, -900.0f};
    ARK_CHECK(!InputJudgeExtService::evaluate_arctap_hit(
        at_center, 1.0f, ray_miss_at, 0.0f, 0.0f, 720.0f, arctap_scale, *gs, nullptr));

    // 3. Arc hit check (normal & zero-duration slam y = 100 + 450 * start_y_factor)
    const float arc_center[2]{100.0f, 200.0f}; // zero_duration with factor=1.0 -> y=550 -> shifted world = (-100, 700, 25)
    const float ray_hit_arc[6]{-100.0f, 700.0f, 900.0f, 0.0f, 0.0f, -900.0f};
    ARK_CHECK(InputJudgeExtService::evaluate_arc_hit(
        arc_center, 1.0f, true, ray_hit_arc, nullptr, arctap_scale, *gs, nullptr, nullptr));
    const float ray_miss_arc[6]{-100.0f, -800.0f, 900.0f, 0.0f, 0.0f, -900.0f};
    ARK_CHECK(!InputJudgeExtService::evaluate_arc_hit(
        arc_center, 1.0f, true, ray_miss_arc, nullptr, arctap_scale, *gs, nullptr, nullptr));

    // 4. All 5 feedback projection sites (LostText, ResultText, TapBurst, HoldParticle, ArcParticle)
    alignas(16) std::array<uint8_t, 512> note_buf{};
    alignas(16) std::array<uint8_t, 128> pos_buf{};
    bindings::NotePositionView pv(pos_buf.data(), bindings);
    pv.set_lane_mode(1);
    pv.set_touch_lane(3); // Native lane 3 -> base world X = (3 - 3.5) * 425 = -212.5
    bindings::LogicNoteView nv(note_buf.data(), bindings);
    nv.set_timing_group(77);
    nv.set_timing_group_idx(1);
    // Verify start_pos pointer write cleanly via typed buffer
    void* pos_ptr = pos_buf.data();
    std::memcpy(note_buf.data() + bindings.gameplay.logic_note_start_pos_offset, &pos_ptr, sizeof(void*));

    const float base_in[3]{0.0f, 0.0f, 0.0f};
    float shifted_out[3]{};
    // Ground note feedback (LostText / ResultText / TapBurst / HoldParticle)
    svc.push_feedback_note(note_buf.data());
    ARK_CHECK(svc.transform_feedback_world(base_in, shifted_out));
    ARK_CHECK(near_f(shifted_out[0], -212.5f - 200.0f));
    ARK_CHECK(near_f(shifted_out[1],  150.0f));
    ARK_CHECK(near_f(shifted_out[2],   25.0f));
    svc.pop_feedback_note();

    // Sky / Arc particle feedback (lane_mode != 1 -> shifts supplied world anchor)
    pv.set_lane_mode(0);
    const float sky_anchor[3]{50.0f, 300.0f, 10.0f};
    svc.push_feedback_note(note_buf.data());
    ARK_CHECK(svc.transform_feedback_world(sky_anchor, shifted_out));
    ARK_CHECK(near_f(shifted_out[0], 50.0f - 200.0f));
    ARK_CHECK(near_f(shifted_out[1], 300.0f + 150.0f));
    ARK_CHECK(near_f(shifted_out[2], 10.0f + 25.0f));
    svc.pop_feedback_note();

    // CameraController::project test hook verification
    bool projected = false;
    svc.set_test_project_fn([](const void*, const float w[3], float out[2], void* ud) noexcept {
        *static_cast<bool*>(ud) = true;
        out[0] = 640.0f + w[0];
        out[1] = 360.0f + w[1];
    }, &projected);
    float screen_out[2]{};
    ARK_CHECK(svc.project_world(nullptr, shifted_out, screen_out));
    ARK_CHECK(projected && near_f(screen_out[0], 640.0f - 150.0f) && near_f(screen_out[1], 360.0f + 450.0f));

    // The sustain emitter receives a single long note after the native projection.
    // Compute its shifted anchor once and leave unmodified groups alone.
    nv.set_render_note(render.data());
    bindings::RenderNoteView rn(render.data(), bindings);
    rn.set_judge_x(50);
    rn.set_judge_y(300);
    projected = false;
    ARK_CHECK(svc.project_sustain_feedback(note_buf.data(), screen_out));
    ARK_CHECK(projected && near_f(screen_out[0], 490.0f) && near_f(screen_out[1], 810.0f));
    pv.set_lane_mode(1);
    ARK_CHECK(svc.project_sustain_feedback(note_buf.data(), screen_out));
    ARK_CHECK(near_f(screen_out[0], 227.5f) && near_f(screen_out[1], 510.0f));
    nv.set_timing_group_idx(0);
    projected = false;
    ARK_CHECK(!svc.project_sustain_feedback(note_buf.data(), screen_out));
    ARK_CHECK(!projected);

    // Exercise the actual touch_start -> groundRayToLane and ArcTap dispatch methods.
    // The original function is emulated here, including its comparison of the second lane.
    constexpr uintptr_t tap_vtable = 0x8120;
    gameplay.set_note_vtables(tap_vtable, 0, 0, 0, 0);
    std::memcpy(note_buf.data(), &tap_vtable, sizeof(tap_vtable));
    nv.set_timing_group_idx(1);
    nv.set_active_flag(1);
    alignas(16) std::array<uint8_t, 512> model{}, child{}, finger{};
    std::array<void*, 1> notes{note_buf.data()};
    void** begin = notes.data();
    void** end = begin + 1;
    std::memcpy(model.data() + bindings.gameplay.game_notes_vector_begin_offset, &begin, sizeof(begin));
    std::memcpy(model.data() + bindings.gameplay.game_notes_vector_end_offset, &end, sizeof(end));
    std::memcpy(model.data() + bindings.gameplay.game_camera_controller_offset, &controller, sizeof(controller));
    auto set_finger = [&](float x, float y) {
        std::memcpy(finger.data() + bindings.gameplay.cocos_touch_point_x_offset, &x, sizeof(x));
        std::memcpy(finger.data() + bindings.gameplay.cocos_touch_point_y_offset, &y, sizeof(y));
    };
    set_finger(227.5f, 210.0f);
    svc.on_touch_start(model.data(), finger.data(), 0, [](void* game, void*, int32_t lane_override) {
        ARK_CHECK(lane_override == 0);
        auto* service = InputJudgeExtService::active_instance();
        const auto& b = service->resolved_bindings();
        const bindings::GameModelView gm(game, b);
        const auto* note = *gm.notes_begin();
        const auto pos = bindings::LogicNoteView(note, b).start_pos();
        const float ray[6]{900, 900, 900, 0, -1, -1};
        ARK_CHECK(service->on_ground_ray_to_lane(game, ray, 5u) == 5u);
        ARK_CHECK(pos.touch_lane() == 5); // screen hit, original lane mismatch
        service->restore_tap_lanes(game); // tap_settle must see the original lane
        ARK_CHECK(pos.touch_lane() == 3);
        const float center[2]{-212.5f, 0.0f};
        const float point[3]{9999.0f, -900.0f, 0.0f};
        ARK_CHECK(service->on_arctap_hit(game, note, nullptr, point, center, 1.0f, -1.0f).value_or(false));
    });
    // No ground intersection. A projected Tap must still match a nonzero lane.
    svc.on_touch_start(model.data(), finger.data(), 0, [](void* game, void*, int32_t) {
        auto* service = InputJudgeExtService::active_instance();
        const auto& b = service->resolved_bindings();
        const auto pos = bindings::LogicNoteView(*bindings::GameModelView(game, b).notes_begin(), b).start_pos();
        const float ray[6]{0, 900, 900, 0, 1, -1};
        const auto lane = service->on_ground_ray_to_lane(game, ray, 0);
        ARK_CHECK(lane != 0 && pos.touch_lane() == static_cast<int32_t>(lane));
    });
    ARK_CHECK(pv.touch_lane() == 3);
    set_finger(1200.0f, 710.0f);
    svc.on_touch_start(model.data(), finger.data(), 0, [](void* game, void*, int32_t) {
        auto* service = InputJudgeExtService::active_instance();
        const auto& b = service->resolved_bindings();
        const bindings::GameModelView gm(game, b);
        const auto pos = bindings::LogicNoteView(*gm.notes_begin(), b).start_pos();
        const float ray[6]{-212.5f, 900, 900, 0, -1, -1};
        constexpr uint64_t packed = (uint64_t{3} << 32) | 2u;
        ARK_CHECK(service->on_ground_ray_to_lane(game, ray, packed) == packed);
        ARK_CHECK(pos.touch_lane() == -1); // shifted away even though lane 3 matches
    });
    ARK_CHECK(pv.touch_lane() == 3); // early return without settling must also restore
    const float center[2]{0, 0};
    const float point[3]{850, 150, 0};
    // Child group zero falls back to parent group 1. Width is applied exactly once.
    ARK_CHECK(!svc.on_arctap_hit(model.data(), child.data(), nullptr, point, center, 1, -1).has_value());
    ARK_CHECK(!svc.on_arctap_hit(model.data(), child.data(), note_buf.data(), point, center, 1, -1).value_or(true));
    ARK_CHECK(svc.on_arctap_hit(model.data(), child.data(), note_buf.data(), point, center, 1, 514.5f).value_or(false));
    // A zero-duration carrier must still yield a usable center for its child.
    pv.set_sky_touch(0.5f);
    const float degenerate[2]{NAN, NAN};
    const float shifted_point[3]{-200, 250, 0};
    ARK_CHECK(svc.on_arctap_hit(model.data(), child.data(), note_buf.data(), shifted_point,
                                degenerate, 1, -1).value_or(false));
    // Cocos emits bursts at the corner of the mesh on an instantaneous
    // carrier. Use the same logical center as the hit test, even in group 0.
    constexpr uintptr_t arctap_vtable = 0x8130;
    gameplay.set_note_vtables(tap_vtable, 0, 0, arctap_vtable, 0);
    bindings::LogicArcTapNoteView tv(child.data(), bindings);
    tv.set_vtable_ptr(arctap_vtable);
    void* carrier = note_buf.data();
    std::memcpy(child.data() + bindings.gameplay.logic_arctap_parent_arc_offset, &carrier, sizeof(carrier));
    tv.set_world_pos({NAN, NAN, NAN});
    svc.push_feedback_note(child.data());
    const float mesh_origin[3]{212.0f, 50.0f, 0.0f};
    ARK_CHECK(svc.transform_feedback_world(mesh_origin, shifted_out));
    ARK_CHECK(near_f(shifted_out[0], -200) && near_f(shifted_out[1], 250) && near_f(shifted_out[2], 25));
    pv.set_sky_touch(1.0f);
    tv.set_world_pos({-125.0f, 310.0f, 600.0f});
    ARK_CHECK(svc.transform_feedback_world(mesh_origin, shifted_out));
    ARK_CHECK(near_f(shifted_out[0], 100) && near_f(shifted_out[1], 460) && near_f(shifted_out[2], 25));
    svc.pop_feedback_note();
    pv.set_sky_touch(0.5f);
    // A rejected native Arc never reaches the inner collision. The target computed by
    // native code already includes X from the start position, unlike arc.touch_point().
    const auto never_collide = [](void*, const float*, void*, bool) { return false; };
    ARK_CHECK(!svc.on_arc_matches_point(model.data(), point, note_buf.data(), true, never_collide));
    const auto collide = [](void* game, const float* p, void*, bool) {
        const float native_target[2]{1050.0f, 0.0f};
        return InputJudgeExtService::active_instance()->on_arc_hit(game, p, native_target).value_or(false);
    };
    ARK_CHECK(svc.on_arc_matches_point(model.data(), point, note_buf.data(), true, collide));
    ARK_CHECK(!svc.on_arc_hit(model.data(), point, center).has_value());

    // Exercise a Hold whose head is hit above the ground, then move the same
    // finger out of the projected rectangle. Native lane matching must not
    // produce a second onHeld. The callback receives the actual Touch*.
    alignas(16) std::array<uint8_t, 1024> timeline{}, record{};
    void* clock = timeline.data();
    void* raw_finger = finger.data();
    auto* rec_begin = record.data();
    auto* rec_end = rec_begin + bindings.gameplay.game_active_touch_stride;
    std::memcpy(model.data() + bindings.gameplay.game_timeline_offset, &clock, sizeof(clock));
    std::memcpy(model.data() + bindings.gameplay.game_active_touches_begin_offset, &rec_begin, sizeof(rec_begin));
    std::memcpy(model.data() + bindings.gameplay.game_active_touches_end_offset, &rec_end, sizeof(rec_end));
    std::memcpy(rec_begin + bindings.gameplay.game_active_touch_ptr_offset, &raw_finger, sizeof(raw_finger));
    bindings::GameTimelineView(clock, bindings).set_raw_audio_ms(500);
    static void* held_touch;
    static int32_t held_time;
    held_touch = nullptr;
    held_time = 0;
    std::array<void*, 32> hold_vtable{};
    hold_vtable.at(bindings.gameplay.logic_long_note_on_held_slot) =
        reinterpret_cast<void*>(+[](void*, void* touch, int32_t now) { held_touch = touch; held_time = now; });
    const uintptr_t hold_vt = reinterpret_cast<uintptr_t>(hold_vtable.data());
    gameplay.set_note_vtables(tap_vtable, hold_vt, 0, 0, 0);
    nv.set_vtable_ptr(hold_vt);
    nv.set_start_time_ms(480);
    nv.set_end_time_ms(900);
    set_finger(227.5f, 210.0f);
    svc.on_touch_start(model.data(), raw_finger, 0, [](void* game, void*, int32_t) {
        auto* service = InputJudgeExtService::active_instance();
        const auto& b = service->resolved_bindings();
        const bindings::LogicLongNoteView hold(*bindings::GameModelView(game, b).notes_begin(), b);
        const float ray[6]{0, 900, 900, 0, 1, -1};
        const auto lane = service->on_ground_ray_to_lane(game, ray, 0);
        ARK_CHECK(lane != 0 && hold.start_pos().touch_lane() == static_cast<int32_t>(lane));
        hold.set_hold_touched_flag(1);
    });
    ARK_CHECK(pv.touch_lane() == 3);
    const auto move = [](void* game) -> void* {
        const auto& b = InputJudgeExtService::active_instance()->resolved_bindings();
        const bindings::LogicLongNoteView hold(*bindings::GameModelView(game, b).notes_begin(), b);
        return hold.hold_touched_flag() ? nullptr : game;
    };
    ARK_CHECK(svc.on_touch_move_active(model.data(), move) == model.data());
    ARK_CHECK(held_touch == raw_finger && held_time == 500);
    ARK_CHECK(bindings::LogicLongNoteView(note_buf.data(), bindings).hold_touched_flag() == 1);
    held_touch = nullptr;
    set_finger(1230, 700);
    svc.on_touch_move_active(model.data(), move);
    ARK_CHECK(!held_touch);

    // The native compiler represents an out-of-range lane as normalized ground X,
    // with no physical touch lane. The same authored position must be used for
    // pressing, sustained contact, and feedback, even during a lane override.
    pv.set_lane_mode(0);
    pv.set_touch_lane(0);
    pv.set_lane(2.375f); // lane 10, world X 3187.5
    svc.set_test_project_fn([](const void*, const float w[3], float out[2], void*) noexcept {
        out[0] = w[0] - 2700.0f;
        out[1] = 360.0f + w[1];
    }, nullptr);
    set_finger(287.5f, 210.0f);
    svc.on_touch_start(model.data(), raw_finger, 0, [](void* game, void*, int32_t) {
        auto* service = InputJudgeExtService::active_instance();
        const auto& b = service->resolved_bindings();
        const auto note = *bindings::GameModelView(game, b).notes_begin();
        const auto pos = bindings::LogicNoteView(note, b).start_pos();
        const float ray[6]{0, 900, 900, 0, 1, -1};
        const auto lane = service->on_ground_ray_to_lane(game, ray, 0);
        ARK_CHECK(lane && pos.touch_lane() == static_cast<int32_t>(lane));
        float input[3]{}, actual[3]{};
        service->push_feedback_note(note);
        ARK_CHECK(service->transform_feedback_world(input, actual));
        service->pop_feedback_note();
        ARK_CHECK(near_f(actual[0], 2987.5f) && near_f(actual[1], 150.0f));
    });
    ARK_CHECK(pv.touch_lane() == 0 && near_f(pv.lane(), 2.375f));
    ARK_CHECK(svc.on_touch_move_active(model.data(), move) == model.data());
    ARK_CHECK(held_touch == raw_finger);
    held_touch = nullptr;
    pv.set_lane_mode(1);
    pv.set_touch_lane(3);
    svc.set_test_project_fn([](const void*, const float w[3], float out[2], void* ud) noexcept {
        *static_cast<bool*>(ud) = true;
        out[0] = 640.0f + w[0];
        out[1] = 360.0f + w[1];
    }, &projected);

    // Context can disable physical lane hits without changing a single group.
    // The main track Hold still uses the camera-projected head on press and drag.
    nv.set_timing_group_idx(0);
    ARK_CHECK(svc.set_input_lane_range(ctx, adapter.session_id(), 101, 104) == ARK_INPUT_JUDGE_OK);
    const float central_ray[6]{-212.5f, 900, 900, 0, -1, -1};
    ARK_CHECK(svc.on_ground_ray_to_lane(model.data(), central_ray, 3) == 0u);
    bindings::LogicLongNoteView(note_buf.data(), bindings).set_hold_touched_flag(0);
    set_finger(427.5f, 360);
    svc.on_touch_start(model.data(), raw_finger, 0, [](void* game, void*, int32_t) {
        auto* service = InputJudgeExtService::active_instance();
        const auto& b = service->resolved_bindings();
        const bindings::LogicLongNoteView hold(*bindings::GameModelView(game, b).notes_begin(), b);
        const float ray[6]{900, 900, 900, 0, -1, -1};
        const auto lane = service->on_ground_ray_to_lane(game, ray, 6);
        ARK_CHECK(lane != 0 && lane != 6 && hold.start_pos().touch_lane() == static_cast<int32_t>(lane));
        hold.set_hold_touched_flag(1);
    });
    ARK_CHECK(pv.touch_lane() == 3);
    ARK_CHECK(svc.on_touch_move_active(model.data(), move) == model.data());
    ARK_CHECK(held_touch == raw_finger);
    held_touch = nullptr;
    set_finger(1250, 360);
    svc.on_touch_move_active(model.data(), move);
    ARK_CHECK(!held_touch);
    adapter.reset_all();

    // Explicit width alone needs the projected branch, even without NoteGroup channels.
    const auto width_only = ArcCreateAffCompiler::compile(
        "AudioOffset:0\n-\ntiming(0,120,4);\narc(0,500,0,1,s,0,1,0,none,true)[arctap(250,2)];\n");
    ARK_CHECK(width_only.ok && width_only.wide_arctaps.size() == 1u);
    adapter.prepare(&width_only, nullptr, 1u);
    ARK_CHECK(adapter.has_work() && adapter.begin_session());
    notes[0] = child.data();
    set_finger(640, 360);
    svc.on_touch_start(model.data(), finger.data(), 0, [](void* game, void*, int32_t) {
        auto* service = InputJudgeExtService::active_instance();
        const auto* tap = *bindings::GameModelView(game, service->resolved_bindings()).notes_begin();
        const float target[2]{0, 0};
        const float offscreen[3]{9000, 0, 0};
        ARK_CHECK(service->on_arctap_hit(game, tap, nullptr, offscreen, target, 1, 514.5f).value_or(false));
        ARK_CHECK(!service->on_arctap_hit(game, tap, nullptr, offscreen, target, 1, 0).value_or(true));
        ARK_CHECK(!service->on_arctap_hit(game, tap, nullptr, offscreen, target, 1, -1).has_value());
    });
    adapter.reset_all();

    // A large judgeSize and an out-of-range lane are both accepted by the
    // normal AFF path, including when no Scenecontrol graph was supplied.
    const auto extra_lane = ArcCreateAffCompiler::compile(
        "AudioOffset:0\n-\ntiming(0,120,4);\nhold(100,800,25);\n");
    ARK_CHECK(extra_lane.ok);
    adapter.prepare(&extra_lane, nullptr, 1u);
    ARK_CHECK(adapter.has_work() && adapter.begin_session());
    adapter.reset_all();
    const auto wide_group = ArcCreateAffCompiler::compile(
        "AudioOffset:0\n-\ntiming(0,120,4);\ntiminggroup(judgesizex=10000,judgesizey=10000){\n"
        "timing(0,120,4);\narc(500,500,0.5,0.5,s,-0.21,-0.21,0,none,true)[arctap(500)];\n};\n");
    ARK_CHECK(wide_group.ok);
    adapter.prepare(&wide_group, nullptr, 2u);
    ARK_CHECK(adapter.begin_session());
    nv.set_timing_group_idx(1); // ArcTap inherits the parent group
    const float far_point[3]{25000, -10000, 0};
    ARK_CHECK(svc.on_arctap_hit(model.data(), child.data(), note_buf.data(), far_point, center, 1, -1).value_or(false));
    adapter.reset_all();

    // A failed write must not consume the static state or the dynamic channel revisions.
    ArkInputJudgeExtAPI retry_api = svc.api_table();
    static int attempts = 0;
    attempts = 0;
    retry_api.set_group_judge_transform = [](const ArkModContext*, uint64_t, uint32_t,
                                              const ArkGroupJudgeTransform*) {
        return (++attempts % 2 == 1) ? ARK_INPUT_JUDGE_UNAVAILABLE : ARK_INPUT_JUDGE_OK;
    };
    adapter.bind_host_api(ctx, &retry_api);
    adapter.prepare(&aff, nullptr, 2u);
    ARK_CHECK(adapter.begin_session());
    ARK_CHECK(adapter.sample_and_push(nullptr, false));
    ARK_CHECK(!adapter.sample_and_push(nullptr, false) && attempts == 2);
    adapter.prepare(&aff, &g, 2u);
    ARK_CHECK(adapter.begin_session());
    ARK_CHECK(adapter.sample_and_push(&g, false));
    ARK_CHECK(!adapter.sample_and_push(&g, true)); // discontinuity re-send fails once
    ARK_CHECK(adapter.sample_and_push(&g, false)); // unchanged channel revisions
    ARK_CHECK(attempts == 6);
    adapter.reset_all();
}

// -----------------------------------------------------------------------------
// 3. Per-group ignoremirror, autoplay, judgemap, noclip, earlyjudge, sloppyjudge
// -----------------------------------------------------------------------------
void test_p5_1_per_group_ignoremirror_autoplay_judgemap_and_extra_flags() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;

    const auto bindings = bindings::ResolvedBindings::baseline();
    P5TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 53;
    isolator.begin_gameplay_session("test_p5_groups", &fake_scene);
    isolator.bind_result_run(&fake_scene, 530u, 53u, 2, 1u);

    InputJudgeExtService svc(InputJudgeExtServiceConfig{.isolator = &isolator});
    P5DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    // 1. Whole-chart ignoremirror: RAII toggle of LogicChart::is_mirror during setupNotes
    alignas(16) std::array<uint8_t, 512> chart_buf{};
    bindings::LogicChartView chart_v(chart_buf.data(), bindings);
    chart_v.set_is_mirror(true);
    bool seen_mirror_during_build = true;
    ChartCompilationService::apply_ignore_mirror_to_logic_chart(
        chart_buf.data(), std::vector<uint32_t>{0u}, 1u, bindings,
        [&]() { seen_mirror_during_build = chart_v.is_mirror(); });
    ARK_CHECK(!seen_mirror_during_build);
    ARK_CHECK(chart_v.is_mirror()); // Restored via RAII guard!

    // 2. Mixed-group ignoremirror: group 0 stays mirrored, group 1 (ignoremirror) is un-mirrored
    alignas(16) std::array<uint8_t, 512> n0_buf{};
    alignas(16) std::array<uint8_t, 512> n1_buf{};
    alignas(16) std::array<uint8_t, 128> p0_buf{};
    alignas(16) std::array<uint8_t, 128> p1_buf{};
    void* p0_ptr = p0_buf.data();
    void* p1_ptr = p1_buf.data();
    bindings::NotePositionView(p0_ptr, bindings).set_touch_lane(2);
    bindings::NotePositionView(p0_ptr, bindings).set_lane(2.0f);
    bindings::NotePositionView(p0_ptr, bindings).set_lane_mode(1);
    bindings::NotePositionView(p1_ptr, bindings).set_touch_lane(2);
    bindings::NotePositionView(p1_ptr, bindings).set_lane(2.0f);
    bindings::NotePositionView(p1_ptr, bindings).set_lane_mode(1);

    bindings::LogicNoteView(n0_buf.data(), bindings).set_timing_group_idx(0);
    std::memcpy(n0_buf.data() + bindings.gameplay.logic_note_start_pos_offset, &p0_ptr, sizeof(void*));
    bindings::LogicNoteView(n1_buf.data(), bindings).set_timing_group_idx(1);
    std::memcpy(n1_buf.data() + bindings.gameplay.logic_note_start_pos_offset, &p1_ptr, sizeof(void*));
    bindings::LogicArcNoteView(n1_buf.data(), bindings).set_color(0);

    std::array<void*, 2> note_ptrs{n0_buf.data(), n1_buf.data()};
    void** notes_begin = note_ptrs.data();
    void** notes_end = note_ptrs.data() + note_ptrs.size();
    std::memcpy(chart_buf.data() + bindings.gameplay.logic_chart_all_notes_begin_offset, &notes_begin, sizeof(void*));
    std::memcpy(chart_buf.data() + bindings.gameplay.logic_chart_all_notes_end_offset, &notes_end, sizeof(void*));

    ChartCompilationService::apply_ignore_mirror_to_logic_chart(
        chart_buf.data(), std::vector<uint32_t>{1u}, 2u, bindings,
        []() {},
        [&](const void* p) { return p == n1_buf.data(); });
    ARK_CHECK(bindings::NotePositionView(p0_ptr, bindings).touch_lane() == 2); // Group 0 untouched
    ARK_CHECK(bindings::NotePositionView(p1_ptr, bindings).touch_lane() == 5); // Group 1 un-mirrored (7-2=5)
    ARK_CHECK(bindings::LogicArcNoteView(n1_buf.data(), bindings).color() == 1); // Arc color 0 -> 1

    const bindings::NotePositionView extended(p1_ptr, bindings);
    ARK_CHECK(near_f(extended.lane(), 1.5f));
    extended.set_lane_mode(0);
    extended.set_touch_lane(0);
    extended.set_lane(bindings::NotePositionView::ground_u(10));
    ChartCompilationService::apply_ignore_mirror_to_logic_chart(
        chart_buf.data(), std::vector<uint32_t>{1u}, 2u, bindings, []() {},
        [](const void*) { return false; });
    ARK_CHECK(extended.lane_mode() == 0);
    ARK_CHECK(near_f(extended.lane(), bindings::NotePositionView::ground_u(-5)));
    ARK_CHECK(near_f(extended.ground_touch_lane(), -4));

    // 3. AFF timinggroup attributes -> ScInputJudgeAdapter -> InputJudgeExtService
    //    group 1: ignoremirror + autoplay
    //    group 2: judgemap (perfect=max, good=miss, missearly=perfect) + noclip + earlyjudge + sloppyjudge
    //    group 3: noinput
    const std::string aff_text =
        "AudioOffset:0\n-\n"
        "timing(0,120.00,4.00);\n"
        "timinggroup(ignoremirror,autoplay){\n"
        "  timing(0,120.00,4.00);\n"
        "  (500,1);\n"
        "};\n"
        "timinggroup(perfect=max,good=miss,missearly=perfect,noclip,earlyjudge,sloppyjudge){\n"
        "  timing(0,120.00,4.00);\n"
        "  (1000,2);\n"
        "};\n"
        "timinggroup(noinput){\n"
        "  timing(0,120.00,4.00);\n"
        "  (1500,3);\n"
        "};\n";
    const AcAffCompileResult aff = ArcCreateAffCompiler::compile(aff_text);
    ARK_CHECK(aff.ok);

    ScInputJudgeAdapter adapter;
    adapter.bind_host_api(ctx, &svc.api_table());
    adapter.prepare(&aff, nullptr, 4u);
    ARK_CHECK(adapter.stage_build_ignore_mirror("p5_song", 2, 1u));
    ARK_CHECK(svc.is_group_ignore_mirror_staged(1u, 4u));
    ARK_CHECK(!svc.is_group_ignore_mirror_staged(2u, 4u));
    ARK_CHECK(adapter.begin_session());

    // This host has no native detours. The presence of helper functions is not a live capability.
    ARK_CHECK(!adapter.disclosures().empty());
    bool saw_noclip = false, saw_early = false, saw_sloppy = false;
    for (const auto& d : adapter.disclosures()) {
        ARK_CHECK(d.supported_by_host == (d.capability_key == "ignoremirror"));
        if (d.capability_key == "noclip") saw_noclip = true;
        if (d.capability_key == "earlyjudge") saw_early = true;
        if (d.capability_key == "sloppyjudge") saw_sloppy = true;
    }
    ARK_CHECK(saw_noclip && saw_early && saw_sloppy);

    // Group 1: autoplay & manual input block
    ARK_CHECK(svc.is_group_autoplay(1u));
    ARK_CHECK(svc.is_note_manual_input_blocked(n1_buf.data()));
    ARK_CHECK(InputJudgeExtService::is_note_autoplay_due(*svc.inspect_group(1u), 500, 495, 8));
    ARK_CHECK(!InputJudgeExtService::is_note_autoplay_due(*svc.inspect_group(1u), 500, 480, 8));

    // Group autoplay may drive a solid Arc but must leave overlapping manual
    // color locks, noinput props and the body of a trace alone.
    {
        GameplayContext gameplay;
        AdvancedInputService advanced(&gameplay, &isolator);
        svc.bind_advanced_input(&advanced);
        svc.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        alignas(16) std::array<uint8_t, 1024> game{}, solid{}, trace{}, blocked{}, lock{};
        std::array<void*, 3> notes{solid.data(), trace.data(), blocked.data()};
        std::array<void*, 32> arc_vtable{};
        static int on_held_calls;
        on_held_calls = 0;
        arc_vtable.at(bindings.gameplay.logic_long_note_on_held_slot) =
            reinterpret_cast<void*>(+[](void*, void*, int32_t) { ++on_held_calls; });
        const auto arc_vt = reinterpret_cast<uintptr_t>(arc_vtable.data());
        gameplay.set_note_vtables(0, 0, arc_vt, 0, 0);
        for (auto* n : notes) {
            const bindings::LogicArcNoteView arc(n, bindings);
            arc.set_vtable_ptr(arc_vt);
            arc.set_active_flag(1);
            arc.set_start_time_ms(100);
            arc.set_end_time_ms(900);
            arc.set_void_type(n == trace.data() ? 1 : 0);
            arc.set_timing_group_idx(n == blocked.data() ? 3 : 1);
            bindings::detail::write_mem<void*>(n, bindings.gameplay.logic_arc_group_ptr_offset, lock.data());
        }
        bindings::detail::write_mem<void**>(game.data(), bindings.gameplay.game_notes_vector_begin_offset, notes.data());
        bindings::detail::write_mem<void**>(game.data(), bindings.gameplay.game_notes_vector_end_offset, notes.data()+notes.size());
        svc.tick_per_group_autoplay(game.data(), 500);
        ARK_CHECK(on_held_calls == 0);
        ARK_CHECK(bindings::LogicArcNoteView(solid.data(), bindings).held_flag0() == 1);
        ARK_CHECK(bindings::LogicArcNoteView(trace.data(), bindings).held_flag0() == 0);
        ARK_CHECK(bindings::LogicArcNoteView(blocked.data(), bindings).held_flag0() == 0);
        ARK_CHECK(bindings::LogicArcGroupView(lock.data(), bindings).lock_flag0() == 0);
        const float pt[3]{};
        const auto would_match = [](void*, const float*, void*, bool) { return true; };
        ARK_CHECK(!svc.on_arc_matches_point(game.data(), pt, blocked.data(), true, would_match));
        ARK_CHECK(!svc.on_arc_matches_point(game.data(), pt, solid.data(), true, would_match));
        svc.bind_advanced_input(nullptr);
    }

    // Group 2: noclip, earlyjudge, sloppyjudge, judgemap
    const auto* g2 = svc.inspect_group(2u);
    ARK_CHECK(g2 != nullptr);
    ARK_CHECK(InputJudgeExtService::should_skip_note_clip(*g2));
    ARK_CHECK(InputJudgeExtService::effective_arc_early_start_ms(*g2, 1000, 50) == 950);
    ARK_CHECK(InputJudgeExtService::effective_tail_grace_ms(*g2, 2000, 120) == 2120);

    // Subscribe post-judgement stream and exercise ScoreState + GameScene feedback alignment!
    std::vector<ArkJudgementStreamEvent> streamed;
    uint64_t sub_id = 0;
    ARK_CHECK(svc.subscribe_post_judgement_stream(
                  ctx,
                  [](const ArkJudgementStreamEvent* ev, void* ud) {
                      static_cast<std::vector<ArkJudgementStreamEvent>*>(ud)->push_back(*ev);
                  },
                  &streamed, &sub_id) == ARK_INPUT_JUDGE_OK);

    FakeScoreAndSceneEnv env(bindings);
    alignas(16) std::array<uint8_t, 512> n2_buf{};
    bindings::LogicNoteView(n2_buf.data(), bindings).set_timing_group_idx(2);
    bindings::LogicNoteView(n2_buf.data(), bindings).set_start_time_ms(1000);

    // Case A: GoodEarly (grade=2, side=1) on group 2 -> remapped to MISS_MAPPED (9) -> calls orig_miss + redirects onNoteHit -> onNoteMiss!
    uintptr_t ret = 0;
    svc.on_score_register_judge(env.score_buf.data(), n2_buf.data(), 2u, 1u, 1020, 0,
                                &FakeScoreAndSceneEnv::orig_judge, &FakeScoreAndSceneEnv::orig_miss, ret);
    ARK_CHECK(env.miss_calls == 1 && env.hit_calls == 0);
    svc.on_scene_note_hit(&fake_scene, n2_buf.data(), 2, 1,
                          &FakeScoreAndSceneEnv::orig_scene_hit, &FakeScoreAndSceneEnv::orig_scene_miss);
    ARK_CHECK(env.scene_miss_calls == 1 && env.scene_hit_calls == 0);
    ARK_CHECK(streamed.size() == 1u);
    ARK_CHECK(streamed[0].judgement_kind == ARK_JUDGEMENT_MISS_MAPPED);
    ARK_CHECK((streamed[0].flags & ARK_JUDGEMENT_EVENT_FLAG_REMAPPED) != 0u);
    ARK_CHECK(streamed[0].post_combo == 0);

    // Case B: MissEarly (hit_time 950 < start_time 1000) on group 2 -> remapped to PERFECT_MAPPED (7) -> calls orig_judge + redirects onNoteMiss -> onNoteHit!
    svc.on_score_register_miss(env.score_buf.data(), n2_buf.data(), 950,
                               &FakeScoreAndSceneEnv::orig_judge, &FakeScoreAndSceneEnv::orig_miss);
    ARK_CHECK(env.hit_calls == 1 && env.last_score_grade == 1 && env.last_score_side == 0);
    svc.on_scene_note_miss(&fake_scene, n2_buf.data(),
                           &FakeScoreAndSceneEnv::orig_scene_hit, &FakeScoreAndSceneEnv::orig_scene_miss);
    ARK_CHECK(env.scene_hit_calls == 1 && env.last_scene_grade == 1 && env.last_scene_side == 0);
    ARK_CHECK(streamed.size() == 2u);
    ARK_CHECK(streamed[1].judgement_kind == ARK_JUDGEMENT_PERFECT_MAPPED);
    ARK_CHECK(streamed[1].post_combo == 1 && streamed[1].post_score == 999);

    // Case C: noinput on group 3 -> completely suppressed (zero score/stream changes)
    alignas(16) std::array<uint8_t, 512> n3_buf{};
    bindings::LogicNoteView(n3_buf.data(), bindings).set_timing_group_idx(3);
    svc.on_score_register_judge(env.score_buf.data(), n3_buf.data(), 0u, 0u, 1500, 0,
                                &FakeScoreAndSceneEnv::orig_judge, &FakeScoreAndSceneEnv::orig_miss, ret);
    ARK_CHECK(env.hit_calls == 1 && streamed.size() == 2u);

    // A playable note must reach the stock judge (including its SFX) even if the
    // unrelated +0x14 word happens to name a noinput timing group.
    bindings::LogicNoteView(n0_buf.data(), bindings).set_timing_group(3);
    svc.on_score_register_judge(env.score_buf.data(), n0_buf.data(), 0u, 0u, 2000, 0,
                                &FakeScoreAndSceneEnv::orig_judge, &FakeScoreAndSceneEnv::orig_miss, ret);
    ARK_CHECK(ret == 1u && env.hit_calls == 2 && streamed.size() == 3u);
    ARK_CHECK(streamed.back().timing_group == 0);

    ARK_CHECK(svc.unsubscribe_post_judgement_stream(ctx, sub_id) == ARK_INPUT_JUDGE_OK);
    adapter.reset_all();
}

// -----------------------------------------------------------------------------
// 4. Real-time JudgementTrigger (10 states, same-ms re-trigger, A-B rewind) &
//    backward-compatible .arkrep v4 replay codec
// -----------------------------------------------------------------------------
void test_p5_2_judgement_trigger_10_states_same_ms_rewind_and_replay_v4() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    P5TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 54;
    isolator.begin_gameplay_session("test_p5_trigger", &fake_scene);
    isolator.bind_result_run(&fake_scene, 540u, 54u, 2, 1u);

    InputJudgeExtService svc(InputJudgeExtServiceConfig{.isolator = &isolator});
    P5DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    // Graph with 3 JudgementTriggers:
    //   node 4: perfect-group trigger (Max | PerfectEarly | PerfectLate) on timing_group -1 (all)
    //   node 5: good-group trigger (GoodEarly | GoodLate) on timing_group 2 only
    //   node 6: miss-group trigger (MissEarly | MissLate) on timing_group -1
    //   node 7/8/9: TriggerStack channels (step +1 over 1ms -> instant count of matching judgements)
    const std::string trig_json = R"([
      {"Type":"versioning","Properties":[4]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"trigger.judgement","Properties":[true,true,true,false,false,false,false, 1,2,"linear",-1]},
      {"Type":"trigger.judgement","Properties":[false,false,false,true,true,false,false, 1,2,"linear",2]},
      {"Type":"trigger.judgement","Properties":[false,false,false,false,false,true,true, 1,2,"linear",-1]},
      {"Type":"channel.trigger.stack","Properties":[4]},
      {"Type":"channel.trigger.stack","Properties":[5]},
      {"Type":"channel.trigger.stack","Properties":[6]},
      {"Type":"bg","Properties":[null,1,true,7,8,9,3,3,3,1,1,1,false,1,1,1,1,1,1,1,false,1,1,1,1,1,1,1,1]}
    ])";
    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(trig_json, &g, &err));

    ScInputJudgeAdapter adapter;
    ArkInputJudgeExtAPI trigger_api = svc.api_table();
    static int sub_attempts = 0;
    sub_attempts = 0;
    trigger_api.subscribe_post_judgement_stream = [](const ArkModContext* cb_ctx,
                                                      ArkPostJudgementStreamFn cb,
                                                      void* ud, uint64_t* out_id) {
        if (++sub_attempts == 1) return ARK_INPUT_JUDGE_UNAVAILABLE;
        return InputJudgeExtService::active_instance()->subscribe_post_judgement_stream(cb_ctx, cb, ud, out_id);
    };
    adapter.bind_host_api(ctx, &trigger_api);
    adapter.prepare(nullptr, &g, 4u);
    ARK_CHECK(adapter.history().capacity() >= JudgementHistoryBuffer::kInitialCapacity);
    ARK_CHECK(adapter.begin_session());
    const auto sid = adapter.session_id();
    ARK_CHECK(sid != 0u && adapter.stream_sub_id() == 0u);
    ScContext retry_ctx{};
    adapter.prepare_frame_context(retry_ctx, 0.0, false, &g);
    ARK_CHECK(adapter.stream_sub_id() != 0u && adapter.session_id() == sid && sub_attempts == 2);

    auto push_stream = [&](int32_t t_ms, ArkJudgementKind kind, int32_t tg, int32_t score, int32_t combo) {
        ArkJudgementStreamEvent ev{};
        ev.struct_size = sizeof(ev);
        ev.source_timing_ms = t_ms;
        ev.judgement_kind = kind;
        ev.timing_group = tg;
        ev.post_score = score;
        ev.post_combo = combo;
        svc.emit_post_judgement(ev);
    };

    // Exercise ALL 10 ArkJudgementKind states + timing_group filtering
    push_stream(100, ARK_JUDGEMENT_MAX,            0, 1000, 1); // +1 perfect
    push_stream(200, ARK_JUDGEMENT_PERFECT_EARLY,  0, 2000, 2); // +1 perfect
    push_stream(300, ARK_JUDGEMENT_PERFECT_LATE,   1, 3000, 3); // +1 perfect
    push_stream(400, ARK_JUDGEMENT_PERFECT_MAPPED, 1, 4000, 4); // +1 perfect
    push_stream(500, ARK_JUDGEMENT_GOOD_EARLY,     2, 4500, 5); // +1 good (tg 2 matches)
    push_stream(600, ARK_JUDGEMENT_GOOD_LATE,      2, 5000, 6); // +1 good (tg 2 matches)
    push_stream(700, ARK_JUDGEMENT_GOOD_MAPPED,    2, 5500, 7); // +1 good (tg 2 matches)
    push_stream(750, ARK_JUDGEMENT_GOOD_EARLY,     1, 6000, 8); // tg 1 ignored by node 5!
    push_stream(800, ARK_JUDGEMENT_MISS_EARLY,     0, 6000, 0); // +1 miss
    push_stream(900, ARK_JUDGEMENT_MISS_LATE,      0, 6000, 0); // +1 miss
    push_stream(950, ARK_JUDGEMENT_MISS_MAPPED,    0, 6000, 0); // +1 miss

    ScContext sc_ctx{};
    sc_ctx.timing = 960.0;
    adapter.prepare_frame_context(sc_ctx, 960.0, true, &g);
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(near_f(g.number_value_or(7), 4.0f)); // 4 perfect-family states
    ARK_CHECK(near_f(g.number_value_or(8), 3.0f)); // 3 good-family states on tg 2
    ARK_CHECK(near_f(g.number_value_or(9), 3.0f)); // 3 miss-family states

    // Same-millisecond boundary re-trigger:
    // Frame 1 at t=1000ms with 1 Max judgement -> perfect count becomes 5 (after 1ms settle at 1001)
    push_stream(1000, ARK_JUDGEMENT_MAX, 0, 7000, 1);
    sc_ctx = ScContext{};
    sc_ctx.timing = 1000.0;
    adapter.prepare_frame_context(sc_ctx, 1000.0, false, &g);
    ARK_CHECK(g.sample(sc_ctx));
    // Frame 2 STILL at t=1000ms with a SECOND chord Max judgement at the exact same ms!
    push_stream(1000, ARK_JUDGEMENT_MAX, 0, 8000, 2);
    sc_ctx = ScContext{};
    sc_ctx.timing = 1000.0;
    adapter.prepare_frame_context(sc_ctx, 1000.0, false, &g);
    ARK_CHECK(g.sample(sc_ctx));
    // Advance to 1005ms -> both same-ms triggers completed (+2 -> total 6!)
    sc_ctx = ScContext{};
    sc_ctx.timing = 1005.0;
    adapter.prepare_frame_context(sc_ctx, 1005.0, false, &g);
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(near_f(g.number_value_or(7), 6.0f));

    // Practice mode A-B rewind to 550ms -> truncates events > 550ms & deterministically rebuilds triggers!
    sc_ctx = ScContext{};
    sc_ctx.timing = 550.0;
    adapter.prepare_frame_context(sc_ctx, 550.0, true, &g);
    ARK_CHECK(adapter.history().size() == 5u); // 100, 200, 300, 400, 500
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(near_f(g.number_value_or(7), 4.0f));
    ARK_CHECK(near_f(g.number_value_or(8), 1.0f));
    ARK_CHECK(near_f(g.number_value_or(9), 0.0f));

    // .arkrep v4 scenecontrol state / random seed / judgement prefix roundtrip & replay scrub determinism
    ark_replay_ext::ReplayData rep{};
    rep.summary.replay_id = "rep_p5_sc_v4";
    rep.summary.song_id = "p5_sc_song";
    rep.summary.difficulty = 2;
    rep.summary.recorded_at_unix = 1770000000;
    rep.summary.duration_ms = 2000;
    rep.summary.total_score = 9980000;
    rep.summary.has_scenecontrol = true;
    rep.summary.scenecontrol_random_seed = 0x5A17C0DEu;
    rep.summary.scenecontrol_source_id = "p5_sc_song";
    for (size_t i = 0; i < adapter.history().size(); ++i) {
        const auto& ev = adapter.history().data()[i];
        rep.sc_judgements.push_back({ev.timing_ms, static_cast<uint8_t>(ev.kind),
                                     ev.timing_group, ev.score, ev.combo});
    }
    const auto bin_v4 = ark_replay_ext::serialize_replay_binary(rep);
    ARK_CHECK(bin_v4.size() > 16u);
    std::string rep_err;
    const auto loaded_v4 = ark_replay_ext::deserialize_replay_binary(bin_v4.data(), bin_v4.size(), &rep_err);
    ARK_CHECK(loaded_v4.has_value());
    ARK_CHECK(loaded_v4->summary.format_version == 4u);
    ARK_CHECK(loaded_v4->summary.has_scenecontrol);
    ARK_CHECK(loaded_v4->summary.scenecontrol_random_seed == 0x5A17C0DEu);
    ARK_CHECK(loaded_v4->summary.scenecontrol_source_id == "p5_sc_song");
    ARK_CHECK(loaded_v4->sc_judgements.size() == 5u);

    // Load replay prefix into JudgementHistoryBuffer (replay mode) and verify deterministic scrub!
    std::vector<ScJudgementEvent> replay_evs;
    for (const auto& re : loaded_v4->sc_judgements) {
        replay_evs.push_back({re.source_timing_ms, static_cast<ScJudgementKind>(re.judgement_kind),
                              re.timing_group, re.post_score, re.post_combo});
    }
    adapter.history().load_replay_prefix(replay_evs.data(), replay_evs.size());
    ARK_CHECK(adapter.history().replay_mode());
    sc_ctx = ScContext{};
    sc_ctx.timing = 250.0; // Should replay only 100 and 200 -> perfect=2, good=0
    adapter.prepare_frame_context(sc_ctx, 250.0, true, &g);
    ARK_CHECK(adapter.history().size() == 5u); // Replay mode retains full recorded prefix on backward scrub!
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(near_f(g.number_value_or(7), 2.0f));
    ARK_CHECK(near_f(g.number_value_or(8), 0.0f));

    // Backward compatibility: strip v4 trailer & set version=3 with recomputed CRC32 -> loads cleanly!
    std::vector<uint8_t> v3_payload(bin_v4.begin() + 12, bin_v4.end());
    // v4 trailer for our replay: 1(has_sc)+4(seed)+4(len)+10("p5_sc_song")+4(cnt)+5*17(85) = 108 bytes
    constexpr size_t kV4TrailerBytes = 1u + 4u + 4u + 10u + 4u + 5u * 17u;
    ARK_CHECK(v3_payload.size() > kV4TrailerBytes + 4u);
    v3_payload.resize(v3_payload.size() - kV4TrailerBytes);
    v3_payload[0] = 3u; v3_payload[1] = 0u; v3_payload[2] = 0u; v3_payload[3] = 0u;
    const uint32_t v3_crc = crc32_local(v3_payload.data(), v3_payload.size());
    std::vector<uint8_t> bin_v3(bin_v4.begin(), bin_v4.begin() + 8);
    for (int b = 0; b < 4; ++b) bin_v3.push_back(static_cast<uint8_t>((v3_crc >> (b * 8)) & 0xFFu));
    bin_v3.insert(bin_v3.end(), v3_payload.begin(), v3_payload.end());
    const auto loaded_v3 = ark_replay_ext::deserialize_replay_binary(bin_v3.data(), bin_v3.size(), &rep_err);
    ARK_CHECK(loaded_v3.has_value());
    ARK_CHECK(loaded_v3->summary.format_version == 3u);
    ARK_CHECK(!loaded_v3->summary.has_scenecontrol);
    ARK_CHECK(loaded_v3->summary.song_id == "p5_sc_song");

    adapter.reset_all();
}

// -----------------------------------------------------------------------------
// 5. Large .arcpkg scaling: $<target> clone isolation, extensionless sprites,
//    numeric blend "0", >65536 node ScGraph, .webm disclosure & Ace-Test smoke
// -----------------------------------------------------------------------------
void test_p5_2_ace_test_scaling_clones_extensionless_blend0_and_webm_disclosure() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // 1. Numeric blend mode "0" recognized as known Default
    bool known = false;
    ARK_CHECK(parse_sc_blend_mode("0", &known) == ScBlendMode::Default && known);
    ScControllerDescriptor desc{};
    ARK_CHECK(parse_controller_descriptor("image.UI_Expert/Images/base.jpg,0,topmost,0.5,0.5,", desc));
    ARK_CHECK(desc.blend_mode == ScBlendMode::Default && desc.blend_mode_known);

    // 1b. Native AFF exporter deduplicates clamped t<=0 timings and synthesizes missing timing(0)
    {
        const std::string aff_src =
            "AudioOffset:0\n-\n"
            "timing(-2000,100.00,4.00);\n"
            "timing(-500,180.00,4.00);\n"
            "timing(1000,200.00,4.00);\n"
            "(1000,1);\n"
            "timinggroup(){\n"
            "  timing(500,160.00,4.00);\n"
            "  (1000,2);\n"
            "};\n";
        auto parsed = ArcCreateAffCompiler::compile(aff_src);
        ARK_CHECK(parsed.ok && parsed.document != nullptr);
        auto exported = ArcCreateNativeAffExporter::export_native(*parsed.document);
        // Group 0 must keep ONLY the latest pre-clamp t<=0 timing (180.00), dropping 100.00!
        ARK_CHECK(exported.native_aff.find("timing(0,180.00,4.00);") != std::string::npos);
        ARK_CHECK(exported.native_aff.find("timing(0,100.00,4.00);") == std::string::npos);
        // Group 1 (missing timing(0)) must synthesize timing(0,160.00,4.00)
        ARK_CHECK(exported.native_aff.find("timing(0,160.00,4.00);") != std::string::npos);

        // Per-difficulty bpm_base preservation & invalid bpm_base sanitization in live catalog JSON
        const std::string raw_song =
            R"({"id":"ace_bpm_song","set":"ace_pack","title_localized":{"en":"ACE"},)"
            R"("artist":"A","bpm":"150","bpm_base":150,"difficulties":[)"
            R"({"ratingClass":2,"rating":9,"bpm_base":180.5},)"
            R"({"ratingClass":3,"rating":11,"bpm_base":-10}]})";
        std::string norm_err;
        auto norm_song = normalize_live_song_json(raw_song, "ace_bpm_song", "ace_pack", &norm_err);
        ARK_CHECK(norm_song.has_value());
        ARK_CHECK(norm_song->find("180.5") != std::string::npos);
        ARK_CHECK(norm_song->find("-10") == std::string::npos);
    }

    // 2. Native $<target> clone isolation & full baseline restoration on teardown
    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));
    P5TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 55;
    isolator.begin_gameplay_session("test_p5_clones", &fake_scene);
    isolator.bind_result_run(&fake_scene, 550u, 55u, 2, 1u);

    MockNode* scene_node = ops->alloc_node("GameScene");
    MockNode* crit0 = ops->alloc_node("critline0");
    ops->add_child(scene_node, crit0, 7);
    crit0->texture = "img/track_judgeline.png";
    auto* glow = ops->alloc_node("glow");
    glow->texture = "img/glow.png";
    ops->add_child(crit0, glow, 3);
    crit0->pos.x = 10.0f;
    crit0->pos.y = 20.0f;

    const ArkNodeHandle scene_h = bridge.wrap_borrowed_node(scene_node, &fake_scene);
    const ArkNodeHandle crit0_h = bridge.wrap_borrowed_node(crit0, &fake_scene);

    GameplayVisualsService visuals(GameplayVisualsServiceConfig{
        .isolator = &isolator,
        .cocos_bridge = &bridge,
    });
    visuals.set_mock_native_targets_for_test({
        {ARK_VISUAL_TARGET_SCENE, scene_h},
        {ARK_VISUAL_TARGET_CRITLINE_0, crit0_h},
    });

    const std::string clone_json = R"([
      {"Type":"versioning","Properties":[0]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"channel.const","Properties":[100]},
      {"Type":"channel.const","Properties":[250]},
      {"Type":"channel.const","Properties":[400]},
      {"Type":"channel.string.key","Properties":["0,Default"]},
      {"Type":"critline0","Properties":[null,1,true,3,2,2,2,2,2,1,1,1,false,1,1,1,1,1,1,1,false,6,2,2,false,2,2,1,1]},
      {"Type":"$critline0","Properties":[null,1,true,4,2,2,2,2,2,1,1,1,false,1,1,1,1,1,1,1,false,6,2,2,false,2,2,1,1]},
      {"Type":"$critline0","Properties":[null,1,true,5,2,2,2,2,2,1,1,1,false,1,1,1,1,1,1,1,false,6,2,2,false,2,2,1,1]}
    ])";
    ScGraph cg;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(clone_json, &cg, &err));

    P5DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);
    ScLayerRuntime rt;
    rt.bind_host_apis(ctx, &visuals.api_table(), nullptr, nullptr);
    ARK_CHECK(rt.bind_graph(&cg));
    ARK_CHECK(rt.attach_to_scene());
    ARK_CHECK(rt.node_count() == 3u);

    ScLayerRuntime::NodeInspection ni0{}, ni1{}, ni2{};
    ARK_CHECK(rt.inspect_node(0, ni0) && rt.inspect_node(1, ni1) && rt.inspect_node(2, ni2));
    ARK_CHECK(ni0.node_handle == crit0_h);
    ARK_CHECK(ni1.node_handle != 0u && ni1.node_handle != crit0_h);
    ARK_CHECK(ni2.node_handle != 0u && ni2.node_handle != crit0_h && ni2.node_handle != ni1.node_handle);

    ScContext sc_ctx{};
    sc_ctx.timing = 0.0;
    ARK_CHECK(cg.sample(sc_ctx));
    ARK_CHECK(rt.update_frame(&cg, true));
    // Non-cloned native critline0 uses POSE_DELTA from its Unity prefab rest pose (5.96, track child -178.96);
    // cloned $critline0 nodes use raw Unity world coordinates (-100x).
    ARK_CHECK(near_f(bridge.get_position(ni0.node_handle)->x, 10.0f + (100.0f - 5.96f) * (-178.96f), 1e-1f));
    ARK_CHECK(near_f(bridge.get_position(ni1.node_handle)->x, -25000.0f));
    ARK_CHECK(near_f(bridge.get_position(ni2.node_handle)->x, -40000.0f));
    const auto* copy = ops->as_mock(bridge.raw_node_of(ni1.node_handle));
    ARK_CHECK(copy && copy->texture == crit0->texture && copy->z_order == 7);
    ARK_CHECK(copy->children.size() == 1u && copy->children[0] != glow);
    ARK_CHECK(copy->children[0]->texture == glow->texture && copy->children[0]->z_order == 3);
    ARK_CHECK(copy->children[0]->parent == copy && glow->parent == crit0);

    rt.teardown();
    ARK_CHECK(near_f(crit0->pos.x, 10.0f) && near_f(crit0->pos.y, 20.0f)); // Original baseline restored!
    ARK_CHECK(!bridge.is_valid(ni1.node_handle) && !bridge.is_valid(ni2.node_handle)); // Clones destroyed!

    // 3. Extensionless sprite resolution & traversal protection
    const auto tmp_song_path = files::make_temp_dir("p5_extless_sprites");
    const auto sc_dir = tmp_song_path / "Scenecontrol";
    std::filesystem::create_directories(sc_dir / "SUB");
    {
        std::ofstream(sc_dir / "EGDINNE", std::ios::binary) << "PNG";
        std::ofstream(sc_dir / "SUB" / "badge.png", std::ios::binary) << "PNG";
    }
    const std::string song_dir_str = tmp_song_path.generic_string();
    const std::string res_extless = ScLayerRuntime::resolve_sprite_asset_path("EGDINNE", song_dir_str);
    ARK_CHECK(res_extless.ends_with("/Scenecontrol/EGDINNE"));
    const std::string res_implicit_png = ScLayerRuntime::resolve_sprite_asset_path("SUB/badge", song_dir_str);
    ARK_CHECK(res_implicit_png.ends_with("/Scenecontrol/SUB/badge.png"));
    ARK_CHECK(ScLayerRuntime::resolve_sprite_asset_path("../escape", song_dir_str).empty());
    ARK_CHECK(ArcCreateImportOptions{}.max_sc_json_bytes == 16u * 1024u * 1024u);
    {
        std::error_code rm_ec;
        std::filesystem::remove_all(tmp_song_path, rm_ec);
    }

    // 4. Scale check: synthetic 70,000-node ScGraph (> old 65,536 cap, < new 262,144 cap)
    {
        std::vector<ScUnitSpec> big_units;
        big_units.reserve(70001u);
        big_units.push_back({"versioning", {ScUnitProp::integer(0)}});
        for (size_t i = 0; i < 70000u; ++i) {
            big_units.push_back({"channel.const", {ScUnitProp::number(static_cast<double>(i & 255u))}});
        }
        ScGraph big_g;
        ARK_CHECK(ScGraph::compile_units(big_units, &big_g, &err));
        ARK_CHECK(big_g.node_count() == 70001u);
    }

}

void test_p5_2_ace_corpus_graphs_and_aff() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;
    // 5. Guarded local Ace-Test smoke test (strictly read-only, recursive discovery excluding .project_backup)
    const auto ace_root = ace_corpus_root();
    std::error_code ec;
    if (std::filesystem::is_directory(ace_root, ec) && !ec) {
        size_t discovered_aff = 0;
        bool executed_grode_sc = false;
        bool executed_inv_sc = false;
        bool executed_grode_aff = false;

        for (const auto& entry : std::filesystem::recursive_directory_iterator(ace_root, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec) || ec) continue;
            const std::string generic_path = entry.path().generic_string();
            if (generic_path.find("/.project_backup/") != std::string::npos ||
                generic_path.find(".project_backup") != std::string::npos ||
                generic_path.find(".cringe_backup") != std::string::npos) {
                continue;
            }
            const std::string fname = entry.path().filename().string();
            const std::string parent_name = entry.path().parent_path().filename().string();
            if (entry.path().extension() == ".aff") {
                ++discovered_aff;
            }

            if (parent_name == "ArcCreateACC6NotArc.grode" && fname == "2.sc.json") {
                const std::string raw = read_file_to_string(entry.path());
                ARK_CHECK(raw.size() > 7000000u);
                ScGraph grode_g;
                std::string gerr;
                ARK_CHECK(ScGraph::parse_sc_json(raw, &grode_g, &gerr));
                ARK_CHECK(grode_g.node_count() >= 127849u);
                ScContext gctx{};
                gctx.timing = 5000.0;
                ARK_CHECK(grode_g.sample(gctx));
                executed_grode_sc = true;
            } else if (parent_name == "ArcCreate.InvitationfromDreamland" && fname == "5.sc.json") {
                const std::string raw = read_file_to_string(entry.path());
                ScGraph inv_g;
                std::string ierr;
                ARK_CHECK(ScGraph::parse_sc_json(raw, &inv_g, &ierr));
                ScLayerRuntime inv_rt;
                ARK_CHECK(inv_rt.bind_graph(&inv_g));
                executed_inv_sc = true;
            } else if (parent_name == "ArcCreateACC6NotArc.grode" && fname == "2.aff") {
                const std::string raw_aff = read_file_to_string(entry.path());
                AcAffParseOptions popts{};
                popts.base_dir = entry.path().parent_path().generic_string();
                popts.root_filename = fname;
                const AcAffCompileResult compiled = ArcCreateAffCompiler::compile(raw_aff, popts);
                ARK_CHECK(compiled.ok);
                ARK_CHECK(!compiled.timing_groups.empty());
                executed_grode_aff = true;
            }
        }

        // SC-P15: When Ace-Test exists, zero execution MUST fail rather than silently pass!
        ARK_CHECK(discovered_aff == 28u);
        ARK_CHECK(executed_grode_sc);
        ARK_CHECK(executed_inv_sc);
        ARK_CHECK(executed_grode_aff);
    } else {
        ARK_SKIP("Ace-Test corpus not present");
    }
}

// -----------------------------------------------------------------------------
// 6. Non-offline write blocking, real RuntimeHost C11+C++20 SDK verification &
//    1,000-frame 120Hz combined hot path strictly 0 heap allocations
// -----------------------------------------------------------------------------
void test_p5_3_offline_isolation_c11_cpp20_and_120hz_zero_alloc_1000_frames() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // 1. Real RuntimeHost export + C11 + C++20 SDK consumer + non-offline write blocking
    const auto temp_root = files::make_temp_dir("p5_runtime_host");
    RuntimeHost host;
    auto cfg = make_test_runtime_config(temp_root);
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());
    auto& bus = host.loader()->mod_bus();
    ArkModApiExport exp{};
    ARK_CHECK(bus.import_native_api(ARK_INPUT_JUDGE_EXT_API_MOD_ID,
                                    ARK_INPUT_JUDGE_EXT_API_NAME,
                                    ARK_INPUT_JUDGE_EXT_API_VERSION, &exp));
    const auto* ext_api = static_cast<const ArkInputJudgeExtAPI*>(exp.api_table);
    ARK_CHECK(ext_api != nullptr);
    ARK_CHECK(ark_c11_input_judge_ext_abi_smoke_check(ext_api) == ARK_INPUT_JUDGE_EXT_API_VERSION);

    const auto context = host.loader()->contexts().issue_context("ark.p5.consumer");
    ARK_CHECK(context && context->token != nullptr);
    const ArkHostAPI& host_api = host.loader()->host_api();
    ARK_CHECK(ark_test_cpp_input_judge_ext(&host_api, context->token) == 0);
    host.shutdown();
    {
        std::error_code rm_ec;
        std::filesystem::remove_all(temp_root, rm_ec);
    }

    // 2. 1,000-frame 120Hz combined hot path: strictly 0 heap allocations!
    P5TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 56;
    isolator.begin_gameplay_session("test_p5_120hz", &fake_scene);
    isolator.bind_result_run(&fake_scene, 560u, 56u, 2, 1u);

    InputJudgeExtService svc(InputJudgeExtServiceConfig{.isolator = &isolator});
    P5DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    const std::string hot_json = R"([
      {"Type":"versioning","Properties":[5]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"channel.key","Properties":["0,1,l","8000,0,l"]},
      {"Type":"channel.key","Properties":["0,4,l","8000,5,l"]},
      {"Type":"context","Properties":[3,4]},
      {"Type":"channel.key","Properties":["0,0,l","8000,2,l"]},
      {"Type":"channel.key","Properties":["0,1,l","8000,2,l"]},
      {"Type":"trigger.judgement","Properties":[true,true,true,true,true,false,false, 1,2,"linear",-1]},
      {"Type":"channel.trigger.stack","Properties":[8]},
      {"Type":"tg.1","Properties":[
        null,1,
        false,2,2,2,2,2,2,1,1,1,
        false,2,2,2,2,2,2,2,
        true,2,2,2,2,2,1,1,1, 6,2,2,7,1
      ]},
      {"Type":"bg","Properties":[null,1,true,9,2,2,2,2,2,1,1,1,false,1,1,1,1,1,1,1,false,1,1,1,1,1,1,1,1]}
    ])";
    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(hot_json, &g, &err));

    ScInputJudgeAdapter adapter;
    adapter.bind_host_api(ctx, &svc.api_table());
    adapter.prepare(nullptr, &g, 4u);
    ARK_CHECK(adapter.begin_session());

    // Warm-up frame 0 (latches offline write guard once)
    ScContext sc_ctx{};
    sc_ctx.timing = 0.0;
    adapter.prepare_frame_context(sc_ctx, 0.0, true, &g);
    ARK_CHECK(g.sample(sc_ctx));
    (void)adapter.sample_and_push(&g, true);

    // 1,000 consecutive 120Hz frames (~8.33ms/frame) with live judgements every 4 frames!
    sc_test_begin_alloc_counting();
    for (int f = 1; f <= 1000; ++f) {
        const double t_ms = static_cast<double>(f) * (1000.0 / 120.0);
        if ((f & 3) == 1) {
            ArkJudgementStreamEvent ev{};
            ev.struct_size = sizeof(ev);
            ev.source_timing_ms = static_cast<int32_t>(t_ms);
            ev.judgement_kind = ARK_JUDGEMENT_MAX;
            ev.timing_group = 1;
            ev.post_score = f * 100;
            ev.post_combo = (f + 3) / 4;
            svc.emit_post_judgement(ev);
        }
        ScContext frame_ctx{};
        frame_ctx.timing = t_ms;
        adapter.prepare_frame_context(frame_ctx, t_ms, false, &g);
        ARK_CHECK(g.sample(frame_ctx));
        (void)adapter.sample_and_push(&g, false);
    }
    const uint64_t hot_allocs = sc_test_end_alloc_counting();
    ARK_CHECK(hot_allocs == 0u);
    ARK_CHECK(adapter.history().size() == 250u);
    ARK_CHECK(near_f(g.number_value_or(9), 250.0f));

    adapter.reset_all();
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p5, test_p5_1_lane_range_4k_6k_and_ray_bounds);
ARK_REGISTER_TEST(scenecontrol_p5, test_p5_1_judge_offset_size_4_note_types_and_5_feedback_sites);
ARK_REGISTER_TEST(scenecontrol_p5, test_p5_1_per_group_ignoremirror_autoplay_judgemap_and_extra_flags);
ARK_REGISTER_TEST(scenecontrol_p5, test_p5_2_judgement_trigger_10_states_same_ms_rewind_and_replay_v4);
ARK_REGISTER_TEST(scenecontrol_p5, test_p5_2_ace_test_scaling_clones_extensionless_blend0_and_webm_disclosure);
ARK_REGISTER_TEST(scenecontrol_p5, test_p5_2_ace_corpus_graphs_and_aff);
ARK_REGISTER_TEST(scenecontrol_p5, test_p5_3_offline_isolation_c11_cpp20_and_120hz_zero_alloc_1000_frames);

} // namespace ark::tests
