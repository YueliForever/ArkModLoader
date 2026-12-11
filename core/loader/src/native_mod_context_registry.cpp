#include "ark/core/native_mod_context_registry.hpp"

#include <algorithm>
#include <filesystem>
#include <utility>

#include "ark/core/fs_utf8.hpp"

struct ArkModContext {
    uint64_t host_magic = 0;
};

namespace ark::core {

struct NativeModContextRegistry::ContextEntry : ModContextRecord {
    ArkModContext token_storage{};
    std::unordered_set<std::string> scoped_vfs_owners;
};

namespace {

constexpr uint64_t kModContextMagic = 0x41524B4354583037ull; /* 'ARKCTX07' */

std::string sanitize_mod_data_slug(std::string_view mod_id) {
    std::string out;
    out.reserve(std::min<size_t>(mod_id.size(), 96));
    for (unsigned char c : mod_id) {
        if (out.size() >= 96) break;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    while (!out.empty() && out.front() == '.') out.erase(out.begin());
    if (out.empty() || out == "." || out == "..") return "mod";
    return out;
}

} // namespace

void NativeModContextRegistry::set_base_files_dir(std::string_view dir) {
    std::lock_guard lock(mutex_);
    base_files_dir_ = std::string(dir);
}

std::string NativeModContextRegistry::compute_mod_data_dir_locked(std::string_view mod_id) const {
    const std::string slug = sanitize_mod_data_slug(mod_id);
    if (base_files_dir_.empty()) {
        return "mod_data/" + slug;
    }
    return path_to_generic_utf8(path_from_utf8(base_files_dir_) / "mod_data" / slug);
}

std::string NativeModContextRegistry::compute_mod_data_dir(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    return compute_mod_data_dir_locked(mod_id);
}

std::shared_ptr<const ModContextRecord> NativeModContextRegistry::issue_context(
    std::string_view mod_id,
    uint32_t capabilities,
    bool first_party_ark_namespace,
    std::vector<std::string> extra_capability_ids,
    int32_t load_priority) {
    if (mod_id.empty()) return nullptr;

    auto entry = std::make_shared<ContextEntry>();
    entry->token_storage.host_magic = kModContextMagic;
    entry->token = &entry->token_storage;
    entry->mod_id = std::string(mod_id);
    entry->api_namespace =
        (first_party_ark_namespace && mod_id.starts_with("ark.")) ? "ark" : entry->mod_id;
    entry->capabilities = capabilities;
    entry->load_priority = load_priority;

    ModManifest cap_helper{};
    cap_helper.capabilities = capabilities;
    cap_helper.capability_ids = std::move(extra_capability_ids);
    for (const auto& cid : cap_helper.capability_ids) {
        entry->capabilities |= ModManifest::parse_capability_id_to_flag(cid);
    }
    cap_helper.capabilities = entry->capabilities;
    entry->capability_ids = cap_helper.effective_capability_ids();
    entry->capability_id_set.insert(entry->capability_ids.begin(), entry->capability_ids.end());

    std::lock_guard lock(mutex_);
    entry->owner_id = next_owner_id_++;
    entry->data_dir = compute_mod_data_dir_locked(mod_id);
    active_contexts_.emplace(entry->token, entry);
    return entry;
}

std::shared_ptr<const ModContextRecord> NativeModContextRegistry::resolve(const ArkModContext* ctx) const {
    if (!ctx) return nullptr;
    std::lock_guard lock(mutex_);
    const auto it = active_contexts_.find(ctx);
    if (it == active_contexts_.end() || !it->second) return nullptr;
    return it->second;
}

std::shared_ptr<const ModContextRecord> NativeModContextRegistry::revoke(
    const ArkModContext* ctx,
    std::unordered_set<std::string>* out_scoped_vfs_owners) {
    if (!ctx) return nullptr;
    std::lock_guard lock(mutex_);
    const auto it = active_contexts_.find(ctx);
    if (it == active_contexts_.end()) return nullptr;
    auto entry = std::move(it->second);
    active_contexts_.erase(it);
    if (out_scoped_vfs_owners && entry) {
        for (const auto& scoped : entry->scoped_vfs_owners) {
            out_scoped_vfs_owners->insert(scoped);
        }
    }
    return entry;
}

bool NativeModContextRegistry::has_capability_id(const ArkModContext* ctx,
                                                 std::string_view capability_id) const {
    const auto rec = resolve(ctx);
    if (!rec || capability_id.empty()) return false;
    const uint32_t legacy = ModManifest::parse_capability_id_to_flag(capability_id);
    if (legacy != ARK_CAP_NONE && (rec->capabilities & legacy) == legacy) {
        return true;
    }
    const std::string norm = ModManifest::normalize_capability_id(capability_id);
    return !norm.empty() && rec->capability_id_set.contains(norm);
}

bool NativeModContextRegistry::register_scoped_vfs_owner(const ArkModContext* ctx,
                                                         std::string_view sub_owner,
                                                         std::string& out_scoped_owner) {
    if (!ctx || sub_owner.empty()) return false;
    std::lock_guard lock(mutex_);
    const auto it = active_contexts_.find(ctx);
    if (it == active_contexts_.end() || !it->second ||
        (it->second->capabilities & ARK_CAP_VFS_OVERLAY) == 0) {
        return false;
    }
    out_scoped_owner = it->second->mod_id + ":" + std::string(sub_owner);
    it->second->scoped_vfs_owners.insert(out_scoped_owner);
    return true;
}

bool NativeModContextRegistry::unregister_scoped_vfs_owner(const ArkModContext* ctx,
                                                           std::string_view sub_owner,
                                                           std::string& out_scoped_owner) {
    if (!ctx || sub_owner.empty()) return false;
    std::lock_guard lock(mutex_);
    const auto it = active_contexts_.find(ctx);
    if (it == active_contexts_.end() || !it->second) return false;
    out_scoped_owner = it->second->mod_id + ":" + std::string(sub_owner);
    it->second->scoped_vfs_owners.erase(out_scoped_owner);
    return true;
}

std::unordered_set<std::string> NativeModContextRegistry::snapshot_scoped_vfs_owners(
    const ArkModContext* ctx) const {
    if (!ctx) return {};
    std::lock_guard lock(mutex_);
    const auto it = active_contexts_.find(ctx);
    if (it == active_contexts_.end() || !it->second) return {};
    return it->second->scoped_vfs_owners;
}

size_t NativeModContextRegistry::active_count() const {
    std::lock_guard lock(mutex_);
    return active_contexts_.size();
}

void NativeModContextRegistry::clear() {
    std::lock_guard lock(mutex_);
    active_contexts_.clear();
}

} // namespace ark::core
