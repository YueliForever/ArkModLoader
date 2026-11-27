-- Special ArcTap / Song SFX unified path resolver mod.
-- Native Arcaea hardcodes `file:///android_asset/songs/<song_id>/<sfx>.ogg` (APK assets only),
-- bypassing VFS mounts, imported custom songs, and hot-update `cb/active/` overrides.
-- Using SDK's `ark.audio.add_sfx_resolver` + `ark.vfs.resolve_host_path`, any SFX requested via
-- `AudioProviderFMODAndroid::preloadSFXInternal` is resolved in standard order:
--   1) VFS mounts (Mod overlays & imported custom song folders)
--   2) Host FileUtils search paths (hot-update `cb/active/` & writable overrides)
--   3) Original APK `file:///android_asset/...` fallback (by returning nil)

local enabled_key = "ark.arctap_sfx_patch.enabled"
local category = "features"

if ark.settings then
    ark.settings.add_category(category, "功能", 20)
    ark.settings.add_toggle(enabled_key, category, "特殊天键音频补丁",
        "支持热更新与自制曲特殊音效", {"关闭", "打开"}, 1)
    if ark.settings.enable_native_page_injection then
        ark.settings.enable_native_page_injection(true)
    end
end

-- Per-Mod Private Config UI (ark.mod_settings -> ModManager "配置")
if ark.mod_settings then
    local syncing = false
    ark.mod_settings.add_category("general", "音频补丁", 10)
    ark.mod_settings.add_toggle("enabled", "general", "特殊天键音频补丁",
        "支持热更新与自制曲特殊音效", {"关闭", "打开"},
        (ark.settings and ark.settings.get_option(enabled_key)) or 1)
    ark.mod_settings.on_change("enabled", function(_, opt)
        if syncing or not ark.settings then return end
        syncing = true
        ark.settings.set_option(enabled_key, opt)
        syncing = false
    end)
    if ark.settings then
        ark.settings.on_change(enabled_key, function(_, opt)
            if syncing then return end
            syncing = true
            ark.mod_settings.set_option("enabled", opt)
            syncing = false
        end)
    end
end

local ASSET_URI_PREFIX = "file:///android_asset/"
local ASSETS_PREFIX = "assets/"

local function extract_virtual_path(raw_path)
    if type(raw_path) ~= "string" or raw_path == "" then return nil end
    if raw_path:sub(1, #ASSET_URI_PREFIX) == ASSET_URI_PREFIX then
        return raw_path:sub(#ASSET_URI_PREFIX + 1)
    end
    if raw_path:sub(1, #ASSETS_PREFIX) == ASSETS_PREFIX then
        return raw_path:sub(#ASSETS_PREFIX + 1)
    end
    if raw_path:sub(1, 1) ~= "/" then
        return raw_path
    end
    return nil
end

if ark.audio and ark.audio.add_sfx_resolver and ark.vfs and ark.vfs.resolve_host_path then
    ark.audio.add_sfx_resolver(function(raw_path)
        if ark.settings and ark.settings.get_option(enabled_key) == 0 then
            return nil
        end
        local vpath = extract_virtual_path(raw_path)
        if not vpath or vpath == "" then return nil end
        -- Strip any redundant leading slashes
        vpath = vpath:gsub("^/+", "")
        local host_path = ark.vfs.resolve_host_path(vpath)
        if host_path and host_path ~= "" and host_path ~= raw_path then
            return host_path
        end
        return nil
    end, 50)
    ark.log("info", "Special ArcTap SFX patch active (hook=" ..
        tostring(ark.audio.has_sfx_hook and ark.audio.has_sfx_hook() or false) .. ")")
else
    ark.log("warn", "Special ArcTap SFX patch requires ark.audio.add_sfx_resolver & ark.vfs.resolve_host_path")
end
