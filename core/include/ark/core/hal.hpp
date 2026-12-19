#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ark_api.h"

namespace ark::core {

struct BindingProfile;
class StaticBridgeTable;

/**
 * Contiguous view of a binary section mapped in virtual address space (or an offline buffer).
 */
struct SectionView {
    std::string name;
    uintptr_t vaddr = 0;        /* Runtime virtual address (or RVA in offline mode) */
    const uint8_t* data = nullptr;
    size_t size = 0;

    [[nodiscard]] bool valid() const noexcept { return data != nullptr && size > 0; }
    [[nodiscard]] bool contains_vaddr(uintptr_t addr) const noexcept {
        return valid() && addr >= vaddr && addr - vaddr < size;
    }
    [[nodiscard]] const uint8_t* vaddr_to_ptr(uintptr_t addr) const noexcept {
        if (!contains_vaddr(addr)) return nullptr;
        return data + (addr - vaddr);
    }
};

/**
 * Abstracts target game binary image across platforms:
 *  - Android: ELF64 mapped libcocos2dcpp.so via dl_iterate_phdr
 *  - iOS:     Mach-O ARM64 main executable via _dyld_image_count / getsectiondata
 *  - Host CI: Offline parsed ELF/Mach-O buffer for unit & regression tests
 */
class IBinaryImage {
public:
    virtual ~IBinaryImage() = default;

    void set_binding_profile(std::shared_ptr<const BindingProfile> profile) {
        std::lock_guard lock(profile_mutex_);
        binding_profile_ = std::move(profile);
    }

    [[nodiscard]] std::shared_ptr<const BindingProfile> binding_profile() const {
        std::lock_guard lock(profile_mutex_);
        return binding_profile_;
    }

    [[nodiscard]] virtual std::string image_name() const = 0;
    [[nodiscard]] virtual std::string build_id() const = 0;
    [[nodiscard]] virtual uintptr_t base_address() const = 0;
    [[nodiscard]] virtual bool supports_native_game_abi() const noexcept { return false; }
    [[nodiscard]] virtual StaticBridgeTable* aot_bridge() const noexcept { return nullptr; }
    [[nodiscard]] virtual StaticBridgeTable* aot_bridge_for_address(uintptr_t) const { return aot_bridge(); }

    [[nodiscard]] virtual std::optional<SectionView> text_section() const = 0;
    [[nodiscard]] virtual std::optional<SectionView> plt_section() const { return std::nullopt; }
    [[nodiscard]] virtual std::optional<SectionView> rodata_section() const = 0;
    [[nodiscard]] virtual std::optional<SectionView> relro_section() const = 0;

    [[nodiscard]] virtual void* find_exported_symbol(std::string_view symbol_name) const = 0;

    /**
     * Resolves the runtime base address of another loaded shared library (e.g. "libfmod.so").
     * Empty or host-matching module_name resolves to this image's base_address().
     */
    [[nodiscard]] virtual uintptr_t find_module_base(std::string_view module_name) const {
        if (module_name.empty() || image_name().find(module_name) != std::string::npos) {
            return base_address();
        }
        return 0;
    }

    /**
     * Resolves an exported symbol from another loaded shared library (or the host image when empty).
     */
    [[nodiscard]] virtual void* find_module_symbol(std::string_view module_name,
                                                   std::string_view symbol_name) const {
        if (module_name.empty() || image_name().find(module_name) != std::string::npos) {
            return find_exported_symbol(symbol_name);
        }
        return nullptr;
    }

    /**
     * Reads a relocated pointer stored at a virtual address inside relro_section().
     * In live memory (Android/iOS), the dynamic linker has already applied relocations, so
     * reading *(const uintptr_t*)ptr yields the live target address.
     * In offline unit tests, the implementation can synthesize relocated targets from .rela.dyn.
     */
    [[nodiscard]] virtual std::optional<uintptr_t> read_relro_pointer(uintptr_t slot_vaddr) const = 0;

    /**
     * Reads pristine (pre-AOT-bridge) executable code bytes at `vaddr` from `text_section()`
     * or `plt_section()`. Platforms that pre-instrument `__TEXT` with an AOT static bridge
     * (e.g. non-jailbreak iOS) override this to restore original 4-byte instruction words from
     * `__ARK_DATA` so signature verification and pristine reads stay transparent.
     */
    [[nodiscard]] virtual bool read_pristine_code(uintptr_t vaddr, uint8_t* out_buf, size_t len) const {
        if (!out_buf || len == 0) return false;
        auto copy_from = [&](const std::optional<SectionView>& sec) -> bool {
            if (!sec || !sec->valid() || !sec->contains_vaddr(vaddr) || len > sec->size - (vaddr - sec->vaddr)) {
                return false;
            }
            const uint8_t* ptr = sec->vaddr_to_ptr(vaddr);
            if (!ptr) return false;
            std::memcpy(out_buf, ptr, len);
            return true;
        };
        return copy_from(text_section()) || copy_from(plt_section());
    }

    /**
     * Reads the logical current 32-bit instruction word at `vaddr` in `text_section()` for
     * code-patch validation. On AOT-instrumented iOS images, reflects live `__ARK_DATA` gate
     * flags and immediate deltas rather than the static `B stub` instruction.
     */
    [[nodiscard]] virtual std::optional<uint32_t> read_effective_code_word(uintptr_t vaddr) const {
        const auto text = text_section();
        if (!text || !text->valid() || (vaddr % sizeof(uint32_t)) != 0 || !text->contains_vaddr(vaddr) ||
            vaddr - text->vaddr > text->size - sizeof(uint32_t)) {
            return std::nullopt;
        }
        uint32_t word = 0;
        std::memcpy(&word, text->vaddr_to_ptr(vaddr), sizeof(word));
        return word;
    }

private:
    mutable std::mutex profile_mutex_;
    std::shared_ptr<const BindingProfile> binding_profile_;
};

/**
 * Supported hooking strategies ordered by iOS non-jailbreak / Android W^X safety.
 */
enum class HookStrategy : uint8_t {
    ShadowVTable = 0, /* Heap-cloned vtable + object vptr swap (100% W^X & iOS non-JB safe) */
    VTableSlot   = 1, /* Patch .data.rel.ro / __DATA_CONST vtable slot (writable remapping) */
    GotPlt       = 2, /* PLT/GOT or Mach-O fishhook symbol rebinding */
    InlineCode   = 3  /* Trampoline code patch (Android/JB-iOS only; blocked on stock iOS W^X) */
};

struct HookHandle {
    uint64_t id = 0;
    HookStrategy strategy = HookStrategy::ShadowVTable;
    void* original_fn = nullptr;

    [[nodiscard]] bool valid() const noexcept { return id != 0 && original_fn != nullptr; }
};

struct CodeWordChange {
    uintptr_t address;
    uint32_t expected;
    uint32_t replacement;
};

class IHookBackend {
public:
    virtual ~IHookBackend() = default;

    [[nodiscard]] virtual bool supports_strategy(HookStrategy strategy) const noexcept = 0;

    /**
     * Replaces a virtual table slot at `vtable_slot_addr` with `replacement_fn`.
     * Writes previous function pointer to `HookHandle::original_fn`.
     */
    virtual HookHandle hook_vtable_slot(void** vtable_slot_addr, void* replacement_fn) = 0;

    /**
     * Installs an inline code detour on `target_fn` redirecting to `replacement_fn`.
     * Returns an executable trampoline in `HookHandle::original_fn`.
     * Supported on Android (arm64-v8a); returns invalid HookHandle on W^X-restricted non-JB iOS.
     */
    virtual HookHandle hook_inline(void* /*target_fn*/, void* /*replacement_fn*/) { return {}; }

    /**
     * Installs an inline code detour on `target_fn` through a race-free indirect dispatch stub
     * backed by `*head_slot`. The backend initializes `*head_slot = trampoline` BEFORE patching
     * `target_fn`, allowing `NativeHookRegistry` to rewire multi-mod hook chains lock-free with
     * zero code re-patching and zero concurrent entry race window.
     */
    virtual HookHandle hook_inline_indirect(void* /*target_fn*/, std::atomic<void*>* /*head_slot*/) {
        return {};
    }

    /**
     * Updates an already-hooked VTable slot pointer in place without allocating a new HookHandle.
     */
    virtual bool patch_vtable_slot_value(void** /*vtable_slot_addr*/, void* /*new_fn*/) { return false; }

    /* Replaces a verified batch of existing instructions on a backend that permits code writes. */
    virtual bool replace_code_words(std::span<const CodeWordChange> /*changes*/) { return false; }

    /**
     * Reverts a previously installed hook.
     */
    virtual bool unhook(const HookHandle& handle) = 0;

    // After all entry points have been disconnected, can the execution
    // environment rule out callers that fetched an old address before removal?
    [[nodiscard]] virtual bool detached_calls_drained() const noexcept { return false; }
};

class ILogger {
public:
    virtual ~ILogger() = default;
    virtual void log(ArkLogLevel level, std::string_view tag, std::string_view message) = 0;
};

class IStorageProvider {
public:
    virtual ~IStorageProvider() = default;

    /* Non-root accessible mods directory (Android: /Android/data/<pkg>/files/mods, iOS: Documents/mods) */
    [[nodiscard]] virtual std::string mods_root_dir() const = 0;
    [[nodiscard]] virtual std::string cache_dir() const = 0;
    [[nodiscard]] virtual std::string logs_dir() const = 0;
    [[nodiscard]] virtual bool file_exists(std::string_view host_path) const = 0;
};

} // namespace ark::core
