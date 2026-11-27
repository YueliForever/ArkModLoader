#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "host/lua_binding_registrar.hpp"
#include "host/node_handle.hpp"

struct lua_State;

namespace ark::runtime {

class LuaScriptHost;

struct CustomSceneTypeSpec {
    std::string id;
    std::string owner_mod_id;
    std::string description;
    std::vector<std::string> object_names;
    int objects_defaults_ref = -2; /* LUA_NOREF */
    int on_create_ref = -2;
    int on_enter_ref = -2;
    int on_exit_ref = -2;
    int on_update_ref = -2;
};

struct ActiveCustomScene {
    ArkNodeHandle root = kInvalidNodeHandle;
    std::string type_id;
    std::string owner_mod_id;
    bool was_pushed = true;
    bool alive = true;
    int objects_state_ref = -2; /* LUA_NOREF: table mapping object_name -> state table */
};

/**
 * Cohesive Lua scene stack, alias, custom scene & scene-role registry:
 *  - Encapsulates primary scene stack, per-mod scene aliases, custom scene types,
 *    active custom scene instances, and native/extension scene role descriptors.
 *  - Exposes zero raw mutable internal containers.
 */
class LuaSceneRegistry {
public:
    using SceneApiNameResolver = std::function<std::string_view(std::string_view native_name)>;
    using CustomSceneProxyPusher = std::function<void(LuaScriptHost*, lua_State*, std::string_view, ArkNodeHandle)>;
    using CustomSceneCloser = std::function<bool(LuaScriptHost*, ArkNodeHandle)>;
    using CustomSceneAliveChecker = std::function<bool(const LuaScriptHost*, std::string_view, ArkNodeHandle)>;
    using DescriptorUnregistrar = std::function<void(std::string_view kind, std::string_view id, std::string_view owner)>;

    struct CustomSceneUpdateTarget {
        ArkNodeHandle root = kInvalidNodeHandle;
        std::string type_id;
        std::string owner_mod_id;
        int on_update_ref = -2;
    };

    /* Scene integration hooks */
    void set_hooks(SceneApiNameResolver name_resolver,
                   CustomSceneProxyPusher proxy_pusher,
                   CustomSceneCloser closer,
                   CustomSceneAliveChecker alive_checker);
    void push_custom_proxy(LuaScriptHost* host,
                           lua_State* L,
                           std::string_view type_id,
                           ArkNodeHandle root) const;
    bool close_custom_scene(LuaScriptHost* host, ArkNodeHandle root) const;
    [[nodiscard]] bool is_scene_handle_alive(const LuaScriptHost* host,
                                             std::string_view role,
                                             ArkNodeHandle bound_root) const;

    /* Scene roles */
    void register_role(std::string_view role, LuaSceneRoleSpec spec);
    void unregister_role(std::string_view role);
    [[nodiscard]] const LuaSceneRoleSpec* find_role(std::string_view role) const;

    /* Primary scene stack */
    void record_scene_enter(std::string_view raw_scene_name, ArkNodeHandle root);
    void record_scene_exit(std::string_view raw_scene_name, ArkNodeHandle root);
    void push_primary_scene(std::string role, ArkNodeHandle root);
    void erase_primary_by_root(ArkNodeHandle root);
    [[nodiscard]] std::optional<std::pair<std::string, ArkNodeHandle>> top_primary_scene() const;
    [[nodiscard]] std::optional<ArkNodeHandle> latest_root_for_role(std::string_view role) const;
    [[nodiscard]] std::optional<std::string> latest_role_for_root(ArkNodeHandle root) const;
    [[nodiscard]] bool has_primary_role(std::string_view role) const;
    [[nodiscard]] bool has_primary_entry(std::string_view role, ArkNodeHandle root) const;
    [[nodiscard]] std::vector<std::pair<std::string, ArkNodeHandle>> snapshot_primary_scenes() const;
    [[nodiscard]] std::optional<ArkNodeHandle> latest_active_custom_root(std::string_view type_id = {}) const;

    /* Per-mod scene aliases */
    void set_alias(std::string_view mod_id, std::string_view alias, std::string target);
    void clear_alias(std::string_view mod_id, std::string_view alias);
    [[nodiscard]] std::optional<std::string> resolve_alias(std::string_view mod_id,
                                                           std::string_view alias) const;

    /* Custom scene types */
    [[nodiscard]] bool has_custom_type(std::string_view type_id) const;
    bool register_custom_type(CustomSceneTypeSpec spec);
    [[nodiscard]] const CustomSceneTypeSpec* find_custom_type(std::string_view type_id) const;
    bool unregister_custom_type(lua_State* L,
                                std::string_view type_id,
                                std::string_view expected_owner = {});
    [[nodiscard]] std::vector<std::string> list_custom_type_ids_sorted() const;
    static void release_type_refs(lua_State* L, CustomSceneTypeSpec& spec);

    /* Active custom scene instances */
    void register_active_custom(ActiveCustomScene inst);
    [[nodiscard]] bool is_active_custom(ArkNodeHandle root) const;
    [[nodiscard]] const ActiveCustomScene* find_active_custom(ArkNodeHandle root) const;
    [[nodiscard]] std::optional<ActiveCustomScene> take_active_custom(ArkNodeHandle root);
    [[nodiscard]] std::vector<ArkNodeHandle> active_custom_roots() const;
    [[nodiscard]] std::vector<ArkNodeHandle> active_custom_roots_for_type(std::string_view type_id) const;
    [[nodiscard]] std::optional<CustomSceneUpdateTarget> resolve_update_target(ArkNodeHandle root) const;
    [[nodiscard]] uint64_t allocate_custom_scene_seq() noexcept { return next_host_custom_scene_id_++; }

    /* Lifecycle cleanup */
    void close_all_and_reset(LuaScriptHost* host, lua_State* L);
    void prune_mod(LuaScriptHost* host,
                   lua_State* L,
                   std::string_view mod_id,
                   const DescriptorUnregistrar& unreg);

private:
    SceneApiNameResolver scene_api_name_resolver_;
    CustomSceneProxyPusher custom_scene_proxy_pusher_;
    CustomSceneCloser custom_scene_closer_;
    CustomSceneAliveChecker custom_scene_alive_checker_;

    std::vector<std::pair<std::string, LuaSceneRoleSpec>> scene_roles_;
    std::vector<std::pair<std::string, ArkNodeHandle>> primary_scenes_;
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> scene_aliases_;
    std::unordered_map<std::string, CustomSceneTypeSpec> custom_scene_types_;
    std::unordered_map<ArkNodeHandle, ActiveCustomScene> active_custom_scenes_;
    uint64_t next_host_custom_scene_id_ = 1;
};

} // namespace ark::runtime
