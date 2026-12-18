#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "anomaly_service/anomaly_service.hpp"
#include "anomaly_service/specialscene_port.hpp"

#include "generated/anomaly_lua_deps.generated.hpp"

namespace ark::runtime {

#include "generated/idl_anomaly_lua_bind.generated.hpp"

namespace lua_bind {

void register_anomaly(ILuaBindingRegistrar& reg) {
    bind_anomaly_ports(reg);
    idl_register_anomaly(reg);
    if (auto* host = dynamic_cast<LuaScriptHost*>(&reg)) {
        host->set_event_payload_pusher(
            idl::LuaEventSlot::SpecialSceneAction,
            [](lua_State* L, const void* raw) {
                const auto* p = static_cast<const SpecialSceneActionLuaPayload*>(raw);
                if (p) {
                    lua_pushlstring(L, p->song_id.data(), p->song_id.size());
                    if (p->action) {
                        encode_specialscene_action(L, *p->action);
                    } else {
                        lua_newtable(L);
                    }
                } else {
                    lua_pushliteral(L, "");
                    lua_newtable(L);
                }
            });
    }
}

} // namespace lua_bind

} // namespace ark::runtime
