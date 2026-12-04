#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct lua_State;

namespace ark::core {
class ModBus;
} // namespace ark::core

namespace ark::runtime {

struct ExportedLuaApi {
    std::string owner_mod_id;
    std::string api_name;
    std::string version;
    int table_ref = -2; /* LUA_NOREF */
};

struct ModBusLuaSub {
    uint64_t local_handle = 0;
    uint64_t bus_handle = 0;
    std::string owner_mod_id;
    std::string topic;
    int cb_ref = -2;
};

/**
 * Cohesive inter-mod Lua API & ModBus subscription registry:
 *  - Encapsulates `exported_lua_apis_` and `mod_event_subs_` without exposing
 *    mutable internal containers on `LuaScriptHost`.
 */
class LuaModInteropRegistry {
public:
    using DescriptorUnregistrar = std::function<void(std::string_view kind, std::string_view id, std::string_view owner)>;

    struct LocalSubTarget {
        uint64_t handle = 0;
        int ref = -2;
        std::string owner;
    };

    /* Exported Lua APIs */
    std::string export_api(lua_State* L,
                           std::string owner_mod_id,
                           std::string api_name,
                           std::string version,
                           int table_ref);
    bool unexport_api(lua_State* L,
                      std::string_view owner_mod_id,
                      std::string_view api_name,
                      std::string* out_key = nullptr);
    [[nodiscard]] const ExportedLuaApi* find_exported_api(std::string_view qualified_key) const;
    [[nodiscard]] bool has_exported_api(std::string_view qualified_key) const;
    [[nodiscard]] bool has_exported_apis_for_owner(std::string_view owner_mod_id) const;
    [[nodiscard]] std::vector<ExportedLuaApi> list_exported_apis(std::string_view owner_filter = {}) const;

    /* Inter-mod ModBus Lua event subscriptions */
    [[nodiscard]] uint64_t allocate_event_handle() noexcept { return next_mod_event_handle_++; }
    void add_event_sub(ModBusLuaSub sub);
    [[nodiscard]] bool is_event_sub_live(uint64_t local_handle, int cb_ref) const;
    bool remove_event_sub(lua_State* L,
                          core::ModBus* mod_bus,
                          uint64_t local_handle,
                          std::string_view caller_owner);
    [[nodiscard]] std::vector<LocalSubTarget> matching_event_subs(std::string_view topic) const;

    void track_dispatch(std::string owner, uint64_t handle) {
        dispatch_registrations_.push_back({std::move(owner), handle});
    }

    /* Lifecycle cleanup */
    void prune_mod(lua_State* L,
                   core::ModBus* mod_bus,
                   std::string_view mod_id,
                   const DescriptorUnregistrar& unreg);
    void clear_all(core::ModBus* mod_bus);

private:
    std::unordered_map<std::string, ExportedLuaApi> exported_lua_apis_;
    std::vector<ModBusLuaSub> mod_event_subs_;
    struct DispatchRegistration {
        std::string owner;
        uint64_t handle;
    };
    std::vector<DispatchRegistration> dispatch_registrations_;
    uint64_t next_mod_event_handle_ = 1;
};

} // namespace ark::runtime
