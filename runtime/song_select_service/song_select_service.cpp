#include "ark/core/owned_callback.hpp"
#include "song_select_service/detail/song_select_state.hpp"

#include "ark/core/callback_route.hpp"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>

#include "ark/core/signature_resolver.hpp"
#include "cocos312/game_string.hpp"
#include "game/targets.hpp"
#include "game/views.hpp"
#include "gameplay_service/gameplay_events.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "hook_service/hook_arbitration_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kHookOwner = "ark:song_select";

// Only the native callback route is process-wide. Subscriptions and cached
// values belong to the service, even before installation and after teardown.
core::CallbackRoute<SongSelectRuntimeState> active_route;

// Keep the last reference to extension captures until the state lock is gone.
struct DetachedListeners {
    decltype(SongSelectRuntimeState::sel_subs) selection;
    decltype(SongSelectRuntimeState::launch_subs) launch;
    decltype(SongSelectRuntimeState::result_subs) result;
    decltype(SongSelectRuntimeState::intro_subs) intro;

    void take(SongSelectRuntimeState& state, std::optional<std::string_view> mod = {}) {
        const auto detach = [&](auto& from, auto& retired) {
            if (!mod) {
                retired.swap(from);
                return;
            }
            for (auto& sub : from) {
                if (sub.activation == core::current_owner() && sub.mod_id == *mod) {
                    retired.emplace_back();
                    retired.back().cb.swap(sub.cb);
                }
            }
            std::erase_if(from, [](const auto& sub) { return !sub.cb; });
        };
        detach(state.sel_subs, selection);
        detach(state.launch_subs, launch);
        detach(state.result_subs, result);
        detach(state.intro_subs, intro);
    }
};

} // namespace

void SongSelectService::hooked_on_diff_changed(void* self, int32_t new_diff) {
    auto route = active_route.acquire();
    if (!route) return;
    auto& st = *route;
    if (auto* owner = st.owner.load(); !owner || !owner->dispatcher_->is_main_thread()) {
        if (auto orig = core::load_chained_next<OnDiffChangedFn>(st.next_diff_changed)) orig(self, new_diff);
        return;
    }
    bool stale;
    {
        std::lock_guard lock(st.mutex);
        stale = !self || self != st.native.active_scene;
    }
    if (stale) {
        if (auto orig = core::load_chained_next<OnDiffChangedFn>(st.next_diff_changed)) orig(self, new_diff);
        return;
    }
    {
        std::lock_guard lock(st.mutex);
        ++st.model.selection_seq;
        st.model.programmatic = bool(core::current_owner());
        st.model.cur_difficulty = new_diff;
    }
    if (auto* owner = st.owner.load(std::memory_order_acquire)) {
        owner->cancel_pending_launch(LaunchInterruption::Selection);
    }
    if (auto orig = core::load_chained_next<OnDiffChangedFn>(st.next_diff_changed)) {
        orig(self, new_diff);
    }
    if (auto* owner = st.owner.load(std::memory_order_acquire)) owner->fire_selection_listeners();
}

void SongSelectService::hooked_select_song(void* self, void* song_ptr, int32_t diff, bool play_preview) {
    auto route = active_route.acquire();
    if (!route) return;
    auto& st = *route;
    if (auto* owner = st.owner.load(); !owner || !owner->dispatcher_->is_main_thread()) {
        if (auto orig = core::load_chained_next<SelectSongFn>(st.next_select_song)) orig(self, song_ptr, diff, play_preview);
        return;
    }
    bool stale;
    {
        std::lock_guard lock(st.mutex);
        stale = !self || self != st.native.active_scene;
    }
    if (stale) {
        if (auto orig = core::load_chained_next<SelectSongFn>(st.next_select_song)) orig(self, song_ptr, diff, play_preview);
        return;
    }
    const auto sid_sv = bindings::SongView(song_ptr, st.bindings.get()).song_select_id_view();
    const std::string sid = sid_sv ? std::string(*sid_sv) : std::string{};
    bool repeats_submission = false;
    {
        std::lock_guard lock(st.mutex);
        // songSelected can synchronously call selectSong for its own chart.
        // Keep the selection notification without cancelling that submission.
        repeats_submission = st.launch.attempt && st.launch.attempt->submitting() &&
            st.native.active_scene == self && !sid.empty() && st.launch.attempt->request.song_id == sid &&
            st.launch.attempt->request.difficulty == diff;
        ++st.model.selection_seq;
        st.model.programmatic = bool(core::current_owner());
        st.model.cur_pack_id.clear();
        st.model.cur_difficulty = diff;
        if (!sid.empty()) {
            st.model.cur_song_id = sid;
            st.display.pres_title.clear();
            st.display.pres_artist.clear();
            st.display.pres_jacket.clear();
            if (song_ptr) st.native.song_ptr_cache[sid] = song_ptr;
        }
    }
    if (!repeats_submission) {
        if (auto* owner = st.owner.load(std::memory_order_acquire)) {
            owner->cancel_pending_launch(LaunchInterruption::Selection);
        }
    }
    if (auto orig = core::load_chained_next<SelectSongFn>(st.next_select_song)) {
        orig(self, song_ptr, diff, play_preview);
    }
    if (auto* owner = st.owner.load(std::memory_order_acquire)) owner->fire_selection_listeners();
}

void SongSelectService::hooked_song_selected(void* self, void* song, int32_t difficulty, int32_t game_mode,
                                            void* map_step, bool confirm_play, bool arg6) {
    auto route = active_route.acquire();
    if (!route) return;
    auto* owner = route->owner.load(std::memory_order_acquire);
    if (!owner || !owner->dispatcher_->is_main_thread()) return;
    {
        std::lock_guard lock(route->mutex);
        if (!self || self != route->native.active_scene) return;
    }
    const std::string id(bindings::SongView(song, route->bindings.get()).song_select_id_view().value_or(""));
    const NativeLaunch native{self, song, map_step, confirm_play, arg6};
    PlayLaunchOptions options;
    options.game_mode = game_mode;
    (void)owner->execute_launch(id, difficulty, std::move(options), &native, nullptr);
}

SongSelectService::SongSelectService(const core::IBinaryImage& image,
                                     const core::RttiResolver& resolver,
                                     core::NativeHookRegistry& hook_registry,
                                     IUiBridgePort* bridge,
                                     ICatalogPort* catalog,
                                     core::ILogger* logger,
                                     MainThreadDispatcher* dispatcher)
    : state_(std::make_shared<SongSelectRuntimeState>()),
      local_dispatcher_(dispatcher ? nullptr : std::make_unique<MainThreadDispatcher>()),
      dispatcher_(dispatcher ? dispatcher : local_dispatcher_.get()),
      image_(image),
      resolver_(resolver),
      hook_registry_(hook_registry),
      bridge_(bridge),
      catalog_(catalog),
      logger_(logger) {
    if (local_dispatcher_) local_dispatcher_->bind_current_thread_as_main();
    core::SignatureResolver sig(image_);
    if (auto addr = sig.verify_entry(bindings::SongSelectSeams::kSongDbGetById)) {
        song_db_get_by_id_ = reinterpret_cast<decltype(song_db_get_by_id_)>(*addr);
    }
    if (const auto* c = resolver_.find_class(bindings::CoreTargetNames::kPackListLayer)) {
        pack_list_vt_ = c->vtable_vaddr;
    }
    if (const auto* c = resolver_.find_class(bindings::CoreTargetNames::kSongListLayer)) {
        song_list_vt_ = c->vtable_vaddr;
    }
    if (const auto* c = resolver_.find_class(bindings::CoreTargetNames::kSelectedSongLayer)) {
        selected_song_vt_ = c->vtable_vaddr;
    }
}

SongSelectService::~SongSelectService() {
    bind_hook_arbitration(nullptr);
    uninstall();
}

void SongSelectService::set_retry_launcher(RetryLauncherFn launcher) {
    std::lock_guard lock(state_->mutex);
    state_->launch.retry_launcher.swap(launcher);
}

void SongSelectService::bind_hook_arbitration(IHookArbitrationPort* hook_arb) {
    if (hook_arb_ && hook_arb_ != hook_arb) {
        hook_arb_->set_default_fallback("ark:song_select.presentation", nullptr);
        hook_arb_->set_default_fallback("ark:pack_select.presentation", nullptr);
    }
    hook_arb_ = hook_arb;
    if (hook_arb_) {
        hook_arb_->set_default_fallback("ark:song_select.presentation", [this]() {
            (void)this->set_native_ui_visible(true);
        });
        hook_arb_->set_default_fallback("ark:pack_select.presentation", [this]() {
            (void)this->set_pack_list_visible(true);
        });
    }
}

bool SongSelectService::install() {
    if (installed_) return true;
    const core::ResolvedClass* ss = resolver_.find_class(bindings::CoreTargetNames::kSongSelectScene);
    if (!ss) {
        if (logger_) logger_->log(ARK_LOG_WARN, "SongSelect", "SongSelectScene RTTI class not found");
        return false;
    }
    return install_on_vtable(reinterpret_cast<void**>(ss->vtable_vaddr), ss->vfunc_count());
}

bool SongSelectService::install_on_vtable(void** vtable_base, size_t slot_count) {
    if (installed_) return true;
    auto& st = *state_;
    st.bindings.set_from_image(image_);
    const auto& ss = st.bindings.get().song_select;
    if (!vtable_base || slot_count < ss.expected_slots ||
        ss.on_diff_changed_slot >= slot_count ||
        ss.song_selected_slot >= slot_count ||
        ss.select_song_slot >= slot_count) {
        if (logger_) logger_->log(ARK_LOG_ERROR, "SongSelect", "SongSelectScene vtable slot count mismatch");
        return false;
    }
    if (!hook_registry_.is_vtable_hooking_available()) {
        return false;
    }

    if (!active_route.claim(state_)) {
        return false;
    }
    st.owner.store(this, std::memory_order_release);

    ArkHookResult res{};
    if (hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[ss.on_diff_changed_slot],
            reinterpret_cast<void*>(&hooked_on_diff_changed),
            0,
            &res)) {
        diff_handle_ = res.handle;
        st.next_diff_changed.store(res.next_fn_slot, std::memory_order_release);
    }

    if (!hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[ss.song_selected_slot],
            reinterpret_cast<void*>(&hooked_song_selected),
            0,
            &res)) {
        uninstall();
        return false;
    }
    launch_handle_ = res.handle;
    st.next_song_selected.store(res.next_fn_slot, std::memory_order_release);

    if (hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[ss.select_song_slot],
            reinterpret_cast<void*>(&hooked_select_song),
            0,
            &res)) {
        select_handle_ = res.handle;
        st.next_select_song.store(res.next_fn_slot, std::memory_order_release);
    }

    installed_ = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SongSelect",
                     "Hooked SongSelectScene slots [" + std::to_string(ss.on_diff_changed_slot) +
                         " diffChanged, " + std::to_string(ss.song_selected_slot) +
                         " songSelected, " + std::to_string(ss.select_song_slot) +
                         " selectSong] via NativeHookRegistry");
    }
    return true;
}

void SongSelectService::uninstall() {
    if (diff_handle_ != 0)   { hook_registry_.unhook(diff_handle_, kHookOwner);   diff_handle_ = 0; }
    if (launch_handle_ != 0) { hook_registry_.unhook(launch_handle_, kHookOwner); launch_handle_ = 0; }
    if (select_handle_ != 0) { hook_registry_.unhook(select_handle_, kHookOwner); select_handle_ = 0; }

    active_route.release(state_);
    cancel_pending_launch(LaunchInterruption::Shutdown);
    auto& st = *state_;
    st.next_diff_changed.store(nullptr, std::memory_order_release);
    st.next_song_selected.store(nullptr, std::memory_order_release);
    st.next_select_song.store(nullptr, std::memory_order_release);
    st.owner.store(nullptr, std::memory_order_release);
    DetachedListeners retired;
    NativeSongLookupFn lookup;
    RetryLauncherFn retry;
    {
        std::lock_guard lock(st.mutex);
        st.native.active_scene = nullptr;
        st.scene_active.store(false, std::memory_order_release);
        st.native.scene_generation = 0;
        st.results.generation = 0;
        st.native.scene_initialized = false;
        st.native.root_handle = kInvalidNodeHandle;
        st.native.last_validated_song_ptr = nullptr;
        st.native.pack_list_handle = kInvalidNodeHandle;
        st.native.song_list_handle = kInvalidNodeHandle;
        st.native.selected_song_handle = kInvalidNodeHandle;
        st.native.native_ui_visible = true;
        st.native.pack_list_visible = true;
        st.results.active_results_scene = nullptr;
        st.results.results_root_handle = kInvalidNodeHandle;
        st.results.results_return_route = "SongSelect";
        st.results.active_results_snapshot.reset();
        st.results.fallback_last_run.reset();
        st.model.cur_song_id.clear();
        st.model.cur_pack_id.clear();
        st.model.cur_difficulty = 2;
        st.model.fallback_partner = {};
        ++st.native.scene_seq;
        ++st.model.selection_seq;
        ++st.native.cache_seq;
        st.model.filter_owner.reset();
        st.model.sort_owner.reset();
        st.model.filter = SongSelectFilter{};
        st.model.sort_key = SongSortKey::Default;
        st.model.sort_ascending = true;
        st.display.display_overrides.clear();
        st.display.pres_title.clear();
        st.display.pres_artist.clear();
        st.display.pres_jacket.clear();
        st.launch.attempt.reset();
        st.launch.keys.clear();
        st.launch.last_request_id = 0;
        st.launch.uncertain.reset();
        st.launch.last_accepted = {};
        st.results.confirmed.reset();
        st.native.song_ptr_cache.clear();
        st.native.last_validated_song_ptr = nullptr;
        lookup.swap(st.native.lookup_override);
        retry.swap(st.launch.retry_launcher);
        retired.take(st);
    }
    installed_ = false;
}

uint64_t SongSelectService::add_selection_listener(std::string mod_id, SelectionChangedListener listener) {
    if (!track_owner(mod_id)) return 0;
    if (!listener) return 0;
    std::lock_guard lock(state_->mutex);
    const uint64_t id = state_->next_sub_id++;
    state_->sel_subs.push_back({id, std::move(mod_id), core::owned_callback(std::move(listener))});
    return id;
}

uint64_t SongSelectService::add_before_launch_listener(std::string mod_id, BeforeLaunchListener listener) {
    if (!track_owner(mod_id)) return 0;
    if (!listener) return 0;
    std::lock_guard lock(state_->mutex);
    const uint64_t id = state_->next_sub_id++;
    state_->launch_subs.push_back({id, std::move(mod_id), core::owned_callback(std::move(listener))});
    return id;
}

uint64_t SongSelectService::add_result_listener(std::string mod_id, PlayResultListener listener) {
    if (!track_owner(mod_id)) return 0;
    if (!listener) return 0;
    std::lock_guard lock(state_->mutex);
    const uint64_t id = state_->next_sub_id++;
    state_->result_subs.push_back({id, std::move(mod_id), core::owned_callback(std::move(listener))});
    return id;
}

uint64_t SongSelectService::add_intro_cutscene_listener(std::string mod_id, IntroCutsceneListener listener) {
    if (!track_owner(mod_id)) return 0;
    if (!listener) return 0;
    std::lock_guard lock(state_->mutex);
    const uint64_t id = state_->next_sub_id++;
    state_->intro_subs.push_back({id, std::move(mod_id), core::owned_callback(std::move(listener))});
    return id;
}

void SongSelectService::unregister_mod(std::string_view mod_id) {
    discard_queued("retired", true);
    cancel_pending_launch(LaunchInterruption::Retired);
    DetachedListeners retired;
    std::lock_guard lock(state_->mutex);
    std::erase_if(state_->launch.keys, [](const auto& key) {
        return key.ticket.owner() == core::current_owner();
    });
    retired.take(*state_, mod_id);
    auto& model = state_->model;
    if (model.filter_owner && model.filter_owner == core::current_owner()) {
        model.filter_owner.reset();
        model.filter = {};
        ++model.revision;
    }
    if (model.sort_owner && model.sort_owner == core::current_owner()) {
        model.sort_owner.reset();
        model.sort_key = SongSortKey::Default;
        model.sort_ascending = true;
        ++model.revision;
    }
    const auto before = state_->display.display_overrides.size();
    std::erase_if(state_->display.display_overrides, [&](const auto& item) {
        return item.activation == core::current_owner() && item.mod_id == mod_id;
    });
    if (before != state_->display.display_overrides.size()) ++model.revision;
}

} // namespace ark::runtime
