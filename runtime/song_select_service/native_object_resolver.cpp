#include "song_select_service/detail/song_select_state.hpp"
#include <algorithm>
#include <cstring>
#include "cocos312/game_string.hpp"
#include "game/views.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

namespace {

bindings::GameStdString make_stack_game_string(std::string_view sv) noexcept {
    return bindings::GameStdString::make_borrowed(sv);
}

} // namespace

void SongSelectService::discover_native_layers(void* scene_ptr, ArkNodeHandle root_handle) {
    if (!bridge_ || root_handle == kInvalidNodeHandle) return;
    uint64_t seq;
    {
        std::lock_guard lock(state_->mutex);
        seq = state_->native.scene_seq;
    }
    auto lookup = [&](uintptr_t vtable, std::string_view name) {
        const auto found = vtable ? bridge_->find_child_by_vtable(root_handle, vtable, 4) : kInvalidNodeHandle;
        return found ? found : bridge_->find_child_recursive(root_handle, name, 4);
    };
    const auto pack = lookup(pack_list_vt_, "PackListLayer");
    const auto list = lookup(song_list_vt_, "SongListLayer");
    const auto selected = lookup(selected_song_vt_, "SelectedSongLayer");
    std::lock_guard lock(state_->mutex);
    auto& native = state_->native;
    if (native.root_handle != root_handle || native.active_scene != scene_ptr || native.scene_seq != seq) return;
    native.pack_list_handle = pack;
    native.song_list_handle = list;
    native.selected_song_handle = selected;
}

void SongSelectService::attach_scene(void* scene_ptr, ArkNodeHandle root_handle, bool initialized, uint64_t generation) {
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        if (st.native.active_scene != scene_ptr || st.native.root_handle != root_handle ||
            (generation && generation != st.native.scene_generation)) {
            ++st.native.scene_seq;
            ++st.model.selection_seq;
            if (st.native.active_scene) st.native.song_ptr_cache.clear();
            st.native.scene_generation = 0;
            st.native.pack_list_handle = st.native.song_list_handle = st.native.selected_song_handle = kInvalidNodeHandle;
            st.display.pres_title.clear();
            st.display.pres_artist.clear();
            st.display.pres_jacket.clear();
            st.model.cur_song_id.clear();
            st.model.cur_pack_id.clear();
            st.native.scene_initialized = false;
            st.native.last_validated_song_ptr = nullptr;
        }
        st.native.active_scene = scene_ptr;
        st.scene_active.store(scene_ptr != nullptr, std::memory_order_release);
        st.native.root_handle = root_handle;
        if (generation) st.native.scene_generation = generation;
        st.native.scene_initialized |= initialized;
        st.native.native_ui_visible = true;
        st.native.pack_list_visible = true;
    }
    discover_native_layers(scene_ptr, root_handle);
    poll_live_selection();
}

void SongSelectService::detach_scene(void* scene_ptr, uint64_t generation) {
    auto& st = *state_;
    std::lock_guard lock(st.mutex);
    if (generation && st.native.scene_generation && generation != st.native.scene_generation) return;
    if (!scene_ptr || st.native.active_scene == scene_ptr) {
        ++st.native.scene_seq;
        ++st.model.selection_seq;
        st.native.scene_generation = 0;
        st.native.song_ptr_cache.clear();
        st.native.active_scene = nullptr;
        st.scene_active.store(false, std::memory_order_release);
        st.native.scene_initialized = false;
        st.native.root_handle = kInvalidNodeHandle;
        st.native.last_validated_song_ptr = nullptr;
        st.native.pack_list_handle = kInvalidNodeHandle;
        st.native.song_list_handle = kInvalidNodeHandle;
        st.native.selected_song_handle = kInvalidNodeHandle;
        st.native.native_ui_visible = true;
        st.native.pack_list_visible = true;
        st.display.pres_title.clear();
        st.display.pres_artist.clear();
        st.display.pres_jacket.clear();
    }
}

bool SongSelectService::is_scene_active() const {
    return state_->scene_active.load(std::memory_order_acquire);
}

ArkNodeHandle SongSelectService::get_layer_handle(std::string_view layer_name) const {
    std::lock_guard lock(state_->mutex);
    if (layer_name == "pack_list" || layer_name == "PackListLayer") return state_->native.pack_list_handle;
    if (layer_name == "song_list" || layer_name == "SongListLayer") return state_->native.song_list_handle;
    if (layer_name == "selected_song" || layer_name == "SelectedSongLayer") return state_->native.selected_song_handle;
    if (layer_name == "root") return state_->native.root_handle;
    return kInvalidNodeHandle;
}
bool SongSelectService::set_native_ui_visible(bool visible) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed() || !bridge_) return false;
    ArkNodeHandle p = kInvalidNodeHandle, s = kInvalidNodeHandle, sel = kInvalidNodeHandle;
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        if (!st.native.active_scene) return false;
        st.native.native_ui_visible = visible;
        st.native.pack_list_visible = visible;
        p = st.native.pack_list_handle;
        s = st.native.song_list_handle;
        sel = st.native.selected_song_handle;
    }
    bool touched = false;
    if (p != kInvalidNodeHandle && bridge_->is_valid(p))     { bridge_->set_visible(p, visible); touched = true; }
    if (s != kInvalidNodeHandle && bridge_->is_valid(s))     { bridge_->set_visible(s, visible); touched = true; }
    if (sel != kInvalidNodeHandle && bridge_->is_valid(sel)) { bridge_->set_visible(sel, visible); touched = true; }
    return touched;
}

bool SongSelectService::is_native_ui_visible() const {
    std::lock_guard lock(state_->mutex);
    return state_->native.native_ui_visible;
}

bool SongSelectService::set_pack_list_visible(bool visible) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed() || !bridge_) return false;
    ArkNodeHandle p = kInvalidNodeHandle;
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        if (!st.native.active_scene) return false;
        st.native.pack_list_visible = visible;
        p = st.native.pack_list_handle;
    }
    if (p != kInvalidNodeHandle && bridge_->is_valid(p)) {
        bridge_->set_visible(p, visible);
        return true;
    }
    return false;
}

bool SongSelectService::is_pack_list_visible() const {
    std::lock_guard lock(state_->mutex);
    return state_->native.pack_list_visible;
}

namespace {

struct NativePointerVector {
    void** begin = nullptr;
    void** end = nullptr;
    void** cap = nullptr;
};

bool is_known_live_song_ptr(uintptr_t image_base,
                            const bindings::ResolvedBindings& b,
                            void* candidate,
                            const SongSelectRuntimeState& st) noexcept {
    if (!candidate) return false;
    const auto addr = reinterpret_cast<uintptr_t>(candidate);
    if (addr < 0x10000u || (addr & (alignof(void*) - 1u)) != 0u) return false;
    if (candidate == st.native.last_validated_song_ptr) return true;
    for (const auto& [_, cached] : st.native.song_ptr_cache) {
        if (cached == candidate) return true;
    }
    if (image_base == 0 || !b.verified_layout) return false;
    void* song_db = bindings::GameManagerView::from_audio_global(image_base, b).song_database().raw();
    if (!song_db) return false;
    NativePointerVector vec{};
    std::memcpy(&vec, static_cast<const uint8_t*>(song_db) + b.live_catalog.songs_order_vector_offset, sizeof(vec));
    if (!vec.begin || !vec.end || vec.end < vec.begin) return false;
    const auto begin_addr = reinterpret_cast<uintptr_t>(vec.begin);
    if (begin_addr < 0x10000u || (begin_addr & (alignof(void*) - 1u)) != 0u) return false;
    const auto count = static_cast<size_t>(vec.end - vec.begin);
    if (count == 0 || count > 32768u) return false;
    for (size_t i = 0; i < count; ++i) {
        if (vec.begin[i] == candidate) return true;
    }
    return false;
}

bool is_plausible_song_id(std::string_view sv) noexcept {
    if (sv.empty() || sv.size() > 128) return false;
    for (unsigned char c : sv) {
        if (c < 0x20 || c > 0x7E) return false;
    }
    return true;
}

bool sync_live_selection_locked(SongSelectRuntimeState& st, uintptr_t image_base) {
    void* scene = st.native.active_scene;
    const auto& b = st.bindings.get();
    if (image_base == 0 || !scene || !b.verified_layout) return false;
    const size_t song_off = b.song_select.selected_song_ptr_offset;
    const size_t diff_off = b.song_select.selected_difficulty_offset;
    if (song_off == 0 || diff_off == 0) return false;

    const auto* base = static_cast<const uint8_t*>(scene);
    void* live_song = nullptr;
    int32_t live_diff = -1;

    // Use only profile-backed fields. Address plausibility cannot prove the
    // lifetime of a StateAccess delegate or any of its unprofiled children.
    if (!st.native.scene_initialized) return false;
    std::memcpy(&live_song, base + song_off, sizeof(live_song));
    std::memcpy(&live_diff, base + diff_off, sizeof(live_diff));
    if (!is_known_live_song_ptr(image_base, b, live_song, st)) return false;
    const bool replaced = st.native.last_validated_song_ptr && st.native.last_validated_song_ptr != live_song;
    st.native.last_validated_song_ptr = live_song;
    bool changed = replaced;
    if (live_diff >= 0 && live_diff <= 4 && live_diff != st.model.cur_difficulty) {
        st.model.cur_difficulty = live_diff;
        changed = true;
    }
    const auto sid_sv = bindings::SongView(live_song, b).song_select_id_view();
    if (sid_sv && is_plausible_song_id(*sid_sv)) {
        if (replaced && st.model.cur_song_id == *sid_sv) ++st.native.cache_seq;
        if (st.model.cur_song_id != *sid_sv) {
            st.model.cur_song_id = std::string(*sid_sv);
            st.display.pres_title.clear();
            st.display.pres_artist.clear();
            st.display.pres_jacket.clear();
            changed = true;
        }
        st.native.song_ptr_cache[st.model.cur_song_id] = live_song;
    }
    if (changed) {
        st.model.programmatic = false;
        st.model.cur_pack_id.clear();
        ++st.model.selection_seq;
    }
    return changed;
}

} // namespace

void SongSelectService::poll_live_selection() {
    if (!dispatcher_->is_main_thread()) return;
    if (local_dispatcher_) local_dispatcher_->drain();
    bool changed = false;
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        changed = sync_live_selection_locked(st, image_.base_address());
    }
    if (changed) {
        cancel_pending_launch(LaunchInterruption::Selection);
        fire_selection_listeners();
    }
}

void SongSelectService::set_song_lookup_override(NativeSongLookupFn fn) {
    std::lock_guard lock(state_->mutex);
    ++state_->native.cache_seq;
    state_->native.lookup_override.swap(fn);
}

void SongSelectService::cache_native_song_ptr(std::string_view song_id, void* song_ptr) {
    if (song_id.empty() || !song_ptr) return;
    cancel_pending_launch(LaunchInterruption::Catalog);
    std::lock_guard lock(state_->mutex);
    ++state_->native.cache_seq;
    ++state_->model.selection_seq;
    state_->native.song_ptr_cache[std::string(song_id)] = song_ptr;
}

void SongSelectService::invalidate_song_cache(const std::vector<std::string>& song_ids) {
    cancel_pending_launch(LaunchInterruption::Catalog);
    std::lock_guard lock(state_->mutex);
    ++state_->native.cache_seq;
    ++state_->model.selection_seq;
    if (song_ids.empty()) {
        state_->native.song_ptr_cache.clear();
        state_->native.last_validated_song_ptr = nullptr;
        return;
    }
    for (const auto& id : song_ids) {
        auto it = state_->native.song_ptr_cache.find(id);
        if (it != state_->native.song_ptr_cache.end()) {
            if (state_->native.last_validated_song_ptr == it->second) {
                state_->native.last_validated_song_ptr = nullptr;
            }
            state_->native.song_ptr_cache.erase(it);
        }
    }
}

void* SongSelectService::resolve_native_song(std::string_view song_id) const {
    if (!dispatcher_->is_main_thread() || song_id.empty()) return nullptr;
    NativeSongLookupFn override_fn;
    uint64_t version, scene_seq;
    {
        std::lock_guard lock(state_->mutex);
        override_fn = state_->native.lookup_override;
        version = state_->native.cache_seq;
        scene_seq = state_->native.scene_seq;
    }
    void* resolved_ptr = override_fn ? override_fn(song_id) : nullptr;
    {
        std::lock_guard lock(state_->mutex);
        if (version != state_->native.cache_seq || scene_seq != state_->native.scene_seq) return nullptr;
        if (resolved_ptr) return resolved_ptr;
        const auto it = state_->native.song_ptr_cache.find(std::string(song_id));
        if (it != state_->native.song_ptr_cache.end()) return it->second;
    }
    if (!song_db_get_by_id_ || image_.base_address() == 0) return nullptr;

    const auto resolved = bindings::ResolvedBindings::from_image(image_);
    void* song_db = bindings::GameManagerView::from_audio_global(image_.base_address(), *resolved)
                        .song_database()
                        .raw();
    if (!song_db) return nullptr;

    std::string owned(song_id);
    auto gs = make_stack_game_string(owned);
    void* song_ptr = song_db_get_by_id_(song_db, &gs);
    if (song_ptr) {
        std::lock_guard lock(state_->mutex);
        if (version != state_->native.cache_seq || scene_seq != state_->native.scene_seq) return nullptr;
        state_->native.song_ptr_cache[owned] = song_ptr;
    }
    return song_ptr;
}

} // namespace ark::runtime
