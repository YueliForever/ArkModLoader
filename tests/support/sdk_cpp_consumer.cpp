// Independent C++20 SDK consumer.
// Architectural invariant: ONLY public headers from `sdk/c_api/` and `sdk/cpp/` may be included here.
#include "ark_audio_api.h"
#include "ark_gameplay_visuals_api.h"
#include "ark_graphics_post_api.h"
#include "ark_input_judge_ext_api.h"
#include "ark_live_catalog_api.h"
#include "ark_note_group_render_api.h"
#include "ark_sdk.hpp"
#include "ark_timing_api.h"

#include <cmath>
#include <cstring>
#include <type_traits>
#include <utility>

namespace {

static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedBgmControl>);
static_assert(!std::is_copy_assignable_v<ark::sdk::ScopedBgmControl>);
static_assert(std::is_move_constructible_v<ark::sdk::ScopedBgmControl>);
static_assert(std::is_move_assignable_v<ark::sdk::ScopedBgmControl>);

static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedAudioStateSub>);
static_assert(!std::is_copy_assignable_v<ark::sdk::ScopedAudioStateSub>);
static_assert(std::is_move_constructible_v<ark::sdk::ScopedAudioStateSub>);

static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedAudioSfxResolver>);
static_assert(std::is_move_constructible_v<ark::sdk::ScopedAudioSfxResolver>);

static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedWaveformRequest>);
static_assert(std::is_move_constructible_v<ark::sdk::ScopedWaveformRequest>);

static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedTimingControl>);
static_assert(std::is_move_constructible_v<ark::sdk::ScopedTimingControl>);

static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedPlaybackPlan>);
static_assert(std::is_move_constructible_v<ark::sdk::ScopedPlaybackPlan>);

static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedCatalogRevisionSub>);
static_assert(!std::is_copy_assignable_v<ark::sdk::ScopedCatalogRevisionSub>);
static_assert(std::is_move_constructible_v<ark::sdk::ScopedCatalogRevisionSub>);
static_assert(std::is_move_assignable_v<ark::sdk::ScopedCatalogRevisionSub>);

static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedSongSnapshotPin>);
static_assert(!std::is_copy_assignable_v<ark::sdk::ScopedSongSnapshotPin>);
static_assert(std::is_move_constructible_v<ark::sdk::ScopedSongSnapshotPin>);
static_assert(std::is_move_assignable_v<ark::sdk::ScopedSongSnapshotPin>);

} // namespace

extern "C" bool ark_test_cpp_sdk_audio_timing_raii(const ArkHostAPI* host,
                                                   const ArkModContext* owner_ctx,
                                                   const ArkModContext* rival_ctx,
                                                   int* out_stage) {
    auto fail = [&](int stage) -> bool {
        if (out_stage) *out_stage = stage;
        return false;
    };

    ark::sdk::HostClient client;
    if (!client.bind(owner_ctx, host)) return fail(1);
    const auto* audio = client.audio();
    const auto* timing = client.timing();
    if (!audio || !timing) return fail(2);

    ark::sdk::HostClient rival;
    if (!rival.bind(rival_ctx, host)) return fail(3);

    // 1. Read-only status queries through imported ArkAudioAPI & ArkTimingAPI
    ArkAudioStatus ast{};
    ast.struct_size = static_cast<uint32_t>(sizeof(ast));
    if (audio->get_status(owner_ctx, &ast) != ARK_AUDIO_OK) return fail(4);

    ArkAudioRateStatus rst{};
    rst.struct_size = static_cast<uint32_t>(sizeof(rst));
    if (audio->get_rate_status(owner_ctx, &rst) != ARK_AUDIO_OK) return fail(5);

    ArkTimelineStatus tst{};
    tst.struct_size = static_cast<uint32_t>(sizeof(tst));
    if (timing->get_timeline_status(owner_ctx, &tst) != ARK_TIMING_OK) return fail(6);

    ArkTimingClockSample cs{};
    cs.struct_size = static_cast<uint32_t>(sizeof(cs));
    if (timing->get_clock_sample(owner_ctx, &cs) != ARK_TIMING_OK) return fail(7);

    // 2. ScopedBgmControl move semantics, rival conflict refusal & idempotent double reset
    {
        auto bgm = client.acquire_bgm_control();
        if (!bgm) return fail(8);
        auto bgm_moved = std::move(bgm);
        if (bgm || !bgm_moved) return fail(9);

        // Rival must be rejected with conflict while owner holds lease
        if (rival.audio()->acquire_bgm_control(rival_ctx, 0) != ARK_AUDIO_ERR_CONFLICT) return fail(10);

        bgm_moved.reset();
        bgm_moved.reset(); // Idempotent double reset
        if (bgm_moved) return fail(11);
    }
    // After release, rival can acquire and release cleanly
    {
        auto rival_bgm = rival.acquire_bgm_control();
        if (!rival_bgm) return fail(12);
    }

    // 3. ScopedAudioStateSub & ScopedAudioSfxResolver move semantics & RAII cleanup
    {
        int state_events = 0;
        auto sub = client.on_audio_state_changed(
            [](const ArkAudioStateEvent* ev, void* ud) {
                if (ev && ud) ++(*static_cast<int*>(ud));
            },
            &state_events);
        if (!sub || sub.handle() == 0) return fail(13);
        auto sub2 = std::move(sub);
        if (sub || !sub2) return fail(14);

        auto res = client.register_sfx_resolver(
            [](const char* orig, size_t, char* out, size_t cap, size_t* out_len, void*) -> bool {
                if (!orig || !out || cap < 16) return false;
                const char* repl = "/cpp_sdk/sfx.ogg";
                const size_t n = std::strlen(repl);
                if (n + 1 > cap) return false;
                std::memcpy(out, repl, n + 1);
                if (out_len) *out_len = n;
                return true;
            },
            nullptr, 5);
        if (!res || res.handle() == 0) return fail(15);
        auto res2 = std::move(res);
        if (res || !res2) return fail(16);

        sub2.reset();
        sub2.reset();
        res2.reset();
        res2.reset();
    }

    // 4. ScopedTimingControl + ScopedPlaybackPlan + conflict + recover
    {
        ArkTimingControlReceipt ctrl_rec{};
        ctrl_rec.struct_size = static_cast<uint32_t>(sizeof(ctrl_rec));
        auto tctrl = client.acquire_timing_control(0, &ctrl_rec);
        if (!tctrl || tctrl.lease_id() == 0) return fail(17);
        auto tctrl2 = std::move(tctrl);
        if (tctrl || !tctrl2) return fail(18);

        ArkTimingControlReceipt rival_rec{};
        rival_rec.struct_size = static_cast<uint32_t>(sizeof(rival_rec));
        if (rival.timing()->acquire_control(rival_ctx, 0, &rival_rec) != ARK_TIMING_ERR_CONFLICT) return fail(19);

        ArkPlaybackPlanSpec plan{};
        plan.struct_size = static_cast<uint32_t>(sizeof(plan));
        plan.rate_op = ARK_TIMING_FIELD_SET;
        plan.rate_value = 0.75f;
        plan.preserve_scroll_op = ARK_TIMING_FIELD_SET;
        plan.preserve_scroll_value = 1;
        plan.range_op = ARK_TIMING_FIELD_SET;
        plan.range_a_ms = 2000;
        plan.range_b_ms = 8000;
        plan.action = ARK_PLAYBACK_ACTION_APPLY_ONLY;

        ArkPlaybackPlanReceipt rec{};
        rec.struct_size = static_cast<uint32_t>(sizeof(rec));
        if (timing->apply_playback_plan(owner_ctx, &plan, &rec) != ARK_TIMING_OK) return fail(20);
        if (!rec.ok || rec.state != ARK_PLAYBACK_PLAN_ACTIVE || rec.plan_id == 0) return fail(21);
        if (std::fabs(rec.applied_rate - 0.75f) > 1e-4f) return fail(22);

        ark::sdk::ScopedPlaybackPlan scoped_plan(owner_ctx, timing, rec.plan_id);
        auto scoped_plan2 = std::move(scoped_plan);
        if (scoped_plan || !scoped_plan2) return fail(23);

        // Query plan status
        ArkPlaybackPlanReceipt status_rec{};
        status_rec.struct_size = static_cast<uint32_t>(sizeof(status_rec));
        if (timing->get_playback_plan_status(owner_ctx, rec.plan_id, &status_rec) != ARK_TIMING_OK ||
            status_rec.plan_id != rec.plan_id || status_rec.state != ARK_PLAYBACK_PLAN_ACTIVE) {
            return fail(24);
        }

        // Rival cannot apply plan while owner holds timing control
        ArkPlaybackPlanReceipt rival_plan_rec{};
        rival_plan_rec.struct_size = static_cast<uint32_t>(sizeof(rival_plan_rec));
        if (rival.timing()->apply_playback_plan(rival_ctx, &plan, &rival_plan_rec) != ARK_TIMING_ERR_CONFLICT) {
            return fail(25);
        }

        // Detach completed plan or cancel (late cancel on terminal plan must remain safe)
        scoped_plan2.reset();
        scoped_plan2.reset();

        // Explicit recovery restores defaults cleanly, then ScopedTimingControl releases lease
        ArkPlaybackPlanReceipt rec_out{};
        rec_out.struct_size = static_cast<uint32_t>(sizeof(rec_out));
        if (timing->recover_playback(owner_ctx, 0, &rec_out) != ARK_TIMING_OK || !rec_out.ok) {
            return fail(26);
        }

        tctrl2.reset();
        tctrl2.reset();
    }

    // 5. ScopedWaveformRequest empty/move/reset safety
    {
        ark::sdk::ScopedWaveformRequest wf;
        auto wf2 = std::move(wf);
        if (wf || wf2) return fail(27);
        wf2.reset();
    }

    if (out_stage) *out_stage = 0;
    return true;
}

extern "C" bool ark_test_cpp_sdk_live_catalog_raii(const ArkHostAPI* host,
                                                   const ArkModContext* owner_ctx,
                                                   const char* owner_mod_id,
                                                   const char* song_id,
                                                   int* out_stage) {
    auto fail = [&](int stage) -> bool {
        if (out_stage) *out_stage = stage;
        return false;
    };
    ark::sdk::HostClient client;
    if (!client.bind(owner_ctx, host)) return fail(1);
    const auto* cat = client.live_catalog();
    if (!cat) return fail(2);

    const uint64_t rev = client.catalog_revision();
    if (rev == 0) return fail(3);

    const auto resolved = client.resolve_song(song_id, 2);
    if (!resolved || !resolved->found) return fail(4);

    int hits = 0;
    {
        auto sub = client.on_catalog_revision_changed(
            owner_mod_id,
            [](const ArkCatalogRevisionEvent* ev, void* ud) {
                if (ev && ud) ++(*static_cast<int*>(ud));
            },
            &hits);
        if (!sub || sub.handle() == 0) return fail(5);
        auto sub2 = std::move(sub);
        if (sub || !sub2) return fail(6);
        sub2.reset();
        sub2.reset();
    }

    {
        auto pin = client.pin_song_snapshot(owner_mod_id, song_id, 2);
        if (!pin || pin.handle() == 0 || !pin.snapshot().found) return fail(7);
        auto pin2 = std::move(pin);
        if (pin || !pin2) return fail(8);
        pin2.reset();
        pin2.reset();
    }

    if (out_stage) *out_stage = 0;
    return true;
}

extern "C" bool ark_test_cpp_sdk_absent_tables(const ArkHostAPI* host, const ArkModContext* ctx) {
    ark::sdk::HostClient client;
    if (!client.bind(ctx, host)) return false;
    return client.audio() == nullptr && client.timing() == nullptr &&
           !client.acquire_bgm_control() && !client.acquire_timing_control();
}

extern "C" bool ark_test_cpp_sdk_absent_live_catalog(const ArkHostAPI* host, const ArkModContext* ctx) {
    ark::sdk::HostClient client;
    if (!client.bind(ctx, host)) return false;
    return client.live_catalog() == nullptr &&
           !client.on_catalog_revision_changed("test.mod", [](const ArkCatalogRevisionEvent*, void*) {}, nullptr) &&
           !client.pin_song_snapshot("test.mod", "absent", 2);
}

static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedSceneSub>);
static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedSceneMount>);
static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedSelectionSub>);
static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedLaunchRequest>);

extern "C" int ark_test_cpp_scene_selection(const ArkHostAPI* host, const ArkModContext* ctx, bool present,
                                             uint64_t* submit) {
    ark::sdk::HostClient client;
    if (!client.bind(ctx, host)) return 1;
    if (!present) return client.scene() || client.song_select() ? 2 : 0;
    if (!client.scene() || !client.song_select()) return 3;
    auto ready = client.on_scene_ready([](const ArkSceneSnapshot*, void*) {});
    auto changed = client.on_selection_changed([](const ArkSongSelection*, void*) {});
    if (!ready || !changed) return 4;
    const auto a = ready.id(), b = changed.id();
    auto moved = std::move(ready);
    if (ready || moved.id() != a) return 5;
    moved.reset();
    changed.reset();
    if (client.scene()->unsubscribe(ctx, a) == ARK_SCENE_OK ||
        client.song_select()->unsubscribe_selection_changed(ctx, b) == ARK_SONG_SELECT_OK) return 6;
    ArkSceneMount mount{};
    if (client.resolve_mount("pause", mount)) return 7;
    ArkSongLaunchSpec spec{};
    spec.struct_size = sizeof(spec);
    spec.song_id = "fairytale";
    spec.difficulty = 2;
    auto req = client.request_launch(spec);
    if (!req || client.last_launch_id() != req.id()) return 8;
    const auto id = req.id();
    if (submit) {
        *submit = req.release();
        return client.match_launch(id, 0) == ark::sdk::LaunchMatch::Waiting ? 0 : 9;
    }
    req.reset();
    ArkSongLaunchStatus result{};
    result.struct_size = sizeof(result);
    if (client.song_select()->get_launch_status(ctx, id, &result) || result.phase != ARK_SONG_SELECT_CANCELLED) return 10;
    return 0;
}

extern "C" bool ark_test_cpp_scene_receipt(const ArkHostAPI* host, const ArkModContext* ctx, uint64_t id,
                                            uint64_t root) {
    ark::sdk::HostClient client;
    if (!client.bind(ctx, host) || !client.song_select()) return false;
    return client.match_launch(id, root) == ark::sdk::LaunchMatch::Confirmed &&
           client.match_launch(id, root + 1) == ark::sdk::LaunchMatch::Rejected &&
           client.song_select()->cancel_launch(ctx, id) == ARK_SONG_SELECT_TOO_LATE;
}

static_assert(!std::is_copy_constructible_v<ark::sdk::ScopedViewportSub>);
static_assert(!std::is_copy_assignable_v<ark::sdk::ScopedViewportSub>);
static_assert(std::is_move_constructible_v<ark::sdk::ScopedViewportSub>);
static_assert(std::is_move_assignable_v<ark::sdk::ScopedViewportSub>);

extern "C" int ark_test_cpp_a14_geometry_and_platform(const ArkHostAPI* host,
                                                      const ArkModContext* ctx,
                                                      bool geom_present) {
    ark::sdk::HostClient client;
    if (!client.bind(ctx, host)) return 1;
    if (!geom_present) {
        return (client.geometry() == nullptr && !client.frame_geometry().has_value() &&
                !client.on_viewport_changed([](const ArkFrameGeometry*, uint64_t, void*) {}))
                   ? 0
                   : 2;
    }
    if (!client.geometry() || !client.platform()) return 3;
    const auto fg = client.frame_geometry();
    if (!fg || fg->viewport.width <= 0.0f || fg->viewport.height <= 0.0f) return 4;

    const ArkVec3 world[1] = { { 1.0f, -0.5f, -1.5f } };
    ArkProjectedPoint projected[1]{};
    size_t written = 0;
    if (client.project_batch(fg->scene_generation, world, 1, projected, &written) != ARK_GEOMETRY_OK ||
        written != 1 || projected[0].visible == 0) {
        return 5;
    }
    const ArkScreenPoint screen[1] = { { projected[0].x, projected[0].y } };
    ArkWorldRay rays[1]{};
    if (client.unproject_batch(fg->scene_generation, screen, 1, rays, &written) != ARK_GEOMETRY_OK ||
        written != 1 || std::fabs(rays[0].direction.z) < 1e-5f) {
        return 6;
    }
    const float t = (world[0].z - rays[0].origin.z) / rays[0].direction.z;
    if (std::fabs(rays[0].origin.x + rays[0].direction.x * t - world[0].x) > 1e-3f ||
        std::fabs(rays[0].origin.y + rays[0].direction.y * t - world[0].y) > 1e-3f) {
        return 7;
    }

    auto sub = client.on_viewport_changed([](const ArkFrameGeometry*, uint64_t, void*) {});
    if (!sub || sub.id() == 0) return 8;
    const uint64_t tok = sub.id();
    auto moved = std::move(sub);
    if (sub || !moved || moved.id() != tok) return 9;
    moved.reset();
    moved.reset();
    if (client.geometry()->unsubscribe_viewport_changed(ctx, tok) != ARK_GEOMETRY_NOT_FOUND) return 10;

    const auto caps = client.platform_capabilities();
    if (!caps || caps->platform[0] == '\0') return 11;
    if (caps->supported_mask !=
        (caps->file_storage_mask | caps->system_ui_mask |
         caps->lifecycle_input_mask | caps->background_task_mask)) {
        return 12;
    }
    return 0;
}

extern "C" int ark_test_cpp_a15_diagnostics_snapshot(const ArkHostAPI* host,
                                                     const ArkModContext* ctx,
                                                     bool present,
                                                     bool shareable_redacted,
                                                     char* out_buf,
                                                     size_t out_cap,
                                                     size_t* out_len) {
    ark::sdk::HostClient client;
    if (!client.bind(ctx, host)) return 1;
    if (!present) {
        return (client.runtime_services() == nullptr &&
                !client.diagnostics_snapshot_json(shareable_redacted).has_value())
                   ? 0
                   : 2;
    }
    if (!client.runtime_services()) return 3;
    const auto snap = client.diagnostics_snapshot_json(shareable_redacted);
    if (!snap || snap->empty() || snap->front() != '{' || snap->back() != '}') return 4;
    if (out_buf && out_cap > 0) {
        const size_t n = snap->size() < (out_cap - 1) ? snap->size() : (out_cap - 1);
        std::memcpy(out_buf, snap->data(), n);
        out_buf[n] = '\0';
        if (out_len) *out_len = n;
    } else if (out_len) {
        *out_len = snap->size();
    }
    return 0;
}

extern "C" int ark_test_cpp_p2_visuals_and_notegroup(const ArkHostAPI* host,
                                                     const ArkModContext* ctx) {
    ark::sdk::HostClient client;
    if (!client.bind(ctx, host)) return 1;
    const auto* visuals = client.import_api<ArkGameplayVisualsAPI>(
        ARK_GAMEPLAY_VISUALS_API_MOD_ID, ARK_GAMEPLAY_VISUALS_API_NAME, ARK_GAMEPLAY_VISUALS_API_VERSION);
    const auto* ngr = client.import_api<ArkNoteGroupRenderAPI>(
        ARK_NOTE_GROUP_RENDER_API_MOD_ID, ARK_NOTE_GROUP_RENDER_API_NAME, ARK_NOTE_GROUP_RENDER_API_VERSION);
    if (!visuals || !ngr) return 2;
    if (!ARK_API_HAS_FIELD(visuals, ArkGameplayVisualsAPI, unregister_mod)) return 3;
    if (!ARK_API_HAS_FIELD(visuals, ArkGameplayVisualsAPI, release_native_visual_targets)) return 3;
    if (!ARK_API_HAS_FIELD(visuals, ArkGameplayVisualsAPI, attach_video_background)) return 3;
    if (!ARK_API_HAS_FIELD(visuals, ArkGameplayVisualsAPI, inspect_active_anomaly)) return 3;
    if (!ARK_API_HAS_FIELD(ngr, ArkNoteGroupRenderAPI, unregister_mod)) return 4;
    if (!ARK_API_HAS_FIELD(ngr, ArkNoteGroupRenderAPI, stage_chart_build_palette)) return 4;
    if (visuals->get_capabilities() == 0u || ngr->get_capabilities() == 0u) return 5;
    // In non-offline mode, write APIs must explicitly return OFFLINE_REQUIRED
    uint64_t lease = 0;
    if (visuals->acquire_camera_control(ctx, &lease) != ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED) return 6;
    ArkNativeVisualTargetHandle th{};
    th.struct_size = static_cast<uint32_t>(sizeof(th));
    if (visuals->attach_native_visual_target(ctx, ARK_VISUAL_TARGET_HUD, "hud", 0u, &th) !=
        ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED) {
        return 8;
    }
    if (visuals->attach_video_background(ctx, "bg.mp4", 0, &th) != ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED) {
        return 9;
    }
    if (visuals->set_anomaly_policy(ctx, "*", ARK_ANOMALY_POLICY_SUPPRESS) !=
        ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED) {
        return 10;
    }
    uint64_t sess = 0;
    if (ngr->begin_group_session(ctx, 2u, &sess) != ARK_NOTE_GROUP_OFFLINE_REQUIRED) return 7;
    ArkChartBuildPaletteDesc pdesc{};
    pdesc.struct_size = static_cast<uint32_t>(sizeof(pdesc));
    pdesc.difficulty = 2;
    pdesc.song_id = "test_song";
    ArkArcColorEntry pe{2, 0xFF00AAFFu, 0xAA00FFFFu, ARK_ARC_COLOR_FLAG_HAS_HIGH};
    if (ngr->stage_chart_build_palette(ctx, &pdesc, &pe, 1u) != ARK_NOTE_GROUP_OFFLINE_REQUIRED) return 11;
    return 0;
}

extern "C" int ark_test_cpp_p3_graphics_post(const ArkHostAPI* host,
                                             const ArkModContext* ctx) {
    ark::sdk::HostClient client;
    if (!client.bind(ctx, host)) return 1;
    const auto* post = client.import_api<ArkGraphicsPostAPI>(
        ARK_GRAPHICS_POST_API_MOD_ID, ARK_GRAPHICS_POST_API_NAME, ARK_GRAPHICS_POST_API_VERSION);
    if (!post) return 2;
    if (!ARK_API_HAS_FIELD(post, ArkGraphicsPostAPI, unregister_mod)) return 3;
    if (post->get_capabilities() == 0u) return 4;
    uint64_t h = 0;
    ArkSpriteCreateDesc desc{};
    desc.struct_size = static_cast<uint32_t>(sizeof(desc));
    if (post->create_textured_sprite(ctx, 1u, "img/white.png", &desc, &h) != ARK_GRAPHICS_POST_OFFLINE_REQUIRED) {
        return 5;
    }
    if (post->compile_custom_program(ctx, "k", "void main(){}", "void main(){}") !=
        ARK_GRAPHICS_POST_OFFLINE_REQUIRED) {
        return 6;
    }
    if (!ARK_API_HAS_FIELD(post, ArkGraphicsPostAPI, post_release)) return 7;
    if (!ARK_API_HAS_FIELD(post, ArkGraphicsPostAPI, set_handle_color)) return 7;
    if (!ARK_API_HAS_FIELD(post, ArkGraphicsPostAPI, get_renderer_generation)) return 7;
    uint32_t sup = 0u;
    uint64_t pass_id = 0u;
    if (post->post_attach(ctx, 1u, ARK_POST_Z_BEFORE_HUD, ARK_POST_EFFECT_CORE_7, &sup, &pass_id) !=
        ARK_GRAPHICS_POST_OFFLINE_REQUIRED) {
        return 8;
    }
    if (post->set_handle_color(ctx, 1u, 255u, 128u, 64u) != ARK_GRAPHICS_POST_OFFLINE_REQUIRED) {
        return 9;
    }
    if (post->set_node_grab_pass_enabled(ctx, 1u, true) != ARK_GRAPHICS_POST_OFFLINE_REQUIRED) {
        return 10;
    }
    if (post->get_renderer_generation() == 0u) {
        return 11;
    }
    return 0;
}

extern "C" int ark_test_cpp_p4_audio_fft(const ArkHostAPI* host,
                                         const ArkModContext* ctx) {
    ark::sdk::HostClient client;
    if (!client.bind(ctx, host)) return 1;
    const auto* audio = client.import_api<ArkAudioAPI>(
        ARK_AUDIO_API_MOD_ID, ARK_AUDIO_API_NAME, ARK_AUDIO_API_VERSION);
    if (!audio) return 2;
    if (!ARK_API_HAS_FIELD(audio, ArkAudioAPI, unsubscribe_audio_state)) return 3;
    if (!ARK_API_HAS_FIELD(audio, ArkAudioAPI, acquire_bgm_fft)) return 4;
    if (!ARK_API_HAS_FIELD(audio, ArkAudioAPI, get_bgm_dsp_time_ms)) return 5;
    uint64_t lease = 0u;
    if (audio->acquire_bgm_fft(ctx, &lease) != ARK_AUDIO_ERR_NOT_OFFLINE) return 6;
    double dsp_ms = -1.0;
    const int32_t rc = audio->get_bgm_dsp_time_ms(ctx, &dsp_ms);
    if (rc != ARK_AUDIO_OK && rc != ARK_AUDIO_ERR_UNAVAILABLE) return 7;
    return 0;
}

#include "ark_chart_pipeline_api.h"
bool ark_cpp_aff_source_abi_smoke_check(const ArkChartPipelineAPI* api) {
    return api && ARK_API_HAS_FIELD(api, ArkChartPipelineAPI, register_aff_source_preprocessor)
        && api->register_aff_source_preprocessor;
}

extern "C" int ark_test_cpp_input_judge_ext(const ArkHostAPI* host,
                                            const ArkModContext* ctx) {
    ark::sdk::HostClient client;
    if (!client.bind(ctx, host)) return 1;
    const auto* ext = client.import_api<ArkInputJudgeExtAPI>(
        ARK_INPUT_JUDGE_EXT_API_MOD_ID, ARK_INPUT_JUDGE_EXT_API_NAME, ARK_INPUT_JUDGE_EXT_API_VERSION);
    if (!ext) return 2;
    if (!ARK_API_HAS_FIELD(ext, ArkInputJudgeExtAPI, get_capabilities)) return 3;
    if (!ARK_API_HAS_FIELD(ext, ArkInputJudgeExtAPI, set_input_lane_range)) return 3;
    if (!ARK_API_HAS_FIELD(ext, ArkInputJudgeExtAPI, set_group_judge_transform)) return 3;
    if (!ARK_API_HAS_FIELD(ext, ArkInputJudgeExtAPI, stage_chart_ignore_mirror)) return 3;
    if (!ARK_API_HAS_FIELD(ext, ArkInputJudgeExtAPI, subscribe_post_judgement_stream)) return 3;
    if (!ARK_API_HAS_FIELD(ext, ArkInputJudgeExtAPI, unregister_mod)) return 3;
    if (ext->get_capabilities() == 0u) return 4;
    uint64_t sess = 0u;
    if (ext->begin_judge_session(ctx, 4u, &sess) != ARK_INPUT_JUDGE_OFFLINE_REQUIRED) return 5;
    ArkChartIgnoreMirrorDesc desc{};
    desc.struct_size = static_cast<uint32_t>(sizeof(desc));
    desc.difficulty = 2;
    desc.song_id = "test_song";
    const uint32_t gid = 1u;
    if (ext->stage_chart_ignore_mirror(ctx, &desc, &gid, 1u) != ARK_INPUT_JUDGE_OFFLINE_REQUIRED) return 6;
    uint64_t sub_id = 0u;
    if (ext->subscribe_post_judgement_stream(
            ctx, [](const ArkJudgementStreamEvent*, void*) {}, nullptr, &sub_id) != ARK_INPUT_JUDGE_OK ||
        sub_id == 0u) {
        return 7;
    }
    if (ext->unsubscribe_post_judgement_stream(ctx, sub_id) != ARK_INPUT_JUDGE_OK) return 8;
    return 0;
}
