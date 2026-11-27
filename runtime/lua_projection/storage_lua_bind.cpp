#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "storage_service/mod_storage_service.hpp"

#include <filesystem>
#include <string>

namespace ark::runtime {

int lua_storage_data_dir(lua_State* L) {
    auto* host = lua_bind::get_host(L);
    auto* svc = host ? host->service<ModStorageService>() : nullptr;
    const std::string mod_id = lua_bind::caller_mod_id(L);
    if (!svc || mod_id.empty()) { lua_pushnil(L); return 1; }
    const std::string dir = svc->mod_files_root(mod_id);
    if (dir.empty()) { lua_pushnil(L); return 1; }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    lua_pushlstring(L, dir.data(), dir.size());
    return 1;
}

#include "generated/idl_storage_lua_bind.generated.hpp"

namespace lua_bind {

void register_storage(ILuaBindingRegistrar& reg) {
    idl_register_storage(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
