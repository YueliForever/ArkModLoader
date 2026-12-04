-- ArkModLoader Standard Library: Practice & A-B Timeline Helpers
-- Pure Lua helpers over `ark.game` and `ark.dispatch` for offline practice mods.

local events = require("ark_stdlib.event_helpers")

local M = {}

--- Format milliseconds as `M:SS.t` (e.g. `1:23.4`).
function M.format_time_ms(ms)
    local total = math.max(0, math.floor(tonumber(ms) or 0))
    local mins = math.floor(total / 60000)
    local secs = math.floor((total % 60000) / 1000)
    local tenths = math.floor((total % 1000) / 100)
    return string.format("%d:%02d.%d", mins, secs, tenths)
end

--- Clamp and validate an A-B loop range `(a_ms, b_ms)` within `[0, duration_ms]`.
function M.clamp_ab_range(a_ms, b_ms, duration_ms, min_gap_ms)
    local dur = math.max(0, math.floor(tonumber(duration_ms) or 0))
    local gap = math.max(250, math.floor(tonumber(min_gap_ms) or 1000))
    local a = math.max(0, math.floor(tonumber(a_ms) or 0))
    local b = math.floor(tonumber(b_ms) or dur)
    if dur > 0 then
        a = math.min(a, math.max(0, dur - gap))
        b = math.min(b, dur)
    end
    if b < a + gap then
        b = dur > 0 and math.min(dur, a + gap) or (a + gap)
    end
    return a, b
end

--- Snap and clamp a gameplay clock rate (e.g. 0.50x .. 2.00x in 0.05 steps).
function M.snap_rate(rate, min_rate, max_rate, step)
    local lo = tonumber(min_rate) or 0.50
    local hi = tonumber(max_rate) or 2.00
    local st = tonumber(step) or 0.05
    local r = math.max(lo, math.min(hi, tonumber(rate) or 1.0))
    if st > 0 then
        r = math.floor((r / st) + 0.5) * st
        r = math.max(lo, math.min(hi, r))
    end
    return math.floor(r * 1000 + 0.5) / 1000
end

--- Return true when Offline Sandbox and the native gameplay timeline are both ready.
function M.is_offline_ready()
    if not ark or not ark.get_sandbox_mode or ark.get_sandbox_mode() ~= "offline" then
        return false
    end
    if not ark.game or not ark.game.timeline_ready then
        return false
    end
    return ark.game.timeline_ready() == true
end

--- Apply rate, scroll preservation, and A-B loop bounds safely in Offline Sandbox.
function M.apply_practice_state(state)
    if type(state) ~= "table" or not M.is_offline_ready() then
        return false
    end
    local rate = M.snap_rate(state.rate or 1.0)
    if ark.game.set_clock_rate then
        ark.game.set_clock_rate(rate)
    end
    if ark.game.set_preserve_scroll_speed and state.preserve_scroll ~= nil then
        ark.game.set_preserve_scroll_speed(state.preserve_scroll == true)
    end
    if state.loop_enabled and state.a_ms ~= nil and state.b_ms ~= nil and ark.game.set_ab_loop then
        ark.game.set_ab_loop(state.a_ms, state.b_ms, true)
    elseif ark.game.clear_ab_loop then
        ark.game.clear_ab_loop()
    end
    return true
end

--- Export an `ark.dispatch` RPC exposing the mod's active practice range to sibling mods.
function M.export_range_rpc(channel, getter_fn)
    if type(channel) ~= "string" or type(getter_fn) ~= "function" then
        return false, "invalid arguments"
    end
    return events.register_rpc(channel, function()
        local data = getter_fn()
        return type(data) == "table" and data or {}
    end)
end

return M
