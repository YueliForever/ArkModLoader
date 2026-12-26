#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/timing_port.hpp"
#include "host/capability_graph.hpp"
#include "host/typed_event_bus.hpp"

#include <algorithm>
#include <cmath>
#include <compare>
#include <cstring>
#include <numbers>
#include <unordered_map>
#include <limits>
#include <map>
#include <set>
#include <utility>

#include "audio_service/audio_port.hpp"
#include "chart_service/live_catalog_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ark/core/shadow_vtable_manager.hpp"

namespace ark::runtime {

GameplayContext::GameplayContext(IUiBridgePort* cocos_bridge,
                                 ISandboxIsolationPort* isolator,
                                 core::ILogger* logger,
                                 const CapabilitySnapshot* capabilities,
                                 MainThreadDispatcher* dispatcher)
    : cocos_(cocos_bridge), isolator_(isolator), logger_(logger), capabilities_(capabilities),
      local_dispatcher_(dispatcher ? nullptr : std::make_unique<MainThreadDispatcher>()),
      dispatcher_(dispatcher ? dispatcher : local_dispatcher_.get()) {
    if (local_dispatcher_) local_dispatcher_->bind_current_thread_as_main();
}

GameplayContext::~GameplayContext() {
    uint64_t pin_to_release = 0;
    {
        std::lock_guard lock(mutex_);
        pin_to_release = std::exchange(run_.snapshot_pin_handle, 0);
    }
    if (pin_to_release && live_catalog_) {
        (void)live_catalog_->release_song_snapshot(pin_to_release);
    }
    if (pending_sandbox_) cancel_launch_options_locked(pending_sandbox_->token);
}

void GameplayContext::ensure_run_snapshot_pinned(std::string_view song_id,
                                                 int32_t difficulty,
                                                 uint64_t generation) {
    if (!live_catalog_ || song_id.empty()) return;
    uint64_t existing_pin = 0;
    uint64_t run_id = 0;
    uint64_t chart_rev = 0;
    {
        std::lock_guard lock(mutex_);
        if (!active_scene_ || scene_generation_ != generation) return;
        existing_pin = run_.snapshot_pin_handle;
        run_id = run_.run_id ? run_.run_id : generation;
        chart_rev = chart_revision_;
    }
    if (existing_pin != 0) return;

    SongSnapshotPinRequest req;
    req.owner_mod_id = "ark:gameplay";
    req.song_id = std::string(song_id);
    req.difficulty = difficulty >= 0 ? difficulty : 2;
    req.run_id = run_id;
    req.scene_generation = generation;
    req.chart_revision = chart_rev;

    ResolvedSongSnapshot snap;
    // A synchronous mod launcher can enter while its caller is still selected.
    // The run and its pin belong to the host even after that activation retires.
    core::OwnerScope host({});
    const uint64_t pin_handle = live_catalog_->pin_song_snapshot(req, &snap);
    if (pin_handle == 0) return;

    bool stale = false;
    {
        std::lock_guard lock(mutex_);
        if (!active_scene_ || scene_generation_ != generation || run_.snapshot_pin_handle != 0 ||
            chart_identity_.song_id != req.song_id || chart_identity_.difficulty != req.difficulty ||
            snap.song_id != req.song_id || snap.difficulty != req.difficulty) {
            stale = true;
        } else {
            run_.snapshot_pin_handle = pin_handle;
            run_.catalog_revision = snap.catalog_revision;
            run_.asset_revision = snap.asset_revision;
            run_.asset_epoch = snap.asset_epoch;
            run_.provider_mod_id = snap.provider_mod_id;
        }
    }
    if (stale) {
        (void)live_catalog_->release_song_snapshot(pin_handle);
    }
}

void GameplayContext::set_sandbox_mode(ArkSandboxMode mode) {
    const bool leaving_offline = sandbox_mode() == ARK_SANDBOX_OFFLINE && mode != ARK_SANDBOX_OFFLINE;
    if (leaving_offline) {
        if (is_blank_sandbox_mode()) set_blank_sandbox_mode(false);
        if (is_time_frozen()) set_time_frozen(false);
        (void)set_no_fail(false);
        clear_gauge_override();
        judgement_gates_.store(0, std::memory_order_release);
        if (telemetry_) telemetry_->set_finish_suppressed(active_scene(), false);
    }
    // Publish revocation together with releasing the reservation under the stage lock.
    std::lock_guard lock(mutex_);
    if (leaving_offline) {
        gates_owner_.reset();
        preview_owner_.reset();
        if (pending_sandbox_) cancel_launch_options_locked(pending_sandbox_->token);
        preview_active_ = false;
        preview_latest_id_ = 0;
        preview_return_ms_ = 0;
        preview_last_settled_ms_ = 0;
        preview_was_frozen_ = false;
        preview_was_finish_suppressed_ = false;
    }
    sandbox_mode_.store(mode, std::memory_order_release);
}

ArkSandboxMode GameplayContext::sandbox_mode() const noexcept {
    return sandbox_mode_.load(std::memory_order_acquire);
}

void GameplayContext::attach_game_scene(void* game_scene, std::string_view song_id, int32_t difficulty) {
    void* previous = active_scene();
    if (previous == game_scene) return;
    if (previous) detach_game_scene(previous);
    uint64_t generation = 0;
    {
        std::lock_guard lock(mutex_);
        if (pushed_blank_sandbox_ && pushed_blank_sandbox_->game_scene != game_scene) {
            cancel_launch_options_locked(pushed_blank_sandbox_->token);
            pushed_blank_sandbox_.reset();
        }
        active_scene_ = game_scene;
        scene_init_completed_ = false;
        if (game_scene) {
            // The game also uses AudioManager outside gameplay. Exclude menu calls.
            for (auto* counts : {&burst_counts_, &hit_sfx_counts_}) {
                counts->forwarded.store(0, std::memory_order_relaxed);
                counts->suppressed.store(0, std::memory_order_relaxed);
            }
            invalidate_frame_sample();
            generation = ++scene_generation_;
            chart_identity_ = {std::string(song_id), difficulty};
            chart_revision_ = 1;
            run_ = {};
            forced_theme_ = false;
            run_.phase = RunPhase::Preparing;
            run_.game_generation = generation;
            preview_active_ = false;
            preview_return_ms_ = 0;
            preview_last_settled_ms_ = 0;
            preview_latest_id_ = 0;
            preview_was_frozen_ = false;
            preview_was_finish_suppressed_ = false;
            live_aff_loaded_ = false;
            live_aff_doc_ = {};
            live_aff_text_.clear();
            scroll_speed_override_.reset();
            bpm_base_override_.reset();
            active_fingers_.clear();
            custom_hold_activated_.clear();
            masked_custom_notes_.clear();
            auto_custom_aff_checked_ = false;
            extended_chart_end_ms_ = 0;
        }
    }
    if (capabilities_ && game_scene) capabilities_->scene_changed(generation, true);
    if (isolator_ && game_scene) isolator_->begin_gameplay_session(song_id, game_scene);
    if (game_scene && !song_id.empty()) ensure_run_snapshot_pinned(song_id, difficulty, generation);
    if (audio_) audio_->forget_song();
    if (game_scene) track_chart_notes(game_scene);
}

void GameplayContext::detach_game_scene(void* game_scene) {
    void* detached = nullptr;
    uint64_t generation = 0;
    uint64_t pin_to_release = 0;
    std::vector<TrackLane> retired_lanes;
    std::vector<TrackMesh3D> retired_meshes_3d;
    {
        std::lock_guard lock(mutex_);
        if (!game_scene || active_scene_ == game_scene) {
            if (active_scene_) {
                run_.chart = chart_identity_;
                run_.chart_revision = chart_revision_;
                run_.offline = sandbox_mode() == ARK_SANDBOX_OFFLINE;
                if (isolator_) run_.not_saved_latched |= isolator_->should_force_result_not_saved({}, active_scene_);
                run_.phase = RunPhase::Exited;
                pin_to_release = std::exchange(run_.snapshot_pin_handle, 0);
            }
            detached = active_scene_;
            generation = scene_generation_;
            active_scene_ = nullptr;
            if (pushed_blank_sandbox_ && detached == pushed_blank_sandbox_->game_scene) {
                pushed_blank_sandbox_.reset();
            }
            // A request staged during the outgoing scene belongs to its successor.
            if (detached && pending_sandbox_ && pending_sandbox_->target_generation == scene_generation_) {
                cancel_launch_options_locked(pending_sandbox_->token);
            }
            scene_init_completed_ = false;
            original_no_fail_.reset();
            no_fail_owner_.reset();
            gates_owner_.reset();
            pause_owner_.reset();
            finish_owner_.reset();
            preview_owner_.reset();
            blank_owner_.reset();
            judgement_gates_.store(0, std::memory_order_release);
            arc_mesh_starts_.clear();
            gameplay_thread_ = {};
            retired_lanes.swap(track_lanes_);
            lanes_track_ = kInvalidNodeHandle;
            retired_meshes_3d.swap(track_meshes_3d_);
            meshes_3d_track_ = kInvalidNodeHandle;
            track_touch_count_ = 0;
            chart_identity_ = {};
            hud_jacket_override_.clear();
            chart_revision_ = 0;
            preview_active_ = false;
            preview_return_ms_ = 0;
            preview_last_settled_ms_ = 0;
            preview_latest_id_ = 0;
            preview_was_frozen_ = false;
            preview_was_finish_suppressed_ = false;
            live_aff_loaded_ = false;
            live_aff_doc_ = {};
            live_aff_text_.clear();
            scroll_speed_override_.reset();
            bpm_base_override_.reset();
            active_fingers_.clear();
            custom_hold_activated_.clear();
            masked_custom_notes_.clear();
            auto_custom_aff_checked_ = false;
            extended_chart_end_ms_ = 0;
        }
    }
    if (capabilities_ && detached) capabilities_->scene_changed(generation, false);
    remove_track_lane_meshes(retired_lanes);
    if (cocos_) {
        for (const auto& m : retired_meshes_3d) {
            if (m.draw_node) cocos_->remove_node(m.draw_node);
        }
    }
    if (detached) {
        if (logger_ && sandbox_mode() == ARK_SANDBOX_OFFLINE) {
            logger_->log(ARK_LOG_INFO, "HitFeedback",
                "scene=" + std::to_string(generation) +
                " burst_hooks=" + std::to_string(has_judgement_gate(JudgementGate::Burst)) +
                " burst_forwarded=" + std::to_string(burst_counts_.forwarded.load(std::memory_order_relaxed)) +
                " burst_suppressed=" + std::to_string(burst_counts_.suppressed.load(std::memory_order_relaxed)) +
                " sfx_hook=" + std::to_string(has_judgement_gate(JudgementGate::HitSfx)) +
                " sfx_forwarded=" + std::to_string(hit_sfx_counts_.forwarded.load(std::memory_order_relaxed)) +
                " sfx_suppressed=" + std::to_string(hit_sfx_counts_.suppressed.load(std::memory_order_relaxed)));
        }
        invalidate_frame_sample();
        if (telemetry_) telemetry_->clear_active_scene(detached);
        if (audio_) audio_->forget_song();
        remove_blank_sandbox_exit_ui(detached, false);
        time_frozen_.store(false, std::memory_order_release);
        const bool was_blank = blank_sandbox_.exchange(false, std::memory_order_acq_rel);
        resume_after_freeze_ = false;
        blank_hidden_render_notes_.clear();
        if (was_blank) {
            if (audio_) {
                audio_->set_native_bgm_suppressed(false);
                (void)audio_->stop_all_bgm();
            }
            notify_blank_sandbox_state(false);
        }
        if (note_pipeline_) note_pipeline_->forget_scene_notes(detached);
        if (telemetry_) telemetry_->set_finish_suppressed(detached, false);
        clear_gauge_override();
        if (isolator_) isolator_->end_gameplay_session(detached);
    }
    if (pin_to_release && live_catalog_) {
        (void)live_catalog_->release_song_snapshot(pin_to_release);
    }
}

bool GameplayContext::is_active() const noexcept {
    std::lock_guard lock(mutex_);
    return active_scene_ != nullptr;
}

void* GameplayContext::active_scene() const noexcept {
    std::lock_guard lock(mutex_);
    return active_scene_;
}

bool GameplayContext::chart_is_mirrored() const {
    if (!on_scene_thread()) return false;
    const auto chart = bindings::GameSceneView(active_scene(), bindings_.get()).logic_chart();
    return chart && chart.is_mirror();
}

GameplayChartIdentity GameplayContext::resolve_chart_identity_locked() const {
    if (!chart_identity_.song_id.empty()) return chart_identity_;
    const auto& b = bindings_.get();
    const bindings::GameSceneView scene(active_scene_, b);
    if (!scene) return {};
    const auto identity = [&b](void* ptr, int32_t difficulty) -> GameplayChartIdentity {
        if (!ptr || difficulty < 0 || difficulty > 4) return {};
        const auto id = bindings::SongView(ptr, b).song_select_id_view();
        if (!id || id->empty() || id->size() > 128 || !is_valid_custom_song_id(*id)) return {};
        return {std::string(*id), difficulty};
    };

    // TransitionShutter can enter a constructed scene before init. Its song alone
    // must not publish chart readiness or consume the next launch reservation.
    if (scene_init_completed_ && b.verified_layout) {
        auto chart = identity(scene.song_ptr(), scene.difficulty());
        if (!chart.song_id.empty()) return chart;
    }
    const auto hud = scene.ui_layer();
    if (!hud || !ui_layer_vt_ ||
        reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(hud.raw())) != ui_layer_vt_) {
        return {};
    }
    return identity(hud.song_ptr(), hud.difficulty());
}

GameplayChartIdentity GameplayContext::chart_identity() const {
    const bool native = on_scene_thread();
    std::lock_guard lock(mutex_);
    return native ? resolve_chart_identity_locked() : chart_identity_;
}

void GameplayContext::bind_scene_root(void* scene, ArkNodeHandle root, uint64_t generation) {
    std::lock_guard lock(mutex_);
    if (!scene || scene != active_scene_) return;
    if (root) run_.root = root;
    if (generation) run_.scene_generation = generation;
}

GameRun GameplayContext::run_snapshot() const {
    std::lock_guard lock(mutex_);
    auto copy = run_;
    if (active_scene_) {
        copy.chart = chart_identity_;
        copy.chart_revision = chart_revision_;
        copy.offline = sandbox_mode() == ARK_SANDBOX_OFFLINE;
        if (isolator_ && !copy.not_saved_latched)
            copy.not_saved_latched = isolator_->should_force_result_not_saved({}, active_scene_);
    }
    return copy;
}

GameplayControlOwners GameplayContext::control_owners() const {
    std::lock_guard lock(mutex_);
    auto owner_name = [](const core::OwnerToken& tok) -> std::string {
        return (tok && tok->active()) ? tok->mod_id : std::string{};
    };
    GameplayControlOwners out{};
    out.no_fail = owner_name(no_fail_owner_);
    out.pause = owner_name(pause_owner_);
    out.finish = owner_name(finish_owner_);
    out.gates = owner_name(gates_owner_);
    out.preview = owner_name(preview_owner_);
    out.blank = owner_name(blank_owner_);
    out.gauge = owner_name(gauge_owner_);
    return out;
}

bool GameplayContext::mark_settled(uint64_t run) {
    std::lock_guard lock(mutex_);
    if (!run_.entered() || run_.run_id != run || run_.settled) return false;
    run_.settled = true;
    run_.phase = RunPhase::Settled;
    return true;
}

void GameplayContext::refresh_run_facts() {
    if (!on_scene_thread()) return;
    std::string discovered;
    int32_t discovered_difficulty = -1;
    void* scene;
    uint64_t generation;
    {
        std::lock_guard lock(mutex_);
        scene = active_scene_;
        if (!scene) return;
        generation = scene_generation_;
        if (chart_identity_.song_id.empty()) {
            chart_identity_ = resolve_chart_identity_locked();
            discovered = chart_identity_.song_id;
            discovered_difficulty = chart_identity_.difficulty;
        }
        if (run_.phase == RunPhase::Entered && !chart_identity_.song_id.empty() && chart_identity_.difficulty >= 0)
            run_.phase = RunPhase::Playing;
        run_.offline = sandbox_mode() == ARK_SANDBOX_OFFLINE;
    }
    if (!discovered.empty()) {
        ensure_run_snapshot_pinned(discovered, discovered_difficulty, generation);
    }
    if (!isolator_) return;
    if (!discovered.empty()) isolator_->begin_gameplay_session(discovered, scene);
    if (!discovered.empty()) {
        const auto run = run_snapshot();
        if (run.entered()) isolator_->bind_result_run(scene, run.run_id, run.scene_generation,
                                                       run.chart.difficulty, run.chart_revision);
    }
    const bool ready = isolator_->result_isolation_ready(isolator_->runtime_status());
    const bool latched = isolator_->should_force_result_not_saved({}, scene);
    std::lock_guard lock(mutex_);
    if (!active_scene_ || generation != scene_generation_) return;
    run_.isolation_ready = ready;
    run_.not_saved_latched |= latched;
}

LiveGameplayState GameplayContext::read_state() const {
    if (!on_scene_thread()) return {};
    const auto frame = TypedEventBus::current_event().frame;
    const auto& b = bindings_.get();
    LiveGameplayState st{};

    void* scene = nullptr;
    {
        std::lock_guard lock(mutex_);
        scene = active_scene_;
        st.forced_theme = forced_theme_;
    }
    if (!scene) return st;
    if (frame && frame == sampled_frame_) return frame_state_;

    const bindings::GameSceneView sv(scene, b);
    st.active = true;
    if (b.verified_layout) st.game_mode = sv.game_mode();
    st.finished = sv.is_finished();
    st.paused = sv.is_paused();

    const auto game = sv.game_model();
    if (!game) return st;

    if (game.is_paused()) {
        st.paused = true;
    }

    if (const auto timeline = game.timeline()) {
        st.time_ms = timeline.effective_time_ms();
    }

    if (const auto gs = game.score_state()) {
        st.score     = gs.score();
        st.hp        = gs.hp();
        st.combo     = gs.combo();
        st.max_combo = gs.max_combo();
        st.max_pure  = gs.max_pure();
        st.pure      = gs.pure();
        st.far       = gs.far();
        st.lost      = gs.lost();
    }

    if (frame) {
        frame_state_ = st;
        sampled_frame_ = frame;
    }
    return st;
}

int32_t GameplayContext::current_time_ms() const {
    return read_state().time_ms;
}

float GameplayContext::current_hp() const {
    return read_state().hp;
}

ArkNodeHandle GameplayContext::scene_handle() const {
    if (!cocos_ || !on_scene_thread()) return kInvalidNodeHandle;
    auto run = run_snapshot();
    if (run.phase == RunPhase::Exited) return kInvalidNodeHandle;
    if (run.root) return cocos_->is_valid(run.root) ? run.root : kInvalidNodeHandle;
    void* scene = active_scene();
    return cocos_->wrap_borrowed_node(scene, scene);
}

ArkNodeHandle GameplayContext::background_layer_handle() const {
    if (!on_scene_thread()) return kInvalidNodeHandle;
    void* scene = active_scene();
    if (!cocos_ || !scene) return kInvalidNodeHandle;
    void* background = bindings::GameSceneView(scene, bindings_.get()).background_layer().raw();
    return cocos_->wrap_borrowed_node(background, scene);
}

ArkNodeHandle GameplayContext::ui_layer_handle() const {
    if (!on_scene_thread()) return kInvalidNodeHandle;
    if (!cocos_) return kInvalidNodeHandle;
    void* scene = active_scene();
    if (!scene) return kInvalidNodeHandle;
    void* ui_layer = bindings::GameSceneView(scene, bindings_.get()).ui_layer().raw();
    return cocos_->wrap_borrowed_node(ui_layer, scene);
}

ArkNodeHandle GameplayContext::hp_bar_handle() const {
    if (!on_scene_thread()) return kInvalidNodeHandle;
    if (!cocos_) return kInvalidNodeHandle;
    void* scene = active_scene();
    if (!scene) return kInvalidNodeHandle;
    const auto bg_layer = bindings::GameSceneView(scene, bindings_.get()).background_layer();
    if (!bg_layer) return kInvalidNodeHandle;
    void* hp_bar = bg_layer.hp_bar().raw();
    return cocos_->wrap_borrowed_node(hp_bar, scene);
}

ArkNodeHandle GameplayContext::track_layer_handle() const {
    if (!on_scene_thread()) return kInvalidNodeHandle;
    if (!cocos_) return kInvalidNodeHandle;
    void* scene = active_scene();
    if (!scene) return kInvalidNodeHandle;
    void* track_layer = bindings::GameSceneView(scene, bindings_.get()).track_layer().raw();
    return cocos_->wrap_borrowed_node(track_layer, scene);
}

bool GameplayContext::protect_write(std::string_view reason, bool joint, bool replay) {
    const auto owner = core::current_owner();
    if (!isolator_ || sandbox_mode() != ARK_SANDBOX_OFFLINE ||
        (owner && !owner->permits(ARK_CAP_TIMELINE_CONTROL)) ||
        (!replay && isolator_->is_playfield_controlled())) return false;
    const auto run = run_snapshot();
    if (run.settled || run.phase == RunPhase::Exited || !active_scene()) return false;
    if (joint && audio_ && audio_->song_busy(owner)) return false;
    if (owner && !control_resources_.track(owner->mod_id,
            [this](std::string_view) { release_controls(); }, 570)) return false;
    if (joint && !replay && timing_) return timing_->reserve_control(reason, true);
    return isolator_->protect_write(active_scene(), run.run_id, reason);
}

void GameplayContext::release_controls() {
    const auto& owner = core::current_owner();
    if (!owner || !on_scene_thread()) return;
    {
        std::lock_guard lock(mutex_);
        if (pending_sandbox_ && pending_sandbox_->owner == owner) cancel_launch_options_locked(pending_sandbox_->token);
    }
    if (gauge_owner_ == owner) clear_gauge_override();
    if (gates_owner_ == owner) {
        judgement_gates_.store(0, std::memory_order_release);
        gates_owner_.reset();
    }
    if (no_fail_owner_ == owner) {
        const bindings::GameSceneView scene(active_scene(), bindings_.get());
        if (original_no_fail_ && scene.no_fail().value_or(false))
            scene.set_no_fail_flag(*original_no_fail_);
        original_no_fail_.reset();
        no_fail_owner_.reset();
    }
    if (preview_owner_ == owner) {
        const bool was_preview = preview_active_;
        const bool was_finish_suppressed = preview_was_finish_suppressed_;
        preview_active_ = false;
        preview_latest_id_ = 0;
        preview_was_finish_suppressed_ = false;
        preview_owner_.reset();
        if (timing_) timing_->set_previewing_notes(false);
        if (was_preview && telemetry_ && !is_blank_sandbox_mode() && !was_finish_suppressed && !finish_owner_) {
            (void)telemetry_->set_finish_suppressed(active_scene(), false);
        }
    }
    if (blank_owner_ == owner) (void)set_blank_sandbox_mode(false);
    if (pause_owner_ == owner) (void)set_time_frozen(false);
    if (finish_owner_ == owner) (void)set_finish_suppressed(false);
}

bool GameplayContext::set_hp(float new_hp) {
    if (!on_scene_thread()) return false;
    if (isolator_ && isolator_->is_playfield_controlled()) return false;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "GameplayContext",
                         "Blocked set_hp(): requires ARK_SANDBOX_OFFLINE");
        }
        return false;
    }

    void* scene = active_scene();
    if (!scene) return false;
    const auto game = bindings::GameSceneView(scene, bindings_.get()).game_model();
    if (!game) return false;
    const auto gs = game.score_state();
    if (!gs) return false;

    if (!std::isfinite(new_hp) || !protect_write("custom_hp")) return false;
    const float clamped = std::clamp(new_hp, 0.0f, 100.0f);
    gs.set_hp(clamped);
    invalidate_frame_sample();
    return true;
}

bool GameplayContext::add_hp(float delta_hp) {
    if (!is_active()) return false;
    return set_hp(current_hp() + delta_hp);
}

bool GameplayContext::end_game(bool track_lost) {
    if (!on_scene_thread()) return false;
    if (isolator_ && isolator_->is_playfield_controlled()) return false;
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "GameplayContext",
                         "Blocked end_game(): requires ARK_SANDBOX_OFFLINE");
        }
        return false;
    }

    void* scene = active_scene();
    if (!scene) return false;

    const bindings::GameSceneView sv(scene, bindings_.get());
    if (sv.is_finished() || is_finish_suppressed()) {
        return false;
    }

    if (!sv.has_finish_vcall()) {
        return false;
    }

    if (!protect_write(track_lost ? "custom_end_game_lost" : "custom_end_game_clear")) return false;

    invalidate_frame_sample();
    sv.finish_vcall(track_lost);
    return true;
}

bool GameplayContext::set_no_fail(bool enabled) {
    // Revocation must still allow restoration of the original native flag.
    const auto eligibility = get_eligibility();
    if (enabled) {
        if (!eligibility.no_fail.allows()) return false;
    } else if (!eligibility.no_fail.eligible || !isolator_) {
        return false;
    }
    const bindings::GameSceneView scene(active_scene(), bindings_.get());
    const auto native_flag = scene.no_fail();
    if (!native_flag || eligibility.scene_generation != scene_generation()) return false;
    const auto owner = core::current_owner();
    if (no_fail_owner_ && owner && no_fail_owner_ != owner) return false;
    if (enabled) {
        if (!protect_write("no_fail")) return false;
        no_fail_owner_ = owner;
        if (!original_no_fail_) original_no_fail_ = native_flag;
        scene.set_no_fail_flag(true);
    } else if (original_no_fail_) {
        if (*native_flag) scene.set_no_fail_flag(*original_no_fail_);
        original_no_fail_.reset();
        no_fail_owner_.reset();
    }
    return true;
}

bool GameplayContext::is_no_fail() const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread()) return false;
    return bindings::GameSceneView(active_scene(), bindings_.get()).no_fail().value_or(false);
}

bool GameplayContext::quit_to_song_select() {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread() || !isolator_) return false;
    const bindings::GameSceneView scene(active_scene(), bindings_.get());
    if (!scene || scene.is_finished() || !bindings_.get().verified_layout) return false;
    if (!protect_write("quit_to_song_select")) return false;
    return scene.try_quit_requested_vcall(false);
}

bool GameplayContext::set_not_saved(bool force_not_saved) {
    if (!isolator_) return false;
    isolator_->set_force_not_saved(force_not_saved);
    return true;
}

bool GameplayContext::set_judgement_suppressed(bool judge, bool burst, bool hit_sfx) {
    if ((judge || burst || hit_sfx) && isolator_ && isolator_->is_playfield_controlled()) return false;
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread() || !isolator_) return false;
    const auto mask = static_cast<uint8_t>(
        (judge ? static_cast<uint8_t>(JudgementGate::Score) : 0) |
        (burst ? static_cast<uint8_t>(JudgementGate::Burst) : 0) |
        (hit_sfx ? static_cast<uint8_t>(JudgementGate::HitSfx) : 0));
    if ((mask & supported_judgement_gates_) != mask) return false;
    const auto owner = core::current_owner();
    if (gates_owner_ && owner && gates_owner_ != owner) return false;
    if (mask && !protect_write("judgement_suppression")) return false;
    gates_owner_ = mask ? owner : nullptr;
    judgement_gates_.store(mask, std::memory_order_release);
    return true;
}

void GameplayContext::record_hit_feedback(JudgementGate gate, bool suppressed) noexcept {
    auto& counts = gate == JudgementGate::HitSfx ? hit_sfx_counts_ : burst_counts_;
    auto& counter = suppressed ? counts.suppressed : counts.forwarded;
    counter.fetch_add(1, std::memory_order_relaxed);
}

bool GameplayContext::suppresses_judgement(JudgementGate gate, const void* score) const {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread()) return false;
    const bool explicit_gate =
        (judgement_gates_.load(std::memory_order_acquire) & static_cast<uint8_t>(gate)) != 0;
    const bindings::GameSceneView scene(active_scene(), bindings_.get());
    const auto game = scene.game_model();
    bool past_strict_b = false;
    if (!explicit_gate && timing_) {
        const int32_t cutoff_b = timing_->note_hide_after_ms();
        if (cutoff_b != std::numeric_limits<int32_t>::max()) {
            const auto timeline = game.timeline();
            past_strict_b = timeline && timeline.effective_time_ms() > cutoff_b;
        }
    }
    if (!explicit_gate && !past_strict_b) return false;
    if (!score) return true;
    return game.score_state().raw() == score;
}

uint64_t GameplayContext::scene_generation() const noexcept {
    std::lock_guard lock(mutex_);
    return scene_generation_;
}

void GameplayContext::set_session_mode_override_for_test(std::optional<GameplaySessionMode> mode) {
    std::lock_guard lock(mutex_);
    test_session_mode_override_ = mode;
}

GameplayEligibilitySnapshot GameplayContext::get_eligibility(bool timeline_permitted) const {
    auto mode_to_str = [](GameplaySessionMode m) -> const char* {
        switch (m) {
            case GameplaySessionMode::NormalSingle: return "normal_single";
            case GameplaySessionMode::World: return "world";
            case GameplaySessionMode::Course: return "course";
            case GameplaySessionMode::LinkPlay: return "linkplay";
            case GameplaySessionMode::SpecialScene: return "special_scene";
            case GameplaySessionMode::Challenge: return "challenge";
            case GameplaySessionMode::Degraded: return "degraded";
            case GameplaySessionMode::Inactive:
            default: return "inactive";
        }
    };

    GameplayEligibilitySnapshot snap{};
    void* scene = nullptr;
    std::optional<GameplaySessionMode> test_mode;
    bool init_completed = false;
    bool on_gameplay_thread = false;
    {
        std::lock_guard lock(mutex_);
        scene = active_scene_;
        snap.scene_generation = scene_generation_;
        snap.chart_revision = chart_revision_;
        test_mode = test_session_mode_override_;
        init_completed = scene_init_completed_;
        on_gameplay_thread = gameplay_thread_ == std::this_thread::get_id();
    }

    // Pin one revision. Another provider advertising the same public tag
    // cannot make this particular service's bindings usable.
    const auto graph = capabilities_ ? capabilities_->load() : nullptr;
    snap.capability_version = graph ? graph->version : 0;
    const auto* gameplay = graph ? graph->find_module("gameplay") : nullptr;
    const auto* timing = graph ? graph->find_module("timing") : nullptr;
    const auto status = [](const ModuleCapabilityStatus* module, std::string_view key) -> const CapabilityStatus* {
        if (!module) return nullptr;
        const auto& facts = module->capability_statuses;
        const auto it = std::ranges::find(facts, key, &CapabilityStatus::capability);
        return it != facts.end() ? &*it : nullptr;
    };
    const auto* timeline_status = status(timing, "gameplay_timeline");
    const auto owner = core::current_owner();
    timeline_permitted &= !owner || owner->permits(ARK_CAP_TIMELINE_CONTROL);
    const bool busy = isolator_ && isolator_->is_playfield_controlled();
    const bool joint_busy = (timing_ && timing_->control_busy(true)) ||
                            (!timing_ && audio_ && audio_->song_busy(owner));
    snap.active = (scene != nullptr);
    snap.offline_sandbox = (sandbox_mode() == ARK_SANDBOX_OFFLINE);
    snap.timeline_ready = capabilities_
        ? timeline_status && timing->is_active() && timeline_status->active
        : timing_ && timing_->clock_hooked();
    if (isolator_) {
        const auto iso = isolator_->runtime_status();
        snap.isolation_ready = isolator_->result_isolation_ready(iso);
    }

    const auto& b = bindings_.get();
    // Reading native objects is only valid on their owning thread.
    const bindings::GameSceneView sv(on_gameplay_thread ? scene : nullptr, b);
    const bool finished = sv && sv.is_finished();
    const bool has_game_model = sv && sv.game_model();
    // Arcaea's GameLoadingScene invokes GameScene::onEnter() before GameScene::init()
    // constructs GameModel, while GameScene::GameScene() has already populated song_ptr_,
    // special_modifier_, and game_mode_. Classify pre-init scenes from those constructor
    // fields so practice mods attaching on on_scene_enter work cleanly, while still
    // requiring a live GameModel for preview_eligible and marking post-init missing
    // GameModel as Degraded.
    const bool pre_init_constructed = sv && !has_game_model && !init_completed && sv.song_ptr() != nullptr;

    if (!scene) {
        snap.mode = GameplaySessionMode::Inactive;
    } else if (!on_gameplay_thread) {
        snap.mode = GameplaySessionMode::Degraded;
    } else if (test_mode.has_value()) {
        snap.mode = *test_mode;
    } else if (!has_game_model && !pre_init_constructed) {
        snap.mode = GameplaySessionMode::Degraded;
    } else if (sv.special_modifier() != nullptr) {
        snap.mode = GameplaySessionMode::SpecialScene;
    } else {
        switch (sv.game_mode()) {
            case 0: snap.mode = GameplaySessionMode::NormalSingle; break;
            case 1: snap.mode = GameplaySessionMode::World; break;
            case 2: snap.mode = GameplaySessionMode::Course; break;
            case 3: snap.mode = GameplaySessionMode::LinkPlay; break;
            case 4: snap.mode = GameplaySessionMode::Challenge; break;
            default: snap.mode = GameplaySessionMode::Degraded; break;
        }
    }
    snap.mode_name = mode_to_str(snap.mode);

    // The session fields and operation-specific checks share the same rules.
    // No-Fail is independent of the single-player and live-timeline checks.
    struct Denial {
        std::string code;
        std::string message;
        bool retryable = false;
    };
    Denial scene_denial;
    if (!scene) scene_denial = {"inactive", "No active GameScene", true};
    else if (!on_gameplay_thread) scene_denial = {"wrong_thread", "Gameplay requires the gameplay thread", true};
    else if (finished) scene_denial = {"scene_finished", "Gameplay session has already finished"};
    else if (!snap.offline_sandbox) {
        scene_denial = {"not_offline", "Practice & preview require ARK_SANDBOX_OFFLINE"};
    } else if (gameplay && (!graph->scene_active || graph->scene_generation != snap.scene_generation)) {
        scene_denial = {"stale_scene_generation", "GameScene changed during the query", true};
    }
    Denial session_denial = scene_denial;
    if (session_denial.code.empty() && snap.mode != GameplaySessionMode::NormalSingle) {
        session_denial = {"mode_" + snap.mode_name,
                          "Practice & preview are only permitted in normal single-player mode (current: " +
                          snap.mode_name + ")"};
    }
    Denial seek_denial = session_denial;
    if (seek_denial.code.empty()) {
        if (is_blank_sandbox_mode()) seek_denial = {"blank_sandbox", "Blank sandbox owns the timeline"};
        else if (!has_game_model || !sv.game_model().timeline()) {
            seek_denial = {"timeline_unavailable", "GameModel timeline is not available", true};
        }
    }
    static const Denial controlled{"playfield_controlled", "A scene controller owns this chart and timeline", true};
    const auto assess = [&](const ModuleCapabilityStatus* module, const CapabilityStatus* fact,
                            bool local_binding, bool resources, const Denial& denial, bool conflict) {
        GameplayAvailability op{};
        // A standalone context has no module registry. A configured publisher
        // without a revision (startup or shutdown) always fails closed.
        op.supported = capabilities_ ? fact && fact->supported : local_binding;
        op.ready = op.supported && resources && (!capabilities_ || (module && module->is_active() && fact->active));
        op.permitted = timeline_permitted;
        op.eligible = denial.code.empty();
        op.busy = busy || conflict;
        if (capabilities_ && !graph) op.reason = "unavailable";
        else if (!op.supported) op.reason = "unsupported";
        else if (!op.permitted) op.reason = "denied";
        else if (!op.ready) {
            op.reason = fact && !fact->active && !fact->reason.empty() ? fact->reason : "not_ready";
            op.retryable = module && (module->stage == ModuleStage::WaitingForGl ||
                                      module->stage == ModuleStage::Deferred);
        } else if (conflict && !busy) {
            op.reason = "busy";
            op.retryable = true;
        } else if (!op.eligible || op.busy) {
            const auto& cause = op.eligible ? controlled : denial;
            op.reason = cause.code;
            op.retryable = cause.retryable;
        } else op.reason.clear();
        return op;
    };
    const bool model_binding = b.gameplay.game_scene_game_model_offset != 0;
    const bool no_fail_binding = b.gameplay.game_scene_no_fail_offset != 0;
    snap.preview = assess(gameplay, status(gameplay, "gameplay_preview"), model_binding,
                          audio_ && snap.isolation_ready, seek_denial, joint_busy);
    snap.practice = assess(timing, timeline_status, model_binding,
                           audio_ && timing_ && snap.isolation_ready, seek_denial, joint_busy);
    snap.no_fail = assess(gameplay, status(gameplay, "gameplay_no_fail"), no_fail_binding,
                          no_fail_binding && snap.isolation_ready, scene_denial,
                          on_gameplay_thread && no_fail_owner_ && no_fail_owner_ != owner);

    // Legacy fields are caller-neutral. A controller takes precedence over
    // session restrictions, and practice registration can precede GameModel init.
    if (busy && scene && on_gameplay_thread) session_denial = controlled;
    if (session_denial.code.empty()) {
        snap.preview_eligible = snap.preview.ready && snap.preview.eligible;
        if (isolator_ && !snap.isolation_ready) {
            session_denial = {"isolation_unavailable", "Native result isolation hooks are incomplete"};
        } else {
            snap.practice_eligible = !capabilities_ || snap.practice.ready;
            if (capabilities_ && !snap.preview.ready) {
                session_denial = {snap.preview.supported ? "not_ready" : "unsupported", "Gameplay preview is unavailable"};
            }
        }
    }
    snap.deny_code = std::move(session_denial.code);
    snap.deny_reason = std::move(session_denial.message);
    return snap;
}

void GameplayContext::bind_game_image(const core::IBinaryImage& image) noexcept {
    std::lock_guard lock(mutex_);
    image_base_ = image.base_address();
}

void GameplayContext::set_mock_gauge_context_for_test(std::optional<ArkGameplayGaugeContext> ctx) {
    std::lock_guard lock(mutex_);
    mock_gauge_ctx_ = ctx;
}

std::optional<ArkGameplayGaugeContext> GameplayContext::active_gauge_override_for_test() const {
    std::lock_guard lock(mutex_);
    if (pending_gauge_override_) return pending_gauge_override_;
    return active_gauge_override_;
}

ArkGameplayGaugeContext GameplayContext::read_gauge_context() const {
    ArkGameplayGaugeContext out{};
    out.partner_id = -1;
    out.scene_gauge_type = -1;
    out.effective_gauge_type = -1;
    out.gauge_visual = -1;
    out.skill_sealed = -1;
    out.skill_active = -1;
    out.valid = 0;

    void* scene = nullptr;
    uintptr_t img_base = 0;
    {
        std::lock_guard lock(mutex_);
        if (mock_gauge_ctx_) return *mock_gauge_ctx_;
        scene = active_scene_;
        img_base = image_base_;
    }

    const auto& b = bindings_.get();
    const auto gm = bindings::GameManagerView::from_isolation_global(img_base, b);
    const auto ud = gm ? gm.user_data() : bindings::UserDataView(nullptr, b);
    const auto cm = ud ? ud.character_manager() : bindings::CharacterManagerView(nullptr, b);
    if (ud) {
        out.skill_sealed = ud.is_skill_sealed() ? 1 : 0;
    }

    if (scene) {
        const bindings::GameSceneView sv(scene, b);
        out.scene_gauge_type = sv.gauge_type();
        void* ch_ptr = sv.character_ptr();
        if (!ch_ptr && cm) ch_ptr = cm.selected_character().raw();
        void* ab = sv.character_ability();
        out.skill_active = (ab != nullptr) ? 1 : 0;
        if (ch_ptr) {
            const bindings::CharacterView ch(ch_ptr, b);
            out.partner_id = ch.character_id();
            if (out.skill_sealed < 0) {
                if (ab != nullptr) {
                    out.skill_sealed = 0;
                } else if (ch.character_ability() != nullptr) {
                    out.skill_sealed = 1;
                } else {
                    out.skill_sealed = 0;
                }
            }
        }
        if (ab != nullptr) {
            if (auto gt = sv.ability_gauge_type()) out.effective_gauge_type = *gt;
            if (auto gv = sv.ability_gauge_visual()) out.gauge_visual = *gv;
        }
        if (out.scene_gauge_type > 0) {
            out.effective_gauge_type = out.scene_gauge_type;
        } else if (out.effective_gauge_type < 0) {
            out.effective_gauge_type = std::max<int32_t>(0, out.scene_gauge_type);
        }
        out.valid = 1;
        return out;
    }

    if (cm) {
        const auto ch = cm.selected_character();
        if (ch) {
            out.partner_id = ch.character_id();
            out.scene_gauge_type = 0;
            out.skill_active = (ch.character_ability() != nullptr && out.skill_sealed == 0) ? 1 : 0;
            out.valid = 1;
        }
    }
    return out;
}

bool GameplayContext::apply_native_partner_and_skill_locked(const ArkGameplayGaugeContext& ov) noexcept {
    if (image_base_ == 0) return false;
    const auto& b = bindings_.get();
    const auto gm = bindings::GameManagerView::from_isolation_global(image_base_, b);
    if (!gm) return false;
    const auto ud = gm.user_data();
    if (!ud) return false;
    const auto cm = ud.character_manager();

    if (!has_saved_native_gauge_state_) {
        saved_native_skill_sealed_ = ud.is_skill_sealed();
        gauge_user_ = ud.raw();
        const auto selected = cm ? cm.selected_character() : decltype(cm.selected_character())(nullptr, b);
        saved_native_partner_ = selected ? selected.character_id() : -1;
        has_saved_native_gauge_state_ = true;
    }

    bool partner_matched = false;
    if (ov.partner_id >= 0 && cm) {
        const auto target = cm.find_by_id(ov.partner_id);
        if (target) {
            cm.set_selected_character(target.raw());
            partner_matched = true;
        }
    }

    if (ov.partner_id >= 0 && !partner_matched) {
        ud.set_skill_sealed(true);
    } else if (ov.skill_sealed >= 0) {
        const bool want_sealed = (ov.skill_sealed != 0) || (ov.skill_active == 0);
        ud.set_skill_sealed(want_sealed);
    } else if (ov.skill_active >= 0) {
        ud.set_skill_sealed(ov.skill_active == 0);
    }
    if (cm && cm.selected_character()) written_native_partner_ = cm.selected_character().character_id();
    written_native_skill_sealed_ = ud.is_skill_sealed();
    return partner_matched;
}

void GameplayContext::restore_native_partner_and_skill_locked() noexcept {
    if (!has_saved_native_gauge_state_) return;
    if (image_base_ != 0) {
        const auto& b = bindings_.get();
        if (const auto gm = bindings::GameManagerView::from_isolation_global(image_base_, b)) {
            if (const auto ud = gm.user_data(); ud && ud.raw() == gauge_user_) {
                if (ud.is_skill_sealed() == written_native_skill_sealed_)
                    ud.set_skill_sealed(saved_native_skill_sealed_);
                if (const auto cm = ud.character_manager(); cm && saved_native_partner_ >= 0 &&
                    cm.selected_character() && cm.selected_character().character_id() == written_native_partner_) {
                    if (auto original = cm.find_by_id(saved_native_partner_)) cm.set_selected_character(original.raw());
                }
            }
        }
    }
    has_saved_native_gauge_state_ = false;
    gauge_user_ = nullptr;
    saved_native_partner_ = written_native_partner_ = -1;
    saved_native_skill_sealed_ = false;
}

bool GameplayContext::set_next_launch_gauge_override(const ArkGameplayGaugeContext& override_ctx) {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE) return false;
    const bool has_any = override_ctx.partner_id >= 0 || override_ctx.skill_sealed >= 0 ||
                         override_ctx.skill_active >= 0 || override_ctx.scene_gauge_type >= 0 ||
                         override_ctx.effective_gauge_type >= 0;
    const auto owner = core::current_owner();
    if (!has_any || !on_scene_thread() || !isolator_ ||
        (owner && (!owner->permits(ARK_CAP_TIMELINE_CONTROL) ||
         !control_resources_.track(owner->mod_id, [this](std::string_view) { release_controls(); }, 570)))) return false;

    std::lock_guard lock(mutex_);
    if (gauge_owner_ && gauge_owner_ != owner) return false;
    gauge_owner_ = owner;
    pending_gauge_override_ = override_ctx;
    // Staging never mutates a profile. Only the protected scene may consume this request.
    return true;
}

void GameplayContext::clear_gauge_override() {
    std::lock_guard lock(mutex_);
    if (core::current_owner() && gauge_owner_ != core::current_owner()) return;
    gauge_owner_.reset();
    pending_gauge_override_.reset();
    active_gauge_override_.reset();
    restore_native_partner_and_skill_locked();
}

void GameplayContext::on_before_game_scene_init(void* game_scene) {
    if (!game_scene || sandbox_mode() != ARK_SANDBOX_OFFLINE) return;
    std::lock_guard lock(mutex_);
    if (!pending_gauge_override_) return;
    if (isolator_) isolator_->begin_gameplay_session_for_scene(game_scene);
    if ((gauge_owner_ && !gauge_owner_->permits(ARK_CAP_TIMELINE_CONTROL)) ||
        !isolator_ || !isolator_->protect_build("gauge_override")) {
        pending_gauge_override_.reset();
        gauge_owner_.reset();
        return;
    }
    const ArkGameplayGaugeContext ov = *pending_gauge_override_;
    pending_gauge_override_.reset();
    active_gauge_override_ = ov;

    const bool partner_matched = apply_native_partner_and_skill_locked(ov);
    const bindings::GameSceneView sv(game_scene, bindings_.get());
    if (ov.scene_gauge_type > 0) {
        sv.set_gauge_type(ov.scene_gauge_type);
    } else if ((!partner_matched || ov.partner_id < 0) && ov.effective_gauge_type > 0) {
        sv.set_gauge_type(ov.effective_gauge_type);
    } else if (ov.scene_gauge_type == 0) {
        sv.set_gauge_type(0);
    }
}

void GameplayContext::mark_game_scene_initialized(void* game_scene) {
    if (!game_scene) return;
    bool reapply_no_fail = false;
    {
        std::lock_guard lock(mutex_);
        if (active_scene_ != game_scene) return;
        scene_init_completed_ = true;
        reapply_no_fail = original_no_fail_.has_value();
    }
    if (reapply_no_fail && get_eligibility().no_fail.allows() && active_scene() == game_scene) {
        bindings::GameSceneView(game_scene, bindings_.get()).set_no_fail_flag(true);
    }
}

void GameplayContext::on_game_scene_init_failed(void* game_scene) {
    if (!game_scene) return;
    if (isolator_) isolator_->end_gameplay_session(game_scene);
    clear_gauge_override();
}

void GameplayContext::on_after_game_scene_init(void* game_scene) {
    if (!game_scene) return;
    mark_game_scene_initialized(game_scene);
    bool had_override = false;
    {
        std::lock_guard lock(mutex_);
        had_override = active_gauge_override_.has_value();
    }
    if (!had_override || !logger_) return;
    const auto& b = bindings_.get();
    const bindings::GameSceneView sv(game_scene, b);
    const void* ch_ptr = sv.character_ptr();
    const int32_t pid = ch_ptr ? bindings::CharacterView(ch_ptr, b).character_id() : -1;
    const int32_t ab_gt = sv.ability_gauge_type().value_or(-1);
    logger_->log(ARK_LOG_INFO, "GameplayContext",
                 "Reconstructed replay gauge context: partner_id=" + std::to_string(pid) +
                     " ability=" + std::string(sv.character_ability() ? "active" : "none") +
                     " scene_gauge=" + std::to_string(sv.gauge_type()) +
                     " ability_gauge=" + std::to_string(ab_gt));
}

} // namespace ark::runtime
