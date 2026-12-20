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
--- Returns `true` (and optional receipt) ONLY when every requested operation actually succeeded.
--- On failure, rolls back partial mutations and returns `false, reason [, receipt]`.
function M.apply_practice_state(state)
    if type(state) ~= "table" then
        return false, "invalid_state"
    end
    if not M.is_offline_ready() then
        return false, "not_offline_ready"
    end
    if state.rate ~= nil and type(state.rate) ~= "number" then
        return false, "invalid_rate"
    end
    local rate = M.snap_rate(state.rate or 1.0, state.min_rate, state.max_rate, state.rate_step)
    local want_loop = state.loop_enabled == true
    if want_loop then
        if type(state.a_ms) ~= "number" or type(state.b_ms) ~= "number"
            or state.a_ms < 0 or state.b_ms <= state.a_ms then
            return false, "invalid_ab_range"
        end
    end

    -- Prefer unified A11 transactional playback plan when available and permitted for this mod.
    if type(ark.game.apply_playback) == "function" then
        local plan = {
            rate = rate,
            action = "apply",
        }
        if state.preserve_scroll ~= nil then
            plan.preserve_scroll = (state.preserve_scroll == true)
        end
        if state.pitch_preserve ~= nil then
            plan.pitch_preserve = (state.pitch_preserve == true)
        end
        if state.allow_degrade ~= nil then
            plan.allow_degrade = (state.allow_degrade == true)
        end
        if want_loop then
            plan.range = { a_ms = state.a_ms, b_ms = state.b_ms }
        elseif state.loop_enabled == false then
            plan.range = "clear"
        end
        local ok_call, receipt = pcall(ark.game.apply_playback, plan)
        if ok_call then
            if type(receipt) == "table" then
                if receipt.ok == true then
                    return true, nil, receipt
                end
                return false, tostring(receipt.error_code or receipt.state or "playback_plan_failed"), receipt
            end
            return false, "playback_plan_unavailable"
        end
        -- If `apply_playback` threw (e.g. caller mod has not enabled experimental_apis),
        -- fall through to the checked legacy setter sequence below.
    end

    -- Legacy fallback: verify required setters exist up front before mutating anything.
    if type(ark.game.set_clock_rate) ~= "function" then
        return false, "clock_rate_unsupported"
    end
    if state.preserve_scroll ~= nil and type(ark.game.set_preserve_scroll_speed) ~= "function" then
        return false, "preserve_scroll_unsupported"
    end
    local has_ab_loop = type(ark.game.set_ab_loop) == "function"
    local has_hide_pair = type(ark.game.set_note_hide_before_ms) == "function"
        and type(ark.game.set_note_hide_after_ms) == "function"
    if want_loop and not has_ab_loop and not has_hide_pair then
        return false, "loop_unsupported"
    end

    local prev_rate = type(ark.game.get_clock_rate) == "function" and ark.game.get_clock_rate() or nil
    local prev_scroll = type(ark.game.is_preserve_scroll_speed) == "function"
        and ark.game.is_preserve_scroll_speed() or nil
    local prev_before = type(ark.game.get_note_hide_before_ms) == "function"
        and ark.game.get_note_hide_before_ms() or nil
    local prev_after = type(ark.game.get_note_hide_after_ms) == "function"
        and ark.game.get_note_hide_after_ms() or nil

    local wrote_rate = false
    local wrote_scroll = false
    local wrote_loop = false

    local function rollback()
        if wrote_loop then
            if has_hide_pair then
                pcall(ark.game.set_note_hide_after_ms, nil)
                pcall(ark.game.set_note_hide_before_ms, prev_before)
                pcall(ark.game.set_note_hide_after_ms, prev_after)
            elseif type(ark.game.clear_ab_loop) == "function" then
                pcall(ark.game.clear_ab_loop)
            end
        end
        if wrote_scroll and prev_scroll ~= nil and type(ark.game.set_preserve_scroll_speed) == "function" then
            pcall(ark.game.set_preserve_scroll_speed, prev_scroll)
        end
        if wrote_rate and prev_rate ~= nil and type(ark.game.set_clock_rate) == "function" then
            pcall(ark.game.set_clock_rate, prev_rate)
        end
    end

    local ok_rate = ark.game.set_clock_rate(rate)
    if ok_rate ~= true then
        return false, "set_clock_rate_failed"
    end
    wrote_rate = true

    if state.preserve_scroll ~= nil then
        local ok_scroll = ark.game.set_preserve_scroll_speed(state.preserve_scroll == true)
        if ok_scroll ~= true then
            rollback()
            return false, "set_preserve_scroll_failed"
        end
        wrote_scroll = true
    end

    if want_loop then
        local ok_loop = false
        if has_ab_loop then
            ok_loop = (ark.game.set_ab_loop(state.a_ms, state.b_ms, true) == true)
        else
            -- Clear after-cutoff first so moving a range forward never trips transient A >= old_B.
            local clear_ok = (ark.game.set_note_hide_after_ms(nil) == true)
            local before_ok = clear_ok and (ark.game.set_note_hide_before_ms(state.a_ms) == true)
            local after_ok = before_ok and (ark.game.set_note_hide_after_ms(state.b_ms) == true)
            ok_loop = after_ok
        end
        if not ok_loop then
            wrote_loop = true
            rollback()
            return false, "set_ab_loop_failed"
        end
        wrote_loop = true
    elseif state.loop_enabled == false then
        if type(ark.game.clear_ab_loop) == "function" then
            if ark.game.clear_ab_loop() ~= true then
                rollback()
                return false, "clear_ab_loop_failed"
            end
        elseif type(ark.game.set_note_hide_before_ms) == "function" then
            local b_ok = (ark.game.set_note_hide_before_ms(nil) == true)
            local a_ok = true
            if type(ark.game.set_note_hide_after_ms) == "function" then
                a_ok = (ark.game.set_note_hide_after_ms(nil) == true)
            end
            if not b_ok or not a_ok then
                wrote_loop = true
                rollback()
                return false, "clear_ab_loop_failed"
            end
        end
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
