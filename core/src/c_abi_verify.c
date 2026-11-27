/* Pure C11 translation unit verifying every public sdk/c_api header compiles cleanly
 * in strict C11 mode and passes every compile-time ABI layout lock. */
#include "ark_abi_assertions.h"

uint32_t ark_c11_abi_smoke_check(const ArkHostAPI* host) {
    if (!host) return 0u;
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, get_mod_id)) return 0u;
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, get_network_mode)) return 0u;
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, is_safe_mode)) return 0u;
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api)) return 0u;
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, unsubscribe_binary_event)) return 0u;
    return host->api_version;
}

uint32_t ark_c11_layered_host_abi_smoke_check(const ArkHostVfsAPI* vfs_api,
                                              const ArkHostLifecycleAPI* lifecycle_api,
                                              const ArkHostHookAPI* hook_api,
                                              const ArkHostBindingAPI* binding_api,
                                              const ArkHostLuaBridgeAPI* lua_bridge_api,
                                              const ArkCapabilitiesAPI* cap_api) {
    if (vfs_api && !ARK_API_HAS_FIELD(vfs_api, ArkHostVfsAPI, unmount_scoped)) return 0u;
    if (lifecycle_api && !ARK_API_HAS_FIELD(lifecycle_api, ArkHostLifecycleAPI, unsubscribe_frame_tick)) return 0u;
    if (hook_api && !ARK_API_HAS_FIELD(hook_api, ArkHostHookAPI, is_code_patching_available)) return 0u;
    if (binding_api && !ARK_API_HAS_FIELD(binding_api, ArkHostBindingAPI, restore_code_patch)) return 0u;
    if (lua_bridge_api && !ARK_API_HAS_FIELD(lua_bridge_api, ArkHostLuaBridgeAPI, unregister_lua_hook_payload)) return 0u;
    if (cap_api && !ARK_API_HAS_FIELD(cap_api, ArkCapabilitiesAPI, is_offline_sandbox_capability_id)) return 0u;
    return ARK_CAPABILITIES_API_VERSION;
}
