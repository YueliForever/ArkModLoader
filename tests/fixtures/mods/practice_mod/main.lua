local rate = 0.85
local loop_a_ms = 15000
local loop_b_ms = 45000
local lead_in_ms = 3000

local active_root = 0
local waiting_for_rewind = false
local native_timeline = false

ark.events.on_scene_enter(function(name, root)
    if name ~= "GameScene" or ark.get_sandbox_mode() ~= "offline" then return end
    active_root = root
    waiting_for_rewind = false
    native_timeline = ark.game.timeline_ready()
    if native_timeline then
        ark.game.set_clock_rate(rate)
        ark.game.set_note_hide_before_ms(nil)
    end
end)

ark.events.on_frame(function(_, run)
    if active_root == 0 or run.paused or run.finished then return end
    local time_ms = ark.game.get_chart_time_ms()
    if time_ms < loop_b_ms then
        waiting_for_rewind = false
        return
    end
    if waiting_for_rewind then return end
    waiting_for_rewind = true
    if native_timeline then
        ark.game.set_note_hide_before_ms(loop_a_ms)
        if ark.game.restart_at(loop_a_ms - lead_in_ms) then return end
        ark.game.set_note_hide_before_ms(nil)
    end
    if not ark.game.seek(loop_a_ms, true, false) then
        ark.log("warn", "Practice could not rewind the current chart")
    end
end)

ark.events.on_scene_exit(function(name, root)
    if name ~= "GameScene" or active_root ~= root then return end
    active_root = 0
    if native_timeline then
        ark.game.set_clock_rate(1.0)
        ark.game.set_note_hide_before_ms(nil)
    end
end)
