-- Queries run on a later frame, never on a borrowed node during exit.
local M = {}

local function buckets_valid(buckets)
    local n = 0
    for _, b in pairs(buckets) do
        if b.current < 0 or b.peak < b.current or b.rejections < 0 then return false end
        n = n + 1
    end
    return n == 18
end

function M.geometry()
    local g = ark.game.frame_geometry()
    if not g or not g.safe_area then return false end
    local _, _, w, h = ark.ui.get_visible_rect()
    local a = g.safe_area
    return g.viewport_width > 0 and g.viewport_height > 0 and g.pixel_ratio > 0
        and w > 0 and h > 0 and math.abs(g.visible_width - w) < 1
        and math.abs(g.visible_height - h) < 1
        and a.left >= 0 and a.right >= 0 and a.top >= 0 and a.bottom >= 0
        and a.left + a.right < w and a.top + a.bottom < h
end

function M.scene(s)
    local d = ark.registry.diagnostics_snapshot({ shareable = true })
    local sc = d.session and d.session.scene
    local checks = {
        root = ark.ui.is_valid(s.main_root) and ark.scenes.generation(s.main_root) == s.generation,
        ready = s.phase == "ready" and s.transition_state == "completed"
            and ark.scenes.is_ready() and ark.scenes.is_interactive() == s.interactive,
        redacted = d.schema_version == 1 and d.shareable_redacted == true
            and d.max_json_bytes == 65536 and #(d.instances or {}) <= 128,
        diagnostic = sc ~= nil and sc.name == s.name and sc.scene_generation == s.generation
            and sc.transition_id == s.transition_id and sc.phase == s.phase
            and sc.interactive == s.interactive and sc.mounted == true,
        catalog = d.catalog ~= nil and d.catalog.catalog_revision == ark.catalog.get_revision(),
        geometry = M.geometry(),
    }
    return checks, d.session
end

function M.menu()
    local b = ark.registry.resource_budget()
    return {
        budget = b.global.native_heap_unbounded_caveat == true and buckets_valid(b.global.buckets)
            and buckets_valid(b.instance.buckets) and b.instance.posture == "active",
        storage = ark.storage.read_file("last.json", 65536) ~= nil,
    }
end

function M.selection(session)
    local a, d = ark.song_select.get_selection(), session.song_select
    return {
        selection = ark.song_select.is_active() and a.active and d.active
            and a.scene_generation == d.scene_generation and a.selection_seq == d.selection_seq
            and a.catalog_revision == d.catalog_revision and a.difficulty == d.difficulty
            and type(ark.song_select.get_visible_songs()) == "table"
            and type(ark.song_select.get_visible_packs()) == "table",
    }
end

function M.offline()
    local p = ark.registry.host_profile()
    return p.sandbox_mode == "offline" and p.network_mode == "offline"
        and not p.safe_mode and ark.game.get_not_saved_state().online_submit_blocked == true
end

local function availability(v)
    return type(v.supported) == "boolean" and type(v.ready) == "boolean"
        and type(v.permitted) == "boolean" and type(v.eligible) == "boolean"
        and type(v.busy) == "boolean"
end

function M.game(s, run, session, first, last, launch, config)
    local d = session.gameplay
    local status = ark.game.get_not_saved_state(run.run_id)
    local eligibility = ark.game.get_eligibility()
    local layers = ark.game.get_scene(s.main_root)
    local rate = ark.audio.get_rate_status()
    local checks = {
        layers = layers ~= nil and layers.root == s.main_root
            and ark.ui.is_valid(layers.hud) and ark.ui.is_valid(layers.track),
        run = ark.game.is_active() and d.active and run.run_id ~= 0
            and run.scene_generation == s.generation and run.game_generation == ark.game.get_scene_generation()
            and d.game_generation == run.game_generation and d.scene_generation == s.generation
            and (math.abs(run.run_id) > 9007199254740991 or d.run_id == run.run_id),
        revision = d.catalog_revision == run.catalog_revision and d.chart_revision == run.chart_revision,
        eligibility = eligibility.active and eligibility.scene_generation == run.game_generation
            and availability(eligibility.preview) and availability(eligibility.practice)
            and availability(eligibility.no_fail),
        isolation = eligibility.isolation_ready and d.isolation_ready
            and status.online_submit_blocked == true and M.offline(),
        clock = last.monotonic_ms > first.monotonic_ms and last.chart_ms > first.chart_ms
            and last.position_ms > first.position_ms and last.source_generation == first.source_generation,
        audio = (last.provider_ready or last.channel_resolved) and last.scope == "gameplay_song"
            and not last.interrupted and not last.paused and not rate.interrupted
            and rate.requested_rate > 0 and rate.applied_rate > 0,
    }
    if launch then
        local r = ark.play.get_launch_status(launch)
        checks.receipt = r ~= nil and r.phase == "succeeded" and r.request_id == launch and d.snapshot_pinned
            and run.attributed and run.request_id == launch and r.run_id == run.run_id
            and r.scene_generation == run.scene_generation and r.game_generation == run.game_generation
            and r.catalog_revision == run.catalog_revision and r.asset_revision == run.asset_revision
            and run.song_id == config.song and run.difficulty == config.difficulty
    end
    return checks, {
        timeline = eligibility.timeline_ready, practice = eligibility.practice_eligible,
        preview = eligibility.preview_eligible, no_fail = eligibility.no_fail.supported,
        audio_provider = last.provider_ready, rate_applied = rate.has_applied_rate,
        snapshot_pinned = d.snapshot_pinned, not_saved = status.not_saved,
    }
end

return M
