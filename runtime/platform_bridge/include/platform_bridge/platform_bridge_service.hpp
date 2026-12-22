#pragma once

#include "ark/core/activation.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <condition_variable>
#include <deque>
#include <thread>
#include <variant>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_platform_bridge_api.h"
#include "host/main_thread_dispatcher.hpp"
#include "platform_bridge/platform_asset_store_port.hpp"
#include "platform_bridge/platform_input_port.hpp"

namespace ark::runtime {

class PlatformBridgeService;

/* Platform adapter contract passed via `RuntimeContext::platform_adapters`. */
using PlatformBridgeBinder = std::function<void(PlatformBridgeService&,
                                                const std::string& staging_root,
                                                core::ILogger*)>;
inline constexpr std::string_view kPlatformBridgeBinderKey = "platform_bridge";

struct PlatformBridgeStatus {
    bool jni_bridge_available = false;
    bool zlib_deflate_available = false;
    uint32_t pending_requests = 0;
    std::string store_root;
    std::string staging_root;
};

// Explicit per-platform capability support matrix split across the 4 PlatformBridgeService domains.
struct PlatformCapabilities {
    std::string platform; // "android" | "ios" | "host"
    uint32_t supported_mask = 0;
    uint32_t file_storage_mask = 0;
    uint32_t system_ui_mask = 0;
    uint32_t lifecycle_input_mask = 0;
    uint32_t background_task_mask = 0;

    // 1. File authorization & storage adapter
    bool file_picker = false;
    bool directory_picker = false;
    bool file_export = false;
    bool asset_store = true;
    bool secure_zip = true;
    bool zlib_deflate = false;

    // 2. System UI & dialogs
    bool alert_dialog = false;
    bool confirm_dialog = false;
    bool text_input_dialog = false;
    bool form_dialog = false;
    bool toast = false;
    bool clipboard = false;
    bool share_file = false;
    bool open_url = false;
    bool safe_area = false;

    // 3. Platform lifecycle, window focus & key forwarding
    bool window_input_block = false;
    bool key_forwarding = false;
    bool host_app_info = true;
    bool diagnostics = true;

    // 4. Platform background tasks & media jobs
    bool image_process = false;
    bool placeholder_cover = true;
    bool package_updater = false;
};

struct AssetStoreRecord {
    std::string ns;
    std::string item_id;
    std::string revision;
    std::string sha256;
    std::string root_dir;
    uint32_t file_count = 0;
    uint64_t total_bytes = 0;
};

struct ZipExtractResult {
    bool ok = false;
    uint32_t file_count = 0;
    uint64_t total_bytes = 0;
    std::string error;
};

struct FormFieldSpec {
    std::string key;
    std::string label;
    std::string hint;
    std::string initial_value;
    bool is_password = false;
};

struct ImageProcessSpec {
    std::string src_path;
    std::string dst_path;
    int32_t width = 512;
    int32_t height = 512;
    std::string fit = "cover_crop"; /* "cover_crop" | "contain" | "stretch" */
    std::string format;             /* "png" | "jpeg" | "" (infer from extension) */
    int32_t quality = 92;           /* 1..100 */
    std::string bg_color = "#000000FF";
    uint64_t max_input_pixels = 33554432ull; /* 32MP safety cap */
};

struct PlaceholderCoverSpec {
    std::string dst_path;
    std::string title;
    std::string subtitle;
    int32_t width = 272;
    int32_t height = 360;
    std::string bg_top_color = "#2A2440";
    std::string bg_bottom_color = "#141124";
    std::string accent_color = "#9A7CFF";
    std::string style = "pack_card"; /* "pack_card" | "jacket_square" */
};

struct ImageProcessResult {
    bool ok = false;
    int32_t width = 0;
    int32_t height = 0;
    uint64_t bytes = 0;
    std::string error;
};

struct SafeAreaInsets {
    float top = 0.0f;
    float bottom = 0.0f;
    float left = 0.0f;
    float right = 0.0f;
};

struct StoreWatchOptions {
    std::string key;
    std::string path;
    std::string ns;
    uint32_t poll_interval_ms = 1000;
    uint32_t max_entries = 4096;
    bool recursive = true;
    bool emit_initial = false;
};

struct StoreWatchEvent {
    uint64_t watch_id = 0;
    std::string key;
    std::string scope_kind; // "asset_store" | "mod_data" | "staging"
    std::string ns;
    std::vector<std::string> added;
    std::vector<std::string> modified;
    std::vector<std::string> removed;
    uint32_t total_files = 0;
    uint64_t generation = 0;
    int64_t scanned_at_ms = 0;
};

/**
 * PlatformBridgeService — Capability-Gated Android SAF/Dialog JNI Bridge,
 * Secure Streaming ZIP Extractor & SHA-256 Revisioned Private Asset Store.
 *
 * Features:
 *  - Optional Java/DEX bridge (`org.arkmodloader.bridge.ArkPlatformBridge`) discovered cleanly
 *    at runtime via JNI; degrades gracefully when not packaged.
 *  - All async dialog & SAF picker results are marshalled to the GL/Director main thread via
 *    `MainThreadDispatcher` so Lua callbacks run with zero cross-thread races.
 *  - Built-in RFC 6234 SHA-256 hasher (zero external dependencies) and secure streaming ZIP
 *    extractor (Deflate via NDK zlib on Android + Stored everywhere) rejecting path traversal,
 *    symlinks, executable extensions (`.so`/`.dex`/`.apk`/`.jar`/`.elf`/`.sh`/`.exe`/`.dll`),
 *    and ELF/DEX magic headers with NO artificial file-size cap (64KB streaming I/O).
 *  - SHA-256 revisioned private asset store (`<store_root>/<ns>/<item_id>/rev_<16hex>/`) with
 *    atomic `current.rev` switching, strict root containment, and old-revision GC.
 */
class PlatformBridgeService : public IPlatformInputPort, public IPlatformAssetStorePort {
public:
    using DialogCallback = std::function<void(uint64_t req_id, bool accepted, const std::string& text)>;
    using PickerCallback = std::function<void(uint64_t req_id, bool ok, const std::string& staged_path, const std::string& error)>;
    using ImageCallback = std::function<void(uint64_t req_id, const ImageProcessResult& result)>;
    using ImportCallback = std::function<void(const RequestReceipt&)>;
    using UpdateProgressCallback = std::function<void(uint64_t req_id, uint32_t percent, const std::string& stage)>;
    using UpdateResultCallback = std::function<void(uint64_t req_id, bool ok, const std::string& output_path, const std::string& message)>;
    using StoreWatchCallback = std::function<void(const StoreWatchEvent& ev)>;
    using KeyEventHandler = IPlatformInputPort::KeyEventHandler;

    // Mobile callbacks and the public C API can be bound at different times.
    struct MobileCallbacks;
    using CallbackSlot = core::ServiceInstanceSlot<PlatformBridgeService, MobileCallbacks>;
    using CallbackAccess = CallbackSlot::Access;
    [[nodiscard]] static CallbackAccess acquire_callback_target() { return {}; }

    struct UpdateResult {
        bool ok;
        std::string path;
        std::string message;
    };
    using UpdateProgress = std::function<void(uint32_t, const std::string&)>;
    using UpdateBuilder = std::function<UpdateResult(const std::string&, const UpdateProgress&)>;

    struct JniDispatch {
        std::string platform_name; // "android" | "ios" | "" ("host")
        std::function<void(uint64_t, const std::string&, const std::string&, const std::string&)> show_alert;
        std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&)> show_confirm;
        std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> show_text_input;
        std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> show_form;
        std::function<void(uint64_t)> pick_directory;
        std::function<void(uint64_t, const std::string&)> pick_file;
        std::function<void(uint64_t, const std::string&, const std::string&, const std::string&)> export_file_to_directory;
        std::function<void(const std::string&, bool)> show_toast;
        std::function<void(uint64_t, const std::string&)> process_image;
        std::function<void(uint64_t, const std::string&)> render_placeholder_cover;
        std::function<void(bool, bool, bool)> set_window_input_block;
        std::function<void(bool)> set_key_forwarding_enabled;
        /* v1.3 Ops / Self-Update / Diagnostics OS hooks */
        std::function<bool(ArkHostAppInfo&)> get_host_app_info;
        std::function<bool(const std::string&, std::string&)> copy_text_to_clipboard;
        std::function<bool(const std::string&, const std::string&, const std::string&, std::string&)> share_file;
        std::function<bool(const std::string&, std::string&)> open_url;
        std::function<bool(const std::string&, int64_t, int64_t, int64_t, bool&, std::string&)> collect_platform_diagnostics;
        std::function<void(uint64_t, const std::string&)> repackage_and_install_update;
        /* Returns normalized display cutout / safe area inset ratios [0..0.45] relative to OS window size. */
        std::function<bool(SafeAreaInsets& out_normalized)> get_safe_area_insets_normalized;

        [[nodiscard]] bool available() const noexcept {
            return show_alert || show_confirm || show_text_input || show_form ||
                   pick_directory || pick_file || export_file_to_directory || show_toast ||
                   process_image || render_placeholder_cover || set_window_input_block ||
                   set_key_forwarding_enabled || get_host_app_info || copy_text_to_clipboard ||
                   share_file || open_url || collect_platform_diagnostics ||
                   repackage_and_install_update || get_safe_area_insets_normalized;
        }
    };

    PlatformBridgeService(std::string store_root,
                          std::string staging_root,
                          core::ILogger* logger = nullptr,
                          MainThreadDispatcher* main_thread = nullptr,
                          std::string data_root = {},
                          UpdateBuilder build_update = {},
                          std::function<void(bool)> readiness_sink = {});
    ~PlatformBridgeService();
    // Main thread. Stop admission and release captured callbacks before Lua shuts down.
    void shutdown();

    PlatformBridgeService(const PlatformBridgeService&) = delete;
    PlatformBridgeService& operator=(const PlatformBridgeService&) = delete;

    void bind_main_thread(MainThreadDispatcher* main_thread);
    void bind_jni_dispatch(JniDispatch dispatch);
    bool export_to_mod_bus(core::ModBus& bus);

    /* Standalone test helper: drains the bound MainThreadDispatcher on the calling thread */
    void drain_on_main_thread();

    /* Invoked from Android JNI callbacks (`nativeOnDialogResult` / `nativeOnPickerResult` / `nativeOnImageResult`) */
    void post_dialog_result(uint64_t req_id, bool accepted, std::string text);
    void post_picker_result(uint64_t req_id, bool ok, std::string staged_path, std::string error);
    void post_image_result(uint64_t req_id, ImageProcessResult result);
    void post_update_progress(uint64_t req_id, uint32_t percent, std::string stage);
    void post_update_result(uint64_t req_id, bool ok, std::string output_path, std::string message);

    /* v1.3 Ops / Crypto / Self-Update / Diagnostics primitives */
    [[nodiscard]] static bool ed25519_verify_hex(std::string_view sig_hex,
                                                 std::string_view msg,
                                                 std::string_view pubkey_hex) noexcept;
    bool get_host_app_info(ArkHostAppInfo& out_info) const;
    bool copy_text_to_clipboard(const std::string& text, std::string* out_error = nullptr);
    bool share_file(const std::string& file_path, const std::string& mime_type,
                    const std::string& title, std::string* out_error = nullptr);
    bool open_url(const std::string& url, std::string* out_error = nullptr);
    bool collect_platform_diagnostics(const std::string& session_dir,
                                      int64_t prev_pid,
                                      int64_t prev_start_ms,
                                      int64_t cur_start_ms,
                                      bool& out_prev_crash,
                                      std::string* out_error = nullptr);
    uint64_t repackage_and_install_update(std::string owner_mod_id,
                                          const std::string& spec_json,
                                          UpdateProgressCallback on_progress,
                                          UpdateResultCallback on_complete);

    /* Safe Area Insets (notch / cutout / Dynamic Island mapped to Cocos2d-x design space) */
    using VisibleSizeProvider = std::function<std::pair<float, float>()>;
    void set_visible_size_provider(VisibleSizeProvider provider);
    void set_safe_area_insets_override(std::optional<SafeAreaInsets> override_insets);
    [[nodiscard]] SafeAreaInsets get_safe_area_insets() const;
    [[nodiscard]] SafeAreaInsets get_safe_area_insets_for_size(float vis_w, float vis_h) const;

    /* Non-blocking OS Toast notification */
    bool show_toast(const std::string& message, bool long_duration = false);

    /* Path confinement guard for mod-initiated file import/image/store operations */
    [[nodiscard]] bool is_confined_import_path(std::string_view active_mod_id,
                                               std::string_view raw_path,
                                               std::string_view mod_files_root,
                                               bool allow_store,
                                               bool require_strict_subdir) const;

    /* Async image resize/crop & placeholder cover rendering (Android Bitmap/Canvas JNI or pure-C++ fallback) */
    uint64_t process_image(std::string owner_mod_id, const ImageProcessSpec& spec, ImageCallback cb);
    uint64_t render_placeholder_cover(std::string owner_mod_id,
                                      const PlaceholderCoverSpec& spec,
                                      ImageCallback cb);

    /* Window-level input block & hardware/keyboard key forwarding (always preserves volume & power keys) */
    void report_window_focus(bool focused) noexcept { window_focus_.store(focused ? 1 : 0); }
    [[nodiscard]] int window_focus() const noexcept override { return window_focus_.load(); }
    [[nodiscard]] bool has_pending_dialog() const override;
    bool set_window_input_block(bool block_touch, bool block_back_key, bool block_keyboard) override;
    void set_key_event_handler(KeyEventHandler handler) override;
    static bool dispatch_native_key_event(const PlatformKeyEvent& ev);
    static bool post_native_key_event(PlatformKeyEvent ev, std::function<bool()> claim,
                                      std::function<void(bool)> finish);
    [[nodiscard]] static bool is_protected_system_key(int32_t android_key_code) noexcept;

    /* Async UI Dialogs (require ARK_CAP_PLATFORM_UI at Lua/caller gate) */
    uint64_t show_alert(std::string owner_mod_id,
                        const std::string& title,
                        const std::string& message,
                        const std::string& ok_label,
                        DialogCallback cb);
    uint64_t show_confirm(std::string owner_mod_id,
                          const std::string& title,
                          const std::string& message,
                          const std::string& ok_label,
                          const std::string& cancel_label,
                          DialogCallback cb);
    uint64_t show_text_input(std::string owner_mod_id,
                             const std::string& title,
                             const std::string& hint,
                             const std::string& initial_text,
                             const std::string& ok_label,
                             const std::string& cancel_label,
                             DialogCallback cb);
    uint64_t show_form(std::string owner_mod_id,
                       const std::string& title,
                       const std::string& message,
                       const std::vector<FormFieldSpec>& fields,
                       const std::string& ok_label,
                       const std::string& cancel_label,
                       DialogCallback cb);

    /* Async SAF Directory / File Pickers & Export (require ARK_CAP_FILE_IMPORT at Lua/caller gate) */
    uint64_t pick_directory(std::string owner_mod_id, PickerCallback cb);
    uint64_t pick_file(std::string owner_mod_id, const std::string& mime_type, PickerCallback cb);
    uint64_t export_file_to_directory(std::string owner_mod_id,
                                      const std::string& src_path,
                                      const std::string& suggested_name,
                                      const std::string& mime_type,
                                      PickerCallback cb);

    /* Secure Streaming ZIP Extractor & Writer (no artificial size cap) */
    [[nodiscard]] static ZipExtractResult extract_zip_secure(const std::string& zip_path,
                                                             const std::string& dest_dir);
    [[nodiscard]] static ZipExtractResult extract_zip_secure(const std::string& zip_path,
                                                             const std::string& dest_dir,
                                                             uint32_t max_entries);
    [[nodiscard]] static ZipExtractResult create_zip_secure(const std::string& src_dir,
                                                            const std::string& zip_path);

    /* Safe binary file copy for confined mod staging/data directories */
    bool copy_import_file(const std::string& src_path,
                          const std::string& dst_path,
                          std::string* out_error = nullptr, const AsyncRequest& request = {}) const;
    uint64_t stage_import_async(std::string owner, std::string src, std::string dst,
                                std::optional<uint32_t> zip_limit, std::string mod_files_root,
                                ImportCallback callback, std::string* out_error = nullptr);

    /* Pure-C++ RFC 6234 SHA-256 */
    [[nodiscard]] static std::string sha256_bytes(const void* data, size_t len);
    [[nodiscard]] static std::optional<std::string> sha256_file(const std::string& path,
                                                                std::string* out_error = nullptr);

    /* SHA-256 Revisioned Private Asset Store */
    std::optional<AssetStoreRecord> store_commit(std::string_view ns,
                                                 std::string_view item_id,
                                                 const std::string& staged_dir,
                                                 std::string* out_error = nullptr);
    uint64_t store_commit_async(std::string owner, std::string ns, std::string item_id,
                                std::string staged_dir, std::string mod_files_root,
                                ImportCallback callback, std::string* out_error = nullptr);
    std::optional<AssetStoreRecord> store_patch_file(std::string_view ns,
                                                     std::string_view item_id,
                                                     std::string_view rel_path,
                                                     const std::string& src_path,
                                                     std::string* out_error = nullptr);
    [[nodiscard]] std::optional<AssetStoreRecord> store_get(std::string_view ns,
                                                            std::string_view item_id) const;
    [[nodiscard]] std::vector<AssetStoreRecord> store_list(std::string_view ns) const;
    [[nodiscard]] bool store_verify(std::string_view ns, std::string_view item_id,
                                    std::string* out_error = nullptr) const;
    bool store_delete(std::string_view ns, std::string_view item_id, std::string* out_error = nullptr);
    uint32_t store_gc(std::string_view ns, std::string_view item_id);
    void set_path_pin_guard(PathPinGuardFn guard) override;
    uint32_t sweep_uncommitted_staging() override;
    uint32_t reclaim_deferred_deletes() override;
    [[nodiscard]] uint32_t pending_deferred_delete_count() const override;

    /* Authorized external store / directory watcher (coalesced diffs, hot-reload idempotent) */
    std::optional<uint64_t> watch_store(std::string owner_mod_id,
                                        const StoreWatchOptions& opts,
                                        std::string_view mod_files_root,
                                        StoreWatchCallback cb,
                                        std::string* out_error = nullptr);
    bool unwatch_store(std::string_view owner_mod_id, uint64_t watch_id);
    uint32_t poll_store_watches(std::string_view owner_mod_id = {}, uint64_t watch_id = 0);
    void tick_store_watches(float dt);
    [[nodiscard]] size_t active_store_watch_count(std::string_view owner_mod_id = {}) const;

    void unregister_mod(std::string_view mod_id);
    [[nodiscard]] PlatformBridgeStatus status() const;
    [[nodiscard]] PlatformCapabilities capabilities() const;

    /* Security helpers */
    [[nodiscard]] static bool is_valid_store_token(std::string_view token) noexcept;
    [[nodiscard]] static bool is_safe_relative_entry_path(std::string_view rel_path) noexcept;
    [[nodiscard]] static bool is_blocked_executable_filename(std::string_view name) noexcept;
    [[nodiscard]] static bool has_blocked_binary_magic(const uint8_t* data, size_t len) noexcept;

private:
    struct StoreWrite;
    std::shared_ptr<StoreWrite> begin_store_write(std::string_view ns, std::string_view item_id,
                                                  std::string* out_error);
    std::mutex writers_mutex_;
    std::unordered_set<std::string> store_writers_;
    mutable std::mutex pin_guard_mutex_;
    PathPinGuardFn path_pin_guard_;
    std::unordered_set<std::string> deferred_reclaim_dirs_;
    [[nodiscard]] bool is_store_path_pinned(const std::string& path) const;
    core::ResourceDomain ownership_;
    struct UpdateCallbacks {
        UpdateProgressCallback on_progress;
        UpdateResultCallback on_complete;
    };
    // Only the GL-side adapter holds extension callbacks. Workers carry request
    // handles and domain data, never script references.
    using ImportWork = std::function<std::any(const AsyncRequest&, std::string&)>;
    uint64_t submit_import(const std::string& owner, ImportCallback callback, ImportWork work,
                           std::string* out_error);
    struct Pending {
        std::string owner_mod_id;
        AsyncRequest request;
        std::variant<DialogCallback, PickerCallback, ImageCallback, UpdateCallbacks, ImportCallback> callback;
        bool takes_focus() const {
            return std::holds_alternative<DialogCallback>(callback) ||
                   std::holds_alternative<PickerCallback>(callback) ||
                   std::holds_alternative<ImportCallback>(callback);
        }
    };

    template<class Callback>
    AsyncRequest begin_request_locked(std::string_view owner, Callback& callback,
                                      uint32_t required, bool submit);
    template<class Callback>
    AsyncRequest pending_request(uint64_t id);
    struct WorkerItem {
        std::string owner_mod_id;
        core::OwnerToken owner_token;
        bool budget_reserved = false;
        std::function<void()> fn;
    };
    void collect_released_requests();
    void discard_request(uint64_t id);
    void deliver_result(const RequestReceipt& receipt);
    bool enqueue_worker(std::function<void()> work, std::string owner_mod_id = {});
    void worker_loop();
    MainThreadDispatcher* active_dispatcher() noexcept;
    void deliver_store_watch(const StoreWatchEvent& ev);
    void log(ArkLogLevel level, std::string_view msg) const;

    std::string store_root_;
    std::string staging_root_;
    std::string data_root_;
    core::ILogger* logger_ = nullptr;
    std::unique_ptr<MainThreadDispatcher> owned_dispatcher_;
    std::atomic<MainThreadDispatcher*> dispatcher_{nullptr};
    std::string dispatcher_owner_;
    std::shared_ptr<std::atomic<bool>> alive_;

    UpdateBuilder build_update_;
    std::function<void(bool)> readiness_sink_;
    std::condition_variable wake_worker_;
    std::deque<WorkerItem> work_;
    std::unordered_map<std::string, uint32_t> worker_inflight_by_owner_;
    std::thread worker_;
    mutable std::mutex mutex_;
    JniDispatch jni_{};
    struct StoreWatchFileStamp {
        uint64_t size = 0;
        int64_t mtime_ns = 0;
        bool is_dir = false;
        bool operator==(const StoreWatchFileStamp&) const noexcept = default;
    };

    static std::unordered_map<std::string, StoreWatchFileStamp> scan_snapshot(
        const std::string& root, bool recursive, uint32_t cap);

    struct StoreWatchEntry {
        uint64_t id = 0;
        std::string owner_mod_id;
        std::string dedupe_key;
        std::string key;
        std::string scope_kind;
        std::string ns;
        std::string root_dir;
        uint32_t poll_interval_ms = 1000;
        uint32_t max_entries = 4096;
        bool recursive = true;
        float accum_ms = 0.0f;
        uint64_t generation = 0;
        bool scheduled = false;
        std::unordered_map<std::string, StoreWatchFileStamp> snapshot;
        StoreWatchCallback cb;
        core::OwnerToken token = core::current_owner();
    };

    std::atomic<int> window_focus_{-1};
    std::unordered_map<uint64_t, Pending> pending_;
    std::unordered_map<uint64_t, StoreWatchEntry> store_watches_;
    std::atomic<uint32_t> store_watch_count_{0};
    std::atomic<uint64_t> next_watch_id_{1};
    KeyEventHandler key_event_handler_;
    bool window_block_touch_ = false;
    bool window_block_back_ = false;
    bool window_block_keyboard_ = false;
    VisibleSizeProvider visible_size_provider_;
    std::optional<SafeAreaInsets> safe_area_override_;

    core::ModBus* mod_bus_ = nullptr;
    ArkPlatformBridgeAPI c_api_{};
    CallbackSlot::Guard callback_guard_;
    core::ServiceInstanceSlot<PlatformBridgeService>::Guard active_guard_;
};

} // namespace ark::runtime
