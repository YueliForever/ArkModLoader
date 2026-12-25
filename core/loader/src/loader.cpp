#include "ark/core/loader.hpp"

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <utility>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/shadow_vtable_manager.hpp"

namespace ark::core {

ArkLoader::ArkLoader(std::unique_ptr<IBinaryImage> image,
                     std::unique_ptr<IHookBackend> hook_backend,
                     std::unique_ptr<ILogger> logger,
                     std::unique_ptr<IStorageProvider> storage)
    : image_(std::move(image)),
      hook_backend_(std::move(hook_backend)),
      logger_(std::move(logger)),
      storage_(std::move(storage)),
      resolver_(*image_),
      vfs_(storage_.get()),
      hook_registry_(image_.get(), hook_backend_.get(), logger_.get()),
      mod_bus_(logger_.get()),
      code_patches_(image_.get(), &hook_registry_) {
    if (storage_) {
        cached_mods_root_ = storage_->mods_root_dir();
        cached_cache_dir_ = storage_->cache_dir();
        if (!cached_mods_root_.empty()) {
            contexts_.set_base_files_dir(
                path_to_generic_utf8(path_from_utf8(cached_mods_root_).parent_path()));
        }
    }
    if (image_) {
        if (const auto relro = image_->relro_section(); relro && relro->valid()) {
            ShadowVTableManager::register_ro_vtable_range(relro->vaddr, relro->vaddr + relro->size);
        }
    }
    host_apis_.export_layered_tables(mod_bus_);
}

ArkLoader::~ArkLoader() {
    shutdown();
}

ArkLoader* ArkLoader::active_instance() noexcept {
    return ServiceInstanceSlot<ArkLoader>::get();
}

void ArkLoader::log_message(ArkLogLevel level, std::string_view tag, std::string_view msg) const {
    if (logger_) {
        logger_->log(level, tag, msg);
    }
}

void ArkLoader::set_base_files_dir(std::string_view dir) {
    contexts_.set_base_files_dir(dir);
}

bool ArkLoader::has_mod_capability_id(const ArkModContext* ctx, std::string_view capability_id) const {
    return contexts_.has_capability_id(ctx, capability_id);
}

const ArkModContext* ArkLoader::issue_test_mod_context(std::string_view mod_id,
                                                       uint32_t capabilities,
                                                       bool first_party_ark_namespace,
                                                       std::vector<std::string> extra_capability_ids) {
    auto rec = contexts_.issue_context(
        mod_id, capabilities, first_party_ark_namespace, std::move(extra_capability_ids), 0);
    return rec ? rec->token : nullptr;
}

bool ArkLoader::track_native_hooks(const OwnerToken& owner, bool raw_detour) {
    if (raw_detour) {
        std::lock_guard lock(native_mods_mutex_);
        auto it = std::ranges::find(native_mods_, owner, &NativeMod::owner);
        if (it != native_mods_.end()) it->raw_detour = true;
    }
    if (owner->track(&hook_registry_, 1000, ResourceThread::MainGl, [this] {
            hook_registry_.unregister_mod(current_owner()->resource_key);
        })) return true;
    hook_registry_.unregister_mod(owner->resource_key);
    return false;
}

void ArkLoader::revoke_mod_context(const ArkModContext* ctx) {
    (void)contexts_.revoke(ctx);
}

bool ArkLoader::initialize_native_mod(const ModManifest& manifest, ArkModInitFn init,
                                      ArkModShutdownFn shutdown, std::string& error) {
    return initialize_native_mod_impl(manifest, init, shutdown, false, error);
}

bool ArkLoader::initialize_first_party_extension(const ModManifest& manifest, ArkModInitFn init,
                                                 ArkModShutdownFn shutdown, std::string& error) {
    if (!manifest.id.starts_with("ark.")) {
        error = "First-party standalone extension ID must start with 'ark.'";
        return false;
    }
    return initialize_native_mod_impl(manifest, init, shutdown, true, error);
}

bool ArkLoader::initialize_native_mod_impl(const ModManifest& manifest, ArkModInitFn init,
                                           ArkModShutdownFn shutdown, bool first_party_ark_namespace,
                                           std::string& error) {
    if (!initialized_.load(std::memory_order_acquire) || !init || !shutdown) {
        error = "Native plugin startup requires an active loader and both entry points";
        return false;
    }
    if (manifest.id.empty()) {
        error = "Native plugin manifest requires a non-empty id";
        return false;
    }
    if (!first_party_ark_namespace && manifest.id == "ark") {
        error = "Third-party native plugin cannot claim reserved 'ark' id";
        return false;
    }

    // Embedders may initialize directly. Production loads already have a
    // backend token issued at package activation, before platform loading.
    auto owner = current_owner();
    if (!owner) owner = issue_owner(manifest, Backend::Native);
    const ArkModContext* ctx_token;
    {
        std::lock_guard lock(native_mods_mutex_);
        if (std::ranges::any_of(native_mods_, [&](const auto& mod) {
            return mod.owner->mod_id == manifest.id;
        })) {
            error = "Native backend already resident";
            return false;
        }
        native_mods_.reserve(native_mods_.size() + 1);
        auto rec = contexts_.issue_context(manifest, first_party_ark_namespace, owner);
        if (!rec) {
            error = "Failed to issue native mod context";
            return false;
        }
        ctx_token = rec->token;
        native_mods_.push_back({owner, ctx_token, shutdown});
    }

    const ArkModMetadata* metadata = nullptr;
    bool started = false;
    bool matches_manifest = false;
    {
        OwnerScope scope(owner);
        CrashBreadcrumb::Scope bc(manifest.id, "native.init");
        try {
            started = scope.entered() && init(ctx_token, &host_apis_.host_api(), &metadata);
            matches_manifest = started && metadata && metadata->id && metadata->version &&
                manifest.id == metadata->id &&
                SemVer::parse(metadata->version) == std::optional{manifest.version} &&
                manifest.capabilities == metadata->capabilities;
        } catch (...) {
            // A broken plugin must still follow the ordinary context revocation path.
            started = false;
        }
    }
    {
        std::lock_guard lock(native_mods_mutex_);
        auto it = std::ranges::find(native_mods_, owner, &NativeMod::owner);
        it->busy = false;
        if (matches_manifest && owner->active()) return true;
        owner->invalidate();
    }
    // An outer package scope can still be borrowing this instance. Its
    // executor resumes the same retirement after releasing that scope.
    (void)stop_native_mod(owner);
    error = matches_manifest ? "Native startup interrupted by stop" :
        started ? "Native plugin metadata disagrees with mod.json" : "ark_mod_init rejected startup";
    return false;
}

bool ArkLoader::shutdown_native_mod(std::string_view mod_id) {
    if (mod_id.empty()) return false;
    OwnerToken target;
    {
        std::lock_guard lock(native_mods_mutex_);
        for (const auto& mod : native_mods_) {
            if (mod.owner->mod_id == mod_id) {
                const auto& caller = current_owner();
                if (caller && caller->instance_id != mod.owner->instance_id) return false;
                target = mod.owner;
                break;
            }
        }
    }
    return target && stop_native_mod(target);
}

bool ArkLoader::stop_native_mod(const OwnerToken& owner) {
    NativeMod target;
    {
        std::lock_guard lock(native_mods_mutex_);
        auto it = std::ranges::find(native_mods_, owner, &NativeMod::owner);
        if (it == native_mods_.end()) return false;
        owner->invalidate();
        if (it->busy) return false;
        it->busy = true;
        target = *it;
    }
    owner->disconnect();
    {
        std::lock_guard lock(native_mods_mutex_);
        auto it = std::ranges::find(native_mods_, owner, &NativeMod::owner);
        if (!owner->drained()) {
            it->busy = false;
            return false;
        }
        target.raw_detour = it->raw_detour;
    }
    // A raw detour bypasses OwnerScope. Removing the source cannot recall
    // an address already fetched by the engine. Never free that instance.
    const char* reason = nullptr;
    if (target.raw_detour && (!hook_backend_ || !hook_backend_->detached_calls_drained())) {
        reason = "untracked native detour";
    } else {
        OwnerScope cleanup(owner);
        CrashBreadcrumb::Scope bc(owner->mod_id, "native.shutdown");
        try { target.shutdown(); } catch (...) { reason = "shutdown threw"; }
        if (!reason) {
            owner->revoke();
            if (owner->cleanup_failures()) reason = "resource cleanup failed";
        }
    }
    if (reason) {
        // Retain the reservation, including the one-shot shutdown claim.
        {
            std::lock_guard lock(native_mods_mutex_);
            std::ranges::find(native_mods_, owner, &NativeMod::owner)->shutdown = nullptr;
        }
        log_message(ARK_LOG_ERROR, "ArkLoader", owner->mod_id + ": " + reason +
                    ", native backend retained; restart required");
        return false;
    }
    revoke_mod_context(target.context_token);
    std::lock_guard lock(native_mods_mutex_);
    native_mods_.erase(std::ranges::find(native_mods_, owner, &NativeMod::owner));
    return true;
}

bool ArkLoader::is_native_mod_active(std::string_view mod_id) const {
    if (mod_id.empty()) return false;
    std::lock_guard lock(native_mods_mutex_);
    for (const auto& mod : native_mods_) {
        if (mod.owner->mod_id == mod_id) return true;
    }
    return false;
}

bool ArkLoader::has_native_instance(const OwnerToken& owner) const {
    std::lock_guard lock(native_mods_mutex_);
    return std::ranges::find(native_mods_, owner, &NativeMod::owner) != native_mods_.end();
}

bool ArkLoader::native_restart_required() const {
    std::lock_guard lock(native_mods_mutex_);
    return std::ranges::any_of(native_mods_, [](const auto& mod) { return !mod.shutdown; });
}

void ArkLoader::stop_native_admission() {
    std::lock_guard lock(native_mods_mutex_);
    contexts_.stop_admission();
}

bool ArkLoader::shutdown_native_mods() {
    std::vector<OwnerToken> owners;
    {
        std::lock_guard lock(native_mods_mutex_);
        owners.reserve(native_mods_.size());
        for (const auto& mod : native_mods_) {
            mod.owner->invalidate();
            owners.push_back(mod.owner);
        }
    }
    bool all_stopped = true;
    for (auto it = owners.rbegin(); it != owners.rend(); ++it) {
        if (!stop_native_mod(*it)) all_stopped = false;
    }
    std::lock_guard lock(native_mods_mutex_);
    return all_stopped && native_mods_.empty() && contexts_.drained();
}

void ArkLoader::set_sandbox_mode(ArkSandboxMode mode) {
    sandbox_mode_.store(mode, std::memory_order_release);
    ArkSandboxChangedEvent ev{mode};
    (void)mod_bus_.publish_binary("ark", ARK_EVENT_TOPIC_SANDBOX_CHANGED,
                                  ARK_EVENT_TAG_SANDBOX_CHANGED, &ev, sizeof(ev));
}

bool ArkLoader::is_scene_handle_valid(ArkSceneHandle handle) const {
    return scene_handles_.is_handle_valid(handle);
}

bool ArkLoader::has_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) const {
    auto rec = contexts_.borrow(ctx);
    if (!rec || patch_key.empty() || !rec->owner->permits(ARK_CAP_NATIVE_HOOK)) {
        return false;
    }
    return code_patches_.has_patch(patch_key);
}

bool ArkLoader::apply_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) {
    auto rec = contexts_.borrow(ctx);
    if (!rec || patch_key.empty() || !rec->owner->permits(ARK_CAP_NATIVE_HOOK)) {
        return false;
    }
    const auto& owner = rec->owner;
    if (!code_patches_.apply_patch(owner->resource_key, patch_key)) return false;
    if (owner->track(&code_patches_, 800, ResourceThread::MainGl, [this] {
            code_patches_.release_for_mod(current_owner()->resource_key);
        })) return true;
    (void)code_patches_.restore_patch(owner->resource_key, patch_key);
    return false;
}

bool ArkLoader::restore_binding_code_patch(const ArkModContext* ctx, std::string_view patch_key) {
    auto rec = contexts_.borrow(ctx);
    if (!rec || patch_key.empty() || !rec->owner->permits(ARK_CAP_NATIVE_HOOK)) {
        return false;
    }
    return code_patches_.restore_patch(rec->owner->resource_key, patch_key);
}

bool ArkLoader::early_init(const std::vector<ModManifest>& discovered_mods,
                           const BindImageProfile& bind_profile,
                           const ProbeGameTargets& probe_targets) {
    if (initialized_.exchange(true)) {
        return diag_.healthy;
    }

    contexts_.resume_admission();
    active_slot_guard_.bind(this);
    ArkModApiExport existing_dispatch{};
    if (!mod_bus_.import_native_api("ark", "dispatch", 1u, &existing_dispatch)) {
        host_apis_.export_layered_tables(mod_bus_);
    }

    cached_build_id_ = image_ ? image_->build_id() : "";
    diag_ = LoaderDiagnostics{};
    diag_.build_id = cached_build_id_;

    log_message(ARK_LOG_INFO, "ArkLoader",
                "Starting early_init for image='" + (image_ ? image_->image_name() : "<none>") +
                    "' build_id=" + cached_build_id_);

    // 1. Runtime RTTI & VTable discovery (zero hardcoded game layout in core)
    diag_.total_rtti_classes = resolver_.build_index();
    if (bind_profile && image_) {
        bind_profile(*image_, resolver_);
    }

    if (probe_targets && image_) {
        const CoreTargetProbeResult probed = probe_targets(*image_, resolver_);
        diag_.special_scene_count = probed.special_scene_count;
        diag_.resolved_p0_targets = probed.resolved_p0_targets;
        diag_.missing_p0_targets = probed.missing_p0_targets;
        for (const auto& missing_name : probed.missing_target_names) {
            log_message(ARK_LOG_WARN, "ArkLoader",
                        "Missing P0 RTTI target (graceful degradation active): " + missing_name);
        }
    }

    diag_.healthy = (diag_.total_rtti_classes > 0 && diag_.missing_p0_targets == 0);

    std::ostringstream oss;
    oss << "RTTI index complete: total_classes=" << diag_.total_rtti_classes
        << " special_scenes=" << diag_.special_scene_count
        << " p0_resolved=" << diag_.resolved_p0_targets << "/"
        << (diag_.resolved_p0_targets + diag_.missing_p0_targets);
    log_message(ARK_LOG_INFO, "ArkLoader", oss.str());

    // 2. Resolve mod dependency graph & Offline Sandbox Guard policy
    if (!discovered_mods.empty()) {
        LoadPlan plan = ModResolver::resolve(discovered_mods);
        if (!plan.ok()) {
            for (const auto& err : plan.errors) {
                log_message(ARK_LOG_ERROR, "ModResolver", err);
            }
        } else {
            if (plan.offline_sandbox_required) {
                set_sandbox_mode(ARK_SANDBOX_OFFLINE);
                log_message(ARK_LOG_INFO, "SandboxGuard",
                            "Gameplay/Chart/Practice/Anomaly mod detected -> Offline Sandbox Guard ACTIVE");
            }
            for (const auto& mod : plan.ordered_mods) {
                if (!mod.asset_root.empty()) {
                    vfs_.mount_directory(mod.id, mod.priority, "", mod.asset_root);
                }
            }
        }
    }

    return diag_.healthy;
}

void ArkLoader::on_gl_ready() {
    log_message(ARK_LOG_INFO, "ArkLoader", "GL / Cocos2d-x runtime ready");
}

void ArkLoader::shutdown() {
    stop_native_admission();
    const bool all_mods_stopped = shutdown_native_mods();
    if (all_mods_stopped) {
        contexts_.clear();
    }
    if (!initialized_.exchange(false)) return;
    code_patches_.restore_all();
    hook_registry_.shutdown_all();
    mod_bus_.clear();
    vfs_.clear();
    scene_handles_.clear();
    active_slot_guard_.reset();
    log_message(ARK_LOG_INFO, "ArkLoader",
                all_mods_stopped
                    ? "Shutdown complete"
                    : "Shutdown complete (retained undrained native module context; core patches and resources restored)");
}

} // namespace ark::core
