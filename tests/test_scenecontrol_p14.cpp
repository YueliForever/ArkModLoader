#include "support/test_assert.hpp"
#include "support/test_ace_corpus.hpp"
#include "support/test_dso.hpp"
#include "support/test_files.hpp"
#include "support/test_runtime_config.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ark_scenecontrol_api.h"
#include "chart_pipeline/chart_compilation_service.hpp"
#include "extensions/first_party_extensions.hpp"
#include "host/runtime_host.hpp"
#include "script_host/lua_script_host.hpp"
#include "../extensions/scenecontrol/compiler/sc_lua_compiler.hpp"
#include "../extensions/scenecontrol/core/sc_chart_build_plan.hpp"
#include "../extensions/scenecontrol/core/sc_chart_timeline.hpp"
#include "../extensions/scenecontrol/core/sc_graph.hpp"
#include "../extensions/scenecontrol/importer/arccreate_aff.hpp"
#include "../extensions/scenecontrol/runtime/sc_camera_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_fft_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_input_judge_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_layer_runtime.hpp"
#include "../extensions/scenecontrol/runtime/sc_notegroup_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_post_adapter.hpp"

namespace ark::tests {

void sc_test_begin_alloc_counting() noexcept;
uint64_t sc_test_end_alloc_counting() noexcept;

namespace {

std::string read_file_str(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

double percentile_ms(std::vector<double> samples, double p) noexcept {
    if (samples.empty()) return 0.0;
    std::sort(samples.begin(), samples.end());
    const size_t idx = std::min<size_t>(
        samples.size() - 1u,
        static_cast<size_t>(std::ceil((p / 100.0) * static_cast<double>(samples.size())) - 1.0));
    return samples[idx];
}

// -----------------------------------------------------------------------------
// P14-1: Heavy Real Ace-Test Charts Load Time, Arena Bounds, Zero-Alloc 120Hz
//        Hot Path & Frame-Time Percentiles (p50 / p95 / p99 < 8.333ms)
// -----------------------------------------------------------------------------
void test_p14_1_heavy_real_charts_load_time_zero_alloc_and_120hz_percentiles() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;
    namespace fs = std::filesystem;

    const auto ace_root = ace_corpus_root();
    if (!fs::exists(ace_root)) {
        ARK_SKIP("Ace-Test corpus not present");
    }

    struct HeavyTarget {
        const char* name;
        const char* rel_dir;
        const char* aff_name;
        const char* sc_name;
    };
    const HeavyTarget targets[] = {
        {"grode",               "ArcCreate.ACC6NotArc/ArcCreateACC6NotArc.grode",                  "2.aff", "2.sc.json"},
        {"taishou",             "ArcCreate.ACCNOTArcaea/ArcCreate.taishou",                        "0.aff", "0.sc.json"},
        {"FINALPHASEDELAYEDIT", "ArcCreate.ACCNOTArcaea/AkasakiDelay.FINALPHASEDELAYEDIT",         "3.aff", "3.sc.json"},
    };

    constexpr double kFrameBudget120HzMs = 1000.0 / 120.0; // 8.3333 ms
    constexpr int kBenchFrames = 240;                      // 2 full seconds at 120Hz

    for (const auto& tgt : targets) {
        const fs::path dir = ace_root / tgt.rel_dir;
        ARK_CHECK(fs::exists(dir / tgt.aff_name));
        ARK_CHECK(fs::exists(dir / tgt.sc_name));

        const std::string aff_text = read_file_str(dir / tgt.aff_name);
        const std::string sc_text = read_file_str(dir / tgt.sc_name);

        const auto t_load0 = std::chrono::steady_clock::now();
        AcAffParseOptions popts{};
        popts.base_dir = dir.generic_string();
        popts.root_filename = tgt.aff_name;
        const auto aff = ArcCreateAffCompiler::compile(aff_text, popts);
        ARK_CHECK(aff.ok && aff.document != nullptr);

        AcChartTimeline tl;
        tl.build(*aff.document);

        ScGraph g;
        std::string err;
        ARK_CHECK(ScGraph::parse_sc_json(sc_text, &g, &err));
        (void)g.apply_available_context(SC_CTX_ALL);

        ScCameraAdapter cam;
        cam.configure_aspect(16.0f / 9.0f);
        cam.bind_aff_cameras(aff.camera_events);
        cam.bind_graph(&g);

        const auto t_load1 = std::chrono::steady_clock::now();
        const double load_ms =
            std::chrono::duration<double, std::milli>(t_load1 - t_load0).count();

        // Warm-up frame at t=5000ms (discontinuity=true) to prime history/observe state
        ScContext ctx{};
        ctx.timing = 5000.0;
        ctx.bpm = tl.bpm_at(0, 5000.0);
        ctx.divisor = tl.divisor_at(0, 5000.0);
        ctx.floor = tl.floor_position_at(0, 5000.0);
        ctx.drop_rate = 5.0;
        ctx.screen_width = 1280.0;
        ctx.screen_height = 720.0;
        ctx.is_16_by_9 = 1.0;
        ctx.discontinuity = true;
        ARK_CHECK(g.sample(ctx));

        CameraMotionCursor cur;
        cur.bind(aff.camera_events);
        CameraMotionSample ms{};
        ExternalCameraInputs ext{};
        ArkCameraPose pose{};
        cur.sample(5000, false, ms);
        ARK_CHECK(cam.compose_pose(ms, ext, true, pose));

        // Pre-allocate timing sample buffer OUTSIDE allocation counting!
        std::vector<double> frame_ms;
        frame_ms.reserve(kBenchFrames);

        // Steady-state 120Hz hot-path benchmark: MUST perform STRICTLY 0 heap allocations!
        sc_test_begin_alloc_counting();
        for (int f = 1; f <= kBenchFrames; ++f) {
            const double t = 5000.0 + static_cast<double>(f) * kFrameBudget120HzMs;
            const auto f0 = std::chrono::steady_clock::now();

            ctx.timing = t;
            ctx.bpm = tl.bpm_at(0, t);
            ctx.divisor = tl.divisor_at(0, t);
            ctx.floor = tl.floor_position_at(0, t);
            ctx.discontinuity = false;

            const bool ok_s = g.sample(ctx);
            cur.sample(static_cast<int32_t>(t), false, ms);
            const bool ok_c = cam.compose_pose(ms, ext, false, pose);

            const auto f1 = std::chrono::steady_clock::now();
            frame_ms.push_back(std::chrono::duration<double, std::milli>(f1 - f0).count());
            if (!ok_s || !ok_c) {
                sc_test_end_alloc_counting();
                ARK_CHECK(ok_s && ok_c);
            }
        }
        const uint64_t hot_allocs = sc_test_end_alloc_counting();

        const double p50 = percentile_ms(frame_ms, 50.0);
        const double p95 = percentile_ms(frame_ms, 95.0);
        const double p99 = percentile_ms(frame_ms, 99.0);
        const double fmax = percentile_ms(frame_ms, 100.0);

        std::fprintf(stderr,
                     "[P14 PERF] %-20s nodes=%6zu events=%6zu load=%7.2fms | 120Hz p50=%.3fms p95=%.3fms p99=%.3fms max=%.3fms allocs=%llu\n",
                     tgt.name, g.node_count(), aff.document->events.size(), load_ms,
                     p50, p95, p99, fmax, static_cast<unsigned long long>(hot_allocs));

        ARK_CHECK(hot_allocs == 0u);
        ARK_CHECK(p99 < kFrameBudget120HzMs);
        ARK_CHECK(load_ms < 5000.0); // Even 127,849-node grode loads well under 5s
    }
}

// -----------------------------------------------------------------------------
// P14-2: Full Teardown, Pause/Resume/Seek/Retry & Switch Back to Normal Chart
//        Zero-Residue State Restoration Verification (All Subsystems)
// -----------------------------------------------------------------------------
void test_p14_2_teardown_pause_retry_and_switch_back_to_normal_chart_zero_residue() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    struct SubsystemTracker {
        int cam_acquires = 0;
        int cam_releases = 0;
        int ng_begins = 0;
        int ng_ends = 0;
        int post_attaches = 0;
        int post_releases = 0;
        int fft_acquires = 0;
        int fft_releases = 0;
        int vbg_attaches = 0;
        int vbg_releases = 0;
        int layer_releases = 0;
    } tr{};

    auto* ctx = reinterpret_cast<const ArkModContext*>(&tr);

    ArkGameplayVisualsAPI vapi{};
    vapi.struct_size = static_cast<uint32_t>(sizeof(vapi));
    vapi.api_version = ARK_GAMEPLAY_VISUALS_API_VERSION;
    vapi.acquire_camera_control = +[](const ArkModContext* c, uint64_t* out_id) -> ArkGameplayVisualsStatus {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        *out_id = static_cast<uint64_t>(++t->cam_acquires);
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vapi.release_camera_control = +[](const ArkModContext* c, uint64_t) -> ArkGameplayVisualsStatus {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        ++t->cam_releases;
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vapi.set_camera_pose = +[](const ArkModContext*, uint64_t, const ArkCameraPose*) -> ArkGameplayVisualsStatus {
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vapi.resolve_native_visual_target = +[](const ArkModContext*, ArkNativeVisualTargetId id, const char*,
                                            ArkNativeVisualTargetHandle* out) -> ArkGameplayVisualsStatus {
        out->target_id = id;
        out->node_handle = 10u + static_cast<uint64_t>(id);
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vapi.attach_native_visual_target = +[](const ArkModContext*, ArkNativeVisualTargetId id, const char*, uint32_t,
                                           ArkNativeVisualTargetHandle* out) -> ArkGameplayVisualsStatus {
        out->target_id = id;
        out->node_handle = 100u + static_cast<uint64_t>(id);
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vapi.apply_native_target_state = +[](const ArkModContext*, const ArkNativeVisualTargetHandle*,
                                         const ArkNativeTargetState*) -> ArkGameplayVisualsStatus {
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vapi.release_native_visual_targets = +[](const ArkModContext* c) -> ArkGameplayVisualsStatus {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        ++t->layer_releases;
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vapi.attach_video_background = +[](const ArkModContext* c, const char*, int32_t,
                                       ArkNativeVisualTargetHandle* out) -> ArkGameplayVisualsStatus {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        ++t->vbg_attaches;
        out->target_id = ARK_VISUAL_TARGET_VIDEO_BG;
        out->node_handle = 777u;
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vapi.sync_video_background = +[](const ArkModContext*, const ArkNativeVisualTargetHandle*,
                                     const ArkVideoBgState*) -> ArkGameplayVisualsStatus {
        return ARK_GAMEPLAY_VISUALS_OK;
    };
    vapi.release_video_background = +[](const ArkModContext* c, const ArkNativeVisualTargetHandle*) -> ArkGameplayVisualsStatus {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        ++t->vbg_releases;
        return ARK_GAMEPLAY_VISUALS_OK;
    };

    ArkNoteGroupRenderAPI ng_api{};
    ng_api.struct_size = static_cast<uint32_t>(sizeof(ng_api));
    ng_api.api_version = ARK_NOTE_GROUP_RENDER_API_VERSION;
    ng_api.begin_group_session = +[](const ArkModContext* c, uint32_t, uint64_t* out_id) -> ArkNoteGroupRenderStatus {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        *out_id = static_cast<uint64_t>(++t->ng_begins);
        return ARK_NOTE_GROUP_OK;
    };
    ng_api.end_group_session = +[](const ArkModContext* c, uint64_t) -> ArkNoteGroupRenderStatus {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        ++t->ng_ends;
        return ARK_NOTE_GROUP_OK;
    };
    ng_api.set_group_render_state = +[](const ArkModContext*, uint64_t, uint32_t,
                                        const ArkNoteGroupRenderState*) -> ArkNoteGroupRenderStatus {
        return ARK_NOTE_GROUP_OK;
    };
    ng_api.reproject_groups = +[](const ArkModContext*, uint64_t) -> ArkNoteGroupRenderStatus {
        return ARK_NOTE_GROUP_OK;
    };

    ArkGraphicsPostAPI post_api{};
    post_api.struct_size = static_cast<uint32_t>(sizeof(post_api));
    post_api.api_version = ARK_GRAPHICS_POST_API_VERSION;
    post_api.post_attach = +[](const ArkModContext* c, uint64_t, int32_t, uint32_t req_mask,
                               uint32_t* out_sup, uint64_t* out_pid) -> ArkGraphicsPostStatus {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        *out_sup = req_mask & ARK_POST_EFFECT_CORE_7;
        *out_pid = static_cast<uint64_t>(++t->post_attaches);
        return ARK_GRAPHICS_POST_OK;
    };
    post_api.post_update = +[](const ArkModContext*, uint64_t, const ArkPostProcessState*, bool) -> ArkGraphicsPostStatus {
        return ARK_GRAPHICS_POST_OK;
    };
    post_api.post_release = +[](const ArkModContext* c, uint64_t) -> ArkGraphicsPostStatus {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        ++t->post_releases;
        return ARK_GRAPHICS_POST_OK;
    };

    ArkAudioAPI audio_api{};
    audio_api.struct_size = static_cast<uint32_t>(sizeof(audio_api));
    audio_api.api_version = ARK_AUDIO_API_VERSION;
    audio_api.acquire_bgm_fft = +[](const ArkModContext* c, uint64_t* out_id) -> int32_t {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        *out_id = static_cast<uint64_t>(++t->fft_acquires);
        return ARK_AUDIO_OK;
    };
    audio_api.release_bgm_fft = +[](const ArkModContext* c, uint64_t) -> int32_t {
        auto* t = const_cast<SubsystemTracker*>(reinterpret_cast<const SubsystemTracker*>(c));
        ++t->fft_releases;
        return ARK_AUDIO_OK;
    };
    audio_api.sample_bgm_fft_band = +[](const ArkModContext*, int32_t, int32_t, float* out_amp) -> int32_t {
        *out_amp = 0.25f;
        return ARK_AUDIO_OK;
    };

    // Build a full-featured ArcCreate chart using Camera + NoteGroup + Layer + Post + FFT + VideoBg!
    const std::string heavy_aff =
        "AudioOffset:0\n-\n"
        "timing(0,150.00,4.00);\n"
        "camera(0,100.00,0.00,0.00,10.00,0.00,5.00,l,500);\n"
        "timinggroup(fadingholds){\n"
        "  timing(0,150.00,4.00);\n"
        "  (500,1);\n"
        "};\n";
    const auto aff_res = ArcCreateAffCompiler::compile(heavy_aff);
    ARK_CHECK(aff_res.ok);

    const std::string sc_json = R"([
      {"Type":"versioning","Properties":[7]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"channel.const","Properties":[10]},
      {"Type":"channel.const","Properties":[255]},
      {"Type":"channel.fft","Properties":[0,7,0.0,2.0,0.5,1.0]},
      {"Type":"channel.string.key","Properties":["0,Default"]},
      {"Type":"camera","Properties":[null,1,true,5,2,2,2,2,2,1,1,1,true,2,1]},
      {"Type":"tg.1","Properties":[null,1,true,5,2,2,2,2,2,1,1,1,false,4,4,4,4,2,2,2,false,2,2,2,2,2,1,1,1,1,1,2,2,2,false,2]},
      {"Type":"track","Properties":[null,1,false,2,2,2,2,2,2,1,1,1,true,4,4,4,4,2,2,2,false,6,2,4,false,2,2,1,1,false,4,4,4,4,4,4,null]},
      {"Type":"bloom","Properties":[true,true,false,false,false,false,false,false,3,1,1,1,1,1,4,4,4,4,2,2,2,false]}
    ])";
    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(sc_json, &g, &err));
    (void)g.apply_available_context(SC_CTX_ALL);

    ScCameraAdapter cam;
    ScNoteGroupAdapter ng;
    ScLayerRuntime layer;
    ScPostProcessAdapter post;
    ScFftAdapter fft;
    ScVideoBackgroundController vbg;

    cam.bind_host_api(ctx, &vapi);
    ng.bind_host_api(ctx, &ng_api);
    layer.bind_host_apis(ctx, &vapi, &post_api, nullptr);
    post.bind_host_apis(ctx, &vapi, &post_api);
    fft.bind_host_api(ctx, &audio_api);
    vbg.bind_host_apis(ctx, &vapi, &ng_api, &ng);

    // 10 consecutive full cycles: Load heavy chart -> Play -> Pause -> Resume -> Retry -> Teardown -> Vanilla chart!
    for (int cycle = 0; cycle < 10; ++cycle) {
        cam.bind_aff_cameras(aff_res.camera_events);
        cam.bind_graph(&g);
        ng.prepare(&aff_res, &g, 2u, false);
        ARK_CHECK(layer.bind_graph(&g));
        ARK_CHECK(layer.attach_to_scene());
        ARK_CHECK(post.bind_graph(&g));
        ARK_CHECK(fft.bind_graph(&g));
        ARK_CHECK(vbg.attach("songs/heavy/bg.mp4", 0));

        // Play, Pause, Resume, Seek/Retry
        for (double t : {0.0, 250.0, 500.0, 500.0, 100.0, 300.0}) {
            const bool disc = (t == 0.0 || t == 100.0);
            const bool paused = (t == 500.0);
            if (disc) fft.reset_smoothing();
            ScContext sctx{};
            sctx.timing = t;
            sctx.userdata = &fft;
            sctx.fft_at = &ScFftAdapter::sc_context_fft_callback;
            sctx.discontinuity = disc;
            ARK_CHECK(g.sample(sctx));
            ARK_CHECK(cam.update_and_push(&g, static_cast<int32_t>(t), false, disc, false, 0.0f) == ARK_GAMEPLAY_VISUALS_OK);
            ARK_CHECK(ng.sample_and_push(&g, disc) == ARK_NOTE_GROUP_OK);
            ARK_CHECK(layer.update_frame(&g, disc));
            ARK_CHECK(post.update_frame(&g, disc));
            ARK_CHECK(vbg.sync_frame(t, 1.0f, paused, disc, true, 0xFFFFFFFFu));
        }

        // Complete teardown -> switch back to normal vanilla chart!
        vbg.release();
        cam.reset_state();
        ng.reset_all();
        layer.reset_all();
        post.reset_all();
        fft.teardown();

        ARK_CHECK(!cam.has_active_lease() && !cam.has_work());
        ARK_CHECK(!ng.has_work());
        ARK_CHECK(!post.is_attached() && !post.has_work());
        ARK_CHECK(!fft.lease_active() && !fft.requires_fft());
        ARK_CHECK(!vbg.is_active());
    }

    // Strict 1:1 acquire/release parity across ALL 6 subsystems over 10 full song switches (ZERO leaks)!
    ARK_CHECK(tr.cam_acquires == 10 && tr.cam_releases == 10);
    ARK_CHECK(tr.ng_begins == 10 && tr.ng_ends == 10);
    ARK_CHECK(tr.post_attaches == 10 && tr.post_releases == 10);
    ARK_CHECK(tr.fft_acquires == 10 && tr.fft_releases == 10);
    ARK_CHECK(tr.vbg_attaches == 10 && tr.vbg_releases == 10);
    ARK_CHECK(tr.layer_releases >= 10);
}

// -----------------------------------------------------------------------------
// P14-3: Real Standalone DSO 5x Load/Teardown Stress & Switch to Normal Chart
// -----------------------------------------------------------------------------
void test_p14_3_real_dso_repeated_switch_and_normal_chart_isolation() {
    using namespace ark::runtime;

    files::ScopedTempDir tmp("p14_dso_switch_stress");
    const auto ac_dir = tmp.path() / "songs" / "ac_heavy";
    const auto vanilla_dir = tmp.path() / "songs" / "vanilla_norm";

    const std::string ac_aff =
        "AudioOffset:0\n-\ntiming(0,150.00,4.00);\n"
        "arc(500,1000,0.00,1.00,s,0.50,0.50,0,none,true)[arctap(750,2.50)];\n";
    const std::string ac_sc = R"([{"Type":"channel.const","Properties":[1]}])";
    const std::string vanilla_aff =
        "AudioOffset:0\n-\ntiming(0,120.00,4.00);\n(500,1);\n(1000,2);\n";

    files::write_text_file(ac_dir / "2.aff", ac_aff);
    files::write_text_file(ac_dir / "2.sc.json", ac_sc);
    files::write_text_file(vanilla_dir / "2.aff", vanilla_aff);

    auto cfg = make_test_runtime_config(tmp.path() / "host", {
        .with_extensions = true,
        .open_extension_dsos = true,
    });
    std::erase_if(cfg.first_party_extensions, [](const auto& m) {
        return m.id != "ark.scenecontrol";
    });
    ARK_CHECK(cfg.first_party_extensions.size() == 1u);

    RuntimeHost host;
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());
    host.module_registry().notify_sandbox_changed(ARK_SANDBOX_OFFLINE);
    host.lua_host()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    host.loader()->set_sandbox_mode(ARK_SANDBOX_OFFLINE);

    auto* pipe = host.service<ChartCompilationService>();
    ARK_CHECK(pipe != nullptr);
    ArkModApiExport exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_SCENECONTROL_API_MOD_ID, ARK_SCENECONTROL_API_NAME, ARK_SCENECONTROL_API_VERSION, &exp));
    const auto* sc_api = static_cast<const ArkScenecontrolAPI*>(exp.api_table);
    ARK_CHECK(sc_api != nullptr && sc_api->is_ready && sc_api->is_ready());

    // 5 consecutive ArcCreate <-> normal vanilla chart switches via real standalone DSO:
    // Every ArcCreate switch activates graph & lowers wide arctap; every vanilla switch leaves ZERO residue!
    uint64_t gen = 1u;
    for (int i = 0; i < 5; ++i) {
        {
            std::string out_aff;
            AffPreprocessContext ctx{};
            ctx.origin = "native_parse";
            ctx.song_id = "ac_heavy";
            ctx.aff_path = (ac_dir / "2.aff").generic_string();
            ctx.difficulty = 2;
            ctx.scene_generation = gen++;
            ARK_CHECK(pipe->run_aff_preprocessors(ac_aff, out_aff, ctx));
            ARK_CHECK(out_aff.find("arctap(750)") != std::string::npos);

            ArkScenecontrolStatus st{};
            st.struct_size = sizeof(st);
            ARK_CHECK(sc_api->get_status(&st));
            ARK_CHECK(st.has_active_graph == 1u);
            ARK_CHECK(std::string_view(st.active_source_id) == "ac_heavy");
        }
        {
            std::string out_aff;
            AffPreprocessContext ctx{};
            ctx.origin = "native_parse";
            ctx.song_id = "vanilla_norm";
            ctx.aff_path = (vanilla_dir / "2.aff").generic_string();
            ctx.difficulty = 2;
            ctx.scene_generation = gen++;
            ARK_CHECK(!pipe->run_aff_preprocessors(vanilla_aff, out_aff, ctx));

            ArkScenecontrolStatus st{};
            st.struct_size = sizeof(st);
            ARK_CHECK(sc_api->get_status(&st));
            ARK_CHECK(st.has_active_graph == 0u);
        }
    }

    host.shutdown();
}

} // namespace

ARK_REGISTER_TEST(scenecontrol_p14, test_p14_1_heavy_real_charts_load_time_zero_alloc_and_120hz_percentiles);
ARK_REGISTER_TEST(scenecontrol_p14, test_p14_2_teardown_pause_retry_and_switch_back_to_normal_chart_zero_residue);
ARK_REGISTER_TEST(scenecontrol_p14, test_p14_3_real_dso_repeated_switch_and_normal_chart_isolation);

} // namespace ark::tests
