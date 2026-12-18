#pragma once

#include <string_view>

namespace ark::runtime {

class ILuaBindingRegistrar;

namespace lua_bind {

// Built-in registrars are invoked by the generated projection table in startup order.
void register_root(ILuaBindingRegistrar& reg);
void register_wasm(ILuaBindingRegistrar& reg);
void register_vfs(ILuaBindingRegistrar& reg);
void register_charts(ILuaBindingRegistrar& reg);
void register_anomaly(ILuaBindingRegistrar& reg);
void register_ui(ILuaBindingRegistrar& reg);
void register_fx(ILuaBindingRegistrar& reg);
void register_settings(ILuaBindingRegistrar& reg);
void register_audio(ILuaBindingRegistrar& reg);
void register_game(ILuaBindingRegistrar& reg);
void register_scenes(ILuaBindingRegistrar& reg);
void register_storage(ILuaBindingRegistrar& reg);
void register_notes(ILuaBindingRegistrar& reg);
void register_catalog(ILuaBindingRegistrar& reg);
void register_aff(ILuaBindingRegistrar& reg);
void register_unlocks(ILuaBindingRegistrar& reg);
void register_parser(ILuaBindingRegistrar& reg);
void register_object(ILuaBindingRegistrar& reg);
void register_song_select(ILuaBindingRegistrar& reg);
void register_play(ILuaBindingRegistrar& reg);
void register_history(ILuaBindingRegistrar& reg);
void register_profile(ILuaBindingRegistrar& reg);
void register_results(ILuaBindingRegistrar& reg);
void register_net(ILuaBindingRegistrar& reg);
void register_events(ILuaBindingRegistrar& reg);
void register_registry(ILuaBindingRegistrar& reg);
void register_hooks(ILuaBindingRegistrar& reg);
void register_ipc(ILuaBindingRegistrar& reg);
void register_manager(ILuaBindingRegistrar& reg);
void register_chart_pipeline(ILuaBindingRegistrar& reg);
void register_input_pipeline(ILuaBindingRegistrar& reg);
void register_gfx(ILuaBindingRegistrar& reg);
void register_i18n(ILuaBindingRegistrar& reg);
void register_theme(ILuaBindingRegistrar& reg);
void register_platform(ILuaBindingRegistrar& reg);
void register_json(ILuaBindingRegistrar& reg);
void register_import_assets(ILuaBindingRegistrar& reg);
void register_song_assets(ILuaBindingRegistrar& reg);
void register_ui_extensions(ILuaBindingRegistrar& reg);
void register_pause_ui(ILuaBindingRegistrar& reg);
void register_reflect(ILuaBindingRegistrar& reg);
void register_webview(ILuaBindingRegistrar& reg);

// Convenience helper for standalone unit tests that omit RuntimeHost startup.
void register_kernel_bindings(ILuaBindingRegistrar& reg);

std::string_view scene_api_name(std::string_view native_name);

} // namespace lua_bind
} // namespace ark::runtime
