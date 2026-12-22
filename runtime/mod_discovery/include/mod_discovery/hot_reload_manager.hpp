#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <deque>
#include <unordered_set>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/json.hpp"
#include "ark/core/manifest.hpp"
#include "ark/core/resource_budget.hpp"
#include "ark/core/result.hpp"
#include "ark/core/vfs.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/module_registry.hpp"
#include "host/reload_summary.hpp"
#include "host/script_engine.hpp"
#include "mod_discovery/mod_scanner.hpp"
#include "safety_service/crash_guard.hpp"

namespace ark::runtime {

class IWasmHostPort;
namespace hot_reload_detail { class InstallTransaction; }

enum class InstanceStage : uint8_t { Preparing, Activating, Ready, Stopping, Releasing, Stopped };

struct ModRuntimeState {
    std::string id;
    std::string name;
    std::string version;
    // version keeps the legacy running-first display. These fields do not fall back.
    std::string installed_version;
    std::string desired_version;
    std::string running_version;
    std::string resident_version;
    uint64_t instance_id = 0;
    std::string source;
    std::string integrity;
    std::string blocked_stage;
    uint32_t manifest_version = 1;
    std::string loader_api;
    int32_t priority = 0;
    bool enabled = true;
    bool loaded = false;
    bool quarantined = false;
    bool protected_mod = false;   /* Built-in system mod (e.g. ark.mod_manager): cannot be disabled or deleted */
    bool is_native_binary = false;
    bool native_active = false;   /* Native binary instance is currently active in the running process */
    bool requires_restart = false;
    bool staged = false; // A deferred journal owns this revision until cold startup.
    size_t cleanup_failures = 0;
    bool incompatible_api = false;  /* Manifest v2 loader_api constraint not satisfied */
    bool awaiting_consent = false;  /* Manifest v2 high-risk permissions pending user confirmation */
    std::string last_error;
    std::string mod_dir;
    std::string asset_root;
    std::string entry_script;
    std::string native_entry;
    uint32_t capabilities = 0;
    uint32_t high_risk_capabilities = 0;
    uint32_t granted_capabilities = 0;
    std::vector<std::string> pending_permissions;
    std::string declared_type = "VIS";  /* HACK / FUN / FIX / HELP / VIS */
    std::string display_type = "VIS";   /* HACK / FUN / FIX / HELP / VIS / EDIT */
    bool sandbox_declared = false;
    bool sandbox_enforced = false;
    bool risk_warning = false;
    bool high_risk_edit = false;
    std::string risk_reason;
    bool server_is_official = true;
};

struct ServerEnvironmentInfo {
    bool is_official = true;
    ArkNetworkMode network_mode = ARK_NET_MODE_OFFICIAL;
    std::string connected_url;
};

/**
 * Lean orchestration config for HotReloadManager.
 *
 * Replaces the former 38-field `HotReloadBindings` god-struct:
 *  - The activation owns resource revokers. Unload events are notifications only.
 *  - Script execution / teardown depends only on the abstract `IScriptEngine` interface,
 *    eliminating the former `HotReloadManager <-> LuaScriptHost` bidirectional cycle.
 */
struct AmodTrustedPublisher {
    std::string key_id;
    std::string publisher;
    std::string public_key_hex;
    bool allow_native_code = false;
    bool allow_binding_profiles = false; /* Required for signed package_type == "profile" .amod packages */
};

struct AmodInspectSummary {
    bool ok = false;
    bool signature_valid = false;
    bool signed_by_trusted_key = false;
    bool contains_native_binary = false;
    bool loader_api_compatible = false;
    std::string package_type = "mod"; /* "mod" or "profile" */
    std::string id;
    std::string name;
    std::string version;
    std::string loader_api;
    std::string publisher;
    std::string key_id;
    std::string native_abi;
    std::string package_sha256;
    std::string target_platform;
    std::string target_arch;
    std::string target_build_id;
    std::string target_profile_id;
    std::string target_game_version;
    std::vector<std::string> permissions;
    std::vector<std::string> high_risk_permissions;
    std::string error;
};

struct ProfileInstallSummary {
    bool ok = false;
    bool requires_restart = false;
    std::string profile_id;
    std::string platform;
    std::string arch;
    std::string build_id;
    std::string game_version;
    std::string installed_path;
    std::string publisher;
    std::string key_id;
    std::string error;
};

struct InstanceLifecycleDiagnostics {
    std::string mod_id;
    InstanceStage stage = InstanceStage::Stopped;
    bool native_started = false;
    bool scripts_only = false;
    core::InstanceBudgetSnapshot budget;
};

struct HotReloadConfig {
    std::string platform = "unknown"; /* "android-arm64", "ios-arm64", "host-test" */
    std::string base_files_dir;       /* Root ArkModLoader data dir (mods/, mod_data/, logs/, cache/, backups/, settings.cfg) */
    std::string private_files_dir;    /* App-private internal dir for Android 0400 DCL (/data/user/0/<pkg>/files) */
    std::string native_abi;           /* Expected ABI for private DCL (e.g. "arm64-v8a") */
    bool supports_private_native_dcl = false;
    std::string mods_root_dir;
    std::string system_mods_root_dir; /* Optional trusted, host-configured system mod directory. */
    std::string import_dir;
    std::string profiles_dir;         /* Destination for signed binding profile .amod packages */
    std::string state_file_path;
    core::SemVer loader_api_version = core::ModManifest::current_loader_api_version();
    bool enforce_permission_consent = true; /* Require explicit persisted consent for Manifest v2 high-risk perms */
    bool require_trusted_amod_signatures = false; /* Always enforced as true for native-code .amod packages */
    std::vector<AmodTrustedPublisher> trusted_publishers;

    /* Host-only provisioning into system_mods_root_dir. */
    std::function<bool(std::string_view mods_root_dir)> provision_builtin_manager;
    std::optional<core::ModManifest> embedded_manager;
    std::function<bool(int32_t priority, std::string&)> load_embedded_manager;
    std::function<bool(const core::ModManifest&, std::string&)> load_native_mod;
    /* Verified Android 14+ Safer DCL loader: invoked only after explicit user opt-in,
     * Ed25519 signature + SHA-256 verification, and 0400 read-only staging in private native_cache/. */
    std::function<bool(const core::ModManifest&, std::string_view staged_dcl_path,
                       std::string_view sha256_hex, std::string&)> load_private_dcl_native_mod;
    std::function<bool(std::string_view mod_id)> shutdown_native_mod;
    std::function<bool(const core::OwnerToken&)> has_native_instance;
    std::function<bool()> scripts_drained;
    std::function<PlatformSecurityStatus()> query_platform_security;
    /* Supplies host-provided dependencies (e.g. bundled first-party extensions & kernel modules)
     * with their exact SemVer and live activation state/reason for user mod dependency resolution. */
    std::function<std::vector<core::ProvidedDependency>()> query_host_dependencies;
    std::function<void()> purge_vfs_cache;
    std::function<core::json::JsonObject()> binding_diagnostics;
    std::function<std::string(bool shareable_redacted)> host_diagnostics;
    /* Optional per-mod teardown hook for lightweight standalone tests without a full ModuleRegistry. */
    std::function<void(std::string_view mod_id)> on_mod_unload;
    std::function<void(std::string_view mod_id, std::string_view asset_root)> on_mod_assets_mounted;
    /* Scan-time declarative settings sync & backup-restore reload hooks (layer-clean DI from RuntimeHost). */
    std::function<void(const core::ModManifest&)> on_mod_discovered;
    std::function<void(std::string_view mod_id)> on_mod_deleted;
    std::function<bool()> on_backup_prepare;
    std::function<void(bool paused)> set_backup_writes_paused;
    std::function<void()> on_backup_restored;
    /* Optional filesystem hooks for transactional install fault-injection tests (null = std::filesystem defaults). */
    std::function<bool(std::string_view mod_id, const std::string& src_dir,
                       const std::string& staged_dst_dir, std::string& out_error)> stage_mod_dir;
    std::function<bool(std::string_view mod_id, const std::string& from_path,
                       const std::string& to_path, std::string& out_error)> rename_mod_dir;
    std::function<bool(std::string_view state)> allow_install_journal_write;

    core::VirtualFileSystem* vfs = nullptr;
    ModuleRegistry* module_registry = nullptr;
    std::shared_ptr<CapabilitySnapshot> published_capabilities;
    MainThreadDispatcher* main_thread = nullptr;
    IScriptEngine* script_engine = nullptr;
    IWasmHostPort* wasm_host = nullptr;
    CrashGuard* crash_guard = nullptr;
    core::ILogger* logger = nullptr;
};

struct SingleReloadResult {
    bool ok = false;
    bool requires_restart = false;
    std::vector<std::string> reloaded_ids;   /* target mod + transitive dependents reloaded */
    std::vector<std::string> unaffected_ids; /* unrelated live user mods left untouched */
    ArkSandboxMode effective_sandbox = ARK_SANDBOX_STANDARD;
    std::string error;
    bool files_committed = false;
    bool configuration_saved = false;
    bool unconfirmed = false;
    std::string stage;
};

struct DevSyncResult : SingleReloadResult {
    std::string target;
};

struct ArchiveImportResult : SingleReloadResult {
    size_t imported_count = 0;
    std::string target_subdir;
    std::string installed_profile_id;
    std::string installed_profile_path;
    std::vector<std::string> imported_ids;
};

struct BackupArchiveResult {
    bool ok = false;
    std::string archive_path;
    uint32_t file_count = 0;
    uint64_t total_bytes = 0;
    std::vector<std::string> included_mods;
    std::string error;
};

struct RestoreBackupResult {
    bool ok = false;
    bool files_committed = false;
    bool requires_restart = false;
    std::string activation_error;
    uint32_t restored_files = 0;
    uint32_t restored_mods = 0;
    std::vector<std::string> restored_mod_ids;
    std::string error;
};

/**
 * HotReloadManager - Zero-Restart VFS/Lua Hot Load/Unload, Import/Delete,
 * Protected Built-in System Mod Support & Automatic Per-Mod Fault Rollback.
 */
class HotReloadManager : public std::enable_shared_from_this<HotReloadManager> {
public:
    static constexpr std::string_view kBuiltinModManagerId = "ark.mod_manager";

    explicit HotReloadManager(HotReloadConfig config);
    ~HotReloadManager();
    bool release_activations();
    void poll_retirements();
    [[nodiscard]] InstanceStage activation_stage(std::string_view id) const;
    // Lifecycle thread only, for checking the origin of deferred host operations.
    [[nodiscard]] core::OwnerToken activation_owner(std::string_view id, core::Backend backend) const;

    // Run before creating live directories or reading profiles, settings and toggles.
    [[nodiscard]] static bool recover_interrupted_restore(const HotReloadConfig& paths, std::string& error);

    /* Initial full boot load (mounts protected system mods + enabled user mods) */
    ReloadSummary load_initial_mods();

    /* Re-entrancy-safe hot reload of all user mods (keeps protected system UI alive!) */
    ReloadSummary reload_all_mods();

    /* Isolated single-mod hot reload: tears down and reloads ONLY target_mod_id and
     * its transitive dependent closure, leaving all unrelated running user mods live. */
    SingleReloadResult reload_mod(std::string_view mod_id);
    AsyncRequest submit_sync(std::string mod_id, core::json::JsonArray changes, std::string& error);
    SingleReloadResult sync_dev_files(std::string_view mod_id, const core::json::JsonArray& changes);

    bool set_mod_enabled(std::string_view mod_id, bool enabled, std::string* out_error = nullptr);
    bool disable_mods(const std::vector<std::string>& ids, std::string* out_error = nullptr);
    bool grant_mod_permissions(std::string_view mod_id,
                               uint32_t mask = 0xFFFFFFFFu,
                               bool auto_reload = true,
                               std::string* out_error = nullptr);
    bool revoke_mod_permissions(std::string_view mod_id, bool auto_reload = true,
                                std::string* out_error = nullptr);
    [[nodiscard]] uint32_t granted_mod_permissions(std::string_view mod_id) const;
    bool import_mod(std::string_view source_dir, std::string* out_error = nullptr);
    ArchiveImportResult import_mod_archive(std::string_view zip_path, std::string_view display_name = {});
    void add_trusted_publisher(AmodTrustedPublisher pub);
    [[nodiscard]] AmodInspectSummary verify_amod_package(std::string_view amod_path,
                                                         bool require_trusted = false) const;
    ProfileInstallSummary install_profile_package(std::string_view amod_path,
                                                  std::string_view expected_platform = {},
                                                  std::string_view expected_arch = {},
                                                  std::string_view expected_build_id = {});
    // An empty path consumes the import inbox. The caller supplies a Main/GL observer.
    AsyncRequest submit_import(std::string path, AsyncRequest::Listener observer, std::string& error,
                               std::string display = {}, std::optional<bool> profile = {});
    AsyncRequest submit_handoff(std::string staged_path, AsyncRequest::Listener observer, std::string& error);
    size_t import_pending_mods(std::string* out_error = nullptr);
    bool clear_mod_data(std::string_view mod_id, std::string* out_error = nullptr);
    bool delete_mod(std::string_view mod_id, std::string* out_error = nullptr);

    /* Escape hatch & local migration helpers (one-click backup/restore, recent-mod disable, log export) */
    bool disable_most_recent_mod(std::string* out_disabled_id = nullptr, std::string* out_error = nullptr);
    [[nodiscard]] BackupArchiveResult export_full_backup(std::string_view dest_zip_path = {},
                                                         uint32_t schema_version = 1) const;
    RestoreBackupResult restore_full_backup(std::string_view src_zip_path);
    [[nodiscard]] BackupArchiveResult export_boot_and_crash_logs(std::string_view dest_zip_path = {}) const;
    [[nodiscard]] std::string effective_base_files_dir() const;

    [[nodiscard]] bool allow_unbundled_native_extensions() const;
    bool set_allow_unbundled_native_extensions(bool allowed, std::string* out_error = nullptr);
    [[nodiscard]] PlatformSecurityStatus platform_security_status() const;

    bool rollback_and_quarantine(std::string_view mod_id, std::string_view reason);
    ReloadSummary reset_safe_mode_and_reload();

    [[nodiscard]] std::vector<ModRuntimeState> list_mods() const;
    [[nodiscard]] std::vector<InstanceLifecycleDiagnostics> list_instance_diagnostics() const;
    [[nodiscard]] ArkSandboxMode effective_sandbox_mode() const;
    [[nodiscard]] bool in_safe_mode() const;
    [[nodiscard]] const std::string& mods_root_dir() const noexcept { return b_.mods_root_dir; }
    [[nodiscard]] const std::string& import_dir() const noexcept { return b_.import_dir; }

    /* Fine-grained server environment & high-risk EDIT override tracking */
    void set_server_environment(bool is_official,
                                ArkNetworkMode network_mode = ARK_NET_MODE_OFFICIAL,
                                std::string_view connected_url = {});
    [[nodiscard]] ServerEnvironmentInfo server_environment() const;
    void report_mod_high_risk_edit(std::string_view mod_id, std::string_view reason);
    void clear_mod_high_risk_edit(std::string_view mod_id);

    using SandboxChangedCallback = std::function<void(ArkSandboxMode)>;
    // After initialization, a new observer receives the current mode immediately.
    void set_sandbox_changed_callback(SandboxChangedCallback cb);

private:
    struct ChangePlan;
    ChangePlan prepare_change(std::vector<std::string> ids, std::vector<core::ModManifest> scanned,
                              bool startup = false, bool installing = false, bool restoring = false,
                              bool deleting = false);
    SingleReloadResult apply_change(ChangePlan& change);
    std::vector<core::ModManifest> scan_users() const;
    struct InstallSource {
        std::string id;
        std::filesystem::path source_dir;
    };

    enum class LifecycleOp : uint8_t {
        None = 0,
        Reload,
        Install,
        Delete,
        Restore,
        Export,
        Toggle,
        Quarantine,
        Drain,
    };

    class LifecycleGate {
    public:
        LifecycleGate(const HotReloadManager& owner, LifecycleOp op, std::string* busy_error = nullptr);
        ~LifecycleGate();
        LifecycleGate(const LifecycleGate&) = delete;
        LifecycleGate& operator=(const LifecycleGate&) = delete;
        [[nodiscard]] explicit operator bool() const noexcept { return owner_ != nullptr; }

    private:
        const HotReloadManager* owner_ = nullptr;
    };

    static const char* busy_message(LifecycleOp op) noexcept;
    ReloadSummary reload_after_mutation();
    ReloadSummary reload_internal(bool include_protected_system_mods, bool native_startup = false);
    void evaluate_manifest_gate(const core::ModManifest& m,
                                uint32_t granted_mask,
                                bool protected_mod,
                                ModRuntimeState& st) const;
    void apply_sandbox_policy_locked(const core::ModManifest& m,
                                     bool protected_mod,
                                     ModRuntimeState& st) const;
    struct SandboxUpdate {
        ArkSandboxMode mode;
        SandboxChangedCallback callback;
        bool changed;
    };
    SandboxUpdate set_sandbox_locked(ArkSandboxMode mode);
    SandboxUpdate recompute_all_sandbox_policies_locked();
    void publish_sandbox(const SandboxUpdate& update);
    void load_toggle_overrides_locked();
    [[nodiscard]] core::Result<std::monostate> save_toggle_overrides_locked() const;
    core::Result<std::monostate> write_preferences(const std::unordered_map<std::string, bool>& toggles,
        const std::unordered_map<std::string, uint32_t>& consents,
        const std::unordered_map<std::string, std::string>& sources, const std::string& key, bool native,
        const std::unordered_map<std::string, std::string>& notes) const;
    bool report_state_write_error_locked(std::string_view mod_id, std::string error,
                                         std::string* out_error);
    core::Result<std::monostate> save_install_state(const hot_reload_detail::InstallTransaction& tx);
    template<typename Job>
    AsyncRequest submit_install(Job job, AsyncRequest::Listener observer, std::string& error);
    SingleReloadResult sync_gated(std::string_view id, const core::json::JsonArray& changes, const AsyncRequest& request);
    ArchiveImportResult import_inbox(const AsyncRequest& request);
    ArchiveImportResult import_archive_gated(std::string_view path, std::string_view display, const AsyncRequest& request,
                                            std::optional<bool> profile = {});
    ArchiveImportResult import_directory_gated(std::string_view path, const AsyncRequest& request);
    ProfileInstallSummary install_profile_gated(std::string_view path, std::string_view platform = {},
                                               std::string_view arch = {}, std::string_view build_id = {});
    SingleReloadResult commit_package_change(hot_reload_detail::InstallTransaction& tx, const AsyncRequest& request = {});
    SingleReloadResult install_mod_batch(const std::vector<InstallSource>& sources, std::string_view group,
                                         std::string source, const AsyncRequest& request,
                                         std::string package = {}, std::string signature = {});
    bool can_replace_files(const std::vector<std::string>& ids) const;
    struct Activation {
        InstanceStage stage = InstanceStage::Preparing;
        bool native_started = false;
        bool scripts_only = false;
        bool notify = true;
        core::OwnerToken package;
        core::OwnerToken native;
        core::OwnerToken lua;
        core::OwnerToken wasm;
    };
    Activation& begin_activation(const core::ModManifest& mod, core::Authority role = core::Authority::User);
    bool stop_instances(const std::vector<std::string>& ids, bool refresh = false, bool notify = true);
    bool drain_stops();
    std::deque<std::string> stops_;
    std::optional<std::vector<std::string>> resume_reload_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> pending_{false};
    struct ActivationResult {
        std::vector<std::string> started;
        std::unordered_map<std::string, std::string> failures;
        std::unordered_set<std::string> quarantined;
        std::unordered_set<std::string> restart;
    };
    ActivationResult execute_activation_plan(const std::vector<core::ModManifest>& ordered,
        const std::vector<core::ProvidedDependency>& provided, bool system = false);
    bool start_native(const core::ModManifest& mod, Activation& activation,
                      std::string& error, bool& needs_opt_in, CapabilitySnapshot::Registration& registration);
    void retire_user_tree(const std::vector<std::string>& ids, std::string_view reason);
    bool change_enabled(const std::vector<std::string>& ids, bool enabled, std::string* error);
    std::unordered_map<std::string, size_t> cleanup_failures_;
    std::unordered_map<std::string, Activation> activations_;
    void record_provider(ModuleCapabilityStatus node);
    void withdraw_provider(std::string_view id);
    bool load_script_provider(const core::ModManifest& mod, std::string& error);
    bool load_script_entries(const core::ModManifest& mod, std::string& error);
    void mount_mod_assets(const core::ModManifest& mod);
    SingleReloadResult reload_mod_impl(std::string_view mod_id,
                                       const std::vector<core::ModManifest>* pre_scanned);
    bool apply_saved_change_gated(const std::string& id, bool enabling, std::string* error);
    [[nodiscard]] bool recover_interrupted_installs_gated();
    static std::string derive_mod_dir(const core::ModManifest& m);
    static bool is_safe_mod_folder_name(std::string_view id) noexcept;

    HotReloadConfig b_;
    std::unordered_map<std::string, uint64_t> providers_;
    std::atomic<bool> restore_recovery_pending_ = false;
    bool pending_committed_install_ = false;
    bool state_unreadable_ = false;
    std::string configured_transaction_;
    mutable std::mutex mutex_;
    mutable LifecycleOp active_op_ = LifecycleOp::None;
    std::unordered_map<std::string, bool> toggle_overrides_;
    std::unordered_map<std::string, uint32_t> granted_consents_;
    std::unordered_map<std::string, std::string> state_write_errors_;
    // The live graph is independent of the latest disk scan, including rejected replacements.
    std::unordered_map<std::string, core::ModManifest> live_manifests_;
    std::unordered_map<std::string, std::string> install_sources_;
    std::unordered_map<std::string, std::string> recovery_notes_;
    struct RiskReport {
        core::OwnerToken owner;
        std::string reason;
    };
    std::unordered_map<std::string, std::vector<RiskReport>> high_risk_edit_mods_;
    core::ResourceDomain risk_ownership_;
    std::vector<ModRuntimeState> mods_;
    std::vector<std::string> mounted_user_mod_ids_;
    std::vector<std::string> mounted_system_mod_ids_;
    std::unordered_map<std::string, core::ModManifest> active_native_mods_;
    std::vector<AmodTrustedPublisher> trusted_publishers_;
    bool native_startup_attempted_ = false;
    bool allow_unbundled_native_extensions_ = false;
    bool system_mods_loaded_ = false;
    bool server_is_official_ = true;
    ArkNetworkMode server_network_mode_ = ARK_NET_MODE_OFFICIAL;
    std::string connected_server_url_;
    ArkSandboxMode sandbox_mode_ = ARK_SANDBOX_STANDARD;
    bool sandbox_initialized_ = false;
    SandboxChangedCallback sandbox_cb_;
};

} // namespace ark::runtime
