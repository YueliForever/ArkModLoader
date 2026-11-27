local prefix = "ark.special_challenge."
local chart = ark.chart_pipeline
local settings = ark.settings
local choices = {
    {"hidden", "下隐"}, {"flip", "天地翻转"},
    {"speed", "随机变速"}, {"finale", "最终挑战"}
}

settings.add_category("features", "功能", 20)
for _, option in ipairs(choices) do
    settings.add_toggle(prefix .. option[1], "features", option[2], "特殊挑战", {"关闭", "打开"}, 0)
end
settings.enable_native_page_injection(true)

-- Per-Mod Private Config UI (ark.mod_settings -> ModManager "配置")
local syncing_mod_cfg = false
if ark.mod_settings then
    ark.mod_settings.add_category("challenges", "特殊挑战", 10)
    for _, option in ipairs(choices) do
        local key = option[1]
        local label = option[2]
        ark.mod_settings.add_toggle(key, "challenges", label,
            "开启特殊挑战效果（整局自动标记 NOT SAVED）", {"关闭", "打开"},
            settings.get_option(prefix .. key) or 0)
        ark.mod_settings.on_change(key, function(_, idx)
            if syncing_mod_cfg then return end
            syncing_mod_cfg = true
            settings.set_option(prefix .. key, idx)
            if key == "finale" and idx == 1 then
                for i = 1, 3 do
                    settings.set_option(prefix .. choices[i][1], 0)
                    ark.mod_settings.set_option(choices[i][1], 0)
                end
            elseif key ~= "finale" and idx == 1 and settings.get_option(prefix .. "finale") == 1 then
                settings.set_option(prefix .. key, 0)
                ark.mod_settings.set_option(key, 0)
            end
            syncing_mod_cfg = false
        end)
        settings.on_change(prefix .. key, function(_, idx)
            if syncing_mod_cfg then return end
            syncing_mod_cfg = true
            ark.mod_settings.set_option(key, idx)
            syncing_mod_cfg = false
        end)
    end
end

local function enabled(name)
    return settings.get_option(prefix .. name) == 1
end

local function can_apply()
    if ark.get_sandbox_mode() ~= "offline" then return false end
    local state = ark.game.get_not_saved_state()
    return state.builders_hooked == 5 and state.online_eligible_hooked and state.normal_submit_hooked
end

settings.on_change(prefix .. "finale", function(_, index)
    if index ~= 1 then return end
    for i = 1, 3 do settings.set_option(prefix .. choices[i][1], 0) end
end)
for i = 1, 3 do
    local id = prefix .. choices[i][1]
    settings.on_change(id, function(_, index)
        if index == 1 and enabled("finale") then settings.set_option(id, 0) end
    end)
end

local schedules = {
    arghena = {
        hidden = {{12700, 22000}, {54500, 64200}, {112400, 121000}, {145300, 150300}},
        speed = {{23200, 33600}, {74000, 82700}, {121100, 129600}},
        flip = {{34300, 43600}, {64700, 72000}, {98400, 101000}, {132200, 137200}}
    },
    cataclysmcry = {
        hidden = {{28800, 36750}, {76200, 92100}, {137800, 145600}, {163000, 165900}},
        speed = {{21000, 28700}, {65500, 72400}, {92200, 106500}, {158900, 162000}},
        flip = {{8800, 13000}, {57100, 65400}, {115000, 119980}, {154800, 157900}}
    },
    rivenpilgrim = {
        hidden = {{13100, 23800}, {66600, 77200}, {109200, 114400}, {141200, 146400}},
        speed = {{29200, 45100}, {98600, 103700}, {146500, 149200}},
        flip = {{45200, 55900}, {77300, 86600}, {120200, 125100}}
    },
    un = {
        hidden = {{21500, 31300}, {60000, 69100}, {120100, 130100}},
        speed = {{39400, 53900}, {94400, 103300}, {134500, 144200}},
        flip = {{3600, 8400}, {82800, 93100}, {146700, 151700}}
    }
}
local un_exclusions = {{0, 3600}, {8000, 9000}, {19000, 21000}, {33700, 36300},
    {103200, 104800}, {109000, 110000}, {125000, 133800}, {160000, 162400}}

local function finale_schedule(song, length_ms)
    if schedules[song] then return schedules[song] end
    local result = {}
    local audio_ms = song ~= "" and ark.audio.get_length_ms(song) or 0
    local ratio = math.max(0, audio_ms > 0 and audio_ms or length_ms) / 150300
    for kind, ranges in pairs(schedules.arghena) do
        local scaled = {}
        for i, span in ipairs(ranges) do
            scaled[i] = {math.floor(span[1] * ratio + 0.5), math.floor(span[2] * ratio + 0.5)}
        end
        result[kind] = scaled
    end
    return result
end

local function contains(spans, time)
    for _, span in ipairs(spans) do
        if time >= span[1] and time <= span[2] then return true end
    end
    return false
end

local function timing_events(data, schedule)
    local base = data.base_timing
    if not base[1] then return {} end
    -- Pre-sort and merge overlapping arc ranges once so each event resolves in O(log N)
    -- instead of scanning all arcs per phase (prevents Lua watchdog hits on arc-heavy charts).
    local arcs = {}
    for _, span in ipairs(data.arc_ranges or {}) do
        if span[2] > span[1] then arcs[#arcs + 1] = {span[1], span[2]} end
    end
    table.sort(arcs, function(a, b)
        if a[1] == b[1] then return a[2] < b[2] end
        return a[1] < b[1]
    end)
    local merged = {}
    for _, span in ipairs(arcs) do
        local last = merged[#merged]
        if last and span[1] < last[2] then
            if span[2] > last[2] then last[2] = span[2] end
        else
            merged[#merged + 1] = {span[1], span[2]}
        end
    end
    local function push_out_of_arcs(time)
        local lo, hi = 1, #merged
        while lo <= hi do
            local mid = (lo + hi) // 2
            local span = merged[mid]
            if time <= span[1] then
                hi = mid - 1
            elseif time >= span[2] then
                lo = mid + 1
            else
                return span[2]
            end
        end
        return time
    end

    local events = {}
    local function append(time, speed, skip_exclusions)
        time = math.floor(push_out_of_arcs(time))
        if skip_exclusions and contains(un_exclusions, time) then return end
        local low, high = 1, #base
        while low < high do
            local mid = (low + high + 1) // 2
            if base[mid].time_ms <= time then low = mid else high = mid - 1 end
        end
        local source = base[low]
        events[#events + 1] = {time_ms = time, group = 0, bpm = source.bpm, beats = source.beats, speed = speed}
    end
    local function speed_at(offset)
        return math.max(1, math.min(6.5, data.scroll_factor + offset))
    end
    if schedule then
        for _, span in ipairs(schedule.speed) do
            append(span[1], speed_at(-1))
            append(span[2], data.scroll_factor)
        end
    elseif base[1].bpm > 0 and base[1].beats > 0 then
        local period = 60000 / base[1].bpm * base[1].beats
        local deltas = {0, -0.5, -1, -0.5}
        for phase = 0, 299 do
            local time = phase * period
            if time > 2147483647 then break end
            append(time, speed_at(deltas[phase % 4 + 1]), data.song_id == "un")
        end
    end
    return events
end

local prepared
chart.sky_ranges(function(data)
    prepared = nil
    if not can_apply() then return end
    if not enabled("finale") then return enabled("flip") end
    local schedule = finale_schedule(data.song_id, data.duration_ms)
    prepared = {song_id = data.song_id, schedule = schedule}
    local strict = {}
    for _, span in ipairs(schedule.flip) do
        if span[2] - span[1] > 1 then strict[#strict + 1] = {span[1] + 1, span[2] - 1} end
    end
    return strict
end)

local modifications_pending = false
chart.on_chart_build(function(data)
    modifications_pending = false
    if not can_apply() then return end
    local finale, hidden, speed, flip = enabled("finale"), enabled("hidden"), enabled("speed"), enabled("flip")
    if not (finale or hidden or speed or flip) then return end
    local schedule
    if finale then
        schedule = prepared and prepared.song_id == data.song_id and prepared.schedule
            or finale_schedule(data.song_id, data.duration_ms)
    end
    prepared = nil
    modifications_pending = true
    local result = {not_saved = true}
    if hidden or finale then
        result.lower_hidden = {start_z = 0, end_z = -8700, arc_floor = 0.2}
        if schedule then result.lower_hidden.time_ranges = schedule.hidden end
    end
    if speed or finale then result.timing_events = timing_events(data, schedule) end
    return result
end)

ark.events.on_scene_enter(function(name)
    if name ~= "GameScene" then return end
    if can_apply() and (modifications_pending or enabled("hidden") or enabled("flip")
        or enabled("speed") or enabled("finale")) then
        ark.game.set_not_saved(true)
    end
    modifications_pending = false
end)
