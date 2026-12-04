-- ArkModLoader Standard Library: Safe Area, Semantic Node-IDs & Declarative Layout Presets
-- Built on `ark.ui`, `ark.platform.get_safe_area_insets`, and `AxisLayout` / `AnchorLayout`.

local M = {}

--- Query the current Cocos2d-x visible rect as a structured table.
function M.visible_rect()
    if ark and ark.ui and ark.ui.get_visible_rect then
        local ox, oy, vw, vh = ark.ui.get_visible_rect()
        if ox and oy and vw and vh then
            return { x = ox, y = oy, width = vw, height = vh }
        end
    end
    return { x = 0, y = 0, width = 1280, height = 720 }
end

--- Query Safe Area insets (top, bottom, left, right) in design coordinates.
function M.safe_insets()
    if ark and ark.platform and ark.platform.get_safe_area_insets then
        local ok, ins = pcall(ark.platform.get_safe_area_insets)
        if ok and type(ins) == "table" then
            return {
                top = tonumber(ins.top) or 0,
                bottom = tonumber(ins.bottom) or 0,
                left = tonumber(ins.left) or 0,
                right = tonumber(ins.right) or 0,
            }
        end
    end
    return { top = 0, bottom = 0, left = 0, right = 0 }
end

--- Compute the usable Safe Area rectangle with optional extra outer margin.
function M.safe_rect(margin)
    local m = tonumber(margin) or 0
    local vr = M.visible_rect()
    local ins = M.safe_insets()
    local left = vr.x + ins.left + m
    local bottom = vr.y + ins.bottom + m
    local right = vr.x + vr.width - ins.right - m
    local top = vr.y + vr.height - ins.top - m
    local w = math.max(0, right - left)
    local h = math.max(0, top - bottom)
    return {
        x = left,
        y = bottom,
        width = w,
        height = h,
        left = left,
        bottom = bottom,
        right = left + w,
        top = bottom + h,
        cx = left + w * 0.5,
        cy = bottom + h * 0.5,
        insets = ins,
    }
end

--- Clamp an anchor box (x, y, width, height) inside the device Safe Area.
function M.clamp_to_safe_area(x, y, width, height, margin)
    local sr = M.safe_rect(margin)
    local w = math.max(0, tonumber(width) or 0)
    local h = math.max(0, tonumber(height) or 0)
    local cx = math.max(sr.left, math.min(tonumber(x) or sr.left, math.max(sr.left, sr.right - w)))
    local cy = math.max(sr.bottom, math.min(tonumber(y) or sr.bottom, math.max(sr.bottom, sr.top - h)))
    return cx, cy, sr
end

--- Construct a declarative horizontal `AxisLayout` configuration table.
function M.row(opts)
    opts = type(opts) == "table" and opts or {}
    return {
        direction = "horizontal",
        gap = opts.gap or 8,
        padding = opts.padding or 0,
        align = opts.align or "center",
        cross_align = opts.cross_align or "center",
        auto_grow = opts.auto_grow == true,
        auto_scale = opts.auto_scale == true,
        wrap = opts.wrap == true,
    }
end

--- Construct a declarative vertical `AxisLayout` configuration table.
function M.column(opts)
    opts = type(opts) == "table" and opts or {}
    return {
        direction = "vertical",
        gap = opts.gap or 8,
        padding = opts.padding or 0,
        align = opts.align or "center",
        cross_align = opts.cross_align or "center",
        auto_grow = opts.auto_grow == true,
        auto_scale = opts.auto_scale == true,
        wrap = opts.wrap == true,
    }
end

--- Apply an `AxisLayout` row to a container node and recompute child coordinates.
function M.apply_row(container, opts)
    if not container or container == 0 or not ark or not ark.ui or not ark.ui.set_axis_layout then
        return false
    end
    local ok = ark.ui.set_axis_layout(container, M.row(opts))
    if ok and ark.ui.update_layout then
        ark.ui.update_layout(container)
    end
    return ok
end

--- Apply an `AxisLayout` column to a container node and recompute child coordinates.
function M.apply_column(container, opts)
    if not container or container == 0 or not ark or not ark.ui or not ark.ui.set_axis_layout then
        return false
    end
    local ok = ark.ui.set_axis_layout(container, M.column(opts))
    if ok and ark.ui.update_layout then
        ark.ui.update_layout(container)
    end
    return ok
end

--- Apply a Safe-Area-aware 9-point `AnchorLayout` to a container node.
function M.apply_anchor(container, opts)
    if not container or container == 0 or not ark or not ark.ui or not ark.ui.set_anchor_layout then
        return false
    end
    opts = type(opts) == "table" and opts or {}
    local cfg = {
        respect_safe_area = opts.respect_safe_area ~= false,
        padding = opts.padding or 8,
    }
    local ok = ark.ui.set_anchor_layout(container, cfg)
    if ok and ark.ui.update_layout then
        ark.ui.update_layout(container)
    end
    return ok
end

--- Pin a child node to one of the 9 anchor points inside an `AnchorLayout` container.
function M.pin_child(container, child, anchor, offset_x, offset_y)
    if not container or container == 0 or not child or child == 0 then
        return false
    end
    if not ark or not ark.ui or not ark.ui.set_anchor_layout_child then
        return false
    end
    local ok = ark.ui.set_anchor_layout_child(
        container, child, anchor or "center", tonumber(offset_x) or 0, tonumber(offset_y) or 0
    )
    if ok and ark.ui.update_layout then
        ark.ui.update_layout(container)
    end
    return ok
end

--- Resolve a semantic `ark.node-ids` anchor (e.g. `"ark:main-menu/bottom-actions"`) with fallback.
function M.find_slot(node_id, root, fallback)
    if type(node_id) == "string" and node_id ~= "" and ark and ark.ui and ark.ui.get_by_id then
        local h = ark.ui.get_by_id(node_id, root)
        if h and h ~= 0 and (not ark.ui.is_valid or ark.ui.is_valid(h)) then
            return h
        end
    end
    return fallback or root or 0
end

return M
