#include "host/host_registrations.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_set>

#include "ark/core/aot_static_bridge.hpp"
#include "ark/core/binding_profile.hpp"
#include "ark/core/fs_utf8.hpp"
#include "host/builtin_mod_bundle.hpp"
#include "host/runtime_host.hpp"
#include "host/runtime_services_port.hpp"
#include "host/vfs_cache_port.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "script_host/lua_script_host.hpp"
#include "storage_service/mod_storage_port.hpp"
#include "storage_service/settings_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

void configure_manager_callbacks(HotReloadConfig& hrc, LuaScriptHost& lua, bool provision_builtin,
                                 core::ArkLoader& loader, core::IBinaryImage& image, IVfsCachePort* cache,
                                 IUiBridgePort* ui, ISettingsPort* settings, IModStoragePort* storage,
                                 const std::vector<core::ModManifest>& extensions) {
    if (provision_builtin) {
        const auto& base = hrc.private_files_dir.empty() ? hrc.base_files_dir : hrc.private_files_dir;
        const auto builtin_cache = core::path_from_utf8(base) / "cache" / "builtin_mods";
        const auto manager_root = builtin_cache / "ark.mod_manager";
        std::string manifest_json;
        if (read_builtin_mod_file("ark.mod_manager/mod.json", manifest_json)) {
            const auto directory = core::path_to_generic_utf8(manager_root);
            if (auto manager = ModScanner::parse_manifest_json(manifest_json, directory, nullptr)) {
                if (!extract_builtin_mods(core::path_to_generic_utf8(builtin_cache), true, true)) {
                    manager->manifest.asset_root.clear();
                }
                hrc.embedded_manager = std::move(manager->manifest);
            }
        }
        lua.set_embedded_manager_reader(&read_builtin_mod_file);
        hrc.load_embedded_manager = [&lua](int32_t priority, std::string& error) {
            std::string script;
            if (!read_builtin_mod_file("ark.mod_manager/main.lua", script)) {
                error = "Embedded Mod Manager entry unavailable";
                return false;
            }
            return lua.execute_script("ark.mod_manager", priority, script, &error);
        };
    }
    hrc.query_platform_security = [query = std::move(hrc.query_platform_security), &image,
                                   plat = hrc.platform, arch = hrc.native_abi,
                                   dcl_avail = hrc.supports_private_native_dcl] {
        PlatformSecurityStatus st = query ? query() : PlatformSecurityStatus{};
        if (st.platform.empty() || st.platform == "unknown") st.platform = plat;
        if (st.native_abi.empty()) st.native_abi = arch;
        if (dcl_avail) st.private_dcl_available = true;
        const auto* bridge = image.aot_bridge();
        st.aot_static_bridge = bridge && bridge->valid();
        return st;
    };
    hrc.has_native_instance = [&loader](const core::OwnerToken& owner) { return loader.has_native_instance(owner); };
    hrc.shutdown_native_mod = [&loader](std::string_view mod_id) { return loader.shutdown_native_mod(mod_id); };
    hrc.query_host_dependencies = [source = hrc.published_capabilities, &extensions]() -> std::vector<core::ProvidedDependency> {
        std::vector<core::ProvidedDependency> out;
        const auto view = source ? source->load() : nullptr;
        if (!view) return out;
        const auto& graph = *view;
        std::unordered_set<std::string> seen;
        for (const auto& mf : extensions) {
            if (mf.id.empty() || !seen.insert(mf.id).second) continue;
            core::ProvidedDependency dep{};
            dep.id = mf.id;
            dep.version = mf.version;
            if (const auto* node = graph.find_module(mf.id)) {
                dep.active = node->is_active();
                dep.unavailable_reason = node->reason;
                if (!dep.active && dep.unavailable_reason.empty()) {
                    dep.unavailable_reason = std::string(module_activation_state_name(node->state));
                }
            } else {
                dep.active = false;
                dep.unavailable_reason = "First-party extension not loaded";
            }
            out.push_back(std::move(dep));
        }
        for (const auto& node : graph.modules) {
            if (node.user_mod || node.module_id.empty() || !seen.insert(node.module_id).second) continue;
            core::ProvidedDependency dep{};
            dep.id = node.module_id;
            dep.version = core::ModManifest::current_loader_api_version();
            dep.active = node.is_active();
            dep.unavailable_reason = node.reason;
            if (!dep.active && dep.unavailable_reason.empty()) {
                dep.unavailable_reason = std::string(module_activation_state_name(node.state));
            }
            out.push_back(std::move(dep));
        }
        return out;
    };
    if (cache) hrc.purge_vfs_cache = [cache] { cache->purge_cache(); };
    if (ui) {
        hrc.on_mod_assets_mounted = [ui](std::string_view mod_id, std::string_view asset_root) {
            (void)ui->register_mod_spritesheets(mod_id, asset_root);
        };
    }
    if (settings) {
        hrc.on_mod_discovered = [settings](const core::ModManifest& manifest) {
            (void)settings->sync_declarative_mod_settings(manifest);
        };
        hrc.on_mod_deleted = [settings](std::string_view mod_id) {
            settings->clear_declarative_mod_settings(mod_id);
        };
    }
    hrc.on_backup_prepare = [settings, storage] {
        bool ok = !settings || settings->save_persisted();
        if (storage) ok = storage->save_all() && ok;
        return ok;
    };
    hrc.set_backup_writes_paused = [settings, storage](bool paused) {
        if (settings) settings->set_writes_paused(paused);
        if (storage) storage->set_writes_paused(paused);
    };
    hrc.on_backup_restored = [settings, storage] {
        if (settings) (void)settings->reload_from_disk();
        if (storage) storage->invalidate_cache();
    };
    hrc.binding_diagnostics = [&image] {
        using core::json::JsonObject;
        using core::json::JsonVal;
        const auto profile = image.binding_profile();
        const auto* bridge = image.aot_bridge();
        const bool bound = bridge && bridge->valid();
        size_t required = 0;
        size_t covered = 0;
        size_t disabled = 0;
        if (profile) {
            for (const auto& [_, symbol] : profile->symbols) disabled += symbol.disabled;
            for (const auto& [key, kind] : profile->aot_bridge_requirements) {
                if (kind != "inline") continue;
                ++required;
                const auto* symbol = profile->find_symbol(key);
                if (bound && symbol && !symbol->disabled &&
                    bridge->covers_inline(image.base_address() + symbol->rva)) ++covered;
            }
        }
        const auto source = profile ? std::string_view(profile->source) : std::string_view{};
        const bool known_source = source == "embedded" || source == "external" || source == "bundled" ||
                                  source == "relocated" || source == "unmatched";
        return JsonObject{
            {"aot_bridge", JsonVal{JsonObject{
                {"bound", JsonVal{bound}},
                {"abi_version", JsonVal{static_cast<double>(bound ? bridge->version() : 0)}},
                {"inline_required", JsonVal{static_cast<double>(required)}},
                {"inline_covered", JsonVal{static_cast<double>(covered)}},
                {"inline_hit_rate", required ? JsonVal{static_cast<double>(covered) / required} : JsonVal{nullptr}},
                {"gate_slots", JsonVal{static_cast<double>(bound ? bridge->gate_count() : 0)}},
                {"immediate_slots", JsonVal{static_cast<double>(bound ? bridge->imm_count() : 0)}},
            }}},
            {"arkbind_profile", JsonVal{JsonObject{
                {"source", JsonVal{std::string(known_source ? source : "unavailable")}},
                {"schema_version", JsonVal{static_cast<double>(profile ? profile->schema_version : 0)}},
                {"build_id_matches", JsonVal{profile && source != "unmatched" &&
                    !profile->build_id.empty() && profile->build_id == image.build_id()}},
                {"symbol_count", JsonVal{static_cast<double>(profile ? profile->symbols.size() : 0)}},
                {"disabled_symbol_count", JsonVal{static_cast<double>(disabled)}},
            }}},
        };
    };
}

ManagerCommands::ManagerCommands(ServiceLocator& services, IRuntimeServicesRegistryPort* facade,
                                 HotReloadConfig config)
    : services_(services), facade_(facade), crash_guard_(config.crash_guard), main_thread_(config.main_thread),
      logger_(config.logger), manager_(std::make_shared<HotReloadManager>(std::move(config))) {
    services_.provide(manager_.get());
    services_.provide(crash_guard_);
    if (facade_) {
        RuntimeServicesManagerOps mops{};
        mops.ctx = this;
        mops.get_crash_status = [](void* ctx, ArkCrashStatusSnapshot* out) -> bool {
            if (!ctx || !out) return false;
            auto* self = static_cast<ManagerCommands*>(ctx);
            std::memset(out, 0, sizeof(*out));
            out->struct_size = sizeof(*out);
            const auto st = self->crash_guard_ ? self->crash_guard_->status() : decltype(self->crash_guard_->status()){};
            const size_t q_count = self->crash_guard_ ? self->crash_guard_->quarantined_mods().size() : 0u;
            out->consecutive_crashes = static_cast<int32_t>(st.consecutive_crashes);
            out->last_crash_signal = static_cast<int32_t>(st.last_crash_signal);
            out->quarantined_count = static_cast<uint32_t>(q_count);
            out->safe_mode = st.safe_mode ? 1u : 0u;
            out->safe_mode_exit_scheduled = st.safe_mode_exit_scheduled ? 1u : 0u;
            out->targeted_quarantine_applied = st.targeted_quarantine_applied ? 1u : 0u;
            auto cp = [](char* dst, size_t cap, const std::string& src) {
                if (!dst || cap == 0) return;
                const size_t n = std::min(src.size(), cap - 1);
                if (n > 0) std::memcpy(dst, src.data(), n);
                dst[n] = '\0';
            };
            cp(out->last_culprit_mod, sizeof(out->last_culprit_mod), st.last_culprit_mod);
            cp(out->last_crash_phase, sizeof(out->last_crash_phase), st.last_crash_phase);
            cp(out->safe_mode_reason, sizeof(out->safe_mode_reason), st.safe_mode_reason);
            return true;
        };
        mops.install_profile_package = [](void* ctx, const char* amod_path, char* out_err, size_t out_err_cap) -> bool {
            auto* self = static_cast<ManagerCommands*>(ctx);
            if (!core::is_trusted_host_or_first_party()) {
                if (out_err && out_err_cap > 0) std::snprintf(out_err, out_err_cap, "Profile install requires trusted first-party or manager authority");
                return false;
            }
            if (!self || !self->manager_ || !amod_path || !amod_path[0]) {
                if (out_err && out_err_cap > 0) std::snprintf(out_err, out_err_cap, "Invalid profile package path");
                return false;
            }
            const auto res = self->manager_->install_profile_package(amod_path);
            if (!res.ok && out_err && out_err_cap > 0) {
                const size_t n = std::min(res.error.size(), out_err_cap - 1);
                if (n > 0) std::memcpy(out_err, res.error.data(), n);
                out_err[n] = '\0';
            }
            return res.ok;
        };
        mops.import_mod_archive = [](void* ctx, const char* archive_path, const char* display_name,
                                     uint32_t* out_imported_count, char* out_err, size_t out_err_cap) -> bool {
            auto* self = static_cast<ManagerCommands*>(ctx);
            if (!core::is_trusted_host_or_first_party()) {
                if (out_imported_count) *out_imported_count = 0;
                if (out_err && out_err_cap > 0) std::snprintf(out_err, out_err_cap, "Archive import requires trusted first-party or manager authority");
                return false;
            }
            if (!self || !self->manager_ || !archive_path || !archive_path[0]) {
                if (out_err && out_err_cap > 0) std::snprintf(out_err, out_err_cap, "Invalid archive path");
                return false;
            }
            const auto res = self->manager_->import_mod_archive(
                archive_path, display_name ? std::string_view(display_name) : std::string_view{});
            if (out_imported_count) *out_imported_count = static_cast<uint32_t>(res.imported_count);
            if (out_err && out_err_cap > 0) {
                std::snprintf(out_err, out_err_cap, "%s", !res.error.empty() ? res.error.c_str() :
                              res.requires_restart ? "Package installed. Restart required" : "");
            }
            return res.ok && res.imported_count > 0;
        };
        mops.import_async = [](void* ctx, const char* path, const char* display, bool profile,
                               ArkPackageResultFn cb, void* user_data) -> uint64_t {
            auto* self = static_cast<ManagerCommands*>(ctx);
            if (!core::is_trusted_host_or_first_party()) return 0;
            if (!self || !self->manager_ || !path || !*path || !cb) return 0;
            std::string error;
            return self->manager_->submit_import(path, [cb, user_data](const RequestReceipt& receipt) {
                const auto* r = std::any_cast<ArchiveImportResult>(&receipt.result);
                cb(receipt.id, r ? static_cast<uint32_t>(r->imported_count) : 0u,
                   r && r->ok, r && r->requires_restart,
                   r ? r->stage.c_str() : receipt.phase == RequestPhase::Unconfirmed ? "unconfirmed" : "import",
                   receipt.error.c_str(), user_data);
            }, error, display ? display : "", profile).id();
        };
        mops.reload_all = [](void* ctx) -> bool {
            auto* self = static_cast<ManagerCommands*>(ctx);
            if (!core::is_trusted_host_or_first_party()) return false;
            if (!self || !self->manager_) return false;
            const auto result = self->manager_->reload_all_mods();
            if (!result.error.empty() || result.busy || result.safe_mode || result.requires_restart || result.quarantined) return false;
            for (const auto& mod : self->manager_->list_mods()) {
                if (mod.enabled && (!mod.loaded || mod.requires_restart)) return false;
            }
            return true;
        };
        mops.query_mod_consent_status = [](void* ctx, const char* mod_id, ArkModConsentStatus* out) -> bool {
            auto* self = static_cast<ManagerCommands*>(ctx);
            if (!self || !self->manager_ || !mod_id || !mod_id[0] || !out ||
                out->struct_size < sizeof(ArkModConsentStatus)) {
                return false;
            }
            const uint32_t sz = out->struct_size;
            std::memset(out, 0, sizeof(ArkModConsentStatus));
            out->struct_size = sz;
            auto cp = [](char* dst, size_t cap, std::string_view src) {
                if (!dst || cap == 0) return;
                const size_t n = std::min(src.size(), cap - 1);
                if (n > 0) std::memcpy(dst, src.data(), n);
                dst[n] = '\0';
            };
            const std::string_view target_id(mod_id);
            for (const auto& mod : self->manager_->list_mods()) {
                if (mod.id != target_id) continue;
                out->installed = 1u;
                out->enabled = mod.enabled ? 1u : 0u;
                out->loaded = mod.loaded ? 1u : 0u;
                out->awaiting_consent = mod.awaiting_consent ? 1u : 0u;
                out->requires_restart = mod.requires_restart ? 1u : 0u;
                out->quarantined = mod.quarantined ? 1u : 0u;
                out->capabilities = mod.capabilities;
                out->granted_capabilities = mod.granted_capabilities;
                out->high_risk_capabilities = mod.high_risk_capabilities;
                cp(out->version, sizeof(out->version), mod.version);
                std::string pending_csv;
                for (size_t i = 0; i < mod.pending_permissions.size(); ++i) {
                    if (i > 0) pending_csv.push_back(',');
                    pending_csv.append(mod.pending_permissions[i]);
                }
                cp(out->pending_permissions, sizeof(out->pending_permissions), pending_csv);
                cp(out->last_error, sizeof(out->last_error), mod.last_error);
                return true;
            }
            return true;
        };
        facade_->register_manager_ops(mops);
    }
}

ManagerCommands::~ManagerCommands() {
    if (facade_) facade_->withdraw(this);
    services_.provide<CrashGuard>(nullptr);
    services_.provide<HotReloadManager>(nullptr);
}

EscapeHatchResult execute_manager_recovery(EscapeHatchAction action, std::string_view export_dest_path,
                                           CrashGuard* crash_guard, HotReloadManager* manager, core::ILogger* logger) {
    EscapeHatchResult res;
    switch (action) {
        case EscapeHatchAction::SafeModeRestart: {
            if (!crash_guard) {
                res.detail = "CrashGuard is not initialized";
                return res;
            }
            res.ok = crash_guard->schedule_one_shot_safe_mode("User triggered startup Escape Hatch");
            res.requires_restart = res.ok;
            res.detail = res.ok ? "One-shot Safe Mode scheduled for next launch"
                                : "Failed to persist one-shot Safe Mode flag";
            if (logger) {
                logger->log(res.ok ? ARK_LOG_WARN : ARK_LOG_ERROR, "EscapeHatch", res.detail);
            }
            return res;
        }
        case EscapeHatchAction::DisableRecentModAndRestart: {
            if (manager) {
                std::string disabled_id;
                std::string err;
                if (manager->disable_most_recent_mod(&disabled_id, &err)) {
                    res.ok = true;
                    res.requires_restart = true;
                    res.detail = "Disabled most recently modified mod: " + disabled_id;
                    if (logger) {
                        logger->log(ARK_LOG_WARN, "EscapeHatch", res.detail);
                    }
                    return res;
                }
            }
            if (crash_guard && crash_guard->schedule_disable_recent_mod("User triggered startup Escape Hatch")) {
                res.ok = true;
                res.requires_restart = true;
                res.detail = "Scheduled disabling most recently modified mod on next launch";
                if (logger) {
                    logger->log(ARK_LOG_WARN, "EscapeHatch", res.detail);
                }
                return res;
            }
            res.detail = "No enabled user mods to disable";
            return res;
        }
        case EscapeHatchAction::ExportLogs: {
            if (!manager) {
                res.detail = "HotReloadManager is not initialized";
                return res;
            }
            const auto bres = manager->export_boot_and_crash_logs(export_dest_path);
            res.ok = bres.ok;
            res.artifact_path = bres.archive_path;
            res.detail = bres.ok
                             ? ("Exported " + std::to_string(bres.file_count) + " diagnostic file(s) to " +
                                bres.archive_path)
                             : bres.error;
            if (logger) {
                logger->log(res.ok ? ARK_LOG_INFO : ARK_LOG_ERROR, "EscapeHatch", res.detail);
            }
            return res;
        }
    }
    res.detail = "Unknown Escape Hatch action";
    return res;
}

void ManagerCommands::archive_dropped(std::string staged_path) {
    if (staged_path.empty()) return;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "FileHandoff",
                         "External archive staged into import/: " + staged_path);
    }
    if (!main_thread_) return;
    if (!main_thread_->post([weak = weak_manager(), logger = logger_, path = std::move(staged_path)] {
        const auto manager = weak.lock();
        if (!manager) return;
        std::string reason;
        const auto ticket = manager->submit_handoff(path, [logger](const RequestReceipt& receipt) {
            if (!logger) return;
            const auto* result = std::any_cast<ArchiveImportResult>(&receipt.result);
            const auto count = result ? result->imported_count : 0u;
            const auto detail = !receipt.error.empty() ? receipt.error :
                result && result->requires_restart ? "Restart required" :
                result && result->stage == "consent" ? "Awaiting permission consent" : "Applied";
            logger->log(receipt.phase == RequestPhase::Succeeded ? ARK_LOG_INFO : ARK_LOG_WARN,
                        "FileHandoff", "Packages committed: " + std::to_string(count) + ". " + detail);
        }, reason);
        if (!ticket && logger) logger->log(ARK_LOG_WARN, "FileHandoff", "Handoff rejected: " + reason);
    }) && logger_) logger_->log(ARK_LOG_WARN, "FileHandoff", "Dispatcher unavailable");
}

} // namespace ark::runtime
