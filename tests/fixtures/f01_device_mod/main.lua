-- F01 is an opt-in device test, installed like a normal user mod.
local cfg, check = require("config"), require("checks")
local mode = cfg.scenario
local auto = mode == "roundtrip"
local gameplay = auto or mode == "play" or mode == "retry" or mode == "result"
local watched = {
    StartScene = true, MainMenuScene = true, SongSelectScene = true, GameScene = true,
    PauseLayer = true, NormalGameResultScene = true, WorldGameResultScene = true,
    CourseGameResultScene = true, ParallelGameResultScene = true,
}
local rows, done, elapsed, frame = {}, false, 0, 0
local stage, since = "boot", 0
local request, last_phase, last_run, first_clock, return_root
local retry_song, retry_difficulty
local menu_generation, view_generation, lost_focus, changed
local games = 0

-- The marker is also written to the platform log alongside F01Native.
-- Opaque 64-bit IDs stay strings through JSON. Never log raw snapshot tables.
local function emit(event, row)
    row = row or {}
    row.event, row.seq, row.frame = event, #rows + 1, frame
    row.ms = math.floor(elapsed * 1000)
    rows[#rows + 1] = row
    ark.log("F01L|" .. assert(ark.json.encode(row)))
end

local function save()
    return ark.storage.write_file("last.json", assert(ark.json.encode(rows)))
end

local function finish(reason)
    if done then return end
    done = true
    emit("end", { reason = reason, stage = stage })
    if not save() then ark.log("error", "F01 storage unavailable") end
end

local function guard(fn)
    return function(...)
        if done then return end
        if #rows >= 240 then finish("overflow") return end
        if not pcall(fn, ...) then finish("callback_error") end
    end
end

local function advance(next_stage)
    stage, since = next_stage, elapsed
    emit("stage", { name = stage })
end

local function verify(name, checks, row)
    row = row or {}
    row.name, row.checks = name, checks
    emit("check", row)
    for _, ok in pairs(checks) do
        if ok ~= true then finish("assertion") return false end
    end
    return true
end

local function scene_row(s)
    return { scene = s.name, root = tostring(s.main_root), generation = tostring(s.generation),
        transition = tostring(s.transition_id), state = s.transition_state, ready = s.ready,
        interactive = s.interactive, blocked = s.blocked }
end

local function inspect(name, s)
    local checks, session = check.scene(s)
    if verify(name, checks, scene_row(s)) then return session end
end

local function watch_scene(event)
    return guard(function(name, root)
        if not watched[name] then return end
        local row = { scene = name, root = tostring(root) }
        if event ~= "exit" then row.valid = ark.ui.is_valid(root) end
        if event == "enter" then row.generation = tostring(ark.scenes.generation(root)) end
        emit(event, row)
    end)
end

local function observe(api, event)
    local token = api(guard(function(s)
        if not watched[s.name] then return end
        emit(event, scene_row(s))
        if event == "focus" and s.generation == menu_generation and stage == "focus" then
            if not s.interactive and s.blocked == "background" then lost_focus = true end
            if lost_focus and s.interactive then changed = true end
        end
    end))
    assert(token and token > 0)
end

local function start()
    local p = ark.registry.host_profile()
    emit("boot", { schema = 1, scenario = mode, package_id = cfg.package_id, platform = p.platform,
        build = p.build_id, binding = p.binding_profile_id, loader = p.loader_version,
        sandbox = p.sandbox_mode, network = p.network_mode, song = cfg.song, difficulty = cfg.difficulty })
    if not save() then finish("storage") return end
    ark.events.on_gl_ready(guard(function() emit("gl") end))
    ark.events.on_scene_init(watch_scene("init"))
    ark.events.on_scene_enter(watch_scene("enter"))
    ark.events.on_scene_exit(watch_scene("exit"))
    observe(ark.scenes.on_transition_begin, "begin")
    observe(ark.scenes.on_transition_end, "transition_end")
    observe(ark.scenes.on_ready, "ready")
    observe(ark.scenes.on_interactivity_changed, "focus")
    if mode == "viewport" then
        local token = ark.game.on_viewport_changed(guard(function(g, previous)
            if stage == "viewport" and g.viewport_generation ~= previous then
                emit("viewport", { previous = tostring(previous), current = tostring(g.viewport_generation) })
                if g.viewport_generation ~= view_generation then changed = true end
            end
        end))
        assert(token and token > 0)
    end
    advance("menu")
end

local function menu(s)
    if s.name ~= "MainMenuScene" then return end
    if not inspect("menu", s) or not verify("resources", check.menu()) then return end
    local available = {}
    for _, name in ipairs({"replay", "modes", "world", "diagnostics", "updater"}) do
        available[name] = type(ark[name]) == "table"
    end
    emit("extensions", { available = available })
    menu_generation = s.generation
    if mode == "menu" then finish("complete") return end
    if mode == "focus" or mode == "viewport" then
        view_generation = ark.game.frame_geometry().viewport_generation
        advance(mode)
        return
    end
    if gameplay and not check.offline() then finish("offline_required") return end
    advance(auto and "launch" or "select")
end

local function launch(s)
    if s.name ~= "MainMenuScene" or s.generation ~= menu_generation then finish("source_changed") return end
    if not s.interactive or elapsed - since < 1 then return end
    if not check.offline() or ark.play.current_run() then finish("unsafe_launch") return end
    -- A cold restart after a crash must not launch the same test again.
    if ark.storage.read_file("last_auto.txt", 128) == cfg.package_id then finish("already_run") return end
    if not ark.storage.write_file("last_auto.txt", cfg.package_id)
        or ark.storage.read_file("last_auto.txt", 128) ~= cfg.package_id then finish("storage") return end
    -- Only this explicitly packaged scenario drives the game. No mode/permission changes.
    request = ark.play.request_launch(cfg.song, cfg.difficulty, {
        expected_scene_generation = s.generation, expected_catalog_revision = ark.catalog.get_revision(),
        timeout_ms = 15000, idempotency_key = "f01-" .. cfg.package_id,
    })
    if not request then finish("launch_rejected") return end
    emit("request", { id = tostring(request), source = tostring(s.generation) })
    advance("game")
end

local function poll()
    local r = ark.play.get_launch_status(request)
    if not r then finish("receipt_missing") return end
    if r.phase ~= last_phase then
        last_phase = r.phase
        emit("receipt", { id = tostring(r.request_id), phase = r.phase, run = tostring(r.run_id),
            generation = tostring(r.scene_generation), game = tostring(r.game_generation) })
    end
    if r.phase == "failed" or r.phase == "unconfirmed" or r.phase == "cancelled"
        or r.phase == "timed_out" then finish("launch_failed") end
end

local function sample_game(s)
    if s.name ~= "GameScene" or (auto and last_phase ~= "succeeded") then return end
    local run = ark.play.current_run()
    if not run or run.run_id == last_run then return end
    if auto and (not run.attributed or run.request_id ~= request) then finish("wrong_run") return end
    -- The cached timing sample is disabled at 1x by default. Observe both
    -- clocks directly without changing the player's timing policy.
    local audio = ark.audio.get_status()
    local sample = { chart_ms = ark.game.get_time_ms(), monotonic_ms = audio.monotonic_ms,
        position_ms = audio.position_ms, source_generation = audio.source_generation,
        scope = audio.scope, channel_resolved = audio.channel_resolved, provider_ready = audio.provider_ready,
        interrupted = audio.interrupted, paused = audio.paused }
    if sample.chart_ms < 500 or sample.position_ms <= 0 or sample.interrupted or sample.paused then return end
    if not first_clock or first_clock.run ~= run.run_id then
        first_clock = { run = run.run_id, chart_ms = sample.chart_ms,
            monotonic_ms = sample.monotonic_ms, position_ms = sample.position_ms,
            source_generation = sample.source_generation }
        return
    end
    if sample.monotonic_ms - first_clock.monotonic_ms < 500 then return end
    local session = inspect("game_scene", s)
    if not session then return end
    emit("run", { run = tostring(run.run_id), generation = tostring(s.generation),
        game = tostring(run.game_generation), chart = tostring(run.chart_revision),
        catalog = tostring(run.catalog_revision), request = tostring(run.request_id),
        clock_delta = sample.chart_ms - first_clock.chart_ms,
        audio_delta = sample.position_ms - first_clock.position_ms,
        elapsed = sample.monotonic_ms - first_clock.monotonic_ms })
    local checks, features = check.game(s, run, session, first_clock, sample, request, cfg)
    if mode == "retry" and games == 1 then
        checks.same_chart = run.song_id ~= "" and run.song_id == retry_song and run.difficulty == retry_difficulty
    end
    if not verify("game", checks) then return end
    emit("features", { available = features })
    games, last_run, first_clock = games + 1, run.run_id, nil
    if auto then
        local active = ark.play.current_run()
        if not check.offline() or not active or active.run_id ~= last_run
            or active.request_id ~= request or not active.attributed then finish("unsafe_quit") return end
        return_root = s.main_root
        advance("return")
        if not ark.game.quit_to_song_select() then finish("quit_rejected") end
    elseif mode == "result" then advance("result")
    elseif mode == "retry" and games == 1 then
        retry_song, retry_difficulty = run.song_id, run.difficulty
        advance("retry")
    else finish("complete") end
end

local function tick(dt)
    frame = frame + 1
    if dt > 0 and dt < 5 then elapsed = elapsed + dt end
    if elapsed >= cfg.timeout or frame > cfg.timeout * 300 then finish("timeout") return end
    if request and stage == "game" and last_phase ~= "succeeded" then poll() end
    if done or frame % 6 ~= 0 then return end
    local s = ark.scenes.snapshot()
    if not s or not s.ready then return end
    if stage == "menu" then menu(s)
    elseif stage == "launch" then launch(s)
    elseif stage == "focus" or stage == "viewport" then
        if changed and s.generation == menu_generation and s.interactive and inspect(stage, s) then
            finish("complete")
        end
    elseif stage == "select" and s.name == "SongSelectScene" then
        local session = inspect("select", s)
        if not session or not verify("songs", check.selection(session)) then return end
        if gameplay then advance("game") else finish("complete") end
    elseif stage == "game" or stage == "retry" then sample_game(s)
    elseif stage == "return" and s.name == "SongSelectScene" then
        local session = inspect("return", s)
        if not session or not verify("songs", check.selection(session)) then return end
        if verify("detached", { detached = not ark.play.current_run() and not ark.game.is_active(),
            old_root = s.main_root ~= return_root }) then finish("complete") end
    elseif stage == "result" and s.name:match("GameResultScene$") then
        local r = ark.game.get_not_saved_state(last_run).receipt
        if r and r.ended and inspect("result", s) and verify("settlement", {
            attribution = r.run_id == last_run, isolated = r.official_sync == "blocked"
                and r.submitted ~= "written" and r.isolation_ready == true,
        }) then finish("complete") end
    end
end

if pcall(start) then
    if not done then ark.events.on_frame(guard(tick)) end
else
    finish("boot_error")
end
