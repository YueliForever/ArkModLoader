#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ark/core/activation.hpp"
#include "ark_api.h"

namespace ark::core {

/**
 * Immutable host-issued identity & capability snapshot for an active native mod or extension.
 */
struct ModContextRecord {
    const ArkModContext* token = nullptr;
    OwnerToken owner;
    std::string api_namespace;
    std::string data_dir;
    std::unordered_set<std::string> capability_id_set;
    int32_t load_priority = 0;
};

/**
 * Thread-safe registry owning host-issued, unforgeable `ArkModContext*` tokens,
 * mod data directories and extensible capability ID sets. VFS owns its mount index.
 */
class NativeModContextRegistry {
public:
    NativeModContextRegistry() = default;
    ~NativeModContextRegistry() { clear(); }

    NativeModContextRegistry(const NativeModContextRegistry&) = delete;
    NativeModContextRegistry& operator=(const NativeModContextRegistry&) = delete;

    void set_base_files_dir(std::string_view dir);
    [[nodiscard]] std::string compute_mod_data_dir(std::string_view mod_id) const;

    std::shared_ptr<const ModContextRecord> issue_context(
        std::string_view mod_id,
        uint32_t capabilities = ARK_CAP_NONE,
        bool first_party_ark_namespace = false,
        std::vector<std::string> extra_capability_ids = {},
        int32_t load_priority = 0);

    std::shared_ptr<const ModContextRecord> issue_context(
        const ModManifest& manifest, bool first_party_ark_namespace, OwnerToken owner);

    [[nodiscard]] std::shared_ptr<const ModContextRecord> resolve(const ArkModContext* ctx) const;
    // Identifies only an exact RPC target. It never authenticates the caller.
    [[nodiscard]] OwnerToken dispatch_target(const ArkModContext* ctx) const;
    std::shared_ptr<const ModContextRecord> revoke(const ArkModContext* ctx);

    [[nodiscard]] bool has_capability_id(const ArkModContext* ctx, std::string_view capability_id) const;
    [[nodiscard]] size_t active_count() const;
    void clear();

private:
    [[nodiscard]] std::string compute_mod_data_dir_locked(std::string_view mod_id) const;

    mutable std::mutex mutex_;
    std::string base_files_dir_;
    std::unordered_map<const ArkModContext*, std::shared_ptr<const ModContextRecord>> active_contexts_;
};

} // namespace ark::core
