#include "mod_discovery/hot_reload_internal.hpp"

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

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/fs_utf8.hpp"
#include "data/private_native_dcl.hpp"
#include "host/native_extension_lifecycle.hpp"
#include "host/registry_port.hpp"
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

bool copy_file_atomic(const fs::path& src, const fs::path& dst, std::string& out_error) {
    std::error_code ec;
    if (dst.has_parent_path()) {
        fs::create_directories(dst.parent_path(), ec);
        if (ec) {
            out_error = "Failed to create parent dir for '" + core::path_to_generic_utf8(dst) + "': " + ec.message();
            return false;
        }
    }
    const fs::path tmp = dst.parent_path() / (".ark_copy_" + std::to_string(next_archive_stage_seq()) + ".tmp");
    fs::copy_file(src, tmp, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        out_error = "Failed to stage file '" + core::path_to_generic_utf8(dst) + "': " + ec.message();
        return false;
    }
    fs::rename(tmp, dst, ec);
    if (ec) {
        std::error_code rm_ec;
        fs::remove(dst, rm_ec);
        ec.clear();
        fs::rename(tmp, dst, ec);
        if (ec) {
            fs::remove(tmp, rm_ec);
            out_error = "Failed to commit file '" + core::path_to_generic_utf8(dst) + "': " + ec.message();
            return false;
        }
    }
    return true;
}

} // namespace hot_reload_detail

using namespace hot_reload_detail;

namespace {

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
    {
        std::lock_guard lock(mutex_);
        load_toggle_overrides_locked();
    }
    recover_interrupted_installs();
}


void HotReloadManager::set_sandbox_changed_callback(SandboxChangedCallback cb) {
    std::lock_guard lock(mutex_);
    sandbox_cb_ = std::move(cb);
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
    return reload_internal(true, true);
}

ReloadSummary HotReloadManager::reload_all_mods() {
    // Re-entrancy safe: keeps protected system mods (like ark.mod_manager) live!
    bool need_sys = false;
    {
        std::lock_guard lock(mutex_);
        need_sys = !system_mods_loaded_;
    }
    return reload_internal(need_sys);
}

ReloadSummary HotReloadManager::reload_internal(bool include_protected_system_mods, bool native_startup) {
    recover_interrupted_installs();
    ReloadSummary summary{};
    std::vector<std::string> prev_user_mounted;
    std::vector<std::string> prev_sys_mounted;
    std::unordered_map<std::string, bool> overrides_copy;
    std::unordered_map<std::string, uint32_t> consents_copy;
    std::unordered_map<std::string, core::ModManifest> active_native;
    std::unordered_map<std::string, std::string> edit_mods_copy;
    bool server_is_official = true;
    SandboxChangedCallback sb_cb;

    bool allow_unbundled_native = false;
    std::vector<AmodTrustedPublisher> trusted_pubs_copy;
    {
        std::lock_guard lock(mutex_);
        prev_user_mounted = mounted_user_mod_ids_;
        mounted_user_mod_ids_.clear();
        if (include_protected_system_mods) {
            prev_sys_mounted = mounted_system_mod_ids_;
            mounted_system_mod_ids_.clear();
        }
        overrides_copy = toggle_overrides_;
        consents_copy = granted_consents_;
        active_native = active_native_mods_;
        edit_mods_copy = high_risk_edit_mods_;
        server_is_official = server_is_official_;
        allow_unbundled_native = allow_unbundled_native_extensions_;
        trusted_pubs_copy = trusted_publishers_;
        if (native_startup) {
            const bool has_native_loader =
                static_cast<bool>(b_.load_native_mod) ||
                (b_.supports_private_native_dcl && static_cast<bool>(b_.load_private_dcl_native_mod));
            native_startup = !native_startup_attempted_ && has_native_loader;
            native_startup_attempted_ = true;
        }
        sb_cb = sandbox_cb_;
    }

    // 1. Clean teardown of previous user mods (and system mods only on cold initial load)
    for (auto it = prev_user_mounted.rbegin(); it != prev_user_mounted.rend(); ++it) {
        const auto running = active_native.find(*it);
        if (running != active_native.end() && !running->second.has_lua_entry()) {
            if (b_.vfs) b_.vfs->unmount_mod(*it);
        } else {
            teardown_mod_resources(*it);
        }
    }
    if (include_protected_system_mods) {
        for (auto it = prev_sys_mounted.rbegin(); it != prev_sys_mounted.rend(); ++it) {
            teardown_mod_resources(*it);
        }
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
    if (b_.embedded_manager) {
        scanned_sys.push_back(*b_.embedded_manager);
    } else if (!b_.system_mods_root_dir.empty()) {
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
        for (const auto& m : scanned_sys) {
            b_.on_mod_discovered(m);
        }
        for (const auto& m : scanned_user) {
            b_.on_mod_discovered(m);
        }
    }

    const bool safe_mode = b_.crash_guard && b_.crash_guard->in_safe_mode();
    summary.safe_mode = safe_mode;
    summary.safe_mode_exit_scheduled = b_.crash_guard && b_.crash_guard->safe_mode_exit_scheduled();

    std::vector<ModRuntimeState> next_states;
    std::vector<std::string> newly_sys_mounted;
    std::vector<std::string> newly_user_mounted;

    // 3. Process protected built-in system mods (ALWAYS enabled & active, even in Safe Mode!)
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

        if (include_protected_system_mods) {
            bool ok = true;
            std::string err;
            if (b_.main_thread) b_.main_thread->begin_mod_generation(m.id);
            mount_mod_assets(m);
            ok = load_script_entries(m, err);
            st.loaded = ok;
            if (!ok) {
                teardown_mod_resources(m.id);
                st.last_error = err;
                if (b_.logger) {
                    b_.logger->log(ARK_LOG_ERROR, "HotReload",
                                   "Built-in system mod failed (" + m.id + "): " + err);
                }
            } else {
                newly_sys_mounted.push_back(m.id);
                ++summary.loaded;
            }
        } else {
            // Already running in the live VM
            st.loaded = true;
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
    std::unordered_set<std::string> native_candidates;
    std::unordered_map<std::string, core::ModManifest> scanned_manifest_map;
    for (const auto& m : scanned_user) {
        const bool collides_existing = std::any_of(
            next_states.begin(), next_states.end(),
            [&](const ModRuntimeState& s) { return s.id == m.id; });
        if (collides_existing) continue;
        scanned_manifest_map.insert_or_assign(m.id, m);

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
            st.requires_restart = !st.enabled || st.quarantined || st.awaiting_consent || st.incompatible_api;
            if (!m.has_lua_entry() || !st.quarantined) {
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
            if (st.is_native_binary) native_candidates.insert(m.id);
        }
        next_states.push_back(std::move(st));
    }

    summary.discovered = next_states.size();

    // 5. Resolve user mod dependency order & enforce sandbox mode
    const bool native_needs_offline = std::any_of(active_native.begin(), active_native.end(),
        [&](const auto& mod) {
            return mod.second.requires_offline_sandbox(server_is_official, edit_mods_copy.contains(mod.first));
        });
    ArkSandboxMode eff_sandbox = native_needs_offline ? ARK_SANDBOX_OFFLINE : ARK_SANDBOX_STANDARD;

    bool cap_graph_dirty = false;
    if (!safe_mode && !user_candidates.empty()) {
        std::vector<core::ProvidedDependency> provided_deps;
        std::unordered_set<std::string> provided_ids;
        if (b_.query_host_dependencies) {
            for (auto& hd : b_.query_host_dependencies()) {
                if (!hd.id.empty() && provided_ids.insert(hd.id).second) {
                    provided_deps.push_back(std::move(hd));
                }
            }
        } else if (b_.module_registry) {
            for (const auto& node : b_.module_registry->capability_graph().modules) {
                if (node.module_id.empty() || !provided_ids.insert(node.module_id).second) continue;
                core::ProvidedDependency dep{};
                dep.id = node.module_id;
                dep.version = b_.loader_api_version;
                dep.active = node.is_active();
                dep.unavailable_reason = node.reason.empty() && !dep.active
                    ? std::string(module_activation_state_name(node.state))
                    : node.reason;
                provided_deps.push_back(std::move(dep));
            }
        }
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
            if (b_.logger) {
                b_.logger->log(ARK_LOG_WARN, "HotReload",
                               "Mod '" + rej.id + "' skipped: " + rej.reason);
            }
            for (auto& st : next_states) {
                if (st.id == rej.id) {
                    if (!st.native_active) {
                        st.loaded = false;
                    }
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
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(eff_sandbox);
        if (sb_cb) sb_cb(eff_sandbox);

        const uint32_t provided_abi = core::ModManifest::current_c_abi_version();
        std::unordered_map<std::string, std::string> failed_in_pass;

        for (const auto& mod : plan.ordered_mods) {
            const bool native_already_active = active_native.contains(mod.id);
            if (native_already_active && !mod.has_lua_entry()) {
                const auto state = std::ranges::find(next_states, mod.id, &ModRuntimeState::id);
                if (state != next_states.end() && state->enabled && !state->requires_restart) {
                    mount_mod_assets(mod);
                    newly_user_mounted.push_back(mod.id);
                }
                continue;
            }

            if (b_.crash_guard) b_.crash_guard->set_active_loading_mod(mod.id);
            const bool native_mod = native_candidates.contains(mod.id) && !native_already_active;
            core::CrashBreadcrumb::Scope load_bc(mod.id, native_mod ? "boot.load_native" : "boot.load_script");

            std::string failed_dep_id;
            std::string failed_dep_reason;
            for (const auto& dep : mod.dependencies) {
                if (const auto fit = failed_in_pass.find(dep.id); fit != failed_in_pass.end()) {
                    failed_dep_id = dep.id;
                    failed_dep_reason = fit->second;
                    break;
                }
            }
            bool mod_ok = failed_dep_id.empty();
            const bool dependency_failed = !failed_dep_id.empty();
            bool degraded_missing_bindings = false;
            std::string mod_err;
            NativeExtensionPreflightResult native_pre{};
            const bool track_native_cap =
                native_mod && b_.module_registry &&
                (mod.manifest_version >= 3 || !mod.provided_capabilities.empty() ||
                 !mod.required_binding_keys.empty());

            if (mod_ok && native_mod) {
                std::unordered_set<std::string> active_ext_ids;
                active_ext_ids.reserve(active_native.size() + newly_user_mounted.size() + provided_deps.size());
                for (const auto& [nid, _] : active_native) active_ext_ids.insert(nid);
                for (const auto& uid : newly_user_mounted) active_ext_ids.insert(uid);
                for (const auto& pd : provided_deps) {
                    if (pd.active) active_ext_ids.insert(pd.id);
                }

                native_pre = evaluate_native_extension_preflight(
                    mod, provided_abi, b_.loader_api_version, b_.module_registry, active_ext_ids);
                if (!native_pre.ok) {
                    mod_ok = false;
                    mod_err = native_pre.error;
                    degraded_missing_bindings =
                        (native_pre.state == ModuleActivationState::DegradedMissingBindings);
                    if (track_native_cap) {
                        b_.module_registry->record_external_capability_node(
                            make_native_extension_capability_node(mod, native_pre, native_pre.state));
                        cap_graph_dirty = true;
                    }
                }
            }

            bool native_started_this_pass = false;
            bool dcl_awaiting_opt_in = false;
            if (mod_ok) {
                if (b_.main_thread) b_.main_thread->begin_mod_generation(mod.id);
                mount_mod_assets(mod);
                if (native_mod) {
                    if (b_.load_native_mod) {
                        mod_ok = b_.load_native_mod(mod, mod_err);
                    } else {
                        mod_ok = false;
                    }
                    if (!mod_ok && b_.supports_private_native_dcl && b_.load_private_dcl_native_mod) {
                        const fs::path priv_dir = b_.private_files_dir.empty()
                                                      ? core::path_from_utf8(effective_base_files_dir())
                                                      : core::path_from_utf8(b_.private_files_dir);
                        const bool has_att =
                            !priv_dir.empty() && data::PrivateNativeDclStore::has_attestation(priv_dir, mod.id);
                        if (!allow_unbundled_native) {
                            if (has_att) {
                                dcl_awaiting_opt_in = true;
                                mod_err = "Unbundled signed native extension requires enabling "
                                          "'Allow unbundled signed native extensions (High Risk)' and restarting";
                            } else if (mod_err.empty()) {
                                mod_err = "Unbundled native extension is disabled (opt-in required)";
                            }
                        } else {
                            std::string dcl_err;
                            const auto store = build_trust_store(
                                trusted_pubs_copy, effective_base_files_dir(), dcl_err);
                            if (!store) {
                                mod_err = dcl_err;
                            } else {
                                const auto staged = data::PrivateNativeDclStore::verify_and_stage(
                                    priv_dir, mod, *store, b_.native_abi, b_.loader_api_version, &dcl_err);
                                if (!staged) {
                                    mod_err = dcl_err;
                                } else {
                                    mod_err.clear();
                                    mod_ok = b_.load_private_dcl_native_mod(
                                        mod, staged->staged_path, staged->sha256, mod_err);
                                }
                            }
                        }
                    }
                    native_started_this_pass = mod_ok;
                }
                if (mod_ok) mod_ok = load_script_entries(mod, mod_err);
            } else if (mod_err.empty()) {
                mod_err = failed_dep_reason.empty()
                    ? ("Required dependency '" + failed_dep_id + "' did not start")
                    : ("Required dependency '" + failed_dep_id + "' did not start (" + failed_dep_reason + ")");
                if (track_native_cap) {
                    NativeExtensionPreflightResult dep_pre{};
                    dep_pre.state = ModuleActivationState::DegradedHookFailed;
                    dep_pre.error = mod_err;
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(mod, dep_pre, ModuleActivationState::DegradedHookFailed));
                    cap_graph_dirty = true;
                }
            }

            if (b_.crash_guard) b_.crash_guard->clear_active_loading_mod();

            if (!mod_ok) {
                failed_in_pass[mod.id] = mod_err;
                teardown_mod_resources(mod.id);
                bool native_still_active = false;
                if (native_started_this_pass) {
                    const bool revoked = b_.shutdown_native_mod && b_.shutdown_native_mod(mod.id);
                    if (!revoked) {
                        active_native.emplace(mod.id, mod);
                        native_still_active = true;
                        mod_err = "Lua entry failed while native plugin remains active (restart required): " +
                                  mod_err;
                    }
                } else if (native_already_active) {
                    native_still_active = true;
                    mod_err = "Lua entry failed while native plugin remains active (restart required): " + mod_err;
                }
                if (track_native_cap && !degraded_missing_bindings) {
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(
                            mod, native_pre, ModuleActivationState::DegradedHookFailed, mod_err));
                    cap_graph_dirty = true;
                }
                const bool should_quarantine =
                    !degraded_missing_bindings && !dependency_failed && !dcl_awaiting_opt_in;
                if (should_quarantine && b_.crash_guard) {
                    b_.crash_guard->record_mod_error(mod.id, mod_err, true);
                }
                for (auto& st : next_states) {
                    if (st.id == mod.id) {
                        if (st.loaded && summary.loaded > 0) --summary.loaded;
                        st.loaded = false;
                        st.native_active = native_still_active;
                        st.requires_restart = native_still_active || dcl_awaiting_opt_in;
                        st.quarantined = should_quarantine;
                        st.last_error = mod_err;
                        if (should_quarantine) ++summary.quarantined;
                        break;
                    }
                }
            } else {
                if (native_mod) {
                    active_native.emplace(mod.id, mod);
                }
                if (track_native_cap) {
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(mod, native_pre, ModuleActivationState::Active));
                    if (!mod.provided_capabilities.empty() && b_.registry_port) {
                        b_.registry_port->add_host_capabilities(mod.provided_capabilities);
                    }
                    cap_graph_dirty = true;
                }
                newly_user_mounted.push_back(mod.id);
                if (!native_already_active) {
                    ++summary.loaded;
                }
                for (auto& st : next_states) {
                    if (st.id == mod.id) {
                        st.loaded = true;
                        st.native_active = (native_mod || native_already_active);
                        st.last_error.clear();
                        break;
                    }
                }
            }
        }
    }

    if (cap_graph_dirty && b_.on_capability_graph_changed) {
        b_.on_capability_graph_changed();
    }

    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    {
        std::lock_guard lock(mutex_);
        mods_ = std::move(next_states);
        known_manifests_ = std::move(scanned_manifest_map);
        mounted_user_mod_ids_ = std::move(newly_user_mounted);
        active_native_mods_ = std::move(active_native);
        if (include_protected_system_mods) {
            mounted_system_mod_ids_ = std::move(newly_sys_mounted);
        }
        eff_sandbox = recompute_all_sandbox_policies_locked();
    }

    if (b_.script_engine) b_.script_engine->set_sandbox_mode(eff_sandbox);
    if (sb_cb) sb_cb(eff_sandbox);
    summary.effective_sandbox = eff_sandbox;
    return summary;
}


SingleReloadResult HotReloadManager::reload_mod(std::string_view mod_id) {
    SingleReloadResult result{};
    if (mod_id.empty()) {
        result.error = "Empty mod_id";
        return result;
    }

    const std::string target_id(mod_id);
    std::vector<std::string> prev_mounted;
    std::vector<std::string> sys_mounted;
    std::unordered_map<std::string, bool> overrides_copy;
    std::unordered_map<std::string, uint32_t> consents_copy;
    std::unordered_map<std::string, core::ModManifest> active_native;
    std::unordered_map<std::string, ModRuntimeState> prev_state_map;
    bool server_is_official = true;
    ArkSandboxMode prev_sandbox = ARK_SANDBOX_STANDARD;
    SandboxChangedCallback sb_cb;

    {
        std::lock_guard lock(mutex_);
        server_is_official = server_is_official_;
        if (target_id == kBuiltinModManagerId) {
            result.error = "Cannot hot-reload protected system mod: " + target_id;
            result.effective_sandbox = sandbox_mode_;
            return result;
        }
        for (const auto& m : mods_) {
            prev_state_map[m.id] = m;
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
        prev_mounted = mounted_user_mod_ids_;
        sys_mounted = mounted_system_mod_ids_;
        overrides_copy = toggle_overrides_;
        consents_copy = granted_consents_;
        active_native = active_native_mods_;
        prev_sandbox = sandbox_mode_;
        sb_cb = sandbox_cb_;
    }

    if (in_safe_mode()) {
        result.error = "Cannot reload user mods while in Safe Mode";
        result.effective_sandbox = prev_sandbox;
        return result;
    }

    // 1. Fresh scan of mods_root_dir to capture any disk edits to mod.json or entry_script
    std::vector<std::string> warnings;
    auto scanned = b_.mods_root_dir.empty()
                       ? std::vector<core::ModManifest>{}
                       : ModScanner::scan_directory(b_.mods_root_dir, &warnings, /*include_disabled=*/true);
    if (b_.logger) {
        for (const auto& w : warnings) {
            b_.logger->log(ARK_LOG_WARN, "HotReload", w);
        }
    }

    std::unordered_set<std::string> sys_set(sys_mounted.begin(), sys_mounted.end());
    sys_set.insert(std::string(kBuiltinModManagerId));

    std::unordered_map<std::string, core::ModManifest> disk_manifests;
    for (auto& m : scanned) {
        if (sys_set.contains(m.id) || is_reserved_system_mod_id(m.id)) continue;
        disk_manifests.insert_or_assign(m.id, std::move(m));
    }

    const std::unordered_set<std::string> prev_mounted_set(prev_mounted.begin(), prev_mounted.end());
    const bool target_on_disk = disk_manifests.contains(target_id);
    if (!target_on_disk && !prev_mounted_set.contains(target_id) && !prev_state_map.contains(target_id)) {
        result.error = "Mod not found: " + target_id;
        result.effective_sandbox = prev_sandbox;
        return result;
    }
    if (target_on_disk && disk_manifests.at(target_id).is_native_entry()) {
        result.requires_restart = true;
        result.error = "Native binary mods require app restart to reload: " + target_id;
        result.effective_sandbox = prev_sandbox;
        return result;
    }

    auto is_enabled = [&](const std::string& id) -> bool {
        auto it = overrides_copy.find(id);
        if (it != overrides_copy.end()) return it->second;
        auto dit = disk_manifests.find(id);
        return (dit != disk_manifests.end()) ? dit->second.default_enabled : true;
    };
    auto is_quarantined = [&](const std::string& id) -> bool {
        return b_.crash_guard && b_.crash_guard->is_quarantined(id);
    };

    const bool target_will_run = target_on_disk && is_enabled(target_id) && !is_quarantined(target_id);

    // 2. Compute transitive dependent closure of target_id; unrelated running mods stay untouched!
    std::unordered_set<std::string> affected_set;
    affected_set.insert(target_id);
    std::vector<std::string> bfs_queue{target_id};
    for (size_t qi = 0; qi < bfs_queue.size(); ++qi) {
        const std::string cur = bfs_queue[qi];
        const auto cur_it = disk_manifests.find(cur);
        for (const auto& [cand_id, m] : disk_manifests) {
            if (affected_set.contains(cand_id) || m.is_native_entry() || active_native.contains(cand_id)) {
                continue;
            }
            const bool depends_on_cur = std::any_of(
                m.dependencies.begin(), m.dependencies.end(),
                [&](const core::ModDependency& dep) { return dep.id == cur; });
            if (depends_on_cur) {
                if (prev_mounted_set.contains(cand_id) ||
                    (target_will_run && is_enabled(cand_id) && !is_quarantined(cand_id))) {
                    affected_set.insert(cand_id);
                    bfs_queue.push_back(cand_id);
                }
                continue;
            }
            const bool cand_incompat_cur = std::any_of(
                m.incompatibilities.begin(), m.incompatibilities.end(),
                [&](const core::ModIncompatibility& inc) { return inc.id == cur; });
            const bool cur_incompat_cand = cur_it != disk_manifests.end() && std::any_of(
                cur_it->second.incompatibilities.begin(), cur_it->second.incompatibilities.end(),
                [&](const core::ModIncompatibility& inc) { return inc.id == cand_id; });
            if (cand_incompat_cur || cur_incompat_cand) {
                if (prev_mounted_set.contains(cand_id) ||
                    (is_enabled(cand_id) && !is_quarantined(cand_id))) {
                    affected_set.insert(cand_id);
                    bfs_queue.push_back(cand_id);
                }
            }
        }
    }

    std::vector<std::string> unaffected_mounted;
    unaffected_mounted.reserve(prev_mounted.size());
    for (const auto& mid : prev_mounted) {
        if (!affected_set.contains(mid)) {
            unaffected_mounted.push_back(mid);
        }
    }
    result.unaffected_ids = unaffected_mounted;

    // 3. Tear down ONLY mounted mods in affected_set in reverse load order (dependents before dependencies)
    for (auto it = prev_mounted.rbegin(); it != prev_mounted.rend(); ++it) {
        if (affected_set.contains(*it)) {
            teardown_mod_resources(*it);
        }
    }
    if (b_.script_engine) {
        b_.script_engine->collect_garbage();
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    // 4. Filter enabled/non-quarantined/manifest-gated reload candidates
    std::unordered_set<std::string> reload_candidate_ids;
    std::unordered_map<std::string, std::string> skipped_reason;
    auto consent_for = [&](const std::string& id) -> uint32_t {
        auto it = consents_copy.find(id);
        return (it != consents_copy.end()) ? it->second : ARK_CAP_NONE;
    };
    for (const auto& aid : affected_set) {
        if (!disk_manifests.contains(aid)) continue;
        if (!is_enabled(aid) || is_quarantined(aid)) continue;
        ModRuntimeState gate_probe{};
        evaluate_manifest_gate(disk_manifests.at(aid), consent_for(aid), false, gate_probe);
        if (gate_probe.incompatible_api || gate_probe.awaiting_consent) {
            skipped_reason[aid] = gate_probe.last_error;
            continue;
        }
        reload_candidate_ids.insert(aid);
    }

    // 5. Build shared ProvidedDependency set (host-provided extensions/modules + already-live
    //    unaffected/native mods + inactive disk mods) and run ModResolver::resolve_partial()
    //    so cold boot, full reload, and single-mod reload share identical dependency semantics.
    std::vector<core::ProvidedDependency> provided_deps;
    std::unordered_set<std::string> provided_ids;
    if (b_.query_host_dependencies) {
        for (auto& hd : b_.query_host_dependencies()) {
            if (!hd.id.empty() && provided_ids.insert(hd.id).second) {
                provided_deps.push_back(std::move(hd));
            }
        }
    } else if (b_.module_registry) {
        for (const auto& node : b_.module_registry->capability_graph().modules) {
            if (node.module_id.empty() || !provided_ids.insert(node.module_id).second) continue;
            core::ProvidedDependency dep{};
            dep.id = node.module_id;
            dep.version = b_.loader_api_version;
            dep.active = node.is_active();
            dep.unavailable_reason = node.reason.empty() && !dep.active
                ? std::string(module_activation_state_name(node.state))
                : node.reason;
            provided_deps.push_back(std::move(dep));
        }
    }
    for (const auto& [nid, nm] : active_native) {
        if (reload_candidate_ids.contains(nid) || !provided_ids.insert(nid).second) continue;
        provided_deps.push_back(core::ProvidedDependency{nid, nm.version, true, {}});
    }
    for (const auto& uid : unaffected_mounted) {
        if (reload_candidate_ids.contains(uid) || !provided_ids.insert(uid).second) continue;
        core::SemVer ver{0, 0, 0};
        if (auto dit = disk_manifests.find(uid); dit != disk_manifests.end()) {
            ver = dit->second.version;
        } else if (auto pit = prev_state_map.find(uid); pit != prev_state_map.end()) {
            ver = core::SemVer::parse(pit->second.version).value_or(core::SemVer{0, 0, 0});
        }
        provided_deps.push_back(core::ProvidedDependency{uid, ver, true, {}});
    }
    for (const auto& [did, dm] : disk_manifests) {
        if (reload_candidate_ids.contains(did) || !provided_ids.insert(did).second) continue;
        core::ProvidedDependency dep{};
        dep.id = did;
        dep.version = dm.version;
        dep.active = false;
        if (!is_enabled(did)) {
            dep.unavailable_reason = "Disabled";
        } else if (is_quarantined(did)) {
            const auto q = b_.crash_guard ? b_.crash_guard->quarantine_info(did) : std::nullopt;
            dep.unavailable_reason = (q && !q->reason.empty()) ? ("Quarantined: " + q->reason) : "Quarantined";
        } else if (auto sit = skipped_reason.find(did); sit != skipped_reason.end()) {
            dep.unavailable_reason = sit->second;
        } else {
            dep.unavailable_reason = "Not active";
        }
        provided_deps.push_back(std::move(dep));
    }

    std::vector<core::ModManifest> resolve_candidates;
    resolve_candidates.reserve(reload_candidate_ids.size());
    for (const auto& rid : reload_candidate_ids) {
        resolve_candidates.push_back(disk_manifests.at(rid));
    }

    std::vector<std::string> newly_reloaded;
    std::unordered_map<std::string, std::string> failed_ids;
    std::unordered_map<std::string, std::string> error_by_id = skipped_reason;
    std::unordered_set<std::string> newly_quarantined;

    result.ok = true;
    if (!resolve_candidates.empty()) {
        auto plan = core::ModResolver::resolve_partial(
            resolve_candidates, provided_deps,
            b_.loader_api_version, core::ModManifest::current_c_abi_version(), server_is_official);

        for (const auto& rej : plan.rejected_mods) {
            failed_ids[rej.id] = rej.reason;
            error_by_id[rej.id] = rej.reason;
            if (rej.id == target_id) {
                result.ok = false;
                result.error = rej.reason;
            }
        }

        const ArkSandboxMode pre_sandbox =
            plan.offline_sandbox_required ? ARK_SANDBOX_OFFLINE : ARK_SANDBOX_STANDARD;
        if (pre_sandbox == ARK_SANDBOX_OFFLINE && prev_sandbox != ARK_SANDBOX_OFFLINE) {
            if (b_.script_engine) b_.script_engine->set_sandbox_mode(pre_sandbox);
            if (sb_cb) sb_cb(pre_sandbox);
        }

        for (const auto& mod : plan.ordered_mods) {
            if (!reload_candidate_ids.contains(mod.id)) continue;

            std::string failed_dep;
            std::string failed_dep_reason;
            for (const auto& dep : mod.dependencies) {
                if (const auto fit = failed_ids.find(dep.id); fit != failed_ids.end()) {
                    failed_dep = dep.id;
                    failed_dep_reason = fit->second;
                    break;
                }
            }
            if (!failed_dep.empty()) {
                const std::string err_msg = failed_dep_reason.empty()
                    ? ("Required dependency '" + failed_dep + "' did not start")
                    : ("Required dependency '" + failed_dep + "' did not start (" + failed_dep_reason + ")");
                failed_ids[mod.id] = err_msg;
                error_by_id[mod.id] = err_msg;
                if (mod.id == target_id) {
                    result.ok = false;
                    result.error = err_msg;
                }
                continue;
            }

            if (b_.crash_guard) b_.crash_guard->set_active_loading_mod(mod.id);
            core::CrashBreadcrumb::Scope reload_bc(mod.id, "reload.load_script");
            bool mod_ok = true;
            std::string mod_err;
            if (b_.main_thread) b_.main_thread->begin_mod_generation(mod.id);
            mount_mod_assets(mod);
            mod_ok = load_script_entries(mod, mod_err);
            if (b_.crash_guard) b_.crash_guard->clear_active_loading_mod();

            if (!mod_ok) {
                teardown_mod_resources(mod.id);
                if (b_.script_engine) b_.script_engine->collect_garbage();
                if (b_.crash_guard) {
                    b_.crash_guard->record_mod_error(mod.id, mod_err, true);
                }
                failed_ids[mod.id] = mod_err;
                newly_quarantined.insert(mod.id);
                error_by_id[mod.id] = mod_err;
                if (mod.id == target_id) {
                    result.ok = false;
                    result.error = mod_err;
                }
            } else {
                newly_reloaded.push_back(mod.id);
                result.reloaded_ids.push_back(mod.id);
            }
        }
    } else if (target_will_run && skipped_reason.contains(target_id)) {
        result.ok = false;
        result.error = skipped_reason.at(target_id);
    }

    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    // 6. Commit updated runtime state & recompute effective sandbox mode across all live mods
    std::unordered_set<std::string> newly_reloaded_set(newly_reloaded.begin(), newly_reloaded.end());
    ArkSandboxMode final_sandbox = ARK_SANDBOX_STANDARD;
    {
        std::lock_guard lock(mutex_);
        // Update or insert ModRuntimeState for every mod in affected_set
        for (const auto& aid : affected_set) {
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
            st.quarantined = newly_quarantined.contains(aid) || is_quarantined(aid);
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
            } else if (st.quarantined && b_.crash_guard) {
                if (auto q = b_.crash_guard->quarantine_info(aid)) st.last_error = q->reason;
            }
            if (it != mods_.end()) {
                *it = std::move(st);
            } else {
                mods_.push_back(std::move(st));
            }
        }

        mounted_user_mod_ids_ = unaffected_mounted;
        mounted_user_mod_ids_.insert(mounted_user_mod_ids_.end(), newly_reloaded.begin(), newly_reloaded.end());

        final_sandbox = recompute_all_sandbox_policies_locked();
    }

    if (b_.script_engine) b_.script_engine->set_sandbox_mode(final_sandbox);
    if (sb_cb) sb_cb(final_sandbox);
    result.effective_sandbox = final_sandbox;
    return result;
}

bool HotReloadManager::set_mod_enabled(std::string_view mod_id, bool enabled, std::string* out_error) {
    const std::string id(mod_id);
    bool is_native = false;
    {
        std::lock_guard install_lock(install_mutex_);
        if (pending_committed_install_) (void)recover_interrupted_installs_locked();
        std::lock_guard lock(mutex_);
        const auto mod = std::find_if(mods_.begin(), mods_.end(),
                                      [&](const auto& m) { return m.id == id; });
        if (mod == mods_.end() || mod->protected_mod) {
            if (out_error) *out_error = "Mod not found or protected";
            return false;
        }
        if (pending_committed_install_) {
            return report_state_write_error_locked(id, "An installation is waiting for mod state to be saved", out_error);
        }

        const auto before = toggle_overrides_.find(id);
        const auto previous = before == toggle_overrides_.end() ? std::nullopt
                                                                : std::optional<bool>(before->second);
        toggle_overrides_[id] = enabled;
        const auto saved = save_toggle_overrides_locked();
        if (!saved.ok()) {
            if (previous) toggle_overrides_[id] = *previous;
            else toggle_overrides_.erase(id);
            return report_state_write_error_locked(id, saved.error().context, out_error);
        }

        state_write_errors_.erase(id);
        mod->enabled = enabled;
        is_native = mod->is_native_binary;
        if (is_native) mod->requires_restart = true;
    }
    if (enabled && b_.crash_guard) (void)b_.crash_guard->clear_quarantine(id);
    if (!is_native) {
        (void)reload_mod(id);
    } else if (!enabled && b_.vfs) {
        b_.vfs->unmount_mod(id);
    }
    return true;
}


bool HotReloadManager::rollback_and_quarantine(std::string_view mod_id, std::string_view reason) {
    if (mod_id.empty()) return false;
    bool had_active_native = false;
    {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            if (m.id != mod_id) continue;
            if (m.protected_mod) return false;
            had_active_native = m.native_active || active_native_mods_.contains(m.id);
            break;
        }
        if (!had_active_native) {
            had_active_native = active_native_mods_.contains(std::string(mod_id));
        }
    }

    teardown_mod_resources(mod_id);
    bool native_still_active = false;
    if (had_active_native) {
        const bool revoked = b_.shutdown_native_mod && b_.shutdown_native_mod(mod_id);
        native_still_active = !revoked;
    }
    if (b_.script_engine) {
        b_.script_engine->collect_garbage();
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }
    const std::string effective_reason = native_still_active
        ? ("Quarantined while native plugin remains active (restart required): " + std::string(reason))
        : std::string(reason);
    if (b_.crash_guard) {
        b_.crash_guard->record_mod_error(mod_id, effective_reason, true);
    }
    ArkSandboxMode next_sandbox = ARK_SANDBOX_STANDARD;
    SandboxChangedCallback sb_cb;
    bool sandbox_changed = false;
    {
        std::lock_guard lock(mutex_);
        if (had_active_native && !native_still_active) {
            active_native_mods_.erase(std::string(mod_id));
        }
        for (auto& m : mods_) {
            if (m.id == mod_id) {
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
                break;
            }
        }
        mounted_user_mod_ids_.erase(
            std::remove(mounted_user_mod_ids_.begin(), mounted_user_mod_ids_.end(), std::string(mod_id)),
            mounted_user_mod_ids_.end());
        const ArkSandboxMode prev_sb = sandbox_mode_;
        next_sandbox = recompute_all_sandbox_policies_locked();
        if (next_sandbox != prev_sb) {
            sandbox_changed = true;
            sb_cb = sandbox_cb_;
        }
    }
    if (sandbox_changed) {
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(next_sandbox);
        if (sb_cb) sb_cb(next_sandbox);
    }
    return true;
}


ReloadSummary HotReloadManager::reset_safe_mode_and_reload() {
    const bool was_safe_mode = b_.crash_guard && b_.crash_guard->in_safe_mode();
    if (b_.crash_guard) {
        b_.crash_guard->exit_safe_mode();
    }
    ReloadSummary summary = reload_all_mods();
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
    struct Candidate {
        std::string id;
        fs::file_time_type mtime = fs::file_time_type::min();
        bool is_native = false;
    };

    std::unordered_map<std::string, bool> overrides_copy;
    bool had_live_mods = false;
    {
        std::lock_guard lock(mutex_);
        overrides_copy = toggle_overrides_;
        had_live_mods = !mods_.empty();
    }

    auto is_enabled = [&](const std::string& id, bool default_en) -> bool {
        auto it = overrides_copy.find(id);
        return (it != overrides_copy.end()) ? it->second : default_en;
    };

    std::vector<Candidate> candidates;
    if (!b_.mods_root_dir.empty()) {
        auto scanned = ModScanner::scan_directory(b_.mods_root_dir, nullptr, /*include_disabled=*/true);
        for (const auto& m : scanned) {
            if (m.id.empty() || m.id == kBuiltinModManagerId) continue;
            if (!is_enabled(m.id, m.default_enabled)) continue;
            const std::string dir = derive_mod_dir(m);
            const fs::file_time_type mtime =
                dir.empty() ? fs::file_time_type::min() : newest_mod_mtime(core::path_from_utf8(dir));
            candidates.push_back(Candidate{m.id, mtime, m.is_native_entry()});
        }
    }
    if (candidates.empty()) {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            if (m.protected_mod || !m.enabled) continue;
            const fs::file_time_type mtime =
                m.mod_dir.empty() ? fs::file_time_type::min() : newest_mod_mtime(core::path_from_utf8(m.mod_dir));
            candidates.push_back(Candidate{m.id, mtime, m.is_native_binary});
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
        std::lock_guard install_lock(install_mutex_);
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

    if (had_live_mods && !winner.is_native) {
        (void)reload_mod(winner.id);
    }
    if (out_disabled_id) *out_disabled_id = winner.id;
    return true;
}


} // namespace ark::runtime
