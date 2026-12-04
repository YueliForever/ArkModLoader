#include "script_host/bindings/lua_bind_common.hpp"
#include "script_host/bindings/lua_bindings.hpp"

#include "platform_bridge/platform_bridge_service.hpp"
#include "storage_service/settings_port.hpp"
#include "ui_service/native_menu_service.hpp"
#include "ui_service/settings_ui_injector.hpp"

#include <string>
#include <string_view>

namespace ark::runtime {

using lua_bind::caller_mod_id;
using lua_bind::get_host;
using lua_bind::invoke_lua_callback;
using lua_bind::retain_lua_ref;

namespace {

std::string_view resolve_mod_settings_owner(lua_State* L, std::string_view default_owner, int arg_idx) {
    if (lua_type(L, arg_idx) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, arg_idx, &len);
        if (s && len > 0) return std::string_view(s, len);
    }
    return default_owner;
}

std::function<void()> make_void_cb(lua_State* L, LuaScriptHost* host, int idx, const char* err_prefix) {
    if (!lua_isfunction(L, idx) || !host) return {};
    auto ref = retain_lua_ref(L, host, idx);
    const std::string mod_id = caller_mod_id(L);
    return [host, ref, mod_id, err_prefix]() {
        invoke_lua_callback(host, ref, mod_id, err_prefix, 0, [](lua_State*) {}, false);
    };
}

int commit_spec(lua_State* L, LuaScriptHost* host, SettingItemSpec&& spec) {
    auto* svc = host ? host->service<ISettingsPort>() : nullptr;
    const bool ok = svc && (spec.target == SettingTarget::ModConfig ? svc->register_mod_item(std::move(spec))
                                                                    : svc->register_item(std::move(spec)));
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

SettingItemSpec init_spec(lua_State* L, LuaScriptHost* host, SettingTarget target, SettingControlType type) {
    SettingItemSpec s;
    s.id = luaL_checkstring(L, 1);
    s.owner_mod_id = host ? caller_mod_id(L) : "";
    s.target = target;
    s.category = luaL_checkstring(L, 2);
    s.title = luaL_checkstring(L, 3);
    s.description = luaL_optstring(L, 4, "");
    s.type = type;
    return s;
}

int add_action_item(lua_State* L, SettingTarget target, const char* err_prefix, bool read_btn_label) {
    auto* host = get_host(L);
    auto spec = init_spec(L, host, target, SettingControlType::ActionButton);
    spec.on_action = make_void_cb(L, host, 5, err_prefix);
    if (read_btn_label && lua_type(L, 6) == LUA_TSTRING) {
        size_t len = 0;
        if (const char* b = lua_tolstring(L, 6, &len); b && len > 0) spec.options.emplace_back(b, len);
    }
    spec.submenu_id = luaL_optstring(L, read_btn_label ? 7 : 6, "");
    return commit_spec(L, host, std::move(spec));
}

int add_text_input_item(lua_State* L, SettingTarget target, const char* err_prefix) {
    auto* host = get_host(L);
    auto spec = init_spec(L, host, target, SettingControlType::TextInput);
    spec.default_text = luaL_optstring(L, 5, "");
    if (lua_isfunction(L, 6) && host) {
        auto ref = retain_lua_ref(L, host, 6);
        const std::string mod_id = caller_mod_id(L);
        spec.on_text_changed = [host, ref, mod_id, err_prefix](const std::string& val) {
            invoke_lua_callback(host, ref, mod_id, err_prefix, 1,
                                [&](lua_State* st) { lua_pushlstring(st, val.data(), val.size()); }, false);
        };
    }
    spec.hint = luaL_optstring(L, 7, "");
    spec.submenu_id = luaL_optstring(L, 8, "");
    return commit_spec(L, host, std::move(spec));
}

int add_submenu_item(lua_State* L, SettingTarget target, const char* err_prefix) {
    auto* host = get_host(L);
    auto spec = init_spec(L, host, target, SettingControlType::Submenu);
    spec.target_submenu_id = luaL_checkstring(L, 5);
    spec.on_action = make_void_cb(L, host, 6, err_prefix);
    if (lua_type(L, 7) == LUA_TSTRING) {
        size_t len = 0;
        if (const char* b = lua_tolstring(L, 7, &len); b && len > 0) spec.options.emplace_back(b, len);
    }
    spec.submenu_id = luaL_optstring(L, 8, "");
    return commit_spec(L, host, std::move(spec));
}

int update_setting_item(lua_State* L, SettingTarget target, const char* err_prefix) {
    auto* host = get_host(L);
    auto* svc = host ? host->service<ISettingsPort>() : nullptr;
    if (!svc || !lua_istable(L, 1)) { lua_pushboolean(L, 0); return 1; }
    SettingItemSpec spec;
    spec.target = target;
    spec.owner_mod_id = std::string(target == SettingTarget::ModConfig
                                        ? resolve_mod_settings_owner(L, caller_mod_id(L), 2)
                                        : std::string_view(caller_mod_id(L)));
    auto read_s = [&](const char* k, std::string& dst) {
        lua_getfield(L, 1, k);
        if (lua_type(L, -1) == LUA_TSTRING) {
            size_t len = 0;
            if (const char* s = lua_tolstring(L, -1, &len)) dst.assign(s, len);
        }
        lua_pop(L, 1);
    };
    read_s("id", spec.id); read_s("category", spec.category); read_s("title", spec.title);
    read_s("description", spec.description); read_s("text", spec.default_text);
    read_s("hint", spec.hint); read_s("submenu_id", spec.submenu_id);
    read_s("target_submenu_id", spec.target_submenu_id);
    lua_getfield(L, 1, "options");
    if (lua_istable(L, -1)) {
        for (lua_Integer i = 1, n = luaL_len(L, -1); i <= n; ++i) {
            lua_geti(L, -1, i);
            if (const char* s = lua_tostring(L, -1)) spec.options.emplace_back(s);
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    std::string btn_label;
    read_s("button_label", btn_label);
    if (!btn_label.empty() && spec.options.empty()) spec.options.push_back(std::move(btn_label));
    lua_getfield(L, 1, "on_action");
    spec.on_action = make_void_cb(L, host, lua_gettop(L), err_prefix);
    lua_pop(L, 1);
    const bool ok = (target == SettingTarget::ModConfig) ? svc->update_mod_item(std::move(spec))
                                                         : svc->update_item(std::move(spec));
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int register_change_listener(lua_State* L, bool per_mod, const char* err_prefix) {
    auto* host = get_host(L);
    const char* item_id = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    auto* svc = host ? host->service<ISettingsPort>() : nullptr;
    if (!svc) { lua_pushinteger(L, 0); return 1; }
    auto fn_ref = retain_lua_ref(L, host, 2);
    const std::string mod_id = caller_mod_id(L);
    auto cb = [host, fn_ref, mod_id, err_prefix](std::string_view id, int32_t opt, float fval) {
        invoke_lua_callback(host, fn_ref, mod_id, err_prefix, 3, [&](lua_State* st) {
            lua_pushlstring(st, id.data(), id.size());
            lua_pushinteger(st, opt);
            lua_pushnumber(st, static_cast<lua_Number>(fval));
        }, false);
    };
    lua_pushinteger(L, static_cast<lua_Integer>(
        per_mod ? svc->add_mod_change_listener(mod_id, item_id, std::move(cb))
                : svc->add_change_listener(mod_id, item_id, std::move(cb))));
    return 1;
}

} // namespace

int lua_settings_add_action(lua_State* L) { return add_action_item(L, SettingTarget::NativeSettings, "settings action error", false); }
int lua_settings_add_text_input(lua_State* L) { return add_text_input_item(L, SettingTarget::NativeSettings, "settings text_input error"); }
int lua_settings_add_submenu(lua_State* L) { return add_submenu_item(L, SettingTarget::NativeSettings, "settings submenu error"); }
int lua_settings_update_item(lua_State* L) { return update_setting_item(L, SettingTarget::NativeSettings, "settings update_item error"); }
int lua_settings_on_change(lua_State* L) { return register_change_listener(L, false, "settings on_change error"); }

int lua_settings_enable_native_page_injection(lua_State* L) {
    auto* host = get_host(L);
    const bool enable = lua_toboolean(L, 1) != 0;
    const bool ok = (host && host->service<NativeMenuService>()) &&
                    host->service<NativeMenuService>()->enable_native_settings_pages(enable);
    if (ok && host && host->service<SettingsUiInjector>() &&
        host->service<NativeMenuService>()->status().native_settings_hooked) {
        host->service<SettingsUiInjector>()->set_native_settings_button_enabled(!enable);
    }
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_mod_settings_add_action(lua_State* L) { return add_action_item(L, SettingTarget::ModConfig, "mod_settings action error", true); }
int lua_mod_settings_add_text_input(lua_State* L) { return add_text_input_item(L, SettingTarget::ModConfig, "mod_settings text_input error"); }
int lua_mod_settings_add_submenu(lua_State* L) { return add_submenu_item(L, SettingTarget::ModConfig, "mod_settings submenu error"); }
int lua_mod_settings_update_item(lua_State* L) { return update_setting_item(L, SettingTarget::ModConfig, "mod_settings update_item error"); }
int lua_mod_settings_on_change(lua_State* L) { return register_change_listener(L, true, "mod_settings on_change error"); }

int lua_mod_settings_open_config(lua_State* L) {
    auto* host = get_host(L);
    const char* mod_id = luaL_checkstring(L, 1);
    const ArkNodeHandle parent_root = static_cast<ArkNodeHandle>(luaL_checkinteger(L, 2));
    const char* display_name = luaL_optstring(L, 3, "");
    if (!host || !host->service<SettingsUiInjector>()) { lua_pushboolean(L, 0); return 1; }
    const bool ok = host->service<SettingsUiInjector>()->open_mod_config(
        mod_id, parent_root, display_name, make_void_cb(L, host, 4, "mod_settings on_close error"));
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int lua_mod_settings_is_config_open(lua_State* L) {
    auto* host = get_host(L);
    auto* inj = host ? host->service<SettingsUiInjector>() : nullptr;
    if (!inj || !inj->is_mod_config_open()) { lua_pushboolean(L, 0); lua_pushnil(L); return 2; }
    const auto& mid = inj->active_mod_config_id();
    lua_pushboolean(L, 1);
    lua_pushlstring(L, mid.data(), mid.size());
    return 2;
}

#include "generated/idl_settings_lua_bind.generated.hpp"

namespace lua_bind {

void register_settings(ILuaBindingRegistrar& reg) { idl_register_settings(reg); }

void register_mod_settings(ILuaBindingRegistrar& reg) {
    idl_register_mod_settings(reg);
    if (auto* host = dynamic_cast<LuaScriptHost*>(&reg)) {
        auto* inj = host->service<SettingsUiInjector>();
        auto* pb = host->service<PlatformBridgeService>();
        if (inj && pb) {
            if (!inj->has_text_input_handler()) {
                inj->set_text_input_handler([pb](const std::string& t, const std::string& h, const std::string& cur, auto done) {
                    (void)pb->show_text_input("__ark.settings_ui", t, h, cur, "OK", "Cancel",
                        [cb = std::move(done)](uint64_t, bool ok, const std::string& v) { if (cb) cb(ok, v); });
                });
            }
            if (!inj->has_file_pick_handler()) {
                inj->set_file_pick_handler([pb](const std::string& m, auto done) {
                    (void)pb->pick_file("__ark.settings_ui", m.empty() ? "*/*" : m,
                        [cb = std::move(done)](uint64_t, bool ok, const std::string& p, const std::string&) { if (cb) cb(ok, p); });
                });
            }
        }
    }
}

} // namespace lua_bind

} // namespace ark::runtime
