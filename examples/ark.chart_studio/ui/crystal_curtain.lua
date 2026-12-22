-- =============================================================================
-- ui/crystal_curtain.lua — 1:1 Cocos2d-x Diagonal Crystal Shutter Curtain
-- rendered on the kernel's persistent `ark.scenes.overlay_root()`.
--
-- Visually mirrors Chart Studio's `.scene-curtain` (two 135° gradient diagonal
-- wings, glowing central prism seam, rotating diamond crest, light/dark themes)
-- while surviving Director::replaceScene cleanly with zero flicker.
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")

local M = {}

local CURTAIN_SFX_CANDIDATES = {
    close = { "audio/shutter_close.wav", "audio/shutter_close_alt.wav", "audio/item_click.wav" },
    open  = { "audio/shutter_open.wav",  "audio/shutter_open_alt.wav" },
    close_alt = { "audio/shutter_close_alt.wav", "audio/shutter_close.wav" },
    open_alt  = { "audio/shutter_open_alt.wav",  "audio/shutter_open.wav" },
}
local sfx_cache = {}

local function resolve_curtain_sfx(kind)
    local cached = sfx_cache[kind]
    if cached ~= nil then
        return cached ~= false and cached or nil
    end
    local cands = CURTAIN_SFX_CANDIDATES[kind]
    if type(cands) ~= "table" then
        sfx_cache[kind] = false
        return nil
    end
    if ark and ark.vfs and (ark.vfs.resolve_host_path or ark.vfs.describe_asset) then
        for _, vpath in ipairs(cands) do
            if ark.vfs.resolve_host_path then
                local ok, hp = pcall(ark.vfs.resolve_host_path, vpath)
                if ok and type(hp) == "string" and hp ~= "" then
                    if hp:sub(1, 7) == "assets/" then hp = "file:///android_asset/" .. hp:sub(8) end
                    sfx_cache[kind] = hp
                    return hp
                end
            end
            if ark.vfs.describe_asset then
                local ok, desc = pcall(ark.vfs.describe_asset, vpath)
                if ok and type(desc) == "table" and desc.exists then
                    local hp = (type(desc.host_path) == "string" and desc.host_path ~= "")
                        and desc.host_path or ("file:///android_asset/" .. vpath)
                    if hp:sub(1, 7) == "assets/" then hp = "file:///android_asset/" .. hp:sub(8) end
                    sfx_cache[kind] = hp
                    return hp
                end
            end
        end
    end
    sfx_cache[kind] = false
    return nil
end

local sfx_fail_logs = 0

local function play_curtain_sfx(kind, opts)
    if opts and opts.sfx == false then return end
    if state.data and state.data.ui and state.data.ui.web_sfx == "off" then return end
    if not (ark and ark.audio and ark.audio.play_sfx_file) then return end
    local vol_pct = (state.data and state.data.ui and tonumber(state.data.ui.web_sfx_volume) or 75) / 100.0
    vol_pct = utils.clamp(vol_pct, 0.0, 1.5)
    if vol_pct <= 0.005 then return end
    local path = resolve_curtain_sfx(kind)
    if path then
        -- Perceptual curve matching vanilla Arcaea shutter loudness (FMOD playSFX uses raw linear
        -- gain rather than WebAudio's compressed +9dB synth stage, so linear 0.10 would be -20dB).
        local gain = utils.clamp(0.45 + 0.75 * math.sqrt(vol_pct), 0.0, 1.5)
        local ok, played = pcall(ark.audio.play_sfx_file, path, false, gain)
        if (not ok or played == false) and sfx_fail_logs < 8 and ark and ark.log then
            sfx_fail_logs = sfx_fail_logs + 1
            ark.log("warn", "[ChartStudio] Curtain SFX failed (" .. tostring(kind) .. ", " .. tostring(path) .. "): " .. tostring(played))
        end
    end
end

-- Exact cubic-bezier(0.22, 1, 0.36, 1) ease-out approximation (Newton-Raphson)
local function cubic_bezier_out(t)
    if t <= 0 then return 0 end
    if t >= 1 then return 1 end
    -- x(u) = 3(1-u)^2 u * 0.22 + 3(1-u) u^2 * 0.36 + u^3
    -- y(u) = 3(1-u)^2 u * 1.00 + 3(1-u) u^2 * 1.00 + u^3
    local u = t
    for _ = 1, 5 do
        local inv = 1.0 - u
        local x = 3.0 * inv * inv * u * 0.22 + 3.0 * inv * u * u * 0.36 + u * u * u
        local dx = 3.0 * inv * inv * 0.22 + 6.0 * inv * u * (0.36 - 0.22) + 3.0 * u * u * (1.0 - 0.36)
        if math.abs(dx) < 1e-5 then break end
        u = u - (x - t) / dx
        if u < 0 then u = 0 elseif u > 1 then u = 1 end
    end
    local inv = 1.0 - u
    return 3.0 * inv * inv * u + 3.0 * inv * u * u + u * u * u
end

local function ease_in_out_quad(t)
    if t <= 0 then return 0 end
    if t >= 1 then return 1 end
    return t < 0.5 and (2 * t * t) or (1 - ((-2 * t + 2) ^ 2) / 2)
end

local function lerp(a, b, t)
    return a + (b - a) * t
end

local function clamp_byte(v)
    v = math.floor(v + 0.5)
    if v < 0 then return 0 end
    if v > 255 then return 255 end
    return v
end

local function get_visible_rect()
    if ark and ark.ui and ark.ui.get_visible_rect then
        local ok, ox, oy, w, h = pcall(ark.ui.get_visible_rect)
        if ok and w and w > 100 and h and h > 100 then
            return ox or 0, oy or 0, w, h
        end
    end
    if ark and ark.ui and ark.ui.get_visible_size then
        local ok, w, h = pcall(ark.ui.get_visible_size)
        if ok and w and w > 100 and h and h > 100 then
            return 0, 0, w, h
        end
    end
    return 0, 0, 1280, 720
end

-- Exact CSS 135deg 3-stop gradient palette matching styles.css `.curtain-wing`
local PALETTES = {
    light = {
        stops = {
            { 0.00, 243, 246, 255 }, -- #f3f6ff
            { 0.52, 229, 236, 255 }, -- #e5ecff
            { 1.00, 219, 228, 255 }, -- #dbe4ff
        },
        seam_halo   = { 105, 128, 255 },
        seam_mid    = { 111,  92, 232 },
        seam_core   = { 255, 255, 255 },
        crest_glow  = {  76, 100, 232 },
        crest_body  = { 255, 255, 255, 238 },
        crest_edge  = {  76, 100, 232, 138 },
        crest_in_a  = {  76, 100, 232 },
        crest_in_b  = { 124,  92, 232 },
    },
    dark = {
        stops = {
            { 0.00,  19,  24,  45 }, -- #13182d
            { 0.54,  25,  33,  62 }, -- #19213e
            { 1.00,  16,  21,  41 }, -- #101529
        },
        seam_halo   = { 105, 128, 255 },
        seam_mid    = { 132, 112, 248 },
        seam_core   = { 232, 238, 255 },
        crest_glow  = { 105, 128, 255 },
        crest_body  = {  24,  32,  62, 240 },
        crest_edge  = { 136, 158, 255, 168 },
        crest_in_a  = { 104, 126, 255 },
        crest_in_b  = { 156, 118, 255 },
    },
}

local function sample_gradient(stops, t)
    if t <= stops[1][1] then return stops[1][2], stops[1][3], stops[1][4] end
    local last = stops[#stops]
    if t >= last[1] then return last[2], last[3], last[4] end
    for i = 1, #stops - 1 do
        local a, b = stops[i], stops[i + 1]
        if t >= a[1] and t <= b[1] then
            local k = (t - a[1]) / math.max(1e-4, b[1] - a[1])
            return lerp(a[2], b[2], k), lerp(a[3], b[3], k), lerp(a[4], b[4], k)
        end
    end
    return last[2], last[3], last[4]
end

local curtain = {
    phase = "idle", -- "idle" | "closing" | "sealed" | "opening"
    theme_mode = "light",
    elapsed = 0.0,
    duration = 0.28,
    hold_elapsed = 0.0,
    max_hold_sec = 3.2,
    open_p = 1.0, -- 0.0 = fully closed/sealed, 1.0 = fully open
    transition_token = 0,
    on_closed = nil,
    on_opened = nil,
    -- Cached persistent Cocos overlay_root DrawNodes (reused across transitions;
    -- geometry is built once per theme/viewport and animated strictly via GPU transforms).
    overlay_root = 0,
    node_top = 0,
    node_bot = 0,
    node_seam = 0,
    node_crest = 0,
    built_theme = "",
    built_geom_key = "",
    nodes_visible = false,
    -- Cached viewport geometry at creation
    ox = 0, oy = 0, vw = 1280, vh = 720,
}

local function set_nodes_visible(vis)
    curtain.nodes_visible = (vis == true)
    if not (ark and ark.ui and ark.ui.set_visible) then return end
    local nodes = { curtain.node_top, curtain.node_bot, curtain.node_seam, curtain.node_crest }
    for _, h in ipairs(nodes) do
        if h and h ~= 0 and (not ark.ui.is_valid or ark.ui.is_valid(h)) then
            pcall(ark.ui.set_visible, h, curtain.nodes_visible)
        end
    end
end

local function release_transition_lock()
    if curtain.transition_token ~= 0 then
        local tok = curtain.transition_token
        curtain.transition_token = 0
        if ark and ark.scenes and ark.scenes.end_custom_transition then
            pcall(ark.scenes.end_custom_transition, tok)
        end
    end
end

local function destroy_nodes()
    local nodes = { curtain.node_top, curtain.node_bot, curtain.node_seam, curtain.node_crest }
    curtain.node_top = 0
    curtain.node_bot = 0
    curtain.node_seam = 0
    curtain.node_crest = 0
    curtain.built_theme = ""
    curtain.built_geom_key = ""
    curtain.nodes_visible = false
    if ark and ark.ui and ark.ui.remove then
        for _, h in ipairs(nodes) do
            if h and h ~= 0 and (not ark.ui.is_valid or ark.ui.is_valid(h)) then
                pcall(ark.ui.remove, h)
            end
        end
    end
end

local function ensure_nodes()
    if not ark or not ark.ui or not ark.ui.create_draw_node then return false end
    local root = 0
    if ark.scenes and ark.scenes.overlay_root then
        local ok, r = pcall(ark.scenes.overlay_root)
        if ok and tonumber(r) and tonumber(r) ~= 0 then root = tonumber(r) end
    end
    if root == 0 then return false end
    if ark.ui.is_valid and not ark.ui.is_valid(root) then return false end

    local ox, oy, vw, vh = get_visible_rect()
    curtain.ox, curtain.oy, curtain.vw, curtain.vh = ox, oy, vw, vh

    local valid_all = curtain.overlay_root == root
        and curtain.node_top ~= 0 and curtain.node_bot ~= 0
        and curtain.node_seam ~= 0 and curtain.node_crest ~= 0
        and (not ark.ui.is_valid or (
            ark.ui.is_valid(curtain.node_top) and ark.ui.is_valid(curtain.node_bot)
            and ark.ui.is_valid(curtain.node_seam) and ark.ui.is_valid(curtain.node_crest)
        ))
    if not valid_all then
        destroy_nodes()
        curtain.overlay_root = root
        curtain.node_top   = ark.ui.create_draw_node(root, 9990) or 0
        curtain.node_bot   = ark.ui.create_draw_node(root, 9991) or 0
        curtain.node_seam  = ark.ui.create_draw_node(root, 9992) or 0
        curtain.node_crest = ark.ui.create_draw_node(root, 9993) or 0
        if curtain.node_top == 0 or curtain.node_bot == 0 or curtain.node_seam == 0 or curtain.node_crest == 0 then
            destroy_nodes()
            return false
        end
        curtain.built_theme = ""
        curtain.built_geom_key = ""
    end

    local cx = ox + vw * 0.5
    local cy = oy + vh * 0.5
    ark.ui.set_pos(curtain.node_seam, cx, cy)
    ark.ui.set_pos(curtain.node_crest, cx, cy)
    return true
end

-- Build static full-opacity geometry once per (theme, viewport) so animations run
-- strictly on GPU node transforms with zero per-frame DrawNode rebuilds or GC churn.
local function ensure_static_geometry()
    local geom_key = string.format("%.1f:%.1f:%.1f:%.1f", curtain.ox, curtain.oy, curtain.vw, curtain.vh)
    if curtain.built_theme == curtain.theme_mode and curtain.built_geom_key == geom_key then
        return
    end
    curtain.built_theme = curtain.theme_mode
    curtain.built_geom_key = geom_key

    local pal = PALETTES[curtain.theme_mode] or PALETTES.light
    local ox, oy, vw, vh = curtain.ox, curtain.oy, curtain.vw, curtain.vh
    local pad_x = vw * 0.14
    local pad_y = vh * 0.14
    local x0 = ox - pad_x
    local y0 = oy - pad_y
    local x1 = ox + vw + pad_x
    local y1 = oy + vh + pad_y
    local W = x1 - x0
    local H = y1 - y0

    -- 1. Top-left wing: CSS polygon(0 0, 100% 0, 0 100%) -> Cocos (x0,y1), (x1,y1), (x0,y0)
    --    Sliced into 6 diagonal 135° gradient bands (u = 0 at top-left .. u = 1 at diagonal)
    ark.ui.draw_clear(curtain.node_top)
    do
        local BANDS = 6
        for i = 0, BANDS - 1 do
            local u0 = i / BANDS
            local u1 = (i + 1) / BANDS + (i == BANDS - 1 and 0.010 or 0.005)
            local um = (u0 + math.min(1.0, u1)) * 0.5
            local r, g, b = sample_gradient(pal.stops, um * 0.5)
            local pts
            if i == 0 then
                pts = {
                    { x0, y1 },
                    { x0 + u1 * W, y1 },
                    { x0, y1 - u1 * H },
                }
            else
                pts = {
                    { x0 + u0 * W, y1 },
                    { x0 + u1 * W, y1 },
                    { x0, y1 - u1 * H },
                    { x0, y1 - u0 * H },
                }
            end
            ark.ui.draw_poly(curtain.node_top, pts, clamp_byte(r), clamp_byte(g), clamp_byte(b), 255)
        end
    end

    -- 2. Bottom-right wing: CSS polygon(100% 0, 100% 100%, 0 100%) -> Cocos (x1,y1), (x1,y0), (x0,y0)
    --    Sliced into 6 diagonal 135° gradient bands (v = 0 at diagonal .. v = 1 at bottom-right)
    ark.ui.draw_clear(curtain.node_bot)
    do
        local BANDS = 6
        for i = 0, BANDS - 1 do
            local v0 = (i == 0) and -0.010 or (i / BANDS)
            local v1 = (i + 1) / BANDS + (i == BANDS - 1 and 0.0 or 0.005)
            local vm = (math.max(0.0, v0) + math.min(1.0, v1)) * 0.5
            local r, g, b = sample_gradient(pal.stops, 0.5 + vm * 0.5)
            local pts
            if i == BANDS - 1 then
                pts = {
                    { x1, y1 - v0 * H },
                    { x1, y0 },
                    { x0 + v0 * W, y0 },
                }
            else
                pts = {
                    { x1, y1 - v0 * H },
                    { x1, y1 - v1 * H },
                    { x0 + v1 * W, y0 },
                    { x0 + v0 * W, y0 },
                }
            end
            ark.ui.draw_poly(curtain.node_bot, pts, clamp_byte(r), clamp_byte(g), clamp_byte(b), 255)
        end
    end

    -- 3. Diagonal glowing seam (local space around viewport center)
    ark.ui.draw_clear(curtain.node_seam)
    do
        local hx = W * 0.52
        local hy = H * 0.52
        local segs = {
            { -1.00, -0.52, 0.16, pal.seam_halo, 16.0, 0.14 },
            { -0.52, -0.18, 0.55, pal.seam_mid,   6.0, 0.44 },
            { -0.18,  0.18, 0.95, pal.seam_core,  2.4, 0.95 },
            {  0.18,  0.52, 0.55, pal.seam_mid,   6.0, 0.44 },
            {  0.52,  1.00, 0.16, pal.seam_halo, 16.0, 0.14 },
        }
        ark.ui.draw_line(curtain.node_seam, -hx * 0.82, -hy * 0.82, hx * 0.82, hy * 0.82,
            18.0, pal.seam_halo[1], pal.seam_halo[2], pal.seam_halo[3], 40)
        ark.ui.draw_line(curtain.node_seam, -hx * 0.68, -hy * 0.68, hx * 0.68, hy * 0.68,
            7.0, pal.seam_mid[1], pal.seam_mid[2], pal.seam_mid[3], 103)
        for _, seg in ipairs(segs) do
            local ax, ay = hx * seg[1], hy * seg[1]
            local bx, by = hx * seg[2], hy * seg[2]
            ark.ui.draw_line(curtain.node_seam, ax, ay, bx, by,
                seg[5], seg[4][1], seg[4][2], seg[4][3], clamp_byte(0.95 * seg[6] * 255))
        end
        ark.ui.draw_line(curtain.node_seam, -hx * 0.42, -hy * 0.42, hx * 0.42, hy * 0.42,
            2.0, pal.seam_core[1], pal.seam_core[2], pal.seam_core[3], 226)
    end

    -- 4. Center rotating diamond crest (local space around (0, 0); rotated via set_rotation!)
    ark.ui.draw_clear(curtain.node_crest)
    do
        local unit = math.max(0.75, vh / 720.0)
        local glows = {
            { 28 * unit, 0.09 },
            { 23 * unit, 0.16 },
            { 19.5 * unit, 0.24 },
        }
        for _, gl in ipairs(glows) do
            local r = gl[1]
            ark.ui.draw_solid_rect(curtain.node_crest, -r, -r, r * 2.0, r * 2.0,
                pal.crest_glow[1], pal.crest_glow[2], pal.crest_glow[3], clamp_byte(gl[2] * 255))
        end
        local hs = 17.0 * unit
        ark.ui.draw_solid_rect(curtain.node_crest, -hs, -hs, hs * 2.0, hs * 2.0,
            pal.crest_body[1], pal.crest_body[2], pal.crest_body[3], clamp_byte(pal.crest_body[4]))
        local border_pts = {
            { -hs, -hs }, { hs, -hs }, { hs, hs }, { -hs, hs },
        }
        ark.ui.draw_poly_outline(curtain.node_crest, border_pts, 1.6 * unit,
            pal.crest_edge[1], pal.crest_edge[2], pal.crest_edge[3], clamp_byte(pal.crest_edge[4]), true)
        local is = 6.2 * unit
        ark.ui.draw_poly(curtain.node_crest, { { -is, is }, { is, is }, { -is, -is } },
            pal.crest_in_a[1], pal.crest_in_a[2], pal.crest_in_a[3], 248)
        ark.ui.draw_poly(curtain.node_crest, { { is, is }, { is, -is }, { -is, -is } },
            pal.crest_in_b[1], pal.crest_in_b[2], pal.crest_in_b[3], 248)
    end
end

-- Apply eased pose purely via GPU node transforms (zero DrawNode rebuilds, zero table allocations):
--   move_e  = 0.0 (sealed/closed) .. 1.0 (fully open)
local function apply_pose(move_e)
    if curtain.node_top == 0 then return end
    local dx = 0.62 * curtain.vw * move_e
    local dy = 0.62 * curtain.vh * move_e
    ark.ui.set_pos(curtain.node_top, -dx,  dy)
    ark.ui.set_pos(curtain.node_bot,  dx, -dy)

    local seam_scale = math.max(0.0, 1.0 - ease_in_out_quad(math.min(1.0, move_e * 2.1)))
    if ark.ui.set_visible then
        ark.ui.set_visible(curtain.node_seam, seam_scale > 0.03)
    end
    if seam_scale > 0.03 then
        ark.ui.set_scale(curtain.node_seam, seam_scale, seam_scale)
    end

    -- Exact 45.0° upright diamond when sealed (move_e == 0); smoothly spins & scales out on open
    local crest_scale = math.max(0.0, 1.0 - ease_in_out_quad(math.min(1.0, move_e * 1.65)))
    if ark.ui.set_visible then
        ark.ui.set_visible(curtain.node_crest, crest_scale > 0.03)
    end
    if crest_scale > 0.03 then
        local crest_rot = lerp(45.0, 135.0, move_e)
        ark.ui.set_rotation(curtain.node_crest, crest_rot)
        ark.ui.set_scale(curtain.node_crest, crest_scale, crest_scale)
    end
end

function M.is_active()
    return curtain.phase ~= "idle"
end

function M.phase()
    return curtain.phase
end

function M.is_sealed()
    return curtain.phase == "sealed"
end

function M.close(opts, on_closed)
    opts = type(opts) == "table" and opts or {}
    curtain.theme_mode = (opts.theme == "dark") and "dark" or "light"
    curtain.duration = math.max(0.08, tonumber(opts.duration) or 0.24)
    curtain.max_hold_sec = math.max(0.5, tonumber(opts.max_hold_sec) or 3.2)
    curtain.on_closed = type(on_closed) == "function" and on_closed or nil
    curtain.on_opened = nil
    curtain.hold_elapsed = 0.0

    if curtain.transition_token == 0 and ark and ark.scenes and ark.scenes.begin_custom_transition then
        local ok, tok = pcall(ark.scenes.begin_custom_transition, tostring(opts.to_scene or "ark.chart_studio:studio"))
        if ok and tonumber(tok) and tonumber(tok) ~= 0 then
            curtain.transition_token = tonumber(tok)
        end
    end

    if not ensure_nodes() then
        -- Graceful fallback if overlay_root is unavailable
        curtain.phase = "idle"
        release_transition_lock()
        local cb = curtain.on_closed
        curtain.on_closed = nil
        if cb then cb() end
        return false
    end

    ensure_static_geometry()
    set_nodes_visible(true)
    curtain.phase = "closing"
    curtain.elapsed = 0.0
    curtain.open_p = 1.0
    apply_pose(1.0)
    play_curtain_sfx((opts.sfx_style == "alt") and "close_alt" or "close", opts)
    return true
end

function M.open(opts, on_opened)
    opts = type(opts) == "table" and opts or {}
    curtain.duration = math.max(0.10, tonumber(opts.duration) or 0.32)
    curtain.on_opened = type(on_opened) == "function" and on_opened or nil
    curtain.on_closed = nil

    if curtain.phase == "idle" or curtain.node_top == 0 then
        curtain.phase = "idle"
        set_nodes_visible(false)
        release_transition_lock()
        local cb = curtain.on_opened
        curtain.on_opened = nil
        if cb then cb() end
        return false
    end

    set_nodes_visible(true)
    curtain.phase = "opening"
    curtain.elapsed = 0.0
    curtain.open_p = 0.0
    apply_pose(0.0)
    play_curtain_sfx((opts.sfx_style == "alt") and "open_alt" or "open", opts)
    return true
end

function M.abort()
    curtain.phase = "idle"
    curtain.on_closed = nil
    curtain.on_opened = nil
    curtain.hold_elapsed = 0.0
    set_nodes_visible(false)
    release_transition_lock()
end

function M.on_frame(dt)
    if curtain.phase == "idle" then return end
    local step = utils.clamp(tonumber(dt) or (1.0 / 60.0), 0.0, 0.05)

    if curtain.phase == "closing" then
        curtain.elapsed = curtain.elapsed + step
        local t = math.min(1.0, curtain.elapsed / curtain.duration)
        -- True CSS ease-out cubic-bezier(0.22, 1, 0.36, 1): glides shut and gently settles into upright 45°
        local move_e = 1.0 - cubic_bezier_out(t)
        curtain.open_p = move_e
        apply_pose(move_e)
        if t >= 1.0 then
            curtain.phase = "sealed"
            curtain.hold_elapsed = 0.0
            curtain.open_p = 0.0
            apply_pose(0.0)
            local cb = curtain.on_closed
            curtain.on_closed = nil
            if cb then cb() end
        end
    elseif curtain.phase == "sealed" then
        curtain.hold_elapsed = curtain.hold_elapsed + step
        -- Hold the diamond strictly upright at exact 45.0° (zero tilt wobble!) while scene/WebView prepares
        if curtain.hold_elapsed >= curtain.max_hold_sec then
            M.open({ duration = 0.30 })
        end
    elseif curtain.phase == "opening" then
        curtain.elapsed = curtain.elapsed + step
        local t = math.min(1.0, curtain.elapsed / curtain.duration)
        local move_e = cubic_bezier_out(t)
        curtain.open_p = move_e
        apply_pose(move_e)
        if t >= 1.0 then
            curtain.phase = "idle"
            set_nodes_visible(false)
            release_transition_lock()
            if type(collectgarbage) == "function" then
                pcall(collectgarbage, "step", 200)
            end
            local cb = curtain.on_opened
            curtain.on_opened = nil
            if cb then cb() end
        end
    end
end

return M
