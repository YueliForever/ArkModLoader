-- =============================================================================
-- ArkModLoader Built-in Mod Manager — VIEW A: In-Panel Mod Detail View
-- =============================================================================

local common = require("ui.common")

local M = {}

function M.render(ctx, m)
    local state          = common.state
    local base           = ctx.base
    local bw             = ctx.bw
    local bh             = ctx.bh
    local vp_h           = ctx.vp_h
    local footer_y       = ctx.footer_y
    local footer_h       = ctx.footer_h
    local initial_scroll = ctx.initial_scroll

    local mod_id   = m.id
    local mod_name = common.display_mod_name(m)
    local disp_code, disp_lbl, _, state_tag, badge_col = common.classify_mod(m)
    local has_cfg = common.has_mod_config(m)

    local header_title = common.tr("Mod 详情  ·  ", "Mod Details  ·  ") .. mod_name
    local title_lbl = common.create_label(base, header_title, 0.76, 15)
    if title_lbl ~= 0 then
        ark.ui.set_anchor(title_lbl, 0.5, 0.5)
        ark.ui.set_pos(title_lbl, bw * 0.5, bh + 35.0)
        common.set_rgb(title_lbl, common.COL_WHITE)
        common.fit_label_text(title_lbl, header_title, 0.76, bw - 84.0, 34)
    end

    local sb_label = m.sandbox_enforced and common.tr("离线沙盒", "Offline Sandbox") or common.tr("标准模式", "Standard")
    local summary_text = string.format("[%s]  v%s  |  %s (%s)  |  %s",
        state_tag, m.version or "0.0.0", disp_lbl, disp_code, sb_label)
    local summary_lbl = common.create_label(base, summary_text, 0.62, 12)
    if summary_lbl ~= 0 then
        ark.ui.set_anchor(summary_lbl, 0.5, 0.5)
        ark.ui.set_pos(summary_lbl, bw * 0.5, bh - 34.0)
        common.set_rgb(summary_lbl, badge_col)
        common.fit_label_text(summary_lbl, summary_text, 0.62, bw - 64.0, 48)
    end

    local detail_hint = (state.status_text ~= "" and state.status_text)
        or common.tr("上下滑动浏览完整详情  |  点击下方按钮切换状态或管理此 Mod",
                     "Scroll for full details  |  Use footer buttons to manage this mod")
    local status_lbl = common.create_label(base, detail_hint, 0.54, 12)
    if status_lbl ~= 0 then
        ark.ui.set_anchor(status_lbl, 0.5, 0.5)
        ark.ui.set_pos(status_lbl, bw * 0.5, bh - 64.0)
        common.set_rgb(status_lbl, common.COL_INK_MUTED)
        common.fit_label_text(status_lbl, detail_hint, 0.54, bw - 64.0, 56)
        state.status_label = status_lbl
    end

    state.row_widgets = {}
    state.detail_scroll_items = {}

    local probe_lbl = common.create_label(base, "探针", 1.0, 1)
    if probe_lbl ~= 0 then
        ark.ui.set_visible(probe_lbl, false)
    end

    local content_left = 48.0
    local content_w    = bw - 96.0
    local cursor_y     = state.list_top - 22.0

    local function add_section_header(title, accent_col)
        if cursor_y < state.list_top - 26.0 then
            cursor_y = cursor_y - 8.0
            local sep = ark.ui.create_sprite(base, common.WHITE_TEX, 12)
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
        local bar = ark.ui.create_sprite(base, common.STATUS_GEM_TEX, 14)
        if bar ~= 0 then
            ark.ui.set_anchor(bar, 0.5, 0.5)
            ark.ui.size_sprite(bar, 5.0, 18.0)
            common.set_rgb(bar, accent_col or common.COL_BADGE_CORE)
            table.insert(state.detail_scroll_items, {
                node = bar, x = content_left - 8.0, base_y = cursor_y, half_h = 10.0,
            })
        end
        local h_lbl = common.create_label(base, title, 0.62, 16)
        if h_lbl ~= 0 then
            ark.ui.set_anchor(h_lbl, 0.0, 0.5)
            common.set_rgb(h_lbl, accent_col or common.COL_BADGE_CORE)
            table.insert(state.detail_scroll_items, {
                node = h_lbl, x = content_left + 4.0, base_y = cursor_y, half_h = 12.0,
            })
        end
        cursor_y = cursor_y - 26.0
    end

    local function add_wrapped_paragraph(text, scale, col, indent_x)
        if not text or text == "" then return end
        local sc        = scale or 0.55
        local ix        = indent_x or 0.0
        local max_w     = content_w - ix
        local line_step = math.floor(sc * 44.0 + 4.0)
        local lines     = common.wrap_text_lines(probe_lbl, text, sc, max_w, math.floor(max_w / 12.0))
        for _, ln in ipairs(lines) do
            if ln ~= "" then
                local l = common.create_label(base, ln, sc, 16)
                if l ~= 0 then
                    ark.ui.set_anchor(l, 0.0, 0.5)
                    common.set_rgb(l, col or common.COL_INK_PRIMARY)
                    table.insert(state.detail_scroll_items, {
                        node = l, x = content_left + ix, base_y = cursor_y, half_h = line_step * 0.45,
                    })
                end
            end
            cursor_y = cursor_y - line_step
        end
    end

    -- Section 1: Basic Metadata
    add_section_header(common.tr("基本信息", "Basic Info"), common.COL_BADGE_CORE)
    add_wrapped_paragraph(common.tr("名称：", "Name: ") .. mod_name, 0.58, common.COL_INK_PRIMARY, 4.0)
    add_wrapped_paragraph(common.tr("Mod ID：", "Mod ID: ") .. mod_id, 0.54, common.COL_INK_MUTED, 4.0)
    local runtime_kind = m.is_native
        and common.tr("原生 + Lua / 原生二进制", "Native + Lua / Binary")
        or common.tr("Lua 脚本", "Lua Script")
    if m.native_active then
        runtime_kind = runtime_kind .. common.tr("（原生库驻留）", " (Native Resident)")
    end
    add_wrapped_paragraph(common.package_status(m), 0.55, common.COL_INK_MUTED, 4.0)
    if m.source then
        add_wrapped_paragraph(
            common.tr("来源 ", "Source: ") .. m.source
                .. (m.integrity == "verified_at_install" and common.tr("（安装时已验签）", " (Signed & Verified)") or ""),
            0.52, common.COL_INK_MUTED, 4.0)
    end
    local api_str = (type(m.loader_api) == "string" and m.loader_api ~= "")
        and m.loader_api or common.tr("默认兼容 (v1)", "Default (v1)")
    add_wrapped_paragraph(common.trf(
        "版本：v%s   |   清单：v%s   |   API：%s   |   优先级：%s",
        "Version: v%s   |   Manifest: v%s   |   API: %s   |   Priority: %s",
        m.version or "0.0.0", tostring(m.manifest_version or 1),
        api_str, tostring(m.priority or 0)), 0.52, common.COL_INK_MUTED, 4.0)
    add_wrapped_paragraph(
        common.tr("运行形态：", "Runtime: ") .. runtime_kind
            .. common.tr("   |   配置项：", "   |   Config: ")
            .. (has_cfg and common.tr("支持（可点击下方配置）", "Available (tap Config below)") or common.tr("无", "None")),
        0.52, common.COL_INK_MUTED, 4.0)

    -- Section 2: Classification & Sandbox Policy
    add_section_header(common.tr("分类与沙盒策略", "Classification & Sandbox"), badge_col)
    local decl_code = (type(m.declared_type) == "string" and m.declared_type ~= "") and m.declared_type or disp_code
    local type_line = common.trf("功能分类：%s (%s)", "Category: %s (%s)", disp_lbl, disp_code)
    if decl_code ~= disp_code then
        type_line = type_line .. common.trf(
            "  ← 清单声明为 %s (%s)，因高危修改已自动升级",
            "  <- Declared %s (%s), escalated due to high-risk capabilities",
            common.type_label(decl_code), decl_code)
    end
    add_wrapped_paragraph(type_line, 0.54, common.COL_INK_PRIMARY, 4.0)
    local sb_line = m.sandbox_enforced
        and common.tr("沙盒策略：强制离线沙盒（禁止向官方服上传成绩与游玩记录）",
                      "Sandbox: Forced Offline (blocks score/play uploads to official server)")
        or common.tr("沙盒策略：标准模式（不干扰官方服游玩记录）",
                     "Sandbox: Standard Mode (does not interfere with official server)")
    if m.sandbox_declared ~= nil then
        sb_line = sb_line .. (m.sandbox_declared
            and common.tr("  [清单声明：沙盒]", "  [Manifest: Sandbox]")
            or common.tr("  [清单声明：标准]", "  [Manifest: Standard]"))
    end
    add_wrapped_paragraph(sb_line, 0.53, m.sandbox_enforced and common.COL_BADGE_WARN or common.COL_INK_MUTED, 4.0)
    add_wrapped_paragraph(
        common.tr("当前服务器：", "Server: ") .. (m.server_is_official
            and common.tr("官方服（严格零污染隔离）", "Official (Strict Zero-Pollution Isolation)")
            or common.tr("社区服 / 离线环境", "Community / Offline")),
        0.52, common.COL_INK_MUTED, 4.0)

    -- Section 3: Risk Warning
    if m.risk_warning or (type(m.risk_reason) == "string" and m.risk_reason ~= "") then
        add_section_header(common.tr("风险提醒", "Risk Warning"), common.COL_BADGE_WARN)
        local r_msg = (type(m.risk_reason) == "string" and m.risk_reason ~= "")
            and m.risk_reason
            or common.tr("该 Mod 声明了敏感分类或高危能力，请注意账号与数据安全。",
                         "This mod declares a sensitive category or high-risk capability. Protect your account and save data.")
        add_wrapped_paragraph(r_msg, 0.54, common.COL_BADGE_WARN, 4.0)
    end

    -- Section 4: Permissions & Consent
    local pending_perms = (type(m.pending_permissions) == "table") and m.pending_permissions or {}
    if #pending_perms > 0 or (tonumber(m.high_risk_capabilities or 0) > 0) then
        add_section_header(common.tr("高危权限与授权", "High-Risk Permissions"),
            (#pending_perms > 0) and common.COL_BADGE_WARN or common.COL_BADGE_ENABLED)
        if #pending_perms > 0 then
            add_wrapped_paragraph(
                common.tr("以下高危权限尚未授权，启用前需确认：",
                          "Pending high-risk permissions require confirmation before enabling:"),
                0.53, common.COL_BADGE_WARN, 4.0)
            for _, p in ipairs(pending_perms) do
                add_wrapped_paragraph("• " .. common.perm_description(p), 0.52, common.COL_INK_PRIMARY, 10.0)
            end
        else
            add_wrapped_paragraph(
                common.tr("已通过所有请求的高危权限授权检查。", "All requested high-risk permissions have been granted."),
                0.53, common.COL_BADGE_ENABLED, 4.0)
        end
    end

    -- Section 5: Errors / Quarantine / Restart Diagnostics
    if (type(m.last_error) == "string" and m.last_error ~= "") or m.quarantined or m.incompatible_api or m.requires_restart then
        add_section_header(common.tr("异常与诊断信息", "Diagnostics & Warnings"),
            (m.quarantined or m.incompatible_api) and common.COL_BADGE_ERROR or common.COL_BADGE_WARN)
        if m.requires_restart then
            add_wrapped_paragraph(
                common.tr("状态变更需要重启游戏进程后完全生效（原生模块在进程退出前保持隔离）。",
                          "State changes require restarting the game to take full effect (native modules remain isolated until exit)."),
                0.53, common.COL_BADGE_WARN, 4.0)
        end
        if type(m.last_error) == "string" and m.last_error ~= "" then
            add_wrapped_paragraph((m.blocked_stage or "") .. "  " .. m.last_error, 0.53, common.COL_BADGE_ERROR, 4.0)
        elseif m.quarantined then
            add_wrapped_paragraph(
                common.tr("该 Mod 因启动或运行崩溃已被安全隔离；可点击下方「重试」重新尝试加载。",
                          "This mod was quarantined after a startup or runtime crash. Tap 'Retry' below to try loading again."),
                0.53, common.COL_BADGE_ERROR, 4.0)
        end
    end

    -- Section 6: Protected Built-in Core / First-Party Extension Info
    if m.is_first_party_extension then
        add_section_header(common.tr("第一方独立扩展 (C-ABI v2.0)", "Official Extension (C-ABI v2.0)"), common.COL_BADGE_CORE)
        if common.has_mod_config(m) then
            add_wrapped_paragraph(
                common.tr("点击下方「配置」调整扩展设置。", "Tap 'Config' below to adjust extension settings."),
                0.53, common.COL_INK_MUTED, 4.0)
        end
        if type(m.capabilities) == "table" and #m.capabilities > 0 then
            add_wrapped_paragraph(
                common.tr("已激活能力：", "Active Capabilities: ") .. table.concat(m.capabilities, ", "),
                0.52, common.COL_INK_PRIMARY, 4.0)
        end
    elseif m.protected then
        add_section_header(common.tr("受保护核心与 IPC 调试", "Protected Core & IPC Debug"), common.COL_BADGE_CORE)
        add_wrapped_paragraph(
            common.tr("内置 Mod 管理核心在安全模式与热重载期间始终保持活跃，不可禁用或删除。",
                      "The built-in Mod Manager stays active during Safe Mode and hot reload and cannot be disabled or removed."),
            0.53, common.COL_INK_MUTED, 4.0)
        local pair = (ark.ipc and ark.ipc.pairing_info) and ark.ipc.pairing_info() or nil
        if pair and pair.running then
            add_wrapped_paragraph(common.trf(
                "IPC 本地端口：127.0.0.1:%d   |   开发模式：%s",
                "IPC Local Port: 127.0.0.1:%d   |   Dev Mode: %s",
                pair.port or 0,
                pair.developer_mode and common.tr("已开启", "ON") or common.tr("已关闭", "OFF")),
                0.53, common.COL_INK_PRIMARY, 4.0)
            if type(pair.token) == "string" and pair.token ~= "" then
                add_wrapped_paragraph(
                    common.tr("完整配对令牌：", "Pairing Token: ") .. pair.token,
                    0.51, common.COL_BADGE_CORE, 4.0)
            end
        else
            add_wrapped_paragraph(
                common.tr("IPC 调试服务当前未启动。", "IPC debug server is currently stopped."),
                0.52, common.COL_INK_MUTED, 4.0)
        end
    end

    if probe_lbl ~= 0 and ark.ui.is_valid(probe_lbl) then
        ark.ui.remove(probe_lbl)
    end

    local total_content_h = (state.list_top - cursor_y) + 12.0
    state.max_scroll = math.max(0.0, total_content_h - vp_h)
    state.scroll_offset = common.clamp(initial_scroll or 0.0, 0.0, state.max_scroll)

    if state.scroll_viewport ~= 0 then
        state.scroll_area_id = ark.ui.register_scroll_area(state.scroll_viewport, true, function(dy)
            if state.max_scroll <= 0.5 then return end
            local local_dy = dy / math.max(0.1, state.panel_scale)
            state.scroll_offset = common.clamp(state.scroll_offset + local_dy, 0.0, state.max_scroll)
            common.layout_detail_scroll_items()
        end)
    end
    common.layout_detail_scroll_items()

    -- Detail View Footer Action Bar
    local detail_actions = {}
    table.insert(detail_actions, {
        style = "footer_secondary",
        text  = common.tr("< 返回列表", "< Back"),
        font_scale = 0.60,
        on_click = function()
            local restore_s = state.saved_list_scroll or 0.0
            state.detail_mod_id      = nil
            state.pending_delete_id  = nil
            state.pending_consent_id = nil
            state.status_text        = ""
            local host_root_cur = state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root
            ctx.close_panel()
            ctx.open_panel(true, restore_s, host_root_cur)
        end,
    })

    if has_cfg then
        table.insert(detail_actions, {
            style = "footer_primary",
            text  = common.tr("配置", "Config"),
            font_scale = 0.62,
            on_click = function()
                state.pending_delete_id = nil
                state.pending_consent_id = nil
                ctx.open_mod_config_ui(m)
            end,
        })
    end

    if m.protected then
        local pair = ark.ipc and ark.ipc.pairing_info and ark.ipc.pairing_info()
        if pair and pair.running and pair.owner_mod_id == "ark.mod_manager" then
            table.insert(detail_actions, {
                style = "footer_secondary",
                text = common.tr("停止调试", "Stop Debug"),
                font_scale = 0.58,
                on_click = function()
                    ark.ipc.set_developer_mode(false)
                    ark.ipc.set_dev_mod_scope({})
                    state.status_text = ark.ipc.stop_server()
                        and common.tr("调试服务已停止", "IPC debug server stopped")
                        or common.tr("无法停止调试服务", "Failed to stop IPC debug server")
                    ctx.rebuild_panel(true)
                end,
            })
        end
        table.insert(detail_actions, {
            style = "footer_secondary",
            text  = common.tr("关闭", "Close"),
            font_scale = 0.62,
            on_click = ctx.close_panel,
        })
    else
        if not m.is_native and not m.is_first_party_extension and ark.ipc and ark.ipc.start_server then
            table.insert(detail_actions, {
                style = "footer_secondary",
                text = common.tr("开始调试", "Debug"),
                font_scale = 0.58,
                on_click = function()
                    local started, port = ark.ipc.start_server(24680)
                    if started then
                        ark.ipc.set_dev_mod_scope(mod_id)
                        ark.ipc.rotate_token()
                        ark.ipc.set_developer_mode(true)
                        state.status_text = common.trf(
                            "调试已开启 · 端口 %d · 到管理器详情查看配对令牌",
                            "Debugging enabled · Port %d · View pairing token in Manager details", port)
                    else
                        state.status_text = common.tr("无法开启调试：", "Failed to start debugging: ") .. tostring(port)
                    end
                    ctx.rebuild_panel(true)
                end,
            })
        end
        local toggle_txt, tog_style, tog_font, on_toggle = ctx.build_toggle_spec(m)
        local footer_tog_style = (tog_style == "primary") and "footer_primary"
            or ((tog_style == "secondary") and "footer_secondary" or tog_style)
        table.insert(detail_actions, {
            style = footer_tog_style,
            text  = toggle_txt,
            font_scale = math.min(0.62, tog_font + 0.04),
            on_click = on_toggle,
        })

        if not m.enabled and not m.loaded and not m.requires_restart then
            local armed = state.pending_delete_id == "data:" .. mod_id
            table.insert(detail_actions, {
                style = armed and "danger_solid" or "danger",
                text = armed and common.tr("确认清空", "Confirm Clear") or common.tr("清空数据", "Clear Data"),
                font_scale = 0.52,
                on_click = function()
                    if armed then
                        state.pending_delete_id = nil
                        local ok, why = ark.manager.clear_mod_data(mod_id)
                        state.status_text = ok
                            and common.tr("已清空存储和用户文件，保留设置", "Cleared storage & user files (settings kept)")
                            or why
                    else
                        state.pending_delete_id = "data:" .. mod_id
                        state.status_text = common.trf(
                            "再次点击将永久清空 %s 的存储和用户文件，保留设置",
                            "Tap again to permanently clear %s storage & files (settings kept)", mod_name)
                    end
                    ctx.rebuild_panel(true)
                end,
            })
        end
        local confirming = (state.pending_delete_id == mod_id)
        table.insert(detail_actions, {
            style = confirming and "danger_solid" or "danger",
            text  = confirming and common.tr("确认删除", "Confirm Delete") or common.tr("删除 Mod", "Uninstall"),
            font_scale = confirming and 0.54 or 0.58,
            on_click = function()
                if state.pending_delete_id ~= mod_id then
                    state.pending_delete_id = mod_id
                    state.status_text = common.trf(
                        "再次点击「确认删除」以永久移除 %s",
                        "Tap 'Confirm Delete' again to permanently remove %s", mod_name)
                    ctx.rebuild_panel(true)
                    return
                end
                state.pending_delete_id = nil
                local ok, err = ark.manager.delete_mod(mod_id)
                if ok then
                    local restore_s = state.saved_list_scroll or 0.0
                    state.detail_mod_id = nil
                    local msg = common.trf("已卸载并保留用户数据 %s", "Uninstalled %s (user data kept)", mod_name)
                    state.status_text   = msg
                    common.update_entry_badge()
                    local host_root_cur = state.panel_host_root ~= 0 and state.panel_host_root or state.scene_root
                    ctx.close_panel()
                    state.status_text = msg
                    ctx.open_panel(true, restore_s, host_root_cur)
                else
                    state.status_text = common.tr("删除失败: ", "Uninstall failed: ")
                        .. (err or common.tr("未知错误", "Unknown error"))
                    common.update_entry_badge()
                    ctx.rebuild_panel(true)
                end
            end,
        })
    end

    local n_act   = #detail_actions
    local act_w   = (n_act <= 2) and 250.0 or ((n_act == 3) and 216.0 or 168.0)
    local gap     = (n_act <= 2) and 36.0 or ((n_act == 3) and 24.0 or 14.0)
    act_w = math.min(act_w, (bw - (n_act - 1) * gap - 24.0) / n_act)
    local total_w = n_act * act_w + (n_act - 1) * gap
    local start_x = (bw - total_w) * 0.5 + act_w * 0.5
    for idx, act in ipairs(detail_actions) do
        common.create_panel_button({
            parent = base,
            x = start_x + (idx - 1) * (act_w + gap),
            y = footer_y, w = act_w, h = footer_h, z = 25,
            style = act.style,
            text = act.text,
            font_scale = act.font_scale,
            on_click = act.on_click,
        })
    end
end

return M
