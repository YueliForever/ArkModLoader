-- Special ArcTap / Song SFX unified path resolver mod (v2.x paradigm).
-- Native Arcaea hardcodes `file:///android_asset/songs/<song_id>/<sfx>.ogg` (APK assets only),
-- bypassing VFS mounts, imported custom songs, and hot-update `cb/active/` overrides.
-- Uses declarative mod.json settings + embedded `ark_stdlib.event_helpers` + `ark.audio.add_sfx_resolver`.

local ok_ev, std_ev = pcall(require, "ark_stdlib.event_helpers")
local enabled_key = "enabled"

if ark.settings then
    ark.settings.add_category("general", "音频补丁", 10)
    ark.settings.add_toggle(enabled_key, "general", "特殊天键音频补丁",
        "支持热更新与自制曲特殊音效", {"关闭", "打开"}, 1)
    if ark.settings.enable_native_page_injection then
        ark.settings.enable_native_page_injection(true)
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

local function is_patch_enabled()
    if ok_ev and std_ev.get_setting then
        return std_ev.get_setting(enabled_key, "option", 1) ~= 0
    end
    return not (ark.settings and ark.settings.get_option(enabled_key) == 0)
end

if ark.audio and ark.audio.add_sfx_resolver and ark.vfs and ark.vfs.resolve_host_path then
    ark.audio.add_sfx_resolver(function(raw_path)
        if not is_patch_enabled() then
            return nil
        end
        local vpath = extract_virtual_path(raw_path)
        if not vpath or vpath == "" then return nil end
        vpath = vpath:gsub("^/+", "")
        local host_path = ark.vfs.resolve_host_path(vpath)
        if host_path and host_path ~= "" and host_path ~= raw_path then
            return host_path
        end
        return nil
    end, 50)
    ark.log("info", "Special ArcTap SFX patch v2 active (hook=" ..
        tostring(ark.audio.has_sfx_hook and ark.audio.has_sfx_hook() or false) .. ")")
else
    ark.log("warn", "Special ArcTap SFX patch requires ark.audio.add_sfx_resolver & ark.vfs.resolve_host_path")
end
