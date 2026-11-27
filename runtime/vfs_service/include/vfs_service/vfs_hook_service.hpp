#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/vfs.hpp"
#include "vfs_service/vfs_port.hpp"

namespace ark::bindings {
struct GameStdString;
} // namespace ark::bindings

namespace ark::runtime {

struct VfsHookStats {
    uint64_t full_path_hits = 0;
    uint64_t full_path_misses = 0;
    uint64_t exist_hits = 0;
    bool full_path_hooked = false;
    bool exist_hooked = false;
};

/**
 * Connects VirtualFileSystem to Cocos2d-x 3.12 FileUtils via VTable hooks:
 *  - slot[10] fullPathForFilename(const std::string&) const   [PRIMARY VFS REDIRECTOR]
 *  - slot[46] isFileExistInternal(const std::string&) const   [SECONDARY EXISTENCE HOOK]
 *  - slot[5]  getStringFromFile(const std::string&)           [ORIGINAL FILE READER FOR MERGING]
 *  - slot[2]  purgeCachedEntries()                            [HOT-RELOAD CACHE FLUSH]
 */
class VfsHookService : public IVfsPort {
public:
    using PreResolveCallback = IVfsPort::PreResolveCallback;

    VfsHookService(const core::IBinaryImage& image,
                   const core::RttiResolver& resolver,
                   core::NativeHookRegistry& hook_registry,
                   core::VirtualFileSystem& vfs,
                   core::ILogger* logger = nullptr);
    ~VfsHookService() override;

    VfsHookService(const VfsHookService&) = delete;
    VfsHookService& operator=(const VfsHookService&) = delete;

    bool install();
    bool install_on_vtable(void** vtable_base, size_t slot_count);
    void uninstall();

    void set_pre_resolve_callback(PreResolveCallback cb) override;

    [[nodiscard]] std::optional<std::string> read_original_string(
        const void* file_utils_self,
        std::string_view asset_path) const override;

    [[nodiscard]] std::optional<std::string> read_effective_string(std::string_view asset_path) const override;

    [[nodiscard]] std::optional<std::string> resolve_host_path(std::string_view asset_path) const override;

    bool purge_game_path_cache() override;

    [[nodiscard]] VfsHookStats stats() const noexcept;
    [[nodiscard]] bool installed() const noexcept { return installed_; }

private:
    struct DetourSlots;
    bindings::GameStdString handle_full_path(
        bindings::GameStdString (*orig)(const void*, const bindings::GameStdString*),
        const void* self,
        const bindings::GameStdString* filename);
    bool handle_is_exist(
        bool (*orig)(const void*, const bindings::GameStdString*),
        const void* self,
        const bindings::GameStdString* filepath);
    void log(ArkLogLevel level, std::string_view msg) const;

    const core::IBinaryImage& image_;
    const core::RttiResolver& resolver_;
    core::NativeHookRegistry& hook_registry_;
    core::VirtualFileSystem& vfs_;
    core::ILogger* logger_ = nullptr;

    uint64_t full_path_handle_ = 0;
    uint64_t is_exist_handle_ = 0;
    void (*purge_cached_entries_fn_)(void* self) = nullptr;
    bool installed_ = false;

    std::atomic<void*> file_utils_instance_{nullptr};
    std::atomic<void*> orig_get_string_fn_{nullptr};
    mutable std::mutex pre_cb_mutex_;
    PreResolveCallback pre_resolve_cb_;
    std::atomic<uint64_t> hits_{0};
    std::atomic<uint64_t> misses_{0};
    std::atomic<uint64_t> exist_hits_{0};
    std::unique_ptr<DetourSlots> slots_;
};

} // namespace ark::runtime
