// PlatformBridgeService — Coordinator, Request Lifecycle & ArkPlatformBridgeAPI Bridge.
// Split across four explicit responsibility modules:
//  - platform_asset_store.cpp      (file authorization, storage adapter, ZIP/SHA-256, revisioned store)
//  - platform_system_ui.cpp        (system dialogs, toast, clipboard, share, URL, safe area)
//  - platform_lifecycle_adapter.cpp(window focus, input block, key forwarding, host info, capabilities)
//  - platform_background_tasks.cpp (background worker pool, image/media jobs, updater, crypto)
#include "platform_bridge/detail/platform_bridge_internal.hpp"
#include "host/generated/ark_platform_bridge_api.generated.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ark/core/json.hpp"
#include "ark/core/resource_budget.hpp"
#include "data/package_repackager.hpp"
#include "data/zip_archive.hpp"

namespace ark::runtime {

namespace {

using platform_internal::copy_cstr;
using platform_internal::next_platform_bridge_seq;

/* C-ABI trampolines */
void capi_get_status(ArkPlatformBridgeStatus* out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return;
    const auto st = svc->status();
    out->jni_bridge_available = st.jni_bridge_available ? 1 : 0;
    out->zlib_deflate_available = st.zlib_deflate_available ? 1 : 0;
    out->pending_requests = st.pending_requests;
    copy_cstr(st.store_root, out->store_root, sizeof(out->store_root));
    copy_cstr(st.staging_root, out->staging_root, sizeof(out->staging_root));
}

uint64_t capi_show_alert(const char* mod, const char* title, const char* msg, const char* ok_lbl,
                         ArkDialogResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->show_alert(mod ? mod : "", title ? title : "", msg ? msg : "", ok_lbl ? ok_lbl : "OK",
                           [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                               if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                           });
}

uint64_t capi_show_confirm(const char* mod, const char* title, const char* msg,
                           const char* ok_lbl, const char* cancel_lbl,
                           ArkDialogResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->show_confirm(mod ? mod : "", title ? title : "", msg ? msg : "",
                             ok_lbl ? ok_lbl : "OK", cancel_lbl ? cancel_lbl : "Cancel",
                             [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                                 if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                             });
}

uint64_t capi_show_text_input(const char* mod, const char* title, const char* hint, const char* init,
                              const char* ok_lbl, const char* cancel_lbl,
                              ArkDialogResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->show_text_input(mod ? mod : "", title ? title : "", hint ? hint : "", init ? init : "",
                                ok_lbl ? ok_lbl : "OK", cancel_lbl ? cancel_lbl : "Cancel",
                                [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                                    if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                                });
}

uint64_t capi_pick_directory(const char* mod, ArkPickerResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->pick_directory(mod ? mod : "",
                               [cb, ud](uint64_t id, bool ok, const std::string& p, const std::string& e) {
                                   if (cb) cb(id, ok ? 1 : 0, p.c_str(), e.c_str(), ud);
                               });
}

uint64_t capi_pick_file(const char* mod, const char* mime, ArkPickerResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->pick_file(mod ? mod : "", mime ? mime : "*/*",
                          [cb, ud](uint64_t id, bool ok, const std::string& p, const std::string& e) {
                              if (cb) cb(id, ok ? 1 : 0, p.c_str(), e.c_str(), ud);
                          });
}

uint64_t capi_export_file_to_directory(const char* mod, const char* src_path,
                                       const char* suggested_name, const char* mime_type,
                                       ArkPickerResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    return svc->export_file_to_directory(
        mod ? mod : "",
        src_path ? src_path : "",
        suggested_name ? suggested_name : "",
        mime_type ? mime_type : "application/octet-stream",
        [cb, ud](uint64_t id, bool ok, const std::string& p, const std::string& e) {
            if (cb) cb(id, ok ? 1 : 0, p.c_str(), e.c_str(), ud);
        });
}

int32_t capi_extract_zip_secure(const char* zip_path, const char* dest_dir,
                                uint32_t* out_files, uint64_t* out_bytes,
                                char* out_err, size_t out_err_cap) {
    if (!zip_path || !dest_dir) {
        copy_cstr("invalid path", out_err, out_err_cap);
        return 0;
    }
    const auto r = PlatformBridgeService::extract_zip_secure(zip_path, dest_dir);
    if (out_files) *out_files = r.file_count;
    if (out_bytes) *out_bytes = r.total_bytes;
    if (!r.ok) copy_cstr(r.error, out_err, out_err_cap);
    return r.ok ? 1 : 0;
}

int32_t capi_create_zip_secure(const char* src_dir, const char* zip_path,
                               uint32_t* out_files, uint64_t* out_bytes,
                               char* out_err, size_t out_err_cap) {
    if (!src_dir || !zip_path) {
        copy_cstr("invalid path", out_err, out_err_cap);
        return 0;
    }
    const auto r = PlatformBridgeService::create_zip_secure(src_dir, zip_path);
    if (out_files) *out_files = r.file_count;
    if (out_bytes) *out_bytes = r.total_bytes;
    if (!r.ok) copy_cstr(r.error, out_err, out_err_cap);
    return r.ok ? 1 : 0;
}

int32_t capi_sha256_file(const char* path, char out_hex[65], char* out_err, size_t out_err_cap) {
    if (!path || !out_hex) return 0;
    std::string err;
    auto h = PlatformBridgeService::sha256_file(path, &err);
    if (!h) {
        copy_cstr(err, out_err, out_err_cap);
        return 0;
    }
    std::memcpy(out_hex, h->c_str(), 65);
    return 1;
}

void fill_c_record(const AssetStoreRecord& src, ArkAssetStoreRecord* dst) {
    if (!dst) return;
    std::memset(dst, 0, sizeof(*dst));
    copy_cstr(src.ns, dst->ns, sizeof(dst->ns));
    copy_cstr(src.item_id, dst->item_id, sizeof(dst->item_id));
    copy_cstr(src.revision, dst->revision, sizeof(dst->revision));
    copy_cstr(src.sha256, dst->sha256, sizeof(dst->sha256));
    copy_cstr(src.root_dir, dst->root_dir, sizeof(dst->root_dir));
    dst->file_count = src.file_count;
    dst->total_bytes = src.total_bytes;
}

int32_t capi_store_commit(const char* ns, const char* item_id, const char* staged_dir,
                          ArkAssetStoreRecord* out_rec, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !ns || !item_id || !staged_dir) return 0;
    std::string err;
    auto rec = svc->store_commit(ns, item_id, staged_dir, &err);
    if (!rec) {
        copy_cstr(err, out_err, out_err_cap);
        return 0;
    }
    fill_c_record(*rec, out_rec);
    return 1;
}

int32_t capi_store_get(const char* ns, const char* item_id, ArkAssetStoreRecord* out_rec) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !ns || !item_id) return 0;
    auto rec = svc->store_get(ns, item_id);
    if (!rec) return 0;
    fill_c_record(*rec, out_rec);
    return 1;
}

int32_t capi_store_delete(const char* ns, const char* item_id, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !ns || !item_id) return 0;
    std::string err;
    const bool ok = svc->store_delete(ns, item_id, &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

uint32_t capi_store_gc(const char* ns, const char* item_id) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    return (svc && ns && item_id) ? svc->store_gc(ns, item_id) : 0;
}

void capi_unregister_mod(const char* mod) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (svc && mod) svc->unregister_mod(mod);
}

uint64_t capi_show_form(const char* mod, const char* title, const char* message,
                        const ArkFormFieldSpec* fields, size_t field_count,
                        const char* ok_lbl, const char* cancel_lbl,
                        ArkDialogResultFn cb, void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    std::vector<FormFieldSpec> vec;
    const size_t n = std::min<size_t>(field_count, 16u);
    if (fields && n > 0) {
        vec.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            FormFieldSpec f;
            f.key = fields[i].key ? fields[i].key : "";
            f.label = fields[i].label ? fields[i].label : f.key;
            f.hint = fields[i].hint ? fields[i].hint : "";
            f.initial_value = fields[i].initial_value ? fields[i].initial_value : "";
            f.is_password = (fields[i].is_password != 0);
            if (!f.key.empty()) vec.push_back(std::move(f));
        }
    }
    return svc->show_form(mod ? mod : "", title ? title : "", message ? message : "", vec,
                          ok_lbl ? ok_lbl : "OK", cancel_lbl ? cancel_lbl : "Cancel",
                          [cb, ud](uint64_t id, bool acc, const std::string& txt) {
                              if (cb) cb(id, acc ? 1 : 0, txt.c_str(), ud);
                          });
}

int32_t capi_show_toast(const char* message, int32_t long_duration) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !message) return 0;
    return svc->show_toast(message, long_duration != 0) ? 1 : 0;
}

uint64_t capi_process_image(const char* mod,
                            const ArkImageProcessSpec* spec,
                            ArkImageResultFn cb,
                            void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !spec || spec->struct_size < sizeof(ArkImageProcessSpec) ||
        !spec->src_path || !spec->dst_path) {
        return 0;
    }
    ImageProcessSpec s;
    s.src_path = spec->src_path;
    s.dst_path = spec->dst_path;
    s.width = spec->width;
    s.height = spec->height;
    if (spec->fit && spec->fit[0]) s.fit = spec->fit;
    if (spec->format && spec->format[0]) s.format = spec->format;
    if (spec->quality > 0) s.quality = spec->quality;
    if (spec->bg_color && spec->bg_color[0]) s.bg_color = spec->bg_color;
    if (spec->max_input_pixels > 0) s.max_input_pixels = spec->max_input_pixels;
    return svc->process_image(mod ? mod : "", s, [cb, ud](uint64_t id, const ImageProcessResult& r) {
        if (cb) cb(id, r.ok ? 1 : 0, r.width, r.height, r.bytes, r.error.c_str(), ud);
    });
}

uint64_t capi_render_placeholder_cover(const char* mod,
                                       const ArkPlaceholderCoverSpec* spec,
                                       ArkImageResultFn cb,
                                       void* ud) {
    core::OwnerScope executor(core::native_resource_owner(mod ? mod : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !spec || spec->struct_size < sizeof(ArkPlaceholderCoverSpec) || !spec->dst_path) {
        return 0;
    }
    PlaceholderCoverSpec s;
    s.dst_path = spec->dst_path;
    if (spec->title) s.title = spec->title;
    if (spec->subtitle) s.subtitle = spec->subtitle;
    if (spec->width > 0) s.width = spec->width;
    if (spec->height > 0) s.height = spec->height;
    if (spec->bg_top_color && spec->bg_top_color[0]) s.bg_top_color = spec->bg_top_color;
    if (spec->bg_bottom_color && spec->bg_bottom_color[0]) s.bg_bottom_color = spec->bg_bottom_color;
    if (spec->accent_color && spec->accent_color[0]) s.accent_color = spec->accent_color;
    if (spec->style && spec->style[0]) s.style = spec->style;
    return svc->render_placeholder_cover(mod ? mod : "", s, [cb, ud](uint64_t id, const ImageProcessResult& r) {
        if (cb) cb(id, r.ok ? 1 : 0, r.width, r.height, r.bytes, r.error.c_str(), ud);
    });
}

int32_t capi_ed25519_verify_hex(const char* sig_hex, const char* msg, size_t msg_len, const char* pubkey_hex) {
    if (!sig_hex || !pubkey_hex || (!msg && msg_len > 0)) return 0;
    return PlatformBridgeService::ed25519_verify_hex(
               sig_hex, std::string_view(msg ? msg : "", msg_len), pubkey_hex)
               ? 1
               : 0;
}

int32_t capi_get_host_app_info(ArkHostAppInfo* out_info) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !out_info) return 0;
    return svc->get_host_app_info(*out_info) ? 1 : 0;
}

int32_t capi_copy_text_to_clipboard(const char* text, size_t len, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || (!text && len > 0)) {
        copy_cstr("Clipboard bridge unavailable", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->copy_text_to_clipboard(std::string(text ? text : "", len), &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_share_file(const char* file_path, const char* mime_type, const char* title,
                        char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !file_path || !file_path[0]) {
        copy_cstr("Invalid share file path", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->share_file(file_path, mime_type ? mime_type : "*/*", title ? title : "", &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_open_url(const char* url, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !url || !url[0]) {
        copy_cstr("Invalid URL", out_err, out_err_cap);
        return 0;
    }
    std::string err;
    const bool ok = svc->open_url(url, &err);
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

int32_t capi_collect_platform_diagnostics(const char* session_dir, int64_t prev_pid,
                                          int64_t prev_start_ms, int64_t cur_start_ms,
                                          int32_t* out_prev_crash, char* out_err, size_t out_err_cap) {
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !session_dir || !session_dir[0]) {
        copy_cstr("Invalid diagnostics session directory", out_err, out_err_cap);
        return 0;
    }
    bool prev_crash = false;
    std::string err;
    const bool ok = svc->collect_platform_diagnostics(session_dir, prev_pid, prev_start_ms,
                                                      cur_start_ms, prev_crash, &err);
    if (out_prev_crash) *out_prev_crash = prev_crash ? 1 : 0;
    if (!ok) copy_cstr(err, out_err, out_err_cap);
    return ok ? 1 : 0;
}

uint64_t capi_repackage_and_install_update(const char* owner_mod_id,
                                           const char* spec_json,
                                           ArkPackageUpdateProgressFn on_progress,
                                           ArkPackageUpdateResultFn on_complete,
                                           void* user_data) {
    core::OwnerScope executor(core::native_resource_owner(owner_mod_id ? owner_mod_id : ""));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc || !spec_json || !spec_json[0]) return 0;
    return svc->repackage_and_install_update(
        owner_mod_id ? owner_mod_id : "",
        spec_json,
        [on_progress, user_data](uint64_t id, uint32_t pct, const std::string& stage) {
            if (on_progress) on_progress(id, pct, stage.c_str(), user_data);
        },
        [on_complete, user_data](uint64_t id, bool ok, const std::string& path, const std::string& msg) {
            if (on_complete) on_complete(id, ok ? 1 : 0, path.c_str(), msg.c_str(), user_data);
        });
}

int32_t capi_get_safe_area_insets(ArkSafeAreaInsets* out_insets) {
    if (!out_insets) return 0;
    std::memset(out_insets, 0, sizeof(*out_insets));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    const auto insets = svc->get_safe_area_insets();
    out_insets->top = insets.top;
    out_insets->bottom = insets.bottom;
    out_insets->left = insets.left;
    out_insets->right = insets.right;
    return 1;
}

int32_t capi_get_capabilities(ArkPlatformCapabilities* out_caps) {
    if (!out_caps || out_caps->struct_size < sizeof(ArkPlatformCapabilities)) return 0;
    std::memset(out_caps, 0, sizeof(*out_caps));
    out_caps->struct_size = static_cast<uint32_t>(sizeof(ArkPlatformCapabilities));
    auto* svc = core::ServiceInstanceSlot<PlatformBridgeService>::get();
    if (!svc) return 0;
    const auto caps = svc->capabilities();
    out_caps->supported_mask = caps.supported_mask;
    out_caps->file_storage_mask = caps.file_storage_mask;
    out_caps->system_ui_mask = caps.system_ui_mask;
    out_caps->lifecycle_input_mask = caps.lifecycle_input_mask;
    out_caps->background_task_mask = caps.background_task_mask;
    copy_cstr(caps.platform, out_caps->platform, sizeof(out_caps->platform));
    return 1;
}

PlatformBridgeService::UpdateResult build_portable_update(
    const std::string& spec_json, const PlatformBridgeService::UpdateProgress& progress) {
    auto parsed = core::json::parse(spec_json);
    if (!parsed || !parsed->is_obj()) {
        return {false, {}, "Invalid repackage spec JSON"};
    }
    const auto* mode_v = parsed->find("mode");
    const std::string mode = mode_v ? mode_v->as_str() : "";
    if (mode == "ios_ipa") {
        data::IosIpaRepackageRequest req;
        if (const auto* v = parsed->find("source_path")) req.bundle_dir = v->as_str();
        if (const auto* v = parsed->find("app_dir_name")) req.app_dir_name = v->as_str();
        if (const auto* v = parsed->find("executable_name")) req.executable_name = v->as_str();
        if (const auto* v = parsed->find("output_path")) req.output_ipa_path = v->as_str();
        if (const auto* rep = parsed->find("replacements"); rep && rep->is_arr()) {
            for (const auto& item : *rep->as_arr()) {
                if (!item.is_obj()) continue;
                const auto* ap = item.find("arc_path");
                const auto* sp = item.find("src_path");
                if (ap && sp && !ap->as_str().empty() && !sp->as_str().empty()) {
                    req.replacements[ap->as_str()] = sp->as_str();
                }
            }
        }
        const auto result = data::repackage_ios_app_bundle_to_ipa(req, progress);
        return {result.ok, result.output_path, result.ok ? "Unsigned IPA generated" : result.error};
    }
    return {false, {}, "UNSUPPORTED: native package updater bridge unavailable on this host"};
}

} // namespace

PlatformBridgeService::PlatformBridgeService(std::string store_root,
                                             std::string staging_root,
                                             core::ILogger* logger,
                                             MainThreadDispatcher* main_thread,
                                             std::string data_root,
                                             UpdateBuilder build_update,
                                             std::function<void(bool)> readiness_sink)
    : store_root_(std::move(store_root)),
      staging_root_(std::move(staging_root)),
      data_root_(std::move(data_root)),
      logger_(logger),
      dispatcher_owner_("ark:platform_bridge#" + std::to_string(next_platform_bridge_seq())),
      alive_(std::make_shared<std::atomic<bool>>(true)),
      build_update_(build_update ? std::move(build_update) : build_portable_update),
      readiness_sink_(std::move(readiness_sink)) {
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    } else {
        owned_dispatcher_ = std::make_unique<MainThreadDispatcher>(
            MainThreadDispatcher::kDefaultMaxQueueSize, logger_);
        dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    }
    c_api_ = idl::make_ArkPlatformBridgeAPI(
        &capi_get_status,
        &capi_show_alert,
        &capi_show_confirm,
        &capi_show_text_input,
        &capi_pick_directory,
        &capi_pick_file,
        &capi_extract_zip_secure,
        &capi_sha256_file,
        &capi_store_commit,
        &capi_store_get,
        &capi_store_delete,
        &capi_store_gc,
        &capi_unregister_mod,
        &capi_show_form,
        &capi_show_toast,
        &capi_process_image,
        &capi_render_placeholder_cover,
        &capi_ed25519_verify_hex,
        &capi_get_host_app_info,
        &capi_copy_text_to_clipboard,
        &capi_share_file,
        &capi_open_url,
        &capi_collect_platform_diagnostics,
        &capi_repackage_and_install_update,
        &capi_get_safe_area_insets,
        &capi_export_file_to_directory,
        &capi_get_capabilities,
        &capi_create_zip_secure);
    (void)sweep_uncommitted_staging();
}

PlatformBridgeService::~PlatformBridgeService() {
    shutdown();
}

void PlatformBridgeService::shutdown() {
    if (!alive_->exchange(false, std::memory_order_acq_rel)) return;
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, c_api_);
        mod_bus_ = nullptr;
    }
    active_guard_.reset();
    JniDispatch retired;
    decltype(pending_) retired_requests;
    decltype(work_) queued;
    decltype(store_watches_) watches;
    {
        std::lock_guard lock(mutex_);
        retired = std::exchange(jni_, JniDispatch{});
        queued.swap(work_);
        worker_inflight_by_owner_.clear();
        retired_requests.swap(pending_);
        window_focus_ = -1;
        watches.swap(store_watches_);
        store_watch_count_.store(0, std::memory_order_release);
    }
    // Do not wait for a platform callback while holding the service mutex.
    callback_guard_.reset();
    if (retired.available() && readiness_sink_) readiness_sink_(false);
    for (auto& [_, pending] : retired_requests) {
        pending.request.retire();
    }
    retired_requests.clear();
    for (auto& [_, w] : watches) {
        if (w.token) {
            if (auto* ledger = w.token->budget_if_allocated()) {
                ledger->release(core::BudgetBucket::StoreWatches, 1);
            }
        }
    }
    watches.clear();
    for (auto& item : queued) {
        if (item.budget_reserved && item.owner_token) {
            if (auto* ledger = item.owner_token->budget_if_allocated()) {
                ledger->release(core::BudgetBucket::PlatformWorkerTasks, 1);
            }
        }
    }
    queued.clear();
    wake_worker_.notify_one();
    if (worker_.joinable()) worker_.join();
    if (auto* d = active_dispatcher()) {
        d->cancel_for_owner(dispatcher_owner_);
    }
}

void PlatformBridgeService::bind_main_thread(MainThreadDispatcher* main_thread) {
    if (auto* prev = active_dispatcher(); prev && prev != main_thread) {
        decltype(pending_) retired;
        {
            std::lock_guard lock(mutex_);
            retired.swap(pending_);
        }
        for (auto& [_, pending] : retired) {
            pending.request.retire();
        }
        prev->cancel_for_owner(dispatcher_owner_);
    }
    if (main_thread) {
        dispatcher_.store(main_thread, std::memory_order_release);
    } else {
        if (!owned_dispatcher_) {
            owned_dispatcher_ = std::make_unique<MainThreadDispatcher>(
                MainThreadDispatcher::kDefaultMaxQueueSize, logger_);
        }
        dispatcher_.store(owned_dispatcher_.get(), std::memory_order_release);
    }
}

MainThreadDispatcher* PlatformBridgeService::active_dispatcher() noexcept {
    return dispatcher_.load(std::memory_order_acquire);
}

void PlatformBridgeService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "PlatformBridge", msg);
}

void PlatformBridgeService::bind_jni_dispatch(JniDispatch dispatch) {
    const bool available = dispatch.available();
    JniDispatch retired;
    bool bt = false, bb = false, bk = false;
    bool has_key_handler = false;
    std::function<void(bool, bool, bool)> block_fn;
    std::function<void(bool)> fwd_fn;
    {
        std::lock_guard lock(mutex_);
        if (!alive_->load(std::memory_order_acquire)) return;
        callback_guard_.bind(this);
        retired = std::exchange(jni_, std::move(dispatch));
        bt = window_block_touch_;
        bb = window_block_back_;
        bk = window_block_keyboard_;
        has_key_handler = static_cast<bool>(key_event_handler_);
        block_fn = jni_.set_window_input_block;
        fwd_fn = jni_.set_key_forwarding_enabled;
    }
    if (retired.available() != available && readiness_sink_) readiness_sink_(available);
    if (block_fn && (bt || bb || bk)) block_fn(bt, bb, bk);
    if (fwd_fn && has_key_handler) fwd_fn(true);
}

bool PlatformBridgeService::export_to_mod_bus(core::ModBus& bus) {
    if (!alive_->load(std::memory_order_acquire)) return false;
    if (mod_bus_ && mod_bus_ != &bus) return false;
    active_guard_.bind(this);
    if (!idl::export_api(bus, c_api_)) {
        if (!mod_bus_) active_guard_.reset();
        return false;
    }
    mod_bus_ = &bus;
    return true;
}

void PlatformBridgeService::drain_on_main_thread() {
    if (auto* d = active_dispatcher()) {
        (void)d->drain(0);
    }
}

bool PlatformBridgeService::has_pending_dialog() const {
    std::lock_guard lock(mutex_);
    return std::any_of(pending_.begin(), pending_.end(), [](const auto& entry) {
        return entry.second.takes_focus() && !entry.second.request.terminal();
    });
}

void PlatformBridgeService::collect_released_requests() {
    std::vector<decltype(Pending::callback)> released;
    std::lock_guard lock(mutex_);
    for (auto it = pending_.begin(); it != pending_.end();) {
        auto& pending = it->second;
        if (!pending.request.released()) {
            ++it;
            continue;
        }
        std::visit([&](auto& callback) {
            if constexpr (std::is_same_v<std::decay_t<decltype(callback)>, UpdateCallbacks>) {
                if (!callback.on_progress && !callback.on_complete) return;
            } else if (!callback) return;
            released.emplace_back(std::exchange(callback, {}));
        }, pending.callback);
        if (pending.request.terminal()) {
            it = pending_.erase(it);
        } else {
            ++it;
        }
    }
}

void PlatformBridgeService::discard_request(uint64_t id) {
    decltype(pending_)::node_type entry;
    {
        std::lock_guard lock(mutex_);
        entry = pending_.extract(id);
    }
    if (entry) {
        entry.mapped().request.retire();
    }
}

void PlatformBridgeService::deliver_result(const RequestReceipt& receipt) {
    decltype(pending_)::node_type entry;
    {
        std::lock_guard lock(mutex_);
        entry = pending_.extract(receipt.id);
    }
    if (!entry) return;
    auto& pending = entry.mapped();
    if (!core::same_owner(pending.request.owner())) return;
    const bool ok = receipt.phase == RequestPhase::Succeeded;
    const auto* text = std::any_cast<std::string>(&receipt.result);
    const std::string empty;
    std::visit([&](auto& callback) {
        using Callback = std::decay_t<decltype(callback)>;
        if constexpr (std::is_same_v<Callback, UpdateCallbacks>) {
            if (callback.on_complete) callback.on_complete(receipt.id, ok, text ? *text : empty, receipt.error);
        } else if constexpr (std::is_same_v<Callback, ImageCallback>) {
            const auto* image = std::any_cast<ImageProcessResult>(&receipt.result);
            if (callback) callback(receipt.id, image ? *image : ImageProcessResult{false, 0, 0, 0, receipt.error});
        } else if constexpr (std::is_same_v<Callback, PickerCallback>) {
            if (callback) callback(receipt.id, ok, text ? *text : empty, receipt.error);
        } else if constexpr (std::is_same_v<Callback, DialogCallback>) {
            if (callback) callback(receipt.id, ok, text ? *text : receipt.error);
        } else if (callback) {
            callback(receipt);
        }
    }, pending.callback);
}

void PlatformBridgeService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::vector<AsyncRequest> retired;
    decltype(store_watches_) watches;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [_, pending] : pending_) {
            if (pending.owner_mod_id == mod_id && pending.request.owner() == core::current_owner())
                retired.push_back(pending.request);
        }
        for (auto it = store_watches_.begin(); it != store_watches_.end();) {
            if (it->second.owner_mod_id == mod_id && it->second.token == core::current_owner())
                watches.insert(store_watches_.extract(it++));
            else ++it;
        }
        store_watch_count_.store(static_cast<uint32_t>(store_watches_.size()), std::memory_order_release);
    }
    for (auto& [_, w] : watches) {
        if (w.token) {
            if (auto* ledger = w.token->budget_if_allocated()) {
                ledger->release(core::BudgetBucket::StoreWatches, 1);
            }
        }
    }
    for (const auto& request : retired) request.retire();
    collect_released_requests();
}

PlatformBridgeStatus PlatformBridgeService::status() const {
    std::lock_guard lock(mutex_);
    PlatformBridgeStatus st;
    st.jni_bridge_available = jni_.available();
    st.zlib_deflate_available = SecureZipExtractor::has_zlib_deflate();
    st.pending_requests = static_cast<uint32_t>(std::count_if(pending_.begin(), pending_.end(),
        [](const auto& entry) { return !entry.second.request.released(); }));
    st.store_root = store_root_;
    st.staging_root = staging_root_;
    return st;
}

} // namespace ark::runtime
