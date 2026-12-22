-- Prioritized per-instance Widget::releaseUpEvent() redirect on soloButton.
-- Preserves vanilla press animation and falls through cleanly when inactive or unregistered.
local state = require("core.state")
local M = {}
local REDIRECT_PRIORITY = 100
local mm = { scene_root = 0, solo_btn = 0, redirect_id = 0, frame_tick = 0, recover_tick = 0 }

function M.set_on_open_studio(fn)
    mm.on_open_studio = fn
end

function M.is_attached_to(root)
    if not root or root == 0 then return false end
    return mm.scene_root == root
        and mm.solo_btn ~= 0
        and ark ~= nil and ark.ui ~= nil and ark.ui.is_valid ~= nil
        and ark.ui.is_valid(root) and ark.ui.is_valid(mm.solo_btn)
end

local function should_intercept()
    return state.settings.entry_mode == state.ENTRY_MODE.HIJACK_PLAY
        and not state.runtime.native_passthrough
        and not state.runtime.studio_open
end

local function clear_button_redirect()
    if mm.redirect_id ~= 0 and ark and ark.ui and ark.ui.unregister_button_redirect then
        pcall(ark.ui.unregister_button_redirect, mm.redirect_id)
    end
    mm.redirect_id = 0
end

local function ensure_button_redirect()
    if mm.solo_btn == 0 or not ark or not ark.ui then return end
    if not should_intercept() then
        clear_button_redirect()
        return
    end
    if not ark.ui.is_valid or not ark.ui.is_valid(mm.solo_btn) then
        clear_button_redirect()
        mm.solo_btn = 0
        return
    end
    if mm.redirect_id ~= 0 then return end
    if ark.ui.register_button_redirect then
        mm.redirect_id = ark.ui.register_button_redirect(mm.solo_btn, function()
            if should_intercept() and type(mm.on_open_studio) == "function" then
                mm.on_open_studio()
                return true
            end
            return false
        end, REDIRECT_PRIORITY) or 0
    end
end

local function find_solo_button(root)
    if not root or root == 0 or not ark or not ark.ui or not ark.ui.is_valid or not ark.ui.is_valid(root) then
        return 0
    end
    if ark.ui.get_by_id then
        local ok, h = pcall(ark.ui.get_by_id, "ark:main-menu/play-button", root)
        if ok and h and h ~= 0 and ark.ui.is_valid(h) then
            return h
        end
    end
    if ark.ui.find_child_recursive then
        for _, name in ipairs({ "soloButton", "playButton", "play_button", "play" }) do
            local ok, h = pcall(ark.ui.find_child_recursive, root, name, 8)
            if ok and h and h ~= 0 and ark.ui.is_valid(h) then
                return h
            end
        end
    end
    return 0
end

function M.sync()
    if mm.scene_root ~= 0 and (mm.solo_btn == 0 or not ark.ui.is_valid(mm.solo_btn)) then
        clear_button_redirect()
        mm.solo_btn = find_solo_button(mm.scene_root)
    end
    ensure_button_redirect()
end

function M.get_solo_button()
    if mm.solo_btn ~= 0 and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(mm.solo_btn) then
        return mm.solo_btn
    end
    local root = mm.scene_root ~= 0 and mm.scene_root or state.runtime.current_scene_root
    if root and root ~= 0 then
        local solo = find_solo_button(root)
        if solo ~= 0 then
            mm.solo_btn = solo
            return solo
        end
    end
    return 0
end

function M.trigger_native_play()
    state.runtime.native_passthrough = true
    clear_button_redirect()
    local solo = M.get_solo_button()
    if solo ~= 0 and ark and ark.ui and ark.ui.tap_node then
        local ok, tapped = pcall(ark.ui.tap_node, solo)
        if ok and tapped == true then
            return true
        end
    end
    return false
end

function M.apply(scene_root)
    if not scene_root or scene_root == 0 then
        M.teardown()
        return
    end
    if mm.scene_root == scene_root and mm.solo_btn ~= 0
        and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(mm.solo_btn) then
        M.sync()
        return
    end
    M.teardown()
    mm.scene_root = scene_root
    M.sync()
end

function M.teardown()
    clear_button_redirect()
    mm.scene_root = 0
    mm.solo_btn = 0
    mm.frame_tick = 0
end

function M.on_frame()
    if mm.scene_root == 0 then
        if should_intercept() and ark and ark.scenes and ark.scenes.current then
            mm.recover_tick = mm.recover_tick + 1
            if mm.recover_tick >= 15 then
                mm.recover_tick = 0
                local ok_c, cur = pcall(ark.scenes.current)
                if ok_c and type(cur) == "table" then
                    local nm = tostring(cur.name or "")
                    local rt = tonumber(cur.root) or 0
                    if (nm == "MainMenuScene" or nm == "MainMenu") and rt ~= 0
                        and ark.ui and ark.ui.is_valid and ark.ui.is_valid(rt) then
                        state.runtime.current_scene = "MainMenuScene"
                        state.runtime.current_scene_root = rt
                        M.apply(rt)
                    end
                end
            end
        end
        return
    end
    mm.recover_tick = 0
    if not ark or not ark.ui or not ark.ui.is_valid or not ark.ui.is_valid(mm.scene_root) then
        clear_button_redirect()
        mm.scene_root = 0
        mm.solo_btn = 0
        return
    end
    if not should_intercept() then
        clear_button_redirect()
    elseif mm.solo_btn == 0 or not ark.ui.is_valid(mm.solo_btn) or mm.redirect_id == 0 then
        mm.frame_tick = mm.frame_tick + 1
        if mm.frame_tick <= 6 or mm.frame_tick % 4 == 0 then M.sync() end
    end
end

return M
