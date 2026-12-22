-- =============================================================================
-- main.lua — 搭档工坊 (ark.partner_studio) Companion WebView Mod
--
-- Features:
--   * Full modal WebView Partner Studio (authentic Arcaea frosted crystal kit)
--   * Transparent floating HUD calibration bar (`persist_across_scenes = true`)
--     for real-time native-scene standing art drag/scale/rotate calibration
--   * Zero-conflict native entry buttons on MainMenuScene & PartnerSelectDialog
--   * Mod Config launcher action & `ark.dispatch` integration
-- =============================================================================

local rpc = require("core.rpc")
local native_entry = require("ui.native_entry")

local MOD_ID = "ark.partner_studio"

local runtime = {
    handle = 0,
    active_scene = "MainMenuScene",
    drag_mode = false,
    drag_partner_id = "",
    drag_scene_key = "default",
    switching_surface = false,
}

local function native_scene_to_key(scene_name)
    local s = tostring(scene_name or "")
    if s == "MainMenuScene" then return "main_menu" end
    if s == "PartnerSelectDialog" or s == "PartnerSelectExpandedViewLayer" then return "partner_select" end
    if s:find("ResultScene", 1, true) then return "result" end
    return "main_menu"
end

local function setting_bool(key, fallback)
    if ark and ark.settings and ark.settings.get_option then
        local ok, v = pcall(ark.settings.get_option, key)
        if ok and v ~= nil then
            if type(v) == "boolean" then return v end
            if type(v) == "number" then return v ~= 0 end
        end
    end
    return fallback
end

local function is_webview_open()
    return runtime.handle ~= 0
        and ark ~= nil and ark.webview ~= nil and ark.webview.is_open ~= nil
        and ark.webview.is_open(runtime.handle)
end

local function close_webview(reason)
    if runtime.handle ~= 0 and ark and ark.webview and ark.webview.close then
        local h = runtime.handle
        runtime.handle = 0
        pcall(ark.webview.close, h, reason or "closed")
    else
        runtime.handle = 0
    end
end

local function notify_refresh()
    if is_webview_open() and ark.webview.post_message then
        pcall(ark.webview.post_message, runtime.handle, "studio:refresh", {})
    end
end

local open_studio_surface -- forward declaration

local function enter_drag_mode(partner_id, scene_key)
    if not (ark and ark.partners and ark.partners.begin_drag_calibration) then
        return false, "drag calibration API unavailable"
    end
    local target_scene = (type(scene_key) == "string" and scene_key ~= "")
        and scene_key
        or "default"
    local ok = ark.partners.begin_drag_calibration(partner_id, target_scene)
    if not ok then
        return false, "failed to start native drag calibration"
    end
    runtime.drag_mode = true
    runtime.drag_partner_id = partner_id
    runtime.drag_scene_key = target_scene

    if ark.webview and ark.webview.is_available and ark.webview.is_available() then
        runtime.switching_surface = true
        close_webview("switch_to_calibration")
        runtime.switching_surface = false
        if not open_studio_surface(true) then
            runtime.drag_mode = false
            ark.partners.end_drag_calibration(false)
            open_studio_surface(false)
            return false, "failed to open calibration surface"
        end
    end
    return true
end

local function exit_drag_mode(commit)
    local committed = false
    if ark and ark.partners and ark.partners.end_drag_calibration then
        committed = ark.partners.end_drag_calibration(commit == true) == true
    end
    runtime.drag_mode = false

    if ark and ark.webview and ark.webview.is_available and ark.webview.is_available() then
        runtime.switching_surface = true
        close_webview("switch_to_studio")
        runtime.switching_surface = false
        open_studio_surface(false)
    end
    if commit and not committed then return false, "failed to save partner transform" end
    return true
end

local function make_hooks()
    return {
        runtime_ctx = runtime,
        notify_refresh = notify_refresh,
        enter_drag_mode = enter_drag_mode,
        exit_drag_mode = exit_drag_mode,
        close_studio = function(reason)
            if runtime.drag_mode and ark and ark.partners and ark.partners.end_drag_calibration then
                pcall(ark.partners.end_drag_calibration, false)
                runtime.drag_mode = false
            end
            close_webview(reason)
        end,
    }
end

open_studio_surface = function(calibration_bar)
    if not (ark and ark.webview and ark.webview.is_available and ark.webview.is_available()) then
        if ark and ark.platform and ark.platform.show_toast then
            pcall(ark.platform.show_toast, "当前环境不支持 WebView，无法打开搭档工坊", "short")
        end
        return false
    end

    if is_webview_open() then
        close_webview("reopen")
    end

    local is_cal = calibration_bar == true
    local surface_handle
    local opts = {
        entry = "web/index.html",
        title = is_cal and "搭档立绘校准" or "搭档工坊 · Partner Studio",
        mode = is_cal and "fullscreen" or "modal",
        width_ratio = is_cal and 1.0 or 0.94,
        height_ratio = is_cal and 1.0 or 0.90,
        transparent = is_cal,
        backdrop_dismiss = not is_cal,
        close_on_back = not is_cal,
        close_on_gameplay = true,
        allow_vfs_assets = true,
        persist_across_scenes = is_cal,
        initial_data = rpc.build_state(runtime),
        on_invoke = function(method, payload, reply)
            local ok, result, err = pcall(rpc.handle, method, payload, reply, make_hooks())
            if not ok then return nil, tostring(method) .. " - " .. tostring(result) end
            return result, err
        end,
        on_close = function(reason)
            -- A delayed close from the previous WebView must not cancel the new HUD.
            if surface_handle and surface_handle ~= runtime.handle then return end
            runtime.handle = 0
            if not runtime.switching_surface and runtime.drag_mode then
                runtime.drag_mode = false
                if ark and ark.partners and ark.partners.end_drag_calibration then
                    pcall(ark.partners.end_drag_calibration, false)
                end
            end
            if ark and ark.log then
                ark.log("debug", "[ark.partner_studio] WebView closed: " .. tostring(reason))
            end
        end,
    }

    local h, err = ark.webview.open(opts)
    if not h then
        if ark and ark.log then
            ark.log("warn", "[ark.partner_studio] WebView open failed: " .. tostring(err))
        end
        return false
    end
    surface_handle = h
    runtime.handle = h
    return true
end

local function open_partner_studio(origin_scene)
    if type(origin_scene) == "string" and origin_scene ~= "" then
        runtime.active_scene = origin_scene
    end
    if runtime.drag_mode then
        return open_studio_surface(true)
    end
    return open_studio_surface(false)
end

native_entry.set_on_open(open_partner_studio)

local function mount_for_scene(scene_name, root, allow_without_ref)
    if not root or root == 0 then return end
    if scene_name == "MainMenuScene" then
        runtime.active_scene = scene_name
        native_entry.mount_main_menu(root, setting_bool("show_main_menu_entry", true), allow_without_ref)
    elseif scene_name == "PartnerSelectDialog" then
        runtime.active_scene = scene_name
        native_entry.mount_partner_select(root, setting_bool("show_partner_select_entry", true))
    end
end

local function mount_for_active_scenes()
    if not (ark and ark.scenes) then return end
    if ark.scenes.current then
        local ok, cur = pcall(ark.scenes.current)
        if ok and type(cur) == "table" and type(cur.name) == "string" and cur.root and cur.root ~= 0 then
            mount_for_scene(cur.name, cur.root, true)
        end
    end
    if ark.scenes.list then
        local ok, list = pcall(ark.scenes.list)
        if ok and type(list) == "table" then
            for _, item in ipairs(list) do
                if type(item) == "table" and item.valid ~= false and type(item.name) == "string"
                    and item.root and item.root ~= 0 then
                    mount_for_scene(item.name, item.root, true)
                end
            end
        end
    end
end

-- Scene lifecycle hooks: mount zero-conflict entry buttons & keep active scene in sync
if ark and ark.events then
    if ark.events.on_scene_init then
        ark.events.on_scene_init(function(scene_name, root)
            if scene_name == "MainMenuScene" then
                mount_for_scene(scene_name, root, false)
            end
        end)
    end
    if ark.events.on_scene_enter then
        ark.events.on_scene_enter(function(scene_name, root)
            if type(scene_name) == "string" and scene_name ~= "" and scene_name ~= "TopBar" then
                runtime.active_scene = scene_name
            end
            if scene_name == "MainMenuScene" or scene_name == "PartnerSelectDialog" then
                mount_for_scene(scene_name, root, true)
            end
            if is_webview_open() and runtime.drag_mode and ark.webview.post_message then
                pcall(ark.webview.post_message, runtime.handle, "studio:scene_changed", {
                    scene = runtime.active_scene,
                })
            end
        end)
    end
    if ark.events.on_scene_exit then
        ark.events.on_scene_exit(function(scene_name, root)
            if scene_name == "MainMenuScene" then
                native_entry.clear_main_menu(root)
            elseif scene_name == "PartnerSelectDialog" then
                native_entry.clear_partner_select(root)
            end
        end)
    end
end

-- Mod Config action item so players can also open Partner Studio from Mod Manager -> Config
if ark and ark.settings then
    if ark.settings.add_action then
        ark.settings.add_action(
            "open_partner_studio",
            "general",
            "打开搭档工坊",
            "启动自定义搭档可视化工作台（立绘/菱形头像/Spine 4.2/技能配置/导入导出）",
            function()
                if ark.settings and ark.settings.close_config then
                    pcall(ark.settings.close_config, true)
                end
                open_partner_studio(runtime.active_scene)
            end,
            "启动工坊"
        )
    end
    if ark.settings.on_change then
        ark.settings.on_change("show_main_menu_entry", function()
            if setting_bool("show_main_menu_entry", true) then
                mount_for_active_scenes()
            else
                native_entry.clear_main_menu()
            end
        end)
        ark.settings.on_change("show_partner_select_entry", function()
            if setting_bool("show_partner_select_entry", true) then
                mount_for_active_scenes()
            else
                native_entry.clear_partner_select()
            end
        end)
    end
end

-- Mount immediately if hot-enabled while MainMenuScene or PartnerSelectDialog is already open
mount_for_active_scenes()

-- Cross-mod / test dispatch hooks (strict `<owner_mod_id>:<action>` channel format)
if ark and ark.dispatch and ark.dispatch.register then
    ark.dispatch.register("ark.partner_studio:open", function(payload)
        local scene = type(payload) == "table" and payload.scene or runtime.active_scene
        local ok = open_partner_studio(scene)
        return { ok = ok }
    end)
    ark.dispatch.register("ark.partner_studio:rpc", function(payload)
        if type(payload) ~= "table" or type(payload.method) ~= "string" then
            return { ok = false, error = "missing method" }
        end
        local res, err = rpc.handle(payload.method, payload.payload, nil, make_hooks())
        if res == nil and err ~= nil then
            return { ok = false, error = tostring(err) }
        end
        return { ok = true, result = res }
    end)
end

if ark and ark.log then
    ark.log("info", "[ark.partner_studio] Partner Studio companion mod initialized")
end
