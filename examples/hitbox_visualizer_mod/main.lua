-- 音符判定框显示示例 Mod（v2.x 范式：声明式配置 + ark_stdlib + ark.ui.fields + Event v2 预过滤）
-- 通过 C++ 批量绘制接口（ark.game.draw_hitboxes）实时投影绘制活跃音符逻辑判定盒与地面轨道区。

local ok_ev, std_ev = pcall(require, "ark_stdlib.event_helpers")
local ok_tk, theme_kit = pcall(require, "ark_stdlib.theme_kit")

-- Unified Per-Mod Settings (backed by declarative mod.json `settings`)
if ark.settings then
    ark.settings.add_category("display", "显示开关", 10)
    ark.settings.add_category("timing", "预览窗口", 20)
    ark.settings.add_toggle("enabled", "display", "显示音符判定盒",
        "在打歌时绘制 3D 投影的 Tap/Hold/Arc/ArcTap 判定盒", {"关闭", "开启"}, 1)
    ark.settings.add_toggle("lanes", "display", "显示地面轨道区",
        "绘制 4K/6K 地面触控平面边界 (z in [-500, 500])", {"关闭", "开启"}, 0)
    ark.settings.add_slider("lookahead", "timing", "提前预览窗口 (ms)",
        "在判定时间前预览短音符的范围 (0 ~ 200ms)", 0, 200, 120)
end

local active_root = 0
local fallback_state = {}

local function get_overlay_state(root)
    if ok_tk and theme_kit.scene_state then
        return theme_kit.scene_state(root, "hitbox_vis")
    end
    return fallback_state
end

local function attach_overlay()
    if active_root == 0 then return nil end
    local st = get_overlay_state(active_root)
    if st.draw_node and st.draw_node ~= 0 then return st end
    local ui = ark.game.get_ui_layer()
    if not ark.ui.is_valid(ui) then return st end
    st.draw_node = ark.ui.create_draw_node(ui, -12)
    ark.log(st.draw_node == 0 and "warn" or "debug",
        string.format("GameScene overlay: root=%d hud=%d draw=%d", active_root, ui, st.draw_node))
    return st
end

local function on_game_enter(_, root)
    active_root = root
    local st = get_overlay_state(root)
    st.draw_node = 0
    st.reported_frame = false
    st.reported_draw = false
    attach_overlay()
end

local function on_game_init(_, root)
    if root == active_root then attach_overlay() end
end

local function on_game_exit(_, root)
    if root == active_root then
        local st = get_overlay_state(root)
        st.draw_node = 0
        if ok_tk and theme_kit.clear_scene_state then theme_kit.clear_scene_state(root) end
        active_root = 0
    end
end

local function on_frame(_dt)
    local st = attach_overlay()
    if not st or not st.draw_node or st.draw_node == 0 or not ark.ui.is_valid(st.draw_node) then return end
    if not st.reported_frame then
        st.reported_frame = true
        ark.log("debug", "Received GameScene frame")
    end
    if ark.settings.get_option("enabled") ~= 1 then
        ark.ui.draw_clear(st.draw_node)
        return
    end
    local lookahead = math.floor(ark.settings.get_float("lookahead") or 120)
    local show_lanes = (ark.settings.get_option("lanes") == 1)
    local drawn = ark.game.draw_hitboxes(st.draw_node, 100, lookahead, 1.5, show_lanes)
    if drawn > 0 and not st.reported_draw then
        st.reported_draw = true
        ark.log("debug", string.format("Submitted %d hitbox outlines", drawn))
    end
end

if ok_ev and std_ev.on_scene then
    std_ev.on_scene("GameScene", {
        on_enter = on_game_enter,
        on_init = on_game_init,
        on_exit = on_game_exit,
    }, { priority = 40 })
    std_ev.on_game_frame(on_frame, { priority = 40 })
else
    ark.events.on_scene_enter(function(name, root) if name == "GameScene" then on_game_enter(name, root) end end)
    ark.events.on_scene_init(function(name, root) if name == "GameScene" then on_game_init(name, root) end end)
    ark.events.on_scene_exit(function(name, root) if name == "GameScene" then on_game_exit(name, root) end end)
    ark.events.on_frame(on_frame)
end

ark.log("debug", "Hitbox overlay v2 loaded")
