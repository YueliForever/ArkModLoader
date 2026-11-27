local owner = "ark.ext_notes"
local input = ark.input_pipeline
local chart_pipe = ark.chart_pipeline

local flick_volume_enabled = false
if ark.storage and ark.storage.get_bool then
    flick_volume_enabled = ark.storage.get_bool("flick_3d_volume", false)
end

if ark.mod_settings then
    ark.mod_settings.add_category("flick", "Flick 渲染", 10)
    ark.mod_settings.add_toggle("flick_3d_volume", "flick", "3D 立体厚边体积",
        "为 3D 纹理 Flick 绘制立体厚边体积（默认关闭）",
        {"关闭", "开启"}, flick_volume_enabled and 1 or 0)
    if ark.mod_settings.on_change then
        ark.mod_settings.on_change("flick_3d_volume", function(_, opt)
            flick_volume_enabled = (opt == 1)
            if ark.storage and ark.storage.set_bool then
                ark.storage.set_bool("flick_3d_volume", flick_volume_enabled)
                if ark.storage.save then ark.storage.save() end
            end
        end)
    end
end

local function finite(value)
    local n = tonumber(value)
    if n and n == n and math.abs(n) < math.huge then return n end
end

local function trim(s)
    return (s:gsub("^%s+", ""):gsub("%s+$", ""))
end

local function split_csv(s)
    local out = {}
    local start = 1
    local depth = 0
    for i = 1, #s + 1 do
        local ch = i <= #s and s:sub(i, i) or ","
        if ch == "(" or ch == "[" then
            depth = depth + 1
        elseif ch == ")" or ch == "]" then
            depth = depth - 1
        elseif ch == "," and depth == 0 then
            out[#out + 1] = trim(s:sub(start, i - 1))
            start = i + 1
        end
    end
    return out
end

-- Exact Arcaea arc easing evaluation for X and Y factors
local HALF_PI = math.pi * 0.5
local function ease_1d(tag, u)
    if tag == "si" then return math.sin(u * HALF_PI) end
    if tag == "so" then return 1.0 - math.cos(u * HALF_PI) end
    if tag == "b" then return u * u * (3.0 - 2.0 * u) end
    return u
end

local function eval_arc_ease(ease, u)
    if u <= 0.0 then return 0.0, 0.0 end
    if u >= 1.0 then return 1.0, 1.0 end
    if ease == "b" then
        local b = ease_1d("b", u)
        return b, b
    elseif ease == "si" then
        return ease_1d("si", u), u
    elseif ease == "so" then
        return ease_1d("so", u), u
    elseif ease == "sisi" then
        return ease_1d("si", u), ease_1d("si", u)
    elseif ease == "siso" then
        return ease_1d("si", u), ease_1d("so", u)
    elseif ease == "sosi" then
        return ease_1d("so", u), ease_1d("si", u)
    elseif ease == "soso" then
        return ease_1d("so", u), ease_1d("so", u)
    end
    return u, u
end

-- Legacy `arc(..., hold)` / `arc(..., hold_<id>)` preprocessor (exact archold_pairing.h parity)
local function parse_hold_tag(arctype)
    if arctype == "hold" then return true, -1 end
    local digits = arctype:match("^hold_(%d+)$")
    if not digits then return false, -1 end
    local id = tonumber(digits)
    if not id or id > 2147483647 then return false, -1 end
    return true, math.floor(id)
end

local function preprocess_legacy_aff(aff_text)
    if type(aff_text) ~= "string" then return nil end
    if not aff_text:find(",hold)", 1, true) and not aff_text:find(",hold_", 1, true) then
        return nil
    end

    local lines = {}
    for line in (aff_text .. "\n"):gmatch("(.-)\n") do
        lines[#lines + 1] = (line:gsub("\r$", ""))
    end
    -- Remove synthetic trailing empty line added by concatenation when input ended with \n
    if aff_text:sub(-1) == "\n" and #lines > 0 and lines[#lines] == "" then
        lines[#lines] = nil
    end

    local in_body = false
    local cur_group = 0
    local next_group = 1
    local boundaries = {}

    for idx, raw in ipairs(lines) do
        local s = trim(raw)
        if not in_body then
            if s == "-" then in_body = true end
        elseif s == "};" or s == "}" then
            cur_group = 0
        elseif s:sub(1, 12) == "timinggroup(" then
            cur_group = next_group
            next_group = next_group + 1
        elseif s:sub(1, 4) == "arc(" then
            local lp = s:find("(", 1, true)
            local rp = lp and s:find(")", lp + 1, true) or nil
            if lp and rp and rp > lp then
                local args = split_csv(s:sub(lp + 1, rp - 1))
                if #args >= 10 then
                    local ok_tag, hold_id = parse_hold_tag(args[10])
                    if ok_tag then
                        local t1 = math.tointeger(tonumber(args[1]))
                        local t2 = math.tointeger(tonumber(args[2]))
                        local x1, x2 = finite(args[3]), finite(args[4])
                        local ease = args[5] or "s"
                        local y1, y2 = finite(args[6]), finite(args[7])
                        if t1 and t2 and x1 and x2 and y1 and y2 then
                            boundaries[#boundaries + 1] = {
                                line_idx = idx,
                                group = cur_group,
                                t1 = t1, t2 = t2,
                                x1 = x1, x2 = x2,
                                y1 = y1, y2 = y2,
                                ease = ease,
                                id = hold_id,
                                args = args,
                            }
                        end
                    end
                end
            end
        end
    end

    if #boundaries == 0 then return nil end

    local function same_period(a, b)
        return a.group == b.group and a.t1 == b.t1 and a.t2 == b.t2
            and math.abs(a.y1 - b.y1) <= 0.001 and math.abs(a.y2 - b.y2) <= 0.001
    end

    local used = {}
    local replacements = {}
    local drop_line = {}
    local pair_seq = 0

    for i = 1, #boundaries do
        local bi = boundaries[i]
        if not used[i] and bi.t2 > bi.t1 then
            local cands = {}
            for j = i, #boundaries do
                local bj = boundaries[j]
                if not used[j] and same_period(bi, bj) and bi.id == bj.id then
                    cands[#cands + 1] = j
                end
            end
            for _, idx_c in ipairs(cands) do used[idx_c] = true end
            if #cands == 2 then
                local a, b = boundaries[cands[1]], boundaries[cands[2]]
                if a.x1 > b.x1 or (a.x1 == b.x1 and a.x2 > b.x2) then
                    a, b = b, a
                end
                if a.x2 <= b.x2 + 0.001 then
                    pair_seq = pair_seq + 1
                    local tag = (a.id >= 0) and ("hold_" .. tostring(a.id)) or ("p" .. tostring(pair_seq))
                    replacements[a.line_idx] = string.format(
                        "archold(%d,%d,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s);",
                        a.t1, a.t2, a.args[3], a.args[4], a.args[6], a.args[7],
                        b.args[3], b.args[4], b.args[6], b.args[7], a.ease, b.ease, tag)
                    drop_line[b.line_idx] = true
                end
            end
        end
    end

    -- Ensure no raw `arc(..., hold[_id])` ever reaches native AffParse unhandled
    for _, b in ipairs(boundaries) do
        if not replacements[b.line_idx] and not drop_line[b.line_idx] then
            if b.t2 > b.t1 then
                local tag = (b.id >= 0) and ("hold_" .. tostring(b.id)) or ""
                if tag ~= "" then
                    replacements[b.line_idx] = string.format(
                        "archold(%d,%d,%s,%s,%s,%s,%s);",
                        b.t1, b.t2, b.args[3], b.args[4], b.args[6], b.args[7], tag)
                else
                    replacements[b.line_idx] = string.format(
                        "archold(%d,%d,%s,%s,%s,%s);",
                        b.t1, b.t2, b.args[3], b.args[4], b.args[6], b.args[7])
                end
            else
                -- Zero-length degenerate hold boundary -> fall back to benign skyline
                local a = b.args
                replacements[b.line_idx] = string.format(
                    "arc(%s,%s,%s,%s,%s,%s,%s,%s,%s,true);",
                    a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9])
            end
        end
    end

    local out = {}
    for idx, line in ipairs(lines) do
        if not drop_line[idx] then
            out[#out + 1] = replacements[idx] or line
        end
    end
    return table.concat(out, "\n") .. "\n"
end

-- Custom Note Parsers: Flick, LongNote, LongHold, ArcHold
local function parse_flick(event)
    local args = event.args
    if #args ~= 5 then return end
    local time = math.tointeger(tonumber(args[1]))
    local x1, x2, y = finite(args[2]), finite(args[3]), finite(args[4])
    local direction = args[5]
    if not time or time < -2147483648 or time >= 2147483647 or not x1 or not x2 or not y
        or (direction ~= "left" and direction ~= "right") then return end
    local lo, hi = math.min(x1, x2), math.max(x1, x2)
    local left, right, height = lo * 850 - 425, hi * 850 - 425, y * 550 + 2
    if math.abs(left) >= 2147483520 or math.abs(right) >= 2147483520
        or math.abs(height) >= 2147483520 then return end
    local center = lo + (hi - lo) / 2
    return {type = "flick_" .. direction, time_ms = time, x = center, y = y,
        hitbox = {plane = "xy", min_x = left, max_x = right, min_v = height - 250,
            max_v = height + 250, depth = 0}}
end

local function clamp_lane_index(v)
    local n = math.tointeger(tonumber(v))
    if not n then return nil end
    if n < 0 then n = 0 elseif n > 5 then n = 5 end
    return n
end

local function parse_longnote(event)
    local args = event.args
    if #args ~= 3 then return end
    local l1, l2 = clamp_lane_index(args[1]), clamp_lane_index(args[2])
    local time = math.tointeger(tonumber(args[3]))
    if not l1 or not l2 or not time or time < -2147483648 or time >= 2147483647 then return end
    local lo, hi = math.min(l1, l2), math.max(l1, l2)
    local min_x = (lo - 3.0) * 425.0
    local max_x = (hi - 2.0) * 425.0
    return {
        type = "longnote",
        time_ms = time,
        lane = lo,
        hitbox = {plane = "xz", min_x = min_x, max_x = max_x, min_v = -500.0, max_v = 500.0, depth = 0.0}
    }
end

local function parse_longhold(event)
    local args = event.args
    if #args ~= 4 then return end
    local l1, l2 = clamp_lane_index(args[1]), clamp_lane_index(args[2])
    local t1 = math.tointeger(tonumber(args[3]))
    local t2 = math.tointeger(tonumber(args[4]))
    if not l1 or not l2 or not t1 or not t2 or t2 <= t1 then return end
    local lo, hi = math.min(l1, l2), math.max(l1, l2)
    local min_x = (lo - 3.0) * 425.0
    local max_x = (hi - 2.0) * 425.0
    return {
        type = "longhold",
        time_ms = t1,
        end_ms = t2,
        lane = lo,
        hitbox = {plane = "xz", min_x = min_x, max_x = max_x, min_v = -500.0, max_v = 500.0, depth = 0.0}
    }
end

local function evaluate_wide_tap(ctx)
    local delta = ctx.delta_ms or 0
    local dt = math.abs(delta)
    local early_late = (delta < 0) and 1 or ((delta > 0) and 2 or 0)
    -- Matches native kTapSettle (0x79A198): <=25 MAX_PURE(0), <=50 PURE(1), <=100 FAR(2), <=120 LOST(3)
    if dt <= 25 then return {judge_type = 0, early_late = early_late, consume_touch = true} end
    if dt <= 50 then return {judge_type = 1, early_late = early_late, consume_touch = true} end
    if dt <= 100 then return {judge_type = 2, early_late = early_late, consume_touch = true} end
    if dt <= 120 then return {judge_type = 3, early_late = early_late, consume_touch = true} end
    return nil
end

-- Exact legacy archold_hitbox.h constants (horizontal 106px, vertical 310px, 120ms lead-in)
local K_ARCHOLD_X_MARGIN = 106.0
local K_ARCHOLD_Y_MARGIN = 310.0
local K_ARCHOLD_WINDOW_MS = 120

-- ArcHold (`archold(t1, t2, x1, x2, y1, y2[, hold_id])` AND paired 13-arg form)
local paired_archold_specs = {}
local legacy_archold_periods = {}
local archold_bands = {}
local archold_bands_ready = false
local archold_feedback = {}
local reset_archold_on_next_parse = true
local last_archold_line = 0

local function clear_archold_specs()
    paired_archold_specs = {}
    legacy_archold_periods = {}
    archold_bands = {}
    archold_bands_ready = false
end

local function reset_archold_parse_state_if_needed(line)
    if reset_archold_on_next_parse or (line > 0 and line <= last_archold_line) then
        clear_archold_specs()
        archold_feedback = {}
        reset_archold_on_next_parse = false
    end
    if line > 0 then last_archold_line = line end
end

local function archold_period_key(group, note_type, t1, t2)
    return group .. ":" .. note_type .. ":" .. t1 .. ":" .. t2
end

local function parse_archold(event)
    local args = event.args
    local n = #args
    local group = event.timing_group or 0
    local line = tonumber(event.line) or 0
    if n == 13 then
        local t1 = math.tointeger(tonumber(args[1]))
        local t2 = math.tointeger(tonumber(args[2]))
        local ax1, ax2 = finite(args[3]), finite(args[4])
        local ay1, ay2 = finite(args[5]), finite(args[6])
        local bx1, bx2 = finite(args[7]), finite(args[8])
        local by1, by2 = finite(args[9]), finite(args[10])
        local ease_a = tostring(args[11] or "s")
        local ease_b = tostring(args[12] or "s")
        local tag = tostring(args[13] or "p")
        if not t1 or not t2 or t2 <= t1 or not ax1 or not ax2 or not ay1 or not ay2
            or not bx1 or not bx2 or not by1 or not by2 then return end
        reset_archold_parse_state_if_needed(line)
        local wax1, wax2 = ax1 * 850.0 - 425.0, ax2 * 850.0 - 425.0
        local way1, way2 = ay1 * 550.0 + 2.0, ay2 * 550.0 + 2.0
        local wbx1, wbx2 = bx1 * 850.0 - 425.0, bx2 * 850.0 - 425.0
        local wby1, wby2 = by1 * 550.0 + 2.0, by2 * 550.0 + 2.0
        local key = archold_period_key(group, "archold_p:" .. tag, t1, t2)
        key = "archold_p:" .. key .. ":" .. line
        local spec = {
            t1 = t1, t2 = t2, group = group, paired = true,
            wax1 = wax1, wax2 = wax2, way1 = way1, way2 = way2,
            wbx1 = wbx1, wbx2 = wbx2, wby1 = wby1, wby2 = wby2,
            ease_a = ease_a, ease_b = ease_b,
        }
        paired_archold_specs[key] = spec
        archold_bands[#archold_bands + 1] = spec
        archold_bands_ready = false
        local min_x = math.min(wax1, wax2, wbx1, wbx2) - K_ARCHOLD_X_MARGIN
        local max_x = math.max(wax1, wax2, wbx1, wbx2) + K_ARCHOLD_X_MARGIN
        local min_y = math.min(way1, way2, wby1, wby2) - K_ARCHOLD_Y_MARGIN
        local max_y = math.max(way1, way2, wby1, wby2) + K_ARCHOLD_Y_MARGIN
        return {
            type = key,
            time_ms = t1, end_ms = t2,
            x = (ax1 + bx1) * 0.5, x_end = (ax2 + bx2) * 0.5,
            y = (ay1 + by1) * 0.5, y_end = (ay2 + by2) * 0.5,
            hitbox = {plane = "xy", min_x = min_x, max_x = max_x, min_v = min_y, max_v = max_y, depth = 0}
        }
    end

    if n < 6 or n > 7 then return end
    local t1 = math.tointeger(tonumber(args[1]))
    local t2 = math.tointeger(tonumber(args[2]))
    local x1, x2 = finite(args[3]), finite(args[4])
    local y1, y2 = finite(args[5]), finite(args[6])
    local hold_id = args[7] or ""
    if not t1 or not t2 or t2 <= t1 or not x1 or not x2 or not y1 or not y2 then return end
    reset_archold_parse_state_if_needed(line)
    local wx1, wx2 = x1 * 850 - 425, x2 * 850 - 425
    local wy1, wy2 = y1 * 550 + 2, y2 * 550 + 2
    local note_type = hold_id ~= "" and ("archold:" .. hold_id) or "archold"
    local spec = {t1 = t1, t2 = t2, wx1 = wx1, wx2 = wx2, wy1 = wy1, wy2 = wy2}
    local key = archold_period_key(group, note_type, t1, t2)
    local period = legacy_archold_periods[key]
    if not period then
        period = {group = group, named = hold_id ~= ""}
        legacy_archold_periods[key] = period
    end
    period[#period + 1] = spec
    archold_bands_ready = false
    local min_x, max_x = math.min(wx1, wx2) - K_ARCHOLD_X_MARGIN, math.max(wx1, wx2) + K_ARCHOLD_X_MARGIN
    local min_y, max_y = math.min(wy1, wy2) - K_ARCHOLD_Y_MARGIN, math.max(wy1, wy2) + K_ARCHOLD_Y_MARGIN
    return {type = note_type,
        time_ms = t1, end_ms = t2, x = x1, x_end = x2, y = y1, y_end = y2,
        hitbox = {plane = "xy", min_x = min_x, max_x = max_x, min_v = min_y, max_v = max_y, depth = 0}}
end

local function sample_archold_band(spec, time_ms, mirror)
    local u = math.max(0.0, math.min(1.0, (time_ms - spec.t1) / (spec.t2 - spec.t1)))
    local uax, uay = eval_arc_ease(spec.ease_a, u)
    local ubx, uby = eval_arc_ease(spec.ease_b, u)
    local ax = u == 1 and spec.wax2 or spec.wax1 + (spec.wax2 - spec.wax1) * uax
    local ay = u == 1 and spec.way2 or spec.way1 + (spec.way2 - spec.way1) * uay
    local bx = u == 1 and spec.wbx2 or spec.wbx1 + (spec.wbx2 - spec.wbx1) * ubx
    local by = u == 1 and spec.wby2 or spec.wby1 + (spec.wby2 - spec.wby1) * uby
    if mirror then return -bx, by, -ax, ay end
    return ax, ay, bx, by
end

local function prepare_archold_bands()
    if archold_bands_ready then return end
    archold_bands_ready = true
    local bands = {}
    for _, spec in ipairs(archold_bands) do bands[#bands + 1] = spec end
    for _, period in pairs(legacy_archold_periods) do
        local paired = period.named and #period == 2
        for i, a in ipairs(period) do
            if paired and i == 2 then
                a.band = period[1].band
            else
                local b = paired and period[2] or a
                local pad = paired and 0.0 or 95.0
                local band = {
                    t1 = a.t1, t2 = a.t2, group = period.group, paired = paired,
                    wax1 = a.wx1 - pad, wax2 = a.wx2 - pad, way1 = a.wy1, way2 = a.wy2,
                    wbx1 = b.wx1 + pad, wbx2 = b.wx2 + pad, wby1 = b.wy1, wby2 = b.wy2,
                }
                a.band = band
                bands[#bands + 1] = band
            end
        end
    end

    local starts, next_band, previous_band = {}, {}, {}
    for _, spec in ipairs(bands) do
        local key = spec.group .. ":" .. spec.t1
        local at = starts[key] or {}
        at[#at + 1] = spec
        starts[key] = at
    end
    for _, a in ipairs(bands) do
        local candidates = starts[a.group .. ":" .. a.t2]
        if candidates then
            for _, b in ipairs(candidates) do
                local same = a.wax2 == b.wax1 and a.way2 == b.way1
                    and a.wbx2 == b.wbx1 and a.wby2 == b.wby1
                local swapped = a.wax2 == b.wbx1 and a.way2 == b.wby1
                    and a.wbx2 == b.wax1 and a.wby2 == b.way1
                if same or swapped then
                    -- Ambiguous branches keep separate texture spans.
                    next_band[a] = next_band[a] == nil and b or false
                    previous_band[b] = previous_band[b] == nil and a or false
                end
            end
        end
    end
    table.sort(bands, function(a, b) return a.t1 < b.t1 end)
    for _, spec in ipairs(bands) do
        local predecessor = previous_band[spec]
        if predecessor and next_band[predecessor] == spec then
            spec.chain = predecessor.chain
            spec.chain.t2 = spec.t2
        else
            spec.chain = {t1 = spec.t1, t2 = spec.t2}
        end
    end
end

local function find_archold_band(note, group, t1, t2)
    local spec = paired_archold_specs[note.custom_type]
    if spec then return spec end
    local period = legacy_archold_periods[archold_period_key(group, note.custom_type, t1, t2)]
    if not period then return nil end
    for _, a in ipairs(period) do
        if math.abs(note.sky_x * 850 - 425 - a.wx1) < 0.001
            and math.abs(note.end_sky_x * 850 - 425 - a.wx2) < 0.001
            and math.abs(note.sky_y * 550 + 2 - a.wy1) < 0.001
            and math.abs(note.end_sky_y * 550 + 2 - a.wy2) < 0.001 then
            return a.band
        end
    end
end

local current_mirror = false

local function render_wide_ground_note(note)
    local box = note.hitbox
    if not box then return end
    local cx = (box.min_x + box.max_x) * 0.5
    if current_mirror then cx = -cx end
    -- Exact legacy arknotelib.cpp:1150 width (425 * span - 42.5) relative to 1-lane 382.5px note art
    local span = math.max(1.0, (box.max_x - box.min_x) / 425.0)
    local width_scale = (span - 0.1) / 0.9
    return {pos_x = cx, scale_x = note.scale_x * width_scale, judge_x = cx}
end

local function render_flick_feedback(note)
    local box = note.hitbox
    if not box then return {hidden = true} end
    local left, right = box.min_x, box.max_x
    local is_left = (note.custom_type == "flick_left")
    if current_mirror then
        left, right = -right, -left
        is_left = not is_left
    end
    -- Exact legacy flick_runtime.inc:302-303: feedback spawns at the arrow head (left/right edge)
    local head_x = is_left and left or right
    local y_px = (box.min_v + box.max_v) * 0.5
    return {hidden = true, judge_x = head_x, judge_y = y_px}
end

local function render_archold_feedback(note)
    local fb_key = tostring(note.custom_type or "archold") .. ":" ..
        tostring(note.note_time_ms or 0) .. ":" .. tostring(note.note_end_ms or 0)
    local fb = archold_feedback[fb_key]
    if fb then
        return {hidden = true, judge_x = fb.x, judge_y = fb.y}
    end
    local box = note.hitbox
    if box then
        local cx = (box.min_x + box.max_x) * 0.5
        if current_mirror then cx = -cx end
        return {hidden = true, judge_x = cx, judge_y = (box.min_v + box.max_v) * 0.5}
    end
    return {hidden = true}
end

ark.notes.register_type("flick", {
    -- Use a single Tap for score and expiry, as the legacy sidecar did. A
    -- synthetic skyline participates in native ArcTap rendering for chords.
    carrier = "tap",
    aff = {keyword = "flick", parse = parse_flick},
    -- Hide the stock Tap; the gesture owns input and the 3D sprites own visuals.
    render = render_flick_feedback,
    judgement = {early_ms = 100, late_ms = 100, evaluate = function() return nil end}
})

ark.notes.register_type("longnote", {
    carrier = "tap",
    aff = {keyword = "longnote", parse = parse_longnote},
    render = render_wide_ground_note,
    judgement = {early_ms = 120, late_ms = 120, evaluate = evaluate_wide_tap}
})

ark.notes.register_type("longhold", {
    carrier = "hold",
    aff = {keyword = "longhold", parse = parse_longhold},
    render = render_wide_ground_note,
    judgement = {early_ms = 100, late_ms = 100, evaluate = function() return nil end}
})

ark.notes.register_type("archold", {
    carrier = "hold",
    aff = {keyword = "archold", parse = parse_archold},
    -- Hide ground Hold carrier bar; ArcHold renders as textured 3D sky ribbons while tracking feedback/sparkles.
    render = render_archold_feedback,
    judgement = {early_ms = 120, late_ms = 100, evaluate = function() return nil end}
})

-- Directives, AFF Preprocessor & Designant Extended AST Mode
local chart_allowmemes = false
local pending_maya_groups = {}

if chart_pipe then
    if ark.get_sandbox_mode and ark.get_sandbox_mode() == "offline" and chart_pipe.set_extended_ast_mode then
        chart_pipe.set_extended_ast_mode(true)
    end
    if chart_pipe.on_aff_preprocess then
        chart_pipe.on_aff_preprocess(preprocess_legacy_aff, 10)
    end
    chart_pipe.register_directive("allowmemes", function(event)
        if #event.args == 0 then
            chart_allowmemes = true
            return {allowmemes = true}
        end
    end)
    if chart_pipe.on_timinggroup_attrs then
        chart_pipe.on_timinggroup_attrs(function(ev)
            if type(ev.raw) == "string" and (ev.raw == "maya" or ev.raw:find("_maya", 1, true) or ev.raw:find("maya_", 1, true)) then
                pending_maya_groups[ev.group_index] = true
            end
            return nil
        end)
    end
    if chart_pipe.on_chart_build then
        chart_pipe.on_chart_build(function(summary)
            if ark.get_sandbox_mode and ark.get_sandbox_mode() ~= "offline" then return nil end
            reset_archold_on_next_parse = true
            last_archold_line = 0
            chart_allowmemes = (summary.flags and summary.flags.allowmemes == true) or false
            local maya = pending_maya_groups
            pending_maya_groups = {}
            local song = summary.song_id ~= "" and ark.catalog and ark.catalog.get_song
                and ark.catalog.get_song(summary.song_id)
            if song and not song.is_custom then return nil end
            if next(maya) then return {maya_groups = maya} end
        end, 10)
    end
end

-- Exact legacy 3D Flick geometry (flick_model.h + flick_runtime.inc)
local K_HEAD_HEIGHT = 110.0
local K_HEAD_DEPTH = 30.0
local K_TAIL_HEIGHT = 52.0
local K_TAIL_DEPTH = 14.0
local K_HEAD_THICKNESS = 32.0
local K_TAIL_THICKNESS = 20.0

local function extrude_triangle(front, depth)
    local back = {
        {x = front[1].x, y = front[1].y, z = front[1].z - depth[1]},
        {x = front[2].x, y = front[2].y, z = front[2].z - depth[2]},
        {x = front[3].x, y = front[3].y, z = front[3].z - depth[3]},
    }
    local faces = {}
    for i = 1, 3 do
        local j = (i % 3) + 1
        faces[i] = {front[i], front[j], back[i], back[j]}
    end
    faces[4] = {back[1], back[2], back[3], back[3]}
    return faces
end

local function build_flick_geometry(left_px, right_px, is_left)
    local width = math.max(0.0, right_px - left_px)
    local half = width * 0.5
    local cap = width > 0.0 and math.min(106.0, width) or 106.0
    local a = width > 0.0 and (is_left and -half or (half - cap)) or (-cap * 0.5)
    local b = a + cap
    local tail_a = is_left and (-half + cap * 0.65) or -half
    local tail_b = is_left and half or (half - cap * 0.65)

    -- Cocos2d-x V3F_C4B_T2F_Quad vertex order: [1]=tl, [2]=bl, [3]=tr, [4]=br
    local head = {
        {x = a, y = K_HEAD_HEIGHT, z = -K_HEAD_DEPTH},
        {x = a, y = 0.0,           z = 0.0},
        {x = b, y = K_HEAD_HEIGHT, z = -K_HEAD_DEPTH},
        {x = b, y = 0.0,           z = 0.0},
    }
    local tail = {
        {x = tail_a, y = is_left and K_TAIL_HEIGHT or 0.0, z = is_left and -K_TAIL_DEPTH or 0.0},
        {x = tail_a, y = 0.0,                              z = 0.0},
        {x = tail_b, y = is_left and 0.0 or K_TAIL_HEIGHT, z = is_left and 0.0 or -K_TAIL_DEPTH},
        {x = tail_b, y = 0.0,                              z = 0.0},
    }
    local head_tri = {head[2], is_left and head[3] or head[1], head[4]}
    local head_body = extrude_triangle(head_tri, {K_HEAD_THICKNESS, K_HEAD_THICKNESS, K_HEAD_THICKNESS})
    local tail_tri = {tail[2], is_left and tail[1] or tail[3], tail[4]}
    local tail_body = extrude_triangle(tail_tri, {
        is_left and K_TAIL_THICKNESS or 0.0,
        K_TAIL_THICKNESS,
        is_left and 0.0 or K_TAIL_THICKNESS,
    })
    return {head = head, tail = tail, has_tail = width > 0.0, head_body = head_body, tail_body = tail_body}
end

local root, rules, areas = 0, {}, {}
local flick_base_boxes = {}
local flick_rigs = {}
local archold_rigs = {}
local current_dark_side = false
local dark_side_resolved = false
local flick_mesh_handle = 0
local archold_mesh_handle = 0

local function destroy_rig(rig)
    if rig and rig.root and rig.root ~= 0 and ark.ui and ark.ui.remove then
        pcall(ark.ui.remove, rig.root)
    end
end

local function clear_flick_rigs()
    for h, rig in pairs(flick_rigs) do
        destroy_rig(rig)
        flick_rigs[h] = nil
    end
end

local function clear_archold_rigs()
    for h, rig in pairs(archold_rigs) do
        destroy_rig(rig)
        archold_rigs[h] = nil
    end
end

local function can_render_textured_3d()
    local ui = ark.ui
    local gfx = ark.gfx
    return ui ~= nil and ui.tree ~= nil and ui.tree.create_container ~= nil
        and ui.create_sprite ~= nil and ui.set_anchor ~= nil and ui.set_camera_mask ~= nil
        and ui.set_position_3d ~= nil and ui.set_visible ~= nil and ui.remove ~= nil
        and gfx ~= nil and gfx.set_sprite_quad_3d ~= nil and gfx.get_sprite_quad_3d ~= nil
end

local function read_sprite_uv_bounds(sp)
    local q = ark.gfx.get_sprite_quad_3d(sp)
    if q and q[1] and q[2] and q[3] and q[4] then
        return q[1].u, q[3].u, q[1].v, q[2].v
    end
    return 0.0, 1.0, 0.0, 1.0
end

local function create_archold_rig(parent_track, track_mask, dark_side)
    if not parent_track or parent_track == 0 or not track_mask or track_mask == 0 then return nil end
    if not can_render_textured_3d() then return nil end

    local rig_root = ark.ui.tree.create_container(parent_track, 15)
    if not rig_root or rig_root == 0 then return nil end
    ark.ui.set_visible(rig_root, false)
    return {root = rig_root, dark = dark_side, mask = track_mask, strips = {}, used = 0}
end

local function reserve_archold_strips(rig, count)
    if #rig.strips >= count then return true end
    local body_path = rig.dark and "img/archold_body_dark.png" or "img/archold_body.png"
    local edge_path = rig.dark and "img/archold_edge_dark.png" or "img/archold_edge.png"
    for s = #rig.strips + 1, count do
        local b_sp = ark.ui.create_sprite(rig.root, body_path, 1)
        local l_sp = ark.ui.create_sprite(rig.root, edge_path, 2)
        local r_sp = ark.ui.create_sprite(rig.root, edge_path, 2)
        if not b_sp or b_sp == 0 or not l_sp or l_sp == 0 or not r_sp or r_sp == 0 then
            return false
        end
        ark.ui.set_anchor(b_sp, 0.0, 0.0)
        ark.ui.set_anchor(l_sp, 0.0, 0.0)
        ark.ui.set_anchor(r_sp, 0.0, 0.0)
        local bu0, bu1, bv0, bv1 = read_sprite_uv_bounds(b_sp)
        local eu0, eu1, ev0, ev1 = read_sprite_uv_bounds(l_sp)
        rig.strips[s] = {
            body = b_sp, left = l_sp, right = r_sp,
            bu0 = bu0, bu1 = bu1, bv0 = bv0, bv1 = bv1,
            eu0 = eu0, eu1 = eu1, ev0 = ev0, ev1 = ev1,
            visible = true,
        }
    end
    ark.ui.set_camera_mask(rig.root, rig.mask, true)
    return true
end

local function set_archold_strip_visible(strip, visible)
    if strip.visible == visible then return end
    ark.ui.set_visible(strip.body, visible)
    ark.ui.set_visible(strip.left, visible)
    ark.ui.set_visible(strip.right, visible)
    strip.visible = visible
end

local function append_archold_strips(strips, band, mirror, t0, t1, steps, depth_at)
    local function sample(time_ms)
        local ax, ay, bx, by = sample_archold_band(band, time_ms, mirror)
        return {ax = ax, bx = bx, y = (ay + by) * 0.5, z = depth_at(time_ms), time = time_ms}
    end
    local function interpolate(a, b, f)
        return {
            ax = a.ax + (b.ax - a.ax) * f, bx = a.bx + (b.bx - a.bx) * f,
            y = a.y + (b.y - a.y) * f, z = a.z + (b.z - a.z) * f,
            time = a.time + (b.time - a.time) * f,
        }
    end
    local a = sample(t0)
    for i = 1, steps do
        local b = sample(i == steps and t1 or t0 + (t1 - t0) * (i / steps))
        local near, far = a, b
        a = b
        -- Clip the sampled strip in track Z like an arc. UV and X/Y interpolate at the cut.
        local dz = far.z - near.z
        local f0, f1 = 0.0, 1.0
        if dz ~= 0 then
            local at_judge, at_horizon = -near.z / dz, (-10000.0 - near.z) / dz
            f0 = math.max(f0, math.min(at_judge, at_horizon))
            f1 = math.min(f1, math.max(at_judge, at_horizon))
        elseif near.z > 0.0 or near.z < -10000.0 then
            f1 = 0
        end
        if f1 > f0 then
            local first = f0 == 0.0 and near or interpolate(near, far, f0)
            local last = f1 == 1.0 and far or interpolate(near, far, f1)
            local d0, d1 = first.ax - first.bx, last.ax - last.bx
            if d0 * d1 < 0.0 then
                local cross = interpolate(first, last, d0 / (d0 - d1))
                cross.bx = cross.ax
                strips[#strips + 1] = {first, cross}
                strips[#strips + 1] = {cross, last}
            else
                strips[#strips + 1] = {first, last}
            end
        end
    end
end

local function update_archold_strips(rig, strips, held, chain)
    -- archold_body[_dark].png (avgA=109/255) & archold_edge[_dark].png (maxA=114/255) already carry
    -- authored translucency; keep sprite opacity high so the ribbon stays vivid on light tracks.
    local body_op = held and 255 or 215
    local edge_op = held and 255 or 235
    local dur = chain.t2 - chain.t1
    for s, strip in ipairs(strips) do
        local st = rig.strips[s]
        set_archold_strip_visible(st, true)
        local near, far = strip[1], strip[2]
        local ln, rn = math.min(near.ax, near.bx), math.max(near.ax, near.bx)
        local lf, rf = math.min(far.ax, far.bx), math.max(far.ax, far.bx)
        local yn, yf, zn, zf = near.y, far.y, near.z, far.z
        -- As in the legacy renderer, the rails and fill partition the cross section.
        -- The join then has one layer per pixel even when other ribbons cross it.
        local edge_n = math.min(24.0, (rn - ln) * 0.5)
        local edge_f = math.min(24.0, (rf - lf) * 0.5)

        local vn_norm = (near.time - chain.t1) / dur
        local vf_norm = (far.time - chain.t1) / dur
        local bv_far = st.bv0 + (st.bv1 - st.bv0) * (1.0 - vf_norm)
        local bv_near = st.bv0 + (st.bv1 - st.bv0) * (1.0 - vn_norm)
        local ev_far = st.ev0 + (st.ev1 - st.ev0) * (1.0 - vf_norm)
        local ev_near = st.ev0 + (st.ev1 - st.ev0) * (1.0 - vn_norm)

        if ark.ui.set_opacity then
            ark.ui.set_opacity(st.body, body_op)
            ark.ui.set_opacity(st.left, edge_op)
            ark.ui.set_opacity(st.right, edge_op)
        end
        ark.gfx.set_sprite_quad_3d(st.body, {
            {x = lf + edge_f, y = yf, z = zf, u = st.bu0, v = bv_far},
            {x = ln + edge_n, y = yn, z = zn, u = st.bu0, v = bv_near},
            {x = rf - edge_f, y = yf, z = zf, u = st.bu1, v = bv_far},
            {x = rn - edge_n, y = yn, z = zn, u = st.bu1, v = bv_near},
        })
        ark.gfx.set_sprite_quad_3d(st.left, {
            {x = lf, y = yf, z = zf, u = st.eu0, v = ev_far},
            {x = ln, y = yn, z = zn, u = st.eu0, v = ev_near},
            {x = lf + edge_f, y = yf, z = zf, u = st.eu1, v = ev_far},
            {x = ln + edge_n, y = yn, z = zn, u = st.eu1, v = ev_near},
        })
        ark.gfx.set_sprite_quad_3d(st.right, {
            {x = rf - edge_f, y = yf, z = zf, u = st.eu0, v = ev_far},
            {x = rn - edge_n, y = yn, z = zn, u = st.eu0, v = ev_near},
            {x = rf, y = yf, z = zf, u = st.eu1, v = ev_far},
            {x = rn, y = yn, z = zn, u = st.eu1, v = ev_near},
        })
    end
end

local function update_archold_feedback_state(fb_key, active_fingers, now_ms, ax, ay, bx, by)
    local lo_x = math.min(ax, bx) - K_ARCHOLD_X_MARGIN
    local hi_x = math.max(ax, bx) + K_ARCHOLD_X_MARGIN
    local lo_y = math.min(ay, by) - K_ARCHOLD_Y_MARGIN
    local hi_y = math.max(ay, by) + K_ARCHOLD_Y_MARGIN
    local mid_x = (ax + bx) * 0.5
    local mid_y = (ay + by) * 0.5
    for _, f in ipairs(active_fingers) do
        if f.has_sky and f.sky_x >= lo_x and f.sky_x <= hi_x
            and f.sky_y >= lo_y and f.sky_y <= hi_y then
            archold_feedback[fb_key] = {x = f.sky_x, y = mid_y, touch_ms = now_ms}
            return
        end
    end
    local prev = archold_feedback[fb_key]
    if prev and prev.touch_ms and (now_ms - prev.touch_ms) <= K_ARCHOLD_WINDOW_MS then
        prev.y = mid_y
    else
        archold_feedback[fb_key] = {x = mid_x, y = mid_y, touch_ms = -999999}
    end
end

local function create_flick_body_face(parent, cap_path, is_left, face_idx0, is_tail, verts, z_order)
    local sp = ark.ui.create_sprite(parent, cap_path, z_order)
    if not sp or sp == 0 then return 0 end
    ark.ui.set_anchor(sp, 0.0, 0.0)
    -- Sample the exact opaque-white interior patch of the cap texture (flick_runtime.inc:165-171)
    local u = is_left and 0.30981595 or 0.69222904
    local v = is_left and 0.67930328 or 0.68340164
    local q = ark.gfx.get_sprite_quad_3d(sp)
    local su, sv = u, v
    if q and q[1] and q[2] and q[3] and q[4] then
        su = (1.0 - v) * ((1.0 - u) * q[1].u + u * q[3].u) + v * ((1.0 - u) * q[2].u + u * q[4].u)
        sv = (1.0 - v) * ((1.0 - u) * q[1].v + u * q[3].v) + v * ((1.0 - u) * q[2].v + u * q[4].v)
    end
    local roof = is_tail and (is_left and 1 or 0) or (is_left and 0 or 1)
    local shade = (face_idx0 == roof) and 0.90 or ((face_idx0 == 3) and 0.42 or ((face_idx0 == 2) and 0.50 or 0.68))
    local cr = math.floor((is_left and 245 or 65) * shade)
    local cg = math.floor((is_left and 195 or 230) * shade)
    local cb = math.floor((is_left and 65 or 165) * shade)
    local op = is_tail and 180 or 240
    if ark.ui.set_color then ark.ui.set_color(sp, cr, cg, cb) end
    if ark.ui.set_opacity then ark.ui.set_opacity(sp, op) end
    -- Write only XYZ + sampled interior UV; preserve premultiplied vertex colors set by set_color/set_opacity.
    ark.gfx.set_sprite_quad_3d(sp, {
        {x = verts[1].x, y = verts[1].y, z = verts[1].z, u = su, v = sv},
        {x = verts[2].x, y = verts[2].y, z = verts[2].z, u = su, v = sv},
        {x = verts[3].x, y = verts[3].y, z = verts[3].z, u = su, v = sv},
        {x = verts[4].x, y = verts[4].y, z = verts[4].z, u = su, v = sv},
    })
    return sp
end

local function create_flick_rig(parent_track, track_mask, left_px, right_px, is_left, mirror, volume_on)
    if not parent_track or parent_track == 0 or not track_mask or track_mask == 0 then return nil end
    if not can_render_textured_3d() then return nil end

    local rig_root = ark.ui.tree.create_container(parent_track, 20)
    if not rig_root or rig_root == 0 then return nil end
    ark.ui.set_visible(rig_root, false)

    local cap_path = is_left and "img/flick_head_left.png" or "img/flick_head_right.png"
    local tail_path = is_left and "img/flick_tail_left.png" or "img/flick_tail_right.png"
    local geom = build_flick_geometry(left_px, right_px, is_left)

    local head_sp = ark.ui.create_sprite(rig_root, cap_path, 10)
    if not head_sp or head_sp == 0 then
        ark.ui.remove(rig_root)
        return nil
    end
    ark.ui.set_anchor(head_sp, 0.0, 0.0)
    if not ark.gfx.set_sprite_quad_3d(head_sp, geom.head) then
        ark.ui.remove(rig_root)
        return nil
    end

    if geom.has_tail then
        local tail_sp = ark.ui.create_sprite(rig_root, tail_path, 9)
        if tail_sp and tail_sp ~= 0 then
            ark.ui.set_anchor(tail_sp, 0.0, 0.0)
            ark.gfx.set_sprite_quad_3d(tail_sp, geom.tail)
        end
    end

    if volume_on then
        for i = 1, 4 do
            if geom.has_tail then
                create_flick_body_face(rig_root, cap_path, is_left, i - 1, true, geom.tail_body[i], i)
            end
            create_flick_body_face(rig_root, cap_path, is_left, i - 1, false, geom.head_body[i], 4 + i)
        end
    end

    ark.ui.set_camera_mask(rig_root, track_mask, true)
    return {
        root = rig_root,
        mirror = mirror,
        volume = volume_on,
        is_left = is_left,
        mid_px = (left_px + right_px) * 0.5,
    }
end

local function clear_runtime()
    for _, id in pairs(rules) do input.unregister(id) end
    for _, id in pairs(areas) do input.unregister(id) end
    rules, areas, flick_base_boxes = {}, {}, {}
    clear_flick_rigs()
    clear_archold_rigs()
    archold_feedback = {}
    dark_side_resolved = false
    current_dark_side = false
    if flick_mesh_handle ~= 0 and ark.game and ark.game.unregister_mesh_3d then
        ark.game.unregister_mesh_3d(flick_mesh_handle)
        flick_mesh_handle = 0
    end
    if archold_mesh_handle ~= 0 and ark.game and ark.game.unregister_mesh_3d then
        ark.game.unregister_mesh_3d(archold_mesh_handle)
        archold_mesh_handle = 0
    end
end

local function push_archold_ribbon(tris, strips, held)
    local r, g, b, a = 120, 215, 255, held and 165 or 145
    local function add_tri(ax, ay, az, bx, by, bz, cx, cy, cz)
        tris[#tris + 1] = {x = ax, y = ay, z = az, r = r, g = g, b = b, a = a}
        tris[#tris + 1] = {x = bx, y = by, z = bz, r = r, g = g, b = b, a = a}
        tris[#tris + 1] = {x = cx, y = cy, z = cz, r = r, g = g, b = b, a = a}
    end
    for _, strip in ipairs(strips) do
        local near, far = strip[1], strip[2]
        local l0, r0 = math.min(near.ax, near.bx), math.max(near.ax, near.bx)
        local l1, r1 = math.min(far.ax, far.bx), math.max(far.ax, far.bx)
        local y0, y1, z0, z1 = near.y, far.y, near.z, far.z
        add_tri(l0, y0, z0, r0, y0, z0, r1, y1, z1)
        add_tri(l0, y0, z0, r1, y1, z1, l1, y1, z1)
    end
end

-- Fallback 3D DrawNode prism used only if textured 3D Sprite APIs / textures are unavailable
local function push_flick_prism_fallback(tris, left_px, right_px, y_px, wz, is_left)
    local geom = build_flick_geometry(left_px, right_px, is_left)
    local mid = (left_px + right_px) * 0.5
    local br, bg, bb = is_left and 245 or 65, is_left and 195 or 230, is_left and 65 or 165
    local function add_quad(q, shade, alpha)
        local cr = math.floor(br * shade)
        local cg = math.floor(bg * shade)
        local cb = math.floor(bb * shade)
        local function pt(v)
            return {x = mid + v.x, y = y_px + v.y, z = wz + v.z, r = cr, g = cg, b = cb, a = alpha}
        end
        local p1, p2, p3, p4 = pt(q[1]), pt(q[2]), pt(q[3]), pt(q[4])
        tris[#tris + 1] = p1; tris[#tris + 1] = p2; tris[#tris + 1] = p4
        tris[#tris + 1] = p1; tris[#tris + 1] = p4; tris[#tris + 1] = p3
    end
    add_quad(geom.head, 1.0, 235)
    if geom.has_tail then add_quad(geom.tail, 0.85, 195) end
end

ark.events.on_scene_enter(function(name, node)
    if name == "GameScene" and ark.get_sandbox_mode() == "offline" then
        clear_runtime()
        root = node
        current_mirror = false
        if chart_pipe and chart_pipe.set_extended_ast_mode then
            chart_pipe.set_extended_ast_mode(true)
        end
    end
end)

ark.events.on_frame(function(_, run)
    if root == 0 or run.paused or run.finished or not input.is_ready() then return end
    local scene = ark.game.get_scene(root)
    if not scene then return end
    local mirror = scene.chart and scene.chart.mirror == true
    current_mirror = mirror
    if not dark_side_resolved and scene.chart and scene.chart.song_id and ark.catalog and ark.catalog.get_song then
        local song = ark.catalog.get_song(scene.chart.song_id)
        if song then
            current_dark_side = (song.side == 1)
            dark_side_resolved = true
        end
    end
    local track_mask = (ark.game and ark.game.get_track_camera_mask) and ark.game.get_track_camera_mask() or 0
    if flick_mesh_handle == 0 and scene.track and scene.track ~= 0 and ark.game.register_mesh_3d then
        flick_mesh_handle = ark.game.register_mesh_3d(scene.track, "flick_prisms")
    end
    if archold_mesh_handle == 0 and scene.track and scene.track ~= 0 and ark.game.register_mesh_3d then
        archold_mesh_handle = ark.game.register_mesh_3d(scene.track, "archold_ribbons")
    end
    local now_ms = (run and run.time_ms) or (ark.game and ark.game.get_chart_time_ms and ark.game.get_chart_time_ms()) or 0
    local z_per_ms = 6.0
    if ark.game and ark.game.get_scroll_speed then
        local _, _, _, eff_bpm = ark.game.get_scroll_speed(root)
        if type(eff_bpm) == "number" and eff_bpm > 1.0 then
            z_per_ms = math.min(25.0, math.max(1.5, eff_bpm / 60.0))
        end
    end
    local active_fingers = (input.get_active_fingers and input.get_active_fingers()) or {}
    local present_rules, present_areas, present_rigs, present_archold_rigs = {}, {}, {}, {}
    local drawn_bands, chain_draws, ribbon_draws = {}, {}, {}
    local prism_verts, ribbon_verts = {}, {}
    prepare_archold_bands()

    for _, note in ipairs(ark.game.get_active_notes(150, 2600, true, false)) do
        local handle = note.handle
        local is_archold = note.owner_mod_id == owner and type(note.custom_type) == "string"
            and note.custom_type:sub(1, 7) == "archold"
        local unsettled = not note.judged and not note.missed
        if handle and (unsettled or is_archold) then
            local box = note.hitbox
            -- 1. Flick gestures + authentic legacy 3D textured Sprite
            if note.owner_mod_id == owner and box
                and (note.custom_type == "flick_left" or note.custom_type == "flick_right") then
                present_rules[handle] = true
                local base_box = flick_base_boxes[handle]
                if not base_box then
                    base_box = {min_x = box.min_x, max_x = box.max_x, min_v = box.min_v, max_v = box.max_v}
                    flick_base_boxes[handle] = base_box
                end
                local left, right = base_box.min_x, base_box.max_x
                local direction = note.custom_type == "flick_left" and -1 or 1
                if mirror then
                    left, right, direction = -right, -left, -direction
                end
                local is_left = (direction < 0)
                if not rules[handle] then
                    local id = input.register_gesture_rule({
                        note_handle = handle, timing_ms = note.start_time_ms, early_ms = 100, late_ms = 100,
                        min_x = left, max_x = right, min_y = base_box.min_v, max_y = base_box.max_v,
                        dir_x = direction, dir_y = 0, min_displacement = 106, max_angle_deg = 45,
                        judge_type = ark.JUDGE_MAX_PURE
                    })
                    if id > 0 then rules[handle] = id end
                end
                if mirror and input.register_dynamic_area then
                    present_areas[handle] = true
                    if not areas[handle] then
                        local t = note.start_time_ms
                        local min_v, max_v = base_box.min_v, base_box.max_v
                        local aid = input.register_dynamic_area(handle, function(cur_ms)
                            if cur_ms < t - 100 or cur_ms > t + 100 then return {active = false} end
                            return {active = true, plane = "xy", min_x = left, max_x = right, min_v = min_v, max_v = max_v}
                        end)
                        if aid > 0 then areas[handle] = aid end
                    end
                end

                local wz = note.world_z
                local z_ready = wz ~= nil and wz <= 2000.0 and wz >= -9000.0
                    and (math.abs(wz) > 0.01 or math.abs(note.start_time_ms - now_ms) <= 80)
                local y_px = (base_box.min_v + base_box.max_v) * 0.5

                local rig = flick_rigs[handle]
                if rig and (rig.mirror ~= mirror or rig.volume ~= flick_volume_enabled) then
                    destroy_rig(rig)
                    flick_rigs[handle] = nil
                    rig = nil
                end
                -- TrackLayer::visit only traverses named note fields; GameScene (`root`) visits
                -- managed children in the exact same 3D camera pass when camera_mask == track_mask.
                if not rig and root ~= 0 and track_mask > 0 then
                    rig = create_flick_rig(root, track_mask, left, right, is_left, mirror, flick_volume_enabled)
                    if rig then flick_rigs[handle] = rig end
                end

                if rig then
                    present_rigs[handle] = true
                    if z_ready then
                        ark.ui.set_position_3d(rig.root, rig.mid_px, y_px, wz)
                        ark.ui.set_visible(rig.root, true)
                    else
                        ark.ui.set_visible(rig.root, false)
                    end
                elseif flick_mesh_handle ~= 0 and z_ready then
                    push_flick_prism_fallback(prism_verts, left, right, y_px, wz, is_left)
                end

            -- 2. LongNote (when mirrored) & LongHold wide ground dynamic hitbox area
            elseif note.owner_mod_id == owner
                and (note.custom_type == "longhold" or (mirror and note.custom_type == "longnote"))
                and box and input.register_dynamic_area then
                present_areas[handle] = true
                if not areas[handle] then
                    local t1 = note.start_time_ms
                    local t2 = math.max(note.end_time_ms or t1, t1)
                    local win_ms = (note.custom_type == "longnote") and 120 or 100
                    local lx, rx = box.min_x, box.max_x
                    if mirror then lx, rx = -rx, -lx end
                    local aid = input.register_dynamic_area(handle, function(cur_ms)
                        if cur_ms < t1 - win_ms or cur_ms > t2 + win_ms then return {active = false} end
                        return {active = true, plane = "xz", min_x = lx, max_x = rx, min_v = -500.0, max_v = 500.0}
                    end)
                    if aid > 0 then areas[handle] = aid end
                end

            -- 3. ArcHold dynamic judgement bounds and ribbon
            elseif is_archold then
                local t1, t2 = note.start_time_ms, note.end_time_ms
                local group = note.timing_group_index or 0
                local fb_key = note.custom_type .. ":" .. t1 .. ":" .. t2
                local band = find_archold_band(note, group, t1, t2)
                local function sample_bounds(time_ms)
                    if band and band.paired then
                        local ax, ay, bx, by = sample_archold_band(band, time_ms, mirror)
                        return math.min(ax, bx), math.min(ay, by), math.max(ax, bx), math.max(ay, by)
                    end
                    local u = math.max(0.0, math.min(1.0, (time_ms - t1) / math.max(1, t2 - t1)))
                    local x = (note.sky_x + (note.end_sky_x - note.sky_x) * u) * 850 - 425
                    local y = (note.sky_y + (note.end_sky_y - note.sky_y) * u) * 550 + 2
                    if mirror then x = -x end
                    return x, y, x, y
                end

                if unsettled and input.register_dynamic_area then
                    present_areas[handle] = true
                    if not areas[handle] then
                        local aid = input.register_dynamic_area(handle, function(time_ms)
                            if time_ms < t1 - K_ARCHOLD_WINDOW_MS or time_ms > t2 then return {active = false} end
                            local ax, ay, bx, by = sample_bounds(time_ms)
                            return {
                                active = true, plane = "xy",
                                min_x = ax - K_ARCHOLD_X_MARGIN, max_x = bx + K_ARCHOLD_X_MARGIN,
                                min_v = ay - K_ARCHOLD_Y_MARGIN, max_v = by + K_ARCHOLD_Y_MARGIN,
                            }
                        end)
                        if aid > 0 then areas[handle] = aid end
                    end
                    local ax, ay, bx, by = sample_bounds(now_ms)
                    update_archold_feedback_state(fb_key, active_fingers, now_ms, ax, ay, bx, by)
                end

                if band then
                    local t0 = math.max(t1, now_ms)
                    local t_end = math.min(t2, now_ms + 1800)
                    if t_end > t0 then
                        local draw = chain_draws[band.chain]
                        if not draw then
                            draw = {chain = band.chain, group = band.group, spans = {}}
                            chain_draws[band.chain] = draw
                            ribbon_draws[#ribbon_draws + 1] = draw
                        end
                        if unsettled and note.held then draw.held = true end
                        if not drawn_bands[band] then
                            drawn_bands[band] = true
                            draw.spans[#draw.spans + 1] = {band = band, t0 = t0, t1 = t_end}
                        end
                    end
                end

            end
        end
    end

    local depth_by_group = {}
    for _, draw in ipairs(ribbon_draws) do
        local chain, group = draw.chain, draw.group
        local depths = depth_by_group[group]
        if not depths then
            depths = {}
            depth_by_group[group] = depths
        end
        local function depth_at(time_ms)
            local ms = math.floor(time_ms + 0.5)
            if depths[ms] == nil then
                depths[ms] = ark.game.get_track_depth_at and ark.game.get_track_depth_at(ms, group, now_ms)
                    or -(ms - now_ms) * z_per_ms
            end
            return depths[ms]
        end
        local strips = {}
        for _, span in ipairs(draw.spans) do
            append_archold_strips(strips, span.band, mirror, span.t0, span.t1,
                span.band.paired and 10 or 6, depth_at)
        end
        local rig = archold_rigs[chain]
        if rig and rig.dark ~= current_dark_side then
            destroy_rig(rig)
            archold_rigs[chain] = nil
            rig = nil
        end
        if not rig and track_mask > 0 and #strips > 0 then
            rig = create_archold_rig(root, track_mask, current_dark_side)
            archold_rigs[chain] = rig
        end
        if rig and not reserve_archold_strips(rig, #strips) then
            destroy_rig(rig)
            archold_rigs[chain] = nil
            rig = nil
        end
        if rig then
            update_archold_strips(rig, strips, draw.held, chain)
            for i = #strips + 1, rig.used do set_archold_strip_visible(rig.strips[i], false) end
            rig.used = #strips
            present_archold_rigs[chain] = true
            ark.ui.set_visible(rig.root, #strips > 0)
        elseif archold_mesh_handle ~= 0 then
            push_archold_ribbon(ribbon_verts, strips, draw.held)
        end
    end
    if flick_mesh_handle ~= 0 and ark.game and ark.game.set_mesh_3d then
        ark.game.set_mesh_3d(flick_mesh_handle, prism_verts)
    end
    if archold_mesh_handle ~= 0 and ark.game and ark.game.set_mesh_3d then
        ark.game.set_mesh_3d(archold_mesh_handle, ribbon_verts)
    end
    for handle, rig in pairs(flick_rigs) do
        if not present_rigs[handle] then
            destroy_rig(rig)
            flick_rigs[handle] = nil
        end
    end
    for chain, rig in pairs(archold_rigs) do
        if not present_archold_rigs[chain] then
            destroy_rig(rig)
            archold_rigs[chain] = nil
        end
    end
    for handle, id in pairs(rules) do
        if not present_rules[handle] then
            input.unregister(id)
            rules[handle] = nil
            flick_base_boxes[handle] = nil
        end
    end
    for handle, id in pairs(areas) do
        if not present_areas[handle] then
            input.unregister(id)
            areas[handle] = nil
        end
    end
end)

ark.events.on_scene_exit(function(name, node)
    if name ~= "GameScene" or node ~= root then return end
    clear_runtime()
    clear_archold_specs()
    reset_archold_on_next_parse = true
    last_archold_line = 0
    chart_allowmemes = false
    current_mirror = false
    root = 0
end)
