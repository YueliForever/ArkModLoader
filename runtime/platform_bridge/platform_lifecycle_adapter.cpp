// PlatformBridgeService — Responsibility 3: Platform Lifecycle, Window Focus, Key Forwarding & Capabilities.
#include "platform_bridge/detail/platform_bridge_internal.hpp"

#include <cstring>
#include <filesystem>
#include <string>
#include <utility>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include "ark/core/fs_utf8.hpp"
#include "data/zip_archive.hpp"

namespace ark::runtime {

namespace {

namespace fs = std::filesystem;
using platform_internal::copy_cstr;

} // namespace

bool PlatformBridgeService::is_protected_system_key(int32_t android_key_code) noexcept {
    /* Hardware keys that MUST NEVER be intercepted or consumed by mods:
       24=VOLUME_UP, 25=VOLUME_DOWN, 26=POWER, 27=CAMERA, 79=HEADSETHOOK, 164=VOLUME_MUTE */
    return android_key_code == 24 || android_key_code == 25 || android_key_code == 26 ||
           android_key_code == 27 || android_key_code == 79 || android_key_code == 164;
}

bool PlatformBridgeService::set_window_input_block(bool block_touch, bool block_back_key, bool block_keyboard) {
    std::function<void(bool, bool, bool)> fn;
    {
        std::lock_guard lock(mutex_);
        window_block_touch_ = block_touch;
        window_block_back_ = block_back_key;
        window_block_keyboard_ = block_keyboard;
        fn = jni_.set_window_input_block;
    }
    if (fn) {
        fn(block_touch, block_back_key, block_keyboard);
        return true;
    }
    return false;
}

void PlatformBridgeService::set_key_event_handler(KeyEventHandler handler) {
    std::function<void(bool)> fwd_fn;
    const bool enable = static_cast<bool>(handler);
    {
        std::lock_guard lock(mutex_);
        key_event_handler_.swap(handler);
        fwd_fn = jni_.set_key_forwarding_enabled;
    }
    if (fwd_fn) fwd_fn(enable);
}

bool PlatformBridgeService::dispatch_native_key_event(const PlatformKeyEvent& ev) {
    if (is_protected_system_key(ev.key_code)) return false;
    KeyEventHandler handler;
    {
        auto target = acquire_callback_target();
        if (!target || !target->active_dispatcher()->is_main_thread()) return false;
        std::lock_guard lock(target->mutex_);
        handler = target->key_event_handler_;
    }
    return handler && handler(ev);
}

bool PlatformBridgeService::post_native_key_event(PlatformKeyEvent ev, std::function<bool()> claim,
                                                  std::function<void(bool)> finish) {
    if (is_protected_system_key(ev.key_code) || !claim || !finish) return false;
    auto target = acquire_callback_target();
    if (!target || !target->active_dispatcher()->has_main_thread()) return false;
    return target->active_dispatcher()->post(
        [alive = target->alive_, ev = std::move(ev), claim = std::move(claim), finish = std::move(finish)] {
            if (!alive->load(std::memory_order_acquire) || !claim()) return;
            bool consumed = false;
            try {
                consumed = dispatch_native_key_event(ev);
            } catch (...) {
                finish(false);
                throw;
            }
            finish(consumed);
        }, target->dispatcher_owner_) != 0;
}

bool PlatformBridgeService::get_host_app_info(ArkHostAppInfo& out_info) const {
    std::memset(&out_info, 0, sizeof(out_info));
    out_info.struct_size = sizeof(out_info);
#if defined(_WIN32)
    out_info.pid = static_cast<int64_t>(_getpid());
#else
    out_info.pid = static_cast<int64_t>(getpid());
#endif
    copy_cstr("host", out_info.platform, sizeof(out_info.platform));
    copy_cstr("x64", out_info.arch, sizeof(out_info.arch));
    const std::string data_dir = !data_root_.empty() ? data_root_ : staging_root_;
    copy_cstr(data_dir, out_info.data_root, sizeof(out_info.data_root));
    if (!data_dir.empty()) {
        std::error_code ec;
        const auto sp = fs::space(core::path_from_utf8(data_dir), ec);
        if (!ec) out_info.available_storage_bytes = sp.available;
    }

    std::function<bool(ArkHostAppInfo&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.get_host_app_info;
    }
    if (fn) {
        (void)fn(out_info);
    }
    return true;
}

bool PlatformBridgeService::collect_platform_diagnostics(const std::string& session_dir,
                                                         int64_t prev_pid,
                                                         int64_t prev_start_ms,
                                                         int64_t cur_start_ms,
                                                         bool& out_prev_crash,
                                                         std::string* out_error) {
    out_prev_crash = false;
    std::function<bool(const std::string&, int64_t, int64_t, int64_t, bool&, std::string&)> fn;
    {
        std::lock_guard lock(mutex_);
        fn = jni_.collect_platform_diagnostics;
    }
    if (fn) {
        std::string err;
        const bool ok = fn(session_dir, prev_pid, prev_start_ms, cur_start_ms, out_prev_crash, err);
        if (!ok && out_error) *out_error = err;
        return ok;
    }
    std::error_code ec;
    const fs::path session_fs = core::path_from_utf8(session_dir);
    fs::create_directories(session_fs, ec);
    if (!data_root_.empty()) {
        const fs::path log_src = core::path_from_utf8(data_root_) / "logs" / "arkloader.log";
        if (fs::is_regular_file(log_src, ec) && !ec) {
            fs::copy_file(log_src, session_fs / "arkloader.log",
                          fs::copy_options::overwrite_existing, ec);
        }
    }
    return true;
}

PlatformCapabilities PlatformBridgeService::capabilities() const {
    PlatformCapabilities caps{};
    caps.platform = "host";
    caps.asset_store = !store_root_.empty();
    caps.secure_zip = true;
    caps.zlib_deflate = SecureZipExtractor::has_zlib_deflate();
    caps.host_app_info = true;
    caps.diagnostics = true;
    caps.placeholder_cover = true;

    {
        std::lock_guard lock(mutex_);
        if (!jni_.platform_name.empty()) {
            caps.platform = jni_.platform_name;
        }
        caps.file_picker = static_cast<bool>(jni_.pick_file);
        caps.directory_picker = static_cast<bool>(jni_.pick_directory);
        caps.file_export = static_cast<bool>(jni_.export_file_to_directory);
        caps.alert_dialog = static_cast<bool>(jni_.show_alert);
        caps.confirm_dialog = static_cast<bool>(jni_.show_confirm);
        caps.text_input_dialog = static_cast<bool>(jni_.show_text_input);
        caps.form_dialog = static_cast<bool>(jni_.show_form);
        caps.toast = static_cast<bool>(jni_.show_toast);
        caps.clipboard = static_cast<bool>(jni_.copy_text_to_clipboard);
        caps.share_file = static_cast<bool>(jni_.share_file);
        caps.open_url = static_cast<bool>(jni_.open_url);
        caps.safe_area = safe_area_override_.has_value() || static_cast<bool>(jni_.get_safe_area_insets_normalized);
        caps.window_input_block = static_cast<bool>(jni_.set_window_input_block);
        caps.key_forwarding = static_cast<bool>(jni_.set_key_forwarding_enabled);
        caps.image_process = static_cast<bool>(jni_.process_image);
        caps.package_updater = static_cast<bool>(jni_.repackage_and_install_update);
    }

    auto set_bit = [](uint32_t& mask, bool enabled, uint32_t bit) {
        if (enabled) mask |= bit;
    };
    set_bit(caps.file_storage_mask, caps.file_picker, ARK_PLATFORM_CAP_FILE_PICKER);
    set_bit(caps.file_storage_mask, caps.directory_picker, ARK_PLATFORM_CAP_DIRECTORY_PICKER);
    set_bit(caps.file_storage_mask, caps.file_export, ARK_PLATFORM_CAP_FILE_EXPORT);
    set_bit(caps.file_storage_mask, caps.asset_store, ARK_PLATFORM_CAP_ASSET_STORE);
    set_bit(caps.file_storage_mask, caps.secure_zip, ARK_PLATFORM_CAP_SECURE_ZIP);
    set_bit(caps.file_storage_mask, caps.zlib_deflate, ARK_PLATFORM_CAP_ZLIB_DEFLATE);

    set_bit(caps.system_ui_mask, caps.alert_dialog, ARK_PLATFORM_CAP_ALERT_DIALOG);
    set_bit(caps.system_ui_mask, caps.confirm_dialog, ARK_PLATFORM_CAP_CONFIRM_DIALOG);
    set_bit(caps.system_ui_mask, caps.text_input_dialog, ARK_PLATFORM_CAP_TEXT_INPUT_DIALOG);
    set_bit(caps.system_ui_mask, caps.form_dialog, ARK_PLATFORM_CAP_FORM_DIALOG);
    set_bit(caps.system_ui_mask, caps.toast, ARK_PLATFORM_CAP_TOAST);
    set_bit(caps.system_ui_mask, caps.clipboard, ARK_PLATFORM_CAP_CLIPBOARD);
    set_bit(caps.system_ui_mask, caps.share_file, ARK_PLATFORM_CAP_SHARE_FILE);
    set_bit(caps.system_ui_mask, caps.open_url, ARK_PLATFORM_CAP_OPEN_URL);
    set_bit(caps.system_ui_mask, caps.safe_area, ARK_PLATFORM_CAP_SAFE_AREA);

    set_bit(caps.lifecycle_input_mask, caps.window_input_block, ARK_PLATFORM_CAP_WINDOW_INPUT_BLOCK);
    set_bit(caps.lifecycle_input_mask, caps.key_forwarding, ARK_PLATFORM_CAP_KEY_FORWARDING);
    set_bit(caps.lifecycle_input_mask, caps.host_app_info, ARK_PLATFORM_CAP_HOST_APP_INFO);
    set_bit(caps.lifecycle_input_mask, caps.diagnostics, ARK_PLATFORM_CAP_DIAGNOSTICS);

    set_bit(caps.background_task_mask, caps.image_process, ARK_PLATFORM_CAP_IMAGE_PROCESS);
    set_bit(caps.background_task_mask, caps.placeholder_cover, ARK_PLATFORM_CAP_PLACEHOLDER_COVER);
    set_bit(caps.background_task_mask, caps.package_updater, ARK_PLATFORM_CAP_PACKAGE_UPDATER);

    caps.supported_mask = caps.file_storage_mask | caps.system_ui_mask |
                          caps.lifecycle_input_mask | caps.background_task_mask;
    return caps;
}

} // namespace ark::runtime
