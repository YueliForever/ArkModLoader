-- =============================================================================
-- ArkModLoader Built-in Mod Manager — 120Hz Frame Budget & Texture VRAM HUD
-- =============================================================================

local common = require("ui.common")

local M = {}

local FRAME_BUDGET_120HZ_MS = 8.33
local MOD_WARN_MS           = 2.00
local REFRESH_INTERVAL_SEC  = 0.25

function M.is_active()
    return common.state.perf_monitor.active == true
end

local function fmt_mb(bytes)
    return string.format("%.2f", (tonumber(bytes) or 0) / (1024.0 * 1024.0))
end

function M.refresh()
    local pm = common.state.perf_monitor
    if not pm.active then return end

    local metrics = (ark.manager and ark.manager.mod_metrics) and ark.manager.mod_metrics() or {}
    local total_frame_ms = 0.0
    local total_overruns = 0
    local worst_mod = nil
    local worst_ms  = -1.0

    for _, m in ipairs(metrics) do
        local last_ms = tonumber(m.last_frame_time_ms) or 0.0
        local avg_ms  = tonumber(m.avg_frame_time_ms) or 0.0
        local over    = tonumber(m.frame_budget_overruns) or 0
        total_frame_ms = total_frame_ms + last_ms
        total_overruns = total_overruns + over
        local score = math.max(last_ms, avg_ms)
        if score > worst_ms or (worst_mod == nil and (m.frame_callback_count or 0) > 0) then
            worst_ms = score
            worst_mod = m
        end
    end

    local vm_bytes = (ark.manager and ark.manager.vm_memory_bytes) and (tonumber(ark.manager.vm_memory_bytes()) or 0) or 0
    local vm_kb = vm_bytes / 1024.0
    local diag = nil
    if ark.registry and ark.registry.diagnostics_snapshot then
        local ok_d, snap = pcall(ark.registry.diagnostics_snapshot)
        if ok_d and type(snap) == "table" then diag = snap end
    end
    local needs_restart = diag and diag.host and diag.host.requires_restart == true
    local throttled_ev = diag and diag.resource_budget and (tonumber(diag.resource_budget.total_throttled_events) or 0) or 0
    local pending_mt = diag and diag.async and diag.async.main_thread and (tonumber(diag.async.main_thread.pending) or 0) or 0
    local tex   = (ark.ui and ark.ui.get_texture_stats) and ark.ui.get_texture_stats() or nil
    local tex_bytes  = tex and (tonumber(tex.total_bytes) or 0) or 0
    local tex_budget = tex and (tonumber(tex.budget_bytes) or (64 * 1024 * 1024)) or (64 * 1024 * 1024)
    local tex_count  = tex and (tonumber(tex.texture_count) or 0) or 0
    local atlas_cnt  = tex and (tonumber(tex.atlas_count) or 0) or 0
    local active_cnt = tex and (tonumber(tex.active_ref_textures) or 0) or 0
    local gc_runs    = tex and (tonumber(tex.gc_runs) or 0) or 0

    local has_warn = (total_frame_ms > FRAME_BUDGET_120HZ_MS)
        or (worst_mod ~= nil and ((tonumber(worst_mod.last_frame_time_ms) or 0.0) > MOD_WARN_MS
            or (tonumber(worst_mod.frame_budget_overruns) or 0) > 0))

    -- Draw 120Hz frame budget progress bar
    if pm.bar_draw ~= 0 and ark.ui.is_valid(pm.bar_draw) then
        ark.ui.draw_clear(pm.bar_draw)
        local bx, by, bw, bh = pm.bar_x, pm.bar_y, pm.bar_w, pm.bar_h
        ark.ui.draw_solid_rect(pm.bar_draw, bx, by, bw, bh, 38, 34, 58, 220)
        local ratio = common.clamp(total_frame_ms / FRAME_BUDGET_120HZ_MS, 0.0, 1.0)
        local fw = math.max(ratio > 0.001 and 3.0 or 0.0, bw * ratio)
        local r, g, b = 72, 228, 152
        if has_warn or total_frame_ms >= 5.0 then
            r, g, b = 255, 92, 114
        elseif total_frame_ms >= MOD_WARN_MS then
            r, g, b = 255, 192, 72
        end
        if fw > 0.5 then
            ark.ui.draw_solid_rect(pm.bar_draw, bx, by, fw, bh, r, g, b, 240)
        end
        -- 2.0 ms single-mod alert marker on the 8.33 ms bar
        local warn_x = bx + bw * (MOD_WARN_MS / FRAME_BUDGET_120HZ_MS)
        ark.ui.draw_line(pm.bar_draw, warn_x, by - 1.5, warn_x, by + bh + 1.5, 1.5, 255, 224, 110, 230)
    end

    if pm.lbl_frame ~= 0 and ark.ui.is_valid(pm.lbl_frame) then
        local line1 = common.trf(
            "120Hz 帧预算: %.2f / %.2f ms  |  超 2ms 告警: %d  |  Lua VM: %.0f KB",
            "120Hz Budget: %.2f / %.2f ms  |  >2ms Alerts: %d  |  Lua VM: %.0f KB",
            total_frame_ms, FRAME_BUDGET_120HZ_MS, total_overruns, vm_kb)
        common.fit_label_text(pm.lbl_frame, line1, 0.46, pm.text_max_w, 66)
        if has_warn then
            ark.ui.set_color(pm.lbl_frame, 255, 128, 140)
        else
            ark.ui.set_color(pm.lbl_frame, 132, 242, 196)
        end
    end

    if pm.lbl_hot ~= 0 and ark.ui.is_valid(pm.lbl_hot) then
        local line2
        if worst_mod then
            local w_last = tonumber(worst_mod.last_frame_time_ms) or 0.0
            local w_avg  = tonumber(worst_mod.avg_frame_time_ms) or 0.0
            local w_max  = (tonumber(worst_mod.max_frame_time_us) or 0) / 1000.0
            local w_over = tonumber(worst_mod.frame_budget_overruns) or 0
            local tag    = (w_last > MOD_WARN_MS or w_over > 0) and common.tr("[超预算!] ", "[OVER!] ") or ""
            line2 = common.trf(
                "%s热点 Mod: %s  last=%.2fms avg=%.2fms max=%.2fms (超限 %d)",
                "%sHot Mod: %s  last=%.2fms avg=%.2fms max=%.2fms (over %d)",
                tag, tostring(worst_mod.mod_id or "?"), w_last, w_avg, w_max, w_over)
        else
            line2 = common.tr(
                "热点 Mod: 暂无活跃帧回调（全部在 2.0ms 安全预算内）",
                "Hot Mod: No active frame callbacks (all within 2.0ms budget)")
        end
        common.fit_label_text(pm.lbl_hot, line2, 0.44, pm.text_max_w, 68)
        if has_warn then
            ark.ui.set_color(pm.lbl_hot, 255, 152, 156)
        else
            common.set_rgb(pm.lbl_hot, common.COL_WHITE)
        end
    end

    if pm.lbl_vram ~= 0 and ark.ui.is_valid(pm.lbl_vram) then
        local extra = ""
        if needs_restart then extra = extra .. common.tr(" | 需重启", " | Restart") end
        if throttled_ev > 0 then extra = extra .. common.trf(" | 限流 %d", " | Throttled %d", throttled_ev) end
        if pending_mt > 0 then extra = extra .. common.trf(" | 队列 %d", " | Queue %d", pending_mt) end
        local line3 = common.trf(
            "纹理显存: %s / %s MB  |  纹理 %d (图集 %d · 活跃 %d)  |  GC %d 次%s",
            "Tex VRAM: %s / %s MB  |  Tex %d (Atlas %d · Active %d)  |  GC %d%s",
            fmt_mb(tex_bytes), fmt_mb(tex_budget), tex_count, atlas_cnt, active_cnt, gc_runs, extra)
        common.fit_label_text(pm.lbl_vram, line3, 0.44, pm.text_max_w, 68)
        if needs_restart or throttled_ev > 0 or (tex_budget > 0 and tex_bytes >= tex_budget * 0.85) then
            ark.ui.set_color(pm.lbl_vram, 255, 196, 98)
        else
            ark.ui.set_color(pm.lbl_vram, 178, 224, 255)
        end
    end
end

function M.tick(dt)
    local pm = common.state.perf_monitor
    if not pm.active then return end
    pm.accum_dt = (pm.accum_dt or 0.0) + (tonumber(dt) or 0.016)
    if pm.accum_dt >= REFRESH_INTERVAL_SEC then
        pm.accum_dt = 0.0
        M.refresh()
    end
end

function M.destroy()
    local pm = common.state.perf_monitor
    if pm.gc_btn_id ~= 0 then
        ark.ui.unregister_button(pm.gc_btn_id)
        pm.gc_btn_id = 0
    end
    if pm.close_btn_id ~= 0 then
        ark.ui.unregister_button(pm.close_btn_id)
        pm.close_btn_id = 0
    end
    if ark.ui.destroy_persistent_overlay then
        pcall(ark.ui.destroy_persistent_overlay, "ark.perf_monitor")
    end
    pm.active    = false
    pm.accum_dt  = 0.0
    pm.overlay   = 0
    pm.hud_bg    = 0
    pm.bar_draw  = 0
    pm.lbl_title = 0
    pm.lbl_frame = 0
    pm.lbl_hot   = 0
    pm.lbl_vram  = 0
end

function M.start()
    M.destroy()
    if not ark.ui.create_persistent_overlay then
        return false, common.tr("当前宿主未启用持久浮窗能力", "Persistent overlay is unavailable on this host")
    end
    local overlay, oerr = ark.ui.create_persistent_overlay("ark.perf_monitor", {
        z_order = 985,
        scenes  = "all",
    })
    if not overlay or overlay == 0 then
        return false, oerr or common.tr("无法创建性能监控持久层", "Failed to create Performance Monitor overlay")
    end
    if ark.ui.set_node_id then
        ark.ui.set_node_id(overlay, "ark:perf-monitor/overlay")
    end

    local vis_ox, vis_oy, vis_w, vis_h = ark.ui.get_visible_rect()
    vis_ox = vis_ox or 0.0
    vis_oy = vis_oy or 0.0
    vis_w  = (vis_w and vis_w > 100.0) and vis_w or 1280.0
    vis_h  = (vis_h and vis_h > 100.0) and vis_h or 720.0
    local safe_t, _, safe_l, safe_r = common.get_safe_area()

    local hud_w  = common.clamp(vis_w - safe_l - safe_r - 140.0, 500.0, 740.0)
    local hud_h  = 112.0
    local hud_cx = vis_ox + vis_w - safe_r - hud_w * 0.5 - 14.0
    local hud_cy = vis_oy + vis_h - safe_t - hud_h * 0.5 - 12.0
    local left_x = hud_cx - hud_w * 0.5 + 14.0
    local btn_col_w = 96.0
    local text_max_w = hud_w - btn_col_w - 36.0

    local hud_bg = ark.ui.create_draw_node(overlay, 10)
    if hud_bg ~= 0 then
        ark.ui.draw_solid_rect(hud_bg, hud_cx - hud_w * 0.5, hud_cy - hud_h * 0.5, hud_w, hud_h, 16, 15, 30, 228)
        ark.ui.draw_rect(hud_bg, hud_cx - hud_w * 0.5, hud_cy - hud_h * 0.5, hud_w, hud_h, 2.0, 148, 122, 255, 235)
        if ark.ui.set_node_id then ark.ui.set_node_id(hud_bg, "ark:perf-monitor/hud") end
    end

    local lbl_title = common.create_label(
        overlay,
        common.tr("性能与显存监控 · 120Hz (8.33ms / 单 Mod 2.0ms 警戒)",
                  "Perf & VRAM Monitor · 120Hz (8.33ms / 2.0ms per-mod alert)"),
        0.48, 12)
    if lbl_title ~= 0 then
        ark.ui.set_anchor(lbl_title, 0.0, 0.5)
        ark.ui.set_pos(lbl_title, left_x, hud_cy + 40.0)
        ark.ui.set_color(lbl_title, 198, 180, 255)
        if ark.ui.set_node_id then ark.ui.set_node_id(lbl_title, "ark:perf-monitor/title") end
    end

    local bar_draw = ark.ui.create_draw_node(overlay, 11)
    local bar_x = left_x
    local bar_y = hud_cy + 20.0
    local bar_w = text_max_w
    local bar_h = 8.0

    local lbl_frame = common.create_label(overlay, "", 0.46, 12)
    if lbl_frame ~= 0 then
        ark.ui.set_anchor(lbl_frame, 0.0, 0.5)
        ark.ui.set_pos(lbl_frame, left_x, hud_cy + 4.0)
        if ark.ui.set_node_id then ark.ui.set_node_id(lbl_frame, "ark:perf-monitor/frame") end
    end

    local lbl_hot = common.create_label(overlay, "", 0.44, 12)
    if lbl_hot ~= 0 then
        ark.ui.set_anchor(lbl_hot, 0.0, 0.5)
        ark.ui.set_pos(lbl_hot, left_x, hud_cy - 18.0)
        if ark.ui.set_node_id then ark.ui.set_node_id(lbl_hot, "ark:perf-monitor/hotspot") end
    end

    local lbl_vram = common.create_label(overlay, "", 0.44, 12)
    if lbl_vram ~= 0 then
        ark.ui.set_anchor(lbl_vram, 0.0, 0.5)
        ark.ui.set_pos(lbl_vram, left_x, hud_cy - 39.0)
        if ark.ui.set_node_id then ark.ui.set_node_id(lbl_vram, "ark:perf-monitor/vram") end
    end

    local btn_x = hud_cx + hud_w * 0.5 - btn_col_w * 0.5 - 10.0
    local btn_w, btn_h = 88.0, 36.0

    local gc_btn_id = 0
    local gc_bg = ark.ui.create_sprite(overlay, common.BTN_PRIMARY_TEX, 14)
    if gc_bg == 0 then gc_bg = ark.ui.create_sprite(overlay, common.WHITE_TEX, 14) end
    if gc_bg ~= 0 then
        ark.ui.set_anchor(gc_bg, 0.5, 0.5)
        ark.ui.set_pos(gc_bg, btn_x, hud_cy + 22.0)
        ark.ui.size_sprite(gc_bg, btn_w, btn_h)
        if ark.ui.set_node_id then ark.ui.set_node_id(gc_bg, "ark:perf-monitor/purge-tex") end
        local gc_lbl = common.create_label(overlay, common.tr("清理纹理", "Purge Tex"), 0.46, 16)
        if gc_lbl ~= 0 then
            ark.ui.set_anchor(gc_lbl, 0.5, 0.5)
            ark.ui.set_pos(gc_lbl, btn_x, hud_cy + 22.0)
            common.set_rgb(gc_lbl, common.COL_WHITE)
        end
        gc_btn_id = ark.ui.register_button(gc_bg, false, function()
            ark.ui.play_sfx(13)
            if ark.ui.purge_unused_textures then pcall(ark.ui.purge_unused_textures) end
            if ark.scenes and ark.scenes.purge_caches then pcall(ark.scenes.purge_caches) end
            M.refresh()
        end)
    end

    local close_btn_id = 0
    local close_bg = ark.ui.create_sprite(overlay, common.BTN_DANGER_SOLID_TEX, 14)
    if close_bg == 0 then close_bg = ark.ui.create_sprite(overlay, common.WHITE_TEX, 14) end
    if close_bg ~= 0 then
        ark.ui.set_anchor(close_bg, 0.5, 0.5)
        ark.ui.set_pos(close_bg, btn_x, hud_cy - 22.0)
        ark.ui.size_sprite(close_bg, btn_w, btn_h)
        if ark.ui.set_node_id then ark.ui.set_node_id(close_bg, "ark:perf-monitor/close") end
        local close_lbl = common.create_label(overlay, common.tr("关闭", "Close"), 0.48, 16)
        if close_lbl ~= 0 then
            ark.ui.set_anchor(close_lbl, 0.5, 0.5)
            ark.ui.set_pos(close_lbl, btn_x, hud_cy - 22.0)
            common.set_rgb(close_lbl, common.COL_WHITE)
        end
        close_btn_id = ark.ui.register_button(close_bg, false, function()
            ark.ui.play_sfx(13)
            M.destroy()
        end)
    end

    local pm = common.state.perf_monitor
    pm.active       = true
    pm.accum_dt     = 0.0
    pm.overlay      = overlay
    pm.hud_bg       = hud_bg
    pm.bar_draw     = bar_draw
    pm.bar_x        = bar_x
    pm.bar_y        = bar_y
    pm.bar_w        = bar_w
    pm.bar_h        = bar_h
    pm.text_max_w   = text_max_w
    pm.lbl_title    = lbl_title
    pm.lbl_frame    = lbl_frame
    pm.lbl_hot      = lbl_hot
    pm.lbl_vram     = lbl_vram
    pm.gc_btn_id    = gc_btn_id
    pm.close_btn_id = close_btn_id

    if not pm.frame_hooked and ark.events and ark.events.on_frame then
        pm.frame_hooked = true
        ark.events.on_frame(function(dt)
            if common.state.perf_monitor.active then
                M.tick(dt)
            end
        end)
    end

    M.refresh()
    return true, nil
end

return M
