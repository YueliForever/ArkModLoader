-- =============================================================================
-- ArkModLoader Built-in Mod Manager UI (Protected System Mod: ark.mod_manager)
--
-- Implemented purely using the ArkModLoader Mod SDK (VFS assets + Lua 5.4 API):
--  * Injects MainMenuScene TopBar branding ("ArkModLoader <VERSION>") & native
--    ui::Button entry inside `on_scene_init` (before Frame 0 & shutter open!)
--  * Leaves SongSelectScene and all other scenes' TopBar titles untouched
--  * Uses custom Arcaea-styled 1:1 aspect-ratio chamfered crystal UI art so
--    row cards and action buttons stay crisp with zero distortion or overflow
--  * Supports Enable/Disable, Import (from import/), Two-Step Delete, Hot Reload,
--    and Safe Mode / Quarantine recovery; forbids disabling/deleting itself
-- =============================================================================

local MOD_MODAL_ID         = "ark.mod_manager.modal"
local BTN_NORMAL_TEX       = "img/1080/ark_mod_manager/mod_manager_button.png"
local BTN_PRESSED_TEX      = "img/1080/ark_mod_manager/mod_manager_button_pressed.png"
local BTN_TAG_BG_TEX       = "img/1080/customize/theme-custom-tag.png"
local BTN_FALLBACK_TEX     = "img/1080/customize/themes-btn.png"
local BTN_FALLBACK_PRS_TEX = "img/1080/customize/themes-btn-pressed.png"

-- Dedicated 1:1 Arcaea-styled Mod Manager UI kit (frosted lavender crystal + dark plum)
local ROW_CARD_TEX             = "img/1080/ark_mod_manager/mod_row_card.png"
local STATUS_GEM_TEX           = "img/1080/ark_mod_manager/mod_status_gem.png"
local BTN_PRIMARY_TEX          = "img/1080/ark_mod_manager/btn_primary.png"
local BTN_PRIMARY_PRS_TEX      = "img/1080/ark_mod_manager/btn_primary_pressed.png"
local BTN_SECONDARY_TEX        = "img/1080/ark_mod_manager/btn_secondary.png"
local BTN_SECONDARY_PRS_TEX    = "img/1080/ark_mod_manager/btn_secondary_pressed.png"
local BTN_DANGER_TEX           = "img/1080/ark_mod_manager/btn_danger.png"
local BTN_DANGER_PRS_TEX       = "img/1080/ark_mod_manager/btn_danger_pressed.png"
local BTN_DANGER_SOLID_TEX     = "img/1080/ark_mod_manager/btn_danger_solid.png"
local BTN_DANGER_SOLID_PRS_TEX = "img/1080/ark_mod_manager/btn_danger_solid_pressed.png"
local BTN_LOCKED_TEX           = "img/1080/ark_mod_manager/btn_locked.png"
local FOOTER_PRIMARY_TEX       = "img/1080/ark_mod_manager/footer_primary.png"
local FOOTER_PRIMARY_PRS_TEX   = "img/1080/ark_mod_manager/footer_primary_pressed.png"
local FOOTER_SECONDARY_TEX     = "img/1080/ark_mod_manager/footer_secondary.png"
local FOOTER_SECONDARY_PRS_TEX = "img/1080/ark_mod_manager/footer_secondary_pressed.png"

local DIALOG_BASE_TEX      = "layouts/dialog/dialogbase.png"
local DIALOG_TOP_TEX       = "layouts/dialog/dialogtop.png"
local WHITE_TEX            = "img/white.png"

-- Color palette calibrated to native Dialog.csb (frosted light lavender base + dark plum header)
local COL_WHITE            = {250, 248, 255}
local COL_INK_PRIMARY      = {48, 36, 66}
local COL_INK_MUTED        = {102, 90, 124}
local COL_BADGE_CORE       = {96, 58, 162}
local COL_BADGE_ENABLED    = {30, 134, 82}
local COL_BADGE_DISABLED   = {120, 112, 138}
local COL_BADGE_WARN       = {172, 102, 22}
local COL_BADGE_ERROR      = {186, 42, 68}
local COL_SAFE_TINT        = {255, 206, 206}

local BUTTON_STYLES = {
    primary          = { norm = BTN_PRIMARY_TEX,      prs = BTN_PRIMARY_PRS_TEX,      col = COL_WHITE },
    secondary        = { norm = BTN_SECONDARY_TEX,    prs = BTN_SECONDARY_PRS_TEX,    col = COL_INK_PRIMARY },
    danger           = { norm = BTN_DANGER_TEX,       prs = BTN_DANGER_PRS_TEX,       col = COL_BADGE_ERROR },
    danger_solid     = { norm = BTN_DANGER_SOLID_TEX, prs = BTN_DANGER_SOLID_PRS_TEX, col = COL_WHITE },
    locked           = { norm = BTN_LOCKED_TEX,       prs = BTN_LOCKED_TEX,           col = COL_BADGE_CORE },
    footer_primary   = { norm = FOOTER_PRIMARY_TEX,   prs = FOOTER_PRIMARY_PRS_TEX,   col = COL_WHITE },
    footer_secondary = { norm = FOOTER_SECONDARY_TEX, prs = FOOTER_SECONDARY_PRS_TEX, col = COL_INK_PRIMARY },
}

local state = {
    scene_root            = 0,
    panel_host_root       = 0,
    settings_root         = 0,
    settings_entry_btn    = 0,
    settings_entry_lbl    = 0,
    settings_entry_btn_id = 0,
    entry_scene_root      = 0,
    entry_mirrored_ref = false,
    entry_normal       = 0,
    entry_pressed     = 0,
    entry_tag_bg      = 0,
    entry_shadow      = 0,
    entry_label       = 0,
    entry_btn_id      = 0,
    panel_open        = false,
    rebuilding        = false,
    dialog_root       = 0,
    dim_backdrop      = 0,
    base_node         = 0,
    panel_scale       = 1.0,
    base_w            = 801.0,
    base_h            = 691.0,
    list_top          = 599.0,
    list_bottom       = 104.0,
    scroll_offset     = 0.0,
    max_scroll        = 0.0,
    scroll_area_id    = 0,
    scroll_viewport   = 0,
    scrollbar_track   = 0,
    scrollbar_thumb   = 0,
    status_label      = 0,
    status_text        = "",
    detail_mod_id      = nil,
    saved_list_scroll  = 0.0,
    pending_delete_id  = nil,
    pending_consent_id = nil,
    modal_btn_ids      = {},
    row_widgets        = {},
    detail_scroll_items = {},
    panel_nodes        = {},
}

local PERM_DESCRIPTIONS = {
    native_hook      = "native_hook（原生 Hook / 底层引擎拦截，强制离线沙盒）",
    net_route        = "net_route（网络路由 / 自定义端点，官方服零污染隔离）",
    community_server = "community_server（社区服务器配置与切换）",
    file_import      = "file_import（文件选择器导入与 ZIP 解压）",
    timeline_control = "timeline_control（谱面时间轴跳转/倒带，强制离线沙盒）",
    local_ipc        = "local_ipc（本地回环 TCP/WebSocket IPC 服务）",
}

local function format_pending_permissions(perms)
    if type(perms) ~= "table" or #perms == 0 then return "" end
    local lines = {}
    for _, p in ipairs(perms) do
        table.insert(lines, "• " .. (PERM_DESCRIPTIONS[p] or tostring(p)))
    end
    return table.concat(lines, "\n")
end

local function set_rgb(h, c)
    if h ~= 0 and c then
        ark.ui.set_color(h, c[1], c[2], c[3])
    end
end

local function clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end

local function truncate_str(s, max_cols)
    if not s then return "" end
    local cols = 0
    local i = 1
    local len = #s
    local cut_pos = 0
    while i <= len do
        local c = string.byte(s, i)
        local clen, w = 1, 1
        if c < 0x80 then
            clen, w = 1, 1
        elseif c < 0xE0 then
            clen, w = 2, 1
        elseif c < 0xF0 then
            clen, w = 3, 2
        else
            clen, w = 4, 2
        end
        if i + clen - 1 > len then break end
        if cols + w > max_cols then
            return string.sub(s, 1, cut_pos) .. "..."
        end
        cols = cols + w
        i = i + clen
        if cols + 3 <= max_cols then
            cut_pos = i - 1
        end
    end
    return s
end

local function utf8_char_bounds(s)
    local bounds = { 0 }
    local i = 1
    local len = #s
    while i <= len do
        local c = string.byte(s, i)
        local clen = 1
        if c < 0x80 then
            clen = 1
        elseif c < 0xE0 then
            clen = 2
        elseif c < 0xF0 then
            clen = 3
        else
            clen = 4
        end
        if i + clen - 1 > len then break end
        i = i + clen
        table.insert(bounds, i - 1)
    end
    return bounds
end

-- Measures actual rendered label width via Cocos getContentSize() and trims with "..." ONLY
-- when the string truly exceeds max_px (never squishes X scale, never prematurely truncates!).
local function fit_label_text(lbl, text, scale, max_px, fallback_cols)
    if lbl == 0 or not text or text == "" then return text or "" end
    ark.ui.set_text(lbl, text)
    local cw = ark.ui.get_content_size(lbl)
    if not cw or cw <= 1.0 then
        -- Headless host mock without real font glyph metrics: fall back safely to column cap.
        if fallback_cols and fallback_cols > 0 then
            local trimmed = truncate_str(text, fallback_cols)
            if trimmed ~= text then ark.ui.set_text(lbl, trimmed) end
            return trimmed
        end
        return text
    end
    local eff_scale = (scale and scale > 0.01) and scale or 1.0
    if cw * eff_scale <= max_px then
        return text
    end
    local bounds = utf8_char_bounds(text)
    local lo, hi = 1, #bounds - 1
    local best = 1
    while lo <= hi do
        local mid = math.floor((lo + hi) * 0.5)
        local cand = string.sub(text, 1, bounds[mid]) .. "..."
        ark.ui.set_text(lbl, cand)
        local w = ark.ui.get_content_size(lbl) or 0.0
        if w * eff_scale <= max_px then
            best = mid
            lo = mid + 1
        else
            hi = mid - 1
        end
    end
    local final_txt = string.sub(text, 1, bounds[best]) .. "..."
    ark.ui.set_text(lbl, final_txt)
    return final_txt
end

-- Wraps arbitrary UTF-8 (CJK + ASCII) text into lines fitting within max_px using real glyph metrics.
local function wrap_text_lines(probe_lbl, text, scale, max_px, fallback_cols)
    local out = {}
    if not text or text == "" then return out end
    local eff_scale = (scale and scale > 0.01) and scale or 1.0
    local function measure_w(s)
        if probe_lbl == 0 then return nil end
        ark.ui.set_text(probe_lbl, s)
        local cw = ark.ui.get_content_size(probe_lbl)
        if not cw or cw <= 1.0 then return nil end
        return cw * eff_scale
    end

    local probe_w = measure_w("测试Aa")
    local has_real_metrics = (probe_w ~= nil and probe_w > 1.0)
    local max_c = fallback_cols or 56

    local pos = 1
    local tlen = #text
    while pos <= tlen + 1 do
        local nl = string.find(text, "\n", pos, true)
        local para = nl and string.sub(text, pos, nl - 1) or string.sub(text, pos)
        if para == "" then
            table.insert(out, "")
        elseif not has_real_metrics then
            -- Headless column-based wrap fallback
            local bounds = utf8_char_bounds(para)
            local start_idx = 1
            while start_idx < #bounds do
                local cols = 0
                local end_idx = start_idx
                for k = start_idx + 1, #bounds do
                    local ch_byte = string.byte(para, bounds[k - 1] + 1)
                    local w = (ch_byte and ch_byte >= 0xE0) and 2 or 1
                    if cols + w > max_c and end_idx > start_idx then break end
                    cols = cols + w
                    end_idx = k
                end
                if end_idx == start_idx then end_idx = start_idx + 1 end
                table.insert(out, string.sub(para, bounds[start_idx] + 1, bounds[end_idx]))
                start_idx = end_idx
            end
        else
            local w_all = measure_w(para) or 0.0
            if w_all <= max_px then
                table.insert(out, para)
            else
                local bounds = utf8_char_bounds(para)
                local start_idx = 1
                while start_idx < #bounds do
                    local rest = string.sub(para, bounds[start_idx] + 1)
                    if (measure_w(rest) or 0.0) <= max_px then
                        table.insert(out, rest)
                        break
                    end
                    local lo, hi = start_idx + 1, #bounds
                    local best = start_idx + 1
                    while lo <= hi do
                        local mid = math.floor((lo + hi) * 0.5)
                        local cand = string.sub(para, bounds[start_idx] + 1, bounds[mid])
                        if (measure_w(cand) or 0.0) <= max_px then
                            best = mid
                            lo = mid + 1
                        else
                            hi = mid - 1
                        end
                    end
                    -- Prefer breaking cleanly after ASCII space/separator if close to the right edge
                    local chosen = best
                    if chosen > start_idx + 4 and chosen < #bounds then
                        local min_back = math.max(start_idx + 4, chosen - 12)
                        for k = chosen, min_back, -1 do
                            local b = string.byte(para, bounds[k])
                            if b == 32 or b == 47 or b == 44 or b == 59 then
                                chosen = k
                                break
                            end
                        end
                    end
                    local line = string.sub(para, bounds[start_idx] + 1, bounds[chosen])
                    line = line:gsub("%s+$", "")
                    table.insert(out, line)
                    start_idx = chosen
                    while start_idx < #bounds and string.byte(para, bounds[start_idx] + 1) == 32 do
                        start_idx = start_idx + 1
                    end
                end
            end
        end
        if not nl then break end
        pos = nl + 1
    end
    return out
end

local function apply_topbar_brand(root)
    if not root or root == 0 then return false end
    local title_lbl = ark.ui.find_child_recursive(root, "titleLabel", 10)
    if title_lbl ~= 0 then
        local ver = ark.get_version() or "1.3.1-alpha"
        ark.ui.set_text(title_lbl, "ArkModLoader " .. ver)
        return true
    end
    return false
end

-- Creates an Arcaea-styled panel button whose normal/pressed scales & touch bounds match 1:1.
-- Label is attached as a sibling so typography stays razor-sharp and never distorts.
local function create_panel_button(opts)
    local parent     = opts.parent
    local x          = opts.x
    local y          = opts.y
    local w          = opts.w
    local h          = opts.h
    local z          = opts.z or 20
    local style_key  = opts.style or (opts.primary ~= false and "primary" or "secondary")
    local style      = BUTTON_STYLES[style_key] or BUTTON_STYLES.secondary
    local text       = opts.text or ""
    local font_scale = opts.font_scale or 0.62
    local text_color = opts.text_color or style.col
    local on_click   = opts.on_click

    local bg = ark.ui.create_sprite(parent, style.norm, z)
    if bg == 0 then return nil end
    ark.ui.set_anchor(bg, 0.5, 0.5)
    ark.ui.set_pos(bg, x, y)
    ark.ui.size_sprite(bg, w, h)
    local base_sx, base_sy = ark.ui.get_scale(bg)
    base_sx = base_sx or 1.0
    base_sy = base_sy or 1.0

    -- Measure pressed texture scale independently so normal/pressed stay 1:1 even if custom packs differ in resolution!
    local prs = 0
    local prs_sx, prs_sy = base_sx, base_sy
    if style.prs and style.prs ~= style.norm then
        prs = ark.ui.create_sprite(parent, style.prs, z + 1)
        if prs ~= 0 then
            ark.ui.set_anchor(prs, 0.5, 0.5)
            ark.ui.set_pos(prs, x, y)
            ark.ui.size_sprite(prs, w, h)
            local sx, sy = ark.ui.get_scale(prs)
            prs_sx = sx or base_sx
            prs_sy = sy or base_sy
            ark.ui.set_visible(prs, false)
        end
    end

    local lbl = 0
    if text ~= "" then
        lbl = ark.ui.create_label(parent, text, font_scale, z + 2)
        if lbl ~= 0 then
            ark.ui.set_anchor(lbl, 0.5, 0.5)
            ark.ui.set_pos(lbl, x, y)
            set_rgb(lbl, text_color)
            fit_label_text(lbl, text, font_scale, math.max(32.0, w - 16.0), nil)
        end
    end

    local btn_id = 0
    if on_click then
        btn_id = ark.ui.register_button(bg, true, function()
            if state.rebuilding then return end
            ark.ui.play_sfx(13)
            on_click()
        end, function(pressed)
            if not ark.ui.is_valid(bg) then return end
            local k = pressed and 0.94 or 1.0
            ark.fx.cancel_node(bg)
            if prs ~= 0 and ark.ui.is_valid(prs) then
                ark.fx.cancel_node(prs)
                ark.ui.set_opacity(bg, pressed and 0 or 255)
                ark.ui.set_visible(prs, pressed)
                ark.fx.scale(prs, prs_sx * k, prs_sy * k, 0.06, "out_quad")
            end
            ark.fx.scale(bg, base_sx * k, base_sy * k, 0.06, "out_quad")
            if lbl ~= 0 and ark.ui.is_valid(lbl) then
                ark.fx.cancel_node(lbl)
                ark.fx.scale(lbl, font_scale * k, font_scale * k, 0.06, "out_quad")
            end
        end)
        table.insert(state.modal_btn_ids, btn_id)
    end

    return {
        bg = bg,
        prs = prs,
        lbl = lbl,
        btn_id = btn_id,
        x = x,
        y = y,
        base_sx = base_sx,
        base_sy = base_sy,
        prs_sx = prs_sx,
        prs_sy = prs_sy,
        font_scale = font_scale,
    }
end

local function clear_modal_buttons()
    for _, bid in ipairs(state.modal_btn_ids) do
        if bid ~= 0 then
            ark.ui.unregister_button(bid)
        end
    end
    state.modal_btn_ids = {}
    if state.scroll_area_id ~= 0 then
        ark.ui.unregister_scroll_area(state.scroll_area_id)
        state.scroll_area_id = 0
    end
end

local function close_panel()
    clear_modal_buttons()
    ark.ui.pop_modal(MOD_MODAL_ID)
    for _, row in ipairs(state.row_widgets) do
        for _, b in ipairs(row.buttons) do
            if b.bg ~= 0 then ark.fx.cancel_node(b.bg) end
            if b.prs ~= 0 then ark.fx.cancel_node(b.prs) end
            if b.lbl ~= 0 then ark.fx.cancel_node(b.lbl) end
        end
    end
    if state.base_node ~= 0 then
        ark.fx.cancel_node(state.base_node)
        if ark.ui.is_valid(state.base_node) then
            ark.ui.remove(state.base_node)
        end
    end
    if state.dim_backdrop ~= 0 then
        ark.fx.cancel_node(state.dim_backdrop)
        if ark.ui.is_valid(state.dim_backdrop) then
            ark.ui.remove(state.dim_backdrop)
        end
    end
    state.dialog_root       = 0
    state.dim_backdrop      = 0
    state.base_node         = 0
    state.scroll_viewport   = 0
    state.scrollbar_track   = 0
    state.scrollbar_thumb   = 0
    state.status_label      = 0
    state.row_widgets       = {}
    state.detail_scroll_items = {}
    state.panel_nodes       = {}
    state.detail_mod_id      = nil
    state.saved_list_scroll  = 0.0
    state.pending_delete_id  = nil
    state.pending_consent_id = nil
    state.panel_open         = false
    state.panel_host_root   = 0
end

local function update_scrollbar()
    if state.scrollbar_track == 0 or state.scrollbar_thumb == 0 then return end
    local show = (state.max_scroll > 0.5)
    ark.ui.set_visible(state.scrollbar_track, show)
    ark.ui.set_visible(state.scrollbar_thumb, show)
    if not show then return end
    local vp_h = math.max(80.0, state.list_top - state.list_bottom)
    local track_h = math.max(24.0, vp_h - 16.0)
    local total_h = vp_h + state.max_scroll
    local thumb_h = clamp(track_h * (vp_h / math.max(vp_h, total_h)), 36.0, track_h)
    local frac = clamp(state.scroll_offset / math.max(1.0, state.max_scroll), 0.0, 1.0)
    local top_edge = (state.list_top - 8.0) - thumb_h * 0.5
    local bot_edge = (state.list_bottom + 8.0) + thumb_h * 0.5
    local ty = top_edge - frac * math.max(0.0, top_edge - bot_edge)
    ark.ui.size_sprite(state.scrollbar_thumb, 5.0, thumb_h)
    ark.ui.set_pos(state.scrollbar_thumb, state.base_w - 14.0, ty)
end

local function layout_detail_scroll_items()
    local top_y = state.list_top - 4.0
    local bot_y = state.list_bottom + 4.0
    for _, item in ipairs(state.detail_scroll_items) do
        local ry = item.base_y + state.scroll_offset
        local hh = item.half_h or 12.0
        local vis = ((ry + hh) <= top_y) and ((ry - hh) >= bot_y)
        if item.node ~= 0 then
            ark.ui.set_pos(item.node, item.x, ry)
            ark.ui.set_visible(item.node, vis)
        end
    end
    update_scrollbar()
end

local function layout_scroll_rows()
    local top_y = state.list_top
    local bot_y = state.list_bottom
    local row_step = 80.0
    local first_row_y = top_y - 42.0
    local half_vis = 34.0

    for i, row in ipairs(state.row_widgets) do
        local ry = first_row_y - (i - 1) * row_step + state.scroll_offset
        local vis = ((ry + half_vis) <= top_y) and ((ry - half_vis) >= bot_y)

        if row.card ~= 0 then
            ark.ui.set_pos(row.card, row.card_x, ry)
            ark.ui.set_visible(row.card, vis)
        end
        if row.gem ~= 0 then
            ark.ui.set_pos(row.gem, row.gem_x, ry)
            ark.ui.set_visible(row.gem, vis)
        end
        if row.title_lbl ~= 0 then
            ark.ui.set_pos(row.title_lbl, row.title_x, ry + 14.0)
            ark.ui.set_visible(row.title_lbl, vis)
        end
        if row.sub_lbl ~= 0 then
            ark.ui.set_pos(row.sub_lbl, row.sub_x, ry - 14.0)
            ark.ui.set_visible(row.sub_lbl, vis)
        end
        for _, b in ipairs(row.buttons) do
            if b.bg ~= 0 then
                ark.ui.set_pos(b.bg, b.x, ry)
                ark.ui.set_visible(b.bg, vis)
            end
            if b.prs ~= 0 then
                ark.ui.set_pos(b.prs, b.x, ry)
                if not vis then ark.ui.set_visible(b.prs, false) end
            end
            if b.lbl ~= 0 then
                ark.ui.set_pos(b.lbl, b.x, ry)
                ark.ui.set_visible(b.lbl, vis)
            end
        end
    end
    update_scrollbar()
end

local open_panel -- forward declaration

local function rebuild_panel(keep_scroll)
    local host_root = state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root
    if state.rebuilding or not state.panel_open or host_root == 0 then return end
    state.rebuilding = true
    local saved_scroll      = keep_scroll and state.scroll_offset or 0.0
    local saved_status      = state.status_text
    local saved_detail_id   = state.detail_mod_id
    local saved_list_scroll = state.saved_list_scroll
    local saved_del         = state.pending_delete_id
    local saved_consent     = state.pending_consent_id
    close_panel()
    state.status_text       = saved_status
    state.detail_mod_id     = saved_detail_id
    state.saved_list_scroll = saved_list_scroll
    state.pending_delete_id  = saved_del
    state.pending_consent_id = saved_consent
    open_panel(true, saved_scroll, host_root)
    state.rebuilding = false
end

local function update_entry_badge()
    local safe_mode = ark.manager.in_safe_mode()
    local label_txt = safe_mode and "安全模式" or "Mod 管理"
    if state.entry_shadow ~= 0 and ark.ui.is_valid(state.entry_shadow) then
        ark.ui.set_text(state.entry_shadow, label_txt)
    end
    if state.entry_label ~= 0 and ark.ui.is_valid(state.entry_label) then
        ark.ui.set_text(state.entry_label, label_txt)
        set_rgb(state.entry_label, safe_mode and COL_SAFE_TINT or COL_WHITE)
    end
    if state.settings_entry_lbl ~= 0 and ark.ui.is_valid(state.settings_entry_lbl) then
        ark.ui.set_text(state.settings_entry_lbl, label_txt)
        set_rgb(state.settings_entry_lbl, safe_mode and COL_SAFE_TINT or COL_WHITE)
    end
end

local FIRST_PARTY_EXT_META = {
    ["ark.updater"] = {
        name = "社区自更新扩展",
        display_type = "FUN",
        order = 10,
        description = "检查社区发布源 Ed25519 签名版本清单，支持 .amod 热更新与本机重打包更新。",
    },
    ["ark.diagnostics"] = {
        name = "诊断日志与崩溃汇报",
        display_type = "FIX",
        order = 20,
        description = "保留双会话启动与崩溃日志，支持一键导出分享与 HTTPS 分片崩溃上报。",
    },
    ["ark.modes"] = {
        name = "扩展玩法与内置修改器",
        display_type = "FUN",
        order = 30,
        description = "管理 Sudden+、Hidden+、Mirror、Random、Autoplay、Strict Timing 等内置玩法修改器。",
    },
    ["ark.replay"] = {
        name = "回放录制与幽灵进度",
        display_type = "HELP",
        order = 40,
        description = "管理自动录制回放、回放路径设置、自动加载 PB 幽灵进度与局内幽灵 HUD 显示。",
    },
    ["ark.live_art"] = {
        name = "动态立绘与视差渲染",
        display_type = "VIS",
        order = 50,
        description = "管理动态搭档立绘的陀螺仪/重力视差反馈与运行状态查看。",
    },
    ["ark.world"] = {
        name = "离线世界模式扩展",
        display_type = "FUN",
        order = 60,
        description = "离线自定义世界地图与进度扩展配置。",
    },
    ["ark.partners"] = {
        name = "自定义搭档技能扩展",
        display_type = "FUN",
        order = 70,
        description = "自定义搭档与多态技能扩展配置。",
    },
    ["ark.story"] = {
        name = "故事模式与原生 VN 扩展",
        display_type = "VIS",
        order = 80,
        description = "自定义剧情章节与原生 VN 脚本扩展配置。",
    },
}

local function ext_visibility_item_id(ext_id)
    return "show_ext_" .. tostring(ext_id):gsub("[^%w_]", "_")
end

-- Dynamically discovers active first-party standalone extensions that expose ModConfig settings.
-- Uninstalled/omitted extensions never appear (zero footprint when not bundled).
local function discover_first_party_extensions(ver, exclude_ids)
    local ext_entries = {}
    if not (ark.mod_settings and ark.mod_settings.has_config
            and ark.registry and ark.registry.host_profile) then
        return ext_entries
    end
    local hp = ark.registry.host_profile()
    local mcs = (type(hp) == "table" and type(hp.module_capabilities) == "table")
        and hp.module_capabilities or nil
    if not mcs then return ext_entries end

    for ext_id, mc in pairs(mcs) do
        if type(ext_id) == "string"
            and ext_id:sub(1, 4) == "ark."
            and ext_id ~= "ark.mod_manager"
            and not (exclude_ids and exclude_ids[ext_id])
            and type(mc) == "table"
            and (mc.state == "active" or mc.state == "host_stub_mode")
            and ark.mod_settings.has_config(ext_id) then
            local meta = FIRST_PARTY_EXT_META[ext_id]
            local caps = type(mc.active_capabilities) == "table" and mc.active_capabilities or {}
            table.insert(ext_entries, {
                id = ext_id,
                name = (meta and meta.name) or ext_id,
                version = ver or (ark.get_version() or "1.3.1-alpha"),
                display_type = (meta and meta.display_type) or "FUN",
                description = (meta and meta.description)
                    or ("第一方独立扩展（" .. ext_id .. "），点击「配置」管理扩展选项。"),
                protected = true,
                is_first_party_extension = true,
                loaded = true,
                enabled = true,
                sandbox_enforced = false,
                risk_warning = false,
                capabilities = caps,
                _sort_order = (meta and meta.order) or 999,
            })
        end
    end
    table.sort(ext_entries, function(a, b)
        if a._sort_order ~= b._sort_order then
            return a._sort_order < b._sort_order
        end
        return a.id < b.id
    end)
    return ext_entries
end

local function is_extension_visible(ext_id)
    if ark.mod_settings and ark.mod_settings.get_option then
        local opt = ark.mod_settings.get_option(ext_visibility_item_id(ext_id))
        if opt ~= nil then
            return opt ~= 0
        end
    end
    return true
end

local function sync_extension_visibility_settings(ver, exclude_ids)
    local ext_entries = discover_first_party_extensions(ver, exclude_ids)
    if not (ark.mod_settings and ark.mod_settings.add_category and ark.mod_settings.add_toggle) then
        return ext_entries
    end
    if ark.mod_settings.clear_items then
        ark.mod_settings.clear_items("extensions")
    end
    if #ext_entries > 0 then
        ark.mod_settings.add_category("extensions", "第一方扩展显示", 10)
        for _, ext in ipairs(ext_entries) do
            ark.mod_settings.add_toggle(
                ext_visibility_item_id(ext.id),
                "extensions",
                "显示 " .. ext.name,
                "控制在 Mod 管理列表中是否显示「" .. ext.name .. "」（" .. ext.id .. "）。",
                { "隐藏", "显示" },
                1
            )
        end
    end
    return ext_entries
end

open_panel = function(skip_intro_anim, initial_scroll, host_root_override)
    local host_root = host_root_override or (state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root)
    if host_root == 0 or not ark.ui.is_valid(host_root) then return end
    if state.panel_open then
        close_panel()
        return
    end

    local safe_mode = ark.manager.in_safe_mode()
    local mods      = ark.manager.list_mods() or {}
    local ver       = ark.get_version() or "1.3.1-alpha"

    local hidden_ext_count = 0
    do
        local seen_ids = {}
        local insert_pos = 1
        for i, m in ipairs(mods) do
            if type(m.id) == "string" then
                seen_ids[m.id] = true
            end
            if m.protected then
                insert_pos = i + 1
            end
        end

        local ext_entries = sync_extension_visibility_settings(ver, seen_ids)
        local shown_idx = 0
        for _, ext in ipairs(ext_entries) do
            if is_extension_visible(ext.id) then
                shown_idx = shown_idx + 1
                table.insert(mods, insert_pos + shown_idx - 1, ext)
            else
                hidden_ext_count = hidden_ext_count + 1
            end
        end
    end

    -- Exact Cocos2d-x virtual-pixel visible rect across all device resolutions & aspect ratios
    local vis_ox, vis_oy, vis_w, vis_h = ark.ui.get_visible_rect()
    vis_ox = vis_ox or 0.0
    vis_oy = vis_oy or 0.0
    vis_w  = (vis_w and vis_w > 100.0) and vis_w or 1280.0
    vis_h  = (vis_h and vis_h > 100.0) and vis_h or 720.0
    local screen_cx = vis_ox + vis_w * 0.5
    local screen_cy = vis_oy + vis_h * 0.5

    -- Translucent dark scrim behind modal panel (covers exact visible virtual rect)
    local dim = ark.ui.create_sprite(host_root, WHITE_TEX, 200)
    if dim ~= 0 then
        ark.ui.set_anchor(dim, 0.5, 0.5)
        ark.ui.set_pos(dim, screen_cx, screen_cy)
        ark.ui.size_sprite(dim, vis_w + 32.0, vis_h + 32.0)
        ark.ui.set_color(dim, 16, 12, 26)
        ark.ui.set_opacity(dim, skip_intro_anim and 155 or 0)
        if not skip_intro_anim then
            ark.fx.fade(dim, 0, 155, 0.16, "out_quad")
        end
        state.dim_backdrop = dim
    end

    -- Unified centered glass panel container (`dialogbase.png`, 801x691).
    -- EVERY child (top banner, title, summary, list rows, buttons) lives in `base` local space!
    local base = ark.ui.create_sprite(host_root, DIALOG_BASE_TEX, 201)
    if base == 0 then
        if dim ~= 0 then ark.ui.remove(dim) end
        state.dim_backdrop = 0
        ark.log("error", "Failed to create panel base sprite: " .. DIALOG_BASE_TEX)
        return
    end
    state.dialog_root     = base
    state.base_node       = base
    state.panel_open      = true
    state.panel_host_root = host_root
    ark.ui.push_modal(MOD_MODAL_ID, host_root)

    local bw, bh = ark.ui.get_content_size(base)
    if not bw or bw < 200.0 then bw = 801.0 end
    if not bh or bh < 200.0 then bh = 691.0 end
    state.base_w = bw
    state.base_h = bh

    -- dialogtop.png (801x159) has 28px chamfered bevel + 46px solid plum band (74px total opaque header)
    -- + 85px soft drop shadow. Overhang = 72du places chamfered top cleanly ABOVE dialogbase's square
    -- top corners (zero leaked white corner pixels!) with 2du opaque seam overlap + natural shadow!
    local top_overhang = 72.0
    local total_panel_h = bh + top_overhang
    local margin_x     = 44.0
    local margin_y     = 48.0
    local panel_scale  = math.min(0.84, (vis_w - margin_x) / bw, (vis_h - margin_y) / total_panel_h)
    panel_scale        = clamp(panel_scale, 0.42, 1.0)
    state.panel_scale  = panel_scale

    ark.ui.set_anchor(base, 0.5, 0.5)
    ark.ui.set_pos(base, screen_cx, screen_cy - (top_overhang * 0.5 * panel_scale))

    -- Native dark-plum dialog header banner (`dialogtop.png`) flush with `base` outer border
    local top_bar = ark.ui.create_sprite(base, DIALOG_TOP_TEX, 10)
    if top_bar ~= 0 then
        ark.ui.set_anchor(top_bar, 0.5, 1.0)
        ark.ui.set_pos(top_bar, bw * 0.5, bh + top_overhang)
        local tw, th = ark.ui.get_content_size(top_bar)
        local target_tw = bw + 4.0
        if tw and tw > 1.0 and th and th > 1.0 then
            ark.ui.size_sprite(top_bar, target_tw, th * (target_tw / tw))
        end
    end

    local TYPE_LABELS = {
        HACK = "作弊",
        FUN  = "功能",
        FIX  = "修复",
        HELP = "辅助",
        VIS  = "视觉",
        EDIT = "修改",
    }

    local function classify_mod(m)
        local disp_code = (type(m.display_type) == "string" and m.display_type ~= "") and m.display_type or "VIS"
        local disp_zh   = TYPE_LABELS[disp_code] or disp_code
        local tags = { disp_zh }
        if m.sandbox_enforced then table.insert(tags, "沙盒") end
        if m.risk_warning then table.insert(tags, "风险") end
        local compact_tags = table.concat(tags, "·")

        local state_tag = "已禁用"
        local badge_col = m.risk_warning and COL_BADGE_WARN or COL_BADGE_DISABLED
        local sub_text  = ""
        if m.is_first_party_extension then
            state_tag = "第一方扩展"
            badge_col = COL_BADGE_CORE
            sub_text  = "[第一方扩展 · 内置配置]  " .. m.id
        elseif m.protected then
            state_tag = "核心内置"
            badge_col = COL_BADGE_CORE
            sub_text  = "[核心内置 · 不可禁用/删除]  " .. m.id
        elseif m.incompatible_api then
            state_tag = "API 不兼容"
            badge_col = COL_BADGE_ERROR
            sub_text  = "[API 不兼容]  点击卡片查看完整报错"
        elseif m.awaiting_consent then
            state_tag = "待授权"
            badge_col = COL_BADGE_WARN
            sub_text  = "[待授权]  " .. compact_tags .. "  ·  点击查看高危权限"
        elseif m.quarantined then
            state_tag = "已隔离"
            badge_col = COL_BADGE_ERROR
            sub_text  = "[已隔离]  " .. compact_tags .. "  ·  点击查看异常详情"
        elseif m.requires_restart then
            state_tag = "需重启生效"
            badge_col = COL_BADGE_WARN
            sub_text  = "[需重启生效]  " .. compact_tags .. "  ·  " .. m.id
        elseif m.loaded then
            state_tag = "已启用"
            if disp_code == "EDIT" or disp_code == "HACK" then
                badge_col = COL_BADGE_ERROR
            elseif m.risk_warning then
                badge_col = COL_BADGE_WARN
            else
                badge_col = COL_BADGE_ENABLED
            end
            sub_text = "[已启用]  " .. compact_tags .. "  ·  " .. m.id
        else
            sub_text = "[已禁用]  " .. compact_tags .. "  ·  " .. m.id
        end
        return disp_code, disp_zh, compact_tags, state_tag, badge_col, sub_text
    end

    local function has_mod_config(m)
        return m.loaded and ark.mod_settings and ark.mod_settings.has_config
               and ark.mod_settings.has_config(m.id) or false
    end

    local function open_mod_config_ui(m)
        local mod_id    = m.id
        local mod_name  = m.name or m.id
        local saved_scroll = state.scroll_offset
        local saved_detail = state.detail_mod_id
        local saved_list_s = state.saved_list_scroll
        local host_root = state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root
        close_panel()
        local function reopen_after_cfg()
            if (host_root == state.scene_root or host_root == state.settings_root)
                and ark.ui.is_valid(host_root) then
                state.detail_mod_id     = saved_detail
                state.saved_list_scroll = saved_list_s
                open_panel(true, saved_scroll, host_root)
            end
        end
        local ok = ark.mod_settings.open_config(mod_id, host_root, mod_name, reopen_after_cfg)
        if not ok then
            state.status_text = "无法打开 " .. mod_name .. " 配置界面"
            reopen_after_cfg()
        end
    end

    local function build_toggle_spec(m)
        local mod_id        = m.id
        local mod_name      = m.name or m.id
        local pending_perms = m.pending_permissions or {}
        local needs_consent = (m.awaiting_consent == true) or
                              ((not m.enabled) and type(pending_perms) == "table" and #pending_perms > 0)
        local target_en = not m.enabled
        local confirming_consent = (state.pending_consent_id == mod_id)
        local is_primary_tog = (not m.enabled) or m.quarantined or needs_consent
        local toggle_txt = m.incompatible_api and "不兼容"
            or (confirming_consent and "确认授权")
            or (needs_consent and "授权启用")
            or (m.quarantined and "重试")
            or (m.enabled and "禁用" or "启用")
        local tog_style = m.incompatible_api and "locked"
            or (confirming_consent and "danger_solid")
            or (is_primary_tog and "primary" or "secondary")
        local tog_font = (confirming_consent or needs_consent or m.incompatible_api) and 0.48 or 0.58

        local function on_toggle()
            state.pending_delete_id = nil
            if m.incompatible_api then
                state.pending_consent_id = nil
                state.status_text = mod_name .. " API 不兼容: " .. truncate_str(m.last_error or "", 42)
                if state.status_label ~= 0 and ark.ui.is_valid(state.status_label) then
                    fit_label_text(state.status_label, state.status_text, 0.54, bw - 64.0, 54)
                end
                return
            end
            if needs_consent then
                local pst = (ark.platform and ark.platform.status) and ark.platform.status() or nil
                if pst and pst.jni_bridge_available and ark.platform.show_confirm then
                    state.pending_consent_id = nil
                    local body = string.format(
                        "Mod「%s」(%s) 请求以下高危权限，确认后将持久授权并启用：\n\n%s",
                        mod_name, mod_id, format_pending_permissions(pending_perms))
                    ark.platform.show_confirm("高危权限授权确认", body, "同意授权", "拒绝", function(accepted)
                        if accepted then
                            local g_ok = ark.manager.grant_permissions(mod_id, nil, false)
                            local e_ok = g_ok and ark.manager.set_enabled(mod_id, true)
                            state.status_text = e_ok
                                and (mod_name .. " 已授权并启用")
                                or ("授权启用 " .. mod_name .. " 失败")
                        else
                            state.status_text = "已拒绝 " .. mod_name .. " 的高危权限请求"
                        end
                        update_entry_badge()
                        if state.panel_open then rebuild_panel(true) end
                    end)
                    return
                end
                -- Host / non-JNI two-step inline consent confirmation
                if state.pending_consent_id ~= mod_id then
                    state.pending_consent_id = mod_id
                    state.status_text = "再次点击「确认授权」同意 " .. mod_name .. " 请求权限: " ..
                                        table.concat(pending_perms, ", ")
                    rebuild_panel(true)
                    return
                end
                state.pending_consent_id = nil
                local g_ok = ark.manager.grant_permissions(mod_id, nil, false)
                local e_ok = g_ok and ark.manager.set_enabled(mod_id, true)
                state.status_text = e_ok
                    and (mod_name .. " 已授权并启用")
                    or ("授权启用 " .. mod_name .. " 失败")
                update_entry_badge()
                rebuild_panel(true)
                return
            end
            state.pending_consent_id = nil
            local ok = ark.manager.set_enabled(mod_id, m.quarantined and true or target_en)
            if ok and target_en and m.risk_warning and type(m.risk_reason) == "string" and m.risk_reason ~= "" then
                state.status_text = "风险提醒: " .. m.risk_reason
            else
                state.status_text = ok
                    and (mod_name .. (target_en and " 已启用并热重载" or " 已禁用并卸载"))
                    or ("无法更改 " .. mod_name .. " 状态")
            end
            update_entry_badge()
            rebuild_panel(true)
        end

        return toggle_txt, tog_style, tog_font, on_toggle
    end

    -- Resolve active Mod Detail target if detail view is open
    local detail_mod = nil
    if state.detail_mod_id ~= nil then
        for _, m in ipairs(mods) do
            if m.id == state.detail_mod_id then
                detail_mod = m
                break
            end
        end
        if not detail_mod then
            state.detail_mod_id = nil
        end
    end

    -- Subtle divider lines separating fixed header / scrollable viewport / fixed footer
    state.list_top    = bh - 92.0
    state.list_bottom = 104.0
    local vp_h  = state.list_top - state.list_bottom
    local vp_cy = state.list_bottom + vp_h * 0.5

    local div_top = ark.ui.create_sprite(base, WHITE_TEX, 10)
    if div_top ~= 0 then
        ark.ui.set_anchor(div_top, 0.5, 0.5)
        ark.ui.set_pos(div_top, bw * 0.5, state.list_top + 4.0)
        ark.ui.size_sprite(div_top, bw - 56.0, 2.0)
        ark.ui.set_color(div_top, 148, 134, 174)
        ark.ui.set_opacity(div_top, 135)
    end
    local div_bot = ark.ui.create_sprite(base, WHITE_TEX, 10)
    if div_bot ~= 0 then
        ark.ui.set_anchor(div_bot, 0.5, 0.5)
        ark.ui.set_pos(div_bot, bw * 0.5, state.list_bottom - 4.0)
        ark.ui.size_sprite(div_bot, bw - 56.0, 2.0)
        ark.ui.set_color(div_bot, 148, 134, 174)
        ark.ui.set_opacity(div_bot, 135)
    end

    -- Invisible scroll viewport hit node attached to `base` (auto-tracks live scaled bounds!)
    local vp_node = ark.ui.create_sprite(base, WHITE_TEX, 5)
    if vp_node ~= 0 then
        ark.ui.set_anchor(vp_node, 0.5, 0.5)
        ark.ui.set_pos(vp_node, bw * 0.5, vp_cy)
        ark.ui.size_sprite(vp_node, bw - 44.0, vp_h)
        ark.ui.set_opacity(vp_node, 0)
        state.scroll_viewport = vp_node
    end

    -- Subtle vertical scrollbar track & thumb (shown automatically whenever content scrolls)
    local sb_track = ark.ui.create_sprite(base, WHITE_TEX, 18)
    if sb_track ~= 0 then
        ark.ui.set_anchor(sb_track, 0.5, 0.5)
        ark.ui.set_pos(sb_track, bw - 14.0, vp_cy)
        ark.ui.size_sprite(sb_track, 5.0, math.max(24.0, vp_h - 16.0))
        ark.ui.set_color(sb_track, 148, 134, 174)
        ark.ui.set_opacity(sb_track, 65)
        ark.ui.set_visible(sb_track, false)
        state.scrollbar_track = sb_track
    end
    local sb_thumb = ark.ui.create_sprite(base, WHITE_TEX, 19)
    if sb_thumb ~= 0 then
        ark.ui.set_anchor(sb_thumb, 0.5, 0.5)
        ark.ui.set_pos(sb_thumb, bw - 14.0, vp_cy)
        ark.ui.size_sprite(sb_thumb, 5.0, 48.0)
        set_rgb(sb_thumb, COL_BADGE_CORE)
        ark.ui.set_opacity(sb_thumb, 180)
        ark.ui.set_visible(sb_thumb, false)
        state.scrollbar_thumb = sb_thumb
    end

    local footer_y = 54.0
    local footer_h = 46.0

    -- =========================================================================
    -- VIEW A: In-Panel Mod Detail View (full unwrapped fields, scrollable)
    -- =========================================================================
    if detail_mod then
        local m = detail_mod
        local mod_id   = m.id
        local mod_name = m.name or m.id
        local disp_code, disp_zh, _, state_tag, badge_col = classify_mod(m)
        local has_cfg = has_mod_config(m)

        local header_title = "Mod 详情  ·  " .. mod_name
        local title_lbl = ark.ui.create_label(base, header_title, 0.76, 15)
        if title_lbl ~= 0 then
            ark.ui.set_anchor(title_lbl, 0.5, 0.5)
            ark.ui.set_pos(title_lbl, bw * 0.5, bh + 35.0)
            set_rgb(title_lbl, COL_WHITE)
            fit_label_text(title_lbl, header_title, 0.76, bw - 84.0, 34)
        end

        local sb_label = m.sandbox_enforced and "离线沙盒" or "标准模式"
        local summary_text = string.format("[%s]  v%s  |  %s (%s)  |  %s",
            state_tag, m.version or "0.0.0", disp_zh, disp_code, sb_label)
        local summary_lbl = ark.ui.create_label(base, summary_text, 0.62, 12)
        if summary_lbl ~= 0 then
            ark.ui.set_anchor(summary_lbl, 0.5, 0.5)
            ark.ui.set_pos(summary_lbl, bw * 0.5, bh - 34.0)
            set_rgb(summary_lbl, badge_col)
            fit_label_text(summary_lbl, summary_text, 0.62, bw - 64.0, 48)
        end

        local detail_hint = (state.status_text ~= "" and state.status_text)
            or "上下滑动浏览完整详情  |  点击下方按钮切换状态或管理此 Mod"
        local status_lbl = ark.ui.create_label(base, detail_hint, 0.54, 12)
        if status_lbl ~= 0 then
            ark.ui.set_anchor(status_lbl, 0.5, 0.5)
            ark.ui.set_pos(status_lbl, bw * 0.5, bh - 64.0)
            set_rgb(status_lbl, COL_INK_MUTED)
            fit_label_text(status_lbl, detail_hint, 0.54, bw - 64.0, 56)
            state.status_label = status_lbl
        end

        state.row_widgets = {}
        state.detail_scroll_items = {}

        local probe_lbl = ark.ui.create_label(base, "探针", 1.0, 1)
        if probe_lbl ~= 0 then
            ark.ui.set_visible(probe_lbl, false)
        end

        local content_left = 48.0
        local content_w    = bw - 96.0
        local cursor_y     = state.list_top - 22.0

        local function add_section_header(title, accent_col)
            if cursor_y < state.list_top - 26.0 then
                cursor_y = cursor_y - 8.0
                local sep = ark.ui.create_sprite(base, WHITE_TEX, 12)
                if sep ~= 0 then
                    ark.ui.set_anchor(sep, 0.5, 0.5)
                    ark.ui.size_sprite(sep, content_w, 1.5)
                    ark.ui.set_color(sep, 168, 156, 192)
                    ark.ui.set_opacity(sep, 110)
                    table.insert(state.detail_scroll_items, {
                        node = sep, x = bw * 0.5, base_y = cursor_y, half_h = 2.0,
                    })
                end
                cursor_y = cursor_y - 16.0
            end
            local bar = ark.ui.create_sprite(base, STATUS_GEM_TEX, 14)
            if bar ~= 0 then
                ark.ui.set_anchor(bar, 0.5, 0.5)
                ark.ui.size_sprite(bar, 5.0, 18.0)
                set_rgb(bar, accent_col or COL_BADGE_CORE)
                table.insert(state.detail_scroll_items, {
                    node = bar, x = content_left - 8.0, base_y = cursor_y, half_h = 10.0,
                })
            end
            local h_lbl = ark.ui.create_label(base, title, 0.62, 16)
            if h_lbl ~= 0 then
                ark.ui.set_anchor(h_lbl, 0.0, 0.5)
                set_rgb(h_lbl, accent_col or COL_BADGE_CORE)
                table.insert(state.detail_scroll_items, {
                    node = h_lbl, x = content_left + 4.0, base_y = cursor_y, half_h = 12.0,
                })
            end
            cursor_y = cursor_y - 26.0
        end

        local function add_wrapped_paragraph(text, scale, col, indent_x)
            if not text or text == "" then return end
            local sc  = scale or 0.55
            local ix  = indent_x or 0.0
            local max_w = content_w - ix
            local line_step = math.floor(sc * 44.0 + 4.0)
            local lines = wrap_text_lines(probe_lbl, text, sc, max_w, math.floor(max_w / 12.0))
            for _, ln in ipairs(lines) do
                if ln ~= "" then
                    local l = ark.ui.create_label(base, ln, sc, 16)
                    if l ~= 0 then
                        ark.ui.set_anchor(l, 0.0, 0.5)
                        set_rgb(l, col or COL_INK_PRIMARY)
                        table.insert(state.detail_scroll_items, {
                            node = l, x = content_left + ix, base_y = cursor_y, half_h = line_step * 0.45,
                        })
                    end
                end
                cursor_y = cursor_y - line_step
            end
        end

        -- Section 1: Basic Metadata
        add_section_header("基本信息", COL_BADGE_CORE)
        add_wrapped_paragraph("名称：" .. mod_name, 0.58, COL_INK_PRIMARY, 4.0)
        add_wrapped_paragraph("Mod ID：" .. mod_id, 0.54, COL_INK_MUTED, 4.0)
        local runtime_kind = m.is_native and "原生 + Lua / 原生二进制" or "Lua 脚本"
        if m.native_active then
            runtime_kind = runtime_kind .. "（原生实例运行中）"
        end
        local api_str = (type(m.loader_api) == "string" and m.loader_api ~= "") and m.loader_api or "默认兼容 (v1)"
        add_wrapped_paragraph(string.format(
            "版本：v%s   |   清单：v%s   |   API：%s   |   优先级：%s",
            m.version or "0.0.0", tostring(m.manifest_version or 1),
            api_str, tostring(m.priority or 0)), 0.52, COL_INK_MUTED, 4.0)
        add_wrapped_paragraph("运行形态：" .. runtime_kind .. "   |   配置项：" .. (has_cfg and "支持（可点击下方配置）" or "无"), 0.52, COL_INK_MUTED, 4.0)

        -- Section 2: Classification & Sandbox Policy
        add_section_header("分类与沙盒策略", badge_col)
        local decl_code = (type(m.declared_type) == "string" and m.declared_type ~= "") and m.declared_type or disp_code
        local type_line = string.format("功能分类：%s (%s)", disp_zh, disp_code)
        if decl_code ~= disp_code then
            type_line = type_line .. string.format("  ← 清单声明为 %s (%s)，因高危修改已自动升级",
                TYPE_LABELS[decl_code] or decl_code, decl_code)
        end
        add_wrapped_paragraph(type_line, 0.54, COL_INK_PRIMARY, 4.0)
        local sb_line = m.sandbox_enforced
            and "沙盒策略：强制离线沙盒（禁止向官方服上传成绩与游玩记录）"
            or "沙盒策略：标准模式（不干扰官方服游玩记录）"
        if m.sandbox_declared ~= nil then
            sb_line = sb_line .. (m.sandbox_declared and "  [清单声明：沙盒]" or "  [清单声明：标准]")
        end
        add_wrapped_paragraph(sb_line, 0.53, m.sandbox_enforced and COL_BADGE_WARN or COL_INK_MUTED, 4.0)
        add_wrapped_paragraph("当前服务器：" .. (m.server_is_official and "官方服（严格零污染隔离）" or "社区服 / 离线环境"),
            0.52, COL_INK_MUTED, 4.0)

        -- Section 3: Risk Warning (if present)
        if m.risk_warning or (type(m.risk_reason) == "string" and m.risk_reason ~= "") then
            add_section_header("风险提醒", COL_BADGE_WARN)
            local r_msg = (type(m.risk_reason) == "string" and m.risk_reason ~= "")
                and m.risk_reason
                or "该 Mod 声明了敏感分类或高危能力，请注意账号与数据安全。"
            add_wrapped_paragraph(r_msg, 0.54, COL_BADGE_WARN, 4.0)
        end

        -- Section 4: Permissions & Consent
        local pending_perms = (type(m.pending_permissions) == "table") and m.pending_permissions or {}
        if #pending_perms > 0 or (tonumber(m.high_risk_capabilities or 0) > 0) then
            add_section_header("高危权限与授权", (#pending_perms > 0) and COL_BADGE_WARN or COL_BADGE_ENABLED)
            if #pending_perms > 0 then
                add_wrapped_paragraph("以下高危权限尚未授权，启用前需确认：", 0.53, COL_BADGE_WARN, 4.0)
                for _, p in ipairs(pending_perms) do
                    add_wrapped_paragraph("• " .. (PERM_DESCRIPTIONS[p] or tostring(p)), 0.52, COL_INK_PRIMARY, 10.0)
                end
            else
                add_wrapped_paragraph("已通过所有请求的高危权限授权检查。", 0.53, COL_BADGE_ENABLED, 4.0)
            end
        end

        -- Section 5: Errors / Quarantine / Restart Diagnostics
        if (type(m.last_error) == "string" and m.last_error ~= "") or m.quarantined or m.incompatible_api or m.requires_restart then
            add_section_header("异常与诊断信息", (m.quarantined or m.incompatible_api) and COL_BADGE_ERROR or COL_BADGE_WARN)
            if m.requires_restart then
                add_wrapped_paragraph("状态变更需要重启游戏进程后完全生效（原生模块在进程退出前保持隔离）。", 0.53, COL_BADGE_WARN, 4.0)
            end
            if type(m.last_error) == "string" and m.last_error ~= "" then
                add_wrapped_paragraph("详细信息：" .. m.last_error, 0.53, COL_BADGE_ERROR, 4.0)
            elseif m.quarantined then
                add_wrapped_paragraph("该 Mod 因启动或运行崩溃已被安全隔离；可点击下方「重试」重新尝试加载。", 0.53, COL_BADGE_ERROR, 4.0)
            end
        end

        -- Section 6: Protected Built-in Core / First-Party Extension Info
        if m.is_first_party_extension then
            add_section_header("第一方独立扩展 (C-ABI v2.0)", COL_BADGE_CORE)
            add_wrapped_paragraph(
                "该扩展以独立动态库形式随加载器启动，点击下方「配置」即可管理扩展设置；如不需要可在打包阶段省略对应动态库。",
                0.53, COL_INK_MUTED, 4.0)
            if type(m.capabilities) == "table" and #m.capabilities > 0 then
                add_wrapped_paragraph("已激活能力：" .. table.concat(m.capabilities, ", "), 0.52, COL_INK_PRIMARY, 4.0)
            end
        elseif m.protected then
            add_section_header("受保护核心与 IPC 调试", COL_BADGE_CORE)
            add_wrapped_paragraph("内置 Mod 管理核心在安全模式与热重载期间始终保持活跃，不可禁用或删除。", 0.53, COL_INK_MUTED, 4.0)
            local pair = (ark.ipc and ark.ipc.pairing_info) and ark.ipc.pairing_info() or nil
            if pair and pair.running then
                add_wrapped_paragraph(string.format("IPC 本地端口：127.0.0.1:%d   |   开发模式：%s",
                    pair.port or 0, pair.developer_mode and "已开启" or "已关闭"), 0.53, COL_INK_PRIMARY, 4.0)
                if type(pair.token) == "string" and pair.token ~= "" then
                    add_wrapped_paragraph("完整配对令牌：" .. pair.token, 0.51, COL_BADGE_CORE, 4.0)
                end
            else
                add_wrapped_paragraph("IPC 调试服务当前未启动。", 0.52, COL_INK_MUTED, 4.0)
            end
        end

        if probe_lbl ~= 0 and ark.ui.is_valid(probe_lbl) then
            ark.ui.remove(probe_lbl)
        end

        local total_content_h = (state.list_top - cursor_y) + 12.0
        state.max_scroll = math.max(0.0, total_content_h - vp_h)
        state.scroll_offset = clamp(initial_scroll or 0.0, 0.0, state.max_scroll)

        if state.scroll_viewport ~= 0 then
            state.scroll_area_id = ark.ui.register_scroll_area(state.scroll_viewport, true, function(dy)
                if state.max_scroll <= 0.5 then return end
                local local_dy = dy / math.max(0.1, state.panel_scale)
                state.scroll_offset = clamp(state.scroll_offset + local_dy, 0.0, state.max_scroll)
                layout_detail_scroll_items()
            end)
        end
        layout_detail_scroll_items()

        -- Detail View Footer Action Bar (2, 3, or 4 evenly balanced buttons)
        local detail_actions = {}
        table.insert(detail_actions, {
            style = "footer_secondary",
            text  = "< 返回列表",
            font_scale = 0.60,
            on_click = function()
                local restore_s = state.saved_list_scroll or 0.0
                state.detail_mod_id      = nil
                state.pending_delete_id  = nil
                state.pending_consent_id = nil
                state.status_text        = ""
                local host_root_cur = state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root
                close_panel()
                open_panel(true, restore_s, host_root_cur)
            end,
        })

        if has_cfg then
            table.insert(detail_actions, {
                style = "footer_primary",
                text  = "配置",
                font_scale = 0.62,
                on_click = function()
                    state.pending_delete_id = nil
                    state.pending_consent_id = nil
                    open_mod_config_ui(m)
                end,
            })
        end

        if m.protected then
            table.insert(detail_actions, {
                style = "footer_secondary",
                text  = "关闭",
                font_scale = 0.62,
                on_click = close_panel,
            })
        else
            local toggle_txt, tog_style, tog_font, on_toggle = build_toggle_spec(m)
            local footer_tog_style = (tog_style == "primary") and "footer_primary"
                or ((tog_style == "secondary") and "footer_secondary" or tog_style)
            table.insert(detail_actions, {
                style = footer_tog_style,
                text  = toggle_txt,
                font_scale = math.min(0.62, tog_font + 0.04),
                on_click = on_toggle,
            })

            local confirming = (state.pending_delete_id == mod_id)
            table.insert(detail_actions, {
                style = confirming and "danger_solid" or "danger",
                text  = confirming and "确认删除" or "删除 Mod",
                font_scale = confirming and 0.54 or 0.58,
                on_click = function()
                    if state.pending_delete_id ~= mod_id then
                        state.pending_delete_id = mod_id
                        state.status_text = "再次点击「确认删除」以永久移除 " .. mod_name
                        rebuild_panel(true)
                        return
                    end
                    state.pending_delete_id = nil
                    local ok, err = ark.manager.delete_mod(mod_id)
                    if ok then
                        local restore_s = state.saved_list_scroll or 0.0
                        state.detail_mod_id = nil
                        state.status_text   = "已删除 Mod: " .. mod_name
                        update_entry_badge()
                        local host_root_cur = state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root
                        close_panel()
                        state.status_text = "已删除 Mod: " .. mod_name
                        open_panel(true, restore_s, host_root_cur)
                    else
                        state.status_text = "删除失败: " .. (err or "未知错误")
                        update_entry_badge()
                        rebuild_panel(true)
                    end
                end,
            })
        end

        local n_act = #detail_actions
        local act_w = (n_act <= 2) and 250.0 or ((n_act == 3) and 216.0 or 168.0)
        local gap   = (n_act <= 2) and 36.0 or ((n_act == 3) and 24.0 or 14.0)
        local total_w = n_act * act_w + (n_act - 1) * gap
        local start_x = (bw - total_w) * 0.5 + act_w * 0.5
        for idx, act in ipairs(detail_actions) do
            create_panel_button({
                parent = base,
                x = start_x + (idx - 1) * (act_w + gap),
                y = footer_y, w = act_w, h = footer_h, z = 25,
                style = act.style,
                text = act.text,
                font_scale = act.font_scale,
                on_click = act.on_click,
            })
        end

        if skip_intro_anim then
            ark.ui.set_scale(base, panel_scale, panel_scale)
            ark.ui.set_opacity(base, 255)
        else
            ark.ui.set_scale(base, panel_scale * 0.90, panel_scale * 0.90)
            ark.ui.set_opacity(base, 0)
            ark.fx.scale(base, panel_scale, panel_scale, 0.22, "out_back")
            ark.fx.fade(base, 0, 255, 0.18, "out_quad")
        end
        return
    end

    -- =========================================================================
    -- VIEW B: Spacious Mod List View (max 2 right-side buttons; tap card -> detail)
    -- =========================================================================
    local srv_info = (ark.manager.server_info and ark.manager.server_info()) or { is_official = true, mode = "official" }
    local srv_tag = (srv_info.mode == "offline") and "离线" or (srv_info.is_official and "官方服" or "社区服")
    local mode_tag = safe_mode and "安全模式" or ((ark.get_sandbox_mode() == "offline") and "离线沙盒" or "标准模式")
    local header_title = "ArkModLoader " .. ver .. "  [" .. srv_tag .. " · " .. mode_tag .. "]"
    local title_lbl = ark.ui.create_label(base, header_title, 0.80, 15)
    if title_lbl ~= 0 then
        ark.ui.set_anchor(title_lbl, 0.5, 0.5)
        ark.ui.set_pos(title_lbl, bw * 0.5, bh + 35.0)
        set_rgb(title_lbl, COL_WHITE)
        fit_label_text(title_lbl, header_title, 0.80, bw - 80.0, 38)
    end

    -- Count summary metrics
    local active_count = 0
    local user_count   = 0
    local ext_count    = 0
    for _, m in ipairs(mods) do
        if m.loaded then active_count = active_count + 1 end
        if m.is_first_party_extension then
            ext_count = ext_count + 1
        elseif not m.protected then
            user_count = user_count + 1
        end
    end

    local crash_st       = (ark.manager.crash_status and ark.manager.crash_status()) or {}
    local exit_scheduled = (crash_st.safe_mode_exit_scheduled == true)

    local summary_text
    if safe_mode and exit_scheduled then
        summary_text = "已计划下次启动退出安全模式：当前进程仍处于安全模式，请重启游戏生效"
    elseif safe_mode then
        summary_text = ext_count > 0
            and string.format("安全模式：已保留 %d 个运维扩展可配置/导日志，处理异常后退出重启", ext_count)
            or "检测到启动崩溃保护：已暂停扩展与用户 Mod，处理异常项后退出并重启"
    elseif ext_count > 0 and hidden_ext_count > 0 then
        summary_text = string.format("第一方扩展 %d（已隐藏 %d） · 用户 Mod %d  |  点击卡片看详情", ext_count, hidden_ext_count, user_count)
    elseif ext_count > 0 then
        summary_text = string.format("第一方扩展 %d · 用户 Mod %d  |  运行中 %d  |  点击卡片看详情", ext_count, user_count, active_count)
    elseif hidden_ext_count > 0 then
        summary_text = string.format("共 %d 个 Mod（已隐藏 %d 个扩展）  |  运行中 %d  |  可在内置管理器配置中开启显示", #mods, hidden_ext_count, active_count)
    else
        summary_text = string.format("共 %d 个 Mod（用户 %d）  |  运行中 %d  |  点击卡片查看详情", #mods, user_count, active_count)
    end
    local summary_lbl = ark.ui.create_label(base, summary_text, 0.62, 12)
    if summary_lbl ~= 0 then
        ark.ui.set_anchor(summary_lbl, 0.5, 0.5)
        ark.ui.set_pos(summary_lbl, bw * 0.5, bh - 34.0)
        set_rgb(summary_lbl, safe_mode and COL_BADGE_ERROR or COL_INK_PRIMARY)
        fit_label_text(summary_lbl, summary_text, 0.62, bw - 64.0, 52)
    end

    local ipc_pair = (ark.ipc and ark.ipc.pairing_info) and ark.ipc.pairing_info() or nil
    local default_hint = "点击 Mod 卡片查看完整详情、风险说明与删除  |  上下滑动列表浏览"
    if ipc_pair and ipc_pair.running and type(ipc_pair.token_short) == "string" and ipc_pair.token_short ~= "" then
        default_hint = string.format("IPC :%d | 令牌: %s | 开发模式: %s | 点击卡片看详情",
            ipc_pair.port or 0,
            ipc_pair.token_short,
            ipc_pair.developer_mode and "开" or "关")
    end
    local status_msg = (state.status_text ~= "" and state.status_text) or default_hint
    local status_lbl = ark.ui.create_label(base, status_msg, 0.54, 12)
    if status_lbl ~= 0 then
        ark.ui.set_anchor(status_lbl, 0.5, 0.5)
        ark.ui.set_pos(status_lbl, bw * 0.5, bh - 64.0)
        set_rgb(status_lbl, COL_INK_MUTED)
        fit_label_text(status_lbl, status_msg, 0.54, bw - 64.0, 58)
        state.status_label = status_lbl
    end

    -- Build all Mod row cards in `base` local space
    state.row_widgets = {}
    state.detail_scroll_items = {}
    local row_step = 80.0
    local card_w   = 744.0
    local card_h   = 72.0
    local gem_x    = 44.0
    local left_x   = 60.0

    for _, m in ipairs(mods) do
        local row = {
            card = 0, card_x = bw * 0.5,
            gem = 0, gem_x = gem_x,
            title_lbl = 0, title_x = left_x,
            sub_lbl = 0, sub_x = left_x,
            buttons = {},
        }

        local mod_id = m.id
        local function open_detail()
            state.saved_list_scroll  = state.scroll_offset
            state.detail_mod_id      = mod_id
            state.pending_delete_id  = nil
            state.pending_consent_id = nil
            state.status_text        = ""
            rebuild_panel(false)
        end

        local card = ark.ui.create_sprite(base, ROW_CARD_TEX, 12)
        if card ~= 0 then
            ark.ui.set_anchor(card, 0.5, 0.5)
            ark.ui.size_sprite(card, card_w, card_h)
            row.card = card
            -- Register card body BEFORE right-side buttons so action buttons take touch priority,
            -- while vertical drag automatically cancels card press via TouchRouterService.
            local card_bid = ark.ui.register_button(card, true, function()
                if state.rebuilding then return end
                ark.ui.play_sfx(13)
                open_detail()
            end, function(pressed)
                if not ark.ui.is_valid(card) then return end
                ark.ui.set_opacity(card, pressed and 220 or 255)
            end)
            if card_bid ~= 0 then
                table.insert(state.modal_btn_ids, card_bid)
            end
        end

        local _, _, _, _, badge_col, sub_text = classify_mod(m)
        local has_cfg = has_mod_config(m)

        local gem = ark.ui.create_sprite(base, STATUS_GEM_TEX, 14)
        if gem ~= 0 then
            ark.ui.set_anchor(gem, 0.5, 0.5)
            ark.ui.size_sprite(gem, 6.0, 44.0)
            set_rgb(gem, badge_col)
            row.gem = gem
        end

        -- Generous horizontal text budget: right side has at most 2 compact buttons!
        local right_buttons_left_x = m.protected
            and (has_cfg and (bw - 254.0) or (bw - 170.0))
            or (bw - 246.0)
        local text_max_px = math.max(240.0, right_buttons_left_x - left_x - 14.0)

        local full_title = (m.name or m.id) .. "  v" .. (m.version or "0.0.0")
        local t_lbl = ark.ui.create_label(base, full_title, 0.66, 16)
        if t_lbl ~= 0 then
            ark.ui.set_anchor(t_lbl, 0.0, 0.5)
            set_rgb(t_lbl, COL_INK_PRIMARY)
            fit_label_text(t_lbl, full_title, 0.66, text_max_px, 34)
            row.title_lbl = t_lbl
        end

        local s_lbl = ark.ui.create_label(base, sub_text, 0.52, 16)
        if s_lbl ~= 0 then
            ark.ui.set_anchor(s_lbl, 0.0, 0.5)
            set_rgb(s_lbl, badge_col)
            fit_label_text(s_lbl, sub_text, 0.52, text_max_px, 48)
            row.sub_lbl = s_lbl
        end

        if m.protected then
            if has_cfg then
                local cfg_btn = create_panel_button({
                    parent = base,
                    x = bw - 208.0, y = vp_cy,
                    w = 92.0, h = 38.0, z = 18,
                    style = "primary",
                    text = "配置",
                    font_scale = 0.58,
                    on_click = function()
                        state.pending_delete_id = nil
                        open_mod_config_ui(m)
                    end,
                })
                if cfg_btn then table.insert(row.buttons, cfg_btn) end
            end

            local lock_btn = create_panel_button({
                parent = base,
                x = has_cfg and (bw - 98.0) or (bw - 104.0), y = vp_cy,
                w = has_cfg and 112.0 or 128.0, h = 38.0, z = 18,
                style = "locked",
                text = m.is_first_party_extension and "扩展详情" or "核心详情",
                font_scale = 0.52,
                text_color = COL_BADGE_CORE,
                on_click = open_detail,
            })
            if lock_btn then table.insert(row.buttons, lock_btn) end
        else
            local toggle_txt, tog_style, tog_font, on_toggle = build_toggle_spec(m)

            -- Create Toggle button FIRST (primary/secondary) so automated UI click harnesses & users
            -- hit Enable/Disable predictably, with Config or Detail neatly beside it.
            local tog_btn = create_panel_button({
                parent = base,
                x = bw - 196.0, y = vp_cy,
                w = 98.0, h = 38.0, z = 18,
                style = tog_style,
                text = toggle_txt,
                font_scale = tog_font,
                on_click = on_toggle,
            })
            if tog_btn then table.insert(row.buttons, tog_btn) end

            if has_cfg then
                local cfg_btn = create_panel_button({
                    parent = base,
                    x = bw - 90.0, y = vp_cy,
                    w = 92.0, h = 38.0, z = 18,
                    style = "primary",
                    text = "配置",
                    font_scale = 0.58,
                    on_click = function()
                        state.pending_delete_id = nil
                        state.pending_consent_id = nil
                        open_mod_config_ui(m)
                    end,
                })
                if cfg_btn then table.insert(row.buttons, cfg_btn) end
            else
                local detail_btn = create_panel_button({
                    parent = base,
                    x = bw - 90.0, y = vp_cy,
                    w = 92.0, h = 38.0, z = 18,
                    style = "locked",
                    text = "详情",
                    font_scale = 0.56,
                    text_color = COL_BADGE_CORE,
                    on_click = open_detail,
                })
                if detail_btn then table.insert(row.buttons, detail_btn) end
            end
        end

        table.insert(state.row_widgets, row)
    end

    if user_count == 0 and #state.row_widgets <= 1 then
        local empty_lbl = ark.ui.create_label(
            base,
            "暂无外部 Mod · 点击下方「导入 Mod」选择 ZIP 压缩包导入",
            0.54, 14)
        if empty_lbl ~= 0 then
            ark.ui.set_anchor(empty_lbl, 0.5, 0.5)
            ark.ui.set_pos(empty_lbl, bw * 0.5, state.list_top - 134.0)
            set_rgb(empty_lbl, COL_INK_MUTED)
        end
    end

    local total_list_h = (#state.row_widgets) * row_step + 12.0
    state.max_scroll = math.max(0.0, total_list_h - vp_h)
    state.scroll_offset = clamp(initial_scroll or 0.0, 0.0, state.max_scroll)

    if state.scroll_viewport ~= 0 then
        state.scroll_area_id = ark.ui.register_scroll_area(state.scroll_viewport, true, function(dy)
            if state.max_scroll <= 0.5 then return end
            local local_dy = dy / math.max(0.1, state.panel_scale)
            state.scroll_offset = clamp(state.scroll_offset + local_dy, 0.0, state.max_scroll)
            layout_scroll_rows()
        end)
    end

    layout_scroll_rows()

    local function on_import()
        state.pending_delete_id = nil
        local pst = (ark.platform and ark.platform.status) and ark.platform.status() or nil
        if pst and pst.jni_bridge_available and ark.platform.pick_file and ark.manager.import_archive then
            state.status_text = "请在文件选择器中选择 Mod 压缩包 (.zip)..."
            if state.status_label ~= 0 and ark.ui.is_valid(state.status_label) then
                ark.ui.set_text(state.status_label, state.status_text)
            end
            local req_id, pick_err = ark.platform.pick_file("*/*", function(ok, staged_path, err)
                local function release_stage()
                    if ark.platform and ark.platform.release_import_stage
                        and type(staged_path) == "string" and staged_path ~= "" then
                        local stage_dir = staged_path:match("^(.*)[/\\][^/\\]+$")
                        if stage_dir and stage_dir ~= "" then
                            pcall(ark.platform.release_import_stage, stage_dir)
                        end
                    end
                end

                if not ok or type(staged_path) ~= "string" or staged_path == "" then
                    release_stage()
                    state.status_text = (err and err ~= "")
                        and ("已取消或读取失败: " .. truncate_str(err, 40))
                        or "已取消选择压缩包"
                else
                    local count, imp_err, _ids, subdir = ark.manager.import_archive(staged_path)
                    release_stage()
                    if count and count > 0 then
                        if subdir and subdir ~= "" then
                            state.status_text = string.format("已导入 %d 个 Mod 至 mods/%s/ 并完成热重载", count, subdir)
                        else
                            state.status_text = string.format("已导入 %d 个 Mod 至 mods/ 并完成热重载", count)
                        end
                    else
                        state.status_text = "导入失败: " .. truncate_str(imp_err or "压缩包中未发现有效 Mod", 44)
                    end
                end
                update_entry_badge()
                if state.panel_open then
                    rebuild_panel(false)
                end
            end)
            if not req_id then
                state.status_text = "无法打开文件选择器: " .. truncate_str(pick_err or "未知错误", 40)
                if state.status_label ~= 0 and ark.ui.is_valid(state.status_label) then
                    ark.ui.set_text(state.status_label, state.status_text)
                end
            end
            return
        end

        -- Fallback when Android SAF JNI bridge is unavailable (host tests / non-DEX builds)
        local count, err = ark.manager.import_pending()
        if count and count > 0 then
            state.status_text = string.format("成功导入 %d 个 Mod 并完成热重载", count)
        else
            local idir = ark.manager.get_import_dir() or "import/"
            state.status_text = (err and err ~= "")
                and ("导入提示: " .. truncate_str(err, 42))
                or ("未发现待导入 Mod，请放入: " .. truncate_str(idir, 36))
        end
        update_entry_badge()
        rebuild_panel(false)
    end

    local function on_reload()
        state.pending_delete_id = nil
        local res = ark.manager.reload_all()
        if res and res.safe_mode then
            state.status_text = res.safe_mode_exit_scheduled
                and "当前仍处于安全模式，请重启游戏以完成退出并加载 Mod"
                or "当前处于安全模式，用户 Mod 已暂停；请先退出安全模式并重启"
        elseif res then
            state.status_text = string.format("热重载完成：已加载 %d/%d（隔离 %d）",
                res.loaded or 0, res.discovered or 0, res.quarantined or 0)
        else
            state.status_text = "热重载完成"
        end
        update_entry_badge()
        rebuild_panel(true)
    end

    local function on_exit_safe()
        state.pending_delete_id = nil
        local res = ark.manager.exit_safe_mode()
        if res and res.requires_restart then
            state.status_text = "已计划下次启动退出安全模式，请重启游戏生效（已隔离 Mod 仍保持隔离）"
        else
            state.status_text = "已重置安全模式状态并重新加载用户 Mod"
        end
        update_entry_badge()
        rebuild_panel(false)
    end

    if safe_mode then
        create_panel_button({
            parent = base, x = bw * 0.160, y = footer_y, w = 170.0, h = footer_h, z = 25,
            style = "footer_primary", text = exit_scheduled and "待重启退出" or "退出安全模式", font_scale = 0.54, on_click = on_exit_safe,
        })
        create_panel_button({
            parent = base, x = bw * 0.387, y = footer_y, w = 170.0, h = footer_h, z = 25,
            style = "footer_secondary", text = "导入 Mod", font_scale = 0.60, on_click = on_import,
        })
        create_panel_button({
            parent = base, x = bw * 0.613, y = footer_y, w = 170.0, h = footer_h, z = 25,
            style = "footer_primary", text = "热重载", font_scale = 0.60, on_click = on_reload,
        })
        create_panel_button({
            parent = base, x = bw * 0.840, y = footer_y, w = 170.0, h = footer_h, z = 25,
            style = "footer_secondary", text = "关闭", font_scale = 0.60, on_click = close_panel,
        })
    else
        create_panel_button({
            parent = base, x = bw * 0.195, y = footer_y, w = 216.0, h = footer_h, z = 25,
            style = "footer_secondary", text = "导入 Mod", font_scale = 0.66, on_click = on_import,
        })
        create_panel_button({
            parent = base, x = bw * 0.500, y = footer_y, w = 216.0, h = footer_h, z = 25,
            style = "footer_primary", text = "热重载", font_scale = 0.66, on_click = on_reload,
        })
        create_panel_button({
            parent = base, x = bw * 0.805, y = footer_y, w = 216.0, h = footer_h, z = 25,
            style = "footer_secondary", text = "关闭", font_scale = 0.66, on_click = close_panel,
        })
    end

    -- Entrance animation (driven smoothly across MainMenu via DirectorTickService!)
    if skip_intro_anim then
        ark.ui.set_scale(base, panel_scale, panel_scale)
        ark.ui.set_opacity(base, 255)
    else
        ark.ui.set_scale(base, panel_scale * 0.90, panel_scale * 0.90)
        ark.ui.set_opacity(base, 0)
        ark.fx.scale(base, panel_scale, panel_scale, 0.22, "out_back")
        ark.fx.fade(base, 0, 255, 0.18, "out_quad")
    end
end

local function create_main_menu_entry(root, allow_without_ref)
    if not root or root == 0 or not ark.ui.is_valid(root) then return end

    -- Look up native Customize button ([MainMenuScene + 0x368]) FIRST.
    -- CRITICAL: On real Arcaea, Cocos Node::onEnter() fires BEFORE MainMenuScene's deferred init()
    -- populates MainMenu.csb / TopBar / customizeButton. If we injected at z=0 while ref==0, our
    -- button would get orderOfArrival=1 (BEHIND MainMenu.csb's networkButton!), causing MainMenu.csb
    -- to swallow touches over the upper half of Mod Manager and shifting its effective hitbox downward!
    local ref = ark.ui.get_customize_button(root)
    if ref == 0 and not allow_without_ref then
        return
    end

    -- Idempotent: if already natively injected into THIS MainMenuScene AFTER customizeButton,
    -- just refresh badge! If a fallback was ever created before ref existed, rebuild it cleanly after ref.
    if state.entry_scene_root == root and state.entry_normal ~= 0 and ark.ui.is_valid(state.entry_normal) then
        if state.entry_mirrored_ref or ref == 0 then
            update_entry_badge()
            return
        end
    end

    if state.entry_btn_id ~= 0 then
        ark.ui.unregister_button(state.entry_btn_id)
        state.entry_btn_id = 0
    end
    -- NEVER remove stale handles belonging to a previous destroyed MainMenuScene instance!
    if state.entry_scene_root == root then
        for _, h in ipairs({state.entry_normal, state.entry_pressed}) do
            if h ~= 0 and ark.ui.is_valid(h) then ark.ui.remove(h) end
        end
    end
    state.entry_scene_root   = root
    state.entry_mirrored_ref = (ref ~= 0)
    state.entry_normal       = 0
    state.entry_pressed      = 0
    state.entry_tag_bg       = 0
    state.entry_shadow       = 0
    state.entry_label        = 0

    -- Mirror native Customize button ([MainMenuScene + 0x368]) exact parent, z-order, y, anchor & scale!
    local parent  = root
    local ref_z   = 0
    local btn_x   = 208.0
    local btn_y   = 80.0
    local btn_ax  = 0.5
    local btn_ay  = 0.5
    local btn_sx  = 1.0
    local btn_sy  = 1.0
    local vis_w   = 122.67
    local vis_h   = 90.0
    -- Native themes-btn.png has 19.3du transparent glow padding per side and theme-custom-tag.png is 112.7du opaque.
    -- Center-to-center spacing = vis_w + 1.0 (~123.7du) keeps the two dark ribbons ~11du apart cleanly!
    local ribbon_pad = 1.0

    if ref ~= 0 then
        local p = ark.ui.get_parent(ref)
        if p ~= 0 then parent = p end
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
            btn_x = ref_right + ribbon_pad + btn_ax * vis_w
        end
    end

    -- 1. Prefer real native cocos2d::ui::Button (exact native press swap, z-order occlusion & transition lifecycle!)
    local native_btn = ark.ui.create_native_button(parent, BTN_NORMAL_TEX, BTN_PRESSED_TEX, ref_z, function()
        open_panel(false, 0.0, state.scene_root)
    end)

    if native_btn ~= 0 then
        ark.ui.set_anchor(native_btn, btn_ax, btn_ay)
        ark.ui.set_pos(native_btn, btn_x, btn_y)
        ark.ui.set_opacity(native_btn, 255)
        ark.ui.set_cascade_opacity(native_btn, true)

        local bw, bh = ark.ui.get_content_size(native_btn)
        local eff_sx = (bw and bw > 1.0) and (vis_w / bw) or btn_sx
        local eff_sy = (bh and bh > 1.0) and (vis_h / bh) or btn_sy
        ark.ui.set_scale(native_btn, eff_sx, eff_sy)

        -- Exact binary-verified constants from MainMenuScene::init (0x55FDA0 & 0x5607E0):
        -- Child 1: dark gradient ribbon + two white diamonds at (61.0, 3.0), opacity 220
        local tag_x = 61.0
        local tag_bg = ark.ui.create_sprite(native_btn, BTN_TAG_BG_TEX, 1)
        if tag_bg ~= 0 then
            ark.ui.set_anchor(tag_bg, 0.5, 0.5)
            ark.ui.set_pos(tag_bg, tag_x, 3.0)
            ark.ui.set_opacity(tag_bg, 220)
        end

        -- Child 2 & 3: crisp 14pt label (30pt * 0.47) + (1,-1) dark drop shadow; +0.6du optical baseline alignment
        local lbl_scale = 0.47
        local shadow_lbl = ark.ui.create_label(native_btn, "Mod 管理", lbl_scale, 2)
        if shadow_lbl ~= 0 then
            ark.ui.set_anchor(shadow_lbl, 0.5, 0.5)
            ark.ui.set_pos(shadow_lbl, tag_x + 1.0, 6.6)
            ark.ui.set_color(shadow_lbl, 0, 0, 0)
            ark.ui.set_opacity(shadow_lbl, 200)
        end
        local lbl = ark.ui.create_label(native_btn, "Mod 管理", lbl_scale, 3)
        if lbl ~= 0 then
            ark.ui.set_anchor(lbl, 0.5, 0.5)
            ark.ui.set_pos(lbl, tag_x, 7.6)
        end

        state.entry_normal = native_btn
        state.entry_tag_bg = tag_bg
        state.entry_shadow = shadow_lbl
        state.entry_label  = lbl
        update_entry_badge()
        return
    end

    -- 2. Graceful fallback if ui::Button factory is unavailable
    local normal_sp = ark.ui.create_sprite(parent, BTN_NORMAL_TEX, ref_z)
    local prs_tex   = BTN_PRESSED_TEX
    if normal_sp == 0 then
        normal_sp = ark.ui.create_sprite(parent, BTN_FALLBACK_TEX, ref_z)
        prs_tex   = BTN_FALLBACK_PRS_TEX
    end
    if normal_sp == 0 then return end

    ark.ui.set_anchor(normal_sp, btn_ax, btn_ay)
    ark.ui.set_pos(normal_sp, btn_x, btn_y)
    ark.ui.set_cascade_opacity(normal_sp, true)
    local bw, bh = ark.ui.get_content_size(normal_sp)
    local eff_sx = (bw and bw > 1.0) and (vis_w / bw) or btn_sx
    local eff_sy = (bh and bh > 1.0) and (vis_h / bh) or btn_sy
    ark.ui.set_scale(normal_sp, eff_sx, eff_sy)

    local pressed_sp = ark.ui.create_sprite(parent, prs_tex, ref_z)
    local prs_sx, prs_sy = eff_sx, eff_sy
    if pressed_sp ~= 0 then
        ark.ui.set_anchor(pressed_sp, btn_ax, btn_ay)
        ark.ui.set_pos(pressed_sp, btn_x, btn_y)
        local pbw, pbh = ark.ui.get_content_size(pressed_sp)
        prs_sx = (pbw and pbw > 1.0) and (vis_w / pbw) or eff_sx
        prs_sy = (pbh and pbh > 1.0) and (vis_h / pbh) or eff_sy
        ark.ui.set_scale(pressed_sp, prs_sx, prs_sy)
        ark.ui.set_visible(pressed_sp, false)
    end

    local cx_local = (bw and bw > 1.0) and (bw * 0.5) or 61.33
    local tag_bg = ark.ui.create_sprite(normal_sp, BTN_TAG_BG_TEX, 1)
    if tag_bg ~= 0 then
        ark.ui.set_anchor(tag_bg, 0.5, 0.5)
        ark.ui.set_pos(tag_bg, cx_local, 3.0)
        ark.ui.set_opacity(tag_bg, 220)
    end
    local lbl_scale = 0.47
    local shadow_lbl = ark.ui.create_label(normal_sp, "Mod 管理", lbl_scale, 2)
    if shadow_lbl ~= 0 then
        ark.ui.set_anchor(shadow_lbl, 0.5, 0.5)
        ark.ui.set_pos(shadow_lbl, cx_local + 1.0, 6.0)
        ark.ui.set_color(shadow_lbl, 0, 0, 0)
        ark.ui.set_opacity(shadow_lbl, 200)
    end
    local lbl = ark.ui.create_label(normal_sp, "Mod 管理", lbl_scale, 3)
    if lbl ~= 0 then
        ark.ui.set_anchor(lbl, 0.5, 0.5)
        ark.ui.set_pos(lbl, cx_local, 7.0)
    end

    state.entry_normal  = normal_sp
    state.entry_pressed = pressed_sp
    state.entry_tag_bg  = tag_bg
    state.entry_shadow  = shadow_lbl
    state.entry_label   = lbl
    update_entry_badge()

    state.entry_btn_id = ark.ui.register_button(normal_sp, false, function()
        open_panel(false, 0.0, state.scene_root)
    end, function(pressed)
        if not ark.ui.is_valid(normal_sp) then return end
        local k = pressed and 0.94 or 1.0
        ark.fx.cancel_node(normal_sp)
        if pressed_sp ~= 0 and ark.ui.is_valid(pressed_sp) then
            ark.fx.cancel_node(pressed_sp)
            ark.ui.set_visible(pressed_sp, pressed)
            ark.fx.scale(pressed_sp, prs_sx * k, prs_sy * k, 0.07, "out_quad")
        end
        ark.fx.scale(normal_sp, eff_sx * k, eff_sy * k, 0.07, "out_quad")
    end)
end

local function clear_settings_entry()
    if state.settings_entry_btn_id ~= 0 then
        ark.ui.unregister_button(state.settings_entry_btn_id)
        state.settings_entry_btn_id = 0
    end
    if state.settings_entry_lbl ~= 0 and ark.ui.is_valid(state.settings_entry_lbl) then
        ark.ui.remove(state.settings_entry_lbl)
    end
    if state.settings_entry_btn ~= 0 and ark.ui.is_valid(state.settings_entry_btn) then
        ark.ui.remove(state.settings_entry_btn)
    end
    state.settings_entry_lbl = 0
    state.settings_entry_btn = 0
    state.settings_root      = 0
end

local function create_settings_entry(root)
    if not root or root == 0 or not ark.ui.is_valid(root) then return end
    if state.settings_root ~= 0 then
        if state.panel_open and state.panel_host_root == state.settings_root then
            close_panel()
        end
        clear_settings_entry()
    end
    state.settings_root = root

    local vis_ox, vis_oy, vis_w, vis_h = ark.ui.get_visible_rect()
    vis_ox = vis_ox or 0.0
    vis_oy = vis_oy or 0.0
    vis_w  = (vis_w and vis_w > 100.0) and vis_w or 1280.0
    vis_h  = (vis_h and vis_h > 100.0) and vis_h or 720.0

    local btn_w = clamp(vis_w * 0.140, 152.0, 192.0)
    local btn_h = clamp(btn_w * (76.0 / 224.0), 46.0, 58.0)
    local bx    = vis_ox + vis_w - btn_w * 0.5 - 28.0
    local by    = vis_oy + btn_h * 0.5 + 16.0

    -- Attach inside DialogLayerV2's animated content container so open/close fade & scale stay lock-step
    local entry_parent = root
    local local_bx, local_by = bx, by
    if ark.ui.get_dialog_content_container then
        local container = ark.ui.get_dialog_content_container(root)
        if container and container ~= 0 and ark.ui.is_valid(container) then
            local cx, cy = ark.ui.get_pos(container)
            local cw, ch = ark.ui.get_content_size(container)
            local ax, ay = ark.ui.get_anchor(container)
            if cx and cy and cw and ch and cw > 100.0 and ch > 100.0 then
                local ox = cx - (ax or 0.5) * cw
                local oy = cy - (ay or 0.5) * ch
                entry_parent = container
                local_bx = bx - ox
                local_by = by - oy
            end
        end
    end

    local function on_open_from_settings()
        ark.ui.play_sfx(13)
        open_panel(false, 0.0, state.settings_root)
    end

    local btn = ark.ui.create_native_button(entry_parent, BTN_PRIMARY_TEX, BTN_PRIMARY_PRS_TEX, 180, on_open_from_settings)
    if btn == 0 then
        btn = ark.ui.create_sprite(entry_parent, BTN_PRIMARY_TEX, 180)
        if btn == 0 then
            btn = ark.ui.create_sprite(entry_parent, DIALOG_TOP_TEX, 180)
        end
        if btn ~= 0 then
            state.settings_entry_btn_id = ark.ui.register_button(btn, false, on_open_from_settings)
        end
    end
    if btn == 0 then return end

    ark.ui.set_anchor(btn, 0.5, 0.5)
    ark.ui.set_cascade_opacity(btn, true)
    ark.ui.size_sprite(btn, btn_w, btn_h)
    ark.ui.set_pos(btn, local_bx, local_by)
    state.settings_entry_btn = btn

    local lbl = ark.ui.create_label(entry_parent, "Mod 管理", 0.56, 181)
    if lbl ~= 0 then
        ark.ui.set_anchor(lbl, 0.5, 0.5)
        ark.ui.set_pos(lbl, local_bx, local_by)
        set_rgb(lbl, COL_WHITE)
        state.settings_entry_lbl = lbl
    end
    update_entry_badge()
end

-- Native pre-Frame-0 injection: runs right after MainMenuScene::init() populates MainMenu.csb,
-- TopBar & customizeButton (BEFORE shutter opens!), ensuring orderOfArrival > MainMenu.csb and
-- exact z=0 occlusion under the Network drawer.
ark.events.on_scene_init(function(scene_name, root)
    if scene_name == "MainMenuScene" then
        if state.panel_open and state.panel_host_root == state.scene_root then
            close_panel()
        end
        state.scene_root = root
        apply_topbar_brand(root)
        create_main_menu_entry(root, true)
    end
end)

-- Runs on MainMenuScene::onEnter() (note: on real Arcaea this fires BEFORE deferred MainMenuScene::init(),
-- so pass allow_without_ref=false to avoid adding Mod Manager behind MainMenu.csb!).
-- Also injects the "Mod 管理" quick-entry button into native SettingsLayerV2 so users can manage,
-- toggle, import & configure mods from any scene where Settings is opened.
ark.events.on_scene_enter(function(scene_name, root)
    if scene_name == "MainMenuScene" then
        state.scene_root = root
        apply_topbar_brand(root)
        if not ark.manager.in_safe_mode() then
            ark.manager.mark_boot_stable()
        end
        create_main_menu_entry(root, false)
    elseif scene_name == "SettingsLayerV2" then
        create_settings_entry(root)
    end
end)

ark.events.on_scene_exit(function(scene_name, root)
    if scene_name == "MainMenuScene" then
        -- Close modal overlay on exit, but keep entry_* state intact across pushScene/popScene!
        -- On replaceScene, Cocos Node::cleanup() invalidates old handles automatically and
        -- create_main_menu_entry(new_root) skips removing handles from a different scene root.
        if state.panel_open and (root == 0 or state.panel_host_root == root) then
            close_panel()
        end
    elseif scene_name == "SettingsLayerV2" then
        if state.panel_open and (root == 0 or state.panel_host_root == state.settings_root or state.panel_host_root == root) then
            close_panel()
        end
        clear_settings_entry()
    end
end)

sync_extension_visibility_settings()
ark.log("info", "Built-in Mod Manager UI initialized (version " .. (ark.get_version() or "1.3.1-alpha") .. ")")
