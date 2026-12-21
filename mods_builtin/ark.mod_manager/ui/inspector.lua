-- =============================================================================
-- ArkModLoader Built-in Mod Manager — Live Cross-Scene Node Inspector HUD
-- =============================================================================

local common = require("ui.common")

local M = {}

function M.is_active()
    return common.state.inspector.active == true
end

function M.destroy()
    local ins = common.state.inspector
    if ins.close_btn_id ~= 0 then
        ark.ui.unregister_button(ins.close_btn_id)
        ins.close_btn_id = 0
    end
    if ins.drag_id ~= 0 then
        if ark.ui.unregister_drag_area then
            ark.ui.unregister_drag_area(ins.drag_id)
        elseif ark.ui.unregister_scroll_area then
            ark.ui.unregister_scroll_area(ins.drag_id)
        end
        ins.drag_id = 0
    end
    if ark.ui.destroy_persistent_overlay then
        pcall(ark.ui.destroy_persistent_overlay, "ark.node_inspector")
    end
    ins.active    = false
    ins.overlay   = 0
    ins.draw      = 0
    ins.hud_bg    = 0
    ins.hud_title = 0
    ins.hud_info  = 0
end

function M.start()
    M.destroy()
    if not (ark.ui.create_persistent_overlay and ark.ui.hit_test_node) then
        return false, common.tr("当前宿主未启用 Node Inspector 能力", "Node Inspector is unavailable on this host")
    end
    local overlay, oerr = ark.ui.create_persistent_overlay("ark.node_inspector", {
        z_order = 980,
        scenes  = "all",
    })
    if not overlay or overlay == 0 then
        return false, oerr or common.tr("无法创建 Inspector 持久层", "Failed to create Inspector overlay")
    end
    if ark.ui.set_node_id then
        ark.ui.set_node_id(overlay, "ark:inspector/overlay")
    end

    local vis_ox, vis_oy, vis_w, vis_h = ark.ui.get_visible_rect()
    vis_ox = vis_ox or 0.0
    vis_oy = vis_oy or 0.0
    vis_w  = (vis_w and vis_w > 100.0) and vis_w or 1280.0
    vis_h  = (vis_h and vis_h > 100.0) and vis_h or 720.0
    local safe_t, _, safe_l, safe_r = common.get_safe_area()
    local hud_w  = common.clamp(vis_w - safe_l - safe_r - 120.0, 420.0, 760.0)
    local hud_h  = 68.0
    local hud_cx = vis_ox + safe_l + (vis_w - safe_l - safe_r) * 0.5
    local hud_cy = vis_oy + vis_h - safe_t - hud_h * 0.5 - 10.0

    local draw = ark.ui.create_draw_node(overlay, 1)
    if draw ~= 0 and ark.ui.set_node_id then
        ark.ui.set_node_id(draw, "ark:inspector/highlight")
    end

    local hud_bg = ark.ui.create_draw_node(overlay, 10)
    if hud_bg ~= 0 then
        ark.ui.draw_solid_rect(hud_bg, hud_cx - hud_w * 0.5, hud_cy - hud_h * 0.5, hud_w, hud_h, 20, 16, 36, 224)
        ark.ui.draw_rect(hud_bg, hud_cx - hud_w * 0.5, hud_cy - hud_h * 0.5, hud_w, hud_h, 2.0, 96, 220, 255, 235)
        if ark.ui.set_node_id then ark.ui.set_node_id(hud_bg, "ark:inspector/hud") end
    end

    local title_lbl = common.create_label(
        overlay,
        common.tr("Node Inspector · 点击任意界面元素查看语义 ID 与包围盒",
                  "Node Inspector · Tap any UI element to inspect ID & bounds"),
        0.52, 12)
    if title_lbl ~= 0 then
        ark.ui.set_anchor(title_lbl, 0.0, 0.5)
        ark.ui.set_pos(title_lbl, hud_cx - hud_w * 0.5 + 16.0, hud_cy + 14.0)
        ark.ui.set_color(title_lbl, 110, 232, 255)
        if ark.ui.set_node_id then ark.ui.set_node_id(title_lbl, "ark:inspector/title") end
    end

    local info_lbl = common.create_label(
        overlay,
        common.tr("提示：点击屏幕不拦截界面切换，随时可点右侧「关闭」退出",
                  "Tip: taps pass through to UI; press Close on the right to exit"),
        0.46, 12)
    if info_lbl ~= 0 then
        ark.ui.set_anchor(info_lbl, 0.0, 0.5)
        ark.ui.set_pos(info_lbl, hud_cx - hud_w * 0.5 + 16.0, hud_cy - 14.0)
        common.set_rgb(info_lbl, common.COL_WHITE)
        if ark.ui.set_node_id then ark.ui.set_node_id(info_lbl, "ark:inspector/info") end
    end

    local close_w, close_h = 84.0, 38.0
    local close_x = hud_cx + hud_w * 0.5 - close_w * 0.5 - 12.0
    local close_bg = ark.ui.create_sprite(overlay, common.BTN_DANGER_SOLID_TEX, 14)
    if close_bg == 0 then
        close_bg = ark.ui.create_sprite(overlay, common.WHITE_TEX, 14)
    end
    local close_btn_id = 0
    if close_bg ~= 0 then
        ark.ui.set_anchor(close_bg, 0.5, 0.5)
        ark.ui.set_pos(close_bg, close_x, hud_cy)
        ark.ui.size_sprite(close_bg, close_w, close_h)
        if ark.ui.set_node_id then ark.ui.set_node_id(close_bg, "ark:inspector/close") end
        local close_lbl = common.create_label(overlay, common.tr("关闭", "Close"), 0.52, 16)
        if close_lbl ~= 0 then
            ark.ui.set_anchor(close_lbl, 0.5, 0.5)
            ark.ui.set_pos(close_lbl, close_x, hud_cy)
            common.set_rgb(close_lbl, common.COL_WHITE)
            if ark.ui.set_node_id then ark.ui.set_node_id(close_lbl, "ark:inspector/close-label") end
        end
        close_btn_id = ark.ui.register_button(close_bg, false, function()
            ark.ui.play_sfx(13)
            M.destroy()
        end)
    end

    local drag_id = 0
    if ark.ui.register_drag_rect then
        drag_id = ark.ui.register_drag_rect(0, vis_ox + vis_w * 0.5, vis_oy + vis_h * 0.5, vis_w, vis_h, false,
            function(phase, tx, ty)
                if not common.state.inspector.active then return false end
                if phase == 0 then
                    local hit = ark.ui.hit_test_node(tx, ty)
                    if draw ~= 0 and ark.ui.is_valid(draw) then
                        ark.ui.draw_clear(draw)
                        if hit and hit.width and hit.height and hit.width > 0.5 and hit.height > 0.5 then
                            local bx = (hit.cx or tx) - hit.width * 0.5
                            local by = (hit.cy or ty) - hit.height * 0.5
                            ark.ui.draw_solid_rect(draw, bx, by, hit.width, hit.height, 56, 224, 255, 42)
                            ark.ui.draw_rect(draw, bx, by, hit.width, hit.height, 2.5, 56, 224, 255, 255)
                        end
                    end
                    if hit then
                        local id_str = (hit.node_id and hit.node_id ~= "") and hit.node_id
                            or ((hit.name and hit.name ~= "") and ("name:" .. hit.name) or ("#" .. tostring(hit.handle)))
                        local head = string.format("ID: %s  [%s]", id_str, (hit.rtti and hit.rtti ~= "") and hit.rtti or "Node")
                        local detail = string.format("center=(%.1f, %.1f)  size=%.1fx%.1f  z=%d  depth=%d",
                            hit.cx or 0.0, hit.cy or 0.0, hit.width or 0.0, hit.height or 0.0,
                            hit.z_order or 0, hit.depth or 0)
                        if title_lbl ~= 0 and ark.ui.is_valid(title_lbl) then
                            common.fit_label_text(title_lbl, head, 0.52, hud_w - close_w - 36.0, 54)
                        end
                        if info_lbl ~= 0 and ark.ui.is_valid(info_lbl) then
                            common.fit_label_text(info_lbl, detail, 0.46, hud_w - close_w - 36.0, 62)
                        end
                    else
                        if title_lbl ~= 0 and ark.ui.is_valid(title_lbl) then
                            common.set_text(title_lbl, common.trf(
                                "未命中可见节点  tap=(%.1f, %.1f)",
                                "No visible node hit  tap=(%.1f, %.1f)", tx, ty))
                        end
                    end
                end
                return false
            end)
    end

    local ins = common.state.inspector
    ins.active       = true
    ins.overlay      = overlay
    ins.draw         = draw
    ins.hud_bg       = hud_bg
    ins.hud_title    = title_lbl
    ins.hud_info     = info_lbl
    ins.close_btn_id = close_btn_id
    ins.drag_id      = drag_id
    return true, nil
end

return M
