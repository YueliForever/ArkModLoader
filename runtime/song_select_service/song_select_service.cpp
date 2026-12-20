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

namespace {

constexpr std::string_view kHookOwner = "ark:song_select";
using OnDiffChangedFn = void (*)(void* self, int32_t new_diff);
using SelectSongFn    = void (*)(void* self, void* song_ptr, int32_t diff, bool play_preview);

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

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

} // namespace

void SongSelectService::fire_selection_listeners() {
    if (!dispatcher_->is_main_thread()) return;
    uint64_t limit;
    uint64_t scene;
    {
        std::lock_guard lock(state_->mutex);
        if (state_->sel_subs.empty()) return;
        limit = state_->next_sub_id;
        scene = state_->scene_seq;
    }
    auto dispatch = [weak = std::weak_ptr(state_), scene, limit, snap = current_selection()] {
        const auto state = weak.lock();
        if (!state) return;
        std::vector<SelectionChangedListener> cbs;
        {
            std::lock_guard lock(state->mutex);
            if (state->scene_seq != scene) return;
            for (const auto& sub : state->sel_subs) {
                if (sub.id < limit && sub.cb) cbs.push_back(sub.cb);
            }
        }
        struct NotifyScope {
            bool& flag;
            ~NotifyScope() { flag = false; }
        } scope{state->notifying_selection};
        state->notifying_selection = true;
        for (const auto& cb : cbs) cb(snap);
    };
    // Selection commands take effect synchronously. Nested notifications keep
    // their snapshots and order without recursively entering the same VM.
    if (!state_->notifying_selection) dispatch();
    else if (!dispatcher_->post(std::move(dispatch)) && logger_) {
        logger_->log(ARK_LOG_WARN, "SongSelect", "Nested selection notification rejected");
    }
}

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
        stale = !self || self != st.active_scene;
    }
    if (stale) {
        if (auto orig = core::load_chained_next<OnDiffChangedFn>(st.next_diff_changed)) orig(self, new_diff);
        return;
    }
    {
        std::lock_guard lock(st.mutex);
        ++st.selection_seq;
        st.cur_difficulty = new_diff;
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
        stale = !self || self != st.active_scene;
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
        repeats_submission = st.attempt && st.attempt->submitting() &&
            st.active_scene == self && !sid.empty() && st.attempt->request.song_id == sid &&
            st.attempt->request.difficulty == diff;
        ++st.selection_seq;
        st.cur_difficulty = diff;
        if (!sid.empty()) {
            st.cur_song_id = sid;
            st.pres_title.clear();
            st.pres_artist.clear();
            st.pres_jacket.clear();
            if (song_ptr) st.song_ptr_cache[sid] = song_ptr;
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
    const auto id = bindings::SongView(song, route->bindings.get()).song_select_id_view();
    const NativeLaunch native{self, song, map_step, confirm_play, arg6};
    PlayLaunchOptions options;
    options.game_mode = game_mode;
    (void)owner->execute_launch(id.value_or(std::string_view{}), difficulty, std::move(options), &native, nullptr);
}

namespace {

bindings::GameStdString make_stack_game_string(std::string_view sv) noexcept {
    return bindings::GameStdString::make_borrowed(sv);
}

int32_t song_rating_for(const CatalogSong& s, int32_t diff) {
    if (diff >= 0) {
        for (const auto& d : s.difficulties) {
            if (d.rating_class == diff) return d.rating * 2 + (d.rating_plus ? 1 : 0);
        }
    }
    int32_t best = 0;
    for (const auto& d : s.difficulties) {
        best = std::max(best, d.rating * 2 + (d.rating_plus ? 1 : 0));
    }
    return best;
}

} // namespace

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
    state_->retry_launcher.swap(launcher);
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
        st.active_scene = nullptr;
        st.scene_initialized = false;
        st.root_handle = kInvalidNodeHandle;
        st.last_validated_song_ptr = nullptr;
        st.pack_list_handle = kInvalidNodeHandle;
        st.song_list_handle = kInvalidNodeHandle;
        st.selected_song_handle = kInvalidNodeHandle;
        st.native_ui_visible = true;
        st.pack_list_visible = true;
        st.active_results_scene = nullptr;
        st.results_root_handle = kInvalidNodeHandle;
        st.results_return_route = "SongSelect";
        st.active_results_snapshot.reset();
        st.fallback_last_run.reset();
        st.cur_song_id.clear();
        st.cur_pack_id.clear();
        st.cur_difficulty = 2;
        st.fallback_partner = {};
        ++st.scene_seq;
        ++st.selection_seq;
        ++st.cache_seq;
        st.filter = SongSelectFilter{};
        st.sort_key = SongSortKey::Default;
        st.sort_ascending = true;
        st.display_overrides.clear();
        st.pres_title.clear();
        st.pres_artist.clear();
        st.pres_jacket.clear();
        st.attempt.reset();
        st.last_request_id = 0;
        st.uncertain.reset();
        st.last_accepted = {};
        st.confirmed.reset();
        st.song_ptr_cache.clear();
        st.last_validated_song_ptr = nullptr;
        lookup.swap(st.lookup_override);
        retry.swap(st.retry_launcher);
        retired.take(st);
    }
    installed_ = false;
}

void SongSelectService::discover_native_layers_locked(void* /*scene_ptr*/, ArkNodeHandle root_handle) {
    if (!bridge_ || root_handle == kInvalidNodeHandle) return;
    auto& st = *state_;
    st.pack_list_handle = (pack_list_vt_ != 0)
                              ? bridge_->find_child_by_vtable(root_handle, pack_list_vt_, 4)
                              : kInvalidNodeHandle;
    if (st.pack_list_handle == kInvalidNodeHandle) {
        st.pack_list_handle = bridge_->find_child_recursive(root_handle, "PackListLayer", 4);
    }

    st.song_list_handle = (song_list_vt_ != 0)
                              ? bridge_->find_child_by_vtable(root_handle, song_list_vt_, 4)
                              : kInvalidNodeHandle;
    if (st.song_list_handle == kInvalidNodeHandle) {
        st.song_list_handle = bridge_->find_child_recursive(root_handle, "SongListLayer", 4);
    }

    st.selected_song_handle = (selected_song_vt_ != 0)
                                  ? bridge_->find_child_by_vtable(root_handle, selected_song_vt_, 4)
                                  : kInvalidNodeHandle;
    if (st.selected_song_handle == kInvalidNodeHandle) {
        st.selected_song_handle = bridge_->find_child_recursive(root_handle, "SelectedSongLayer", 4);
    }
}

void SongSelectService::attach_scene(void* scene_ptr, ArkNodeHandle root_handle, bool initialized, uint64_t generation) {
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        if (st.active_scene != scene_ptr || st.root_handle != root_handle) {
            ++st.scene_seq;
            ++st.selection_seq;
            if (st.active_scene) st.song_ptr_cache.clear();
            st.scene_generation = 0;
            st.cur_song_id.clear();
            st.cur_pack_id.clear();
            st.scene_initialized = false;
            st.last_validated_song_ptr = nullptr;
        }
        st.active_scene = scene_ptr;
        st.root_handle = root_handle;
        if (generation) st.scene_generation = generation;
        st.scene_initialized |= initialized;
        st.native_ui_visible = true;
        st.pack_list_visible = true;
        discover_native_layers_locked(scene_ptr, root_handle);
    }
    poll_live_selection();
}

void SongSelectService::detach_scene(void* scene_ptr) {
    auto& st = *state_;
    std::lock_guard lock(st.mutex);
    if (!scene_ptr || st.active_scene == scene_ptr) {
        ++st.scene_seq;
        ++st.selection_seq;
        st.scene_generation = 0;
        st.song_ptr_cache.clear();
        st.active_scene = nullptr;
        st.scene_initialized = false;
        st.root_handle = kInvalidNodeHandle;
        st.last_validated_song_ptr = nullptr;
        st.pack_list_handle = kInvalidNodeHandle;
        st.song_list_handle = kInvalidNodeHandle;
        st.selected_song_handle = kInvalidNodeHandle;
        st.native_ui_visible = true;
        st.pack_list_visible = true;
        st.pres_title.clear();
        st.pres_artist.clear();
        st.pres_jacket.clear();
    }
}

bool SongSelectService::is_scene_active() const {
    std::lock_guard lock(state_->mutex);
    return state_->active_scene != nullptr;
}

void SongSelectService::attach_results_scene(void* scene_ptr, ArkNodeHandle root_handle) {
    std::optional<CompletedRunRecord> live_snap;
    const auto& b = state_->bindings.get();
    if (scene_ptr && b.verified_layout && b.online_isolation.result_scene_holder_offset != 0) {
        const bindings::ResultDataView data = bindings::ResultSceneView(scene_ptr, b).holder().data();
        if (data) {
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
                const int32_t total_hits = rec.max_pure + rec.pure + rec.far + rec.lost;
                if (!data.is_cleared()) {
                    rec.clear_lamp = ClearLamp::TrackLost;
                } else if (total_hits > 0 && rec.lost == 0 && rec.far == 0) {
                    rec.clear_lamp = ClearLamp::PureMemory;
                } else if (total_hits > 0 && rec.lost == 0) {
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
    const bool same_scene = (state_->active_results_scene == scene_ptr);
    if (!same_scene || state_->results_root_handle != root_handle) ++state_->scene_seq;
    state_->active_results_scene = scene_ptr;
    state_->results_root_handle = root_handle;
    if (live_snap) {
        state_->active_results_snapshot = std::move(live_snap);
    } else if (!same_scene) {
        state_->active_results_snapshot.reset();
    }
}

void SongSelectService::detach_results_scene(void* scene_ptr) {
    std::lock_guard lock(state_->mutex);
    if (!scene_ptr || state_->active_results_scene == scene_ptr) {
        ++state_->scene_seq;
        state_->active_results_scene = nullptr;
        state_->results_root_handle = kInvalidNodeHandle;
        state_->active_results_snapshot.reset();
    }
}

bool SongSelectService::is_results_active() const {
    std::lock_guard lock(state_->mutex);
    return state_->active_results_scene != nullptr;
}

ArkNodeHandle SongSelectService::results_root_handle() const {
    std::lock_guard lock(state_->mutex);
    return state_->results_root_handle;
}

void SongSelectService::set_results_return_route(std::string route) {
    std::lock_guard lock(state_->mutex);
    state_->results_return_route = route.empty() ? "SongSelect" : std::move(route);
}

std::string SongSelectService::results_return_route() const {
    std::lock_guard lock(state_->mutex);
    return state_->results_return_route;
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
        if (state_->attempt && state_->attempt->submitting() && !state_->attempt->interrupted) {
            request = &state_->attempt->request;
        } else if (state_->pending) {
            request = &state_->pending->request;
        }
        ctx.song_id = request ? request->song_id : state_->cur_song_id;
        ctx.difficulty = request ? request->difficulty : state_->cur_difficulty;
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

ArkNodeHandle SongSelectService::get_layer_handle(std::string_view layer_name) const {
    std::lock_guard lock(state_->mutex);
    if (layer_name == "pack_list" || layer_name == "PackListLayer") return state_->pack_list_handle;
    if (layer_name == "song_list" || layer_name == "SongListLayer") return state_->song_list_handle;
    if (layer_name == "selected_song" || layer_name == "SelectedSongLayer") return state_->selected_song_handle;
    if (layer_name == "root") return state_->root_handle;
    return kInvalidNodeHandle;
}

// Native observation and internal cleanup can run outside a mod activation.
// External writes are authorized here, including calls through legacy Lua aliases.
static bool selection_write_allowed() {
    const auto& owner = core::current_owner();
    return !owner || owner->permits(ARK_CAP_SONG_SELECT);
}

bool SongSelectService::set_native_ui_visible(bool visible) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed() || !bridge_) return false;
    ArkNodeHandle p = kInvalidNodeHandle, s = kInvalidNodeHandle, sel = kInvalidNodeHandle;
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        if (!st.active_scene) return false;
        st.native_ui_visible = visible;
        st.pack_list_visible = visible;
        p = st.pack_list_handle;
        s = st.song_list_handle;
        sel = st.selected_song_handle;
    }
    bool touched = false;
    if (p != kInvalidNodeHandle && bridge_->is_valid(p))     { bridge_->set_visible(p, visible); touched = true; }
    if (s != kInvalidNodeHandle && bridge_->is_valid(s))     { bridge_->set_visible(s, visible); touched = true; }
    if (sel != kInvalidNodeHandle && bridge_->is_valid(sel)) { bridge_->set_visible(sel, visible); touched = true; }
    return touched;
}

bool SongSelectService::is_native_ui_visible() const {
    std::lock_guard lock(state_->mutex);
    return state_->native_ui_visible;
}

bool SongSelectService::set_pack_list_visible(bool visible) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed() || !bridge_) return false;
    ArkNodeHandle p = kInvalidNodeHandle;
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        if (!st.active_scene) return false;
        st.pack_list_visible = visible;
        p = st.pack_list_handle;
    }
    if (p != kInvalidNodeHandle && bridge_->is_valid(p)) {
        bridge_->set_visible(p, visible);
        return true;
    }
    return false;
}

bool SongSelectService::is_pack_list_visible() const {
    std::lock_guard lock(state_->mutex);
    return state_->pack_list_visible;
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
    if (candidate == st.last_validated_song_ptr) return true;
    for (const auto& [_, cached] : st.song_ptr_cache) {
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
    void* scene = st.active_scene;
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
    if (!st.scene_initialized) return false;
    std::memcpy(&live_song, base + song_off, sizeof(live_song));
    std::memcpy(&live_diff, base + diff_off, sizeof(live_diff));
    if (!is_known_live_song_ptr(image_base, b, live_song, st)) return false;
    const bool replaced = st.last_validated_song_ptr && st.last_validated_song_ptr != live_song;
    st.last_validated_song_ptr = live_song;
    bool changed = replaced;
    if (live_diff >= 0 && live_diff <= 4 && live_diff != st.cur_difficulty) {
        st.cur_difficulty = live_diff;
        changed = true;
    }
    const auto sid_sv = bindings::SongView(live_song, b).song_select_id_view();
    if (sid_sv && is_plausible_song_id(*sid_sv)) {
        if (replaced && st.cur_song_id == *sid_sv) ++st.cache_seq;
        if (st.cur_song_id != *sid_sv) {
            st.cur_song_id = std::string(*sid_sv);
            st.pres_title.clear();
            st.pres_artist.clear();
            st.pres_jacket.clear();
            changed = true;
        }
        st.song_ptr_cache[st.cur_song_id] = live_song;
    }
    if (changed) ++st.selection_seq;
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

SongSelectionState SongSelectService::current_selection() const {
    SongSelectionState out{};
    auto& st = *state_;
    {
        std::lock_guard lock(st.mutex);
        out.scene_generation = st.scene_generation;
        out.selection_seq = st.selection_seq;
        out.asset_revision = st.cache_seq;
        out.active = (st.active_scene != nullptr);
        out.song_id = st.cur_song_id;
        out.pack_id = st.cur_pack_id;
        out.difficulty = st.cur_difficulty;
        out.native_ui_hidden = !st.native_ui_visible;
        out.partner_id = history_ ? history_->selected_partner() : st.fallback_partner.id;
        if (catalog_) {
            const auto catalog = catalog_->publication(out.song_id);
            out.catalog_loaded = catalog.loaded;
            out.catalog_revision = catalog.revision;
            out.catalog_size = catalog.count;
            if (!catalog.pack_id.empty()) out.pack_id = catalog.pack_id;
        }
    }
    return out;
}

bool SongSelectService::select_pack(std::string_view pack_id) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed() || pack_id.empty()) return false;
    if (catalog_ && !catalog_->get_pack(pack_id).has_value()) {
        return false;
    }
    {
        std::lock_guard lock(state_->mutex);
        ++state_->selection_seq;
        state_->cur_pack_id = std::string(pack_id);
    }
    cancel_pending_launch(LaunchInterruption::Selection);
    fire_selection_listeners();
    return true;
}

std::string SongSelectService::selected_pack() const {
    return current_selection().pack_id;
}

bool SongSelectService::set_partner(int32_t partner_id) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed() || partner_id < 0) return false;
    if (history_) history_->set_selected_partner(partner_id);
    {
        std::lock_guard lock(state_->mutex);
        ++state_->selection_seq;
        if (!history_) {
            state_->fallback_partner.id = partner_id;
            ++state_->fallback_partner.version;
        }
    }
    fire_selection_listeners();
    return true;
}

PartnerSelection SongSelectService::partner_selection() const {
    if (history_) return history_->partner_selection();
    std::lock_guard lock(state_->mutex);
    return state_->fallback_partner;
}

int32_t SongSelectService::get_partner() const {
    return partner_selection().id;
}

bool SongSelectService::set_filter(SongSelectFilter filter) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed()) return false;
    std::lock_guard lock(state_->mutex);
    state_->filter = std::move(filter);
    return true;
}

SongSelectFilter SongSelectService::get_filter() const {
    std::lock_guard lock(state_->mutex);
    return state_->filter;
}

bool SongSelectService::clear_filter() {
    return set_filter({});
}

bool SongSelectService::set_sort(SongSortKey key, bool ascending) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed()) return false;
    std::lock_guard lock(state_->mutex);
    state_->sort_key = key;
    state_->sort_ascending = ascending;
    return true;
}

std::pair<SongSortKey, bool> SongSelectService::get_sort() const {
    std::lock_guard lock(state_->mutex);
    return {state_->sort_key, state_->sort_ascending};
}

bool SongSelectService::set_display_override(std::string mod_id, std::string song_id, SongDisplayOverride ov) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed()) return false;
    if (!track_owner(mod_id)) return false;
    if (song_id.empty()) return true;
    std::lock_guard lock(state_->mutex);
    auto& vec = state_->display_overrides;
    for (auto& e : vec) {
        if (core::same_owner(e.activation) && e.mod_id == mod_id && e.song_id == song_id) {
            e.ov = std::move(ov);
            return true;
        }
    }
    vec.push_back(DisplayOverrideRecord{std::move(mod_id), std::move(song_id), std::move(ov)});
    return true;
}

bool SongSelectService::clear_display_override(std::string_view mod_id, std::string_view song_id) {
    std::lock_guard lock(state_->mutex);
    auto& vec = state_->display_overrides;
    vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const DisplayOverrideRecord& e) {
                  if (!core::same_owner(e.activation) || (!mod_id.empty() && e.mod_id != mod_id)) return false;
                  if (!song_id.empty() && e.song_id != song_id) return false;
                  return true;
              }),
              vec.end());
    return true;
}

std::optional<SongDisplayOverride> SongSelectService::get_display_override(std::string_view song_id) const {
    std::lock_guard lock(state_->mutex);
    const auto& vec = state_->display_overrides;
    for (auto it = vec.rbegin(); it != vec.rend(); ++it) {
        if (it->song_id == song_id) return it->ov;
    }
    return std::nullopt;
}

namespace {

template <typename Visit>
void visit_visible_songs(ICatalogPort& catalog, IHistoryPort* history, const SongSelectFilter& flt,
                         std::string_view pack_id_override, int32_t score_diff, Visit visit) {
    CatalogSongFilter cat_flt;
    if (!pack_id_override.empty() && pack_id_override != "*") {
        cat_flt.pack_id = std::string(pack_id_override);
    } else if (pack_id_override.empty() && !flt.pack_id.empty()) {
        cat_flt.pack_id = flt.pack_id;
    }
    if (flt.side >= 0) cat_flt.side = flt.side;
    if (flt.min_rating > 0) cat_flt.min_rating = flt.min_rating;
    if (flt.max_rating < 99) cat_flt.max_rating = flt.max_rating;
    cat_flt.query = flt.query;
    cat_flt.custom_only = flt.custom_only;

    const auto songs = catalog.list_songs(cat_flt);
    for (const auto& s : songs) {
        if (flt.difficulty >= 0) {
            bool has_diff = false;
            for (const auto& d : s.difficulties) {
                if (d.rating_class == flt.difficulty) { has_diff = true; break; }
            }
            if (!has_diff) continue;
        }

        const auto best = history ? history->get_best(s.id, score_diff) : std::nullopt;
        const bool cleared = best && best->best_lamp >= ClearLamp::EasyClear;
        if (flt.cleared_only && !cleared) continue;
        if (flt.uncleared_only && cleared) continue;
        visit(s, best, cleared);
    }
}

} // namespace

std::vector<SongViewEntry> SongSelectService::get_visible_songs(std::string_view pack_id_override,
                                                                int32_t difficulty_for_score) const {
    std::vector<SongViewEntry> out;
    if (!catalog_) return out;

    SongSelectFilter flt;
    SongSortKey sk = SongSortKey::Default;
    bool asc = true;
    int32_t active_diff = 2;
    {
        std::lock_guard lock(state_->mutex);
        flt = state_->filter;
        sk = state_->sort_key;
        asc = state_->sort_ascending;
        active_diff = state_->cur_difficulty;
    }
    const int32_t score_diff = (difficulty_for_score >= 0) ? difficulty_for_score : active_diff;

    visit_visible_songs(*catalog_, history_, flt, pack_id_override, score_diff,
                        [&](const CatalogSong& s, const auto& best, bool) {
        SongViewEntry e;
        e.song = s;
        e.display_title = s.display_title("en");
        e.display_artist = s.artist;
        e.display_jacket = catalog_->get_jacket_path(s.id, score_diff);

        if (auto ov = get_display_override(s.id)) {
            if (!ov->title.empty()) e.display_title = ov->title;
            if (!ov->artist.empty()) e.display_artist = ov->artist;
            if (!ov->jacket_path.empty()) e.display_jacket = ov->jacket_path;
        }

        if (best) {
            e.best_score = best->best_score;
            e.best_lamp = best->best_lamp;
            e.best_grade = best->best_grade;
            e.play_count = best->play_count;
        }

        std::string hint;
        e.unlocked = catalog_->evaluate_chart_unlocked(s.id, score_diff, &hint);
        e.lock_hint = std::move(hint);

        if (parser_ext_ && parser_ext_->has_field_appliers("song", "song_select_display")) {
            const auto rec_json = catalog_->read_record_json(CatalogRecordKind::Song, s.id);
            FieldApplyDisplayState ds{e.display_title, e.display_artist, e.display_jacket, e.unlocked, e.lock_hint, false};
            parser_ext_->apply_song_select_display(s.id, score_diff, rec_json ? std::string_view(*rec_json) : std::string_view{}, ds);
            if (ds.changed) {
                e.display_title = std::move(ds.title);
                e.display_artist = std::move(ds.artist);
                e.display_jacket = std::move(ds.jacket);
                e.unlocked = ds.unlocked;
                e.lock_hint = std::move(ds.lock_hint);
            }
        }
        out.push_back(std::move(e));
    });

    if (sk != SongSortKey::Default) {
        std::stable_sort(out.begin(), out.end(), [&](const SongViewEntry& a, const SongViewEntry& b) {
            int cmp = 0;
            switch (sk) {
                case SongSortKey::Title: {
                    const auto ta = to_lower_ascii(a.display_title);
                    const auto tb = to_lower_ascii(b.display_title);
                    cmp = (ta < tb) ? -1 : (ta > tb ? 1 : 0);
                    break;
                }
                case SongSortKey::Artist: {
                    const auto aa = to_lower_ascii(a.display_artist);
                    const auto ab = to_lower_ascii(b.display_artist);
                    cmp = (aa < ab) ? -1 : (aa > ab ? 1 : 0);
                    break;
                }
                case SongSortKey::Rating: {
                    const int32_t ra = song_rating_for(a.song, score_diff);
                    const int32_t rb = song_rating_for(b.song, score_diff);
                    cmp = (ra < rb) ? -1 : (ra > rb ? 1 : 0);
                    break;
                }
                case SongSortKey::Date:
                    cmp = (a.song.date < b.song.date) ? -1 : (a.song.date > b.song.date ? 1 : 0);
                    break;
                case SongSortKey::Score:
                    cmp = (a.best_score < b.best_score) ? -1 : (a.best_score > b.best_score ? 1 : 0);
                    break;
                case SongSortKey::ClearLamp: {
                    const int32_t la = static_cast<int32_t>(a.best_lamp);
                    const int32_t lb = static_cast<int32_t>(b.best_lamp);
                    cmp = (la < lb) ? -1 : (la > lb ? 1 : 0);
                    break;
                }
                case SongSortKey::Default:
                    break;
            }
            if (cmp == 0) cmp = (a.song.id < b.song.id) ? -1 : (a.song.id > b.song.id ? 1 : 0);
            return asc ? (cmp < 0) : (cmp > 0);
        });
    }
    return out;
}

std::vector<PackViewEntry> SongSelectService::get_visible_packs() const {
    std::vector<PackViewEntry> out;
    if (!catalog_) return out;

    const auto packs = catalog_->list_packs();
    SongSelectFilter filter;
    int32_t difficulty;
    {
        std::lock_guard lock(state_->mutex);
        filter = state_->filter;
        difficulty = state_->cur_difficulty;
    }
    std::unordered_map<std::string, std::pair<size_t, size_t>> counts;
    visit_visible_songs(*catalog_, history_, filter, "*", difficulty,
                        [&](const CatalogSong& song, const auto&, bool cleared) {
        auto& count = counts[song.pack_id];
        ++count.first;
        if (cleared) ++count.second;
    });
    out.reserve(packs.size());
    for (const auto& p : packs) {
        PackViewEntry pe;
        pe.pack = p;
        if (auto it = counts.find(p.id); it != counts.end()) {
            pe.visible_song_count = it->second.first;
            pe.cleared_song_count = it->second.second;
        }
        out.push_back(std::move(pe));
    }
    return out;
}

bool SongSelectService::set_presentation_text(std::string_view field, std::string_view text) {
    if (!dispatcher_->is_main_thread()) return false;
    ArkNodeHandle target_root = kInvalidNodeHandle;
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        if (!st.active_scene) return false;
        if (field == "title")       st.pres_title = std::string(text);
        else if (field == "artist") st.pres_artist = std::string(text);
        else return false;
        target_root = (st.selected_song_handle != kInvalidNodeHandle) ? st.selected_song_handle : st.root_handle;
    }
    if (bridge_ && target_root != kInvalidNodeHandle && bridge_->is_valid(target_root)) {
        static constexpr std::string_view kTitleCandidates[] = {
            "titleLabel-fullnolocalize", "titleLabel-nolocalize", "titleLabel"
        };
        static constexpr std::string_view kArtistCandidates[] = {
            "artistLabel-fullnolocalize", "artistLabel-nolocalize", "artistLabel"
        };
        if (field == "title") {
            for (auto n : kTitleCandidates) {
                const auto h = bridge_->find_child_recursive(target_root, n, 6);
                if (h != kInvalidNodeHandle) {
                    (void)bridge_->set_text(h, text);
                    break;
                }
            }
        } else {
            for (auto n : kArtistCandidates) {
                const auto h = bridge_->find_child_recursive(target_root, n, 6);
                if (h != kInvalidNodeHandle) {
                    (void)bridge_->set_text(h, text);
                    break;
                }
            }
        }
    }
    return true;
}

std::optional<std::string> SongSelectService::get_presentation_text(std::string_view field) const {
    std::string cached;
    std::string sid;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->active_scene) return std::nullopt;
        sid = state_->cur_song_id;
        if (field == "title") cached = state_->pres_title;
        else if (field == "artist") cached = state_->pres_artist;
        else return std::nullopt;
    }
    if (!cached.empty()) return cached;
    if (!sid.empty()) {
        if (auto ov = get_display_override(sid)) {
            if (field == "title" && !ov->title.empty()) return ov->title;
            if (field == "artist" && !ov->artist.empty()) return ov->artist;
        }
        if (catalog_) {
            if (auto s = catalog_->get_song(sid)) {
                return (field == "title") ? s->display_title("en") : s->artist;
            }
        }
    }
    return std::nullopt;
}

bool SongSelectService::set_presentation_jacket(std::string_view path) {
    if (!dispatcher_->is_main_thread()) return false;
    ArkNodeHandle target_root = kInvalidNodeHandle;
    {
        auto& st = *state_;
        std::lock_guard lock(st.mutex);
        if (!st.active_scene) return false;
        st.pres_jacket = std::string(path);
        target_root = (st.selected_song_handle != kInvalidNodeHandle) ? st.selected_song_handle : st.root_handle;
    }
    if (bridge_ && !path.empty() && target_root != kInvalidNodeHandle && bridge_->is_valid(target_root)) {
        const auto h = bridge_->find_child_recursive(target_root, "jacketImage", 6);
        if (h != kInvalidNodeHandle) {
            (void)bridge_->set_sprite_texture(h, path);
        }
    }
    return true;
}

std::string SongSelectService::get_presentation_jacket() const {
    std::string cached;
    std::string sid;
    int32_t diff = 2;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->active_scene) return {};
        cached = state_->pres_jacket;
        sid = state_->cur_song_id;
        diff = state_->cur_difficulty;
    }
    if (!cached.empty()) return cached;
    if (!sid.empty()) {
        if (auto ov = get_display_override(sid)) {
            if (!ov->jacket_path.empty()) return ov->jacket_path;
        }
        if (catalog_) return catalog_->get_jacket_path(sid, diff);
    }
    return {};
}

void SongSelectService::set_song_lookup_override(NativeSongLookupFn fn) {
    std::lock_guard lock(state_->mutex);
    ++state_->cache_seq;
    state_->lookup_override.swap(fn);
}

void SongSelectService::cache_native_song_ptr(std::string_view song_id, void* song_ptr) {
    if (song_id.empty() || !song_ptr) return;
    cancel_pending_launch(LaunchInterruption::Catalog);
    std::lock_guard lock(state_->mutex);
    ++state_->cache_seq;
    ++state_->selection_seq;
    state_->song_ptr_cache[std::string(song_id)] = song_ptr;
}

void SongSelectService::invalidate_song_cache(const std::vector<std::string>& song_ids) {
    cancel_pending_launch(LaunchInterruption::Catalog);
    std::lock_guard lock(state_->mutex);
    ++state_->cache_seq;
    ++state_->selection_seq;
    if (song_ids.empty()) {
        state_->song_ptr_cache.clear();
        state_->last_validated_song_ptr = nullptr;
        return;
    }
    for (const auto& id : song_ids) {
        auto it = state_->song_ptr_cache.find(id);
        if (it != state_->song_ptr_cache.end()) {
            if (state_->last_validated_song_ptr == it->second) {
                state_->last_validated_song_ptr = nullptr;
            }
            state_->song_ptr_cache.erase(it);
        }
    }
}

void* SongSelectService::resolve_native_song(std::string_view song_id) const {
    if (!dispatcher_->is_main_thread() || song_id.empty()) return nullptr;
    NativeSongLookupFn override_fn;
    uint64_t version;
    {
        std::lock_guard lock(state_->mutex);
        override_fn = state_->lookup_override;
        version = state_->cache_seq;
    }
    void* resolved_ptr = override_fn ? override_fn(song_id) : nullptr;
    {
        std::lock_guard lock(state_->mutex);
        if (version != state_->cache_seq) return nullptr;
        if (resolved_ptr) return resolved_ptr;
        const auto it = state_->song_ptr_cache.find(std::string(song_id));
        if (it != state_->song_ptr_cache.end()) return it->second;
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
        if (version != state_->cache_seq) return nullptr;
        state_->song_ptr_cache[owned] = song_ptr;
    }
    return song_ptr;
}

bool SongSelectService::select_song(std::string_view song_id, int32_t difficulty, bool play_preview) {
    if (!dispatcher_->is_main_thread() || !selection_write_allowed()) return false;
    auto& st = *state_;
    void* scene = nullptr;
    uint64_t scene_seq, selection_seq;
    {
        std::lock_guard lock(st.mutex);
        if (!st.active_scene || !core::load_chained_next<SelectSongFn>(st.next_select_song)) return false;
        scene = st.active_scene;
        scene_seq = st.scene_seq;
        selection_seq = st.selection_seq;
    }
    void* song_ptr = resolve_native_song(song_id);
    {
        std::lock_guard lock(st.mutex);
        if (!song_ptr || st.scene_seq != scene_seq || st.selection_seq != selection_seq) return false;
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
        scene = st.active_scene;
    }
    auto orig = core::load_chained_next<OnDiffChangedFn>(st.next_diff_changed);
    if (!scene || !orig) return false;

    const int32_t clamped_diff = std::clamp(difficulty, 0, 4);
    hooked_on_diff_changed(scene, clamped_diff);
    return true;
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
        const auto& run = state_->confirmed;
        if (game.entered() && run && run->run_id == game.run_id && run->request.song_id == rec.song_id &&
            run->request.difficulty == rec.difficulty) {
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
            state_->fallback_last_run = rec;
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
        if (state_->active_results_scene && state_->active_results_snapshot) {
            return state_->active_results_snapshot;
        }
    }
    if (history_) return history_->last_completed_run();
    std::lock_guard lock(state_->mutex);
    return state_->fallback_last_run;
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
    DetachedListeners retired;
    std::lock_guard lock(state_->mutex);
    retired.take(*state_, mod_id);
    std::erase_if(state_->display_overrides, [&](const auto& item) {
        return item.activation == core::current_owner() && item.mod_id == mod_id;
    });
}

} // namespace ark::runtime
