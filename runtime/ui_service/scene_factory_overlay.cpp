#include "ui_service/scene_lifecycle_internal.hpp"

#include "ark/core/signature_resolver.hpp"

namespace ark::runtime {

using namespace scene_lifecycle_detail;

bool SceneLifecycleService::bind_scene_factory(const core::IBinaryImage& image) {
    bindings_.set_from_image(image);
    core::SignatureResolver sig(image);
    using RW = bindings::GameplayRewindSignatures;
    using HR = bindings::GameplayHotRebuildSignatures;
    using CF = bindings::CustomSceneFactorySignatures;

    auto op_new = sig.verify_entry(RW::kOperatorNewPlt);
    auto ctor = sig.verify_entry(CF::kSceneCtor);
    auto start_ctor = sig.verify_entry(CF::kStartSceneCtor);
    auto mm_ctor = sig.verify_entry(CF::kMainMenuSceneCtor);
    auto ss_ctor = sig.verify_entry(CF::kSongSelectSceneCtor);
    auto shutter_create = sig.verify_entry(RW::kGameLoadingSceneCreate);
    auto shutter_with_song = sig.verify_entry(CF::kTransitionShutterCreateWithSong);
    auto autorelease = sig.verify_entry(HR::kRefAutorelease);
    auto retain = sig.verify_entry(HR::kRefRetain);
    auto release = sig.verify_entry(HR::kRefRelease);
    auto dir_inst = sig.verify_entry(RW::kDirectorGetInstance);
    auto dir_push = sig.verify_entry(CF::kDirectorPushScene);
    auto dir_replace = sig.verify_entry(RW::kDirectorReplaceScene);
    auto tex_get = sig.verify_entry(CF::kTextureCacheGet);
    auto tex_remove_unused = sig.verify_entry(CF::kTextureCacheRemoveUnused);
    if (start_ctor) {
        native_start_scene_ctor_ = reinterpret_cast<decltype(native_start_scene_ctor_)>(*start_ctor);
    }
    if (mm_ctor) {
        native_main_menu_ctor_ = reinterpret_cast<decltype(native_main_menu_ctor_)>(*mm_ctor);
    }
    if (ss_ctor) {
        native_song_select_ctor_ = reinterpret_cast<decltype(native_song_select_ctor_)>(*ss_ctor);
    }
    if (shutter_create) {
        native_shutter_create_ = reinterpret_cast<decltype(native_shutter_create_)>(*shutter_create);
    }
    if (shutter_with_song) {
        native_shutter_create_with_song_ = reinterpret_cast<decltype(native_shutter_create_with_song_)>(*shutter_with_song);
    }
    if (retain) {
        native_ref_retain_ = reinterpret_cast<decltype(native_ref_retain_)>(*retain);
    }
    if (tex_get && tex_remove_unused) {
        native_director_get_texture_cache_ =
            reinterpret_cast<decltype(native_director_get_texture_cache_)>(*tex_get);
        native_texture_cache_remove_unused_ =
            reinterpret_cast<decltype(native_texture_cache_remove_unused_)>(*tex_remove_unused);
    }
    if (dir_inst) native_director_get_instance_ = reinterpret_cast<decltype(native_director_get_instance_)>(*dir_inst);
    if (!op_new || !ctor || !autorelease || !release || !dir_inst || !dir_push || !dir_replace) {
        if (logger_) {
            logger_->log(ARK_LOG_WARN, "SceneLifecycle",
                         "Custom scene factory signature verification incomplete; falling back to host-scoped roots");
        }
        return false;
    }

    native_op_new_ = reinterpret_cast<decltype(native_op_new_)>(*op_new);
    native_scene_ctor_ = reinterpret_cast<decltype(native_scene_ctor_)>(*ctor);
    native_ref_autorelease_ = reinterpret_cast<decltype(native_ref_autorelease_)>(*autorelease);
    native_ref_release_ = reinterpret_cast<decltype(native_ref_release_)>(*release);
    native_director_push_scene_ = reinterpret_cast<decltype(native_director_push_scene_)>(*dir_push);
    native_director_replace_scene_ = reinterpret_cast<decltype(native_director_replace_scene_)>(*dir_replace);
    {
        std::lock_guard lock(state_->mutex);
        state_->director_get_instance = native_director_get_instance_;
        state_->shutter_create = native_shutter_create_;
        state_->ref_retain = native_ref_retain_;
        state_->ref_release = native_ref_release_;
        state_->bindings.set_from_image(image);
    }
    (void)install_replace_scene_hook();
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SceneLifecycle",
                     "Bound native cocos2d::Scene factory & Director push/pop/replace adapter" +
                     std::string(native_shutter_create_ ? " (+TransitionShutter)" : "") +
                     std::string(native_shutter_create_with_song_ ? " (+SongBanner)" : "") +
                     std::string(native_main_menu_ctor_ ? " (+MainMenu)" : "") +
                     std::string(native_song_select_ctor_ ? " (+SongSelect)" : ""));
    }
    return true;
}

bool SceneLifecycleService::has_native_scene_factory() const noexcept {
    return native_op_new_ != nullptr && native_scene_ctor_ != nullptr &&
           native_ref_autorelease_ != nullptr && native_ref_release_ != nullptr &&
           native_director_get_instance_ != nullptr &&
           native_director_push_scene_ != nullptr && native_director_replace_scene_ != nullptr;
}

void* SceneLifecycleService::wrap_with_shutter(void* scene_ptr, int32_t shutter_style) const noexcept {
    if (!scene_ptr || !native_shutter_create_) return scene_ptr;
    void* wrapped = native_shutter_create_(scene_ptr, shutter_style);
    return wrapped ? wrapped : scene_ptr;
}

void SceneLifecycleService::invoke_director_replace_raw(void* director, void* scene_ptr) const {
    if (!director || !scene_ptr || !native_director_replace_scene_) return;
    struct BypassGuard {
        bool prev;
        BypassGuard() : prev(replace_scene_bypass_flag()) { replace_scene_bypass_flag() = true; }
        ~BypassGuard() { replace_scene_bypass_flag() = prev; }
    } guard;
    ReplaceSceneFn orig = nullptr;
    {
        std::lock_guard lock(state_->mutex);
        orig = core::load_chained_next_slot<ReplaceSceneFn>(state_->next_replace_scene);
        if (!orig) orig = state_->fallback_replace_scene;
    }
    if (orig) orig(director, scene_ptr);
    else native_director_replace_scene_(director, scene_ptr);
}

ArkNodeHandle SceneLifecycleService::create_custom_scene_detached(std::string_view scene_id,
                                                                  void** out_native_scene,
                                                                  std::string* out_error) {
    if (out_native_scene) *out_native_scene = nullptr;
    if (scene_id.empty()) {
        if (out_error) *out_error = "empty scene_id";
        return kInvalidNodeHandle;
    }

    void* scene_ptr = nullptr;
    if (has_native_scene_factory()) {
        const auto& b = bindings_.get();
        const size_t alloc_sz = b.director.scene_alloc_size;
        void* mem = native_op_new_(alloc_sz);
        if (!mem) {
            if (out_error) *out_error = "failed to allocate cocos2d::Scene";
            return kInvalidNodeHandle;
        }
        std::memset(mem, 0, alloc_sz);
        native_scene_ctor_(mem);

        void** vptr = nullptr;
        std::memcpy(&vptr, mem, sizeof(vptr));
        bool init_ok = false;
        if (vptr && vptr[b.director.scene_init_slot]) {
            init_ok = reinterpret_cast<InitFn>(vptr[b.director.scene_init_slot])(mem);
        }
        if (!init_ok) {
            native_ref_release_(mem);
            if (out_error) *out_error = "cocos2d::Scene::init returned false";
            return kInvalidNodeHandle;
        }
        native_ref_autorelease_(mem);
        scene_ptr = mem;

        const ArkNodeHandle root = bridge_.register_scene_root(scene_ptr, scene_id);
        {
            std::lock_guard lock(state_->mutex);
            state_->active_roots.insert_or_assign(
                scene_ptr, SceneLifecycleState::SceneRoot{root, true, true, std::string(scene_id), 0});
            state_->custom_scenes.insert_or_assign(
                scene_ptr, SceneLifecycleState::CustomSceneRecord{root, std::string(scene_id)});
            state_->has_custom_scenes.store(true, std::memory_order_release);
        }
        if (out_native_scene) *out_native_scene = scene_ptr;
        return root;
    }

    // Host / synthetic fallback
    const uint64_t seq = next_synthetic_scene_id_++;
    scene_ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4B530000ull + (seq << 8)));
    const ArkNodeHandle root = bridge_.register_scene_root(scene_ptr, scene_id);
    {
        std::lock_guard lock(state_->mutex);
        state_->active_roots.insert_or_assign(
            scene_ptr, SceneLifecycleState::SceneRoot{root, true, true, std::string(scene_id), 0});
        state_->custom_scenes.insert_or_assign(
            scene_ptr, SceneLifecycleState::CustomSceneRecord{root, std::string(scene_id)});
    }
    if (out_native_scene) *out_native_scene = scene_ptr;
    return root;
}

ArkNodeHandle SceneLifecycleService::create_and_present_custom_scene(std::string_view scene_id,
                                                                     bool push_mode,
                                                                     void** out_native_scene) {
    CustomScenePresentOptions opts{};
    opts.push_mode = push_mode;
    opts.use_shutter = false;
    opts.shutter_style = 0;
    return create_and_present_custom_scene_ex(scene_id, opts, out_native_scene, nullptr);
}

uint64_t SceneLifecycleService::notify_custom_scene_enter(std::string_view scene_id, ArkNodeHandle root) {
    if (root == kInvalidNodeHandle) return 0;
    const auto gen = enter_root(scene_id, root, true);
    std::function<void(std::string_view, void*, ArkNodeHandle, uint64_t)> pub;
    {
        std::lock_guard lock(state_->mutex);
        pub = state_->custom_scene_enter_publisher;
    }
    if (pub) {
        void* scene_ptr = bridge_.owner_scene_of(root);
        pub(scene_id, scene_ptr, root, gen);
    }
    post_enter(gen);
    return gen;
}

void SceneLifecycleService::set_custom_scene_enter_publisher(
    std::function<void(std::string_view name, void* scene_ptr, ArkNodeHandle root, uint64_t generation)> fn) {
    std::lock_guard lock(state_->mutex);
    state_->custom_scene_enter_publisher = std::move(fn);
}

bool SceneLifecycleService::present_custom_scene_detached(ArkNodeHandle root,
                                                          std::string_view scene_id,
                                                          const CustomScenePresentOptions& opts,
                                                          std::string* out_error) {
    if (root == kInvalidNodeHandle) {
        if (out_error) *out_error = "invalid custom scene root";
        return false;
    }
    if (!opts.allow_during_transition && !replace_scene_bypass_flag() && is_transitioning()) {
        bool caller_owns_custom_lock = false;
        {
            std::lock_guard lock(state_->mutex);
            const auto& fsm = state_->transition_fsm;
            const auto cur = core::current_owner();
            caller_owns_custom_lock = fsm.state.custom_owned && !fsm.active_shutter &&
                                      cur && fsm.custom_owner == cur;
        }
        if (!caller_owns_custom_lock) {
            if (out_error) *out_error = "transition_in_progress";
            return false;
        }
    }
    void* scene_ptr = bridge_.owner_scene_of(root);
    if (!scene_ptr) {
        if (out_error) *out_error = "custom scene root missing native owner";
        return false;
    }
    if (has_native_scene_factory()) {
        void* director = native_director_get_instance_();
        if (!director) {
            if (out_error) *out_error = "cocos2d::Director instance is null";
            return false;
        }
        (void)notify_custom_scene_enter(scene_id, root);
        void* presented = opts.use_shutter ? wrap_with_shutter(scene_ptr, opts.shutter_style) : scene_ptr;
        const bool actually_shuttered = (presented != scene_ptr);
        {
            std::lock_guard lock(state_->mutex);
            auto& fsm = state_->transition_fsm;
            if (actually_shuttered) {
                fsm.state.active = true;
                state_->transition_active.store(true, std::memory_order_release);
                fsm.state.phase = NativeTransitionPhase::Closing;
                fsm.state.from_scene = state_->presentation.view.name;
                fsm.state.to_scene = std::string(scene_id);
                fsm.state.shutter_style = opts.shutter_style;
                fsm.state.used_shutter = true;
                fsm.state.redirected = false;
                fsm.state.started_ms = steady_now_ms();
                fsm.state.transition_id = fsm.next_id++;
                fsm.active_shutter = presented;
            }
        }
        if (opts.push_mode) {
            native_director_push_scene_(director, presented);
        } else {
            invoke_director_replace_raw(director, presented);
        }
        if (!actually_shuttered) {
            (void)observe_running(root, true, true);
        }
        return true;
    }

    (void)notify_custom_scene_enter(scene_id, root);
    (void)observe_running(root, true, true);
    return true;
}

ArkNodeHandle SceneLifecycleService::create_and_present_custom_scene_ex(std::string_view scene_id,
                                                                        const CustomScenePresentOptions& opts,
                                                                        void** out_native_scene,
                                                                        std::string* out_error) {
    if (out_native_scene) *out_native_scene = nullptr;
    if (scene_id.empty()) {
        if (out_error) *out_error = "empty scene_id";
        return kInvalidNodeHandle;
    }

    // Single-flight transition guard: prevent overlapping Cocos Director scene transitions.
    if (!opts.allow_during_transition && is_transitioning()) {
        bool caller_owns_custom_lock = false;
        {
            std::lock_guard lock(state_->mutex);
            const auto& fsm = state_->transition_fsm;
            const auto cur = core::current_owner();
            caller_owns_custom_lock = fsm.state.custom_owned && !fsm.active_shutter &&
                                      cur && fsm.custom_owner == cur;
        }
        if (!caller_owns_custom_lock) {
            if (out_error) *out_error = "transition_in_progress";
            return kInvalidNodeHandle;
        }
    }

    void* scene_ptr = nullptr;
    const ArkNodeHandle root = create_custom_scene_detached(scene_id, &scene_ptr, out_error);
    if (root == kInvalidNodeHandle || !scene_ptr) return kInvalidNodeHandle;
    if (!present_custom_scene_detached(root, scene_id, opts, out_error)) {
        (void)dismiss_custom_scene(root, false);
        return kInvalidNodeHandle;
    }
    if (out_native_scene) *out_native_scene = scene_ptr;
    return root;
}

bool SceneLifecycleService::dismiss_custom_scene(ArkNodeHandle root, bool was_pushed) {
    if (root == kInvalidNodeHandle) return false;
    void* scene_ptr = bridge_.owner_scene_of(root);
    if (!scene_ptr) return false;

    tweens_.cancel_for_scene(scene_ptr);
    std::vector<SceneExitListener> exit_cbs;
    {
        std::lock_guard lock(state_->mutex);
        state_->active_roots.erase(scene_ptr);
        state_->custom_scenes.erase(scene_ptr);
        state_->has_custom_scenes.store(!state_->custom_scenes.empty(), std::memory_order_release);
        for (const auto& s : state_->exit_subs) exit_cbs.push_back(s.cb);
    }
    for (const auto& cb : exit_cbs) {
        if (cb) cb("CustomScene", root);
    }
    bridge_.cleanup_scene(scene_ptr, !has_native_scene_factory());

    if (has_native_scene_factory() && was_pushed) {
        void* director = native_director_get_instance_();
        if (director) {
            const bindings::DirectorView dir(director, bindings_.get());
            void** stack_begin = dir.scenes_stack_begin();
            void** stack_end = dir.scenes_stack_end();
            void* running_scene = dir.running_scene();
            void* next_scene = dir.next_scene();

            if (stack_begin && stack_end && (stack_end - stack_begin) >= 2 && *(stack_end - 1) == scene_ptr) {
                void** new_end = stack_end - 1;
                dir.set_scenes_stack_end(new_end);
                if (running_scene == scene_ptr) {
                    dir.set_send_cleanup_to_scene(1);
                    dir.set_next_scene(*(new_end - 1));
                } else if (next_scene == scene_ptr) {
                    dir.set_next_scene(nullptr);
                }
                native_ref_release_(scene_ptr);
            }
        }
    }
    return true;
}

bool SceneLifecycleService::can_return_to_start_scene() const noexcept {
    return native_op_new_ != nullptr &&
           native_start_scene_ctor_ != nullptr &&
           native_director_get_instance_ != nullptr &&
           native_director_replace_scene_ != nullptr;
}

void* SceneLifecycleService::construct_native_scene_object(std::string_view scene_name,
                                                           bool call_init_now,
                                                           std::string* out_error) {
    if (!native_op_new_) {
        if (out_error) *out_error = "operator new unavailable";
        return nullptr;
    }
    const std::string canon = canonical_route_scene_name(scene_name);
    const auto& b = bindings_.get();
    void* mem = nullptr;
    if (canon == "StartScene") {
        if (!native_start_scene_ctor_ || b.director.start_scene_alloc_size < b.director.scene_alloc_size) {
            if (out_error) *out_error = "StartScene factory unavailable";
            return nullptr;
        }
        mem = native_op_new_(b.director.start_scene_alloc_size);
        if (!mem) {
            if (out_error) *out_error = "StartScene allocation failed";
            return nullptr;
        }
        std::memset(mem, 0, b.director.start_scene_alloc_size);
        native_start_scene_ctor_(mem);
    } else if (canon == "MainMenuScene") {
        if (!native_main_menu_ctor_ || b.director.main_menu_scene_alloc_size < b.director.scene_alloc_size) {
            if (out_error) *out_error = "MainMenuScene factory unavailable";
            return nullptr;
        }
        mem = native_op_new_(b.director.main_menu_scene_alloc_size);
        if (!mem) {
            if (out_error) *out_error = "MainMenuScene allocation failed";
            return nullptr;
        }
        std::memset(mem, 0, b.director.main_menu_scene_alloc_size);
        // Verified on 6.15/7.3.1/7.3.1c: MainMenuScene::MainMenuScene(const std::vector<T>&) calls Scene::Scene & Ref::autorelease().
        struct EmptyStdVector { void* begin = nullptr; void* end = nullptr; void* cap = nullptr; } empty_vec{};
        native_main_menu_ctor_(mem, &empty_vec);
    } else if (canon == "SongSelectScene") {
        if (!native_song_select_ctor_ || b.director.song_select_scene_alloc_size < b.director.scene_alloc_size) {
            if (out_error) *out_error = "SongSelectScene factory unavailable";
            return nullptr;
        }
        mem = native_op_new_(b.director.song_select_scene_alloc_size);
        if (!mem) {
            if (out_error) *out_error = "SongSelectScene allocation failed";
            return nullptr;
        }
        std::memset(mem, 0, b.director.song_select_scene_alloc_size);
        // Verified on 6.15/7.3.1/7.3.1c: SongSelectScene::SongSelectScene(nullptr, 0) calls Scene::Scene & Ref::autorelease().
        native_song_select_ctor_(mem, nullptr, 0);
    } else {
        if (out_error) *out_error = "unsupported native scene target: " + std::string(scene_name);
        return nullptr;
    }

    if (call_init_now) {
        void** vptr = nullptr;
        std::memcpy(&vptr, mem, sizeof(vptr));
        bool init_ok = false;
        if (vptr && vptr[b.director.scene_init_slot]) {
            init_ok = reinterpret_cast<InitFn>(vptr[b.director.scene_init_slot])(mem);
        }
        if (!init_ok) {
            if (out_error) *out_error = canon + "::init() returned false";
            return nullptr;
        }
    }
    return mem;
}

bool SceneLifecycleService::return_to_start_scene() {
    std::string err;
    return present_native_scene("StartScene", false, 0, &err);
}

bool SceneLifecycleService::present_native_scene(std::string_view scene_name,
                                                 bool use_shutter,
                                                 int32_t shutter_style,
                                                 std::string* out_error) {
    if (!replace_scene_bypass_flag() && is_transitioning()) {
        bool caller_owns_custom_lock = false;
        {
            std::lock_guard lock(state_->mutex);
            const auto& fsm = state_->transition_fsm;
            const auto cur = core::current_owner();
            caller_owns_custom_lock = fsm.state.custom_owned && !fsm.active_shutter &&
                                      cur && fsm.custom_owner == cur;
        }
        if (!caller_owns_custom_lock) {
            if (out_error) *out_error = "transition_in_progress";
            return false;
        }
    }
    if (!native_director_get_instance_ || !native_director_replace_scene_) {
        if (out_error) *out_error = "Director::replaceScene unavailable";
        return false;
    }
    void* director = native_director_get_instance_();
    if (!director) {
        if (out_error) *out_error = "cocos2d::Director instance is null";
        return false;
    }

    const bool will_shutter = use_shutter && (native_shutter_create_ != nullptr);
    // TransitionShutter calls inScene->init() at its closed-door midpoint; direct replaceScene must call init() immediately.
    void* scene_obj = construct_native_scene_object(scene_name, /*call_init_now=*/!will_shutter, out_error);
    if (!scene_obj) return false;

    void* presented = will_shutter ? wrap_with_shutter(scene_obj, shutter_style) : scene_obj;
    if (will_shutter && presented == scene_obj) {
        // Shutter allocation unexpectedly returned null; initialize directly before presenting.
        void** vptr = nullptr;
        std::memcpy(&vptr, scene_obj, sizeof(vptr));
        const size_t init_slot = bindings_.get().director.scene_init_slot;
        if (vptr && vptr[init_slot]) {
            if (!reinterpret_cast<InitFn>(vptr[init_slot])(scene_obj)) {
                if (out_error) *out_error = "native scene init() returned false";
                return false;
            }
        }
    }

    invoke_director_replace_raw(director, presented);
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SceneLifecycle",
                     "Scheduled Director::replaceScene(" + canonical_route_scene_name(scene_name) +
                     (presented != scene_obj ? ", TransitionShutter)" : ", direct)"));
    }
    return true;
}

bool SceneLifecycleService::purge_texture_cache() {
    if (!native_director_get_instance_ || !native_director_get_texture_cache_ ||
        !native_texture_cache_remove_unused_) {
        return false;
    }
    void* director = native_director_get_instance_();
    if (!director) return false;
    void* tex_cache = native_director_get_texture_cache_(director);
    if (!tex_cache) return false;
    native_texture_cache_remove_unused_(tex_cache);
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SceneLifecycle", "Purged unused Cocos2d-x TextureCache entries");
    }
    return true;
}

ArkNodeHandle SceneLifecycleService::persistent_overlay_root() {
    if (persistent_overlay_root_ != kInvalidNodeHandle && bridge_.is_valid(persistent_overlay_root_)) {
        return persistent_overlay_root_;
    }
    persistent_overlay_root_ = kInvalidNodeHandle;
    persistent_overlay_native_ = nullptr;
    owns_notification_node_ = false;

    if (has_native_scene_factory() && native_ref_retain_) {
        void* director = native_director_get_instance_();
        if (!director) return kInvalidNodeHandle;
        const auto& b = bindings_.get();
        const bindings::DirectorView dir(director, b);
        void* existing = dir.notification_node();
        if (existing) {
            persistent_overlay_native_ = existing;
            persistent_overlay_root_ = bridge_.register_scene_root(existing, "__ark_persistent_overlay");
            owns_notification_node_ = false;
            return persistent_overlay_root_;
        }

        const size_t alloc_sz = b.director.scene_alloc_size;
        void* mem = native_op_new_(alloc_sz);
        if (!mem) return kInvalidNodeHandle;
        std::memset(mem, 0, alloc_sz);
        native_scene_ctor_(mem);

        void** vptr = nullptr;
        std::memcpy(&vptr, mem, sizeof(vptr));
        bool init_ok = false;
        if (vptr && vptr[b.director.scene_init_slot]) {
            init_ok = reinterpret_cast<InitFn>(vptr[b.director.scene_init_slot])(mem);
        }
        if (!init_ok) {
            native_ref_release_(mem);
            return kInvalidNodeHandle;
        }
        // cocos2d::Scene::Scene() initializes _referenceCount = 1 (without autorelease),
        // which is the single owning reference for Director::_notificationNode (released in
        // cleanup_persistent_overlay). Do not retain a second time or mem will leak.
        const size_t enter_slot = b.cocos_node.on_enter_slot;
        if (vptr && vptr[enter_slot]) {
            reinterpret_cast<LifecycleFn>(vptr[enter_slot])(mem);
        }
        dir.set_notification_node(mem);
        persistent_overlay_native_ = mem;
        persistent_overlay_root_ = bridge_.register_scene_root(mem, "__ark_persistent_overlay");
        owns_notification_node_ = true;
        if (logger_) {
            logger_->log(ARK_LOG_INFO, "SceneLifecycle",
                         "Mounted persistent cross-scene Cocos overlay on Director::_notificationNode");
        }
        return persistent_overlay_root_;
    }

    // Host / synthetic fallback
    persistent_overlay_native_ = reinterpret_cast<void*>(static_cast<uintptr_t>(0x4B550001ull));
    persistent_overlay_root_ = bridge_.register_scene_root(persistent_overlay_native_, "__ark_persistent_overlay");
    owns_notification_node_ = false;
    return persistent_overlay_root_;
}

void SceneLifecycleService::cleanup_persistent_overlay() {
    if (!persistent_overlay_native_) return;
    tweens_.cancel_for_scene(persistent_overlay_native_);
    bridge_.cleanup_scene(persistent_overlay_native_, !has_native_scene_factory());
    if (owns_notification_node_ && native_director_get_instance_ && native_ref_release_) {
        if (void* director = native_director_get_instance_()) {
            const auto& b = bindings_.get();
            const bindings::DirectorView dir(director, b);
            if (dir.notification_node() == persistent_overlay_native_) {
                dir.set_notification_node(nullptr);
            }
            void** vptr = nullptr;
            std::memcpy(&vptr, persistent_overlay_native_, sizeof(vptr));
            const size_t exit_slot = b.cocos_node.on_exit_slot;
            if (vptr && vptr[exit_slot]) {
                reinterpret_cast<LifecycleFn>(vptr[exit_slot])(persistent_overlay_native_);
            }
            native_ref_release_(persistent_overlay_native_);
        }
    }
    persistent_overlay_native_ = nullptr;
    persistent_overlay_root_ = kInvalidNodeHandle;
    owns_notification_node_ = false;
}

SceneTransitionCapabilities SceneLifecycleService::transition_capabilities() const {
    SceneTransitionCapabilities caps{};
    caps.custom_scenes = has_native_scene_factory();
    caps.shutter_transition = has_native_scene_factory() && native_shutter_create_ != nullptr;
    caps.song_banner_shutter = has_native_scene_factory() && native_shutter_create_with_song_ != nullptr;
    bool has_shutter_vtable = false;
    {
        std::lock_guard lock(state_->mutex);
        has_shutter_vtable = (state_->shutter_vtable != nullptr);
    }
    caps.return_route_redirect = (replace_scene_hook_handle_ != 0) ||
                                 (has_shutter_vtable && native_ref_retain_ != nullptr && native_ref_release_ != nullptr);
    caps.persistent_overlay = (has_native_scene_factory() && native_ref_retain_ != nullptr);
    caps.native_start_scene = can_return_to_start_scene();
    caps.native_main_menu = native_op_new_ != nullptr && native_main_menu_ctor_ != nullptr &&
                            native_director_get_instance_ != nullptr && native_director_replace_scene_ != nullptr;
    caps.native_song_select = native_op_new_ != nullptr && native_song_select_ctor_ != nullptr &&
                              native_director_get_instance_ != nullptr && native_director_replace_scene_ != nullptr;
    return caps;
}

} // namespace ark::runtime
