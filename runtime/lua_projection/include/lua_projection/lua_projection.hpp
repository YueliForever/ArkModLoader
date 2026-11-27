#pragma once

namespace ark::runtime {

class EventSubscriptionScope;
class ILuaBindingRegistrar;
class LuaScriptHost;
class ModuleRegistry;
class TypedEventBus;

/**
 * Projects every active kernel module's public services/ports onto Lua via
 * `ILuaBindingRegistrar` in topological startup order without coupling any
 * kernel module to Lua or `ark_script_host`.
 */
void register_kernel_lua_projections(const ModuleRegistry& modules, ILuaBindingRegistrar& reg);

/**
 * Binds domain TypedEventBus events (`NoteJudgedBusEvent`, `SpecialSceneActionBusEvent`,
 * `AnomalyCustomDispatchEvent`) onto `LuaScriptHost` callbacks from the projection layer.
 */
void bind_kernel_lua_event_projections(TypedEventBus& events,
                                       LuaScriptHost& lua,
                                       EventSubscriptionScope& subs);

} // namespace ark::runtime
