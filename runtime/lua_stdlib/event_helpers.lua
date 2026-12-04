-- ArkModLoader Standard Library: Event v2, Dispatch RPC & Declarative Settings Helpers
-- Built strictly on thin kernel primitives (`ark.events`, `ark.dispatch`, `ark.settings`).

local M = {}

local ev = (ark and ark.events) or {}
M.PROPAGATE = ev.PROPAGATE or 0
M.STOP = ev.STOP or 1
M.CANCEL_DEFAULT = ev.CANCEL_DEFAULT or 2
M.STOP_AND_CANCEL = M.STOP | M.CANCEL_DEFAULT

local function build_opts(scene_name, opts)
    local out = {}
    if type(opts) == "table" then
        for k, v in pairs(opts) do
            out[k] = v
        end
    end
    if type(scene_name) == "string" and scene_name ~= "" then
        local flt = {}
        if type(out.filter) == "table" then
            for k, v in pairs(out.filter) do
                flt[k] = v
            end
        end
        flt.scene_name = scene_name
        out.filter = flt
    end
    return out
end

--- Subscribe to lifecycle events for a specific scene using Event v2 pre-filtering.
--- `handlers` may provide `on_init`, `on_enter`, and/or `on_exit`.
function M.on_scene(scene_name, handlers, opts)
    if type(handlers) ~= "table" or not ark or not ark.events then
        return {}
    end
    local sub_opts = build_opts(scene_name, opts)
    local ids = {}
    local function wrap(fn)
        return function(name, root)
            if type(scene_name) == "string" and scene_name ~= "" and name ~= scene_name then
                return M.PROPAGATE
            end
            return fn(name, root)
        end
    end
    if type(handlers.on_init) == "function" and ark.events.on_scene_init then
        ids.on_init = ark.events.on_scene_init(wrap(handlers.on_init), sub_opts)
    end
    if type(handlers.on_enter) == "function" and ark.events.on_scene_enter then
        ids.on_enter = ark.events.on_scene_enter(wrap(handlers.on_enter), sub_opts)
    end
    if type(handlers.on_exit) == "function" and ark.events.on_scene_exit then
        ids.on_exit = ark.events.on_scene_exit(wrap(handlers.on_exit), sub_opts)
    end
    return ids
end

--- Subscribe to per-frame updates with optional active-guard predicate and throttle interval.
function M.on_game_frame(fn, opts)
    if type(fn) ~= "function" or not ark or not ark.events or not ark.events.on_frame then
        return 0
    end
    local interval = type(opts) == "table" and tonumber(opts.interval) or 0
    local guard = type(opts) == "table" and opts.when or nil
    local acc = 0.0
    local sub_opts = type(opts) == "table" and { priority = opts.priority } or nil
    return ark.events.on_frame(function(dt, run)
        if type(guard) == "function" and not guard(dt, run) then
            return M.PROPAGATE
        end
        if interval and interval > 0 then
            acc = acc + (tonumber(dt) or 0)
            if acc < interval then
                return M.PROPAGATE
            end
            local step_dt = acc
            acc = 0.0
            return fn(step_dt, run)
        end
        return fn(dt, run)
    end, sub_opts)
end

--- Subscribe to `ark.events.on_note_judged` with Event v2 priority and filter options.
function M.on_note_judged(fn, opts)
    if type(fn) ~= "function" or not ark or not ark.events or not ark.events.on_note_judged then
        return 0
    end
    return ark.events.on_note_judged(fn, opts)
end

--- Register a typed cross-mod RPC handler via `ark.dispatch.register`.
function M.register_rpc(channel, handler, opts)
    if not ark or not ark.dispatch or not ark.dispatch.register then
        return false, "ark.dispatch unavailable"
    end
    return ark.dispatch.register(channel, handler, opts)
end

--- Invoke a typed cross-mod RPC handler via `ark.dispatch.call`.
function M.call_rpc(channel, payload, opts)
    if not ark or not ark.dispatch or not ark.dispatch.call then
        return nil, "ark.dispatch unavailable"
    end
    return ark.dispatch.call(channel, payload, opts)
end

--- Read a declarative mod.json setting (bool/int/float/string/enum) with safe fallback.
function M.get_setting(key, kind, default_val)
    if not ark or not ark.settings then
        return default_val
    end
    if kind == "bool" and ark.settings.get_option then
        local v = ark.settings.get_option(key)
        if v ~= nil then return v ~= 0 end
    elseif kind == "float" and ark.settings.get_float then
        local v = ark.settings.get_float(key)
        if v ~= nil then return v end
    elseif kind == "int" then
        if ark.settings.get_float then
            local v = ark.settings.get_float(key)
            if v ~= nil then return math.floor(v + 0.5) end
        end
        if ark.settings.get_option then
            local v = ark.settings.get_option(key)
            if v ~= nil then return v end
        end
    elseif (kind == "string" or kind == "text") and ark.settings.get_text then
        local v = ark.settings.get_text(key)
        if v ~= nil then return v end
    elseif ark.settings.get_option then
        local v = ark.settings.get_option(key)
        if v ~= nil then return v end
    end
    return default_val
end

return M
