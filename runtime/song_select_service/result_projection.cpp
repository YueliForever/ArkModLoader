#include "song_select_service/detail/song_select_state.hpp"
#include <algorithm>
#include "game/targets.hpp"
#include "game/views.hpp"
#include "host/scene_events.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "hook_service/hook_arbitration_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

namespace {

bool plausible_result_object(const void* object) noexcept {
    const auto address = reinterpret_cast<uintptr_t>(object);
    return address >= 0x10000u && address % alignof(void*) == 0;
}

} // namespace

void SongSelectService::attach_results_scene(const RuntimeSceneEvent& event) {
    if (event.destroyed || !event.scene) return;
    std::optional<CompletedRunRecord> live_snap;
    const auto& b = state_->bindings.get();
    const auto& layout = b.online_isolation;
    // Only NormalGameResultScene has this verified holder layout. Other results
    // still own a root and use the completed run supplied by gameplay settlement.
    const bool normal = event.name == bindings::CoreTargetNames::kNormalGameResultScene;
    if (normal && b.verified_layout && plausible_result_object(event.scene) &&
        layout.result_scene_holder_offset && layout.result_holder_data_offset &&
        layout.result_data_song_id_offset && layout.result_data_not_saved_offset) {
        const auto holder = bindings::ResultSceneView(event.scene, b).holder();
        const auto data = plausible_result_object(holder.raw()) ? holder.data() : bindings::ResultDataView{};
        if (plausible_result_object(data.raw())) {
            const auto sid = data.song_id_view();
            const int32_t diff = data.difficulty();
            const int32_t score = data.score();
            const int32_t hp = data.hp();
            const bool valid_sid = sid && !sid->empty() && sid->size() <= 128 &&
                                   std::all_of(sid->begin(), sid->end(), [](unsigned char c) {
                                       return c >= 0x20 && c < 0x7f;
                                   });
            if (valid_sid && diff >= 0 && diff <= 4 && score >= 0 && score <= 12000000 &&
                hp >= -100 && hp <= 100) {
                CompletedRunRecord rec;
                rec.song_id = std::string(*sid);
                rec.difficulty = diff;
                rec.score = score;
                rec.max_pure = std::max<int32_t>(0, data.max_pure());
                rec.pure = std::max<int32_t>(0, data.pure());
                rec.far = std::max<int32_t>(0, data.far());
                rec.lost = std::max<int32_t>(0, data.lost());
                rec.max_combo = std::max<int32_t>(0, data.max_combo());
                rec.hp = static_cast<float>(std::max<int32_t>(0, hp));
                rec.grade = compute_history_grade(rec.score);
                rec.not_saved = data.not_saved() != 0;
                const bool has_hits = rec.max_pure || rec.pure || rec.far || rec.lost;
                if (!data.is_cleared()) {
                    rec.clear_lamp = ClearLamp::TrackLost;
                } else if (has_hits && rec.lost == 0 && rec.far == 0) {
                    rec.clear_lamp = ClearLamp::PureMemory;
                } else if (has_hits && rec.lost == 0) {
                    rec.clear_lamp = ClearLamp::FullRecall;
                } else if (data.is_survival_gauge()) {
                    rec.clear_lamp = ClearLamp::HardClear;
                } else if (data.gauge_type() == 1 || data.gauge_type() == 5) {
                    rec.clear_lamp = ClearLamp::EasyClear;
                } else {
                    rec.clear_lamp = ClearLamp::NormalClear;
                }
                live_snap = std::move(rec);
            }
        }
    }
    std::lock_guard lock(state_->mutex);
    auto& results = state_->results;
    const bool same_scene = results.active_results_scene == event.scene &&
                            results.generation == event.generation && results.results_root_handle == event.root;
    if (!same_scene) ++state_->native.scene_seq;
    results.generation = event.generation;
    results.active_results_scene = event.scene;
    results.results_root_handle = event.root;
    if (live_snap || !same_scene || !normal) results.active_results_snapshot = std::move(live_snap);
}

void SongSelectService::detach_results_scene(void* scene_ptr, uint64_t generation) {
    std::lock_guard lock(state_->mutex);
    if (generation && state_->results.generation && state_->results.generation != generation) return;
    if (!scene_ptr || state_->results.active_results_scene == scene_ptr) {
        state_->results.generation = 0;
        ++state_->native.scene_seq;
        state_->results.active_results_scene = nullptr;
        state_->results.results_root_handle = kInvalidNodeHandle;
        state_->results.active_results_snapshot.reset();
    }
}

bool SongSelectService::is_results_active() const {
    std::lock_guard lock(state_->mutex);
    return state_->results.active_results_scene != nullptr;
}

ArkNodeHandle SongSelectService::results_root_handle() const {
    std::lock_guard lock(state_->mutex);
    return state_->results.results_root_handle;
}

void SongSelectService::set_results_return_route(std::string route) {
    std::lock_guard lock(state_->mutex);
    state_->results.results_return_route = route.empty() ? "SongSelect" : std::move(route);
}

std::string SongSelectService::results_return_route() const {
    std::lock_guard lock(state_->mutex);
    return state_->results.results_return_route;
}

bool SongSelectService::notify_intro_cutscene(std::string_view layer_name, ArkNodeHandle root) {
    if (!dispatcher_->is_main_thread()) return false;
    IntroCutsceneContext ctx;
    ctx.layer_name = std::string(layer_name);
    ctx.root = root;
    std::vector<IntroCutsceneListener> cbs;
    {
        std::lock_guard lock(state_->mutex);
        const PlayLaunchRequest* request = nullptr;
        if (state_->launch.attempt && state_->launch.attempt->submitting() && !state_->launch.attempt->interrupted) {
            request = &state_->launch.attempt->request;
        } else if (state_->launch.pending) {
            request = &state_->launch.pending->request;
        }
        ctx.song_id = request ? request->song_id : state_->model.cur_song_id;
        ctx.difficulty = request ? request->difficulty : state_->model.cur_difficulty;
        cbs.reserve(state_->intro_subs.size());
        for (const auto& s : state_->intro_subs) {
            if (s.cb) cbs.push_back(s.cb);
        }
    }

    for (const auto& cb : cbs) {
        if (!cb(ctx)) ctx.skip = true;
    }

    if (hook_arb_) {
        HookPayload payload{"intro_cutscene", &ctx};
        hook_arb_->dispatch_observers("ark:play.intro_cutscene", payload);
        hook_arb_->run_modifiers("ark:play.intro_cutscene", payload);
        if (hook_arb_->invoke_replacement("ark:play.intro_cutscene", payload)) {
            ctx.skip = true;
        }
    }

    if (ctx.skip && bridge_ && root != kInvalidNodeHandle && bridge_->is_valid(root)) {
        bridge_->set_visible(root, false);
    }
    return ctx.skip;
}

void SongSelectService::notify_play_result(const PlayResultInfo& result, int32_t gauge_type) {
    if (!dispatcher_->is_main_thread()) return;
    const auto game = gameplay_ ? gameplay_->run_snapshot() : GameRun{};
    std::optional<ResultReceipt> receipt;
    if (isolation_) {
        if (!game.entered() || !game.settled) return;
        receipt = isolation_->claim_result(game.run_id, result.song_id, result.difficulty, game.chart_revision);
        if (!receipt) return;
    }
    const auto scope = history_ ? history_->profile_scope() : 0;
    const bool profile_unknown = receipt && !receipt->profile_scope;
    const bool profile_changed = receipt && (profile_unknown || receipt->profile_scope != scope);
    const bool modified = receipt && receipt->modified;
    CompletedRunRecord rec;
    rec.run_id = game.run_id;
    rec.scene_generation = game.scene_generation;
    rec.catalog_revision = game.catalog_revision;
    rec.asset_revision = game.asset_revision;
    rec.profile_scope = scope;
    rec.skip_best_update = modified || profile_changed;
    rec.song_id = result.song_id;
    rec.difficulty = result.difficulty;
    rec.score = result.score;
    rec.max_pure = result.max_pure;
    rec.pure = result.pure;
    rec.far = result.far;
    rec.lost = result.lost;
    rec.max_combo = result.combo;
    rec.hp = result.hp;
    rec.partner_id = result.partner_id;
    if (result.game_mode >= 0) rec.game_mode = result.game_mode;
    rec.not_saved = !receipt || receipt->not_saved;
    {
        std::lock_guard lock(state_->mutex);
        const auto& run = state_->results.confirmed;
        if (game.entered() && run && run->run_id == game.run_id && run->request.song_id == rec.song_id &&
            run->request.difficulty == rec.difficulty) {
            rec.request_id = run->request_id;
            if (receipt) {
                receipt->request_id = run->request_id;
                receipt->catalog_revision = run->catalog_revision;
                receipt->asset_revision = run->asset_revision;
            }
            if (result.game_mode < 0) rec.game_mode = run->request.game_mode;
            if (rec.partner_id < 0) rec.partner_id = run->request.partner_id;
        }
    }
    if (!game.entered() && rec.partner_id < 0) rec.partner_id = get_partner();
    if (catalog_ && !rec.song_id.empty()) {
        if (auto s = catalog_->get_song(rec.song_id)) {
            rec.pack_id = s->pack_id;
            rec.is_custom_song = s->is_custom;
        }
    }
    if (result.track_lost) {
        rec.clear_lamp = ClearLamp::TrackLost;
    }

    ProgressCommit progress;
    if (!rec.skip_best_update && catalog_ && !rec.song_id.empty())
        catalog_->record_play_progress(result.song_id, result.score, result.cleared, result.difficulty, {}, &progress);
    if (history_ && !profile_changed) {
        rec = history_->record_run(std::move(rec), gauge_type);
    } else {
        rec.grade = compute_history_grade(rec.score);
        if (rec.clear_lamp == ClearLamp::None) {
            rec.clear_lamp = compute_history_clear_lamp(
                rec.max_pure, rec.pure, rec.far, rec.lost, rec.hp, gauge_type);
        }
        if (!profile_changed) {
            std::lock_guard lock(state_->mutex);
            state_->results.fallback_last_run = rec;
        }
    }

    if (receipt) {
        auto& r = *receipt;
        // The v1 file stores aggregates only. The individual run stays in recent_.
        r.history = Destination::Memory;
        if (profile_changed || rec.best_commit == BestCommit::ProfileChanged) {
            r.reason = profile_unknown ? "profile_unknown" : "profile_changed";
            r.aggregate = r.best = r.history = r.progress = Destination::Blocked;
        } else if (!modified) {
            r.progress_saved = progress.saved;
            r.progress_failed = progress.failed;
            r.progress = progress.failed ? Destination::Failed : progress.saved ? Destination::Written :
                progress.advanced ? Destination::Memory : catalog_ ? Destination::Unchanged : Destination::Unknown;
            const bool improved = rec.is_new_best || rec.is_new_lamp;
            r.aggregate = rec.best_commit == BestCommit::Saved ? Destination::Written :
                rec.best_commit == BestCommit::Failed ? Destination::Failed :
                rec.best_commit == BestCommit::MemoryOnly ? Destination::Memory : Destination::Unknown;
            switch (rec.best_commit) {
                case BestCommit::Saved: r.best = improved ? Destination::Written : Destination::Unchanged; break;
                case BestCommit::Failed: r.best = Destination::Failed; break;
                case BestCommit::MemoryOnly: r.best = Destination::Memory; break;
                default: r.best = Destination::Unknown; break;
            }
        }
        isolation_->complete_result(r);
    }

    std::vector<PlayResultListener> cbs;
    {
        std::lock_guard lock(state_->mutex);
        cbs.reserve(state_->result_subs.size());
        for (const auto& s : state_->result_subs) {
            if (s.cb) cbs.push_back(s.cb);
        }
    }
    for (const auto& cb : cbs) cb(result);

    if (hook_arb_) {
        HookPayload res_payload{"play_result", const_cast<PlayResultInfo*>(&result)};
        hook_arb_->dispatch_observers("ark:play.result", res_payload);

        ResultsBeforeShowContext rctx;
        rctx.run = rec;
        rctx.custom_return_route = results_return_route();
        HookPayload show_payload{"results_before_show", &rctx};
        hook_arb_->dispatch_observers("ark:results.before_show", show_payload);
        hook_arb_->run_modifiers("ark:results.before_show", show_payload);
        if (hook_arb_->invoke_replacement("ark:results.before_show", show_payload)) {
            rctx.custom_handled = true;
        }
        if (!rctx.custom_return_route.empty()) {
            set_results_return_route(rctx.custom_return_route);
        }
    }
}

std::optional<CompletedRunRecord> SongSelectService::last_completed_run() const {
    {
        std::lock_guard lock(state_->mutex);
        if (state_->results.active_results_scene && state_->results.active_results_snapshot) {
            return state_->results.active_results_snapshot;
        }
    }
    if (history_) return history_->last_completed_run();
    std::lock_guard lock(state_->mutex);
    return state_->results.fallback_last_run;
}

bool SongSelectService::retry_last_song(std::string* out_error) {
    LaunchRecord last;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->results.confirmed) {
            if (out_error) *out_error = "No previous play session to retry";
            return false;
        }
        last = *state_->results.confirmed;
    }
    return launch_song_with_options(last.request.song_id, last.request.difficulty, last.input, out_error);
}

} // namespace ark::runtime
