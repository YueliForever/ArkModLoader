-- ArkModLoader M6.5 Showcase Mod:
-- Demonstrates Custom Offline Courses (`ark.modes`), Composable Modifiers,
-- Deterministic Replay Recording, and Live PB Ghost Pace HUD (`ark.replay`).

if not ark.modes or not ark.modes.is_ready() then
    ark.log("warn", "[course_replay_demo] ark.modes unavailable")
    return
end

-- 1. Register a sample 3-stage offline Dan gauntlet with random final pool
local ok, err = ark.modes.register_course({
    id = "ark.course_replay_demo:starter_dan",
    title = "Starter Offline Dan",
    subtitle = "3-Stage Carryover Gauntlet",
    badge_label = "DAN-0",
    tier = 1,
    gauge_mode = "carryover",
    initial_hp = 100.0,
    min_hp_clear = 1.0,
    carryover_hp = true,
    min_total_score = 24000000,
    stages = {
        { song_id = "sayonarahatsukoi", difficulty = 2 },
        { song_id = "fairytale", difficulty = 2 },
        {
            random_pool = {
                { song_id = "vexaria", difficulty = 2 },
                { song_id = "rise", difficulty = 2 },
            },
        },
    },
})
if not ok then
    ark.log("warn", "[course_replay_demo] register_course failed: " .. tostring(err))
end

-- 2. Register a custom composable challenge modifier with Settings toggle
ark.modes.register_modifier({
    id = "ark.course_replay_demo:focus_mode",
    name = "Focus Pace Mode",
    description = "Example composable modifier paired with PB Ghost pace tracking",
    category = "visual",
    affects_gameplay = false,
    expose_in_settings = true,
})

-- 3. Settings controls for Auto-Record & PB Ghost HUD
if ark.settings then
    ark.settings.add_toggle(
        "ark.course_replay_demo.pb_ghost",
        "custom",
        "PB Ghost Pace HUD",
        "Auto-record offline plays and show live PB score/EX delta HUD",
        { "Off", "On" },
        0
    )
    ark.settings.on_change("ark.course_replay_demo.pb_ghost", function(_, opt)
        if ark.replay and ark.replay.is_ready() then
            local en = (opt == 1)
            ark.replay.set_auto_record(en)
            ark.replay.set_auto_pb_ghost(en)
            ark.replay.set_ghost_hud_enabled(en)
        end
    end)
end

-- 4. Show custom course overlay when entering CourseSelectScene
ark.events.on_scene_enter(function(scene_name, _)
    if scene_name == "CourseSelectScene" and ark.modes then
        ark.modes.render_course_overlay({ max_visible_cards = 6 })
    end
end)

-- 5. Log Course milestones cleanly
ark.modes.on_course_event(function(event_type, run)
    ark.log(string.format(
        "[course_replay_demo] %s course=%s stage=%d/%d hp=%.1f score=%d grade=%s",
        tostring(event_type),
        tostring(run.course_id),
        (run.stage_index or 0) + 1,
        run.stage_count or 0,
        run.current_hp or 0.0,
        run.total_score or 0,
        tostring(run.grade or "")
    ))
end)
