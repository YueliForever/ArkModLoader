#include "hot_reload_internal.hpp"
#include "mod_discovery/reload_plan.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>
#include <utility>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "data/private_native_dcl.hpp"
#include "host/native_extension_lifecycle.hpp"
#include "wasm_host/wasm_host_port.hpp"

namespace ark::runtime {

namespace fs = std::filesystem;

namespace hot_reload_detail {

uint64_t next_archive_stage_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

bool is_strictly_inside_root(const fs::path& target_canon, const fs::path& root_canon) {
    const std::string root_str = core::path_to_generic_utf8(root_canon);
    const std::string target_str = core::path_to_generic_utf8(target_canon);
    return !root_str.empty() &&
           target_str.size() > root_str.size() + 1 &&
           target_str.compare(0, root_str.size(), root_str) == 0 &&
           target_str[root_str.size()] == '/';
}

void prune_empty_ancestors(fs::path dir, const fs::path& root_canon) {
    std::error_code ec;
    while (!dir.empty()) {
        const fs::path canon = fs::weakly_canonical(dir, ec);
        if (ec || !is_strictly_inside_root(canon, root_canon)) break;
        if (!fs::is_directory(canon, ec) || !fs::is_empty(canon, ec)) break;
        fs::remove(canon, ec);
        if (ec) break;
        dir = dir.parent_path();
    }
}

bool paths_refer_to_same_dir(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec_a;
    std::error_code ec_b;
    const fs::path ca = fs::weakly_canonical(a, ec_a);
    const fs::path cb = fs::weakly_canonical(b, ec_b);
    if (!ec_a && !ec_b) return ca == cb;
    return a.lexically_normal() == b.lexically_normal();
}

using PersistenceResult = core::Result<std::monostate>;

PersistenceResult io_failure(std::string message) {
    return PersistenceResult::failure({core::ErrorCode::IoError, std::move(message)});
}

std::string format_utc_stamp_compact() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
#ifdef _WIN32
    gmtime_s(&tm_utc, &t);
#else
    gmtime_r(&t, &tm_utc);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y%m%d_%H%M%S");
    return oss.str();
}

std::string format_utc_iso8601() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
#ifdef _WIN32
    gmtime_s(&tm_utc, &t);
#else
    gmtime_r(&t, &tm_utc);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

} // namespace hot_reload_detail

using namespace hot_reload_detail;

namespace {

std::vector<core::ProvidedDependency> host_dependencies(const HotReloadConfig& config) {
    std::vector<core::ProvidedDependency> provided_deps;
    std::unordered_set<std::string> provided_ids;
    if (config.query_host_dependencies) {
        for (auto& hd : config.query_host_dependencies()) {
            if (!hd.id.empty() && provided_ids.insert(hd.id).second) {
                provided_deps.push_back(std::move(hd));
            }
        }
    } else if (const auto view = config.published_capabilities ? config.published_capabilities->load() : nullptr) {
        for (const auto& node : view->modules) {
            if (node.user_mod || node.module_id.empty() || !provided_ids.insert(node.module_id).second) continue;
            core::ProvidedDependency dep{};
            dep.id = node.module_id;
            dep.version = config.loader_api_version;
            dep.active = node.is_active();
            dep.unavailable_reason = node.reason.empty() && !dep.active
                ? std::string(module_activation_state_name(node.state))
                : node.reason;
            provided_deps.push_back(std::move(dep));
        }
    }
    return provided_deps;
}

fs::file_time_type newest_mod_mtime(const fs::path& mod_dir) {
    std::error_code ec;
    fs::file_time_type best = fs::file_time_type::min();
    auto consider = [&](const fs::path& p) {
        std::error_code tec;
        const auto t = fs::last_write_time(p, tec);
        if (!tec && t > best) best = t;
    };
    consider(mod_dir);
    consider(mod_dir / "mod.json");
    size_t visited = 0;
    for (auto it = fs::recursive_directory_iterator(
             mod_dir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator() && visited < 256u;
         it.increment(ec)) {
        std::error_code e_ec;
        if (it->is_symlink(e_ec)) continue;
        consider(it->path());
        ++visited;
    }
    return best;
}

} // namespace

HotReloadManager::HotReloadManager(HotReloadConfig config)
    : b_(std::move(config)), trusted_publishers_(b_.trusted_publishers) {
    if (!b_.published_capabilities && b_.module_registry) {
        b_.published_capabilities = b_.module_registry->capability_snapshot();
    }
    b_.base_files_dir = effective_base_files_dir();
    std::string error;
    if (!recover_interrupted_restore(b_, error)) {
        restore_recovery_pending_ = true;
        if (b_.logger) b_.logger->log(ARK_LOG_ERROR, "HotReload", error);
        return;
    }
    {
        std::lock_guard lock(mutex_);
        load_toggle_overrides_locked();
    }
    (void)recover_interrupted_installs_gated();
}

const char* HotReloadManager::busy_message(LifecycleOp op) noexcept {
    switch (op) {
        case LifecycleOp::Reload: return "A mod reload is already in progress";
        case LifecycleOp::Install: return "Another mod installation is already in progress";
        case LifecycleOp::Delete: return "A mod deletion is already in progress";
        case LifecycleOp::Restore: return "A backup restore is already in progress";
        case LifecycleOp::Export: return "A backup export is already in progress";
        case LifecycleOp::Toggle: return "A mod state update is already in progress";
        case LifecycleOp::Quarantine: return "A mod quarantine is already in progress";
        default: return "Another mod operation is already in progress";
    }
}

HotReloadManager::LifecycleGate::LifecycleGate(const HotReloadManager& owner, LifecycleOp op,
                                               std::string* busy_error) {
    std::lock_guard lock(owner.mutex_);
    if (owner.active_op_ != LifecycleOp::None) {
        if (busy_error) *busy_error = busy_message(owner.active_op_);
        return;
    }
    if (op != LifecycleOp::Drain && (owner.stopping_ || owner.pending_ ||
        (owner.b_.main_thread && !owner.b_.main_thread->is_event_thread() && op != LifecycleOp::Export))) {
        if (busy_error) *busy_error = owner.stopping_ ? "Host stopping" : "Lifecycle pending on main thread";
        return;
    }
    owner.active_op_ = op;
    owner_ = &owner;
}

HotReloadManager::LifecycleGate::~LifecycleGate() {
    if (!owner_) return;
    std::lock_guard lock(owner_->mutex_);
    owner_->active_op_ = LifecycleOp::None;
}

void HotReloadManager::set_sandbox_changed_callback(SandboxChangedCallback cb) {
    std::optional<ArkSandboxMode> current;
    {
        std::lock_guard lock(mutex_);
        sandbox_cb_ = cb;
        if (sandbox_initialized_) current = sandbox_mode_;
    }
    if (current && cb) cb(*current);
}

HotReloadManager::SandboxUpdate HotReloadManager::set_sandbox_locked(ArkSandboxMode mode) {
    if (sandbox_initialized_ && sandbox_mode_ == mode) return {mode, {}, false};
    sandbox_initialized_ = true;
    sandbox_mode_ = mode;
    return {mode, sandbox_cb_, true};
}

void HotReloadManager::publish_sandbox(const SandboxUpdate& update) {
    if (!update.changed) return;
    if (b_.script_engine) b_.script_engine->set_sandbox_mode(update.mode);
    if (update.callback) update.callback(update.mode);
}

bool HotReloadManager::is_safe_mod_folder_name(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96) return false;
    if (id == "." || id == ".." || id.find("..") != std::string_view::npos) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

std::string HotReloadManager::derive_mod_dir(const core::ModManifest& m) {
    if (!m.mod_directory.empty()) return m.mod_directory;
    if (!m.entry_script.empty()) {
        return core::path_to_generic_utf8(core::path_from_utf8(m.entry_script).parent_path());
    }
    if (!m.native_entry.empty()) {
        return core::path_to_generic_utf8(core::path_from_utf8(m.native_entry).parent_path());
    }
    if (!m.asset_root.empty()) {
        fs::path p = core::path_from_utf8(m.asset_root);
        if (fs::exists(p / "mod.json")) return core::path_to_generic_utf8(p);
        return core::path_to_generic_utf8(p.parent_path());
    }
    return {};
}


ReloadSummary HotReloadManager::load_initial_mods() {
    if (restore_recovery_pending_) return {.requires_restart = true};
    if (b_.crash_guard && b_.crash_guard->consume_disable_recent_mod_request()) {
        std::string disabled_id;
        std::string err;
        if (disable_most_recent_mod(&disabled_id, &err)) {
            if (b_.logger) {
                b_.logger->log(ARK_LOG_WARN, "HotReload",
                               "Startup escape hatch disabled most recently modified mod: " + disabled_id);
            }
        } else if (b_.logger) {
            b_.logger->log(ARK_LOG_WARN, "HotReload",
                           "Startup escape hatch requested disabling recent mod, but none disabled: " + err);
        }
    }
    std::string busy_err;
    LifecycleGate gate(*this, LifecycleOp::Reload, &busy_err);
    if (!gate) {
        if (b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload", "Skipped load_initial_mods: " + busy_err);
        return {.safe_mode = in_safe_mode(), .effective_sandbox = effective_sandbox_mode(), .busy = true};
    }
    return reload_internal(true, true);
}

ReloadSummary HotReloadManager::reload_after_mutation() {
    if (restore_recovery_pending_) return {.requires_restart = true};
    // Re-entrancy safe: keeps protected system mods (like ark.mod_manager) live!
    bool need_sys = false;
    {
        std::lock_guard lock(mutex_);
        need_sys = !system_mods_loaded_;
    }
    return reload_internal(need_sys);
}

ReloadSummary HotReloadManager::reload_all_mods() {
    if (restore_recovery_pending_) return {.requires_restart = true};
    std::string busy_err;
    LifecycleGate gate(*this, LifecycleOp::Reload, &busy_err);
    if (!gate) {
        if (b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload", "Skipped reload_all_mods: " + busy_err);
        return {.safe_mode = in_safe_mode(), .effective_sandbox = effective_sandbox_mode(), .busy = true};
    }
    return reload_after_mutation();
}

HotReloadManager::~HotReloadManager() {
    if (!activations_.empty()) release_activations();
    for (const auto& [id, token] : providers_) b_.published_capabilities->withdraw(id, token);
}

void HotReloadManager::withdraw_provider(std::string_view id) {
    if (auto owner = providers_.extract(std::string(id))) {
        b_.published_capabilities->withdraw(id, owner.mapped());
    }
}

void HotReloadManager::record_provider(ModuleCapabilityStatus node) {
    if (!b_.published_capabilities) return;
    node.user_mod = true;
    const auto id = node.module_id;
    if (const auto token = b_.published_capabilities->submit_external(std::move(node))) {
        providers_.insert_or_assign(id, token);
    }
}

bool HotReloadManager::load_script_provider(const core::ModManifest& mod, std::string& error) {
    if (!load_script_entries(mod, error)) return false;
    if (!mod.provided_capabilities.empty() && (!mod.has_lua_entry() || b_.script_engine) &&
        (mod.has_lua_entry() || !mod.wasm_entry.empty())) {
        const auto bindings = b_.module_registry ? b_.module_registry->evaluate_binding_keys(mod.required_binding_keys)
                                                 : ModuleRegistry::BindingKeyCheckResult{};
        NativeExtensionPreflightResult pre{};
        pre.required_bindings_total = bindings.total;
        pre.required_bindings_satisfied = bindings.satisfied;
        pre.missing_bindings = bindings.missing;
        if (!bindings.ok()) pre.error = "Missing required game bindings";
        record_provider(make_native_extension_capability_node(mod, pre, bindings.ok()
            ? ModuleActivationState::Active : ModuleActivationState::DegradedMissingBindings));
    }
    return true;
}

ReloadSummary HotReloadManager::reload_internal(bool include_protected_system_mods, bool native_startup) {
    core::OwnerScope host({});
    (void)recover_interrupted_installs_gated();
    ReloadSummary summary{};
    std::vector<std::string> prev_user_mounted;
    std::vector<std::string> prev_sys_mounted;
    std::vector<std::string> retained_system;
    std::unordered_map<std::string, bool> overrides_copy;
    std::unordered_map<std::string, uint32_t> consents_copy;
    std::unordered_map<std::string, core::ModManifest> active_native;
    std::unordered_set<std::string> edit_mods_copy;
    std::vector<ModRuntimeState> retained_system_states;
    bool server_is_official = true;

    {
        std::lock_guard lock(mutex_);
        prev_user_mounted = mounted_user_mod_ids_;

        if (include_protected_system_mods) {
            prev_sys_mounted = mounted_system_mod_ids_;

        } else {
            retained_system = mounted_system_mod_ids_;
            for (const auto& state : mods_) {
                if (state.protected_mod) retained_system_states.push_back(state);
            }
        }
        overrides_copy = toggle_overrides_;
        consents_copy = granted_consents_;
        active_native = active_native_mods_;
        server_is_official = server_is_official_;
        if (native_startup) {
            const bool has_native_loader =
                static_cast<bool>(b_.load_native_mod) ||
                (b_.supports_private_native_dcl && static_cast<bool>(b_.load_private_dcl_native_mod));
            native_startup = !native_startup_attempted_ && has_native_loader;
            native_startup_attempted_ = true;
        }
    }

    // A failed provider may have diagnostics but no mount to tear down.
    std::vector<std::string> expired;
    for (const auto& [id, _] : providers_) {
        if (!active_native.contains(id) && std::ranges::find(retained_system, id) == retained_system.end() &&
            std::ranges::find(prev_user_mounted, id) == prev_user_mounted.end() &&
            std::ranges::find(prev_sys_mounted, id) == prev_sys_mounted.end()) expired.push_back(id);
    }
    for (const auto& id : expired) withdraw_provider(id);

    // 1. Clean teardown of previous user mods (and system mods only on cold initial load)
    std::unordered_set<std::string> notified_scripts;
    for (const auto& id : prev_user_mounted) {
        if (active_native.contains(id) && (activation_owner(id, core::Backend::Lua) ||
                                         activation_owner(id, core::Backend::Wasm))) notified_scripts.insert(id);
    }
    const auto stop = plan_stop_all(prev_user_mounted);
    if (!stop_instances(stop, true) || !stop_instances(plan_stop_all(prev_sys_mounted))) {
        resume_reload_ = std::string{};
        summary.busy = true;
        summary.effective_sandbox = effective_sandbox_mode();
        return summary;
    }
    // A native dependent stopped with its provider is no longer a candidate
    // for script-only refresh. Native entry points can only start on boot.
    active_native = active_native_mods_;
    // A package rejected before its next script entry has no new SDK consumer
    // to notify. The previous children were already announced above.
    const auto retire_resident = [&](const std::string& id) {
        stop_instances({id}, false, !notified_scripts.contains(id));
    };
    if (include_protected_system_mods) {
        if (b_.script_engine) {
            b_.script_engine->reset_vm();
        }
    }
    if (b_.script_engine) {
        b_.script_engine->collect_garbage();
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    std::vector<std::string> warnings;
    std::vector<core::ModManifest> scanned_sys;
    if (include_protected_system_mods && b_.embedded_manager) {
        scanned_sys.push_back(*b_.embedded_manager);
    } else if (include_protected_system_mods && !b_.system_mods_root_dir.empty()) {
        if (b_.provision_builtin_manager) b_.provision_builtin_manager(b_.system_mods_root_dir);
        scanned_sys = ModScanner::scan_directory(b_.system_mods_root_dir, &warnings, /*include_disabled=*/true);
    }
    auto scanned_user = ModScanner::scan_directory(b_.mods_root_dir, &warnings, /*include_disabled=*/true);
    std::erase_if(scanned_user, [&](const core::ModManifest& manifest) {
        if (!is_reserved_system_mod_id(manifest.id)) return false;
        warnings.push_back("ReservedIdConflict: " + manifest.id + " at " + manifest.mod_directory);
        return true;
    });
    if (b_.logger) {
        for (const auto& warning : warnings) b_.logger->log(ARK_LOG_WARN, "HotReload", warning);
    }

    // Notify scan-time declarative settings listeners for ALL discovered mods (including disabled ones)
    // so users can pre-configure declarative settings before enabling a mod.
    if (b_.on_mod_discovered) {
        for (const auto& m : scanned_sys) b_.on_mod_discovered(m);
    }

    const bool safe_mode = b_.crash_guard && b_.crash_guard->in_safe_mode();
    summary.safe_mode = safe_mode;
    summary.safe_mode_exit_scheduled = b_.crash_guard && b_.crash_guard->safe_mode_exit_scheduled();

    // A user refresh cannot start a newly discovered system script or revive
    // a failed one. Keep the actual protected package versions and diagnostics.
    auto next_states = std::move(retained_system_states);
    summary.loaded = retained_system.size();
    std::vector<std::string> newly_sys_mounted;
    std::vector<std::string> newly_user_mounted;

    // Trusted packages have their own dependency graph, also in safe mode.
    const auto system_plan = core::ModResolver::resolve_partial(scanned_sys, scanned_sys.empty() ? std::vector<core::ProvidedDependency>{} : host_dependencies(b_),
        b_.loader_api_version, core::ModManifest::current_c_abi_version(), server_is_official);
    auto system_result = execute_activation_plan(system_plan.ordered_mods, {}, true);
    newly_sys_mounted = std::move(system_result.started);
    for (const auto& rejected : system_plan.rejected_mods) system_result.failures[rejected.id] = rejected.reason;
    for (const auto& m : scanned_sys) {
        ModRuntimeState st;
        st.id = m.id;
        st.name = m.name.empty() ? m.id : m.name;
        st.version = std::to_string(m.version.major) + "." +
                     std::to_string(m.version.minor) + "." +
                     std::to_string(m.version.patch);
        st.priority = m.priority;
        st.enabled = true;
        st.protected_mod = true;
        st.mod_dir = derive_mod_dir(m);
        st.asset_root = m.asset_root;
        st.entry_script = m.entry_script;
        st.capabilities = m.capabilities;
        evaluate_manifest_gate(m, 0xFFFFFFFFu, true, st);

        st.loaded = std::ranges::find(newly_sys_mounted, m.id) != newly_sys_mounted.end();
        const auto& err = system_result.failures[m.id];
        if (!st.loaded) {
            st.last_error = err;
            if (b_.logger) {
                b_.logger->log(ARK_LOG_ERROR, "HotReload",
                               "Built-in system mod failed (" + m.id + "): " + err);
            }
        } else {
            ++summary.loaded;
        }
        next_states.push_back(std::move(st));
    }
    if (include_protected_system_mods) {
        std::lock_guard lock(mutex_);
        system_mods_loaded_ = true;
    }

    // 4. Process user mods (deduplicated against protected system mod IDs)
    for (const auto& [id, running] : active_native) {
        const auto found = std::find_if(scanned_user.begin(), scanned_user.end(),
                                        [&](const core::ModManifest& mod) { return mod.id == id; });
        if (found == scanned_user.end()) {
            scanned_user.push_back(running);
        } else {
            *found = running;
        }
    }
    std::vector<core::ModManifest> user_candidates;
    std::unordered_map<std::string, core::ModManifest> scanned_manifest_map;
    for (const auto& m : scanned_user) {
        const bool collides_existing = std::any_of(
            next_states.begin(), next_states.end(),
            [&](const ModRuntimeState& s) { return s.id == m.id; });
        if (collides_existing) continue;
        scanned_manifest_map.insert_or_assign(m.id, m);
        if (b_.on_mod_discovered) b_.on_mod_discovered(m);

        ModRuntimeState st;
        st.id = m.id;
        st.name = m.name.empty() ? m.id : m.name;
        st.version = std::to_string(m.version.major) + "." +
                     std::to_string(m.version.minor) + "." +
                     std::to_string(m.version.patch);
        st.priority = m.priority;
        st.protected_mod = false;
        st.mod_dir = derive_mod_dir(m);
        st.asset_root = m.asset_root;
        st.entry_script = m.entry_script;
        st.native_entry = m.effective_native_entry();
        st.capabilities = m.capabilities;
        st.is_native_binary = m.is_native_entry();

        const uint32_t granted_mask =
            consents_copy.contains(m.id) ? consents_copy.at(m.id) : ARK_CAP_NONE;
        evaluate_manifest_gate(m, granted_mask, false, st);

        auto ov_it = overrides_copy.find(m.id);
        st.enabled = (ov_it != overrides_copy.end()) ? ov_it->second : m.default_enabled;

        if (b_.crash_guard) {
            if (auto q = b_.crash_guard->quarantine_info(m.id)) {
                st.quarantined = true;
                st.last_error = q->reason;
                ++summary.quarantined;
            }
        }

        if (active_native.contains(m.id)) {
            st.native_active = true;
            const auto native = activation_owner(m.id, core::Backend::Native);
            st.requires_restart = !native || !native->active() || !st.enabled || st.quarantined ||
                                  st.awaiting_consent || st.incompatible_api;
            if (!st.requires_restart && !safe_mode) {
                st.loaded = true;
                ++summary.loaded;
            }
        } else if (st.is_native_binary) {
            st.requires_restart = st.enabled && !st.quarantined && !st.incompatible_api &&
                                  !st.awaiting_consent && !native_startup;
            if (!b_.load_native_mod &&
                !(b_.supports_private_native_dcl && b_.load_private_dcl_native_mod) &&
                st.last_error.empty()) {
                st.last_error = "Native plugins are unavailable on this host";
            }
        }

        const bool gate_blocked = st.incompatible_api || st.awaiting_consent;
        const bool will_start = st.enabled && !st.quarantined && !gate_blocked &&
                                (!st.is_native_binary || native_startup);
        if (!safe_mode && (st.loaded || will_start)) {
            user_candidates.push_back(m);
        }
        next_states.push_back(std::move(st));
    }

    if (b_.on_mod_deleted) {
        std::vector<std::string> removed;
        {
            std::lock_guard lock(mutex_);
            for (const auto& [id, _] : known_manifests_) {
                if (!scanned_manifest_map.contains(id)) removed.push_back(id);
            }
        }
        for (const auto& id : removed) b_.on_mod_deleted(id);
    }
    for (const auto& [id, _] : active_native) {
        const auto state = std::ranges::find(next_states, id, &ModRuntimeState::id);
        if (safe_mode || state == next_states.end() || state->requires_restart) {
            if (activations_.contains(id)) retire_resident(id);
            else withdraw_provider(id);  // Diagnostics for failed native starts with no activation.
            if (state != next_states.end()) state->requires_restart = true;
        }
    }
    summary.discovered = next_states.size();

    // 5. Resolve user mod dependency order & enforce sandbox mode
    {
        std::lock_guard lock(mutex_);
        for (const auto& [id, _] : high_risk_edit_mods_) edit_mods_copy.insert(id);
    }
    const bool native_needs_offline = std::any_of(active_native.begin(), active_native.end(),
        [&](const auto& mod) {
            return mod.second.requires_offline_sandbox(server_is_official, edit_mods_copy.contains(mod.first));
        });
    ArkSandboxMode eff_sandbox = native_needs_offline ? ARK_SANDBOX_OFFLINE : ARK_SANDBOX_STANDARD;

    if (!safe_mode && !user_candidates.empty()) {
        auto provided_deps = host_dependencies(b_);
        std::unordered_set<std::string> provided_ids;
        for (const auto& dep : provided_deps) provided_ids.insert(dep.id);
        std::unordered_set<std::string> candidate_ids;
        candidate_ids.reserve(user_candidates.size());
        for (const auto& cm : user_candidates) candidate_ids.insert(cm.id);
        for (const auto& st : next_states) {
            if (st.protected_mod || candidate_ids.contains(st.id) || !provided_ids.insert(st.id).second) {
                continue;
            }
            core::ProvidedDependency dep{};
            dep.id = st.id;
            dep.version = core::SemVer::parse(st.version).value_or(core::SemVer{0, 0, 0});
            dep.active = false;
            if (!st.enabled) {
                dep.unavailable_reason = "Disabled";
            } else if (st.quarantined) {
                dep.unavailable_reason = st.last_error.empty() ? "Quarantined" : ("Quarantined: " + st.last_error);
            } else if (!st.last_error.empty()) {
                dep.unavailable_reason = st.last_error;
            } else if (st.requires_restart) {
                dep.unavailable_reason = "Requires restart";
            } else {
                dep.unavailable_reason = "Not active";
            }
            provided_deps.push_back(std::move(dep));
        }

        auto plan = core::ModResolver::resolve_partial(
            user_candidates, provided_deps,
            b_.loader_api_version, core::ModManifest::current_c_abi_version(), server_is_official);

        for (const auto& rej : plan.rejected_mods) {
            if (active_native.contains(rej.id)) retire_resident(rej.id);
            else withdraw_provider(rej.id);
            if (b_.logger) {
                b_.logger->log(ARK_LOG_WARN, "HotReload",
                               "Mod '" + rej.id + "' skipped: " + rej.reason);
            }
            for (auto& st : next_states) {
                if (st.id == rej.id) {
                    if (st.loaded) --summary.loaded;
                    st.loaded = false;
                    if (st.native_active) st.requires_restart = true;
                    st.last_error = rej.reason;
                    break;
                }
            }
        }

        if (plan.offline_sandbox_required) eff_sandbox = ARK_SANDBOX_OFFLINE;
        for (const auto& mod : plan.ordered_mods) {
            if (mod.requires_offline_sandbox(server_is_official, edit_mods_copy.contains(mod.id))) {
                eff_sandbox = ARK_SANDBOX_OFFLINE;
                break;
            }
        }
        SandboxUpdate before_start{};
        {
            std::lock_guard lock(mutex_);
            before_start = set_sandbox_locked(eff_sandbox);
        }
        publish_sandbox(before_start);

        auto outcome = execute_activation_plan(plan.ordered_mods, provided_deps);
        newly_user_mounted = std::move(outcome.started);
        summary.loaded = retained_system.size() + newly_sys_mounted.size() + newly_user_mounted.size();
        summary.quarantined += outcome.quarantined.size();
        for (auto& st : next_states) {
            if (st.protected_mod) continue;
            st.native_active = active_native_mods_.contains(st.id);
            if (auto fail = outcome.failures.find(st.id); fail != outcome.failures.end()) {
                st.loaded = false;
                st.last_error = fail->second;
                st.quarantined = outcome.quarantined.contains(st.id);
                st.requires_restart = st.native_active || outcome.restart.contains(st.id);
            } else if (activation_stage(st.id) == InstanceStage::Ready) {
                st.loaded = true;
                st.last_error.clear();
            }
        }
    }

    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    SandboxUpdate after_start{};
    {
        std::lock_guard lock(mutex_);
        summary.requires_restart = std::ranges::any_of(next_states, &ModRuntimeState::requires_restart);
        mods_ = std::move(next_states);
        known_manifests_ = std::move(scanned_manifest_map);
        mounted_user_mod_ids_ = std::move(newly_user_mounted);
        for (auto& state : mods_) {
            state.native_active = active_native_mods_.contains(state.id);
            if (state.native_active && !state.loaded) state.requires_restart = true;
        }
        if (include_protected_system_mods) {
            mounted_system_mod_ids_ = std::move(newly_sys_mounted);
        }
        after_start = recompute_all_sandbox_policies_locked();
    }

    publish_sandbox(after_start);
    summary.effective_sandbox = after_start.mode;
    return summary;
}


SingleReloadResult HotReloadManager::reload_mod(std::string_view mod_id) {
    SingleReloadResult busy{};
    LifecycleGate gate(*this, LifecycleOp::Reload, &busy.error);
    if (!gate) {
        busy.effective_sandbox = effective_sandbox_mode();
        return busy;
    }
    return reload_mod_impl(mod_id, nullptr);
}

SingleReloadResult HotReloadManager::reload_mod_impl(std::string_view mod_id,
                                                     const std::vector<core::ModManifest>* pre_scanned) {
    core::OwnerScope host({});
    SingleReloadResult result{};
    if (restore_recovery_pending_) {
        result.requires_restart = true;
        result.error = "Backup recovery pending";
        return result;
    }
    if (mod_id.empty()) {
        result.error = "Empty mod_id";
        return result;
    }

    const std::string target_id(mod_id);
    RunningMods running;
    ReloadCandidates candidates;
    candidates.loader_api = b_.loader_api_version;
    std::unordered_set<std::string> protected_ids;
    std::unordered_map<std::string, bool> overrides_copy;
    std::unordered_map<std::string, uint32_t> consents_copy;
    std::unordered_map<std::string, std::string> known_dirs;
    ArkSandboxMode prev_sandbox = ARK_SANDBOX_STANDARD;

    {
        std::lock_guard lock(mutex_);
        candidates.official = server_is_official_;
        for (const auto& [id, _] : high_risk_edit_mods_) candidates.high_risk_edits.insert(id);
        if (target_id == kBuiltinModManagerId) {
            result.error = "Cannot hot-reload protected system mod: " + target_id;
            result.effective_sandbox = sandbox_mode_;
            return result;
        }
        for (const auto& m : mods_) {
            known_dirs.emplace(m.id, m.mod_dir);
            if (m.protected_mod) protected_ids.insert(m.id);
            if (m.id == target_id) {
                if (m.protected_mod) {
                    result.error = "Cannot hot-reload protected system mod: " + target_id;
                    result.effective_sandbox = sandbox_mode_;
                    return result;
                }
                if (m.is_native_binary) {
                    result.requires_restart = true;
                    result.error = "Native binary mods require app restart to reload: " + target_id;
                    result.effective_sandbox = sandbox_mode_;
                    return result;
                }
            }
        }
        if (active_native_mods_.contains(target_id)) {
            result.requires_restart = true;
            result.error = "Native binary mods require app restart to reload: " + target_id;
            result.effective_sandbox = sandbox_mode_;
            return result;
        }
        running = snapshot_running(mounted_user_mod_ids_, known_manifests_, active_native_mods_);
        for (const auto& [id, _] : active_native_mods_) {
            if (!running.instances.contains(id)) candidates.unavailable.emplace(id, "Requires restart");
        }
        overrides_copy = toggle_overrides_;
        consents_copy = granted_consents_;
        prev_sandbox = sandbox_mode_;
    }

    if (in_safe_mode()) {
        result.error = "Cannot reload user mods while in Safe Mode";
        result.effective_sandbox = prev_sandbox;
        return result;
    }

    // Fresh scan of mods_root_dir to capture any disk edits (or reuse immutable snapshot from same operation)
    std::vector<std::string> warnings;
    std::vector<core::ModManifest> scanned;
    if (pre_scanned) {
        scanned = *pre_scanned;
    } else if (!b_.mods_root_dir.empty()) {
        scanned = ModScanner::scan_directory(b_.mods_root_dir, &warnings, /*include_disabled=*/true);
    }
    if (b_.logger) {
        for (const auto& w : warnings) {
            b_.logger->log(ARK_LOG_WARN, "HotReload", w);
        }
    }

    auto& disk_manifests = candidates.disk;
    for (auto& m : scanned) {
        if (protected_ids.contains(m.id) || is_reserved_system_mod_id(m.id)) continue;
        disk_manifests.try_emplace(m.id, std::move(m));
    }

    if (!disk_manifests.contains(target_id) && !known_dirs.contains(target_id)) {
        result.error = "Mod not found: " + target_id;
        result.unaffected_ids = running.order;
        result.effective_sandbox = prev_sandbox;
        return result;
    }

    auto is_enabled = [&](const std::string& id) -> bool {
        auto it = overrides_copy.find(id);
        if (it != overrides_copy.end()) return it->second;
        auto dit = disk_manifests.find(id);
        return (dit != disk_manifests.end()) ? dit->second.default_enabled : true;
    };
    auto consent_for = [&](const std::string& id) -> uint32_t {
        auto it = consents_copy.find(id);
        return (it != consents_copy.end()) ? it->second : ARK_CAP_NONE;
    };

    // Snapshot external state once. Planning cannot call back into the host.
    candidates.host = host_dependencies(b_);
    std::unordered_map<std::string, std::string> quarantine;
    std::unordered_map<std::string, std::string> error_by_id;
    for (const auto& [id, mod] : disk_manifests) {
        if (b_.crash_guard) {
            if (auto q = b_.crash_guard->quarantine_info(id)) quarantine.emplace(id, q->reason);
        }
        if (!is_enabled(id)) {
            candidates.unavailable.emplace(id, "Disabled");
        } else if (auto q = quarantine.find(id); q != quarantine.end()) {
            candidates.unavailable.emplace(id, "Quarantined: " + q->second);
        } else {
            ModRuntimeState gate;
            evaluate_manifest_gate(mod, consent_for(id), false, gate);
            if (gate.incompatible_api || gate.awaiting_consent) {
                candidates.unavailable.emplace(id, gate.last_error);
                error_by_id.emplace(id, gate.last_error);
            }
        }
    }

    const auto reload = plan_reload(target_id, running, candidates);
    if (!reload.error.empty()) {
        result.error = reload.error;
        result.requires_restart = reload.requires_restart;
        result.effective_sandbox = prev_sandbox;
        result.unaffected_ids = running.order;
        return result;
    }

    // The scanner omits malformed manifests. A dependent can be mid-write too.
    // Only check this plan's missing entries, before any unload or deletion notification.
    for (const auto& id : reload.affected) {
        if (disk_manifests.contains(id)) continue;
        const auto known = known_dirs.find(id);
        if (known == known_dirs.end() || known->second.empty()) continue;
        std::error_code ec;
        const auto path = core::path_from_utf8(known->second) / "mod.json";
        if (fs::exists(path, ec) || ec) {
            result.error = "Cannot read a valid manifest for: " + id;
            result.unaffected_ids = running.order;
            result.effective_sandbox = prev_sandbox;
            return result;
        }
    }

    result.unaffected_ids = reload.keep;
    const auto& plan = reload.activation;
    std::unordered_set<std::string> newly_quarantined;
    if (!stop_instances(reload.stop)) {
        resume_reload_ = target_id;
        result.error = "Stopping: callbacks in flight";
        result.effective_sandbox = prev_sandbox;
        return result;
    }
    if (b_.purge_vfs_cache) b_.purge_vfs_cache();

    for (const auto& id : reload.affected) {
        if (auto found = disk_manifests.find(id); found != disk_manifests.end()) {
            if (b_.on_mod_discovered) b_.on_mod_discovered(found->second);
        } else if (known_dirs.contains(id) && b_.on_mod_deleted) {
            b_.on_mod_deleted(id);
        }
    }

    std::erase_if(error_by_id, [&](const auto& item) { return !reload.affected.contains(item.first); });
    result.ok = !error_by_id.contains(target_id);
    if (!result.ok) result.error = error_by_id.at(target_id);
    if (!plan.ordered_mods.empty() || !plan.rejected_mods.empty()) {
        for (const auto& rej : plan.rejected_mods) {
            error_by_id[rej.id] = rej.reason;
            if (rej.id == target_id) {
                result.ok = false;
                result.error = rej.reason;
            }
        }

        if (plan.offline_sandbox_required) {
            SandboxUpdate before_start{};
            {
                std::lock_guard lock(mutex_);
                before_start = set_sandbox_locked(ARK_SANDBOX_OFFLINE);
            }
            publish_sandbox(before_start);
        }

        auto outcome = execute_activation_plan(plan.ordered_mods, candidates.host);
        result.requires_restart = !outcome.restart.empty();
        result.reloaded_ids = std::move(outcome.started);
        newly_quarantined = std::move(outcome.quarantined);
        error_by_id.merge(outcome.failures);
        if (auto error = error_by_id.find(target_id); error != error_by_id.end()) {
            result.ok = false;
            result.error = error->second;
        }
    }

    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    // Commit updated runtime state & recompute effective sandbox mode across all live mods
    std::unordered_set<std::string> newly_reloaded_set(result.reloaded_ids.begin(), result.reloaded_ids.end());
    SandboxUpdate after_start{};
    {
        std::lock_guard lock(mutex_);
        for (const auto& aid : reload.affected) {
            auto it = std::find_if(mods_.begin(), mods_.end(),
                                   [&](const ModRuntimeState& s) { return s.id == aid; });
            if (!disk_manifests.contains(aid)) {
                known_manifests_.erase(aid);
                if (it != mods_.end()) mods_.erase(it);
                continue;
            }
            const auto& m = disk_manifests.at(aid);
            known_manifests_.insert_or_assign(aid, m);
            ModRuntimeState st;
            st.id = m.id;
            st.name = m.name.empty() ? m.id : m.name;
            st.version = std::to_string(m.version.major) + "." +
                         std::to_string(m.version.minor) + "." +
                         std::to_string(m.version.patch);
            st.priority = m.priority;
            st.enabled = is_enabled(aid);
            st.loaded = newly_reloaded_set.contains(aid);
            st.quarantined = newly_quarantined.contains(aid) || quarantine.contains(aid);
            st.protected_mod = false;
            st.is_native_binary = false;
            st.requires_restart = false;
            st.mod_dir = derive_mod_dir(m);
            st.asset_root = m.asset_root;
            st.entry_script = m.entry_script;
            st.native_entry = m.effective_native_entry();
            st.capabilities = m.capabilities;
            evaluate_manifest_gate(m, consent_for(aid), false, st);
            if (auto eit = error_by_id.find(aid); eit != error_by_id.end()) {
                st.last_error = eit->second;
            } else if (auto q = quarantine.find(aid); q != quarantine.end()) {
                st.last_error = q->second;
            }
            if (it != mods_.end()) {
                *it = std::move(st);
            } else {
                mods_.push_back(std::move(st));
            }
        }

        mounted_user_mod_ids_ = reload.keep;
        mounted_user_mod_ids_.insert(mounted_user_mod_ids_.end(), result.reloaded_ids.begin(), result.reloaded_ids.end());

        after_start = recompute_all_sandbox_policies_locked();
    }

    publish_sandbox(after_start);
    result.effective_sandbox = after_start.mode;
    return result;
}

bool HotReloadManager::apply_saved_change_gated(const std::string& id, bool enabling, std::string* error) {
    const auto result = reload_mod_impl(id, nullptr);
    const bool activated = std::ranges::find(result.reloaded_ids, id) != result.reloaded_ids.end();
    if (result.ok && (!enabling || activated)) return true;
    // A resident dependent or a malformed manifest can block a normal reload.
    // Once disabled, the previous activation must still lose its authority.
    if (!enabling && !pending_ && activations_.contains(id)) {
        retire_user_tree({id}, "Dependency disabled: ");
        if (!pending_) return true;
    }
    if (error) {
        *error = "Change saved, but not applied: " +
            (result.error.empty() ? "Mod did not start: " + id : result.error);
    }
    return false;
}

bool HotReloadManager::set_mod_enabled(std::string_view mod_id, bool enabled, std::string* out_error) {
    return change_enabled({std::string(mod_id)}, enabled, out_error);
}

bool HotReloadManager::disable_mods(const std::vector<std::string>& ids, std::string* error) {
    return change_enabled(ids, false, error);
}

bool HotReloadManager::change_enabled(const std::vector<std::string>& ids, bool enabled, std::string* error) {
    LifecycleGate gate(*this, LifecycleOp::Toggle, error);
    if (!gate || ids.empty()) return false;
    if (pending_committed_install_) (void)recover_interrupted_installs_gated();
    const auto& first = ids.front();
    bool native = false;
    {
        std::lock_guard lock(mutex_);
        std::vector<ModRuntimeState*> targets;
        for (const auto& id : ids) {
            const auto mod = std::ranges::find(mods_, id, &ModRuntimeState::id);
            if (mod == mods_.end() || mod->protected_mod || is_reserved_system_mod_id(id)) {
                if (error) *error = "Mod not found or protected: " + id;
                return false;
            }
            targets.push_back(&*mod);
        }
        if (pending_committed_install_) {
            return report_state_write_error_locked(first, "An installation is waiting for mod state to be saved", error);
        }
        auto previous = toggle_overrides_;
        for (const auto& id : ids) toggle_overrides_[id] = enabled;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            toggle_overrides_.swap(previous);
            return report_state_write_error_locked(first, saved.error().context, error);
        }
        for (auto* mod : targets) {
            state_write_errors_.erase(mod->id);
            mod->enabled = enabled;
            if (mod->is_native_binary) mod->requires_restart = native = true;
        }
    }
    if (enabled && b_.crash_guard) (void)b_.crash_guard->clear_quarantine(first);
    if (!native && ids.size() == 1) return apply_saved_change_gated(first, enabled, error);
    if (!enabled) retire_user_tree(ids, "Dependency disabled: ");
    if (pending_ && error) *error = "Change saved, instance stop pending";
    return !pending_;
}

bool HotReloadManager::rollback_and_quarantine(std::string_view mod_id, std::string_view reason) {
    if (mod_id.empty()) return false;
    std::string busy_err;
    LifecycleGate gate(*this, LifecycleOp::Quarantine, &busy_err);
    if (!gate) {
        if (b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload", "Skipped rollback_and_quarantine: " + busy_err);
        return false;
    }
    if (const auto& caller = core::current_owner();
        caller && (!caller->active() || caller != activation_owner(mod_id, caller->backend))) return false;
    core::OwnerScope host({});
    const std::string id(mod_id);
    std::string effective_reason(reason);

    {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            if (m.id != id) continue;
            if (m.protected_mod) return false;
            break;
        }
    }

    retire_user_tree({id}, "Dependency quarantined: ");
    const bool native_still_active = active_native_mods_.contains(id);
    if (native_still_active) {
        effective_reason.insert(0, "Quarantined while native plugin remains active (restart required): ");
    }
    // A runtime error crossing the threshold was recorded by the dispatch
    // path already. An explicit quarantine still needs one durable record.
    if (b_.crash_guard && !b_.crash_guard->is_quarantined(id)) {
        b_.crash_guard->record_mod_error(id, effective_reason, true);
    }
    SandboxUpdate update{};
    {
        std::lock_guard lock(mutex_);
        for (auto& m : mods_) {
            if (m.id == id) {
                m.loaded = false;
                m.native_active = native_still_active;
                m.quarantined = true;
                m.requires_restart = native_still_active;
                m.last_error = effective_reason;
                if (native_still_active) {
                    m.enabled = false;
                    toggle_overrides_[m.id] = false;
                    const auto saved = save_toggle_overrides_locked();
                    if (!saved.ok()) {
                        report_state_write_error_locked(
                            m.id, "Quarantined for this session. " + saved.error().context, nullptr);
                    }
                }
            }
        }
        if (!pending_) update = recompute_all_sandbox_policies_locked();
    }
    if (!pending_) publish_sandbox(update);
    return true;
}


ReloadSummary HotReloadManager::reset_safe_mode_and_reload() {
    std::string busy_err;
    LifecycleGate gate(*this, LifecycleOp::Reload, &busy_err);
    if (!gate) {
        if (b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload", "Skipped reset_safe_mode_and_reload: " + busy_err);
        return {.safe_mode = in_safe_mode(), .effective_sandbox = effective_sandbox_mode(), .busy = true};
    }
    const bool was_safe_mode = b_.crash_guard && b_.crash_guard->in_safe_mode();
    if (b_.crash_guard) {
        b_.crash_guard->exit_safe_mode();
    }
    ReloadSummary summary = reload_after_mutation();
    if (was_safe_mode) {
        summary.safe_mode = true;
        summary.requires_restart = true;
        summary.safe_mode_exit_scheduled =
            b_.crash_guard && b_.crash_guard->safe_mode_exit_scheduled();
    }
    return summary;
}

std::vector<ModRuntimeState> HotReloadManager::list_mods() const {
    std::lock_guard lock(mutex_);
    auto visible = mods_;
    for (auto& mod : visible) {
        if (auto it = cleanup_failures_.find(mod.id); it != cleanup_failures_.end()) {
            mod.cleanup_failures = it->second;
            mod.requires_restart = true;
            if (mod.last_error.empty()) mod.last_error = "Instance cleanup failed. Restart required";
        }
        if (const auto error = state_write_errors_.find(mod.id); error != state_write_errors_.end()) {
            mod.last_error = error->second;
        }
    }
    return visible;
}

ArkSandboxMode HotReloadManager::effective_sandbox_mode() const {
    std::lock_guard lock(mutex_);
    return sandbox_mode_;
}

bool HotReloadManager::in_safe_mode() const {
    return b_.crash_guard && b_.crash_guard->in_safe_mode();
}

std::string HotReloadManager::effective_base_files_dir() const {
    if (!b_.base_files_dir.empty()) {
        return b_.base_files_dir;
    }
    if (!b_.mods_root_dir.empty()) {
        const fs::path parent = core::path_from_utf8(b_.mods_root_dir).parent_path();
        if (!parent.empty()) return core::path_to_generic_utf8(parent);
    }
    if (!b_.state_file_path.empty()) {
        const fs::path parent = core::path_from_utf8(b_.state_file_path).parent_path();
        if (!parent.empty()) return core::path_to_generic_utf8(parent);
    }
    if (!b_.import_dir.empty()) {
        const fs::path parent = core::path_from_utf8(b_.import_dir).parent_path();
        if (!parent.empty()) return core::path_to_generic_utf8(parent);
    }
    return {};
}

bool HotReloadManager::disable_most_recent_mod(std::string* out_disabled_id, std::string* out_error) {
    LifecycleGate gate(*this, LifecycleOp::Toggle, out_error);
    if (!gate) return false;
    struct Candidate {
        std::string id;
        fs::file_time_type mtime = fs::file_time_type::min();
    };

    std::unordered_map<std::string, bool> overrides_copy;
    bool had_live_mods = false;
    std::unordered_set<std::string> protected_ids;
    {
        std::lock_guard lock(mutex_);
        overrides_copy = toggle_overrides_;
        had_live_mods = !mods_.empty();
        for (const auto& m : mods_) if (m.protected_mod) protected_ids.insert(m.id);
    }

    auto is_enabled = [&](const std::string& id, bool default_en) -> bool {
        auto it = overrides_copy.find(id);
        return (it != overrides_copy.end()) ? it->second : default_en;
    };

    std::vector<Candidate> candidates;
    std::vector<core::ModManifest> scanned_snapshot;
    if (!b_.mods_root_dir.empty()) {
        scanned_snapshot = ModScanner::scan_directory(b_.mods_root_dir, nullptr, /*include_disabled=*/true);
        for (const auto& m : scanned_snapshot) {
            if (m.id.empty() || protected_ids.contains(m.id) || is_reserved_system_mod_id(m.id)) continue;
            if (!is_enabled(m.id, m.default_enabled)) continue;
            const std::string dir = derive_mod_dir(m);
            const fs::file_time_type mtime =
                dir.empty() ? fs::file_time_type::min() : newest_mod_mtime(core::path_from_utf8(dir));
            candidates.push_back(Candidate{m.id, mtime});
        }
    }
    if (candidates.empty()) {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            if (m.protected_mod || !m.enabled) continue;
            const fs::file_time_type mtime =
                m.mod_dir.empty() ? fs::file_time_type::min() : newest_mod_mtime(core::path_from_utf8(m.mod_dir));
            candidates.push_back(Candidate{m.id, mtime});
        }
    }

    if (candidates.empty()) {
        if (out_error) *out_error = "No enabled user mods available to disable";
        return false;
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.mtime != b.mtime) return a.mtime > b.mtime;
        return a.id < b.id;
    });
    const Candidate winner = candidates.front();

    {
        std::lock_guard lock(mutex_);
        const auto before = toggle_overrides_.find(winner.id);
        const auto previous = before == toggle_overrides_.end()
                                  ? std::nullopt
                                  : std::optional<bool>(before->second);
        toggle_overrides_[winner.id] = false;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            if (previous) toggle_overrides_[winner.id] = *previous;
            else toggle_overrides_.erase(winner.id);
            return report_state_write_error_locked(winner.id, saved.error().context, out_error);
        }
        state_write_errors_.erase(winner.id);
        for (auto& m : mods_) {
            if (m.id == winner.id) {
                m.enabled = false;
                if (m.is_native_binary) m.requires_restart = true;
                break;
            }
        }
    }

    // Preserve normal script reload semantics where possible. If the running
    // backend or a resident dependent blocks reload, still stop the live tree.
    if (had_live_mods && !reload_mod_impl(winner.id, &scanned_snapshot).ok && !pending_) {
        retire_user_tree({winner.id}, "Dependency disabled: ");
    }
    if (out_disabled_id) *out_disabled_id = winner.id;
    if (pending_ && out_error) *out_error = "Disabled on disk, instance stop pending";
    return !pending_;
}


} // namespace ark::runtime
