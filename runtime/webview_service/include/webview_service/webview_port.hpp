#pragma once

#include "ark/core/activation.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/hal.hpp"
#include "host/node_handle.hpp"

namespace ark::runtime {

class WebViewService;

/* Platform adapter contract passed via `RuntimeContext::platform_adapters`. */
using WebViewBinder = std::function<void(WebViewService&, core::ILogger*)>;
inline constexpr std::string_view kWebViewBinderKey = "webview";

enum class WebViewMode : uint32_t {
    Modal = 0,
    Fullscreen = 1,
    Panel = 2,
    Scene = 3,
    HybridScene = 4,
};

struct WebViewStatus {
    bool backend_available = false;
    bool in_gameplay = false;
    bool safe_mode = false;
    uint32_t active_count = 0;
    uint32_t max_concurrent = 4;
};

struct WebViewSafeAreaInsets {
    float top = 0.0f;
    float bottom = 0.0f;
    float left = 0.0f;
    float right = 0.0f;
};

struct WebViewAssetResponse {
    int32_t status_code = 403;
    std::string mime_type = "text/plain; charset=utf-8";
    std::string csp_header;
    std::string body;
};

struct WebViewOpenSpec {
    std::string owner_mod_id;
    std::string mod_root_dir;
    std::string mod_files_root; /* Private per-mod data directory served read-only under /_data/ */
    std::string entry_path;     /* Relative to mod_root_dir (e.g. "ui/index.html") */
    std::string inline_html;    /* Optional inline HTML document served at /index.html */
    std::string title;
    std::string initial_data_json; /* Optional JSON value injected as window.arkWeb.initialData */
    WebViewMode mode = WebViewMode::Modal;
    float width_ratio = 0.86f;
    float height_ratio = 0.84f;
    bool transparent = false;
    bool initially_hidden = false;
    bool backdrop_dismiss = true;
    bool close_on_back = true;
    bool close_on_gameplay = false;
    uint32_t gameplay_exit_grace_ms = 0; /* Optional grace window to animate transition reveal into GameScene (0 = immediate close) */
    bool allow_vfs_assets = false;
    bool caller_has_vfs_cap = false;
    bool push_scene = true;
    std::string scene_id;
    ArkNodeHandle host_scene_root = kInvalidNodeHandle;
    std::function<void(ArkNodeHandle root, bool was_pushed)> dismiss_host_scene;

    /* Optional reader for bundled/embedded mod assets (e.g. ark.mod_manager). */
    std::function<bool(std::string_view rel_path, std::string& out_bytes)> virtual_file_reader;

    // Host-rendered settings pages stay private to the renderer but close with the requester.
    core::OwnerToken requester;
    bool host_rendered = false;
    bool untrusted_caller_paths = false; // Set on C-ABI open/open_v2 so raw caller paths are strictly confined.

    // A14 session ownership convergence: scene-generation binding & JS message allowlists.
    uint64_t scene_generation = 0;       /* Optional explicit scene generation (0 = adopt current active scene) */
    bool persist_across_scenes = false;  /* False by default: sessions cannot survive past their bound scene generation */
    std::vector<std::string> allowed_events;  /* When non-empty, only listed emit event names are delivered to host */
    std::vector<std::string> allowed_methods; /* When non-empty, only listed invoke method names are delivered to host */
};

struct WebViewCallbacks {
    std::function<void(uint64_t handle, const std::string& event_name, const std::string& payload_json)> on_message;
    std::function<void(uint64_t handle, uint64_t req_id, const std::string& method, const std::string& payload_json)> on_invoke;
    std::function<void(uint64_t handle, const std::string& reason)> on_close;
    std::function<void(uint64_t handle)> on_ready;
};

struct WebViewOpenResult {
    uint64_t handle = 0;
    ArkNodeHandle scene_root = kInvalidNodeHandle;
    std::string error;
};

struct WebViewCaptureOptions {
    std::string format = "jpg"; /* "jpg" | "png" */
    int32_t quality = 85;       /* 1..100 (JPEG quality) */
    float scale = 1.0f;         /* 0.25..1.0 render scale */
};

using WebViewCaptureCallback =
    std::function<void(bool ok, const std::string& path_or_error, int32_t width, int32_t height)>;

struct WebViewBackendOpenRequest {
    uint64_t handle = 0;
    std::string owner_mod_id;
    std::string entry_url;
    std::string title;
    std::string bootstrap_js;
    WebViewMode mode = WebViewMode::Modal;
    float width_ratio = 0.86f;
    float height_ratio = 0.84f;
    bool transparent = false;
    bool initially_hidden = false;
    bool backdrop_dismiss = true;
    bool close_on_back = true;
};

struct WebViewBackend {
    std::function<bool(const WebViewBackendOpenRequest& req, std::string& out_error)> open;
    std::function<void(uint64_t handle)> close;
    std::function<void(uint64_t handle, bool visible)> set_visible;
    std::function<void(uint64_t handle, bool paused)> set_paused;
    std::function<void(uint64_t handle, const std::string& js_code)> eval_js;
    std::function<void(uint64_t handle)> reload;
    std::function<WebViewSafeAreaInsets()> get_safe_area;
    std::function<bool(std::string_view asset_path, std::string& out_bytes)> read_host_bundle_asset;
    std::function<bool(uint64_t handle, uint64_t req_id, const WebViewCaptureOptions& opts, std::string& out_error)>
        capture_snapshot;
    std::function<void(const std::string& path)> delete_snapshot_file;
};

/**
 * Narrow pure-virtual service port for sandboxed offline OS WebView surfaces (`webview`).
 */
class IWebViewPort {
public:
    static constexpr std::string_view kPortName = "IWebViewPort";

    virtual ~IWebViewPort() = default;

    [[nodiscard]] virtual bool is_backend_available() const noexcept = 0;
    [[nodiscard]] virtual WebViewStatus status() const = 0;

    virtual WebViewOpenResult open(WebViewOpenSpec spec, WebViewCallbacks callbacks) = 0;
    virtual bool close(uint64_t handle, std::string_view reason = "closed") = 0;
    virtual bool post_message(uint64_t handle,
                              std::string_view event_name,
                              std::string_view payload_json,
                              std::string* out_error = nullptr) = 0;
    virtual bool reply(uint64_t handle,
                       uint64_t req_id,
                       bool ok,
                       std::string_view payload_or_error_json,
                       std::string* out_error = nullptr) = 0;
    virtual bool set_visible(uint64_t handle, bool visible) = 0;
    virtual bool reload(uint64_t handle) = 0;
    [[nodiscard]] virtual bool is_open(uint64_t handle) const = 0;
    [[nodiscard]] virtual std::string owner_of(uint64_t handle) const = 0;
    virtual size_t close_all_for_mod(std::string_view owner_mod_id, std::string_view reason = "mod_closed") = 0;
    virtual bool mount_virtual_file(uint64_t handle,
                                    std::string_view rel_path,
                                    std::string content,
                                    std::string_view mime_type = {}) = 0;
    virtual bool capture_snapshot(uint64_t handle,
                                  const WebViewCaptureOptions& opts,
                                  WebViewCaptureCallback on_complete,
                                  std::string* out_error = nullptr) {
        (void)handle;
        (void)opts;
        (void)on_complete;
        if (out_error) *out_error = "WebView snapshot capture is unsupported";
        return false;
    }
    virtual bool release_snapshot(std::string_view snapshot_path) {
        (void)snapshot_path;
        return false;
    }
};

} // namespace ark::runtime
