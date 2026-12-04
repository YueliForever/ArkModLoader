-- ArkModLoader Standard Library: Theme, Per-Node Field State, i18n & Voice Helpers
-- Built on `ark.ui.fields` (m_fields), `ark.i18n`, `ark.audio`, and `ark.vfs`.

local events = require("ark_stdlib.event_helpers")

local M = {}
local fallback_bags = {}

local function get_sub_bag(bag, namespace)
    if type(namespace) == "string" and namespace ~= "" then
        local sub = bag[namespace]
        if type(sub) ~= "table" then
            sub = {}
            bag[namespace] = sub
        end
        return sub
    end
    return bag
end

--- Obtain a per-scene / per-node state table backed by `ark.ui.fields(node)` so
--- mod state is automatically destroyed when the native Cocos2d-x node tears down.
--- Falls back to a stable per-node table when `UiTreeService` is unavailable.
function M.scene_state(node, namespace)
    if node and node ~= 0 and ark and ark.ui and ark.ui.fields then
        local ok, bag = pcall(ark.ui.fields, node)
        if ok and type(bag) == "table" then
            return get_sub_bag(bag, namespace)
        end
    end
    local key = (node and node ~= 0) and node or "__default"
    local bag = fallback_bags[key]
    if type(bag) ~= "table" then
        bag = {}
        fallback_bags[key] = bag
    end
    return get_sub_bag(bag, namespace)
end

--- Clear fallback state associated with `node` on scene exit (no-op when `ark.ui.fields` owns it).
function M.clear_scene_state(node)
    if node and node ~= 0 then
        fallback_bags[node] = nil
    end
end

--- Batch-register localization overrides through `ark.i18n.set`.
function M.apply_i18n(overrides)
    if type(overrides) ~= "table" or not ark or not ark.i18n or not ark.i18n.set then
        return 0
    end
    local count = 0
    for k, v in pairs(overrides) do
        if type(k) == "string" and type(v) == "string" then
            ark.i18n.set(k, v)
            count = count + 1
        end
    end
    return count
end

--- Create a cooldown-throttled voice/SFX player backed by VFS resolution + `ark.audio.play_sfx`.
function M.create_voice_player(base_prefix, opts)
    opts = type(opts) == "table" and opts or {}
    local prefix = type(base_prefix) == "string" and base_prefix or ""
    if prefix ~= "" and prefix:sub(-1) ~= "/" then
        prefix = prefix .. "/"
    end
    local cooldown_s = tonumber(opts.cooldown) or 0.35
    local volume = tonumber(opts.volume) or 0.9
    local elapsed = 0.0
    local last_played = -999.0

    return {
        tick = function(dt)
            elapsed = elapsed + (tonumber(dt) or 0)
        end,
        set_volume = function(vol)
            volume = math.max(0.0, math.min(1.0, tonumber(vol) or volume))
        end,
        play = function(filename, force)
            if type(filename) ~= "string" or filename == "" then
                return false
            end
            if not force and (elapsed - last_played) < cooldown_s then
                return false
            end
            if not ark or not ark.audio or not ark.audio.play_sfx then
                return false
            end
            local vpath = prefix .. filename
            local resolved = vpath
            if ark.vfs and ark.vfs.resolve_host_path then
                local ok, host_path = pcall(ark.vfs.resolve_host_path, vpath)
                if ok and type(host_path) == "string" and host_path ~= "" then
                    resolved = host_path
                end
            end
            local ok = pcall(ark.audio.play_sfx, resolved, volume)
            if ok then
                last_played = elapsed
            end
            return ok
        end,
    }
end

--- Attach a declarative overlay lifecycle to a scene with automatic `ark.ui.fields` cleanup.
function M.register_overlay(scene_name, spec)
    spec = type(spec) == "table" and spec or {}
    local ns = spec.namespace or "theme_overlay"
    return events.on_scene(scene_name, {
        on_enter = function(name, root)
            if not root or root == 0 then
                return events.PROPAGATE
            end
            local state = M.scene_state(root, ns)
            if type(spec.on_mount) == "function" then
                spec.on_mount(root, state, name)
            end
            return events.PROPAGATE
        end,
        on_exit = function(name, root)
            if root and root ~= 0 and type(spec.on_unmount) == "function" then
                local state = M.scene_state(root, ns)
                spec.on_unmount(root, state, name)
            end
            return events.PROPAGATE
        end,
    }, { priority = spec.priority })
end

return M
