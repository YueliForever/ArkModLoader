-- ArkModLoader Pillar 2 Demo Mod:
-- Full Special Challenge built purely in sandboxed Lua 5.4:
--   1. Registers a custom sandbox song + locked Special Challenge ("Resonance Trial").
--   2. Persists unlock progress in per-mod sandboxed storage (`ark.storage`).
--   3. Anchors a custom Resonance Gauge bar right beside native `HPBar` inside `GameScene`.
--   4. Reacts in real time to live combo / PURE / FAR / LOST & time_ms with FX (`ark.fx`).
--   5. Automatically drains HP and ends the track (`ark.game.end_game(true)`) if resonance collapses.

local CHALLENGE_ID = "demo.resonance_trial"
local SONG_ID      = "custom_resonance_trial"

ark.charts.register(
    SONG_ID,
    '{"id":"custom_resonance_trial","title_localized":{"en":"Resonance Trial (Challenge)"}}',
    "ark_challenges",
    '{"id":"ark_challenges","name_localized":{"en":"Mod Challenges"}}',
    "charts/custom_resonance_trial"
)

assert(ark.unlocks.register_rule({
    id = CHALLENGE_ID,
    song_id = SONG_ID,
    title = "Resonance Overdrive",
    hint = "Reach 50 combo on any song to unlock Resonance Overdrive.",
    condition_type = "manual"
}))

local gauge_bar = 0
local active_root = 0
local resonance = 0.60
local triggered_fail = false

ark.events.on_scene_enter(function(scene_name, root)
    if scene_name ~= "GameScene" then
        return
    end
    local scene = ark.game.get_scene(root)
    if not scene or scene.chart.song_id ~= SONG_ID or ark.get_sandbox_mode() ~= "offline" then return end
    active_root = root
    ark.game.set_not_saved(true)
    resonance = 0.60
    triggered_fail = false

    -- Prefer native UILayer when available, fallback to scene root
    local ui_layer = ark.game.get_ui_layer()
    local parent = (ui_layer ~= 0) and ui_layer or root

    -- Read native HPBar coordinates so we dock right beside it cleanly
    local hp_bar = ark.game.get_hp_bar()
    local bx, by = 1140.0, 360.0
    if hp_bar ~= 0 then
        local hx, hy = ark.ui.get_pos(hp_bar)
        if hx ~= nil then
            bx = hx + 48.0
            by = hy
        end
    end

    gauge_bar = ark.ui.create_bar(
        parent,
        "img/gauge_bg.png",
        "img/gauge_fill.png",
        24.0, 280.0,
        false, -- vertical bar parallel to HPBar
        30
    )
    if gauge_bar ~= 0 then
        ark.ui.set_pos(gauge_bar, bx, by)
        ark.ui.set_bar_progress(gauge_bar, resonance)
        ark.fx.fade(gauge_bar, 0, 255, 0.35, "ease_out_quad")
    end
end)

ark.events.on_note_judged(function(judge, _early_late, stats)
    -- Unlock condition persisted in per-mod sandboxed storage!
    if not ark.unlocks.evaluate(SONG_ID) and stats.combo >= 50 then
        ark.unlocks.set_unlocked(CHALLENGE_ID, true)
        ark.storage.set_num("unlock_combo_reached", stats.combo)
        ark.storage.save()
        ark.log("info", "Unlocked Special Challenge: " .. CHALLENGE_ID)
    end

    if active_root == 0 then
        return
    end

    if judge <= ark.JUDGE_PURE then
        resonance = math.min(1.0, resonance + 0.04)
    elseif judge == ark.JUDGE_FAR then
        resonance = math.max(0.0, resonance - 0.06)
    else
        resonance = math.max(0.0, resonance - 0.25)
    end

    if gauge_bar ~= 0 and ark.ui.is_valid(gauge_bar) then
        ark.fx.bar_to(gauge_bar, resonance, 0.14, "ease_out_cubic")
        if judge == ark.JUDGE_LOST then
            ark.fx.shake(gauge_bar, 10.0, 0.22)
            ark.fx.flash(gauge_bar, 255, 64, 64, 0.25)
        elseif resonance >= 0.99 then
            ark.fx.pulse(gauge_bar, 1.12, 0.18)
        end
    end

    -- Synchronize resonance into native HP & trigger Track Lost on collapse (offline sandbox only)
    if ark.get_sandbox_mode() == "offline" then
        ark.game.set_hp(resonance * 100.0)
        if resonance <= 0.001 and not triggered_fail then
            triggered_fail = true
            ark.game.end_game(true)
        end
    end
end)

ark.events.on_scene_exit(function(scene_name, root)
    if scene_name == "GameScene" and active_root == root then
        active_root = 0
        gauge_bar = 0
    end
end)
