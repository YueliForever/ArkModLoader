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

#include "ark/core/manifest.hpp"
#include "ark_api.h"

namespace ark::core {

/**
 * Immutable host-issued identity & capability snapshot for an active native mod or extension.
 */
struct ModContextRecord {
    const ArkModContext* token = nullptr;
    uint64_t owner_id = 0;
    std::string mod_id;
    std::string api_namespace;
    std::string data_dir;
    uint32_t capabilities = ARK_CAP_NONE;
    std::vector<std::string> capability_ids;
    std::unordered_set<std::string> capability_id_set;
    int32_t load_priority = 0;
};

/**
 * Thread-safe registry owning host-issued, unforgeable `ArkModContext*` tokens,
 * mod data directories, extensible capability ID sets, and scoped VFS sub-owner tracking.
 */
class NativeModContextRegistry {
public:
    NativeModContextRegistry() = default;
    ~NativeModContextRegistry() = default;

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

    [[nodiscard]] std::shared_ptr<const ModContextRecord> resolve(const ArkModContext* ctx) const;

    std::shared_ptr<const ModContextRecord> revoke(
        const ArkModContext* ctx,
        std::unordered_set<std::string>* out_scoped_vfs_owners = nullptr);

    [[nodiscard]] bool has_capability_id(const ArkModContext* ctx, std::string_view capability_id) const;

    bool register_scoped_vfs_owner(const ArkModContext* ctx,
                                   std::string_view sub_owner,
                                   std::string& out_scoped_owner);

    bool unregister_scoped_vfs_owner(const ArkModContext* ctx,
                                     std::string_view sub_owner,
                                     std::string& out_scoped_owner);

    [[nodiscard]] std::unordered_set<std::string> snapshot_scoped_vfs_owners(const ArkModContext* ctx) const;
    [[nodiscard]] size_t active_count() const;
    void clear();

private:
    struct ContextEntry;

    [[nodiscard]] std::string compute_mod_data_dir_locked(std::string_view mod_id) const;

    mutable std::mutex mutex_;
    std::string base_files_dir_;
    std::unordered_map<const ArkModContext*, std::shared_ptr<ContextEntry>> active_contexts_;
    uint64_t next_owner_id_ = 1;
};

} // namespace ark::core
