#include "vfs_service/vfs_hook_service.hpp"

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>

#include "ark/core/fs_utf8.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "cocos312/game_string.hpp"
#include "game/platform_bindings.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

constexpr std::string_view kHookOwner = "ark:vfs_hooks";
using FullPathFn = bindings::GameStdString (*)(const void* self, const bindings::GameStdString* filename);
using GetStringFromFileFn = bindings::GameStdString (*)(const void* self, const bindings::GameStdString* filename);
using IsFileExistInternalFn = bool (*)(const void* self, const bindings::GameStdString* filepath);

bool& in_vfs_hook_flag() noexcept {
    static thread_local bool flag = false;
    return flag;
}

struct ScopedReentrancyGuard {
    bool prev;
    ScopedReentrancyGuard() noexcept : prev(in_vfs_hook_flag()) { in_vfs_hook_flag() = true; }
    ~ScopedReentrancyGuard() noexcept { in_vfs_hook_flag() = prev; }
};

} // namespace

struct VfsHookService::DetourSlots {
    struct FullPathTag {
        using Service = VfsHookService;
        static bindings::GameStdString invoke(VfsHookService* svc,
                                              FullPathFn orig,
                                              const void* self,
                                              const bindings::GameStdString* filename) {
            if (svc) return svc->handle_full_path(orig, self, filename);
            if (orig) return orig(self, filename);
            bindings::GameStdString empty{};
            std::memset(&empty, 0, sizeof(empty));
            return empty;
        }
    };

    struct IsExistTag {
        using Service = VfsHookService;
        static bool invoke(VfsHookService* svc,
                           IsFileExistInternalFn orig,
                           const void* self,
                           const bindings::GameStdString* filepath) {
            if (svc) return svc->handle_is_exist(orig, self, filepath);
            return orig ? orig(self, filepath) : false;
        }
    };

    using FullPathPool = core::TrampolineSlotPool<
        FullPathTag, bindings::GameStdString(const void*, const bindings::GameStdString*), 8>;
    using IsExistPool = core::TrampolineSlotPool<
        IsExistTag, bool(const void*, const bindings::GameStdString*), 8>;

    FullPathPool::Lease full_path_lease;
    IsExistPool::Lease is_exist_lease;
};

VfsHookService::VfsHookService(const core::IBinaryImage& image,
                               const core::RttiResolver& resolver,
                               core::NativeHookRegistry& hook_registry,
                               core::VirtualFileSystem& vfs,
                               core::ILogger* logger)
    : image_(image),
      resolver_(resolver),
      hook_registry_(hook_registry),
      vfs_(vfs),
      logger_(logger),
      slots_(std::make_unique<DetourSlots>()) {
    vfs_.set_mutation_callback([this]() { (void)purge_game_path_cache(); });
}

VfsHookService::~VfsHookService() {
    vfs_.set_mutation_callback({});
    uninstall();
}

void VfsHookService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "VfsHook", msg);
}

bool VfsHookService::install() {
    if (installed_) return true;

    // 1. Bind host game's libc++ std::string::assign & operator delete
    if (bindings::GameStdStringBridge::bound_assign_fn() == nullptr) {
        void* sym = bindings::find_game_string_assign(image_);
        if (sym) {
            bindings::GameStdStringBridge::bind_assign_fn(
                reinterpret_cast<bindings::GameStdStringBridge::AssignFn>(sym));
            log(ARK_LOG_INFO, "Bound host game libc++ std::string::assign allocator bridge");
        } else {
            log(ARK_LOG_WARN, "Host std::string::assign symbol not exported; long VFS paths (>22B) unavailable");
        }
    }
    if (bindings::GameStdStringBridge::bound_delete_fn() == nullptr) {
        if (void* del = image_.find_exported_symbol(bindings::GameStdStringBridge::kOperatorDeleteSymbol)) {
            bindings::GameStdStringBridge::bind_delete_fn(
                reinterpret_cast<bindings::GameStdStringBridge::DeleteFn>(del));
        }
    }

    const auto* fu = bindings::PlatformBindings(image_).find_file_utils(resolver_);
    if (!fu) {
        log(ARK_LOG_ERROR, "Failed to resolve FileUtils RTTI vtable");
        return false;
    }

    return install_on_vtable(reinterpret_cast<void**>(fu->vtable_vaddr), fu->vfunc_count());
}

bool VfsHookService::install_on_vtable(void** vtable_base, size_t slot_count) {
    if (installed_) return true;
    const auto resolved = bindings::ResolvedBindings::from_image(image_);
    const auto& fu = resolved->file_utils;
    if (!vtable_base || slot_count < fu.expected_slot_count ||
        fu.purge_cached_entries_slot >= slot_count ||
        fu.get_string_from_file_slot >= slot_count ||
        fu.full_path_for_filename_slot >= slot_count ||
        fu.is_file_exist_internal_slot >= slot_count) {
        log(ARK_LOG_ERROR, "FileUtils vtable slot count mismatch (aborting VFS hook to prevent crash)");
        return false;
    }
    if (!hook_registry_.is_vtable_hooking_available()) {
        log(ARK_LOG_WARN, "Hook backend does not support VTableSlot patching; defer to ShadowVTable");
        return false;
    }

    auto fp_lease = DetourSlots::FullPathPool::acquire(this);
    if (!fp_lease) {
        log(ARK_LOG_ERROR, "Exhausted W^X TrampolineSlotPool for VfsHookService::fullPathForFilename");
        return false;
    }

    hits_.store(0, std::memory_order_relaxed);
    misses_.store(0, std::memory_order_relaxed);
    exist_hits_.store(0, std::memory_order_relaxed);

    purge_cached_entries_fn_ = reinterpret_cast<void (*)(void*)>(
        vtable_base[fu.purge_cached_entries_slot]);
    orig_get_string_fn_.store(vtable_base[fu.get_string_from_file_slot], std::memory_order_release);

    // Primary hook: fullPathForFilename
    ArkHookResult full_path_res{};
    if (hook_registry_.hook_vtable_slot(
            kHookOwner,
            &vtable_base[fu.full_path_for_filename_slot],
            fp_lease.fn_ptr(),
            0,
            &full_path_res, fp_lease.next_slot_sink())) {
        full_path_handle_ = full_path_res.handle;
        slots_->full_path_lease = std::move(fp_lease);
    } else {
        log(ARK_LOG_ERROR, "Failed to hook FileUtils::fullPathForFilename");
        return false;
    }

    // Secondary hook: isFileExistInternal
    if (auto ex_lease = DetourSlots::IsExistPool::acquire(this)) {
        ArkHookResult exist_res{};
        if (hook_registry_.hook_vtable_slot(
                kHookOwner,
                &vtable_base[fu.is_file_exist_internal_slot],
                ex_lease.fn_ptr(),
                0,
                &exist_res, ex_lease.next_slot_sink())) {
            is_exist_handle_ = exist_res.handle;
            slots_->is_exist_lease = std::move(ex_lease);
        } else {
            log(ARK_LOG_WARN, "Failed to hook FileUtils::isFileExistInternal; continuing with fullPathForFilename");
        }
    }

    installed_ = true;
    log(ARK_LOG_INFO, "VfsHookService installed on FileUtils vtable (slot[10] + slot[46]) via W^X TrampolineSlotPool");
    return true;
}

void VfsHookService::uninstall() {
    if (!installed_) return;
    if (full_path_handle_ != 0) {
        hook_registry_.unhook(full_path_handle_, kHookOwner);
        full_path_handle_ = 0;
    }
    if (is_exist_handle_ != 0) {
        hook_registry_.unhook(is_exist_handle_, kHookOwner);
        is_exist_handle_ = 0;
    }
    if (slots_) {
        slots_->full_path_lease.release();
        slots_->is_exist_lease.release();
    }
    orig_get_string_fn_.store(nullptr, std::memory_order_release);
    file_utils_instance_.store(nullptr, std::memory_order_release);
    {
        std::lock_guard lock(pre_cb_mutex_);
        pre_resolve_cb_ = nullptr;
        has_pre_resolve_cb_.store(false, std::memory_order_release);
    }
    purge_cached_entries_fn_ = nullptr;
    installed_ = false;
}

void VfsHookService::set_pre_resolve_callback(PreResolveCallback cb) {
    std::lock_guard lock(pre_cb_mutex_);
    has_pre_resolve_cb_.store(static_cast<bool>(cb), std::memory_order_release);
    pre_resolve_cb_ = std::move(cb);
}

bindings::GameStdString VfsHookService::handle_full_path(
    bindings::GameStdString (*orig)(const void*, const bindings::GameStdString*),
    const void* self,
    const bindings::GameStdString* filename) {
    if (self && file_utils_instance_.load(std::memory_order_relaxed) == nullptr) {
        file_utils_instance_.store(const_cast<void*>(self), std::memory_order_release);
    }

    if (!in_vfs_hook_flag() && filename) {
        ScopedReentrancyGuard guard;
        const std::string_view req = filename->view();
        const auto canon = core::VirtualFileSystem::normalize_virtual_path(req);

        if (canon && has_pre_resolve_cb_.load(std::memory_order_acquire)) {
            PreResolveCallback pre_cb;
            {
                std::lock_guard lock(pre_cb_mutex_);
                pre_cb = pre_resolve_cb_;
            }
            if (pre_cb) {
                pre_cb(self, *canon);
            }
        }

        auto resolved = canon ? vfs_.resolve_normalized(*canon) : std::optional<core::VfsResolution>{};
        if (resolved) {
            if (resolved->is_virtual_alias) {
                if (auto hopped = vfs_.resolve(resolved->host_path, false);
                    hopped && !hopped->is_virtual_alias) {
                    bindings::GameStdString out{};
                    if (bindings::GameStdStringBridge::init_from_view(&out, hopped->host_path)) {
                        hits_.fetch_add(1, std::memory_order_relaxed);
                        return out;
                    }
                    log(ARK_LOG_WARN,
                        "Resolved VFS alias hit but GameStdStringBridge could not allocate long path: " +
                            hopped->host_path);
                } else if (orig) {
                    bindings::GameStdString alias_req{};
                    if (bindings::GameStdStringBridge::init_from_view(&alias_req, resolved->host_path)) {
                        bindings::GameStdString out = orig(self, &alias_req);
                        bindings::GameStdStringBridge::destroy(&alias_req);
                        hits_.fetch_add(1, std::memory_order_relaxed);
                        return out;
                    }
                    log(ARK_LOG_WARN,
                        "Resolved VFS virtual alias but GameStdStringBridge could not allocate target path: " +
                            resolved->host_path);
                }
            } else {
                bindings::GameStdString out{};
                if (bindings::GameStdStringBridge::init_from_view(&out, resolved->host_path)) {
                    hits_.fetch_add(1, std::memory_order_relaxed);
                    return out;
                }
                log(ARK_LOG_WARN,
                    "Resolved VFS hit but GameStdStringBridge could not allocate long path: " +
                        resolved->host_path);
            }
        } else {
            misses_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    if (orig) {
        return orig(self, filename);
    }

    bindings::GameStdString empty{};
    std::memset(&empty, 0, sizeof(empty));
    return empty;
}

bool VfsHookService::handle_is_exist(
    bool (*orig)(const void*, const bindings::GameStdString*),
    const void* self,
    const bindings::GameStdString* filepath) {
    if (!in_vfs_hook_flag() && filepath) {
        ScopedReentrancyGuard guard;
        if (auto resolved = vfs_.resolve(filepath->view())) {
            if (!resolved->is_virtual_alias) {
                exist_hits_.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
            if (auto hopped = vfs_.resolve(resolved->host_path, false);
                hopped && !hopped->is_virtual_alias) {
                exist_hits_.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
            if (orig) {
                auto check_orig = [&](std::string_view candidate) -> bool {
                    bindings::GameStdString alias_req{};
                    if (!bindings::GameStdStringBridge::init_from_view(&alias_req, candidate)) {
                        return false;
                    }
                    const bool exists = orig(self, &alias_req);
                    bindings::GameStdStringBridge::destroy(&alias_req);
                    return exists;
                };
                bool exists = check_orig(resolved->host_path);
                if (!exists && !resolved->host_path.starts_with("assets/")) {
                    exists = check_orig("assets/" + resolved->host_path);
                }
                if (exists) {
                    exist_hits_.fetch_add(1, std::memory_order_relaxed);
                }
                return exists;
            }
            return false;
        }
    }
    return orig ? orig(self, filepath) : false;
}

std::optional<std::string> VfsHookService::read_original_string(
    const void* file_utils_self,
    std::string_view asset_path) const {
    const void* inst = file_utils_self ? file_utils_self : file_utils_instance_.load(std::memory_order_acquire);
    auto getter = reinterpret_cast<GetStringFromFileFn>(orig_get_string_fn_.load(std::memory_order_acquire));
    if (!inst || !getter) return std::nullopt;

    bindings::GameStdString req{};
    if (!bindings::GameStdStringBridge::init_from_view(&req, asset_path)) {
        return std::nullopt;
    }

    ScopedReentrancyGuard guard;
    bindings::GameStdString raw = getter(inst, &req);
    std::string copy(raw.view());

    bindings::GameStdStringBridge::destroy(&raw);
    bindings::GameStdStringBridge::destroy(&req);
    return copy;
}

std::optional<std::string> VfsHookService::read_effective_string(std::string_view asset_path) const {
    if (auto resolved = vfs_.resolve(asset_path)) {
        if (resolved->is_virtual_alias) {
            if (auto hopped = vfs_.resolve(resolved->host_path, false);
                hopped && !hopped->is_virtual_alias) {
                std::ifstream ifs(core::path_from_utf8(hopped->host_path), std::ios::binary);
                if (ifs) {
                    std::ostringstream ss;
                    ss << ifs.rdbuf();
                    return ss.str();
                }
            }
            return read_original_string(nullptr, resolved->host_path);
        }
        std::ifstream ifs(core::path_from_utf8(resolved->host_path), std::ios::binary);
        if (ifs) {
            std::ostringstream ss;
            ss << ifs.rdbuf();
            return ss.str();
        }
    }
    return read_original_string(nullptr, asset_path);
}

std::optional<std::string> VfsHookService::resolve_host_path(std::string_view asset_path) const {
    if (asset_path.empty()) return std::nullopt;
    std::error_code ec;
    std::string query_path(asset_path);
    if (auto resolved = vfs_.resolve(asset_path)) {
        if (resolved->is_virtual_alias) {
            if (auto hopped = vfs_.resolve(resolved->host_path, false);
                hopped && !hopped->is_virtual_alias &&
                !hopped->host_path.empty() &&
                std::filesystem::is_regular_file(core::path_from_utf8(hopped->host_path), ec)) {
                return hopped->host_path;
            }
            query_path = resolved->host_path;
        } else if (!resolved->host_path.empty() &&
                   std::filesystem::is_regular_file(core::path_from_utf8(resolved->host_path), ec)) {
            return resolved->host_path;
        }
    }

    void* inst = file_utils_instance_.load(std::memory_order_acquire);
    FullPathFn orig = slots_ ? slots_->full_path_lease.load_next() : nullptr;
    if (!inst || !orig) return std::nullopt;

    bindings::GameStdString req{};
    if (!bindings::GameStdStringBridge::init_from_view(&req, query_path)) {
        return std::nullopt;
    }

    ScopedReentrancyGuard guard;
    bindings::GameStdString raw = orig(inst, &req);
    std::string candidate(raw.view());
    bindings::GameStdStringBridge::destroy(&raw);
    bindings::GameStdStringBridge::destroy(&req);

    if (!candidate.empty() && candidate.front() == '/' &&
        std::filesystem::is_regular_file(core::path_from_utf8(candidate), ec)) {
        return candidate;
    }
    return std::nullopt;
}

bool VfsHookService::is_file_exist(std::string_view asset_path) const {
    if (asset_path.empty()) return false;
    std::string query_path(asset_path);
    if (auto resolved = vfs_.resolve(asset_path)) {
        if (!resolved->is_virtual_alias) {
            return true;
        }
        if (auto hopped = vfs_.resolve(resolved->host_path, false);
            hopped && !hopped->is_virtual_alias) {
            return true;
        }
        query_path = resolved->host_path;
    }

    void* inst = file_utils_instance_.load(std::memory_order_acquire);
    IsFileExistInternalFn orig = slots_ ? slots_->is_exist_lease.load_next() : nullptr;
    if (inst && orig) {
        ScopedReentrancyGuard guard;
        auto probe = [&](std::string_view cand) -> bool {
            bindings::GameStdString req{};
            if (!bindings::GameStdStringBridge::init_from_view(&req, cand)) {
                return false;
            }
            const bool exists = orig(inst, &req);
            bindings::GameStdStringBridge::destroy(&req);
            return exists;
        };
        if (probe(query_path)) return true;
        if (!query_path.starts_with("assets/") && probe("assets/" + query_path)) {
            return true;
        }
    }
    return resolve_host_path(query_path).has_value();
}

bool VfsHookService::has_native_file_utils() const noexcept {
    return installed_ &&
           file_utils_instance_.load(std::memory_order_acquire) != nullptr &&
           slots_ != nullptr &&
           slots_->is_exist_lease.load_next() != nullptr;
}

std::optional<std::string> VfsHookService::resolve_mod_private_asset(
    std::string_view mod_id, std::string_view rel_path) const {
    if (mod_id.empty() || rel_path.empty()) return std::nullopt;
    std::string clean(rel_path);
    for (char& c : clean) {
        if (c == '\\') c = '/';
    }
    while (!clean.empty() && clean.front() == '/') clean.erase(clean.begin());
    const std::string prefix = std::string(mod_id) + "/";
    if (clean.starts_with(prefix)) {
        return resolve_host_path(clean);
    }
    if (clean.starts_with("assets/")) {
        clean.erase(0, 7);
        if (clean.starts_with(prefix)) {
            return resolve_host_path(clean);
        }
    }
    return resolve_host_path(prefix + clean);
}

bool VfsHookService::purge_game_path_cache() {
    vfs_.invalidate_caches();
    void* inst = file_utils_instance_.load(std::memory_order_acquire);
    if (!inst || !purge_cached_entries_fn_) return false;
    purge_cached_entries_fn_(inst);
    return true;
}

bool VfsHookService::is_valid_scope(std::string_view scope) noexcept {
    if (scope.empty() || scope.size() > 64) return false;
    for (unsigned char c : scope) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

bool VfsHookService::mount_file_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                                       std::string_view virtual_path, std::string_view host_file_path) {
    return vfs_.mount_file_scoped(mod_id, scope, priority, virtual_path, std::string(host_file_path));
}

bool VfsHookService::mount_dir_scoped(std::string_view mod_id, std::string_view scope, int32_t priority,
                                      std::string_view virtual_prefix, std::string_view host_dir_path) {
    return vfs_.mount_dir_scoped(mod_id, scope, priority, virtual_prefix, std::string(host_dir_path));
}

bool VfsHookService::unmount_scoped(std::string_view mod_id, std::string_view scope) {
    if (mod_id.empty() || !is_valid_scope(scope)) return false;
    vfs_.unmount_mod(std::string(mod_id) + ":" + std::string(scope));
    purge_game_path_cache();
    return true;
}

std::optional<uint64_t> VfsHookService::add_rewrite_rule_scoped(std::string_view mod_id,
                                                                std::string_view scope,
                                                                core::VfsRewriteRuleSpec spec,
                                                                std::string* out_err) {
    if (mod_id.empty()) {
        if (out_err) *out_err = "VFS caller mod_id missing";
        return std::nullopt;
    }
    if (!is_valid_scope(scope)) {
        if (out_err) *out_err = "Invalid VFS rewrite scope";
        return std::nullopt;
    }
    spec.mod_id = std::string(mod_id) + ":" + std::string(scope);
    const uint64_t id = vfs_.add_rewrite_rule(std::move(spec), out_err);
    if (id == 0) return std::nullopt;
    purge_game_path_cache();
    return id;
}

bool VfsHookService::remove_rewrite_rule(std::string_view mod_id, uint64_t rule_id) {
    if (mod_id.empty() || rule_id == 0) return false;
    const bool removed = vfs_.remove_rewrite_rule(mod_id, rule_id);
    if (removed) purge_game_path_cache();
    return removed;
}

size_t VfsHookService::clear_rewrite_scope(std::string_view mod_id, std::string_view scope) {
    if (mod_id.empty()) return 0;
    std::string owner(mod_id);
    if (!scope.empty()) {
        if (!is_valid_scope(scope)) return 0;
        owner += ":";
        owner += scope;
    }
    const size_t removed = vfs_.clear_rewrite_scope(owner);
    if (removed > 0) purge_game_path_cache();
    return removed;
}

std::vector<std::string> VfsHookService::list_assets(std::string_view prefix,
                                                     const core::VfsListOptions& opts) const {
    return vfs_.list_assets(prefix, opts);
}

VfsHookStats VfsHookService::stats() const noexcept {
    return VfsHookStats{
        hits_.load(std::memory_order_relaxed),
        misses_.load(std::memory_order_relaxed),
        exist_hits_.load(std::memory_order_relaxed),
        full_path_handle_ != 0,
        is_exist_handle_ != 0,
    };
}

} // namespace ark::runtime
