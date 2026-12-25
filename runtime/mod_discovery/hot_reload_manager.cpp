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
    if (id.starts_with('.') || id.find("..") != std::string_view::npos) return false;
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
    // Re-entrancy safe: keeps protected system mods (like ark.mod_manager) live!
    bool need_sys = false;
    {
        std::lock_guard lock(mutex_);
        need_sys = !system_mods_loaded_;
    }
    return reload_internal(need_sys);
}

ReloadSummary HotReloadManager::reload_all_mods() {
    std::string busy_err;
    LifecycleGate gate(*this, LifecycleOp::Reload, &busy_err);
    if (!gate) {
        if (b_.logger) b_.logger->log(ARK_LOG_WARN, "HotReload", "Skipped reload_all_mods: " + busy_err);
        return {.safe_mode = in_safe_mode(), .effective_sandbox = effective_sandbox_mode(), .busy = true};
    }
    return reload_after_mutation();
}

HotReloadManager::~HotReloadManager() {
    bool has_activations = false;
    {
        std::lock_guard lock(mutex_);
        has_activations = !activations_.empty();
    }
    if (has_activations) release_activations();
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

std::vector<core::ModManifest> HotReloadManager::scan_users() const {
    std::vector<std::string> warnings;
    auto scanned = ModScanner::scan_directory(b_.mods_root_dir, &warnings, true);
    std::erase_if(scanned, [&](const auto& manifest) {
        if (!is_reserved_system_mod_id(manifest.id)) return false;
        warnings.push_back("ReservedIdConflict: " + manifest.id + " at " + manifest.mod_directory);
        return true;
    });
    if (b_.logger) for (const auto& w : warnings) b_.logger->log(ARK_LOG_WARN, "HotReload", w);
    return scanned;
}

HotReloadManager::ChangePlan HotReloadManager::prepare_change(
    std::vector<std::string> ids, std::vector<core::ModManifest> scanned,
    bool startup, bool installing, bool restoring, bool deleting) {
    ChangePlan change;
    change.restoring = restoring;
    change.safe = in_safe_mode();
    auto& next = change.candidates;
    next.full = ids.empty();
    next.loader_api = b_.loader_api_version;
    auto published = b_.published_capabilities ? b_.published_capabilities->load() : nullptr;
    change.capabilities = published ? published->version : 0;
    next.host = host_dependencies(b_);
    RunningMods running;
    std::unordered_map<std::string, std::string> known;
    std::unordered_set<std::string> system, staged;
    std::unordered_map<std::string, bool> toggles_snap;
    std::unordered_map<std::string, uint32_t> consents_snap;
    std::unordered_map<std::string, std::string> recovery_notes_snap;
    std::unordered_map<std::string, core::ModManifest> active_native_snap;
    {
        std::lock_guard lock(mutex_);
        next.official = server_is_official_;
        for (const auto& [id, _] : high_risk_edit_mods_) next.high_risk_edits.insert(id);
        running = snapshot_running(mounted_user_mod_ids_, live_manifests_, active_native_mods_);
        toggles_snap = toggle_overrides_;
        consents_snap = granted_consents_;
        recovery_notes_snap = recovery_notes_;
        active_native_snap = active_native_mods_;
        for (const auto& state : mods_) {
            if (state.protected_mod) system.insert(state.id);
            else known.emplace(state.id, state.mod_dir);
            if (state.staged) staged.insert(state.id);
        }
    }
    std::unordered_set<std::string> requested(ids.begin(), ids.end());
    for (auto& m : scanned) {
        const auto& id = m.id;
        if (system.contains(id) || is_reserved_system_mod_id(id)) continue;
        if (next.disk.contains(id)) {
            next.unavailable[id] = "Duplicate mod id: " + id;
            continue;
        }
        ModRuntimeState st;
        st.id = id;
        st.name = m.name.empty() ? id : m.name;
        st.installed_version = m.version.to_string();
        st.priority = m.priority;
        st.mod_dir = derive_mod_dir(m);
        st.asset_root = m.asset_root;
        st.entry_script = m.entry_script;
        st.native_entry = m.effective_native_entry();
        st.capabilities = m.capabilities;
        st.is_native_binary = m.is_native_entry();
        const bool replacing = installing && requested.contains(id);
        const auto toggle = toggles_snap.find(id);
        st.enabled = replacing || (toggle == toggles_snap.end() ? m.default_enabled : toggle->second);
        const auto consent = consents_snap.find(id);
        evaluate_manifest_gate(m, replacing || consent == consents_snap.end() ? 0 : consent->second, false, st);
        // A replacement loses its previous grants. Retire the old instance, but
        // keep the new revision unavailable to the resolver until explicitly granted.
        if (replacing && st.awaiting_consent && !state_unreadable_ && !change.safe) {
            change.pending_consent.insert(id);
            st.blocked_stage = "consent";
        }
        if (!replacing && b_.crash_guard) {
            if (auto q = b_.crash_guard->quarantine_info(id)) {
                st.quarantined = true;
                st.last_error = "Quarantined: " + q->reason;
            }
        }
        if (!replacing && recovery_notes_snap.contains(id)) {
            st.blocked_stage = "unconfirmed";
            st.last_error = recovery_notes_snap.at(id);
        }
        // Boot-native preflight also publishes the precise degraded A03 node.
        if (st.last_error.empty() && !(startup && m.is_native_entry()) && !m.required_binding_keys.empty() &&
            (!b_.module_registry || !b_.module_registry->evaluate_binding_keys(m.required_binding_keys).ok())) {
            st.last_error = "Missing required game bindings: " + m.required_binding_keys.front();
        }
        if (st.last_error.empty() && !m.wasm_entry.empty() && !b_.wasm_host)
            st.last_error = "WebAssembly host is unavailable";
        if (const auto resident = active_native_snap.find(id); resident != active_native_snap.end()) {
            const auto& old = resident->second;
            if (!running.instances.contains(id) || old.source_sha256 != m.source_sha256 ||
                old.mod_directory != m.mod_directory || replacing) {
                st.requires_restart = true;
                if (st.last_error.empty() && !(replacing && running.instances.contains(id))) {
                    st.last_error = "Native image retained until restart";
                    st.blocked_stage = "restart";
                }
            }
        } else if (st.is_native_binary && !startup && st.enabled && st.last_error.empty()) {
            st.requires_restart = true;
            st.last_error = "Native binary requires restart";
            st.blocked_stage = "restart";
        }
        if (state_unreadable_) {
            st.blocked_stage = "configuration";
            st.last_error = "Mod preferences unreadable or unsupported. Restore a compatible copy";
        }
        if (change.safe) st.last_error = "Safe Mode";
        if (!st.enabled) next.unavailable[id] = "Disabled";
        else if (!st.last_error.empty()) next.unavailable[id] = st.last_error;
        if (next.full) ids.push_back(id);
        change.states.push_back(std::move(st));
        next.disk.try_emplace(id, std::move(m));
    }
    if (next.full) {
        for (const auto& [id, _] : known) if (!next.disk.contains(id)) ids.push_back(id);
    }
    change.targets = ids;
    change.retiring = !next.full && std::ranges::all_of(ids, [&](const auto& id) {
        return !next.disk.contains(id) || (next.unavailable.contains(id) && next.unavailable.at(id) == "Disabled");
    });
    auto& plan = change.reload;
    plan = plan_reload(ids, running, next);
    if (change.retiring && !plan.requires_restart) plan.error.clear();
    for (const auto& id : ids) {
        if (is_reserved_system_mod_id(id) || system.contains(id)) plan.error = "Cannot hot-reload protected system mod: " + id;
        else if (!next.disk.contains(id) && !known.contains(id)) plan.error = "Mod not found: " + id;
    }
    for (const auto& id : plan.affected) {
        if (!next.disk.contains(id) && known.contains(id) && !restoring && !(deleting && requested.contains(id))) {
            std::error_code ec;
            if (fs::exists(core::path_from_utf8(known.at(id)) / "mod.json", ec) || ec)
                plan.error = "Cannot read a valid manifest for: " + id;
            if (active_native_snap.contains(id)) {
                plan.requires_restart = true;
                plan.error = "Native mod removed on disk. Restart required: " + id;
            }
        }
        if (const auto it = next.unavailable.find(id); it != next.unavailable.end()) {
            if (it->second.starts_with("Duplicate")) plan.error = it->second;
            if (!change.retiring && !restoring && !change.safe && running.instances.contains(id) &&
                !change.pending_consent.contains(id)) {
                plan.error = id + ": " + it->second;
                if (active_native_snap.contains(id)) plan.requires_restart = true;
            }
        }
    }
    if (next.full && !restoring && !change.safe) {
        for (const auto& [id, live] : running.instances) {
            if (!live.native) continue;
            if (std::ranges::any_of(live.dependencies, [&](const auto& dep) {
                    return running.instances.contains(dep.id);
                })) {
                plan.requires_restart = true;
                plan.error = "Restart required to replace providers of resident native mod: " + id;
            }
        }
    }
    if (!installing && plan.requires_restart && plan.error.empty())
        plan.error = "Restart required for native mod";
    if (change.safe || restoring) plan.error.clear();
    for (const auto& id : staged) if (plan.affected.contains(id)) {
        plan.requires_restart = true;
        plan.error = "Package already staged. Restart to apply: " + id;
    }
    return change;
}

SingleReloadResult HotReloadManager::apply_change(ChangePlan& change) {
    core::OwnerScope host({});
    auto& plan = change.reload;
    auto& next = change.candidates;
    SingleReloadResult result;
    result.stage = "preflight";
    result.requires_restart = plan.requires_restart;
    result.effective_sandbox = effective_sandbox_mode();
    const auto graph = b_.published_capabilities ? b_.published_capabilities->load() : nullptr;
    if (stopping_ || change.safe != in_safe_mode() || next.official != server_environment().is_official ||
        (graph ? graph->version : 0) != change.capabilities) {
        plan.error = "Plan inputs changed before execution";
        // A committed swap still pins the old package while its instance is live.
        result.unconfirmed = change.committed;
    }
    result.error = plan.error;
    result.unaffected_ids = plan.error.empty() ? plan.keep : mounted_user_mod_ids_;
    ActivationResult outcome;
    if (plan.error.empty()) {
        if (!stop_instances(plan.stop, next.full && !change.safe && !change.restoring)) {
            if (!change.restoring && !change.committed)
                resume_reload_ = next.full ? std::vector<std::string>{} : change.targets;
            result.stage = "drain";
            result.error = "Stopping: callbacks in flight";
            result.unconfirmed = true;
            return result;
        }
        if (next.full && b_.script_engine) b_.script_engine->collect_garbage();
        if (b_.purge_vfs_cache) b_.purge_vfs_cache();
        for (const auto& id : plan.affected) {
            if (const auto it = next.disk.find(id); it != next.disk.end()) {
                if (b_.on_mod_discovered) b_.on_mod_discovered(it->second);
            } else if (b_.on_mod_deleted) b_.on_mod_deleted(id);
        }
        if (plan.activation.offline_sandbox_required) {
            SandboxUpdate before{};
            {
                std::lock_guard lock(mutex_);
                before = set_sandbox_locked(ARK_SANDBOX_OFFLINE);
            }
            publish_sandbox(before);
        }
        result.stage = "activation";
        outcome = execute_activation_plan(plan.activation.ordered_mods, next.host);
        result.reloaded_ids = std::move(outcome.started);
        if (b_.purge_vfs_cache) b_.purge_vfs_cache();
    }
    for (const auto& rejection : plan.activation.rejected_mods)
        next.unavailable[rejection.id] = rejection.reason;
    SandboxUpdate after{};
    {
        std::lock_guard lock(mutex_);
        if (plan.error.empty()) {
            mounted_user_mod_ids_ = plan.keep;
            mounted_user_mod_ids_.insert(mounted_user_mod_ids_.end(), result.reloaded_ids.begin(), result.reloaded_ids.end());
            for (const auto& id : plan.affected) live_manifests_.erase(id);
            for (const auto& id : result.reloaded_ids)
                if (!active_native_mods_.contains(id)) live_manifests_.emplace(id, next.disk.at(id));
            std::erase_if(mods_, [&](const auto& st) {
                return !st.protected_mod && plan.affected.contains(st.id) && !next.disk.contains(st.id);
            });
        }
        for (auto& st : change.states) {
            const auto& id = st.id;
            if (!plan.affected.contains(id)) continue;
            auto old = std::ranges::find(mods_, id, &ModRuntimeState::id);
            if (old != mods_.end() && old->staged) continue;
            st.native_active = active_native_mods_.contains(id);
            if (auto active = activations_.find(id); active != activations_.end() && active->second.stage == InstanceStage::Ready) {
                st.loaded = true;
                st.instance_id = active->second.package->instance_id;
                st.running_version = active->second.package->version.to_string();
            }
            st.version = st.loaded ? st.running_version : st.installed_version;
            if (st.native_active) st.resident_version = active_native_mods_.at(id).version.to_string();
            if (auto it = next.unavailable.find(id); it != next.unavailable.end() && st.enabled)
                st.last_error = it->second;
            if (auto failure = outcome.failures.find(id); failure != outcome.failures.end()) {
                st.last_error = failure->second;
                st.quarantined = outcome.quarantined.contains(id);
                st.requires_restart = st.native_active || outcome.restart.contains(id);
                st.blocked_stage = "activation";
            }
            if (!plan.error.empty() && (std::ranges::find(change.targets, id) != change.targets.end() ||
                                         st.running_version != st.installed_version)) {
                if (st.last_error.empty()) st.last_error = plan.error;
                st.requires_restart |= plan.requires_restart;
            }
            if (!st.last_error.empty() && st.blocked_stage.empty()) st.blocked_stage = "preflight";
            result.requires_restart |= st.requires_restart;
            const bool target = std::ranges::find(change.targets, id) != change.targets.end();
            if (result.error.empty() && !change.retiring && st.enabled && !st.last_error.empty() &&
                !(change.committed && change.pending_consent.contains(id)) &&
                !(change.committed && st.requires_restart && st.blocked_stage == "restart") &&
                (target || outcome.failures.contains(id))) {
                result.error = change.targets.size() == 1 && target ? st.last_error : id + ": " + st.last_error;
                result.stage = st.blocked_stage;
            }
            if (old == mods_.end()) mods_.push_back(std::move(st));
            else *old = std::move(st);
        }
        after = recompute_all_sandbox_policies_locked();
    }
    publish_sandbox(after);
    result.effective_sandbox = after.mode;
    result.ok = result.error.empty() && !result.requires_restart;
    if (result.error.empty()) {
        result.stage = result.requires_restart ? "restart" :
            !change.pending_consent.empty() ? "consent" : "applied";
    }
    return result;
}

ReloadSummary HotReloadManager::reload_internal(bool include_protected_system_mods, bool native_startup) {
    core::OwnerScope host({});
    ReloadSummary summary{};
    const bool recovered = recover_interrupted_installs_gated();
    if (include_protected_system_mods && !system_mods_loaded_) {
        bool activations_empty = false;
        {
            std::lock_guard lock(mutex_);
            activations_empty = activations_.empty();
        }
        if (b_.script_engine && activations_empty) b_.script_engine->reset_vm();
        std::vector<core::ModManifest> system;
        if (b_.embedded_manager) system.push_back(*b_.embedded_manager);
        else if (!b_.system_mods_root_dir.empty()) {
            if (b_.provision_builtin_manager) b_.provision_builtin_manager(b_.system_mods_root_dir);
            system = ModScanner::scan_directory(b_.system_mods_root_dir, nullptr, true);
        }
        for (const auto& m : system) if (b_.on_mod_discovered) b_.on_mod_discovered(m);
        auto plan = core::ModResolver::resolve_partial(system, system.empty() ? std::vector<core::ProvidedDependency>{}
            : host_dependencies(b_), b_.loader_api_version, core::ModManifest::current_c_abi_version(),
            server_environment().is_official);
        auto outcome = execute_activation_plan(plan.ordered_mods, {}, true);
        for (const auto& rejection : plan.rejected_mods) outcome.failures[rejection.id] = rejection.reason;
        std::lock_guard lock(mutex_);
        mounted_system_mod_ids_ = std::move(outcome.started);
        system_mods_loaded_ = true;
        for (const auto& m : system) {
            ModRuntimeState st;
            st.id = m.id;
            st.name = m.name.empty() ? m.id : m.name;
            st.version = st.installed_version = m.version.to_string();
            st.priority = m.priority;
            st.protected_mod = true;
            st.mod_dir = derive_mod_dir(m);
            st.asset_root = m.asset_root;
            st.entry_script = m.entry_script;
            st.capabilities = m.capabilities;
            evaluate_manifest_gate(m, 0xFFFFFFFFu, true, st);
            const auto act_it = activations_.find(m.id);
            st.loaded = (act_it != activations_.end() && act_it->second.stage == InstanceStage::Ready);
            if (st.loaded) {
                st.instance_id = act_it->second.package->instance_id;
                st.running_version = st.version;
            } else st.last_error = outcome.failures[m.id];
            mods_.push_back(std::move(st));
        }
    }
    summary.safe_mode = in_safe_mode();
    summary.safe_mode_exit_scheduled = b_.crash_guard && b_.crash_guard->safe_mode_exit_scheduled();
    if (recovered) {
        native_startup = native_startup && !native_startup_attempted_ &&
            (b_.load_native_mod || (b_.supports_private_native_dcl && b_.load_private_dcl_native_mod));
        native_startup_attempted_ = true;
        auto plan = prepare_change({}, scan_users(), native_startup);
        const auto outcome = apply_change(plan);
        summary.error = outcome.error;
        summary.busy = outcome.unconfirmed;
        summary.requires_restart = outcome.requires_restart;
    } else {
        summary.requires_restart = true;
        summary.error = "Package recovery pending. Files retained";
    }
    summary.effective_sandbox = effective_sandbox_mode();
    for (const auto& st : list_mods()) {
        ++summary.discovered;
        if (st.loaded) ++summary.loaded;
        if (st.requires_restart) summary.requires_restart = true;
        if (st.quarantined) ++summary.quarantined;
    }
    return summary;
}

SingleReloadResult HotReloadManager::reload_mod(std::string_view mod_id) {
    SingleReloadResult result;
    LifecycleGate gate(*this, LifecycleOp::Reload, &result.error);
    if (!gate) {
        result.effective_sandbox = effective_sandbox_mode();
        return result;
    }
    return reload_mod_impl(mod_id, nullptr);
}

SingleReloadResult HotReloadManager::reload_mod_impl(std::string_view mod_id,
                                                      const std::vector<core::ModManifest>* pre_scanned) {
    if (mod_id.empty()) return {.error = "Empty mod_id"};
    if (restore_recovery_pending_ || pending_committed_install_)
        return {.requires_restart = true, .error = "Package recovery pending"};
    if (in_safe_mode()) return {.error = "Cannot reload user mods while in Safe Mode"};
    auto change = prepare_change({std::string(mod_id)}, pre_scanned ? *pre_scanned : scan_users());
    return apply_change(change);
}

bool HotReloadManager::apply_saved_change_gated(const std::string& id, bool enabling, std::string* error) {
    const auto result = reload_mod_impl(id, nullptr);
    const bool activated = std::ranges::find(result.reloaded_ids, id) != result.reloaded_ids.end();
    if (result.ok && (!enabling || activated)) return true;
    // A resident dependent or a malformed manifest can block a normal reload.
    // Once disabled, the previous activation must still lose its authority.
    bool still_activated = false;
    if (!enabling && !pending_) {
        std::lock_guard lock(mutex_);
        still_activated = activations_.contains(id);
    }
    if (still_activated) {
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
        auto notes = recovery_notes_;
        for (const auto& id : ids) {
            toggle_overrides_[id] = enabled;
            if (enabled) recovery_notes_.erase(id);
        }
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            toggle_overrides_.swap(previous);
            recovery_notes_.swap(notes);
            return report_state_write_error_locked(first, saved.error().context, error);
        }
        for (auto* mod : targets) {
            state_write_errors_.erase(mod->id);
            mod->enabled = enabled;
            if (mod->is_native_binary || mod->staged) mod->requires_restart = native = true;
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
    bool native_still_active = false;
    {
        std::lock_guard lock(mutex_);
        native_still_active = active_native_mods_.contains(id);
    }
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
        mod.desired_version = mod.enabled ? mod.installed_version : std::string{};
        if (!mod.loaded) {
            mod.running_version.clear();
            mod.instance_id = 0;
            mod.version = mod.installed_version;
        }
        if (!mod.native_active) mod.resident_version.clear();
        const auto source = install_sources_.find(mod.id);
        if (!mod.staged)
            mod.source = mod.protected_mod ? "system" : source == install_sources_.end() ? "directory" : source->second;
        mod.integrity = mod.protected_mod ? "builtin" : mod.source.starts_with("signed:") ?
            "verified_at_install" : "unverified";
        if (auto note = recovery_notes_.find(mod.id); note != recovery_notes_.end()) {
            mod.blocked_stage = "unconfirmed";
            mod.last_error = note->second;
        }
        if (auto it = cleanup_failures_.find(mod.id); it != cleanup_failures_.end()) {
            mod.cleanup_failures = it->second;
            mod.requires_restart = true;
            if (mod.last_error.empty()) mod.last_error = "Instance cleanup failed. Restart required";
        }
        if (const auto error = state_write_errors_.find(mod.id); error != state_write_errors_.end()) {
            mod.last_error = error->second;
            if (mod.blocked_stage.empty()) mod.blocked_stage = "configuration";
        }
    }
    return visible;
}

std::vector<InstanceLifecycleDiagnostics> HotReloadManager::list_instance_diagnostics() const {
    std::lock_guard lock(mutex_);
    std::vector<InstanceLifecycleDiagnostics> out;
    out.reserve(activations_.size());
    for (const auto& [mod_id, act] : activations_) {
        InstanceLifecycleDiagnostics item{};
        item.mod_id = mod_id;
        item.stage = act.stage;
        item.native_started = act.native_started;
        item.scripts_only = act.scripts_only;
        const core::OwnerToken& tok = act.lua ? act.lua : (act.wasm ? act.wasm : (act.native ? act.native : act.package));
        if (tok) {
            item.budget = tok->budget_snapshot();
        } else {
            item.budget.mod_id = mod_id;
        }
        out.push_back(std::move(item));
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.mod_id < b.mod_id; });
    return out;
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
