#pragma once

#include "ark/core/activation.hpp"

#include <atomic>
#include <bitset>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_webview_api.h"
#include "host/frame_geometry.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/node_handle.hpp"
#include "host/scene_events.hpp"
#include "webview_service/webview_port.hpp"

namespace ark::core {
class IVfsFacet;
} // namespace ark::core

namespace ark::runtime {

/**
 * WebViewService — Offline-first, capability-gated OS WebView manager.
 *
 * Design guarantees:
 *  - Pure mechanism-tier service (zero game binary bindings or platform headers).
 *  - Strict fail-closed offline asset resolution (blocks http/https/ws/file/content/intent).
 *  - Per-mod directory confinement, symlink escape rejection, executable blocklist, and CSP headers.
 *  - All platform UI/WebContent callbacks marshal through `MainThreadDispatcher` onto the GL thread.
 *  - Automatic pause/hide or close on GameScene entry, Safe Mode third-party guard, renderer crash
 *    recovery, and automatic per-mod teardown on `ModUnloadEvent`.
 */
class WebViewService final : public IWebViewPort {
public:
    static constexpr size_t kMaxAssetBytes = 32u * 1024u * 1024u;
    static constexpr size_t kMaxVfsMediaBytes = 16u * 1024u * 1024u;
    static constexpr size_t kMaxMessageBytes = 8u * 1024u * 1024u;
    static constexpr uint32_t kDefaultMaxConcurrent = 4u;

    struct MobileCallbacks;
    using CallbackSlot = core::ServiceInstanceSlot<WebViewService, MobileCallbacks>;
    using CallbackAccess = CallbackSlot::Access;
    [[nodiscard]] static CallbackAccess acquire_callback_target() { return {}; }

    explicit WebViewService(std::string mods_root_dir = {},
                            bool safe_mode = false,
                            core::ILogger* logger = nullptr,
                            MainThreadDispatcher* main_thread = nullptr,
                            std::function<void(bool)> backend_readiness = {});
    ~WebViewService() override;

    WebViewService(const WebViewService&) = delete;
    WebViewService& operator=(const WebViewService&) = delete;

    void shutdown();

    void bind_main_thread(MainThreadDispatcher* main_thread);
    void bind_backend(WebViewBackend backend);
    void set_mod_data_root_dir(std::string dir);
    void set_vfs_facet(core::IVfsFacet* vfs) noexcept;
    void set_safe_mode(bool safe_mode) noexcept;
    void set_max_concurrent(uint32_t max_concurrent) noexcept;
    void set_focus_listener(std::function<void(const WebFocusEvent&)> listener);
    [[nodiscard]] WebFocusEvent focus_state() const;

    bool export_to_mod_bus(core::ModBus& bus);

    /* Standalone test helper: drains bound MainThreadDispatcher on calling thread. */
    void drain_on_main_thread();

    /* IWebViewPort */
    [[nodiscard]] bool is_backend_available() const noexcept override;
    [[nodiscard]] WebViewStatus status() const override;

    WebViewOpenResult open(WebViewOpenSpec spec, WebViewCallbacks callbacks) override;
    bool close(uint64_t handle, std::string_view reason = "closed") override;
    bool post_message(uint64_t handle,
                      std::string_view event_name,
                      std::string_view payload_json,
                      std::string* out_error = nullptr) override;
    bool reply(uint64_t handle,
               uint64_t req_id,
               bool ok,
               std::string_view payload_or_error_json,
               std::string* out_error = nullptr) override;
    bool set_visible(uint64_t handle, bool visible) override;
    bool reload(uint64_t handle) override;
    [[nodiscard]] bool is_open(uint64_t handle) const override;
    [[nodiscard]] std::string owner_of(uint64_t handle) const override;
    size_t close_all_for_mod(std::string_view owner_mod_id, std::string_view reason = "mod_closed") override;
    bool mount_virtual_file(uint64_t handle,
                            std::string_view rel_path,
                            std::string content,
                            std::string_view mime_type = {}) override;
    bool capture_snapshot(uint64_t handle,
                          const WebViewCaptureOptions& opts,
                          WebViewCaptureCallback on_complete,
                          std::string* out_error = nullptr) override;
    bool release_snapshot(std::string_view snapshot_path) override;

    /* Lifecycle hooks invoked by WebViewModule */
    void on_scene_enter(std::string_view scene_name,
                        bool active_game,
                        ArkNodeHandle root,
                        bool chart_ready = false, uint64_t generation = 0);
    void on_gameplay_ready(ArkNodeHandle root, uint64_t generation = 0);
    void on_scene_exit(std::string_view scene_name, bool active_game, ArkNodeHandle root, uint64_t generation = 0);
    void on_viewport_changed(const FrameGeometrySnapshot& snapshot);
    uint32_t on_frame();
    void unregister_mod(std::string_view owner_mod_id);

    /* Thread-safe platform callbacks (invoked from Android UI/JavaBridge or iOS WebKit main queue) */
    [[nodiscard]] WebViewAssetResponse resolve_asset(uint64_t handle, std::string_view raw_url) const;
    void post_js_message(uint64_t handle, std::string raw_json);
    void post_closed(uint64_t handle, std::string reason);
    void post_back_pressed(uint64_t handle);
    void post_render_process_gone(uint64_t handle, bool crashed);
    void post_snapshot_captured(uint64_t handle,
                                uint64_t req_id,
                                bool ok,
                                std::string path_or_error,
                                int32_t width,
                                int32_t height);

    /* Shared helpers exposed for testing and platform backends */
    [[nodiscard]] static std::string build_bootstrap_js(uint64_t handle,
                                                        std::string_view initial_data_json,
                                                        const WebViewSafeAreaInsets& safe_area);
    [[nodiscard]] static std::string strict_csp_header();
    [[nodiscard]] static std::string mime_type_for_path(std::string_view path);
    [[nodiscard]] static bool is_allowed_vfs_media_extension(std::string_view rel_path) noexcept;
    [[nodiscard]] static bool is_blocked_asset_extension(std::string_view rel_path) noexcept;

private:
    struct VirtualFile {
        std::string content;
        std::string mime_type;
    };

    core::ResourceDomain ownership_;
    struct Invocation {
        AsyncRequest request;
        uint64_t page_id;
    };
    using Invocations = std::unordered_map<uint64_t, Invocation>;
    struct ViewInstance {
        core::OwnerToken token = core::current_owner();
        core::OwnerToken requester;
        uint64_t handle = 0;
        std::string owner_mod_id;
        std::string mod_root_dir;
        std::string mod_files_root;
        std::string entry_path;
        std::string bootstrap_js;
        WebViewMode mode = WebViewMode::Modal;
        bool transparent = false;
        bool backdrop_dismiss = true;
        bool close_on_back = true;
        bool close_on_gameplay = false;
        uint32_t gameplay_exit_grace_ms = 0;
        bool gameplay_grace_armed = false;
        bool waiting_gameplay_ready = false;
        int64_t gameplay_grace_deadline_ms = 0;
        bool allow_vfs_assets = false;
        bool caller_has_vfs_cap = false;
        bool privileged = false;
        bool visible = true;
        bool paused_for_gameplay = false;
        bool ready_fired = false;
        uint64_t revision = 1;
        std::string document;
        std::string retired_document;
        uint64_t min_document_epoch = 0;
        uint64_t newest_id = 0;
        std::bitset<MainThreadDispatcher::kTasksPerInstance> seen;
        Invocations invocations;
        MainThreadDispatcher::CompletionSlot close_slot;
        bool remember(uint64_t page_id);
        bool push_scene = true;
        ArkNodeHandle host_scene_root = kInvalidNodeHandle;
        ArkNodeHandle bound_scene_root = kInvalidNodeHandle;
        uint64_t bound_scene_generation = 0;
        bool persist_across_scenes = false;
        std::unordered_set<std::string> allowed_events;
        std::unordered_set<std::string> allowed_methods;
        size_t virtual_bytes = 0;
        bool budget_reserved = false;
        std::string dispatch_owner_key;
        std::function<void(ArkNodeHandle root, bool was_pushed)> dismiss_host_scene;
        std::function<bool(std::string_view, std::string&)> virtual_file_reader;
        std::unordered_map<std::string, VirtualFile> virtual_files;
        std::unordered_map<uint64_t, WebViewCaptureCallback> pending_captures;
        WebViewCallbacks callbacks;
    };

    struct TrackedSnapshot {
        std::string owner_mod_id;
        core::OwnerToken token;
        uint64_t handle = 0;
        uint64_t seq = 0;
    };

    void delete_snapshot_path_unlocked(const WebViewBackend& backend, const std::string& path) const;
    void cleanup_snapshots_for_mod(std::string_view owner_mod_id);

    void publish_backend_change(std::unique_lock<std::mutex>& lock, bool previous);
    void log(ArkLogLevel level, std::string_view msg) const;
    bool accessible_locked(uint64_t handle) const;
    bool run_on_main(uint64_t handle, std::function<void()> fn, bool closing = false);
    static void invalidate(Invocations requests);
    bool close_internal(uint64_t handle,
                        std::string_view reason,
                        bool notify_backend,
                        bool dismiss_host_scene);
    void dispatch_js_message_on_main(uint64_t handle, const std::string& raw_json, int64_t deadline_ms);
    WebFocusEvent focus_state_locked() const;
    void notify_visible_count();

    static bool normalize_relative_asset_path(std::string_view raw, std::string& out_clean) noexcept;
    static bool parse_virtual_url(std::string_view raw_url,
                                  std::string& out_mod_id,
                                  std::string& out_rel_path) noexcept;
    static bool read_confined_file(const std::string& base_dir,
                                   std::string_view rel_path,
                                   size_t max_bytes,
                                   std::string& out_bytes,
                                   std::string& out_err);

    std::string mods_root_dir_;
    std::string mod_data_root_dir_;
    core::ILogger* logger_ = nullptr;
    std::unique_ptr<MainThreadDispatcher> owned_dispatcher_;
    MainThreadDispatcher* main_thread_ = nullptr;
    core::IVfsFacet* vfs_ = nullptr;

    std::atomic<bool> safe_mode_{false};
    ArkNodeHandle current_scene_root_ = kInvalidNodeHandle;
    uint64_t current_scene_generation_ = 0;
    ArkNodeHandle gameplay_root_ = 0;
    uint64_t gameplay_generation_ = 0;
    std::atomic<bool> in_gameplay_{false};
    std::atomic<size_t> open_view_count_{0};
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::atomic<uint32_t> max_concurrent_{kDefaultMaxConcurrent};

    mutable std::mutex mutex_;
    WebViewBackend backend_{};
    std::function<void(const WebFocusEvent&)> focus_listener_;
    const std::function<void(bool)> backend_readiness_;
    bool publishing_backend_ = false;
    std::unordered_map<uint64_t, std::shared_ptr<ViewInstance>> views_;
    std::unordered_map<std::string, TrackedSnapshot> tracked_snapshots_;
    uint64_t next_capture_req_id_ = 1;
    uint64_t next_snapshot_seq_ = 1;

    core::ModBus* mod_bus_ = nullptr;
    ArkWebViewAPI c_api_{};
    CallbackSlot::Guard callback_registration_;
    core::ServiceInstanceSlot<WebViewService, ArkWebViewAPI>::Guard capi_registration_;
};

} // namespace ark::runtime
