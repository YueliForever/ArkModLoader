#include "song_select_service/detail/song_select_state.hpp"
#include "ui_service/scene_lifecycle_port.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace ark::runtime {

uint64_t SongSelectService::request_launch(LaunchSpec spec, std::string& error) {
    error.clear();
    const auto owner = core::current_owner();
    if (!dispatcher_->is_main_thread() || !selection_write_allowed() ||
        (owner && !track_owner(owner->mod_id))) {
        error = "permission_denied";
        return 0;
    }
    if (spec.song_id.empty() || spec.song_id.find('\0') != std::string::npos ||
        spec.song_id.size() > 128 || spec.difficulty < 0 || spec.difficulty > 4 ||
        spec.provider.size() > 128 || spec.asset_version.size() > 128 || spec.idempotency_key.size() > 128 ||
        spec.options.game_mode != 0 || (spec.options.scroll_speed && !std::isfinite(*spec.options.scroll_speed))) {
        error = "invalid_request";
        return 0;
    }
    cancel_pending_launch(LaunchInterruption::Expired);
    auto& coordinator = state_->launch;
    {
        std::lock_guard lock(state_->mutex);
        if (!spec.idempotency_key.empty()) {
            std::erase_if(coordinator.keys, [](const auto& entry) {
                return entry.ticket.released() || (entry.ticket.terminal() && !entry.ticket.receipt());
            });
            for (const auto& entry : coordinator.keys) {
                if (entry.ticket.owner() != owner || entry.spec.idempotency_key != spec.idempotency_key) continue;
                if (entry.spec == spec) return entry.ticket.id();
                error = "idempotency_conflict";
                return 0;
            }
        }
        if (coordinator.queued || coordinator.pending || coordinator.attempt ||
            (!spec.idempotency_key.empty() && coordinator.keys.size() >= 256)) {
            error = "busy";
            return 0;
        }
    }
    LaunchRecord record;
    record.queued_request = true;
    record.ticket = dispatcher_->accept_request({}, "song_launch",
        std::chrono::milliseconds(spec.timeout_ms ? spec.timeout_ms : 15000));
    if (!record.ticket) { error = "busy"; return 0; }
    const auto id = record.request_id = record.ticket.id();
    record.request.song_id = spec.song_id;
    record.request.difficulty = spec.difficulty;
    record.request.programmatic = true;
    record.input = spec.options;
    record.selection_seq = current_selection().selection_seq;
    record.partner_version = partner_selection().version;
    const auto source = scenes_ ? scenes_->scene_snapshot() : SceneSnapshot{};
    record.source_generation = source.scene_generation;
    {
        std::lock_guard lock(state_->mutex);
        coordinator.last_request_id = id;
        if (!spec.idempotency_key.empty()) coordinator.keys.push_back({record.ticket, spec});
    }
    if (!pin_target(record, &spec, error) || !source.main || !source.scene_generation || !gameplay_ ||
        (spec.expected_scene_generation && source.scene_generation != spec.expected_scene_generation)) {
        if (error.empty()) error = "scene_unavailable";
        record.ticket.finish(RequestPhase::Failed, error, target_of(record));
        return id;
    }
    {
        std::lock_guard lock(state_->mutex);
        if (coordinator.queued || coordinator.pending || coordinator.attempt ||
            record.selection_seq != state_->model.selection_seq) {
            record.ticket.finish(RequestPhase::Cancelled, "superseded", target_of(record));
            return id;
        }
        coordinator.queued = std::move(record);
        state_->has_queued_launch.store(true, std::memory_order_release);
    }
    return id;
}

void SongSelectService::discard_queued(std::string_view reason, bool owner_only) {
    std::optional<LaunchRecord> dropped;
    {
        std::lock_guard lock(state_->mutex);
        auto& work = state_->launch.queued;
        if (!work || (owner_only && work->ticket.owner() != core::current_owner())) return;
        dropped = std::exchange(work, std::nullopt);
        state_->has_queued_launch.store(false, std::memory_order_release);
    }
    dropped->ticket.finish(RequestPhase::Cancelled, std::string(reason), target_of(*dropped));
}

void SongSelectService::advance_launch() {
    if (!state_->has_queued_launch.load(std::memory_order_acquire)) return;
    if (!dispatcher_->is_main_thread()) return;
    AsyncRequest ticket;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->launch.queued) return;
        ticket = state_->launch.queued->ticket;
    }
    const auto view = scenes_ ? scenes_->scene_snapshot() : SceneSnapshot{};
    const auto owner_id = ticket.owner() ? std::string_view(ticket.owner()->mod_id) : std::string_view{};
    const bool launch_interactive = scenes_ ? scenes_->is_launch_interactive_for(owner_id) : view.interactive;
    const auto partner = partner_selection().version;
    const auto catalog = catalog_ ? catalog_->catalog_revision() : 0;
    const bool live = ticket.live();
    LaunchRecord work;
    bool obsolete = false;
    {
        std::lock_guard lock(state_->mutex);
        auto& queued = state_->launch.queued;
        if (!queued || queued->ticket.id() != ticket.id()) return;
        obsolete = !live || !view.main || view.scene_generation != queued->source_generation ||
                   state_->model.selection_seq != queued->selection_seq || partner != queued->partner_version ||
                   catalog != queued->catalog_revision;
        if (!obsolete && (!view.ready() || !launch_interactive || view.transition.state != TransitionState::Completed))
            return;
        work = std::move(*queued);
        queued.reset();
        state_->has_queued_launch.store(false, std::memory_order_release);
    }
    if (obsolete) {
        ticket.finish(RequestPhase::Cancelled, "superseded", target_of(work));
        return;
    }
    core::OwnerScope scope(ticket.owner());
    if (!scope.entered()) { ticket.retire(); return; }
    const auto song = work.request.song_id;
    const auto target = target_of(work);
    auto options = std::move(work.input);
    std::string error;
    if (!execute_launch(song, work.request.difficulty, std::move(options), nullptr, &error, &work))
        ticket.finish(RequestPhase::Failed, "submission_failed", target);
}

RequestCancel SongSelectService::cancel_launch(uint64_t id) {
    if (!dispatcher_->is_main_thread()) return RequestCancel::Denied;
    auto ticket = dispatcher_->find_request(id, "song_launch");
    const auto response = ticket.cancel();
    if (response == RequestCancel::Cancelled) {
        std::optional<LaunchRecord> dropped;
        std::lock_guard lock(state_->mutex);
        auto& queued = state_->launch.queued;
        if (queued && queued->ticket.id() == id) {
            dropped = std::exchange(queued, std::nullopt);
            state_->has_queued_launch.store(false, std::memory_order_release);
        }
    }
    return response;
}

std::optional<LaunchStatus> SongSelectService::launch_status(uint64_t id) const {
    auto ticket = dispatcher_->find_request(id, "song_launch");
    if (!ticket) return std::nullopt;
    LaunchStatus out;
    out.phase = ticket.phase();
    if (auto receipt = ticket.receipt()) {
        out.phase = receipt->phase;
        out.diagnostic = receipt->error;
        out.retryable = receipt->retryable;
        if (auto* entry = std::any_cast<LaunchEntry>(&receipt->result)) out.target = *entry;
    } else {
        std::lock_guard lock(state_->mutex);
        for (const auto* record : {&state_->launch.queued, &state_->launch.pending}) {
            if (*record && (*record)->ticket.id() == id) out.target = target_of(**record);
        }
    }
    out.target.request_id = id;
    return out;
}

} // namespace ark::runtime
