#include "lua_projection/lua_projection.hpp"

#include <string_view>

#include "anomaly_service/anomaly_service.hpp"
#include "anomaly_service/specialscene_port.hpp"
#include "gameplay_service/gameplay_telemetry.hpp"
#include "generated/kernel_lua_registrars.generated.hpp"
#include "host/module_registry.hpp"
#include "script_host/bindings/lua_bindings.hpp"
#include "script_host/lua_script_host.hpp"

namespace ark::runtime {

void register_kernel_lua_projections(const ModuleRegistry& modules, ILuaBindingRegistrar& reg) {
    lua_bind::generated::register_base_lua_projections(reg);
    for (const std::string_view mod_id : modules.startup_order()) {
        (void)lua_bind::generated::register_module_lua_projections(mod_id, reg);
    }
}

void bind_kernel_lua_event_projections(TypedEventBus& events,
                                       LuaScriptHost& lua,
                                       EventSubscriptionScope& subs) {
    subs.subscribe<NoteJudgedBusEvent>(events, [&lua](const NoteJudgedBusEvent& ev) {
        if (!ev.note || !ev.telemetry) return;
        const NoteJudgedLuaPayload payload{ev.note->judge_type, ev.note->early_late, ev.telemetry, ev.note};
        lua.dispatch_event_payload(idl::LuaEventSlot::NoteJudged, &payload);
    });

    subs.subscribe<SpecialSceneActionBusEvent>(events, [&lua](const SpecialSceneActionBusEvent& ev) {
        if (!ev.action) return;
        const SpecialSceneActionLuaPayload payload{ev.song_id, ev.action};
        lua.dispatch_event_payload(idl::LuaEventSlot::SpecialSceneAction, &payload, {.song_id = ev.song_id});
    });

    subs.subscribe<AnomalyCustomDispatchEvent>(events, [&lua](const AnomalyCustomDispatchEvent& ev) {
        if (!ev.allow_original) return;
        if (!lua.dispatch_anomaly_event(ev.class_name, ev.slot, ev.dt)) {
            *ev.allow_original = false;
        }
    });
}

namespace lua_bind {

void register_kernel_bindings(ILuaBindingRegistrar& reg) {
    generated::register_all_kernel_lua_projections(reg);
}

} // namespace lua_bind

} // namespace ark::runtime
