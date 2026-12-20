// PlatformBridgeService — Responsibility 2: System UI, Dialogs, Toast, Clipboard, Share, URL & Safe Area.
#include "platform_bridge/detail/platform_bridge_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "ark/core/json.hpp"

namespace ark::runtime {

uint64_t PlatformBridgeService::show_alert(std::string owner_mod_id,
                                           const std::string& title,
                                           const std::string& message,
                                           const std::string& ok_label,
                                           DialogCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_alert;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_PLATFORM_UI, bool(fn)).id();
        if (!req_id) return 0;
    }
    if (fn) {
        fn(req_id, title, message, ok_label);
    } else {
        post_dialog_result(req_id, false, "UNSUPPORTED: native alert dialog unavailable on this host");
    }
    return req_id;
}

uint64_t PlatformBridgeService::show_confirm(std::string owner_mod_id,
                                             const std::string& title,
                                             const std::string& message,
                                             const std::string& ok_label,
                                             const std::string& cancel_label,
                                             DialogCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_confirm;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_PLATFORM_UI, bool(fn)).id();
        if (!req_id) return 0;
    }
    if (fn) {
        fn(req_id, title, message, ok_label, cancel_label);
    } else {
        post_dialog_result(req_id, false, "UNSUPPORTED: native confirm dialog unavailable on this host");
    }
    return req_id;
}

uint64_t PlatformBridgeService::show_text_input(std::string owner_mod_id,
                                                const std::string& title,
                                                const std::string& hint,
                                                const std::string& initial_text,
                                                const std::string& ok_label,
                                                const std::string& cancel_label,
                                                DialogCallback cb) {
    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_text_input;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_PLATFORM_UI, bool(fn)).id();
        if (!req_id) return 0;
    }
    if (fn) {
        fn(req_id, title, hint, initial_text, ok_label, cancel_label);
    } else {
        post_dialog_result(req_id, false, "UNSUPPORTED: native text input dialog unavailable on this host");
    }
    return req_id;
}

uint64_t PlatformBridgeService::show_form(std::string owner_mod_id,
                                          const std::string& title,
                                          const std::string& message,
                                          const std::vector<FormFieldSpec>& fields,
                                          const std::string& ok_label,
                                          const std::string& cancel_label,
                                          DialogCallback cb) {
    core::json::JsonArray arr;
    const size_t count = std::min<size_t>(fields.size(), 16u);
    arr.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        core::json::JsonObject obj;
        obj.emplace_back("key", core::json::JsonVal{fields[i].key});
        obj.emplace_back("label", core::json::JsonVal{fields[i].label});
        obj.emplace_back("hint", core::json::JsonVal{fields[i].hint});
        obj.emplace_back("initial", core::json::JsonVal{fields[i].initial_value});
        obj.emplace_back("password", core::json::JsonVal{fields[i].is_password});
        arr.emplace_back(core::json::JsonVal{std::move(obj)});
    }
    const std::string fields_json = core::json::serialize(core::json::JsonVal{std::move(arr)});

    collect_released_requests();
    uint64_t req_id = 0;
    std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_form;
        req_id = begin_request_locked(owner_mod_id, cb, ARK_CAP_PLATFORM_UI, bool(fn)).id();
        if (!req_id) return 0;
    }
    if (fn) {
        fn(req_id, title, message, fields_json, ok_label, cancel_label);
    } else {
        post_dialog_result(req_id, false, "UNSUPPORTED: native form dialog unavailable on this host");
    }
    return req_id;
}

void PlatformBridgeService::post_dialog_result(uint64_t req_id, bool accepted, std::string text) {
    auto request = pending_request<DialogCallback>(req_id);
    if (request) request.complete(accepted ? RequestPhase::Succeeded : RequestPhase::Failed, {}, std::move(text));
}

bool PlatformBridgeService::show_toast(const std::string& message, bool long_duration) {
    if (message.empty()) return false;
    std::function<void(const std::string&, bool)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.show_toast;
    }
    if (fn) {
        fn(message, long_duration);
        return true;
    }
    // Honest capability reporting: log for diagnostics, never fake native toast support.
    log(ARK_LOG_INFO, "Toast (unsupported on this host): " + message);
    return false;
}

bool PlatformBridgeService::copy_text_to_clipboard(const std::string& text, std::string* out_error) {
    std::function<bool(const std::string&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.copy_text_to_clipboard;
    }
    if (!fn) {
        if (out_error) *out_error = "UNSUPPORTED: clipboard bridge unavailable on this host";
        return false;
    }
    std::string err;
    const bool ok = fn(text, err);
    if (!ok && out_error) *out_error = err.empty() ? "Clipboard write failed" : err;
    return ok;
}

bool PlatformBridgeService::share_file(const std::string& file_path, const std::string& mime_type,
                                       const std::string& title, std::string* out_error) {
    std::function<bool(const std::string&, const std::string&, const std::string&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.share_file;
    }
    if (!fn) {
        if (out_error) *out_error = "UNSUPPORTED: file share bridge unavailable on this host";
        return false;
    }
    std::string err;
    const bool ok = fn(file_path, mime_type, title, err);
    if (!ok && out_error) *out_error = err.empty() ? "File share failed" : err;
    return ok;
}

bool PlatformBridgeService::open_url(const std::string& url, std::string* out_error) {
    std::function<bool(const std::string&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.open_url;
    }
    if (!fn) {
        if (out_error) *out_error = "UNSUPPORTED: URL handoff bridge unavailable on this host";
        return false;
    }
    std::string err;
    const bool ok = fn(url, err);
    if (!ok && out_error) *out_error = err.empty() ? "Failed opening URL" : err;
    return ok;
}

void PlatformBridgeService::set_visible_size_provider(VisibleSizeProvider provider) {
    std::lock_guard lock(mutex_);
    visible_size_provider_ = std::move(provider);
}

void PlatformBridgeService::set_safe_area_insets_override(std::optional<SafeAreaInsets> override_insets) {
    std::lock_guard lock(mutex_);
    safe_area_override_ = override_insets;
}

SafeAreaInsets PlatformBridgeService::get_safe_area_insets_for_size(float vis_w, float vis_h) const {
    std::function<bool(SafeAreaInsets&)> query_fn;
    {
        std::lock_guard lock(mutex_);
        if (safe_area_override_.has_value()) {
            return *safe_area_override_;
        }
        query_fn = jni_.get_safe_area_insets_normalized;
    }
    if (!query_fn) return {};
    SafeAreaInsets norm{};
    if (!query_fn(norm)) return {};
    auto clamp_ratio = [](float v) -> float {
        if (!std::isfinite(v) || v < 0.0f) return 0.0f;
        return std::min(v, 0.45f);
    };
    const float w = (std::isfinite(vis_w) && vis_w > 1.0f) ? vis_w : 1280.0f;
    const float h = (std::isfinite(vis_h) && vis_h > 1.0f) ? vis_h : 720.0f;
    return SafeAreaInsets{
        clamp_ratio(norm.top) * h,
        clamp_ratio(norm.bottom) * h,
        clamp_ratio(norm.left) * w,
        clamp_ratio(norm.right) * w,
    };
}

SafeAreaInsets PlatformBridgeService::get_safe_area_insets() const {
    VisibleSizeProvider vis_fn;
    {
        std::lock_guard lock(mutex_);
        if (safe_area_override_.has_value()) {
            return *safe_area_override_;
        }
        vis_fn = visible_size_provider_;
    }
    float vis_w = 1280.0f;
    float vis_h = 720.0f;
    if (vis_fn) {
        const auto [w, h] = vis_fn();
        if (std::isfinite(w) && w > 1.0f && std::isfinite(h) && h > 1.0f) {
            vis_w = w;
            vis_h = h;
        }
    }
    return get_safe_area_insets_for_size(vis_w, vis_h);
}

} // namespace ark::runtime
