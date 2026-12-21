#pragma once

#include <algorithm>
#include <cctype>
#include "ark/core/activation.hpp"

namespace ark::core {

inline bool is_reserved_system_mod_id(std::string_view id) noexcept {
    static constexpr std::string_view ids[] = {
        "ark.mod_manager", "ark.live_art", "ark.world", "ark.partners", "ark.story",
        "ark.modes", "ark.replay", "ark.diagnostics", "ark.updater", "ark.world_progress",
        "ark.modes_courses", "ark.story_progress", "ark.story_vars",
    };
    // Case-insensitive filesystems must never alias a system storage bucket.
    return std::ranges::any_of(ids, [id](std::string_view reserved) {
        return id.size() == reserved.size() && std::equal(id.begin(), id.end(), reserved.begin(),
            [](unsigned char a, char b) { return std::tolower(a) == b; });
    });
}

inline bool allows_storage_bucket(std::string_view bucket_id) noexcept {
    if (bucket_id.empty()) return false;
    const auto& executor = native_lua_executor();
    const auto& caller = current_owner();
    if ((caller && !caller->active()) || (executor && !executor->active())) return false;
    const auto& owner = executor ? executor : caller;
    if (!owner || owner->authority == Authority::Manager) return true;
    if (owner->authority == Authority::User)
        return bucket_id == owner->mod_id && !is_reserved_system_mod_id(bucket_id);
    if (bucket_id == owner->mod_id) return true;
    return (owner->mod_id == "ark.world" && bucket_id == "ark.world_progress") ||
           (owner->mod_id == "ark.modes" && bucket_id == "ark.modes_courses") ||
           (owner->mod_id == "ark.story" && (bucket_id == "ark.story_progress" || bucket_id == "ark.story_vars"));
}

} // namespace ark::core
