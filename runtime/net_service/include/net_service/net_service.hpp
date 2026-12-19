#pragma once

#include "ark/core/activation.hpp"

#include <atomic>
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
    static constexpr size_t kMaxDownloadBytes = 128u << 20;

    [[nodiscard]] static constexpr size_t download_limit(size_t requested) noexcept {
        return requested != 0 && requested < kMaxDownloadBytes ? requested : kMaxDownloadBytes;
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
                        MainThreadDispatcher* main_thread = nullptr);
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
    [[nodiscard]] static bool is_allowed_redirect(std::string_view initial_url, std::string_view next_url) noexcept;

    bool register_mock(std::string_view owner, NetRequest request, NetResponse response, std::string& error);
    uint64_t submit(std::string_view owner,
                    NetRequest request,
                    std::string& error,
                    ResponseCallback on_complete = {},
                    ProgressCallback on_progress = {});
    bool cancel_request(std::string_view owner, uint64_t id);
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
    struct CompletedDispatch {
        ResponseCallback callback;
        NetResponse response;
    };

    struct Pending {
        std::string owner;
        bool routed = false;
        std::optional<NetResponse> response;
        ResponseCallback on_complete;
        std::shared_ptr<std::atomic<bool>> cancel_flag;
        MainThreadDispatcher::CompletionSlot completion_slot;
        std::weak_ptr<CompletedDispatch> delivery;
        uint64_t completion_task = 0;
        core::OwnerToken token = core::current_owner();
    };

    struct Job {
        uint64_t id = 0;
        std::string owner;
        std::string target_url;
        NetRequest request;
        ProgressCallback on_progress;
        core::OwnerToken token = core::current_owner();
    };

    void worker_loop();
    void ensure_worker_started_locked();
    void sync_community_routes_locked();
    bool validate_download_path_locked(std::string_view path, std::string& error) const;
    void complete_locked(uint64_t id, const NetRequest& request, NetResponse response,
                         double elapsed_ms, bool mocked);
    bool cancel_pending_locked(Pending& pending);
    void dispatch_progress_to_main_thread(uint64_t id,
                                          std::string owner,
                                          ProgressCallback cb,
                                          std::shared_ptr<std::atomic<bool>> cancel_flag,
                                          uint64_t bytes_received,
                                          int64_t total_bytes);
    void record_native_response(void* response, double elapsed_ms);
    void rewrite_native_request_url(void* request);
    void init_exported_api_table();
    struct DetourSlots;

    Transport transport_;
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
    NetworkModeChangedCallback network_mode_cb_;
    ServerEnvironmentChangedCallback server_env_cb_;
    std::unordered_map<uint64_t, Pending> pending_;
    std::unordered_map<std::string, std::deque<NetDiagnostic>> diagnostics_;
    std::deque<NativeHttpDiagnostic> native_diagnostics_;
    uint64_t next_native_id_ = 1;
    std::deque<Job> jobs_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    bool stopping_ = false;
    uint64_t next_id_ = 1;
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
