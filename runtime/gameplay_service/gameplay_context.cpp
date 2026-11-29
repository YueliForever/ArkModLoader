#include "gameplay_service/gameplay_context.hpp"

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

#include "registry_service/registry_port.hpp"

namespace ark::runtime {

GameplayContext::GameplayContext(IUiBridgePort* cocos_bridge,
                                 ISandboxIsolationPort* isolator,
                                 core::ILogger* logger)
    : cocos_(cocos_bridge), isolator_(isolator), logger_(logger) {}

void GameplayContext::set_sandbox_mode(ArkSandboxMode mode) {
    if (sandbox_mode() == ARK_SANDBOX_OFFLINE && mode != ARK_SANDBOX_OFFLINE) {
        if (is_blank_sandbox_mode()) set_blank_sandbox_mode(false);
        if (is_time_frozen()) set_time_frozen(false);
        (void)set_no_fail(false);
        judgement_gates_.store(0, std::memory_order_release);
        if (telemetry_) telemetry_->set_finish_suppressed(active_scene(), false);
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
    {
        std::lock_guard lock(mutex_);
        active_scene_ = game_scene;
        if (game_scene) {
            chart_identity_ = {std::string(song_id), difficulty};
            chart_revision_ = 1;
            live_aff_loaded_ = false;
            live_aff_doc_ = {};
            live_aff_text_.clear();
            scroll_speed_override_.reset();
            bpm_base_override_.reset();
            active_fingers_.clear();
            custom_hold_activated_.clear();
            masked_custom_notes_.clear();
            auto_custom_aff_checked_ = false;
        }
    }
    if (isolator_ && game_scene) {
        std::string resolved_song_id(song_id);
        if (resolved_song_id.empty()) {
            resolved_song_id = chart_identity().song_id;
        }
        isolator_->begin_gameplay_session(resolved_song_id, game_scene);
    }
    if (telemetry_) telemetry_->reset_telemetry();
    if (audio_) audio_->forget_song();
    if (game_scene) track_chart_notes(game_scene);
}

void GameplayContext::detach_game_scene(void* game_scene) {
    void* detached = nullptr;
    std::vector<TrackLane> retired_lanes;
    std::vector<TrackMesh3D> retired_meshes_3d;
    {
        std::lock_guard lock(mutex_);
        if (!game_scene || active_scene_ == game_scene) {
            detached = active_scene_;
            active_scene_ = nullptr;
            original_no_fail_.reset();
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
            live_aff_loaded_ = false;
            live_aff_doc_ = {};
            live_aff_text_.clear();
            scroll_speed_override_.reset();
            bpm_base_override_.reset();
            active_fingers_.clear();
            custom_hold_activated_.clear();
            masked_custom_notes_.clear();
            auto_custom_aff_checked_ = false;
        }
    }
    remove_track_lane_meshes(retired_lanes);
    if (cocos_) {
        for (const auto& m : retired_meshes_3d) {
            if (m.draw_node) cocos_->remove_node(m.draw_node);
        }
    }
    if (detached) {
        remove_blank_sandbox_exit_ui(detached, false);
        time_frozen_.store(false, std::memory_order_release);
        const bool was_blank = blank_sandbox_.exchange(false, std::memory_order_acq_rel);
        resume_after_freeze_ = false;
        blank_hidden_render_notes_.clear();
        if (was_blank) notify_blank_sandbox_state(false);
        if (note_pipeline_) note_pipeline_->forget_scene_notes(detached);
        if (telemetry_) telemetry_->set_finish_suppressed(detached, false);
        if (isolator_) isolator_->end_gameplay_session();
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
    const auto chart = bindings::GameSceneView(active_scene(), bindings_.get()).logic_chart();
    return chart && chart.is_mirror();
}

GameplayChartIdentity GameplayContext::resolve_chart_identity_locked() const {
    if (!chart_identity_.song_id.empty()) return chart_identity_;
    const auto& b = bindings_.get();
    const uintptr_t ui_vtable = ui_layer_vt_;
    const auto hud = bindings::GameSceneView(active_scene_, b).ui_layer();
    if (!hud || !ui_vtable || hud.vtable_ptr() != ui_vtable) return {};
    const auto song = bindings::SongView(hud.song_ptr(), b);
    if (!song) return {};

    const auto view = song.song_select_id_view();
    if (!view || view->empty() || view->size() > 128) return {};
    if (!is_valid_custom_song_id(*view)) return {};
    return {std::string(*view), hud.difficulty()};
}

GameplayChartIdentity GameplayContext::chart_identity() const {
    std::lock_guard lock(mutex_);
    return resolve_chart_identity_locked();
}

LiveGameplayState GameplayContext::read_state() const {
    const auto& b = bindings_.get();
    LiveGameplayState st{};

    void* scene = nullptr;
    {
        std::lock_guard lock(mutex_);
        scene = active_scene_;
    }
    if (!scene) return st;

    const bindings::GameSceneView sv(scene, b);
    st.active = true;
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
        st.score    = gs.score();
        st.hp       = gs.hp();
        st.combo    = gs.combo();
        st.max_pure = gs.max_pure();
        st.pure     = gs.pure();
        st.far      = gs.far();
        st.lost     = gs.lost();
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
    void* scene = active_scene();
    return cocos_ ? cocos_->wrap_borrowed_node(scene, scene) : kInvalidNodeHandle;
}

ArkNodeHandle GameplayContext::background_layer_handle() const {
    void* scene = active_scene();
    if (!cocos_ || !scene) return kInvalidNodeHandle;
    void* background = bindings::GameSceneView(scene, bindings_.get()).background_layer().raw();
    return cocos_->wrap_borrowed_node(background, scene);
}

ArkNodeHandle GameplayContext::ui_layer_handle() const {
    if (!cocos_) return kInvalidNodeHandle;
    void* scene = active_scene();
    if (!scene) return kInvalidNodeHandle;
    void* ui_layer = bindings::GameSceneView(scene, bindings_.get()).ui_layer().raw();
    return cocos_->wrap_borrowed_node(ui_layer, scene);
}

ArkNodeHandle GameplayContext::hp_bar_handle() const {
    if (!cocos_) return kInvalidNodeHandle;
    void* scene = active_scene();
    if (!scene) return kInvalidNodeHandle;
    const auto bg_layer = bindings::GameSceneView(scene, bindings_.get()).background_layer();
    if (!bg_layer) return kInvalidNodeHandle;
    void* hp_bar = bg_layer.hp_bar().raw();
    return cocos_->wrap_borrowed_node(hp_bar, scene);
}

ArkNodeHandle GameplayContext::track_layer_handle() const {
    if (!cocos_) return kInvalidNodeHandle;
    void* scene = active_scene();
    if (!scene) return kInvalidNodeHandle;
    void* track_layer = bindings::GameSceneView(scene, bindings_.get()).track_layer().raw();
    return cocos_->wrap_borrowed_node(track_layer, scene);
}

bool GameplayContext::set_hp(float new_hp) {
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

    const float clamped = std::clamp(new_hp, 0.0f, 100.0f);
    gs.set_hp(clamped);
    if (isolator_) {
        isolator_->mark_session_modified("custom_hp");
    }
    return true;
}

bool GameplayContext::add_hp(float delta_hp) {
    if (!is_active()) return false;
    return set_hp(current_hp() + delta_hp);
}

bool GameplayContext::end_game(bool track_lost) {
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

    if (isolator_) {
        isolator_->mark_session_modified(track_lost ? "custom_end_game_lost" : "custom_end_game_clear");
    }

    sv.finish_vcall(track_lost);
    return true;
}

bool GameplayContext::set_no_fail(bool enabled) {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread() || !isolator_) return false;
    const bindings::GameSceneView scene(active_scene(), bindings_.get());
    const auto native_flag = scene.no_fail();
    if (!native_flag || scene.is_finished()) return false;
    if (enabled) {
        if (!original_no_fail_) original_no_fail_ = native_flag;
        isolator_->mark_session_modified("no_fail");
        scene.set_no_fail_flag(true);
    } else if (original_no_fail_) {
        scene.set_no_fail_flag(*original_no_fail_);
        original_no_fail_.reset();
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
    isolator_->mark_session_modified("quit_to_song_select");
    return scene.try_quit_requested_vcall(false);
}

bool GameplayContext::set_not_saved(bool force_not_saved) {
    if (!isolator_) return false;
    isolator_->set_force_not_saved(force_not_saved);
    return true;
}

bool GameplayContext::set_judgement_suppressed(bool judge, bool burst, bool hit_sfx) {
    if (sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread() || !isolator_) return false;
    const auto mask = static_cast<uint8_t>(
        (judge ? static_cast<uint8_t>(JudgementGate::Score) : 0) |
        (burst ? static_cast<uint8_t>(JudgementGate::Burst) : 0) |
        (hit_sfx ? static_cast<uint8_t>(JudgementGate::HitSfx) : 0));
    if ((mask & supported_judgement_gates_) != mask) return false;
    if (mask) isolator_->mark_session_modified("judgement_suppression");
    judgement_gates_.store(mask, std::memory_order_release);
    return true;
}

bool GameplayContext::suppresses_judgement(JudgementGate gate, const void* score) const {
    if (!(judgement_gates_.load(std::memory_order_acquire) & static_cast<uint8_t>(gate)) ||
        sandbox_mode() != ARK_SANDBOX_OFFLINE || !is_gameplay_thread()) return false;
    if (!score) return true;
    const auto scene = bindings::GameSceneView(active_scene(), bindings_.get());
    return scene.game_model().score_state().raw() == score;
}

} // namespace ark::runtime
