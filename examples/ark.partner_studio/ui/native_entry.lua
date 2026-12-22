-- =============================================================================
-- ui/native_entry.lua — Zero-conflict Native Cocos2d-x Entry Buttons
-- Mounts Partner Studio entry button in:
--   1. MainMenuScene (prefers shared `ark:main-menu/bottom-actions` AxisLayout)
--   2. PartnerSelectDialog (safe-area top-right Arcaea crystal button)
-- =============================================================================

local M = {}

local BTN_NORMAL_TEX       = "img/1080/ark_partner_studio/partner_studio_button.png"
local BTN_PRESSED_TEX      = "img/1080/ark_partner_studio/partner_studio_button_pressed.png"
local BTN_FALLBACK_TEX     = "img/1080/customize/themes-btn.png"
local BTN_FALLBACK_PRS_TEX = "img/1080/customize/themes-btn-pressed.png"
local BTN_TAG_BG_TEX       = "img/1080/customize/theme-custom-tag.png"
local BTN_PRIMARY_TEX      = "img/1080/ark_mod_manager/btn_primary.png"
local BTN_PRIMARY_PRS_TEX  = "img/1080/ark_mod_manager/btn_primary_pressed.png"

local state = {
    on_open = nil,
    mm_root = 0,
    mm_btn = 0,
    mm_btn_id = 0,
    mm_mirrored_ref = false,
    ps_root = 0,
    ps_btn = 0,
    ps_btn_id = 0,
}

local function detect_lang()
    if ark and ark.i18n and ark.i18n.get_locale then
        local ok, loc = pcall(ark.i18n.get_locale)
        if ok and type(loc) == "string" and loc ~= "" then
            local lower = loc:lower()
            if lower:find("hant") or lower:find("tw") or lower:find("hk") then
                return "zh-Hant"
            elseif lower:find("zh") or lower:find("cn") then
                return "zh-Hans"
            end
            return "en"
        end
    end
    return "zh-Hans"
end

local function tr(zh, tw, en)
    local l = detect_lang()
    if l == "zh-Hant" then return tw or zh end
    if l == "en" then return en or zh end
    return zh
end

local function create_label(parent, text, scale, z)
    if not (ark and ark.ui and ark.ui.create_label) then return 0 end
    local lbl = ark.ui.create_label(parent, text, scale or 0.47, z or 3)
    return lbl or 0
end

-- Creates a real cocos2d::ui::Button and verifies the texture actually resolved
-- (contentSize > 1x1). If a texture is missing, Cocos2d-x returns an empty 0x0
-- ui::Button which would be invisible and untappable, so we discard it and try
-- the next verified fallback texture pair.
local function create_checked_button(parent, tex_pairs, z, on_click)
    if ark.ui.create_native_button then
        for _, pair in ipairs(tex_pairs) do
            local btn = ark.ui.create_native_button(parent, pair[1], pair[2] or pair[1], z, on_click) or 0
            if btn ~= 0 then
                local bw, bh = ark.ui.get_content_size(btn)
                if bw and bw > 1.0 and bh and bh > 1.0 then
                    return btn, bw, bh, 0
                end
                if ark.ui.is_valid and ark.ui.is_valid(btn) then
                    pcall(ark.ui.remove, btn)
                end
            end
        end
    end

    if ark.ui.create_sprite then
        for _, pair in ipairs(tex_pairs) do
            local sp = ark.ui.create_sprite(parent, pair[1], z) or 0
            if sp ~= 0 then
                local bw, bh = ark.ui.get_content_size(sp)
                if bw and bw > 1.0 and bh and bh > 1.0 then
                    local reg_id = 0
                    if ark.ui.intercept_node_tap then
                        reg_id = ark.ui.intercept_node_tap(sp, on_click) or 0
                    end
                    if reg_id ~= 0 then return sp, bw, bh, reg_id end
                end
                if ark.ui.is_valid and ark.ui.is_valid(sp) then
                    pcall(ark.ui.remove, sp)
                end
            end
        end
    end

    return 0, 0, 0, 0
end

function M.set_on_open(fn)
    state.on_open = fn
end

function M.clear_main_menu(root)
    if root and root ~= 0 and root ~= state.mm_root then return end
    if state.mm_btn_id ~= 0 and ark and ark.ui and ark.ui.remove_node_interceptor then
        pcall(ark.ui.remove_node_interceptor, state.mm_btn_id)
    end
    state.mm_btn_id = 0
    if state.mm_btn ~= 0 and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(state.mm_btn) then
        pcall(ark.ui.remove, state.mm_btn)
    end
    state.mm_btn = 0
    state.mm_root = 0
    state.mm_mirrored_ref = false
end

function M.clear_partner_select(root)
    if root and root ~= 0 and root ~= state.ps_root then return end
    if state.ps_btn_id ~= 0 and ark and ark.ui and ark.ui.remove_node_interceptor then
        pcall(ark.ui.remove_node_interceptor, state.ps_btn_id)
    end
    state.ps_btn_id = 0
    if state.ps_btn ~= 0 and ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(state.ps_btn) then
        pcall(ark.ui.remove, state.ps_btn)
    end
    state.ps_btn = 0
    state.ps_root = 0
end

function M.clear_all()
    M.clear_main_menu()
    M.clear_partner_select()
end

function M.mount_main_menu(root, enabled, allow_without_ref)
    if not enabled then
        M.clear_main_menu()
        return
    end
    if not root or root == 0 or not (ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(root)) then
        return
    end

    local ref = ark.ui.get_customize_button and ark.ui.get_customize_button(root) or 0
    if ref == 0 and not allow_without_ref then
        return
    end

    if state.mm_root == root and state.mm_btn ~= 0 and ark.ui.is_valid(state.mm_btn) then
        if state.mm_mirrored_ref or ref == 0 then
            return
        end
    end

    M.clear_main_menu()
    state.mm_root = root
    state.mm_mirrored_ref = (ref ~= 0)

    local parent     = root
    local ref_z      = 0
    local btn_x      = 336.0
    local btn_y      = 80.0
    local btn_ax     = 0.5
    local btn_ay     = 0.5
    local btn_sx     = 1.0
    local btn_sy     = 1.0
    local vis_w      = 122.67
    local vis_h      = 90.0
    local ribbon_pad = 1.0

    if ref ~= 0 and ark.ui.is_valid(ref) then
        local p = ark.ui.get_parent(ref)
        if p and p ~= 0 then parent = p end
        ref_z = ark.ui.get_z(ref) or 0
        local rx, ry   = ark.ui.get_pos(ref)
        local rw, rh   = ark.ui.get_content_size(ref)
        local rsx, rsy = ark.ui.get_scale(ref)
        local rax, ray = ark.ui.get_anchor(ref)
        if rx and ry then
            btn_y  = ry
            btn_ax = rax or 0.5
            btn_ay = ray or 0.5
            btn_sx = (rsx and math.abs(rsx) > 0.01) and rsx or 1.0
            btn_sy = (rsy and math.abs(rsy) > 0.01) and rsy or 1.0
            local ref_w = (rw and rw > 1.0) and rw or 122.67
            local ref_h = (rh and rh > 1.0) and rh or 90.0
            vis_w = ref_w * math.abs(btn_sx)
            vis_h = ref_h * math.abs(btn_sy)
            local ref_right = rx + (1.0 - btn_ax) * vis_w
            -- Sit neatly to the right of Mod Manager button when outside AxisLayout
            btn_x = ref_right + ribbon_pad + vis_w + ribbon_pad + btn_ax * vis_w
        end
    end

    local action_bar = 0
    if ark.ui.get_by_id then
        local ok_bar, h = pcall(ark.ui.get_by_id, "ark:main-menu/bottom-actions", root)
        if ok_bar and h and h ~= 0 and ark.ui.is_valid(h) then
            action_bar = h
        end
    end
    local mount_parent = (action_bar ~= 0) and action_bar or parent
    local mount_z      = (action_bar ~= 0) and 0 or ref_z

    local function on_click()
        if type(state.on_open) == "function" then
            state.on_open("MainMenuScene")
        end
    end

    local btn, bw, bh, reg_id = create_checked_button(mount_parent, {
        { BTN_NORMAL_TEX, BTN_PRESSED_TEX },
        { BTN_FALLBACK_TEX, BTN_FALLBACK_PRS_TEX },
    }, mount_z, on_click)
    if btn == 0 then
        if ark and ark.log then
            ark.log("warn", "[ark.partner_studio] Failed to create MainMenu entry button (no valid texture)")
        end
        return
    end
    state.mm_btn_id = reg_id

    ark.ui.set_anchor(btn, btn_ax, btn_ay)
    if action_bar == 0 then
        ark.ui.set_pos(btn, btn_x, btn_y)
    end
    ark.ui.set_opacity(btn, 255)
    ark.ui.set_cascade_opacity(btn, true)

    local eff_sx = (bw and bw > 1.0) and (vis_w / bw) or btn_sx
    local eff_sy = (bh and bh > 1.0) and (vis_h / bh) or btn_sy
    ark.ui.set_scale(btn, eff_sx, eff_sy)

    if ark.ui.set_node_id then
        pcall(ark.ui.set_node_id, btn, "ark:main-menu/partner-studio-button")
    end
    if action_bar ~= 0 and ark.ui.update_layout then
        pcall(ark.ui.update_layout, action_bar)
    end

    local cx_local = (bw and bw > 1.0) and (bw * 0.5) or 61.0
    if ark.ui.create_sprite then
        local tag_bg = ark.ui.create_sprite(btn, BTN_TAG_BG_TEX, 1)
        if tag_bg and tag_bg ~= 0 then
            ark.ui.set_anchor(tag_bg, 0.5, 0.5)
            ark.ui.set_pos(tag_bg, cx_local, 3.0)
            ark.ui.set_opacity(tag_bg, 220)
        end
    end

    local lbl_scale = 0.47
    local txt = tr("搭档工坊", "搭檔工坊", "Partners")
    local shadow = create_label(btn, txt, lbl_scale, 2)
    if shadow ~= 0 then
        ark.ui.set_anchor(shadow, 0.5, 0.5)
        ark.ui.set_pos(shadow, cx_local + 1.0, 6.6)
        ark.ui.set_color(shadow, 0, 0, 0)
        ark.ui.set_opacity(shadow, 200)
    end
    local lbl = create_label(btn, txt, lbl_scale, 3)
    if lbl ~= 0 then
        ark.ui.set_anchor(lbl, 0.5, 0.5)
        ark.ui.set_pos(lbl, cx_local, 7.6)
    end

    state.mm_btn = btn
end

function M.mount_partner_select(root, enabled)
    if not enabled then
        M.clear_partner_select()
        return
    end
    if not root or root == 0 or not (ark and ark.ui and ark.ui.is_valid and ark.ui.is_valid(root)) then
        return
    end
    if state.ps_root == root and state.ps_btn ~= 0 and ark.ui.is_valid(state.ps_btn) then
        return
    end
    M.clear_partner_select()
    state.ps_root = root

    local ox, oy, vw, vh = 0.0, 0.0, 1280.0, 720.0
    if ark.ui.get_visible_rect then
        local ok, x, y, w, h = pcall(ark.ui.get_visible_rect)
        if ok and w and w > 100 and h and h > 100 then
            ox, oy, vw, vh = x or 0, y or 0, w, h
        end
    end

    local safe_top, safe_left = 0.0, 0.0
    if ark.platform and ark.platform.get_safe_area_insets then
        local ok, ins = pcall(ark.platform.get_safe_area_insets)
        if ok and type(ins) == "table" then
            safe_top = tonumber(ins.top) or 0.0
            safe_left = tonumber(ins.left) or 0.0
        end
    end

    local function on_click()
        if type(state.on_open) == "function" then
            state.on_open("PartnerSelectDialog")
        end
    end

    local btn, bw, bh, reg_id = create_checked_button(root, {
        { BTN_PRIMARY_TEX, BTN_PRIMARY_PRS_TEX },
        { BTN_NORMAL_TEX, BTN_PRESSED_TEX },
        { BTN_FALLBACK_TEX, BTN_FALLBACK_PRS_TEX },
    }, 240, on_click)
    if btn == 0 then return end
    state.ps_btn_id = reg_id

    local target_w, target_h = 138.0, 42.0
    local scale_x = (bw and bw > 1.0) and (target_w / bw) or 1.0
    local scale_y = (bh and bh > 1.0) and (target_h / bh) or 1.0
    -- Keep uniform scale when texture is already pill-shaped (btn_primary: 149.3x50.7)
    local eff_s = math.min(scale_x, scale_y)
    local vis_w = bw * eff_s
    local vis_h = bh * eff_s

    -- Place right next to the top-left [×] [Search] [Filter] controls so the top-right
    -- remains completely unobstructed for the authentic vanilla partner name & subtitle.
    local bx = math.min(ox + safe_left + 492.0 + vis_w * 0.5, ox + vw * 0.54)
    local by = oy + vh - safe_top - vis_h * 0.5 - 32.0
    ark.ui.set_anchor(btn, 0.5, 0.5)
    ark.ui.set_scale(btn, eff_s, eff_s)
    ark.ui.set_pos(btn, bx, by)
    ark.ui.set_opacity(btn, 255)
    ark.ui.set_cascade_opacity(btn, true)

    local lbl = create_label(btn, tr("搭档工坊", "搭檔工坊", "Partner Studio"), 0.50, 2)
    if lbl ~= 0 then
        ark.ui.set_anchor(lbl, 0.5, 0.5)
        ark.ui.set_pos(lbl, bw * 0.5, bh * 0.5)
        ark.ui.set_color(lbl, 250, 248, 255)
    end
    state.ps_btn = btn
end

return M
