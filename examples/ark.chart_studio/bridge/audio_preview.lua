-- =============================================================================
-- bridge/audio_preview.lua — Cross-platform (Android / iOS / Host) BGM preview
-- controller with verified VFS/APK path probing, channel 0 BGM playback, smooth
-- fade-in / fade-out volume envelope, [audio_preview, audio_preview_end] loop,
-- interactive seek, and live progress reporting.
-- =============================================================================

local utils = require("core.utils")
local state = require("core.state")

local M = {}

M.playing_song_id = ""
M.is_playing = false
M.is_menu_bgm = false
M.has_control = false
M.muted = false
-- FmodAudioService::load_bgm requires channel >= 0 (slot 0 is Arcaea's main BGM slot)
M.channel = 0
M.start_ms = 0
M.end_ms = 0
M.position_ms = 0
M.loaded_path = ""
M.is_dedicated_preview = false
M.did_replace_bgm = false
M.track_len_ms = 0
M.last_real_pos = -1
M.stall_accum = 0
M.restart_count = 0
M.aux_silence_until = 0
M.source_generation = 0

local FADE_IN_SEC = 0.42
local LOOP_FADE_OUT_MS = 550
local MAX_BGM_SLOTS = 8

local env = {
    mode = "idle", -- "idle" | "fade_in" | "playing" | "fade_stop"
    vol = 0.0,
    fade_dur = FADE_IN_SEC,
}

local function set_vol(v)
    env.vol = utils.clamp(tonumber(v) or 0, 0.0, 1.0)
    if ark and ark.audio and ark.audio.set_bgm_volume then
        pcall(ark.audio.set_bgm_volume, env.vol, M.channel)
    end
end

local function probe_virtual_asset(vpath)
    if type(vpath) ~= "string" or vpath == "" then return nil end
    if ark and ark.vfs and ark.vfs.resolve_host_path then
        local ok, hp = pcall(ark.vfs.resolve_host_path, vpath)
        if ok and type(hp) == "string" and hp ~= "" then
            if hp:sub(1, 7) == "assets/" then
                return "file:///android_asset/" .. hp:sub(8)
            end
            return hp
        end
    end
    if ark and ark.vfs and ark.vfs.describe_asset then
        local ok, desc = pcall(ark.vfs.describe_asset, vpath)
        if ok and type(desc) == "table" and desc.exists then
            if type(desc.host_path) == "string" and desc.host_path ~= "" then
                -- On Android, APK assets resolved by FileUtils start with "assets/" or relative path;
                -- FMOD requires "file:///android_asset/" for APK assets and raw path for host files!
                local hp = desc.host_path
                if hp:sub(1, 1) == "/" or hp:match("^[A-Za-z]:[/\\]") then
                    return hp
                end
                if hp:sub(1, 7) == "assets/" then
                    return "file:///android_asset/" .. hp:sub(8)
                end
                if hp:sub(1, 22) == "file:///android_asset/" then
                    return hp
                end
                return "file:///android_asset/" .. hp
            end
            return "file:///android_asset/" .. vpath
        end
    end
    return nil
end

local function resolve_preview_candidates(song, diff)
    local out = {}
    local seen = {}
    local function add(path, dedicated)
        if type(path) ~= "string" or path == "" or seen[path] then return end
        seen[path] = true
        out[#out + 1] = { path = path, dedicated = dedicated == true }
    end
    if not song then return out end
    local sid = song.id
    local rc = tonumber(diff) or 2

    -- 1. Authoritative F08 unified read-only song resolution (A12+)
    if ark and ark.catalog and ark.catalog.resolve_song then
        local ok, resolved = pcall(ark.catalog.resolve_song, sid, rc)
        if ok and type(resolved) == "table" and resolved.found then
            local function resolve_entry(p, vpath)
                if type(p) ~= "string" or p == "" then return nil end
                if p:sub(1, 1) == "/" or p:match("^[A-Za-z]:[\\/]") or p:sub(1, 7) == "file://" then
                    return p
                end
                local probed = probe_virtual_asset(vpath or p)
                if probed then return probed end
                return "file:///android_asset/" .. p
            end
            local function same_audio_path(a, b)
                if type(a) ~= "string" or type(b) ~= "string" or a == "" or b == "" then return false end
                local na = a:gsub("\\", "/"):gsub("/+", "/"):gsub("/$", "")
                local nb = b:gsub("\\", "/"):gsub("/+", "/"):gsub("/$", "")
                return na == nb
            end
            local full_path = resolve_entry(resolved.audio_path, resolved.audio_vfs_path)
            local prev_path = resolve_entry(resolved.preview_audio_path, resolved.preview_audio_vfs_path)
            -- LiveCatalogService falls back preview_audio_path to audio_path (e.g. base.ogg) when a
            -- custom chart has no separate preview file; only treat distinct files as dedicated previews
            -- so full tracks still seek to [song.audio_preview, song.audio_preview_end].
            if prev_path and prev_path ~= "" then
                local is_dedicated = (not full_path) or (not same_audio_path(prev_path, full_path))
                add(prev_path, is_dedicated)
            end
            if full_path and full_path ~= "" then
                add(full_path, false)
            end
            if #out > 0 and resolved.origin == "custom" then
                return out
            end
        end
    end

    -- 2. Legacy 3.2.0 compatibility fallback when F08 resolve_song is unavailable
    local custom = state.data.songs[sid]
    if custom and custom.directory and custom.directory ~= "" then
        if custom.preview_audio_filename and custom.preview_audio_filename ~= "" then
            add(utils.join_path(custom.directory, custom.preview_audio_filename), true)
        end
        if type(custom.audio_files) == "table" and custom.audio_files[rc] and custom.audio_files[rc] ~= "" then
            add(utils.join_path(custom.directory, custom.audio_files[rc]), false)
        end
        if custom.audio_filename and custom.audio_filename ~= "" then
            add(utils.join_path(custom.directory, custom.audio_filename), false)
        end
    end

    -- 3. Verified virtual asset probes (official APK / downloaded DLC fallback)
    local v_cands = {
        { vpath = "songs/dl_" .. sid .. "/preview.ogg", dedicated = true },
        { vpath = "songs/" .. sid .. "/preview.ogg", dedicated = true },
    }
    local d_info = song.diffs_by_rc and song.diffs_by_rc[rc]
    if d_info and (d_info.audio_override or d_info.audioOverride) then
        v_cands[#v_cands + 1] = { vpath = "songs/" .. sid .. "/" .. tostring(rc) .. ".ogg", dedicated = false }
    end
    v_cands[#v_cands + 1] = { vpath = "songs/" .. sid .. "/base.ogg", dedicated = false }
    v_cands[#v_cands + 1] = { vpath = "songs/dl_" .. sid .. "/base.ogg", dedicated = false }

    if ark and ark.vfs and (ark.vfs.describe_asset or ark.vfs.resolve_host_path) then
        for _, cand in ipairs(v_cands) do
            local resolved = probe_virtual_asset(cand.vpath)
            if resolved then
                add(resolved, cand.dedicated)
            end
        end
    end

    -- 4. Legacy catalog audio path & APK asset heuristics
    if ark and ark.catalog and ark.catalog.get_audio_path then
        local ok, p = pcall(ark.catalog.get_audio_path, sid, rc)
        if ok and type(p) == "string" and p ~= "" then
            add(p, (p:find("preview", 1, true) ~= nil))
        end
    end
    if song.remote_dl then
        add("file:///android_asset/songs/dl_" .. sid .. "/preview.ogg", true)
        add("file:///android_asset/songs/" .. sid .. "/preview.ogg", true)
        add("file:///android_asset/songs/dl_" .. sid .. "/base.ogg", false)
    end
    add("file:///android_asset/songs/" .. sid .. "/base.ogg", false)
    return out
end

M.resolve_preview_candidates = resolve_preview_candidates

local function pause_and_mute_slot(channel)
    if not ark or not ark.audio then return end
    if ark.audio.set_bgm_paused then
        pcall(ark.audio.set_bgm_paused, true, channel)
    end
    if ark.audio.set_bgm_volume then
        pcall(ark.audio.set_bgm_volume, 0.0, channel)
    end
end

local function silence_slot(channel)
    if not ark or not ark.audio then return end
    pause_and_mute_slot(channel)
    if ark.audio.unload_bgm then
        pcall(ark.audio.unload_bgm, channel)
    end
end

-- MainMenuScene / SongSelectScene can have active BGM / loop / preview crossfades across
-- multiple FMOD BGM slots (slot 0..7). Pause & mute every non-active slot WITHOUT unloading
-- handles so Arcaea's AudioManager never encounters released handles AND no extra BGM bleeds!
local function silence_aux_slots()
    for ch = 0, MAX_BGM_SLOTS - 1 do
        if ch ~= M.channel then
            pause_and_mute_slot(ch)
        end
    end
end

local function query_audio_status()
    if ark and ark.audio and type(ark.audio.get_status) == "function" then
        local ok, st = pcall(ark.audio.get_status)
        if ok and type(st) == "table" then
            return st
        end
    end
    return nil
end

local function query_active_length_ms()
    local st = query_audio_status()
    if st and type(st.length_ms) == "number" and st.length_ms > 0 then
        return st.length_ms
    end
    if ark and ark.audio and type(ark.audio.get_length_ms) == "function" then
        -- Active BGM length takes NO arguments; never pass numeric channel index!
        local ok_cur, cur_len = pcall(ark.audio.get_length_ms)
        if ok_cur and type(cur_len) == "number" and cur_len > 0 then
            return cur_len
        end
        if type(M.playing_song_id) == "string" and M.playing_song_id ~= "" then
            local ok_song, song_len = pcall(ark.audio.get_length_ms, M.playing_song_id)
            if ok_song and type(song_len) == "number" and song_len > 0 then
                return song_len
            end
        end
    end
    return 0
end

function M.acquire_control()
    if ark and ark.audio and type(ark.audio.acquire_bgm_control) == "function" then
        local ok, acquired = pcall(ark.audio.acquire_bgm_control)
        M.has_control = (ok and acquired == true)
        return M.has_control
    end
    -- Compatibility fallback for older 3.2.0 hosts without acquire_bgm_control:
    -- still refuse if gameplay is active so preview never hijacks live play.
    if ark and ark.game and type(ark.game.is_active) == "function" then
        local ok_g, active = pcall(ark.game.is_active)
        if ok_g and active == true then
            M.has_control = false
            return false
        end
    end
    M.has_control = true
    M.silence_all_bgm()
    return true
end

function M.release_control()
    local had = M.has_control
    M.has_control = false
    if had and ark and ark.audio and type(ark.audio.release_bgm_control) == "function" then
        pcall(ark.audio.release_bgm_control)
    end
end

function M.silence_all_bgm()
    if ark and ark.audio and ark.audio.stop_all_bgm then
        pcall(ark.audio.stop_all_bgm)
        return
    end
    for ch = 0, MAX_BGM_SLOTS - 1 do
        pause_and_mute_slot(ch)
    end
end

function M.stop()
    env.mode = "idle"
    env.vol = 0.0
    if ark and ark.audio and M.has_control then
        if M.is_playing or M.is_menu_bgm then
            M.silence_all_bgm()
        end
    end
    M.is_playing = false
    M.is_menu_bgm = false
    M.playing_song_id = ""
    M.loaded_path = ""
    M.position_ms = 0
    M.source_generation = 0
end

function M.fade_out_and_stop(duration_sec)
    if not M.is_playing then
        M.stop()
        return
    end
    env.mode = "fade_stop"
    env.fade_dur = math.max(0.08, tonumber(duration_sec) or 0.22)
end

function M.play_song(song, diff)
    if not song or not ark or not ark.audio then return false end
    if M.muted then
        M.playing_song_id = song.id
        M.is_playing = false
        M.is_menu_bgm = false
        env.mode = "idle"
        return false
    end

    local cands = resolve_preview_candidates(song, diff)
    if #cands == 0 then return false end

    if M.is_playing and not M.is_menu_bgm and M.playing_song_id == song.id and env.mode ~= "fade_stop" then
        for _, c in ipairs(cands) do
            if c.path == M.loaded_path then return true end
        end
    end

    if not M.has_control then
        if not M.acquire_control() then
            M.is_playing = false
            M.is_menu_bgm = false
            env.mode = "idle"
            return false
        end
    end
    M.silence_all_bgm()
    silence_slot(M.channel)

    local chosen = nil
    if ark.audio.load_bgm then
        for _, c in ipairs(cands) do
            local ok_load, loaded = pcall(ark.audio.load_bgm, c.path, M.channel)
            if ok_load and loaded ~= false then
                chosen = c
                break
            end
        end
    else
        chosen = cands[1]
    end
    if not chosen then
        M.is_playing = false
        M.is_menu_bgm = false
        env.mode = "idle"
        return false
    end

    local path = chosen.path
    local is_dedicated_preview = chosen.dedicated

    -- Start muted and fade in smoothly over FADE_IN_SEC (eliminates audio pop on track change)
    set_vol(0.0)

    -- Always pass 0 to play_bgm and seek via set_bgm_position so iOS static_bgm_ does not treat start_ms as delay!
    if ark.audio.play_bgm then
        pcall(ark.audio.play_bgm, true, 0, M.channel)
    end
    set_vol(0.0)
    if ark.audio.set_bgm_paused then
        pcall(ark.audio.set_bgm_paused, false, M.channel)
    end
    silence_aux_slots()

    local start_ms = is_dedicated_preview and 0 or math.max(0, tonumber(song.audio_preview) or 0)
    local end_ms = is_dedicated_preview and 0 or math.max(0, tonumber(song.audio_preview_end) or 0)
    local actual_len = query_active_length_ms()
    if actual_len <= 1000 then actual_len = 0 end
    if actual_len > 3000 and end_ms > 0 then
        -- Clamp end_ms slightly before actual EOF so FMOD never terminates the stream early
        end_ms = math.min(end_ms, actual_len - 350)
    end
    if end_ms <= start_ms + 2500 then
        end_ms = 0
    end
    if actual_len > 2000 and start_ms >= actual_len - 1500 then
        start_ms = 0
    end
    if start_ms > 0 and ark.audio.set_bgm_position then
        pcall(ark.audio.set_bgm_position, start_ms, M.channel)
    end

    local st_now = query_audio_status()
    M.source_generation = (st_now and tonumber(st_now.source_generation)) or 0
    M.playing_song_id = song.id
    M.loaded_path = path
    M.is_dedicated_preview = is_dedicated_preview
    M.is_menu_bgm = false
    M.did_replace_bgm = true
    M.start_ms = start_ms
    M.end_ms = end_ms
    M.track_len_ms = actual_len
    M.position_ms = start_ms
    M.last_real_pos = -1
    M.stall_accum = 0
    M.restart_count = 0
    M.aux_silence_until = utils.now_ms() + 2500
    M.is_playing = true
    env.mode = "fade_in"
    env.fade_dur = FADE_IN_SEC
    return true
end

function M.seek_ratio(ratio)
    if not M.is_playing or not ark or not ark.audio then return false end
    local r = utils.clamp(tonumber(ratio) or 0, 0.0, 0.99)
    local span_start = M.start_ms or 0
    local span_end = M.end_ms or 0
    if span_end <= span_start + 1000 then
        local total_ms = query_active_length_ms()
        if total_ms <= 0 then total_ms = 30000 end
        span_start = 0
        span_end = total_ms
    end
    local target = math.floor(span_start + (span_end - span_start) * r)
    if ark.audio.set_bgm_position then
        pcall(ark.audio.set_bgm_position, target, M.channel)
    end
    M.position_ms = target
    if env.mode == "fade_stop" then
        env.mode = "fade_in"
        env.fade_dur = 0.20
    end
    return true
end

function M.tick(dt)
    if not M.is_playing and not M.is_menu_bgm then return end
    local step = utils.clamp(tonumber(dt) or 0.016, 0.001, 0.25)

    -- 1. Volume fade envelope (for song preview)
    if M.is_playing then
        if env.mode == "fade_stop" then
            local next_v = env.vol - (step / math.max(0.05, env.fade_dur))
            if next_v <= 0.01 then
                M.stop()
                return
            end
            set_vol(next_v)
            return
        elseif env.mode == "fade_in" then
            local next_v = env.vol + (step / math.max(0.05, env.fade_dur))
            if next_v >= 1.0 then
                set_vol(1.0)
                env.mode = "playing"
            else
                set_vol(next_v)
            end
        end
    end

    -- Keep any delayed SongSelect / MainMenu auxiliary BGM fade-ins suppressed
    if M.aux_silence_until > 0 and utils.now_ms() <= M.aux_silence_until then
        silence_aux_slots()
    end

    -- 2. Track playback status & position (prefer unified ArkAudioStatus snapshot)
    local audio_st = query_audio_status()
    if audio_st then
        if audio_st.interrupted == true then
            -- Do not treat OS audio interruption as a stall-restart loop.
            M.stall_accum = 0
            return
        end
        if M.has_control and type(audio_st.bgm_control_owner) == "string"
            and audio_st.bgm_control_owner ~= ""
            and audio_st.bgm_control_owner ~= "ark.chart_studio" then
            -- Another owner took control; step back cleanly without mutating their BGM.
            M.has_control = false
            M.is_playing = false
            M.is_menu_bgm = false
            env.mode = "idle"
            return
        end
    end

    local pos = nil
    if ark and ark.audio and ark.audio.get_bgm_position then
        local ok, p = pcall(ark.audio.get_bgm_position, M.channel)
        if ok and type(p) == "number" and p >= 0 then
            pos = p
        end
    end
    local fmod_playing = nil
    if audio_st ~= nil then
        fmod_playing = (audio_st.playing == true) and (audio_st.paused ~= true)
    elseif ark and ark.audio and type(ark.audio.is_playing) == "function" then
        local ok_p, ip = pcall(ark.audio.is_playing, M.channel)
        if ok_p and type(ip) == "boolean" then
            fmod_playing = ip
        end
    end
    if pos ~= nil then
        if (fmod_playing == false) or (M.last_real_pos >= 0 and math.abs(pos - M.last_real_pos) < 5) then
            M.stall_accum = M.stall_accum + step
        else
            M.stall_accum = 0
            if pos > (M.start_ms or 0) + 400 or (M.is_menu_bgm and pos > 400) then
                M.restart_count = 0
            end
        end
        M.last_real_pos = pos
        M.position_ms = pos
    else
        if fmod_playing == false then
            M.stall_accum = M.stall_accum + step
        end
        M.position_ms = (M.position_ms or M.start_ms) + step * 1000.0
    end

    -- Detect stalled / unexpectedly terminated FMOD loop channel and auto-restart (or reload) smoothly
    if M.stall_accum >= 1.25 and M.restart_count < 5 and env.mode ~= "fade_stop" then
        M.stall_accum = 0
        M.restart_count = M.restart_count + 1
        silence_aux_slots()
        if ark and ark.audio then
            local need_reload = (M.restart_count >= 2) and (type(M.loaded_path) == "string" and M.loaded_path ~= "")
            if need_reload and ark.audio.load_bgm then
                silence_slot(M.channel)
                pcall(ark.audio.load_bgm, M.loaded_path, M.channel)
            end
            if ark.audio.play_bgm then pcall(ark.audio.play_bgm, true, 0, M.channel) end
            if ark.audio.set_bgm_paused then pcall(ark.audio.set_bgm_paused, false, M.channel) end
            local seek_pos = M.is_menu_bgm and 0 or (M.start_ms or 0)
            if seek_pos > 0 and ark.audio.set_bgm_position then
                pcall(ark.audio.set_bgm_position, seek_pos, M.channel)
            end
        end
        M.position_ms = M.is_menu_bgm and 0 or (M.start_ms or 0)
        M.last_real_pos = -1
        if M.is_menu_bgm then
            set_vol(0.75)
        else
            set_vol(0.0)
            env.mode = "fade_in"
            env.fade_dur = 0.28
        end
        return
    end

    if not M.is_playing then return end

    -- 3. Smooth [start_ms, end_ms] preview loop with end fade-out + wrap-around guard
    if M.end_ms > M.start_ms + 2500 then
        local rem = M.end_ms - M.position_ms
        local wrapped_early = (M.start_ms > 2000 and M.position_ms < M.start_ms - 1200)
        if rem <= 120 or wrapped_early then
            if ark and ark.audio then
                if ark.audio.set_bgm_position then
                    pcall(ark.audio.set_bgm_position, M.start_ms, M.channel)
                end
                if ark.audio.set_bgm_paused then
                    pcall(ark.audio.set_bgm_paused, false, M.channel)
                end
            end
            M.position_ms = M.start_ms
            M.last_real_pos = -1
            M.stall_accum = 0
            set_vol(0.05)
            env.mode = "fade_in"
            env.fade_dur = 0.30
        elseif rem < LOOP_FADE_OUT_MS and env.mode == "playing" then
            set_vol(utils.clamp(rem / LOOP_FADE_OUT_MS, 0.08, 1.0))
        end
    end
end

function M.get_status()
    local progress = 0.0
    if M.is_playing then
        local span_start = M.start_ms or 0
        local span_end = M.end_ms or 0
        if span_end > span_start + 1000 then
            progress = utils.clamp((M.position_ms - span_start) / (span_end - span_start), 0.0, 1.0)
        else
            local len = query_active_length_ms()
            if len <= 1000 then len = 30000 end
            progress = utils.clamp((M.position_ms % len) / len, 0.0, 1.0)
        end
    end
    return {
        is_playing = M.is_playing == true,
        playing_song_id = M.playing_song_id or "",
        muted = M.muted == true,
        start_ms = M.start_ms or 0,
        end_ms = M.end_ms or 0,
        position_ms = math.floor(M.position_ms or 0),
        progress = math.floor(progress * 1000 + 0.5) / 1000,
    }
end

function M.toggle_play(song, diff)
    if M.is_playing and song and M.playing_song_id == song.id and env.mode ~= "fade_stop" then
        M.stop()
        return false
    end
    M.muted = false
    return M.play_song(song, diff)
end

function M.toggle_mute(song, diff)
    M.muted = not M.muted
    if M.muted then
        M.stop()
    elseif song and state.settings.auto_preview_bgm then
        M.play_song(song, diff)
    end
    return M.muted
end

local MENU_BGM_CANDIDATES = {
    "audio/bgm/mainmenu_konzetsu_loop.ogg",
    "audio/bgm/mainmenu_konzetsu_full.ogg",
    "audio/bgm/bgm_mainmenu_loop.ogg",
    "audio/bgm/bgm_mainmenu.ogg",
    "audio/bgm/mainmenu_loop.ogg",
    "audio/bgm/mainmenu.ogg",
    "audio/bgm/bgm_menu_loop.ogg",
    "audio/bgm/bgm_menu.ogg",
}

local function resolve_menu_bgm_path()
    for _, vpath in ipairs(MENU_BGM_CANDIDATES) do
        local p = probe_virtual_asset(vpath)
        if p then return p end
    end
    return nil
end

function M.play_menu_bgm()
    if M.muted or not ark or not ark.audio or not ark.audio.load_bgm then return false end
    if M.is_menu_bgm and M.loaded_path ~= "" then return true end
    local path = resolve_menu_bgm_path()
    if not path then return false end
    if not M.has_control then
        if not M.acquire_control() then
            return false
        end
    end
    M.silence_all_bgm()
    silence_slot(M.channel)
    local ok_load, loaded = pcall(ark.audio.load_bgm, path, M.channel)
    if not ok_load or loaded == false then return false end
    if ark.audio.play_bgm then pcall(ark.audio.play_bgm, true, 0, M.channel) end
    if ark.audio.set_bgm_paused then pcall(ark.audio.set_bgm_paused, false, M.channel) end
    silence_aux_slots()
    set_vol(0.75)
    local st_now = query_audio_status()
    M.source_generation = (st_now and tonumber(st_now.source_generation)) or 0
    M.is_playing = false
    M.is_menu_bgm = true
    M.playing_song_id = ""
    M.loaded_path = path
    M.did_replace_bgm = true
    M.start_ms = 0
    M.end_ms = 0
    M.position_ms = 0
    M.last_real_pos = -1
    M.stall_accum = 0
    M.restart_count = 0
    M.aux_silence_until = utils.now_ms() + 2500
    env.mode = "idle"
    return true
end

function M.restore_main_menu_bgm(force)
    local had_control = M.has_control
    local replaced = M.did_replace_bgm
    local already_menu = M.is_menu_bgm and (not M.muted) and type(M.loaded_path) == "string" and M.loaded_path ~= ""

    -- Seamless handoff: if Chart Studio is already playing the exact mainmenu BGM loop on slot 0,
    -- silence any leftover auxiliary native slots, bring slot 0 to full volume, and release control!
    if already_menu and had_control then
        silence_aux_slots()
        if ark and ark.audio and ark.audio.set_bgm_paused then
            pcall(ark.audio.set_bgm_paused, false, M.channel)
        end
        set_vol(1.0)
        env.mode = "idle"
        M.is_playing = false
        M.is_menu_bgm = false
        M.playing_song_id = ""
        M.loaded_path = ""
        M.did_replace_bgm = false
        M.position_ms = 0
        M.source_generation = 0
        M.release_control()
        return true
    end

    M.stop()
    if (not force) and (not had_control or not replaced) then
        M.did_replace_bgm = false
        M.release_control()
        return false
    end
    M.did_replace_bgm = false
    local restored = false
    if ark and ark.audio and ark.audio.load_bgm then
        local path = resolve_menu_bgm_path()
        if path then
            M.silence_all_bgm()
            silence_slot(M.channel)
            local ok_load, loaded = pcall(ark.audio.load_bgm, path, M.channel)
            if ok_load and loaded ~= false then
                if ark.audio.play_bgm then pcall(ark.audio.play_bgm, true, 0, M.channel) end
                if ark.audio.set_bgm_paused then pcall(ark.audio.set_bgm_paused, false, M.channel) end
                silence_aux_slots()
                set_vol(1.0)
                restored = true
            end
        end
    end
    M.release_control()
    return restored
end

return M
