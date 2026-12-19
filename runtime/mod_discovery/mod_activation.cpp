#include "mod_discovery/hot_reload_manager.hpp"

#include <algorithm>
#include <utility>

#include "mod_discovery/reload_plan.hpp"
#include "wasm_host/wasm_host_port.hpp"

namespace ark::runtime {

core::OwnerToken HotReloadManager::activation_owner(std::string_view id, core::Backend backend) const {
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
    auto [it, inserted] = activations_.try_emplace(mod.id);
    auto& activation = it->second;
    // A resident native backend keeps the same package and mounts. Only the
    // script children get new credentials on a script-only refresh.
    if (inserted) {
        const auto generation = b_.main_thread ? b_.main_thread->begin_mod_generation(mod.id) : 0;
        activation.package = core::issue_owner(mod, core::Backend::Package, generation, {}, role);
        core::OwnerScope scope(activation.package);
        mount_mod_assets(mod);
    }
    return activation;
}

void HotReloadManager::teardown_mod_resources(std::string_view id, bool keep_native, bool notify) {
    auto it = activations_.find(std::string(id));
    if (it == activations_.end()) return;
    core::OwnerScope host({});
    Activation retiring;
    if (keep_native) {
        auto& active = it->second;
        if (!active.lua && !active.wasm) return;
        retiring.lua = std::exchange(active.lua, {});
        retiring.wasm = std::exchange(active.wasm, {});
    } else {
        retiring = std::move(it->second);
        activations_.erase(it);
    }
    for (const auto& token : {retiring.lua, retiring.wasm, retiring.native, retiring.package}) {
        if (token) token->invalidate();
    }
    if (retiring.package) {
        withdraw_provider(id);
        if (b_.main_thread) b_.main_thread->end_mod_generation(id, retiring.package->generation);
        // A host report with no backend token belongs to the whole package.
        // Backend reports are retired by their individual revokers below.
        std::lock_guard lock(mutex_);
        if (auto risk = high_risk_edit_mods_.find(std::string(id)); risk != high_risk_edit_mods_.end()) {
            std::erase_if(risk->second, [](const RiskReport& report) { return !report.owner; });
            if (risk->second.empty()) high_risk_edit_mods_.erase(risk);
        }
    }

    // Disconnect callbacks and release dependent resources before destroying
    // their VM or unmounting the package. No service discovery during teardown.
    for (const auto& token : {retiring.lua, retiring.wasm, retiring.native}) {
        if (token) token->revoke();
    }
    if (retiring.lua && b_.script_engine) {
        core::OwnerScope scope(retiring.lua);
        b_.script_engine->remove_callbacks_for_mod(id);
    }
    if (retiring.wasm && b_.wasm_host) {
        core::OwnerScope scope(retiring.wasm);
        b_.wasm_host->unload(id);
    }
    if (retiring.package) retiring.package->revoke();
    if (notify) {
        if (b_.module_registry) b_.module_registry->notify_mod_unload(id);
        if (b_.on_mod_unload) b_.on_mod_unload(id);
    }
}

void HotReloadManager::retire_user_tree(const std::string& id, std::string_view reason) {
    core::OwnerScope host({});
    hot_reload_detail::RunningMods running;
    {
        std::lock_guard lock(mutex_);
        running = hot_reload_detail::snapshot_running(mounted_user_mod_ids_, known_manifests_, active_native_mods_);
    }
    const auto plan = hot_reload_detail::plan_quarantine(id, running);
    for (const auto& retiring : plan.stop) teardown_mod_resources(retiring);
    if (b_.purge_vfs_cache) b_.purge_vfs_cache();

    SandboxUpdate update{};
    {
        std::lock_guard lock(mutex_);
        for (auto& state : mods_) {
            if (!plan.affected.contains(state.id)) continue;
            state.loaded = false;
            if (state.native_active) state.requires_restart = true;
            if (state.id != id) state.last_error = std::string(reason) + id;
        }
        std::erase_if(mounted_user_mod_ids_, [&](const auto& key) { return plan.affected.contains(key); });
        update = recompute_all_sandbox_policies_locked();
    }
    publish_sandbox(update);
}

void HotReloadManager::release_activations() {
    for (const auto* ids : {&mounted_user_mod_ids_, &mounted_system_mod_ids_}) {
        for (auto it = ids->rbegin(); it != ids->rend(); ++it) {
            teardown_mod_resources(*it, false, false);
        }
    }
    // Includes partially started activations not yet in the published order.
    while (!activations_.empty()) {
        const auto id = activations_.begin()->first;
        teardown_mod_resources(id, false, false);
    }
}

} // namespace ark::runtime
