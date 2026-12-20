#include "song_select_service/detail/song_select_state.hpp"
#include "ark/core/owned_callback.hpp"
#include <algorithm>

namespace ark::runtime {

const char* song_sort_key_name(SongSortKey key) noexcept {
    switch (key) {
        case SongSortKey::Default:   return "default";
        case SongSortKey::Title:     return "title";
        case SongSortKey::Artist:    return "artist";
        case SongSortKey::Rating:    return "rating";
        case SongSortKey::Date:      return "date";
        case SongSortKey::Score:     return "score";
        case SongSortKey::ClearLamp: return "clear_lamp";
    }
    return "default";
}

SongSortKey parse_song_sort_key(std::string_view name) noexcept {
    if (name == "title")      return SongSortKey::Title;
    if (name == "artist")     return SongSortKey::Artist;
    if (name == "rating")     return SongSortKey::Rating;
    if (name == "date")       return SongSortKey::Date;
    if (name == "score")      return SongSortKey::Score;
    if (name == "clear_lamp") return SongSortKey::ClearLamp;
    return SongSortKey::Default;
}

void SongSelectService::fire_selection_listeners() {
    if (!dispatcher_->is_main_thread()) return;
    uint64_t limit;
    uint64_t scene;
    {
        std::lock_guard lock(state_->mutex);
        if (state_->sel_subs.empty()) return;
        limit = state_->next_sub_id;
        scene = state_->native.scene_seq;
    }
    auto dispatch = [weak = std::weak_ptr(state_), scene, limit, snap = current_selection()] {
        const auto state = weak.lock();
        if (!state) return;
        std::vector<uint64_t> ids;
        {
            std::lock_guard lock(state->mutex);
            if (state->native.scene_seq != scene) return;
            for (const auto& sub : state->sel_subs) {
                if (sub.id < limit && sub.cb) ids.push_back(sub.id);
            }
        }
        struct NotifyScope {
            bool& flag;
            ~NotifyScope() { flag = false; }
        } scope{state->model.notifying_selection};
        state->model.notifying_selection = true;
        for (const auto id : ids) {
            SelectionChangedListener cb;
            {
                std::lock_guard lock(state->mutex);
                if (state->native.scene_seq != scene) break;
                auto it = std::ranges::find(state->sel_subs, id, &SongSelectRuntimeState::SelSub::id);
                if (it != state->sel_subs.end() && it->last_notified_seq != snap.selection_seq) {
                    it->last_notified_seq = snap.selection_seq;
                    cb = it->cb;
                }
            }
            if (cb) cb(snap);
        }
    };
    // Selection commands take effect synchronously. Nested notifications keep
    // their snapshots and order without recursively entering the same VM.
    if (!state_->model.notifying_selection) dispatch();
    else if (!dispatcher_->post(std::move(dispatch)) && logger_) {
        logger_->log(ARK_LOG_WARN, "SongSelect", "Nested selection notification rejected");
    }
}

SongSelectionState SongSelectService::current_selection() const {
    SongSelectionState out{};
    auto& st = *state_;
    {
        std::lock_guard lock(st.mutex);
        out.scene_generation = st.native.scene_generation;
        out.selection_seq = st.model.selection_seq;
        out.asset_revision = st.native.cache_seq;
        out.active = (st.native.active_scene != nullptr);
        out.song_id = st.model.cur_song_id;
        out.pack_id = st.model.cur_pack_id;
        out.difficulty = st.model.cur_difficulty;
        out.native_ui_hidden = !st.native.native_ui_visible;
        out.partner_id = st.model.fallback_partner.id;
        out.programmatic = st.model.programmatic;
    }
    if (history_) out.partner_id = history_->selected_partner();
    if (catalog_) {
        const auto catalog = catalog_->publication(out.song_id);
        out.catalog_loaded = catalog.loaded;
        out.catalog_revision = catalog.revision;
        out.catalog_size = catalog.count;
        if (out.pack_id.empty()) out.pack_id = catalog.pack_id;
    }
    const auto scores = history_ ? history_->score_revision() : 0;
    {
        std::lock_guard lock(st.mutex);
        auto& model = st.model;
        if (model.last_catalog != out.catalog_revision || model.last_history != scores ||
            model.last_selection != out.selection_seq) {
            model.last_catalog = out.catalog_revision;
            model.last_history = scores;
            model.last_selection = out.selection_seq;
            ++model.revision;
        }
        out.model_revision = model.revision;
    }
    return out;
}

bool SongSelectService::chart_available(std::string_view song, int32_t difficulty) const {
    if (!catalog_ || difficulty < 0 || difficulty > 4) return false;
    const auto info = catalog_->get_song(song);
    return info && std::ranges::any_of(info->difficulties, [difficulty](const auto& chart) {
        return chart.rating_class == difficulty;
    });
}

bool SongSelectService::remove_selection_listener(uint64_t id) {
    SelectionChangedListener retired;
    std::lock_guard lock(state_->mutex);
    auto& subs = state_->sel_subs;
    auto it = std::ranges::find(subs, id, &SongSelectRuntimeState::SelSub::id);
    if (it == subs.end() || !core::same_owner(it->activation)) return false;
    retired.swap(it->cb);
    subs.erase(it);
    return true;
}

bool SongSelectService::select_pack(std::string_view pack_id) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed() || pack_id.empty()) return false;
    if (catalog_ && !catalog_->get_pack(pack_id).has_value()) {
        return false;
    }
    {
        std::lock_guard lock(state_->mutex);
        ++state_->model.selection_seq;
        state_->model.programmatic = true;
        state_->model.cur_pack_id = std::string(pack_id);
    }
    cancel_pending_launch(LaunchInterruption::Selection);
    fire_selection_listeners();
    return true;
}

void SongSelectService::observe_native_pack_change(std::string_view pack_id, bool user_click) {
    if (!dispatcher_->is_main_thread()) return;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->native.active_scene) return;
        ++state_->model.selection_seq;
        state_->model.programmatic = !user_click && bool(core::current_owner());
        if (!pack_id.empty()) state_->model.cur_pack_id = std::string(pack_id);
    }
    cancel_pending_launch(LaunchInterruption::Selection);
    fire_selection_listeners();
}

std::string SongSelectService::selected_pack() const {
    return current_selection().pack_id;
}

bool SongSelectService::set_partner(int32_t partner_id) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed() || partner_id < 0) return false;
    if (history_) history_->set_selected_partner(partner_id);
    {
        std::lock_guard lock(state_->mutex);
        ++state_->model.selection_seq;
        state_->model.programmatic = true;
        if (!history_) {
            state_->model.fallback_partner.id = partner_id;
            ++state_->model.fallback_partner.version;
        }
    }
    fire_selection_listeners();
    return true;
}

PartnerSelection SongSelectService::partner_selection() const {
    if (history_) return history_->partner_selection();
    std::lock_guard lock(state_->mutex);
    return state_->model.fallback_partner;
}

int32_t SongSelectService::get_partner() const {
    return partner_selection().id;
}

bool SongSelectService::set_filter(SongSelectFilter filter) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed()) return false;
    const auto owner = core::current_owner();
    if (owner && !track_owner(owner->mod_id)) return false;
    std::lock_guard lock(state_->mutex);
    auto& previous = state_->model.filter_owner;
    if (previous && previous->active() && !core::same_owner(previous)) return false;
    previous = owner;
    ++state_->model.revision;
    state_->model.filter = std::move(filter);
    return true;
}

SongSelectFilter SongSelectService::get_filter() const {
    std::lock_guard lock(state_->mutex);
    return state_->model.filter;
}

bool SongSelectService::clear_filter() {
    if (!set_filter({})) return false;
    std::lock_guard lock(state_->mutex);
    state_->model.filter_owner.reset();
    return true;
}

bool SongSelectService::set_sort(SongSortKey key, bool ascending) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed()) return false;
    const auto owner = core::current_owner();
    if (owner && !track_owner(owner->mod_id)) return false;
    std::lock_guard lock(state_->mutex);
    auto& previous = state_->model.sort_owner;
    if (previous && previous->active() && !core::same_owner(previous)) return false;
    previous = owner;
    ++state_->model.revision;
    state_->model.sort_key = key;
    state_->model.sort_ascending = ascending;
    if (key == SongSortKey::Default) previous.reset();
    return true;
}

std::pair<SongSortKey, bool> SongSelectService::get_sort() const {
    std::lock_guard lock(state_->mutex);
    return {state_->model.sort_key, state_->model.sort_ascending};
}

bool SongSelectService::select_song(std::string_view song_id, int32_t difficulty, bool play_preview) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed()) return false;
    auto& st = *state_;
    void* scene = nullptr;
    uint64_t scene_seq, selection_seq;
    {
        std::lock_guard lock(st.mutex);
        if (!st.native.active_scene || !core::load_chained_next<SelectSongFn>(st.next_select_song)) return false;
        scene = st.native.active_scene;
        scene_seq = st.native.scene_seq;
        selection_seq = st.model.selection_seq;
    }
    void* song_ptr = resolve_native_song(song_id);
    {
        std::lock_guard lock(st.mutex);
        if (!song_ptr || st.native.scene_seq != scene_seq || st.model.selection_seq != selection_seq) return false;
    }

    const int32_t clamped_diff = std::clamp(difficulty, 0, 4);
    hooked_select_song(scene, song_ptr, clamped_diff, play_preview);
    return true;
}

bool SongSelectService::set_difficulty(int32_t difficulty) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed()) return false;
    auto& st = *state_;
    void* scene = nullptr;
    {
        std::lock_guard lock(st.mutex);
        scene = st.native.active_scene;
    }
    auto orig = core::load_chained_next<OnDiffChangedFn>(st.next_diff_changed);
    if (!scene || !orig) return false;

    const int32_t clamped_diff = std::clamp(difficulty, 0, 4);
    hooked_on_diff_changed(scene, clamped_diff);
    return true;
}

} // namespace ark::runtime
