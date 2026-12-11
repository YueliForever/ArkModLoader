#pragma once

#include "ark/core/mod_bus.hpp"
#include "ark_api.h"
#include "ark_capabilities_api.h"
#include "ark_host_binding_api.h"
#include "ark_host_binding_meta_api.h"
#include "ark_host_hook_api.h"
#include "ark_host_json_api.h"
#include "ark_host_lifecycle_api.h"
#include "ark_host_lua_bridge_api.h"
#include "ark_host_vfs_api.h"

namespace ark::core {

/**
 * Owns and populates the C11 `ArkHostAPI` v2.0 bootstrap table and layered host
 * ModBus service tables (`ark:vfs`, `ark:lifecycle`, `ark:hook`, `ark:binding`, `ark:binding_meta`,
 * `ark:lua_bridge`, `ark:capabilities`), dispatching through `ArkLoader::active_instance()`.
 */
class HostApiExporter {
public:
    HostApiExporter();
    ~HostApiExporter() = default;

    HostApiExporter(const HostApiExporter&) = delete;
    HostApiExporter& operator=(const HostApiExporter&) = delete;

    void export_layered_tables(ModBus& mod_bus) const;

    [[nodiscard]] const ArkHostAPI& host_api() const noexcept { return host_api_; }
    [[nodiscard]] const ArkHostVfsAPI& host_vfs_api() const noexcept { return host_vfs_api_; }
    [[nodiscard]] const ArkHostLifecycleAPI& host_lifecycle_api() const noexcept { return host_lifecycle_api_; }
    [[nodiscard]] const ArkHostHookAPI& host_hook_api() const noexcept { return host_hook_api_; }
    [[nodiscard]] const ArkHostBindingAPI& host_binding_api() const noexcept { return host_binding_api_; }
    [[nodiscard]] const ArkHostLuaBridgeAPI& host_lua_bridge_api() const noexcept { return host_lua_bridge_api_; }
    [[nodiscard]] const ArkHostJsonAPI& host_json_api() const noexcept { return host_json_api_; }
    [[nodiscard]] const ArkCapabilitiesAPI& capabilities_api() const noexcept { return capabilities_api_; }

private:
    ArkHostAPI host_api_{};
    ArkHostVfsAPI host_vfs_api_{};
    ArkHostLifecycleAPI host_lifecycle_api_{};
    ArkHostHookAPI host_hook_api_{};
    ArkHostBindingAPI host_binding_api_{};
    ArkHostBindingMetaAPI host_binding_meta_api_{};
    ArkHostLuaBridgeAPI host_lua_bridge_api_{};
    ArkHostJsonAPI host_json_api_{};
    ArkCapabilitiesAPI capabilities_api_{};
    ArkDispatchAPI dispatch_api_{};
    ArkEventV2API event_v2_api_{};
};

} // namespace ark::core
