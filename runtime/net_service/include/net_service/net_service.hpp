#pragma once

#include "ark/core/activation.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "ark/core/binding_profile.hpp"
#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_api.h"
#include "ark_net_api.h"
#include "game/views/memory_view.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/net_transport.hpp"

namespace ark::runtime {

struct NetCredentialSpec {
    std::string op;
    std::string origin;
    std::string slot;
    std::string value;
};

// Runs on a worker, serialized in submission order. Only an opaque storage key
// and the caller's own value reach platform code. No HTTP transport is involved.
using NetCredentialStore = std::function<NetResponse(const std::string& key, const std::string& op,
                                                      const std::string& value)>;
inline constexpr std::string_view kNetCredentialStoreKey = "ark.net.credentials";
inline constexpr size_t kMaxCredentialBytes = 32768;

struct NetProgress {
    std::string state = "queued";
    uint64_t bytes_received = 0;
    int64_t total_bytes = -1;
    double fraction = -1.0;
    double bytes_per_second = 0.0;
    int64_t eta_ms = -1;
    uint32_t attempt = 0;
    uint32_t max_attempts = 1;
    int64_t retry_in_ms = 0;
};

struct NetDiagnostic {
    uint64_t id = 0;
    std::string endpoint;
    std::string method;
    std::string path;
    int32_t status = 0;
    double elapsed_ms = 0.0;
    bool mocked = false;
};

struct NativeHttpDiagnostic {
    uint64_t id = 0;
    std::string method;
    std::string url; /* Redacted scheme://host[:port]/path — no userinfo, query, or fragment */
    int32_t status = 0;
    bool succeed = false;
    double elapsed_ms = 0.0;
};

struct BackendRouteSpec {
    std::string owner;
    std::string from_prefix;
    std::string to_prefix;
    uint64_t owner_id = 0;
};

struct NetServerInfo {
    ArkNetworkMode mode = ARK_NET_MODE_OFFICIAL;
    bool is_official = true;
    bool has_community_profile = false;
    std::string connected_url;
};

/**
 * First-class Community Server Profile.
 *
 * Reserves explicit architectural space in the network layer for user-configured
 * community / private servers while preserving an ironclad isolation wall around
 * official *.lowiro.com hosts. Automatically adapts default official prefixes
 * across 6.x (arcapi-v3 / auth.lowiro.com), 7.x (arcapi-v4 / auth-v2.lowiro.com),
 * and future versioned hosts while stripping rotating official API path prefixes
 * (`/<codename>/<version>`) so community servers always receive clean endpoints.
 */
struct CommunityServerProfile {
    static constexpr std::string_view kDefaultOfficialAuthOrigin = "https://auth.lowiro.com";
    static constexpr std::string_view kDefaultOfficialApiOrigin = "https://arcapi-v3.lowiro.com";
    static constexpr std::string_view kDefaultOfficialAuthOriginV2 = "https://auth-v2.lowiro.com";
    static constexpr std::string_view kDefaultOfficialApiOriginV4 = "https://arcapi-v4.lowiro.com";

    std::string id;
    std::string name;
    std::string auth_origin;                                          /* Optional non-official auth origin */
    std::string api_origin;                                           /* Required non-official API origin */
    std::string from_auth_origin{kDefaultOfficialAuthOrigin};         /* Intercepted auth prefix */
    std::string from_api_origin{kDefaultOfficialApiOrigin};           /* Intercepted API prefix */

    /* Community-server-only opt-in policies (ALWAYS ignored for *.lowiro.com) */
    bool allow_mod_endpoints = true;
    bool allow_custom_song_scores = false;
    bool allow_modified_gameplay_scores = false;
    bool allow_cloud_sync_custom_songs = false;
};

class NetService {
public:
    static constexpr size_t kMaxBodyBytes = 16u << 20;            /* 16 MiB default for in-memory HTTP responses */
    static constexpr size_t kMaxDownloadBytes = 1u << 30;
    static constexpr size_t kDefaultDownloadBytes = 512u << 20;
    static constexpr uint32_t kMaxTotalTimeoutMs = 1800000;
    // Each transfer uses a blocking platform transport. Grow with demand across
    // mods. Per-instance admission is shared with other async host services.
    static constexpr size_t kMaxWorkers = 2 * MainThreadDispatcher::kRequestsPerInstance;
    static constexpr uint32_t kMaxRetries = 3;

    [[nodiscard]] static constexpr size_t download_limit(size_t requested) noexcept {
        if (requested == 0) return kDefaultDownloadBytes;
        return requested < kMaxDownloadBytes ? requested : kMaxDownloadBytes;
    }
    static constexpr size_t kMaxNativeDiagnostics = 64;
    static constexpr size_t kMaxBackendRoutesPerMod = 16;
    /* Outermost HttpClient::send hook priority: must run BEFORE OnlineSyncIsolator (1000)
     * so URL rewriting happens before transport-level destination inspection. */
    static constexpr int32_t kSendRouterHookPriority = 2000;
    using Transport = NetTransport;
    using ResponseCallback = std::function<void(uint64_t request_id, const NetResponse&)>;
    using ProgressCallback = std::function<void(uint64_t request_id, uint64_t bytes_received, int64_t total_bytes)>;
    using NetworkModeChangedCallback =
        std::function<void(ArkNetworkMode, const std::optional<CommunityServerProfile>&)>;
    using ServerEnvironmentChangedCallback =
        std::function<void(bool is_official, ArkNetworkMode mode, std::string_view connected_url)>;

    explicit NetService(std::string_view config_file,
                        Transport transport = {},
                        MainThreadDispatcher* main_thread = nullptr,
                        NetCredentialStore credentials = {});
    ~NetService();

    NetService(const NetService&) = delete;
    NetService& operator=(const NetService&) = delete;

    void bind_main_thread(MainThreadDispatcher* main_thread) noexcept;
    void set_sandbox_mode(ArkSandboxMode mode);
    void set_game_version(std::string_view game_version);
    void configure_from_binding_profile(const core::BindingProfile& profile);
    void set_default_official_origins(std::string api_origin, std::string auth_origin);
    void set_official_api_path_prefix(std::string path_prefix);
    void set_allowed_download_roots(std::vector<std::string> roots);
    void set_user_mod_data_root(std::string mod_data_root);
    void set_writes_paused_checker(std::function<bool()> checker);

    void set_network_mode_changed_callback(NetworkModeChangedCallback cb);
    void set_server_environment_changed_callback(ServerEnvironmentChangedCallback cb);

    bool configure_community_server(std::string_view owner,
                                    CommunityServerProfile profile,
                                    bool activate,
                                    std::string& error,
                                    bool lock_mode = false);
    bool set_network_mode(ArkNetworkMode mode, std::string& error);
    bool clear_community_server(std::string_view owner = {});
    [[nodiscard]] ArkNetworkMode network_mode() const noexcept;
    [[nodiscard]] std::optional<CommunityServerProfile> community_server_profile() const;
    [[nodiscard]] NetServerInfo server_info() const;
    [[nodiscard]] bool is_official_server() const noexcept;
    [[nodiscard]] std::string connected_server_url() const;
    void observe_connected_server_url(std::string_view actual_url);

    [[nodiscard]] static std::string_view network_mode_name(ArkNetworkMode mode) noexcept;
    [[nodiscard]] static std::optional<ArkNetworkMode> parse_network_mode(std::string_view name) noexcept;
    [[nodiscard]] static bool is_official_url(std::string_view url) noexcept;
    [[nodiscard]] static bool is_valid_base_url(std::string_view url) noexcept;
    [[nodiscard]] static bool is_valid_dynamic_url(std::string_view url) noexcept;
    [[nodiscard]] static bool may_forward_header(std::string_view name) noexcept;
    [[nodiscard]] static bool is_allowed_redirect(std::string_view initial_url, std::string_view next_url) noexcept;

    bool register_mock(std::string_view owner, NetRequest request, NetResponse response, std::string& error);
    uint64_t submit(std::string_view owner,
                    NetRequest request,
                    std::string& error,
                    ResponseCallback on_complete = {},
                    ProgressCallback on_progress = {});
    uint64_t credential(std::string_view owner, NetCredentialSpec spec, std::string& error,
                        ResponseCallback on_complete = {});
    [[nodiscard]] static int64_t unix_time() noexcept;
    bool cancel_request(std::string_view owner, uint64_t id);
    [[nodiscard]] std::optional<NetProgress> progress(std::string_view owner, uint64_t id, std::string& error) const;
    std::optional<NetResponse> take_response(std::string_view owner, uint64_t id, std::string& state);
    [[nodiscard]] std::vector<NetDiagnostic> diagnostics(std::string_view owner) const;
    void unregister_mod(std::string_view owner);

    /* Opt-in community / private test backend URL prefix remapping.
     * Destination must be https:// or loopback / RFC 1918 private LAN http:// and NEVER *.lowiro.com. */
    bool register_backend_route(std::string_view owner,
                                std::string_view from_prefix,
                                std::string_view to_prefix,
                                std::string& error);
    size_t clear_backend_routes(std::string_view owner);
    [[nodiscard]] std::vector<BackendRouteSpec> list_backend_routes() const;
    [[nodiscard]] std::optional<std::string> rewrite_url_if_routed(std::string_view raw_url) const;

    /* Export C-ABI ArkNetAPI ("ark", "net" v1.0) onto ModBus for native C++ mods */
    bool export_to_mod_bus(core::ModBus& mod_bus);
    [[nodiscard]] bool is_exported() const noexcept { return mod_bus_ != nullptr; }
    void unexport_from_mod_bus();

    /* Native cocos2d::network::HttpClient::processResponse observer & HttpClient::send router.
     * ARM64 only (skip on Houdini / native_bridge). */
    bool install_native_observer(const core::IBinaryImage& image,
                                 core::NativeHookRegistry& registry,
                                 core::ILogger* logger = nullptr);
    void uninstall_native_observer();
    [[nodiscard]] bool has_native_observer() const noexcept;
    [[nodiscard]] bool has_native_router() const noexcept;
    [[nodiscard]] std::vector<NativeHttpDiagnostic> native_diagnostics() const;
    [[nodiscard]] static std::string redact_url(std::string_view raw_url);

private:
    using EndpointKey = std::pair<std::string, std::string>;
    using MockKey = std::tuple<std::string, std::string, std::string, std::string>;
    using ProcessResponseFn = void (*)(void* client, void* response, char* error_buf);
    using SendFn = void (*)(void* client, void* request);

    core::ResourceDomain ownership_;
    static uint64_t caller_id() noexcept {
        const auto& token = core::current_owner();
        return token ? token->owner_id : 0;
    }
    bool track_owner(std::string_view mod_id, std::string& error, bool community = false) {
        const auto& token = core::current_owner();
        if (token && !token->permits(ARK_CAP_NET_ROUTE) && !(community && token->permits(ARK_CAP_COMMUNITY_SERVER))) {
            error = "Missing network capability";
            return false;
        }
        if (ownership_.track(mod_id, [this](std::string_view id) { unregister_mod(id); }, 710)) return true;
        error = "Invalid network resource owner";
        return false;
    }
    uint64_t submit_impl(std::string_view owner, NetRequest request, std::string& error,
                         ResponseCallback on_complete, ProgressCallback on_progress, std::string credential_key);
    using Clock = std::chrono::steady_clock;
    struct Pending {
        std::string owner;
        bool routed;
        AsyncRequest request;
        uint64_t subscription;
        ResponseCallback on_complete;
        ProgressCallback on_progress;
        // Transport data is retained through the callback or the first poll.
        // The longer-lived host receipt contains only the diagnostic summary.
        std::optional<NetResponse> response;
        bool credential = false;
        std::string destination_key;
        NetProgress progress;
        Clock::time_point started{};
        Clock::time_point retry_at{};
    };
    using PendingMap = std::unordered_map<uint64_t, Pending>;

    struct Job {
        AsyncRequest ticket;
        std::string target_url;
        NetRequest request;
        Clock::time_point deadline;
        std::string credential_key;
        Clock::time_point ready_at{};
        uint32_t attempt = 1;
        bool allow_private_origin = false;
        std::string owner_mod_id;
    };

    void worker_loop();
    bool ensure_workers_started_locked(bool credential);
    bool take_job_locked(std::unique_lock<std::mutex>& lock, Job& job);
    void sync_community_routes_locked();
    bool matches_configured_community_origin_locked(std::string_view url) const;
    bool validate_download_path_locked(std::string_view owner,
                                       std::string_view path,
                                       std::string& error,
                                       const core::OwnerToken* explicit_owner = nullptr) const;
    void complete_locked(const AsyncRequest& ticket, const NetRequest& request, NetResponse response,
                         double elapsed_ms, bool mocked);
    static void retire(PendingMap& retired);
    void detach_routes_locked(bool routed, PendingMap& retired);
    void deliver_response(const RequestReceipt& receipt);
    void enqueue_progress(const AsyncRequest& ticket, uint64_t received, int64_t total);
    NetResponse execute_job(Job& job);
    void record_native_response(void* response, double elapsed_ms);
    void rewrite_native_request_url(void* request);
    void init_exported_api_table();
    struct DetourSlots;

    Transport transport_;
    NetCredentialStore credentials_;
    bool credential_active_ = false;
    std::atomic<MainThreadDispatcher*> main_thread_{nullptr};
    std::shared_ptr<std::atomic<bool>> alive_;
    std::map<EndpointKey, std::string> endpoints_;
    std::map<MockKey, NetResponse> mocks_;
    std::vector<BackendRouteSpec> backend_routes_;
    std::atomic<bool> has_backend_routes_{false};
    std::atomic<ArkNetworkMode> network_mode_{ARK_NET_MODE_OFFICIAL};
    std::atomic<bool> server_is_official_{true};
    bool auto_detected_community_ = false;
    std::string connected_server_url_;
    std::string default_official_api_origin_{CommunityServerProfile::kDefaultOfficialApiOrigin};
    std::string default_official_auth_origin_{CommunityServerProfile::kDefaultOfficialAuthOrigin};
    std::string official_api_path_prefix_;
    bool community_uses_default_api_ = true;
    bool community_uses_default_auth_ = true;
    std::optional<CommunityServerProfile> community_profile_;
    std::string community_profile_owner_;
    bool community_mode_locked_ = false;
    std::string community_mode_lock_owner_;
    std::vector<std::string> allowed_download_roots_;
    std::string user_mod_data_root_;
    std::function<bool()> writes_paused_checker_;
    NetworkModeChangedCallback network_mode_cb_;
    ServerEnvironmentChangedCallback server_env_cb_;
    std::unique_ptr<MainThreadDispatcher> polling_dispatcher_;
    PendingMap pending_;
    std::unordered_map<std::string, std::deque<NetDiagnostic>> diagnostics_;
    std::deque<NativeHttpDiagnostic> native_diagnostics_;
    uint64_t next_native_id_ = 1;
    std::deque<Job> jobs_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<std::thread> workers_;
    size_t busy_workers_ = 0;
    bool stopping_ = false;
    ArkSandboxMode mode_ = ARK_SANDBOX_STANDARD;

    core::ServiceInstanceSlot<NetService>::Guard active_slot_guard_;
    core::ModBus* mod_bus_ = nullptr;
    ArkNetAPI exported_api_{};

    core::NativeHookRegistry* registry_ = nullptr;
    uint64_t registry_hook_handle_ = 0;
    uint64_t send_registry_hook_handle_ = 0;
    std::atomic<void* const*> next_process_response_{nullptr};
    std::atomic<void* const*> next_send_{nullptr};
    std::unique_ptr<DetourSlots> slots_;
    bindings::BindingsHolder bindings_{};
};

} // namespace ark::runtime
