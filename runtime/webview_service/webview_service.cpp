#include "webview_service/webview_service.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

#include "ark/core/core_facets.hpp"
#include "ark/core/fs_utf8.hpp"
#include "ark/core/json.hpp"
#include "ark/core/resource_budget.hpp"
#include "ark/core/vfs.hpp"
#include "host/generated/ark_webview_api.generated.hpp"

namespace ark::runtime {

namespace {

namespace fs = std::filesystem;

uint64_t next_webview_handle_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

constexpr int64_t kInvokeTimeoutMs = 15000;

int64_t steady_now_ms() noexcept {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void copy_cstr(std::string_view src, char* dst, size_t cap) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string ascii_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

int hex_digit(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool url_decode_strict(std::string_view in, std::string& out) noexcept {
    out.clear();
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        const char ch = in[i];
        if (ch == '%') {
            if (i + 2 >= in.size()) return false;
            const int hi = hex_digit(in[i + 1]);
            const int lo = hex_digit(in[i + 2]);
            if (hi < 0 || lo < 0) return false;
            const unsigned char decoded = static_cast<unsigned char>((hi << 4) | lo);
            if (decoded == 0) return false; /* Reject NUL injection */
            out.push_back(static_cast<char>(decoded));
            i += 2;
        } else {
            if (ch == '\0') return false;
            out.push_back(ch);
        }
    }
    return true;
}

bool is_valid_mod_id_token(std::string_view id) noexcept {
    if (id.empty() || id.size() > 128) return false;
    if (id == "." || id == "..") return false;
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool path_is_within_canonical(const fs::path& candidate, const fs::path& root) {
    auto cit = candidate.begin();
    auto rit = root.begin();
    for (; rit != root.end(); ++rit, ++cit) {
        if (cit == candidate.end() || *cit != *rit) return false;
    }
    return true;
}

bool is_valid_json_or_empty(std::string_view s) {
    if (s.empty()) return true;
    auto parsed = core::json::parse(s);
    return parsed.has_value();
}

std::string json_quote(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    core::json::serialize_string(s, out);
    return out;
}

WebViewAssetResponse make_error_response(int32_t code, std::string_view message) {
    WebViewAssetResponse resp;
    resp.status_code = code;
    resp.mime_type = "text/plain; charset=utf-8";
    resp.csp_header = WebViewService::strict_csp_header();
    resp.body = std::string(message);
    return resp;
}

std::string escape_inline_script_body(std::string_view js) {
    std::string out;
    out.reserve(js.size() + 32);
    for (size_t i = 0; i < js.size(); ++i) {
        if (js[i] == '<' && i + 1 < js.size() && js[i + 1] == '/') {
            out += "<\\/";
            ++i;
            continue;
        }
        if (js[i] == '<' && i + 3 < js.size() && js[i + 1] == '!' && js[i + 2] == '-' && js[i + 3] == '-') {
            out += "<\\!--";
            i += 3;
            continue;
        }
        if (static_cast<unsigned char>(js[i]) == 0xE2 && i + 2 < js.size() &&
            static_cast<unsigned char>(js[i + 1]) == 0x80 &&
            (static_cast<unsigned char>(js[i + 2]) == 0xA8 || static_cast<unsigned char>(js[i + 2]) == 0xA9)) {
            out += (static_cast<unsigned char>(js[i + 2]) == 0xA8) ? "\\u2028" : "\\u2029";
            i += 2;
            continue;
        }
        out.push_back(js[i]);
    }
    return out;
}

size_t find_html_tag_outside_comments(std::string_view lower, std::string_view tag_prefix, bool require_boundary) noexcept {
    size_t pos = 0;
    while (pos < lower.size()) {
        if (lower.compare(pos, 4, "<!--") == 0) {
            const size_t end_comment = lower.find("-->", pos + 4);
            if (end_comment == std::string_view::npos) return std::string_view::npos;
            pos = end_comment + 3;
            continue;
        }
        if (lower.compare(pos, tag_prefix.size(), tag_prefix) == 0) {
            if (!require_boundary) return pos;
            const size_t after = pos + tag_prefix.size();
            if (after < lower.size()) {
                const char c = lower[after];
                if (c == '>' || c == '/' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                    return pos;
                }
            }
        }
        ++pos;
    }
    return std::string_view::npos;
}

std::string inject_bootstrap_into_html(std::string html, std::string_view bootstrap_js) {
    if (bootstrap_js.empty()) return html;
    if (html.find("/*__ark_bootstrap__*/") != std::string::npos) return html;
    std::string tag = "<script>/*__ark_bootstrap__*/\n";
    tag += escape_inline_script_body(bootstrap_js);
    tag += "</script>\n";

    const std::string lower = ascii_lower(html);
    size_t insert_pos = std::string::npos;
    if (const size_t head_pos = find_html_tag_outside_comments(lower, "<head", true);
        head_pos != std::string::npos) {
        const size_t head_gt = lower.find('>', head_pos);
        if (head_gt != std::string::npos) insert_pos = head_gt + 1;
    }
    if (insert_pos == std::string::npos) {
        if (const size_t script_pos = find_html_tag_outside_comments(lower, "<script", true);
            script_pos != std::string::npos) {
            insert_pos = script_pos;
        }
    }
    if (insert_pos == std::string::npos) {
        if (const size_t dt_pos = find_html_tag_outside_comments(lower, "<!doctype", true);
            dt_pos != std::string::npos) {
            const size_t dt_gt = lower.find('>', dt_pos);
            if (dt_gt != std::string::npos) insert_pos = dt_gt + 1;
        }
    }
    if (insert_pos == std::string::npos) insert_pos = 0;
    html.insert(insert_pos, tag);
    return html;
}

/* ==================== C-ABI Trampolines (`ark:webview` v1.0) ==================== */

using CAbiSlot = core::ServiceInstanceSlot<WebViewService, ArkWebViewAPI>;

bool capi_get_status(ArkWebViewStatus* out_status) {
    if (!out_status) return false;
    auto* svc = CAbiSlot::get();
    if (!svc) return false;
    const auto st = svc->status();
    out_status->struct_size = sizeof(ArkWebViewStatus);
    out_status->active_count = st.active_count;
    out_status->max_concurrent = st.max_concurrent;
    out_status->backend_available = st.backend_available ? 1u : 0u;
    out_status->in_gameplay = st.in_gameplay ? 1u : 0u;
    out_status->safe_mode = st.safe_mode ? 1u : 0u;
    out_status->reserved0 = 0u;
    return true;
}

uint64_t capi_open(const ArkWebViewOpenSpec* raw_spec,
                   const ArkWebViewCallbacks* raw_cb,
                   char* out_err,
                   size_t out_err_cap) {
    if (!raw_spec || raw_spec->struct_size < sizeof(ArkWebViewOpenSpec)) {
        copy_cstr("Invalid ArkWebViewOpenSpec", out_err, out_err_cap);
        return 0;
    }
    auto* svc = CAbiSlot::get();
    if (!svc) {
        copy_cstr("WebViewService unavailable", out_err, out_err_cap);
        return 0;
    }

    WebViewOpenSpec spec;
    spec.owner_mod_id = raw_spec->owner_mod_id ? raw_spec->owner_mod_id : "";
    core::OwnerScope executor(core::native_resource_owner(spec.owner_mod_id));
    if (!executor.entered()) {
        copy_cstr("WebView owner retired", out_err, out_err_cap);
        return 0;
    }
    const auto active_owner = core::current_owner();
    spec.untrusted_caller_paths = true;
    spec.mod_root_dir = raw_spec->mod_root_dir ? raw_spec->mod_root_dir : "";
    spec.entry_path = raw_spec->entry_path ? raw_spec->entry_path : "";
    spec.inline_html = raw_spec->inline_html ? raw_spec->inline_html : "";
    spec.title = raw_spec->title ? raw_spec->title : "";
    spec.initial_data_json = raw_spec->initial_data_json ? raw_spec->initial_data_json : "";
    spec.mode = raw_spec->mode <= static_cast<uint32_t>(WebViewMode::HybridScene)
                    ? static_cast<WebViewMode>(raw_spec->mode)
                    : WebViewMode::Modal;
    spec.width_ratio = raw_spec->width_ratio > 0.0f ? raw_spec->width_ratio : 0.86f;
    spec.height_ratio = raw_spec->height_ratio > 0.0f ? raw_spec->height_ratio : 0.84f;
    spec.transparent = raw_spec->transparent != 0;
    spec.backdrop_dismiss = raw_spec->backdrop_dismiss != 0;
    spec.close_on_back = raw_spec->close_on_back != 0;
    spec.close_on_gameplay = raw_spec->close_on_gameplay != 0;
    spec.allow_vfs_assets = raw_spec->allow_vfs_assets != 0;
    // Fail-closed: C-ABI never grants VFS media access without an authenticated owner holding ARK_CAP_VFS_OVERLAY.
    spec.caller_has_vfs_cap = core::is_manager() || (active_owner && active_owner->permits(ARK_CAP_VFS_OVERLAY));
    spec.push_scene = raw_spec->push_scene != 0;

    WebViewCallbacks cbs;
    if (raw_cb && raw_cb->struct_size >= sizeof(ArkWebViewCallbacks)) {
        void* ud = raw_cb->user_data;
        if (raw_cb->on_message) {
            auto fn = raw_cb->on_message;
            cbs.on_message = [fn, ud](uint64_t h, const std::string& ev, const std::string& pl) {
                fn(h, ev.c_str(), pl.c_str(), ud);
            };
        }
        if (raw_cb->on_invoke) {
            auto fn = raw_cb->on_invoke;
            cbs.on_invoke = [fn, ud](uint64_t h, uint64_t req_id, const std::string& method, const std::string& pl) {
                fn(h, req_id, method.c_str(), pl.c_str(), ud);
            };
        }
        if (raw_cb->on_close) {
            auto fn = raw_cb->on_close;
            cbs.on_close = [fn, ud](uint64_t h, const std::string& reason) {
                fn(h, reason.c_str(), ud);
            };
        }
        if (raw_cb->on_ready) {
            auto fn = raw_cb->on_ready;
            cbs.on_ready = [fn, ud](uint64_t h) { fn(h, ud); };
        }
    }

    const auto res = svc->open(std::move(spec), std::move(cbs));
    if (res.handle == 0) {
        copy_cstr(res.error, out_err, out_err_cap);
    }
    return res.handle;
}

uint64_t capi_open_v2(const ArkWebViewOpenSpecV2* raw_spec,
                      const ArkWebViewCallbacks* raw_cb,
                      char* out_err,
                      size_t out_err_cap) {
    if (!raw_spec || raw_spec->struct_size < sizeof(ArkWebViewOpenSpecV2)) {
        copy_cstr("Invalid ArkWebViewOpenSpecV2", out_err, out_err_cap);
        return 0;
    }
    auto* svc = CAbiSlot::get();
    if (!svc) {
        copy_cstr("WebViewService unavailable", out_err, out_err_cap);
        return 0;
    }

    WebViewOpenSpec spec;
    spec.owner_mod_id = raw_spec->owner_mod_id ? raw_spec->owner_mod_id : "";
    core::OwnerScope executor(core::native_resource_owner(spec.owner_mod_id));
    if (!executor.entered()) {
        copy_cstr("WebView owner retired", out_err, out_err_cap);
        return 0;
    }
    const auto active_owner = core::current_owner();
    spec.untrusted_caller_paths = true;
    spec.mod_root_dir = raw_spec->mod_root_dir ? raw_spec->mod_root_dir : "";
    spec.mod_files_root = raw_spec->mod_files_root ? raw_spec->mod_files_root : "";
    spec.entry_path = raw_spec->entry_path ? raw_spec->entry_path : "";
    spec.inline_html = raw_spec->inline_html ? raw_spec->inline_html : "";
    spec.title = raw_spec->title ? raw_spec->title : "";
    spec.initial_data_json = raw_spec->initial_data_json ? raw_spec->initial_data_json : "";
    spec.mode = raw_spec->mode <= static_cast<uint32_t>(WebViewMode::HybridScene)
                    ? static_cast<WebViewMode>(raw_spec->mode)
                    : WebViewMode::Modal;
    spec.width_ratio = raw_spec->width_ratio > 0.0f ? raw_spec->width_ratio : 0.86f;
    spec.height_ratio = raw_spec->height_ratio > 0.0f ? raw_spec->height_ratio : 0.84f;
    spec.transparent = raw_spec->transparent != 0;
    spec.backdrop_dismiss = raw_spec->backdrop_dismiss != 0;
    spec.close_on_back = raw_spec->close_on_back != 0;
    spec.close_on_gameplay = raw_spec->close_on_gameplay != 0;
    spec.allow_vfs_assets = raw_spec->allow_vfs_assets != 0;
    spec.caller_has_vfs_cap = core::is_manager() || (active_owner && active_owner->permits(ARK_CAP_VFS_OVERLAY));
    spec.push_scene = raw_spec->push_scene != 0;
    spec.persist_across_scenes = raw_spec->persist_across_scenes != 0;

    WebViewCallbacks cbs;
    if (raw_cb && raw_cb->struct_size >= sizeof(ArkWebViewCallbacks)) {
        void* ud = raw_cb->user_data;
        if (raw_cb->on_message) {
            auto fn = raw_cb->on_message;
            cbs.on_message = [fn, ud](uint64_t h, const std::string& ev, const std::string& pl) {
                fn(h, ev.c_str(), pl.c_str(), ud);
            };
        }
        if (raw_cb->on_invoke) {
            auto fn = raw_cb->on_invoke;
            cbs.on_invoke = [fn, ud](uint64_t h, uint64_t req_id, const std::string& method, const std::string& pl) {
                fn(h, req_id, method.c_str(), pl.c_str(), ud);
            };
        }
        if (raw_cb->on_close) {
            auto fn = raw_cb->on_close;
            cbs.on_close = [fn, ud](uint64_t h, const std::string& reason) {
                fn(h, reason.c_str(), ud);
            };
        }
        if (raw_cb->on_ready) {
            auto fn = raw_cb->on_ready;
            cbs.on_ready = [fn, ud](uint64_t h) { fn(h, ud); };
        }
    }

    const auto res = svc->open(std::move(spec), std::move(cbs));
    if (res.handle == 0) {
        copy_cstr(res.error, out_err, out_err_cap);
    }
    return res.handle;
}

bool capi_close(uint64_t handle, const char* reason) {
    auto* svc = CAbiSlot::get();
    return svc && svc->close(handle, reason ? std::string_view(reason) : std::string_view("closed"));
}

bool capi_post_message(uint64_t handle,
                       const char* event_name,
                       const char* payload_json,
                       char* out_err,
                       size_t out_err_cap) {
    auto* svc = CAbiSlot::get();
    if (!svc) {
        copy_cstr("WebViewService unavailable", out_err, out_err_cap);
        return false;
    }
    std::string err;
    const bool ok = svc->post_message(handle,
                                      event_name ? std::string_view(event_name) : std::string_view{},
                                      payload_json ? std::string_view(payload_json) : std::string_view("null"),
                                      &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok;
}

bool capi_reply(uint64_t handle,
                uint64_t req_id,
                bool ok_flag,
                const char* payload_or_error_json,
                char* out_err,
                size_t out_err_cap) {
    auto* svc = CAbiSlot::get();
    if (!svc) {
        copy_cstr("WebViewService unavailable", out_err, out_err_cap);
        return false;
    }
    std::string err;
    const bool ok = svc->reply(handle,
                               req_id,
                               ok_flag,
                               payload_or_error_json ? std::string_view(payload_or_error_json) : std::string_view("null"),
                               &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok;
}

bool capi_set_visible(uint64_t handle, bool visible) {
    auto* svc = CAbiSlot::get();
    return svc && svc->set_visible(handle, visible);
}

bool capi_reload(uint64_t handle) {
    auto* svc = CAbiSlot::get();
    return svc && svc->reload(handle);
}

bool capi_is_open(uint64_t handle) {
    auto* svc = CAbiSlot::get();
    return svc && svc->is_open(handle);
}

uint32_t capi_close_all_for_mod(const char* owner_mod_id, const char* reason) {
    auto* svc = CAbiSlot::get();
    if (!svc || !owner_mod_id) return 0u;
    core::OwnerScope executor(core::native_resource_owner(owner_mod_id));
    if (!executor.entered()) return 0u;
    return static_cast<uint32_t>(
        svc->close_all_for_mod(owner_mod_id, reason ? std::string_view(reason) : std::string_view("mod_closed")));
}

bool capi_mount_virtual_file(uint64_t handle,
                             const char* rel_path,
                             const char* content_utf8,
                             size_t content_len,
                             const char* mime_type) {
    auto* svc = CAbiSlot::get();
    if (!svc || !rel_path) return false;
    std::string body;
    if (content_utf8 && content_len > 0) {
        body.assign(content_utf8, content_len);
    }
    return svc->mount_virtual_file(handle, rel_path, std::move(body),
                                   mime_type ? std::string_view(mime_type) : std::string_view{});
}

void capi_unregister_mod(const char* owner_mod_id) {
    auto* svc = CAbiSlot::get();
    if (!svc || !owner_mod_id) return;
    core::OwnerScope executor(core::native_resource_owner(owner_mod_id));
    if (!executor.entered()) return;
    svc->unregister_mod(owner_mod_id);
}

} // namespace

WebViewService::WebViewService(std::string mods_root_dir,
                               bool safe_mode,
                               core::ILogger* logger,
                               MainThreadDispatcher* main_thread,
                               std::function<void(bool)> backend_readiness)
    : mods_root_dir_(std::move(mods_root_dir)),
      mod_data_root_dir_([&]() -> std::string {
          if (mods_root_dir_.empty()) return {};
          const fs::path p = core::path_from_utf8(mods_root_dir_);
          if (!p.has_parent_path()) return {};
          return core::path_to_generic_utf8(p.parent_path() / "mod_data");
      }()),
      logger_(logger),
      owned_dispatcher_(main_thread ? nullptr : std::make_unique<MainThreadDispatcher>()),
      main_thread_(main_thread ? main_thread : owned_dispatcher_.get()),
      safe_mode_(safe_mode),
      backend_readiness_(std::move(backend_readiness)),
      c_api_(idl::make_ArkWebViewAPI(
          &capi_get_status, &capi_open, &capi_close, &capi_post_message, &capi_reply,
          &capi_set_visible, &capi_reload, &capi_is_open, &capi_close_all_for_mod,
          &capi_mount_virtual_file, &capi_unregister_mod, &capi_open_v2)),
      callback_registration_(this),
      capi_registration_(this) {}

WebViewService::~WebViewService() {
    shutdown();
}

void WebViewService::shutdown() {
    if (!alive_->exchange(false, std::memory_order_acq_rel)) return;
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, c_api_);
        mod_bus_ = nullptr;
    }
    callback_registration_.reset();
    capi_registration_.reset();

    struct ClosingBudget {
        std::shared_ptr<ViewInstance> inst;
        bool release_budget = false;
        size_t release_vbytes = 0;
        core::OwnerToken budget_owner;
    };
    std::vector<ClosingBudget> closing;
    std::vector<std::string> snapshot_paths;
    WebViewBackend backend_copy;
    MainThreadDispatcher* mt_copy = nullptr;
    {
        std::unique_lock lock(mutex_);
        backend_copy = std::move(backend_);
        mt_copy = main_thread_;
        closing.reserve(views_.size());
        for (auto& [_, inst] : views_) {
            ClosingBudget item;
            item.release_budget = std::exchange(inst->budget_reserved, false);
            item.release_vbytes = std::exchange(inst->virtual_bytes, 0);
            item.budget_owner = inst->requester ? inst->requester : inst->token;
            item.inst = std::move(inst);
            closing.push_back(std::move(item));
        }
        views_.clear();
        open_view_count_.store(0u, std::memory_order_release);
        snapshot_paths.reserve(tracked_snapshots_.size());
        for (const auto& [path, _] : tracked_snapshots_) {
            snapshot_paths.push_back(path);
        }
        tracked_snapshots_.clear();
        backend_ = {};
        publish_backend_change(lock, static_cast<bool>(backend_copy.open));
    }
    notify_visible_count();
    for (const auto& path : snapshot_paths) {
        delete_snapshot_path_unlocked(backend_copy, path);
    }

    for (auto& item : closing) {
        auto& inst = item.inst;
        if (mt_copy && !inst->dispatch_owner_key.empty()) {
            mt_copy->cancel_for_owner(inst->dispatch_owner_key);
        }
        if (item.release_budget && item.budget_owner) {
            if (auto* ledger = item.budget_owner->budget_if_allocated()) {
                ledger->release(core::BudgetBucket::WebViewSessions, 1);
                if (item.release_vbytes > 0) {
                    ledger->release(core::BudgetBucket::WebViewVirtualBytes, item.release_vbytes);
                }
            }
        }
        invalidate(std::move(inst->invocations));
        if (backend_copy.close) {
            backend_copy.close(inst->handle);
        }
        if (inst->host_scene_root != kInvalidNodeHandle && inst->dismiss_host_scene) {
            inst->dismiss_host_scene(inst->host_scene_root, inst->push_scene);
            inst->host_scene_root = kInvalidNodeHandle;
        }
        inst->callbacks = {};
    }
}

void WebViewService::bind_main_thread(MainThreadDispatcher* main_thread) {
    MainThreadDispatcher* prev = nullptr;
    std::vector<std::string> cancel_keys;
    std::vector<Invocations> retired_lists;
    {
        std::lock_guard lock(mutex_);
        prev = main_thread_;
        if (prev && prev != main_thread) {
            for (auto& [_, inst] : views_) {
                if (!inst->dispatch_owner_key.empty()) cancel_keys.push_back(inst->dispatch_owner_key);
                if (!inst->invocations.empty()) {
                    Invocations tmp;
                    tmp.swap(inst->invocations);
                    retired_lists.push_back(std::move(tmp));
                }
            }
        }
        if (!main_thread && !owned_dispatcher_) owned_dispatcher_ = std::make_unique<MainThreadDispatcher>();
        main_thread_ = main_thread ? main_thread : owned_dispatcher_.get();
    }
    if (prev && prev != main_thread) {
        for (const auto& k : cancel_keys) prev->cancel_for_owner(k);
        for (auto& inv : retired_lists) invalidate(std::move(inv));
    }
}

void WebViewService::bind_backend(WebViewBackend backend) {
    std::unique_lock lock(mutex_);
    if (!alive_->load(std::memory_order_acquire)) return;
    std::swap(backend_, backend);
    publish_backend_change(lock, static_cast<bool>(backend.open));
}

void WebViewService::publish_backend_change(std::unique_lock<std::mutex>& lock, bool previous) {
    if (!backend_readiness_ || publishing_backend_) return;
    // A concurrent or reentrant bind can change the backend while the sink
    // runs. One notifier drains those changes in order without holding mutex_.
    while (previous != static_cast<bool>(backend_.open)) {
        previous = static_cast<bool>(backend_.open);
        publishing_backend_ = true;
        lock.unlock();
        try {
            backend_readiness_(previous);
        } catch (...) {
            // Publication must not interrupt view teardown during shutdown.
            log(ARK_LOG_ERROR, "WebView backend readiness notification failed");
        }
        lock.lock();
        publishing_backend_ = false;
    }
}

void WebViewService::set_mod_data_root_dir(std::string dir) {
    std::lock_guard lock(mutex_);
    mod_data_root_dir_ = std::move(dir);
}

void WebViewService::set_vfs_facet(core::IVfsFacet* vfs) noexcept {
    std::lock_guard lock(mutex_);
    vfs_ = vfs;
}

void WebViewService::set_safe_mode(bool safe_mode) noexcept {
    safe_mode_.store(safe_mode, std::memory_order_release);
}

void WebViewService::set_max_concurrent(uint32_t max_concurrent) noexcept {
    max_concurrent_.store(std::max<uint32_t>(1u, std::min<uint32_t>(max_concurrent, 16u)),
                          std::memory_order_release);
}

bool WebViewService::export_to_mod_bus(core::ModBus& bus) {
    if (!alive_->load(std::memory_order_acquire)) return false;
    if (mod_bus_ && mod_bus_ != &bus) return false;
    if (!idl::export_api(bus, c_api_)) return false;
    mod_bus_ = &bus;
    return true;
}

void WebViewService::drain_on_main_thread() {
    MainThreadDispatcher* mt = nullptr;
    {
        std::lock_guard lock(mutex_);
        mt = main_thread_;
    }
    if (mt) {
        (void)mt->drain();
    }
}

bool WebViewService::is_backend_available() const noexcept {
    std::lock_guard lock(mutex_);
    return static_cast<bool>(backend_.open);
}

WebViewStatus WebViewService::status() const {
    std::lock_guard lock(mutex_);
    WebViewStatus st;
    st.backend_available = static_cast<bool>(backend_.open);
    st.in_gameplay = in_gameplay_.load(std::memory_order_acquire);
    st.safe_mode = safe_mode_.load(std::memory_order_acquire);
    st.active_count = static_cast<uint32_t>(views_.size());
    st.max_concurrent = max_concurrent_.load(std::memory_order_acquire);
    return st;
}

bool WebViewService::is_blocked_asset_extension(std::string_view rel_path) noexcept {
    const std::string lower = ascii_lower(rel_path);
    static constexpr std::array<std::string_view, 16> kBlocked = {
        ".so", ".dylib", ".dll", ".dex", ".apk", ".jar", ".elf", ".oat",
        ".sh", ".exe", ".bat", ".cmd", ".ps1", ".lua", ".luac", ".wasm"
    };
    for (std::string_view ext : kBlocked) {
        if (lower.ends_with(ext)) return true;
    }
    return false;
}

bool WebViewService::is_allowed_vfs_media_extension(std::string_view rel_path) noexcept {
    const std::string lower = ascii_lower(rel_path);
    static constexpr std::array<std::string_view, 12> kAllowed = {
        ".png", ".jpg", ".jpeg", ".webp", ".gif", ".svg", ".woff2", ".woff", ".ttf", ".otf",
        ".ogg", ".wav"
    };
    for (std::string_view ext : kAllowed) {
        if (lower.ends_with(ext)) return true;
    }
    return false;
}

std::string WebViewService::strict_csp_header() {
    return "default-src 'self' data: blob:; "
           "connect-src 'none'; "
           "script-src 'self' 'unsafe-inline'; "
           "style-src 'self' 'unsafe-inline'; "
           "img-src 'self' data: blob:; "
           "font-src 'self' data:; "
           "media-src 'self' blob:; "
           "object-src 'none'; "
           "frame-src 'none'; "
           "child-src 'none'; "
           "worker-src 'none'; "
           "frame-ancestors 'none'; "
           "base-uri 'none'; "
           "form-action 'none';";
}

std::string WebViewService::mime_type_for_path(std::string_view path) {
    const std::string lower = ascii_lower(path);
    if (lower.ends_with(".html") || lower.ends_with(".htm")) return "text/html; charset=utf-8";
    if (lower.ends_with(".css")) return "text/css; charset=utf-8";
    if (lower.ends_with(".js") || lower.ends_with(".mjs")) return "application/javascript; charset=utf-8";
    if (lower.ends_with(".json")) return "application/json; charset=utf-8";
    if (lower.ends_with(".svg")) return "image/svg+xml";
    if (lower.ends_with(".png")) return "image/png";
    if (lower.ends_with(".jpg") || lower.ends_with(".jpeg")) return "image/jpeg";
    if (lower.ends_with(".webp")) return "image/webp";
    if (lower.ends_with(".gif")) return "image/gif";
    if (lower.ends_with(".ico")) return "image/x-icon";
    if (lower.ends_with(".woff2")) return "font/woff2";
    if (lower.ends_with(".woff")) return "font/woff";
    if (lower.ends_with(".ttf")) return "font/ttf";
    if (lower.ends_with(".otf")) return "font/otf";
    if (lower.ends_with(".ogg")) return "audio/ogg";
    if (lower.ends_with(".wav")) return "audio/wav";
    if (lower.ends_with(".mp3")) return "audio/mpeg";
    if (lower.ends_with(".atlas")) return "text/plain; charset=utf-8";
    if (lower.ends_with(".skel")) return "application/octet-stream";
    if (lower.ends_with(".txt")) return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

bool WebViewService::normalize_relative_asset_path(std::string_view raw, std::string& out_clean) noexcept {
    out_clean.clear();
    std::string decoded;
    if (!url_decode_strict(raw, decoded)) return false;

    std::string_view sv(decoded);
    while (!sv.empty() && sv.front() == '/') sv.remove_prefix(1);
    if (sv.empty()) {
        out_clean = "index.html";
        return true;
    }

    size_t pos = 0;
    int depth = 0;
    while (pos < sv.size()) {
        const size_t slash = sv.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos)
                                         ? sv.substr(pos)
                                         : sv.substr(pos, slash - pos);
        if (seg.empty()) {
            if (slash == std::string_view::npos) break;
            pos = slash + 1;
            continue;
        }
        if (seg == "." || seg == ".." || seg.size() > 180) return false;
        for (unsigned char c : seg) {
            if (c < 0x20 || c == '\\' || c == ':') return false;
        }
        if (++depth > 16) return false;
        if (!out_clean.empty()) out_clean.push_back('/');
        out_clean.append(seg);
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    if (out_clean.empty()) out_clean = "index.html";
    return true;
}

bool WebViewService::parse_virtual_url(std::string_view raw_url,
                                       std::string& out_mod_id,
                                       std::string& out_rel_path) noexcept {
    out_mod_id.clear();
    out_rel_path.clear();
    if (raw_url.empty() || raw_url.size() > 2048) return false;

    /* Strip query string and fragment before inspecting path */
    const size_t qpos = raw_url.find_first_of("?#");
    if (qpos != std::string_view::npos) {
        raw_url = raw_url.substr(0, qpos);
    }

    const size_t scheme_sep = raw_url.find("://");
    if (scheme_sep == std::string_view::npos) return false;
    const std::string scheme = ascii_lower(raw_url.substr(0, scheme_sep));
    const std::string_view rest = raw_url.substr(scheme_sep + 3);

    if (scheme == "ark-mod") {
        const size_t slash = rest.find('/');
        const std::string_view mod_id = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
        const std::string_view rel = (slash == std::string_view::npos) ? std::string_view{} : rest.substr(slash + 1);
        if (!is_valid_mod_id_token(mod_id)) return false;
        out_mod_id = std::string(mod_id);
        return normalize_relative_asset_path(rel, out_rel_path);
    }

    if (scheme == "https") {
        const size_t slash = rest.find('/');
        if (slash == std::string_view::npos) return false;
        const std::string host = ascii_lower(rest.substr(0, slash));
        if (host != "ark-mod.invalid") return false;
        const std::string_view after_host = rest.substr(slash + 1);
        const size_t slash2 = after_host.find('/');
        const std::string_view mod_id = (slash2 == std::string_view::npos) ? after_host : after_host.substr(0, slash2);
        const std::string_view rel = (slash2 == std::string_view::npos) ? std::string_view{} : after_host.substr(slash2 + 1);
        if (!is_valid_mod_id_token(mod_id)) return false;
        out_mod_id = std::string(mod_id);
        return normalize_relative_asset_path(rel, out_rel_path);
    }

    return false;
}

bool WebViewService::read_confined_file(const std::string& base_dir,
                                        std::string_view rel_path,
                                        size_t max_bytes,
                                        std::string& out_bytes,
                                        std::string& out_err) {
    if (base_dir.empty()) {
        out_err = "Mod asset directory unavailable";
        return false;
    }
    std::error_code ec;
    const fs::path base_canon = fs::weakly_canonical(core::path_from_utf8(base_dir), ec);
    if (ec || base_canon.empty() || !fs::is_directory(base_canon, ec)) {
        out_err = "Mod asset directory missing";
        return false;
    }

    const fs::path raw_target = base_canon / core::path_from_utf8(rel_path);
    const fs::path target_canon = fs::canonical(raw_target, ec);
    if (ec || !path_is_within_canonical(target_canon, base_canon)) {
        out_err = "Asset path escapes mod sandbox";
        return false;
    }
    if (!fs::is_regular_file(target_canon, ec) || ec) {
        out_err = "Asset not found";
        return false;
    }
    const auto sz = fs::file_size(target_canon, ec);
    if (ec || sz > max_bytes) {
        out_err = "Asset exceeds size limit";
        return false;
    }

    std::ifstream ifs(target_canon, std::ios::binary);
    if (!ifs) {
        out_err = "Failed opening asset";
        return false;
    }
    out_bytes.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        ifs.read(out_bytes.data(), static_cast<std::streamsize>(sz));
        if (!ifs) {
            out_bytes.clear();
            out_err = "Failed reading asset";
            return false;
        }
    }
    return true;
}

std::string WebViewService::build_bootstrap_js(uint64_t handle,
                                               std::string_view initial_data_json,
                                               const WebViewSafeAreaInsets& safe_area) {
    const std::string init_json =
        (!initial_data_json.empty() && is_valid_json_or_empty(initial_data_json))
            ? std::string(initial_data_json)
            : std::string("null");

    char sa_buf[256]{};
    std::snprintf(sa_buf, sizeof(sa_buf),
                  "{top:%.5f,bottom:%.5f,left:%.5f,right:%.5f}",
                  static_cast<double>(std::clamp(safe_area.top, 0.0f, 0.45f)),
                  static_cast<double>(std::clamp(safe_area.bottom, 0.0f, 0.45f)),
                  static_cast<double>(std::clamp(safe_area.left, 0.0f, 0.45f)),
                  static_cast<double>(std::clamp(safe_area.right, 0.0f, 0.45f)));

    static std::atomic<uint64_t> bootstrap_epoch_seq{1};
    const uint64_t base_epoch_seed = bootstrap_epoch_seq.fetch_add(1, std::memory_order_relaxed);
    std::ostringstream js;
    js << "(function(){\n"
       << "if(window.arkWeb && window.arkWeb.__initialized) return;\n"
       << "var _seq=1, _pending={}, _listeners={}, _readySent=false, _revealed=false;\n"
       << "var _epoch=" << base_epoch_seed << ";\n"
       << "try{\n"
       << "  var _ek='__ark_doc_epoch_" << handle << "';\n"
       << "  var _prev=Number(window.sessionStorage && window.sessionStorage.getItem(_ek))||0;\n"
       << "  _epoch=Math.max(_epoch,_prev+1);\n"
       << "  if(window.sessionStorage) window.sessionStorage.setItem(_ek,String(_epoch));\n"
       << "}catch(e){\n"
       << "  var _now=(window.performance && performance.timeOrigin)||Date.now();\n"
       << "  _epoch=Math.max(_epoch,Math.floor(_now*1000));\n"
       << "}\n"
       << "var _document=_epoch+'-'+Math.random().toString(36).slice(2);\n"
       << "var _safeArea=" << sa_buf << ";\n"
       << "function _sendRaw(obj){\n"
       << "  obj.document=_document; var s=JSON.stringify(obj);\n"
       << "  if(window._arkNativeBridge && typeof window._arkNativeBridge.postMessage==='function'){\n"
       << "    window._arkNativeBridge.postMessage(s); return true;\n"
       << "  }\n"
       << "  if(window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.arkNativeBridge){\n"
       << "    window.webkit.messageHandlers.arkNativeBridge.postMessage(s); return true;\n"
       << "  }\n"
       << "  return false;\n"
       << "}\n"
       << "function _applySafeArea(sa){\n"
       << "  if(!sa || !document.documentElement) return;\n"
       << "  var st=document.documentElement.style;\n"
       << "  st.setProperty('--ark-safe-top',(sa.top*100).toFixed(3)+'vh');\n"
       << "  st.setProperty('--ark-safe-bottom',(sa.bottom*100).toFixed(3)+'vh');\n"
       << "  st.setProperty('--ark-safe-left',(sa.left*100).toFixed(3)+'vw');\n"
       << "  st.setProperty('--ark-safe-right',(sa.right*100).toFixed(3)+'vw');\n"
       << "}\n"
       << "var api={\n"
       << "  __initialized:true,\n"
       << "  handle:" << handle << ",\n"
       << "  initialData:" << init_json << ",\n"
       << "  safeArea:_safeArea,\n"
       << "  invoke:function(method,payload){\n"
       << "    return new Promise(function(resolve,reject){\n"
       << "      var id=_seq++;\n"
       << "      var timer=setTimeout(function(){\n"
       << "        if(_pending[id]){ delete _pending[id]; reject(new Error('arkWeb.invoke timeout: '+method)); }\n"
       << "      }," << kInvokeTimeoutMs << ");\n"
       << "      _pending[id]={resolve:resolve,reject:reject,timer:timer};\n"
       << "      if(!_sendRaw({type:'invoke',id:id,method:String(method||''),payload:(payload===undefined?null:payload)})){\n"
       << "        clearTimeout(timer); delete _pending[id]; reject(new Error('Native WebView bridge unavailable'));\n"
       << "      }\n"
       << "    });\n"
       << "  },\n"
       << "  emit:function(event,payload){\n"
       << "    return _sendRaw({type:'emit',event:String(event||''),payload:(payload===undefined?null:payload)});\n"
       << "  },\n"
       << "  on:function(event,fn){\n"
       << "    if(typeof fn!=='function') return function(){};\n"
       << "    var k=String(event||'');\n"
       << "    if(!_listeners[k]) _listeners[k]=[];\n"
       << "    _listeners[k].push(fn);\n"
       << "    if(k==='ark:revealed' && _revealed){ setTimeout(function(){ try{ fn({}); }catch(e){} },0); }\n"
       << "    return function(){\n"
       << "      var arr=_listeners[k]; if(!arr) return;\n"
       << "      var idx=arr.indexOf(fn); if(idx>=0) arr.splice(idx,1);\n"
       << "    };\n"
       << "  },\n"
       << "  close:function(reason){\n"
       << "    return _sendRaw({type:'close',reason:String(reason||'user_close')});\n"
       << "  },\n"
       << "  ready:function(){\n"
       << "    if(_readySent) return true; _readySent=true;\n"
       << "    _applySafeArea(_safeArea);\n"
       << "    return _sendRaw({type:'ready'});\n"
       << "  }\n"
       << "};\n"
       << "window.__arkWebReceive=function(msg){\n"
       << "  if(!msg || typeof msg!=='object') return;\n"
       << "  if(msg.type==='reply'){\n"
       << "    if(msg.document!==_document) return;\n"
       << "    var p=_pending[msg.id]; if(!p) return;\n"
       << "    clearTimeout(p.timer); delete _pending[msg.id];\n"
       << "    if(msg.ok) p.resolve(msg.payload);\n"
       << "    else p.reject(new Error(typeof msg.error==='string'?msg.error:JSON.stringify(msg.error||'error')));\n"
       << "    return;\n"
       << "  }\n"
       << "  if(msg.type==='event'){\n"
       << "    if(msg.document && msg.document!==_document) return;\n"
       << "    if(msg.event==='ark:revealed') _revealed=true;\n"
       << "    if(msg.event==='ark:viewport_changed' && msg.payload && msg.payload.safe_area){\n"
       << "      _safeArea=msg.payload.safe_area; _applySafeArea(_safeArea);\n"
       << "    }\n"
       << "    var arr=_listeners[msg.event];\n"
       << "    if(arr){ arr.slice().forEach(function(fn){ try{ fn(msg.payload); }catch(e){} }); }\n"
       << "    var any=_listeners['*'];\n"
       << "    if(any){ any.slice().forEach(function(fn){ try{ fn(msg.event,msg.payload); }catch(e){} }); }\n"
       << "  }\n"
       << "};\n"
       << "_sendRaw({type:'document'});\n"
       << "window.arkWeb=Object.freeze(api);\n"
       << "try{ window.dispatchEvent(new Event('arkWebReady')); }catch(e){}\n"
       << "if(document.readyState==='loading'){\n"
       << "  document.addEventListener('DOMContentLoaded',function(){ _applySafeArea(_safeArea); api.ready(); });\n"
       << "}else{\n"
       << "  _applySafeArea(_safeArea); setTimeout(function(){ api.ready(); },0);\n"
       << "}\n"
       << "})();\n";
    return js.str();
}

WebViewOpenResult WebViewService::open(WebViewOpenSpec spec, WebViewCallbacks callbacks) {
    WebViewOpenResult result;
    if (!alive_->load(std::memory_order_acquire)) {
        result.error = "WebViewService is shutting down";
        return result;
    }
    if (!is_valid_mod_id_token(spec.owner_mod_id)) {
        result.error = "Invalid owner_mod_id";
        return result;
    }

    const auto token = core::current_owner();
    if (token && (!token->permits(ARK_CAP_PLATFORM_UI) || token->mod_id != spec.owner_mod_id || spec.requester || spec.host_rendered)) {
        result.error = "Invalid WebView owner";
        return result;
    }
    // A name supplied through the C ABI never conveys a trusted role.
    const bool privileged = core::is_manager() || (!token && spec.host_rendered);
    if (safe_mode_.load(std::memory_order_acquire) && !privileged) {
        result.error = "WebView is disabled for third-party mods in Safe Mode";
        return result;
    }
    if (in_gameplay_.load(std::memory_order_acquire) && !privileged && !spec.initially_hidden) {
        result.error = "WebView is disabled during active gameplay";
        return result;
    }

    if (spec.inline_html.empty() && spec.entry_path.empty()) {
        result.error = "Either entry_path or inline_html must be provided";
        return result;
    }
    if (spec.inline_html.size() > kMaxAssetBytes) {
        result.error = "inline_html exceeds asset size limit";
        return result;
    }
    if (!spec.initial_data_json.empty()) {
        if (spec.initial_data_json.size() > kMaxMessageBytes || !is_valid_json_or_empty(spec.initial_data_json)) {
            result.error = "Invalid or oversized initial_data_json";
            return result;
        }
    }

    std::string clean_entry = "index.html";
    if (!spec.entry_path.empty()) {
        if (!normalize_relative_asset_path(spec.entry_path, clean_entry)) {
            result.error = "Unsafe entry_path";
            return result;
        }
        if (is_blocked_asset_extension(clean_entry)) {
            result.error = "Blocked entry_path extension";
            return result;
        }
    }

    WebViewBackend backend_copy;
    uint64_t handle = 0;
    std::shared_ptr<ViewInstance> inst;
    {
        std::lock_guard lock(mutex_);
        backend_copy = backend_;
    }
    const auto safe_area = backend_copy.get_safe_area ? backend_copy.get_safe_area() : WebViewSafeAreaInsets{};
    {
        std::lock_guard lock(mutex_);
        if (!backend_.open) {
            result.error = "OS WebView backend is unavailable";
            return result;
        }
        const uint32_t limit = max_concurrent_.load(std::memory_order_acquire);
        if (views_.size() >= limit) {
            result.error = "Concurrent WebView limit reached";
            return result;
        }
        backend_copy = backend_;
        auto close_slot = main_thread_->reserve_completion();
        if (!close_slot) {
            result.error = "No capacity for WebView close notification";
            return result;
        }

        {
            core::OwnerScope scope(spec.requester ? spec.requester : token);
            const auto& owner = spec.requester ? spec.requester->mod_id : spec.owner_mod_id;
            // Detach the GL-side instance before the backend posts native close to
            // Android's main Handler or iOS's main dispatch queue.
            if (!ownership_.track(owner, [this](std::string_view id) { unregister_mod(id); },
                                  720, core::ResourceThread::MainGl)) {
                result.error = "WebView owner retired";
                return result;
            }
        }
        // Confine third-party mod_root_dir to <mods_root>/<owner_mod_id> and
        // mod_files_root to <mod_data_root>/<owner_mod_id>/files (fail-closed).
        std::string resolved_mod_root = !spec.mod_root_dir.empty()
                                            ? spec.mod_root_dir
                                            : (!mods_root_dir_.empty() ? (mods_root_dir_ + "/" + spec.owner_mod_id) : std::string{});
        std::string resolved_mod_files_root = spec.mod_files_root;
        if (!privileged && token) {
            if (!resolved_mod_root.empty()) {
                std::error_code ec;
                if (spec.untrusted_caller_paths && mods_root_dir_.empty()) {
                    result.error = "WebView mod_root_dir unavailable without configured mods root";
                    return result;
                }
                if (!mods_root_dir_.empty()) {
                    const fs::path base_canon = fs::weakly_canonical(
                        spec.untrusted_caller_paths
                            ? (core::path_from_utf8(mods_root_dir_) / core::path_from_utf8(spec.owner_mod_id))
                            : core::path_from_utf8(mods_root_dir_),
                        ec);
                    const fs::path cand_canon = fs::weakly_canonical(core::path_from_utf8(resolved_mod_root), ec);
                    if (ec || base_canon.empty() || !path_is_within_canonical(cand_canon, base_canon)) {
                        result.error = "WebView mod_root_dir escapes owning mod directory";
                        return result;
                    }
                }
            }
            if (spec.untrusted_caller_paths && !resolved_mod_files_root.empty()) {
                std::error_code ec;
                if (mod_data_root_dir_.empty()) {
                    result.error = "WebView mod_files_root unavailable without configured mod_data root";
                    return result;
                }
                const fs::path owner_files_canon = fs::weakly_canonical(
                    core::path_from_utf8(mod_data_root_dir_) / core::path_from_utf8(spec.owner_mod_id) / "files", ec);
                const fs::path cand_files = fs::weakly_canonical(core::path_from_utf8(resolved_mod_files_root), ec);
                if (ec || owner_files_canon.empty() || !path_is_within_canonical(cand_files, owner_files_canon)) {
                    result.error = "WebView mod_files_root escapes owning mod files directory";
                    return result;
                }
            }
        }

        const auto budget_owner = spec.requester ? spec.requester : token;
        bool budget_reserved = false;
        const size_t initial_vbytes = spec.inline_html.size();
        if (budget_owner) {
            if (budget_owner->budget().try_reserve(core::BudgetBucket::WebViewSessions, 1) != core::BudgetRejectCode::Ok) {
                result.error = "WebView session resource budget exceeded";
                return result;
            }
            if (initial_vbytes > 0 &&
                budget_owner->budget().try_reserve(core::BudgetBucket::WebViewVirtualBytes, initial_vbytes) != core::BudgetRejectCode::Ok) {
                budget_owner->budget().release(core::BudgetBucket::WebViewSessions, 1);
                result.error = "WebView virtual file resource budget exceeded";
                return result;
            }
            budget_reserved = true;
        }

        handle = next_webview_handle_seq();
        inst = std::make_shared<ViewInstance>();
        inst->handle = handle;
        inst->close_slot = std::move(close_slot);
        inst->requester = std::move(spec.requester);
        inst->owner_mod_id = spec.owner_mod_id;
        inst->mod_root_dir = std::move(resolved_mod_root);
        inst->mod_files_root = std::move(resolved_mod_files_root);
        inst->entry_path = clean_entry;
        inst->bootstrap_js = build_bootstrap_js(handle, spec.initial_data_json, safe_area);
        inst->mode = spec.mode;
        inst->transparent = spec.transparent || (spec.mode == WebViewMode::HybridScene);
        inst->visible = !spec.initially_hidden;
        inst->backdrop_dismiss = spec.backdrop_dismiss;
        inst->close_on_back = spec.close_on_back;
        inst->close_on_gameplay = spec.close_on_gameplay;
        inst->gameplay_exit_grace_ms = std::min<uint32_t>(spec.gameplay_exit_grace_ms, 1200u);
        inst->allow_vfs_assets = spec.allow_vfs_assets;
        inst->caller_has_vfs_cap = privileged || (spec.caller_has_vfs_cap && (!token || token->permits(ARK_CAP_VFS_OVERLAY)));
        inst->privileged = privileged;
        inst->push_scene = spec.push_scene;
        inst->host_scene_root = spec.host_scene_root;
        inst->bound_scene_root = spec.host_scene_root != kInvalidNodeHandle ? spec.host_scene_root : current_scene_root_;
        inst->bound_scene_generation = spec.scene_generation != 0 ? spec.scene_generation : current_scene_generation_;
        inst->persist_across_scenes = spec.persist_across_scenes;
        for (const auto& ev : spec.allowed_events) {
            if (!ev.empty() && ev.size() <= 128) inst->allowed_events.insert(ev);
        }
        for (const auto& m : spec.allowed_methods) {
            if (!m.empty() && m.size() <= 128) inst->allowed_methods.insert(m);
        }
        inst->virtual_bytes = initial_vbytes;
        inst->budget_reserved = budget_reserved;
        inst->dispatch_owner_key = "ark:webview#" + std::to_string(handle);
        inst->dismiss_host_scene = std::move(spec.dismiss_host_scene);
        inst->virtual_file_reader = std::move(spec.virtual_file_reader);
        inst->callbacks = std::move(callbacks);
        if (!spec.inline_html.empty()) {
            inst->virtual_files.insert_or_assign(
                clean_entry, VirtualFile{std::move(spec.inline_html), "text/html; charset=utf-8"});
        }
        views_.emplace(handle, inst);
        open_view_count_.store(views_.size(), std::memory_order_release);
    }

    WebViewBackendOpenRequest req;
    req.handle = handle;
    req.owner_mod_id = inst->owner_mod_id;
    req.entry_url = "ark-mod://" + inst->owner_mod_id + "/" + clean_entry;
    req.title = spec.title;
    req.bootstrap_js = inst->bootstrap_js;
    req.mode = inst->mode;
    req.width_ratio = std::clamp(spec.width_ratio, 0.20f, 1.0f);
    req.height_ratio = std::clamp(spec.height_ratio, 0.20f, 1.0f);
    req.transparent = inst->transparent;
    req.initially_hidden = spec.initially_hidden;
    req.backdrop_dismiss = inst->backdrop_dismiss;
    req.close_on_back = inst->close_on_back;

    std::string backend_err;
    if (!backend_copy.open(req, backend_err)) {
        bool release_budget = false;
        size_t release_vbytes = 0;
        core::OwnerToken budget_owner;
        {
            std::lock_guard lock(mutex_);
            views_.erase(handle);
            open_view_count_.store(views_.size(), std::memory_order_release);
            release_budget = std::exchange(inst->budget_reserved, false);
            release_vbytes = std::exchange(inst->virtual_bytes, 0);
            budget_owner = inst->requester ? inst->requester : inst->token;
        }
        if (release_budget && budget_owner) {
            if (auto* ledger = budget_owner->budget_if_allocated()) {
                ledger->release(core::BudgetBucket::WebViewSessions, 1);
                if (release_vbytes > 0) {
                    ledger->release(core::BudgetBucket::WebViewVirtualBytes, release_vbytes);
                }
            }
        }
        result.error = backend_err.empty() ? "Failed to open OS WebView" : std::move(backend_err);
        return result;
    }

    result.handle = handle;
    result.scene_root = inst->host_scene_root;
    notify_visible_count();
    return result;
}

bool WebViewService::accessible_locked(uint64_t handle) const {
    const auto it = views_.find(handle);
    if (it == views_.end()) return false;
    const auto& view = *it->second;
    if ((view.token && !view.token->active()) || (view.requester && !view.requester->active())) return false;
    const auto& token = core::current_owner();
    if (!token) return true;
    return token->permits(ARK_CAP_PLATFORM_UI) && (view.token == token ||
        (core::is_manager() && view.owner_mod_id != token->mod_id));
}

bool WebViewService::close(uint64_t handle, std::string_view reason) {
    if (!is_open(handle)) return false;
    return close_internal(handle, reason, true, true);
}

bool WebViewService::close_internal(uint64_t handle,
                                    std::string_view reason,
                                    bool notify_backend,
                                    bool dismiss_host_scene) {
    std::shared_ptr<ViewInstance> inst;
    WebViewBackend backend_copy;
    MainThreadDispatcher* mt_copy = nullptr;
    WebViewCallbacks retired_cbs;
    Invocations retired_invocations;
    std::unordered_map<uint64_t, WebViewCaptureCallback> retired_captures;
    bool release_budget = false;
    size_t release_vbytes = 0;
    core::OwnerToken budget_owner;
    {
        std::lock_guard lock(mutex_);
        const auto it = views_.find(handle);
        if (it == views_.end()) return false;
        inst = std::move(it->second);
        views_.erase(it);
        open_view_count_.store(views_.size(), std::memory_order_release);
        backend_copy = backend_;
        mt_copy = main_thread_;
        retired_invocations.swap(inst->invocations);
        retired_captures.swap(inst->pending_captures);
        retired_cbs = std::exchange(inst->callbacks, {});
        release_budget = std::exchange(inst->budget_reserved, false);
        release_vbytes = std::exchange(inst->virtual_bytes, 0);
        budget_owner = inst->requester ? inst->requester : inst->token;
    }

    if (mt_copy && !inst->dispatch_owner_key.empty()) {
        mt_copy->cancel_for_owner(inst->dispatch_owner_key);
    }
    if (release_budget && budget_owner) {
        if (auto* ledger = budget_owner->budget_if_allocated()) {
            ledger->release(core::BudgetBucket::WebViewSessions, 1);
            if (release_vbytes > 0) {
                ledger->release(core::BudgetBucket::WebViewVirtualBytes, release_vbytes);
            }
        }
    }
    invalidate(std::move(retired_invocations));
    if (notify_backend && backend_copy.close) {
        backend_copy.close(handle);
    }
    if (dismiss_host_scene && inst->host_scene_root != kInvalidNodeHandle && inst->dismiss_host_scene) {
        const ArkNodeHandle root = inst->host_scene_root;
        inst->host_scene_root = kInvalidNodeHandle;
        inst->dismiss_host_scene(root, inst->push_scene);
    }
    notify_visible_count();
    if (!retired_captures.empty() && (!inst->token || inst->token->active())) {
        core::OwnerScope scope(inst->token);
        if (scope.entered()) {
            for (auto& [_, cb] : retired_captures) {
                if (cb) cb(false, "webview_closed", 0, 0);
            }
        }
    }
    if (retired_cbs.on_close && (!inst->token || inst->token->active())) {
        core::OwnerScope scope(inst->token);
        if (scope.entered()) retired_cbs.on_close(handle, std::string(reason));
    }
    return true;
}

// Bounded replay window for page-local sequence numbers. A repeated invoke
// must never run an extension twice, even if its first reply was synchronous.
bool WebViewService::ViewInstance::remember(uint64_t page_id) {
    if (page_id > newest_id) {
        seen <<= static_cast<size_t>(page_id - newest_id);
        newest_id = page_id;
    }
    const auto age = newest_id - page_id;
    if (age >= seen.size() || seen.test(static_cast<size_t>(age))) return false;
    seen.set(static_cast<size_t>(age));
    return true;
}

void WebViewService::invalidate(Invocations requests) {
    for (auto& [_, call] : requests) {
        call.request.finish(RequestPhase::Unconfirmed, "WebView document retired");
    }
}

bool WebViewService::post_message(uint64_t handle,
                                  std::string_view event_name,
                                  std::string_view payload_json,
                                  std::string* out_error) {
    if (event_name.empty() || event_name.size() > 128) {
        if (out_error) *out_error = "Invalid event_name";
        return false;
    }
    const std::string_view effective_payload = payload_json.empty() ? std::string_view("null") : payload_json;
    if (effective_payload.size() > kMaxMessageBytes || !is_valid_json_or_empty(effective_payload)) {
        if (out_error) *out_error = "Invalid or oversized JSON payload";
        return false;
    }

    WebViewBackend backend_copy;
    std::string document;
    {
        std::lock_guard lock(mutex_);
        if (!accessible_locked(handle)) {
            if (out_error) *out_error = "WebView handle is not open";
            return false;
        }
        document = views_.at(handle)->document;
        backend_copy = backend_;
    }
    if (!backend_copy.eval_js) {
        if (out_error) *out_error = "WebView backend eval_js unavailable";
        return false;
    }

    std::string js;
    js.reserve(effective_payload.size() + event_name.size() + document.size() + 128);
    js += "window.__arkWebReceive && window.__arkWebReceive({type:'event',event:";
    js += json_quote(event_name);
    js += ",payload:";
    js.append(effective_payload);
    if (!document.empty()) {
        js += ",document:";
        js += json_quote(document);
    }
    js += "});";
    backend_copy.eval_js(handle, js);
    return true;
}

bool WebViewService::reply(uint64_t handle,
                           uint64_t req_id,
                           bool ok,
                           std::string_view payload_or_error_json,
                           std::string* out_error) {
    if (req_id == 0) {
        if (out_error) *out_error = "Invalid req_id";
        return false;
    }
    const std::string_view raw = payload_or_error_json.empty() ? std::string_view("null") : payload_or_error_json;
    if (raw.size() > kMaxMessageBytes) {
        if (out_error) *out_error = "Reply payload exceeds size limit";
        return false;
    }

    WebViewBackend backend_copy;
    uint64_t page_id = 0;
    std::string document;
    {
        std::lock_guard lock(mutex_);
        if (!accessible_locked(handle)) {
            if (out_error) *out_error = "WebView handle is not open";
            return false;
        }
        auto& inst = *views_.at(handle);
        auto it = inst.invocations.find(req_id);
        if (it == inst.invocations.end() || !backend_.eval_js) {
            if (out_error) *out_error = "WebView invocation unavailable";
            return false;
        }
        // The reply acknowledges a handler result. The OS may still drop
        // evaluated JavaScript if this document has gone away.
        const auto phase = ok ? RequestPhase::Succeeded : RequestPhase::Failed;
        const auto& request = it->second.request;
        if (!request.finish(phase, ok ? "" : "handler rejected", it->second.page_id) || request.phase() != phase) {
            if (out_error) *out_error = "WebView invocation expired";
            inst.invocations.erase(it);
            return false;
        }
        page_id = it->second.page_id;
        inst.invocations.erase(it);
        document = inst.document;
        backend_copy = backend_;
    }

    std::string js;
    js.reserve(raw.size() + 128);
    js += "window.__arkWebReceive && window.__arkWebReceive({type:'reply',id:";
    js += std::to_string(page_id);
    js += ok ? ",ok:true,payload:" : ",ok:false,error:";
    if (is_valid_json_or_empty(raw)) {
        js.append(raw);
    } else {
        js += json_quote(raw);
    }
    if (!document.empty()) js += ",document:" + json_quote(document);
    js += "});";
    backend_copy.eval_js(handle, js);
    return true;
}

bool WebViewService::set_visible(uint64_t handle, bool visible) {
    WebViewBackend backend_copy;
    {
        std::lock_guard lock(mutex_);
        const auto it = views_.find(handle);
        if (!accessible_locked(handle)) return false;
        if (visible && in_gameplay_.load(std::memory_order_acquire) && !it->second->privileged) {
            return false;
        }
        it->second->visible = visible;
        backend_copy = backend_;
    }
    if (backend_copy.set_visible) {
        backend_copy.set_visible(handle, visible);
    }
    notify_visible_count();
    return true;
}

bool WebViewService::reload(uint64_t handle) {
    WebViewBackend backend_copy;
    Invocations retired;
    std::unordered_map<uint64_t, WebViewCaptureCallback> retired_captures;
    core::OwnerToken owner_token;
    {
        std::lock_guard lock(mutex_);
        if (!accessible_locked(handle) || !backend_.reload) return false;
        auto& view = *views_.at(handle);
        retired.swap(view.invocations);
        retired_captures.swap(view.pending_captures);
        owner_token = view.token;
        ++view.revision;
        if (!view.document.empty()) {
            view.retired_document = std::exchange(view.document, {});
        }
        view.newest_id = 0;
        view.seen.reset();
        view.ready_fired = false;
        backend_copy = backend_;
    }
    invalidate(std::move(retired));
    if (!retired_captures.empty() && (!owner_token || owner_token->active())) {
        core::OwnerScope scope(owner_token);
        if (scope.entered()) {
            for (auto& [_, cb] : retired_captures) {
                if (cb) cb(false, "webview_reloaded", 0, 0);
            }
        }
    }
    backend_copy.reload(handle);
    return true;
}

bool WebViewService::is_open(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    return accessible_locked(handle);
}

std::string WebViewService::owner_of(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    const auto it = views_.find(handle);
    return !accessible_locked(handle) ? std::string{} : it->second->owner_mod_id;
}

size_t WebViewService::close_all_for_mod(std::string_view owner_mod_id, std::string_view reason) {
    std::vector<uint64_t> handles;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [h, inst] : views_) {
            const auto& caller = core::current_owner();
            if ((inst->owner_mod_id == owner_mod_id && inst->token == caller) ||
                (caller && inst->requester == caller && caller->mod_id == owner_mod_id)) {
                handles.push_back(h);
            }
        }
    }
    size_t closed = 0;
    for (uint64_t h : handles) {
        if (close_internal(h, reason, true, true)) ++closed;
    }
    return closed;
}

bool WebViewService::mount_virtual_file(uint64_t handle,
                                        std::string_view rel_path,
                                        std::string content,
                                        std::string_view mime_type) {
    if (content.size() > kMaxAssetBytes) return false;
    std::string clean;
    if (!normalize_relative_asset_path(rel_path, clean)) return false;
    if (is_blocked_asset_extension(clean)) return false;

    std::lock_guard lock(mutex_);
    const auto it = views_.find(handle);
    if (!accessible_locked(handle)) return false;
    auto& view = *it->second;
    const size_t new_size = content.size();
    size_t old_size = 0;
    if (const auto prev = view.virtual_files.find(clean); prev != view.virtual_files.end()) {
        old_size = prev->second.content.size();
    }
    if (view.budget_reserved) {
        const auto& budget_owner = view.requester ? view.requester : view.token;
        if (budget_owner) {
            if (new_size > old_size) {
                if (budget_owner->budget().try_reserve(core::BudgetBucket::WebViewVirtualBytes,
                                                       new_size - old_size) != core::BudgetRejectCode::Ok) {
                    return false;
                }
            } else if (old_size > new_size) {
                if (auto* ledger = budget_owner->budget_if_allocated()) {
                    ledger->release(core::BudgetBucket::WebViewVirtualBytes, old_size - new_size);
                }
            }
        }
    }
    view.virtual_bytes = view.virtual_bytes - old_size + new_size;
    std::string mime = mime_type.empty() ? mime_type_for_path(clean) : std::string(mime_type);
    view.virtual_files.insert_or_assign(clean, VirtualFile{std::move(content), std::move(mime)});
    return true;
}

void WebViewService::delete_snapshot_path_unlocked(const WebViewBackend& backend, const std::string& path) const {
    if (path.empty()) return;
    if (backend.delete_snapshot_file) {
        backend.delete_snapshot_file(path);
        return;
    }
    std::error_code ec;
    fs::remove(core::path_from_utf8(path), ec);
}

void WebViewService::cleanup_snapshots_for_mod(std::string_view owner_mod_id) {
    std::vector<std::string> to_delete;
    WebViewBackend backend_copy;
    const auto& caller = core::current_owner();
    {
        std::lock_guard lock(mutex_);
        backend_copy = backend_;
        for (auto it = tracked_snapshots_.begin(); it != tracked_snapshots_.end();) {
            const bool owner_match = it->second.owner_mod_id == owner_mod_id &&
                                     (!caller || it->second.token == caller || core::is_manager());
            if (owner_match) {
                to_delete.push_back(it->first);
                it = tracked_snapshots_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const auto& path : to_delete) {
        delete_snapshot_path_unlocked(backend_copy, path);
    }
}

bool WebViewService::capture_snapshot(uint64_t handle,
                                      const WebViewCaptureOptions& opts,
                                      WebViewCaptureCallback on_complete,
                                      std::string* out_error) {
    if (!alive_->load(std::memory_order_acquire)) {
        if (out_error) *out_error = "WebViewService is shutting down";
        return false;
    }
    if (!on_complete) {
        if (out_error) *out_error = "Capture callback is required";
        return false;
    }

    WebViewCaptureOptions clean_opts = opts;
    const std::string fmt = ascii_lower(clean_opts.format);
    clean_opts.format = (fmt == "png") ? "png" : "jpg";
    clean_opts.quality = std::clamp(clean_opts.quality, 1, 100);
    clean_opts.scale = std::clamp(clean_opts.scale, 0.25f, 1.0f);

    WebViewBackend backend_copy;
    uint64_t req_id = 0;
    {
        std::lock_guard lock(mutex_);
        if (!accessible_locked(handle)) {
            if (out_error) *out_error = "WebView handle is not open";
            return false;
        }
        if (!backend_.capture_snapshot) {
            if (out_error) *out_error = "WebView snapshot capture unavailable on this backend";
            return false;
        }
        auto& view = *views_.at(handle);
        if (view.pending_captures.size() >= 8u) {
            if (out_error) *out_error = "Too many concurrent WebView captures";
            return false;
        }
        req_id = next_capture_req_id_++;
        view.pending_captures.emplace(req_id, std::move(on_complete));
        backend_copy = backend_;
    }

    std::string backend_err;
    if (!backend_copy.capture_snapshot(handle, req_id, clean_opts, backend_err)) {
        {
            std::lock_guard lock(mutex_);
            if (const auto it = views_.find(handle); it != views_.end()) {
                it->second->pending_captures.erase(req_id);
            }
        }
        if (out_error) *out_error = backend_err.empty() ? "Failed to initiate WebView snapshot capture" : backend_err;
        return false;
    }
    return true;
}

bool WebViewService::release_snapshot(std::string_view snapshot_path) {
    if (snapshot_path.empty()) return false;
    std::string target(snapshot_path);
    WebViewBackend backend_copy;
    {
        std::lock_guard lock(mutex_);
        const auto it = tracked_snapshots_.find(target);
        if (it == tracked_snapshots_.end()) return false;
        const auto& caller = core::current_owner();
        if (caller) {
            const bool owner_match =
                (it->second.token == caller) ||
                (!it->second.owner_mod_id.empty() && it->second.owner_mod_id == caller->mod_id) ||
                core::is_manager();
            if (!owner_match) return false;
        }
        backend_copy = backend_;
        tracked_snapshots_.erase(it);
    }
    delete_snapshot_path_unlocked(backend_copy, target);
    return true;
}

void WebViewService::post_snapshot_captured(uint64_t handle,
                                            uint64_t req_id,
                                            bool ok,
                                            std::string path_or_error,
                                            int32_t width,
                                            int32_t height) {
    WebViewBackend initial_backend;
    {
        std::lock_guard lock(mutex_);
        initial_backend = backend_;
    }
    if (!alive_->load(std::memory_order_acquire)) {
        if (ok && !path_or_error.empty()) {
            delete_snapshot_path_unlocked(initial_backend, path_or_error);
        }
        return;
    }

    struct SnapshotFileGuard {
        std::function<void(const std::string&)> deleter;
        std::string path;
        bool armed = false;
        void disarm() noexcept { armed = false; }
        ~SnapshotFileGuard() {
            if (!armed || path.empty()) return;
            if (deleter) {
                deleter(path);
            } else {
                std::error_code ec;
                fs::remove(core::path_from_utf8(path), ec);
            }
        }
    };

    auto guard = std::make_shared<SnapshotFileGuard>();
    if (ok && !path_or_error.empty()) {
        guard->deleter = initial_backend.delete_snapshot_file;
        guard->path = path_or_error;
        guard->armed = true;
    }
    auto payload = std::make_shared<std::string>(std::move(path_or_error));
    (void)run_on_main(handle, [this, handle, req_id, ok, payload, guard, width, height]() {
        WebViewCaptureCallback cb;
        std::vector<std::string> evicted_paths;
        WebViewBackend backend_copy;
        {
            std::lock_guard lock(mutex_);
            backend_copy = backend_;
            const auto it = views_.find(handle);
            if (it != views_.end()) {
                auto& view = *it->second;
                if (const auto cit = view.pending_captures.find(req_id); cit != view.pending_captures.end()) {
                    cb = std::move(cit->second);
                    view.pending_captures.erase(cit);
                    if (ok && !payload->empty()) {
                        guard->disarm();
                        TrackedSnapshot entry;
                        entry.owner_mod_id = view.owner_mod_id;
                        entry.token = view.token;
                        entry.handle = handle;
                        entry.seq = next_snapshot_seq_++;
                        tracked_snapshots_.insert_or_assign(*payload, std::move(entry));

                        // Keep per-mod snapshot cache bounded (max 16 active files per mod).
                        constexpr size_t kMaxSnapshotsPerMod = 16u;
                        while (true) {
                            size_t count = 0;
                            auto oldest_it = tracked_snapshots_.end();
                            for (auto sit = tracked_snapshots_.begin(); sit != tracked_snapshots_.end(); ++sit) {
                                if (sit->second.owner_mod_id == view.owner_mod_id) {
                                    ++count;
                                    if (oldest_it == tracked_snapshots_.end() ||
                                        sit->second.seq < oldest_it->second.seq) {
                                        oldest_it = sit;
                                    }
                                }
                            }
                            if (count <= kMaxSnapshotsPerMod || oldest_it == tracked_snapshots_.end() ||
                                oldest_it->first == *payload) {
                                break;
                            }
                            evicted_paths.push_back(oldest_it->first);
                            tracked_snapshots_.erase(oldest_it);
                        }
                    }
                }
            }
        }
        for (const auto& old_path : evicted_paths) {
            delete_snapshot_path_unlocked(backend_copy, old_path);
        }
        if (cb) {
            cb(ok, *payload, width, height);
        }
    });
}

void WebViewService::on_scene_enter(std::string_view, bool active_game, ArkNodeHandle root,
                                    bool chart_ready, uint64_t generation) {
    if (!active_game) {
        std::vector<uint64_t> stale_scene_views;
        {
            std::lock_guard lock(mutex_);
            current_scene_root_ = root;
            if (generation != 0) current_scene_generation_ = generation;
            for (auto& [h, inst] : views_) {
                if (inst->host_scene_root != kInvalidNodeHandle && inst->host_scene_root == root) {
                    if (generation != 0) inst->bound_scene_generation = generation;
                    continue;
                }
                if (inst->persist_across_scenes) continue;
                if (generation != 0 && inst->bound_scene_generation != 0 &&
                    inst->bound_scene_generation != generation) {
                    stale_scene_views.push_back(h);
                }
            }
        }
        for (uint64_t h : stale_scene_views) {
            (void)close_internal(h, "scene_changed", true, true);
        }
        return;
    }
    in_gameplay_.store(true, std::memory_order_release);
    std::vector<uint64_t> to_close;
    std::vector<std::pair<uint64_t, uint32_t>> to_grace;
    std::vector<uint64_t> to_pause;
    WebViewBackend backend_copy;
    const int64_t now_ms = steady_now_ms();
    {
        std::lock_guard lock(mutex_);
        const bool changed = gameplay_root_ != root || gameplay_generation_ != generation;
        current_scene_root_ = root;
        if (generation != 0) current_scene_generation_ = generation;
        gameplay_root_ = root;
        gameplay_generation_ = generation;
        backend_copy = backend_;
        for (auto& [h, inst] : views_) {
            if (inst->close_on_gameplay) {
                if (inst->gameplay_exit_grace_ms > 0) {
                    if (changed || !inst->gameplay_grace_armed) {
                        inst->gameplay_grace_armed = true;
                        inst->waiting_gameplay_ready = !chart_ready;
                        inst->gameplay_grace_deadline_ms = now_ms + (chart_ready ? inst->gameplay_exit_grace_ms : 7500);
                        if (chart_ready) to_grace.emplace_back(h, inst->gameplay_exit_grace_ms);
                    }
                } else {
                    to_close.push_back(h);
                }
            } else if (!inst->paused_for_gameplay) {
                inst->paused_for_gameplay = true;
                to_pause.push_back(h);
            }
        }
    }
    for (uint64_t h : to_close) {
        (void)close_internal(h, "gameplay_entered", true, true);
    }
    for (const auto& [h, grace_ms] : to_grace) {
        const std::string payload = "{\"grace_ms\":" + std::to_string(grace_ms) + "}";
        (void)post_message(h, "ark:gameplay_enter", payload);
    }
    for (uint64_t h : to_pause) {
        if (backend_copy.set_visible) backend_copy.set_visible(h, false);
        if (backend_copy.set_paused) backend_copy.set_paused(h, true);
    }
    if (!to_pause.empty()) notify_visible_count();
}

void WebViewService::on_gameplay_ready(ArkNodeHandle root, uint64_t generation) {
    std::vector<std::pair<uint64_t, uint32_t>> to_emit;
    const int64_t now_ms = steady_now_ms();
    {
        std::lock_guard lock(mutex_);
        if (!root || root != gameplay_root_ || generation != gameplay_generation_) return;
        for (auto& [h, inst] : views_) {
            if (!std::exchange(inst->waiting_gameplay_ready, false)) continue;
            inst->gameplay_grace_deadline_ms = now_ms + inst->gameplay_exit_grace_ms;
            to_emit.emplace_back(h, inst->gameplay_exit_grace_ms);
        }
    }
    for (const auto& [h, grace_ms] : to_emit) {
        const std::string payload = "{\"grace_ms\":" + std::to_string(grace_ms) + "}";
        (void)post_message(h, "ark:gameplay_enter", payload);
    }
}

void WebViewService::set_focus_listener(std::function<void(const WebFocusEvent&)> listener) {
    std::lock_guard lock(mutex_);
    focus_listener_ = std::move(listener);
}

WebFocusEvent WebViewService::focus_state_locked() const {
    WebFocusEvent out;
    std::string owner;
    bool single_curtain_owner = true;
    for (const auto& [_, inst] : views_) {
        if (!inst || !inst->visible || inst->paused_for_gameplay) continue;
        ++out.visible;
        // Only a mod's own close_on_gameplay curtain (never a host-rendered settings sheet or
        // multi-mod stack) may keep launch interactivity open for that same owning mod.
        if (!inst->close_on_gameplay || inst->requester || inst->owner_mod_id.empty()) {
            single_curtain_owner = false;
        } else if (owner.empty()) {
            owner = inst->owner_mod_id;
        } else if (owner != inst->owner_mod_id) {
            single_curtain_owner = false;
        }
    }
    if (out.visible > 0 && single_curtain_owner) {
        out.exclusive_gameplay_curtain_owner = std::move(owner);
    }
    return out;
}

WebFocusEvent WebViewService::focus_state() const {
    std::lock_guard lock(mutex_);
    return focus_state_locked();
}

void WebViewService::notify_visible_count() {
    std::function<void(const WebFocusEvent&)> listener;
    WebFocusEvent focus;
    {
        std::lock_guard lock(mutex_);
        listener = focus_listener_;
        focus = focus_state_locked();
    }
    if (listener) listener(focus);
}

uint32_t WebViewService::on_frame() {
    if (open_view_count_.load(std::memory_order_acquire) == 0u) return 0u;
    std::vector<std::pair<uint64_t, bool>> expired;
    uint32_t visible = 0;
    const int64_t now_ms = steady_now_ms();
    {
        std::lock_guard lock(mutex_);
        for (auto& [h, inst] : views_) {
            std::erase_if(inst->invocations, [](const auto& entry) { return entry.second.request.terminal(); });
            if (inst->visible && !inst->paused_for_gameplay) ++visible;
            if (inst->gameplay_grace_armed && now_ms >= inst->gameplay_grace_deadline_ms)
                expired.emplace_back(h, inst->waiting_gameplay_ready);
        }
    }
    for (auto [h, waiting] : expired)
        (void)close_internal(h, waiting ? "gameplay_unconfirmed" : "gameplay_entered", true, true);
    return visible;
}

void WebViewService::on_scene_exit(std::string_view /*scene_name*/, bool active_game,
                                   ArkNodeHandle root, uint64_t generation) {
    {
        std::vector<std::pair<uint64_t, bool>> to_resume;
        WebViewBackend backend_copy;
        bool cleared_gameplay = false;
        {
            std::lock_guard lock(mutex_);
            const bool matches_tracked_game =
                gameplay_root_ != 0 && root != kInvalidNodeHandle && gameplay_root_ == root;
            if (active_game && gameplay_root_ != root) return;
            if (active_game || matches_tracked_game) {
                gameplay_root_ = 0;
                gameplay_generation_ = 0;
                in_gameplay_.store(false, std::memory_order_release);
                cleared_gameplay = true;
                backend_copy = backend_;
                for (auto& [h, inst] : views_) {
                    inst->gameplay_grace_armed = inst->waiting_gameplay_ready = false;
                    if (inst->paused_for_gameplay) {
                        inst->paused_for_gameplay = false;
                        to_resume.emplace_back(h, inst->visible);
                    }
                }
            }
        }
        if (cleared_gameplay) {
            for (const auto& [h, was_visible] : to_resume) {
                if (backend_copy.set_paused) backend_copy.set_paused(h, false);
                if (was_visible && backend_copy.set_visible) backend_copy.set_visible(h, true);
            }
            if (!to_resume.empty()) notify_visible_count();
        }
    }

    if (root != kInvalidNodeHandle || generation != 0) {
        std::vector<std::pair<uint64_t, bool>> bound_views;
        {
            std::lock_guard lock(mutex_);
            if (root != kInvalidNodeHandle && current_scene_root_ == root) {
                current_scene_root_ = kInvalidNodeHandle;
            }
            if (generation != 0 && current_scene_generation_ == generation) {
                current_scene_generation_ = 0;
            }
            for (const auto& [h, inst] : views_) {
                const bool host_match = (root != kInvalidNodeHandle && inst->host_scene_root == root);
                // When a close_on_gameplay curtain has already entered its GameScene handoff grace
                // window, let on_gameplay_ready / grace deadline dismiss it instead of tearing down
                // early when the outgoing MainMenuScene / SongSelectScene finishes onExit.
                if (!host_match && inst->gameplay_grace_armed) {
                    continue;
                }
                // Views explicitly bound to a host custom scene root only tear down when that host
                // scene exits — never when an outgoing scene finishes onExit mid-TransitionShutter.
                if (inst->host_scene_root != kInvalidNodeHandle && !host_match) {
                    continue;
                }
                const bool gen_match = (!inst->persist_across_scenes && generation != 0 &&
                                        inst->bound_scene_generation != 0 && inst->bound_scene_generation == generation);
                const bool root_match = (!inst->persist_across_scenes && root != kInvalidNodeHandle &&
                                         inst->bound_scene_root == root && inst->bound_scene_generation != 0);
                if (host_match || gen_match || root_match) {
                    bound_views.emplace_back(h, !host_match);
                }
            }
        }
        for (const auto& [h, dismiss_host] : bound_views) {
            (void)close_internal(h, "scene_exited", true, dismiss_host);
        }
    }
}

void WebViewService::on_viewport_changed(const FrameGeometrySnapshot& snap) {
    if (!alive_->load(std::memory_order_acquire)) return;
    std::vector<uint64_t> active_handles;
    {
        std::lock_guard lock(mutex_);
        active_handles.reserve(views_.size());
        for (const auto& [h, _] : views_) active_handles.push_back(h);
    }
    if (active_handles.empty()) return;
    const float vw = snap.visible_width > 1.0f ? snap.visible_width : 1280.0f;
    const float vh = snap.visible_height > 1.0f ? snap.visible_height : 720.0f;
    char buf[512]{};
    std::snprintf(
        buf, sizeof(buf),
        "{\"frame_id\":%llu,\"scene_generation\":%llu,\"viewport_generation\":%llu,\"geometry_revision\":%llu,"
        "\"surface_width\":%.2f,\"surface_height\":%.2f,\"design_width\":%.2f,\"design_height\":%.2f,"
        "\"pixel_ratio\":%.4f,\"safe_area\":{\"top\":%.5f,\"bottom\":%.5f,\"left\":%.5f,\"right\":%.5f}}",
        static_cast<unsigned long long>(snap.frame_id),
        static_cast<unsigned long long>(snap.scene_generation),
        static_cast<unsigned long long>(snap.viewport_generation),
        static_cast<unsigned long long>(snap.geometry_revision),
        static_cast<double>(snap.surface_width), static_cast<double>(snap.surface_height),
        static_cast<double>(snap.design_width), static_cast<double>(snap.design_height),
        static_cast<double>(snap.pixel_ratio),
        static_cast<double>(std::clamp(snap.safe_top / vh, 0.0f, 0.45f)),
        static_cast<double>(std::clamp(snap.safe_bottom / vh, 0.0f, 0.45f)),
        static_cast<double>(std::clamp(snap.safe_left / vw, 0.0f, 0.45f)),
        static_cast<double>(std::clamp(snap.safe_right / vw, 0.0f, 0.45f)));
    for (uint64_t h : active_handles) {
        (void)post_message(h, "ark:viewport_changed", buf);
    }
}

void WebViewService::unregister_mod(std::string_view owner_mod_id) {
    (void)close_all_for_mod(owner_mod_id, "mod_unloaded");
    cleanup_snapshots_for_mod(owner_mod_id);
}

WebViewAssetResponse WebViewService::resolve_asset(uint64_t handle, std::string_view raw_url) const {
    std::string req_mod_id;
    std::string rel_path;
    if (!parse_virtual_url(raw_url, req_mod_id, rel_path)) {
        return make_error_response(403, "Blocked non-local or malformed WebView URL");
    }

    std::shared_ptr<ViewInstance> inst;
    core::IVfsFacet* vfs_copy = nullptr;
    std::function<bool(std::string_view, std::string&)> bundle_reader;
    {
        std::lock_guard lock(mutex_);
        const auto it = views_.find(handle);
        if (it == views_.end() || !accessible_locked(handle)) {
            return make_error_response(404, "WebView handle not found");
        }
        inst = it->second;
        vfs_copy = vfs_;
        bundle_reader = backend_.read_host_bundle_asset;
    }

    core::OwnerScope scope(inst->token);
    if (inst->token && !inst->token->permits(ARK_CAP_PLATFORM_UI)) return make_error_response(404, "WebView owner retired");
    if (req_mod_id != inst->owner_mod_id) {
        // Android virtual host uses `https://ark-mod.invalid/<mod_id>/...`, so a mod page using
        // root-relative `/_ark/vfs/...` or `/_data/...` resolves to `https://ark-mod.invalid/_ark/...`.
        // Safely scope those reserved virtual mount prefixes back to the owning WebView instance.
        const std::string lower_url = ascii_lower(raw_url);
        if (lower_url.starts_with("https://ark-mod.invalid/") &&
            (req_mod_id == "_ark" || req_mod_id == "_data")) {
            rel_path = req_mod_id + "/" + rel_path;
            req_mod_id = inst->owner_mod_id;
        } else {
            return make_error_response(403, "Cross-mod asset request denied");
        }
    }

    const auto maybe_inject_bootstrap = [&](WebViewAssetResponse& resp) {
        if (resp.status_code == 200 && rel_path == inst->entry_path &&
            !inst->bootstrap_js.empty() && resp.mime_type.starts_with("text/html")) {
            resp.body = inject_bootstrap_into_html(std::move(resp.body), inst->bootstrap_js);
        }
    };

    /* 1. In-memory mounted virtual files (inline HTML, built-in settings UI, dynamic buffers) */
    {
        std::lock_guard lock(mutex_);
        const auto vit = inst->virtual_files.find(rel_path);
        if (vit != inst->virtual_files.end()) {
            WebViewAssetResponse ok;
            ok.status_code = 200;
            ok.mime_type = vit->second.mime_type.empty() ? mime_type_for_path(rel_path) : vit->second.mime_type;
            ok.csp_header = strict_csp_header();
            ok.body = vit->second.content;
            maybe_inject_bootstrap(ok);
            return ok;
        }
    }

    /* 2. Controlled read-only VFS / game media route: /_ark/vfs/<rel> */
    constexpr std::string_view kVfsPrefix = "_ark/vfs/";
    if (rel_path.starts_with(kVfsPrefix)) {
        if (!inst->allow_vfs_assets || !inst->caller_has_vfs_cap ||
            (inst->token && !core::is_manager() && !inst->token->permits(ARK_CAP_VFS_OVERLAY))) {
            return make_error_response(403, "VFS media route not authorized for this WebView");
        }
        const std::string_view vfs_rel = std::string_view(rel_path).substr(kVfsPrefix.size());
        std::string clean_vfs;
        if (!normalize_relative_asset_path(vfs_rel, clean_vfs) || !is_allowed_vfs_media_extension(clean_vfs)) {
            return make_error_response(403, "VFS asset extension blocked (media whitelist only)");
        }

        std::string bytes;
        if (vfs_copy) {
            if (const auto resolved = vfs_copy->vfs().resolve(clean_vfs);
                resolved && !resolved->is_virtual_alias && !resolved->host_path.empty()) {
                std::error_code ec;
                const fs::path hp = core::path_from_utf8(resolved->host_path);
                const auto sz = fs::file_size(hp, ec);
                if (!ec && fs::is_regular_file(hp, ec) && sz <= kMaxVfsMediaBytes) {
                    std::ifstream ifs(hp, std::ios::binary);
                    if (ifs) {
                        bytes.resize(static_cast<size_t>(sz));
                        if (sz == 0 || ifs.read(bytes.data(), static_cast<std::streamsize>(sz))) {
                            WebViewAssetResponse ok;
                            ok.status_code = 200;
                            ok.mime_type = mime_type_for_path(clean_vfs);
                            ok.csp_header = strict_csp_header();
                            ok.body = std::move(bytes);
                            return ok;
                        }
                    }
                }
            }
        }
        if (bundle_reader && bundle_reader(clean_vfs, bytes) && bytes.size() <= kMaxVfsMediaBytes) {
            WebViewAssetResponse ok;
            ok.status_code = 200;
            ok.mime_type = mime_type_for_path(clean_vfs);
            ok.csp_header = strict_csp_header();
            ok.body = std::move(bytes);
            return ok;
        }
        return make_error_response(404, "VFS media asset not found");
    }

    if (is_blocked_asset_extension(rel_path)) {
        return make_error_response(403, "Blocked executable or script extension");
    }

    /* 3. Mod private storage read-only route: /_data/<rel> */
    constexpr std::string_view kDataPrefix = "_data/";
    if (rel_path.starts_with(kDataPrefix)) {
        const std::string_view data_rel = std::string_view(rel_path).substr(kDataPrefix.size());
        std::string bytes;
        std::string err;
        if (read_confined_file(inst->mod_files_root, data_rel, kMaxAssetBytes, bytes, err)) {
            WebViewAssetResponse ok;
            ok.status_code = 200;
            ok.mime_type = mime_type_for_path(data_rel);
            ok.csp_header = strict_csp_header();
            ok.body = std::move(bytes);
            return ok;
        }
        return make_error_response(err.find("escapes") != std::string::npos ? 403 : 404, err);
    }

    /* 4. Embedded virtual file reader (e.g. built-in ark.mod_manager bundle) */
    if (inst->virtual_file_reader) {
        std::string bytes;
        const bool found = inst->virtual_file_reader(rel_path, bytes);
        if (!is_open(handle)) return make_error_response(404, "WebView closed during read");
        if (found && bytes.size() <= kMaxAssetBytes) {
            WebViewAssetResponse ok;
            ok.status_code = 200;
            ok.mime_type = mime_type_for_path(rel_path);
            ok.csp_header = strict_csp_header();
            ok.body = std::move(bytes);
            maybe_inject_bootstrap(ok);
            return ok;
        }
    }

    /* 5. Owning Mod install directory (strict canonical containment) */
    std::string bytes;
    std::string err;
    if (read_confined_file(inst->mod_root_dir, rel_path, kMaxAssetBytes, bytes, err)) {
        WebViewAssetResponse ok;
        ok.status_code = 200;
        ok.mime_type = mime_type_for_path(rel_path);
        ok.csp_header = strict_csp_header();
        ok.body = std::move(bytes);
        maybe_inject_bootstrap(ok);
        return ok;
    }
    return make_error_response(err.find("escapes") != std::string::npos ? 403 : 404, err);
}

bool WebViewService::run_on_main(uint64_t handle, std::function<void()> fn, bool closing) {
    if (!fn || !alive_->load(std::memory_order_acquire)) return false;
    MainThreadDispatcher* mt;
    MainThreadDispatcher::CompletionSlot slot;
    core::OwnerToken lifetime;
    std::string owner;
    uint64_t revision;
    {
        std::lock_guard lock(mutex_);
        if (!accessible_locked(handle)) return false;
        auto& view = *views_.at(handle);
        lifetime = view.requester ? view.requester : view.token;
        owner = !view.dispatch_owner_key.empty()
                    ? view.dispatch_owner_key
                    : (lifetime ? lifetime->mod_id : view.owner_mod_id);
        revision = view.revision;
        if (closing) {
            if (!view.close_slot) return false;
            slot = std::move(view.close_slot);
        }
        mt = main_thread_;
    }
    core::OwnerScope scope(lifetime);
    auto run = [this, handle, closing, revision, fn = std::move(fn), alive = alive_] {
        if (!alive->load(std::memory_order_acquire)) return;
        core::OwnerToken executor;
        {
            std::lock_guard lock(mutex_);
            auto it = views_.find(handle);
            if (it == views_.end()) return;
            const auto& view = *it->second;
            if ((!closing && view.revision != revision) || (view.token && !view.token->active())) return;
            executor = view.token;
        }
        core::OwnerScope executing(std::move(executor));
        if (executing.entered()) fn();
    };
    if (closing) return mt->post_completion(std::move(slot), std::move(run), owner) != 0;
    return mt->post(std::move(run), owner) != 0;
}

static void reject_invoke(const WebViewBackend& backend, uint64_t handle, uint64_t page_id,
                          const std::string& document) {
    if (!backend.eval_js || document.size() > 96) return;
    auto js = "window.__arkWebReceive && window.__arkWebReceive({type:'reply',id:" +
              std::to_string(page_id) + ",ok:false,error:'WebView busy',document:" + json_quote(document) + "});";
    backend.eval_js(handle, js);
}

// Page ids are positive JSON integer tokens round-trippable through a JS Number.
// Reject decimal tokens before a rounded double can alias another request.
static uint64_t page_invocation_id(const core::json::JsonVal* id) {
    if (!id || !id->has_exact_i64 || id->exact_i64 <= 0 || id->exact_i64 > 9007199254740991LL) return 0;
    return static_cast<uint64_t>(id->exact_i64);
}

void WebViewService::post_js_message(uint64_t handle, std::string raw_json) {
    if (raw_json.empty() || raw_json.size() > kMaxMessageBytes) return;
    auto msg = std::make_shared<std::string>(std::move(raw_json));
    const auto deadline_ms = steady_now_ms() + kInvokeTimeoutMs;
    if (run_on_main(handle, [this, handle, msg, deadline_ms] {
            dispatch_js_message_on_main(handle, *msg, deadline_ms);
        })) return;
    // No command was admitted. Return explicit backpressure via the platform
    // thread adapter without entering Lua or touching game state.
    auto parsed = core::json::parse(*msg);
    if (!parsed || !parsed->is_obj()) return;
    const auto* type = parsed->find("type");
    const auto page_id = page_invocation_id(parsed->find("id"));
    if (!type || type->as_str() != "invoke" || !page_id) return;
    WebViewBackend backend;
    {
        std::lock_guard lock(mutex_);
        if (!accessible_locked(handle)) return;
        backend = backend_;
    }
    const auto* page = parsed->find("document");
    reject_invoke(backend, handle, page_id, page ? page->as_str() : "");
}

static uint64_t document_epoch(std::string_view document) {
    const auto sep = document.find('-');
    if (!sep || sep == std::string_view::npos || sep + 1 == document.size()) return 0;
    uint64_t value = 0;
    const auto* end = document.data() + sep;
    const auto parsed = std::from_chars(document.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end ? value : 0;
}

void WebViewService::dispatch_js_message_on_main(uint64_t handle, const std::string& raw_json,
                                                int64_t deadline_ms) {
    if (!alive_->load(std::memory_order_acquire)) return;
    auto parsed = core::json::parse(raw_json);
    if (!parsed || !parsed->is_obj()) return;

    const auto* type_val = parsed->find("type");
    if (!type_val || !type_val->is_str()) return;
    const std::string type = type_val->as_str();

    Invocations retired;
    std::shared_ptr<ViewInstance> inst;
    {
        std::lock_guard lock(mutex_);
        const auto it = views_.find(handle);
        if (it == views_.end()) return;
        inst = it->second;
        if (const auto* page = parsed->find("document")) {
            if (!page->is_str() || page->as_str().empty() || page->as_str().size() > 96) return;
            if (inst->document != page->as_str()) {
                // In-page navigation can replace a document without a host
                // reload. A late bootstrap, including one from a page older
                // than the last retirement, cannot claim this generation.
                const auto& last = inst->document.empty() ? inst->retired_document : inst->document;
                const uint64_t min_epoch = std::max(inst->min_document_epoch, document_epoch(last));
                const uint64_t next_epoch = document_epoch(page->as_str());
                // DOM-ready also establishes the page if its first notice
                // met a full queue. Invocations never establish a session.
                if ((type != "document" && type != "ready") || next_epoch <= min_epoch) return;
                retired.swap(inst->invocations);
                inst->document = page->as_str();
                inst->min_document_epoch = next_epoch;
                inst->newest_id = 0;
                inst->seen.reset();
                inst->ready_fired = false;
            }
        } else if (!inst->document.empty() || !inst->retired_document.empty()) {
            return;
        }
    }

    if (!retired.empty()) invalidate(std::move(retired));
    if (type == "document") return;
    if (type == "ready") {
        std::function<void(uint64_t)> on_ready_cb;
        {
            std::lock_guard lock(mutex_);
            if (!inst->ready_fired) {
                inst->ready_fired = true;
                on_ready_cb = inst->callbacks.on_ready;
            }
        }
        if (on_ready_cb) {
            on_ready_cb(handle);
        }
        return;
    }

    if (type == "close") {
        std::string reason = "user_close";
        if (const auto* rv = parsed->find("reason"); rv && rv->is_str() && !rv->as_str().empty()) {
            reason = rv->as_str();
        }
        (void)close_internal(handle, reason, true, true);
        return;
    }

    auto valid_channel_name = [](std::string_view s) noexcept {
        if (s.empty() || s.size() > 128) return false;
        for (unsigned char c : s) {
            if (c < 0x20 || c == 0x7F) return false;
        }
        return true;
    };

    if (type == "emit") {
        const auto* ev_val = parsed->find("event");
        if (!ev_val || !ev_val->is_str()) return;
        const std::string ev_name = ev_val->as_str();
        if (!valid_channel_name(ev_name)) return;
        std::function<void(uint64_t, const std::string&, const std::string&)> on_msg_cb;
        {
            std::lock_guard lock(mutex_);
            if (!accessible_locked(handle)) return;
            if (!inst->allowed_events.empty() && !inst->allowed_events.contains(ev_name)) return;
            on_msg_cb = inst->callbacks.on_message;
        }
        std::string payload_json = "null";
        if (const auto* pv = parsed->find("payload")) {
            payload_json = core::json::serialize(*pv);
        }
        if (on_msg_cb) {
            on_msg_cb(handle, ev_name, payload_json);
        }
        return;
    }

    if (type == "invoke") {
        const auto page_id = page_invocation_id(parsed->find("id"));
        const auto* method_val = parsed->find("method");
        if (!page_id || !method_val || !method_val->is_str()) return;
        const std::string method = method_val->as_str();
        if (!valid_channel_name(method)) return;
        AsyncRequest request;
        WebViewBackend backend;
        std::string document;
        bool disallowed_method = false;
        std::function<void(uint64_t, uint64_t, const std::string&, const std::string&)> on_invoke_cb;
        {
            std::lock_guard lock(mutex_);
            if (!accessible_locked(handle) || !inst->remember(page_id)) return;
            if (!inst->allowed_methods.empty() && !inst->allowed_methods.contains(method)) {
                backend = backend_;
                document = inst->document;
                disallowed_method = true;
            } else {
                const auto& lifetime = inst->requester ? inst->requester : inst->token;
                core::OwnerScope caller(lifetime);
                // Time in the GL queue consumes the same deadline as the page's
                // Promise. Never run an abandoned command after a long pause.
                const auto remaining_ms = deadline_ms - steady_now_ms();
                if (remaining_ms <= 0) return;
                request = main_thread_->accept_request(lifetime ? lifetime->mod_id : inst->owner_mod_id,
                                                       "webview.invoke", std::chrono::milliseconds(remaining_ms));
                if (request && request.commit()) {
                    request.await_confirmation();
                    inst->invocations.emplace(request.id(), Invocation{request, page_id});
                    on_invoke_cb = inst->callbacks.on_invoke;
                } else {
                    backend = backend_;
                    document = inst->document;
                    request = {};
                }
            }
        }
        if (disallowed_method) {
            if (backend.eval_js) {
                std::string js = "window.__arkWebReceive && window.__arkWebReceive({type:'reply',id:" +
                                 std::to_string(page_id) + ",ok:false,error:'Method not permitted'";
                if (!document.empty()) js += ",document:" + json_quote(document);
                js += "});";
                backend.eval_js(handle, js);
            }
            return;
        }
        if (!request) {
            reject_invoke(backend, handle, page_id, document);
            return;
        }
        const uint64_t req_id = request.id();
        std::string payload_json = "null";
        if (const auto* pv = parsed->find("payload")) {
            payload_json = core::json::serialize(*pv);
        }
        if (on_invoke_cb) {
            try {
                on_invoke_cb(handle, req_id, method, payload_json);
            } catch (...) {
                (void)reply(handle, req_id, false, "WebView invoke handler failed");
                throw;
            }
        } else {
            (void)reply(handle, req_id, false, "No invoke handler registered");
        }
    }
}

void WebViewService::post_closed(uint64_t handle, std::string reason) {
    run_on_main(handle, [this, handle, r = std::move(reason)]() {
        (void)close_internal(handle, r.empty() ? "platform_closed" : r, false, true);
    }, true);
}

void WebViewService::post_back_pressed(uint64_t handle) {
    bool should_close;
    {
        std::lock_guard lock(mutex_);
        const auto it = views_.find(handle);
        if (it == views_.end()) return;
        should_close = it->second->close_on_back;
    }
    run_on_main(handle, [this, handle, should_close] {
        if (should_close) (void)close_internal(handle, "back_pressed", true, true);
        else (void)post_message(handle, "ark:back", "{}");
    }, should_close);
}

void WebViewService::post_render_process_gone(uint64_t handle, bool crashed) {
    const std::string owner = owner_of(handle);
    if (owner.empty()) return;
    log(ARK_LOG_WARN,
        std::string("WebView render process gone for mod '") + owner + "' (crashed=" + (crashed ? "1" : "0") + ")");
    run_on_main(handle, [this, handle, crashed]() {
        (void)close_internal(handle, crashed ? "render_process_crashed" : "render_process_killed", false, true);
    }, true);
}

void WebViewService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) {
        logger_->log(level, "WebView", msg);
    }
}

} // namespace ark::runtime
