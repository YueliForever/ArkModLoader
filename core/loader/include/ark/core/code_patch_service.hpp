#pragma once

#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/native_hook_registry.hpp"

namespace ark::core {

/**
 * Profile-driven, key-addressed code-patch service with 16-byte prologue verification,
 * exact instruction-word matching, Houdini fail-closed gating, multi-mod reference counting,
 * and automatic restoration on mod unload or shutdown.
 */
class CodePatchService {
public:
    CodePatchService(const IBinaryImage* image, NativeHookRegistry* hook_registry) noexcept;
    ~CodePatchService() = default;

    CodePatchService(const CodePatchService&) = delete;
    CodePatchService& operator=(const CodePatchService&) = delete;

    [[nodiscard]] bool has_patch(std::string_view patch_key) const;
    bool apply_patch(std::string_view mod_id, std::string_view patch_key);
    bool restore_patch(std::string_view mod_id, std::string_view patch_key);
    void release_for_mod(std::string_view mod_id);
    void restore_all();

    [[nodiscard]] size_t active_patch_count() const;

private:
    struct ActiveCodePatch {
        std::vector<CodeWordChange> changes;
        bool simulated = false;
        bool safe_mode_required = false;
        std::unordered_set<std::string> owners;
    };

    bool resolve_sites(std::string_view patch_key,
                       std::vector<CodeWordChange>& out_changes,
                       bool& out_simulated) const;

    const IBinaryImage* image_ = nullptr;
    NativeHookRegistry* hook_registry_ = nullptr;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, ActiveCodePatch> active_patches_;
};

} // namespace ark::core
