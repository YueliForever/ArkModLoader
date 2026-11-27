#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "ark_api.h"

namespace ark::core {

/**
 * Pure-virtual host bridge allowing `ArkLoader` (in `core/`) to dispatch the C-ABI v2.0
 * Native-to-Lua Bridge (`ArkHostLuaBridgeAPI` — `register_lua_namespace` and value/table/callback helpers)
 * to `LuaScriptHost` (in `runtime/script_host/`) with ZERO Lua or runtime dependencies in `core/`.
 */
class INativeLuaBridge {
public:
    virtual ~INativeLuaBridge() = default;

    virtual bool register_native_lua_namespace(std::string_view owner_mod_id,
                                               bool allow_first_party_ark_namespace,
                                               const ArkNativeLuaNamespaceSpec& spec) = 0;

    virtual bool unregister_native_lua_namespace(std::string_view owner_mod_id,
                                                 std::string_view namespace_path) = 0;

    virtual void unregister_native_lua_owner(std::string_view owner_mod_id) = 0;

    virtual ArkLuaTableHandle lua_create_table(ArkLuaCallContext* call,
                                               size_t array_hint,
                                               size_t hash_hint) = 0;

    virtual bool lua_table_get_field(ArkLuaCallContext* call,
                                     ArkLuaTableHandle table,
                                     const char* key,
                                     ArkValue* out_val) = 0;

    virtual bool lua_table_set_field(ArkLuaCallContext* call,
                                     ArkLuaTableHandle table,
                                     const char* key,
                                     const ArkValue* val) = 0;

    virtual bool lua_table_get_index(ArkLuaCallContext* call,
                                     ArkLuaTableHandle table,
                                     int64_t index,
                                     ArkValue* out_val) = 0;

    virtual bool lua_table_set_index(ArkLuaCallContext* call,
                                     ArkLuaTableHandle table,
                                     int64_t index,
                                     const ArkValue* val) = 0;

    virtual size_t lua_table_length(ArkLuaCallContext* call, ArkLuaTableHandle table) = 0;

    virtual bool lua_push_result(ArkLuaCallContext* call, const ArkValue* val) = 0;

    virtual void lua_set_error(ArkLuaCallContext* call, const char* message) = 0;

    virtual ArkLuaCallbackRef lua_retain_callback(std::string_view owner_mod_id,
                                                  ArkLuaCallContext* call,
                                                  ArkLuaCallbackRef transient_ref) = 0;

    virtual bool lua_invoke_callback(std::string_view owner_mod_id,
                                     ArkLuaCallbackRef cb_ref,
                                     ArkLuaInvokeSetupFn setup_args,
                                     void* setup_user_data) = 0;

    virtual void lua_release_callback(std::string_view owner_mod_id,
                                      ArkLuaCallbackRef cb_ref) = 0;

    /* Extended bridge: table iteration, result-bearing callbacks, scene roles & hook payloads */
    virtual bool lua_table_foreach(ArkLuaCallContext* call,
                                   ArkLuaTableHandle table,
                                   ArkLuaTableEntryFn visitor,
                                   void* user_data) = 0;

    virtual bool lua_invoke_callback_ex(std::string_view owner_mod_id,
                                        ArkLuaCallbackRef cb_ref,
                                        ArkLuaInvokeSetupFn setup_args,
                                        void* setup_user_data,
                                        ArkLuaInvokeResultFn handle_results,
                                        void* result_user_data) = 0;

    virtual bool register_native_lua_scene_role(std::string_view owner_mod_id,
                                                bool allow_first_party_ark_namespace,
                                                const ArkNativeLuaSceneRoleSpec& spec) = 0;

    virtual bool unregister_native_lua_scene_role(std::string_view owner_mod_id,
                                                  std::string_view role_name) = 0;

    virtual bool register_native_lua_hook_payload(std::string_view owner_mod_id,
                                                  bool allow_first_party_ark_namespace,
                                                  const ArkNativeLuaHookPayloadSpec& spec) = 0;

    virtual bool unregister_native_lua_hook_payload(std::string_view owner_mod_id,
                                                    std::string_view type_tag) = 0;
};

} // namespace ark::core
