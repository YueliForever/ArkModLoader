-- ArkModLoader Standard Library: Composable UI Components
-- High-level cards, modals, pill buttons, badges & sliders built purely on `ark.ui` + `layout_presets`.

local layout = require("ark_stdlib.layout_presets")

local M = {}

local function safe_remove(handle)
    if handle and handle ~= 0 and ark and ark.ui and ark.ui.remove then
        if not ark.ui.is_valid or ark.ui.is_valid(handle) then
            ark.ui.remove(handle)
        end
    end
end

local function create_container(parent, w, h, z)
    if ark and ark.ui and ark.ui.tree and ark.ui.tree.create_container then
        local c = ark.ui.tree.create_container(parent, z or 20)
        if c and c ~= 0 then
            if ark.ui.set_content_size then
                ark.ui.set_content_size(c, w, h)
            end
            return c
        end
    end
    if ark and ark.ui and ark.ui.create_draw_node then
        return ark.ui.create_draw_node(parent, z or 20)
    end
    return 0
end

--- Create a styled card container with optional header label and vertical AxisLayout body.
function M.create_card(parent, opts)
    opts = type(opts) == "table" and opts or {}
    if not parent or parent == 0 or not ark or not ark.ui then
        return nil
    end
    local w = tonumber(opts.width) or 320
    local h = tonumber(opts.height) or 180
    local z = tonumber(opts.z_order) or 20
    local bg = opts.bg or { 22, 20, 36, 224 }
    local border = opts.border or { 130, 118, 220, 200 }

    local root = create_container(parent, w, h, z)
    if not root or root == 0 then
        return nil
    end
    if opts.x and opts.y and ark.ui.set_position then
        ark.ui.set_position(root, opts.x, opts.y)
    end

    local draw = ark.ui.create_draw_node and ark.ui.create_draw_node(root, 0) or 0
    if draw and draw ~= 0 then
        if ark.ui.draw_solid_rect then
            ark.ui.draw_solid_rect(draw, 0, 0, w, h, bg[1], bg[2], bg[3], bg[4] or 224)
        end
        if ark.ui.draw_rect then
            ark.ui.draw_rect(
                draw, 0, 0, w, h, tonumber(opts.border_width) or 1.5, border[1], border[2], border[3], border[4] or 200
            )
        end
    end

    local title_handle = 0
    if type(opts.title) == "string" and opts.title ~= "" and ark.ui.create_label then
        title_handle = ark.ui.create_label(root, opts.title, opts.title_size or 20, 2)
        if title_handle and title_handle ~= 0 and ark.ui.set_position then
            ark.ui.set_position(title_handle, w * 0.5, h - 24)
        end
    end

    if opts.auto_layout ~= false then
        layout.apply_column(root, {
            gap = opts.gap or 8,
            padding = opts.padding or 12,
            align = opts.align or "center",
        })
    end

    return {
        root = root,
        bg = draw,
        title = title_handle,
        width = w,
        height = h,
        destroy = function()
            safe_remove(root)
        end,
    }
end

--- Create a compact badge (background DrawNode + centered Label).
function M.create_badge(parent, opts)
    opts = type(opts) == "table" and opts or {}
    if not parent or parent == 0 or not ark or not ark.ui then
        return nil
    end
    local w = tonumber(opts.width) or 136
    local h = tonumber(opts.height) or 30
    local z = tonumber(opts.z_order) or 25
    local bg = opts.bg or { 32, 34, 58, 220 }
    local root = create_container(parent, w, h, z)
    if not root or root == 0 then
        return nil
    end
    if opts.x and opts.y and ark.ui.set_position then
        ark.ui.set_position(root, opts.x, opts.y)
    end
    local draw = ark.ui.create_draw_node and ark.ui.create_draw_node(root, 0) or 0
    if draw and draw ~= 0 and ark.ui.draw_solid_rect then
        ark.ui.draw_solid_rect(draw, 0, 0, w, h, bg[1], bg[2], bg[3], bg[4] or 220)
    end
    local label = ark.ui.create_label and ark.ui.create_label(root, opts.text or "", opts.font_size or 15, 1) or 0
    if label and label ~= 0 and ark.ui.set_position then
        ark.ui.set_position(label, w * 0.5, h * 0.5)
    end
    return {
        root = root,
        bg = draw,
        label = label,
        set_text = function(text)
            if label and label ~= 0 and ark.ui.set_text then
                ark.ui.set_text(label, tostring(text or ""))
            end
        end,
        destroy = function()
            safe_remove(root)
        end,
    }
end

--- Create a touchable pill button backed by `ark.ui.create_button`.
function M.create_pill_button(parent, opts)
    opts = type(opts) == "table" and opts or {}
    if not parent or parent == 0 or not ark or not ark.ui or not ark.ui.create_button then
        return nil
    end
    local text = tostring(opts.text or "Button")
    local bg_tex = tostring(opts.bg_tex or "")
    local x = tonumber(opts.x) or 0
    local y = tonumber(opts.y) or 0
    local w = tonumber(opts.width) or 160
    local h = tonumber(opts.height) or 44
    local z = tonumber(opts.z_order) or 24
    local on_click = type(opts.on_click) == "function" and opts.on_click or function() end
    local handle = ark.ui.create_button(parent, bg_tex, text, x, y, w, h, z, on_click, opts.modal_only == true)
    return {
        handle = handle or 0,
        set_text = function(new_text)
            if handle and handle ~= 0 and ark.ui.set_text then
                ark.ui.set_text(handle, tostring(new_text or ""))
            end
        end,
        destroy = function()
            safe_remove(handle)
        end,
    }
end

--- Create a Safe-Area-centered modal dialog with an AxisLayout footer button row.
function M.create_modal(parent, opts)
    opts = type(opts) == "table" and opts or {}
    if not parent or parent == 0 or not ark or not ark.ui then
        return nil
    end
    local sr = layout.safe_rect(opts.margin or 16)
    local w = math.min(tonumber(opts.width) or 460, math.max(240, sr.width))
    local h = math.min(tonumber(opts.height) or 260, math.max(160, sr.height))
    local x = sr.cx - w * 0.5
    local y = sr.cy - h * 0.5

    local card = M.create_card(parent, {
        x = x,
        y = y,
        width = w,
        height = h,
        z_order = opts.z_order or 90,
        title = opts.title,
        title_size = opts.title_size or 22,
        bg = opts.bg or { 20, 18, 34, 240 },
        border = opts.border or { 154, 124, 255, 225 },
        auto_layout = false,
    })
    if not card then
        return nil
    end

    local message_handle = 0
    if type(opts.message) == "string" and opts.message ~= "" and ark.ui.create_label then
        message_handle = ark.ui.create_label(card.root, opts.message, opts.message_size or 16, 2)
        if message_handle and message_handle ~= 0 and ark.ui.set_position then
            ark.ui.set_position(message_handle, w * 0.5, h * 0.54)
        end
    end

    local button_handles = {}
    local buttons = type(opts.buttons) == "table" and opts.buttons or {}
    if #buttons > 0 then
        local footer = create_container(card.root, w - 32, 52, 4)
        if footer and footer ~= 0 then
            if ark.ui.set_position then
                ark.ui.set_position(footer, 16, 16)
            end
            local btn_w = math.min(180, math.floor((w - 48 - (#buttons - 1) * 12) / #buttons))
            for i, spec in ipairs(buttons) do
                local btn = M.create_pill_button(footer, {
                    text = spec.text or "OK",
                    x = (i - 1) * (btn_w + 12) + btn_w * 0.5,
                    y = 24,
                    width = btn_w,
                    height = 42,
                    z_order = 5,
                    on_click = spec.on_click,
                })
                if btn then
                    button_handles[#button_handles + 1] = btn
                end
            end
            layout.apply_row(footer, { gap = 12, padding = 4, align = "center" })
        end
    end

    return {
        root = card.root,
        title = card.title,
        message = message_handle,
        buttons = button_handles,
        close = function()
            card.destroy()
        end,
    }
end

return M
