#include "hot_reload_internal.hpp"
#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/fs_utf8.hpp"
#include "data/private_native_dcl.hpp"
#include "host/native_extension_lifecycle.hpp"

#include <algorithm>
#include <utility>

#include "mod_discovery/reload_plan.hpp"
#include "wasm_host/wasm_host_port.hpp"

namespace ark::runtime {

core::OwnerToken HotReloadManager::activation_owner(std::string_view id, core::Backend backend) const {
    std::lock_guard lock(mutex_);
    const auto it = activations_.find(std::string(id));
    if (it == activations_.end()) return {};
    const auto& activation = it->second;
    switch (backend) {
        case core::Backend::Package: return activation.package;
        case core::Backend::Native: return activation.native;
        case core::Backend::Lua: return activation.lua;
        case core::Backend::Wasm: return activation.wasm;
    }
    return {};
}

HotReloadManager::Activation& HotReloadManager::begin_activation(const core::ModManifest& mod,
                                                                core::Authority role) {
    Activation* activation_ptr = nullptr;
    bool inserted = false;
    core::OwnerToken package_owner;
    {
        std::lock_guard lock(mutex_);
        auto [it, did_insert] = activations_.try_emplace(mod.id);
        activation_ptr = &it->second;
        inserted = did_insert;
        // A resident native backend keeps the same package and mounts. Only the
        // script children get new credentials on a script-only refresh.
        if (inserted) {
            const auto generation = b_.main_thread ? b_.main_thread->begin_mod_generation(mod.id) : 0;
            package_owner = core::issue_owner(mod, core::Backend::Package, generation, {}, role);
            activation_ptr->package = package_owner;
        }
    }
    if (inserted) {
        core::OwnerScope scope(package_owner);
        mount_mod_assets(mod);
    }
    return *activation_ptr;
}

bool HotReloadManager::start_native(const core::ModManifest& mod, Activation& activation,
                                    std::string& error, bool& needs_opt_in,
                                    CapabilitySnapshot::Registration& registration) {
    namespace fs = std::filesystem;
    core::OwnerToken native_tok;
    {
        std::lock_guard lock(mutex_);
        native_tok = core::issue_owner(mod, core::Backend::Native, 0, activation.package);
        activation.native = native_tok;
    }
    if (!native_tok) return false;
    if (b_.load_native_mod) {
        core::OwnerScope scope(native_tok);
        if (scope.entered() && b_.load_native_mod(mod, error)) return true;
    }
    native_tok->disconnect();
    if (!b_.supports_private_native_dcl || !b_.load_private_dcl_native_mod ||
        !native_tok->drained() || (b_.has_native_instance && b_.has_native_instance(native_tok))) {
        return false;
    }
    std::vector<AmodTrustedPublisher> trusted_pubs_copy;
    bool allow_unbundled_native;
    {
        std::lock_guard lock(mutex_);
        trusted_pubs_copy = trusted_publishers_;
        allow_unbundled_native = allow_unbundled_native_extensions_;
    }
    const fs::path priv_dir = b_.private_files_dir.empty()
                                  ? core::path_from_utf8(effective_base_files_dir())
                                  : core::path_from_utf8(b_.private_files_dir);
    const bool has_att =
        !priv_dir.empty() && data::PrivateNativeDclStore::has_attestation(priv_dir, mod.id);
    if (!allow_unbundled_native) {
        if (has_att) {
            needs_opt_in = true;
            error = "Unbundled signed native extension requires enabling "
                      "'Allow unbundled signed native extensions (High Risk)' and restarting";
        } else if (error.empty()) {
            error = "Unbundled native extension is disabled (opt-in required)";
        }
    } else {
        std::string dcl_err;
        const auto store = hot_reload_detail::build_trust_store(
            trusted_pubs_copy, effective_base_files_dir(), dcl_err);
        if (!store) {
            error = dcl_err;
        } else {
            const auto staged = data::PrivateNativeDclStore::verify_and_stage(
                priv_dir, mod, *store, b_.native_abi, b_.loader_api_version, &dcl_err);
            if (!staged) {
                error = dcl_err;
            } else {
                error.clear();
                registration.reset();
                if (native_tok) native_tok->revoke();
                core::OwnerToken staged_native;
                {
                    std::lock_guard lock(mutex_);
                    staged_native = core::issue_owner(mod, core::Backend::Native, 0, activation.package);
                    activation.native = staged_native;
                }
                core::OwnerScope staged_owner(staged_native);
                return staged_native && b_.load_private_dcl_native_mod(
                    mod, staged->staged_path, staged->sha256, error);
            }
        }
    }
    return false;
}

HotReloadManager::ActivationResult HotReloadManager::execute_activation_plan(
    const std::vector<core::ModManifest>& ordered,
    const std::vector<core::ProvidedDependency>& provided, bool system) {
    ActivationResult result;
    std::unordered_set<std::string> available;
    for (const auto& p : provided) if (p.active) available.insert(p.id);
    for (const auto& mod : ordered) {
        const auto& id = mod.id;
        bool resident = false;
        bool had_cleanup_failure = false;
        {
            std::lock_guard lock(mutex_);
            const auto previous = activations_.find(id);
            resident = previous != activations_.end() && previous->second.native_started;
            had_cleanup_failure = cleanup_failures_.contains(id);
        }
        const bool native = !system && mod.is_native_entry() && !resident;
        std::string error;
        for (const auto& dep : mod.dependencies) {
            if (auto failure = result.failures.find(dep.id); failure != result.failures.end()) {
                error = "Required dependency '" + dep.id + "' did not start (" + failure->second + ")";
                break;
            }
        }
        if (had_cleanup_failure) {
            result.restart.insert(id);
            error = "Previous instance cleanup failed. Restart required";
        }
        if (stopping_ || pending_ || !error.empty()) {
            if (resident && !pending_) stop_instances({id}, false, false);
            result.failures[id] = error.empty() ? "Lifecycle stopping" : error;
            continue;
        }
        if (b_.crash_guard) b_.crash_guard->set_active_loading_mod(id);
        core::CrashBreadcrumb::Scope breadcrumb(id, native ? "boot.load_native" : "boot.load_script");
        NativeExtensionPreflightResult pre{};
        bool ok = true;
        bool needs_opt_in = false;
        try {
            CapabilitySnapshot::Registration registration(native ? b_.published_capabilities.get() : nullptr);
            if (native) {
                pre = evaluate_native_extension_preflight(mod, core::ModManifest::current_c_abi_version(),
                    b_.loader_api_version, b_.module_registry, available);
                if (!pre.ok) { ok = false; error = pre.error; }
            }
            if (ok) {
                auto& a = begin_activation(mod, system && id == kBuiltinModManagerId ?
                    core::Authority::Manager : core::Authority::User);
                {
                    std::lock_guard lock(mutex_);
                    a.stage = InstanceStage::Activating;
                }
                if (native) {
                    ok = start_native(mod, a, error, needs_opt_in, registration);
                    std::lock_guard lock(mutex_);
                    a.native_started = ok;
                    if (ok) {
                        active_native_mods_.insert_or_assign(id, mod);
                    }
                }
                if (ok) ok = native || resident ? load_script_entries(mod, error) : load_script_provider(mod, error);
                if (ok && native) {
                    auto node = make_native_extension_capability_node(mod, pre, pre.state);
                    registration.attach(node);
                    if (!node.active_capabilities.empty() || mod.manifest_version >= 3 ||
                        !mod.required_binding_keys.empty()) record_provider(std::move(node));
                }
                if (ok) {
                    std::lock_guard lock(mutex_);
                    a.stage = InstanceStage::Ready;
                }
            }
        } catch (const std::exception& e) {
            ok = false;
            error = e.what();
        } catch (...) {
            ok = false;
            error = "Backend threw during activation";
        }
        if (b_.crash_guard) b_.crash_guard->clear_active_loading_mod();
        if (ok) {
            result.started.push_back(id);
            available.insert(id);
            continue;
        }
        bool has_activation = false;
        core::OwnerToken failed_native;
        bool was_native_started = false;
        {
            std::lock_guard lock(mutex_);
            if (auto it = activations_.find(id); it != activations_.end()) {
                has_activation = true;
                failed_native = it->second.native;
                was_native_started = it->second.native_started;
            }
        }
        if (has_activation) {
            if (failed_native && !was_native_started &&
                (b_.has_native_instance && b_.has_native_instance(failed_native))) {
                std::lock_guard lock(mutex_);
                if (auto it = activations_.find(id); it != activations_.end()) {
                    it->second.native_started = true;
                }
                active_native_mods_.insert_or_assign(id, mod);
            }
            stop_instances({id});
        }
        bool native_resident = false;
        {
            std::lock_guard lock(mutex_);
            native_resident = active_native_mods_.contains(id);
        }
        if (native_resident) {
            error = "Native plugin remains resident (restart required): " + error;
        }
        const bool missing = pre.state == ModuleActivationState::DegradedMissingBindings;
        if (native && b_.published_capabilities) {
            record_provider(make_native_extension_capability_node(mod, pre,
                missing ? pre.state : ModuleActivationState::DegradedHookFailed, error));
        }
        if (needs_opt_in) result.restart.insert(id);
        if (!system && !missing && !needs_opt_in) {
            result.quarantined.insert(id);
            if (b_.crash_guard && !b_.crash_guard->is_quarantined(id)) b_.crash_guard->record_mod_error(id, error, true);
        }
        result.failures[id] = error.empty() ? "Backend refused activation" : error;
    }
    return result;
}

InstanceStage HotReloadManager::activation_stage(std::string_view id) const {
    std::lock_guard lock(mutex_);
    const auto it = activations_.find(std::string(id));
    return it == activations_.end() ? InstanceStage::Stopped : it->second.stage;
}

bool HotReloadManager::stop_instances(const std::vector<std::string>& ids, bool refresh, bool notify) {
    core::OwnerScope host({});
    // Close the whole affected set before invoking any cleanup. Only the
    // lifecycle gate writes this index. A suspended stop owns its old tokens.
    struct StopTarget {
        std::string id;
        bool scripts_only = false;
        core::OwnerToken package;
        core::OwnerToken native;
        core::OwnerToken lua;
        core::OwnerToken wasm;
    };
    std::vector<StopTarget> to_disconnect;
    {
        std::lock_guard lock(mutex_);
        for (const auto& id : ids) {
            auto it = activations_.find(id);
            if (it == activations_.end()) continue;
            auto& a = it->second;
            if (a.stage == InstanceStage::Stopping || a.stage == InstanceStage::Releasing) continue;
            // A resident backend may keep its own mount on a script refresh,
            // but it cannot survive replacing any of its live user providers.
            bool loses_provider = false;
            if (refresh && a.native_started) {
                if (const auto nit = active_native_mods_.find(id); nit != active_native_mods_.end()) {
                    loses_provider = std::ranges::any_of(nit->second.dependencies, [&](const auto& dependency) {
                        return std::ranges::find(ids, dependency.id) != ids.end();
                    });
                }
            }
            a.scripts_only = refresh && a.native_started && !loses_provider;
            if (a.scripts_only && !a.lua && !a.wasm) continue;
            a.notify = notify;
            a.stage = InstanceStage::Stopping;
            stops_.push_back(id);
            to_disconnect.push_back(StopTarget{id, a.scripts_only, a.package, a.native, a.lua, a.wasm});
        }
        pending_ = !stops_.empty();
        if (pending_) {
            for (auto& state : mods_) {
                if (const auto it = activations_.find(state.id); it != activations_.end() &&
                    it->second.stage == InstanceStage::Stopping) {
                    state.loaded = false;
                    state.blocked_stage = "drain";
                }
            }
        }
    }
    for (const auto& t : to_disconnect) {
        if (t.lua) t.lua->invalidate();
        if (t.wasm) t.wasm->invalidate();
        if (!t.scripts_only) {
            if (t.package) t.package->invalidate();
            if (t.native) t.native->invalidate();
        }
    }
    for (const auto& t : to_disconnect) {
        if (!t.scripts_only) {
            withdraw_provider(t.id);
            if (t.package && b_.main_thread) b_.main_thread->end_mod_generation(t.id, t.package->generation);
            if (t.package) t.package->disconnect();
            if (t.native) t.native->disconnect();
        }
        if (t.lua) t.lua->disconnect();
        if (t.wasm) t.wasm->disconnect();
    }
    return drain_stops();
}

bool HotReloadManager::drain_stops() {
    core::OwnerScope host({});
    if (!stops_.empty() && b_.scripts_drained && !b_.scripts_drained()) return false;
    while (!stops_.empty()) {
        const std::string id = stops_.front();
        Activation snap{};
        {
            std::lock_guard lock(mutex_);
            auto it = activations_.find(id);
            if (it == activations_.end()) {
                stops_.pop_front();
                continue;
            }
            auto& a = it->second;
            if (a.stage == InstanceStage::Releasing) return false; // retained for process restart
            if ((a.lua && !a.lua->drained()) || (a.wasm && !a.wasm->drained()) ||
                (!a.scripts_only && ((a.native && !a.native->drained()) || (a.package && !a.package->drained())))) {
                // A consumer may still hold its provider. Never pop another item
                // until the head has returned, even when stopping from its callback.
                for (auto& m : mods_) {
                    if (m.id != id) continue;
                    m.loaded = false;
                    m.last_error = a.native && !a.native->drained()
                        ? "Native call in flight. Restart if it does not return" : "Stopping: callback in flight";
                    if (a.native && !a.native->drained()) m.requires_restart = true;
                }
                return false;
            }
            a.stage = InstanceStage::Releasing;
            snap = a;
        }
        size_t failures = 0;
        auto cleanup = [&](auto&& action) {
            try { action(); } catch (...) { ++failures; }
        };
        bool resident = snap.native_started && !snap.scripts_only;
        if (resident) {
            if (b_.shutdown_native_mod) cleanup([&] { resident = !b_.shutdown_native_mod(id); });
            // An image may stay mapped after every instance has gone. Without
            // explicit proof of that distinction, retain the dependency tail.
            bool has_instance = true;
            if (resident && b_.has_native_instance) {
                cleanup([&] { has_instance = b_.has_native_instance(snap.native); });
            }
            if (resident && (failures || has_instance)) {
                // Untracked native calls or failed shutdown retain the whole
                // dependency tail. Never send a second shutdown notification.
                std::lock_guard lock(mutex_);
                if (const auto count = failures + snap.native->cleanup_failures()) cleanup_failures_[id] += count;
                for (auto& m : mods_) {
                    if (m.id != id) continue;
                    m.loaded = false;
                    m.requires_restart = true;
                    m.last_error = "Native shutdown unconfirmed, dependencies retained until restart";
                }
                return false;
            }
        }
        if (snap.notify) {
            if (b_.module_registry) cleanup([&] { b_.module_registry->notify_mod_unload(id); });
            if (b_.on_mod_unload) cleanup([&] { b_.on_mod_unload(id); });
        }
        auto revoke = [&](const core::OwnerToken& token) {
            if (!token) return;
            token->revoke();
            failures += token->cleanup_failures();
        };
        revoke(snap.lua);
        revoke(snap.wasm);
        if (!snap.scripts_only) {
            revoke(snap.native);
            revoke(snap.package);
        }
        if (snap.lua && b_.script_engine) {
            core::OwnerScope scope(snap.lua);
            cleanup([&] { b_.script_engine->remove_callbacks_for_mod(id); });
        }
        if (snap.wasm && b_.wasm_host) {
            core::OwnerScope scope(snap.wasm);
            cleanup([&] { b_.wasm_host->unload(id); });
        }
        {
            std::lock_guard lock(mutex_);
            if (failures) cleanup_failures_[id] += failures;
            if (!snap.scripts_only) {
                if (!resident) active_native_mods_.erase(id);
                if (auto risk = high_risk_edit_mods_.find(id); risk != high_risk_edit_mods_.end()) {
                    std::erase_if(risk->second, [](const auto& report) { return !report.owner; });
                    if (risk->second.empty()) high_risk_edit_mods_.erase(risk);
                }
            }
            for (auto& m : mods_) {
                if (m.id != id) continue;
                if (!snap.scripts_only) {
                    m.loaded = false;
                    m.blocked_stage = resident ? "restart" : failures ? "cleanup" : "";
                    m.native_active = resident;
                    m.requires_restart = resident;
                }
                if (resident) m.last_error = "Native backend remains resident (restart required)";
                else if (failures) m.last_error = "Instance cleanup failed";
            }
            if (auto it = activations_.find(id); it != activations_.end()) {
                if (snap.scripts_only) {
                    it->second.lua.reset();
                    it->second.wasm.reset();
                    it->second.stage = InstanceStage::Ready;
                    it->second.scripts_only = false;
                } else {
                    it->second.stage = InstanceStage::Stopped;
                    activations_.erase(it);
                }
            }
        }
        if (failures && b_.logger) b_.logger->log(ARK_LOG_ERROR, "HotReload",
            id + " cleanup_failures=" + std::to_string(failures));
        stops_.pop_front();
    }
    pending_ = false;
    return true;
}

void HotReloadManager::poll_retirements() {
    if (!pending_ || (b_.main_thread && !b_.main_thread->is_event_thread())) return;
    LifecycleGate gate(*this, LifecycleOp::Drain);
    if (!gate || !drain_stops() || stopping_) return;
    if (resume_reload_) {
        auto target = std::exchange(resume_reload_, {});
        if (target->empty()) {
            (void)reload_after_mutation();
            return;
        }
        auto plan = prepare_change(*target, scan_users());
        auto resumed = apply_change(plan);
        if (resumed.ok || pending_) return;
        // Replanning needs the old dependency edges. Once it fails (for
        // example a manifest changed during drain), forget the retired IDs.
        std::lock_guard lock(mutex_);
        std::erase_if(mounted_user_mod_ids_, [&](const auto& id) { return !activations_.contains(id); });
        for (auto& mod : mods_) {
            if (std::ranges::find(*target, mod.id) != target->end() && !mod.loaded) mod.last_error = resumed.error;
        }
    }
    if (b_.purge_vfs_cache) b_.purge_vfs_cache();
    SandboxUpdate update{};
    {
        std::lock_guard lock(mutex_);
        update = recompute_all_sandbox_policies_locked();
    }
    publish_sandbox(update);
}

void HotReloadManager::retire_user_tree(const std::vector<std::string>& ids, std::string_view reason) {
    core::OwnerScope host({});
    hot_reload_detail::RunningMods running;
    {
        std::lock_guard lock(mutex_);
        running = hot_reload_detail::snapshot_running(mounted_user_mod_ids_, live_manifests_, active_native_mods_);
    }
    const auto plan = hot_reload_detail::plan_retirement(ids, running);
    const bool done = stop_instances(plan.stop);
    if (done && b_.purge_vfs_cache) b_.purge_vfs_cache();

    SandboxUpdate update{};
    {
        std::lock_guard lock(mutex_);
        for (auto& state : mods_) {
            if (!plan.affected.contains(state.id)) continue;
            state.loaded = false;
            if (state.native_active) state.requires_restart = true;
            if (std::ranges::find(ids, state.id) == ids.end())
                state.last_error = std::string(reason) + (ids.size() == 1 ? ids.front() : "multiple packages");
        }
        for (const auto& id : plan.affected) live_manifests_.erase(id);
        std::erase_if(mounted_user_mod_ids_, [&](const auto& key) { return plan.affected.contains(key); });
        if (done) update = recompute_all_sandbox_policies_locked();
    }
    if (done) publish_sandbox(update);
}

bool HotReloadManager::release_activations() {
    stopping_ = true;
    LifecycleGate gate(*this, LifecycleOp::Drain);
    if (!gate) return false;
    resume_reload_.reset();
    if (b_.main_thread && !b_.main_thread->is_event_thread()) return false;
    // Upgrade a suspended script-only refresh to a full stop. The old head
    // remains first, so an in-flight consumer still pins its providers.
    std::vector<core::OwnerToken> to_invalidate;
    std::vector<std::string> stop;
    {
        std::lock_guard lock(mutex_);
        for (const auto& id : stops_) {
            auto it = activations_.find(id);
            if (it == activations_.end() || !it->second.scripts_only) continue;
            it->second.scripts_only = false;
            if (it->second.package) to_invalidate.push_back(it->second.package);
            if (it->second.native) to_invalidate.push_back(it->second.native);
        }
        // Partially activated consumers precede the successfully published order.
        for (const auto& [id, activation] : activations_) {
            if (activation.stage != InstanceStage::Ready) stop.push_back(id);
        }
        for (const auto* ids : {&mounted_user_mod_ids_, &mounted_system_mod_ids_}) {
            for (auto& id : hot_reload_detail::plan_stop_all(*ids)) {
                if (std::ranges::find(stop, id) == stop.end()) stop.push_back(std::move(id));
            }
        }
        for (const auto& [id, _] : activations_) {
            if (std::ranges::find(stop, id) == stop.end()) stop.push_back(id);
        }
    }
    for (const auto& tok : to_invalidate) tok->invalidate();
    return stop_instances(stop, false, false);
}

} // namespace ark::runtime
