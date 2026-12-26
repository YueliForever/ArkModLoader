#include "host/runtime_host.hpp"

#include <chrono>
#include <exception>
#include <filesystem>
#include <utility>

#include "ark/core/binding_profile.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/trace_marker.hpp"
#include "audio_service/audio_port.hpp"
#include "game/embedded_profile_source.hpp"
#include "game/platform_bindings.hpp"
#include "game/resolved_bindings.hpp"
#include "host/kernel_modules.hpp"
#include "host/registry_port.hpp"
#include "host/runtime_services_port.hpp"
#include "host/vfs_cache_port.hpp"
#include "host/wasm_host_imports.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "lua_projection/lua_projection.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "safety_service/crash_guard.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "script_host/lua_script_host.hpp"
#include "storage_service/mod_storage_port.hpp"
#include "storage_service/settings_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "wasm_host/wasm_host_service.hpp"
#include "ui_service/ui_tree_port.hpp"

namespace ark::runtime {

namespace {

void default_ensure_dir(const std::string& path) {
    if (path.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
}

bool has_safe_mode_vfs_mounts(core::ArkLoader& loader) {
    return loader.vfs().mount_count() > 0;
}

HotReloadConfig hot_reload_paths(const std::string& base, const std::string& mods,
                                 const std::string& profiles, const std::string& private_files) {
    HotReloadConfig cfg;
    cfg.base_files_dir = base;
    cfg.mods_root_dir = mods;
    cfg.profiles_dir = profiles;
    cfg.private_files_dir = private_files;
    cfg.state_file_path = base + "/mods_state.dat";
    return cfg;
}

} // namespace

RuntimeHost::RuntimeHost() = default;

RuntimeHost::~RuntimeHost() {
    destroying_ = true;
    shutdown();
}

RuntimeHost* RuntimeHost::active_instance() noexcept {
    return core::ServiceInstanceSlot<RuntimeHost>::get();
}

RuntimeHostSummary RuntimeHost::start(RuntimeHostConfig config) {
    if (state_ != State::Stopped) return summary();
    try {
        assembly_thread_ = std::this_thread::get_id();
        stop_requested_ = false;
        assembling_ = true;
        state_ = State::Starting;
        hook_admission_ = std::make_shared<core::TrampolineAdmission>();
        core::TrampolineInstallScope hook_scope(hook_admission_);
        auto result = start_impl(std::move(config));
        assembling_ = false;
        if (!stop_requested_) return result;
        if (summary_.error.empty()) summary_.error = "Host stopped during startup";
    } catch (const std::exception& e) {
        summary_.error = std::string("Host startup failed: ") + e.what();
    } catch (...) {
        summary_.error = "Host startup failed";
    }
    assembling_ = false;
    summary_.healthy = false;
    shutdown();
    return summary_;
}

RuntimeHostSummary RuntimeHost::start_impl(RuntimeHostConfig config) {

    core::ScopedTraceSection trace_boot("ark.boot");
    const auto boot_t0 = std::chrono::steady_clock::now();
    auto elapsed_us_since = [](std::chrono::steady_clock::time_point t) -> uint64_t {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t).count());
    };

    summary_ = {};
    runtime_ctx_ = {};
    if (!config.image || !config.hook_backend || !config.storage) {
        summary_.error = "RuntimeHostConfig requires non-null image, hook_backend, and storage";
        shutdown();
        return summary_;
    }

    const bool defer_phase1 = config.defer_phase1_hooks_to_gl_ready;

    const std::string platform = config.platform.empty() ? "unknown" : std::move(config.platform);
    const auto ensure_dir = config.ensure_dir ? std::move(config.ensure_dir) : default_ensure_dir;
    on_gl_ready_platform_cb_ = std::move(config.on_gl_ready_platform);
    first_party_extensions_ = std::move(config.first_party_extensions);
    open_first_party_extension_cb_ = std::move(config.open_first_party_extension);

    const auto mods_root = config.storage->mods_root_dir();
    const std::string cache_dir = config.storage->cache_dir();
    std::string base_files_dir = std::move(config.base_files_dir);
    if (base_files_dir.empty()) {
        base_files_dir = core::path_to_generic_utf8(core::path_from_utf8(mods_root).parent_path());
    }
    const auto profiles_dir = config.profiles_dir.empty()
        ? core::path_to_generic_utf8(core::path_from_utf8(base_files_dir) / "profiles")
        : std::move(config.profiles_dir);
    const auto import_dir = base_files_dir + "/import";
    const std::string staging_root = base_files_dir + "/cache/platform_staging";

    // A restore may have stopped between moving an old directory and publishing its replacement.
    auto reload = hot_reload_paths(base_files_dir, mods_root, profiles_dir, config.private_files_dir);
    if (!HotReloadManager::recover_interrupted_restore(reload, summary_.error)) {
        shutdown();
        return summary_;
    }

    for (const std::string& dir : {
             base_files_dir, profiles_dir, mods_root, import_dir,
             base_files_dir + "/mod_data", base_files_dir + "/logs",
             cache_dir, staging_root, staging_root + "/dropzone",
             base_files_dir + "/ark_asset_store"}) {
        ensure_dir(dir);
        if (stop_requested_) return summary_;
    }

    auto* image = config.image.get();
    logger_raw_ = config.logger.get();

    // 0. CrashGuard boot sentinel + optional platform crash signal handler
    crash_guard_ = std::make_unique<CrashGuard>(cache_dir, logger_raw_);
    const bool safe_mode = crash_guard_->begin_boot().safe_mode;
    if (config.install_crash_signal_handler) {
        config.install_crash_signal_handler(crash_guard_->crash_marker_path());
    }

    bool inline_hooks_ok = false;
    if (!safe_mode) {
        inline_hooks_ok = config.probe_inline_hooks
            ? config.probe_inline_hooks(*config.hook_backend, logger_raw_)
            : config.hook_backend->supports_strategy(core::HookStrategy::InlineCode);
    }
    if (config.native_bridge && logger_raw_) {
        logger_raw_->log(inline_hooks_ok ? ARK_LOG_INFO : ARK_LOG_WARN, "RuntimeHost",
                         inline_hooks_ok
                             ? "x86_64 native bridge detected: inline ARM64 hook probe PASSED; full native hook suite active"
                             : "x86_64 native bridge detected: inline ARM64 hook probe unavailable; VTable/VFS/UI/Lua active");
    }

    // 1. Initialize core ArkLoader, RTTI index & runtime BindingProfile (via injected IProfileSource)
    const core::IProfileSource* profile_source =
        config.profile_source ? config.profile_source : &bindings::arcaea_embedded_profile_source();
    loader_ = std::make_unique<core::ArkLoader>(
        std::move(config.image), std::move(config.hook_backend),
        std::move(config.logger), std::move(config.storage));
    image_raw_ = image;
    loader_->set_base_files_dir(base_files_dir);
    loader_->set_inline_hooking_enabled(inline_hooks_ok);
    loader_->set_safe_mode_code_patching_enabled(safe_mode);
    loader_->set_safe_mode(safe_mode);
    loader_->set_profile_source(profile_source);

    core::ProfileLoadResult profile_res;
    bool healthy = false;
    {
        core::ScopedTraceSection trace_early("ark.boot.early_init");
        const auto t_early = std::chrono::steady_clock::now();
        healthy = loader_->early_init(
            {},
            [&](core::IBinaryImage& image, const core::RttiResolver& rtti) {
                profile_res = core::BindingProfileLoader::load_for_image(
                    image, platform, config.arch, profiles_dir, logger_raw_, &rtti, profile_source,
                    config.bundled_profiles_dir, config.read_bundled_profiles);
                image.set_binding_profile(profile_res.profile);
            },
            bindings::probe_arcaea_core_targets);
        summary_.boot_timings.early_init_us = elapsed_us_since(t_early);
    }
    if (stop_requested_) return summary_;
    const auto& diag = loader_->diagnostics();

    reload.native_abi = config.arch;
    reload.platform = platform;
    reload.supports_private_native_dcl = config.supports_private_native_dcl;
    reload.import_dir = import_dir;
    reload.query_platform_security = std::move(config.query_platform_security);
    if (healthy && config.create_native_plugin_loader) {
        reload.load_native_mod = config.create_native_plugin_loader(*loader_);
    }
    if (healthy && config.create_private_dcl_loader) {
        reload.load_private_dcl_native_mod = config.create_private_dcl_loader(*loader_);
    }

    summary_.healthy = healthy;
    summary_.safe_mode = safe_mode;
    summary_.native_bridge = config.native_bridge;
    summary_.inline_hooks_ok = inline_hooks_ok;
    summary_.build_id = diag.build_id;
    summary_.binding_profile_id = profile_res.profile->profile_id;
    summary_.binding_profile_source = profile_res.profile->source;

    main_thread_ = std::make_shared<MainThreadDispatcher>(
        MainThreadDispatcher::kDefaultMaxQueueSize, logger_raw_);
    loader_->mod_bus().set_dispatch_thread_check([thread = main_thread_.get()] {
        return thread->is_main_thread();
    });
    loader_facets_ = std::make_unique<core::LoaderCoreFacets>(*loader_);
    modules_.bind_core_facets(loader_facets_->bundle());

    runtime_ctx_.image = image_raw_;
    runtime_ctx_.bindings = bindings::ResolvedBindings::from_profile(profile_res.profile.get(), diag.build_id);
    runtime_ctx_.logger = logger_raw_;
    runtime_ctx_.main_thread = main_thread_.get();
    runtime_ctx_.events = &modules_.events();
    runtime_ctx_.summary = &summary_;
    runtime_ctx_.rtti_class_count = diag.total_rtti_classes;
    runtime_ctx_.safe_mode = safe_mode;
    runtime_ctx_.enforce_binding_coverage = config.enforce_binding_coverage;
    runtime_ctx_.defer_phase1_hooks_to_gl_ready = defer_phase1;
    runtime_ctx_.inline_hooks_available = inline_hooks_ok;
    runtime_ctx_.native_bridge = config.native_bridge;
    runtime_ctx_.native_plugins_available =
        static_cast<bool>(reload.load_native_mod) ||
        (reload.supports_private_native_dcl && static_cast<bool>(reload.load_private_dcl_native_mod));
    runtime_ctx_.platform = platform;
    runtime_ctx_.build_id = diag.build_id;
    runtime_ctx_.base_files_dir = std::move(base_files_dir);
    runtime_ctx_.cache_dir = cache_dir;
    runtime_ctx_.staging_root = staging_root;
    runtime_ctx_.create_node_ops = std::move(config.create_node_ops);
    runtime_ctx_.http_transport = std::move(config.http_transport);
    runtime_ctx_.platform_adapters = std::move(config.platform_adapters);
    // Each boot owns a fresh dispatcher. A late notification cannot enter its successor.
    const std::weak_ptr<MainThreadDispatcher> lifetime = main_thread_;
    runtime_ctx_.on_director_frame = [this, lifetime](float dt) {
        if (!lifetime.expired()) handle_director_frame(dt);
    };
    runtime_ctx_.on_gl_ready = [this, lifetime] {
        if (!lifetime.expired()) handle_gl_ready();
    };

    {
        std::lock_guard lock(platform_commands_mutex_);
        active_slot_guard_.bind(this);
    }
    export_shadow_vtable_api();

    // 1.5. Bind runtime-side C-ABI scene/frame event projection to TypedEventBus.
    c_abi_events_.bind(modules_.events(), &loader_->scene_handles());
    loader_->set_native_event_bridge(&c_abi_events_);

    // 2. Register & start all kernel + optional extension modules in topological DAG order.
    if (stop_requested_) return summary_;
    const bool kernel_ok = config.register_kernel_modules
        ? config.register_kernel_modules(modules_, summary_.error)
        : register_default_kernel_modules(modules_, summary_.error);
    if (!kernel_ok || stop_requested_ ||
        (config.register_extensions && !config.register_extensions(modules_, summary_.error)) || stop_requested_) {
        summary_.healthy = false;
        shutdown();
        return summary_;
    }

    const auto mod_summary = modules_.start(runtime_ctx_);
    summary_.modules_initialized = mod_summary.initialized;
    summary_.modules_hooked = mod_summary.hooks_installed;
    summary_.modules_degraded_bindings = mod_summary.skipped_missing_bindings;
    summary_.modules_skipped_safe_mode = mod_summary.skipped_safe_mode;
    summary_.boot_timings.binding_coverage_us = mod_summary.binding_coverage_us;
    summary_.boot_timings.module_init_us = mod_summary.module_init_us;
    summary_.boot_timings.phase0_hooks_us = mod_summary.phase0_hooks_us;
    summary_.boot_timings.phase1_hooks_us = mod_summary.phase1_hooks_us;
    summary_.boot_timings.phase2_hooks_us = mod_summary.phase2_hooks_us;
    summary_.boot_timings.phase0_modules = mod_summary.phase0_modules;
    summary_.boot_timings.phase1_modules = mod_summary.phase1_modules;
    summary_.boot_timings.phase2_modules = mod_summary.phase2_modules;
    summary_.boot_timings.phase0_hooked = mod_summary.phase0_hooked;
    summary_.boot_timings.phase1_hooked = mod_summary.phase1_hooked;
    summary_.boot_timings.phase2_hooked = mod_summary.phase2_hooked;
    summary_.boot_timings.phase1_deferred_to_gl_ready = defer_phase1;
    summary_.boot_timings.phase1_hooks_completed = !modules_.has_pending_deferred_hooks();
    if (!mod_summary.ok || stop_requested_) {
        summary_.healthy = false;
        summary_.error = mod_summary.error;
        shutdown();
        return summary_;
    }

    BootPorts ports;
    // 3. All providers precede registration. A failed registrar must not
    // leave callbacks installed on an otherwise reusable host.
    try {
        {
            core::ScopedTraceSection trace_lua("ark.boot.script_host");
            const auto t_lua = std::chrono::steady_clock::now();
            wire_script_and_hot_reload(ports, std::move(reload), config.auto_provision_builtin_manager);
            summary_.boot_timings.script_host_us = elapsed_us_since(t_lua);
        }

        if (stop_requested_) return summary_;
        // 4. Finalize runtime readiness before loading extensions.
        core::ScopedTraceSection trace_ready("ark.boot.runtime_ready");
        const auto t_ready = std::chrono::steady_clock::now();
        modules_.notify_runtime_ready(runtime_ctx_, [this] { shutdown(); });
        summary_.boot_timings.runtime_ready_us = elapsed_us_since(t_ready);
    } catch (const std::exception& e) {
        summary_.healthy = false;
        summary_.error = std::string("Host assembly failed: ") + e.what();
        shutdown();
        return summary_;
    } catch (...) {
        summary_.healthy = false;
        summary_.error = "Host assembly failed";
        shutdown();
        return summary_;
    }

    if (stop_requested_) return summary_;
    // 4.5. Publish platform facts before loading bundled standalone C-ABI extensions.
    {
        core::ScopedTraceSection trace_ext("ark.boot.extensions");
        const auto t_ext = std::chrono::steady_clock::now();
        submit_host_capabilities(ports.isolation && ports.isolation->inline_hooks_installed());
        load_first_party_extensions();
        if (stop_requested_) {
            shutdown();
            return summary_;
        }
        // When a safe-mode-required extension mounts VFS assets in Safe Mode (e.g. --no-assets APK),
        // FMOD still requires loadBGM / preloadSFXInternal VFS redirection to read audio from
        // external storage; disabling those hooks in Safe Mode triggers an FMOD crash boot loop.
        if (safe_mode && loader_ && loader_->hook_backend() && has_safe_mode_vfs_mounts(*loader_)) {
            const bool essential_inline_ok = config.probe_inline_hooks
                ? config.probe_inline_hooks(*loader_->hook_backend(), logger_raw_)
                : loader_->hook_backend()->supports_strategy(core::HookStrategy::InlineCode);
            loader_->set_safe_mode_essential_inline_hooking_enabled(essential_inline_ok);
            if (essential_inline_ok) {
                if (auto* audio = ports.audio) {
                    (void)audio->install_essential_vfs_redirect_hooks(loader_->hook_registry());
                }
            }
        }
        summary_.boot_timings.extensions_us = elapsed_us_since(t_ext);
    }

    // 5. Load built-in + enabled user mods.
    {
        core::ScopedTraceSection trace_mods("ark.boot.initial_mods");
        const auto t_mods = std::chrono::steady_clock::now();
        summary_.reload = hot_reload()->load_initial_mods();
        if (stop_requested_ || state_ != State::Starting) {
            shutdown();
            return summary_;
        }
        summary_.boot_timings.initial_mods_us = elapsed_us_since(t_mods);
    }
    pre_frame_ch_ = modules_.events().bind_channel<PreFrameEvent>();
    frame_tick_ch_ = modules_.events().bind_channel<FrameTickEvent>();
    post_frame_ch_ = modules_.events().bind_channel<PostFrameEvent>();

    summary_.boot_timings.total_boot_us = elapsed_us_since(boot_t0);
    state_ = State::Running;
    return summary();
}

RuntimeHostSummary RuntimeHost::summary() const {
    auto result = summary_;
    if (const auto graph = modules_.capability_snapshot()->load()) {
        result.capability_graph = *graph;
        for (const auto& module : graph->modules) {
            if (!module.is_active()) result.set_health(module.module_id, false);
        }
    }
    return result;
}

void RuntimeHost::shutdown() {
    if (state_ == State::Stopped) return;
    stop_requested_ = true;
    if (advancing_stop_.test_and_set()) return;
    struct Reset { std::atomic_flag& flag; ~Reset() { flag.clear(); } } reset{advancing_stop_};
    const auto state = state_.load();
    if (state == State::Stopped) return;
    if (!destroying_ && state == State::Starting && std::this_thread::get_id() != assembly_thread_) return;
    if (main_thread_ && !main_thread_->is_event_thread()) {
        // Platform callers can close admission but must not tear down GL resources.
        // During final destruction (~RuntimeHost), fall through so active hooks/modules
        // are torn down before member destructors run.
        main_thread_->stop_accepting();
        if (!destroying_) return;
    }
    if (!destroying_ && (modules_.request_stop_if_transitioning() || assembling_)) return;
    const bool first_stop = state_ != State::Stopping;
    if (first_stop) {
        state_ = State::Stopping;
        summary_.healthy = false;
        {
            std::lock_guard lock(platform_commands_mutex_);
            active_slot_guard_.reset();
        }
        modules_.capability_snapshot()->stop();
    }
    if (main_thread_) main_thread_->stop_accepting();
    if (first_stop) {
        if (loader_) loader_->stop_native_admission();
        if (scripts_) scripts_->stop_dispatch();
        developer_tools_.reset();
    }
    if (platform_calls_) return;
    if (hot_reload() && !hot_reload()->release_activations()) {
        if (loader_ && loader_->native_restart_required())
            summary_.error = "Native shutdown unconfirmed, dependencies retained until restart";
        return;
    }
    if (dispatching_frame_ || (main_thread_ && !main_thread_->workers_drained()) ||
        (lua_host() && !lua_host()->calls_drained()) || (wasm_ && !wasm_->get()->calls_drained())) return;
    // Keep the whole dependency graph alive across callbacks into native code.
    // A stop requested by a callback resumes on the next shutdown pump.
    if (hook_admission_) {
        hook_admission_->close();
        if (!destroying_ && hook_admission_->readers()) return;
        while (destroying_ && hook_admission_->readers()) std::this_thread::yield();
    }
    if (loader_ && !loader_->shutdown_native_mods()) {
        if (loader_->native_restart_required()) {
            summary_.error = "Native backend still resident. Restart required before reactivation";
        }
        return;
    }

    pre_frame_ch_ = {};
    frame_tick_ch_ = {};
    post_frame_ch_ = {};
    runtime_ctx_.effective_sandbox_mode = {};
    // Embedders may also open VMs outside the package manager.
    if (auto* lua = lua_host(); lua && lua->mod_env_count()) lua->reset_vm();
    diagnostics_.reset();
    manager_.reset();
    wasm_.reset();
    if (loader_) {
        loader_->set_native_event_bridge(nullptr);
        (void)loader_->mod_bus().unexport_native_api("ark", "shadow_vtable");
    }
    c_abi_events_.unbind();
    unload_first_party_extensions();
    if (scripts_) scripts_->detach_native_bridge();
    platform_ui_.reset();
    if (shadow_) shadow_->detach();
    if (registry_port_) registry_port_->bind_capability_snapshot({});
    registry_port_ = nullptr;
    modules_.shutdown();
    if (main_thread_) main_thread_->clear();

    scripts_.reset();
    // Keep the stopped loader alive until restart or destruction. Embedders
    // may still query the now-empty ModBus through a previously borrowed reference.
    if (loader_) {
        loader_->shutdown();
        loader_->mod_bus().set_dispatch_thread_check({});
        loader_->set_profile_source(nullptr);
    }
    shadow_.reset();
    modules_.clear();
    loader_facets_.reset();
    if (image_raw_) image_raw_->set_binding_profile(nullptr);
    runtime_ctx_ = {};
    on_gl_ready_platform_cb_ = {};
    crash_guard_.reset();
    main_thread_.reset();
    image_raw_ = nullptr;
    logger_raw_ = nullptr;
    state_ = State::Stopped;
    stop_requested_ = false;
}

void RuntimeHost::export_shadow_vtable_api() {
    static const ArkShadowVTableAPI api{
        .api_version = ARK_SHADOW_VTABLE_API_VERSION,
        .struct_size = sizeof(ArkShadowVTableAPI),
        .hook_instance_vslot = [](const ArkModContext* ctx, uint64_t node, const char* cls,
                                  const char* slot, int32_t priority, ArkVCallCallback callback, void* user) {
            auto* host = active_instance();
            return host && host->shadow_ ? host->shadow_->register_hook(ctx, node, cls, slot, priority, callback, user, false) : 0u;
        },
        .hook_class_vslot = [](const ArkModContext* ctx, uint64_t node, const char* cls,
                               const char* slot, int32_t priority, ArkVCallCallback callback, void* user) {
            auto* host = active_instance();
            return host && host->shadow_ ? host->shadow_->register_hook(ctx, node, cls, slot, priority, callback, user, true) : 0u;
        },
        .unhook = [](const ArkModContext* ctx, uint64_t id) {
            auto* host = active_instance();
            if (!host || !host->main_thread_ || !host->main_thread_->is_main_thread()) return false;
            auto record = host->loader_->contexts().borrow(ctx);
            return record && host->loader_->hook_registry().shadow_vtables().unhook(id, record->owner->resource_key);
        },
        .canonical_vtable_of = [](const void* instance) -> uintptr_t {
            if (!instance) return 0u;
            return reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(instance));
        },
        .hook_instance_vslot_around = [](const ArkModContext* ctx, uint64_t node, const char* cls,
                                         const char* slot, int32_t priority, ArkVCallAroundCallback callback, void* user) {
            auto* host = active_instance();
            return host && host->shadow_ ? host->shadow_->register_hook(ctx, node, cls, slot, priority, nullptr, user, false, callback) : 0u;
        },
        .hook_class_vslot_around = [](const ArkModContext* ctx, uint64_t node, const char* cls,
                                      const char* slot, int32_t priority, ArkVCallAroundCallback callback, void* user) {
            auto* host = active_instance();
            return host && host->shadow_ ? host->shadow_->register_hook(ctx, node, cls, slot, priority, nullptr, user, true, callback) : 0u;
        },
    };
    (void)loader_->mod_bus().export_native_api("ark", "shadow_vtable", api.api_version, &api, api.struct_size);
}

void RuntimeHost::handle_director_frame(float dt) {
    // Serialize the first GL handoff with shutdown on the assembly thread.
    // A worker can outlive boot and leave us in Stopping before the first frame.
    if (advancing_stop_.test_and_set()) return;
    auto dispatcher = (is_started() || state_ == State::Stopping) ? main_thread_ : nullptr;
    if (dispatcher) dispatcher->bind_current_thread_as_main();
    advancing_stop_.clear();
    if (!dispatcher || !dispatcher->is_main_thread() || dispatching_frame_) return;
    if (stop_requested_) {
        shutdown();
        return;
    }
    dispatching_frame_ = true;
    struct Reset {
        RuntimeHost& host;
        ~Reset() {
            host.dispatching_frame_ = false;
            if (host.stop_requested_) host.shutdown();
        }
    } reset{*this};
    if (hot_reload()) hot_reload()->poll_retirements();
    if (stop_requested_) return;
    core::ScopedTraceSection trace_frame("ark.frame");
    const auto frame = detail::Publication::sequence.fetch_add(1, std::memory_order_relaxed);
    pre_frame_ch_.publish(PreFrameEvent{dt, frame});
    if (stop_requested_ || main_thread_ != dispatcher) return;
    {
        core::ScopedTraceSection trace_drain("ark.frame.drain");
        dispatcher->drain();
    }
    if (stop_requested_ || main_thread_ != dispatcher) return;
    frame_tick_ch_.publish(FrameTickEvent{dt, frame});
    if (stop_requested_ || main_thread_ != dispatcher) return;
    post_frame_ch_.publish(PostFrameEvent{dt, frame});
    core::ShadowVTableManager::advance_frame();
}

void RuntimeHost::notify_gl_ready() {
    handle_gl_ready();
}

void RuntimeHost::handle_gl_ready() {
    if (advancing_stop_.test_and_set()) return;
    auto dispatcher = state_ == State::Running ? main_thread_ : nullptr;
    if (dispatcher) dispatcher->bind_current_thread_as_main();
    advancing_stop_.clear();
    if (!dispatcher || !dispatcher->is_main_thread()) return;
    if (stop_requested_) { shutdown(); return; }
    state_ = State::NotifyingGl;
    const auto t0 = std::chrono::steady_clock::now();
    try {
        core::TrampolineInstallScope hook_scope(hook_admission_);
        auto platform = std::move(on_gl_ready_platform_cb_);
        if (platform) platform();
        if (stop_requested_) { shutdown(); return; }
        if (state_ != State::NotifyingGl) return;
        if (loader_) loader_->on_gl_ready();
        modules_.notify_gl_ready(runtime_ctx_, [this] { shutdown(); });
        if (stop_requested_) { shutdown(); return; }
        if (state_ != State::NotifyingGl) return;
        if (auto* lua = lua_host()) lua->dispatch_gl_ready();
        if (stop_requested_) { shutdown(); return; }
        if (state_ != State::NotifyingGl) return;
        state_ = State::GlReady;
        summary_.boot_timings.gl_ready_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
        return;
    } catch (const std::exception& e) {
        summary_.error = std::string("GL readiness failed: ") + e.what();
    } catch (...) {
        summary_.error = "GL readiness failed";
    }
    shutdown();
}

void RuntimeHost::wire_script_and_hot_reload(BootPorts& ports, HotReloadConfig&& config, bool provision_builtin) {
    auto* tree = modules_.service<IUiTreePort>();
    auto* ui = modules_.service<IUiBridgePort>();
    auto* layout = modules_.service<LayoutEngine>();
    auto* isolation = modules_.service<ISandboxIsolationPort>();
    ports = {modules_.service<IAudioPort>(), isolation};
    auto* storage = modules_.service<IModStoragePort>();
    registry_port_ = modules_.service<IRegistryPort>();
    if (registry_port_) registry_port_->bind_capability_snapshot(modules_.capability_snapshot());

    shadow_.emplace(*loader_, *image_raw_, *main_thread_, tree, ui, isolation);
    scripts_.emplace(modules_.services(), *loader_, *image_raw_, logger_raw_, *main_thread_, tree);
    platform_ui_.emplace(modules_.service<PlatformBridgeService>(), ui, layout,
                         modules_.service<SettingsUiInjector>(), modules_.service<I18nThemeService>(),
                         modules_.service<NativeMenuService>(), tree);
    wasm_.emplace(modules_.services(), WasmImportServices{
        .vfs = modules_.service<core::VirtualFileSystem>(),
        .ui = ui,
        .tree = tree,
        .layout = layout,
        .storage = storage,
        .capabilities = runtime_ctx_.published_capabilities,
    }, *main_thread_, isolation, *image_raw_, *crash_guard_);

    auto hrc = std::move(config);
    hrc.vfs = &loader_->vfs();
    hrc.module_registry = &modules_;
    hrc.published_capabilities = modules_.capability_snapshot();
    hrc.main_thread = main_thread_.get();
    hrc.script_engine = lua_host();
    hrc.scripts_drained = [this] {
        // A manager callback may reload another package. Check cross-thread
        // VM use here and let each owner account for its own recursive calls.
        std::unique_lock lock(lua_host()->vm_mutex(), std::try_to_lock);
        return lock.owns_lock();
    };
    hrc.wasm_host = wasm_->get();
    hrc.crash_guard = crash_guard_.get();
    hrc.logger = logger_raw_;
    hrc.host_diagnostics = [this](bool shareable_redacted) -> std::string {
        return diagnostics_ ? diagnostics_->collect_snapshot_json(shareable_redacted) : std::string{};
    };
    configure_manager_callbacks(hrc, *lua_host(), provision_builtin, *loader_, *image_raw_,
                                modules_.service<IVfsCachePort>(), ui, modules_.service<ISettingsPort>(), storage,
                                first_party_extensions_);
    {
        std::lock_guard lock(platform_commands_mutex_);
        manager_.emplace(modules_.services(), modules_.service<IRuntimeServicesRegistryPort>(), std::move(hrc));
    }
    diagnostics_.emplace(modules_.services(), modules_.service<IRuntimeServicesRegistryPort>(), summary_,
                         loader_.get(), modules_, main_thread_.get(), crash_guard_.get(), manager_->weak_manager());
    wasm_->bind_trap_recovery(manager_->weak_manager());
    runtime_ctx_.effective_sandbox_mode = [weak = manager_->weak_manager()] {
        const auto manager = weak.lock();
        return manager ? manager->effective_sandbox_mode() : ARK_SANDBOX_STANDARD;
    };

    if (auto* ipc = modules_.service<IpcBridgeService>()) {
        developer_tools_.emplace(*ipc, *main_thread_, loader_->mod_bus(), manager_->weak_manager(), tree, ui,
                                 diagnostics_ ? &(*diagnostics_) : nullptr);
    }
    register_kernel_lua_projections(modules_, *lua_host());
    modules_.register_lua_bindings(*lua_host(), [this] { shutdown(); });
    scripts_->bind_events(modules_.events(), *wasm_->get(), *crash_guard_, manager_->weak_manager(),
                          [this](ArkSandboxMode mode) { modules_.notify_sandbox_changed(mode); });
}

EscapeHatchResult RuntimeHost::execute_escape_hatch_action(EscapeHatchAction action,
                                                           std::string_view export_dest_path) {
    HotReloadManager* manager;
    {
        std::lock_guard lock(platform_commands_mutex_);
        if (!active_slot_guard_.active() || stop_requested_) return {};
        manager = hot_reload();
        ++platform_calls_;
    }
    struct Release { std::atomic<size_t>& count; ~Release() { --count; } } release{platform_calls_};
    return execute_manager_recovery(action, export_dest_path, crash_guard_.get(), manager, logger_raw_);
}

void RuntimeHost::notify_external_archive_dropped(std::string staged_path) {
    {
        std::lock_guard lock(platform_commands_mutex_);
        if (!active_slot_guard_.active() || !manager_ || stop_requested_) return;
        ++platform_calls_;
    }
    struct Release { std::atomic<size_t>& count; ~Release() { --count; } } release{platform_calls_};
    manager_->archive_dropped(std::move(staged_path));
}

} // namespace ark::runtime
