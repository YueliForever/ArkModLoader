-- 音符判定框显示示例 Mod（只读 HUD 覆盖层）
-- 通过 C++ 批量绘制接口（ark.game.draw_hitboxes）实时投影绘制活跃音符逻辑判定盒与地面轨道区。

-- 原生设置页注册（ark.settings）
ark.settings.add_category("hitbox_vis", "判定框", 45)
ark.settings.add_toggle("hitbox_vis.enabled", "hitbox_vis", "显示音符判定盒",
    "打歌时绘制 3D 投影的 Tap/Hold/Arc/ArcTap 判定盒", {"关闭", "开启"}, 1)
ark.settings.add_toggle("hitbox_vis.lanes", "hitbox_vis", "显示地面轨道区",
    "绘制 4K/6K 地面触控平面边界（z 范围 [-500, 500]）", {"关闭", "开启"}, 0)
ark.settings.add_slider("hitbox_vis.lookahead", "hitbox_vis", "提前预览窗口 (ms)",
    "在判定时间前预览短音符的范围（长条与蛇按起始时间显示）",
    0, 200, 120)

-- Per-Mod Private 2-Level Config UI (ark.mod_settings -> ModManager "配置")
local syncing_settings = false
if ark.mod_settings then
    ark.mod_settings.add_category("display", "显示开关", 10)
    ark.mod_settings.add_category("timing", "预览窗口", 20)
    ark.mod_settings.add_toggle("enabled", "display", "显示音符判定盒",
        "在打歌时绘制 3D 投影的 Tap/Hold/Arc/ArcTap 判定盒", {"关闭", "开启"},
        ark.settings.get_option("hitbox_vis.enabled") or 1)
    ark.mod_settings.add_toggle("lanes", "display", "显示地面轨道区",
        "绘制 4K/6K 地面触控平面边界 (z in [-500, 500])", {"关闭", "开启"},
        ark.settings.get_option("hitbox_vis.lanes") or 0)
    ark.mod_settings.add_slider("lookahead", "timing", "提前预览窗口 (ms)",
        "在判定时间前预览短音符的范围 (0 ~ 200ms)", 0, 200,
        ark.settings.get_float("hitbox_vis.lookahead") or 120)

    local function sync_option(native_id, mod_id, from_mod, opt)
        if syncing_settings then return end
        syncing_settings = true
        if from_mod then ark.settings.set_option(native_id, opt)
        else ark.mod_settings.set_option(mod_id, opt) end
        syncing_settings = false
    end
    local function sync_float(native_id, mod_id, from_mod, val)
        if syncing_settings then return end
        syncing_settings = true
        if from_mod then ark.settings.set_float(native_id, val)
        else ark.mod_settings.set_float(mod_id, val) end
        syncing_settings = false
    end

    ark.mod_settings.on_change("enabled", function(_, opt) sync_option("hitbox_vis.enabled", "enabled", true, opt) end)
    ark.mod_settings.on_change("lanes", function(_, opt) sync_option("hitbox_vis.lanes", "lanes", true, opt) end)
    ark.mod_settings.on_change("lookahead", function(_, _, val) sync_float("hitbox_vis.lookahead", "lookahead", true, val) end)
    ark.settings.on_change("hitbox_vis.enabled", function(_, opt) sync_option("hitbox_vis.enabled", "enabled", false, opt) end)
    ark.settings.on_change("hitbox_vis.lanes", function(_, opt) sync_option("hitbox_vis.lanes", "lanes", false, opt) end)
    ark.settings.on_change("hitbox_vis.lookahead", function(_, _, val) sync_float("hitbox_vis.lookahead", "lookahead", false, val) end)
end

local draw_node = 0
local scene_root = 0
local reported_frame = false
local reported_draw = false

local function attach_overlay()
    if scene_root == 0 or draw_node ~= 0 then return end
    local ui = ark.game.get_ui_layer()
    if not ark.ui.is_valid(ui) then return end
    draw_node = ark.ui.create_draw_node(ui, -12)
    ark.log(draw_node == 0 and "warn" or "debug",
        string.format("GameScene overlay: root=%d hud=%d draw=%d", scene_root, ui, draw_node))
end

ark.events.on_scene_enter(function(scene_name, root)
    if scene_name ~= "GameScene" then return end
    scene_root = root
    draw_node = 0
    reported_frame = false
    reported_draw = false
    attach_overlay()
end)

ark.events.on_scene_init(function(scene_name, root)
    if scene_name == "GameScene" and root == scene_root then attach_overlay() end
end)

ark.events.on_scene_exit(function(scene_name, root)
    if scene_name == "GameScene" and root == scene_root then
        scene_root = 0
        draw_node = 0
    end
end)

ark.events.on_frame(function(_dt)
    attach_overlay()
    if draw_node == 0 or not ark.ui.is_valid(draw_node) then return end
    if not reported_frame then
        reported_frame = true
        ark.log("debug", "Received GameScene frame")
    end
    if ark.settings.get_option("hitbox_vis.enabled") ~= 1 then
        ark.ui.draw_clear(draw_node)
        return
    end
    local lookahead = math.floor(ark.settings.get_float("hitbox_vis.lookahead") or 120)
    local show_lanes = (ark.settings.get_option("hitbox_vis.lanes") == 1)
    local drawn = ark.game.draw_hitboxes(draw_node, 100, lookahead, 1.5, show_lanes)
    if drawn > 0 and not reported_draw then
        reported_draw = true
        ark.log("debug", string.format("Submitted %d hitbox outlines", drawn))
    end
end)

ark.log("debug", "Hitbox overlay loaded")
