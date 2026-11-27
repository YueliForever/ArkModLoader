-- Extended Chart Rules Mod (migrated from PatchedGame .so hunks #5, #6, #9, #12).
-- Enables AFF `scenecontrol(...)`, `camera(...)`, green/color-3+ arcs with mirror-safe
-- color preservation, and optional per-chart extended arc rules (`[LogicChart+0x110] = 1`)
-- cleanly in Offline Sandbox without modifying libcocos2dcpp.so on disk.

local chart = ark.chart_pipeline
if not chart or not chart.set_extended_chart_rules then
    ark.log("warn", "扩展谱面规则需要 ark.chart_pipeline.set_extended_chart_rules")
    return
end

local category = "features"
local k_sc    = "ark.extended_chart_rules.all_scenecontrol"
local k_cam   = "ark.extended_chart_rules.all_camera"
local k_col   = "ark.extended_chart_rules.extended_arc_colors"
local k_rules = "ark.extended_chart_rules.extended_arc_rules"

local function read_opt(key, fallback)
    if ark.settings and ark.settings.get_option then
        local v = ark.settings.get_option(key)
        if v ~= nil then return v ~= 0 end
    end
    return fallback
end

local function apply_rules()
    local cfg = {
        all_scenecontrol    = read_opt(k_sc, true),
        all_camera          = read_opt(k_cam, true),
        extended_arc_colors = read_opt(k_col, true),
        extended_arc_rules  = read_opt(k_rules, false),
    }
    if not chart.set_extended_chart_rules(cfg) then
        ark.log("warn", "当前版本的谱面补丁不可用")
        return
    end
    if chart.set_extended_ast_mode then
        chart.set_extended_ast_mode(cfg.all_camera)
    end
end

if ark.settings then
    ark.settings.add_category(category, "功能", 20)
    ark.settings.add_toggle(k_sc, category, "全谱 SceneControl",
        "允许任意谱面执行全部 AFF scenecontrol 类型", {"关闭", "打开"}, 1)
    ark.settings.add_toggle(k_cam, category, "全谱 Camera 运镜",
        "允许任意谱面解析并执行 AFF camera 事件", {"关闭", "打开"}, 1)
    ark.settings.add_toggle(k_col, category, "绿蛇/多色 Arc 与镜像保护",
        "保留颜色 2+ 蛇色且镜像模式不翻转多色 Arc", {"关闭", "打开"}, 1)
    ark.settings.add_toggle(k_rules, category, "全局扩展天键/反转规则",
        "强制置位 LogicChart+0x110（启用 bg_darken/反转相机 Z，关闭天键 Y 钳位）", {"关闭", "打开"}, 0)
    if ark.settings.enable_native_page_injection then
        ark.settings.enable_native_page_injection(true)
    end
end

if ark.mod_settings then
    local syncing = false
    ark.mod_settings.add_category("rules", "扩展谱面规则", 10)
    local items = {
        {local_k = "all_scenecontrol",    global_k = k_sc,    title = "全谱 SceneControl",      desc = "开放全部 scenecontrol 类型", def = 1},
        {local_k = "all_camera",          global_k = k_cam,   title = "全谱 Camera 运镜",       desc = "开放全部 AFF camera 事件",   def = 1},
        {local_k = "extended_arc_colors", global_k = k_col,   title = "绿蛇/多色 Arc 镜像保护", desc = "保留颜色 2+ 蛇色",           def = 1},
        {local_k = "extended_arc_rules",  global_k = k_rules, title = "扩展天键/反转规则",      desc = "置位 LogicChart+0x110",      def = 0},
    }
    for _, item in ipairs(items) do
        local cur = (ark.settings and ark.settings.get_option(item.global_k)) or item.def
        ark.mod_settings.add_toggle(item.local_k, "rules", item.title, item.desc, {"关闭", "打开"}, cur)
        ark.mod_settings.on_change(item.local_k, function(_, opt)
            if syncing then return end
            syncing = true
            if ark.settings then ark.settings.set_option(item.global_k, opt) end
            syncing = false
            apply_rules()
        end)
        if ark.settings then
            ark.settings.on_change(item.global_k, function(_, opt)
                if syncing then return end
                syncing = true
                ark.mod_settings.set_option(item.local_k, opt)
                syncing = false
                apply_rules()
            end)
        end
    end
elseif ark.settings then
    for _, k in ipairs({k_sc, k_cam, k_col, k_rules}) do
        ark.settings.on_change(k, function() apply_rules() end)
    end
end

apply_rules()
ark.log("info", "扩展谱面规则已注册")
