#include "ark/core/native_mod_context_registry.hpp"

#include <algorithm>
#include <deque>
#include <filesystem>
#include <utility>

#include "ark/core/fs_utf8.hpp"

struct ArkModContext {};

namespace ark::core {
namespace {

// ABI callers retain opaque addresses. Reusing a retired address would make
// a late call indistinguishable from the new owner, even after host restart.
// Only the one-byte marker lives for the process, never the context record.
const ArkModContext* new_context_marker() {
    static std::mutex mutex;
    static std::deque<ArkModContext> markers;
    std::lock_guard lock(mutex);
    return &markers.emplace_back();
}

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
    ModManifest manifest{};
    manifest.id = mod_id;
    manifest.capabilities = capabilities;
    manifest.capability_ids = std::move(extra_capability_ids);
    for (const auto& cid : manifest.capability_ids) {
        manifest.capabilities |= ModManifest::parse_capability_id_to_flag(cid);
    }
    manifest.priority = load_priority;
    return issue_context(manifest, first_party_ark_namespace, issue_owner(manifest, Backend::Native));
}

std::shared_ptr<const ModContextRecord> NativeModContextRegistry::issue_context(
    const ModManifest& manifest, bool first_party_ark_namespace, OwnerToken owner) {
    if (manifest.id.empty() || !owner || !owner->active() || owner->backend != Backend::Native ||
        owner->mod_id != manifest.id || owner->version != manifest.version ||
        owner->capabilities.load() != manifest.capabilities ||
        owner->capability_ids != manifest.effective_capability_ids()) return nullptr;
    auto entry = std::make_shared<ModContextRecord>();
    entry->token = new_context_marker();
    entry->api_namespace =
        (first_party_ark_namespace && manifest.id.starts_with("ark.")) ? "ark" : manifest.id;
    entry->load_priority = manifest.priority;
    entry->capability_id_set.insert(owner->capability_ids.begin(), owner->capability_ids.end());
    entry->owner = std::move(owner);

    std::lock_guard lock(mutex_);
    if (!accepting_ || !entry->owner->active() || std::any_of(active_contexts_.begin(), active_contexts_.end(),
        [&](const auto& item) { return item.second->owner == entry->owner; })) return nullptr;
    entry->data_dir = compute_mod_data_dir_locked(manifest.id);
    active_contexts_.emplace(entry->token, entry);
    return entry;
}

std::shared_ptr<const ModContextRecord> NativeModContextRegistry::resolve(const ArkModContext* ctx) const {
    if (!ctx) return nullptr;
    std::lock_guard lock(mutex_);
    const auto it = active_contexts_.find(ctx);
    if (it == active_contexts_.end() || !it->second->owner->active()) return nullptr;
    const auto& caller = current_owner();
    // A native callback cannot swap contexts, even if both use the same mod_id.
    // A Lua bridge invocation carries a separate caller and native executor.
    if (caller) {
        const auto& executor = caller->backend == Backend::Lua ? native_lua_executor() : caller;
        if (!caller->active() || executor != it->second->owner) return nullptr;
    }
    return it->second;
}

OwnerToken NativeModContextRegistry::dispatch_target(const ArkModContext* ctx) const {
    if (!ctx) return {};
    std::lock_guard lock(mutex_);
    const auto it = active_contexts_.find(ctx);
    if (it == active_contexts_.end() || !it->second->owner->active()) return {};
    return it->second->owner;
}

std::shared_ptr<const ModContextRecord> NativeModContextRegistry::revoke(const ArkModContext* ctx) {
    if (!ctx) return nullptr;
    std::shared_ptr<const ModContextRecord> entry;
    {
        std::lock_guard lock(mutex_);
        const auto it = active_contexts_.find(ctx);
        if (it == active_contexts_.end()) return nullptr;
        entry = std::move(it->second);
        active_contexts_.erase(it);
    }
    entry->owner->revoke();
    return entry;
}

bool NativeModContextRegistry::has_capability_id(const ArkModContext* ctx,
                                                 std::string_view capability_id) const {
    const auto rec = borrow(ctx);
    if (!rec || capability_id.empty()) return false;
    const uint32_t legacy = ModManifest::parse_capability_id_to_flag(capability_id);
    if (legacy != ARK_CAP_NONE) return rec->owner->permits(legacy);
    const std::string norm = ModManifest::normalize_capability_id(capability_id);
    return !norm.empty() && rec->capability_id_set.contains(norm);
}

size_t NativeModContextRegistry::active_count() const {
    std::lock_guard lock(mutex_);
    return static_cast<size_t>(std::count_if(active_contexts_.begin(), active_contexts_.end(),
        [](const auto& item) { return item.second->owner->active(); }));
}

void NativeModContextRegistry::clear() {
    decltype(active_contexts_) retired;
    {
        std::lock_guard lock(mutex_);
        retired.swap(active_contexts_);
    }
    for (const auto& [ctx, entry] : retired) {
        entry->owner->revoke();
    }
}

void NativeModContextRegistry::stop_admission() {
    std::lock_guard lock(mutex_);
    accepting_ = false;
    for (const auto& item : active_contexts_) item.second->owner->invalidate();
}

void NativeModContextRegistry::resume_admission() {
    std::lock_guard lock(mutex_);
    accepting_ = true;
}

bool NativeModContextRegistry::drained() const {
    std::lock_guard lock(mutex_);
    return std::ranges::all_of(active_contexts_, [](const auto& item) {
        return item.second->owner->drained();
    });
}

} // namespace ark::core
