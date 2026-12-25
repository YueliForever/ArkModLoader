#pragma once

/**
 * Standalone First-Party Community Self-Updater Extension (`ark.updater`).
 *
 * Compiles strictly against public C-ABI headers under `sdk/c_api/` ONLY.
 * ZERO includes from `core/`, `runtime/`, `bindings/`, or `lua.h`.
 */

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "ark_api.h"
#include "ark_extension_lifetime.hpp"
#include "ark_host_json_api.h"
#include "ark_host_lua_bridge_api.h"
#include "ark_net_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_runtime_services_api.h"
#include "ark_updater_api.h"

namespace ark_updater_ext {

struct ReleaseArtifact {
    std::string id;
    std::string platform;     /* "android" | "ios" | "host" | "any" */
    std::string arch;         /* "arm64-v8a" | "arm64" | "x64" | "any" */
    std::string layer;        /* "native_apk" | "native_ipa" | "profile_amod" | "mod_amod" */
    std::string target_path;  /* APK/IPA archive path (e.g. lib/arm64-v8a/libarkloader.so or Frameworks/libarkloader.dylib) */
    std::string url;
    std::string sha256;
    uint64_t size = 0;
    uint32_t align = 0;
    std::string staged_file;
};

struct VerifiedReleaseManifest {
    uint32_t schema = 0;
    std::string channel;
    std::string version;
    uint32_t version_code = 0;
    uint32_t requires_static_bridge_version = 0;
    std::string notes;
    std::vector<ReleaseArtifact> matching_artifacts;
    bool requires_native_repack = false;
};

class StandaloneUpdaterExtension {
public:
    StandaloneUpdaterExtension() = default;
    ~StandaloneUpdaterExtension();

    bool initialize(const ArkModContext* ctx, const ArkHostAPI* host);
    void shutdown();

    [[nodiscard]] bool can_manage_device() const noexcept {
        return ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, can_manage_device) &&
               services_->can_manage_device && services_->can_manage_device();
    }

    [[nodiscard]] const ArkModContext* mod_context() const noexcept { return ctx_; }
    [[nodiscard]] const ArkHostLuaBridgeAPI* lua_bridge() const noexcept { return lua_bridge_; }

    [[nodiscard]] ArkUpdaterStatus status_snapshot() const;
    bool configure(std::string_view manifest_url, std::string_view pubkey_hex,
                   std::string_view mirror_url, std::string_view ios_handoff,
                   std::string* out_err = nullptr);
    bool configure_android_signing(std::string_view keystore_path, std::string_view alias,
                                   std::string_view password, bool skip_sign,
                                   std::string* out_err = nullptr);
    bool check_for_updates(std::string* out_err = nullptr);
    bool verify_manifest_blob(std::string_view manifest_json, std::string_view sig_hex,
                              std::string* out_err = nullptr);
    bool apply_update(bool allow_downgrade, std::string* out_err = nullptr);
    uint32_t cleanup_temp_packages();

private:
    void load_persisted_config();
    void save_persisted_config();
    void register_mod_settings();
    void handle_manifest_fetched(const ArkNetResponseView& resp);
    void handle_signature_fetched(const ArkNetResponseView& resp);
    void start_next_artifact_download_locked(std::unique_lock<std::mutex>& lock);
    void handle_artifact_downloaded(const ArkNetResponseView& resp);
    void apply_next_package(std::unique_lock<std::mutex>& lock);
    void package_finished(uint64_t id, uint32_t committed, bool applied, bool restart,
                          const char* stage, const char* error);
    void trigger_native_repack_locked(const std::vector<ReleaseArtifact>& native_items, std::unique_lock<std::mutex>& lock);
    [[nodiscard]] std::string resolve_download_url_locked(const std::string& raw_url) const;
    [[nodiscard]] bool artifact_matches_host(const ReleaseArtifact& a) const noexcept;
    [[nodiscard]] bool parse_and_stage_manifest_locked(std::string_view raw_json,
                                                       std::string_view sig_hex,
                                                       std::string* out_err);

    static uint32_t parse_loader_version_code(std::string_view ver) noexcept;
    static bool is_allowed_http_url(std::string_view url) noexcept;
    [[nodiscard]] std::string json_escape(std::string_view s) const;

    const ArkModContext* ctx_ = nullptr;
    const ArkHostAPI* host_ = nullptr;
    const ArkHostLuaBridgeAPI* lua_bridge_ = nullptr;
    const ArkHostJsonAPI* json_api_ = nullptr;
    const ArkPlatformBridgeAPI* platform_ = nullptr;
    const ArkNetAPI* net_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;

    bool api_exported_ = false;
    bool lua_registered_ = false;

    mutable std::mutex mutex_;
    std::filesystem::path data_dir_;
    ArkHostAppInfo host_info_{};
    bool safe_mode_ = false;
    std::string current_version_ = "1.3.1-alpha";
    uint32_t current_version_code_ = 10301;
    uint32_t installed_hotfix_code_ = 0;
    std::string installed_hotfix_channel_;

    std::string manifest_url_;
    std::string public_key_hex_;
    std::string mirror_url_;
    std::string ios_handoff_ = "share"; /* share | sidestore | altstore | trollstore | export_only */

    /* Android signing config (runtime-only password unless user provides community keystore path) */
    std::string android_keystore_path_;
    std::string android_keystore_alias_ = "arkdebug";
    std::string android_keystore_pass_ = "arkmodloader";
    bool android_skip_sign_ = false;

    /* Live update state machine */
    std::string state_ = "idle";
    std::string last_message_ = "Ready";
    std::string last_output_path_;
    uint32_t progress_percent_ = 0;
    bool busy_ = false;
    bool has_candidate_ = false;
    VerifiedReleaseManifest candidate_{};
    std::string pending_manifest_raw_;
    uint64_t active_net_req_ = 0;
    uint64_t net_req_epoch_ = 0;
    uint64_t active_net_epoch_ = 0;
    size_t download_cursor_ = 0;
    size_t install_cursor_ = 0;
    uint64_t active_package_ = 0;
    uint64_t package_epoch_ = 0;
    uint64_t active_package_epoch_ = 0;
    uint64_t active_repack_ = 0;
    uint64_t repack_epoch_ = 0;
    uint64_t active_repack_epoch_ = 0;
    uint32_t committed_packages_ = 0;
    bool restart_required_ = false;
    bool allow_downgrade_active_ = false;
};

ark::sdk::ExtensionCallGate<StandaloneUpdaterExtension>::Lease active_extension() noexcept;
bool register_updater_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);
void unregister_updater_lua_namespace(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua);

} // namespace ark_updater_ext
