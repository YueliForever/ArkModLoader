#include "song_select_service/detail/song_select_state.hpp"

#include <algorithm>
#include <utility>

#include "chart_service/live_catalog_port.hpp"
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

LaunchEntry target_of(const LaunchRecord& record) {
    return {record.target_generation, record.catalog_revision, record.request.song_id, record.request.difficulty,
            record.run_id, record.request_id, record.selection_seq, record.asset_revision};
}

void remember_unconfirmed(SongSelectRuntimeState& state, const LaunchRecord& record) {
    auto& old = state.uncertain;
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
                                     ? RequestPhase::Failed : RequestPhase::Unconfirmed, "interrupted");
        }
        std::lock_guard lock(state.mutex);
        if (state.attempt && state.attempt->ticket.id() == record.ticket.id()) state.attempt.reset();
    }
};

} // namespace

bool SongSelectService::launch_still_current(const SongLaunchCandidate& c, std::string& error) const {
    if (c.owner && (c.owner != core::current_owner() || !c.owner->permits(ARK_CAP_SONG_SELECT)))
        return fail(error, "Launch permission revoked");
    if (!c.preview && !c.record.ticket.live()) return fail(error, "Launch no longer active");
    if (catalog_ && catalog_->catalog_revision() != c.record.catalog_revision) {
        return fail(error, "Catalog changed during launch");
    }
    if (partner_selection().version != c.partner.version) return fail(error, "Partner changed during launch");
    if (gameplay_ && (gameplay_->scene_generation() + 1 != c.record.target_generation ||
                      gameplay_->active_scene() != c.game_scene)) {
        return fail(error, "GameScene changed during launch");
    }
    std::lock_guard lock(state_->mutex);
    if (!state_->attempt || state_->attempt->ticket.id() != c.record.ticket.id() ||
        state_->attempt->interrupted || state_->scene_seq != c.scene_seq) {
        return fail(error, "Scene changed during launch");
    }
    if (state_->selection_seq != c.selection_seq) return fail(error, "Selection changed during launch");
    if (state_->cache_seq != c.cache_seq) return fail(error, "Song cache changed during launch");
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
    if (!unlocked(catalog_, req, error)) return false;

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
            if (state_->pending || state_->attempt) {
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
                                       const NativeLaunch* native, std::string* out_error) {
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
        if (st.attempt) return fail(error, "Another launch is in progress");
    }
    if (!c.preview) {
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
        st.attempt.emplace(LaunchAttempt{record.ticket, req});
        if (!c.preview) st.last_request_id = record.ticket.id();
        c.scene = st.active_scene;
        c.scene_seq = st.scene_seq;
        c.selection_seq = st.selection_seq;
        c.cache_seq = st.cache_seq;
        c.fallback = st.retry_launcher;
    }
    if (!submit_launch(c, native, error)) {
        if (record.ticket) record.ticket.finish(RequestPhase::Failed, c.step);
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
    if (native && c.scene && native->scene != c.scene) return fail(error, "Stale SongSelectScene");
    if (gameplay_) {
        record.target_generation = gameplay_->scene_generation() + 1;
        c.game_scene = gameplay_->active_scene();
    }
    if (catalog_) {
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
        obsolete = st.pending && st.pending->catalog_revision != record.catalog_revision;
        if (!c.preview && st.pending && !obsolete && st.pending->target_generation == record.target_generation &&
            st.pending->request.song_id == req.song_id && st.pending->request.difficulty == difficulty) {
            c.step = "duplicate";
            return fail(error, "Another launch of this chart is awaiting entry");
        }
    }
    // Embedding hosts can update the catalog without forwarding CatalogChangedEvent.
    if (obsolete) cancel_pending_launch(LaunchInterruption::Catalog);
    if (!prepare_launch(c, error)) return false;

    // The injected ID-based launcher owns its own resolution. Both production
    // routes require the native resource before any override can be staged.
    c.step = "lookup";
    void* song = native ? native->song : nullptr;
    if (!native && (use_scene || !fallback)) song = resolve_native_song(req.song_id);
    if (!song && (use_scene || !fallback)) {
        return fail(error, "Failed to resolve native Song* for id '" + req.song_id + "'");
    }
    c.step = "revalidate";
    if (!launch_still_current(c, error) || !unlocked(catalog_, req, error)) return false;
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
        if (native && !req.song_id.empty()) st.song_ptr_cache[req.song_id] = song;
        st.attempt->request = req;
    }
    if (!record.ticket.commit()) return fail(error, "Launch cancelled before submission");
    if (orig) {
        orig(native ? native->scene : c.scene, song, difficulty, req.game_mode,
             native ? native->map_step : nullptr, true, native && native->arg6);
    } else {
        const bool accepted = fallback ? fallback(req.song_id, difficulty, req.game_mode, &error)
                                       : gameplay_->launch_native_game_scene(song, difficulty, &error);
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
    record.asset_revision = c.cache_seq;
    if (live_catalog_ && !req.song_id.empty()) {
        LogicalSongRef lref;
        lref.song_id = req.song_id;
        lref.difficulty = req.difficulty;
        const auto snap = live_catalog_->resolve_song_ref(lref);
        if (snap.found) {
            if (snap.catalog_revision > record.catalog_revision) {
                record.catalog_revision = snap.catalog_revision;
            }
            if (snap.asset_epoch != 0) {
                record.asset_revision = snap.asset_epoch;
            }
        }
    }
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
        if (!st.attempt || st.attempt->ticket.id() != record.ticket.id()) return;
        st.last_accepted = req;
        superseded = std::exchange(st.pending, std::nullopt);
        if (superseded) remember_unconfirmed(st, *superseded);
        pending = waiting && !st.attempt->interrupted && revision_current && owns_options &&
                  st.cache_seq == c.cache_seq && !req.song_id.empty();
        st.attempt.reset();
        if (pending) {
            st.pending = std::move(record);
            record.options_token = 0; // The guard no longer owns the reservation.
        } else {
            remember_unconfirmed(st, record);
        }
    }
    if (superseded) {
        if (superseded->options_token) gameplay_->cancel_launch_options(superseded->options_token);
        superseded->ticket.finish(RequestPhase::Unconfirmed, "superseded");
        trace_launch(logger_, *superseded, "unconfirmed", "superseded");
    }
    if (!pending) {
        record.ticket.finish(RequestPhase::Unconfirmed, "interrupted");
        trace_launch(logger_, record, "unconfirmed", "interrupted");
    }
    if (gameplay_) observe_gameplay_entry(gameplay_->active_scene());
}

uint64_t SongSelectService::last_launch_request_id() const {
    std::lock_guard lock(state_->mutex);
    return dispatcher_->find_request(state_->last_request_id).id();
}

bool SongSelectService::launch_in_progress() const {
    std::lock_guard lock(state_->mutex);
    return state_->attempt || (state_->pending && !state_->pending->ticket.terminal());
}

PlayLaunchRequest SongSelectService::last_launched_session() const {
    std::lock_guard lock(state_->mutex);
    return state_->last_accepted;
}

bool SongSelectService::retry_last_song(std::string* out_error) {
    LaunchRecord last;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->confirmed) {
            if (out_error) *out_error = "No previous play session to retry";
            return false;
        }
        last = *state_->confirmed;
    }
    return launch_song_with_options(last.request.song_id, last.request.difficulty, last.input, out_error);
}

void SongSelectService::cancel_pending_launch(LaunchInterruption reason) {
    const auto generation = gameplay_ && (reason == LaunchInterruption::GameExit ||
                                         reason == LaunchInterruption::Selection)
                                ? gameplay_->scene_generation() : 0;
    std::optional<LaunchRecord> cancelled;
    const char* cause = "shutdown";
    {
        std::lock_guard lock(state_->mutex);
        auto& attempt = state_->attempt;
        if (reason == LaunchInterruption::Navigation) ++state_->scene_seq;
        if (attempt && (reason == LaunchInterruption::Restart ||
            (attempt->submitting() && (reason == LaunchInterruption::Navigation ||
                                       reason == LaunchInterruption::Selection ||
                                       reason == LaunchInterruption::Catalog)))) {
            attempt->interrupted = true;
        }
        const auto& pending = state_->pending;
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
        case LaunchInterruption::Shutdown: break;
        }
        remember_unconfirmed(*state_, *pending);
        cancelled = std::exchange(state_->pending, std::nullopt);
    }
    if (cancelled->options_token) gameplay_->cancel_launch_options(cancelled->options_token);
    cancelled->ticket.finish(RequestPhase::Unconfirmed, cause);
    trace_launch(logger_, *cancelled, "unconfirmed", cause);
}

void SongSelectService::observe_gameplay_entry(void* scene) {
    if (!dispatcher_->is_main_thread()) return;
    cancel_pending_launch(LaunchInterruption::Expired);
    if (!gameplay_ || !scene) return;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->pending || (state_->attempt && state_->attempt->submitting())) return;
    }
    if (scene != gameplay_->active_scene() || !gameplay_->is_gameplay_thread()) return;
    const auto run = gameplay_->run_snapshot();
    const auto& song_id = run.chart.song_id;
    const auto difficulty = run.chart.difficulty;
    if (!run.entered() || song_id.empty() || difficulty < 0 || difficulty > 4) return;
    const auto generation = run.game_generation;
    const auto revision = catalog_ ? catalog_->catalog_revision() : 0;
    std::optional<LaunchRecord> pending;
    bool ambiguous = false;
    bool asset_changed = false;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->pending || generation < state_->pending->target_generation ||
            (state_->attempt && state_->attempt->submitting())) return;
        asset_changed = state_->pending->asset_revision != state_->cache_seq;
        const auto& old = state_->uncertain;
        ambiguous = old && generation == old->scene_generation &&
                    (old->song_id.empty() || (song_id == old->song_id && difficulty == old->difficulty));
        pending = std::exchange(state_->pending, std::nullopt);
    }

    const auto token = std::exchange(pending->options_token, 0);
    const bool matches = !ambiguous && !asset_changed && pending->ticket.live() &&
                         generation == pending->target_generation && revision == pending->catalog_revision &&
                         song_id == pending->request.song_id && difficulty == pending->request.difficulty &&
                         (!gameplay_ || gameplay_->matches_launch_reservation(token, generation));
    if (token && (!matches || !gameplay_->confirm_launch_options(token, generation))) {
        gameplay_->cancel_launch_options(token);
        if (matches) {
            pending->ticket.finish(RequestPhase::Unconfirmed, "reservation_lost");
            trace_launch(logger_, *pending, "unconfirmed", "reservation_lost");
            return;
        }
    }
    if (!matches) {
        const char* cause = ambiguous ? "ambiguous_source" : asset_changed ? "asset_changed" : "entry_mismatch";
        pending->ticket.finish(RequestPhase::Unconfirmed, cause);
        trace_launch(logger_, *pending, "unconfirmed", cause);
        return;
    }
    pending->run_id = run.run_id;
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
    {
        std::lock_guard lock(state_->mutex);
        state_->confirmed = std::move(pending);
        if (publish_partner && !history_) {
            publish_partner = state_->fallback_partner.version == version;
            if (publish_partner) state_->fallback_partner = {partner, version + 1};
        }
    }
    if (publish_partner && (!history_ || history_->try_set_selected_partner(partner, version))) {
        {
            std::lock_guard lock(state_->mutex);
            ++state_->selection_seq;
        }
        fire_selection_listeners();
    }
}

RunSnapshot SongSelectService::session_snapshot() const {
    RunSnapshot out;
    std::lock_guard lock(state_->mutex);
    if (gameplay_) out.game = gameplay_->run_snapshot();
    if (state_->pending && !state_->pending->ticket.terminal()) out.pending = target_of(*state_->pending);
    if (state_->confirmed) out.confirmed = target_of(*state_->confirmed);
    return out;
}

std::pair<std::string, int32_t> SongSelectService::confirmed_song_for_current_scene() const {
    const auto snapshot = session_snapshot();
    if (!snapshot.attributed()) return {{}, -1};
    return {snapshot.confirmed->song_id, snapshot.confirmed->difficulty};
}

} // namespace ark::runtime
