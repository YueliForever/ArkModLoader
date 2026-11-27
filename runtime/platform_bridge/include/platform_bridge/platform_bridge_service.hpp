#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_platform_bridge_api.h"
#include "host/main_thread_dispatcher.hpp"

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
class PlatformBridgeService {
public:
    using DialogCallback = std::function<void(uint64_t req_id, bool accepted, const std::string& text)>;
    using PickerCallback = std::function<void(uint64_t req_id, bool ok, const std::string& staged_path, const std::string& error)>;

    struct JniDispatch {
        std::function<void(uint64_t, const std::string&, const std::string&, const std::string&)> show_alert;
        std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&)> show_confirm;
        std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> show_text_input;
        std::function<void(uint64_t, const std::string&, const std::string&, const std::string&, const std::string&, const std::string&)> show_form;
        std::function<void(uint64_t)> pick_directory;
        std::function<void(uint64_t, const std::string&)> pick_file;
    };

    PlatformBridgeService(std::string store_root,
                          std::string staging_root,
                          core::ILogger* logger = nullptr,
                          MainThreadDispatcher* main_thread = nullptr);
    ~PlatformBridgeService();

    PlatformBridgeService(const PlatformBridgeService&) = delete;
    PlatformBridgeService& operator=(const PlatformBridgeService&) = delete;

    void bind_main_thread(MainThreadDispatcher* main_thread);
    void bind_jni_dispatch(JniDispatch dispatch);
    bool export_to_mod_bus(core::ModBus& bus);

    /* Standalone test helper: drains the bound MainThreadDispatcher on the calling thread */
    void drain_on_main_thread();

    /* Invoked from Android JNI callbacks (`nativeOnDialogResult` / `nativeOnPickerResult`) */
    void post_dialog_result(uint64_t req_id, bool accepted, std::string text);
    void post_picker_result(uint64_t req_id, bool ok, std::string staged_path, std::string error);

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

    /* Async SAF Directory / File Pickers (require ARK_CAP_FILE_IMPORT at Lua/caller gate) */
    uint64_t pick_directory(std::string owner_mod_id, PickerCallback cb);
    uint64_t pick_file(std::string owner_mod_id, const std::string& mime_type, PickerCallback cb);

    /* Secure Streaming ZIP Extractor (no artificial size cap) */
    [[nodiscard]] static ZipExtractResult extract_zip_secure(const std::string& zip_path,
                                                             const std::string& dest_dir);

    /* Pure-C++ RFC 6234 SHA-256 */
    [[nodiscard]] static std::string sha256_bytes(const void* data, size_t len);
    [[nodiscard]] static std::optional<std::string> sha256_file(const std::string& path,
                                                                std::string* out_error = nullptr);

    /* SHA-256 Revisioned Private Asset Store */
    std::optional<AssetStoreRecord> store_commit(std::string_view ns,
                                                 std::string_view item_id,
                                                 const std::string& staged_dir,
                                                 std::string* out_error = nullptr);
    [[nodiscard]] std::optional<AssetStoreRecord> store_get(std::string_view ns,
                                                            std::string_view item_id) const;
    [[nodiscard]] std::vector<AssetStoreRecord> store_list(std::string_view ns) const;
    [[nodiscard]] bool store_verify(std::string_view ns, std::string_view item_id,
                                    std::string* out_error = nullptr) const;
    bool store_delete(std::string_view ns, std::string_view item_id, std::string* out_error = nullptr);
    uint32_t store_gc(std::string_view ns, std::string_view item_id);

    void unregister_mod(std::string_view mod_id);
    [[nodiscard]] PlatformBridgeStatus status() const;

    /* Security helpers */
    [[nodiscard]] static bool is_valid_store_token(std::string_view token) noexcept;
    [[nodiscard]] static bool is_safe_relative_entry_path(std::string_view rel_path) noexcept;
    [[nodiscard]] static bool is_blocked_executable_filename(std::string_view name) noexcept;
    [[nodiscard]] static bool has_blocked_binary_magic(const uint8_t* data, size_t len) noexcept;

private:
    struct PendingDialog {
        std::string owner_mod_id;
        DialogCallback cb;
    };

    struct PendingPicker {
        std::string owner_mod_id;
        PickerCallback cb;
    };

    struct CompletedEvent {
        bool is_picker = false;
        uint64_t req_id = 0;
        bool ok_or_accepted = false;
        std::string text_or_path;
        std::string error;
    };

    MainThreadDispatcher* active_dispatcher() noexcept;
    void deliver_completed_event(const CompletedEvent& ev);
    void log(ArkLogLevel level, std::string_view msg) const;

    std::string store_root_;
    std::string staging_root_;
    core::ILogger* logger_ = nullptr;
    std::unique_ptr<MainThreadDispatcher> owned_dispatcher_;
    std::atomic<MainThreadDispatcher*> dispatcher_{nullptr};
    std::string dispatcher_owner_;
    std::shared_ptr<std::atomic<bool>> alive_;

    mutable std::mutex mutex_;
    bool jni_available_ = false;
    JniDispatch jni_{};
    uint64_t next_req_id_ = 1;
    std::unordered_map<uint64_t, PendingDialog> pending_dialogs_;
    std::unordered_map<uint64_t, PendingPicker> pending_pickers_;

    ArkPlatformBridgeAPI c_api_{};
    core::ServiceInstanceSlot<PlatformBridgeService>::Guard active_guard_;
};

} // namespace ark::runtime
