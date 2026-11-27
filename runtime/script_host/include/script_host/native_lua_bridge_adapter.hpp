#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/native_lua_bridge.hpp"
#include "host/lua_binding_registrar.hpp"

struct lua_State;

namespace ark::runtime {

class LuaScriptHost;

/**
 * Cohesive C-ABI v2.0 (`ark:lua_bridge`) Native-to-Lua Bridge Adapter:
 *  - Owns native-extension Lua namespaces, function entries, retained Lua callbacks,
 *    and ownership tracking for native scene roles and hook payload codecs.
 *  - Keeps `LuaScriptHost` free of bridge-specific arenas and ownership maps.
 */
class NativeLuaBridgeAdapter {
public:
    struct NativeLuaFunctionEntry {
        std::string owner_mod_id;
        std::string namespace_path;
        std::string name;
        std::string full_name;
        std::string signature;
        std::string since;
        std::string doc;
        ArkNativeLuaFn fn = nullptr;
        void* user_data = nullptr;
        uint32_t required_capability = ARK_CAP_NONE;
        ArkLuaAccessTier tier = ARK_LUA_TIER_STANDARD;
        ArkLuaThreadAffinity thread = ARK_LUA_THREAD_MAIN_GL;
        ArkLuaStability stability = ARK_LUA_STABILITY_STABLE;
        bool auto_gate_capability = false;
        std::atomic<bool> alive{true};
    };

    struct NativeLuaFnMarker {
        const NativeLuaFunctionEntry* entry = nullptr;
    };

    static constexpr const char* kNativeLuaFnMarkerMetaName = "ark.native_lua_fn_marker";
    static int lua_native_bridge_trampoline(lua_State* L);

    /* Template replay & binding listing (caller holds VM mutex) */
    void replay_namespaces_to_template_locked(lua_State* L, int ark_template_ref);
    void append_native_bindings_locked(std::string_view ns_filter,
                                       std::vector<LuaBindingMetaEntry>& out) const;
    void prune_callbacks_for_caller_locked(lua_State* L, std::string_view caller_mod_id);
    void clear_callbacks_on_vm_reset_locked();

    /* core::INativeLuaBridge operations delegated from LuaScriptHost */
    bool register_namespace(LuaScriptHost& host,
                            std::string_view owner_mod_id,
                            bool allow_first_party_ark_namespace,
                            const ArkNativeLuaNamespaceSpec& spec);
    bool unregister_namespace(LuaScriptHost& host,
                              std::string_view owner_mod_id,
                              std::string_view namespace_path);
    void unregister_owner(LuaScriptHost& host, std::string_view owner_mod_id);

    ArkLuaTableHandle create_table(LuaScriptHost& host,
                                   ArkLuaCallContext* call,
                                   size_t array_hint,
                                   size_t hash_hint);
    bool table_get_field(LuaScriptHost& host,
                         ArkLuaCallContext* call,
                         ArkLuaTableHandle table,
                         const char* key,
                         ArkValue* out_val);
    bool table_set_field(LuaScriptHost& host,
                         ArkLuaCallContext* call,
                         ArkLuaTableHandle table,
                         const char* key,
                         const ArkValue* val);
    bool table_get_index(LuaScriptHost& host,
                         ArkLuaCallContext* call,
                         ArkLuaTableHandle table,
                         int64_t index,
                         ArkValue* out_val);
    bool table_set_index(LuaScriptHost& host,
                         ArkLuaCallContext* call,
                         ArkLuaTableHandle table,
                         int64_t index,
                         const ArkValue* val);
    size_t table_length(LuaScriptHost& host,
                        ArkLuaCallContext* call,
                        ArkLuaTableHandle table);
    bool push_result(LuaScriptHost& host,
                     ArkLuaCallContext* call,
                     const ArkValue* val);
    void set_error(LuaScriptHost& host,
                   ArkLuaCallContext* call,
                   const char* message);

    ArkLuaCallbackRef retain_callback(LuaScriptHost& host,
                                      std::string_view owner_mod_id,
                                      ArkLuaCallContext* call,
                                      ArkLuaCallbackRef transient_ref);
    bool invoke_callback_ex(LuaScriptHost& host,
                            std::string_view owner_mod_id,
                            ArkLuaCallbackRef cb_ref,
                            ArkLuaInvokeSetupFn setup_args,
                            void* setup_user_data,
                            ArkLuaInvokeResultFn handle_results,
                            void* result_user_data);
    void release_callback(LuaScriptHost& host,
                          std::string_view owner_mod_id,
                          ArkLuaCallbackRef cb_ref);
    bool table_foreach(LuaScriptHost& host,
                       ArkLuaCallContext* call,
                       ArkLuaTableHandle table,
                       ArkLuaTableEntryFn visitor,
                       void* user_data);

    bool register_scene_role(LuaScriptHost& host,
                             std::string_view owner_mod_id,
                             bool allow_first_party_ark_namespace,
                             const ArkNativeLuaSceneRoleSpec& spec);
    bool unregister_scene_role(LuaScriptHost& host,
                               std::string_view owner_mod_id,
                               std::string_view role_name);
    bool register_hook_payload(LuaScriptHost& host,
                               std::string_view owner_mod_id,
                               bool allow_first_party_ark_namespace,
                               const ArkNativeLuaHookPayloadSpec& spec);
    bool unregister_hook_payload(LuaScriptHost& host,
                                 std::string_view owner_mod_id,
                                 std::string_view type_tag);

private:
    struct NativeLuaNamespaceRecord {
        std::string owner_mod_id;
        std::string path;
        std::string since;
        std::string doc;
        std::vector<NativeLuaFunctionEntry*> functions;
    };

    struct RetainedNativeLuaCallback {
        ArkLuaCallbackRef handle = ARK_INVALID_LUA_CALLBACK_REF;
        std::string owner_mod_id;
        std::string caller_mod_id;
        int lua_ref = -2; /* LUA_NOREF */
    };

    void apply_namespace_to_template_locked(lua_State* L,
                                            int ark_template_ref,
                                            const NativeLuaNamespaceRecord& ns);
    void remove_namespace_from_template_locked(lua_State* L,
                                               int ark_template_ref,
                                               std::string_view path);

    std::deque<NativeLuaFunctionEntry> native_lua_fn_entries_;
    std::vector<NativeLuaNamespaceRecord> native_lua_namespaces_;
    std::unordered_map<ArkLuaCallbackRef, RetainedNativeLuaCallback> native_lua_callbacks_;
    uint64_t next_native_cb_handle_ = 1;
    std::unordered_map<std::string, std::string> native_scene_role_owners_;
    std::unordered_map<std::string, std::string> native_hook_payload_owners_;
};

} // namespace ark::runtime
