#include "song_select_service/detail/song_select_state.hpp"

#include <algorithm>
#include <utility>

#include "chart_service/live_catalog_port.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "song_select_service/run_snapshot.hpp"
#include "hook_service/hook_arbitration_port.hpp"

namespace ark::runtime {

// Exists only on the main-thread call stack. Native scene/song pointers never
// escape to the accepted, pending or confirmed records.
struct SongLaunchCandidate {
    LaunchRecord record;
    PlayLaunchOptions effective;
    PartnerSelection partner;
    uint64_t scene_seq = 0;
    uint64_t selection_seq = 0;
    uint64_t cache_seq = 0;
    void* scene = nullptr;
    void* game_scene = nullptr;
    SongSelectService::RetryLauncherFn fallback;
    core::OwnerToken owner;
    bool preview = false;
    const char* step = "validate";
};

namespace {

void remember_unconfirmed(SongSelectRuntimeState& state, const LaunchRecord& record) {
    auto& old = state.launch.uncertain;
    if (!old || old->scene_generation != record.target_generation) {
        old = target_of(record);
    } else if (old->song_id != record.request.song_id || old->difficulty != record.request.difficulty) {
        old->song_id.clear();
    }
}

// Keep diagnostics bounded. Extension messages, paths and AFF text never reach the log.
void trace_launch(core::ILogger* logger, const LaunchRecord& record, const char* phase, const char* reason) {
    if (!logger) return;
    logger->log(ARK_LOG_DEBUG, "SongSelect", "launch request=" + std::to_string(record.ticket.id()) +
        " generation=" + std::to_string(record.target_generation) +
        " revision=" + std::to_string(record.catalog_revision) +
        " phase=" + phase + " reason=" + reason);
}

bool fail(std::string& error, std::string message) {
    error = std::move(message);
    return false;
}

bool unlocked(ICatalogPort* catalog, const PlayLaunchRequest& request, std::string& error) {
    if (!catalog || request.song_id.empty()) return true;
    std::string hint;
    if (catalog->evaluate_chart_unlocked(request.song_id, request.difficulty, &hint)) return true;
    return fail(error, hint.empty() ? "Locked by custom unlock rule" : std::move(hint));
}

SandboxLaunchOptions take_overrides(const PlayLaunchRequest& request, PlayLaunchOptions options) {
    SandboxLaunchOptions out;
    out.song_id = request.song_id;
    out.difficulty = request.difficulty;
    out.side = options.side;
    out.track_texture = std::move(options.track_texture);
    out.background_texture = std::move(options.background_texture);
    out.title = std::move(options.title);
    out.artist = std::move(options.artist);
    out.difficulty_text = std::move(options.difficulty_text);
    out.jacket_path = std::move(options.jacket_path);
    out.aff_override = std::move(options.aff_override);
    out.scroll_speed = options.scroll_speed;
    out.blank = false;
    out.suppress_finish = options.suppress_finish.value_or(false);
    out.frozen_ms = options.frozen_ms;
    return out;
}

// Until handoff to pending, the synchronous attempt owns the reservation.
// Rejecting a newer request must leave the previous pending request intact.
struct LaunchGuard {
    SongSelectRuntimeState& state;
    IGameplayPort* gameplay;
    LaunchRecord& record;

    ~LaunchGuard() {
        if (record.options_token) gameplay->cancel_launch_options(record.options_token);
        if (record.ticket && !record.ticket.terminal()) {
            // A throw across the native submission boundary cannot prove refusal.
            record.ticket.finish(record.ticket.phase() == RequestPhase::Preparing
                                     ? RequestPhase::Failed : RequestPhase::Unconfirmed,
                                 "interrupted", target_of(record));
        }
        std::lock_guard lock(state.mutex);
        if (state.launch.attempt && state.launch.attempt->ticket.id() == record.ticket.id()) state.launch.attempt.reset();
    }
};

} // namespace

LaunchPin::~LaunchPin() {
    if (handle) catalog->release_song_snapshot(handle);
}

bool SongSelectService::pin_target(LaunchRecord& record, const LaunchSpec* spec, std::string& error) {
    const auto& req = record.request;
    if (catalog_ && !catalog_->is_loaded()) (void)catalog_->get_song(req.song_id);
    record.catalog_revision = catalog_ ? catalog_->catalog_revision() : 0;
    if (!live_catalog_) return !spec || fail(error, "catalog_unavailable");
    SongSnapshotPinRequest input;
    input.owner_mod_id = "ark:launch";
    input.song_id = req.song_id;
    input.difficulty = req.difficulty;
    ResolvedSongSnapshot snapshot;
    auto pin = std::make_shared<LaunchPin>();
    pin->catalog = live_catalog_;
    {
        core::OwnerScope host({});
        pin->handle = live_catalog_->pin_song_snapshot(input, &snapshot);
    }
    // Legacy native charts outside the managed catalog retain their old route.
    if (!pin->handle) {
        const bool managed = catalog_ && catalog_->get_song(req.song_id).has_value();
        return (!managed && !spec) || fail(error, "unresolved_song");
    }
    if (!snapshot.found || snapshot.deactivated || snapshot.song_id != req.song_id ||
        snapshot.difficulty != req.difficulty) return fail(error, "unresolved_song");
    record.pin = std::move(pin);
    record.pinned_revision = snapshot.catalog_revision;
    record.asset_version = snapshot.asset_revision;
    record.asset_revision = snapshot.asset_epoch;
    record.provider = snapshot.provider_mod_id;
    record.custom = snapshot.origin == CatalogSongOrigin::Custom;
    if (spec && ((spec->expected_catalog_revision && spec->expected_catalog_revision != record.pinned_revision) ||
                 (!spec->provider.empty() && spec->provider != record.provider) ||
                 (!spec->asset_version.empty() && spec->asset_version != record.asset_version)))
        return fail(error, "stale_revision");
    if (!snapshot.playable || req.difficulty < 0 || req.difficulty > 4 ||
        !(snapshot.declared_class_mask & (1u << req.difficulty)))
        return fail(error, "chart_unavailable");
    return true;
}

bool SongSelectService::launch_still_current(const SongLaunchCandidate& c, std::string& error) const {
    if (c.owner && (c.owner != core::current_owner() || !c.owner->permits(ARK_CAP_SONG_SELECT)))
        return fail(error, "Launch permission revoked");
    if (!c.preview && !c.record.ticket.live()) return fail(error, "Launch no longer active");
    if (catalog_ && catalog_->catalog_revision() != c.record.catalog_revision) {
        return fail(error, "Catalog changed during launch");
    }
    if (c.record.source_generation && scenes_) {
        const auto view = scenes_->scene_snapshot();
        const auto owner_id = c.owner ? std::string_view(c.owner->mod_id) : std::string_view{};
        const bool launch_interactive = scenes_->is_launch_interactive_for(owner_id);
        if (view.scene_generation != c.record.source_generation || !launch_interactive || !view.ready() ||
            view.transition.state != TransitionState::Completed)
            return fail(error, "scene_not_interactive");
    }
    if (partner_selection().version != c.partner.version) return fail(error, "Partner changed during launch");
    if (gameplay_ && (gameplay_->scene_generation() + 1 != c.record.target_generation ||
                      gameplay_->active_scene() != c.game_scene)) {
        return fail(error, "GameScene changed during launch");
    }
    std::lock_guard lock(state_->mutex);
    if (!state_->launch.attempt || state_->launch.attempt->ticket.id() != c.record.ticket.id() ||
        state_->launch.attempt->interrupted || state_->native.scene_seq != c.scene_seq) {
        return fail(error, "Scene changed during launch");
    }
    if (state_->model.selection_seq != c.selection_seq) return fail(error, "Selection changed during launch");
    if (state_->native.cache_seq != c.cache_seq) return fail(error, "Song cache changed during launch");
    return true;
}

bool SongSelectService::prepare_launch(SongLaunchCandidate& c, std::string& error) {
    auto& req = c.record.request;
    auto& opts = c.effective;
    if (opts.partner_id && *opts.partner_id < 0) return fail(error, "Invalid partner id");
    if (!c.preview && parser_ext_ && parser_ext_->has_field_appliers("song", "before_launch")) {
        c.step = "fields";
        const auto json = catalog_ ? catalog_->read_record_json(CatalogRecordKind::Song, req.song_id) : std::nullopt;
        FieldApplyLaunchState fields;
        fields.scroll_speed = opts.scroll_speed;
        parser_ext_->apply_before_launch(req.song_id, req.difficulty, req.game_mode,
                                         json ? std::string_view(*json) : std::string_view{}, fields);
        if (!fields.allow) {
            return fail(error, fields.deny_reason.empty() ? "Launch blocked by extension field consumer"
                                                          : std::move(fields.deny_reason));
        }
        if (!launch_still_current(c, error)) return false;
        if (fields.scroll_speed) opts.scroll_speed = fields.scroll_speed;
        if (fields.title) opts.title = std::move(*fields.title);
        if (fields.artist) opts.artist = std::move(*fields.artist);
        if (fields.jacket_path) opts.jacket_path = std::move(*fields.jacket_path);
        if (fields.aff_override) opts.aff_override = std::move(*fields.aff_override);
    }
    req.has_aff_override = !opts.aff_override.empty();
    req.scroll_speed = opts.scroll_speed.value_or(0.0f);
    c.step = "unlock";
    if (!unlocked(catalog_, req, error) || !launch_still_current(c, error)) return false;

    c.step = "listener";
    std::vector<BeforeLaunchListener> listeners;
    {
        std::lock_guard lock(state_->mutex);
        for (const auto& sub : state_->launch_subs) {
            if (sub.cb) listeners.push_back(sub.cb);
        }
    }
    for (const auto& cb : listeners) {
        if (!cb(req)) return fail(error, "Launch cancelled by mod on_before_launch listener");
        if (!launch_still_current(c, error)) return false;
    }
    if (hook_arb_) {
        c.step = "hook";
        PlayLaunchHookPayload ctx{&req, true, {}};
        HookPayload payload{"play_launch", &ctx};
        hook_arb_->dispatch_observers("ark:play.before_launch", payload);
        if (!launch_still_current(c, error)) return false;
        hook_arb_->run_modifiers("ark:play.before_launch", payload);
        if (!ctx.allow) {
            return fail(error, ctx.deny_reason.empty() ? "Launch blocked by ark:play.before_launch modifier"
                                                      : std::move(ctx.deny_reason));
        }
    }
    return launch_still_current(c, error);
}

bool SongSelectService::launch_sandbox(const SandboxLaunchOptions& sandbox, std::string* out_error) {
    if (!dispatcher_->is_main_thread()) return false;
    if (sandbox.blank) {
        // A blank carrier may use the same chart as an ordinary launch. Do not
        // allow two sources to claim the same next GameScene.
        {
            std::lock_guard lock(state_->mutex);
            if (state_->launch.queued || state_->launch.pending || state_->launch.attempt) {
                if (out_error) *out_error = "A song launch is already in progress";
                return false;
            }
        }
        void* song = resolve_native_song(sandbox.song_id);
        if (const auto& owner = core::current_owner(); owner && !owner->active()) return false;
        return gameplay_ && gameplay_->launch_native_game_scene(song, sandbox.difficulty, out_error, true);
    }
    PlayLaunchOptions opts;
    opts.side = sandbox.side;
    opts.track_texture = sandbox.track_texture;
    opts.background_texture = sandbox.background_texture;
    opts.title = sandbox.title;
    opts.artist = sandbox.artist;
    opts.difficulty_text = sandbox.difficulty_text;
    opts.jacket_path = sandbox.jacket_path;
    opts.aff_override = sandbox.aff_override;
    opts.scroll_speed = sandbox.scroll_speed;
    opts.suppress_finish = sandbox.suppress_finish;
    opts.frozen_ms = sandbox.frozen_ms;
    return execute_launch(sandbox.song_id, sandbox.difficulty, std::move(opts), nullptr, out_error);
}

bool SongSelectService::launch_song(std::string_view song_id, int32_t difficulty,
                                    int32_t game_mode, std::string* out_error) {
    PlayLaunchOptions opts;
    opts.game_mode = game_mode;
    return launch_song_with_options(song_id, difficulty, opts, out_error);
}

bool SongSelectService::launch_song_with_options(std::string_view song_id, int32_t difficulty,
                                                 const PlayLaunchOptions& options, std::string* out_error) {
    return execute_launch(song_id, std::clamp(difficulty, 0, 4), options, nullptr, out_error);
}

bool SongSelectService::execute_launch(std::string_view song_id, int32_t difficulty, PlayLaunchOptions options,
                                       const NativeLaunch* native, std::string* out_error, LaunchRecord* queued) {
    std::string local_error;
    auto& error = out_error ? *out_error : local_error;
    if (!dispatcher_->is_main_thread()) return fail(error, "Launch requires Main/GL thread");
    auto& st = *state_;
    SongLaunchCandidate c;
    auto& record = c.record;
    auto& req = record.request;
    if (!native) {
        c.owner = core::current_owner();
        if (c.owner && !c.owner->permits(ARK_CAP_SONG_SELECT)) return fail(error, "Launch permission denied");
    }
    c.preview = native && !native->confirm_play;
    cancel_pending_launch(LaunchInterruption::Expired);
    {
        std::lock_guard lock(st.mutex);
        if (st.launch.attempt) return fail(error, "Another launch is in progress");
    }
    if (queued) record = std::move(*queued);
    else if (!c.preview) {
        discard_queued("superseded");
        record.ticket = dispatcher_->accept_request({}, "song_launch");
        if (!record.ticket) return fail(error, "Launch request unavailable");
    }
    LaunchGuard guard{st, gameplay_, record};
    c.partner = partner_selection();
    req.song_id = std::string(song_id);
    req.difficulty = difficulty;
    req.game_mode = options.game_mode;
    req.programmatic = !native;
    req.partner_id = options.partner_id.value_or(c.partner.id);
    record.input = options;
    if (native) record.input.partner_id = req.partner_id;
    c.effective = std::move(options);
    {
        std::lock_guard lock(st.mutex);
        st.launch.attempt.emplace(LaunchAttempt{record.ticket, req});
        if (!c.preview) st.launch.last_request_id = record.ticket.id();
        c.scene = st.native.active_scene;
        c.scene_seq = st.native.scene_seq;
        c.selection_seq = st.model.selection_seq;
        c.cache_seq = st.native.cache_seq;
        c.fallback = st.launch.retry_launcher;
    }
    record.request_id = record.ticket.id();
    if (!queued && !c.preview && !pin_target(record, nullptr, error)) {
        record.ticket.finish(RequestPhase::Failed, error, target_of(record));
        return false;
    }
    if (!queued && scenes_) {
        const auto view = scenes_->scene_snapshot();
        // Legacy in-game chaining can start while the outgoing GameScene is
        // leaving (before a Director presentation). Queued launches always wait.
        if (view.main && (native || view.name != "GameScene")) record.source_generation = view.scene_generation;
    }
    if (!submit_launch(c, native, error)) {
        if (record.ticket) record.ticket.finish(RequestPhase::Failed, c.step, target_of(record));
        trace_launch(logger_, record, "rejected", c.step);
        return false;
    }
    if (!c.preview) {
        trace_launch(logger_, record, "accepted", native ? "native" : "programmatic");
        publish_accepted_launch(c);
    }
    return true;
}

bool SongSelectService::submit_launch(SongLaunchCandidate& c, const NativeLaunch* native, std::string& error) {
    auto& st = *state_;
    auto& record = c.record;
    auto& req = record.request;
    const auto difficulty = req.difficulty;
    const auto& fallback = c.fallback;
    if (!native && req.song_id.empty()) return fail(error, "Missing song id");
    if (native && native->scene != c.scene) return fail(error, "Stale SongSelectScene");
    if (gameplay_) {
        record.target_generation = gameplay_->scene_generation() + 1;
        c.game_scene = gameplay_->active_scene();
    }
    if (catalog_ && !record.pin) {
        // Lazy indexing advances the revision on the first read.
        if (!catalog_->is_loaded()) (void)catalog_->get_song(req.song_id);
        record.catalog_revision = catalog_->catalog_revision();
    }
    if (!launch_still_current(c, error)) return false;
    const bool use_scene = native || (c.scene && core::load_chained_next<SongSelectedFn>(st.next_song_selected));
    if (!use_scene && !fallback && !gameplay_) return fail(error, "SongSelectScene is not currently active");
    bool obsolete = false;
    {
        std::lock_guard lock(st.mutex);
        obsolete = st.launch.pending && st.launch.pending->catalog_revision != record.catalog_revision;
        if (!c.preview && st.launch.pending && !obsolete && st.launch.pending->target_generation == record.target_generation &&
            st.launch.pending->request.song_id == req.song_id && st.launch.pending->request.difficulty == difficulty) {
            c.step = "duplicate";
            return fail(error, "Another launch of this chart is awaiting entry");
        }
    }
    // Embedding hosts can update the catalog without forwarding CatalogChangedEvent.
    if (obsolete) cancel_pending_launch(LaunchInterruption::Catalog);
    if (!prepare_launch(c, error)) return false;
    c.step = "eligibility";
    if (!native && record.source_generation && req.game_mode != 0 && !use_scene)
        return fail(error, "unsupported_mode");
    if (record.custom && (!isolation_ || !isolation_->result_isolation_ready(isolation_->runtime_status())))
        return fail(error, "isolation_unavailable");

    // The injected ID-based launcher owns its own resolution. Both production
    // routes require the native resource before any override can be staged.
    c.step = "lookup";
    void* song = native ? native->song : nullptr;
    if (!native && (use_scene || !fallback)) song = resolve_native_song(req.song_id);
    if (!song && (use_scene || !fallback)) {
        return fail(error, "Failed to resolve native Song* for id '" + req.song_id + "'");
    }
    c.step = "revalidate";
    if (!launch_still_current(c, error) || !unlocked(catalog_, req, error) || !launch_still_current(c, error)) return false;
    const auto orig = use_scene ? core::load_chained_next<SongSelectedFn>(st.next_song_selected) : nullptr;
    if (use_scene && !orig) return fail(error, "SongSelectScene launcher unavailable");
    if (c.preview) {
        orig(native->scene, song, difficulty, req.game_mode, native->map_step, false, native->arg6);
        return true;
    }
    if (c.effective.has_offline_gameplay_overrides()) {
        c.step = "reserve";
        if (!gameplay_) return fail(error, "GameplayContext unavailable for offline launch overrides");
        record.options_token = gameplay_->stage_launch_options(take_overrides(req, std::move(c.effective)), &error);
        if (!record.options_token) return false;
    } else if (gameplay_ && !gameplay_->matches_launch_reservation(0, record.target_generation)) {
        c.step = "reserve";
        return fail(error, "Another launch has reserved the next GameScene");
    }
    c.step = "launcher";
    if (!launch_still_current(c, error)) return false;
    {
        std::lock_guard lock(st.mutex);
        if (native && !req.song_id.empty()) st.native.song_ptr_cache[req.song_id] = song;
        st.launch.attempt->request = req;
    }
    if (record.custom && (!isolation_ || !isolation_->result_isolation_ready(isolation_->runtime_status())))
        return fail(error, "isolation_revoked");
    if (!launch_still_current(c, error)) return false;
    if (!record.ticket.commit()) return fail(error, "Launch cancelled before submission");
    if (orig) {
        orig(native ? native->scene : c.scene, song, difficulty, req.game_mode,
             native ? native->map_step : nullptr, true, native && native->arg6);
    } else {
        IGameplayPort::NativeGameLaunchTransition tr{};
        tr.use_shutter = c.effective.use_shutter;
        tr.show_song_banner = c.effective.song_banner;
        tr.shutter_style = c.effective.shutter_style;
        const bool accepted = fallback ? fallback(req.song_id, difficulty, req.game_mode, &error)
                                       : gameplay_->launch_native_game_scene_ex(song, difficulty, tr, &error, false);
        if (!accepted) return false;
    }

    return true;
}

void SongSelectService::publish_accepted_launch(SongLaunchCandidate& c) {
    auto& st = *state_;
    auto& record = c.record;
    const auto& req = record.request;
    record.request_id = record.ticket.id();
    record.partner_version = c.partner.version;
    record.selection_seq = c.selection_seq;
    record.cache_seq = c.cache_seq;
    if (!record.pin) record.asset_revision = c.cache_seq;
    // The launcher may have synchronously changed selection, entered a scene
    // or torn down the service. Only publish fields still owned by this call.
    const bool revision_current = !catalog_ || record.catalog_revision == catalog_->catalog_revision();
    const bool owns_options = !gameplay_ ||
        gameplay_->matches_launch_reservation(record.options_token, record.target_generation);
    std::optional<LaunchRecord> superseded;
    bool pending = false;
    const bool waiting = record.ticket.await_confirmation();
    {
        std::lock_guard lock(st.mutex);
        if (!st.launch.attempt || st.launch.attempt->ticket.id() != record.ticket.id()) return;
        st.launch.last_accepted = req;
        superseded = std::exchange(st.launch.pending, std::nullopt);
        if (superseded) remember_unconfirmed(st, *superseded);
        pending = waiting && record.ticket.live() && !st.launch.attempt->interrupted && revision_current && owns_options &&
                  st.native.cache_seq == c.cache_seq && !req.song_id.empty();
        st.launch.attempt.reset();
        if (pending) {
            st.launch.pending = std::move(record);
            st.has_pending_launch.store(true, std::memory_order_release);
            record.options_token = 0; // The guard no longer owns the reservation.
        } else {
            st.has_pending_launch.store(false, std::memory_order_release);
            remember_unconfirmed(st, record);
        }
    }
    if (superseded) {
        if (superseded->options_token) gameplay_->cancel_launch_options(superseded->options_token);
        superseded->ticket.finish(RequestPhase::Unconfirmed, "superseded", target_of(*superseded));
        trace_launch(logger_, *superseded, "unconfirmed", "superseded");
    }
    if (!pending) {
        record.ticket.finish(RequestPhase::Unconfirmed, "interrupted", target_of(record));
        trace_launch(logger_, record, "unconfirmed", "interrupted");
    }
    if (gameplay_) observe_gameplay_entry(gameplay_->active_scene());
}

uint64_t SongSelectService::last_launch_request_id() const {
    std::lock_guard lock(state_->mutex);
    return dispatcher_->find_request(state_->launch.last_request_id).id();
}

bool SongSelectService::launch_in_progress() const {
    std::lock_guard lock(state_->mutex);
    return state_->launch.queued || state_->launch.attempt || (state_->launch.pending && !state_->launch.pending->ticket.terminal());
}

PlayLaunchRequest SongSelectService::last_launched_session() const {
    std::lock_guard lock(state_->mutex);
    return state_->launch.last_accepted;
}

void SongSelectService::cancel_pending_launch(LaunchInterruption reason) {
    if (reason == LaunchInterruption::Selection || reason == LaunchInterruption::Navigation ||
        reason == LaunchInterruption::Catalog || reason == LaunchInterruption::Restart ||
        reason == LaunchInterruption::Shutdown) discard_queued("superseded");
    const auto generation = gameplay_ && (reason == LaunchInterruption::GameExit ||
                                         reason == LaunchInterruption::Selection)
                                ? gameplay_->scene_generation() : 0;
    std::optional<LaunchRecord> cancelled;
    const char* cause = "shutdown";
    {
        std::lock_guard lock(state_->mutex);
        auto& attempt = state_->launch.attempt;
        if (reason == LaunchInterruption::Navigation) ++state_->native.scene_seq;
        if (attempt && (reason == LaunchInterruption::Restart ||
            (attempt->submitting() && (reason == LaunchInterruption::Navigation ||
                                       reason == LaunchInterruption::Selection ||
                                       reason == LaunchInterruption::Catalog)))) {
            attempt->interrupted = true;
        }
        const auto& pending = state_->launch.pending;
        if (!pending) return;
        switch (reason) {
        case LaunchInterruption::GameExit:
            // The outgoing scene may already have requested its successor.
            if (pending->target_generation > generation) return;
            cause = "exit";
            break;
        case LaunchInterruption::Selection:
            // A selection cannot undo an entry whose chart is still loading.
            if (gameplay_ && pending->target_generation <= generation) return;
            cause = "selection";
            break;
        case LaunchInterruption::OfflineRevoked:
            if (!pending->options_token) return;
            cause = "offline_revoked";
            break;
        case LaunchInterruption::Navigation: cause = "navigation"; break;
        case LaunchInterruption::Catalog: cause = "catalog"; break;
        case LaunchInterruption::Restart: cause = "restart"; break;
        case LaunchInterruption::Expired:
            if (!pending->ticket.terminal()) return;
            cause = "expired";
            break;
        case LaunchInterruption::Retired:
            if (!pending->queued_request || pending->ticket.owner() != core::current_owner()) return;
            cause = "retired";
            break;
        case LaunchInterruption::Shutdown: break;
        }
        remember_unconfirmed(*state_, *pending);
        cancelled = std::exchange(state_->launch.pending, std::nullopt);
        state_->has_pending_launch.store(false, std::memory_order_release);
    }
    if (cancelled->options_token) gameplay_->cancel_launch_options(cancelled->options_token);
    cancelled->ticket.finish(RequestPhase::Unconfirmed, cause, target_of(*cancelled));
    trace_launch(logger_, *cancelled, "unconfirmed", cause);
}

void SongSelectService::observe_gameplay_entry(void* scene) {
    if (!state_->has_pending_launch.load(std::memory_order_acquire)) return;
    if (!dispatcher_->is_main_thread()) return;
    cancel_pending_launch(LaunchInterruption::Expired);
    if (!gameplay_ || !scene) return;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->launch.pending || (state_->launch.attempt && state_->launch.attempt->submitting())) return;
    }
    if (scene != gameplay_->active_scene() || !gameplay_->is_gameplay_thread()) return;
    const auto run = gameplay_->run_snapshot();
    const auto& song_id = run.chart.song_id;
    const auto difficulty = run.chart.difficulty;
    if (!run.entered() || song_id.empty() || difficulty < 0 || difficulty > 4) return;
    const auto generation = run.game_generation;
    const auto revision = catalog_ ? catalog_->catalog_revision() : 0;
    const auto scene_view = scenes_ ? scenes_->scene_snapshot() : SceneSnapshot{};
    std::optional<LaunchRecord> pending;
    bool ambiguous = false;
    bool asset_changed = false;
    bool wrong_root = false;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->launch.pending || generation < state_->launch.pending->target_generation ||
            (state_->launch.attempt && state_->launch.attempt->submitting())) return;
        const auto& target = *state_->launch.pending;
        if (target.queued_request && generation == target.target_generation && !run.scene_generation) return;
        wrong_root = target.queued_request && (!run.root || run.root != scene_view.main ||
                     run.scene_generation != scene_view.scene_generation || scene_view.name != "GameScene");
        asset_changed = target.cache_seq != state_->native.cache_seq ||
            (target.pin && (!run.snapshot_pin_handle || run.catalog_revision != target.pinned_revision ||
             run.asset_revision != target.asset_version || run.asset_epoch != target.asset_revision ||
             run.provider_mod_id != target.provider));
        const auto& old = state_->launch.uncertain;
        ambiguous = old && generation == old->scene_generation &&
                    (old->song_id.empty() || (song_id == old->song_id && difficulty == old->difficulty));
        pending = std::exchange(state_->launch.pending, std::nullopt);
        state_->has_pending_launch.store(false, std::memory_order_release);
    }

    const auto token = std::exchange(pending->options_token, 0);
    const bool matches = !ambiguous && !wrong_root && !asset_changed && pending->ticket.live() &&
                         generation == pending->target_generation && revision == pending->catalog_revision &&
                         song_id == pending->request.song_id && difficulty == pending->request.difficulty &&
                         (!gameplay_ || gameplay_->matches_launch_reservation(token, generation));
    if (token && (!matches || !gameplay_->confirm_launch_options(token, generation))) {
        gameplay_->cancel_launch_options(token);
        if (matches) {
            pending->ticket.finish(RequestPhase::Unconfirmed, "reservation_lost", target_of(*pending));
            trace_launch(logger_, *pending, "unconfirmed", "reservation_lost");
            return;
        }
    }
    if (!matches) {
        const char* cause = ambiguous ? "ambiguous_source" : wrong_root ? "scene_mismatch" :
                            asset_changed ? "asset_changed" : "entry_mismatch";
        pending->ticket.finish(RequestPhase::Unconfirmed, cause, target_of(*pending));
        trace_launch(logger_, *pending, "unconfirmed", cause);
        return;
    }
    pending->run_id = run.run_id;
    pending->root_generation = run.scene_generation;
    if (!pending->ticket.finish(RequestPhase::Succeeded, {}, target_of(*pending)) ||
        pending->ticket.phase() != RequestPhase::Succeeded) {
        if (token) gameplay_->cancel_launch_options(token);
        return;
    }
    trace_launch(logger_, *pending, "confirmed", "entry");
    const auto version = pending->partner_version;
    const auto partner = pending->request.partner_id;
    bool publish_partner = pending->request.programmatic && pending->input.partner_id.has_value();
    pending->ticket = {};
    pending->pin.reset();
    {
        std::lock_guard lock(state_->mutex);
        state_->results.confirmed = std::move(pending);
        if (publish_partner && !history_) {
            publish_partner = state_->model.fallback_partner.version == version;
            if (publish_partner) state_->model.fallback_partner = {partner, version + 1};
        }
    }
    if (publish_partner && (!history_ || history_->try_set_selected_partner(partner, version))) {
        {
            std::lock_guard lock(state_->mutex);
            ++state_->model.selection_seq;
        }
        fire_selection_listeners();
    }
}

RunSnapshot SongSelectService::session_snapshot() const {
    RunSnapshot out;
    if (gameplay_) out.game = gameplay_->run_snapshot();
    std::lock_guard lock(state_->mutex);
    if (state_->launch.pending && !state_->launch.pending->ticket.terminal()) out.pending = target_of(*state_->launch.pending);
    if (state_->results.confirmed) out.confirmed = target_of(*state_->results.confirmed);
    return out;
}

std::pair<std::string, int32_t> SongSelectService::confirmed_song_for_current_scene() const {
    const auto snapshot = session_snapshot();
    if (!snapshot.attributed()) return {{}, -1};
    return {snapshot.confirmed->song_id, snapshot.confirmed->difficulty};
}

} // namespace ark::runtime
