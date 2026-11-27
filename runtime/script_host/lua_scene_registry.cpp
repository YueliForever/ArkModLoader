#include "script_host/lua_scene_registry.hpp"

#include <algorithm>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace ark::runtime {

void LuaSceneRegistry::set_hooks(SceneApiNameResolver name_resolver,
                                 CustomSceneProxyPusher proxy_pusher,
                                 CustomSceneCloser closer,
                                 CustomSceneAliveChecker alive_checker) {
    scene_api_name_resolver_ = std::move(name_resolver);
    custom_scene_proxy_pusher_ = std::move(proxy_pusher);
    custom_scene_closer_ = std::move(closer);
    custom_scene_alive_checker_ = std::move(alive_checker);
}

void LuaSceneRegistry::push_custom_proxy(LuaScriptHost* host,
                                         lua_State* L,
                                         std::string_view type_id,
                                         ArkNodeHandle root) const {
    if (custom_scene_proxy_pusher_) {
        custom_scene_proxy_pusher_(host, L, type_id, root);
    } else if (L) {
        lua_newtable(L);
    }
}

bool LuaSceneRegistry::close_custom_scene(LuaScriptHost* host, ArkNodeHandle root) const {
    if (custom_scene_closer_) {
        return custom_scene_closer_(host, root);
    }
    return false;
}

bool LuaSceneRegistry::is_scene_handle_alive(const LuaScriptHost* host,
                                             std::string_view role,
                                             ArkNodeHandle bound_root) const {
    if (custom_scene_alive_checker_) {
        return custom_scene_alive_checker_(host, role, bound_root);
    }
    return false;
}

void LuaSceneRegistry::register_role(std::string_view role, LuaSceneRoleSpec spec) {
    auto it = std::ranges::find(scene_roles_, role, &decltype(scene_roles_)::value_type::first);
    if (it == scene_roles_.end()) {
        scene_roles_.emplace_back(role, std::move(spec));
    } else {
        it->second = std::move(spec);
    }
}

void LuaSceneRegistry::unregister_role(std::string_view role) {
    std::erase_if(scene_roles_, [&](const auto& p) { return p.first == role; });
}

const LuaSceneRoleSpec* LuaSceneRegistry::find_role(std::string_view role) const {
    const auto it = std::ranges::find(scene_roles_, role, &decltype(scene_roles_)::value_type::first);
    return it == scene_roles_.end() ? nullptr : &it->second;
}

void LuaSceneRegistry::record_scene_enter(std::string_view raw_scene_name, ArkNodeHandle root) {
    if (!scene_api_name_resolver_ || root == kInvalidNodeHandle) return;
    const auto name = scene_api_name_resolver_(raw_scene_name);
    if (name.empty()) return;
    const auto entry = std::pair<std::string, ArkNodeHandle>{std::string(name), root};
    std::erase(primary_scenes_, entry);
    primary_scenes_.push_back(entry);
}

void LuaSceneRegistry::record_scene_exit(std::string_view raw_scene_name, ArkNodeHandle root) {
    if (!scene_api_name_resolver_) return;
    const auto canonical = scene_api_name_resolver_(raw_scene_name);
    if (canonical.empty()) return;
    std::erase(primary_scenes_, std::pair<std::string, ArkNodeHandle>{std::string(canonical), root});
}

void LuaSceneRegistry::push_primary_scene(std::string role, ArkNodeHandle root) {
    primary_scenes_.emplace_back(std::move(role), root);
}

void LuaSceneRegistry::erase_primary_by_root(ArkNodeHandle root) {
    std::erase_if(primary_scenes_, [root](const auto& entry) { return entry.second == root; });
}

std::optional<std::pair<std::string, ArkNodeHandle>> LuaSceneRegistry::top_primary_scene() const {
    if (primary_scenes_.empty()) return std::nullopt;
    return primary_scenes_.back();
}

std::optional<ArkNodeHandle> LuaSceneRegistry::latest_root_for_role(std::string_view role) const {
    for (auto it = primary_scenes_.rbegin(); it != primary_scenes_.rend(); ++it) {
        if (it->first == role) return it->second;
    }
    return std::nullopt;
}

std::optional<std::string> LuaSceneRegistry::latest_role_for_root(ArkNodeHandle root) const {
    for (auto it = primary_scenes_.rbegin(); it != primary_scenes_.rend(); ++it) {
        if (it->second == root) return it->first;
    }
    return std::nullopt;
}

bool LuaSceneRegistry::has_primary_role(std::string_view role) const {
    return latest_root_for_role(role).has_value();
}

bool LuaSceneRegistry::has_primary_entry(std::string_view role, ArkNodeHandle root) const {
    for (const auto& entry : primary_scenes_) {
        if (entry.first == role && entry.second == root) return true;
    }
    return false;
}

std::vector<std::pair<std::string, ArkNodeHandle>> LuaSceneRegistry::snapshot_primary_scenes() const {
    return primary_scenes_;
}

std::optional<ArkNodeHandle> LuaSceneRegistry::latest_active_custom_root(std::string_view type_id) const {
    for (auto it = primary_scenes_.rbegin(); it != primary_scenes_.rend(); ++it) {
        if (!type_id.empty() && it->first != type_id) continue;
        if (active_custom_scenes_.contains(it->second)) {
            return it->second;
        }
    }
    return std::nullopt;
}

void LuaSceneRegistry::set_alias(std::string_view mod_id, std::string_view alias, std::string target) {
    scene_aliases_[std::string(mod_id)].insert_or_assign(std::string(alias), std::move(target));
}

void LuaSceneRegistry::clear_alias(std::string_view mod_id, std::string_view alias) {
    const auto owner = scene_aliases_.find(std::string(mod_id));
    if (owner != scene_aliases_.end()) {
        owner->second.erase(std::string(alias));
    }
}

std::optional<std::string> LuaSceneRegistry::resolve_alias(std::string_view mod_id,
                                                           std::string_view alias) const {
    const auto owner = scene_aliases_.find(std::string(mod_id));
    if (owner == scene_aliases_.end()) return std::nullopt;
    const auto it = owner->second.find(std::string(alias));
    if (it == owner->second.end()) return std::nullopt;
    return it->second;
}

bool LuaSceneRegistry::has_custom_type(std::string_view type_id) const {
    return custom_scene_types_.contains(std::string(type_id));
}

bool LuaSceneRegistry::register_custom_type(CustomSceneTypeSpec spec) {
    if (spec.id.empty() || custom_scene_types_.contains(spec.id)) return false;
    const std::string key = spec.id;
    custom_scene_types_.emplace(key, std::move(spec));
    return true;
}

const CustomSceneTypeSpec* LuaSceneRegistry::find_custom_type(std::string_view type_id) const {
    const auto it = custom_scene_types_.find(std::string(type_id));
    return it == custom_scene_types_.end() ? nullptr : &it->second;
}

bool LuaSceneRegistry::unregister_custom_type(lua_State* L,
                                              std::string_view type_id,
                                              std::string_view expected_owner) {
    const auto it = custom_scene_types_.find(std::string(type_id));
    if (it == custom_scene_types_.end()) return false;
    if (!expected_owner.empty() && it->second.owner_mod_id != expected_owner) return false;
    release_type_refs(L, it->second);
    custom_scene_types_.erase(it);
    return true;
}

std::vector<std::string> LuaSceneRegistry::list_custom_type_ids_sorted() const {
    std::vector<std::string> ids;
    ids.reserve(custom_scene_types_.size());
    for (const auto& [id, _] : custom_scene_types_) {
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

void LuaSceneRegistry::release_type_refs(lua_State* L, CustomSceneTypeSpec& spec) {
    if (!L) {
        spec.objects_defaults_ref = LUA_NOREF;
        spec.on_create_ref = LUA_NOREF;
        spec.on_enter_ref = LUA_NOREF;
        spec.on_exit_ref = LUA_NOREF;
        spec.on_update_ref = LUA_NOREF;
        return;
    }
    auto unref = [&](int& ref) {
        if (ref != LUA_NOREF && ref != LUA_REFNIL) {
            luaL_unref(L, LUA_REGISTRYINDEX, ref);
        }
        ref = LUA_NOREF;
    };
    unref(spec.objects_defaults_ref);
    unref(spec.on_create_ref);
    unref(spec.on_enter_ref);
    unref(spec.on_exit_ref);
    unref(spec.on_update_ref);
}

void LuaSceneRegistry::register_active_custom(ActiveCustomScene inst) {
    const ArkNodeHandle root = inst.root;
    active_custom_scenes_.insert_or_assign(root, std::move(inst));
}

bool LuaSceneRegistry::is_active_custom(ArkNodeHandle root) const {
    return active_custom_scenes_.contains(root);
}

const ActiveCustomScene* LuaSceneRegistry::find_active_custom(ArkNodeHandle root) const {
    const auto it = active_custom_scenes_.find(root);
    return it == active_custom_scenes_.end() ? nullptr : &it->second;
}

std::optional<ActiveCustomScene> LuaSceneRegistry::take_active_custom(ArkNodeHandle root) {
    const auto it = active_custom_scenes_.find(root);
    if (it == active_custom_scenes_.end()) return std::nullopt;
    ActiveCustomScene out = std::move(it->second);
    out.alive = false;
    active_custom_scenes_.erase(it);
    return out;
}

std::vector<ArkNodeHandle> LuaSceneRegistry::active_custom_roots() const {
    std::vector<ArkNodeHandle> out;
    out.reserve(active_custom_scenes_.size());
    for (const auto& [root, inst] : active_custom_scenes_) {
        if (inst.alive) out.push_back(root);
    }
    return out;
}

std::vector<ArkNodeHandle> LuaSceneRegistry::active_custom_roots_for_type(std::string_view type_id) const {
    std::vector<ArkNodeHandle> out;
    for (const auto& [root, inst] : active_custom_scenes_) {
        if (inst.type_id == type_id) out.push_back(root);
    }
    return out;
}

std::optional<LuaSceneRegistry::CustomSceneUpdateTarget> LuaSceneRegistry::resolve_update_target(
    ArkNodeHandle root) const {
    const auto ait = active_custom_scenes_.find(root);
    if (ait == active_custom_scenes_.end() || !ait->second.alive) return std::nullopt;
    const auto tit = custom_scene_types_.find(ait->second.type_id);
    if (tit == custom_scene_types_.end() || tit->second.on_update_ref == LUA_NOREF) return std::nullopt;
    CustomSceneUpdateTarget target;
    target.root = root;
    target.type_id = ait->second.type_id;
    target.owner_mod_id = ait->second.owner_mod_id;
    target.on_update_ref = tit->second.on_update_ref;
    return target;
}

void LuaSceneRegistry::close_all_and_reset(LuaScriptHost* host, lua_State* L) {
    std::vector<ArkNodeHandle> open_custom;
    open_custom.reserve(active_custom_scenes_.size());
    for (const auto& [root, _] : active_custom_scenes_) open_custom.push_back(root);
    for (const auto root : open_custom) (void)close_custom_scene(host, root);
    for (auto& [_, spec] : custom_scene_types_) release_type_refs(L, spec);
    custom_scene_types_.clear();
    active_custom_scenes_.clear();
    scene_aliases_.clear();
}

void LuaSceneRegistry::prune_mod(LuaScriptHost* host,
                                 lua_State* L,
                                 std::string_view mod_id,
                                 const DescriptorUnregistrar& unreg) {
    std::vector<ArkNodeHandle> to_close;
    for (const auto& [root, inst] : active_custom_scenes_) {
        if (inst.owner_mod_id == mod_id) to_close.push_back(root);
    }
    for (const auto root : to_close) (void)close_custom_scene(host, root);

    for (auto it = custom_scene_types_.begin(); it != custom_scene_types_.end();) {
        if (it->second.owner_mod_id == mod_id) {
            const std::string id = it->first;
            release_type_refs(L, it->second);
            it = custom_scene_types_.erase(it);
            if (unreg) unreg("scene", id, mod_id);
        } else {
            ++it;
        }
    }
    scene_aliases_.erase(std::string(mod_id));
}

} // namespace ark::runtime
