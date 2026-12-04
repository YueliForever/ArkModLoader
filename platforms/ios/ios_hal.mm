#if defined(__APPLE__) && defined(__MACH__)

#include "ios_hal.hpp"

#include <Foundation/Foundation.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/vm_prot.h>
#include <os/log.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ark::ios {
namespace {

std::string uuid_to_hex(const uint8_t uuid[16]) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (int i = 0; i < 16; ++i) {
        out.push_back(kHex[(uuid[i] >> 4) & 0xF]);
        out.push_back(kHex[uuid[i] & 0xF]);
    }
    return out;
}

std::string extract_macho_uuid(const mach_header_64* header) {
    if (!header || header->magic != MH_MAGIC_64) return {};
    const uint8_t* cmd_ptr = reinterpret_cast<const uint8_t*>(header + 1);
    for (uint32_t i = 0; i < header->ncmds; ++i) {
        const auto* lc = reinterpret_cast<const load_command*>(cmd_ptr);
        if (lc->cmdsize < sizeof(load_command)) break;
        if (lc->cmd == LC_UUID && lc->cmdsize >= sizeof(uuid_command)) {
            const auto* ucmd = reinterpret_cast<const uuid_command*>(cmd_ptr);
            return uuid_to_hex(ucmd->uuid);
        }
        cmd_ptr += lc->cmdsize;
    }
    return {};
}

const char* level_label(ArkLogLevel level) noexcept {
    switch (level) {
        case ARK_LOG_DEBUG: return "D";
        case ARK_LOG_INFO:  return "I";
        case ARK_LOG_WARN:  return "W";
        case ARK_LOG_ERROR: return "E";
        default:            return "I";
    }
}

os_log_type_t level_to_os_log_type(ArkLogLevel level) noexcept {
    switch (level) {
        case ARK_LOG_DEBUG: return OS_LOG_TYPE_DEBUG;
        case ARK_LOG_INFO:  return OS_LOG_TYPE_INFO;
        case ARK_LOG_WARN:  return OS_LOG_TYPE_DEFAULT;
        case ARK_LOG_ERROR: return OS_LOG_TYPE_ERROR;
        default:            return OS_LOG_TYPE_DEFAULT;
    }
}

class MachOBinaryImage final : public core::IBinaryImage {
public:
    core::StaticBridgeTable* aot_bridge() const noexcept override {
        return static_bridge_ && static_bridge_->valid() ? static_bridge_.get() : nullptr;
    }

    explicit MachOBinaryImage(std::shared_ptr<core::StaticBridgeTable> static_bridge)
        : static_bridge_(std::move(static_bridge)) {
        discover_main_executable();
    }

    std::string image_name() const override { return image_name_; }
    std::string build_id() const override { return uuid_; }
    uintptr_t base_address() const override { return base_addr_; }
    bool supports_native_game_abi() const noexcept override { return base_addr_ != 0; }

    std::optional<core::SectionView> text_section() const override {
        return text_.valid() ? std::optional<core::SectionView>(text_) : std::nullopt;
    }

    std::optional<core::SectionView> plt_section() const override {
        return stubs_.valid() ? std::optional<core::SectionView>(stubs_) : std::nullopt;
    }

    std::optional<core::SectionView> rodata_section() const override {
        return rodata_.valid() ? std::optional<core::SectionView>(rodata_) : std::nullopt;
    }

    std::optional<core::SectionView> relro_section() const override {
        return relro_.valid() ? std::optional<core::SectionView>(relro_) : std::nullopt;
    }

    void* find_exported_symbol(std::string_view symbol_name) const override {
        if (symbol_name.empty()) return nullptr;
        std::string sym(symbol_name);
        if (void* fn = dlsym(RTLD_DEFAULT, sym.c_str())) {
            return fn;
        }
        return dlsym(RTLD_MAIN_ONLY, sym.c_str());
    }

    uintptr_t find_module_base(std::string_view module_name) const override {
        if (module_name.empty() || image_name_.find(module_name) != std::string::npos) {
            return base_addr_;
        }
        const uint32_t count = _dyld_image_count();
        for (uint32_t i = 0; i < count; ++i) {
            const char* name = _dyld_get_image_name(i);
            if (name && std::string_view(name).find(module_name) != std::string_view::npos) {
                return reinterpret_cast<uintptr_t>(_dyld_get_image_header(i));
            }
        }
        return 0;
    }

    void* find_module_symbol(std::string_view module_name,
                             std::string_view symbol_name) const override {
        if (symbol_name.empty()) return nullptr;
        if (module_name.empty() || image_name_.find(module_name) != std::string::npos) {
            return find_exported_symbol(symbol_name);
        }
        const uint32_t count = _dyld_image_count();
        for (uint32_t i = 0; i < count; ++i) {
            const char* name = _dyld_get_image_name(i);
            if (name && std::string_view(name).find(module_name) != std::string_view::npos) {
                void* handle = dlopen(name, RTLD_NOLOAD | RTLD_LAZY);
                if (handle) {
                    void* sym = dlsym(handle, std::string(symbol_name).c_str());
                    dlclose(handle);
                    if (sym) return sym;
                }
            }
        }
        return dlsym(RTLD_DEFAULT, std::string(symbol_name).c_str());
    }

    std::optional<uintptr_t> read_relro_pointer(uintptr_t slot_vaddr) const override {
        if (!relro_.contains_vaddr(slot_vaddr) ||
            (slot_vaddr + sizeof(uintptr_t)) > (relro_.vaddr + relro_.size)) {
            return std::nullopt;
        }
        uintptr_t val = 0;
        std::memcpy(&val, reinterpret_cast<const void*>(slot_vaddr), sizeof(val));
        return val;
    }

    bool read_pristine_code(uintptr_t vaddr, uint8_t* out_buf, size_t len) const override {
        if (!core::IBinaryImage::read_pristine_code(vaddr, out_buf, len)) {
            return false;
        }
        if (static_bridge_ && static_bridge_->valid()) {
            static_bridge_->overlay_pristine_code(vaddr, out_buf, len);
        }
        return true;
    }

    std::optional<uint32_t> read_effective_code_word(uintptr_t vaddr) const override {
        if (static_bridge_ && static_bridge_->valid()) {
            if (auto eff = static_bridge_->read_effective_code_word(vaddr)) {
                return eff;
            }
        }
        return core::IBinaryImage::read_effective_code_word(vaddr);
    }

private:
    void discover_main_executable() {
        const auto* header = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(0));
        if (!header || header->magic != MH_MAGIC_64) return;
        const char* name = _dyld_get_image_name(0);
        image_name_ = name ? name : "Arc-mobile";
        base_addr_ = reinterpret_cast<uintptr_t>(header);
        uuid_ = extract_macho_uuid(header);

        unsigned long sz = 0;
        if (uint8_t* p = getsectiondata(header, "__TEXT", "__text", &sz); p && sz > 0) {
            text_ = core::SectionView{"__TEXT,__text", reinterpret_cast<uintptr_t>(p), p, sz};
        }
        if (uint8_t* p = getsectiondata(header, "__TEXT", "__stubs", &sz); p && sz > 0) {
            stubs_ = core::SectionView{"__TEXT,__stubs", reinterpret_cast<uintptr_t>(p), p, sz};
        }

        // Expose contiguous __TEXT,__const + __TEXT,__cstring (Itanium _ZTS names live in __TEXT,__const
        // and string literals in __TEXT,__cstring; both reside consecutively inside __TEXT).
        unsigned long const_sz = 0;
        unsigned long cstr_sz = 0;
        uint8_t* const_p = getsectiondata(header, "__TEXT", "__const", &const_sz);
        uint8_t* cstr_p = getsectiondata(header, "__TEXT", "__cstring", &cstr_sz);
        if (const_p && const_sz > 0 && cstr_p && cstr_sz > 0) {
            const uintptr_t s1 = reinterpret_cast<uintptr_t>(const_p);
            const uintptr_t e1 = s1 + const_sz;
            const uintptr_t s2 = reinterpret_cast<uintptr_t>(cstr_p);
            const uintptr_t e2 = s2 + cstr_sz;
            const uintptr_t lo = std::min(s1, s2);
            const uintptr_t hi = std::max(e1, e2);
            // Only merge if both sections are within the same __TEXT span (no large hole).
            if (hi - lo <= (const_sz + cstr_sz + 0x100000u)) {
                rodata_ = core::SectionView{
                    "__TEXT,__const+__cstring",
                    lo,
                    reinterpret_cast<const uint8_t*>(lo),
                    static_cast<size_t>(hi - lo),
                };
            } else {
                rodata_ = core::SectionView{"__TEXT,__const", s1, const_p, const_sz};
            }
        } else if (const_p && const_sz > 0) {
            rodata_ = core::SectionView{"__TEXT,__const", reinterpret_cast<uintptr_t>(const_p), const_p, const_sz};
        } else if (cstr_p && cstr_sz > 0) {
            rodata_ = core::SectionView{"__TEXT,__cstring", reinterpret_cast<uintptr_t>(cstr_p), cstr_p, cstr_sz};
        }

        // Newer iOS builds (7.3.1+) place vtables/typeinfo in __DATA_CONST,__const;
        // older builds (6.15.0) have no __DATA_CONST segment and place them in __DATA,__const.
        if (uint8_t* p = getsectiondata(header, "__DATA_CONST", "__const", &sz); p && sz > 0) {
            relro_ = core::SectionView{"__DATA_CONST,__const", reinterpret_cast<uintptr_t>(p), p, sz};
        } else if (uint8_t* p2 = getsectiondata(header, "__DATA", "__const", &sz); p2 && sz > 0) {
            relro_ = core::SectionView{"__DATA,__const", reinterpret_cast<uintptr_t>(p2), p2, sz};
        }
    }

    std::string image_name_;
    std::string uuid_;
    uintptr_t base_addr_ = 0;
    core::SectionView text_;
    core::SectionView stubs_;
    core::SectionView rodata_;
    core::SectionView relro_;
    std::shared_ptr<core::StaticBridgeTable> static_bridge_;
};

/**
 * Stock non-jailbreak iOS W^X-safe hook backend.
 *
 * - Always supports VTableSlot (remaps __DATA_CONST/__DATA data pages RW via Mach vm_protect,
 *   never RWX), ShadowVTable (heap vptr swap), and GotPlt.
 * - When `ark_patcher.py patch-ipa` has pre-instrumented the executable with an AOT Static Bridge
 *   (`__ARK_TEXT` RX + `__ARK_DATA` RW), also enables InlineCode (`hook_inline_indirect` /
 *   `hook_inline`) and `replace_code_words` purely via atomic RW writes into `__ARK_DATA`
 *   (zero runtime executable code writes, 100% Apple W^X compliant).
 * - Falls back cleanly to VTable-only mode when `__ARK_DATA` is absent.
 */
class IosHookBackend final : public core::IHookBackend {
public:
    explicit IosHookBackend(std::shared_ptr<core::StaticBridgeTable> static_bridge)
        : static_bridge_(std::move(static_bridge)) {}

    bool supports_strategy(core::HookStrategy strategy) const noexcept override {
        if (strategy == core::HookStrategy::InlineCode) {
            return static_bridge_ != nullptr && static_bridge_->valid();
        }
        return strategy == core::HookStrategy::ShadowVTable ||
               strategy == core::HookStrategy::VTableSlot ||
               strategy == core::HookStrategy::GotPlt;
    }

    core::HookHandle hook_vtable_slot(void** vtable_slot_addr, void* replacement_fn) override {
        if (!vtable_slot_addr || !replacement_fn) return {};

        std::lock_guard lock(mutex_);
        if (!make_data_page_writable(vtable_slot_addr)) {
            return {};
        }

        void* orig = __atomic_exchange_n(vtable_slot_addr, replacement_fn, __ATOMIC_ACQ_REL);
        const uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
        records_.emplace(id, HookRecord{vtable_slot_addr, orig});
        return core::HookHandle{id, core::HookStrategy::VTableSlot, orig};
    }

    core::HookHandle hook_inline_indirect(void* target_fn, std::atomic<void*>* head_slot) override {
        if (!static_bridge_ || !static_bridge_->valid() || !target_fn || !head_slot) return {};
        std::lock_guard lock(mutex_);
        const auto tramp = static_bridge_->install_inline_indirect(target_fn, head_slot);
        if (!tramp) return {};
        const uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
        inline_records_.emplace(id, InlineHookRecord{target_fn, nullptr});
        return core::HookHandle{id, core::HookStrategy::InlineCode, *tramp};
    }

    core::HookHandle hook_inline(void* target_fn, void* replacement_fn) override {
        if (!static_bridge_ || !static_bridge_->valid() || !target_fn || !replacement_fn) return {};
        std::lock_guard lock(mutex_);
        auto owned_slot = std::make_unique<std::atomic<void*>>(nullptr);
        const auto tramp = static_bridge_->install_inline_indirect(target_fn, owned_slot.get());
        if (!tramp) return {};
        owned_slot->store(replacement_fn, std::memory_order_release);
        const uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
        inline_records_.emplace(id, InlineHookRecord{target_fn, std::move(owned_slot)});
        return core::HookHandle{id, core::HookStrategy::InlineCode, *tramp};
    }

    bool replace_code_words(std::span<const core::CodeWordChange> changes) override {
        if (!static_bridge_ || !static_bridge_->valid()) return false;
        std::lock_guard lock(mutex_);
        return static_bridge_->replace_code_words(changes);
    }

    bool patch_vtable_slot_value(void** vtable_slot_addr, void* new_fn) override {
        if (!vtable_slot_addr || !new_fn) return false;
        std::lock_guard lock(mutex_);
        if (!make_data_page_writable(vtable_slot_addr)) {
            return false;
        }
        __atomic_store_n(vtable_slot_addr, new_fn, __ATOMIC_RELEASE);
        return true;
    }

    bool unhook(const core::HookHandle& handle) override {
        if (!handle.valid()) return false;
        std::lock_guard lock(mutex_);
        if (handle.strategy == core::HookStrategy::InlineCode) {
            const auto it = inline_records_.find(handle.id);
            if (it == inline_records_.end()) return false;
            if (static_bridge_ && static_bridge_->valid()) {
                (void)static_bridge_->clear_inline_slot(it->second.target_fn);
            }
            if (it->second.owned_slot) {
                it->second.owned_slot->store(handle.original_fn, std::memory_order_release);
                retired_inline_slots_.push_back(std::move(it->second.owned_slot));
            }
            inline_records_.erase(it);
            return true;
        }
        if (handle.strategy != core::HookStrategy::VTableSlot) {
            return false;
        }
        const auto it = records_.find(handle.id);
        if (it == records_.end()) return false;
        const HookRecord rec = it->second;
        if (!make_data_page_writable(rec.slot)) {
            return false;
        }
        __atomic_store_n(rec.slot, rec.original_fn, __ATOMIC_RELEASE);
        records_.erase(it);
        return true;
    }

private:
    struct HookRecord {
        void** slot = nullptr;
        void* original_fn = nullptr;
    };

    struct InlineHookRecord {
        void* target_fn = nullptr;
        std::unique_ptr<std::atomic<void*>> owned_slot;
    };

    static bool make_data_page_writable(void* addr) noexcept {
        const long raw_ps = sysconf(_SC_PAGESIZE);
        const size_t page_size = (raw_ps > 0) ? static_cast<size_t>(raw_ps) : 16384u;
        const vm_address_t page =
            static_cast<vm_address_t>(reinterpret_cast<uintptr_t>(addr) & ~(page_size - 1u));
        const vm_size_t len = page_size;
        kern_return_t kr = vm_protect(mach_task_self(), page, len, FALSE, VM_PROT_READ | VM_PROT_WRITE);
        if (kr == KERN_SUCCESS) return true;
        // Fallback for strict __DATA_CONST mappings: copy-on-write data remap (still W^X: never X).
        kr = vm_protect(mach_task_self(), page, len, FALSE,
                        VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
        return kr == KERN_SUCCESS;
    }

    std::shared_ptr<core::StaticBridgeTable> static_bridge_;
    std::mutex mutex_;
    std::atomic<uint64_t> next_id_{1};
    std::unordered_map<uint64_t, HookRecord> records_;
    std::unordered_map<uint64_t, InlineHookRecord> inline_records_;
    std::vector<std::unique_ptr<std::atomic<void*>>> retired_inline_slots_;
};

class IosLogger final : public core::ILogger {
public:
    explicit IosLogger(std::string logs_dir) : logs_dir_(std::move(logs_dir)) {
        os_log_handle_ = os_log_create("com.arkmodloader.ios", "runtime");
        if (!logs_dir_.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(logs_dir_, ec);
            log_path_ = logs_dir_ + "/arkloader.log";
            rotate_if_oversized();
        }
    }

    void log(ArkLogLevel level, std::string_view tag, std::string_view msg) override {
        os_log_with_type(os_log_handle_ ? os_log_handle_ : OS_LOG_DEFAULT,
                         level_to_os_log_type(level),
                         "[%{public}.*s] %{public}.*s",
                         static_cast<int>(tag.size()), tag.data(),
                         static_cast<int>(msg.size()), msg.data());

        if (log_path_.empty()) return;
        std::lock_guard lock(file_mutex_);
        if (bytes_written_ >= kMaxLogBytes) {
            rotate_if_oversized();
            bytes_written_ = 0;
        }
        std::ofstream ofs(log_path_, std::ios::app);
        if (!ofs.is_open()) return;

        std::time_t now = std::time(nullptr);
        std::tm tm_buf{};
        localtime_r(&now, &tm_buf);
        char ts[32]{};
        std::snprintf(ts, sizeof(ts), "%02d:%02d:%02d", tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
        ofs << ts << " [" << level_label(level) << "/" << tag << "] " << msg << '\n';
        bytes_written_ += tag.size() + msg.size() + 16u;
    }

private:
    static constexpr size_t kMaxLogBytes = 2u * 1024u * 1024u;

    void rotate_if_oversized() {
        if (log_path_.empty()) return;
        std::error_code ec;
        const auto sz = std::filesystem::file_size(log_path_, ec);
        if (!ec && sz >= kMaxLogBytes) {
            const std::string prev = logs_dir_ + "/arkloader.prev.log";
            std::filesystem::remove(prev, ec);
            ec.clear();
            std::filesystem::rename(log_path_, prev, ec);
        }
    }

    std::string logs_dir_;
    std::string log_path_;
    os_log_t os_log_handle_ = nullptr;
    std::mutex file_mutex_;
    size_t bytes_written_ = 0;
};

class IosStorageProvider final : public core::IStorageProvider {
public:
    explicit IosStorageProvider(std::string base_dir) : base_dir_(std::move(base_dir)) {}

    std::string mods_root_dir() const override { return base_dir_ + "/mods"; }
    std::string cache_dir() const override { return base_dir_ + "/cache"; }
    std::string logs_dir() const override { return base_dir_ + "/logs"; }

    bool file_exists(std::string_view host_path) const override {
        std::string p(host_path);
        struct stat st{};
        return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

private:
    std::string base_dir_;
};

} // namespace

std::shared_ptr<core::StaticBridgeTable> discover_ios_static_bridge() {
    const auto* header = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(0));
    if (!header || header->magic != MH_MAGIC_64) return nullptr;

    unsigned long sz = 0;
    uint8_t* data_ptr = getsectiondata(header, "__ARK_DATA", "__ark_bridge", &sz);
    if (!data_ptr || sz < sizeof(core::ArkStaticBridgeHeaderV1)) {
        return nullptr;
    }

    auto table = std::make_shared<core::StaticBridgeTable>();
    const std::string uuid = extract_macho_uuid(header);
    if (!table->bind(reinterpret_cast<uintptr_t>(header), data_ptr, static_cast<size_t>(sz), uuid, core::kStaticBridgeMachO)) {
        os_log_error(OS_LOG_DEFAULT,
                     "[ArkModLoader/iOS] Found __ARK_DATA,__ark_bridge (%lu B) but header validation failed",
                     sz);
        return nullptr;
    }

    os_log(OS_LOG_DEFAULT,
           "[ArkModLoader/iOS] AOT Static Bridge active (W^X-safe): inline=%zu gates=%zu imm=%zu",
           table->inline_count(),
           table->gate_count(),
           table->imm_count());
    return table;
}

std::unique_ptr<core::IBinaryImage> create_macho_binary_image(
    std::shared_ptr<core::StaticBridgeTable> static_bridge) {
    if (!static_bridge) {
        static_bridge = discover_ios_static_bridge();
    }
    return std::make_unique<MachOBinaryImage>(std::move(static_bridge));
}

std::unique_ptr<core::IHookBackend> create_ios_hook_backend(
    std::shared_ptr<core::StaticBridgeTable> static_bridge) {
    if (!static_bridge) {
        static_bridge = discover_ios_static_bridge();
    }
    return std::make_unique<IosHookBackend>(std::move(static_bridge));
}

std::unique_ptr<core::ILogger> create_ios_logger(const std::string& logs_dir) {
    return std::make_unique<IosLogger>(logs_dir);
}

std::unique_ptr<core::IStorageProvider> create_ios_storage(const std::string& base_dir) {
    return std::make_unique<IosStorageProvider>(base_dir);
}

} // namespace ark::ios

#endif // __APPLE__ && __MACH__
