-- Pillar 1 Demo Mod: Custom Gauge Overlay beside HPBar + Settings Toggle + FX API
-- Runs identically on Android (non-root) and iOS (non-jailbreak) via managed CocosBridge handles!

ark.settings.add_category("mods", "Mods", 90)
ark.settings.add_toggle(
    "custom_gauge.enabled",
    "mods",
    "Custom Resonance Gauge",
    "Show an animated custom gauge beside the HP bar computed from Pure/Far/Combo",
    {"Off", "On"},
    1
)

local active_bar = 0
local flash_overlay = 0
local gauge_value = 0.0

ark.events.on_scene_enter(function(scene_name, root)
    if scene_name == "MainMenuScene" then
        local title_btn = ark.ui.find_child(root, "playButton")
        if title_btn ~= 0 then
            ark.fx.pulse(title_btn, 0.98, 1.03, 0.9)
        end
        return
    end

    if scene_name == "GameScene" then
        if ark.settings.get_option("custom_gauge.enabled") ~= 1 then
            return
        end

        gauge_value = 0.0
        -- Attach a vertical custom bar beside HPBar (offset right of standard HP gauge)
        active_bar = ark.ui.create_bar(
            root,
            "img/custom_gauge_bg.png",
            "img/custom_gauge_fill.png",
            28, 260,
            false, -- vertical bar
            50
        )
        ark.ui.set_pos(active_bar, 1185, 360)
        ark.fx.fade(active_bar, 0, 255, 0.35, "out_cubic", 0.0)

        flash_overlay = ark.ui.create_sprite(root, "img/custom_gauge_flash.png", 55)
        ark.ui.set_pos(flash_overlay, 1185, 360)
        ark.ui.set_opacity(flash_overlay, 0)
    end
end)

ark.events.on_note_judged(function(judge_type, early_late, stats)
    if active_bar == 0 or not ark.ui.is_valid(active_bar) then
        return
    end

    -- Compute custom completion from Pure (0/1) / Far (2) / Lost (3) + Combo bonus
    if judge_type <= ark.JUDGE_PURE then
        local combo_bonus = math.min(stats.combo * 0.002, 0.05)
        gauge_value = math.min(1.0, gauge_value + 0.08 + combo_bonus)
    elseif judge_type == ark.JUDGE_FAR then
        gauge_value = math.min(1.0, gauge_value + 0.03)
    else
        gauge_value = math.max(0.0, gauge_value - 0.15)
        ark.fx.shake(active_bar, 10.0, 0.25)
    end

    ark.fx.bar_to(active_bar, gauge_value, 0.12, "out_cubic")

    if gauge_value >= 1.0 and flash_overlay ~= 0 then
        ark.fx.flash(flash_overlay, 220, 0.4)
        ark.ui.set_color(active_bar, 255, 225, 110)
    end
end)

ark.events.on_scene_exit(function(scene_name, root)
    if scene_name == "GameScene" then
        -- CocosBridge + TweenEngine automatically detach nodes & cancel tweens on exit;
        -- reset Lua handle variables cleanly.
        active_bar = 0
        flash_overlay = 0
    end
end)
