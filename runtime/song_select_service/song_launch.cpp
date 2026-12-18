#include "song_select_service/detail/song_select_state.hpp"

#include <algorithm>
#include <utility>

#include "gameplay_service/gameplay_port.hpp"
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
    bool preview = false;
    const char* step = "validate";
};

namespace {

using Phase = LaunchAttempt::Phase;

// Keep diagnostics bounded. Extension messages, paths and AFF text never reach the log.
void trace_launch(core::ILogger* logger, const LaunchRecord& record, const char* phase, const char* reason) {
    if (!logger) return;
    logger->log(ARK_LOG_DEBUG, "SongSelect", "launch request=" + std::to_string(record.id) +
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
        std::lock_guard lock(state.mutex);
        auto& attempt = state.attempt;
        if (attempt.id == record.id && (attempt.phase == Phase::Preparing || attempt.phase == Phase::Submitting)) {
            attempt.phase = Phase::Rejected;
        }
    }
};

} // namespace

bool SongSelectService::launch_still_current(const SongLaunchCandidate& c, std::string& error) const {
    if (catalog_ && catalog_->catalog_revision() != c.record.catalog_revision) {
        return fail(error, "Catalog changed during launch");
    }
    if (partner_selection().version != c.partner.version) return fail(error, "Partner changed during launch");
    if (gameplay_ && (gameplay_->scene_generation() + 1 != c.record.target_generation ||
                      gameplay_->active_scene() != c.game_scene)) {
        return fail(error, "GameScene changed during launch");
    }
    std::lock_guard lock(state_->mutex);
    if (state_->attempt.id != c.record.id || state_->scene_seq != c.scene_seq) {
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
    if (sandbox.blank) {
        // A blank carrier may use the same chart as an ordinary launch. Do not
        // allow two sources to claim the same next GameScene.
        {
            std::lock_guard lock(state_->mutex);
            if (state_->pending || state_->attempt.phase == Phase::Preparing ||
                state_->attempt.phase == Phase::Submitting) {
                if (out_error) *out_error = "A song launch is already in progress";
                return false;
            }
        }
        void* song = resolve_native_song(sandbox.song_id);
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
    auto& st = *state_;
    SongLaunchCandidate c;
    auto& record = c.record;
    auto& req = record.request;
    c.preview = native && !native->confirm_play;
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
        if (st.attempt.phase == Phase::Preparing || st.attempt.phase == Phase::Submitting) {
            return fail(error, "Another launch is in progress");
        }
        record.id = st.attempt.id + 1;
        st.attempt = {record.id, req, Phase::Preparing};
        c.scene = st.active_scene;
        c.scene_seq = st.scene_seq;
        c.selection_seq = st.selection_seq;
        c.cache_seq = st.cache_seq;
        c.fallback = st.retry_launcher;
    }
    LaunchGuard guard{st, gameplay_, record};
    if (!submit_launch(c, native, error)) {
        trace_launch(logger_, record, "rejected", c.step);
        return false;
    }
    if (!c.preview) publish_accepted_launch(c);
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
        std::lock_guard lock(st.mutex);
        if (st.attempt.id == record.id) st.attempt.phase = Phase::Idle;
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
    {
        std::lock_guard lock(st.mutex);
        if (native && !req.song_id.empty()) st.song_ptr_cache[req.song_id] = song;
        st.attempt.request = req;
        st.attempt.phase = Phase::Submitting;
    }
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
    const bool native = !req.programmatic;
    // The launcher may have synchronously changed selection, entered a scene
    // or torn down the service. Only publish fields still owned by this call.
    const bool revision_current = !catalog_ || record.catalog_revision == catalog_->catalog_revision();
    const bool owns_options = !gameplay_ ||
        gameplay_->matches_launch_reservation(record.options_token, record.target_generation);
    std::optional<LaunchRecord> superseded;
    bool pending = false;
    bool publish_partner = false;
    const auto partner_id = req.partner_id;
    {
        std::lock_guard lock(st.mutex);
        if (st.attempt.id != record.id) return;
        st.attempt.phase = Phase::Accepted;
        st.last_accepted = req;
        superseded = std::exchange(st.pending, std::nullopt);
        pending = !st.attempt.interrupted && revision_current && owns_options &&
                  st.cache_seq == c.cache_seq && !req.song_id.empty();
        if (pending && st.selection_seq == c.selection_seq && st.scene_seq == c.scene_seq) {
            st.cur_song_id = req.song_id;
            st.cur_difficulty = req.difficulty;
            ++st.selection_seq;
        }
        // Transitioning out of SongSelect does not change the profile. The
        // partner writer has its own version, including direct profile calls.
        publish_partner = pending && !native && record.input.partner_id.has_value();
        if (publish_partner && !history_) {
            publish_partner = st.fallback_partner.version == c.partner.version;
            if (publish_partner) st.fallback_partner = {partner_id, c.partner.version + 1};
        }
        if (pending) {
            st.pending = std::move(record);
            record.options_token = 0; // The guard no longer owns the reservation.
        }
    }
    if (superseded) {
        if (superseded->options_token) gameplay_->cancel_launch_options(superseded->options_token);
        trace_launch(logger_, *superseded, "cancelled", "superseded");
    }
    trace_launch(logger_, record, "accepted", pending ? (native ? "native" : "programmatic") : "interrupted");
    if (gameplay_) observe_gameplay_entry(gameplay_->active_scene());
    if (publish_partner && (!history_ || history_->try_set_selected_partner(partner_id, c.partner.version))) {
        fire_selection_listeners();
    }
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
        if (attempt.phase == Phase::Submitting &&
            (reason == LaunchInterruption::Navigation || reason == LaunchInterruption::Selection ||
             reason == LaunchInterruption::Catalog)) {
            attempt.interrupted = true;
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
        case LaunchInterruption::Shutdown: break;
        }
        cancelled = std::exchange(state_->pending, std::nullopt);
    }
    if (cancelled->options_token) gameplay_->cancel_launch_options(cancelled->options_token);
    trace_launch(logger_, *cancelled, "cancelled", cause);
}

void SongSelectService::observe_gameplay_entry(void* scene) {
    if (!gameplay_ || !scene) return;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->pending || state_->attempt.phase == Phase::Submitting) return;
    }
    if (scene != gameplay_->active_scene() || !gameplay_->is_gameplay_thread()) return;
    const auto chart = gameplay_->chart_identity();
    if (!chart.song_id.empty() && chart.difficulty >= 0) {
        confirm_pending_launch(chart.song_id, chart.difficulty, false);
    }
}

void SongSelectService::confirm_pending_launch(std::string_view song_id, int32_t difficulty, bool settled) {
    if (song_id.empty() || difficulty < 0 || difficulty > 4) return;
    if (settled && gameplay_ && !gameplay_->is_active()) return;
    const auto generation = gameplay_ ? gameplay_->scene_generation() : 0;
    const auto revision = catalog_ ? catalog_->catalog_revision() : 0;
    std::optional<LaunchRecord> pending;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->pending || generation < state_->pending->target_generation ||
            state_->attempt.phase == Phase::Submitting) return;
        pending = std::exchange(state_->pending, std::nullopt);
    }

    const auto token = std::exchange(pending->options_token, 0);
    const bool matches = generation == pending->target_generation && revision == pending->catalog_revision &&
                         song_id == pending->request.song_id && difficulty == pending->request.difficulty &&
                         (!gameplay_ || gameplay_->matches_launch_reservation(token, generation));
    if (token && (settled || !matches || !gameplay_->confirm_launch_options(token, generation))) {
        gameplay_->cancel_launch_options(token);
        if (!settled && matches) {
            trace_launch(logger_, *pending, "cancelled", "reservation_lost");
            return;
        }
    }
    if (!matches) {
        trace_launch(logger_, *pending, "cancelled", "entry_mismatch");
        return;
    }
    trace_launch(logger_, *pending, "confirmed", settled ? "settlement" : "entry");
    std::lock_guard lock(state_->mutex);
    state_->confirmed = std::move(pending);
}

std::pair<std::string, int32_t> SongSelectService::confirmed_song_for_current_scene() const {
    if (!gameplay_ || !gameplay_->is_active()) return {{}, -1};
    const auto generation = gameplay_->scene_generation();
    std::lock_guard lock(state_->mutex);
    const auto& run = state_->confirmed;
    if (!run || run->target_generation != generation) return {{}, -1};
    return {run->request.song_id, run->request.difficulty};
}

} // namespace ark::runtime
