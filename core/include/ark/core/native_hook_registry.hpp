#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark/core/shadow_vtable_manager.hpp"
#include "ark_api.h"

namespace ark::core {

struct HookDiagnosticEntry {
    uint64_t handle = 0;
    std::string owner_mod_id;
    ArkHookKind kind = ARK_HOOK_VTABLE_SLOT;
    uintptr_t target_addr = 0;
    int32_t priority = 0;
    size_t chain_length = 0;
    size_t chain_position = 0;
    bool uses_indirect_stub = false;
};

template <typename Fn>
inline Fn load_chained_next_slot(void* const* slot) noexcept {
    if (!slot) return nullptr;
    auto* atomic_cell = reinterpret_cast<const std::atomic<void*>*>(slot);
    return reinterpret_cast<Fn>(atomic_cell->load(std::memory_order_acquire));
}

template <typename Fn>
inline Fn load_chained_next(const std::atomic<void* const*>& next_slot_atomic) noexcept {
    return load_chained_next_slot<Fn>(next_slot_atomic.load(std::memory_order_acquire));
}

/**
 * Shared Multi-Mod & Internal-Service Native Hook Chaining Registry.
 *
 * Solves two fundamental limitations of single-owner hooks:
 *  1. Multiple Mods & Loader services can hook the SAME VTable slot or inline target RVA/address
 *     in deterministic priority order (higher priority runs outermost; ties preserve registration order).
 *  2. On first inline hook, the pristine 16-byte prologue is captured and cached. Subsequent callers
 *     supplying `expected_16_bytes` verify against those cached pristine bytes instead of failing
 *     because an earlier Mod already patched the entry point.
 *
 * Lock-free hot path:
 *  - Each installed hook receives a stable `void* const* next_fn_slot` backed by a heap-allocated
 *    `std::atomic<void*>` cell updated atomically whenever the chain changes.
 *  - On backends supporting `hook_inline_indirect` (Android ARM64), inline targets patch ONCE to an
 *    indirect dispatch stub; adding/removing hooks updates `head_slot` with a single atomic store.
 */
class NativeHookRegistry {
public:
    NativeHookRegistry(const IBinaryImage* image, IHookBackend* backend, ILogger* logger = nullptr);
    ~NativeHookRegistry();

    NativeHookRegistry(const NativeHookRegistry&) = delete;
    NativeHookRegistry& operator=(const NativeHookRegistry&) = delete;

    void set_inline_hooking_enabled(bool enabled) noexcept;
    void set_safe_mode_code_patching_enabled(bool enabled) noexcept;
    void set_safe_mode_essential_inline_hooking_enabled(bool enabled) noexcept;
    [[nodiscard]] const IBinaryImage* image() const noexcept { return image_; }
    [[nodiscard]] bool is_inline_hooking_available() const noexcept;
    [[nodiscard]] bool is_safe_mode_essential_inline_hooking_available() const noexcept;
    [[nodiscard]] bool is_vtable_hooking_available() const noexcept;
    [[nodiscard]] bool is_code_patching_available() const noexcept;
    [[nodiscard]] bool is_safe_mode_code_patching_available() const noexcept;
    [[nodiscard]] ShadowVTableManager& shadow_vtables() noexcept { return shadow_vtables_; }
    bool replace_code_words(std::span<const CodeWordChange> changes);
    bool replace_code_words(std::span<const CodeWordChange> changes, bool safe_mode_required);

    /**
     * Chains a VTable slot hook owned by `owner_mod_id`.
     * Works identically on ARM64 real devices, x86_64 Houdini emulators, and non-JB iOS.
     */
    bool hook_vtable_slot(std::string_view owner_mod_id,
                          void** vtable_slot_addr,
                          void* detour_fn,
                          int32_t priority,
                          ArkHookResult* out_result,
                          std::atomic<void* const*>* publish_next_slot = nullptr);

    /**
     * Chains a signature-verified inline hook owned by `owner_mod_id`.
     * - When `is_rva == true`, resolves `image->base_address() + rva_or_addr`.
     * - When `expected_16_bytes != nullptr`, verifies against cached pristine bytes (if already
     *   hooked) or live binary/section bytes (on first hook) before patching.
     */
    bool hook_inline_verified(std::string_view owner_mod_id,
                              uintptr_t rva_or_addr,
                              bool is_rva,
                              const uint8_t* expected_16_bytes,
                              void* detour_fn,
                              int32_t priority,
                              ArkHookResult* out_result,
                              std::atomic<void* const*>* publish_next_slot = nullptr);

    /**
     * Same as `hook_inline_verified`, but also permitted in CrashGuard Safe Mode when
     * `safe_mode_essential_inline_enabled_` is active (e.g. FMOD VFS audio redirection
     * for stripped-asset APKs so they do not crash-loop in Safe Mode).
     */
    bool hook_inline_essential(std::string_view owner_mod_id,
                               uintptr_t rva_or_addr,
                               bool is_rva,
                               const uint8_t* expected_16_bytes,
                               void* detour_fn,
                               int32_t priority,
                               ArkHookResult* out_result,
                               std::atomic<void* const*>* publish_next_slot = nullptr);

    /**
     * Resolves a named internal binding using the active profile and pristine prologue.
     */
    [[nodiscard]] std::optional<uintptr_t> resolve_verified_entry(const VerifiedEntry& entry) const;

    /**
     * Installs a named internal binding using the active profile.
     */
    bool hook_inline_verified(std::string_view owner_mod_id,
                              const VerifiedEntry& entry,
                              void* detour_fn,
                              int32_t priority,
                              ArkHookResult* out_result,
                              std::atomic<void* const*>* publish_next_slot = nullptr);

    /**
     * Reads `len` bytes starting at `target_addr`, transparently substituting cached pristine
     * bytes for any byte ranges covered by active inline hooks.
     */
    bool read_pristine_bytes(uintptr_t target_addr, uint8_t* out_buf, size_t len) const;

    /**
     * Unhooks a single registration. If `requester_mod_id` is non-empty, enforces ownership.
     */
    bool unhook(uint64_t handle, std::string_view requester_mod_id = {});

    /**
     * Unhooks all VTable and inline hooks registered by `owner_mod_id`.
     */
    size_t unregister_mod(std::string_view owner_mod_id);

    /**
     * Unhooks all active chains and restores patched bytes/slots (called during Loader shutdown).
     */
    void shutdown_all();

    [[nodiscard]] size_t active_hook_count() const;
    [[nodiscard]] size_t active_vtable_chain_count() const;
    [[nodiscard]] size_t active_inline_chain_count() const;
    [[nodiscard]] std::vector<HookDiagnosticEntry> list_active_hooks() const;

private:
    struct ChainEntry {
        uint64_t handle = 0;
        uint64_t seq = 0;
        std::string owner_mod_id;
        int32_t priority = 0;
        void* detour_fn = nullptr;
        std::unique_ptr<std::atomic<void*>> next_slot;
    };

    struct VTableChain {
        void** slot_addr = nullptr;
        HookHandle backend_handle{};
        void* true_original = nullptr;
        std::vector<std::unique_ptr<ChainEntry>> entries;
    };

    struct InlineChain {
        uintptr_t target_addr = 0;
        HookHandle backend_handle{};
        void* true_original = nullptr;
        bool uses_indirect_stub = false;
        std::unique_ptr<std::atomic<void*>> head_slot;
        std::array<uint8_t, 16> pristine_bytes{};
        bool has_pristine_bytes = false;
        std::vector<std::unique_ptr<ChainEntry>> entries;
    };

    struct HandleIndex {
        ArkHookKind kind = ARK_HOOK_VTABLE_SLOT;
        uintptr_t target_key = 0;
        std::string owner_mod_id;
    };

    bool hook_inline_verified_impl(std::string_view owner_mod_id,
                                   uintptr_t rva_or_addr,
                                   bool is_rva,
                                   const uint8_t* expected_16_bytes,
                                   void* detour_fn,
                                   int32_t priority,
                                   bool allow_in_safe_mode,
                                   ArkHookResult* out_result,
                                   std::atomic<void* const*>* publish_next_slot);
    bool read_host_or_live_bytes(uintptr_t addr, uint8_t* out_buf, size_t len) const;
    void rewire_vtable_chain_locked(VTableChain& chain);
    void rewire_inline_chain_locked(InlineChain& chain);
    void retire_slot_locked(std::unique_ptr<std::atomic<void*>> slot);
    void log(ArkLogLevel level, std::string_view msg) const;

    const IBinaryImage* image_ = nullptr;
    IHookBackend* backend_ = nullptr;
    ILogger* logger_ = nullptr;
    std::atomic<bool> inline_enabled_{true};
    std::atomic<bool> safe_mode_code_patching_enabled_{false};
    std::atomic<bool> safe_mode_essential_inline_enabled_{false};
    ShadowVTableManager shadow_vtables_;

    mutable std::mutex mutex_;
    uint64_t next_handle_ = 1;
    uint64_t next_seq_ = 1;
    std::unordered_map<uintptr_t, std::unique_ptr<VTableChain>> vtable_chains_;
    std::unordered_map<uintptr_t, std::unique_ptr<InlineChain>> inline_chains_;
    std::unordered_map<uint64_t, HandleIndex> handle_index_;
    // Retired atomic next-slots are kept alive until registry destruction so concurrent detours never UAF.
    std::vector<std::unique_ptr<std::atomic<void*>>> retired_slots_;
};

} // namespace ark::core
