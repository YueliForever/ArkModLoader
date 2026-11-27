local ui, gfx, fx = ark.ui, ark.gfx, ark.fx
local active
local pending_game_root = 0
local pending_after_result
local before_start_hook_id = 0

local function key(ctx, kind, name)
    if type(name) == "string" and #name <= 60 and name:match("^[a-zA-Z0-9_.-]+$") then
        return kind .. "_" .. ctx.song .. "_" .. name
    end
end

local function asset(ctx, path, media)
    if type(path) ~= "string" or path == "" or path:sub(1, 1) == "/" or path:find("[\\:%z]")
        or path:match("^%.%./") or path:match("/%.%./") or path:match("/%.%.$") then
        return nil
    end
    local prefix = "songs/" .. ctx.song .. "/"
    local relative = path:match("^%./(.+)$")
    if path:sub(1, #prefix) == prefix then relative = path:sub(#prefix + 1) end
    if not relative and path:match("^songs/") then return nil end
    local mounted = ark.vfs.find_song_asset(ctx.song, relative or path)
    if mounted then return media and mounted or prefix .. (relative or path) end
    if relative then return nil end
    return path
end

local comparisons = {
    eq = function(a, b) return a == b end,
    ne = function(a, b) return a ~= b end,
    lt = function(a, b) return type(a) == "number" and type(b) == "number" and a < b end,
    le = function(a, b) return type(a) == "number" and type(b) == "number" and a <= b end,
    gt = function(a, b) return type(a) == "number" and type(b) == "number" and a > b end,
    ge = function(a, b) return type(a) == "number" and type(b) == "number" and a >= b end
}

local easings = {
    linear = function(t) return t end,
    in_quad = function(t) return t * t end,
    out_quad = function(t) return 1 - (1 - t) * (1 - t) end,
    in_out_quad = function(t) return t < 0.5 and 2 * t * t or 1 - ((-2 * t + 2) ^ 2) / 2 end,
    in_cubic = function(t) return t * t * t end,
    out_cubic = function(t) return 1 - (1 - t) ^ 3 end,
    sine = function(t) return 0.5 - 0.5 * math.cos(t * math.pi) end
}

local function resolve_field(ctx, field, name, run)
    if field == "song_id" then return ctx.song end
    if field == "difficulty" then return (ctx.scene and ctx.scene.chart and ctx.scene.chart.difficulty) or ctx.difficulty end
    if field == "mirror" then return ctx.scene and ctx.scene.chart and ctx.scene.chart.mirror == true end
    if field == "always" then return true end
    if field == "flag" then return ctx.flags[name] == true end
    if field == "file_exists" or field == "marker_exists" then
        local marker = key(ctx, "marker", name)
        if marker and ark.storage then return ark.storage.get_bool(marker, false) end
        return false
    end
    if field == "not_saved" then
        if ark.game and ark.game.get_not_saved_state then
            local ns = ark.game.get_not_saved_state()
            return type(ns) == "table" and (ns.forced == true or ns.force_not_saved == true)
        end
        return false
    end
    if field == "health" and run then return run.hp or run.health end
    if field == "time_ms" then
        if run and run.time_ms ~= nil then return run.time_ms end
        if ark.game and ark.game.get_chart_time_ms then return ark.game.get_chart_time_ms() end
    end
    if run and run[field] ~= nil then return run[field] end
    if (field == "max_combo" or field == "max_pure" or field == "pure" or field == "far" or field == "lost")
        and ark.game and ark.game.get_telemetry then
        local tel = ark.game.get_telemetry()
        if type(tel) == "table" and tel[field] ~= nil then return tel[field] end
    end
    if field == "partner_id" and ark.profile and ark.profile.get then
        local prof = ark.profile.get()
        if type(prof) == "table" then return prof.partner_id end
    end
    if (field == "best_score" or field == "play_count") and ark.history and ark.history.get_best then
        local diff = (ctx.scene and ctx.scene.chart and ctx.scene.chart.difficulty) or ctx.difficulty or 0
        local best = ark.history.get_best(ctx.song, diff)
        if type(best) == "table" then return best[field] or (field == "best_score" and best.score) or 0 end
        return 0
    end
    return nil
end

local function check(ctx, conditions, run)
    if conditions == nil then return true end
    if type(conditions) ~= "table" or (conditions.all ~= nil and conditions.any ~= nil) then return false end
    local rules = conditions.all or conditions.any
    if rules == nil then return next(conditions) == nil end
    if type(rules) ~= "table" then return false end
    local any, matched = conditions.any ~= nil, false
    for _, rule in ipairs(rules) do
        if type(rule) ~= "table" or type(rule.field) ~= "string" then return false end
        local value = resolve_field(ctx, rule.field, rule.name, run)
        local expected = rule.value
        if expected == nil then expected = true end
        local compare = comparisons[rule.op or "eq"]
        if value == nil or not compare then return false end
        if compare(value, expected) then matched = true
        elseif not any then return false end
    end
    return not any or matched
end

local function node(ctx, action)
    local target = ctx.layers[action.layer or action.layer_id or ""]
    if target then return target end
    if not ctx.scene then return 0 end
    local root = ctx.scene[action.root or "root"]
    if not root or root == 0 then root = ctx.scene.root end
    if type(action.name) == "string" and action.name ~= "" then
        return ui.find_child_recursive(root, action.name)
    end
    return root
end

local function style(handle, a)
    if a.x and a.y then ui.set_pos(handle, a.x, a.y) end
    if a.opacity then ui.set_opacity(handle, a.opacity) end
    if a.scale then ui.set_scale(handle, a.scale, a.scale) end
    if a.rotation then ui.set_rotation(handle, a.rotation) end
    if a.visible ~= nil then ui.set_visible(handle, a.visible) end
    if a.z_order then ui.set_z(handle, a.z_order) end
end

local function layer(ctx, a, elapsed)
    local id = a.layer or a.layer_id or a.id
    if type(id) ~= "string" or id == "" then return false end
    local current = ctx.layers[id]
    if a.op == "remove_layer" then
        if current then ui.remove(current) end
        ctx.layers[id] = nil
        return true
    end
    local path = asset(ctx, a.file or a.image)
    if not current then
        if a.op ~= "create_layer" or not path then return false end
        current = ui.create_sprite(node(ctx, a), path, a.z_order or 0)
        if current == 0 then return false end
        ctx.layers[id] = current
    elseif path then
        ui.set_sprite_texture(current, path)
    end
    if a.op == "animate_layer" then
        local dur_ms = tonumber(a.duration_ms) or 0
        local el = math.max(0, tonumber(elapsed) or 0)
        local easing_name = a.easing or "linear"
        if dur_ms <= 0 or el >= dur_ms then
            if a.x and a.y then ui.set_pos(current, a.x, a.y) end
            if a.opacity then ui.set_opacity(current, a.opacity) end
        elseif el > 0 then
            local ease_fn = easings[easing_name] or easings.linear
            local p = ease_fn(math.max(0, math.min(1, el / dur_ms)))
            local rem = (dur_ms - el) / 1000
            if a.x and a.y then
                local sx, sy = ui.get_pos(current)
                local ix = sx + (a.x - sx) * p
                local iy = sy + (a.y - sy) * p
                ui.set_pos(current, ix, iy)
                fx.move(current, ix, iy, a.x, a.y, rem, easing_name)
            end
            if a.opacity then
                local fo = a.from_opacity or 255
                local io = math.floor(fo + (a.opacity - fo) * p + 0.5)
                ui.set_opacity(current, io)
                fx.fade(current, io, a.opacity, rem, easing_name)
            end
        else
            local duration = dur_ms / 1000
            if a.x and a.y then
                local x, y = ui.get_pos(current)
                fx.move(current, x, y, a.x, a.y, duration, easing_name)
            end
            if a.opacity then fx.fade(current, a.from_opacity or 255, a.opacity, duration, easing_name) end
        end
    else
        style(current, a)
    end
    return true
end

local function resolve_shader_target(ctx, a)
    local target = a.target == "screen" and "screen" or node(ctx, a)
    if a.target and a.target ~= "screen" and ctx.scene then
        target = ctx.scene[a.target] or ui.find_child_recursive(ctx.scene.root, a.target)
        if target == 0 then return nil end
    end
    if a.op == "screen_shader" or (a.target == nil and not a.root and not a.name) then target = "screen" end
    return target
end

local function shader(ctx, a)
    local target = resolve_shader_target(ctx, a)
    if not target then return false end
    if a.op == "shader_filter" or a.op == "screen_shader" then
        local path = asset(ctx, a.shader)
        local id = "legacy_scene_" .. ctx.song .. "_" .. (a.slot or a.key or a.shader or "")
        if not path or not gfx.compile_shader_file(id, path) then return false end
        if target == "screen" then
            if not gfx.apply_screen_shader(id) then return false end
            ctx.dirty_shader = true
        elseif not gfx.apply_node_shader(target, id) then
            return false
        end
    end
    for name, value in pairs(a.floats or {}) do gfx.set_shader_float(target, name, value) end
    for name, value in pairs(a.vec2s or {}) do gfx.set_shader_vec2(target, name, value[1], value[2]) end
    for name, value in pairs(a.vec4s or {}) do gfx.set_shader_vec4(target, name, value[1], value[2], value[3], value[4]) end
    for name, raw in pairs(a.textures or {}) do
        local path = asset(ctx, raw)
        if path then gfx.set_shader_texture(target, name, path) end
    end
    return true
end

local function apply_uniform_value(target, uname, val)
    if type(val) == "number" then
        return gfx.set_shader_float and gfx.set_shader_float(target, uname, val)
    elseif type(val) == "table" and #val == 2 then
        return gfx.set_shader_vec2 and gfx.set_shader_vec2(target, uname, val[1], val[2])
    elseif type(val) == "table" and #val == 4 then
        return gfx.set_shader_vec4 and gfx.set_shader_vec4(target, uname, val[1], val[2], val[3], val[4])
    end
    return false
end

local function animate_uniform(ctx, a, elapsed)
    local target = resolve_shader_target(ctx, a)
    local uname = a.uniform or a.name
    if not target or type(uname) ~= "string" or uname == "" then return false end
    local from_v, to_v = a.from, a.to
    if from_v == nil or to_v == nil then return false end
    local dur = math.max(1, tonumber(a.duration_ms) or 1)
    local now_ms = (ark.game and ark.game.get_chart_time_ms) and ark.game.get_chart_time_ms() or 0
    local start_ms = now_ms - (elapsed or 0)
    local ease_fn = easings[a.easing or "linear"] or easings.linear
    ctx.uniform_anims[#ctx.uniform_anims + 1] = {
        target = target, uniform = uname, from = from_v, to = to_v,
        start_ms = start_ms, duration_ms = dur, ease = ease_fn
    }
    -- Immediately apply initial/elapsed sample
    local t = ease_fn(math.max(0, math.min(1, (now_ms - start_ms) / dur)))
    if type(from_v) == "number" and type(to_v) == "number" then
        return apply_uniform_value(target, uname, from_v + (to_v - from_v) * t)
    elseif type(from_v) == "table" and type(to_v) == "table" and #from_v == #to_v then
        local cur = {}
        for i = 1, #from_v do cur[i] = from_v[i] + (to_v[i] - from_v[i]) * t end
        return apply_uniform_value(target, uname, cur)
    end
    return false
end

local function tick_uniform_anims(ctx, now_ms)
    local keep = {}
    for _, anim in ipairs(ctx.uniform_anims) do
        local u = (now_ms - anim.start_ms) / anim.duration_ms
        local clamped = math.max(0, math.min(1, u))
        local t = anim.ease(clamped)
        if type(anim.from) == "number" and type(anim.to) == "number" then
            apply_uniform_value(anim.target, anim.uniform, anim.from + (anim.to - anim.from) * t)
        elseif type(anim.from) == "table" and type(anim.to) == "table" and #anim.from == #anim.to then
            local cur = {}
            for i = 1, #anim.from do cur[i] = anim.from[i] + (anim.to[i] - anim.from[i]) * t end
            apply_uniform_value(anim.target, anim.uniform, cur)
        end
        if u < 1.0 then keep[#keep + 1] = anim end
    end
    ctx.uniform_anims = keep
end

local switches = {
    show_hud = gfx.set_hud_visible, show_health = gfx.set_health_visible,
    show_track = gfx.set_track_visible, mask_song_info = gfx.mask_song_info,
    set_track_display = gfx.set_track_display, set_jacket_visibility = gfx.set_jacket_visible
}
local switch_defaults = {
    show_hud = true, show_health = true,
    show_track = true, mask_song_info = false,
    set_track_display = true, set_jacket_visibility = true
}
local ops = {
    create_layer = layer, set_layer = layer, set_layer_texture = layer, remove_layer = layer, animate_layer = layer,
    shader_filter = shader, screen_shader = shader, shader_uniform = shader, set_shader_uniform = shader,
    animate_shader_uniform = animate_uniform, shader_uniform_anim = animate_uniform,
    clear_screen_shader = function(ctx)
        ctx.dirty_shader = false
        return gfx.clear_screen_shader()
    end,
    ui_group_opacity = function(ctx, a) return gfx.set_ui_group_opacity(node(ctx, a), a.opacity or 255) end,
    set_background = function(ctx, a)
        local path = asset(ctx, a.file or a.image)
        return path and ark.game.set_background(path)
    end,
    set_side = function(ctx, a)
        return ark.game.set_side(a.side, "", asset(ctx, a.file) or "")
    end,
    set_metadata = function(ctx, a)
        return ark.game.set_metadata(a.title or "", a.artist or "", a.difficulty_text or "",
            asset(ctx, a.jacket or a.file) or "")
    end,
    set_node = function(ctx, a)
        local handle = node(ctx, a)
        if handle == 0 then return false end
        style(handle, a)
        return true
    end,
    fade_node = function(ctx, a, elapsed)
        local handle = node(ctx, a)
        if handle == 0 then return false end
        local dur_ms = tonumber(a.duration_ms) or 0
        local el = math.max(0, tonumber(elapsed) or 0)
        local from_op = a.from_opacity or 255
        local to_op = a.opacity or 255
        local easing_name = a.easing or "linear"
        if dur_ms <= 0 or el >= dur_ms then
            ui.set_opacity(handle, to_op)
            return true
        end
        if el > 0 then
            local ease_fn = easings[easing_name] or easings.linear
            local p = ease_fn(math.max(0, math.min(1, el / dur_ms)))
            local cur_op = math.floor(from_op + (to_op - from_op) * p + 0.5)
            ui.set_opacity(handle, cur_op)
            return fx.fade(handle, cur_op, to_op, (dur_ms - el) / 1000, easing_name) ~= 0
        end
        return fx.fade(handle, from_op, to_op, dur_ms / 1000, easing_name) ~= 0
    end,
    play_video = function(ctx, a, elapsed)
        local path = asset(ctx, a.file, true)
        if not path then return false end
        local handle = gfx.play_video(path, (a.offset_ms or 0) + elapsed, node(ctx, a), a.z_order or 1)
        if handle == 0 then return false end
        ctx.videos[#ctx.videos + 1] = handle
        return true
    end,
    play_audio = function(ctx, a, elapsed)
        if elapsed > 0 then return true end
        local path = asset(ctx, a.file, true)
        if not path then return false end
        if not ark.audio.play_sfx_file(path, a.loop == true, a.volume or 1) then return false end
        ctx.sounds[path] = true
        return true
    end,
    set_flag = function(ctx, a)
        if type(a.name) ~= "string" then return false end
        ctx.flags[a.name] = a.value ~= false
        return true
    end,
    jump_song = function(ctx, a)
        if not (ark.play and ark.play.launch) then return false end
        local sid = a.song_id or a.song
        if type(sid) ~= "string" or sid == "" then return false end
        local diff = tonumber(a.difficulty) or ctx.difficulty or 0
        local ok = ark.play.launch(sid, diff)
        return ok == true
    end,
    jump_story = function(_, a)
        if not ark.story then return false end
        local eid = a.entry_id or a.story_id or a.entry
        if type(eid) ~= "string" or eid == "" then return false end
        if a.post_game == true and ark.story.set_post_game_return then
            return ark.story.set_post_game_return(eid, tonumber(a.segment) or 0) == true
        end
        if ark.story.start_entry then return ark.story.start_entry(eid) == true end
        return false
    end,
    set_modifier = function(ctx, a)
        if not ark.modes then return false end
        local mid = a.modifier_id or a.id
        if type(mid) ~= "string" or mid == "" then return false end
        local enable = a.enabled ~= false and a.op ~= "disable_modifier"
        if enable and ark.modes.enable_modifier then
            local ok = ark.modes.enable_modifier(mid)
            if ok then ctx.modifiers[mid] = true end
            return ok == true
        elseif not enable and ark.modes.disable_modifier then
            ctx.modifiers[mid] = nil
            return ark.modes.disable_modifier(mid) == true
        end
        return false
    end
}
ops.play_song = ops.jump_song
ops.start_story = ops.jump_story
ops.enable_modifier = ops.set_modifier
ops.disable_modifier = ops.set_modifier

local function marker(ctx, a)
    local name = key(ctx, "marker", a.name)
    if not name then return false end
    local create = a.op == "write_file" or a.op == "create_marker"
    return ark.storage.set_bool(name, create) and ark.storage.save()
end
ops.write_file, ops.create_marker, ops.clear_file, ops.delete_marker = marker, marker, marker, marker
for name, setter in pairs(switches) do
    ops[name] = function(ctx, a)
        local enabled = a.enabled
        if enabled == nil then enabled = a.visible end
        if enabled == nil then enabled = a.value end
        local val = (enabled ~= false and enabled ~= 0)
        if setter and setter(val) then
            if ctx.dirty_switches then ctx.dirty_switches[name] = true end
            return true
        end
        return false
    end
end

local function actions(ctx, list, run, elapsed)
    if type(list) ~= "table" then return end
    for _, a in ipairs(list) do
        if type(a) == "table" and type(a.op) == "string" and check(ctx, a.conditions, run) then
            local fn = ops[a.op]
            local ok, done
            if fn then ok, done = pcall(fn, ctx, a, elapsed) end
            if not (ok and done) and not ctx.reported[a.op] then
                ctx.reported[a.op] = true
                ark.log("warn", "SpecialScene " .. ctx.song .. " action unavailable: " .. a.op
                    .. (ok == false and (" (" .. tostring(done) .. ")") or ""))
            end
        end
    end
end

local function reset(ctx)
    for _, handle in pairs(ctx.layers) do if ui.is_valid(handle) then ui.remove(handle) end end
    for _, handle in ipairs(ctx.videos) do if ui.is_valid(handle) then ui.remove(handle) end end
    for path in pairs(ctx.sounds) do ark.audio.stop_sfx_file(path) end
    if ark.modes and ark.modes.disable_modifier then
        for mid in pairs(ctx.modifiers) do ark.modes.disable_modifier(mid) end
    end
    if ctx.dirty_switches then
        for name in pairs(ctx.dirty_switches) do
            local setter = switches[name]
            if setter then pcall(setter, switch_defaults[name]) end
        end
        ctx.dirty_switches = {}
    end
    if ctx.dirty_shader and gfx and gfx.clear_screen_shader then
        pcall(gfx.clear_screen_shader)
        ctx.dirty_shader = false
    end
    ctx.layers, ctx.videos, ctx.sounds, ctx.modifiers = {}, {}, {}, {}
    ctx.flags, ctx.fired, ctx.uniform_anims = {}, {}, {}
end

local function manifest(song)
    local raw = ark.vfs.read_song_text(song, "specialscene.json") or ark.vfs.read_song_text(song, "specialscene")
    if not raw then return end
    local doc = ark.json.decode(raw)
    if type(doc) ~= "table" or (doc.version ~= nil and doc.version ~= 1) then return end
    if doc.scenes then
        if type(doc.scenes) ~= "table" or #doc.scenes ~= 1 then return end
        doc = doc.scenes[1]
    end
    if type(doc) == "table" and (doc.id == nil or doc.id == song) then return doc end
end

-- `before_start` transition hook via SongSelect launch interception
if ark.play and ark.play.on_before_launch then
    before_start_hook_id = ark.play.on_before_launch(function(req)
        if ark.get_sandbox_mode() ~= "offline" or type(req) ~= "table" or not req.song_id then return end
        local spec = manifest(req.song_id)
        if not spec or type(spec.before_start) ~= "table" then return end
        local ctx = {song = req.song_id, difficulty = req.difficulty or 0, spec = spec,
            layers = {}, videos = {}, sounds = {}, modifiers = {}, flags = {},
            fired = {}, reported = {}, uniform_anims = {}, dirty_switches = {}, dirty_shader = false}
        if check(ctx, spec.before_start_conditions, req) then
            actions(ctx, spec.before_start, req, 0)
        end
    end)
end

-- Capture official/offline result snapshot for `after_result`
if ark.play and ark.play.on_result then
    ark.play.on_result(function(res)
        if pending_after_result and type(res) == "table" then
            pending_after_result.result = res
        end
    end)
end

local function activate_game_scene(root)
    if not root or root == 0 or ark.get_sandbox_mode() ~= "offline" then return false end
    if active and active.scene and active.scene.root == root then
        pending_game_root = 0
        return true
    end
    local scene = ark.game.get_scene(root)
    local song = scene and scene.chart and scene.chart.song_id
    if not song or song == "" then
        -- On Android GameLoadingScene calls GameScene::onEnter() before GameScene::init()
        -- finishes loading the chart; remember root and activate on on_scene_init / first frame.
        pending_game_root = root
        return false
    end
    pending_game_root = 0
    local spec = manifest(song)
    if not spec then return false end
    local ctx = {song = song, difficulty = scene.chart.difficulty or 0, scene = scene, spec = spec,
        layers = {}, videos = {}, sounds = {}, modifiers = {}, flags = {}, fired = {}, reported = {},
        events = {}, uniform_anims = {}, dirty_switches = {}, dirty_shader = false,
        before_finish_fired = false, last = -math.huge}
    if not check(ctx, spec.conditions, scene.state) then return false end
    local seen_key = key(ctx, "seen", "scene")
    if seen_key and ark.storage.get_bool(seen_key, false) then
        if spec.repeatable ~= 1 and spec.repeatable ~= true then return false end
        if not check(ctx, spec.replay_conditions, scene.state) then return false end
    end
    if type(spec.events) == "table" then
        for index, event in ipairs(spec.events) do
            if type(event) == "table" then
                local time = event.at_ms or event.time_ms
                if math.type(time) == "integer" then
                    ctx.events[#ctx.events + 1] = {time = time, index = index, event = event}
                end
            end
        end
        table.sort(ctx.events, function(a, b)
            if a.time == b.time then return a.index < b.index end
            return a.time < b.time
        end)
    end
    active = ctx
    if seen_key then
        ark.storage.set_bool(seen_key, true)
        ark.storage.save()
    end
    if check(ctx, spec.on_setup_conditions, scene.state) then actions(ctx, spec.on_setup, scene.state, 0) end
    return true
end

if ark.events.on_scene_init then
    ark.events.on_scene_init(function(name, root)
        if name == "GameScene" then
            activate_game_scene(root)
        end
    end)
end

ark.events.on_scene_enter(function(name, root)
    if name == "NormalGameResultScene" or name == "CourseGameResultScene" or name == "WorldGameResultScene" then
        if pending_after_result and ark.Results and ark.Results.Result and ark.Results.Result.valid then
            pending_after_result.result = pending_after_result.result or {
                score = ark.Results.Result.score,
                max_combo = ark.Results.Result.max_combo,
                pure = ark.Results.Result.pure,
                far = ark.Results.Result.far,
                lost = ark.Results.Result.lost,
                clear_type = ark.Results.Result.clear_type,
                grade = ark.Results.Result.grade
            }
        end
        return
    end
    if name ~= "GameScene" then return end
    activate_game_scene(root)
end)

ark.events.on_frame(function(_, run)
    if not active and pending_game_root ~= 0 then
        activate_game_scene(pending_game_root)
    end
    local ctx = active
    if not ctx or run.paused then return end
    if run.finished then
        if not ctx.before_finish_fired and type(ctx.spec.before_finish) == "table" then
            ctx.before_finish_fired = true
            if check(ctx, ctx.spec.before_finish_conditions, run) then
                actions(ctx, ctx.spec.before_finish, run, 0)
            end
        end
        return
    end
    local now = ark.game.get_chart_time_ms()
    if now < ctx.last then
        reset(ctx)
        gfx.clear_screen_shader()
        if check(ctx, ctx.spec.on_setup_conditions, run) then actions(ctx, ctx.spec.on_setup, run, 0) end
    end
    for _, entry in ipairs(ctx.events) do
        if entry.time > now then break end
        local event = entry.event
        if not ctx.fired[entry.index] and check(ctx, event.conditions, run) then
            ctx.fired[entry.index] = true
            local elapsed = now < ctx.last and (now - entry.time) or 0
            actions(ctx, event.actions or {event}, run, elapsed)
        end
    end
    if #ctx.uniform_anims > 0 then tick_uniform_anims(ctx, now) end
    ctx.last = now
end)

ark.events.on_scene_exit(function(name, root)
    if (name == "NormalGameResultScene" or name == "CourseGameResultScene" or name == "WorldGameResultScene")
        and pending_after_result then
        local pending = pending_after_result
        pending_after_result = nil
        if type(pending.spec.after_result) == "table"
            and check(pending, pending.spec.after_result_conditions, pending.result or {}) then
            actions(pending, pending.spec.after_result, pending.result or {}, 0)
        end
        return
    end
    if name == "GameScene" and pending_game_root == root then
        pending_game_root = 0
    end
    local ctx = active
    if name ~= "GameScene" or not ctx or ctx.scene.root ~= root then return end
    local state = ark.game.get_state()
    if state and state.finished then
        if not ctx.before_finish_fired and type(ctx.spec.before_finish) == "table"
            and check(ctx, ctx.spec.before_finish_conditions, state) then
            ctx.before_finish_fired = true
            actions(ctx, ctx.spec.before_finish, state, 0)
        end
        if check(ctx, ctx.spec.on_finish_conditions, state) then
            actions(ctx, ctx.spec.on_finish, state, 0)
        end
        if type(ctx.spec.after_result) == "table" then
            local saved_flags = {}
            for k, v in pairs(ctx.flags) do saved_flags[k] = v end
            pending_after_result = {song = ctx.song, difficulty = ctx.difficulty, spec = ctx.spec,
                layers = {}, videos = {}, sounds = {}, modifiers = {}, flags = saved_flags,
                fired = {}, reported = {}, uniform_anims = {}, dirty_switches = {}, dirty_shader = false,
                result = state}
        end
    end
    reset(ctx)
    active = nil
end)
