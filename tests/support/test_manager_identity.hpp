#pragma once

#include "ark/core/activation.hpp"
#include "script_host/lua_script_host.hpp"

namespace ark::tests {

// For isolated Lua fixtures without a package loader. RuntimeHost tests use
// the actual system bundle. Only this issuance happens in the owner scope.
inline void provision_test_manager(runtime::LuaScriptHost& lua, uint32_t grants = 0) {
    core::ModManifest manifest;
    manifest.manifest_version = 2;
    manifest.id = "ark.mod_manager";
    manifest.capabilities = grants;
    core::OwnerScope scope(core::issue_owner(manifest, core::Backend::Lua, 0, {}, core::Authority::Manager));
    lua.set_mod_capabilities(manifest.id, grants);
}

} // namespace ark::tests
